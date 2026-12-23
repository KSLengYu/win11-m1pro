/* SPDX-License-Identifier: MIT */
/*
 * The C side of the J813 client VA differential (run.py, FAILURE-MODEL.md).
 *
 *   replay --checks OUT     structural checks; first line: the published VA
 *                           params; last line: RESULT PASS|FAIL n/m.
 *   replay CASES OUT        one verdict line per case, for run.py to compare
 *                           with reference.rs (Linux e50ba38).
 *
 * Every verdict comes from production code: the params builder, the J813
 * profile (agxw_profile.c: read ranges in v3/v5 submit records, the USC
 * window), the DMA fetch the KMD calls (agxw_dma_copy.c
 * agxw_dma_fetch_command_profile, over a UAT image built by the UAT core), the
 * contract core the winsys compiles (agxw_contract.c: bind, read-range and
 * USC-base validators over the layout the published params describe), the
 * paging guard (agxw_paging.c), and the job's command-pointer admission
 * (translate_covers, extracted from agxw_agx3_job.c by run.py into
 * job_covers.inc with covers() stubbed to "mapped").
 */
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agx_uat.h"
#include "agxw_contract.h"
#include "agxw_dma_copy.h"
#include "agxw_agx3_params.h"
#include "agxw_agx3_translate.h"
#include "agxw_paging.h"
#include "agxw_profile.h"

struct agxw_g17_job;
/* The job's page-table walk; the differential asks about addresses only. */
static int covers(struct agxw_g17_job *j, uint64_t va, uint64_t size, int write)
{
    (void)j, (void)va, (void)size, (void)write;
    return 1;
}
#include "job_covers.inc"

/* agxw_agx3_job.c's constants are the contract's and the profile's. */
_Static_assert(KERNEL_START == AGXW_J813_DRIVER_START, "job KERNEL_START is the driver range");
_Static_assert(KERNEL_END == AGXW_J813_DRIVER_END, "job KERNEL_END is the driver range");

#define P UINT64_C(0x4000)
#define LEAF_SPAN (UINT64_C(2048) * P)

static const struct agxw_g17_params_identity m5 = {0x0b011000u, 0x0001010au, {0x3ffu, 0u, 0u}};
static const struct agxw_hardware_profile *j813;
static struct agxw_g17_params_global params;
static struct agxw_va_layout layout; /* what the winsys derives from params */

static unsigned checks, failures;
static FILE *report;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok)
        failures++;
    fprintf(report, "%s %s\n", ok ? "PASS" : "FAIL", what);
}

static int setup(void)
{
    j813 = agxw_profile_lookup(AGXW_PROFILE_J813);
    if (agxw_g17_params_build(&m5, j813, &params) != 0)
        return -1;
    return agxw_va_layout_from_params(params.gpu_generation, params.vm_start, params.vm_end,
                                      params.vm_kernel_min_size, &layout);
}

/* ---- Verdicts ------------------------------------------------------------------------- */

static int read_v3(uint64_t va, uint64_t length, int profile)
{
    struct {
        struct agxw_submit_private_v3 h;
        struct agxw_submit_read_range r[1];
    } s;
    memset(&s, 0, sizeof(s));
    s.h.base.version = AGXW_SUBMIT_PRIVATE_VERSION_V3;
    s.h.base.struct_size = (uint32_t)sizeof(s.h);
    s.h.base.flags = AGXW_SUBMIT_READ_SET_COMPLETE;
    s.h.read_range_count = 1;
    s.r[0].gpu_va = va;
    s.r[0].length = length;
    return (profile ? agxw_profile_submit_private_validate(j813, &s.h.base, sizeof(s))
                    : agxw_submit_private_validate_layout(&s.h.base, sizeof(s), &layout)) == 0;
}

/* v5: the range as the read set and again as the clean set. */
static int read_v5(uint64_t va, uint64_t length)
{
    struct {
        struct agxw_submit_private_v5 h;
        struct agxw_submit_read_range r[2];
    } s;
    memset(&s, 0, sizeof(s));
    s.h.base.version = AGXW_SUBMIT_PRIVATE_VERSION_V5;
    s.h.base.struct_size = (uint32_t)sizeof(s.h);
    s.h.base.flags = AGXW_SUBMIT_READ_SET_COMPLETE | AGXW_SUBMIT_CLEAN_SET_COMPLETE;
    s.h.read_range_count = 1;
    s.h.clean_range_count = 1;
    s.r[0].gpu_va = s.r[1].gpu_va = va;
    s.r[0].length = s.r[1].length = length;
    return agxw_profile_submit_private_validate(j813, &s.h.base, sizeof(s)) == 0;
}

