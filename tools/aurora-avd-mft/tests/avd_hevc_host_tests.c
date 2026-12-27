/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_hevc_host_tests.c - Host unit tests for HEVC (H.265) parser, DPB, and AVD Rev4 packer.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "avd_hevc_bitstream.h"
#include "avd_hevc_dpb.h"
#include "avd_hevc_pack.h"

/* Minimal bitwriter for constructing synthetic H.265 NALUs. */
struct bw {
    uint8_t  buf[1024];
    uint32_t bit_pos;
};

static void bw_init(struct bw *b)
{
    memset(b, 0, sizeof(*b));
}

static void bw_put_bit(struct bw *b, uint32_t v)
{
    uint32_t byte = b->bit_pos / 8u;
    uint32_t bit = 7u - (b->bit_pos % 8u);
    assert(byte < sizeof(b->buf));
    if (v & 1u)
        b->buf[byte] |= (uint8_t)(1u << bit);
    b->bit_pos++;
}

static void bw_put_bits(struct bw *b, uint32_t v, unsigned int n)
{
    for (int i = (int)n - 1; i >= 0; --i)
        bw_put_bit(b, (v >> i) & 1u);
}

static void bw_put_ue(struct bw *b, uint32_t v)
{
    uint32_t code = v + 1u;
    unsigned int bits = 0u;
    uint32_t tmp = code;
    while (tmp) {
        bits++;
        tmp >>= 1;
    }
    for (unsigned int i = 0; i + 1u < bits; ++i)
        bw_put_bit(b, 0u);
    bw_put_bits(b, code, bits);
}

static void bw_put_se(struct bw *b, int32_t v)
{
    uint32_t code = (v > 0) ? ((uint32_t)v * 2u - 1u) : ((uint32_t)(-v) * 2u);
    bw_put_ue(b, code);
}

static uint32_t bw_byte_align(struct bw *b)
{
    bw_put_bit(b, 1u);
    while ((b->bit_pos % 8u) != 0u)
        bw_put_bit(b, 0u);
    return b->bit_pos / 8u;
}

static void bw_put_nal_hdr(struct bw *b, uint8_t nut, uint8_t layer_id, uint8_t tid_plus1)
{
    bw_put_bit(b, 0u);
    bw_put_bits(b, nut, 6);
    bw_put_bits(b, layer_id, 6);
    bw_put_bits(b, tid_plus1, 3);
}

static void bw_put_ptl(struct bw *b, uint8_t max_sub_layers_minus1)
{
    bw_put_bits(b, 0u, 2); /* general_profile_space */
    bw_put_bit(b, 0u);     /* general_tier_flag */
    bw_put_bits(b, 1u, 5); /* Main profile */
    bw_put_bits(b, 0x60000000u, 32); /* profile_compatibility_flag[1,2] */
    bw_put_bit(b, 1u);     /* progressive_source */
    bw_put_bit(b, 0u);     /* interlaced_source */
    bw_put_bit(b, 1u);     /* non_packed_constraint */
    bw_put_bit(b, 1u);     /* frame_only_constraint */
    bw_put_bits(b, 0u, 32);
    bw_put_bits(b, 0u, 12);
    bw_put_bits(b, 120u, 8); /* level 4.0 */
    for (uint8_t i = 0; i < max_sub_layers_minus1; ++i) {
        bw_put_bit(b, 0u);
        bw_put_bit(b, 0u);
    }
    if (max_sub_layers_minus1 > 0u) {
        for (uint8_t i = max_sub_layers_minus1; i < 8u; ++i)
            bw_put_bits(b, 0u, 2);
    }
}

/* Convert RBSP bytes into EBSP bytes with 00 00 03 emulation prevention. */
static uint32_t rbsp_to_ebsp(const uint8_t *rbsp, uint32_t len, uint8_t *ebsp, uint32_t max_ebsp)
{
    uint32_t o = 0u, zeros = 0u;
    for (uint32_t i = 0; i < len; ++i) {
        uint8_t v = rbsp[i];
        if (i >= 2u && zeros >= 2u && v <= 3u) {
            assert(o < max_ebsp);
            ebsp[o++] = 0x03u;
            zeros = 0u;
        }
        assert(o < max_ebsp);
        ebsp[o++] = v;
        zeros = (v == 0u) ? (zeros + 1u) : 0u;
    }
    return o;
}

