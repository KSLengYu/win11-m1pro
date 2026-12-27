/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_hevc_bitstream.c - HEVC (H.265) Annex-B / hvcC / RBSP header parsers.
 */

#include "avd_hevc_bitstream.h"

#include <string.h>

/* ITU-T H.265 Table 7-5 / 7-6 default 8x8 intra and inter scaling lists (diagonal scan). */
static const uint8_t g_hevc_def_8x8_intra_diag[64] = {
    16, 16, 16, 16, 17, 18, 21, 24,
    16, 16, 16, 16, 17, 19, 22, 25,
    16, 16, 17, 18, 20, 22, 25, 29,
    16, 16, 18, 21, 24, 27, 31, 36,
    17, 17, 20, 24, 30, 35, 41, 47,
    18, 19, 22, 27, 35, 44, 54, 65,
    21, 22, 25, 31, 41, 54, 70, 88,
    24, 25, 29, 36, 47, 65, 88, 115,
};

static const uint8_t g_hevc_def_8x8_inter_diag[64] = {
    16, 16, 16, 16, 17, 18, 20, 24,
    16, 16, 16, 17, 18, 20, 24, 25,
    16, 16, 17, 18, 20, 24, 25, 28,
    16, 17, 18, 20, 24, 25, 28, 33,
    17, 18, 20, 24, 25, 28, 33, 41,
    18, 20, 24, 25, 28, 33, 41, 54,
    20, 24, 25, 28, 33, 41, 54, 71,
    24, 25, 28, 33, 41, 54, 71, 91,
};

/* ITU-T H.265 6.5.3 up-right diagonal scan order for 4x4 (16 entries). */
static const uint8_t g_hevc_diag_4x4[16] = {
     0,  4,  1,  8,
     5,  2, 12,  9,
     6,  3, 13, 10,
     7, 14, 11, 15,
};

/* ITU-T H.265 6.5.3 up-right diagonal scan order for 8x8 (64 entries). */
static const uint8_t g_hevc_diag_8x8[64] = {
     0,  8,  1, 16,  9,  2, 24, 17,
    10,  3, 32, 25, 18, 11,  4, 40,
    33, 26, 19, 12,  5, 48, 41, 34,
    27, 20, 13,  6, 56, 49, 42, 35,
    28, 21, 14,  7, 57, 50, 43, 36,
    29, 22, 15, 58, 51, 44, 37, 30,
    23, 59, 52, 45, 38, 31, 60, 53,
    46, 39, 61, 54, 47, 62, 55, 63,
};

void avd_hevc_default_scaling_matrix(struct avd_hevc_scaling_matrix *out)
{
    memset(out, 0, sizeof(*out));
    for (uint32_t i = 0; i < 6u; ++i)
        memset(out->list_4x4[i], 16u, 16u);
    for (uint32_t i = 0; i < 3u; ++i) {
        for (uint32_t k = 0; k < 64u; ++k) {
            out->list_8x8[i][g_hevc_diag_8x8[k]] = g_hevc_def_8x8_intra_diag[k];
            out->list_16x16[i][g_hevc_diag_8x8[k]] = g_hevc_def_8x8_intra_diag[k];
        }
        for (uint32_t k = 0; k < 64u; ++k) {
            out->list_8x8[i + 3u][g_hevc_diag_8x8[k]] = g_hevc_def_8x8_inter_diag[k];
            out->list_16x16[i + 3u][g_hevc_diag_8x8[k]] = g_hevc_def_8x8_inter_diag[k];
        }
    }
    for (uint32_t k = 0; k < 64u; ++k) {
        out->list_32x32[0][g_hevc_diag_8x8[k]] = g_hevc_def_8x8_intra_diag[k];
        out->list_32x32[1][g_hevc_diag_8x8[k]] = g_hevc_def_8x8_inter_diag[k];
    }
    memset(out->dc_16x16, 16u, sizeof(out->dc_16x16));
    memset(out->dc_32x32, 16u, sizeof(out->dc_32x32));
}

/* Raw EBSP bit reader that tracks exact raw byte offset after byte_alignment. */
struct br {
    const uint8_t *ebsp;
    uint32_t       len;
    uint32_t       byte_pos;   /* index of current byte in ebsp[] */
    uint8_t        cur_byte;
    uint8_t        bits_left;  /* unread bits in cur_byte (0..8) */
    uint8_t        zeros;      /* consecutive 0x00 bytes before current byte */
    bool           over;
};

static void br_init(struct br *b, const uint8_t *ebsp, uint32_t len, uint32_t start_byte)
{
    memset(b, 0, sizeof(*b));
    b->ebsp = ebsp;
    b->len = len;
    b->byte_pos = start_byte;
    if (start_byte > len)
        b->over = true;
}

static bool br_next_byte(struct br *b)
{
    while (b->byte_pos < b->len) {
        uint8_t v = b->ebsp[b->byte_pos++];
        if (b->zeros >= 2u && v == 0x03u) {
            /* Emulation prevention byte: skip it and reset zero counter. */
            b->zeros = 0u;
            continue;
        }
        b->cur_byte = v;
        b->bits_left = 8u;
        if (v == 0x00u)
            b->zeros = (b->zeros < 255u) ? (uint8_t)(b->zeros + 1u) : 255u;
        else
            b->zeros = 0u;
        return true;
    }
    b->over = true;
    return false;
}

static uint32_t br_u(struct br *b, int n)
{
    if (n <= 0)
        return 0u;
    uint32_t val = 0u;
    while (n > 0) {
        if (b->bits_left == 0u && !br_next_byte(b))
            return 0u;
        int take = (n < (int)b->bits_left) ? n : (int)b->bits_left;
        uint8_t shift = (uint8_t)(b->bits_left - (uint8_t)take);
        uint32_t mask = (take == 8) ? 0xffu : ((1u << take) - 1u);
        val = (val << take) | (((uint32_t)b->cur_byte >> shift) & mask);
        b->bits_left = (uint8_t)(b->bits_left - (uint8_t)take);
        n -= take;
    }
    return val;
}

static uint32_t br_u1(struct br *b)
{
    return br_u(b, 1);
}

static uint32_t br_ue(struct br *b)
{
    int lz = 0;
    while (br_u1(b) == 0u) {
        if (b->over || ++lz > 31) {
            b->over = true;
            return 0u;
        }
    }
    if (lz == 0)
        return 0u;
    return ((1u << lz) - 1u) + br_u(b, lz);
}

static int32_t br_se(struct br *b)
{
    uint32_t v = br_ue(b);
    if (v & 1u)
        return (int32_t)((v + 1u) >> 1);
    return -(int32_t)(v >> 1);
}

/* H.265 byte_alignment(): reads 1-bit '1' followed by zero padding to byte boundary. */
static void br_byte_align(struct br *b)
{
    (void)br_u1(b);
    b->bits_left = 0u;
}

