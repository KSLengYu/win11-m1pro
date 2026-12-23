/* SPDX-License-Identifier: MIT */
/* 0.20.3.0 U1b cases (design r2 A5: cases 10-15 and 29) on standard-shim.h's Mm-level model. The real
 * AgxwStandardSnapshotSlotPages, AgxwStandardSnapshotFillLocked (the per-present refill),
 * AgxwStandardSnapshotAcquireLocked, AgxwStandardSnapshotCopyLocked and the real source mappers run; only
 * Windows' MmMapLockedPagesSpecifyCache / MmUnmapLockedPages are modelled (a copy-in of each PFN's bytes).
 * One case per process (argv[1]). Checks never exit: each prints "PASS <case>: <check>" or
 * "FAIL <case>: <check>", then "CASE PASS|FAIL <case> | checks=N".
 * Written before U1b's code (workspace rule: cases first, seen red on the code before the change).
 * Failure modes (A5): F-1b-1 a refused whole map (cases 14, 15), F-1b-2 an invalid PFN (13), F-1b-3 pieces
 * at every 16 KiB slot page and a slot starting mid-chunk (10, 11, 12, 29), F-1b-4 map/unmap balance on every
 * path (all), F-1b-5 the source attribute (15); F-1b-6 (DeviceLock) is a source property of both callers.
 * U1b pieces (the coordinator's order of 2026-11-19: the whole-frame map in pieces of at most 4,089 pages, so each
 * MDL's Size, a signed 16-bit CSHORT, stays positive; then reviewer part 38: pieces of 4,088 pages), cases P1-P4 and
 * the expectation changes to 14 and 15, written before the code. Failure modes: F-p-1 a piece list larger than Size
 * can state (P1, 14's large frame, 15); F-p-2 the bytes at a piece boundary (P1 page aligned, P2 not: a copy piece
 * must end at the map-piece edge as well as at every slot-page edge); F-p-3 a piece that returns no mapping: that piece
 * alone by spans from where the copy stopped, counted per piece, the result byte-identical (P3 each piece in turn,
 * 14); F-p-4 an invalid PFN in a later piece after an earlier piece is copied (P4, a pin: one whole map checked every
 * PFN first); F-p-5 a piece left mapped (balance in P1-P4, 15); F-p-6 a piece's arguments (15 checks every map);
 * F-p-7 the DSB after the last piece's last store (20, unchanged); F-p-8 DeviceLock, one piece mapped at a time and
 * no map kept across refills (a source property; balance after every refill). */
#include "actual.h"
static const char *cname;
static unsigned cchecks;
static int cfailed;
#define CHECK(c, s) do { cchecks++; if (c) printf("PASS %s: %s\n", cname, s); \
    else { printf("FAIL %s: %s\n", cname, s); cfailed = 1; } } while (0)

#define SLOT_PAGE 16384u
#define FRAME_BYTES 17039360u /* 2560x1664, stride 10240: 1040 slot pages, 4160 4 KiB pages */
#define BIG_BYTES 33554432u   /* a whole 2048-page slot: 8192 4 KiB pages, more than one MDL describes */
#define CANARY 0xFFu
static AGXW_G17_PRIMARY_POOL *P;
static ALLOC A, B;

/* Never CANARY, never 0: a stale or unwritten slot byte always differs from the source. */
static unsigned char pattern(SIZE_T i, unsigned salt)
{
    return (unsigned char)(1u + (unsigned)((i * 131u + (i >> 14) * 7u + salt) % 254u));
}

static ALLOC primary(unsigned id, uint64_t extra, SIZE_T size, UINT width, UINT height)
{
    ALLOC a = {0};
    a.Adapter = &adapter; a.Width = width; a.Height = height; a.Format = D3DDDIFMT_A8R8G8B8;
    a.Plan.flags = AGXW_ALLOC_SHAREABLE | AGXW_ALLOC_PRIMARY;
    a.Plan.cpu_visible = a.Plan.shareable = 1; a.Plan.primary = 1; a.Plan.cached = 0;
    a.Plan.allocation_size = size;
    a.source_base = 0x80000000ull + (uint64_t)id * 0x4000000 + extra;
    a.mapped = true;
    a.source_bytes = malloc(size); assert(a.source_bytes);
    for (SIZE_T i = 0; i < size; i++) a.source_bytes[i] = pattern(i, id);
    model_register(a.source_base, size, a.source_bytes);
    return a;
}

static void setup(void)
{
    adapter.G17PrimaryWriteContract = true; cpu_boot.running = true; cpu_state.Boot = &cpu_boot;
    if (AgxwG17InitializePrimaryPool(&adapter) != 0) {
        printf("FAIL %s: setup: the bounded pool initializes\n", cname); exit(2);
    }
    P = adapter.G17PrimaryPool;
}

/* The display's hand-off: reserve both slots for Length and mark slot Slot display-mapped. */
static uint64_t slot_pa[2][2048]; /* the PAs each slot hand-off gave the display (the DART's list) */
static SIZE_T slot_pa_count[2];
static NTSTATUS display_slot(SIZE_T length, ULONG slot)
{
    return AgxwStandardSnapshotSlotPages(&adapter, length, slot, slot_pa[slot], 2048, &slot_pa_count[slot]);
}

static void canary(const AGXW_STANDARD_SNAPSHOT *s)
{
    for (ULONG i = 0; i < s->Pages; i++) memset(P->Cpu[s->First + i], CANARY, SLOT_PAGE);
}

static bool slot_equals(const AGXW_STANDARD_SNAPSHOT *s, const unsigned char *src, SIZE_T length)
{
    for (SIZE_T at = 0; at < length; at += SLOT_PAGE) {
        SIZE_T n = length - at < SLOT_PAGE ? length - at : SLOT_PAGE;
        if (memcmp(P->Cpu[s->First + at / SLOT_PAGE], src + at, n) != 0) return false;
    }
    return true;
}

static bool slot_untouched(const AGXW_STANDARD_SNAPSHOT *s, SIZE_T from)
{
    for (SIZE_T at = from; at < (SIZE_T)s->Pages * SLOT_PAGE; at++)
        if (((unsigned char *)P->Cpu[s->First + at / SLOT_PAGE])[at % SLOT_PAGE] != CANARY) return false;
    return true;
}

