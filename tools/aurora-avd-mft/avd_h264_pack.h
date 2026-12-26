/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_h264_pack.h - Apple AVD Rev4 H.264 instruction-stream packer.
 */
#pragma once

#include "avd_h264_dpb.h"

#ifdef __cplusplus
extern "C" {
#endif

struct avd_h264_slice_input {
    const struct avd_h264_slice_hdr *hdr;
    const struct avd_h264_active_refs *refs;
    uint64_t coded_iova;  /* bitstream slice data IOVA (after slice header) */
    uint32_t coded_len;   /* bytes of slice data */
    uint64_t col_mv_iova; /* colocated MV IOVA when B-slice && !col_intra */
};

struct avd_h264_pack_params {
    const struct avd_h264_sps *sps;
    const struct avd_h264_pps *pps;
    uint32_t quirks;      /* AVD_H264_QUIRK_* */
    int32_t  cur_poc;
    bool     is_idr;

    /* Current picture output & scratch IOVAs (256-byte aligned). */
    uint64_t y_iova;
    uint64_t uv_iova;
    uint32_t y_stride;
    uint64_t comp_iova;
    uint64_t mv_iova;

    uint64_t above_info_iova;
    uint64_t pipe_state_iova;
    uint64_t ip_above_iova;
    uint64_t lf_above_iova;
    uint64_t lf_above_info_iova;
    uint64_t mv_above_info_iova;

    const struct avd_h264_comp *comp;

    /* Active reference table (same order for all slices in picture). */
    uint8_t num_refs;
    const struct avd_h264_ref_entry *refs_dpb;
    const struct avd_h264_dpb_slot  *dpb_slots;

    /* Slices in picture (in decode/raster order). */
    uint32_t num_slices;
    const struct avd_h264_slice_input *slices;
};

void avd_h264_fill_comp_420_8bit(uint32_t coded_w, uint32_t coded_h,
                                 struct avd_h264_comp *out);

uint32_t avd_h264_mv_color_size(uint32_t coded_w, uint32_t coded_h,
                                uint32_t quirks);

void avd_h264_calc_pic_layout(uint32_t coded_w, uint32_t coded_h,
                              uint32_t quirks,
                              struct avd_h264_pic_layout *out);

void avd_h264_calc_scratch_layout(uint32_t coded_w, uint32_t quirks,
                                  struct avd_h264_scratch_layout *out);

bool avd_h264_scaling_is_flat(const struct avd_h264_pps *pps,
                              const struct avd_h264_scaling_matrix *scaling);

/*
 * Pack a complete H.264 picture (leading EXEC + header + N slices + trailing EXEC).
 * Returns AVD_H264_OK and writes word count to *out_words.
 */
int avd_h264_pack_picture(const struct avd_h264_pack_params *p,
                          uint32_t *out_words, uint32_t max_words,
                          uint32_t *out_count);

#ifdef __cplusplus
}
#endif
