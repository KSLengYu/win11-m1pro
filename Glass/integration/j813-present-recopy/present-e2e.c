/* SPDX-License-Identifier: MIT */
/* Present-recopy acceptance cases, appended to kmd-tu.c after the actual
 * display bodies. Presents enter only through the real per-blt trigger
 * (AgxwDisplayQueueFlipForBlt -> service DPC -> AgxwQueueDisplayFlipWorker ->
 * work item) and complete only through the DCP model's D590 delivered to the
 * callback the real AgxwStartDisplayFlip registered. One case per run;
 * "PASS"/"FAIL" lines and a final JSON line. */
static unsigned checks, failures;
#define CHECK(c, s) do { checks++; if (c) printf("PASS %s\n", s); else { failures++; printf("FAIL %s\n", s); } } while (0)

static AGXW_ADAPTER *A;
static struct agxw_hardware_profile prof;
static const PHYSICAL_ADDRESS PRIMARY = {.QuadPart = 0x40000};

static MODEL_ALLOC *new_primary(void)
{
    MODEL_ALLOC *a = calloc(1, sizeof(*a));
    a->size = (SIZE_T)MS.pages * MS.page_bytes;
    a->bytes = calloc(1, a->size);
    return a;
}

static int setup(void)
{
    model_slots_init();
    if (dm_start() != 0)
        return -1;
    A = calloc(1, sizeof(*A));
    prof.id = AGXW_PROFILE_J813;
    A->HardwareProfile = &prof;
    A->StartMode = AGXW_START_MODE_FULL;
    A->J813UnifiedResourcesReady = !model_non_unified;
    A->Display.DcpTakeoverActive = TRUE; /* the J813 path ignores it; the other owners' flip start needs it */
    A->Display.ActiveRefreshMilliHz = 60000u;
    A->Display.ActiveRefreshHz = 60u;
    A->Display.ActiveVsyncPeriod100ns = 166667u;
    A->Display.FrameBuffer.width = MS.width;
    A->Display.FrameBuffer.height = MS.height;
    A->Display.FrameBuffer.stride = MS.stride;
    A->DxgkInterfaceSize = (ULONG)sizeof(A->DxgkInterface);
    A->Started = TRUE; /* StartDevice has completed when dxgkrnl enables vsync */
    A->DxgkInterface.DxgkCbNotifyInterrupt = ModelNotifyInterrupt;
    A->DxgkInterface.DxgkCbQueueDpc = ModelQueueDpc;
    A->DxgkInterface.DxgkCbSynchronizeExecution = ModelSynchronize;
    /* The primary pool object the fix's copy record lives in (zeroed, as the
     * real pool header starts); the slots' pages themselves are the model's. */
    A->G17PrimaryPool = calloc(1, 1u << 20);
    M.present_delay_us = 16000;
    AgxwInitializeDisplayFlip(A);
    NTSTATUS st = AgxwStartDisplayFlip(A);
    A->DisplayStarted = NT_SUCCESS(st); /* the display start publishes this after the flip start */
    return st;
}

/* The CPU writes frame `seed` into the primary, then the blt completes and
 * queues the same-allocation flip, exactly as DWM on WARP does. */
static NTSTATUS blt_at(MODEL_ALLOC *a, uint32_t seed, PHYSICAL_ADDRESS address)
{
    dm_fill(a->bytes, MS.pages, seed);
    a->seed = seed;
    M.present_seed = seed;
    NTSTATUS st = AgxwDisplayQueueFlipForBlt(A, a, address);
    model_pump();
    return st;
}
static NTSTATUS blt(MODEL_ALLOC *a, uint32_t seed) { return blt_at(a, seed, PRIMARY); }

/* Let `us` of DCP time pass, deliver the D590s, run the worker they wake. */
static void settle(uint32_t us)
{
    /* In 1 ms steps: DCP time, D590 delivery, workers, and the vsync timer. */
    for (uint32_t done = 0; done < us;) {
        uint32_t step = us - done < 1000u ? us - done : 1000u;
        M.qpc += (LONG64)step * 10;
        dm_serve(step);
        model_deliver();
        model_pump();
        model_tick();
        done += step;
    }
}

static int shown(uint32_t seed)
{
    int k = model_current_slot();
    unsigned maps, unmaps, ranges, violations;
    dm_counts(&maps, &unmaps, &ranges, &violations);
    return k >= 0 && MS.seed[k] == seed && violations == 0;
}

static void case_fresh_each_present(void)
{
    MODEL_ALLOC *p = new_primary();
    char what[160];
    for (unsigned i = 1; i <= 5; i++) {
        uint32_t seed = 0x51000000u + i;
        NTSTATUS st = blt(p, seed);
        settle(20000);
        snprintf(what, sizeof(what), "present %u: the DCP scans the primary's bytes as of this present (seed %08x)", i, seed);
        CHECK(NT_SUCCESS(st) && shown(seed), what);
    }
}

static unsigned fills(void) { return M.fills; }
static int no_scanned_slot_written(void) { return M.fills_into_current == 0 && M.fills_into_pending == 0; }

/* The fix's per-present copy record, as the driver wrote it to its key. */
static int record(struct agxw_unified_snapshot_copy_v1 *r)
{
    ULONG size = 0;
    const uint8_t *d = model_reg("AgxwSnapshotCopyV1", &size);
    memset(r, 0, sizeof(*r));
    if (d == NULL || size != sizeof(*r))
        return 0;
    memcpy(r, d, sizeof(*r));
    return r->magic == AGXW_UNIFIED_SNAPSHOT_COPY_MAGIC;
}

static void case_record_counts(void)
{
    MODEL_ALLOC *p = new_primary();
    struct agxw_unified_snapshot_copy_v1 r;
    for (unsigned i = 1; i <= 6; i++) {
        if (i == 6)
            settle(1100000); /* past the once-a-second flush */
        (void)blt(p, 0x52000000u + i);
        settle(20000);
    }
    CHECK(record(&r), "the copy record AgxwSnapshotCopyV1 is written to the driver key");
    CHECK(r.copies == 6u && r.lock_waits == 6u && r.failures == 0u,
          "copies == presents (6), one DeviceLock wait per copy, no failure");
    CHECK(r.held == 0u, "no hold counted: every present found a free slot");
    CHECK(r.copy_bytes == MS.stride * MS.height, "bytes per copy = stride x height");
    printf("INFO copy record: copy_max_us %u copy_total_us %llu lock_wait_max_us %u flushes %u (model time)\n",
           r.copy_max_us, (unsigned long long)r.copy_total_us, r.lock_wait_max_us, r.flushes);
}

