/* SPDX-License-Identifier: MIT */
/*
 * Offline host test for g17-triangle-client: everything that can be checked
 * without Windows, against the real local inputs (private bundle and the
 * Linux output, read in place, never copied). Writes result.json.
 *
 *   host_test --bundle m5-25g76-graphics.bin --rgba linux-triangle.rgba
 *             --out result.json
 *
 * Checks: SHA-256 (vectors, million-a, split updates, CommonCrypto on macOS);
 * bundle identity; both allocation plans against an independent walk of the
 * bundle; a simulated upload through each plan; the exact 472 submit bytes
 * against a literal-offset encoding and the Linux e50ba38 uapi encoding;
 * the private-data blobs against literal encodings; the oracle on the Linux
 * RGBA plus negative controls; --repeat argument bounds, receipt encoding
 * against literal JSON and stop-at-first-failure judgement on the Linux RGBA
 * and its faulted variants; the D3DKMT ABI check count.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>
#endif

#include "g17tc_core.h"
#include "g17tc_sha256.h"
#include "uapi_e50ba38.h"

#ifdef G17TC_WITH_TRANSLATE
#include "agxw_agx3_translate.h"
#endif

static const uint8_t k_bundle_sha256[32] = {
    0x91, 0x5c, 0x3c, 0x1e, 0x1b, 0xf7, 0xc6, 0x79, 0xbd, 0x95, 0xf5, 0x52, 0xa1, 0xa6, 0xa4, 0x1d,
    0x4e, 0xba, 0x86, 0x04, 0x8a, 0x3a, 0x74, 0x6a, 0x2d, 0x3a, 0x2e, 0xcb, 0xb1, 0xaa, 0x70, 0x8c};
static const uint8_t k_linux_rgba_sha256[32] = {
    0xce, 0x4e, 0x52, 0x7e, 0x10, 0x2b, 0x5e, 0x2f, 0x3f, 0x05, 0x85, 0xa6, 0xc0, 0x45, 0xbc, 0x3e,
    0xca, 0x14, 0xe5, 0xd2, 0x25, 0xda, 0x0a, 0x8f, 0x3d, 0xc2, 0x4b, 0x53, 0xf8, 0xc6, 0x0a, 0x13};

static char g_json_buf[1u << 20];
static struct g17tc_json J;
static int g_passed, g_failed, g_skipped;
static char g_detail[4096];
static const char *g_name;

static void detail(const char *fmt, ...)
{
    va_list ap;
    size_t n = strlen(g_detail);
    va_start(ap, fmt);
    vsnprintf(g_detail + n, sizeof(g_detail) - n, fmt, ap);
    va_end(ap);
}

/* Each check is one object in "checks": name, status, detail. */
static void check_begin(const char *name)
{
    g_detail[0] = 0;
    g_name = name;
    g17tc_json_obj_begin(&J, NULL);
    g17tc_json_str(&J, "name", name);
}

static int check_end(int ok)
{
    g17tc_json_str(&J, "status", ok ? "pass" : "fail");
    g17tc_json_str(&J, "detail", g_detail);
    g17tc_json_obj_end(&J);
    printf("%-34s %s  %s\n", g_name, ok ? "PASS" : "FAIL", g_detail);
    if (ok)
        g_passed++;
    else
        g_failed++;
    return ok;
}

static void check_skip(const char *why)
{
    g17tc_json_str(&J, "status", "skipped");
    g17tc_json_str(&J, "detail", why);
    g17tc_json_obj_end(&J);
    printf("%-34s SKIP  %s\n", g_name, why);
    g_skipped++;
}

static uint8_t *read_all(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    uint8_t *data;
    long n;
    if (f == NULL)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    data = malloc((size_t)n);
    if (data == NULL || fread(data, 1, (size_t)n, f) != (size_t)n) {
        free(data);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *size = (size_t)n;
    return data;
}

static void put16(uint8_t *b, size_t o, uint16_t v)
{
    b[o] = (uint8_t)v, b[o + 1] = (uint8_t)(v >> 8);
}
static void put32(uint8_t *b, size_t o, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        b[o + (size_t)i] = (uint8_t)(v >> (8 * i));
}
static void put64(uint8_t *b, size_t o, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        b[o + (size_t)i] = (uint8_t)(v >> (8 * i));
}

static void hexstr(const uint8_t d[32], char out[65])
{
    g17tc_hex_digest(d, out);
}

/* ------------------------------------------------------------- SHA-256 */

static void test_sha256(void)
{
    static const uint8_t million_a[32] = {
        0xcd, 0xc7, 0x6e, 0x5c, 0x99, 0x14, 0xfb, 0x92, 0x81, 0xa1, 0xc7, 0xe2, 0x84, 0xd7, 0x3e, 0x67,
        0xf1, 0x80, 0x9a, 0x48, 0xa4, 0x97, 0x20, 0x0e, 0x04, 0x6d, 0x39, 0xcc, 0xc7, 0x11, 0x2c, 0xd0};
    static const uint8_t v896[32] = { /* FIPS 180-2 two-block message */
        0xcf, 0x5b, 0x16, 0xa7, 0x78, 0xaf, 0x83, 0x80, 0x03, 0x6c, 0xe5, 0x9e, 0x7b, 0x04, 0x92, 0x37,
        0x0b, 0x24, 0x9b, 0x11, 0xe8, 0xf0, 0x7a, 0x51, 0xaf, 0xac, 0x45, 0x03, 0x7a, 0xfe, 0xe9, 0xd1};
    struct g17tc_sha256 s;
    uint8_t d[32], e[32];
    uint8_t *buf = malloc(1000000);
    int ok = 1, self = g17tc_sha256_selftest(), split_bad = 0, cc_bad = 0, cc_runs = 0;
    const char *m896 = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmn"
                       "hijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";

    check_begin("sha256");
    ok &= self == 0;
    detail("selftest=%d ", self);
    memset(buf, 'a', 1000000);
    g17tc_sha256(buf, 1000000, d);
    ok &= memcmp(d, million_a, 32) == 0;
    detail("million_a=%s ", memcmp(d, million_a, 32) ? "bad" : "ok");
    g17tc_sha256(m896, strlen(m896), d);
    ok &= memcmp(d, v896, 32) == 0;
    detail("896bit=%s ", memcmp(d, v896, 32) ? "bad" : "ok");

    srand(17);
    for (int i = 0; i < 1000000; i++)
        buf[i] = (uint8_t)rand();
    for (int t = 0; t < 300; t++) {
        size_t n = (size_t)(rand() % 5000), done = 0;
        g17tc_sha256(buf, n, d);
        g17tc_sha256_init(&s);
        while (done < n) {
            size_t step = (size_t)(rand() % 130);
            if (step > n - done)
                step = n - done;
            g17tc_sha256_update(&s, buf + done, step);
            done += step;
        }
        g17tc_sha256_final(&s, e);
        split_bad += memcmp(d, e, 32) != 0;
#ifdef __APPLE__
        CC_SHA256(buf, (CC_LONG)n, e);
        cc_bad += memcmp(d, e, 32) != 0;
        cc_runs++;
#endif
    }
    ok &= split_bad == 0 && cc_bad == 0;
    detail("split_update_mismatches=%d commoncrypto_mismatches=%d/%d", split_bad, cc_bad, cc_runs);
    free(buf);
    check_end(ok);
}

/* --------------------------------------------------------------- bundle */

static int test_bundle(const uint8_t *data, size_t size, struct agxw_g17_bundle *b)
{
    uint8_t d[32];
    char h[65];
    int r, ok;
    check_begin("bundle_identity");
    r = agxw_g17_bundle_parse(data, size, b);
    g17tc_sha256(data, size, d);
    hexstr(d, h);
    ok = r == AGXW_G17_BUNDLE_OK && b->page_count == 334 && b->read_only == 108 && b->read_write == 226 &&
         b->output_pages == 16 && memcmp(d, k_bundle_sha256, 32) == 0;
    detail("parse=%d pages=%u ro=%u rw=%u output=%u sha256=%s fnv=%016llx", r, b->page_count, b->read_only,
           b->read_write, b->output_pages, h, (unsigned long long)b->fnv);
    g17tc_json_digest(&J, "sha256", d);
    return check_end(ok);
}

/* Independent walk: maximal contiguous runs, same flags, <=64 pages. */
struct ref_run {
    uint64_t va;
    uint32_t pages, flags, first;
};

static uint32_t ref_runs(const struct agxw_g17_bundle *b, struct ref_run *out)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < b->page_count; i++) {
        uint64_t va;
        uint32_t fl;
        agxw_g17_bundle_page(b, i, &va, &fl, NULL);
        if (n && out[n - 1].flags == fl && out[n - 1].pages < 64 &&
            out[n - 1].va + (uint64_t)out[n - 1].pages * 0x4000u == va)
            out[n - 1].pages++;
        else
            out[n++] = (struct ref_run){va, 1, fl, i};
    }
    return n;
}

