/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_h264_session.c - Win32 \\.\AppleAvd H.264 hardware decoder session.
 */

#include "avd_h264_session.h"
#include "avd_h264_bitstream.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AVD_H264_INIT_BS_BYTES  (2u * 1024u * 1024u)
#define AVD_H264_INIT_SLICE_CAP 64u

static int avd_alloc_buf(HANDLE h, uint64_t size, AVD_ALLOC_BUF_OUT *out)
{
    AVD_ALLOC_BUF_IN in = { .Size = size, .Flags = 0u, .Reserved = 0u };
    DWORD br = 0;
    if (!DeviceIoControl(h, IOCTL_AVD_ALLOC_BUF, &in, sizeof(in),
                         out, sizeof(*out), &br, NULL)) {
        return AVD_H264_ERR_NOSPC;
    }
    return AVD_H264_OK;
}

static void avd_free_buf(HANDLE h, uint64_t handle)
{
    if (handle == 0u || h == INVALID_HANDLE_VALUE)
        return;
    AVD_FREE_BUF_IN in = { .Handle = handle };
    DWORD br = 0;
    (void)DeviceIoControl(h, IOCTL_AVD_FREE_BUF, &in, sizeof(in), NULL, 0, &br, NULL);
}

static void free_picture_buffers(struct avd_h264_session *s)
{
    for (uint32_t i = 0; i < AVD_H264_MAX_SLOTS; ++i) {
        if (s->slot_bufs[i].allocated) {
            avd_free_buf(s->dev, s->slot_bufs[i].buf.Handle);
            memset(&s->slot_bufs[i], 0, sizeof(s->slot_bufs[i]));
        }
        s->dpb.slots[i].comp_iova = 0u;
        s->dpb.slots[i].mv_iova = 0u;
    }
    if (s->scr_allocated) {
        avd_free_buf(s->dev, s->scr_buf.Handle);
        memset(&s->scr_buf, 0, sizeof(s->scr_buf));
        s->scr_allocated = false;
    }
    memset(&s->pic_layout, 0, sizeof(s->pic_layout));
    memset(&s->scr_layout, 0, sizeof(s->scr_layout));
}

static int ensure_bitstream_buf(struct avd_h264_session *s, uint32_t needed)
{
    if (s->bs_allocated && s->bs_buf.Size >= needed)
        return AVD_H264_OK;

    uint64_t new_size = s->bs_allocated ? s->bs_buf.Size : AVD_H264_INIT_BS_BYTES;
    while (new_size < needed) {
        if (new_size >= (32ULL * 1024ULL * 1024ULL))
            return AVD_H264_ERR_NOSPC;
        new_size *= 2u;
    }

    AVD_ALLOC_BUF_OUT nb;
    memset(&nb, 0, sizeof(nb));
    int rc = avd_alloc_buf(s->dev, new_size, &nb);
    if (rc != AVD_H264_OK)
        return rc;

    if (s->bs_allocated) {
        if (s->pend_bs_used > 0u) {
            memcpy((void *)(uintptr_t)nb.UserVa,
                   (const void *)(uintptr_t)s->bs_buf.UserVa,
                   s->pend_bs_used);
        }
        avd_free_buf(s->dev, s->bs_buf.Handle);
    }
    s->bs_buf = nb;
    s->bs_allocated = true;
    return AVD_H264_OK;
}

static int ensure_layout_and_scratch(struct avd_h264_session *s,
                                     const struct avd_h264_sps *sps)
{
    if (s->pic_layout.coded_w == sps->coded_w &&
        s->pic_layout.coded_h == sps->coded_h &&
        s->scr_allocated) {
        return AVD_H264_OK;
    }

    free_picture_buffers(s);
    avd_h264_calc_pic_layout(sps->coded_w, sps->coded_h, s->quirks, &s->pic_layout);
    avd_h264_calc_scratch_layout(sps->coded_w, s->quirks, &s->scr_layout);

    int rc = avd_alloc_buf(s->dev, s->scr_layout.total_bytes, &s->scr_buf);
    if (rc != AVD_H264_OK)
        return rc;
    s->scr_allocated = true;
    memset((void *)(uintptr_t)s->scr_buf.UserVa, 0, (size_t)s->scr_buf.Size);
    return AVD_H264_OK;
}

