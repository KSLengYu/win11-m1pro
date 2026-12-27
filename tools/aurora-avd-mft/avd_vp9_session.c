/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_vp9_session.c - Win32 \\.\AppleAvd VP9 hardware decoder session.
 */

#include "avd_vp9_session.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define AVD_VP9_INIT_BS_BYTES (2u * 1024u * 1024u)

static int avd_vp9_alloc_buf(HANDLE h, uint64_t size, AVD_ALLOC_BUF_OUT *out)
{
    AVD_ALLOC_BUF_IN in = { .Size = size, .Flags = 0u, .Reserved = 0u };
    DWORD br = 0;
    if (!DeviceIoControl(h, IOCTL_AVD_ALLOC_BUF, &in, sizeof(in),
                         out, sizeof(*out), &br, NULL))
        return AVD_VP9_ERR_NOSPC;
    return AVD_VP9_OK;
}

static void avd_vp9_free_buf(HANDLE h, uint64_t handle)
{
    if (handle == 0u || h == INVALID_HANDLE_VALUE)
        return;
    AVD_FREE_BUF_IN in = { .Handle = handle };
    DWORD br = 0;
    (void)DeviceIoControl(h, IOCTL_AVD_FREE_BUF, &in, sizeof(in), NULL, 0, &br, NULL);
}

static void free_pic_and_scratch(struct avd_vp9_session *s)
{
    for (uint32_t i = 0; i < AVD_VP9_MAX_SLOTS; ++i) {
        if (s->slot_bufs[i].allocated) {
            avd_vp9_free_buf(s->dev, s->slot_bufs[i].buf.Handle);
            memset(&s->slot_bufs[i], 0, sizeof(s->slot_bufs[i]));
        }
        s->dpb.slots[i].comp_iova = 0u;
    }
    if (s->scr_allocated) {
        avd_vp9_free_buf(s->dev, s->scr_buf.Handle);
        memset(&s->scr_buf, 0, sizeof(s->scr_buf));
        s->scr_allocated = false;
    }
    s->alloc_w = 0u;
    s->alloc_h = 0u;
    s->alloc_bit_depth = 0u;
    memset(&s->pic_layout, 0, sizeof(s->pic_layout));
    memset(&s->scr_layout, 0, sizeof(s->scr_layout));
}

static int ensure_bs_buf(struct avd_vp9_session *s, uint32_t needed)
{
    if (s->bs_allocated && s->bs_buf.Size >= needed)
        return AVD_VP9_OK;

    uint64_t new_sz = s->bs_allocated ? s->bs_buf.Size : AVD_VP9_INIT_BS_BYTES;
    while (new_sz < needed) {
        if (new_sz >= (32ULL * 1024ULL * 1024ULL))
            return AVD_VP9_ERR_NOSPC;
        new_sz *= 2u;
    }

    AVD_ALLOC_BUF_OUT nb;
    memset(&nb, 0, sizeof(nb));
    int rc = avd_vp9_alloc_buf(s->dev, new_sz, &nb);
    if (rc != AVD_VP9_OK)
        return rc;
    if (s->bs_allocated)
        avd_vp9_free_buf(s->dev, s->bs_buf.Handle);
    s->bs_buf = nb;
    s->bs_allocated = true;
    return AVD_VP9_OK;
}