static void mm_reset(void)
{
    mm_maps = mm_unmaps = mm_refused = 0; mm_max_pages = 0; mm_last_cache = mm_last_mode = -1;
    mm_last_bug = ~0u; mm_last_prio = 0; mm_calls = mm_refuse_nth = mm_logged = 0; copy_outside_map = 0;
}

static bool balanced(void) { return mm_unmaps == mm_maps && mm_live == 0; }

/* U1b pieces: the maps logged since mm_reset. A piece is a map over 17 pages (a 64 KiB span is 16 or 17). The
 * ordered piece is 4,088 pages (a multiple of four, so a page-aligned piece ends on a 16 KiB slot page); 4,089 is the
 * most pages whose MDL Size stays positive as a CSHORT ((32,767 - 48) / 8). */
#define MAP_PIECE_PAGES 4088u
static bool is_piece(int i) { return mm_log[i].pages > 17u; }
static int made_pieces(void) { int n = 0; for (int i = 0; i < mm_logged; i++) n += mm_log[i].made && is_piece(i); return n; }
static int made_spans(void) { int n = 0; for (int i = 0; i < mm_logged; i++) n += mm_log[i].made && !is_piece(i); return n; }
static bool log_complete(void) { return mm_logged > 0 && mm_logged < MM_LOG; }
static bool made_pages_fit(void)
{
    for (int i = 0; i < mm_logged; i++) if (mm_log[i].made && mm_log[i].pages > MAP_PIECE_PAGES) return false;
    return log_complete();
}
static bool made_sizes_positive(void)
{
    for (int i = 0; i < mm_logged; i++) if (mm_log[i].made && mm_log[i].size <= 0) return false;
    return log_complete();
}
/* The maps made cover aperture pages [first, first + pages) once, in order, each starting where the last ended. */
static bool made_cover(SIZE_T first, SIZE_T pages)
{
    SIZE_T next = first; int n = 0;
    for (int i = 0; i < mm_logged; i++) {
        if (!mm_log[i].made) continue;
        if (mm_log[i].first != next) return false;
        next = mm_log[i].first + mm_log[i].pages; n++;
    }
    return log_complete() && n > 0 && next == first + pages;
}
static bool range_equals(const AGXW_STANDARD_SNAPSHOT *s, const unsigned char *src, SIZE_T from, SIZE_T to)
{
    for (SIZE_T at = from; at < to; at++)
        if (((unsigned char *)P->Cpu[s->First + at / SLOT_PAGE])[at % SLOT_PAGE] != src[at]) return false;
    return true;
}

static NTSTATUS refill(ALLOC *a, SIZE_T length, ULONG slot)
{
    NTSTATUS st;
    locked = 1; /* DeviceLock, as both callers of the copy hold it */
    st = AgxwStandardSnapshotFillLocked(&adapter, a, length, slot);
    locked = 0;
    return st;
}

/* Every logged copy piece lies inside one slot page of s. */
static bool pieces_in_slot_pages(const AGXW_STANDARD_SNAPSHOT *s)
{
    if (piece_count == 0 || piece_count >= PIECE_LOG) return false;
    for (size_t k = 0; k < piece_count; k++) {
        unsigned char *d = pieces[k].d;
        bool inside = false;
        for (ULONG i = 0; i < s->Pages && !inside; i++) {
            unsigned char *page = P->Cpu[s->First + i];
            inside = d >= page && d < page + SLOT_PAGE && pieces[k].n <= (size_t)(page + SLOT_PAGE - d);
        }
        if (!inside) return false;
    }
    return true;
}

static bool pfns_discontiguous(const ALLOC *a, SIZE_T length)
{
    SIZE_T first = (SIZE_T)(a->source_base / PAGE_SIZE), n = (length + PAGE_SIZE - 1) / PAGE_SIZE, breaks = 0;
    for (SIZE_T k = first; k + 1 < first + n; k++)
        if (adapter.AperturePagePfns[k + 1] != adapter.AperturePagePfns[k] + 1) breaks++;
    return breaks > n / 2;
}

/* 10 */
static void c1b_full_frame(void)
{
    setup(); A = primary(1, 0, FRAME_BYTES, 2560, 1664);
    CHECK(display_slot(FRAME_BYTES, 0) == 0 && P->Snapshots[0].Pages == 1040,
          "slot 0 handed to the display for a 2560x1664 frame (1040 slot pages)");
    CHECK(pfns_discontiguous(&A, FRAME_BYTES), "the frame's source PFNs are discontiguous (the model's permutation)");
    AGXW_STANDARD_SNAPSHOT *s = &P->Snapshots[0];
    uint64_t g = s->Generation;
    canary(s); mm_reset();
    CHECK(refill(&A, FRAME_BYTES, 0) == STATUS_SUCCESS, "the refill of 17,039,360 bytes returns STATUS_SUCCESS");
    CHECK(slot_equals(s, A.source_bytes, FRAME_BYTES), "the slot equals the source byte for byte");
    CHECK(s->Generation == g + 1, "the slot's generation advances once");
    CHECK(balanced(), "map and unmap balance: unmaps == maps, none live after the refill");
}

/* 11 */
static void c1b_unaligned_offset(void)
{
    setup(); A = primary(1, 0x3000, FRAME_BYTES, 2560, 1664); B = primary(2, 0x3040, FRAME_BYTES, 2560, 1664);
    CHECK(display_slot(FRAME_BYTES, 0) == 0, "slot 0 handed to the display for a 2560x1664 frame");
    AGXW_STANDARD_SNAPSHOT *s = &P->Snapshots[0];
    canary(s); mm_reset();
    CHECK(refill(&A, FRAME_BYTES, 0) == STATUS_SUCCESS && slot_equals(s, A.source_bytes, FRAME_BYTES),
          "aperture offset 0x84003000 (page aligned, not 64 KiB aligned): the slot equals the source byte for byte");
    CHECK(balanced(), "map and unmap balance: unmaps == maps, none live after the refill");
    canary(s); mm_reset();
    CHECK(refill(&B, FRAME_BYTES, 0) == STATUS_SUCCESS && slot_equals(s, B.source_bytes, FRAME_BYTES),
          "aperture offset 0x88003040 (not page aligned): the slot equals the source byte for byte");
    CHECK(balanced(), "map and unmap balance after the second refill: unmaps == maps, none live");
}

