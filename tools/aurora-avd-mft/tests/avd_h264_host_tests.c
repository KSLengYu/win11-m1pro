/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_h264_host_tests.c - Host unit tests for H.264 parser, DPB, and AVD packer.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "avd_h264_bitstream.h"
#include "avd_h264_dpb.h"
#include "avd_h264_pack.h"

#include "../../../Glass/drivers/AppleAvd/tools/avd-test-vec.h"

/* Minimal bitwriter for constructing synthetic H.264 NALUs in unit tests. */
struct bw {
    uint8_t  buf[512];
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
    unsigned int bits = 0;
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

static uint32_t bw_finish_rbsp(struct bw *b)
{
    bw_put_bit(b, 1u);
    while (b->bit_pos % 8u != 0u)
        bw_put_bit(b, 0u);
    return b->bit_pos / 8u;
}

static uint32_t make_sps(uint8_t *out, uint8_t profile, uint8_t level,
                         uint32_t w_mbs, uint32_t h_mbs,
                         uint32_t poc_type, uint32_t max_refs,
                         uint32_t crop_right, uint32_t crop_bottom,
                         bool has_vui_reorder, uint32_t reorder,
                         uint8_t chroma_idc, uint8_t bit_depth_m8,
                         bool frame_mbs_only, uint8_t constraint_flags)
{
    struct bw b;
    bw_init(&b);
    bw_put_bits(&b, 0x67u, 8); /* SPS */
    bw_put_bits(&b, profile, 8);
    bw_put_bits(&b, constraint_flags, 8);
    bw_put_bits(&b, level, 8);
    bw_put_ue(&b, 0u); /* sps_id */
    if (profile == 100u || profile == 110u || profile == 122u) {
        bw_put_ue(&b, chroma_idc);
        if (chroma_idc == 3u)
            bw_put_bit(&b, 0u);
        bw_put_ue(&b, bit_depth_m8);
        bw_put_ue(&b, bit_depth_m8);
        bw_put_bit(&b, 0u); /* qpprime_y_zero_transform_bypass */
        bw_put_bit(&b, 0u); /* seq_scaling_matrix_present */
    }
    bw_put_ue(&b, 0u); /* log2_max_frame_num_minus4 = 0 -> max=16 */
    bw_put_ue(&b, poc_type);
    if (poc_type == 0u)
        bw_put_ue(&b, 0u); /* log2_max_pic_order_cnt_lsb_minus4 = 0 -> max=16 */
    bw_put_ue(&b, max_refs);
    bw_put_bit(&b, 0u); /* gaps_in_frame_num_allowed */
    bw_put_ue(&b, w_mbs - 1u);
    bw_put_ue(&b, h_mbs - 1u);
    bw_put_bit(&b, frame_mbs_only ? 1u : 0u);
    if (!frame_mbs_only)
        bw_put_bit(&b, 0u); /* mb_adaptive_frame_field */
    bw_put_bit(&b, 1u); /* direct_8x8_inference */
    if (crop_right || crop_bottom) {
        bw_put_bit(&b, 1u);
        bw_put_ue(&b, 0u);
        bw_put_ue(&b, crop_right);
        bw_put_ue(&b, 0u);
        bw_put_ue(&b, crop_bottom);
    } else {
        bw_put_bit(&b, 0u);
    }
    if (has_vui_reorder) {
        bw_put_bit(&b, 1u); /* vui_present */
        bw_put_bit(&b, 0u); /* aspect_ratio */
        bw_put_bit(&b, 0u); /* overscan */
        bw_put_bit(&b, 0u); /* video_signal */
        bw_put_bit(&b, 0u); /* chroma_loc */
        bw_put_bit(&b, 0u); /* timing */
        bw_put_bit(&b, 0u); /* nal_hrd */
        bw_put_bit(&b, 0u); /* vcl_hrd */
        bw_put_bit(&b, 0u); /* pic_struct */
        bw_put_bit(&b, 1u); /* bitstream_restriction */
        bw_put_bit(&b, 1u); /* mv_over_pic_boundaries */
        bw_put_ue(&b, 0u);
        bw_put_ue(&b, 0u);
        bw_put_ue(&b, 10u);
        bw_put_ue(&b, 10u);
        bw_put_ue(&b, reorder);
        bw_put_ue(&b, max_refs);
    } else {
        bw_put_bit(&b, 0u);
    }
    uint32_t n = bw_finish_rbsp(&b);
    memcpy(out, b.buf, n);
    return n;
}

static uint32_t make_pps(uint8_t *out, bool cabac, bool transform_8x8,
                         int8_t qp_m26, int8_t cb_off, int8_t cr_off,
                         bool deblk_ctrl, uint8_t num_slice_groups_m1,
                         bool weighted_pred, uint8_t weighted_bipred_idc,
                         bool pic_scaling_present)
{
    struct bw b;
    bw_init(&b);
    bw_put_bits(&b, 0x68u, 8); /* PPS */
    bw_put_ue(&b, 0u); /* pps_id */
    bw_put_ue(&b, 0u); /* sps_id */
    bw_put_bit(&b, cabac ? 1u : 0u);
    bw_put_bit(&b, 0u); /* bottom_field_pic_order */
    bw_put_ue(&b, num_slice_groups_m1);
    bw_put_ue(&b, 0u); /* num_ref_idx_l0_default_active_minus1 */
    bw_put_ue(&b, 0u); /* num_ref_idx_l1_default_active_minus1 */
    bw_put_bit(&b, weighted_pred ? 1u : 0u);
    bw_put_bits(&b, weighted_bipred_idc, 2);
    bw_put_se(&b, qp_m26);
    bw_put_se(&b, qp_m26);
    bw_put_se(&b, cb_off);
    bw_put_bit(&b, deblk_ctrl ? 1u : 0u);
    bw_put_bit(&b, 0u); /* constrained_intra_pred */
    bw_put_bit(&b, 0u); /* redundant_pic_cnt */
    if (transform_8x8 || pic_scaling_present || cr_off != cb_off) {
        bw_put_bit(&b, transform_8x8 ? 1u : 0u);
        bw_put_bit(&b, pic_scaling_present ? 1u : 0u);
        if (pic_scaling_present) {
            /* 6x 4x4 + 2x 8x8 */
            uint32_t cnt = 6u + (transform_8x8 ? 2u : 0u);
            for (uint32_t i = 0; i < cnt; ++i) {
                if (i == 0u) {
                    /* present, non-flat: first delta = +4 -> val 12 */
                    bw_put_bit(&b, 1u);
                    bw_put_se(&b, 4);
                    for (uint32_t j = 1; j < 16u; ++j)
                        bw_put_se(&b, 0);
                } else {
                    bw_put_bit(&b, 0u);
                }
            }
        }
        bw_put_se(&b, cr_off);
    }
    uint32_t n = bw_finish_rbsp(&b);
    memcpy(out, b.buf, n);
    return n;
}

static void test_golden_vector_pack_matches_avd_test(void)
{
    uint8_t sps_nal[64], pps_nal[64];
    struct avd_h264_sps sps_tbl[AVD_H264_MAX_SPS];
    struct avd_h264_pps pps_tbl[AVD_H264_MAX_PPS];
    memset(sps_tbl, 0, sizeof(sps_tbl));
    memset(pps_tbl, 0, sizeof(pps_tbl));

    uint32_t sps_len = make_sps(sps_nal, 100u, 30u, 8u, 8u, 2u, 4u, 0u, 0u,
                                false, 0u, 1u, 0u, true, 0u);
    uint32_t pps_len = make_pps(pps_nal, true, true, -3, -2, -2, true, 0u,
                                false, 0u, false);

    assert(avd_h264_parse_sps(sps_nal, sps_len, &sps_tbl[0]) == AVD_H264_OK);
    assert(avd_h264_parse_pps(pps_nal, pps_len, sps_tbl, &pps_tbl[0]) == AVD_H264_OK);
    assert(sps_tbl[0].coded_w == 128u && sps_tbl[0].coded_h == 128u);
    assert(pps_tbl[0].transform_8x8_mode == true);
    assert(pps_tbl[0].entropy_coding_mode == true);

    struct avd_h264_slice_hdr sl;
    uint8_t sps_id = 0xffu;
    int rc = avd_h264_parse_slice_header(g_AvdVecH264Idr,
                                         sizeof(g_AvdVecH264Idr),
                                         3u, 5u, sps_tbl, pps_tbl, &sl, &sps_id);
    assert(rc == AVD_H264_OK);
    assert(sps_id == 0u);
    assert(sl.is_idr == true);
    assert(sl.slice_type == AVD_H264_SLICE_I);
    assert(sl.slice_data_off == AVD_VEC_SLICE_DATA_OFF);
    assert(sl.slice_bit_off == 0u);
    assert(26 + pps_tbl[0].pic_init_qp_minus26 + sl.slice_qp_delta == (int)AVD_VEC_QP);
    assert(sl.slice_alpha_c0_offset_div2 == AVD_VEC_ALPHA_DIV2);
    assert(sl.slice_beta_offset_div2 == AVD_VEC_BETA_DIV2);

    /* Pack with T6000 quirks (LSR | NO_PIPE_STATE) and compare word-for-word against avd-test.c */
    const uint64_t slice_iova = 0x00100000ULL;
    const uint64_t dst_iova   = 0x00200000ULL;
    const uint64_t scr_iova   = 0x00300000ULL;
    const uint32_t w = 128u, h = 128u, bpl = 128u;
    struct avd_h264_comp comp;
    avd_h264_fill_comp_420_8bit(w, h, &comp);

    uint64_t y_iova = dst_iova;
    uint64_t uv_iova = y_iova + (uint64_t)bpl * h;
    uint64_t comp_iova = y_iova + (((bpl * h * 3u / 2u) + 255u) & ~255u);
    uint64_t above_info_iova    = scr_iova + 0x0000u;
    uint64_t ip_above_iova      = scr_iova + 0x2000u;
    uint64_t lf_above_iova      = scr_iova + 0x4000u;
    uint64_t lf_above_info_iova = scr_iova + 0x8000u;

    uint32_t expected[64];
    uint32_t en = 0;
    expected[en++] = 0x2b000200u;
    expected[en++] = 0x2db00000u | (1u << 12) | (1u << 13) | 0x2e0u;
    expected[en++] = (1u << 24);
    expected[en++] = ((h - 1u) << 16) | (w - 1u);
    expected[en++] = 0u;
    expected[en++] = (((h - 1u) >> 3) << 16) | ((w - 1u) >> 3);
    expected[en++] = (1u << 24) | (1u << 13) | (1u << 11) | (1u << 7) | 1u;
    expected[en++] = (1u << 20);
    expected[en++] = (((uint32_t)AVD_VEC_CB_QP_OFF & 0x1fu) << 5) |
                     ((uint32_t)AVD_VEC_CR_QP_OFF & 0x1fu);
    expected[en++] = (1u << 20) | (1u << 21) | 10u;
    expected[en++] = 0u;
    expected[en++] = 0u;
    expected[en++] = (uint32_t)(above_info_iova >> 8);
    expected[en++] = 0u;
    expected[en++] = 0u;
    expected[en++] = (uint32_t)(ip_above_iova >> 8);
    expected[en++] = (uint32_t)(lf_above_iova >> 8);
    expected[en++] = (uint32_t)(lf_above_info_iova >> 8);
    expected[en++] = 0u;
    for (int i = 0; i < 4; ++i)
        expected[en++] = (uint32_t)((comp_iova + comp.offsets[i]) >> 7);
    expected[en++] = (uint32_t)(y_iova >> 8);
    expected[en++] = bpl >> 4;
    expected[en++] = (uint32_t)(uv_iova >> 8);
    expected[en++] = bpl >> 4;
    expected[en++] = 0u;
    expected[en++] = ((h - 1u) << 16) | (w - 1u);
    expected[en++] = 0u;

    uint64_t slc_va = slice_iova + AVD_VEC_SLICE_DATA_OFF;
    uint32_t slc_len = (uint32_t)sizeof(g_AvdVecH264Idr) - AVD_VEC_SLICE_DATA_OFF;
    expected[en++] = 0x2d800000u | (uint32_t)((slc_va >> 32) & 0x1fffu);
    expected[en++] = (uint32_t)(slc_va & 0xffffffffu);
    expected[en++] = slc_len;
    expected[en++] = 0x2c000000u;
    expected[en++] = 0x2d900000u | (AVD_VEC_QP << 10);
    expected[en++] = 0x2da00000u | (1u << 17) | (1u << 16) |
                     (((uint32_t)AVD_VEC_BETA_DIV2 & 0xfu) << 12) |
                     (((uint32_t)AVD_VEC_ALPHA_DIV2 & 0xfu) << 8);
    expected[en++] = 0x2a000000u;
    expected[en++] = (((h / 16u) - 1u) << 12) | ((w / 16u) - 1u);
    expected[en++] = 0x2d000000u | (1u << 17);
    expected[en++] = 0x2b000400u;

    struct avd_h264_slice_input si = {
        .hdr = &sl,
        .refs = NULL,
        .coded_iova = slc_va,
        .coded_len = slc_len,
        .col_mv_iova = 0u,
    };
    struct avd_h264_pack_params pp = {
        .sps = &sps_tbl[0],
        .pps = &pps_tbl[0],
        .quirks = AVD_H264_QUIRK_LSR | AVD_H264_QUIRK_NO_PIPE_STATE,
        .cur_poc = 0,
        .is_idr = true,
        .y_iova = y_iova,
        .uv_iova = uv_iova,
        .y_stride = bpl,
        .comp_iova = comp_iova,
        .mv_iova = 0u,
        .above_info_iova = above_info_iova,
        .pipe_state_iova = 0u,
        .ip_above_iova = ip_above_iova,
        .lf_above_iova = lf_above_iova,
        .lf_above_info_iova = lf_above_info_iova,
        .mv_above_info_iova = 0u,
        .comp = &comp,
        .num_refs = 0u,
        .refs_dpb = NULL,
        .dpb_slots = NULL,
        .num_slices = 1u,
        .slices = &si,
    };
    uint32_t got[64];
    uint32_t gn = 0;
    assert(avd_h264_pack_picture(&pp, got, 64u, &gn) == AVD_H264_OK);
    assert(gn == en);
    for (uint32_t i = 0; i < en; ++i) {
        if (got[i] != expected[i]) {
            fprintf(stderr, "MISMATCH at word %u: got=0x%08x expected=0x%08x\n",
                    i, got[i], expected[i]);
            abort();
        }
    }
    printf("PASS: golden vector word-for-word match (%u words)\n", gn);
}

static void test_annexb_avcc_and_avcc_config(void)
{
    uint8_t sps_nal[64], pps_nal[64];
    uint32_t slen = make_sps(sps_nal, 100u, 40u, 120u, 68u, 0u, 4u, 0u, 4u,
                             true, 2u, 1u, 0u, true, 0u);
    uint32_t plen = make_pps(pps_nal, true, true, 0, 0, 0, true, 0u, false, 0u, false);

    /* Annex-B stream with 4-byte + 3-byte start codes */
    uint8_t annexb[256];
    uint32_t p = 0;
    annexb[p++] = 0; annexb[p++] = 0; annexb[p++] = 0; annexb[p++] = 1;
    memcpy(annexb + p, sps_nal, slen); p += slen;
    annexb[p++] = 0; annexb[p++] = 0; annexb[p++] = 1;
    memcpy(annexb + p, pps_nal, plen); p += plen;

    uint32_t cur = 0;
    struct avd_h264_nalu n;
    assert(avd_h264_next_nalu_annexb(annexb, p, &cur, &n) == 1);
    assert(n.nal_unit_type == 7u && n.len == slen);
    assert(avd_h264_next_nalu_annexb(annexb, p, &cur, &n) == 1);
    assert(n.nal_unit_type == 8u && n.len == plen);
    assert(avd_h264_next_nalu_annexb(annexb, p, &cur, &n) == 0);

    /* Build avcC config record */
    uint8_t avcc[256];
    uint32_t a = 0;
    avcc[a++] = 1u; /* configurationVersion */
    avcc[a++] = 100u; avcc[a++] = 0u; avcc[a++] = 40u;
    avcc[a++] = 0xffu; /* lengthSizeMinusOne = 3 -> 4 bytes */
    avcc[a++] = 0xe1u; /* numSPS = 1 */
    avcc[a++] = (uint8_t)(slen >> 8); avcc[a++] = (uint8_t)(slen & 0xffu);
    memcpy(avcc + a, sps_nal, slen); a += slen;
    avcc[a++] = 1u; /* numPPS = 1 */
    avcc[a++] = (uint8_t)(plen >> 8); avcc[a++] = (uint8_t)(plen & 0xffu);
    memcpy(avcc + a, pps_nal, plen); a += plen;

    struct avd_h264_sps sps_tbl[AVD_H264_MAX_SPS];
    struct avd_h264_pps pps_tbl[AVD_H264_MAX_PPS];
    memset(sps_tbl, 0, sizeof(sps_tbl));
    memset(pps_tbl, 0, sizeof(pps_tbl));
    uint8_t nls = 0;
    assert(avd_h264_parse_avcc_extradata(avcc, a, &nls, sps_tbl, pps_tbl) == AVD_H264_OK);
    assert(nls == 4u);
    assert(sps_tbl[0].coded_w == 1920u && sps_tbl[0].coded_h == 1088u);
    assert(sps_tbl[0].disp_w == 1920u && sps_tbl[0].disp_h == 1080u);
    assert(sps_tbl[0].vui_bitstream_restriction_present);
    assert(sps_tbl[0].vui_max_num_reorder_frames == 2u);

    /* AVCC 4-byte length-prefixed buffer */
    uint8_t sample[256];
    uint32_t sp = 0;
    sample[sp++] = 0; sample[sp++] = 0; sample[sp++] = (uint8_t)(slen >> 8); sample[sp++] = (uint8_t)slen;
    memcpy(sample + sp, sps_nal, slen); sp += slen;
    sample[sp++] = 0; sample[sp++] = 0; sample[sp++] = (uint8_t)(plen >> 8); sample[sp++] = (uint8_t)plen;
    memcpy(sample + sp, pps_nal, plen); sp += plen;
    cur = 0;
    assert(avd_h264_next_nalu_avcc(sample, sp, 4u, &cur, &n) == 1 && n.nal_unit_type == 7u);
    assert(avd_h264_next_nalu_avcc(sample, sp, 4u, &cur, &n) == 1 && n.nal_unit_type == 8u);
    assert(avd_h264_next_nalu_avcc(sample, sp, 4u, &cur, &n) == 0);

    printf("PASS: Annex-B, AVCC, avcC, 1080p crop, VUI reorder\n");
}

static void test_reject_unsupported_profiles_and_fmo(void)
{
    uint8_t nal[64];
    struct avd_h264_sps sps_tbl[AVD_H264_MAX_SPS];
    struct avd_h264_pps pps;
    memset(sps_tbl, 0, sizeof(sps_tbl));

    /* 10-bit High10 */
    uint32_t n = make_sps(nal, 110u, 30u, 8u, 8u, 0u, 4u, 0u, 0u, false, 0u, 1u, 2u, true, 0u);
    assert(avd_h264_parse_sps(nal, n, &sps_tbl[0]) == AVD_H264_ERR_NOTSUP);

    /* 4:2:2 High422 */
    n = make_sps(nal, 122u, 30u, 8u, 8u, 0u, 4u, 0u, 0u, false, 0u, 2u, 0u, true, 0u);
    assert(avd_h264_parse_sps(nal, n, &sps_tbl[0]) == AVD_H264_ERR_NOTSUP);

    /* Interlaced */
    n = make_sps(nal, 100u, 30u, 8u, 8u, 0u, 4u, 0u, 0u, false, 0u, 1u, 0u, false, 0u);
    assert(avd_h264_parse_sps(nal, n, &sps_tbl[0]) == AVD_H264_ERR_NOTSUP);

    /* Valid SPS + FMO PPS */
    n = make_sps(nal, 100u, 30u, 8u, 8u, 0u, 4u, 0u, 0u, false, 0u, 1u, 0u, true, 0u);
    assert(avd_h264_parse_sps(nal, n, &sps_tbl[0]) == AVD_H264_OK);
    n = make_pps(nal, true, true, 0, 0, 0, true, 1u, false, 0u, false);
    assert(avd_h264_parse_pps(nal, n, sps_tbl, &pps) == AVD_H264_ERR_NOTSUP);

    /* Non-flat scaling matrix PPS */
    n = make_pps(nal, true, true, 0, 0, 0, true, 0u, false, 0u, true);
    assert(avd_h264_parse_pps(nal, n, sps_tbl, &pps) == AVD_H264_OK);
    assert(pps.scaling_matrix_present == true);
    assert(!avd_h264_scaling_is_flat(&pps, &pps.scaling));
    assert(pps.scaling.list_4x4[0][0] == 12u);

    printf("PASS: reject 10-bit/4:2:2/interlaced/FMO + non-flat scaling\n");
}

static void test_dpb_poc_reorder_b_refs_and_mmco(void)
{
    struct avd_h264_dpb dpb;
    avd_h264_dpb_init(&dpb);

    uint8_t sps_nal[64];
    uint32_t slen = make_sps(sps_nal, 100u, 31u, 80u, 45u, 0u, 2u, 0u, 0u,
                             true, 2u, 1u, 0u, true, 0u);
    assert(avd_h264_parse_sps(sps_nal, slen, &dpb.sps[0]) == AVD_H264_OK);
    const struct avd_h264_sps *sps = &dpb.sps[0];

    int bumped[8];
    uint32_t nb = 0;
    int slot = -1;
    int32_t msb = 0, fno = 0;

    /* Frame 0: IDR (POC 0, fn 0, ref) */
    struct avd_h264_slice_hdr s0 = {0};
    s0.is_idr = true; s0.nal_ref_idc = 3; s0.slice_type = AVD_H264_SLICE_I;
    int32_t p0 = avd_h264_dpb_compute_poc(&dpb, sps, &s0, &msb, &fno);
    assert(p0 == 0);
    assert(avd_h264_dpb_start_picture(&dpb, sps, &s0, p0, 0, 1, bumped, 8, &nb, &slot) == 0);
    dpb.slots[slot].comp_iova = 0x100000ULL;
    dpb.slots[slot].mv_iova = 0x180000ULL;
    assert(avd_h264_dpb_finish_picture(&dpb, sps, &s0, p0, msb, fno, bumped, 8, &nb) == 0);
    assert(nb == 0u);

    /* Frame 1: P (POC 4, fn 1, ref) */
    struct avd_h264_slice_hdr s1 = {0};
    s1.nal_ref_idc = 2; s1.slice_type = AVD_H264_SLICE_P; s1.frame_num = 1; s1.pic_order_cnt_lsb = 4;
    int32_t p1 = avd_h264_dpb_compute_poc(&dpb, sps, &s1, &msb, &fno);
    assert(p1 == 4);
    struct avd_h264_active_refs ar1;
    assert(avd_h264_dpb_build_ref_lists(&dpb, sps, &s1, p1, &ar1) == 0);
    assert(ar1.num_active == 1u && ar1.num_l0 == 1u && ar1.l0_hw_idx[0] == 0u);
    assert(avd_h264_dpb_start_picture(&dpb, sps, &s1, p1, 4, 1, bumped, 8, &nb, &slot) == 0);
    dpb.slots[slot].comp_iova = 0x200000ULL;
    dpb.slots[slot].mv_iova = 0x280000ULL;
    assert(avd_h264_dpb_finish_picture(&dpb, sps, &s1, p1, msb, fno, bumped, 8, &nb) == 0);
    assert(nb == 0u);

    /* Frame 2: B (POC 2, fn 2, non-ref) */
    struct avd_h264_slice_hdr s2 = {0};
    s2.nal_ref_idc = 0; s2.slice_type = AVD_H264_SLICE_B; s2.frame_num = 2; s2.pic_order_cnt_lsb = 2;
    s2.direct_spatial_mv_pred = true;
    int32_t p2 = avd_h264_dpb_compute_poc(&dpb, sps, &s2, &msb, &fno);
    assert(p2 == 2);
    struct avd_h264_active_refs ar2;
    assert(avd_h264_dpb_build_ref_lists(&dpb, sps, &s2, p2, &ar2) == 0);
    assert(ar2.num_active == 2u);
    /* L0[0] should be POC 0 (before), L1[0] should be POC 4 (after, non-intra) */
    assert(ar2.dpb[ar2.l0_hw_idx[0]].poc == 0);
    assert(ar2.dpb[ar2.l1_hw_idx[0]].poc == 4);
    assert(ar2.has_col && !ar2.col_is_intra);
    assert(avd_h264_dpb_start_picture(&dpb, sps, &s2, p2, 2, 1, bumped, 8, &nb, &slot) == 0);
    assert(avd_h264_dpb_finish_picture(&dpb, sps, &s2, p2, msb, fno, bumped, 8, &nb) == 0);
    assert(nb == 1u && dpb.slots[bumped[0]].poc == 0);

    /* Drain should emit POC 2 then POC 4 */
    nb = avd_h264_dpb_drain(&dpb, bumped, 8);
    assert(nb == 2u);
    assert(dpb.slots[bumped[0]].poc == 2);
    assert(dpb.slots[bumped[1]].poc == 4);

    /* Test POC type 0 MSB wraparound (prev_lsb=14, cur_lsb=2, max=16 -> msb=+16, poc=18) */
    dpb.prev_poc_msb = 0;
    dpb.prev_poc_lsb = 14;
    dpb.prev_ref_had_mmco5 = false;
    struct avd_h264_slice_hdr sw = {0};
    sw.pic_order_cnt_lsb = 2;
    int32_t pw = avd_h264_dpb_compute_poc(&dpb, sps, &sw, &msb, &fno);
    assert(msb == 16 && pw == 18);

    /* Test MMCO 5 resets POC and frame_num */
    avd_h264_dpb_flush(&dpb);
    struct avd_h264_slice_hdr sm = {0};
    sm.is_idr = true; sm.nal_ref_idc = 3; sm.slice_type = AVD_H264_SLICE_I;
    assert(avd_h264_dpb_start_picture(&dpb, sps, &sm, 0, 0, 1, bumped, 8, &nb, &slot) == 0);
    assert(avd_h264_dpb_finish_picture(&dpb, sps, &sm, 0, 0, 0, bumped, 8, &nb) == 0);
    struct avd_h264_slice_hdr sm5 = {0};
    sm5.nal_ref_idc = 3; sm5.slice_type = AVD_H264_SLICE_P; sm5.frame_num = 1; sm5.pic_order_cnt_lsb = 6;
    sm5.adaptive_ref_pic_marking = true; sm5.mmco_count = 1; sm5.mmco[0].op = 5;
    assert(avd_h264_dpb_start_picture(&dpb, sps, &sm5, 6, 6, 1, bumped, 8, &nb, &slot) == 0);
    assert(avd_h264_dpb_finish_picture(&dpb, sps, &sm5, 6, 0, 0, bumped, 8, &nb) == 0);
    assert(dpb.prev_ref_had_mmco5 == true && dpb.prev_frame_num == 0u && dpb.prev_poc_msb == 0);

    printf("PASS: DPB POC wrap, B-frame L0/L1, display reorder, MMCO 5\n");
}

static void test_pack_p_b_multislice_and_non_lsr(void)
{
    uint8_t sps_nal[64], pps_nal[64];
    struct avd_h264_sps sps;
    struct avd_h264_pps pps;
    uint32_t slen = make_sps(sps_nal, 100u, 31u, 16u, 16u, 0u, 2u, 0u, 0u,
                             false, 0u, 1u, 0u, true, 0u);
    uint32_t plen = make_pps(pps_nal, true, true, 0, -1, -2, true, 0u, false, 2u, true);
    assert(avd_h264_parse_sps(sps_nal, slen, &sps) == 0);
    assert(avd_h264_parse_pps(pps_nal, plen, &sps, &pps) == 0);

    struct avd_h264_comp comp;
    avd_h264_fill_comp_420_8bit(sps.coded_w, sps.coded_h, &comp);

    struct avd_h264_dpb_slot slots[AVD_H264_MAX_SLOTS];
    memset(slots, 0, sizeof(slots));
    slots[0].comp_iova = 0x500000ULL; slots[0].mv_iova = 0x580000ULL; slots[0].poc = 0; slots[0].is_intra_only = true;
    slots[1].comp_iova = 0x600000ULL; slots[1].mv_iova = 0x680000ULL; slots[1].poc = 4; slots[1].is_intra_only = false;

    struct avd_h264_active_refs ar;
    memset(&ar, 0, sizeof(ar));
    ar.num_active = 2;
    ar.dpb[0] = (struct avd_h264_ref_entry){ .slot = 0, .hw_idx = 0, .poc = 0, .is_intra_only = true };
    ar.dpb[1] = (struct avd_h264_ref_entry){ .slot = 1, .hw_idx = 1, .poc = 4, .is_intra_only = false };
    ar.num_l0 = 1; ar.l0_hw_idx[0] = 0;
    ar.num_l1 = 1; ar.l1_hw_idx[0] = 1;
    ar.has_col = true; ar.col_slot = 1; ar.col_is_intra = false;

    struct avd_h264_slice_hdr sh[2];
    memset(sh, 0, sizeof(sh));
    sh[0].slice_type = AVD_H264_SLICE_B; sh[0].first_mb_in_slice = 0;
    sh[0].direct_spatial_mv_pred = true; sh[0].slice_alpha_c0_offset_div2 = -1; sh[0].slice_beta_offset_div2 = -2;
    sh[1].slice_type = AVD_H264_SLICE_B; sh[1].first_mb_in_slice = 128;
    sh[1].direct_spatial_mv_pred = false;

    struct avd_h264_slice_input si[2] = {
        { .hdr = &sh[0], .refs = &ar, .coded_iova = 0x700000ULL, .coded_len = 500u, .col_mv_iova = 0x680000ULL },
        { .hdr = &sh[1], .refs = &ar, .coded_iova = 0x700200ULL, .coded_len = 600u, .col_mv_iova = 0x680000ULL },
    };

    struct avd_h264_pack_params pp = {
        .sps = &sps, .pps = &pps,
        .quirks = AVD_H264_QUIRK_LSR | AVD_H264_QUIRK_NO_PIPE_STATE,
        .cur_poc = 2, .is_idr = false,
        .y_iova = 0x800000ULL, .uv_iova = 0x820000ULL, .y_stride = sps.coded_w,
        .comp_iova = 0x840000ULL, .mv_iova = 0x880000ULL,
        .above_info_iova = 0x900000ULL, .ip_above_iova = 0x901000ULL,
        .lf_above_iova = 0x902000ULL, .lf_above_info_iova = 0x903000ULL,
        .mv_above_info_iova = 0x904000ULL,
        .comp = &comp, .num_refs = 2, .refs_dpb = ar.dpb, .dpb_slots = slots,
        .num_slices = 2, .slices = si,
    };

    uint32_t words[512];
    uint32_t n = 0;
    assert(avd_h264_pack_picture(&pp, words, 512u, &n) == AVD_H264_OK);
    assert(words[0] == 0x2b000200u);
    assert(words[n - 1u] == 0x2b000400u);
    /* Verify intermediate continuation EXEC word (0x2b000000) exists */
    bool found_cont = false, found_def_weights = false, found_b_col_mv = false;
    bool found_neg_dblk_clean = false;
    for (uint32_t i = 0; i < n; ++i) {
        if (words[i] == 0x2b000000u) found_cont = true;
        if (words[i] == (0x2dd00000u | (1u << 7) | (5u << 3) | 5u)) found_def_weights = true;
        if (words[i] == (uint32_t)(0x680000ULL >> 8)) found_b_col_mv = true;
        /* alpha=-1 (0xf), beta=-2 (0xe), EN=1 (bit16), FULL_EN=1 (bit17) */
        if (words[i] == (0x2da00000u | (1u << 17) | (1u << 16) | (0xeu << 12) | (0xfu << 8)))
            found_neg_dblk_clean = true;
    }
    assert(found_cont && found_def_weights && found_b_col_mv && found_neg_dblk_clean);

    /* B-slice with col_intra=1 must omit mv_color_addr */
    ar.col_is_intra = true;
    uint32_t n_intra_col = 0;
    assert(avd_h264_pack_picture(&pp, words, 512u, &n_intra_col) == AVD_H264_OK);
    assert(n_intra_col == n - 2u); /* 1 omitted address word per slice x 2 slices */

    /* Non-LSR mode emits 64-bit addresses and pipe_state word */
    pp.quirks = 0u;
    pp.pipe_state_iova = 0x905000ULL;
    uint32_t n_non_lsr = 0;
    assert(avd_h264_pack_picture(&pp, words, 512u, &n_non_lsr) == AVD_H264_OK);
    assert(n_non_lsr > n);

    printf("PASS: B-slice multi-slice pack, col_intra, weights, neg dblk, non-LSR\n");
}

int main(void)
{
    test_golden_vector_pack_matches_avd_test();
    test_annexb_avcc_and_avcc_config();
    test_reject_unsupported_profiles_and_fmo();
    test_dpb_poc_reorder_b_refs_and_mmco();
    test_pack_p_b_multislice_and_non_lsr();
    printf("ALL HOST TESTS PASSED\n");
    return 0;
}
