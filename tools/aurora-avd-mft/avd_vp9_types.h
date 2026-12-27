/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_vp9_types.h - Shared types and hardware DMA layouts for AppleAvd VP9 decoding.
 *
 * Matches aurora-silicon/linux drivers/media/platform/apple/avd/avd-vp9.c (GPL-2.0).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AVD_VP9_OK          0
#define AVD_VP9_ERR_INVAL  -1
#define AVD_VP9_ERR_UNSUP  -2
#define AVD_VP9_ERR_NOSPC  -3
#define AVD_VP9_ERR_OVER   -4
#define AVD_VP9_ERR_NOTSUP -5

#define AVD_VP9_MAX_WIDTH             4096u
#define AVD_VP9_MAX_HEIGHT            4096u
#define AVD_VP9_NUM_REF_FRAMES        8u
#define AVD_VP9_REFS_PER_FRAME        3u
#define AVD_VP9_MAX_SLOTS             16u
#define AVD_VP9_MAX_TILE_ROWS_LOG2    2u
#define AVD_VP9_MAX_TILE_COLS_LOG2    4u
#define AVD_VP9_MAX_TILES             ((1u << AVD_VP9_MAX_TILE_ROWS_LOG2) * (1u << AVD_VP9_MAX_TILE_COLS_LOG2))
#define AVD_VP9_MAX_SUPERFRAME_FRAMES 8u
#define AVD_VP9_REF_SCALE_SHIFT       14u

#define AVD_VP9_QUIRK_LSR             (1u << 0)
#define AVD_VP9_QUIRK_NO_PIPE_STATE   (1u << 1)

/* Frame flags matching V4L2_VP9_FRAME_FLAG_* */
#define AVD_VP9_FRAME_FLAG_KEY_FRAME          (1u << 0)
#define AVD_VP9_FRAME_FLAG_SHOW_FRAME         (1u << 1)
#define AVD_VP9_FRAME_FLAG_ERROR_RESILIENT    (1u << 2)
#define AVD_VP9_FRAME_FLAG_INTRA_ONLY         (1u << 3)
#define AVD_VP9_FRAME_FLAG_ALLOW_HIGH_PREC_MV (1u << 4)
#define AVD_VP9_FRAME_FLAG_REFRESH_FRAME_CTX  (1u << 5)
#define AVD_VP9_FRAME_FLAG_PARALLEL_DEC_MODE  (1u << 6)
#define AVD_VP9_FRAME_FLAG_X_SUBSAMPLING      (1u << 7)
#define AVD_VP9_FRAME_FLAG_Y_SUBSAMPLING      (1u << 8)
#define AVD_VP9_FRAME_FLAG_COLOR_RANGE_FULL   (1u << 9)

/* Sign bias bits matching V4L2_VP9_SIGN_BIAS_* */
#define AVD_VP9_SIGN_BIAS_LAST    (1u << 0)
#define AVD_VP9_SIGN_BIAS_GOLDEN  (1u << 1)
#define AVD_VP9_SIGN_BIAS_ALT     (1u << 2)

/* Loop filter flags matching V4L2_VP9_LOOP_FILTER_FLAG_* */
#define AVD_VP9_LF_FLAG_DELTA_ENABLED (1u << 0)
#define AVD_VP9_LF_FLAG_DELTA_UPDATE  (1u << 1)

/* Segmentation flags matching V4L2_VP9_SEGMENTATION_FLAG_* */
#define AVD_VP9_SEG_FLAG_ENABLED             (1u << 0)
#define AVD_VP9_SEG_FLAG_UPDATE_MAP          (1u << 1)
#define AVD_VP9_SEG_FLAG_TEMPORAL_UPDATE     (1u << 2)
#define AVD_VP9_SEG_FLAG_UPDATE_DATA         (1u << 3)
#define AVD_VP9_SEG_FLAG_ABS_OR_DELTA_UPDATE (1u << 4)

/* Segment feature IDs matching V4L2_VP9_SEG_LVL_* */
#define AVD_VP9_SEG_LVL_ALT_Q     0u
#define AVD_VP9_SEG_LVL_ALT_L     1u
#define AVD_VP9_SEG_LVL_REF_FRAME 2u
#define AVD_VP9_SEG_LVL_SKIP      3u
#define AVD_VP9_SEG_LVL_MAX       4u

#define AVD_VP9_SEG_FEAT_BIT(feat) (1u << (feat))

/* Reset frame context modes matching V4L2_VP9_RESET_FRAME_CTX_* */
#define AVD_VP9_RESET_FRAME_CTX_NONE 0u
#define AVD_VP9_RESET_FRAME_CTX_SPEC 2u
#define AVD_VP9_RESET_FRAME_CTX_ALL  3u

