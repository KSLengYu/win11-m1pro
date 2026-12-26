/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_vp9_dpb.c - VP9 8-slot reference map over 16-slot picture pool.
 */

#include "avd_vp9_dpb.h"

#include <string.h>

void avd_vp9_dpb_init(struct avd_vp9_dpb *dpb)
{
    if (!dpb)
        return;
    memset(dpb, 0, sizeof(*dpb));
    for (uint32_t i = 0; i < AVD_VP9_NUM_REF_FRAMES; ++i)
        dpb->ref_map[i] = -1;
}

void avd_vp9_dpb_reset(struct avd_vp9_dpb *dpb)
{
    if (!dpb)
        return;
    for (uint32_t i = 0; i < AVD_VP9_MAX_SLOTS; ++i) {
        dpb->slots[i].in_use = false;
        dpb->slots[i].width = 0u;
        dpb->slots[i].height = 0u;
        dpb->slots[i].pts = 0;
        dpb->slots[i].dur = 0;
        dpb->slots[i].is_keyframe = false;
        /* Preserve comp_iova owned by session DMA buffers. */
    }
    for (uint32_t i = 0; i < AVD_VP9_NUM_REF_FRAMES; ++i)
        dpb->ref_map[i] = -1;
}

bool avd_vp9_ref_scale_valid(uint32_t ref_w, uint32_t ref_h,
                             uint32_t dst_w, uint32_t dst_h)
{
    if (!ref_w || !ref_h || !dst_w || !dst_h)
        return false;

    return 2ULL * (uint64_t)dst_w >= (uint64_t)ref_w &&
           (uint64_t)dst_w <= 16ULL * (uint64_t)ref_w &&
           2ULL * (uint64_t)dst_h >= (uint64_t)ref_h &&
           (uint64_t)dst_h <= 16ULL * (uint64_t)ref_h;
}

int avd_vp9_dpb_alloc_slot(const struct avd_vp9_dpb *dpb)
{
    if (!dpb)
        return -1;

    uint32_t pinned = 0u;
    for (uint32_t i = 0; i < AVD_VP9_NUM_REF_FRAMES; ++i) {
        int s = dpb->ref_map[i];
        if (s >= 0 && s < (int)AVD_VP9_MAX_SLOTS)
            pinned |= (1u << (uint32_t)s);
    }

    for (uint32_t s = 0; s < AVD_VP9_MAX_SLOTS; ++s) {
        if ((pinned & (1u << s)) == 0u)
            return (int)s;
    }
    return -1;
}

int avd_vp9_dpb_get_ref_slot(const struct avd_vp9_dpb *dpb, uint8_t ref_idx)
{
    if (!dpb || ref_idx >= AVD_VP9_NUM_REF_FRAMES)
        return -1;
    int s = dpb->ref_map[ref_idx];
    if (s < 0 || s >= (int)AVD_VP9_MAX_SLOTS || !dpb->slots[s].in_use)
        return -1;
    return s;
}

void avd_vp9_dpb_commit(struct avd_vp9_dpb *dpb, int cur_slot,
                        const struct avd_vp9_frame_hdr *hdr,
                        const struct avd_vp9_comp *comp,
                        int64_t pts, int64_t dur)
{
    if (!dpb || !hdr || cur_slot < 0 || cur_slot >= (int)AVD_VP9_MAX_SLOTS)
        return;

    struct avd_vp9_dpb_slot *ds = &dpb->slots[cur_slot];
    ds->in_use = true;
    ds->width = hdr->width;
    ds->height = hdr->height;
    if (comp)
        ds->comp = *comp;
    ds->pts = pts;
    ds->dur = dur;
    ds->is_keyframe = (hdr->flags & AVD_VP9_FRAME_FLAG_KEY_FRAME) != 0u;

    /* Update ref_map[i] directly (avoids eiln/avd refidx[i] OOB bug). */
    for (uint32_t i = 0; i < AVD_VP9_NUM_REF_FRAMES; ++i) {
        if ((hdr->refresh_frame_flags & (1u << i)) != 0u)
            dpb->ref_map[i] = cur_slot;
    }

    /* Release slots no longer referenced by any ref_map entry. */
    uint32_t pinned = 0u;
    for (uint32_t i = 0; i < AVD_VP9_NUM_REF_FRAMES; ++i) {
        int s = dpb->ref_map[i];
        if (s >= 0 && s < (int)AVD_VP9_MAX_SLOTS)
            pinned |= (1u << (uint32_t)s);
    }
    for (uint32_t s = 0; s < AVD_VP9_MAX_SLOTS; ++s) {
        if (s != (uint32_t)cur_slot && (pinned & (1u << s)) == 0u)
            dpb->slots[s].in_use = false;
    }
}
