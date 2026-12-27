/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_vp9_pack.c - Apple AVD Rev4 VP9 instruction-stream packer.
 *
 * Ported from aurora-silicon/linux drivers/media/platform/apple/avd/
 * (avd-vp9.c, avd-inst.h, avd-backend-open.c; GPL-2.0).
 */

#include "avd_vp9_pack.h"
#include "avd_vp9_bitstream.h"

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

#define AVD_OP_CODED_DATA             (0x2d8u << 20)
#define AVD_OP_CODED_DATA_ADDR(v)     ((uint32_t)(v) & 0x1fffu)

#define AVD_OP_SL_DIM_START           (0x2au << 24)
#define AVD_OP_SL_DIM_START_X(v)      ((uint32_t)(v) & 0xfffu)
#define AVD_OP_SL_DIM_START_Y(v)      (((uint32_t)(v) & 0xfffu) << 12)

#define AVD_SL_DIM_END_X(v)           ((uint32_t)(v) & 0xfffu)
#define AVD_SL_DIM_END_Y(v)           (((uint32_t)(v) & 0xfffu) << 12)
#define AVD_SL_DIM_END_COL(v)         (((uint32_t)(v) & 0xfu) << 24)

#define AVD_HDR_CODEC_MODE(v)         (((uint32_t)(v) & 0x1fu) << 24)
#define AVD_CODEC_VP9                 2u
#define AVD_HDR_WIDTH(v)              ((uint32_t)(v) & 0xffffu)
#define AVD_HDR_HEIGHT(v)             (((uint32_t)(v) & 0xffffu) << 16)
#define AVD_HDR_FEAT_VP9              (1u << 17)
#define AVD_REF_FLAG_CONST            (1u << 24)

#define AVD_HDR_COMMON_FLAG0(v)       ((v) ? 1u : 0u)
#define AVD_HDR_COMMON_LUMA_TBS(v)    (((uint32_t)(v) & 0x3u) << 7)
#define AVD_HDR_COMMON_LUMA_CBS(v)    (((uint32_t)(v) & 0x3u) << 11)
#define AVD_HDR_COMMON_BIT_DEPTH_L(v) (((uint32_t)(v) & 0xfu) << 15)
#define AVD_HDR_COMMON_BIT_DEPTH_C(v) (((uint32_t)(v) & 0x1fu) << 19)
#define AVD_HDR_COMMON_CHROMA_FMT(v)  (((uint32_t)(v) & 0x7u) << 24)

/* VP9-specific header words (explicitly masked to handle signed deltas). */
#define VP9_Q_IDX(v)                  (((uint32_t)(v) & 0x1ffffu) << 15)
#define VP9_Q_DC_Y(v)                 (((uint32_t)(v) & 0x1fu) << 10)
#define VP9_Q_DC_UV(v)                (((uint32_t)(v) & 0x1fu) << 5)
#define VP9_Q_AC_UV(v)                ((uint32_t)(v) & 0x1fu)

#define VP9_LF_SHARPNESS(v)           (((uint32_t)(v) & 0xfu) << 28)
#define VP9_LF_REF0(v)                (((uint32_t)(v) & 0x7fu) << 21)
#define VP9_LF_REF1(v)                (((uint32_t)(v) & 0x7fu) << 14)
#define VP9_LF_REF2(v)                (((uint32_t)(v) & 0x7fu) << 7)
#define VP9_LF_REF3(v)                ((uint32_t)(v) & 0x7fu)

#define VP9_LF_LV(v)                  (((uint32_t)(v) & 0x3ffffu) << 14)
#define VP9_LF_MODE0(v)               (((uint32_t)(v) & 0x7fu) << 7)
#define VP9_LF_MODE1(v)               ((uint32_t)(v) & 0x7fu)

#define VP9_FEAT_LVL_ALT_Q_EN(v)      ((v) ? (1u << 21) : 0u)
#define VP9_FEAT_LVL_ALT_Q(v)         (((uint32_t)(v) & 0x1ffu) << 12)
#define VP9_FEAT_LVL_ALT_L_EN(v)      ((v) ? (1u << 11) : 0u)
#define VP9_FEAT_LVL_ALT_L(v)         (((uint32_t)(v) & 0x7fu) << 4)
#define VP9_FEAT_LVL_REF_FRAME_EN(v)  ((v) ? (1u << 3) : 0u)
#define VP9_FEAT_LVL_REF_FRAME(v)     (((uint32_t)(v) & 0x3u) << 1)
#define VP9_FEAT_LVL_SKIP_EN(v)       ((v) ? 1u : 0u)