static uint32_t br_raw_byte_pos(const struct br *b)
{
    if (b->bits_left >= 8u)
        return (b->byte_pos > 0u) ? (b->byte_pos - 1u) : 0u;
    return b->byte_pos;
}

static void parse_nal_header(const uint8_t *nal, struct avd_hevc_nalu *out)
{
    out->nal_unit_type = (uint8_t)((nal[0] >> 1) & 0x3fu);
    out->nuh_layer_id = (uint8_t)(((nal[0] & 0x01u) << 5) | ((nal[1] >> 3) & 0x1fu));
    out->nuh_temporal_id_plus1 = (uint8_t)(nal[1] & 0x07u);
}

int avd_hevc_split_annexb(const uint8_t *buf, uint32_t len,
                          struct avd_hevc_nalu *out_nals, uint32_t max_nals,
                          uint32_t *out_count)
{
    if (!buf || !out_nals || !out_count)
        return AVD_HEVC_ERR_INVAL;
    uint32_t count = 0u;
    uint32_t i = 0u;

    while (i + 3u <= len) {
        uint32_t sc = 0u;
        if (buf[i] == 0u && buf[i + 1u] == 0u && buf[i + 2u] == 1u)
            sc = 3u;
        else if (i + 4u <= len && buf[i] == 0u && buf[i + 1u] == 0u &&
                 buf[i + 2u] == 0u && buf[i + 3u] == 1u)
            sc = 4u;
        if (sc == 0u) {
            i++;
            continue;
        }
        uint32_t start = i + sc;
        uint32_t end = len;
        uint32_t j = start;
        while (j + 3u <= len) {
            if (buf[j] == 0u && buf[j + 1u] == 0u && buf[j + 2u] == 1u) {
                end = j;
                break;
            }
            if (j + 4u <= len && buf[j] == 0u && buf[j + 1u] == 0u &&
                buf[j + 2u] == 0u && buf[j + 3u] == 1u) {
                end = j;
                break;
            }
            j++;
        }
        while (end > start && buf[end - 1u] == 0u)
            end--;
        if (end >= start + 2u) {
            if (count >= max_nals)
                return AVD_HEVC_ERR_NOSPC;
            out_nals[count].off = start;
            out_nals[count].len = end - start;
            parse_nal_header(buf + start, &out_nals[count]);
            count++;
        }
        i = (end > start) ? end : start;
    }
    *out_count = count;
    return AVD_HEVC_OK;
}

int avd_hevc_split_hvcc(const uint8_t *buf, uint32_t len, uint8_t nal_len_size,
                        struct avd_hevc_nalu *out_nals, uint32_t max_nals,
                        uint32_t *out_count)
{
    if (!buf || !out_nals || !out_count ||
        nal_len_size < 1u || nal_len_size > 4u)
        return AVD_HEVC_ERR_INVAL;
    uint32_t count = 0u;
    uint32_t pos = 0u;
    while (pos + nal_len_size <= len) {
        uint32_t nlen = 0u;
        for (uint8_t k = 0; k < nal_len_size; ++k)
            nlen = (nlen << 8) | buf[pos + k];
        pos += nal_len_size;
        if (nlen == 0u || pos + nlen > len)
            return AVD_HEVC_ERR_INVAL;
        if (nlen >= 2u) {
            if (count >= max_nals)
                return AVD_HEVC_ERR_NOSPC;
            out_nals[count].off = pos;
            out_nals[count].len = nlen;
            parse_nal_header(buf + pos, &out_nals[count]);
            count++;
        }
        pos += nlen;
    }
    *out_count = count;
    return AVD_HEVC_OK;
}

int avd_hevc_parse_hvcc_extradata(const uint8_t *buf, uint32_t len,
                                  uint8_t *out_nal_len_size,
                                  struct avd_hevc_sps sps_tbl[AVD_HEVC_MAX_SPS],
                                  struct avd_hevc_pps pps_tbl[AVD_HEVC_MAX_PPS])
{
    if (!buf || len < 23u || buf[0] != 1u)
        return AVD_HEVC_ERR_INVAL;
    uint8_t nls = (uint8_t)((buf[21] & 0x03u) + 1u);
    if (out_nal_len_size)
        *out_nal_len_size = nls;
    uint8_t num_arrays = buf[22];
    uint32_t pos = 23u;

    for (uint8_t a = 0; a < num_arrays; ++a) {
        if (pos + 3u > len)
            return AVD_HEVC_ERR_INVAL;
        uint8_t nal_type = (uint8_t)(buf[pos] & 0x3fu);
        uint16_t num_nalus = (uint16_t)(((uint16_t)buf[pos + 1u] << 8) | buf[pos + 2u]);
        pos += 3u;
        for (uint16_t i = 0; i < num_nalus; ++i) {
            if (pos + 2u > len)
                return AVD_HEVC_ERR_INVAL;
            uint16_t nlen = (uint16_t)(((uint16_t)buf[pos] << 8) | buf[pos + 1u]);
            pos += 2u;
            if (pos + nlen > len)
                return AVD_HEVC_ERR_INVAL;
            if (nal_type == AVD_HEVC_NAL_SPS && sps_tbl) {
                struct avd_hevc_sps sps;
                int rc = avd_hevc_parse_sps(buf + pos, nlen, &sps);
                if (rc != AVD_HEVC_OK)
                    return rc;
                sps_tbl[sps.sps_id] = sps;
            } else if (nal_type == AVD_HEVC_NAL_PPS && pps_tbl && sps_tbl) {
                struct avd_hevc_pps pps;
                int rc = avd_hevc_parse_pps(buf + pos, nlen, sps_tbl, &pps);
                if (rc != AVD_HEVC_OK)
                    return rc;
                pps_tbl[pps.pps_id] = pps;
            }
            pos += nlen;
        }
    }
    return AVD_HEVC_OK;
}

static void skip_profile_tier_level(struct br *b, bool profile_present,
                                    uint8_t max_sub_layers_minus1)
{
    if (profile_present) {
        (void)br_u(b, 2);  /* general_profile_space */
        (void)br_u1(b);    /* general_tier_flag */
        (void)br_u(b, 5);  /* general_profile_idc */
        (void)br_u(b, 32); /* general_profile_compatibility_flag */
        (void)br_u1(b);    /* general_progressive_source_flag */
        (void)br_u1(b);    /* general_interlaced_source_flag */
        (void)br_u1(b);    /* general_non_packed_constraint_flag */
        (void)br_u1(b);    /* general_frame_only_constraint_flag */
        (void)br_u(b, 32); /* reserved/constraint bits */
        (void)br_u(b, 12);
    }
    (void)br_u(b, 8); /* general_level_idc */
    if (max_sub_layers_minus1 == 0u)
        return;
    bool sub_prof[8] = {0};
    bool sub_lvl[8] = {0};
    for (uint8_t i = 0; i < max_sub_layers_minus1; ++i) {
        sub_prof[i] = br_u1(b) != 0u;
        sub_lvl[i] = br_u1(b) != 0u;
    }
    for (uint8_t i = max_sub_layers_minus1; i < 8u; ++i)
        (void)br_u(b, 2);
    for (uint8_t i = 0; i < max_sub_layers_minus1; ++i) {
        if (sub_prof[i]) {
            (void)br_u(b, 32);
            (void)br_u(b, 32);
            (void)br_u(b, 24);
        }
        if (sub_lvl[i])
            (void)br_u(b, 8);
    }
}

