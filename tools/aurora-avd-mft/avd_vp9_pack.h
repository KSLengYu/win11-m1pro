/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_vp9_pack.h - Apple AVD Rev4 VP9 instruction-stream packer and DMA layout helpers.
 */
#pragma once

#include "avd_vp9_types.h"

#ifdef __cplusplus
extern "C" {
#endif

struct avd_vp9_last_info {
    bool     valid;
    uint32_t flags;
    uint32_t width;
    uint32_t height;
    uint64_t color_iova;
    uint8_t  seg_flags;
};

struct avd_vp9_pack_params {
    const struct avd_vp9_frame_hdr *hdr;
    const struct avd_vp9_last_info *last;
    bool     seg_reset;
    uint32_t quirks;

    /* Current picture buffers. */
    uint64_t y_iova;
    uint64_t uv_iova;
    uint32_t y_stride;
    uint64_t comp_iova;
    const struct avd_vp9_comp *comp;

    /* Reference picture slots (LAST, GOLDEN, ALTREF). Used only when inter. */
    const struct avd_vp9_dpb_slot *refs[AVD_VP9_REFS_PER_FRAME];

    /* Scratch DMA addresses. */
    uint64_t counts_iova;
    uint64_t probs_iova;
    uint64_t above_info_iova;
    uint64_t seg_iova;
    uint64_t cur_color_iova;
    uint64_t ip_above_iova;
    uint64_t lf_above_iova;
    uint64_t lf_left_iova;
    uint64_t lf_left_info_iova;
    uint64_t az_left_iova;

    /* Bitstream base IOVA (tile offsets are relative to this). */
    uint64_t coded_iova;
};

void     avd_vp9_fill_comp_420(uint32_t buf_w, uint32_t buf_h, uint32_t bit_depth,
                               struct avd_vp9_comp *out);
void     avd_vp9_fill_comp_420_8bit(uint32_t buf_w, uint32_t buf_h, struct avd_vp9_comp *out);
void     avd_vp9_calc_pic_layout_bd(uint32_t coded_w, uint32_t coded_h, uint32_t bit_depth,
                                    struct avd_vp9_pic_layout *out);
void     avd_vp9_calc_pic_layout(uint32_t coded_w, uint32_t coded_h, struct avd_vp9_pic_layout *out);
uint32_t avd_vp9_seg_map_size(uint32_t width, uint32_t height);
void     avd_vp9_calc_scratch_layout(uint32_t max_w, uint32_t max_h, uint32_t bit_depth,
                                     struct avd_vp9_scratch_layout *out);

bool avd_vp9_uses_prev_mv(const struct avd_vp9_frame_hdr *hdr,
                          const struct avd_vp9_last_info *last);

void avd_vp9_fill_probs_dma(struct avd_vp9_probs *dma_probs,
                            const struct avd_vp9_frame_hdr *hdr,
                            const struct avd_vp9_frame_context *probs);

int avd_vp9_pack_picture(const struct avd_vp9_pack_params *p,
                         uint32_t *out_words, uint32_t max_words,
                         uint32_t *out_count, uint32_t *out_pp_kicks);

#ifdef __cplusplus
}
#endif
