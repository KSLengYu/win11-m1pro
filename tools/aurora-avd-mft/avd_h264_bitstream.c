/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_h264_bitstream.c - H.264 Annex-B / AVCC framing and SPS/PPS/slice parser.
 *
 * Ported from aurora-silicon/linux drivers/media/platform/apple/avd/avd-h264-parse.c
 * (GPL-2.0) and extended with full ITU-T H.264 SPS/PPS/VUI/avcC parsing.
 */

#include "avd_h264_bitstream.h"

#include <string.h>

static const uint8_t g_zigzag_4x4[16] = {
     0,  1,  4,  8,
     5,  2,  3,  6,
     9, 12, 13, 10,
     7, 11, 14, 15,
};

static const uint8_t g_zigzag_8x8[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63,
};

/* ITU-T H.264 Table 7-3 / 7-4 default scaling lists (in raster order). */
static const uint8_t g_default_4x4_intra[16] = {
     6, 13, 20, 28,
    13, 20, 28, 32,
    20, 28, 32, 37,
    28, 32, 37, 42,
};

static const uint8_t g_default_4x4_inter[16] = {
    10, 14, 20, 24,
    14, 20, 24, 27,
    20, 24, 27, 30,
    24, 27, 30, 34,
};

static const uint8_t g_default_8x8_intra[64] = {
     6, 10, 13, 16, 18, 23, 25, 27,
    10, 11, 16, 18, 23, 25, 27, 29,
    13, 16, 18, 23, 25, 27, 29, 31,
    16, 18, 23, 25, 27, 29, 31, 33,
    18, 23, 25, 27, 29, 31, 33, 36,
    23, 25, 27, 29, 31, 33, 36, 38,
    25, 27, 29, 31, 33, 36, 38, 40,
    27, 29, 31, 33, 36, 38, 40, 42,
};

static const uint8_t g_default_8x8_inter[64] = {
     9, 13, 15, 17, 19, 21, 22, 24,
    13, 13, 17, 19, 21, 22, 24, 25,
    15, 17, 19, 21, 22, 24, 25, 27,
    17, 19, 21, 22, 24, 25, 27, 28,
    19, 21, 22, 24, 25, 27, 28, 30,
    21, 22, 24, 25, 27, 28, 30, 32,
    22, 24, 25, 27, 28, 30, 32, 33,
    24, 25, 27, 28, 30, 32, 33, 35,
};

void avd_h264_br_init(struct avd_h264_br *br, const uint8_t *data,
                      uint32_t len, uint32_t pos)
{
    br->data = data;
    br->len = len;
    br->pos = pos;
    br->rbsp_bits = 0;
    br->bit = 0;
    br->zeros = 0;
    br->err = false;
}

void avd_h264_br_skip_epb(struct avd_h264_br *br)
{
    if (br->bit == 0 && br->zeros >= 2 && br->pos < br->len &&
        br->data[br->pos] == 0x03u) {
        br->pos++;
        br->zeros = 0;
    }
}

uint32_t avd_h264_br_read_bit(struct avd_h264_br *br)
{
    uint32_t val;
    uint8_t b;

    if (br->err)
        return 0;

    if (br->bit == 0) {
        avd_h264_br_skip_epb(br);
        if (br->pos >= br->len) {
            br->err = true;
            return 0;
        }
        b = br->data[br->pos];
        if (b == 0x00u)
            br->zeros = (br->zeros < 2) ? (uint8_t)(br->zeros + 1) : 2u;
        else
            br->zeros = 0;
    } else {
        b = br->data[br->pos];
    }

    val = (b >> (7u - br->bit)) & 1u;
    br->rbsp_bits++;
    br->bit++;
    if (br->bit == 8u) {
        br->bit = 0;
        br->pos++;
    }
    return val;
}

uint32_t avd_h264_br_read_bits(struct avd_h264_br *br, unsigned int n)
{
    uint32_t val = 0;

    if (n == 0)
        return 0;
    if (n > 32u) {
        br->err = true;
        return 0;
    }
    while (n--)
        val = (val << 1) | avd_h264_br_read_bit(br);
    return val;
}

uint32_t avd_h264_br_read_ue(struct avd_h264_br *br)
{
    unsigned int zeros = 0;
    uint32_t suffix;

    while (!br->err && !avd_h264_br_read_bit(br)) {
        zeros++;
        if (zeros >= 32u) {
            br->err = true;
            return 0;
        }
    }
    if (br->err || zeros == 0)
        return 0;

    suffix = avd_h264_br_read_bits(br, zeros);
    if (br->err)
        return 0;

    if (zeros == 31u) {
        if (suffix > (1u << 31)) {
            br->err = true;
            return 0;
        }
        return ((1u << 31) - 1u) + suffix;
    }

    return ((1u << zeros) - 1u) + suffix;
}

int32_t avd_h264_br_read_se(struct avd_h264_br *br)
{
    uint32_t code = avd_h264_br_read_ue(br);

    if (br->err)
        return 0;
    if (code == UINT32_MAX) {
        br->err = true;
        return 0;
    }
    if (code & 1u)
        return (int32_t)((code >> 1) + 1u);
    return -(int32_t)(code >> 1);
}

bool avd_h264_br_more_rbsp_data(const struct avd_h264_br *br)
{
    struct avd_h264_br tmp = *br;
    uint32_t count = 0;
    int32_t last_one = -1;

    if (tmp.err)
        return false;

    while (!tmp.err) {
        uint32_t b = avd_h264_br_read_bit(&tmp);
        if (tmp.err)
            break;
        if (b)
            last_one = (int32_t)count;
        count++;
    }
    /* Stop bit is the last '1' bit in the remaining RBSP.
     * More data exists iff there is at least one bit before that stop bit. */
    return count > 0u && last_one > 0;
}