/* ---- 0.20.3.0 origin counter (design r2 A7 and E; the layout is the coordinator's ruling of 2026-11-19, design
 * errata 2 item 3). AgxwRefillOriginV1 is read raw at the pinned decoder's offsets (decode-refill-origin-v1.py,
 * '<4I5Q', 56 bytes: magic 'J13O' at 0, version 1 at 4, byte count 56 at 8, reserved 0 at 12; set_address_copies 16,
 * blt_represent_copies 24, whole_map_copies 32, whole_map_fallbacks 40, flushes 48): the base revisions this file is
 * also built on have no header for it. Written before the code. Failure modes: F-o-1 V1 changed (80 bytes, its
 * copies); F-o-2 the origin taken from anything but the flip's own flags (case 23 mixes both kinds and counts each);
 * F-o-3 a write of its own (case 24: written exactly when V1 is, right after it, on the same open key); F-o-4 a held
 * or failed present counted (only copies count; V1 shows none held or failed). */
#define ORIGIN_BYTES 56u
static NTSTATUS flip_at(MODEL_ALLOC *a, uint32_t seed, PHYSICAL_ADDRESS address); /* below, with the cookie cases */
static const uint8_t *origin_raw(ULONG *size) { return model_reg("AgxwRefillOriginV1", size); }
static uint64_t le_at(const uint8_t *b, unsigned off, unsigned n)
{
    uint64_t v = 0;
    for (unsigned i = 0; i < n; i++) v |= (uint64_t)b[off + i] << (8u * i);
    return v;
}
static int origin_ok(const uint8_t *o, ULONG size)
{
    return o != NULL && size == ORIGIN_BYTES && le_at(o, 0, 4) == 0x4f33314aull && le_at(o, 4, 4) == 1u &&
           le_at(o, 8, 4) == ORIGIN_BYTES && le_at(o, 12, 4) == 0u;
}
static unsigned reg_index(const char *name)
{
    for (unsigned k = 0; k < 8u; k++)
        if (!strcmp(MREG[k].name, name)) return k;
    return 8u;
}
static void print_hex(const char *tag, const uint8_t *b, ULONG n)
{
    printf("%s ", tag);
    for (ULONG i = 0; b != NULL && i < n; i++) printf("%02x", b[i]);
    printf("\n");
}

/* 23 */
static void case_origin_counts(void)
{
    static const int flip[7] = {1, 0, 0, 1, 0, 1, 0}; /* three set-address flips, four blt re-presents */
    MODEL_ALLOC *p = new_primary();
    struct agxw_unified_snapshot_copy_v1 r;
    unsigned shown_ok = 0;
    ULONG size = 0, vsize = 0;
    CHECK(NT_SUCCESS(AgxwControlDisplayVsync(A, DXGK_INTERRUPT_CRTC_VSYNC, TRUE)), "vsync enabled");
    settle(50000);
    for (unsigned i = 0; i < 7; i++) {
        uint32_t seed = 0x5c000001u + i;
        if (i == 6)
            settle(1100000); /* past the once-a-second flush */
        NTSTATUS st = flip[i] ? flip_at(p, seed, PRIMARY) : blt(p, seed);
        settle(40000);
        shown_ok += NT_SUCCESS(st) && shown(seed);
    }
    CHECK(shown_ok == 7u, "all seven presents are shown: three set-address flips and four blt re-presents, interleaved");
    CHECK(record(&r) && sizeof(r) == 80u && r.bytes == 80u,
          "AgxwSnapshotCopyV1 is written as before: 80 bytes, magic 'J13S', byte count 80");
    CHECK(r.copies == 7u && r.held == 0u && r.failures == 0u,
          "V1: copies == 3 set-address flips + 4 blt re-presents = 7, none held or failed");
    const uint8_t *o = origin_raw(&size);
    CHECK(origin_ok(o, size),
          "AgxwRefillOriginV1 is written: 56 bytes, magic 'J13O', version 1, byte count 56, reserved 0");
    CHECK(origin_ok(o, size) && le_at(o, 16, 8) == 3u,
          "origin: set_address_copies == 3 (the flips from DxgkDdiSetVidPnSourceAddress)");
    CHECK(origin_ok(o, size) && le_at(o, 24, 8) == 4u, "origin: blt_represent_copies == 4 (the blt re-presents)");
    CHECK(origin_ok(o, size) && le_at(o, 16, 8) + le_at(o, 24, 8) == r.copies && le_at(o, 48, 8) == r.flushes,
          "origin: its two counts sum to V1's copies and its flushes equal V1's");
    print_hex("RECORD-ORIGIN", o, size);
    print_hex("RECORD-V1", model_reg("AgxwSnapshotCopyV1", &vsize), vsize);
}

/* 24 */
static void case_origin_flush_with_v1(void)
{
    MODEL_ALLOC *p = new_primary();
    struct agxw_unified_snapshot_copy_v1 r;
    ULONG size = 0;
    (void)blt(p, 0x5d000001u);
    settle(20000);
    unsigned v = reg_index("AgxwSnapshotCopyV1"), o = reg_index("AgxwRefillOriginV1");
    CHECK(v < 8u && MREG[v].writes == 1u && o < 8u && MREG[o].writes == 1u,
          "the first refill: V1 written once (its first flush) and the origin value once");
    for (unsigned i = 2; i <= 6; i++) {
        (void)blt(p, 0x5d000000u + i);
        settle(20000);
    }
    CHECK(v < 8u && MREG[v].writes == 1u && o < 8u && MREG[o].writes == 1u,
          "five more refills within the second: neither value written again");
    settle(1100000);
    (void)blt(p, 0x5d000007u);
    settle(20000);
    CHECK(v < 8u && MREG[v].writes == 2u && o < 8u && MREG[o].writes == 2u,
          "a refill a second later: both written again (2 and 2)");
    CHECK(v < 8u && o < 8u && MREG[o].seq == MREG[v].seq + 1u && MREG[o].key == MREG[v].key,
          "each time, the origin value is written right after V1, on the same open key");
    const uint8_t *b = origin_raw(&size);
    CHECK(record(&r) && origin_ok(b, size) && r.flushes == 2u && le_at(b, 48, 8) == r.flushes && r.copies == 7u &&
              le_at(b, 24, 8) == r.copies && le_at(b, 16, 8) == 0u,
          "origin flushes == V1 flushes == 2; blt_represent_copies == V1 copies == 7, set_address_copies 0");
}