static int usc_ok(uint64_t base, int profile)
{
    struct agxw_context_private c;
    memset(&c, 0, sizeof(c));
    c.version = AGXW_CONTEXT_PRIVATE_VERSION;
    c.struct_size = (uint32_t)sizeof(c);
    c.priority = AGXW_PRIORITY_MEDIUM;
    c.usc_exec_base = base;
    return (profile ? agxw_profile_context_private_validate(j813, &c, sizeof(c))
                    : agxw_context_private_validate_layout(&c, sizeof(c), 0, 0, &layout)) == 0;
}

/* The paging guard over a bind's leaf writes, one UPDATE_PAGE_TABLE per leaf
 * as VidMm issues them, in 4 KiB (and, when aligned, 64 KiB) logical pages.
 * Returns the entries the guard keeps from the hardware twin, or -1 when it
 * placed a skip span other than exactly the leaf's overlap with the range. */
static int64_t guard_skipped(uint64_t va, uint64_t size, uint64_t logical)
{
    const uint64_t lo = j813->private_start, hi = j813->private_end;
    int64_t total = 0;
    for (uint64_t first = va; first < va + size;)
    {
        const uint64_t leaf = first & ~(LEAF_SPAN - 1u);
        const uint64_t end = va + size < leaf + LEAF_SPAN ? va + size : leaf + LEAF_SPAN;
        uint32_t sf = 0, sc = 0;
        uint64_t ov_lo = first > lo ? first : lo, ov_hi = end < hi ? end : hi;
        uint64_t want_first = 0, want_count = 0;
        if (agxw_leaf_update_driver_span(first, (uint32_t)((first - leaf) / logical), logical,
                                         (uint32_t)((first - leaf) / P),
                                         (uint32_t)((end - first) / P), lo, hi, &sf, &sc) != 0)
            return -1;
        if (ov_lo < ov_hi)
            want_first = (ov_lo - first) / P, want_count = (ov_hi - ov_lo) / P;
        if (sc != want_count || (sc != 0u && sf != want_first))
            return -1;
        total += sc;
        first = end;
    }
    return total;
}

/* ---- DMA buffers through the KMD's entry point ---------------------------------------------
 * AgxwSubmitG17Locked hands DmaBufferVirtualAddress and DmaBufferSize to
 * agxw_dma_fetch_command_profile with the adapter's profile and a source that walks the VM's
 * TTBAT slot. Here that slot's TTBR0 is a UAT image built by the UAT core's map_page, which
 * maps every page the probe's buffer touches (the driver range included: the job maps its
 * objects GPU read-write into the client VM) GPU-readable at PA == VA. A refusal can then only
 * be the range check's, and a missing check shows as a copy of driver-range bytes. The byte
 * reader synthesizes memory: a valid header at the buffer's VA, a per-page pattern elsewhere,
 * and it counts every byte it hands out from a driver-range page. */
#define DMA_CTX 5u /* the TTBAT slot (AGXW_G17 contexts start at 5) */
#define DMA_TTBAT UINT64_C(0x3e000000000)
#define DMA_POOL UINT64_C(0x3f000000000)
#define DMA_POOL_PAGES 16u
#define DMA_HEADER ((uint64_t)sizeof(struct agxw_dma_header))
#define VA_TOP (UINT64_C(1) << 42)
/* Harness errors, outside the core's status range. */
#define DMA_PROBE_SETUP 96
#define DMA_PROBE_SIZE 98
#define DMA_PROBE_PAYLOAD 99

static struct
{
    uint64_t ttbat[2u * NTASI_AGX_UAT_NUM_CONTEXTS];
    uint64_t pool[DMA_POOL_PAGES][P / 8u];
    unsigned used;
    uint64_t va;
    uint8_t header[sizeof(struct agxw_dma_header)];
    uint64_t kread; /* bytes handed out from driver-range pages */
} dm;
static uint8_t dma_cmdbuf[AGXW_MAX_CMDBUF_BYTES];

