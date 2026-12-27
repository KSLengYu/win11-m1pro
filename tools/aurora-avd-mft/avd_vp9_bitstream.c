/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_vp9_bitstream.c - VP9 IVF, superframe, uncompressed/compressed header,
 * boolean range coder, and forward/backward probability adaptation.
 *
 * Header/range-coder logic follows VP9 spec / eiln/avd (MIT) & v4l2-vp9.c (GPL-2.0).
 * Probability adaptation & tiling checks ported from aurora-silicon/linux (GPL-2.0).
 */

#include "avd_vp9_bitstream.h"

#include <string.h>

#define VP9_SYNCCODE 0x498342u
#define VP9_MIN_TILE_WIDTH_B64 4u
#define VP9_MAX_TILE_WIDTH_B64 64u

static uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd_le64(const uint8_t *p)
{
    return (uint64_t)rd_le32(p) | ((uint64_t)rd_le32(p + 4) << 32);
}

static uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static uint32_t rd_le_var(const uint8_t *p, uint32_t nbytes)
{
    uint32_t v = 0u;
    for (uint32_t i = 0; i < nbytes; ++i)
        v |= (uint32_t)p[i] << (i * 8u);
    return v;
}

/* ---------------- IVF container ---------------- */

int avd_vp9_ivf_parse_header(const uint8_t *data, size_t len, struct avd_vp9_ivf_header *out)
{
    if (!data || !out || len < 32u)
        return AVD_VP9_ERR_INVAL;
    if (memcmp(data, "DKIF", 4) != 0)
        return AVD_VP9_ERR_INVAL;
    if (rd_le16(data + 4) != 0u || rd_le16(data + 6) < 32u)
        return AVD_VP9_ERR_INVAL;
    if (memcmp(data + 8, "VP90", 4) != 0)
        return AVD_VP9_ERR_UNSUP;

    memset(out, 0, sizeof(*out));
    out->width = rd_le16(data + 12);
    out->height = rd_le16(data + 14);
    out->rate = rd_le32(data + 16);
    out->scale = rd_le32(data + 20);
    out->num_frames = rd_le32(data + 24);
    return AVD_VP9_OK;
}

int avd_vp9_ivf_next_frame(const uint8_t *data, size_t len, size_t *pos,
                           const uint8_t **out_pkt, uint32_t *out_size, uint64_t *out_pts)
{
    if (!data || !pos || !out_pkt || !out_size || !out_pts)
        return AVD_VP9_ERR_INVAL;
    if (*pos >= len)
        return 0; /* EOF */
    if (len - *pos < 12u)
        return AVD_VP9_ERR_INVAL;

    uint32_t sz = rd_le32(data + *pos);
    uint64_t pts = rd_le64(data + *pos + 4);
    size_t hdr_end = *pos + 12u;
    if (sz == 0u || sz > len - hdr_end)
        return AVD_VP9_ERR_INVAL;

    *out_pkt = data + hdr_end;
    *out_size = sz;
    *out_pts = pts;
    *pos = hdr_end + sz;
    return 1;
}

/* ---------------- Annex-B superframe splitter (VP9 B.3) ---------------- */

int avd_vp9_split_superframe(const uint8_t *data, uint32_t len,
                             struct avd_vp9_superframe_entry *entries,
                             uint32_t max_entries, uint32_t *out_count)
{
    if (!data || len == 0u || !entries || max_entries == 0u || !out_count)
        return AVD_VP9_ERR_INVAL;

    uint8_t marker = data[len - 1u];
    if ((marker & 0xe0u) == 0xc0u) {
        uint32_t bytes_per_sz = ((marker >> 3) & 0x3u) + 1u;
        uint32_t num_frames = (marker & 0x7u) + 1u;
        uint32_t index_size = 2u + num_frames * bytes_per_sz;

        if (len >= index_size && data[len - index_size] == marker) {
            if (num_frames > max_entries)
                return AVD_VP9_ERR_NOSPC;
            uint32_t payload_limit = len - index_size;
            uint32_t cur = 0u;
            const uint8_t *sz_ptr = data + len - index_size + 1u;
            for (uint32_t i = 0; i < num_frames; ++i) {
                uint32_t fsz = rd_le_var(sz_ptr + i * bytes_per_sz, bytes_per_sz);
                if (fsz == 0u || fsz > payload_limit - cur)
                    return AVD_VP9_ERR_INVAL;
                entries[i].offset = cur;
                entries[i].size = fsz;
                cur += fsz;
            }
            if (cur != payload_limit)
                return AVD_VP9_ERR_INVAL;
            *out_count = num_frames;
            return AVD_VP9_OK;
        }
    }

    entries[0].offset = 0u;
    entries[0].size = len;
    *out_count = 1u;
    return AVD_VP9_OK;
}

/* ---------------- Strict MSB bitreader ---------------- */

struct vp9_br {
    const uint8_t *data;
    uint32_t       len;
    uint32_t       bit_pos;
    bool           err;
};

static uint32_t br_bits_left(const struct vp9_br *b)
{
    uint32_t total = b->len * 8u;
    return (b->bit_pos <= total) ? (total - b->bit_pos) : 0u;
}

static uint32_t br_read_bits(struct vp9_br *b, uint32_t n)
{
    if (n == 0u)
        return 0u;
    if (n > 32u || n > br_bits_left(b)) {
        b->err = true;
        return 0u;
    }
    uint32_t val = 0u;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t byte_idx = b->bit_pos >> 3;
        uint32_t shift = 7u - (b->bit_pos & 7u);
        val = (val << 1) | ((uint32_t)(b->data[byte_idx] >> shift) & 1u);
        b->bit_pos++;
    }
    return val;
}

static uint32_t br_read_bit(struct vp9_br *b)
{
    return br_read_bits(b, 1u);
}

static int32_t br_read_sbits_inv(struct vp9_br *b, uint32_t n)
{
    int32_t v = (int32_t)br_read_bits(b, n);
    return br_read_bit(b) ? -v : v;
}

static uint32_t br_read_increment(struct vp9_br *b, uint32_t rmin, uint32_t rmax)
{
    uint32_t v = rmin;
    while (v < rmax) {
        if (br_bits_left(b) < 1u) {
            b->err = true;
            return v;
        }
        if (br_read_bit(b))
            v++;
        else
            break;
    }
    return v;
}

static void br_align_byte(struct vp9_br *b)
{
    uint32_t rem = b->bit_pos & 7u;
    if (rem != 0u) {
        uint32_t pad = 8u - rem;
        (void)br_read_bits(b, pad);
    }
}

/* ---------------- Tiling checks (matching avd-vp9.c) ---------------- */