static void copy_scaling_list(struct avd_hevc_scaling_matrix *m,
                              int size_id, int dst_id, int ref_id,
                              const struct avd_hevc_scaling_matrix *def)
{
    const struct avd_hevc_scaling_matrix *src = (ref_id < 0) ? def : m;
    int sidx = (ref_id < 0) ? dst_id : ref_id;
    if (size_id == 0)
        memcpy(m->list_4x4[dst_id], src->list_4x4[sidx], 16u);
    else if (size_id == 1)
        memcpy(m->list_8x8[dst_id], src->list_8x8[sidx], 64u);
    else if (size_id == 2) {
        memcpy(m->list_16x16[dst_id], src->list_16x16[sidx], 64u);
        m->dc_16x16[dst_id] = src->dc_16x16[sidx];
    } else if (size_id == 3) {
        memcpy(m->list_32x32[dst_id], src->list_32x32[sidx], 64u);
        m->dc_32x32[dst_id] = src->dc_32x32[sidx];
    }
}

static int parse_scaling_list_data(struct br *b,
                                   struct avd_hevc_scaling_matrix *out,
                                   const struct avd_hevc_scaling_matrix *fallback)
{
    struct avd_hevc_scaling_matrix def;
    if (fallback)
        def = *fallback;
    else
        avd_hevc_default_scaling_matrix(&def);
    *out = def;

    for (int size_id = 0; size_id < 4; ++size_id) {
        int step = (size_id == 3) ? 3 : 1;
        for (int mat_id = 0; mat_id < 6; mat_id += step) {
            int idx = (size_id == 3) ? (mat_id / 3) : mat_id;
            bool pred_mode = br_u1(b) != 0u;
            if (!pred_mode) {
                uint32_t delta_id = br_ue(b);
                if (delta_id == 0u) {
                    copy_scaling_list(out, size_id, idx, -1, &def);
                } else {
                    int ref_mat = mat_id - (int)delta_id * step;
                    if (ref_mat < 0)
                        return AVD_HEVC_ERR_INVAL;
                    int ref_idx = (size_id == 3) ? (ref_mat / 3) : ref_mat;
                    copy_scaling_list(out, size_id, idx, ref_idx, &def);
                }
            } else {
                int next_coef = 8;
                int coef_num = (size_id == 0) ? 16 : 64;
                if (size_id > 1) {
                    int32_t dc_m8 = br_se(b);
                    int dc = dc_m8 + 8;
                    if (dc < 1 || dc > 255)
                        return AVD_HEVC_ERR_INVAL;
                    if (size_id == 2)
                        out->dc_16x16[idx] = (uint8_t)dc;
                    else
                        out->dc_32x32[idx] = (uint8_t)dc;
                    next_coef = dc;
                }
                for (int i = 0; i < coef_num; ++i) {
                    int32_t delta = br_se(b);
                    next_coef = (next_coef + delta + 256) & 0xff;
                    if (size_id == 0)
                        out->list_4x4[idx][g_hevc_diag_4x4[i]] = (uint8_t)next_coef;
                    else if (size_id == 1)
                        out->list_8x8[idx][g_hevc_diag_8x8[i]] = (uint8_t)next_coef;
                    else if (size_id == 2)
                        out->list_16x16[idx][g_hevc_diag_8x8[i]] = (uint8_t)next_coef;
                    else
                        out->list_32x32[idx][g_hevc_diag_8x8[i]] = (uint8_t)next_coef;
                }
            }
            if (b->over)
                return AVD_HEVC_ERR_INVAL;
        }
    }
    return AVD_HEVC_OK;
}