/* 12 */
static void c1b_odd_length(void)
{
    const SIZE_T length = 5464u * 768u; /* 1366x768, pitch 1366 * 4: 256 slot pages + 2,048 bytes */
    setup(); A = primary(1, 0, 4259840u, 1366, 768);
    CHECK(display_slot(length, 0) == 0 && P->Snapshots[0].Pages == 260,
          "slot 0 handed to the display for 1366x768 (260 slot pages, 64 KiB granules)");
    AGXW_STANDARD_SNAPSHOT *s = &P->Snapshots[0];
    canary(s); mm_reset();
    CHECK(refill(&A, length, 0) == STATUS_SUCCESS, "the refill of 4,196,352 bytes returns STATUS_SUCCESS");
    CHECK(slot_equals(s, A.source_bytes, length), "the slot equals the source byte for byte up to 4,196,352");
    CHECK(slot_untouched(s, length), "no slot byte past 4,196,352 is written (the last slot page's tail)");
    CHECK(balanced(), "map and unmap balance: unmaps == maps, none live after the refill");
}

/* 13 */
static void c1b_bad_pfn(void)
{
    setup(); A = primary(1, 0, FRAME_BYTES, 2560, 1664);
    CHECK(display_slot(FRAME_BYTES, 0) == 0, "slot 0 handed to the display, slot 1 left for an acquire");
    AGXW_STANDARD_SNAPSHOT *s0 = &P->Snapshots[0], *s1 = &P->Snapshots[1];
    adapter.AperturePagePfns[A.source_base / PAGE_SIZE + 100u] = AGXW_APERTURE_INVALID_PFN;
    uint64_t g0 = s0->Generation, g1 = s1->Generation, serial = P->SnapshotSerial;
    canary(s0); canary(s1); mm_reset();
    CHECK(refill(&A, FRAME_BYTES, 0) == STATUS_INVALID_ADDRESS,
          "refill: an invalid PFN at frame page 100 returns STATUS_INVALID_ADDRESS");
    CHECK(slot_untouched(s0, 0), "refill: no byte of the slot written");
    CHECK(s0->Generation == g0 && P->SnapshotSerial == serial, "refill: the generation unchanged");
    CHECK(balanced(), "refill: map and unmap balance: unmaps == maps, none live");
    AGXW_DISPLAY_PHYSICAL_REFERENCE *refs = calloc(1040, sizeof(*refs));
    SIZE_T n = 0;
    assert(refs);
    mm_reset(); locked = 1;
    NTSTATUS st = AgxwStandardSnapshotAcquireLocked(&adapter, &A, FRAME_BYTES, refs, 1040, &n);
    locked = 0;
    CHECK(st == STATUS_INVALID_ADDRESS, "acquire: the same invalid PFN returns STATUS_INVALID_ADDRESS");
    CHECK(slot_untouched(s1, 0), "acquire: no byte of the slot written");
    CHECK(s1->Owner == NULL && s1->References == 0 && s1->Generation == g1 && A.DisplayReferenceCount == 0 &&
          P->SnapshotSerial == serial, "acquire: the slot stays unnamed (no owner, no references, no generation)");
    CHECK(balanced(), "acquire: map and unmap balance: unmaps == maps, none live");
    free(refs);
}

/* 14 */
static void c1b_map_refused(void)
{
    setup(); A = primary(1, 0, FRAME_BYTES, 2560, 1664); B = primary(2, 0, BIG_BYTES, 4096, 2048);
    CHECK(display_slot(BIG_BYTES, 0) == 0 && P->Snapshots[0].Pages == 2048,
          "slot 0 handed to the display at its largest (2048 slot pages)");
    AGXW_STANDARD_SNAPSHOT *s = &P->Snapshots[0];
    canary(s); mm_reset(); mm_refuse_above = 16; /* system PTEs short: only a 64 KiB span maps */
    CHECK(refill(&A, FRAME_BYTES, 0) == STATUS_SUCCESS, "the refill succeeds through the span fallback (STATUS_SUCCESS)");
    CHECK(slot_equals(s, A.source_bytes, FRAME_BYTES), "the span fallback copies the same bytes");
    /* U1b pieces expectation (ordered): each of the frame's two pieces is asked for and refused, and each falls
     * back by spans over its own range (4,088 pages: 256 spans, the last 32 KiB; 72 pages: 5). */
    CHECK(mm_refused == 2, "each piece's map was asked for once and refused (two maps over 16 pages, NULL)");
    CHECK(mm_maps == 261 && mm_max_pages <= 16, "the fallback maps 64 KiB spans piece by piece: 256 + 5 = 261 span maps");
#ifdef AGXW_U1B_WHOLE_MAP_FALLBACKS
    CHECK(P->WholeMapFallbacks == 2, "the pool's fallback counter counts each refused piece: 2");
#else
    CHECK(0, "the pool's fallback counter counts each refused piece: 2");
#endif
    CHECK(balanced(), "map and unmap balance: unmaps == maps, none live after the refill");
    canary(s); mm_reset(); mm_refuse_above = 0;
#ifdef AGXW_U1B_WHOLE_MAP_FALLBACKS
    ULONG before = P->WholeMapFallbacks;
#endif
    CHECK(refill(&B, BIG_BYTES, 0) == STATUS_SUCCESS && slot_equals(s, B.source_bytes, BIG_BYTES),
          "a 33,554,432-byte frame (8192 4 KiB pages, more than one MDL describes) is copied byte for byte");
    /* U1b pieces expectation (ordered): that frame is mapped in pieces of 4,088 pages, none refused. */
    CHECK(mm_refused == 0 && mm_maps == 3 && mm_logged == 3 && mm_log[0].pages == MAP_PIECE_PAGES &&
          mm_log[1].pages == MAP_PIECE_PAGES && made_pages_fit() && made_sizes_positive() &&
          made_cover(B.source_base / PAGE_SIZE, 8192),
          "that frame is mapped in three pieces (4,088 + 4,088 + 16 pages), each with a positive size field, no span");
#ifdef AGXW_U1B_WHOLE_MAP_FALLBACKS
    CHECK(P->WholeMapFallbacks == before, "no piece of that frame fell back: the counter is unchanged by it");
#else
    CHECK(0, "no piece of that frame fell back: the counter is unchanged by it");
#endif
    CHECK(balanced(), "map and unmap balance after the large frame: unmaps == maps, none live");
}

