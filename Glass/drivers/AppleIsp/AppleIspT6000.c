/* SPDX-License-Identifier: MIT */
/*
 * AppleIspT6000.c -- Apple M1 Pro (T6000 / J316s) ISP11 + Sony IMX558 backend.
 *
 * Register layouts, PMGR power sequence (pmgr_east 0x28e580000), 2-level
 * dart,t6000 + T8020 DAPF setup, legacy 0x180-byte 3-stage boot handshake,
 * MBOX_IRQ_ENABLE at +0x04, and non-SCL1 legacy CISP command sequence follow
 * Linux drivers/media/platform/apple/isp/ (apple_isp_hw_t6000) and
 * arch/arm64/boot/dts/apple/{t600x-die0,t600x-dieX,t600x-pmgr,isp-imx558}.dtsi.
 */

#include "AppleIsp.h"

static VOID AppleIspT6000UnmapResources(_Inout_ PNTASI_ISP_DEVICE Device);
static VOID AppleIspT6000Teardown(_Inout_ PNTASI_ISP_DEVICE Device);

/* ----------------------------------------------------- Hardware Constants */

#define NTASI_ISP_T6000_COPROC_PA         0x384000000ULL
#define NTASI_ISP_T6000_COPROC_LEN        0x02000000u
#define NTASI_ISP_T6000_ASC_VERSION_OFF   0x01800000u
#define NTASI_ISP_T6000_VER_EXPECTED      0x000b3091u

#define NTASI_ISP_T6000_MBOX_PAGE_PA      0x386104000ULL
#define NTASI_ISP_T6000_MBOX_PAGE_LEN     0x1000u
#define NTASI_ISP_T6000_GPIO_OFF          0x170u
#define NTASI_ISP_T6000_MBOX2_OFF         0x3f0u

#define NTASI_ISP_T6000_DART0_PA          0x3860e8000ULL
#define NTASI_ISP_T6000_DART1_PA          0x3860f4000ULL
#define NTASI_ISP_T6000_DART2_PA          0x3860fc000ULL
#define NTASI_ISP_T6000_DART_LEN          0x4000u
#define NTASI_ISP_T6000_DAPF_PA           0x3860ec000ULL
#define NTASI_ISP_T6000_DAPF_LEN          0x4000u

#define NTASI_ISP_T6000_PMGR_EAST_PA      0x28e580000ULL
#define NTASI_ISP_T6000_PMGR_EAST_LEN     0x5000u
#define NTASI_ISP_T6000_PMU_BASE          0x28e584000ULL

#define NTASI_ISP_T6000_DSID_CLR_BASE0    0x200014000ULL
#define NTASI_ISP_T6000_DSID_CLR_RANGE0   0x1000u
#define NTASI_ISP_T6000_CLOCK_SCRATCH     0x28e3d0868ULL
#define NTASI_ISP_T6000_BANDWIDTH_SCRATCH 0x28e3d0980ULL
#define NTASI_ISP_T6000_PMP_SCRATCH_SIZE  8u

#define NTASI_ISP_T6000_IOVA_BASE         0ULL
#define NTASI_ISP_T6000_IOVA_LIMIT        0x100000000ULL /* 32-bit IOVA space */
#define NTASI_ISP_T6000_DART_VM_SIZE      0x0a0000000ULL
#define NTASI_ISP_T6000_DEFAULT_HEAP_TOP  0x000f00000ULL
#define NTASI_ISP_T6000_SHARED_CEILING    0x010000000ULL
#define NTASI_ISP_T6000_META_SIZE         0x4640u /* ISP_META_SIZE_T8103 */
#define NTASI_ISP_T6000_META_STRIDE       0x8000u
#define NTASI_ISP_T6000_BOOTARGS_SIZE     0x180u
#define NTASI_ISP_T6000_SETFILE_MAGIC_BE  0x19210106u

/* Optional IMX558 ISP calibration setfile from the user's own macOS install */
static const PCWSTR g_T6000Imx558SetfilePaths[3] = {
    L"\\SystemRoot\\System32\\drivers\\aurora-firmware\\apple\\isp_1921_01XX.dat",
    L"\\SystemRoot\\System32\\drivers\\apple\\isp_1921_01XX.dat",
    L"\\SystemRoot\\System32\\drivers\\apple-isp-imx558-setfile.bin",
};

/* PMGR offsets within pmgr_east (0x28e580000) */
#define T6000_PS_ISPSENS0          0x128u
#define T6000_PS_AFNC2_LW1         0x160u
#define T6000_PS_ISP_SYS           0x3a8u

/* 9 ISP11 sub-domains in exact DT order (t600x-die0.dtsi:842-846) */
static const ULONG g_T6000SubDomains[] = {
    0x4000u, /* ps_isp_set0 */
    0x4010u, /* ps_isp_set1 */
    0x4008u, /* ps_isp_fe   */
    0x4028u, /* ps_isp_set3 */
    0x4020u, /* ps_isp_set4 */
    0x4030u, /* ps_isp_set5 */
    0x4018u, /* ps_isp_set6 */
    0x4038u, /* ps_isp_set7 */
    0x4040u, /* ps_isp_set8 */
};

/* Legacy ISP11 coprocessor registers within 0x384000000 */
#define T6000_COPROC_FABRIC_0      0x0000738u
#define T6000_COPROC_FABRIC_1      0x0000798u
#define T6000_COPROC_FABRIC_2      0x00007f8u
#define T6000_COPROC_FABRIC_3      0x0000858u
#define T6000_COPROC_DRAIN_0       0x0000818u
#define T6000_COPROC_DRAIN_1       0x000081cu
#define T6000_COPROC_EDPRCR        0x1010310u
#define T6000_COPROC_CONTROL       0x1400044u
#define T6000_COPROC_STATUS        0x1400048u
#define T6000_COPROC_IRQ_MASK_0    0x1400a00u
#define T6000_COPROC_IRQ_MASK_1    0x1400a04u
#define T6000_COPROC_IRQ_MASK_2    0x1400a08u
#define T6000_COPROC_IRQ_MASK_3    0x1400a0cu
#define T6000_COPROC_IRQ_MASK_4    0x1400a10u
#define T6000_COPROC_IRQ_MASK_5    0x1400a14u
#define T6000_COPROC_START         0x10u
#define T6000_COPROC_IN_WFI        0x3u

/* Mbox / GPIO / Mbox2 registers inside 0x386104000 */
#define T6000_MBOX_IRQ_INT         0x00u
#define T6000_MBOX_IRQ_ENABLE      0x04u /* ISP_MBOX_IRQ_ENABLE (NOT 0x08!) */
#define T6000_GPIO_CLOCK_EN        0x20u
#define T6000_MBOX2_DOORBELL       0x00u
#define T6000_MBOX2_ACK            0x0cu

/* 2-level T6000 DART registers (dart,t6000; matches AppleAne H13) */
#define T6000_DART_STREAM_CMD      0x020u
#define T6000_DART_CMD_BUSY        (1u << 2)
#define T6000_DART_CMD_INVALIDATE  (1u << 20)
#define T6000_DART_STREAM_SELECT   0x034u
#define T6000_DART_ERROR           0x040u
#define T6000_DART_ERROR_FLAG      (1u << 31)
#define T6000_DART_ERROR_ADDR_LO   0x050u
#define T6000_DART_ERROR_ADDR_HI   0x054u
#define T6000_DART_CONFIG          0x060u
#define T6000_DART_CONFIG_LOCK     (1u << 15)
#define T6000_DART_ENABLED_STREAMS 0x0fcu
#define T6000_DART_TCR0            0x100u
#define T6000_DART_TCR_TRANSLATE   (1u << 7)
#define T6000_DART_TTBR0           0x200u
#define T6000_DART_TTBR1           0x204u
#define T6000_DART_TTBR2           0x208u
#define T6000_DART_TTBR3           0x20cu
#define T6000_DART_TTBR_VALID      (1u << 31)

/* T8020/T6000 DAPF slice layout (aura/src/dapf.c:100-105; NO +0x20 write!) */
#define T6000_DAPF_STRIDE          0x40u
#define T6000_DAPF_CTRL0           0x00u
#define T6000_DAPF_CTRL1           0x04u
#define T6000_DAPF_START           0x08u
#define T6000_DAPF_END             0x10u

/* ----------------------------------------------------- Helpers */

static BOOLEAN T6000SetfileIsImx558(_In_reads_bytes_(Len) const uint8_t *Buf,
                                    _In_ ULONG Len)
{
    if (!Buf || Len < NTASI_ISP_SETFILE_MIN_SIZE)
        return FALSE;
    ULONG beMagic = ((ULONG)Buf[0] << 24) |
                    ((ULONG)Buf[1] << 16) |
                    ((ULONG)Buf[2] << 8) |
                    (ULONG)Buf[3];
    return (beMagic == NTASI_ISP_T6000_SETFILE_MAGIC_BE) ? TRUE : FALSE;
}

