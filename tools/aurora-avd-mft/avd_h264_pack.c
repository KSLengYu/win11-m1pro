/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_h264_pack.c - Apple AVD Rev4 H.264 instruction-stream packer.
 *
 * Ported from aurora-silicon/linux drivers/media/platform/apple/avd/
 * (avd-h264.c, avd-inst.h, avd-drv.c, avd-backend-open.c; GPL-2.0).
 */

#include "avd_h264_pack.h"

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
#define AVD_OP_CODED_DATA_BIT_OFF(v)  (((uint32_t)(v) & 0xfu) << 15)

#define AVD_OP_SL_LOC                 (0x2cu << 24)
#define AVD_OP_SL_LOC_X(v)            ((uint32_t)(v) & 0xfffu)
#define AVD_OP_SL_LOC_Y(v)            (((uint32_t)(v) & 0xfffu) << 12)

#define AVD_OP_SL_DIM_START           (0x2au << 24)
#define AVD_SL_DIM_END_X(v)           ((uint32_t)(v) & 0xfffu)
#define AVD_SL_DIM_END_Y(v)           (((uint32_t)(v) & 0xfffu) << 12)

#define AVD_OP_SL_REF                 (0x2du << 24)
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
#define AVD_OP_QP_VAL(v)              (((uint32_t)(v) & 0xffu) << 10)

#define AVD_OP_DBLK                   (0x2dau << 20)
#define AVD_OP_DBLK_OFF0(v)           (((uint32_t)(v) & 0xfu) << 8)
#define AVD_OP_DBLK_OFF1(v)           (((uint32_t)(v) & 0xfu) << 12)
#define AVD_OP_DBLK_FLAG_EN(v)        ((v) ? (1u << 16) : 0u)
#define AVD_OP_DBLK_FLAG_FULL_EN(v)   ((v) ? (1u << 17) : 0u)

#define AVD_OP_REF                    (0x2dcu << 20)
#define AVD_OP_REF_DBP_IDX(v)         ((uint32_t)(v) & 0xfu)
#define AVD_OP_REF_LOOP_IDX(v)        (((uint32_t)(v) & 0xfu) << 4)
#define AVD_OP_REF_LIST_IDX(v)        (((uint32_t)(v) & 0xfu) << 8)

#define AVD_HDR_CODEC_H264            (1u << 24)
#define AVD_HDR_FEAT_H264             10u
#define AVD_HDR_FEAT_PIPE_STATE_EN    (3u << 4)
#define AVD_HDR_FEAT_H26X             (1u << 20)
#define AVD_HDR_FEAT_COMMON           (1u << 21)

#define H264_SCL_DIMS                 (0x1000000u | ((64u / 4u) << 5) | (((16u / 4u) << 5) - 1u))
#define DEFAULT_WEIGHT_DENOM          (AVD_OP_WEIGHTS_HDR_LUMA(5u) | AVD_OP_WEIGHTS_HDR_CHROMA(5u))

static const uint32_t g_avd_default_8x8_intra[16] = {
    0x060a0d10u, 0x0a0b1012u, 0x0d101217u, 0x10121719u,
    0x1217191bu, 0x17191b1du, 0x191b1d1fu, 0x1b1d1f21u,
    0x1217191bu, 0x17191b1du, 0x191b1d1fu, 0x1b1d1f21u,
    0x1d1f2124u, 0x1f212426u, 0x21242628u, 0x2426282au,
};

static const uint32_t g_avd_default_8x8_inter[16] = {
    0x090d0f11u, 0x0d0d1113u, 0x0f111315u, 0x11131516u,
    0x13151618u, 0x15161819u, 0x1618191bu, 0x18191b1cu,
    0x13151618u, 0x15161819u, 0x1618191bu, 0x18191b1cu,
    0x191b1c1eu, 0x1b1c1e20u, 0x1c1e2021u, 0x1e202123u,
};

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