static uint32_t make_hevc_sps(uint8_t *out, uint8_t sps_id, uint32_t w, uint32_t h,
                              uint32_t crop_right_px, uint32_t crop_bottom_px,
                              uint8_t max_dpb_m1, uint8_t max_reorder,
                              bool scaling_list_en, bool st_rps_present,
                              bool lt_present, bool tmvp_en, bool sao_en)
{
    struct bw b;
    bw_init(&b);
    bw_put_nal_hdr(&b, AVD_HEVC_NAL_SPS, 0u, 1u);
    bw_put_bits(&b, 0u, 4); /* vps_id */
    bw_put_bits(&b, 0u, 3); /* max_sub_layers_minus1 */
    bw_put_bit(&b, 1u);     /* temporal_id_nesting */
    bw_put_ptl(&b, 0u);
    bw_put_ue(&b, sps_id);
    bw_put_ue(&b, 1u); /* chroma_format_idc = 4:2:0 */
    bw_put_ue(&b, w);
    bw_put_ue(&b, h);
    if (crop_right_px || crop_bottom_px) {
        bw_put_bit(&b, 1u);
        bw_put_ue(&b, 0u);
        bw_put_ue(&b, crop_right_px / 2u); /* SubWidthC = 2 */
        bw_put_ue(&b, 0u);
        bw_put_ue(&b, crop_bottom_px / 2u); /* SubHeightC = 2 */
    } else {
        bw_put_bit(&b, 0u);
    }
    bw_put_ue(&b, 0u); /* bit_depth_luma_minus8 */
    bw_put_ue(&b, 0u); /* bit_depth_chroma_minus8 */
    bw_put_ue(&b, 0u); /* log2_max_poc_lsb_minus4 = 0 -> max 16 */
    bw_put_bit(&b, 1u); /* sub_layer_ordering_info_present */
    bw_put_ue(&b, max_dpb_m1);
    bw_put_ue(&b, max_reorder);
    bw_put_ue(&b, 0u); /* max_latency_increase_plus1 */

    bw_put_ue(&b, 0u); /* log2_min_luma_cb_size_minus3 = 0 -> 8 */
    bw_put_ue(&b, 3u); /* log2_diff_max_min_cb_size = 3 -> 64 */
    bw_put_ue(&b, 0u); /* log2_min_luma_tb_size_minus2 = 0 -> 4 */
    bw_put_ue(&b, 3u); /* log2_diff_max_min_tb_size = 3 -> 32 */
    bw_put_ue(&b, 1u); /* max_transform_hierarchy_depth_inter */
    bw_put_ue(&b, 1u); /* max_transform_hierarchy_depth_intra */

    bw_put_bit(&b, scaling_list_en ? 1u : 0u);
    if (scaling_list_en)
        bw_put_bit(&b, 0u); /* use default scaling lists */

    bw_put_bit(&b, 1u); /* amp_enabled */
    bw_put_bit(&b, sao_en ? 1u : 0u);
    bw_put_bit(&b, 0u); /* pcm_enabled */

    if (st_rps_present) {
        bw_put_ue(&b, 2u); /* 2 short-term RPS entries */
        /* rps[0]: 1 neg (-1, used=1), 0 pos */
        bw_put_ue(&b, 1u);
        bw_put_ue(&b, 0u);
        bw_put_ue(&b, 0u); /* delta_poc_s0_minus1 = 0 -> -1 */
        bw_put_bit(&b, 1u);
        /* rps[1]: inter_ref_pic_set_prediction=0, 1 neg (-2, used=1), 1 pos (+1, used=1) */
        bw_put_bit(&b, 0u);
        bw_put_ue(&b, 1u);
        bw_put_ue(&b, 1u);
        bw_put_ue(&b, 1u); /* delta_poc_s0_minus1 = 1 -> -2 */
        bw_put_bit(&b, 1u);
        bw_put_ue(&b, 0u); /* delta_poc_s1_minus1 = 0 -> +1 */
        bw_put_bit(&b, 1u);
    } else {
        bw_put_ue(&b, 0u);
    }

    bw_put_bit(&b, lt_present ? 1u : 0u);
    if (lt_present) {
        bw_put_ue(&b, 1u);
        bw_put_bits(&b, 4u, 4); /* lt_ref_pic_poc_lsb_sps[0] (4 bits) */
        bw_put_bit(&b, 1u);     /* used_by_curr_pic_lt_sps[0] */
    }

    bw_put_bit(&b, tmvp_en ? 1u : 0u);
    bw_put_bit(&b, 1u); /* strong_intra_smoothing_enabled */
    bw_put_bit(&b, 0u); /* vui_parameters_present */
    bw_put_bit(&b, 0u); /* sps_extension_present */

    uint32_t rbsp_len = bw_byte_align(&b);
    return rbsp_to_ebsp(b.buf, rbsp_len, out, 1024u);
}

static uint32_t make_hevc_pps(uint8_t *out, uint8_t pps_id, uint8_t sps_id,
                              bool tiles_en, uint8_t tile_cols_m1, uint8_t tile_rows_m1,
                              bool weighted_pred, bool weighted_bipred,
                              bool deblk_ctrl, bool deblk_disabled)
{
    struct bw b;
    bw_init(&b);
    bw_put_nal_hdr(&b, AVD_HEVC_NAL_PPS, 0u, 1u);
    bw_put_ue(&b, pps_id);
    bw_put_ue(&b, sps_id);
    bw_put_bit(&b, 0u); /* dependent_slice_segments_enabled */
    bw_put_bit(&b, 0u); /* output_flag_present */
    bw_put_bits(&b, 0u, 3); /* num_extra_slice_header_bits */
    bw_put_bit(&b, 1u); /* sign_data_hiding_enabled */
    bw_put_bit(&b, 0u); /* cabac_init_present */
    bw_put_ue(&b, 0u);  /* num_ref_idx_l0_default_active_minus1 */
    bw_put_ue(&b, 0u);  /* num_ref_idx_l1_default_active_minus1 */
    bw_put_se(&b, 0);   /* init_qp_minus26 */
    bw_put_bit(&b, 0u); /* constrained_intra_pred */
    bw_put_bit(&b, 0u); /* transform_skip_enabled */
    bw_put_bit(&b, 0u); /* cu_qp_delta_enabled */
    bw_put_se(&b, -1);  /* pps_cb_qp_offset */
    bw_put_se(&b, 2);   /* pps_cr_qp_offset */
    bw_put_bit(&b, 0u); /* pps_slice_chroma_qp_offsets_present */
    bw_put_bit(&b, weighted_pred ? 1u : 0u);
    bw_put_bit(&b, weighted_bipred ? 1u : 0u);
    bw_put_bit(&b, 0u); /* transquant_bypass_enabled */
    bw_put_bit(&b, tiles_en ? 1u : 0u);
    bw_put_bit(&b, 0u); /* entropy_coding_sync_enabled */
    if (tiles_en) {
        bw_put_ue(&b, tile_cols_m1);
        bw_put_ue(&b, tile_rows_m1);
        bw_put_bit(&b, 1u); /* uniform_spacing */
        bw_put_bit(&b, 1u); /* loop_filter_across_tiles_enabled */
    }
    bw_put_bit(&b, 1u); /* pps_loop_filter_across_slices_enabled */
    bw_put_bit(&b, deblk_ctrl ? 1u : 0u);
    if (deblk_ctrl) {
        bw_put_bit(&b, 0u); /* deblocking_filter_override_enabled */
        bw_put_bit(&b, deblk_disabled ? 1u : 0u);
        if (!deblk_disabled) {
            bw_put_se(&b, 0); /* pps_beta_offset_div2 */
            bw_put_se(&b, 0); /* pps_tc_offset_div2 */
        }
    }
    bw_put_bit(&b, 0u); /* pps_scaling_list_data_present */
    bw_put_bit(&b, 0u); /* lists_modification_present */
    bw_put_ue(&b, 0u);  /* log2_parallel_merge_level_minus2 */
    bw_put_bit(&b, 0u); /* slice_segment_header_extension_present */
    bw_put_bit(&b, 0u); /* pps_extension_present */

    uint32_t rbsp_len = bw_byte_align(&b);
    return rbsp_to_ebsp(b.buf, rbsp_len, out, 1024u);
}

