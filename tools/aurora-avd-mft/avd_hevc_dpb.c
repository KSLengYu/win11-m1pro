/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_hevc_dpb.c - HEVC (H.265) POC, RPS, reference lists, and DPB reordering.
 */

#include "avd_hevc_dpb.h"

#include <string.h>

void avd_hevc_dpb_init(struct avd_hevc_dpb *dpb)
{
    memset(dpb, 0, sizeof(*dpb));
    dpb->first_pic_after_eos = true;
    dpb->cur_slot = -1;
}

void avd_hevc_dpb_reset(struct avd_hevc_dpb *dpb)
{
    for (uint32_t i = 0; i < AVD_HEVC_MAX_SLOTS; ++i) {
        uint64_t comp_iova = dpb->slots[i].comp_iova;
        uint64_t mv_iova = dpb->slots[i].mv_iova;
        memset(&dpb->slots[i], 0, sizeof(dpb->slots[i]));
        dpb->slots[i].comp_iova = comp_iova;
        dpb->slots[i].mv_iova = mv_iova;
    }
    dpb->has_prev_tid0 = false;
    dpb->prev_tid0_poc_msb = 0;
    dpb->prev_tid0_poc_lsb = 0;
    dpb->first_pic_after_eos = true;
    dpb->cur_slot = -1;
}

static bool is_sub_layer_non_ref(uint8_t nut)
{
    return nut == AVD_HEVC_NAL_TRAIL_N || nut == AVD_HEVC_NAL_TSA_N ||
           nut == AVD_HEVC_NAL_STSA_N || nut == AVD_HEVC_NAL_RADL_N ||
           nut == AVD_HEVC_NAL_RASL_N;
}

int32_t avd_hevc_dpb_compute_poc(const struct avd_hevc_dpb *dpb,
                                 const struct avd_hevc_sps *sps,
                                 const struct avd_hevc_slice_hdr *sl,
                                 int32_t *out_poc_msb)
{
    if (sl->is_idr || sl->is_bla || (sl->is_cra && dpb->first_pic_after_eos)) {
        if (out_poc_msb)
            *out_poc_msb = 0;
        return 0;
    }

    uint32_t max_lsb = 1u << ((uint32_t)sps->log2_max_pic_order_cnt_lsb_minus4 + 4u);
    int32_t prev_msb = dpb->has_prev_tid0 ? dpb->prev_tid0_poc_msb : 0;
    uint32_t prev_lsb = dpb->has_prev_tid0 ? dpb->prev_tid0_poc_lsb : 0u;
    uint32_t cur_lsb = sl->slice_pic_order_cnt_lsb;
    int32_t msb;

    if (cur_lsb < prev_lsb && (prev_lsb - cur_lsb) >= (max_lsb / 2u))
        msb = prev_msb + (int32_t)max_lsb;
    else if (cur_lsb > prev_lsb && (cur_lsb - prev_lsb) > (max_lsb / 2u))
        msb = prev_msb - (int32_t)max_lsb;
    else
        msb = prev_msb;

    if (out_poc_msb)
        *out_poc_msb = msb;
    return msb + (int32_t)cur_lsb;
}

static int find_slot_by_poc(const struct avd_hevc_dpb *dpb, int32_t poc)
{
    for (uint32_t i = 0; i < AVD_HEVC_MAX_SLOTS; ++i) {
        if (dpb->slots[i].in_use && dpb->slots[i].is_ref && dpb->slots[i].poc == poc)
            return (int)i;
    }
    return -1;
}

static int find_slot_by_lt(const struct avd_hevc_dpb *dpb, uint32_t poc_lsb,
                           bool use_msb, int32_t full_poc)
{
    for (uint32_t i = 0; i < AVD_HEVC_MAX_SLOTS; ++i) {
        if (!dpb->slots[i].in_use || !dpb->slots[i].is_ref)
            continue;
        if (use_msb ? (dpb->slots[i].poc == full_poc)
                    : (dpb->slots[i].poc_lsb == poc_lsb))
            return (int)i;
    }
    return -1;
}

