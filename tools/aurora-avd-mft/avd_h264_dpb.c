/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_h264_dpb.c - H.264 Decoded Picture Buffer, POC, ref lists, and MMCO.
 */

#include "avd_h264_dpb.h"

#include <string.h>

void avd_h264_dpb_init(struct avd_h264_dpb *dpb)
{
    memset(dpb, 0, sizeof(*dpb));
    dpb->max_long_term_frame_idx = -1;
    dpb->cur_slot = -1;
}

void avd_h264_dpb_flush(struct avd_h264_dpb *dpb)
{
    for (uint32_t i = 0; i < AVD_H264_MAX_SLOTS; ++i) {
        uint64_t comp_iova = dpb->slots[i].comp_iova;
        uint64_t mv_iova = dpb->slots[i].mv_iova;
        memset(&dpb->slots[i], 0, sizeof(dpb->slots[i]));
        dpb->slots[i].comp_iova = comp_iova;
        dpb->slots[i].mv_iova = mv_iova;
    }
    dpb->prev_poc_msb = 0;
    dpb->prev_poc_lsb = 0;
    dpb->prev_frame_num_offset = 0;
    dpb->prev_frame_num = 0;
    dpb->prev_ref_had_mmco5 = false;
    dpb->max_long_term_frame_idx = -1;
    dpb->cur_slot = -1;
}

static void unmark_all_refs(struct avd_h264_dpb *dpb)
{
    for (uint32_t i = 0; i < AVD_H264_MAX_SLOTS; ++i) {
        dpb->slots[i].is_ref = false;
        dpb->slots[i].is_long_term = false;
        if (!dpb->slots[i].needed_for_output && i != (uint32_t)dpb->cur_slot)
            dpb->slots[i].in_use = false;
    }
    dpb->max_long_term_frame_idx = -1;
}

static int bump_one_lowest_poc(struct avd_h264_dpb *dpb)
{
    int best = -1;
    for (uint32_t i = 0; i < AVD_H264_MAX_SLOTS; ++i) {
        const struct avd_h264_dpb_slot *s = &dpb->slots[i];
        if (!s->needed_for_output)
            continue;
        if (best < 0 ||
            s->poc < dpb->slots[best].poc ||
            (s->poc == dpb->slots[best].poc &&
             s->decode_order < dpb->slots[best].decode_order)) {
            best = (int)i;
        }
    }
    if (best >= 0) {
        dpb->slots[best].needed_for_output = false;
        if (!dpb->slots[best].is_ref && best != dpb->cur_slot)
            dpb->slots[best].in_use = false;
    }
    return best;
}

static uint32_t count_needed_for_output(const struct avd_h264_dpb *dpb)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < AVD_H264_MAX_SLOTS; ++i) {
        if (dpb->slots[i].needed_for_output)
            n++;
    }
    return n;
}

uint32_t avd_h264_dpb_drain(struct avd_h264_dpb *dpb,
                            int *bumped_slots, uint32_t max_bumped)
{
    uint32_t count = 0;
    while (count < max_bumped) {
        int slot = bump_one_lowest_poc(dpb);
        if (slot < 0)
            break;
        bumped_slots[count++] = slot;
    }
    return count;
}

