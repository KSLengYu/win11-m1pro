/* SPDX-License-Identifier: MIT */
/* Models of what the actual display bodies call outside AppleAgxWddmDisplay.c,
 * included into kmd-tu.c before those bodies (same translation unit, so the
 * sliced AGXW_ADAPTER is visible). What is modelled and why it cannot hide the
 * stale-frame class: the decision to recopy, which slot, when to present and
 * when to report the cookie are all in the actual Display.c bodies; the models
 * below only perform the byte copy they are asked for (exactly, counted, with
 * the lock state recorded) and keep two snapshot slots, so a skipped or
 * misdirected copy shows as wrong bytes at the DCP. */
#include <time.h>
#include "dcp-model.h"

NTSTATUS AppleDisplayLibraryQueryInterface(PVOID Context, PQUERY_INTERFACE Query);
/* Before the fix this value was private to AppleAgxWddmMemory.c (same value). */
#ifndef AGXW_DISPLAY_REFERENCE_STANDARD_SNAPSHOT
#define AGXW_DISPLAY_REFERENCE_STANDARD_SNAPSHOT 3u
#endif

/* ---------------------------------------------------------------- recorder */
#define M_QUEUE 16u
#define M_REPORTS 4096u
static struct {
    int lock_held, critical, irql;
    PWORK_QUEUE_ITEM queue[M_QUEUE];
    unsigned queue_n;
    LONG64 qpc;
    long pool_live;
    /* every vsync/cookie report dxgkrnl received */
    int64_t reported[M_REPORTS];
    unsigned reported_n;
    unsigned dpc_requests;
    /* snapshot copies */
    unsigned fills, fills_under_lock, fills_into_current, fills_into_pending;
    double fill_seconds_max, fill_seconds_total;
    /* DCP interface */
    APPLE_DISPLAY_PRESENT_COMPLETION_CALLBACK callback;
    void *callback_context;
    unsigned maps, unmaps, presents, present_refused;
    uint32_t present_seed; /* the frame the harness last wrote to the primary */
    uint32_t present_delay_us;
    uint32_t last_presented_seed[2];
    int fail_next_fill;
    int worker_depth;
    unsigned dropped_events;
} M;

void KeEnterCriticalRegion(void) { M.critical++; }
void KeLeaveCriticalRegion(void) { M.critical--; }
void ExAcquirePushLockExclusive(EX_PUSH_LOCK *lock) { assert(!lock->held); lock->held = 1; M.lock_held = 1; }
void ExReleasePushLockExclusive(EX_PUSH_LOCK *lock) { assert(lock->held); lock->held = 0; M.lock_held = 0; }
void ExAcquirePushLockShared(EX_PUSH_LOCK *lock) { ExAcquirePushLockExclusive(lock); }
void ExReleasePushLockShared(EX_PUSH_LOCK *lock) { ExReleasePushLockExclusive(lock); }
KIRQL KeGetCurrentIrql(void) { return (KIRQL)M.irql; }
LARGE_INTEGER KeQueryPerformanceCounter(PLARGE_INTEGER frequency)
{
    LARGE_INTEGER v;
    if (frequency != NULL)
        frequency->QuadPart = 10000000;
    v.QuadPart = M.qpc;
    return v;
}
ULONG64 KeQueryInterruptTime(void) { return (ULONG64)M.qpc; }
ULONG64 KeQueryInterruptTimePrecise(PULONG64 qpc) { if (qpc) *qpc = (ULONG64)M.qpc; return (ULONG64)M.qpc; }
void *ExAllocatePool2(ULONG64 flags, SIZE_T bytes, ULONG tag) { (void)flags; (void)tag; M.pool_live++; return calloc(1, bytes); }
void ExFreePoolWithTag(void *p, ULONG tag) { (void)tag; if (p) { M.pool_live--; free(p); } }
void ExFreePool(void *p) { ExFreePoolWithTag(p, 0); }
void ExQueueWorkItem(PWORK_QUEUE_ITEM item, WORK_QUEUE_TYPE type)
{
    (void)type;
    assert(!item->Queued && M.queue_n < M_QUEUE);
    item->Queued = 1;
    M.queue[M.queue_n++] = item;
}
/* The vsync timer: armed by ExSetTimer, fired by model_tick() once per period
 * of model time, the way the high-resolution timer DPC would. */
