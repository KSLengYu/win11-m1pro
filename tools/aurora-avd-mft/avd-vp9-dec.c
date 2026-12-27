/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd-vp9-dec.c - Standalone ARM64 CLI VP9 hardware decoder for AppleAvd.sys.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "avd_vp9_session.h"

struct dump_ctx {
    FILE    *out;
    FILE    *ref;
    uint32_t max_frames;
    uint32_t frames;
    uint32_t disp_w;
    uint32_t disp_h;
    uint8_t  bit_depth;
    bool     print_frames;
    uint64_t total_y_diff;
    uint64_t total_uv_diff;
    uint32_t max_err;
    uint32_t ref_mismatch_frames;
    uint8_t *ref_buf;
    size_t   ref_buf_cap;
};

static int on_frame(const struct avd_vp9_frame_out *f, void *user)
{
    struct dump_ctx *dc = (struct dump_ctx *)user;
    if (dc->max_frames > 0u && dc->frames >= dc->max_frames)
        return AVD_VP9_OK;

    dc->disp_w = f->disp_w;
    dc->disp_h = f->disp_h;
    dc->bit_depth = f->bit_depth ? f->bit_depth : 8u;
    uint32_t bps = (dc->bit_depth > 8u) ? 2u : 1u;
    size_t row_bytes = (size_t)f->disp_w * bps;

    if (dc->out) {
        for (uint32_t y = 0; y < f->disp_h; ++y)
            fwrite(f->y_ptr + (size_t)y * f->y_stride, 1, row_bytes, dc->out);
        for (uint32_t y = 0; y < f->disp_h / 2u; ++y)
            fwrite(f->uv_ptr + (size_t)y * f->y_stride, 1, row_bytes, dc->out);
    }

    uint64_t fy_diff = 0u, fuv_diff = 0u;
    uint32_t fmax = 0u;
    if (dc->ref) {
        size_t y_bytes = row_bytes * f->disp_h;
        size_t uv_bytes = row_bytes * (f->disp_h / 2u);
        size_t need = y_bytes + uv_bytes;
        if (dc->ref_buf_cap < need) {
            uint8_t *nb = (uint8_t *)realloc(dc->ref_buf, need);
            if (!nb)
                return AVD_VP9_ERR_NOSPC;
            dc->ref_buf = nb;
            dc->ref_buf_cap = need;
        }
        if (fread(dc->ref_buf, 1, need, dc->ref) != need) {
            fprintf(stderr, "ERROR: reference frame truncated at frame %u\n", dc->frames);
            return AVD_VP9_ERR_INVAL;
        }

        if (bps == 2u) {
            const uint8_t *ry = dc->ref_buf;
            for (uint32_t y = 0; y < f->disp_h; ++y) {
                const uint16_t *hy = (const uint16_t *)(f->y_ptr + (size_t)y * f->y_stride);
                const uint16_t *gy = (const uint16_t *)(ry + (size_t)y * row_bytes);
                for (uint32_t x = 0; x < f->disp_w; ++x) {
                    if (hy[x] != gy[x]) {
                        fy_diff++;
                        int hs = (int)(hy[x] >> 6);
                        int gs = (int)(gy[x] >> 6);
                        uint32_t d = (uint32_t)((hs >= gs) ? (hs - gs) : (gs - hs));
                        if (d > fmax) fmax = d;
                    }
                }
            }
            const uint8_t *ruv = dc->ref_buf + y_bytes;
            for (uint32_t y = 0; y < f->disp_h / 2u; ++y) {
                const uint16_t *huv = (const uint16_t *)(f->uv_ptr + (size_t)y * f->y_stride);
                const uint16_t *guv = (const uint16_t *)(ruv + (size_t)y * row_bytes);
                for (uint32_t x = 0; x < f->disp_w; ++x) {
                    if (huv[x] != guv[x]) {
                        fuv_diff++;
                        int hs = (int)(huv[x] >> 6);
                        int gs = (int)(guv[x] >> 6);
                        uint32_t d = (uint32_t)((hs >= gs) ? (hs - gs) : (gs - hs));
                        if (d > fmax) fmax = d;
                    }
                }
            }
        } else {
            const uint8_t *ry = dc->ref_buf;
            for (uint32_t y = 0; y < f->disp_h; ++y) {
                const uint8_t *hy = f->y_ptr + (size_t)y * f->y_stride;
                const uint8_t *gy = ry + (size_t)y * row_bytes;
                for (uint32_t x = 0; x < f->disp_w; ++x) {
                    uint32_t d = (hy[x] >= gy[x]) ? (uint32_t)(hy[x] - gy[x]) : (uint32_t)(gy[x] - hy[x]);
                    if (d != 0u) {
                        fy_diff++;
                        if (d > fmax) fmax = d;
                    }
                }
            }
            const uint8_t *ruv = dc->ref_buf + y_bytes;
            for (uint32_t y = 0; y < f->disp_h / 2u; ++y) {
                const uint8_t *huv = f->uv_ptr + (size_t)y * f->y_stride;
                const uint8_t *guv = ruv + (size_t)y * row_bytes;
                for (uint32_t x = 0; x < f->disp_w; ++x) {
                    uint32_t d = (huv[x] >= guv[x]) ? (uint32_t)(huv[x] - guv[x]) : (uint32_t)(guv[x] - huv[x]);
                    if (d != 0u) {
                        fuv_diff++;
                        if (d > fmax) fmax = d;
                    }
                }
            }
        }

        dc->total_y_diff += fy_diff;
        dc->total_uv_diff += fuv_diff;
        if (fmax > dc->max_err) dc->max_err = fmax;
        if (fy_diff > 0u || fuv_diff > 0u) dc->ref_mismatch_frames++;
    }

    if (dc->print_frames) {
        printf("FRAME %u: %ux%u %ub (coded %ux%u) kf=%u ex=%u hw_us=%u",
               dc->frames, f->disp_w, f->disp_h, (unsigned)dc->bit_depth, f->coded_w, f->coded_h,
               f->is_keyframe ? 1u : 0u, f->from_existing ? 1u : 0u, f->elapsed_us);
        if (dc->ref)
            printf(" y_diff=%llu uv_diff=%llu max_err=%u",
                   (unsigned long long)fy_diff, (unsigned long long)fuv_diff, fmax);
        printf("\n");
    }

    dc->frames++;
    return AVD_VP9_OK;
}

