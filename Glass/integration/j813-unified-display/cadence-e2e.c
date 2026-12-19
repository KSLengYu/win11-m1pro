/* SPDX-License-Identifier: MIT */
/* Stage E section D (cadence): FP20, FP21, FP22 of FULL-NO-PRODUCER-FAILURES.md.
 * Actual bodies (cadence-kmd.inc, extracted by cadence-run.py from km/AppleAgxWddmDisplay.c and
 * km/AppleAgxWddm.h): AgxwStartDisplayFlip, AgxwGetScanLine, the vsync timer callback and worker,
 * the D590 completion callback and drain with their helpers; core/agxw_unified_cadence.c; the display
 * core's AppleDisplayModeCore.c. Modeled: dxgkrnl, the v3 DCP interface, pool, timer and work queue,
 * the admission-trace write. Usage: workflow CASES_DIR all|fp21-wrong|fp22-late|fp20 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define _KERNEL_MODE 1
#define _In_
#define _In_opt_
#define _Inout_
#define _Out_
#define _Use_decl_annotations_
typedef int32_t NTSTATUS; typedef int32_t LONG; typedef int64_t LONG64; typedef uint32_t ULONG; typedef uint64_t ULONG64;
typedef uint8_t UCHAR; typedef UCHAR BOOLEAN; typedef BOOLEAN *PBOOLEAN; typedef void VOID; typedef void *PVOID; typedef PVOID HANDLE;
typedef uintptr_t ULONG_PTR; typedef size_t SIZE_T; typedef uint32_t UINT; typedef uint32_t UINT32; typedef int32_t INT32;
typedef uint16_t USHORT; typedef uint64_t ULONGLONG; typedef int KIRQL; typedef int D3DDDIFORMAT;
typedef union { struct { uint32_t LowPart; int32_t HighPart; }; int64_t QuadPart; } LARGE_INTEGER, PHYSICAL_ADDRESS;
typedef struct { uint32_t Data1; uint16_t Data2, Data3; uint8_t Data4[8]; } GUID;
typedef void (*PINTERFACE_REFERENCE)(PVOID); typedef void (*PINTERFACE_DEREFERENCE)(PVOID);
typedef struct _INTERFACE { USHORT Size; USHORT Version; PVOID Context; PINTERFACE_REFERENCE InterfaceReference;
                            PINTERFACE_DEREFERENCE InterfaceDereference; } INTERFACE, *PINTERFACE;
typedef struct { const GUID *InterfaceType; USHORT Size; USHORT Version; PINTERFACE Interface; PVOID InterfaceSpecificData; } QUERY_INTERFACE;
#include "AppleDisplayGpuInterface.h"
#include "AppleDisplayModeCore.h"
#include "agxw_profile.h"
#include "agxw_startmode.h"
#include "agxw_contract.h"
#include "agxw_unified_admission.h"

#define TRUE 1
#define FALSE 0
#define PASSIVE_LEVEL 0
#define MAXULONG UINT32_MAX
#define MAXULONG_PTR UINTPTR_MAX
#define STATUS_SUCCESS 0
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000D)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BB)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009A)
#define STATUS_REVISION_MISMATCH ((NTSTATUS)0xC0000059)
#define STATUS_INTEGER_OVERFLOW ((NTSTATUS)0xC0000095)
#define STATUS_GRAPHICS_INVALID_FREQUENCY ((NTSTATUS)0xC01E030A)
#define STATUS_GRAPHICS_DRIVER_MISMATCH ((NTSTATUS)0xC01E0009)
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xC0000184)
#define STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE ((NTSTATUS)0xC01E0200)
#define AGXW_GPU_TIMESTAMP_FREQUENCY_HZ UINT64_C(1000000000)
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define AGXW_UNUSED(x) ((void)(x))
#define RTL_SIZEOF_THROUGH_FIELD(T, F) (offsetof(T, F) + sizeof(((T *)0)->F))
#define RtlZeroMemory(p, n) memset((void *)(p), 0, (n))
#define KeMemoryBarrier() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define YieldProcessor() ((void)0)
#define POOL_FLAG_NON_PAGED 0x40u
#define EX_TIMER_HIGH_RESOLUTION 4u
#define CriticalWorkQueue 0
#define DelayedWorkQueue 1
#define APPLE_DISPLAY_VIDPN_TARGET_ID 0u
#define AGXW_DIAG_PERSIST_LIFECYCLE 2u
#define AGXW_ARM64_CNTPCT_EL0 0
#define InterlockedExchange(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedExchange64(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedExchangePointer(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedIncrement(p) __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedIncrement64(p) __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedDecrement(p) __atomic_sub_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedExchangeAdd64(p, v) __atomic_fetch_add((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedOr(p, v) __atomic_fetch_or((p), (v), __ATOMIC_SEQ_CST)
static LONG ice32(volatile LONG *p, LONG v, LONG c) { __atomic_compare_exchange_n(p, &c, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return c; }
static LONG64 ice64(volatile LONG64 *p, LONG64 v, LONG64 c) { __atomic_compare_exchange_n(p, &c, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return c; }
static PVOID iceptr(PVOID volatile *p, PVOID v, PVOID c) { __atomic_compare_exchange_n(p, &c, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return c; }
#define InterlockedCompareExchange(p, v, c) ice32((p), (v), (c))
#define InterlockedCompareExchange64(p, v, c) ice64((p), (v), (c))
#define InterlockedCompareExchangePointer(p, v, c) iceptr((p), (v), (c))

typedef struct ex_timer *PEX_TIMER;
typedef void (*PEXT_CALLBACK)(PEX_TIMER, PVOID);
typedef struct { int unused; } WORK_QUEUE_ITEM;
typedef struct { LONG count; } EX_RUNDOWN_REF;
typedef BOOLEAN (*PKSYNCHRONIZE_ROUTINE)(PVOID);
typedef struct { UINT Flags; UINT SrcRect[4]; } DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES;
typedef struct { UINT LayerIndex; BOOLEAN Enabled; PHYSICAL_ADDRESS PhysicalAddress; DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES PlaneAttributes; } DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO;
typedef struct { UINT LayerIndex; ULONG64 PresentId; struct { UINT Value; } Flags; } DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2;
enum { DXGK_INTERRUPT_CRTC_VSYNC = 7, DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY = 11,
       DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2 = 13 };
typedef struct {
    int InterruptType;
    union {
        struct { UINT VidPnTargetId; PHYSICAL_ADDRESS PhysicalAddress; UINT PhysicalAdapterMask; } CrtcVsync;
        struct { UINT VidPnTargetId; UINT PhysicalAdapterMask; UINT MultiPlaneOverlayVsyncInfoCount;
                 DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO *pMultiPlaneOverlayVsyncInfo; } CrtcVsyncWithMultiPlaneOverlay;
        struct { UINT VidPnTargetId; UINT PhysicalAdapterMask; UINT MultiPlaneOverlayVsyncInfoCount;
                 DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 *pMultiPlaneOverlayVsyncInfo; ULONG64 GpuFrequency;
                 ULONG64 GpuClockCounter; } CrtcVsyncWithMultiPlaneOverlay2;
    };
    struct { UINT ValidPhysicalAdapterMask : 1; } Flags;
} DXGKARGCB_NOTIFY_INTERRUPT_DATA;
typedef struct { UINT VidPnTargetId; BOOLEAN InVerticalBlank; UINT ScanLine; } DXGKARG_GETSCANLINE;
/* The driver's field names (AppleAgxWddm.h); the flip start's slot maps fill them (fix b). */
typedef struct _AGXW_DISPLAY_PHYSICAL_REFERENCE { uint64_t PhysicalAddress; PVOID Allocation; uint64_t Generation; SIZE_T AperturePage; PVOID Record; uint8_t Fallback, Retained; } AGXW_DISPLAY_PHYSICAL_REFERENCE,
    *PAGXW_DISPLAY_PHYSICAL_REFERENCE;
