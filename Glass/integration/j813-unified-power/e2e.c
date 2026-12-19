/* SPDX-License-Identifier: MIT */
/*
 * J813 unified owner, its ending paths (run.py lists the extracted bodies).
 *
 * Actual bodies: AddDevice, the unified backend start and the unified arm's
 * consumption, the lifecycle start-failure record, Stop (unified and the G14
 * entry: submission drain, AgxwStopGpuDevice), the retained-stop finalize,
 * Remove, SetPowerState with the DMA fail-stop quiesce, AppleDisplay's
 * SetPowerState (J813 session build), its embedded remove and the J813
 * inventory claim (file-static), the J813 owner's active/panel-power entries,
 * and the unified preflight (AgxwUnifiedPreflight with its identity,
 * parameter read and RAM-overlap helpers, the resource core, the display
 * range validator, the admission core and the no-producer gate's version).
 * Modelled here: dxgkrnl (GetDeviceInformation hands the 16-entry J813 list),
 * the registry, the G17 firmware and DCP session, and every G14 entry. A G14 ASC, RTKit, PMGR or DCP-RTKit entry increments
 * `hw_touches` and names itself in the trace.
 */
#include <assert.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "agxw_contract.h"
#include "agxw_unified_admission.h"
#include "agxw_unified_resources.h"
#include "agxw_agx3_boot.h"
#include "agxw_kmd_wait.h"
#include "agxw_lifecycle.h"
#include "agxw_tdr_policy.h"

/* ---- Windows types and services ------------------------------------------------- */
typedef int32_t NTSTATUS;
typedef int32_t LONG;
typedef int64_t LONG64, LONGLONG;
typedef uint64_t ULONGLONG, ULONG_PTR, ULONG64;
typedef uint32_t ULONG, UINT, *PULONG;
typedef uint8_t BOOLEAN, UCHAR, *PBOOLEAN;
typedef void VOID, *PVOID;
typedef size_t SIZE_T;
typedef const wchar_t *PCWSTR;
typedef ULONG D3DDDI_VIDEO_PRESENT_TARGET_ID;
typedef int EX_PUSH_LOCK, KSPIN_LOCK, FAST_MUTEX;
typedef struct { int64_t QuadPart; } LARGE_INTEGER, PHYSICAL_ADDRESS;
typedef struct _LIST_ENTRY { struct _LIST_ENTRY *Flink, *Blink; } LIST_ENTRY;
typedef struct { void (*Routine)(PVOID); PVOID Parameter; } WORK_QUEUE_ITEM;
typedef struct { int unused; } DEVICE_OBJECT, *PDEVICE_OBJECT;
typedef uint16_t USHORT;
#define CmResourceTypeMemory 3
/* The WDK's packed layout (20-byte descriptors after a 20-byte header): the
 * preflight's resource walk reads the list's bytes (RESOURCE-WALK-FAILURES.md). */
#pragma pack(push, 4)
typedef struct {
    UCHAR Type, ShareDisposition;
    USHORT Flags;
    union { struct { LARGE_INTEGER Start; ULONG Length; } Memory;
            struct { ULONG Level, Vector; uint64_t Affinity; } Interrupt; } u;
} CM_PARTIAL_RESOURCE_DESCRIPTOR, *PCM_PARTIAL_RESOURCE_DESCRIPTOR;
typedef struct {
    USHORT Version, Revision;
    ULONG Count;
    CM_PARTIAL_RESOURCE_DESCRIPTOR PartialDescriptors[AGXW_UNIFIED_RESOURCES];
} CM_PARTIAL_RESOURCE_LIST, *PCM_PARTIAL_RESOURCE_LIST;
typedef struct { int InterfaceType; ULONG BusNumber; CM_PARTIAL_RESOURCE_LIST PartialResourceList; }
    CM_FULL_RESOURCE_DESCRIPTOR;
typedef struct { ULONG Count; CM_FULL_RESOURCE_DESCRIPTOR List[1]; } CM_RESOURCE_LIST, *PCM_RESOURCE_LIST;
#pragma pack(pop)
_Static_assert(sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR) == 20 &&
               offsetof(CM_RESOURCE_LIST, List[0].PartialResourceList.PartialDescriptors) == 20,
               "model CM layout is the WDK's");
typedef struct { PCM_RESOURCE_LIST TranslatedResourceList; } DXGK_DEVICE_INFO;
typedef struct {
    ULONG Size;
    PVOID DeviceHandle;
    NTSTATUS (*DxgkCbGetDeviceInformation)(PVOID DeviceHandle, DXGK_DEVICE_INFO *Info);
} DXGKRNL_INTERFACE;
typedef struct { ULONG unused; } DXGK_START_INFO;
typedef struct { ULONG Width, Height, Pitch; LARGE_INTEGER PhysicAddress; } DXGK_DISPLAY_INFORMATION,
    *PDXGK_DISPLAY_INFORMATION;
typedef enum { PowerDeviceUnspecified, PowerDeviceD0, PowerDeviceD1, PowerDeviceD2, PowerDeviceD3 }
    DEVICE_POWER_STATE;
typedef enum { PowerActionNone, PowerActionReserved, PowerActionSleep, PowerActionHibernate,
               PowerActionShutdown, PowerActionShutdownReset, PowerActionShutdownOff,
               PowerActionWarmEject } POWER_ACTION;
#define TRUE 1
#define FALSE 0
#define CONST const
#define FORCEINLINE static inline
#define __forceinline inline
#define _Use_decl_annotations_
#define _In_
#define _Inout_
#define _Out_
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define STATUS_SUCCESS ((NTSTATUS)0x00000000)
#define STATUS_PENDING ((NTSTATUS)0x00000103)
#define STATUS_DEVICE_BUSY ((NTSTATUS)0x80000011)
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000D)
#define STATUS_ACCESS_DENIED ((NTSTATUS)0xC0000022)
#define STATUS_REVISION_MISMATCH ((NTSTATUS)0xC0000059)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009A)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BB)
#define STATUS_DEVICE_CONFIGURATION_ERROR ((NTSTATUS)0xC0000182)
#define STATUS_DRIVER_INTERNAL_ERROR ((NTSTATUS)0xC0000183)
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xC0000184)
#define STATUS_PNP_REBOOT_REQUIRED ((NTSTATUS)0xC00002D2)
#define STATUS_DEVICE_HARDWARE_ERROR ((NTSTATUS)0xC0000483)
#define STATUS_GRAPHICS_INVALID_FREQUENCY ((NTSTATUS)0xC01E031EL)
#define PASSIVE_LEVEL 0
#define KernelMode 0
#define POOL_FLAG_NON_PAGED 0x40
#define VIDEO_TDR_FAILURE 0x116
#define DISPLAY_ADAPTER_HW_ID 0xFFFFFFFFu
#define DPFLTR_IHVVIDEO_ID 0
#define DPFLTR_INFO_LEVEL 3
#define DPFLTR_ERROR_LEVEL 0
#define FIELD_OFFSET(T, F) offsetof(T, F)
#define RTL_SIZEOF_THROUGH_FIELD(T, F) (offsetof(T, F) + sizeof(((T *)0)->F))
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define RtlCopyMemory(p, q, n) memcpy((p), (q), (n))
#define InitializeListHead(l) ((l)->Flink = (l)->Blink = (l))
#define IsListEmpty(l) ((l)->Flink == (l))

static char events[16384];
static unsigned used, checks, failures, case_checks, case_failures;
static int irql, lock_depth, hw_touches, bugchecks, stall_us;
static unsigned allocs, frees;
static void event(const char *s)
{
    size_t n = strlen(s);
    if (used + n + 2 >= sizeof(events))
        return;
    memcpy(events + used, s, n);
    used += (unsigned)n;
    events[used++] = ' ';
    events[used] = 0;
}
static void touch(const char *what)
{
    char b[96];
    hw_touches++;
    snprintf(b, sizeof(b), "HW:%s", what);
    event(b);
}
static void check(int v, const char *s)
{
    checks++, case_checks++;
    if (!v) {
        failures++, case_failures++;
        fprintf(stderr, "FAIL %s trace=%s\n", s, events);
    }
}
static int has(const char *e) { return strstr(events, e) != NULL; }
static void clear_trace(void) { events[0] = 0, used = 0; }

static LONG InterlockedExchange(volatile LONG *p, LONG v) { LONG o = *p; *p = v; return o; }
static LONG InterlockedIncrement(volatile LONG *p) { return ++*p; }
static LONG InterlockedDecrement(volatile LONG *p) { return --*p; }
static LONG InterlockedOr(volatile LONG *p, LONG v) { LONG o = *p; *p |= v; return o; }
static LONG InterlockedCompareExchange(volatile LONG *p, LONG v, LONG c)
{ LONG o = *p; if (o == c) *p = v; return o; }
static LONG64 InterlockedExchange64(volatile LONG64 *p, LONG64 v) { LONG64 o = *p; *p = v; return o; }
static int KeGetCurrentIrql(void) { return irql; }
static void KeMemoryBarrier(void) {}
static void KeEnterCriticalRegion(void) {}
static void KeLeaveCriticalRegion(void) {}
static void ExAcquirePushLockExclusive(EX_PUSH_LOCK *l) { (void)l; lock_depth++; }
static void ExReleasePushLockExclusive(EX_PUSH_LOCK *l) { (void)l; lock_depth--; }
static void ExAcquirePushLockShared(EX_PUSH_LOCK *l) { (void)l; lock_depth++; }
static void ExReleasePushLockShared(EX_PUSH_LOCK *l) { (void)l; lock_depth--; }
static void ExAcquireFastMutex(FAST_MUTEX *m) { (void)m; lock_depth++; }
static void ExReleaseFastMutex(FAST_MUTEX *m) { (void)m; lock_depth--; }
static void KeStallExecutionProcessor(ULONG us) { stall_us += (int)us; }
static void ExInitializePushLock(EX_PUSH_LOCK *l) { *l = 0; }
static void KeInitializeSpinLock(KSPIN_LOCK *l) { *l = 0; }
static void ExInitializeFastMutex(FAST_MUTEX *m) { *m = 0; }
static void ExInitializeWorkItem(WORK_QUEUE_ITEM *w, void (*r)(PVOID), PVOID p) { w->Routine = r; w->Parameter = p; }
static ULONG DbgPrintEx(ULONG c, ULONG l, const char *f, ...) { (void)c, (void)l, (void)f; return 0; }
static void KeBugCheckEx(ULONG code, ULONG_PTR a, ULONG_PTR b, ULONG_PTR c, ULONG_PTR d)
{
    (void)a, (void)b, (void)c, (void)d;
    bugchecks++;
    event(code == VIDEO_TDR_FAILURE ? "BUGCHECK:VIDEO_TDR_FAILURE" : "BUGCHECK");
}