static ULONGLONG T6000ComputeHeapTop(_In_ const APPLE_ADT_INFO *Adt)
{
    ULONGLONG heapTop = NTASI_ISP_T6000_DEFAULT_HEAP_TOP;
    if (Adt && Adt->IspFound) {
        ULONGLONG dataIova = Adt->IspData.Iova & 0xffffffffULL;
        ULONGLONG dataTop = AppleIspAlignUp(dataIova + Adt->IspData.Size,
                                            NTASI_ISP_DART_PAGE_SIZE);
        ULONGLONG alignedTop = AppleIspAlignUp(dataTop, 0x00100000ULL);
        if (alignedTop > heapTop)
            heapTop = alignedTop;
    }
    return heapTop;
}

static ULONGLONG T6000ProbeChipIdFromAdt(VOID)
{
    PHYSICAL_ADDRESS adtPa;
    adtPa.QuadPart = (LONGLONG)APPLE_ADT_AURA_EL2_PA;
    /* ARM64: map EL2 ADT cacheable (PAGE_READONLY) to avoid alignment faults. */
    PUCHAR adtMap = (PUCHAR)MmMapIoSpaceEx(adtPa, APPLE_ADT_PROBE_BYTES, PAGE_READONLY);
    if (adtMap == NULL)
        return 0ULL;
    uint32_t chipId = AppleAdtDetectChipId(adtMap, APPLE_ADT_PROBE_BYTES);
    MmUnmapIoSpace(adtMap, APPLE_ADT_PROBE_BYTES);
    return (ULONGLONG)chipId;
}

/* ----------------------------------------------------- Detection & Mapping */

static BOOLEAN AppleIspT6000Detect(_In_opt_ PCM_RESOURCE_LIST Translated)
{
    if (Translated != NULL && Translated->Count > 0u) {
        PCM_PARTIAL_RESOURCE_LIST partial = &Translated->List[0].PartialResourceList;
        ULONG memCount = 0u;
        for (ULONG i = 0u; i < partial->Count; ++i) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &partial->PartialDescriptors[i];
            if (d->Type == CmResourceTypeMemory || d->Type == CmResourceTypeMemoryLarge) {
                if (memCount == 0u) {
                    return ((ULONGLONG)d->u.Memory.Start.QuadPart == NTASI_ISP_T6000_COPROC_PA)
                               ? TRUE
                               : FALSE;
                }
                memCount++;
            }
        }
        if (memCount > 0u)
            return FALSE;
    }

    return (T6000ProbeChipIdFromAdt() == 0x6000ULL) ? TRUE : FALSE;
}

static NTSTATUS AppleIspT6000MapResources(_Inout_ PNTASI_ISP_DEVICE Device,
                                          _In_opt_ PCM_RESOURCE_LIST Translated)
{
    APPLE_ISP_DIRECT_STATE *s = &Device->Direct;
    APPLE_ADT_ISP_T6000_TOPOLOGY topo;
    PHYSICAL_ADDRESS adtPa;
    ULONGLONG coprocPa = NTASI_ISP_T6000_COPROC_PA;
    ULONGLONG coprocLen = NTASI_ISP_T6000_COPROC_LEN;
    ULONGLONG dartPa[3] = {
        NTASI_ISP_T6000_DART0_PA,
        NTASI_ISP_T6000_DART1_PA,
        NTASI_ISP_T6000_DART2_PA,
    };
    ULONGLONG dartLen[3] = {
        NTASI_ISP_T6000_DART_LEN,
        NTASI_ISP_T6000_DART_LEN,
        NTASI_ISP_T6000_DART_LEN,
    };
    ULONGLONG dapfPa = NTASI_ISP_T6000_DAPF_PA;
    ULONGLONG dapfLen = NTASI_ISP_T6000_DAPF_LEN;

    if (Translated != NULL && Translated->Count > 0u) {
        PCM_PARTIAL_RESOURCE_LIST partial = &Translated->List[0].PartialResourceList;
        for (ULONG i = 0u; i < partial->Count; ++i) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &partial->PartialDescriptors[i];
            if (d->Type == CmResourceTypeInterrupt && Device->Gsiv == 0u) {
                Device->Gsiv = d->u.Interrupt.Vector;
                Device->InterruptLevel = (KIRQL)d->u.Interrupt.Level;
                Device->InterruptAffinity = d->u.Interrupt.Affinity;
                Device->InterruptLatched = (d->Flags & CM_RESOURCE_INTERRUPT_LATCHED) != 0;
                Device->Telemetry.Gsiv = Device->Gsiv;
            }
        }
    }

    RtlZeroMemory(&topo, sizeof(topo));
    adtPa.QuadPart = (LONGLONG)APPLE_ADT_AURA_EL2_PA;
    PUCHAR adtMap = (PUCHAR)MmMapIoSpaceEx(adtPa, APPLE_ADT_MAP_BYTES_LARGE, PAGE_READONLY);
    if (adtMap != NULL) {
        (VOID)AppleAdtQueryIspT6000(adtMap, APPLE_ADT_MAP_BYTES_LARGE, &topo);
        MmUnmapIoSpace(adtMap, APPLE_ADT_MAP_BYTES_LARGE);
    }

    if (topo.CoprocValid && topo.CoprocPa != 0ULL && topo.CoprocSize >= NTASI_ISP_T6000_COPROC_LEN) {
        coprocPa = topo.CoprocPa;
        coprocLen = topo.CoprocSize;
    }
    if (topo.DartCount == 3u) {
        for (ULONG d = 0u; d < 3u; ++d) {
            if (topo.DartPa[d] != 0ULL && topo.DartSize[d] >= 0x400u) {
                dartPa[d] = topo.DartPa[d];
                dartLen[d] = topo.DartSize[d];
            }
        }
    }
    if (topo.DapfValid && topo.DapfPa != 0ULL && topo.DapfSize >= 0x400u) {
        dapfPa = topo.DapfPa;
        dapfLen = topo.DapfSize;
    }

    s->Coproc     = AppleIspDirectMapPhys(coprocPa, (SIZE_T)coprocLen);
    s->CoprocLen  = (SIZE_T)coprocLen;
    s->MboxPage   = AppleIspDirectMapPhys(NTASI_ISP_T6000_MBOX_PAGE_PA, NTASI_ISP_T6000_MBOX_PAGE_LEN);
    s->MboxPageLen = NTASI_ISP_T6000_MBOX_PAGE_LEN;
    s->Pmgr       = AppleIspDirectMapPhys(NTASI_ISP_T6000_PMGR_EAST_PA, NTASI_ISP_T6000_PMGR_EAST_LEN);
    for (ULONG d = 0u; d < 3u; ++d) {
        s->Dart[d]    = AppleIspDirectMapPhys(dartPa[d], (SIZE_T)dartLen[d]);
        s->DartLen[d] = (SIZE_T)dartLen[d];
    }
    s->Dapf    = AppleIspDirectMapPhys(dapfPa, (SIZE_T)dapfLen);
    s->DapfLen = (SIZE_T)dapfLen;

    if (!s->Coproc || !s->MboxPage || !s->Pmgr ||
        !s->Dart[0] || !s->Dart[1] || !s->Dart[2] || !s->Dapf) {
        AppleIspT6000UnmapResources(Device);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    s->Mbox  = s->MboxPage;
    s->Gpio  = s->MboxPage + NTASI_ISP_T6000_GPIO_OFF;
    s->Mbox2 = s->MboxPage + NTASI_ISP_T6000_MBOX2_OFF;
    s->ResourcesMapped = TRUE;

    AppleIspDirectLogStr(s, "T6000_MAP dapf=0x"); AppleIspDirectLogHex(s, dapfPa);
    AppleIspDirectLogStr(s, " d0=0x"); AppleIspDirectLogHex(s, dartPa[0]);
    AppleIspDirectLogStr(s, " d1=0x"); AppleIspDirectLogHex(s, dartPa[1]);
    AppleIspDirectLogStr(s, " d2=0x"); AppleIspDirectLogHex(s, dartPa[2]);
    AppleIspDirectLogStr(s, "\n");
    return STATUS_SUCCESS;
}

static VOID AppleIspT6000UnmapResources(_Inout_ PNTASI_ISP_DEVICE Device)
{
    APPLE_ISP_DIRECT_STATE *s = &Device->Direct;

    if (s->Coproc) {
        MmUnmapIoSpace(s->Coproc, s->CoprocLen);
        s->Coproc = NULL;
        s->CoprocLen = 0;
    }
    if (s->MboxPage) {
        MmUnmapIoSpace(s->MboxPage, s->MboxPageLen);
        s->MboxPage = NULL;
        s->MboxPageLen = 0;
        s->Mbox = NULL;
        s->Gpio = NULL;
        s->Mbox2 = NULL;
    }
    if (s->Pmgr) {
        MmUnmapIoSpace(s->Pmgr, NTASI_ISP_T6000_PMGR_EAST_LEN);
        s->Pmgr = NULL;
    }
    for (ULONG i = 0u; i < 3u; ++i) {
        if (s->Dart[i]) {
            MmUnmapIoSpace(s->Dart[i], s->DartLen[i]);
            s->Dart[i] = NULL;
            s->DartLen[i] = 0;
        }
    }
    if (s->Dapf) {
        MmUnmapIoSpace(s->Dapf, s->DapfLen);
        s->Dapf = NULL;
        s->DapfLen = 0;
    }
    if (s->FwDataMap) {
        MmUnmapIoSpace(s->FwDataMap, s->FwDataMapSize);
        s->FwDataMap = NULL;
        s->FwDataMapSize = 0;
    }
    if (s->PristineData) {
        ExFreePoolWithTag(s->PristineData, NTASI_ISP_POOL_TAG);
        s->PristineData = NULL;
        s->PristineDataSize = 0;
    }
    s->ResourcesMapped = FALSE;
}

