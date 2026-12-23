/* SPDX-License-Identifier: MIT */
/* Stage E, blocker 1 (FULL-NO-PRODUCER-FAILURES.md FP9-FP13): a CPU-written
 * standard primary through Present, the snapshot copy, a v3 Map/flip in the
 * DCP model, D590 retire and snapshot reuse, for four presents with a delayed
 * predecessor D590, plus STANDARD-PRIMARY-FAILURES.md items 5, 9, 10 and 13.
 * KMD side: the actual pool, CDD present (AgxwStandardCddLocked), immutable
 * snapshot acquire and display-reference release, extracted into actual.h
 * exactly as run-standard.py does; Windows PFNs and maps modeled.
 * DCP side: scanout-model.c, the actual J813 session and scanout cores on the
 * AppleDisplay simulated DCP, which checks that every external surface page is
 * the registered physical page and holds the registered bytes. The glue
 * between them (the flip worker's map/present/unmap calls) is modeled here.
 * That glue maps per present, which the driver never does: it does not
 * exercise the real flip worker or its surface cache (see
 * SNAPSHOT-FLIP-FAILURES.md, evidence correction). */
#include <stdint.h>
static uint64_t interrupt_time; /* KeQueryInterruptTime, 100 ns */
static uint64_t KeQueryInterruptTime(void) { return interrupt_time; }
#include "actual.h"
#include "scanout-model.h"
static unsigned checks;
#define CHECK(c, s)                                                                                \
    do                                                                                             \
    {                                                                                              \
        if (!(c))                                                                                  \
        {                                                                                          \
            fprintf(stderr, "FAIL %s\n", s);                                                       \
            exit(1);                                                                               \
        }                                                                                          \
        printf("PASS %s\n", s);                                                                    \
        checks++;                                                                                  \
    } while (0)
#define PAGES 1040u
static ALLOC make(bool primary, unsigned id)
{
    ALLOC a = {0};
    a.Adapter = &adapter;
    a.Width = 2560;
    a.Height = 1664;
    a.Format = D3DDDIFMT_A8R8G8B8;
    a.Plan.flags = AGXW_ALLOC_SHAREABLE | (primary ? AGXW_ALLOC_PRIMARY : AGXW_ALLOC_WRITEBACK);
    a.Plan.cpu_visible = a.Plan.shareable = 1;
    a.Plan.primary = primary;
    a.Plan.cached = !primary;
    a.Plan.allocation_size = 17039360;
    a.ShadowPageCount = PAGES;
    a.source_base = 0x80000000ull + (uint64_t)id * 0x4000000;
    a.mapped = true;
    a.source_bytes = calloc(1, a.Plan.allocation_size);
    assert(a.source_bytes);
    return a;
}
static void bind(ALLOC *a)
{
    for (SIZE_T i = 0; i < a->ShadowPageCount; i++)
    {
        PAGXW_ALLOCATION_FALLBACK_RECORD r = &a->FallbackRecords[i];
        r->State = 2;
        r->Page.bound = 1;
        r->Page.source_count = 4;
        r->Alias.CacheType = MmWriteCombined;
        r->Alias.Mdl->cpu = a->source_bytes + i * 16384;
        for (int j = 0; j < 4; j++)
        {
            r->Page.source_pa[j] = a->source_base + i * 16384 + j * 4096;
            r->Alias.Mdl->pfns[j] = r->Page.source_pa[j] / 4096;
        }
        r->Lookup.Allocation = a;
        r->Lookup.Record = r;
        r->Lookup.PageIndex = i;
        r->Lookup.Generation = i + 1;
        r->Lookup.PhysicalAddress = r->Backing.PhysicalPages[0];
    }
}
/* The simulated DCP's byte pattern (AppleDisplayDirectSessionCoreTests.c). */
static uint32_t ext_word(uint32_t seed, uint32_t page, uint32_t word)
{
    return seed ^ (page * 0x01010101u) ^ (word * 0x9e3779b9u);
}
static void paint(ALLOC *s, uint32_t seed)
{
    for (uint32_t page = 0; page < PAGES; page++)
        for (uint32_t w = 0; w < 16384u / 4u; w++)
            ((uint32_t *)(void *)(s->source_bytes + (size_t)page * 16384u))[w] = ext_word(seed, page, w);
}
static AGXW_STANDARD_SNAPSHOT *snap_of(AGXW_DISPLAY_PHYSICAL_REFERENCE *r)
{
    return (AGXW_STANDARD_SNAPSHOT *)r[0].Record;
}
static int slot_of(AGXW_DISPLAY_PHYSICAL_REFERENCE *r)
{
    AGXW_G17_PRIMARY_POOL *p = adapter.G17PrimaryPool;
    return snap_of(r) == &p->Snapshots[0] ? 0 : snap_of(r) == &p->Snapshots[1] ? 1 : -1;
}
/* The snapshot's physical pages, each the pool page it names, and their host view. */
static int pages_of(AGXW_DISPLAY_PHYSICAL_REFERENCE *r, uint64_t *pa, uint8_t **host)
{
    AGXW_G17_PRIMARY_POOL *p = adapter.G17PrimaryPool;
    AGXW_STANDARD_SNAPSHOT *s = snap_of(r);
    for (uint32_t i = 0; i < PAGES; i++)
    {
        pa[i] = r[i].PhysicalAddress;
        host[i] = (uint8_t *)p->Cpu[s->First + i];
        if (pa[i] != p->Physical[s->First + i] || r[i].Record != s)
            return 0;
    }
    return 1;
}
static unsigned char snapshot_byte(AGXW_DISPLAY_PHYSICAL_REFERENCE *r, SIZE_T i)
{
    AGXW_G17_PRIMARY_POOL *p = adapter.G17PrimaryPool;
    return ((unsigned char *)p->Cpu[snap_of(r)->First + i / 16384])[i % 16384];
}
static void release(AGXW_DISPLAY_PHYSICAL_REFERENCE *r, SIZE_T n)
{
    AgxwDereferenceDisplayPhysicalPagesLocked(&adapter, r, n);
}