void avd_h264_fill_comp_420_8bit(uint32_t coded_w, uint32_t coded_h,
                                 struct avd_h264_comp *out)
{
    uint32_t y, y_meta, uv, uv_meta;
    calc_tile_meta(coded_w, coded_h, 8u, 32u, 32u, &y, &y_meta);
    calc_tile_meta(coded_w / 2u, coded_h / 2u, 16u, 16u, 8u, &uv, &uv_meta);
    out->offsets[0] = y;
    out->offsets[1] = 0u;
    out->offsets[2] = y + y_meta + uv;
    out->offsets[3] = y + y_meta;
    out->size = y_meta + y + uv_meta + uv;
}

uint32_t avd_h264_mv_color_size(uint32_t coded_w, uint32_t coded_h,
                                uint32_t quirks)
{
    uint32_t per_mb = (quirks & AVD_H264_QUIRK_MV_128) ? 128u : 64u;
    uint32_t mb_w = (coded_w + 15u) / 16u;
    uint32_t mb_h = (coded_h + 15u) / 16u;
    return (mb_w + 1u) * (mb_h + 1u) * per_mb;
}

void avd_h264_calc_pic_layout(uint32_t coded_w, uint32_t coded_h,
                              uint32_t quirks,
                              struct avd_h264_pic_layout *out)
{
    memset(out, 0, sizeof(*out));
    out->coded_w = coded_w;
    out->coded_h = coded_h;
    out->y_stride = coded_w;
    out->y_off = 0u;
    out->uv_off = align_up(out->y_stride * coded_h, 256u);
    out->comp_off = align_up(out->uv_off + out->y_stride * (coded_h / 2u), 256u);
    avd_h264_fill_comp_420_8bit(coded_w, coded_h, &out->comp);
    out->mv_off = align_up(out->comp_off + out->comp.size, 256u);
    out->mv_size = avd_h264_mv_color_size(coded_w, coded_h, quirks);
    out->total_bytes = align_up(out->mv_off + out->mv_size, 16384u);
}

void avd_h264_calc_scratch_layout(uint32_t coded_w, uint32_t quirks,
                                  struct avd_h264_scratch_layout *out)
{
    uint32_t mb = (coded_w + 15u) / 16u;
    uint32_t cur = 0u;
    memset(out, 0, sizeof(*out));

    out->above_info_off = cur;
    cur = align_up(cur + mb * 20u, 256u);

    if ((quirks & AVD_H264_QUIRK_NO_PIPE_STATE) == 0u) {
        out->pipe_state_off = cur;
        cur = align_up(cur + 0x200u, 256u);
    }

    out->ip_above_off = cur;
    cur = align_up(cur + 8u * 4u * mb, 256u);

    out->lf_above_off = cur;
    cur = align_up(cur + 8u * 4u * 4u * mb, 256u);

    out->lf_above_info_off = cur;
    cur = align_up(cur + 32u * mb, 256u);

    out->mv_above_info_off = cur;
    cur = align_up(cur + 32u * mb, 256u);

    out->total_bytes = align_up(cur, 16384u);
}