/* ----------------------------------------------------- ISR */

static BOOLEAN AppleIspT6000IsrAck(_Inout_ PNTASI_ISP_DEVICE Device)
{
    APPLE_ISP_DIRECT_STATE *s = &Device->Direct;
    if (!s->Mbox || !s->Mbox2 || !s->PmgrSubUp)
        return FALSE;
    ULONG pending = AppleIspRd32(s->Mbox, T6000_MBOX_IRQ_INT);
    if (pending == 0u)
        return FALSE;
    AppleIspWr32(s->Mbox2, T6000_MBOX2_ACK, pending);
    KeInsertQueueDpc(&Device->Dpc, NULL, NULL);
    return TRUE;
}

/* ----------------------------------------------------- 2-Level dart,t6000 & DAPF */

static VOID T6000DartFlushSid0(_Inout_ APPLE_ISP_DIRECT_STATE *S)
{
    KeMemoryBarrier();
    __dsb(_ARM64_BARRIER_SY);

    for (ULONG d = 0u; d < 3u; ++d) {
        PUCHAR dart = S->Dart[d];
        if (!dart)
            continue;
        AppleIspWr32(dart, T6000_DART_STREAM_SELECT, 1u);
        AppleIspWr32(dart, T6000_DART_STREAM_CMD, T6000_DART_CMD_INVALIDATE);
        for (ULONG tries = 0u; tries < 2000u; ++tries) {
            if ((AppleIspRd32(dart, T6000_DART_STREAM_CMD) & T6000_DART_CMD_BUSY) == 0u)
                break;
            KeStallExecutionProcessor(5);
        }
    }
    __dsb(_ARM64_BARRIER_SY);
}

static VOID T6000DartCaptureErrors(_Inout_ APPLE_ISP_DIRECT_STATE *S)
{
    for (ULONG d = 0u; d < 3u; ++d) {
        PUCHAR dart = S->Dart[d];
        if (!dart)
            continue;
        ULONG err = AppleIspRd32(dart, T6000_DART_ERROR);
        S->DartErr[d] = err;
        if ((err & T6000_DART_ERROR_FLAG) != 0u) {
            ULONG lo = AppleIspRd32(dart, T6000_DART_ERROR_ADDR_LO);
            ULONG hi = AppleIspRd32(dart, T6000_DART_ERROR_ADDR_HI);
            S->DartErrAddrLo[d] = lo;
            AppleIspDirectLogStr(S, "DART"); AppleIspDirectLogHex(S, d);
            AppleIspDirectLogStr(S, " ERR=0x"); AppleIspDirectLogHex(S, err);
            AppleIspDirectLogStr(S, " @0x"); AppleIspDirectLogHex(S, ((ULONGLONG)hi << 32) | lo);
            AppleIspDirectLogStr(S, "\n");
            NTASI_ISP_ERR("T6000 DART%lu FAULT status=0x%08lx addr=0x%08lx%08lx",
                          d, err, hi, lo);
            AppleIspWr32(dart, T6000_DART_ERROR, err);
        }
    }
}

static NTSTATUS T6000DartGetL2(_Inout_ APPLE_ISP_DIRECT_STATE *S,
                               _In_ ULONG L1Idx,
                               _In_ BOOLEAN Create,
                               _Out_ volatile ULONGLONG **OutL2)
{
    *OutL2 = NULL;
    if (!S->L1 || L1Idx >= 128u)
        return STATUS_INVALID_ADDRESS;

    for (ULONG i = 0u; i < S->L2Count; ++i) {
        if (S->L2[i].L0Index == 0u && S->L2[i].L1Index == L1Idx) {
            *OutL2 = S->L2[i].Table;
            return STATUS_SUCCESS;
        }
    }
    if (!Create)
        return STATUS_NOT_FOUND;
    if (S->L2Count >= NTASI_ISP_DIRECT_L2_MAX)
        return STATUS_INSUFFICIENT_RESOURCES;

    PVOID alloc = NULL;
    volatile ULONGLONG *tbl = NULL;
    ULONGLONG phys = 0ULL;
    NTSTATUS st = AppleIspDirectDartAllocTable(&alloc, &tbl, &phys);
    if (!NT_SUCCESS(st))
        return st;

    uint64_t l1Pte = 0ULL;
    if (ntasi_dart_pte_encode(&ntasi_dart_params_t6000, phys, 0ULL, &l1Pte) != NTASI_DART_OK) {
        MmFreeContiguousMemorySpecifyCache(alloc, NTASI_ISP_DART_PAGE_SIZE * 2u, MmNonCached);
        return STATUS_INVALID_ADDRESS;
    }

    S->L2[S->L2Count].Allocation = alloc;
    S->L2[S->L2Count].Table = tbl;
    S->L2[S->L2Count].L0Index = 0u;
    S->L2[S->L2Count].L1Index = L1Idx;
    S->L2Count++;

    KeMemoryBarrier();
    S->L1[L1Idx] = (l1Pte & ntasi_dart_params_t6000.offset_mask) | NTASI_DART_PTE_VALID;
    KeMemoryBarrier();
    *OutL2 = tbl;
    return STATUS_SUCCESS;
}

static NTSTATUS T6000DartMapRange(_Inout_ APPLE_ISP_DIRECT_STATE *S,
                                  _In_ ULONGLONG Iova,
                                  _In_ ULONGLONG Phys,
                                  _In_ ULONGLONG Size,
                                  _In_ ULONGLONG PteFlags)
{
    if ((Iova & (NTASI_ISP_DART_PAGE_SIZE - 1ULL)) != 0ULL ||
        (Phys & (NTASI_ISP_DART_PAGE_SIZE - 1ULL)) != 0ULL ||
        (Size & (NTASI_ISP_DART_PAGE_SIZE - 1ULL)) != 0ULL)
        return STATUS_INVALID_PARAMETER;
    if (Iova >= NTASI_ISP_T6000_IOVA_LIMIT || Size > NTASI_ISP_T6000_IOVA_LIMIT - Iova)
        return STATUS_INVALID_ADDRESS;

    ULONGLONG pages = Size >> 14;
    for (ULONGLONG i = 0ULL; i < pages; ++i) {
        ULONGLONG curIova = Iova + (i << 14);
        ULONGLONG curPhys = Phys + (i << 14);
        ULONG l1Idx = (ULONG)((curIova >> 25) & 0x7ffu);
        ULONG l2Idx = (ULONG)((curIova >> 14) & 0x7ffu);
        volatile ULONGLONG *l2 = NULL;

        NTSTATUS st = T6000DartGetL2(S, l1Idx, TRUE, &l2);
        if (!NT_SUCCESS(st))
            return st;

        uint64_t pte = 0ULL;
        if (ntasi_dart_pte_encode(&ntasi_dart_params_t6000, curPhys, PteFlags, &pte) !=
            NTASI_DART_OK)
            return STATUS_INVALID_ADDRESS;
        l2[l2Idx] = pte;
    }

    if (S->DartActive)
        T6000DartFlushSid0(S);
    return STATUS_SUCCESS;
}

static VOID T6000DartUnmapRange(_Inout_ APPLE_ISP_DIRECT_STATE *S,
                                _In_ ULONGLONG Iova,
                                _In_ ULONGLONG Size)
{
    if (!S->L1 || Size == 0ULL || Iova >= NTASI_ISP_T6000_IOVA_LIMIT)
        return;

    ULONGLONG pages = Size >> 14;
    for (ULONGLONG i = 0ULL; i < pages; ++i) {
        ULONGLONG curIova = Iova + (i << 14);
        if (curIova >= NTASI_ISP_T6000_IOVA_LIMIT)
            break;
        ULONG l1Idx = (ULONG)((curIova >> 25) & 0x7ffu);
        ULONG l2Idx = (ULONG)((curIova >> 14) & 0x7ffu);
        volatile ULONGLONG *l2 = NULL;
        if (NT_SUCCESS(T6000DartGetL2(S, l1Idx, FALSE, &l2)))
            l2[l2Idx] = 0ULL;
    }
    if (S->DartActive)
        T6000DartFlushSid0(S);
}