typedef struct {
    HANDLE DeviceHandle;
    NTSTATUS (*DxgkCbSynchronizeExecution)(HANDLE, PKSYNCHRONIZE_ROUTINE, PVOID, ULONG, PBOOLEAN);
    VOID (*DxgkCbNotifyInterrupt)(HANDLE, const DXGKARGCB_NOTIFY_INTERRUPT_DATA *);
    BOOLEAN (*DxgkCbQueueDpc)(HANDLE);
} DXGKRNL_INTERFACE;
/* The display library's device: only what the extracted bodies read. */
typedef struct {
    uint32_t ActiveRefreshHz, ActiveRefreshMilliHz, ActiveVsyncPeriod100ns;
    BOOLEAN DcpTakeoverActive;
    struct { uint32_t width, height, stride; } FrameBuffer;
    struct { PHYSICAL_ADDRESS PhysicAddress; } PostDisplayInfo;
} APPLE_DISPLAY_DEVICE;

/* ---- recorders and models of what the bodies call ---- */
static struct {
    unsigned timers, pools, frees, queries, maps, presents, unmaps, retired_queries, registers, derefs;
    unsigned vsync_items, resync_items, queue_dpc, service_dpc, rundown_released, notifies;
    unsigned traces; uint32_t trace_stage, trace_detail, trace_arg[3]; NTSTATUS trace_status;
    int last_type; int64_t last_address;
    APPLE_DISPLAY_PRESENT_COMPLETION_CALLBACK callback; PVOID callback_context;
    int64_t qpc;
} m;
static LARGE_INTEGER KeQueryPerformanceCounter(PVOID f) { (void)f; LARGE_INTEGER r; r.QuadPart = ++m.qpc * 1000; return r; }
static KIRQL KeGetCurrentIrql(void) { return PASSIVE_LEVEL; }
static PEX_TIMER ExAllocateTimer(PEXT_CALLBACK cb, PVOID ctx, ULONG attrs) { (void)cb; (void)ctx; (void)attrs; m.timers++; return (PEX_TIMER)&m; }
static PVOID ExAllocatePool2(ULONG flags, SIZE_T n, ULONG tag) { (void)flags; (void)tag; m.pools++; return calloc(1, n ? n : 1); }
static VOID ExFreePoolWithTag(PVOID p, ULONG tag) { (void)tag; m.frees++; free(p); }
static BOOLEAN ExAcquireRundownProtection(EX_RUNDOWN_REF *r) { (void)r; return TRUE; }
static VOID ExReleaseRundownProtection(EX_RUNDOWN_REF *r) { (void)r; m.rundown_released++; }
static BOOLEAN AgxwDiagnosticsCountersEnabled(PVOID a) { (void)a; return TRUE; }
static uint64_t _ReadStatusReg(int r) { (void)r; return 0; }
static int ntasi_agx_t6020_ticks_to_ns(uint64_t t, uint64_t *ns) { *ns = t; return 0; }
#define NTASI_AGX_TIME_OK 0
static int64_t AgxwDisplayResyncAddress(PVOID a) { (void)a; return 0; }
struct _AGXW_ADAPTER;
static VOID AgxwWriteAdmissionTrace(struct _AGXW_ADAPTER *a, UINT32 stage, UINT32 detail, NTSTATUS status, UINT32 a0,
                                    UINT32 a1, UINT32 a2, UINT32 reason)
{
    (void)a; (void)reason; m.traces++; m.trace_stage = stage; m.trace_detail = detail; m.trace_status = status;
    m.trace_arg[0] = a0; m.trace_arg[1] = a1; m.trace_arg[2] = a2;
}
static BOOLEAN AgxwCompletionQueueDpc(struct _AGXW_ADAPTER *a) { (void)a; m.queue_dpc++; return TRUE; }
static BOOLEAN AgxwCompletionQueueServiceDpc(struct _AGXW_ADAPTER *a) { (void)a; m.service_dpc++; return TRUE; }
static NTSTATUS AgxwSynchronizeDxgkInterrupt(struct _AGXW_ADAPTER *a, PKSYNCHRONIZE_ROUTINE r, PVOID c, ULONG n, PBOOLEAN ret)
{ (void)a; (void)n; *ret = r(c); return STATUS_SUCCESS; }
static VOID ExQueueWorkItem(WORK_QUEUE_ITEM *item, int queue);
static NTSTATUS AppleDisplayLibraryQueryInterface(APPLE_DISPLAY_DEVICE *d, QUERY_INTERFACE *q);
/* Fix (b) (b0a477d): the unified flip start maps the two snapshot slots. Memory.c's slot
 * reservation is modelled: 1040 pages per slot at fixed fake physical addresses. */
