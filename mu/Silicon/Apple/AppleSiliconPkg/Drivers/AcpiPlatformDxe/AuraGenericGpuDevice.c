/* SPDX-License-Identifier: MIT */
/*
 * Generic live-ADT unified Apple Silicon GPU + Display ACPI publisher.
 *
 * Synthesizes \_SB.GPU0 (_HID "AURAAGX0", SoC-specific _CID) directly from the
 * live iBoot ADT (/chosen/chip-id, /chosen/board-id, /arm-io/sgx,
 * /arm-io/gfx-asc, optional /arm-io/gfx1-asc, /arm-io/disp0, /arm-io/dcp,
 * /arm-io/dart-disp0, /arm-io/dart-dcp).
 *
 * Produces the exact 16-entry QWordMemory _CRS shape validated by Glass
 * agxw_multi_unified_resources():
 *   Single-ASC: [0..1] 2 GPU MMIO + [2..8] 7 Cacheable carveouts + [9..15] 7 display windows
 *   Dual-ASC:   [0..2] 3 GPU MMIO + [3..8] 6 Cacheable carveouts + [9..15] 7 display windows
 */
#include <PiDxe.h>
#include <IndustryStandard/Acpi.h>
#include <Library/AmlLib/AmlLib.h>
#include <Library/AppleDTLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>

#include "AuraAcpiPatchHelpers.h"
#include "AuraGenericGpuDevice.h"

#define AURA_GEN_GPU_TOTAL_WINDOWS    16U
#define AURA_GEN_GPU_CARVEOUT_MAX_LO  0x1000000ULL /* 16 MiB (handoff/ttbat/pt/l2) */
#define AURA_GEN_GPU_CARVEOUT_MAX_FW  0x2000000ULL /* 32 MiB (fw text/data/ro) */
#define AURA_GEN_GPU_MMIO_CAP         0x2000000ULL /* 32 MiB sgx cap (< 64 MiB KMD limit) */

STATIC CONST EFI_GUID  mGenericGpuDsdGuid = {
  0xdaffd814, 0x6eba, 0x4d8c,
  { 0x8a, 0x91, 0xbc, 0x9b, 0xbf, 0x4a, 0xa3, 0x01 }
};

#pragma pack(push, 1)
typedef struct {
  UINT64  Phys;
  UINT64  Virt;
  UINT64  Remap;
  UINT32  Size;
  UINT32  Flags;
} AURA_GEN_ADT_SEG_RANGE;
#pragma pack(pop)

typedef struct {
  UINT64   Base;
  UINT64   Size;
  BOOLEAN  Cacheable;
} AURA_GEN_WINDOW;

