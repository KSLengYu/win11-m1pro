/* SPDX-License-Identifier: MIT */
/* Stage E section C: the actual AgxwUnifiedNoProducerRefuse (km/AppleAgxWddmUnified.c,
 * extracted by run-no-producer.py into gate.inc) and the actual
 * agxw_unified_np_classify (core/agxw_unified_noprod.c). Cases the main
 * full-start workflow lacks: every bound one byte short, NULL and empty
 * inputs read nothing (exact-size heap buffers under ASan) and are still
 * refused; each kind with its own counter and journal fields; the state clear
 * passes work on untouched; an out-of-range kind counts as "other" (built
 * with NP_STUB_CLASSIFY against np-stub-classify.c). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "agxw_agx3_boot.h"
#include "agxw_unified_admission.h"
#include "agxw_unified_noprod.h"
#include "agxw_profile.h"
#include "agxw_startmode.h"

typedef int32_t NTSTATUS, LONG;
typedef uint32_t ULONG, UINT;
typedef uint16_t USHORT;
typedef uint64_t ULONGLONG;
typedef uint8_t BOOLEAN, UCHAR;
typedef void VOID;
#define STATUS_SUCCESS ((NTSTATUS)0x00000000)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BB)
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
struct agxw_submit_private;
/* The counters are the last member and the model adapter is heap-allocated
 * at its exact size, so an index past the array is an ASan error. */
typedef struct adapter {
    int StartMode;
    BOOLEAN J813UnifiedResourcesReady;
    const struct agxw_hardware_profile *HardwareProfile;
    BOOLEAN J813NoGpuProducer;
    UCHAR J813NoGpuProducerReserved[3];
    LONG J813NoProducerRefused[AGXW_UNIFIED_NP_KINDS];
} AGXW_ADAPTER, *PAGXW_ADAPTER;
static LONG InterlockedIncrement(LONG *p) { return ++*p; }

static unsigned journal_count;
static USHORT journal_ddi, journal_reason;
static LONG journal_status;
static ULONG journal_where;
static ULONGLONG journal_detail;
static void AgxwG17RenderJournal(PAGXW_ADAPTER a, USHORT d, USHORT r, LONG s, ULONG w, ULONGLONG x)
{
    (void)a;
    journal_count++;
    journal_ddi = d;
    journal_reason = r;
    journal_status = s;
    journal_where = w;
    journal_detail = x;
}

#define __forceinline inline
#include "owner.inc" /* the actual AgxwIsUnifiedOwner (AppleAgxWddm.h) */
#include "gate.inc"

static const struct agxw_hardware_profile j813_profile = {.id = AGXW_PROFILE_J813};
static const struct agxw_hardware_profile g14_profile = {.id = AGXW_PROFILE_J813 + 1u};
/* The unified owner after a FULL start, or the old AURA8170 render-only path. */
static void owner(AGXW_ADAPTER *a, int unified)
{
    a->StartMode = unified ? AGXW_START_MODE_FULL : AGXW_START_MODE_G17_RENDER;
    a->J813UnifiedResourcesReady = unified ? 1 : 0;
    a->HardwareProfile = &j813_profile;
}

static unsigned checks, failures;
#define CHECK(c, s) do { checks++; if (c) printf("PASS %s\n", s); else { failures++; printf("FAIL %s\n", s); } } while (0)

static uint8_t *heap(const uint8_t *bytes, size_t n)
{
    uint8_t *p = malloc(n ? n : 1);
    if (n)
        memcpy(p, bytes, n);
    return p;
}

static LONG count(const AGXW_ADAPTER *a, unsigned k) { return a->J813NoProducerRefused[k]; }