/* ---- the display device ------------------------------------------------------------ */
#define APPLE_DISPLAY_CHILD_UID 0u
#define APPLE_DISPLAY_VIDPN_TARGET_ID 0u
#define APPLE_DISPLAY_VIDPN_SOURCE_COUNT 1
#define APPLE_DISPLAY_CHILD_COUNT 1
#define APPLE_DISPLAY_RUNTIME_SAMPLED_BRIGHTNESS 0x10u
#define APPLE_DISPLAY_POOL_TAG 9
#define ASI_DISP_OK 0
struct apple_display_runtime_telemetry_v1 { int32_t last_brightness_status; uint32_t sampled; };
typedef struct APPLE_DISPLAY_DEVICE {
    BOOLEAN Started, ScanoutQuiescing, DcpTakeoverActive, BrightnessInterfaceEnabled;
    BOOLEAN BrightnessUpdatePending, ActiveFixed120Enabled, EmbeddedResourceInventoryReady;
    BOOLEAN PostDisplayOwned, InheritedFallbackActive;
    FAST_MUTEX DcpRuntimeLock;
    LIST_ENTRY ScanoutList;
    DEVICE_POWER_STATE AdapterPowerState;
    ULONG ActiveRefreshHz, ActiveDcpTimingFps16_16;
    volatile LONG RefreshResumeLastStatus, RefreshResumeRateMismatchCount,
        RefreshResumeSelectedFps16_16, RefreshResumeSuccessCount;
    struct apple_display_runtime_telemetry_v1 RuntimeTelemetry;
    int ScanoutState;
    struct { ULONG stage; } StartTelemetry;
    struct {
        BOOLEAN Present;
        struct {
            BOOLEAN IbootReady, PanelPowered, DcpepReady, BrightnessUpdatePending, Booted,
                IomfbClientOpen;
            ULONG BootStage, DcpClientMode, SelectedTimingFps16_16;
            struct { struct { BOOLEAN booted; } rtkit; } Transport;
        } Rtkit;
    } DcpPlatform;
} APPLE_DISPLAY_DEVICE, *PAPPLE_DISPLAY_DEVICE;
static PAPPLE_DISPLAY_DEVICE AppleDisplayFromContext(PVOID c) { return (PAPPLE_DISPLAY_DEVICE)c; }
/* Every G14 (J414s) DCP RTKit entry is a hardware touch on this owner. */
static BOOLEAN AppleDisplayRtkitPlatformHasCrashed(void *r) { (void)r; touch("dcp-rtkit-hascrashed"); return FALSE; }
static NTSTATUS AppleDisplayRtkitPlatformSetPanelPower(void *r, BOOLEAN on) { (void)r, (void)on; touch("dcp-rtkit-panel-power"); return STATUS_SUCCESS; }
static NTSTATUS AppleDisplayRtkitPlatformQuiesce(void *r) { (void)r; touch("dcp-rtkit-quiesce"); return STATUS_SUCCESS; }
static NTSTATUS AppleDisplayRtkitPlatformBoot(void *r, BOOLEAN f) { (void)r, (void)f; touch("dcp-rtkit-boot"); return STATUS_SUCCESS; }
static ULONG AppleDisplayDcpClientMode(PAPPLE_DISPLAY_DEVICE d) { (void)d; return 0; }
static int asi_disp_j414s_select_fixed_refresh(BOOLEAN a, BOOLEAN b, BOOLEAN c, ULONG d, ULONG *o) { (void)a, (void)b, (void)c, (void)d; *o = 0; touch("j414s-refresh"); return 0; }
static void asi_disp_scanout_state_restore_inherited(int *s) { (void)s; touch("scanout-restore-inherited"); }
static void asi_disp_scanout_state_retire_all(int *s) { (void)s; touch("scanout-retire-all"); }
static NTSTATUS AppleDisplaySetSourceVisibilityLocked(PAPPLE_DISPLAY_DEVICE d, BOOLEAN v) { (void)d, (void)v; event("source-visibility"); return STATUS_SUCCESS; }
static void AppleDisplayCursorFirmwareStateLostLocked(PAPPLE_DISPLAY_DEVICE d, BOOLEAN v) { (void)d, (void)v; touch("cursor-lost"); }
static NTSTATUS AppleDisplayReplayCursorLocked(PAPPLE_DISPLAY_DEVICE d) { (void)d; touch("cursor-replay"); return STATUS_SUCCESS; }
static void AppleDisplayBrightnessMarkPendingLocked(PAPPLE_DISPLAY_DEVICE d) { (void)d; }
static NTSTATUS AppleDisplayBrightnessApplyDesiredLocked(PAPPLE_DISPLAY_DEVICE d) { (void)d; touch("brightness-apply"); return STATUS_SUCCESS; }
static void AppleDisplayRuntimeTelemetrySnapshotLocked(PAPPLE_DISPLAY_DEVICE d, struct apple_display_runtime_telemetry_v1 *s) { (void)d, (void)s; }
static void AppleDisplayPublishRuntimeTelemetry(PAPPLE_DISPLAY_DEVICE d, struct apple_display_runtime_telemetry_v1 *s, BOOLEAN f) { (void)d, (void)s, (void)f; }
static void AppleDisplayWriteDiagValue(PAPPLE_DISPLAY_DEVICE d, const wchar_t *n, ULONG v, BOOLEAN f) { (void)d, (void)n, (void)v, (void)f; }
static void AppleDisplayDrainPresentCallbacks(PAPPLE_DISPLAY_DEVICE d) { (void)d; event("drain-present-callbacks"); }
/* AppleDisplayRemoveDeviceCommon's internals. On a device whose start never
 * ran (no DCP platform) none of them touches hardware; with the platform
 * present or the device started, the release and final hand-off are touches. */
static void AppleDisplayCursorCloseAdmissionLocked(PAPPLE_DISPLAY_DEVICE d) { (void)d; }
static NTSTATUS AppleDisplayInterfaceCloseAdmission(PAPPLE_DISPLAY_DEVICE d) { (void)d; return STATUS_SUCCESS; }
static void AppleDisplayClosePresentCallback(PAPPLE_DISPLAY_DEVICE d) { (void)d; }
static LONG AppleDisplayInterfaceReferenceCount(PAPPLE_DISPLAY_DEVICE d) { (void)d; return 0; }
static NTSTATUS AppleDisplayPrepareFinalHandoffLocked(PAPPLE_DISPLAY_DEVICE d, BOOLEAN a, BOOLEAN b)
{ (void)a, (void)b; if (d->DcpPlatform.Present || d->Started) touch("display-final-handoff"); return STATUS_SUCCESS; }
static NTSTATUS AppleDisplayStopAsyncConsumers(PAPPLE_DISPLAY_DEVICE d) { (void)d; return STATUS_SUCCESS; }
static NTSTATUS AppleDisplayDcpPlatformRelease(void *p)
{ if (*(BOOLEAN *)p) touch("display-dcp-release"); return STATUS_SUCCESS; }
static void AppleDisplayQuiesceChildConnect(PAPPLE_DISPLAY_DEVICE d) { (void)d; }
static void AppleDisplayUnmapFrameBuffer(PAPPLE_DISPLAY_DEVICE d) { (void)d; }
static BOOLEAN AppleDisplayReleaseAsyncOwner(PAPPLE_DISPLAY_DEVICE d) { (void)d; return TRUE; }

/* The J813 owner (AppleDisplayDirectSessionPlatform.c): its run record and
 * session are modelled; AppleDisplayDirectOwnerActive/SetPanelPower are actual.
 * The external scanout is the one the flip start maps (ScanoutMap acquires
 * it; asi_direct_external_acquire sets active). */
struct asi_direct_owner { int panel_on; };
struct asi_direct_session { int unused; };
struct asi_direct_gate { int unused; };
struct asi_direct_external { int active; };
typedef struct _DIRECT_SESSION_RUN {
    struct asi_direct_gate *Gate;
    struct asi_direct_session *Session;
    BOOLEAN Stopped, Quiescing;
    struct asi_direct_owner Owner;
    struct asi_direct_external External;
    volatile LONG Dirty;
} J813S_RUN, *PDIRECT_SESSION_RUN;
static J813S_RUN owner_run;
static struct asi_direct_session owner_session;
static struct asi_direct_gate owner_gate;
static PDIRECT_SESSION_RUN J813sOwner;
static int swaps;
static void J813sLock(PDIRECT_SESSION_RUN r) { (void)r; lock_depth++; }
static void J813sUnlock(PDIRECT_SESSION_RUN r) { (void)r; lock_depth--; }
static int asi_direct_owner_panel_power(struct asi_direct_owner *o, struct asi_direct_session *s,
                                      struct asi_direct_gate *g, int on)
{   /* SessionCore: D3 -> asi_direct_session_blank (a DCP swap), D0 ->
     * asi_direct_session_present_scanout (a DCP swap). */
    (void)s, (void)g;
    swaps++;
    event(on ? "DCP-SWAP:restore" : "DCP-SWAP:blank");
    o->panel_on = on;
    return 0;
}
static NTSTATUS AppleDisplayDirectOwnerTryStop(void)
{ if (J813sOwner != NULL) event("owner-trystop"); return STATUS_SUCCESS; }

/* ---- the adapter ------------------------------------------------------------------- */
struct agxw_hardware_profile { int id; struct { uint32_t l0_bit; } uat; };
#define AGXW_PROFILE_J813 3
static const struct agxw_hardware_profile j813_profile = { AGXW_PROFILE_J813, { 42 } };
struct ntasi_asc_message { uint64_t words[2]; };
struct live_table { uint32_t live_count; };
#define AGXW_POOL_TAG 1
#define AGXW_MAILBOX_RING_TAG 2
#define AGXW_APPLICATION_RING_TAG 3
#define AGXW_MAILBOX_RING_CAPACITY 8193u
#define AGXW_APPLICATION_RING_CAPACITY 1025u
#define AGXW_MAILBOX_WORK_ACTIVE 0x1L
#define AGXW_MAILBOX_WORK_CLOSED 0x4L
#define AGXW_DMA_STOP_POLL_LIMIT 2000u
#define AGXW_DMA_STOP_POLL_STALL_US 50u
#define AGXW_START_MODE_FULL 2
#define AGXW_START_MODE_G17_RENDER 4
#define AGXW_ADMISSION_DISPLAY_START 1
#define AGXW_DIAG_PERSIST_LIFECYCLE 1
#define AGXW_SUBMIT_DRAIN_POLL_MS 5
#define AGXW_HW_OK 0
#define NTASI_AGX_QUEUE_FAULT_RESET 4
#define AGXW_J414S_CHIP_ID 0x6020u
#define AGXW_J414S_GPU_GENERATION 14u
typedef struct _AGXW_ADAPTER {
    PDEVICE_OBJECT PhysicalDeviceObject;
    SIZE_T ApertureSegmentSize;
    volatile LONG TunableDiagnosticsLevel;
    LIST_ENTRY BackingPoolElasticList;
    struct ntasi_asc_message *MailboxRing, *ApplicationRing;
    WORK_QUEUE_ITEM MailboxWorkItem;
    EX_PUSH_LOCK DeviceLock;
    KSPIN_LOCK LegacySchedulerLock;
    FAST_MUTEX DxgkInterruptSynchronizeMutex;
    volatile LONG DxgkInterruptSynchronizeOwner;
    int CompletionStore, HardwareOps;
    struct live_table ContextTable, VmTable, UserUat;
    struct { uint32_t acquired_mask; } HardwareState;
    struct agxw_lifecycle_state Lifecycle;
    struct agxw_adapter_identity Identity;
    APPLE_DISPLAY_DEVICE Display;
    struct agxw_unified_inventory J813UnifiedResources;
    BOOLEAN DisplayInitialized, DisplayStarted, J813UnifiedResourcesReady, J813NoGpuProducer;
    BOOLEAN J813UnifiedArmConsumed, J813UnifiedShown, J813UnifiedKept;
    volatile LONG DisplayVsyncEnabled, DisplayVsyncLegacyEnabled, DisplayVsyncMpoEnabled,
        DisplayVsyncMpo2Enabled;
    PVOID DisplayVsyncTimer;
    volatile LONG DisplayScanoutCallbackRegistered, DisplayVsyncRundownCompleted;
    int DisplayVsyncRundown; /* EX_RUNDOWN_REF */
    struct {
        NTSTATUS (*RegisterPresentCompletion)(PVOID Context, PVOID Callback, PVOID CallbackContext);
        struct { PVOID Context; } InterfaceHeader;
    } DisplayScanoutInterface;
    BOOLEAN Started, Stopping, HardwarePrepared, FirmwareBooted, G17PrimaryWriteContract;
    BOOLEAN PnpRetainedStop, PowerDomainsAcquired, AscCpuStarted, RtkitInitialized,
        InitdataPublished;
    PVOID G17Session, G17PrimaryPool;
    int StartMode, StartPolicy;
    const struct agxw_hardware_profile *HardwareProfile;
    struct { ULONG reported_va_bits; } Probe;
    DXGKRNL_INTERFACE DxgkInterface;
    ULONG DxgkInterfaceSize;
    DXGK_START_INFO DxgkStartInfo;
    struct { BOOLEAN active; } GpuPower;
    struct { uint32_t recovery_required; } FirmwareState;
    struct { struct { BOOLEAN booted; } rtkit; } RtkitTransportState;
    int AscTransport;
    volatile LONG SubmitStopping, SubmitInFlight, SubmitDrainRemaining, TdrDeferredAbandon,
        TdrDmaQuiesced, TdrFirmwareHalted, TdrInPlaceRecoveryPrepared, TdrInPlaceRecoveryReady,
        CompletionPoisoned, MailboxPoisoned, PagingPoisoned, MailboxQuiescing,
        MailboxWorkQueued, LifecycleRestartStage, LifecycleRestartStatus, LifecycleOwnerMask,
        LifecycleOwnerPolls, J813UnifiedStopBusy, FirmwareDownCount, FirmwareDownFirstSite,
        AcceptedSubmissionCount, MailboxRingHead, MailboxRingTail, ApplicationRingHead,
        ApplicationRingTail, HardwareCompletionPollWorkQueued,
        HardwareCompletionPollWorkActive, SchedulerDpcActive, SubmissionPublicationInFlight,
        CompletionNotificationDrainOwner, ApplicationCompletionDrainOwner,
        LegacySchedulerDrainOwner, PreemptNotificationDrainOwner, PnpStopAttempts,
        PnpStopSuccesses;
    ULONG J813UnifiedStopStage;
    struct agxw_kmd_wait_record KmdWaits;
} AGXW_ADAPTER, *PAGXW_ADAPTER;
#define AGXW_CONTEXT_MAGIC 0x54584347u
typedef struct { ULONG Magic; PAGXW_ADAPTER Adapter; } AGXW_CONTEXT, *PAGXW_CONTEXT;
typedef struct { int unused; } DXGKARG_COMMITVIDPN, DXGKARG_PRESENT, DXGKARG_SETVIDPNSOURCEADDRESS,
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY, DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3;

