/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_hevc_pack.c - Apple AVD Rev4 HEVC (H.265) instruction-stream packer.
 *
 * Ported from aurora-silicon/linux drivers/media/platform/apple/avd/
 * (avd-hevc.c, avd-inst.h, avd-backend-open.c; GPL-2.0).
 */

#include "avd_hevc_pack.h"

#include <string.h>

/* AVD instruction opcodes and bitfields (matching avd-inst.h). */
#define AVD_OP_EXEC                   (0x2bu << 24)
#define AVD_OP_EXEC_FIFO_IDX(v)       (((uint32_t)(v) & 0xfu) << 4)
#define AVD_OP_EXEC_FLAG_START_REV4   (1u << 9)
#define AVD_OP_EXEC_FLAG_END          (1u << 10)

#define AVD_OP_HDR                    (0x2dbu << 20)
#define AVD_OP_HDR_CONST              0x2e0u
#define AVD_OP_HDR_FLAG_DECOMP        (1u << 12)
#define AVD_OP_HDR_FLAG_INTRA         (1u << 13)
#define AVD_OP_HDR_FLAG_PIPE_STATE    (1u << 19)

#define AVD_OP_WEIGHTS_HDR            (0x2ddu << 20)
#define AVD_OP_WEIGHTS_HDR_CHROMA(v)  ((uint32_t)(v) & 0x7u)
#define AVD_OP_WEIGHTS_HDR_LUMA(v)    (((uint32_t)(v) & 0x7u) << 3)
#define AVD_OP_WEIGHTS_HDR_FLAG0(v)   ((v) ? (1u << 6) : 0u)
#define AVD_OP_WEIGHTS_HDR_FLAG1(v)   ((v) ? (1u << 7) : 0u)

#define AVD_OP_WEIGHTS                (0x2deu << 20)
#define AVD_OP_WEIGHTS_WEIGHT(v)      ((uint32_t)(v) & 0x1ffu)
#define AVD_OP_WEIGHTS_INDEX(v)       (((uint32_t)(v) & 0xfu) << 9)
#define AVD_OP_WEIGHTS_LIST_IDX(v)    (((uint32_t)(v) & 0x1u) << 13)
#define AVD_OP_WEIGHTS_IDENT(v)       (((uint32_t)(v) & 0x7u) << 14)

#define AVD_OP_OFFSETS                (0x2dfu << 20)
#define AVD_OP_OFFSETS_OFFSET(v)      ((uint32_t)(v) & 0xffffu)

#define AVD_OP_CODED_DATA             (0x2d8u << 20)
#define AVD_OP_CODED_DATA_ADDR(v)     ((uint32_t)(v) & 0x1fffu)

#define AVD_OP_SL_LOC                 (0x2cu << 24)
#define AVD_OP_SL_LOC_X(v)            ((uint32_t)(v) & 0xfffu)
#define AVD_OP_SL_LOC_Y(v)            (((uint32_t)(v) & 0xfffu) << 12)

#define AVD_OP_SL_DIM_START           (0x2au << 24)
#define AVD_SL_DIM_END_X(v)           ((uint32_t)(v) & 0xfffu)
#define AVD_SL_DIM_END_Y(v)           (((uint32_t)(v) & 0xfffu) << 12)
#define AVD_SL_DIM_END_COL(v)         (((uint32_t)(v) & 0xfu) << 24)
#define AVD_SL_DIM_END_ROW(v)         (((uint32_t)(v) & 0xfu) << 28)

#define AVD_OP_SL_REF                 (0x2du << 24)
#define AVD_OP_SL_REF_MAX_MERGE(v)    (((uint32_t)(v) & 0x7u) << 1)
#define AVD_OP_SL_REF_FLAG0(v)        ((v) ? (1u << 4) : 0u)
#define AVD_OP_SL_REF_FLAG_CABAC(v)   ((v) ? (1u << 5) : 0u)
#define AVD_OP_SL_REF_FLAG1(v)        ((v) ? (1u << 6) : 0u)
#define AVD_OP_SL_REF_NUM_L1(v)       (((uint32_t)(v) & 0xfu) << 7)
#define AVD_OP_SL_REF_NUM_L0(v)       (((uint32_t)(v) & 0x1fu) << 11)
#define AVD_OP_SL_REF_FLAG2(v)        ((v) ? (1u << 15) : 0u)
#define AVD_OP_SL_REF_SLICE_P(v)      ((v) ? (1u << 16) : 0u)
#define AVD_OP_SL_REF_SLICE_I(v)      ((v) ? (1u << 17) : 0u)
#define AVD_OP_SL_REF_SLICE_B(v)      ((v) ? (1u << 18) : 0u)

#define AVD_OP_QP                     (0x2d9u << 20)
#define AVD_OP_QP_CR_OFF(v)           ((uint32_t)(v) & 0x1fu)
#define AVD_OP_QP_CB_OFF(v)           (((uint32_t)(v) & 0x1fu) << 5)
#define AVD_OP_QP_VAL(v)              (((uint32_t)(v) & 0xffu) << 10)

#define AVD_OP_DBLK                   (0x2dau << 20)
#define AVD_OP_DBLK_FLAG_SAO_CHROMA(v) ((v) ? (1u << 6) : 0u)
#define AVD_OP_DBLK_FLAG_SAO_LUMA(v)  ((v) ? (1u << 7) : 0u)
#define AVD_OP_DBLK_OFF0(v)           (((uint32_t)(v) & 0xfu) << 8)
#define AVD_OP_DBLK_OFF1(v)           (((uint32_t)(v) & 0x1fu) << 12)
#define AVD_OP_DBLK_FLAG_EN(v)        ((v) ? (1u << 16) : 0u)
#define AVD_OP_DBLK_FLAG_FULL_EN(v)   ((v) ? (1u << 17) : 0u)
#define AVD_OP_DBLK_FLAG_TILES_EN(v)  ((v) ? (1u << 18) : 0u)
#define AVD_OP_DBLK_FLAG_PCM_EN(v)    ((v) ? (1u << 19) : 0u)

#define AVD_OP_REF                    (0x2dcu << 20)
#define AVD_OP_REF_DBP_IDX(v)         ((uint32_t)(v) & 0xfu)
#define AVD_OP_REF_LOOP_IDX(v)        (((uint32_t)(v) & 0xfu) << 4)
#define AVD_OP_REF_LIST_IDX(v)        (((uint32_t)(v) & 0xfu) << 8)

