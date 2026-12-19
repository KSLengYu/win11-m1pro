/* SPDX-License-Identifier: MIT */
#ifndef NTASI_APPLE_ISP_T8152_H
#define NTASI_APPLE_ISP_T8152_H

/*
 * AppleIspT8152 -- Apple M6 (T8152 / J804) FaceTime HD Camera (ISP + IMX958)
 * native Windows 11 ARM64 backend.
 *
 * Implements the proven J804 T8152 RTKit ISP bring-up, streaming, and teardown:
 *   - 16-resource ACPI _CRS contract (ISP, ASC wrapper, iop-vbar, 8x u32
 *     handshake words, post-office mailbox #14, PMGR2 PSD 34..37, Gen3
 *     dart-isp0..2, DAPF, capture WDT, secure CIL LED GPIO, RT/BULK PIODMA,
 *     DescriptorFetch, and RO Aura ISP handoff page)
 *   - Owned-streams Gen3 DART (0x0DC3 = SID 0 + remaps {1,6,7,8,10,11}->0,
 *     2-level walk TCR=1, 36-bit index, vm-base 0x100_0000_0000) with Aura
 *     EL2 HVC TLBI (mode 0 whole-SID 0 on attach/unmap, mode 1 exact-range
 *     on every new mapping)
 *   - 9 DAPF slices mapped 1:1 cacheable at 0x100_0000_0000 | pa
 *   - PMGR2 PSD 34..37 sequencing (with 36/37/35 cycle + DAPF re-verify)
 *   - Polled RTKit v12 over post-office mailbox #14 (split 64-bit low-then-high,
 *     early crashlog EP 1 -> data_phys+off, syslog EP 2, IOP/AP PWR ON, app EPs
 *     0x20..0x26)
 *   - H16 bootargs (shared_base=0x2200000, shared_size=0x3DE00000, platform_id=0x78)
 *     and 0x28-byte RTKit IPC wire format (IO & BUF_H2T entries behind payload)
 *   - Native Exclave RT/BULK PIODMA + DescriptorFetch/STT setup (piostate=4)
 *   - 3-fuse LPDP HS receiver calibration, raw IMX958 setfile (no H17 fixup),
 *     config 7 (3040x2880) with 16:9 / 4:3 crops, CIL privacy LED, 4 ms WDT
 *     kicking, and safe teardown with __DATA snapshot restoration.
 */

#include <ntddk.h>
#include <stdint.h>

#include "AppleIspIpcCore.h"

struct _NTASI_ISP_DEVICE;
struct ntasi_isp_frame_geometry;

/* ----------------------------------------------------- Locked ABI Contract */

#define NTASI_ISP_T8152_ISP_PA            0x32C000000ULL
#define NTASI_ISP_T8152_RES_COUNT         16u

#define NTASI_ISP_T8152_RES_ISP           0u  /* 0x32C000000 (0x8000)  */
#define NTASI_ISP_T8152_RES_ASC           1u  /* 0x32D600000 (0x74000) */
#define NTASI_ISP_T8152_RES_VBAR          2u  /* 0x32D050000 (0x4000)  */
#define NTASI_ISP_T8152_RES_HS            3u  /* 0x32E9A1000 (0x20)    */
#define NTASI_ISP_T8152_RES_MBOX          4u  /* 0x316020E00 (0x80)    */
#define NTASI_ISP_T8152_RES_PSD           5u  /* 0x303A12200 (0x400)   */
#define NTASI_ISP_T8152_RES_DART0         6u  /* 0x32E940000 (0xC000)  */
#define NTASI_ISP_T8152_RES_DART1         7u  /* 0x32E960000 (0xC000)  */
#define NTASI_ISP_T8152_RES_DART2         8u  /* 0x32E980000 (0xC000)  */
#define NTASI_ISP_T8152_RES_DAPF          9u  /* 0x32E950000 (0x4000)  */
#define NTASI_ISP_T8152_RES_WDT           10u /* 0x36FB10000 (0x8000)  */
#define NTASI_ISP_T8152_RES_CIL           11u /* 0x35A000340 (0x4)     */
#define NTASI_ISP_T8152_RES_PIO_RT        12u /* 0x36E92C000 (0x4000)  */
#define NTASI_ISP_T8152_RES_PIO_BULK      13u /* 0x36E92A000 (0x4000)  */
#define NTASI_ISP_T8152_RES_DESC_FETCH    14u /* 0x36D804000 (0x4000)  */
#define NTASI_ISP_T8152_RES_HANDOFF       15u /* 0xF7000C000 (0x4000)  */

