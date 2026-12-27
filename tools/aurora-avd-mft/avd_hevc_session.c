/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_hevc_session.c - Win32 \\.\AppleAvd HEVC (H.265) hardware decoder session.
 */

#include "avd_hevc_session.h"
#include "avd_hevc_bitstream.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AVD_HEVC_INIT_BS_BYTES  (2u * 1024u * 1024u)
#define AVD_HEVC_INIT_SLICE_CAP 64u

static int avd_hevc_alloc_buf(HANDLE h, uint64_t size, AVD_ALLOC_BUF_OUT *out)
{
    AVD_ALLOC_BUF_IN in = { .Size = size, .Flags = 0u, .Reserved = 0u };
    DWORD br = 0;
    if (!DeviceIoControl(h, IOCTL_AVD_ALLOC_BUF, &in, sizeof(in),
                         out, sizeof(*out), &br, NULL)) {
        return AVD_HEVC_ERR_NOSPC;
    }
    return AVD_HEVC_OK;
}

static void avd_hevc_free_buf(HANDLE h, uint64_t handle)
{
    if (handle == 0u || h == INVALID_HANDLE_VALUE)
        return;
    AVD_FREE_BUF_IN in = { .Handle = handle };
    DWORD br = 0;
    (void)DeviceIoControl(h, IOCTL_AVD_FREE_BUF, &in, sizeof(in), NULL, 0, &br, NULL);
}

static void free_picture_buffers(struct avd_hevc_session *s)
{
    for (uint32_t i = 0; i < AVD_HEVC_MAX_SLOTS; ++i) {
        if (s->slot_bufs[i].allocated) {
            avd_hevc_free_buf(s->dev, s->slot_bufs[i].buf.Handle);
            memset(&s->slot_bufs[i], 0, sizeof(s->slot_bufs[i]));
        }
        s->dpb.slots[i].comp_iova = 0u;
        s->dpb.slots[i].mv_iova = 0u;
    }
    if (s->scr_allocated) {
        avd_hevc_free_buf(s->dev, s->scr_buf.Handle);
        memset(&s->scr_buf, 0, sizeof(s->scr_buf));
        s->scr_allocated = false;
    }
    s->scr_coded_w = 0u;
    s->scr_coded_h = 0u;
    memset(&s->pic_layout, 0, sizeof(s->pic_layout));
    memset(&s->scr_layout, 0, sizeof(s->scr_layout));
}

static int ensure_bitstream_buf(struct avd_hevc_session *s, uint32_t needed)
{
    if (s->bs_allocated && s->bs_buf.Size >= needed)
        return AVD_HEVC_OK;

    uint64_t new_size = s->bs_allocated ? s->bs_buf.Size : AVD_HEVC_INIT_BS_BYTES;
    while (new_size < needed) {
        if (new_size >= (32ULL * 1024ULL * 1024ULL))
            return AVD_HEVC_ERR_NOSPC;
        new_size *= 2u;
    }

    AVD_ALLOC_BUF_OUT nb;
    memset(&nb, 0, sizeof(nb));
    int rc = avd_hevc_alloc_buf(s->dev, new_size, &nb);
    if (rc != AVD_HEVC_OK)
        return rc;

    if (s->bs_allocated) {
        if (s->pend_bs_used > 0u) {
            memcpy((void *)(uintptr_t)nb.UserVa,
                   (const void *)(uintptr_t)s->bs_buf.UserVa,
                   s->pend_bs_used);
        }
        avd_hevc_free_buf(s->dev, s->bs_buf.Handle);
    }
    s->bs_buf = nb;
    s->bs_allocated = true;
    return AVD_HEVC_OK;
}

