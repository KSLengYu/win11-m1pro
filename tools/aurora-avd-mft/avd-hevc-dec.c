/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd-hevc-dec.c - Standalone ARM64 CLI HEVC (H.265) hardware decoder for AppleAvd.sys.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "avd_hevc_session.h"

struct dump_ctx {
    FILE    *out;
    uint32_t max_frames;
    uint32_t frames;
    uint32_t disp_w;
    uint32_t disp_h;
    bool     print_frames;
};

static uint32_t fnv1a_32(const uint8_t *p, uint32_t n)
{
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static int on_frame(const struct avd_hevc_frame_out *f, void *user)
{
    struct dump_ctx *dc = (struct dump_ctx *)user;
    if (dc->max_frames > 0u && dc->frames >= dc->max_frames)
        return AVD_HEVC_OK;

    dc->disp_w = f->disp_w;
    dc->disp_h = f->disp_h;

    if (dc->out) {
        for (uint32_t y = 0; y < f->disp_h; ++y)
            fwrite(f->y_ptr + (size_t)y * f->y_stride, 1, f->disp_w, dc->out);
        for (uint32_t y = 0; y < f->disp_h / 2u; ++y)
            fwrite(f->uv_ptr + (size_t)y * f->y_stride, 1, f->disp_w, dc->out);
    }

    if (dc->print_frames) {
        uint32_t yc = fnv1a_32(f->y_ptr, f->disp_w);
        printf("FRAME %u: %ux%u (coded %ux%u) poc=%d idr=%u y_row0_fnv=0x%08x hw_us=%u\n",
               dc->frames, f->disp_w, f->disp_h, f->coded_w, f->coded_h,
               f->poc, f->is_idr ? 1u : 0u, yc, f->elapsed_us);
    }

    dc->frames++;
    return AVD_HEVC_OK;
}

int main(int argc, char **argv)
{
    const char *in_path = NULL;
    const char *out_path = NULL;
    uint32_t max_frames = 0;
    bool use_wddm = true;
    bool low_latency = false;
    bool print_frames = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--in") == 0 && i + 1 < argc) in_path = argv[++i];
        else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out_path = argv[++i];
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) max_frames = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--wddm") == 0) use_wddm = true;
        else if (strcmp(argv[i], "--no-wddm") == 0) use_wddm = false;
        else if (strcmp(argv[i], "--low-latency") == 0) low_latency = true;
        else if (strcmp(argv[i], "--verbose") == 0) print_frames = true;
        else if (!in_path && argv[i][0] != '-') in_path = argv[i];
        else {
            fprintf(stderr, "Usage: %s [--in] <file.h265> [--out file.nv12] [--frames N] [--wddm|--no-wddm] [--low-latency] [--verbose]\n", argv[0]);
            return 1;
        }
    }

    if (!in_path) {
        fprintf(stderr, "ERROR: specify input .h265 file\n");
        return 1;
    }

    FILE *fin = fopen(in_path, "rb");
    if (!fin) {
        fprintf(stderr, "ERROR: cannot open %s\n", in_path);
        return 1;
    }
    fseek(fin, 0, SEEK_END);
    long flen = ftell(fin);
    fseek(fin, 0, SEEK_SET);
    if (flen <= 0) {
        fclose(fin);
        fprintf(stderr, "ERROR: empty input\n");
        return 1;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)flen);
    if (!buf || fread(buf, 1, (size_t)flen, fin) != (size_t)flen) {
        free(buf);
        fclose(fin);
        fprintf(stderr, "ERROR: read failed\n");
        return 1;
    }
    fclose(fin);

    struct avd_hevc_session sess;
    int rc = avd_hevc_session_open(&sess, use_wddm, low_latency);
    if (rc != AVD_HEVC_OK) {
        free(buf);
        fprintf(stderr, "ERROR: open AppleAvd HEVC session failed: %d\n", rc);
        return 1;
    }

    struct dump_ctx dc = {0};
    dc.max_frames = max_frames;
    dc.print_frames = print_frames;
    if (out_path) {
        dc.out = fopen(out_path, "wb");
        if (!dc.out) {
            avd_hevc_session_close(&sess);
            free(buf);
            fprintf(stderr, "ERROR: cannot open output %s\n", out_path);
            return 1;
        }
    }

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    rc = avd_hevc_session_decode(&sess, buf, (uint32_t)flen, false, 0, false, 0, 1, on_frame, &dc);
    if (rc == AVD_HEVC_OK)
        rc = avd_hevc_session_drain(&sess, on_frame, &dc);

    QueryPerformanceCounter(&t1);
    double wall_ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
    double hw_fps = (sess.total_hw_us > 0u) ? ((double)sess.frames_submitted * 1e6 / (double)sess.total_hw_us) : 0.0;
    double wall_fps = (wall_ms > 0.0) ? ((double)dc.frames * 1000.0 / wall_ms) : 0.0;

    if (dc.out)
        fclose(dc.out);
    free(buf);

    printf("HEVC_DEC: rc=%d sub=%llu out=%u size=%ux%u hw_us=%llu hw_fps=%.1f wall_ms=%.2f wall_fps=%.1f "
           "status=%u dart_err=0x%x@0x%llx vp=[0x%x,0x%x,0x%x,0x%x]\n",
           rc,
           (unsigned long long)sess.frames_submitted, dc.frames,
           dc.disp_w, dc.disp_h,
           (unsigned long long)sess.total_hw_us, hw_fps, wall_ms, wall_fps,
           sess.last_status, sess.last_dart_err, (unsigned long long)sess.last_dart_fault_addr,
           sess.last_vp_status[0], sess.last_vp_status[1],
           sess.last_vp_status[2], sess.last_vp_status[3]);

    if (sess.wddm_active) {
        printf("WDDM_NODE1: brackets=%llu/%llu errs=%llu/%llu\n",
               (unsigned long long)sess.wddm.submittedCount,
               (unsigned long long)sess.wddm.completedCount,
               (unsigned long long)sess.wddm.submitErrors,
               (unsigned long long)sess.wddm.escapeErrors);
    }

    avd_hevc_session_close(&sess);
    return (rc == AVD_HEVC_OK && dc.frames > 0u && sess.last_dart_err == 0u) ? 0 : 2;
}
