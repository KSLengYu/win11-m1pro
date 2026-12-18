/* SPDX-License-Identifier: MIT */
/*
 * Universal Apple M-Series PMP (Power Management Processor) ADT-to-ACPI
 * publisher.
 *
 * Dynamically discovers /arm-io/pmp* (by device_type == "pmp" or name
 * "pmp"/"pmp0"), its child iop-<name>-nub, its DART via iommu-parent phandle
 * resolution, /chosen bootarg scalars, and /arm-io/pmgr metadata across any
 * Apple Silicon SoC (M1..M5/M6) with zero hardcoded board addresses.
 *
 * Packs all discovered MMIO windows, DART geometry, PIO ranges, and verbatim
 * iop-<name>-nub properties into a 64 KiB-aligned EfiReservedMemoryType 'PMPH'
 * handoff buffer (CRC32-protected) and emits SSDT \_SB.PMP0 (_HID "AURAPMP0")
 * with empty _CRS (zero memory/IRQ arbiter conflict) and ACPI methods
 * PMPB / PMPH / PMPL + _DSD.
 */
#include <PiDxe.h>
#include <IndustryStandard/Acpi.h>
#include <IndustryStandard/AuraPmpHandoff.h>
#include <Library/AmlLib/AmlLib.h>
#include <Library/AppleDTLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>

#include "AcpiPlatformInternal.h"
#include "AuraPmpPublisher.h"

#pragma pack(push, 1)
typedef struct {
  UINT64  Phys;
  UINT64  Virt;
  UINT64  Remap;
  UINT32  Size;
  UINT32  Flags;
} AURA_PMP_ADT_SEG_RANGE;
#pragma pack(pop)

typedef struct {
  dt_node_t  *MatchByType;
  dt_node_t  *MatchByName;
} PMP_FIND_CTX;

typedef struct {
  UINT32     TargetPhandle;
  dt_node_t  *Found;
} PHANDLE_FIND_CTX;

typedef struct {
  dt_node_t  *Found;
} NUB_FALLBACK_CTX;

typedef struct {
  UINT8                *Blob;
  UINT32                Capacity;
  AURA_PMP_PROP_ENTRY  *Entries;
  UINT32                MaxEntries;
  UINT32                Count;
  UINT32                PayloadCursor;
  BOOLEAN               Overflowed;
} PROP_PACK_CTX;

STATIC
BOOLEAN
ReadNodeU32Exact (
  IN  dt_node_t    *Node,
  IN  CONST CHAR8  *Key,
  OUT UINT32       *Out
  )
{
  CONST VOID  *Val;
  UINTN       Len = 0;

  if ((Node == NULL) || (Key == NULL) || (Out == NULL)) {
    return FALSE;
  }
  Val = dt_prop (Node, Key, &Len);
  if ((Val == NULL) || (Len != sizeof (UINT32))) {
    return FALSE;
  }
  CopyMem (Out, Val, sizeof (UINT32));
  return TRUE;
}

STATIC
BOOLEAN
ReadNodeU64Exact (
  IN  dt_node_t    *Node,
  IN  CONST CHAR8  *Key,
  OUT UINT64       *Out
  )
{
  CONST VOID  *Val;
  UINTN       Len = 0;

  if ((Node == NULL) || (Key == NULL) || (Out == NULL)) {
    return FALSE;
  }
  Val = dt_prop (Node, Key, &Len);
  if ((Val == NULL) || (Len != sizeof (UINT64))) {
    return FALSE;
  }
  CopyMem (Out, Val, sizeof (UINT64));
  return TRUE;
}

STATIC
VOID
CopyNodeStringProp (
  IN  dt_node_t    *Node,
  IN  CONST CHAR8  *Key,
  OUT CHAR8        *Dst,
  IN  UINTN         DstSize
  )
{
  CONST CHAR8  *Val;
  UINTN        Len = 0;
  UINTN        CopyLen;

  if ((Dst == NULL) || (DstSize == 0)) {
    return;
  }
  ZeroMem (Dst, DstSize);
  if (Node == NULL) {
    return;
  }
  Val = (CONST CHAR8 *)dt_prop (Node, Key, &Len);
  if ((Val == NULL) || (Len == 0)) {
    return;
  }
  /* Join NUL-separated compatible list with ',' for diagnostics/matching. */
  CopyLen = (Len < DstSize - 1) ? Len : (DstSize - 1);
  for (UINTN i = 0; i < CopyLen; i++) {
    CHAR8  c = Val[i];
    if (c == '\0') {
      if ((i + 1 < CopyLen) && (Val[i + 1] != '\0')) {
        Dst[i] = ',';
      } else {
        Dst[i] = '\0';
        break;
      }
    } else {
      Dst[i] = c;
    }
  }
  Dst[DstSize - 1] = '\0';
}

