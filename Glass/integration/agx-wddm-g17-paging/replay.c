/* SPDX-License-Identifier: MIT */
/*
 * J813 G17 paging replay through the production DxgkDdiBuildPagingBuffer
 * (AgxwBuildPagingBuffer), on ARM64 under QEMU TCG. The whole miniport is
 * linked (build-macos.sh's source list) except the G17 firmware session
 * (km/AppleAgxWddmUnifiedGpu.c), which this file replaces with a retained, running,
 * hardware-free session. Kernel services are kstubs.c.
 *
 * The adapter is brought up by the same calls AddDevice and the G17 render
 * start make (paging state, UAT, queue backend, profile selection,
 * AgxwG17RenderInitialize), then every process, device, context and
 * allocation comes from the real DDIs. Each case states the hardware-table
 * result it expects; the hardware twin is read back from the adapter's own
 * page-table shadow, and everything the driver persisted is read back from
 * the replay registry.
 *
 * REPLAY_BASELINE builds only the recorded update's replay, for the tree
 * before the fix (aa53e1c), where it must be refused with detail 11.
 */
#include "AppleAgxWddm.h"
#include "agxw_agx3_boot.h"
#include "agxw_agx3_job.h"
#include "agxw_agx3_refusal.h"
#include "agxw_paging.h"
#include "agxw_direct_binding.h"
#include "agx_uat.h"
#include "replay.h"

NTSTATUS AgxwCreateContext(HANDLE hDevice, DXGKARG_CREATECONTEXT *pCreateContext);

#define REASON_SINGLE_PAGE 38u
#define REASON_PAGING_DROPPED 39u
#define REASON_BINDS_DROPPED 40u

static unsigned checks, failures;
static const char *current_case = "setup";
static unsigned case_failures;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
        case_failures++;
        kx_say("FAIL ");
        kx_say(current_case);
        kx_say(": ");
        kx_say(what);
        kx_say("\n");
    }
}

static void begin_case(const char *name)
{
    current_case = name;
    case_failures = 0;
}

static void end_case(const char *row, const char *verdict_detail)
{
    kx_say(case_failures == 0 ? "CASE PASS " : "CASE FAIL ");
    kx_say(current_case);
    kx_say(" | ");
    kx_say(row);
    if (verdict_detail != NULL) {
        kx_say(" | ");
        kx_say(verdict_detail);
    }
    kx_say("\n");
}

static void note_hex(const char *what, uint64_t v)
{
    kx_say("  ");
    kx_say(what);
    kx_say("=0x");
    kx_hex(v, 16);
    kx_say("\n");
}

/* ---- the G17 session (replaces km/AppleAgxWddmUnifiedGpu.c) ---------------------------- */

static struct {
    struct agxw_g17_boot boot;
    PVOID render;
    uint8_t gfx[256];
    /* 0.19.20.0: TTBAT and the hand-off lock, so a device's root can be
     * published (AgxwG17RenderSetRootLocked) for the compute routing case. */
    uint8_t ttbs[0x4000] __attribute__((aligned(0x1000)));
    uint8_t handoff[0x4000] __attribute__((aligned(0x1000)));
} session;

static void session_barrier(void *c) { (void)c; }
static void session_tlbi(void *c) { (void)c; }