static int ensure_layout_and_scratch(struct avd_hevc_session *s,
                                     const struct avd_hevc_sps *sps,
                                     const struct avd_hevc_pps *pps,
                                     const struct avd_hevc_tile_info *ti)
{
    uint32_t bd = 8u + sps->bit_depth_luma_minus8;
    struct avd_hevc_scratch_layout want_scr;
    avd_hevc_calc_scratch_layout(sps, pps, ti, &want_scr);

    if (s->pic_layout.coded_w == sps->pic_width_in_luma_samples &&
        s->pic_layout.coded_h == sps->pic_height_in_luma_samples &&
        s->pic_layout.bit_depth == bd &&
        s->scr_allocated &&
        s->scr_buf.Size >= want_scr.total_bytes) {
        s->scr_layout = want_scr;
        return AVD_HEVC_OK;
    }

    if (s->pic_layout.coded_w != sps->pic_width_in_luma_samples ||
        s->pic_layout.coded_h != sps->pic_height_in_luma_samples ||
        s->pic_layout.bit_depth != bd) {
        free_picture_buffers(s);
        avd_hevc_calc_pic_layout_bd(sps->pic_width_in_luma_samples,
                                    sps->pic_height_in_luma_samples,
                                    bd,
                                    &s->pic_layout);
    } else if (s->scr_allocated) {
        avd_hevc_free_buf(s->dev, s->scr_buf.Handle);
        s->scr_allocated = false;
    }

    s->scr_layout = want_scr;
    int rc = avd_hevc_alloc_buf(s->dev, s->scr_layout.total_bytes, &s->scr_buf);
    if (rc != AVD_HEVC_OK)
        return rc;
    s->scr_allocated = true;
    s->scr_coded_w = sps->pic_width_in_luma_samples;
    s->scr_coded_h = sps->pic_height_in_luma_samples;
    memset((void *)(uintptr_t)s->scr_buf.UserVa, 0, (size_t)s->scr_buf.Size);
    return AVD_HEVC_OK;
}

static int ensure_slot_buf(struct avd_hevc_session *s, int slot)
{
    if (slot < 0 || slot >= (int)AVD_HEVC_MAX_SLOTS)
        return AVD_HEVC_ERR_INVAL;
    if (s->slot_bufs[slot].allocated)
        return AVD_HEVC_OK;

    int rc = avd_hevc_alloc_buf(s->dev, s->pic_layout.total_bytes, &s->slot_bufs[slot].buf);
    if (rc != AVD_HEVC_OK)
        return rc;
    s->slot_bufs[slot].allocated = true;
    memset((void *)(uintptr_t)s->slot_bufs[slot].buf.UserVa, 0,
           (size_t)s->slot_bufs[slot].buf.Size);
    s->dpb.slots[slot].comp_iova = s->slot_bufs[slot].buf.Iova + s->pic_layout.comp_off;
    s->dpb.slots[slot].mv_iova = s->slot_bufs[slot].buf.Iova + s->pic_layout.mv_off;
    return AVD_HEVC_OK;
}

