/* SPDX-License-Identifier: MIT */
/*
 * AppleDpAudioSio.c -- T6000 SIO coprocessor bring-up, SID-0-only DART
 * translation tables (isolated from AppleMcaAudio SID 2), RTKit IPC,
 * cyclic DMA engine, and \Device\AppleDisplayExt audio link client.
 *
 * Derived from dual-licensed (GPL-2.0-only OR MIT) Asahi Linux
 * drivers/dma/apple-sio.c and MIT-licensed aura/src/sio.c.
 */
#include "AppleDpAudio.h"

/* T6000 DART registers (SID 0 ONLY -- NEVER touch CONFIG/LOCK or SID 2!) */
#define DPA_DART_TLBCMD      0x0020u
#define DPA_DART_TLBSEL      0x0034u
#define DPA_DART_ERROR       0x0040u
#define DPA_DART_STRENON     0x00FCu
#define DPA_DART_TCR(sid)    (0x0100u + 4u * (sid))
#define DPA_DART_TTBR(sid,i) (0x0200u + 16u * (sid) + 4u * (i))
#define DPA_DART_TLB_BUSY    (1u << 2)
#define DPA_DART_TLB_FLUSH   (1u << 20)
#define DPA_DART_TCR_XLATE   (1u << 7)
#define DPA_DART_TTBR_VALID  (1u << 31)
#define DPA_DART_SID0_MASK   (1u << 0)

#define DPA_PMGR_TARGET_MASK 0x0000000Fu
#define DPA_PMGR_ACTUAL_MASK 0x000000F0u
#define DPA_PMGR_PS_ACTIVE   0xFu

static __forceinline uint32_t DpaRd32(PUCHAR Base, uint32_t Off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(Base + Off));
}

static __forceinline VOID DpaWr32(PUCHAR Base, uint32_t Off, uint32_t Val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(Base + Off), Val);
}

static __forceinline uint64_t DpaRd64(PUCHAR Base, uint32_t Off)
{
    uint32_t Lo = READ_REGISTER_ULONG((volatile ULONG *)(Base + Off));
    uint32_t Hi = READ_REGISTER_ULONG((volatile ULONG *)(Base + Off + 4u));
    return (uint64_t)Lo | ((uint64_t)Hi << 32);
}

static __forceinline VOID DpaWr64(PUCHAR Base, uint32_t Off, uint64_t Val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(Base + Off), (uint32_t)(Val & 0xFFFFFFFFu));
    WRITE_REGISTER_ULONG((volatile ULONG *)(Base + Off + 4u), (uint32_t)(Val >> 32));
}

static VOID DpaSleepMs(ULONG Ms)
{
    LARGE_INTEGER Int;
    Int.QuadPart = -((LONGLONG)Ms * 10000LL);
    KeDelayExecutionThread(KernelMode, FALSE, &Int);
}

static uint64_t DpaAlignUp64(uint64_t V, uint64_t A)
{
    return (V + (A - 1u)) & ~(A - 1u);
}

static uint64_t DpaAlignDown64(uint64_t V, uint64_t A)
{
    return V & ~(A - 1u);
}