/* 0.20.3.0 origin counter: the account call with the origin arguments once M has them (run-standard-scanout.py
 * defines AGXW_ORIGIN_ACCOUNT); the copy-record checks below are the same either way. */
#ifdef AGXW_ORIGIN_ACCOUNT
static struct agxw_unified_refill_origin_v1 origin_rec;
#define ACCOUNT(held, copied, wait, copy, bytes, rec) \
    AgxwStandardSnapshotAccount(&adapter, held, copied, FALSE, wait, copy, bytes, rec, &origin_rec)
#else
#define ACCOUNT(held, copied, wait, copy, bytes, rec) \
    AgxwStandardSnapshotAccount(&adapter, held, copied, wait, copy, bytes, rec)
#endif
static ALLOC a, a2, shadow;
static RECT rect = {0, 0, 2560, 1664};
static uint64_t pa[PAGES];
static uint8_t *host[PAGES];

/* Reviewer part 37 item 1: every snapshot acquire goes through here, so the case knows how many copies were made
 * with the whole-frame map (whole_refuse clear) and how many with it forced NULL. */
static unsigned whole_copies, forced_copies;
static NTSTATUS acquire(ALLOC *x, AGXW_DISPLAY_PHYSICAL_REFERENCE *r, SIZE_T *n)
{
    NTSTATUS st = AgxwStandardSnapshotAcquireLocked(&adapter, x, x->Plan.allocation_size, r, PAGES, n);
    if (st == 0) {
        if (whole_refuse) forced_copies++;
        else whole_copies++;
    }
    return st;
}
/* Present: the CPU-written shadow is copied into the standard primary (the
 * CDD present), then one immutable snapshot of the primary is taken. */