int avd_h264_next_nalu_annexb(const uint8_t *buf, uint32_t len,
                              uint32_t *cursor, struct avd_h264_nalu *nalu)
{
    uint32_t pos;

    if (!cursor || !nalu)
        return AVD_H264_ERR_INVAL;
    if (!buf)
        return len ? AVD_H264_ERR_INVAL : 0;

    pos = *cursor;
    while (pos < len) {
        uint32_t zeros = 0;
        uint32_t nal_start, end, i;
        uint8_t hdr, nal_type;

        while (pos < len && buf[pos] == 0x00u) {
            zeros++;
            pos++;
        }
        if (pos == len) {
            *cursor = len;
            return 0;
        }
        if (zeros < 2u || buf[pos] != 0x01u)
            return AVD_H264_ERR_INVAL;

        nal_start = pos + 1u;
        if (nal_start >= len)
            return AVD_H264_ERR_INVAL;

        end = len;
        i = nal_start;
        while (len >= 3u && i <= len - 3u) {
            if (buf[i + 2u] > 0x01u) {
                i += 3u;
                continue;
            }
            if (buf[i + 2u] == 0x01u && buf[i] == 0x00u && buf[i + 1u] == 0x00u) {
                end = i;
                break;
            }
            i++;
        }

        *cursor = end;
        pos = end;

        while (end > nal_start && buf[end - 1u] == 0x00u)
            end--;
        if (end == nal_start)
            return AVD_H264_ERR_INVAL;

        hdr = buf[nal_start];
        if (hdr & 0x80u)
            return AVD_H264_ERR_INVAL;

        nal_type = hdr & 0x1fu;
        if (nal_type == 0u ||
            (nal_type >= AVD_H264_NAL_DPA && nal_type <= AVD_H264_NAL_DPC) ||
            nal_type == AVD_H264_NAL_PREFIX ||
            nal_type == AVD_H264_NAL_EXT_SLICE) {
            return AVD_H264_ERR_NOTSUP;
        }

        nalu->off = nal_start;
        nalu->len = end - nal_start;
        nalu->nal_ref_idc = (uint8_t)((hdr >> 5) & 0x03u);
        nalu->nal_unit_type = nal_type;
        return 1;
    }

    *cursor = len;
    return 0;
}

int avd_h264_next_nalu_avcc(const uint8_t *buf, uint32_t len,
                            uint8_t nal_len_size, uint32_t *cursor,
                            struct avd_h264_nalu *nalu)
{
    uint32_t pos;

    if (!cursor || !nalu || (nal_len_size != 1u && nal_len_size != 2u && nal_len_size != 4u))
        return AVD_H264_ERR_INVAL;
    if (!buf)
        return len ? AVD_H264_ERR_INVAL : 0;

    pos = *cursor;
    while (pos < len) {
        if (len - pos < nal_len_size)
            return AVD_H264_ERR_INVAL;

        uint32_t nlen = 0;
        for (uint8_t k = 0; k < nal_len_size; ++k)
            nlen = (nlen << 8) | buf[pos + k];
        pos += nal_len_size;

        if (nlen == 0u) {
            *cursor = pos;
            continue;
        }
        if (nlen > len - pos)
            return AVD_H264_ERR_INVAL;

        uint32_t end = pos + nlen;
        *cursor = end;

        while (end > pos && buf[end - 1u] == 0x00u)
            end--;
        if (end == pos)
            continue;

        uint8_t hdr = buf[pos];
        if (hdr & 0x80u)
            return AVD_H264_ERR_INVAL;

        uint8_t nal_type = hdr & 0x1fu;
        if (nal_type == 0u ||
            (nal_type >= AVD_H264_NAL_DPA && nal_type <= AVD_H264_NAL_DPC) ||
            nal_type == AVD_H264_NAL_PREFIX ||
            nal_type == AVD_H264_NAL_EXT_SLICE) {
            return AVD_H264_ERR_NOTSUP;
        }

        nalu->off = pos;
        nalu->len = end - pos;
        nalu->nal_ref_idc = (uint8_t)((hdr >> 5) & 0x03u);
        nalu->nal_unit_type = nal_type;
        return 1;
    }

    *cursor = len;
    return 0;
}

static void init_flat_scaling(struct avd_h264_scaling_matrix *m)
{
    memset(m->list_4x4, 16, sizeof(m->list_4x4));
    memset(m->list_8x8, 16, sizeof(m->list_8x8));
}

static void parse_scaling_list(struct avd_h264_br *br, uint8_t *dst,
                               uint32_t size, const uint8_t *scan,
                               bool *use_default)
{
    int32_t last_scale = 8;
    int32_t next_scale = 8;

    *use_default = false;
    for (uint32_t j = 0; j < size; ++j) {
        if (next_scale != 0) {
            int32_t delta = avd_h264_br_read_se(br);
            if (br->err || delta < -128 || delta > 127) {
                br->err = true;
                return;
            }
            next_scale = (last_scale + delta + 256) & 255;
            if (j == 0 && next_scale == 0)
                *use_default = true;
        }
        uint8_t val = (uint8_t)((next_scale == 0) ? last_scale : next_scale);
        dst[scan[j]] = val;
        last_scale = val;
    }
}

static int parse_hrd_parameters(struct avd_h264_br *br)
{
    uint32_t cpb_cnt_minus1 = avd_h264_br_read_ue(br);
    if (br->err || cpb_cnt_minus1 > 31u)
        return AVD_H264_ERR_INVAL;
    avd_h264_br_read_bits(br, 4); /* bit_rate_scale */
    avd_h264_br_read_bits(br, 4); /* cpb_size_scale */
    for (uint32_t i = 0; i <= cpb_cnt_minus1; ++i) {
        avd_h264_br_read_ue(br);  /* bit_rate_value_minus1 */
        avd_h264_br_read_ue(br);  /* cpb_size_value_minus1 */
        avd_h264_br_read_bit(br); /* cbr_flag */
        if (br->err)
            return AVD_H264_ERR_INVAL;
    }
    avd_h264_br_read_bits(br, 5); /* initial_cpb_removal_delay_length_minus1 */
    avd_h264_br_read_bits(br, 5); /* cpb_removal_delay_length_minus1 */
    avd_h264_br_read_bits(br, 5); /* dpb_output_delay_length_minus1 */
    avd_h264_br_read_bits(br, 5); /* time_offset_length */
    return br->err ? AVD_H264_ERR_INVAL : AVD_H264_OK;
}