static int parse_st_ref_pic_set(struct br *b, uint32_t st_rps_idx,
                                uint32_t num_st_rps,
                                const struct avd_hevc_st_rps *sps_rps,
                                struct avd_hevc_st_rps *out)
{
    memset(out, 0, sizeof(*out));
    bool inter_pred = (st_rps_idx != 0u) ? (br_u1(b) != 0u) : false;
    if (inter_pred) {
        uint32_t delta_idx_m1 = (st_rps_idx == num_st_rps) ? br_ue(b) : 0u;
        if (delta_idx_m1 + 1u > st_rps_idx)
            return AVD_HEVC_ERR_INVAL;
        uint32_t ref_idx = st_rps_idx - (delta_idx_m1 + 1u);
        const struct avd_hevc_st_rps *ref = &sps_rps[ref_idx];
        uint32_t delta_rps_sign = br_u1(b);
        uint32_t abs_delta_rps_m1 = br_ue(b);
        int32_t delta_rps = (1 - 2 * (int32_t)delta_rps_sign) * (int32_t)(abs_delta_rps_m1 + 1u);

        int32_t ref_np = ref->num_negative_pics;
        int32_t ref_pp = ref->num_positive_pics;
        uint8_t used[33];
        uint8_t use_delta[33];
        for (int32_t j = 0; j <= ref_np + ref_pp; ++j) {
            used[j] = (uint8_t)br_u1(b);
            use_delta[j] = used[j] ? 1u : (uint8_t)br_u1(b);
        }

        int32_t i = 0;
        for (int32_t j = ref_pp - 1; j >= 0; --j) {
            int32_t d_poc = ref->delta_poc_s1[j] + delta_rps;
            if (d_poc < 0 && use_delta[ref_np + j]) {
                if (i >= 16) return AVD_HEVC_ERR_INVAL;
                out->delta_poc_s0[i] = d_poc;
                out->used_by_curr_pic_s0[i] = used[ref_np + j];
                i++;
            }
        }
        if (delta_rps < 0 && use_delta[ref_np + ref_pp]) {
            if (i >= 16) return AVD_HEVC_ERR_INVAL;
            out->delta_poc_s0[i] = delta_rps;
            out->used_by_curr_pic_s0[i] = used[ref_np + ref_pp];
            i++;
        }
        for (int32_t j = 0; j < ref_np; ++j) {
            int32_t d_poc = ref->delta_poc_s0[j] + delta_rps;
            if (d_poc < 0 && use_delta[j]) {
                if (i >= 16) return AVD_HEVC_ERR_INVAL;
                out->delta_poc_s0[i] = d_poc;
                out->used_by_curr_pic_s0[i] = used[j];
                i++;
            }
        }
        out->num_negative_pics = (uint8_t)i;

        i = 0;
        for (int32_t j = ref_np - 1; j >= 0; --j) {
            int32_t d_poc = ref->delta_poc_s0[j] + delta_rps;
            if (d_poc > 0 && use_delta[j]) {
                if (i >= 16) return AVD_HEVC_ERR_INVAL;
                out->delta_poc_s1[i] = d_poc;
                out->used_by_curr_pic_s1[i] = used[j];
                i++;
            }
        }
        if (delta_rps > 0 && use_delta[ref_np + ref_pp]) {
            if (i >= 16) return AVD_HEVC_ERR_INVAL;
            out->delta_poc_s1[i] = delta_rps;
            out->used_by_curr_pic_s1[i] = used[ref_np + ref_pp];
            i++;
        }
        for (int32_t j = 0; j < ref_pp; ++j) {
            int32_t d_poc = ref->delta_poc_s1[j] + delta_rps;
            if (d_poc > 0 && use_delta[ref_np + j]) {
                if (i >= 16) return AVD_HEVC_ERR_INVAL;
                out->delta_poc_s1[i] = d_poc;
                out->used_by_curr_pic_s1[i] = used[ref_np + j];
                i++;
            }
        }
        out->num_positive_pics = (uint8_t)i;
    } else {
        uint32_t np = br_ue(b);
        uint32_t pp = br_ue(b);
        if (np > 16u || pp > 16u || np + pp > 16u)
            return AVD_HEVC_ERR_INVAL;
        out->num_negative_pics = (uint8_t)np;
        out->num_positive_pics = (uint8_t)pp;
        int32_t prev = 0;
        for (uint32_t i = 0; i < np; ++i) {
            uint32_t delta_m1 = br_ue(b);
            out->used_by_curr_pic_s0[i] = (uint8_t)br_u1(b);
            prev -= (int32_t)(delta_m1 + 1u);
            out->delta_poc_s0[i] = prev;
        }
        prev = 0;
        for (uint32_t i = 0; i < pp; ++i) {
            uint32_t delta_m1 = br_ue(b);
            out->used_by_curr_pic_s1[i] = (uint8_t)br_u1(b);
            prev += (int32_t)(delta_m1 + 1u);
            out->delta_poc_s1[i] = prev;
        }
    }
    return b->over ? AVD_HEVC_ERR_INVAL : AVD_HEVC_OK;
}

static void parse_vui(struct br *b, struct avd_hevc_sps *sps)
{
    sps->vui_present = true;
    sps->vui_aspect_ratio_present = br_u1(b) != 0u;
    if (sps->vui_aspect_ratio_present) {
        uint32_t idc = br_u(b, 8);
        if (idc == 255u) {
            sps->sar_width = (uint16_t)br_u(b, 16);
            sps->sar_height = (uint16_t)br_u(b, 16);
        }
    }
    if (br_u1(b)) /* overscan_info_present */
        (void)br_u1(b);
    sps->vui_video_signal_present = br_u1(b) != 0u;
    if (sps->vui_video_signal_present) {
        (void)br_u(b, 3); /* video_format */
        sps->vui_full_range = br_u1(b) != 0u;
        sps->vui_colour_desc_present = br_u1(b) != 0u;
        if (sps->vui_colour_desc_present) {
            sps->vui_colour_primaries = (uint8_t)br_u(b, 8);
            sps->vui_transfer_chars = (uint8_t)br_u(b, 8);
            sps->vui_matrix_coeffs = (uint8_t)br_u(b, 8);
        }
    }
    if (br_u1(b)) { /* chroma_loc_info_present */
        (void)br_ue(b);
        (void)br_ue(b);
    }
    (void)br_u1(b); /* neutral_chroma_indication */
    (void)br_u1(b); /* field_seq */
    (void)br_u1(b); /* frame_field_info_present */
    if (br_u1(b)) { /* default_display_window */
        (void)br_ue(b); (void)br_ue(b); (void)br_ue(b); (void)br_ue(b);
    }
}

int avd_hevc_parse_sps(const uint8_t *nal, uint32_t len,
                       struct avd_hevc_sps *out)
{
    if (!nal || len < 4u || !out)
        return AVD_HEVC_ERR_INVAL;
    if (((nal[0] >> 1) & 0x3fu) != AVD_HEVC_NAL_SPS)
        return AVD_HEVC_ERR_INVAL;

    memset(out, 0, sizeof(*out));
    avd_hevc_default_scaling_matrix(&out->scaling);
    struct br b;
    br_init(&b, nal, len, 2u);

    out->vps_id = (uint8_t)br_u(&b, 4);
    out->max_sub_layers_minus1 = (uint8_t)br_u(&b, 3);
    if (out->max_sub_layers_minus1 > 6u)
        return AVD_HEVC_ERR_INVAL;
    (void)br_u1(&b); /* temporal_id_nesting_flag */

    skip_profile_tier_level(&b, true, out->max_sub_layers_minus1);

    uint32_t sps_id = br_ue(&b);
    if (sps_id >= AVD_HEVC_MAX_SPS)
        return AVD_HEVC_ERR_INVAL;
    out->sps_id = (uint8_t)sps_id;

    uint32_t chroma_idc = br_ue(&b);
    if (chroma_idc != 1u)
        return AVD_HEVC_ERR_NOTSUP; /* 8-bit 4:2:0 only */
    out->chroma_format_idc = (uint8_t)chroma_idc;
    out->separate_colour_plane_flag = false;

    out->pic_width_in_luma_samples = br_ue(&b);
    out->pic_height_in_luma_samples = br_ue(&b);
    if (out->pic_width_in_luma_samples == 0u || out->pic_height_in_luma_samples == 0u ||
        out->pic_width_in_luma_samples > AVD_HEVC_MAX_WIDTH ||
        out->pic_height_in_luma_samples > AVD_HEVC_MAX_HEIGHT)
        return AVD_HEVC_ERR_NOTSUP;

    out->conformance_window_flag = br_u1(&b) != 0u;
    if (out->conformance_window_flag) {
        out->crop_left = br_ue(&b) * 2u;   /* SubWidthC = 2 for 4:2:0 */
        out->crop_right = br_ue(&b) * 2u;
        out->crop_top = br_ue(&b) * 2u;    /* SubHeightC = 2 for 4:2:0 */
        out->crop_bottom = br_ue(&b) * 2u;
    }
    if (out->crop_left + out->crop_right >= out->pic_width_in_luma_samples ||
        out->crop_top + out->crop_bottom >= out->pic_height_in_luma_samples)
        return AVD_HEVC_ERR_INVAL;
    out->disp_w = out->pic_width_in_luma_samples - out->crop_left - out->crop_right;
    out->disp_h = out->pic_height_in_luma_samples - out->crop_top - out->crop_bottom;

