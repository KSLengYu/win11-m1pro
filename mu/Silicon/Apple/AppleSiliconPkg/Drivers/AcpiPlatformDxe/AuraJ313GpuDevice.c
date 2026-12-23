/* SPDX-License-Identifier: MIT */
/*
 * J313 (T8103 / MacBookAir10,1) unified GPU + Display device
 * (Platform/MacBookAirMid2020Pkg/AcpiTables/GPUF.asl, _HID "AURA8101",
 * SSDT "AURA810F").
 *
 * Admitted only when PcdAppleJ313UnifiedDisplay is TRUE, Aura injected
 * /chosen/aura,windows-unified-display-v1 = 1 (4-byte LE), chip_id == 0x8103,
 * board_id == 0x26, /arm-io/dcp, /arm-io/disp0, /arm-io/sgx, /arm-io/gfx-asc,
 * and /arm-io/gfx-asc/iop-gfx-nub exist, and all seven iBoot G13G 27.2
 * (26B131) GPU DRAM carveouts (gfx-handoff, gpu-region, gfx-shared-region,
 * gfx-shared-l2-region, gfx-text 0x50000, gfx-data 0x9C000,
 * gfx-data-shared-ro 0x8000) validate 16-KiB aligned, pairwise disjoint,
 * inside T8103 40-bit DRAM (>= 0x800000000), consistent with gfx-asc
 * segment-ranges, and wholly outside UEFI System Memory. Any doubt withholds
 * the table cleanly.
 */
#include <Uefi.h>
#include <IndustryStandard/Acpi.h>
#include <Library/AppleDTLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include "AuraJ313GpuDevice.h"
#include "AuraAcpiPatchHelpers.h"

#define G13G_REGIONS            7
#define G13G_UNIFIED_MAXIMUM    AURA_GPU_UNIFIED_MAXIMUM
#define G13G_PAGE               AURA_GPU_PAGE_SIZE
#define G13G_PHYS_LIMIT         (1ULL << 40)
#define G13G_DRAM_BASE          0x800000000ULL
#define G13G_PLACEHOLDER(n)     (0xA810000000000000ULL | ((UINT64)(n) << 36))
#define G13G_TEXT_SIZE          0x50000ULL
#define G13G_DATA_SIZE          0x9C000ULL
#define G13G_DATA_RO_SIZE       0x8000ULL

#pragma pack(1)
typedef struct {
  UINT64  Phys;
  UINT64  Virt;
  UINT64  Remap;
  UINT32  Size;
  UINT32  Flags;
} ADT_G13G_SEGMENT_RANGE;
#pragma pack()

STATIC CONST CHAR8  *mSgxNames[G13G_REGIONS] = {
  "gfx-handoff",
  "gpu-region",
  "gfx-shared-region",
  "gfx-shared-l2-region",
  NULL, /* index 4: gfx-text from /arm-io/gfx-asc segment-ranges[0] */
  "gfx-data",
  "gfx-data-shared-ro"
};

STATIC CONST UINT64   mMinimum[G13G_REGIONS] = {
  0x648, 0x400, 0x40000, G13G_PAGE, G13G_TEXT_SIZE, G13G_DATA_SIZE, G13G_DATA_RO_SIZE
};

STATIC CONST BOOLEAN  mExact[G13G_REGIONS] = {
  FALSE, FALSE, FALSE, FALSE, TRUE, TRUE, TRUE
};

STATIC
BOOLEAN
ReadUnifiedMarker (
  VOID
  )
{
  dt_node_t   *Chosen;
  CONST VOID  *Property;
  UINTN       Length;
  UINT32      Value;

  if (!FixedPcdGetBool (PcdAppleJ313UnifiedDisplay)) {
    return FALSE;
  }

  Chosen   = dt_get ("/chosen");
  Length   = 0;
  Property = (Chosen != NULL) ?
             dt_prop (Chosen, AURA_J313_UNIFIED_DISPLAY_MARKER, &Length) : NULL;
  if ((Property == NULL) || (Length != sizeof (Value))) {
    return FALSE;
  }

  CopyMem (&Value, Property, sizeof (Value));
  return (BOOLEAN)(Value == 1);
}