static int ensure_scratch_and_layout(struct avd_vp9_session *s, uint32_t w, uint32_t h,
                                     uint32_t bit_depth)
{
    uint32_t bd = (bit_depth > 8u) ? 10u : 8u;
    struct avd_vp9_pic_layout need_pic;
    avd_vp9_calc_pic_layout_bd(w, h, bd, &need_pic);

    if (s->scr_allocated && s->alloc_bit_depth == bd &&
        need_pic.buf_w <= s->alloc_w && need_pic.buf_h <= s->alloc_h)
        return AVD_VP9_OK;

    /* Grow only on same bit depth (never shrink mid-stream, preserving active inter refs). */
    uint32_t new_w = (s->alloc_bit_depth == bd && need_pic.buf_w < s->alloc_w) ? s->alloc_w : need_pic.buf_w;
    uint32_t new_h = (s->alloc_bit_depth == bd && need_pic.buf_h < s->alloc_h) ? s->alloc_h : need_pic.buf_h;

    free_pic_and_scratch(s);
    avd_vp9_dpb_reset(&s->dpb);
    memset(&s->last, 0, sizeof(s->last));
    s->seg_reset = true;
    s->color_cur = 0u;

    avd_vp9_calc_pic_layout_bd(new_w, new_h, bd, &s->pic_layout);
    avd_vp9_calc_scratch_layout(new_w, new_h, bd, &s->scr_layout);

    int rc = avd_vp9_alloc_buf(s->dev, s->scr_layout.total_bytes, &s->scr_buf);
    if (rc != AVD_VP9_OK)
        return rc;
    s->scr_allocated = true;
    s->alloc_w = s->pic_layout.buf_w;
    s->alloc_h = s->pic_layout.buf_h;
    s->alloc_bit_depth = (uint8_t)bd;
    memset((void *)(uintptr_t)s->scr_buf.UserVa, 0, (size_t)s->scr_buf.Size);
    return AVD_VP9_OK;
}

static int ensure_slot_buf(struct avd_vp9_session *s, int slot)
{
    if (slot < 0 || slot >= (int)AVD_VP9_MAX_SLOTS)
        return AVD_VP9_ERR_INVAL;
    if (s->slot_bufs[slot].allocated)
        return AVD_VP9_OK;

    int rc = avd_vp9_alloc_buf(s->dev, s->pic_layout.total_bytes, &s->slot_bufs[slot].buf);
    if (rc != AVD_VP9_OK)
        return rc;
    s->slot_bufs[slot].allocated = true;
    memset((void *)(uintptr_t)s->slot_bufs[slot].buf.UserVa, 0,
           (size_t)s->slot_bufs[slot].buf.Size);
    s->dpb.slots[slot].comp_iova = s->slot_bufs[slot].buf.Iova + s->pic_layout.comp_off;
    return AVD_VP9_OK;
}

