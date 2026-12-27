/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_vp9_session.h - Win32 \\.\AppleAvd VP9 hardware decoder session.
 */
#pragma once

#include <windows.h>
#include "avd_vp9_bitstream.h"
#include "avd_vp9_dpb.h"
#include "avd_vp9_pack.h"
#include "AppleAvdIoctl.h"
#include "tools/AvdWddmUtil.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*avd_vp9_frame_cb)(const struct avd_vp9_frame_out *frame, void *user);

struct avd_vp9_slot_buf {
    bool              allocated;
    AVD_ALLOC_BUF_OUT buf;
};

struct avd_vp9_session {
    HANDLE       dev;
    AVD_CAPS_OUT caps;
    uint32_t     quirks;

    bool               use_wddm;
    AVD_WDDM_VIDEO_CTX wddm;
    bool               wddm_active;

    struct avd_vp9_parser_state    parser;
    struct avd_vp9_dpb             dpb;
    struct avd_vp9_last_info       last;
    bool                           seg_reset;
    uint32_t                       color_cur;

    uint32_t                       alloc_w;
    uint32_t                       alloc_h;
    uint8_t                        alloc_bit_depth;
    struct avd_vp9_pic_layout      pic_layout;
    struct avd_vp9_scratch_layout  scr_layout;

    struct avd_vp9_slot_buf slot_bufs[AVD_VP9_MAX_SLOTS];
    bool                    scr_allocated;
    AVD_ALLOC_BUF_OUT       scr_buf;
    bool                    bs_allocated;
    AVD_ALLOC_BUF_OUT       bs_buf;

    uint32_t *prog_words;
    uint32_t  prog_cap;

    /* Statistics & diagnostics. */
    uint64_t frames_submitted;
    uint64_t frames_output;
    uint64_t total_hw_us;
    uint32_t last_vp_used;
    uint32_t last_status;
    uint32_t last_dart_err;
    uint64_t last_dart_fault_addr;
    uint32_t last_vp_status[8];
};

int  avd_vp9_session_open(struct avd_vp9_session *s, bool use_wddm);
void avd_vp9_session_close(struct avd_vp9_session *s);

int  avd_vp9_session_decode(struct avd_vp9_session *s,
                            const uint8_t *data, uint32_t len,
                            int64_t pts, int64_t dur,
                            avd_vp9_frame_cb cb, void *user);

void avd_vp9_session_flush(struct avd_vp9_session *s);

#ifdef __cplusplus
}
#endif