#define D3DDDIFMT_X8R8G8B8 22
static NTSTATUS AgxwStandardSnapshotSlotPages(struct _AGXW_ADAPTER *a, SIZE_T length, ULONG slot, uint64_t *pages,
                                              SIZE_T capacity, SIZE_T *count)
{
    SIZE_T n = (length + 16383u) / 16384u;
    (void)a;
    if (n > capacity) return STATUS_INVALID_PARAMETER;
    for (SIZE_T i = 0; i < n; i++) pages[i] = UINT64_C(0x800000000) + ((uint64_t)slot << 32) + i * 16384u;
    *count = n;
    return STATUS_SUCCESS;
}

#include "cadence-kmd.inc"

static WORK_QUEUE_ITEM *queued_item;
static PAGXW_ADAPTER current;
static VOID ExQueueWorkItem(WORK_QUEUE_ITEM *item, int queue)
{
    (void)queue; queued_item = item;
    if (current && item == &current->DisplayVsyncWorkItem) m.vsync_items++; else m.resync_items++;
}
/* The v3 DCP interface the J813 provider exposes: its caps are the ones AgxwDisplayCapsMatchBackend
 * admits for J813 (quiesce-e2e checks the actual provider against that function). */
static NTSTATUS dcp_caps(PVOID c, struct apple_display_scanout_caps_v3 *o)
{
    (void)c; memset(o, 0, sizeof(*o));
    o->version = APPLE_DISPLAY_GPU_INTERFACE_VERSION_3; o->width = 2560; o->height = 1664; o->stride = 10240;
    o->format = APPLE_DISPLAY_FMT_BGRA8888; o->dart_page_size = 16384; o->supports_surface_switch = 1;
    o->completion_source = APPLE_DISPLAY_COMPLETION_H17G_D590_POLLED; o->retirement_model = APPLE_DISPLAY_RETIREMENT_EXACT_SWAP;
    o->supports_vsync = 0; o->completion_max_irql = PASSIVE_LEVEL; o->max_outstanding_presents = 1; o->frame_period_ns = 0;
    return STATUS_SUCCESS;
}
static NTSTATUS dcp_map(PVOID c, const uint64_t *p, uint32_t n, uint32_t w, uint32_t h, uint32_t s, uint32_t f,
                        APPLE_DISPLAY_SCANOUT_HANDLE *oh, uint64_t *od)
{ (void)c; (void)p; (void)n; (void)w; (void)h; (void)s; (void)f; m.maps++; *oh = (APPLE_DISPLAY_SCANOUT_HANDLE)(uintptr_t)m.maps; *od = 0; return STATUS_SUCCESS; }
static NTSTATUS dcp_present(PVOID c, APPLE_DISPLAY_SCANOUT_HANDLE h, uint32_t *id) { (void)c; (void)h; (void)id; m.presents++; return STATUS_UNSUCCESSFUL; }
static NTSTATUS dcp_unmap(PVOID c, APPLE_DISPLAY_SCANOUT_HANDLE h) { (void)c; (void)h; m.unmaps++; return STATUS_UNSUCCESSFUL; }
static NTSTATUS dcp_register(PVOID c, APPLE_DISPLAY_PRESENT_COMPLETION_CALLBACK cb, PVOID ctx)
{ (void)c; m.registers++; m.callback = cb; m.callback_context = ctx; return STATUS_SUCCESS; }
static NTSTATUS dcp_retired(PVOID c, APPLE_DISPLAY_SCANOUT_HANDLE h, uint32_t *r) { (void)c; (void)h; (void)r; m.retired_queries++; return STATUS_UNSUCCESSFUL; }
static void dcp_deref(PVOID c) { (void)c; m.derefs++; }
static NTSTATUS AppleDisplayLibraryQueryInterface(APPLE_DISPLAY_DEVICE *d, QUERY_INTERFACE *q)
{
    APPLE_DISPLAY_GPU_KERNEL_INTERFACE_V3 *i = (APPLE_DISPLAY_GPU_KERNEL_INTERFACE_V3 *)(void *)q->Interface;
    (void)d; m.queries++;
    i->InterfaceHeader.Size = (USHORT)sizeof(*i); i->InterfaceHeader.Version = APPLE_DISPLAY_GPU_INTERFACE_VERSION_3;
    i->InterfaceHeader.Context = &m; i->InterfaceHeader.InterfaceDereference = dcp_deref;
    i->QueryScanoutCaps = dcp_caps; i->MapScanout = dcp_map; i->PresentScanout = dcp_present; i->UnmapScanout = dcp_unmap;
    i->RegisterPresentCompletion = dcp_register; i->QuerySurfaceRetired = dcp_retired;
    return STATUS_SUCCESS;
}
static NTSTATUS dxgk_sync(HANDLE h, PKSYNCHRONIZE_ROUTINE r, PVOID c, ULONG n, PBOOLEAN ret) { (void)h; (void)n; *ret = r(c); return STATUS_SUCCESS; }
static VOID dxgk_notify(HANDLE h, const DXGKARGCB_NOTIFY_INTERRUPT_DATA *d)
{ (void)h; m.notifies++; m.last_type = d->InterruptType; m.last_address = d->CrtcVsync.PhysicalAddress.QuadPart; }
static BOOLEAN dxgk_dpc(HANDLE h) { (void)h; return TRUE; }