/* Every bundle page must sit in exactly one segment, at its VA, with a
 * matching flag; reservations must be 64 KiB aligned, sorted, disjoint. */
static int plan_invariants(const struct agxw_g17_bundle *b, const struct g17tc_plan *p)
{
    int ok = 1;
    uint32_t i, s, bad_pages = 0, bad_res = 0, bad_seg = 0, bad_exec = 0;
    for (i = 0; i < p->reservation_count; i++) {
        const struct g17tc_range *r = &p->reservation[i];
        if ((r->base | r->size) & 0xffffu || r->size == 0 ||
            (i && r->base < p->reservation[i - 1].base + p->reservation[i - 1].size))
            bad_res++;
        if (p->dma_va < r->base + r->size && r->base < p->dma_va + 0x10000u)
            bad_res++;
    }
    for (s = 0; s < p->segment_count; s++) {
        const struct g17tc_segment *g = &p->segment[s];
        const struct g17tc_range *r = &p->reservation[g->reservation < p->reservation_count ? g->reservation : 0];
        if (g->reservation >= p->reservation_count || g->va < r->base ||
            g->va + g->map_bytes > r->base + r->size || g->alloc_bytes < g->map_bytes ||
            (g->alloc_bytes & 0xffffu) || (g->va & 0x3fffu) || (g->map_bytes & 0x3fffu) ||
            (s && g->va < p->segment[s - 1].va + p->segment[s - 1].map_bytes))
            bad_seg++;
        if (g->exec != (g->va >= G17TC_USC_BASE && g->va + g->map_bytes <= G17TC_USC_BASE + G17TC_USC_WINDOW))
            bad_exec++;
    }
    for (i = 0; i < b->page_count; i++) {
        uint64_t va;
        uint32_t fl, hits = 0;
        agxw_g17_bundle_page(b, i, &va, &fl, NULL);
        for (s = 0; s < p->segment_count; s++) {
            const struct g17tc_segment *g = &p->segment[s];
            if (va >= g->va && va + 0x4000u <= g->va + g->map_bytes) {
                hits++;
                if (g->flags != fl || i < g->first_page || i >= g->first_page + g->page_count)
                    hits += 100;
            }
        }
        bad_pages += hits != 1;
    }
    ok = bad_pages == 0 && bad_res == 0 && bad_seg == 0 && bad_exec == 0;
    detail("bad_pages=%u bad_reservations=%u bad_segments=%u bad_exec=%u ", bad_pages, bad_res, bad_seg,
           bad_exec);
    return ok;
}

/* Simulated upload: fill per-segment buffers as the client does, then hash
 * the pages back out of them in bundle order. */
static int simulated_upload(const struct agxw_g17_bundle *b, const struct g17tc_plan *p, uint8_t out[32],
                            uint8_t *rgba_a5_ok)
{
    uint8_t **mem = calloc(p->segment_count, sizeof(*mem));
    struct g17tc_sha256 sh;
    uint32_t s, k, a5 = 0;
    g17tc_sha256_init(&sh);
    for (s = 0; s < p->segment_count; s++) {
        mem[s] = calloc(1, (size_t)p->segment[s].alloc_bytes);
        for (k = 0; k < p->segment[s].page_count; k++) {
            uint64_t va;
            const uint8_t *page;
            agxw_g17_bundle_page(b, p->segment[s].first_page + k, &va, NULL, &page);
            memcpy(mem[s] + (va - p->segment[s].va), page, 0x4000);
        }
    }
    for (s = 0; s < p->segment_count; s++)
        for (k = 0; k < p->segment[s].page_count; k++) {
            uint64_t va;
            uint32_t fl;
            agxw_g17_bundle_page(b, p->segment[s].first_page + k, &va, &fl, NULL);
            g17tc_digest_page(&sh, va, fl, mem[s] + (va - p->segment[s].va));
        }
    g17tc_sha256_final(&sh, out);
    for (k = 0; k < G17TC_OUTPUT_PAGES; k++) {
        const uint8_t *src = mem[p->output[k].segment] + p->output[k].offset;
        for (uint32_t i = 0; i < 0x4000u; i++)
            a5 += src[i] == 0xa5u;
    }
    *rgba_a5_ok = a5 == AGXW_G17_TRIANGLE_BYTES;
    for (s = 0; s < p->segment_count; s++)
        free(mem[s]);
    free(mem);
    return 0;
}