static VOID T6000ProgramDapf(_Inout_ APPLE_ISP_DIRECT_STATE *S)
{
    if (!S->Dapf)
        return;

    if (S->Adt.IspDapfCount == 0u) {
        AppleIspDirectLogStr(S, "DAPF_NONE\n");
    } else {
        /* T8020/T6000 DAPF: 4 writes per 0x40-byte slice (aura/src/dapf.c:100-105). */
        for (ULONG i = 0u; i < S->Adt.IspDapfCount && i < 16u; ++i) {
            ULONG off = i * T6000_DAPF_STRIDE;
            ULONG r0 = S->Adt.IspDapf[i].R0 ? S->Adt.IspDapf[i].R0 : 0x31u;
            ULONG r4 = S->Adt.IspDapf[i].R4;
            AppleIspWr32(S->Dapf, off + T6000_DAPF_CTRL1, r4);
            AppleIspWr64(S->Dapf, off + T6000_DAPF_START, S->Adt.IspDapf[i].Start);
            AppleIspWr64(S->Dapf, off + T6000_DAPF_END,   S->Adt.IspDapf[i].End);
            AppleIspWr32(S->Dapf, off + T6000_DAPF_CTRL0, r0);
        }
        __dsb(_ARM64_BARRIER_SY);
    }

    ULONG rb0 = AppleIspRd32(S->Dapf, T6000_DAPF_CTRL0);
    ULONGLONG rbs = AppleIspRd64(S->Dapf, T6000_DAPF_START);
    ULONGLONG rbe = AppleIspRd64(S->Dapf, T6000_DAPF_END);
    AppleIspDirectLogStr(S, "DAPF0 c0=0x"); AppleIspDirectLogHex(S, rb0);
    AppleIspDirectLogStr(S, " s=0x"); AppleIspDirectLogHex(S, rbs);
    AppleIspDirectLogStr(S, " e=0x"); AppleIspDirectLogHex(S, rbe);
    AppleIspDirectLogStr(S, "\n");
}

static NTSTATUS T6000DartInitAndMap(_Inout_ PNTASI_ISP_DEVICE Device)
{
    APPLE_ISP_DIRECT_STATE *s = &Device->Direct;
    NTSTATUS st;

    if (!s->L1) {
        st = AppleIspDirectDartAllocTable(&s->L1Alloc, &s->L1, &s->L1Phys);
        if (!NT_SUCCESS(st))
            return st;
    }

    if (s->FwDataMap && s->PristineData) {
        RtlCopyMemory(s->FwDataMap, s->PristineData, s->PristineDataSize);
        __dsb(_ARM64_BARRIER_SY);
    }

    ULONGLONG textIova = s->Adt.IspText.Iova & 0xffffffffULL;
    ULONGLONG dataIova = s->Adt.IspData.Iova & 0xffffffffULL;
    ULONGLONG heapTop  = T6000ComputeHeapTop(&s->Adt);

    st = T6000DartMapRange(s, textIova, s->Adt.IspText.Phys,
                           AppleIspAlignUp(s->Adt.IspText.Size, NTASI_ISP_DART_PAGE_SIZE),
                           0ULL);
    if (!NT_SUCCESS(st))
        return st;

    st = T6000DartMapRange(s, dataIova, s->Adt.IspData.Phys,
                           AppleIspAlignUp(s->Adt.IspData.Size, NTASI_ISP_DART_PAGE_SIZE),
                           0ULL);
    if (!NT_SUCCESS(st))
        return st;

    ULONGLONG dataTop = AppleIspAlignUp(dataIova + s->Adt.IspData.Size,
                                        NTASI_ISP_DART_PAGE_SIZE);
    if (dataTop < heapTop) {
        ULONGLONG tailSize = heapTop - dataTop;
        if (s->MainTailChunks.Count == 0u) {
            st = AppleIspDirectAllocChunkedAtIova(Device, dataTop, tailSize, &s->MainTailChunks);
            if (!NT_SUCCESS(st))
                return st;
            s->MainTailIova = dataTop;
            s->MainTailSize = tailSize;
        }
    }

    ULONG ttbrVal = T6000_DART_TTBR_VALID | ((ULONG)(s->L1Phys >> 12) & 0x7fffffffu);
    for (ULONG d = 0u; d < 3u; ++d) {
        PUCHAR dart = s->Dart[d];
        ULONG cfg = AppleIspRd32(dart, T6000_DART_CONFIG);
        if (d == 0u) {
            AppleIspDirectLogStr(s, "DART0 cfg=0x"); AppleIspDirectLogHex(s, cfg);
            AppleIspDirectLogStr(s, " l1=0x"); AppleIspDirectLogHex(s, s->L1Phys);
            AppleIspDirectLogStr(s, " heap=0x"); AppleIspDirectLogHex(s, heapTop);
            AppleIspDirectLogStr(s, "\n");
        }
        if ((cfg & T6000_DART_CONFIG_LOCK) != 0u) {
            AppleIspDirectLogStr(s, "DART_LOCKED d=0x"); AppleIspDirectLogHex(s, d);
            AppleIspDirectLogStr(s, "\n");
            return STATUS_ACCESS_DENIED;
        }

        AppleIspWr32(dart, T6000_DART_TTBR1, 0u);
        AppleIspWr32(dart, T6000_DART_TTBR2, 0u);
        AppleIspWr32(dart, T6000_DART_TTBR3, 0u);
        AppleIspWr32(dart, T6000_DART_TTBR0, ttbrVal);
        AppleIspWr32(dart, T6000_DART_TCR0, T6000_DART_TCR_TRANSLATE);
        AppleIspWr32(dart, T6000_DART_ENABLED_STREAMS,
                     AppleIspRd32(dart, T6000_DART_ENABLED_STREAMS) | 1u);
        {
            ULONG preErr = AppleIspRd32(dart, T6000_DART_ERROR);
            if ((preErr & T6000_DART_ERROR_FLAG) != 0u) {
                AppleIspWr32(dart, T6000_DART_ERROR, preErr);
                AppleIspDirectLogStr(s, "DART_PREERR d=0x"); AppleIspDirectLogHex(s, d);
                AppleIspDirectLogStr(s, " e=0x"); AppleIspDirectLogHex(s, preErr);
                AppleIspDirectLogStr(s, "\n");
            }
        }
    }

    s->DartActive = TRUE;
    T6000DartFlushSid0(s);
    T6000ProgramDapf(s);

    AppleIspAdvancePhase(Device, NtasiIspPhaseDartAdopted);
    AppleIspAdvancePhase(Device, NtasiIspPhaseFirmwareMappingVerified);
    return STATUS_SUCCESS;
}

static VOID T6000DartDeactivateAndFree(_Inout_ APPLE_ISP_DIRECT_STATE *S)
{
    if (S->DartActive && S->PmgrSysUp) {
        for (ULONG d = 0u; d < 3u; ++d) {
            PUCHAR dart = S->Dart[d];
            if (!dart)
                continue;
            AppleIspWr32(dart, T6000_DART_ENABLED_STREAMS,
                         AppleIspRd32(dart, T6000_DART_ENABLED_STREAMS) & ~1u);
            AppleIspWr32(dart, T6000_DART_TCR0, 0u);
            AppleIspWr32(dart, T6000_DART_TTBR0, 0u);
        }
        T6000DartFlushSid0(S);
        S->DartActive = FALSE;
    }

    if (S->MainTailChunks.Count > 0u) {
        AppleIspDirectFreeChunkList(&S->MainTailChunks);
        S->MainTailIova = 0ULL;
        S->MainTailSize = 0ULL;
    }

    for (ULONG i = 0u; i < S->L2Count; ++i) {
        if (S->L2[i].Allocation) {
            MmFreeContiguousMemorySpecifyCache(S->L2[i].Allocation,
                                               NTASI_ISP_DART_PAGE_SIZE * 2u,
                                               MmNonCached);
        }
    }
    RtlZeroMemory(S->L2, sizeof(S->L2));
    S->L2Count = 0u;

    if (S->L1Alloc) {
        MmFreeContiguousMemorySpecifyCache(S->L1Alloc,
                                           NTASI_ISP_DART_PAGE_SIZE * 2u,
                                           MmNonCached);
        S->L1Alloc = NULL;
        S->L1 = NULL;
        S->L1Phys = 0ULL;
    }
}

/* ----------------------------------------------------- 3-Stage Boot Handshake */