static int parse_vui_parameters(struct avd_h264_br *br, struct avd_h264_sps *sps)
{
    sps->vui_present = true;

    if (avd_h264_br_read_bit(br)) { /* aspect_ratio_info_present_flag */
        uint32_t idc = avd_h264_br_read_bits(br, 8);
        sps->vui_aspect_ratio_present = true;
        if (idc == 255u) {
            sps->sar_width = (uint16_t)avd_h264_br_read_bits(br, 16);
            sps->sar_height = (uint16_t)avd_h264_br_read_bits(br, 16);
        } else {
            static const uint16_t sar_tbl[17][2] = {
                {0, 0}, {1, 1}, {12, 11}, {10, 11}, {16, 11}, {40, 33},
                {24, 11}, {20, 11}, {32, 11}, {80, 33}, {18, 11}, {15, 11},
                {64, 33}, {160, 99}, {4, 3}, {3, 2}, {2, 1},
            };
            if (idc < 17u) {
                sps->sar_width = sar_tbl[idc][0];
                sps->sar_height = sar_tbl[idc][1];
            }
        }
    }

    if (avd_h264_br_read_bit(br)) /* overscan_info_present_flag */
        avd_h264_br_read_bit(br);

    if (avd_h264_br_read_bit(br)) { /* video_signal_type_present_flag */
        sps->vui_video_signal_present = true;
        sps->vui_video_format = (uint8_t)avd_h264_br_read_bits(br, 3);
        sps->vui_full_range = avd_h264_br_read_bit(br) != 0u;
        if (avd_h264_br_read_bit(br)) { /* colour_description_present_flag */
            sps->vui_colour_desc_present = true;
            sps->vui_colour_primaries = (uint8_t)avd_h264_br_read_bits(br, 8);
            sps->vui_transfer_chars = (uint8_t)avd_h264_br_read_bits(br, 8);
            sps->vui_matrix_coeffs = (uint8_t)avd_h264_br_read_bits(br, 8);
        }
    }

    if (avd_h264_br_read_bit(br)) { /* chroma_loc_info_present_flag */
        avd_h264_br_read_ue(br);
        avd_h264_br_read_ue(br);
    }

    if (avd_h264_br_read_bit(br)) { /* timing_info_present_flag */
        sps->vui_timing_present = true;
        sps->vui_num_units_in_tick = avd_h264_br_read_bits(br, 32);
        sps->vui_time_scale = avd_h264_br_read_bits(br, 32);
        sps->vui_fixed_frame_rate = avd_h264_br_read_bit(br) != 0u;
    }

    bool nal_hrd = avd_h264_br_read_bit(br) != 0u;
    if (nal_hrd && parse_hrd_parameters(br) != AVD_H264_OK)
        return AVD_H264_ERR_INVAL;

    bool vcl_hrd = avd_h264_br_read_bit(br) != 0u;
    if (vcl_hrd && parse_hrd_parameters(br) != AVD_H264_OK)
        return AVD_H264_ERR_INVAL;

    if (nal_hrd || vcl_hrd)
        avd_h264_br_read_bit(br); /* low_delay_hrd_flag */

    avd_h264_br_read_bit(br); /* pic_struct_present_flag */

    if (avd_h264_br_read_bit(br)) { /* bitstream_restriction_flag */
        sps->vui_bitstream_restriction_present = true;
        avd_h264_br_read_bit(br); /* motion_vectors_over_pic_boundaries_flag */
        avd_h264_br_read_ue(br);  /* max_bytes_per_pic_denom */
        avd_h264_br_read_ue(br);  /* max_bits_per_mb_denom */
        avd_h264_br_read_ue(br);  /* log2_max_mv_length_horizontal */
        avd_h264_br_read_ue(br);  /* log2_max_mv_length_vertical */
        sps->vui_max_num_reorder_frames = avd_h264_br_read_ue(br);
        sps->vui_max_dec_frame_buffering = avd_h264_br_read_ue(br);
    }

    return br->err ? AVD_H264_ERR_INVAL : AVD_H264_OK;
}

static bool is_high_profile(uint8_t profile_idc)
{
    switch (profile_idc) {
    case 100u: case 110u: case 122u: case 244u: case 44u:
    case 83u:  case 86u:  case 118u: case 128u: case 138u:
    case 139u: case 134u: case 135u:
        return true;
    default:
        return false;
    }
}

int avd_h264_parse_sps(const uint8_t *nal, uint32_t nal_len,
                       struct avd_h264_sps *out)
{
    struct avd_h264_br br;
    struct avd_h264_sps sps;

    if (!nal || nal_len < 4u || !out)
        return AVD_H264_ERR_INVAL;
    if ((nal[0] & 0x1fu) != AVD_H264_NAL_SPS)
        return AVD_H264_ERR_INVAL;

    memset(&sps, 0, sizeof(sps));
    sps.chroma_format_idc = 1u; /* ITU-T 7.4.2.1.1 default */
    init_flat_scaling(&sps.scaling);

    avd_h264_br_init(&br, nal, nal_len, 1u);

    sps.profile_idc = (uint8_t)avd_h264_br_read_bits(&br, 8);
    sps.constraint_set_flags = (uint8_t)avd_h264_br_read_bits(&br, 8);
    sps.level_idc = (uint8_t)avd_h264_br_read_bits(&br, 8);
    uint32_t sps_id = avd_h264_br_read_ue(&br);
    if (br.err || sps_id >= AVD_H264_MAX_SPS)
        return AVD_H264_ERR_INVAL;
    sps.sps_id = (uint8_t)sps_id;