#define J804_ISP_HANDOFF_MAGIC            0x5349384AU /* "J8IS" */
#define J804_ISP_HANDOFF_VERSION          1U
#define J804_ISP_HANDOFF_MAX_DAPF         12u

struct j804_isp_dapf_win {
    uint64_t start;
    uint64_t end;
    uint32_t r20;
    uint32_t pad;
};

struct j804_isp_handoff {
    uint32_t magic;
    uint32_t version;
    uint32_t flags;           /* bit0 = pmp_running, bit1 = data_mapped */
    uint32_t platform_id;     /* 0x78 */
    uint64_t text_phys;
    uint64_t text_iova;       /* 0x10000000000 */
    uint64_t text_size;
    uint64_t data_phys;
    uint64_t data_iova;       /* 0x10000BCC000 */
    uint64_t data_size;
    uint32_t lpdprx_fuses[3]; /* fuse76, fuse532, fuse549 */
    uint32_t dapf_count;      /* 9 */
    struct j804_isp_dapf_win dapf[J804_ISP_HANDOFF_MAX_DAPF];
};

C_ASSERT(sizeof(struct j804_isp_dapf_win) == 0x18u);
C_ASSERT(sizeof(struct j804_isp_handoff) == 0x170u);

/* Gen3 DART TLBI HVC */
#define NTASI_ISP_T8152_HVC_TLBI_CALL     0x495350544C420001ULL
#define NTASI_ISP_T8152_HVC_TLBI_OK       0x495350544C424F4BULL

/* Geometry & limits */
#define NTASI_ISP_T8152_DVA_MASK          0xFFFFFFFFFULL /* 36-bit walk */
#define NTASI_ISP_T8152_VM_BASE_DEFAULT   0x10000000000ULL
#define NTASI_ISP_T8152_HEAP_TOP_OFF      0x2400000ULL
#define NTASI_ISP_T8152_SHARED_BASE       0x2200000ULL
#define NTASI_ISP_T8152_SHARED_SIZE       0x3DE00000ULL
#define NTASI_ISP_T8152_SHARED_END        0x40000000ULL
#define NTASI_ISP_T8152_SM_TOTAL_MAX      0x20000000ULL
#define NTASI_ISP_T8152_SM_SINGLE_MAX     0x4000000ULL
#define NTASI_ISP_T8152_SM_INDEX0         0xDu
#define NTASI_ISP_T8152_PLATFORM_ID       0x78u
#define NTASI_ISP_T8152_LOGBUF_SIZE       0x120000u
#define NTASI_ISP_T8152_LOGBUF_ENTSIZE    0x90u
#define NTASI_ISP_T8152_DATA_SURF_SIZE    0x80000u
#define NTASI_ISP_T8152_SENSOR_IMX958     0x958u
#define NTASI_ISP_T8152_CONFIG_INDEX      7u

#define NTASI_ISP_T8152_L2_MAX            128u
#define NTASI_ISP_T8152_SHARED_MAX        256u
#define NTASI_ISP_T8152_FWLOG_MAX         32768u
#define NTASI_ISP_T8152_MAX_CHUNKS        4096u
#define NTASI_ISP_T8152_CAPMETA_BUFFERS   8u
#define NTASI_ISP_T8152_NUM_APP_EPS       7u

typedef struct _APPLE_ISP_T8152_L2 {
    PVOID Allocation;
    volatile ULONGLONG *Table;
    ULONG L1Index;
} APPLE_ISP_T8152_L2;

typedef struct _APPLE_ISP_T8152_CHUNK_LIST {
    ULONG Count;
    PVOID *Alloc;
    SIZE_T *AllocSize;
} APPLE_ISP_T8152_CHUNK_LIST;

typedef struct _APPLE_ISP_T8152_SURFACE {
    PVOID Virtual;
    PVOID Allocation;
    SIZE_T AllocationSize;
    PHYSICAL_ADDRESS Physical;
    ULONGLONG Iova;
    ULONGLONG Size;
    BOOLEAN Mapped;
} APPLE_ISP_T8152_SURFACE;

typedef struct _APPLE_ISP_T8152_CHAN {
    CHAR Name[65];
    ULONG Type;
    ULONG Src;
    ULONG Num;
    UCHAR Ep;
    ULONGLONG Iova;
    ULONGLONG Size;
    PUCHAR Virt;
    BOOLEAN Valid;
} APPLE_ISP_T8152_CHAN;