static NTSTATUS T6000ResetAndStage1(_Inout_ PNTASI_ISP_DEVICE Device)
{
    APPLE_ISP_DIRECT_STATE *s = &Device->Direct;
    NTSTATUS st;

    /* 1. Power up AFNC2_LW1 (parent of isp_sys), ISPSENS0, and ISP_SYS */
    (VOID)AppleIspDirectPmgrSet("T6000", s->Pmgr, T6000_PS_AFNC2_LW1, NTASI_ISP_PMGR_PS_ACTIVE);

    st = AppleIspDirectPmgrSet("T6000", s->Pmgr, T6000_PS_ISPSENS0, NTASI_ISP_PMGR_PS_ACTIVE);
    if (!NT_SUCCESS(st))
        return st;
    s->PmgrSensUp = TRUE;

    st = AppleIspDirectPmgrSet("T6000", s->Pmgr, T6000_PS_ISP_SYS, NTASI_ISP_PMGR_PS_ACTIVE);
    if (!NT_SUCCESS(st))
        return st;
    s->PmgrSysUp = TRUE;

    /* 2. Init 2-level dart,t6000 + map firmware & heap tail + program DAPF */
    st = T6000DartInitAndMap(Device);
    if (!NT_SUCCESS(st))
        return st;

    /* 3. Raise the 9 T6000 ISP11 sub-domains in exact DT order */
    for (ULONG i = 0u; i < RTL_NUMBER_OF(g_T6000SubDomains); ++i) {
        st = AppleIspDirectPmgrSet("T6000", s->Pmgr, g_T6000SubDomains[i], NTASI_ISP_PMGR_PS_ACTIVE);
        if (!NT_SUCCESS(st))
            return st;
    }
    s->PmgrSubUp = TRUE;
    AppleIspAdvancePhase(Device, NtasiIspPhasePowerDomainsUp);

    ULONG ispVer = AppleIspRd32(s->Coproc, NTASI_ISP_T6000_ASC_VERSION_OFF);
    Device->Telemetry.FirmwareVersion = ispVer;
    AppleIspDirectLogStr(s, "ISP_VER=0x"); AppleIspDirectLogHex(s, ispVer);
    AppleIspDirectLogStr(s, "\n");
    if (ispVer != NTASI_ISP_T6000_VER_EXPECTED) {
        NTASI_ISP_ERR("T6000 unexpected ISP_ASC_VERSION=0x%08lx (expected 0x%08lx)",
                      ispVer, NTASI_ISP_T6000_VER_EXPECTED);
    }

    /* Re-apply DAPF after sub-domains come up */
    T6000ProgramDapf(s);

    /* Enable GPIO clock before reset */
    AppleIspWr32(s->Gpio, T6000_GPIO_CLOCK_EN, 1u);

    /* 4. Legacy coprocessor reset (Linux isp_reset_coproc) */
    AppleIspWr32(s->Coproc, T6000_COPROC_EDPRCR, 2u);

    AppleIspWr32(s->Coproc, T6000_COPROC_FABRIC_0, 0x00ff00ffu);
    AppleIspWr32(s->Coproc, T6000_COPROC_FABRIC_1, 0x00ff00ffu);
    AppleIspWr32(s->Coproc, T6000_COPROC_FABRIC_2, 0x00ff00ffu);
    AppleIspWr32(s->Coproc, T6000_COPROC_FABRIC_3, 0x00ff00ffu);

    AppleIspWr32(s->Coproc, T6000_COPROC_IRQ_MASK_0, 0xffffffffu);
    AppleIspWr32(s->Coproc, T6000_COPROC_IRQ_MASK_1, 0xffffffffu);
    AppleIspWr32(s->Coproc, T6000_COPROC_IRQ_MASK_2, 0xffffffffu);
    AppleIspWr32(s->Coproc, T6000_COPROC_IRQ_MASK_3, 0xffffffffu);
    AppleIspWr32(s->Coproc, T6000_COPROC_IRQ_MASK_4, 0xffffffffu);
    AppleIspWr32(s->Coproc, T6000_COPROC_IRQ_MASK_5, 0xffffffffu);

    for (ULONG r = 0u; r < 128u; ++r) {
        if (AppleIspRd32(s->Coproc, T6000_COPROC_DRAIN_0) == 0u)
            break;
    }
    for (ULONG r = 0u; r < 128u; ++r) {
        if (AppleIspRd32(s->Coproc, T6000_COPROC_DRAIN_1) == 0u)
            break;
    }

    for (ULONG w = 0u; w < 200u; ++w) {
        if ((AppleIspRd32(s->Coproc, T6000_COPROC_STATUS) & T6000_COPROC_IN_WFI) != 0u)
            break;
        AppleIspDelayMs(1);
    }
    AppleIspAdvancePhase(Device, NtasiIspPhaseCoprocReset);

    /* 5. Scratch handshake (boot_mode = 0, mbox[0x04] = 0, CONTROL = 0 -> 0x10) */
    for (ULONG i = 0u; i < 8u; ++i)
        AppleIspWr32(s->Gpio, i * 4u, 0u);
    AppleIspWr32(s->Mbox, T6000_MBOX_IRQ_ENABLE, 0u);

    AppleIspWr32(s->Coproc, T6000_COPROC_CONTROL, 0u);
    __dsb(_ARM64_BARRIER_SY);
    AppleIspWr32(s->Coproc, T6000_COPROC_CONTROL, T6000_COPROC_START);
    s->CoprocStarted = TRUE;

    st = AppleIspDirectPollGpio("T6000", s->Gpio, 7u, NTASI_ISP_FW_MAGIC_ALIVE, 1000u);
    if (!NT_SUCCESS(st)) {
        T6000DartCaptureErrors(s);
        AppleIspDirectLogStr(s, "STG1_TO g7=0x"); AppleIspDirectLogHex(s, AppleIspRd32(s->Gpio, 7u * 4u));
        AppleIspDirectLogStr(s, " st=0x"); AppleIspDirectLogHex(s, AppleIspRd32(s->Coproc, T6000_COPROC_STATUS));
        AppleIspDirectLogStr(s, "\n");
        return st;
    }

    Device->Telemetry.Stage1Magic = NTASI_ISP_FW_MAGIC_ALIVE;
    AppleIspAdvancePhase(Device, NtasiIspPhaseFirmwareAlive);
    return STATUS_SUCCESS;
}

static NTSTATUS T6000Stage2(_Inout_ PNTASI_ISP_DEVICE Device)
{
    APPLE_ISP_DIRECT_STATE *s = &Device->Direct;
    NTSTATUS st;

    ULONG numChans   = AppleIspRd32(s->Gpio, 0u * 4u);
    ULONG argsOffset = AppleIspRd32(s->Gpio, 1u * 4u);
    ULONG descFlags  = AppleIspRd32(s->Gpio, 2u * 4u);
    ULONG extraSize  = AppleIspRd32(s->Gpio, 3u * 4u);

    Device->Telemetry.ChannelCount = numChans;
    Device->Telemetry.ChannelCountExpected = (numChans == 7u) ? 1u : 0u;
    Device->Telemetry.ExtraHeapSize = extraSize;

    AppleIspDirectLogStr(s, "STG2 ch="); AppleIspDirectLogHex(s, numChans);
    AppleIspDirectLogStr(s, " off=0x"); AppleIspDirectLogHex(s, argsOffset);
    AppleIspDirectLogStr(s, " flg=0x"); AppleIspDirectLogHex(s, descFlags);
    AppleIspDirectLogStr(s, " ext=0x"); AppleIspDirectLogHex(s, extraSize);
    AppleIspDirectLogStr(s, "\n");

    if (numChans == 0u || numChans > NTASI_ISP_IPC_MAX_CHANNELS ||
        extraSize == 0u || extraSize > (512u * 1024u * 1024u)) {
        NTASI_ISP_ERR("T6000 Stage2 invalid: chans=%lu argsOff=0x%lx flags=0x%lx extra=0x%lx",
                      numChans, argsOffset, descFlags, extraSize);
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }

    st = AppleIspDirectSurfaceCreate(Device, NTASI_ISP_FIRMWARE_IPC_SIZE, &Device->IpcSurface);
    if (!NT_SUCCESS(st))
        return st;
    st = AppleIspDirectSurfaceCreate(Device, NTASI_ISP_FIRMWARE_DATA_SIZE, &Device->DataSurface);
    if (!NT_SUCCESS(st))
        return st;
    st = AppleIspDirectSurfaceCreateChunked(Device, extraSize, &Device->ExtraSurface, &s->ExtraChunks);
    if (!NT_SUCCESS(st))
        return st;

    AppleIspAdvancePhase(Device, NtasiIspPhaseSurfacesMapped);

    ULONGLONG argsOffInSurf = (ULONGLONG)argsOffset + 0x40ULL;
    ULONGLONG cmdOffInSurf  = argsOffInSurf + NTASI_ISP_T6000_BOOTARGS_SIZE + 0x40ULL;
    if (cmdOffInSurf + 0xb00ULL > Device->IpcSurface.Size) {
        NTASI_ISP_ERR("T6000 Stage2 argsOffset=0x%lx does not fit IPC surface", argsOffset);
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }

    Device->Layout.args_offset_in_surface = argsOffInSurf;
    Device->Layout.args_iova = Device->IpcSurface.Iova + argsOffInSurf;
    Device->Layout.cmd_offset_in_surface = cmdOffInSurf;
    Device->Layout.cmd_iova = Device->IpcSurface.Iova + cmdOffInSurf;
    Device->Layout.cmd_space = Device->IpcSurface.Size - cmdOffInSurf;
    Device->CommandIova = Device->Layout.cmd_iova;
    Device->CommandBlock = (PUCHAR)Device->IpcSurface.Virtual + cmdOffInSurf;

    /* Legacy struct isp_firmware_bootargs (0x180 bytes, Linux isp-fw.c:397-409) */
    PUCHAR ba = (PUCHAR)Device->IpcSurface.Virtual + argsOffInSurf;
    RtlZeroMemory(ba, NTASI_ISP_T6000_BOOTARGS_SIZE);
    ULONGLONG heapTop    = T6000ComputeHeapTop(&s->Adt);
    ULONGLONG sharedBase = heapTop & 0xffffffffULL;
    ULONGLONG sharedSize = NTASI_ISP_T6000_SHARED_CEILING - sharedBase;
    ULONGLONG unkIova1   = Device->Layout.args_iova + NTASI_ISP_T6000_BOOTARGS_SIZE - 0xcULL;

    AppleIspPut64(ba + 0x008u, Device->IpcSurface.Iova);
    AppleIspPut64(ba + 0x010u, sharedBase);
    AppleIspPut64(ba + 0x018u, sharedSize);
    AppleIspPut64(ba + 0x020u, Device->ExtraSurface.Iova);
    AppleIspPut64(ba + 0x028u, Device->ExtraSurface.Size);
    AppleIspPut32(ba + 0x030u, s->Adt.IspPlatformId);
    AppleIspPut32(ba + 0x050u, (ULONG)Device->IpcSurface.Size);
    AppleIspPut32(ba + 0x068u, 0x40u);
    AppleIspPut32(ba + 0x0a4u, 0x1u);
    AppleIspPut32(ba + 0x0bcu, (ULONG)(unkIova1 & 0xffffffffULL));
    AppleIspPut32(ba + 0x17cu, 0x3u);
    __dsb(_ARM64_BARRIER_SY);

    AppleIspWr32(s->Gpio, 0u * 4u, (ULONG)(Device->Layout.args_iova & 0xffffffffULL));
    AppleIspWr32(s->Gpio, 1u * 4u, (ULONG)(Device->Layout.args_iova >> 32));
    __dsb(_ARM64_BARRIER_SY);
    AppleIspWr32(s->Gpio, 7u * 4u, NTASI_ISP_FW_MAGIC_REQUEST);

    st = AppleIspDirectPollGpio("T6000", s->Gpio, 7u, NTASI_ISP_FW_MAGIC_ALIVE, 1000u);
    if (!NT_SUCCESS(st)) {
        T6000DartCaptureErrors(s);
        AppleIspDirectLogStr(s, "STG2_TO g7=0x"); AppleIspDirectLogHex(s, AppleIspRd32(s->Gpio, 7u * 4u));
        AppleIspDirectLogStr(s, "\n");
        return st;
    }

    AppleIspAdvancePhase(Device, NtasiIspPhaseStage2Complete);
    return STATUS_SUCCESS;
}