static uint32_t count_needed_for_output(const struct avd_hevc_dpb *dpb)
{
    uint32_t n = 0u;
    for (uint32_t i = 0; i < AVD_HEVC_MAX_SLOTS; ++i) {
        if (dpb->slots[i].in_use && dpb->slots[i].needed_for_output)
            n++;
    }
    return n;
}

static uint32_t count_occupied(const struct avd_hevc_dpb *dpb)
{
    uint32_t n = 0u;
    for (uint32_t i = 0; i < AVD_HEVC_MAX_SLOTS; ++i) {
        if (dpb->slots[i].in_use)
            n++;
    }
    return n;
}

static int bump_lowest_poc(struct avd_hevc_dpb *dpb,
                           int *bumped_slots, uint32_t max_bumped,
                           uint32_t *out_bumped)
{
    int best = -1;
    int32_t best_poc = 0;
    for (uint32_t i = 0; i < AVD_HEVC_MAX_SLOTS; ++i) {
        if (!dpb->slots[i].in_use || !dpb->slots[i].needed_for_output)
            continue;
        if (best < 0 || dpb->slots[i].poc < best_poc) {
            best = (int)i;
            best_poc = dpb->slots[i].poc;
        }
    }
    if (best < 0)
        return 0;
    if (*out_bumped >= max_bumped)
        return AVD_HEVC_ERR_NOSPC;
    bumped_slots[(*out_bumped)++] = best;
    dpb->slots[best].needed_for_output = false;
    if (!dpb->slots[best].is_ref)
        dpb->slots[best].in_use = false;
    return 1;
}

static uint8_t add_active_dpb_entry(struct avd_hevc_active_refs *ar,
                                    const struct avd_hevc_dpb *dpb,
                                    int slot)
{
    if (slot < 0 || slot >= (int)AVD_HEVC_MAX_SLOTS)
        return 0xffu;
    for (uint8_t i = 0; i < ar->num_active; ++i) {
        if (ar->dpb[i].slot == slot)
            return i;
    }
    if (ar->num_active >= AVD_HEVC_MAX_DPB_REFS)
        return 0xffu;
    uint8_t idx = ar->num_active++;
    ar->dpb[idx].slot = slot;
    ar->dpb[idx].poc = dpb->slots[slot].poc;
    ar->dpb[idx].is_long_term = dpb->slots[slot].is_long_term;
    ar->dpb[idx].comp_iova = dpb->slots[slot].comp_iova;
    ar->dpb[idx].mv_iova = dpb->slots[slot].mv_iova;
    return idx;
}