/* ---- checks and case files ---- */
static unsigned checks, failures;
static const char *cases_dir, *current_case;
static char log_buf[8192]; static size_t log_used;
static void check(int ok, const char *what)
{
    checks++;
    if (!ok) { failures++; fprintf(stderr, "FAIL %s: %s\n", current_case, what); }
    if (log_used < sizeof(log_buf) - 300)
        log_used += (size_t)snprintf(log_buf + log_used, sizeof(log_buf) - log_used, "%s{\"ok\":%s,\"check\":\"%s\"}",
                                     log_used ? "," : "", ok ? "true" : "false", what);
}
static void begin(const char *name) { current_case = name; log_used = 0; log_buf[0] = 0; }
static void end(const char *extra)
{
    char p[1024]; FILE *f;
    snprintf(p, sizeof(p), "%s/%s.json", cases_dir, current_case);
    f = fopen(p, "w");
    if (!f) { perror(p); exit(3); }
    fprintf(f, "{\"case\":\"%s\",%s\"checks\":[%s]}\n", current_case, extra ? extra : "", log_buf);
    fclose(f);
}

static struct agxw_hardware_profile j813_profile;
static PAGXW_ADAPTER fresh(int unified, uint32_t period, uint32_t millihz, uint32_t hz)
{
    PAGXW_ADAPTER a = calloc(1, sizeof(*a));
    memset(&m, 0, sizeof(m));
    j813_profile.id = AGXW_PROFILE_J813;
    a->StartMode = unified ? AGXW_START_MODE_FULL : (enum agxw_start_mode)0;
    a->J813UnifiedResourcesReady = (BOOLEAN)unified; a->HardwareProfile = &j813_profile;
    a->Display.ActiveVsyncPeriod100ns = period; a->Display.ActiveRefreshMilliHz = millihz; a->Display.ActiveRefreshHz = hz;
    a->Display.FrameBuffer.width = 2560; a->Display.FrameBuffer.height = 1664; a->Display.FrameBuffer.stride = 10240;
    a->Display.PostDisplayInfo.PhysicAddress.QuadPart = 0x10000000000;
    /* AgxwInitializeDisplayFlip leaves publication closed and the scanout offline. */
    a->DisplayFlipPublicationGate = AGXW_DISPLAY_PUBLICATION_CLOSED;
    a->DisplayScanoutMode = AGXW_DISPLAY_SCANOUT_OFFLINE;
    a->DisplayFlipPoisoned = 1;
    a->DxgkInterfaceSize = (ULONG)sizeof(DXGKRNL_INTERFACE);
    a->DxgkInterface.DxgkCbSynchronizeExecution = dxgk_sync;
    a->DxgkInterface.DxgkCbNotifyInterrupt = dxgk_notify;
    a->DxgkInterface.DxgkCbQueueDpc = dxgk_dpc;
    current = a;
    return a;
}
static void release_adapter(PAGXW_ADAPTER a)
{
    for (unsigned i = 0; i < AGXW_DISPLAY_SCANOUT_SURFACE_COUNT; i++) AgxwDisplayFreeSurfaceStorage(&a->DisplayScanoutSurfaces[i]);
    free(a); current = NULL;
}