STATIC
BOOLEAN
SelectGenericGpuSocInfo (
  IN  UINT32       ChipId,
  IN  UINT32       BoardId,
  IN  BOOLEAN      HasBoardId,
  OUT CONST CHAR8  **CidOut,
  OUT UINT32       *OasBitsOut
  )
{
  UINT32  DieCount    = 1U;
  UINT32  GpuClusters = 0U;

  (VOID)AuraDtReadU32 ("/arm-io", "die-count", &DieCount);
  (VOID)AuraDtReadU32 ("/arm-io/sgx", "gpu-num-clusters", &GpuClusters);

  switch (ChipId) {
    case 0x8103U: *CidOut = "AURA8101"; *OasBitsOut = 40U; return TRUE;
    case 0x8112U: *CidOut = "AURA8112"; *OasBitsOut = 40U; return TRUE;
    case 0x6000U: *CidOut = "AURA6000"; *OasBitsOut = 42U; return TRUE;
    case 0x6001U: *CidOut = "AURA6001"; *OasBitsOut = 42U; return TRUE;
    case 0x6002U: *CidOut = "AURA6002"; *OasBitsOut = 42U; return TRUE;
    case 0x6020U: *CidOut = "AURA6020"; *OasBitsOut = 42U; return TRUE;
    case 0x6021U: *CidOut = "AURA6021"; *OasBitsOut = 42U; return TRUE;
    case 0x6022U: *CidOut = "AURA6022"; *OasBitsOut = 42U; return TRUE;
    case 0x8122U: *CidOut = "AURA8122"; *OasBitsOut = 42U; return TRUE;
    case 0x6030U: *CidOut = "AURA6030"; *OasBitsOut = 42U; return TRUE;
    case 0x6031U: *CidOut = "AURA6031"; *OasBitsOut = 42U; return TRUE;
    case 0x6032U:
      /* T6032 (M3 Ultra) is explicitly refused. */
      return FALSE;
    case 0x8132U: *CidOut = "AURA8132"; *OasBitsOut = 42U; return TRUE;
    case 0x6040U: *CidOut = "AURA6040"; *OasBitsOut = 42U; return TRUE;
    case 0x6041U: *CidOut = "AURA6041"; *OasBitsOut = 42U; return TRUE;
    case 0x8140U: *CidOut = "AURA8140"; *OasBitsOut = 42U; return TRUE;
    case 0x8142U:
      *CidOut     = (HasBoardId && (BoardId == 0x22U)) ? "AURA8174" : "AURA8171";
      *OasBitsOut = 42U;
      return TRUE;
    case 0x6050U:
      if ((DieCount >= 2U) || (GpuClusters >= 8U)) {
        *CidOut = "AURA6052";
      } else if (GpuClusters >= 4U) {
        *CidOut = "AURA6051";
      } else {
        *CidOut = "AURA6050";
      }
      *OasBitsOut = 42U;
      return TRUE;
    case 0x8152U: *CidOut = "AURA8151"; *OasBitsOut = 42U; return TRUE;
    default:
      return FALSE;
  }
}

STATIC
BOOLEAN
ReadValidIrq0 (
  IN  dt_node_t  *Node,
  OUT UINT32     *IrqOut
  )
{
  CONST UINT32  *Irqs;
  UINTN         Len = 0;

  if ((Node == NULL) || (IrqOut == NULL)) {
    return FALSE;
  }
  Irqs = (CONST UINT32 *)dt_node_prop (Node, "interrupts", &Len);
  if ((Irqs == NULL) || (Len < sizeof (UINT32)) || (Irqs[0] == 0U) || (Irqs[0] >= 1020U)) {
    return FALSE;
  }
  *IrqOut = Irqs[0];
  return TRUE;
}

STATIC
EFI_STATUS
AddGenericGpuMmio (
  IN AML_OBJECT_NODE_HANDLE  CrsNode,
  IN UINT64                  Base,
  IN UINT64                  Length,
  IN BOOLEAN                 Cacheable
  )
{
  return AmlCodeGenRdQWordMemory (
           TRUE,
           TRUE,
           TRUE,
           TRUE,
           Cacheable ? AmlMemoryCacheable : AmlMemoryNonCacheable,
           TRUE,
           0,
           Base,
           Base + Length - 1ULL,
           0,
           Length,
           0,
           NULL,
           AmlAddressRangeMemory,
           TRUE,
           CrsNode,
           NULL
           );
}