BOOLEAN
AppleJ313GpuTableAdmitted (
  IN OUT EFI_ACPI_DESCRIPTION_HEADER  *Table,
  IN     UINTN                        Size
  )
{
  UINT32                  Chip;
  UINT32                  Board;
  UINT64                  Base[G13G_REGIONS];
  UINT64                  Length[G13G_REGIONS];
  CHAR8                   Name[40];
  dt_node_t               *SgxNode;
  CONST VOID              *SegProp;
  UINTN                   SegLen;
  CONST VOID              *RwProp;
  UINTN                   RwLen;
  UINT64                  RwSize;
  ADT_G13G_SEGMENT_RANGE  Seg[3];
  UINTN                   Index;
  UINTN                   Other;

  if ((Table == NULL) || (Size < sizeof (*Table)) || (Table->Length > Size)) {
    return TRUE;
  }

  if ((Table->Signature != EFI_ACPI_6_3_SECONDARY_SYSTEM_DESCRIPTION_TABLE_SIGNATURE) ||
      (CompareMem (&Table->OemTableId, "AURA810F", 8) != 0))
  {
    return TRUE;
  }

  if (!ReadUnifiedMarker ()) {
    DEBUG ((DEBUG_INFO, "Aura J313 GPU: unified marker absent or disabled; withholding AURA8101\n"));
    return FALSE;
  }

  if (!AuraDtReadU32 ("/chosen", "chip-id", &Chip) ||
      !AuraDtReadU32 ("/chosen", "board-id", &Board) ||
      (Chip != 0x8103) || (Board != 0x26))
  {
    DEBUG ((DEBUG_WARN, "Aura J313 GPU: chip/board mismatch; withholding AURA8101\n"));
    return FALSE;
  }

  SgxNode = dt_get ("/arm-io/sgx");
  if ((dt_get ("/arm-io/dcp") == NULL) || (dt_get ("/arm-io/disp0") == NULL) ||
      (SgxNode == NULL) || (dt_get ("/arm-io/gfx-asc") == NULL) ||
      (dt_get ("/arm-io/gfx-asc/iop-gfx-nub") == NULL))
  {
    DEBUG ((DEBUG_WARN, "Aura J313 GPU: missing display or GPU ADT nodes; withholding AURA8101\n"));
    return FALSE;
  }

  SegProp = dt_get_prop ("/arm-io/gfx-asc", "segment-ranges", &SegLen);
  if ((SegProp == NULL) || (SegLen < 3 * sizeof (ADT_G13G_SEGMENT_RANGE))) {
    DEBUG ((DEBUG_WARN, "Aura J313 GPU: /arm-io/gfx-asc segment-ranges missing or short (%u bytes)\n", (UINT32)SegLen));
    return FALSE;
  }

  CopyMem (Seg, SegProp, sizeof (Seg));
  for (Index = 0; Index < 3; Index++) {
    if ((Seg[Index].Phys == 0) || (Seg[Index].Phys != Seg[Index].Remap) || (Seg[Index].Size == 0)) {
      DEBUG ((DEBUG_WARN, "Aura J313 GPU: /arm-io/gfx-asc segment %u invalid; withholding AURA8101\n", (UINT32)Index));
      return FALSE;
    }
  }

  RwLen  = 0;
  RwProp = dt_prop (SgxNode, "gfx-data-shared-rw-size", &RwLen);
  if ((RwProp != NULL) && (RwLen == sizeof (RwSize))) {
    CopyMem (&RwSize, RwProp, sizeof (RwSize));
    if (RwSize != 0) {
      DEBUG ((DEBUG_WARN, "Aura J313 GPU: non-zero gfx-data-shared-rw (0x%lx); withholding AURA8101\n", RwSize));
      return FALSE;
    }
  }

  for (Index = 0; Index < G13G_REGIONS; Index++) {
    if (Index == 4) {
      Base[Index]   = Seg[0].Phys;
      Length[Index] = (UINT64)Seg[0].Size;
    } else {
      AsciiSPrint (Name, sizeof (Name), "%a-base", mSgxNames[Index]);
      if (!AuraDtReadU64 ("/arm-io/sgx", Name, &Base[Index])) {
        DEBUG ((DEBUG_WARN, "Aura J313 GPU: missing /arm-io/sgx/%a\n", Name));
        return FALSE;
      }

      AsciiSPrint (Name, sizeof (Name), "%a-size", mSgxNames[Index]);
      if (!AuraDtReadU64 ("/arm-io/sgx", Name, &Length[Index])) {
        DEBUG ((DEBUG_WARN, "Aura J313 GPU: missing /arm-io/sgx/%a\n", Name));
        return FALSE;
      }
    }

    if ((Index == 5) && ((Base[Index] != Seg[1].Phys) || (Length[Index] != (UINT64)Seg[1].Size))) {
      DEBUG ((DEBUG_WARN, "Aura J313 GPU: gfx-data disagrees with segment-ranges[1]; withholding AURA8101\n"));
      return FALSE;
    }

    if ((Index == 6) &&
        ((Base[Index] != Seg[2].Phys) || (Length[Index] != (UINT64)Seg[2].Size) ||
         (Seg[2].Phys != Seg[1].Phys + (UINT64)Seg[1].Size)))
    {
      DEBUG ((DEBUG_WARN, "Aura J313 GPU: gfx-data-shared-ro disagrees with segment-ranges[2]; withholding AURA8101\n"));
      return FALSE;
    }

    if ((Length[Index] == 0) ||
        (((Base[Index] | Length[Index]) & (G13G_PAGE - 1)) != 0) ||
        (Base[Index] < G13G_DRAM_BASE) || (Base[Index] >= G13G_PHYS_LIMIT) ||
        (Length[Index] > G13G_PHYS_LIMIT - Base[Index]) ||
        (Length[Index] < mMinimum[Index]) ||
        (mExact[Index] && (Length[Index] != mMinimum[Index])) ||
        (!mExact[Index] && (Length[Index] > G13G_UNIFIED_MAXIMUM)) ||
        AuraAcpiOverlapsSystemMemory (Base[Index], Length[Index]))
    {
      DEBUG ((
        DEBUG_WARN,
        "Aura J313 GPU: region %u (0x%lx + 0x%lx) failed validation; withholding AURA8101\n",
        (UINT32)Index,
        Base[Index],
        Length[Index]
        ));
      return FALSE;
    }

    for (Other = 0; Other < Index; Other++) {
      if ((Base[Index] < Base[Other] + Length[Other]) &&
          (Base[Other] < Base[Index] + Length[Index]))
      {
        DEBUG ((DEBUG_WARN, "Aura J313 GPU: regions %u and %u overlap; withholding AURA8101\n", (UINT32)Other, (UINT32)Index));
        return FALSE;
      }
    }
  }

  for (Index = 0; Index < G13G_REGIONS; Index++) {
    if (!AuraAcpiPatchQwordDescriptor ((UINT8 *)Table, Table->Length, G13G_PLACEHOLDER (Index), Base[Index], Length[Index])) {
      DEBUG ((DEBUG_WARN, "Aura J313 GPU: failed to patch placeholder %u; withholding AURA8101\n", (UINT32)Index));
      return FALSE;
    }
  }

  DEBUG ((
    DEBUG_INIT | DEBUG_INFO,
    "Aura J313 GPU: AURA8101 admitted (text=0x%lx data=0x%lx ro=0x%lx handoff=0x%lx ttbat=0x%lx pt=0x%lx l2=0x%lx)\n",
    Base[4], Base[5], Base[6], Base[0], Base[1], Base[2], Base[3]
    ));
  return TRUE;
}