struct agxw_g17_boot *AgxwG17SessionBoot(PAGXW_ADAPTER Adapter)
{
    return Adapter != NULL && Adapter->G17Session == &session ? &session.boot : NULL;
}
const uint8_t *AgxwG17SessionGfxData(PAGXW_ADAPTER Adapter)
{
    return Adapter != NULL && Adapter->G17Session == &session ? session.gfx : NULL;
}
PVOID *AgxwG17SessionRenderSlot(PAGXW_ADAPTER Adapter)
{
    return Adapter != NULL && Adapter->G17Session == &session ? &session.render : NULL;
}
BOOLEAN AgxwG17SessionJobOps(PAGXW_ADAPTER Adapter, struct agxw_g17_job_ops *Ops)
{
    if (Adapter == NULL || Ops == NULL)
        return FALSE;
    RtlZeroMemory(Ops, sizeof(*Ops));
    return TRUE;
}
PUCHAR AgxwG17SessionAllocate(SIZE_T Size, BOOLEAN WriteCombined, uint64_t *Physical)
{
    PUCHAR p = (PUCHAR)kx_alloc_pages(Size);
    (void)WriteCombined;
    if (Physical != NULL)
        *Physical = (uint64_t)(ULONG_PTR)p;
    return p;
}
VOID AgxwG17SessionTlbiAll(VOID) {}
VOID AgxwG17SessionPersistJob(PAGXW_ADAPTER Adapter, struct agxw_g17_job *Job, LONG Result)
{
    (void)Adapter, (void)Job, (void)Result;
}
VOID AgxwG17SessionStartPrewarm(PAGXW_ADAPTER Adapter) { (void)Adapter; }
VOID AgxwG17SessionPoolRefill(PAGXW_ADAPTER Adapter) { (void)Adapter; }
VOID AgxwG17SessionPoolCounters(PAGXW_ADAPTER Adapter, AGXW_G17_POOL_COUNTERS *Counters)
{
    (void)Adapter;
    RtlZeroMemory(Counters, sizeof(*Counters));
}
BOOLEAN AgxwG17SessionPrewarmQuiesce(PAGXW_ADAPTER Adapter) { (void)Adapter; return TRUE; }
VOID AgxwG17PublishParams(PAGXW_ADAPTER Adapter) { (void)Adapter; }
NTSTATUS AgxwG17ConsumeRenderArm(PAGXW_ADAPTER Adapter) { (void)Adapter; return STATUS_UNSUCCESSFUL; }
/* The session functions the driver gained after this replay was written (the unified arm, the retained stop, the
 * KMD wait record). No replayed path reaches them; each ends the run as FAIL if one ever does. */
NTSTATUS AgxwG17ConsumeUnifiedArm(PAGXW_ADAPTER Adapter) { (void)Adapter; kx_unexpected("AgxwG17ConsumeUnifiedArm"); }
NTSTATUS AgxwG17SessionStopRetained(PAGXW_ADAPTER Adapter) { (void)Adapter; kx_unexpected("AgxwG17SessionStopRetained"); }
VOID AgxwG17PersistKmdWaits(PAGXW_ADAPTER Adapter) { (void)Adapter; kx_unexpected("AgxwG17PersistKmdWaits"); }
struct agxw_kmd_wait_record *AgxwKmdWaitRecord(PAGXW_ADAPTER Adapter) { (void)Adapter; kx_unexpected("AgxwKmdWaitRecord"); }
NTSTATUS AgxwG17BootSession(PAGXW_ADAPTER Adapter, const DXGKRNL_INTERFACE *I)
{
    (void)Adapter, (void)I;
    return STATUS_UNSUCCESSFUL;
}
NTSTATUS AgxwG17StartDevice(PAGXW_ADAPTER Adapter, const DXGKRNL_INTERFACE *I)
{
    (void)Adapter, (void)I;
    return STATUS_UNSUCCESSFUL;
}

/* ---- dxgkrnl callbacks the driver makes -------------------------------------------- */

static ULONG reserve_calls;
static NTSTATUS APIENTRY cb_reserve(HANDLE h, DXGKARGCB_RESERVEGPUVIRTUALADDRESSRANGE *a)
{
    (void)h;
    reserve_calls++;
    a->StartVirtualAddress = a->BaseAddress;
    return STATUS_SUCCESS;
}

/* ---- adapter bring-up (AddDevice + the G17 render start, minus hardware) ---------- */

static PAGXW_ADAPTER adapter;
static UCHAR fake_pdo[512];