int32_t avd_h264_dpb_compute_poc(const struct avd_h264_dpb *dpb,
                                 const struct avd_h264_sps *sps,
                                 const struct avd_h264_slice_hdr *sl,
                                 int32_t *out_poc_msb,
                                 int32_t *out_frame_num_offset)
{
    uint32_t max_frame_num = 1u << (sps->log2_max_frame_num_minus4 + 4u);
    int32_t fn_off = 0;
    int32_t poc_msb = 0;
    int32_t poc = 0;

    if (sl->is_idr) {
        if (out_poc_msb) *out_poc_msb = 0;
        if (out_frame_num_offset) *out_frame_num_offset = 0;
        return 0;
    }

    if (sps->pic_order_cnt_type == 0u) {
        uint32_t max_poc_lsb = 1u << (sps->log2_max_pic_order_cnt_lsb_minus4 + 4u);
        uint32_t prev_lsb = dpb->prev_ref_had_mmco5 ? 0u : dpb->prev_poc_lsb;
        int32_t  prev_msb = dpb->prev_ref_had_mmco5 ? 0  : dpb->prev_poc_msb;
        uint32_t lsb = sl->pic_order_cnt_lsb;

        if (lsb < prev_lsb && (prev_lsb - lsb) >= (max_poc_lsb / 2u))
            poc_msb = prev_msb + (int32_t)max_poc_lsb;
        else if (lsb > prev_lsb && (lsb - prev_lsb) > (max_poc_lsb / 2u))
            poc_msb = prev_msb - (int32_t)max_poc_lsb;
        else
            poc_msb = prev_msb;

        poc = poc_msb + (int32_t)lsb;
    } else if (sps->pic_order_cnt_type == 1u) {
        int32_t prev_off = dpb->prev_ref_had_mmco5 ? 0 : dpb->prev_frame_num_offset;
        if (dpb->prev_frame_num > sl->frame_num)
            fn_off = prev_off + (int32_t)max_frame_num;
        else
            fn_off = prev_off;

        uint32_t abs_frame_num = 0;
        if (sps->num_ref_frames_in_poc_cycle != 0u)
            abs_frame_num = (uint32_t)(fn_off + (int32_t)sl->frame_num);
        if (sl->nal_ref_idc == 0u && abs_frame_num > 0u)
            abs_frame_num--;

        int32_t expected_poc = 0;
        if (abs_frame_num > 0u && sps->num_ref_frames_in_poc_cycle > 0u) {
            int32_t poc_per_cycle = 0;
            for (uint32_t i = 0; i < sps->num_ref_frames_in_poc_cycle; ++i)
                poc_per_cycle += sps->offset_for_ref_frame[i];
            uint32_t cycle = (abs_frame_num - 1u) / sps->num_ref_frames_in_poc_cycle;
            uint32_t in_cycle = (abs_frame_num - 1u) % sps->num_ref_frames_in_poc_cycle;
            expected_poc = (int32_t)cycle * poc_per_cycle;
            for (uint32_t i = 0; i <= in_cycle; ++i)
                expected_poc += sps->offset_for_ref_frame[i];
        }
        if (sl->nal_ref_idc == 0u)
            expected_poc += sps->offset_for_non_ref_pic;
        poc = expected_poc + sl->delta_pic_order_cnt[0];
    } else {
        /* pic_order_cnt_type == 2 */
        int32_t prev_off = dpb->prev_ref_had_mmco5 ? 0 : dpb->prev_frame_num_offset;
        if (dpb->prev_frame_num > sl->frame_num)
            fn_off = prev_off + (int32_t)max_frame_num;
        else
            fn_off = prev_off;

        int32_t temp = 2 * (fn_off + (int32_t)sl->frame_num);
        poc = (sl->nal_ref_idc == 0u) ? (temp - 1) : temp;
    }

    if (out_poc_msb) *out_poc_msb = poc_msb;
    if (out_frame_num_offset) *out_frame_num_offset = fn_off;
    return poc;
}

uint32_t avd_h264_dpb_max_reorder_frames(const struct avd_h264_sps *sps,
                                         bool low_latency)
{
    if (low_latency)
        return 0u;
    if (sps->vui_bitstream_restriction_present) {
        uint32_t r = sps->vui_max_num_reorder_frames;
        return (r > AVD_H264_MAX_DPB_REFS) ? AVD_H264_MAX_DPB_REFS : r;
    }
    /* Constrained Baseline / Baseline / constrained intra-only profiles */
    if (sps->profile_idc == 66u || (sps->constraint_set_flags & 0x40u))
        return 0u;

    /* ITU-T H.264 Table A-1 MaxDpbMbs lookup */
    uint32_t max_dpb_mbs;
    switch (sps->level_idc) {
    case 10: max_dpb_mbs = 396u; break;
    case 11: max_dpb_mbs = 900u; break;
    case 12:
    case 13:
    case 20: max_dpb_mbs = 2376u; break;
    case 21: max_dpb_mbs = 4752u; break;
    case 22:
    case 30: max_dpb_mbs = 8100u; break;
    case 31: max_dpb_mbs = 18000u; break;
    case 32: max_dpb_mbs = 20480u; break;
    case 40:
    case 41: max_dpb_mbs = 32768u; break;
    case 42: max_dpb_mbs = 34816u; break;
    case 50: max_dpb_mbs = 110400u; break;
    case 51:
    case 52: max_dpb_mbs = 184320u; break;
    default: max_dpb_mbs = 184320u; break;
    }
    uint32_t pic_mbs = (sps->pic_width_in_mbs_minus1 + 1u) *
                       (sps->pic_height_in_map_units_minus1 + 1u);
    if (pic_mbs == 0u)
        return AVD_H264_MAX_DPB_REFS;
    uint32_t max_dpb_frames = max_dpb_mbs / pic_mbs;
    if (max_dpb_frames > AVD_H264_MAX_DPB_REFS)
        max_dpb_frames = AVD_H264_MAX_DPB_REFS;
    return max_dpb_frames;
}