/* FP21: one start, judged. */
static NTSTATUS start_case(const char *name, int unified, uint32_t period, uint32_t millihz, uint32_t hz, int want_ok,
                           const char *extra)
{
    PAGXW_ADAPTER a = fresh(unified, period, millihz, hz);
    NTSTATUS st;
    char x[512];
    begin(name);
    st = AgxwStartDisplayFlip(a);
    if (want_ok) {
        check(st == STATUS_SUCCESS, "the start succeeds");
        check(a->DisplayFlipPublicationGate == 0, "publication opened");
        check(m.timers == 1 && a->DisplayVsyncPeriod100ns == (LONG)period, "the nominal timer is armed with this period");
        check(!unified || (m.queries == 1 && m.registers == 1 && a->DisplayScanoutMode == AGXW_DISPLAY_SCANOUT_DIRECT_V3),
              "unified owner: v3 interface queried, D590 completion registered, direct v3 scanout");
        check(!unified || (m.maps == 2 && m.presents == 0 && m.unmaps == 0),
              "unified owner: the two snapshot slots mapped once at the start, nothing presented (fix b)");
        check(m.traces == 0, "no cadence refusal recorded");
    } else {
        check(st == STATUS_GRAPHICS_INVALID_FREQUENCY, "fp21: the start fails closed with STATUS_GRAPHICS_INVALID_FREQUENCY");
        check(a->DisplayFlipPublicationGate == AGXW_DISPLAY_PUBLICATION_CLOSED, "fp21: publication stays closed");
        check(!AgxwDisplayPublicationEnter(a), "fp21: no flip can enter publication after the refusal");
        check(m.timers == 0 && a->DisplayVsyncTimer == NULL && a->DisplayVsyncPeriod100ns == 0,
              "fp21: no timer allocated or armed");
        check(m.queries == 0 && m.maps == 0 && m.presents == 0 && m.registers == 0,
              "fp21: no v3 query, map, present or completion registration: no flip issued");
        check(a->DisplayScanoutMode == AGXW_DISPLAY_SCANOUT_OFFLINE, "fp21: scanout mode unchanged (offline)");
        check(m.traces == 1 && m.trace_stage == AGXW_ADMISSION_DISPLAY_START &&
              m.trace_detail == AGXW_DISPLAY_START_DETAIL_CADENCE && m.trace_status == STATUS_GRAPHICS_INVALID_FREQUENCY &&
              m.trace_arg[0] == period && m.trace_arg[1] == millihz && m.trace_arg[2] == hz,
              "fp21: reason recorded (admission trace: display start, detail 0xCAD00021, period, mHz, Hz)");
        check(a->DisplayFlipLastStatus == STATUS_GRAPHICS_INVALID_FREQUENCY, "fp21: DisplayFlipLastStatus records it");
    }
    snprintf(x, sizeof(x), "\"unified\":%d,\"period_100ns\":%u,\"refresh_millihz\":%u,\"refresh_hz\":%u,"
             "\"status\":%d,\"traces\":%u,%s", unified, period, millihz, hz, st, m.traces, extra ? extra : "");
    end(x);
    release_adapter(a);
    return st;
}