static NTSTATUS T6000Stage3(_Inout_ PNTASI_ISP_DEVICE Device)
{
    APPLE_ISP_DIRECT_STATE *s = &Device->Direct;

    ULONGLONG tableIova = (ULONGLONG)AppleIspRd32(s->Gpio, 0u * 4u) |
                          ((ULONGLONG)AppleIspRd32(s->Gpio, 1u * 4u) << 32);
    ULONGLONG tableSize = (ULONGLONG)Device->Telemetry.ChannelCount * NTASI_ISP_CHAN_DESC_SIZE;

    if (tableIova < Device->IpcSurface.Iova ||
        tableIova - Device->IpcSurface.Iova + tableSize > Device->IpcSurface.Size) {
        NTASI_ISP_ERR("T6000 Stage3 channel table 0x%I64x outside IPC", tableIova);
        AppleIspDirectLogStr(s, "STG3_BAD_TBL 0x"); AppleIspDirectLogHex(s, tableIova);
        AppleIspDirectLogStr(s, "\n");
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }

    ULONGLONG tableOff = tableIova - Device->IpcSurface.Iova;
    int parsed = ntasi_isp_channel_table_parse(
        (PUCHAR)Device->IpcSurface.Virtual + tableOff, (size_t)tableSize,
        Device->Telemetry.ChannelCount,
        Device->IpcSurface.Iova, Device->IpcSurface.Size,
        &Device->Channels);
    if (parsed != NTASI_ISP_IPC_OK) {
        NTASI_ISP_ERR("T6000 Stage3 channel table parse failed (%d)", parsed);
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }

    for (ULONG i = 0u; i < Device->Channels.count; ++i) {
        const struct ntasi_isp_channel *ch = &Device->Channels.channels[i];
        AppleIspDirectLogStr(s, "CH "); AppleIspDirectLogStr(s, ch->name);
        AppleIspDirectLogStr(s, " t="); AppleIspDirectLogHex(s, ch->type);
        AppleIspDirectLogStr(s, " s="); AppleIspDirectLogHex(s, ch->src);
        AppleIspDirectLogStr(s, " n="); AppleIspDirectLogHex(s, ch->num);
        AppleIspDirectLogStr(s, " iova=0x"); AppleIspDirectLogHex(s, ch->iova);
        AppleIspDirectLogStr(s, "\n");
    }

    for (ULONG i = 0u; i < Device->Channels.count; ++i) {
        struct ntasi_isp_channel *ch = &Device->Channels.channels[i];
        if (ch->type != NTASI_ISP_IPC_CHAN_TYPE_COMMAND)
            continue;
        for (ULONG j = 0u; j < ch->num; ++j) {
            PUCHAR slot = AppleIspDirectRingSlot(Device, ch, j);
            RtlZeroMemory(slot, NTASI_ISP_IPC_MESSAGE_SIZE);
            ntasi_isp_message_encode_arg0(slot, NTASI_ISP_IPC_FLAG_ACK);
        }
    }
    __dsb(_ARM64_BARRIER_SY);

    AppleIspWr32(s->Gpio, 3u * 4u, NTASI_ISP_FW_MAGIC_ALIVE);
    NTSTATUS st = AppleIspDirectPollGpio("T6000", s->Gpio, 3u, 0u, 2000u);
    if (!NT_SUCCESS(st)) {
        T6000DartCaptureErrors(s);
        AppleIspDirectLogStr(s, "STAGE3_TIMEOUT\n");
        return st;
    }

    /* Enable T6000 mailbox IRQ at +0x04 (ISP_MBOX_IRQ_ENABLE). */
    AppleIspWr32(s->Mbox, T6000_MBOX_IRQ_ENABLE, 0xfu);

    AppleIspAdvancePhase(Device, NtasiIspPhaseChannelsResolved);
    return STATUS_SUCCESS;
}

/* ----------------------------------------------------- Legacy CISP Startup & ID */

static NTSTATUS T6000StartAndIdentify(_Inout_ PNTASI_ISP_DEVICE Device)
{
    PUCHAR blk = Device->CommandBlock;
    size_t spc = (size_t)Device->Layout.cmd_space;
    NTSTATUS st;
    size_t len;

    /* 1. PRINT_ENABLE(1) (INOUT 0xc) */
    len = ntasi_isp_cmd_print_enable(blk, spc, 1u);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, (ULONG)len);
    if (!NT_SUCCESS(st))
        return st;

    /* 2. SET_ISP_PMU_BASE (0x28e584000, IN 0x10) */
    len = ntasi_isp_cmd_set_isp_pmu_base(blk, spc, NTASI_ISP_T6000_PMU_BASE);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    /* 3. SET_DSID_CLR_REG_BASE (0x200014000, 0x1000, IN 0x14) */
    len = ntasi_isp_cmd_set_dsid_clr_req_base(blk, spc,
                                              NTASI_ISP_T6000_DSID_CLR_BASE0,
                                              NTASI_ISP_T6000_DSID_CLR_RANGE0);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    /* 4. PMP_CTRL_SET (clock 0x28e3d0868, bw 0x28e3d0980, size 8, IN 0x30) */
    len = ntasi_isp_cmd_pmp_ctrl_set(blk, spc,
                                     NTASI_ISP_T6000_CLOCK_SCRATCH, 0ULL, 0u,
                                     NTASI_ISP_T6000_PMP_SCRATCH_SIZE,
                                     NTASI_ISP_T6000_BANDWIDTH_SCRATCH, 0ULL, 0u,
                                     NTASI_ISP_T6000_PMP_SCRATCH_SIZE);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    /* 5. START(0) (IN 0xc) */
    len = ntasi_isp_cmd_start(blk, spc, 0u);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    AppleIspAdvancePhase(Device, NtasiIspPhaseCommandChannelLive);

    /* 6. CONFIG_GET (INOUT 0x1c) */
    len = ntasi_isp_cmd_config_get(blk, spc);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, (ULONG)len);
    if (!NT_SUCCESS(st))
        return st;
    struct ntasi_isp_config_get_result cfg;
    if (ntasi_isp_cmd_config_get_decode(blk, spc, &cfg))
        Device->Telemetry.TimestampFrequency = cfg.timestamp_freq;

    /* 7. CH_INFO_GET (legacy 0x118-byte INOUT form) */
    len = ntasi_isp_cmd_ch_info_get(blk, spc, 0u);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, (ULONG)len);
    if (!NT_SUCCESS(st))
        return st;

    struct ntasi_isp_ch_info_result info;
    if (!ntasi_isp_cmd_ch_info_decode(blk, NTASI_ISP_CMD_SIZE_CH_INFO, &info))
        return STATUS_DEVICE_PROTOCOL_ERROR;

    Device->Telemetry.SensorVersion = info.version;
    Device->Telemetry.PresetCount = info.num_presets;

    AppleIspDirectLogStr(&Device->Direct, "SENSOR ver=0x"); AppleIspDirectLogHex(&Device->Direct, info.version);
    AppleIspDirectLogStr(&Device->Direct, " presets="); AppleIspDirectLogHex(&Device->Direct, info.num_presets);
    AppleIspDirectLogStr(&Device->Direct, "\n");
    NTASI_ISP_INFO("T6000 sensor version=0x%04lx presets=%lu sn='%s'",
                   info.version, info.num_presets, info.module_sn);

    /* Non-fatal preset diagnostic dump for live geometry verification */
    ULONG diagCount = (info.num_presets < 8u) ? info.num_presets : 8u;
    for (ULONG p = 0u; p < diagCount; ++p) {
        len = ntasi_isp_cmd_ch_camera_config_get(blk, spc, 0u, p);
        if (len != 0u && NT_SUCCESS(AppleIspDirectCommandSend(Device, (ULONG)len, (ULONG)len))) {
            struct ntasi_isp_camera_config_result cc;
            if (ntasi_isp_cmd_camera_config_decode(blk, NTASI_ISP_CMD_SIZE_CH_CAMERA_CONFIG, &cc)) {
                AppleIspDirectLogStr(&Device->Direct, "CFG"); AppleIspDirectLogHex(&Device->Direct, p);
                AppleIspDirectLogStr(&Device->Direct, " in="); AppleIspDirectLogHex(&Device->Direct, cc.in_width);
                AppleIspDirectLogStr(&Device->Direct, "x"); AppleIspDirectLogHex(&Device->Direct, cc.in_height);
                AppleIspDirectLogStr(&Device->Direct, " out="); AppleIspDirectLogHex(&Device->Direct, cc.out_width);
                AppleIspDirectLogStr(&Device->Direct, "x"); AppleIspDirectLogHex(&Device->Direct, cc.out_height);
                AppleIspDirectLogStr(&Device->Direct, "\n");
            }
        }
    }

    AppleIspAdvancePhase(Device, NtasiIspPhaseSensorIdentified);
    return STATUS_SUCCESS;
}