#define AVD_HDR_CODEC_HEVC            0u
#define AVD_HDR_FEAT_PIPE_STATE_EN    (3u << 4)
#define AVD_HDR_FEAT_H26X             (1u << 20)
#define AVD_HDR_FEAT_COMMON           (1u << 21)

#define HEVC_PCM_EN(v)                ((v) ? (1u << 12) : 0u)
#define HEVC_PCM_BD_LUMA(v)           (((uint32_t)(v) & 0xfu) << 8)
#define HEVC_PCM_BD_CHROMA(v)         (((uint32_t)(v) & 0xfu) << 4)
#define HEVC_PCM_CB_MIN_LUMA(v)       (((uint32_t)(v) & 0x3u) << 2)
#define HEVC_PCM_CB_LUMA(v)           ((uint32_t)(v) & 0x3u)

#define HEVC_UNK_FLAG                 (1u << 3)
#define HEVC_UNK_ISM_EN(v)            ((v) ? (1u << 9) : 0u)

#define HEVC_CTB_SIZE(v)              (((uint32_t)(v) & 0x3fu) << 3)
#define HEVC_MERGE_LV(v)              (((uint32_t)(v) & 0x7u) << 9)
#define HEVC_FLAG_ENTROPY_EN(v)       ((v) ? (1u << 12) : 0u)
#define HEVC_FLAG_TILES_EN(v)         ((v) ? (1u << 13) : 0u)
#define HEVC_FLAG_TQB_EN(v)           ((v) ? (1u << 14) : 0u)
#define HEVC_CU_QP_DD(v)              (((uint32_t)(v) & 0x3u) << 15)
#define HEVC_FLAG_CU_QP_EN(v)         ((v) ? (1u << 17) : 0u)
#define HEVC_FLAG_TSKIP_EN(v)         ((v) ? (1u << 18) : 0u)
#define HEVC_FLAG_CI_PRED(v)          ((v) ? (1u << 19) : 0u)
#define HEVC_FLAG_SDH_EN(v)           ((v) ? (1u << 20) : 0u)
#define HEVC_FLAG_TMVP_EN(v)          ((v) ? (1u << 21) : 0u)

#define HEVC_SCL_DIMS                 0x127ffffu
#define HEVC_DMA_CONFIG               (1u << 26)

#define NEW_TILE_ID                   (1u << 0)
#define NEW_SLICE                     (1u << 1)

static uint32_t roundup_pow2(uint32_t v)
{
    if (v <= 1u) return 1u;
    v--;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    return v + 1u;
}

static uint32_t align_up(uint32_t v, uint32_t a)
{
    return (v + a - 1u) & ~(a - 1u);
}

static void calc_tile_meta(uint32_t w, uint32_t h, uint32_t bpb,
                           uint32_t tile_dim, uint32_t meta_hdr_bytes,
                           uint32_t *tile, uint32_t *meta)
{
    uint32_t tw = (w + tile_dim - 1u) / tile_dim;
    uint32_t th = (h + tile_dim - 1u) / tile_dim;
    uint32_t tb = tile_dim * tile_dim * ((bpb + 7u) / 8u);
    *tile = align_up(tw * th * tb, 16u);
    uint32_t mw = roundup_pow2(tw);
    uint32_t mh = roundup_pow2(th);
    *meta = align_up(mw * mh * meta_hdr_bytes, 16u);
}

void avd_hevc_fill_comp_420(uint32_t buf_w, uint32_t buf_h, uint32_t bit_depth,
                            struct avd_hevc_comp *out)
{
    uint32_t bd = (bit_depth > 8u) ? 10u : 8u;
    uint32_t y, y_meta, uv, uv_meta;
    calc_tile_meta(buf_w, buf_h, bd, 32u, 32u, &y, &y_meta);
    calc_tile_meta(buf_w / 2u, buf_h / 2u, bd * 2u, 16u, 8u, &uv, &uv_meta);
    out->offsets[0] = y;
    out->offsets[1] = 0u;
    out->offsets[2] = y + y_meta + uv;
    out->offsets[3] = y + y_meta;
    out->size = y_meta + y + uv_meta + uv;
}

void avd_hevc_fill_comp_420_8bit(uint32_t buf_w, uint32_t buf_h,
                                 struct avd_hevc_comp *out)
{
    avd_hevc_fill_comp_420(buf_w, buf_h, 8u, out);
}

uint32_t avd_hevc_mv_color_size(uint32_t buf_w, uint32_t buf_h)
{
    return ((buf_w + 63u) / 64u) * ((buf_h + 63u) / 64u) * 256u;
}

void avd_hevc_calc_pic_layout_bd(uint32_t coded_w, uint32_t coded_h,
                                 uint32_t bit_depth,
                                 struct avd_hevc_pic_layout *out)
{
    uint32_t bd = (bit_depth > 8u) ? 10u : 8u;
    uint32_t bps = (bd > 8u) ? 2u : 1u;
    memset(out, 0, sizeof(*out));
    out->coded_w = coded_w;
    out->coded_h = coded_h;
    out->bit_depth = (uint8_t)bd;
    out->buf_w = align_up(coded_w, 64u);
    out->buf_h = align_up(coded_h, 16u);
    out->y_stride = out->buf_w * bps;
    out->y_off = 0u;
    out->uv_off = align_up(out->y_stride * out->buf_h, 256u);
    out->comp_off = align_up(out->uv_off + out->y_stride * (out->buf_h / 2u), 256u);
    avd_hevc_fill_comp_420(out->buf_w, out->buf_h, bd, &out->comp);
    out->mv_off = align_up(out->comp_off + out->comp.size, 256u);
    out->mv_size = avd_hevc_mv_color_size(out->buf_w, out->buf_h);
    out->total_bytes = align_up(out->mv_off + out->mv_size, 16384u);
}

void avd_hevc_calc_pic_layout(uint32_t coded_w, uint32_t coded_h,
                              struct avd_hevc_pic_layout *out)
{
    avd_hevc_calc_pic_layout_bd(coded_w, coded_h, 8u, out);
}