static void fp21_cases(int only_wrong)
{
    if (!only_wrong) {
        /* The real values: the display core's own selection, J813 timing and period arithmetic, and
         * the refresh it hands the KMD (AppleDisplay.c: ActiveRefreshMilliHz = RefreshHz * 1000u). */
        static const uint32_t fps[] = {60u << 16, (60u << 16) - 0x80u, 120u << 16, (120u << 16) + 0x80u, 59u << 16};
        unsigned accepted = 0, refused_by_j813 = 0, runs = 0;
        uint32_t hz_seen = 0, period_seen = 0;
        struct asi_disp_timing raster;
        memset(&raster, 0, sizeof(raster));
        char x[900];
        for (int takeover = 0; takeover < 2; takeover++)
            for (int iomfb = 0; iomfb < 2; iomfb++)
                for (int f120 = 0; f120 < 2; f120++)
                    for (unsigned i = 0; i < sizeof(fps) / sizeof(fps[0]); i++) {
                        uint32_t hz = 0, period = 0;
                        struct asi_disp_timing t;
                        if (asi_disp_j414s_select_fixed_refresh(takeover, iomfb, f120, fps[i], &hz) != ASI_DISP_OK)
                            continue;
                        if (asi_disp_timing_j813_fixed(hz, &t) != ASI_DISP_OK) { refused_by_j813++; continue; }
                        if (asi_disp_fixed_refresh_period_100ns(hz, &period) != ASI_DISP_OK) continue;
                        accepted++; hz_seen = hz; period_seen = period; raster = t;
                        runs++;
                        if (start_case("fp21-real-values", TRUE, period, hz * 1000u, hz, TRUE, NULL) != STATUS_SUCCESS)
                            fprintf(stderr, "FAIL fp21-real-values: hz %u period %u\n", hz, period);
                    }
        begin("fp21-real-values-summary");
        {
            uint64_t scaled = (uint64_t)period_seen * (uint64_t)(hz_seen * 1000u);
            uint64_t delta = scaled > UINT64_C(10000000000) ? scaled - UINT64_C(10000000000) : UINT64_C(10000000000) - scaled;
            check(accepted > 0 && hz_seen == 60u && period_seen == 166667u,
                  "every input the core accepts for the J813 timing gives 60 Hz and period 166667 (100 ns)");
            check(refused_by_j813 > 0, "120 Hz selections exist and the J813 timing refuses them (60 Hz only)");
            check(delta == 20000u && 3u * delta == (uint64_t)hz_seen * 1000u,
                  "|166667 x 60000 - 10^10| = 20000: one third of a 100 ns step from exact (allowed: one step)");
            check(agxw_unified_cadence_matches(166667u, 60000u) && !agxw_unified_cadence_matches(166668u, 60000u),
                  "the real pair passes; the next integer up (1.33 steps) would not");
            snprintf(x, sizeof(x), "\"refresh_hz\":%u,\"refresh_millihz\":%u,\"period_100ns\":%u,\"delta_scaled\":%llu,"
                     "\"allowed_scaled\":%u,\"steps_from_exact\":\"1/3\",\"starts_run\":%u,\"selections_refused_by_j813_timing\":%u,"
                     "\"raster_pclk_10khz\":%u,\"raster_htotal\":%u,\"raster_vtotal\":%u,\"raster_vsync_hz\":%.6f,"
                     "\"raster_exact_period_100ns\":%.3f,\"timer_steps_short_of_raster\":%.3f,"
                     "\"raster_note\":\"not compared (ruled): the accepted nominal-cadence limit\",",
                     hz_seen, hz_seen * 1000u, period_seen, (unsigned long long)delta, hz_seen * 1000u, runs, refused_by_j813,
                     raster.pclk_10khz, (unsigned)(raster.hactive + raster.hblank), (unsigned)(raster.vactive + raster.vblank),
                     (double)raster.pclk_10khz * 1e4 / ((double)(raster.hactive + raster.hblank) * (double)(raster.vactive + raster.vblank)),
                     (double)(raster.hactive + raster.hblank) * (double)(raster.vactive + raster.vblank) * 1e3 / (double)raster.pclk_10khz,
                     (double)(raster.hactive + raster.hblank) * (double)(raster.vactive + raster.vblank) * 1e3 / (double)raster.pclk_10khz - (double)period_seen);
        }
        end(x);
        /* Half a step for every rate: both numbers come from one RefreshHz and the period is rounded to
         * the nearest 100 ns, so |period x mHz - 10^10| <= mHz / 2 whatever the rate. */
        begin("fp21-half-step-every-rate");
        {
            unsigned bad = 0, rates = 0;
            for (uint32_t hz = 1; hz <= 1000u; hz++) {
                uint32_t p = 0;
                uint64_t s, dlt;
                if (asi_disp_fixed_refresh_period_100ns(hz, &p) != ASI_DISP_OK) { bad++; continue; }
                rates++;
                s = (uint64_t)p * (uint64_t)(hz * 1000u);
                dlt = s > UINT64_C(10000000000) ? s - UINT64_C(10000000000) : UINT64_C(10000000000) - s;
                if (2u * dlt > (uint64_t)hz * 1000u || !agxw_unified_cadence_matches(p, hz * 1000u)) bad++;
            }
            check(rates == 1000u && bad == 0, "1..1000 Hz: the core's period is within half a step of 10^10/mHz and passes");
            snprintf(x, sizeof(x), "\"rates\":%u,\"outside_half_step\":%u,", rates, bad);
        }
        end(x);
        start_case("fp21-equal", TRUE, 166667u, 60000u, 60u, TRUE, NULL);
        start_case("fp21-off-by-one", TRUE, 166666u, 60000u, 60u, TRUE, "\"note\":\"the other neighbour of exact 166666.67\",");
        start_case("fp21-120hz-equal", TRUE, 83333u, 120000u, 120u, TRUE, "\"note\":\"rule check only; the J813 timing refuses 120 Hz\",");
        start_case("fp21-not-unified-owner", FALSE, 166669u, 60000u, 60u, TRUE,
                   "\"note\":\"the check is the unified owner's; other owners keep their path (POST-only here)\",");
    }
    start_case("fp21-wrong", TRUE, 166669u, 60000u, 60u, FALSE, "\"note\":\"2.33 steps from exact\",");
    if (!only_wrong) {
        start_case("fp21-wrong-120hz-period", TRUE, 83333u, 60000u, 60u, FALSE, NULL);
        start_case("fp21-wrong-just-outside", TRUE, 166668u, 60000u, 60u, FALSE, "\"note\":\"1.33 steps from exact\",");
    }
}