static void sort_by_pic_num_desc(struct avd_h264_ref_entry *arr, uint32_t n,
                                 const struct avd_h264_dpb_slot *slots)
{
    for (uint32_t i = 1; i < n; ++i) {
        struct avd_h264_ref_entry key = arr[i];
        int32_t key_pn = slots[key.slot].pic_num;
        uint32_t j = i;
        while (j > 0 && slots[arr[j - 1].slot].pic_num < key_pn) {
            arr[j] = arr[j - 1];
            j--;
        }
        arr[j] = key;
    }
}

static void sort_by_lt_pic_num_asc(struct avd_h264_ref_entry *arr, uint32_t n,
                                   const struct avd_h264_dpb_slot *slots)
{
    for (uint32_t i = 1; i < n; ++i) {
        struct avd_h264_ref_entry key = arr[i];
        uint32_t key_lt = slots[key.slot].long_term_pic_num;
        uint32_t j = i;
        while (j > 0 && slots[arr[j - 1].slot].long_term_pic_num > key_lt) {
            arr[j] = arr[j - 1];
            j--;
        }
        arr[j] = key;
    }
}

static void sort_by_poc_desc(struct avd_h264_ref_entry *arr, uint32_t n)
{
    for (uint32_t i = 1; i < n; ++i) {
        struct avd_h264_ref_entry key = arr[i];
        uint32_t j = i;
        while (j > 0 && arr[j - 1].poc < key.poc) {
            arr[j] = arr[j - 1];
            j--;
        }
        arr[j] = key;
    }
}

static void sort_by_poc_asc(struct avd_h264_ref_entry *arr, uint32_t n)
{
    for (uint32_t i = 1; i < n; ++i) {
        struct avd_h264_ref_entry key = arr[i];
        uint32_t j = i;
        while (j > 0 && arr[j - 1].poc > key.poc) {
            arr[j] = arr[j - 1];
            j--;
        }
        arr[j] = key;
    }
}

static int find_short_term_ref(const struct avd_h264_active_refs *ar,
                               const struct avd_h264_dpb_slot *slots,
                               int32_t target_pic_num)
{
    for (uint32_t i = 0; i < ar->num_active; ++i) {
        const struct avd_h264_dpb_slot *s = &slots[ar->dpb[i].slot];
        if (!s->is_long_term && s->pic_num == target_pic_num)
            return (int)i;
    }
    return -1;
}

static int find_long_term_ref(const struct avd_h264_active_refs *ar,
                              const struct avd_h264_dpb_slot *slots,
                              uint32_t lt_pic_num)
{
    for (uint32_t i = 0; i < ar->num_active; ++i) {
        const struct avd_h264_dpb_slot *s = &slots[ar->dpb[i].slot];
        if (s->is_long_term && s->long_term_pic_num == lt_pic_num)
            return (int)i;
    }
    return -1;
}