/* 15 */
static void c1b_one_map(void)
{
    setup(); A = primary(1, 0, FRAME_BYTES, 2560, 1664);
    CHECK(display_slot(FRAME_BYTES, 0) == 0, "slot 0 handed to the display for a 2560x1664 frame");
    mm_reset();
    CHECK(refill(&A, FRAME_BYTES, 0) == STATUS_SUCCESS, "the refill returns STATUS_SUCCESS");
    /* U1b pieces expectation (ordered): one map per piece of at most 4,088 pages, every map with the arguments. */
    CHECK(mm_maps == 2, "one refill maps the source once per piece: maps == 2");
    CHECK(made_cover(A.source_base / PAGE_SIZE, 4160) && mm_logged == 2 && mm_log[0].pages == MAP_PIECE_PAGES,
          "the two maps cover the frame's 4,160 pages once, in order: 4,088 then 72");
    bool mode = log_complete(), bug = log_complete(), prio = log_complete();
    for (int i = 0; i < mm_logged; i++) {
        mode = mode && mm_log[i].mode == KernelMode && mm_log[i].cache == MmWriteCombined;
        bug = bug && mm_log[i].bug == FALSE;
        prio = prio && mm_log[i].prio == (NormalPagePriority | MdlMappingNoExecute);
    }
    CHECK(mode, "every map is KernelMode and MmWriteCombined (the plan's uncached source rule)");
    CHECK(bug, "every map passes BugCheckOnFailure FALSE");
    CHECK(prio, "every map's priority is NormalPagePriority | MdlMappingNoExecute");
    CHECK(balanced(), "map and unmap balance: unmaps == maps, none live after the refill");
    CHECK(refill(&A, FRAME_BYTES, 0) == STATUS_SUCCESS && mm_maps == 4 && mm_unmaps == 4,
          "a second refill maps once per piece more: maps == 4, unmaps == 4");
}

/* ---- U1b pieces (the coordinator's order of 2026-11-19; reviewer part 38's two notes): cases P1-P4. */
/* P1: a frame of more than 4,089 pages is mapped in two pieces, each with a positive MDL size field. */
static void c1p_two_pieces(void)
{
    setup(); A = primary(1, 0, FRAME_BYTES, 2560, 1664);
    CHECK(display_slot(FRAME_BYTES, 0) == 0, "slot 0 handed to the display for a 2560x1664 frame (4,160 pages)");
    AGXW_STANDARD_SNAPSHOT *s = &P->Snapshots[0];
    canary(s); mm_reset();
    CHECK(refill(&A, FRAME_BYTES, 0) == STATUS_SUCCESS, "the refill returns STATUS_SUCCESS");
    CHECK(mm_maps == 2 && made_pieces() == 2 && mm_refused == 0,
          "a frame of more than 4,089 pages shows two mappings, none refused");
    CHECK(made_pages_fit(), "each mapping is at most 4,088 pages");
    CHECK(made_sizes_positive(),
          "each mapping's MDL size field is positive as a signed 16-bit value (48 + 8 x pages < 32,768)");
    CHECK(made_cover(A.source_base / PAGE_SIZE, 4160),
          "the mappings cover the frame's 4,160 pages once, in order");
    SIZE_T edge = mm_logged > 1 ? (SIZE_T)mm_log[0].pages * PAGE_SIZE : 0;
    CHECK(edge > SLOT_PAGE && edge < FRAME_BYTES && edge % SLOT_PAGE == 0 &&
          range_equals(s, A.source_bytes, edge - SLOT_PAGE, edge + SLOT_PAGE),
          "page aligned: the piece boundary is a slot-page edge and the slot equals the source across it");
    CHECK(slot_equals(s, A.source_bytes, FRAME_BYTES), "the slot equals the source byte for byte");
    CHECK(balanced(), "map and unmap balance: unmaps == maps, none live after the refill");
}

/* P2: the unaligned split (case 11's 0x...3040 arm): the first piece is 4,088 pages from the source's first page, so
 * it holds 64 bytes fewer than 4,088 x 4 KiB and its edge falls 64 bytes before a slot-page edge; copy pieces end at
 * both the map-piece edge and every slot-page edge. */
static void c1p_unaligned_split(void)
{
    setup(); A = primary(2, 0x3040, FRAME_BYTES, 2560, 1664);
    CHECK(display_slot(FRAME_BYTES, 0) == 0, "slot 0 handed to the display for a 2560x1664 frame");
    AGXW_STANDARD_SNAPSHOT *s = &P->Snapshots[0];
    canary(s); mm_reset(); piece_count = 0; piece_watch = 1;
    NTSTATUS st = refill(&A, FRAME_BYTES, 0);
    piece_watch = 0;
    CHECK(st == STATUS_SUCCESS && slot_equals(s, A.source_bytes, FRAME_BYTES),
          "aperture offset 0x88003040 (not page aligned): the slot equals the source byte for byte");
    CHECK(mm_refused == 0 && made_pieces() == 2 && made_spans() == 0 && mm_logged == 2 &&
          mm_log[0].first == A.source_base / PAGE_SIZE && mm_log[0].pages == MAP_PIECE_PAGES,
          "the unaligned split maps two pieces whole: the first 4,088 pages from the source's first page, none falling back");
    CHECK(made_pages_fit() && made_sizes_positive(), "each mapping is at most 4,088 pages with a positive size field");
    CHECK(made_cover(A.source_base / PAGE_SIZE, 4161),
          "the mappings cover the frame's 4,161 pages once, in order: 4,088 then 73");
    SIZE_T edge = (SIZE_T)MAP_PIECE_PAGES * PAGE_SIZE - (SIZE_T)(A.source_base % PAGE_SIZE);
    bool ends = false;
    for (size_t k = 0; k < piece_count && !ends; k++)
        ends = pieces[k].d == (unsigned char *)P->Cpu[s->First + (edge - 1) / SLOT_PAGE] + (edge - 1) % SLOT_PAGE + 1 - pieces[k].n &&
               pieces[k].n == SLOT_PAGE - 64u;
    CHECK(ends, "a copy piece ends at the map-piece edge, 64 bytes before a slot-page edge (16,320 bytes)");
    CHECK(pieces_in_slot_pages(s), "each copy piece ends at a 16 KiB slot page (no piece crosses one)");
    CHECK(copy_outside_map == 0, "every copy source lies inside its piece's mapping (no copy runs past a mapping's end)");
    CHECK(range_equals(s, A.source_bytes, edge - SLOT_PAGE, edge + SLOT_PAGE),
          "the slot equals the source across the piece boundary (16 KiB each side)");
    CHECK(balanced(), "map and unmap balance: unmaps == maps, none live after the refill");
}

