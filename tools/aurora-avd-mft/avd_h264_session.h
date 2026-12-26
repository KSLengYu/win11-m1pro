/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_h264_session.h - Win32 \\.\AppleAvd H.264 hardware decoder session.
 */
#pragma once

#include <windows.h>
#include "avd_h264_pack.h"
#include "AppleAvdIoctl.h"
#include "tools/AvdWddmUtil.h"

#ifdef __cplusplus
extern "C" {
#endif

struct avd_h264_frame_out {
    const uint8_t *y_ptr;
    const uint8_t *uv_ptr;
    uint32_t       y_stride;
    uint32_t       disp_w;
    uint32_t       disp_h;
    uint32_t       coded_w;
    uint32_t       coded_h;
    int32_t        poc;
    int64_t        pts;
    int64_t        dur;
    bool           is_idr;
    uint32_t       elapsed_us;
};

typedef int (*avd_h264_frame_cb)(const struct avd_h264_frame_out *frame, void *user);

struct avd_h264_slot_buf {
    bool              allocated;
    AVD_ALLOC_BUF_OUT buf;
};

struct avd_h264_pending_slice {
    struct avd_h264_slice_hdr   hdr;
    struct avd_h264_active_refs refs;
    uint32_t                    bs_off;
    uint32_t                    bs_len;
};

struct avd_h264_session {
    HANDLE       dev;
    AVD_CAPS_OUT caps;
    uint32_t     quirks;

    bool               use_wddm;
    AVD_WDDM_VIDEO_CTX wddm;
    bool               wddm_active;

    struct avd_h264_dpb            dpb;
    struct avd_h264_pic_layout     pic_layout;
    struct avd_h264_scratch_layout scr_layout;

    struct avd_h264_slot_buf slot_bufs[AVD_H264_MAX_SLOTS];
    bool                     scr_allocated;
    AVD_ALLOC_BUF_OUT        scr_buf;
    bool                     bs_allocated;
    AVD_ALLOC_BUF_OUT        bs_buf;

    /* Pending multi-slice picture accumulator. */
    bool                          has_pending;
    uint8_t                       pend_sps_id;
    uint8_t                       pend_pps_id;
    int64_t                       pend_pts;
    int64_t                       pend_dur;
    uint32_t                      pend_bs_used;
    uint32_t                      pend_slice_count;
    uint32_t                      pend_slice_cap;
    struct avd_h264_pending_slice *pend_slices;

    /* Reusable instruction buffer. */
    uint32_t *prog_words;
    uint32_t  prog_cap;

    /* Statistics & diagnostics. */
    uint64_t frames_submitted;
    uint64_t frames_output;
    uint64_t total_hw_us;
    uint32_t last_status;
    uint32_t last_dart_err;
    uint64_t last_dart_fault_addr;
    uint32_t last_vp_status[8];
};

int  avd_h264_session_open(struct avd_h264_session *s, bool use_wddm, bool low_latency);
void avd_h264_session_close(struct avd_h264_session *s);

/* Feed an Annex-B or AVCC buffer (single AU if is_single_au=true, or multi-AU stream). */
int  avd_h264_session_decode(struct avd_h264_session *s,
                             const uint8_t *data, uint32_t len,
                             bool is_avcc, uint8_t nal_len_size,
                             bool is_single_au,
                             int64_t pts, int64_t dur,
                             avd_h264_frame_cb cb, void *user);

/* Submit any accumulated slices and drain all pending DPB frames in POC order. */
int  avd_h264_session_drain(struct avd_h264_session *s,
                            avd_h264_frame_cb cb, void *user);

/* Discard pending slices and reset DPB/POC state (keeps SPS/PPS tables). */
void avd_h264_session_flush(struct avd_h264_session *s);

#ifdef __cplusplus
}
#endif