static int apply_rplm(const struct avd_h264_sps *sps,
                      const struct avd_h264_slice_hdr *sl,
                      uint32_t list_idx,
                      const struct avd_h264_active_refs *ar,
                      const struct avd_h264_dpb_slot *slots,
                      uint8_t *hw_list,
                      uint32_t num_active)
{
    if (!sl->ref_mod_flag[list_idx])
        return AVD_H264_OK;

    uint32_t max_pic_num = 1u << (sps->log2_max_frame_num_minus4 + 4u);
    int32_t pic_num_pred = (int32_t)sl->frame_num;
    uint32_t ref_idx = 0;
    uint8_t tmp[AVD_H264_REF_LIST_LEN + 1];

    memcpy(tmp, hw_list, AVD_H264_REF_LIST_LEN);
    tmp[AVD_H264_REF_LIST_LEN] = 0xffu;

    for (uint32_t k = 0; k < sl->ref_mod_count[list_idx]; ++k) {
        const struct avd_h264_ref_mod_op *op = &sl->ref_mod[list_idx][k];
        if (ref_idx >= num_active)
            return AVD_H264_ERR_INVAL;

        int target_hw = -1;
        if (op->idc == 0u || op->idc == 1u) {
            if (op->value >= max_pic_num)
                return AVD_H264_ERR_INVAL;
            int32_t diff = (int32_t)op->value + 1;
            int32_t no_wrap;
            if (op->idc == 0u) {
                no_wrap = pic_num_pred - diff;
                if (no_wrap < 0)
                    no_wrap += (int32_t)max_pic_num;
            } else {
                no_wrap = pic_num_pred + diff;
                if (no_wrap >= (int32_t)max_pic_num)
                    no_wrap -= (int32_t)max_pic_num;
            }
            pic_num_pred = no_wrap;
            int32_t pic_num = (no_wrap > (int32_t)sl->frame_num)
                ? (no_wrap - (int32_t)max_pic_num) : no_wrap;
            target_hw = find_short_term_ref(ar, slots, pic_num);
        } else if (op->idc == 2u) {
            target_hw = find_long_term_ref(ar, slots, op->value);
        } else {
            return AVD_H264_ERR_INVAL;
        }

        if (target_hw < 0)
            return AVD_H264_ERR_INVAL;

        for (uint32_t c = num_active; c > ref_idx; --c)
            tmp[c] = tmp[c - 1u];
        tmp[ref_idx++] = (uint8_t)target_hw;

        uint32_t n = ref_idx;
        for (uint32_t c = ref_idx; c <= num_active; ++c) {
            if (tmp[c] != (uint8_t)target_hw)
                tmp[n++] = tmp[c];
        }
        for (uint32_t c = n; c <= num_active; ++c)
            tmp[c] = 0xffu;
    }

    memcpy(hw_list, tmp, AVD_H264_REF_LIST_LEN);
    return AVD_H264_OK;
}

int avd_h264_dpb_build_ref_lists(const struct avd_h264_dpb *dpb,
                                 const struct avd_h264_sps *sps,
                                 const struct avd_h264_slice_hdr *sl,
                                 int32_t cur_poc,
                                 struct avd_h264_active_refs *out)
{
    memset(out, 0, sizeof(*out));
    memset(out->l0_hw_idx, 0xff, sizeof(out->l0_hw_idx));
    memset(out->l1_hw_idx, 0xff, sizeof(out->l1_hw_idx));
    out->col_slot = -1;

    uint32_t max_frame_num = 1u << (sps->log2_max_frame_num_minus4 + 4u);

    /* Work on a local copy of slots so pic_num / frame_num_wrap stay const-safe. */
    struct avd_h264_dpb_slot local_slots[AVD_H264_MAX_SLOTS];
    memcpy(local_slots, dpb->slots, sizeof(local_slots));

    struct avd_h264_ref_entry st[AVD_H264_MAX_DPB_REFS];
    struct avd_h264_ref_entry lt[AVD_H264_MAX_DPB_REFS];
    uint32_t n_st = 0, n_lt = 0;

    for (uint32_t i = 0; i < AVD_H264_MAX_SLOTS; ++i) {
        if (!local_slots[i].is_ref)
            continue;
        if (out->num_active >= AVD_H264_MAX_DPB_REFS)
            return AVD_H264_ERR_INVAL;

        struct avd_h264_dpb_slot *s = &local_slots[i];
        if (!s->is_long_term) {
            if (s->frame_num > sl->frame_num)
                s->frame_num_wrap = (int32_t)s->frame_num - (int32_t)max_frame_num;
            else
                s->frame_num_wrap = (int32_t)s->frame_num;
            s->pic_num = s->frame_num_wrap;
        } else {
            s->long_term_pic_num = s->long_term_frame_idx;
        }

        uint8_t hw = out->num_active++;
        struct avd_h264_ref_entry e = {
            .slot = (int)i,
            .hw_idx = hw,
            .poc = s->poc,
            .is_long_term = s->is_long_term,
            .is_intra_only = s->is_intra_only,
        };
        out->dpb[hw] = e;
        if (s->is_long_term)
            lt[n_lt++] = e;
        else
            st[n_st++] = e;
    }