/* Interpolation filter enum matching V4L2_VP9_INTERP_FILTER_* */
#define AVD_VP9_INTERP_EIGHTTAP        0u
#define AVD_VP9_INTERP_EIGHTTAP_SMOOTH 1u
#define AVD_VP9_INTERP_EIGHTTAP_SHARP  2u
#define AVD_VP9_INTERP_BILINEAR        3u
#define AVD_VP9_INTERP_SWITCHABLE      4u

/* Reference prediction mode matching V4L2_VP9_REFERENCE_MODE_* */
#define AVD_VP9_REF_MODE_SINGLE   0u
#define AVD_VP9_REF_MODE_COMPOUND 1u
#define AVD_VP9_REF_MODE_SELECT   2u

/* Transform mode matching V4L2_VP9_TX_MODE_* */
#define AVD_VP9_TX_ONLY_4X4    0u
#define AVD_VP9_TX_ALLOW_8X8   1u
#define AVD_VP9_TX_ALLOW_16X16 2u
#define AVD_VP9_TX_ALLOW_32X32 3u
#define AVD_VP9_TX_MODE_SELECT 4u

struct avd_vp9_mv_context {
    uint8_t joint[3];
    uint8_t sign[2];
    uint8_t classes[2][10];
    uint8_t class0_bit[2];
    uint8_t bits[2][10];
    uint8_t class0_fr[2][2][3];
    uint8_t fr[2][3];
    uint8_t class0_hp[2];
    uint8_t hp[2];
};

struct avd_vp9_frame_context {
    uint8_t tx8[2][1];
    uint8_t tx16[2][2];
    uint8_t tx32[2][3];
    uint8_t coef[4][2][2][6][6][3];
    uint8_t skip[3];
    uint8_t inter_mode[7][3];
    uint8_t interp_filter[4][2];
    uint8_t is_inter[4];
    uint8_t comp_mode[5];
    uint8_t single_ref[5][2];
    uint8_t comp_ref[5];
    uint8_t y_mode[4][9];
    uint8_t uv_mode[10][9];
    uint8_t partition[16][3];
    struct avd_vp9_mv_context mv;
};

/* Exact packed hardware DMA struct matching avd-vp9.c (1905 bytes). */
struct avd_vp9_seg_probs {
    uint8_t tree_probs[7];
    uint8_t pred_probs[3];
};

struct avd_vp9_probs {
    struct avd_vp9_seg_probs seg;
    uint8_t tx8[2][1];
    uint8_t tx16[2][2];
    uint8_t tx32[2][3];
    /* [4][2][2][k=6][(k == 0) ? 3 : 6][3] */
    uint8_t coef[1584];
    uint8_t skip[3];
    uint8_t inter_mode[7][3];
    uint8_t interp_filter[4][2];
    uint8_t is_inter[4];
    uint8_t comp_mode[5];
    uint8_t single_ref[5][2];
    uint8_t comp_ref[5];
    uint8_t y_mode[4][9];
    uint8_t uv_mode[10][9];
    uint8_t partition[16][3];
    uint8_t joint[3];
    struct avd_vp9_hw_mv_comp {
        uint8_t sign;
        uint8_t classes[10];
        uint8_t class0_bit;
        uint8_t bits[10];
    } mv_comp[2];
    struct avd_vp9_hw_mv_fr {
        uint8_t class0_fr[2][3];
        uint8_t fr[3];
    } mv_fr[2];
    struct avd_vp9_hw_mv_hp {
        uint8_t class0_hp;
        uint8_t hp;
    } mv_hp[2];
};

/* Exact hardware DMA symbol counts struct matching avd-vp9.c (12252 bytes). */
struct avd_vp9_frame_symbol_counts {
    uint32_t padding;
    uint32_t tx8p[2][2];
    uint32_t tx16p[2][3];
    uint32_t tx32p[2][4];
    uint32_t eob_0[528];
    uint32_t ref_cnt[2112];
    uint32_t skip[3][2];
    uint32_t mv_mode[7][4];
    uint32_t filter[4][3];
    uint32_t intra_inter[4][2];
    uint32_t comp[5][2];
    uint32_t single_ref[5][2][2];
    uint32_t comp_ref[5][2];
    uint32_t y_mode[4][10];
    uint32_t uv_mode[10][10];
    uint32_t partition[16][4];
    uint32_t mv_joint[4];
    struct avd_vp9_hw_mv_comp_cnt {
        uint32_t sign[2];
        uint32_t classes[11];
        uint32_t class0[2];
        uint32_t bits[10][2];
    } mv_comp[2];
    struct avd_vp9_hw_mv_fr_cnt {
        uint32_t class0_fr[2][4];
        uint32_t fr[4];
    } mv_fr[2];
    struct avd_vp9_hw_mv_hp_cnt {
        uint32_t class0_hp[2];
        uint32_t hp[2];
    } mv_hp[2];
};

