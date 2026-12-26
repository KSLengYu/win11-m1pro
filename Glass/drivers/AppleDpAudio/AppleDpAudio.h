/* SPDX-License-Identifier: MIT */
#pragma once

#include <ntddk.h>
#include <wdf.h>
#include <acx.h>
#include <intrin.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "AppleAdtCore.h"
#include "AppleDpAudioCore.h"
#include "AppleDpAudioIoctl.h"
#include "../AppleDisplayExt/AppleDisplayExtIoctl.h"
#include "../AppleDart/AppleDartCore.h"
#include "../AppleRtkit/AppleAscCore.h"
#include "../AppleRtkit/AppleRtkitCore.h"
#include "../AppleRtkit/AppleRtkitRuntimeCore.h"

#define DPA_TAG                     'AdPA'
#define DPA_DART_PAGE_SIZE          0x4000u
#define DPA_MAX_L2_TABLES           8u
#define DPA_MAX_ADT_SEGS            16u
#define DPA_MAX_ADT_BLOB            4096u
#define DPA_RING_PERIOD_COUNT       16u
#define DPA_RING_SLOT_BYTES         8192u
#define DPA_RING_TOTAL_BYTES        (DPA_RING_PERIOD_COUNT * DPA_RING_SLOT_BYTES) /* 128 KiB */
#define DPA_RTKIT_POOL_BASE         0x01040000ull
#define DPA_RTKIT_POOL_END          0x01100000ull
#define DPA_SHMEM_IOVA_DEFAULT      0x01000000ull
#define DPA_RING_IOVA_DEFAULT       0x01100000ull

#define DPA_T6000_SIO_PA            UINT64_C(0x39BC00000)
#define DPA_T6000_SIO_SIZE          0x8000u
#define DPA_T6000_SIO_MBOX_PA       UINT64_C(0x39BC08000)
#define DPA_T6000_SIO_MBOX_SIZE     0x4000u
#define DPA_T6000_SIO_DART0_PA      UINT64_C(0x39B004000)
#define DPA_T6000_SIO_DART1_PA      UINT64_C(0x39B008000)
#define DPA_T6000_SIO_DART_SIZE     0x4000u
#define DPA_T6000_PMGR_SIZE         0x1000u

/* Boot step diagnostics */
#define DPA_STEP_INIT               0u
#define DPA_STEP_ADT                1u
#define DPA_STEP_MAP_MMIO           2u
#define DPA_STEP_PMGR               3u
#define DPA_STEP_DART_TABLES        4u
#define DPA_STEP_DART_INSTALL       5u
#define DPA_STEP_RTKIT_BOOT         6u
#define DPA_STEP_EP_SIO_START       7u
#define DPA_STEP_MSG_START          8u
#define DPA_STEP_FWDATA_SETUP       9u
#define DPA_STEP_SHMEM_SETUP        10u
#define DPA_STEP_READY              11u
#define DPA_STEP_DISPEXT_START      20u
#define DPA_STEP_SIO_CONFIGURE      21u
#define DPA_STEP_SIO_STREAMING      22u
#define DPA_STEP_SIO_TERMINATE      23u

#define DPA_MAX_PENDING_NOTIFIES    8u

typedef struct _DPA_PACKET_NOTIFY {
    ACXSTREAM Stream;
    ULONG     Packet;
    ULONGLONG Qpc;
} DPA_PACKET_NOTIFY;

typedef struct _DPA_CONTIG_BUF {
    uint8_t *RawVa;
    size_t   RawSize;
    uint8_t *CpuVa;
    uint64_t PhysAddr; /* 16-KiB aligned */
    size_t   Size;     /* 16-KiB rounded */
    uint64_t Iova;
} DPA_CONTIG_BUF;

typedef struct _DPA_L2_TABLE {
    DPA_CONTIG_BUF Buf;
    uint32_t       L1Index;
    BOOLEAN        Valid;
} DPA_L2_TABLE;

typedef struct _DPA_ADT_SEG_REC {
    uint64_t Phys;
    uint64_t Iova;
    uint64_t Remap;
    uint32_t Size;
    uint32_t Flags;
} DPA_ADT_SEG_REC;

typedef struct _DPA_ADT_CACHE {
    uint32_t        ChipId;
    uint64_t        SioPa;
    uint32_t        SioSize;
    uint64_t        SioMboxPa;
    uint32_t        SioMboxSize;
    uint64_t        Dart0Pa;
    uint64_t        Dart1Pa;
    uint64_t        PmgrPa;
    uint32_t        SegCount;
    DPA_ADT_SEG_REC Segs[DPA_MAX_ADT_SEGS];
    uint8_t         Tunables[DPA_MAX_ADT_BLOB];
    uint32_t        TunablesLen;
    uint8_t         MapRange[DPA_MAX_ADT_BLOB];
    uint32_t        MapRangeLen;
    uint8_t         DmaShim[DPA_MAX_ADT_BLOB];
    uint32_t        DmaShimLen;
    uint8_t         DeviceType[DPA_MAX_ADT_BLOB];
    uint32_t        DeviceTypeLen;
} DPA_ADT_CACHE;