/* P3: a piece that returns no mapping is copied by spans from where the copy stopped, that piece only, counted. */
static void c1p_piece_refused(void)
{
    setup(); A = primary(1, 0, FRAME_BYTES, 2560, 1664);
    CHECK(display_slot(FRAME_BYTES, 0) == 0, "slot 0 handed to the display for a 2560x1664 frame");
    AGXW_STANDARD_SNAPSHOT *s = &P->Snapshots[0];
    canary(s); mm_reset(); mm_refuse_nth = 2; /* the second piece's map returns NULL */
    CHECK(refill(&A, FRAME_BYTES, 0) == STATUS_SUCCESS && slot_equals(s, A.source_bytes, FRAME_BYTES),
          "second piece refused: the refill succeeds and the slot equals the source byte for byte");
    CHECK(mm_refused == 1 && mm_logged >= 2 && mm_log[0].made && mm_log[0].pages == MAP_PIECE_PAGES &&
          !mm_log[1].made && is_piece(1),
          "second piece refused: the first piece is mapped whole (4,088 pages), the second's map returns NULL");
    CHECK(made_pieces() == 1 && made_spans() == 5 && mm_log[2].first == mm_log[0].first + MAP_PIECE_PAGES,
          "second piece refused: only it is copied by 64 KiB spans (5 span maps, from where the first piece stopped)");
#ifdef AGXW_U1B_WHOLE_MAP_FALLBACKS
    CHECK(P->WholeMapFallbacks == 1, "the pool's fallback counter counts the refused piece: 1");
#else
    CHECK(0, "the pool's fallback counter counts the refused piece: 1");
#endif
    CHECK(balanced(), "second piece refused: map and unmap balance, none live after the refill");
    canary(s); mm_reset(); mm_refuse_nth = 1; /* the first piece's map returns NULL */
    CHECK(refill(&A, FRAME_BYTES, 0) == STATUS_SUCCESS && slot_equals(s, A.source_bytes, FRAME_BYTES),
          "first piece refused: the refill succeeds and the slot equals the source byte for byte");
    CHECK(mm_refused == 1 && !mm_log[0].made && is_piece(0) && made_spans() == 256 && made_pieces() == 1 &&
          mm_log[mm_logged - 1].made && mm_log[mm_logged - 1].pages == 72u,
          "first piece refused: it is copied by 256 span maps, then the second piece is mapped whole (72 pages)");
#ifdef AGXW_U1B_WHOLE_MAP_FALLBACKS
    CHECK(P->WholeMapFallbacks == 2, "the pool's fallback counter counts that piece too: 2");
#else
    CHECK(0, "the pool's fallback counter counts that piece too: 2");
#endif
    CHECK(balanced(), "first piece refused: map and unmap balance, none live after the refill");
}

/* P4 (a pin: one whole-frame map checked every PFN before it mapped): an invalid PFN in the last piece fails the
 * refill and the acquire before any piece is mapped or any byte copied. */
static void c1p_bad_pfn_late(void)
{
    setup(); A = primary(1, 0, FRAME_BYTES, 2560, 1664);
    CHECK(display_slot(FRAME_BYTES, 0) == 0, "slot 0 handed to the display, slot 1 left for an acquire");
    AGXW_STANDARD_SNAPSHOT *s0 = &P->Snapshots[0], *s1 = &P->Snapshots[1];
    adapter.AperturePagePfns[A.source_base / PAGE_SIZE + 4159u] = AGXW_APERTURE_INVALID_PFN;
    uint64_t g0 = s0->Generation, g1 = s1->Generation, serial = P->SnapshotSerial;
    canary(s0); canary(s1); mm_reset();
    CHECK(refill(&A, FRAME_BYTES, 0) == STATUS_INVALID_ADDRESS,
          "refill: an invalid PFN at the frame's last page (its last piece) returns STATUS_INVALID_ADDRESS");
    CHECK(slot_untouched(s0, 0), "refill: no byte of the slot written");
    CHECK(mm_calls == 0 && s0->Generation == g0 && P->SnapshotSerial == serial,
          "refill: no map asked for and the generation unchanged");
    AGXW_DISPLAY_PHYSICAL_REFERENCE *refs = calloc(1040, sizeof(*refs));
    SIZE_T n = 0;
    assert(refs);
    mm_reset(); locked = 1;
    NTSTATUS st = AgxwStandardSnapshotAcquireLocked(&adapter, &A, FRAME_BYTES, refs, 1040, &n);
    locked = 0;
    CHECK(st == STATUS_INVALID_ADDRESS && slot_untouched(s1, 0) && mm_calls == 0,
          "acquire: the same invalid PFN returns STATUS_INVALID_ADDRESS, no map asked for, no byte written");
    CHECK(s1->Owner == NULL && s1->References == 0 && s1->Generation == g1 && A.DisplayReferenceCount == 0 &&
          P->SnapshotSerial == serial, "acquire: the slot stays unnamed (no owner, no references, no generation)");
    CHECK(balanced(), "map and unmap balance: unmaps == maps, none live");
    free(refs);
}