EFI_STATUS
AuraInstallGenericGpuTable (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  )
{
  dt_node_t                    *Chosen;
  CONST VOID                   *MarkerProp;
  UINTN                        MarkerLen = 0;
  UINT32                       MarkerVal = 0;
  UINT32                       ChipId    = 0;
  UINT32                       BoardId   = 0;
  BOOLEAN                      HasBoardId;
  CONST CHAR8                  *SocCid = NULL;
  UINT32                       OasBits = 42U;
  UINT64                       DramMin;
  UINT64                       DramLimit;
  dt_node_t                    *Sgx, *GfxAsc, *Gfx1Asc, *Disp0, *Dcp, *DartDisp0, *DartDcp;
  BOOLEAN                      SingleAsc;
  UINTN                        MmioCount;
  AURA_GEN_WINDOW              Win[AURA_GEN_GPU_TOTAL_WINDOWS];
  UINT32                       Irqs[3];
  UINTN                        IrqCount = 0;
  UINTN                        i, j;
  AML_ROOT_NODE_HANDLE         Root = NULL;
  AML_OBJECT_NODE_HANDLE       Scope = NULL;
  AML_OBJECT_NODE_HANDLE       Dev = NULL;
  AML_OBJECT_NODE_HANDLE       Crs = NULL;
  AML_OBJECT_NODE_HANDLE       Dsd = NULL;
  AML_OBJECT_NODE_HANDLE       DsdPkg = NULL;
  EFI_ACPI_DESCRIPTION_HEADER  *Table = NULL;
  UINTN                        TableHandle = 0;
  EFI_STATUS                   Status;

  if (AcpiTable == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Chosen = dt_get ("/chosen");
  MarkerProp = (Chosen != NULL) ? dt_prop (Chosen, AURA_GENERIC_UNIFIED_DISPLAY_MARKER, &MarkerLen) : NULL;
  if ((MarkerProp == NULL) || (MarkerLen != sizeof (MarkerVal))) {
    return EFI_NOT_FOUND;
  }
  CopyMem (&MarkerVal, MarkerProp, sizeof (MarkerVal));
  if (MarkerVal != 1U) {
    return EFI_NOT_FOUND;
  }

  if (!AuraDtReadU32 ("/chosen", "chip-id", &ChipId)) {
    return EFI_NOT_FOUND;
  }
  HasBoardId = AuraDtReadU32 ("/chosen", "board-id", &BoardId);

  if (!SelectGenericGpuSocInfo (ChipId, BoardId, HasBoardId, &SocCid, &OasBits)) {
    DEBUG ((DEBUG_WARN, "Aura Generic GPU: unsupported or refused chip-id 0x%x; withholding AURAAGX0\n", ChipId));
    return EFI_NOT_FOUND;
  }

  Sgx       = dt_get ("/arm-io/sgx");
  GfxAsc    = dt_get ("/arm-io/gfx-asc");
  Gfx1Asc   = dt_get ("/arm-io/gfx1-asc");
  Disp0     = dt_get ("/arm-io/disp0");
  Dcp       = dt_get ("/arm-io/dcp");
  DartDisp0 = dt_get ("/arm-io/dart-disp0");
  DartDcp   = dt_get ("/arm-io/dart-dcp");
  if ((Sgx == NULL) || (GfxAsc == NULL) || (Disp0 == NULL) ||
      (Dcp == NULL) || (DartDisp0 == NULL) || (DartDcp == NULL))
  {
    DEBUG ((DEBUG_WARN, "Aura Generic GPU: missing required GPU/display ADT nodes; withholding AURAAGX0\n"));
    return EFI_NOT_FOUND;
  }

  SingleAsc = (Gfx1Asc == NULL);
  MmioCount = SingleAsc ? 2U : 3U;
  DramMin   = (OasBits <= 40U) ? 0x800000000ULL : 0x10000000000ULL;
  DramLimit = (1ULL << OasBits);

  ZeroMem (Win, sizeof (Win));

  /* 1. GPU MMIO windows: [0]=sgx, [1]=gfx-asc, optional [2]=gfx1-asc. */
  if ((dt_node_reg (Sgx, 0, &Win[0].Base, &Win[0].Size) != 0) ||
      (dt_node_reg (GfxAsc, 0, &Win[1].Base, &Win[1].Size) != 0))
  {
    return EFI_NOT_FOUND;
  }
  if (!SingleAsc && (dt_node_reg (Gfx1Asc, 0, &Win[2].Base, &Win[2].Size) != 0)) {
    return EFI_NOT_FOUND;
  }

  /* Clamp sgx MMIO below gfx-asc / gfx1-asc (and <= 32 MiB) so Windows PnP sees
   * pairwise-disjoint 16-KiB-aligned windows. */
  if (Win[0].Size > AURA_GEN_GPU_MMIO_CAP) {
    Win[0].Size = AURA_GEN_GPU_MMIO_CAP;
  }
  for (i = 1U; i < MmioCount; i++) {
    if ((Win[i].Base > Win[0].Base) && (Win[0].Base + Win[0].Size > Win[i].Base)) {
      Win[0].Size = (Win[i].Base - Win[0].Base) & ~(AURA_GPU_PAGE_SIZE - 1ULL);
    }
    if ((Win[i].Size > 0ULL) && ((Win[i].Size & (AURA_GPU_PAGE_SIZE - 1ULL)) != 0ULL)) {
      Win[i].Size = (Win[i].Size + (AURA_GPU_PAGE_SIZE - 1ULL)) & ~(AURA_GPU_PAGE_SIZE - 1ULL);
    }
  }
  Win[0].Size &= ~(AURA_GPU_PAGE_SIZE - 1ULL);

  /* 2. Cacheable GPU iBoot carveouts: [2..8] (single-ASC) or [3..8] (dual-ASC). */
  if (SingleAsc) {
    STATIC CONST CHAR8  *kSingleNames[7] = {
      "gfx-handoff", "gpu-region", "gfx-shared-region", "gfx-shared-l2-region",
      NULL, "gfx-data", "gfx-data-shared-ro"
    };
    CONST VOID              *SegProp;
    UINTN                   SegLen = 0;
    AURA_GEN_ADT_SEG_RANGE  Seg0;

    SegProp = dt_node_prop (GfxAsc, "segment-ranges", &SegLen);
    if ((SegProp == NULL) || (SegLen < sizeof (Seg0))) {
      DEBUG ((DEBUG_WARN, "Aura Generic GPU: /arm-io/gfx-asc segment-ranges missing\n"));
      return EFI_NOT_FOUND;
    }
    CopyMem (&Seg0, SegProp, sizeof (Seg0));

    for (i = 0; i < 7U; i++) {
      CHAR8   PropName[40];
      UINT64  B = 0, L = 0;
      if (i == 4U) {
        B = Seg0.Phys;
        L = (UINT64)Seg0.Size;
      } else {
        AsciiSPrint (PropName, sizeof (PropName), "%a-base", kSingleNames[i]);
        if (!AuraDtReadU64 ("/arm-io/sgx", PropName, &B)) { return EFI_NOT_FOUND; }
        AsciiSPrint (PropName, sizeof (PropName), "%a-size", kSingleNames[i]);
        if (!AuraDtReadU64 ("/arm-io/sgx", PropName, &L)) { return EFI_NOT_FOUND; }
      }
      Win[2U + i].Base      = B;
      Win[2U + i].Size      = L;
      Win[2U + i].Cacheable = TRUE;
    }
  } else {
    STATIC CONST CHAR8  *kDualNames[6] = {
      "gfx-handoff", "gpu-region", "gfx-shared-region",
      "gfx-shared-l2-region", "gfx-data", "gfx1-data"
    };
    for (i = 0; i < 6U; i++) {
      CHAR8   PropName[40];
      UINT64  B = 0, L = 0;
      AsciiSPrint (PropName, sizeof (PropName), "%a-base", kDualNames[i]);
      if (!AuraDtReadU64 ("/arm-io/sgx", PropName, &B)) { return EFI_NOT_FOUND; }
      AsciiSPrint (PropName, sizeof (PropName), "%a-size", kDualNames[i]);
      if (!AuraDtReadU64 ("/arm-io/sgx", PropName, &L)) { return EFI_NOT_FOUND; }
      Win[3U + i].Base      = B;
      Win[3U + i].Size      = L;
      Win[3U + i].Cacheable = TRUE;
    }
  }

  /* 3. Display MMIO windows [9..15]:
   *    [9]=disp0 reg[0], [10]=disp0 reg[1], [11]=dart-disp0 reg[0],
   *    [12]=dart-dcp reg[0], [13]=disp0 reg[2], [14]=disp0 reg[3], [15]=disp0 reg[4]. */
  if ((dt_node_reg (Disp0, 0, &Win[9].Base, &Win[9].Size) != 0) ||
      (dt_node_reg (Disp0, 1, &Win[10].Base, &Win[10].Size) != 0) ||
      (dt_node_reg (DartDisp0, 0, &Win[11].Base, &Win[11].Size) != 0) ||
      (dt_node_reg (DartDcp, 0, &Win[12].Base, &Win[12].Size) != 0) ||
      (dt_node_reg (Disp0, 2, &Win[13].Base, &Win[13].Size) != 0))
  {
    return EFI_NOT_FOUND;
  }
  if (dt_node_reg (Disp0, 3, &Win[14].Base, &Win[14].Size) != 0) {
    UINT64  DcpVbar = 0, DcpSz = 0;
    if (dt_node_reg (Dcp, 1, &DcpVbar, &DcpSz) != 0) {
      return EFI_NOT_FOUND;
    }
    Win[14].Base = DcpVbar & ~0x7FFFFFULL;
    Win[14].Size = 0x800000ULL;
  }
  if (dt_node_reg (Disp0, 4, &Win[15].Base, &Win[15].Size) != 0) {
    return EFI_NOT_FOUND;
  }

  /* Clamp disp-0 size below disp-1..4 / dart-disp0 / dart-dcp when disp0 reg[0]
   * spans the entire display subsystem aperture (e.g. 0x4000000 on T603x). */
  for (i = 10U; i < AURA_GEN_GPU_TOTAL_WINDOWS; i++) {
    if ((Win[i].Base > Win[9].Base) && (Win[9].Base + Win[9].Size > Win[i].Base)) {
      Win[9].Size = (Win[i].Base - Win[9].Base) & ~(AURA_GPU_PAGE_SIZE - 1ULL);
    }
  }

  /* 4. Strict validation matching Glass agxw_multi_unified_resources(). */
  for (i = 0; i < AURA_GEN_GPU_TOTAL_WINDOWS; i++) {
    if ((Win[i].Size == 0ULL) ||
        (Win[i].Base > MAX_UINT64 - Win[i].Size) ||
        (((Win[i].Base | Win[i].Size) & (AURA_GPU_PAGE_SIZE - 1ULL)) != 0ULL) ||
        AuraAcpiOverlapsSystemMemory (Win[i].Base, Win[i].Size))
    {
      DEBUG ((
        DEBUG_WARN,
        "Aura Generic GPU: window %u (0x%lx + 0x%lx) failed alignment or RAM-disjoint check; withholding AURAAGX0\n",
        (UINT32)i, Win[i].Base, Win[i].Size
        ));
      return EFI_NOT_FOUND;
    }

    if (Win[i].Cacheable) {
      UINTN   CarveIdx = i - MmioCount;
      UINT64  MaxLen   = (CarveIdx < 4U) ? AURA_GEN_GPU_CARVEOUT_MAX_LO : AURA_GEN_GPU_CARVEOUT_MAX_FW;
      if ((Win[i].Base < DramMin) || (Win[i].Base >= DramLimit) ||
          (Win[i].Size > DramLimit - Win[i].Base) ||
          (Win[i].Size < AURA_GPU_PAGE_SIZE) || (Win[i].Size > MaxLen))
      {
        DEBUG ((
          DEBUG_WARN,
          "Aura Generic GPU: carveout %u (0x%lx + 0x%lx) out of bounds; withholding AURAAGX0\n",
          (UINT32)CarveIdx, Win[i].Base, Win[i].Size
          ));
        return EFI_NOT_FOUND;
      }
    } else if (Win[i].Size > (64ULL << 20)) {
      return EFI_NOT_FOUND;
    }

    for (j = 0; j < i; j++) {
      if ((Win[i].Base < Win[j].Base + Win[j].Size) &&
          (Win[j].Base < Win[i].Base + Win[i].Size))
      {
        DEBUG ((
          DEBUG_WARN,
          "Aura Generic GPU: windows %u and %u overlap; withholding AURAAGX0\n",
          (UINT32)j, (UINT32)i
          ));
        return EFI_NOT_FOUND;
      }
    }
  }

  /* 5. Collect optional <1020 hardware IRQs (polling works when omitted). */
  if (ReadValidIrq0 (GfxAsc, &Irqs[IrqCount])) {
    IrqCount++;
  }
  if (!SingleAsc && (IrqCount < 3U) && ReadValidIrq0 (Gfx1Asc, &Irqs[IrqCount])) {
    IrqCount++;
  }
  if ((IrqCount < (SingleAsc ? 2U : 3U)) && ReadValidIrq0 (Dcp, &Irqs[IrqCount])) {
    IrqCount++;
  }

  /* 6. Serialize AML SSDT (\_SB.GPU0, _HID "AURAAGX0", _CID SocCid). */
  Status = AmlCodeGenDefinitionBlock ("SSDT", "AURORA", "AURAGPU0", 1, &Root);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenScope ("\\_SB_", Root, &Scope);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenDevice ("GPU0", Scope, &Dev);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameString ("_HID", "AURAAGX0", Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameString ("_CID", SocCid, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameInteger ("_UID", 0, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameInteger ("_CCA", 1, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameInteger ("_STA", 0x0F, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameResourceTemplate ("_CRS", Dev, &Crs);
  if (EFI_ERROR (Status)) { goto Done; }

  for (i = 0; i < AURA_GEN_GPU_TOTAL_WINDOWS; i++) {
    Status = AddGenericGpuMmio (Crs, Win[i].Base, Win[i].Size, Win[i].Cacheable);
    if (EFI_ERROR (Status)) { goto Done; }
  }
  for (i = 0; i < IrqCount; i++) {
    UINT32  Vec = Irqs[i];
    Status = AmlCodeGenRdInterrupt (TRUE, FALSE, FALSE, FALSE, &Vec, 1, Crs, NULL);
    if (EFI_ERROR (Status)) { goto Done; }
  }

  Status = AmlCodeGenNamePackage ("_DSD", Dev, &Dsd);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddDeviceDataDescriptorPackage (&mGenericGpuDsdGuid, Dsd, &DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddNameIntegerPackage ("aura,chip-id", ChipId, DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  if (HasBoardId) {
    Status = AmlAddNameIntegerPackage ("aura,board-id", BoardId, DsdPkg);
    if (EFI_ERROR (Status)) { goto Done; }
  }
  Status = AmlAddNameIntegerPackage ("aura,single-asc", SingleAsc ? 1U : 0U, DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddNameIntegerPackage ("aura,oas-bits", OasBits, DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }

  Status = AmlSerializeDefinitionBlock (Root, &Table);
  if (EFI_ERROR (Status)) { goto Done; }

  Status = AcpiTable->InstallAcpiTable (AcpiTable, Table, Table->Length, &TableHandle);
  if (!EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_INIT | DEBUG_INFO,
      "Aura Generic GPU: AURAAGX0 (_CID %a) published from live ADT (chip=0x%x board=0x%x single_asc=%u irqs=%u)\n",
      SocCid, ChipId, BoardId, SingleAsc ? 1U : 0U, (UINT32)IrqCount
      ));
  }

Done:
  if (Table != NULL) { FreePool (Table); }
  if (Root != NULL) { AmlDeleteTree (Root); }
  return Status;
}