#define VP9_REF_SEL_LAST(v)           ((uint32_t)(v) & 0x7u)
#define VP9_REF_BIAS_LAST(v)          ((v) ? (1u << 3) : 0u)
#define VP9_REF_SEL_GOLDEN(v)         (((uint32_t)(v) & 0x7u) << 4)
#define VP9_REF_BIAS_GOLDEN(v)        ((v) ? (1u << 7) : 0u)
#define VP9_REF_SEL_ALT(v)            (((uint32_t)(v) & 0x7u) << 8)
#define VP9_REF_BIAS_ALT(v)           ((v) ? (1u << 11) : 0u)
#define VP9_REFERENCE_MODE(v)         (((uint32_t)(v) & 0x3u) << 12)
#define VP9_PARALLEL_DEC(v)           ((v) ? (1u << 14) : 0u)
#define VP9_REFRESH_CTX(v)            ((v) ? (1u << 15) : 0u)
#define VP9_INTERP_FILTER(v)          (((uint32_t)(v) & 0x7u) << 16)
#define VP9_HIGH_PREC_MV(v)           ((v) ? (1u << 19) : 0u)
#define VP9_ERR_RES(v)                ((v) ? (1u << 20) : 0u)
#define VP9_HAS_REF(v)                ((v) ? (1u << 21) : 0u)
#define VP9_SEG_ABS(v)                ((v) ? (1u << 22) : 0u)
#define VP9_SEG_UDATA_TEMP(v)         ((v) ? (1u << 23) : 0u)
#define VP9_SEG_UPDATE_MAP(v)         ((v) ? (1u << 24) : 0u)
#define VP9_SEG_ENABLED(v)            ((v) ? (1u << 25) : 0u)
#define VP9_SEG_RESET(v)              ((v) ? (1u << 26) : 0u)

#define VP9_LAST_FRAME                1u
#define VP9_GOLDEN_FRAME              2u
#define VP9_ALTREF_FRAME              3u
#define VP9_MAX_TILE_COLS             (1u << AVD_VP9_MAX_TILE_COLS_LOG2)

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

static uint32_t div_round_up(uint32_t n, uint32_t d)
{
    return (n + d - 1u) / d;
}

static void calc_tile_meta(uint32_t w, uint32_t h, uint32_t bpb,
                           uint32_t tile_dim, uint32_t meta_hdr_bytes,
                           uint32_t *tile, uint32_t *meta)
{
    uint32_t tw = div_round_up(w, tile_dim);
    uint32_t th = div_round_up(h, tile_dim);
    uint32_t tb = tile_dim * tile_dim * ((bpb + 7u) / 8u);
    *tile = align_up(tw * th * tb, 16u);
    uint32_t mw = roundup_pow2(tw);
    uint32_t mh = roundup_pow2(th);
    *meta = align_up(mw * mh * meta_hdr_bytes, 16u);
}

void avd_vp9_fill_comp_420(uint32_t buf_w, uint32_t buf_h, uint32_t bit_depth,
                           struct avd_vp9_comp *out)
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

void avd_vp9_fill_comp_420_8bit(uint32_t buf_w, uint32_t buf_h, struct avd_vp9_comp *out)
{
    avd_vp9_fill_comp_420(buf_w, buf_h, 8u, out);
}

void avd_vp9_calc_pic_layout_bd(uint32_t coded_w, uint32_t coded_h, uint32_t bit_depth,
                                struct avd_vp9_pic_layout *out)
{
    uint32_t bd = (bit_depth > 8u) ? 10u : 8u;
    uint32_t bps = (bd > 8u) ? 2u : 1u;
    memset(out, 0, sizeof(*out));
    out->coded_w = coded_w;
    out->coded_h = coded_h;
    out->bit_depth = (uint8_t)bd;
    uint32_t bw = align_up(coded_w, 64u);
    uint32_t bh = align_up(coded_h, 16u);
    out->buf_w = (bw < 64u) ? 64u : bw;
    out->buf_h = (bh < 64u) ? 64u : bh;
    out->y_stride = out->buf_w * bps;
    out->y_off = 0u;
    out->uv_off = align_up(out->y_stride * out->buf_h, 256u);
    out->comp_off = align_up(out->uv_off + out->y_stride * (out->buf_h / 2u), 256u);
    avd_vp9_fill_comp_420(out->buf_w, out->buf_h, bd, &out->comp);
    out->total_bytes = align_up(out->comp_off + out->comp.size, 16384u);
}