/* 29 */
static void c1b_mode0_mid_chunk(void)
{
    setup(); A = primary(1, 0, FRAME_BYTES, 2560, 1664);
    CHECK(display_slot(FRAME_BYTES, 1) == 0, "slot 1 handed to the display for a 2560x1664 frame");
    AGXW_STANDARD_SNAPSHOT *s = &P->Snapshots[1];
    CHECK(s->First % AGXW_G17_PRIMARY_CHUNK_PAGES != 0 &&
          s->First / AGXW_G17_PRIMARY_CHUNK_PAGES != (s->First + s->Pages - 1) / AGXW_G17_PRIMARY_CHUNK_PAGES,
          "mode 0: the slot's First is not a multiple of 256 (mid-chunk) and the slot crosses a chunk edge");
    canary(s); mm_reset(); piece_count = 0; piece_watch = 1;
    NTSTATUS st = refill(&A, FRAME_BYTES, 1);
    piece_watch = 0;
    CHECK(st == STATUS_SUCCESS, "the refill returns STATUS_SUCCESS");
    CHECK(slot_equals(s, A.source_bytes, FRAME_BYTES), "the slot equals the source byte for byte across chunk edges");
    CHECK(pieces_in_slot_pages(s), "each copy piece ends at a 16 KiB slot page (no piece crosses one)");
    CHECK(balanced(), "map and unmap balance: unmaps == maps, none live after the refill");
}

/* ---- U1a (design r2 A6 and B: cases 16-22, 30, 31). Failure modes F-1a-1 a mismatched alias (19), F-1a-2 WC
 * stores still buffered (20), F-1a-3 a refused WC allocation (22), F-1a-4 the parameter read late, twice or as on when
 * absent (16, 18), F-1a-5 alignment (31), F-1a-6 lifetime (22: only the failure path frees), F-1a-7 nothing allocated
 * at a reservation (17), F-1a-8 a reservation larger than the own chunks (30). The record is read from the captured
 * AgxwSnapshotSlotV1 writes, little-endian, design B4's layout. */
#define SLOT_ABSENT 0xFFFFFFFFu
static uint32_t rec(int w, unsigned off) { uint32_t v; memcpy(&v, slot_record[w] + off, 4); return v; }
static bool rec_is(int w, uint32_t requested, uint32_t applied, int32_t status, uint32_t pages, uint32_t own)
{
    return w < slot_writes && rec(w, 0) == 0x5133314au && rec(w, 4) == 1u && rec(w, 8) == 40u &&
           rec(w, 12) == requested && rec(w, 16) == applied && (int32_t)rec(w, 20) == status &&
           rec(w, 24) == pages && rec(w, 28) == own && rec(w, 32) == SLOT_ABSENT && rec(w, 36) == 0u;
}
static void param(bool present, ULONG value) { slot_param_present = present; slot_param = value; }
static bool chunks_are(int from, int to, int cache)
{
    for (int i = from; i <= to; i++) if (chunk_cache[i] != cache) return false;
    return true;
}
static bool pages_in_own_chunks(ULONG slot)
{
    for (SIZE_T i = 0; i < slot_pa_count[slot]; i++) {
        int c = model_pa_chunk(slot_pa[slot][i]);
        if (c <= 32 || chunk_cache[c] != MmWriteCombined) return false;
    }
    return slot_pa_count[slot] != 0;
}
static bool pages_are_pool(ULONG slot)
{
    const AGXW_STANDARD_SNAPSHOT *s = &P->Snapshots[slot];
    for (SIZE_T i = 0; i < slot_pa_count[slot]; i++)
        if (slot_pa[slot][i] != P->Physical[s->First + i]) return false;
    return slot_pa_count[slot] != 0;
}
/* What the DCP reads: the bytes at each slot page's physical address. */
static bool pa_bytes_equal(ULONG slot, const unsigned char *src, SIZE_T length)
{
    for (SIZE_T at = 0; at < length; at += SLOT_PAGE) {
        unsigned char *h = model_pa_host(slot_pa[slot][at / SLOT_PAGE]);
        SIZE_T n = length - at < SLOT_PAGE ? length - at : SLOT_PAGE;
        if (h == NULL || memcmp(h, src + at, n) != 0) return false;
    }
    return true;
}
static void print_record(int w)
{
    printf("RECORD %s %d ", cname, w);
    for (int i = 0; i < SLOT_RECORD_BYTES; i++) printf("%02x", slot_record[w][i]);
    printf("\n");
}

/* 16 */
static void c1a_absent(void)
{
    param(false, 0); setup(); A = primary(1, 0, FRAME_BYTES, 2560, 1664);
    CHECK(chunk_calls == 32 && chunks_are(1, 32, MmNonCached),
          "no parameter: pool init takes only the pool's 32 MmNonCached chunks (no extra contiguous allocation)");
    CHECK(slot_param_reads == 1, "the slot parameter is read once, at pool init");
    CHECK(display_slot(FRAME_BYTES, 0) == 0 && P->Snapshots[0].First == 0 && P->Snapshots[1].First == 1040 &&
          P->Leased == 2080, "the slots come from the pool bitmap (First 0 and 1040, 2080 pages leased)");
    CHECK(pages_are_pool(0), "every slot page's PA is pool->Physical[First + i] (the released expression)");
    canary(&P->Snapshots[0]);
    CHECK(refill(&A, FRAME_BYTES, 0) == STATUS_SUCCESS && slot_equals(&P->Snapshots[0], A.source_bytes, FRAME_BYTES),
          "every slot page's VA is pool->Cpu[First + i]: the refill's bytes are there");
    AGXW_DISPLAY_PHYSICAL_REFERENCE *refs = calloc(1040, sizeof(*refs));
    SIZE_T n = 0;
    bool same = refs != NULL;
    locked = 1;
    same = same && AgxwStandardSnapshotAcquireLocked(&adapter, &A, FRAME_BYTES, refs, 1040, &n) == 0 && n == 1040;
    locked = 0;
    for (SIZE_T i = 0; same && i < n; i++)
        same = refs[i].PhysicalAddress == P->Physical[P->Snapshots[1].First + i];
    CHECK(same, "an acquire's references name pool->Physical[First + i]");
    free(refs);
    CHECK(slot_writes == 2 && rec_is(0, SLOT_ABSENT, 0, 0, 0, 0) && !slot_record_flush[0],
          "AgxwSnapshotSlotV1 at pool init: requested absent, applied 0, status 0, slot_pages 0, not flushed");
    CHECK(rec_is(1, SLOT_ABSENT, 0, 0, 1040, 0) && slot_record_flush[1] && slot_flushes == 1,
          "AgxwSnapshotSlotV1 at the first reservation: slot_pages 1040, applied 0, one ZwFlushKey");
}