    if (is_high_profile(sps.profile_idc)) {
        uint32_t chroma = avd_h264_br_read_ue(&br);
        if (br.err || chroma > 3u)
            return AVD_H264_ERR_INVAL;
        sps.chroma_format_idc = (uint8_t)chroma;
        if (chroma == 3u)
            sps.separate_colour_plane = avd_h264_br_read_bit(&br) != 0u;
        sps.bit_depth_luma_minus8 = (uint8_t)avd_h264_br_read_ue(&br);
        sps.bit_depth_chroma_minus8 = (uint8_t)avd_h264_br_read_ue(&br);
        sps.qpprime_y_zero_transform_bypass = avd_h264_br_read_bit(&br) != 0u;
        sps.seq_scaling_matrix_present = avd_h264_br_read_bit(&br) != 0u;
        if (br.err)
            return AVD_H264_ERR_INVAL;

        if (sps.chroma_format_idc != 1u || sps.separate_colour_plane ||
            sps.bit_depth_luma_minus8 != 0u || sps.bit_depth_chroma_minus8 != 0u)
            return AVD_H264_ERR_NOTSUP;

        if (sps.seq_scaling_matrix_present) {
            uint32_t count = (sps.chroma_format_idc != 3u) ? 8u : 12u;
            for (uint32_t i = 0; i < count; ++i) {
                bool present = avd_h264_br_read_bit(&br) != 0u;
                if (br.err)
                    return AVD_H264_ERR_INVAL;
                if (i < 6u) {
                    if (present) {
                        bool use_def = false;
                        parse_scaling_list(&br, sps.scaling.list_4x4[i], 16u,
                                           g_zigzag_4x4, &use_def);
                        if (br.err)
                            return AVD_H264_ERR_INVAL;
                        if (use_def) {
                            memcpy(sps.scaling.list_4x4[i],
                                   (i < 3u) ? g_default_4x4_intra : g_default_4x4_inter,
                                   16u);
                        }
                    } else {
                        if (i == 0u)
                            memcpy(sps.scaling.list_4x4[i], g_default_4x4_intra, 16u);
                        else if (i == 3u)
                            memcpy(sps.scaling.list_4x4[i], g_default_4x4_inter, 16u);
                        else
                            memcpy(sps.scaling.list_4x4[i], sps.scaling.list_4x4[i - 1u], 16u);
                    }
                } else {
                    uint32_t j = i - 6u;
                    if (present) {
                        bool use_def = false;
                        parse_scaling_list(&br, sps.scaling.list_8x8[j], 64u,
                                           g_zigzag_8x8, &use_def);
                        if (br.err)
                            return AVD_H264_ERR_INVAL;
                        if (use_def) {
                            memcpy(sps.scaling.list_8x8[j],
                                   (j % 2u == 0u) ? g_default_8x8_intra : g_default_8x8_inter,
                                   64u);
                        }
                    } else {
                        if (j == 0u)
                            memcpy(sps.scaling.list_8x8[j], g_default_8x8_intra, 64u);
                        else if (j == 1u)
                            memcpy(sps.scaling.list_8x8[j], g_default_8x8_inter, 64u);
                        else
                            memcpy(sps.scaling.list_8x8[j], sps.scaling.list_8x8[j - 2u], 64u);
                    }
                }
            }
        }
    }

    uint32_t l2fn = avd_h264_br_read_ue(&br);
    if (br.err || l2fn > 12u)
        return AVD_H264_ERR_INVAL;
    sps.log2_max_frame_num_minus4 = (uint8_t)l2fn;

    uint32_t poc_type = avd_h264_br_read_ue(&br);
    if (br.err || poc_type > 2u)
        return AVD_H264_ERR_INVAL;
    sps.pic_order_cnt_type = (uint8_t)poc_type;

    if (poc_type == 0u) {
        uint32_t l2poc = avd_h264_br_read_ue(&br);
        if (br.err || l2poc > 12u)
            return AVD_H264_ERR_INVAL;
        sps.log2_max_pic_order_cnt_lsb_minus4 = (uint8_t)l2poc;
    } else if (poc_type == 1u) {
        sps.delta_pic_order_always_zero = avd_h264_br_read_bit(&br) != 0u;
        sps.offset_for_non_ref_pic = avd_h264_br_read_se(&br);
        sps.offset_for_top_to_bottom_field = avd_h264_br_read_se(&br);
        uint32_t ncycle = avd_h264_br_read_ue(&br);
        if (br.err || ncycle > 255u)
            return AVD_H264_ERR_INVAL;
        sps.num_ref_frames_in_poc_cycle = (uint8_t)ncycle;
        for (uint32_t i = 0; i < ncycle; ++i) {
            sps.offset_for_ref_frame[i] = avd_h264_br_read_se(&br);
            if (br.err)
                return AVD_H264_ERR_INVAL;
        }
    }

    uint32_t max_refs = avd_h264_br_read_ue(&br);
    if (br.err || max_refs > AVD_H264_MAX_DPB_REFS)
        return AVD_H264_ERR_INVAL;
    sps.max_num_ref_frames = (uint8_t)max_refs;
    sps.gaps_in_frame_num_allowed = avd_h264_br_read_bit(&br) != 0u;

    sps.pic_width_in_mbs_minus1 = avd_h264_br_read_ue(&br);
    sps.pic_height_in_map_units_minus1 = avd_h264_br_read_ue(&br);
    sps.frame_mbs_only = avd_h264_br_read_bit(&br) != 0u;
    if (br.err)
        return AVD_H264_ERR_INVAL;
    if (!sps.frame_mbs_only)
        return AVD_H264_ERR_NOTSUP; /* interlaced unsupported */

    sps.direct_8x8_inference = avd_h264_br_read_bit(&br) != 0u;
    sps.frame_cropping = avd_h264_br_read_bit(&br) != 0u;
    if (sps.frame_cropping) {
        sps.crop_left = avd_h264_br_read_ue(&br);
        sps.crop_right = avd_h264_br_read_ue(&br);
        sps.crop_top = avd_h264_br_read_ue(&br);
        sps.crop_bottom = avd_h264_br_read_ue(&br);
    }
    if (br.err)
        return AVD_H264_ERR_INVAL;

    /* 4:2:0 progressive crop unit is 2x2 pixels. */
    if (sps.pic_width_in_mbs_minus1 > (AVD_H264_MAX_WIDTH / 16u) - 1u ||
        sps.pic_height_in_map_units_minus1 > (AVD_H264_MAX_HEIGHT / 16u) - 1u)
        return AVD_H264_ERR_NOTSUP;