static uint32_t make_hevc_slice(uint8_t *out, uint8_t nut, uint8_t pps_id,
                                uint8_t slice_type, uint32_t poc_lsb,
                                uint32_t st_rps_idx, bool lt_present, bool sao_en, bool tmvp_en,
                                bool lf_across_slices,
                                uint32_t num_entry_pts, const uint32_t *ep_lens,
                                const uint8_t *payload, uint32_t payload_len)
{
    struct bw b;
    bw_init(&b);
    bw_put_nal_hdr(&b, nut, 0u, 1u);
    bw_put_bit(&b, 1u); /* first_slice_segment_in_pic */
    if (nut >= AVD_HEVC_NAL_BLA_W_LP && nut <= AVD_HEVC_NAL_CRA_NUT)
        bw_put_bit(&b, 0u); /* no_output_of_prior_pics */
    bw_put_ue(&b, pps_id);
    bw_put_ue(&b, slice_type);
    if (nut != AVD_HEVC_NAL_IDR_W_RADL && nut != AVD_HEVC_NAL_IDR_N_LP) {
        bw_put_bits(&b, poc_lsb, 4);
        bw_put_bit(&b, 1u); /* short_term_ref_pic_set_sps_flag */
        bw_put_bit(&b, st_rps_idx & 1u); /* 1 bit when num_st_rps == 2 */
        if (lt_present) {
            bw_put_ue(&b, 0u); /* num_long_term_sps */
            bw_put_ue(&b, 0u); /* num_long_term_pics */
        }
        if (tmvp_en)
            bw_put_bit(&b, 1u); /* slice_temporal_mvp_enabled */
    }
    if (sao_en) {
        bw_put_bit(&b, 1u); /* slice_sao_luma */
        bw_put_bit(&b, 1u); /* slice_sao_chroma */
    }
    if (slice_type == AVD_HEVC_SLICE_P || slice_type == AVD_HEVC_SLICE_B) {
        bw_put_bit(&b, 0u); /* num_ref_idx_active_override */
        if (slice_type == AVD_HEVC_SLICE_B)
            bw_put_bit(&b, 0u); /* mvd_l1_zero */
        if (tmvp_en && nut != AVD_HEVC_NAL_IDR_W_RADL && nut != AVD_HEVC_NAL_IDR_N_LP) {
            if (slice_type == AVD_HEVC_SLICE_B)
                bw_put_bit(&b, 1u); /* collocated_from_l0 */
            /* num_ref_idx_l0_active_minus1 == 0 -> no collocated_ref_idx */
        }
        bw_put_ue(&b, 0u); /* five_minus_max_num_merge_cand */
    }
    bw_put_se(&b, 0); /* slice_qp_delta */
    if (lf_across_slices)
        bw_put_bit(&b, 1u); /* slice_loop_filter_across_slices_enabled */
    if (num_entry_pts > 0u) {
        bw_put_ue(&b, num_entry_pts);
        bw_put_ue(&b, 0u); /* offset_len_minus1 = 0 -> 1 byte */
        for (uint32_t i = 0; i < num_entry_pts; ++i)
            bw_put_bits(&b, ep_lens[i] - 1u, 1);
    }
    uint32_t hdr_rbsp_len = bw_byte_align(&b);
    for (uint32_t i = 0; i < payload_len; ++i)
        b.buf[hdr_rbsp_len + i] = payload[i];
    return rbsp_to_ebsp(b.buf, hdr_rbsp_len + payload_len, out, 1024u);
}

static void test_annexb_and_hvcc_split(void)
{
    static const uint8_t annexb[] = {
        0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0xAA,
        0x00, 0x00, 0x01, 0x42, 0x01, 0xBB, 0xCC,
        0x00, 0x00, 0x00, 0x01, 0x26, 0x01, 0xDD, 0xEE, 0x00
    };
    struct avd_hevc_nalu nals[8];
    uint32_t cnt = 0u;
    assert(avd_hevc_split_annexb(annexb, sizeof(annexb), nals, 8u, &cnt) == AVD_HEVC_OK);
    assert(cnt == 3u);
    assert(nals[0].nal_unit_type == AVD_HEVC_NAL_VPS && nals[0].len == 3u);
    assert(nals[1].nal_unit_type == AVD_HEVC_NAL_SPS && nals[1].len == 4u);
    assert(nals[2].nal_unit_type == AVD_HEVC_NAL_IDR_W_RADL && nals[2].len == 4u);

    static const uint8_t hvcc_sample[] = {
        0x00, 0x00, 0x00, 0x03, 0x26, 0x01, 0x11,
        0x00, 0x00, 0x00, 0x04, 0x02, 0x01, 0x22, 0x33
    };
    cnt = 0u;
    assert(avd_hevc_split_hvcc(hvcc_sample, sizeof(hvcc_sample), 4u, nals, 8u, &cnt) == AVD_HEVC_OK);
    assert(cnt == 2u);
    assert(nals[0].nal_unit_type == AVD_HEVC_NAL_IDR_W_RADL && nals[0].len == 3u);
    assert(nals[1].nal_unit_type == AVD_HEVC_NAL_TRAIL_R && nals[1].len == 4u);

    printf("[OK] test_annexb_and_hvcc_split\n");
}