static void test_plans(const struct agxw_g17_bundle *b, struct g17tc_plan *exact, struct g17tc_plan *block,
                       uint8_t upload_sha[32])
{
    struct ref_run runs[400];
    uint32_t nr = ref_runs(b, runs), i, mismatch = 0;
    uint8_t direct[32], via_exact[32], via_block[32], a5_exact = 0, a5_block = 0;
    struct g17tc_sha256 sh;
    char h[65];
    int r, ok;

    check_begin("plan_exact");
    r = g17tc_plan_build(b, G17TC_MAP_EXACT, G17TC_USC_BASE, G17TC_DEFAULT_DMA_VA, exact);
    for (i = 0; i < nr && i < exact->segment_count; i++)
        mismatch += exact->segment[i].va != runs[i].va || exact->segment[i].page_count != runs[i].pages ||
                    exact->segment[i].flags != runs[i].flags || exact->segment[i].first_page != runs[i].first ||
                    exact->segment[i].map_bytes != (uint64_t)runs[i].pages * 0x4000u;
    detail("result=%s runs=%u ref_runs=%u segments=%u reservations=%u gap=0x%llx run_mismatches=%u ",
           g17tc_plan_result_name(r), exact->run_count, nr, exact->segment_count, exact->reservation_count,
           (unsigned long long)exact->gap_bytes, mismatch);
    ok = r == G17TC_PLAN_OK && nr == 35 && exact->run_count == 35 && exact->segment_count == 35 &&
         mismatch == 0 && exact->gap_bytes == 0;
    ok &= plan_invariants(b, exact);
    g17tc_json_u64(&J, "segments", exact->segment_count);
    g17tc_json_u64(&J, "reservations", exact->reservation_count);
    check_end(ok);

    check_begin("plan_block64");
    r = g17tc_plan_build(b, G17TC_MAP_BLOCK64, G17TC_USC_BASE, G17TC_DEFAULT_DMA_VA, block);
    {
        uint32_t unaligned = 0;
        for (i = 0; i < block->segment_count; i++)
            unaligned += ((block->segment[i].va | block->segment[i].map_bytes) & 0xffffu) != 0;
        detail("result=%s segments=%u reservations=%u gap=0x%llx unaligned=%u ", g17tc_plan_result_name(r),
               block->segment_count, block->reservation_count, (unsigned long long)block->gap_bytes, unaligned);
        ok = r == G17TC_PLAN_OK && block->segment_count == block->reservation_count &&
             block->segment_count == 30 && unaligned == 0 && block->gap_bytes == 0xf8000u &&
             block->reservation_count == exact->reservation_count;
        for (i = 0; ok && i < block->reservation_count; i++)
            ok = block->reservation[i].base == exact->reservation[i].base &&
                 block->reservation[i].size == exact->reservation[i].size;
    }
    ok &= plan_invariants(b, block);
    g17tc_json_u64(&J, "segments", block->segment_count);
    g17tc_json_hex(&J, "gap_bytes", block->gap_bytes);
    check_end(ok);

    check_begin("plan_refusals");
    {
        struct g17tc_plan *tmp = malloc(sizeof(*tmp));
        int dma_overlap = g17tc_plan_build(b, G17TC_MAP_EXACT, G17TC_USC_BASE, UINT64_C(0x1000000000), tmp);
        int dma_unaligned = g17tc_plan_build(b, G17TC_MAP_EXACT, G17TC_USC_BASE, UINT64_C(0x4000004000), tmp);
        int usc_split = g17tc_plan_build(b, G17TC_MAP_EXACT, G17TC_USC_BASE + G17TC_USC_WINDOW, G17TC_DEFAULT_DMA_VA,
                                         tmp); /* window moved: nothing exec, must still plan */
        detail("dma_overlap=%s dma_unaligned=%s usc_moved=%s", g17tc_plan_result_name(dma_overlap),
               g17tc_plan_result_name(dma_unaligned), g17tc_plan_result_name(usc_split));
        ok = dma_overlap == G17TC_PLAN_ERR_DMA && dma_unaligned == G17TC_PLAN_ERR_DMA && usc_split == G17TC_PLAN_OK;
        free(tmp);
    }
    check_end(ok);

    check_begin("upload_digest");
    g17tc_sha256_init(&sh);
    for (i = 0; i < b->page_count; i++) {
        uint64_t va;
        uint32_t fl;
        const uint8_t *page;
        agxw_g17_bundle_page(b, i, &va, &fl, &page);
        g17tc_digest_page(&sh, va, fl, page);
    }
    g17tc_sha256_final(&sh, direct);
    simulated_upload(b, exact, via_exact, &a5_exact);
    simulated_upload(b, block, via_block, &a5_block);
    hexstr(direct, h);
    detail("uploaded_pages_sha256=%s exact=%s block64=%s output_precheck_exact=%u block64=%u", h,
           memcmp(direct, via_exact, 32) ? "bad" : "ok", memcmp(direct, via_block, 32) ? "bad" : "ok", a5_exact,
           a5_block);
    g17tc_json_digest(&J, "uploaded_pages_sha256", direct);
    memcpy(upload_sha, direct, 32);
    check_end(!memcmp(direct, via_exact, 32) && !memcmp(direct, via_block, 32) && a5_exact && a5_block);
}

/* ------------------------------------------------------------ submit bytes */

/* Literal-offset encoding of m5-drm-render.c's command (relocation 0), with
 * the ADM1 header from agxw_contract.h's comment. No structs. */
static void literal_dma(uint8_t out[472])
{
    uint8_t *r = out + 24;
    memset(out, 0, 472);
    memcpy(out, "ADM1", 4); /* AGXW_DMA_MAGIC 0x314D4441 little-endian */
    put32(out, 4, 16);
    put32(out, 8, 456);
    put32(out, 12, 0);
    put16(out, 16, 0); /* DRM_ASAHI_CMD_RENDER */
    put16(out, 18, 448);
    put16(out, 20, 0xffff);
    put16(out, 22, 0xffff);
    put32(r, 0x00, (1u << 1) | (1u << 4)); /* PROCESS_EMPTY_TILES | RSRC_SPEC_HI */
    put64(r, 0x08, UINT64_C(0x1000018000)); /* VDM = SOURCE_BASE + 0x18000 */
    put64(r, 0x30, UINT64_C(0x10000000000) + 0x180000); /* isp_scissor_base */
    put64(r, 0x38, UINT64_C(0x10000000000) + 0x2d8000); /* isp_dbias_base */
    put64(r, 0x80, 0x88);                                /* ppp_multisamplectl */
    put32(r, 0x90, 0x202);                               /* ppp_ctrl */
    put16(r, 0x94, 256), put16(r, 0x96, 256), put16(r, 0x98, 1);
    r[0x9c] = 32, r[0x9d] = 32, r[0x9e] = 1, r[0x9f] = 0;
    put32(r, 0xa0, 0x3bddb3d9), put32(r, 0xa4, 0x3bddb3d9);
    put32(r, 0xa8, 0x170200), put32(r, 0xac, 0x40); /* bg */
    put32(r, 0xb0, 0x170400);                       /* eot */
    put32(r, 0xb8, 0x170000), put32(r, 0xbc, 0x40); /* partial_bg */
    put32(r, 0xc0, 0x170400);                       /* partial_eot */
    put32(r, 0xc8, 0x3f800000);                     /* isp_bgobjdepth */
    put32(r, 0xf8, 0xffff8000), put32(r, 0xfc, 0xffff8000); /* bg / partial_bg rsrc_spec_hi */
}