    sps.coded_w = (sps.pic_width_in_mbs_minus1 + 1u) * 16u;
    sps.coded_h = (sps.pic_height_in_map_units_minus1 + 1u) * 16u;

    uint64_t cx = ((uint64_t)sps.crop_left + sps.crop_right) * 2u;
    uint64_t cy = ((uint64_t)sps.crop_top + sps.crop_bottom) * 2u;
    if (cx >= sps.coded_w || cy >= sps.coded_h)
        return AVD_H264_ERR_INVAL;
    sps.disp_w = sps.coded_w - (uint32_t)cx;
    sps.disp_h = sps.coded_h - (uint32_t)cy;

    if (avd_h264_br_read_bit(&br)) { /* vui_parameters_present_flag */
        if (parse_vui_parameters(&br, &sps) != AVD_H264_OK)
            return AVD_H264_ERR_INVAL;
    }

    sps.valid = true;
    *out = sps;
    return AVD_H264_OK;
}

int avd_h264_parse_pps(const uint8_t *nal, uint32_t nal_len,
                       const struct avd_h264_sps *sps_table,
                       struct avd_h264_pps *out)
{
    struct avd_h264_br br;
    struct avd_h264_pps pps;

    if (!nal || nal_len < 2u || !sps_table || !out)
        return AVD_H264_ERR_INVAL;
    if ((nal[0] & 0x1fu) != AVD_H264_NAL_PPS)
        return AVD_H264_ERR_INVAL;

    memset(&pps, 0, sizeof(pps));
    avd_h264_br_init(&br, nal, nal_len, 1u);

    uint32_t pps_id = avd_h264_br_read_ue(&br);
    uint32_t sps_id = avd_h264_br_read_ue(&br);
    if (br.err || pps_id >= AVD_H264_MAX_PPS || sps_id >= AVD_H264_MAX_SPS)
        return AVD_H264_ERR_INVAL;
    if (!sps_table[sps_id].valid)
        return AVD_H264_ERR_INVAL;

    const struct avd_h264_sps *sps = &sps_table[sps_id];
    pps.pps_id = (uint8_t)pps_id;
    pps.sps_id = (uint8_t)sps_id;
    pps.scaling = sps->scaling;
    pps.scaling_matrix_present = sps->seq_scaling_matrix_present;

    pps.entropy_coding_mode = avd_h264_br_read_bit(&br) != 0u;
    pps.bottom_field_pic_order_in_frame_present = avd_h264_br_read_bit(&br) != 0u;

    uint32_t num_slice_groups_minus1 = avd_h264_br_read_ue(&br);
    if (br.err)
        return AVD_H264_ERR_INVAL;
    if (num_slice_groups_minus1 != 0u)
        return AVD_H264_ERR_NOTSUP; /* FMO unsupported */
    pps.num_slice_groups_minus1 = 0u;

    uint32_t l0 = avd_h264_br_read_ue(&br);
    uint32_t l1 = avd_h264_br_read_ue(&br);
    if (br.err || l0 > 31u || l1 > 31u)
        return AVD_H264_ERR_INVAL;
    pps.num_ref_idx_l0_default_active_minus1 = (uint8_t)l0;
    pps.num_ref_idx_l1_default_active_minus1 = (uint8_t)l1;

    pps.weighted_pred = avd_h264_br_read_bit(&br) != 0u;
    pps.weighted_bipred_idc = (uint8_t)avd_h264_br_read_bits(&br, 2);

    int32_t qp26 = avd_h264_br_read_se(&br);
    int32_t qs26 = avd_h264_br_read_se(&br);
    int32_t cqp = avd_h264_br_read_se(&br);
    if (br.err || qp26 < -26 || qp26 > 25 || qs26 < -26 || qs26 > 25 ||
        cqp < -12 || cqp > 12)
        return AVD_H264_ERR_INVAL;
    pps.pic_init_qp_minus26 = (int8_t)qp26;
    pps.pic_init_qs_minus26 = (int8_t)qs26;
    pps.chroma_qp_index_offset = (int8_t)cqp;
    pps.second_chroma_qp_index_offset = (int8_t)cqp;

    pps.deblocking_filter_control_present = avd_h264_br_read_bit(&br) != 0u;
    pps.constrained_intra_pred = avd_h264_br_read_bit(&br) != 0u;
    pps.redundant_pic_cnt_present = avd_h264_br_read_bit(&br) != 0u;
    if (br.err)
        return AVD_H264_ERR_INVAL;

    if (avd_h264_br_more_rbsp_data(&br)) {
        pps.transform_8x8_mode = avd_h264_br_read_bit(&br) != 0u;
        pps.pic_scaling_matrix_present = avd_h264_br_read_bit(&br) != 0u;
        if (br.err)
            return AVD_H264_ERR_INVAL;

        if (pps.pic_scaling_matrix_present) {
            pps.scaling_matrix_present = true;
            uint32_t count = 6u + (pps.transform_8x8_mode ? 2u : 0u);
            for (uint32_t i = 0; i < count; ++i) {
                bool present = avd_h264_br_read_bit(&br) != 0u;
                if (br.err)
                    return AVD_H264_ERR_INVAL;
                if (i < 6u) {
                    if (present) {
                        bool use_def = false;
                        parse_scaling_list(&br, pps.scaling.list_4x4[i], 16u,
                                           g_zigzag_4x4, &use_def);
                        if (br.err)
                            return AVD_H264_ERR_INVAL;
                        if (use_def) {
                            memcpy(pps.scaling.list_4x4[i],
                                   (i < 3u) ? g_default_4x4_intra : g_default_4x4_inter,
                                   16u);
                        }
                    } else {
                        if (i == 0u) {
                            memcpy(pps.scaling.list_4x4[i],
                                   sps->seq_scaling_matrix_present ? sps->scaling.list_4x4[0] : g_default_4x4_intra,
                                   16u);
                        } else if (i == 3u) {
                            memcpy(pps.scaling.list_4x4[i],
                                   sps->seq_scaling_matrix_present ? sps->scaling.list_4x4[3] : g_default_4x4_inter,
                                   16u);
                        } else {
                            memcpy(pps.scaling.list_4x4[i], pps.scaling.list_4x4[i - 1u], 16u);
                        }
                    }
                } else {
                    uint32_t j = i - 6u;
                    if (present) {
                        bool use_def = false;
                        parse_scaling_list(&br, pps.scaling.list_8x8[j], 64u,
                                           g_zigzag_8x8, &use_def);
                        if (br.err)
                            return AVD_H264_ERR_INVAL;
                        if (use_def) {
                            memcpy(pps.scaling.list_8x8[j],
                                   (j == 0u) ? g_default_8x8_intra : g_default_8x8_inter,
                                   64u);
                        }
                    } else {
                        if (j == 0u) {
                            memcpy(pps.scaling.list_8x8[0],
                                   sps->seq_scaling_matrix_present ? sps->scaling.list_8x8[0] : g_default_8x8_intra,
                                   64u);
                        } else {
                            memcpy(pps.scaling.list_8x8[1],
                                   sps->seq_scaling_matrix_present ? sps->scaling.list_8x8[1] : g_default_8x8_inter,
                                   64u);
                        }
                    }
                }
            }
        }

        int32_t cqp2 = avd_h264_br_read_se(&br);
        if (br.err || cqp2 < -12 || cqp2 > 12)
            return AVD_H264_ERR_INVAL;
        pps.second_chroma_qp_index_offset = (int8_t)cqp2;
    }