typedef struct _APPLE_ISP_T8152_STATE {
    /* 16 mapped _CRS windows */
    PUCHAR Mapped[NTASI_ISP_T8152_RES_COUNT];
    SIZE_T MappedLen[NTASI_ISP_T8152_RES_COUNT];
    BOOLEAN ResourcesMapped;

    /* Convenience aliases into Mapped[] */
    PUCHAR Isp;
    PUCHAR Asc;
    PUCHAR Vbar;
    PUCHAR Hs;
    PUCHAR Mbox;
    PUCHAR Psd;
    PUCHAR Dart[3];
    PUCHAR Dapf;
    PUCHAR Wdt;
    PUCHAR Cil;
    PUCHAR PioRt;
    PUCHAR PioBulk;
    PUCHAR DescFetch;
    const struct j804_isp_handoff *HandoffMap;

    /* Validated local copy of Aura handoff */
    struct j804_isp_handoff Handoff;
    BOOLEAN HandoffValid;
    ULONGLONG VmBase;
    ULONGLONG HeapTopOff;
    ULONGLONG SharedLimit;

    /* Power & lifecycle flags */
    BOOLEAN Psd34On;
    BOOLEAN PsdAuxOn;
    BOOLEAN DartActive;
    BOOLEAN DapfWritten;
    BOOLEAN RunBitSet;
    BOOLEAN RtkBooted;
    BOOLEAN Crashed;
    BOOLEAN ChannelsReady;
    BOOLEAN CmdReady;
    BOOLEAN StartAnswered;
    BOOLEAN TuningAnswered;
    BOOLEAN Stuck;
    ULONG StartCount;

    /* Gen3 DART 2-level page tables & saved owned-stream TCRs */
    PVOID L1Alloc;
    volatile ULONGLONG *L1;
    ULONGLONG L1Phys;
    APPLE_ISP_T8152_L2 L2[NTASI_ISP_T8152_L2_MAX];
    ULONG L2Count;
    ULONG OwnedTcrFound[3][16];
    BOOLEAN OwnedTcrSaved;
    BOOLEAN TlbiUsesVmBase;

    /* Pristine __DATA snapshot + heap tail */
    PUCHAR FwDataMap;
    SIZE_T FwDataMapSize;
    PUCHAR PristineData;
    SIZE_T PristineDataSize;
    PVOID MainTailAlloc;
    PVOID MainTailVirt;
    PHYSICAL_ADDRESS MainTailPhys;
    ULONGLONG MainTailIova;
    ULONGLONG MainTailSize;

    /* RTKit v12 state */
    ULONG RtkEpBitmap[8];
    ULONG IopPwrState;
    ULONG ApPwrState;
    BOOLEAN CrashlogSet;
    APPLE_ISP_T8152_SURFACE SyslogSurface;
    APPLE_ISP_T8152_SURFACE LogbufSurface;

    /* Handshake words & channels */
    ULONG HsWords[8];
    APPLE_ISP_T8152_CHAN Chan[NTASI_ISP_CHAN_ROLE_COUNT];
    UCHAR EpToRole[NTASI_ISP_T8152_NUM_APP_EPS];
    BOOLEAN FirstAppMsgSeen;
    ULONG SmIndex;
    ULONGLONG SmTotal;

    /* Outstanding synchronous TX (IO or BUF_H2T) */
    BOOLEAN TxPending;
    BOOLEAN TxDone;
    UCHAR TxEp;
    ULONGLONG TxAddr;

    /* Adopted metadata sizes from CH_INFO_GET */
    ULONG MetaSize;
    ULONG MetaStride;
    ULONG CapMetaSize;
    ULONG CapMetaStride;

    /* Shared/special surfaces tracked by type */
    PVOID LogVirt;
    ULONGLONG LogIova;
    ULONGLONG LogSize;
    PVOID BtVirt;
    ULONGLONG BtIova;
    ULONGLONG BtSize;

    /* Native Exclave PIODMA + DescriptorFetch save/restore (piostate=4) */
    ULONG PioSaved[2][8];
    UCHAR PioWritten[2];
    ULONG PioFetchSaved;
    BOOLEAN PioFetchWritten;
    ULONG PioSttSaved[2];
    UCHAR PioSttWritten;
    BOOLEAN PioChanged;
    BOOLEAN PioUsed;
    BOOLEAN PioStopOk;
    BOOLEAN PioReturnOk;

    /* Secure CIL privacy LED state */
    ULONG CilSaved;
    BOOLEAN CilOwned;
    BOOLEAN CilTouched;
    volatile LONG CilAsserted;
    BOOLEAN CilStartAttempted;
    BOOLEAN CilStopAnswered;
    BOOLEAN CilReturnAnswered;

    /* Chunk lists for large (>1 MiB) non-contiguous DMA surfaces */
    APPLE_ISP_T8152_CHUNK_LIST ExtraChunks;
    APPLE_ISP_T8152_CHUNK_LIST SharedChunks[NTASI_ISP_T8152_SHARED_MAX];
    BOOLEAN SharedFreed[NTASI_ISP_T8152_SHARED_MAX];

    /* Diagnostic rolling log readable via NTASI_ISP_PROPERTY_FWLOG */
    CHAR FwLog[NTASI_ISP_T8152_FWLOG_MAX];
    ULONG FwLogLen;
    ULONG LastCispOpcode;
} APPLE_ISP_T8152_STATE;