int avd_vp9_check_tiling(const struct avd_vp9_frame_hdr *hdr)
{
    if (!hdr || hdr->width == 0u || hdr->height == 0u)
        return AVD_VP9_ERR_INVAL;

    uint32_t sb_64_cols = (((hdr->width + 7u) >> 3) + 7u) >> 3;
    uint32_t sb_64_rows = (((hdr->height + 7u) >> 3) + 7u) >> 3;
    uint32_t min_log2 = 0u, max_log2 = 1u;

    if (hdr->tile_rows_log2 > AVD_VP9_MAX_TILE_ROWS_LOG2 ||
        (1u << hdr->tile_rows_log2) > sb_64_rows)
        return AVD_VP9_ERR_INVAL;

    while ((VP9_MAX_TILE_WIDTH_B64 << min_log2) < sb_64_cols)
        min_log2++;
    while ((sb_64_cols >> max_log2) >= VP9_MIN_TILE_WIDTH_B64)
        max_log2++;
    max_log2--;
    if (max_log2 > AVD_VP9_MAX_TILE_COLS_LOG2)
        max_log2 = AVD_VP9_MAX_TILE_COLS_LOG2;

    if (hdr->tile_cols_log2 < min_log2 || hdr->tile_cols_log2 > max_log2)
        return AVD_VP9_ERR_INVAL;

    return AVD_VP9_OK;
}

int avd_vp9_next_tile(const uint8_t *data, uint32_t payload, bool last,
                      uint32_t *offset, uint32_t *size)
{
    if (!data || !offset || !size)
        return AVD_VP9_ERR_INVAL;
    uint32_t off = *offset;
    if (off > payload)
        return AVD_VP9_ERR_INVAL;

    uint32_t tile_size;
    if (last) {
        tile_size = payload - off;
    } else {
        if (payload - off < 4u)
            return AVD_VP9_ERR_INVAL;
        tile_size = rd_be32(data + off);
        off += 4u;
        if (tile_size > payload - off)
            return AVD_VP9_ERR_INVAL;
    }
    if (tile_size == 0u)
        return AVD_VP9_ERR_INVAL;

    *offset = off;
    *size = tile_size;
    return AVD_VP9_OK;
}

int avd_vp9_parse_tiles(const uint8_t *data, uint32_t payload, struct avd_vp9_frame_hdr *hdr)
{
    if (!data || !hdr)
        return AVD_VP9_ERR_INVAL;
    if (hdr->tile_rows_log2 > AVD_VP9_MAX_TILE_ROWS_LOG2 ||
        hdr->tile_cols_log2 > AVD_VP9_MAX_TILE_COLS_LOG2)
        return AVD_VP9_ERR_INVAL;

    if (hdr->uncompressed_header_size > payload ||
        hdr->compressed_header_size > payload - hdr->uncompressed_header_size)
        return AVD_VP9_ERR_INVAL;

    uint32_t offset = hdr->uncompressed_header_size + hdr->compressed_header_size;
    uint32_t num_rows = 1u << hdr->tile_rows_log2;
    uint32_t num_cols = 1u << hdr->tile_cols_log2;
    if (num_rows * num_cols > AVD_VP9_MAX_TILES)
        return AVD_VP9_ERR_INVAL;

    uint32_t idx = 0u;
    for (uint32_t r = 0; r < num_rows; ++r) {
        for (uint32_t c = 0; c < num_cols; ++c) {
            uint32_t tsz = 0u;
            bool last = (r == num_rows - 1u) && (c == num_cols - 1u);
            int rc = avd_vp9_next_tile(data, payload, last, &offset, &tsz);
            if (rc != AVD_VP9_OK)
                return rc;
            hdr->tiles[idx].offset = offset;
            hdr->tiles[idx].size = tsz;
            idx++;
            offset += tsz;
        }
    }
    hdr->num_tiles = idx;
    return AVD_VP9_OK;
}

/* ---------------- Parser state & uncompressed header ---------------- */

static void set_default_lf_deltas(int8_t ref_deltas[4], int8_t mode_deltas[2])
{
    ref_deltas[0] = 1;
    ref_deltas[1] = 0;
    ref_deltas[2] = -1;
    ref_deltas[3] = -1;
    mode_deltas[0] = 0;
    mode_deltas[1] = 0;
}

void avd_vp9_parser_reset(struct avd_vp9_parser_state *st)
{
    if (!st)
        return;
    memset(st, 0, sizeof(*st));
    for (int i = 0; i < 4; ++i)
        st->frame_context[i] = avd_vp9_default_probs;
    set_default_lf_deltas(st->lf_ref_deltas, st->lf_mode_deltas);
    st->initialized = true;
}

static bool parse_color_config(struct vp9_br *br, struct avd_vp9_frame_hdr *hdr)
{
    if (hdr->profile >= 2u) {
        if (br_read_bit(br))
            return false; /* 12-bit unsupported; only 10-bit Profile 2 */
        hdr->bit_depth = 10u;
    } else {
        hdr->bit_depth = 8u;
    }
    hdr->color_space = (uint8_t)br_read_bits(br, 3u);
    if (hdr->color_space == 7u /* RGB */) {
        return false; /* Profile 0/2 4:2:0 does not support RGB */
    }
    if (br_read_bit(br))
        hdr->flags |= AVD_VP9_FRAME_FLAG_COLOR_RANGE_FULL;
    hdr->flags |= AVD_VP9_FRAME_FLAG_X_SUBSAMPLING | AVD_VP9_FRAME_FLAG_Y_SUBSAMPLING;
    return !br->err;
}

static void parse_frame_size(struct vp9_br *br, struct avd_vp9_frame_hdr *hdr)
{
    hdr->width = br_read_bits(br, 16u) + 1u;
    hdr->height = br_read_bits(br, 16u) + 1u;
}

static void parse_render_size(struct vp9_br *br, struct avd_vp9_frame_hdr *hdr)
{
    if (br_read_bit(br)) {
        hdr->render_width = br_read_bits(br, 16u) + 1u;
        hdr->render_height = br_read_bits(br, 16u) + 1u;
    } else {
        hdr->render_width = hdr->width;
        hdr->render_height = hdr->height;
    }
}

int avd_vp9_parse_uncompressed_header(const struct avd_vp9_parser_state *st,
                                      const uint8_t *data, uint32_t len,
                                      struct avd_vp9_frame_hdr *out_hdr)
{
    if (!st || !data || len == 0u || !out_hdr)
        return AVD_VP9_ERR_INVAL;

    memset(out_hdr, 0, sizeof(*out_hdr));
    struct vp9_br br = { .data = data, .len = len, .bit_pos = 0u, .err = false };

    if (br_read_bits(&br, 2u) != 2u)
        return AVD_VP9_ERR_INVAL;

    uint8_t prof_low = (uint8_t)br_read_bit(&br);
    uint8_t prof_high = (uint8_t)br_read_bit(&br);
    uint8_t profile = (uint8_t)((prof_high << 1) | prof_low);
    if (profile == 3u)
        profile = (uint8_t)(profile + br_read_bit(&br));
    if (br.err)
        return AVD_VP9_ERR_INVAL;
    out_hdr->profile = profile;
    if (profile != 0u && profile != 2u)
        return AVD_VP9_ERR_UNSUP; /* Only Profile 0 (8-bit) and Profile 2 (10-bit) 4:2:0 */