static int ensure_slot_buf(struct avd_h264_session *s, int slot)
{
    if (slot < 0 || slot >= (int)AVD_H264_MAX_SLOTS)
        return AVD_H264_ERR_INVAL;
    if (s->slot_bufs[slot].allocated)
        return AVD_H264_OK;

    int rc = avd_alloc_buf(s->dev, s->pic_layout.total_bytes, &s->slot_bufs[slot].buf);
    if (rc != AVD_H264_OK)
        return rc;
    s->slot_bufs[slot].allocated = true;
    memset((void *)(uintptr_t)s->slot_bufs[slot].buf.UserVa, 0,
           (size_t)s->slot_bufs[slot].buf.Size);
    s->dpb.slots[slot].comp_iova = s->slot_bufs[slot].buf.Iova + s->pic_layout.comp_off;
    s->dpb.slots[slot].mv_iova = s->slot_bufs[slot].buf.Iova + s->pic_layout.mv_off;
    return AVD_H264_OK;
}

int avd_h264_session_open(struct avd_h264_session *s, bool use_wddm, bool low_latency)
{
    if (!s)
        return AVD_H264_ERR_INVAL;
    memset(s, 0, sizeof(*s));
    s->dev = INVALID_HANDLE_VALUE;
    s->use_wddm = use_wddm;
    avd_h264_dpb_init(&s->dpb);
    s->dpb.low_latency = low_latency;

    s->dev = CreateFileA(APPLE_AVD_USER_PATH, GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (s->dev == INVALID_HANDLE_VALUE)
        return AVD_H264_ERR_NOTSUP;

    DWORD br = 0;
    if (!DeviceIoControl(s->dev, IOCTL_AVD_GET_CAPS, NULL, 0,
                         &s->caps, sizeof(s->caps), &br, NULL)) {
        avd_h264_session_close(s);
        return AVD_H264_ERR_NOTSUP;
    }

    if (!s->caps.Ready || !s->caps.QfwActive ||
        (s->caps.Capabilities & APPLE_AVD_CAP_H264) == 0u) {
        avd_h264_session_close(s);
        return AVD_H264_ERR_NOTSUP;
    }
    s->quirks = s->caps.Quirks;

    s->prog_cap = APPLE_AVD_MAX_PROG_WORDS;
    s->prog_words = (uint32_t *)calloc(s->prog_cap, sizeof(uint32_t));
    s->pend_slice_cap = AVD_H264_INIT_SLICE_CAP;
    s->pend_slices = (struct avd_h264_pending_slice *)calloc(
        s->pend_slice_cap, sizeof(struct avd_h264_pending_slice));
    if (!s->prog_words || !s->pend_slices) {
        avd_h264_session_close(s);
        return AVD_H264_ERR_NOSPC;
    }

    if (use_wddm)
        s->wddm_active = AvdWddmVideoInit(&s->wddm, 1u) != 0;

    return AVD_H264_OK;
}

void avd_h264_session_close(struct avd_h264_session *s)
{
    if (!s)
        return;
    if (s->dev != INVALID_HANDLE_VALUE) {
        free_picture_buffers(s);
        if (s->bs_allocated) {
            avd_free_buf(s->dev, s->bs_buf.Handle);
            s->bs_allocated = false;
        }
        CloseHandle(s->dev);
        s->dev = INVALID_HANDLE_VALUE;
    }
    if (s->wddm_active) {
        AvdWddmVideoClose(&s->wddm);
        s->wddm_active = false;
    }
    free(s->prog_words);
    s->prog_words = NULL;
    free(s->pend_slices);
    s->pend_slices = NULL;
}

static int emit_bumped_slots(struct avd_h264_session *s,
                             const int *bumped, uint32_t count,
                             avd_h264_frame_cb cb, void *user,
                             uint32_t elapsed_us)
{
    for (uint32_t i = 0; i < count; ++i) {
        int slot = bumped[i];
        if (slot < 0 || slot >= (int)AVD_H264_MAX_SLOTS || !s->slot_bufs[slot].allocated)
            continue;
        const struct avd_h264_dpb_slot *ds = &s->dpb.slots[slot];
        const uint8_t *base = (const uint8_t *)(uintptr_t)s->slot_bufs[slot].buf.UserVa;
        uint32_t stride = ds->coded_w;

        struct avd_h264_frame_out fo;
        memset(&fo, 0, sizeof(fo));
        fo.y_ptr = base + (size_t)(ds->crop_top * 2u) * stride + (size_t)(ds->crop_left * 2u);
        fo.uv_ptr = base + s->pic_layout.uv_off +
                    (size_t)ds->crop_top * stride + (size_t)(ds->crop_left * 2u);
        fo.y_stride = stride;
        fo.disp_w = ds->disp_w;
        fo.disp_h = ds->disp_h;
        fo.coded_w = ds->coded_w;
        fo.coded_h = ds->coded_h;
        fo.poc = ds->poc;
        fo.pts = ds->pts;
        fo.dur = ds->dur;
        fo.is_idr = ds->is_idr;
        fo.elapsed_us = elapsed_us;

        s->frames_output++;
        if (cb) {
            int rc = cb(&fo, user);
            if (rc != AVD_H264_OK)
                return rc;
        }
    }
    return AVD_H264_OK;
}

static int submit_pending_picture(struct avd_h264_session *s,
                                  avd_h264_frame_cb cb, void *user)
{
    if (!s->has_pending || s->pend_slice_count == 0u) {
        s->has_pending = false;
        s->pend_slice_count = 0u;
        s->pend_bs_used = 0u;
        return AVD_H264_OK;
    }

    const struct avd_h264_sps *sps = &s->dpb.sps[s->pend_sps_id];
    const struct avd_h264_pps *pps = &s->dpb.pps[s->pend_pps_id];
    const struct avd_h264_slice_hdr *first = &s->pend_slices[0].hdr;

    int rc = ensure_layout_and_scratch(s, sps);
    if (rc != AVD_H264_OK)
        return rc;

    int32_t poc_msb = 0, fn_off = 0;
    int32_t cur_poc = avd_h264_dpb_compute_poc(&s->dpb, sps, first, &poc_msb, &fn_off);

    int bumped[AVD_H264_MAX_SLOTS];
    uint32_t n_bumped = 0;
    int cur_slot = -1;

    /* Build ref lists BEFORE start_picture unmarks refs on IDR. */
    uint8_t pic_num_refs = 0;
    struct avd_h264_ref_entry pic_refs_dpb[AVD_H264_MAX_DPB_REFS];
    memset(pic_refs_dpb, 0, sizeof(pic_refs_dpb));

    if (!first->is_idr) {
        for (uint32_t i = 0; i < s->pend_slice_count; ++i) {
            rc = avd_h264_dpb_build_ref_lists(&s->dpb, sps, &s->pend_slices[i].hdr,
                                              cur_poc, &s->pend_slices[i].refs);
            if (rc != AVD_H264_OK)
                goto fail_reset_pending;
            if (i == 0u) {
                pic_num_refs = s->pend_slices[0].refs.num_active;
                memcpy(pic_refs_dpb, s->pend_slices[0].refs.dpb, sizeof(pic_refs_dpb));
            }
        }
    }

    rc = avd_h264_dpb_start_picture(&s->dpb, sps, first, cur_poc,
                                    s->pend_pts, s->pend_dur,
                                    bumped, AVD_H264_MAX_SLOTS, &n_bumped,
                                    &cur_slot);
    if (rc != AVD_H264_OK)
        goto fail_reset_pending;

    if (n_bumped > 0u) {
        rc = emit_bumped_slots(s, bumped, n_bumped, cb, user, 0u);
        if (rc != AVD_H264_OK)
            goto fail_reset_pending;
    }

    rc = ensure_slot_buf(s, cur_slot);
    if (rc != AVD_H264_OK)
        goto fail_reset_pending;

    /* Track whether every slice of this picture is I-slice for B-slice col_intra. */
    bool intra_only = true;
    for (uint32_t i = 0; i < s->pend_slice_count; ++i) {
        if (s->pend_slices[i].hdr.slice_type != AVD_H264_SLICE_I) {
            intra_only = false;
            break;
        }
    }
    s->dpb.slots[cur_slot].is_intra_only = intra_only;

    struct avd_h264_slice_input *sin = (struct avd_h264_slice_input *)calloc(
        s->pend_slice_count, sizeof(struct avd_h264_slice_input));
    if (!sin) {
        rc = AVD_H264_ERR_NOSPC;
        goto fail_reset_pending;
    }
    for (uint32_t i = 0; i < s->pend_slice_count; ++i) {
        sin[i].hdr = &s->pend_slices[i].hdr;
        sin[i].refs = &s->pend_slices[i].refs;
        sin[i].coded_iova = s->bs_buf.Iova + s->pend_slices[i].bs_off;
        sin[i].coded_len = s->pend_slices[i].bs_len;
        if (s->pend_slices[i].refs.has_col && s->pend_slices[i].refs.col_slot >= 0)
            sin[i].col_mv_iova = s->dpb.slots[s->pend_slices[i].refs.col_slot].mv_iova;
    }

    uint64_t pic_iova = s->slot_bufs[cur_slot].buf.Iova;
    uint64_t scr_iova = s->scr_buf.Iova;
    memset((void *)(uintptr_t)s->scr_buf.UserVa, 0, (size_t)s->scr_layout.total_bytes);

    struct avd_h264_pack_params pp;
    memset(&pp, 0, sizeof(pp));
    pp.sps = sps;
    pp.pps = pps;
    pp.quirks = s->quirks;
    pp.cur_poc = cur_poc;
    pp.is_idr = first->is_idr;
    pp.y_iova = pic_iova + s->pic_layout.y_off;
    pp.uv_iova = pic_iova + s->pic_layout.uv_off;
    pp.y_stride = s->pic_layout.y_stride;
    pp.comp_iova = pic_iova + s->pic_layout.comp_off;
    pp.mv_iova = pic_iova + s->pic_layout.mv_off;
    pp.above_info_iova = scr_iova + s->scr_layout.above_info_off;
    pp.pipe_state_iova = scr_iova + s->scr_layout.pipe_state_off;
    pp.ip_above_iova = scr_iova + s->scr_layout.ip_above_off;
    pp.lf_above_iova = scr_iova + s->scr_layout.lf_above_off;
    pp.lf_above_info_iova = scr_iova + s->scr_layout.lf_above_info_off;
    pp.mv_above_info_iova = scr_iova + s->scr_layout.mv_above_info_off;
    pp.comp = &s->pic_layout.comp;
    pp.num_refs = pic_num_refs;
    pp.refs_dpb = pic_refs_dpb;
    pp.dpb_slots = s->dpb.slots;
    pp.num_slices = s->pend_slice_count;
    pp.slices = sin;

    uint32_t prog_n = 0;
    rc = avd_h264_pack_picture(&pp, s->prog_words, s->prog_cap, &prog_n);
    free(sin);
    if (rc != AVD_H264_OK)
        goto fail_reset_pending;

    size_t in_bytes = offsetof(AVD_SUBMIT_IN, Words) + (size_t)prog_n * sizeof(uint32_t);
    AVD_SUBMIT_IN *sub_in = (AVD_SUBMIT_IN *)calloc(1, in_bytes);
    if (!sub_in) {
        rc = AVD_H264_ERR_NOSPC;
        goto fail_reset_pending;
    }
    sub_in->Codec = APPLE_AVD_CODEC_H264;
    sub_in->ProgWords = prog_n;
    sub_in->PpKicks = 1u;
    sub_in->TimeoutMs = 2000u;
    memcpy(sub_in->Words, s->prog_words, (size_t)prog_n * sizeof(uint32_t));

    AVD_SUBMIT_OUT sub_out;
    memset(&sub_out, 0, sizeof(sub_out));
    DWORD br = 0;
    uint64_t wtag = s->wddm_active ? AvdWddmVideoBegin(&s->wddm, 1500u) : 0ULL;
    BOOL ok = DeviceIoControl(s->dev, IOCTL_AVD_SUBMIT, sub_in, (DWORD)in_bytes,
                              &sub_out, sizeof(sub_out), &br, NULL);
    if (wtag != 0ULL)
        AvdWddmVideoEnd(&s->wddm, wtag);
    free(sub_in);

    s->last_status = sub_out.Status;
    s->last_dart_err = sub_out.DartError;
    s->last_dart_fault_addr = sub_out.DartFaultAddr;
    memcpy(s->last_vp_status, sub_out.VpStatus, sizeof(s->last_vp_status));

    if (!ok || sub_out.Status != 0u || sub_out.DartError != 0u) {
        rc = AVD_H264_ERR_INVAL;
        goto fail_reset_pending;
    }

    s->frames_submitted++;
    s->total_hw_us += sub_out.ElapsedUs;

    /* Combine slice markings: if any slice is reference, picture is reference. */
    struct avd_h264_slice_hdr mark_hdr = *first;
    for (uint32_t i = 0; i < s->pend_slice_count; ++i) {
        if (s->pend_slices[i].hdr.adaptive_ref_pic_marking) {
            mark_hdr.adaptive_ref_pic_marking = true;
            mark_hdr.mmco_count = s->pend_slices[i].hdr.mmco_count;
            memcpy(mark_hdr.mmco, s->pend_slices[i].hdr.mmco, sizeof(mark_hdr.mmco));
        }
        if (s->pend_slices[i].hdr.long_term_reference)
            mark_hdr.long_term_reference = true;
        if (s->pend_slices[i].hdr.no_output_of_prior_pics)
            mark_hdr.no_output_of_prior_pics = true;
    }

    s->has_pending = false;
    s->pend_slice_count = 0u;
    s->pend_bs_used = 0u;

    n_bumped = 0;
    rc = avd_h264_dpb_finish_picture(&s->dpb, sps, &mark_hdr, cur_poc, poc_msb, fn_off,
                                     bumped, AVD_H264_MAX_SLOTS, &n_bumped);
    if (rc != AVD_H264_OK)
        return rc;

    if (n_bumped > 0u)
        return emit_bumped_slots(s, bumped, n_bumped, cb, user, sub_out.ElapsedUs);
    return AVD_H264_OK;

fail_reset_pending:
    s->has_pending = false;
    s->pend_slice_count = 0u;
    s->pend_bs_used = 0u;
    return rc;
}

static bool is_new_picture_slice(const struct avd_h264_session *s,
                                 const struct avd_h264_sps *sps,
                                 const struct avd_h264_slice_hdr *sl)
{
    if (!s->has_pending || s->pend_slice_count == 0u)
        return false;
    const struct avd_h264_slice_hdr *p = &s->pend_slices[0].hdr;
    if (sl->first_mb_in_slice == 0u)
        return true;
    if (sl->frame_num != p->frame_num)
        return true;
    if (sl->pps_id != p->pps_id)
        return true;
    if ((sl->nal_ref_idc == 0u) != (p->nal_ref_idc == 0u))
        return true;
    if (sl->is_idr != p->is_idr)
        return true;
    if (sl->is_idr && sl->idr_pic_id != p->idr_pic_id)
        return true;
    if (sps->pic_order_cnt_type == 0u &&
        (sl->pic_order_cnt_lsb != p->pic_order_cnt_lsb ||
         sl->delta_pic_order_cnt_bottom != p->delta_pic_order_cnt_bottom))
        return true;
    if (sps->pic_order_cnt_type == 1u &&
        (sl->delta_pic_order_cnt[0] != p->delta_pic_order_cnt[0] ||
         sl->delta_pic_order_cnt[1] != p->delta_pic_order_cnt[1]))
        return true;
    return false;
}

int avd_h264_session_decode(struct avd_h264_session *s,
                            const uint8_t *data, uint32_t len,
                            bool is_avcc, uint8_t nal_len_size,
                            bool is_single_au,
                            int64_t pts, int64_t dur,
                            avd_h264_frame_cb cb, void *user)
{
    if (!s || !data || len == 0u)
        return AVD_H264_OK;

    uint32_t cursor = 0;
    struct avd_h264_nalu nalu;
    int ret;

    for (;;) {
        ret = is_avcc
            ? avd_h264_next_nalu_avcc(data, len, nal_len_size, &cursor, &nalu)
            : avd_h264_next_nalu_annexb(data, len, &cursor, &nalu);
        if (ret == 0)
            break;
        if (ret < 0)
            return ret;

        const uint8_t *nal = data + nalu.off;
        switch (nalu.nal_unit_type) {
        case AVD_H264_NAL_SPS: {
            if (!is_single_au && s->has_pending) {
                int rc = submit_pending_picture(s, cb, user);
                if (rc != AVD_H264_OK)
                    return rc;
            }
            struct avd_h264_sps sps;
            int rc = avd_h264_parse_sps(nal, nalu.len, &sps);
            if (rc != AVD_H264_OK)
                return rc;
            s->dpb.sps[sps.sps_id] = sps;
            break;
        }
        case AVD_H264_NAL_PPS: {
            if (!is_single_au && s->has_pending) {
                int rc = submit_pending_picture(s, cb, user);
                if (rc != AVD_H264_OK)
                    return rc;
            }
            struct avd_h264_pps pps;
            int rc = avd_h264_parse_pps(nal, nalu.len, s->dpb.sps, &pps);
            if (rc != AVD_H264_OK)
                return rc;
            s->dpb.pps[pps.pps_id] = pps;
            break;
        }
        case AVD_H264_NAL_AUD:
            if (!is_single_au && s->has_pending) {
                int rc = submit_pending_picture(s, cb, user);
                if (rc != AVD_H264_OK)
                    return rc;
            }
            break;
        case AVD_H264_NAL_SLICE:
        case AVD_H264_NAL_IDR_SLICE: {
            struct avd_h264_slice_hdr sl;
            uint8_t sps_id = 0;
            int rc = avd_h264_parse_slice_header(nal, nalu.len,
                                                 nalu.nal_ref_idc, nalu.nal_unit_type,
                                                 s->dpb.sps, s->dpb.pps,
                                                 &sl, &sps_id);
            if (rc != AVD_H264_OK)
                return rc;

            const struct avd_h264_sps *sps = &s->dpb.sps[sps_id];
            if (!is_single_au && is_new_picture_slice(s, sps, &sl)) {
                rc = submit_pending_picture(s, cb, user);
                if (rc != AVD_H264_OK)
                    return rc;
            }

            if (s->pend_slice_count >= s->pend_slice_cap) {
                uint32_t ncap = s->pend_slice_cap * 2u;
                struct avd_h264_pending_slice *np = (struct avd_h264_pending_slice *)realloc(
                    s->pend_slices, ncap * sizeof(*np));
                if (!np)
                    return AVD_H264_ERR_NOSPC;
                s->pend_slices = np;
                s->pend_slice_cap = ncap;
            }

            uint32_t sd_off = sl.slice_data_off;
            uint32_t sd_len = nalu.len - sd_off;
            uint32_t aligned_off = (s->pend_bs_used + 15u) & ~15u;
            rc = ensure_bitstream_buf(s, aligned_off + sd_len + 16u);
            if (rc != AVD_H264_OK)
                return rc;

            uint8_t *dst = (uint8_t *)(uintptr_t)s->bs_buf.UserVa + aligned_off;
            memcpy(dst, nal + sd_off, sd_len);
            memset(dst + sd_len, 0, 16u);

            struct avd_h264_pending_slice *ps = &s->pend_slices[s->pend_slice_count++];
            memset(ps, 0, sizeof(*ps));
            ps->hdr = sl;
            ps->bs_off = aligned_off;
            ps->bs_len = sd_len;
            s->pend_bs_used = aligned_off + sd_len;

            if (!s->has_pending) {
                s->has_pending = true;
                s->pend_sps_id = sps_id;
                s->pend_pps_id = sl.pps_id;
                s->pend_pts = pts;
                s->pend_dur = dur;
            }
            break;
        }
        default:
            /* SEI / Filler / EOS / EOSTREAM ignored */
            break;
        }
    }

    if (is_single_au && s->has_pending)
        return submit_pending_picture(s, cb, user);
    return AVD_H264_OK;
}

int avd_h264_session_drain(struct avd_h264_session *s,
                           avd_h264_frame_cb cb, void *user)
{
    if (!s)
        return AVD_H264_ERR_INVAL;
    if (s->has_pending) {
        int rc = submit_pending_picture(s, cb, user);
        if (rc != AVD_H264_OK)
            return rc;
    }
    int bumped[AVD_H264_MAX_SLOTS];
    uint32_t n = avd_h264_dpb_drain(&s->dpb, bumped, AVD_H264_MAX_SLOTS);
    if (n > 0u)
        return emit_bumped_slots(s, bumped, n, cb, user, 0u);
    return AVD_H264_OK;
}

void avd_h264_session_flush(struct avd_h264_session *s)
{
    if (!s)
        return;
    s->has_pending = false;
    s->pend_slice_count = 0u;
    s->pend_bs_used = 0u;
    avd_h264_dpb_flush(&s->dpb);
}