static uint64_t *dma_word(uint64_t pa)
{
    if ((pa & 7u) != 0u)
        return NULL;
    if (pa >= DMA_TTBAT && pa - DMA_TTBAT < sizeof(dm.ttbat))
        return &dm.ttbat[(pa - DMA_TTBAT) / 8u];
    if (pa >= DMA_POOL && pa - DMA_POOL < (uint64_t)dm.used * P)
        return &dm.pool[(pa - DMA_POOL) / P][((pa - DMA_POOL) % P) / 8u];
    return NULL;
}

static int dma_read64(void *context, uint64_t pa, uint64_t *value)
{
    const uint64_t *word = dma_word(pa);
    (void)context;
    if (word == NULL)
        return -1;
    *value = *word;
    return 0;
}

static int dma_write64(void *context, uint64_t pa, uint64_t value)
{
    uint64_t *word = dma_word(pa);
    (void)context;
    if (word == NULL)
        return -1;
    *word = value;
    return 0;
}

static int dma_alloc(void *context, unsigned level, uint64_t *pa)
{
    (void)context, (void)level;
    if (dm.used == DMA_POOL_PAGES)
        return -1;
    memset(dm.pool[dm.used], 0, sizeof(dm.pool[0]));
    *pa = DMA_POOL + (uint64_t)dm.used++ * P;
    return 0;
}

static void dma_free(void *context, uint64_t pa)
{
    (void)context, (void)pa; /* the pool is reset per probe */
}

static uint8_t dma_page_byte(uint64_t va)
{
    return (uint8_t)(((va / P) * 0x9du) + 1u);
}

static uint8_t dma_byte(uint64_t va)
{
    return va - dm.va < DMA_HEADER ? dm.header[va - dm.va] : dma_page_byte(va);
}

static int dma_read_physical(void *context, uint64_t pa, void *destination, size_t size)
{
    uint8_t *out = destination;
    (void)context;
    if (size > UINT64_MAX - pa)
        return -1;
    for (size_t done = 0; done < size;)
    {
        const uint64_t at = pa + done;
        size_t chunk = (size_t)(P - (at & (P - 1u)));
        if (chunk > size - done)
            chunk = size - done;
        memset(out + done, dma_page_byte(at), chunk);
        if (at < KERNEL_END && at + chunk > KERNEL_START)
            dm.kread += (at + chunk < KERNEL_END ? at + chunk : KERNEL_END) -
                        (at > KERNEL_START ? at : KERNEL_START);
        done += chunk;
    }
    for (uint64_t k = 0; k < DMA_HEADER; k++)
        if (dm.va + k >= pa && dm.va + k - pa < size)
            out[dm.va + k - pa] = dm.header[k];
    return 0;
}

