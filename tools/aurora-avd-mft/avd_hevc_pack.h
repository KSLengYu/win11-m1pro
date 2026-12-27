/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_hevc_pack.h - Apple AVD Rev4 HEVC (H.265) instruction-stream packer.
 */
#pragma once

#include "avd_hevc_dpb.h"

#ifdef __cplusplus
extern "C" {
#endif

struct avd_hevc_slice_input {
    const struct avd_hevc_slice_hdr *hdr;
    uint64_t nal_iova;  /* IOVA of raw slice NAL unit (starting at byte 0 of header) */
    uint32_t nal_len;   /* raw NAL unit byte length */
};

struct avd_hevc_tile_info {
    uint16_t col_width[AVD_HEVC_MAX_TILE_COLS];
    uint16_t row_height[AVD_HEVC_MAX_TILE_ROWS];
    uint32_t col_bd[AVD_HEVC_MAX_TILE_COLS + 1u];
    uint32_t row_bd[AVD_HEVC_MAX_TILE_ROWS + 1u];
    uint32_t pic_in_ctbs_w;
    uint32_t pic_in_ctbs_h;
    uint32_t max_col_ctbs;
    uint32_t max_row_ctbs;
    uint32_t max_cu_width;
    uint32_t *ctb_addr_rs_to_ts; /* optional for tiles_enabled */
    uint32_t *tile_ids;          /* optional for tiles_enabled */
};

struct avd_hevc_pack_params {
    const struct avd_hevc_sps *sps;
    const struct avd_hevc_pps *pps;
    const struct avd_hevc_scaling_matrix *scaling; /* effective scaling matrix */
    uint32_t quirks;      /* AVD_HEVC_QUIRK_* */
    int32_t  cur_poc;
    bool     is_idr;

    /* Current picture output & scratch IOVAs (256-byte aligned). */
    uint64_t y_iova;
    uint64_t uv_iova;
    uint32_t y_stride;
    uint64_t comp_iova;
    uint64_t mv_iova;

    uint64_t ip_above_iova;
    uint64_t mv_above_info_iova;
    uint64_t lf_above_iova;
    uint64_t lf_above_info_iova;
    uint64_t az_above_iova;
    uint64_t lf_left_iova;
    uint64_t lf_left_info_iova;
    uint64_t sw_left_iova;

    const struct avd_hevc_comp *comp;

    /* Active reference table & L0/L1 indices for this picture. */
    const struct avd_hevc_active_refs *refs;
    const struct avd_hevc_dpb_slot    *dpb_slots;

    /* Tile layout (may be computed internally if NULL). */
    const struct avd_hevc_tile_info *tile_info;

    /* Slices in picture (in decode order). */
    uint32_t num_slices;
    const struct avd_hevc_slice_input *slices;
};

void avd_hevc_fill_comp_420(uint32_t buf_w, uint32_t buf_h, uint32_t bit_depth,
                            struct avd_hevc_comp *out);
void avd_hevc_fill_comp_420_8bit(uint32_t buf_w, uint32_t buf_h,
                                 struct avd_hevc_comp *out);

uint32_t avd_hevc_mv_color_size(uint32_t buf_w, uint32_t buf_h);

void avd_hevc_calc_pic_layout_bd(uint32_t coded_w, uint32_t coded_h,
                                 uint32_t bit_depth,
                                 struct avd_hevc_pic_layout *out);
void avd_hevc_calc_pic_layout(uint32_t coded_w, uint32_t coded_h,
                              struct avd_hevc_pic_layout *out);

int avd_hevc_compute_tiles(const struct avd_hevc_sps *sps,
                           const struct avd_hevc_pps *pps,
                           struct avd_hevc_tile_info *out,
                           uint32_t *rs_to_ts_buf,
                           uint32_t *tile_ids_buf,
                           uint32_t buf_ctbs);

void avd_hevc_calc_scratch_layout(const struct avd_hevc_sps *sps,
                                  const struct avd_hevc_pps *pps,
                                  const struct avd_hevc_tile_info *ti,
                                  struct avd_hevc_scratch_layout *out);

/*
 * Pack a complete HEVC picture (leading EXEC + header + N tile/slice segments).
 * Returns AVD_HEVC_OK and writes word count + pp_kicks (>= 1).
 */
int avd_hevc_pack_picture(const struct avd_hevc_pack_params *p,
                          uint32_t *out_words, uint32_t max_words,
                          uint32_t *out_count, uint32_t *out_pp_kicks);

#ifdef __cplusplus
}
#endif