int avd_hevc_compute_tiles(const struct avd_hevc_sps *sps,
                           const struct avd_hevc_pps *pps,
                           struct avd_hevc_tile_info *out,
                           uint32_t *rs_to_ts_buf,
                           uint32_t *tile_ids_buf,
                           uint32_t buf_ctbs)
{
    if (!sps || !pps || !out)
        return AVD_HEVC_ERR_INVAL;
    memset(out, 0, sizeof(*out));

    uint32_t log2_min_cb = (uint32_t)sps->log2_min_luma_coding_block_size_minus3 + 3u;
    uint32_t max_cu_w = 1u << (log2_min_cb + sps->log2_diff_max_min_luma_coding_block_size);
    uint32_t pic_w_ctb = (sps->pic_width_in_luma_samples + max_cu_w - 1u) / max_cu_w;
    uint32_t pic_h_ctb = (sps->pic_height_in_luma_samples + max_cu_w - 1u) / max_cu_w;
    uint32_t pic_ctbs = pic_w_ctb * pic_h_ctb;

    out->pic_in_ctbs_w = pic_w_ctb;
    out->pic_in_ctbs_h = pic_h_ctb;
    out->max_cu_width = max_cu_w;

    if (!pps->tiles_enabled) {
        out->col_width[0] = (uint16_t)pic_w_ctb;
        out->row_height[0] = (uint16_t)pic_h_ctb;
        out->col_bd[0] = 0u;
        out->col_bd[1] = pic_w_ctb;
        out->row_bd[0] = 0u;
        out->row_bd[1] = pic_h_ctb;
        out->max_col_ctbs = pic_w_ctb;
        out->max_row_ctbs = pic_h_ctb;
        return AVD_HEVC_OK;
    }

    uint32_t cols = (uint32_t)pps->num_tile_columns_minus1 + 1u;
    uint32_t rows = (uint32_t)pps->num_tile_rows_minus1 + 1u;
    if (cols > AVD_HEVC_MAX_TILE_COLS || rows > AVD_HEVC_MAX_TILE_ROWS ||
        cols > pic_w_ctb || rows > pic_h_ctb)
        return AVD_HEVC_ERR_INVAL;

    if (pps->uniform_spacing) {
        for (uint32_t i = 0; i < cols; ++i)
            out->col_width[i] = (uint16_t)(((i + 1u) * pic_w_ctb) / cols - (i * pic_w_ctb) / cols);
        for (uint32_t i = 0; i < rows; ++i)
            out->row_height[i] = (uint16_t)(((i + 1u) * pic_h_ctb) / rows - (i * pic_h_ctb) / rows);
    } else {
        uint32_t sum = 0u;
        for (uint32_t i = 0; i + 1u < cols; ++i) {
            out->col_width[i] = (uint16_t)(pps->column_width_minus1[i] + 1u);
            sum += out->col_width[i];
        }
        if (sum >= pic_w_ctb) return AVD_HEVC_ERR_INVAL;
        out->col_width[cols - 1u] = (uint16_t)(pic_w_ctb - sum);

        sum = 0u;
        for (uint32_t i = 0; i + 1u < rows; ++i) {
            out->row_height[i] = (uint16_t)(pps->row_height_minus1[i] + 1u);
            sum += out->row_height[i];
        }
        if (sum >= pic_h_ctb) return AVD_HEVC_ERR_INVAL;
        out->row_height[rows - 1u] = (uint16_t)(pic_h_ctb - sum);
    }

    out->col_bd[0] = 0u;
    for (uint32_t i = 0; i < cols; ++i) {
        out->col_bd[i + 1u] = out->col_bd[i] + out->col_width[i];
        if (out->col_width[i] > out->max_col_ctbs)
            out->max_col_ctbs = out->col_width[i];
    }
    out->row_bd[0] = 0u;
    for (uint32_t i = 0; i < rows; ++i) {
        out->row_bd[i + 1u] = out->row_bd[i] + out->row_height[i];
        if (out->row_height[i] > out->max_row_ctbs)
            out->max_row_ctbs = out->row_height[i];
    }

    if (rs_to_ts_buf && tile_ids_buf && buf_ctbs >= pic_ctbs) {
        memset(tile_ids_buf, 0, (size_t)pic_ctbs * sizeof(uint32_t));
        for (uint32_t rs = 0; rs < pic_ctbs; ++rs) {
            uint32_t tx = rs % pic_w_ctb;
            uint32_t ty = rs / pic_w_ctb;
            uint32_t tile_x = 0u, tile_y = 0u;
            for (uint32_t i = 0; i < cols; ++i)
                if (tx >= out->col_bd[i]) tile_x = i;
            for (uint32_t j = 0; j < rows; ++j)
                if (ty >= out->row_bd[j]) tile_y = j;
            uint32_t ts = 0u;
            for (uint32_t i = 0; i < tile_x; ++i)
                ts += (uint32_t)out->row_height[tile_y] * out->col_width[i];
            for (uint32_t j = 0; j < tile_y; ++j)
                ts += pic_w_ctb * out->row_height[j];
            ts += (ty - out->row_bd[tile_y]) * out->col_width[tile_x] + (tx - out->col_bd[tile_x]);
            rs_to_ts_buf[rs] = ts;
        }
        uint32_t tidx = 0u;
        for (uint32_t j = 0; j < rows; ++j) {
            for (uint32_t i = 0; i < cols; ++i, ++tidx) {
                for (uint32_t y = out->row_bd[j]; y < out->row_bd[j + 1u]; ++y) {
                    for (uint32_t x = out->col_bd[i]; x < out->col_bd[i + 1u]; ++x) {
                        uint32_t rs = y * pic_w_ctb + x;
                        if (rs < pic_ctbs && rs_to_ts_buf[rs] < pic_ctbs)
                            tile_ids_buf[rs_to_ts_buf[rs]] = tidx;
                    }
                }
            }
        }
        out->ctb_addr_rs_to_ts = rs_to_ts_buf;
        out->tile_ids = tile_ids_buf;
    }

    return AVD_HEVC_OK;
}

void avd_hevc_calc_scratch_layout(const struct avd_hevc_sps *sps,
                                  const struct avd_hevc_pps *pps,
                                  const struct avd_hevc_tile_info *ti,
                                  struct avd_hevc_scratch_layout *out)
{
    uint32_t w = sps->pic_width_in_luma_samples;
    uint32_t h = sps->pic_height_in_luma_samples;
    uint32_t bd = 8u + ((sps->bit_depth_chroma_minus8 > sps->bit_depth_luma_minus8)
                            ? sps->bit_depth_chroma_minus8
                            : sps->bit_depth_luma_minus8);
    uint32_t cols = pps->tiles_enabled ? ((uint32_t)pps->num_tile_columns_minus1 + 1u) : 1u;
    uint32_t max_col_px = ti ? (ti->max_col_ctbs * ti->max_cu_width) : align_up(w, 64u);
    uint32_t max_row_px = ti ? (ti->max_row_ctbs * ti->max_cu_width) : align_up(h, 64u);
    uint32_t cur = 0u;

    memset(out, 0, sizeof(*out));

