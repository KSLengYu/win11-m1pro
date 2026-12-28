/* SPDX-License-Identifier: MIT */
/* Jackson Sparks was here.. */
/*
 * AppleDisplayExt.c -- External DisplayPort (dcpext) KMDF driver for Apple Silicon.
 *
 * Drives external Display Coprocessors (dcpext / dcpext0..3) over RTKit + AFK/EPIC
 * (EP 0x23 disp0-service + EP 0x2a dcpdptx-port-epic:0 + firmware 27.x auxiliary
 * AFK endpoints), coordinating DP Alt Mode PHY/AUX/AUSPLL/DPXBAR state with
 * \Device\AppleTypeC and exposing scanout/mode IOCTLs for the IddCx indirect
 * display driver. Supports dynamic multi-port hot-swap across multiple dcpext
 * instances (e.g. T6030 dcpext0 on Ports 0/2 and dcpext1 on Port 1) while
 * sharing a single triple-buffered scanout backing pool.
 */

#include <ntddk.h>
#include <wdf.h>
#include <intrin.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "AppleAdtCore.h"
#include "AppleDisplayExtIoctl.h"
#include "AppleDisplayExtKernelInterface.h"
#include "../AppleTypeC/AppleTypeCIoctl.h"
#include "../AppleDisplay/AppleDisplayDartPlatform.h"
#include "../AppleRtkit/AppleAscCore.h"
#include "../AppleRtkit/AppleRtkitCore.h"
#include "../AppleRtkit/AppleRtkitRuntimeCore.h"
#include "../AppleRtkit/AppleAfkCore.h"
#include "../AppleRtkit/AppleAfkRuntimeCore.h"
#include "../AppleDcp/AppleDcpRtkitTransportCore.h"
#include "../AppleDcp/AppleDcpAfkTransportCore.h"
#include "../AppleDcp/AppleDcpServiceCore.h"
#include "../AppleDcp/AppleDcpAvAudioCore.h"
#include "../AppleDcp/AppleDcpIbootCore.h"
#include "../AppleDcp/AppleDcpIbootRuntimeCore.h"
#include "../AppleDcp/AppleDcpDptxCore.h"
#include "../AppleDcp/AppleDcpDcpepCore.h"
#include "../AppleDcp/AppleDcpDcpepRuntimeCore.h"
#include "../AppleDcp/AppleDcpIomfbCore.h"

#define DISPEXT_TAG 'txED'

#define DISPEXT_DEFAULT_MBOX_OFF    0x08000u
#define DISPEXT_HW_SOURCE_NONE      0u
#define DISPEXT_HW_SOURCE_PNP       1u
#define DISPEXT_HW_SOURCE_ADT       2u
#define DISPEXT_HW_SOURCE_FALLBACK  3u

/* T8142 (J813) fallback physical addresses when neither PnP _CRS nor live ADT resolves hardware */
#define T8142_DCPEXT0_COPROC_PA     UINT64_C(0x506e00000)
#define T8142_DCPEXT0_COPROC_SIZE   0x10000u
#define T8142_DCPEXT0_MBOX_OFF      DISPEXT_DEFAULT_MBOX_OFF
#define T8142_DART_DCPEXT0_PA       UINT64_C(0x506340000)
#define T8142_DART_DCPEXT0_SIZE     0x20000u
#define T8142_DART_DCPEXT0_SID      23u
#define T8142_DART_DISPEXT0_PA      UINT64_C(0x506300000)
#define T8142_DART_DISPEXT0_SIZE    0x0c000u
#define T8142_DART_DISPEXT0_SID     0u

#define T8142_DCPEXT1_COPROC_PA     UINT64_C(0x3aae00000)
#define T8142_DCPEXT1_COPROC_SIZE   0x10000u
#define T8142_DCPEXT1_MBOX_OFF      DISPEXT_DEFAULT_MBOX_OFF
#define T8142_DART_DCPEXT1_PA       UINT64_C(0x3aa340000)
#define T8142_DART_DCPEXT1_SIZE     0x20000u
#define T8142_DART_DCPEXT1_SID      23u
#define T8142_DART_DISPEXT1_PA      UINT64_C(0x3aa300000)
#define T8142_DART_DISPEXT1_SIZE    0x0c000u
#define T8142_DART_DISPEXT1_SID     0u

#define DISPEXT_EP_SYSTEM           0x20u
#define DISPEXT_EP_IBOOT            0x23u
#define DISPEXT_EP_DPTX_CTRL        0x24u
#define DISPEXT_EP_DPTX             0x2au
#define DISPEXT_EP_REMOTE_ALLOC     0x2du
#define DISPEXT_MAX_AUX_AFK         10u

#define DISPEXT_DART_PAGE_SIZE      0x4000u
#define DISPEXT_OOL_BUF_SIZE        0x4000u
#define DISPEXT_EP_DPAVSERV         0x28u
#define DISPEXT_EP_AV               0x29u
#define DISPEXT_EPIC_SUBTYPE_TEARDOWN 0x32u
#define DISPEXT_AV_OOL_BUF_SIZE     0x8000u   /* 32 KiB: 64B hdr + 48B osobj hdr + 16384B elements */
#define DISPEXT_AV_ELEMENTS_MAX     16384u
#define DISPEXT_DPAV_OOL_BUF_SIZE   0xC000u   /* 48 KiB: 64B hdr + 48B resp + 32776B EDID buf */
#define DISPEXT_DPAV_EDID_LEADING   8u
#define DISPEXT_DPAV_EDID_MAX_SIZE  32768u
#define DISPEXT_DPAV_EDID_BUF_SIZE  (DISPEXT_DPAV_EDID_LEADING + DISPEXT_DPAV_EDID_MAX_SIZE)
#define DISPEXT_DPAV_CMD_SIZE       48u
#define DISPEXT_DPAV_RESP_HDR_SIZE  48u
/* Triple-buffered scanout so a rapid animation burst never overwrites a live scanning buffer */
#define DISPEXT_FB_SIZE             (36u * 1024u * 1024u)
#define DISPEXT_FB_COUNT            3u
#define DISPEXT_FB_NONE             0xFFFFFFFFu

#define DISPEXT_ADT_MAX_SLOTS       4u
#define DISPEXT_ADT_MAX_RANGES      16u

#define DISPEXT_IOMFB_MAPPING_CAPACITY \
    (ASI_DCP_IOMFB_MAX_MEMDESC + ASI_DCP_IOMFB_MAX_DISP_REGISTERS)
#define DISPEXT_IOMFB_OPEN_QUIET_POLLS   200000u
#define DISPEXT_IOMFB_OPEN_DEADLINE_US   (2500ULL * 1000ULL)
#define DISPEXT_IOMFB_SETTLE_BUDGET_US   (500ULL * 1000ULL)
#define DISPEXT_IOMFB_SETTLE_QUIET_POLLS 10u
#define DISPEXT_IOMFB_SWAP_DEADLINE_US   (100ULL * 1000ULL)
#define DISPEXT_MAX_NATIVE_SURFACES      16u
#define DISPEXT_NATIVE_SLOT_NONE         0xFFFFFFFFu
#define DISPEXT_NATIVE_SWAP_DEADLINE_US  (50ULL * 1000ULL)

typedef struct _DISPEXT_NATIVE_SURFACE {
    BOOLEAN  Used;
    BOOLEAN  MappedDcpDart;
    uint32_t Gen;
    uint32_t Width;
    uint32_t Height;
    uint32_t Stride;
    uint32_t Format;
    uint64_t Iova;
    uint64_t MappedLength;
} DISPEXT_NATIVE_SURFACE;
#define DISPEXT_IOMFB_PROBE_DEADLINE_US  (250ULL * 1000ULL)
#define DISPEXT_IOMFB_PMGR_DCP_PA        UINT64_C(0x28E3D0000)
#define DISPEXT_IOMFB_PMGR_DCP_SIZE      0x4000u
#define DISPEXT_IOMFB_DART_SID_PIODMA    4u
#define DISPEXT_IOMFB_SURFACE_SLOT       1u

typedef struct _DISPEXT_IOMFB_MAPPING {
    BOOLEAN  Used;
    BOOLEAN  IsAllocation;
    BOOLEAN  PiodmaMapped;
    uint8_t  *CpuVa;
    uint64_t *PhysPages;
    size_t   PageCount;
    uint64_t Iova;
    uint64_t MappedLength;
} DISPEXT_IOMFB_MAPPING;

/* Bringup step markers for telemetry */
#define STEP_NONE                   0u
#define STEP_MAP_MMIO               1u
#define STEP_ATTACH_DARTS           2u
#define STEP_RTKIT_BOOT             3u
#define STEP_START_AFK              4u
#define STEP_DISCOVER_SERVICES      5u
#define STEP_DPTX_CONNECT           6u
#define STEP_DPTX_REQUEST_DISP      7u
#define STEP_DPTX_SET_HPD           8u
#define STEP_IBOOT_SET_POWER        9u
#define STEP_IBOOT_WAIT_HPD         10u
#define STEP_IBOOT_GET_MODES        11u
#define STEP_IBOOT_SET_MODE         12u
#define STEP_ALLOC_FB               13u
#define STEP_INITIAL_SWAP           14u
#define STEP_STREAMING              15u

typedef struct _DISPEXT_DMA_BUF {
    uint8_t  *CpuVa;
    uint64_t *PhysPages;
    size_t    PageCount;
    size_t    Size;
    uint64_t  Iova;
    uint64_t  MappedLength;
    BOOLEAN   Mapped;
} DISPEXT_DMA_BUF;

typedef struct _DISPEXT_ADT_RANGE {
    uint64_t BusAddr;
    uint64_t ParentAddr;
    uint64_t Size;
} DISPEXT_ADT_RANGE;

typedef struct _DISPEXT_ADT_SLOT {
    BOOLEAN  HasCoproc;
    uint64_t CoprocBus;
    uint64_t CoprocSize;
    BOOLEAN  HasDcpDart;
    uint64_t DcpDartBus;
    uint64_t DcpDartSize;
    BOOLEAN  DcpDartIsT6000;
    BOOLEAN  DcpDartIsT8020;
    BOOLEAN  HasDcpSid;
    uint32_t DcpDartSid;
    BOOLEAN  HasDispDart;
    uint64_t DispDartBus;
    uint64_t DispDartSize;
    BOOLEAN  DispDartIsT6000;
    BOOLEAN  DispDartIsT8020;
    BOOLEAN  HasDispSid;
    uint32_t DispDartSid;
} DISPEXT_ADT_SLOT;

typedef struct _DISPEXT_ADT_SCAN {
    uint32_t          RangeCount;
    DISPEXT_ADT_RANGE Ranges[DISPEXT_ADT_MAX_RANGES];
    DISPEXT_ADT_SLOT  Slots[DISPEXT_ADT_MAX_SLOTS];
} DISPEXT_ADT_SCAN;

typedef struct _DISPEXT_RESOLVED_SLOT {
    BOOLEAN  Valid;
    uint64_t CoprocPa;
    uint64_t CoprocSize;
    uint64_t DcpDartPa;
    uint64_t DcpDartSize;
    uint64_t DispDartPa;
    uint64_t DispDartSize;
    BOOLEAN  DcpDartIsT6000;
    BOOLEAN  DispDartIsT6000;
    BOOLEAN  DcpDartIsT8020;
    BOOLEAN  DispDartIsT8020;
    BOOLEAN  HasDcpSid;
    uint32_t DcpDartSid;
    BOOLEAN  HasDispSid;
    uint32_t DispDartSid;
} DISPEXT_RESOLVED_SLOT;

struct _DISPEXT_CONTEXT;

typedef struct _DISPEXT_HEAD {
    struct _DISPEXT_CONTEXT *Ctx;
    uint32_t SlotIndex;
    uint32_t PortIndex;
    uint32_t State;

    /* Resolved hardware aperture & DART parameters */
    uint64_t CoprocPa;
    uint64_t DcpDartPa;
    uint64_t DispDartPa;
    uint32_t MboxOffset;
    uint32_t DcpDartSid;
    uint32_t DispDartSid;
    BOOLEAN  DcpDartIsT6000;
    BOOLEAN  DispDartIsT6000;
    BOOLEAN  DcpDartIsT8020;
    BOOLEAN  DispDartIsT8020;
    uint32_t HwSource;

    /* Mapped MMIO regions */
    PUCHAR CoprocBase;
    SIZE_T CoprocSize;
    PUCHAR DcpDartBase;
    SIZE_T DcpDartSize;
    PUCHAR DispDartBase;
    SIZE_T DispDartSize;

    /* DART platforms */
    APPLE_DISPLAY_DART_PLATFORM DcpDart;
    APPLE_DISPLAY_DART_PLATFORM DispDart;
    APPLE_DISPLAY_DART_PLATFORM PiodmaDart;
    BOOLEAN  PiodmaSharedRoot;
    BOOLEAN  PiodmaReady;

    /* EP 0x37 DCPEP / IOMFB V13.5 runtime state */
    DISPEXT_DMA_BUF DcpepShmem;
    struct asi_dcp_dcpep_runtime Dcpep;
    struct asi_dcp_iomfb_client Iomfb;
    DISPEXT_IOMFB_MAPPING *IomfbMappings;
    uint8_t *IomfbA408InBuf;
    BOOLEAN  DcpepReady;
    BOOLEAN  IomfbClientActive;
    BOOLEAN  IomfbOpen;
    BOOLEAN  IomfbSwapActive;
    BOOLEAN  IomfbBringUpFailed;
    BOOLEAN  IomfbFirstSwapClearDone;
    BOOLEAN  DcpepPumpSpin;
    uint32_t IomfbPendingSwapId;
    BOOLEAN  IomfbSwapDoneSeen;
    BOOLEAN  IomfbSwapAbortSeen;
    uint32_t IomfbSurfaceIdSeq;
    int32_t  IomfbInitRc;
    int32_t  IomfbOpenRc;
    uint32_t IomfbOpenElapsedMs;
    int32_t  IomfbProbeA407Rc;
    int32_t  IomfbProbeA408Rc;
    uint32_t IomfbProbeA408Ret;
    BOOLEAN  IomfbProbeD589Seen;
    uint32_t IomfbD589Count;
    uint32_t IomfbD592Count;
    uint32_t IomfbD589InLen;
    uint32_t IomfbLastSwapId;
    uint32_t IomfbConsecSwapFailures;
    uint32_t IomfbFallbackCount;
    uint32_t IomfbLastCbCount;
    uint32_t IomfbLastCbTags[8];

    /* RTKit + AFK + iBoot runtimes */
    struct ntasi_asc_transport Asc;
    struct asi_dcp_rtkit_transport Rtkit;
    struct asi_dcp_afk_transport AfkSystem;
    struct asi_dcp_afk_transport AfkIboot;
    struct asi_dcp_afk_transport AfkDptxCtrl;
    struct asi_dcp_afk_transport AfkDptx;
    struct asi_dcp_iboot_runtime Iboot;

    /* Auxiliary AFK service endpoints (firmware 27.x: 0x21..0x2b) */
    struct {
        uint8_t  Endpoint;
        BOOLEAN  Active;
        BOOLEAN  Started;
        uint16_t Seq;
        uint32_t RxCount;
        struct asi_dcp_afk_transport Afk;
    } AuxAfk[DISPEXT_MAX_AUX_AFK];
    uint32_t AuxAfkCount;
    uint16_t SysSeq;

    /* Diagnostic RX counters & headers */
    uint32_t SysRxCount;
    uint32_t CtrlRxCount;
    uint32_t DptxRxCount;
    uint64_t FirstDptxHdr;
    uint64_t FirstCtrlHdr;
    uint64_t RtkitEndpointsMask;

    /* EP 0x23 iBoot AFKV2 state */
    BOOLEAN  IbootAnnounced;
    BOOLEAN  IbootWireV2;
    uint32_t IbootChannel;
    uint16_t IbootSeq;
    uint8_t  IbootCmdId;
    DISPEXT_DMA_BUF IbootTxBuf;
    DISPEXT_DMA_BUF IbootRxBuf;
    BOOLEAN  IbootReplyReceived;
    uint32_t IbootReplyRetcode;
    uint32_t IbootReplyLen;

    /* EP 0x2a DPTX state */
    BOOLEAN  AfkReady;
    BOOLEAN  InLinkConfigChange;
    uint32_t LinkCfgCalls;
    BOOLEAN  DptxAnnounced;
    BOOLEAN  DptxWireV2;
    uint32_t DptxChannel;
    uint16_t DptxSeq;
    uint16_t CtrlSeq;
    uint8_t  DptxCmdId;
    DISPEXT_DMA_BUF DptxTxBuf;
    DISPEXT_DMA_BUF DptxRxBuf;
    BOOLEAN  DptxReplyReceived;
    uint32_t DptxReplyRetcode;
    uint32_t DptxReplyLen;
    uint8_t  DptxReplyData[256];

    /* Per-head DP link settings */
    uint32_t LinkRateEnum;    /* ASI_DCPDPTX_LINK_RATE_* */

    /* EP 0x28 DPAVSERV (real monitor EDID via dcpav-service-epic) */
    BOOLEAN  DpavAnnounced;
    BOOLEAN  DpavWireV2;
    uint32_t DpavChannel;
    uint16_t DpavSeq;
    DISPEXT_DMA_BUF DpavTxBuf;
    DISPEXT_DMA_BUF DpavRxBuf;
    BOOLEAN  DpavReplyReceived;
    uint32_t DpavReplyRetcode;
    uint32_t DpavReplyLen;

    /* EP 0x29 AV audio (DCPAVAudioInterface) */
    BOOLEAN  AvAudioAnnounced;
    BOOLEAN  AvAudioWireV2;
    BOOLEAN  AvAudioOpen;
    BOOLEAN  AvAudioLinkStarted;
    BOOLEAN  AvAudioClosing;
    uint32_t AvAudioChannel;
    uint16_t AvAudioSeq;
    uint32_t AvAudioCmdVer; /* 135 (v13.5+) or 123 (v12.3) */
    uint32_t AvAudioConnectionCookie;
    uint32_t AvAudioModeCount;
    uint32_t AvAudioElementsBytes;
    int32_t  AvAudioLastError;
    uint32_t AvAudioRxCount;
    DISPEXT_DMA_BUF AvAudioTxBuf;
    DISPEXT_DMA_BUF AvAudioRxBuf;
    BOOLEAN  AvAudioReplyReceived;
    uint32_t AvAudioReplyRetcode;
    uint32_t AvAudioReplyLen;
    char     AvAudioServiceName[64];
    char     AvAudioProviderClass[64];
    struct asi_dcp_av_audio_mode AvAudioModes[APPLE_DISPEXT_MAX_AUDIO_MODES];
    uint32_t LinkRateMbps;
    uint32_t ActiveLanes;
    uint32_t MaxLanes;
    uint8_t  DriveVolt[4];
    uint8_t  DrivePre[4];
    BOOLEAN  DownSpread;

    /* Per-head DART IOVA mappings of the shared Ctx->Fb[] backing pages */
    uint64_t FbIova[DISPEXT_FB_COUNT];
    BOOLEAN  FbMapped[DISPEXT_FB_COUNT];

    /* Native AppleAgxWddm zero-copy scanout surface mappings */
    DISPEXT_NATIVE_SURFACE NativeSurfaces[DISPEXT_MAX_NATIVE_SURFACES];
    uint32_t NativeHeadGen;
    uint32_t NativeHandleSeq;
    uint32_t ActiveNativeSlot;

    /* Retired active native IOVA temporarily backed by Fb[0] black pages until
     * the next confirmed scanout swap onto Fb[0] proves DCP dropped the IOVA. */
    uint64_t ZombieIova;
    uint64_t ZombieLength;
    BOOLEAN  ZombieMappedDcp;

    /* Streaming low-CPU iBoot poll mode */
    BOOLEAN   FastPollMode;
    uint32_t  EmptyPollCount;
    ULONGLONG IbootDeadlineUs;
} DISPEXT_HEAD, *PDISPEXT_HEAD;

typedef struct _DISPEXT_CONTEXT {
    WDFDEVICE Device;
    KMUTEX PresentLock;
    KMUTEX Lock;
    KMUTEX FbLock;

    /* PnP _CRS memory descriptors captured in PrepareHardware (optional) */
    PHYSICAL_ADDRESS PnpMemPa[4];
    ULONG            PnpMemLen[4];
    ULONG            PnpMemCount;

    /* One-time live Aura EL2 ADT discovery cache */
    BOOLEAN               AdtScanned;
    uint32_t              ChipId;
    DISPEXT_RESOLVED_SLOT AdtSlots[DISPEXT_ADT_MAX_SLOTS];
    uint32_t              AdtValidSlotCount;
    PUCHAR                T6000PmgrBase;
    SIZE_T                T6000PmgrSize;
    ULONGLONG             RetryBackoffUntilMs;

    /* Lazily-allocated per-dcpext hardware heads (indexed by dcpext slot 0..3) */
    PDISPEXT_HEAD Heads[DISPEXT_ADT_MAX_SLOTS];
    PDISPEXT_HEAD ActiveHead;
    uint32_t      PortIndex;
    uint32_t      LastStreamingPort;
    uint32_t      LastTriedPort;
    uint32_t      PrevDpConnMask;
    uint32_t      PendingRisingDpMask;
    ULONGLONG     PortBackoffUntilMs[APPLE_TYPEC_MAX_PORTS];

    /* Raw timing/color modes from active head's disp0-service */
    uint8_t  RawTimingModes[APPLE_DISPEXT_MAX_MODES][ASI_DCP_TIMING_MODE_SIZE];
    uint32_t TimingModeCount;
    uint8_t  RawColorModes[16][ASI_DCP_COLOR_MODE_SIZE];
    uint32_t ColorModeCount;
    uint32_t ActiveTimingIdx;
    uint32_t ActiveColorIdx;
    BOOLEAN  HdrActive;
    uint32_t SdrColorIdx;
    uint32_t HdrColorIdx;
    uint32_t LayerFmt;
    uint32_t LayerColorspace;
    uint32_t LayerEotf;
    uint32_t UseSetSurface;

    /* Shared triple-buffered linear BGRA scanout backing pages */
    DISPEXT_DMA_BUF Fb[DISPEXT_FB_COUNT];
    ULONGLONG FbSupersededUs[DISPEXT_FB_COUNT];
    APPLE_DISPEXT_RECT FbDirty[DISPEXT_FB_COUNT];
    uint32_t FrontFb;
    uint32_t PendingFb;
    uint32_t InFlightFb;
    uint32_t ModeGen;
    PEPROCESS LastPresentProcess;

    /* High-resolution timers for backbuffer retirement and iBoot polling */
    PEX_TIMER RetireTimer;
    KEVENT    RetireEvent;
    PEX_TIMER PollTimer;
    KEVENT    PollEvent;

    /* Per-frame latency & dirty-rect telemetry */
    APPLE_DISPEXT_PERF Perf;

    /* Crashlog telemetry & auto-recovery state (preserved across head resets) */
    APPLE_DISPEXT_CRASHLOG CrashLog;
    uint32_t  ConsecCrashRecoveries;
    ULONGLONG StreamStartMs;
    ULONGLONG CrashRecoverAfterMs;
    BOOLEAN   IomfbDisabledAfterCrash;
    BOOLEAN   HasLastCrashIomfb;
    uint32_t  LastCrashDcpDartErr;
    uint32_t  LastCrashDispDartErr;
    APPLE_DISPEXT_IOMFB_INFO LastCrashIomfb;

    /* DPTX AP-call trace ring (last 64 calls) */
    APPLE_DISPEXT_DPTX_TRACE DptxTrace;
    ULONGLONG LastDptxTraceMs;

    /* Background worker & decoupled swap threads */
    PKTHREAD WorkerThread;
    PKTHREAD SwapThread;
    KEVENT   StopEvent;
    KEVENT   ReconnectEvent;
    KEVENT   DisplayWakeEvent;
    KEVENT   SwapWakeEvent;
    volatile LONG Stopping;
    volatile LONG DisplayOff;
    PVOID    DisplayStateHandle;
    BOOLEAN  ParkedForSleep;      /* D0Exit to D3 stopped the worker; D0Entry restarts it */
    BOOLEAN  ParkedForHibernate;  /* D0Exit observed PowerActionHibernate */

    /* Public telemetry snapshot */
    APPLE_DISPEXT_STATUS Status;

    /* Raw physical monitor EDID retrieved from dcpav-service-epic (EP 0x28) */
    uint32_t EdidLength;
    uint8_t  EdidData[APPLE_DISPEXT_MAX_EDID_SIZE];
    BOOLEAN  VrrSupported;
    uint32_t VrrMinHz;
    uint32_t VrrMaxHz;

    /* In-kernel native scanout client (AppleDisplay / AppleAgxWddm) */
    KSPIN_LOCK                      NativeCbLock;
    EX_RUNDOWN_REF                  NativeCbRundown;
    PAPPLE_DISPEXT_HOTPLUG_CALLBACK NativeCallback;
    PVOID                           NativeCallbackCtx;
    volatile LONG                   NativeClientActive;
    volatile LONG                   PendingNativeNotify; /* 0=none, 1=disconnect, 2=connect */
} DISPEXT_CONTEXT, *PDISPEXT_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DISPEXT_CONTEXT, DispExtGetContext)

/* -------------------------------------------------------------------------
 * Helpers: delays, cache maintenance, contiguous 16 KiB DMA allocation
 * ------------------------------------------------------------------------- */

static VOID DispExtSleepMs(_In_ ULONG Milliseconds)
{
    LARGE_INTEGER Interval;
    Interval.QuadPart = -((LONGLONG)Milliseconds * 10000LL);
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

static ULONGLONG DispExtNowMs(VOID)
{
    return (ULONGLONG)KeQueryInterruptTime() / 10000ULL;
}

static ULONGLONG DispExtNowUs(VOID)
{
    ULONG64 Qpc = 0ULL;
    return (ULONGLONG)KeQueryInterruptTimePrecise(&Qpc) / 10ULL;
}

static __forceinline VOID DispExtDrainWriteCombine(VOID)
{
#if defined(_M_ARM64)
    __dsb(_ARM64_BARRIER_SY);
#else
    KeMemoryBarrier();
#endif
}

static VOID DispExtRetireTimerCallback(
    _In_ PEX_TIMER Timer,
    _In_opt_ PVOID Context)
{
    PDISPEXT_CONTEXT Ctx = (PDISPEXT_CONTEXT)Context;
    UNREFERENCED_PARAMETER(Timer);
    if (Ctx != NULL) {
        KeSetEvent(&Ctx->RetireEvent, IO_NO_INCREMENT, FALSE);
    }
}

static VOID DispExtPollTimerCallback(
    _In_ PEX_TIMER Timer,
    _In_opt_ PVOID Context)
{
    PDISPEXT_CONTEXT Ctx = (PDISPEXT_CONTEXT)Context;
    UNREFERENCED_PARAMETER(Timer);
    if (Ctx != NULL) {
        KeSetEvent(&Ctx->PollEvent, IO_NO_INCREMENT, FALSE);
    }
}

static VOID DispExtMarkAllFbFullDirtyLocked(_Inout_ PDISPEXT_CONTEXT Ctx)
{
    uint32_t i;
    APPLE_DISPEXT_RECT Full;
    Full.Left = 0u;
    Full.Top = 0u;
    Full.Right = Ctx->Status.ActiveWidth;
    Full.Bottom = Ctx->Status.ActiveHeight;
    for (i = 0u; i < DISPEXT_FB_COUNT; i++) {
        Ctx->FbDirty[i] = Full;
    }
}

static VOID DispExtInvalidatePendingAndMarkDirty(_Inout_ PDISPEXT_CONTEXT Ctx)
{
    KeWaitForSingleObject(&Ctx->FbLock, Executive, KernelMode, FALSE, NULL);
    Ctx->ModeGen++;
    Ctx->PendingFb = DISPEXT_FB_NONE;
    Ctx->LastPresentProcess = NULL;
    DispExtMarkAllFbFullDirtyLocked(Ctx);
    KeReleaseMutex(&Ctx->FbLock, FALSE);
}

static VOID DispExtUnionRect(
    _Inout_ APPLE_DISPEXT_RECT *Dst,
    _In_ const APPLE_DISPEXT_RECT *Add)
{
    if (Add->Right <= Add->Left || Add->Bottom <= Add->Top) {
        return;
    }
    if (Dst->Right <= Dst->Left || Dst->Bottom <= Dst->Top) {
        *Dst = *Add;
        return;
    }
    if (Add->Left < Dst->Left) Dst->Left = Add->Left;
    if (Add->Top < Dst->Top) Dst->Top = Add->Top;
    if (Add->Right > Dst->Right) Dst->Right = Add->Right;
    if (Add->Bottom > Dst->Bottom) Dst->Bottom = Add->Bottom;
}

/* Wait (without holding Ctx->Lock) until Fb[Back] has been off active scanout
 * for at least one full display refresh period after being superseded. Under
 * triple buffering, steady 60/120 Hz pacing incurs zero wait; only bursts that
 * queue 3+ frames inside a single VSync wait briefly to avoid mid-scanout tear. */
static NTSTATUS DispExtWaitBackBufferRetiredLocked(
    _Inout_ PDISPEXT_CONTEXT Ctx,
    _Out_ uint32_t *OutBack)
{
    for (;;) {
        uint32_t Back;
        ULONGLONG SupersededUs;
        ULONGLONG NowUs;
        ULONGLONG FrameUs;
        ULONGLONG SafeRetireUs;

        if (Ctx->Status.State != APPLE_DISPEXT_STATE_STREAMING || Ctx->ActiveHead == NULL) {
            return STATUS_DEVICE_NOT_READY;
        }
        Back = (Ctx->FrontFb + 1u) % DISPEXT_FB_COUNT;
        SupersededUs = Ctx->FbSupersededUs[Back];
        if (SupersededUs == 0ULL) {
            *OutBack = Back;
            return STATUS_SUCCESS;
        }
        FrameUs = (Ctx->Status.ActiveFps >= 24u && Ctx->Status.ActiveFps <= 240u)
                      ? (1000000ULL / (ULONGLONG)Ctx->Status.ActiveFps)
                      : 16667ULL;
        SafeRetireUs = FrameUs;
        NowUs = DispExtNowUs();
        if (NowUs >= SupersededUs && (NowUs - SupersededUs) >= SafeRetireUs) {
            *OutBack = Back;
            return STATUS_SUCCESS;
        }
        {
            ULONGLONG RemUs = (NowUs >= SupersededUs) ? (SafeRetireUs - (NowUs - SupersededUs)) : SafeRetireUs;
            ULONGLONG WaitStartUs = NowUs;
            ULONGLONG WaitEndUs;
            LARGE_INTEGER WaitInt;
            LARGE_INTEGER LockTmo;
            if (RemUs > 25000ULL) RemUs = 25000ULL;
            if (RemUs < 250ULL)   RemUs = 250ULL;
            KeReleaseMutex(&Ctx->Lock, FALSE);
            WaitInt.QuadPart = -((LONGLONG)RemUs * 10LL);
            if (Ctx->RetireTimer != NULL && KeGetCurrentIrql() == PASSIVE_LEVEL) {
                EXT_SET_PARAMETERS TimerParams;
                ExInitializeSetTimerParameters(&TimerParams);
                TimerParams.NoWakeTolerance = 0;
                KeClearEvent(&Ctx->RetireEvent);
                if (!ExSetTimer(Ctx->RetireTimer, WaitInt.QuadPart, 0, &TimerParams)) {
                    (VOID)KeWaitForSingleObject(&Ctx->RetireEvent, Executive, KernelMode, FALSE, NULL);
                    (VOID)ExCancelTimer(Ctx->RetireTimer, NULL);
                } else {
                    (VOID)ExCancelTimer(Ctx->RetireTimer, NULL);
                    KeDelayExecutionThread(KernelMode, FALSE, &WaitInt);
                }
            } else {
                KeDelayExecutionThread(KernelMode, FALSE, &WaitInt);
            }
            LockTmo.QuadPart = -(5000LL * 10000LL);
            if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
                return STATUS_DEVICE_BUSY;
            }
            WaitEndUs = DispExtNowUs();
            if (WaitEndUs >= WaitStartUs) {
                ULONGLONG WaitedUs = WaitEndUs - WaitStartUs;
                Ctx->Perf.WaitRetireCount++;
                Ctx->Perf.WaitRetireUsTotal += WaitedUs;
                Ctx->Perf.LastWaitUs = (WaitedUs > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)WaitedUs;
            }
        }
    }
}

static uint32_t DispExtRateEnumToMbps(uint32_t RateEnum)
{
    switch (RateEnum) {
    case ASI_DCPDPTX_LINK_RATE_RBR:  return 1620u;
    case ASI_DCPDPTX_LINK_RATE_HBR:  return 2700u;
    case ASI_DCPDPTX_LINK_RATE_HBR2: return 5400u;
    case ASI_DCPDPTX_LINK_RATE_HBR3: return 8100u;
    default:                         return 0u;
    }
}

static uint32_t DispExtMbpsToRateEnum(uint32_t Mbps)
{
    if (Mbps >= 8100u) return ASI_DCPDPTX_LINK_RATE_HBR3;
    if (Mbps >= 5400u) return ASI_DCPDPTX_LINK_RATE_HBR2;
    if (Mbps >= 2700u) return ASI_DCPDPTX_LINK_RATE_HBR;
    if (Mbps >= 1620u) return ASI_DCPDPTX_LINK_RATE_RBR;
    return ASI_DCPDPTX_LINK_RATE_HBR2;
}

static int DispExtAllocContigPages(
    _In_ size_t Size,
    _In_ MEMORY_CACHING_TYPE CacheType,
    _Out_ uint8_t **OutCpuVa,
    _Out_ uint64_t **OutPhysPages,
    _Out_ size_t *OutPageCount,
    _Out_ size_t *OutRoundedSize)
{
    PHYSICAL_ADDRESS Low = { 0 };
    PHYSICAL_ADDRESS High;
    PHYSICAL_ADDRESS Boundary = { 0 };
    size_t Rounded;
    size_t AllocSize;
    size_t Pages;
    uint8_t *RawVa;
    uint8_t *AlignedVa;
    uint64_t *PhysArr;
    uint64_t RawPa;
    uint64_t AlignedPa;
    size_t Offset;
    size_t i;

    High.QuadPart = -1LL;
    Rounded = (Size + DISPEXT_DART_PAGE_SIZE - 1u) & ~((size_t)DISPEXT_DART_PAGE_SIZE - 1u);
    if (Rounded == 0) {
        Rounded = DISPEXT_DART_PAGE_SIZE;
    }
    Pages = Rounded / DISPEXT_DART_PAGE_SIZE;
    /* Over-allocate by 16 KiB so we can always align physical address to 16 KiB DART page boundary */
    AllocSize = Rounded + DISPEXT_DART_PAGE_SIZE;

    RawVa = (uint8_t *)MmAllocateContiguousMemorySpecifyCache(
        AllocSize, Low, High, Boundary, CacheType);
    if (RawVa == NULL) {
        return -1;
    }
    RtlZeroMemory(RawVa, AllocSize);

    RawPa = (uint64_t)MmGetPhysicalAddress(RawVa).QuadPart;
    AlignedPa = (RawPa + DISPEXT_DART_PAGE_SIZE - 1u) & ~((uint64_t)DISPEXT_DART_PAGE_SIZE - 1u);
    Offset = (size_t)(AlignedPa - RawPa);
    AlignedVa = RawVa + Offset;

    /* Store RawVa at PhysArr[Pages] so Free can recover it if needed */
    PhysArr = (uint64_t *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, (Pages + 1u) * sizeof(uint64_t), DISPEXT_TAG);
    if (PhysArr == NULL) {
        MmFreeContiguousMemory(RawVa);
        return -1;
    }

    for (i = 0; i < Pages; i++) {
        PhysArr[i] = AlignedPa + (uint64_t)i * DISPEXT_DART_PAGE_SIZE;
    }
    PhysArr[Pages] = (uint64_t)(uintptr_t)RawVa;

    *OutCpuVa = AlignedVa;
    *OutPhysPages = PhysArr;
    *OutPageCount = Pages;
    *OutRoundedSize = Rounded;
    return 0;
}

static VOID DispExtFreeContigPages(
    _In_opt_ uint8_t *CpuVa,
    _In_opt_ uint64_t *PhysPages,
    _In_ size_t PageCount)
{
    uint8_t *RawVa = CpuVa;
    if (PhysPages != NULL) {
        if (PageCount > 0 && PhysPages[PageCount] != 0) {
            RawVa = (uint8_t *)(uintptr_t)PhysPages[PageCount];
        }
        ExFreePoolWithTag(PhysPages, DISPEXT_TAG);
    }
    if (RawVa != NULL) {
        MmFreeContiguousMemory(RawVa);
    }
}

static NTSTATUS DispExtAllocAndMapDmaBuf(
    _Inout_ struct ntasi_dart_handoff_runtime *Dart,
    _In_ size_t Size,
    _In_ MEMORY_CACHING_TYPE CacheType,
    _Inout_ DISPEXT_DMA_BUF *Buf)
{
    int rc;
    if (Buf->CpuVa != NULL && Buf->PhysPages != NULL && Buf->Size >= Size) {
        /* Reuse backing pages kept across cold S4 sleep instead of leaking them. */
        if (Buf->Mapped)
            return STATUS_SUCCESS;
        RtlZeroMemory(Buf->CpuVa, Buf->Size);
        rc = ntasi_dart_handoff_map_pages(
            Dart, Buf->PhysPages, Buf->PageCount, &Buf->Iova);
        if (rc != 0) {
            Buf->Iova = 0u;
            Buf->MappedLength = 0u;
            return STATUS_UNSUCCESSFUL;
        }
        Buf->MappedLength = Buf->Size;
        Buf->Mapped = TRUE;
        return STATUS_SUCCESS;
    }
    RtlZeroMemory(Buf, sizeof(*Buf));
    if (DispExtAllocContigPages(Size, CacheType, &Buf->CpuVa, &Buf->PhysPages,
                                &Buf->PageCount, &Buf->Size) != 0) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    rc = ntasi_dart_handoff_map_pages(
        Dart, Buf->PhysPages, Buf->PageCount, &Buf->Iova);
    Buf->MappedLength = Buf->Size;
    if (rc != 0) {
        DispExtFreeContigPages(Buf->CpuVa, Buf->PhysPages, Buf->PageCount);
        RtlZeroMemory(Buf, sizeof(*Buf));
        return STATUS_UNSUCCESSFUL;
    }
    Buf->Mapped = TRUE;
    return STATUS_SUCCESS;
}

/* -------------------------------------------------------------------------
 * Kernel-to-kernel IOCTL client for \Device\AppleTypeC
 * ------------------------------------------------------------------------- */

static NTSTATUS DispExtCallTypeCIoctl(
    _In_ ULONG IoControlCode,
    _In_reads_bytes_opt_(InLen) PVOID InBuf,
    _In_ ULONG InLen,
    _Out_writes_bytes_opt_(OutLen) PVOID OutBuf,
    _In_ ULONG OutLen)
{
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attr;
    IO_STATUS_BLOCK Iosb;
    HANDLE Handle = NULL;
    NTSTATUS Status;

    RtlInitUnicodeString(&Name, APPLE_TYPEC_NT_DEVICE_NAME);
    InitializeObjectAttributes(&Attr, &Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

    Status = ZwCreateFile(
        &Handle,
        GENERIC_READ | GENERIC_WRITE,
        &Attr,
        &Iosb,
        NULL,
        FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        FILE_OPEN,
        FILE_SYNCHRONOUS_IO_NONALERT,
        NULL,
        0);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }

    RtlZeroMemory(&Iosb, sizeof(Iosb));
    Status = ZwDeviceIoControlFile(
        Handle,
        NULL,
        NULL,
        NULL,
        &Iosb,
        IoControlCode,
        InBuf,
        InLen,
        OutBuf,
        OutLen);

    ZwClose(Handle);
    return Status;
}

/* -------------------------------------------------------------------------
 * ASC / RTKit / AFK / iBoot callbacks (Opaque = PDISPEXT_HEAD)
 * ------------------------------------------------------------------------- */

static uint32_t DispExtAscCpuRead32(void *Opaque, uint32_t Offset)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    return READ_REGISTER_ULONG((volatile ULONG *)(Head->CoprocBase + Offset));
}

static void DispExtAscCpuWrite32(void *Opaque, uint32_t Offset, uint32_t Value)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    WRITE_REGISTER_ULONG((volatile ULONG *)(Head->CoprocBase + Offset), Value);
}

static uint32_t DispExtAscMboxRead32(void *Opaque, uint32_t Offset)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    uint32_t Val = READ_REGISTER_ULONG((volatile ULONG *)(Head->CoprocBase + Head->MboxOffset + Offset));
    if (!Head->FastPollMode &&
        Offset == NTASI_ASC_MBOX_I2A_CONTROL &&
        (Val & NTASI_ASC_MBOX_CONTROL_EMPTY) != 0u) {
        KeStallExecutionProcessor(5u);
    }
    return Val;
}

static uint64_t DispExtAscMboxRead64(void *Opaque, uint32_t Offset)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    return READ_REGISTER_ULONG64((volatile ULONG64 *)(Head->CoprocBase + Head->MboxOffset + Offset));
}

static void DispExtAscMboxWrite64(void *Opaque, uint32_t Offset, uint64_t Value)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)(Head->CoprocBase + Head->MboxOffset + Offset), Value);
}

static void DispExtAscMboxWritePair(void *Opaque, uint32_t Offset, uint64_t Lo, uint64_t Hi)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    PUCHAR Base = Head->CoprocBase + Head->MboxOffset + Offset;
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)Base, Lo);
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)(Base + 8u), Hi);
}

static void DispExtAscService(void *Opaque)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    if (Head != NULL && Head->FastPollMode) {
        YieldProcessor();
        return;
    }
    KeStallExecutionProcessor(10u);
}

static int DispExtRtkitAllocPages(
    void *Opaque, uint8_t Endpoint, size_t Size, size_t Alignment,
    struct asi_dcp_rtkit_page_allocation *Alloc)
{
    uint8_t *Va = NULL;
    uint64_t *Phys = NULL;
    size_t Pages = 0, Rounded = 0;
    UNREFERENCED_PARAMETER(Opaque);
    UNREFERENCED_PARAMETER(Endpoint);
    UNREFERENCED_PARAMETER(Alignment);

    if (DispExtAllocContigPages(Size, MmNonCached, &Va, &Phys, &Pages, &Rounded) != 0) {
        return -1;
    }
    Alloc->cpu_address = Va;
    Alloc->size = Rounded;
    Alloc->physical_pages = Phys;
    Alloc->page_count = Pages;
    Alloc->cookie = Phys;
    return 0;
}

static void DispExtRtkitReleasePages(
    void *Opaque, uint8_t Endpoint,
    struct asi_dcp_rtkit_page_allocation *Alloc)
{
    UNREFERENCED_PARAMETER(Opaque);
    UNREFERENCED_PARAMETER(Endpoint);
    DispExtFreeContigPages(Alloc->cpu_address, (uint64_t *)Alloc->cookie, Alloc->page_count);
    RtlZeroMemory(Alloc, sizeof(*Alloc));
}

static BOOLEAN DispExtIsPrintableAscii(uint8_t c)
{
    return (c >= 0x20u && c <= 0x7Eu);
}

static VOID DispExtAppendCrashSummary(
    _Inout_updates_(256) char *Summary,
    _Inout_ size_t *Pos,
    _In_reads_(Len) const uint8_t *Text,
    _In_ size_t Len)
{
    size_t i;
    if (*Pos >= 254u || Len == 0u) {
        return;
    }
    if (*Pos > 0u && *Pos < 252u) {
        Summary[(*Pos)++] = ' ';
        Summary[(*Pos)++] = '|';
        Summary[(*Pos)++] = ' ';
    }
    for (i = 0u; i < Len && *Pos < 255u; i++) {
        uint8_t c = Text[i];
        Summary[(*Pos)++] = DispExtIsPrintableAscii(c) ? (char)c : ' ';
    }
    Summary[*Pos] = '\0';
}

static VOID DispExtExtractCrashSummary(
    _In_reads_bytes_(Size) const uint8_t *Buf,
    _In_ size_t Size,
    _Out_writes_(256) char *OutSummary)
{
    size_t ScanLen = (Size < 16384u) ? Size : 16384u;
    size_t Pos = 0u;
    size_t i;
    BOOLEAN FoundTagged = FALSE;

    OutSummary[0] = '\0';

    /* Scan for RTKit crashlog Cstr (0x43737472) / Cver (0x43766572) sections first. */
    for (i = 0u; i + 16u <= ScanLen && Pos < 240u; ) {
        uint32_t Tag = (uint32_t)Buf[i] |
                       ((uint32_t)Buf[i + 1u] << 8) |
                       ((uint32_t)Buf[i + 2u] << 16) |
                       ((uint32_t)Buf[i + 3u] << 24);
        uint32_t SecLen = (uint32_t)Buf[i + 12u] |
                          ((uint32_t)Buf[i + 13u] << 8) |
                          ((uint32_t)Buf[i + 14u] << 16) |
                          ((uint32_t)Buf[i + 15u] << 24);
        if ((Tag == 0x43737472u || Tag == 0x43766572u) &&
            SecLen >= 16u && SecLen <= ScanLen - i) {
            const uint8_t *Payload = Buf + i + 16u;
            size_t PayLen = (size_t)SecLen - 16u;
            size_t TrimLen = 0u;
            while (TrimLen < PayLen && Payload[TrimLen] != 0u) {
                TrimLen++;
            }
            if (TrimLen > 0u) {
                DispExtAppendCrashSummary(OutSummary, &Pos, Payload, TrimLen);
                FoundTagged = TRUE;
            }
            i += (size_t)((SecLen + 3u) & ~3u);
            continue;
        }
        i += 4u;
    }

    if (FoundTagged) {
        return;
    }

    /* Fallback: extract contiguous printable ASCII runs >= 6 chars. */
    i = 0u;
    while (i < ScanLen && Pos < 240u) {
        size_t Start;
        while (i < ScanLen && !DispExtIsPrintableAscii(Buf[i])) {
            i++;
        }
        Start = i;
        while (i < ScanLen && DispExtIsPrintableAscii(Buf[i])) {
            i++;
        }
        if (i - Start >= 6u) {
            size_t RunLen = i - Start;
            if (RunLen > 96u) RunLen = 96u;
            DispExtAppendCrashSummary(OutSummary, &Pos, Buf + Start, RunLen);
        }
    }
}

static VOID DispExtFillIomfbInfoLocked(
    _In_ const DISPEXT_CONTEXT *Ctx,
    _In_opt_ const DISPEXT_HEAD *Head,
    _Out_ APPLE_DISPEXT_IOMFB_INFO *OutInfo);

static BOOLEAN DispExtWalkT6000DartRoot(
    _In_ const uint64_t *RootVa,
    _In_ uint64_t LowIova,
    _Out_ uint64_t *OutPagePa)
{
    uint32_t L1Idx = (uint32_t)((LowIova >> 25) & 0x7FFu);
    uint32_t L2Idx = (uint32_t)((LowIova >> 14) & 0x7FFu);
    uint64_t L1Entry, L2Pa = 0ULL, L2Entry, PagePa = 0ULL;
    PHYSICAL_ADDRESS Phys;
    const uint64_t *L2Va;

    if (RootVa == NULL || OutPagePa == NULL) {
        return FALSE;
    }
    L1Entry = RootVa[L1Idx];
    if (ntasi_dart_pte_decode(&ntasi_dart_params_t6000, L1Entry, &L2Pa) != NTASI_DART_OK ||
        L2Pa == 0ULL || (L2Pa & (NTASI_DART_PAGE_SIZE - 1u)) != 0ULL ||
        (L2Pa >> 42u) != 0ULL) {
        return FALSE;
    }
    Phys.QuadPart = (LONGLONG)L2Pa;
    L2Va = (const uint64_t *)MmMapIoSpaceEx(Phys, NTASI_DART_PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (L2Va == NULL) {
        return FALSE;
    }
    KeMemoryBarrier();
    L2Entry = L2Va[L2Idx];
    MmUnmapIoSpace((PVOID)L2Va, NTASI_DART_PAGE_SIZE);
    if (ntasi_dart_pte_decode(&ntasi_dart_params_t6000, L2Entry, &PagePa) != NTASI_DART_OK ||
        PagePa == 0ULL || (PagePa & (NTASI_DART_PAGE_SIZE - 1u)) != 0ULL ||
        (PagePa >> 42u) != 0ULL) {
        return FALSE;
    }
    *OutPagePa = PagePa;
    return TRUE;
}

static BOOLEAN DispExtTranslateT6000DartIova(
    _In_ PDISPEXT_HEAD Head,
    _In_ uint64_t Iova,
    _Out_ uint64_t *OutPa)
{
    uint64_t LowIova = Iova & UINT64_C(0xFFFFFFFFF);
    uint64_t PageOff = LowIova & (NTASI_DART_PAGE_SIZE - 1u);
    uint64_t PagePa = 0ULL;
    uint32_t TtbrIdx;

    if (OutPa == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL ||
        Head == NULL || !Head->DcpDart.Attached || !Head->DcpDartIsT6000 ||
        Head->DcpDart.RootVa == NULL) {
        return FALSE;
    }
    if (DispExtWalkT6000DartRoot((const uint64_t *)Head->DcpDart.RootVa, LowIova, &PagePa)) {
        *OutPa = PagePa + PageOff;
        return TRUE;
    }
    TtbrIdx = (uint32_t)((Iova >> 36) & 3u);
    if (TtbrIdx != 0u && Head->DcpDartBase != NULL &&
        Head->DcpDartSize >= (0x200u + (SIZE_T)(Head->DcpDartSid + 1u) * 0x10u)) {
        uint32_t Ttbr = READ_REGISTER_ULONG(
            (volatile ULONG *)(Head->DcpDartBase + 0x200u +
                               0x10u * Head->DcpDartSid + 4u * TtbrIdx));
        if ((Ttbr & 0x80000000u) != 0u) {
            uint64_t RootPa = (uint64_t)(Ttbr & 0x7FFFFFFFu) << 12u;
            if (RootPa != 0ULL && (RootPa & (NTASI_DART_PAGE_SIZE - 1u)) == 0ULL &&
                (RootPa >> 42u) == 0ULL) {
                PHYSICAL_ADDRESS Phys;
                const uint64_t *AltRoot;
                BOOLEAN Found;
                Phys.QuadPart = (LONGLONG)RootPa;
                AltRoot = (const uint64_t *)MmMapIoSpaceEx(
                    Phys, NTASI_DART_PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
                if (AltRoot != NULL) {
                    Found = DispExtWalkT6000DartRoot(AltRoot, LowIova, &PagePa);
                    MmUnmapIoSpace((PVOID)AltRoot, NTASI_DART_PAGE_SIZE);
                    if (Found) {
                        *OutPa = PagePa + PageOff;
                        return TRUE;
                    }
                }
            }
        }
    }
    return FALSE;
}

static VOID DispExtFormatHexU32(_In_ uint32_t Val, _Out_writes_(8) char *Out)
{
    static const char Hex[] = "0123456789ABCDEF";
    int i;
    for (i = 0; i < 8; i++) {
        Out[i] = Hex[(Val >> ((7 - i) * 4)) & 0xFu];
    }
}

static VOID DispExtReadT6000DartErr(
    _In_opt_ PUCHAR Base,
    _In_ SIZE_T Size,
    _In_ BOOLEAN IsT6000,
    _Out_ uint32_t *OutErr,
    _Out_ uint64_t *OutAddr)
{
    *OutErr = 0u;
    *OutAddr = 0ULL;
    if (Base == NULL || !IsT6000 || Size < 0x58u) {
        return;
    }
    *OutErr = READ_REGISTER_ULONG((volatile ULONG *)(Base + 0x40u));
    *OutAddr = (uint64_t)READ_REGISTER_ULONG((volatile ULONG *)(Base + 0x50u)) |
               ((uint64_t)READ_REGISTER_ULONG((volatile ULONG *)(Base + 0x54u)) << 32);
}

static VOID DispExtAppendDartErrTag(
    _Inout_updates_(256) char *Summary,
    _In_ const char *Label,
    _In_ uint32_t Err,
    _In_ uint64_t Addr)
{
    size_t Pos = 0u;
    char Buf[40];
    size_t n = 0u;
    size_t i;

    if (Err == 0u) {
        return;
    }
    while (Pos < 255u && Summary[Pos] != '\0') {
        Pos++;
    }
    for (i = 0u; Label[i] != '\0' && n < sizeof(Buf); i++) {
        Buf[n++] = Label[i];
    }
    if (n + 20u <= sizeof(Buf)) {
        Buf[n++] = '=';
        DispExtFormatHexU32(Err, Buf + n);
        n += 8u;
        Buf[n++] = '@';
        DispExtFormatHexU32((uint32_t)(Addr >> 32), Buf + n);
        n += 8u;
        DispExtFormatHexU32((uint32_t)Addr, Buf + n);
        n += 8u;
    }
    DispExtAppendCrashSummary(Summary, &Pos, (const uint8_t *)Buf, n);
}

static void DispExtRtkitCrashed(
    void *Opaque, const struct ntasi_rtkit_shared_buffer *Crashlog)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    PDISPEXT_CONTEXT Ctx = (Head != NULL) ? Head->Ctx : NULL;
    uint32_t DcpErr = 0u, DispErr = 0u;
    uint64_t DcpErrAddr = 0ULL, DispErrAddr = 0ULL;

    Head->State = APPLE_DISPEXT_STATE_ERROR;
    if (Ctx != NULL) {
        Ctx->CrashLog.CrashCount++;
        Ctx->CrashLog.LastSlotIndex = Head->SlotIndex;
        Ctx->CrashLog.LastSwapCount = Ctx->Status.SwapCount;
        Ctx->CrashLog.LastCrashIova = (Crashlog != NULL) ? Crashlog->device_address : 0ULL;
        Ctx->CrashLog.LastCrashSize = (Crashlog != NULL) ? (uint32_t)Crashlog->size : 0u;
        Ctx->CrashLog.DataLength = 0u;
        Ctx->CrashLog.Summary[0] = '\0';
        DispExtReadT6000DartErr(Head->DcpDartBase, Head->DcpDartSize, Head->DcpDartIsT6000, &DcpErr, &DcpErrAddr);
        DispExtReadT6000DartErr(Head->DispDartBase, Head->DispDartSize, Head->DispDartIsT6000, &DispErr, &DispErrAddr);
        Ctx->LastCrashDcpDartErr = DcpErr;
        Ctx->LastCrashDispDartErr = DispErr;
        if (Crashlog != NULL && Crashlog->cpu_address != NULL && Crashlog->size > 0u) {
            size_t CopyLen = (Crashlog->size <= APPLE_DISPEXT_MAX_CRASHLOG_BYTES)
                                 ? Crashlog->size
                                 : APPLE_DISPEXT_MAX_CRASHLOG_BYTES;
            KeMemoryBarrier();
            RtlCopyMemory(Ctx->CrashLog.Data, Crashlog->cpu_address, CopyLen);
            Ctx->CrashLog.DataLength = (uint32_t)CopyLen;
            DispExtExtractCrashSummary(
                (const uint8_t *)Crashlog->cpu_address,
                Crashlog->size,
                Ctx->CrashLog.Summary);
        } else if (Crashlog != NULL && Crashlog->cpu_address == NULL &&
                   Crashlog->device_address != 0ULL && Crashlog->size > 0u &&
                   KeGetCurrentIrql() == PASSIVE_LEVEL) {
            size_t ReadMax = (Crashlog->size < 16384u) ? Crashlog->size : 16384u;
            uint8_t *TmpBuf = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, ReadMax, DISPEXT_TAG);
            if (TmpBuf != NULL) {
                size_t Off = 0u;
                size_t ReadBytes = 0u;
                while (Off < ReadMax) {
                    uint64_t CurIova = Crashlog->device_address + Off;
                    uint64_t Pa = 0ULL;
                    uint64_t PageBasePa;
                    uint64_t PageOff;
                    size_t Chunk;
                    PHYSICAL_ADDRESS Phys;
                    PUCHAR Map;

                    if (!DispExtTranslateT6000DartIova(Head, CurIova, &Pa)) {
                        break;
                    }
                    PageOff = Pa & (NTASI_DART_PAGE_SIZE - 1u);
                    PageBasePa = Pa - PageOff;
                    Chunk = (size_t)(NTASI_DART_PAGE_SIZE - PageOff);
                    if (Chunk > ReadMax - Off) {
                        Chunk = ReadMax - Off;
                    }
                    Phys.QuadPart = (LONGLONG)PageBasePa;
                    Map = (PUCHAR)MmMapIoSpaceEx(Phys, NTASI_DART_PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
                    if (Map == NULL) {
                        break;
                    }
                    KeMemoryBarrier();
                    {
                        size_t j = 0u;
                        while (j + 4u <= Chunk && (((PageOff + j) & 3u) == 0u)) {
                            ULONG Word = READ_REGISTER_ULONG((volatile ULONG *)(Map + PageOff + j));
                            RtlCopyMemory(TmpBuf + Off + j, &Word, sizeof(Word));
                            j += 4u;
                        }
                        while (j < Chunk) {
                            TmpBuf[Off + j] = READ_REGISTER_UCHAR((volatile UCHAR *)(Map + PageOff + j));
                            j++;
                        }
                    }
                    MmUnmapIoSpace(Map, NTASI_DART_PAGE_SIZE);
                    Off += Chunk;
                    ReadBytes = Off;
                }
                if (ReadBytes > 0u) {
                    size_t CopyLen = (ReadBytes <= APPLE_DISPEXT_MAX_CRASHLOG_BYTES)
                                         ? ReadBytes
                                         : APPLE_DISPEXT_MAX_CRASHLOG_BYTES;
                    RtlCopyMemory(Ctx->CrashLog.Data, TmpBuf, CopyLen);
                    Ctx->CrashLog.DataLength = (uint32_t)CopyLen;
                    DispExtExtractCrashSummary(TmpBuf, ReadBytes, Ctx->CrashLog.Summary);
                }
                ExFreePoolWithTag(TmpBuf, DISPEXT_TAG);
            }
        }
        DispExtAppendDartErrTag(Ctx->CrashLog.Summary, "DcpErr", DcpErr, DcpErrAddr);
        DispExtAppendDartErrTag(Ctx->CrashLog.Summary, "DispErr", DispErr, DispErrAddr);
        if (Head->DcpepReady || Head->IomfbClientActive) {
            Ctx->IomfbDisabledAfterCrash = TRUE;
            Ctx->HasLastCrashIomfb = TRUE;
            DispExtFillIomfbInfoLocked(Ctx, Head, &Ctx->LastCrashIomfb);
        }
        Ctx->CrashRecoverAfterMs = DispExtNowMs() + 1500ULL;
        if (Ctx->ActiveHead == Head) {
            Ctx->Status.State = APPLE_DISPEXT_STATE_ERROR;
            Ctx->Status.LastError = -999;
        }
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                   "AppleDisplayExt: dcpext%u CRASHED (swap=%u, count=%u): %s\n",
                   Head->SlotIndex,
                   Ctx->CrashLog.LastSwapCount,
                   Ctx->CrashLog.CrashCount,
                   Ctx->CrashLog.Summary[0] ? Ctx->CrashLog.Summary : "(no crashlog text)");
    } else {
        KdPrintEx((DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                   "AppleDisplayExt: dcpext%u CRASHED!\n", Head->SlotIndex));
    }
}

static int DispExtAfkAllocPages(
    void *Opaque, size_t Size, size_t Alignment,
    struct asi_dcp_afk_page_allocation *Alloc)
{
    uint8_t *Va = NULL;
    uint64_t *Phys = NULL;
    size_t Pages = 0, Rounded = 0;
    UNREFERENCED_PARAMETER(Opaque);
    UNREFERENCED_PARAMETER(Alignment);

    if (DispExtAllocContigPages(Size, MmNonCached, &Va, &Phys, &Pages, &Rounded) != 0) {
        return -1;
    }
    Alloc->cpu_address = Va;
    Alloc->size = Rounded;
    Alloc->physical_pages = Phys;
    Alloc->page_count = Pages;
    Alloc->cookie = Phys;
    return 0;
}

static void DispExtAfkReleasePages(
    void *Opaque, struct asi_dcp_afk_page_allocation *Alloc)
{
    UNREFERENCED_PARAMETER(Opaque);
    DispExtFreeContigPages(Alloc->cpu_address, (uint64_t *)Alloc->cookie, Alloc->page_count);
    RtlZeroMemory(Alloc, sizeof(*Alloc));
}

static int DispExtAfkSend(void *Opaque, uint8_t Endpoint, uint64_t Payload)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    return ntasi_rtkit_runtime_send_application(&Head->Rtkit.rtkit, Endpoint, Payload);
}

static void DispExtMemoryBarrier(void *Opaque)
{
    UNREFERENCED_PARAMETER(Opaque);
    KeMemoryBarrier();
}

static int DispExtIbootAllocPages(
    void *Opaque, size_t Size, size_t Alignment,
    struct asi_dcp_iboot_page_allocation *Alloc)
{
    uint8_t *Va = NULL;
    uint64_t *Phys = NULL;
    size_t Pages = 0, Rounded = 0;
    UNREFERENCED_PARAMETER(Opaque);
    UNREFERENCED_PARAMETER(Alignment);

    if (DispExtAllocContigPages(Size, MmNonCached, &Va, &Phys, &Pages, &Rounded) != 0) {
        return -1;
    }
    Alloc->cpu_address = Va;
    Alloc->size = Rounded;
    Alloc->physical_pages = Phys;
    Alloc->page_count = Pages;
    Alloc->cookie = Phys;
    return 0;
}

static void DispExtIbootReleasePages(
    void *Opaque, struct asi_dcp_iboot_page_allocation *Alloc)
{
    UNREFERENCED_PARAMETER(Opaque);
    DispExtFreeContigPages(Alloc->cpu_address, (uint64_t *)Alloc->cookie, Alloc->page_count);
    RtlZeroMemory(Alloc, sizeof(*Alloc));
}

/* Forward declaration for pump */
static int DispExtPumpOnce(void *Opaque);

/* -------------------------------------------------------------------------
 * AFKV2 (Firmware 27.x) minimal wire codec (MIT)
 * ------------------------------------------------------------------------- */

#define DISPEXT_AFKV2_HDR_SIZE      24u
#define DISPEXT_AFKV2_CMD_SIZE      8u
#define DISPEXT_AFKV2_OOB_SIZE      24u
#define DISPEXT_AFKV2_CAT_REPORT    0u
#define DISPEXT_AFKV2_CAT_COMMAND   1u
#define DISPEXT_AFKV2_CAT_RESPONSE  2u
#define DISPEXT_AFKV2_TYPE_ANNOUNCE 0x11u
#define DISPEXT_AFKV2_TYPE_OPEN     0x12u
#define DISPEXT_AFKV2_TYPE_STD_SVC  0xc0u

typedef struct _DISPEXT_AFKV2_FRAME {
    uint8_t  Seq;
    uint16_t Iface;
    uint64_t Token;
    uint8_t  Type;
    uint8_t  Category;
    uint16_t Flags;
    const uint8_t *Payload;
    size_t   PayloadSize;
} DISPEXT_AFKV2_FRAME;

static uint16_t DispExtGet16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t DispExtGet32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint64_t DispExtGet64(const uint8_t *p) { return (uint64_t)DispExtGet32(p) | ((uint64_t)DispExtGet32(p + 4) << 32); }
static void DispExtPut16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void DispExtPut32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void DispExtPut64(uint8_t *p, uint64_t v) { DispExtPut32(p, (uint32_t)v); DispExtPut32(p + 4, (uint32_t)(v >> 32)); }

static BOOLEAN DispExtAfkV2DecodeFrame(const uint8_t *Buf, size_t Size, DISPEXT_AFKV2_FRAME *Out)
{
    uint32_t Len;
    if (Buf == NULL || Out == NULL || Size < DISPEXT_AFKV2_HDR_SIZE) return FALSE;
    Len = DispExtGet32(Buf + 4u);
    if (Len < 16u || Len > Size - 8u || Buf[17] > DISPEXT_AFKV2_CAT_RESPONSE) return FALSE;
    Out->Seq = Buf[0];
    Out->Iface = DispExtGet16(Buf + 2u);
    Out->Token = DispExtGet64(Buf + 8u);
    Out->Type = Buf[16];
    Out->Category = Buf[17];
    Out->Flags = DispExtGet16(Buf + 18u);
    Out->Payload = Buf + DISPEXT_AFKV2_HDR_SIZE;
    Out->PayloadSize = (size_t)(Len - 16u);
    return TRUE;
}

static size_t DispExtAfkV2EncodeFrame(
    uint8_t *Out, size_t Cap, uint8_t Seq, uint16_t Iface, uint64_t Token,
    uint8_t Type, uint8_t Category, uint16_t Flags,
    const void *Payload, size_t PayloadSize)
{
    if (Cap < DISPEXT_AFKV2_HDR_SIZE + PayloadSize) return 0;
    if (PayloadSize > 0 && Payload != NULL) {
        RtlMoveMemory(Out + DISPEXT_AFKV2_HDR_SIZE, Payload, PayloadSize);
    }
    RtlZeroMemory(Out, DISPEXT_AFKV2_HDR_SIZE);
    Out[0] = Seq;
    DispExtPut16(Out + 2u, Iface);
    DispExtPut32(Out + 4u, (uint32_t)(PayloadSize + 16u));
    DispExtPut64(Out + 8u, Token);
    Out[16] = Type;
    Out[17] = Category;
    DispExtPut16(Out + 18u, Flags);
    return DISPEXT_AFKV2_HDR_SIZE + PayloadSize;
}

static VOID DispExtAfkV2SendOpen(
    struct asi_dcp_afk_transport *Afk, uint16_t *SeqPtr, uint16_t Iface)
{
    uint8_t Buf[DISPEXT_AFKV2_HDR_SIZE];
    size_t Len = DispExtAfkV2EncodeFrame(
        Buf, sizeof(Buf), (uint8_t)((*SeqPtr)++), Iface, 0ULL,
        DISPEXT_AFKV2_TYPE_OPEN, DISPEXT_AFKV2_CAT_REPORT, 1u, NULL, 0u);
    if (Len > 0) {
        (void)asi_dcp_afk_transport_tx(Afk, 0u, 0u, Buf, (uint32_t)Len);
    }
}

/* Reject unsupported firmware->AP AFKv2 peer commands with kIOReturnUnsupported
 * so firmware service threads never deadlock waiting for a reply. */
static BOOLEAN DispExtAfkV2RejectCmd(
    struct asi_dcp_afk_transport *Afk,
    uint16_t *SeqPtr,
    const DISPEXT_AFKV2_FRAME *Frame)
{
    uint8_t RejPay[DISPEXT_AFKV2_CMD_SIZE + DISPEXT_AFKV2_OOB_SIZE];
    uint8_t RejBuf[DISPEXT_AFKV2_HDR_SIZE + sizeof(RejPay)];
    uint8_t Flags;
    uint8_t CmdId;
    size_t PayLen;
    size_t RejLen;

    if (Frame->Category != DISPEXT_AFKV2_CAT_COMMAND ||
        Frame->Iface == 0u ||
        Frame->Payload == NULL ||
        Frame->PayloadSize < DISPEXT_AFKV2_CMD_SIZE) {
        return FALSE;
    }
    Flags = Frame->Payload[0];
    CmdId = Frame->Payload[1];
    if ((Flags & ~1u) != 0u) {
        return FALSE;
    }
    if ((Flags & 1u) != 0u &&
        Frame->PayloadSize < DISPEXT_AFKV2_CMD_SIZE + DISPEXT_AFKV2_OOB_SIZE) {
        return FALSE;
    }
    RtlZeroMemory(RejPay, sizeof(RejPay));
    RejPay[0] = Flags;
    RejPay[1] = CmdId;
    DispExtPut32(RejPay + 4u, 0xE00002C7u); /* kIOReturnUnsupported */
    PayLen = DISPEXT_AFKV2_CMD_SIZE;
    if ((Flags & 1u) != 0u) {
        RtlCopyMemory(RejPay + 8u, Frame->Payload + 8u, 16u);
        PayLen += DISPEXT_AFKV2_OOB_SIZE;
    }
    RejLen = DispExtAfkV2EncodeFrame(
        RejBuf, sizeof(RejBuf), (uint8_t)((*SeqPtr)++), Frame->Iface,
        Frame->Token, Frame->Type, DISPEXT_AFKV2_CAT_RESPONSE, 0u,
        RejPay, PayLen);
    if (RejLen > 0u) {
        (void)asi_dcp_afk_transport_tx(Afk, 0u, 0u, RejBuf, (uint32_t)RejLen);
        return TRUE;
    }
    return FALSE;
}

/* -------------------------------------------------------------------------
 * EP 0x2a (dcpdptx-port-epic:0) AP callback handler + service call client
 * ------------------------------------------------------------------------- */

static VOID DispExtHandleDptxApCall(
    _Inout_ PDISPEXT_HEAD Head,
    _In_ uint32_t Channel,
    _In_ uint16_t SubSeq,
    _In_ BOOLEAN IsV2,
    _In_ uint64_t V2Token,
    _In_ uint8_t V2CmdId,
    _In_reads_bytes_(PayloadLen) const uint8_t *Payload,
    _In_ size_t PayloadLen)
{
    PDISPEXT_CONTEXT Ctx = Head->Ctx;
    uint32_t Unk0 = 0, Unk1 = 0, CallType = 0, CallLen = 0, CallMagic = 0;
    uint16_t Group = 0;
    const uint8_t *CallBody;
    size_t CallBodyLen;
    uint8_t ReplyBody[256];
    size_t ReplyBodyLen;
    uint8_t ReplyPayload[384];
    size_t ReplyPayloadLen = 0;
    uint8_t AckBuf[512];
    size_t AckLen = 0;
    uint32_t RateEnum = 0;
    uint32_t TraceArg0 = 0u;
    uint32_t TraceFlags = 0u;
    APPLE_TYPEC_DP_STATE_REQUEST StateReq;
    APPLE_TYPEC_DP_STATE_RESPONSE StateResp;
    APPLE_TYPEC_DP_RATE_REQUEST RateReq;
    APPLE_TYPEC_DP_DRIVE_REQUEST DriveReq;
    APPLE_TYPEC_DP_XBAR_REQUEST XbarReq;
    NTSTATUS St;

    if (IsV2) {
        if (PayloadLen < 64u) {
            return;
        }
        Group = DispExtGet16(Payload + 2u);
        CallType = DispExtGet32(Payload + 4u);
        CallLen = DispExtGet32(Payload + 8u);
        CallMagic = DispExtGet32(Payload + 12u);
        if (CallMagic != ASI_DCPDPTX_SVC_CALL_MAGIC) {
            return;
        }
        CallBody = Payload + 64u;
        CallBodyLen = PayloadLen - 64u;
    } else {
        if (PayloadLen < ASI_DCPDPTX_APCALL_HDR_SIZE) {
            return;
        }
        if (asi_dcpdptx_apcall_hdr_parse(Payload, &Unk0, &Unk1, &CallType, &CallLen, &CallMagic) != ASI_DCPDPTX_OK) {
            return;
        }
        CallBody = Payload + ASI_DCPDPTX_APCALL_HDR_SIZE;
        CallBodyLen = PayloadLen - ASI_DCPDPTX_APCALL_HDR_SIZE;
    }

    if (Ctx != NULL) {
        Ctx->Status.DptxApCallCount++;
    }
    if (CallLen > sizeof(ReplyBody)) {
        CallLen = sizeof(ReplyBody);
    }
    TraceArg0 = CallLen;

    /* Default: echo request body with retcode=0 */
    RtlZeroMemory(ReplyBody, sizeof(ReplyBody));
    ReplyBodyLen = (CallLen > 0) ? CallLen : CallBodyLen;
    if (ReplyBodyLen > sizeof(ReplyBody)) {
        ReplyBodyLen = sizeof(ReplyBody);
    }
    if (CallBodyLen > 0 && ReplyBodyLen > 0) {
        size_t CopyLen = (CallBodyLen < ReplyBodyLen) ? CallBodyLen : ReplyBodyLen;
        RtlCopyMemory(ReplyBody, CallBody, CopyLen);
    }
    if (ReplyBodyLen >= 4u) {
        RtlZeroMemory(ReplyBody, 4u);
    }

    KdPrintEx((DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
               "AppleDisplayExt: dcpext%u port%u DPTX AP call type=%u len=%u bodyLen=%Iu\n",
               Head->SlotIndex, Head->PortIndex, CallType, CallLen, CallBodyLen));

    /* Firmware 27 (AFKv2): bit 0 of Group flags variable-length payload on the same call table. */
    uint16_t EffGroup = IsV2 ? (uint16_t)(Group & ~1u) : Group;

    if (EffGroup == 0u) switch (CallType) {
    case ASI_DCPDPTX_APCALL_ACTIVATE:
        RtlZeroMemory(&StateReq, sizeof(StateReq));
        RtlZeroMemory(&StateResp, sizeof(StateResp));
        StateReq.PortIndex = Head->PortIndex;
        St = DispExtCallTypeCIoctl(
            IOCTL_APPLE_TYPEC_DP_GET_STATE,
            &StateReq, sizeof(StateReq),
            &StateResp, sizeof(StateResp));
        if (NT_SUCCESS(St)) {
            Head->MaxLanes = (StateResp.MaxLanes >= 2u && StateResp.MaxLanes <= 4u) ? StateResp.MaxLanes : 2u;
            Head->ActiveLanes = Head->MaxLanes;
            if (StateResp.LinkRateMbps != 0u) {
                Head->LinkRateMbps = StateResp.LinkRateMbps;
                Head->LinkRateEnum = DispExtMbpsToRateEnum(StateResp.LinkRateMbps);
            }
        }
        /* Bring up DPXBAR + AUX + AUSPLL only when not already initialized */
        if (!NT_SUCCESS(St) || StateResp.AuxOn == 0u || StateResp.LinkRateMbps == 0u) {
            RtlZeroMemory(&RateReq, sizeof(RateReq));
            RateReq.PortIndex = Head->PortIndex;
            RateReq.LinkRateMbps = (Head->LinkRateMbps != 0u) ? Head->LinkRateMbps : 5400u;
            RateReq.BringXbarUp = 1u;
            if (Ctx != NULL && Ctx->ActiveHead == Head) {
                Ctx->Status.LinkRateMbps = RateReq.LinkRateMbps;
                Ctx->Status.ActiveLanes  = Head->ActiveLanes ? Head->ActiveLanes : (Head->MaxLanes ? Head->MaxLanes : 2u);
            }
            (VOID)DispExtCallTypeCIoctl(IOCTL_APPLE_TYPEC_DP_SET_RATE, &RateReq, sizeof(RateReq), NULL, 0);
        } else {
            TraceFlags |= 1u;
            if (Ctx != NULL && Ctx->ActiveHead == Head) {
                Ctx->Status.LinkRateMbps = Head->LinkRateMbps;
                Ctx->Status.ActiveLanes  = Head->ActiveLanes ? Head->ActiveLanes : (Head->MaxLanes ? Head->MaxLanes : 2u);
            }
            if (StateResp.XbarLinkUp == 0u) {
                RtlZeroMemory(&XbarReq, sizeof(XbarReq));
                XbarReq.PortIndex = Head->PortIndex;
                XbarReq.Up = 1u;
                (VOID)DispExtCallTypeCIoctl(IOCTL_APPLE_TYPEC_DP_XBAR_LINK, &XbarReq, sizeof(XbarReq), NULL, 0);
            }
        }
        break;

    case ASI_DCPDPTX_APCALL_DEACTIVATE:
        RtlZeroMemory(&XbarReq, sizeof(XbarReq));
        XbarReq.PortIndex = Head->PortIndex;
        XbarReq.Up = 0u;
        (VOID)DispExtCallTypeCIoctl(IOCTL_APPLE_TYPEC_DP_XBAR_LINK, &XbarReq, sizeof(XbarReq), NULL, 0);
        break;

    case ASI_DCPDPTX_APCALL_GET_MAX_DRIVE_SETTINGS:
        if (IsV2 && ReplyBodyLen >= 28u) {
            /* Firmware 27: {retcode=0 at +0, type=0 at +16, max_voltage=3 at +20, max_pre=3 at +24} */
            uint32_t Zero = 0u, MaxLvl = 3u;
            RtlZeroMemory(ReplyBody, ReplyBodyLen);
            RtlCopyMemory(ReplyBody + 16u, &Zero, 4u);
            RtlCopyMemory(ReplyBody + 20u, &MaxLvl, 4u);
            RtlCopyMemory(ReplyBody + 24u, &MaxLvl, 4u);
        } else if (ReplyBodyLen >= ASI_DCPDPTX_APCALL_MAX_DRIVE_SETTINGS_SIZE) {
            asi_dcpdptx_apcall_max_drive_settings_pack(0u, 3u, 3u, ReplyBody);
        }
        break;

    case ASI_DCPDPTX_APCALL_SET_DRIVE_SETTINGS:
        /* Firmware 27 (AFKv2): count at +16, 12-byte {type, volt, pre} entries at +32; status=0 at +0.
         * AFKv1: leave the default echoed request with retcode=0. */
        if (IsV2 && CallBodyLen >= 32u) {
            uint32_t LaneCnt = 0;
            uint32_t i;
            RtlCopyMemory(&LaneCnt, CallBody + 16u, 4u);
            if (LaneCnt > 4u) LaneCnt = 4u;
            if (LaneCnt > 0u && CallBodyLen >= 32u + LaneCnt * 12u) {
                RtlZeroMemory(&DriveReq, sizeof(DriveReq));
                DriveReq.PortIndex = Head->PortIndex;
                DriveReq.LaneCount = LaneCnt;
                for (i = 0; i < LaneCnt; i++) {
                    uint32_t Volt = 0, Pre = 0;
                    RtlCopyMemory(&Volt, CallBody + 32u + i * 12u + 4u, 4u);
                    RtlCopyMemory(&Pre,  CallBody + 32u + i * 12u + 8u, 4u);
                    if (Volt > 3u) Volt = 3u;
                    if (Pre > 3u) Pre = 3u;
                    if (Volt + Pre > 3u) Pre = 3u - Volt;
                    Head->DriveVolt[i] = (uint8_t)Volt;
                    Head->DrivePre[i]  = (uint8_t)Pre;
                    DriveReq.Voltage[i] = (uint8_t)Volt;
                    DriveReq.PreEmph[i] = (uint8_t)Pre;
                }
                (VOID)DispExtCallTypeCIoctl(IOCTL_APPLE_TYPEC_DP_SET_DRIVE, &DriveReq, sizeof(DriveReq), NULL, 0);
            }
            if (ReplyBodyLen >= 32u + LaneCnt * 12u) {
                RtlZeroMemory(ReplyBody, ReplyBodyLen);
                RtlCopyMemory(ReplyBody + 16u, &LaneCnt, 4u);
                for (i = 0; i < LaneCnt; i++) {
                    uint32_t Type = 0u;
                    uint32_t Volt = Head->DriveVolt[i];
                    uint32_t Pre  = Head->DrivePre[i];
                    RtlCopyMemory(ReplyBody + 32u + i * 12u + 0u, &Type, 4u);
                    RtlCopyMemory(ReplyBody + 32u + i * 12u + 4u, &Volt, 4u);
                    RtlCopyMemory(ReplyBody + 32u + i * 12u + 8u, &Pre,  4u);
                }
            }
        }
        break;

    case ASI_DCPDPTX_APCALL_GET_DRIVE_SETTINGS:
        /* Firmware 27 (AFKv2): count at +0 (preserved!), status=0 at +16, 12-byte entries at +32.
         * AFKv1: leave the default echoed request with retcode=0. */
        if (IsV2 && ReplyBodyLen >= 32u) {
            uint32_t LaneCnt = Head->ActiveLanes ? Head->ActiveLanes : 2u;
            uint32_t i;
            if (CallBodyLen >= 4u) {
                RtlCopyMemory(&LaneCnt, CallBody + 0u, 4u);
            }
            if (LaneCnt > 4u) LaneCnt = 4u;
            RtlZeroMemory(ReplyBody, ReplyBodyLen);
            RtlCopyMemory(ReplyBody + 0u, &LaneCnt, 4u);
            for (i = 0; i < LaneCnt && (32u + (i + 1u) * 12u) <= ReplyBodyLen; i++) {
                uint32_t Type = 0u;
                uint32_t Volt = Head->DriveVolt[i];
                uint32_t Pre  = Head->DrivePre[i];
                RtlCopyMemory(ReplyBody + 32u + i * 12u + 0u, &Type, 4u);
                RtlCopyMemory(ReplyBody + 32u + i * 12u + 4u, &Volt, 4u);
                RtlCopyMemory(ReplyBody + 32u + i * 12u + 8u, &Pre,  4u);
            }
        }
        break;

    case ASI_DCPDPTX_APCALL_WILL_CHANGE_LINK_CONFIG:
        Head->InLinkConfigChange = TRUE;
        RtlZeroMemory(&XbarReq, sizeof(XbarReq));
        XbarReq.PortIndex = Head->PortIndex;
        XbarReq.Up = 0u;
        (VOID)DispExtCallTypeCIoctl(IOCTL_APPLE_TYPEC_DP_XBAR_LINK, &XbarReq, sizeof(XbarReq), NULL, 0);
        break;

    case ASI_DCPDPTX_APCALL_DID_CHANGE_LINK_CONFIG:
        Head->InLinkConfigChange = FALSE;
        Head->LinkCfgCalls++;
        DispExtSleepMs(10u);
        if (Head->LinkRateMbps != 0u) {
            RtlZeroMemory(&XbarReq, sizeof(XbarReq));
            XbarReq.PortIndex = Head->PortIndex;
            XbarReq.Up = 1u;
            (VOID)DispExtCallTypeCIoctl(IOCTL_APPLE_TYPEC_DP_XBAR_LINK, &XbarReq, sizeof(XbarReq), NULL, 0);
            DispExtSleepMs(100u);
        }
        break;

    case ASI_DCPDPTX_APCALL_GET_MAX_LINK_RATE:
        if (ReplyBodyLen >= ASI_DCPDPTX_APCALL_LINK_RATE_SIZE) {
            asi_dcpdptx_apcall_link_rate_pack(0u, ASI_DCPDPTX_LINK_RATE_HBR3, ReplyBody);
        }
        break;

    case ASI_DCPDPTX_APCALL_GET_LINK_RATE:
        if (ReplyBodyLen >= ASI_DCPDPTX_APCALL_LINK_RATE_SIZE) {
            asi_dcpdptx_apcall_link_rate_pack(0u, Head->LinkRateEnum, ReplyBody);
        }
        break;

    case ASI_DCPDPTX_APCALL_SET_LINK_RATE:
        if (CallBodyLen >= 17u) {
            uint32_t PrevMbps = Head->LinkRateMbps;
            uint32_t Mbps;
            RateEnum = (uint32_t)CallBody[16u];
            TraceArg0 = RateEnum;
            Mbps = DispExtRateEnumToMbps(RateEnum);
            if (RateEnum == 0u || Mbps != 0u) {
                Head->LinkRateEnum = RateEnum;
                Head->LinkRateMbps = Mbps;
                if (Ctx != NULL && Ctx->ActiveHead == Head) {
                    Ctx->Status.LinkRateMbps = Mbps;
                }
                if (Mbps != 0u && Mbps == PrevMbps &&
                    !(Head->InLinkConfigChange && Head->ActiveLanes == 0u &&
                      Head->State == APPLE_DISPEXT_STATE_STREAMING)) {
                    TraceFlags |= 1u;
                    if (!Head->InLinkConfigChange) {
                        RtlZeroMemory(&XbarReq, sizeof(XbarReq));
                        XbarReq.PortIndex = Head->PortIndex;
                        XbarReq.Up = 1u;
                        (VOID)DispExtCallTypeCIoctl(IOCTL_APPLE_TYPEC_DP_XBAR_LINK, &XbarReq, sizeof(XbarReq), NULL, 0);
                    }
                } else {
                    if (Mbps == 0u) {
                        RtlZeroMemory(&XbarReq, sizeof(XbarReq));
                        XbarReq.PortIndex = Head->PortIndex;
                        XbarReq.Up = 0u;
                        (VOID)DispExtCallTypeCIoctl(IOCTL_APPLE_TYPEC_DP_XBAR_LINK, &XbarReq, sizeof(XbarReq), NULL, 0);
                    }
                    RtlZeroMemory(&RateReq, sizeof(RateReq));
                    RateReq.PortIndex = Head->PortIndex;
                    RateReq.LinkRateMbps = Mbps;
                    RateReq.BringXbarUp = (Mbps != 0u && !Head->InLinkConfigChange) ? 1u : 0u;
                    (VOID)DispExtCallTypeCIoctl(IOCTL_APPLE_TYPEC_DP_SET_RATE, &RateReq, sizeof(RateReq), NULL, 0);
                }
            }
        }
        if (ReplyBodyLen >= ASI_DCPDPTX_APCALL_LINK_RATE_SIZE) {
            asi_dcpdptx_apcall_link_rate_pack(0u, Head->LinkRateEnum, ReplyBody);
        }
        break;

    case ASI_DCPDPTX_APCALL_GET_MAX_LANE_COUNT:
        if (ReplyBodyLen >= ASI_DCPDPTX_APCALL_LANE_COUNT_SIZE) {
            asi_dcpdptx_apcall_lane_count_pack(0u, (uint64_t)(Head->MaxLanes ? Head->MaxLanes : 2u), ReplyBody);
        }
        break;

    case ASI_DCPDPTX_APCALL_GET_ACTIVE_LANE_COUNT:
        if (ReplyBodyLen >= ASI_DCPDPTX_APCALL_LANE_COUNT_SIZE) {
            asi_dcpdptx_apcall_lane_count_pack(0u, (uint64_t)Head->ActiveLanes, ReplyBody);
        }
        break;

    case ASI_DCPDPTX_APCALL_SET_ACTIVE_LANE_COUNT:
        if (CallBodyLen >= 20u) {
            uint32_t LaneCnt = 0u;
            RtlCopyMemory(&LaneCnt, CallBody + 16u, 4u);
            TraceArg0 = LaneCnt;
            if (LaneCnt <= 4u && LaneCnt != 3u) {
                Head->ActiveLanes = LaneCnt;
                if (LaneCnt > 0u) {
                    Head->LinkCfgCalls++;
                }
                if (Ctx != NULL && Ctx->ActiveHead == Head) {
                    Ctx->Status.ActiveLanes = LaneCnt;
                }
            }
        }
        if (ReplyBodyLen >= ASI_DCPDPTX_APCALL_LANE_COUNT_SIZE) {
            asi_dcpdptx_apcall_lane_count_pack(0u, (uint64_t)Head->ActiveLanes, ReplyBody);
        }
        break;

    case ASI_DCPDPTX_APCALL_GET_SUPPORTS_DOWN_SPREAD:
    case ASI_DCPDPTX_APCALL_GET_DOWN_SPREAD:
    case 26u: /* GetVirtualDeviceMode: physical display path */
        if (ReplyBodyLen >= ASI_DCPDPTX_APCALL_SUPPORT_SIZE) {
            asi_dcpdptx_apcall_support_pack(0u, 0u, ReplyBody);
        }
        break;

    case ASI_DCPDPTX_APCALL_GET_SUPPORTS_LANE_MAPPING:
        if (ReplyBodyLen >= ASI_DCPDPTX_APCALL_SUPPORT_SIZE) {
            asi_dcpdptx_apcall_support_pack(0u, 0u, ReplyBody);
        }
        break;

    case ASI_DCPDPTX_APCALL_GET_SUPPORTS_HPD:
        if (ReplyBodyLen >= ASI_DCPDPTX_APCALL_SUPPORT_SIZE) {
            asi_dcpdptx_apcall_support_pack(0u, IsV2 ? 1u : 0u, ReplyBody);
        }
        break;

    case ASI_DCPDPTX_APCALL_SET_TILED_DISPLAY_HINTS:
        if (IsV2 && CallBodyLen == 160u && ReplyBodyLen >= 160u) {
            /* Firmware 27 160-byte hints record: preserve hints[0] at +0, clear completion status at +0x90. */
            RtlCopyMemory(ReplyBody, CallBody, 160u);
            RtlZeroMemory(ReplyBody + 0x90u, 4u);
            ReplyBodyLen = 160u;
        } else if (ReplyBodyLen >= ASI_DCPDPTX_APCALL_TILED_SIZE) {
            asi_dcpdptx_apcall_tiled_reply_pack(ASI_DCPDPTX_TILED_RETCODE_UNSUPPORTED, ReplyBody);
        }
        break;

    default:
        break;
    }

    if (Ctx != NULL) {
        ULONGLONG NowMs = DispExtNowMs();
        uint32_t DeltaMs = (Ctx->LastDptxTraceMs != 0ULL && NowMs >= Ctx->LastDptxTraceMs)
                               ? (uint32_t)(NowMs - Ctx->LastDptxTraceMs)
                               : 0u;
        uint32_t TraceArg1 = (CallBodyLen >= 20u) ? DispExtGet32(CallBody + 16u) : 0u;
        uint32_t TraceArg2 = (CallBodyLen >= 24u) ? DispExtGet32(CallBody + 20u) : 0u;
        uint32_t Slot = Ctx->DptxTrace.TotalCalls % APPLE_DISPEXT_MAX_DPTX_TRACE;
        APPLE_DISPEXT_DPTX_TRACE_ENTRY *Ent = &Ctx->DptxTrace.Entries[Slot];
        Ctx->LastDptxTraceMs = NowMs;
        Ent->Seq = Ctx->DptxTrace.TotalCalls + 1u;
        Ent->CallType = CallType;
        Ent->Arg0 = TraceArg0;
        Ent->Arg1 = TraceArg1;
        Ent->Arg2 = TraceArg2;
        Ent->Extra = (Head->LinkRateMbps & 0xFFFFu) |
                     ((Head->ActiveLanes & 0x1Fu) << 16) |
                     ((Ctx->Status.LastStep & 0x0Fu) << 21) |
                     (Head->InLinkConfigChange ? (1u << 25) : 0u) |
                     ((TraceFlags & 1u) << 26) |
                     ((Head->State & 0x1Fu) << 27);
        Ent->DeltaMs = DeltaMs;
        if (Ctx->DptxTrace.FirstCount < APPLE_DISPEXT_MAX_DPTX_TRACE) {
            Ctx->DptxTrace.FirstEntries[Ctx->DptxTrace.FirstCount++] = *Ent;
        }
        Ctx->DptxTrace.TotalCalls++;
        if (Ctx->DptxTrace.Count < APPLE_DISPEXT_MAX_DPTX_TRACE) {
            Ctx->DptxTrace.Count++;
        }
    }

    if (IsV2) {
        uint8_t CmdReply[DISPEXT_AFKV2_CMD_SIZE + 64u + sizeof(ReplyBody)];
        size_t OutBodyLen = (CallLen > 0 && CallLen <= sizeof(ReplyBody)) ? CallLen : ReplyBodyLen;
        RtlZeroMemory(CmdReply, DISPEXT_AFKV2_CMD_SIZE + 64u + OutBodyLen);
        CmdReply[0] = 0u;
        CmdReply[1] = V2CmdId;
        DispExtPut32(CmdReply + 4u, 0u);
        RtlCopyMemory(CmdReply + DISPEXT_AFKV2_CMD_SIZE, Payload, 64u);
        DispExtPut32(CmdReply + DISPEXT_AFKV2_CMD_SIZE + 8u, (uint32_t)OutBodyLen);
        if (ReplyBodyLen > 0) {
            size_t CopyLen = (ReplyBodyLen < OutBodyLen) ? ReplyBodyLen : OutBodyLen;
            RtlCopyMemory(CmdReply + DISPEXT_AFKV2_CMD_SIZE + 64u, ReplyBody, CopyLen);
        }
        AckLen = DispExtAfkV2EncodeFrame(
            AckBuf, sizeof(AckBuf), (uint8_t)(Head->DptxSeq++), (uint16_t)Channel,
            V2Token, DISPEXT_AFKV2_TYPE_STD_SVC, DISPEXT_AFKV2_CAT_RESPONSE, 0u,
            CmdReply, DISPEXT_AFKV2_CMD_SIZE + 64u + OutBodyLen);
        if (AckLen > 0) {
            (void)asi_dcp_afk_transport_tx(&Head->AfkDptx, 0u, 0u, AckBuf, (uint32_t)AckLen);
        }
        return;
    }

    if (asi_dcpdptx_apcall_reply_payload_pack(
            Payload, ReplyBody, ReplyBodyLen,
            ReplyPayload, sizeof(ReplyPayload), &ReplyPayloadLen) != ASI_DCPDPTX_OK) {
        return;
    }

    if (asi_dcpdptx_notify_ack_pack(
            Head->DptxSeq++, SubSeq, ReplyPayload, ReplyPayloadLen,
            AckBuf, sizeof(AckBuf), &AckLen) != ASI_DCPDPTX_OK) {
        return;
    }

    (void)asi_dcp_afk_transport_tx(
        &Head->AfkDptx, Channel, NTASI_EPIC_TYPE_NOTIFY_ACK, AckBuf, (uint32_t)AckLen);
}

static VOID DispExtDrainSystemRx(_Inout_ PDISPEXT_HEAD Head)
{
    struct ntasi_afk_runtime_entry Entry;

    while (asi_dcp_afk_transport_rx_peek(&Head->AfkSystem, &Entry) == NTASI_AFK_RUNTIME_DATA_READY) {
        DISPEXT_AFKV2_FRAME Frame;
        Head->SysRxCount++;
        if (Entry.channel == 0u && Entry.type == 0u &&
            DispExtAfkV2DecodeFrame(Entry.payload, Entry.size, &Frame)) {
            if (Frame.Category == DISPEXT_AFKV2_CAT_REPORT &&
                Frame.Type == DISPEXT_AFKV2_TYPE_ANNOUNCE &&
                Frame.Iface != 0u) {
                DispExtAfkV2SendOpen(&Head->AfkSystem, &Head->SysSeq, Frame.Iface);
            } else if (Frame.Category == DISPEXT_AFKV2_CAT_COMMAND) {
                (VOID)DispExtAfkV2RejectCmd(&Head->AfkSystem, &Head->SysSeq, &Frame);
            }
        }
        (void)asi_dcp_afk_transport_rx_ack(&Head->AfkSystem);
    }
}

static VOID DispExtDrainDptxCtrlRx(_Inout_ PDISPEXT_HEAD Head)
{
    struct ntasi_afk_runtime_entry Entry;

    while (asi_dcp_afk_transport_rx_peek(&Head->AfkDptxCtrl, &Entry) == NTASI_AFK_RUNTIME_DATA_READY) {
        DISPEXT_AFKV2_FRAME Frame;
        Head->CtrlRxCount++;
        if (DispExtAfkV2DecodeFrame(Entry.payload, Entry.size, &Frame)) {
            if (Head->FirstCtrlHdr == 0u) {
                Head->FirstCtrlHdr =
                    ((uint64_t)Frame.Iface << 48) |
                    ((uint64_t)Frame.Type << 40) |
                    ((uint64_t)Frame.Category << 32) |
                    (uint32_t)Frame.PayloadSize;
            }
            if (Frame.Category == DISPEXT_AFKV2_CAT_REPORT &&
                Frame.Type == DISPEXT_AFKV2_TYPE_ANNOUNCE &&
                Frame.Iface != 0u) {
                DispExtAfkV2SendOpen(&Head->AfkDptxCtrl, &Head->CtrlSeq, Frame.Iface);
            } else if (Frame.Category == DISPEXT_AFKV2_CAT_COMMAND) {
                (VOID)DispExtAfkV2RejectCmd(&Head->AfkDptxCtrl, &Head->CtrlSeq, &Frame);
            }
        }
        (void)asi_dcp_afk_transport_rx_ack(&Head->AfkDptxCtrl);
    }
}

static VOID DispExtDrainAuxRx(_Inout_ PDISPEXT_HEAD Head, _In_ uint32_t Index)
{
    struct ntasi_afk_runtime_entry Entry;

    if (Index >= Head->AuxAfkCount || !Head->AuxAfk[Index].Active) {
        return;
    }
    while (asi_dcp_afk_transport_rx_peek(&Head->AuxAfk[Index].Afk, &Entry) == NTASI_AFK_RUNTIME_DATA_READY) {
        DISPEXT_AFKV2_FRAME Frame;
        Head->AuxAfk[Index].RxCount++;
        if (Entry.channel == 0u && Entry.type == 0u &&
            DispExtAfkV2DecodeFrame(Entry.payload, Entry.size, &Frame)) {
            if (Frame.Category == DISPEXT_AFKV2_CAT_REPORT &&
                Frame.Type == DISPEXT_AFKV2_TYPE_ANNOUNCE &&
                Frame.Iface != 0u) {
                DispExtAfkV2SendOpen(&Head->AuxAfk[Index].Afk, &Head->AuxAfk[Index].Seq, Frame.Iface);
            } else if (Frame.Category == DISPEXT_AFKV2_CAT_COMMAND) {
                (VOID)DispExtAfkV2RejectCmd(&Head->AuxAfk[Index].Afk, &Head->AuxAfk[Index].Seq, &Frame);
            }
        } else if (Head->AuxAfk[Index].Endpoint == DISPEXT_EP_DPAVSERV &&
                   Entry.size >= NTASI_EPIC_HDR_SIZE + NTASI_EPIC_SUB_HDR_SIZE) {
            const struct ntasi_epic_sub_hdr *Sub =
                (const struct ntasi_epic_sub_hdr *)(Entry.payload + NTASI_EPIC_HDR_SIZE);
            const uint8_t *Body = Entry.payload + NTASI_EPIC_HDR_SIZE + NTASI_EPIC_SUB_HDR_SIZE;
            size_t BodyLen = Entry.size - (NTASI_EPIC_HDR_SIZE + NTASI_EPIC_SUB_HDR_SIZE);

            if ((Entry.type == NTASI_EPIC_TYPE_NOTIFY ||
                 Entry.type == NTASI_EPIC_TYPE_REPLY) &&
                Sub->category == NTASI_EPIC_CAT_REPORT &&
                Sub->type == ASI_DCP_EPIC_SUBTYPE_ANNOUNCE) {
                struct asi_dcp_service_announcement Ann;
                int ParseRc = asi_dcp_service_announcement_parse(Entry.payload, Entry.size, &Ann);
                if (ParseRc == ASI_DCP_SERVICE_OK &&
                    Ann.unit == 0 &&
                    strcmp(Ann.name, "dcpav-service-epic") == 0) {
                    Head->DpavAnnounced = TRUE;
                    Head->DpavWireV2 = FALSE;
                    Head->DpavChannel = Entry.channel;
                }
            } else if (Entry.type == NTASI_EPIC_TYPE_NOTIFY &&
                       Sub->category == NTASI_EPIC_CAT_REPORT &&
                       Sub->type == DISPEXT_EPIC_SUBTYPE_TEARDOWN) {
                if (Head->DpavAnnounced && Entry.channel == Head->DpavChannel) {
                    Head->DpavAnnounced = FALSE;
                }
            } else if ((Entry.type == NTASI_EPIC_TYPE_REPLY ||
                        Entry.type == NTASI_EPIC_TYPE_NOTIFY) &&
                       Sub->category == NTASI_EPIC_CAT_REPLY &&
                       BodyLen >= NTASI_EPIC_CMD_SIZE &&
                       Head->DpavAnnounced &&
                       Entry.channel == Head->DpavChannel) {
                struct ntasi_epic_cmd Cmd;
                RtlCopyMemory(&Cmd, Body, sizeof(Cmd));
                Head->DpavReplyRetcode = Cmd.retcode;
                Head->DpavReplyLen = Cmd.rxlen;
                KeMemoryBarrier();
                Head->DpavReplyReceived = TRUE;
            }
        } else if (Head->AuxAfk[Index].Endpoint == DISPEXT_EP_AV &&
                   Entry.size >= NTASI_EPIC_HDR_SIZE + NTASI_EPIC_SUB_HDR_SIZE) {
            const struct ntasi_epic_sub_hdr *Sub =
                (const struct ntasi_epic_sub_hdr *)(Entry.payload + NTASI_EPIC_HDR_SIZE);
            const uint8_t *Body = Entry.payload + NTASI_EPIC_HDR_SIZE + NTASI_EPIC_SUB_HDR_SIZE;
            size_t BodyLen = Entry.size - (NTASI_EPIC_HDR_SIZE + NTASI_EPIC_SUB_HDR_SIZE);

            Head->AvAudioRxCount++;
            if ((Entry.type == NTASI_EPIC_TYPE_NOTIFY ||
                 Entry.type == NTASI_EPIC_TYPE_REPLY) &&
                Sub->category == NTASI_EPIC_CAT_REPORT &&
                Sub->type == ASI_DCP_EPIC_SUBTYPE_ANNOUNCE) {
                struct asi_dcp_service_announcement Ann;
                int ParseRc = asi_dcp_service_announcement_parse(Entry.payload, Entry.size, &Ann);
                if (ParseRc == ASI_DCP_SERVICE_OK) {
                    size_t nLen = strlen(Ann.name);
                    size_t cLen = strlen(Ann.provider_class);
                    if (nLen >= sizeof(Head->AvAudioServiceName)) nLen = sizeof(Head->AvAudioServiceName) - 1u;
                    if (cLen >= sizeof(Head->AvAudioProviderClass)) cLen = sizeof(Head->AvAudioProviderClass) - 1u;
                    if (!Head->AvAudioAnnounced ||
                        strcmp(Ann.provider_class, "DCPAVAudioInterface") == 0 ||
                        strcmp(Ann.name, "DCPAVAudioInterface") == 0 ||
                        strcmp(Ann.name, "dcpav-audio-interface-epic") == 0) {
                        RtlZeroMemory(Head->AvAudioServiceName, sizeof(Head->AvAudioServiceName));
                        RtlZeroMemory(Head->AvAudioProviderClass, sizeof(Head->AvAudioProviderClass));
                        if (nLen > 0u) RtlCopyMemory(Head->AvAudioServiceName, Ann.name, nLen);
                        if (cLen > 0u) RtlCopyMemory(Head->AvAudioProviderClass, Ann.provider_class, cLen);
                    }
                    if (strcmp(Ann.provider_class, "DCPAVAudioInterface") == 0 ||
                        strcmp(Ann.name, "DCPAVAudioInterface") == 0 ||
                        strcmp(Ann.name, "dcpav-audio-interface-epic") == 0) {
                        Head->AvAudioAnnounced = TRUE;
                        Head->AvAudioWireV2 = FALSE;
                        Head->AvAudioOpen = FALSE;
                        Head->AvAudioLinkStarted = FALSE;
                        Head->AvAudioChannel = Entry.channel;
                        Head->AvAudioConnectionCookie++;
                    }
                }
            } else if (Entry.type == NTASI_EPIC_TYPE_NOTIFY &&
                       Sub->category == NTASI_EPIC_CAT_REPORT &&
                       Sub->type == DISPEXT_EPIC_SUBTYPE_TEARDOWN) {
                if (Head->AvAudioAnnounced && Entry.channel == Head->AvAudioChannel) {
                    Head->AvAudioAnnounced = FALSE;
                    Head->AvAudioOpen = FALSE;
                    Head->AvAudioLinkStarted = FALSE;
                    Head->AvAudioModeCount = 0u;
                    Head->AvAudioElementsBytes = 0u;
                }
            } else if ((Entry.type == NTASI_EPIC_TYPE_REPLY ||
                        Entry.type == NTASI_EPIC_TYPE_NOTIFY) &&
                       Sub->category == NTASI_EPIC_CAT_REPLY &&
                       BodyLen >= NTASI_EPIC_CMD_SIZE &&
                       (Head->AvAudioAnnounced || Head->AvAudioClosing) &&
                       Entry.channel == Head->AvAudioChannel) {
                struct ntasi_epic_cmd Cmd;
                RtlCopyMemory(&Cmd, Body, sizeof(Cmd));
                Head->AvAudioReplyRetcode = Cmd.retcode;
                Head->AvAudioReplyLen = Cmd.rxlen;
                KeMemoryBarrier();
                Head->AvAudioReplyReceived = TRUE;
            }
        }
        (void)asi_dcp_afk_transport_rx_ack(&Head->AuxAfk[Index].Afk);
    }
}

static VOID DispExtDrainAllAuxRx(_Inout_ PDISPEXT_HEAD Head)
{
    uint32_t k;
    for (k = 0u; k < Head->AuxAfkCount; k++) {
        if (Head->AuxAfk[k].Active) {
            DispExtDrainAuxRx(Head, k);
        }
    }
}

static VOID DispExtDrainDptxRx(_Inout_ PDISPEXT_HEAD Head)
{
    struct ntasi_afk_runtime_entry Entry;

    while (asi_dcp_afk_transport_rx_peek(&Head->AfkDptx, &Entry) == NTASI_AFK_RUNTIME_DATA_READY) {
        DISPEXT_AFKV2_FRAME Frame;
        Head->DptxRxCount++;
        if (Entry.channel == 0u && Entry.type == 0u &&
            DispExtAfkV2DecodeFrame(Entry.payload, Entry.size, &Frame)) {
            if (Head->FirstDptxHdr == 0u) {
                Head->FirstDptxHdr =
                    ((uint64_t)Frame.Iface << 48) |
                    ((uint64_t)Frame.Type << 40) |
                    ((uint64_t)Frame.Category << 32) |
                    (uint32_t)Frame.PayloadSize;
            }
            if (Frame.Category == DISPEXT_AFKV2_CAT_REPORT &&
                Frame.Type == DISPEXT_AFKV2_TYPE_ANNOUNCE &&
                Frame.Iface != 0u) {
                /* Open every announced DPTX port interface on firmware 27.x */
                DispExtAfkV2SendOpen(&Head->AfkDptx, &Head->DptxSeq, Frame.Iface);
                if (!Head->DptxAnnounced) {
                    Head->DptxAnnounced = TRUE;
                    Head->DptxWireV2 = TRUE;
                    Head->DptxChannel = Frame.Iface;
                    if (Frame.PayloadSize >= 8u && Head->Ctx != NULL && Head->Ctx->ActiveHead == Head) {
                        uint64_t Tag = 0;
                        RtlCopyMemory(&Tag, Frame.Payload, sizeof(Tag));
                        Head->Ctx->Status.FbIova[1] = Tag;
                    }
                }
            } else if (Frame.Category == DISPEXT_AFKV2_CAT_COMMAND &&
                       Frame.Type == DISPEXT_AFKV2_TYPE_STD_SVC &&
                       Frame.PayloadSize > DISPEXT_AFKV2_CMD_SIZE &&
                       (Frame.Payload[0] & 1u) == 0u) {
                uint8_t CmdId = Frame.Payload[1];
                DispExtHandleDptxApCall(
                    Head, Frame.Iface, Frame.Seq, TRUE, Frame.Token, CmdId,
                    Frame.Payload + DISPEXT_AFKV2_CMD_SIZE,
                    Frame.PayloadSize - DISPEXT_AFKV2_CMD_SIZE);
            } else if (Frame.Category == DISPEXT_AFKV2_CAT_COMMAND) {
                (VOID)DispExtAfkV2RejectCmd(&Head->AfkDptx, &Head->DptxSeq, &Frame);
            } else if (Frame.Category == DISPEXT_AFKV2_CAT_RESPONSE &&
                       Frame.Type == DISPEXT_AFKV2_TYPE_STD_SVC &&
                       Frame.PayloadSize >= DISPEXT_AFKV2_CMD_SIZE) {
                uint8_t Oob = Frame.Payload[0] & 1u;
                uint32_t Ret = DispExtGet32(Frame.Payload + 4u);
                uint32_t RxSz = 0;
                if (Oob && Frame.PayloadSize >= DISPEXT_AFKV2_CMD_SIZE + DISPEXT_AFKV2_OOB_SIZE) {
                    RxSz = DispExtGet32(Frame.Payload + 24u);
                }
                Head->DptxReplyRetcode = Ret;
                Head->DptxReplyLen = (RxSz < sizeof(Head->DptxReplyData)) ? RxSz : (uint32_t)sizeof(Head->DptxReplyData);
                KeMemoryBarrier();
                if (Head->DptxReplyLen > 0 && Head->DptxRxBuf.CpuVa != NULL) {
                    RtlCopyMemory(Head->DptxReplyData, Head->DptxRxBuf.CpuVa, Head->DptxReplyLen);
                }
                Head->DptxReplyReceived = TRUE;
            }
        } else if (Entry.size >= NTASI_EPIC_HDR_SIZE + NTASI_EPIC_SUB_HDR_SIZE) {
            const struct ntasi_epic_sub_hdr *Sub =
                (const struct ntasi_epic_sub_hdr *)(Entry.payload + NTASI_EPIC_HDR_SIZE);
            const uint8_t *Body = Entry.payload + NTASI_EPIC_HDR_SIZE + NTASI_EPIC_SUB_HDR_SIZE;
            size_t BodyLen = Entry.size - (NTASI_EPIC_HDR_SIZE + NTASI_EPIC_SUB_HDR_SIZE);

            if ((Entry.type == NTASI_EPIC_TYPE_NOTIFY ||
                 Entry.type == NTASI_EPIC_TYPE_REPLY) &&
                Sub->category == NTASI_EPIC_CAT_REPORT &&
                Sub->type == ASI_DCP_EPIC_SUBTYPE_ANNOUNCE) {
                struct asi_dcp_service_announcement Ann;
                int ParseRc = asi_dcp_service_announcement_parse(Entry.payload, Entry.size, &Ann);
                if (Head->FirstDptxHdr == 0u) {
                    Head->FirstDptxHdr =
                        ((uint64_t)(Entry.channel & 0xFFu) << 56) |
                        ((uint64_t)(Entry.type & 0xFFu) << 48) |
                        ((uint64_t)(Sub->category & 0xFFu) << 40) |
                        ((uint64_t)(Sub->type & 0xFFFFu) << 24) |
                        ((uint64_t)(Sub->version & 0xFFu) << 16) |
                        ((uint64_t)(uint8_t)(ParseRc < 0 ? -ParseRc : 0) << 8) |
                        (uint64_t)(Entry.size & 0xFFu);
                }
                if (ParseRc == ASI_DCP_SERVICE_OK) {
                    if (Head->Ctx != NULL && Head->Ctx->ActiveHead == Head) {
                        uint64_t Tag = 0;
                        RtlCopyMemory(&Tag, Ann.name, sizeof(Tag));
                        Head->Ctx->Status.FbIova[1] = Tag;
                    }
                    if (!Head->DptxAnnounced && Ann.unit == 0 &&
                        ((strcmp(Ann.name, "dcpdptx-port-epic") == 0 &&
                          strcmp(Ann.provider_class, "AppleDCPDPTXRemotePort") == 0) ||
                         strcmp(Ann.provider_class, "AppleDCPDPTXRemotePort") == 0)) {
                        Head->DptxAnnounced = TRUE;
                        Head->DptxWireV2 = FALSE;
                        Head->DptxChannel = Entry.channel;
                    }
                }
            } else if (Entry.type == NTASI_EPIC_TYPE_NOTIFY &&
                       Sub->category == NTASI_EPIC_CAT_NOTIFY &&
                       Sub->type == ASI_DCPDPTX_EPIC_SUBTYPE_STD_SERVICE) {
                DispExtHandleDptxApCall(Head, Entry.channel, Sub->seq, FALSE, 0ULL, 0u, Body, BodyLen);
            } else if ((Entry.type == NTASI_EPIC_TYPE_REPLY ||
                        Entry.type == NTASI_EPIC_TYPE_NOTIFY) &&
                       Sub->category == NTASI_EPIC_CAT_REPLY &&
                       BodyLen >= NTASI_EPIC_CMD_SIZE) {
                struct ntasi_epic_cmd Cmd;
                RtlCopyMemory(&Cmd, Body, sizeof(Cmd));
                Head->DptxReplyRetcode = Cmd.retcode;
                Head->DptxReplyLen = (Cmd.rxlen < sizeof(Head->DptxReplyData)) ? Cmd.rxlen : (uint32_t)sizeof(Head->DptxReplyData);
                KeMemoryBarrier();
                if (Head->DptxReplyLen > 0 && Head->DptxRxBuf.CpuVa != NULL) {
                    RtlCopyMemory(Head->DptxReplyData, Head->DptxRxBuf.CpuVa, Head->DptxReplyLen);
                }
                Head->DptxReplyReceived = TRUE;
            } else if (Head->FirstDptxHdr == 0u) {
                Head->FirstDptxHdr =
                    ((uint64_t)(Entry.channel & 0xFFu) << 56) |
                    ((uint64_t)(Entry.type & 0xFFu) << 48) |
                    ((uint64_t)(Sub->category & 0xFFu) << 40) |
                    ((uint64_t)(Sub->type & 0xFFFFu) << 24) |
                    ((uint64_t)(Sub->version & 0xFFu) << 16) |
                    (uint64_t)(Entry.size & 0xFFu);
            }
        }
        (void)asi_dcp_afk_transport_rx_ack(&Head->AfkDptx);
    }
}

static VOID DispExtDrainIbootRx(_Inout_ PDISPEXT_HEAD Head)
{
    struct ntasi_afk_runtime_entry Entry;

    while (asi_dcp_afk_transport_rx_peek(&Head->AfkIboot, &Entry) == NTASI_AFK_RUNTIME_DATA_READY) {
        DISPEXT_AFKV2_FRAME Frame;
        if (Entry.channel == 0u && Entry.type == 0u &&
            DispExtAfkV2DecodeFrame(Entry.payload, Entry.size, &Frame)) {
            if (Frame.Category == DISPEXT_AFKV2_CAT_REPORT &&
                Frame.Type == DISPEXT_AFKV2_TYPE_ANNOUNCE &&
                Frame.Iface != 0u) {
                DispExtAfkV2SendOpen(&Head->AfkIboot, &Head->IbootSeq, Frame.Iface);
                if (!Head->IbootAnnounced) {
                    Head->IbootAnnounced = TRUE;
                    Head->IbootWireV2 = TRUE;
                    Head->IbootChannel = Frame.Iface;
                }
            } else if (Frame.Category == DISPEXT_AFKV2_CAT_COMMAND) {
                (VOID)DispExtAfkV2RejectCmd(&Head->AfkIboot, &Head->IbootSeq, &Frame);
            } else if (Frame.Category == DISPEXT_AFKV2_CAT_RESPONSE &&
                       Frame.Type == DISPEXT_AFKV2_TYPE_STD_SVC &&
                       Frame.PayloadSize >= DISPEXT_AFKV2_CMD_SIZE) {
                uint8_t Oob = Frame.Payload[0] & 1u;
                uint32_t Ret = DispExtGet32(Frame.Payload + 4u);
                uint32_t RxSz = 0;
                if (Oob && Frame.PayloadSize >= DISPEXT_AFKV2_CMD_SIZE + DISPEXT_AFKV2_OOB_SIZE) {
                    RxSz = DispExtGet32(Frame.Payload + 24u);
                }
                Head->IbootReplyRetcode = Ret;
                Head->IbootReplyLen = RxSz;
                Head->IbootReplyReceived = TRUE;
            }
            (void)asi_dcp_afk_transport_rx_ack(&Head->AfkIboot);
        } else {
            /* Legacy AFKv1 EPIC frame: leave queued for asi_dcp_iboot_runtime */
            break;
        }
    }
}

static VOID DispExtDrainAllRx(_Inout_ PDISPEXT_HEAD Head)
{
    DispExtDrainSystemRx(Head);
    DispExtDrainIbootRx(Head);
    DispExtDrainDptxCtrlRx(Head);
    DispExtDrainDptxRx(Head);
    DispExtDrainAllAuxRx(Head);
}

static VOID DispExtRouteOtherAppMsg(_Inout_ PDISPEXT_HEAD Head, _In_ const struct ntasi_asc_message *Msg)
{
    if (Msg->endpoint == DISPEXT_EP_SYSTEM) {
        (void)asi_dcp_afk_transport_handle(&Head->AfkSystem, Msg->payload);
        DispExtDrainSystemRx(Head);
    } else if (Msg->endpoint == DISPEXT_EP_IBOOT) {
        (void)asi_dcp_afk_transport_handle(&Head->AfkIboot, Msg->payload);
        DispExtDrainIbootRx(Head);
    } else if (Msg->endpoint == DISPEXT_EP_DPTX_CTRL) {
        (void)asi_dcp_afk_transport_handle(&Head->AfkDptxCtrl, Msg->payload);
        DispExtDrainDptxCtrlRx(Head);
    } else if (Msg->endpoint == DISPEXT_EP_DPTX) {
        (void)asi_dcp_afk_transport_handle(&Head->AfkDptx, Msg->payload);
        DispExtDrainDptxRx(Head);
    } else {
        uint32_t k;
        for (k = 0u; k < Head->AuxAfkCount; k++) {
            if (Head->AuxAfk[k].Active && Head->AuxAfk[k].Endpoint == Msg->endpoint) {
                (void)asi_dcp_afk_transport_handle(&Head->AuxAfk[k].Afk, Msg->payload);
                DispExtDrainAuxRx(Head, k);
                break;
            }
        }
    }
}

static int DispExtPumpOnce(void *Opaque)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    struct ntasi_asc_message Msg;
    int rc;

    RtlZeroMemory(&Msg, sizeof(Msg));
    rc = asi_dcp_rtkit_transport_service(&Head->Rtkit, &Msg);
    if (rc == NTASI_RTKIT_RUNTIME_APP_MESSAGE) {
        Head->EmptyPollCount = 0u;
        if (Msg.endpoint == ASI_DCPEP_ENDPOINT) {
            if (Head->DcpepReady &&
                Head->Dcpep.call_pending == 0u &&
                asi_dcp_dcpep_runtime_outstanding(&Head->Dcpep) == 0u) {
                (void)asi_dcp_dcpep_runtime_dispatch(&Head->Dcpep, Msg.payload);
            }
        } else {
            DispExtRouteOtherAppMsg(Head, &Msg);
        }
        return 0;
    }
    if (rc == NTASI_RTKIT_RUNTIME_OK) {
        Head->EmptyPollCount = 0u;
        return 0;
    }
    if (rc == NTASI_RTKIT_RUNTIME_NO_MESSAGE) {
        if (Head->FastPollMode) {
            if (Head->IbootDeadlineUs != 0ULL && DispExtNowUs() >= Head->IbootDeadlineUs) {
                return -1;
            }
            Head->EmptyPollCount++;
            if (Head->EmptyPollCount <= 25u) {
                KeStallExecutionProcessor(2u);
            } else if (Head->Ctx != NULL && Head->Ctx->PollTimer != NULL &&
                       KeGetCurrentIrql() == PASSIVE_LEVEL) {
                LARGE_INTEGER Due;
                EXT_SET_PARAMETERS TimerParams;
                Due.QuadPart = -2500LL; /* 250 us high-resolution wait */
                ExInitializeSetTimerParameters(&TimerParams);
                TimerParams.NoWakeTolerance = 0;
                KeClearEvent(&Head->Ctx->PollEvent);
                if (!ExSetTimer(Head->Ctx->PollTimer, Due.QuadPart, 0, &TimerParams)) {
                    (VOID)KeWaitForSingleObject(&Head->Ctx->PollEvent, Executive, KernelMode, FALSE, NULL);
                    (VOID)ExCancelTimer(Head->Ctx->PollTimer, NULL);
                } else {
                    (VOID)ExCancelTimer(Head->Ctx->PollTimer, NULL);
                    KeStallExecutionProcessor(50u);
                }
            } else {
                KeStallExecutionProcessor(50u);
            }
        }
        return 0;
    }
    return rc;
}

static VOID DispExtPumpForMs(_Inout_ PDISPEXT_HEAD Head, _In_ ULONG DurationMs)
{
    ULONGLONG EndMs = DispExtNowMs() + (ULONGLONG)DurationMs;
    do {
        DispExtPumpOnce(Head);
        DispExtDrainAllRx(Head);
        if (DispExtNowMs() >= EndMs) {
            break;
        }
        DispExtSleepMs(1u);
    } while (DispExtNowMs() < EndMs);
}

static int DispExtIbootCmd(
    _Inout_ PDISPEXT_HEAD Head,
    _In_ uint32_t ExpectedOp,
    _In_reads_bytes_(ReqLen) const uint8_t *Req,
    _In_ size_t ReqLen,
    _Out_writes_bytes_opt_(RespCap) uint8_t *Resp,
    _In_ size_t RespCap,
    _Out_opt_ size_t *OutRespLen,
    _In_ BOOLEAN NoResponse)
{
    PDISPEXT_CONTEXT Ctx = Head->Ctx;
    uint8_t Oob[DISPEXT_AFKV2_CMD_SIZE + DISPEXT_AFKV2_OOB_SIZE];
    uint8_t FrameBuf[DISPEXT_AFKV2_HDR_SIZE + sizeof(Oob)];
    size_t FrameLen;
    uint8_t CmdId;
    ULONG Polls;

    if (!Head->IbootWireV2) {
        int Rc;
        BOOLEAN UseFastPoll = (Head->State == APPLE_DISPEXT_STATE_STREAMING);
        if (UseFastPoll) {
            Head->FastPollMode = TRUE;
            Head->EmptyPollCount = 0u;
            Head->IbootDeadlineUs = DispExtNowUs() +
                ((ExpectedOp == ASI_DCP_IB_OP_SET_MODE) ? 5000000ULL : 2500000ULL);
        }
        if (NoResponse) {
            Rc = asi_dcp_iboot_runtime_command_no_response(&Head->Iboot, ExpectedOp, Req, ReqLen);
        } else {
            Rc = asi_dcp_iboot_runtime_command(&Head->Iboot, ExpectedOp, Req, ReqLen, Resp, RespCap, OutRespLen);
        }
        if (UseFastPoll) {
            Head->FastPollMode = FALSE;
            Head->IbootDeadlineUs = 0ULL;
        }
        return Rc;
    }

    if (!Head->IbootAnnounced || Head->IbootTxBuf.CpuVa == NULL || Head->IbootRxBuf.CpuVa == NULL ||
        Req == NULL || ReqLen == 0 || ReqLen > DISPEXT_OOL_BUF_SIZE) {
        return ASI_DCP_IBOOT_RUNTIME_ERR_STATE;
    }
    if (!NoResponse && (Resp == NULL || OutRespLen == NULL)) {
        return ASI_DCP_IBOOT_RUNTIME_ERR_ARGUMENT;
    }
    if (OutRespLen != NULL) {
        *OutRespLen = 0;
    }

    RtlCopyMemory(Head->IbootTxBuf.CpuVa, Req, ReqLen);
    RtlZeroMemory(Head->IbootRxBuf.CpuVa, DISPEXT_OOL_BUF_SIZE);
    KeMemoryBarrier();

    Head->IbootReplyReceived = FALSE;
    Head->IbootReplyRetcode = 0xFFFFFFFFu;
    Head->IbootReplyLen = 0;

    CmdId = (uint8_t)((++Head->IbootCmdId) & 0xFFu);
    RtlZeroMemory(Oob, sizeof(Oob));
    {
        uint64_t RxIova = NoResponse ? 0ULL : Head->IbootRxBuf.Iova;
        uint32_t RxCap  = NoResponse ? 0u   : DISPEXT_OOL_BUF_SIZE;
        Oob[0] = 1u;
        Oob[1] = CmdId;
        DispExtPut32(Oob + 4u, RxCap);
        DispExtPut64(Oob + 8u, RxIova);
        DispExtPut64(Oob + 16u, Head->IbootTxBuf.Iova);
        DispExtPut32(Oob + 24u, RxCap);
        DispExtPut32(Oob + 28u, (uint32_t)ReqLen);
    }

    FrameLen = DispExtAfkV2EncodeFrame(
        FrameBuf, sizeof(FrameBuf), (uint8_t)(Head->IbootSeq++), (uint16_t)Head->IbootChannel,
        0ULL, DISPEXT_AFKV2_TYPE_STD_SVC, DISPEXT_AFKV2_CAT_COMMAND, 0u,
        Oob, sizeof(Oob));
    if (FrameLen == 0 ||
        asi_dcp_afk_transport_tx(&Head->AfkIboot, 0u, 0u, FrameBuf, (uint32_t)FrameLen) != NTASI_AFK_OK) {
        return ASI_DCP_IBOOT_RUNTIME_ERR_TRANSPORT;
    }

    {
        ULONGLONG DeadlineMs = DispExtNowMs() + ((ExpectedOp == ASI_DCP_IB_OP_SET_MODE) ? 5000ULL : 2500ULL);
        for (Polls = 0; !Head->IbootReplyReceived; Polls++) {
            DispExtPumpOnce(Head);
            DispExtDrainAllRx(Head);
            if (Head->IbootReplyReceived || InterlockedCompareExchange(&Ctx->Stopping, 0, 0) != 0) {
                break;
            }
            if (Polls < 200u) {
                KeStallExecutionProcessor(10u);
            } else if (DispExtNowMs() >= DeadlineMs) {
                break;
            } else {
                DispExtSleepMs(1u);
            }
        }
    }

    if (!Head->IbootReplyReceived) {
        return ASI_DCP_IBOOT_RUNTIME_ERR_TIMEOUT;
    }
    if (Head->IbootReplyRetcode != 0u) {
        return ASI_DCP_IBOOT_RUNTIME_ERR_FIRMWARE;
    }
    if (NoResponse) {
        return ASI_DCP_IBOOT_RUNTIME_OK;
    }
    if (Head->IbootReplyLen < ASI_DCP_IB_RXHDR_SIZE ||
        Head->IbootReplyLen > DISPEXT_OOL_BUF_SIZE ||
        Head->IbootReplyLen > RespCap) {
        return ASI_DCP_IBOOT_RUNTIME_ERR_RANGE;
    }
    KeMemoryBarrier();
    RtlCopyMemory(Resp, Head->IbootRxBuf.CpuVa, Head->IbootReplyLen);
    *OutRespLen = Head->IbootReplyLen;
    return ASI_DCP_IBOOT_RUNTIME_OK;
}

static NTSTATUS DispExtDptxSvcCall(
    _Inout_ PDISPEXT_HEAD Head,
    _In_ uint16_t Group,
    _In_ uint32_t Command,
    _In_reads_bytes_opt_(DataLen) const void *Data,
    _In_ size_t DataLen,
    _In_ size_t DataPad,
    _In_ size_t OutLen,
    _In_ size_t OutPad)
{
    PDISPEXT_CONTEXT Ctx = Head->Ctx;
    size_t TotalTx = 0;
    size_t BufLen;
    struct ntasi_epic_cmd_msg CmdMsg;
    ULONG Polls;

    if (!Head->DptxAnnounced || Head->DptxTxBuf.CpuVa == NULL || Head->DptxRxBuf.CpuVa == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    BufLen = asi_dcpdptx_svc_call_buf_len(DataLen, DataPad, OutLen, OutPad);
    if (BufLen > DISPEXT_OOL_BUF_SIZE) {
        return STATUS_BUFFER_OVERFLOW;
    }

    RtlZeroMemory(Head->DptxTxBuf.CpuVa, BufLen);
    RtlZeroMemory(Head->DptxRxBuf.CpuVa, BufLen);

    if (asi_dcpdptx_svc_call_pack(Group, Command, Data, DataLen, DataPad,
                                  Head->DptxTxBuf.CpuVa, DISPEXT_OOL_BUF_SIZE, &TotalTx) != ASI_DCPDPTX_OK) {
        return STATUS_INVALID_PARAMETER;
    }
    KeMemoryBarrier();

    Head->DptxReplyReceived = FALSE;
    Head->DptxReplyRetcode = 0xFFFFFFFFu;
    Head->DptxReplyLen = 0;

    if (Head->DptxWireV2) {
        uint8_t Oob[DISPEXT_AFKV2_CMD_SIZE + DISPEXT_AFKV2_OOB_SIZE];
        uint8_t FrameBuf[DISPEXT_AFKV2_HDR_SIZE + sizeof(Oob)];
        size_t FrameLen;
        uint8_t CmdId = (uint8_t)((++Head->DptxCmdId) & 0xFFu);

        RtlZeroMemory(Oob, sizeof(Oob));
        Oob[0] = 1u;
        Oob[1] = CmdId;
        DispExtPut32(Oob + 4u, (uint32_t)BufLen);
        DispExtPut64(Oob + 8u, Head->DptxRxBuf.Iova);
        DispExtPut64(Oob + 16u, Head->DptxTxBuf.Iova);
        DispExtPut32(Oob + 24u, (uint32_t)BufLen);
        DispExtPut32(Oob + 28u, (uint32_t)BufLen);

        FrameLen = DispExtAfkV2EncodeFrame(
            FrameBuf, sizeof(FrameBuf), (uint8_t)(Head->DptxSeq++), (uint16_t)Head->DptxChannel,
            0ULL, DISPEXT_AFKV2_TYPE_STD_SVC, DISPEXT_AFKV2_CAT_COMMAND, 0u,
            Oob, sizeof(Oob));
        if (FrameLen == 0 ||
            asi_dcp_afk_transport_tx(&Head->AfkDptx, 0u, 0u, FrameBuf, (uint32_t)FrameLen) != NTASI_AFK_OK) {
            return STATUS_IO_DEVICE_ERROR;
        }
    } else {
        RtlZeroMemory(&CmdMsg, sizeof(CmdMsg));
        CmdMsg.hdr.version = 2u;
        CmdMsg.hdr.seq = Head->DptxSeq++;
        CmdMsg.sub.length = NTASI_EPIC_CMD_SIZE;
        CmdMsg.sub.version = 4u;
        CmdMsg.sub.category = NTASI_EPIC_CAT_COMMAND;
        CmdMsg.sub.type = ASI_DCPDPTX_EPIC_SUBTYPE_STD_SERVICE;
        CmdMsg.cmd.rxbuf = Head->DptxRxBuf.Iova;
        CmdMsg.cmd.txbuf = Head->DptxTxBuf.Iova;
        CmdMsg.cmd.rxlen = (uint32_t)BufLen;
        CmdMsg.cmd.txlen = (uint32_t)BufLen;

        if (asi_dcp_afk_transport_tx(
                &Head->AfkDptx, Head->DptxChannel, NTASI_EPIC_TYPE_COMMAND,
                &CmdMsg, sizeof(CmdMsg)) != NTASI_AFK_OK) {
            return STATUS_IO_DEVICE_ERROR;
        }
    }

    {
        ULONGLONG DeadlineMs = DispExtNowMs() + 2500ULL;
        for (Polls = 0; !Head->DptxReplyReceived; Polls++) {
            DispExtPumpOnce(Head);
            DispExtDrainAllRx(Head);
            if (Head->DptxReplyReceived || InterlockedCompareExchange(&Ctx->Stopping, 0, 0) != 0) {
                break;
            }
            if (Polls < 200u) {
                KeStallExecutionProcessor(10u);
            } else if (DispExtNowMs() >= DeadlineMs) {
                break;
            } else {
                DispExtSleepMs(1u);
            }
        }
    }

    if (!Head->DptxReplyReceived) {
        return STATUS_IO_TIMEOUT;
    }
    return (Head->DptxReplyRetcode == 0u) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

static VOID DispExtSetEdidDiag(
    _Inout_ PDISPEXT_CONTEXT Ctx,
    _In_ uint32_t Stage,
    _In_ uint32_t EpRet,
    _In_ uint32_t EpLen,
    _In_ uint32_t MaxSz,
    _In_ uint32_t RespRet,
    _In_ uint32_t UsedSz,
    _In_ uint32_t Word0)
{
    uint32_t Diag[8];
    Diag[0] = 0x47414944u; /* 'DIAG' */
    Diag[1] = Stage;
    Diag[2] = EpRet;
    Diag[3] = EpLen;
    Diag[4] = MaxSz;
    Diag[5] = RespRet;
    Diag[6] = UsedSz;
    Diag[7] = Word0;
    Ctx->EdidLength = 0u;
    RtlCopyMemory(Ctx->EdidData, Diag, sizeof(Diag));
}

static VOID DispExtParseEdidBounds(
    _In_reads_bytes_(Len) const uint8_t *Edid,
    _In_ uint32_t Len,
    _Out_ uint32_t *OutPrefW,
    _Out_ uint32_t *OutPrefH,
    _Out_ uint32_t *OutMaxW,
    _Out_ uint32_t *OutMaxH)
{
    uint32_t Off;
    BOOLEAN HavePref = FALSE;

    *OutPrefW = 0u;
    *OutPrefH = 0u;
    *OutMaxW = 0u;
    *OutMaxH = 0u;
    if (Edid == NULL || Len < 128u) {
        return;
    }
    for (Off = 54u; Off <= 108u; Off += 18u) {
        const uint8_t *D = Edid + Off;
        uint32_t W, H;
        if (D[0] == 0u && D[1] == 0u) {
            continue;
        }
        W = (uint32_t)D[2] | (((uint32_t)D[4] & 0xF0u) << 4);
        H = (uint32_t)D[5] | (((uint32_t)D[7] & 0xF0u) << 4);
        if (W >= 640u && H >= 480u) {
            if (!HavePref) {
                *OutPrefW = W;
                *OutPrefH = H;
                HavePref = TRUE;
            }
            if ((uint64_t)W * (uint64_t)H > (uint64_t)(*OutMaxW) * (uint64_t)(*OutMaxH)) {
                *OutMaxW = W;
                *OutMaxH = H;
            }
        }
    }
}

static VOID DispExtReadRealEdid(_Inout_ PDISPEXT_CONTEXT Ctx, _Inout_ PDISPEXT_HEAD Head)
{
    static const uint8_t kEdidMagic[8] = { 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u };
    uint32_t AuxIdx = Head->AuxAfkCount;
    uint32_t k;
    ULONG Polls;
    size_t BufLen;
    size_t TotalTx = 0;
    uint8_t CmdBuf[DISPEXT_DPAV_CMD_SIZE];
    struct ntasi_epic_cmd_msg CmdMsg;
    uint32_t ReplyDataLen = 0;

    Ctx->EdidLength = 0u;
    for (k = 0u; k < Head->AuxAfkCount; k++) {
        if (Head->AuxAfk[k].Active && Head->AuxAfk[k].Endpoint == DISPEXT_EP_DPAVSERV) {
            AuxIdx = k;
            break;
        }
    }
    if (AuxIdx >= Head->AuxAfkCount || Head->DpavWireV2) {
        DispExtSetEdidDiag(Ctx, 1u, Head->AuxAfkCount, Head->DpavWireV2 ? 1u : 0u, 0u, 0u, 0u, 0u);
        return;
    }

    {
        ULONGLONG EndMs = DispExtNowMs() + 200ULL;
        while (!Head->DpavAnnounced && DispExtNowMs() < EndMs) {
            DispExtPumpOnce(Head);
            DispExtDrainAllRx(Head);
            if (!Head->DpavAnnounced) {
                DispExtSleepMs(1u);
            }
        }
    }
    if (!Head->DpavAnnounced) {
        DispExtSetEdidDiag(Ctx, 2u, Head->AuxAfk[AuxIdx].RxCount, Head->DpavChannel, 0u, 0u, 0u, 0u);
        return;
    }

    if (Head->DpavTxBuf.CpuVa == NULL || !Head->DpavTxBuf.Mapped) {
        if (!NT_SUCCESS(DispExtAllocAndMapDmaBuf(&Head->DcpDart.Runtime, DISPEXT_DPAV_OOL_BUF_SIZE, MmNonCached, &Head->DpavTxBuf))) {
            DispExtSetEdidDiag(Ctx, 3u, 1u, 0u, 0u, 0u, 0u, 0u);
            return;
        }
    }
    if (Head->DpavRxBuf.CpuVa == NULL || !Head->DpavRxBuf.Mapped) {
        if (!NT_SUCCESS(DispExtAllocAndMapDmaBuf(&Head->DcpDart.Runtime, DISPEXT_DPAV_OOL_BUF_SIZE, MmNonCached, &Head->DpavRxBuf))) {
            DispExtSetEdidDiag(Ctx, 3u, 2u, 0u, 0u, 0u, 0u, 0u);
            return;
        }
    }

    BufLen = asi_dcpdptx_svc_call_buf_len(
        DISPEXT_DPAV_CMD_SIZE, DISPEXT_DPAV_EDID_BUF_SIZE,
        DISPEXT_DPAV_RESP_HDR_SIZE + DISPEXT_DPAV_EDID_BUF_SIZE, 0u);
    if (BufLen > DISPEXT_DPAV_OOL_BUF_SIZE) {
        DispExtSetEdidDiag(Ctx, 4u, (uint32_t)BufLen, DISPEXT_DPAV_OOL_BUF_SIZE, 0u, 0u, 0u, 0u);
        return;
    }

    RtlZeroMemory(Head->DpavTxBuf.CpuVa, BufLen);
    RtlZeroMemory(Head->DpavRxBuf.CpuVa, BufLen);
    RtlZeroMemory(CmdBuf, sizeof(CmdBuf));
    DispExtPut32(CmdBuf + 0u, DISPEXT_DPAV_EDID_BUF_SIZE);

    if (asi_dcpdptx_svc_call_pack(1u, 7u, CmdBuf, DISPEXT_DPAV_CMD_SIZE, DISPEXT_DPAV_EDID_BUF_SIZE,
                                  Head->DpavTxBuf.CpuVa, DISPEXT_DPAV_OOL_BUF_SIZE, &TotalTx) != ASI_DCPDPTX_OK) {
        DispExtSetEdidDiag(Ctx, 4u, 0xFFFFFFFFu, (uint32_t)BufLen, 0u, 0u, 0u, 0u);
        return;
    }
    KeMemoryBarrier();

    Head->DpavReplyReceived = FALSE;
    Head->DpavReplyRetcode = 0xFFFFFFFFu;
    Head->DpavReplyLen = 0u;

    RtlZeroMemory(&CmdMsg, sizeof(CmdMsg));
    CmdMsg.hdr.version = 2u;
    CmdMsg.hdr.seq = Head->DpavSeq++;
    CmdMsg.sub.length = NTASI_EPIC_CMD_SIZE;
    CmdMsg.sub.version = 4u;
    CmdMsg.sub.category = NTASI_EPIC_CAT_COMMAND;
    CmdMsg.sub.type = ASI_DCPDPTX_EPIC_SUBTYPE_STD_SERVICE;
    CmdMsg.cmd.rxbuf = Head->DpavRxBuf.Iova;
    CmdMsg.cmd.txbuf = Head->DpavTxBuf.Iova;
    CmdMsg.cmd.rxlen = (uint32_t)BufLen;
    CmdMsg.cmd.txlen = (uint32_t)BufLen;

    if (asi_dcp_afk_transport_tx(
            &Head->AuxAfk[AuxIdx].Afk, Head->DpavChannel, NTASI_EPIC_TYPE_COMMAND,
            &CmdMsg, sizeof(CmdMsg)) != NTASI_AFK_OK) {
        DispExtSetEdidDiag(Ctx, 5u, Head->DpavChannel, (uint32_t)BufLen, 0u, 0u, 0u, 0u);
        return;
    }

    {
        ULONGLONG DeadlineMs = DispExtNowMs() + 2000ULL;
        for (Polls = 0u; !Head->DpavReplyReceived; Polls++) {
            DispExtPumpOnce(Head);
            DispExtDrainAllRx(Head);
            if (Head->DpavReplyReceived || InterlockedCompareExchange(&Ctx->Stopping, 0, 0) != 0) {
                break;
            }
            if (Polls < 200u) {
                KeStallExecutionProcessor(10u);
            } else if (DispExtNowMs() >= DeadlineMs) {
                break;
            } else {
                DispExtSleepMs(1u);
            }
        }
    }

    if (!Head->DpavReplyReceived) {
        DispExtSetEdidDiag(Ctx, 6u, Head->AuxAfk[AuxIdx].RxCount, Head->DpavChannel, (uint32_t)BufLen, 0u, 0u, 0u);
        return;
    }
    if (Head->DpavReplyRetcode != 0u) {
        DispExtSetEdidDiag(Ctx, 7u, Head->DpavReplyRetcode, Head->DpavReplyLen, 0u, 0u, 0u, 0u);
        return;
    }
    KeMemoryBarrier();

    if (asi_dcpdptx_svc_call_parse(Head->DpavRxBuf.CpuVa, BufLen, 1u, 7u, &ReplyDataLen) != ASI_DCPDPTX_OK) {
        DispExtSetEdidDiag(
            Ctx, 8u, Head->DpavReplyRetcode, Head->DpavReplyLen, ReplyDataLen, 0u, 0u,
            DispExtGet32(Head->DpavRxBuf.CpuVa));
        return;
    }

    {
        const uint8_t *Resp = Head->DpavRxBuf.CpuVa + ASI_DCPDPTX_SVC_CALL_HDR_SIZE;
        uint32_t MaxSz = DispExtGet32(Resp + 0u);
        uint32_t RetCode = DispExtGet32(Resp + 16u);
        uint32_t UsedSz = DispExtGet32(Resp + 32u);
        const uint8_t *EdidRaw;
        uint32_t EdidBytes;
        uint32_t CopyBytes;

        if (MaxSz != DISPEXT_DPAV_EDID_BUF_SIZE || RetCode != 0u ||
            UsedSz < DISPEXT_DPAV_EDID_LEADING + 128u ||
            UsedSz > DISPEXT_DPAV_EDID_BUF_SIZE) {
            DispExtSetEdidDiag(
                Ctx, 9u, Head->DpavReplyRetcode, Head->DpavReplyLen,
                MaxSz, RetCode, UsedSz, DispExtGet32(Resp + 48u));
            return;
        }
        EdidRaw = Resp + DISPEXT_DPAV_RESP_HDR_SIZE + DISPEXT_DPAV_EDID_LEADING;
        EdidBytes = UsedSz - DISPEXT_DPAV_EDID_LEADING;
        if (memcmp(EdidRaw, kEdidMagic, 8u) != 0) {
            DispExtSetEdidDiag(
                Ctx, 10u, Head->DpavReplyRetcode, Head->DpavReplyLen,
                MaxSz, RetCode, UsedSz, DispExtGet32(EdidRaw));
            return;
        }
        if ((1u + (uint32_t)EdidRaw[0x7Eu]) * 128u != EdidBytes) {
            DispExtSetEdidDiag(
                Ctx, 11u, Head->DpavReplyRetcode, Head->DpavReplyLen,
                MaxSz, RetCode, UsedSz, (uint32_t)EdidRaw[0x7Eu]);
            return;
        }
        CopyBytes = (EdidBytes <= APPLE_DISPEXT_MAX_EDID_SIZE)
                        ? EdidBytes
                        : (APPLE_DISPEXT_MAX_EDID_SIZE & ~127u);
        RtlCopyMemory(Ctx->EdidData, EdidRaw, CopyBytes);
        if (CopyBytes < EdidBytes) {
            uint8_t Sum = 0u;
            uint32_t b;
            Ctx->EdidData[0x7Eu] = (uint8_t)((CopyBytes / 128u) - 1u);
            for (b = 0u; b < 127u; b++) {
                Sum = (uint8_t)(Sum + Ctx->EdidData[b]);
            }
            Ctx->EdidData[0x7Fu] = (uint8_t)(0u - Sum);
        }
        Ctx->EdidLength = CopyBytes;
        Ctx->VrrSupported = FALSE;
        Ctx->VrrMinHz = 0u;
        Ctx->VrrMaxHz = 0u;
        if (CopyBytes >= 128u) {
            BOOLEAN VrrFound = FALSE;
            uint32_t MinV = 0u, MaxV = 0u;
            uint32_t DescOff;
            /* Check Continuous Frequency (Adaptive-Sync) bit in EDID base block feature support */
            if ((Ctx->EdidData[0x18] & 0x01u) != 0u) {
                for (DescOff = 0x36u; DescOff <= 0x6Cu; DescOff += 18u) {
                    const uint8_t *D = Ctx->EdidData + DescOff;
                    if (D[0] == 0u && D[1] == 0u && D[2] == 0u && D[3] == 0xFDu) {
                        uint32_t rMin = (uint32_t)D[5] + ((D[4] & 0x01u) ? 255u : 0u);
                        uint32_t rMax = (uint32_t)D[6] + ((D[4] & 0x02u) ? 255u : 0u);
                        if (rMin >= 24u && rMax > rMin && rMax <= 480u) {
                            VrrFound = TRUE;
                            MinV = rMin;
                            MaxV = rMax;
                        }
                        break;
                    }
                }
            }
            /* Check CTA-861 extension blocks for AMD FreeSync VSDB (OUI 0x1A,0x00,0x00) */
            {
                uint32_t BlkOff;
                for (BlkOff = 128u; BlkOff + 128u <= CopyBytes; BlkOff += 128u) {
                    const uint8_t *Blk = Ctx->EdidData + BlkOff;
                    uint32_t DtdStart, Pos;
                    if (Blk[0] != 0x02u) {
                        continue;
                    }
                    DtdStart = Blk[2];
                    if (DtdStart > 127u) {
                        DtdStart = 127u;
                    }
                    Pos = 4u;
                    while (Pos < DtdStart) {
                        uint8_t Hdr = Blk[Pos];
                        uint8_t Tag = (Hdr >> 5) & 0x07u;
                        uint8_t Len = Hdr & 0x1Fu;
                        if (Pos + 1u + Len > DtdStart) {
                            break;
                        }
                        if (Tag == 3u && Len >= 7u &&
                            Blk[Pos + 1u] == 0x1Au &&
                            Blk[Pos + 2u] == 0x00u &&
                            Blk[Pos + 3u] == 0x00u) {
                            uint32_t FsMin = Blk[Pos + 6u];
                            uint32_t FsMax = Blk[Pos + 7u];
                            if (FsMin >= 24u && FsMax > FsMin && FsMax <= 480u) {
                                VrrFound = TRUE;
                                MinV = FsMin;
                                MaxV = FsMax;
                            }
                        }
                        Pos += 1u + Len;
                    }
                }
            }
            if (VrrFound) {
                Ctx->VrrSupported = TRUE;
                Ctx->VrrMinHz = MinV;
                Ctx->VrrMaxHz = MaxV;
                DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
                           "AppleDisplayExt: EDID VRR/Adaptive-Sync detected: %u-%u Hz\n",
                           MinV, MaxV);
            }
        }
    }
}

/* -------------------------------------------------------------------------
 * EP 0x29 (DCPAVAudioInterface) AV audio service helpers
 * ------------------------------------------------------------------------- */

static const struct asi_dcp_av_audio_cmds *DispExtAvGetCmds(_In_ const DISPEXT_HEAD *Head)
{
    if (Head->AvAudioCmdVer == 123u) {
        return &asi_dcp_av_audio_cmds_v12_3;
    }
    return &asi_dcp_av_audio_cmds_v13_5;
}

static uint32_t DispExtAvFindAuxIdx(_In_ const DISPEXT_HEAD *Head)
{
    uint32_t k;
    for (k = 0u; k < Head->AuxAfkCount; k++) {
        if (Head->AuxAfk[k].Active && Head->AuxAfk[k].Endpoint == DISPEXT_EP_AV) {
            return k;
        }
    }
    return Head->AuxAfkCount;
}

static NTSTATUS DispExtAvSvcCallLocked(
    _Inout_ PDISPEXT_CONTEXT Ctx,
    _Inout_ PDISPEXT_HEAD Head,
    _In_ uint16_t Group,
    _In_ uint32_t Cmd,
    _In_reads_bytes_opt_(InLen) const void *InData,
    _In_ size_t InLen,
    _In_ size_t InPad,
    _Out_writes_bytes_opt_(OutLen) void *OutData,
    _In_ size_t OutLen,
    _In_ size_t OutPad)
{
    uint32_t AuxIdx = DispExtAvFindAuxIdx(Head);
    size_t BufLen;
    size_t TotalTx = 0u;
    struct ntasi_epic_cmd_msg CmdMsg;
    uint32_t ReplyDataLen = 0u;
    ULONG Polls;

    if (AuxIdx >= Head->AuxAfkCount || Head->AvAudioWireV2) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (!Head->AvAudioAnnounced && !Head->AvAudioClosing) {
        return STATUS_DEVICE_NOT_CONNECTED;
    }
    if (Head->AvAudioTxBuf.CpuVa == NULL || !Head->AvAudioTxBuf.Mapped) {
        NTSTATUS St = DispExtAllocAndMapDmaBuf(
            &Head->DcpDart.Runtime, DISPEXT_AV_OOL_BUF_SIZE, MmNonCached, &Head->AvAudioTxBuf);
        if (!NT_SUCCESS(St)) return St;
    }
    if (Head->AvAudioRxBuf.CpuVa == NULL || !Head->AvAudioRxBuf.Mapped) {
        NTSTATUS St = DispExtAllocAndMapDmaBuf(
            &Head->DcpDart.Runtime, DISPEXT_AV_OOL_BUF_SIZE, MmNonCached, &Head->AvAudioRxBuf);
        if (!NT_SUCCESS(St)) return St;
    }

    BufLen = asi_dcpdptx_svc_call_buf_len(InLen, InPad, OutLen, OutPad);
    if (BufLen > DISPEXT_AV_OOL_BUF_SIZE) {
        return STATUS_BUFFER_OVERFLOW;
    }

    RtlZeroMemory(Head->AvAudioTxBuf.CpuVa, BufLen);
    RtlZeroMemory(Head->AvAudioRxBuf.CpuVa, BufLen);
    if (asi_dcpdptx_svc_call_pack(Group, Cmd, InData, InLen, InPad,
                                  Head->AvAudioTxBuf.CpuVa, DISPEXT_AV_OOL_BUF_SIZE,
                                  &TotalTx) != ASI_DCPDPTX_OK) {
        return STATUS_INVALID_PARAMETER;
    }
    KeMemoryBarrier();

    Head->AvAudioReplyReceived = FALSE;
    Head->AvAudioReplyRetcode = 0xFFFFFFFFu;
    Head->AvAudioReplyLen = 0u;

    RtlZeroMemory(&CmdMsg, sizeof(CmdMsg));
    CmdMsg.hdr.version = 2u;
    CmdMsg.hdr.seq = Head->AvAudioSeq++;
    CmdMsg.sub.length = NTASI_EPIC_CMD_SIZE;
    CmdMsg.sub.version = 4u;
    CmdMsg.sub.category = NTASI_EPIC_CAT_COMMAND;
    CmdMsg.sub.type = ASI_DCPDPTX_EPIC_SUBTYPE_STD_SERVICE;
    CmdMsg.cmd.rxbuf = Head->AvAudioRxBuf.Iova;
    CmdMsg.cmd.txbuf = Head->AvAudioTxBuf.Iova;
    CmdMsg.cmd.rxlen = (uint32_t)BufLen;
    CmdMsg.cmd.txlen = (uint32_t)BufLen;

    if (asi_dcp_afk_transport_tx(
            &Head->AuxAfk[AuxIdx].Afk, Head->AvAudioChannel, NTASI_EPIC_TYPE_COMMAND,
            &CmdMsg, sizeof(CmdMsg)) != NTASI_AFK_OK) {
        return STATUS_IO_DEVICE_ERROR;
    }

    {
        ULONGLONG DeadlineMs = DispExtNowMs() + 2000ULL;
        for (Polls = 0u; !Head->AvAudioReplyReceived; Polls++) {
            DispExtPumpOnce(Head);
            DispExtDrainAllRx(Head);
            if (Head->AvAudioReplyReceived || InterlockedCompareExchange(&Ctx->Stopping, 0, 0) != 0) {
                break;
            }
            if (Polls < 200u) {
                KeStallExecutionProcessor(10u);
            } else if (DispExtNowMs() >= DeadlineMs) {
                break;
            } else {
                DispExtSleepMs(1u);
            }
        }
    }

    if (!Head->AvAudioReplyReceived) {
        return STATUS_IO_TIMEOUT;
    }
    if (Head->AvAudioReplyRetcode != 0u) {
        Head->AvAudioLastError = (int32_t)Head->AvAudioReplyRetcode;
        return STATUS_UNSUCCESSFUL;
    }
    KeMemoryBarrier();
    if (asi_dcpdptx_svc_call_parse(Head->AvAudioRxBuf.CpuVa, BufLen, Group, Cmd, &ReplyDataLen) != ASI_DCPDPTX_OK) {
        return STATUS_DATA_ERROR;
    }
    if (OutData != NULL && OutLen > 0u) {
        size_t CopyLen = (ReplyDataLen < OutLen) ? (size_t)ReplyDataLen : OutLen;
        RtlZeroMemory(OutData, OutLen);
        RtlCopyMemory(OutData, Head->AvAudioRxBuf.CpuVa + ASI_DCPDPTX_SVC_CALL_HDR_SIZE, CopyLen);
    }
    return STATUS_SUCCESS;
}

static VOID DispExtAvStopLinkLocked(_Inout_ PDISPEXT_CONTEXT Ctx, _Inout_ PDISPEXT_HEAD Head)
{
    const struct asi_dcp_av_audio_cmds *Cmds = DispExtAvGetCmds(Head);
    if (Head->AvAudioLinkStarted) {
        if (Head->AvAudioAnnounced) {
            (VOID)DispExtAvSvcCallLocked(Ctx, Head, 0u, Cmds->stop_link, NULL, 0u, 64u, NULL, 0u, 64u);
            (VOID)DispExtAvSvcCallLocked(Ctx, Head, 0u, Cmds->unprepare, NULL, 0u, 64u, NULL, 0u, 64u);
        }
        Head->AvAudioLinkStarted = FALSE;
    }
}

static VOID DispExtAvCloseLocked(_Inout_ PDISPEXT_CONTEXT Ctx, _Inout_ PDISPEXT_HEAD Head)
{
    const struct asi_dcp_av_audio_cmds *Cmds = DispExtAvGetCmds(Head);
    DispExtAvStopLinkLocked(Ctx, Head);
    if (Head->AvAudioOpen) {
        if (Head->AvAudioAnnounced) {
            Head->AvAudioClosing = TRUE;
            (VOID)DispExtAvSvcCallLocked(Ctx, Head, 0u, Cmds->close, NULL, 0u, 16u, NULL, 0u, 16u);
            Head->AvAudioClosing = FALSE;
        }
        Head->AvAudioOpen = FALSE;
    }
}

static VOID DispExtAvOpenAndReadElementsLocked(_Inout_ PDISPEXT_CONTEXT Ctx, _Inout_ PDISPEXT_HEAD Head)
{
    uint32_t AuxIdx = DispExtAvFindAuxIdx(Head);
    const struct asi_dcp_av_audio_cmds *Cmds;
    uint8_t *ElemBuf = NULL;
    uint8_t ObjHdr[ASI_DCP_AV_OSOBJ_HDR_SIZE];
    uint64_t UsedBytes;
    size_t ParsedCount = 0u;
    NTSTATUS St;

    if (AuxIdx >= Head->AuxAfkCount || Head->AvAudioWireV2) {
        Head->AvAudioLastError = -1;
        return;
    }

    {
        ULONGLONG EndMs = DispExtNowMs() + 200ULL;
        while (!Head->AvAudioAnnounced && DispExtNowMs() < EndMs) {
            DispExtPumpOnce(Head);
            DispExtDrainAllRx(Head);
            if (!Head->AvAudioAnnounced) {
                DispExtSleepMs(1u);
            }
        }
    }
    if (!Head->AvAudioAnnounced) {
        Head->AvAudioLastError = -2;
        return;
    }

    if (!Head->AvAudioOpen) {
        Head->AvAudioCmdVer = 135u;
        St = DispExtAvSvcCallLocked(Ctx, Head, 0u, asi_dcp_av_audio_cmds_v13_5.open,
                                    NULL, 0u, 32u, NULL, 0u, 32u);
        if (!NT_SUCCESS(St)) {
            Head->AvAudioCmdVer = 123u;
            St = DispExtAvSvcCallLocked(Ctx, Head, 0u, asi_dcp_av_audio_cmds_v12_3.open,
                                        NULL, 0u, 32u, NULL, 0u, 32u);
        }
        if (!NT_SUCCESS(St)) {
            Head->AvAudioLastError = (int32_t)St;
            return;
        }
        Head->AvAudioOpen = TRUE;
    }

    Cmds = DispExtAvGetCmds(Head);
    ElemBuf = (uint8_t *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, ASI_DCP_AV_OSOBJ_HDR_SIZE + DISPEXT_AV_ELEMENTS_MAX, DISPEXT_TAG);
    if (ElemBuf == NULL) {
        Head->AvAudioLastError = (int32_t)STATUS_INSUFFICIENT_RESOURCES;
        return;
    }

    asi_dcp_av_osobj_pack_hdr(ObjHdr, DISPEXT_AV_ELEMENTS_MAX);
    St = DispExtAvSvcCallLocked(
        Ctx, Head, 1u, Cmds->get_elements,
        ObjHdr, sizeof(ObjHdr), DISPEXT_AV_ELEMENTS_MAX,
        ElemBuf, ASI_DCP_AV_OSOBJ_HDR_SIZE + DISPEXT_AV_ELEMENTS_MAX, 0u);
    if (!NT_SUCCESS(St)) {
        Head->AvAudioLastError = (int32_t)St;
        ExFreePoolWithTag(ElemBuf, DISPEXT_TAG);
        return;
    }

    UsedBytes = asi_dcp_av_osobj_used_size(ElemBuf);
    if (UsedBytes == 0u || UsedBytes > DISPEXT_AV_ELEMENTS_MAX) {
        UsedBytes = DISPEXT_AV_ELEMENTS_MAX;
    }
    Head->AvAudioElementsBytes = (uint32_t)UsedBytes;
    if (asi_dcp_av_parse_elements(
            ElemBuf + ASI_DCP_AV_OSOBJ_HDR_SIZE, (size_t)UsedBytes,
            Head->AvAudioModes, APPLE_DISPEXT_MAX_AUDIO_MODES, &ParsedCount) == ASI_DCP_AV_OK) {
        Head->AvAudioModeCount = (uint32_t)ParsedCount;
        Head->AvAudioLastError = 0;
    } else {
        Head->AvAudioModeCount = 0u;
        Head->AvAudioLastError = -3;
    }
    ExFreePoolWithTag(ElemBuf, DISPEXT_TAG);
}

static VOID DispExtAvFillInfoLocked(
    _In_ const DISPEXT_CONTEXT *Ctx,
    _In_opt_ const DISPEXT_HEAD *Head,
    _Out_ APPLE_DISPEXT_AUDIO_INFO *Info)
{
    uint32_t i;
    UNREFERENCED_PARAMETER(Ctx);
    RtlZeroMemory(Info, sizeof(*Info));
    if (Head == NULL) {
        return;
    }
    Info->Announced = Head->AvAudioAnnounced ? 1u : 0u;
    Info->Open = Head->AvAudioOpen ? 1u : 0u;
    Info->LinkStarted = Head->AvAudioLinkStarted ? 1u : 0u;
    Info->SlotIndex = Head->SlotIndex;
    Info->PortIndex = Head->PortIndex;
    Info->ConnectionCookie = Head->AvAudioConnectionCookie;
    Info->AvChannel = Head->AvAudioChannel;
    Info->CmdSetVersion = Head->AvAudioCmdVer;
    Info->ModeCount = (Head->AvAudioModeCount <= APPLE_DISPEXT_MAX_AUDIO_MODES)
                          ? Head->AvAudioModeCount
                          : APPLE_DISPEXT_MAX_AUDIO_MODES;
    Info->ElementsBytes = Head->AvAudioElementsBytes;
    Info->LastError = Head->AvAudioLastError;
    Info->AuxRxCount = Head->AvAudioRxCount;
    RtlCopyMemory(Info->ServiceName, Head->AvAudioServiceName, sizeof(Info->ServiceName));
    RtlCopyMemory(Info->ProviderClass, Head->AvAudioProviderClass, sizeof(Info->ProviderClass));
    for (i = 0u; i < Info->ModeCount; i++) {
        Info->Modes[i].SampleRate = Head->AvAudioModes[i].sample_rate;
        Info->Modes[i].SampleBits = Head->AvAudioModes[i].sample_bits;
        Info->Modes[i].Channels = Head->AvAudioModes[i].channels;
        Info->Modes[i].Reserved = 0u;
        RtlCopyMemory(Info->Modes[i].Cookie, Head->AvAudioModes[i].cookie,
                      APPLE_DISPEXT_AUDIO_COOKIE_SIZE);
    }
}

/* -------------------------------------------------------------------------
 * Scanout drawing + iBoot swap helpers
 * ------------------------------------------------------------------------- */

static VOID DispExtDrawTestPattern(
    _Out_writes_bytes_(Stride * Height) uint8_t *Buf,
    _In_ uint32_t Width,
    _In_ uint32_t Height,
    _In_ uint32_t Stride,
    _In_ uint32_t Variant)
{
    /* Classic 8-bar SMPTE BGRA (0xAARRGGBB in LE memory: B, G, R, A) */
    static const uint32_t Bars[8] = {
        0xFFEBEBEBu, /* White   */
        0xFFEBEB10u, /* Yellow  */
        0xFF10EBEBu, /* Cyan    */
        0xFF10EB10u, /* Green   */
        0xFFEB10EBu, /* Magenta */
        0xFFEB1010u, /* Red     */
        0xFF1010EBu, /* Blue    */
        0xFF101010u, /* Black   */
    };
    uint32_t y, x;
    uint32_t BarHeight = (Height * 3u) / 4u;

    for (y = 0; y < Height; y++) {
        uint32_t *Row = (uint32_t *)(Buf + (size_t)y * Stride);
        for (x = 0; x < Width; x++) {
            uint32_t Px;
            if (y < BarHeight) {
                uint32_t idx = ((x * 8u) / Width + Variant) & 7u;
                Px = Bars[idx];
            } else {
                uint8_t r = (uint8_t)((x * 255u) / (Width ? Width : 1u));
                uint8_t g = (uint8_t)(((y - BarHeight) * 255u) / ((Height - BarHeight) ? (Height - BarHeight) : 1u));
                uint8_t b = (uint8_t)(255u - r);
                Px = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
            }
            Row[x] = Px;
        }
    }
    DispExtDrainWriteCombine();
}

/* -------------------------------------------------------------------------
 * EP 0x37 DCPEP / IOMFB V13.5 platform glue (T6000 dcpext0/dcpext1)
 * ------------------------------------------------------------------------- */

static __forceinline struct ntasi_dart_handoff_runtime *DispExtPiodmaMapRuntime(
    _In_ PDISPEXT_HEAD Head)
{
    return Head->PiodmaSharedRoot ? &Head->DispDart.Runtime : &Head->PiodmaDart.Runtime;
}

static DISPEXT_IOMFB_MAPPING *DispExtIomfbFindSlot(_In_ PDISPEXT_HEAD Head)
{
    uint32_t i;
    if (Head->IomfbMappings == NULL) {
        return NULL;
    }
    for (i = 0u; i < DISPEXT_IOMFB_MAPPING_CAPACITY; i++) {
        if (!Head->IomfbMappings[i].Used) {
            return &Head->IomfbMappings[i];
        }
    }
    return NULL;
}

static int DispExtIomfbOpsCall(
    void *Opaque, const char Tag[4], const void *Input, uint32_t InputLen,
    uint32_t OutputLen, uint8_t *Output, size_t OutputCapacity)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    return (asi_dcp_dcpep_runtime_call(
                &Head->Dcpep, Tag, Input, InputLen, OutputLen, Output, OutputCapacity) ==
            ASI_DCP_DCPEP_RUNTIME_OK) ? 0 : -1;
}

static int DispExtIomfbOpsAllocMap(
    void *Opaque, uint64_t Size, uint64_t *Dva, void **Cookie)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    DISPEXT_IOMFB_MAPPING *Slot;
    uint8_t *Va = NULL;
    uint64_t *Phys = NULL;
    size_t Pages = 0u, Rounded = 0u;
    uint64_t Iova = 0u;
    int MapRc;

    if (Head == NULL || Dva == NULL || Cookie == NULL || Size == 0u ||
        Size > ((uint64_t)SIZE_MAX - (NTASI_DART_PAGE_SIZE - 1u))) {
        return -1;
    }
    Slot = DispExtIomfbFindSlot(Head);
    if (Slot == NULL) {
        return -1;
    }
    if (DispExtAllocContigPages((size_t)Size, MmNonCached, &Va, &Phys, &Pages, &Rounded) != 0) {
        return -1;
    }
    if (Head->PiodmaReady) {
        MapRc = ntasi_dart_handoff_find_common_range(
            &Head->DcpDart.Runtime, DispExtPiodmaMapRuntime(Head), Pages, &Iova);
        if (MapRc == NTASI_DART_HANDOFF_OK) {
            MapRc = ntasi_dart_handoff_map_pages_at(&Head->DcpDart.Runtime, Iova, Phys, Pages);
        }
    } else {
        MapRc = ntasi_dart_handoff_map_pages(&Head->DcpDart.Runtime, Phys, Pages, &Iova);
    }
    if (MapRc != NTASI_DART_HANDOFF_OK) {
        if (MapRc == NTASI_DART_HANDOFF_ERR_INVALIDATE) {
            Slot->Used = TRUE;
            Slot->IsAllocation = TRUE;
            Slot->PiodmaMapped = FALSE;
            Slot->CpuVa = Va;
            Slot->PhysPages = Phys;
            Slot->PageCount = Pages;
            Slot->Iova = Iova;
            Slot->MappedLength = (uint64_t)Rounded;
        } else {
            DispExtFreeContigPages(Va, Phys, Pages);
        }
        return -1;
    }
    Slot->Used = TRUE;
    Slot->IsAllocation = TRUE;
    Slot->PiodmaMapped = FALSE;
    Slot->CpuVa = Va;
    Slot->PhysPages = Phys;
    Slot->PageCount = Pages;
    Slot->Iova = Iova;
    Slot->MappedLength = (uint64_t)Rounded;
    *Dva = Iova;
    *Cookie = Slot;
    return 0;
}

static int DispExtIomfbOpsMapPhysical(
    void *Opaque, uint64_t Physical, uint64_t Size, uint64_t *Dva, void **Cookie)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    DISPEXT_IOMFB_MAPPING *Slot;
    uint64_t *Pages = NULL;
    uint64_t Aligned, PageCount, i, Iova = 0u;
    int MapRc;

    if (Head == NULL || Dva == NULL || Cookie == NULL || Size == 0u ||
        (Physical & (NTASI_DART_PAGE_SIZE - 1u)) != 0u) {
        return -1;
    }
    Slot = DispExtIomfbFindSlot(Head);
    if (Slot == NULL) {
        return -1;
    }
    Aligned = (Size + (NTASI_DART_PAGE_SIZE - 1u)) & ~((uint64_t)NTASI_DART_PAGE_SIZE - 1u);
    PageCount = Aligned / NTASI_DART_PAGE_SIZE;
    if (PageCount == 0u || PageCount > (uint64_t)SIZE_MAX / sizeof(uint64_t)) {
        return -1;
    }
    Pages = (uint64_t *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, (SIZE_T)(PageCount * sizeof(uint64_t)), DISPEXT_TAG);
    if (Pages == NULL) {
        return -1;
    }
    for (i = 0u; i < PageCount; i++) {
        Pages[i] = Physical + i * NTASI_DART_PAGE_SIZE;
    }
    MapRc = ntasi_dart_handoff_map_pages(&Head->DcpDart.Runtime, Pages, (size_t)PageCount, &Iova);
    ExFreePoolWithTag(Pages, DISPEXT_TAG);
    if (MapRc != NTASI_DART_HANDOFF_OK) {
        if (MapRc == NTASI_DART_HANDOFF_ERR_INVALIDATE) {
            Slot->Used = TRUE;
            Slot->IsAllocation = FALSE;
            Slot->PiodmaMapped = FALSE;
            Slot->CpuVa = NULL;
            Slot->PhysPages = NULL;
            Slot->PageCount = 0u;
            Slot->Iova = Iova;
            Slot->MappedLength = Aligned;
        }
        return -1;
    }
    Slot->Used = TRUE;
    Slot->IsAllocation = FALSE;
    Slot->PiodmaMapped = FALSE;
    Slot->CpuVa = NULL;
    Slot->PhysPages = NULL;
    Slot->PageCount = 0u;
    Slot->Iova = Iova;
    Slot->MappedLength = Aligned;
    *Dva = Iova;
    *Cookie = Slot;
    return 0;
}

static int DispExtIomfbOpsMapPiodma(
    void *Opaque, void *Cookie, uint64_t Dva, uint64_t *PiodmaDva)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    DISPEXT_IOMFB_MAPPING *Slot = (DISPEXT_IOMFB_MAPPING *)Cookie;
    int MapRc;

    if (Head == NULL || Slot == NULL || !Slot->Used || PiodmaDva == NULL ||
        !Head->PiodmaReady || !Slot->IsAllocation || Slot->Iova != Dva) {
        return -1;
    }
    if (Slot->PiodmaMapped) {
        *PiodmaDva = Slot->Iova;
        return 0;
    }
    MapRc = ntasi_dart_handoff_map_pages_at(
        DispExtPiodmaMapRuntime(Head), Slot->Iova, Slot->PhysPages, Slot->PageCount);
    if (MapRc != NTASI_DART_HANDOFF_OK) {
        return -1;
    }
    Slot->PiodmaMapped = TRUE;
    if (Head->PiodmaSharedRoot && AppleDisplayDartPlatformInvalidate(&Head->PiodmaDart) != 0) {
        return -1;
    }
    *PiodmaDva = Slot->Iova;
    return 0;
}

static void DispExtIomfbOpsUnmapPiodma(void *Opaque, void *Cookie)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    DISPEXT_IOMFB_MAPPING *Slot = (DISPEXT_IOMFB_MAPPING *)Cookie;

    if (Head == NULL || Slot == NULL || !Slot->Used || !Slot->PiodmaMapped || !Head->PiodmaReady) {
        return;
    }
    if (ntasi_dart_handoff_unmap(
            DispExtPiodmaMapRuntime(Head), Slot->Iova, Slot->MappedLength) == NTASI_DART_HANDOFF_OK) {
        Slot->PiodmaMapped = FALSE;
        if (Head->PiodmaSharedRoot) {
            (void)AppleDisplayDartPlatformInvalidate(&Head->PiodmaDart);
        }
    }
}

static void DispExtIomfbOpsReleaseMapping(void *Opaque, void *Cookie)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    DISPEXT_IOMFB_MAPPING *Slot = (DISPEXT_IOMFB_MAPPING *)Cookie;

    if (Head == NULL || Slot == NULL || !Slot->Used) {
        return;
    }
    if (Slot->PiodmaMapped) {
        DispExtIomfbOpsUnmapPiodma(Opaque, Cookie);
        if (Slot->PiodmaMapped) {
            return;
        }
    }
    if (ntasi_dart_handoff_unmap(
            &Head->DcpDart.Runtime, Slot->Iova, Slot->MappedLength) != NTASI_DART_HANDOFF_OK) {
        return;
    }
    if (Slot->IsAllocation && Slot->CpuVa != NULL) {
        DispExtFreeContigPages(Slot->CpuVa, Slot->PhysPages, Slot->PageCount);
    }
    RtlZeroMemory(Slot, sizeof(*Slot));
}

static uint64_t DispExtIomfbOpsWallClockMs(void *Opaque)
{
    ULONG64 Now = 0ULL;
    UNREFERENCED_PARAMETER(Opaque);
    KeQuerySystemTime((PLARGE_INTEGER)&Now);
    return (uint64_t)Now / 10000ULL - UINT64_C(11644473600000);
}

static int DispExtIomfbOpsChunkAlloc(void *Opaque, size_t Size, void **Buffer)
{
    UNREFERENCED_PARAMETER(Opaque);
    if (Buffer == NULL || Size == 0u) {
        return -1;
    }
    *Buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, Size, DISPEXT_TAG);
    return (*Buffer != NULL) ? 0 : -1;
}

static void DispExtIomfbOpsChunkFree(void *Opaque, void *Buffer)
{
    UNREFERENCED_PARAMETER(Opaque);
    if (Buffer != NULL) {
        ExFreePoolWithTag(Buffer, DISPEXT_TAG);
    }
}

static const struct asi_dcp_iomfb_ops g_DispExtIomfbOps = {
    DispExtIomfbOpsCall,
    DispExtIomfbOpsAllocMap,
    DispExtIomfbOpsMapPhysical,
    DispExtIomfbOpsReleaseMapping,
    DispExtIomfbOpsMapPiodma,
    DispExtIomfbOpsUnmapPiodma,
    DispExtIomfbOpsWallClockMs,
    DispExtIomfbOpsChunkAlloc,
    DispExtIomfbOpsChunkFree,
    NULL
};

static uint64_t DispExtDcpepNowUs(void *Opaque)
{
    UNREFERENCED_PARAMETER(Opaque);
    return (uint64_t)DispExtNowUs();
}

static int DispExtDcpepPump(void *Opaque)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    if (Head->DcpepPumpSpin) {
        KeStallExecutionProcessor(10u);
    } else if (Head->FastPollMode) {
        if (Head->Ctx != NULL && Head->Ctx->PollTimer != NULL &&
            KeGetCurrentIrql() == PASSIVE_LEVEL) {
            LARGE_INTEGER Due;
            EXT_SET_PARAMETERS TimerParams;
            Due.QuadPart = -1000LL; /* 100 us high-resolution wait */
            ExInitializeSetTimerParameters(&TimerParams);
            TimerParams.NoWakeTolerance = 0;
            KeClearEvent(&Head->Ctx->PollEvent);
            if (!ExSetTimer(Head->Ctx->PollTimer, Due.QuadPart, 0, &TimerParams)) {
                (VOID)KeWaitForSingleObject(&Head->Ctx->PollEvent, Executive, KernelMode, FALSE, NULL);
                (VOID)ExCancelTimer(Head->Ctx->PollTimer, NULL);
            } else {
                (VOID)ExCancelTimer(Head->Ctx->PollTimer, NULL);
                KeStallExecutionProcessor(50u);
            }
        } else {
            KeStallExecutionProcessor(50u);
        }
    } else {
        DispExtSleepMs(1u);
    }
    return 0;
}

static int DispExtDcpepOtherApp(void *Opaque, const struct ntasi_asc_message *Msg)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;
    DispExtRouteOtherAppMsg(Head, Msg);
    return 0;
}

static int DispExtDcpepCallback(
    void *Opaque, const char Tag[4], const uint8_t *Input, uint32_t InputLen,
    uint8_t *Output, uint32_t OutputLen)
{
    PDISPEXT_HEAD Head = (PDISPEXT_HEAD)Opaque;

    Head->IomfbLastCbTags[Head->IomfbLastCbCount & 7u] =
        (uint32_t)(uint8_t)Tag[0] |
        ((uint32_t)(uint8_t)Tag[1] << 8) |
        ((uint32_t)(uint8_t)Tag[2] << 16) |
        ((uint32_t)(uint8_t)Tag[3] << 24);
    Head->IomfbLastCbCount++;

    if (memcmp(Tag, ASI_DCPEP_CB_SWAP_COMPLETE_TAG, 4) == 0) {
        struct asi_dcpep_swap_complete Parsed;
        if (asi_dcpep_swap_complete_parse(Input, InputLen, &Parsed) == ASI_DCPEP_OK) {
            Head->IomfbD589Count++;
            Head->IomfbD589InLen = InputLen;
            Head->IomfbLastSwapId = Parsed.swap_id;
            if (Head->IomfbPendingSwapId != 0u && Parsed.swap_id == Head->IomfbPendingSwapId) {
                Head->IomfbSwapDoneSeen = TRUE;
                Head->IomfbPendingSwapId = 0u;
            }
            return 0;
        }
        return -1;
    }
    if (memcmp(Tag, ASI_DCPEP_CB_SWAP_ABORT_TAG, 4) == 0) {
        uint32_t AbortId = 0u;
        if (asi_dcpep_swap_abort_parse(Input, InputLen, &AbortId) == ASI_DCPEP_OK) {
            Head->IomfbD592Count++;
            if (Head->IomfbPendingSwapId != 0u && AbortId == Head->IomfbPendingSwapId) {
                Head->IomfbSwapAbortSeen = TRUE;
                Head->IomfbPendingSwapId = 0u;
            }
            return 0;
        }
        return -1;
    }
    if (Head->IomfbClientActive) {
        return (asi_dcp_iomfb_client_callback(
                    &Head->Iomfb, Tag, Input, InputLen, Output, OutputLen) == ASI_DCP_IOMFB_OK)
                   ? 0
                   : -1;
    }
    return -1;
}

static const struct asi_dcp_dcpep_runtime_ops g_DispExtDcpepOps = {
    DispExtDcpepPump,
    DispExtDcpepOtherApp,
    DispExtDcpepCallback,
    DispExtDcpepNowUs
};

static VOID DispExtIomfbSettleAfterFailedOpen(_Inout_ PDISPEXT_HEAD Head)
{
    uint64_t DeadlineUs = (uint64_t)DispExtNowUs() + DISPEXT_IOMFB_SETTLE_BUDGET_US;
    uint32_t QuietPolls = 0u;

    while (QuietPolls < DISPEXT_IOMFB_SETTLE_QUIET_POLLS) {
        int Rc;
        if ((uint64_t)DispExtNowUs() >= DeadlineUs) {
            break;
        }
        Rc = asi_dcp_dcpep_runtime_poll(&Head->Dcpep);
        if (Rc == ASI_DCP_DCPEP_RUNTIME_NO_MESSAGE) {
            QuietPolls++;
            DispExtSleepMs(1u);
            continue;
        }
        if (Rc < 0) {
            break;
        }
        QuietPolls = 0u;
    }
}

static VOID DispExtIomfbBringUp(_Inout_ PDISPEXT_CONTEXT Ctx, _Inout_ PDISPEXT_HEAD Head)
{
    struct asi_dcp_iomfb_reg Regs[ASI_DCP_IOMFB_MAX_DISP_REGISTERS];
    uint32_t BwOff;
    uint32_t SavedQuiet;
    uint64_t StartUs, EndUs;
    int Rc;
    NTSTATUS Status;

    if (Ctx->IomfbDisabledAfterCrash ||
        Ctx->ChipId != 0x6000u ||
        Head->IbootWireV2 ||
        (Head->RtkitEndpointsMask & (UINT64_C(1) << ASI_DCPEP_ENDPOINT)) == 0u ||
        Head->DcpepReady ||
        Head->IomfbBringUpFailed) {
        return;
    }

    if (Head->DcpepShmem.CpuVa == NULL) {
        Status = DispExtAllocAndMapDmaBuf(
            &Head->DcpDart.Runtime, ASI_DCPEP_SHMEM_SIZE, MmNonCached, &Head->DcpepShmem);
        if (!NT_SUCCESS(Status)) {
            Head->IomfbInitRc = (int32_t)Status;
            Head->IomfbBringUpFailed = TRUE;
            return;
        }
    }
    if (Head->IomfbMappings == NULL) {
        Head->IomfbMappings = (DISPEXT_IOMFB_MAPPING *)ExAllocatePool2(
            POOL_FLAG_NON_PAGED,
            (SIZE_T)DISPEXT_IOMFB_MAPPING_CAPACITY * sizeof(DISPEXT_IOMFB_MAPPING),
            DISPEXT_TAG);
        if (Head->IomfbMappings == NULL) {
            Head->IomfbInitRc = (int32_t)STATUS_INSUFFICIENT_RESOURCES;
            Head->IomfbBringUpFailed = TRUE;
            return;
        }
    }
    if (Head->IomfbA408InBuf == NULL) {
        Head->IomfbA408InBuf = (uint8_t *)ExAllocatePool2(
            POOL_FLAG_NON_PAGED, ASI_DCPEP_SWAP_SUBMIT_V13_5_INPUT_SIZE, DISPEXT_TAG);
        if (Head->IomfbA408InBuf == NULL) {
            Head->IomfbInitRc = (int32_t)STATUS_INSUFFICIENT_RESOURCES;
            Head->IomfbBringUpFailed = TRUE;
            return;
        }
    }

    Rc = ntasi_rtkit_runtime_start_endpoint(&Head->Rtkit.rtkit, ASI_DCPEP_ENDPOINT);
    if (Rc != NTASI_RTKIT_RUNTIME_OK) {
        Head->IomfbInitRc = Rc;
        Head->IomfbBringUpFailed = TRUE;
        return;
    }

    Rc = asi_dcp_dcpep_runtime_init(
        &Head->Dcpep, &Head->Rtkit.rtkit,
        Head->DcpepShmem.CpuVa, ASI_DCPEP_SHMEM_SIZE, Head->DcpepShmem.Iova,
        &g_DispExtDcpepOps, Head);
    if (Rc != ASI_DCP_DCPEP_RUNTIME_OK) {
        Head->IomfbInitRc = Rc;
        Head->IomfbBringUpFailed = TRUE;
        return;
    }

    Rc = asi_dcp_dcpep_runtime_initialize(&Head->Dcpep);
    Head->IomfbInitRc = Rc;
    if (Rc != ASI_DCP_DCPEP_RUNTIME_OK) {
        Head->IomfbBringUpFailed = TRUE;
        return;
    }
    Head->DcpepReady = TRUE;

    RtlZeroMemory(Regs, sizeof(Regs));
    if (Head->SlotIndex == 0u) {
        Regs[0].base = UINT64_C(0x288000000); Regs[0].length = 0x3000000u;
        Regs[1].base = UINT64_C(0x289320000); Regs[1].length = 0x4000u;
        Regs[2].base = UINT64_C(0x289344000); Regs[2].length = 0x4000u;
        Regs[3].base = UINT64_C(0x289800000); Regs[3].length = 0x800000u;
        BwOff = 0x990u;
    } else {
        Regs[0].base = UINT64_C(0x28B000000); Regs[0].length = 0x3000000u;
        Regs[1].base = UINT64_C(0x28C320000); Regs[1].length = 0x4000u;
        Regs[2].base = UINT64_C(0x28C344000); Regs[2].length = 0x4000u;
        Regs[3].base = UINT64_C(0x28C800000); Regs[3].length = 0x800000u;
        BwOff = 0x998u;
    }
    Regs[4].base = DISPEXT_IOMFB_PMGR_DCP_PA;
    Regs[4].length = DISPEXT_IOMFB_PMGR_DCP_SIZE;

    Rc = asi_dcp_iomfb_client_init(
        &Head->Iomfb, ASI_DCP_IOMFB_FW_V13_5, &g_DispExtIomfbOps, Head,
        Regs, 5u, 4u, BwOff, false);
    if (Rc != ASI_DCP_IOMFB_OK) {
        Head->IomfbOpenRc = Rc;
        Head->IomfbBringUpFailed = TRUE;
        return;
    }

    SavedQuiet = Head->Dcpep.call_quiet_poll_limit;
    Head->Dcpep.call_quiet_poll_limit = DISPEXT_IOMFB_OPEN_QUIET_POLLS;
    StartUs = (uint64_t)DispExtNowUs();
    Head->Dcpep.call_deadline_us = StartUs + DISPEXT_IOMFB_OPEN_DEADLINE_US;
    Head->IomfbClientActive = TRUE;
    Head->DcpepPumpSpin = TRUE;

    Rc = asi_dcp_iomfb_client_open(&Head->Iomfb);

    Head->DcpepPumpSpin = FALSE;
    Head->Dcpep.call_deadline_us = 0ULL;
    Head->Dcpep.call_quiet_poll_limit = SavedQuiet;
    EndUs = (uint64_t)DispExtNowUs();
    Head->IomfbOpenElapsedMs = (EndUs > StartUs) ? (uint32_t)((EndUs - StartUs) / 1000ULL) : 0u;
    Head->IomfbOpenRc = Rc;

    if (Rc == ASI_DCP_IOMFB_OK) {
        Head->IomfbOpen = TRUE;
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
                   "AppleDisplayExt: IOMFB EP 0x37 open OK on slot=%u (%ums, cbs=%u, piodma=%u/%u)\n",
                   Head->SlotIndex, Head->IomfbOpenElapsedMs,
                   Head->Dcpep.callbacks_seen, Head->Iomfb.piodma_requests, Head->Iomfb.piodma_rejects);
    } else {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_WARNING_LEVEL,
                   "AppleDisplayExt: IOMFB EP 0x37 open FAILED rc=%d step=%u boot1=%u/%d; falling back to iBoot\n",
                   Rc, Head->Iomfb.open_step, Head->Iomfb.boot1_step, Head->Iomfb.boot1_status);
        DispExtIomfbSettleAfterFailedOpen(Head);
        Head->IomfbBringUpFailed = TRUE;
    }
}

static NTSTATUS DispExtIomfbWaitInFlightLocked(
    _Inout_ PDISPEXT_HEAD Head,
    _In_ uint64_t DeadlineBudgetUs)
{
    uint64_t EndUs;
    BOOLEAN SavedFastPoll;

    if (Head == NULL || Head->IomfbPendingSwapId == 0u) {
        return STATUS_SUCCESS;
    }
    if (!Head->IomfbOpen || Head->Dcpep.channel_dirty != 0u ||
        Head->State == APPLE_DISPEXT_STATE_ERROR) {
        Head->IomfbPendingSwapId = 0u;
        return STATUS_INVALID_DEVICE_STATE;
    }
    SavedFastPoll = Head->FastPollMode;
    Head->FastPollMode = TRUE;
    EndUs = (uint64_t)DispExtNowUs() + DeadlineBudgetUs;
    while (Head->IomfbPendingSwapId != 0u &&
           !Head->IomfbSwapAbortSeen &&
           Head->State != APPLE_DISPEXT_STATE_ERROR &&
           (uint64_t)DispExtNowUs() < EndUs) {
        int PollRc = asi_dcp_dcpep_runtime_poll(&Head->Dcpep);
        if (PollRc == ASI_DCP_DCPEP_RUNTIME_NO_MESSAGE) {
            (void)DispExtDcpepPump(Head);
        } else if (PollRc < 0) {
            break;
        }
    }
    Head->FastPollMode = SavedFastPoll;
    if (Head->IomfbPendingSwapId != 0u) {
        Head->IomfbPendingSwapId = 0u;
        return STATUS_IO_TIMEOUT;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DispExtIomfbDoSwapIova(
    _Inout_ PDISPEXT_CONTEXT Ctx,
    _Inout_ PDISPEXT_HEAD Head,
    _In_ uint64_t SurfaceIova,
    _In_ uint32_t Width,
    _In_ uint32_t Height,
    _In_ uint32_t Stride,
    _In_ BOOLEAN HdrActive,
    _In_ BOOLEAN IsProbe,
    _In_ BOOLEAN WaitForD589,
    _In_ uint64_t DeadlineBudgetUs,
    _Out_opt_ uint32_t *OutSwapId)
{
    uint8_t A407In[ASI_DCPEP_SWAP_START_V13_5_INPUT_SIZE];
    uint8_t A407Out[ASI_DCPEP_SWAP_START_V13_5_OUTPUT_SIZE];
    uint8_t A408Out[ASI_DCPEP_SWAP_SUBMIT_V13_5_OUTPUT_SIZE];
    struct asi_dcpep_swap_submit_v13_5 Cfg;
    uint32_t SwapId = 0u, A407Ret = 0u;
    uint8_t OutBool = 0u;
    uint32_t OpaqueOut = 0u, A408Ret = 0u;
    uint64_t SavedDeadline;
    BOOLEAN SavedFastPoll;
    uint64_t EndUs;
    int Rc;

    if (OutSwapId != NULL) {
        *OutSwapId = 0u;
    }
    if (Head == NULL || !Head->IomfbOpen || Head->IomfbA408InBuf == NULL ||
        Head->Dcpep.channel_dirty != 0u || SurfaceIova == 0u ||
        Width == 0u || Height == 0u || Stride < Width * 4u) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    {
        NTSTATUS PrevSt = DispExtIomfbWaitInFlightLocked(Head, DeadlineBudgetUs);
        if (!NT_SUCCESS(PrevSt)) {
            return PrevSt;
        }
    }

    SavedDeadline = Head->Dcpep.call_deadline_us;
    SavedFastPoll = Head->FastPollMode;
    EndUs = (uint64_t)DispExtNowUs() + DeadlineBudgetUs;
    Head->Dcpep.call_deadline_us = EndUs;
    Head->FastPollMode = TRUE;

    Rc = asi_dcpep_swap_start_v13_5_pack(0u, A407In);
    if (Rc == ASI_DCPEP_OK) {
        Rc = asi_dcp_dcpep_runtime_call(
            &Head->Dcpep, "A407", A407In, sizeof(A407In),
            sizeof(A407Out), A407Out, sizeof(A407Out));
    }
    if (IsProbe) {
        Head->IomfbProbeA407Rc = Rc;
    }
    if (Rc != ASI_DCP_DCPEP_RUNTIME_OK ||
        asi_dcpep_swap_start_v13_5_response_parse(A407Out, sizeof(A407Out), &SwapId, &A407Ret) != ASI_DCPEP_OK ||
        SwapId == 0u) {
        Head->Dcpep.call_deadline_us = SavedDeadline;
        Head->FastPollMode = SavedFastPoll;
        return STATUS_IO_DEVICE_ERROR;
    }

    RtlZeroMemory(&Cfg, sizeof(Cfg));
    Cfg.swap_id = SwapId;
    Head->IomfbSurfaceIdSeq++;
    if (Head->IomfbSurfaceIdSeq == 0u) {
        Head->IomfbSurfaceIdSeq = 1u;
    }
    Cfg.surface_id = Head->IomfbSurfaceIdSeq;
    Cfg.surface_slot = DISPEXT_IOMFB_SURFACE_SLOT;
    Cfg.clear_surfaces = !Head->IomfbFirstSwapClearDone;
    Cfg.surface_iova = SurfaceIova;
    Cfg.width = Width;
    Cfg.height = Height;
    Cfg.stride = Stride;
    Cfg.use_timestamps = false;
    Cfg.use_backlight = false;
    if (HdrActive) {
        Cfg.surface_fourcc = ASI_DCPEP_FOURCC_L10R;
        Cfg.surface_xfer_func = (uint8_t)ASI_DCPEP_XFER_HDR;
        Cfg.surface_colorspace = (uint8_t)ASI_DCPEP_CS_BT2020;
    }

    Rc = asi_dcpep_swap_submit_v13_5_pack(&Cfg, Head->IomfbA408InBuf);
    if (Rc != ASI_DCPEP_OK) {
        if (IsProbe) {
            Head->IomfbProbeA408Rc = Rc;
        }
        Head->Dcpep.call_deadline_us = SavedDeadline;
        Head->FastPollMode = SavedFastPoll;
        return STATUS_INVALID_PARAMETER;
    }

    Head->IomfbPendingSwapId = SwapId;
    Head->IomfbSwapDoneSeen = FALSE;
    Head->IomfbSwapAbortSeen = FALSE;

    Rc = asi_dcp_dcpep_runtime_call(
        &Head->Dcpep, "A408", Head->IomfbA408InBuf, ASI_DCPEP_SWAP_SUBMIT_V13_5_INPUT_SIZE,
        sizeof(A408Out), A408Out, sizeof(A408Out));
    if (IsProbe) {
        Head->IomfbProbeA408Rc = Rc;
    }
    if (Rc != ASI_DCP_DCPEP_RUNTIME_OK) {
        Head->IomfbPendingSwapId = 0u;
        Head->Dcpep.call_deadline_us = SavedDeadline;
        Head->FastPollMode = SavedFastPoll;
        return STATUS_IO_DEVICE_ERROR;
    }
    if (asi_dcpep_swap_submit_v13_5_response_parse(
            A408Out, sizeof(A408Out), &OutBool, &OpaqueOut, &A408Ret) != ASI_DCPEP_OK ||
        A408Ret != 0u) {
        if (IsProbe) {
            Head->IomfbProbeA408Ret = A408Ret;
        }
        Head->IomfbPendingSwapId = 0u;
        Head->Dcpep.call_deadline_us = SavedDeadline;
        Head->FastPollMode = SavedFastPoll;
        return STATUS_IO_DEVICE_ERROR;
    }
    if (IsProbe) {
        Head->IomfbProbeA408Ret = A408Ret;
    }

    Head->Dcpep.call_deadline_us = SavedDeadline;
    if (!WaitForD589) {
        Head->FastPollMode = SavedFastPoll;
        Head->IomfbFirstSwapClearDone = TRUE;
        Head->IomfbConsecSwapFailures = 0u;
        if (OutSwapId != NULL) {
            *OutSwapId = SwapId;
        }
        Ctx->Status.SwapCount++;
        return STATUS_SUCCESS;
    }
    while (Head->IomfbPendingSwapId != 0u && !Head->IomfbSwapAbortSeen &&
           Head->State != APPLE_DISPEXT_STATE_ERROR &&
           (uint64_t)DispExtNowUs() < EndUs) {
        int PollRc = asi_dcp_dcpep_runtime_poll(&Head->Dcpep);
        if (PollRc == ASI_DCP_DCPEP_RUNTIME_NO_MESSAGE) {
            (void)DispExtDcpepPump(Head);
        } else if (PollRc < 0) {
            break;
        }
    }
    Head->FastPollMode = SavedFastPoll;
    Head->IomfbPendingSwapId = 0u;

    if (IsProbe) {
        Head->IomfbProbeD589Seen = Head->IomfbSwapDoneSeen;
    }
    if (!Head->IomfbSwapDoneSeen) {
        return STATUS_IO_TIMEOUT;
    }

    Head->IomfbFirstSwapClearDone = TRUE;
    Head->IomfbConsecSwapFailures = 0u;
    if (OutSwapId != NULL) {
        *OutSwapId = SwapId;
    }
    Ctx->Status.SwapCount++;
    return STATUS_SUCCESS;
}

static NTSTATUS DispExtIomfbDoSwap(
    _Inout_ PDISPEXT_CONTEXT Ctx,
    _Inout_ PDISPEXT_HEAD Head,
    _In_ uint32_t FbIndex,
    _In_ BOOLEAN IsProbe,
    _In_ uint64_t DeadlineBudgetUs)
{
    NTSTATUS St;
    uint32_t PrevFront;

    if (Head == NULL || FbIndex >= DISPEXT_FB_COUNT || !Head->FbMapped[FbIndex]) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    St = DispExtIomfbDoSwapIova(
        Ctx, Head, Head->FbIova[FbIndex],
        Ctx->Status.ActiveWidth, Ctx->Status.ActiveHeight, Ctx->Status.ActiveStride,
        Ctx->HdrActive, IsProbe, TRUE, DeadlineBudgetUs, NULL);
    if (!NT_SUCCESS(St)) {
        return St;
    }
    Head->ActiveNativeSlot = DISPEXT_NATIVE_SLOT_NONE;
    KeWaitForSingleObject(&Ctx->FbLock, Executive, KernelMode, FALSE, NULL);
    PrevFront = Ctx->FrontFb;
    if (PrevFront < DISPEXT_FB_COUNT) {
        Ctx->FbSupersededUs[PrevFront] = 0ULL;
    }
    Ctx->FbSupersededUs[FbIndex] = 0ULL;
    Ctx->FrontFb = FbIndex;
    KeReleaseMutex(&Ctx->FbLock, FALSE);
    return STATUS_SUCCESS;
}

static VOID DispExtIomfbProbeSwap(_Inout_ PDISPEXT_CONTEXT Ctx, _Inout_ PDISPEXT_HEAD Head, _In_ uint32_t FbIndex)
{
    NTSTATUS St;
    if (!Head->IomfbOpen || Head->IomfbBringUpFailed) {
        return;
    }
    St = DispExtIomfbDoSwap(Ctx, Head, FbIndex, TRUE, DISPEXT_IOMFB_PROBE_DEADLINE_US);
    if (NT_SUCCESS(St) && Head->IomfbProbeD589Seen && Head->IomfbProbeA408Ret == 0u) {
        Head->IomfbSwapActive = TRUE;
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
                   "AppleDisplayExt: IOMFB EP 0x37 D589 swap ACTIVE on slot=%u (d589Len=%u)\n",
                   Head->SlotIndex, Head->IomfbD589InLen);
    } else {
        Head->IomfbSwapActive = FALSE;
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_WARNING_LEVEL,
                   "AppleDisplayExt: IOMFB probe swap failed st=0x%08X a407=%d a408=%d ret=0x%X d589=%u; keeping direct scanout\n",
                   St, Head->IomfbProbeA407Rc, Head->IomfbProbeA408Rc,
                   Head->IomfbProbeA408Ret, Head->IomfbProbeD589Seen ? 1u : 0u);
    }
}

static __forceinline BOOLEAN DispExtUsesDirectScanout(_In_opt_ const DISPEXT_CONTEXT *Ctx)
{
    /*
     * Apple's T6000 dcpext1 AFKv1 iBoot firmware leaks an internal object on
     * every ASI_DCP_IB_OP_SET_SURFACE call (~0.65 us/swap linear growth until
     * RTKit panics around swap #23,522). After the initial SET_SURFACE on link
     * up or mode change, update the live WC frontbuffer directly in place
     * unless native EP 0x37 IOMFB D589 page-flipping is active.
     */
    return (Ctx != NULL &&
            Ctx->ActiveHead != NULL &&
            !Ctx->ActiveHead->IomfbSwapActive &&
            !Ctx->ActiveHead->IbootWireV2 &&
            Ctx->ChipId == 0x6000u &&
            Ctx->UseSetSurface != 0u) ? TRUE : FALSE;
}

static VOID DispExtFillIomfbInfoLocked(
    _In_ const DISPEXT_CONTEXT *Ctx,
    _In_opt_ const DISPEXT_HEAD *Head,
    _Out_ APPLE_DISPEXT_IOMFB_INFO *OutInfo)
{
    uint32_t i;
    RtlZeroMemory(OutInfo, sizeof(*OutInfo));
    OutInfo->IomfbDisabledAfterCrash = Ctx->IomfbDisabledAfterCrash ? 1u : 0u;
    OutInfo->DcpDartErr = Ctx->LastCrashDcpDartErr;
    OutInfo->DispDartErr = Ctx->LastCrashDispDartErr;
    if (Head != NULL) {
        OutInfo->Supported = (Ctx->ChipId == 0x6000u &&
                              (Head->RtkitEndpointsMask & (UINT64_C(1) << ASI_DCPEP_ENDPOINT)) != 0u) ? 1u : 0u;
        OutInfo->DcpepReady         = Head->DcpepReady ? 1u : 0u;
        OutInfo->OpenComplete       = Head->IomfbOpen ? 1u : 0u;
        OutInfo->SwapActive         = Head->IomfbSwapActive ? 1u : 0u;
        OutInfo->BringUpFailed      = Head->IomfbBringUpFailed ? 1u : 0u;
        OutInfo->OpenStep           = Head->Iomfb.open_step;
        OutInfo->Boot1Step          = Head->Iomfb.boot1_step;
        OutInfo->InitRc             = Head->IomfbInitRc;
        OutInfo->OpenRc             = Head->IomfbOpenRc;
        OutInfo->Boot1Status        = Head->Iomfb.boot1_status;
        OutInfo->OpenElapsedMs      = Head->IomfbOpenElapsedMs;
        OutInfo->CallbacksSeen      = Head->Dcpep.callbacks_seen;
        OutInfo->CallbacksUnknown   = Head->Iomfb.callbacks_unknown;
        OutInfo->LastUnknownCb      = Head->Iomfb.last_unknown_id;
        OutInfo->PiodmaRequests     = Head->Iomfb.piodma_requests;
        OutInfo->PiodmaRejects      = Head->Iomfb.piodma_rejects;
        OutInfo->ProbeA407Rc        = Head->IomfbProbeA407Rc;
        OutInfo->ProbeA408Rc        = Head->IomfbProbeA408Rc;
        OutInfo->ProbeA408Ret       = Head->IomfbProbeA408Ret;
        OutInfo->ProbeD589Seen      = Head->IomfbProbeD589Seen ? 1u : 0u;
        OutInfo->D589Count          = Head->IomfbD589Count;
        OutInfo->D592Count          = Head->IomfbD592Count;
        OutInfo->D589InLen          = Head->IomfbD589InLen;
        OutInfo->LastSwapId         = Head->IomfbLastSwapId;
        OutInfo->PiodmaSharedRoot   = Head->PiodmaSharedRoot ? 1u : 0u;
        OutInfo->ConsecSwapFailures = Head->IomfbConsecSwapFailures;
        OutInfo->FallbackCount      = Head->IomfbFallbackCount;
        OutInfo->PiodmaReady        = Head->PiodmaReady ? 1u : 0u;
        OutInfo->MemdescAllocs      = Head->Iomfb.memdesc_allocs;
        OutInfo->LastCbCount        = Head->IomfbLastCbCount;
        for (i = 0u; i < 8u; i++) {
            OutInfo->LastCbTags[i] = Head->IomfbLastCbTags[i];
        }
        if (Head->IomfbSwapActive) {
            OutInfo->ActiveSwapPath = APPLE_DISPEXT_SWAP_PATH_IOMFB;
        } else if (DispExtUsesDirectScanout(Ctx)) {
            OutInfo->ActiveSwapPath = APPLE_DISPEXT_SWAP_PATH_DIRECT;
        } else {
            OutInfo->ActiveSwapPath = APPLE_DISPEXT_SWAP_PATH_IBOOT;
        }
    }
}

static NTSTATUS DispExtSwapBuffer(
    _Inout_ PDISPEXT_CONTEXT Ctx,
    _Inout_ PDISPEXT_HEAD Head,
    _In_ uint32_t FbIndex)
{
    uint8_t Req[256];
    uint8_t Resp[128];
    size_t ReqLen = 0, RespLen = 0;
    uint8_t Layer[ASI_DCP_LAYER_SIZE];
    uint8_t Src[ASI_DCP_RECT_SIZE];
    uint8_t Dst[ASI_DCP_RECT_SIZE];
    uint32_t SwapId = 0;
    uint32_t PrevFront = Ctx->FrontFb;
    int rc;

    if (Head == NULL || FbIndex >= DISPEXT_FB_COUNT || !Head->FbMapped[FbIndex]) {
        return STATUS_INVALID_PARAMETER;
    }

    if (Head->IomfbSwapActive) {
        NTSTATUS IomfbSt = DispExtIomfbDoSwap(
            Ctx, Head, FbIndex, FALSE, DISPEXT_IOMFB_SWAP_DEADLINE_US);
        if (NT_SUCCESS(IomfbSt)) {
            return STATUS_SUCCESS;
        }
        Head->IomfbConsecSwapFailures++;
        if (Head->IomfbConsecSwapFailures < 3u && Head->Dcpep.channel_dirty == 0u) {
            return IomfbSt;
        }
        /* Fail-closed watchdog: revert cleanly to iBoot direct scanout. */
        Head->IomfbFallbackCount++;
        Head->IomfbSwapActive = FALSE;
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_WARNING_LEVEL,
                   "AppleDisplayExt: IOMFB swap fallback #%u (st=0x%08X fails=%u dirty=%u)\n",
                   Head->IomfbFallbackCount, IomfbSt, Head->IomfbConsecSwapFailures,
                   Head->Dcpep.channel_dirty);
    }

    uint32_t Fmt = Ctx->LayerFmt ? Ctx->LayerFmt : ASI_DCP_FMT_BGRA;
    uint32_t Cs  = Ctx->LayerFmt ? Ctx->LayerColorspace : 2u;
    uint32_t Eotf = Ctx->LayerEotf ? Ctx->LayerEotf : ASI_DCP_EOTF_GAMMA_SDR;

    if (Ctx->UseSetSurface || Head->IbootWireV2) {
        ReqLen = asi_dcp_ib_set_surface_pack(
            Head->FbIova[FbIndex],
            Ctx->Status.ActiveStride,
            ASI_DCP_ADDR_PLANAR,
            Ctx->Status.ActiveWidth,
            Ctx->Status.ActiveHeight,
            Fmt,
            Cs,
            Eotf,
            ASI_DCP_XFRM_NONE,
            Req);
        rc = DispExtIbootCmd(
            Head, ASI_DCP_IB_OP_SET_SURFACE, Req, ReqLen, NULL, 0u, NULL, TRUE);
        if (rc != ASI_DCP_IBOOT_RUNTIME_OK) {
            Ctx->Status.LastError = rc;
            return STATUS_IO_DEVICE_ERROR;
        }
        KeWaitForSingleObject(&Ctx->FbLock, Executive, KernelMode, FALSE, NULL);
        PrevFront = Ctx->FrontFb;
        if (PrevFront < DISPEXT_FB_COUNT && PrevFront != FbIndex) {
            Ctx->FbSupersededUs[PrevFront] = DispExtNowUs();
        }
        Ctx->FbSupersededUs[FbIndex] = 0ULL;
        Ctx->FrontFb = FbIndex;
        KeReleaseMutex(&Ctx->FbLock, FALSE);
        Head->ActiveNativeSlot = DISPEXT_NATIVE_SLOT_NONE;
        Ctx->Status.SwapCount++;
        return STATUS_SUCCESS;
    }

    /* 1. SWAP_BEGIN */
    ReqLen = asi_dcp_ib_swap_begin_pack(Req);
    rc = DispExtIbootCmd(
        Head, ASI_DCP_IB_OP_SWAP_BEGIN, Req, ReqLen, Resp, sizeof(Resp), &RespLen, FALSE);
    if (rc != ASI_DCP_IBOOT_RUNTIME_OK) {
        Ctx->Status.LastError = rc;
        return STATUS_IO_DEVICE_ERROR;
    }
    if (RespLen >= ASI_DCP_IB_RXHDR_SIZE + ASI_DCP_SWAP_START_RESP_SIZE) {
        (void)asi_dcp_ib_swap_begin_parse(
            Resp + ASI_DCP_IB_RXHDR_SIZE, RespLen - ASI_DCP_IB_RXHDR_SIZE, &SwapId);
    }

    /* 2. SWAP_SET_LAYER (v13.3+ 216-byte layout) */
    asi_dcp_layer_pack(
        Head->FbIova[FbIndex],
        Ctx->Status.ActiveStride,
        ASI_DCP_ADDR_PLANAR,
        Ctx->Status.ActiveWidth,
        Ctx->Status.ActiveHeight,
        Fmt,
        Cs,
        Eotf,
        ASI_DCP_XFRM_NONE,
        Layer);
    asi_dcp_rect_pack(Ctx->Status.ActiveWidth, Ctx->Status.ActiveHeight, 0u, 0u, Src);
    asi_dcp_rect_pack(Ctx->Status.ActiveWidth, Ctx->Status.ActiveHeight, 0u, 0u, Dst);

    rc = asi_dcp_ib_swap_set_layer_pack(TRUE, 0u, Layer, Src, Dst, Req, sizeof(Req), &ReqLen);
    if (rc != ASI_DCP_OK) {
        Ctx->Status.LastError = rc;
        return STATUS_INVALID_PARAMETER;
    }
    RespLen = 0;
    rc = DispExtIbootCmd(
        Head, ASI_DCP_IB_OP_SWAP_SET_LAYER, Req, ReqLen, Resp, sizeof(Resp), &RespLen, FALSE);
    if (rc != ASI_DCP_IBOOT_RUNTIME_OK) {
        Ctx->Status.LastError = rc;
        return STATUS_IO_DEVICE_ERROR;
    }

    /* 3. SWAP_END */
    ReqLen = asi_dcp_ib_swap_end_pack(Req);
    RespLen = 0;
    rc = DispExtIbootCmd(
        Head, ASI_DCP_IB_OP_SWAP_END, Req, ReqLen, Resp, sizeof(Resp), &RespLen, FALSE);
    if (rc != ASI_DCP_IBOOT_RUNTIME_OK) {
        Ctx->Status.LastError = rc;
        return STATUS_IO_DEVICE_ERROR;
    }

    KeWaitForSingleObject(&Ctx->FbLock, Executive, KernelMode, FALSE, NULL);
    PrevFront = Ctx->FrontFb;
    if (PrevFront < DISPEXT_FB_COUNT && PrevFront != FbIndex) {
        Ctx->FbSupersededUs[PrevFront] = DispExtNowUs();
    }
    Ctx->FbSupersededUs[FbIndex] = 0ULL;
    Ctx->FrontFb = FbIndex;
    KeReleaseMutex(&Ctx->FbLock, FALSE);
    Head->ActiveNativeSlot = DISPEXT_NATIVE_SLOT_NONE;
    Ctx->Status.SwapCount++;
    return STATUS_SUCCESS;
}

/* -------------------------------------------------------------------------
 * Multi-SoC hardware discovery (PnP _CRS -> live Aura EL2 ADT -> T8142 fallback)
 * ------------------------------------------------------------------------- */

static BOOLEAN DispExtMatchIndexedNode(
    const char *Name,
    uint32_t NameLen,
    const char *Prefix,
    uint32_t *OutIndex)
{
    size_t pLen = strlen(Prefix);
    uint32_t actualLen = 0;

    while (actualLen < NameLen && Name[actualLen] != '\0') {
        actualLen++;
    }
    if (actualLen < pLen) {
        return FALSE;
    }
    if (memcmp(Name, Prefix, pLen) != 0) {
        return FALSE;
    }
    if (actualLen == pLen) {
        /* Unindexed node (e.g. /arm-io/dcpext, /arm-io/dart-dcpext on M1/M2/M3) -> slot 0 */
        *OutIndex = 0u;
        return TRUE;
    }
    if (actualLen == pLen + 1u && Name[pLen] >= '0' && Name[pLen] < (char)('0' + DISPEXT_ADT_MAX_SLOTS)) {
        *OutIndex = (uint32_t)(Name[pLen] - '0');
        return TRUE;
    }
    return FALSE;
}

static uint64_t DispExtTranslateArmIoBus(const DISPEXT_ADT_SCAN *Scan, uint64_t BusAddr)
{
    uint32_t i;
    for (i = 0; i < Scan->RangeCount; i++) {
        uint64_t start = Scan->Ranges[i].BusAddr;
        uint64_t size  = Scan->Ranges[i].Size;
        if (BusAddr >= start && (BusAddr - start) < size) {
            return Scan->Ranges[i].ParentAddr + (BusAddr - start);
        }
    }
    return BusAddr;
}

static int DispExtAdtScanCallback(
    const char *const *Path,
    const uint32_t *PathLen,
    uint32_t Depth,
    const char *PropName,
    const uint8_t *PropVal,
    uint32_t PropSize,
    uint32_t PropRawSize,
    void *UserCtx)
{
    DISPEXT_ADT_SCAN *Scan = (DISPEXT_ADT_SCAN *)UserCtx;
    uint32_t slot = 0;
    (void)PropRawSize;

    if (Depth == 1u && AppleAdtStrEq(Path[1], PathLen[1], "arm-io")) {
        if (AppleAdtStrEq(PropName, 32u, "ranges") && PropSize >= 24u) {
            uint32_t n = PropSize / 24u;
            uint32_t i;
            if (n > DISPEXT_ADT_MAX_RANGES) n = DISPEXT_ADT_MAX_RANGES;
            Scan->RangeCount = n;
            for (i = 0; i < n; i++) {
                const uint8_t *e = PropVal + (size_t)i * 24u;
                Scan->Ranges[i].BusAddr    = AppleAdtRd64(e + 0u);
                Scan->Ranges[i].ParentAddr = AppleAdtRd64(e + 8u);
                Scan->Ranges[i].Size       = AppleAdtRd64(e + 16u);
            }
        }
        return 1;
    }

    if (Depth < 2u || !AppleAdtStrEq(Path[1], PathLen[1], "arm-io")) {
        return 1;
    }

    if (Depth == 2u) {
        if (DispExtMatchIndexedNode(Path[2], PathLen[2], "dcpext", &slot)) {
            if (AppleAdtStrEq(PropName, 32u, "reg") && PropSize >= 16u) {
                Scan->Slots[slot].CoprocBus  = AppleAdtRd64(PropVal + 0u);
                Scan->Slots[slot].CoprocSize = AppleAdtRd64(PropVal + 8u);
                Scan->Slots[slot].HasCoproc  = TRUE;
            }
        } else if (DispExtMatchIndexedNode(Path[2], PathLen[2], "dart-dcpext", &slot)) {
            if (AppleAdtStrEq(PropName, 32u, "reg") && PropSize >= 16u) {
                Scan->Slots[slot].DcpDartBus  = AppleAdtRd64(PropVal + 0u);
                Scan->Slots[slot].DcpDartSize = AppleAdtRd64(PropVal + 8u);
                Scan->Slots[slot].HasDcpDart  = TRUE;
            } else if (AppleAdtStrEq(PropName, 32u, "compatible")) {
                if (AppleAdtCompatListContains(PropVal, PropSize, "dart,t8020")) {
                    Scan->Slots[slot].DcpDartIsT8020 = TRUE;
                } else if (AppleAdtCompatListContains(PropVal, PropSize, "dart,t6000")) {
                    Scan->Slots[slot].DcpDartIsT6000 = TRUE;
                }
            }
        } else if (DispExtMatchIndexedNode(Path[2], PathLen[2], "dart-dispext", &slot)) {
            if (AppleAdtStrEq(PropName, 32u, "reg") && PropSize >= 16u) {
                Scan->Slots[slot].DispDartBus  = AppleAdtRd64(PropVal + 0u);
                Scan->Slots[slot].DispDartSize = AppleAdtRd64(PropVal + 8u);
                Scan->Slots[slot].HasDispDart  = TRUE;
            } else if (AppleAdtStrEq(PropName, 32u, "compatible")) {
                if (AppleAdtCompatListContains(PropVal, PropSize, "dart,t8020")) {
                    Scan->Slots[slot].DispDartIsT8020 = TRUE;
                } else if (AppleAdtCompatListContains(PropVal, PropSize, "dart,t6000")) {
                    Scan->Slots[slot].DispDartIsT6000 = TRUE;
                }
            }
        }
        return 1;
    }

    if (Depth == 3u) {
        uint32_t childSlot = 0;
        if (DispExtMatchIndexedNode(Path[2], PathLen[2], "dart-dcpext", &slot)) {
            if (DispExtMatchIndexedNode(Path[3], PathLen[3], "mapper-dcpext", &childSlot) &&
                AppleAdtStrEq(PropName, 32u, "reg") && PropSize >= 4u) {
                Scan->Slots[slot].DcpDartSid = AppleAdtRd32(PropVal);
                Scan->Slots[slot].HasDcpSid  = TRUE;
            }
        } else if (DispExtMatchIndexedNode(Path[2], PathLen[2], "dart-dispext", &slot)) {
            if (DispExtMatchIndexedNode(Path[3], PathLen[3], "mapper-dispext", &childSlot) &&
                AppleAdtStrEq(PropName, 32u, "reg") && PropSize >= 4u) {
                Scan->Slots[slot].DispDartSid = AppleAdtRd32(PropVal);
                Scan->Slots[slot].HasDispSid  = TRUE;
            }
        }
    }
    return 1;
}

static VOID DispExtEnsureAdtScanned(_Inout_ PDISPEXT_CONTEXT Ctx)
{
    PHYSICAL_ADDRESS AdtPa;
    const uint8_t *AdtProbe = NULL;
    uint32_t ChipId = 0u;
    uint32_t s;

    if (Ctx->AdtScanned) {
        return;
    }
    Ctx->AdtScanned = TRUE;
    Ctx->AdtValidSlotCount = 0u;
    RtlZeroMemory(Ctx->AdtSlots, sizeof(Ctx->AdtSlots));

#if defined(_M_ARM64)
    {
        uint64_t Mmfr0 = (uint64_t)_ReadStatusReg(ARM64_SYSREG(3, 0, 0, 7, 0));
        AdtPa.QuadPart = (LONGLONG)AppleAdtAuraEl2PaFromMmfr0(Mmfr0);
    }
#else
    AdtPa.QuadPart = (LONGLONG)APPLE_ADT_AURA_EL2_PA;
#endif
    AdtProbe = (const uint8_t *)MmMapIoSpaceEx(AdtPa, APPLE_ADT_PROBE_BYTES, PAGE_READONLY);
    if (AdtProbe != NULL) {
        ChipId = AppleAdtDetectChipId(AdtProbe, APPLE_ADT_PROBE_BYTES);
        MmUnmapIoSpace((PVOID)AdtProbe, APPLE_ADT_PROBE_BYTES);
    }
    if (ChipId == 0u) {
        return;
    }
    Ctx->ChipId = ChipId;

    {
        uint32_t FullSize = AppleAdtMapBytesForChip(ChipId);
        const uint8_t *AdtFull = (const uint8_t *)MmMapIoSpaceEx(AdtPa, FullSize, PAGE_READONLY);
        if (AdtFull != NULL) {
            DISPEXT_ADT_SCAN *Scan = (DISPEXT_ADT_SCAN *)ExAllocatePool2(
                POOL_FLAG_NON_PAGED, sizeof(*Scan), DISPEXT_TAG);
            if (Scan != NULL) {
                RtlZeroMemory(Scan, sizeof(*Scan));
                if (AppleAdtWalkProps(AdtFull, FullSize, DispExtAdtScanCallback, Scan)) {
                    for (s = 0u; s < DISPEXT_ADT_MAX_SLOTS; s++) {
                        const DISPEXT_ADT_SLOT *Src = &Scan->Slots[s];
                        if (Src->HasCoproc && Src->HasDcpDart && Src->HasDispDart &&
                            Src->CoprocSize >= (DISPEXT_DEFAULT_MBOX_OFF + 0x4000u)) {
                            DISPEXT_RESOLVED_SLOT *Dst = &Ctx->AdtSlots[s];
                            Dst->Valid          = TRUE;
                            Dst->CoprocPa       = DispExtTranslateArmIoBus(Scan, Src->CoprocBus);
                            Dst->CoprocSize     = (Src->CoprocSize >= 0x10000u) ? 0x10000u : Src->CoprocSize;
                            Dst->DcpDartPa      = DispExtTranslateArmIoBus(Scan, Src->DcpDartBus);
                            Dst->DcpDartSize    = (Src->DcpDartSize >= 0x4000u && Src->DcpDartSize <= 0x40000u)
                                                      ? Src->DcpDartSize : 0x4000u;
                            Dst->DispDartPa     = DispExtTranslateArmIoBus(Scan, Src->DispDartBus);
                            Dst->DispDartSize   = (Src->DispDartSize >= 0x4000u && Src->DispDartSize <= 0x40000u)
                                                      ? Src->DispDartSize : 0x4000u;
                            Dst->DcpDartIsT6000  = Src->DcpDartIsT6000;
                            Dst->DispDartIsT6000 = Src->DispDartIsT6000;
                            Dst->DcpDartIsT8020  = Src->DcpDartIsT8020;
                            Dst->DispDartIsT8020 = Src->DispDartIsT8020;
                            Dst->HasDcpSid       = Src->HasDcpSid;
                            Dst->DcpDartSid      = Src->DcpDartSid;
                            Dst->HasDispSid      = Src->HasDispSid;
                            Dst->DispDartSid     = Src->DispDartSid;
                            Ctx->AdtValidSlotCount++;
                        }
                    }
                }
                ExFreePoolWithTag(Scan, DISPEXT_TAG);
            }
            MmUnmapIoSpace((PVOID)AdtFull, FullSize);
        }
    }
}

/* Map USB-C port index to the matching dcpext slot (matching AppleTypeC / Mu crossbar routing). */
static uint32_t DispExtSelectSlotForPort(_Inout_ PDISPEXT_CONTEXT Ctx, _In_ uint32_t PortIndex)
{
    uint32_t Slot;
    if (Ctx->PnpMemCount >= 3u) {
        return 0u;
    }
    DispExtEnsureAdtScanned(Ctx);
    if (Ctx->AdtValidSlotCount > 0u) {
        if (PortIndex < DISPEXT_ADT_MAX_SLOTS && Ctx->AdtSlots[PortIndex].Valid) {
            return PortIndex;
        }
        Slot = PortIndex % Ctx->AdtValidSlotCount;
        if (Slot < DISPEXT_ADT_MAX_SLOTS && Ctx->AdtSlots[Slot].Valid) {
            return Slot;
        }
        for (Slot = 0u; Slot < DISPEXT_ADT_MAX_SLOTS; Slot++) {
            if (Ctx->AdtSlots[Slot].Valid) {
                return Slot;
            }
        }
        return 0u;
    }
    /* T8142 fallback when ADT is unavailable */
    return (PortIndex == 0u) ? 0u : 1u;
}

static VOID DispExtPublishHwTelemetry(_In_ PDISPEXT_CONTEXT Ctx, _In_ PDISPEXT_HEAD Head)
{
    WDFKEY Key = NULL;
    NTSTATUS St;
    DECLARE_CONST_UNICODE_STRING(vHwSource,   L"HwSource");
    DECLARE_CONST_UNICODE_STRING(vChipId,     L"ChipId");
    DECLARE_CONST_UNICODE_STRING(vPortIndex,  L"PortIndex");
    DECLARE_CONST_UNICODE_STRING(vSlotIndex,  L"SlotIndex");
    DECLARE_CONST_UNICODE_STRING(vCoprocPaLo, L"CoprocPaLo");
    DECLARE_CONST_UNICODE_STRING(vCoprocPaHi, L"CoprocPaHi");
    DECLARE_CONST_UNICODE_STRING(vDcpDartSid, L"DcpDartSid");
    DECLARE_CONST_UNICODE_STRING(vDispDartSid, L"DispDartSid");

    St = WdfDeviceOpenRegistryKey(
        Ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &Key);
    if (!NT_SUCCESS(St) || Key == NULL) {
        return;
    }
    (VOID)WdfRegistryAssignULong(Key, &vHwSource, Head->HwSource);
    (VOID)WdfRegistryAssignULong(Key, &vChipId, Ctx->ChipId);
    (VOID)WdfRegistryAssignULong(Key, &vPortIndex, Head->PortIndex);
    (VOID)WdfRegistryAssignULong(Key, &vSlotIndex, Head->SlotIndex);
    (VOID)WdfRegistryAssignULong(Key, &vCoprocPaLo, (ULONG)(Head->CoprocPa & 0xFFFFFFFFULL));
    (VOID)WdfRegistryAssignULong(Key, &vCoprocPaHi, (ULONG)(Head->CoprocPa >> 32));
    (VOID)WdfRegistryAssignULong(Key, &vDcpDartSid, Head->DcpDartSid);
    (VOID)WdfRegistryAssignULong(Key, &vDispDartSid, Head->DispDartSid);
    WdfRegistryClose(Key);
}

static NTSTATUS DispExtResolveHeadHardware(_Inout_ PDISPEXT_CONTEXT Ctx, _Inout_ PDISPEXT_HEAD Head)
{
    uint32_t SlotIdx = Head->SlotIndex;
    const DISPEXT_RESOLVED_SLOT *AdtSlot = NULL;

    Head->MboxOffset = DISPEXT_DEFAULT_MBOX_OFF;
    DispExtEnsureAdtScanned(Ctx);
    if (SlotIdx < DISPEXT_ADT_MAX_SLOTS && Ctx->AdtSlots[SlotIdx].Valid) {
        AdtSlot = &Ctx->AdtSlots[SlotIdx];
    } else if (Ctx->AdtSlots[0].Valid) {
        AdtSlot = &Ctx->AdtSlots[0];
    }

    /* Tier 1: PnP _CRS memory descriptors (Coproc, DcpDart, DispDart) */
    if (Ctx->PnpMemCount >= 3u && Ctx->PnpMemLen[0] >= (DISPEXT_DEFAULT_MBOX_OFF + 0x4000u)) {
        Head->CoprocPa        = (uint64_t)Ctx->PnpMemPa[0].QuadPart;
        Head->CoprocSize      = (Ctx->PnpMemLen[0] >= 0x10000u) ? 0x10000u : Ctx->PnpMemLen[0];
        Head->DcpDartPa       = (uint64_t)Ctx->PnpMemPa[1].QuadPart;
        Head->DcpDartSize     = Ctx->PnpMemLen[1];
        Head->DispDartPa      = (uint64_t)Ctx->PnpMemPa[2].QuadPart;
        Head->DispDartSize    = Ctx->PnpMemLen[2];
        Head->DcpDartIsT6000  = (AdtSlot != NULL) ? AdtSlot->DcpDartIsT6000 : FALSE;
        Head->DispDartIsT6000 = (AdtSlot != NULL) ? AdtSlot->DispDartIsT6000 : FALSE;
        Head->DcpDartIsT8020  = (AdtSlot != NULL) ? AdtSlot->DcpDartIsT8020 : FALSE;
        Head->DispDartIsT8020 = (AdtSlot != NULL) ? AdtSlot->DispDartIsT8020 : FALSE;
        Head->DcpDartSid      = (AdtSlot != NULL && AdtSlot->HasDcpSid) ? AdtSlot->DcpDartSid : T8142_DART_DCPEXT0_SID;
        Head->DispDartSid     = (AdtSlot != NULL && AdtSlot->HasDispSid) ? AdtSlot->DispDartSid : T8142_DART_DISPEXT0_SID;
        Head->HwSource        = DISPEXT_HW_SOURCE_PNP;
    } else if (AdtSlot != NULL) {
        /* Tier 2: Dynamic live ADT discovery across all Apple Silicon SoCs */
        Head->CoprocPa        = AdtSlot->CoprocPa;
        Head->CoprocSize      = (SIZE_T)AdtSlot->CoprocSize;
        Head->DcpDartPa       = AdtSlot->DcpDartPa;
        Head->DcpDartSize     = (SIZE_T)AdtSlot->DcpDartSize;
        Head->DispDartPa      = AdtSlot->DispDartPa;
        Head->DispDartSize    = (SIZE_T)AdtSlot->DispDartSize;
        Head->DcpDartIsT6000  = AdtSlot->DcpDartIsT6000;
        Head->DispDartIsT6000 = AdtSlot->DispDartIsT6000;
        Head->DcpDartIsT8020  = AdtSlot->DcpDartIsT8020;
        Head->DispDartIsT8020 = AdtSlot->DispDartIsT8020;
        Head->DcpDartSid      = AdtSlot->HasDcpSid ? AdtSlot->DcpDartSid
                                                   : (AdtSlot->DcpDartIsT6000 ? 0u : T8142_DART_DCPEXT0_SID);
        Head->DispDartSid     = AdtSlot->HasDispSid ? AdtSlot->DispDartSid : 0u;
        Head->HwSource        = DISPEXT_HW_SOURCE_ADT;
    } else if (Ctx->ChipId == 0u || Ctx->ChipId == 0x8142u) {
        /* Tier 3: T8142 fallback when ADT is unavailable */
        BOOLEAN IsSlot0 = (SlotIdx == 0u);
        Head->CoprocPa        = IsSlot0 ? T8142_DCPEXT0_COPROC_PA : T8142_DCPEXT1_COPROC_PA;
        Head->CoprocSize      = IsSlot0 ? T8142_DCPEXT0_COPROC_SIZE : T8142_DCPEXT1_COPROC_SIZE;
        Head->DcpDartPa       = IsSlot0 ? T8142_DART_DCPEXT0_PA : T8142_DART_DCPEXT1_PA;
        Head->DcpDartSize     = IsSlot0 ? T8142_DART_DCPEXT0_SIZE : T8142_DART_DCPEXT1_SIZE;
        Head->DispDartPa      = IsSlot0 ? T8142_DART_DISPEXT0_PA : T8142_DART_DISPEXT1_PA;
        Head->DispDartSize    = IsSlot0 ? T8142_DART_DISPEXT0_SIZE : T8142_DART_DISPEXT1_SIZE;
        Head->DcpDartIsT6000  = FALSE;
        Head->DispDartIsT6000 = FALSE;
        Head->DcpDartIsT8020  = FALSE;
        Head->DispDartIsT8020 = FALSE;
        Head->DcpDartSid      = IsSlot0 ? T8142_DART_DCPEXT0_SID : T8142_DART_DCPEXT1_SID;
        Head->DispDartSid     = IsSlot0 ? T8142_DART_DISPEXT0_SID : T8142_DART_DISPEXT1_SID;
        Head->HwSource        = DISPEXT_HW_SOURCE_FALLBACK;
    } else {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* dart,t8020 (36-bit M1 / T8103) uses shift-14 PTEs, DISABLE_SP, and < 4 GiB IOVA;
     * fail closed until T8020 handoff support is wired into AppleDisplayDartPlatform. */
    if (Head->DcpDartIsT8020 || Head->DispDartIsT8020) {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_WARNING_LEVEL,
                   "AppleDisplayExt: chip=0x%04x uses dart,t8020 (36-bit M1) which is not yet supported; failing closed\n",
                   Ctx->ChipId);
        return STATUS_NOT_SUPPORTED;
    }

    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
               "AppleDisplayExt: hw src=%u chip=0x%04x slot=%u port=%u coproc=0x%llx+0x%Ix "
               "dcpDart=0x%llx(sid=%u,t6k=%u) dispDart=0x%llx(sid=%u,t6k=%u)\n",
               Head->HwSource, Ctx->ChipId, Head->SlotIndex, Head->PortIndex,
               (unsigned long long)Head->CoprocPa, Head->CoprocSize,
               (unsigned long long)Head->DcpDartPa, Head->DcpDartSid, Head->DcpDartIsT6000 ? 1u : 0u,
               (unsigned long long)Head->DispDartPa, Head->DispDartSid, Head->DispDartIsT6000 ? 1u : 0u);
    DispExtPublishHwTelemetry(Ctx, Head);
    return STATUS_SUCCESS;
}

static VOID DispExtTeardownLink(_Inout_ PDISPEXT_CONTEXT Ctx, _Inout_opt_ PDISPEXT_HEAD Head);
static VOID DispExtClearFb0BlackLocked(_Inout_ PDISPEXT_CONTEXT Ctx, _In_ uint64_t MinBytes);
static VOID DispExtReleaseZombieSurfaceLocked(_Inout_ PDISPEXT_HEAD Head);
static VOID DispExtUnmapAllNativeSurfacesLocked(_Inout_ PDISPEXT_HEAD Head, _In_ BOOLEAN RetainActiveAsZombie);

static VOID DispExtRecordPortBringupFailure(
    _Inout_ PDISPEXT_CONTEXT Ctx,
    _In_ uint32_t PortIndex)
{
    if (Ctx == NULL) {
        return;
    }
    if (PortIndex < APPLE_TYPEC_MAX_PORTS) {
        ULONGLONG DelayMs = (PortIndex == Ctx->LastStreamingPort) ? 3000ULL : 15000ULL;
        Ctx->PortBackoffUntilMs[PortIndex] = DispExtNowMs() + DelayMs;
    }
    Ctx->PortIndex = 0xFFFFFFFFu;
}

static NTSTATUS DispExtFindConnectedPort(
    _Inout_ PDISPEXT_CONTEXT Ctx,
    _Out_ uint32_t *OutPort)
{
    APPLE_TYPEC_STATUS_RESPONSE TcSt;
    uint32_t CurDpMask = 0u;
    uint32_t RisingMask;
    uint32_t FallingMask;
    uint32_t StartIdx;
    uint32_t Offset;
    uint32_t i;
    ULONGLONG NowMs;
    BOOLEAN AnyEligible = FALSE;

    *OutPort = 0xFFFFFFFFu;
    RtlZeroMemory(&TcSt, sizeof(TcSt));
    if (!NT_SUCCESS(DispExtCallTypeCIoctl(
            IOCTL_APPLE_TYPEC_GET_STATUS, NULL, 0, &TcSt, sizeof(TcSt)))) {
        return STATUS_DEVICE_NOT_READY;
    }

    for (i = 0u; i < APPLE_TYPEC_MAX_PORTS; i++) {
        if (TcSt.Ports[i].Present == 1u && TcSt.Ports[i].DpConn != 0u) {
            CurDpMask |= (1u << i);
        }
    }

    RisingMask = CurDpMask & ~Ctx->PrevDpConnMask;
    FallingMask = Ctx->PrevDpConnMask & ~CurDpMask;
    Ctx->PrevDpConnMask = CurDpMask;
    Ctx->PendingRisingDpMask = (Ctx->PendingRisingDpMask | RisingMask) & CurDpMask;

    for (i = 0u; i < APPLE_TYPEC_MAX_PORTS; i++) {
        if (((RisingMask | FallingMask) & (1u << i)) != 0u) {
            Ctx->PortBackoffUntilMs[i] = 0ULL;
        }
    }
    if (RisingMask != 0u) {
        Ctx->RetryBackoffUntilMs = 0ULL;
    }
    if (CurDpMask == 0u) {
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    NowMs = DispExtNowMs();
    for (i = 0u; i < APPLE_TYPEC_MAX_PORTS; i++) {
        if ((CurDpMask & (1u << i)) != 0u && NowMs >= Ctx->PortBackoffUntilMs[i]) {
            AnyEligible = TRUE;
            break;
        }
    }
    if (!AnyEligible) {
        return STATUS_DEVICE_BUSY;
    }

    /* 1. Newly-connected DP edge (prefer ActivePhyMode == DP, then lowest index). */
    for (i = 0u; i < APPLE_TYPEC_MAX_PORTS; i++) {
        if ((Ctx->PendingRisingDpMask & (1u << i)) != 0u &&
            NowMs >= Ctx->PortBackoffUntilMs[i] &&
            TcSt.Ports[i].ActivePhyMode == APPLE_TYPEC_MODE_DP) {
            *OutPort = i;
            return STATUS_SUCCESS;
        }
    }
    for (i = 0u; i < APPLE_TYPEC_MAX_PORTS; i++) {
        if ((Ctx->PendingRisingDpMask & (1u << i)) != 0u &&
            NowMs >= Ctx->PortBackoffUntilMs[i]) {
            *OutPort = i;
            return STATUS_SUCCESS;
        }
    }

    /* 2. Last port that reached STREAMING if still connected and not backed off. */
    if (Ctx->LastStreamingPort < APPLE_TYPEC_MAX_PORTS &&
        (CurDpMask & (1u << Ctx->LastStreamingPort)) != 0u &&
        NowMs >= Ctx->PortBackoffUntilMs[Ctx->LastStreamingPort]) {
        *OutPort = Ctx->LastStreamingPort;
        return STATUS_SUCCESS;
    }

    /* 3. Round-robin eligible DP-mode ports after LastTriedPort. */
    StartIdx = (Ctx->LastTriedPort < APPLE_TYPEC_MAX_PORTS)
                   ? ((Ctx->LastTriedPort + 1u) % APPLE_TYPEC_MAX_PORTS)
                   : 0u;
    for (Offset = 0u; Offset < APPLE_TYPEC_MAX_PORTS; Offset++) {
        i = (StartIdx + Offset) % APPLE_TYPEC_MAX_PORTS;
        if ((CurDpMask & (1u << i)) != 0u &&
            NowMs >= Ctx->PortBackoffUntilMs[i] &&
            TcSt.Ports[i].ActivePhyMode == APPLE_TYPEC_MODE_DP) {
            *OutPort = i;
            return STATUS_SUCCESS;
        }
    }

    /* 4. Round-robin any remaining eligible connected port. */
    for (Offset = 0u; Offset < APPLE_TYPEC_MAX_PORTS; Offset++) {
        i = (StartIdx + Offset) % APPLE_TYPEC_MAX_PORTS;
        if ((CurDpMask & (1u << i)) != 0u &&
            NowMs >= Ctx->PortBackoffUntilMs[i]) {
            *OutPort = i;
            return STATUS_SUCCESS;
        }
    }
    return STATUS_DEVICE_BUSY;
}

/* -------------------------------------------------------------------------
 * Full dcpext bringup pipeline (runs on worker thread under Ctx->Lock)
 * ------------------------------------------------------------------------- */

#define T6000_PMGR_PA               0x28E080000ULL
#define T6000_PMGR_SIZE             0x4000u
#define T6000_PMGR_DISPEXT0_FE_OFF  0x258u
#define T6000_PMGR_DISPEXT1_FE_OFF  0x260u
#define T6000_PMGR_DISPEXT0_CPU_OFF 0x280u
#define T6000_PMGR_DISPEXT1_CPU_OFF 0x2A8u

static BOOLEAN DispExtT6000PmgrPowerOnReg(_In_ PUCHAR Base, _In_ ULONG Offset)
{
    volatile ULONG *Reg = (volatile ULONG *)(Base + Offset);
    ULONG Val = READ_REGISTER_ULONG(Reg);
    ULONG Elapsed;

    Val &= ~((1u << 28) | (1u << 8) | (1u << 9) | 0xFu);
    Val |= 0xFu;
    WRITE_REGISTER_ULONG(Reg, Val);

    for (Elapsed = 0u; Elapsed <= 20000u; Elapsed += 50u) {
        if ((READ_REGISTER_ULONG(Reg) & 0xF0u) == 0xF0u) {
            return TRUE;
        }
        KeStallExecutionProcessor(50u);
    }
    return ((READ_REGISTER_ULONG(Reg) & 0xF0u) == 0xF0u) ? TRUE : FALSE;
}

static NTSTATUS DispExtEnsureT6000PowerOn(_Inout_ PDISPEXT_CONTEXT Ctx, _In_ uint32_t SlotIndex)
{
    ULONG FeOff;
    ULONG CpuOff;

    if (Ctx->ChipId != 0x6000u) {
        return STATUS_SUCCESS;
    }
    if (SlotIndex > 1u) {
        return STATUS_NOT_SUPPORTED;
    }
    if (Ctx->T6000PmgrBase == NULL) {
        PHYSICAL_ADDRESS Pa;
        Pa.QuadPart = (LONGLONG)T6000_PMGR_PA;
        Ctx->T6000PmgrBase = (PUCHAR)MmMapIoSpaceEx(Pa, T6000_PMGR_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        if (Ctx->T6000PmgrBase == NULL) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        Ctx->T6000PmgrSize = T6000_PMGR_SIZE;
    }

    FeOff  = (SlotIndex == 0u) ? T6000_PMGR_DISPEXT0_FE_OFF  : T6000_PMGR_DISPEXT1_FE_OFF;
    CpuOff = (SlotIndex == 0u) ? T6000_PMGR_DISPEXT0_CPU_OFF : T6000_PMGR_DISPEXT1_CPU_OFF;
    if (!DispExtT6000PmgrPowerOnReg(Ctx->T6000PmgrBase, FeOff)) {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                   "AppleDisplayExt: T6000 dispext%u FE PMGR power-on timeout (off=0x%x)\n",
                   SlotIndex, FeOff);
        return STATUS_IO_TIMEOUT;
    }
    if (!DispExtT6000PmgrPowerOnReg(Ctx->T6000PmgrBase, CpuOff)) {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                   "AppleDisplayExt: T6000 dispext%u CPU0 PMGR power-on timeout (off=0x%x)\n",
                   SlotIndex, CpuOff);
        return STATUS_IO_TIMEOUT;
    }
    return STATUS_SUCCESS;
}

/* Quiesce a live dcpext RTKit/AFK session without touching PMGR or stopping
 * the ASC CPU (dart-dcpext and dart-dispext share the dispext*_cpu0 domain). */
static VOID DispExtQuiesceLiveHead(_Inout_ PDISPEXT_HEAD Head)
{
    struct ntasi_asc_message Msg;
    ULONGLONG DeadlineMs;
    uint8_t ep;

    if (Head == NULL || Head->CoprocBase == NULL || Head->Asc.ops.mailbox_write64 == NULL) {
        return;
    }

    for (ep = 0x20u; ep <= 0x2bu; ep++) {
        if (Head->RtkitEndpointsMask != 0u &&
            (Head->RtkitEndpointsMask & (UINT64_C(1) << ep)) == 0u) {
            continue;
        }
        RtlZeroMemory(&Msg, sizeof(Msg));
        Msg.endpoint = ep;
        Msg.payload = ntasi_afk_msg_shutdown();
        (void)ntasi_asc_send(&Head->Asc, &Msg);
    }
    DeadlineMs = DispExtNowMs() + 100ULL;
    while (DispExtNowMs() < DeadlineMs) {
        if (ntasi_asc_receive(&Head->Asc, &Msg) != NTASI_ASC_OK) {
            DispExtSleepMs(1u);
        }
    }

    RtlZeroMemory(&Msg, sizeof(Msg));
    Msg.endpoint = NTASI_RTKIT_EP_MGMT;
    Msg.payload = ntasi_rtkit_with_mgmt_type(0, 0x0bu) | NTASI_RTKIT_POWER_QUIESCED;
    (void)ntasi_asc_send(&Head->Asc, &Msg);
    DeadlineMs = DispExtNowMs() + 500ULL;
    while (DispExtNowMs() < DeadlineMs) {
        if (ntasi_asc_receive(&Head->Asc, &Msg) == NTASI_ASC_OK) {
            if (Msg.endpoint == NTASI_RTKIT_EP_MGMT &&
                ntasi_rtkit_mgmt_type(Msg.payload) == 0x0bu) {
                break;
            }
        } else {
            DispExtSleepMs(1u);
        }
    }

    RtlZeroMemory(&Msg, sizeof(Msg));
    Msg.endpoint = NTASI_RTKIT_EP_MGMT;
    Msg.payload = ntasi_rtkit_with_mgmt_type(0, 0x06u) | NTASI_RTKIT_POWER_QUIESCED;
    (void)ntasi_asc_send(&Head->Asc, &Msg);
    DeadlineMs = DispExtNowMs() + 500ULL;
    while (DispExtNowMs() < DeadlineMs) {
        if (ntasi_asc_receive(&Head->Asc, &Msg) == NTASI_ASC_OK) {
            if (Msg.endpoint == NTASI_RTKIT_EP_MGMT &&
                ntasi_rtkit_mgmt_type(Msg.payload) == 0x07u) {
                break;
            }
        } else {
            DispExtSleepMs(1u);
        }
    }
}

static NTSTATUS DispExtBringupPipeline(_Inout_ PDISPEXT_CONTEXT Ctx)
{
    PDISPEXT_HEAD Head = NULL;
    NTSTATUS Status;
    int rc;
    ULONG Polls;
    uint8_t Req[128];
    uint8_t Resp[4096];
    size_t ReqLen, RespLen;
    uint8_t ConnCmd[ASI_DCPDPTX_CONNECTION_CMD_SIZE];
    uint8_t HpdCmd[ASI_DCPDPTX_HOTPLUG_CMD_SIZE];
    bool Hpd = false;
    uint32_t TimingCnt = 0, ColorCnt = 0;
    uint32_t BestIdx = 0;
    uint64_t BestScore = 0;
    uint32_t SelectedPort = 0xFFFFFFFFu;
    uint32_t TargetSlot = 0u;
    uint32_t i;

    /* Step 0: Find an active DP Alt-Mode USB-C port and select its dcpext head slot */
    Status = DispExtFindConnectedPort(Ctx, &SelectedPort);
    if (Status == STATUS_DEVICE_BUSY) {
        return STATUS_DEVICE_BUSY;
    }
    if (!NT_SUCCESS(Status)) {
        /*
         * No USB-C port currently has DP Alt-Mode active. Leave unbooted dcpext /
         * dart-dcpext unmapped until a DP sink connects so SoCs whose DISPEXT
         * PMGR domains stay unpowered on unplugged boots do not fault on MMIO.
         */
        if (Ctx->ActiveHead == NULL) {
            Ctx->Status.State = APPLE_DISPEXT_STATE_INIT;
            Ctx->Status.LastError = 0;
            return STATUS_SUCCESS;
        }
        Ctx->Status.DpConnected = 0u;
        Ctx->Status.State = (Ctx->ActiveHead->State >= APPLE_DISPEXT_STATE_DPTX_READY)
                                ? APPLE_DISPEXT_STATE_DPTX_READY
                                : Ctx->ActiveHead->State;
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    Ctx->LastTriedPort = SelectedPort;
    Ctx->PendingRisingDpMask &= ~(1u << SelectedPort);

    TargetSlot = DispExtSelectSlotForPort(Ctx, SelectedPort);
    if (TargetSlot >= DISPEXT_ADT_MAX_SLOTS) {
        Ctx->Status.LastError = (int32_t)STATUS_DEVICE_CONFIGURATION_ERROR;
        DispExtRecordPortBringupFailure(Ctx, SelectedPort);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Head = Ctx->Heads[TargetSlot];
    if (Head == NULL) {
        Head = (PDISPEXT_HEAD)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*Head), DISPEXT_TAG);
        if (Head == NULL) {
            Ctx->Status.LastError = (int32_t)STATUS_INSUFFICIENT_RESOURCES;
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        RtlZeroMemory(Head, sizeof(*Head));
        Head->Ctx = Ctx;
        Head->SlotIndex = TargetSlot;
        Head->State = APPLE_DISPEXT_STATE_INIT;
        Head->LinkRateEnum = ASI_DCPDPTX_LINK_RATE_HBR2;
        Head->LinkRateMbps = 5400u;
        Head->MaxLanes = 2u;
        Head->ActiveLanes = 2u;
        Head->ActiveNativeSlot = DISPEXT_NATIVE_SLOT_NONE;
        Ctx->Heads[TargetSlot] = Head;
    }

    if (Ctx->ActiveHead != NULL && Ctx->ActiveHead != Head &&
        Ctx->ActiveHead->State == APPLE_DISPEXT_STATE_STREAMING) {
        DispExtTeardownLink(Ctx, Ctx->ActiveHead);
    }

    Ctx->ActiveHead = Head;
    Head->PortIndex = SelectedPort;
    Ctx->PortIndex = SelectedPort;
    Ctx->Status.PortIndex = SelectedPort;

    if (Head->State == APPLE_DISPEXT_STATE_ERROR) {
        Ctx->Status.State = APPLE_DISPEXT_STATE_ERROR;
        DispExtRecordPortBringupFailure(Ctx, SelectedPort);
        return STATUS_DEVICE_HARDWARE_ERROR;
    }

    /* Step 1: Resolve MMIO via PnP/ADT and map registers for this head */
    if (Head->CoprocBase == NULL) {
        PHYSICAL_ADDRESS Pa;

        Ctx->Status.LastStep = STEP_MAP_MMIO;
        Status = DispExtResolveHeadHardware(Ctx, Head);
        if (!NT_SUCCESS(Status)) {
            Ctx->Status.LastError = (int32_t)Status;
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return Status;
        }

        Pa.QuadPart = (LONGLONG)Head->CoprocPa;
        Head->CoprocBase = (PUCHAR)MmMapIoSpaceEx(Pa, Head->CoprocSize, PAGE_READWRITE | PAGE_NOCACHE);

        Pa.QuadPart = (LONGLONG)Head->DcpDartPa;
        Head->DcpDartBase = (PUCHAR)MmMapIoSpaceEx(Pa, Head->DcpDartSize, PAGE_READWRITE | PAGE_NOCACHE);

        Pa.QuadPart = (LONGLONG)Head->DispDartPa;
        Head->DispDartBase = (PUCHAR)MmMapIoSpaceEx(Pa, Head->DispDartSize, PAGE_READWRITE | PAGE_NOCACHE);

        if (!Head->CoprocBase || !Head->DcpDartBase || !Head->DispDartBase) {
            if (Head->CoprocBase != NULL) {
                MmUnmapIoSpace(Head->CoprocBase, Head->CoprocSize);
                Head->CoprocBase = NULL;
            }
            if (Head->DcpDartBase != NULL) {
                MmUnmapIoSpace(Head->DcpDartBase, Head->DcpDartSize);
                Head->DcpDartBase = NULL;
            }
            if (Head->DispDartBase != NULL) {
                MmUnmapIoSpace(Head->DispDartBase, Head->DispDartSize);
                Head->DispDartBase = NULL;
            }
            Ctx->Status.LastError = (int32_t)STATUS_INSUFFICIENT_RESOURCES;
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    /* Step 1b: On T6000, guarantee dispext{0,1}_fe and cpu0 PMGR domains are active
     * BEFORE touching any dcpext/dart-dcpext/dart-dispext MMIO (avoids unpowered SError). */
    if (Ctx->ChipId == 0x6000u) {
        Status = DispExtEnsureT6000PowerOn(Ctx, Head->SlotIndex);
        if (!NT_SUCCESS(Status)) {
            Ctx->Status.LastError = (int32_t)Status;
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return Status;
        }
    }

    /* Step 2: Attach DARTs (non-destructive handoff, supporting T8110 and T6000) */
    if (!Head->DcpDart.Attached || !Head->DispDart.Attached ||
        (Head->DcpDartIsT6000 && Head->DcpDart.Runtime.window_count == 0u) ||
        (Head->DispDartIsT6000 && Head->DispDart.Runtime.window_count == 0u)) {
        BOOLEAN RunDcpProbe = !Head->DcpDart.Attached ||
                              (Head->DcpDartIsT6000 && Head->DcpDart.Runtime.window_count == 0u);
        Ctx->Status.LastStep = STEP_ATTACH_DARTS;

        if (!Head->DcpDart.Attached) {
            Status = Head->DcpDartIsT6000
                ? AppleDisplayDartPlatformAttachT6000Mmio(&Head->DcpDart, Head->DcpDartBase, Head->DcpDartSize, Head->DcpDartSid)
                : AppleDisplayDartPlatformAttach(&Head->DcpDart, Head->DcpDartBase, Head->DcpDartSize, Head->DcpDartSid);
            if (!NT_SUCCESS(Status)) {
                Ctx->Status.LastError = (int32_t)Status;
                DispExtRecordPortBringupFailure(Ctx, SelectedPort);
                return Status;
            }
        }
        if (!Head->DispDart.Attached) {
            Status = Head->DispDartIsT6000
                ? AppleDisplayDartPlatformAttachT6000Mmio(&Head->DispDart, Head->DispDartBase, Head->DispDartSize, Head->DispDartSid)
                : AppleDisplayDartPlatformAttach(&Head->DispDart, Head->DispDartBase, Head->DispDartSize, Head->DispDartSid);
            if (!NT_SUCCESS(Status)) {
                Ctx->Status.LastError = (int32_t)Status;
                DispExtRecordPortBringupFailure(Ctx, SelectedPort);
                return Status;
            }
        }
        /* On T6000, attach dispext*_dart SID 4 (piodma) so EP 0x37 IOMFB D201/D202 can map buffers. */
        if (Head->DispDartIsT6000 && !Head->PiodmaReady &&
            Head->DispDartSize >= (0x200u + (DISPEXT_IOMFB_DART_SID_PIODMA + 1u) * 0x10u)) {
            uint32_t Tcr4 = READ_REGISTER_ULONG(
                (volatile ULONG *)(Head->DispDartBase + 0x100u + DISPEXT_IOMFB_DART_SID_PIODMA * 4u));
            uint32_t Ttbr4 = READ_REGISTER_ULONG(
                (volatile ULONG *)(Head->DispDartBase + 0x200u + DISPEXT_IOMFB_DART_SID_PIODMA * 0x10u));
            if ((Tcr4 & 0x80u) != 0u && (Tcr4 & 0x100u) == 0u && (Ttbr4 & 0x80000000u) != 0u) {
                uint64_t RootPa4 = (uint64_t)(Ttbr4 & 0x7FFFFFFFu) << 12u;
                if (NT_SUCCESS(AppleDisplayDartPlatformAttachT6000Mmio(
                        &Head->PiodmaDart, Head->DispDartBase, Head->DispDartSize,
                        DISPEXT_IOMFB_DART_SID_PIODMA))) {
                    Head->PiodmaSharedRoot =
                        (RootPa4 == (uint64_t)Head->DispDart.RootPhysical.QuadPart);
                    Head->PiodmaReady = TRUE;
                }
            } else {
                WRITE_REGISTER_ULONG(
                    (volatile ULONG *)(Head->DispDartBase + 0x200u + DISPEXT_IOMFB_DART_SID_PIODMA * 0x10u),
                    Head->DispDart.Snapshot.ttbr);
                KeMemoryBarrier();
                WRITE_REGISTER_ULONG(
                    (volatile ULONG *)(Head->DispDartBase + 0x100u + DISPEXT_IOMFB_DART_SID_PIODMA * 4u),
                    Head->DispDart.Snapshot.tcr);
                KeMemoryBarrier();
                if (NT_SUCCESS(AppleDisplayDartPlatformAttachT6000Mmio(
                        &Head->PiodmaDart, Head->DispDartBase, Head->DispDartSize,
                        DISPEXT_IOMFB_DART_SID_PIODMA))) {
                    (void)AppleDisplayDartPlatformInvalidate(&Head->PiodmaDart);
                    Head->PiodmaSharedRoot = TRUE;
                    Head->PiodmaReady = TRUE;
                }
            }
        }
        /*
         * AppleDisplayDartPlatformAttachT6000Mmio() maps RootVa without initializing
         * Platform->Runtime; select a mutually free L1 IOVA window across both T6000
         * DART roots (and distinct SID 4 piodma root if present) and initialize handoff.
         */
        if ((Head->DcpDartIsT6000 && Head->DcpDart.Runtime.window_count == 0u) ||
            (Head->DispDartIsT6000 && Head->DispDart.Runtime.window_count == 0u) ||
            (Head->PiodmaReady && !Head->PiodmaSharedRoot && Head->PiodmaDart.Runtime.window_count == 0u)) {
            uint64_t ChosenIovaBase = 0u;
            uint32_t Slot;
            const uint64_t *DcpRoot    = (const uint64_t *)Head->DcpDart.RootVa;
            const uint64_t *DispRoot   = (const uint64_t *)Head->DispDart.RootVa;
            const uint64_t *PiodmaRoot = (Head->PiodmaReady && !Head->PiodmaSharedRoot)
                                             ? (const uint64_t *)Head->PiodmaDart.RootVa
                                             : NULL;

            if (DcpRoot == NULL || DispRoot == NULL) {
                Ctx->Status.LastError = (int32_t)STATUS_DEVICE_CONFIGURATION_ERROR;
                DispExtRecordPortBringupFailure(Ctx, SelectedPort);
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            }
            for (Slot = 8u; Slot <= 118u; Slot++) {
                uint32_t Run;
                BOOLEAN FreeRun = TRUE;
                for (Run = 0u; Run < NTASI_DART_HANDOFF_MAX_WINDOWS; Run++) {
                    if (DcpRoot[Slot + Run] != 0u || DispRoot[Slot + Run] != 0u ||
                        (PiodmaRoot != NULL && PiodmaRoot[Slot + Run] != 0u)) {
                        FreeRun = FALSE;
                        break;
                    }
                }
                if (FreeRun) {
                    ChosenIovaBase = (uint64_t)Slot * NTASI_DART_HANDOFF_WINDOW_SIZE;
                    break;
                }
            }
            if (ChosenIovaBase == 0u) {
                Ctx->Status.LastError = (int32_t)STATUS_DEVICE_CONFIGURATION_ERROR;
                DispExtRecordPortBringupFailure(Ctx, SelectedPort);
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            }
            if (Head->DcpDartIsT6000 && Head->DcpDart.Runtime.window_count == 0u) {
                Status = AppleDisplayDartPlatformInitHandoff(
                    &Head->DcpDart, ChosenIovaBase, APPLE_DISPLAY_DART_IOVA_LENGTH);
                if (!NT_SUCCESS(Status)) {
                    Ctx->Status.LastError = (int32_t)Status;
                    DispExtRecordPortBringupFailure(Ctx, SelectedPort);
                    return Status;
                }
            }
            if (Head->DispDartIsT6000 && Head->DispDart.Runtime.window_count == 0u) {
                Status = AppleDisplayDartPlatformInitHandoff(
                    &Head->DispDart, ChosenIovaBase, APPLE_DISPLAY_DART_IOVA_LENGTH);
                if (!NT_SUCCESS(Status)) {
                    Ctx->Status.LastError = (int32_t)Status;
                    DispExtRecordPortBringupFailure(Ctx, SelectedPort);
                    return Status;
                }
            }
            if (Head->PiodmaReady && !Head->PiodmaSharedRoot && Head->PiodmaDart.Runtime.window_count == 0u) {
                Status = AppleDisplayDartPlatformInitHandoff(
                    &Head->PiodmaDart, ChosenIovaBase, APPLE_DISPLAY_DART_IOVA_LENGTH);
                if (!NT_SUCCESS(Status)) {
                    Head->PiodmaReady = FALSE;
                }
            }
        }
        if (RunDcpProbe) {
            /* Verify DART handoff map works on dart-dcpext before booting RTKit */
            uint8_t *Va = NULL;
            uint64_t *Phys = NULL;
            size_t Pages = 0, Rounded = 0;
            uint64_t TestIova = 0;
            int MapRc;
            if (DispExtAllocContigPages(16384u, MmNonCached, &Va, &Phys, &Pages, &Rounded) != 0) {
                Ctx->Status.LastError = -901;
                DispExtRecordPortBringupFailure(Ctx, SelectedPort);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            MapRc = ntasi_dart_handoff_map_pages(&Head->DcpDart.Runtime, Phys, Pages, &TestIova);
            Ctx->Status.FbIova[1] = TestIova;
            if (MapRc != 0) {
                Ctx->Status.LastError = -900 - MapRc;
                Ctx->Status.ActiveStride = (uint32_t)MapRc;
                Ctx->Status.FbIova[0] = Phys[0];
                DispExtFreeContigPages(Va, Phys, Pages);
                DispExtRecordPortBringupFailure(Ctx, SelectedPort);
                return STATUS_UNSUCCESSFUL;
            }
            (void)ntasi_dart_handoff_unmap(&Head->DcpDart.Runtime, TestIova, Rounded);
            DispExtFreeContigPages(Va, Phys, Pages);
        }
    }

    /* Step 3-4: Boot RTKit, start core + auxiliary AFK endpoints */
    if (!Head->AfkReady) {
        struct ntasi_asc_ops AscOps;
        struct asi_dcp_rtkit_transport_ops RtkitOps;
        struct asi_dcp_afk_transport_ops AfkOps;
        struct asi_dcp_iboot_runtime_ops IbootOps;

        Ctx->Status.LastStep = STEP_RTKIT_BOOT;
        RtlZeroMemory(&AscOps, sizeof(AscOps));
        AscOps.cpu_read32 = DispExtAscCpuRead32;
        AscOps.cpu_write32 = DispExtAscCpuWrite32;
        AscOps.mailbox_read32 = DispExtAscMboxRead32;
        AscOps.mailbox_read64 = DispExtAscMboxRead64;
        AscOps.mailbox_write64 = DispExtAscMboxWrite64;
        AscOps.mailbox_write_pair = DispExtAscMboxWritePair;
        AscOps.service = DispExtAscService;

        rc = ntasi_asc_init_variant(&Head->Asc, &AscOps, &ntasi_asc_hw_v4, Head, 200000u);
        if (rc != 0) {
            Ctx->Status.LastError = rc;
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return STATUS_UNSUCCESSFUL;
        }

        RtlZeroMemory(&RtkitOps, sizeof(RtkitOps));
        RtkitOps.allocate_pages = DispExtRtkitAllocPages;
        RtkitOps.release_pages = DispExtRtkitReleasePages;
        RtkitOps.crashed = DispExtRtkitCrashed;

        rc = asi_dcp_rtkit_transport_init(&Head->Rtkit, &Head->DcpDart.Runtime, &Head->Asc, &RtkitOps, Head, 200000u);
        if (rc != 0) {
            Ctx->Status.LastError = rc;
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return STATUS_UNSUCCESSFUL;
        }
        Head->Rtkit.rtkit.boot_mode =
            ((DispExtAscCpuRead32(Head, NTASI_ASC_CPU_CONTROL) & NTASI_ASC_CPU_CONTROL_START) != 0u)
                ? NTASI_RTKIT_BOOT_MODE_WAKE
                : NTASI_RTKIT_BOOT_MODE_COLD;
        Head->Rtkit.rtkit.compat_flags = NTASI_RTKIT_COMPAT_LINUX_DCP_T8142;

        rc = asi_dcp_rtkit_transport_boot(&Head->Rtkit);
        if (rc == NTASI_RTKIT_RUNTIME_ERR_TIMEOUT &&
            Head->Rtkit.rtkit.boot_mode == NTASI_RTKIT_BOOT_MODE_WAKE &&
            Head->Rtkit.rtkit.boot_step == NTASI_RTKIT_BOOT_STEP_WAIT_HELLO) {
            /* Hot-reload recovery: previous instance left IOP/AFK awake. */
            DispExtQuiesceLiveHead(Head);
            rc = asi_dcp_rtkit_transport_init(&Head->Rtkit, &Head->DcpDart.Runtime, &Head->Asc, &RtkitOps, Head, 200000u);
            if (rc == 0) {
                Head->Rtkit.rtkit.boot_mode = NTASI_RTKIT_BOOT_MODE_WAKE;
                Head->Rtkit.rtkit.compat_flags = NTASI_RTKIT_COMPAT_LINUX_DCP_T8142;
                rc = asi_dcp_rtkit_transport_boot(&Head->Rtkit);
            }
        }
        if ((rc == NTASI_RTKIT_RUNTIME_ERR_TIMEOUT &&
             Head->Rtkit.rtkit.boot_step == NTASI_RTKIT_BOOT_STEP_WAIT_HELLO) ||
            (rc == NTASI_RTKIT_RUNTIME_ERR_TRANSPORT &&
             Head->Rtkit.rtkit.boot_step == NTASI_RTKIT_BOOT_STEP_SEND_INIT)) {
            /* Crashed-firmware recovery: stop ASC CPU without touching PMGR and cold-boot RTKit. */
            (void)asi_dcp_rtkit_transport_abort_boot(&Head->Rtkit, 1000u);
            DispExtSleepMs(15u);
            rc = asi_dcp_rtkit_transport_init(&Head->Rtkit, &Head->DcpDart.Runtime, &Head->Asc, &RtkitOps, Head, 200000u);
            if (rc == 0) {
                Head->Rtkit.rtkit.boot_mode = NTASI_RTKIT_BOOT_MODE_COLD;
                Head->Rtkit.rtkit.compat_flags = NTASI_RTKIT_COMPAT_LINUX_DCP_T8142;
                rc = asi_dcp_rtkit_transport_boot(&Head->Rtkit);
            }
        }
        if (rc != 0) {
            Ctx->Status.ActiveStride = ((uint32_t)Head->Rtkit.rtkit.boot_step << 16) |
                                       (Head->Rtkit.rtkit.cpu_control_before_start & 0xFFFFu);
            Ctx->Status.FbIova[0] = ((uint64_t)Head->Rtkit.rtkit.cpu_status_before_start << 32) |
                                    Head->Rtkit.rtkit.last_rx_endpoint;
            Ctx->Status.FbIova[1] = Head->Rtkit.rtkit.last_rx_payload;
            Ctx->Status.LastError = rc;
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return STATUS_UNSUCCESSFUL;
        }
        Head->RtkitEndpointsMask =
            ((uint64_t)Head->Rtkit.rtkit.advertised_endpoints[1] << 32) |
            (uint64_t)Head->Rtkit.rtkit.advertised_endpoints[0];
        Ctx->Status.RtkitEndpointsMask = Head->RtkitEndpointsMask;
        Head->State = APPLE_DISPEXT_STATE_RTKIT_UP;
        Ctx->Status.State = APPLE_DISPEXT_STATE_RTKIT_UP;

        /* Step 4: Start AFK on EP 0x20 (System), 0x23 (iBoot), 0x24 (DPTX Ctrl), 0x2a (DPTX) */
        Ctx->Status.LastStep = STEP_START_AFK;
        RtlZeroMemory(&AfkOps, sizeof(AfkOps));
        AfkOps.allocate_pages = DispExtAfkAllocPages;
        AfkOps.release_pages = DispExtAfkReleasePages;
        AfkOps.send = DispExtAfkSend;
        AfkOps.read_barrier = DispExtMemoryBarrier;
        AfkOps.write_barrier = DispExtMemoryBarrier;

        (void)asi_dcp_afk_transport_init(&Head->AfkSystem, &Head->DcpDart.Runtime, DISPEXT_EP_SYSTEM, &AfkOps, Head);
        (void)asi_dcp_afk_transport_init(&Head->AfkIboot, &Head->DcpDart.Runtime, DISPEXT_EP_IBOOT, &AfkOps, Head);
        (void)asi_dcp_afk_transport_init(&Head->AfkDptxCtrl, &Head->DcpDart.Runtime, DISPEXT_EP_DPTX_CTRL, &AfkOps, Head);
        (void)asi_dcp_afk_transport_init(&Head->AfkDptx, &Head->DcpDart.Runtime, DISPEXT_EP_DPTX, &AfkOps, Head);

        /* Start 0x2d remote allocator first if advertised (prevents DART faults on T8142) */
        if ((Head->RtkitEndpointsMask & (UINT64_C(1) << DISPEXT_EP_REMOTE_ALLOC)) != 0u) {
            (void)ntasi_rtkit_runtime_start_endpoint(&Head->Rtkit.rtkit, DISPEXT_EP_REMOTE_ALLOC);
        }
        (void)ntasi_rtkit_runtime_start_endpoint(&Head->Rtkit.rtkit, DISPEXT_EP_SYSTEM);
        (void)ntasi_rtkit_runtime_start_endpoint(&Head->Rtkit.rtkit, DISPEXT_EP_IBOOT);
        (void)ntasi_rtkit_runtime_start_endpoint(&Head->Rtkit.rtkit, DISPEXT_EP_DPTX_CTRL);
        (void)ntasi_rtkit_runtime_start_endpoint(&Head->Rtkit.rtkit, DISPEXT_EP_DPTX);

        (void)asi_dcp_afk_transport_start(&Head->AfkSystem);
        (void)asi_dcp_afk_transport_start(&Head->AfkIboot);
        (void)asi_dcp_afk_transport_start(&Head->AfkDptxCtrl);
        (void)asi_dcp_afk_transport_start(&Head->AfkDptx);

        /* Also start advertised firmware 27.x auxiliary service endpoints in 0x20..0x2f
         * (AV_VIDEO 0x2b, DPAVSERV 0x28, AV 0x29, DPDEV 0x27, DPSAC 0x26, 0x25, 0x21, 0x22). */
        {
            static const uint8_t AuxEps[] = {
                0x21u, 0x22u, 0x25u, 0x26u, 0x27u, 0x28u, 0x29u, 0x2bu
            };
            uint32_t a;
            Head->AuxAfkCount = 0u;
            for (a = 0u; a < ARRAYSIZE(AuxEps) && Head->AuxAfkCount < DISPEXT_MAX_AUX_AFK; a++) {
                uint8_t ep = AuxEps[a];
                if ((Head->RtkitEndpointsMask & (UINT64_C(1) << ep)) != 0u) {
                    uint32_t idx = Head->AuxAfkCount;
                    RtlZeroMemory(&Head->AuxAfk[idx], sizeof(Head->AuxAfk[idx]));
                    if (asi_dcp_afk_transport_init(&Head->AuxAfk[idx].Afk, &Head->DcpDart.Runtime, ep, &AfkOps, Head) == ASI_DCP_AFK_TRANSPORT_OK) {
                        Head->AuxAfk[idx].Endpoint = ep;
                        Head->AuxAfk[idx].Active = TRUE;
                        Head->AuxAfkCount++;
                        if (ntasi_rtkit_runtime_start_endpoint(&Head->Rtkit.rtkit, ep) == NTASI_RTKIT_RUNTIME_OK) {
                            (void)asi_dcp_afk_transport_start(&Head->AuxAfk[idx].Afk);
                        }
                        for (Polls = 0; Polls < 4u; Polls++) {
                            DispExtPumpOnce(Head);
                            DispExtDrainAllRx(Head);
                        }
                    }
                }
            }
        }

        /* Wait for all 4 core AFK endpoints (0x20, 0x23, 0x24, 0x2a) to reach STARTED */
        for (Polls = 0; Polls < 3000u; Polls++) {
            DispExtPumpOnce(Head);
            DispExtDrainAllRx(Head);
            if (Head->AfkSystem.afk.state == NTASI_AFK_STATE_STARTED &&
                Head->AfkIboot.afk.state == NTASI_AFK_STATE_STARTED &&
                Head->AfkDptxCtrl.afk.state == NTASI_AFK_STATE_STARTED &&
                Head->AfkDptx.afk.state == NTASI_AFK_STATE_STARTED) {
                break;
            }
            DispExtSleepMs(1u);
        }
        /* Give auxiliary AFK endpoints up to 500 ms to reach STARTED */
        for (Polls = 0; Polls < 500u; Polls++) {
            BOOLEAN AllAuxStarted = TRUE;
            uint32_t k;
            DispExtPumpOnce(Head);
            DispExtDrainAllRx(Head);
            for (k = 0u; k < Head->AuxAfkCount; k++) {
                if (Head->AuxAfk[k].Active) {
                    if (Head->AuxAfk[k].Afk.afk.state == NTASI_AFK_STATE_STARTED) {
                        Head->AuxAfk[k].Started = TRUE;
                    } else {
                        AllAuxStarted = FALSE;
                    }
                }
            }
            if (AllAuxStarted) {
                break;
            }
            DispExtSleepMs(1u);
        }
        if (Head->AfkSystem.afk.state != NTASI_AFK_STATE_STARTED ||
            Head->AfkIboot.afk.state != NTASI_AFK_STATE_STARTED ||
            Head->AfkDptxCtrl.afk.state != NTASI_AFK_STATE_STARTED ||
            Head->AfkDptx.afk.state != NTASI_AFK_STATE_STARTED) {
            Ctx->Status.ActiveStride =
                ((uint32_t)(Head->AfkSystem.afk.state & 0xFFu) << 24) |
                ((uint32_t)(Head->AfkIboot.afk.state & 0xFFu) << 16) |
                ((uint32_t)(Head->AfkDptxCtrl.afk.state & 0xFFu) << 8) |
                (uint32_t)(Head->AfkDptx.afk.state & 0xFFu);
            Ctx->Status.LastError = -152;
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return STATUS_IO_TIMEOUT;
        }

        /* Allocate OOL TX/RX buffers for EP 0x2a (DPTX) and EP 0x23 (iBoot AFKV2) */
        Status = DispExtAllocAndMapDmaBuf(&Head->DcpDart.Runtime, DISPEXT_OOL_BUF_SIZE, MmNonCached, &Head->DptxTxBuf);
        if (!NT_SUCCESS(Status)) {
            Ctx->Status.LastError = (int32_t)Status;
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return Status;
        }
        Status = DispExtAllocAndMapDmaBuf(&Head->DcpDart.Runtime, DISPEXT_OOL_BUF_SIZE, MmNonCached, &Head->DptxRxBuf);
        if (!NT_SUCCESS(Status)) {
            Ctx->Status.LastError = (int32_t)Status;
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return Status;
        }
        Status = DispExtAllocAndMapDmaBuf(&Head->DcpDart.Runtime, DISPEXT_OOL_BUF_SIZE, MmNonCached, &Head->IbootTxBuf);
        if (!NT_SUCCESS(Status)) {
            Ctx->Status.LastError = (int32_t)Status;
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return Status;
        }
        Status = DispExtAllocAndMapDmaBuf(&Head->DcpDart.Runtime, DISPEXT_OOL_BUF_SIZE, MmNonCached, &Head->IbootRxBuf);
        if (!NT_SUCCESS(Status)) {
            Ctx->Status.LastError = (int32_t)Status;
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return Status;
        }

        /* Init legacy v1 iBoot runtime */
        RtlZeroMemory(&IbootOps, sizeof(IbootOps));
        IbootOps.allocate_pages = DispExtIbootAllocPages;
        IbootOps.release_pages = DispExtIbootReleasePages;
        IbootOps.pump = DispExtPumpOnce;
        IbootOps.read_barrier = DispExtMemoryBarrier;
        IbootOps.write_barrier = DispExtMemoryBarrier;

        rc = asi_dcp_iboot_runtime_init(&Head->Iboot, &Head->AfkIboot, &Head->DcpDart.Runtime, &IbootOps, Head, 200000u);
        if (rc != 0) {
            Ctx->Status.LastError = rc;
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return STATUS_UNSUCCESSFUL;
        }
        Head->AfkReady = TRUE;
    } else {
        Ctx->Status.RtkitEndpointsMask = Head->RtkitEndpointsMask;
    }

    /* Step 5: Discover dcpdptx-port-epic:0 (0x2a) and disp0/dispext-service (0x23) */
    if (Head->State < APPLE_DISPEXT_STATE_DPTX_READY) {
        Ctx->Status.LastStep = STEP_DISCOVER_SERVICES;
        for (Polls = 0; Polls < 2000u && !Head->DptxAnnounced; Polls++) {
            DispExtPumpOnce(Head);
            DispExtDrainAllRx(Head);
            if (!Head->DptxAnnounced) {
                DispExtSleepMs(1u);
            }
        }
        Ctx->Status.ActiveStride =
            ((Head->SysRxCount & 0xFFu) << 24) |
            ((Head->CtrlRxCount & 0xFFu) << 16) |
            ((Head->DptxRxCount & 0xFFu) << 8) |
            (Head->DptxAnnounced ? 0x80u : 0u) |
            (Head->DptxChannel & 0x7Fu);
        if (!Head->DptxAnnounced) {
            Ctx->Status.FbIova[0] = Head->FirstDptxHdr ? Head->FirstDptxHdr : Head->FirstCtrlHdr;
            Ctx->Status.LastError = -201;
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return STATUS_IO_TIMEOUT;
        }
        /* Settle up to 300 ms, exiting early after >= 50 ms once core + aux services announce */
        {
            ULONGLONG StartMs = DispExtNowMs();
            ULONGLONG EndMs = StartMs + 300ULL;
            do {
                DispExtPumpOnce(Head);
                DispExtDrainAllRx(Head);
                if (Head->IbootAnnounced && Head->DpavAnnounced && Head->AvAudioAnnounced &&
                    (DispExtNowMs() - StartMs) >= 50ULL) {
                    break;
                }
                if (DispExtNowMs() >= EndMs) {
                    break;
                }
                DispExtSleepMs(1u);
            } while (DispExtNowMs() < EndMs);
        }
        /* Match Linux iomfb_iboot.c: power off fresh iBoot session right after discovery
         * so the pipe does not scan out a null surface before boot SET_SURFACE. */
        if (Head->IbootAnnounced) {
            ReqLen = asi_dcp_ib_set_power_pack(false, Req);
            (VOID)DispExtIbootCmd(
                Head, ASI_DCP_IB_OP_SET_POWER, Req, ReqLen, NULL, 0u, NULL, TRUE);
            DispExtPumpForMs(Head, 50u);
        }
        Head->State = APPLE_DISPEXT_STATE_DPTX_READY;
        Ctx->Status.State = APPLE_DISPEXT_STATE_DPTX_READY;
    }

    /* Step 6: Verify DP cable is connected, then DPTX validate_connection + connect */
    {
        APPLE_TYPEC_DP_STATE_REQUEST SReq;
        APPLE_TYPEC_DP_STATE_RESPONSE SResp;
        RtlZeroMemory(&SReq, sizeof(SReq));
        RtlZeroMemory(&SResp, sizeof(SResp));
        SReq.PortIndex = Head->PortIndex;
        if (NT_SUCCESS(DispExtCallTypeCIoctl(
                IOCTL_APPLE_TYPEC_DP_GET_STATE, &SReq, sizeof(SReq), &SResp, sizeof(SResp))) &&
            SResp.DpConn == 0u) {
            Ctx->Status.DpConnected = 0u;
            Ctx->PortIndex = 0xFFFFFFFFu;
            if (SelectedPort < APPLE_TYPEC_MAX_PORTS) {
                Ctx->PortBackoffUntilMs[SelectedPort] = DispExtNowMs() + 500ULL;
            }
            return STATUS_DEVICE_NOT_CONNECTED;
        }
        /* Ensure ATCPHY AUX + DPXBAR are active before asserting HPD to dcpext */
        {
            APPLE_TYPEC_DP_RATE_REQUEST RReq;
            RtlZeroMemory(&RReq, sizeof(RReq));
            RReq.PortIndex = Head->PortIndex;
            RReq.LinkRateMbps = (SResp.LinkRateMbps != 0u) ? SResp.LinkRateMbps : 5400u;
            RReq.BringXbarUp = 1u;
            (VOID)DispExtCallTypeCIoctl(IOCTL_APPLE_TYPEC_DP_SET_RATE, &RReq, sizeof(RReq), NULL, 0);
            Head->LinkRateMbps = RReq.LinkRateMbps;
            Head->LinkRateEnum = DispExtMbpsToRateEnum(RReq.LinkRateMbps);
            Head->MaxLanes = (SResp.MaxLanes >= 2u && SResp.MaxLanes <= 4u) ? SResp.MaxLanes : 2u;
            Head->ActiveLanes = Head->MaxLanes;
            Ctx->Status.LinkRateMbps = RReq.LinkRateMbps;
            Ctx->Status.ActiveLanes = Head->ActiveLanes;
        }
    }
    {
        uint32_t Target = asi_dcpdptx_target(0u, (uint8_t)Head->PortIndex, 0u, true);
        uint32_t ConnectUnk = Head->DptxWireV2 ? 0x100u : 0x0u;
        NTSTATUS ValSt;
        NTSTATUS ReqSt;
        NTSTATUS HpdSt;

        Head->LinkCfgCalls = 0u;
        Head->InLinkConfigChange = FALSE;
        Ctx->DptxTrace.FirstCount = 0u;

        Ctx->Status.LastStep = STEP_DPTX_CONNECT;
        asi_dcpdptx_connection_cmd_pack(0x100u, Target, ConnCmd);
        ValSt = DispExtDptxSvcCall(Head, 0u, 12u, ConnCmd, sizeof(ConnCmd), 40u, sizeof(ConnCmd), 40u);

        asi_dcpdptx_connection_cmd_pack(ConnectUnk, Target, ConnCmd);
        Status = DispExtDptxSvcCall(Head, 0u, 11u, ConnCmd, sizeof(ConnCmd), 24u, sizeof(ConnCmd), 24u);
        if (!NT_SUCCESS(Status)) {
            Ctx->Status.FbIova[0] = ((uint64_t)(uint32_t)ValSt << 32) | (uint32_t)Status;
            Ctx->Status.FbIova[1] = Head->DptxReplyRetcode;
            Ctx->Status.LastError = -211;
            DispExtTeardownLink(Ctx, Head);
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return Status;
        }
        Ctx->Status.DpConnected = 1u;

        /* Step 7: DPTX request_display + wait briefly for initial link-config callbacks */
        Ctx->Status.LastStep = STEP_DPTX_REQUEST_DISP;
        ReqSt = DispExtDptxSvcCall(Head, 0u, 6u, NULL, 0u, 16u, 0u, 16u);
        if (!NT_SUCCESS(ReqSt)) {
            Ctx->Status.FbIova[0] = (uint32_t)ReqSt;
            Ctx->Status.FbIova[1] = Head->DptxReplyRetcode;
            Ctx->Status.LastError = -212;
            DispExtTeardownLink(Ctx, Head);
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return ReqSt;
        }
        {
            ULONGLONG EndMs = DispExtNowMs() + 300ULL;
            while (Head->LinkCfgCalls == 0u && DispExtNowMs() < EndMs) {
                DispExtPumpOnce(Head);
                DispExtDrainAllRx(Head);
                if (Head->LinkCfgCalls == 0u) {
                    DispExtSleepMs(1u);
                }
            }
        }

        /* Step 8: DPTX set_hpd(true) + brief pump for initial DP link training callbacks */
        Ctx->Status.LastStep = STEP_DPTX_SET_HPD;
        asi_dcpdptx_hotplug_cmd_pack(true, HpdCmd);
        HpdSt = DispExtDptxSvcCall(Head, 8u, 8u, HpdCmd, sizeof(HpdCmd), 12u, sizeof(HpdCmd), 12u);
        if (!NT_SUCCESS(HpdSt)) {
            Ctx->Status.FbIova[0] = (uint32_t)HpdSt;
            Ctx->Status.FbIova[1] = Head->DptxReplyRetcode;
            Ctx->Status.LastError = -213;
            DispExtTeardownLink(Ctx, Head);
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return HpdSt;
        }
        DispExtPumpForMs(Head, 40u);
    }

    /* Step 9a: Discover 0x23 iBoot (AFKV2 or legacy v1) BEFORE waiting for HPD */
    Ctx->Status.LastStep = STEP_IBOOT_WAIT_HPD;
    if (!Head->IbootAnnounced) {
        for (Polls = 0; Polls < 500u && !Head->IbootAnnounced; Polls++) {
            DispExtPumpOnce(Head);
            DispExtDrainAllRx(Head);
            if (!Head->IbootAnnounced) {
                DispExtSleepMs(1u);
            }
        }
    }
    if (!Head->IbootWireV2 && !Head->Iboot.service_ready) {
        rc = asi_dcp_iboot_runtime_discover(&Head->Iboot);
        if (rc != ASI_DCP_IBOOT_RUNTIME_OK) {
            Ctx->Status.LastError = rc;
            DispExtTeardownLink(Ctx, Head);
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return STATUS_IO_TIMEOUT;
        }
    }

    /* Step 10: Wait for HPD + modes FIRST (pumping EP 0x2a callbacks while DP link trains) */
    for (Polls = 0; Polls < 200u; Polls++) {
        ULONG Sub;
        if (InterlockedCompareExchange(&Ctx->Stopping, 0, 0) != 0) {
            return STATUS_CANCELLED;
        }
        if (Head->State == APPLE_DISPEXT_STATE_ERROR) {
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return STATUS_DEVICE_HARDWARE_ERROR;
        }
        for (Sub = 0; Sub < 4u; Sub++) {
            DispExtPumpOnce(Head);
            DispExtDrainAllRx(Head);
            if (Head->State == APPLE_DISPEXT_STATE_ERROR) {
                DispExtRecordPortBringupFailure(Ctx, SelectedPort);
                return STATUS_DEVICE_HARDWARE_ERROR;
            }
            DispExtSleepMs(1u);
        }

        ReqLen = asi_dcp_ib_get_hpd_pack(Req);
        RespLen = 0;
        rc = DispExtIbootCmd(
            Head, ASI_DCP_IB_OP_GET_HPD, Req, ReqLen, Resp, sizeof(Resp), &RespLen, FALSE);
        if (Head->State == APPLE_DISPEXT_STATE_ERROR) {
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return STATUS_DEVICE_HARDWARE_ERROR;
        }
        if (rc == ASI_DCP_IBOOT_RUNTIME_OK && RespLen >= ASI_DCP_IB_RXHDR_SIZE + ASI_DCP_GET_HPD_RESP_SIZE) {
            if (asi_dcp_ib_get_hpd_parse(
                    Resp + ASI_DCP_IB_RXHDR_SIZE, RespLen - ASI_DCP_IB_RXHDR_SIZE,
                    &Hpd, &TimingCnt, &ColorCnt) == ASI_DCP_OK) {
                Ctx->Status.Hpd = Hpd ? 1u : 0u;
                Ctx->Status.TimingModeCount = TimingCnt;
                Ctx->Status.ColorModeCount = ColorCnt;
                if (Hpd && TimingCnt > 0u && ColorCnt > 0u) {
                    break;
                }
            }
        }
    }

    if (!Hpd || TimingCnt == 0u) {
        Ctx->Status.LastError = -202;
        DispExtTeardownLink(Ctx, Head);
        DispExtRecordPortBringupFailure(Ctx, SelectedPort);
        return STATUS_DEVICE_NOT_CONNECTED;
    }
    Head->State = APPLE_DISPEXT_STATE_HPD_HIGH;
    Ctx->Status.State = APPLE_DISPEXT_STATE_HPD_HIGH;

    /* Step 9b (AFK v1 order matching aura/src/display.c:808-817): power on first,
     * settle 150 ms, then attempt real EDID retrieval before querying/selecting modes. */
    if (!Head->IbootWireV2) {
        if (Head->FbMapped[0] && Ctx->Fb[0].CpuVa != NULL) {
            DispExtClearFb0BlackLocked(Ctx, 0u);
        }
        Ctx->Status.LastStep = STEP_IBOOT_SET_POWER;
        ReqLen = asi_dcp_ib_set_power_pack(true, Req);
        rc = DispExtIbootCmd(Head, ASI_DCP_IB_OP_SET_POWER, Req, ReqLen, NULL, 0u, NULL, TRUE);
        if (rc == ASI_DCP_IBOOT_RUNTIME_OK) {
            Ctx->Status.PowerOn = 1u;
        } else {
            Ctx->Status.LastError = rc;
            Ctx->Status.FbIova[1] = ((uint64_t)(uint32_t)rc << 32) | (uint64_t)Head->IbootReplyRetcode;
            if (Head->Iboot.channel_dirty != 0) {
                DispExtTeardownLink(Ctx, Head);
                DispExtRecordPortBringupFailure(Ctx, SelectedPort);
                return STATUS_IO_DEVICE_ERROR;
            }
        }
        DispExtPumpForMs(Head, 100u);
        DispExtReadRealEdid(Ctx, Head);
    }

    /* Step 11: Query timing & color modes */
    Ctx->Status.LastStep = STEP_IBOOT_GET_MODES;
    ReqLen = asi_dcp_ib_get_timing_modes_pack(Req);
    RespLen = 0;
    rc = DispExtIbootCmd(
        Head, ASI_DCP_IB_OP_GET_TIMING_MODES, Req, ReqLen, Resp, sizeof(Resp), &RespLen, FALSE);
    if (rc != ASI_DCP_IBOOT_RUNTIME_OK || RespLen <= ASI_DCP_IB_RXHDR_SIZE) {
        Ctx->Status.LastError = rc;
        DispExtTeardownLink(Ctx, Head);
        DispExtRecordPortBringupFailure(Ctx, SelectedPort);
        return STATUS_IO_DEVICE_ERROR;
    }
    {
        const uint8_t *Body = Resp + ASI_DCP_IB_RXHDR_SIZE;
        size_t BodyLen = RespLen - ASI_DCP_IB_RXHDR_SIZE;
        uint32_t Count = 0;
        uint32_t EdidPrefW = 0u, EdidPrefH = 0u, EdidMaxW = 0u, EdidMaxH = 0u;
        uint32_t PrefixEnd = 0u;
        (void)asi_dcp_ib_timing_modes_count_parse(Body, BodyLen, &Count);
        if (Count > APPLE_DISPEXT_MAX_MODES) Count = APPLE_DISPEXT_MAX_MODES;
        Ctx->TimingModeCount = Count;
        Ctx->Status.TimingModeCount = Count;

        for (i = 0; i < Count; i++) {
            uint32_t Valid = 0, W = 0, H = 0, Fps = 0;
            if (asi_dcp_timing_mode_at_parse(Body, BodyLen, i, &Valid, &W, &H, &Fps) == ASI_DCP_OK) {
                uint32_t FpsInt = Fps >> 16;
                Ctx->Status.Modes[i].Valid = Valid;
                Ctx->Status.Modes[i].Width = W;
                Ctx->Status.Modes[i].Height = H;
                Ctx->Status.Modes[i].FpsFrac = (uint16_t)(Fps & 0xFFFFu);
                Ctx->Status.Modes[i].FpsInt = (uint16_t)FpsInt;
                /* Preserve exact 24-byte record including firmware-owned padding */
                RtlCopyMemory(Ctx->RawTimingModes[i], Body + 4u + (size_t)i * ASI_DCP_TIMING_MODE_SIZE, ASI_DCP_TIMING_MODE_SIZE);
                Ctx->Status.Modes[i].Reserved[0] = 0u;
                Ctx->Status.Modes[i].Reserved[1] = DispExtGet32(Ctx->RawTimingModes[i] + 16u);
            }
        }

        /* Detect DCP's built-in 60.00 Hz virtual fallback prefix (e.g. [0..17] up to
         * >=3840x2160 followed by a sharp drop back to <=1280 wide real EDID modes). */
        for (i = 0; i + 1u < Count; i++) {
            if (!Ctx->Status.Modes[i].Valid ||
                Ctx->Status.Modes[i].FpsInt != 60u ||
                Ctx->Status.Modes[i].FpsFrac != 0u) {
                break;
            }
            if (i + 1u >= 10u &&
                Ctx->Status.Modes[i].Width >= 3840u &&
                Ctx->Status.Modes[i].Height >= 2160u &&
                Ctx->Status.Modes[i + 1u].Valid &&
                Ctx->Status.Modes[i + 1u].Width <= 1280u) {
                PrefixEnd = i + 1u;
                break;
            }
        }
        for (i = 0; i < PrefixEnd; i++) {
            Ctx->Status.Modes[i].Reserved[0] |= APPLE_DISPEXT_TIMING_FLAG_SYNTHETIC;
        }

        if (Ctx->EdidLength >= 128u) {
            DispExtParseEdidBounds(Ctx->EdidData, Ctx->EdidLength, &EdidPrefW, &EdidPrefH, &EdidMaxW, &EdidMaxH);
            if (EdidMaxW >= 640u && EdidMaxH >= 480u) {
                for (i = 0; i < Count; i++) {
                    if (Ctx->Status.Modes[i].Width > EdidMaxW ||
                        Ctx->Status.Modes[i].Height > EdidMaxH) {
                        Ctx->Status.Modes[i].Reserved[0] |= APPLE_DISPEXT_TIMING_FLAG_SYNTHETIC;
                    }
                }
            }
        }

        BestScore = 0ULL;
        BestIdx = 0u;
        for (i = 0; i < Count; i++) {
            uint32_t Valid = Ctx->Status.Modes[i].Valid;
            uint32_t W = Ctx->Status.Modes[i].Width;
            uint32_t H = Ctx->Status.Modes[i].Height;
            uint32_t FpsInt = Ctx->Status.Modes[i].FpsInt;
            uint32_t CandStride = ((W * 4u) + 63u) & ~63u;
            BOOLEAN IsSynth = ((Ctx->Status.Modes[i].Reserved[0] & APPLE_DISPEXT_TIMING_FLAG_SYNTHETIC) != 0u);
            BOOLEAN MatchesEdidPref = (EdidPrefW > 0u && W == EdidPrefW && H == EdidPrefH);
            if (Valid && W > 0u && H > 0u && ((uint64_t)CandStride * (uint64_t)H) <= DISPEXT_FB_SIZE) {
                uint64_t Score =
                    ((IsSynth ? 0ULL : 1ULL) << 50) |
                    ((MatchesEdidPref ? 1ULL : 0ULL) << 49) |
                    (((uint64_t)W * (uint64_t)H) << 16) |
                    (uint64_t)FpsInt;
                if (Score > BestScore) {
                    BestScore = Score;
                    BestIdx = i;
                }
            }
        }
    }

    ReqLen = asi_dcp_ib_get_color_modes_pack(Req);
    RespLen = 0;
    rc = DispExtIbootCmd(
        Head, ASI_DCP_IB_OP_GET_COLOR_MODES, Req, ReqLen, Resp, sizeof(Resp), &RespLen, FALSE);
    if (rc != ASI_DCP_IBOOT_RUNTIME_OK || RespLen <= ASI_DCP_IB_RXHDR_SIZE) {
        Ctx->Status.LastError = rc;
        DispExtTeardownLink(Ctx, Head);
        DispExtRecordPortBringupFailure(Ctx, SelectedPort);
        return STATUS_IO_DEVICE_ERROR;
    }
    {
        const uint8_t *Body = Resp + ASI_DCP_IB_RXHDR_SIZE;
        size_t BodyLen = RespLen - ASI_DCP_IB_RXHDR_SIZE;
        uint32_t Count = 0;
        uint32_t BestColor = 0;
        uint32_t BestColorScore = 0;
        uint32_t BestHdrColor = 0xFFFFFFFFu;
        uint32_t BestHdrScore = 0u;
        (void)asi_dcp_ib_color_modes_count_parse(Body, BodyLen, &Count);
        if (Count > 16u) Count = 16u;
        Ctx->ColorModeCount = Count;
        Ctx->Status.ColorModeCount = Count;

        for (i = 0; i < Count; i++) {
            uint32_t Valid = 0, Col = 0, Eotf = 0, Enc = 0, Bpp = 0;
            if (asi_dcp_color_mode_at_parse(Body, BodyLen, i, &Valid, &Col, &Eotf, &Enc, &Bpp) == ASI_DCP_OK) {
                uint32_t CScore = 0;
                RtlCopyMemory(Ctx->RawColorModes[i], Body + 4u + (size_t)i * ASI_DCP_COLOR_MODE_SIZE, ASI_DCP_COLOR_MODE_SIZE);
                if (Valid) {
                    /*
                     * Prefer 8-bit SDR RGB (Enc=1, BT601_709, Bpp=32) for native
                     * DisplayPort sinks, falling back to SDR YCbCr 4:4:4 (Enc=3, Bpp=32).
                     */
                    if (Enc == ASI_DCP_ENC_RGB) {
                        if (Col == ASI_DCP_CLR_BT601_709 && Eotf == ASI_DCP_EOTF_GAMMA_SDR && Bpp == 32u) {
                            CScore = 120u;
                        } else if (Bpp == 32u) {
                            CScore = 90u;
                        } else if (Bpp == 24u) {
                            CScore = 60u;
                        } else {
                            CScore = 20u;
                        }
                        if (Col == 3u && Eotf == 2u && Bpp >= 40u) {
                            uint32_t HScore = Bpp;
                            if (HScore > BestHdrScore) {
                                BestHdrScore = HScore;
                                BestHdrColor = i;
                            }
                        }
                    } else if (Enc == ASI_DCP_ENC_YCBCR_444 && Col == ASI_DCP_CLR_BT601_709 &&
                               Eotf == ASI_DCP_EOTF_GAMMA_SDR && Bpp == 32u) {
                        CScore = 100u;
                    }
                    if (CScore > BestColorScore) {
                        BestColorScore = CScore;
                        BestColor = i;
                    }
                }
            }
        }
        Ctx->ActiveColorIdx = BestColor;
        Ctx->SdrColorIdx = BestColor;
        Ctx->HdrColorIdx = BestHdrColor;
        Ctx->HdrActive = FALSE;
    }

    Ctx->ActiveTimingIdx = BestIdx;
    Ctx->Status.ActiveWidth  = Ctx->Status.Modes[BestIdx].Width;
    Ctx->Status.ActiveHeight = Ctx->Status.Modes[BestIdx].Height;
    Ctx->Status.ActiveFps    = Ctx->Status.Modes[BestIdx].FpsInt +
                               ((Ctx->Status.Modes[BestIdx].FpsFrac >= 32768u) ? 1u : 0u);
    /* Align stride to 64 bytes */
    Ctx->Status.ActiveStride = ((Ctx->Status.ActiveWidth * 4u) + 63u) & ~63u;

    /* Step 11b (matching iomfb_iboot.c): Allocate shared triple-buffered scanout backing
     * pages once, map them into this head's dart-dispext SID 0, and submit boot SET_SURFACE
     * BEFORE SET_POWER(true) and SET_MODE so the pipe never fetches from a null surface base. */
    Ctx->Status.LastStep = STEP_ALLOC_FB;
    for (i = 0; i < DISPEXT_FB_COUNT; i++) {
        if (Ctx->Fb[i].CpuVa == NULL) {
            RtlZeroMemory(&Ctx->Fb[i], sizeof(Ctx->Fb[i]));
            if (DispExtAllocContigPages(
                    DISPEXT_FB_SIZE, MmWriteCombined,
                    &Ctx->Fb[i].CpuVa, &Ctx->Fb[i].PhysPages,
                    &Ctx->Fb[i].PageCount, &Ctx->Fb[i].Size) != 0) {
                Ctx->Status.LastError = (int32_t)STATUS_INSUFFICIENT_RESOURCES;
                DispExtTeardownLink(Ctx, Head);
                DispExtRecordPortBringupFailure(Ctx, SelectedPort);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
        }
        if (!Head->FbMapped[i]) {
            uint64_t MappedIova = 0u;
            int MapRc;
            if (Head->DcpDart.Runtime.iova_base == Head->DispDart.Runtime.iova_base &&
                Head->DcpDart.Runtime.page_count == Head->DispDart.Runtime.page_count) {
                MapRc = ntasi_dart_handoff_find_common_range(
                    &Head->DcpDart.Runtime, &Head->DispDart.Runtime,
                    Ctx->Fb[i].PageCount, &MappedIova);
                if (MapRc == NTASI_DART_HANDOFF_OK) {
                    MapRc = ntasi_dart_handoff_map_pages_at(
                        &Head->DcpDart.Runtime, MappedIova,
                        Ctx->Fb[i].PhysPages, Ctx->Fb[i].PageCount);
                    if (MapRc == NTASI_DART_HANDOFF_OK) {
                        MapRc = ntasi_dart_handoff_map_pages_at(
                            &Head->DispDart.Runtime, MappedIova,
                            Ctx->Fb[i].PhysPages, Ctx->Fb[i].PageCount);
                        if (MapRc != NTASI_DART_HANDOFF_OK) {
                            (void)ntasi_dart_handoff_unmap(
                                &Head->DcpDart.Runtime, MappedIova,
                                (uint64_t)Ctx->Fb[i].PageCount * NTASI_DART_PAGE_SIZE);
                        }
                    }
                }
            } else {
                MapRc = ntasi_dart_handoff_map_pages(
                    &Head->DispDart.Runtime, Ctx->Fb[i].PhysPages,
                    Ctx->Fb[i].PageCount, &MappedIova);
            }
            if (MapRc != NTASI_DART_HANDOFF_OK) {
                Ctx->Status.LastError = MapRc;
                DispExtTeardownLink(Ctx, Head);
                DispExtRecordPortBringupFailure(Ctx, SelectedPort);
                return STATUS_UNSUCCESSFUL;
            }
            Head->FbIova[i] = MappedIova;
            Head->FbMapped[i] = TRUE;
        }
        Ctx->FbSupersededUs[i] = 0ULL;
        if (i < ARRAYSIZE(Ctx->Status.FbIova)) {
            Ctx->Status.FbIova[i] = Head->FbIova[i];
        }
    }
    if (Head->IbootWireV2) {
        if (Ctx->Fb[0].CpuVa != NULL &&
            Ctx->Status.ActiveWidth > 0u &&
            Ctx->Status.ActiveHeight > 0u &&
            Ctx->Status.ActiveStride >= Ctx->Status.ActiveWidth * 4u &&
            (uint64_t)Ctx->Status.ActiveStride * (uint64_t)Ctx->Status.ActiveHeight <= Ctx->Fb[0].Size) {
            RtlZeroMemory(
                Ctx->Fb[0].CpuVa,
                (size_t)Ctx->Status.ActiveStride * (size_t)Ctx->Status.ActiveHeight);
            DispExtDrainWriteCombine();
        }
        (VOID)DispExtSwapBuffer(Ctx, Head, 0u);
        DispExtPumpForMs(Head, 50u);

        /* Step 9b (AFK v2): SET_POWER(true) AFTER boot surface + 150 ms settle pump */
        Ctx->Status.LastStep = STEP_IBOOT_SET_POWER;
        ReqLen = asi_dcp_ib_set_power_pack(true, Req);
        rc = DispExtIbootCmd(Head, ASI_DCP_IB_OP_SET_POWER, Req, ReqLen, NULL, 0u, NULL, TRUE);
        if (rc == ASI_DCP_IBOOT_RUNTIME_OK) {
            Ctx->Status.PowerOn = 1u;
        } else {
            Ctx->Status.LastError = rc;
            Ctx->Status.FbIova[1] = ((uint64_t)(uint32_t)rc << 32) | (uint64_t)Head->IbootReplyRetcode;
        }
        DispExtPumpForMs(Head, 150u);
    }

    /* Step 12: SET_MODE with fallback across up to 6 candidates on firmware NAK (-159) */
    {
        BOOLEAN Tried[APPLE_DISPEXT_MAX_MODES];
        uint32_t EdidPrefW = 0u, EdidPrefH = 0u, EdidMaxW = 0u, EdidMaxH = 0u;
        uint32_t Attempt;
        uint32_t Retry;
        uint32_t CandIdx = BestIdx;

        RtlZeroMemory(Tried, sizeof(Tried));
        if (Ctx->EdidLength >= 128u) {
            DispExtParseEdidBounds(Ctx->EdidData, Ctx->EdidLength, &EdidPrefW, &EdidPrefH, &EdidMaxW, &EdidMaxH);
        }
        Ctx->Status.LastStep = STEP_IBOOT_SET_MODE;
        for (Attempt = 0u; Attempt < 8u; Attempt++) {
            if (Attempt > 0u) {
                uint64_t NextScore = 0ULL;
                BOOLEAN FoundNext = FALSE;
                for (i = 0; i < Ctx->TimingModeCount && i < APPLE_DISPEXT_MAX_MODES; i++) {
                    uint32_t Valid = Ctx->Status.Modes[i].Valid;
                    uint32_t W = Ctx->Status.Modes[i].Width;
                    uint32_t H = Ctx->Status.Modes[i].Height;
                    uint32_t FpsInt = Ctx->Status.Modes[i].FpsInt;
                    uint32_t CandStride = ((W * 4u) + 63u) & ~63u;
                    BOOLEAN IsSynth;
                    BOOLEAN MatchesEdidPref;
                    uint64_t Score;
                    if (Tried[i] || !Valid || W == 0u || H == 0u ||
                        ((uint64_t)CandStride * (uint64_t)H) > DISPEXT_FB_SIZE) {
                        continue;
                    }
                    IsSynth = ((Ctx->Status.Modes[i].Reserved[0] & APPLE_DISPEXT_TIMING_FLAG_SYNTHETIC) != 0u);
                    MatchesEdidPref = (EdidPrefW > 0u && W == EdidPrefW && H == EdidPrefH);
                    Score =
                        ((IsSynth ? 0ULL : 1ULL) << 50) |
                        ((MatchesEdidPref ? 1ULL : 0ULL) << 49) |
                        (((uint64_t)W * (uint64_t)H) << 16) |
                        (uint64_t)FpsInt;
                    if (!FoundNext || Score > NextScore) {
                        NextScore = Score;
                        CandIdx = i;
                        FoundNext = TRUE;
                    }
                }
                if (!FoundNext) {
                    break;
                }
            }
            Tried[CandIdx] = TRUE;
            Ctx->ActiveTimingIdx     = CandIdx;
            Ctx->Status.ActiveWidth  = Ctx->Status.Modes[CandIdx].Width;
            Ctx->Status.ActiveHeight = Ctx->Status.Modes[CandIdx].Height;
            Ctx->Status.ActiveFps    = Ctx->Status.Modes[CandIdx].FpsInt +
                                       ((Ctx->Status.Modes[CandIdx].FpsFrac >= 32768u) ? 1u : 0u);
            Ctx->Status.ActiveStride = ((Ctx->Status.ActiveWidth * 4u) + 63u) & ~63u;

            ReqLen = asi_dcp_ib_set_mode_pack(
                Ctx->RawTimingModes[CandIdx],
                Ctx->RawColorModes[Ctx->ActiveColorIdx],
                Req);
            rc = DispExtIbootCmd(Head, ASI_DCP_IB_OP_SET_MODE, Req, ReqLen, NULL, 0u, NULL, TRUE);
            if (rc == ASI_DCP_IBOOT_RUNTIME_OK) {
                break;
            }
            if (Attempt == 0u && !Head->IbootWireV2 && Head->Iboot.channel_dirty == 0) {
                for (Retry = 0u; Retry < 2u && rc != ASI_DCP_IBOOT_RUNTIME_OK &&
                                 Head->Iboot.channel_dirty == 0; Retry++) {
                    DispExtPumpForMs(Head, 500u);
                    rc = DispExtIbootCmd(Head, ASI_DCP_IB_OP_SET_MODE, Req, ReqLen, NULL, 0u, NULL, TRUE);
                }
                if (rc == ASI_DCP_IBOOT_RUNTIME_OK) {
                    break;
                }
            } else if (!Head->IbootWireV2 && Head->Iboot.channel_dirty == 0 &&
                       rc != ASI_DCP_IBOOT_RUNTIME_ERR_FIRMWARE) {
                DispExtPumpForMs(Head, 500u);
                rc = DispExtIbootCmd(Head, ASI_DCP_IB_OP_SET_MODE, Req, ReqLen, NULL, 0u, NULL, TRUE);
                if (rc == ASI_DCP_IBOOT_RUNTIME_OK) {
                    break;
                }
            }
            if (rc == ASI_DCP_IBOOT_RUNTIME_ERR_FIRMWARE &&
                !Head->IbootWireV2 && Head->Iboot.channel_dirty == 0) {
                /* Mark rejected mode synthetic so IDD avoids advertising it */
                Ctx->Status.Modes[CandIdx].Reserved[0] |= APPLE_DISPEXT_TIMING_FLAG_SYNTHETIC;
                continue;
            }
            break;
        }
    }
    if (rc != ASI_DCP_IBOOT_RUNTIME_OK) {
        Ctx->Status.LastError = rc;
        Ctx->Status.FbIova[1] = ((uint64_t)(uint32_t)rc << 32) | (uint64_t)Head->IbootReplyRetcode;
        DispExtTeardownLink(Ctx, Head);
        DispExtRecordPortBringupFailure(Ctx, SelectedPort);
        return STATUS_IO_DEVICE_ERROR;
    }

    if (Ctx->Fb[0].CpuVa != NULL &&
        Ctx->Status.ActiveWidth > 0u &&
        Ctx->Status.ActiveHeight > 0u &&
        Ctx->Status.ActiveStride >= Ctx->Status.ActiveWidth * 4u &&
        (uint64_t)Ctx->Status.ActiveStride * (uint64_t)Ctx->Status.ActiveHeight <= Ctx->Fb[0].Size) {
        RtlZeroMemory(
            Ctx->Fb[0].CpuVa,
            (size_t)Ctx->Status.ActiveStride * (size_t)Ctx->Status.ActiveHeight);
        DispExtDrainWriteCombine();
    }

    /* Pump EP callbacks triggered by SET_MODE so link/xbar settles before post-modeset swap */
    for (Polls = 0; Polls < 10u; Polls++) {
        DispExtPumpOnce(Head);
        DispExtDrainAllRx(Head);
        DispExtSleepMs(2u);
    }

    /* Step 14: Post-modeset scanout swap with SMPTE pattern */
    Ctx->Status.LastStep = STEP_INITIAL_SWAP;
    Status = DispExtSwapBuffer(Ctx, Head, 0u);
    if (!NT_SUCCESS(Status)) {
        DispExtTeardownLink(Ctx, Head);
        DispExtRecordPortBringupFailure(Ctx, SelectedPort);
        return Status;
    }

    /* Step 14b: Now that DPTX link training, SET_MODE, and initial iBoot scanout
     * succeeded cleanly, open EP 0x37 IOMFB and probe one native D589 swap. */
    DispExtIomfbBringUp(Ctx, Head);
    if (Head->State == APPLE_DISPEXT_STATE_ERROR) {
        DispExtRecordPortBringupFailure(Ctx, SelectedPort);
        return STATUS_DEVICE_HARDWARE_ERROR;
    }
    if (!Head->IomfbSwapActive) {
        DispExtIomfbProbeSwap(Ctx, Head, 0u);
        if (Head->State == APPLE_DISPEXT_STATE_ERROR) {
            DispExtRecordPortBringupFailure(Ctx, SelectedPort);
            return STATUS_DEVICE_HARDWARE_ERROR;
        }
    }
    DispExtReleaseZombieSurfaceLocked(Head);

    if (Ctx->EdidLength == 0u && !Head->IbootWireV2) {
        DispExtReadRealEdid(Ctx, Head);
    }
    DispExtAvOpenAndReadElementsLocked(Ctx, Head);

    Ctx->Status.LastStep = STEP_STREAMING;
    Head->State = APPLE_DISPEXT_STATE_STREAMING;
    Ctx->Status.State = APPLE_DISPEXT_STATE_STREAMING;
    Ctx->Status.LastError = 0;
    Ctx->LastStreamingPort = Head->PortIndex;
    if (Head->PortIndex < APPLE_TYPEC_MAX_PORTS) {
        Ctx->PortBackoffUntilMs[Head->PortIndex] = 0ULL;
    }
    Ctx->StreamStartMs = DispExtNowMs();
    DispExtInvalidatePendingAndMarkDirty(Ctx);
    InterlockedExchange(&Ctx->PendingNativeNotify, 2);
    return STATUS_SUCCESS;
}

static VOID DispExtFreeOolBufLocked(_Inout_ PDISPEXT_HEAD Head, _Inout_ DISPEXT_DMA_BUF *Buf)
{
    if (Buf->Mapped && Head->DcpDart.Attached) {
        (void)ntasi_dart_handoff_unmap(&Head->DcpDart.Runtime, Buf->Iova, Buf->MappedLength);
    }
    if (Buf->CpuVa != NULL) {
        DispExtFreeContigPages(Buf->CpuVa, Buf->PhysPages, Buf->PageCount);
    }
    RtlZeroMemory(Buf, sizeof(*Buf));
}

static VOID DispExtFlushPendingNativeNotify(_Inout_ PDISPEXT_CONTEXT Ctx);

static VOID DispExtRecoverCrashedHeadLocked(_Inout_ PDISPEXT_CONTEXT Ctx, _Inout_ PDISPEXT_HEAD Head)
{
    APPLE_TYPEC_DP_RATE_REQUEST RateReq;
    uint32_t i;

    if (Head == NULL) {
        return;
    }

    KeWaitForSingleObject(&Ctx->FbLock, Executive, KernelMode, FALSE, NULL);
    Ctx->ModeGen++;
    Ctx->PendingFb = DISPEXT_FB_NONE;
    Ctx->FrontFb = 0u;
    for (i = 0u; i < DISPEXT_FB_COUNT; i++) {
        Ctx->FbSupersededUs[i] = 0ULL;
    }
    DispExtMarkAllFbFullDirtyLocked(Ctx);
    KeReleaseMutex(&Ctx->FbLock, FALSE);

    /* Stop ASC CPU without touching PMGR so DART L1/TTBR stays intact. */
    if (Head->CoprocBase != NULL && Head->Asc.ops.cpu_read32 != NULL && Head->Asc.ops.cpu_write32 != NULL) {
        (void)ntasi_asc_cpu_stop_bounded(&Head->Asc, 1000u);
    }
    DispExtSleepMs(15u);

    /* Release dynamically DART-mapped runtime buffers so IOVA space never leaks. */
    (void)asi_dcp_iboot_runtime_mark_firmware_quiesced(&Head->Iboot);
    (void)asi_dcp_iboot_runtime_release(&Head->Iboot);

    for (i = 0u; i < Head->AuxAfkCount; i++) {
        if (Head->AuxAfk[i].Active) {
            (void)asi_dcp_afk_transport_mark_firmware_quiesced(&Head->AuxAfk[i].Afk);
            (void)asi_dcp_afk_transport_release(&Head->AuxAfk[i].Afk);
        }
    }
    (void)asi_dcp_afk_transport_mark_firmware_quiesced(&Head->AfkDptx);
    (void)asi_dcp_afk_transport_release(&Head->AfkDptx);
    (void)asi_dcp_afk_transport_mark_firmware_quiesced(&Head->AfkDptxCtrl);
    (void)asi_dcp_afk_transport_release(&Head->AfkDptxCtrl);
    (void)asi_dcp_afk_transport_mark_firmware_quiesced(&Head->AfkIboot);
    (void)asi_dcp_afk_transport_release(&Head->AfkIboot);
    (void)asi_dcp_afk_transport_mark_firmware_quiesced(&Head->AfkSystem);
    (void)asi_dcp_afk_transport_release(&Head->AfkSystem);

    (void)asi_dcp_rtkit_transport_mark_firmware_quiesced(&Head->Rtkit);
    (void)asi_dcp_rtkit_transport_release(&Head->Rtkit);

    DispExtFreeOolBufLocked(Head, &Head->IbootTxBuf);
    DispExtFreeOolBufLocked(Head, &Head->IbootRxBuf);
    DispExtFreeOolBufLocked(Head, &Head->DptxTxBuf);
    DispExtFreeOolBufLocked(Head, &Head->DptxRxBuf);
    DispExtFreeOolBufLocked(Head, &Head->DpavTxBuf);
    DispExtFreeOolBufLocked(Head, &Head->DpavRxBuf);
    DispExtFreeOolBufLocked(Head, &Head->AvAudioTxBuf);
    DispExtFreeOolBufLocked(Head, &Head->AvAudioRxBuf);
    DispExtFreeOolBufLocked(Head, &Head->DcpepShmem);
    DispExtUnmapAllNativeSurfacesLocked(Head, FALSE);
    DispExtReleaseZombieSurfaceLocked(Head);
    InterlockedExchange(&Ctx->PendingNativeNotify, 1);
    if (Head->IomfbMappings != NULL) {
        for (i = 0u; i < DISPEXT_IOMFB_MAPPING_CAPACITY; i++) {
            if (Head->IomfbMappings[i].Used) {
                DispExtIomfbOpsReleaseMapping(Head, &Head->IomfbMappings[i]);
            }
        }
        RtlZeroMemory(Head->IomfbMappings,
                      (SIZE_T)DISPEXT_IOMFB_MAPPING_CAPACITY * sizeof(DISPEXT_IOMFB_MAPPING));
    }

    /* Keep Head->CoprocBase, DcpDart, DispDart, PiodmaDart, and FbMapped[]/FbIova[] intact. */
    RtlZeroMemory(&Head->Dcpep, sizeof(Head->Dcpep));
    RtlZeroMemory(&Head->Iomfb, sizeof(Head->Iomfb));
    Head->DcpepReady = FALSE;
    Head->IomfbClientActive = FALSE;
    Head->IomfbOpen = FALSE;
    Head->IomfbSwapActive = FALSE;
    Head->IomfbBringUpFailed = FALSE;
    Head->IomfbFirstSwapClearDone = FALSE;
    Head->DcpepPumpSpin = FALSE;
    Head->IomfbPendingSwapId = 0u;
    Head->IomfbSwapDoneSeen = FALSE;
    Head->IomfbSwapAbortSeen = FALSE;
    Head->IomfbConsecSwapFailures = 0u;
    RtlZeroMemory(&Head->Asc, sizeof(Head->Asc));
    RtlZeroMemory(&Head->Rtkit, sizeof(Head->Rtkit));
    RtlZeroMemory(&Head->AfkSystem, sizeof(Head->AfkSystem));
    RtlZeroMemory(&Head->AfkIboot, sizeof(Head->AfkIboot));
    RtlZeroMemory(&Head->AfkDptxCtrl, sizeof(Head->AfkDptxCtrl));
    RtlZeroMemory(&Head->AfkDptx, sizeof(Head->AfkDptx));
    RtlZeroMemory(&Head->AuxAfk, sizeof(Head->AuxAfk));
    Head->AuxAfkCount = 0u;
    Head->SysSeq = 0u;
    RtlZeroMemory(&Head->Iboot, sizeof(Head->Iboot));
    Head->SysRxCount = 0u;
    Head->CtrlRxCount = 0u;
    Head->DptxRxCount = 0u;
    Head->FirstDptxHdr = 0u;
    Head->FirstCtrlHdr = 0u;
    Head->RtkitEndpointsMask = 0u;
    Head->IbootAnnounced = FALSE;
    Head->IbootWireV2 = FALSE;
    Head->IbootChannel = 0u;
    Head->IbootSeq = 0u;
    Head->IbootCmdId = 0u;
    Head->IbootReplyReceived = FALSE;
    Head->IbootReplyRetcode = 0u;
    Head->IbootReplyLen = 0u;
    Head->AfkReady = FALSE;
    Head->InLinkConfigChange = FALSE;
    Head->LinkCfgCalls = 0u;
    Head->DptxAnnounced = FALSE;
    Head->DptxWireV2 = FALSE;
    Head->DptxChannel = 0u;
    Head->DptxSeq = 0u;
    Head->CtrlSeq = 0u;
    Head->DptxCmdId = 0u;
    Head->DptxReplyReceived = FALSE;
    Head->DptxReplyRetcode = 0u;
    Head->DptxReplyLen = 0u;
    RtlZeroMemory(Head->DptxReplyData, sizeof(Head->DptxReplyData));
    Head->DpavAnnounced = FALSE;
    Head->DpavWireV2 = FALSE;
    Head->DpavChannel = 0u;
    Head->DpavSeq = 0u;
    Head->DpavReplyReceived = FALSE;
    Head->DpavReplyRetcode = 0u;
    Head->DpavReplyLen = 0u;
    Head->AvAudioAnnounced = FALSE;
    Head->AvAudioWireV2 = FALSE;
    Head->AvAudioOpen = FALSE;
    Head->AvAudioLinkStarted = FALSE;
    Head->AvAudioClosing = FALSE;
    Head->AvAudioChannel = 0u;
    Head->AvAudioSeq = 0u;
    Head->AvAudioCmdVer = 0u;
    Head->AvAudioModeCount = 0u;
    Head->AvAudioElementsBytes = 0u;
    Head->AvAudioLastError = 0;
    Head->AvAudioRxCount = 0u;
    Head->AvAudioReplyReceived = FALSE;
    Head->AvAudioReplyRetcode = 0u;
    Head->AvAudioReplyLen = 0u;
    RtlZeroMemory(Head->AvAudioServiceName, sizeof(Head->AvAudioServiceName));
    RtlZeroMemory(Head->AvAudioProviderClass, sizeof(Head->AvAudioProviderClass));
    RtlZeroMemory(Head->AvAudioModes, sizeof(Head->AvAudioModes));
    Head->FastPollMode = FALSE;
    Head->EmptyPollCount = 0u;
    Head->IbootDeadlineUs = 0ULL;
    Head->State = APPLE_DISPEXT_STATE_INIT;

    RtlZeroMemory(&RateReq, sizeof(RateReq));
    RateReq.PortIndex = Head->PortIndex;
    RateReq.LinkRateMbps = 0u;
    RateReq.BringXbarUp = 1u;
    (VOID)DispExtCallTypeCIoctl(IOCTL_APPLE_TYPEC_DP_SET_RATE, &RateReq, sizeof(RateReq), NULL, 0);

    if (Ctx->ActiveHead == Head) {
        Ctx->Status.DpConnected = 0u;
        Ctx->Status.Hpd = 0u;
        Ctx->Status.PowerOn = 0u;
        Ctx->Status.LinkRateMbps = 0u;
        Ctx->Status.ActiveLanes = 0u;
        Ctx->Status.TimingModeCount = 0u;
        Ctx->Status.ColorModeCount = 0u;
        Ctx->TimingModeCount = 0u;
        Ctx->ColorModeCount = 0u;
        Ctx->EdidLength = 0u;
        Ctx->VrrSupported = FALSE;
        Ctx->VrrMinHz = 0u;
        Ctx->VrrMaxHz = 0u;
        Ctx->Status.State = APPLE_DISPEXT_STATE_INIT;
        Ctx->Status.LastError = 0;
    }
}

static VOID DispExtTeardownLink(_Inout_ PDISPEXT_CONTEXT Ctx, _Inout_opt_ PDISPEXT_HEAD Head)
{
    uint8_t ConnCmd[ASI_DCPDPTX_CONNECTION_CMD_SIZE];
    uint8_t HpdCmd[ASI_DCPDPTX_HOTPLUG_CMD_SIZE];
    uint8_t PwrReq[ASI_DCP_IB_SET_POWER_MSG_SIZE];
    APPLE_TYPEC_DP_RATE_REQUEST RateReq;
    uint32_t Polls;
    BOOLEAN SwappedOffNative;
    BOOLEAN ConfirmedSwapToFb0 = FALSE;

    if (Head == NULL || Head->State < APPLE_DISPEXT_STATE_DPTX_READY ||
        Head->State == APPLE_DISPEXT_STATE_ERROR) {
        return;
    }

    /* Close AV audio service cleanly before dropping HPD */
    DispExtAvCloseLocked(Ctx, Head);
    (VOID)DispExtIomfbWaitInFlightLocked(Head, 250000ULL);

    /* Switch DCP off any active native surface onto permanently-mapped Fb[0]
     * BEFORE SET_POWER(false) and BEFORE unmapping native IOVAs so DCP never
     * fetches from an unmapped address on replug SET_MODE. */
    SwappedOffNative = (Head->ActiveNativeSlot == DISPEXT_NATIVE_SLOT_NONE);
    if (!SwappedOffNative && Head->FbMapped[0] && Ctx->Fb[0].CpuVa != NULL) {
        DispExtClearFb0BlackLocked(Ctx, 0u);
        Head->IomfbFirstSwapClearDone = FALSE;
        if (Head->IomfbSwapActive) {
            if (NT_SUCCESS(DispExtIomfbDoSwap(Ctx, Head, 0u, FALSE, 250000ULL))) {
                SwappedOffNative = TRUE;
                ConfirmedSwapToFb0 = TRUE;
            }
        } else if (Head->IbootWireV2 || Head->Iboot.service_ready) {
            if (NT_SUCCESS(DispExtSwapBuffer(Ctx, Head, 0u))) {
                SwappedOffNative = TRUE;
                ConfirmedSwapToFb0 = TRUE;
            }
        }
    }
    if (ConfirmedSwapToFb0) {
        DispExtReleaseZombieSurfaceLocked(Head);
    }

    /* Power down iBoot display pipeline cleanly before dropping HPD */
    if (Head->IbootWireV2 || Head->Iboot.service_ready) {
        size_t PwrLen = asi_dcp_ib_set_power_pack(false, PwrReq);
        (VOID)DispExtIbootCmd(Head, ASI_DCP_IB_OP_SET_POWER, PwrReq, PwrLen, NULL, 0u, NULL, TRUE);
    }

    /* Drop HPD, release display, and inform dcpext that the DP sink detached */
    asi_dcpdptx_hotplug_cmd_pack(false, HpdCmd);
    (VOID)DispExtDptxSvcCall(Head, 8u, 8u, HpdCmd, sizeof(HpdCmd), 12u, sizeof(HpdCmd), 12u);

    (VOID)DispExtDptxSvcCall(Head, Head->DptxWireV2 ? 8u : 0u, 7u, NULL, 0u, 16u, 0u, 16u);

    asi_dcpdptx_connection_cmd_pack(
        Head->DptxWireV2 ? 0x100u : 0x0u,
        asi_dcpdptx_target(0u, (uint8_t)Head->PortIndex, 0u, false),
        ConnCmd);
    (VOID)DispExtDptxSvcCall(Head, 0u, 11u, ConnCmd, sizeof(ConnCmd), 24u, sizeof(ConnCmd), 24u);

    for (Polls = 0; Polls < 10u; Polls++) {
        DispExtPumpOnce(Head);
        DispExtDrainAllRx(Head);
        DispExtSleepMs(2u);
    }

    /* Release DPXBAR + DP link in AppleTypeC so replug starts clean */
    RtlZeroMemory(&RateReq, sizeof(RateReq));
    RateReq.PortIndex = Head->PortIndex;
    RateReq.LinkRateMbps = 0u;
    RateReq.BringXbarUp = 1u;
    (VOID)DispExtCallTypeCIoctl(IOCTL_APPLE_TYPEC_DP_SET_RATE, &RateReq, sizeof(RateReq), NULL, 0);

    /* Now unmap native surfaces (retaining the active IOVA backed by black Fb[0]
     * pages if teardown swap did not confirm retirement). */
    DispExtUnmapAllNativeSurfacesLocked(Head, !SwappedOffNative);
    Head->IomfbFirstSwapClearDone = FALSE;
    Head->IomfbConsecSwapFailures = 0u;

    Head->LinkRateMbps = 0u;
    Head->LinkRateEnum = 0u;
    Head->ActiveLanes = 0u;
    Head->InLinkConfigChange = FALSE;
    Head->LinkCfgCalls = 0u;
    Head->State = APPLE_DISPEXT_STATE_DPTX_READY;
    DispExtInvalidatePendingAndMarkDirty(Ctx);
    if (Ctx->ActiveHead == Head) {
        Ctx->Status.DpConnected = 0u;
        Ctx->Status.Hpd = 0u;
        Ctx->Status.PowerOn = 0u;
        Ctx->Status.LinkRateMbps = 0u;
        Ctx->Status.ActiveLanes = 0u;
        Ctx->Status.TimingModeCount = 0u;
        Ctx->Status.ColorModeCount = 0u;
        Ctx->TimingModeCount = 0u;
        Ctx->ColorModeCount = 0u;
        Ctx->EdidLength = 0u;
        Ctx->VrrSupported = FALSE;
        Ctx->VrrMinHz = 0u;
        Ctx->VrrMaxHz = 0u;
        Ctx->Status.State = APPLE_DISPEXT_STATE_DPTX_READY;
        InterlockedExchange(&Ctx->PendingNativeNotify, 1);
    }
}

/* {6fe69556-704a-47a0-8f24-c28d936fda47} GUID_CONSOLE_DISPLAY_STATE */
static const GUID kDispExtGuidConsoleDisplayState = {
    0x6fe69556u, 0x704au, 0x47a0u,
    { 0x8fu, 0x24u, 0xc2u, 0x8du, 0x93u, 0x6fu, 0xdau, 0x47u }
};

static NTSTATUS DispExtDisplayStateCallback(
    _In_ LPCGUID SettingGuid,
    _In_reads_bytes_(ValueLength) PVOID Value,
    _In_ ULONG ValueLength,
    _Inout_opt_ PVOID Context)
{
    PDISPEXT_CONTEXT Ctx = (PDISPEXT_CONTEXT)Context;
    LONG Off;
    LONG Prev;

    if (Ctx == NULL || SettingGuid == NULL || Value == NULL || ValueLength < sizeof(ULONG))
        return STATUS_SUCCESS;
    if (!RtlEqualMemory(SettingGuid, &kDispExtGuidConsoleDisplayState, sizeof(GUID)))
        return STATUS_SUCCESS;

    Off = (*(const ULONG *)Value == 0u) ? 1 : 0;
    Prev = InterlockedExchange(&Ctx->DisplayOff, Off);
    if (Off == 0 && Prev != 0 && InterlockedCompareExchange(&Ctx->Stopping, 0, 0) == 0) {
        KeSetEvent(&Ctx->DisplayWakeEvent, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_SUCCESS;
}

static VOID DispExtWorkerThreadRoutine(_In_ PVOID StartContext)
{
    PDISPEXT_CONTEXT Ctx = (PDISPEXT_CONTEXT)StartContext;
    uint32_t HotplugTick = 0;
    ULONGLONG FastDrainUntilMs = 0ULL;
    ULONGLONG LastTypecPollMs = 0ULL;
    ULONGLONG LinkDownSinceMs = 0ULL;

    /* Short initial delay so AppleTypeC is up first */
    DispExtSleepMs(100u);

    KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, NULL);
    (VOID)DispExtBringupPipeline(Ctx);
    KeReleaseMutex(&Ctx->Lock, FALSE);
    DispExtFlushPendingNativeNotify(Ctx);

    while (!InterlockedCompareExchange(&Ctx->Stopping, 0, 0)) {
        LARGE_INTEGER Timeout;
        PLARGE_INTEGER TimeoutPtr;
        NTSTATUS WaitSt;
        PVOID Events[3] = { &Ctx->StopEvent, &Ctx->ReconnectEvent, &Ctx->DisplayWakeEvent };
        BOOLEAN DispOff = (InterlockedCompareExchange(&Ctx->DisplayOff, 0, 0) != 0);
        uint32_t h;

        if (DispOff) {
            /* Zero timer wakeups during Modern Standby; wake on DisplayOn, Reconnect, or Stop. */
            TimeoutPtr = NULL;
        } else if (Ctx->Status.State == APPLE_DISPEXT_STATE_STREAMING) {
            ULONGLONG NowMs = DispExtNowMs();
            BOOLEAN FastMode = (FastDrainUntilMs != 0ULL && NowMs < FastDrainUntilMs) ||
                               (Ctx->ActiveHead != NULL && Ctx->ActiveHead->InLinkConfigChange);
            Timeout.QuadPart = FastMode ? -(1LL * 10000LL) : -(50LL * 10000LL);
            TimeoutPtr = &Timeout;
        } else {
            Timeout.QuadPart = -(10LL * 10000LL); /* 10 ms poll while bringing up */
            TimeoutPtr = &Timeout;
        }
        WaitSt = KeWaitForMultipleObjects(3, Events, WaitAny, Executive, KernelMode, FALSE, TimeoutPtr, NULL);
        if (WaitSt == STATUS_WAIT_0) {
            break;
        }
        if (WaitSt == STATUS_WAIT_2) {
            Ctx->RetryBackoffUntilMs = 0ULL;
            RtlZeroMemory(Ctx->PortBackoffUntilMs, sizeof(Ctx->PortBackoffUntilMs));
            HotplugTick = 25u; /* immediate hotplug re-check on DisplayOn */
            continue;
        }

        if (WaitSt == STATUS_TIMEOUT &&
            Ctx->Status.State == APPLE_DISPEXT_STATE_STREAMING &&
            Ctx->ActiveHead != NULL) {
            if (Ctx->ConsecCrashRecoveries > 0u &&
                DispExtNowMs() >= Ctx->StreamStartMs + 30000ULL) {
                Ctx->ConsecCrashRecoveries = 0u;
            }
            /* Always drain active RX rings on every tick so live DP link retraining
             * is never starved by 50 ms idle polling or Type-C poll ticks. */
            {
                ULONGLONG NowMs = DispExtNowMs();
                BOOLEAN NeedFastLock = (FastDrainUntilMs != 0ULL && NowMs < FastDrainUntilMs) ||
                                       (Ctx->ActiveHead != NULL && Ctx->ActiveHead->InLinkConfigChange);
                LARGE_INTEGER DrainTmo;
                DrainTmo.QuadPart = NeedFastLock ? -(20LL * 10000LL) : 0LL;
                if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &DrainTmo) == STATUS_SUCCESS) {
                    uint32_t PrevDptxCalls = Ctx->DptxTrace.TotalCalls;
                    BOOLEAN DoLinkDropTeardown = FALSE;
                    for (h = 0u; h < DISPEXT_ADT_MAX_SLOTS; h++) {
                        if (Ctx->Heads[h] != NULL &&
                            Ctx->Heads[h]->State >= APPLE_DISPEXT_STATE_RTKIT_UP &&
                            Ctx->Heads[h]->State != APPLE_DISPEXT_STATE_ERROR) {
                            DispExtPumpOnce(Ctx->Heads[h]);
                            DispExtDrainAllRx(Ctx->Heads[h]);
                            if (Ctx->Heads[h]->IomfbPendingSwapId != 0u &&
                                Ctx->Heads[h]->DcpepReady &&
                                Ctx->Heads[h]->Dcpep.call_pending == 0u) {
                                uint32_t DrainIdx;
                                for (DrainIdx = 0u;
                                     DrainIdx < 8u && Ctx->Heads[h]->IomfbPendingSwapId != 0u;
                                     DrainIdx++) {
                                    if (asi_dcp_dcpep_runtime_poll(&Ctx->Heads[h]->Dcpep) ==
                                        ASI_DCP_DCPEP_RUNTIME_NO_MESSAGE) {
                                        break;
                                    }
                                }
                            }
                        }
                    }
                    if (Ctx->DptxTrace.TotalCalls != PrevDptxCalls ||
                        (Ctx->ActiveHead != NULL && Ctx->ActiveHead->InLinkConfigChange)) {
                        FastDrainUntilMs = DispExtNowMs() + 2000ULL;
                    }
                    if (Ctx->Status.State == APPLE_DISPEXT_STATE_STREAMING &&
                        Ctx->ActiveHead != NULL &&
                        Ctx->ActiveHead->LinkRateMbps == 0u &&
                        Ctx->ActiveHead->ActiveLanes == 0u &&
                        !Ctx->ActiveHead->InLinkConfigChange) {
                        ULONGLONG CheckMs = DispExtNowMs();
                        if (LinkDownSinceMs == 0ULL) {
                            LinkDownSinceMs = CheckMs;
                        } else if (CheckMs - LinkDownSinceMs >= 1500ULL) {
                            DispExtTeardownLink(Ctx, Ctx->ActiveHead);
                            Ctx->RetryBackoffUntilMs = 0ULL;
                            LinkDownSinceMs = 0ULL;
                            FastDrainUntilMs = 0ULL;
                            DoLinkDropTeardown = TRUE;
                        }
                    } else {
                        LinkDownSinceMs = 0ULL;
                    }
                    KeReleaseMutex(&Ctx->Lock, FALSE);
                    if (DoLinkDropTeardown) {
                        DispExtFlushPendingNativeNotify(Ctx);
                        continue;
                    }
                }
            }
            /* While streaming, avoid holding Ctx->Lock across AppleTypeC IOCTL. */
            if (DispExtNowMs() - LastTypecPollMs >= 200ULL) {
                uint32_t ActivePort;
                APPLE_TYPEC_DP_STATE_REQUEST StateReq;
                APPLE_TYPEC_DP_STATE_RESPONSE StateResp;
                LastTypecPollMs = DispExtNowMs();
                HotplugTick = 0;
                KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, NULL);
                ActivePort = Ctx->PortIndex;
                KeReleaseMutex(&Ctx->Lock, FALSE);

                RtlZeroMemory(&StateReq, sizeof(StateReq));
                RtlZeroMemory(&StateResp, sizeof(StateResp));
                StateReq.PortIndex = ActivePort;
                if (NT_SUCCESS(DispExtCallTypeCIoctl(
                        IOCTL_APPLE_TYPEC_DP_GET_STATE,
                        &StateReq, sizeof(StateReq),
                        &StateResp, sizeof(StateResp))) &&
                    StateResp.DpConn == 0u) {
                    KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, NULL);
                    if (Ctx->Status.State == APPLE_DISPEXT_STATE_STREAMING &&
                        Ctx->ActiveHead != NULL &&
                        Ctx->PortIndex == ActivePort) {
                        DispExtTeardownLink(Ctx, Ctx->ActiveHead);
                    }
                    KeReleaseMutex(&Ctx->Lock, FALSE);
                    LinkDownSinceMs = 0ULL;
                    FastDrainUntilMs = 0ULL;
                    DispExtFlushPendingNativeNotify(Ctx);
                }
            }
            continue;
        }

        LinkDownSinceMs = 0ULL;
        FastDrainUntilMs = 0ULL;

        KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, NULL);

        /* Keep every booted dcpext head's RTKit/AFK RX rings drained so idle heads never stall */
        for (h = 0u; h < DISPEXT_ADT_MAX_SLOTS; h++) {
            if (Ctx->Heads[h] != NULL &&
                Ctx->Heads[h]->State >= APPLE_DISPEXT_STATE_RTKIT_UP &&
                Ctx->Heads[h]->State != APPLE_DISPEXT_STATE_ERROR) {
                DispExtPumpOnce(Ctx->Heads[h]);
                DispExtDrainAllRx(Ctx->Heads[h]);
            }
        }

        if (WaitSt == STATUS_WAIT_1) {
            KeClearEvent(&Ctx->ReconnectEvent);
            Ctx->RetryBackoffUntilMs = 0ULL;
            RtlZeroMemory(Ctx->PortBackoffUntilMs, sizeof(Ctx->PortBackoffUntilMs));
            Ctx->IomfbDisabledAfterCrash = FALSE;
            if (Ctx->ActiveHead != NULL && Ctx->ActiveHead->State == APPLE_DISPEXT_STATE_ERROR) {
                Ctx->ConsecCrashRecoveries = 0u;
                DispExtRecoverCrashedHeadLocked(Ctx, Ctx->ActiveHead);
                Ctx->CrashLog.RecoveryCount++;
                KeReleaseMutex(&Ctx->Lock, FALSE);
                DispExtFlushPendingNativeNotify(Ctx);
                DispExtSleepMs(250u);
                KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, NULL);
            } else if (Ctx->Status.State == APPLE_DISPEXT_STATE_STREAMING && Ctx->ActiveHead != NULL) {
                DispExtTeardownLink(Ctx, Ctx->ActiveHead);
                KeReleaseMutex(&Ctx->Lock, FALSE);
                DispExtFlushPendingNativeNotify(Ctx);
                DispExtSleepMs(250u);
                KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, NULL);
            } else {
                Ctx->PortIndex = 0xFFFFFFFFu;
                Ctx->LastStreamingPort = 0xFFFFFFFFu;
            }
            if (InterlockedCompareExchange(&Ctx->Stopping, 0, 0) == 0) {
                NTSTATUS BringSt = DispExtBringupPipeline(Ctx);
                if (BringSt == STATUS_DEVICE_NOT_READY) {
                    Ctx->RetryBackoffUntilMs = DispExtNowMs() + 500ULL;
                } else {
                    Ctx->RetryBackoffUntilMs = 0ULL;
                }
            }
        } else if (Ctx->ActiveHead != NULL && Ctx->ActiveHead->State == APPLE_DISPEXT_STATE_ERROR) {
            if (Ctx->ConsecCrashRecoveries < 3u && DispExtNowMs() >= Ctx->CrashRecoverAfterMs) {
                DispExtRecoverCrashedHeadLocked(Ctx, Ctx->ActiveHead);
                Ctx->ConsecCrashRecoveries++;
                Ctx->CrashLog.RecoveryCount++;
                NTSTATUS BringSt = DispExtBringupPipeline(Ctx);
                if (BringSt == STATUS_DEVICE_NOT_READY) {
                    Ctx->RetryBackoffUntilMs = DispExtNowMs() + 500ULL;
                } else {
                    Ctx->RetryBackoffUntilMs = 0ULL;
                }
            }
        } else if (Ctx->Status.State == APPLE_DISPEXT_STATE_STREAMING && Ctx->ActiveHead != NULL) {
            /* Handled lock-free above on STATUS_TIMEOUT */
        } else {
            /* While idle/unplugged, scan ALL USB-C ports so plugging into any port works */
            uint32_t ScanPeriod = (Ctx->ActiveHead != NULL) ? 10u : 25u;
            HotplugTick++;
            if (HotplugTick >= ScanPeriod) {
                uint32_t ConnectedPort = 0xFFFFFFFFu;
                NTSTATUS FindSt;
                HotplugTick = 0;
                FindSt = DispExtFindConnectedPort(Ctx, &ConnectedPort);
                if (FindSt == STATUS_DEVICE_NOT_CONNECTED) {
                    Ctx->RetryBackoffUntilMs = 0ULL;
                } else if (FindSt == STATUS_DEVICE_BUSY) {
                    /* All connected ports are in per-port backoff; wait for expiry or plug edge. */
                } else if (NT_SUCCESS(FindSt) && DispExtNowMs() >= Ctx->RetryBackoffUntilMs) {
                    DispExtSleepMs(5u);
                    NTSTATUS BringSt = DispExtBringupPipeline(Ctx);
                    if (BringSt == STATUS_DEVICE_NOT_READY) {
                        Ctx->RetryBackoffUntilMs = DispExtNowMs() + 500ULL;
                    } else {
                        Ctx->RetryBackoffUntilMs = 0ULL;
                    }
                }
            }
        }

        KeReleaseMutex(&Ctx->Lock, FALSE);
        DispExtFlushPendingNativeNotify(Ctx);
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* -------------------------------------------------------------------------
 * In-kernel native scanout interface (AppleDisplay / AppleAgxWddm)
 * ------------------------------------------------------------------------- */

static __forceinline PVOID DispExtEncodeNativeHandle(uint32_t Slot, uint32_t Gen)
{
    return (PVOID)(ULONG_PTR)(((uint64_t)Gen << 8) | (uint64_t)(Slot + 1u));
}

static BOOLEAN DispExtDecodeNativeHandle(
    _In_ PDISPEXT_HEAD Head,
    _In_ PVOID Handle,
    _Out_ uint32_t *OutSlot)
{
    uint64_t Raw = (uint64_t)(ULONG_PTR)Handle;
    uint32_t Slot = (uint32_t)(Raw & 0xFFu);
    uint32_t Gen = (uint32_t)(Raw >> 8);
    if (Head == NULL || Raw == 0u || Slot == 0u || Slot > DISPEXT_MAX_NATIVE_SURFACES) {
        return FALSE;
    }
    Slot--;
    if (!Head->NativeSurfaces[Slot].Used || Head->NativeSurfaces[Slot].Gen != Gen) {
        return FALSE;
    }
    *OutSlot = Slot;
    return TRUE;
}

static VOID DispExtClearFb0BlackLocked(_Inout_ PDISPEXT_CONTEXT Ctx, _In_ uint64_t MinBytes)
{
    uint64_t FrameBytes;
    uint64_t ClearBytes;

    if (Ctx == NULL || Ctx->Fb[0].CpuVa == NULL || Ctx->Fb[0].Size == 0u) {
        return;
    }
    FrameBytes = (uint64_t)Ctx->Status.ActiveStride * (uint64_t)Ctx->Status.ActiveHeight;
    ClearBytes = (FrameBytes > MinBytes) ? FrameBytes : MinBytes;
    if (ClearBytes == 0u || ClearBytes > Ctx->Fb[0].Size) {
        ClearBytes = Ctx->Fb[0].Size;
    }
    RtlZeroMemory(Ctx->Fb[0].CpuVa, (size_t)ClearBytes);
    DispExtDrainWriteCombine();
}

static int DispExtMapBlackPagesAtLocked(
    _Inout_ APPLE_DISPLAY_DART_PLATFORM *Dart,
    _In_ uint64_t Iova,
    _In_ uint64_t Length,
    _In_reads_(BlackPageCount) const uint64_t *BlackPages,
    _In_ uint32_t BlackPageCount)
{
    uint32_t TotalPages;
    uint32_t Done = 0u;
    int Rc = NTASI_DART_HANDOFF_OK;

    if (Dart == NULL || !Dart->Attached || Iova == 0u || Length == 0u ||
        BlackPages == NULL || BlackPageCount == 0u ||
        (Length & (NTASI_DART_PAGE_SIZE - 1u)) != 0u) {
        return NTASI_DART_HANDOFF_ERR_ARGUMENT;
    }
    TotalPages = (uint32_t)(Length / NTASI_DART_PAGE_SIZE);
    while (Done < TotalPages) {
        uint32_t Chunk = TotalPages - Done;
        if (Chunk > BlackPageCount) {
            Chunk = BlackPageCount;
        }
        Rc = ntasi_dart_handoff_map_pages_at(
            &Dart->Runtime,
            Iova + (uint64_t)Done * NTASI_DART_PAGE_SIZE,
            BlackPages,
            Chunk);
        if (Rc != NTASI_DART_HANDOFF_OK) {
            if (Done > 0u) {
                (void)ntasi_dart_handoff_unmap(
                    &Dart->Runtime, Iova, (uint64_t)Done * NTASI_DART_PAGE_SIZE);
            }
            return Rc;
        }
        Done += Chunk;
    }
    return NTASI_DART_HANDOFF_OK;
}

static VOID DispExtReleaseZombieSurfaceLocked(_Inout_ PDISPEXT_HEAD Head)
{
    if (Head == NULL || Head->ZombieIova == 0u || Head->ZombieLength == 0u) {
        return;
    }
    if (Head->DispDart.Attached) {
        (void)ntasi_dart_handoff_unmap(&Head->DispDart.Runtime, Head->ZombieIova, Head->ZombieLength);
        (void)AppleDisplayDartPlatformInvalidate(&Head->DispDart);
    }
    if (Head->ZombieMappedDcp && Head->DcpDart.Attached) {
        (void)ntasi_dart_handoff_unmap(&Head->DcpDart.Runtime, Head->ZombieIova, Head->ZombieLength);
        (void)AppleDisplayDartPlatformInvalidate(&Head->DcpDart);
    }
    Head->ZombieIova = 0u;
    Head->ZombieLength = 0u;
    Head->ZombieMappedDcp = FALSE;
}

static VOID DispExtConvertSurfaceToZombieLocked(
    _Inout_ PDISPEXT_CONTEXT Ctx,
    _Inout_ PDISPEXT_HEAD Head,
    _In_ const DISPEXT_NATIVE_SURFACE *Surf)
{
    BOOLEAN MappedDcp = FALSE;
    int DispRc = NTASI_DART_HANDOFF_OK;
    int DcpRc = NTASI_DART_HANDOFF_OK;

    if (Ctx == NULL || Head == NULL || Surf == NULL ||
        Surf->Iova == 0u || Surf->MappedLength == 0u ||
        Ctx->Fb[0].PhysPages == NULL || Ctx->Fb[0].PageCount == 0u) {
        return;
    }
    DispExtReleaseZombieSurfaceLocked(Head);
    DispExtClearFb0BlackLocked(Ctx, Surf->MappedLength);

    if (Head->DispDart.Attached) {
        (void)ntasi_dart_handoff_unmap(&Head->DispDart.Runtime, Surf->Iova, Surf->MappedLength);
    }
    if (Surf->MappedDcpDart && Head->DcpDart.Attached) {
        (void)ntasi_dart_handoff_unmap(&Head->DcpDart.Runtime, Surf->Iova, Surf->MappedLength);
    }

    if (Head->DispDart.Attached) {
        DispRc = DispExtMapBlackPagesAtLocked(
            &Head->DispDart, Surf->Iova, Surf->MappedLength,
            Ctx->Fb[0].PhysPages, Ctx->Fb[0].PageCount);
    }
    if (DispRc == NTASI_DART_HANDOFF_OK && Surf->MappedDcpDart && Head->DcpDart.Attached) {
        DcpRc = DispExtMapBlackPagesAtLocked(
            &Head->DcpDart, Surf->Iova, Surf->MappedLength,
            Ctx->Fb[0].PhysPages, Ctx->Fb[0].PageCount);
        if (DcpRc == NTASI_DART_HANDOFF_OK) {
            MappedDcp = TRUE;
        } else if (Head->DispDart.Attached) {
            (void)ntasi_dart_handoff_unmap(&Head->DispDart.Runtime, Surf->Iova, Surf->MappedLength);
            DispRc = DcpRc;
        }
    }

    if (Head->DispDart.Attached) {
        (void)AppleDisplayDartPlatformInvalidate(&Head->DispDart);
    }
    if (Surf->MappedDcpDart && Head->DcpDart.Attached) {
        (void)AppleDisplayDartPlatformInvalidate(&Head->DcpDart);
    }

    if (DispRc == NTASI_DART_HANDOFF_OK) {
        Head->ZombieIova = Surf->Iova;
        Head->ZombieLength = Surf->MappedLength;
        Head->ZombieMappedDcp = MappedDcp;
    }
}

static VOID DispExtUnmapAllNativeSurfacesLocked(
    _Inout_ PDISPEXT_HEAD Head,
    _In_ BOOLEAN RetainActiveAsZombie)
{
    uint32_t i;
    if (Head == NULL) {
        return;
    }
    for (i = 0u; i < DISPEXT_MAX_NATIVE_SURFACES; i++) {
        DISPEXT_NATIVE_SURFACE *S = &Head->NativeSurfaces[i];
        if (!S->Used) {
            continue;
        }
        if (RetainActiveAsZombie && i == Head->ActiveNativeSlot &&
            S->Iova != 0u && S->MappedLength != 0u &&
            Head->Ctx != NULL && Head->Ctx->Fb[0].PhysPages != NULL &&
            Head->Ctx->Fb[0].PageCount > 0u) {
            DispExtConvertSurfaceToZombieLocked(Head->Ctx, Head, S);
        } else if (S->Iova != 0u && S->MappedLength != 0u) {
            if (Head->DispDart.Attached) {
                (void)ntasi_dart_handoff_unmap(&Head->DispDart.Runtime, S->Iova, S->MappedLength);
            }
            if (S->MappedDcpDart && Head->DcpDart.Attached) {
                (void)ntasi_dart_handoff_unmap(&Head->DcpDart.Runtime, S->Iova, S->MappedLength);
            }
        }
        RtlZeroMemory(S, sizeof(*S));
    }
    if (Head->DispDart.Attached) {
        (void)AppleDisplayDartPlatformInvalidate(&Head->DispDart);
    }
    if (Head->DcpDart.Attached) {
        (void)AppleDisplayDartPlatformInvalidate(&Head->DcpDart);
    }
    Head->ActiveNativeSlot = DISPEXT_NATIVE_SLOT_NONE;
    Head->NativeHeadGen++;
}

static VOID DispExtNotifyNativeHotplug(_Inout_ PDISPEXT_CONTEXT Ctx, _In_ BOOLEAN Connected)
{
    PAPPLE_DISPEXT_HOTPLUG_CALLBACK Cb;
    PVOID CbCtx;
    KIRQL OldIrql;

    if (Ctx == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    if (!ExAcquireRundownProtection(&Ctx->NativeCbRundown)) {
        return;
    }
    KeAcquireSpinLock(&Ctx->NativeCbLock, &OldIrql);
    Cb = Ctx->NativeCallback;
    CbCtx = Ctx->NativeCallbackCtx;
    KeReleaseSpinLock(&Ctx->NativeCbLock, OldIrql);
    if (Cb != NULL) {
        Cb(CbCtx, Connected);
    }
    ExReleaseRundownProtection(&Ctx->NativeCbRundown);
}

static VOID DispExtFlushPendingNativeNotify(_Inout_ PDISPEXT_CONTEXT Ctx)
{
    LONG Kind = InterlockedExchange(&Ctx->PendingNativeNotify, 0);
    if (Kind == 2) {
        DispExtNotifyNativeHotplug(Ctx, TRUE);
    } else if (Kind == 1) {
        DispExtNotifyNativeHotplug(Ctx, FALSE);
    }
}

static VOID DispExtNativeReference(_In_ PVOID Context)
{
    PDISPEXT_CONTEXT Ctx = (PDISPEXT_CONTEXT)Context;
    if (Ctx != NULL && Ctx->Device != NULL) {
        WdfObjectReference(Ctx->Device);
    }
}

static VOID DispExtNativeDereference(_In_ PVOID Context)
{
    PDISPEXT_CONTEXT Ctx = (PDISPEXT_CONTEXT)Context;
    if (Ctx != NULL && Ctx->Device != NULL) {
        WdfObjectDereference(Ctx->Device);
    }
}

static NTSTATUS DispExtNativeRegisterClient(
    _In_ PVOID Context,
    _In_opt_ PAPPLE_DISPEXT_HOTPLUG_CALLBACK Callback,
    _In_opt_ PVOID CallbackContext,
    _Out_opt_ BOOLEAN *OutConnected)
{
    PDISPEXT_CONTEXT Ctx = (PDISPEXT_CONTEXT)Context;
    KIRQL OldIrql;
    BOOLEAN Connected = FALSE;

    if (Ctx == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Callback != NULL) {
        KeAcquireSpinLock(&Ctx->NativeCbLock, &OldIrql);
        Ctx->NativeCallback = Callback;
        Ctx->NativeCallbackCtx = CallbackContext;
        KeReleaseSpinLock(&Ctx->NativeCbLock, OldIrql);
        InterlockedExchange(&Ctx->NativeClientActive, 1);
        ExReInitializeRundownProtection(&Ctx->NativeCbRundown);
        if (OutConnected != NULL) {
            KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, NULL);
            Connected = (Ctx->Status.State == APPLE_DISPEXT_STATE_STREAMING &&
                         Ctx->ActiveHead != NULL);
            KeReleaseMutex(&Ctx->Lock, FALSE);
            *OutConnected = Connected;
        }
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
                   "AppleDisplayExt: native client registered (connected=%u)\n",
                   Connected ? 1u : 0u);
    } else {
        KeAcquireSpinLock(&Ctx->NativeCbLock, &OldIrql);
        Ctx->NativeCallback = NULL;
        Ctx->NativeCallbackCtx = NULL;
        KeReleaseSpinLock(&Ctx->NativeCbLock, OldIrql);
        InterlockedExchange(&Ctx->NativeClientActive, 0);
        ExWaitForRundownProtectionRelease(&Ctx->NativeCbRundown);
        ExReInitializeRundownProtection(&Ctx->NativeCbRundown);
        if (OutConnected != NULL) {
            *OutConnected = FALSE;
        }
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
                   "AppleDisplayExt: native client unregistered\n");
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DispExtNativeQuerySnapshot(
    _In_ PVOID Context,
    _Out_ PAPPLE_DISPEXT_KERNEL_SNAPSHOT OutSnapshot)
{
    PDISPEXT_CONTEXT Ctx = (PDISPEXT_CONTEXT)Context;
    LARGE_INTEGER LockTmo;
    uint32_t i;

    if (Ctx == NULL || OutSnapshot == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(OutSnapshot, sizeof(*OutSnapshot));
    LockTmo.QuadPart = -(2000LL * 10000LL);
    if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
        return STATUS_DEVICE_BUSY;
    }
    OutSnapshot->Connected = (Ctx->Status.State == APPLE_DISPEXT_STATE_STREAMING &&
                              Ctx->ActiveHead != NULL);
    OutSnapshot->IomfbActive = (Ctx->ActiveHead != NULL && Ctx->ActiveHead->IomfbSwapActive);
    OutSnapshot->HdrSupported = (Ctx->HdrColorIdx < Ctx->ColorModeCount);
    OutSnapshot->HdrActive = Ctx->HdrActive;
    OutSnapshot->ModeGeneration = Ctx->ModeGen;
    OutSnapshot->VrrSupported = Ctx->VrrSupported;
    OutSnapshot->VrrMinHz = Ctx->VrrMinHz;
    OutSnapshot->VrrMaxHz = Ctx->VrrMaxHz;
    if (OutSnapshot->Connected) {
        uint32_t CopyEdid = Ctx->EdidLength;
        if (CopyEdid > APPLE_DISPEXT_MAX_EDID_BYTES) {
            CopyEdid = APPLE_DISPEXT_MAX_EDID_BYTES;
        }
        OutSnapshot->EdidLength = CopyEdid;
        if (CopyEdid > 0u) {
            RtlCopyMemory(OutSnapshot->Edid, Ctx->EdidData, CopyEdid);
        }
        OutSnapshot->ActiveWidth = Ctx->Status.ActiveWidth;
        OutSnapshot->ActiveHeight = Ctx->Status.ActiveHeight;
        if (Ctx->ActiveTimingIdx < Ctx->TimingModeCount) {
            OutSnapshot->ActiveFpsInt = Ctx->Status.Modes[Ctx->ActiveTimingIdx].FpsInt;
            OutSnapshot->ActiveFpsFrac = Ctx->Status.Modes[Ctx->ActiveTimingIdx].FpsFrac;
        } else {
            OutSnapshot->ActiveFpsInt = Ctx->Status.ActiveFps;
            OutSnapshot->ActiveFpsFrac = 0u;
        }
        OutSnapshot->ActiveStride = Ctx->Status.ActiveStride;
        OutSnapshot->ModeCount = (Ctx->TimingModeCount <= APPLE_DISPEXT_MAX_MODES)
                                     ? Ctx->TimingModeCount
                                     : APPLE_DISPEXT_MAX_MODES;
        for (i = 0u; i < OutSnapshot->ModeCount; i++) {
            OutSnapshot->Modes[i] = Ctx->Status.Modes[i];
        }
    }
    KeReleaseMutex(&Ctx->Lock, FALSE);
    return STATUS_SUCCESS;
}

static NTSTATUS DispExtApplyModeAndColorLocked(
    _Inout_ PDISPEXT_CONTEXT Ctx,
    _Inout_ PDISPEXT_HEAD Head,
    _In_ uint32_t TimingIdx,
    _In_ uint32_t ColorIdx,
    _In_ BOOLEAN WantHdr)
{
    uint8_t Req[128];
    size_t ReqLen;
    int rc;
    ULONG Polls;
    APPLE_TYPEC_DP_STATE_REQUEST SReq;
    APPLE_TYPEC_DP_STATE_RESPONSE SResp;
    uint32_t W, H, Stride, y, x;
    uint32_t Black = WantHdr ? 0xC0000000u : 0xFF000000u;

    (VOID)DispExtIomfbWaitInFlightLocked(Head, DISPEXT_NATIVE_SWAP_DEADLINE_US);
    ReqLen = asi_dcp_ib_set_mode_pack(
        Ctx->RawTimingModes[TimingIdx],
        Ctx->RawColorModes[ColorIdx],
        Req);
    rc = DispExtIbootCmd(Head, ASI_DCP_IB_OP_SET_MODE, Req, ReqLen, NULL, 0u, NULL, TRUE);
    if (rc != ASI_DCP_IBOOT_RUNTIME_OK) {
        Ctx->Status.LastError = rc;
        return STATUS_IO_DEVICE_ERROR;
    }

    Ctx->ActiveTimingIdx = TimingIdx;
    Ctx->ActiveColorIdx = ColorIdx;
    Ctx->HdrActive = WantHdr;
    Ctx->Status.ActiveWidth = Ctx->Status.Modes[TimingIdx].Width;
    Ctx->Status.ActiveHeight = Ctx->Status.Modes[TimingIdx].Height;
    Ctx->Status.ActiveFps = Ctx->Status.Modes[TimingIdx].FpsInt +
                            ((Ctx->Status.Modes[TimingIdx].FpsFrac >= 32768u) ? 1u : 0u);
    Ctx->Status.ActiveStride = ((Ctx->Status.ActiveWidth * 4u) + 63u) & ~63u;
    Head->IomfbFirstSwapClearDone = FALSE;

    for (Polls = 0u; Polls < 12u; Polls++) {
        DispExtPumpOnce(Head);
        DispExtDrainAllRx(Head);
        DispExtSleepMs(2u);
    }

    RtlZeroMemory(&SReq, sizeof(SReq));
    RtlZeroMemory(&SResp, sizeof(SResp));
    SReq.PortIndex = Head->PortIndex;
    if (NT_SUCCESS(DispExtCallTypeCIoctl(
            IOCTL_APPLE_TYPEC_DP_GET_STATE, &SReq, sizeof(SReq), &SResp, sizeof(SResp))) &&
        SResp.DpConn != 0u && (SResp.LinkRateMbps == 0u || SResp.XbarLinkUp == 0u)) {
        APPLE_TYPEC_DP_RATE_REQUEST RReq;
        RtlZeroMemory(&RReq, sizeof(RReq));
        RReq.PortIndex = Head->PortIndex;
        RReq.LinkRateMbps = Head->LinkRateMbps ? Head->LinkRateMbps : 5400u;
        RReq.BringXbarUp = 1u;
        (VOID)DispExtCallTypeCIoctl(IOCTL_APPLE_TYPEC_DP_SET_RATE, &RReq, sizeof(RReq), NULL, 0);
    }

    W = Ctx->Status.ActiveWidth;
    H = Ctx->Status.ActiveHeight;
    Stride = Ctx->Status.ActiveStride;
    if (Ctx->Fb[0].CpuVa != NULL && (uint64_t)H * (uint64_t)Stride <= Ctx->Fb[0].Size) {
        for (y = 0u; y < H; y++) {
            uint32_t *Row = (uint32_t *)(Ctx->Fb[0].CpuVa + (size_t)y * Stride);
            for (x = 0u; x < W; x++) {
                Row[x] = Black;
            }
        }
        DispExtDrainWriteCombine();
    }
    return DispExtSwapBuffer(Ctx, Head, 0u);
}

static NTSTATUS DispExtNativeSetMode(
    _In_ PVOID Context,
    _In_ uint32_t Width,
    _In_ uint32_t Height,
    _In_ uint32_t FpsInt,
    _In_ uint16_t FpsFrac,
    _In_ BOOLEAN EnableHdr)
{
    PDISPEXT_CONTEXT Ctx = (PDISPEXT_CONTEXT)Context;
    LARGE_INTEGER LockTmo;
    PDISPEXT_HEAD Head;
    uint32_t i, BestIdx = 0xFFFFFFFFu, BestDiff = 0xFFFFFFFFu;
    BOOLEAN BestSynth = TRUE;
    uint32_t TargetColorIdx;
    uint32_t ReqMilli = FpsInt * 1000u + (((uint32_t)FpsFrac * 1000u + 32768u) >> 16);
    NTSTATUS Status;

    if (Ctx == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_PARAMETER;
    }
    LockTmo.QuadPart = -(5000LL * 10000LL);
    if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
        return STATUS_DEVICE_BUSY;
    }
    if (Ctx->Status.State != APPLE_DISPEXT_STATE_STREAMING || Ctx->ActiveHead == NULL) {
        KeReleaseMutex(&Ctx->Lock, FALSE);
        return STATUS_DEVICE_NOT_READY;
    }
    Head = Ctx->ActiveHead;
    TargetColorIdx = EnableHdr ? Ctx->HdrColorIdx : Ctx->SdrColorIdx;
    if (TargetColorIdx >= Ctx->ColorModeCount) {
        TargetColorIdx = Ctx->ActiveColorIdx;
        EnableHdr = Ctx->HdrActive;
    }
    for (i = 0u; i < Ctx->TimingModeCount && i < APPLE_DISPEXT_MAX_MODES; i++) {
        uint32_t mw = Ctx->Status.Modes[i].Width;
        uint32_t mh = Ctx->Status.Modes[i].Height;
        uint32_t mMilli = (uint32_t)Ctx->Status.Modes[i].FpsInt * 1000u +
                          (((uint32_t)Ctx->Status.Modes[i].FpsFrac * 1000u + 32768u) >> 16);
        uint32_t stride = ((mw * 4u) + 63u) & ~63u;
        BOOLEAN IsSynth = ((Ctx->Status.Modes[i].Reserved[0] & APPLE_DISPEXT_TIMING_FLAG_SYNTHETIC) != 0u);
        uint32_t diff = (mMilli >= ReqMilli) ? (mMilli - ReqMilli) : (ReqMilli - mMilli);
        if (!Ctx->Status.Modes[i].Valid || mw != Width || mh != Height) {
            continue;
        }
        if ((uint64_t)stride * (uint64_t)mh > DISPEXT_FB_SIZE) {
            continue;
        }
        if (BestIdx == 0xFFFFFFFFu ||
            (!IsSynth && BestSynth) ||
            (IsSynth == BestSynth && diff < BestDiff)) {
            BestSynth = IsSynth;
            BestDiff = diff;
            BestIdx = i;
        }
    }
    if (BestIdx == 0xFFFFFFFFu) {
        KeReleaseMutex(&Ctx->Lock, FALSE);
        return STATUS_NOT_SUPPORTED;
    }
    if (BestIdx == Ctx->ActiveTimingIdx &&
        TargetColorIdx == Ctx->ActiveColorIdx &&
        EnableHdr == Ctx->HdrActive) {
        KeReleaseMutex(&Ctx->Lock, FALSE);
        return STATUS_SUCCESS;
    }
    Status = DispExtApplyModeAndColorLocked(Ctx, Head, BestIdx, TargetColorIdx, EnableHdr);
    if (NT_SUCCESS(Status)) {
        DispExtInvalidatePendingAndMarkDirty(Ctx);
    }
    KeReleaseMutex(&Ctx->Lock, FALSE);
    return Status;
}

static NTSTATUS DispExtNativeMapSurface(
    _In_ PVOID Context,
    _In_reads_(PageCount) const uint64_t *PhysPages16K,
    _In_ uint32_t PageCount,
    _In_ uint32_t Width,
    _In_ uint32_t Height,
    _In_ uint32_t Stride,
    _In_ uint32_t Format,
    _Out_ PVOID *OutHandle,
    _Out_ uint64_t *OutIova)
{
    PDISPEXT_CONTEXT Ctx = (PDISPEXT_CONTEXT)Context;
    LARGE_INTEGER LockTmo;
    PDISPEXT_HEAD Head;
    uint32_t Slot = DISPEXT_NATIVE_SLOT_NONE;
    uint32_t i;
    uint64_t MappedIova = 0u;
    BOOLEAN MappedDcp = FALSE;
    int MapRc;
    uint32_t Gen;

    if (OutHandle != NULL) *OutHandle = NULL;
    if (OutIova != NULL) *OutIova = 0u;
    if (Ctx == NULL || PhysPages16K == NULL || PageCount == 0u ||
        Width == 0u || Height == 0u || Stride < Width * 4u ||
        OutHandle == NULL || OutIova == NULL ||
        (Format != APPLE_DISPEXT_FMT_BGRA8888 && Format != APPLE_DISPEXT_FMT_X2R10G10B10) ||
        KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_PARAMETER;
    }
    if ((uint64_t)PageCount * NTASI_DART_PAGE_SIZE < (uint64_t)Stride * (uint64_t)Height) {
        return STATUS_INVALID_PARAMETER;
    }
    LockTmo.QuadPart = -(2000LL * 10000LL);
    if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
        return STATUS_DEVICE_BUSY;
    }
    if (Ctx->Status.State != APPLE_DISPEXT_STATE_STREAMING || Ctx->ActiveHead == NULL ||
        !Ctx->ActiveHead->DispDart.Attached) {
        KeReleaseMutex(&Ctx->Lock, FALSE);
        return STATUS_DEVICE_NOT_READY;
    }
    Head = Ctx->ActiveHead;
    for (i = 0u; i < DISPEXT_MAX_NATIVE_SURFACES; i++) {
        if (!Head->NativeSurfaces[i].Used) {
            Slot = i;
            break;
        }
    }
    if (Slot == DISPEXT_NATIVE_SLOT_NONE) {
        KeReleaseMutex(&Ctx->Lock, FALSE);
        return STATUS_DEVICE_BUSY;
    }
    if (Head->DcpDart.Attached &&
        Head->DcpDart.Runtime.iova_base == Head->DispDart.Runtime.iova_base &&
        Head->DcpDart.Runtime.page_count == Head->DispDart.Runtime.page_count) {
        MapRc = ntasi_dart_handoff_find_common_range(
            &Head->DcpDart.Runtime, &Head->DispDart.Runtime, PageCount, &MappedIova);
        if (MapRc == NTASI_DART_HANDOFF_OK) {
            MapRc = ntasi_dart_handoff_map_pages_at(
                &Head->DcpDart.Runtime, MappedIova, PhysPages16K, PageCount);
            if (MapRc == NTASI_DART_HANDOFF_OK) {
                MapRc = ntasi_dart_handoff_map_pages_at(
                    &Head->DispDart.Runtime, MappedIova, PhysPages16K, PageCount);
                if (MapRc == NTASI_DART_HANDOFF_OK) {
                    MappedDcp = TRUE;
                } else {
                    (void)ntasi_dart_handoff_unmap(
                        &Head->DcpDart.Runtime, MappedIova,
                        (uint64_t)PageCount * NTASI_DART_PAGE_SIZE);
                }
            }
        }
    } else {
        MapRc = ntasi_dart_handoff_map_pages(
            &Head->DispDart.Runtime, PhysPages16K, PageCount, &MappedIova);
    }
    if (MapRc != NTASI_DART_HANDOFF_OK) {
        KeReleaseMutex(&Ctx->Lock, FALSE);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (Head->DispDart.Attached) {
        (void)AppleDisplayDartPlatformInvalidate(&Head->DispDart);
    }
    if (MappedDcp && Head->DcpDart.Attached) {
        (void)AppleDisplayDartPlatformInvalidate(&Head->DcpDart);
    }
    Head->NativeHandleSeq++;
    if (Head->NativeHandleSeq == 0u) {
        Head->NativeHandleSeq = 1u;
    }
    Gen = (Head->NativeHeadGen << 12) ^ Head->NativeHandleSeq;
    if (Gen == 0u) {
        Gen = 1u;
    }
    Head->NativeSurfaces[Slot].Used = TRUE;
    Head->NativeSurfaces[Slot].MappedDcpDart = MappedDcp;
    Head->NativeSurfaces[Slot].Gen = Gen;
    Head->NativeSurfaces[Slot].Width = Width;
    Head->NativeSurfaces[Slot].Height = Height;
    Head->NativeSurfaces[Slot].Stride = Stride;
    Head->NativeSurfaces[Slot].Format = Format;
    Head->NativeSurfaces[Slot].Iova = MappedIova;
    Head->NativeSurfaces[Slot].MappedLength = (uint64_t)PageCount * NTASI_DART_PAGE_SIZE;
    *OutHandle = DispExtEncodeNativeHandle(Slot, Gen);
    *OutIova = MappedIova;
    KeReleaseMutex(&Ctx->Lock, FALSE);
    return STATUS_SUCCESS;
}

static NTSTATUS DispExtNativePresentSurface(
    _In_ PVOID Context,
    _In_ PVOID SurfaceHandle,
    _In_ uint32_t Width,
    _In_ uint32_t Height,
    _In_ uint32_t Stride,
    _In_ uint32_t Format,
    _In_ BOOLEAN HdrActive,
    _Out_opt_ uint64_t *OutFlipQpc,
    _Out_opt_ uint32_t *OutSwapId)
{
    PDISPEXT_CONTEXT Ctx = (PDISPEXT_CONTEXT)Context;
    LARGE_INTEGER LockTmo;
    PDISPEXT_HEAD Head;
    uint32_t Slot = 0u;
    DISPEXT_NATIVE_SURFACE *Surf;
    NTSTATUS Status;
    uint32_t SwapId = 0u;

    if (OutFlipQpc != NULL) *OutFlipQpc = 0u;
    if (OutSwapId != NULL) *OutSwapId = 0u;
    if (Ctx == NULL || SurfaceHandle == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_PARAMETER;
    }
    LockTmo.QuadPart = -(200LL * 10000LL);
    if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
        return STATUS_DEVICE_BUSY;
    }
    if (Ctx->Status.State != APPLE_DISPEXT_STATE_STREAMING || Ctx->ActiveHead == NULL) {
        KeReleaseMutex(&Ctx->Lock, FALSE);
        return STATUS_DEVICE_NOT_READY;
    }
    Head = Ctx->ActiveHead;
    if (!DispExtDecodeNativeHandle(Head, SurfaceHandle, &Slot)) {
        KeReleaseMutex(&Ctx->Lock, FALSE);
        return STATUS_INVALID_HANDLE;
    }
    Surf = &Head->NativeSurfaces[Slot];
    if (Width == 0u) Width = Surf->Width;
    if (Height == 0u) Height = Surf->Height;
    if (Stride == 0u) Stride = Surf->Stride;
    if (Format == 0u) Format = Surf->Format;
    if ((uint64_t)Stride * (uint64_t)Height > Surf->MappedLength) {
        KeReleaseMutex(&Ctx->Lock, FALSE);
        return STATUS_INVALID_PARAMETER;
    }

    if (Ctx->HdrColorIdx < Ctx->ColorModeCount && HdrActive != Ctx->HdrActive) {
        uint32_t TargetColorIdx = HdrActive ? Ctx->HdrColorIdx : Ctx->SdrColorIdx;
        if (TargetColorIdx < Ctx->ColorModeCount) {
            (VOID)DispExtApplyModeAndColorLocked(
                Ctx, Head, Ctx->ActiveTimingIdx, TargetColorIdx, HdrActive);
        }
    }

    if (Head->IomfbSwapActive) {
        Status = DispExtIomfbDoSwapIova(
            Ctx, Head, Surf->Iova, Width, Height, Stride,
            HdrActive && (Ctx->HdrActive || Format == APPLE_DISPEXT_FMT_X2R10G10B10),
            FALSE, !Head->IomfbFirstSwapClearDone,
            DISPEXT_NATIVE_SWAP_DEADLINE_US, &SwapId);
        if (!NT_SUCCESS(Status)) {
            Head->IomfbConsecSwapFailures++;
            if (Head->IomfbConsecSwapFailures >= 3u || Head->Dcpep.channel_dirty != 0u) {
                Head->IomfbFallbackCount++;
                Head->IomfbSwapActive = FALSE;
            }
        }
    } else {
        uint8_t Req[256];
        size_t ReqLen;
        int rc;
        ReqLen = asi_dcp_ib_set_surface_pack(
            Surf->Iova, Stride, ASI_DCP_ADDR_PLANAR, Width, Height,
            (Format == APPLE_DISPEXT_FMT_X2R10G10B10) ? ASI_DCP_FMT_W30R : ASI_DCP_FMT_BGRA,
            Ctx->LayerFmt ? Ctx->LayerColorspace : 2u,
            Ctx->LayerEotf ? Ctx->LayerEotf : ASI_DCP_EOTF_GAMMA_SDR,
            ASI_DCP_XFRM_NONE, Req);
        rc = DispExtIbootCmd(Head, ASI_DCP_IB_OP_SET_SURFACE, Req, ReqLen, NULL, 0u, NULL, TRUE);
        Status = (rc == ASI_DCP_IBOOT_RUNTIME_OK) ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
        if (NT_SUCCESS(Status)) {
            Ctx->Status.SwapCount++;
        }
    }

    if (NT_SUCCESS(Status)) {
        Head->ActiveNativeSlot = Slot;
        if (OutFlipQpc != NULL) {
            *OutFlipQpc = (uint64_t)KeQueryPerformanceCounter(NULL).QuadPart;
        }
        if (OutSwapId != NULL) {
            *OutSwapId = SwapId;
        }
    }
    KeReleaseMutex(&Ctx->Lock, FALSE);
    return Status;
}

static NTSTATUS DispExtNativeUnmapSurface(
    _In_ PVOID Context,
    _In_ PVOID SurfaceHandle)
{
    PDISPEXT_CONTEXT Ctx = (PDISPEXT_CONTEXT)Context;
    LARGE_INTEGER LockTmo;
    PDISPEXT_HEAD Head;
    uint32_t Slot = 0u;
    DISPEXT_NATIVE_SURFACE *Surf;

    if (Ctx == NULL || SurfaceHandle == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_PARAMETER;
    }
    LockTmo.QuadPart = -(2000LL * 10000LL);
    if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
        return STATUS_DEVICE_BUSY;
    }
    Head = Ctx->ActiveHead;
    if (Head == NULL || !DispExtDecodeNativeHandle(Head, SurfaceHandle, &Slot)) {
        KeReleaseMutex(&Ctx->Lock, FALSE);
        return STATUS_SUCCESS;
    }
    (VOID)DispExtIomfbWaitInFlightLocked(Head, DISPEXT_NATIVE_SWAP_DEADLINE_US);
    Surf = &Head->NativeSurfaces[Slot];
    if (Head->ActiveNativeSlot == Slot) {
        BOOLEAN Swapped = FALSE;
        if (Ctx->Status.State == APPLE_DISPEXT_STATE_STREAMING &&
            Ctx->Fb[0].CpuVa != NULL) {
            uint32_t W = Ctx->Status.ActiveWidth;
            uint32_t H = Ctx->Status.ActiveHeight;
            uint32_t Stride = Ctx->Status.ActiveStride;
            uint32_t y, x;
            uint32_t Black = Ctx->HdrActive ? 0xC0000000u : 0xFF000000u;
            if ((uint64_t)H * (uint64_t)Stride <= Ctx->Fb[0].Size) {
                for (y = 0u; y < H; y++) {
                    uint32_t *Row = (uint32_t *)(Ctx->Fb[0].CpuVa + (size_t)y * Stride);
                    for (x = 0u; x < W; x++) Row[x] = Black;
                }
                DispExtDrainWriteCombine();
            }
            Swapped = NT_SUCCESS(DispExtSwapBuffer(Ctx, Head, 0u));
        }
        if (!Swapped && Surf->Iova != 0u && Surf->MappedLength != 0u &&
            Ctx->Fb[0].PhysPages != NULL && Ctx->Fb[0].PageCount > 0u) {
            DispExtConvertSurfaceToZombieLocked(Ctx, Head, Surf);
            RtlZeroMemory(Surf, sizeof(*Surf));
            Head->ActiveNativeSlot = DISPEXT_NATIVE_SLOT_NONE;
            KeReleaseMutex(&Ctx->Lock, FALSE);
            return STATUS_SUCCESS;
        }
        if (Swapped) {
            DispExtReleaseZombieSurfaceLocked(Head);
        }
    }
    if (Surf->Iova != 0u && Surf->MappedLength != 0u) {
        if (Head->DispDart.Attached) {
            (void)ntasi_dart_handoff_unmap(&Head->DispDart.Runtime, Surf->Iova, Surf->MappedLength);
            (void)AppleDisplayDartPlatformInvalidate(&Head->DispDart);
        }
        if (Surf->MappedDcpDart && Head->DcpDart.Attached) {
            (void)ntasi_dart_handoff_unmap(&Head->DcpDart.Runtime, Surf->Iova, Surf->MappedLength);
            (void)AppleDisplayDartPlatformInvalidate(&Head->DcpDart);
        }
    }
    RtlZeroMemory(Surf, sizeof(*Surf));
    if (Head->ActiveNativeSlot == Slot) {
        Head->ActiveNativeSlot = DISPEXT_NATIVE_SLOT_NONE;
    }
    KeReleaseMutex(&Ctx->Lock, FALSE);
    return STATUS_SUCCESS;
}

static NTSTATUS DispExtNativeSetBlank(
    _In_ PVOID Context,
    _In_ BOOLEAN Blank)
{
    PDISPEXT_CONTEXT Ctx = (PDISPEXT_CONTEXT)Context;
    LARGE_INTEGER LockTmo;
    PDISPEXT_HEAD Head;
    NTSTATUS Status = STATUS_SUCCESS;

    if (Ctx == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_PARAMETER;
    }
    LockTmo.QuadPart = -(2000LL * 10000LL);
    if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
        return STATUS_DEVICE_BUSY;
    }
    Head = Ctx->ActiveHead;
    if (Blank && Head != NULL && Ctx->Status.State == APPLE_DISPEXT_STATE_STREAMING &&
        Ctx->Fb[0].CpuVa != NULL) {
        uint32_t W = Ctx->Status.ActiveWidth;
        uint32_t H = Ctx->Status.ActiveHeight;
        uint32_t Stride = Ctx->Status.ActiveStride;
        uint32_t y, x;
        uint32_t Black = Ctx->HdrActive ? 0xC0000000u : 0xFF000000u;
        if ((uint64_t)H * (uint64_t)Stride <= Ctx->Fb[0].Size) {
            for (y = 0u; y < H; y++) {
                uint32_t *Row = (uint32_t *)(Ctx->Fb[0].CpuVa + (size_t)y * Stride);
                for (x = 0u; x < W; x++) Row[x] = Black;
            }
            DispExtDrainWriteCombine();
        }
        Status = DispExtSwapBuffer(Ctx, Head, 0u);
    }
    KeReleaseMutex(&Ctx->Lock, FALSE);
    return Status;
}

static VOID DispExtEvtIoInternalDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode)
{
    WDFDEVICE Device = WdfIoQueueGetDevice(Queue);
    PDISPEXT_CONTEXT Ctx = DispExtGetContext(Device);
    APPLE_DISPEXT_KERNEL_INTERFACE_V1 *OutIf = NULL;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(InputBufferLength);

    if (IoControlCode != IOCTL_APPLE_DISPEXT_GET_KERNEL_INTERFACE) {
        WdfRequestCompleteWithInformation(Request, STATUS_INVALID_DEVICE_REQUEST, 0);
        return;
    }
    if (OutputBufferLength < sizeof(APPLE_DISPEXT_KERNEL_INTERFACE_V1)) {
        WdfRequestCompleteWithInformation(Request, STATUS_BUFFER_TOO_SMALL, 0);
        return;
    }
    Status = WdfRequestRetrieveOutputBuffer(
        Request, sizeof(APPLE_DISPEXT_KERNEL_INTERFACE_V1), (PVOID *)&OutIf, NULL);
    if (!NT_SUCCESS(Status)) {
        WdfRequestCompleteWithInformation(Request, Status, 0);
        return;
    }
    RtlZeroMemory(OutIf, sizeof(*OutIf));
    OutIf->Size = sizeof(*OutIf);
    OutIf->Version = APPLE_DISPEXT_KERNEL_INTERFACE_VERSION_1;
    OutIf->Context = Ctx;
    OutIf->Reference = DispExtNativeReference;
    OutIf->Dereference = DispExtNativeDereference;
    OutIf->RegisterClient = DispExtNativeRegisterClient;
    OutIf->QuerySnapshot = DispExtNativeQuerySnapshot;
    OutIf->SetMode = DispExtNativeSetMode;
    OutIf->MapSurface = DispExtNativeMapSurface;
    OutIf->PresentSurface = DispExtNativePresentSurface;
    OutIf->UnmapSurface = DispExtNativeUnmapSurface;
    OutIf->SetBlank = DispExtNativeSetBlank;
    WdfObjectReference(Device);
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(*OutIf));
}

/* -------------------------------------------------------------------------
 * IOCTL Dispatch
 * ------------------------------------------------------------------------- */

static VOID DispExtEvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode)
{
    WDFDEVICE Device = WdfIoQueueGetDevice(Queue);
    PDISPEXT_CONTEXT Ctx = DispExtGetContext(Device);
    NTSTATUS Status = STATUS_SUCCESS;
    size_t BytesReturned = 0;

    if (IoControlCode != IOCTL_APPLE_DISPEXT_GET_STATUS &&
        InterlockedCompareExchange(&Ctx->Stopping, 0, 0) != 0) {
        WdfRequestCompleteWithInformation(Request, STATUS_DEVICE_POWERED_OFF, 0);
        return;
    }

    switch (IoControlCode) {
    case IOCTL_APPLE_DISPEXT_GET_STATUS: {
        APPLE_DISPEXT_STATUS *OutStatus = NULL;
        if (OutputBufferLength < sizeof(APPLE_DISPEXT_STATUS)) {
            Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(APPLE_DISPEXT_STATUS), (PVOID *)&OutStatus, NULL);
        if (!NT_SUCCESS(Status)) break;

        /* Lock-free snapshot so telemetry never blocks on bringup */
        RtlCopyMemory(OutStatus, &Ctx->Status, sizeof(APPLE_DISPEXT_STATUS));
        BytesReturned = sizeof(APPLE_DISPEXT_STATUS);
        break;
    }

    case IOCTL_APPLE_DISPEXT_TEST_PATTERN: {
        uint32_t Variant = 0;
        uint32_t *InVar = NULL;
        if (InputBufferLength >= sizeof(uint32_t) &&
            NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, sizeof(uint32_t), (PVOID *)&InVar, NULL))) {
            Variant = *InVar;
        }
        {
            LARGE_INTEGER LockTmo;
            LockTmo.QuadPart = -(5000LL * 10000LL);
            if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
                Status = STATUS_DEVICE_BUSY;
                break;
            }
        }
        if (Ctx->Status.State != APPLE_DISPEXT_STATE_STREAMING || Ctx->ActiveHead == NULL) {
            Status = STATUS_DEVICE_NOT_READY;
        } else if (DispExtUsesDirectScanout(Ctx)) {
            uint32_t Front = Ctx->FrontFb;
            if (Front >= DISPEXT_FB_COUNT || Ctx->Fb[Front].CpuVa == NULL) {
                Status = STATUS_DEVICE_NOT_READY;
            } else {
                DispExtDrawTestPattern(
                    Ctx->Fb[Front].CpuVa, Ctx->Status.ActiveWidth, Ctx->Status.ActiveHeight,
                    Ctx->Status.ActiveStride, Variant);
                InterlockedIncrement((volatile LONG *)&Ctx->Status.SwapCount);
                DispExtInvalidatePendingAndMarkDirty(Ctx);
                Status = STATUS_SUCCESS;
            }
        } else {
            uint32_t Back = (Ctx->FrontFb + 1u) % DISPEXT_FB_COUNT;
            DispExtDrawTestPattern(
                Ctx->Fb[Back].CpuVa, Ctx->Status.ActiveWidth, Ctx->Status.ActiveHeight,
                Ctx->Status.ActiveStride, Variant);
            Status = DispExtSwapBuffer(Ctx, Ctx->ActiveHead, Back);
            if (NT_SUCCESS(Status)) {
                DispExtInvalidatePendingAndMarkDirty(Ctx);
            }
        }
        KeReleaseMutex(&Ctx->Lock, FALSE);
        break;
    }

    case IOCTL_APPLE_DISPEXT_PRESENT_FRAME: {
        APPLE_DISPEXT_PRESENT_REQ *ReqHdr = NULL;
        uint8_t *PixelBuf = NULL;
        size_t PixelLen = 0;

        if (InterlockedCompareExchange(&Ctx->NativeClientActive, 0, 0) != 0) {
            Status = STATUS_SUCCESS;
            break;
        }

        if (InputBufferLength < sizeof(APPLE_DISPEXT_PRESENT_REQ)) {
            Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        Status = WdfRequestRetrieveInputBuffer(Request, sizeof(APPLE_DISPEXT_PRESENT_REQ), (PVOID *)&ReqHdr, NULL);
        if (!NT_SUCCESS(Status)) break;

        if ((ReqHdr->Flags & APPLE_DISPEXT_PRESENT_FLAG_BLANK) != 0u) {
            {
                LARGE_INTEGER LockTmo;
                LockTmo.QuadPart = -(5000LL * 10000LL);
                if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
                    Status = STATUS_DEVICE_BUSY;
                    break;
                }
            }
            if (Ctx->Status.State != APPLE_DISPEXT_STATE_STREAMING || Ctx->ActiveHead == NULL) {
                Status = STATUS_DEVICE_NOT_READY;
            } else if (DispExtUsesDirectScanout(Ctx)) {
                uint32_t Front = Ctx->FrontFb;
                PDISPEXT_HEAD Head = Ctx->ActiveHead;
                uint32_t y, x;
                uint32_t W = Ctx->Status.ActiveWidth;
                uint32_t H = Ctx->Status.ActiveHeight;
                uint32_t Stride = Ctx->Status.ActiveStride;
                if (Head == NULL || Front >= DISPEXT_FB_COUNT || !Head->FbMapped[Front] ||
                    Ctx->Fb[Front].CpuVa == NULL || W == 0u || H == 0u ||
                    (uint64_t)W * 4u > (uint64_t)Stride ||
                    (uint64_t)H * (uint64_t)Stride > (uint64_t)Ctx->Fb[Front].Size) {
                    Status = STATUS_DEVICE_NOT_READY;
                } else {
                    for (y = 0; y < H; y++) {
                        uint32_t *Row = (uint32_t *)(Ctx->Fb[Front].CpuVa + (size_t)y * Stride);
                        for (x = 0; x < W; x++) Row[x] = 0xFF000000u;
                    }
                    DispExtDrainWriteCombine();
                    InterlockedIncrement((volatile LONG *)&Ctx->Status.SwapCount);
                    DispExtInvalidatePendingAndMarkDirty(Ctx);
                    Status = STATUS_SUCCESS;
                }
            } else {
                uint32_t Back = 0u;
                Status = DispExtWaitBackBufferRetiredLocked(Ctx, &Back);
                if (Status == STATUS_DEVICE_BUSY) {
                    break; /* Lock already released on busy timeout */
                }
                if (NT_SUCCESS(Status)) {
                    PDISPEXT_HEAD Head = Ctx->ActiveHead;
                    uint32_t y, x;
                    uint32_t W = Ctx->Status.ActiveWidth;
                    uint32_t H = Ctx->Status.ActiveHeight;
                    uint32_t Stride = Ctx->Status.ActiveStride;
                    if (Head == NULL || !Head->FbMapped[Back] || Ctx->Fb[Back].CpuVa == NULL ||
                        W == 0u || H == 0u || (uint64_t)W * 4u > (uint64_t)Stride ||
                        (uint64_t)H * (uint64_t)Stride > (uint64_t)Ctx->Fb[Back].Size) {
                        Status = STATUS_DEVICE_NOT_READY;
                    } else {
                        for (y = 0; y < H; y++) {
                            uint32_t *Row = (uint32_t *)(Ctx->Fb[Back].CpuVa + (size_t)y * Stride);
                            for (x = 0; x < W; x++) Row[x] = 0xFF000000u;
                        }
                        DispExtDrainWriteCombine();
                        Status = DispExtSwapBuffer(Ctx, Head, Back);
                        if (NT_SUCCESS(Status)) {
                            DispExtInvalidatePendingAndMarkDirty(Ctx);
                        }
                    }
                }
            }
            KeReleaseMutex(&Ctx->Lock, FALSE);
            break;
        }

        Status = WdfRequestRetrieveOutputBuffer(Request, 4u, (PVOID *)&PixelBuf, &PixelLen);
        if (!NT_SUCCESS(Status)) break;

        {
            LARGE_INTEGER LockTmo;
            LockTmo.QuadPart = -(5000LL * 10000LL);
            if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
                Status = STATUS_DEVICE_BUSY;
                break;
            }
        }
        if (Ctx->Status.State != APPLE_DISPEXT_STATE_STREAMING || Ctx->ActiveHead == NULL) {
            Status = STATUS_DEVICE_NOT_READY;
        } else if (ReqHdr->Width == 0u || ReqHdr->Height == 0u ||
                   Ctx->Status.ActiveWidth == 0u || Ctx->Status.ActiveHeight == 0u) {
            Status = STATUS_INVALID_PARAMETER;
        } else {
            BOOLEAN Direct = DispExtUsesDirectScanout(Ctx);
            uint32_t Back = 0u;
            if (Direct) {
                Back = Ctx->FrontFb;
                Status = (Back < DISPEXT_FB_COUNT) ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
            } else {
                Status = DispExtWaitBackBufferRetiredLocked(Ctx, &Back);
                if (Status == STATUS_DEVICE_BUSY) {
                    break; /* Lock already released on busy timeout */
                }
            }
            if (NT_SUCCESS(Status)) {
                PDISPEXT_HEAD Head = Ctx->ActiveHead;
                uint32_t ActiveW = Ctx->Status.ActiveWidth;
                uint32_t ActiveH = Ctx->Status.ActiveHeight;
                uint32_t CopyW = (ReqHdr->Width < ActiveW) ? ReqHdr->Width : ActiveW;
                uint32_t CopyH = (ReqHdr->Height < ActiveH) ? ReqHdr->Height : ActiveH;
                uint64_t SrcPitch64 = ReqHdr->Pitch ? (uint64_t)ReqHdr->Pitch : ((uint64_t)ReqHdr->Width * 4ull);
                uint32_t DstStride = Ctx->Status.ActiveStride;
                uint64_t RowBytes64 = (uint64_t)CopyW * 4ull;
                uint64_t ActiveRowBytes64 = (uint64_t)ActiveW * 4ull;
                uint64_t NeededSrc = (uint64_t)(CopyH - 1u) * SrcPitch64 + RowBytes64;
                uint64_t NeededDst = (uint64_t)ActiveH * (uint64_t)DstStride;
                uint8_t *Dst = Ctx->Fb[Back].CpuVa;
                uint32_t y;

                if (Head == NULL || Dst == NULL || !Head->FbMapped[Back] ||
                    SrcPitch64 < RowBytes64 || ActiveRowBytes64 > (uint64_t)DstStride ||
                    NeededDst > (uint64_t)Ctx->Fb[Back].Size ||
                    NeededSrc > (uint64_t)PixelLen) {
                    Status = STATUS_INVALID_BUFFER_SIZE;
                } else {
                    size_t SrcPitch = (size_t)SrcPitch64;
                    size_t RowBytes = (size_t)RowBytes64;
                    ULONGLONG T0 = DispExtNowUs();
                    ULONGLONG T1;
                    ULONGLONG T2;
                    if (CopyW == ActiveW && CopyH == ActiveH &&
                        SrcPitch == (size_t)DstStride && RowBytes == (size_t)DstStride) {
                        RtlCopyMemory(Dst, PixelBuf, (size_t)NeededDst);
                    } else {
                        for (y = 0; y < CopyH; y++) {
                            uint8_t *DstRow = Dst + (size_t)y * DstStride;
                            RtlCopyMemory(DstRow, PixelBuf + (size_t)y * SrcPitch, RowBytes);
                            if (CopyW < ActiveW) {
                                RtlZeroMemory(DstRow + RowBytes, (size_t)(ActiveW - CopyW) * 4u);
                            }
                        }
                        for (y = CopyH; y < ActiveH; y++) {
                            RtlZeroMemory(Dst + (size_t)y * DstStride, (size_t)ActiveW * 4u);
                        }
                    }
                    DispExtDrainWriteCombine();
                    T1 = DispExtNowUs();
                    if (Direct) {
                        Status = STATUS_SUCCESS;
                        T2 = T1;
                        InterlockedIncrement((volatile LONG *)&Ctx->Status.SwapCount);
                        KeWaitForSingleObject(&Ctx->FbLock, Executive, KernelMode, FALSE, NULL);
                        Ctx->FbDirty[Back].Left = 0u;
                        Ctx->FbDirty[Back].Top = 0u;
                        Ctx->FbDirty[Back].Right = 0u;
                        Ctx->FbDirty[Back].Bottom = 0u;
                        Ctx->Perf.TotalFrames++;
                        Ctx->Perf.SwappedFrames++;
                        Ctx->Perf.DirtyPixelsTotal += (uint64_t)ActiveW * (uint64_t)ActiveH;
                        Ctx->Perf.CopyUsTotal += (T1 >= T0) ? (T1 - T0) : 0ULL;
                        Ctx->Perf.LastCopyUs = (T1 >= T0 && (T1 - T0) <= 0xFFFFFFFFULL) ? (uint32_t)(T1 - T0) : 0u;
                        Ctx->Perf.LastSwapUs = 0u;
                        Ctx->Perf.LastDirtyPixels = ActiveW * ActiveH;
                        Ctx->Perf.ActiveFps = Ctx->Status.ActiveFps;
                        KeReleaseMutex(&Ctx->FbLock, FALSE);
                    } else {
                        Status = DispExtSwapBuffer(Ctx, Head, Back);
                        T2 = DispExtNowUs();
                        if (NT_SUCCESS(Status)) {
                            DispExtInvalidatePendingAndMarkDirty(Ctx);
                        }
                        Ctx->Perf.TotalFrames++;
                        Ctx->Perf.SwappedFrames++;
                        Ctx->Perf.DirtyPixelsTotal += (uint64_t)ActiveW * (uint64_t)ActiveH;
                        Ctx->Perf.CopyUsTotal += (T1 >= T0) ? (T1 - T0) : 0ULL;
                        Ctx->Perf.SwapUsTotal += (T2 >= T1) ? (T2 - T1) : 0ULL;
                        Ctx->Perf.LastCopyUs = (T1 >= T0 && (T1 - T0) <= 0xFFFFFFFFULL) ? (uint32_t)(T1 - T0) : 0u;
                        Ctx->Perf.LastSwapUs = (T2 >= T1 && (T2 - T1) <= 0xFFFFFFFFULL) ? (uint32_t)(T2 - T1) : 0u;
                        Ctx->Perf.LastDirtyPixels = ActiveW * ActiveH;
                        Ctx->Perf.ActiveFps = Ctx->Status.ActiveFps;
                    }
                }
            }
        }
        KeReleaseMutex(&Ctx->Lock, FALSE);
        break;
    }

    case IOCTL_APPLE_DISPEXT_SET_MODE: {
        APPLE_DISPEXT_SET_MODE_REQ *ModeReq = NULL;
        if (InputBufferLength < sizeof(APPLE_DISPEXT_SET_MODE_REQ)) {
            Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        Status = WdfRequestRetrieveInputBuffer(Request, sizeof(APPLE_DISPEXT_SET_MODE_REQ), (PVOID *)&ModeReq, NULL);
        if (!NT_SUCCESS(Status)) break;

        {
            LARGE_INTEGER LockTmo;
            LockTmo.QuadPart = -(5000LL * 10000LL);
            if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
                Status = STATUS_DEVICE_BUSY;
                break;
            }
        }
        if (Ctx->Status.State != APPLE_DISPEXT_STATE_STREAMING || Ctx->ActiveHead == NULL) {
            Status = STATUS_DEVICE_NOT_READY;
        } else {
            PDISPEXT_HEAD Head = Ctx->ActiveHead;
            uint32_t i, BestIdx = 0xFFFFFFFFu, BestDiff = 0xFFFFFFFFu;
            BOOLEAN BestSynthetic = TRUE;
            for (i = 0; i < Ctx->TimingModeCount && i < APPLE_DISPEXT_MAX_MODES; i++) {
                uint32_t mw = Ctx->Status.Modes[i].Width;
                uint32_t mh = Ctx->Status.Modes[i].Height;
                uint32_t mf = Ctx->Status.Modes[i].FpsInt +
                              ((Ctx->Status.Modes[i].FpsFrac >= 32768u) ? 1u : 0u);
                uint32_t stride = ((mw * 4u) + 63u) & ~63u;
                BOOLEAN IsSynthetic = ((Ctx->Status.Modes[i].Reserved[0] & APPLE_DISPEXT_TIMING_FLAG_SYNTHETIC) != 0u);
                uint32_t diff;
                if (!Ctx->Status.Modes[i].Valid) continue;
                if (mw != ModeReq->Width || mh != ModeReq->Height) continue;
                if ((uint64_t)stride * (uint64_t)mh > DISPEXT_FB_SIZE) continue;
                diff = (mf >= ModeReq->FpsInt) ? (mf - ModeReq->FpsInt) : (ModeReq->FpsInt - mf);
                if (BestIdx == 0xFFFFFFFFu ||
                    (!IsSynthetic && BestSynthetic) ||
                    (IsSynthetic == BestSynthetic && diff < BestDiff)) {
                    BestSynthetic = IsSynthetic;
                    BestDiff = diff;
                    BestIdx = i;
                }
            }
            if (BestIdx == 0xFFFFFFFFu) {
                Status = STATUS_NOT_SUPPORTED;
            } else if (BestIdx != Ctx->ActiveTimingIdx) {
                uint8_t Req[128];
                size_t ReqLen = asi_dcp_ib_set_mode_pack(
                    Ctx->RawTimingModes[BestIdx],
                    Ctx->RawColorModes[Ctx->ActiveColorIdx],
                    Req);
                int rc = DispExtIbootCmd(Head, ASI_DCP_IB_OP_SET_MODE, Req, ReqLen, NULL, 0u, NULL, TRUE);
                if (rc != ASI_DCP_IBOOT_RUNTIME_OK) {
                    Ctx->Status.LastError = rc;
                    Status = STATUS_IO_DEVICE_ERROR;
                } else {
                    ULONG Polls;
                    APPLE_TYPEC_DP_STATE_REQUEST SReq;
                    APPLE_TYPEC_DP_STATE_RESPONSE SResp;
                    uint32_t Back = (Ctx->FrontFb + 1u) % DISPEXT_FB_COUNT;
                    Ctx->ActiveTimingIdx     = BestIdx;
                    Ctx->Status.ActiveWidth  = Ctx->Status.Modes[BestIdx].Width;
                    Ctx->Status.ActiveHeight = Ctx->Status.Modes[BestIdx].Height;
                    Ctx->Status.ActiveFps    = Ctx->Status.Modes[BestIdx].FpsInt +
                                               ((Ctx->Status.Modes[BestIdx].FpsFrac >= 32768u) ? 1u : 0u);
                    Ctx->Status.ActiveStride = ((Ctx->Status.ActiveWidth * 4u) + 63u) & ~63u;
                    Head->IomfbFirstSwapClearDone = FALSE;
                    /* Pump EP callbacks triggered by SET_MODE so link/xbar settles before swap */
                    for (Polls = 0; Polls < 15u; Polls++) {
                        DispExtPumpOnce(Head);
                        DispExtDrainAllRx(Head);
                        DispExtSleepMs(2u);
                    }
                    RtlZeroMemory(&SReq, sizeof(SReq));
                    RtlZeroMemory(&SResp, sizeof(SResp));
                    SReq.PortIndex = Head->PortIndex;
                    if (NT_SUCCESS(DispExtCallTypeCIoctl(
                            IOCTL_APPLE_TYPEC_DP_GET_STATE, &SReq, sizeof(SReq), &SResp, sizeof(SResp))) &&
                        SResp.DpConn != 0u && (SResp.LinkRateMbps == 0u || SResp.XbarLinkUp == 0u)) {
                        APPLE_TYPEC_DP_RATE_REQUEST RReq;
                        RtlZeroMemory(&RReq, sizeof(RReq));
                        RReq.PortIndex = Head->PortIndex;
                        RReq.LinkRateMbps = Head->LinkRateMbps ? Head->LinkRateMbps : 5400u;
                        RReq.BringXbarUp = 1u;
                        (VOID)DispExtCallTypeCIoctl(IOCTL_APPLE_TYPEC_DP_SET_RATE, &RReq, sizeof(RReq), NULL, 0);
                    }
                    /* Clear backbuffer to opaque black at the new stride before swapping
                     * so the monitor never flashes a mis-strided previous-resolution frame. */
                    if (Ctx->Fb[Back].CpuVa != NULL &&
                        (uint64_t)Ctx->Status.ActiveHeight * (uint64_t)Ctx->Status.ActiveStride <= Ctx->Fb[Back].Size) {
                        uint32_t y, x;
                        uint32_t W = Ctx->Status.ActiveWidth;
                        uint32_t H = Ctx->Status.ActiveHeight;
                        uint32_t Stride = Ctx->Status.ActiveStride;
                        for (y = 0; y < H; y++) {
                            uint32_t *Row = (uint32_t *)(Ctx->Fb[Back].CpuVa + (size_t)y * Stride);
                            for (x = 0; x < W; x++) Row[x] = 0xFF000000u;
                        }
                        DispExtDrainWriteCombine();
                        Status = DispExtSwapBuffer(Ctx, Head, Back);
                    } else {
                        Status = DispExtSwapBuffer(Ctx, Head, Ctx->FrontFb);
                    }
                    if (NT_SUCCESS(Status)) {
                        DispExtInvalidatePendingAndMarkDirty(Ctx);
                    }
                }
            }
        }
        KeReleaseMutex(&Ctx->Lock, FALSE);
        break;
    }

    case IOCTL_APPLE_DISPEXT_RECONNECT:
        KeSetEvent(&Ctx->ReconnectEvent, IO_NO_INCREMENT, FALSE);
        Status = STATUS_SUCCESS;
        break;

    case IOCTL_APPLE_DISPEXT_GET_COLOR_INFO: {
        APPLE_DISPEXT_COLOR_INFO *OutInfo = NULL;
        uint32_t i;
        if (OutputBufferLength < sizeof(APPLE_DISPEXT_COLOR_INFO)) {
            Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(APPLE_DISPEXT_COLOR_INFO), (PVOID *)&OutInfo, NULL);
        if (!NT_SUCCESS(Status)) break;
        RtlZeroMemory(OutInfo, sizeof(*OutInfo));
        OutInfo->ActiveColorIdx  = Ctx->ActiveColorIdx;
        OutInfo->ColorModeCount  = Ctx->ColorModeCount;
        OutInfo->LayerFmt        = Ctx->LayerFmt ? Ctx->LayerFmt : ASI_DCP_FMT_BGRA;
        OutInfo->LayerColorspace = Ctx->LayerFmt ? Ctx->LayerColorspace : 2u;
        OutInfo->LayerEotf       = Ctx->LayerEotf ? Ctx->LayerEotf : ASI_DCP_EOTF_GAMMA_SDR;
        OutInfo->UseSetSurface   = Ctx->UseSetSurface;
        for (i = 0; i < Ctx->ColorModeCount && i < 16u; i++) {
            const uint8_t *m = Ctx->RawColorModes[i];
            OutInfo->Modes[i].Valid       = *(const uint32_t *)(m + 0);
            OutInfo->Modes[i].Colorimetry = *(const uint32_t *)(m + 4);
            OutInfo->Modes[i].Eotf        = *(const uint32_t *)(m + 8);
            OutInfo->Modes[i].Encoding    = *(const uint32_t *)(m + 12);
            OutInfo->Modes[i].Bpp         = *(const uint32_t *)(m + 16);
            OutInfo->Modes[i].Pad         = *(const uint32_t *)(m + 20);
        }
        BytesReturned = sizeof(APPLE_DISPEXT_COLOR_INFO);
        break;
    }

    case IOCTL_APPLE_DISPEXT_SET_COLOR_CFG: {
        APPLE_DISPEXT_COLOR_CFG *Cfg = NULL;
        if (InputBufferLength < sizeof(APPLE_DISPEXT_COLOR_CFG)) {
            Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        Status = WdfRequestRetrieveInputBuffer(Request, sizeof(APPLE_DISPEXT_COLOR_CFG), (PVOID *)&Cfg, NULL);
        if (!NT_SUCCESS(Status)) break;

        {
            LARGE_INTEGER LockTmo;
            LockTmo.QuadPart = -(5000LL * 10000LL);
            if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
                Status = STATUS_DEVICE_BUSY;
                break;
            }
        }
        if (Ctx->Status.State != APPLE_DISPEXT_STATE_STREAMING || Ctx->ActiveHead == NULL) {
            Status = STATUS_DEVICE_NOT_READY;
        } else if (Cfg->UseSetSurface == 0u && !Ctx->ActiveHead->IbootWireV2 && Ctx->ChipId == 0x6000u) {
            /* SWAP_BEGIN/SET_LAYER/END fails on T6000 AFKv1 and poisons channel_dirty. */
            Status = STATUS_NOT_SUPPORTED;
        } else {
            PDISPEXT_HEAD Head = Ctx->ActiveHead;
            if (Cfg->LayerFmt != 0u)        Ctx->LayerFmt = Cfg->LayerFmt;
            if (Cfg->LayerColorspace != 0xFFFFFFFFu) {
                if (!Ctx->LayerFmt) Ctx->LayerFmt = ASI_DCP_FMT_BGRA;
                Ctx->LayerColorspace = Cfg->LayerColorspace;
            }
            if (Cfg->LayerEotf != 0u)       Ctx->LayerEotf = Cfg->LayerEotf;
            Ctx->UseSetSurface = Cfg->UseSetSurface;

            if (Cfg->ColorIdx != 0xFFFFFFFFu && Cfg->ColorIdx < Ctx->ColorModeCount) {
                uint8_t Req[128];
                size_t ReqLen = asi_dcp_ib_set_mode_pack(
                    Ctx->RawTimingModes[Ctx->ActiveTimingIdx],
                    Ctx->RawColorModes[Cfg->ColorIdx],
                    Req);
                int rc = DispExtIbootCmd(Head, ASI_DCP_IB_OP_SET_MODE, Req, ReqLen, NULL, 0u, NULL, TRUE);
                if (rc != ASI_DCP_IBOOT_RUNTIME_OK) {
                    Ctx->Status.LastError = rc;
                    Status = STATUS_IO_DEVICE_ERROR;
                } else {
                    Ctx->ActiveColorIdx = Cfg->ColorIdx;
                }
            }
            if (NT_SUCCESS(Status)) {
                Status = DispExtSwapBuffer(Ctx, Head, Ctx->FrontFb);
            }
        }
        KeReleaseMutex(&Ctx->Lock, FALSE);
        break;
    }

    case IOCTL_APPLE_DISPEXT_GET_HDR_INFO: {
        APPLE_DISPEXT_HDR_INFO *OutHdr = NULL;
        if (OutputBufferLength < sizeof(APPLE_DISPEXT_HDR_INFO)) {
            Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(APPLE_DISPEXT_HDR_INFO), (PVOID *)&OutHdr, NULL);
        if (!NT_SUCCESS(Status)) break;
        RtlZeroMemory(OutHdr, sizeof(*OutHdr));
        OutHdr->Supported = (Ctx->HdrColorIdx < Ctx->ColorModeCount) ? 1u : 0u;
        OutHdr->Active = Ctx->HdrActive ? 1u : 0u;
        OutHdr->HdrColorIdx = Ctx->HdrColorIdx;
        OutHdr->SdrColorIdx = Ctx->SdrColorIdx;
        OutHdr->ActiveColorIdx = Ctx->ActiveColorIdx;
        OutHdr->SurfaceFourcc = Ctx->HdrActive ? ASI_DCPEP_FOURCC_L10R : ASI_DCPEP_FOURCC_BGRA;
        BytesReturned = sizeof(APPLE_DISPEXT_HDR_INFO);
        break;
    }

    case IOCTL_APPLE_DISPEXT_SET_HDR_MODE: {
        APPLE_DISPEXT_HDR_REQ *HdrReq = NULL;
        if (InputBufferLength < sizeof(APPLE_DISPEXT_HDR_REQ)) {
            Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        Status = WdfRequestRetrieveInputBuffer(Request, sizeof(APPLE_DISPEXT_HDR_REQ), (PVOID *)&HdrReq, NULL);
        if (!NT_SUCCESS(Status)) break;
        {
            LARGE_INTEGER LockTmo;
            LockTmo.QuadPart = -(5000LL * 10000LL);
            if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
                Status = STATUS_DEVICE_BUSY;
                break;
            }
        }
        if (Ctx->Status.State != APPLE_DISPEXT_STATE_STREAMING || Ctx->ActiveHead == NULL) {
            Status = STATUS_DEVICE_NOT_READY;
        } else {
            BOOLEAN WantHdr = (HdrReq->EnableHdr != 0u) ? TRUE : FALSE;
            uint32_t TargetColorIdx = WantHdr ? Ctx->HdrColorIdx : Ctx->SdrColorIdx;
            if (TargetColorIdx >= Ctx->ColorModeCount) {
                Status = STATUS_NOT_SUPPORTED;
            } else if (WantHdr != Ctx->HdrActive || Ctx->ActiveColorIdx != TargetColorIdx) {
                PDISPEXT_HEAD Head = Ctx->ActiveHead;
                uint8_t Req[128];
                size_t ReqLen = asi_dcp_ib_set_mode_pack(
                    Ctx->RawTimingModes[Ctx->ActiveTimingIdx],
                    Ctx->RawColorModes[TargetColorIdx],
                    Req);
                int rc = DispExtIbootCmd(Head, ASI_DCP_IB_OP_SET_MODE, Req, ReqLen, NULL, 0u, NULL, TRUE);
                if (rc != ASI_DCP_IBOOT_RUNTIME_OK) {
                    Ctx->Status.LastError = rc;
                    Status = STATUS_IO_DEVICE_ERROR;
                } else {
                    ULONG Polls;
                    uint32_t Back = (Ctx->FrontFb + 1u) % DISPEXT_FB_COUNT;
                    uint32_t Black = WantHdr ? 0xC0000000u : 0xFF000000u;
                    for (Polls = 0u; Polls < 10u; Polls++) {
                        DispExtPumpOnce(Head);
                        DispExtDrainAllRx(Head);
                        DispExtSleepMs(2u);
                    }
                    Ctx->ActiveColorIdx = TargetColorIdx;
                    Ctx->HdrActive = WantHdr;
                    Head->IomfbFirstSwapClearDone = FALSE;
                    if (Ctx->Fb[Back].CpuVa != NULL &&
                        (uint64_t)Ctx->Status.ActiveHeight * (uint64_t)Ctx->Status.ActiveStride <= Ctx->Fb[Back].Size) {
                        uint32_t y, x;
                        uint32_t W = Ctx->Status.ActiveWidth;
                        uint32_t H = Ctx->Status.ActiveHeight;
                        uint32_t Stride = Ctx->Status.ActiveStride;
                        for (y = 0u; y < H; y++) {
                            uint32_t *Row = (uint32_t *)(Ctx->Fb[Back].CpuVa + (size_t)y * Stride);
                            for (x = 0u; x < W; x++) Row[x] = Black;
                        }
                        DispExtDrainWriteCombine();
                        Status = DispExtSwapBuffer(Ctx, Head, Back);
                    } else {
                        Status = DispExtSwapBuffer(Ctx, Head, Ctx->FrontFb);
                    }
                    if (!NT_SUCCESS(Status) && WantHdr) {
                        size_t RbLen = asi_dcp_ib_set_mode_pack(
                            Ctx->RawTimingModes[Ctx->ActiveTimingIdx],
                            Ctx->RawColorModes[Ctx->SdrColorIdx],
                            Req);
                        Ctx->HdrActive = FALSE;
                        Ctx->ActiveColorIdx = Ctx->SdrColorIdx;
                        Head->IomfbFirstSwapClearDone = FALSE;
                        (void)DispExtIbootCmd(Head, ASI_DCP_IB_OP_SET_MODE, Req, RbLen, NULL, 0u, NULL, TRUE);
                        Status = STATUS_IO_DEVICE_ERROR;
                    } else if (NT_SUCCESS(Status)) {
                        DispExtInvalidatePendingAndMarkDirty(Ctx);
                    }
                }
            }
        }
        if (NT_SUCCESS(Status) && OutputBufferLength >= sizeof(APPLE_DISPEXT_HDR_INFO)) {
            APPLE_DISPEXT_HDR_INFO *OutHdr = NULL;
            if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof(APPLE_DISPEXT_HDR_INFO), (PVOID *)&OutHdr, NULL))) {
                OutHdr->Supported = (Ctx->HdrColorIdx < Ctx->ColorModeCount) ? 1u : 0u;
                OutHdr->Active = Ctx->HdrActive ? 1u : 0u;
                OutHdr->HdrColorIdx = Ctx->HdrColorIdx;
                OutHdr->SdrColorIdx = Ctx->SdrColorIdx;
                OutHdr->ActiveColorIdx = Ctx->ActiveColorIdx;
                OutHdr->SurfaceFourcc = Ctx->HdrActive ? ASI_DCPEP_FOURCC_L10R : ASI_DCPEP_FOURCC_BGRA;
                BytesReturned = sizeof(APPLE_DISPEXT_HDR_INFO);
            }
        }
        KeReleaseMutex(&Ctx->Lock, FALSE);
        break;
    }

    case IOCTL_APPLE_DISPEXT_GET_PERF: {
        APPLE_DISPEXT_PERF *OutPerf = NULL;
        if (OutputBufferLength < sizeof(APPLE_DISPEXT_PERF)) {
            Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(APPLE_DISPEXT_PERF), (PVOID *)&OutPerf, NULL);
        if (!NT_SUCCESS(Status)) break;
        RtlCopyMemory(OutPerf, &Ctx->Perf, sizeof(APPLE_DISPEXT_PERF));
        OutPerf->ActiveFps = Ctx->Status.ActiveFps;
        BytesReturned = sizeof(APPLE_DISPEXT_PERF);
        break;
    }

    case IOCTL_APPLE_DISPEXT_GET_CRASHLOG: {
        APPLE_DISPEXT_CRASHLOG *OutLog = NULL;
        if (OutputBufferLength < sizeof(APPLE_DISPEXT_CRASHLOG)) {
            Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(APPLE_DISPEXT_CRASHLOG), (PVOID *)&OutLog, NULL);
        if (!NT_SUCCESS(Status)) break;
        RtlCopyMemory(OutLog, &Ctx->CrashLog, sizeof(APPLE_DISPEXT_CRASHLOG));
        BytesReturned = sizeof(APPLE_DISPEXT_CRASHLOG);
        break;
    }

    case IOCTL_APPLE_DISPEXT_GET_DPTX_TRACE: {
        APPLE_DISPEXT_DPTX_TRACE *OutTrace = NULL;
        uint32_t Total;
        uint32_t Count;
        uint32_t Start;
        uint32_t k;
        if (OutputBufferLength < sizeof(APPLE_DISPEXT_DPTX_TRACE)) {
            Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(APPLE_DISPEXT_DPTX_TRACE), (PVOID *)&OutTrace, NULL);
        if (!NT_SUCCESS(Status)) break;
        RtlZeroMemory(OutTrace, sizeof(*OutTrace));
        Total = Ctx->DptxTrace.TotalCalls;
        Count = Ctx->DptxTrace.Count;
        if (Count > APPLE_DISPEXT_MAX_DPTX_TRACE) Count = APPLE_DISPEXT_MAX_DPTX_TRACE;
        OutTrace->TotalCalls = Total;
        OutTrace->Count = Count;
        OutTrace->FirstCount = (Ctx->DptxTrace.FirstCount <= APPLE_DISPEXT_MAX_DPTX_TRACE)
                                   ? Ctx->DptxTrace.FirstCount
                                   : APPLE_DISPEXT_MAX_DPTX_TRACE;
        for (k = 0u; k < OutTrace->FirstCount; k++) {
            OutTrace->FirstEntries[k] = Ctx->DptxTrace.FirstEntries[k];
        }
        Start = (Total > Count) ? (Total - Count) : 0u;
        for (k = 0u; k < Count; k++) {
            OutTrace->Entries[k] = Ctx->DptxTrace.Entries[(Start + k) % APPLE_DISPEXT_MAX_DPTX_TRACE];
        }
        BytesReturned = sizeof(APPLE_DISPEXT_DPTX_TRACE);
        break;
    }

    case IOCTL_APPLE_DISPEXT_GET_IOMFB: {
        APPLE_DISPEXT_IOMFB_INFO *OutInfo = NULL;
        PDISPEXT_HEAD Head = Ctx->ActiveHead;
        if (OutputBufferLength < sizeof(APPLE_DISPEXT_IOMFB_INFO)) {
            Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(APPLE_DISPEXT_IOMFB_INFO), (PVOID *)&OutInfo, NULL);
        if (!NT_SUCCESS(Status)) break;
        if (Ctx->IomfbDisabledAfterCrash && Ctx->HasLastCrashIomfb &&
            (Head == NULL || !Head->DcpepReady)) {
            RtlCopyMemory(OutInfo, &Ctx->LastCrashIomfb, sizeof(*OutInfo));
            OutInfo->IomfbDisabledAfterCrash = 1u;
            OutInfo->DcpDartErr = Ctx->LastCrashDcpDartErr;
            OutInfo->DispDartErr = Ctx->LastCrashDispDartErr;
            if (Head != NULL && Head->IomfbSwapActive) {
                OutInfo->ActiveSwapPath = APPLE_DISPEXT_SWAP_PATH_IOMFB;
            } else if (DispExtUsesDirectScanout(Ctx)) {
                OutInfo->ActiveSwapPath = APPLE_DISPEXT_SWAP_PATH_DIRECT;
            } else {
                OutInfo->ActiveSwapPath = APPLE_DISPEXT_SWAP_PATH_IBOOT;
            }
        } else {
            DispExtFillIomfbInfoLocked(Ctx, Head, OutInfo);
        }
        BytesReturned = sizeof(APPLE_DISPEXT_IOMFB_INFO);
        break;
    }

    case IOCTL_APPLE_DISPEXT_GET_EDID: {
        APPLE_DISPEXT_EDID *OutEdid = NULL;
        uint32_t CopyLen;
        if (OutputBufferLength < sizeof(APPLE_DISPEXT_EDID)) {
            Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(APPLE_DISPEXT_EDID), (PVOID *)&OutEdid, NULL);
        if (!NT_SUCCESS(Status)) break;
        RtlZeroMemory(OutEdid, sizeof(*OutEdid));
        CopyLen = (Ctx->EdidLength <= APPLE_DISPEXT_MAX_EDID_SIZE) ? Ctx->EdidLength : APPLE_DISPEXT_MAX_EDID_SIZE;
        OutEdid->Length = CopyLen;
        if (CopyLen > 0u) {
            RtlCopyMemory(OutEdid->Data, Ctx->EdidData, CopyLen);
        } else {
            RtlCopyMemory(OutEdid->Data, Ctx->EdidData, 32u);
        }
        BytesReturned = sizeof(APPLE_DISPEXT_EDID);
        break;
    }

    case IOCTL_APPLE_DISPEXT_GET_AUDIO_INFO: {
        APPLE_DISPEXT_AUDIO_INFO *OutInfo = NULL;
        if (OutputBufferLength < sizeof(APPLE_DISPEXT_AUDIO_INFO)) {
            Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(APPLE_DISPEXT_AUDIO_INFO), (PVOID *)&OutInfo, NULL);
        if (!NT_SUCCESS(Status)) break;
        {
            LARGE_INTEGER LockTmo;
            LockTmo.QuadPart = -(2000LL * 10000LL);
            if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
                Status = STATUS_DEVICE_BUSY;
                break;
            }
        }
        DispExtAvFillInfoLocked(Ctx, Ctx->ActiveHead, OutInfo);
        KeReleaseMutex(&Ctx->Lock, FALSE);
        BytesReturned = sizeof(APPLE_DISPEXT_AUDIO_INFO);
        break;
    }

    case IOCTL_APPLE_DISPEXT_AUDIO_PROBE: {
        APPLE_DISPEXT_AUDIO_INFO *OutInfo = NULL;
        if (OutputBufferLength < sizeof(APPLE_DISPEXT_AUDIO_INFO)) {
            Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(APPLE_DISPEXT_AUDIO_INFO), (PVOID *)&OutInfo, NULL);
        if (!NT_SUCCESS(Status)) break;
        {
            LARGE_INTEGER LockTmo;
            LockTmo.QuadPart = -(5000LL * 10000LL);
            if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
                Status = STATUS_DEVICE_BUSY;
                break;
            }
        }
        if (Ctx->ActiveHead != NULL) {
            DispExtAvOpenAndReadElementsLocked(Ctx, Ctx->ActiveHead);
        }
        DispExtAvFillInfoLocked(Ctx, Ctx->ActiveHead, OutInfo);
        KeReleaseMutex(&Ctx->Lock, FALSE);
        BytesReturned = sizeof(APPLE_DISPEXT_AUDIO_INFO);
        break;
    }

    case IOCTL_APPLE_DISPEXT_AUDIO_START: {
        APPLE_DISPEXT_AUDIO_START_REQ *InReq = NULL;
        APPLE_DISPEXT_AUDIO_START_REQ ReqCopy;
        APPLE_DISPEXT_AUDIO_START_RESP *OutResp = NULL;
        struct asi_dcp_av_audio_mode Sel;
        PDISPEXT_HEAD Head;
        const struct asi_dcp_av_audio_cmds *Cmds;

        if (InputBufferLength < sizeof(APPLE_DISPEXT_AUDIO_START_REQ) ||
            OutputBufferLength < sizeof(APPLE_DISPEXT_AUDIO_START_RESP)) {
            Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        Status = WdfRequestRetrieveInputBuffer(Request, sizeof(APPLE_DISPEXT_AUDIO_START_REQ), (PVOID *)&InReq, NULL);
        if (!NT_SUCCESS(Status)) break;
        ReqCopy = *InReq;
        Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(APPLE_DISPEXT_AUDIO_START_RESP), (PVOID *)&OutResp, NULL);
        if (!NT_SUCCESS(Status)) break;
        RtlZeroMemory(OutResp, sizeof(*OutResp));
        {
            LARGE_INTEGER LockTmo;
            LockTmo.QuadPart = -(5000LL * 10000LL);
            if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
                Status = STATUS_DEVICE_BUSY;
                break;
            }
        }
        Head = Ctx->ActiveHead;
        if (Head == NULL || !Head->AvAudioAnnounced) {
            KeReleaseMutex(&Ctx->Lock, FALSE);
            OutResp->LastError = -10;
            Status = STATUS_DEVICE_NOT_CONNECTED;
            BytesReturned = sizeof(*OutResp);
            break;
        }
        if (!Head->AvAudioOpen || Head->AvAudioModeCount == 0u) {
            DispExtAvOpenAndReadElementsLocked(Ctx, Head);
        }
        if (!Head->AvAudioOpen || Head->AvAudioModeCount == 0u) {
            OutResp->LastError = Head->AvAudioLastError;
            KeReleaseMutex(&Ctx->Lock, FALSE);
            Status = STATUS_DEVICE_NOT_READY;
            BytesReturned = sizeof(*OutResp);
            break;
        }
        if (asi_dcp_av_select_mode(
                Head->AvAudioModes, Head->AvAudioModeCount,
                ReqCopy.SampleRate, ReqCopy.SampleBits, ReqCopy.Channels, &Sel) != ASI_DCP_AV_OK) {
            OutResp->LastError = ASI_DCP_AV_ERR_NOT_FOUND;
            KeReleaseMutex(&Ctx->Lock, FALSE);
            Status = STATUS_NOT_SUPPORTED;
            BytesReturned = sizeof(*OutResp);
            break;
        }
        DispExtAvStopLinkLocked(Ctx, Head);
        Cmds = DispExtAvGetCmds(Head);
        Status = DispExtAvSvcCallLocked(
            Ctx, Head, 0u, Cmds->prepare,
            Sel.cookie, ASI_DCP_AV_COOKIE_SIZE, 64u - ASI_DCP_AV_COOKIE_SIZE,
            NULL, 0u, 64u);
        if (NT_SUCCESS(Status)) {
            Status = DispExtAvSvcCallLocked(
                Ctx, Head, 0u, Cmds->start_link,
                Sel.cookie, ASI_DCP_AV_COOKIE_SIZE, 64u - ASI_DCP_AV_COOKIE_SIZE,
                NULL, 0u, 64u);
            if (NT_SUCCESS(Status)) {
                Head->AvAudioLinkStarted = TRUE;
                Head->AvAudioLastError = 0;
            } else {
                (VOID)DispExtAvSvcCallLocked(Ctx, Head, 0u, Cmds->unprepare, NULL, 0u, 64u, NULL, 0u, 64u);
                Head->AvAudioLastError = (int32_t)Status;
            }
        } else {
            Head->AvAudioLastError = (int32_t)Status;
        }
        OutResp->SlotIndex = Head->SlotIndex;
        OutResp->ConnectionCookie = Head->AvAudioConnectionCookie;
        OutResp->MatchedRate = Sel.sample_rate;
        OutResp->MatchedBits = Sel.sample_bits;
        OutResp->MatchedChannels = Sel.channels;
        OutResp->LastError = Head->AvAudioLastError;
        RtlCopyMemory(OutResp->Cookie, Sel.cookie, APPLE_DISPEXT_AUDIO_COOKIE_SIZE);
        KeReleaseMutex(&Ctx->Lock, FALSE);
        BytesReturned = sizeof(*OutResp);
        break;
    }

    case IOCTL_APPLE_DISPEXT_AUDIO_STOP: {
        {
            LARGE_INTEGER LockTmo;
            LockTmo.QuadPart = -(5000LL * 10000LL);
            if (KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
                Status = STATUS_DEVICE_BUSY;
                break;
            }
        }
        if (Ctx->ActiveHead != NULL) {
            DispExtAvStopLinkLocked(Ctx, Ctx->ActiveHead);
        }
        KeReleaseMutex(&Ctx->Lock, FALSE);
        break;
    }

    default:
        Status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    WdfRequestCompleteWithInformation(Request, Status, BytesReturned);
}

/* -------------------------------------------------------------------------
 * WDF Driver / Device Lifecycle
 * ------------------------------------------------------------------------- */

static VOID DispExtSwapThreadRoutine(_In_ PVOID StartContext)
{
    PDISPEXT_CONTEXT Ctx = (PDISPEXT_CONTEXT)StartContext;
    PVOID Events[2] = { &Ctx->StopEvent, &Ctx->SwapWakeEvent };

    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);

    for (;;) {
        NTSTATUS WaitSt = KeWaitForMultipleObjects(2, Events, WaitAny, Executive, KernelMode, FALSE, NULL, NULL);
        if (WaitSt == STATUS_WAIT_0 || InterlockedCompareExchange(&Ctx->Stopping, 0, 0) != 0) {
            break;
        }

        for (;;) {
            uint32_t TargetFb;
            uint32_t Gen;
            ULONGLONG T1 = 0ULL;
            ULONGLONG T2 = 0ULL;
            NTSTATUS SwapSt = STATUS_UNSUCCESSFUL;

            KeWaitForSingleObject(&Ctx->FbLock, Executive, KernelMode, FALSE, NULL);
            if (Ctx->PendingFb >= DISPEXT_FB_COUNT ||
                Ctx->Status.State != APPLE_DISPEXT_STATE_STREAMING ||
                InterlockedCompareExchange(&Ctx->Stopping, 0, 0) != 0) {
                KeReleaseMutex(&Ctx->FbLock, FALSE);
                break;
            }
            TargetFb = Ctx->PendingFb;
            Ctx->PendingFb = DISPEXT_FB_NONE;
            Ctx->InFlightFb = TargetFb;
            Gen = Ctx->ModeGen;
            KeReleaseMutex(&Ctx->FbLock, FALSE);

            KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, NULL);
            if (Ctx->Status.State == APPLE_DISPEXT_STATE_STREAMING &&
                Ctx->ActiveHead != NULL &&
                Ctx->ModeGen == Gen &&
                InterlockedCompareExchange(&Ctx->Stopping, 0, 0) == 0) {
                T1 = DispExtNowUs();
                SwapSt = DispExtSwapBuffer(Ctx, Ctx->ActiveHead, TargetFb);
                T2 = DispExtNowUs();
            }
            KeReleaseMutex(&Ctx->Lock, FALSE);

            KeWaitForSingleObject(&Ctx->FbLock, Executive, KernelMode, FALSE, NULL);
            if (NT_SUCCESS(SwapSt) && Ctx->ModeGen == Gen && T2 >= T1) {
                ULONGLONG Elapsed = T2 - T1;
                Ctx->Perf.SwapUsTotal += Elapsed;
                Ctx->Perf.LastSwapUs = (Elapsed <= 0xFFFFFFFFULL) ? (uint32_t)Elapsed : 0xFFFFFFFFu;
                Ctx->Perf.SwappedFrames++;
            }
            Ctx->InFlightFb = DISPEXT_FB_NONE;
            KeReleaseMutex(&Ctx->FbLock, FALSE);
        }
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS DispExtStartWorker(_Inout_ PDISPEXT_CONTEXT Ctx)
{
    HANDLE ThreadHandle = NULL;
    HANDLE SwapHandle = NULL;
    NTSTATUS Status;

    InterlockedExchange(&Ctx->Stopping, 0);
    KeClearEvent(&Ctx->StopEvent);
    KeClearEvent(&Ctx->ReconnectEvent);
    KeClearEvent(&Ctx->SwapWakeEvent);

    Status = PsCreateSystemThread(
        &SwapHandle,
        THREAD_ALL_ACCESS,
        NULL,
        NULL,
        NULL,
        DispExtSwapThreadRoutine,
        Ctx);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }
    ObReferenceObjectByHandle(SwapHandle, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&Ctx->SwapThread, NULL);
    ZwClose(SwapHandle);

    Status = PsCreateSystemThread(
        &ThreadHandle,
        THREAD_ALL_ACCESS,
        NULL,
        NULL,
        NULL,
        DispExtWorkerThreadRoutine,
        Ctx);
    if (!NT_SUCCESS(Status)) {
        InterlockedExchange(&Ctx->Stopping, 1);
        KeSetEvent(&Ctx->StopEvent, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(Ctx->SwapThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Ctx->SwapThread);
        Ctx->SwapThread = NULL;
        return Status;
    }
    ObReferenceObjectByHandle(ThreadHandle, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&Ctx->WorkerThread, NULL);
    ZwClose(ThreadHandle);
    return STATUS_SUCCESS;
}

static VOID DispExtStopWorker(_Inout_ PDISPEXT_CONTEXT Ctx)
{
    InterlockedExchange(&Ctx->Stopping, 1);
    KeSetEvent(&Ctx->StopEvent, IO_NO_INCREMENT, FALSE);
    if (Ctx->SwapThread != NULL) {
        KeWaitForSingleObject(Ctx->SwapThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Ctx->SwapThread);
        Ctx->SwapThread = NULL;
    }
    if (Ctx->WorkerThread != NULL) {
        KeWaitForSingleObject(Ctx->WorkerThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Ctx->WorkerThread);
        Ctx->WorkerThread = NULL;
    }
}

static VOID DispExtUnmapHeadHardware(_Inout_ PDISPEXT_HEAD Head)
{
    /* Do not sleep dcpext RTKit on unload (keeps live session intact), but unmap all CPU MMIO windows
     * including the 16 KiB DART RootVa mappings from AppleDisplayDartPlatformAttach*. */
    if (Head->DcpDart.RootVa != NULL) {
        MmUnmapIoSpace(Head->DcpDart.RootVa, NTASI_DART_PAGE_SIZE);
    }
    RtlZeroMemory(&Head->DcpDart, sizeof(Head->DcpDart));
    if (Head->PiodmaDart.RootVa != NULL && Head->PiodmaDart.RootVa != Head->DispDart.RootVa) {
        MmUnmapIoSpace(Head->PiodmaDart.RootVa, NTASI_DART_PAGE_SIZE);
    }
    RtlZeroMemory(&Head->PiodmaDart, sizeof(Head->PiodmaDart));
    Head->PiodmaSharedRoot = FALSE;
    Head->PiodmaReady = FALSE;
    if (Head->DispDart.RootVa != NULL) {
        MmUnmapIoSpace(Head->DispDart.RootVa, NTASI_DART_PAGE_SIZE);
    }
    RtlZeroMemory(&Head->DispDart, sizeof(Head->DispDart));
    if (Head->CoprocBase != NULL) {
        MmUnmapIoSpace(Head->CoprocBase, Head->CoprocSize);
        Head->CoprocBase = NULL;
        Head->CoprocSize = 0;
    }
    if (Head->DcpDartBase != NULL) {
        MmUnmapIoSpace(Head->DcpDartBase, Head->DcpDartSize);
        Head->DcpDartBase = NULL;
        Head->DcpDartSize = 0;
    }
    if (Head->DispDartBase != NULL) {
        MmUnmapIoSpace(Head->DispDartBase, Head->DispDartSize);
        Head->DispDartBase = NULL;
        Head->DispDartSize = 0;
    }
}

static BOOLEAN DispExtDartMatchesHardware(_In_ const APPLE_DISPLAY_DART_PLATFORM *Dart)
{
    uint32_t Tcr;
    uint32_t Ttbr;
    uint32_t ExpectedTtbr;
    uint64_t RootPa;

    if (Dart == NULL || !Dart->Attached || Dart->Registers == NULL ||
        Dart->RootPhysical.QuadPart == 0)
        return FALSE;

    RootPa = (uint64_t)Dart->RootPhysical.QuadPart;
    if (Dart->IsT6000) {
        ULONG TcrOff = 0x100u + Dart->Sid * 4u;
        ULONG TtbrOff = 0x200u + Dart->Sid * 16u;
        if (TtbrOff + sizeof(ULONG) > Dart->RegisterLength)
            return FALSE;
        Tcr = READ_REGISTER_ULONG((volatile ULONG *)(Dart->Registers + TcrOff));
        if ((Tcr & 0x80u) == 0u)
            return FALSE;
        Ttbr = READ_REGISTER_ULONG((volatile ULONG *)(Dart->Registers + TtbrOff));
        ExpectedTtbr = (uint32_t)(RootPa >> 12) | 0x80000000u;
        return Ttbr == ExpectedTtbr;
    } else {
        ULONG TcrOff = 0x1000u + Dart->Sid * 4u;
        ULONG TtbrOff = 0x1400u + Dart->Sid * 4u;
        if (TtbrOff + sizeof(ULONG) > Dart->RegisterLength)
            return FALSE;
        Tcr = READ_REGISTER_ULONG((volatile ULONG *)(Dart->Registers + TcrOff));
        if ((Tcr & 0x1u) == 0u)
            return FALSE;
        Ttbr = READ_REGISTER_ULONG((volatile ULONG *)(Dart->Registers + TtbrOff));
        ExpectedTtbr = ((uint32_t)(RootPa >> 12) & 0x3ffffffcu) | 0x1u;
        return Ttbr == ExpectedTtbr;
    }
}

/*
 * Check whether a dcpext head lost power across D3 (S4 / hybrid sleep) vs
 * stayed live across warm Modern Standby (S0ix).
 */
static BOOLEAN DispExtHeadIsColdResetLocked(_In_ const DISPEXT_CONTEXT *Ctx, _In_ const DISPEXT_HEAD *Head)
{
    uint32_t AscCtl;

    if (Ctx->ParkedForHibernate)
        return TRUE;
    if (Head->CoprocBase == NULL || !Head->DcpDart.Attached || !Head->DispDart.Attached)
        return TRUE;
    AscCtl = READ_REGISTER_ULONG((volatile ULONG *)(Head->CoprocBase + NTASI_ASC_CPU_CONTROL));
    if ((AscCtl & NTASI_ASC_CPU_CONTROL_START) == 0u)
        return TRUE;
    if (!DispExtDartMatchesHardware(&Head->DcpDart) ||
        !DispExtDartMatchesHardware(&Head->DispDart))
        return TRUE;
    return FALSE;
}

static VOID DispExtFreeAfkPagesCold(_Inout_ struct asi_dcp_afk_transport *T)
{
    if (T != NULL && T->allocation_active && T->allocation.cpu_address != NULL) {
        DispExtFreeContigPages(
            T->allocation.cpu_address,
            (uint64_t *)T->allocation.cookie,
            T->allocation.page_count);
        RtlZeroMemory(&T->allocation, sizeof(T->allocation));
        T->allocation_active = 0u;
    }
}

/*
 * Tear down one head's session state ONLY after cold S4 power loss (firmware is
 * dead, so freeing RTKit/AFK/iBoot backing pages cannot cause DMA UAF, and we
 * do NOT touch the fresh DART L1 table). Keeps OOL & shared Fb backing pages.
 */
static VOID DispExtResetColdHeadLocked(_Inout_ PDISPEXT_CONTEXT Ctx, _Inout_ PDISPEXT_HEAD Head)
{
    uint32_t i;

    if (Head->Iboot.tx.allocation_active && Head->Iboot.tx.allocation.cpu_address != NULL) {
        DispExtFreeContigPages(
            Head->Iboot.tx.allocation.cpu_address,
            (uint64_t *)Head->Iboot.tx.allocation.cookie,
            Head->Iboot.tx.allocation.page_count);
    }
    if (Head->Iboot.rx.allocation_active && Head->Iboot.rx.allocation.cpu_address != NULL) {
        DispExtFreeContigPages(
            Head->Iboot.rx.allocation.cpu_address,
            (uint64_t *)Head->Iboot.rx.allocation.cookie,
            Head->Iboot.rx.allocation.page_count);
    }
    for (i = 0u; i < Head->AuxAfkCount; i++) {
        if (Head->AuxAfk[i].Active) {
            DispExtFreeAfkPagesCold(&Head->AuxAfk[i].Afk);
        }
    }
    DispExtFreeAfkPagesCold(&Head->AfkDptx);
    DispExtFreeAfkPagesCold(&Head->AfkDptxCtrl);
    DispExtFreeAfkPagesCold(&Head->AfkIboot);
    DispExtFreeAfkPagesCold(&Head->AfkSystem);

    for (i = 0; i < ASI_DCP_RTKIT_BUFFER_COUNT; i++) {
        if (Head->Rtkit.buffers[i].allocation_active &&
            Head->Rtkit.buffers[i].allocation.cpu_address != NULL) {
            DispExtFreeContigPages(
                Head->Rtkit.buffers[i].allocation.cpu_address,
                (uint64_t *)Head->Rtkit.buffers[i].allocation.cookie,
                Head->Rtkit.buffers[i].allocation.page_count);
        }
    }
    if (Head->Rtkit.application.allocation_active &&
        Head->Rtkit.application.allocation.cpu_address != NULL) {
        DispExtFreeContigPages(
            Head->Rtkit.application.allocation.cpu_address,
            (uint64_t *)Head->Rtkit.application.allocation.cookie,
            Head->Rtkit.application.allocation.page_count);
    }

    DispExtUnmapHeadHardware(Head);
    RtlZeroMemory(Head->NativeSurfaces, sizeof(Head->NativeSurfaces));
    Head->ActiveNativeSlot = DISPEXT_NATIVE_SLOT_NONE;
    Head->NativeHeadGen++;
    Head->ZombieIova = 0u;
    Head->ZombieLength = 0u;
    Head->ZombieMappedDcp = FALSE;

    RtlZeroMemory(&Head->Asc, sizeof(Head->Asc));
    RtlZeroMemory(&Head->Rtkit, sizeof(Head->Rtkit));
    RtlZeroMemory(&Head->AfkSystem, sizeof(Head->AfkSystem));
    RtlZeroMemory(&Head->AfkIboot, sizeof(Head->AfkIboot));
    RtlZeroMemory(&Head->AfkDptxCtrl, sizeof(Head->AfkDptxCtrl));
    RtlZeroMemory(&Head->AfkDptx, sizeof(Head->AfkDptx));
    RtlZeroMemory(&Head->AuxAfk, sizeof(Head->AuxAfk));
    Head->AuxAfkCount = 0u;
    Head->SysSeq = 0u;
    RtlZeroMemory(&Head->Iboot, sizeof(Head->Iboot));

    Head->SysRxCount = 0u;
    Head->CtrlRxCount = 0u;
    Head->DptxRxCount = 0u;
    Head->FirstDptxHdr = 0u;
    Head->FirstCtrlHdr = 0u;
    Head->RtkitEndpointsMask = 0u;

    Head->IbootAnnounced = FALSE;
    Head->IbootWireV2 = FALSE;
    Head->IbootChannel = 0u;
    Head->IbootSeq = 0u;
    Head->IbootCmdId = 0u;
    Head->IbootReplyReceived = FALSE;
    Head->IbootReplyRetcode = 0u;
    Head->IbootReplyLen = 0u;

    Head->AfkReady = FALSE;
    Head->InLinkConfigChange = FALSE;
    Head->LinkCfgCalls = 0u;
    Head->DptxAnnounced = FALSE;
    Head->DptxWireV2 = FALSE;
    Head->DptxChannel = 0u;
    Head->DptxSeq = 0u;
    Head->CtrlSeq = 0u;
    Head->DptxCmdId = 0u;
    Head->DptxReplyReceived = FALSE;
    Head->DptxReplyRetcode = 0u;
    Head->DptxReplyLen = 0u;
    RtlZeroMemory(Head->DptxReplyData, sizeof(Head->DptxReplyData));

    /* Keep OOL backing pages (CpuVa/PhysPages) and clear only DART mapping state. */
    Head->IbootTxBuf.Mapped = FALSE;
    Head->IbootTxBuf.Iova = 0u;
    Head->IbootTxBuf.MappedLength = 0u;
    Head->IbootRxBuf.Mapped = FALSE;
    Head->IbootRxBuf.Iova = 0u;
    Head->IbootRxBuf.MappedLength = 0u;
    Head->DptxTxBuf.Mapped = FALSE;
    Head->DptxTxBuf.Iova = 0u;
    Head->DptxTxBuf.MappedLength = 0u;
    Head->DptxRxBuf.Mapped = FALSE;
    Head->DptxRxBuf.Iova = 0u;
    Head->DptxRxBuf.MappedLength = 0u;
    Head->DpavAnnounced = FALSE;
    Head->DpavWireV2 = FALSE;
    Head->DpavChannel = 0u;
    Head->DpavSeq = 0u;
    Head->DpavReplyReceived = FALSE;
    Head->DpavReplyRetcode = 0u;
    Head->DpavReplyLen = 0u;
    Head->DpavTxBuf.Mapped = FALSE;
    Head->DpavTxBuf.Iova = 0u;
    Head->DpavTxBuf.MappedLength = 0u;
    Head->DpavRxBuf.Mapped = FALSE;
    Head->DpavRxBuf.Iova = 0u;
    Head->DpavRxBuf.MappedLength = 0u;
    Head->AvAudioAnnounced = FALSE;
    Head->AvAudioOpen = FALSE;
    Head->AvAudioLinkStarted = FALSE;
    Head->AvAudioClosing = FALSE;
    Head->AvAudioModeCount = 0u;
    Head->AvAudioElementsBytes = 0u;
    Head->AvAudioTxBuf.Mapped = FALSE;
    Head->AvAudioTxBuf.Iova = 0u;
    Head->AvAudioTxBuf.MappedLength = 0u;
    Head->AvAudioRxBuf.Mapped = FALSE;
    Head->AvAudioRxBuf.Iova = 0u;
    Head->AvAudioRxBuf.MappedLength = 0u;

    if (Head->IomfbMappings != NULL) {
        for (i = 0u; i < DISPEXT_IOMFB_MAPPING_CAPACITY; i++) {
            if (Head->IomfbMappings[i].Used && Head->IomfbMappings[i].IsAllocation &&
                Head->IomfbMappings[i].CpuVa != NULL) {
                DispExtFreeContigPages(
                    Head->IomfbMappings[i].CpuVa,
                    Head->IomfbMappings[i].PhysPages,
                    Head->IomfbMappings[i].PageCount);
            }
        }
        RtlZeroMemory(Head->IomfbMappings,
                      (SIZE_T)DISPEXT_IOMFB_MAPPING_CAPACITY * sizeof(DISPEXT_IOMFB_MAPPING));
    }
    if (Head->DcpepShmem.CpuVa != NULL) {
        DispExtFreeContigPages(
            Head->DcpepShmem.CpuVa, Head->DcpepShmem.PhysPages, Head->DcpepShmem.PageCount);
        RtlZeroMemory(&Head->DcpepShmem, sizeof(Head->DcpepShmem));
    }
    RtlZeroMemory(&Head->Dcpep, sizeof(Head->Dcpep));
    RtlZeroMemory(&Head->Iomfb, sizeof(Head->Iomfb));
    Head->DcpepReady = FALSE;
    Head->IomfbClientActive = FALSE;
    Head->IomfbOpen = FALSE;
    Head->IomfbSwapActive = FALSE;
    Head->IomfbBringUpFailed = FALSE;
    Head->IomfbFirstSwapClearDone = FALSE;
    Head->DcpepPumpSpin = FALSE;
    Head->IomfbPendingSwapId = 0u;
    Head->IomfbSwapDoneSeen = FALSE;
    Head->IomfbSwapAbortSeen = FALSE;
    Head->IomfbConsecSwapFailures = 0u;

    for (i = 0; i < DISPEXT_FB_COUNT; i++) {
        Head->FbMapped[i] = FALSE;
        Head->FbIova[i] = 0u;
    }
    Head->State = APPLE_DISPEXT_STATE_INIT;

    if (Ctx->ActiveHead == Head) {
        RtlZeroMemory(Ctx->RawTimingModes, sizeof(Ctx->RawTimingModes));
        Ctx->TimingModeCount = 0u;
        RtlZeroMemory(Ctx->RawColorModes, sizeof(Ctx->RawColorModes));
        Ctx->ColorModeCount = 0u;
        Ctx->EdidLength = 0u;
        Ctx->ActiveTimingIdx = 0u;
        Ctx->ActiveColorIdx = 0u;
        for (i = 0; i < DISPEXT_FB_COUNT; i++) {
            Ctx->FbSupersededUs[i] = 0ULL;
        }
        KeWaitForSingleObject(&Ctx->FbLock, Executive, KernelMode, FALSE, NULL);
        Ctx->ModeGen++;
        Ctx->PendingFb = DISPEXT_FB_NONE;
        Ctx->InFlightFb = DISPEXT_FB_NONE;
        Ctx->FrontFb = 0u;
        KeReleaseMutex(&Ctx->FbLock, FALSE);
        Ctx->Status.State = APPLE_DISPEXT_STATE_INIT;
    }
}

static NTSTATUS DispExtEvtDeviceD0Exit(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PDISPEXT_CONTEXT Ctx = DispExtGetContext(Device);

    /* D3Final is followed by ReleaseHardware, which stops the worker itself. */
    if (TargetState == WdfPowerDeviceD3 && Ctx->WorkerThread != NULL) {
        DispExtStopWorker(Ctx);
        Ctx->ParkedForHibernate =
            (WdfDeviceGetSystemPowerAction(Device) == PowerActionHibernate);
        Ctx->ParkedForSleep = TRUE;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DispExtEvtDeviceD0Entry(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PDISPEXT_CONTEXT Ctx = DispExtGetContext(Device);
    uint32_t h;

    UNREFERENCED_PARAMETER(PreviousState);
    if (!Ctx->ParkedForSleep) {
        return STATUS_SUCCESS;  /* first start: PrepareHardware started the worker */
    }
    KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, NULL);
    for (h = 0u; h < DISPEXT_ADT_MAX_SLOTS; h++) {
        if (Ctx->Heads[h] != NULL && DispExtHeadIsColdResetLocked(Ctx, Ctx->Heads[h])) {
            DispExtResetColdHeadLocked(Ctx, Ctx->Heads[h]);
        }
    }
    Ctx->ParkedForSleep = FALSE;
    Ctx->ParkedForHibernate = FALSE;
    KeReleaseMutex(&Ctx->Lock, FALSE);
    return DispExtStartWorker(Ctx);
}

static NTSTATUS DispExtEvtDevicePrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated)
{
    PDISPEXT_CONTEXT Ctx = DispExtGetContext(Device);
    ULONG ResCount;
    ULONG i;

    UNREFERENCED_PARAMETER(ResourcesRaw);

    Ctx->PnpMemCount = 0u;
    ResCount = (ResourcesTranslated != NULL) ? WdfCmResourceListGetCount(ResourcesTranslated) : 0u;
    for (i = 0; i < ResCount && Ctx->PnpMemCount < ARRAYSIZE(Ctx->PnpMemPa); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (Desc != NULL && Desc->Type == CmResourceTypeMemory && Desc->u.Memory.Length != 0u) {
            Ctx->PnpMemPa[Ctx->PnpMemCount]  = Desc->u.Memory.Start;
            Ctx->PnpMemLen[Ctx->PnpMemCount] = Desc->u.Memory.Length;
            Ctx->PnpMemCount++;
        }
    }

    if (Ctx->DisplayStateHandle == NULL) {
        if (!NT_SUCCESS(PoRegisterPowerSettingCallback(
                WdfDeviceWdmGetDeviceObject(Device),
                &kDispExtGuidConsoleDisplayState,
                DispExtDisplayStateCallback,
                Ctx,
                &Ctx->DisplayStateHandle))) {
            Ctx->DisplayStateHandle = NULL;
        }
    }

    return DispExtStartWorker(Ctx);
}

static VOID DispExtHandlePresentFast(
    _In_ PDISPEXT_CONTEXT Ctx,
    _In_ WDFREQUEST Request,
    _In_ size_t InputBufferLength)
{
    APPLE_DISPEXT_PRESENT_FAST_REQ *InReq = NULL;
    APPLE_DISPEXT_PRESENT_FAST_REQ Req;
    uint64_t SrcPitch64;
    uint64_t SrcTotalBytes;
    const uint8_t *UserSrc;
    NTSTATUS Status;

    if (InterlockedCompareExchange(&Ctx->Stopping, 0, 0) != 0) {
        WdfRequestCompleteWithInformation(Request, STATUS_DEVICE_POWERED_OFF, 0);
        return;
    }
    if (InterlockedCompareExchange(&Ctx->NativeClientActive, 0, 0) != 0) {
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, 0);
        return;
    }
    if (InputBufferLength < sizeof(APPLE_DISPEXT_PRESENT_FAST_REQ)) {
        WdfRequestCompleteWithInformation(Request, STATUS_BUFFER_TOO_SMALL, 0);
        return;
    }
    Status = WdfRequestRetrieveInputBuffer(
        Request, sizeof(APPLE_DISPEXT_PRESENT_FAST_REQ), (PVOID *)&InReq, NULL);
    if (!NT_SUCCESS(Status)) {
        WdfRequestCompleteWithInformation(Request, Status, 0);
        return;
    }
    RtlCopyMemory(&Req, InReq, sizeof(Req));

    if (Req.UserPixels == 0ULL || Req.Width == 0u || Req.Height == 0u ||
        Req.Width > 8192u || Req.Height > 8192u) {
        WdfRequestCompleteWithInformation(Request, STATUS_INVALID_PARAMETER, 0);
        return;
    }
    SrcPitch64 = Req.Pitch ? (uint64_t)Req.Pitch : ((uint64_t)Req.Width * 4ULL);
    if (SrcPitch64 < (uint64_t)Req.Width * 4ULL || SrcPitch64 > 65536ULL) {
        WdfRequestCompleteWithInformation(Request, STATUS_INVALID_PARAMETER, 0);
        return;
    }
    SrcTotalBytes = (uint64_t)(Req.Height - 1u) * SrcPitch64 + (uint64_t)Req.Width * 4ULL;
    if (SrcTotalBytes == 0ULL || SrcTotalBytes > (uint64_t)SIZE_MAX ||
        (uintptr_t)Req.UserPixels > ((uintptr_t)-1) - (uintptr_t)SrcTotalBytes) {
        WdfRequestCompleteWithInformation(Request, STATUS_INVALID_PARAMETER, 0);
        return;
    }

    UserSrc = (const uint8_t *)(uintptr_t)Req.UserPixels;
    if (WdfRequestGetRequestorMode(Request) == UserMode) {
        __try {
            ProbeForRead((PVOID)UserSrc, (SIZE_T)SrcTotalBytes, 1u);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            WdfRequestCompleteWithInformation(Request, GetExceptionCode(), 0);
            return;
        }
    }

    {
        LARGE_INTEGER LockTmo;
        LockTmo.QuadPart = -(5000LL * 10000LL);
        if (KeWaitForSingleObject(&Ctx->PresentLock, Executive, KernelMode, FALSE, &LockTmo) != STATUS_SUCCESS) {
            WdfRequestCompleteWithInformation(Request, STATUS_DEVICE_BUSY, 0);
            return;
        }
    }

    {
        uint32_t WriteFb = DISPEXT_FB_NONE;
        uint32_t Gen = 0u;
        uint32_t ActiveW = 0u, ActiveH = 0u, CopyW = 0u, CopyH = 0u, DstStride = 0u;
        uint32_t ActiveFps = 0u;
        uint64_t NeededDst = 0ULL;
        uint8_t *Dst = NULL;
        APPLE_DISPEXT_RECT CopyBox = { 0u, 0u, 0u, 0u };
        APPLE_DISPEXT_RECT DirectRects[APPLE_DISPEXT_MAX_DIRTY_RECTS];
        uint32_t DirectRectCount = 0u;
        BOOLEAN Direct = FALSE;
        BOOLEAN UseDirectRects = FALSE;
        BOOLEAN DirtyApplied = FALSE;
        uint32_t DirtyGen = 0u;
        BOOLEAN ReusedPending = FALSE;
        uint32_t i;

        KeWaitForSingleObject(&Ctx->FbLock, Executive, KernelMode, FALSE, NULL);
        for (;;) {
            APPLE_DISPEXT_RECT FrameBox = { 0u, 0u, 0u, 0u };
            uint32_t CandFb = DISPEXT_FB_NONE;
            ULONGLONG BestSuperseded = ~0ULL;
            ULONGLONG SupersededUs;
            ULONGLONG FrameUs;
            ULONGLONG NowUs;

            if (InterlockedCompareExchange(&Ctx->Stopping, 0, 0) != 0) {
                KeReleaseMutex(&Ctx->FbLock, FALSE);
                KeReleaseMutex(&Ctx->PresentLock, FALSE);
                WdfRequestCompleteWithInformation(Request, STATUS_DEVICE_POWERED_OFF, 0);
                return;
            }
            if (Ctx->Status.State != APPLE_DISPEXT_STATE_STREAMING || Ctx->ActiveHead == NULL) {
                KeReleaseMutex(&Ctx->FbLock, FALSE);
                KeReleaseMutex(&Ctx->PresentLock, FALSE);
                WdfRequestCompleteWithInformation(Request, STATUS_DEVICE_NOT_READY, 0);
                return;
            }

            {
                PEPROCESS CurProc = PsGetCurrentProcess();
                if (Ctx->LastPresentProcess != CurProc) {
                    Ctx->LastPresentProcess = CurProc;
                    DispExtMarkAllFbFullDirtyLocked(Ctx);
                    Req.Flags |= APPLE_DISPEXT_PRESENT_FAST_FULL;
                }
            }

            Direct = DispExtUsesDirectScanout(Ctx);
            ActiveW = Ctx->Status.ActiveWidth;
            ActiveH = Ctx->Status.ActiveHeight;
            DstStride = Ctx->Status.ActiveStride;
            ActiveFps = Ctx->Status.ActiveFps;
            CopyW = (Req.Width < ActiveW) ? Req.Width : ActiveW;
            CopyH = (Req.Height < ActiveH) ? Req.Height : ActiveH;
            NeededDst = (uint64_t)ActiveH * (uint64_t)DstStride;

            if (ActiveW == 0u || ActiveH == 0u ||
                (uint64_t)ActiveW * 4ULL > (uint64_t)DstStride ||
                NeededDst > (uint64_t)DISPEXT_FB_SIZE) {
                KeReleaseMutex(&Ctx->FbLock, FALSE);
                KeReleaseMutex(&Ctx->PresentLock, FALSE);
                WdfRequestCompleteWithInformation(Request, STATUS_INVALID_BUFFER_SIZE, 0);
                return;
            }

            if (Direct) {
                WriteFb = Ctx->FrontFb;
                if (WriteFb >= DISPEXT_FB_COUNT ||
                    !Ctx->ActiveHead->FbMapped[WriteFb] ||
                    Ctx->Fb[WriteFb].CpuVa == NULL ||
                    NeededDst > (uint64_t)Ctx->Fb[WriteFb].Size) {
                    KeReleaseMutex(&Ctx->FbLock, FALSE);
                    KeReleaseMutex(&Ctx->PresentLock, FALSE);
                    WdfRequestCompleteWithInformation(Request, STATUS_INVALID_BUFFER_SIZE, 0);
                    return;
                }
                Dst = Ctx->Fb[WriteFb].CpuVa;
                UseDirectRects = FALSE;
                DirectRectCount = 0u;
                if (Ctx->FbDirty[WriteFb].Right > Ctx->FbDirty[WriteFb].Left &&
                    Ctx->FbDirty[WriteFb].Bottom > Ctx->FbDirty[WriteFb].Top) {
                    CopyBox = Ctx->FbDirty[WriteFb];
                    if (CopyBox.Right > ActiveW) CopyBox.Right = ActiveW;
                    if (CopyBox.Bottom > ActiveH) CopyBox.Bottom = ActiveH;
                } else if ((Req.Flags & APPLE_DISPEXT_PRESENT_FAST_FULL) != 0u ||
                           Req.DirtyCount == 0u ||
                           Req.DirtyCount > APPLE_DISPEXT_MAX_DIRTY_RECTS ||
                           CopyW < ActiveW || CopyH < ActiveH) {
                    CopyBox.Left = 0u;
                    CopyBox.Top = 0u;
                    CopyBox.Right = ActiveW;
                    CopyBox.Bottom = ActiveH;
                } else {
                    for (i = 0u; i < Req.DirtyCount; i++) {
                        APPLE_DISPEXT_RECT R = Req.Dirty[i];
                        if (R.Left >= ActiveW || R.Top >= ActiveH) continue;
                        if (R.Right > ActiveW) R.Right = ActiveW;
                        if (R.Bottom > ActiveH) R.Bottom = ActiveH;
                        if (R.Right <= R.Left || R.Bottom <= R.Top) continue;
                        R.Left &= ~15u;
                        R.Right = (R.Right + 15u) & ~15u;
                        if (R.Right > ActiveW) R.Right = ActiveW;
                        if (R.Right <= R.Left || R.Bottom <= R.Top) continue;
                        DirectRects[DirectRectCount++] = R;
                    }
                    if (DirectRectCount == 0u) {
                        Ctx->Perf.SkippedFrames++;
                        KeReleaseMutex(&Ctx->FbLock, FALSE);
                        KeReleaseMutex(&Ctx->PresentLock, FALSE);
                        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, 0);
                        return;
                    }
                    UseDirectRects = TRUE;
                }
                Ctx->FbDirty[WriteFb].Left = 0u;
                Ctx->FbDirty[WriteFb].Top = 0u;
                Ctx->FbDirty[WriteFb].Right = 0u;
                Ctx->FbDirty[WriteFb].Bottom = 0u;
                Gen = Ctx->ModeGen;
                KeReleaseMutex(&Ctx->FbLock, FALSE);
                break;
            }

            if (!DirtyApplied || DirtyGen != Ctx->ModeGen) {
                if ((Req.Flags & APPLE_DISPEXT_PRESENT_FAST_FULL) != 0u ||
                    Req.DirtyCount == 0u ||
                    Req.DirtyCount > APPLE_DISPEXT_MAX_DIRTY_RECTS ||
                    CopyW < ActiveW || CopyH < ActiveH ||
                    DirtyApplied) {
                    FrameBox.Left = 0u;
                    FrameBox.Top = 0u;
                    FrameBox.Right = ActiveW;
                    FrameBox.Bottom = ActiveH;
                } else {
                    for (i = 0u; i < Req.DirtyCount; i++) {
                        APPLE_DISPEXT_RECT R = Req.Dirty[i];
                        if (R.Left >= ActiveW || R.Top >= ActiveH) continue;
                        if (R.Right > ActiveW) R.Right = ActiveW;
                        if (R.Bottom > ActiveH) R.Bottom = ActiveH;
                        if (R.Right <= R.Left || R.Bottom <= R.Top) continue;
                        DispExtUnionRect(&FrameBox, &R);
                    }
                }
                for (i = 0u; i < DISPEXT_FB_COUNT; i++) {
                    DispExtUnionRect(&Ctx->FbDirty[i], &FrameBox);
                }
                DirtyApplied = TRUE;
                DirtyGen = Ctx->ModeGen;
            }

            /* Prefer reusing an unswapped PendingFb (in-place coalescing) to keep latency minimal. */
            ReusedPending = FALSE;
            if (Ctx->PendingFb < DISPEXT_FB_COUNT &&
                Ctx->PendingFb != Ctx->FrontFb &&
                Ctx->PendingFb != Ctx->InFlightFb) {
                CandFb = Ctx->PendingFb;
                ReusedPending = TRUE;
            } else {
                for (i = 0u; i < DISPEXT_FB_COUNT; i++) {
                    if (i == Ctx->FrontFb || i == Ctx->InFlightFb) {
                        continue;
                    }
                    if (Ctx->FbSupersededUs[i] == 0ULL) {
                        CandFb = i;
                        BestSuperseded = 0ULL;
                        break;
                    }
                    if (Ctx->FbSupersededUs[i] < BestSuperseded) {
                        BestSuperseded = Ctx->FbSupersededUs[i];
                        CandFb = i;
                    }
                }
            }

            if (CandFb >= DISPEXT_FB_COUNT) {
                CandFb = (Ctx->FrontFb + 1u) % DISPEXT_FB_COUNT;
                if (CandFb == Ctx->InFlightFb) {
                    CandFb = (CandFb + 1u) % DISPEXT_FB_COUNT;
                }
            }

            SupersededUs = Ctx->FbSupersededUs[CandFb];
            FrameUs = (ActiveFps >= 24u && ActiveFps <= 240u)
                          ? (1000000ULL / (ULONGLONG)ActiveFps)
                          : 16667ULL;
            NowUs = DispExtNowUs();
            if (SupersededUs != 0ULL && (NowUs < SupersededUs || (NowUs - SupersededUs) < FrameUs)) {
                ULONGLONG RemUs = (NowUs >= SupersededUs) ? (FrameUs - (NowUs - SupersededUs)) : FrameUs;
                ULONGLONG WaitStartUs = NowUs;
                ULONGLONG WaitEndUs;
                LARGE_INTEGER WaitInt;
                if (RemUs > 10000ULL) RemUs = 10000ULL;
                if (RemUs < 100ULL)   RemUs = 100ULL;
                KeReleaseMutex(&Ctx->FbLock, FALSE);
                WaitInt.QuadPart = -((LONGLONG)RemUs * 10LL);
                if (Ctx->RetireTimer != NULL && KeGetCurrentIrql() == PASSIVE_LEVEL) {
                    KeClearEvent(&Ctx->RetireEvent);
                    if (!ExSetTimer(Ctx->RetireTimer, WaitInt.QuadPart, 0, NULL)) {
                        (VOID)KeWaitForSingleObject(&Ctx->RetireEvent, Executive, KernelMode, FALSE, NULL);
                        (VOID)ExCancelTimer(Ctx->RetireTimer, NULL);
                    } else {
                        (VOID)ExCancelTimer(Ctx->RetireTimer, NULL);
                        KeDelayExecutionThread(KernelMode, FALSE, &WaitInt);
                    }
                } else {
                    KeDelayExecutionThread(KernelMode, FALSE, &WaitInt);
                }
                WaitEndUs = DispExtNowUs();
                KeWaitForSingleObject(&Ctx->FbLock, Executive, KernelMode, FALSE, NULL);
                if (WaitEndUs >= WaitStartUs) {
                    ULONGLONG WaitedUs = WaitEndUs - WaitStartUs;
                    Ctx->Perf.WaitRetireCount++;
                    Ctx->Perf.WaitRetireUsTotal += WaitedUs;
                    Ctx->Perf.LastWaitUs = (WaitedUs > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)WaitedUs;
                }
                continue;
            }

            WriteFb = CandFb;
            Dst = Ctx->Fb[WriteFb].CpuVa;
            if (Dst == NULL || NeededDst > (uint64_t)Ctx->Fb[WriteFb].Size) {
                KeReleaseMutex(&Ctx->FbLock, FALSE);
                KeReleaseMutex(&Ctx->PresentLock, FALSE);
                WdfRequestCompleteWithInformation(Request, STATUS_INVALID_BUFFER_SIZE, 0);
                return;
            }

            CopyBox = Ctx->FbDirty[WriteFb];
            if (CopyBox.Right > ActiveW) CopyBox.Right = ActiveW;
            if (CopyBox.Bottom > ActiveH) CopyBox.Bottom = ActiveH;
            if (CopyBox.Right <= CopyBox.Left || CopyBox.Bottom <= CopyBox.Top) {
                Ctx->Perf.SkippedFrames++;
                KeReleaseMutex(&Ctx->FbLock, FALSE);
                KeReleaseMutex(&Ctx->PresentLock, FALSE);
                WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, 0);
                return;
            }

            if (ReusedPending) {
                Ctx->PendingFb = DISPEXT_FB_NONE;
            }
            Ctx->FbDirty[WriteFb].Left = 0u;
            Ctx->FbDirty[WriteFb].Top = 0u;
            Ctx->FbDirty[WriteFb].Right = 0u;
            Ctx->FbDirty[WriteFb].Bottom = 0u;
            Gen = Ctx->ModeGen;
            KeReleaseMutex(&Ctx->FbLock, FALSE);
            break;
        }

        {
            ULONGLONG T0 = DispExtNowUs();
            ULONGLONG T1;
            uint32_t CopyPixels = 0u;
            size_t SrcPitch = (size_t)SrcPitch64;
            BOOLEAN CopyOk = TRUE;

            if (UseDirectRects) {
                CopyPixels = 0u;
                for (i = 0u; i < DirectRectCount; i++) {
                    CopyPixels += (DirectRects[i].Right - DirectRects[i].Left) *
                                  (DirectRects[i].Bottom - DirectRects[i].Top);
                }
            } else if (CopyW == ActiveW && CopyH == ActiveH) {
                CopyBox.Left &= ~15u;
                CopyBox.Right = (CopyBox.Right + 15u) & ~15u;
                if (CopyBox.Right > ActiveW) CopyBox.Right = ActiveW;
                CopyPixels = (CopyBox.Right - CopyBox.Left) * (CopyBox.Bottom - CopyBox.Top);
            } else {
                CopyPixels = ActiveW * ActiveH;
            }

            __try {
                if (UseDirectRects) {
                    for (i = 0u; i < DirectRectCount; i++) {
                        size_t xOff = (size_t)DirectRects[i].Left * 4u;
                        size_t xBytes = (size_t)(DirectRects[i].Right - DirectRects[i].Left) * 4u;
                        uint32_t y;
                        for (y = DirectRects[i].Top; y < DirectRects[i].Bottom; y++) {
                            RtlCopyMemory(
                                Dst + (size_t)y * DstStride + xOff,
                                UserSrc + (size_t)y * SrcPitch + xOff,
                                xBytes);
                        }
                    }
                } else if (CopyW == ActiveW && CopyH == ActiveH &&
                    CopyBox.Left == 0u && CopyBox.Top == 0u &&
                    CopyBox.Right == ActiveW && CopyBox.Bottom == ActiveH &&
                    SrcPitch == (size_t)DstStride && (size_t)ActiveW * 4u == (size_t)DstStride) {
                    RtlCopyMemory(Dst, UserSrc, (size_t)NeededDst);
                } else if (CopyW == ActiveW && CopyH == ActiveH) {
                    size_t xOff = (size_t)CopyBox.Left * 4u;
                    size_t xBytes = (size_t)(CopyBox.Right - CopyBox.Left) * 4u;
                    uint32_t y;
                    for (y = CopyBox.Top; y < CopyBox.Bottom; y++) {
                        RtlCopyMemory(
                            Dst + (size_t)y * DstStride + xOff,
                            UserSrc + (size_t)y * SrcPitch + xOff,
                            xBytes);
                    }
                } else {
                    size_t RowBytes = (size_t)CopyW * 4u;
                    uint32_t y;
                    for (y = 0u; y < CopyH; y++) {
                        uint8_t *DstRow = Dst + (size_t)y * DstStride;
                        RtlCopyMemory(DstRow, UserSrc + (size_t)y * SrcPitch, RowBytes);
                        if (CopyW < ActiveW) {
                            RtlZeroMemory(DstRow + RowBytes, (size_t)(ActiveW - CopyW) * 4u);
                        }
                    }
                    for (y = CopyH; y < ActiveH; y++) {
                        RtlZeroMemory(Dst + (size_t)y * DstStride, (size_t)ActiveW * 4u);
                    }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                Status = GetExceptionCode();
                CopyOk = FALSE;
            }

            if (CopyOk) {
                DispExtDrainWriteCombine();
            }
            T1 = DispExtNowUs();

            KeWaitForSingleObject(&Ctx->FbLock, Executive, KernelMode, FALSE, NULL);
            if (!CopyOk || Ctx->ModeGen != Gen ||
                Ctx->Status.State != APPLE_DISPEXT_STATE_STREAMING) {
                Ctx->FbDirty[WriteFb].Left = 0u;
                Ctx->FbDirty[WriteFb].Top = 0u;
                Ctx->FbDirty[WriteFb].Right = ActiveW;
                Ctx->FbDirty[WriteFb].Bottom = ActiveH;
                KeReleaseMutex(&Ctx->FbLock, FALSE);
                KeReleaseMutex(&Ctx->PresentLock, FALSE);
                WdfRequestCompleteWithInformation(Request, CopyOk ? STATUS_SUCCESS : Status, 0);
                return;
            }

            if (Direct) {
                InterlockedIncrement((volatile LONG *)&Ctx->Status.SwapCount);
                Ctx->Perf.TotalFrames++;
                Ctx->Perf.FastFrames++;
                Ctx->Perf.SwappedFrames++;
                Ctx->Perf.DirtyPixelsTotal += (uint64_t)CopyPixels;
                Ctx->Perf.CopyUsTotal += (T1 >= T0) ? (T1 - T0) : 0ULL;
                Ctx->Perf.LastCopyUs = (T1 >= T0 && (T1 - T0) <= 0xFFFFFFFFULL) ? (uint32_t)(T1 - T0) : 0u;
                Ctx->Perf.LastSwapUs = 0u;
                Ctx->Perf.LastDirtyPixels = CopyPixels;
                Ctx->Perf.ActiveFps = ActiveFps;
            } else {
                Ctx->PendingFb = WriteFb;
                Ctx->Perf.TotalFrames++;
                Ctx->Perf.FastFrames++;
                Ctx->Perf.DirtyPixelsTotal += (uint64_t)CopyPixels;
                Ctx->Perf.CopyUsTotal += (T1 >= T0) ? (T1 - T0) : 0ULL;
                Ctx->Perf.LastCopyUs = (T1 >= T0 && (T1 - T0) <= 0xFFFFFFFFULL) ? (uint32_t)(T1 - T0) : 0u;
                Ctx->Perf.LastDirtyPixels = CopyPixels;
                Ctx->Perf.ActiveFps = ActiveFps;
                KeSetEvent(&Ctx->SwapWakeEvent, IO_NO_INCREMENT, FALSE);
            }
            KeReleaseMutex(&Ctx->FbLock, FALSE);
        }
    }

    KeReleaseMutex(&Ctx->PresentLock, FALSE);
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, 0);
}

static VOID DispExtEvtIoInCallerContext(
    _In_ WDFDEVICE Device,
    _In_ WDFREQUEST Request)
{
    WDF_REQUEST_PARAMETERS Params;
    NTSTATUS Status;

    WDF_REQUEST_PARAMETERS_INIT(&Params);
    WdfRequestGetParameters(Request, &Params);
    if (Params.Type == WdfRequestTypeDeviceControl &&
        Params.Parameters.DeviceIoControl.IoControlCode == IOCTL_APPLE_DISPEXT_PRESENT_FAST) {
        DispExtHandlePresentFast(
            DispExtGetContext(Device),
            Request,
            Params.Parameters.DeviceIoControl.InputBufferLength);
        return;
    }

    Status = WdfDeviceEnqueueRequest(Device, Request);
    if (!NT_SUCCESS(Status)) {
        WdfRequestComplete(Request, Status);
    }
}

static NTSTATUS DispExtEvtDeviceReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated)
{
    PDISPEXT_CONTEXT Ctx = DispExtGetContext(Device);
    uint32_t h;
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    if (Ctx->DisplayStateHandle != NULL) {
        PoUnregisterPowerSettingCallback(Ctx->DisplayStateHandle);
        Ctx->DisplayStateHandle = NULL;
    }
    if (Ctx->RetireTimer != NULL) {
        (VOID)ExCancelTimer(Ctx->RetireTimer, NULL);
    }
    if (Ctx->PollTimer != NULL) {
        (VOID)ExCancelTimer(Ctx->PollTimer, NULL);
    }
    DispExtStopWorker(Ctx);
    for (h = 0u; h < DISPEXT_ADT_MAX_SLOTS; h++) {
        if (Ctx->Heads[h] != NULL) {
            if (Ctx->Heads[h]->State >= APPLE_DISPEXT_STATE_HPD_HIGH &&
                Ctx->Heads[h]->State != APPLE_DISPEXT_STATE_ERROR) {
                DispExtTeardownLink(Ctx, Ctx->Heads[h]);
            }
            if (Ctx->Heads[h]->State >= APPLE_DISPEXT_STATE_RTKIT_UP &&
                Ctx->Heads[h]->State != APPLE_DISPEXT_STATE_ERROR &&
                Ctx->Heads[h]->CoprocBase != NULL) {
                DispExtQuiesceLiveHead(Ctx->Heads[h]);
            }
            Ctx->Heads[h]->AfkReady = FALSE;
            DispExtUnmapAllNativeSurfacesLocked(Ctx->Heads[h], FALSE);
            DispExtReleaseZombieSurfaceLocked(Ctx->Heads[h]);
            DispExtUnmapHeadHardware(Ctx->Heads[h]);
            Ctx->Heads[h]->State = APPLE_DISPEXT_STATE_INIT;
        }
    }
    if (Ctx->T6000PmgrBase != NULL && Ctx->T6000PmgrSize != 0u) {
        MmUnmapIoSpace(Ctx->T6000PmgrBase, Ctx->T6000PmgrSize);
        Ctx->T6000PmgrBase = NULL;
        Ctx->T6000PmgrSize = 0u;
    }
    Ctx->ActiveHead = NULL;
    Ctx->ParkedForSleep = FALSE;
    Ctx->Status.State = APPLE_DISPEXT_STATE_INIT;
    DispExtNotifyNativeHotplug(Ctx, FALSE);
    return STATUS_SUCCESS;
}

static VOID DispExtEvtDeviceCleanup(_In_ WDFOBJECT DeviceObject)
{
    PDISPEXT_CONTEXT Ctx = DispExtGetContext((WDFDEVICE)DeviceObject);
    uint32_t h;

    if (Ctx == NULL) {
        return;
    }
    if (Ctx->RetireTimer != NULL) {
        (VOID)ExDeleteTimer(Ctx->RetireTimer, TRUE, TRUE, NULL);
        Ctx->RetireTimer = NULL;
    }
    if (Ctx->PollTimer != NULL) {
        (VOID)ExDeleteTimer(Ctx->PollTimer, TRUE, TRUE, NULL);
        Ctx->PollTimer = NULL;
    }
    for (h = 0u; h < DISPEXT_ADT_MAX_SLOTS; h++) {
        if (Ctx->Heads[h] != NULL) {
            if (Ctx->Heads[h]->IomfbMappings != NULL) {
                ExFreePoolWithTag(Ctx->Heads[h]->IomfbMappings, DISPEXT_TAG);
                Ctx->Heads[h]->IomfbMappings = NULL;
            }
            if (Ctx->Heads[h]->IomfbA408InBuf != NULL) {
                ExFreePoolWithTag(Ctx->Heads[h]->IomfbA408InBuf, DISPEXT_TAG);
                Ctx->Heads[h]->IomfbA408InBuf = NULL;
            }
            ExFreePoolWithTag(Ctx->Heads[h], DISPEXT_TAG);
            Ctx->Heads[h] = NULL;
        }
    }
    Ctx->ActiveHead = NULL;
}

static NTSTATUS DispExtEvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_OBJECT_ATTRIBUTES Attr;
    WDF_PNPPOWER_EVENT_CALLBACKS PnpCallbacks;
    WDF_IO_QUEUE_CONFIG QueueConfig;
    WDFDEVICE Device;
    PDISPEXT_CONTEXT Ctx;
    DECLARE_CONST_UNICODE_STRING(NtName, APPLE_DISPEXT_NT_DEVICE_NAME);
    DECLARE_CONST_UNICODE_STRING(DosName, APPLE_DISPEXT_DOS_DEVICE_NAME);
    /* Allow SYSTEM, Administrators, and LOCAL SERVICE (UMDF WUDFHost / AppleDisplayExtIdd). */
    DECLARE_CONST_UNICODE_STRING(Sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;LS)");
    static const GUID kSystemClassGuid = {
        0x4d36e97du, 0xe325u, 0x11ceu, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 }
    };
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(Driver);

    Status = WdfDeviceInitAssignName(DeviceInit, &NtName);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }
    WdfDeviceInitSetDeviceClass(DeviceInit, &kSystemClassGuid);
    WdfDeviceInitSetCharacteristics(DeviceInit, FILE_DEVICE_SECURE_OPEN, TRUE);
    Status = WdfDeviceInitAssignSDDLString(DeviceInit, &Sddl);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&PnpCallbacks);
    PnpCallbacks.EvtDevicePrepareHardware = DispExtEvtDevicePrepareHardware;
    PnpCallbacks.EvtDeviceReleaseHardware = DispExtEvtDeviceReleaseHardware;
    PnpCallbacks.EvtDeviceD0Entry = DispExtEvtDeviceD0Entry;
    PnpCallbacks.EvtDeviceD0Exit = DispExtEvtDeviceD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &PnpCallbacks);
    WdfDeviceInitSetIoInCallerContextCallback(DeviceInit, DispExtEvtIoInCallerContext);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attr, DISPEXT_CONTEXT);
    Attr.EvtCleanupCallback = DispExtEvtDeviceCleanup;
    Status = WdfDeviceCreate(&DeviceInit, &Attr, &Device);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }

    Status = WdfDeviceCreateSymbolicLink(Device, &DosName);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }

    Ctx = DispExtGetContext(Device);
    RtlZeroMemory(Ctx, sizeof(*Ctx));
    Ctx->Device = Device;
    KeInitializeMutex(&Ctx->PresentLock, 0u);
    KeInitializeMutex(&Ctx->Lock, 0u);
    KeInitializeMutex(&Ctx->FbLock, 0u);
    KeInitializeEvent(&Ctx->StopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&Ctx->ReconnectEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&Ctx->DisplayWakeEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Ctx->SwapWakeEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Ctx->RetireEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Ctx->PollEvent, SynchronizationEvent, FALSE);
    KeInitializeSpinLock(&Ctx->NativeCbLock);
    ExInitializeRundownProtection(&Ctx->NativeCbRundown);
    Ctx->RetireTimer = ExAllocateTimer(DispExtRetireTimerCallback, Ctx, EX_TIMER_HIGH_RESOLUTION);
    Ctx->PollTimer = ExAllocateTimer(DispExtPollTimerCallback, Ctx, EX_TIMER_HIGH_RESOLUTION);
    Ctx->PendingFb = DISPEXT_FB_NONE;
    Ctx->InFlightFb = DISPEXT_FB_NONE;
    Ctx->ModeGen = 1u;

    Ctx->PortIndex = 0xFFFFFFFFu;
    Ctx->LastStreamingPort = 0xFFFFFFFFu;
    Ctx->LastTriedPort = 0xFFFFFFFFu;
    Ctx->PrevDpConnMask = 0u;
    Ctx->PendingRisingDpMask = 0u;
    RtlZeroMemory(Ctx->PortBackoffUntilMs, sizeof(Ctx->PortBackoffUntilMs));
    Ctx->UseSetSurface = 1u;
    Ctx->HdrColorIdx = 0xFFFFFFFFu;
    Ctx->Status.Version = 1u;
    Ctx->Status.PortIndex = 0u;
    Ctx->Status.LinkRateMbps = 5400u;
    Ctx->Status.ActiveLanes = 2u;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&QueueConfig, WdfIoQueueDispatchParallel);
    /* Non-power-managed so IddCx / clients never hang D0Exit (bugcheck 0x9F). */
    QueueConfig.PowerManaged = WdfFalse;
    QueueConfig.EvtIoDeviceControl = DispExtEvtIoDeviceControl;
    QueueConfig.EvtIoInternalDeviceControl = DispExtEvtIoInternalDeviceControl;
    Status = WdfIoQueueCreate(Device, &QueueConfig, WDF_NO_OBJECT_ATTRIBUTES, NULL);
    return Status;
}

NTSTATUS DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG Config;
    WDF_DRIVER_CONFIG_INIT(&Config, DispExtEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &Config, WDF_NO_HANDLE);
}