void avd_vp9_calc_pic_layout(uint32_t coded_w, uint32_t coded_h, struct avd_vp9_pic_layout *out)
{
    avd_vp9_calc_pic_layout_bd(coded_w, coded_h, 8u, out);
}

uint32_t avd_vp9_seg_map_size(uint32_t width, uint32_t height)
{
    return div_round_up(width, 64u) * div_round_up(height, 64u) * 24u;
}

void avd_vp9_calc_scratch_layout(uint32_t max_w, uint32_t max_h, uint32_t bit_depth,
                                 struct avd_vp9_scratch_layout *out)
{
    memset(out, 0, sizeof(*out));
    uint32_t w = align_up(max_w, 64u);
    uint32_t h = align_up(max_h, 16u);
    if (w < 64u) w = 64u;
    if (h < 64u) h = 64u;
    if (bit_depth != 10u) bit_depth = 8u;

    uint32_t cur = 0u;
    out->probs_off = cur;
    cur = align_up(cur + (uint32_t)sizeof(struct avd_vp9_probs), 256u);

    out->counts_off = cur;
    cur = align_up(cur + (uint32_t)sizeof(struct avd_vp9_frame_symbol_counts), 256u);

    out->color_size = div_round_up(w, 16u) * div_round_up(h, 64u) * 144u;
    out->color_off[0] = cur;
    cur = align_up(cur + out->color_size, 256u);
    out->color_off[1] = cur;
    cur = align_up(cur + out->color_size, 256u);

    out->seg_size = avd_vp9_seg_map_size(w, h);
    out->seg_off = cur;
    cur = align_up(cur + out->seg_size, 256u);

    uint32_t ip_above_sz = div_round_up(w, 16u) * 4u * bit_depth + (VP9_MAX_TILE_COLS - 1u) * 128u;
    out->ip_above_off = cur;
    cur = align_up(cur + ip_above_sz, 256u);

    uint32_t lf_above_sz = div_round_up(w, 8u) * 16u * bit_depth;
    out->lf_above_off = cur;
    cur = align_up(cur + lf_above_sz, 256u);

    uint32_t lf_left_sz = div_round_up(h, 8u) * 16u * bit_depth;
    out->lf_left_off = cur;
    cur = align_up(cur + lf_left_sz, 256u);

    uint32_t lf_left_info_sz = div_round_up(h, 64u) * 16u;
    out->lf_left_info_off = cur;
    cur = align_up(cur + lf_left_info_sz, 256u);

    uint32_t az_left_sz = bit_depth * 36u * div_round_up(h, 8u) +
                          bit_depth * 18u * div_round_up(h, 16u);
    out->az_left_off = cur;
    cur = align_up(cur + az_left_sz, 256u);

    uint32_t above_info_sz = div_round_up(w, 64u) * 288u + (VP9_MAX_TILE_COLS - 1u) * 128u;
    out->above_info_off = cur;
    cur = align_up(cur + above_info_sz, 256u);

    out->total_bytes = align_up(cur, 16384u);
}

bool avd_vp9_uses_prev_mv(const struct avd_vp9_frame_hdr *hdr,
                          const struct avd_vp9_last_info *last)
{
    if (!hdr || !last || !last->valid)
        return false;
    if (hdr->flags & (AVD_VP9_FRAME_FLAG_ERROR_RESILIENT |
                      AVD_VP9_FRAME_FLAG_KEY_FRAME |
                      AVD_VP9_FRAME_FLAG_INTRA_ONLY))
        return false;
    if (!(last->flags & AVD_VP9_FRAME_FLAG_SHOW_FRAME))
        return false;
    if (last->flags & (AVD_VP9_FRAME_FLAG_KEY_FRAME |
                       AVD_VP9_FRAME_FLAG_INTRA_ONLY))
        return false;
    return last->width == hdr->width && last->height == hdr->height;
}