static void bring_up(void)
{
    NTSTATUS status;

    adapter = (PAGXW_ADAPTER)kx_alloc_pages(sizeof(AGXW_ADAPTER));
    adapter->PhysicalDeviceObject = (PDEVICE_OBJECT)fake_pdo;
    adapter->ApertureSegmentSize = (SIZE_T)AGXW_APERTURE_SEGMENT_SIZE;
    adapter->TunableDiagnosticsLevel = (LONG)AGXW_DIAG_LEVEL_OFF;
    InitializeListHead(&adapter->BackingPoolElasticList);
    ExInitializePushLock(&adapter->DeviceLock);
    KeInitializeSpinLock(&adapter->LegacySchedulerLock);
    ExInitializeFastMutex(&adapter->DxgkInterruptSynchronizeMutex);
    AgxwCompletionInitializeDeferred(adapter);
    AgxwSubmitFenceDependencyInitialize(adapter);
    agxw_completion_store_init(&adapter->CompletionStore);
    agxw_hardware_state_init(&adapter->HardwareState);
    agxw_lifecycle_init(&adapter->Lifecycle);
    agxw_vm_table_init(&adapter->VmTable);
    agxw_context_table_init(&adapter->ContextTable);
    status = AgxwInitializePagingState(adapter);
    check(NT_SUCCESS(status), "AgxwInitializePagingState");
    status = AgxwInitializeQueueBackend(adapter);
    check(NT_SUCCESS(status), "AgxwInitializeQueueBackend");
    AgxwInitializeUserUat(adapter);
    AgxwInitializeContext0(adapter);
    AgxwInitializeFirmwareHandoff(adapter);
    AgxwInitializeHardwareBackend(adapter);

    adapter->StartMode = AGXW_START_MODE_G17_RENDER;
    check(agxw_start_policy_for_mode(adapter->StartMode, &adapter->StartPolicy) == 0,
          "start policy");
    kx_preset_dword(L"AgxwDiagnosticHardwareProfile", AGXW_PROFILE_J813);
    status = AgxwSelectHardwareProfile(adapter);
    check(NT_SUCCESS(status), "AgxwSelectHardwareProfile J813");
    adapter->DxgkInterface.DeviceHandle = (HANDLE)0x1234;
    adapter->DxgkInterface.DxgkCbReserveGpuVirtualAddressRange = cb_reserve;
    adapter->DxgkInterfaceSize = sizeof(adapter->DxgkInterface);

    session.boot.running = 1;
    session.boot.config.regions[AGXW_G17_REGION_TTBS].cpu = session.ttbs;
    session.boot.config.regions[AGXW_G17_REGION_TTBS].physical = (uint64_t)(ULONG_PTR)session.ttbs;
    session.boot.config.regions[AGXW_G17_REGION_TTBS].size = sizeof(session.ttbs);
    session.boot.config.regions[AGXW_G17_REGION_HANDOFF].cpu = session.handoff;
    session.boot.config.regions[AGXW_G17_REGION_HANDOFF].physical = (uint64_t)(ULONG_PTR)session.handoff;
    session.boot.config.regions[AGXW_G17_REGION_HANDOFF].size = sizeof(session.handoff);
    session.boot.ops.barrier = session_barrier;
    session.boot.ops.tlbi_all = session_tlbi;
    adapter->G17Session = &session;
    status = AgxwG17RenderInitialize(adapter);
    check(NT_SUCCESS(status), "AgxwG17RenderInitialize");
    adapter->HardwarePrepared = TRUE;
    adapter->FirmwareBooted = TRUE;
    adapter->Started = TRUE;
    kx_pump();
    check(AgxwIsG17Render(adapter), "adapter is a G17 render adapter");
}

/* ---- DDI helpers ------------------------------------------------------------------- */

static ULONG next_dxgk_process = 0x100;

/* 0.19.18.0 K1: every driver object the DDIs hand out, for
 * no_kernel_pointer_persisted. */
static uint64_t replay_pointers[512];
static ULONG replay_pointer_count;
static void replay_remember_pointer(const void *p)
{
    if (p != NULL && replay_pointer_count < sizeof(replay_pointers) / sizeof(replay_pointers[0]))
        replay_pointers[replay_pointer_count++] = (uint64_t)(ULONG_PTR)p;
}

static HANDLE create_process(BOOLEAN system)
{
    DXGKARG_CREATEPROCESS a;
    ULONG pasid = 0;
    RtlZeroMemory(&a, sizeof(a));
    a.hDxgkProcess = (HANDLE)(ULONG_PTR)(next_dxgk_process++);
    a.NumPasid = 1;
    a.pPasid = &pasid;
    a.Flags.SystemProcess = system ? 1u : 0u;
    NTSTATUS s = AgxwCreateProcess(adapter, &a);
    kx_pump();
    if (!NT_SUCCESS(s))
        note_hex("CreateProcess status", (uint32_t)s);
    check(NT_SUCCESS(s) && a.hKmdProcess != NULL, "CreateProcess");
    replay_remember_pointer(a.hKmdProcess);
    return a.hKmdProcess;
}

static HANDLE create_device(HANDLE process)
{
    DXGKARG_CREATEDEVICE a;
    RtlZeroMemory(&a, sizeof(a));
    a.hKmdProcess = process;
    a.Pasid = 0;
    NTSTATUS s = AgxwCreateDevice(adapter, &a);
    kx_pump();
    check(NT_SUCCESS(s) && a.hDevice != NULL, "CreateDevice");
    replay_remember_pointer(a.hDevice);
    return a.hDevice;
}