    out_hdr->bit_depth = (profile == 2u) ? 10u : 8u;
    out_hdr->show_existing_frame = br_read_bit(&br) != 0u;
    if (out_hdr->show_existing_frame) {
        out_hdr->frame_to_show_map_idx = (uint8_t)br_read_bits(&br, 3u);
        return br.err ? AVD_VP9_ERR_INVAL : AVD_VP9_OK;
    }

    bool key_frame = br_read_bit(&br) == 0u;
    bool show_frame = br_read_bit(&br) != 0u;
    bool error_res = br_read_bit(&br) != 0u;
    bool intra_only = false;

    if (key_frame) out_hdr->flags |= AVD_VP9_FRAME_FLAG_KEY_FRAME;
    if (show_frame) out_hdr->flags |= AVD_VP9_FRAME_FLAG_SHOW_FRAME;
    if (error_res) out_hdr->flags |= AVD_VP9_FRAME_FLAG_ERROR_RESILIENT;

    if (key_frame) {
        if (br_read_bits(&br, 24u) != VP9_SYNCCODE)
            return AVD_VP9_ERR_INVAL;
        if (!parse_color_config(&br, out_hdr))
            return AVD_VP9_ERR_UNSUP;
        out_hdr->refresh_frame_flags = 0xffu;
        parse_frame_size(&br, out_hdr);
        parse_render_size(&br, out_hdr);
    } else {
        intra_only = show_frame ? false : (br_read_bit(&br) != 0u);
        if (intra_only) out_hdr->flags |= AVD_VP9_FRAME_FLAG_INTRA_ONLY;
        out_hdr->reset_frame_context = error_res ? 0u : (uint8_t)br_read_bits(&br, 2u);

        if (intra_only) {
            if (br_read_bits(&br, 24u) != VP9_SYNCCODE)
                return AVD_VP9_ERR_INVAL;
            if (out_hdr->profile > 0u) {
                if (!parse_color_config(&br, out_hdr))
                    return AVD_VP9_ERR_UNSUP;
            } else {
                out_hdr->flags |= AVD_VP9_FRAME_FLAG_X_SUBSAMPLING | AVD_VP9_FRAME_FLAG_Y_SUBSAMPLING;
            }
            out_hdr->refresh_frame_flags = (uint8_t)br_read_bits(&br, 8u);
            parse_frame_size(&br, out_hdr);
            parse_render_size(&br, out_hdr);
        } else {
            static const uint8_t literal_to_filter[4] = {
                AVD_VP9_INTERP_EIGHTTAP_SMOOTH,
                AVD_VP9_INTERP_EIGHTTAP,
                AVD_VP9_INTERP_EIGHTTAP_SHARP,
                AVD_VP9_INTERP_BILINEAR,
            };

            out_hdr->refresh_frame_flags = (uint8_t)br_read_bits(&br, 8u);
            for (uint32_t i = 0; i < AVD_VP9_REFS_PER_FRAME; ++i) {
                out_hdr->ref_frame_idx[i] = (uint8_t)br_read_bits(&br, 3u);
                /* Read sign_bias verbatim (do NOT mask by !error_resilient). */
                if (br_read_bit(&br))
                    out_hdr->ref_frame_sign_bias |= (uint8_t)(1u << i);
            }

            bool found_size = false;
            for (uint32_t i = 0; i < AVD_VP9_REFS_PER_FRAME; ++i) {
                if (br_read_bit(&br)) {
                    const struct avd_vp9_ref_info *ri = &st->ref_info[out_hdr->ref_frame_idx[i]];
                    if (!ri->valid || ri->width == 0u || ri->height == 0u)
                        return AVD_VP9_ERR_INVAL;
                    out_hdr->width = ri->width;
                    out_hdr->height = ri->height;
                    found_size = true;
                    break;
                }
            }
            if (!found_size)
                parse_frame_size(&br, out_hdr);
            parse_render_size(&br, out_hdr);

            if (br_read_bit(&br))
                out_hdr->flags |= AVD_VP9_FRAME_FLAG_ALLOW_HIGH_PREC_MV;

            if (br_read_bit(&br)) {
                out_hdr->interpolation_filter = AVD_VP9_INTERP_SWITCHABLE;
            } else {
                uint32_t lit = br_read_bits(&br, 2u);
                out_hdr->interpolation_filter = literal_to_filter[lit & 3u];
            }

            uint8_t sb0 = (out_hdr->ref_frame_sign_bias & AVD_VP9_SIGN_BIAS_LAST) != 0u;
            uint8_t sb1 = (out_hdr->ref_frame_sign_bias & AVD_VP9_SIGN_BIAS_GOLDEN) != 0u;
            uint8_t sb2 = (out_hdr->ref_frame_sign_bias & AVD_VP9_SIGN_BIAS_ALT) != 0u;
            out_hdr->allow_comp_inter = (sb0 != sb1) || (sb0 != sb2);
        }
    }

    bool refresh_ctx = error_res ? false : (br_read_bit(&br) != 0u);
    bool parallel = error_res ? true : (br_read_bit(&br) != 0u);
    if (refresh_ctx) out_hdr->flags |= AVD_VP9_FRAME_FLAG_REFRESH_FRAME_CTX;
    if (parallel) out_hdr->flags |= AVD_VP9_FRAME_FLAG_PARALLEL_DEC_MODE;

    out_hdr->frame_context_idx = (uint8_t)br_read_bits(&br, 2u);
    if (key_frame || intra_only || error_res)
        out_hdr->frame_context_idx = 0u;

    /* Copy persistent loop filter deltas & segmentation locally (do NOT mutate *st). */
    bool past_indep = key_frame || intra_only || error_res;
    if (past_indep) {
        set_default_lf_deltas(out_hdr->lf.ref_deltas, out_hdr->lf.mode_deltas);
        memset(&out_hdr->seg, 0, sizeof(out_hdr->seg));
    } else {
        memcpy(out_hdr->lf.ref_deltas, st->lf_ref_deltas, sizeof(out_hdr->lf.ref_deltas));
        memcpy(out_hdr->lf.mode_deltas, st->lf_mode_deltas, sizeof(out_hdr->lf.mode_deltas));
        out_hdr->seg = st->seg;
        /* Per-frame seg flags clear unless re-set in header; tree/pred/features persist. */
        out_hdr->seg.flags &= (uint8_t)~(AVD_VP9_SEG_FLAG_UPDATE_MAP |
                                         AVD_VP9_SEG_FLAG_TEMPORAL_UPDATE |
                                         AVD_VP9_SEG_FLAG_UPDATE_DATA);
    }