int avd_hevc_dpb_start_picture(struct avd_hevc_dpb *dpb,
                               const struct avd_hevc_sps *sps,
                               const struct avd_hevc_slice_hdr *sl,
                               int32_t cur_poc, int32_t cur_poc_msb,
                               int64_t pts, int64_t dur,
                               struct avd_hevc_active_refs *out_refs,
                               int *bumped_slots, uint32_t max_bumped,
                               uint32_t *out_bumped,
                               int *out_slot)
{
    if (!dpb || !sps || !sl || !out_refs || !bumped_slots || !out_bumped || !out_slot)
        return AVD_HEVC_ERR_INVAL;

    *out_bumped = 0u;
    memset(out_refs, 0, sizeof(*out_refs));
    memset(out_refs->ref_idx_l0, 0xff, sizeof(out_refs->ref_idx_l0));
    memset(out_refs->ref_idx_l1, 0xff, sizeof(out_refs->ref_idx_l1));

    if (sl->is_idr || sl->is_bla) {
        if (sl->no_output_of_prior_pics) {
            for (uint32_t i = 0; i < AVD_HEVC_MAX_SLOTS; ++i) {
                dpb->slots[i].is_ref = false;
                dpb->slots[i].is_long_term = false;
                dpb->slots[i].needed_for_output = false;
                dpb->slots[i].in_use = false;
            }
        } else {
            for (uint32_t i = 0; i < AVD_HEVC_MAX_SLOTS; ++i) {
                dpb->slots[i].is_ref = false;
                dpb->slots[i].is_long_term = false;
                if (!dpb->slots[i].needed_for_output)
                    dpb->slots[i].in_use = false;
            }
            while (bump_lowest_poc(dpb, bumped_slots, max_bumped, out_bumped) > 0)
                ;
        }
    } else {
        /* ITU-T H.265 8.3.2: build RPS sets and mark non-RPS slots unused. */
        int st_curr_before[16], n_scb = 0;
        int st_curr_after[16], n_sca = 0;
        int lt_curr[16], n_ltc = 0;
        bool keep_slot[AVD_HEVC_MAX_SLOTS];
        memset(keep_slot, 0, sizeof(keep_slot));

        for (uint32_t i = 0; i < sl->st_rps.num_negative_pics; ++i) {
            int32_t rpoc = cur_poc + sl->st_rps.delta_poc_s0[i];
            int slot = find_slot_by_poc(dpb, rpoc);
            if (slot >= 0) {
                keep_slot[slot] = true;
                dpb->slots[slot].is_long_term = false;
                if (sl->st_rps.used_by_curr_pic_s0[i] && n_scb < 16)
                    st_curr_before[n_scb++] = slot;
            }
        }
        for (uint32_t i = 0; i < sl->st_rps.num_positive_pics; ++i) {
            int32_t rpoc = cur_poc + sl->st_rps.delta_poc_s1[i];
            int slot = find_slot_by_poc(dpb, rpoc);
            if (slot >= 0) {
                keep_slot[slot] = true;
                dpb->slots[slot].is_long_term = false;
                if (sl->st_rps.used_by_curr_pic_s1[i] && n_sca < 16)
                    st_curr_after[n_sca++] = slot;
            }
        }

        uint32_t max_lsb = 1u << ((uint32_t)sps->log2_max_pic_order_cnt_lsb_minus4 + 4u);
        int32_t prev_lt_msb = 0;
        uint32_t nlt = (uint32_t)sl->num_long_term_sps + sl->num_long_term_pics;
        for (uint32_t i = 0; i < nlt && i < 16u; ++i) {
            int32_t full_poc = (int32_t)sl->lt_poc_lsb[i];
            if (sl->lt_delta_poc_msb_present[i]) {
                int32_t delta_msb = (i == 0u || i == sl->num_long_term_sps)
                                        ? (int32_t)sl->lt_delta_poc_msb_cycle[i]
                                        : (prev_lt_msb + (int32_t)sl->lt_delta_poc_msb_cycle[i]);
                prev_lt_msb = delta_msb;
                full_poc = cur_poc_msb - delta_msb * (int32_t)max_lsb + (int32_t)sl->lt_poc_lsb[i];
            }
            int slot = find_slot_by_lt(dpb, sl->lt_poc_lsb[i],
                                       sl->lt_delta_poc_msb_present[i], full_poc);
            if (slot >= 0) {
                keep_slot[slot] = true;
                dpb->slots[slot].is_long_term = true;
                if (sl->lt_used_by_curr[i] && n_ltc < 16)
                    lt_curr[n_ltc++] = slot;
            }
        }

        for (uint32_t i = 0; i < AVD_HEVC_MAX_SLOTS; ++i) {
            if (dpb->slots[i].in_use && dpb->slots[i].is_ref && !keep_slot[i]) {
                dpb->slots[i].is_ref = false;
                dpb->slots[i].is_long_term = false;
                if (!dpb->slots[i].needed_for_output)
                    dpb->slots[i].in_use = false;
            }
        }

        /* Add unique active references and build RefPicListTemp0 / Temp1. */
        if (sl->slice_type == AVD_HEVC_SLICE_P || sl->slice_type == AVD_HEVC_SLICE_B) {
            uint8_t temp_l0[32];
            uint32_t n_t0 = 0u;
            uint8_t total_curr = 0u;

            for (int i = 0; i < n_scb; ++i) {
                uint8_t idx = add_active_dpb_entry(out_refs, dpb, st_curr_before[i]);
                if (idx != 0xffu) temp_l0[n_t0++] = idx;
                total_curr++;
            }
            for (int i = 0; i < n_sca; ++i) {
                uint8_t idx = add_active_dpb_entry(out_refs, dpb, st_curr_after[i]);
                if (idx != 0xffu) temp_l0[n_t0++] = idx;
                total_curr++;
            }
            for (int i = 0; i < n_ltc; ++i) {
                uint8_t idx = add_active_dpb_entry(out_refs, dpb, lt_curr[i]);
                if (idx != 0xffu) temp_l0[n_t0++] = idx;
                total_curr++;
            }
            (void)total_curr;

            if (n_t0 > 0u) {
                for (uint32_t i = 0; i <= sl->num_ref_idx_l0_active_minus1 && i < 16u; ++i) {
                    if (sl->ref_pic_list_modification_flag_l0)
                        out_refs->ref_idx_l0[i] = temp_l0[sl->list_entry_l0[i] % n_t0];
                    else
                        out_refs->ref_idx_l0[i] = temp_l0[i % n_t0];
                }
            }

            if (sl->slice_type == AVD_HEVC_SLICE_B) {
                uint8_t temp_l1[32];
                uint32_t n_t1 = 0u;
                for (int i = 0; i < n_sca; ++i) {
                    uint8_t idx = add_active_dpb_entry(out_refs, dpb, st_curr_after[i]);
                    if (idx != 0xffu) temp_l1[n_t1++] = idx;
                }
                for (int i = 0; i < n_scb; ++i) {
                    uint8_t idx = add_active_dpb_entry(out_refs, dpb, st_curr_before[i]);
                    if (idx != 0xffu) temp_l1[n_t1++] = idx;
                }
                for (int i = 0; i < n_ltc; ++i) {
                    uint8_t idx = add_active_dpb_entry(out_refs, dpb, lt_curr[i]);
                    if (idx != 0xffu) temp_l1[n_t1++] = idx;
                }
                if (n_t1 > 0u) {
                    for (uint32_t i = 0; i <= sl->num_ref_idx_l1_active_minus1 && i < 16u; ++i) {
                        if (sl->ref_pic_list_modification_flag_l1)
                            out_refs->ref_idx_l1[i] = temp_l1[sl->list_entry_l1[i] % n_t1];
                        else
                            out_refs->ref_idx_l1[i] = temp_l1[i % n_t1];
                    }
                }
            }
        }
    }

    /* Ensure at least one free slot exists. */
    int free_slot = -1;
    for (uint32_t i = 0; i < AVD_HEVC_MAX_SLOTS; ++i) {
        if (!dpb->slots[i].in_use) {
            free_slot = (int)i;
            break;
        }
    }
    if (free_slot < 0) {
        int r = bump_lowest_poc(dpb, bumped_slots, max_bumped, out_bumped);
        if (r < 0) return r;
        for (uint32_t i = 0; i < AVD_HEVC_MAX_SLOTS; ++i) {
            if (!dpb->slots[i].in_use) {
                free_slot = (int)i;
                break;
            }
        }
    }
    if (free_slot < 0)
        return AVD_HEVC_ERR_NOSPC;

    uint64_t comp_iova = dpb->slots[free_slot].comp_iova;
    uint64_t mv_iova = dpb->slots[free_slot].mv_iova;
    memset(&dpb->slots[free_slot], 0, sizeof(dpb->slots[free_slot]));
    dpb->slots[free_slot].comp_iova = comp_iova;
    dpb->slots[free_slot].mv_iova = mv_iova;
    dpb->slots[free_slot].in_use = true;
    dpb->slots[free_slot].poc = cur_poc;
    dpb->slots[free_slot].poc_lsb = sl->slice_pic_order_cnt_lsb;
    dpb->slots[free_slot].pts = pts;
    dpb->slots[free_slot].dur = dur;
    dpb->slots[free_slot].is_idr = sl->is_idr;
    dpb->slots[free_slot].coded_w = sps->pic_width_in_luma_samples;
    dpb->slots[free_slot].coded_h = sps->pic_height_in_luma_samples;
    dpb->slots[free_slot].disp_w = sps->disp_w;
    dpb->slots[free_slot].disp_h = sps->disp_h;
    dpb->slots[free_slot].crop_left = sps->crop_left;
    dpb->slots[free_slot].crop_top = sps->crop_top;

    dpb->cur_slot = free_slot;
    *out_slot = free_slot;
    return AVD_HEVC_OK;
}

