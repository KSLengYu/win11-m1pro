/* SPDX-License-Identifier: MIT */
/* FP16 with the state SET: the actual standard-primary present path
 * (AgxwStandardCddLocked: the CPU CDD copy into the CPU-visible primary) and
 * the actual DCP snapshot (AgxwStandardSnapshotAcquireLocked), extracted by
 * run-no-producer.py exactly as run-standard.py does, complete on an adapter
 * whose J813NoGpuProducer is set; the actual gate on the same adapter still
 * refuses a render submit. Windows PFN/CPU maps modeled (standard-shim.h,
 * copied with the two adapter fields appended). */
#include "actual.h"
#include "agxw_unified_admission.h"
#include "agxw_unified_noprod.h"
/* agxw_agx3_boot.h collides with the standard shim; run-no-producer.py reads
 * the two values from it and passes them in. */
#define AGXW_G17_DDI_SUBMIT NP_DDI_SUBMIT
#define AGXW_G17_REASON_NO_PRODUCER NP_REASON_NO_PRODUCER
typedef uint16_t NP_USHORT;
typedef uint64_t NP_ULONGLONG;
#define USHORT NP_USHORT
#define ULONGLONG NP_ULONGLONG
#ifndef STATUS_NOT_SUPPORTED
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BB)
#endif
struct agxw_submit_private;
static unsigned journal_count;
static USHORT journal_reason;
static void AgxwG17RenderJournal(PAGXW_ADAPTER a, USHORT d, USHORT r, LONG s, ULONG w, ULONGLONG x)
{
    (void)a; (void)d; (void)s; (void)w; (void)x;
    journal_count++;
    journal_reason = r;
}
/* Model of the owner predicate (the actual one runs in np-gate-e2e). */
static BOOLEAN AgxwIsUnifiedOwner(const ADAPTER *a) { return a->J813UnifiedOwnerModel; }
#include "gate.inc"

static unsigned checks;
#define CHECK(c, s) do { if (!(c)) { fprintf(stderr, "FAIL %s\n", s); exit(1); } printf("PASS %s\n", s); checks++; } while (0)
static ALLOC make(bool primary, unsigned id)
{
    ALLOC a = {0};
    a.Adapter = &adapter; a.Width = 2560; a.Height = 1664; a.Format = D3DDDIFMT_A8R8G8B8;
    a.Plan.flags = AGXW_ALLOC_SHAREABLE | (primary ? AGXW_ALLOC_PRIMARY : AGXW_ALLOC_WRITEBACK);
    a.Plan.cpu_visible = a.Plan.shareable = 1; a.Plan.primary = primary; a.Plan.cached = !primary;
    a.Plan.allocation_size = 17039360; a.ShadowPageCount = 1040;
    a.source_base = 0x80000000ull + (uint64_t)id * 0x4000000; a.mapped = true;
    a.source_bytes = calloc(1, a.Plan.allocation_size);
    assert(a.source_bytes);
    return a;
}
static void bind(ALLOC *a)
{
    for (SIZE_T i = 0; i < a->ShadowPageCount; i++) {
        PAGXW_ALLOCATION_FALLBACK_RECORD r = &a->FallbackRecords[i];
        r->State = 2; r->Page.bound = 1; r->Page.source_count = 4;
        r->Alias.CacheType = MmWriteCombined; r->Alias.Mdl->cpu = a->source_bytes + i * 16384;
        for (int j = 0; j < 4; j++) {
            r->Page.source_pa[j] = a->source_base + i * 16384 + j * 4096;
            r->Alias.Mdl->pfns[j] = r->Page.source_pa[j] / 4096;
        }
        r->Lookup.Allocation = a; r->Lookup.Record = r; r->Lookup.PageIndex = i;
        r->Lookup.Generation = i + 1; r->Lookup.PhysicalAddress = r->Backing.PhysicalPages[0];
    }
}
static unsigned char snapshot_byte(AGXW_DISPLAY_PHYSICAL_REFERENCE *r, SIZE_T i)
{
    AGXW_G17_PRIMARY_POOL *p = adapter.G17PrimaryPool;
    AGXW_STANDARD_SNAPSHOT *s = r->Record;
    return ((unsigned char *)p->Cpu[s->First + i / 16384])[i % 16384];
}

int main(void)
{
    static const LONG zero[AGXW_UNIFIED_NP_KINDS];
    adapter.J813UnifiedOwnerModel = 1; /* the unified owner, and */
    adapter.J813NoGpuProducer = 1; /* the state, set before anything below */
    adapter.G17PrimaryWriteContract = true; cpu_boot.running = true; cpu_state.Boot = &cpu_boot;
    CHECK(AgxwG17InitializePrimaryPool(&adapter) == 0, "primary pool initialized with the state set");
    ALLOC primary = make(true, 1), shadow = make(false, 4);
    CHECK(AgxwMemoryFallbackRecordsProvision(&adapter, 1040, &primary, false, true, 1,
                                             &primary.FallbackRecords) == 0 &&
              AgxwStandardSnapshotsReserve(&adapter, 1040) == 0,
          "standard primary provisioned and DCP snapshots reserved with the state set");
    bind(&primary);
    RECT rect = {0, 0, 2560, 1664};
    AGXW_DISPLAY_ALLOCATION_VIEW view = {0};
    memset(shadow.source_bytes, 0x5a, shadow.Plan.allocation_size);
    locked = 1;
    CHECK(AgxwStandardCddLocked(&adapter, &shadow, &primary, &rect, 1, &rect, &rect, 0, false, &view) == 0 &&
              view.Allocation == &primary &&
              !memcmp(shadow.source_bytes, primary.source_bytes, shadow.Plan.allocation_size),
          "CDD present copy (shadow to primary, CPU) completes byte-exact with the state set");
    primary.DisplayReferenceCount--; view.Allocation = NULL;
    AGXW_DISPLAY_PHYSICAL_REFERENCE *r = calloc(1040, sizeof(*r));
    SIZE_T n = 0;
    CHECK(AgxwStandardSnapshotAcquireLocked(&adapter, &primary, primary.Plan.allocation_size, r, 1040, &n) == 0 &&
              n == 1040 && snapshot_byte(r, 0) == 0x5a && snapshot_byte(r, 17039359) == 0x5a,
          "the presented frame becomes an exact DCP snapshot with the state set");
    AgxwDereferenceDisplayPhysicalPagesLocked(&adapter, r, 1040);
    CHECK(!memcmp(adapter.J813NoProducerRefused, zero, sizeof(zero)) && journal_count == 0,
          "the present path never reached the gate: nothing counted, nothing journaled");
    locked = 0;
    {
        uint8_t render[8] = {0};
        NTSTATUS g = AgxwUnifiedNoProducerRefuse(&adapter, render, 8u, NULL, 0u, 1u);
        CHECK(g == STATUS_NOT_SUPPORTED && adapter.J813NoProducerRefused[AGXW_UNIFIED_NP_RENDER] == 1 &&
                  journal_reason == AGXW_G17_REASON_NO_PRODUCER,
              "the same adapter refuses a render submit: the state was really set");
    }
    printf("WORKFLOW PASS checks=%u\n", checks);
    return 0;
}