    /* Loop filter header. */
    out_hdr->lf.level = (uint8_t)br_read_bits(&br, 6u);
    out_hdr->lf.sharpness = (uint8_t)br_read_bits(&br, 3u);
    if (br_read_bit(&br)) {
        out_hdr->lf.flags |= AVD_VP9_LF_FLAG_DELTA_ENABLED;
        if (br_read_bit(&br)) {
            out_hdr->lf.flags |= AVD_VP9_LF_FLAG_DELTA_UPDATE;
            for (int i = 0; i < 4; ++i) {
                if (br_read_bit(&br))
                    out_hdr->lf.ref_deltas[i] = (int8_t)br_read_sbits_inv(&br, 6u);
            }
            for (int i = 0; i < 2; ++i) {
                if (br_read_bit(&br))
                    out_hdr->lf.mode_deltas[i] = (int8_t)br_read_sbits_inv(&br, 6u);
            }
        }
    }

    /* Quantization header. */
    out_hdr->quant.base_q_idx = (uint8_t)br_read_bits(&br, 8u);
    out_hdr->quant.delta_q_y_dc = br_read_bit(&br) ? (int8_t)br_read_sbits_inv(&br, 4u) : 0;
    out_hdr->quant.delta_q_uv_dc = br_read_bit(&br) ? (int8_t)br_read_sbits_inv(&br, 4u) : 0;
    out_hdr->quant.delta_q_uv_ac = br_read_bit(&br) ? (int8_t)br_read_sbits_inv(&br, 4u) : 0;
    out_hdr->lossless = (out_hdr->quant.base_q_idx == 0u &&
                         out_hdr->quant.delta_q_y_dc == 0 &&
                         out_hdr->quant.delta_q_uv_dc == 0 &&
                         out_hdr->quant.delta_q_uv_ac == 0);

    /* Segmentation header. */
    if (br_read_bit(&br)) {
        out_hdr->seg.flags |= AVD_VP9_SEG_FLAG_ENABLED;
        if (br_read_bit(&br)) {
            out_hdr->seg.flags |= AVD_VP9_SEG_FLAG_UPDATE_MAP;
            for (int i = 0; i < 7; ++i)
                out_hdr->seg.tree_probs[i] = br_read_bit(&br) ? (uint8_t)br_read_bits(&br, 8u) : 255u;
            if (br_read_bit(&br)) {
                out_hdr->seg.flags |= AVD_VP9_SEG_FLAG_TEMPORAL_UPDATE;
                for (int i = 0; i < 3; ++i)
                    out_hdr->seg.pred_probs[i] = br_read_bit(&br) ? (uint8_t)br_read_bits(&br, 8u) : 255u;
            } else {
                out_hdr->seg.pred_probs[0] = 255u;
                out_hdr->seg.pred_probs[1] = 255u;
                out_hdr->seg.pred_probs[2] = 255u;
            }
        }
        if (br_read_bit(&br)) {
            out_hdr->seg.flags |= AVD_VP9_SEG_FLAG_UPDATE_DATA;
            if (br_read_bit(&br))
                out_hdr->seg.flags |= AVD_VP9_SEG_FLAG_ABS_OR_DELTA_UPDATE;
            else
                out_hdr->seg.flags &= (uint8_t)~AVD_VP9_SEG_FLAG_ABS_OR_DELTA_UPDATE;

            memset(out_hdr->seg.feature_enabled, 0, sizeof(out_hdr->seg.feature_enabled));
            memset(out_hdr->seg.feature_data, 0, sizeof(out_hdr->seg.feature_data));

            for (int i = 0; i < 8; ++i) {
                if (br_read_bit(&br)) {
                    out_hdr->seg.feature_enabled[i] |= (uint8_t)AVD_VP9_SEG_FEAT_BIT(AVD_VP9_SEG_LVL_ALT_Q);
                    out_hdr->seg.feature_data[i][AVD_VP9_SEG_LVL_ALT_Q] = (int16_t)br_read_sbits_inv(&br, 8u);
                }
                if (br_read_bit(&br)) {
                    out_hdr->seg.feature_enabled[i] |= (uint8_t)AVD_VP9_SEG_FEAT_BIT(AVD_VP9_SEG_LVL_ALT_L);
                    out_hdr->seg.feature_data[i][AVD_VP9_SEG_LVL_ALT_L] = (int16_t)br_read_sbits_inv(&br, 6u);
                }
                if (br_read_bit(&br)) {
                    out_hdr->seg.feature_enabled[i] |= (uint8_t)AVD_VP9_SEG_FEAT_BIT(AVD_VP9_SEG_LVL_REF_FRAME);
                    out_hdr->seg.feature_data[i][AVD_VP9_SEG_LVL_REF_FRAME] = (int16_t)br_read_bits(&br, 2u);
                }
                if (br_read_bit(&br)) {
                    out_hdr->seg.feature_enabled[i] |= (uint8_t)AVD_VP9_SEG_FEAT_BIT(AVD_VP9_SEG_LVL_SKIP);
                }
            }
        }
    } else {
        out_hdr->seg.flags &= (uint8_t)~AVD_VP9_SEG_FLAG_ENABLED;
    }

    if (out_hdr->width == 0u || out_hdr->height == 0u ||
        out_hdr->width > AVD_VP9_MAX_WIDTH || out_hdr->height > AVD_VP9_MAX_HEIGHT ||
        (out_hdr->width & 1u) != 0u || (out_hdr->height & 1u) != 0u)
        return AVD_VP9_ERR_UNSUP;

    /* Tile info (VP9 6.2.13). */
    uint32_t sb_cols = (((out_hdr->width + 7u) >> 3) + 7u) >> 3;
    uint32_t min_log2_cols = 0u;
    while ((VP9_MAX_TILE_WIDTH_B64 << min_log2_cols) < sb_cols)
        min_log2_cols++;
    uint32_t max_log2_cols = 0u;
    while ((sb_cols >> (max_log2_cols + 1u)) >= VP9_MIN_TILE_WIDTH_B64)
        max_log2_cols++;

    out_hdr->tile_cols_log2 = (uint8_t)br_read_increment(&br, min_log2_cols, max_log2_cols);
    out_hdr->tile_rows_log2 = (uint8_t)br_read_increment(&br, 0u, 2u);

    out_hdr->compressed_header_size = br_read_bits(&br, 16u);
    br_align_byte(&br);
    if (br.err)
        return AVD_VP9_ERR_INVAL;

    out_hdr->uncompressed_header_size = br.bit_pos >> 3;
    if (out_hdr->uncompressed_header_size > len ||
        out_hdr->compressed_header_size > len - out_hdr->uncompressed_header_size)
        return AVD_VP9_ERR_INVAL;

    if (avd_vp9_check_tiling(out_hdr) != AVD_VP9_OK)
        return AVD_VP9_ERR_INVAL;

    return avd_vp9_parse_tiles(data, len, out_hdr);
}