/* (a) A present pending (D590 late), a newer blt: the present holds, nothing is copied. */
static void case_hold_both_busy(void)
{
    MODEL_ALLOC *p = new_primary();
    (void)blt(p, 0x53000001u);
    settle(20000);
    M.present_delay_us = 500000; /* swap 2's D590 is late */
    (void)blt(p, 0x53000002u);
    settle(20000);
    unsigned before = fills(), presents = M.presents;
    M.present_delay_us = 16000;
    (void)blt(p, 0x53000003u);
    settle(20000);
    CHECK(fills() == before && M.presents == presents && shown(0x53000001u),
          "(a) with swap 2 pending the third present holds: no copy, no present, frame 1 still shown");
    CHECK(no_scanned_slot_written(), "(a) no copy ever lands in the slot on screen or the pending target");
    settle(600000); /* the late D590, then the held present proceeds */
    settle(20000);  /* and its own D590 */
    CHECK(fills() == before + 1u && shown(0x53000003u),
          "(a) after the late D590 the held present copies once into the freed slot and shows frame 3");
    CHECK(no_scanned_slot_written(), "(a) still no write into a scanned slot");
}

/* (b) The first present goes to slot 0 while the inherited (boot) surface is current. */
static void case_first_into_slot0(void)
{
    MODEL_ALLOC *p = new_primary();
    CHECK(dm_current() == 0 && model_current_slot() < 0,
          "(b) before the first present no slot is on screen (the inherited surface is)");
    (void)blt(p, 0x54000001u);
    CHECK(MS.copies[0] == 1u && MS.copies[1] == 0u && no_scanned_slot_written(),
          "(b) the first copy goes to slot 0 (both retired, the older), not to a scanned surface");
    settle(20000);
    CHECK(shown(0x54000001u) && model_current_slot() == 0, "(b) after its D590 slot 0 shows frame 1");
}

/* The J813 unified stop (AppleAgxWddm.c, J813UnifiedStopStage 1) calls the
 * quiesce again while it returns BUSY; DCP time passes between the calls. */
static NTSTATUS stop_flip(unsigned *calls)
{
    NTSTATUS st = STATUS_DEVICE_BUSY;
    for (*calls = 0; *calls < 20u && st == STATUS_DEVICE_BUSY;) {
        st = AgxwQuiesceDisplayFlip(A);
        (*calls)++;
        if (st == STATUS_DEVICE_BUSY)
            settle(20000);
    }
    return st;
}

/* (c) A queued refill and the scanout quiesce: after quiesce nothing is copied or presented. */
static void case_quiesce_race(void)
{
    MODEL_ALLOC *p = new_primary();
    (void)blt(p, 0x55000001u);
    settle(20000);
    p->seed = 0x55000002u;
    dm_fill(p->bytes, MS.pages, p->seed);
    M.present_seed = p->seed;
    NTSTATUS q = AgxwDisplayQueueFlipForBlt(A, p, PRIMARY); /* queued, worker not yet run */
    unsigned before = fills(), presents = M.presents, calls = 0, maps, unmaps, ranges, violations;
    NTSTATUS st = stop_flip(&calls);
    model_pump();
    settle(20000);
    dm_counts(&maps, &unmaps, &ranges, &violations);
    printf("INFO quiesce status %08x after %u call(s), queue status %08x, fills %u -> %u, presents %u -> %u\n",
           (unsigned)st, calls, (unsigned)q, before, fills(), presents, M.presents);
    CHECK(fills() == before && M.presents == presents,
          "(c) after BeginScanoutQuiesce the queued refill copies nothing and presents nothing");
    CHECK(no_scanned_slot_written(), "(c) no write into a scanned slot");
    CHECK(NT_SUCCESS(st) && unmaps == 2u && violations == 0u,
          "(c) the stop completes with the flip queued: both slots unmapped once, no DCP violation");
}

/* (d) A swap whose D590 never comes: nothing is rewritten, nothing advances. */
static void case_stuck_swap(void)
{
    MODEL_ALLOC *p = new_primary();
    (void)blt(p, 0x56000001u);
    settle(20000);
    M.present_delay_us = 0x7fffffffu; /* never, in model time */
    (void)blt(p, 0x56000002u);
    settle(20000);
    unsigned before = fills(), presents = M.presents, c0 = MS.copies[0], c1 = MS.copies[1];
    M.present_delay_us = 16000;
    for (unsigned i = 3; i <= 8; i++) {
        (void)blt(p, 0x56000000u + i);
        settle(100000);
    }
    CHECK(fills() == before && M.presents == presents && MS.copies[0] == c0 && MS.copies[1] == c1,
          "(d) six more blts over 600 ms with swap 2 stuck: no slot rewritten, no present issued");
    CHECK(shown(0x56000001u), "(d) frame 1 stays on screen; nothing is released by time");
    CHECK(no_scanned_slot_written(), "(d) no write into a scanned slot");
}

/* Rule 3, the cookie: dxgkrnl is told a primary address only after the D590
 * of the swap whose slot holds that present's copy; never on a late or
 * missing D590; and it is the present's primary address, not a slot's. */
static int64_t last_report(void) { return M.reported_n ? M.reported[M.reported_n - 1] : -1; }
static int reports_since(unsigned mark, int64_t want, int only)
{
    unsigned hits = 0;
    for (unsigned i = mark; i < M.reported_n; i++) {
        if (M.reported[i] == want) hits++;
        else if (only) return 0;
    }
    return only ? 1 : hits != 0;
}
/* Blt-driven re-presents (DWM on WARP) carry no promised content, so the
 * driver latches no cookie for them (Display.c: CONTENT_PROMISED test at the
 * completion drain): every vsync reports the cookie that was there before,
 * here none (0), whatever the D590 does, and never a slot address. */