static void test_sps_pps_hvcc_and_slice_parsing(void)
{
    uint8_t sps_nal[1024], pps_nal[1024];
    uint32_t sps_len = make_hevc_sps(sps_nal, 0u, 1920u, 1088u, 0u, 8u,
                                     3u, 2u, true, true, true, true, true);
    uint32_t pps_len = make_hevc_pps(pps_nal, 0u, 0u, false, 0u, 0u,
                                     false, false, true, false);

    struct avd_hevc_sps sps_tbl[AVD_HEVC_MAX_SPS];
    struct avd_hevc_pps pps_tbl[AVD_HEVC_MAX_PPS];
    memset(sps_tbl, 0, sizeof(sps_tbl));
    memset(pps_tbl, 0, sizeof(pps_tbl));

    assert(avd_hevc_parse_sps(sps_nal, sps_len, &sps_tbl[0]) == AVD_HEVC_OK);
    assert(sps_tbl[0].valid);
    assert(sps_tbl[0].pic_width_in_luma_samples == 1920u);
    assert(sps_tbl[0].pic_height_in_luma_samples == 1088u);
    assert(sps_tbl[0].disp_w == 1920u && sps_tbl[0].disp_h == 1080u);
    assert(sps_tbl[0].max_dec_pic_buffering_minus1 == 3u);
    assert(sps_tbl[0].max_num_reorder_pics == 2u);
    assert(sps_tbl[0].scaling_list_enabled);
    assert(sps_tbl[0].scaling.list_4x4[0][0] == 16u);
    assert(sps_tbl[0].scaling.list_8x8[0][0] == 16u);
    assert(sps_tbl[0].scaling.list_8x8[0][63] == 115u);
    assert(sps_tbl[0].num_short_term_ref_pic_sets == 2u);
    assert(sps_tbl[0].st_rps[0].num_negative_pics == 1u && sps_tbl[0].st_rps[0].delta_poc_s0[0] == -1);
    assert(sps_tbl[0].st_rps[1].num_negative_pics == 1u && sps_tbl[0].st_rps[1].delta_poc_s0[0] == -2);
    assert(sps_tbl[0].st_rps[1].num_positive_pics == 1u && sps_tbl[0].st_rps[1].delta_poc_s1[0] == 1);
    assert(sps_tbl[0].long_term_ref_pics_present && sps_tbl[0].num_long_term_ref_pics_sps == 1u);
    assert(sps_tbl[0].lt_ref_pic_poc_lsb_sps[0] == 4u && sps_tbl[0].used_by_curr_pic_lt_sps[0] == 1u);

    assert(avd_hevc_parse_pps(pps_nal, pps_len, sps_tbl, &pps_tbl[0]) == AVD_HEVC_OK);
    assert(pps_tbl[0].valid && pps_tbl[0].pps_cb_qp_offset == -1 && pps_tbl[0].pps_cr_qp_offset == 2);

    /* Wrap SPS + PPS in an hvcC HEVCDecoderConfigurationRecord. */
    uint8_t hvcc[2048];
    uint32_t p = 0u;
    memset(hvcc, 0, sizeof(hvcc));
    hvcc[0] = 1u; /* configurationVersion */
    hvcc[21] = 0xffu; /* lengthSizeMinusOne = 3 -> 4 bytes */
    hvcc[22] = 2u; /* 2 arrays (SPS, PPS) */
    p = 23u;
    hvcc[p++] = 0x80u | AVD_HEVC_NAL_SPS;
    hvcc[p++] = 0u; hvcc[p++] = 1u;
    hvcc[p++] = (uint8_t)(sps_len >> 8); hvcc[p++] = (uint8_t)(sps_len & 0xffu);
    memcpy(hvcc + p, sps_nal, sps_len); p += sps_len;
    hvcc[p++] = 0x80u | AVD_HEVC_NAL_PPS;
    hvcc[p++] = 0u; hvcc[p++] = 1u;
    hvcc[p++] = (uint8_t)(pps_len >> 8); hvcc[p++] = (uint8_t)(pps_len & 0xffu);
    memcpy(hvcc + p, pps_nal, pps_len); p += pps_len;

    memset(sps_tbl, 0, sizeof(sps_tbl));
    memset(pps_tbl, 0, sizeof(pps_tbl));
    uint8_t nal_len_sz = 0u;
    assert(avd_hevc_parse_hvcc_extradata(hvcc, p, &nal_len_sz, sps_tbl, pps_tbl) == AVD_HEVC_OK);
    assert(nal_len_sz == 4u && sps_tbl[0].valid && pps_tbl[0].valid);
    assert(sps_tbl[0].disp_w == 1920u && sps_tbl[0].disp_h == 1080u);

    /* Parse IDR, P, and B slice headers and verify payload data_byte_offset. */
    static const uint8_t payload[4] = { 0xDE, 0xAD, 0xBE, 0xEF };
    uint8_t sl_nal[1024];
    struct avd_hevc_slice_hdr sh;

    uint32_t sl_len = make_hevc_slice(sl_nal, AVD_HEVC_NAL_IDR_W_RADL, 0u,
                                      AVD_HEVC_SLICE_I, 0u, 0u, true, true, true, true,
                                      0u, NULL, payload, sizeof(payload));
    assert(avd_hevc_parse_slice_header(sl_nal, sl_len, sps_tbl, pps_tbl, NULL, &sh) == AVD_HEVC_OK);
    assert(sh.is_idr && sh.slice_type == AVD_HEVC_SLICE_I && sh.slice_sao_luma && sh.slice_sao_chroma);
    assert(sh.data_byte_offset + sizeof(payload) == sl_len);
    assert(memcmp(sl_nal + sh.data_byte_offset, payload, sizeof(payload)) == 0);

    sl_len = make_hevc_slice(sl_nal, AVD_HEVC_NAL_TRAIL_R, 0u,
                             AVD_HEVC_SLICE_P, 2u, 0u, true, true, true, true,
                             0u, NULL, payload, sizeof(payload));
    assert(avd_hevc_parse_slice_header(sl_nal, sl_len, sps_tbl, pps_tbl, NULL, &sh) == AVD_HEVC_OK);
    assert(!sh.is_idr && sh.slice_type == AVD_HEVC_SLICE_P && sh.slice_pic_order_cnt_lsb == 2u);
    assert(sh.st_rps.num_negative_pics == 1u && sh.st_rps.delta_poc_s0[0] == -1);
    assert(sh.data_byte_offset + sizeof(payload) == sl_len);
    assert(memcmp(sl_nal + sh.data_byte_offset, payload, sizeof(payload)) == 0);

    sl_len = make_hevc_slice(sl_nal, AVD_HEVC_NAL_TRAIL_R, 0u,
                             AVD_HEVC_SLICE_B, 1u, 1u, true, true, true, true,
                             0u, NULL, payload, sizeof(payload));
    assert(avd_hevc_parse_slice_header(sl_nal, sl_len, sps_tbl, pps_tbl, NULL, &sh) == AVD_HEVC_OK);
    assert(sh.slice_type == AVD_HEVC_SLICE_B && sh.slice_pic_order_cnt_lsb == 1u);
    assert(sh.st_rps.num_negative_pics == 1u && sh.st_rps.delta_poc_s0[0] == -2);
    assert(sh.st_rps.num_positive_pics == 1u && sh.st_rps.delta_poc_s1[0] == 1);
    assert(sh.data_byte_offset + sizeof(payload) == sl_len);
    assert(memcmp(sl_nal + sh.data_byte_offset, payload, sizeof(payload)) == 0);

    printf("[OK] test_sps_pps_hvcc_and_slice_parsing\n");
}