#ifndef __cplusplus
_Static_assert(sizeof(struct avd_vp9_probs) == 1905, "avd_vp9_probs size must be 1905");
_Static_assert(sizeof(struct avd_vp9_frame_symbol_counts) == 12252, "avd_vp9_frame_symbol_counts size must be 12252");
#endif

struct avd_vp9_lf {
    uint8_t flags;
    uint8_t level;
    uint8_t sharpness;
    int8_t  ref_deltas[4];
    int8_t  mode_deltas[2];
};

struct avd_vp9_quant {
    uint8_t base_q_idx;
    int8_t  delta_q_y_dc;
    int8_t  delta_q_uv_dc;
    int8_t  delta_q_uv_ac;
};

struct avd_vp9_seg {
    uint8_t flags;
    uint8_t tree_probs[7];
    uint8_t pred_probs[3];
    uint8_t feature_enabled[8];
    int16_t feature_data[8][AVD_VP9_SEG_LVL_MAX];
};

struct avd_vp9_tile {
    uint32_t offset;
    uint32_t size;
};

struct avd_vp9_frame_hdr {
    uint8_t  profile;
    uint8_t  bit_depth;
    uint8_t  color_space;
    bool     show_existing_frame;
    uint8_t  frame_to_show_map_idx;

    uint32_t flags;
    uint8_t  refresh_frame_flags;
    uint8_t  ref_frame_idx[AVD_VP9_REFS_PER_FRAME];
    uint8_t  ref_frame_sign_bias;
    uint8_t  reset_frame_context;
    uint8_t  frame_context_idx;
    uint8_t  interpolation_filter;
    uint8_t  reference_mode;
    uint8_t  tx_mode;
    bool     lossless;
    bool     allow_comp_inter;

    uint32_t width;
    uint32_t height;
    uint32_t render_width;
    uint32_t render_height;

    struct avd_vp9_lf    lf;
    struct avd_vp9_quant quant;
    struct avd_vp9_seg   seg;

    uint8_t  tile_cols_log2;
    uint8_t  tile_rows_log2;
    uint32_t uncompressed_header_size;
    uint32_t compressed_header_size;

    uint32_t num_tiles;
    struct avd_vp9_tile tiles[AVD_VP9_MAX_TILES];
};

struct avd_vp9_comp {
    uint32_t offsets[4];
    uint32_t size;
};

struct avd_vp9_pic_layout {
    uint32_t coded_w;
    uint32_t coded_h;
    uint32_t buf_w;
    uint32_t buf_h;
    uint32_t y_stride;
    uint8_t  bit_depth; /* 8 (NV12) or 10 (P010) */
    uint32_t y_off;
    uint32_t uv_off;
    uint32_t comp_off;
    struct avd_vp9_comp comp;
    uint32_t total_bytes;
};

struct avd_vp9_scratch_layout {
    uint32_t probs_off;
    uint32_t counts_off;
    uint32_t color_off[2];
    uint32_t color_size;
    uint32_t seg_off;
    uint32_t seg_size;
    uint32_t ip_above_off;
    uint32_t lf_above_off;
    uint32_t lf_left_off;
    uint32_t lf_left_info_off;
    uint32_t az_left_off;
    uint32_t above_info_off;
    uint32_t total_bytes;
};

struct avd_vp9_dpb_slot {
    bool     in_use;
    uint32_t width;
    uint32_t height;
    struct avd_vp9_comp comp;
    uint64_t comp_iova;
    int64_t  pts;
    int64_t  dur;
    bool     is_keyframe;
};

struct avd_vp9_dpb {
    struct avd_vp9_dpb_slot slots[AVD_VP9_MAX_SLOTS];
    int ref_map[AVD_VP9_NUM_REF_FRAMES];
};

struct avd_vp9_frame_out {
    const uint8_t *y_ptr;
    const uint8_t *uv_ptr;
    uint32_t       y_stride;
    uint8_t        bit_depth;
    uint32_t       disp_w;
    uint32_t       disp_h;
    uint32_t       coded_w;
    uint32_t       coded_h;
    int64_t        pts;
    int64_t        dur;
    bool           is_keyframe;
    bool           from_existing;
    uint32_t       elapsed_us;
};

#ifdef __cplusplus
}
#endif