static void case_cookie_blt(void)
{
    MODEL_ALLOC *p = new_primary();
    CHECK(NT_SUCCESS(AgxwControlDisplayVsync(A, DXGK_INTERRUPT_CRTC_VSYNC, TRUE)), "vsync enabled");
    settle(50000);
    CHECK(MT.fired > 0, "the vsync timer runs in model time");
    M.present_delay_us = 30000;
    (void)blt(p, 0x57000001u);
    settle(60000);
    M.present_delay_us = 500000;
    (void)blt(p, 0x57000002u);
    settle(600000);
    M.present_delay_us = 0x7fffffffu;
    (void)blt(p, 0x57000003u);
    settle(400000);
    CHECK(M.reported_n > 50u && reports_since(0, 0, 1),
          "blt presents (on-time, late and never-completing D590): every vsync reports no cookie (0)");
    CHECK(shown(0x57000002u), "the panel shows the last completed blt present (frame 2)");
}

/* Rule 3 for flips dxgkrnl issues (DxgkDdiSetVidPnSourceAddress, content
 * promised): the cookie is the flip's PrimaryAddress, latched at the D590 of
 * the swap whose slot holds that flip's copy, never before, never on a late
 * D590 before it arrives, never on a D590 that never comes. */
/* DxgkDdiSetVidPnSourceAddress with the given Flags.Value; a == NULL sends
 * hAllocation NULL. */
static NTSTATUS set_address(MODEL_ALLOC *a, uint32_t seed, PHYSICAL_ADDRESS address, UINT flags)
{
    DXGKARG_SETVIDPNSOURCEADDRESS args;
    if (a != NULL) {
        dm_fill(a->bytes, MS.pages, seed);
        a->seed = seed;
        M.present_seed = seed;
    }
    memset(&args, 0, sizeof(args));
    args.VidPnSourceId = 0;
    args.PrimaryAddress = address;
    args.hAllocation = a;
    args.Flags.Value = flags;
    NTSTATUS st = AgxwSetVidPnSourceAddress(A, &args);
    model_pump();
    return st;
}
static NTSTATUS flip_at(MODEL_ALLOC *a, uint32_t seed, PHYSICAL_ADDRESS address)
{
    return set_address(a, seed, address, 0x04u); /* FlipOnNextVSync: DWM's flip-model present */
}
static void case_cookie_flip(void)
{
    MODEL_ALLOC *p1 = new_primary(), *p2 = new_primary();
    const PHYSICAL_ADDRESS x1 = {.QuadPart = 0x40000}, x2 = {.QuadPart = 0x1040000};
    unsigned mark;
    CHECK(NT_SUCCESS(AgxwControlDisplayVsync(A, DXGK_INTERRUPT_CRTC_VSYNC, TRUE)), "vsync enabled");
    settle(50000);
    M.present_delay_us = 30000;
    mark = M.reported_n;
    NTSTATUS f1 = flip_at(p1, 0x58000001u, x1);
    settle(15000);
    printf("INFO flip 1 status %08x\n", (unsigned)f1);
    CHECK(NT_SUCCESS(f1) && !reports_since(mark, x1.QuadPart, 0), "flip 1 to x1: not reported before its D590");
    settle(40000);
    CHECK(shown(0x58000001u) && last_report() == x1.QuadPart,
          "flip 1: after its D590 the vsync reports x1 (the flip's PrimaryAddress)");
    M.present_delay_us = 500000;
    mark = M.reported_n;
    (void)flip_at(p2, 0x58000002u, x2);
    settle(300000);
    CHECK(M.reported_n > mark && reports_since(mark, x1.QuadPart, 1),
          "flip 2 to x2, D590 late: 300 ms of vsyncs report only x1");
    settle(300000);
    CHECK(shown(0x58000002u) && last_report() == x2.QuadPart, "flip 2: its late D590 arrives, the vsync reports x2");
    M.present_delay_us = 0x7fffffffu;
    mark = M.reported_n;
    (void)flip_at(p1, 0x58000003u, x1);
    settle(400000);
    CHECK(M.reported_n > mark && reports_since(mark, x2.QuadPart, 1),
          "flip 3 to x1, D590 never: 400 ms of vsyncs keep reporting x2");
    int slot_named = 0;
    for (unsigned i = 0; i < M.reported_n; i++)
        for (int k = 0; k < 2; k++)
            if ((uint64_t)M.reported[i] == MS.pa[k][0]) slot_named = 1;
    CHECK(!slot_named, "no report names a snapshot slot's address");
}

/* The armed run's real order: two mode-set flips of the one primary P, then
 * the compositor's blts into P, each re-presented by AgxwDisplayQueueFlipForBlt,
 * with on-time, late and never-completing D590s. */
static void case_h1_sequence(void)
{
    MODEL_ALLOC *p = new_primary();
    const PHYSICAL_ADDRESS xp = {.QuadPart = 0x40000};
    unsigned mark, shown_ok = 0, n = 0;
    CHECK(NT_SUCCESS(AgxwControlDisplayVsync(A, DXGK_INTERRUPT_CRTC_VSYNC, TRUE)), "vsync enabled");
    settle(50000);
    M.present_delay_us = 16000;
    mark = M.reported_n;
    NTSTATUS f1 = flip_at(p, 0x5e000001u, xp);
    settle(40000);
    CHECK(NT_SUCCESS(f1) && shown(0x5e000001u) && reports_since(mark, xp.QuadPart, 0),
          "mode-set flip 1 of P: after its D590 a vsync names P's address");
    mark = M.reported_n;
    NTSTATUS f2 = flip_at(p, 0x5e000002u, xp);
    settle(40000);
    CHECK(NT_SUCCESS(f2) && shown(0x5e000002u) && M.reported_n > mark && reports_since(mark, xp.QuadPart, 1),
          "mode-set flip 2 of P: completes; every vsync names P");
    mark = M.reported_n;
    static const uint32_t delays[9] = {16000, 16000, 16000, 300000, 16000, 300000, 16000, 16000, 0x7fffffffu};
    uint32_t last_completed = 0x5e000002u;
    for (unsigned i = 0; i < 9; i++) {
        uint32_t seed = 0x5e000010u + i;
        M.present_delay_us = delays[i];
        (void)blt(p, seed);
        settle(delays[i] > 100000u && delays[i] != 0x7fffffffu ? 350000u : 40000u);
        if (delays[i] != 0x7fffffffu)
            last_completed = seed;
        n++;
        shown_ok += shown(last_completed);
    }
    settle(200000);
    CHECK(shown_ok == n, "after each blt re-present the panel shows the latest completed frame (on-time, late, never)");
    CHECK(M.reported_n > mark && reports_since(mark, xp.QuadPart, 1),
          "across all nine blt re-presents every vsync reports P's address: never 0, never a slot");
    printf("INFO h1: vsyncs %u after the mode-set flips, all naming %llx\n", M.reported_n - mark,
           (unsigned long long)xp.QuadPart);
}