/* FP20: GetScanLine for the unified owner refuses and fabricates nothing. */
static void fp20_case(void)
{
    PAGXW_ADAPTER a = fresh(TRUE, 166667u, 60000u, 60u);
    DXGKARG_GETSCANLINE args;
    NTSTATUS st;
    begin("fp20");
    memset(&args, 0x5a, sizeof(args)); args.VidPnTargetId = APPLE_DISPLAY_VIDPN_TARGET_ID;
    st = AgxwGetScanLine((HANDLE)a, &args);
    check(st == STATUS_NOT_SUPPORTED, "fp20: GetScanLine returns STATUS_NOT_SUPPORTED for the unified owner");
    check(args.InVerticalBlank == 0x5a && args.ScanLine == 0x5a5a5a5au, "fp20: no scan line or vblank state is written");
    release_adapter(a);
    a = fresh(FALSE, 166667u, 60000u, 60u);
    memset(&args, 0x5a, sizeof(args)); args.VidPnTargetId = APPLE_DISPLAY_VIDPN_TARGET_ID;
    check(AgxwGetScanLine((HANDLE)a, &args) == STATUS_SUCCESS && args.InVerticalBlank == TRUE && args.ScanLine == 0,
          "contrast: another owner keeps the legacy always-in-vblank answer");
    release_adapter(a);
    end(NULL);
}

/* FP22: a started unified owner with frame 1 on the panel (cookie C1) and frame 2 in flight
 * (swap 7, address P2). Ticks run the actual timer callback and, when it queued it, the actual worker. */