void avd_vp9_fill_probs_dma(struct avd_vp9_probs *avd_probs,
                            const struct avd_vp9_frame_hdr *hdr,
                            const struct avd_vp9_frame_context *probs)
{
    memset(avd_probs, 0, sizeof(*avd_probs));

    bool intra_only = (hdr->flags & (AVD_VP9_FRAME_FLAG_KEY_FRAME |
                                     AVD_VP9_FRAME_FLAG_INTRA_ONLY)) != 0u;

    memcpy(avd_probs->seg.tree_probs, hdr->seg.tree_probs, sizeof(avd_probs->seg.tree_probs));
    memcpy(avd_probs->seg.pred_probs, hdr->seg.pred_probs, sizeof(avd_probs->seg.pred_probs));

    memcpy(avd_probs->tx8, probs->tx8, sizeof(avd_probs->tx8));
    memcpy(avd_probs->tx16, probs->tx16, sizeof(avd_probs->tx16));
    memcpy(avd_probs->tx32, probs->tx32, sizeof(avd_probs->tx32));
    memcpy(avd_probs->skip, probs->skip, sizeof(avd_probs->skip));
    memcpy(avd_probs->inter_mode, probs->inter_mode, sizeof(avd_probs->inter_mode));
    memcpy(avd_probs->interp_filter, probs->interp_filter, sizeof(avd_probs->interp_filter));
    memcpy(avd_probs->is_inter, probs->is_inter, sizeof(avd_probs->is_inter));
    memcpy(avd_probs->comp_mode, probs->comp_mode, sizeof(avd_probs->comp_mode));
    memcpy(avd_probs->single_ref, probs->single_ref, sizeof(avd_probs->single_ref));
    memcpy(avd_probs->comp_ref, probs->comp_ref, sizeof(avd_probs->comp_ref));
    memcpy(avd_probs->y_mode, probs->y_mode, sizeof(avd_probs->y_mode));

    /* AVD hardware requires kf tables for partition and uv_mode on intra-only/key frames. */
    memcpy(avd_probs->partition,
           intra_only ? avd_vp9_kf_partition_probs : probs->partition,
           sizeof(avd_probs->partition));
    memcpy(avd_probs->uv_mode,
           intra_only ? avd_vp9_kf_uv_mode_prob : probs->uv_mode,
           sizeof(avd_probs->uv_mode));

    memcpy(avd_probs->joint, probs->mv.joint, sizeof(avd_probs->joint));
    for (int i = 0; i < 2; ++i) {
        avd_probs->mv_comp[i].sign = probs->mv.sign[i];
        memcpy(avd_probs->mv_comp[i].classes, probs->mv.classes[i],
               sizeof(avd_probs->mv_comp[i].classes));
        avd_probs->mv_comp[i].class0_bit = probs->mv.class0_bit[i];
        memcpy(avd_probs->mv_comp[i].bits, probs->mv.bits[i],
               sizeof(avd_probs->mv_comp[i].bits));
        memcpy(avd_probs->mv_fr[i].class0_fr, probs->mv.class0_fr[i],
               sizeof(avd_probs->mv_fr[i].class0_fr));
        memcpy(avd_probs->mv_fr[i].fr, probs->mv.fr[i],
               sizeof(avd_probs->mv_fr[i].fr));
        avd_probs->mv_hp[i].class0_hp = probs->mv.class0_hp[i];
        avd_probs->mv_hp[i].hp = probs->mv.hp[i];
    }

    int count = 0;
    for (int t = 0; t < 4; ++t) {
        for (int i = 0; i < 2; ++i) {
            for (int j = 0; j < 2; ++j) {
                for (int k = 0; k < 6; ++k) {
                    int max_l = (k == 0) ? 3 : 6;
                    for (int l = 0; l < max_l; ++l) {
                        for (int n = 0; n < 3; ++n)
                            avd_probs->coef[count++] = probs->coef[t][i][j][k][l][n];
                    }
                }
            }
        }
    }
}

struct vp9_packer {
    uint32_t *words;
    uint32_t  count;
    uint32_t  max;
    bool      overflow;
};