/* Ruling 8: the armed run's real order with the flags dxgkrnl sends after a
 * commit. A mode-set address set (Flags.Value `flags`: 0x01 ModeChange only,
 * or 0x05 ModeChange|FlipOnNextVSync) of the one primary P with a real
 * allocation, then the compositor's blt re-presents of P. Required: until the
 * address set's D590 the vsync reports what it did before (0 here); from that
 * D590 on, every vsync reports P, through blt re-presents with on-time, late
 * and missing D590s and through a second address set whose D590 is late;
 * never 0 again, never a slot; an address set to Q whose D590 never comes
 * leaves P. */
static int settle_until_shown(uint32_t seed, uint32_t max_us)
{
    for (uint32_t t = 0; t < max_us; t += 1000u) {
        if (shown(seed))
            return 1;
        settle(1000);
    }
    return shown(seed);
}
static int no_slot_reported(void)
{
    for (unsigned i = 0; i < M.reported_n; i++)
        for (int k = 0; k < 2; k++)
            if ((uint64_t)M.reported[i] == MS.pa[k][0])
                return 0;
    return 1;
}
static void h1_modeset(UINT flags)
{
    MODEL_ALLOC *p = new_primary();
    const PHYSICAL_ADDRESS xp = PRIMARY;
    char what[200];
    unsigned mark, latch, shown_ok = 0, n = 0;
    CHECK(NT_SUCCESS(AgxwControlDisplayVsync(A, DXGK_INTERRUPT_CRTC_VSYNC, TRUE)), "vsync enabled");
    settle(50000);
    /* Address set 1 of P, D590 late (100 ms): six vsyncs fall before it. */
    M.present_delay_us = 100000;
    mark = M.reported_n;
    NTSTATUS s1 = set_address(p, 0x5f000001u, xp, flags);
    settle(80000);
    snprintf(what, sizeof(what), "address set 1 of P (flags %02x) returns SUCCESS; before its late D590 every vsync "
             "reports 0, not P", flags);
    CHECK(NT_SUCCESS(s1) && M.reported_n > mark && reports_since(mark, 0, 1), what);
    int d1 = settle_until_shown(0x5f000001u, 100000);
    latch = M.reported_n;
    settle(40000);
    printf("INFO flags %02x: address set 1 status %08x, D590 seen %d, vsyncs after it %u, last %llx, "
           "zero-cookie refusals %lld\n", flags, (unsigned)s1, d1, M.reported_n - latch,
           (unsigned long long)last_report(), (long long)A->DisplayFlipZeroCookieRefusals);
    snprintf(what, sizeof(what), "address set 1 (flags %02x): after its D590 the panel shows it and every vsync "
             "reports P", flags);
    CHECK(d1 && M.reported_n > latch && reports_since(latch, xp.QuadPart, 1), what);
    /* Address set 2 of P, D590 late (300 ms): P stays reported throughout. */
    M.present_delay_us = 300000;
    NTSTATUS s2 = set_address(p, 0x5f000002u, xp, flags);
    int d2 = settle_until_shown(0x5f000002u, 400000);
    settle(20000);
    /* Nine blt re-presents of P: on-time, late and (last) never-completing D590s. */
    static const uint32_t delays[9] = {16000, 16000, 300000, 16000, 16000, 300000, 16000, 16000, 0x7fffffffu};
    uint32_t last_completed = 0x5f000002u;
    for (unsigned i = 0; i < 9; i++) {
        uint32_t seed = 0x5f000010u + i;
        M.present_delay_us = delays[i];
        (void)blt(p, seed);
        settle(delays[i] > 100000u && delays[i] != 0x7fffffffu ? 350000u : 40000u);
        if (delays[i] != 0x7fffffffu)
            last_completed = seed;
        n++;
        shown_ok += shown(last_completed);
    }
    settle(200000);
    CHECK(NT_SUCCESS(s2) && d2 && shown_ok == n,
          "address set 2 (late D590) and nine blt re-presents: the panel shows the latest completed frame each time");
    snprintf(what, sizeof(what), "flags %02x: from address set 1's D590 on, every vsync (%u) reports P: never 0, "
             "never a slot", flags, M.reported_n - latch);
    CHECK(M.reported_n > latch && reports_since(latch, xp.QuadPart, 1) && no_slot_reported(), what);
    printf("INFO flags %02x: vsyncs after address set 1's D590 %u; reporting P %s\n", flags, M.reported_n - latch,
           reports_since(latch, xp.QuadPart, 1) ? "all" : "NOT all");
    if (!reports_since(latch, xp.QuadPart, 1)) {
        unsigned zeros = 0, ps = 0, other = 0;
        for (unsigned i = latch; i < M.reported_n; i++)
            M.reported[i] == 0 ? zeros++ : M.reported[i] == xp.QuadPart ? ps++ : other++;
        printf("INFO flags %02x: of those, %u report 0, %u report P, %u other\n", flags, zeros, ps, other);
    }
}
static void case_h1_modeset_01(void) { h1_modeset(0x01u); }
static void case_h1_modeset_05(void) { h1_modeset(0x05u); }

/* Ruling 8, the flip-slot history (main writer's finding): QueueFlipForBlt
 * does not write DisplayFlipSlotSetAddressFlags for its flip slot and the
 * release does not clear it, so a blt re-present carries the flags of the
 * address set that last used that flip-slot index. Here the history is
 * explicit: the address set of P (flags `flags`) runs on flip slot 0, every
 * flip slot is free again, and the blt re-presents (into another primary Q at
 * its own address, so a latch would be visible) reserve flip slot 0 first.
 * Ruled: the address set latches P after its D590; blt re-presents latch
 * nothing, whatever the slot's history, and leave P. */