static int first_diff(const uint8_t *a, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (a[i] != b[i])
            return (int)i;
    return -1;
}

static void test_submit_bytes(uint8_t dma_sha[32])
{
    uint8_t client[512], literal[472], linux_cmd[512];
    size_t n = g17tc_encode_dma(client, sizeof(client)), linux_n, render_size = 0;
    char h[65];
    int ok, tail_zero = 1;

    check_begin("submit_bytes_literal");
    literal_dma(literal);
    g17tc_sha256(client, n, dma_sha);
    hexstr(dma_sha, h);
    for (size_t i = 24 + 256; i < 472; i++)
        tail_zero &= client[i] == 0;
    detail("bytes=%zu first_diff=%d payload_tail_256_447_zero=%d dma_sha256=%s", n,
           n == 472 ? first_diff(client, literal, 472) : -2, tail_zero, h);
    ok = n == 472 && memcmp(client, literal, 472) == 0 && tail_zero;
    g17tc_json_u64(&J, "bytes", n);
    g17tc_json_digest(&J, "dma_sha256", dma_sha);
    check_end(ok);

    check_begin("submit_bytes_linux_e50ba38");
    if (!g17tc_linux_uapi_available()) {
        check_skip("asahi_drm.h@e50ba38 not available (set LINUX_TREE)");
    } else {
        linux_n = g17tc_linux_uapi_command(linux_cmd, sizeof(linux_cmd), &render_size);
        detail("linux_cmd_bytes=%zu linux_render_size=%zu first_diff=%d", linux_n, render_size,
               linux_n == 456 ? first_diff(client + 16, linux_cmd, 456) : -2);
        check_end(linux_n == 456 && render_size == 448 && memcmp(client + 16, linux_cmd, 456) == 0);
    }

    check_begin("payload_layout_vs_linux_e50ba38");
    if (!g17tc_linux_uapi_available()) {
        check_skip("asahi_drm.h@e50ba38 not available (set LINUX_TREE)");
    } else {
        /* The same field order, by name, in agxw_agx3_uapi.h. */
#define AOFF(f) offsetof(struct ntasi_kmd_uapi_cmd_render, f)
#define XOFF(f) offsetof(struct agxw_g17_uapi_cmd_render, f)
        static const struct {
            const char *name;
            size_t off;
        } ours[] = {{"flags", AOFF(flags)},
                    {"isp_zls_pixels", AOFF(isp_zls_pixels)},
                    {"vdm_ctrl_stream_base", AOFF(vdm_ctrl_stream_base)},
                    {"vertex_helper", AOFF(vertex_helper)},
                    {"fragment_helper", AOFF(fragment_helper)},
                    {"isp_scissor_base", AOFF(isp_scissor_base)},
                    {"isp_dbias_base", AOFF(isp_dbias_base)},
                    {"isp_oclqry_base", AOFF(isp_oclqry_base)},
                    {"depth", AOFF(depth)},
                    {"stencil", AOFF(stencil)},
                    {"zls_ctrl", AOFF(zls_ctrl)},
                    {"ppp_multisamplectl", AOFF(ppp_multisamplectl)},
                    {"sampler_heap", AOFF(sampler_heap)},
                    {"ppp_ctrl", AOFF(ppp_ctrl)},
                    {"width_px", AOFF(width_px)},
                    {"height_px", AOFF(height_px)},
                    {"layers", AOFF(layers)},
                    {"sampler_count", AOFF(sampler_count)},
                    {"utile_width_px", AOFF(utile_width_px)},
                    {"utile_height_px", AOFF(utile_height_px)},
                    {"samples", AOFF(samples)},
                    {"sample_size_B", AOFF(sample_size_B)},
                    {"isp_merge_upper_x", AOFF(isp_merge_upper_x)},
                    {"isp_merge_upper_y", AOFF(isp_merge_upper_y)},
                    {"bg", AOFF(bg)},
                    {"eot", AOFF(eot)},
                    {"partial_bg", AOFF(partial_bg)},
                    {"partial_eot", AOFF(partial_eot)},
                    {"isp_bgobjdepth", AOFF(isp_bgobjdepth)},
                    {"isp_bgobjvals", AOFF(isp_bgobjvals)},
                    {"ts_vtx", AOFF(ts_vtx)},
                    {"ts_frag", AOFF(ts_frag)},
                    {"bg_eot_rsrc_spec_hi", XOFF(bg_eot_rsrc_spec_hi)},
                    {"bg_eot_partial_rsrc_spec_hi", XOFF(bg_eot_partial_rsrc_spec_hi)},
                    {"bg_rsrc_spec_hi", XOFF(bg_rsrc_spec_hi)},
                    {"bg_partial_rsrc_spec_hi", XOFF(bg_partial_rsrc_spec_hi)},
                    {"ts_frag_end_copies", XOFF(ts_frag_end_copies)},
                    {"prior_vdm", XOFF(prior_vdm)},
                    {"prior_cdm", XOFF(prior_cdm)},
                    {"ray_query", XOFF(ray_query)}};
        size_t count = 0, bad = 0, i;
        const struct g17tc_uapi_offset *lo = g17tc_linux_uapi_offsets(&count);
        for (i = 0; i < count && i < sizeof(ours) / sizeof(ours[0]); i++)
            if (strcmp(lo[i].name, ours[i].name) != 0 || lo[i].offset != ours[i].off) {
                detail("%s:%zu/%zu ", lo[i].name, lo[i].offset, ours[i].off);
                bad++;
            }
        detail("fields=%zu mismatches=%zu (command.rs/agxw_agx3_translate.c read prior_vdm at 0x100 and only "
               "272 bytes; zero tail keeps them equivalent here)",
               count, bad);
        check_end(count == sizeof(ours) / sizeof(ours[0]) && bad == 0);
    }

#ifdef G17TC_WITH_TRANSLATE
    check_begin("translate_parse");
    {
        struct agxw_g17_render_command cmd;
        int r = agxw_g17_parse_render_command(client + 24, 448, &cmd);
        detail("parse=%d vdm=0x%llx width=%u height=%u prior_vdm=%llu bg_usc=0x%x", r,
               (unsigned long long)cmd.vdm_base, cmd.width, cmd.height, (unsigned long long)cmd.prior_vdm,
               cmd.background.usc);
        check_end(r == 0 && cmd.vdm_base == UINT64_C(0x1000018000) && cmd.width == 256 && cmd.height == 256 &&
                  cmd.prior_vdm == 0 && cmd.background.usc == 0x170200u);
    }
#endif
}