/* What can call back into dxgkrnl after a kept exit, modelled as armed
 * producers: the 2 ms completion poll (armed by the start), the scheduler
 * completion timer, the synthesized vsync ExTimer (ControlInterrupt), the
 * display's child-connect timer (QueryChildStatus). */
static int poll_armed, sched_armed, vsync_armed, child_armed, dpc_flushes;
static int vsync_timer_object;
typedef PVOID PEX_TIMER;
/* The present-completion callback the flip start registers: the DCP owner
 * thread's D590 delivery reaches DxgkCbQueueDpc while it is registered. A
 * vsync worker past its gate calls DxgkCbNotifyInterrupt when it runs; the
 * rundown wait lets it finish first. */
static int present_cb_registered, d590_dxgkcb, vsync_worker_past_gate, notify_after_remove;
static NTSTATUS register_present_completion(PVOID ctx, PVOID cb, PVOID cbctx)
{
    (void)ctx;
    if (cb == NULL && cbctx == NULL) {
        present_cb_registered = 0;
        event("UNREGISTER:present-completion");
    }
    return STATUS_SUCCESS;
}
static void deliver_d590(void)
{ if (present_cb_registered) { d590_dxgkcb++; event("DXGKCB:QueueDpc-from-D590"); } }
static BOOLEAN ExDeleteTimer(PVOID t, BOOLEAN cancel, BOOLEAN wait, PVOID p)
{ (void)cancel, (void)wait, (void)p; if (t == &vsync_timer_object) vsync_armed = 0; event("DELETE:vsync-timer"); return TRUE; }
static void ExWaitForRundownProtectionRelease(int *r)
{
    (void)r;
    if (vsync_worker_past_gate) { vsync_worker_past_gate = 0; event("vsync-worker-notified-before-return"); }
    event("WAIT:vsync-rundown");
}

/* ---- pool: the adapter's last state is kept when it is freed ---------------------- */
static struct {
    int freed;
    uint32_t phase, epoch;
    LONG pnp_stop_attempts, submit_stopping;
    BOOLEAN resources_ready, arm_consumed;
} freed_adapter;
static PVOID ExAllocatePool2(ULONG f, SIZE_T n, ULONG tag) { (void)f, (void)tag; allocs++; return calloc(1, n); }
static void ExFreePoolWithTag(PVOID p, ULONG tag)
{
    if (tag == AGXW_POOL_TAG && p != NULL) {
        PAGXW_ADAPTER a = p;
        freed_adapter.freed = 1;
        freed_adapter.phase = a->Lifecycle.phase, freed_adapter.epoch = a->Lifecycle.epoch;
        freed_adapter.pnp_stop_attempts = a->PnpStopAttempts;
        freed_adapter.submit_stopping = a->SubmitStopping;
        freed_adapter.resources_ready = a->J813UnifiedResourcesReady;
        freed_adapter.arm_consumed = a->J813UnifiedArmConsumed;
        event("FREE:adapter");
    }
    frees++;
    free(p);
}

/* ---- the registry: the driver key's values and the arms --------------------------- */
typedef PVOID HANDLE;
typedef wchar_t WCHAR;
typedef struct { USHORT Length, MaximumLength; const wchar_t *Buffer; } UNICODE_STRING;
typedef struct { HANDLE RootDirectory; UNICODE_STRING *ObjectName; ULONG Attributes; } OBJECT_ATTRIBUTES;
#define InitializeObjectAttributes(p, n, a, r, s) \
    ((p)->ObjectName = (n), (p)->Attributes = (a), (p)->RootDirectory = (r), (void)(s))
typedef struct { ULONG TitleIndex, Type, DataLength; UCHAR Data[1]; } KEY_VALUE_PARTIAL_INFORMATION,
    *PKEY_VALUE_PARTIAL_INFORMATION;