    out->ip_above_off = cur;
    cur = align_up(cur + ((max_col_px / 4u) * bd), 256u);

    out->mv_above_info_off = cur;
    cur = align_up(cur + ((max_col_px / 16u) * 20u), 256u);

    out->lf_above_off = cur;
    cur = align_up(cur + (((w + 15u) / 16u) * bd * 16u + (cols - 1u) * 256u), 256u);

    out->lf_above_info_off = cur;
    cur = align_up(cur + (((w + 22u) / 16u) * 36u + cols * 128u), 256u);

    /* Always allocate az_above / lf_left / lf_left_info / sw_left for !HEVC_V5_HEADER. */
    uint32_t az_sz = ((w + 63u) / 64u) * 18u * bd + (cols - 1u) * 128u;
    uint32_t az_plain = ((w + 22u) / 16u) * 4u * bd;
    if (az_plain > az_sz) az_sz = az_plain;
    out->az_above_off = cur;
    cur = align_up(cur + az_sz, 256u);

    out->lf_left_off = cur;
    cur = align_up(cur + ((max_row_px / 16u + 1u) * 18u * bd), 256u);

    out->lf_left_info_off = cur;
    cur = align_up(cur + ((max_row_px / 4u) * 9u), 256u);

    out->sw_left_off = cur;
    cur = align_up(cur + ((max_row_px / 4u) * 27u * bd), 256u);

    out->total_bytes = align_up(cur, 16384u);
}

struct packer {
    uint32_t *words;
    uint32_t  count;
    uint32_t  max;
    bool      overflow;
};

static inline void pk_push(struct packer *pk, uint32_t w)
{
    if (pk->count >= pk->max) {
        pk->overflow = true;
        return;
    }
    pk->words[pk->count++] = w;
}

static inline void pk_pusha(struct packer *pk, uint64_t addr, bool quirk_lsr)
{
    if (quirk_lsr) {
        if ((addr >> 40) != 0u) {
            pk->overflow = true;
            return;
        }
        pk_push(pk, (uint32_t)((addr >> 8) & 0xffffffffu));
    } else {
        pk_push(pk, (uint32_t)(addr & 0xffffffffu));
        pk_push(pk, (uint32_t)(addr >> 32));
    }
}

static inline void pk_push_comp(struct packer *pk, uint64_t base,
                                const uint32_t offs[4], bool quirk_lsr)
{
    for (uint32_t i = 0; i < 4u; ++i) {
        uint64_t plane = base + offs[i];
        if (plane < base) {
            pk->overflow = true;
            return;
        }
        if (quirk_lsr) {
            if ((plane >> 39) != 0u) {
                pk->overflow = true;
                return;
            }
            pk_push(pk, (uint32_t)((plane >> 7) & 0xffffffffu));
        } else {
            pk_pusha(pk, plane, false);
        }
    }
}

static inline void pk_push_coded(struct packer *pk, uint64_t addr, uint32_t flags)
{
    if ((addr >> 45) != 0u) {
        pk->overflow = true;
        return;
    }
    pk_push(pk, AVD_OP_CODED_DATA | flags | AVD_OP_CODED_DATA_ADDR((uint32_t)(addr >> 32)));
    pk_push(pk, (uint32_t)(addr & 0xffffffffu));
}

static void emit_scaling_lists(struct packer *pk, const struct avd_hevc_scaling_matrix *s)
{
    const uint8_t (*dc16)[3] = (const uint8_t (*)[3])s->dc_16x16;
    const uint8_t (*sc4)[4][4] = (const uint8_t (*)[4][4])s->list_4x4;
    const uint8_t (*sc8)[2][4][8] = (const uint8_t (*)[2][4][8])s->list_8x8;
    const uint8_t (*sc16)[2][4][8] = (const uint8_t (*)[2][4][8])s->list_16x16;
    const uint8_t (*sc32)[2][4][8] = (const uint8_t (*)[2][4][8])s->list_32x32;

    pk_push(pk, HEVC_SCL_DIMS);

    for (uint32_t i = 0; i < 2u; ++i)
        pk_push(pk, ((uint32_t)dc16[i][0] << 16) |
                    ((uint32_t)dc16[i][1] << 8) |
                    (uint32_t)dc16[i][2]);

    for (uint32_t i = 0; i < 2u; ++i)
        pk_push(pk, (uint32_t)s->dc_32x32[i] << 16);

    for (uint32_t i = 0; i < 6u; ++i)
        for (uint32_t j = 0; j < 4u; ++j)
            pk_push(pk, ((uint32_t)sc4[i][0][j] << 24) |
                        ((uint32_t)sc4[i][1][j] << 16) |
                        ((uint32_t)sc4[i][2][j] << 8) |
                        (uint32_t)sc4[i][3][j]);

    for (uint32_t i = 0; i < 6u; ++i)
        for (uint32_t j = 0; j < 2u; ++j)
            for (uint32_t k = 0; k < 8u; ++k)
                pk_push(pk, ((uint32_t)sc8[i][j][0][k] << 24) |
                            ((uint32_t)sc8[i][j][1][k] << 16) |
                            ((uint32_t)sc8[i][j][2][k] << 8) |
                            (uint32_t)sc8[i][j][3][k]);

    for (uint32_t i = 0; i < 6u; ++i)
        for (uint32_t j = 0; j < 2u; ++j)
            for (uint32_t k = 0; k < 8u; ++k)
                pk_push(pk, ((uint32_t)sc16[i][j][0][k] << 24) |
                            ((uint32_t)sc16[i][j][1][k] << 16) |
                            ((uint32_t)sc16[i][j][2][k] << 8) |
                            (uint32_t)sc16[i][j][3][k]);

    for (uint32_t i = 0; i < 2u; ++i)
        for (uint32_t j = 0; j < 2u; ++j)
            for (uint32_t k = 0; k < 8u; ++k)
                pk_push(pk, ((uint32_t)sc32[i][j][0][k] << 24) |
                            ((uint32_t)sc32[i][j][1][k] << 16) |
                            ((uint32_t)sc32[i][j][2][k] << 8) |
                            (uint32_t)sc32[i][j][3][k]);
}

static bool slice_is_weighted(const struct avd_hevc_pps *pps,
                              const struct avd_hevc_slice_hdr *sl)
{
    return (pps->weighted_pred && sl->slice_type == AVD_HEVC_SLICE_P) ||
           (pps->weighted_bipred && sl->slice_type == AVD_HEVC_SLICE_B);
}

