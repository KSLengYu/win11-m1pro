/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd-h264-dec.c - Standalone ARM64 CLI H.264 hardware decoder for AppleAvd.sys.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "avd_h264_session.h"
#include "avd-test-vec.h"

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

static int on_frame(const struct avd_h264_frame_out *f, void *user)
{
    struct dump_ctx *dc = (struct dump_ctx *)user;
    if (dc->max_frames > 0u && dc->frames >= dc->max_frames)
        return AVD_H264_OK;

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
    return AVD_H264_OK;
}

/* Minimal bitwriter to synthesize matching SPS/PPS for --vec. */
struct bw { uint8_t buf[64]; uint32_t pos; };
static void bw_b(struct bw *b, uint32_t v) { if (v & 1u) b->buf[b->pos / 8u] |= (uint8_t)(1u << (7u - (b->pos % 8u))); b->pos++; }
static void bw_bits(struct bw *b, uint32_t v, int n) { for (int i = n - 1; i >= 0; --i) bw_b(b, (v >> i) & 1u); }
static void bw_ue(struct bw *b, uint32_t v) { uint32_t c = v + 1u, t = c; int n = 0; while (t) { n++; t >>= 1; } for (int i = 0; i < n - 1; ++i) bw_b(b, 0); bw_bits(b, c, n); }
static void bw_se(struct bw *b, int32_t v) { bw_ue(b, (v > 0) ? ((uint32_t)v * 2u - 1u) : ((uint32_t)(-v) * 2u)); }
static uint32_t bw_end(struct bw *b) { bw_b(b, 1u); while (b->pos % 8u) bw_b(b, 0); return b->pos / 8u; }

struct vec_ctx {
    uint32_t y_diff;
    uint32_t uv_diff;
    uint32_t max_err;
    uint32_t frames;
};

static int on_vec_frame(const struct avd_h264_frame_out *f, void *user)
{
    struct vec_ctx *vc = (struct vec_ctx *)user;
    for (uint32_t y = 0; y < f->disp_h; ++y) {
        const uint8_t *rp = f->y_ptr + (size_t)y * f->y_stride;
        const uint8_t *gp = g_AvdVecRefNv12 + (size_t)y * f->disp_w;
        for (uint32_t x = 0; x < f->disp_w; ++x) {
            int d = abs((int)rp[x] - (int)gp[x]);
            if (d) { vc->y_diff++; if ((uint32_t)d > vc->max_err) vc->max_err = (uint32_t)d; }
        }
    }
    const uint8_t *uv_ref = g_AvdVecRefNv12 + (size_t)f->disp_w * f->disp_h;
    for (uint32_t y = 0; y < f->disp_h / 2u; ++y) {
        const uint8_t *rp = f->uv_ptr + (size_t)y * f->y_stride;
        const uint8_t *gp = uv_ref + (size_t)y * f->disp_w;
        for (uint32_t x = 0; x < f->disp_w; ++x) {
            int d = abs((int)rp[x] - (int)gp[x]);
            if (d) { vc->uv_diff++; if ((uint32_t)d > vc->max_err) vc->max_err = (uint32_t)d; }
        }
    }
    vc->frames++;
    return AVD_H264_OK;
}

static int run_vec(bool use_wddm)
{
    struct avd_h264_session sess;
    if (avd_h264_session_open(&sess, use_wddm, false) != AVD_H264_OK) {
        printf("FAIL: open AppleAvd session\n");
        return 1;
    }

    uint8_t stream[4096];
    uint32_t pos = 0;
    struct bw b;

    memset(&b, 0, sizeof(b));
    bw_bits(&b, 0x67u, 8); bw_bits(&b, 100u, 8); bw_bits(&b, 0u, 8); bw_bits(&b, 30u, 8);
    bw_ue(&b, 0); bw_ue(&b, 1); bw_ue(&b, 0); bw_ue(&b, 0); bw_b(&b, 0); bw_b(&b, 0);
    bw_ue(&b, 0); bw_ue(&b, 2); bw_ue(&b, 4); bw_b(&b, 0);
    bw_ue(&b, 7); bw_ue(&b, 7); bw_b(&b, 1); bw_b(&b, 1); bw_b(&b, 0); bw_b(&b, 0);
    uint32_t slen = bw_end(&b);
    stream[pos++] = 0; stream[pos++] = 0; stream[pos++] = 0; stream[pos++] = 1;
    memcpy(stream + pos, b.buf, slen); pos += slen;

    memset(&b, 0, sizeof(b));
    bw_bits(&b, 0x68u, 8); bw_ue(&b, 0); bw_ue(&b, 0); bw_b(&b, 1); bw_b(&b, 0);
    bw_ue(&b, 0); bw_ue(&b, 0); bw_ue(&b, 0); bw_b(&b, 0); bw_bits(&b, 0, 2);
    bw_se(&b, -3); bw_se(&b, -3); bw_se(&b, -2); bw_b(&b, 1); bw_b(&b, 0); bw_b(&b, 0);
    bw_b(&b, 1); bw_b(&b, 0); bw_se(&b, -2);
    uint32_t plen = bw_end(&b);
    stream[pos++] = 0; stream[pos++] = 0; stream[pos++] = 0; stream[pos++] = 1;
    memcpy(stream + pos, b.buf, plen); pos += plen;

    stream[pos++] = 0; stream[pos++] = 0; stream[pos++] = 0; stream[pos++] = 1;
    memcpy(stream + pos, g_AvdVecH264Idr, sizeof(g_AvdVecH264Idr));
    pos += (uint32_t)sizeof(g_AvdVecH264Idr);

    struct vec_ctx vc = {0};
    int rc = avd_h264_session_decode(&sess, stream, pos, false, 0, false, 0, 1, on_vec_frame, &vc);
    if (rc == AVD_H264_OK)
        rc = avd_h264_session_drain(&sess, on_vec_frame, &vc);

    printf("VEC: rc=%d frames=%u y_diff=%u uv_diff=%u max_err=%u hw_us=%llu dart_err=0x%x\n",
           rc, vc.frames, vc.y_diff, vc.uv_diff, vc.max_err,
           (unsigned long long)sess.total_hw_us, sess.last_dart_err);

    avd_h264_session_close(&sess);
    return (rc == 0 && vc.frames == 1u && vc.y_diff == 0u && vc.uv_diff == 0u && sess.last_dart_err == 0u) ? 0 : 2;
}