STATIC
INT32
FindPmpChildCb (
  IN VOID       *Arg,
  IN dt_node_t  *Node,
  IN INT32       Depth
  )
{
  PMP_FIND_CTX  *Ctx = (PMP_FIND_CTX *)Arg;
  CONST CHAR8   *Prop;
  UINTN          Len = 0;

  if (Depth != 1) {
    return 0;
  }

  Prop = (CONST CHAR8 *)dt_prop (Node, "device_type", &Len);
  if ((Prop != NULL) && (Len >= 4) &&
      (AsciiStrnCmp (Prop, "pmp", 4) == 0))
  {
    if (Ctx->MatchByType == NULL) {
      Ctx->MatchByType = Node;
      return 1;
    }
  }

  Prop = (CONST CHAR8 *)dt_prop (Node, "name", &Len);
  if ((Prop != NULL) && (Len >= 4) &&
      ((AsciiStrnCmp (Prop, "pmp", 4) == 0) ||
       ((Len >= 5) && (AsciiStrnCmp (Prop, "pmp0", 5) == 0))))
  {
    if (Ctx->MatchByName == NULL) {
      Ctx->MatchByName = Node;
    }
  }
  return 0;
}

STATIC
INT32
FindPhandleCb (
  IN VOID       *Arg,
  IN dt_node_t  *Node,
  IN INT32       Depth
  )
{
  PHANDLE_FIND_CTX  *Ctx = (PHANDLE_FIND_CTX *)Arg;
  UINT32             Ph  = 0;

  (VOID)Depth;
  if (ReadNodeU32Exact (Node, "AAPL,phandle", &Ph) &&
      (Ph == Ctx->TargetPhandle))
  {
    Ctx->Found = Node;
    return 1;
  }
  return 0;
}

STATIC
INT32
FindIopNubFallbackCb (
  IN VOID       *Arg,
  IN dt_node_t  *Node,
  IN INT32       Depth
  )
{
  NUB_FALLBACK_CTX  *Ctx = (NUB_FALLBACK_CTX *)Arg;
  CONST CHAR8       *Name;
  UINTN              Len = 0;

  if (Depth != 1) {
    return 0;
  }
  Name = (CONST CHAR8 *)dt_prop (Node, "name", &Len);
  if ((Name != NULL) && (Len >= 4) && (AsciiStrnCmp (Name, "iop-", 4) == 0)) {
    Ctx->Found = Node;
    return 1;
  }
  return 0;
}

STATIC
BOOLEAN
ShouldSkipNubProp (
  IN CONST CHAR8  *Key
  )
{
  STATIC CONST CHAR8 *CONST  SkipList[] = {
    "compatible",
    "AAPL,phandle",
    "region-base",
    "region-size",
    "segment-names",
    "segment-ranges",
    "pre-loaded",
    "firmware-name",
    "dram-capacity",
    "coredump-enable",
    "name",
  };
  UINTN  i;

  for (i = 0; i < ARRAY_SIZE (SkipList); i++) {
    if (AsciiStrCmp (Key, SkipList[i]) == 0) {
      return TRUE;
    }
  }
  return FALSE;
}