static void emit_weights(struct packer *pk, const struct avd_hevc_pps *pps,
                         const struct avd_hevc_slice_hdr *sl)
{
    const struct avd_hevc_pred_weight_table *pred = &sl->pred_weight_table;
    bool has_w = slice_is_weighted(pps, sl);
    if (!has_w) {
        pk_push(pk, AVD_OP_WEIGHTS_HDR);
        return;
    }

    uint32_t c_denom_log2 = (uint32_t)((int32_t)pred->luma_log2_weight_denom +
                                       (int32_t)pred->delta_chroma_log2_weight_denom);
    pk_push(pk, AVD_OP_WEIGHTS_HDR |
                AVD_OP_WEIGHTS_HDR_FLAG0(1) |
                AVD_OP_WEIGHTS_HDR_LUMA(pred->luma_log2_weight_denom) |
                AVD_OP_WEIGHTS_HDR_CHROMA(c_denom_log2));

    int32_t lw_denom = 1 << pred->luma_log2_weight_denom;
    int32_t cw_denom = 1 << c_denom_log2;

    for (uint32_t y = 0; y < 2u; ++y) {
        if (y == 1u && sl->slice_type != AVD_HEVC_SLICE_B)
            break;
        const int16_t *lo = (y == 0u) ? pred->luma_offset_l0 : pred->luma_offset_l1;
        const int8_t *dlw = (y == 0u) ? pred->delta_luma_weight_l0 : pred->delta_luma_weight_l1;
        const int16_t (*co)[2] = (y == 0u) ? pred->chroma_offset_l0 : pred->chroma_offset_l1;
        const int8_t (*dcw)[2] = (y == 0u) ? pred->delta_chroma_weight_l0 : pred->delta_chroma_weight_l1;
        uint32_t to = (y == 0u) ? sl->num_ref_idx_l0_active_minus1 : sl->num_ref_idx_l1_active_minus1;

        for (uint32_t i = 0; i <= to && i < 16u; ++i) {
            if (dlw[i] != 0 || lo[i] != 0) {
                pk_push(pk, AVD_OP_WEIGHTS | AVD_OP_WEIGHTS_IDENT(1u) |
                            AVD_OP_WEIGHTS_LIST_IDX(y) | AVD_OP_WEIGHTS_INDEX(i) |
                            AVD_OP_WEIGHTS_WEIGHT((int32_t)dlw[i] + lw_denom));
                pk_push(pk, AVD_OP_OFFSETS | AVD_OP_OFFSETS_OFFSET((int32_t)lo[i]));
            }
            if (dcw[i][0] != 0 || co[i][0] != 0 || dcw[i][1] != 0 || co[i][1] != 0) {
                pk_push(pk, AVD_OP_WEIGHTS | AVD_OP_WEIGHTS_IDENT(2u) |
                            AVD_OP_WEIGHTS_LIST_IDX(y) | AVD_OP_WEIGHTS_INDEX(i) |
                            AVD_OP_WEIGHTS_WEIGHT((int32_t)dcw[i][0] + cw_denom));
                pk_push(pk, AVD_OP_OFFSETS | AVD_OP_OFFSETS_OFFSET((int32_t)co[i][0]));
                pk_push(pk, AVD_OP_WEIGHTS | AVD_OP_WEIGHTS_IDENT(3u) |
                            AVD_OP_WEIGHTS_LIST_IDX(y) | AVD_OP_WEIGHTS_INDEX(i) |
                            AVD_OP_WEIGHTS_WEIGHT((int32_t)dcw[i][1] + cw_denom));
                pk_push(pk, AVD_OP_OFFSETS | AVD_OP_OFFSETS_OFFSET((int32_t)co[i][1]));
            }
        }
    }
}

static void emit_slice_dqtblk(struct packer *pk, const struct avd_hevc_pack_params *p,
                              const struct avd_hevc_slice_hdr *sl)
{
    const struct avd_hevc_sps *sps = p->sps;
    const struct avd_hevc_pps *pps = p->pps;

    pk_push(pk, AVD_OP_QP |
                AVD_OP_QP_VAL((int32_t)pps->init_qp_minus26 + 26 + (int32_t)sl->slice_qp_delta) |
                AVD_OP_QP_CB_OFF((int32_t)pps->pps_cb_qp_offset + (int32_t)sl->slice_cb_qp_offset) |
                AVD_OP_QP_CR_OFF((int32_t)pps->pps_cr_qp_offset + (int32_t)sl->slice_cr_qp_offset));

    /* ITU-T H.265 7.4.3.3.1: deblocking is enabled unless disabled by PPS/slice. */
    bool dblk_en = !sl->deblocking_filter_disabled;
    bool dblk_tiles_en = !pps->tiles_enabled || pps->loop_filter_across_tiles_enabled;
    bool dblk_pcm_en = sps->pcm_enabled && !sps->pcm_loop_filter_disabled;

    pk_push(pk, AVD_OP_DBLK |
                AVD_OP_DBLK_FLAG_SAO_CHROMA(sl->slice_sao_chroma) |
                AVD_OP_DBLK_FLAG_SAO_LUMA(sl->slice_sao_luma) |
                AVD_OP_DBLK_OFF0(sl->slice_tc_offset_div2) |
                AVD_OP_DBLK_OFF1(sl->slice_beta_offset_div2) |
                AVD_OP_DBLK_FLAG_EN(dblk_en) |
                AVD_OP_DBLK_FLAG_FULL_EN(sl->slice_loop_filter_across_slices_enabled) |
                AVD_OP_DBLK_FLAG_TILES_EN(dblk_tiles_en) |
                AVD_OP_DBLK_FLAG_PCM_EN(dblk_pcm_en));

    if (sl->slice_type == AVD_HEVC_SLICE_B || sl->slice_type == AVD_HEVC_SLICE_P) {
        const struct avd_hevc_active_refs *ar = p->refs;
        for (uint32_t i = 0; i <= sl->num_ref_idx_l0_active_minus1 && i < 16u; ++i) {
            uint8_t idx = (ar && ar->ref_idx_l0[i] != 0xffu) ? ar->ref_idx_l0[i] : 0u;
            pk_push(pk, AVD_OP_REF | AVD_OP_REF_LIST_IDX(0u) |
                        AVD_OP_REF_LOOP_IDX(i) | AVD_OP_REF_DBP_IDX(idx));
        }
        if (sl->slice_type == AVD_HEVC_SLICE_B) {
            for (uint32_t i = 0; i <= sl->num_ref_idx_l1_active_minus1 && i < 16u; ++i) {
                uint8_t idx = (ar && ar->ref_idx_l1[i] != 0xffu) ? ar->ref_idx_l1[i] : 0u;
                pk_push(pk, AVD_OP_REF | AVD_OP_REF_LIST_IDX(1u) |
                            AVD_OP_REF_LOOP_IDX(i) | AVD_OP_REF_DBP_IDX(idx));
            }
        }
        emit_weights(pk, pps, sl);
    }
}