    pps.valid = true;
    *out = pps;
    return AVD_H264_OK;
}

int avd_h264_parse_avcc_extradata(const uint8_t *buf, uint32_t len,
                                  uint8_t *nal_len_size,
                                  struct avd_h264_sps *sps_table,
                                  struct avd_h264_pps *pps_table)
{
    if (!buf || len < 7u || !nal_len_size || !sps_table || !pps_table)
        return AVD_H264_ERR_INVAL;
    if (buf[0] != 1u)
        return AVD_H264_ERR_INVAL;

    uint8_t nls = (uint8_t)((buf[4] & 0x03u) + 1u);
    if (nls == 3u)
        return AVD_H264_ERR_INVAL;
    *nal_len_size = nls;

    uint32_t pos = 5u;
    uint32_t num_sps = buf[pos++] & 0x1fu;
    for (uint32_t i = 0; i < num_sps; ++i) {
        if (len - pos < 2u)
            return AVD_H264_ERR_INVAL;
        uint32_t slen = ((uint32_t)buf[pos] << 8) | buf[pos + 1u];
        pos += 2u;
        if (slen == 0u || slen > len - pos)
            return AVD_H264_ERR_INVAL;
        struct avd_h264_sps sps;
        int rc = avd_h264_parse_sps(buf + pos, slen, &sps);
        if (rc != AVD_H264_OK)
            return rc;
        sps_table[sps.sps_id] = sps;
        pos += slen;
    }

    if (pos >= len)
        return AVD_H264_ERR_INVAL;
    uint32_t num_pps = buf[pos++];
    for (uint32_t i = 0; i < num_pps; ++i) {
        if (len - pos < 2u)
            return AVD_H264_ERR_INVAL;
        uint32_t plen = ((uint32_t)buf[pos] << 8) | buf[pos + 1u];
        pos += 2u;
        if (plen == 0u || plen > len - pos)
            return AVD_H264_ERR_INVAL;
        struct avd_h264_pps pps;
        int rc = avd_h264_parse_pps(buf + pos, plen, sps_table, &pps);
        if (rc != AVD_H264_OK)
            return rc;
        pps_table[pps.pps_id] = pps;
        pos += plen;
    }

    return AVD_H264_OK;
}

static int parse_ref_list_mod_ops(struct avd_h264_br *br,
                                  struct avd_h264_slice_hdr *sl,
                                  uint32_t list_idx)
{
    uint32_t flag = avd_h264_br_read_bit(br);
    if (br->err)
        return AVD_H264_ERR_INVAL;
    sl->ref_mod_flag[list_idx] = flag != 0u;
    sl->ref_mod_count[list_idx] = 0u;
    if (!flag)
        return AVD_H264_OK;

    for (uint32_t ops = 0; ops < AVD_H264_MAX_RPLM_OPS; ++ops) {
        uint32_t idc = avd_h264_br_read_ue(br);
        if (br->err)
            return AVD_H264_ERR_INVAL;
        if (idc == 3u)
            return AVD_H264_OK;
        if (idc > 3u || ops + 1u >= AVD_H264_MAX_RPLM_OPS)
            return AVD_H264_ERR_INVAL;
        uint32_t val = avd_h264_br_read_ue(br);
        if (br->err)
            return AVD_H264_ERR_INVAL;
        sl->ref_mod[list_idx][sl->ref_mod_count[list_idx]].idc = (uint8_t)idc;
        sl->ref_mod[list_idx][sl->ref_mod_count[list_idx]].value = val;
        sl->ref_mod_count[list_idx]++;
    }
    return AVD_H264_ERR_INVAL;
}

static int parse_weight_entry(struct avd_h264_br *br,
                              struct avd_h264_weight_factors *wf,
                              uint32_t i, uint32_t luma_denom,
                              uint32_t chroma_denom, bool chroma)
{
    if (avd_h264_br_read_bit(br)) {
        int32_t w = avd_h264_br_read_se(br);
        int32_t o = avd_h264_br_read_se(br);
        if (br->err || w < -128 || w > 127 || o < -128 || o > 127)
            return AVD_H264_ERR_INVAL;
        wf->luma_weight[i] = (int16_t)w;
        wf->luma_offset[i] = (int16_t)o;
    } else {
        wf->luma_weight[i] = (int16_t)(1u << luma_denom);
        wf->luma_offset[i] = 0;
    }

    if (!chroma) {
        wf->chroma_weight[i][0] = 1;
        wf->chroma_weight[i][1] = 1;
        wf->chroma_offset[i][0] = 0;
        wf->chroma_offset[i][1] = 0;
        return br->err ? AVD_H264_ERR_INVAL : AVD_H264_OK;
    }

    if (!avd_h264_br_read_bit(br)) {
        wf->chroma_weight[i][0] = (int16_t)(1u << chroma_denom);
        wf->chroma_weight[i][1] = (int16_t)(1u << chroma_denom);
        wf->chroma_offset[i][0] = 0;
        wf->chroma_offset[i][1] = 0;
        return br->err ? AVD_H264_ERR_INVAL : AVD_H264_OK;
    }

    for (uint32_t j = 0; j < 2u; ++j) {
        int32_t w = avd_h264_br_read_se(br);
        int32_t o = avd_h264_br_read_se(br);
        if (br->err || w < -128 || w > 127 || o < -128 || o > 127)
            return AVD_H264_ERR_INVAL;
        wf->chroma_weight[i][j] = (int16_t)w;
        wf->chroma_offset[i][j] = (int16_t)o;
    }
    return br->err ? AVD_H264_ERR_INVAL : AVD_H264_OK;
}