static int flip_slots_free(void)
{
    for (unsigned i = 0; i < AGXW_DISPLAY_FLIP_SLOT_COUNT; i++)
        if (A->DisplayFlipSlots[i].Busy != 0)
            return 0;
    return 1;
}
static void blt_after(UINT flags)
{
    MODEL_ALLOC *p = new_primary(), *q = new_primary();
    const PHYSICAL_ADDRESS xq = {.QuadPart = 0x1040000};
    char what[220];
    CHECK(NT_SUCCESS(AgxwControlDisplayVsync(A, DXGK_INTERRUPT_CRTC_VSYNC, TRUE)), "vsync enabled");
    settle(50000);
    M.present_delay_us = 16000;
    int free0 = flip_slots_free();
    NTSTATUS s = set_address(p, 0x63000001u, PRIMARY, flags);
    int d = settle_until_shown(0x63000001u, 100000);
    unsigned latch = M.reported_n;
    settle(30000);
    ULONG history = A->DisplayFlipSlotSetAddressFlags[0];
    snprintf(what, sizeof(what), "history: the address set of P (flags %02x) ran on flip slot 0, which records "
             "DXGK flags %02x (word %08x); all flip slots free again", flags, (unsigned)(history & 0x1e7u),
             (unsigned)history);
    CHECK(free0 && NT_SUCCESS(s) && d && flip_slots_free() && (history & 0x1e7u) == flags, what);
    snprintf(what, sizeof(what), "the address set (flags %02x) latches P after its D590: every vsync reports P",
             flags);
    CHECK(M.reported_n > latch && reports_since(latch, PRIMARY.QuadPart, 1), what);
    unsigned mark = M.reported_n;
    static const uint32_t delays[4] = {16000, 16000, 300000, 16000};
    unsigned ok = 0;
    for (unsigned i = 0; i < 4; i++) {
        uint32_t seed = 0x63000010u + i;
        M.present_delay_us = delays[i];
        (void)blt_at(q, seed, xq);
        ok += settle_until_shown(seed, delays[i] + 50000u);
        settle(20000);
    }
    unsigned zeros = 0, ps = 0, qs = 0, other = 0;
    for (unsigned i = mark; i < M.reported_n; i++)
        M.reported[i] == 0 ? zeros++ : M.reported[i] == PRIMARY.QuadPart ? ps++ :
        M.reported[i] == xq.QuadPart ? qs++ : other++;
    printf("INFO flags %02x history: %u vsyncs after the blt re-presents began: %u report P, %u report Q (the blt's "
           "address), %u report 0, %u other\n", flags, M.reported_n - mark, ps, qs, zeros, other);
    CHECK(ok == 4u, "four blt re-presents of Q (on-time, on-time, late, on-time) each reach the panel");
    snprintf(what, sizeof(what), "blt re-presents on flip slot 0 last used by flags %02x latch nothing: every vsync "
             "still reports P, never Q, never 0, never a slot", flags);
    CHECK(M.reported_n > mark && ps == M.reported_n - mark && no_slot_reported(), what);
}
static void case_blt_after_01(void) { blt_after(0x01u); }
static void case_blt_after_04(void) { blt_after(0x04u); }
static void case_blt_after_05(void) { blt_after(0x05u); }

/* Ruling 8, no change on any other owner: the same J813 adapter without the
 * unified resources (AgxwIsUnifiedOwner FALSE). Pinned to what the code
 * did before the ruling: a ModeChange-only address set latches nothing; a
 * FlipOnNextVSync flip latches its primary; a blt re-present on a flip slot
 * last used by that flip latches the blt's address through the slot's flags. */
static void case_non_unified_cookie(void)
{
    MODEL_ALLOC *p = new_primary(), *q = new_primary();
    const PHYSICAL_ADDRESS xq = {.QuadPart = 0x1040000};
    unsigned maps, unmaps, ranges, violations;
    CHECK(!AgxwIsUnifiedOwner(A) && A->DisplayScanoutMode == AGXW_DISPLAY_SCANOUT_DIRECT_V3,
          "non-unified: the flip start runs DIRECT_V3 without the unified owner");
    dm_counts(&maps, &unmaps, &ranges, &violations);
    CHECK(maps == 0u, "non-unified: no snapshot slot is mapped at the flip start");
    CHECK(NT_SUCCESS(AgxwControlDisplayVsync(A, DXGK_INTERRUPT_CRTC_VSYNC, TRUE)), "vsync enabled");
    settle(50000);
    M.present_delay_us = 16000;
    unsigned mark = M.reported_n;
    NTSTATUS s1 = set_address(p, 0x64000001u, PRIMARY, 0x01u);
    int d1 = settle_until_shown(0x64000001u, 100000);
    settle(40000);
    CHECK(NT_SUCCESS(s1) && d1 && M.reported_n > mark && reports_since(mark, 0, 1),
          "non-unified: a ModeChange-only (0x01) address set is shown and latches nothing: every vsync reports 0");
    mark = M.reported_n;
    NTSTATUS s2 = set_address(p, 0x64000001u, PRIMARY, 0x04u); /* same bytes: the cached surface is re-presented */
    int d2 = settle_until_shown(0x64000001u, 100000);
    settle(40000);
    unsigned after = M.reported_n;
    CHECK(NT_SUCCESS(s2) && d2 && reports_since(mark, PRIMARY.QuadPart, 0) && last_report() == PRIMARY.QuadPart,
          "non-unified: a FlipOnNextVSync (0x04) flip latches P after its D590");
    CHECK(flip_slots_free() && (A->DisplayFlipSlotSetAddressFlags[0] & 0x1e7u) == 0x04u,
          "non-unified: flip slot 0 last recorded the 0x04 flip");
    (void)blt_at(q, 0x64000002u, xq);
    int d3 = settle_until_shown(0x64000002u, 100000);
    settle(40000);
    printf("INFO non-unified: after the blt of Q on flip slot 0 the last vsync reports %llx\n",
           (unsigned long long)last_report());
    CHECK(d3 && M.reported_n > after && last_report() == xq.QuadPart,
          "non-unified: a blt re-present on that flip slot latches Q's address, as before the ruling");
}

