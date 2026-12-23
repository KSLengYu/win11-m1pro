/* SPDX-License-Identifier: MIT */
/*
 * J804 / J873 (T8152 / Apple M6, G18G) GPU ACPI devices:
 *   - "AURA815F" (_HID "AURA8151"): unified GPU + internal display (GPUF.asl)
 *   - "AURA815G" (_HID "AURA8152"): render-only GPU (GPU.asl)
 *
 * The two SSDTs are mutually exclusive: when /chosen/aura,windows-unified-display-v1
 * == 1 and /arm-io/dcp + /arm-io/disp0 exist, "AURA815F" is selected and
 * "AURA815G" is withheld. Otherwise "AURA815G" is admitted only when Aura
 * injected /chosen/aura,windows-gpu-fw-v1 after validating the loaded G18G
 * firmware segments.
 */
#include <Uefi.h>
#include <IndustryStandard/Acpi.h>
#include <Library/AppleDTLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include "AuraJ804GpuDevice.h"
#include "AuraAcpiPatchHelpers.h"

#define G18G_REGIONS          6
#define G18G_DATA_GFX         4U
#define G18G_DATA_GFX1        5U
#define G18G_UNIFIED_MAXIMUM  AURA_GPU_UNIFIED_MAXIMUM
#define G18G_PAGE             AURA_GPU_PAGE_SIZE
#define G18G_PHYS_LIMIT       AURA_GPU_PHYS_LIMIT
#define G18G_DRAM_BASE        AURA_GPU_DRAM_BASE
#define G18G_DATA_MIN         0x4000ULL
#define G18G_DATA_MAX         0x400000ULL
#define G18G_PLACEHOLDER(n)   (0xA815000000000000ULL | ((UINT64)(n) << 36))

STATIC CONST CHAR8  *mNames[G18G_REGIONS] = {
  "gfx-handoff",          "gpu-region", "gfx-shared-region",
  "gfx-shared-l2-region", "gfx-data",   "gfx1-data"
};

STATIC CONST UINT64  mMinimum[G18G_REGIONS] = {
  0x648, 0x400, 0x44000, G18G_PAGE, G18G_DATA_MIN, G18G_DATA_MIN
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

  if (!FixedPcdGetBool (PcdAppleJ804UnifiedDisplay)) {
    return FALSE;
  }

  Chosen   = dt_get ("/chosen");
  Length   = 0;
  Property = (Chosen != NULL) ?
             dt_prop (Chosen, AURA_J804_UNIFIED_DISPLAY_MARKER, &Length) : NULL;
  if ((Property == NULL) || (Length != sizeof (Value))) {
    return FALSE;
  }

  CopyMem (&Value, Property, sizeof (Value));
  return (BOOLEAN)(Value == 1);
}

STATIC
BOOLEAN
HasGpuFirmwareReceipt (
  VOID
  )
{
  dt_node_t   *Chosen;
  CONST VOID  *Property;
  UINTN       Length;

  Chosen   = dt_get ("/chosen");
  Length   = 0;
  Property = (Chosen != NULL) ?
             dt_prop (Chosen, AURA_J804_GPU_FW_MARKER, &Length) : NULL;
  return (BOOLEAN)((Property != NULL) && (Length >= 16));
}

