/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_vp9_dpb.h - VP9 8-slot reference map over 16-slot picture pool.
 */
#pragma once

#include "avd_vp9_types.h"

#ifdef __cplusplus
extern "C" {
#endif

void avd_vp9_dpb_init(struct avd_vp9_dpb *dpb);
void avd_vp9_dpb_reset(struct avd_vp9_dpb *dpb);

/*
 * VP9 6.2.1 bounds reference scaling to [1/2, 16] on each axis (matching
 * avd-vp9.c:avd_vp9_ref_scale_valid()).
 */
bool avd_vp9_ref_scale_valid(uint32_t ref_w, uint32_t ref_h,
                             uint32_t dst_w, uint32_t dst_h);

/* Pick a slot index not currently referenced by ref_map[0..7]. */
int avd_vp9_dpb_alloc_slot(const struct avd_vp9_dpb *dpb);

/* Resolve reference slot index for LAST(0), GOLDEN(1), ALTREF(2), or -1 if absent. */
int avd_vp9_dpb_get_ref_slot(const struct avd_vp9_dpb *dpb, uint8_t ref_idx);

/* Update ref_map[0..7] according to refresh_frame_flags after HW decode completes. */
void avd_vp9_dpb_commit(struct avd_vp9_dpb *dpb, int cur_slot,
                        const struct avd_vp9_frame_hdr *hdr,
                        const struct avd_vp9_comp *comp,
                        int64_t pts, int64_t dur);

#ifdef __cplusplus
}
#endif