/* ---------------- VP9 boolean range coder (VP9 9.2) ---------------- */

struct vp9_rac {
    uint64_t       value;
    uint32_t       range;
    int32_t        count;
    const uint8_t *buf;
    const uint8_t *end;
};

static const uint8_t vp9_norm[256] = {
    0,7,6,6,5,5,5,5,4,4,4,4,4,4,4,4,3,3,3,3,3,3,3,3,3,3,3,3,3,3,3,3,
    2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
};

#define RAC_LOTS_OF_BITS 0x40000000

static void rac_fill(struct vp9_rac *r)
{
    size_t bytes_left = (size_t)(r->end - r->buf);
    size_t bits_left = bytes_left * 8u;
    int32_t shift = 64 - 8 - (r->count + 8);

    if (bits_left > 64u) {
        int32_t bits = (shift & ~7) + 8;
        uint64_t be = ((uint64_t)r->buf[0] << 56) | ((uint64_t)r->buf[1] << 48) |
                      ((uint64_t)r->buf[2] << 40) | ((uint64_t)r->buf[3] << 32) |
                      ((uint64_t)r->buf[4] << 24) | ((uint64_t)r->buf[5] << 16) |
                      ((uint64_t)r->buf[6] << 8)  |  (uint64_t)r->buf[7];
        uint64_t nv = be >> (64 - bits);
        r->count += bits;
        r->buf += (bits >> 3);
        r->value |= (nv << (shift & 7));
    } else {
        int32_t bits_over = shift + 8 - (int32_t)bits_left;
        int32_t loop_end = 0;
        if (bits_over >= 0) {
            r->count += RAC_LOTS_OF_BITS;
            loop_end = bits_over;
        }
        if (bits_over < 0 || bits_left > 0u) {
            while (shift >= loop_end && r->buf < r->end) {
                r->count += 8;
                r->value |= (uint64_t)(*r->buf++) << shift;
                shift -= 8;
            }
        }
    }
}

static int rac_read(struct vp9_rac *r, int prob)
{
    if (r->count < 0)
        rac_fill(r);

    uint32_t split = (r->range * (uint32_t)prob + (uint32_t)(256 - prob)) >> 8;
    uint64_t bigsplit = (uint64_t)split << 56;
    uint32_t range = split;
    int bit = 0;

    if (r->value >= bigsplit) {
        range = r->range - split;
        r->value -= bigsplit;
        bit = 1;
    }

    uint8_t shift = vp9_norm[(uint8_t)range];
    r->range = range << shift;
    r->value <<= shift;
    r->count -= shift;
    return bit;
}

static int rac_read_bit(struct vp9_rac *r)
{
    return rac_read(r, 128);
}

static int rac_read_literal(struct vp9_rac *r, int bits)
{
    int v = 0;
    for (int i = bits - 1; i >= 0; --i)
        v |= rac_read_bit(r) << i;
    return v;
}

static bool rac_has_error(const struct vp9_rac *r)
{
    return r->count > 64 && r->count < RAC_LOTS_OF_BITS;
}

static int rac_init(struct vp9_rac *r, const uint8_t *buf, uint32_t sz)
{
    if (sz == 0u || !buf)
        return AVD_VP9_ERR_INVAL;
    r->value = 0u;
    r->range = 255u;
    r->count = -8;
    r->buf = buf;
    r->end = buf + sz;
    rac_fill(r);
    if (rac_read_bit(r) != 0)
        return AVD_VP9_ERR_INVAL; /* marker bit must be 0 */
    return AVD_VP9_OK;
}

/* ---------------- Compressed header probability updates ---------------- */

static int inv_recenter_nonneg(int v, int m)
{
    if (v > 2 * m)
        return v;
    return (v & 1) ? (m - ((v + 1) >> 1)) : (m + (v >> 1));
}

static int decode_term_subexp(struct vp9_rac *r)
{
    if (!rac_read_bit(r)) return rac_read_literal(r, 4);
    if (!rac_read_bit(r)) return rac_read_literal(r, 4) + 16;
    if (!rac_read_bit(r)) return rac_read_literal(r, 5) + 32;
    int v = rac_read_literal(r, 7);
    return (v < 65) ? (v + 64) : ((v << 1) - 65 + rac_read_bit(r) + 64);
}

static uint8_t inv_remap_prob(int v, int m)
{
    static const uint8_t inv_map_table[255] = {
          7,  20,  33,  46,  59,  72,  85,  98, 111, 124, 137, 150, 163, 176,
        189, 202, 215, 228, 241, 254,   1,   2,   3,   4,   5,   6,   8,   9,
         10,  11,  12,  13,  14,  15,  16,  17,  18,  19,  21,  22,  23,  24,
         25,  26,  27,  28,  29,  30,  31,  32,  34,  35,  36,  37,  38,  39,
         40,  41,  42,  43,  44,  45,  47,  48,  49,  50,  51,  52,  53,  54,
         55,  56,  57,  58,  60,  61,  62,  63,  64,  65,  66,  67,  68,  69,
         70,  71,  73,  74,  75,  76,  77,  78,  79,  80,  81,  82,  83,  84,
         86,  87,  88,  89,  90,  91,  92,  93,  94,  95,  96,  97,  99, 100,
        101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 112, 113, 114, 115,
        116, 117, 118, 119, 120, 121, 122, 123, 125, 126, 127, 128, 129, 130,
        131, 132, 133, 134, 135, 136, 138, 139, 140, 141, 142, 143, 144, 145,
        146, 147, 148, 149, 151, 152, 153, 154, 155, 156, 157, 158, 159, 160,
        161, 162, 164, 165, 166, 167, 168, 169, 170, 171, 172, 173, 174, 175,
        177, 178, 179, 180, 181, 182, 183, 184, 185, 186, 187, 188, 190, 191,
        192, 193, 194, 195, 196, 197, 198, 199, 200, 201, 203, 204, 205, 206,
        207, 208, 209, 210, 211, 212, 213, 214, 216, 217, 218, 219, 220, 221,
        222, 223, 224, 225, 226, 227, 229, 230, 231, 232, 233, 234, 235, 236,
        237, 238, 239, 240, 242, 243, 244, 245, 246, 247, 248, 249, 250, 251,
        252, 253, 253,
    };

    if (v < 0) v = 0;
    if (v > 254) v = 254;
    v = inv_map_table[v];
    m--;
    if ((m << 1) <= 255)
        return (uint8_t)(1 + inv_recenter_nonneg(v, m));
    return (uint8_t)(255 - inv_recenter_nonneg(v, 255 - 1 - m));
}

static void diff_update_prob(struct vp9_rac *r, uint8_t *p)
{
    if (rac_read(r, 252)) {
        int delp = decode_term_subexp(r);
        *p = inv_remap_prob(delp, *p);
    }
}