/* ------------------------------------------------------------ private data */

static uint32_t ref_ranges(const struct agxw_g17_bundle *b, int block, uint64_t *base, uint64_t *size)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < b->page_count; i++) {
        uint64_t va, lo, hi;
        agxw_g17_bundle_page(b, i, &va, NULL, NULL);
        lo = block ? va & ~UINT64_C(0xffff) : va;
        hi = block ? (va + 0x4000u + 0xffffu) & ~UINT64_C(0xffff) : va + 0x4000u;
        if (n && lo <= base[n - 1] + size[n - 1]) {
            if (hi > base[n - 1] + size[n - 1])
                size[n - 1] = hi - base[n - 1];
        } else {
            base[n] = lo, size[n] = hi - lo, n++;
        }
    }
    return n;
}

static void test_private(const struct agxw_g17_bundle *b, const struct g17tc_plan *exact,
                         const struct g17tc_plan *block, struct g17tc_advisory *adv)
{
    static uint64_t store[2048];
    uint8_t lit[16384], *client = (uint8_t *)store;
    uint64_t base[400], size[400];
    for (int m = 0; m < 2; m++) {
        const struct g17tc_plan *p = m ? block : exact;
        uint32_t n = ref_ranges(b, m, base, size), rc = 0, i;
        size_t bytes = g17tc_encode_private(p, 5, client, sizeof(store), &rc), want = 32 + 2u * n * 16u;
        uint8_t d[32];
        check_begin(m ? "private_v5_block64" : "private_v5_exact");
        memset(lit, 0, sizeof(lit));
        put32(lit, 0, 5), put32(lit, 4, 32), put32(lit, 8, 0), put32(lit, 12, 0), put32(lit, 16, 0);
        put32(lit, 20, 0x2u | 0x4u | 0x8u); /* READ_SET | CLEAN_SET | HOST_WRITES_RELEASED */
        put32(lit, 24, n), put32(lit, 28, n);
        for (i = 0; i < n; i++) {
            put64(lit, 32 + 16u * i, base[i]), put64(lit, 40 + 16u * i, size[i]);
            put64(lit, 32 + 16u * (n + i), base[i]), put64(lit, 40 + 16u * (n + i), size[i]);
        }
        g17tc_sha256(client, bytes, d);
        detail("bytes=%zu want=%zu ranges=%u ref_ranges=%u first_diff=%d", bytes, want, rc, n,
               bytes == want ? first_diff(client, lit, want) : -2);
        g17tc_json_u64(&J, "bytes", bytes);
        g17tc_json_u64(&J, "ranges", rc);
        g17tc_json_digest(&J, "sha256", d);
        check_end(bytes == want && rc == n && memcmp(client, lit, want) == 0);
        if (m == 0)
            g17tc_advisory_eval(exact, client, (uint32_t)bytes, 0, 0, adv);
    }

    check_begin("private_v1_alloc_context");
    {
        struct agxw_alloc_private ap;
        struct agxw_context_private cp;
        uint8_t v1[24], l1[24] = {0}, la[32] = {0}, lc[24] = {0};
        size_t n1 = g17tc_encode_private(exact, 1, v1, sizeof(v1), NULL);
        int alloc_ok;
        put32(l1, 0, 1), put32(l1, 4, 24);
        g17tc_alloc_private(0x20000, &ap);
        put32(la, 0, 1), put32(la, 4, 32), put64(la, 8, 0x20000), put32(la, 16, 0), put32(la, 20, 16);
        g17tc_context_private(G17TC_USC_BASE, &cp);
        put32(lc, 0, 1), put32(lc, 4, 24), put32(lc, 8, 1), put32(lc, 12, 0), put64(lc, 16, G17TC_USC_BASE);
        alloc_ok = agxw_alloc_private_validate(&ap, sizeof(ap)) == 0;
        detail("v1=%s alloc=%s context=%s alloc_validator=%s", n1 == 24 && !memcmp(v1, l1, 24) ? "ok" : "bad",
               !memcmp(&ap, la, 32) ? "ok" : "bad", !memcmp(&cp, lc, 24) ? "ok" : "bad",
               alloc_ok ? "accepts" : "refuses");
        check_end(n1 == 24 && !memcmp(v1, l1, 24) && !memcmp(&ap, la, 32) && !memcmp(&cp, lc, 24) && alloc_ok);
    }
}

/* ---------------------------------------------------------------- oracle */

static void test_oracle(const uint8_t *rgba, size_t size)
{
    struct agxw_g17_triangle_check c;
    struct g17tc_output_class oc;
    uint8_t d[32], *tmp;
    char h[65];
    int ok;

    check_begin("oracle_linux_rgba");
    if (size != AGXW_G17_TRIANGLE_BYTES) {
        detail("size=%zu", size);
        check_end(0);
        return;
    }
    agxw_g17_triangle_check(rgba, &c);
    g17tc_classify_output(rgba, &oc);
    g17tc_sha256(rgba, size, d);
    hexstr(d, h);
    detail("fg=%u bg=%u unexpected=%u wrong=%u passed=%u class=%s sha256=%s", c.foreground, c.background,
           c.unexpected, c.wrong, c.passed, oc.name, h);
    g17tc_json_digest(&J, "sha256", d);
    check_end(c.foreground == 18432 && c.background == 47104 && !c.unexpected && !c.wrong && c.passed &&
              !strcmp(oc.name, "written") && !memcmp(d, k_linux_rgba_sha256, 32));

    /* Negative controls: the checks must be able to fail. */
    check_begin("oracle_negative_controls");
    tmp = malloc(size);
    memset(tmp, 0xa5, size);
    agxw_g17_triangle_check(tmp, &c);
    g17tc_classify_output(tmp, &oc);
    ok = !c.passed && !strcmp(oc.name, "untouched");
    detail("all_a5=%s/%s ", c.passed ? "pass" : "fail", oc.name);
    memcpy(tmp, rgba, size);
    memset(tmp + 4 * (128 * 256 + 128), 0xa5, 4);
    agxw_g17_triangle_check(tmp, &c);
    g17tc_classify_output(tmp, &oc);
    ok &= !c.passed && !strcmp(oc.name, "partial");
    detail("one_a5_pixel=%s/%s ", c.passed ? "pass" : "fail", oc.name);
    memcpy(tmp, rgba, size);
    tmp[4 * (128 * 256 + 128)] ^= 0x01; /* within the oracle's +-1 */
    agxw_g17_triangle_check(tmp, &c);
    g17tc_sha256(tmp, size, d);
    ok &= c.passed && memcmp(d, k_linux_rgba_sha256, 32) != 0;
    detail("lsb_flip=oracle_%s_sha_%s", c.passed ? "pass" : "fail",
           memcmp(d, k_linux_rgba_sha256, 32) ? "differs" : "same");
    free(tmp);
    check_end(ok);
}