static NTSTATUS AppleIspT6000Bring(_Inout_ PNTASI_ISP_DEVICE Device)
{
    NTSTATUS st;

    st = AppleIspDirectLoadAdtAndSnapshot(Device);
    if (!NT_SUCCESS(st))
        goto fail;

    ULONGLONG heapTop = T6000ComputeHeapTop(&Device->Direct.Adt);
    if (ntasi_isp_iova_init(&Device->Iova,
                            NTASI_ISP_T6000_IOVA_BASE + heapTop,
                            NTASI_ISP_T6000_IOVA_BASE + NTASI_ISP_T6000_DART_VM_SIZE) !=
        NTASI_ISP_IOVA_OK) {
        st = STATUS_INVALID_PARAMETER;
        goto fail;
    }

    st = T6000ResetAndStage1(Device);
    if (!NT_SUCCESS(st))
        goto fail;

    st = T6000Stage2(Device);
    if (!NT_SUCCESS(st))
        goto fail;

    st = T6000Stage3(Device);
    if (!NT_SUCCESS(st))
        goto fail;

    st = T6000StartAndIdentify(Device);
    if (!NT_SUCCESS(st))
        goto fail;

    return STATUS_SUCCESS;

fail:
    AppleIspRecordFailure(Device, st);
    return st;
}

/* ----------------------------------------------------- Capture Config (scl1=false) */

static NTSTATUS AppleIspT6000ConfigureCapture(_Inout_ PNTASI_ISP_DEVICE Device,
                                               _In_ ULONG ModeIndex)
{
    const struct ntasi_isp_mode *mode = &ntasi_isp_j414s_modes[ModeIndex];
    struct ntasi_isp_frame_geometry geo;
    PUCHAR blk;
    size_t spc;
    NTSTATUS st;
    size_t len;

    if (!ntasi_isp_mode_geometry(ModeIndex, &geo))
        return STATUS_INVALID_PARAMETER;

    AppleIspDirectFreeReleasedShared(Device);

    ULONGLONG maxSharedEnd = 0ULL;
    for (ULONG i = 0u; i < Device->SharedSurfaceCount; ++i) {
        ULONGLONG end = Device->SharedSurface[i].Iova + Device->SharedSurface[i].Size;
        if (end > maxSharedEnd)
            maxSharedEnd = end;
    }

    if (Device->Direct.NeedColdRestart ||
        Device->SharedSurfaceCount > 120u ||
        Device->Telemetry.CommandTimeouts > 0u ||
        maxSharedEnd >= 0x0e000000ULL) {
        st = AppleIspDirectColdRestart(Device);
        if (!NT_SUCCESS(st))
            return st;
    }

    blk = Device->CommandBlock;
    spc = (size_t)Device->Layout.cmd_space;

    /* 1. FLICKER_SENSOR_SET(0) (INOUT 0xc) */
    len = ntasi_isp_cmd_flicker_sensor_set(blk, spc, 0u);
    (VOID)AppleIspDirectCommandSend(Device, (ULONG)len, (ULONG)len);

    /* 2. Optional IMX558 calibration setfile (isp_1921_01XX.dat, 64-bit IN-only) */
    if (Device->Telemetry.SensorVersion == NTASI_ISP_SENSOR_VERSION_IMX558 &&
        Device->DataSurface.Virtual &&
        Device->DataSurface.Size >= NTASI_ISP_SETFILE_MIN_SIZE) {
        ULONG setfileSize = 0u;
        st = AppleIspDirectReadSetfileFromDisk(Device,
                                               g_T6000Imx558SetfilePaths,
                                               RTL_NUMBER_OF(g_T6000Imx558SetfilePaths),
                                               T6000SetfileIsImx558,
                                               NULL,
                                               &setfileSize);
        if (NT_SUCCESS(st) && setfileSize >= NTASI_ISP_SETFILE_MIN_SIZE) {
            __dsb(_ARM64_BARRIER_SY);
            RtlZeroMemory(blk, NTASI_ISP_CMD_SIZE_CH_SET_FILE_LOAD64);
            AppleIspPut64(blk + 0x00u, ntasi_isp_cisp_opcode(NTASI_ISP_CMD_CH_SET_FILE_LOAD));
            AppleIspPut32(blk + 0x08u, 0u);
            AppleIspPut64(blk + 0x0cu, Device->DataSurface.Iova);
            AppleIspPut32(blk + 0x14u, setfileSize);
            st = AppleIspDirectCommandSend(Device, NTASI_ISP_CMD_SIZE_CH_SET_FILE_LOAD64, 0u);
            if (NT_SUCCESS(st)) {
                Device->Telemetry.CalibrationLoaded = 1u;
                AppleIspDirectLogStr(&Device->Direct, "CALIB_OK sz=0x");
                AppleIspDirectLogHex(&Device->Direct, setfileSize);
                AppleIspDirectLogStr(&Device->Direct, "\n");
            } else {
                NTASI_ISP_ERR("T6000 setfile load failed 0x%08lx (continuing)", st);
            }
        } else {
            NTASI_ISP_ERR("T6000 optional setfile not found (0x%08lx)", st);
        }
    }

    /* 3. SBS_ENABLE(0, 1) (lpdp == false on T6000) */
    len = ntasi_isp_cmd_ch_sbs_enable(blk, spc, 0u, 1u);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    /* 4. J316s IMX558 native preset selection (isp-imx558.dtsi, no MLVNR).
     * Encode CH_CAMERA_CONFIG_SELECT directly here so AppleIspCmdCore.c keeps
     * its J414s config-0 guard untouched. */
    ULONG cfgIdx = 1u;
    ULONG cropX = 0u, cropY = 0u, cropW = 1920u, cropH = 1080u;
    if (mode->output_width * 3u == mode->output_height * 4u) {
        /* 4:3 modes (1920x1440, 1280x960, 640x480) use config 3 (1760x1328). */
        cfgIdx = 3u;
        cropX = 0u;
        cropY = 4u;
        cropW = 1760u;
        cropH = 1320u;
    }

    RtlZeroMemory(blk, NTASI_ISP_CMD_SIZE_CH_CAMERA_CONFIG_SELECT);
    AppleIspPut64(blk + 0x00u, ntasi_isp_cisp_opcode(NTASI_ISP_CMD_CH_CAMERA_CONFIG_SELECT));
    AppleIspPut32(blk + 0x08u, 0u);
    AppleIspPut32(blk + 0x0cu, cfgIdx);
    st = AppleIspDirectCommandSend(Device, NTASI_ISP_CMD_SIZE_CH_CAMERA_CONFIG_SELECT, 0u);
    if (!NT_SUCCESS(st))
        return st;
    AppleIspAdvancePhase(Device, NtasiIspPhaseConfigSelected);

    /* 5. Buffer recycle mode + start */
    len = ntasi_isp_cmd_ch_buffer_recycle_mode_set(blk, spc, 0u,
                                                   NTASI_ISP_BUFFER_RECYCLE_MODE_EMPTY_ONLY);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    len = ntasi_isp_cmd_ch_buffer_recycle_start(blk, spc, 0u);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    /* 6. CH_CROP_SET (scl1 = false on T6000) */
    len = ntasi_isp_cmd_ch_crop_set(blk, spc, false, 0u, cropX, cropY, cropW, cropH);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    /* 7. CH_OUTPUT_CONFIG_SET (scl1 = false on T6000, NV12 2-plane Rec709) */
    uint32_t strides[3] = { geo.stride[0], geo.stride[1], 0u };
    len = ntasi_isp_cmd_ch_output_config_set(blk, spc, false, 0u,
                                             mode->output_width, mode->output_height,
                                             strides,
                                             NTASI_ISP_COLORSPACE_REC709,
                                             NTASI_ISP_OUTPUT_FORMAT_YUV_2PLANE);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    /* 8. PREVIEW_STREAM_SET(1), CNR, MBNR */
    len = ntasi_isp_cmd_ch_preview_stream_set(blk, spc, 0u, 1u);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    len = ntasi_isp_cmd_ch_cnr_start(blk, spc, 0u);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    len = ntasi_isp_cmd_ch_mbnr_enable(blk, spc, 0u, 0u, NTASI_ISP_MBNR_MODE_ENABLE, 1u);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    /* 9. AE suite + SIF pixel format + frame rate limits (isp-cam.c:407-433) */
    len = ntasi_isp_cmd_apple_ch_ae_fd_scene_metering_config_set(blk, spc, 0u);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, (ULONG)len);
    if (!NT_SUCCESS(st))
        return st;

    len = ntasi_isp_cmd_apple_ch_ae_metering_mode_set(blk, spc, 0u, NTASI_ISP_AE_METERING_MODE);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    len = ntasi_isp_cmd_ch_ae_stability_set(blk, spc, 0u, NTASI_ISP_AE_STABILITY);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    len = ntasi_isp_cmd_ch_ae_stability_to_stable_set(blk, spc, 0u,
                                                      NTASI_ISP_AE_STABILITY_TO_STABLE);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    len = ntasi_isp_cmd_ch_sif_pixel_format_set(blk, spc, 0u);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    len = ntasi_isp_cmd_ch_ae_frame_rate_max_set(blk, spc, 0u, NTASI_ISP_FRAME_RATE_DEN_MAX);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    len = ntasi_isp_cmd_ch_ae_frame_rate_min_set(blk, spc, 0u, NTASI_ISP_FRAME_RATE_DEN_MIN);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    /* 10. Temporal filter (isp-imx558.dtsi: apple,temporal-filter = <0>) */
    len = ntasi_isp_cmd_apple_ch_temporal_filter_start(blk, spc, 0u, 0u);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    len = ntasi_isp_cmd_apple_ch_motion_history_start(blk, spc, 0u);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    len = ntasi_isp_cmd_apple_ch_temporal_filter_enable(blk, spc, 0u);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, 0u);
    if (!NT_SUCCESS(st))
        return st;

    /* 11. Buffer pools: META & META_CAPTURE (0x4640, INOUT 0x9c) */
    len = ntasi_isp_cmd_ch_buffer_pool_config_set(blk, spc, 0u,
                                                  NTASI_ISP_POOL_TYPE_META,
                                                  (USHORT)NTASI_ISP_META_BUFFERS,
                                                  NTASI_ISP_T6000_META_SIZE);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, (ULONG)len);
    if (!NT_SUCCESS(st))
        return st;

    len = ntasi_isp_cmd_ch_buffer_pool_config_set(blk, spc, 0u,
                                                  NTASI_ISP_POOL_TYPE_META_CAPTURE,
                                                  (USHORT)NTASI_ISP_META_BUFFERS,
                                                  NTASI_ISP_T6000_META_SIZE);
    st = AppleIspDirectCommandSend(Device, (ULONG)len, (ULONG)len);
    if (!NT_SUCCESS(st))
        return st;

    Device->ActiveModeIndex = ModeIndex;
    AppleIspAdvancePhase(Device, NtasiIspPhaseCaptureConfigured);
    return STATUS_SUCCESS;
}