static int parse_pred_weight_table(struct avd_h264_br *br,
                                   const struct avd_h264_sps *sps,
                                   struct avd_h264_slice_hdr *sl)
{
    bool chroma = (sps->chroma_format_idc != 0u) && !sps->separate_colour_plane;
    uint32_t luma_denom = avd_h264_br_read_ue(br);
    uint32_t chroma_denom = 0;

    if (br->err || luma_denom > 7u)
        return AVD_H264_ERR_INVAL;
    sl->weights.luma_log2_weight_denom = (uint8_t)luma_denom;

    if (chroma) {
        chroma_denom = avd_h264_br_read_ue(br);
        if (br->err || chroma_denom > 7u)
            return AVD_H264_ERR_INVAL;
        sl->weights.chroma_log2_weight_denom = (uint8_t)chroma_denom;
    }

    uint32_t nlists = (sl->slice_type == AVD_H264_SLICE_B) ? 2u : 1u;
    for (uint32_t l = 0; l < nlists; ++l) {
        uint32_t count = (l == 0u ? sl->num_ref_idx_l0_active_minus1
                                  : sl->num_ref_idx_l1_active_minus1) + 1u;
        for (uint32_t i = 0; i < count; ++i) {
            int rc = parse_weight_entry(br, &sl->weights.list[l], i,
                                        luma_denom, chroma_denom, chroma);
            if (rc != AVD_H264_OK)
                return rc;
        }
    }
    return br->err ? AVD_H264_ERR_INVAL : AVD_H264_OK;
}

static int parse_dec_ref_pic_marking(struct avd_h264_br *br,
                                     struct avd_h264_slice_hdr *sl)
{
    if (sl->is_idr) {
        sl->no_output_of_prior_pics = avd_h264_br_read_bit(br) != 0u;
        sl->long_term_reference = avd_h264_br_read_bit(br) != 0u;
        return br->err ? AVD_H264_ERR_INVAL : AVD_H264_OK;
    }

    sl->adaptive_ref_pic_marking = avd_h264_br_read_bit(br) != 0u;
    if (!sl->adaptive_ref_pic_marking)
        return br->err ? AVD_H264_ERR_INVAL : AVD_H264_OK;

    sl->mmco_count = 0u;
    for (uint32_t ops = 0; ops < AVD_H264_MAX_MMCO_OPS; ++ops) {
        uint32_t op = avd_h264_br_read_ue(br);
        if (br->err)
            return AVD_H264_ERR_INVAL;
        if (op == 0u)
            return AVD_H264_OK;
        if (op > 6u || sl->mmco_count >= AVD_H264_MAX_MMCO_OPS)
            return AVD_H264_ERR_INVAL;

        struct avd_h264_mmco_op *m = &sl->mmco[sl->mmco_count++];
        m->op = (uint8_t)op;
        if (op == 1u || op == 3u)
            m->arg1 = avd_h264_br_read_ue(br);
        if (op == 2u)
            m->arg1 = avd_h264_br_read_ue(br);
        if (op == 3u)
            m->arg2 = avd_h264_br_read_ue(br);
        if (op == 4u || op == 6u)
            m->arg1 = avd_h264_br_read_ue(br);
        if (br->err)
            return AVD_H264_ERR_INVAL;
    }
    return AVD_H264_ERR_INVAL;
}