static int present_copy(uint32_t seed, AGXW_DISPLAY_PHYSICAL_REFERENCE *r)
{
    AGXW_DISPLAY_ALLOCATION_VIEW view = {0};
    SIZE_T n = 0;
    paint(&shadow, seed);
    if (AgxwStandardCddLocked(&adapter, &shadow, &a, &rect, 1, &rect, &rect, 0, false, &view) != 0 ||
        view.Allocation != &a)
        return -1;
    a.DisplayReferenceCount--;
    return acquire(&a, r, &n) == 0 && n == PAGES ? 0 : 1;
}
/* The flip worker's share, modeled: register the snapshot with the DCP model,
 * map it through the actual scanout core (v3) and present it. */
static int flip(AGXW_DISPLAY_PHYSICAL_REFERENCE *r, uint32_t seed, uint32_t delay_us, uint64_t *token,
                uint32_t *id)
{
    int slot = slot_of(r);
    if (slot < 0 || !pages_of(r, pa, host) || sm_register(slot, pa, host, PAGES, seed) != 0 ||
        sm_map(slot, token) != 0)
        return -1;
    return sm_present(*token, delay_us, id);
}
static int completed(uint32_t want)
{
    uint32_t id = 0, status = 99;
    return sm_event(&id, &status) && id == want && status == 0u;
}