    if (sl->slice_type == AVD_H264_SLICE_I)
        return AVD_H264_OK;

    if (out->num_active == 0u)
        return AVD_H264_ERR_INVAL;

    if (sl->slice_type == AVD_H264_SLICE_P) {
        struct avd_h264_ref_entry init0[AVD_H264_REF_LIST_LEN];
        uint32_t n0 = 0;

        sort_by_pic_num_desc(st, n_st, local_slots);
        sort_by_lt_pic_num_asc(lt, n_lt, local_slots);
        for (uint32_t i = 0; i < n_st && n0 < AVD_H264_REF_LIST_LEN; ++i)
            init0[n0++] = st[i];
        for (uint32_t i = 0; i < n_lt && n0 < AVD_H264_REF_LIST_LEN; ++i)
            init0[n0++] = lt[i];
        for (uint32_t i = 0; i < n0; ++i)
            out->l0_hw_idx[i] = init0[i].hw_idx;

        out->num_l0 = (uint8_t)(sl->num_ref_idx_l0_active_minus1 + 1u);
        int rc = apply_rplm(sps, sl, 0u, out, local_slots, out->l0_hw_idx, out->num_l0);
        if (rc != AVD_H264_OK)
            return rc;

        for (uint32_t i = 0; i < out->num_l0; ++i) {
            if (out->l0_hw_idx[i] == 0xffu)
                out->l0_hw_idx[i] = out->l0_hw_idx[0];
            if (out->l0_hw_idx[i] >= out->num_active)
                return AVD_H264_ERR_INVAL;
        }
        return AVD_H264_OK;
    }

    /* B-slice: build L0 and L1 per ITU-T H.264 8.2.4.2.3. */
    struct avd_h264_ref_entry st_before[AVD_H264_MAX_DPB_REFS];
    struct avd_h264_ref_entry st_after[AVD_H264_MAX_DPB_REFS];
    uint32_t n_before = 0, n_after = 0;
    for (uint32_t i = 0; i < n_st; ++i) {
        if (st[i].poc < cur_poc)
            st_before[n_before++] = st[i];
        else
            st_after[n_after++] = st[i];
    }
    sort_by_poc_desc(st_before, n_before);
    sort_by_poc_asc(st_after, n_after);
    sort_by_lt_pic_num_asc(lt, n_lt, local_slots);

    struct avd_h264_ref_entry init0[AVD_H264_REF_LIST_LEN];
    struct avd_h264_ref_entry init1[AVD_H264_REF_LIST_LEN];
    uint32_t n0 = 0, n1 = 0;

    for (uint32_t i = 0; i < n_before && n0 < AVD_H264_REF_LIST_LEN; ++i) init0[n0++] = st_before[i];
    for (uint32_t i = 0; i < n_after  && n0 < AVD_H264_REF_LIST_LEN; ++i) init0[n0++] = st_after[i];
    for (uint32_t i = 0; i < n_lt     && n0 < AVD_H264_REF_LIST_LEN; ++i) init0[n0++] = lt[i];

    for (uint32_t i = 0; i < n_after  && n1 < AVD_H264_REF_LIST_LEN; ++i) init1[n1++] = st_after[i];
    for (uint32_t i = 0; i < n_before && n1 < AVD_H264_REF_LIST_LEN; ++i) init1[n1++] = st_before[i];
    for (uint32_t i = 0; i < n_lt     && n1 < AVD_H264_REF_LIST_LEN; ++i) init1[n1++] = lt[i];

    if (n1 > 1u && n1 == n0) {
        bool same = true;
        for (uint32_t i = 0; i < n0; ++i) {
            if (init0[i].hw_idx != init1[i].hw_idx) {
                same = false;
                break;
            }
        }
        if (same) {
            struct avd_h264_ref_entry tmp = init1[0];
            init1[0] = init1[1];
            init1[1] = tmp;
        }
    }

    for (uint32_t i = 0; i < n0; ++i) out->l0_hw_idx[i] = init0[i].hw_idx;
    for (uint32_t i = 0; i < n1; ++i) out->l1_hw_idx[i] = init1[i].hw_idx;