/* Ruling 8: a mode-set address set whose own D590 never comes latches nothing. */
static void modeset_missing(UINT flags)
{
    MODEL_ALLOC *p = new_primary(), *q = new_primary();
    const PHYSICAL_ADDRESS xq = {.QuadPart = 0x1040000};
    char what[200];
    CHECK(NT_SUCCESS(AgxwControlDisplayVsync(A, DXGK_INTERRUPT_CRTC_VSYNC, TRUE)), "vsync enabled");
    settle(50000);
    /* P is latched first through a flip-model present (latches today). */
    M.present_delay_us = 16000;
    (void)set_address(p, 0x60000001u, PRIMARY, 0x04u);
    int d = settle_until_shown(0x60000001u, 100000);
    settle(20000);
    unsigned mark = M.reported_n;
    M.present_delay_us = 0x7fffffffu;
    NTSTATUS s = set_address(q, 0x60000002u, xq, flags);
    settle(400000);
    snprintf(what, sizeof(what), "address set to Q (flags %02x), D590 never: 400 ms of vsyncs keep reporting P, "
             "never Q, never 0", flags);
    CHECK(d && NT_SUCCESS(s) && M.reported_n > mark && reports_since(mark, PRIMARY.QuadPart, 1) && shown(0x60000001u),
          what);
}
static void case_modeset_missing_01(void) { modeset_missing(0x01u); }
static void case_modeset_missing_05(void) { modeset_missing(0x05u); }

/* Ruling 8 (c): an address set with hAllocation NULL is refused and latches nothing. */
static void case_null_allocation_set(void)
{
    MODEL_ALLOC *p = new_primary();
    const PHYSICAL_ADDRESS x2 = {.QuadPart = 0x2040000};
    CHECK(NT_SUCCESS(AgxwControlDisplayVsync(A, DXGK_INTERRUPT_CRTC_VSYNC, TRUE)), "vsync enabled");
    settle(50000);
    unsigned mark = M.reported_n, presents = M.presents, f = fills();
    NTSTATUS a1 = set_address(NULL, 0, x2, 0x01u);
    settle(50000);
    CHECK(a1 == STATUS_INVALID_PARAMETER && M.presents == presents && fills() == f && reports_since(mark, 0, 1),
          "before any cookie: a NULL-allocation address set (0x01) is refused INVALID_PARAMETER, nothing presented, "
          "every vsync still reports 0");
    M.present_delay_us = 16000;
    (void)set_address(p, 0x61000001u, PRIMARY, 0x04u);
    int d = settle_until_shown(0x61000001u, 100000);
    settle(20000);
    mark = M.reported_n; presents = M.presents; f = fills();
    NTSTATUS a2 = set_address(NULL, 0, x2, 0x01u);
    NTSTATUS a3 = set_address(NULL, 0, x2, 0x05u);
    settle(100000);
    printf("INFO NULL-allocation address sets: %08x %08x %08x\n", (unsigned)a1, (unsigned)a2, (unsigned)a3);
    CHECK(d && a2 == STATUS_INVALID_PARAMETER && a3 == STATUS_INVALID_PARAMETER && M.presents == presents &&
          fills() == f && M.reported_n > mark && reports_since(mark, PRIMARY.QuadPart, 1),
          "after P is latched: NULL-allocation address sets (0x01, 0x05) are refused, nothing presented, every vsync "
          "still reports P");
}

/* REVIEWER (j813-unified-o1-modechange-case.patch, as sent): one ModeChange-only
 * address set to PRIMARY with a 30 ms D590, then one blt; some vsync names PRIMARY. */
static void case_cookie_modechange(void)
{
    MODEL_ALLOC *p = new_primary();
    CHECK(NT_SUCCESS(AgxwControlDisplayVsync(A, DXGK_INTERRUPT_CRTC_VSYNC, TRUE)), "vsync enabled");
    settle(50000);
    M.present_delay_us = 30000;
    NTSTATUS st = set_address(p, 0x62000001u, PRIMARY, 0x01u);
    settle(100000);
    printf("INFO modechange status %08x shown %d last_report %llx reports %u\n", (unsigned)st, shown(0x62000001u),
           (unsigned long long)last_report(), M.reported_n);
    (void)blt(p, 0x62000002u);
    settle(100000);
    printf("INFO after blt shown %d last_report %llx any_primary %d\n", shown(0x62000002u),
           (unsigned long long)last_report(), reports_since(0, PRIMARY.QuadPart, 0));
    CHECK(reports_since(0, PRIMARY.QuadPart, 0), "REVIEWER: some vsync names the mode-set primary");
}

/* SF5 and the reviewer's rule 4: two maps, at the flip start, and no DART
 * work per present; the stop path unmaps each slot once. */
static void case_no_dart_per_present(void)
{
    unsigned maps, unmaps, ranges0, ranges, violations;
    MODEL_ALLOC *p = new_primary();
    dm_counts(&maps, &unmaps, &ranges0, &violations);
    CHECK(maps == 2u && unmaps == 0u, "both slots mapped at the flip start, before any present (2 maps)");
    for (unsigned i = 1; i <= 100; i++) {
        (void)blt(p, 0x59000000u + i);
        settle(20000);
    }
    dm_counts(&maps, &unmaps, &ranges, &violations);
    CHECK(maps == 2u && unmaps == 0u && ranges == ranges0 && shown(0x59000064u),
          "100 presents: still 2 maps, 0 unmaps, no range invalidate, frame 100 shown");
    unsigned calls = 0;
    NTSTATUS q = stop_flip(&calls);
    dm_counts(&maps, &unmaps, &ranges, &violations);
    unsigned after_stop = unmaps;
    NTSTATUS q2 = AgxwQuiesceDisplayFlip(A); /* a repeated stop finds nothing left to unmap */
    AgxwFinalizeDisplayFlip(A);
    dm_counts(&maps, &unmaps, &ranges, &violations);
    printf("INFO stop: quiesce %08x after %u call(s) (the J813 stop stage retries a BUSY quiesce; "
           "the first call issues the restore present), repeat %08x, dcp current %llx, D590s dropped after "
           "unregister %u\n", (unsigned)q, calls, (unsigned)q2, (unsigned long long)dm_current(), M.dropped_events);
    CHECK(NT_SUCCESS(q) && after_stop == 2u && unmaps == 2u && maps == 2u,
          "the stop path unmaps each slot exactly once (2 unmaps, still 2 maps)");
    CHECK(dm_current() == 0 && violations == 0u, "after the stop the inherited surface is back on screen, "
          "no DCP violation");
}