static void pk_push(struct vp9_packer *pk, uint32_t w)
{
    if (pk->count >= pk->max) {
        pk->overflow = true;
        return;
    }
    pk->words[pk->count++] = w;
}

static bool addr_fits_bits(uint64_t addr, uint32_t bits)
{
    return bits >= 64u || (addr >> bits) == 0ULL;
}

static void pk_pusha(struct vp9_packer *pk, uint64_t addr, bool lsr)
{
    if (lsr) {
        if (!addr_fits_bits(addr, 40u)) {
            pk->overflow = true;
            return;
        }
        pk_push(pk, (uint32_t)((addr >> 8) & 0xffffffffu));
    } else {
        pk_push(pk, (uint32_t)(addr & 0xffffffffu));
        pk_push(pk, (uint32_t)(addr >> 32));
    }
}

static void pk_push_comp(struct vp9_packer *pk, uint64_t addr, const uint32_t offsets[4], bool lsr)
{
    if (lsr) {
        for (int i = 0; i < 4; ++i) {
            uint64_t plane = addr + offsets[i];
            if (plane < addr || !addr_fits_bits(plane, 39u)) {
                pk->overflow = true;
                return;
            }
            pk_push(pk, (uint32_t)((plane >> 7) & 0xffffffffu));
        }
    } else {
        for (int i = 0; i < 4; ++i) {
            uint64_t plane = addr + offsets[i];
            if (plane < addr) {
                pk->overflow = true;
                return;
            }
            pk_pusha(pk, plane, false);
        }
    }
}

static void pk_push_coded(struct vp9_packer *pk, uint64_t addr)
{
    if (!addr_fits_bits(addr, 45u)) {
        pk->overflow = true;
        return;
    }
    pk_push(pk, AVD_OP_CODED_DATA | AVD_OP_CODED_DATA_ADDR((uint32_t)(addr >> 32)));
    pk_push(pk, (uint32_t)(addr & 0xffffffffu));
}

static uint32_t make_flags1(const struct avd_vp9_pack_params *p)
{
    const struct avd_vp9_frame_hdr *hdr = p->hdr;
    const struct avd_vp9_last_info *last = p->last;
    bool intra_only = (hdr->flags & (AVD_VP9_FRAME_FLAG_KEY_FRAME |
                                     AVD_VP9_FRAME_FLAG_INTRA_ONLY)) != 0u;

    const void *r_last = NULL;
    const void *r_golden = NULL;
    const void *r_alt = NULL;
    if (!intra_only) {
        r_last = p->refs[0];
        r_golden = p->refs[1];
        r_alt = p->refs[2];
    }

    uint32_t flags = VP9_REF_SEL_LAST(VP9_LAST_FRAME);
    flags |= VP9_REF_BIAS_LAST(hdr->ref_frame_sign_bias & AVD_VP9_SIGN_BIAS_LAST);
    flags |= VP9_REF_SEL_GOLDEN((r_golden == r_last) ? VP9_LAST_FRAME : VP9_GOLDEN_FRAME);
    flags |= VP9_REF_BIAS_GOLDEN(hdr->ref_frame_sign_bias & AVD_VP9_SIGN_BIAS_GOLDEN);
    flags |= VP9_REF_SEL_ALT((r_alt == r_last) ? VP9_LAST_FRAME :
                             (r_alt == r_golden) ? VP9_GOLDEN_FRAME : VP9_ALTREF_FRAME);
    flags |= VP9_REF_BIAS_ALT(hdr->ref_frame_sign_bias & AVD_VP9_SIGN_BIAS_ALT);

    flags |= VP9_REFERENCE_MODE(hdr->reference_mode);
    flags |= VP9_PARALLEL_DEC(hdr->flags & AVD_VP9_FRAME_FLAG_PARALLEL_DEC_MODE);
    flags |= VP9_REFRESH_CTX(hdr->flags & AVD_VP9_FRAME_FLAG_REFRESH_FRAME_CTX);
    flags |= VP9_INTERP_FILTER(hdr->interpolation_filter);
    flags |= VP9_HIGH_PREC_MV(hdr->flags & AVD_VP9_FRAME_FLAG_ALLOW_HIGH_PREC_MV);
    flags |= VP9_ERR_RES(hdr->flags & AVD_VP9_FRAME_FLAG_ERROR_RESILIENT);

    flags |= VP9_SEG_ABS(hdr->seg.flags & AVD_VP9_SEG_FLAG_ABS_OR_DELTA_UPDATE);
    flags |= VP9_SEG_UDATA_TEMP((hdr->seg.flags & AVD_VP9_SEG_FLAG_UPDATE_DATA) &&
                                (hdr->seg.flags & AVD_VP9_SEG_FLAG_TEMPORAL_UPDATE));
    flags |= VP9_SEG_UPDATE_MAP(hdr->seg.flags & AVD_VP9_SEG_FLAG_UPDATE_MAP);
    flags |= VP9_SEG_ENABLED(hdr->seg.flags & AVD_VP9_SEG_FLAG_ENABLED);

    flags |= VP9_HAS_REF(avd_vp9_uses_prev_mv(hdr, last));

    const uint32_t past_indep_mask = AVD_VP9_FRAME_FLAG_KEY_FRAME |
                                     AVD_VP9_FRAME_FLAG_INTRA_ONLY |
                                     AVD_VP9_FRAME_FLAG_ERROR_RESILIENT;
    bool seg_reset = ((hdr->seg.flags & AVD_VP9_SEG_FLAG_ENABLED) != 0u) &&
                     (((hdr->flags & past_indep_mask) != 0u) ||
                      p->seg_reset ||
                      (last && last->valid &&
                       ((last->seg_flags & AVD_VP9_SEG_FLAG_ENABLED) == 0u) &&
                       ((last->flags & past_indep_mask) != 0u)));
    flags |= VP9_SEG_RESET(seg_reset);

    return flags;
}