/* One SubmitCommandVirtual DMA buffer [va, va + size): the core's status, or a harness error. */
static int dma_fetch(uint64_t va, uint64_t size, uint64_t *kread)
{
    const struct ntasi_agx_uat_pt_ops ops = {dma_read64, dma_write64, dma_alloc, dma_free, NULL};
    const struct agxw_dma_copy_source source = {dma_read64, dma_read_physical, NULL, DMA_TTBAT,
                                                DMA_CTX};
    const struct agxw_dma_header want = {AGXW_DMA_MAGIC, (uint32_t)DMA_HEADER,
                                         (uint32_t)(size - DMA_HEADER), 0u};
    struct agxw_dma_header got;
    struct ntasi_agx_uat_prot prot;
    uint64_t root[2], ttbr[2], failure = 0, end;
    int rc;

    *kread = 0;
    memset(dm.ttbat, 0, sizeof(dm.ttbat));
    memset(dm.header, 0, sizeof(dm.header));
    dm.used = 0;
    dm.kread = 0;
    dm.va = va;
    /* AgxwSubmitArgumentsValidate's DmaBufferSize bounds; run.py never sends others. */
    if (size <= DMA_HEADER || size > AGXW_MAX_CMDBUF_BYTES + DMA_HEADER)
        return DMA_PROBE_SIZE;
    memcpy(dm.header, &want, sizeof(want));
    if (dma_alloc(NULL, 1u, &root[0]) != 0 || dma_alloc(NULL, 1u, &root[1]) != 0 ||
        ntasi_agx_uat_user_protection(true, true, &prot) != NTASI_AGX_UAT_OK)
        return DMA_PROBE_SETUP;
    ttbr[0] = dm.ttbat[2u * DMA_CTX] = ntasi_agx_uat_ttbr_encode(root[0], DMA_CTX);
    ttbr[1] = dm.ttbat[2u * DMA_CTX + 1u] = ntasi_agx_uat_ttbr_encode(root[1], DMA_CTX);
    end = size > VA_TOP || va > VA_TOP - size ? VA_TOP : va + size;
    for (uint64_t page = va & ~(P - 1u); va < VA_TOP && page < end; page += P)
        if (ntasi_agx_uat_map_page(&j813->uat, &ops, NULL, ttbr, page, page, &prot) !=
            NTASI_AGX_UAT_OK)
            return DMA_PROBE_SETUP;
    rc = agxw_dma_fetch_command_profile(j813, &source, va, (uint32_t)size, dma_cmdbuf,
                                        sizeof(dma_cmdbuf), &got, &failure);
    *kread = dm.kread;
    if (rc == AGXW_DMA_COPY_OK)
    {
        /* The payload is the mapped pages' bytes: the first byte of every page and the last. */
        const uint64_t n = size - DMA_HEADER;
        if (memcmp(&got, &want, sizeof(want)) != 0 ||
            dma_cmdbuf[n - 1u] != dma_byte(va + DMA_HEADER + n - 1u))
            return DMA_PROBE_PAYLOAD;
        for (uint64_t i = 0; i < n; i = ((va + DMA_HEADER + i) | (P - 1u)) + 1u - va - DMA_HEADER)
            if (dma_cmdbuf[i] != dma_byte(va + DMA_HEADER + i))
                return DMA_PROBE_PAYLOAD;
    }
    return rc;
}

static uint64_t hex(const char *s)
{
    return strtoull(s, NULL, 16);
}

static int run_cases(const char *in_path, const char *out_path)
{
    FILE *in = fopen(in_path, "r"), *out = fopen(out_path, "w");
    char id[64], kind[16], a[32], s[32];
    if (in == NULL || out == NULL)
        return 2;
    while (fscanf(in, "%63s %15s %31s %31s", id, kind, a, s) == 4)
    {
        const uint64_t va = hex(a), size = hex(s);
        if (strcmp(kind, "bind") == 0)
        {
            /* The winsys refuses a bind its layout does not admit. The KMD does
             * not: a raw D3DKMTMapGpuVirtualAddress reaches VidMm, and the
             * guard keeps the driver range's entries from the hardware twin
             * whatever VidMm writes (dropped, not refused). */
            int winsys = agxw_va_layout_range_is_user(&layout, va, size);
            int64_t g4 = -2, g64 = -2;
            if (size != 0u && ((va | size) & (P - 1u)) == 0u && size <= (UINT64_C(1) << 36) &&
                va < (UINT64_C(1) << 42) && size <= (UINT64_C(1) << 42) - va)
            {
                g4 = guard_skipped(va, size, 0x1000u);
                if (((va | size) & UINT64_C(0xffff)) == 0u)
                    g64 = guard_skipped(va, size, 0x10000u);
            }
            fprintf(out, "%s winsys=%d guard4=%" PRId64 " guard64=%" PRId64 "\n", id, winsys, g4,
                    g64);
        }
        else if (strcmp(kind, "pages") == 0)
            fprintf(out, "%s read3=%d read5=%d winsys_read=%d\n", id, read_v3(va, size, 1),
                    read_v5(va, size), read_v3(va, size, 0));
        else if (strcmp(kind, "dma") == 0)
        {
            uint64_t kread = 0;
            const int rc = dma_fetch(va, size, &kread);
            fprintf(out, "%s dma=%d kread=%" PRIu64 "\n", id, rc, kread);
        }
        else if (strcmp(kind, "cmd") == 0)
            fprintf(out, "%s cmd=%d\n", id,
                    translate_covers(NULL, va, size, AGXW_G17_GPU_READ) &&
                        translate_covers(NULL, va, size, AGXW_G17_GPU_WRITE));
        else if (strcmp(kind, "usc") == 0)
            fprintf(out, "%s usc=%d winsys_usc=%d\n", id, usc_ok(va, 1), usc_ok(va, 0));
        else
            fprintf(out, "%s na\n", id);
    }
    fclose(in);
    fclose(out);
    return 0;
}