static unsigned model_pump(void);
/* 1 for the non-unified cases: the adapter is not the J813 unified owner and
 * its primaries take the ordinary surface cache (no snapshot slots), with the
 * pre-fix reference path below as their pages. */
static int model_non_unified;
static void model_background(void);
static unsigned model_deliver(void);
static struct { PEXT_CALLBACK callback; PVOID context; LONGLONG period, next; int armed; unsigned fired; } MT;
PEX_TIMER ExAllocateTimer(PEXT_CALLBACK callback, PVOID context, ULONG attributes)
{
    (void)attributes;
    MT.callback = callback;
    MT.context = context;
    return (PEX_TIMER)(void *)&MT;
}
void ExInitializeRundownProtection(PEX_RUNDOWN_REF r) { (void)r; }
BOOLEAN ExCancelTimer(PEX_TIMER timer, PVOID parameters) { (void)timer; (void)parameters; MT.armed = 0; return TRUE; }
BOOLEAN ExDeleteTimer(PEX_TIMER timer, BOOLEAN cancel, BOOLEAN wait, PVOID parameters)
{
    (void)timer; (void)cancel; (void)wait; (void)parameters;
    return TRUE;
}
BOOLEAN ExSetTimer(PEX_TIMER timer, LONGLONG due, LONGLONG period, PVOID parameters)
{
    (void)timer; (void)parameters;
    MT.period = period > 0 ? period : (due < 0 ? -due : 166667);
    MT.next = M.qpc + (due < 0 ? -due : MT.period);
    MT.armed = 1;
    return TRUE;
}
/* Fire every vsync period that has elapsed in model time; run the workers. */
static void model_tick(void)
{
    while (MT.armed && MT.callback != NULL && MT.next <= M.qpc) {
        MT.next += MT.period;
        MT.fired++;
        MT.callback((PEX_TIMER)(void *)&MT, MT.context);
        model_pump();
    }
}
ULONG64 _ReadStatusReg(int reg) { (void)reg; return (ULONG64)M.qpc; }
/* Registry: the driver key holds the values the display bodies write; the
 * snapshot copy record (AgxwSnapshotCopyV1) is read back by the cases.
 * 0.20.3.0 origin counter (expectation commit, no check moves): each open of
 * the driver key gets a handle of its own, and each value's last write keeps
 * that handle and a write sequence number, so a case can show two values
 * written one right after the other on the same open key. */
static struct { char name[64]; uint8_t data[256]; ULONG size; unsigned writes; HANDLE key; unsigned seq; } MREG[8];
static unsigned model_reg_opens, model_reg_seq;
void RtlInitUnicodeString(PUNICODE_STRING s, PCWSTR text)
{
    size_t n = 0;
    while (text[n]) n++;
    s->Buffer = (WCHAR *)text; s->Length = (USHORT)(n * 2); s->MaximumLength = (USHORT)(n * 2 + 2);
}
NTSTATUS IoOpenDeviceRegistryKey(PDEVICE_OBJECT pdo, ULONG which, ACCESS_MASK access, PHANDLE key)
{
    (void)pdo; (void)access;
    assert(which == PLUGPLAY_REGKEY_DRIVER && !M.lock_held);
    *key = (HANDLE)(uintptr_t)(0x4b450000u + ++model_reg_opens);
    return STATUS_SUCCESS;
}
NTSTATUS ZwSetValueKey(HANDLE key, PUNICODE_STRING name, ULONG index, ULONG type, PVOID data, ULONG size)
{
    char n[64];
    size_t i;
    (void)index; (void)type;
    for (i = 0; i < name->Length / 2u && i + 1 < sizeof(n); i++) n[i] = (char)name->Buffer[i];
    n[i] = 0;
    for (unsigned k = 0; k < 8u; k++) {
        if (MREG[k].name[0] == 0 || !strcmp(MREG[k].name, n)) {
            snprintf(MREG[k].name, sizeof(MREG[k].name), "%s", n);
            MREG[k].size = size < sizeof(MREG[k].data) ? size : (ULONG)sizeof(MREG[k].data);
            memcpy(MREG[k].data, data, MREG[k].size);
            MREG[k].writes++;
            MREG[k].key = key;
            MREG[k].seq = ++model_reg_seq;
            return STATUS_SUCCESS;
        }
    }
    return STATUS_INSUFFICIENT_RESOURCES;
}
NTSTATUS ZwFlushKey(HANDLE key) { (void)key; return STATUS_SUCCESS; }
NTSTATUS ZwClose(HANDLE h) { (void)h; return STATUS_SUCCESS; }
static const uint8_t *model_reg(const char *name, ULONG *size)
{
    for (unsigned k = 0; k < 8u; k++)
        if (!strcmp(MREG[k].name, name)) { *size = MREG[k].size; return MREG[k].data; }
    *size = 0;
    return NULL;
}

