/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_hevc_dpb.h - HEVC (H.265) POC, RPS, reference lists, and DPB reordering.
 */
#pragma once

#include "avd_hevc_types.h"

#ifdef __cplusplus
extern "C" {
#endif

struct avd_hevc_dpb {
    struct avd_hevc_sps sps[AVD_HEVC_MAX_SPS];
    struct avd_hevc_pps pps[AVD_HEVC_MAX_PPS];
    struct avd_hevc_dpb_slot slots[AVD_HEVC_MAX_SLOTS];

    bool     has_prev_tid0;
    int32_t  prev_tid0_poc_msb;
    uint32_t prev_tid0_poc_lsb;
    bool     first_pic_after_eos;
    int32_t  cur_slot;
    bool     low_latency;
};

void avd_hevc_dpb_init(struct avd_hevc_dpb *dpb);
void avd_hevc_dpb_reset(struct avd_hevc_dpb *dpb);

int32_t avd_hevc_dpb_compute_poc(const struct avd_hevc_dpb *dpb,
                                 const struct avd_hevc_sps *sps,
                                 const struct avd_hevc_slice_hdr *sl,
                                 int32_t *out_poc_msb);

/*
 * Prepare DPB for the current picture (ITU-T H.265 8.3.2):
 * - Computes active RPS & marks non-referenced pictures unused.
 * - Builds active DPB entries + L0/L1 reference lists into out_refs.
 * - Allocates a free slot (bumping output frames in POC order if needed).
 */
int avd_hevc_dpb_start_picture(struct avd_hevc_dpb *dpb,
                               const struct avd_hevc_sps *sps,
                               const struct avd_hevc_slice_hdr *sl,
                               int32_t cur_poc, int32_t cur_poc_msb,
                               int64_t pts, int64_t dur,
                               struct avd_hevc_active_refs *out_refs,
                               int *bumped_slots, uint32_t max_bumped,
                               uint32_t *out_bumped,
                               int *out_slot);

/* Finalize current picture after HW decode and bump ready frames. */
int avd_hevc_dpb_finish_picture(struct avd_hevc_dpb *dpb,
                                const struct avd_hevc_sps *sps,
                                const struct avd_hevc_slice_hdr *sl,
                                int32_t cur_poc, int32_t cur_poc_msb,
                                bool is_intra,
                                int *bumped_slots, uint32_t max_bumped,
                                uint32_t *out_bumped);

/* Drain all remaining output frames in ascending POC order. */
int avd_hevc_dpb_flush(struct avd_hevc_dpb *dpb,
                       int *bumped_slots, uint32_t max_bumped,
                       uint32_t *out_bumped);

#ifdef __cplusplus
}
#endif