static HANDLE create_context(HANDLE device)
{
    DXGKARG_CREATECONTEXT a;
    struct agxw_context_private p;
    RtlZeroMemory(&a, sizeof(a));
    RtlZeroMemory(&p, sizeof(p));
    p.version = AGXW_CONTEXT_PRIVATE_VERSION;
    p.struct_size = sizeof(p);
    p.usc_exec_base = UINT64_C(0x10000000000);
    a.NodeOrdinal = AGXW_NODE_3D;
    a.EngineAffinity = 1;
    a.Flags.Value = 1u << 2; /* VirtualAddressing */
    a.pPrivateDriverData = &p;
    a.PrivateDriverDataSize = sizeof(p);
    NTSTATUS s = AgxwCreateContext(device, &a);
    kx_pump();
    check(NT_SUCCESS(s) && a.hContext != NULL, "CreateContext");
    replay_remember_pointer(a.hContext);
    return a.hContext;
}

static HANDLE create_allocation_flags(HANDLE device, uint64_t size, uint32_t flags)
{
    DXGKARG_CREATEALLOCATION a;
    DXGK_ALLOCATIONINFO info;
    struct agxw_alloc_private p;
    RtlZeroMemory(&a, sizeof(a));
    RtlZeroMemory(&info, sizeof(info));
    RtlZeroMemory(&p, sizeof(p));
    p.version = AGXW_ALLOC_PRIVATE_VERSION;
    p.struct_size = sizeof(p);
    p.size = size;
    p.flags = flags;
    p.align_log2 = 16;
    info.pPrivateDriverData = &p;
    info.PrivateDriverDataSize = sizeof(p);
    (void)device;
    a.NumAllocations = 1;
    a.pAllocationInfo = &info;
    NTSTATUS s = AgxwCreateAllocation(adapter, &a);
    kx_pump();
    check(NT_SUCCESS(s) && info.hAllocation != NULL, "CreateAllocation");
    replay_remember_pointer(info.hAllocation);
    return info.hAllocation;
}

static HANDLE create_allocation(HANDLE device, uint64_t size)
{
    return create_allocation_flags(device, size, 0u);
}

struct client {
    HANDLE process, device, context;
    uint32_t vm;
};

static struct client new_client(void)
{
    struct client c;
    c.process = create_process(FALSE);
    c.device = create_device(c.process);
    c.context = create_context(c.device);
    c.vm = c.device != NULL ? ((PAGXW_DEVICE)c.device)->VmId : 0u;
    return c;
}

/* One 16 KiB VidMm leaf table: the canonical copy VidMm owns. */
static UINT64 *new_leaf(void) { return (UINT64 *)kx_alloc_pages(0x4000); }

static UINT64 *twin_of(const UINT64 *canonical)
{
    for (ULONG i = 0; i < adapter->PageTableShadowCapacity; i++) {
        PAGXW_PAGE_TABLE_SHADOW s = &adapter->PageTableShadows[i];
        if (s->InUse && s->CanonicalPhysicalAddress == (uint64_t)(ULONG_PTR)canonical)
            return (UINT64 *)s->HardwareCpuAddress;
    }
    return NULL;
}

static DXGK_PTE ptes[8192];
static UCHAR dma[0x2000] __attribute__((aligned(0x1000)));

static void ptes_clear(void) { RtlZeroMemory(ptes, sizeof(ptes)); }
static void pte_set(UINT i, uint64_t pa, int ro)
{
    ptes[i].Flags = 0;
    ptes[i].Valid = 1;
    ptes[i].ReadOnly = ro ? 1 : 0;
    ptes[i].NoExecute = 1;
    ptes[i].PageAddress = pa >> 12;
}
static void ptes_linear(UINT n, uint64_t pa, int ro)
{
    ptes_clear();
    for (UINT i = 0; i < n; i++)
        pte_set(i, pa + (uint64_t)i * 0x1000u, ro);
}
static void ptes_cycle(UINT n, uint64_t pa, int ro)
{
    ptes_clear();
    for (UINT i = 0; i < n; i++)
        pte_set(i, pa + (uint64_t)(i % 4u) * 0x1000u, ro);
}

struct upd {
    UINT level, start, count, flags;
    HANDLE process, allocation;
    uint64_t offset, protection, va;
    UINT64 *table;
};