    out->num_l0 = (uint8_t)(sl->num_ref_idx_l0_active_minus1 + 1u);
    out->num_l1 = (uint8_t)(sl->num_ref_idx_l1_active_minus1 + 1u);

    int rc = apply_rplm(sps, sl, 0u, out, local_slots, out->l0_hw_idx, out->num_l0);
    if (rc != AVD_H264_OK)
        return rc;
    rc = apply_rplm(sps, sl, 1u, out, local_slots, out->l1_hw_idx, out->num_l1);
    if (rc != AVD_H264_OK)
        return rc;

    for (uint32_t i = 0; i < out->num_l0; ++i) {
        if (out->l0_hw_idx[i] == 0xffu)
            out->l0_hw_idx[i] = out->l0_hw_idx[0];
        if (out->l0_hw_idx[i] >= out->num_active)
            return AVD_H264_ERR_INVAL;
    }
    for (uint32_t i = 0; i < out->num_l1; ++i) {
        if (out->l1_hw_idx[i] == 0xffu)
            out->l1_hw_idx[i] = out->l1_hw_idx[0];
        if (out->l1_hw_idx[i] >= out->num_active)
            return AVD_H264_ERR_INVAL;
    }

    uint8_t col_hw = out->l1_hw_idx[0];
    out->has_col = true;
    out->col_slot = out->dpb[col_hw].slot;
    out->col_is_intra = out->dpb[col_hw].is_intra_only;
    return AVD_H264_OK;
}

int avd_h264_dpb_start_picture(struct avd_h264_dpb *dpb,
                               const struct avd_h264_sps *sps,
                               const struct avd_h264_slice_hdr *sl,
                               int32_t cur_poc,
                               int64_t pts, int64_t dur,
                               int *bumped_slots, uint32_t max_bumped,
                               uint32_t *out_bumped,
                               int *out_slot)
{
    uint32_t bumped = 0;
    bool res_changed = (dpb->active_coded_w != 0u &&
                        (dpb->active_coded_w != sps->coded_w ||
                         dpb->active_coded_h != sps->coded_h));

    if (sl->is_idr || res_changed) {
        if (sl->is_idr && sl->no_output_of_prior_pics && !res_changed) {
            for (uint32_t i = 0; i < AVD_H264_MAX_SLOTS; ++i)
                dpb->slots[i].needed_for_output = false;
        } else {
            bumped = avd_h264_dpb_drain(dpb, bumped_slots, max_bumped);
        }
        unmark_all_refs(dpb);
        dpb->prev_poc_msb = 0;
        dpb->prev_poc_lsb = 0;
        dpb->prev_frame_num_offset = 0;
        dpb->prev_frame_num = 0;
        dpb->prev_ref_had_mmco5 = false;
    }

    dpb->active_coded_w = sps->coded_w;
    dpb->active_coded_h = sps->coded_h;

    int chosen = -1;
    for (uint32_t i = 0; i < AVD_H264_MAX_SLOTS; ++i) {
        if (!dpb->slots[i].in_use) {
            chosen = (int)i;
            break;
        }
    }
    if (chosen < 0) {
        /* Try bumping one pending output frame to free a slot. */
        int b = bump_one_lowest_poc(dpb);
        if (b >= 0 && bumped < max_bumped)
            bumped_slots[bumped++] = b;
        for (uint32_t i = 0; i < AVD_H264_MAX_SLOTS; ++i) {
            if (!dpb->slots[i].in_use) {
                chosen = (int)i;
                break;
            }
        }
    }
    if (chosen < 0)
        return AVD_H264_ERR_NOSPC;

    struct avd_h264_dpb_slot *s = &dpb->slots[chosen];
    uint64_t comp_iova = s->comp_iova;
    uint64_t mv_iova = s->mv_iova;
    memset(s, 0, sizeof(*s));
    s->comp_iova = comp_iova;
    s->mv_iova = mv_iova;

    s->in_use = true;
    s->is_idr = sl->is_idr;
    s->is_intra_only = (sl->slice_type == AVD_H264_SLICE_I);
    s->frame_num = sl->frame_num;
    s->poc = cur_poc;
    s->decode_order = ++dpb->decode_order_seq;
    s->pts = pts;
    s->dur = dur;
    s->coded_w = sps->coded_w;
    s->coded_h = sps->coded_h;
    s->disp_w = sps->disp_w;
    s->disp_h = sps->disp_h;
    s->crop_left = sps->crop_left;
    s->crop_right = sps->crop_right;
    s->crop_top = sps->crop_top;
    s->crop_bottom = sps->crop_bottom;

    dpb->cur_slot = chosen;
    if (out_bumped) *out_bumped = bumped;
    if (out_slot) *out_slot = chosen;
    return AVD_H264_OK;
}