#ifndef NP_STUB_CLASSIFY
static void kinds(AGXW_ADAPTER *a)
{
    uint8_t r8[8] = {0}, c8[8] = {1, 0}, o8[8] = {7, 0}, hi8[8] = {0, 1}, v6[32] = {0};
    uint8_t *render = heap(r8, 8), *compute = heap(c8, 8), *other = heap(o8, 8),
            *high = heap(hi8, 8), *priv;
    NTSTATUS g;
    unsigned before;

    v6[0] = 6; v6[28] = 1;
    priv = heap(v6, 32);
    before = journal_count;
    g = AgxwUnifiedNoProducerRefuse(a, render, 8u, NULL, 0u, 11u);
    CHECK(g == STATUS_NOT_SUPPORTED && count(a, AGXW_UNIFIED_NP_RENDER) == 1 &&
              journal_count == before + 1 && journal_ddi == AGXW_G17_DDI_SUBMIT &&
              journal_reason == AGXW_G17_REASON_NO_PRODUCER &&
              journal_status == AGXW_UNIFIED_NP_RENDER && (journal_where & ~AGXW_UNIFIED_NP_WHERE_STATE_SET) == AGXW_UNIFIED_NP_RENDER &&
              journal_detail == ((8ull << 32) | 11u),
          "render: refused, counted, journaled (status = kind, where = kind, detail = bytes<<32 | fence)");
    g = AgxwUnifiedNoProducerRefuse(a, compute, 8u, NULL, 0u, 12u);
    CHECK(g == STATUS_NOT_SUPPORTED && count(a, AGXW_UNIFIED_NP_COMPUTE) == 1 &&
              journal_status == AGXW_UNIFIED_NP_COMPUTE && (journal_where & ~AGXW_UNIFIED_NP_WHERE_STATE_SET) == AGXW_UNIFIED_NP_COMPUTE,
          "compute: refused with its own kind");
    g = AgxwUnifiedNoProducerRefuse(a, other, 8u, NULL, 0u, 13u);
    CHECK(g == STATUS_NOT_SUPPORTED && count(a, AGXW_UNIFIED_NP_OTHER) == 1 &&
              (journal_where & ~AGXW_UNIFIED_NP_WHERE_STATE_SET) == AGXW_UNIFIED_NP_OTHER,
          "unknown command type 7: refused as other");
    g = AgxwUnifiedNoProducerRefuse(a, high, 8u, NULL, 0u, 14u);
    CHECK(g == STATUS_NOT_SUPPORTED && count(a, AGXW_UNIFIED_NP_OTHER) == 2,
          "type 0x100 (render's low byte, wrong high byte): other, not render");
    g = AgxwUnifiedNoProducerRefuse(a, render, 8u, (const struct agxw_submit_private *)(const void *)priv,
                                 32u, 15u);
    CHECK(g == STATUS_NOT_SUPPORTED && count(a, AGXW_UNIFIED_NP_RENDER) == 2 &&
              count(a, AGXW_UNIFIED_NP_GPU_WRITE) == 1 &&
              (journal_where & ~AGXW_UNIFIED_NP_WHERE_STATE_SET) == (AGXW_UNIFIED_NP_RENDER | AGXW_UNIFIED_NP_WHERE_DECLARES_WRITES),
          "v6 render with one write range: render and GPU-write both counted, one journal line");
    g = AgxwUnifiedNoProducerRefuse(a, compute, 8u, (const struct agxw_submit_private *)(const void *)priv,
                                 32u, 16u);
    CHECK(g == STATUS_NOT_SUPPORTED && count(a, AGXW_UNIFIED_NP_COMPUTE) == 2 &&
              count(a, AGXW_UNIFIED_NP_GPU_WRITE) == 2,
          "v6 compute: compute and GPU-write counted");
    CHECK(journal_count == before + 6, "one journal line per refused submit");
    free(render); free(compute); free(other); free(high); free(priv);
}