static NTSTATUS last_status;
static NTSTATUS upt(const struct upd *u)
{
    DXGKARG_BUILDPAGINGBUFFER b;
    RtlZeroMemory(&b, sizeof(b));
    b.Operation = DXGK_OPERATION_UPDATE_PAGE_TABLE;
    b.pDmaBuffer = dma;
    b.DmaSize = 0x1000;
    b.UpdatePageTable.PageTableLevel = u->level;
    b.UpdatePageTable.hAllocation = u->allocation;
    b.UpdatePageTable.PageTableAddress.CpuVirtual = u->table;
    b.UpdatePageTable.pPageTableEntries = ptes;
    b.UpdatePageTable.StartIndex = u->start;
    b.UpdatePageTable.NumPageTableEntries = u->count;
    *(UINT *)&b.UpdatePageTable.Flags = u->flags;
    b.UpdatePageTable.DriverProtection = u->protection;
    b.UpdatePageTable.AllocationOffsetInBytes = u->offset;
    b.UpdatePageTable.hProcess = u->process;
    b.UpdatePageTable.UpdateMode = DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
    b.UpdatePageTable.FirstPteVirtualAddress = u->va;
    last_status = AgxwBuildPagingBuffer(adapter, &b);
    if (kx_pushlocks_held != 0 || kx_critical != 0 || kx_irql != PASSIVE_LEVEL)
        check(0, "BuildPagingBuffer returned with a lock held");
    kx_pump();
    return last_status;
}

/* The AGX PTE the KMD must write for four contiguous 4 KiB pages at pa. */
static uint64_t expect_pte(uint64_t pa, int ro)
{
    struct agxw_dxgk_pte g[4];
    uint64_t out = 0;
    RtlZeroMemory(g, sizeof(g));
    for (int i = 0; i < 4; i++) {
        g[i].valid = 1;
        g[i].read_only = ro ? 1 : 0;
        g[i].no_execute = 1;
        g[i].page_address = pa + (uint64_t)i * 0x1000u;
    }
    if (agxw_pte_group_coalesce(g, 4, 0, &out) != 0)
        return UINT64_MAX;
    return out;
}

static int pte_is_readonly(uint64_t pte)
{
    struct ntasi_agx_uat_prot got, ro;
    uint64_t pa;
    if (ntasi_agx_uat_pte_decode(&ntasi_agx_uat_params_g13g14, pte, &pa, &got) !=
            NTASI_AGX_UAT_OK ||
        ntasi_agx_uat_user_protection(true, false, &ro) != NTASI_AGX_UAT_OK)
        return 0;
    return got.ap == ro.ap && got.uxn == ro.uxn && got.pxn == ro.pxn && got.os == ro.os;
}

static int range_eq(const UINT64 *t, UINT first, UINT n, uint64_t v)
{
    if (t == NULL)
        return 0;
    for (UINT i = first; i < first + n; i++)
        if (t[i] != v)
            return 0;
    return 1;
}

static int range_linear(const UINT64 *t, UINT first, UINT n, uint64_t pa, int ro)
{
    if (t == NULL)
        return 0;
    for (UINT i = 0; i < n; i++)
        if (t[first + i] != expect_pte(pa + (uint64_t)i * 0x4000u, ro))
            return 0;
    return 1;
}

/* ---- read-back of what the driver persisted ---------------------------------------- */

static int reg_dword(const WCHAR *name, ULONG *v)
{
    struct kx_value *x = kx_find_value(name);
    if (x == NULL || x->type != REG_DWORD || x->size != 4)
        return 0;
    memcpy(v, x->data, 4);
    return 1;
}

static ULONG reg_or(const WCHAR *name, ULONG dflt)
{
    ULONG v;
    return reg_dword(name, &v) ? v : dflt;
}

static const struct agxw_g17_ddi_journal *journal(void)
{
    struct kx_value *x = kx_find_value(L"AgxwDdiJournal");
    if (x == NULL || x->size != sizeof(struct agxw_g17_ddi_journal))
        return NULL;
    return (const struct agxw_g17_ddi_journal *)x->data;
}

static uint32_t journal_total(void)
{
    const struct agxw_g17_ddi_journal *j = journal();
    return j != NULL ? j->total : 0u;
}