/* ---------------------------------------------------------------- repeat */

/* --repeat goes through the client's own parser (g17tc_parse_u64_w, also
 * used for every other number option); the bounds are on the 64-bit value. */
static void test_repeat_args(void)
{
    static const struct {
        const char *arg;
        int ok;
        uint32_t value;
    } cases[] = {
        {"1", 1, 1},       {"64", 1, 64},      {"0x40", 1, 64}, {"0", 0, 0},
        {"65", 0, 0},      {"0x41", 0, 0},     {"", 0, 0},      {"2x", 0, 0},
        {"-1", 0, 0},      {"4294967297", 0, 0} /* 2^32 + 1: must not truncate to 1 */,
        {"18446744073709551617", 0, 0} /* past UINT64_MAX */};
    struct g17tc_repeat r;
    uint32_t bad = 0;

    check_begin("repeat_argument_bounds");
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint16_t w[32];
        uint32_t v = 0xdeadbeefu;
        size_t k;
        int rc, good;
        for (k = 0; cases[i].arg[k]; k++)
            w[k] = (uint8_t)cases[i].arg[k];
        w[k] = 0;
        rc = g17tc_parse_repeat(w, &v);
        good = cases[i].ok ? rc == 0 && v == cases[i].value : rc != 0 && v == 0xdeadbeefu;
        if (!good) {
            bad++;
            detail("'%s'->rc=%d,v=%u ", cases[i].arg, rc, v);
        }
    }
    /* an out-of-range count that reached the loop would run nothing */
    g17tc_repeat_init(&r, 0);
    if (g17tc_repeat_next(&r) != NULL || g17tc_repeat_passed(&r))
        bad++, detail("init(0) runs ");
    g17tc_repeat_init(&r, G17TC_REPEAT_MAX + 1u);
    if (g17tc_repeat_next(&r) != NULL || g17tc_repeat_passed(&r))
        bad++, detail("init(65) runs ");
    detail("cases=%zu bad=%u", sizeof(cases) / sizeof(cases[0]), bad);
    check_end(bad == 0);
}

/* The receipt's repeat object and each repeat_gen step, against literal JSON. */
static void test_repeat_receipt(void)
{
    static const char want_a[] =
        "{\"repeat\":{\"requested\":3,\"completed\":2,\"passed\":1,\"first_failed_gen\":2,"
        "\"fail_image\":\"triangle-fail.rgba\",\"generations\":["
        "{\"gen\":1,\"verdict\":\"pass\",\"signal_value\":1,\"fence_value_before_submit\":0,"
        "\"wait\":\"signalled\",\"wait_ms\":3,\"fence_value_after_wait\":1,\"refill_bytes_a5\":262144,"
        "\"classification\":\"written\",\"bytes_a5\":0,\"pixels_a5\":0,\"foreground\":18432,"
        "\"background\":47104,\"unexpected\":0,\"wrong\":0,\"oracle_passed\":true,"
        "\"sha256\":\"ce4e527e102b5e2f\",\"matches_linux\":true},"
        "{\"gen\":2,\"verdict\":\"partial\",\"signal_value\":2,\"fence_value_before_submit\":1,"
        "\"wait\":\"signalled\",\"wait_ms\":2,\"fence_value_after_wait\":2,\"refill_bytes_a5\":262144,"
        "\"classification\":\"partial\",\"bytes_a5\":4,\"pixels_a5\":1,\"foreground\":18431,"
        "\"background\":47104,\"unexpected\":1,\"wrong\":0,\"oracle_passed\":false,"
        "\"sha256\":\"0001020304050607\",\"matches_linux\":false}]}}";
    static const char want_b[] =
        "{\"requested\":2,\"completed\":1,\"passed\":0,\"first_failed_gen\":1,\"fail_image\":null,"
        "\"generations\":[{\"gen\":1,\"verdict\":\"submit_failed\",\"signal_value\":1,"
        "\"fence_value_before_submit\":null,\"wait\":\"not_reached\",\"wait_ms\":0,"
        "\"fence_value_after_wait\":null,\"refill_bytes_a5\":262144,\"classification\":null,"
        "\"bytes_a5\":null,\"pixels_a5\":null,\"foreground\":null,\"background\":null,"
        "\"unexpected\":null,\"wrong\":null,\"oracle_passed\":null,\"sha256\":null,"
        "\"matches_linux\":false}]}";
    static struct g17tc_repeat r;
    static char buf[8192];
    struct g17tc_json j;
    struct g17tc_gen *g;
    int ok_a, ok_b;

    check_begin("repeat_receipt_encoding");
    /* A: generation 1 matched Linux, generation 2 came back partial. */
    g17tc_repeat_init(&r, 3);
    g = g17tc_repeat_next(&r);
    g->refill_bytes_a5 = AGXW_G17_TRIANGLE_BYTES, g->fence_visible = 1, g->fence_before = 0;
    g->submitted = 1, g->wait = G17TC_WAIT_SIGNALLED, g->wait_ms = 3, g->fence_after = 1, g->have_image = 1;
    g->output = (struct g17tc_output_class){0, 0, "written"};
    g->oracle = (struct agxw_g17_triangle_check){18432, 47104, 0, 0, 1};
    memcpy(g->sha256, k_linux_rgba_sha256, 32), g->matches_linux = 1;
    g17tc_repeat_commit(&r);
    g = g17tc_repeat_next(&r);
    g->refill_bytes_a5 = AGXW_G17_TRIANGLE_BYTES, g->fence_visible = 1, g->fence_before = 1;
    g->submitted = 1, g->wait = G17TC_WAIT_SIGNALLED, g->wait_ms = 2, g->fence_after = 2, g->have_image = 1;
    g->output = (struct g17tc_output_class){4, 1, "partial"};
    g->oracle = (struct agxw_g17_triangle_check){18431, 47104, 1, 0, 0};
    for (int i = 0; i < 32; i++)
        g->sha256[i] = (uint8_t)i;
    g17tc_repeat_commit(&r);
    g17tc_json_init(&j, buf, sizeof(buf));
    g17tc_json_obj_begin(&j, NULL);
    g17tc_repeat_json(&j, "repeat", &r, "triangle-fail.rgba");
    g17tc_json_obj_end(&j);
    ok_a = g17tc_json_finish(&j) == 0 && j.len == sizeof(want_a) - 1 && !memcmp(buf, want_a, j.len);
    detail("pass_then_partial=%s(len %zu/%zu,first_diff %d) ", ok_a ? "ok" : "bad", j.len, sizeof(want_a) - 1,
           first_diff((const uint8_t *)buf, (const uint8_t *)want_a,
                      j.len < sizeof(want_a) - 1 ? j.len : sizeof(want_a) - 1));

    /* B: submit refused on generation 1, fence without a CPU-visible value. */
    g17tc_repeat_init(&r, 2);
    g = g17tc_repeat_next(&r);
    g->refill_bytes_a5 = AGXW_G17_TRIANGLE_BYTES;
    g17tc_repeat_commit(&r);
    g17tc_json_init(&j, buf, sizeof(buf));
    g17tc_repeat_json(&j, NULL, &r, NULL);
    ok_b = g17tc_json_finish(&j) == 0 && j.len == sizeof(want_b) - 1 && !memcmp(buf, want_b, j.len);
    detail("submit_failed_no_fence=%s(len %zu/%zu)", ok_b ? "ok" : "bad", j.len, sizeof(want_b) - 1);
    check_end(ok_a && ok_b);
}