static uint32_t seg_features(const struct avd_vp9_seg *seg, uint32_t segid)
{
    if ((seg->flags & AVD_VP9_SEG_FLAG_ENABLED) == 0u)
        return 0u;

    uint32_t v = 0u;
    v |= VP9_FEAT_LVL_ALT_Q_EN(avd_vp9_seg_feat_enabled(seg, AVD_VP9_SEG_LVL_ALT_Q, segid));
    v |= VP9_FEAT_LVL_ALT_Q(seg->feature_data[segid][AVD_VP9_SEG_LVL_ALT_Q]);
    v |= VP9_FEAT_LVL_ALT_L_EN(avd_vp9_seg_feat_enabled(seg, AVD_VP9_SEG_LVL_ALT_L, segid));
    v |= VP9_FEAT_LVL_ALT_L(seg->feature_data[segid][AVD_VP9_SEG_LVL_ALT_L]);
    v |= VP9_FEAT_LVL_REF_FRAME_EN(avd_vp9_seg_feat_enabled(seg, AVD_VP9_SEG_LVL_REF_FRAME, segid));
    v |= VP9_FEAT_LVL_REF_FRAME(seg->feature_data[segid][AVD_VP9_SEG_LVL_REF_FRAME]);
    v |= VP9_FEAT_LVL_SKIP_EN(avd_vp9_seg_feat_enabled(seg, AVD_VP9_SEG_LVL_SKIP, segid));
    return v;
}