    out->bit_depth_luma_minus8 = (uint8_t)br_ue(&b);
    out->bit_depth_chroma_minus8 = (uint8_t)br_ue(&b);
    if (!((out->bit_depth_luma_minus8 == 0u && out->bit_depth_chroma_minus8 == 0u) ||
          (out->bit_depth_luma_minus8 == 2u && out->bit_depth_chroma_minus8 == 2u)))
        return AVD_HEVC_ERR_NOTSUP; /* 8-bit Main or 10-bit Main10 only */

    out->log2_max_pic_order_cnt_lsb_minus4 = (uint8_t)br_ue(&b);
    if (out->log2_max_pic_order_cnt_lsb_minus4 > 12u)
        return AVD_HEVC_ERR_INVAL;

    bool sub_layer_ordering_present = br_u1(&b) != 0u;
    uint32_t start_sl = sub_layer_ordering_present ? 0u : out->max_sub_layers_minus1;
    for (uint32_t i = start_sl; i <= out->max_sub_layers_minus1; ++i) {
        uint32_t max_dec = br_ue(&b);
        uint32_t max_reo = br_ue(&b);
        (void)br_ue(&b); /* max_latency_increase_plus1 */
        if (i == out->max_sub_layers_minus1) {
            out->max_dec_pic_buffering_minus1 = (uint8_t)((max_dec > 15u) ? 15u : max_dec);
            out->max_num_reorder_pics = (uint8_t)((max_reo > 15u) ? 15u : max_reo);
        }
    }

    out->log2_min_luma_coding_block_size_minus3 = (uint8_t)br_ue(&b);
    out->log2_diff_max_min_luma_coding_block_size = (uint8_t)br_ue(&b);
    out->log2_min_luma_transform_block_size_minus2 = (uint8_t)br_ue(&b);
    out->log2_diff_max_min_luma_transform_block_size = (uint8_t)br_ue(&b);
    out->max_transform_hierarchy_depth_inter = (uint8_t)br_ue(&b);
    out->max_transform_hierarchy_depth_intra = (uint8_t)br_ue(&b);

    uint32_t ctb_log2 = (uint32_t)out->log2_min_luma_coding_block_size_minus3 + 3u +
                        (uint32_t)out->log2_diff_max_min_luma_coding_block_size;
    if (ctb_log2 < 4u || ctb_log2 > 6u)
        return AVD_HEVC_ERR_INVAL;

    out->scaling_list_enabled = br_u1(&b) != 0u;
    if (out->scaling_list_enabled) {
        out->scaling_list_data_present = br_u1(&b) != 0u;
        if (out->scaling_list_data_present) {
            int rc = parse_scaling_list_data(&b, &out->scaling, NULL);
            if (rc != AVD_HEVC_OK)
                return rc;
        }
    }

    out->amp_enabled = br_u1(&b) != 0u;
    out->sample_adaptive_offset_enabled = br_u1(&b) != 0u;
    out->pcm_enabled = br_u1(&b) != 0u;
    if (out->pcm_enabled) {
        out->pcm_sample_bit_depth_luma_minus1 = (uint8_t)br_u(&b, 4);
        out->pcm_sample_bit_depth_chroma_minus1 = (uint8_t)br_u(&b, 4);
        out->log2_min_pcm_luma_coding_block_size_minus3 = (uint8_t)br_ue(&b);
        out->log2_diff_max_min_pcm_luma_coding_block_size = (uint8_t)br_ue(&b);
        out->pcm_loop_filter_disabled = br_u1(&b) != 0u;
    }

    uint32_t num_st = br_ue(&b);
    if (num_st > 64u)
        return AVD_HEVC_ERR_INVAL;
    out->num_short_term_ref_pic_sets = (uint8_t)num_st;
    for (uint32_t i = 0; i < num_st; ++i) {
        int rc = parse_st_ref_pic_set(&b, i, num_st, out->st_rps, &out->st_rps[i]);
        if (rc != AVD_HEVC_OK)
            return rc;
    }

    out->long_term_ref_pics_present = br_u1(&b) != 0u;
    if (out->long_term_ref_pics_present) {
        uint32_t nlt = br_ue(&b);
        if (nlt > AVD_HEVC_MAX_LT_SPS)
            return AVD_HEVC_ERR_INVAL;
        out->num_long_term_ref_pics_sps = (uint8_t)nlt;
        int poc_bits = (int)out->log2_max_pic_order_cnt_lsb_minus4 + 4;
        for (uint32_t i = 0; i < nlt; ++i) {
            out->lt_ref_pic_poc_lsb_sps[i] = br_u(&b, poc_bits);
            out->used_by_curr_pic_lt_sps[i] = (uint8_t)br_u1(&b);
        }
    }

    out->sps_temporal_mvp_enabled = br_u1(&b) != 0u;
    out->strong_intra_smoothing_enabled = br_u1(&b) != 0u;
    if (br_u1(&b)) /* vui_parameters_present */
        parse_vui(&b, out);

    if (b.over)
        return AVD_HEVC_ERR_INVAL;
    out->valid = true;
    return AVD_HEVC_OK;
}

int avd_hevc_parse_pps(const uint8_t *nal, uint32_t len,
                       const struct avd_hevc_sps sps_tbl[AVD_HEVC_MAX_SPS],
                       struct avd_hevc_pps *out)
{
    if (!nal || len < 3u || !out)
        return AVD_HEVC_ERR_INVAL;
    if (((nal[0] >> 1) & 0x3fu) != AVD_HEVC_NAL_PPS)
        return AVD_HEVC_ERR_INVAL;

    memset(out, 0, sizeof(*out));
    struct br b;
    br_init(&b, nal, len, 2u);

    uint32_t pps_id = br_ue(&b);
    uint32_t sps_id = br_ue(&b);
    if (pps_id >= AVD_HEVC_MAX_PPS || sps_id >= AVD_HEVC_MAX_SPS)
        return AVD_HEVC_ERR_INVAL;
    out->pps_id = (uint8_t)pps_id;
    out->sps_id = (uint8_t)sps_id;

    const struct avd_hevc_sps *sps = (sps_tbl && sps_tbl[sps_id].valid) ? &sps_tbl[sps_id] : NULL;
    if (sps)
        out->scaling = sps->scaling;
    else
        avd_hevc_default_scaling_matrix(&out->scaling);