/* The coordinator's case 6 (as the fix implements it): three primaries in rotation all work. */
static void case_three_buffers(void)
{
    MODEL_ALLOC *b[3] = {new_primary(), new_primary(), new_primary()};
    const PHYSICAL_ADDRESS x[3] = {{.QuadPart = 0x40000}, {.QuadPart = 0x1040000}, {.QuadPart = 0x2040000}};
    unsigned ok = 0;
    for (unsigned i = 0; i < 12; i++) {
        uint32_t seed = 0x5a000000u + i;
        NTSTATUS st = blt_at(b[i % 3], seed, x[i % 3]);
        settle(20000);
        ok += NT_SUCCESS(st) && shown(seed);
    }
    unsigned maps, unmaps, ranges, violations;
    dm_counts(&maps, &unmaps, &ranges, &violations);
    CHECK(ok == 12u && maps == 2u && unmaps == 0u,
          "three primaries presented in rotation (12 presents): each shows its buffer's current bytes, over the same 2 slots");
}

/* The coordinator's case 7: a full 2560x1664 frame, byte-exact in the slot the DCP scans. */
static void case_byte_exact(void)
{
    MODEL_ALLOC *p = new_primary();
    (void)blt(p, 0x5b000001u);
    settle(20000);
    int k = model_current_slot();
    size_t length = (size_t)MS.stride * MS.height, bad = 0;
    for (size_t off = 0; k >= 0 && off < length; off += MS.page_bytes)
        bad += memcmp(MS.page_host[k][off / MS.page_bytes], p->bytes + off,
                      length - off < MS.page_bytes ? length - off : MS.page_bytes) != 0;
    CHECK(k >= 0 && bad == 0 && length == 17039360u,
          "the scanned slot equals the primary over all 17,039,360 bytes (2560x1664x4)");
}

/* The coordinator's case 8: an allocation destroyed after its frame was shown is never read. */
static void case_destroyed_allocation(void)
{
    MODEL_ALLOC *p1 = new_primary(), *p2 = new_primary();
    (void)blt(p1, 0x5c000001u);
    settle(20000);
    CHECK(p1->view_refs == 0, "after the D590 the driver holds no view of the presented allocation");
    p1->destroy_pending = TRUE; /* DxgkDdiDestroyAllocation, then the memory is gone */
    free(p1->bytes);
    free(p1);                   /* any later read of it is an ASan error */
    (void)blt(p2, 0x5c000002u);
    settle(20000);
    CHECK(shown(0x5c000002u), "the next present (another allocation) shows its own frame; the freed one is never touched");
}

/* SF7 / STANDARD-PRIMARY item 13: a copy failing midway never reaches the panel. */
static void case_partial_copy(void)
{
    MODEL_ALLOC *p = new_primary();
    (void)blt(p, 0x5d000001u);
    settle(20000);
    unsigned presents = M.presents;
    M.fail_next_fill = 1;
    (void)blt(p, 0x5d000002u);
    settle(20000);
    CHECK(M.presents == presents && shown(0x5d000001u),
          "a refill that fails mid-copy presents nothing: frame 1 stays, the torn slot is never scanned");
    (void)blt(p, 0x5d000003u);
    settle(20000);
    CHECK(shown(0x5d000003u), "the next present copies in full and shows frame 3");
}

static const struct { const char *name; void (*fn)(void); } cases[] = {
    {"cookie-blt", case_cookie_blt},
    {"h1-sequence", case_h1_sequence},
    {"h1-modeset-01", case_h1_modeset_01},
    {"h1-modeset-05", case_h1_modeset_05},
    {"non-unified-cookie", case_non_unified_cookie},
    {"blt-after-01", case_blt_after_01},
    {"blt-after-04", case_blt_after_04},
    {"blt-after-05", case_blt_after_05},
    {"modeset-missing-01", case_modeset_missing_01},
    {"modeset-missing-05", case_modeset_missing_05},
    {"null-allocation-set", case_null_allocation_set},
    {"cookie-modechange", case_cookie_modechange},
    {"cookie-flip", case_cookie_flip},
    {"fresh-each-present", case_fresh_each_present},
    {"record-counts", case_record_counts},
    {"origin-counts", case_origin_counts},
    {"origin-flush-with-v1", case_origin_flush_with_v1},
    {"hold-both-busy", case_hold_both_busy},
    {"first-into-slot0", case_first_into_slot0},
    {"quiesce-race", case_quiesce_race},
    {"stuck-swap", case_stuck_swap},
    {"no-dart-per-present", case_no_dart_per_present},
    {"three-buffers", case_three_buffers},
    {"byte-exact", case_byte_exact},
    {"destroyed-allocation", case_destroyed_allocation},
    {"partial-copy", case_partial_copy},
};

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    if (!strncmp(argv[1], "non-unified", 11))
        model_non_unified = 1;
    NTSTATUS st = setup();
    printf("%s flip start status %08x\n", NT_SUCCESS(st) ? "PASS" : "FAIL", (unsigned)st);
    if (!NT_SUCCESS(st))
        failures++;
    int known = 0;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        if (!strcmp(argv[1], cases[i].name)) {
            known = 1;
            if (NT_SUCCESS(st))
                cases[i].fn();
        }
    if (!known) {
        printf("FAIL no case named %s\n", argv[1]);
        failures++;
    }
    unsigned maps, unmaps, ranges, violations;
    dm_counts(&maps, &unmaps, &ranges, &violations);
    printf("{\"case\":\"%s\",\"result\":\"%s\",\"checks\":%u,\"failures\":%u,\"dcp_maps\":%u,\"dcp_unmaps\":%u,"
           "\"range_invalidates\":%u,\"dcp_violations\":%u,\"fills\":%u,\"fills_under_lock\":%u,"
           "\"fill_seconds_max\":%.6f,\"presents\":%u,\"reports\":%u}\n",
           argv[1], failures ? "FAIL" : "PASS", checks, failures, maps, unmaps, ranges, violations, M.fills,
           M.fills_under_lock, M.fill_seconds_max, M.presents, M.reported_n);
    return failures ? 1 : 0;
}