int avd_vp9_pack_picture(const struct avd_vp9_pack_params *p,
                         uint32_t *out_words, uint32_t max_words,
                         uint32_t *out_count, uint32_t *out_pp_kicks)
{
    if (!p || !p->hdr || !p->comp || !out_words || !out_count || !out_pp_kicks)
        return AVD_VP9_ERR_INVAL;

    const struct avd_vp9_frame_hdr *hdr = p->hdr;
    if (hdr->width == 0u || hdr->height == 0u || hdr->num_tiles == 0u ||
        hdr->num_tiles > AVD_VP9_MAX_TILES)
        return AVD_VP9_ERR_INVAL;

    bool lsr = (p->quirks & AVD_VP9_QUIRK_LSR) != 0u;
    bool no_pipe_state = (p->quirks & AVD_VP9_QUIRK_NO_PIPE_STATE) != 0u;
    bool intra_only = (hdr->flags & (AVD_VP9_FRAME_FLAG_KEY_FRAME |
                                     AVD_VP9_FRAME_FLAG_INTRA_ONLY)) != 0u;

    uint32_t num_rows = 1u << hdr->tile_rows_log2;
    uint32_t num_cols = 1u << hdr->tile_cols_log2;
    if (num_rows * num_cols != hdr->num_tiles)
        return AVD_VP9_ERR_INVAL;

    if (!intra_only) {
        for (uint32_t i = 0; i < AVD_VP9_REFS_PER_FRAME; ++i) {
            if (!p->refs[i] || p->refs[i]->width == 0u || p->refs[i]->height == 0u)
                return AVD_VP9_ERR_INVAL;
        }
    }

    struct vp9_packer pk = {
        .words = out_words,
        .count = 0u,
        .max = max_words,
        .overflow = false,
    };

    /* Leading AVD_OP_EXEC (START_REV4 | FIFO_IDX(0)) matching avd_open_build_program(). */
    pk_push(&pk, AVD_OP_EXEC | AVD_OP_EXEC_FLAG_START_REV4 | AVD_OP_EXEC_FIFO_IDX(0u));

    /* Segment 0: header (matching avd-vp9.c:set_header). */
    pk_push(&pk, AVD_OP_HDR | AVD_OP_HDR_FLAG_DECOMP |
                 (intra_only ? AVD_OP_HDR_FLAG_INTRA : 0u) |
                 AVD_OP_HDR_CONST |
                 (no_pipe_state ? 0u : AVD_OP_HDR_FLAG_PIPE_STATE));
    pk_push(&pk, AVD_HDR_CODEC_MODE(AVD_CODEC_VP9));

    uint32_t dims = AVD_HDR_HEIGHT(hdr->height - 1u) | AVD_HDR_WIDTH(hdr->width - 1u);
    pk_push(&pk, dims);
    pk_push(&pk, 0u);
    pk_push(&pk, dims);

    uint32_t tx_tbs = (hdr->tx_mode < 3u) ? hdr->tx_mode : 3u;
    pk_push(&pk, AVD_HDR_COMMON_CHROMA_FMT(1u) |
                 AVD_HDR_COMMON_BIT_DEPTH_C(hdr->profile) |
                 AVD_HDR_COMMON_BIT_DEPTH_L(hdr->bit_depth - 8u) |
                 AVD_HDR_COMMON_LUMA_CBS(3u) |
                 AVD_HDR_COMMON_LUMA_TBS(tx_tbs) |
                 AVD_HDR_COMMON_FLAG0(hdr->tx_mode == AVD_VP9_TX_MODE_SELECT));

    pk_push(&pk, make_flags1(p));
    for (uint32_t i = 0; i < 8u; ++i)
        pk_push(&pk, seg_features(&hdr->seg, i));

    pk_push(&pk, AVD_HDR_FEAT_VP9);
    pk_push(&pk, 0u);
    pk_push(&pk, 0u);

    uint64_t prev_mv_color = avd_vp9_uses_prev_mv(hdr, p->last)
                                 ? p->last->color_iova
                                 : p->cur_color_iova;

    pk_pusha(&pk, p->counts_iova, lsr);
    pk_pusha(&pk, p->probs_iova, lsr);
    pk_pusha(&pk, p->above_info_iova, lsr);
    pk_pusha(&pk, p->seg_iova, lsr);
    pk_pusha(&pk, p->seg_iova, lsr);
    pk_pusha(&pk, p->cur_color_iova, lsr);
    pk_pusha(&pk, prev_mv_color, lsr);

    pk_push(&pk, VP9_Q_IDX(hdr->quant.base_q_idx) |
                 VP9_Q_DC_Y(hdr->quant.delta_q_y_dc) |
                 VP9_Q_DC_UV(hdr->quant.delta_q_uv_dc) |
                 VP9_Q_AC_UV(hdr->quant.delta_q_uv_ac));

    bool lf_delta_en = (hdr->lf.flags & AVD_VP9_LF_FLAG_DELTA_ENABLED) != 0u;
    pk_push(&pk, VP9_LF_SHARPNESS(hdr->lf.sharpness) |
                 (lf_delta_en ? (VP9_LF_REF0(hdr->lf.ref_deltas[0]) |
                                 VP9_LF_REF1(hdr->lf.ref_deltas[1]) |
                                 VP9_LF_REF2(hdr->lf.ref_deltas[2]) |
                                 VP9_LF_REF3(hdr->lf.ref_deltas[3])) : 0u));
    pk_push(&pk, VP9_LF_LV(hdr->lf.level) |
                 (lf_delta_en ? (VP9_LF_MODE0(hdr->lf.mode_deltas[0]) |
                                 VP9_LF_MODE1(hdr->lf.mode_deltas[1])) : 0u));

    pk_push(&pk, 0u);
    pk_push(&pk, 0u);

    pk_pusha(&pk, p->ip_above_iova, lsr);
    pk_pusha(&pk, p->lf_above_iova, lsr);
    pk_pusha(&pk, 0ULL, lsr);
    pk_pusha(&pk, p->lf_left_iova, lsr);
    pk_pusha(&pk, p->lf_left_info_iova, lsr);
    pk_pusha(&pk, p->az_left_iova, lsr);

    pk_push(&pk, 0u);
    pk_push_comp(&pk, p->comp_iova, p->comp->offsets, lsr);
    pk_pusha(&pk, 0ULL, lsr); /* packed_fmt_scratch */

    uint32_t bpl_hdr = lsr ? (p->y_stride >> 4) : p->y_stride;
    pk_pusha(&pk, p->y_iova, lsr);
    pk_push(&pk, bpl_hdr);
    pk_pusha(&pk, p->uv_iova, lsr);
    pk_push(&pk, bpl_hdr);
    pk_push(&pk, 0u);
    pk_push(&pk, dims);

    if (!intra_only) {
        pk_push(&pk, 0u);
        pk_push(&pk, 0u);
        pk_push(&pk, 0u);
        for (uint32_t i = 0; i < AVD_VP9_REFS_PER_FRAME; ++i) {
            const struct avd_vp9_dpb_slot *rb = p->refs[i];
            pk_push(&pk, AVD_REF_FLAG_CONST);
            pk_push(&pk, AVD_HDR_HEIGHT(rb->height - 1u) | AVD_HDR_WIDTH(rb->width - 1u));
            uint32_t xscale = (rb->width << AVD_VP9_REF_SCALE_SHIFT) / hdr->width;
            uint32_t yscale = (rb->height << AVD_VP9_REF_SCALE_SHIFT) / hdr->height;
            pk_push(&pk, AVD_HDR_HEIGHT(yscale) | AVD_HDR_WIDTH(xscale));
            pk_push_comp(&pk, rb->comp_iova, rb->comp.offsets, lsr);
        }
    }

    /* Tile segments (1..num_tiles), each terminated by AVD_OP_EXEC. */
    uint32_t sb_64_cols = (((hdr->width + 7u) >> 3) + 7u) >> 3;
    uint32_t sb_64_rows = (((hdr->height + 7u) >> 3) + 7u) >> 3;
    uint32_t tile_idx = 0u;
    for (uint32_t row = 0; row < num_rows; ++row) {
        for (uint32_t col = 0; col < num_cols; ++col) {
            const struct avd_vp9_tile *t = &hdr->tiles[tile_idx++];
            pk_push_coded(&pk, p->coded_iova + t->offset);
            pk_push(&pk, t->size);
            pk_push(&pk, AVD_OP_SL_DIM_START |
                         AVD_OP_SL_DIM_START_Y((row * sb_64_rows) / num_rows) |
                         AVD_OP_SL_DIM_START_X((col * sb_64_cols) / num_cols));
            pk_push(&pk, AVD_SL_DIM_END_COL(col) |
                         AVD_SL_DIM_END_Y(((row + 1u) * sb_64_rows) / num_rows - 1u) |
                         AVD_SL_DIM_END_X(((col + 1u) * sb_64_cols) / num_cols - 1u));
            bool is_last = (tile_idx == hdr->num_tiles);
            pk_push(&pk, AVD_OP_EXEC | AVD_OP_EXEC_FIFO_IDX(0u) |
                         (is_last ? AVD_OP_EXEC_FLAG_END : 0u));
        }
    }

    if (pk.overflow)
        return AVD_VP9_ERR_OVER;

    *out_count = pk.count;
    *out_pp_kicks = hdr->num_tiles;
    return AVD_VP9_OK;
}