static void update_mv_prob(struct vp9_rac *r, uint8_t *p)
{
    if (rac_read(r, 252))
        *p = (uint8_t)((rac_read_literal(r, 7) << 1) | 1);
}

int avd_vp9_parse_compressed_header(const uint8_t *data, uint32_t len,
                                    struct avd_vp9_frame_hdr *hdr,
                                    struct avd_vp9_frame_context *p)
{
    if (!data || !hdr || !p)
        return AVD_VP9_ERR_INVAL;
    if (hdr->uncompressed_header_size > len ||
        hdr->compressed_header_size > len - hdr->uncompressed_header_size)
        return AVD_VP9_ERR_INVAL;

    if (hdr->compressed_header_size == 0u) {
        hdr->tx_mode = hdr->lossless ? AVD_VP9_TX_ONLY_4X4 : AVD_VP9_TX_MODE_SELECT;
        hdr->reference_mode = AVD_VP9_REF_MODE_SINGLE;
        return AVD_VP9_OK;
    }

    struct vp9_rac r;
    int rc = rac_init(&r, data + hdr->uncompressed_header_size, hdr->compressed_header_size);
    if (rc != AVD_VP9_OK)
        return rc;

    if (hdr->lossless) {
        hdr->tx_mode = AVD_VP9_TX_ONLY_4X4;
    } else {
        uint8_t txm = (uint8_t)rac_read_literal(&r, 2);
        if (txm == AVD_VP9_TX_ALLOW_32X32)
            txm = (uint8_t)(txm + rac_read_bit(&r));
        hdr->tx_mode = txm;

        if (txm == AVD_VP9_TX_MODE_SELECT) {
            for (int i = 0; i < 2; ++i)
                diff_update_prob(&r, &p->tx8[i][0]);
            for (int i = 0; i < 2; ++i)
                for (int j = 0; j < 2; ++j)
                    diff_update_prob(&r, &p->tx16[i][j]);
            for (int i = 0; i < 2; ++i)
                for (int j = 0; j < 3; ++j)
                    diff_update_prob(&r, &p->tx32[i][j]);
        }
    }

    static const uint32_t tx_mode_max_tx[5] = { 0u, 1u, 2u, 3u, 3u };
    uint32_t max_tx = tx_mode_max_tx[(hdr->tx_mode <= 4u) ? hdr->tx_mode : 4u];
    for (uint32_t t = 0u; t <= max_tx; ++t) {
        if (rac_read_bit(&r)) {
            for (int i = 0; i < 2; ++i)
                for (int j = 0; j < 2; ++j)
                    for (int k = 0; k < 6; ++k) {
                        int max_l = (k == 0) ? 3 : 6;
                        for (int l = 0; l < max_l; ++l)
                            for (int m = 0; m < 3; ++m)
                                diff_update_prob(&r, &p->coef[t][i][j][k][l][m]);
                    }
        }
    }

    for (int i = 0; i < 3; ++i)
        diff_update_prob(&r, &p->skip[i]);

    bool intra_only = (hdr->flags & (AVD_VP9_FRAME_FLAG_KEY_FRAME |
                                     AVD_VP9_FRAME_FLAG_INTRA_ONLY)) != 0u;
    if (!intra_only) {
        for (int i = 0; i < 7; ++i)
            for (int j = 0; j < 3; ++j)
                diff_update_prob(&r, &p->inter_mode[i][j]);

        if (hdr->interpolation_filter == AVD_VP9_INTERP_SWITCHABLE) {
            for (int i = 0; i < 4; ++i)
                for (int j = 0; j < 2; ++j)
                    diff_update_prob(&r, &p->interp_filter[i][j]);
        }

        for (int i = 0; i < 4; ++i)
            diff_update_prob(&r, &p->is_inter[i]);

        if (hdr->allow_comp_inter) {
            uint8_t rmode = (uint8_t)rac_read_bit(&r);
            if (rmode)
                rmode = (uint8_t)(rmode + rac_read_bit(&r));
            hdr->reference_mode = rmode;
            if (rmode == AVD_VP9_REF_MODE_SELECT) {
                for (int i = 0; i < 5; ++i)
                    diff_update_prob(&r, &p->comp_mode[i]);
            }
        } else {
            hdr->reference_mode = AVD_VP9_REF_MODE_SINGLE;
        }

        if (hdr->reference_mode != AVD_VP9_REF_MODE_COMPOUND) {
            for (int i = 0; i < 5; ++i) {
                diff_update_prob(&r, &p->single_ref[i][0]);
                diff_update_prob(&r, &p->single_ref[i][1]);
            }
        }

        if (hdr->reference_mode != AVD_VP9_REF_MODE_SINGLE) {
            for (int i = 0; i < 5; ++i)
                diff_update_prob(&r, &p->comp_ref[i]);
        }

        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 9; ++j)
                diff_update_prob(&r, &p->y_mode[i][j]);

        for (int i = 0; i < 16; ++i)
            for (int j = 0; j < 3; ++j)
                diff_update_prob(&r, &p->partition[i][j]);

        for (int i = 0; i < 3; ++i)
            update_mv_prob(&r, &p->mv.joint[i]);

        for (int i = 0; i < 2; ++i) {
            update_mv_prob(&r, &p->mv.sign[i]);
            for (int j = 0; j < 10; ++j)
                update_mv_prob(&r, &p->mv.classes[i][j]);
            update_mv_prob(&r, &p->mv.class0_bit[i]);
            for (int j = 0; j < 10; ++j)
                update_mv_prob(&r, &p->mv.bits[i][j]);
        }

        for (int i = 0; i < 2; ++i) {
            for (int j = 0; j < 2; ++j)
                for (int k = 0; k < 3; ++k)
                    update_mv_prob(&r, &p->mv.class0_fr[i][j][k]);
            for (int j = 0; j < 3; ++j)
                update_mv_prob(&r, &p->mv.fr[i][j]);
        }

        if ((hdr->flags & AVD_VP9_FRAME_FLAG_ALLOW_HIGH_PREC_MV) != 0u) {
            for (int i = 0; i < 2; ++i) {
                update_mv_prob(&r, &p->mv.class0_hp[i]);
                update_mv_prob(&r, &p->mv.hp[i]);
            }
        }
    } else {
        hdr->reference_mode = AVD_VP9_REF_MODE_SINGLE;
    }

    return rac_has_error(&r) ? AVD_VP9_ERR_INVAL : AVD_VP9_OK;
}

/* ---------------- Context reset & backward probability adaptation ---------------- */

uint8_t avd_vp9_reset_frame_ctx(const struct avd_vp9_frame_hdr *hdr,
                                struct avd_vp9_frame_context frame_context[4])
{
    uint8_t fctx_idx = hdr->frame_context_idx;
    uint32_t f = hdr->flags;