static void bounds(AGXW_ADAPTER *a)
{
    uint8_t r8[8] = {0}, v6[32] = {0}, v5[32] = {0};
    uint8_t *seven = heap(r8, 7), *eight = heap(r8, 8), *zero = heap(r8, 0);
    uint8_t *p31, *p32, *pzero, *pv5;
    LONG other = count(a, AGXW_UNIFIED_NP_OTHER), writes = count(a, AGXW_UNIFIED_NP_GPU_WRITE);
    NTSTATUS g;

    g = AgxwUnifiedNoProducerRefuse(a, NULL, 8u, NULL, 0u, 21u);
    CHECK(g == STATUS_NOT_SUPPORTED && count(a, AGXW_UNIFIED_NP_OTHER) == other + 1,
          "NULL command with a length: refused as other, nothing read");
    g = AgxwUnifiedNoProducerRefuse(a, zero, 0u, NULL, 0u, 22u);
    CHECK(g == STATUS_NOT_SUPPORTED && count(a, AGXW_UNIFIED_NP_OTHER) == other + 2,
          "zero-length command: refused as other");
    g = AgxwUnifiedNoProducerRefuse(a, seven, 7u, NULL, 0u, 23u);
    CHECK(g == STATUS_NOT_SUPPORTED && count(a, AGXW_UNIFIED_NP_OTHER) == other + 3,
          "7-byte command (one short of the 8-byte header): refused as other, no read past 7");
    g = AgxwUnifiedNoProducerRefuse(a, eight, 8u, NULL, 0u, 24u);
    CHECK(g == STATUS_NOT_SUPPORTED && count(a, AGXW_UNIFIED_NP_RENDER) >= 1,
          "exactly 8 bytes: classified render, refused");
    v6[0] = 6; v6[28] = 1; v6[29] = 1; v6[30] = 1;
    p31 = heap(v6, 31);
    g = AgxwUnifiedNoProducerRefuse(a, eight, 8u, (const struct agxw_submit_private *)(const void *)p31,
                                 31u, 25u);
    CHECK(g == STATUS_NOT_SUPPORTED && count(a, AGXW_UNIFIED_NP_GPU_WRITE) == writes,
          "31-byte v6 private (one short of the count field): refused, no write declaration read");
    g = AgxwUnifiedNoProducerRefuse(a, eight, 8u, NULL, 32u, 26u);
    CHECK(g == STATUS_NOT_SUPPORTED && count(a, AGXW_UNIFIED_NP_GPU_WRITE) == writes,
          "NULL private with a length: refused, nothing read");
    pzero = heap(v6, 0);
    g = AgxwUnifiedNoProducerRefuse(a, eight, 8u, (const struct agxw_submit_private *)(const void *)pzero,
                                 0u, 27u);
    CHECK(g == STATUS_NOT_SUPPORTED && count(a, AGXW_UNIFIED_NP_GPU_WRITE) == writes,
          "zero-length private: refused, nothing read");
    p32 = heap(v6, 32);
    g = AgxwUnifiedNoProducerRefuse(a, eight, 8u, (const struct agxw_submit_private *)(const void *)p32,
                                 32u, 28u);
    CHECK(g == STATUS_NOT_SUPPORTED && count(a, AGXW_UNIFIED_NP_GPU_WRITE) == writes + 1,
          "exactly 32 bytes, v6, non-zero count: a write declaration");
    memset(p32 + 28, 0, 4);
    g = AgxwUnifiedNoProducerRefuse(a, eight, 8u, (const struct agxw_submit_private *)(const void *)p32,
                                 32u, 29u);
    CHECK(g == STATUS_NOT_SUPPORTED && count(a, AGXW_UNIFIED_NP_GPU_WRITE) == writes + 1,
          "v6 with zero write ranges: refused, no write declaration");
    v5[0] = 5; v5[28] = 1;
    pv5 = heap(v5, 32);
    g = AgxwUnifiedNoProducerRefuse(a, eight, 8u, (const struct agxw_submit_private *)(const void *)pv5,
                                 32u, 30u);
    CHECK(g == STATUS_NOT_SUPPORTED && count(a, AGXW_UNIFIED_NP_GPU_WRITE) == writes + 1,
          "version 5 with a value at offset 28: refused, not a v6 declaration");
    free(seven); free(eight); free(zero); free(p31); free(p32); free(pzero); free(pv5);
}

static void short_inputs(AGXW_ADAPTER *a)
{
    uint8_t r8[8] = {0}, v6[32];
    LONG other = count(a, AGXW_UNIFIED_NP_OTHER), writes = count(a, AGXW_UNIFIED_NP_GPU_WRITE);
    unsigned refused = 0;
    NTSTATUS g;

    for (uint32_t n = 1; n <= 7; n++) {
        uint8_t *cmd = heap(r8, n);
        refused += AgxwUnifiedNoProducerRefuse(a, cmd, n, NULL, 0u, 100u + n) == STATUS_NOT_SUPPORTED;
        free(cmd);
    }
    CHECK(refused == 7 && count(a, AGXW_UNIFIED_NP_OTHER) == other + 7,
          "commands of 1..7 bytes (type 0 = render if read): each refused as other, nothing read past n");
    memset(v6, 0x5a, sizeof(v6));
    v6[0] = 6; v6[1] = v6[2] = v6[3] = 0;
    refused = 0;
    for (uint32_t n = 4; n <= 31; n++) {
        uint8_t *priv = heap(v6, n);
        refused += AgxwUnifiedNoProducerRefuse(a, r8, 8u, (const struct agxw_submit_private *)(const void *)priv,
                                            n, 200u + n) == STATUS_NOT_SUPPORTED;
        free(priv);
    }
    CHECK(refused == 28 && count(a, AGXW_UNIFIED_NP_GPU_WRITE) == writes,
          "private blocks of 4..31 bytes claiming version 6 (non-zero where offset 28 would sit): refused, no write declaration, nothing read past n");
    g = AgxwUnifiedNoProducerRefuse(a, r8, 8u, NULL, 4u, 300u);
    refused = g == STATUS_NOT_SUPPORTED;
    g = AgxwUnifiedNoProducerRefuse(a, r8, 8u, NULL, 64u, 301u);
    refused += g == STATUS_NOT_SUPPORTED;
    CHECK(refused == 2 && count(a, AGXW_UNIFIED_NP_GPU_WRITE) == writes,
          "Private NULL with PrivateBytes 4 and 64: refused, nothing read");
}