static void test_dpb_reorder_and_poc_wrap(void)
{
    uint8_t sps_nal[1024];
    uint32_t sps_len = make_hevc_sps(sps_nal, 0u, 1280u, 720u, 0u, 0u,
                                     3u, 1u, false, true, false, true, false);
    struct avd_hevc_sps sps;
    assert(avd_hevc_parse_sps(sps_nal, sps_len, &sps) == AVD_HEVC_OK);

    struct avd_hevc_dpb dpb;
    avd_hevc_dpb_init(&dpb);
    for (uint32_t i = 0; i < AVD_HEVC_MAX_SLOTS; ++i) {
        dpb.slots[i].comp_iova = 0x100000ULL + (uint64_t)i * 0x10000ULL;
        dpb.slots[i].mv_iova = 0x200000ULL + (uint64_t)i * 0x10000ULL;
    }

    int out_pocs[16];
    uint32_t n_out = 0u;
    int bumped[AVD_HEVC_MAX_SLOTS];
    uint32_t nb = 0u;
    int slot = -1;
    struct avd_hevc_active_refs ar;

    /* Decode order: IDR(0), P(2), B(1), P(14), P(18 -> wraps LSB 14->2) */
    struct {
        uint8_t nut;
        uint8_t stype;
        uint32_t lsb;
        bool is_idr;
        int32_t neg_dpoc;
        int32_t pos_dpoc;
        int32_t expect_poc;
    } seq[] = {
        { AVD_HEVC_NAL_IDR_W_RADL, AVD_HEVC_SLICE_I,  0u, true,   0,  0,  0 },
        { AVD_HEVC_NAL_TRAIL_R,    AVD_HEVC_SLICE_P,  2u, false, -2,  0,  2 },
        { AVD_HEVC_NAL_TRAIL_R,    AVD_HEVC_SLICE_B,  1u, false, -1,  1,  1 },
        { AVD_HEVC_NAL_TRAIL_R,    AVD_HEVC_SLICE_P,  8u, false, -6,  0,  8 },
        { AVD_HEVC_NAL_TRAIL_R,    AVD_HEVC_SLICE_P, 15u, false, -7,  0, 15 },
        { AVD_HEVC_NAL_TRAIL_R,    AVD_HEVC_SLICE_P,  1u, false, -2,  0, 17 },
    };

    for (size_t i = 0; i < sizeof(seq) / sizeof(seq[0]); ++i) {
        struct avd_hevc_slice_hdr sl;
        memset(&sl, 0, sizeof(sl));
        sl.nal_unit_type = seq[i].nut;
        sl.nuh_temporal_id_plus1 = 1u;
        sl.slice_type = seq[i].stype;
        sl.is_idr = seq[i].is_idr;
        sl.pic_output_flag = true;
        sl.slice_pic_order_cnt_lsb = seq[i].lsb;
        if (seq[i].neg_dpoc != 0) {
            sl.st_rps.num_negative_pics = 1u;
            sl.st_rps.delta_poc_s0[0] = seq[i].neg_dpoc;
            sl.st_rps.used_by_curr_pic_s0[0] = 1u;
        }
        if (seq[i].pos_dpoc != 0) {
            sl.st_rps.num_positive_pics = 1u;
            sl.st_rps.delta_poc_s1[0] = seq[i].pos_dpoc;
            sl.st_rps.used_by_curr_pic_s1[0] = 1u;
        }
        int32_t msb = 0;
        int32_t poc = avd_hevc_dpb_compute_poc(&dpb, &sps, &sl, &msb);
        assert(poc == seq[i].expect_poc);

        nb = 0u;
        assert(avd_hevc_dpb_start_picture(&dpb, &sps, &sl, poc, msb, (int64_t)poc, 1,
                                          &ar, bumped, AVD_HEVC_MAX_SLOTS, &nb, &slot) == AVD_HEVC_OK);
        for (uint32_t k = 0; k < nb; ++k) out_pocs[n_out++] = dpb.slots[bumped[k]].poc;
        if (i == 2u) {
            /* B(1) must reference both POC 0 (L0) and POC 2 (L1). */
            assert(ar.num_active == 2u);
            assert(ar.ref_idx_l0[0] != 0xffu && ar.ref_idx_l1[0] != 0xffu);
            assert(ar.dpb[ar.ref_idx_l0[0]].poc == 0);
            assert(ar.dpb[ar.ref_idx_l1[0]].poc == 2);
        }
        nb = 0u;
        assert(avd_hevc_dpb_finish_picture(&dpb, &sps, &sl, poc, msb, seq[i].is_idr,
                                           bumped, AVD_HEVC_MAX_SLOTS, &nb) == AVD_HEVC_OK);
        for (uint32_t k = 0; k < nb; ++k) out_pocs[n_out++] = dpb.slots[bumped[k]].poc;
    }

    nb = 0u;
    assert(avd_hevc_dpb_flush(&dpb, bumped, AVD_HEVC_MAX_SLOTS, &nb) == AVD_HEVC_OK);
    for (uint32_t k = 0; k < nb; ++k) out_pocs[n_out++] = dpb.slots[bumped[k]].poc;

    static const int expect_order[6] = { 0, 1, 2, 8, 15, 17 };
    assert(n_out == 6u);
    for (uint32_t i = 0; i < 6u; ++i)
        assert(out_pocs[i] == expect_order[i]);

    printf("[OK] test_dpb_reorder_and_poc_wrap\n");
}