    if (f & (AVD_VP9_FRAME_FLAG_KEY_FRAME |
             AVD_VP9_FRAME_FLAG_INTRA_ONLY |
             AVD_VP9_FRAME_FLAG_ERROR_RESILIENT)) {
        if ((f & (AVD_VP9_FRAME_FLAG_KEY_FRAME | AVD_VP9_FRAME_FLAG_ERROR_RESILIENT)) ||
            hdr->reset_frame_context == AVD_VP9_RESET_FRAME_CTX_ALL) {
            for (int i = 0; i < 4; ++i)
                frame_context[i] = avd_vp9_default_probs;
        } else if (hdr->reset_frame_context == AVD_VP9_RESET_FRAME_CTX_SPEC) {
            frame_context[fctx_idx & 3u] = avd_vp9_default_probs;
        }
        fctx_idx = 0u;
    }
    return fctx_idx & 3u;
}

bool avd_vp9_needs_counts(uint32_t frame_flags)
{
    return (frame_flags & AVD_VP9_FRAME_FLAG_REFRESH_FRAME_CTX) != 0u &&
           (frame_flags & (AVD_VP9_FRAME_FLAG_PARALLEL_DEC_MODE |
                           AVD_VP9_FRAME_FLAG_ERROR_RESILIENT)) == 0u;
}

bool avd_vp9_seg_feat_enabled(const struct avd_vp9_seg *seg, uint32_t feat, uint32_t segid)
{
    if (!seg || segid >= 8u || feat >= AVD_VP9_SEG_LVL_MAX)
        return false;
    return (seg->feature_enabled[segid] & AVD_VP9_SEG_FEAT_BIT(feat)) != 0u;
}

static uint8_t merge_prob(uint8_t pre_prob, uint32_t ct0, uint32_t ct1,
                          uint16_t count_sat, uint32_t max_update_factor)
{
    uint32_t den = ct0 + ct1;
    if (den == 0u)
        return pre_prob;
    uint32_t prob = (uint32_t)((((uint64_t)ct0 << 8) + (den >> 1)) / den);
    if (prob < 1u) prob = 1u;
    if (prob > 255u) prob = 255u;
    uint32_t count = (den < count_sat) ? den : count_sat;
    uint32_t factor = (max_update_factor * count) / count_sat;
    int32_t diff = (int32_t)prob - (int32_t)pre_prob;
    return (uint8_t)((int32_t)pre_prob + ((diff * (int32_t)factor + 128) >> 8));
}

static uint8_t noncoef_merge_prob(uint8_t pre_prob, uint32_t ct0, uint32_t ct1)
{
    return merge_prob(pre_prob, ct0, ct1, 20u, 128u);
}

static void merge_variant_c(uint8_t *p, const uint32_t *c)
{
    p[0] = noncoef_merge_prob(p[0], c[2], c[1] + c[0] + c[3]);
    p[1] = noncoef_merge_prob(p[1], c[0], c[1] + c[3]);
    p[2] = noncoef_merge_prob(p[2], c[1], c[3]);
}

static void merge_variant_d(uint8_t *p, const uint32_t *c)
{
    uint32_t sum = c[1] + c[2] + c[3] + c[4] + c[5] + c[6] + c[7] + c[8] + c[9];
    p[0] = noncoef_merge_prob(p[0], c[0], sum);
    sum -= c[9];
    p[1] = noncoef_merge_prob(p[1], c[9], sum);
    sum -= c[1];
    p[2] = noncoef_merge_prob(p[2], c[1], sum);
    uint32_t s2 = c[2] + c[4] + c[5];
    sum -= s2;
    p[3] = noncoef_merge_prob(p[3], s2, sum);
    s2 -= c[2];
    p[4] = noncoef_merge_prob(p[4], c[2], s2);
    p[5] = noncoef_merge_prob(p[5], c[4], c[5]);
    sum -= c[3];
    p[6] = noncoef_merge_prob(p[6], c[3], sum);
    sum -= c[8];
    p[7] = noncoef_merge_prob(p[7], c[8], sum);
    p[8] = noncoef_merge_prob(p[8], c[6], c[7]);
}

static void merge_variant_e(uint8_t *p, const uint32_t *c)
{
    p[0] = noncoef_merge_prob(p[0], c[0], c[1] + c[2] + c[3]);
    p[1] = noncoef_merge_prob(p[1], c[1], c[2] + c[3]);
    p[2] = noncoef_merge_prob(p[2], c[2], c[3]);
}

static void merge_variant_f(uint8_t *p, const uint32_t *c)
{
    p[0] = noncoef_merge_prob(p[0], c[0], c[1] + c[2]);
    p[1] = noncoef_merge_prob(p[1], c[1], c[2]);
}

static void merge_variant_g(uint8_t *p, const uint32_t *c)
{
    uint32_t sum = c[1] + c[2] + c[3] + c[4] + c[5] + c[6] + c[7] + c[8] + c[9] + c[10];
    p[0] = noncoef_merge_prob(p[0], c[0], sum);
    sum -= c[1];
    p[1] = noncoef_merge_prob(p[1], c[1], sum);
    sum -= c[2] + c[3];
    p[2] = noncoef_merge_prob(p[2], c[2] + c[3], sum);
    p[3] = noncoef_merge_prob(p[3], c[2], c[3]);
    sum -= c[4] + c[5];
    p[4] = noncoef_merge_prob(p[4], c[4] + c[5], sum);
    p[5] = noncoef_merge_prob(p[5], c[4], c[5]);
    sum -= c[6];
    p[6] = noncoef_merge_prob(p[6], c[6], sum);
    p[7] = noncoef_merge_prob(p[7], c[7] + c[8], c[9] + c[10]);
    p[8] = noncoef_merge_prob(p[8], c[7], c[8]);
    p[9] = noncoef_merge_prob(p[9], c[9], c[10]);
}

#define COPY_TX_SKIP(dst, src) do {                           \
    memcpy((dst)->tx8,  (src)->tx8,  sizeof((dst)->tx8));     \
    memcpy((dst)->tx16, (src)->tx16, sizeof((dst)->tx16));    \
    memcpy((dst)->tx32, (src)->tx32, sizeof((dst)->tx32));    \
    memcpy((dst)->skip, (src)->skip, sizeof((dst)->skip));    \
} while (0)