static void refresh_frame_num_wraps(struct avd_h264_dpb *dpb,
                                    uint32_t cur_frame_num,
                                    uint32_t max_frame_num)
{
    for (uint32_t i = 0; i < AVD_H264_MAX_SLOTS; ++i) {
        struct avd_h264_dpb_slot *s = &dpb->slots[i];
        if (!s->is_ref || s->is_long_term)
            continue;
        if (s->frame_num > cur_frame_num)
            s->frame_num_wrap = (int32_t)s->frame_num - (int32_t)max_frame_num;
        else
            s->frame_num_wrap = (int32_t)s->frame_num;
        s->pic_num = s->frame_num_wrap;
    }
}

static void unmark_oldest_short_term(struct avd_h264_dpb *dpb)
{
    int oldest = -1;
    for (uint32_t i = 0; i < AVD_H264_MAX_SLOTS; ++i) {
        const struct avd_h264_dpb_slot *s = &dpb->slots[i];
        if (!s->is_ref || s->is_long_term)
            continue;
        if (oldest < 0 || s->frame_num_wrap < dpb->slots[oldest].frame_num_wrap)
            oldest = (int)i;
    }
    if (oldest >= 0) {
        dpb->slots[oldest].is_ref = false;
        if (!dpb->slots[oldest].needed_for_output)
            dpb->slots[oldest].in_use = false;
    }
}

static void unmark_long_term_above(struct avd_h264_dpb *dpb, int32_t max_idx)
{
    for (uint32_t i = 0; i < AVD_H264_MAX_SLOTS; ++i) {
        struct avd_h264_dpb_slot *s = &dpb->slots[i];
        if (s->is_ref && s->is_long_term &&
            (int32_t)s->long_term_frame_idx > max_idx) {
            s->is_ref = false;
            s->is_long_term = false;
            if (!s->needed_for_output)
                s->in_use = false;
        }
    }
}

static void unmark_long_term_idx(struct avd_h264_dpb *dpb, uint32_t lt_idx)
{
    for (uint32_t i = 0; i < AVD_H264_MAX_SLOTS; ++i) {
        struct avd_h264_dpb_slot *s = &dpb->slots[i];
        if (s->is_ref && s->is_long_term && s->long_term_frame_idx == lt_idx) {
            s->is_ref = false;
            s->is_long_term = false;
            if (!s->needed_for_output)
                s->in_use = false;
        }
    }
}