typedef struct _DPA_DEVICE_CONTEXT {
    WDFDEVICE Device;
    WDFSPINLOCK StreamLock;
    KMUTEX SioMutex;
    KEVENT StopEvent;
    KEVENT WakeEvent;
    PEX_TIMER PollTimer;
    PKTHREAD WorkerThread;
    volatile LONG Stopping;

    /* MMIO mappings */
    PUCHAR SioBase;
    SIZE_T SioLen;
    PUCHAR MboxBase;
    SIZE_T MboxLen;
    PUCHAR Dart0Base;
    PUCHAR Dart1Base;
    PUCHAR PmgrBase;

    /* ADT discovery */
    DPA_ADT_CACHE Adt;

    /* DART SID 0 page tables (strictly isolated from AppleMcaAudio SID 2) */
    DPA_CONTIG_BUF L1Table;
    DPA_L2_TABLE   L2Tables[DPA_MAX_L2_TABLES];
    uint32_t       L2Count;
    uint64_t       RtkitPoolCursor;
    uint64_t       RtkitPoolEnd;
    DPA_CONTIG_BUF RtkitBufs[8];
    uint32_t       RtkitBufCount;

    DPA_CONTIG_BUF FwDataBuf;
    DPA_CONTIG_BUF ShmemBuf;
    DPA_CONTIG_BUF RingBuf;
    struct ntasi_sio_fwdata_build FwBuild;

    BOOLEAN  DartInstalled;
    uint32_t DartTcr0Before;
    uint32_t DartTcr0After;
    uint32_t DartTtbr0After;
    uint32_t DartSid2TcrBefore;
    uint32_t DartSid2TcrAfter;
    uint32_t DartStrenonAfter;
    uint32_t DartError[2];

    /* SIO RTKit state */
    struct ntasi_asc_transport Asc;
    struct ntasi_rtkit_runtime Rtkit;
    BOOLEAN  SioBooted;
    uint32_t SioProtocol;
    uint32_t ConfiguredMask[4]; /* 128 channels */
    uint32_t TagAllocated;
    uint8_t  LastTag;
    struct {
        BOOLEAN InUse;
        BOOLEAN Done;
        BOOLEAN Acked;
        BOOLEAN IsIssue;
        uint8_t Channel;
        uint32_t Data;
    } Tags[NTASI_SIO_NTAGS];

    /* DisplayPort monitor state (polled from \Device\AppleDisplayExt) */
    BOOLEAN  MonitorConnected;
    uint32_t AvModeCount;
    uint32_t SlotIndex;
    uint32_t LastConnCookie;
    uint8_t  ActiveChannel;
    uint32_t ActivePmgrOff;

    /* Active playback state */
    volatile LONG StreamActive;
    volatile LONG ToneActive;
    BOOLEAN  Terminating;
    BOOLEAN  IssuePending;
    uint32_t SampleRate;
    uint32_t SampleBits;
    uint32_t Channels;
    uint32_t PeriodFrames;
    uint32_t PeriodBytes;
    uint32_t NInflight;
    uint32_t NextPeriod;
    uint32_t NextDesc;
    uint32_t ToneRemainingPeriods;
    uint32_t TonePhase;
    uint32_t IssuedCount;
    uint32_t ReportCount;
    uint32_t NackCount;
    uint32_t UnderrunCount;
    uint64_t FramesRendered;

    /* Volume / mute */
    int32_t  VolumeHalfDb[2];
    BOOLEAN  Muted;

    /* ACX handles & stream callback context */
    ACXCIRCUIT AcxCircuit;
    ACXJACK    AcxJack;
    PVOID      AcxStreamCtx;
    BOOLEAN    AcxStreamRunning;
    DPA_PACKET_NOTIFY PendingNotifies[DPA_MAX_PENDING_NOTIFIES];
    uint32_t          PendingNotifyCount;

    /* Diagnostics */
    uint32_t LastStep;
    int32_t  LastError;
    uint32_t DiagDetail;
} DPA_DEVICE_CONTEXT, *PDPA_DEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DPA_DEVICE_CONTEXT, DpaGetContext)

/* AppleDpAudioSio.c */
NTSTATUS DpaSioBringUp(_Inout_ PDPA_DEVICE_CONTEXT Ctx);
VOID     DpaSioTearDown(_Inout_ PDPA_DEVICE_CONTEXT Ctx);
VOID     DpaSioFillStatus(_Inout_ PDPA_DEVICE_CONTEXT Ctx, _Out_ APPLE_DPAUDIO_STATUS *Out);
NTSTATUS DpaSioStartStream(_Inout_ PDPA_DEVICE_CONTEXT Ctx, _In_ uint32_t Rate, _In_ uint32_t Bits, _In_ uint32_t Channels);
VOID     DpaSioStopStream(_Inout_ PDPA_DEVICE_CONTEXT Ctx);
NTSTATUS DpaSioRunToneTest(_Inout_ PDPA_DEVICE_CONTEXT Ctx, _In_ const APPLE_DPAUDIO_TONE_REQ *Req, _Out_ APPLE_DPAUDIO_TONE_RESP *Resp);

/* AppleDpAudioAcx.c */
NTSTATUS DpaAcxPrepareDeviceInit(_Inout_ PWDFDEVICE_INIT DeviceInit);
NTSTATUS DpaAcxInitializeDevice(_Inout_ PDPA_DEVICE_CONTEXT Ctx);
NTSTATUS DpaAcxCreateCircuit(_Inout_ PDPA_DEVICE_CONTEXT Ctx);
VOID     DpaAcxPullFramesLocked(_Inout_ PDPA_DEVICE_CONTEXT Ctx, _Out_writes_bytes_(PeriodBytes) uint8_t *Dst, _In_ uint32_t PeriodFrames, _In_ uint32_t PeriodBytes, _In_ uint32_t Bits, _Out_ BOOLEAN *OutUnderrun);