/* Stage B's drain record lives in the G17 session's boot trace; none here. */
struct agxw_kmd_wait_record *AgxwKmdWaitRecord(PAGXW_ADAPTER Adapter) { (void)Adapter; return NULL; }
NTSTATUS KeDelayExecutionThread(KPROCESSOR_MODE mode, BOOLEAN alertable, PLARGE_INTEGER interval)
{
    (void)mode; (void)alertable;
    /* Relative waits advance model time; the DCP model serves the same span. */
    LONGLONG d = interval != NULL && interval->QuadPart < 0 ? -interval->QuadPart : 10000;
    M.qpc += d;
    dm_serve((uint32_t)(d / 10));
    /* While this thread sleeps, the system worker threads run (a drain waits
     * for them); not from inside a work item, which would nest workers. */
    if (M.worker_depth == 0)
        model_background();
    return STATUS_SUCCESS;
}
static int model_quiesce_status = 1;
static unsigned model_quiesce_calls;
/* AppleDisplay.c AppleDisplayBeginScanoutQuiesce on J813 runs
 * AppleDisplayDirectOwnerQuiesce (SessionPlatform.c): at most two polls of the
 * scanout core's quiesce with the D590 delivery between them, else BUSY. The
 * first poll issues the restore present; a later call polls the same one. */
NTSTATUS AppleDisplayLibraryBeginScanoutQuiesce(PAPPLE_DISPLAY_DEVICE Device)
{
    (void)Device;
    model_quiesce_calls++;
    for (int attempt = 0; attempt < 2; attempt++) {
        model_quiesce_status = dm_quiesce(); /* the actual scanout core's quiesce */
        model_deliver();
        if (model_quiesce_status == 0)
            return STATUS_SUCCESS;
    }
    return STATUS_DEVICE_BUSY;
}
BOOLEAN ExAcquireRundownProtection(PEX_RUNDOWN_REF r) { (void)r; return TRUE; }
void ExReleaseRundownProtection(PEX_RUNDOWN_REF r) { (void)r; }
void ExWaitForRundownProtectionRelease(PEX_RUNDOWN_REF r) { (void)r; }
void ExReInitializeRundownProtection(PEX_RUNDOWN_REF r) { (void)r; }

/* Run every queued work item, as the system worker threads would. */
static unsigned model_pump(void)
{
    unsigned ran = 0;
    while (M.queue_n != 0u) {
        PWORK_QUEUE_ITEM item = M.queue[0];
        memmove(&M.queue[0], &M.queue[1], (M.queue_n - 1u) * sizeof(M.queue[0]));
        M.queue_n--;
        item->Queued = 0;
        assert(!M.lock_held && M.critical == 0);
        M.worker_depth++;
        item->WorkerRoutine(item->Parameter);
        M.worker_depth--;
        ran++;
    }
    return ran;
}

/* ------------------------------------------------------------- DXGK, DPCs */
static VOID ModelNotifyInterrupt(HANDLE device, const DXGKARGCB_NOTIFY_INTERRUPT_DATA *data)
{
    (void)device;
    if (M.reported_n >= M_REPORTS)
        return;
    if (data->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC)
        M.reported[M.reported_n++] = data->CrtcVsync.PhysicalAddress.QuadPart;
    else if (data->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2)
        for (UINT i = 0; i < data->CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount; i++)
            M.reported[M.reported_n++] =
                (int64_t)data->CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo[i].PresentId;
}
static BOOLEAN ModelQueueDpc(HANDLE device) { (void)device; M.dpc_requests++; return TRUE; }
static NTSTATUS ModelSynchronize(HANDLE device, PKSYNCHRONIZE_ROUTINE routine, PVOID context, ULONG message,
                                 PBOOLEAN result)
{
    (void)device; (void)message;
    BOOLEAN r = routine(context);
    if (result) *result = r;
    return STATUS_SUCCESS;
}
NTSTATUS AgxwSynchronizeDxgkInterrupt(PAGXW_ADAPTER Adapter, PKSYNCHRONIZE_ROUTINE SynchronizeRoutine, PVOID Context,
                                      ULONG MessageNumber, PBOOLEAN ReturnValue)
{
    (void)Adapter;
    return ModelSynchronize(NULL, SynchronizeRoutine, Context, MessageNumber, ReturnValue);
}
/* Completion.c's service DPC queues the display worker when a flip is ready
 * (AppleAgxWddmCompletion.c, the AgxwQueueDisplayFlipWorker call). */