static void fail_safe(AGXW_ADAPTER *a)
{
    uint8_t r8[8] = {0}, c8[8] = {1, 0}, v6[32] = {0};
    LONG snapshot[AGXW_UNIFIED_NP_KINDS];
    unsigned before;
    NTSTATUS g1, g2, g3, g4;

    v6[0] = 6; v6[28] = 1;
    /* The unified owner with the state never recorded (the zeroed default). */
    owner(a, 1);
    a->J813NoGpuProducer = 0;
    memcpy(snapshot, a->J813NoProducerRefused, sizeof(snapshot));
    before = journal_count;
    g1 = AgxwUnifiedNoProducerRefuse(a, r8, 8u, NULL, 0u, 51u);
    CHECK(g1 == STATUS_NOT_SUPPORTED && journal_count == before + 1 &&
              count(a, AGXW_UNIFIED_NP_RENDER) == snapshot[AGXW_UNIFIED_NP_RENDER] + 1 &&
              (journal_where & AGXW_UNIFIED_NP_WHERE_STATE_SET) == 0u,
          "fail safe: the unified owner with J813NoGpuProducer FALSE still refuses (journal: state not recorded)");
    a->J813NoGpuProducer = 1;
    g1 = AgxwUnifiedNoProducerRefuse(a, c8, 8u, NULL, 0u, 52u);
    CHECK(g1 == STATUS_NOT_SUPPORTED && (journal_where & AGXW_UNIFIED_NP_WHERE_STATE_SET) != 0u,
          "the unified owner with the state recorded refuses; the journal says it was recorded");
    /* The old AURA8170 render-only path served by the same binary: unchanged. */
    owner(a, 0);
    memcpy(snapshot, a->J813NoProducerRefused, sizeof(snapshot));
    before = journal_count;
    for (int flag = 0; flag <= 1; flag++) {
        a->J813NoGpuProducer = (BOOLEAN)flag;
        g1 = AgxwUnifiedNoProducerRefuse(a, r8, 8u, NULL, 0u, 61u);
        g2 = AgxwUnifiedNoProducerRefuse(a, c8, 8u, NULL, 0u, 62u);
        g3 = AgxwUnifiedNoProducerRefuse(a, r8, 8u, (const struct agxw_submit_private *)(const void *)v6, 32u, 63u);
        g4 = AgxwUnifiedNoProducerRefuse(a, NULL, 0u, NULL, 0u, 64u);
        CHECK(g1 == STATUS_SUCCESS && g2 == STATUS_SUCCESS && g3 == STATUS_SUCCESS && g4 == STATUS_SUCCESS &&
                  journal_count == before && !memcmp(snapshot, a->J813NoProducerRefused, sizeof(snapshot)),
              flag ? "render-only adapter: unchanged even with the flag set (the flag never decides)"
                   : "render-only adapter (old AURA8170 path): every kind passes on, nothing counted or journaled");
    }
    /* FULL start mode but not (yet) the unified owner, and a foreign profile. */
    owner(a, 1);
    a->J813UnifiedResourcesReady = 0;
    g1 = AgxwUnifiedNoProducerRefuse(a, r8, 8u, NULL, 0u, 71u);
    owner(a, 1);
    a->HardwareProfile = &g14_profile;
    g2 = AgxwUnifiedNoProducerRefuse(a, r8, 8u, NULL, 0u, 72u);
    CHECK(g1 == STATUS_SUCCESS && g2 == STATUS_SUCCESS,
          "the owner test is the driver's own predicate: resources not admitted or a non-J813 profile is not the owner");
    owner(a, 1);
    a->J813NoGpuProducer = 1;
}
#endif

int main(void)
{
    AGXW_ADAPTER *a = calloc(1, sizeof(*a));

    owner(a, 1);
    a->J813NoGpuProducer = 1;
#ifdef NP_STUB_CLASSIFY
    {
        uint8_t r8[8] = {0};
        NTSTATUS g = AgxwUnifiedNoProducerRefuse(a, r8, 8u, NULL, 0u, 41u);
        CHECK(g == STATUS_NOT_SUPPORTED && a->J813NoProducerRefused[AGXW_UNIFIED_NP_OTHER] == 1 &&
                  (journal_where & ~AGXW_UNIFIED_NP_WHERE_STATE_SET) == AGXW_UNIFIED_NP_OTHER,
              "classifier kind 7: clamped to other, refused (ASan: no write past the array)");
        g = AgxwUnifiedNoProducerRefuse(a, r8, 8u, NULL, 0u, 42u);
        CHECK(g == STATUS_NOT_SUPPORTED && a->J813NoProducerRefused[AGXW_UNIFIED_NP_OTHER] == 2,
              "classifier kind 0xffffffff: clamped to other");
    }
#else
    kinds(a);
    bounds(a);
    short_inputs(a);
    fail_safe(a);
    CHECK(agxw_unified_np_gate_version() == AGXW_UNIFIED_NP_GATE_VERSION &&
              AGXW_UNIFIED_NP_GATE_VERSION == 0x4e503031u,
          "agxw_unified_np_gate_version() = 'NP01' for the admission to record");
#endif
    free(a);
    printf("{\"result\":\"%s\",\"checks\":%u,\"failures\":%u}\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