STATIC
INT32
PackNubPropCb (
  IN VOID         *Arg,
  IN dt_node_t    *Node,
  IN INT32         Depth,
  IN CONST CHAR8  *Key,
  IN VOID         *Val,
  IN UINTN         Len
  )
{
  PROP_PACK_CTX        *Ctx = (PROP_PACK_CTX *)Arg;
  UINTN                 KeyLen;
  UINT32                AlignedOff;
  AURA_PMP_PROP_ENTRY  *Entry;

  (VOID)Node;
  (VOID)Depth;

  if ((Key == NULL) || ShouldSkipNubProp (Key)) {
    return 0;
  }

  KeyLen = AsciiStrnLenS (Key, DT_KEY_LEN);
  if ((KeyLen == 0) || (KeyLen >= AURA_PMP_PROP_NAME_BYTES)) {
    return 0;
  }

  if (Ctx->Count >= Ctx->MaxEntries) {
    Ctx->Overflowed = TRUE;
    return 0;
  }

  AlignedOff = (Ctx->PayloadCursor + 7U) & ~7U;
  if ((Len > Ctx->Capacity) || (AlignedOff > Ctx->Capacity - (UINT32)Len)) {
    Ctx->Overflowed = TRUE;
    return 0;
  }

  Entry = &Ctx->Entries[Ctx->Count++];
  ZeroMem (Entry, sizeof (*Entry));
  CopyMem (Entry->Name, Key, KeyLen);
  Entry->Name[KeyLen] = '\0';
  Entry->DataOffset   = AlignedOff;
  Entry->DataSize     = (UINT32)Len;
  Entry->Flags        = 0;
  Entry->Reserved     = 0;

  if ((Len > 0) && (Val != NULL)) {
    CopyMem (Ctx->Blob + AlignedOff, Val, Len);
  }
  Ctx->PayloadCursor = AlignedOff + (UINT32)Len;
  return 0;
}

STATIC
BOOLEAN
ParseSramKeepFromNode (
  IN  dt_node_t  *Node,
  IN  UINT64      SramBase,
  IN  UINT64      SramSize,
  OUT UINT32     *KeepOffsetOut,
  OUT UINT32     *KeepSizeOut
  )
{
  CONST CHAR8                   *Names;
  CONST AURA_PMP_ADT_SEG_RANGE  *Segs;
  UINTN                          NamesLen = 0;
  UINTN                          SegsLen  = 0;
  UINTN                          SegCount;
  UINTN                          Count     = 0;
  UINTN                          Found     = 0;
  UINTN                          DataIndex = 0;
  UINTN                          Start     = 0;
  UINTN                          i;
  AURA_PMP_ADT_SEG_RANGE         Seg;

  if ((Node == NULL) || (SramSize == 0)) {
    return FALSE;
  }
  Names = (CONST CHAR8 *)dt_prop (Node, "segment-names", &NamesLen);
  Segs  = (CONST AURA_PMP_ADT_SEG_RANGE *)dt_prop (Node, "segment-ranges", &SegsLen);
  if ((Names == NULL) || (Segs == NULL) || (SegsLen == 0) ||
      ((SegsLen % sizeof (AURA_PMP_ADT_SEG_RANGE)) != 0))
  {
    return FALSE;
  }

  SegCount = SegsLen / sizeof (AURA_PMP_ADT_SEG_RANGE);
  for (i = 0; i <= NamesLen; i++) {
    BOOLEAN  Last = (i == NamesLen) || (Names[i] == '\0');
    if ((i < NamesLen) && (Names[i] == '\0') && (i != NamesLen - 1)) {
      return FALSE;
    }
    if (!Last && (Names[i] != ';')) {
      continue;
    }
    if (i == Start) {
      return FALSE;
    }
    if (((i - Start) == 6) && (CompareMem (Names + Start, "__DATA", 6) == 0)) {
      DataIndex = Count;
      Found++;
    }
    Count++;
    if (Last) {
      break;
    }
    Start = i + 1;
  }

  if ((Found != 1) || (Count != SegCount)) {
    return FALSE;
  }

  CopyMem (&Seg, &Segs[DataIndex], sizeof (Seg));
  if ((Seg.Size == 0) || (Seg.Phys < SramBase) ||
      ((Seg.Phys - SramBase) > SramSize) ||
      (Seg.Size > SramSize - (Seg.Phys - SramBase)) ||
      ((Seg.Phys - SramBase) > 0xFFFFFFFFULL) ||
      (((Seg.Phys - SramBase) % 4ULL) != 0) ||
      ((Seg.Size % 4U) != 0))
  {
    return FALSE;
  }

  *KeepOffsetOut = (UINT32)(Seg.Phys - SramBase);
  *KeepSizeOut   = Seg.Size;
  return TRUE;
}