/* 17 */
static void c1a_wc(void)
{
    param(true, 1); setup(); A = primary(1, 0, FRAME_BYTES, 2560, 1664);
    CHECK(chunk_calls == 42 && chunks_are(1, 32, MmNonCached) && chunks_are(33, 42, MmWriteCombined) && chunk_live == 42,
          "parameter 1: pool init takes the pool's 32 MmNonCached chunks, then 2 x 5 own chunks MmWriteCombined");
    CHECK(display_slot(FRAME_BYTES, 0) == 0 && display_slot(FRAME_BYTES, 1) == 0,
          "both slots handed to the display for a 2560x1664 frame");
    CHECK(pages_in_own_chunks(0) && pages_in_own_chunks(1) &&
          model_pa_chunk(slot_pa[0][0]) != model_pa_chunk(slot_pa[1][0]),
          "each slot's pages lie in its own write-combined chunks");
    CHECK(P->Leased == 0, "the reservation leases no pool page");
    CHECK(rec_is(0, 1, 0, 0, 0, 1280) && rec_is(1, 1, 1, 0, 1040, 1280) && slot_flushes == 1,
          "AgxwSnapshotSlotV1: requested 1, applied 1 at the first reservation, status 0, own capacity 1280");
    if (slot_writes > 1) print_record(1);
    CHECK(refill(&A, FRAME_BYTES, 0) == STATUS_SUCCESS && pa_bytes_equal(0, A.source_bytes, FRAME_BYTES),
          "a refill's bytes are at the slot pages' physical addresses");
}

/* 18 */
static void c1a_unknown(void)
{
    param(true, 7); setup();
    CHECK(chunk_calls == 32 && chunks_are(1, 32, MmNonCached), "parameter 7: no own chunk is allocated (mode 0)");
    CHECK(display_slot(FRAME_BYTES, 0) == 0 && pages_are_pool(0), "parameter 7: the slots are pool pages (mode 0)");
    CHECK(rec_is(1, 7, 0, STATUS_NOT_SUPPORTED, 1040, 0),
          "AgxwSnapshotSlotV1: requested 7, applied 0, status STATUS_NOT_SUPPORTED (unknown)");
}

/* 19 (its source pin is run-standard.py's, reported under this case) */
static void c1a_no_alias(void)
{
    param(true, 1); setup();
    CHECK(display_slot(FRAME_BYTES, 0) == 0 && display_slot(FRAME_BYTES, 1) == 0, "both slots handed to the display");
    static uint64_t leased[8192];
    ULONG count = 0, first;
    uint64_t pa;
    PVOID cpu;
    while (count < 8192 && AgxwG17PrimaryPoolLease(&adapter, 1, &pa, &cpu, &first) == 0) leased[count++] = pa;
    CHECK(count == 8192, "mode 1: every one of the pool's 8192 pages can be leased (no slot takes one)");
    bool apart = slot_pa_count[0] != 0 && slot_pa_count[1] != 0;
    for (ULONG slot = 0; slot < 2 && apart; slot++)
        for (SIZE_T i = 0; i < slot_pa_count[slot] && apart; i++) {
            int c = model_pa_chunk(slot_pa[slot][i]);
            for (ULONG k = 0; k < count && apart; k++) apart = model_pa_chunk(leased[k]) != c;
        }
    CHECK(apart, "no leased PA lies in a chunk that holds a slot page");
}

/* 20 */
static bool one_dsb_after_last_store(void)
{
    int dsb = 0;
    for (int i = 0; i < bar_n; i++) if (bar[i].k == 'D') dsb++;
    return last_copy_seq != 0 && dsb == 1 && bar_n > 0 && bar[bar_n - 1].k == 'D' && bar[bar_n - 1].seq > last_copy_seq;
}
static void c1a_dsb(void)
{
    param(false, 0); setup(); A = primary(1, 0, FRAME_BYTES, 2560, 1664);
    CHECK(display_slot(FRAME_BYTES, 0) == 0, "mode 0: slot 0 handed to the display");
    uint64_t g = P->Snapshots[0].Generation;
    bar_n = 0; last_copy_seq = 0; barrier_watch = 1;
    NTSTATUS st = refill(&A, FRAME_BYTES, 0);
    barrier_watch = 0;
    CHECK(st == STATUS_SUCCESS && one_dsb_after_last_store() && P->Snapshots[0].Generation == g + 1,
          "mode 0: the refill ends with one DSB SY after its last slot store, then the generation");
    adapter.G17PrimaryPool = NULL; /* a second adapter life, mode 1 */
    param(true, 1); setup(); B = primary(2, 0, FRAME_BYTES, 2560, 1664);
    CHECK(display_slot(FRAME_BYTES, 0) == 0 && pages_in_own_chunks(0), "mode 1: slot 0 in its own chunks");
    g = P->Snapshots[0].Generation;
    bar_n = 0; last_copy_seq = 0; barrier_watch = 1;
    st = refill(&B, FRAME_BYTES, 0);
    barrier_watch = 0;
    CHECK(st == STATUS_SUCCESS && one_dsb_after_last_store() && P->Snapshots[0].Generation == g + 1,
          "mode 1: the refill ends with one DSB SY after its last slot store, then the generation");
}