/* The newest persisted entry with this ddi/reason recorded after `since`. */
static const struct agxw_g17_ddi_entry *journal_find(uint16_t ddi, uint16_t reason,
                                                     uint32_t since)
{
    const struct agxw_g17_ddi_journal *j = journal();
    const struct agxw_g17_ddi_entry *best = NULL;
    if (j == NULL)
        return NULL;
    for (uint32_t i = 0; i < AGXW_G17_DDI_JOURNAL_ENTRIES; i++) {
        const struct agxw_g17_ddi_entry *e = &j->entries[i];
        if (e->seq >= since && e->seq < j->total && e->ddi == ddi && e->reason == reason &&
            (best == NULL || e->seq > best->seq))
            best = e;
    }
    return best;
}

static uint32_t journal_count(uint16_t ddi, uint16_t reason, uint32_t since)
{
    const struct agxw_g17_ddi_journal *j = journal();
    uint32_t n = 0;
    if (j == NULL)
        return 0;
    for (uint32_t i = 0; i < AGXW_G17_DDI_JOURNAL_ENTRIES; i++) {
        const struct agxw_g17_ddi_entry *e = &j->entries[i];
        if (e->seq >= since && e->seq < j->total && e->ddi == ddi && e->reason == reason)
            n++;
    }
    return n;
}

/* ---- H-U2 (0.20.3.0 design A0): DxgkDdiQueryAdapterInfo and the per-value counters ------ */

/* ZwSetValueKey calls for this value name, and ZwFlushKey calls made while it was the value last written. */
static ULONG reg_writes(const WCHAR *name)
{
    struct kx_value *x = kx_find_value(name);
    return x != NULL ? x->writes : 0u;
}
static ULONG reg_flushes(const WCHAR *name)
{
    struct kx_value *x = kx_find_value(name);
    return x != NULL ? x->flushes : 0u;
}

/* The replay calls each DDI by its production function and captures no DDI table (DxgkInitialize is a trap,
 * kstubs.c). The table's QueryAdapterInfo entry is AppleAgxWddm.c's static AgxwQueryAdapterInfoDdi: it returns
 * STATUS_DEVICE_NOT_READY unless the adapter is Started and its start policy answers capability queries, then calls
 * AgxwQueryAdapterInfo. So the driver checks those two guards on the replay's started adapter and calls
 * AgxwQueryAdapterInfo with a caller-chosen type and buffer. */
static ULONG qai_guard_failures;
static NTSTATUS qai(UINT type, void *out, UINT size)
{
    DXGKARG_QUERYADAPTERINFO q;
    NTSTATUS s;

    RtlZeroMemory(&q, sizeof(q));
    q.Type = (DXGK_QUERYADAPTERINFOTYPE)type;
    q.pOutputData = out;
    q.OutputDataSize = size;
    if (!adapter->Started || adapter->StartPolicy.answer_capability_queries == 0u)
        qai_guard_failures++;
    s = AgxwQueryAdapterInfo(adapter, &q);
    kx_pump();
    return s;
}

static UINT next_fence = 1;
static NTSTATUS submit(HANDLE context)
{
    DXGKARG_SUBMITCOMMANDVIRTUAL s;
    static UCHAR priv[512];
    RtlZeroMemory(&s, sizeof(s));
    RtlZeroMemory(priv, sizeof(priv));
    s.hContext = context;
    s.NodeOrdinal = AGXW_NODE_3D;
    s.DmaBufferVirtualAddress = UINT64_C(0x4000000000);
    s.DmaBufferSize = (UINT)sizeof(struct agxw_dma_header) + 64u;
    s.pDmaBufferPrivateData = priv;
    s.DmaBufferPrivateDataSize = (UINT)sizeof(struct agxw_submit_private);
    s.DmaBufferUmdPrivateDataSize = (UINT)sizeof(struct agxw_submit_private);
    s.SubmissionFenceId = next_fence++;
    NTSTATUS st = AgxwSubmitCommandVirtual(adapter, &s);
    kx_pump();
    return st;
}

/* ---- the recorded update (boot 105/106): both pieces of the 32 MiB fill --------------- */

#define FILL_VA UINT64_C(0x5BFDF50000)
#define FILL_LEAF_LOWER UINT64_C(0x5BFC000000)
#define FILL_LEAF_UPPER UINT64_C(0x5BFE000000)
#define ZERO_BO_PA UINT64_C(0x70000000)
#define STATUS_ALLOCATION_BUSY ((NTSTATUS)0xC01E0102L)