typedef struct { LARGE_INTEGER BaseAddress, NumberOfBytes; } PHYSICAL_MEMORY_RANGE, *PPHYSICAL_MEMORY_RANGE;
#define UNALIGNED
#define PLUGPLAY_REGKEY_DRIVER 2
#define KEY_READ 0x20019
#define KEY_WRITE 0x20006
#define KEY_QUERY_VALUE 0x1
#define OBJ_KERNEL_HANDLE 0x200
#define OBJ_CASE_INSENSITIVE 0x40
#define REG_DWORD 4
#define REG_BINARY 3
#define KeyValuePartialInformation 2
#define DevicePropertyHardwareID 1
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xC0000034)
#define KEY_SET_VALUE 0x2
#define REG_OPTION_NON_VOLATILE 0
#define REG_OPTION_VOLATILE 1
#define REG_CREATED_NEW_KEY 1
#define REG_OPENED_EXISTING_KEY 2
static int driver_key_handle, parameters_key_handle, remove_key_handle;
static int remove_key_volatile, remove_key_creates;
static NTSTATUS ZwCreateKey(HANDLE *k, ULONG access, OBJECT_ATTRIBUTES *o, ULONG title, PVOID cls,
                            ULONG options, ULONG *disposition)
{
    (void)access, (void)title, (void)cls;
    if (o->RootDirectory != NULL ||
        wcscmp(o->ObjectName->Buffer,
               L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\AppleAgxWddmUnifiedRemove") != 0)
        return STATUS_INVALID_PARAMETER;
    remove_key_creates++;
    remove_key_volatile = options == REG_OPTION_VOLATILE;
    *disposition = remove_key_creates == 1 ? REG_CREATED_NEW_KEY : REG_OPENED_EXISTING_KEY;
    *k = &remove_key_handle;
    return STATUS_SUCCESS;
}
/* The driver object, the PDO and their references: the pin keeps the image
 * and the device object the DCP owner's service thread uses. */
static int driver_object_refs, pdo_refs, other_refs;
static DEVICE_OBJECT driver_object_storage;
static PVOID AgxwDriverObject = &driver_object_storage;
static void ob_reference(PVOID o);
#define ObReferenceObject(o) ob_reference((PVOID)(o))
static ULONG reg_unified_arm, reg_dcp_session_arm;
static unsigned v1_writes, get_info_calls;
static ULONG v1_blocked;
static LONG v1_status;
static BOOLEAN RtlEqualUnicodeString(const UNICODE_STRING *a, const UNICODE_STRING *b, BOOLEAN ci)
{ (void)ci; return a->Length == b->Length && wcsncmp(a->Buffer, b->Buffer, a->Length / sizeof(wchar_t)) == 0; }
static NTSTATUS IoGetDeviceProperty(PDEVICE_OBJECT p, int which, ULONG cap, PVOID out, ULONG *bytes)
{   /* the unified device's hardware IDs: ACPI\AURA8171 */
    static const WCHAR ids[] = L"ACPI\\AURA8171\0";
    (void)p, (void)which;
    *bytes = sizeof(ids);
    if (cap < sizeof(ids)) return STATUS_INSUFFICIENT_RESOURCES;
    memcpy(out, ids, sizeof(ids));
    return STATUS_SUCCESS;
}
static int AgxwReadStartMode(PDEVICE_OBJECT p) { (void)p; return 2; /* AGXW_START_MODE_FULL */ }
static BOOLEAN AgxwReadDriverKeyDword(PDEVICE_OBJECT p, const wchar_t *name, ULONG *v)
{
    (void)p;
    if (wcscmp(name, L"AgxwUnifiedArm") != 0 || reg_unified_arm == 0) return FALSE;
    *v = reg_unified_arm;
    return TRUE;
}
static NTSTATUS ZwOpenKey(HANDLE *k, ULONG access, OBJECT_ATTRIBUTES *o)
{ (void)access; if (wcscmp(o->ObjectName->Buffer, L"Parameters") != 0) return STATUS_OBJECT_NAME_NOT_FOUND; *k = &parameters_key_handle; return STATUS_SUCCESS; }
static NTSTATUS ZwQueryValueKey(HANDLE k, UNICODE_STRING *n, int cls, PVOID out, ULONG cap, ULONG *bytes)
{
    PKEY_VALUE_PARTIAL_INFORMATION i = out;
    (void)cls;
    if (k != &parameters_key_handle || wcscmp(n->Buffer, L"DcpSessionArm") != 0 || reg_dcp_session_arm == 0)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    *bytes = (ULONG)(offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) + sizeof(ULONG));
    if (cap < *bytes) return STATUS_INSUFFICIENT_RESOURCES;
    i->Type = REG_DWORD, i->DataLength = sizeof(ULONG);
    memcpy(i->Data, &reg_dcp_session_arm, sizeof(ULONG));
    return STATUS_SUCCESS;
}
static PPHYSICAL_MEMORY_RANGE MmGetPhysicalMemoryRanges(void)
{   /* OS RAM, away from the G17 memory ranges; zero-terminated */
    PPHYSICAL_MEMORY_RANGE r = calloc(2, sizeof(*r));
    r[0].BaseAddress.QuadPart = 0x800000000ll, r[0].NumberOfBytes.QuadPart = 0x200000000ll;
    return r;
}
static void ExFreePool(PVOID p) { free(p); }
static struct { int writes, in_volatile_key; wchar_t name[64]; uint8_t data[64]; ULONG bytes; } remove_record;
static void RtlInitUnicodeString(UNICODE_STRING *u, const wchar_t *s)
{ u->Buffer = s; u->Length = u->MaximumLength = (USHORT)(wcslen(s) * sizeof(wchar_t)); }
static NTSTATUS IoOpenDeviceRegistryKey(PDEVICE_OBJECT p, ULONG which, ULONG access, HANDLE *key)
{ (void)p, (void)which, (void)access; *key = &driver_key_handle; return STATUS_SUCCESS; }
static NTSTATUS ZwSetValueKey(HANDLE k, UNICODE_STRING *n, ULONG t, ULONG type, PVOID d, ULONG bytes)
{
    (void)k, (void)t;
    if (type == REG_BINARY && wcscmp(n->Buffer, L"AgxwUnifiedAdmissionV1") == 0 && bytes >= 20) {
        v1_writes++;
        memcpy(&v1_blocked, (uint8_t *)d + 12, 4);
        memcpy(&v1_status, (uint8_t *)d + 16, 4);
        event("REG:AdmissionV1");
    }
    if (type == REG_BINARY && wcscmp(n->Buffer, L"AgxwUnifiedRemoveV1") == 0 &&
        bytes <= sizeof(remove_record.data)) {
        remove_record.writes++;
        remove_record.in_volatile_key = k == &remove_key_handle && remove_key_volatile;
        wcsncpy(remove_record.name, n->Buffer, 63);
        memcpy(remove_record.data, d, bytes);
        remove_record.bytes = bytes;
        event("REG:AgxwUnifiedRemoveV1");
    }
    return STATUS_SUCCESS;
}
static NTSTATUS ZwFlushKey(HANDLE k) { (void)k; return STATUS_SUCCESS; }
static NTSTATUS ZwClose(HANDLE k) { (void)k; return STATUS_SUCCESS; }
static int arm_stuck, arm_reads, arm_deletes, dcp_arm_deletes;
#define J813_UNIFIED_ARM_VALUE AGXW_UNIFIED_ARM
#define J813_DCP_SESSION_ARM_VALUE 0x44313344u /* an accepted session arm (agxw_unified_admission.c) */
static void AgxwUnifiedDeleteDcpArms(PAGXW_ADAPTER a) { (void)a; dcp_arm_deletes++; reg_dcp_session_arm = 0; event("dcp-arms-deleted"); }
/* AppleAgxWddmUnifiedGpu.c AgxwG17ConsumeStartArm, modelled below the include. */
static NTSTATUS AgxwG17ConsumeStartArm(PAGXW_ADAPTER a, PCWSTR name, ULONG expected);

/* ---- modelled environment of the extracted bodies -------------------------------- */
static int fail_stage, start_marker_claimed, owner_external_on_flip;
static int cpu_writes, display_stops;
static struct agxw_g17_boot boot;
static uint32_t control[2], cpu_status[2];
static int effect(int n, const char *s) { event(s); return fail_stage == n ? STATUS_DEVICE_BUSY : STATUS_SUCCESS; }
static NTSTATUS AgxwSelectHardwareProfile(PAGXW_ADAPTER a)
{ NTSTATUS s = effect(1, "profile"); if (NT_SUCCESS(s)) a->HardwareProfile = &j813_profile; return s; }
static const struct agxw_hardware_profile *AgxwHardwareProfile(PAGXW_ADAPTER a) { return a->HardwareProfile; }
static int agxw_start_policy_for_mode(int m, int *p) { *p = m; return 0; }
static NTSTATUS AgxwG17ConsumeRenderArm(PAGXW_ADAPTER a) { (void)a; return STATUS_SUCCESS; }
static LONG AgxwLiveRestartRefusedCount;
static BOOLEAN AgxwClaimStartDeviceMarker(void)
{   /* the once-per-boot static marker, claimed after the arm */
    event("marker");
    if (start_marker_claimed) return TRUE;
    start_marker_claimed = 1;
    return FALSE;
}
static void AgxwLoadTunables(PAGXW_ADAPTER a) { (void)a; }
static void agxw_probe_init(void *p, int m) { (void)p, (void)m; }
static NTSTATUS AgxwG17InitializePrimaryPool(PAGXW_ADAPTER a)
{ NTSTATUS s = effect(3, "pool"); if (NT_SUCCESS(s)) a->G17PrimaryPool = a; return s; }
static uint32_t rd(void *c, uint32_t w, uint32_t off)
{ (void)c; unsigned r = w == AGXW_G17_WINDOW_GFX1 ? 1 : 0; return off == 0x44 ? control[r] : cpu_status[r]; }
static void wr(void *c, uint32_t w, uint32_t off, uint32_t v)
{ (void)c, (void)off; unsigned r = w == AGXW_G17_WINDOW_GFX1 ? 1 : 0; control[r] = v; cpu_status[r] = 0x22; cpu_writes++; event("STOP:g17-asc-write"); }
static uint64_t vticks;
/* COUNTER-RATE-FAILURES.md: the counter's rate in ticks per microsecond, 1000 (the J813's
 * 1 GHz) unless J813_MODEL_TICKS_PER_US says otherwise (the runner also runs 24). */
static uint32_t model_tpu(void){static uint32_t v;if(!v){const char*e=getenv("J813_MODEL_TICKS_PER_US");v=e?(uint32_t)strtoul(e,NULL,10):1000u;if(!v)v=1000u;}return v;}
static void sl(void *c, uint32_t us) { (void)c; vticks += (uint64_t)us * model_tpu(); }
static uint64_t ctr(void *c) { (void)c; return vticks; }
static NTSTATUS AgxwG17BootSession(PAGXW_ADAPTER a, DXGKRNL_INTERFACE *d)
{
    NTSTATUS s;
    (void)d;
    s = effect(4, "gpu-boot");
    /* The session (and its firmware-visible memory) is kept on a failed boot. */
    a->G17Session = &boot;
    boot.attempted = 1;
    boot.running = NT_SUCCESS(s);
    boot.ticks_per_us = model_tpu();
    boot.ops.read32 = rd, boot.ops.write32 = wr, boot.ops.sleep_us = sl, boot.ops.counter = ctr;
    for (unsigned r = 0; r < 2; r++) {
        boot.roles[r].cpu_started = 1;
        boot.roles[r].window = r ? AGXW_G17_WINDOW_GFX1 : AGXW_G17_WINDOW_GFX;
        control[r] = 0x30;
    }
    return s;
}
static void AgxwG17PublishParams(PAGXW_ADAPTER a) { (void)a; event("params"); }
static NTSTATUS AgxwG17RenderInitialize(PAGXW_ADAPTER a) { (void)a; return effect(5, "queues"); }
static void AgxwMailboxOpen(PAGXW_ADAPTER a) { a->MailboxWorkQueued &= ~AGXW_MAILBOX_WORK_CLOSED; a->MailboxQuiescing = 0; event("mailbox-open"); }
static void AgxwMailboxClose(PAGXW_ADAPTER a) { a->MailboxWorkQueued |= AGXW_MAILBOX_WORK_CLOSED; event("mailbox-close"); }
static NTSTATUS AppleDisplayLibraryStartDevice(APPLE_DISPLAY_DEVICE *d, DXGK_START_INFO *s,
                                               DXGKRNL_INTERFACE *i, PULONG sources, PULONG children)
{
    NTSTATUS r;
    (void)s, (void)i;
    r = effect(6, "dcp-start");
    if (NT_SUCCESS(r)) {
        /* Gate 6 owner started (J813sOwner); StartDevice then latches Started
         * on the POST-only rung with DcpTakeoverActive clear. */
        memset(&owner_run, 0, sizeof(owner_run));
        owner_run.Session = &owner_session, owner_run.Gate = &owner_gate;
        owner_run.Owner.panel_on = 1;
        J813sOwner = &owner_run;
        d->Started = 1;
        *sources = fail_stage == 7 ? 0 : 1;
        *children = 1;
    }
    return r;
}
static void AgxwWriteAdmissionTrace(PAGXW_ADAPTER a, int b, ULONG c, NTSTATUS d, ULONG e, ULONG f, ULONG g, int h)
{ (void)a, (void)b, (void)c, (void)d, (void)e, (void)f, (void)g, (void)h; }
static NTSTATUS AgxwStartDisplayFlip(PAGXW_ADAPTER a)
{
    NTSTATUS s;
    s = effect(8, "flip-start");
    /* The flip start maps the primary through the scanout interface:
     * AppleDisplayDirectScanoutMap -> asi_direct_external_acquire, active = 1. */
    if (NT_SUCCESS(s) && owner_external_on_flip)
        owner_run.External.active = 1;
    if (NT_SUCCESS(s)) {
        a->DisplayScanoutInterface.RegisterPresentCompletion = register_present_completion;
        a->DisplayScanoutCallbackRegistered = 1, present_cb_registered = 1;
    }
    return s;
}
static BOOLEAN AgxwCompletionArmPoll(PAGXW_ADAPTER a)
{   /* AgxwCompletionArmHardwarePollInternal's gate (AppleAgxWddmCompletion.c) */
    if (a->Stopping || a->PnpRetainedStop || !a->Started || a->MailboxQuiescing ||
        (a->MailboxWorkQueued & AGXW_MAILBOX_WORK_CLOSED))
        return FALSE;
    poll_armed = 1;
    event("poll");
    return TRUE;
}
static void AgxwG17SessionStartPrewarm(PAGXW_ADAPTER a) { (void)a; event("prewarm"); }
/* Stop: the unified transaction's and the G14 entry's internals. */
static BOOLEAN AgxwSubmitFenceDependencyAbort(PAGXW_ADAPTER a) { (void)a; event("STOP:fence-dependency-abort"); return TRUE; }
static BOOLEAN AgxwG17RenderCpuAccessReadyLocked(PAGXW_ADAPTER a) { (void)a; event("STOP:queue-proof"); return TRUE; }
static uint64_t clock100;
static ULONGLONG KeQueryInterruptTime(void) { return clock100; }
#define MODEL_BOOT_INSTANT 0x01DC5A0000000000ull /* SystemTime at InterruptTime 0 */
static void KeQuerySystemTime(LARGE_INTEGER *t) { t->QuadPart = (int64_t)(MODEL_BOOT_INSTANT + clock100); }
static void KeDelayExecutionThread(int mode, int alert, LARGE_INTEGER *d) { (void)mode, (void)alert; clock100 += (uint64_t)(-d->QuadPart); }
static void AgxwG17PersistKmdWaits(PAGXW_ADAPTER a) { (void)a; }
static struct agxw_kmd_wait_record *AgxwKmdWaitRecord(PAGXW_ADAPTER a) { return &a->KmdWaits; }
static NTSTATUS AgxwQuiesceDisplayFlip(PAGXW_ADAPTER a)
{   /* on success it unregisters the present completion (Display.c:960-970) */
    NTSTATUS s = effect(10, "STOP:flip-quiesce");
    if (NT_SUCCESS(s) && InterlockedExchange(&a->DisplayScanoutCallbackRegistered, 0) != 0)
        present_cb_registered = 0;
    return s;
}
static BOOLEAN AgxwG17SessionPrewarmQuiesce(PAGXW_ADAPTER a) { (void)a; event("prewarm-quiesce"); return TRUE; }
static BOOLEAN AgxwCompletionCloseDeferredForPnpSleep(PAGXW_ADAPTER a) { (void)a; event("STOP:workers-drain"); return TRUE; }
static struct agxw_g17_boot *AgxwG17SessionBoot(PAGXW_ADAPTER a) { return a->G17Session; }
static NTSTATUS AppleDisplayLibraryStopDevice(APPLE_DISPLAY_DEVICE *d) { display_stops++; event("STOP:display-stop"); d->Started = 0; return STATUS_SUCCESS; }
static NTSTATUS AppleDisplayLibraryStopDeviceAndReleasePostDisplayOwnership(APPLE_DISPLAY_DEVICE *d, ULONG t, PDXGK_DISPLAY_INFORMATION p)
{ (void)t; NTSTATUS s = AppleDisplayLibraryStopDevice(d); p->Width = 2560, p->Height = 1664, p->Pitch = 10240, p->PhysicAddress.QuadPart = 0x100000; return s; }
static void AppleDisplayLibraryArmIsrRing(APPLE_DISPLAY_DEVICE *d, BOOLEAN on) { (void)d, (void)on; event("STOP:isr-ring"); }
static void AgxwReopenSubmissionsAfterReversibleStopFailure(PAGXW_ADAPTER a) { (void)a; event("reopen-submissions"); }
/* G14 stop internals: a hardware touch whenever reached. */
static BOOLEAN AgxwCompletionQuiesceDeferred(PAGXW_ADAPTER a) { (void)a; touch("g14-stop:completion-quiesce"); return TRUE; }
static NTSTATUS AgxwRollbackPrePhysicalStop(PAGXW_ADAPTER a, NTSTATUS s) { (void)a; touch("g14-stop:rollback"); return s; }
static NTSTATUS AgxwFinishFailClosedPnpStop(PAGXW_ADAPTER a) { (void)a; touch("g14-stop:fail-closed"); return STATUS_SUCCESS; }
static NTSTATUS AgxwSleepPnpRetainedFirmware(PAGXW_ADAPTER a) { (void)a; touch("g14-stop:sleep-firmware"); return STATUS_SUCCESS; }
static int agxw_hardware_stop(void *s, int *ops) { (void)s, (void)ops; touch("g14-hardware-stop"); return AGXW_HW_OK; }
static NTSTATUS AgxwHardwareStatusToNtStatus(int r, const void *s) { (void)s; return r == AGXW_HW_OK ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL; }
/* Remove's tail and AddDevice's services. */
static NTSTATUS AgxwValidateAllocationRemoveReadyLocked(PAGXW_ADAPTER a) { (void)a; return STATUS_SUCCESS; }
static BOOLEAN AgxwCompletionCancelDeferred(PAGXW_ADAPTER a)
{   /* cancel both completion timers, KeFlushQueuedDpcs, wait the poll work
     * item and the scheduler DPC (software only) */
    (void)a;
    poll_armed = sched_armed = 0;
    dpc_flushes++;
    event("CANCEL:completion");
    return TRUE;
}
static BOOLEAN ExCancelTimer(PVOID t, PVOID p)
{ (void)p; if (t == &vsync_timer_object) vsync_armed = 0; event("CANCEL:vsync"); return TRUE; }
static void AppleDisplayLibraryQuiesceChildConnect(PAPPLE_DISPLAY_DEVICE d)
{ (void)d; child_armed = 0; event("CANCEL:child-connect"); }
static NTSTATUS AppleDisplayLibraryCommitVidPn(PAPPLE_DISPLAY_DEVICE d, const DXGKARG_COMMITVIDPN *a)
{ (void)d, (void)a; event("commit"); return STATUS_SUCCESS; }
static NTSTATUS AgxwPresent(HANDLE h, DXGKARG_PRESENT *p) { (void)h, (void)p; event("present"); return STATUS_SUCCESS; }
static NTSTATUS AgxwSetVidPnSourceAddress(const HANDLE h, const DXGKARG_SETVIDPNSOURCEADDRESS *a)
{ (void)h, (void)a; event("flip"); return STATUS_SUCCESS; }
static NTSTATUS AgxwSetVidPnSourceAddressWithMultiPlaneOverlay(
    const HANDLE h, const DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY *a)
{ (void)h, (void)a; event("flip-mpo"); return STATUS_SUCCESS; }
static NTSTATUS AgxwSetVidPnSourceAddressWithMultiPlaneOverlay3(
    const HANDLE h, DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 *a)
{ (void)h, (void)a; event("flip-mpo3"); return STATUS_SUCCESS; }
static void AgxwFinalizeDisplayFlip(PAGXW_ADAPTER a) { (void)a; event("REMOVE:flip-finalize"); }
static void AgxwDestroyAllocationFallbackPool(PAGXW_ADAPTER a) { (void)a; event("REMOVE:fallback-pool"); }
static NTSTATUS AgxwDestroyBackingPool(PAGXW_ADAPTER a) { (void)a; event("REMOVE:backing-pool"); return STATUS_SUCCESS; }
static void AgxwDestroyQueueBackend(PAGXW_ADAPTER a) { (void)a; event("REMOVE:queues"); }
static void AgxwDestroyPagingState(PAGXW_ADAPTER a) { (void)a; event("REMOVE:paging"); }
static void AgxwDirectBindingRelease(PAGXW_ADAPTER a) { (void)a; event("REMOVE:bindings"); }
static NTSTATUS AppleDisplayLibraryInitializeEmbedded(APPLE_DISPLAY_DEVICE *d, SIZE_T n, SIZE_T a, SIZE_T b, PDEVICE_OBJECT p)
{
    (void)n, (void)a, (void)b, (void)p;
    ExInitializeFastMutex(&d->DcpRuntimeLock);
    InitializeListHead(&d->ScanoutList);
    event("ADD:display-init");
    return STATUS_SUCCESS;
}
static void AgxwMailboxWorker(PVOID p) { (void)p; }
static void AgxwInitializeDisplayFlip(PAGXW_ADAPTER a) { (void)a; }
static void AgxwInitializeDisplayAllocationTrace(PAGXW_ADAPTER a) { (void)a; }
static void AgxwCompletionInitializeDeferred(PAGXW_ADAPTER a) { (void)a; }
static void AgxwSubmitFenceDependencyInitialize(PAGXW_ADAPTER a) { (void)a; }
static void agxw_completion_store_init(int *p) { *p = 0; }
static void agxw_hardware_state_init(void *p) { (void)p; }
static void agxw_vm_table_init(struct live_table *p) { p->live_count = 0; }
static void agxw_context_table_init(struct live_table *p) { p->live_count = 0; }
static NTSTATUS AgxwInitializePagingState(PAGXW_ADAPTER a) { (void)a; return STATUS_SUCCESS; }
static NTSTATUS AgxwInitializeQueueBackend(PAGXW_ADAPTER a) { (void)a; return STATUS_SUCCESS; }
static void AgxwInitializeUserUat(PAGXW_ADAPTER a) { (void)a; }
static void AgxwInitializeContext0(PAGXW_ADAPTER a) { (void)a; }
static void AgxwInitializeFirmwareHandoff(PAGXW_ADAPTER a) { (void)a; }
static void AgxwInitializeHardwareBackend(PAGXW_ADAPTER a) { (void)a; }
/* Quiesce internals: the G14 ASC/RTKit entries are hardware touches. */
static void AgxwQueueCompletionFailAllLocked(PAGXW_ADAPTER a, int f) { (void)a, (void)f; event("queue-fail-all"); }
static uint32_t AgxwSubmitPreemptAdmissionReferenceCount(PAGXW_ADAPTER a) { (void)a; return 0; }
static void ntasi_rtkit_runtime_quiesce(void *r) { (void)r; touch("g14-rtkit-quiesce"); }
static void ntasi_asc_cpu_stop(int *t) { (void)t; touch("g14-asc-stop"); }
static BOOLEAN ntasi_asc_cpu_running(int *t) { (void)t; touch("g14-asc-status"); return FALSE; }
static void ntasi_agx_rtkit_transport_mark_firmware_quiesced(void *t) { (void)t; touch("g14-rtkit-mark"); }
static NTSTATUS AgxwSubmitCaptureLastRenderTdrLocked(PAGXW_ADAPTER a) { (void)a; event("tdr-capture"); return STATUS_SUCCESS; }
static NTSTATUS AgxwCompletionAbandonAfterDmaStopLocked(PAGXW_ADAPTER a, BOOLEAN r) { (void)a, (void)r; event("abandon-g14-ledger"); return STATUS_SUCCESS; }
/* SetPowerState's display wake helpers (AppleAgxWddmDisplay.c), recorded. */
static int wake_promote = -1;
static NTSTATUS AgxwBeginDisplayPowerWakeTransition(PAGXW_ADAPTER a) { (void)a; event("wake-begin"); return STATUS_SUCCESS; }
static NTSTATUS AgxwEndDisplayPowerWakeTransition(PAGXW_ADAPTER a, BOOLEAN promote)
{ (void)a; wake_promote = promote; event(promote ? "wake-end:promote" : "wake-end:no-promote"); return STATUS_SUCCESS; }
NTSTATUS AppleDisplayLibrarySetPowerState(const PVOID c, ULONG uid, DEVICE_POWER_STATE s, POWER_ACTION a);

#include "e2e.inc"

/* AppleDisplay.c's forwarder (APPLE_DISPLAY_LIBRARY_FORWARD_STATUS). */
NTSTATUS AppleDisplayLibrarySetPowerState(const PVOID c, ULONG uid, DEVICE_POWER_STATE s, POWER_ACTION a)
{ return AppleDisplaySetPowerState(c, uid, s, a); }

static NTSTATUS AgxwG17ConsumeStartArm(PAGXW_ADAPTER a, PCWSTR name, ULONG expected)
{   /* NOT_ARMED unless the value is the expected one; delete, flush and
     * re-query: SUCCESS, else ARM_STUCK. */
    (void)name;
    if (a == NULL) return STATUS_INVALID_PARAMETER;
    arm_reads++;
    if (reg_unified_arm != expected) return AGXW_G17_STATUS_NOT_ARMED;
    if (arm_stuck) { event("arm-stuck"); return AGXW_G17_STATUS_ARM_STUCK; }
    reg_unified_arm = 0;
    arm_deletes++;
    event("arm-consumed");
    return STATUS_SUCCESS;
}

/* ---- the preflight: actual (AgxwUnifiedPreflight) ----------------------------
 * dxgkrnl's GetDeviceInformation hands the unified device's 16 translated
 * memory resources in the contract order: the G17 SGX and two wrappers, the
 * six G17 memory ranges (cacheable), the seven DCP windows by role. */
static CM_RESOURCE_LIST j813_resources;
static void build_resources(void)
{
    static const uint64_t base[AGXW_UNIFIED_RESOURCES] = {
        AGXW_G17_SGX_BASE, AGXW_G17_GFX_WRAPPER_BASE, AGXW_G17_GFX1_WRAPPER_BASE,
        0x20000000000ull, 0x20000100000ull, 0x20000200000ull, 0x20000300000ull,
        0x20000400000ull, 0x20000600000ull,
        ASI_J813_DISP_0_BASE, ASI_J813_DISP_1_BASE, ASI_J813_DISP0_DART_BASE,
        ASI_J813_DCP_DART_BASE, ASI_J813_DISP_2_BASE, ASI_J813_DISP_3_BASE, ASI_J813_DISP_4_BASE };
    static const uint64_t size[AGXW_UNIFIED_RESOURCES] = {
        AGXW_G17_SGX_SIZE, AGXW_G17_WRAPPER_SIZE, AGXW_G17_WRAPPER_SIZE,
        0x4000, 0x4000, AGXW_G17_PAGETABLES_MIN, 0x4000, AGXW_G17_DATA_SIZE_GFX,
        AGXW_G17_DATA_SIZE_GFX1,
        ASI_J813_DISP_0_LENGTH, ASI_J813_DISP_1_LENGTH, ASI_J813_DISP0_DART_LENGTH,
        ASI_J813_DCP_DART_LENGTH, ASI_J813_DISP_2_LENGTH, ASI_J813_DISP_3_LENGTH,
        ASI_J813_DISP_4_LENGTH };
    PCM_PARTIAL_RESOURCE_LIST l = &j813_resources.List[0].PartialResourceList;
    memset(&j813_resources, 0, sizeof(j813_resources));
    j813_resources.Count = 1;
    l->Count = AGXW_UNIFIED_RESOURCES;
    for (unsigned i = 0; i < AGXW_UNIFIED_RESOURCES; i++) {
        l->PartialDescriptors[i].Type = CmResourceTypeMemory;
        l->PartialDescriptors[i].Flags = i >= 3 && i < 9 ? AGXW_UNIFIED_MEMORY_CACHEABLE : 0;
        l->PartialDescriptors[i].u.Memory.Start.QuadPart = (int64_t)base[i];
        l->PartialDescriptors[i].u.Memory.Length = (ULONG)size[i];
    }
}
static NTSTATUS get_device_information(PVOID handle, DXGK_DEVICE_INFO *info)
{
    (void)handle;
    get_info_calls++;
    info->TranslatedResourceList = &j813_resources;
    return STATUS_SUCCESS;
}
static NTSTATUS preflight(PAGXW_ADAPTER a)
{
    DXGKRNL_INTERFACE i = { sizeof(i), a, get_device_information };
    BOOLEAN handled = FALSE;
    NTSTATUS s;
    event("PREFLIGHT");
    s = AgxwUnifiedPreflight(a, &i, &handled);
    check(handled, "the preflight handles the unified identity");
    return s;
}
/* AgxwStartDevice's FULL dispatch (AppleAgxWddm.c, the J813 identity). */
static NTSTATUS start_device(PAGXW_ADAPTER a)
{
    DXGKRNL_INTERFACE i = { sizeof(i), a, get_device_information };
    DXGK_START_INFO s = { 0 };
    ULONG ns = 99, nc = 99;
    NTSTATUS st = preflight(a);
    if (!NT_SUCCESS(st)) return st;
    return AgxwG17BackendStart(a, &s, &i, &ns, &nc, TRUE);
}
static DEVICE_OBJECT pdo;
static void ob_reference(PVOID o)
{
    if (o == AgxwDriverObject) driver_object_refs++;
    else if (o == (PVOID)&pdo) pdo_refs++;
    else other_refs++;
}
static PAGXW_ADAPTER add_device(void)
{
    PVOID ctx = NULL;
    NTSTATUS s = AgxwAddDevice(&pdo, &ctx);
    check(NT_SUCCESS(s) && ctx != NULL, "AddDevice succeeds");
    return (PAGXW_ADAPTER)ctx;
}
/* AgxwUnifiedRemoveV1: written once, in the VOLATILE key
 * HKLM\SYSTEM\CurrentControlSet\Control\AppleAgxWddmUnifiedRemove, 'J13R' v1,
 * 32 bytes, claim released, the two times (information); after the display
 * remove released the claim and before the context is freed. */
static int remove_record_ok(void)
{
    struct { ULONG magic, version, bytes, claim; ULONGLONG st, it; } r;
    const char *reg = strstr(events, "REG:AgxwUnifiedRemoveV1");
    const char *fin = strstr(events, "REMOVE:flip-finalize"), *fr = strstr(events, "FREE:adapter");
    if (remove_record.writes != 1 || !remove_record.in_volatile_key || remove_record.bytes != sizeof(r) ||
        !reg || !fin || !fr || !(fin < reg && reg < fr))
        return 0;
    memcpy(&r, remove_record.data, sizeof(r));
    return r.magic == 0x5233314au && r.version == 1u && r.bytes == 32u && r.claim == 1u &&
           r.st - r.it == MODEL_BOOT_INSTANT && r.it != 0u;
}
static int claim_free(void) { return AppleDisplayDirectEmbeddedDevice == NULL && AppleDisplayDirectEmbeddedClaimed == 0; }

static void reset_world(void)
{
    clear_trace();
    case_checks = case_failures = 0;
    fail_stage = 0, start_marker_claimed = 0, owner_external_on_flip = 1;
    reg_unified_arm = J813_UNIFIED_ARM_VALUE, reg_dcp_session_arm = J813_DCP_SESSION_ARM_VALUE;
    v1_writes = get_info_calls = 0, v1_blocked = 0, v1_status = 0;
    build_resources();
    arm_stuck = arm_reads = arm_deletes = dcp_arm_deletes = 0;
    cpu_writes = display_stops = swaps = hw_touches = bugchecks = 0;
    stall_us = 0, wake_promote = -1;
    memset(&boot, 0, sizeof(boot));
    memset(&freed_adapter, 0, sizeof(freed_adapter));
    vticks = 0, clock100 = 1000000u;
    J813sOwner = NULL;
    memset(&remove_record, 0, sizeof(remove_record));
    AgxwUnifiedImagePinned = 0, driver_object_refs = pdo_refs = other_refs = 0; /* a new boot */
    poll_armed = sched_armed = vsync_armed = child_armed = dpc_flushes = 0;
    present_cb_registered = d590_dxgkcb = vsync_worker_past_gate = notify_after_remove = 0;
    remove_key_creates = remove_key_volatile = 0;
    /* a fresh boot: the display core's file-statics start free */
    AppleDisplayDirectEmbeddedDevice = NULL;
    AppleDisplayDirectEmbeddedClaimed = 0;
}
static void save(const char *dir, const char *name, const char *extra)
{
    char p[1024];
    snprintf(p, sizeof(p), "%s/%s.json", dir, name);
    FILE *f = fopen(p, "w");
    assert(f);
    fprintf(f, "{\"case\":\"%s\",\"checks\":%u,\"failures\":%u,\"hw_touches\":%d,\"bugchecks\":%d,"
               "\"swaps\":%d%s%s,\"trace\":\"%s\"}\n",
            name, case_checks, case_failures, hw_touches, bugchecks, swaps,
            extra ? "," : "", extra ? extra : "", events);
    fclose(f);
}

/* ---- M2: SetPowerState on a started unified owner --------------------------------- */
static PAGXW_ADAPTER started_owner(void)
{
    PAGXW_ADAPTER a = add_device();
    check(start_device(a) == STATUS_SUCCESS, "armed unified start succeeds");
    check(a->Started && a->DisplayStarted && J813sOwner != NULL && a->Lifecycle.epoch == 1u,
          "owner live, display started, lifecycle epoch 1");
    check(!a->PowerDomainsAcquired && !a->GpuPower.active && !a->AscCpuStarted &&
              !a->RtkitInitialized && !a->InitdataPublished,
          "the five G14 fields stay FALSE after the unified start");
    return a;
}

static void shutdown_d3(const char *dir)
{
    static const POWER_ACTION actions[] = { PowerActionShutdown, PowerActionShutdownReset,
                                            PowerActionShutdownOff };
    static const char *names[] = { "shutdown", "shutdown_reset", "shutdown_off" };
    for (unsigned i = 0; i < 3; i++) {
        PAGXW_ADAPTER a;
        NTSTATUS child, adapter;
        char name[64], extra[512];

        reset_world();
        a = started_owner();
        swaps = 0;
        clear_trace();
        /* dxgkrnl at shutdown: the monitor (child) to D3, then the adapter. */
        child = AgxwSetPowerState(a, APPLE_DISPLAY_CHILD_UID, PowerDeviceD3, actions[i]);
        adapter = AgxwSetPowerState(a, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3, actions[i]);
        check(child == STATUS_SUCCESS && adapter == STATUS_SUCCESS, "both D3 requests succeed");
        check(bugchecks == 0, "no VIDEO_TDR_FAILURE bugcheck");
        check(hw_touches == 0, "no G14 ASC, RTKit, PMGR or DCP-RTKit entry");
        check(swaps == 0 && owner_run.External.active,
              "child D3 issues no swap: the owner holds the external scanout and answers BUSY");
        check(cpu_writes == 0 && boot.running, "the G17 firmware is not stopped by the D3");
        check(a->PagingPoisoned == 1 && a->CompletionPoisoned == 1 && a->MailboxPoisoned == 1 &&
                  (a->MailboxWorkQueued & AGXW_MAILBOX_WORK_CLOSED) && !a->FirmwareBooted &&
                  a->TdrDmaQuiesced == 1 && a->TdrDeferredAbandon == 0,
              "left poisoned: paging, completion, mailbox closed, firmware marked down, DMA quiesced");
        check(a->Display.AdapterPowerState == PowerDeviceD3 && a->Started && a->DisplayStarted,
              "display adapter D3 recorded; nothing unpublished");
        check(lock_depth == 0, "no lock held on return");
        snprintf(name, sizeof(name), "shutdown_d3_%s", names[i]);
        snprintf(extra, sizeof(extra),
                 "\"action\":%d,\"child_status\":%d,\"adapter_status\":%d,\"left\":{\"PagingPoisoned\":%d,"
                 "\"CompletionPoisoned\":%d,\"MailboxPoisoned\":%d,\"MailboxClosed\":%d,\"FirmwareBooted\":%d,"
                 "\"recovery_required\":%u,\"TdrDmaQuiesced\":%d,\"LifecycleRestartStage\":%d,"
                 "\"g17_firmware_running\":%d,\"owner_external_active\":%d}",
                 (int)actions[i], (int)child, (int)adapter, a->PagingPoisoned, a->CompletionPoisoned,
                 a->MailboxPoisoned, (a->MailboxWorkQueued & AGXW_MAILBOX_WORK_CLOSED) != 0,
                 a->FirmwareBooted, a->FirmwareState.recovery_required, a->TdrDmaQuiesced,
                 a->LifecycleRestartStage, boot.running, owner_run.External.active);
        save(dir, name, extra);
    }
}

/* The same with a transient owner still busy (the 2 ms poll worker). */
static void shutdown_d3_owner_busy(const char *dir)
{
    PAGXW_ADAPTER a;
    NTSTATUS s;
    reset_world();
    a = started_owner();
    clear_trace();
    a->HardwareCompletionPollWorkActive = 1;
    s = AgxwSetPowerState(a, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3, PowerActionShutdown);
    check(s == STATUS_SUCCESS && bugchecks == 0 && hw_touches == 0,
          "a busy poll worker: success, no bugcheck, no hardware");
    check(a->TdrDeferredAbandon == 1 && a->TdrDmaQuiesced == 1,
          "the quiesce returns TRUE with the abandon deferred");
    save(dir, "shutdown_d3_owner_busy", NULL);
}

/* Monitor off, then wake, on the started owner (no adapter D3). */
static void monitor_off_on(const char *dir)
{
    PAGXW_ADAPTER a;
    NTSTATUS off, on;
    reset_world();
    a = started_owner();
    swaps = 0;
    clear_trace();
    off = AgxwSetPowerState(a, APPLE_DISPLAY_CHILD_UID, PowerDeviceD3, PowerActionNone);
    on = AgxwSetPowerState(a, APPLE_DISPLAY_CHILD_UID, PowerDeviceD0, PowerActionNone);
    check(off == STATUS_SUCCESS && on == STATUS_SUCCESS, "monitor off and on succeed");
    check(swaps == 0, "no swap either way: the panel keeps its last frame (external scanout held)");
    check(hw_touches == 0 && bugchecks == 0 && a->PagingPoisoned == 0, "no GPU quiesce, no hardware");
    check(wake_promote == 0,
          "wake: deferred presents are not promoted (DcpPlatform.Rtkit.PanelPowered is FALSE on J813)");
    save(dir, "monitor_off_on", NULL);
    /* Control: without the external scanout held, the same requests blank and
     * restore through the owner (the BUSY guard is what stops them above). */
    reset_world();
    owner_external_on_flip = 0;
    a = started_owner();
    swaps = 0;
    clear_trace();
    (void)AgxwSetPowerState(a, APPLE_DISPLAY_CHILD_UID, PowerDeviceD3, PowerActionNone);
    (void)AgxwSetPowerState(a, APPLE_DISPLAY_CHILD_UID, PowerDeviceD0, PowerActionNone);
    check(swaps == 2 && has("DCP-SWAP:blank") && has("DCP-SWAP:restore") && hw_touches == 0,
          "control: without the external scanout the owner blanks and restores");
    save(dir, "monitor_off_on_control_no_external", NULL);
}

/* ---- M1: Remove ----------------------------------------------------------------------- */
static int unified_stop_ran(void)
{ return has("STOP:flip-quiesce") || has("STOP:queue-proof") || cpu_writes != 0 || display_stops != 0; }
static int any_stop_ran(void) { return has("STOP:") || cpu_writes != 0 || display_stops != 0; }

/* The armed-boot flow (boot 157): the boot-time start (unarmed, or armed with
 * a blocker refused) is refused at the preflight; Remove; the arm is written;
 * the device restart runs AddDevice (a fresh context); the armed start. */
static void armed_boot_flow(const char *dir, const char *name, int first_armed, int first_admitted)
{
    PAGXW_ADAPTER a, b;
    NTSTATUS s1, r, s2;
    char extra[512];
    reset_world();
    if (!first_armed) reg_unified_arm = 0, reg_dcp_session_arm = 0;
    if (!first_admitted) reg_dcp_session_arm = 0; /* armed, the admission refuses (DCP arm) */
    a = add_device();
    s1 = start_device(a);
    check(s1 == STATUS_NOT_SUPPORTED && get_info_calls == 1 && v1_writes == 1 && v1_blocked == 7u &&
              v1_status == 0,
          "the boot-time start is refused by the admission (V1 blocked 7, resources admitted)");
    check(a->J813UnifiedResourcesReady && AppleDisplayDirectEmbeddedDevice == &a->Display &&
              AppleDisplayDirectEmbeddedClaimed == 1,
          "the refused preflight holds the inventory claim (the display core's file-statics)");
    check(!a->J813UnifiedArmConsumed && arm_reads == 0 && a->StartMode == 0 && !a->J813NoGpuProducer,
          "the refusal consumed no arm, set no StartMode and no NoGpuProducer");
    check(!start_marker_claimed, "the refusal did not claim the once-per-boot marker");
    clear_trace();
    r = AgxwRemoveDevice(a); /* the real Remove on a never-started adapter */
    check(r == STATUS_SUCCESS, "Remove after the refusal succeeds (as today)");
    check(has("STOP:fence-dependency-abort") && freed_adapter.pnp_stop_attempts == 0 &&
              freed_adapter.epoch == 0u,
          "Stop's G14 entry ran: submissions drained, AgxwStopGpuDevice returned at ALREADY "
          "(COLD lifecycle: no stop attempt counted)");
    check(hw_touches == 0, "no hardware: the G14 branch on a never-started adapter touches nothing");
    check(has("REMOVE:flip-finalize") && claim_free(),
          "the inventory claim is released (RemoveEmbedded -> EmbeddedRemoveComplete)");
    check(freed_adapter.freed && has("FREE:adapter"), "the context is freed");
    check(driver_object_refs == 0 && pdo_refs == 0, "no pin: no arm was consumed");
    check(remove_record_ok(),
          "the runner's proof: AgxwUnifiedRemoveV1 written once, after the claim release, "
          "before the free, stamped with this boot's start");
    /* The runner now writes the arm, then restarts the device. */
    reg_unified_arm = J813_UNIFIED_ARM_VALUE, reg_dcp_session_arm = J813_DCP_SESSION_ARM_VALUE;
    clear_trace();
    b = add_device();
    check(b != NULL && !b->J813UnifiedResourcesReady && !b->J813UnifiedArmConsumed &&
              !b->J813NoGpuProducer && b->StartMode == 0 && b->Lifecycle.epoch == 0u &&
              !b->Display.EmbeddedResourceInventoryReady,
          "the restart's context is fresh: no flag of the refused start");
    s2 = start_device(b);
    check(s2 == STATUS_SUCCESS && b->Started && AppleDisplayDirectEmbeddedDevice == &b->Display,
          "the armed start claims the inventory and starts");
    check(get_info_calls == 2 && v1_writes == 2 && v1_blocked == 0u && v1_status == 0,
          "no refusal: past the top of the preflight, the claim succeeded, admitted (V1 blocked 0)");
    check(driver_object_refs == 1 && pdo_refs == 1 && other_refs == 0,
          "the armed start's arm consumption pinned the driver object and the PDO, once");
    check(remove_record.writes == 1, "the armed start writes no Remove record");
    snprintf(extra, sizeof(extra),
             "\"first_status\":%d,\"remove_status\":%d,\"armed_status\":%d,\"armed_arm_consumed\":%d",
             (int)s1, (int)r, (int)s2, b->J813UnifiedArmConsumed);
    save(dir, name, extra);
}

/* Same context restarted without Remove (the other branch of the flow): the
 * top of the preflight refuses; fail-safe, no arm consumed. */
static void same_context_restart(const char *dir)
{
    PAGXW_ADAPTER a;
    NTSTATUS s1, s2;
    char extra[256];
    reset_world();
    reg_unified_arm = 0, reg_dcp_session_arm = 0;
    a = add_device();
    s1 = start_device(a);
    reg_unified_arm = J813_UNIFIED_ARM_VALUE, reg_dcp_session_arm = J813_DCP_SESSION_ARM_VALUE;
    clear_trace();
    s2 = start_device(a);
    check(s1 == STATUS_NOT_SUPPORTED && s2 == STATUS_INVALID_DEVICE_STATE && get_info_calls == 1 &&
              v1_writes == 1,
          "a same-context restart is refused at the top of the preflight (no device query, no record)");
    check(arm_reads == 0 && reg_unified_arm == J813_UNIFIED_ARM_VALUE && hw_touches == 0,
          "fail-safe: the arm is not consumed; no hardware");
    check(remove_record.writes == 0,
          "no AgxwUnifiedRemoveV1 this boot: the runner can tell the context was reused");
    snprintf(extra, sizeof(extra), "\"first_status\":%d,\"restart_status\":%d", (int)s1, (int)s2);
    save(dir, "same_context_restart_refused", extra);
}

/* A unified start that consumed its arm and failed, then Remove. */
static void failed_start_remove(const char *dir)
{
    static const struct { int stage; const char *name; } st[] = {
        { 2, "arm_stuck" }, { -1, "marker" }, { 3, "pool" }, { 4, "gpu_boot" }, { 5, "queues" },
        { 6, "dcp_start" }, { 7, "source_count" }, { 8, "flip_start" },
    };
    for (unsigned i = 0; i < sizeof(st) / sizeof(st[0]); i++) {
        PAGXW_ADAPTER a;
        NTSTATUS s, r;
        unsigned frees_before;
        char name[64], extra[256];
        reset_world();
        a = add_device();
        if (st[i].stage == 2) arm_stuck = 1;
        else if (st[i].stage == -1) start_marker_claimed = 1;
        else fail_stage = st[i].stage;
        s = start_device(a);
        check(!NT_SUCCESS(s) && !a->Started && a->Lifecycle.epoch == 0u, "the start fails");
        check(a->J813UnifiedArmConsumed, "the arm was consumed (SUCCESS or ARM_STUCK): flag set");
        clear_trace();
        frees_before = frees;
        r = AgxwRemoveDevice(a);
        check(r == STATUS_SUCCESS, "Remove returns STATUS_SUCCESS (no failing status on this path)");
        check(!any_stop_ran(), "no stop stage runs (no submit drain, flip quiesce, firmware stop, display stop)");
        check(!freed_adapter.freed && frees == frees_before && !has("REMOVE:"), "nothing is freed or released");
        check(!claim_free() && AppleDisplayDirectEmbeddedDevice == &a->Display,
              "the inventory claim is kept until reboot");
        check(hw_touches == 0 && cpu_writes == 0, "no hardware is touched");
        check(remove_record.writes == 0, "no Remove record");
        check(driver_object_refs == 1 && pdo_refs == 1 && other_refs == 0,
              "pinned once per boot: one reference on the driver object, one on the PDO, never released");
        snprintf(name, sizeof(name), "failed_start_remove_%s", st[i].name);
        snprintf(extra, sizeof(extra), "\"start_status\":%d,\"remove_status\":%d,\"lifecycle_phase\":%u",
                 (int)s, (int)r, freed_adapter.freed ? freed_adapter.phase : a->Lifecycle.phase);
        save(dir, name, extra);
    }
}

/* Before the arm: StartMode is FULL (and, after the profile, the owner
 * predicate holds) but the arm is not consumed. Remove behaves as today:
 * drains, releases the claim, frees; no hardware. */
static void before_arm_remove(const char *dir)
{
    static const char *names[] = { "profile_failure", "arm_gone_at_consumption" };
    for (unsigned i = 0; i < 2; i++) {
        PAGXW_ADAPTER a;
        NTSTATUS s, r;
        char name[64], extra[256];
        DXGKRNL_INTERFACE di;
        DXGK_START_INFO si = { 0 };
        ULONG ns, nc;
        reset_world();
        a = add_device();
        if (i == 0) fail_stage = 1;
        s = preflight(a);
        check(s == STATUS_SUCCESS, "admitted");
        if (i == 1) reg_unified_arm = 0; /* read by the preflight, gone at consumption */
        di.Size = sizeof(di), di.DeviceHandle = a;
        s = AgxwG17BackendStart(a, &si, &di, &ns, &nc, TRUE);
        check(!NT_SUCCESS(s) && a->StartMode == AGXW_START_MODE_FULL && !a->J813UnifiedArmConsumed,
              "StartMode FULL was set, the arm was not consumed");
        check(i == 0 || AgxwIsUnifiedOwner(a), "the owner predicate already holds before the arm");
        clear_trace();
        r = AgxwRemoveDevice(a);
        check(r == STATUS_SUCCESS && claim_free() && freed_adapter.freed && hw_touches == 0,
              "Remove as today: the claim released, the context freed, no hardware");
        check(remove_record_ok(), "the Remove record is written (never-armed context removed)");
        check(driver_object_refs == 0 && pdo_refs == 0, "no pin: the arm was not consumed");
        snprintf(extra, sizeof(extra), "\"start_status\":%d,\"remove_status\":%d", (int)s, (int)r);
        snprintf(name, sizeof(name), "before_arm_remove_%s", names[i]);
        save(dir, name, extra);
    }
}

/* Rulings 6 and 7: after a commit, a unified stop that fails at stage 1 (a
 * stuck swap: the flip quiesce answers BUSY) keeps the context: Stop runs the
 * software-only cancel and returns SUCCESS, Remove keeps it without a second
 * stop attempt; both references, taken at the arm's consumption, still held. */
static int callbacks_left(PAGXW_ADAPTER a);
static void arm_callbacks(PAGXW_ADAPTER a);
static void stop_stage1_busy_keeps_pin(const char *dir)
{
    PAGXW_ADAPTER a;
    NTSTATUS st, r, c;
    char extra[128];
    DXGKARG_COMMITVIDPN args = { 0 };
    const char *first;
    reset_world();
    a = started_owner();
    check(driver_object_refs == 1 && pdo_refs == 1, "pinned at the arm's consumption");
    c = AgxwCommitVidPn(a, &args);
    arm_callbacks(a);
    fail_stage = 10; /* AgxwQuiesceDisplayFlip: STATUS_DEVICE_BUSY */
    clear_trace();
    st = AgxwStopDevice(a);
    r = AgxwRemoveDevice(a);
    first = strstr(events, "STOP:flip-quiesce");
    check(c == STATUS_SUCCESS && st == STATUS_SUCCESS && r == STATUS_SUCCESS && first != NULL &&
              strstr(first + 1, "STOP:flip-quiesce") == NULL && !freed_adapter.freed,
          "the failed unified stop is a kept exit: SUCCESS from Stop and Remove, no retry, nothing freed");
    check(callbacks_left(a) == 0 && a->J813UnifiedKept, "the kept exit ran the software-only cancel");
    check(driver_object_refs == 1 && pdo_refs == 1 && other_refs == 0,
          "both references still held, taken once, never released");
    snprintf(extra, sizeof(extra), "\"stop_status\":%d,\"remove_status\":%d", (int)st, (int)r);
    save(dir, "stop_stage1_busy_keeps_pin", extra);
}

/* Remove after a start that committed: the unified stop runs as before. */
static void remove_after_success(const char *dir)
{
    PAGXW_ADAPTER a;
    NTSTATUS r;
    DXGKARG_COMMITVIDPN args = { 0 };
    reset_world();
    a = started_owner();
    check(AgxwCommitVidPn(a, &args) == STATUS_SUCCESS, "one commit");
    clear_trace();
    r = AgxwRemoveDevice(a);
    check(r == STATUS_SUCCESS, "Remove after success: STATUS_SUCCESS after the unified stop (no failing status)");
    check(unified_stop_ran() && cpu_writes > 0 && display_stops == 1 && a->PnpRetainedStop,
          "the unified stop ran first, as before (submissions, flip quiesce, firmware stop, display stop)");
    check(hw_touches == 0 && !freed_adapter.freed, "no G14 entry; nothing freed");
    check(remove_record.writes == 0, "no Remove record");
    save(dir, "remove_after_success_unchanged", NULL);
}

/* ---- M1 rulings 4, 5, 11: the A5 sequence ------------------------------------------ */
static void arm_callbacks(PAGXW_ADAPTER a)
{   /* dxgkrnl before the first commit: QueryChildStatus arms the child-connect
     * timer, ControlInterrupt enables vsync, a scheduler notification arms the
     * scheduler completion timer; the start armed the 2 ms poll. */
    child_armed = 1;
    a->DisplayVsyncEnabled = 1, a->DisplayVsyncTimer = &vsync_timer_object, vsync_armed = 1;
    sched_armed = 1;
}
static int callbacks_left(PAGXW_ADAPTER a)
{   /* a late producer tries to re-arm the poll; anything still armed would
     * call DxgkCbNotifyInterrupt/QueueDpc/IndicateChildStatus later */
    (void)AgxwCompletionArmPoll(a);
    return poll_armed + sched_armed + vsync_armed + child_armed;
}

/* dxgkrnl fails the adapter after our successful StartDevice, before any
 * commit or present (FAILURE-MODEL A5): [StopDeviceAndReleasePostDisplay-
 * Ownership,] StopDevice, RemoveDevice, Unload. Then a re-AddDevice in the
 * same boot. */
static void a5_sequence(const char *dir, const char *name, int release_post_first)
{
    PAGXW_ADAPTER a, b;
    NTSTATUS rp = STATUS_SUCCESS, st, r, s2;
    DXGK_DISPLAY_INFORMATION info;
    unsigned frees_before;
    char extra[256];
    int left;
    reset_world();
    a = started_owner();
    check(a->Lifecycle.epoch == 1u && poll_armed, "the start succeeded (epoch 1) and armed the 2 ms poll");
    arm_callbacks(a);
    frees_before = frees;
    clear_trace();
    if (release_post_first) {
        memset(&info, 0xA5, sizeof(info));
        rp = AgxwStopDeviceAndReleasePostDisplayOwnership(a, APPLE_DISPLAY_VIDPN_TARGET_ID, &info);
        check(rp == AGXW_UNIFIED_KEPT_RELEASE_POST_STATUS, "the POST-ownership DDI returns the named status");
        check(((unsigned char *)&info)[0] == 0xA5 && ((unsigned char *)&info)[sizeof(info) - 1] == 0xA5,
              "no DisplayInfo is filled");
        if (!NT_SUCCESS(rp))
            check(used == 0 && callbacks_left(a) == 4, "a failing status: the DDI touches nothing");
        else
            check(has("CANCEL:completion") && !any_stop_ran(), "a success status: the DDI only cancels");
    }
    st = AgxwStopDevice(a);
    check(st == STATUS_SUCCESS, "Stop returns STATUS_SUCCESS");
    check(cpu_writes == 0 && display_stops == 0 && hw_touches == 0 && !any_stop_ran() && boot.running,
          "zero G17 ASC writes, zero DCP calls, no stop stage, the G17 firmware untouched");
    left = callbacks_left(a);
    check(left == 0 && dpc_flushes > 0 && a->J813UnifiedKept,
          "Stop cancelled the poll, the scheduler timer, the vsync timer and the child-connect timer; DPCs flushed");
    check(J813sOwner != NULL && !owner_run.Stopped && !has("owner-trystop"),
          "the DCP owner's service thread still runs");
    r = AgxwRemoveDevice(a);
    AgxwUnload();
    check(r == STATUS_SUCCESS && !freed_adapter.freed && frees == frees_before && !has("REMOVE:") &&
              !has("FREE:"),
          "Remove returns STATUS_SUCCESS: no unmap, no free; Unload does nothing");
    check(callbacks_left(a) == 0 && hw_touches == 0 && cpu_writes == 0,
          "after Stop returned: no producer left to call a DxgkCb, no hardware access");
    check(driver_object_refs == 1 && pdo_refs == 1 && other_refs == 0, "both references held, taken once");
    check(!claim_free() && remove_record.writes == 0, "the claim is held; no Remove record");
    clear_trace();
    b = add_device();
    s2 = start_device(b);
    check(!NT_SUCCESS(s2) && !b->J813UnifiedResourcesReady && !b->J813UnifiedArmConsumed &&
              AppleDisplayDirectEmbeddedDevice == &a->Display && hw_touches == 0 && cpu_writes == 0,
          "a re-AddDevice in the same boot fails closed on the held claim");
    snprintf(extra, sizeof(extra),
             "\"release_post_status\":%d,\"stop_status\":%d,\"remove_status\":%d,\"readd_status\":%d",
             (int)rp, (int)st, (int)r, (int)s2);
    save(dir, name, extra);
}

/* The same after one commit, one present or one flip: the unified stop runs. */
static void a5_after_shown(const char *dir, const char *name, int how)
{
    PAGXW_ADAPTER a;
    NTSTATUS s = STATUS_UNSUCCESSFUL, st, r;
    DXGKARG_COMMITVIDPN commit = { 0 };
    DXGKARG_PRESENT present = { 0 };
    DXGKARG_SETVIDPNSOURCEADDRESS flip = { 0 };
    AGXW_CONTEXT context;
    reset_world();
    a = started_owner();
    context.Magic = AGXW_CONTEXT_MAGIC, context.Adapter = a;
    if (how == 0) s = AgxwCommitVidPn(a, &commit);
    else if (how == 1) s = AgxwPresentDdi(&context, &present);
    else s = AgxwSetVidPnSourceAddressDdi(a, &flip);
    check(s == STATUS_SUCCESS, "one commit, present or flip accepted");
    clear_trace();
    st = AgxwStopDevice(a);
    r = AgxwRemoveDevice(a);
    check(st == STATUS_SUCCESS && unified_stop_ran() && cpu_writes > 0 && display_stops == 1,
          "the unified stop runs (flip quiesce, G17 CPU stop, display stop), as before");
    check(r == STATUS_SUCCESS && !freed_adapter.freed && hw_touches == 0, "Remove keeps the retained owner");
    save(dir, name, NULL);
}

/* ---- reviewer's cases on commit B --------------------------------------------------- */
/* (a) a kept exit after Shown with a present pending: its D590 is delivered
 * after Stop and again after Remove; zero DxgkCb calls. */
static void kept_present_pending_d590(const char *dir)
{
    PAGXW_ADAPTER a;
    NTSTATUS st, r;
    DXGKARG_COMMITVIDPN args = { 0 };
    reset_world();
    a = started_owner();
    check(present_cb_registered && a->DisplayScanoutCallbackRegistered, "the flip start registered the completion");
    (void)AgxwCommitVidPn(a, &args);
    fail_stage = 10; /* a stuck swap: the unified stop fails at stage 1, a kept exit */
    clear_trace();
    st = AgxwStopDevice(a);
    deliver_d590();
    r = AgxwRemoveDevice(a);
    deliver_d590();
    AgxwUnload();
    check(st == STATUS_SUCCESS && r == STATUS_SUCCESS && a->J813UnifiedKept, "kept, SUCCESS");
    check(d590_dxgkcb == 0 && !present_cb_registered && has("UNREGISTER:present-completion"),
          "the D590s after Stop and after Remove reach no DxgkCb: the completion was unregistered");
    save(dir, "kept_present_pending_d590", NULL);
}

/* (b) a vsync worker past its gate across the exit: no NotifyInterrupt after
 * Remove returns. */
static void kept_vsync_worker_in_flight(const char *dir)
{
    PAGXW_ADAPTER a;
    NTSTATUS st, r;
    reset_world();
    a = started_owner();
    arm_callbacks(a);
    vsync_worker_past_gate = 1;
    clear_trace();
    st = AgxwStopDevice(a);
    r = AgxwRemoveDevice(a);
    if (vsync_worker_past_gate) notify_after_remove++;
    AgxwUnload();
    check(st == STATUS_SUCCESS && r == STATUS_SUCCESS, "kept, SUCCESS");
    check(notify_after_remove == 0 && has("WAIT:vsync-rundown") && has("DELETE:vsync-timer") &&
              a->DisplayVsyncTimer == NULL,
          "Remove deleted the timer with wait and waited the rundown: no NotifyInterrupt after it returns");
    save(dir, "kept_vsync_worker_in_flight", NULL);
}

/* (c) SetPowerState D3 and D0 on a kept context touch nothing. */
static void kept_set_power_state(const char *dir)
{
    PAGXW_ADAPTER a;
    NTSTATUS s[4];
    reset_world();
    a = started_owner();
    (void)AgxwStopDevice(a);
    (void)AgxwRemoveDevice(a);
    check(a->J813UnifiedKept, "kept");
    clear_trace();
    s[0] = AgxwSetPowerState(a, APPLE_DISPLAY_CHILD_UID, PowerDeviceD3, PowerActionShutdown);
    s[1] = AgxwSetPowerState(a, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3, PowerActionShutdown);
    s[2] = AgxwSetPowerState(a, DISPLAY_ADAPTER_HW_ID, PowerDeviceD0, PowerActionNone);
    s[3] = AgxwSetPowerState(a, APPLE_DISPLAY_CHILD_UID, PowerDeviceD0, PowerActionNone);
    check(s[0] == STATUS_SUCCESS && s[1] == STATUS_SUCCESS && s[2] == STATUS_SUCCESS && s[3] == STATUS_SUCCESS,
          "D3 and D0 return STATUS_SUCCESS");
    check(used == 0 && bugchecks == 0 && hw_touches == 0 && a->PagingPoisoned == 0 && swaps == 0,
          "nothing is touched: no quiesce, no display call, no bugcheck");
    save(dir, "kept_set_power_state", NULL);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    shutdown_d3(argv[1]);
    shutdown_d3_owner_busy(argv[1]);
    monitor_off_on(argv[1]);
    armed_boot_flow(argv[1], "boot157_unarmed_then_armed", 0, 1);
    armed_boot_flow(argv[1], "boundary_armed_admission_refused", 1, 0);
    same_context_restart(argv[1]);
    failed_start_remove(argv[1]);
    before_arm_remove(argv[1]);
    remove_after_success(argv[1]);
    stop_stage1_busy_keeps_pin(argv[1]);
    a5_sequence(argv[1], "a5_stop_remove_unload", 0);
    a5_sequence(argv[1], "a5_release_post_stop_remove_unload", 1);
    a5_after_shown(argv[1], "a5_after_commit_runs_unified_stop", 0);
    a5_after_shown(argv[1], "a5_after_present_runs_unified_stop", 1);
    a5_after_shown(argv[1], "a5_after_flip_runs_unified_stop", 2);
    kept_present_pending_d590(argv[1]);
    kept_vsync_worker_in_flight(argv[1]);
    kept_set_power_state(argv[1]);
    printf("{\"result\":\"%s\",\"checks\":%u,\"failures\":%u}\n", failures ? "FAIL" : "PASS", checks,
           failures);
    return failures != 0;
}