static void emit_slice_mv(struct packer *pk, const struct avd_hevc_pack_params *p,
                          const struct avd_hevc_slice_hdr *sl, bool is_first,
                          bool quirk_lsr)
{
    if (sl->slice_type == AVD_HEVC_SLICE_I) {
        pk_push(pk, AVD_OP_SL_REF | AVD_OP_SL_REF_SLICE_I(1));
        return;
    }

    const struct avd_hevc_active_refs *ar = p->refs;
    bool col_from_l0 = (sl->slice_type == AVD_HEVC_SLICE_P) || sl->collocated_from_l0;
    uint8_t col_dpb = 0xffu;
    if (ar && sl->collocated_ref_idx < 16u)
        col_dpb = col_from_l0 ? ar->ref_idx_l0[sl->collocated_ref_idx]
                              : ar->ref_idx_l1[sl->collocated_ref_idx];

    bool col_valid = false;
    uint64_t col_mv_iova = 0u;
    if (ar && col_dpb < ar->num_active && p->dpb_slots) {
        int32_t slot = ar->dpb[col_dpb].slot;
        if (slot >= 0 && slot < (int32_t)AVD_HEVC_MAX_SLOTS) {
            col_valid = !sl->dependent_slice_segment &&
                        sl->slice_temporal_mvp_enabled &&
                        is_first &&
                        !p->dpb_slots[slot].is_intra;
            col_mv_iova = p->dpb_slots[slot].mv_iova;
        }
    }

    pk_push(pk, AVD_OP_SL_REF |
                AVD_OP_SL_REF_MAX_MERGE(5u - sl->five_minus_max_num_merge_cand) |
                AVD_OP_SL_REF_FLAG_CABAC(sl->cabac_init) |
                AVD_OP_SL_REF_FLAG0(sl->slice_temporal_mvp_enabled && !sl->collocated_from_l0) |
                AVD_OP_SL_REF_FLAG1(sl->slice_type == AVD_HEVC_SLICE_B && !sl->mvd_l1_zero) |
                AVD_OP_SL_REF_FLAG2(sl->slice_temporal_mvp_enabled || sl->dependent_slice_segment) |
                AVD_OP_SL_REF_NUM_L0(sl->num_ref_idx_l0_active_minus1) |
                AVD_OP_SL_REF_NUM_L1(sl->num_ref_idx_l1_active_minus1) |
                AVD_OP_SL_REF_SLICE_P(sl->slice_type == AVD_HEVC_SLICE_P) |
                AVD_OP_SL_REF_SLICE_B(col_valid));

    if (col_valid)
        pk_pusha(pk, col_mv_iova, quirk_lsr);
}