int main(int argc, char **argv)
{
    const char *in_path = NULL;
    const char *out_path = NULL;
    uint32_t max_frames = 0;
    bool use_wddm = true;
    bool low_latency = false;
    bool do_vec = false;
    bool print_frames = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--vec") == 0) do_vec = true;
        else if (strcmp(argv[i], "--in") == 0 && i + 1 < argc) in_path = argv[++i];
        else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out_path = argv[++i];
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) max_frames = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--wddm") == 0) use_wddm = true;
        else if (strcmp(argv[i], "--no-wddm") == 0) use_wddm = false;
        else if (strcmp(argv[i], "--low-latency") == 0) low_latency = true;
        else if (strcmp(argv[i], "--verbose") == 0) print_frames = true;
        else {
            fprintf(stderr, "Usage: %s [--vec] [--in file.h264] [--out file.nv12] [--frames N] [--wddm|--no-wddm] [--low-latency] [--verbose]\n", argv[0]);
            return 1;
        }
    }

    if (do_vec)
        return run_vec(use_wddm);

    if (!in_path) {
        fprintf(stderr, "ERROR: specify --vec or --in <file.h264>\n");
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

    struct avd_h264_session sess;
    if (avd_h264_session_open(&sess, use_wddm, low_latency) != AVD_H264_OK) {
        free(buf);
        fprintf(stderr, "ERROR: cannot open \\\\.\\AppleAvd session\n");
        return 2;
    }

    printf("AVD_OPEN: hw=0x%x quirks=0x%x caps=0x%x wddm_node1=%u\n",
           sess.caps.HwVersion, sess.quirks, sess.caps.Capabilities,
           sess.wddm_active ? 1u : 0u);

    AVD_WDDM_NODE_STATS wb = {0}, wa = {0};
    bool have_wb = sess.wddm_active && AvdWddmQueryNodeStats(&sess.wddm, 1u, &wb);

    struct dump_ctx dc = {0};
    dc.max_frames = max_frames;
    dc.print_frames = print_frames;
    if (out_path) {
        dc.out = fopen(out_path, "wb");
        if (!dc.out) {
            avd_h264_session_close(&sess);
            free(buf);
            fprintf(stderr, "ERROR: cannot open output %s\n", out_path);
            return 2;
        }
    }

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    int rc = avd_h264_session_decode(&sess, buf, (uint32_t)flen, false, 0, false,
                                     0, 1, on_frame, &dc);
    if (rc == AVD_H264_OK)
        rc = avd_h264_session_drain(&sess, on_frame, &dc);

    QueryPerformanceCounter(&t1);
    if (dc.out) fclose(dc.out);
    free(buf);

    double wall_ms = (freq.QuadPart > 0) ? ((double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart) : 0.0;
    double hw_fps = (sess.total_hw_us > 0) ? ((double)sess.frames_submitted * 1000000.0 / (double)sess.total_hw_us) : 0.0;
    double wall_fps = (wall_ms > 0.0) ? ((double)dc.frames * 1000.0 / wall_ms) : 0.0;

    printf("AVD_DEC: rc=%d submitted=%llu output=%u %ux%u hw_us=%llu hw_fps=%.1f wall_ms=%.2f wall_fps=%.1f "
           "status=%u dart_err=0x%x dart_fault=0x%llx\n",
           rc, (unsigned long long)sess.frames_submitted, dc.frames,
           dc.disp_w, dc.disp_h,
           (unsigned long long)sess.total_hw_us, hw_fps, wall_ms, wall_fps,
           sess.last_status, sess.last_dart_err,
           (unsigned long long)sess.last_dart_fault_addr);

    if (have_wb && AvdWddmQueryNodeStats(&sess.wddm, 1u, &wa)) {
        printf("WDDM_NODE1_DELTA: rt_ms=%.3f packets=%llu brackets=%llu\n",
               (double)(wa.globalRunningTime - wb.globalRunningTime) / 10000.0,
               (unsigned long long)(wa.globalPacketsCompleted - wb.globalPacketsCompleted),
               (unsigned long long)sess.wddm.completedCount);
    }

    int exit_code = (rc == AVD_H264_OK && dc.frames > 0u && sess.last_dart_err == 0u) ? 0 : 3;
    avd_h264_session_close(&sess);
    return exit_code;
}