    out->dependent_slice_segments_enabled = br_u1(&b) != 0u;
    out->output_flag_present = br_u1(&b) != 0u;
    out->num_extra_slice_header_bits = (uint8_t)br_u(&b, 3);
    out->sign_data_hiding_enabled = br_u1(&b) != 0u;
    out->cabac_init_present = br_u1(&b) != 0u;
    out->num_ref_idx_l0_default_active_minus1 = (uint8_t)br_ue(&b);
    out->num_ref_idx_l1_default_active_minus1 = (uint8_t)br_ue(&b);
    out->init_qp_minus26 = (int8_t)br_se(&b);
    out->constrained_intra_pred = br_u1(&b) != 0u;
    out->transform_skip_enabled = br_u1(&b) != 0u;
    out->cu_qp_delta_enabled = br_u1(&b) != 0u;
    if (out->cu_qp_delta_enabled)
        out->diff_cu_qp_delta_depth = (uint8_t)br_ue(&b);
    out->pps_cb_qp_offset = (int8_t)br_se(&b);
    out->pps_cr_qp_offset = (int8_t)br_se(&b);
    out->pps_slice_chroma_qp_offsets_present = br_u1(&b) != 0u;
    out->weighted_pred = br_u1(&b) != 0u;
    out->weighted_bipred = br_u1(&b) != 0u;
    out->transquant_bypass_enabled = br_u1(&b) != 0u;
    out->tiles_enabled = br_u1(&b) != 0u;
    out->entropy_coding_sync_enabled = br_u1(&b) != 0u;

    if (out->tiles_enabled) {
        uint32_t nc = br_ue(&b);
        uint32_t nr = br_ue(&b);
        if (nc >= AVD_HEVC_MAX_TILE_COLS || nr >= AVD_HEVC_MAX_TILE_ROWS)
            return AVD_HEVC_ERR_INVAL;
        out->num_tile_columns_minus1 = (uint8_t)nc;
        out->num_tile_rows_minus1 = (uint8_t)nr;
        out->uniform_spacing = br_u1(&b) != 0u;
        if (!out->uniform_spacing) {
            for (uint32_t i = 0; i < nc; ++i)
                out->column_width_minus1[i] = (uint16_t)br_ue(&b);
            for (uint32_t i = 0; i < nr; ++i)
                out->row_height_minus1[i] = (uint16_t)br_ue(&b);
        }
        out->loop_filter_across_tiles_enabled = br_u1(&b) != 0u;
    } else {
        out->loop_filter_across_tiles_enabled = true;
    }

    out->pps_loop_filter_across_slices_enabled = br_u1(&b) != 0u;
    out->deblocking_filter_control_present = br_u1(&b) != 0u;
    if (out->deblocking_filter_control_present) {
        out->deblocking_filter_override_enabled = br_u1(&b) != 0u;
        out->pps_deblocking_filter_disabled = br_u1(&b) != 0u;
        if (!out->pps_deblocking_filter_disabled) {
            out->pps_beta_offset_div2 = (int8_t)br_se(&b);
            out->pps_tc_offset_div2 = (int8_t)br_se(&b);
        }
    }

    out->pps_scaling_list_data_present = br_u1(&b) != 0u;
    if (out->pps_scaling_list_data_present) {
        int rc = parse_scaling_list_data(&b, &out->scaling, sps ? &sps->scaling : NULL);
        if (rc != AVD_HEVC_OK)
            return rc;
    }

    out->lists_modification_present = br_u1(&b) != 0u;
    out->log2_parallel_merge_level_minus2 = (uint8_t)br_ue(&b);
    out->slice_segment_header_extension_present = br_u1(&b) != 0u;

    if (b.over)
        return AVD_HEVC_ERR_INVAL;
    out->valid = true;
    return AVD_HEVC_OK;
}

static uint32_t ceil_log2_u32(uint32_t v)
{
    uint32_t r = 0u;
    if (v <= 1u)
        return 0u;
    v--;
    while (v > 0u) {
        r++;
        v >>= 1;
    }
    return r;
}

static void parse_pred_weight_table(struct br *b,
                                    const struct avd_hevc_slice_hdr *sl,
                                    struct avd_hevc_pred_weight_table *wt)
{
    memset(wt, 0, sizeof(*wt));
    wt->luma_log2_weight_denom = (uint8_t)br_ue(b);
    wt->delta_chroma_log2_weight_denom = (int8_t)br_se(b);

    uint8_t l0_w[16] = {0}, l0_cw[16] = {0};
    for (uint32_t i = 0; i <= sl->num_ref_idx_l0_active_minus1 && i < 16u; ++i)
        l0_w[i] = (uint8_t)br_u1(b);
    for (uint32_t i = 0; i <= sl->num_ref_idx_l0_active_minus1 && i < 16u; ++i)
        l0_cw[i] = (uint8_t)br_u1(b);
    for (uint32_t i = 0; i <= sl->num_ref_idx_l0_active_minus1 && i < 16u; ++i) {
        if (l0_w[i]) {
            wt->delta_luma_weight_l0[i] = (int8_t)br_se(b);
            wt->luma_offset_l0[i] = (int16_t)br_se(b);
        }
        if (l0_cw[i]) {
            wt->delta_chroma_weight_l0[i][0] = (int8_t)br_se(b);
            wt->chroma_offset_l0[i][0] = (int16_t)br_se(b);
            wt->delta_chroma_weight_l0[i][1] = (int8_t)br_se(b);
            wt->chroma_offset_l0[i][1] = (int16_t)br_se(b);
        }
    }

    if (sl->slice_type == AVD_HEVC_SLICE_B) {
        uint8_t l1_w[16] = {0}, l1_cw[16] = {0};
        for (uint32_t i = 0; i <= sl->num_ref_idx_l1_active_minus1 && i < 16u; ++i)
            l1_w[i] = (uint8_t)br_u1(b);
        for (uint32_t i = 0; i <= sl->num_ref_idx_l1_active_minus1 && i < 16u; ++i)
            l1_cw[i] = (uint8_t)br_u1(b);
        for (uint32_t i = 0; i <= sl->num_ref_idx_l1_active_minus1 && i < 16u; ++i) {
            if (l1_w[i]) {
                wt->delta_luma_weight_l1[i] = (int8_t)br_se(b);
                wt->luma_offset_l1[i] = (int16_t)br_se(b);
            }
            if (l1_cw[i]) {
                wt->delta_chroma_weight_l1[i][0] = (int8_t)br_se(b);
                wt->chroma_offset_l1[i][0] = (int16_t)br_se(b);
                wt->delta_chroma_weight_l1[i][1] = (int8_t)br_se(b);
                wt->chroma_offset_l1[i][1] = (int16_t)br_se(b);
            }
        }
    }
}