/* ---- Structural checks ------------------------------------------------------------------- */

static int run_checks(const char *path)
{
    struct agxw_va_layout earlier;
    uint64_t base = 0, size = 0;

    report = fopen(path, "w");
    if (report == NULL)
        return 2;
    fprintf(report, "params vm_start=%" PRIx64 " vm_end=%" PRIx64 " vm_kernel_min_size=%" PRIx64
                    " private_start=%" PRIx64 " private_end=%" PRIx64 " driver_base=%" PRIx64 "\n",
            params.vm_start, params.vm_end, params.vm_kernel_min_size, j813->private_start,
            j813->private_end, j813->driver_base);
    check(layout.user_start == params.vm_start && layout.user_end == params.vm_end &&
              layout.internal_start == j813->private_start &&
              layout.internal_end == j813->private_end,
          "F5: the winsys layout from the published params is the KMD's window and driver range");
    check(agxw_va_layout_from_params(17u, UINT64_C(0x1000000000), params.vm_end,
                                     j813->private_end - j813->private_start, &earlier) == 0 &&
              earlier.internal_start == layout.internal_start &&
              earlier.internal_end == layout.internal_end,
          "F5: the earlier KMD's reply names the same driver range");
    check(j813->user_start == params.vm_start && j813->user_end == params.vm_end &&
              USER_END == j813->user_end && DRIVER_BASE == j813->driver_base &&
              USER_START == j813->user_start,
          "F1: profile, params and the job core agree on USER_START, USER_END, DRIVER_BASE");
    /* F9: the per-process reservation plus the guarded head is the driver range
     * (AppleAgxWddmProcess.c: VidMm's leaf covers 2^13 logical 4 KiB entries). */
    check(agxw_profile_driver_reservation(j813, LEAF_SPAN, &base, &size) == 0 &&
              base > j813->private_start && base - j813->private_start < LEAF_SPAN &&
              base + size == j813->private_end && (base & (LEAF_SPAN - 1u)) == 0u,
          "F9: reservation [base, private_end) is leaf aligned; the head below it is < one leaf");
    check(!(UINT64_C(0x100000000) < base + size && base < UINT64_C(0x100020000)),
          "F9: the reservation leaves the zero/scratch pages at 4 GiB to the client");
    /* F2: Honeykrisp's device-open binds. */
    check(agxw_va_layout_range_is_user(&layout, UINT64_C(0x100000000), UINT64_C(0x10000)) &&
              agxw_va_layout_range_is_user(&layout, UINT64_C(0x100010000), UINT64_C(0x10000)) &&
              read_v3(UINT64_C(0x100000000), UINT64_C(0x20000), 1) &&
              read_v3(UINT64_C(0x100000000), UINT64_C(0x20000), 0) &&
              guard_skipped(UINT64_C(0x100000000), UINT64_C(0x20000), 0x1000u) == 0,
          "F2: the zero and scratch pages at 4 GiB bind, read and reach the hardware twin");
    /* F14: the DMA harness is live: the triangle client's buffer (0x40_0000_0000) is fetched
     * through the KMD's entry point with its payload, and one at pb_block0 is refused by the
     * range check before a byte of it is read. */
    {
        uint64_t kread_client = 1, kread_kmd = 1;
        check(dma_fetch(UINT64_C(0x4000000000), 0x1000u, &kread_client) == AGXW_DMA_COPY_OK &&
                  kread_client == 0u &&
                  dma_fetch(KERNEL_START, 0x1000u, &kread_kmd) == AGXW_DMA_COPY_ERR_RANGE &&
                  kread_kmd == 0u,
              "F14: DMA fetch admits a client buffer and refuses pb_block0 by its range check");
    }
    fprintf(report, "RESULT %s %u/%u\n", failures ? "FAIL" : "PASS", checks - failures, checks);
    fclose(report);
    return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (setup() != 0)
    {
        fprintf(stderr, "setup: params or layout refused\n");
        return 2;
    }
    if (argc == 3 && strcmp(argv[1], "--checks") == 0)
        return run_checks(argv[2]);
    if (argc == 3)
        return run_cases(argv[1], argv[2]);
    fprintf(stderr, "usage: replay --checks OUT | replay CASES OUT\n");
    return 2;
}