enum sim_fault {
    SIM_NONE,
    SIM_REFILL,       /* the refill did not read back as 0xa5 */
    SIM_FENCE_REUSE,  /* fence already at this generation's value before submit */
    SIM_TIMEOUT,
    SIM_DEVICE_ERROR, /* fence all ones, Linux-identical pixels (stale memory) */
    SIM_FENCE_LOW,    /* event fired on an earlier value, Linux-identical pixels */
    SIM_UNTOUCHED,    /* signalled, nothing drawn */
    SIM_PARTIAL,      /* early completion: one pixel still a5a5a5a5 */
    SIM_LSB           /* oracle pass, not bit-exact */
};

/* One generation the way the client's run_repeat() fills it. */
static void sim_generation(struct g17tc_gen *g, enum sim_fault f, const uint8_t *rgba, uint8_t *img,
                           uint64_t *fence)
{
    g->refill_bytes_a5 = f == SIM_REFILL ? AGXW_G17_TRIANGLE_BYTES - 4u : AGXW_G17_TRIANGLE_BYTES;
    g->fence_visible = 1;
    g->fence_before = f == SIM_FENCE_REUSE ? g->signal_value : *fence;
    if (g17tc_gen_presubmit_verdict(g) != G17TC_GEN_PASS)
        return; /* not submitted */
    g->submitted = 1;
    g->wait = f == SIM_TIMEOUT ? G17TC_WAIT_TIMEOUT : G17TC_WAIT_SIGNALLED;
    g->wait_ms = 3;
    if (f == SIM_DEVICE_ERROR)
        *fence = UINT64_MAX;
    else if (f == SIM_FENCE_LOW)
        *fence = g->signal_value - 1u;
    else if (f != SIM_TIMEOUT)
        *fence = g->signal_value;
    g->fence_after = *fence;
    memcpy(img, rgba, AGXW_G17_TRIANGLE_BYTES);
    if (f == SIM_TIMEOUT || f == SIM_UNTOUCHED)
        memset(img, 0xa5, AGXW_G17_TRIANGLE_BYTES);
    else if (f == SIM_PARTIAL)
        memset(img + 4 * (200 * 256 + 17), 0xa5, 4);
    else if (f == SIM_LSB)
        img[4 * (128 * 256 + 128)] ^= 0x01;
    g->have_image = 1;
    g17tc_classify_output(img, &g->output);
    agxw_g17_triangle_check(img, &g->oracle);
    g17tc_sha256(img, AGXW_G17_TRIANGLE_BYTES, g->sha256);
    g->matches_linux = memcmp(g->sha256, k_linux_rgba_sha256, 32) == 0;
}

/* Stop at the first failing generation; counts, verdict, exit code, fence
 * values 1..N, and no fence or pixel outcome can turn a bad generation into a
 * pass (device error and early wake-up with Linux-identical stale pixels). */
static void test_repeat_stop(const uint8_t *rgba, size_t size)
{
    static const struct {
        const char *name;
        enum sim_fault fault;
        uint32_t at; /* 1-based generation; 0 = none */
        uint32_t verdict;
        int exit_code;
    } cases[] = {
        {"all_pass", SIM_NONE, 0, G17TC_GEN_PASS, G17TC_EXIT_PASS},
        {"refill", SIM_REFILL, 4, G17TC_GEN_REFILL, G17TC_EXIT_MEMORY},
        {"fence_reuse", SIM_FENCE_REUSE, 2, G17TC_GEN_FENCE_REUSED, G17TC_EXIT_WAIT},
        {"timeout", SIM_TIMEOUT, 1, G17TC_GEN_TIMEOUT, G17TC_EXIT_TIMEOUT},
        {"device_error", SIM_DEVICE_ERROR, 2, G17TC_GEN_DEVICE_ERROR, G17TC_EXIT_WAIT},
        {"fence_low", SIM_FENCE_LOW, 3, G17TC_GEN_FENCE_LOW, G17TC_EXIT_WAIT},
        {"untouched", SIM_UNTOUCHED, 2, G17TC_GEN_UNTOUCHED, G17TC_EXIT_OUTPUT},
        {"partial", SIM_PARTIAL, 3, G17TC_GEN_PARTIAL, G17TC_EXIT_OUTPUT},
        {"not_bit_exact", SIM_LSB, 2, G17TC_GEN_NOT_BIT_EXACT, G17TC_EXIT_NOT_BIT_EXACT}};
    static struct g17tc_repeat r;
    const uint32_t n = 4;
    uint8_t *img;
    uint32_t bad = 0;

    check_begin("repeat_stop_at_first_failure");
    if (size != AGXW_G17_TRIANGLE_BYTES || (img = malloc(size)) == NULL) {
        detail("size=%zu", size);
        check_end(0);
        return;
    }
    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        struct g17tc_gen *g;
        uint64_t fence = 0;
        uint32_t last = G17TC_GEN_VERDICTS, ran = 0, want_ran = cases[c].at ? cases[c].at : n;
        int exit_code, ok = 1;
        g17tc_repeat_init(&r, n);
        while ((g = g17tc_repeat_next(&r)) != NULL && ran < n + 1u) {
            ok &= g->gen == ran + 1u && g->signal_value == (uint64_t)ran + 1u;
            sim_generation(g, g->gen == cases[c].at ? cases[c].fault : SIM_NONE, rgba, img, &fence);
            last = g17tc_repeat_commit(&r);
            ran++;
        }
        exit_code = g17tc_gen_exit_code(last);
        ok &= ran == want_ran && r.completed == want_ran && r.passed == want_ran - (cases[c].at != 0);
        ok &= r.first_failed == cases[c].at && last == cases[c].verdict && exit_code == cases[c].exit_code;
        ok &= g17tc_repeat_passed(&r) == (cases[c].at == 0) && g17tc_repeat_next(&r) == NULL;
        for (uint32_t i = 0; i + 1u < r.completed; i++)
            ok &= r.gen[i].verdict == G17TC_GEN_PASS;
        if (!ok) {
            bad++;
            detail("%s:ran=%u,passed=%u,first=%u,verdict=%s,exit=%d ", cases[c].name, ran, r.passed,
                   r.first_failed, g17tc_gen_verdict_name(last), exit_code);
        }
    }
    free(img);
    detail("cases=%zu bad=%u", sizeof(cases) / sizeof(cases[0]), bad);
    check_end(bad == 0);
}