BOOLEAN
AppleJ804GpuTableAdmitted (
  IN OUT EFI_ACPI_DESCRIPTION_HEADER  *Table,
  IN     UINTN                        Size
  )
{
  UINT32       Chip;
  UINT64       Base[G18G_REGIONS];
  UINT64       Length[G18G_REGIONS];
  CHAR8        Name[40];
  BOOLEAN      IsUnifiedTable;
  BOOLEAN      IsRenderTable;
  BOOLEAN      UnifiedSelected;
  CONST CHAR8  *Hid;
  UINTN        Index;
  UINTN        Other;

  if ((Table == NULL) || (Size < sizeof (*Table)) || (Table->Length > Size)) {
    return TRUE;
  }

  if (Table->Signature != EFI_ACPI_6_3_SECONDARY_SYSTEM_DESCRIPTION_TABLE_SIGNATURE) {
    return TRUE;
  }

  IsUnifiedTable = (CompareMem (&Table->OemTableId, "AURA815F", 8) == 0);
  IsRenderTable  = (CompareMem (&Table->OemTableId, "AURA815G", 8) == 0);
  if (!IsUnifiedTable && !IsRenderTable) {
    return TRUE;
  }

  Hid = IsUnifiedTable ? "AURA8151" : "AURA8152";

  if (!FixedPcdGetBool (PcdAppleJ804UnifiedDisplay)) {
    DEBUG ((DEBUG_INFO, "Aura J804 GPU: PcdAppleJ804UnifiedDisplay disabled; withholding %a\n", Hid));
    return FALSE;
  }

  UnifiedSelected = ReadUnifiedMarker () &&
                    (dt_get ("/arm-io/dcp") != NULL) &&
                    (dt_get ("/arm-io/disp0") != NULL);

  if (IsUnifiedTable && !UnifiedSelected) {
    DEBUG ((DEBUG_INFO, "Aura J804 GPU: unified mode not selected or disp0/dcp absent; withholding AURA8151\n"));
    return FALSE;
  }

  if (IsRenderTable && UnifiedSelected) {
    DEBUG ((DEBUG_INFO, "Aura J804 GPU: unified AURA8151 selected; withholding render-only AURA8152\n"));
    return FALSE;
  }

  if (IsRenderTable && !HasGpuFirmwareReceipt ()) {
    DEBUG ((DEBUG_INFO, "Aura J804 GPU: firmware receipt absent; withholding render-only AURA8152\n"));
    return FALSE;
  }

  if (!AuraDtReadU32 ("/chosen", "chip-id", &Chip) || (Chip != 0x8152)) {
    DEBUG ((DEBUG_WARN, "Aura J804 GPU: chip-id mismatch; withholding %a\n", Hid));
    return FALSE;
  }

  if ((dt_get ("/arm-io/sgx") == NULL) ||
      (dt_get ("/arm-io/gfx-asc") == NULL) ||
      (dt_get ("/arm-io/gfx1-asc") == NULL))
  {
    DEBUG ((DEBUG_WARN, "Aura J804 GPU: missing sgx/gfx-asc/gfx1-asc ADT nodes; withholding %a\n", Hid));
    return FALSE;
  }

  for (Index = 0; Index < G18G_REGIONS; Index++) {
    UINT64  MaxLen;

    AsciiSPrint (Name, sizeof (Name), "%a-base", mNames[Index]);
    if (!AuraDtReadU64 ("/arm-io/sgx", Name, &Base[Index])) {
      DEBUG ((DEBUG_WARN, "Aura J804 GPU: missing /arm-io/sgx/%a; withholding %a\n", Name, Hid));
      return FALSE;
    }

    AsciiSPrint (Name, sizeof (Name), "%a-size", mNames[Index]);
    if (!AuraDtReadU64 ("/arm-io/sgx", Name, &Length[Index])) {
      DEBUG ((DEBUG_WARN, "Aura J804 GPU: missing /arm-io/sgx/%a; withholding %a\n", Name, Hid));
      return FALSE;
    }

    MaxLen = (Index >= G18G_DATA_GFX) ? G18G_DATA_MAX : G18G_UNIFIED_MAXIMUM;
    if ((Length[Index] == 0) ||
        (((Base[Index] | Length[Index]) & (G18G_PAGE - 1)) != 0) ||
        (Base[Index] < G18G_DRAM_BASE) || (Base[Index] >= G18G_PHYS_LIMIT) ||
        (Length[Index] > G18G_PHYS_LIMIT - Base[Index]) ||
        (Length[Index] < mMinimum[Index]) || (Length[Index] > MaxLen) ||
        AuraAcpiOverlapsSystemMemory (Base[Index], Length[Index]))
    {
      DEBUG ((
        DEBUG_WARN,
        "Aura J804 GPU: region %u (0x%lx + 0x%lx) failed validation; withholding %a\n",
        (UINT32)Index,
        Base[Index],
        Length[Index],
        Hid
        ));
      return FALSE;
    }

    for (Other = 0; Other < Index; Other++) {
      if ((Base[Index] < Base[Other] + Length[Other]) &&
          (Base[Other] < Base[Index] + Length[Index]))
      {
        DEBUG ((DEBUG_WARN, "Aura J804 GPU: regions %u and %u overlap; withholding %a\n",
                (UINT32)Other, (UINT32)Index, Hid));
        return FALSE;
      }
    }
  }

  for (Index = 0; Index < G18G_REGIONS; Index++) {
    if (!AuraAcpiPatchQwordDescriptor (
           (UINT8 *)Table,
           Table->Length,
           G18G_PLACEHOLDER (Index),
           Base[Index],
           Length[Index]
           ))
    {
      DEBUG ((DEBUG_WARN, "Aura J804 GPU: failed to patch placeholder %u; withholding %a\n",
              (UINT32)Index, Hid));
      return FALSE;
    }
  }

  DEBUG ((
    DEBUG_INIT | DEBUG_INFO,
    "Aura J804 GPU: %a admitted (handoff=0x%lx ttbat=0x%lx pt=0x%lx l2=0x%lx gfx=0x%lx+0x%lx gfx1=0x%lx+0x%lx)\n",
    Hid, Base[0], Base[1], Base[2], Base[3], Base[4], Length[4], Base[5], Length[5]
    ));
  return TRUE;
}