static uint32_t count_num_pic_total_curr(const struct avd_hevc_slice_hdr *sl)
{
    uint32_t n = 0u;
    for (uint32_t i = 0; i < sl->st_rps.num_negative_pics; ++i)
        if (sl->st_rps.used_by_curr_pic_s0[i]) n++;
    for (uint32_t i = 0; i < sl->st_rps.num_positive_pics; ++i)
        if (sl->st_rps.used_by_curr_pic_s1[i]) n++;
    for (uint32_t i = 0; i < (uint32_t)sl->num_long_term_sps + sl->num_long_term_pics && i < 16u; ++i)
        if (sl->lt_used_by_curr[i]) n++;
    return n;
}

int avd_hevc_parse_slice_header(const uint8_t *nal, uint32_t len,
                                const struct avd_hevc_sps sps_tbl[AVD_HEVC_MAX_SPS],
                                const struct avd_hevc_pps pps_tbl[AVD_HEVC_MAX_PPS],
                                const struct avd_hevc_slice_hdr *prev_indep,
                                struct avd_hevc_slice_hdr *out)
{
    if (!nal || len < 3u || !sps_tbl || !pps_tbl || !out)
        return AVD_HEVC_ERR_INVAL;

    uint8_t nut = (uint8_t)((nal[0] >> 1) & 0x3fu);
    uint8_t tid = (uint8_t)(nal[1] & 0x07u);
    if (tid == 0u)
        return AVD_HEVC_ERR_INVAL;

    memset(out, 0, sizeof(*out));
    out->nal_unit_type = nut;
    out->nuh_temporal_id_plus1 = tid;
    out->is_idr = (nut == AVD_HEVC_NAL_IDR_W_RADL || nut == AVD_HEVC_NAL_IDR_N_LP);
    out->is_bla = (nut == AVD_HEVC_NAL_BLA_W_LP || nut == AVD_HEVC_NAL_BLA_W_RADL ||
                   nut == AVD_HEVC_NAL_BLA_N_LP);
    out->is_cra = (nut == AVD_HEVC_NAL_CRA_NUT);
    out->is_rap = (nut >= 16u && nut <= 23u);
    out->pic_output_flag = true;
    out->collocated_from_l0 = true;

    struct br b;
    br_init(&b, nal, len, 2u);

    out->first_slice_segment_in_pic = br_u1(&b) != 0u;
    if (out->is_rap)
        out->no_output_of_prior_pics = br_u1(&b) != 0u;

    uint32_t pps_id = br_ue(&b);
    if (pps_id >= AVD_HEVC_MAX_PPS || !pps_tbl[pps_id].valid)
        return AVD_HEVC_ERR_INVAL;
    const struct avd_hevc_pps *pps = &pps_tbl[pps_id];
    if (pps->sps_id >= AVD_HEVC_MAX_SPS || !sps_tbl[pps->sps_id].valid)
        return AVD_HEVC_ERR_INVAL;
    const struct avd_hevc_sps *sps = &sps_tbl[pps->sps_id];
    out->pps_id = (uint8_t)pps_id;

    uint32_t ctb_log2 = (uint32_t)sps->log2_min_luma_coding_block_size_minus3 + 3u +
                        (uint32_t)sps->log2_diff_max_min_luma_coding_block_size;
    uint32_t ctb_size = 1u << ctb_log2;
    uint32_t pic_ctbs_w = (sps->pic_width_in_luma_samples + ctb_size - 1u) / ctb_size;
    uint32_t pic_ctbs_h = (sps->pic_height_in_luma_samples + ctb_size - 1u) / ctb_size;
    uint32_t pic_size_ctbs = pic_ctbs_w * pic_ctbs_h;

    if (!out->first_slice_segment_in_pic) {
        if (pps->dependent_slice_segments_enabled)
            out->dependent_slice_segment = br_u1(&b) != 0u;
        uint32_t addr_bits = ceil_log2_u32(pic_size_ctbs);
        out->slice_segment_addr = (addr_bits > 0u) ? br_u(&b, (int)addr_bits) : 0u;
    }