#define C1 INT64_C(0x0000000010000000)
#define P2 INT64_C(0x0000000020000000)
static PAGXW_ADAPTER started_owner(void)
{
    PAGXW_ADAPTER a = fresh(TRUE, 166667u, 60000u, 60u);
    if (AgxwStartDisplayFlip(a) != STATUS_SUCCESS) { fprintf(stderr, "FAIL setup: start\n"); exit(4); }
    m.maps = 0; /* the start's two slot maps (fix b); the FP22 ticks must map nothing */
    a->Started = TRUE; a->DisplayStarted = TRUE; a->DisplayFlipPoisoned = 0;
    a->DisplayVsyncEnabled = 1; a->DisplayVsyncLegacyEnabled = 1;  /* dxgkrnl enabled CRTC_VSYNC */
    a->DisplayFlipDisplayedAddress = C1; a->DisplayFlipDisplayedAddressValid = 1;
    a->DisplayFlipCompletedGeneration = 1;
    a->DisplayScanoutSurfaces[0].InUse = TRUE; a->DisplayScanoutSurfaces[0].PrimaryAddress.QuadPart = C1;
    a->DisplayScanoutSurfaces[0].PhysicalReferenceCount = 1040; a->DisplayScanoutSurfaces[0].LastUseGeneration = 1;
    a->DisplayScanoutSurfaces[1].InUse = TRUE; a->DisplayScanoutSurfaces[1].PrimaryAddress.QuadPart = P2;
    a->DisplayScanoutSurfaces[1].PhysicalReferenceCount = 1040; a->DisplayScanoutSurfaces[1].LastUseGeneration = 2;
    a->DisplayPendingPresent.SwapId = 7; a->DisplayPendingPresent.Surface = &a->DisplayScanoutSurfaces[1];
    a->DisplayPendingPresent.PrimaryAddress.QuadPart = P2; a->DisplayPendingPresent.Generation = 2;
    a->DisplayPendingPresentSetAddressFlags = (LONG)AGXW_DISPLAY_FLIP_FLAG_CONTENT_PROMISED;
    a->DisplayPendingPresent.InUse = 1;
    m.notifies = 0; m.queue_dpc = 0;
    return a;
}
static int tick(PAGXW_ADAPTER a)
{
    unsigned before = m.notifies;
    queued_item = NULL;
    AgxwDisplayVsyncTimerCallback((PEX_TIMER)&m, a);
    if (queued_item == &a->DisplayVsyncWorkItem) AgxwDisplayVsyncWorker(a);
    return m.notifies == before + 1 && m.last_type == DXGK_INTERRUPT_CRTC_VSYNC;
}
static int held(PAGXW_ADAPTER a)
{
    return a->DisplayFlipDisplayedAddress == C1 && a->DisplayFlipCompletedGeneration == 1 &&
           a->DisplayPendingPresent.InUse == 1 && a->DisplayScanoutSurfaces[0].InUse &&
           a->DisplayScanoutSurfaces[1].InUse && a->DisplayScanoutSurfaces[0].PhysicalReferenceCount == 1040 &&
           a->DisplayScanoutSurfaces[1].PhysicalReferenceCount == 1040 && m.unmaps == 0 && m.retired_queries == 0 &&
           m.presents == 0 && m.maps == 0 && m.frees == 0;
}
static void d590(uint32_t swap)
{
    struct apple_display_present_completion e;
    memset(&e, 0, sizeof(e)); e.swap_id = swap; e.status = APPLE_DISPLAY_PRESENT_COMPLETED;
    m.callback(m.callback_context, &e);
}
static void fp22_cases(int only_late)
{
    PAGXW_ADAPTER a;
    unsigned ok_ticks, all_old;
    char x[256];

    /* Late: the D590 of swap 7 arrives after 300 nominal ticks (5 s at 60 Hz). */
    a = started_owner();
    begin("fp22-late");
    ok_ticks = all_old = 0;
    for (unsigned i = 0; i < 300u; i++) {
        ok_ticks += (unsigned)tick(a);
        all_old += m.last_address == C1;
    }
    check(ok_ticks == 300u, "fp22: every tick publishes one CRTC_VSYNC");
    check(all_old == 300u, "fp22: the displayed cookie does not advance: every tick reports frame 1's cookie");
    check(held(a), "fp22: frames hold and nothing is released by time (pending kept, surfaces and references kept, no unmap/retire query)");
    check(!AgxwDisplayDrainOneCompletion(a), "fp22: with no D590 there is nothing to drain");
    d590(7);
    check(m.service_dpc == 1, "the late D590 is queued for the drain");
    check(AgxwDisplayDrainOneCompletion(a) && !AgxwDisplayDrainOneCompletion(a), "the drain takes exactly that completion");
    check(a->DisplayFlipDisplayedAddress == P2 && a->DisplayFlipCompletedGeneration == 2,
          "only the exact D590 advances the cookie and the completed generation");
    check(tick(a) && m.last_address == P2, "the next tick reports frame 2's cookie");
    snprintf(x, sizeof(x), "\"ticks_before_d590\":300,\"cookie_before\":\"0x%llx\",\"cookie_after\":\"0x%llx\",",
             (unsigned long long)C1, (unsigned long long)a->DisplayFlipDisplayedAddress);
    end(x);
    release_adapter(a);
    if (only_late)
        return;

    /* Never: 3600 ticks (60 s), then an unrelated D590 (swap 99): still nothing advances or is released. */
    a = started_owner();
    begin("fp22-never");
    ok_ticks = all_old = 0;
    for (unsigned i = 0; i < 3600u; i++) {
        ok_ticks += (unsigned)tick(a);
        all_old += m.last_address == C1;
    }
    check(ok_ticks == 3600u && all_old == 3600u, "fp22: 3600 ticks, every one reports frame 1's cookie");
    check(held(a), "fp22: after 60 s of ticks frames hold and nothing is released by time");
    d590(99);
    check(AgxwDisplayDrainOneCompletion(a), "an unrelated completion is drained");
    check(held(a) && a->DisplayUncorrelatedCompletions == 1 && a->DisplayCompletionTokenMismatchCount == 1,
          "fp22: an unrelated D590 retires nothing and moves no cookie (counted as a token mismatch)");
    for (unsigned i = 0; i < 60u; i++) all_old += tick(a) && m.last_address == C1;
    check(all_old == 3660u && held(a), "fp22: ticks after it still report frame 1");
    end("\"ticks\":3660,\"unrelated_d590\":99,");
    release_adapter(a);
}

int main(int argc, char **argv)
{
    const char *what;
    if (argc != 3) { fprintf(stderr, "usage: workflow CASES_DIR all|fp21-wrong|fp22-late|fp20\n"); return 2; }
    cases_dir = argv[1]; what = argv[2];
    if (!strcmp(what, "all") || !strcmp(what, "fp21-wrong")) fp21_cases(strcmp(what, "all") != 0);
    if (!strcmp(what, "all") || !strcmp(what, "fp20")) fp20_case();
    if (!strcmp(what, "all") || !strcmp(what, "fp22-late")) fp22_cases(strcmp(what, "all") != 0);
    printf("{\"result\":\"%s\",\"checks\":%u,\"failures\":%u,\"cases\":\"%s\"}\n", failures ? "FAIL" : "PASS", checks,
           failures, what);
    return failures ? 1 : 0;
}