bool avd_h264_scaling_is_flat(const struct avd_h264_pps *pps,
                              const struct avd_h264_scaling_matrix *scaling)
{
    for (uint32_t i = 0; i < 6u; ++i)
        for (uint32_t j = 0; j < 16u; ++j)
            if (scaling->list_4x4[i][j] != 16u)
                return false;

    if (pps->transform_8x8_mode) {
        for (uint32_t i = 0; i < 2u; ++i)
            for (uint32_t j = 0; j < 64u; ++j)
                if (scaling->list_8x8[i][j] != 16u)
                    return false;
    }
    return true;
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

static inline uint32_t pack_s4(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
    return ((uint32_t)a << 24) | ((uint32_t)b << 16) |
           ((uint32_t)c << 8)  |  (uint32_t)d;
}

static void emit_scaling(struct packer *pk, const struct avd_h264_pps *pps)
{
    const struct avd_h264_scaling_matrix *sc = &pps->scaling;
    pk_push(pk, H264_SCL_DIMS);

    for (uint32_t i = 0; i < 6u; ++i) {
        for (uint32_t j = 0; j < 16u; j += 4u) {
            pk_push(pk, pack_s4(sc->list_4x4[i][j + 0u],
                                sc->list_4x4[i][j + 1u],
                                sc->list_4x4[i][j + 2u],
                                sc->list_4x4[i][j + 3u]));
        }
    }

    static const uint8_t map[16] = {
         0,  8, 16, 24,
         4, 12, 20, 28,
        32, 40, 48, 56,
        36, 44, 52, 60,
    };

    if (pps->transform_8x8_mode) {
        for (uint32_t i = 0; i < 2u; ++i) {
            for (uint32_t j = 0; j < 16u; ++j) {
                uint8_t m = map[j];
                pk_push(pk, pack_s4(sc->list_8x8[i][m + 0u],
                                    sc->list_8x8[i][m + 1u],
                                    sc->list_8x8[i][m + 2u],
                                    sc->list_8x8[i][m + 3u]));
            }
        }
    } else {
        for (uint32_t i = 0; i < 16u; ++i)
            pk_push(pk, g_avd_default_8x8_intra[i]);
        for (uint32_t i = 0; i < 16u; ++i)
            pk_push(pk, g_avd_default_8x8_inter[i]);
    }
}

static void emit_weights(struct packer *pk, const struct avd_h264_pps *pps,
                         const struct avd_h264_slice_hdr *sl)
{
    bool pred_weight_req = sl->pred_weights_present;
    bool default_weights = (pps->weighted_bipred_idc == 2u) && !pred_weight_req;
    const struct avd_h264_pred_weights *w = &sl->weights;

    pk_push(pk, AVD_OP_WEIGHTS_HDR |
                AVD_OP_WEIGHTS_HDR_FLAG1(default_weights) |
                AVD_OP_WEIGHTS_HDR_FLAG0(pred_weight_req) |
                AVD_OP_WEIGHTS_HDR_LUMA(!default_weights ? w->luma_log2_weight_denom : 0u) |
                AVD_OP_WEIGHTS_HDR_CHROMA(!default_weights ? w->chroma_log2_weight_denom : 0u) |
                (default_weights ? DEFAULT_WEIGHT_DENOM : 0u));

    if (!pred_weight_req)
        return;

    int16_t luma_denom = (int16_t)(1u << w->luma_log2_weight_denom);
    int16_t chroma_denom = (int16_t)(1u << w->chroma_log2_weight_denom);

    for (uint32_t y = 0; y < 2u; ++y) {
        if (y == 1u && sl->slice_type != AVD_H264_SLICE_B)
            break;
        const struct avd_h264_weight_factors *wf = &w->list[y];
        uint32_t count = (y == 0u ? sl->num_ref_idx_l0_active_minus1
                                  : sl->num_ref_idx_l1_active_minus1) + 1u;
        for (uint32_t i = 0; i < count; ++i) {
            if (wf->luma_weight[i] != luma_denom || wf->luma_offset[i] != 0) {
                pk_push(pk, AVD_OP_WEIGHTS | AVD_OP_WEIGHTS_IDENT(1u) |
                            AVD_OP_WEIGHTS_LIST_IDX(y) | AVD_OP_WEIGHTS_INDEX(i) |
                            AVD_OP_WEIGHTS_WEIGHT(wf->luma_weight[i]));
                pk_push(pk, AVD_OP_OFFSETS | AVD_OP_OFFSETS_OFFSET(wf->luma_offset[i]));
            }
            if (wf->chroma_weight[i][0] != chroma_denom || wf->chroma_offset[i][0] != 0 ||
                wf->chroma_weight[i][1] != chroma_denom || wf->chroma_offset[i][1] != 0) {
                pk_push(pk, AVD_OP_WEIGHTS | AVD_OP_WEIGHTS_IDENT(2u) |
                            AVD_OP_WEIGHTS_LIST_IDX(y) | AVD_OP_WEIGHTS_INDEX(i) |
                            AVD_OP_WEIGHTS_WEIGHT(wf->chroma_weight[i][0]));
                pk_push(pk, AVD_OP_OFFSETS | AVD_OP_OFFSETS_OFFSET(wf->chroma_offset[i][0]));
                pk_push(pk, AVD_OP_WEIGHTS | AVD_OP_WEIGHTS_IDENT(3u) |
                            AVD_OP_WEIGHTS_LIST_IDX(y) | AVD_OP_WEIGHTS_INDEX(i) |
                            AVD_OP_WEIGHTS_WEIGHT(wf->chroma_weight[i][1]));
                pk_push(pk, AVD_OP_OFFSETS | AVD_OP_OFFSETS_OFFSET(wf->chroma_offset[i][1]));
            }
        }
    }
}

int avd_h264_pack_picture(const struct avd_h264_pack_params *p,
                          uint32_t *out_words, uint32_t max_words,
                          uint32_t *out_count)
{
    if (!p || !p->sps || !p->pps || !p->comp || !p->slices ||
        p->num_slices == 0u || !out_words || !out_count)
        return AVD_H264_ERR_INVAL;

    const struct avd_h264_sps *sps = p->sps;
    const struct avd_h264_pps *pps = p->pps;
    bool quirk_lsr = (p->quirks & AVD_H264_QUIRK_LSR) != 0u;
    bool quirk_no_pipe = (p->quirks & AVD_H264_QUIRK_NO_PIPE_STATE) != 0u;
    uint32_t w = sps->coded_w;
    uint32_t h = sps->coded_h;
    uint32_t bpl_hdr = quirk_lsr ? (p->y_stride >> 4) : p->y_stride;
    bool intra_header = p->is_idr ||
                        (p->num_refs == 0u &&
                         p->slices[0].hdr->slice_type == AVD_H264_SLICE_I);

    struct packer pk = {
        .words = out_words,
        .count = 0u,
        .max = max_words,
        .overflow = false,
    };

    /* Leading AVD_OP_EXEC (START_REV4 | FIFO_IDX(0)). */
    pk_push(&pk, AVD_OP_EXEC | AVD_OP_EXEC_FLAG_START_REV4 | AVD_OP_EXEC_FIFO_IDX(0u));

    /* Segment 0: Picture Header. */
    pk_push(&pk, AVD_OP_HDR | AVD_OP_HDR_CONST |
                 AVD_OP_HDR_FLAG_DECOMP |
                 (intra_header ? AVD_OP_HDR_FLAG_INTRA : 0u) |
                 (quirk_no_pipe ? 0u : AVD_OP_HDR_FLAG_PIPE_STATE));
    pk_push(&pk, AVD_HDR_CODEC_H264);
    pk_push(&pk, ((h - 1u) << 16) | (w - 1u));
    pk_push(&pk, 0u);
    pk_push(&pk, (((h - 1u) >> 3) << 16) | ((w - 1u) >> 3));

    /* Common SPS/PPS params (chroma_format=1, bit_depth=0, min_cbs=1, cbs=1). */
    pk_push(&pk, ((uint32_t)sps->chroma_format_idc << 24) |
                 ((uint32_t)sps->bit_depth_luma_minus8 << 15) |
                 ((uint32_t)sps->bit_depth_chroma_minus8 << 19) |
                 (1u << 13) | (1u << 11) |
                 (pps->transform_8x8_mode ? (1u << 7) : 0u) |
                 (sps->direct_8x8_inference ? 1u : 0u));

    pk_push(&pk, (pps->entropy_coding_mode ? (1u << 20) : 0u) |
                 (!intra_header ? (1u << 21) : 0u) |
                 (pps->constrained_intra_pred ? (1u << 19) : 0u));

    pk_push(&pk, (((uint32_t)pps->chroma_qp_index_offset & 0x1fu) << 5) |
                 ((uint32_t)pps->second_chroma_qp_index_offset & 0x1fu));

    pk_push(&pk, AVD_HDR_FEAT_H26X | AVD_HDR_FEAT_COMMON | AVD_HDR_FEAT_H264 |
                 (quirk_no_pipe ? 0u : AVD_HDR_FEAT_PIPE_STATE_EN));
    pk_push(&pk, 0u);
    pk_push(&pk, 0u);
    pk_pusha(&pk, p->above_info_iova, quirk_lsr);
    pk_push(&pk, 0u);
    pk_push(&pk, 0u);
    if (!quirk_no_pipe)
        pk_pusha(&pk, p->pipe_state_iova, quirk_lsr);
    pk_pusha(&pk, p->ip_above_iova, quirk_lsr);
    pk_pusha(&pk, p->lf_above_iova, quirk_lsr);
    pk_pusha(&pk, p->lf_above_info_iova, quirk_lsr);
    pk_push(&pk, 0u);
    pk_push_comp(&pk, p->comp_iova, p->comp->offsets, quirk_lsr);
    pk_pusha(&pk, p->y_iova, quirk_lsr);
    pk_push(&pk, bpl_hdr);
    pk_pusha(&pk, p->uv_iova, quirk_lsr);
    pk_push(&pk, bpl_hdr);
    pk_push(&pk, 0u); /* end section */
    pk_push(&pk, ((h - 1u) << 16) | (w - 1u));

    if (!intra_header) {
        if (!p->refs_dpb || !p->dpb_slots || p->num_refs == 0u)
            return AVD_H264_ERR_INVAL;
        pk_push(&pk, 0u);
        pk_pusha(&pk, p->mv_above_info_iova, quirk_lsr);
        pk_pusha(&pk, p->mv_iova, quirk_lsr);
        pk_push(&pk, 0u);
        pk_push(&pk, 0u);
        pk_push(&pk, 0u);
        pk_push(&pk, 0u);

        for (uint32_t i = 0; i < p->num_refs; ++i) {
            const struct avd_h264_ref_entry *re = &p->refs_dpb[i];
            const struct avd_h264_dpb_slot *rs = &p->dpb_slots[re->slot];
            uint32_t delta_poc = (uint32_t)(p->cur_poc - re->poc) & 0x1ffffu;
            pk_push(&pk, (((uint32_t)(p->num_refs - 1u) & 0xfu) << 28) |
                         (1u << 24) |
                         (re->is_long_term ? (1u << 17) : 0u) |
                         delta_poc);
            pk_push_comp(&pk, rs->comp_iova, p->comp->offsets, quirk_lsr);
        }
    }

    if (pps->scaling_matrix_present && !avd_h264_scaling_is_flat(pps, &pps->scaling))
        emit_scaling(&pk, pps);
    else
        pk_push(&pk, 0u);

    /* Segments 1..N: Slices. */
    uint32_t mb_w = sps->pic_width_in_mbs_minus1 + 1u;
    for (uint32_t s = 0; s < p->num_slices; ++s) {
        const struct avd_h264_slice_input *si = &p->slices[s];
        const struct avd_h264_slice_hdr *sl = si->hdr;
        const struct avd_h264_active_refs *ar = si->refs;
        bool b_slice = (sl->slice_type == AVD_H264_SLICE_B);
        bool col_intra = (b_slice && ar && ar->has_col && ar->col_is_intra);
        uint8_t bit_off = pps->entropy_coding_mode ? 0u : sl->slice_bit_off;

        if ((si->coded_iova >> 45) != 0u)
            return AVD_H264_ERR_OVER;

        pk_push(&pk, AVD_OP_CODED_DATA |
                     AVD_OP_CODED_DATA_BIT_OFF(bit_off) |
                     AVD_OP_CODED_DATA_ADDR((uint32_t)(si->coded_iova >> 32)));
        pk_push(&pk, (uint32_t)(si->coded_iova & 0xffffffffu));
        pk_push(&pk, si->coded_len);

        pk_push(&pk, AVD_OP_SL_LOC |
                     AVD_OP_SL_LOC_Y(sl->first_mb_in_slice / mb_w) |
                     AVD_OP_SL_LOC_X(sl->first_mb_in_slice % mb_w));

        int32_t qp = 26 + (int32_t)pps->pic_init_qp_minus26 + (int32_t)sl->slice_qp_delta;
        if (qp < 0) qp = 0;
        if (qp > 51) qp = 51;
        pk_push(&pk, AVD_OP_QP | AVD_OP_QP_VAL((uint32_t)qp));

        pk_push(&pk, AVD_OP_DBLK |
                     AVD_OP_DBLK_FLAG_FULL_EN(sl->disable_deblocking_filter_idc == 0u) |
                     AVD_OP_DBLK_FLAG_EN(sl->disable_deblocking_filter_idc != 1u) |
                     AVD_OP_DBLK_OFF1(sl->slice_beta_offset_div2) |
                     AVD_OP_DBLK_OFF0(sl->slice_alpha_c0_offset_div2));

        if (sl->slice_type == AVD_H264_SLICE_P || b_slice) {
            if (!ar)
                return AVD_H264_ERR_INVAL;
            for (uint32_t i = 0; i < ar->num_l0; ++i) {
                pk_push(&pk, AVD_OP_REF | AVD_OP_REF_LIST_IDX(0u) |
                             AVD_OP_REF_LOOP_IDX(i) |
                             AVD_OP_REF_DBP_IDX(ar->l0_hw_idx[i]));
            }
            if (b_slice) {
                for (uint32_t i = 0; i < ar->num_l1; ++i) {
                    pk_push(&pk, AVD_OP_REF | AVD_OP_REF_LIST_IDX(1u) |
                                 AVD_OP_REF_LOOP_IDX(i) |
                                 AVD_OP_REF_DBP_IDX(ar->l1_hw_idx[i]));
                }
            }
            emit_weights(&pk, pps, sl);
        }

        if (sl->first_mb_in_slice == 0u) {
            pk_push(&pk, AVD_OP_SL_DIM_START);
            pk_push(&pk, AVD_SL_DIM_END_Y(sps->pic_height_in_map_units_minus1) |
                         AVD_SL_DIM_END_X(sps->pic_width_in_mbs_minus1));
        }

        pk_push(&pk, AVD_OP_SL_REF |
                     AVD_OP_SL_REF_FLAG_CABAC(sl->cabac_init_idc == 1u) |
                     AVD_OP_SL_REF_FLAG0(col_intra) |
                     AVD_OP_SL_REF_FLAG1(sl->cabac_init_idc == 2u) |
                     AVD_OP_SL_REF_FLAG2(b_slice && !sl->direct_spatial_mv_pred) |
                     AVD_OP_SL_REF_NUM_L0(sl->num_ref_idx_l0_active_minus1) |
                     AVD_OP_SL_REF_NUM_L1(sl->num_ref_idx_l1_active_minus1) |
                     AVD_OP_SL_REF_SLICE_P(sl->slice_type == AVD_H264_SLICE_P) |
                     AVD_OP_SL_REF_SLICE_I(sl->slice_type == AVD_H264_SLICE_I) |
                     AVD_OP_SL_REF_SLICE_B(b_slice && !col_intra));

        if (b_slice && !col_intra)
            pk_pusha(&pk, si->col_mv_iova, quirk_lsr);

        bool is_last = (s == p->num_slices - 1u);
        pk_push(&pk, AVD_OP_EXEC | AVD_OP_EXEC_FIFO_IDX(0u) |
                     (is_last ? AVD_OP_EXEC_FLAG_END : 0u));
    }

    if (pk.overflow)
        return AVD_H264_ERR_OVER;

    *out_count = pk.count;
    return AVD_H264_OK;
}