int main(void)
{
    AGXW_DISPLAY_PHYSICAL_REFERENCE *r1 = calloc(PAGES, sizeof(*r1)), *r2 = calloc(PAGES, sizeof(*r2)),
                                    *r3 = calloc(PAGES, sizeof(*r3)), *r4 = calloc(PAGES, sizeof(*r4)),
                                    *r5 = calloc(PAGES, sizeof(*r5)), stale;
    uint64_t t1 = 0, t2 = 0, t3 = 0, t4 = 0, t5 = 0;
    uint32_t id1 = 0, id2 = 0, id3 = 0, id4 = 0, id5 = 0, retired = 9;
    LONG refs;
    SIZE_T n = 0;
    AGXW_STANDARD_SNAPSHOT *held3;

    adapter.G17PrimaryWriteContract = true;
    cpu_boot.running = true;
    cpu_state.Boot = &cpu_boot;
    CHECK(AgxwG17InitializePrimaryPool(&adapter) == 0, "actual bounded NC pool initialized before publication");
    a = make(true, 1);
    shadow = make(false, 4);
    CHECK(AgxwG17StandardPrimaryPlanValid(&a.Plan) &&
              AgxwMemoryFallbackRecordsProvision(&adapter, PAGES, &a, false, true, 1, &a.FallbackRecords) == 0 &&
              AgxwStandardSnapshotsReserve(&adapter, PAGES) == 0,
          "standard CPU-visible primary provisioned; two adapter snapshots reserved");
    bind(&a);
    a2 = make(true, 2);
    CHECK(AgxwMemoryFallbackRecordsProvision(&adapter, PAGES, &a2, false, true, 1, &a2.FallbackRecords) == 0,
          "a second standard primary for the poison case");
    bind(&a2);
    locked = 1;
    CHECK(sm_start() == 0 && sm_pages_per_surface() == PAGES,
          "DCP model: actual session and scanout cores up, external owner on the POST surface");

    /* Present 1: snapshot -> v3 map -> swap -> exact D590. Reviewer part 37 item 1: its whole-frame map is forced
     * NULL (both pieces), so this copy goes by spans and is counted in the persisted record below. */
    whole_refuse = 1;
    CHECK(present_copy(0x51000001u, r1) == 0 && slot_of(r1) >= 0,
          "present 1: CPU-written frame copied into the primary and into an immutable snapshot");
    whole_refuse = 0;
    CHECK(flip(r1, 0x51000001u, 0, &t1, &id1) == 0 && id1 != 0,
          "present 1: the snapshot's own pages mapped (v3) and presented");
    sm_serve(20000);
    CHECK(completed(id1) && sm_current() == t1,
          "present 1: exact D590 completes it; the DCP scanned exactly the snapshot pages and bytes");

    /* Present 2 with a late D590 (5 s): the predecessor stays held. */
    CHECK(present_copy(0x51000002u, r2) == 0 && slot_of(r2) == 1 - slot_of(r1),
          "present 2: the other immutable snapshot");
    CHECK(flip(r2, 0x51000002u, 5000000u, &t2, &id2) == 0 && id2 != 0, "present 2: mapped and presented");
    sm_serve(1000000);
    CHECK(!completed(id2) && sm_pending() && sm_current() == t1 &&
              sm_retired(t1, &retired) == 0 && retired == 0 && sm_unmap(t1) != 0,
          "late D590 (1 s of 5 s): frame 1 held, the current surface does not advance, nothing released by time");
    /* Item 9: both snapshots held -> a third present is refused, held pixels intact. */
    CHECK(present_copy(0x51000003u, r3) == 1 && snapshot_byte(r1, 17039359) == (unsigned char)(ext_word(0x51000001u, 1039, 4095) >> 24) &&
              snapshot_byte(r1, 0) == (unsigned char)ext_word(0x51000001u, 0, 0),
          "item 9: two held frames refuse a third snapshot without touching held pixels");
    sm_serve(5000000);
    CHECK(completed(id2) && sm_current() == t2 && sm_retired(t1, &retired) == 0 && retired == 1,
          "the late D590 arrives: frame 2 current, frame 1 retired by that exact D590 only");
    stale = r1[0];
    CHECK(sm_unmap(t1) == 0, "frame 1 unmapped (range invalidates) after its retirement");
    refs = a.DisplayReferenceCount;
    release(r1, PAGES);
    CHECK(a.DisplayReferenceCount == refs - 1, "predecessor release returns only its own owner lease");

    /* Present 3 reuses frame 1's retired snapshot slot. */
    CHECK(present_copy(0x51000003u, r3) == 0 && snap_of(r3) == (AGXW_STANDARD_SNAPSHOT *)stale.Record,
          "present 3: reuses the retired snapshot slot");
    refs = snap_of(r3)->References;
    release(&stale, 1);
    CHECK(stale.Retained && snap_of(r3)->References == refs,
          "item 10: a stale release of the old generation cannot decrement the recycled slot");
    CHECK(flip(r3, 0x51000003u, 0, &t3, &id3) == 0, "present 3: mapped and presented on the recycled pages");
    sm_serve(20000);
    CHECK(completed(id3) && sm_current() == t3 && sm_retired(t2, &retired) == 0 && retired == 1 &&
              sm_unmap(t2) == 0,
          "present 3: exact D590; frame 2 retired and unmapped");
    release(r2, PAGES);

    /* Present 4 reuses frame 2's slot. */
    CHECK(present_copy(0x51000004u, r4) == 0 && slot_of(r4) == 1 - slot_of(r3),
          "present 4: reuses frame 2's retired snapshot slot");
    CHECK(flip(r4, 0x51000004u, 0, &t4, &id4) == 0, "present 4: mapped and presented");
    sm_serve(20000);
    CHECK(completed(id4) && sm_current() == t4 && sm_retired(t3, &retired) == 0 && retired == 1 &&
              sm_unmap(t3) == 0,
          "present 4: exact D590; frame 3 retired and unmapped");
    held3 = snap_of(r3);
    release(r3, PAGES);

    /* Item 5: an all-zero frame overwrites the previous nonzero image exactly. */
    memset(shadow.source_bytes, 0, shadow.Plan.allocation_size);
    {
        AGXW_DISPLAY_ALLOCATION_VIEW view = {0};
        CHECK(AgxwStandardCddLocked(&adapter, &shadow, &a, &rect, 1, &rect, &rect, 0, false, &view) == 0 &&
                  view.Allocation == &a,
              "item 5: all-zero CPU frame copied into the primary");
        a.DisplayReferenceCount--;
    }
    CHECK(acquire(&a, r5, &n) == 0 &&
              snap_of(r5) == held3,
          "item 5: the zero frame takes the slot that held frame 3's nonzero bytes");
    CHECK(snapshot_byte(r5, 0) == 0 && snapshot_byte(r5, 8191) == 0 && snapshot_byte(r5, 17039359) == 0,
          "item 5: the zero frame replaces the old nonzero snapshot bytes");
    CHECK(snapshot_byte(r4, 17039359) == (unsigned char)(ext_word(0x51000004u, 1039, 4095) >> 24),
          "item 5: the displayed frame 4 is untouched");
    release(r5, PAGES);

    /* Item 13: a failed partial copy cannot become a DCP snapshot (a free
     * slot exists, so only the poison can refuse it). */
    fail_copy = 1;
    {
        AGXW_DISPLAY_ALLOCATION_VIEW view = {0};
        paint(&shadow, 0x51000005u);
        CHECK(AgxwStandardCddLocked(&adapter, &shadow, &a2, &rect, 1, &rect, &rect, 0, false, &view) != 0 &&
                  a2.PrimaryCpuWriteFailed && !a2.PrimaryCpuWriteActive,
              "item 13: a partial CPU copy poisons that primary");
    }
    fail_copy = 0;
    CHECK(acquire(&a2, r5, &n) != 0 &&
              sm_current() == t4,
          "item 13: poisoned content is never snapshotted although a slot is free; the DCP keeps frame 4");

    /* A D590 that never comes: the next present of the valid primary gets no
     * completion; nothing is released by time. */
    CHECK(present_copy(0x51000006u, r5) == 0 && flip(r5, 0x51000006u, 0xffffffffu, &t5, &id5) == 0,
          "present 6: mapped and presented, its D590 never delivered");
    sm_serve(2000000);
    CHECK(!completed(id5) && sm_pending() && sm_current() == t4 && sm_retired(t4, &retired) == 0 &&
              retired == 0 && sm_unmap(t4) != 0,
          "D590 never (2 s observed): the current frame holds, nothing is retired or unmapped by time");
    CHECK(sm_finish() == 0, "DCP model: every scanned page and byte matched, no whole-stream SID0 flush, iBoot untouched");
    /* Fix (b) visibility (SF17): the actual AgxwStandardSnapshotAccount, as
     * AgxwDisplayRefillSnapshotSlot calls it once per present attempt. */
    {
        struct agxw_unified_snapshot_copy_v1 rec;
        AGXW_G17_PRIMARY_POOL *p = adapter.G17PrimaryPool;
        int held_lock = locked;
        locked = 0; /* the flip worker calls it with no lock held; it takes DeviceLock */
        memset(&p->CopyRecord, 0, sizeof(p->CopyRecord));
        p->CopyFlushedAt100ns = 0;
        interrupt_time = 1000u;
        memset(&rec, 0, sizeof(rec));
        CHECK(ACCOUNT(FALSE, TRUE, 30u, 4000u, 17039360u, &rec) &&
                  rec.magic == AGXW_UNIFIED_SNAPSHOT_COPY_MAGIC && rec.bytes == 80u && rec.copies == 1u &&
                  rec.flushes == 1u && rec.copy_total_us == 4000u && rec.lock_wait_total_us == 30u &&
                  rec.copy_bytes == 17039360u,
              "copy record: the first refill is counted and flushed at once");
        interrupt_time += 1000000u; /* 0.1 s */
        CHECK(!ACCOUNT(FALSE, TRUE, 10u, 5000u, 17039360u, &rec) &&
                  p->CopyRecord.copies == 2u && p->CopyRecord.copy_max_us == 5000u &&
                  p->CopyRecord.lock_wait_max_us == 30u && p->CopyRecord.copy_total_us == 9000u,
              "copy record: a refill 0.1 s later advances the counts without a flush");
        interrupt_time += 10000000u; /* 1 s */
        CHECK(ACCOUNT(TRUE, FALSE, 0u, 0u, 0u, &rec) && rec.held == 1u &&
                  rec.copies == 2u && rec.flushes == 2u && rec.lock_waits == 2u,
              "copy record: a held present a second later is counted as held and flushes both refills");
        interrupt_time += 10000000u;
        CHECK(ACCOUNT(FALSE, FALSE, 7u, 0u, 17039360u, &rec) &&
                  rec.failures == 1u && rec.copies == 2u && rec.lock_waits == 3u && rec.lock_wait_total_us == 47u,
              "copy record: a failed refill counts its lock wait and a failure, not a copy");
        printf("RECORD ");
        for (size_t i = 0; i < sizeof(rec); i++)
            printf("%02x", ((const unsigned char *)&rec)[i]);
        printf("\n");
#ifdef AGXW_ORIGIN_ACCOUNT
        /* Reviewer part 37 item 1 (written before its code): the whole-frame map's counts in the persisted record,
         * AgxwRefillOriginV1 as the last flush above filled it. */
        printf("RECORD-ORIGIN ");
        for (size_t i = 0; i < sizeof(origin_rec); i++)
            printf("%02x", ((const unsigned char *)&origin_rec)[i]);
        printf("\n");
        CHECK(forced_copies == 1u && origin_rec.whole_map_fallbacks == 2u,
              "part 37 item 1: a forced NULL whole-frame map (present 1, both pieces) shows in the persisted record: whole_map_fallbacks == 2");
        CHECK(whole_copies > 0u && origin_rec.whole_map_copies == whole_copies,
              "part 37 item 1: the persisted record counts every other snapshot copy as mapped whole (whole_map_copies)");
#endif
        locked = held_lock;
    }
    /* Ruling 10 (M4): the actual AgxwG17RenderTimeout (reset, then restart) on the live
     * unified owner, then the actual poll service step several times, then the actual
     * readiness predicate and CDD present that the display and paging paths require. */
    {
        AGXW_G17R_STATE *s = &cpu_state;
        AGXW_DISPLAY_ALLOCATION_VIEW view = {0};
        tdr_records = tdr_poll_arms = tdr_cpu_stop_all = 0;
        model_unified_owner = 1;
        s->Lost = s->TimeoutPending = 0;
        s->IdleServiceMs = 0;
        CHECK(AgxwG17RenderTimeout(&adapter, FALSE) == STATUS_SUCCESS &&
                  AgxwG17RenderTimeout(&adapter, TRUE) == STATUS_SUCCESS && tdr_records == 2 &&
                  tdr_poll_arms == 0 && !s->TimeoutPending && !s->Lost,
              "ruling 10: reset and restart on the unified owner are recorded; nothing pending, nothing lost, no poll armed");
        for (int i = 0; i < 5; i++)
            AgxwG17rServiceLocked(s);
        CHECK(tdr_cpu_stop_all == 0 && !cpu_boot.faulted && !s->Lost,
              "ruling 10: five poll services after the timeout never reach cpu_stop_all; the session is not lost");
        CHECK(AgxwG17RenderCpuAccessReadyLocked(&adapter),
              "ruling 10: CPU access readiness stays TRUE (the CDD blt, the refill, primary paging transfers and the unified stop's stage 0 gate on it)");
        paint(&shadow, 0x53000001u);
        CHECK(AgxwStandardCddLocked(&adapter, &shadow, &a, &rect, 1, &rect, &rect, 0, false, &view) == 0 &&
                  view.Allocation == &a,
              "ruling 10: a CDD present into the standard primary proceeds after the timeout");
        a.DisplayReferenceCount--;
        /* Contrast: the render-only route keeps today's behaviour. */
        model_unified_owner = 0;
        tdr_poll_arms = 0;
        CHECK(AgxwG17RenderTimeout(&adapter, FALSE) == STATUS_SUCCESS && s->TimeoutPending && tdr_poll_arms == 1,
              "contrast: a render-only adapter's reset still sets TimeoutPending and arms the poll");
        AgxwG17rServiceLocked(s);
        CHECK(tdr_cpu_stop_all == 1 && s->Lost && !AgxwG17RenderCpuAccessReadyLocked(&adapter),
              "contrast: its next poll service faults the session (cpu_stop_all) and readiness goes FALSE, as today");
        model_unified_owner = 1;
        s->Lost = s->TimeoutPending = 0;
        cpu_boot.faulted = 0;
    }
    printf("WORKFLOW PASS checks=%u hardware=false\n", checks);
    return 0;
}