int avd_h264_parse_slice_header(const uint8_t *nal, uint32_t nal_len,
                                uint8_t nal_ref_idc, uint8_t nal_unit_type,
                                const struct avd_h264_sps *sps_table,
                                const struct avd_h264_pps *pps_table,
                                struct avd_h264_slice_hdr *sl,
                                uint8_t *out_sps_id)
{
    struct avd_h264_br br;

    if (!nal || nal_len < 2u || !sps_table || !pps_table || !sl)
        return AVD_H264_ERR_INVAL;
    if (nal_unit_type != AVD_H264_NAL_SLICE &&
        nal_unit_type != AVD_H264_NAL_IDR_SLICE)
        return AVD_H264_ERR_INVAL;

    memset(sl, 0, sizeof(*sl));
    sl->nal_ref_idc = nal_ref_idc;
    sl->nal_unit_type = nal_unit_type;
    sl->is_idr = (nal_unit_type == AVD_H264_NAL_IDR_SLICE);

    avd_h264_br_init(&br, nal, nal_len, 1u);

    sl->first_mb_in_slice = avd_h264_br_read_ue(&br);
    uint32_t slice_type = avd_h264_br_read_ue(&br);
    if (br.err || slice_type > 9u)
        return AVD_H264_ERR_INVAL;
    slice_type %= 5u;
    if (slice_type != AVD_H264_SLICE_P &&
        slice_type != AVD_H264_SLICE_B &&
        slice_type != AVD_H264_SLICE_I)
        return AVD_H264_ERR_NOTSUP;
    if (sl->is_idr && slice_type != AVD_H264_SLICE_I)
        return AVD_H264_ERR_INVAL;
    sl->slice_type = (uint8_t)slice_type;

    uint32_t pps_id = avd_h264_br_read_ue(&br);
    if (br.err || pps_id >= AVD_H264_MAX_PPS || !pps_table[pps_id].valid)
        return AVD_H264_ERR_INVAL;
    const struct avd_h264_pps *pps = &pps_table[pps_id];
    const struct avd_h264_sps *sps = &sps_table[pps->sps_id];
    if (!sps->valid)
        return AVD_H264_ERR_INVAL;

    sl->pps_id = (uint8_t)pps_id;
    if (out_sps_id)
        *out_sps_id = pps->sps_id;

    uint32_t total_mbs = (sps->pic_width_in_mbs_minus1 + 1u) *
                         (sps->pic_height_in_map_units_minus1 + 1u);
    if (sl->first_mb_in_slice >= total_mbs)
        return AVD_H264_ERR_INVAL;

    if (sps->separate_colour_plane)
        sl->colour_plane_id = (uint8_t)avd_h264_br_read_bits(&br, 2);

    sl->frame_num = avd_h264_br_read_bits(&br, sps->log2_max_frame_num_minus4 + 4u);

    if (sl->is_idr) {
        sl->idr_pic_id = avd_h264_br_read_ue(&br);
        if (br.err || sl->idr_pic_id > 65535u)
            return AVD_H264_ERR_INVAL;
    }

    if (sps->pic_order_cnt_type == 0u) {
        sl->pic_order_cnt_lsb = avd_h264_br_read_bits(&br,
            sps->log2_max_pic_order_cnt_lsb_minus4 + 4u);
        if (pps->bottom_field_pic_order_in_frame_present)
            sl->delta_pic_order_cnt_bottom = avd_h264_br_read_se(&br);
    } else if (sps->pic_order_cnt_type == 1u && !sps->delta_pic_order_always_zero) {
        sl->delta_pic_order_cnt[0] = avd_h264_br_read_se(&br);
        if (pps->bottom_field_pic_order_in_frame_present)
            sl->delta_pic_order_cnt[1] = avd_h264_br_read_se(&br);
    }

    if (pps->redundant_pic_cnt_present) {
        uint32_t rpc = avd_h264_br_read_ue(&br);
        if (br.err || rpc > 0u)
            return AVD_H264_ERR_NOTSUP;
        sl->redundant_pic_cnt = rpc;
    }

    if (sl->slice_type == AVD_H264_SLICE_B)
        sl->direct_spatial_mv_pred = avd_h264_br_read_bit(&br) != 0u;

    if (sl->slice_type == AVD_H264_SLICE_P || sl->slice_type == AVD_H264_SLICE_B) {
        uint32_t num_l0 = pps->num_ref_idx_l0_default_active_minus1;
        uint32_t num_l1 = pps->num_ref_idx_l1_default_active_minus1;
        if (avd_h264_br_read_bit(&br)) {
            num_l0 = avd_h264_br_read_ue(&br);
            if (sl->slice_type == AVD_H264_SLICE_B)
                num_l1 = avd_h264_br_read_ue(&br);
        }
        if (br.err || num_l0 > 15u)
            return AVD_H264_ERR_INVAL;
        sl->num_ref_idx_l0_active_minus1 = (uint8_t)num_l0;
        if (sl->slice_type == AVD_H264_SLICE_B) {
            if (num_l1 > 15u)
                return AVD_H264_ERR_INVAL;
            sl->num_ref_idx_l1_active_minus1 = (uint8_t)num_l1;
        }
    }

    if (sl->slice_type == AVD_H264_SLICE_P) {
        int rc = parse_ref_list_mod_ops(&br, sl, 0u);
        if (rc != AVD_H264_OK)
            return rc;
    } else if (sl->slice_type == AVD_H264_SLICE_B) {
        int rc = parse_ref_list_mod_ops(&br, sl, 0u);
        if (rc != AVD_H264_OK)
            return rc;
        rc = parse_ref_list_mod_ops(&br, sl, 1u);
        if (rc != AVD_H264_OK)
            return rc;
    }

    bool need_pw = (pps->weighted_pred && sl->slice_type == AVD_H264_SLICE_P) ||
                   (pps->weighted_bipred_idc == 1u && sl->slice_type == AVD_H264_SLICE_B);
    sl->pred_weights_present = need_pw;
    if (need_pw) {
        int rc = parse_pred_weight_table(&br, sps, sl);
        if (rc != AVD_H264_OK)
            return rc;
    }

    if (nal_ref_idc != 0u) {
        int rc = parse_dec_ref_pic_marking(&br, sl);
        if (rc != AVD_H264_OK)
            return rc;
    }

    if (pps->entropy_coding_mode && sl->slice_type != AVD_H264_SLICE_I) {
        uint32_t cabac_idc = avd_h264_br_read_ue(&br);
        if (br.err || cabac_idc > 2u)
            return AVD_H264_ERR_INVAL;
        sl->cabac_init_idc = (uint8_t)cabac_idc;
    }

    int32_t qp_delta = avd_h264_br_read_se(&br);
    if (br.err || qp_delta < -128 || qp_delta > 127)
        return AVD_H264_ERR_INVAL;
    sl->slice_qp_delta = (int8_t)qp_delta;

    if (pps->deblocking_filter_control_present) {
        uint32_t idc = avd_h264_br_read_ue(&br);
        if (br.err || idc > 2u)
            return AVD_H264_ERR_INVAL;
        sl->disable_deblocking_filter_idc = (uint8_t)idc;
        if (idc != 1u) {
            int32_t alpha = avd_h264_br_read_se(&br);
            int32_t beta = avd_h264_br_read_se(&br);
            if (br.err || alpha < -6 || alpha > 6 || beta < -6 || beta > 6)
                return AVD_H264_ERR_INVAL;
            sl->slice_alpha_c0_offset_div2 = (int8_t)alpha;
            sl->slice_beta_offset_div2 = (int8_t)beta;
        }
    }

    if (br.err)
        return AVD_H264_ERR_INVAL;

    sl->header_bit_size = 8u + br.rbsp_bits;

    if (pps->entropy_coding_mode && br.bit != 0u) {
        br.pos++;
        br.bit = 0u;
    }
    avd_h264_br_skip_epb(&br);
    if (br.pos >= nal_len)
        return AVD_H264_ERR_INVAL;

    sl->slice_data_off = br.pos;
    sl->slice_bit_off = br.bit;
    return AVD_H264_OK;
}