static NTSTATUS DpaAllocContig16k(_In_ size_t Size, _Out_ DPA_CONTIG_BUF *Out)
{
    PHYSICAL_ADDRESS Low = { 0 };
    PHYSICAL_ADDRESS High;
    PHYSICAL_ADDRESS Boundary = { 0 };
    size_t Rounded;
    size_t RawSize;
    uint8_t *RawVa;
    uint64_t RawPa;
    uint64_t AlignedPa;
    size_t Delta;

    RtlZeroMemory(Out, sizeof(*Out));
    High.QuadPart = -1LL;
    Rounded = (size_t)DpaAlignUp64(Size, DPA_DART_PAGE_SIZE);
    if (Rounded == 0u) Rounded = DPA_DART_PAGE_SIZE;
    RawSize = Rounded + DPA_DART_PAGE_SIZE;

    RawVa = (uint8_t *)MmAllocateContiguousMemorySpecifyCache(
        RawSize, Low, High, Boundary, MmNonCached);
    if (RawVa == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(RawVa, RawSize);
    RawPa = (uint64_t)MmGetPhysicalAddress(RawVa).QuadPart;
    AlignedPa = DpaAlignUp64(RawPa, DPA_DART_PAGE_SIZE);
    Delta = (size_t)(AlignedPa - RawPa);

    Out->RawVa = RawVa;
    Out->RawSize = RawSize;
    Out->CpuVa = RawVa + Delta;
    Out->PhysAddr = AlignedPa;
    Out->Size = Rounded;
    return STATUS_SUCCESS;
}

static VOID DpaFreeContig(_Inout_ DPA_CONTIG_BUF *Buf)
{
    if (Buf->RawVa != NULL) {
        MmFreeContiguousMemory(Buf->RawVa);
    }
    RtlZeroMemory(Buf, sizeof(*Buf));
}

/* -------------------------------------------------------------------------
 * ADT discovery (read-only walk of /arm-io/sio)
 * ------------------------------------------------------------------------- */

typedef struct _DPA_ADT_WALK_CTX {
    DPA_ADT_CACHE         *Cache;
    APPLE_ADT_ARMIO_RANGE  Ranges[APPLE_ADT_MAX_ARMIO_RANGES];
    uint32_t               RangeCount;
} DPA_ADT_WALK_CTX;

static int DpaAdtCallback(
    const char *const *path,
    const uint32_t *pathLen,
    uint32_t depth,
    const char *propName,
    const uint8_t *propVal,
    uint32_t propSize,
    uint32_t propRawSize,
    void *userCtx)
{
    DPA_ADT_WALK_CTX *wc = (DPA_ADT_WALK_CTX *)userCtx;
    DPA_ADT_CACHE *c = wc->Cache;
    UNREFERENCED_PARAMETER(propRawSize);

    if (depth == 1u && AppleAdtStrEq(path[1], pathLen[1], "arm-io") &&
        AppleAdtStrEq(propName, 32u, "ranges") && propSize >= 24u) {
        wc->RangeCount = AppleAdtParseArmIoRanges(
            propVal, propSize, wc->Ranges, APPLE_ADT_MAX_ARMIO_RANGES);
        return 1;
    }

    if (depth == 2u && AppleAdtStrEq(path[1], pathLen[1], "arm-io") &&
        AppleAdtStrEq(path[2], pathLen[2], "sio")) {
        if (AppleAdtStrEq(propName, 32u, "reg") && propSize >= 16u) {
            uint64_t Bus = AppleAdtRd64(propVal);
            uint64_t Sz  = AppleAdtRd64(propVal + 8u);
            if (Sz >= 0x4000u) {
                c->SioPa = AppleAdtTranslateArmIoAddr(wc->Ranges, wc->RangeCount, Bus, Sz);
                c->SioSize = (Sz > 0x8000u) ? 0x8000u : (uint32_t)Sz;
                c->SioMboxPa = c->SioPa + 0x8000u;
                c->SioMboxSize = 0x4000u;
            }
        } else if (AppleAdtStrEq(propName, 32u, "segment-ranges") && propSize >= 32u) {
            uint32_t n = propSize / 32u;
            uint32_t i;
            if (n > DPA_MAX_ADT_SEGS) n = DPA_MAX_ADT_SEGS;
            c->SegCount = n;
            for (i = 0u; i < n; i++) {
                const uint8_t *r = propVal + (size_t)i * 32u;
                c->Segs[i].Phys  = AppleAdtRd64(r + 0u);
                c->Segs[i].Iova  = AppleAdtRd64(r + 8u);
                c->Segs[i].Remap = AppleAdtRd64(r + 16u);
                c->Segs[i].Size  = AppleAdtRd32(r + 24u);
                c->Segs[i].Flags = AppleAdtRd32(r + 28u);
            }
        } else if (AppleAdtStrEq(propName, 32u, "asio-ascwrap-tunables")) {
            if (propSize <= DPA_MAX_ADT_BLOB) {
                if (propSize > 0u) RtlCopyMemory(c->Tunables, propVal, propSize);
                c->TunablesLen = propSize;
            }
        } else if (AppleAdtStrEq(propName, 32u, "map-range")) {
            if (propSize <= DPA_MAX_ADT_BLOB) {
                if (propSize > 0u) RtlCopyMemory(c->MapRange, propVal, propSize);
                c->MapRangeLen = propSize;
            }
        } else if (AppleAdtStrEq(propName, 32u, "dmashim")) {
            if (propSize <= DPA_MAX_ADT_BLOB) {
                if (propSize > 0u) RtlCopyMemory(c->DmaShim, propVal, propSize);
                c->DmaShimLen = propSize;
            }
        } else if (AppleAdtStrEq(propName, 32u, "device-type")) {
            if (propSize <= DPA_MAX_ADT_BLOB) {
                if (propSize > 0u) RtlCopyMemory(c->DeviceType, propVal, propSize);
                c->DeviceTypeLen = propSize;
            }
        }
    }
    return 1;
}

static NTSTATUS DpaScanAdt(_Inout_ PDPA_DEVICE_CONTEXT Ctx)
{
    PHYSICAL_ADDRESS AdtPa;
    const uint8_t *Probe;
    uint32_t ChipId = 0u;
    uint32_t FullSize;
    const uint8_t *Full;
    DPA_ADT_WALK_CTX *wc;

    RtlZeroMemory(&Ctx->Adt, sizeof(Ctx->Adt));
    Ctx->Adt.SioPa       = DPA_T6000_SIO_PA;
    Ctx->Adt.SioSize     = DPA_T6000_SIO_SIZE;
    Ctx->Adt.SioMboxPa   = DPA_T6000_SIO_MBOX_PA;
    Ctx->Adt.SioMboxSize = DPA_T6000_SIO_MBOX_SIZE;
    Ctx->Adt.Dart0Pa     = DPA_T6000_SIO_DART0_PA;
    Ctx->Adt.Dart1Pa     = DPA_T6000_SIO_DART1_PA;
    Ctx->Adt.PmgrPa      = NTASI_DPA_T6000_PMGR_BASE;

#if defined(_M_ARM64)
    {
        uint64_t Mmfr0 = (uint64_t)_ReadStatusReg(ARM64_SYSREG(3, 0, 0, 7, 0));
        AdtPa.QuadPart = (LONGLONG)AppleAdtAuraEl2PaFromMmfr0(Mmfr0);
    }
#else
    AdtPa.QuadPart = (LONGLONG)APPLE_ADT_AURA_EL2_PA;
#endif
    Probe = (const uint8_t *)MmMapIoSpaceEx(AdtPa, APPLE_ADT_PROBE_BYTES, PAGE_READONLY);
    if (Probe != NULL) {
        ChipId = AppleAdtDetectChipId(Probe, APPLE_ADT_PROBE_BYTES);
        MmUnmapIoSpace((PVOID)Probe, APPLE_ADT_PROBE_BYTES);
    }
    if (ChipId == 0u) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    Ctx->Adt.ChipId = ChipId;
    if (ChipId != 0x6000u && ChipId != 0x6001u && ChipId != 0x6002u) {
        Ctx->DiagDetail = ChipId;
        return STATUS_NOT_SUPPORTED;
    }

    FullSize = AppleAdtMapBytesForChip(ChipId);
    Full = (const uint8_t *)MmMapIoSpaceEx(AdtPa, FullSize, PAGE_READONLY);
    if (Full == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    wc = (DPA_ADT_WALK_CTX *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*wc), DPA_TAG);
    if (wc == NULL) {
        MmUnmapIoSpace((PVOID)Full, FullSize);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(wc, sizeof(*wc));
    wc->Cache = &Ctx->Adt;
    (VOID)AppleAdtWalkProps(Full, FullSize, DpaAdtCallback, wc);
    ExFreePoolWithTag(wc, DPA_TAG);
    MmUnmapIoSpace((PVOID)Full, FullSize);

    if (Ctx->Adt.SegCount == 0u) {
        return STATUS_NOT_FOUND;
    }
    return STATUS_SUCCESS;
}

/* -------------------------------------------------------------------------
 * PMGR power-on ONLY (never power off shared domains!)
 * ------------------------------------------------------------------------- */

static NTSTATUS DpaPmgrPowerOn(_In_ PDPA_DEVICE_CONTEXT Ctx, _In_ uint32_t Off)
{
    uint32_t Val;
    ULONG i;

    if (Ctx->PmgrBase == NULL) return STATUS_INVALID_DEVICE_STATE;
    Val = DpaRd32(Ctx->PmgrBase, Off);
    if ((Val & DPA_PMGR_TARGET_MASK) == DPA_PMGR_PS_ACTIVE &&
        ((Val & DPA_PMGR_ACTUAL_MASK) >> 4) == DPA_PMGR_PS_ACTIVE) {
        return STATUS_SUCCESS;
    }
    Val = (Val & ~DPA_PMGR_TARGET_MASK) | DPA_PMGR_PS_ACTIVE;
    DpaWr32(Ctx->PmgrBase, Off, Val);
    KeMemoryBarrier();
    for (i = 0u; i < 10000u; i++) {
        Val = DpaRd32(Ctx->PmgrBase, Off);
        if (((Val & DPA_PMGR_ACTUAL_MASK) >> 4) == DPA_PMGR_PS_ACTIVE) {
            return STATUS_SUCCESS;
        }
        KeStallExecutionProcessor(1u);
    }
    Ctx->DiagDetail = Off;
    return STATUS_IO_TIMEOUT;
}

/* -------------------------------------------------------------------------
 * T6000 sio_dart SID 0 page tables (strictly isolated from SID 2!)
 * ------------------------------------------------------------------------- */

static NTSTATUS DpaDartFlushSid0Bank(_In_ PUCHAR Bank)
{
    ULONG Wait;
    for (Wait = 0u; Wait < 2000u; Wait++) {
        if ((DpaRd32(Bank, DPA_DART_TLBCMD) & DPA_DART_TLB_BUSY) == 0u) break;
        KeStallExecutionProcessor(1u);
    }
    if (Wait == 2000u) return STATUS_IO_TIMEOUT;
    DpaWr32(Bank, DPA_DART_TLBSEL, DPA_DART_SID0_MASK);
    DpaWr32(Bank, DPA_DART_TLBCMD, DPA_DART_TLB_FLUSH);
    for (Wait = 0u; Wait < 2000u; Wait++) {
        if ((DpaRd32(Bank, DPA_DART_TLBCMD) & DPA_DART_TLB_BUSY) == 0u) return STATUS_SUCCESS;
        KeStallExecutionProcessor(1u);
    }
    return STATUS_IO_TIMEOUT;
}

static VOID DpaDartFlushSid0(_In_ PDPA_DEVICE_CONTEXT Ctx)
{
    KeMemoryBarrier();
    if (Ctx->Dart0Base != NULL) (VOID)DpaDartFlushSid0Bank(Ctx->Dart0Base);
    if (Ctx->Dart1Base != NULL) (VOID)DpaDartFlushSid0Bank(Ctx->Dart1Base);
}

static NTSTATUS DpaDartGetOrAllocL2(
    _Inout_ PDPA_DEVICE_CONTEXT Ctx,
    _In_ uint32_t L1Idx,
    _Out_ uint64_t **OutL2Va)
{
    uint32_t i;
    uint64_t Encoded = 0u;
    uint64_t *L1 = (uint64_t *)Ctx->L1Table.CpuVa;
    NTSTATUS St;

    for (i = 0u; i < Ctx->L2Count; i++) {
        if (Ctx->L2Tables[i].Valid && Ctx->L2Tables[i].L1Index == L1Idx) {
            *OutL2Va = (uint64_t *)Ctx->L2Tables[i].Buf.CpuVa;
            return STATUS_SUCCESS;
        }
    }
    if (Ctx->L2Count >= DPA_MAX_L2_TABLES) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    St = DpaAllocContig16k(DPA_DART_PAGE_SIZE, &Ctx->L2Tables[Ctx->L2Count].Buf);
    if (!NT_SUCCESS(St)) return St;

    if (ntasi_dart_pte_encode(&ntasi_dart_params_t6000,
                              Ctx->L2Tables[Ctx->L2Count].Buf.PhysAddr,
                              0u, &Encoded) != NTASI_DART_OK) {
        DpaFreeContig(&Ctx->L2Tables[Ctx->L2Count].Buf);
        return STATUS_INVALID_ADDRESS;
    }
    L1[L1Idx] = (Encoded & ntasi_dart_params_t6000.offset_mask) | NTASI_DART_PTE_VALID;
    Ctx->L2Tables[Ctx->L2Count].L1Index = L1Idx;
    Ctx->L2Tables[Ctx->L2Count].Valid = TRUE;
    *OutL2Va = (uint64_t *)Ctx->L2Tables[Ctx->L2Count].Buf.CpuVa;
    Ctx->L2Count++;
    return STATUS_SUCCESS;
}

static NTSTATUS DpaDartMapRange(
    _Inout_ PDPA_DEVICE_CONTEXT Ctx,
    _In_ uint64_t Iova,
    _In_ uint64_t Phys,
    _In_ uint64_t Size)
{
    uint64_t Off;
    if (((Iova | Phys | Size) & (DPA_DART_PAGE_SIZE - 1u)) != 0u) {
        return STATUS_INVALID_PARAMETER;
    }
    for (Off = 0u; Off < Size; Off += DPA_DART_PAGE_SIZE) {
        uint64_t CurIova = Iova + Off;
        uint64_t CurPa = Phys + Off;
        uint32_t L1Idx = (uint32_t)(CurIova >> 25);
        uint32_t L2Idx = (uint32_t)((CurIova >> 14) & 0x7FFu);
        uint64_t *L2 = NULL;
        uint64_t Pte = 0u;
        NTSTATUS St;

        if (L1Idx >= 2048u) return STATUS_INVALID_ADDRESS;
        St = DpaDartGetOrAllocL2(Ctx, L1Idx, &L2);
        if (!NT_SUCCESS(St)) return St;
        if (ntasi_dart_pte_encode(&ntasi_dart_params_t6000, CurPa, 0u, &Pte) != NTASI_DART_OK) {
            return STATUS_INVALID_ADDRESS;
        }
        L2[L2Idx] = Pte;
    }
    return STATUS_SUCCESS;
}

static BOOLEAN DpaOverlapsSegs(_In_ const DPA_ADT_CACHE *Adt, _In_ uint64_t Base, _In_ uint64_t Size)
{
    uint32_t i;
    uint64_t End = Base + Size;
    for (i = 0u; i < Adt->SegCount; i++) {
        uint64_t sBase = DpaAlignDown64(Adt->Segs[i].Remap, DPA_DART_PAGE_SIZE);
        uint64_t sEnd = DpaAlignUp64(Adt->Segs[i].Remap + Adt->Segs[i].Size, DPA_DART_PAGE_SIZE);
        if (Base < sEnd && End > sBase) {
            return TRUE;
        }
    }
    return FALSE;
}

static NTSTATUS DpaDartInstallBank(_In_ PUCHAR Bank, _In_ uint32_t Ttbr0, _Out_ uint32_t *OutErr)
{
    uint32_t Stren;
    NTSTATUS St;

    Stren = DpaRd32(Bank, DPA_DART_STRENON);
    DpaWr32(Bank, DPA_DART_STRENON, Stren & ~DPA_DART_SID0_MASK);
    DpaWr32(Bank, DPA_DART_TCR(0), 0u);
    *OutErr = DpaRd32(Bank, DPA_DART_ERROR);
    DpaWr32(Bank, DPA_DART_TTBR(0, 0), Ttbr0);
    DpaWr32(Bank, DPA_DART_TTBR(0, 1), 0u);
    DpaWr32(Bank, DPA_DART_TTBR(0, 2), 0u);
    DpaWr32(Bank, DPA_DART_TTBR(0, 3), 0u);
    KeMemoryBarrier();
    DpaWr32(Bank, DPA_DART_TCR(0), DPA_DART_TCR_XLATE);
    St = DpaDartFlushSid0Bank(Bank);
    if (!NT_SUCCESS(St)) return St;

    Stren = DpaRd32(Bank, DPA_DART_STRENON);
    DpaWr32(Bank, DPA_DART_STRENON, Stren | DPA_DART_SID0_MASK);
    KeMemoryBarrier();
    if (DpaRd32(Bank, DPA_DART_TCR(0)) != DPA_DART_TCR_XLATE ||
        DpaRd32(Bank, DPA_DART_TTBR(0, 0)) != Ttbr0 ||
        (DpaRd32(Bank, DPA_DART_STRENON) & DPA_DART_SID0_MASK) == 0u) {
        return STATUS_DEVICE_HARDWARE_ERROR;
    }
    return STATUS_SUCCESS;
}

static VOID DpaDartUninstallSid0(_Inout_ PDPA_DEVICE_CONTEXT Ctx)
{
    uint32_t b;
    PUCHAR Banks[2] = { Ctx->Dart0Base, Ctx->Dart1Base };
    for (b = 0u; b < 2u; b++) {
        if (Banks[b] != NULL) {
            uint32_t Stren = DpaRd32(Banks[b], DPA_DART_STRENON);
            DpaWr32(Banks[b], DPA_DART_STRENON, Stren & ~DPA_DART_SID0_MASK);
            DpaWr32(Banks[b], DPA_DART_TCR(0), 0u);
            DpaWr32(Banks[b], DPA_DART_TTBR(0, 0), 0u);
            DpaWr32(Banks[b], DPA_DART_TTBR(0, 1), 0u);
            DpaWr32(Banks[b], DPA_DART_TTBR(0, 2), 0u);
            DpaWr32(Banks[b], DPA_DART_TTBR(0, 3), 0u);
            (VOID)DpaDartFlushSid0Bank(Banks[b]);
        }
    }
    Ctx->DartInstalled = FALSE;
}

/* -------------------------------------------------------------------------
 * ASC + RTKit callbacks
 * ------------------------------------------------------------------------- */

static uint32_t DpaAscCpuRead32(void *Opaque, uint32_t Offset)
{
    PDPA_DEVICE_CONTEXT Ctx = (PDPA_DEVICE_CONTEXT)Opaque;
    return DpaRd32(Ctx->SioBase, Offset);
}

static void DpaAscCpuWrite32(void *Opaque, uint32_t Offset, uint32_t Value)
{
    PDPA_DEVICE_CONTEXT Ctx = (PDPA_DEVICE_CONTEXT)Opaque;
    DpaWr32(Ctx->SioBase, Offset, Value);
}

static uint32_t DpaAscMboxRead32(void *Opaque, uint32_t Offset)
{
    PDPA_DEVICE_CONTEXT Ctx = (PDPA_DEVICE_CONTEXT)Opaque;
    return DpaRd32(Ctx->MboxBase, Offset);
}

static uint64_t DpaAscMboxRead64(void *Opaque, uint32_t Offset)
{
    PDPA_DEVICE_CONTEXT Ctx = (PDPA_DEVICE_CONTEXT)Opaque;
    return DpaRd64(Ctx->MboxBase, Offset);
}

static void DpaAscMboxWrite64(void *Opaque, uint32_t Offset, uint64_t Value)
{
    PDPA_DEVICE_CONTEXT Ctx = (PDPA_DEVICE_CONTEXT)Opaque;
    DpaWr64(Ctx->MboxBase, Offset, Value);
}

static void DpaAscMboxWritePair(void *Opaque, uint32_t Offset, uint64_t Lo, uint64_t Hi)
{
    PDPA_DEVICE_CONTEXT Ctx = (PDPA_DEVICE_CONTEXT)Opaque;
    DpaWr64(Ctx->MboxBase, Offset, Lo);
    DpaWr64(Ctx->MboxBase, Offset + 8u, Hi);
}

static void DpaAscService(void *Opaque)
{
    UNREFERENCED_PARAMETER(Opaque);
    KeStallExecutionProcessor(1u);
}

static void DpaRtkitPollIdle(void *Opaque)
{
    UNREFERENCED_PARAMETER(Opaque);
    KeStallExecutionProcessor(5u);
}

static int DpaRtkitAllocShared(void *Opaque, uint8_t Endpoint, size_t Size,
                               struct ntasi_rtkit_shared_buffer *Out)
{
    PDPA_DEVICE_CONTEXT Ctx = (PDPA_DEVICE_CONTEXT)Opaque;
    size_t Rounded = (size_t)DpaAlignUp64(Size, DPA_DART_PAGE_SIZE);
    uint64_t Iova;
    DPA_CONTIG_BUF *Slot;
    NTSTATUS St;

    UNREFERENCED_PARAMETER(Endpoint);
    if (Ctx->RtkitBufCount >= ARRAYSIZE(Ctx->RtkitBufs) ||
        Ctx->RtkitPoolCursor + Rounded > Ctx->RtkitPoolEnd) {
        return -1;
    }
    Slot = &Ctx->RtkitBufs[Ctx->RtkitBufCount];
    St = DpaAllocContig16k(Rounded, Slot);
    if (!NT_SUCCESS(St)) return -1;

    Iova = Ctx->RtkitPoolCursor;
    St = DpaDartMapRange(Ctx, Iova, Slot->PhysAddr, Rounded);
    if (!NT_SUCCESS(St)) {
        DpaFreeContig(Slot);
        return -1;
    }
    Slot->Iova = Iova;
    Ctx->RtkitPoolCursor += Rounded;
    Ctx->RtkitBufCount++;
    DpaDartFlushSid0(Ctx);

    Out->cpu_address = Slot->CpuVa;
    Out->device_address = Iova;
    Out->size = Rounded;
    return 0;
}

static void DpaRtkitReleaseShared(void *Opaque, uint8_t Endpoint,
                                  struct ntasi_rtkit_shared_buffer *Buf)
{
    UNREFERENCED_PARAMETER(Opaque);
    UNREFERENCED_PARAMETER(Endpoint);
    UNREFERENCED_PARAMETER(Buf);
    /* Freed cleanly during DpaSioTearDown after SIO CPU stops. */
}

static void DpaRtkitCrashed(void *Opaque,
                            const struct ntasi_rtkit_shared_buffer *Crashlog)
{
    PDPA_DEVICE_CONTEXT Ctx = (PDPA_DEVICE_CONTEXT)Opaque;
    UNREFERENCED_PARAMETER(Crashlog);
    Ctx->LastError = -999;
    Ctx->SioBooted = FALSE;
}

/* -------------------------------------------------------------------------
 * SIO EP 0x20 tag management and message pump
 * ------------------------------------------------------------------------- */

static int DpaSioAllocTag(_Inout_ PDPA_DEVICE_CONTEXT Ctx)
{
    int i;
    int tag = (Ctx->LastTag % (NTASI_SIO_NTAGS - 1u)) + 1;
    for (i = 0; i < (int)(NTASI_SIO_NTAGS - 1u); i++) {
        if ((Ctx->TagAllocated & (1u << tag)) == 0u) {
            Ctx->TagAllocated |= (1u << tag);
            Ctx->LastTag = (uint8_t)tag;
            RtlZeroMemory(&Ctx->Tags[tag], sizeof(Ctx->Tags[tag]));
            Ctx->Tags[tag].InUse = TRUE;
            return tag;
        }
        tag = (tag % (NTASI_SIO_NTAGS - 1u)) + 1;
    }
    return -1;
}

static VOID DpaSioFreeTag(_Inout_ PDPA_DEVICE_CONTEXT Ctx, _In_ uint8_t Tag)
{
    if (Tag < NTASI_SIO_NTAGS) {
        Ctx->TagAllocated &= ~(1u << Tag);
        RtlZeroMemory(&Ctx->Tags[Tag], sizeof(Ctx->Tags[Tag]));
    }
}

static VOID DpaFlushPendingNotifies(_Inout_ PDPA_DEVICE_CONTEXT Ctx)
{
    DPA_PACKET_NOTIFY Local[DPA_MAX_PENDING_NOTIFIES];
    uint32_t Count = 0u;
    uint32_t i;

    WdfSpinLockAcquire(Ctx->StreamLock);
    if (Ctx->PendingNotifyCount > 0u) {
        Count = Ctx->PendingNotifyCount;
        if (Count > DPA_MAX_PENDING_NOTIFIES) Count = DPA_MAX_PENDING_NOTIFIES;
        RtlCopyMemory(Local, Ctx->PendingNotifies, (size_t)Count * sizeof(Local[0]));
        Ctx->PendingNotifyCount = 0u;
    }
    WdfSpinLockRelease(Ctx->StreamLock);

    for (i = 0u; i < Count; i++) {
        (VOID)AcxRtStreamNotifyPacketComplete(Local[i].Stream, Local[i].Packet, Local[i].Qpc);
        WdfObjectDereference(Local[i].Stream);
    }
}

static VOID DpaSioFillAndIssueLocked(_Inout_ PDPA_DEVICE_CONTEXT Ctx);

static VOID DpaSioHandleMsg(_Inout_ PDPA_DEVICE_CONTEXT Ctx, _In_ uint64_t RawMsg)
{
    struct ntasi_sio_msg_fields f = ntasi_sio_msg_unpack(RawMsg);

    switch (f.type) {
    case NTASI_SIO_MSG_STARTED:
        Ctx->SioProtocol = f.data;
        f.type = NTASI_SIO_MSG_ACK;
        /* fallthrough */
    case NTASI_SIO_MSG_ACK:
    case NTASI_SIO_MSG_NACK:
        if (f.tag < NTASI_SIO_NTAGS && Ctx->Tags[f.tag].InUse) {
            if (Ctx->Tags[f.tag].IsIssue) {
                BOOLEAN ok = (f.type == NTASI_SIO_MSG_ACK);
                DpaSioFreeTag(Ctx, f.tag);
                WdfSpinLockAcquire(Ctx->StreamLock);
                Ctx->IssuePending = FALSE;
                if (ok && (Ctx->StreamActive || Ctx->ToneActive) && !Ctx->Terminating) {
                    Ctx->NextPeriod = (Ctx->NextPeriod + 1u) % DPA_RING_PERIOD_COUNT;
                    Ctx->NInflight++;
                    DpaSioFillAndIssueLocked(Ctx);
                } else if (!ok) {
                    Ctx->NackCount++;
                }
                WdfSpinLockRelease(Ctx->StreamLock);
                DpaFlushPendingNotifies(Ctx);
            } else {
                Ctx->Tags[f.tag].Acked = (f.type == NTASI_SIO_MSG_ACK);
                Ctx->Tags[f.tag].Data = f.data;
                Ctx->Tags[f.tag].Done = TRUE;
            }
        }
        break;

    case NTASI_SIO_MSG_REPORT:
        WdfSpinLockAcquire(Ctx->StreamLock);
        Ctx->ReportCount++;
        if (Ctx->NInflight > 0u) Ctx->NInflight--;
        if (Ctx->ToneActive && !Ctx->Terminating && Ctx->ToneRemainingPeriods > 0u) {
            Ctx->ToneRemainingPeriods--;
            if (Ctx->ToneRemainingPeriods == 0u) {
                Ctx->Terminating = TRUE;
            }
        }
        if ((Ctx->StreamActive || Ctx->ToneActive) && !Ctx->Terminating) {
            DpaSioFillAndIssueLocked(Ctx);
        }
        WdfSpinLockRelease(Ctx->StreamLock);
        DpaFlushPendingNotifies(Ctx);
        break;

    default:
        break;
    }
}

static VOID DpaSioPumpOnce(_Inout_ PDPA_DEVICE_CONTEXT Ctx)
{
    uint32_t i;
    for (i = 0u; i < 64u; i++) {
        struct ntasi_asc_message AppMsg;
        int Rc = ntasi_rtkit_runtime_service(&Ctx->Rtkit, &AppMsg);
        if (Rc == NTASI_RTKIT_RUNTIME_NO_MESSAGE) break;
        if (Rc == NTASI_RTKIT_RUNTIME_APP_MESSAGE && AppMsg.endpoint == NTASI_SIO_EP) {
            DpaSioHandleMsg(Ctx, AppMsg.payload);
        } else if (Rc < 0) {
            Ctx->LastError = Rc;
            break;
        }
    }
}

static NTSTATUS DpaSioCall(
    _Inout_ PDPA_DEVICE_CONTEXT Ctx,
    _In_ uint8_t SioEp,
    _In_ uint8_t Type,
    _In_ uint8_t Param,
    _In_ uint32_t Data,
    _In_ ULONG TimeoutMs)
{
    int Tag = DpaSioAllocTag(Ctx);
    uint64_t Msg;
    int Rc;
    ULONG Waited = 0u;

    if (Tag < 0) return STATUS_DEVICE_BUSY;
    Msg = ntasi_sio_msg_pack(SioEp, (uint8_t)Tag, Type, Param, Data);
    Rc = ntasi_rtkit_runtime_send_application(&Ctx->Rtkit, NTASI_SIO_EP, Msg);
    if (Rc != NTASI_RTKIT_RUNTIME_OK) {
        DpaSioFreeTag(Ctx, (uint8_t)Tag);
        Ctx->LastError = Rc;
        return STATUS_IO_DEVICE_ERROR;
    }

    while (!Ctx->Tags[Tag].Done && Waited < TimeoutMs * 10u) {
        DpaSioPumpOnce(Ctx);
        if (Ctx->Tags[Tag].Done) break;
        KeStallExecutionProcessor(100u);
        Waited++;
    }
    if (!Ctx->Tags[Tag].Done) {
        DpaSioFreeTag(Ctx, (uint8_t)Tag);
        return STATUS_IO_TIMEOUT;
    }
    {
        BOOLEAN Acked = Ctx->Tags[Tag].Acked;
        DpaSioFreeTag(Ctx, (uint8_t)Tag);
        return Acked ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
    }
}

/* Called with Ctx->StreamLock held! */
static VOID DpaSioFillAndIssueLocked(_Inout_ PDPA_DEVICE_CONTEXT Ctx)
{
    if (Ctx->IssuePending) {
        return;
    }
    while (Ctx->NInflight < NTASI_SIO_MAX_NINFLIGHT &&
           !Ctx->Terminating &&
           (Ctx->StreamActive || Ctx->ToneActive)) {
        uint32_t SlotIdx = Ctx->NextPeriod % DPA_RING_PERIOD_COUNT;
        uint32_t DescIdx = Ctx->NextDesc % NTASI_SIO_MAX_DESC_SLOTS;
        uint8_t *Dst = Ctx->RingBuf.CpuVa + (size_t)SlotIdx * DPA_RING_SLOT_BYTES;
        uint64_t Iova = Ctx->RingBuf.Iova + (uint64_t)SlotIdx * DPA_RING_SLOT_BYTES;
        struct ntasi_sio_coproc_desc *Descs =
            (struct ntasi_sio_coproc_desc *)(Ctx->ShmemBuf.CpuVa + NTASI_SIO_SHMEM_DESC_OFFSET);
        int Tag;
        uint64_t Msg;
        int Rc;

        if (Ctx->ToneActive) {
            if (Ctx->SampleBits == 16u) {
                ntasi_dpaud_gen_tone_s16((int16_t *)Dst, Ctx->PeriodFrames,
                                         Ctx->SampleRate, &Ctx->TonePhase);
            } else {
                ntasi_dpaud_gen_tone_s24le((int32_t *)Dst, Ctx->PeriodFrames,
                                           Ctx->SampleRate, &Ctx->TonePhase);
            }
        } else {
            BOOLEAN Underrun = FALSE;
            DpaAcxPullFramesLocked(Ctx, Dst, Ctx->PeriodFrames, Ctx->PeriodBytes,
                                   Ctx->SampleBits, &Underrun);
            if (Underrun) Ctx->UnderrunCount++;
        }

        Descs[DescIdx].pad1 = 0u;
        Descs[DescIdx].flag = 1u;
        Descs[DescIdx].unk  = 0u;
        Descs[DescIdx].iova = Iova;
        Descs[DescIdx].size = Ctx->PeriodBytes;
        Descs[DescIdx].pad2 = 0u;
        Descs[DescIdx].pad3 = 0u;
        KeMemoryBarrier();

        Tag = DpaSioAllocTag(Ctx);
        if (Tag < 0) break;
        Ctx->Tags[Tag].IsIssue = TRUE;
        Ctx->Tags[Tag].Channel = Ctx->ActiveChannel;

        Msg = ntasi_sio_msg_pack(Ctx->ActiveChannel, (uint8_t)Tag,
                                 NTASI_SIO_MSG_ISSUE, 0u,
                                 ntasi_sio_desc_slot(DescIdx));
        Rc = ntasi_rtkit_runtime_send_application(&Ctx->Rtkit, NTASI_SIO_EP, Msg);
        if (Rc != NTASI_RTKIT_RUNTIME_OK) {
            DpaSioFreeTag(Ctx, (uint8_t)Tag);
            break;
        }
        Ctx->NextDesc = (Ctx->NextDesc + 1u) % NTASI_SIO_MAX_DESC_SLOTS;
        Ctx->IssuedCount++;
        Ctx->IssuePending = TRUE;
        /* Advance NextPeriod on ACK just like apple-sio.c, so break after 1 in-flight issue. */
        break;
    }
}

static NTSTATUS DpaSioConfigureChannelLocked(_Inout_ PDPA_DEVICE_CONTEXT Ctx, _In_ uint8_t Channel)
{
    struct ntasi_sio_shmem_chan_config *Cfg;
    NTSTATUS St;

    if (Channel >= 128u) return STATUS_INVALID_PARAMETER;
    if ((Ctx->ConfiguredMask[Channel >> 5] & (1u << (Channel & 31u))) != 0u) {
        return STATUS_SUCCESS;
    }
    Cfg = (struct ntasi_sio_shmem_chan_config *)Ctx->ShmemBuf.CpuVa;
    Cfg->datashape = NTASI_SIO_DPA_DATASHAPE_U32;
    Cfg->timeout   = 0u;
    Cfg->fifo      = NTASI_SIO_DPA_FIFO_DEFAULT;
    Cfg->threshold = NTASI_SIO_DPA_FIFO_DEFAULT;
    Cfg->limit     = NTASI_SIO_DPA_FIFO_DEFAULT;
    KeMemoryBarrier();

    St = DpaSioCall(Ctx, Channel, NTASI_SIO_MSG_CONFIGURE, 0u, 0u, 200u);
    if (NT_SUCCESS(St)) {
        Ctx->ConfiguredMask[Channel >> 5] |= (1u << (Channel & 31u));
    }
    return St;
}

/* -------------------------------------------------------------------------
 * Kernel-to-kernel IOCTL client for \Device\AppleDisplayExt
 * ------------------------------------------------------------------------- */

static NTSTATUS DpaCallDispExtIoctl(
    _In_ ULONG Code,
    _In_reads_bytes_opt_(InLen) PVOID InBuf,
    _In_ ULONG InLen,
    _Out_writes_bytes_opt_(OutLen) PVOID OutBuf,
    _In_ ULONG OutLen)
{
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attr;
    IO_STATUS_BLOCK Iosb;
    HANDLE Handle = NULL;
    NTSTATUS St;

    RtlInitUnicodeString(&Name, APPLE_DISPEXT_NT_DEVICE_NAME);
    InitializeObjectAttributes(&Attr, &Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    St = ZwCreateFile(&Handle, GENERIC_READ | GENERIC_WRITE, &Attr, &Iosb,
                      NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                      FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0u);
    if (!NT_SUCCESS(St)) return St;

    RtlZeroMemory(&Iosb, sizeof(Iosb));
    St = ZwDeviceIoControlFile(Handle, NULL, NULL, NULL, &Iosb, Code,
                               InBuf, InLen, OutBuf, OutLen);
    ZwClose(Handle);
    return St;
}

static VOID DpaPollMonitorInfo(_Inout_ PDPA_DEVICE_CONTEXT Ctx)
{
    APPLE_DISPEXT_AUDIO_INFO *Info;
    BOOLEAN OldConn = Ctx->MonitorConnected;
    BOOLEAN NewConn = FALSE;

    Info = (APPLE_DISPEXT_AUDIO_INFO *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*Info), DPA_TAG);
    if (Info == NULL) return;
    if (NT_SUCCESS(DpaCallDispExtIoctl(IOCTL_APPLE_DISPEXT_GET_AUDIO_INFO,
                                       NULL, 0u, Info, sizeof(*Info)))) {
        struct ntasi_dpa_slot_hw Hw;
        NewConn = (Info->Announced != 0u && Info->ModeCount > 0u);
        Ctx->AvModeCount = Info->ModeCount;
        Ctx->SlotIndex = Info->SlotIndex;
        Ctx->LastConnCookie = Info->ConnectionCookie;
        if (ntasi_dpa_slot_to_hw(Info->SlotIndex, &Hw)) {
            Ctx->ActiveChannel = Hw.sio_channel;
            Ctx->ActivePmgrOff = Hw.pmgr_offset;
        }
    }
    ExFreePoolWithTag(Info, DPA_TAG);

    Ctx->MonitorConnected = NewConn;
    if (NewConn != OldConn && Ctx->AcxJack != NULL) {
        AcxJackChangeStateNotification(Ctx->AcxJack);
    }
}

/* -------------------------------------------------------------------------
 * High-resolution 2 ms polling worker thread
 * ------------------------------------------------------------------------- */

static VOID DpaPollTimerCb(_In_ PEX_TIMER Timer, _In_opt_ PVOID Context)
{
    PDPA_DEVICE_CONTEXT Ctx = (PDPA_DEVICE_CONTEXT)Context;
    UNREFERENCED_PARAMETER(Timer);
    if (Ctx != NULL) {
        KeSetEvent(&Ctx->WakeEvent, IO_NO_INCREMENT, FALSE);
    }
}

static VOID DpaWorkerRoutine(_In_ PVOID StartContext)
{
    PDPA_DEVICE_CONTEXT Ctx = (PDPA_DEVICE_CONTEXT)StartContext;
    PVOID Events[2] = { &Ctx->StopEvent, &Ctx->WakeEvent };
    ULONG IdleTicks = 0u;

    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);

    while (InterlockedCompareExchange(&Ctx->Stopping, 0, 0) == 0) {
        NTSTATUS WaitSt;
        LARGE_INTEGER Tmo;
        BOOLEAN Active = (Ctx->StreamActive != 0 || Ctx->ToneActive != 0);

        if (Active && Ctx->PollTimer != NULL) {
            Tmo.QuadPart = -20000LL; /* 2 ms */
            (VOID)ExSetTimer(Ctx->PollTimer, Tmo.QuadPart, 0, NULL);
        } else {
            Tmo.QuadPart = -2500000LL; /* 250 ms idle poll */
            if (Ctx->PollTimer != NULL) (VOID)ExCancelTimer(Ctx->PollTimer, NULL);
        }

        WaitSt = KeWaitForMultipleObjects(
            2, Events, WaitAny, Executive, KernelMode, FALSE,
            Active ? NULL : &Tmo, NULL);
        if (WaitSt == STATUS_WAIT_0 || InterlockedCompareExchange(&Ctx->Stopping, 0, 0) != 0) {
            break;
        }

        if (Ctx->SioBooted) {
            KeWaitForSingleObject(&Ctx->SioMutex, Executive, KernelMode, FALSE, NULL);
            if (Ctx->SioBooted) {
                DpaSioPumpOnce(Ctx);
            }
            KeReleaseMutex(&Ctx->SioMutex, FALSE);
        }

        if (!Active) {
            IdleTicks++;
            if ((IdleTicks & 1u) == 0u) {
                DpaPollMonitorInfo(Ctx);
            }
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* -------------------------------------------------------------------------
 * Bring-up / teardown / stream control
 * ------------------------------------------------------------------------- */

NTSTATUS DpaSioBringUp(_Inout_ PDPA_DEVICE_CONTEXT Ctx)
{
    PHYSICAL_ADDRESS Pa;
    NTSTATUS St;
    uint32_t i;
    uint32_t Ttbr0 = 0u;
    uint64_t ShmemIova;
    uint64_t RingIova;
    struct ntasi_asc_ops AscOps;
    struct ntasi_rtkit_runtime_ops RtkOps;

    Ctx->LastStep = DPA_STEP_ADT;
    St = DpaScanAdt(Ctx);
    if (!NT_SUCCESS(St)) {
        Ctx->LastError = (int32_t)St;
        return St;
    }

    Ctx->LastStep = DPA_STEP_MAP_MMIO;
    Pa.QuadPart = (LONGLONG)Ctx->Adt.SioPa;
    Ctx->SioBase = (PUCHAR)MmMapIoSpaceEx(Pa, Ctx->Adt.SioSize, PAGE_READWRITE | PAGE_NOCACHE);
    Ctx->SioLen = Ctx->Adt.SioSize;
    Pa.QuadPart = (LONGLONG)Ctx->Adt.SioMboxPa;
    Ctx->MboxBase = (PUCHAR)MmMapIoSpaceEx(Pa, Ctx->Adt.SioMboxSize, PAGE_READWRITE | PAGE_NOCACHE);
    Ctx->MboxLen = Ctx->Adt.SioMboxSize;
    Pa.QuadPart = (LONGLONG)Ctx->Adt.Dart0Pa;
    Ctx->Dart0Base = (PUCHAR)MmMapIoSpaceEx(Pa, DPA_T6000_SIO_DART_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    Pa.QuadPart = (LONGLONG)Ctx->Adt.Dart1Pa;
    Ctx->Dart1Base = (PUCHAR)MmMapIoSpaceEx(Pa, DPA_T6000_SIO_DART_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    Pa.QuadPart = (LONGLONG)Ctx->Adt.PmgrPa;
    Ctx->PmgrBase = (PUCHAR)MmMapIoSpaceEx(Pa, DPA_T6000_PMGR_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (!Ctx->SioBase || !Ctx->MboxBase || !Ctx->Dart0Base || !Ctx->Dart1Base || !Ctx->PmgrBase) {
        Ctx->LastError = (int32_t)STATUS_INSUFFICIENT_RESOURCES;
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Ctx->LastStep = DPA_STEP_PMGR;
    {
        static const uint32_t kDomains[] = {
            NTASI_DPA_T6000_PS_SIO,
            NTASI_DPA_T6000_PS_UART_P,
            NTASI_DPA_T6000_PS_SPI_P,
            NTASI_DPA_T6000_PS_AUDIO_P,
            NTASI_DPA_T6000_PS_SIO_CPU,
            NTASI_DPA_T6000_PS_DPA1,
            NTASI_DPA_T6000_PS_DPA2,
        };
        for (i = 0u; i < ARRAYSIZE(kDomains); i++) {
            St = DpaPmgrPowerOn(Ctx, kDomains[i]);
            if (!NT_SUCCESS(St)) {
                Ctx->LastError = (int32_t)St;
                return St;
            }
        }
    }

    /* Snapshot SID 0 and SID 2 state before touching anything */
    Ctx->DartTcr0Before = DpaRd32(Ctx->Dart0Base, DPA_DART_TCR(0));
    Ctx->DartSid2TcrBefore = DpaRd32(Ctx->Dart0Base, DPA_DART_TCR(2));

    Ctx->LastStep = DPA_STEP_DART_TABLES;
    St = DpaAllocContig16k(DPA_DART_PAGE_SIZE, &Ctx->L1Table);
    if (!NT_SUCCESS(St)) { Ctx->LastError = (int32_t)St; return St; }

    /* Ensure fwdata arena [0x30000, 0x70000) does not collide with firmware segments */
    if (DpaOverlapsSegs(&Ctx->Adt, NTASI_SIO_FWDATA_IOVA_BASE, NTASI_SIO_FWDATA_ARENA_SIZE)) {
        Ctx->LastError = (int32_t)STATUS_CONFLICTING_ADDRESSES;
        return STATUS_CONFLICTING_ADDRESSES;
    }

    /* Map all ADT SIO firmware segments at seg.remap */
    for (i = 0u; i < Ctx->Adt.SegCount; i++) {
        uint64_t SegBase = DpaAlignDown64(Ctx->Adt.Segs[i].Remap, DPA_DART_PAGE_SIZE);
        uint64_t SegPa   = DpaAlignDown64(Ctx->Adt.Segs[i].Phys, DPA_DART_PAGE_SIZE);
        uint64_t SegEnd  = DpaAlignUp64(Ctx->Adt.Segs[i].Remap + Ctx->Adt.Segs[i].Size, DPA_DART_PAGE_SIZE);
        St = DpaDartMapRange(Ctx, SegBase, SegPa, SegEnd - SegBase);
        if (!NT_SUCCESS(St)) {
            Ctx->DiagDetail = i;
            Ctx->LastError = (int32_t)St;
            return St;
        }
    }

    St = DpaAllocContig16k(NTASI_SIO_FWDATA_ARENA_SIZE, &Ctx->FwDataBuf);
    if (!NT_SUCCESS(St)) { Ctx->LastError = (int32_t)St; return St; }
    St = DpaDartMapRange(Ctx, NTASI_SIO_FWDATA_IOVA_BASE, Ctx->FwDataBuf.PhysAddr, Ctx->FwDataBuf.Size);
    if (!NT_SUCCESS(St)) { Ctx->LastError = (int32_t)St; return St; }
    Ctx->FwDataBuf.Iova = NTASI_SIO_FWDATA_IOVA_BASE;

    ShmemIova = DPA_SHMEM_IOVA_DEFAULT;
    while (DpaOverlapsSegs(&Ctx->Adt, ShmemIova, 0x200000ull)) {
        ShmemIova += 0x200000ull;
    }
    St = DpaAllocContig16k(DPA_DART_PAGE_SIZE, &Ctx->ShmemBuf);
    if (!NT_SUCCESS(St)) { Ctx->LastError = (int32_t)St; return St; }
    St = DpaDartMapRange(Ctx, ShmemIova, Ctx->ShmemBuf.PhysAddr, Ctx->ShmemBuf.Size);
    if (!NT_SUCCESS(St)) { Ctx->LastError = (int32_t)St; return St; }
    Ctx->ShmemBuf.Iova = ShmemIova;

    Ctx->RtkitPoolCursor = ShmemIova + 0x40000ull;
    Ctx->RtkitPoolEnd = ShmemIova + 0x100000ull;
    RingIova = ShmemIova + 0x100000ull;
    St = DpaAllocContig16k(DPA_RING_TOTAL_BYTES, &Ctx->RingBuf);
    if (!NT_SUCCESS(St)) { Ctx->LastError = (int32_t)St; return St; }
    St = DpaDartMapRange(Ctx, RingIova, Ctx->RingBuf.PhysAddr, Ctx->RingBuf.Size);
    if (!NT_SUCCESS(St)) { Ctx->LastError = (int32_t)St; return St; }
    Ctx->RingBuf.Iova = RingIova;

    /* Install SID 0 ONLY on both sio_dart_0 and sio_dart_1 */
    Ctx->LastStep = DPA_STEP_DART_INSTALL;
    Ttbr0 = (uint32_t)(Ctx->L1Table.PhysAddr >> 12) | DPA_DART_TTBR_VALID;
    KeMemoryBarrier();
    St = DpaDartInstallBank(Ctx->Dart0Base, Ttbr0, &Ctx->DartError[0]);
    if (!NT_SUCCESS(St)) {
        Ctx->DiagDetail = 0u;
        Ctx->LastError = (int32_t)St;
        return St;
    }
    St = DpaDartInstallBank(Ctx->Dart1Base, Ttbr0, &Ctx->DartError[1]);
    if (!NT_SUCCESS(St)) {
        DpaDartUninstallSid0(Ctx);
        Ctx->DiagDetail = 1u;
        Ctx->LastError = (int32_t)St;
        return St;
    }
    Ctx->DartInstalled = TRUE;
    Ctx->DartTcr0After = DpaRd32(Ctx->Dart0Base, DPA_DART_TCR(0));
    Ctx->DartTtbr0After = DpaRd32(Ctx->Dart0Base, DPA_DART_TTBR(0, 0));
    Ctx->DartSid2TcrAfter = DpaRd32(Ctx->Dart0Base, DPA_DART_TCR(2));
    Ctx->DartStrenonAfter = DpaRd32(Ctx->Dart0Base, DPA_DART_STRENON);

    /* Boot SIO RTKit (use WAKE if already released; COLD + M1N1 retry otherwise) */
    Ctx->LastStep = DPA_STEP_RTKIT_BOOT;
    RtlZeroMemory(&AscOps, sizeof(AscOps));
    AscOps.cpu_read32 = DpaAscCpuRead32;
    AscOps.cpu_write32 = DpaAscCpuWrite32;
    AscOps.mailbox_read32 = DpaAscMboxRead32;
    AscOps.mailbox_read64 = DpaAscMboxRead64;
    AscOps.mailbox_write64 = DpaAscMboxWrite64;
    AscOps.mailbox_write_pair = DpaAscMboxWritePair;
    AscOps.service = DpaAscService;
    if (ntasi_asc_init_variant(&Ctx->Asc, &AscOps, &ntasi_asc_hw_v4, Ctx, 200000u) != 0) {
        Ctx->LastError = -101;
        return STATUS_UNSUCCESSFUL;
    }

    RtlZeroMemory(&RtkOps, sizeof(RtkOps));
    RtkOps.allocate_shared = DpaRtkitAllocShared;
    RtkOps.release_shared = DpaRtkitReleaseShared;
    RtkOps.crashed = DpaRtkitCrashed;
    RtkOps.poll_idle = DpaRtkitPollIdle;
    {
        uint32_t CpuCtrl = DpaRd32(Ctx->SioBase, NTASI_ASC_CPU_CONTROL);
        int Rc;
        if (ntasi_rtkit_runtime_init(&Ctx->Rtkit, &Ctx->Asc, &RtkOps, Ctx, 200000u) != 0) {
            Ctx->LastError = -102;
            return STATUS_UNSUCCESSFUL;
        }
        Ctx->Rtkit.boot_mode =
            ((CpuCtrl & NTASI_ASC_CPU_CONTROL_START) != 0u)
                ? NTASI_RTKIT_BOOT_MODE_WAKE
                : NTASI_RTKIT_BOOT_MODE_COLD;
        Ctx->Rtkit.compat_flags =
            NTASI_RTKIT_COMPAT_LINUX_BUFFERS |
            NTASI_RTKIT_COMPAT_OSLOG_SILENT |
            NTASI_RTKIT_COMPAT_TOLERATE_SYSTEM |
            NTASI_RTKIT_COMPAT_ASCENDING_STARTEP;
        Rc = ntasi_rtkit_runtime_boot(&Ctx->Rtkit);
        if (Rc == NTASI_RTKIT_RUNTIME_ERR_TIMEOUT &&
            Ctx->Rtkit.boot_mode == NTASI_RTKIT_BOOT_MODE_COLD &&
            Ctx->Rtkit.boot_step == NTASI_RTKIT_BOOT_STEP_WAIT_HELLO) {
            if (ntasi_rtkit_runtime_init(&Ctx->Rtkit, &Ctx->Asc, &RtkOps, Ctx, 200000u) == 0) {
                Ctx->Rtkit.boot_mode = NTASI_RTKIT_BOOT_MODE_M1N1;
                Ctx->Rtkit.compat_flags =
                    NTASI_RTKIT_COMPAT_LINUX_BUFFERS |
                    NTASI_RTKIT_COMPAT_OSLOG_SILENT |
                    NTASI_RTKIT_COMPAT_TOLERATE_SYSTEM |
                    NTASI_RTKIT_COMPAT_ASCENDING_STARTEP;
                Rc = ntasi_rtkit_runtime_boot(&Ctx->Rtkit);
            }
        }
        if (Rc != NTASI_RTKIT_RUNTIME_OK) {
            Ctx->DiagDetail = (uint32_t)Ctx->Rtkit.boot_step;
            Ctx->LastError = Rc;
            Ctx->DartError[0] = DpaRd32(Ctx->Dart0Base, DPA_DART_ERROR);
            Ctx->DartError[1] = DpaRd32(Ctx->Dart1Base, DPA_DART_ERROR);
            return STATUS_IO_TIMEOUT;
        }
    }

    Ctx->LastStep = DPA_STEP_EP_SIO_START;
    {
        int Rc = ntasi_rtkit_runtime_start_endpoint(&Ctx->Rtkit, NTASI_SIO_EP);
        if (Rc != NTASI_RTKIT_RUNTIME_OK) {
            Ctx->LastError = Rc;
            return STATUS_IO_DEVICE_ERROR;
        }
    }

    Ctx->LastStep = DPA_STEP_MSG_START;
    St = DpaSioCall(Ctx, 0u, NTASI_SIO_MSG_START, 0u, 0u, 500u);
    if (!NT_SUCCESS(St)) {
        Ctx->LastError = (int32_t)St;
        Ctx->DartError[0] = DpaRd32(Ctx->Dart0Base, DPA_DART_ERROR);
        Ctx->DartError[1] = DpaRd32(Ctx->Dart1Base, DPA_DART_ERROR);
        return St;
    }

    Ctx->LastStep = DPA_STEP_FWDATA_SETUP;
    {
        struct ntasi_sio_adt_blobs Blobs;
        int BuildRc;
        Blobs.tunables        = (Ctx->Adt.TunablesLen > 0u) ? Ctx->Adt.Tunables : NULL;
        Blobs.tunables_len    = Ctx->Adt.TunablesLen;
        Blobs.map_range       = (Ctx->Adt.MapRangeLen > 0u) ? Ctx->Adt.MapRange : NULL;
        Blobs.map_range_len   = Ctx->Adt.MapRangeLen;
        Blobs.dmashim         = (Ctx->Adt.DmaShimLen > 0u) ? Ctx->Adt.DmaShim : NULL;
        Blobs.dmashim_len     = Ctx->Adt.DmaShimLen;
        Blobs.device_type     = (Ctx->Adt.DeviceTypeLen > 0u) ? Ctx->Adt.DeviceType : NULL;
        Blobs.device_type_len = Ctx->Adt.DeviceTypeLen;

        BuildRc = ntasi_sio_build_fwdata_arena(
            &Blobs, (Ctx->SioProtocol >= 10u), NTASI_SIO_FWDATA_IOVA_BASE,
            Ctx->FwDataBuf.CpuVa, Ctx->FwDataBuf.Size, &Ctx->FwBuild);
        if (BuildRc != NTASI_SIO_OK) {
            Ctx->DiagDetail = Ctx->FwBuild.bad_key;
            Ctx->LastError = BuildRc;
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }
        KeMemoryBarrier();

        for (i = 0u; i < (uint32_t)Ctx->FwBuild.num_fwparams; i++) {
            uint32_t Key = Ctx->FwBuild.fwparams[i].key;
            uint32_t Val = Ctx->FwBuild.fwparams[i].value;
            St = DpaSioCall(Ctx, (uint8_t)(Key >> 8), NTASI_SIO_MSG_SETUP,
                            (uint8_t)(Key & 0xFFu), Val, 500u);
            if (!NT_SUCCESS(St)) {
                Ctx->DiagDetail = Key;
                Ctx->LastError = (int32_t)St;
                Ctx->DartError[0] = DpaRd32(Ctx->Dart0Base, DPA_DART_ERROR);
                Ctx->DartError[1] = DpaRd32(Ctx->Dart1Base, DPA_DART_ERROR);
                return St;
            }
        }
    }

    Ctx->LastStep = DPA_STEP_SHMEM_SETUP;
    St = DpaSioCall(Ctx, 0u, NTASI_SIO_MSG_SETUP, 1u, (uint32_t)(Ctx->ShmemBuf.Iova >> 12), 500u);
    if (!NT_SUCCESS(St)) { Ctx->LastError = (int32_t)St; return St; }
    St = DpaSioCall(Ctx, 0u, NTASI_SIO_MSG_SETUP, 2u, NTASI_SIO_SHMEM_SIZE, 500u);
    if (!NT_SUCCESS(St)) { Ctx->LastError = (int32_t)St; return St; }

    Ctx->SioBooted = TRUE;
    Ctx->LastStep = DPA_STEP_READY;
    Ctx->LastError = 0;

    DpaPollMonitorInfo(Ctx);

    /* Start background high-resolution polling worker */
    Ctx->PollTimer = ExAllocateTimer(DpaPollTimerCb, Ctx, EX_TIMER_HIGH_RESOLUTION);
    InterlockedExchange(&Ctx->Stopping, 0);
    KeClearEvent(&Ctx->StopEvent);
    KeClearEvent(&Ctx->WakeEvent);
    {
        HANDLE hThread = NULL;
        St = PsCreateSystemThread(&hThread, THREAD_ALL_ACCESS, NULL, NULL, NULL,
                                  DpaWorkerRoutine, Ctx);
        if (NT_SUCCESS(St)) {
            ObReferenceObjectByHandle(hThread, THREAD_ALL_ACCESS, *PsThreadType,
                                      KernelMode, (PVOID *)&Ctx->WorkerThread, NULL);
            ZwClose(hThread);
        }
    }
    return STATUS_SUCCESS;
}

VOID DpaSioTearDown(_Inout_ PDPA_DEVICE_CONTEXT Ctx)
{
    uint32_t i;

    DpaSioStopStream(Ctx);
    InterlockedExchange(&Ctx->Stopping, 1);
    KeSetEvent(&Ctx->StopEvent, IO_NO_INCREMENT, FALSE);
    if (Ctx->WorkerThread != NULL) {
        KeWaitForSingleObject(Ctx->WorkerThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Ctx->WorkerThread);
        Ctx->WorkerThread = NULL;
    }
    if (Ctx->PollTimer != NULL) {
        (VOID)ExCancelTimer(Ctx->PollTimer, NULL);
        ExDeleteTimer(Ctx->PollTimer, TRUE, TRUE, NULL);
        Ctx->PollTimer = NULL;
    }
    if (Ctx->SioBooted) {
        (VOID)ntasi_rtkit_runtime_sleep(&Ctx->Rtkit);
    }
    Ctx->SioBooted = FALSE;
    if (Ctx->DartInstalled) {
        DpaDartUninstallSid0(Ctx);
    }
    for (i = 0u; i < Ctx->RtkitBufCount; i++) {
        DpaFreeContig(&Ctx->RtkitBufs[i]);
    }
    Ctx->RtkitBufCount = 0u;
    DpaFreeContig(&Ctx->RingBuf);
    DpaFreeContig(&Ctx->ShmemBuf);
    DpaFreeContig(&Ctx->FwDataBuf);
    for (i = 0u; i < Ctx->L2Count; i++) {
        DpaFreeContig(&Ctx->L2Tables[i].Buf);
        Ctx->L2Tables[i].Valid = FALSE;
    }
    Ctx->L2Count = 0u;
    DpaFreeContig(&Ctx->L1Table);

    /* Never power off shared PMGR domains! Only unmap CPU MMIO windows. */
    if (Ctx->SioBase != NULL) { MmUnmapIoSpace(Ctx->SioBase, Ctx->SioLen); Ctx->SioBase = NULL; }
    if (Ctx->MboxBase != NULL) { MmUnmapIoSpace(Ctx->MboxBase, Ctx->MboxLen); Ctx->MboxBase = NULL; }
    if (Ctx->Dart0Base != NULL) { MmUnmapIoSpace(Ctx->Dart0Base, DPA_T6000_SIO_DART_SIZE); Ctx->Dart0Base = NULL; }
    if (Ctx->Dart1Base != NULL) { MmUnmapIoSpace(Ctx->Dart1Base, DPA_T6000_SIO_DART_SIZE); Ctx->Dart1Base = NULL; }
    if (Ctx->PmgrBase != NULL) { MmUnmapIoSpace(Ctx->PmgrBase, DPA_T6000_PMGR_SIZE); Ctx->PmgrBase = NULL; }
}

VOID DpaSioFillStatus(_Inout_ PDPA_DEVICE_CONTEXT Ctx, _Out_ APPLE_DPAUDIO_STATUS *Out)
{
    RtlZeroMemory(Out, sizeof(*Out));
    Out->Version = 1u;
    Out->SioBooted = Ctx->SioBooted ? 1u : 0u;
    Out->SioProtocol = Ctx->SioProtocol;
    Out->DartInstalled = Ctx->DartInstalled ? 1u : 0u;
    if (Ctx->Dart0Base != NULL) Ctx->DartError[0] = DpaRd32(Ctx->Dart0Base, DPA_DART_ERROR);
    if (Ctx->Dart1Base != NULL) Ctx->DartError[1] = DpaRd32(Ctx->Dart1Base, DPA_DART_ERROR);
    if (Ctx->Dart0Base != NULL) Ctx->DartSid2TcrAfter = DpaRd32(Ctx->Dart0Base, DPA_DART_TCR(2));
    Out->DartError[0] = Ctx->DartError[0];
    Out->DartError[1] = Ctx->DartError[1];
    Out->DartTcr0Before = Ctx->DartTcr0Before;
    Out->DartTcr0After = Ctx->DartTcr0After;
    Out->DartTtbr0After = Ctx->DartTtbr0After;
    Out->DartSid2TcrBefore = Ctx->DartSid2TcrBefore;
    Out->DartSid2TcrAfter = Ctx->DartSid2TcrAfter;
    Out->DartStrenonAfter = Ctx->DartStrenonAfter;
    Out->RtkLastEp = Ctx->Rtkit.last_rx_endpoint;
    Out->RtkUnexpCount = Ctx->Rtkit.unexpected_mgmt_messages;
    Out->RtkLastPayload = Ctx->Rtkit.last_rx_payload;
    Out->RtkCpuStatusBefore = Ctx->Rtkit.cpu_status_before_start;
    Out->RtkCpuStatusAfter = Ctx->Rtkit.cpu_status_after_start;
    if (Ctx->Dart0Base != NULL) Out->DartErrAddr[0] = DpaRd64(Ctx->Dart0Base, 0x50u);
    if (Ctx->Dart1Base != NULL) Out->DartErrAddr[1] = DpaRd64(Ctx->Dart1Base, 0x50u);
    Out->SioPa = Ctx->Adt.SioPa;
    Out->SioMboxPa = Ctx->Adt.SioMboxPa;
    if (Ctx->Adt.SegCount > 0u) {
        Out->Seg0Remap = Ctx->Adt.Segs[0].Remap;
        Out->Seg0Size = Ctx->Adt.Segs[0].Size;
    }
    Out->CpuCtrlBefore = Ctx->Rtkit.cpu_control_before_start;
    Out->CpuCtrlAfter = Ctx->Rtkit.cpu_control_readback;
    if (Ctx->MboxBase != NULL) {
        Out->A2iCtrl = DpaRd32(Ctx->MboxBase, NTASI_ASC_MBOX_A2I_CONTROL);
        Out->I2aCtrl = DpaRd32(Ctx->MboxBase, NTASI_ASC_MBOX_I2A_CONTROL);
    }
    Out->StaleDrained = Ctx->Rtkit.stale_messages_drained;
    Out->SegCount = Ctx->Adt.SegCount;
    Out->FwDataMappings = (uint32_t)Ctx->FwBuild.num_mappings;
    Out->FwParamCount = (uint32_t)Ctx->FwBuild.num_fwparams;
    Out->MonitorConnected = Ctx->MonitorConnected ? 1u : 0u;
    Out->AvModeCount = Ctx->AvModeCount;
    Out->SlotIndex = Ctx->SlotIndex;
    Out->ActiveChannel = Ctx->ActiveChannel;
    Out->StreamRunning = (Ctx->StreamActive || Ctx->ToneActive) ? 1u : 0u;
    Out->SampleRate = Ctx->SampleRate;
    Out->SampleBits = Ctx->SampleBits;
    Out->Channels = Ctx->Channels;
    Out->IssuedCount = Ctx->IssuedCount;
    Out->ReportCount = Ctx->ReportCount;
    Out->NackCount = Ctx->NackCount;
    Out->UnderrunCount = Ctx->UnderrunCount;
    Out->FramesRendered = Ctx->FramesRendered;
    Out->LastStep = Ctx->LastStep;
    Out->LastError = Ctx->LastError;
    Out->DiagDetail = Ctx->DiagDetail;
}

NTSTATUS DpaSioStartStream(_Inout_ PDPA_DEVICE_CONTEXT Ctx, _In_ uint32_t Rate,
                           _In_ uint32_t Bits, _In_ uint32_t Channels)
{
    APPLE_DISPEXT_AUDIO_START_REQ Req;
    APPLE_DISPEXT_AUDIO_START_RESP Resp;
    struct ntasi_dpa_slot_hw Hw;
    uint32_t FrameBytes = (Bits == 16u) ? 4u : 8u;
    NTSTATUS St;

    if (!Ctx->SioBooted) return STATUS_DEVICE_NOT_READY;
    if (Ctx->ToneActive) return STATUS_DEVICE_BUSY;

    KeWaitForSingleObject(&Ctx->SioMutex, Executive, KernelMode, FALSE, NULL);
    Ctx->LastStep = DPA_STEP_DISPEXT_START;
    Req.SampleRate = Rate;
    Req.SampleBits = Bits;
    Req.Channels   = Channels;
    Req.Flags      = 0u;
    RtlZeroMemory(&Resp, sizeof(Resp));
    St = DpaCallDispExtIoctl(IOCTL_APPLE_DISPEXT_AUDIO_START,
                             &Req, sizeof(Req), &Resp, sizeof(Resp));
    if (!NT_SUCCESS(St)) {
        Ctx->LastError = (int32_t)St;
        Ctx->DiagDetail = (uint32_t)Resp.LastError;
        KeReleaseMutex(&Ctx->SioMutex, FALSE);
        return St;
    }
    if (!ntasi_dpa_slot_to_hw(Resp.SlotIndex, &Hw)) {
        (VOID)DpaCallDispExtIoctl(IOCTL_APPLE_DISPEXT_AUDIO_STOP, NULL, 0u, NULL, 0u);
        KeReleaseMutex(&Ctx->SioMutex, FALSE);
        return STATUS_INVALID_DEVICE_STATE;
    }
    Ctx->SlotIndex = Resp.SlotIndex;
    Ctx->ActiveChannel = Hw.sio_channel;
    Ctx->ActivePmgrOff = Hw.pmgr_offset;

    Ctx->LastStep = DPA_STEP_SIO_CONFIGURE;
    St = DpaSioConfigureChannelLocked(Ctx, Ctx->ActiveChannel);
    if (!NT_SUCCESS(St)) {
        Ctx->LastError = (int32_t)St;
        (VOID)DpaCallDispExtIoctl(IOCTL_APPLE_DISPEXT_AUDIO_STOP, NULL, 0u, NULL, 0u);
        KeReleaseMutex(&Ctx->SioMutex, FALSE);
        return St;
    }

    WdfSpinLockAcquire(Ctx->StreamLock);
    Ctx->SampleRate = Rate;
    Ctx->SampleBits = Bits;
    Ctx->Channels = Channels;
    Ctx->PeriodFrames = Rate / 100u; /* 10 ms period (480 frames @ 48 kHz) */
    Ctx->PeriodBytes = Ctx->PeriodFrames * FrameBytes;
    if (Ctx->PeriodBytes > DPA_RING_SLOT_BYTES) {
        Ctx->PeriodFrames = DPA_RING_SLOT_BYTES / FrameBytes;
        Ctx->PeriodBytes = Ctx->PeriodFrames * FrameBytes;
    }
    Ctx->NInflight = 0u;
    Ctx->NextPeriod = 0u;
    Ctx->NextDesc = 0u;
    Ctx->Terminating = FALSE;
    Ctx->IssuePending = FALSE;
    Ctx->StreamActive = 1;
    Ctx->LastStep = DPA_STEP_SIO_STREAMING;
    DpaSioFillAndIssueLocked(Ctx);
    WdfSpinLockRelease(Ctx->StreamLock);
    DpaFlushPendingNotifies(Ctx);

    KeReleaseMutex(&Ctx->SioMutex, FALSE);
    KeSetEvent(&Ctx->WakeEvent, IO_NO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}

VOID DpaSioStopStream(_Inout_ PDPA_DEVICE_CONTEXT Ctx)
{
    ULONG Waited = 0u;
    if (Ctx->StreamActive == 0 && Ctx->ToneActive == 0) return;

    KeWaitForSingleObject(&Ctx->SioMutex, Executive, KernelMode, FALSE, NULL);
    WdfSpinLockAcquire(Ctx->StreamLock);
    Ctx->Terminating = TRUE;
    WdfSpinLockRelease(Ctx->StreamLock);

    if (Ctx->SioBooted && Ctx->ActiveChannel != 0u) {
        Ctx->LastStep = DPA_STEP_SIO_TERMINATE;
        (VOID)DpaSioCall(Ctx, Ctx->ActiveChannel, NTASI_SIO_MSG_TERMINATE, 0u, 0u, 200u);
        while (Ctx->NInflight > 0u && Waited < 400u) {
            DpaSioPumpOnce(Ctx);
            DpaSleepMs(1u);
            Waited++;
        }
    }
    WdfSpinLockAcquire(Ctx->StreamLock);
    Ctx->StreamActive = 0;
    Ctx->ToneActive = 0;
    Ctx->Terminating = FALSE;
    Ctx->IssuePending = FALSE;
    Ctx->NInflight = 0u;
    WdfSpinLockRelease(Ctx->StreamLock);
    Ctx->LastStep = DPA_STEP_READY;
    KeReleaseMutex(&Ctx->SioMutex, FALSE);

    (VOID)DpaCallDispExtIoctl(IOCTL_APPLE_DISPEXT_AUDIO_STOP, NULL, 0u, NULL, 0u);
}

NTSTATUS DpaSioRunToneTest(_Inout_ PDPA_DEVICE_CONTEXT Ctx,
                           _In_ const APPLE_DPAUDIO_TONE_REQ *Req,
                           _Out_ APPLE_DPAUDIO_TONE_RESP *Resp)
{
    uint32_t Rate = (Req->SampleRate == 48000u) ? 48000u : 48000u;
    uint32_t Bits = (Req->SampleBits == 24u) ? 24u : 16u;
    uint32_t DurMs = (Req->DurationMs >= 50u && Req->DurationMs <= 5000u) ? Req->DurationMs : 1000u;
    uint32_t FrameBytes = (Bits == 16u) ? 4u : 8u;
    uint32_t PeriodFrames = Rate / 100u;
    uint32_t Periods = (DurMs + 9u) / 10u;
    uint32_t StartIssued;
    uint32_t StartReports;
    uint32_t StartNacks;
    APPLE_DISPEXT_AUDIO_START_REQ StartReq;
    APPLE_DISPEXT_AUDIO_START_RESP StartResp;
    struct ntasi_dpa_slot_hw Hw;
    NTSTATUS St;
    ULONG Waited = 0u;

    RtlZeroMemory(Resp, sizeof(*Resp));
    if (!Ctx->SioBooted) {
        Resp->LastError = (int32_t)STATUS_DEVICE_NOT_READY;
        return STATUS_DEVICE_NOT_READY;
    }
    if (Ctx->StreamActive) {
        Resp->LastError = (int32_t)STATUS_DEVICE_BUSY;
        return STATUS_DEVICE_BUSY;
    }

    KeWaitForSingleObject(&Ctx->SioMutex, Executive, KernelMode, FALSE, NULL);
    StartIssued = Ctx->IssuedCount;
    StartReports = Ctx->ReportCount;
    StartNacks = Ctx->NackCount;

    StartReq.SampleRate = Rate;
    StartReq.SampleBits = Bits;
    StartReq.Channels = 2u;
    StartReq.Flags = 0u;
    RtlZeroMemory(&StartResp, sizeof(StartResp));
    Ctx->LastStep = DPA_STEP_DISPEXT_START;
    St = DpaCallDispExtIoctl(IOCTL_APPLE_DISPEXT_AUDIO_START,
                             &StartReq, sizeof(StartReq), &StartResp, sizeof(StartResp));
    if (!NT_SUCCESS(St)) {
        Resp->LastStep = Ctx->LastStep;
        Resp->LastError = (int32_t)St;
        KeReleaseMutex(&Ctx->SioMutex, FALSE);
        return St;
    }
    if (!ntasi_dpa_slot_to_hw(StartResp.SlotIndex, &Hw)) {
        (VOID)DpaCallDispExtIoctl(IOCTL_APPLE_DISPEXT_AUDIO_STOP, NULL, 0u, NULL, 0u);
        KeReleaseMutex(&Ctx->SioMutex, FALSE);
        return STATUS_INVALID_DEVICE_STATE;
    }
    Ctx->SlotIndex = StartResp.SlotIndex;
    Ctx->ActiveChannel = Hw.sio_channel;
    Ctx->ActivePmgrOff = Hw.pmgr_offset;

    Ctx->LastStep = DPA_STEP_SIO_CONFIGURE;
    St = DpaSioConfigureChannelLocked(Ctx, Ctx->ActiveChannel);
    if (!NT_SUCCESS(St)) {
        Resp->LastStep = Ctx->LastStep;
        Resp->LastError = (int32_t)St;
        (VOID)DpaCallDispExtIoctl(IOCTL_APPLE_DISPEXT_AUDIO_STOP, NULL, 0u, NULL, 0u);
        KeReleaseMutex(&Ctx->SioMutex, FALSE);
        return St;
    }

    WdfSpinLockAcquire(Ctx->StreamLock);
    Ctx->SampleRate = Rate;
    Ctx->SampleBits = Bits;
    Ctx->Channels = 2u;
    Ctx->PeriodFrames = PeriodFrames;
    Ctx->PeriodBytes = PeriodFrames * FrameBytes;
    Ctx->ToneRemainingPeriods = Periods;
    Ctx->TonePhase = 0u;
    Ctx->NInflight = 0u;
    Ctx->NextPeriod = 0u;
    Ctx->NextDesc = 0u;
    Ctx->Terminating = FALSE;
    Ctx->IssuePending = FALSE;
    Ctx->ToneActive = 1;
    Ctx->LastStep = DPA_STEP_SIO_STREAMING;
    DpaSioFillAndIssueLocked(Ctx);
    WdfSpinLockRelease(Ctx->StreamLock);
    DpaFlushPendingNotifies(Ctx);

    /* Pump actively until tone finishes or timeout */
    while (Waited < DurMs + 1000u) {
        DpaSioPumpOnce(Ctx);
        if (Ctx->Terminating) break;
        DpaSleepMs(1u);
        Waited++;
    }

    (VOID)DpaSioCall(Ctx, Ctx->ActiveChannel, NTASI_SIO_MSG_TERMINATE, 0u, 0u, 200u);
    Waited = 0u;
    while (Ctx->NInflight > 0u && Waited < 300u) {
        DpaSioPumpOnce(Ctx);
        DpaSleepMs(1u);
        Waited++;
    }

    WdfSpinLockAcquire(Ctx->StreamLock);
    Ctx->ToneActive = 0;
    Ctx->Terminating = FALSE;
    Ctx->NInflight = 0u;
    WdfSpinLockRelease(Ctx->StreamLock);
    Ctx->LastStep = DPA_STEP_READY;
    KeReleaseMutex(&Ctx->SioMutex, FALSE);

    (VOID)DpaCallDispExtIoctl(IOCTL_APPLE_DISPEXT_AUDIO_STOP, NULL, 0u, NULL, 0u);

    if (Ctx->Dart0Base != NULL) Ctx->DartError[0] = DpaRd32(Ctx->Dart0Base, DPA_DART_ERROR);
    if (Ctx->Dart1Base != NULL) Ctx->DartError[1] = DpaRd32(Ctx->Dart1Base, DPA_DART_ERROR);
    Resp->IssuedCount = Ctx->IssuedCount - StartIssued;
    Resp->ReportCount = Ctx->ReportCount - StartReports;
    Resp->NackCount = Ctx->NackCount - StartNacks;
    Resp->DartError[0] = Ctx->DartError[0];
    Resp->DartError[1] = Ctx->DartError[1];
    Resp->LastStep = Ctx->LastStep;
    Resp->LastError = 0;
    return STATUS_SUCCESS;
}