static void test_t6000_rev4_layout_and_packing(void)
{
    uint8_t sps_nal[1024], pps_nal[1024];
    uint32_t sps_len = make_hevc_sps(sps_nal, 0u, 1920u, 1088u, 0u, 8u,
                                     3u, 1u, false, true, false, true, true);
    uint32_t pps_len = make_hevc_pps(pps_nal, 0u, 0u, false, 0u, 0u,
                                     false, false, true, false);
    struct avd_hevc_sps sps_tbl[AVD_HEVC_MAX_SPS];
    struct avd_hevc_pps pps_tbl[AVD_HEVC_MAX_PPS];
    memset(sps_tbl, 0, sizeof(sps_tbl));
    memset(pps_tbl, 0, sizeof(pps_tbl));
    assert(avd_hevc_parse_sps(sps_nal, sps_len, &sps_tbl[0]) == AVD_HEVC_OK);
    assert(avd_hevc_parse_pps(pps_nal, pps_len, sps_tbl, &pps_tbl[0]) == AVD_HEVC_OK);

    struct avd_hevc_pic_layout pl;
    avd_hevc_calc_pic_layout(1920u, 1080u, &pl);
    /* HEVC step_width=64, step_height=16 -> 1920x1088 */
    assert(pl.buf_w == 1920u && pl.buf_h == 1088u && pl.y_stride == 1920u);
    assert(pl.mv_size == avd_hevc_mv_color_size(1920u, 1088u));
    assert(pl.mv_size == 30u * 17u * 256u);

    struct avd_hevc_tile_info ti;
    assert(avd_hevc_compute_tiles(&sps_tbl[0], &pps_tbl[0], &ti, NULL, NULL, 0u) == AVD_HEVC_OK);
    assert(ti.pic_in_ctbs_w == 30u && ti.pic_in_ctbs_h == 17u && ti.max_cu_width == 64u);

    struct avd_hevc_scratch_layout scr;
    avd_hevc_calc_scratch_layout(&sps_tbl[0], &pps_tbl[0], &ti, &scr);
    assert((scr.total_bytes & 16383u) == 0u && scr.sw_left_off > scr.ip_above_off);

    /* Main10 (10-bit 4:2:0 P010) layout and scratch checks. */
    struct avd_hevc_pic_layout pl10;
    avd_hevc_calc_pic_layout_bd(1280u, 720u, 10u, &pl10);
    assert(pl10.bit_depth == 10u && pl10.buf_w == 1280u && pl10.buf_h == 720u);
    assert(pl10.y_stride == 2560u);
    assert(pl10.uv_off == 2560u * 720u);
    /* Exact upstream avd-drv.c calc_tile_meta: Y bpb=10 -> 2 B/s, UV bpb=20 -> 3 B/s. */
    assert(pl10.comp.offsets[0] == (1280u / 32u) * ((720u + 31u) / 32u) * (32u * 32u * 2u));
    assert(pl10.comp.offsets[1] == 0u);
    assert(pl10.comp.size > pl10.comp.offsets[2]);

    struct avd_hevc_sps sps10 = sps_tbl[0];
    sps10.bit_depth_luma_minus8 = 2u;
    sps10.bit_depth_chroma_minus8 = 2u;
    struct avd_hevc_scratch_layout scr10;
    avd_hevc_calc_scratch_layout(&sps10, &pps_tbl[0], &ti, &scr10);
    assert(scr10.total_bytes >= scr.total_bytes);

    uint8_t sl_nal[1024];
    static const uint8_t payload[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    uint32_t sl_len = make_hevc_slice(sl_nal, AVD_HEVC_NAL_IDR_W_RADL, 0u,
                                      AVD_HEVC_SLICE_I, 0u, 0u, false, true, true, true,
                                      0u, NULL, payload, sizeof(payload));
    struct avd_hevc_slice_hdr sh;
    assert(avd_hevc_parse_slice_header(sl_nal, sl_len, sps_tbl, pps_tbl, NULL, &sh) == AVD_HEVC_OK);

    struct avd_hevc_slice_input si = { .hdr = &sh, .nal_iova = 0x10000000ULL, .nal_len = sl_len };
    struct avd_hevc_pack_params pp;
    memset(&pp, 0, sizeof(pp));
    pp.sps = &sps_tbl[0];
    pp.pps = &pps_tbl[0];
    pp.quirks = AVD_HEVC_QUIRK_LSR | AVD_HEVC_QUIRK_NO_PIPE_STATE; /* T6000 Rev4 */
    pp.is_idr = true;
    pp.y_iova = 0x20000000ULL;
    pp.uv_iova = 0x20200000ULL;
    pp.y_stride = 1920u;
    pp.comp_iova = 0x20400000ULL;
    pp.mv_iova = 0x20600000ULL;
    pp.ip_above_iova      = 0x30000100ULL;
    pp.lf_above_iova      = 0x30000200ULL;
    pp.lf_above_info_iova = 0x30000300ULL;
    pp.lf_left_iova       = 0x30000400ULL;
    pp.lf_left_info_iova  = 0x30000500ULL;
    pp.az_above_iova      = 0x30000600ULL;
    pp.sw_left_iova       = 0x30000700ULL;
    pp.comp = &pl.comp;
    pp.tile_info = &ti;
    pp.num_slices = 1u;
    pp.slices = &si;

    uint32_t words[2048];
    uint32_t nwords = 0u, kicks = 0u;
    assert(avd_hevc_pack_picture(&pp, words, 2048u, &nwords, &kicks) == AVD_HEVC_OK);
    assert(kicks == 1u && nwords > 40u);

    /* Verify T6000 Rev4 header word layout exact positions:
     * [0] EXEC(START_REV4 | FIFO 0)
     * [1] HDR(DECOMP | INTRA | 0x2e0), NO PIPE_STATE bit (bit 19)
     * [2] codec mode = 0 (HEVC)
     * [3] (h-1)<<16 | (w-1)
     * [4] 0
     * [5] ((h-1)>>3)<<16 | ((w-1)>>3)
     * [6] hdr_2c_sps_txfm
     * [7..10] pcm, unk, ctb/pps flags, pps qp
     * [11..16] 6 zero words
     * [17] feat flags: H26X | COMMON, NO PIPE_STATE_EN (3<<4)
     * [18..21] dma_config=0, 0, dma_config=0, dma_config=0 (no rev3 zeros, no pipe_state)
     * [22..28] 7 LSR-shifted (>>8) scratch pointers */
    assert(words[0] == ((0x2bu << 24) | (1u << 9)));
    assert(words[1] == ((0x2dbu << 20) | (1u << 12) | (1u << 13) | 0x2e0u));
    assert((words[1] & (1u << 19)) == 0u);
    assert(words[2] == 0u);
    assert(words[3] == ((1087u << 16) | 1919u));
    assert(words[4] == 0u);
    assert(words[5] == (((1087u >> 3) << 16) | (1919u >> 3)));
    for (uint32_t z = 11u; z <= 16u; ++z)
        assert(words[z] == 0u);
    assert(words[17] == ((1u << 20) | (1u << 21)));
    assert(words[18] == 0u && words[19] == 0u && words[20] == 0u && words[21] == 0u);
    assert(words[22] == (0x30000100u >> 8));
    assert(words[23] == (0x30000200u >> 8));
    assert(words[24] == (0x30000300u >> 8));
    assert(words[25] == (0x30000400u >> 8));
    assert(words[26] == (0x30000500u >> 8));
    assert(words[27] == (0x30000600u >> 8));
    assert(words[28] == (0x30000700u >> 8));
    /* End EXEC must have FLAG_END (bit 10). */
    assert(words[nwords - 1u] == ((0x2bu << 24) | (1u << 10)));

    /* Verify ITU-T H.265 7.4.3.3.1 deblocking default: enabled whenever
     * deblocking_filter_disabled == false, even when strong_intra_smoothing,
     * slice_sao_luma, and deblocking_filter_control_present are all false. */
    {
        struct avd_hevc_sps dblk_sps = sps_tbl[0];
        struct avd_hevc_pps dblk_pps = pps_tbl[0];
        struct avd_hevc_slice_hdr dblk_sh = sh;
        struct avd_hevc_slice_input dblk_si = { .hdr = &dblk_sh, .nal_iova = 0x10000000ULL, .nal_len = sl_len };
        struct avd_hevc_pack_params dblk_pp = pp;
        uint32_t dblk_words[2048];
        uint32_t dblk_nw = 0u, dblk_k = 0u;
        bool found_en = false, found_dis = false;

        dblk_sps.strong_intra_smoothing_enabled = false;
        dblk_pps.deblocking_filter_control_present = false;
        dblk_pps.deblocking_filter_override_enabled = false;
        dblk_sh.slice_sao_luma = false;
        dblk_sh.deblocking_filter_disabled = false;
        dblk_pp.sps = &dblk_sps;
        dblk_pp.pps = &dblk_pps;
        dblk_pp.slices = &dblk_si;

        assert(avd_hevc_pack_picture(&dblk_pp, dblk_words, 2048u, &dblk_nw, &dblk_k) == AVD_HEVC_OK);
        for (uint32_t i = 0; i < dblk_nw; ++i) {
            if ((dblk_words[i] >> 20) == 0x2dau) {
                assert((dblk_words[i] & (1u << 16)) != 0u);
                found_en = true;
            }
        }
        assert(found_en);

        dblk_sh.deblocking_filter_disabled = true;
        assert(avd_hevc_pack_picture(&dblk_pp, dblk_words, 2048u, &dblk_nw, &dblk_k) == AVD_HEVC_OK);
        for (uint32_t i = 0; i < dblk_nw; ++i) {
            if ((dblk_words[i] >> 20) == 0x2dau) {
                assert((dblk_words[i] & (1u << 16)) == 0u);
                found_dis = true;
            }
        }
        assert(found_dis);
    }

    /* Test scaling-list emission word count & non-intra P-slice with active ref. */
    sps_tbl[0].scaling_list_enabled = true;
    avd_hevc_default_scaling_matrix(&sps_tbl[0].scaling);
    pp.scaling = &sps_tbl[0].scaling;
    uint32_t nwords_scl = 0u;
    assert(avd_hevc_pack_picture(&pp, words, 2048u, &nwords_scl, &kicks) == AVD_HEVC_OK);
    /* Scaling lists add: 1 dims + 2 dc16 + 2 dc32 + 24 sc4 + 96 sc8 + 96 sc16 + 32 sc32 = 253 words vs 1 zero word (+252). */
    assert(nwords_scl == nwords + 252u);

    /* Non-intra P-slice with active ref DPB slot. */
    struct avd_hevc_dpb_slot slots[AVD_HEVC_MAX_SLOTS];
    memset(slots, 0, sizeof(slots));
    slots[0].in_use = true;
    slots[0].is_ref = true;
    slots[0].is_intra = false;
    slots[0].comp_iova = 0x21000000ULL;
    slots[0].mv_iova = 0x21800000ULL;
    struct avd_hevc_active_refs ar;
    memset(&ar, 0, sizeof(ar));
    memset(ar.ref_idx_l0, 0xff, sizeof(ar.ref_idx_l0));
    memset(ar.ref_idx_l1, 0xff, sizeof(ar.ref_idx_l1));
    ar.num_active = 1u;
    ar.dpb[0].slot = 0;
    ar.dpb[0].poc = 0;
    ar.dpb[0].comp_iova = 0x21000000ULL;
    ar.dpb[0].mv_iova = 0x21800000ULL;
    ar.ref_idx_l0[0] = 0u;

    uint32_t p_len = make_hevc_slice(sl_nal, AVD_HEVC_NAL_TRAIL_R, 0u,
                                     AVD_HEVC_SLICE_P, 1u, 0u, false, true, true, true,
                                     0u, NULL, payload, sizeof(payload));
    struct avd_hevc_slice_hdr psh;
    assert(avd_hevc_parse_slice_header(sl_nal, p_len, sps_tbl, pps_tbl, NULL, &psh) == AVD_HEVC_OK);
    si.hdr = &psh;
    si.nal_len = p_len;
    pp.is_idr = false;
    pp.cur_poc = 1;
    pp.refs = &ar;
    pp.dpb_slots = slots;
    pp.scaling = NULL;
    sps_tbl[0].scaling_list_enabled = false;
    uint32_t nwords_p = 0u;
    assert(avd_hevc_pack_picture(&pp, words, 2048u, &nwords_p, &kicks) == AVD_HEVC_OK);
    assert((words[1] & (1u << 13)) == 0u); /* non-intra */
    assert(nwords_p > nwords); /* stream_refs + OP_REF + col_mv */

    printf("[OK] test_t6000_rev4_layout_and_packing\n");
}

static void test_tiles_layout_and_pack(void)
{
    uint8_t sps_nal[1024], pps_nal[1024];
    uint32_t sps_len = make_hevc_sps(sps_nal, 0u, 1280u, 720u, 0u, 0u,
                                     3u, 0u, false, false, false, false, false);
    uint32_t pps_len = make_hevc_pps(pps_nal, 0u, 0u, true, 1u, 1u,
                                     false, false, false, true);
    struct avd_hevc_sps sps_tbl[AVD_HEVC_MAX_SPS];
    struct avd_hevc_pps pps_tbl[AVD_HEVC_MAX_PPS];
    memset(sps_tbl, 0, sizeof(sps_tbl));
    memset(pps_tbl, 0, sizeof(pps_tbl));
    assert(avd_hevc_parse_sps(sps_nal, sps_len, &sps_tbl[0]) == AVD_HEVC_OK);
    assert(avd_hevc_parse_pps(pps_nal, pps_len, sps_tbl, &pps_tbl[0]) == AVD_HEVC_OK);
    assert(pps_tbl[0].tiles_enabled && pps_tbl[0].num_tile_columns_minus1 == 1u &&
           pps_tbl[0].num_tile_rows_minus1 == 1u);

    struct avd_hevc_tile_info ti;
    uint32_t rs_to_ts[240], tile_ids[240];
    assert(avd_hevc_compute_tiles(&sps_tbl[0], &pps_tbl[0], &ti, rs_to_ts, tile_ids, 240u) == AVD_HEVC_OK);
    assert(ti.pic_in_ctbs_w == 20u && ti.pic_in_ctbs_h == 12u);
    assert(ti.col_width[0] == 10u && ti.col_width[1] == 10u);
    assert(ti.row_height[0] == 6u && ti.row_height[1] == 6u);
    assert(ti.tile_ids[rs_to_ts[0]] == 0u);
    assert(ti.tile_ids[rs_to_ts[10]] == 1u);
    assert(ti.tile_ids[rs_to_ts[6u * 20u]] == 2u);
    assert(ti.tile_ids[rs_to_ts[6u * 20u + 10u]] == 3u);

    printf("[OK] test_tiles_layout_and_pack\n");
}

static void test_dpb_reset_preserves_slot_iovas(void)
{
    struct avd_hevc_dpb dpb;
    avd_hevc_dpb_init(&dpb);
    for (uint32_t i = 0; i < AVD_HEVC_MAX_SLOTS; ++i) {
        dpb.slots[i].comp_iova = 0x10000000ULL + (uint64_t)i * 0x100000ULL;
        dpb.slots[i].mv_iova = 0x20000000ULL + (uint64_t)i * 0x10000ULL;
        dpb.slots[i].in_use = true;
        dpb.slots[i].is_ref = true;
        dpb.slots[i].needed_for_output = true;
        dpb.slots[i].poc = 12 + (int32_t)i;
    }
    dpb.has_prev_tid0 = true;
    dpb.prev_tid0_poc_msb = 32;
    dpb.prev_tid0_poc_lsb = 8;
    dpb.first_pic_after_eos = false;
    dpb.cur_slot = 2;

    avd_hevc_dpb_reset(&dpb);

    for (uint32_t i = 0; i < AVD_HEVC_MAX_SLOTS; ++i) {
        assert(dpb.slots[i].comp_iova == 0x10000000ULL + (uint64_t)i * 0x100000ULL);
        assert(dpb.slots[i].mv_iova == 0x20000000ULL + (uint64_t)i * 0x10000ULL);
        assert(!dpb.slots[i].in_use);
        assert(!dpb.slots[i].is_ref);
        assert(!dpb.slots[i].needed_for_output);
        assert(dpb.slots[i].poc == 0);
    }
    assert(!dpb.has_prev_tid0);
    assert(dpb.prev_tid0_poc_msb == 0);
    assert(dpb.prev_tid0_poc_lsb == 0);
    assert(dpb.first_pic_after_eos);
    assert(dpb.cur_slot == -1);

    printf("[OK] test_dpb_reset_preserves_slot_iovas\n");
}

int main(void)
{
    test_annexb_and_hvcc_split();
    test_sps_pps_hvcc_and_slice_parsing();
    test_dpb_reorder_and_poc_wrap();
    test_dpb_reset_preserves_slot_iovas();
    test_t6000_rev4_layout_and_packing();
    test_tiles_layout_and_pack();
    printf("ALL HEVC HOST TESTS PASSED\n");
    return 0;
}