void avd_vp9_update_probs(struct avd_vp9_frame_context frame_context[4],
                          const struct avd_vp9_frame_hdr *hdr,
                          const struct avd_vp9_frame_context *working_probs,
                          const struct avd_vp9_frame_symbol_counts *cnts,
                          bool last_valid, bool last_is_keyframe)
{
    if (!hdr || !working_probs)
        return;
    if (!(hdr->flags & AVD_VP9_FRAME_FLAG_REFRESH_FRAME_CTX) ||
        (hdr->flags & AVD_VP9_FRAME_FLAG_ERROR_RESILIENT))
        return;

    uint8_t fctx_idx = hdr->frame_context_idx & 3u;
    if (!avd_vp9_needs_counts(hdr->flags)) {
        frame_context[fctx_idx] = *working_probs;
        return;
    }
    if (!cnts)
        return;

    bool frame_is_intra = (hdr->flags & (AVD_VP9_FRAME_FLAG_KEY_FRAME |
                                         AVD_VP9_FRAME_FLAG_INTRA_ONLY)) != 0u;

    struct avd_vp9_frame_context out = frame_context[fctx_idx];
    if (frame_is_intra)
        COPY_TX_SKIP(&out, working_probs);

    uint32_t coef_uf = frame_is_intra ? 112u : ((!last_valid || last_is_keyframe) ? 128u : 112u);

    int coeff_idx = 0, eob_idx = 0;
    for (int t = 0; t < 4; ++t) {
        for (int i = 0; i < 2; ++i) {
            for (int j = 0; j < 2; ++j) {
                for (int k = 0; k < 6; ++k) {
                    int max_l = (k == 0) ? 3 : 6;
                    for (int l = 0; l < max_l; ++l) {
                        uint8_t *p = out.coef[t][i][j][k][l];
                        const uint32_t *rc = &cnts->ref_cnt[coeff_idx];
                        uint32_t eob0 = cnts->eob_0[eob_idx++];
                        uint32_t eob1 = rc[3];
                        uint32_t rem = (eob0 >= eob1) ? (eob0 - eob1) : 0u;
                        coeff_idx += 4;

                        p[1] = merge_prob(p[1], rc[0], rc[1] + rc[2], 24u, coef_uf);
                        p[2] = merge_prob(p[2], rc[1], rc[2], 24u, coef_uf);
                        p[0] = merge_prob(p[0], eob1, rem, 24u, coef_uf);
                    }
                }
            }
        }
    }

    if (!frame_is_intra) {
        for (int i = 0; i < 4; ++i)
            out.is_inter[i] = noncoef_merge_prob(out.is_inter[i], cnts->intra_inter[i][0], cnts->intra_inter[i][1]);
        for (int i = 0; i < 5; ++i)
            out.comp_mode[i] = noncoef_merge_prob(out.comp_mode[i], cnts->comp[i][0], cnts->comp[i][1]);
        for (int i = 0; i < 5; ++i)
            out.comp_ref[i] = noncoef_merge_prob(out.comp_ref[i], cnts->comp_ref[i][0], cnts->comp_ref[i][1]);

        if (hdr->reference_mode != AVD_VP9_REF_MODE_COMPOUND) {
            for (int i = 0; i < 5; ++i) {
                for (int j = 0; j < 2; ++j) {
                    out.single_ref[i][j] = noncoef_merge_prob(out.single_ref[i][j],
                                                              cnts->single_ref[i][j][0],
                                                              cnts->single_ref[i][j][1]);
                }
            }
        }

        for (int i = 0; i < 7; ++i)
            merge_variant_c(out.inter_mode[i], cnts->mv_mode[i]);
        for (int i = 0; i < 4; ++i)
            merge_variant_d(out.y_mode[i], cnts->y_mode[i]);
        for (int i = 0; i < 10; ++i)
            merge_variant_d(out.uv_mode[i], cnts->uv_mode[i]);
        for (int i = 0; i < 16; ++i)
            merge_variant_e(out.partition[i], cnts->partition[i]);
        for (int i = 0; i < 3; ++i)
            out.skip[i] = noncoef_merge_prob(out.skip[i], cnts->skip[i][0], cnts->skip[i][1]);

        if (hdr->interpolation_filter == AVD_VP9_INTERP_SWITCHABLE) {
            for (int i = 0; i < 4; ++i)
                merge_variant_f(out.interp_filter[i], cnts->filter[i]);
        }

        if (hdr->tx_mode == AVD_VP9_TX_MODE_SELECT) {
            for (int i = 0; i < 2; ++i) {
                uint32_t tx16p[4] = { cnts->tx16p[i][0], cnts->tx16p[i][1], cnts->tx16p[i][2], 0u };
                out.tx8[i][0] = noncoef_merge_prob(out.tx8[i][0], cnts->tx8p[i][0], cnts->tx8p[i][1]);
                merge_variant_f(out.tx16[i], tx16p);
                merge_variant_e(out.tx32[i], cnts->tx32p[i]);
            }
        }

        merge_variant_e(out.mv.joint, cnts->mv_joint);
        for (int i = 0; i < 2; ++i) {
            out.mv.sign[i] = noncoef_merge_prob(out.mv.sign[i], cnts->mv_comp[i].sign[0], cnts->mv_comp[i].sign[1]);
            merge_variant_g(out.mv.classes[i], cnts->mv_comp[i].classes);
            out.mv.class0_bit[i] = noncoef_merge_prob(out.mv.class0_bit[i], cnts->mv_comp[i].class0[0], cnts->mv_comp[i].class0[1]);
            for (int j = 0; j < 10; ++j) {
                out.mv.bits[i][j] = noncoef_merge_prob(out.mv.bits[i][j],
                                                       cnts->mv_comp[i].bits[j][0],
                                                       cnts->mv_comp[i].bits[j][1]);
            }
            for (int j = 0; j < 2; ++j)
                merge_variant_e(out.mv.class0_fr[i][j], cnts->mv_fr[i].class0_fr[j]);
            merge_variant_e(out.mv.fr[i], cnts->mv_fr[i].fr);
            if ((hdr->flags & AVD_VP9_FRAME_FLAG_ALLOW_HIGH_PREC_MV) != 0u) {
                out.mv.class0_hp[i] = noncoef_merge_prob(out.mv.class0_hp[i],
                                                         cnts->mv_hp[i].class0_hp[0],
                                                         cnts->mv_hp[i].class0_hp[1]);
                out.mv.hp[i] = noncoef_merge_prob(out.mv.hp[i],
                                                  cnts->mv_hp[i].hp[0],
                                                  cnts->mv_hp[i].hp[1]);
            }
        }
    }

    frame_context[fctx_idx] = out;
}

void avd_vp9_parser_commit_frame(struct avd_vp9_parser_state *st,
                                 const struct avd_vp9_frame_hdr *hdr)
{
    if (!st || !hdr || hdr->show_existing_frame)
        return;

    memcpy(st->lf_ref_deltas, hdr->lf.ref_deltas, sizeof(st->lf_ref_deltas));
    memcpy(st->lf_mode_deltas, hdr->lf.mode_deltas, sizeof(st->lf_mode_deltas));
    st->seg = hdr->seg;

    for (uint32_t i = 0; i < AVD_VP9_NUM_REF_FRAMES; ++i) {
        if ((hdr->refresh_frame_flags & (1u << i)) != 0u) {
            st->ref_info[i].valid = true;
            st->ref_info[i].width = hdr->width;
            st->ref_info[i].height = hdr->height;
            st->ref_info[i].bit_depth = hdr->bit_depth;
        }
    }
}