STATIC
UINT32
ClassifyDartType (
  IN CONST CHAR8  *Compat
  )
{
  if ((Compat == NULL) || (Compat[0] == '\0')) {
    return AURA_PMP_DART_NONE;
  }
  if (AsciiStrStr (Compat, "t8152") != NULL || AsciiStrStr (Compat, "gen3") != NULL) {
    return AURA_PMP_DART_GEN3;
  }
  if (AsciiStrStr (Compat, "t8110") != NULL || AsciiStrStr (Compat, "t8122") != NULL ||
      AsciiStrStr (Compat, "t6030") != NULL || AsciiStrStr (Compat, "t6031") != NULL ||
      AsciiStrStr (Compat, "t8132") != NULL || AsciiStrStr (Compat, "t6041") != NULL ||
      AsciiStrStr (Compat, "t8140") != NULL || AsciiStrStr (Compat, "t8142") != NULL ||
      AsciiStrStr (Compat, "t6050") != NULL)
  {
    return AURA_PMP_DART_T8110;
  }
  if (AsciiStrStr (Compat, "t6000") != NULL || AsciiStrStr (Compat, "t6020") != NULL) {
    return AURA_PMP_DART_T6000;
  }
  if (AsciiStrStr (Compat, "t8020") != NULL || AsciiStrStr (Compat, "t8103") != NULL) {
    return AURA_PMP_DART_T8020;
  }
  return AURA_PMP_DART_T8110;
}

