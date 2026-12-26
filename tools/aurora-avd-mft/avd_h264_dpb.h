/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_h264_dpb.h - H.264 Decoded Picture Buffer, POC, ref lists, and MMCO.
 */
#pragma once

#include "avd_h264_types.h"

#ifdef __cplusplus
extern "C" {
#endif

struct avd_h264_dpb {
    struct avd_h264_sps sps[AVD_H264_MAX_SPS];
    struct avd_h264_pps pps[AVD_H264_MAX_PPS];
    struct avd_h264_dpb_slot slots[AVD_H264_MAX_SLOTS];

    /* POC state (ITU-T H.264 8.2.1). */
    int32_t  prev_poc_msb;
    uint32_t prev_poc_lsb;
    int32_t  prev_frame_num_offset;
    uint32_t prev_frame_num;
    bool     prev_ref_had_mmco5;

    int32_t  max_long_term_frame_idx; /* -1 means no long-term refs allowed */
    uint64_t decode_order_seq;

    bool     low_latency;

    /* Active picture metadata for boundary detection & tracking. */
    int      cur_slot;
    uint32_t active_coded_w;
    uint32_t active_coded_h;
};

struct avd_h264_active_refs {
    uint8_t num_active; /* compacted hardware ref slots 0..15 */
    struct avd_h264_ref_entry dpb[AVD_H264_MAX_DPB_REFS];
    uint8_t num_l0;
    uint8_t l0_hw_idx[AVD_H264_REF_LIST_LEN];
    uint8_t num_l1;
    uint8_t l1_hw_idx[AVD_H264_REF_LIST_LEN];
    bool    has_col;
    int     col_slot;
    bool    col_is_intra;
};

void avd_h264_dpb_init(struct avd_h264_dpb *dpb);
void avd_h264_dpb_flush(struct avd_h264_dpb *dpb); /* preserves SPS/PPS */

/* Compute ITU-T H.264 8.2.1 frame POC (does not mutate state). */
int32_t avd_h264_dpb_compute_poc(const struct avd_h264_dpb *dpb,
                                 const struct avd_h264_sps *sps,
                                 const struct avd_h264_slice_hdr *sl,
                                 int32_t *out_poc_msb,
                                 int32_t *out_frame_num_offset);

/* Compute ITU-T Annex A MaxDpbFrames clamped to [0, 16]. */
uint32_t avd_h264_dpb_max_reorder_frames(const struct avd_h264_sps *sps,
                                         bool low_latency);

/*
 * Build compacted active reference list, initial P/B0/B1 lists, apply slice
 * ref_pic_list_modification ops, and populate hardware ref indices.
 */
int avd_h264_dpb_build_ref_lists(const struct avd_h264_dpb *dpb,
                                 const struct avd_h264_sps *sps,
                                 const struct avd_h264_slice_hdr *sl,
                                 int32_t cur_poc,
                                 struct avd_h264_active_refs *out);

/*
 * Start decoding a new picture. On IDR or coded-dimension change, bumps all
 * remaining needed_for_output frames into bumped_slots[] (up to max_bumped)
 * and unmarks refs. Picks a free slot and stores its index in *out_slot.
 */
int avd_h264_dpb_start_picture(struct avd_h264_dpb *dpb,
                               const struct avd_h264_sps *sps,
                               const struct avd_h264_slice_hdr *sl,
                               int32_t cur_poc,
                               int64_t pts, int64_t dur,
                               int *bumped_slots, uint32_t max_bumped,
                               uint32_t *out_bumped,
                               int *out_slot);

/*
 * Finish decoding the current picture: updates reference marking (sliding
 * window or MMCO 1..6), updates POC state, and bumps output frames above
 * max_reorder into bumped_slots[].
 */
int avd_h264_dpb_finish_picture(struct avd_h264_dpb *dpb,
                                const struct avd_h264_sps *sps,
                                const struct avd_h264_slice_hdr *sl,
                                int32_t cur_poc,
                                int32_t poc_msb,
                                int32_t frame_num_offset,
                                int *bumped_slots, uint32_t max_bumped,
                                uint32_t *out_bumped);

/* Drain all remaining needed_for_output slots in ascending POC order. */
uint32_t avd_h264_dpb_drain(struct avd_h264_dpb *dpb,
                            int *bumped_slots, uint32_t max_bumped);

#ifdef __cplusplus
}
#endif