int avd_h264_dpb_finish_picture(struct avd_h264_dpb *dpb,
                                const struct avd_h264_sps *sps,
                                const struct avd_h264_slice_hdr *sl,
                                int32_t cur_poc,
                                int32_t poc_msb,
                                int32_t frame_num_offset,
                                int *bumped_slots, uint32_t max_bumped,
                                uint32_t *out_bumped)
{
    if (dpb->cur_slot < 0 || dpb->cur_slot >= (int)AVD_H264_MAX_SLOTS)
        return AVD_H264_ERR_INVAL;

    uint32_t max_frame_num = 1u << (sps->log2_max_frame_num_minus4 + 4u);
    uint32_t max_refs = sps->max_num_ref_frames ? sps->max_num_ref_frames : 1u;
    uint32_t bumped = 0;
    bool had_mmco5 = false;
    bool cur_marked_lt = false;
    struct avd_h264_dpb_slot *cur = &dpb->slots[dpb->cur_slot];

    cur->needed_for_output = true;
    dpb->cur_slot = -1;

    if (sl->nal_ref_idc != 0u) {
        if (sl->is_idr) {
            cur->is_ref = true;
            if (sl->long_term_reference) {
                cur->is_long_term = true;
                cur->long_term_frame_idx = 0u;
                cur->long_term_pic_num = 0u;
                dpb->max_long_term_frame_idx = 0;
                cur_marked_lt = true;
            } else {
                cur->is_long_term = false;
                dpb->max_long_term_frame_idx = -1;
            }
        } else {
            refresh_frame_num_wraps(dpb, sl->frame_num, max_frame_num);

            if (sl->adaptive_ref_pic_marking) {
                for (uint32_t k = 0; k < sl->mmco_count; ++k) {
                    const struct avd_h264_mmco_op *m = &sl->mmco[k];
                    switch (m->op) {
                    case 1u: {
                        int32_t target = (int32_t)sl->frame_num - ((int32_t)m->arg1 + 1);
                        for (uint32_t i = 0; i < AVD_H264_MAX_SLOTS; ++i) {
                            struct avd_h264_dpb_slot *s = &dpb->slots[i];
                            if (s->is_ref && !s->is_long_term && s->pic_num == target) {
                                s->is_ref = false;
                                if (!s->needed_for_output)
                                    s->in_use = false;
                                break;
                            }
                        }
                        break;
                    }
                    case 2u:
                        unmark_long_term_idx(dpb, m->arg1);
                        break;
                    case 3u: {
                        int32_t target = (int32_t)sl->frame_num - ((int32_t)m->arg1 + 1);
                        unmark_long_term_idx(dpb, m->arg2);
                        for (uint32_t i = 0; i < AVD_H264_MAX_SLOTS; ++i) {
                            struct avd_h264_dpb_slot *s = &dpb->slots[i];
                            if (s->is_ref && !s->is_long_term && s->pic_num == target) {
                                s->is_long_term = true;
                                s->long_term_frame_idx = m->arg2;
                                s->long_term_pic_num = m->arg2;
                                break;
                            }
                        }
                        break;
                    }
                    case 4u:
                        dpb->max_long_term_frame_idx = (int32_t)m->arg1 - 1;
                        unmark_long_term_above(dpb, dpb->max_long_term_frame_idx);
                        break;
                    case 5u:
                        had_mmco5 = true;
                        unmark_all_refs(dpb);
                        break;
                    case 6u:
                        unmark_long_term_idx(dpb, m->arg1);
                        cur->is_ref = true;
                        cur->is_long_term = true;
                        cur->long_term_frame_idx = m->arg1;
                        cur->long_term_pic_num = m->arg1;
                        cur_marked_lt = true;
                        break;
                    default:
                        break;
                    }
                }
            } else {
                /* Sliding window marking (ITU-T H.264 8.2.5.3). */
                uint32_t active_refs = 0;
                for (uint32_t i = 0; i < AVD_H264_MAX_SLOTS; ++i) {
                    if (dpb->slots[i].is_ref)
                        active_refs++;
                }
                while (active_refs >= max_refs) {
                    unmark_oldest_short_term(dpb);
                    active_refs--;
                }
            }

            if (!cur_marked_lt) {
                cur->is_ref = true;
                cur->is_long_term = false;
                cur->frame_num = had_mmco5 ? 0u : sl->frame_num;
            }
        }

        if (had_mmco5) {
            /* Bump prior frames before resetting POC origin. */
            int cur_idx = (int)(cur - dpb->slots);
            cur->needed_for_output = false;
            bumped += avd_h264_dpb_drain(dpb, bumped_slots + bumped, max_bumped - bumped);
            cur->poc -= cur_poc;
            cur->needed_for_output = true;
            cur->in_use = true;
            (void)cur_idx;
            dpb->prev_poc_msb = 0;
            dpb->prev_poc_lsb = 0;
            dpb->prev_frame_num_offset = 0;
            dpb->prev_frame_num = 0;
            dpb->prev_ref_had_mmco5 = true;
        } else {
            dpb->prev_poc_msb = poc_msb;
            dpb->prev_poc_lsb = sl->pic_order_cnt_lsb;
            dpb->prev_frame_num_offset = frame_num_offset;
            dpb->prev_frame_num = sl->frame_num;
            dpb->prev_ref_had_mmco5 = false;
        }
    }

    uint32_t max_reorder = avd_h264_dpb_max_reorder_frames(sps, dpb->low_latency);
    while (count_needed_for_output(dpb) > max_reorder && bumped < max_bumped) {
        int slot = bump_one_lowest_poc(dpb);
        if (slot < 0)
            break;
        bumped_slots[bumped++] = slot;
    }

    if (out_bumped) *out_bumped = bumped;
    return AVD_H264_OK;
}