EFI_STATUS
AuraInstallPmpTable (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  )
{
  dt_node_t                  *ArmIo;
  dt_node_t                  *Chosen;
  dt_node_t                  *Pmgr;
  dt_node_t                  *PmpNode;
  dt_node_t                  *NubNode;
  dt_node_t                  *DartNode = NULL;
  PMP_FIND_CTX                PmpFind;
  CHAR8                       NubName[64];
  VOID                       *HandoffPages;
  AURA_PMP_HANDOFF_HEADER    *Hdr;
  UINT32                      PropTableOff;
  UINT32                      PayloadStartOff;
  PROP_PACK_CTX               PackCtx;
  UINT32                      PtdRegIdx = 0xFFFFFFFFU;
  UINT32                      SramRegIdx = 0xFFFFFFFFU;
  UINT32                      IommuPh = 0;
  UINT32                      Val32 = 0;
  UINT64                      Val64 = 0;
  UINT64                      HandoffPhys;
  AML_ROOT_NODE_HANDLE        Root = NULL;
  AML_OBJECT_NODE_HANDLE      Scope = NULL;
  AML_OBJECT_NODE_HANDLE      Dev = NULL;
  AML_OBJECT_NODE_HANDLE      Dsd = NULL;
  AML_OBJECT_NODE_HANDLE      DsdPkg = NULL;
  EFI_ACPI_DESCRIPTION_HEADER *Table = NULL;
  UINTN                       TableHandle = 0;
  EFI_STATUS                  Status;

  if (AcpiTable == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  ArmIo = dt_get ("/arm-io");
  if (ArmIo == NULL) {
    return EFI_NOT_FOUND;
  }

  ZeroMem (&PmpFind, sizeof (PmpFind));
  dt_parse (ArmIo, 0, NULL, FindPmpChildCb, &PmpFind, NULL, NULL);
  PmpNode = (PmpFind.MatchByType != NULL) ? PmpFind.MatchByType : PmpFind.MatchByName;
  if (PmpNode == NULL) {
    return EFI_NOT_FOUND;
  }

  /*
   * Allocate 64 KiB-aligned EfiReservedMemoryType handoff buffer using plain
   * AllocateReservedPages() (NEVER AllocateAlignedReservedPages() on AArch64).
   */
  HandoffPages = AllocateReservedPages (EFI_SIZE_TO_PAGES (AURA_PMP_HANDOFF_ALLOC_BYTES));
  if (HandoffPages == NULL) {
    DEBUG ((DEBUG_ERROR, "Aura PMP: AllocateReservedPages(%u) failed\n", AURA_PMP_HANDOFF_ALLOC_BYTES));
    return EFI_OUT_OF_RESOURCES;
  }
  ZeroMem (HandoffPages, AURA_PMP_HANDOFF_ALLOC_BYTES);
  Hdr = (AURA_PMP_HANDOFF_HEADER *)HandoffPages;
  Hdr->Magic   = AURA_PMP_HANDOFF_MAGIC;
  Hdr->Version = AURA_PMP_HANDOFF_VERSION;

  CopyNodeStringProp (PmpNode, "name", Hdr->PmpNodeName, sizeof (Hdr->PmpNodeName));
  CopyNodeStringProp (PmpNode, "compatible", Hdr->PmpCompat, sizeof (Hdr->PmpCompat));
  if (AsciiStrStr (Hdr->PmpCompat, "ascwrap-v8") != NULL) {
    Hdr->Flags |= AURA_PMP_FLAG_ASCWRAP_V8;
  }

  /* Find child iop-<name>-nub */
  NubNode = NULL;
  if (Hdr->PmpNodeName[0] != '\0') {
    AsciiSPrint (NubName, sizeof (NubName), "iop-%a-nub", Hdr->PmpNodeName);
    NubNode = dt_node (PmpNode, NubName);
  }
  if (NubNode == NULL) {
    NUB_FALLBACK_CTX  NubCtx = { NULL };
    dt_parse (PmpNode, 0, NULL, FindIopNubFallbackCb, &NubCtx, NULL, NULL);
    NubNode = NubCtx.Found;
  }

  /* Read /chosen SoC & board identity */
  Chosen = dt_get ("/chosen");
  if (Chosen != NULL) {
    if (ReadNodeU32Exact (Chosen, "chip-id", &Val32)) {
      Hdr->ChipId = Val32;
    }
    if (ReadNodeU32Exact (Chosen, "chip-revision", &Val32)) {
      Hdr->ChipRevision = Val32;
    }
    if (ReadNodeU32Exact (Chosen, "board-id", &Val32)) {
      Hdr->BoardId = Val32;
      Hdr->Flags  |= AURA_PMP_FLAG_HAS_BOARD_ID;
    }
    if (ReadNodeU32Exact (Chosen, "dram-vendor-id", &Val32)) {
      Hdr->DramVendorId = Val32;
      Hdr->Flags       |= AURA_PMP_FLAG_HAS_DRAM_VENDOR_ID;
    }
    if (ReadNodeU32Exact (Chosen, "dram-capacity", &Val32)) {
      Hdr->DramCapacity = Val32;
      Hdr->Flags       |= AURA_PMP_FLAG_HAS_DRAM_CAPACITY;
    }
    if (ReadNodeU32Exact (Chosen, "dram-channel-disable", &Val32)) {
      Hdr->DramChannelDisable = Val32;
      Hdr->Flags             |= AURA_PMP_FLAG_HAS_DRAM_CH_DIS;
    }
    if (ReadNodeU32Exact (Chosen, "soc-chip-variant", &Val32)) {
      Hdr->SocChipVariant = Val32;
      Hdr->Flags         |= AURA_PMP_FLAG_HAS_CHIP_VARIANT;
    }
  }
  if (Hdr->ChipId == 0x8103U) {
    Hdr->Flags |= AURA_PMP_FLAG_PMP_V1;
  }

  /* Optional nub scalars override/supplement /chosen */
  if (NubNode != NULL) {
    if (ReadNodeU32Exact (NubNode, "dram-capacity", &Val32)) {
      Hdr->DramCapacity = Val32;
      Hdr->Flags       |= AURA_PMP_FLAG_HAS_DRAM_CAPACITY;
    }
    if (ReadNodeU32Exact (NubNode, "dram-channel-disable", &Val32)) {
      Hdr->DramChannelDisable = Val32;
      Hdr->Flags             |= AURA_PMP_FLAG_HAS_DRAM_CH_DIS;
    }
    if (ReadNodeU32Exact (NubNode, "pmc-msg-disabled", &Val32)) {
      Hdr->PmcMsgDisabled = Val32;
      Hdr->Flags         |= AURA_PMP_FLAG_HAS_PMC_MSG_DIS;
    }
    if (ReadNodeU32Exact (NubNode, "soc-chip-variant", &Val32)) {
      Hdr->SocChipVariant = Val32;
      Hdr->Flags         |= AURA_PMP_FLAG_HAS_CHIP_VARIANT;
    }
  }

  /* /arm-io/pmgr metadata (pmc, pmc-pmgr, base) */
  Pmgr = dt_node (ArmIo, "pmgr");
  if (Pmgr != NULL) {
    UINT64  PmgrBase = 0, PmgrSize = 0;
    if (dt_node_reg (Pmgr, 0, &PmgrBase, &PmgrSize) == 0) {
      Hdr->PmgrBase = PmgrBase;
      Hdr->PmgrSize = PmgrSize;
      Hdr->Flags   |= AURA_PMP_FLAG_HAS_PMGR;
    }
    if (ReadNodeU32Exact (Pmgr, "pmc", &Val32)) {
      Hdr->Pmc    = Val32;
      Hdr->Flags |= AURA_PMP_FLAG_HAS_PMC;
    }
    if (ReadNodeU32Exact (Pmgr, "pmc-pmgr", &Val32)) {
      Hdr->PmcPmgr = Val32;
      Hdr->Flags  |= AURA_PMP_FLAG_HAS_PMC_PMGR;
    }
  }

  /* Clock/power gates */
  {
    UINTN          CgLen = 0;
    CONST UINT32  *Cg    = (CONST UINT32 *)dt_prop (PmpNode, "clock-gates", &CgLen);
    if ((Cg == NULL) || (CgLen < sizeof (UINT32))) {
      Cg = (CONST UINT32 *)dt_prop (PmpNode, "power-gates", &CgLen);
    }
    if ((Cg != NULL) && (CgLen >= sizeof (UINT32))) {
      UINT32  Cnt = (UINT32)(CgLen / sizeof (UINT32));
      if (Cnt > AURA_PMP_MAX_CLOCK_GATES) {
        Cnt = AURA_PMP_MAX_CLOCK_GATES;
      }
      Hdr->ClockGateCount = Cnt;
      CopyMem (Hdr->ClockGates, Cg, Cnt * sizeof (UINT32));
    }
  }

  /* ASC & MBOX from reg[0] */
  {
    UINT64  Reg0Base = 0, Reg0Size = 0;
    if (dt_node_reg (PmpNode, 0, &Reg0Base, &Reg0Size) == 0) {
      Hdr->AscBase = Reg0Base;
      Hdr->AscSize = (Reg0Size >= 0x4000ULL) ? 0x4000ULL : Reg0Size;
      if ((Hdr->Flags & AURA_PMP_FLAG_ASCWRAP_V8) != 0U) {
        Hdr->MboxBase = Reg0Base;
        Hdr->MboxSize = (Reg0Size >= 0x4000ULL) ? 0x4000ULL : Reg0Size;
      } else {
        /* Universal ASCwrap v4/v6 layout across M1..M5: MBOX at ASC + 0x8000 */
        Hdr->MboxBase = Reg0Base + 0x8000ULL;
        Hdr->MboxSize = 0x4000ULL;
      }
    }
  }

  /* PMS SRAM from iop-<name>-nub region-base/region-size, fallback reg[2] */
  if ((NubNode != NULL) &&
      ReadNodeU64Exact (NubNode, "region-base", &Hdr->SramBase) &&
      ReadNodeU64Exact (NubNode, "region-size", &Hdr->SramSize) &&
      (Hdr->SramBase != 0ULL) && (Hdr->SramSize >= 0x40000ULL))
  {
    /* Cross-match which reg[] index holds SRAM so we exclude it from PIO ranges */
    for (UINT32 r = 0; r < 16U; r++) {
      UINT64  rb = 0, rs = 0;
      if (dt_node_reg (PmpNode, r, &rb, &rs) != 0) {
        break;
      }
      if (rb == Hdr->SramBase) {
        SramRegIdx = r;
        break;
      }
    }
  } else {
    UINT64  rb = 0, rs = 0;
    if (dt_node_reg (PmpNode, 2, &rb, &rs) == 0) {
      Hdr->SramBase = rb;
      Hdr->SramSize = rs;
      SramRegIdx    = 2;
    }
  }

  /* SRAM __DATA backup range (optional) */
  if (Hdr->SramBase != 0ULL) {
    UINT32  KeepOff = 0, KeepSz = 0;
    if (ParseSramKeepFromNode (PmpNode, Hdr->SramBase, Hdr->SramSize, &KeepOff, &KeepSz) ||
        ParseSramKeepFromNode (NubNode, Hdr->SramBase, Hdr->SramSize, &KeepOff, &KeepSz))
    {
      Hdr->SramKeepOffset = KeepOff;
      Hdr->SramKeepSize   = KeepSz;
      Hdr->Flags         |= AURA_PMP_FLAG_HAS_SRAM_KEEP;
    }
  }

  /* PTD aperture via ptd-update-reg-index */
  if (ReadNodeU32Exact (PmpNode, "ptd-update-reg-index", &PtdRegIdx)) {
    UINT64  UpdBase = 0, UpdSize = 0;
    if ((dt_node_reg (PmpNode, PtdRegIdx, &UpdBase, &UpdSize) == 0) &&
        (UpdBase >= 0x10000ULL))
    {
      Hdr->PtdBase         = UpdBase - 0x10000ULL;
      Hdr->PtdUpdateOffset = 0x10000U;
      Hdr->PtdSize         = (UpdSize > 0x10000ULL) ? (0x10000ULL + UpdSize) : 0x20000ULL;
      Hdr->Flags          |= AURA_PMP_FLAG_HAS_PTD;
    }
  }

  /* Collect PIO ranges from remaining reg[] entries */
  {
    UINT32  PioCnt = 0;
    for (UINT32 r = 2; r < 64U && PioCnt < AURA_PMP_MAX_PIO_RANGES; r++) {
      UINT64  rb = 0, rs = 0;
      if (dt_node_reg (PmpNode, r, &rb, &rs) != 0) {
        break;
      }
      if ((r == SramRegIdx) || (r == PtdRegIdx)) {
        continue;
      }
      if ((rs == 0ULL) || (rs > 0x1000000ULL)) {
        continue;
      }
      Hdr->PioRanges[PioCnt].PhysBase = rb;
      Hdr->PioRanges[PioCnt].Size     = rs;
      PioCnt++;
    }
    Hdr->PioRangeCount = PioCnt;
  }

  /* Resolve PMP DART via iommu-parent phandle (mapper -> parent DART) */
  if (ReadNodeU32Exact (PmpNode, "iommu-parent", &IommuPh) && (IommuPh != 0U)) {
    PHANDLE_FIND_CTX  PhCtx = { IommuPh, NULL };
    dt_parse (ArmIo, 0, NULL, FindPhandleCb, &PhCtx, NULL, NULL);
    if (PhCtx.Found != NULL) {
      CONST CHAR8  *FoundType = (CONST CHAR8 *)dt_prop (PhCtx.Found, "device_type", NULL);
      if ((FoundType != NULL) && (AsciiStrCmp (FoundType, "dart") == 0)) {
        DartNode     = PhCtx.Found;
        Hdr->DartSid = 0U;
      } else {
        /* Mapper child (e.g. dart-pmp0/mapper-pmp0): reg[0] is SID, parent is DART */
        UINT32  SidVal = 0;
        if (ReadNodeU32Exact (PhCtx.Found, "reg", &SidVal)) {
          Hdr->DartSid = SidVal;
        }
        DartNode = dt_node_parent (PhCtx.Found);
      }
    }
  }
  if (DartNode == NULL) {
    DartNode = dt_node (ArmIo, "dart-pmp");
    if (DartNode == NULL) {
      DartNode = dt_node (ArmIo, "dart-pmp0");
    }
    Hdr->DartSid = 0U;
  }

  if (DartNode != NULL) {
    UINT64  Db = 0, Ds = 0;
    if (dt_node_reg (DartNode, 0, &Db, &Ds) == 0) {
      Hdr->DartBase = Db;
      Hdr->DartSize = (Ds >= 0x4000ULL) ? Ds : 0x4000ULL;
      Hdr->Flags   |= AURA_PMP_FLAG_HAS_DART;
      CopyNodeStringProp (DartNode, "compatible", Hdr->DartCompat, sizeof (Hdr->DartCompat));
      Hdr->DartType = ClassifyDartType (Hdr->DartCompat);
      if (ReadNodeU32Exact (DartNode, "page-size", &Val32) && (Val32 != 0U)) {
        Hdr->DartPageSize = Val32;
      } else {
        Hdr->DartPageSize = 16384U;
      }
      if (ReadNodeU64Exact (DartNode, "vm-base", &Val64)) {
        Hdr->DartVmBase = Val64;
        Hdr->Flags     |= AURA_PMP_FLAG_HAS_DART_VM;
      }
      if (ReadNodeU64Exact (DartNode, "vm-size", &Val64)) {
        Hdr->DartVmSize = Val64;
      }
    }
  }

  /* Pack all iop-<name>-nub properties verbatim for dynamic IOREG & PTD/DVFS parsing */
  PropTableOff    = (UINT32)((sizeof (AURA_PMP_HANDOFF_HEADER) + 7U) & ~7U);
  PayloadStartOff = PropTableOff + (AURA_PMP_MAX_PROPS * sizeof (AURA_PMP_PROP_ENTRY));
  PayloadStartOff = (PayloadStartOff + 7U) & ~7U;

  ZeroMem (&PackCtx, sizeof (PackCtx));
  PackCtx.Blob          = (UINT8 *)HandoffPages;
  PackCtx.Capacity      = AURA_PMP_HANDOFF_ALLOC_BYTES;
  PackCtx.Entries       = (AURA_PMP_PROP_ENTRY *)((UINT8 *)HandoffPages + PropTableOff);
  PackCtx.MaxEntries    = AURA_PMP_MAX_PROPS;
  PackCtx.Count         = 0;
  PackCtx.PayloadCursor = PayloadStartOff;
  PackCtx.Overflowed    = FALSE;

  if (NubNode != NULL) {
    dt_parse (NubNode, -1, NULL, NULL, NULL, PackNubPropCb, &PackCtx);
  }

  Hdr->PropCount       = PackCtx.Count;
  Hdr->PropTableOffset = PropTableOff;
  Hdr->PayloadOffset   = PayloadStartOff;
  Hdr->PayloadSize     = PackCtx.PayloadCursor - PayloadStartOff;
  Hdr->TotalSize       = (PackCtx.PayloadCursor + 7U) & ~7U;
  if (Hdr->TotalSize > AURA_PMP_HANDOFF_ALLOC_BYTES) {
    Hdr->TotalSize = AURA_PMP_HANDOFF_ALLOC_BYTES;
  }
  Hdr->Crc32 = AuraPmpCrc32 ((CONST UINT8 *)HandoffPages + 16U, Hdr->TotalSize - 16U);

  /* Ensure reserved memory is visible to non-coherent/Windows reads cleanly */
  WriteBackDataCacheRange (HandoffPages, AURA_PMP_HANDOFF_ALLOC_BYTES);

  HandoffPhys = (UINT64)(UINTN)HandoffPages;

  /* Emit SSDT \_SB.PMP0 (_HID "AURAPMP0", empty _CRS, PMPB/PMPH/PMPL + _DSD) */
  Status = AmlCodeGenDefinitionBlock ("SSDT", "AURORA", "AURAPMP0", 1, &Root);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  Status = AmlCodeGenScope ("\\_SB_", Root, &Scope);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  Status = AmlCodeGenDevice ("PMP0", Scope, &Dev);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  Status = AmlCodeGenNameString ("_HID", "AURAPMP0", Dev, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  Status = AmlCodeGenNameInteger ("_UID", 0, Dev, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  Status = AmlCodeGenNameInteger ("_CCA", 1, Dev, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  Status = AmlCodeGenNameInteger ("_STA", 0x0F, Dev, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  Status = AmlCodeGenMethodRetInteger ("PMPB", HandoffPhys & 0xFFFFFFFFULL, 0, FALSE, 0, Dev, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  Status = AmlCodeGenMethodRetInteger ("PMPH", HandoffPhys >> 32, 0, FALSE, 0, Dev, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  Status = AmlCodeGenMethodRetInteger ("PMPL", (UINT64)AURA_PMP_HANDOFF_ALLOC_BYTES, 0, FALSE, 0, Dev, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlCodeGenNamePackage ("_DSD", Dev, &Dsd);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  Status = AmlAddDeviceDataDescriptorPackage (&gAppleAnsDsdPropertiesGuid, Dsd, &DsdPkg);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  Status = AmlAddNameIntegerPackage ("aura,chip-id", Hdr->ChipId, DsdPkg);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  Status = AmlAddNameIntegerPackage ("aura,pmp-handoff-phys", HandoffPhys, DsdPkg);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  Status = AmlAddNameIntegerPackage ("aura,pmp-handoff-size", AURA_PMP_HANDOFF_ALLOC_BYTES, DsdPkg);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlSerializeDefinitionBlock (Root, &Table);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AcpiTable->InstallAcpiTable (AcpiTable, Table, Table->Length, &TableHandle);
  if (!EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_INIT | DEBUG_INFO,
      "Aura PMP: AURAPMP0 published from /arm-io/%a (chip=0x%x bdid=%u dvid=%u asc=0x%lx sram=0x%lx ptd=0x%lx dart=0x%lx sid=%u props=%u%a blob=0x%lx size=%u)\n",
      Hdr->PmpNodeName,
      Hdr->ChipId,
      Hdr->BoardId,
      Hdr->DramVendorId,
      Hdr->AscBase,
      Hdr->SramBase,
      Hdr->PtdBase,
      Hdr->DartBase,
      Hdr->DartSid,
      Hdr->PropCount,
      PackCtx.Overflowed ? " [OVERFLOW]" : "",
      HandoffPhys,
      Hdr->TotalSize
      ));
  }

Done:
  if (Table != NULL) {
    FreePool (Table);
  }
  if (Root != NULL) {
    AmlDeleteTree (Root);
  }
  /* Never FreePages(HandoffPages) on AArch64; reserved pages stay harmless. */
  return Status;
}