int main(int argc, char **argv)
{
    const char *in_path = NULL;
    const char *out_path = NULL;
    const char *ref_path = NULL;
    uint32_t max_frames = 0u;
    bool use_wddm = true;
    bool print_frames = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--in") == 0 && i + 1 < argc) in_path = argv[++i];
        else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out_path = argv[++i];
        else if (strcmp(argv[i], "--ref") == 0 && i + 1 < argc) ref_path = argv[++i];
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) max_frames = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--wddm") == 0) use_wddm = true;
        else if (strcmp(argv[i], "--no-wddm") == 0) use_wddm = false;
        else if (strcmp(argv[i], "--verbose") == 0) print_frames = true;
        else if (!in_path && argv[i][0] != '-') in_path = argv[i];
        else {
            fprintf(stderr, "Usage: %s [--in] <file.ivf> [--out file.nv12] [--ref ref.nv12] [--frames N] [--wddm|--no-wddm] [--verbose]\n", argv[0]);
            return 1;
        }
    }

    if (!in_path) {
        fprintf(stderr, "ERROR: specify input .ivf file\n");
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
    if (flen <= 32) {
        fclose(fin);
        fprintf(stderr, "ERROR: input too small\n");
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

    struct avd_vp9_ivf_header ih;
    if (avd_vp9_ivf_parse_header(buf, (size_t)flen, &ih) != AVD_VP9_OK) {
        free(buf);
        fprintf(stderr, "ERROR: invalid VP9 IVF header\n");
        return 1;
    }

    struct avd_vp9_session sess;
    int rc = avd_vp9_session_open(&sess, use_wddm);
    if (rc != AVD_VP9_OK) {
        free(buf);
        fprintf(stderr, "ERROR: open AppleAvd VP9 session failed: %d\n", rc);
        return 1;
    }

    struct dump_ctx dc;
    memset(&dc, 0, sizeof(dc));
    dc.max_frames = max_frames;
    dc.print_frames = print_frames;
    if (out_path) {
        dc.out = fopen(out_path, "wb");
        if (!dc.out) {
            avd_vp9_session_close(&sess);
            free(buf);
            fprintf(stderr, "ERROR: cannot open output %s\n", out_path);
            return 1;
        }
    }
    if (ref_path) {
        dc.ref = fopen(ref_path, "rb");
        if (!dc.ref) {
            if (dc.out) fclose(dc.out);
            avd_vp9_session_close(&sess);
            free(buf);
            fprintf(stderr, "ERROR: cannot open reference %s\n", ref_path);
            return 1;
        }
    }

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    size_t pos = 32u;
    for (;;) {
        const uint8_t *pkt = NULL;
        uint32_t pkt_sz = 0u;
        uint64_t pts = 0u;
        int nrc = avd_vp9_ivf_next_frame(buf, (size_t)flen, &pos, &pkt, &pkt_sz, &pts);
        if (nrc <= 0) {
            if (nrc < 0) rc = nrc;
            break;
        }
        rc = avd_vp9_session_decode(&sess, pkt, pkt_sz, (int64_t)pts, 1, on_frame, &dc);
        if (rc != AVD_VP9_OK)
            break;
        if (max_frames > 0u && dc.frames >= max_frames)
            break;
    }

    QueryPerformanceCounter(&t1);
    double wall_ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
    double hw_fps = (sess.total_hw_us > 0u) ? ((double)sess.frames_submitted * 1e6 / (double)sess.total_hw_us) : 0.0;
    double wall_fps = (wall_ms > 0.0) ? ((double)dc.frames * 1000.0 / wall_ms) : 0.0;

    if (dc.out) fclose(dc.out);
    if (dc.ref) fclose(dc.ref);
    free(dc.ref_buf);
    free(buf);

    printf("VP9_DEC: rc=%d sub=%llu out=%u size=%ux%u bd=%u vp=%u hw_us=%llu hw_fps=%.1f wall_ms=%.2f wall_fps=%.1f "
           "status=%u dart_err=0x%x@0x%llx vp_st=[0x%x,0x%x,0x%x,0x%x]",
           rc,
           (unsigned long long)sess.frames_submitted, dc.frames,
           dc.disp_w, dc.disp_h, (unsigned)(dc.bit_depth ? dc.bit_depth : 8u), sess.last_vp_used,
           (unsigned long long)sess.total_hw_us, hw_fps, wall_ms, wall_fps,
           sess.last_status, sess.last_dart_err, (unsigned long long)sess.last_dart_fault_addr,
           sess.last_vp_status[0], sess.last_vp_status[1],
           sess.last_vp_status[2], sess.last_vp_status[3]);
    if (ref_path)
        printf(" y_diff=%llu uv_diff=%llu max_err=%u mismatch_frames=%u",
               (unsigned long long)dc.total_y_diff,
               (unsigned long long)dc.total_uv_diff,
               dc.max_err, dc.ref_mismatch_frames);
    printf("\n");

    if (sess.wddm_active) {
        printf("WDDM_NODE1: brackets=%llu/%llu errs=%llu/%llu\n",
               (unsigned long long)sess.wddm.submittedCount,
               (unsigned long long)sess.wddm.completedCount,
               (unsigned long long)sess.wddm.submitErrors,
               (unsigned long long)sess.wddm.escapeErrors);
    }

    avd_vp9_session_close(&sess);
    bool ref_ok = (!ref_path) || (dc.total_y_diff == 0u && dc.total_uv_diff == 0u && dc.ref_mismatch_frames == 0u);
    return (rc == AVD_VP9_OK && dc.frames > 0u && sess.last_dart_err == 0u && ref_ok) ? 0 : 2;
}