BOOLEAN AgxwCompletionQueueServiceDpc(PAGXW_ADAPTER Adapter) { AgxwQueueDisplayFlipWorker(Adapter); return TRUE; }
BOOLEAN AgxwCompletionQueueDpc(PAGXW_ADAPTER Adapter) { AgxwQueueDisplayFlipWorker(Adapter); return TRUE; }
VOID AgxwWriteSetAddressTrace(PAGXW_ADAPTER Adapter, enum agxw_diagnostics_persistence_reason Reason)
{
    (void)Adapter; (void)Reason;
}
VOID AgxwWriteAdmissionTrace(PAGXW_ADAPTER Adapter, UINT32 Stage, UINT32 Detail, NTSTATUS Status, UINT32 Arg0,
                             UINT32 Arg1, UINT32 Arg2, enum agxw_diagnostics_persistence_reason Reason)
{
    (void)Adapter; (void)Stage; (void)Detail; (void)Status; (void)Arg0; (void)Arg1; (void)Arg2; (void)Reason;
}

/* -------------------------------------------- allocations and snapshot slots */
typedef struct model_alloc {
    uint8_t *bytes;
    SIZE_T size;
    LONG view_refs;
    BOOLEAN destroy_pending;
    uint32_t seed; /* the frame the CPU last wrote */
} MODEL_ALLOC;

static struct {
    uint32_t width, height, stride, pages, page_bytes;
    uint8_t *host[2];
    uint8_t *page_host[2][2048];
    uint64_t pa[2][2048];
    int held[2];          /* old code: a cached surface holds the snapshot */
    uint32_t seed[2];     /* the frame each slot holds */
    unsigned copies[2];
} MS;

static void model_slots_init(void)
{
    dm_dims(&MS.width, &MS.height, &MS.stride, &MS.pages, &MS.page_bytes);
    for (int k = 0; k < 2; k++) {
        MS.host[k] = calloc(MS.pages, MS.page_bytes);
        for (uint32_t n = 0; n < MS.pages; n++) {
            MS.page_host[k][n] = MS.host[k] + (size_t)n * MS.page_bytes;
            MS.pa[k][n] = UINT64_C(0x200000000) + (uint64_t)k * UINT64_C(0x10000000) + (uint64_t)n * MS.page_bytes;
        }
    }
}

static int model_slot_of_handle(APPLE_DISPLAY_SCANOUT_HANDLE handle);
static int model_current_slot(void);
static int model_pending_slot(void);