/* ----------------------------------------------------- Teardown */

static VOID AppleIspT6000Teardown(_Inout_ PNTASI_ISP_DEVICE Device)
{
    APPLE_ISP_DIRECT_STATE *s = &Device->Direct;

    if (Device->Telemetry.Phase >= (ULONG)NtasiIspPhaseCommandChannelLive &&
        Device->Telemetry.CommandTimeouts == 0u &&
        Device->CommandBlock && s->Gpio) {
        size_t len = ntasi_isp_cmd_stop(Device->CommandBlock, (size_t)Device->Layout.cmd_space, 0u);
        if (len)
            (VOID)AppleIspDirectCommandSend(Device, (ULONG)len, 0u);

        AppleIspWr32(s->Gpio, 0u, NTASI_ISP_FW_MAGIC_REQUEST);
        len = ntasi_isp_cmd_power_down(Device->CommandBlock, (size_t)Device->Layout.cmd_space);
        if (len && ntasi_isp_channel_for_role(&Device->Channels, NTASI_ISP_CHAN_IO)) {
            struct ntasi_isp_channel *mut =
                &Device->Channels.channels[Device->Channels.role_index[NTASI_ISP_CHAN_IO]];
            struct ntasi_isp_message req;
            ntasi_isp_cisp_request(&req, Device->CommandIova, (ULONG)len, 0u);
            AppleIspDirectWriteMsg(Device, mut, mut->cursor, &req);
            AppleIspDirectRingDoorbell(Device, mut);
        }
        (VOID)AppleIspDirectPollGpio("T6000", s->Gpio, 0u, NTASI_ISP_FW_MAGIC_ALIVE, 500u);
    }

    if (s->Mbox)
        AppleIspWr32(s->Mbox, T6000_MBOX_IRQ_ENABLE, 0u);
    if (s->Gpio)
        AppleIspWr32(s->Gpio, 4u, NTASI_ISP_FW_MARKER_IRQ_TEARDOWN);

    if (s->CoprocStarted && s->Coproc) {
        for (ULONG i = 0u; i < 200u; ++i) {
            if ((AppleIspRd32(s->Coproc, T6000_COPROC_STATUS) & T6000_COPROC_IN_WFI) != 0u)
                break;
            AppleIspDelayMs(1);
        }
        s->CoprocStarted = FALSE;
    }

    if (s->PmgrSubUp && s->Pmgr) {
        for (ULONG i = RTL_NUMBER_OF(g_T6000SubDomains); i > 0u; --i) {
            (VOID)AppleIspDirectPmgrSet("T6000", s->Pmgr, g_T6000SubDomains[i - 1u],
                                        NTASI_ISP_PMGR_PS_PWRGATE);
        }
        s->PmgrSubUp = FALSE;
    }

    AppleIspDirectStreamRelease(Device);
    for (ULONG i = 0u; i < Device->SharedSurfaceCount; ++i) {
        AppleIspDirectSurfaceDestroy(Device, &Device->SharedSurface[i]);
        AppleIspDirectFreeChunkList(&s->SharedChunks[i]);
    }
    Device->SharedSurfaceCount = 0u;
    s->SharedReleasedCount = 0u;
    RtlZeroMemory(s->SharedReleased, sizeof(s->SharedReleased));
    AppleIspDirectSurfaceDestroy(Device, &Device->ExtraSurface);
    AppleIspDirectFreeChunkList(&s->ExtraChunks);
    AppleIspDirectSurfaceDestroy(Device, &Device->DataSurface);
    AppleIspDirectSurfaceDestroy(Device, &Device->IpcSurface);
    Device->CommandBlock = NULL;
    Device->CommandIova = 0ULL;

    T6000DartDeactivateAndFree(s);

    if (s->PmgrSysUp && s->Pmgr) {
        (VOID)AppleIspDirectPmgrSet("T6000", s->Pmgr, T6000_PS_ISP_SYS, NTASI_ISP_PMGR_PS_PWRGATE);
        s->PmgrSysUp = FALSE;
    }
    if (s->PmgrSensUp && s->Pmgr) {
        (VOID)AppleIspDirectPmgrSet("T6000", s->Pmgr, T6000_PS_ISPSENS0, NTASI_ISP_PMGR_PS_PWRGATE);
        s->PmgrSensUp = FALSE;
    }

    if (s->FwDataMap && s->PristineData) {
        RtlCopyMemory(s->FwDataMap, s->PristineData, s->PristineDataSize);
        __dsb(_ARM64_BARRIER_SY);
    }
}

/* ----------------------------------------------------- Backend Descriptor */

const NTASI_ISP_DIRECT_BACKEND g_AppleIspBackendT6000 = {
    .Name                    = "T6000",
    .ChipId                  = 0x6000u,
    .AdtMapBytes             = APPLE_ADT_MAP_BYTES_LARGE,
    .DefaultPlatformId       = NTASI_ISP_J316S_PLATFORM_ID,
    .FwIovaMask              = 0xffffffffULL,
    .CoprocStatusOff         = T6000_COPROC_STATUS,
    .MboxIrqIntOff           = T6000_MBOX_IRQ_INT,
    .Mbox2DoorbellOff        = T6000_MBOX2_DOORBELL,
    .Mbox2AckOff             = T6000_MBOX2_ACK,
    .MetaPoolType            = NTASI_ISP_POOL_TYPE_META,
    .CapMetaPoolType         = 0u,
    .RenderedPoolType        = NTASI_ISP_POOL_TYPE_RENDERED,
    .MetaStride              = NTASI_ISP_T6000_META_STRIDE,
    .CapMetaBuffers          = 0u,
    .CapMetaStride           = 0u,
    .HasCapMeta              = FALSE,
    .DeferFramesUntilStart   = FALSE,
    .RequirePmgrSubUpForMbox = TRUE,
    .Detect                  = AppleIspT6000Detect,
    .MapResources            = AppleIspT6000MapResources,
    .UnmapResources          = AppleIspT6000UnmapResources,
    .IsrAck                  = AppleIspT6000IsrAck,
    .WdtKick                 = NULL,
    .DartMapRange            = T6000DartMapRange,
    .DartUnmapRange          = T6000DartUnmapRange,
    .DartFlushSid0           = T6000DartFlushSid0,
    .DartCaptureErrors       = T6000DartCaptureErrors,
    .Bring                   = AppleIspT6000Bring,
    .Teardown                = AppleIspT6000Teardown,
    .ConfigureCapture        = AppleIspT6000ConfigureCapture,
};