/* ------------------------------------------------------------------- main */

int main(int argc, char **argv)
{
    const char *bundle_path = NULL, *rgba_path = NULL, *out_path = "result.json";
    uint8_t *bundle_data, *rgba;
    size_t bundle_size = 0, rgba_size = 0;
    struct agxw_g17_bundle bundle;
    static struct g17tc_plan exact, block;
    struct g17tc_advisory adv;
    uint8_t dma_sha[32] = {0}, upload_sha[32] = {0};
    int layout;
    FILE *f;

    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--bundle"))
            bundle_path = argv[i + 1];
        else if (!strcmp(argv[i], "--rgba"))
            rgba_path = argv[i + 1];
        else if (!strcmp(argv[i], "--out"))
            out_path = argv[i + 1];
    }
    if (bundle_path == NULL || rgba_path == NULL) {
        fprintf(stderr, "usage: host_test --bundle PATH --rgba PATH [--out result.json]\n");
        return 2;
    }
    bundle_data = read_all(bundle_path, &bundle_size);
    rgba = read_all(rgba_path, &rgba_size);
    if (bundle_data == NULL || rgba == NULL) {
        fprintf(stderr, "cannot read inputs\n");
        return 2;
    }
    memset(&adv, 0, sizeof(adv));

    g17tc_json_init(&J, g_json_buf, sizeof(g_json_buf));
    g17tc_json_obj_begin(&J, NULL);
    g17tc_json_str(&J, "tool", "g17-triangle-client host-test");
    g17tc_json_obj_begin(&J, "inputs");
    g17tc_json_str(&J, "bundle_path", bundle_path);
    g17tc_json_u64(&J, "bundle_bytes", bundle_size);
    g17tc_json_str(&J, "linux_rgba_path", rgba_path);
    g17tc_json_u64(&J, "linux_rgba_bytes", rgba_size);
    g17tc_json_obj_end(&J);
    g17tc_json_arr_begin(&J, "checks");

    test_sha256();
    if (test_bundle(bundle_data, bundle_size, &bundle)) {
        test_plans(&bundle, &exact, &block, upload_sha);
        test_submit_bytes(dma_sha);
        test_private(&bundle, &exact, &block, &adv);
    }
    test_oracle(rgba, rgba_size);
    test_repeat_args();
    test_repeat_receipt();
    test_repeat_stop(rgba, rgba_size);
    check_begin("d3dkmt_layout_vs_honeykrisp");
    layout = g17tc_kmt_layout_checks();
    if (layout < 0) {
        check_skip("agx_d3dkmt.h not extracted from patch 0014");
    } else {
        detail("compile_time_checks=%d (sizeof/offsetof/constant pairs, all hold or the build fails)", layout);
        check_end(layout > 100);
    }
    g17tc_json_arr_end(&J);

    g17tc_json_obj_begin(&J, "artifacts");
    g17tc_json_digest(&J, "dma_sha256", dma_sha);
    g17tc_json_digest(&J, "uploaded_pages_sha256", upload_sha);
    g17tc_json_u64(&J, "dma_bytes", G17TC_DMA_BYTES);
    g17tc_json_hex(&J, "dma_va", G17TC_DEFAULT_DMA_VA);
    g17tc_json_hex(&J, "usc_exec_base", G17TC_USC_BASE);
    g17tc_json_obj_end(&J);

    g17tc_json_obj_begin(&J, "kmd_validators_today");
    g17tc_json_str(&J, "note",
                   "advisory, not pass/fail: what the in-tree validators say about the exact-plan G17 request");
    g17tc_json_bool(&J, "context_private_accepted", adv.context_private == 0);
    g17tc_json_bool(&J, "submit_private_v5_accepted", adv.submit_private == 0);
    g17tc_json_u64(&J, "va_protection_refusals", adv.va_protection_fail);
    g17tc_json_u64(&J, "segments_outside_j813_profile_user_range", adv.segments_not_j813_user);
    g17tc_json_u64(&J, "segments_outside_39bit_user_window", adv.segments_not_g14_user);
    g17tc_json_bool(&J, "dma_buffer_in_j813_user_range", adv.dma_j813_user);
    g17tc_json_obj_end(&J);

    g17tc_json_obj_begin(&J, "summary");
    g17tc_json_u64(&J, "passed", (uint64_t)g_passed);
    g17tc_json_u64(&J, "failed", (uint64_t)g_failed);
    g17tc_json_u64(&J, "skipped", (uint64_t)g_skipped);
    g17tc_json_obj_end(&J);
    g17tc_json_str(&J, "result", g_failed == 0 ? "pass" : "fail");
    g17tc_json_obj_end(&J);
    if (g17tc_json_finish(&J) != 0) {
        fprintf(stderr, "result.json overflow\n");
        return 1;
    }
    f = fopen(out_path, "wb");
    if (f == NULL || fwrite(g_json_buf, 1, J.len, f) != J.len || fputc('\n', f) == EOF || fclose(f) != 0) {
        fprintf(stderr, "cannot write %s\n", out_path);
        return 1;
    }
    printf("host-test: %d passed, %d failed, %d skipped -> %s\n", g_passed, g_failed, g_skipped, out_path);
    free(bundle_data);
    free(rgba);
    return g_failed == 0 ? 0 : 1;
}