_IRQL_requires_max_(PASSIVE_LEVEL)
BOOLEAN AppleIspT8152Detect(_In_opt_ PCM_RESOURCE_LIST Translated);

_IRQL_requires_max_(PASSIVE_LEVEL)
NTSTATUS AppleIspT8152MapResources(_Inout_ struct _NTASI_ISP_DEVICE *Device,
                                   _In_opt_ PCM_RESOURCE_LIST Translated);

_IRQL_requires_max_(PASSIVE_LEVEL)
VOID AppleIspT8152UnmapResources(_Inout_ struct _NTASI_ISP_DEVICE *Device);

_IRQL_requires_max_(PASSIVE_LEVEL)
NTSTATUS AppleIspT8152Bring(_Inout_ struct _NTASI_ISP_DEVICE *Device);

_IRQL_requires_max_(PASSIVE_LEVEL)
VOID AppleIspT8152Teardown(_Inout_ struct _NTASI_ISP_DEVICE *Device);

_IRQL_requires_max_(PASSIVE_LEVEL)
NTSTATUS AppleIspT8152ConfigureCapture(_Inout_ struct _NTASI_ISP_DEVICE *Device,
                                       _In_ ULONG ModeIndex);

_IRQL_requires_max_(PASSIVE_LEVEL)
NTSTATUS AppleIspT8152StreamAllocate(_Inout_ struct _NTASI_ISP_DEVICE *Device,
                                     _In_ const struct ntasi_isp_frame_geometry *Geometry);

_IRQL_requires_max_(PASSIVE_LEVEL)
VOID AppleIspT8152StreamRelease(_Inout_ struct _NTASI_ISP_DEVICE *Device);

_IRQL_requires_max_(PASSIVE_LEVEL)
NTSTATUS AppleIspT8152StreamSubmit(_Inout_ struct _NTASI_ISP_DEVICE *Device,
                                   _In_ BOOLEAN PreStart);

_IRQL_requires_max_(PASSIVE_LEVEL)
NTSTATUS AppleIspT8152StreamStart(_Inout_ struct _NTASI_ISP_DEVICE *Device);

_IRQL_requires_max_(PASSIVE_LEVEL)
VOID AppleIspT8152StreamHalt(_Inout_ struct _NTASI_ISP_DEVICE *Device);

_IRQL_requires_max_(PASSIVE_LEVEL)
NTSTATUS AppleIspT8152CommandSend(_Inout_ struct _NTASI_ISP_DEVICE *Device,
                                  _In_ ULONG InSize,
                                  _In_ ULONG OutSize);

_IRQL_requires_max_(PASSIVE_LEVEL)
VOID AppleIspT8152ServiceChannels(_Inout_ struct _NTASI_ISP_DEVICE *Device);

/* Safe at DISPATCH_LEVEL (called from 4 ms PollDpc and CH_START). */
VOID AppleIspT8152WdtKick(_Inout_ struct _NTASI_ISP_DEVICE *Device);

/* Diagnostic helper for appending a short tag + hex value to FwLog. */
VOID AppleIspT8152LogTagHex(_Inout_ struct _NTASI_ISP_DEVICE *Device,
                            _In_z_ const CHAR *Tag,
                            _In_ ULONGLONG Val);

#endif /* NTASI_APPLE_ISP_T8152_H */