int avd_hevc_dpb_finish_picture(struct avd_hevc_dpb *dpb,
                                const struct avd_hevc_sps *sps,
                                const struct avd_hevc_slice_hdr *sl,
                                int32_t cur_poc, int32_t cur_poc_msb,
                                bool is_intra,
                                int *bumped_slots, uint32_t max_bumped,
                                uint32_t *out_bumped)
{
    if (!dpb || !sps || !sl || !bumped_slots || !out_bumped)
        return AVD_HEVC_ERR_INVAL;
    (void)cur_poc;
    *out_bumped = 0u;

    int slot = dpb->cur_slot;
    if (slot < 0 || slot >= (int)AVD_HEVC_MAX_SLOTS)
        return AVD_HEVC_ERR_INVAL;

    dpb->slots[slot].is_intra = is_intra;
    dpb->slots[slot].is_ref = true; /* H.265: kept as candidate ref until dropped by next RPS */
    dpb->slots[slot].needed_for_output = sl->pic_output_flag;
    dpb->first_pic_after_eos = false;

    /* Update prevTid0Pic only for temporalId == 0 non-RASL/RADL/SLNR pictures. */
    if (sl->nuh_temporal_id_plus1 == 1u &&
        !is_sub_layer_non_ref(sl->nal_unit_type) &&
        sl->nal_unit_type != AVD_HEVC_NAL_RADL_R &&
        sl->nal_unit_type != AVD_HEVC_NAL_RASL_R) {
        dpb->has_prev_tid0 = true;
        dpb->prev_tid0_poc_msb = cur_poc_msb;
        dpb->prev_tid0_poc_lsb = sl->slice_pic_order_cnt_lsb;
    }

    uint32_t max_reorder = dpb->low_latency ? 0u : (uint32_t)sps->max_num_reorder_pics;
    uint32_t max_buf = (uint32_t)sps->max_dec_pic_buffering_minus1 + 1u;
    if (max_buf > AVD_HEVC_MAX_SLOTS)
        max_buf = AVD_HEVC_MAX_SLOTS;

    while (count_needed_for_output(dpb) > max_reorder || count_occupied(dpb) > max_buf) {
        int r = bump_lowest_poc(dpb, bumped_slots, max_bumped, out_bumped);
        if (r <= 0)
            return r;
    }

    dpb->cur_slot = -1;
    return AVD_HEVC_OK;
}

int avd_hevc_dpb_flush(struct avd_hevc_dpb *dpb,
                       int *bumped_slots, uint32_t max_bumped,
                       uint32_t *out_bumped)
{
    if (!dpb || !bumped_slots || !out_bumped)
        return AVD_HEVC_ERR_INVAL;
    *out_bumped = 0u;
    while (bump_lowest_poc(dpb, bumped_slots, max_bumped, out_bumped) > 0)
        ;
    return AVD_HEVC_OK;
}