int avd_vp9_session_open(struct avd_vp9_session *s, bool use_wddm)
{
    if (!s)
        return AVD_VP9_ERR_INVAL;
    memset(s, 0, sizeof(*s));
    s->dev = INVALID_HANDLE_VALUE;
    s->use_wddm = use_wddm;
    avd_vp9_parser_reset(&s->parser);
    avd_vp9_dpb_init(&s->dpb);
    s->seg_reset = true;

    s->dev = CreateFileA(APPLE_AVD_USER_PATH, GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (s->dev == INVALID_HANDLE_VALUE)
        return AVD_VP9_ERR_NOTSUP;

    DWORD br = 0;
    if (!DeviceIoControl(s->dev, IOCTL_AVD_GET_CAPS, NULL, 0,
                         &s->caps, sizeof(s->caps), &br, NULL)) {
        avd_vp9_session_close(s);
        return AVD_VP9_ERR_NOTSUP;
    }

    if (!s->caps.Ready || !s->caps.QfwActive ||
        (s->caps.Capabilities & APPLE_AVD_CAP_VP9) == 0u) {
        avd_vp9_session_close(s);
        return AVD_VP9_ERR_NOTSUP;
    }
    s->quirks = s->caps.Quirks;

    s->prog_cap = APPLE_AVD_MAX_PROG_WORDS;
    s->prog_words = (uint32_t *)calloc(s->prog_cap, sizeof(uint32_t));
    if (!s->prog_words) {
        avd_vp9_session_close(s);
        return AVD_VP9_ERR_NOSPC;
    }

    if (use_wddm)
        s->wddm_active = AvdWddmVideoInit(&s->wddm, 1u) != 0;

    return AVD_VP9_OK;
}

void avd_vp9_session_close(struct avd_vp9_session *s)
{
    if (!s)
        return;
    if (s->dev != INVALID_HANDLE_VALUE) {
        free_pic_and_scratch(s);
        if (s->bs_allocated) {
            avd_vp9_free_buf(s->dev, s->bs_buf.Handle);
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
}

static int emit_slot(struct avd_vp9_session *s, int slot,
                     int64_t pts, int64_t dur, bool from_existing,
                     uint32_t elapsed_us, avd_vp9_frame_cb cb, void *user)
{
    if (slot < 0 || slot >= (int)AVD_VP9_MAX_SLOTS || !s->slot_bufs[slot].allocated)
        return AVD_VP9_ERR_INVAL;

    const struct avd_vp9_dpb_slot *ds = &s->dpb.slots[slot];
    const uint8_t *base = (const uint8_t *)(uintptr_t)s->slot_bufs[slot].buf.UserVa;

    struct avd_vp9_frame_out fo;
    memset(&fo, 0, sizeof(fo));
    fo.y_ptr = base + s->pic_layout.y_off;
    fo.uv_ptr = base + s->pic_layout.uv_off;
    fo.y_stride = s->pic_layout.y_stride;
    fo.bit_depth = s->pic_layout.bit_depth;
    fo.disp_w = ds->width;
    fo.disp_h = ds->height;
    fo.coded_w = s->pic_layout.buf_w;
    fo.coded_h = s->pic_layout.buf_h;
    fo.pts = pts;
    fo.dur = dur;
    fo.is_keyframe = ds->is_keyframe;
    fo.from_existing = from_existing;
    fo.elapsed_us = elapsed_us;

    s->frames_output++;
    if (cb)
        return cb(&fo, user);
    return AVD_VP9_OK;
}

static int decode_single_frame(struct avd_vp9_session *s,
                               const uint8_t *data, uint32_t len,
                               int64_t pts, int64_t dur,
                               avd_vp9_frame_cb cb, void *user)
{
    struct avd_vp9_frame_hdr hdr;
    int rc = avd_vp9_parse_uncompressed_header(&s->parser, data, len, &hdr);
    if (rc != AVD_VP9_OK)
        return rc;

    if (hdr.show_existing_frame) {
        int ref_slot = avd_vp9_dpb_get_ref_slot(&s->dpb, hdr.frame_to_show_map_idx);
        if (ref_slot < 0)
            return AVD_VP9_ERR_INVAL;
        return emit_slot(s, ref_slot, pts, dur, true, 0u, cb, user);
    }

    bool intra_only = (hdr.flags & (AVD_VP9_FRAME_FLAG_KEY_FRAME |
                                    AVD_VP9_FRAME_FLAG_INTRA_ONLY)) != 0u;
    bool past_indep = (hdr.flags & (AVD_VP9_FRAME_FLAG_KEY_FRAME |
                                    AVD_VP9_FRAME_FLAG_INTRA_ONLY |
                                    AVD_VP9_FRAME_FLAG_ERROR_RESILIENT)) != 0u;

    /* Copy frame contexts locally so errors never corrupt parser state. */
    struct avd_vp9_frame_context next_fctx[4];
    memcpy(next_fctx, s->parser.frame_context, sizeof(next_fctx));
    uint8_t fctx_idx = avd_vp9_reset_frame_ctx(&hdr, next_fctx);
    hdr.frame_context_idx = fctx_idx;

    struct avd_vp9_frame_context working_probs = next_fctx[fctx_idx];
    rc = avd_vp9_parse_compressed_header(data, len, &hdr, &working_probs);
    if (rc != AVD_VP9_OK)
        return rc;

    rc = ensure_scratch_and_layout(s, hdr.width, hdr.height, hdr.bit_depth);
    if (rc != AVD_VP9_OK)
        return rc;

    int cur_slot = avd_vp9_dpb_alloc_slot(&s->dpb);
    if (cur_slot < 0)
        return AVD_VP9_ERR_NOSPC;
    rc = ensure_slot_buf(s, cur_slot);
    if (rc != AVD_VP9_OK)
        return rc;

    /* Validate reference slots & scaling before touching HW state. */
    const struct avd_vp9_dpb_slot *refs[AVD_VP9_REFS_PER_FRAME] = { NULL, NULL, NULL };
    if (!intra_only) {
        for (uint32_t i = 0; i < AVD_VP9_REFS_PER_FRAME; ++i) {
            int rs = avd_vp9_dpb_get_ref_slot(&s->dpb, hdr.ref_frame_idx[i]);
            if (rs < 0) {
                /* Fallback to cur_slot for uninitialized refs, matching avd_get_ref_buf. */
                struct avd_vp9_dpb_slot *tmp = &s->dpb.slots[cur_slot];
                tmp->width = hdr.width;
                tmp->height = hdr.height;
                tmp->comp = s->pic_layout.comp;
                refs[i] = tmp;
            } else {
                const struct avd_vp9_dpb_slot *rb = &s->dpb.slots[rs];
                if (!avd_vp9_ref_scale_valid(rb->width, rb->height, hdr.width, hdr.height))
                    return AVD_VP9_ERR_INVAL;
                refs[i] = rb;
            }
        }
    }

    rc = ensure_bs_buf(s, len + 64u);
    if (rc != AVD_VP9_OK)
        return rc;
    uint8_t *bs_dst = (uint8_t *)(uintptr_t)s->bs_buf.UserVa;
    memcpy(bs_dst, data, len);
    memset(bs_dst + len, 0, 64u);

    uint8_t *scr_base = (uint8_t *)(uintptr_t)s->scr_buf.UserVa;
    uint64_t scr_iova = s->scr_buf.Iova;

    bool same_size = s->last.valid && s->last.width == hdr.width && s->last.height == hdr.height;
    bool seg_reset = s->seg_reset;
    if (s->last.valid && (past_indep || !same_size)) {
        memset(scr_base + s->scr_layout.seg_off, 0, s->scr_layout.seg_size);
        seg_reset = true;
    } else if (past_indep) {
        memset(scr_base + s->scr_layout.seg_off, 0, s->scr_layout.seg_size);
        seg_reset = true;
    }

    /* Populate probs DMA and zero counts DMA before every submit. */
    struct avd_vp9_probs *dma_probs = (struct avd_vp9_probs *)(scr_base + s->scr_layout.probs_off);
    avd_vp9_fill_probs_dma(dma_probs, &hdr, &working_probs);

    struct avd_vp9_frame_symbol_counts *dma_counts =
        (struct avd_vp9_frame_symbol_counts *)(scr_base + s->scr_layout.counts_off);
    memset(dma_counts, 0, sizeof(*dma_counts));

    uint64_t pic_iova = s->slot_bufs[cur_slot].buf.Iova;
    uint64_t cur_color_iova = scr_iova + s->scr_layout.color_off[s->color_cur & 1u];

    struct avd_vp9_pack_params pp;
    memset(&pp, 0, sizeof(pp));
    pp.hdr = &hdr;
    pp.last = &s->last;
    pp.seg_reset = seg_reset;
    pp.quirks = s->quirks;
    pp.y_iova = pic_iova + s->pic_layout.y_off;
    pp.uv_iova = pic_iova + s->pic_layout.uv_off;
    pp.y_stride = s->pic_layout.y_stride;
    pp.comp_iova = pic_iova + s->pic_layout.comp_off;
    pp.comp = &s->pic_layout.comp;
    for (uint32_t i = 0; i < AVD_VP9_REFS_PER_FRAME; ++i)
        pp.refs[i] = refs[i];
    pp.counts_iova = scr_iova + s->scr_layout.counts_off;
    pp.probs_iova = scr_iova + s->scr_layout.probs_off;
    pp.above_info_iova = scr_iova + s->scr_layout.above_info_off;
    pp.seg_iova = scr_iova + s->scr_layout.seg_off;
    pp.cur_color_iova = cur_color_iova;
    pp.ip_above_iova = scr_iova + s->scr_layout.ip_above_off;
    pp.lf_above_iova = scr_iova + s->scr_layout.lf_above_off;
    pp.lf_left_iova = scr_iova + s->scr_layout.lf_left_off;
    pp.lf_left_info_iova = scr_iova + s->scr_layout.lf_left_info_off;
    pp.az_left_iova = scr_iova + s->scr_layout.az_left_off;
    pp.coded_iova = s->bs_buf.Iova;

    uint32_t prog_n = 0u, pp_kicks = 1u;
    rc = avd_vp9_pack_picture(&pp, s->prog_words, s->prog_cap, &prog_n, &pp_kicks);
    if (rc != AVD_VP9_OK)
        return rc;

    size_t in_bytes = offsetof(AVD_SUBMIT_IN, Words) + (size_t)prog_n * sizeof(uint32_t);
    AVD_SUBMIT_IN *sub_in = (AVD_SUBMIT_IN *)calloc(1, in_bytes);
    if (!sub_in)
        return AVD_VP9_ERR_NOSPC;
    sub_in->Codec = APPLE_AVD_CODEC_VP9;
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

    s->last_vp_used = sub_out.VpUsed;
    s->last_status = sub_out.Status;
    s->last_dart_err = sub_out.DartError;
    s->last_dart_fault_addr = sub_out.DartFaultAddr;
    memcpy(s->last_vp_status, sub_out.VpStatus, sizeof(s->last_vp_status));

    if (!ok || sub_out.Status != 0u || sub_out.DartError != 0u)
        return AVD_VP9_ERR_INVAL;

    s->frames_submitted++;
    s->total_hw_us += sub_out.ElapsedUs;

    /* Commit forward/backward probability adaptation after HW completion. */
    bool last_is_kf = (s->last.flags & AVD_VP9_FRAME_FLAG_KEY_FRAME) != 0u;
    avd_vp9_update_probs(next_fctx, &hdr, &working_probs, dma_counts,
                         s->last.valid, last_is_kf);
    memcpy(s->parser.frame_context, next_fctx, sizeof(next_fctx));
    avd_vp9_parser_commit_frame(&s->parser, &hdr);
    avd_vp9_dpb_commit(&s->dpb, cur_slot, &hdr, &s->pic_layout.comp, pts, dur);

    s->last.valid = true;
    s->last.flags = hdr.flags;
    s->last.width = hdr.width;
    s->last.height = hdr.height;
    s->last.color_iova = cur_color_iova;
    s->last.seg_flags = hdr.seg.flags;

    if ((hdr.seg.flags & AVD_VP9_SEG_FLAG_ENABLED) &&
        (hdr.seg.flags & AVD_VP9_SEG_FLAG_UPDATE_MAP))
        s->seg_reset = false;
    else
        s->seg_reset = seg_reset;

    s->color_cur ^= 1u;

    if (hdr.flags & AVD_VP9_FRAME_FLAG_SHOW_FRAME)
        return emit_slot(s, cur_slot, pts, dur, false, sub_out.ElapsedUs, cb, user);
    return AVD_VP9_OK;
}

int avd_vp9_session_decode(struct avd_vp9_session *s,
                            const uint8_t *data, uint32_t len,
                            int64_t pts, int64_t dur,
                            avd_vp9_frame_cb cb, void *user)
{
    if (!s || !data || len == 0u)
        return AVD_VP9_OK;

    struct avd_vp9_superframe_entry entries[AVD_VP9_MAX_SUPERFRAME_FRAMES];
    uint32_t count = 0u;
    int rc = avd_vp9_split_superframe(data, len, entries, AVD_VP9_MAX_SUPERFRAME_FRAMES, &count);
    if (rc != AVD_VP9_OK)
        return rc;

    for (uint32_t i = 0; i < count; ++i) {
        rc = decode_single_frame(s, data + entries[i].offset, entries[i].size,
                                 pts, dur, cb, user);
        if (rc != AVD_VP9_OK)
            return rc;
    }
    return AVD_VP9_OK;
}

void avd_vp9_session_flush(struct avd_vp9_session *s)
{
    if (!s)
        return;
    avd_vp9_parser_reset(&s->parser);
    avd_vp9_dpb_reset(&s->dpb);
    memset(&s->last, 0, sizeof(s->last));
    s->seg_reset = true;
    s->color_cur = 0u;
    if (s->scr_allocated && s->scr_layout.seg_size > 0u) {
        uint8_t *scr_base = (uint8_t *)(uintptr_t)s->scr_buf.UserVa;
        memset(scr_base + s->scr_layout.seg_off, 0, s->scr_layout.seg_size);
    }
}