int avd_hevc_session_open(struct avd_hevc_session *s, bool use_wddm, bool low_latency)
{
    if (!s)
        return AVD_HEVC_ERR_INVAL;
    memset(s, 0, sizeof(*s));
    s->dev = INVALID_HANDLE_VALUE;
    s->use_wddm = use_wddm;
    avd_hevc_dpb_init(&s->dpb);
    s->dpb.low_latency = low_latency;

    s->dev = CreateFileA(APPLE_AVD_USER_PATH, GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (s->dev == INVALID_HANDLE_VALUE)
        return AVD_HEVC_ERR_NOTSUP;

    DWORD br = 0;
    if (!DeviceIoControl(s->dev, IOCTL_AVD_GET_CAPS, NULL, 0,
                         &s->caps, sizeof(s->caps), &br, NULL)) {
        avd_hevc_session_close(s);
        return AVD_HEVC_ERR_NOTSUP;
    }

    if (!s->caps.Ready || !s->caps.QfwActive ||
        (s->caps.Capabilities & APPLE_AVD_CAP_HEVC) == 0u) {
        avd_hevc_session_close(s);
        return AVD_HEVC_ERR_NOTSUP;
    }
    s->quirks = s->caps.Quirks;

    s->prog_cap = APPLE_AVD_MAX_PROG_WORDS;
    s->prog_words = (uint32_t *)calloc(s->prog_cap, sizeof(uint32_t));
    s->pend_slice_cap = AVD_HEVC_INIT_SLICE_CAP;
    s->pend_slices = (struct avd_hevc_pending_slice *)calloc(
        s->pend_slice_cap, sizeof(struct avd_hevc_pending_slice));
    if (!s->prog_words || !s->pend_slices) {
        avd_hevc_session_close(s);
        return AVD_HEVC_ERR_NOSPC;
    }

    if (use_wddm)
        s->wddm_active = AvdWddmVideoInit(&s->wddm, 1u) != 0;

    return AVD_HEVC_OK;
}

void avd_hevc_session_close(struct avd_hevc_session *s)
{
    if (!s)
        return;
    if (s->dev != INVALID_HANDLE_VALUE) {
        free_picture_buffers(s);
        if (s->bs_allocated) {
            avd_hevc_free_buf(s->dev, s->bs_buf.Handle);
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

static int emit_bumped_slots(struct avd_hevc_session *s,
                             const int *bumped, uint32_t count,
                             avd_hevc_frame_cb cb, void *user,
                             uint32_t elapsed_us)
{
    for (uint32_t i = 0; i < count; ++i) {
        int slot = bumped[i];
        if (slot < 0 || slot >= (int)AVD_HEVC_MAX_SLOTS || !s->slot_bufs[slot].allocated)
            continue;
        const struct avd_hevc_dpb_slot *ds = &s->dpb.slots[slot];
        const uint8_t *base = (const uint8_t *)(uintptr_t)s->slot_bufs[slot].buf.UserVa;
        uint32_t stride = s->pic_layout.y_stride;
        uint32_t bps = (s->pic_layout.bit_depth > 8u) ? 2u : 1u;

        struct avd_hevc_frame_out fo;
        memset(&fo, 0, sizeof(fo));
        fo.y_ptr = base + (size_t)ds->crop_top * stride + (size_t)ds->crop_left * bps;
        fo.uv_ptr = base + s->pic_layout.uv_off +
                    (size_t)(ds->crop_top / 2u) * stride + (size_t)ds->crop_left * bps;
        fo.y_stride = stride;
        fo.bit_depth = s->pic_layout.bit_depth;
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
            if (rc != AVD_HEVC_OK)
                return rc;
        }
    }
    return AVD_HEVC_OK;
}

static int submit_pending_picture(struct avd_hevc_session *s,
                                  avd_hevc_frame_cb cb, void *user)
{
    if (!s->has_pending || s->pend_slice_count == 0u) {
        s->has_pending = false;
        s->pend_slice_count = 0u;
        s->pend_bs_used = 0u;
        return AVD_HEVC_OK;
    }

    const struct avd_hevc_sps *sps = &s->dpb.sps[s->pend_sps_id];
    const struct avd_hevc_pps *pps = &s->dpb.pps[s->pend_pps_id];
    const struct avd_hevc_slice_hdr *first = &s->pend_slices[0].hdr;

    uint32_t ctb_log2 = (uint32_t)sps->log2_min_luma_coding_block_size_minus3 + 3u +
                        (uint32_t)sps->log2_diff_max_min_luma_coding_block_size;
    uint32_t ctb_size = 1u << ctb_log2;
    uint32_t pic_ctbs = ((sps->pic_width_in_luma_samples + ctb_size - 1u) / ctb_size) *
                        ((sps->pic_height_in_luma_samples + ctb_size - 1u) / ctb_size);
    uint32_t *rs_to_ts = NULL, *tile_ids = NULL;
    if (pps->tiles_enabled) {
        rs_to_ts = (uint32_t *)calloc(pic_ctbs, sizeof(uint32_t));
        tile_ids = (uint32_t *)calloc(pic_ctbs, sizeof(uint32_t));
        if (!rs_to_ts || !tile_ids) {
            free(rs_to_ts);
            free(tile_ids);
            return AVD_HEVC_ERR_NOSPC;
        }
    }

    struct avd_hevc_tile_info ti;
    int rc = avd_hevc_compute_tiles(sps, pps, &ti, rs_to_ts, tile_ids, pps->tiles_enabled ? pic_ctbs : 0u);
    if (rc != AVD_HEVC_OK) {
        free(rs_to_ts);
        free(tile_ids);
        goto fail_reset_pending;
    }

    rc = ensure_layout_and_scratch(s, sps, pps, &ti);
    if (rc != AVD_HEVC_OK) {
        free(rs_to_ts);
        free(tile_ids);
        goto fail_reset_pending;
    }

    int32_t poc_msb = 0;
    int32_t cur_poc = avd_hevc_dpb_compute_poc(&s->dpb, sps, first, &poc_msb);

    struct avd_hevc_active_refs active_refs;
    int bumped[AVD_HEVC_MAX_SLOTS];
    uint32_t n_bumped = 0u;
    int cur_slot = -1;

    rc = avd_hevc_dpb_start_picture(&s->dpb, sps, first, cur_poc, poc_msb,
                                    s->pend_pts, s->pend_dur,
                                    &active_refs,
                                    bumped, AVD_HEVC_MAX_SLOTS, &n_bumped,
                                    &cur_slot);
    if (rc != AVD_HEVC_OK) {
        free(rs_to_ts);
        free(tile_ids);
        goto fail_reset_pending;
    }

    if (n_bumped > 0u) {
        rc = emit_bumped_slots(s, bumped, n_bumped, cb, user, 0u);
        if (rc != AVD_HEVC_OK) {
            free(rs_to_ts);
            free(tile_ids);
            goto fail_reset_pending;
        }
    }

    rc = ensure_slot_buf(s, cur_slot);
    if (rc != AVD_HEVC_OK) {
        free(rs_to_ts);
        free(tile_ids);
        goto fail_reset_pending;
    }

    struct avd_hevc_slice_input *sin = (struct avd_hevc_slice_input *)calloc(
        s->pend_slice_count, sizeof(struct avd_hevc_slice_input));
    if (!sin) {
        free(rs_to_ts);
        free(tile_ids);
        rc = AVD_HEVC_ERR_NOSPC;
        goto fail_reset_pending;
    }
    for (uint32_t i = 0; i < s->pend_slice_count; ++i) {
        s->pend_slices[i].hdr.slice_pic_order_cnt = cur_poc;
        sin[i].hdr = &s->pend_slices[i].hdr;
        sin[i].nal_iova = s->bs_buf.Iova + s->pend_slices[i].bs_off;
        sin[i].nal_len = s->pend_slices[i].bs_len;
    }

    uint64_t pic_iova = s->slot_bufs[cur_slot].buf.Iova;
    uint64_t scr_iova = s->scr_buf.Iova;
    memset((void *)(uintptr_t)s->scr_buf.UserVa, 0, (size_t)s->scr_buf.Size);

    struct avd_hevc_pack_params pp;
    memset(&pp, 0, sizeof(pp));
    pp.sps = sps;
    pp.pps = pps;
    pp.scaling = pps->pps_scaling_list_data_present ? &pps->scaling : &sps->scaling;
    pp.quirks = s->quirks;
    pp.cur_poc = cur_poc;
    pp.is_idr = first->is_idr;
    pp.y_iova = pic_iova + s->pic_layout.y_off;
    pp.uv_iova = pic_iova + s->pic_layout.uv_off;
    pp.y_stride = s->pic_layout.y_stride;
    pp.comp_iova = pic_iova + s->pic_layout.comp_off;
    pp.mv_iova = pic_iova + s->pic_layout.mv_off;
    pp.ip_above_iova = scr_iova + s->scr_layout.ip_above_off;
    pp.mv_above_info_iova = scr_iova + s->scr_layout.mv_above_info_off;
    pp.lf_above_iova = scr_iova + s->scr_layout.lf_above_off;
    pp.lf_above_info_iova = scr_iova + s->scr_layout.lf_above_info_off;
    pp.az_above_iova = scr_iova + s->scr_layout.az_above_off;
    pp.lf_left_iova = scr_iova + s->scr_layout.lf_left_off;
    pp.lf_left_info_iova = scr_iova + s->scr_layout.lf_left_info_off;
    pp.sw_left_iova = scr_iova + s->scr_layout.sw_left_off;
    pp.comp = &s->pic_layout.comp;
    pp.refs = &active_refs;
    pp.dpb_slots = s->dpb.slots;
    pp.tile_info = &ti;
    pp.num_slices = s->pend_slice_count;
    pp.slices = sin;

    uint32_t prog_n = 0u, pp_kicks = 1u;
    rc = avd_hevc_pack_picture(&pp, s->prog_words, s->prog_cap, &prog_n, &pp_kicks);
    free(sin);
    free(rs_to_ts);
    free(tile_ids);
    if (rc != AVD_HEVC_OK)
        goto fail_reset_pending;

    size_t in_bytes = offsetof(AVD_SUBMIT_IN, Words) + (size_t)prog_n * sizeof(uint32_t);
    AVD_SUBMIT_IN *sub_in = (AVD_SUBMIT_IN *)calloc(1, in_bytes);
    if (!sub_in) {
        rc = AVD_HEVC_ERR_NOSPC;
        goto fail_reset_pending;
    }
    sub_in->Codec = APPLE_AVD_CODEC_HEVC;
    sub_in->ProgWords = prog_n;
    sub_in->PpKicks = pp_kicks;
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
        rc = AVD_HEVC_ERR_INVAL;
        goto fail_reset_pending;
    }

    s->frames_submitted++;
    s->total_hw_us += sub_out.ElapsedUs;

    bool is_intra = (first->slice_type == AVD_HEVC_SLICE_I);
    struct avd_hevc_slice_hdr mark_hdr = *first;
    s->has_pending = false;
    s->pend_slice_count = 0u;
    s->pend_bs_used = 0u;

    n_bumped = 0u;
    rc = avd_hevc_dpb_finish_picture(&s->dpb, sps, &mark_hdr, cur_poc, poc_msb,
                                     is_intra, bumped, AVD_HEVC_MAX_SLOTS, &n_bumped);
    if (rc != AVD_HEVC_OK)
        return rc;

    if (n_bumped > 0u)
        return emit_bumped_slots(s, bumped, n_bumped, cb, user, sub_out.ElapsedUs);
    return AVD_HEVC_OK;

fail_reset_pending:
    s->has_pending = false;
    s->pend_slice_count = 0u;
    s->pend_bs_used = 0u;
    return rc;
}

static bool is_vcl_nal(uint8_t nut)
{
    return nut <= 23u;
}

int avd_hevc_session_decode(struct avd_hevc_session *s,
                            const uint8_t *data, uint32_t len,
                            bool is_hvcc, uint8_t nal_len_size,
                            bool is_single_au,
                            int64_t pts, int64_t dur,
                            avd_hevc_frame_cb cb, void *user)
{
    if (!s || !data || len == 0u)
        return AVD_HEVC_OK;

    uint32_t nal_cap = 256u;
    struct avd_hevc_nalu *nals = (struct avd_hevc_nalu *)calloc(nal_cap, sizeof(*nals));
    if (!nals)
        return AVD_HEVC_ERR_NOSPC;

    uint32_t n_nals = 0u;
    int rc;
    for (;;) {
        rc = is_hvcc
                 ? avd_hevc_split_hvcc(data, len, nal_len_size, nals, nal_cap, &n_nals)
                 : avd_hevc_split_annexb(data, len, nals, nal_cap, &n_nals);
        if (rc == AVD_HEVC_ERR_NOSPC && nal_cap < 16384u) {
            nal_cap *= 2u;
            struct avd_hevc_nalu *tmp = (struct avd_hevc_nalu *)realloc(nals, nal_cap * sizeof(*nals));
            if (!tmp) { free(nals); return AVD_HEVC_ERR_NOSPC; }
            nals = tmp;
            continue;
        }
        break;
    }
    if (rc != AVD_HEVC_OK) {
        free(nals);
        return rc;
    }

    for (uint32_t i = 0; i < n_nals; ++i) {
        const uint8_t *nal = data + nals[i].off;
        uint32_t nlen = nals[i].len;
        uint8_t nut = nals[i].nal_unit_type;

        if (nut == AVD_HEVC_NAL_SPS) {
            struct avd_hevc_sps sps;
            rc = avd_hevc_parse_sps(nal, nlen, &sps);
            if (rc != AVD_HEVC_OK) { free(nals); return rc; }
            if (s->has_pending) {
                rc = submit_pending_picture(s, cb, user);
                if (rc != AVD_HEVC_OK) { free(nals); return rc; }
            }
            s->dpb.sps[sps.sps_id] = sps;
        } else if (nut == AVD_HEVC_NAL_PPS) {
            struct avd_hevc_pps pps;
            rc = avd_hevc_parse_pps(nal, nlen, s->dpb.sps, &pps);
            if (rc != AVD_HEVC_OK) { free(nals); return rc; }
            if (s->has_pending) {
                rc = submit_pending_picture(s, cb, user);
                if (rc != AVD_HEVC_OK) { free(nals); return rc; }
            }
            s->dpb.pps[pps.pps_id] = pps;
        } else if (nut == AVD_HEVC_NAL_AUD) {
            if (s->has_pending) {
                rc = submit_pending_picture(s, cb, user);
                if (rc != AVD_HEVC_OK) { free(nals); return rc; }
            }
        } else if (nut == AVD_HEVC_NAL_EOS_NUT || nut == AVD_HEVC_NAL_EOB_NUT) {
            if (s->has_pending) {
                rc = submit_pending_picture(s, cb, user);
                if (rc != AVD_HEVC_OK) { free(nals); return rc; }
            }
            s->dpb.first_pic_after_eos = true;
        } else if (is_vcl_nal(nut)) {
            struct avd_hevc_slice_hdr sh;
            rc = avd_hevc_parse_slice_header(nal, nlen, s->dpb.sps, s->dpb.pps,
                                             s->has_last_indep ? &s->last_indep : NULL,
                                             &sh);
            if (rc != AVD_HEVC_OK) { free(nals); return rc; }

            if (s->has_pending && sh.first_slice_segment_in_pic) {
                rc = submit_pending_picture(s, cb, user);
                if (rc != AVD_HEVC_OK) { free(nals); return rc; }
            }

            if (!sh.dependent_slice_segment) {
                s->last_indep = sh;
                s->has_last_indep = true;
            }

            if (!s->has_pending) {
                s->has_pending = true;
                s->pend_pps_id = sh.pps_id;
                s->pend_sps_id = s->dpb.pps[sh.pps_id].sps_id;
                s->pend_pts = pts;
                s->pend_dur = dur;
                s->pend_bs_used = 0u;
                s->pend_slice_count = 0u;
            }

            if (s->pend_slice_count >= s->pend_slice_cap) {
                uint32_t nc = s->pend_slice_cap * 2u;
                struct avd_hevc_pending_slice *tmp = (struct avd_hevc_pending_slice *)realloc(
                    s->pend_slices, (size_t)nc * sizeof(*tmp));
                if (!tmp) { free(nals); return AVD_HEVC_ERR_NOSPC; }
                s->pend_slices = tmp;
                s->pend_slice_cap = nc;
            }

            uint32_t bs_off = (s->pend_bs_used + 63u) & ~63u;
            uint32_t need = bs_off + nlen + 64u;
            rc = ensure_bitstream_buf(s, need);
            if (rc != AVD_HEVC_OK) { free(nals); return rc; }

            uint8_t *dst = (uint8_t *)(uintptr_t)s->bs_buf.UserVa + bs_off;
            memcpy(dst, nal, nlen);
            memset(dst + nlen, 0, 16u); /* safe tail padding for HW bitstream reader */

            struct avd_hevc_pending_slice *ps = &s->pend_slices[s->pend_slice_count++];
            ps->hdr = sh;
            ps->bs_off = bs_off;
            ps->bs_len = nlen;
            s->pend_bs_used = bs_off + nlen + 16u;
        }
    }

    free(nals);

    if (is_single_au && s->has_pending)
        return submit_pending_picture(s, cb, user);
    return AVD_HEVC_OK;
}

int avd_hevc_session_drain(struct avd_hevc_session *s,
                           avd_hevc_frame_cb cb, void *user)
{
    if (!s)
        return AVD_HEVC_ERR_INVAL;
    if (s->has_pending) {
        int rc = submit_pending_picture(s, cb, user);
        if (rc != AVD_HEVC_OK)
            return rc;
    }
    int bumped[AVD_HEVC_MAX_SLOTS];
    uint32_t n_bumped = 0u;
    int rc = avd_hevc_dpb_flush(&s->dpb, bumped, AVD_HEVC_MAX_SLOTS, &n_bumped);
    if (rc != AVD_HEVC_OK)
        return rc;
    if (n_bumped > 0u)
        return emit_bumped_slots(s, bumped, n_bumped, cb, user, 0u);
    return AVD_HEVC_OK;
}

void avd_hevc_session_flush(struct avd_hevc_session *s)
{
    if (!s)
        return;
    s->has_pending = false;
    s->has_last_indep = false;
    s->pend_slice_count = 0u;
    s->pend_bs_used = 0u;
    avd_hevc_dpb_reset(&s->dpb);
}