static struct client hk;  /* the Honeykrisp process of the boot-105 record */
static HANDLE zero_bo;
static UINT64 *hk_lower, *hk_upper;

static void replay_pieces(void)
{
    struct upd u;
    uint64_t ro = expect_pte(ZERO_BO_PA, 1);

    hk = new_client();
    zero_bo = create_allocation(hk.device, 0x10000);
    hk_lower = new_leaf();
    hk_upper = new_leaf();

    /* Lower piece: op 11, level 0, StartIndex 8016, 176 x 4 KiB, flags 2
     * (InitialUpdate), hAllocation = zero BO, DriverProtection 1, size 0x10000,
     * read-only, entries 4-7 == 0-3. */
    begin_case("replay_lower_piece");
    uint32_t since = journal_total();
    ptes_cycle(176, ZERO_BO_PA, 1);
    check(ptes[4].PageAddress == ptes[0].PageAddress && ptes[7].PageAddress == ptes[3].PageAddress,
          "input is a repeating 4-PFN cycle");
    RtlZeroMemory(&u, sizeof(u));
    u.level = 0, u.start = 8016, u.count = 176, u.flags = 2;
    u.process = hk.process, u.allocation = zero_bo, u.offset = 0;
    u.protection = AGXW_VAPROT_SINGLE_PAGE, u.va = FILL_VA, u.table = hk_lower;
    NTSTATUS s = upt(&u);
    UINT64 *tw = twin_of(hk_lower);
    kx_say("  status=0x");
    kx_hex((uint32_t)s, 8);
    kx_say(" detail=");
    kx_dec((uint64_t)adapter->PagingFailureDetail);
    kx_say(" internal=0x");
    kx_hex((uint32_t)adapter->PagingFailureStatus, 8);
    kx_say("\n");
#ifdef REPLAY_BASELINE
    check(s == STATUS_ALLOCATION_BUSY, "refused with ALLOCATION_BUSY (the 0x10E/0xB status)");
    check(adapter->PagingFailureDetail == 11, "detail 11 (ALLOCATION_RANGE)");
    check(adapter->PagingFailureStatus == STATUS_INVALID_PARAMETER, "internal INVALID_PARAMETER");
    check(range_eq(hk_lower, 2004, 44, 0), "canonical untouched");
    check(tw == NULL || range_eq(tw, 2004, 44, 0), "hardware twin untouched");
    end_case("replay lower piece (baseline)", "REFUSED detail 11");
#else
    check(s == STATUS_SUCCESS, "applied");
    check(tw != NULL, "hardware twin exists");
    check(range_eq(tw, 2004, 44, ro), "hardware entries 2004-2047 = one RO PTE");
    check(range_eq(hk_lower, 2004, 44, ro), "canonical entries 2004-2047 = same PTE");
    check(range_eq(tw, 0, 2004, 0), "entries below the piece untouched");
    check(pte_is_readonly(ro), "the PTE decodes read-only");
    note_hex("ro_pte", ro);
    {
        const struct agxw_g17_ddi_entry *e =
            journal_find(AGXW_G17_DDI_BUILD_PAGING, REASON_SINGLE_PAGE, since);
        check(e != NULL, "SINGLE_PAGE journal line");
        if (e != NULL) {
            note_hex("journal where", e->where);
            note_hex("journal detail", e->detail);
            check((e->where & 0x1fffu) == 8016u && ((e->where >> 13) & 0x3fffu) == 176u,
                  "line: StartIndex 8016, count 176");
            check(((e->where >> 27) & 3u) == 1u, "line: verdict repeated 4-PFN cycle");
            check(((e->where >> 31) & 1u) == 1u, "line: InitialUpdate");
            check((uint32_t)e->status == 0x10000u, "line: AllocationSize 0x10000");
            check((e->detail & 0xfffffffffull) == (ZERO_BO_PA >> 12), "line: first PFN");
            check(((e->detail >> 36) & 0x1ffffu) == (FILL_LEAF_LOWER >> 25), "line: leaf base");
            check((e->detail >> 53) == 0u, "line: AllocationOffset 0");
        }
        check(journal_find(AGXW_G17_DDI_BUILD_PAGING, REASON_PAGING_DROPPED, since) == NULL,
              "no drop");
    }
    end_case("replay lower piece", "APPLIED 44 x RO PTE");
#endif

    /* Upper piece: index 0, 8016 entries, linear AllocationOffset 0xB0000
     * (the inferred VidMm encoding; offsets are recorded, never used). */
    begin_case("replay_upper_piece");
    since = journal_total();
    ptes_cycle(8016, ZERO_BO_PA, 1);
    RtlZeroMemory(&u, sizeof(u));
    u.level = 0, u.start = 0, u.count = 8016, u.flags = 2;
    u.process = hk.process, u.allocation = zero_bo, u.offset = 0xB0000;
    u.protection = AGXW_VAPROT_SINGLE_PAGE, u.va = FILL_LEAF_UPPER, u.table = hk_upper;
    s = upt(&u);
    tw = twin_of(hk_upper);
    kx_say("  status=0x");
    kx_hex((uint32_t)s, 8);
    kx_say(" detail=");
    kx_dec((uint64_t)adapter->PagingFailureDetail);
    kx_say("\n");
#ifdef REPLAY_BASELINE
    check(s == STATUS_ALLOCATION_BUSY, "refused with ALLOCATION_BUSY");
    check(adapter->PagingFailureDetail == 11, "detail 11");
    check(range_eq(hk_upper, 0, 2004, 0), "canonical untouched");
    end_case("replay upper piece (baseline)", "REFUSED detail 11");
#else
    check(s == STATUS_SUCCESS, "applied");
    check(range_eq(tw, 0, 2004, ro), "hardware entries 0-2003 = one RO PTE");
    check(range_eq(hk_upper, 0, 2004, ro), "canonical entries 0-2003 = same PTE");
    check(range_eq(tw, 2004, 44, 0), "entries above the piece untouched");
    {
        const struct agxw_g17_ddi_entry *e =
            journal_find(AGXW_G17_DDI_BUILD_PAGING, REASON_SINGLE_PAGE, since);
        check(e != NULL && (e->where & 0x1fffu) == 0u &&
                  ((e->where >> 13) & 0x3fffu) == 8016u && ((e->where >> 27) & 3u) == 1u &&
                  (e->detail >> 53) == (0xB0000u >> 12) &&
                  ((e->detail >> 36) & 0x1ffffu) == (FILL_LEAF_UPPER >> 25),
              "SINGLE_PAGE line: StartIndex 0, 8016, repeated, offset 0xB0000");
    }
    end_case("replay upper piece", "APPLIED 2004 x RO PTE");
#endif
}