static void model_copy(int slot, MODEL_ALLOC *a, SIZE_T length)
{
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (SIZE_T off = 0; off < length; off += MS.page_bytes) {
        SIZE_T n = length - off < MS.page_bytes ? length - off : MS.page_bytes;
        memcpy(MS.page_host[slot][off / MS.page_bytes], a->bytes + off, n);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double s = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    M.fill_seconds_total += s;
    if (s > M.fill_seconds_max) M.fill_seconds_max = s;
    M.fills++;
    if (M.lock_held) M.fills_under_lock++;
    if (slot == model_current_slot()) M.fills_into_current++;
    if (slot == model_pending_slot()) M.fills_into_pending++;
    MS.seed[slot] = a->seed;
    MS.copies[slot]++;
}

BOOLEAN AgxwDisplayAllocationNeedsSnapshot(PAGXW_ADAPTER Adapter, HANDLE Handle)
{
    (void)Adapter;
    return Handle != NULL && !model_non_unified; /* every primary in H1 is a CPU-written standard primary */
}
NTSTATUS AgxwStandardSnapshotSlotPages(PAGXW_ADAPTER Adapter, SIZE_T Length, ULONG Slot, uint64_t *Pages,
                                       SIZE_T Capacity, SIZE_T *Count)
{
    (void)Adapter;
    SIZE_T n = (Length + MS.page_bytes - 1u) / MS.page_bytes;
    *Count = 0;
    if (Slot > 1u || n > MS.pages || n > Capacity)
        return STATUS_INVALID_PARAMETER;
    memcpy(Pages, MS.pa[Slot], n * sizeof(*Pages));
    *Count = n;
    return STATUS_SUCCESS;
}
NTSTATUS AgxwStandardSnapshotFillLocked(PAGXW_ADAPTER Adapter, HANDLE AllocationHandle, SIZE_T Length, ULONG Slot)
{
    (void)Adapter;
    MODEL_ALLOC *a = (MODEL_ALLOC *)AllocationHandle;
    if (Slot > 1u || a == NULL || Length > a->size || Length > (SIZE_T)MS.pages * MS.page_bytes)
        return STATUS_INVALID_PARAMETER;
    if (M.fail_next_fill) {
        /* SF7: a source span fails mid-copy: half the bytes land, then failure. */
        M.fail_next_fill = 0;
        memcpy(MS.page_host[Slot][0], a->bytes, MS.page_bytes);
        MS.seed[Slot] = 0xdeadbeefu; /* the slot now holds a torn frame */
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    model_copy((int)Slot, a, Length);
    return STATUS_SUCCESS;
}
/* Pre-fix code: the snapshot is acquired on a surface-cache miss and held by
 * the cached surface (two adapter snapshots), as AgxwStandardSnapshotAcquireLocked. */
NTSTATUS AgxwReferenceDisplayPhysicalPagesLocked(PAGXW_ADAPTER Adapter, HANDLE AllocationHandle, uint64_t ApertureOffset,
                                                 SIZE_T Length, PAGXW_DISPLAY_PHYSICAL_REFERENCE References,
                                                 SIZE_T ReferenceCapacity, SIZE_T *ReferenceCount)
{
    (void)Adapter; (void)ApertureOffset;
    MODEL_ALLOC *a = (MODEL_ALLOC *)AllocationHandle;
    SIZE_T n = (Length + MS.page_bytes - 1u) / MS.page_bytes;
    int k = !MS.held[0] ? 0 : (!MS.held[1] ? 1 : -1);
    *ReferenceCount = 0;
    if (a == NULL || n > ReferenceCapacity || n > MS.pages)
        return STATUS_INVALID_PARAMETER;
    if (k < 0)
        return STATUS_DEVICE_BUSY;
    model_copy(k, a, Length);
    MS.held[k] = 1;
    for (SIZE_T i = 0; i < n; i++) {
        memset(&References[i], 0, sizeof(References[i]));
        References[i].PhysicalAddress = MS.pa[k][i];
        References[i].AperturePage = i;
        References[i].Record = (PVOID)(ULONG_PTR)(k + 1);
        References[i].Fallback = AGXW_DISPLAY_REFERENCE_STANDARD_SNAPSHOT;
    }
    *ReferenceCount = n;
    return STATUS_SUCCESS;
}
VOID AgxwDereferenceDisplayPhysicalPagesLocked(PAGXW_ADAPTER Adapter, PAGXW_DISPLAY_PHYSICAL_REFERENCE References,
                                               SIZE_T ReferenceCount)
{
    (void)Adapter;
    if (ReferenceCount != 0u && References[0].Fallback == AGXW_DISPLAY_REFERENCE_STANDARD_SNAPSHOT) {
        int k = (int)(ULONG_PTR)References[0].Record - 1;
        if (k == 0 || k == 1)
            MS.held[k] = 0;
    }
}
BOOLEAN AgxwReferenceDisplayAllocation(PAGXW_ADAPTER Adapter, HANDLE AllocationHandle, PAGXW_DISPLAY_ALLOCATION_VIEW View)
{
    (void)Adapter;
    MODEL_ALLOC *a = (MODEL_ALLOC *)AllocationHandle;
    RtlZeroMemory(View, sizeof(*View));
    if (a == NULL || a->destroy_pending)
        return FALSE;
    a->view_refs++;
    View->Allocation = AllocationHandle;
    View->Size = a->size;
    View->Width = MS.width;
    View->Height = MS.height;
    View->Format = D3DDDIFMT_X8R8G8B8;
    return TRUE;
}
VOID AgxwDereferenceDisplayAllocation(PAGXW_ADAPTER Adapter, HANDLE AllocationHandle)
{
    (void)Adapter;
    MODEL_ALLOC *a = (MODEL_ALLOC *)AllocationHandle;
    assert(a != NULL && a->view_refs > 0);
    a->view_refs--;
}
BOOLEAN AgxwDisplayAllocationDestroyPending(PAGXW_ADAPTER Adapter, HANDLE AllocationHandle)
{
    (void)Adapter;
    return ((MODEL_ALLOC *)AllocationHandle)->destroy_pending;
}
BOOLEAN AgxwDisplayAllocationGpuWritePendingLocked(PAGXW_ADAPTER Adapter, HANDLE AllocationHandle)
{
    (void)Adapter; (void)AllocationHandle;
    return FALSE; /* no GPU producer */
}
BOOLEAN AgxwDisplayAllocationNeverWrittenLocked(PAGXW_ADAPTER Adapter, HANDLE AllocationHandle)
{
    (void)Adapter; (void)AllocationHandle;
    return FALSE; /* the CPU wrote it before every present */
}
NTSTATUS AgxwDisplaySeedScanoutPagesLocked(PAGXW_ADAPTER Adapter, const uint64_t *SourcePages,
                                           const uint64_t *DestinationPages, SIZE_T PageCount, BOOLEAN Cached)
{
    (void)Adapter; (void)SourcePages; (void)DestinationPages; (void)PageCount; (void)Cached;
    return STATUS_SUCCESS;
}
VOID AgxwReapPendingDestroyAllocations(PAGXW_ADAPTER Adapter) { (void)Adapter; }
NTSTATUS AgxwResyncDisplayFallbackBacking(PAGXW_ADAPTER Adapter, HANDLE AllocationHandle)
{
    (void)Adapter; (void)AllocationHandle;
    return STATUS_SUCCESS;
}

/* ------------------------------------------ the scanout interface (v3) */
static uint64_t model_tokens[2];
static int model_slot_of_handle(APPLE_DISPLAY_SCANOUT_HANDLE handle)
{
    for (int k = 0; k < 2; k++)
        if (model_tokens[k] != 0 && (APPLE_DISPLAY_SCANOUT_HANDLE)(uintptr_t)model_tokens[k] == handle)
            return k;
    return -1;
}
static int model_current_slot(void)
{
    uint64_t t = dm_current();
    for (int k = 0; k < 2; k++)
        if (t != 0 && model_tokens[k] == t)
            return k;
    return -1;
}
static uint64_t model_pending_token;
static int model_pending_slot(void)
{
    if (!dm_pending())
        return -1;
    for (int k = 0; k < 2; k++)
        if (model_pending_token != 0 && model_tokens[k] == model_pending_token)
            return k;
    return -1;
}
static NTSTATUS ModelQueryCaps(PVOID context, struct apple_display_scanout_caps_v3 *caps)
{
    (void)context;
    memset(caps, 0, sizeof(*caps));
    caps->version = APPLE_DISPLAY_GPU_INTERFACE_VERSION_3;
    caps->width = MS.width;
    caps->height = MS.height;
    caps->stride = MS.stride;
    caps->format = APPLE_DISPLAY_FMT_BGRA8888;
    caps->dart_page_size = AGXW_DISPLAY_NATIVE_PAGE_SIZE;
    caps->supports_surface_switch = 1;
    caps->completion_source = APPLE_DISPLAY_COMPLETION_H17G_D590_POLLED;
    caps->retirement_model = APPLE_DISPLAY_RETIREMENT_EXACT_SWAP;
    caps->supports_vsync = 0;
    caps->completion_max_irql = PASSIVE_LEVEL;
    caps->max_outstanding_presents = 1;
    if (model_non_unified) { /* the DCPEP backend the non-unified flip start requires */
        caps->completion_source = APPLE_DISPLAY_COMPLETION_DCPEP_POLLED;
        caps->frame_period_ns = UINT64_C(16666700); /* ActiveVsyncPeriod100ns 166667 x 100 */
    }
    return STATUS_SUCCESS;
}
static NTSTATUS ModelMap(PVOID context, const uint64_t *pages, uint32_t count, uint32_t width, uint32_t height,
                         uint32_t stride, uint32_t format, APPLE_DISPLAY_SCANOUT_HANDLE *handle, uint64_t *dva)
{
    (void)context; (void)width; (void)height; (void)stride; (void)format;
    int k = -1;
    for (int s = 0; s < 2 && k < 0; s++)
        if (pages[0] == MS.pa[s][0])
            k = s;
    M.maps++;
    if (k < 0 || count != MS.pages)
        return STATUS_INVALID_PARAMETER; /* only snapshot slots are scanned in H1 */
    uint64_t token = 0;
    if (dm_map(pages, MS.page_host[k], count, &token, dva) != 0)
        return STATUS_DEVICE_HARDWARE_ERROR;
    model_tokens[k] = token;
    *handle = (APPLE_DISPLAY_SCANOUT_HANDLE)(uintptr_t)token;
    return STATUS_SUCCESS;
}
static NTSTATUS ModelPresent(PVOID context, APPLE_DISPLAY_SCANOUT_HANDLE handle, uint32_t *swap_id)
{
    (void)context;
    int k = model_slot_of_handle(handle);
    M.presents++;
    if (k < 0) {
        M.present_refused++;
        return STATUS_INVALID_PARAMETER;
    }
    /* The DCP must find the frame the harness last wrote to the primary. */
    M.last_presented_seed[k] = M.present_seed;
    model_pending_token = model_tokens[k];
    return dm_present(model_tokens[k], M.present_delay_us, M.present_seed, swap_id) == 0
               ? STATUS_SUCCESS : STATUS_DEVICE_HARDWARE_ERROR;
}
static NTSTATUS ModelUnmap(PVOID context, APPLE_DISPLAY_SCANOUT_HANDLE handle)
{
    (void)context;
    int k = model_slot_of_handle(handle);
    M.unmaps++;
    if (dm_unmap((uint64_t)(uintptr_t)handle) != 0)
        return STATUS_DEVICE_BUSY;
    if (k >= 0)
        model_tokens[k] = 0;
    return STATUS_SUCCESS;
}
static NTSTATUS ModelRegister(PVOID context, APPLE_DISPLAY_PRESENT_COMPLETION_CALLBACK callback, PVOID callback_context)
{
    (void)context;
    M.callback = callback;
    M.callback_context = callback_context;
    return STATUS_SUCCESS;
}
static NTSTATUS ModelRetired(PVOID context, APPLE_DISPLAY_SCANOUT_HANDLE handle, uint32_t *retired)
{
    (void)context;
    return dm_retired((uint64_t)(uintptr_t)handle, retired) == 0 ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}
static VOID ModelReference(PVOID context) { (void)context; }
NTSTATUS AppleDisplayLibraryQueryInterface(PVOID Context, PQUERY_INTERFACE Query)
{
    (void)Context;
    PAPPLE_DISPLAY_GPU_KERNEL_INTERFACE_V3 v3 = (PAPPLE_DISPLAY_GPU_KERNEL_INTERFACE_V3)(void *)Query->Interface;
    if (Query->Version != APPLE_DISPLAY_GPU_INTERFACE_VERSION_3 || Query->Size != sizeof(*v3))
        return STATUS_NOT_SUPPORTED;
    v3->InterfaceHeader.Size = (USHORT)sizeof(*v3);
    v3->InterfaceHeader.Version = APPLE_DISPLAY_GPU_INTERFACE_VERSION_3;
    v3->InterfaceHeader.Context = &MS;
    v3->InterfaceHeader.InterfaceReference = ModelReference;
    v3->InterfaceHeader.InterfaceDereference = ModelReference;
    v3->QueryScanoutCaps = ModelQueryCaps;
    v3->MapScanout = ModelMap;
    v3->PresentScanout = ModelPresent;
    v3->UnmapScanout = ModelUnmap;
    v3->RegisterPresentCompletion = ModelRegister;
    v3->QuerySurfaceRetired = ModelRetired;
    return STATUS_SUCCESS;
}

/* Deliver every D590 the DCP model produced to the driver's callback. */
static unsigned model_deliver(void)
{
    uint32_t swap_id, status;
    unsigned n = 0;
    while (dm_event(&swap_id, &status)) {
        struct apple_display_present_completion c;
        memset(&c, 0, sizeof(c));
        c.swap_id = swap_id;
        c.status = status;
        n++;
        if (M.callback == NULL) { /* unregistered at the stop: consumed, dropped */
            M.dropped_events++;
            continue;
        }
        M.callback(M.callback_context, &c);
    }
    return n;
}

static void model_background(void)
{
    model_deliver();
    model_pump();
    model_tick();
}