/* 21 */
static void c1a_chunk_edge(void)
{
    param(true, 1); setup(); A = primary(1, 0, FRAME_BYTES, 2560, 1664);
    CHECK(display_slot(FRAME_BYTES, 0) == 0 && pages_in_own_chunks(0) &&
          model_pa_chunk(slot_pa[0][255]) != model_pa_chunk(slot_pa[0][256]),
          "mode 1: the slot's 1040 pages span its own chunks (an own-chunk edge every 256 pages)");
    CHECK(refill(&A, FRAME_BYTES, 0) == STATUS_SUCCESS, "the refill returns STATUS_SUCCESS");
    CHECK(pa_bytes_equal(0, A.source_bytes, FRAME_BYTES),
          "the bytes at every slot page's physical address equal the source across each own-chunk edge");
}

/* 22 */
static void c1a_alloc_refused(void)
{
    param(true, 1); fail_chunk = 35; /* the third own chunk */
    adapter.G17PrimaryWriteContract = true; cpu_boot.running = true; cpu_state.Boot = &cpu_boot;
    CHECK(AgxwG17InitializePrimaryPool(&adapter) == 0, "pool init still succeeds when an own chunk is refused");
    P = adapter.G17PrimaryPool;
    if (P == NULL) return;
    A = primary(1, 0, FRAME_BYTES, 2560, 1664);
    CHECK(chunk_ptr[33] == NULL && chunk_ptr[34] == NULL && chunks_are(33, 34, MmWriteCombined) && chunk_live == 32,
          "the two own chunks already taken are freed (with MmWriteCombined: the model checks the type)");
    CHECK(rec_is(0, 1, 0, STATUS_INSUFFICIENT_RESOURCES, 0, 0),
          "AgxwSnapshotSlotV1 at pool init: requested 1, applied 0, status STATUS_INSUFFICIENT_RESOURCES");
    CHECK(display_slot(FRAME_BYTES, 0) == 0 && pages_are_pool(0), "the display starts: the slots are the pool's pages");
    CHECK(refill(&A, FRAME_BYTES, 0) == STATUS_SUCCESS && slot_equals(&P->Snapshots[0], A.source_bytes, FRAME_BYTES),
          "a refill copies into the pool slot");
    CHECK(rec_is(1, 1, 0, STATUS_INSUFFICIENT_RESOURCES, 1040, 0) && slot_flushes == 1,
          "AgxwSnapshotSlotV1 at the first reservation keeps applied 0 and the refusal's status");
}

/* 30 */
static void c1a_capacity_short(void)
{
    const SIZE_T length = 1284u * SLOT_PAGE; /* 1284 slot pages per slot, more than the own 1280 */
    param(true, 1); setup(); A = primary(1, 0, length, 2560, 2054);
    CHECK(display_slot(length, 0) == 0 && P->Snapshots[0].Pages == 1284 && pages_are_pool(0),
          "a 1284-page reservation falls back to the pool's slots");
    CHECK(rec_is(1, 1, 0, STATUS_BUFFER_TOO_SMALL, 1284, 1280),
          "AgxwSnapshotSlotV1: applied 0, status STATUS_BUFFER_TOO_SMALL, slot_pages 1284, own capacity 1280");
    CHECK(refill(&A, length, 0) == STATUS_SUCCESS && slot_equals(&P->Snapshots[0], A.source_bytes, length),
          "a refill copies into the pool slot");
}

/* 31 */
static void c1a_alignment(void)
{
    param(true, 1); setup(); A = primary(1, 0, FRAME_BYTES, 2560, 1664);
    CHECK(display_slot(FRAME_BYTES, 0) == 0 && display_slot(FRAME_BYTES, 1) == 0 && pages_in_own_chunks(0) &&
          pages_in_own_chunks(1), "mode 1: both slots in their own chunks");
    bool aligned = true;
    for (ULONG s = 0; s < 2; s++)
        for (SIZE_T i = 0; i < slot_pa_count[s]; i++)
            aligned = aligned && slot_pa[s][i] % SLOT_PAGE == 0 && slot_pa[s][i] < (UINT64_C(1) << 42);
    CHECK(aligned, "every own-chunk slot page PA is 16 KiB aligned and below 2^42 (the model's bases are 4 KiB aligned)");
    CHECK(refill(&A, FRAME_BYTES, 1) == STATUS_SUCCESS && pa_bytes_equal(1, A.source_bytes, FRAME_BYTES),
          "each slot page's CPU address and physical address name the same bytes (one rounding for both)");
}

static const struct { const char *name; void (*run)(void); } cases[] = {
    {"c1a_absent", c1a_absent}, {"c1a_wc", c1a_wc}, {"c1a_unknown", c1a_unknown}, {"c1a_no_alias", c1a_no_alias},
    {"c1a_dsb", c1a_dsb}, {"c1a_chunk_edge", c1a_chunk_edge}, {"c1a_alloc_refused", c1a_alloc_refused},
    {"c1a_capacity_short", c1a_capacity_short}, {"c1a_alignment", c1a_alignment},
    {"c1b_full_frame", c1b_full_frame}, {"c1b_unaligned_offset", c1b_unaligned_offset},
    {"c1b_odd_length", c1b_odd_length}, {"c1b_bad_pfn", c1b_bad_pfn}, {"c1b_map_refused", c1b_map_refused},
    {"c1b_one_map", c1b_one_map}, {"c1b_mode0_mid_chunk", c1b_mode0_mid_chunk},
    {"c1p_two_pieces", c1p_two_pieces}, {"c1p_unaligned_split", c1p_unaligned_split},
    {"c1p_piece_refused", c1p_piece_refused}, {"c1p_bad_pfn_late", c1p_bad_pfn_late},
};

int main(int argc, char **argv)
{
    for (size_t i = 0; argc == 2 && i < sizeof(cases) / sizeof(cases[0]); i++) {
        if (strcmp(argv[1], cases[i].name) != 0) continue;
        cname = cases[i].name;
        cases[i].run();
        printf("CASE %s %s | checks=%u\n", cfailed ? "FAIL" : "PASS", cname, cchecks);
        return cfailed;
    }
    fprintf(stderr, "usage: r1fast <case>\n");
    return 2;
}