    if (out->dependent_slice_segment) {
        if (!prev_indep)
            return AVD_HEVC_ERR_INVAL;
        uint32_t saved_addr = out->slice_segment_addr;
        uint8_t saved_pps = out->pps_id;
        *out = *prev_indep;
        out->nal_unit_type = nut;
        out->nuh_temporal_id_plus1 = tid;
        out->first_slice_segment_in_pic = false;
        out->dependent_slice_segment = true;
        out->slice_segment_addr = saved_addr;
        out->pps_id = saved_pps;
        out->num_entry_point_offsets = 0u;
    } else {
        for (uint8_t i = 0; i < pps->num_extra_slice_header_bits; ++i)
            (void)br_u1(&b);
        uint32_t st = br_ue(&b);
        if (st > 2u)
            return AVD_HEVC_ERR_INVAL;
        out->slice_type = (uint8_t)st;

        if (pps->output_flag_present)
            out->pic_output_flag = br_u1(&b) != 0u;

        out->slice_sao_luma = false;
        out->slice_sao_chroma = false;
        out->slice_loop_filter_across_slices_enabled = pps->pps_loop_filter_across_slices_enabled;
        out->deblocking_filter_disabled = pps->pps_deblocking_filter_disabled;
        out->slice_beta_offset_div2 = pps->pps_beta_offset_div2;
        out->slice_tc_offset_div2 = pps->pps_tc_offset_div2;

        if (!out->is_idr) {
            int poc_bits = (int)sps->log2_max_pic_order_cnt_lsb_minus4 + 4;
            out->slice_pic_order_cnt_lsb = br_u(&b, poc_bits);
            bool st_from_sps = br_u1(&b) != 0u;
            if (!st_from_sps) {
                int rc = parse_st_ref_pic_set(&b, sps->num_short_term_ref_pic_sets,
                                              sps->num_short_term_ref_pic_sets,
                                              sps->st_rps, &out->st_rps);
                if (rc != AVD_HEVC_OK)
                    return rc;
            } else if (sps->num_short_term_ref_pic_sets > 0u) {
                uint32_t idx = 0u;
                if (sps->num_short_term_ref_pic_sets > 1u) {
                    uint32_t bits = ceil_log2_u32(sps->num_short_term_ref_pic_sets);
                    idx = br_u(&b, (int)bits);
                }
                if (idx >= sps->num_short_term_ref_pic_sets)
                    return AVD_HEVC_ERR_INVAL;
                out->st_rps = sps->st_rps[idx];
            }

            if (sps->long_term_ref_pics_present) {
                if (sps->num_long_term_ref_pics_sps > 0u)
                    out->num_long_term_sps = (uint8_t)br_ue(&b);
                out->num_long_term_pics = (uint8_t)br_ue(&b);
                uint32_t nlt = (uint32_t)out->num_long_term_sps + out->num_long_term_pics;
                if (nlt > 16u)
                    return AVD_HEVC_ERR_INVAL;
                int sps_lt_bits = (int)ceil_log2_u32(sps->num_long_term_ref_pics_sps);
                for (uint32_t i = 0; i < nlt; ++i) {
                    if (i < out->num_long_term_sps) {
                        uint32_t lt_idx = (sps->num_long_term_ref_pics_sps > 1u)
                                              ? br_u(&b, sps_lt_bits) : 0u;
                        if (lt_idx >= sps->num_long_term_ref_pics_sps)
                            return AVD_HEVC_ERR_INVAL;
                        out->lt_poc_lsb[i] = sps->lt_ref_pic_poc_lsb_sps[lt_idx];
                        out->lt_used_by_curr[i] = sps->used_by_curr_pic_lt_sps[lt_idx];
                    } else {
                        out->lt_poc_lsb[i] = br_u(&b, poc_bits);
                        out->lt_used_by_curr[i] = (uint8_t)br_u1(&b);
                    }
                    out->lt_delta_poc_msb_present[i] = br_u1(&b) != 0u;
                    if (out->lt_delta_poc_msb_present[i])
                        out->lt_delta_poc_msb_cycle[i] = br_ue(&b);
                }
            }

            if (sps->sps_temporal_mvp_enabled)
                out->slice_temporal_mvp_enabled = br_u1(&b) != 0u;
        }

        if (sps->sample_adaptive_offset_enabled) {
            out->slice_sao_luma = br_u1(&b) != 0u;
            out->slice_sao_chroma = br_u1(&b) != 0u;
        }

        if (out->slice_type == AVD_HEVC_SLICE_P || out->slice_type == AVD_HEVC_SLICE_B) {
            out->num_ref_idx_l0_active_minus1 = pps->num_ref_idx_l0_default_active_minus1;
            out->num_ref_idx_l1_active_minus1 = pps->num_ref_idx_l1_default_active_minus1;
            if (br_u1(&b)) { /* num_ref_idx_active_override_flag */
                out->num_ref_idx_l0_active_minus1 = (uint8_t)br_ue(&b);
                if (out->slice_type == AVD_HEVC_SLICE_B)
                    out->num_ref_idx_l1_active_minus1 = (uint8_t)br_ue(&b);
            }
            if (out->num_ref_idx_l0_active_minus1 > 14u ||
                out->num_ref_idx_l1_active_minus1 > 14u)
                return AVD_HEVC_ERR_INVAL;

            uint32_t total_curr = count_num_pic_total_curr(out);
            if (pps->lists_modification_present && total_curr > 1u) {
                int entry_bits = (int)ceil_log2_u32(total_curr);
                out->ref_pic_list_modification_flag_l0 = br_u1(&b) != 0u;
                if (out->ref_pic_list_modification_flag_l0) {
                    for (uint32_t i = 0; i <= out->num_ref_idx_l0_active_minus1; ++i)
                        out->list_entry_l0[i] = (uint8_t)br_u(&b, entry_bits);
                }
                if (out->slice_type == AVD_HEVC_SLICE_B) {
                    out->ref_pic_list_modification_flag_l1 = br_u1(&b) != 0u;
                    if (out->ref_pic_list_modification_flag_l1) {
                        for (uint32_t i = 0; i <= out->num_ref_idx_l1_active_minus1; ++i)
                            out->list_entry_l1[i] = (uint8_t)br_u(&b, entry_bits);
                    }
                }
            }

            if (out->slice_type == AVD_HEVC_SLICE_B)
                out->mvd_l1_zero = br_u1(&b) != 0u;
            if (pps->cabac_init_present)
                out->cabac_init = br_u1(&b) != 0u;
            if (out->slice_temporal_mvp_enabled) {
                if (out->slice_type == AVD_HEVC_SLICE_B)
                    out->collocated_from_l0 = br_u1(&b) != 0u;
                bool use_l0 = (out->slice_type == AVD_HEVC_SLICE_P) || out->collocated_from_l0;
                uint8_t max_col = use_l0 ? out->num_ref_idx_l0_active_minus1
                                         : out->num_ref_idx_l1_active_minus1;
                if (max_col > 0u)
                    out->collocated_ref_idx = (uint8_t)br_ue(&b);
                if (out->collocated_ref_idx > max_col)
                    out->collocated_ref_idx = 0u;
            }
            if ((pps->weighted_pred && out->slice_type == AVD_HEVC_SLICE_P) ||
                (pps->weighted_bipred && out->slice_type == AVD_HEVC_SLICE_B)) {
                parse_pred_weight_table(&b, out, &out->pred_weight_table);
            }
            out->five_minus_max_num_merge_cand = (uint8_t)br_ue(&b);
            if (out->five_minus_max_num_merge_cand > 4u)
                return AVD_HEVC_ERR_INVAL;
        }

        out->slice_qp_delta = (int8_t)br_se(&b);
        if (pps->pps_slice_chroma_qp_offsets_present) {
            out->slice_cb_qp_offset = (int8_t)br_se(&b);
            out->slice_cr_qp_offset = (int8_t)br_se(&b);
        }

        bool dblk_override = false;
        if (pps->deblocking_filter_override_enabled)
            dblk_override = br_u1(&b) != 0u;
        if (dblk_override) {
            out->deblocking_filter_disabled = br_u1(&b) != 0u;
            if (!out->deblocking_filter_disabled) {
                out->slice_beta_offset_div2 = (int8_t)br_se(&b);
                out->slice_tc_offset_div2 = (int8_t)br_se(&b);
            }
        }
        if (pps->pps_loop_filter_across_slices_enabled &&
            (out->slice_sao_luma || out->slice_sao_chroma ||
             !out->deblocking_filter_disabled)) {
            out->slice_loop_filter_across_slices_enabled = br_u1(&b) != 0u;
        }
    }

    if (pps->tiles_enabled || pps->entropy_coding_sync_enabled) {
        uint32_t nep = br_ue(&b);
        if (nep > AVD_HEVC_MAX_ENTRY_POINTS)
            return AVD_HEVC_ERR_INVAL;
        out->num_entry_point_offsets = nep;
        if (nep > 0u) {
            uint32_t off_len_m1 = br_ue(&b);
            if (off_len_m1 > 31u)
                return AVD_HEVC_ERR_INVAL;
            for (uint32_t i = 0; i < nep; ++i)
                out->entry_point_offsets[i] = br_u(&b, (int)(off_len_m1 + 1u)) + 1u;
        }
    }

    if (pps->slice_segment_header_extension_present) {
        uint32_t ext_len = br_ue(&b);
        for (uint32_t i = 0; i < ext_len; ++i)
            (void)br_u(&b, 8);
    }

    br_byte_align(&b);
    if (b.over)
        return AVD_HEVC_ERR_INVAL;
    out->data_byte_offset = br_raw_byte_pos(&b);
    if (out->data_byte_offset >= len)
        return AVD_HEVC_ERR_INVAL;
    return AVD_HEVC_OK;
}