int avd_hevc_pack_picture(const struct avd_hevc_pack_params *p,
                          uint32_t *out_words, uint32_t max_words,
                          uint32_t *out_count, uint32_t *out_pp_kicks)
{
    if (!p || !p->sps || !p->pps || !p->comp || !p->slices ||
        p->num_slices == 0u || !out_words || !out_count || !out_pp_kicks)
        return AVD_HEVC_ERR_INVAL;

    const struct avd_hevc_sps *sps = p->sps;
    const struct avd_hevc_pps *pps = p->pps;
    bool quirk_lsr = (p->quirks & AVD_HEVC_QUIRK_LSR) != 0u;
    bool quirk_no_pipe = (p->quirks & AVD_HEVC_QUIRK_NO_PIPE_STATE) != 0u;
    bool quirk_v5 = (p->quirks & AVD_HEVC_QUIRK_V5_HEADER) != 0u;
    uint32_t dma_config = quirk_v5 ? HEVC_DMA_CONFIG : 0u;
    uint32_t w = sps->pic_width_in_luma_samples;
    uint32_t h = sps->pic_height_in_luma_samples;
    uint32_t bpl_hdr = quirk_lsr ? (p->y_stride >> 4) : p->y_stride;
    bool is_intra = (p->slices[0].hdr->slice_type == AVD_HEVC_SLICE_I);

    struct avd_hevc_tile_info local_ti;
    const struct avd_hevc_tile_info *ti = p->tile_info;
    if (!ti) {
        if (pps->tiles_enabled)
            return AVD_HEVC_ERR_INVAL;
        int rc = avd_hevc_compute_tiles(sps, pps, &local_ti, NULL, NULL, 0u);
        if (rc != AVD_HEVC_OK)
            return rc;
        ti = &local_ti;
    }

    struct packer pk = {
        .words = out_words,
        .count = 0u,
        .max = max_words,
        .overflow = false,
    };

    /* Leading AVD_OP_EXEC (START_REV4 | FIFO_IDX(0)). */
    pk_push(&pk, AVD_OP_EXEC | AVD_OP_EXEC_FLAG_START_REV4 | AVD_OP_EXEC_FIFO_IDX(0u));

    /* Segment 0: Picture header (matching avd-hevc.c:set_header). */
    pk_push(&pk, AVD_OP_HDR | AVD_OP_HDR_FLAG_DECOMP |
                 (is_intra ? AVD_OP_HDR_FLAG_INTRA : 0u) |
                 AVD_OP_HDR_CONST |
                 (quirk_no_pipe ? 0u : AVD_OP_HDR_FLAG_PIPE_STATE));
    pk_push(&pk, AVD_HDR_CODEC_HEVC);
    pk_push(&pk, ((h - 1u) << 16) | (w - 1u));
    pk_push(&pk, 0u);
    pk_push(&pk, (((h - 1u) >> 3) << 16) | ((w - 1u) >> 3));

    /* hdr_2c_sps_txfm (exact bit positions from avd-inst.h, including overlap). */
    pk_push(&pk, (((uint32_t)sps->chroma_format_idc & 0x7u) << 24) |
                 (((uint32_t)sps->bit_depth_chroma_minus8 & 0x1fu) << 19) |
                 (((uint32_t)sps->bit_depth_luma_minus8 & 0xfu) << 15) |
                 (((uint32_t)sps->log2_min_luma_coding_block_size_minus3 & 0x3u) << 13) |
                 ((((uint32_t)sps->log2_diff_max_min_luma_coding_block_size +
                    sps->log2_min_luma_coding_block_size_minus3) & 0x3u) << 11) |
                 (((uint32_t)sps->log2_min_luma_transform_block_size_minus2 & 0x3u) << 9) |
                 ((((uint32_t)sps->log2_diff_max_min_luma_transform_block_size +
                    sps->log2_min_luma_transform_block_size_minus2) & 0x3u) << 7) |
                 (((uint32_t)sps->max_transform_hierarchy_depth_inter & 0xfu) << 4) |
                 (((uint32_t)sps->max_transform_hierarchy_depth_intra & 0xfu) << 1) |
                 (sps->amp_enabled ? 1u : 0u));

    /* hevc_set_flags. */
    uint32_t log2_ctb_m3 = (uint32_t)sps->log2_min_luma_coding_block_size_minus3 +
                           sps->log2_diff_max_min_luma_coding_block_size;
    pk_push(&pk, HEVC_PCM_EN(sps->pcm_enabled) |
                 HEVC_PCM_BD_LUMA(sps->pcm_sample_bit_depth_luma_minus1) |
                 HEVC_PCM_BD_CHROMA(sps->pcm_sample_bit_depth_chroma_minus1) |
                 HEVC_PCM_CB_MIN_LUMA(sps->log2_min_pcm_luma_coding_block_size_minus3) |
                 HEVC_PCM_CB_LUMA(sps->log2_diff_max_min_pcm_luma_coding_block_size +
                                  sps->log2_min_pcm_luma_coding_block_size_minus3));
    pk_push(&pk, HEVC_UNK_FLAG | HEVC_UNK_ISM_EN(sps->strong_intra_smoothing_enabled));
    pk_push(&pk, HEVC_CTB_SIZE(log2_ctb_m3) |
                 HEVC_MERGE_LV(pps->log2_parallel_merge_level_minus2) |
                 HEVC_FLAG_ENTROPY_EN(pps->entropy_coding_sync_enabled) |
                 HEVC_FLAG_TILES_EN(pps->tiles_enabled) |
                 HEVC_FLAG_TQB_EN(pps->transquant_bypass_enabled) |
                 HEVC_CU_QP_DD(log2_ctb_m3 - pps->diff_cu_qp_delta_depth) |
                 HEVC_FLAG_CU_QP_EN(pps->cu_qp_delta_enabled) |
                 HEVC_FLAG_TSKIP_EN(pps->transform_skip_enabled) |
                 HEVC_FLAG_CI_PRED(pps->constrained_intra_pred) |
                 HEVC_FLAG_SDH_EN(pps->sign_data_hiding_enabled) |
                 HEVC_FLAG_TMVP_EN(!p->is_idr && sps->sps_temporal_mvp_enabled));
    pk_push(&pk, (((uint32_t)pps->pps_cb_qp_offset & 0x1fu) << 5) |
                 ((uint32_t)pps->pps_cr_qp_offset & 0x1fu));
    for (uint32_t z = 0; z < 6u; ++z)
        pk_push(&pk, 0u);

    pk_push(&pk, AVD_HDR_FEAT_H26X | AVD_HDR_FEAT_COMMON |
                 (quirk_no_pipe ? 0u : AVD_HDR_FEAT_PIPE_STATE_EN));
    pk_push(&pk, dma_config);
    pk_push(&pk, 0u);
    pk_push(&pk, dma_config);
    pk_push(&pk, dma_config);

    /* Scratch addresses (7 pointers for !HEVC_V5_HEADER). */
    pk_pusha(&pk, p->ip_above_iova, quirk_lsr);
    pk_pusha(&pk, p->lf_above_iova, quirk_lsr);
    pk_pusha(&pk, p->lf_above_info_iova, quirk_lsr);
    if (pps->tiles_enabled || !quirk_v5) {
        pk_pusha(&pk, p->lf_left_iova, quirk_lsr);
        pk_pusha(&pk, p->lf_left_info_iova, quirk_lsr);
        if (quirk_v5) pk_pusha(&pk, 0u, quirk_lsr);
        pk_pusha(&pk, p->az_above_iova, quirk_lsr);
        pk_pusha(&pk, p->sw_left_iova, quirk_lsr);
    } else {
        pk_pusha(&pk, 0u, quirk_lsr);
        pk_pusha(&pk, 0u, quirk_lsr);
        pk_pusha(&pk, 0u, quirk_lsr);
        pk_pusha(&pk, p->az_above_iova, quirk_lsr);
        pk_pusha(&pk, 0u, quirk_lsr);
    }

    pk_push(&pk, 0u);
    pk_push_comp(&pk, p->comp_iova, p->comp->offsets, quirk_lsr);
    pk_pusha(&pk, 0u, quirk_lsr); /* packed_fmt_scratch */

    pk_pusha(&pk, p->y_iova, quirk_lsr);
    pk_push(&pk, bpl_hdr);
    pk_pusha(&pk, p->uv_iova, quirk_lsr);
    pk_push(&pk, bpl_hdr);
    pk_push(&pk, 0u);
    pk_push(&pk, ((h - 1u) << 16) | (w - 1u));

    /* stream_refs for non-intra pictures. */
    if (!is_intra) {
        if (!p->refs || p->refs->num_active == 0u)
            return AVD_HEVC_ERR_INVAL;
        pk_push(&pk, dma_config);
        pk_pusha(&pk, p->mv_above_info_iova, quirk_lsr);
        pk_pusha(&pk, p->mv_iova, quirk_lsr);
        pk_push(&pk, 0u);
        pk_push(&pk, 0u);
        pk_push(&pk, 0u);
        pk_push(&pk, 0u);
        for (uint32_t i = 0; i < p->refs->num_active; ++i) {
            const struct avd_hevc_active_dpb_entry *re = &p->refs->dpb[i];
            uint32_t delta_poc = (uint32_t)(p->cur_poc - re->poc) & 0x1ffffu;
            pk_push(&pk, (((uint32_t)(p->refs->num_active - 1u) & 0xfu) << 28) |
                         (1u << 24) |
                         (re->is_long_term ? (1u << 17) : 0u) |
                         delta_poc);
            pk_push_comp(&pk, re->comp_iova, p->comp->offsets, quirk_lsr);
        }
    }

    if (sps->scaling_list_enabled && p->scaling)
        emit_scaling_lists(&pk, p->scaling);
    else
        pk_push(&pk, 0u);

    /* Count total segments so we can mark the final EXEC with FLAG_END. */
    uint32_t total_segs = 0u;
    for (uint32_t s = 0; s < p->num_slices; ++s) {
        const struct avd_hevc_slice_hdr *sl = p->slices[s].hdr;
        total_segs += pps->tiles_enabled ? (sl->num_entry_point_offsets + 1u) : 1u;
    }

    uint32_t num_cols = pps->tiles_enabled ? ((uint32_t)pps->num_tile_columns_minus1 + 1u) : 1u;
    uint32_t pos = 0u, seg_emitted = 0u;
    uint32_t last_tile_block = 0u;
    int32_t last_ctx_col = 0, last_ctx_row = 0, last_q1_col = -1, last_q1_row = -1;

    for (uint32_t s = 0; s < p->num_slices; ++s) {
        const struct avd_hevc_slice_input *si = &p->slices[s];
        const struct avd_hevc_slice_hdr *sl = si->hdr;
        uint32_t to = pps->tiles_enabled ? (sl->num_entry_point_offsets + 1u) : 1u;
        uint32_t seg_off = 0u;

        if (sl->data_byte_offset >= si->nal_len)
            return AVD_HEVC_ERR_INVAL;

        for (uint32_t i = 0; i < to; ++i) {
            bool first_segment = (i == 0u);
            bool first_slice = (s == 0u);
            uint32_t size, next_off;

            if (pps->tiles_enabled && to > 1u) {
                if (i < sl->num_entry_point_offsets) {
                    size = sl->entry_point_offsets[i];
                    next_off = size;
                } else {
                    if (si->nal_len <= sl->data_byte_offset + seg_off)
                        return AVD_HEVC_ERR_INVAL;
                    size = si->nal_len - sl->data_byte_offset - seg_off;
                    next_off = size + sl->data_byte_offset;
                }
            } else {
                size = si->nal_len - sl->data_byte_offset;
                next_off = size + sl->data_byte_offset;
            }

            if (size == 0u || seg_off + sl->data_byte_offset + size > si->nal_len)
                return AVD_HEVC_ERR_INVAL;

            uint32_t tile_id = 0u, last_tile_id = first_slice ? 0xffffffffu : 0u;
            if (pps->tiles_enabled && ti->ctb_addr_rs_to_ts && ti->tile_ids) {
                tile_id = ti->tile_ids[ti->ctb_addr_rs_to_ts[sl->slice_segment_addr]];
                if (!first_slice) {
                    uint32_t pa = p->slices[s - 1u].hdr->slice_segment_addr;
                    last_tile_id = ti->tile_ids[ti->ctb_addr_rs_to_ts[pa]];
                }
            }

            uint32_t slice_flag = 0u;
            if (first_slice || tile_id != last_tile_id || !first_segment)
                slice_flag |= NEW_TILE_ID;
            if (first_segment)
                slice_flag |= NEW_SLICE;

            int32_t row = (int32_t)(pos / num_cols);
            int32_t col = (int32_t)(pos % num_cols);
            if (pps->tiles_enabled && (slice_flag & NEW_TILE_ID) &&
                row > (int32_t)pps->num_tile_rows_minus1)
                return AVD_HEVC_ERR_INVAL;

            bool hflip = false, vflip = false;
            if (slice_flag & NEW_TILE_ID) {
                if ((col >= last_ctx_col && row > last_ctx_row) ||
                    (col <= last_q1_col && row > last_q1_row))
                    vflip = true;
                if (!(slice_flag & NEW_SLICE)) {
                    if (row > 0 && row == last_ctx_row + 1) {
                        hflip = true;
                        if (!vflip) {
                            last_q1_row = row;
                            last_q1_col = col;
                        }
                    }
                } else {
                    last_ctx_row = row;
                    last_ctx_col = col;
                    last_q1_row = -1;
                    last_q1_col = -1;
                }
            }

            uint32_t coded_flags = (sl->dependent_slice_segment ? (slice_flag & ~NEW_SLICE) : slice_flag) << 13;
            uint64_t slc_iova = si->nal_iova + seg_off + sl->data_byte_offset;
            pk_push_coded(&pk, slc_iova, coded_flags);
            pk_push(&pk, size);

            uint32_t tb_x = sl->slice_segment_addr % ti->pic_in_ctbs_w;
            uint32_t tb_y = sl->slice_segment_addr / ti->pic_in_ctbs_w;
            uint32_t tile_block = AVD_OP_SL_LOC_Y(tb_y) | AVD_OP_SL_LOC_X(tb_x);
            uint32_t tile_boundary = AVD_OP_SL_LOC_Y(ti->row_bd[row]) | AVD_OP_SL_LOC_X(ti->col_bd[col]);

            if (slice_flag & NEW_SLICE) {
                if (!sl->dependent_slice_segment)
                    last_tile_block = tile_block;
                pk_push(&pk, AVD_OP_SL_LOC | last_tile_block);
                emit_slice_dqtblk(&pk, p, sl);
            }

            if (slice_flag & NEW_TILE_ID) {
                pk_push(&pk, AVD_OP_SL_DIM_START | ((slice_flag & NEW_SLICE) ? tile_block : tile_boundary));
                if (pps->tiles_enabled) {
                    pk_push(&pk, AVD_SL_DIM_END_ROW((hflip ? 4u : 0u) | (vflip ? 8u : 0u)) |
                                 AVD_SL_DIM_END_COL((uint32_t)col) |
                                 AVD_SL_DIM_END_Y(ti->row_bd[row + 1] - 1u) |
                                 AVD_SL_DIM_END_X(ti->col_bd[col + 1] - 1u));
                } else {
                    pk_push(&pk, AVD_SL_DIM_END_Y(ti->pic_in_ctbs_h - 1u) |
                                 AVD_SL_DIM_END_X(ti->pic_in_ctbs_w - 1u));
                }
            }

            if (slice_flag & NEW_SLICE)
                emit_slice_mv(&pk, p, sl, first_slice, quirk_lsr);

            pk_push(&pk, AVD_SL_DIM_END_COL(1u) | ((slice_flag & NEW_SLICE) ? tile_block : tile_boundary));

            if (slice_flag & NEW_TILE_ID)
                pos++;
            seg_off += next_off;
            seg_emitted++;

            bool is_last = (seg_emitted == total_segs);
            pk_push(&pk, AVD_OP_EXEC | AVD_OP_EXEC_FIFO_IDX(0u) | (is_last ? AVD_OP_EXEC_FLAG_END : 0u));
        }
    }

    if (pk.overflow)
        return AVD_HEVC_ERR_OVER;

    *out_count = pk.count;
    *out_pp_kicks = (pos >= 1u) ? pos : 1u;
    return AVD_HEVC_OK;
}