#ifndef REPLAY_BASELINE
#include "replay-cases.c"
#endif

void AgxwReplayMain(void)
{
    kx_say("agx-wddm-g17-paging replay\n");
    bring_up();
    replay_pieces();
#ifndef REPLAY_BASELINE
    run_cases();
#endif
    {
        const struct agxw_g17_ddi_journal *j = journal();
        if (j != NULL)
            (void)kx_write_file("journal.bin", j, sizeof(*j));
        /* The persisted registry, as name=type:hex lines, for the receipt. */
        static char buf[1u << 20];
        size_t n = 0;
        for (ULONG i = 0; i < kx_value_count && n + 9000 < sizeof(buf); i++) {
            struct kx_value *v = &kx_values[i];
            if (v->preset)
                continue;
            for (ULONG k = 0; v->name[k]; k++)
                buf[n++] = (char)v->name[k];
            buf[n++] = '=';
            buf[n++] = v->type == REG_DWORD ? 'd' : 'b';
            buf[n++] = ':';
            for (ULONG k = 0; k < v->size && n + 3 < sizeof(buf); k++) {
                buf[n++] = "0123456789abcdef"[v->data[k] >> 4];
                buf[n++] = "0123456789abcdef"[v->data[k] & 15];
            }
            buf[n++] = '\n';
        }
        (void)kx_write_file("registry.txt", buf, n);
    }
    kx_say("registry writes=");
    kx_dec(kx_registry_writes);
    kx_say(" locked=");
    kx_dec(kx_registry_writes_locked);
    kx_say(" flushes=");
    kx_dec(kx_registry_flushes);
    kx_say("\n");
    check(kx_registry_writes_locked == 0, "no registry write with DeviceLock held");
    kx_say("checks=");
    kx_dec(checks);
    kx_say(" failures=");
    kx_dec(failures);
    kx_say("\n");
    kx_say(failures ? "RESULT FAIL\n" : "RESULT PASS\n");
    kx_exit(failures ? 1 : 0);
}
