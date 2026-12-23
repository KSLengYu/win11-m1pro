/* SPDX-License-Identifier: MIT */
/*
 * J813 G17 GPU device (Platform/J813BoardPkg/AcpiTables/GPU.asl).
 *
 * The SSDT is admitted only in images built with PcdAppleG17GpuProbe, on
 * T8142 (chip 0x8142), when every one of the six iBoot GPU regions in
 * /arm-io/sgx is well formed and lies wholly outside UEFI system memory (so
 * Windows can never allocate it). Their base/size then replace the six
 * placeholder QWordMemory descriptors. Any doubt withholds the device.
 *
 * The same rules admit the unified GPU+panel SSDT ("AURA817F", AURA8171)
 * when the host selected it (AuraJ813UnifiedDisplay.c), which then withholds
 * AURA817G; AURA8171 also needs dcp/disp0 in the ADT and keeps ranges 3-6
 * within the unified driver's 16 MiB ceiling.
 *
 * Images built with PcdAppleJ813GpuLocalPool publish AURA8171 from "AURA817P"
 * (GPUP.asl) instead: GPUF's sixteen resources plus the G17 local-memory pool
 * MemoryPeim reserved, as the seventeenth.  The PCD picks the template, so at
 * most one AURA8171 is ever installed (FAILURE-MODES-J813-GPU-POOL.md).
 */
#include <Uefi.h>
#include <IndustryStandard/Acpi.h>
#include <IndustryStandard/AuraJ813GpuPool.h>
#include <Library/AppleDTLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/HobLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include "AuraG17GpuDevice.h"
#include "AuraJ813UnifiedDisplay.h"
#include "AuraAcpiPatchHelpers.h"

#define G17_REGIONS          6
#define G17_DATA_GFX         4U
#define G17_DATA_GFX1        5U
#define G17_UNIFIED_MAXIMUM  AURA_GPU_UNIFIED_MAXIMUM /* agxw_unified_resources.c: ranges 3-6 */
#define G17_PAGE             AURA_GPU_PAGE_SIZE
#define G17_PHYS_LIMIT       AURA_GPU_PHYS_LIMIT
#define G17_DRAM_BASE        AURA_GPU_DRAM_BASE
#define G17_PLACEHOLDER(n)   (0xA170000000000000ULL | ((UINT64)(n) << 36))

STATIC CONST CHAR8  *mNames[G17_REGIONS] = {
  "gfx-handoff",          "gpu-region", "gfx-shared-region",
  "gfx-shared-l2-region", "gfx-data",   "gfx1-data"
};
/* Linux m5: handoff >= 0x648, ttbs >= 0x400, pagetables >= 0x44000; DATA exact
 * per firmware generation in mDataLayouts[]. */
STATIC CONST UINT64   mMinimum[G17_REGIONS] = { 0x648, 0x400, 0x44000, G17_PAGE, 0, 0 };
STATIC CONST BOOLEAN  mExact[G17_REGIONS]   = { FALSE, FALSE, FALSE, FALSE, TRUE, TRUE };

/* aura-win's measurement of the loaded GPU firmware (windows_esp_boot.c):
 * /chosen/aura,windows-gpu-fw-v1 = build, __TEXT size, __TEXT base, SHA-256.
 * The 27.2 and 27.3 DATA sizes are admitted only with the matching measured
 * builds whose tables AppleAgxWddm's common26 profile carries. */
#define G17_FW_MARKER        "aura,windows-gpu-fw-v1"
#define G17_FW_BUILD_26B123  0x0026B123U
#define G17_FW_BUILD_26C62   0x00026C62U

typedef struct {
  UINT32   Build;
  BOOLEAN  RequireMarker;
  UINT64   GfxDataSize;
  UINT64   Gfx1DataSize;
} G17_DATA_LAYOUT;

STATIC CONST G17_DATA_LAYOUT  mDataLayouts[] = {
  { 0,                   FALSE, 0x134000, 0x130000 }, /* macOS 26.x (25G76) */
  { G17_FW_BUILD_26B123, TRUE,  0x0C0000, 0x0B4000 }, /* macOS 27.2 (26B123) */
  { G17_FW_BUILD_26C62,  TRUE,  0x0C0000, 0x0B8000 }, /* macOS 27.3 (26C60/26C62) */
};

#pragma pack(1)
typedef struct {
  UINT32  Build;
  UINT32  TextSize;
  UINT64  TextBase;
  UINT8   Digest[32];
} AURA_G17_GPU_FW;
#pragma pack()

STATIC
BOOLEAN
DataRegionSizeValid (
  IN UINTN   Index,
  IN UINT64  Size
  )
{
  UINTN  Layout;

  for (Layout = 0; Layout < ARRAY_SIZE (mDataLayouts); Layout++) {
    UINT64  Expected;

    Expected = (Index == G17_DATA_GFX)
                 ? mDataLayouts[Layout].GfxDataSize
                 : mDataLayouts[Layout].Gfx1DataSize;
    if (Size == Expected) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
CONST G17_DATA_LAYOUT *
FindDataLayout (
  IN UINT64  GfxDataSize,
  IN UINT64  Gfx1DataSize
  )
{
  UINTN  Layout;

  for (Layout = 0; Layout < ARRAY_SIZE (mDataLayouts); Layout++) {
    if ((mDataLayouts[Layout].GfxDataSize == GfxDataSize) &&
        (mDataLayouts[Layout].Gfx1DataSize == Gfx1DataSize))
    {
      return &mDataLayouts[Layout];
    }
  }

  return NULL;
}

STATIC
UINT32
ReadFirmwareBuild (
  VOID
  )
{
  dt_node_t        *Chosen;
  CONST VOID       *Property;
  UINTN            Length;
  AURA_G17_GPU_FW  Fw;

  Chosen   = dt_get ("/chosen");
  Length   = 0;
  Property = (Chosen != NULL) ? dt_prop (Chosen, G17_FW_MARKER, &Length) : NULL;
  if ((Property == NULL) || (Length != sizeof (Fw))) {
    return 0;
  }

  CopyMem (&Fw, Property, sizeof (Fw));
  DEBUG ((DEBUG_INIT | DEBUG_INFO, "Aura G17 GPU: firmware __TEXT 0x%lx+0x%x build 0x%x\n",
          Fw.TextBase, Fw.TextSize, Fw.Build));
  return Fw.Build;
}

/* Every byte of [Base, Base + Size) is GCD Reserved memory: what MemoryPeim's
 * EFI_RESOURCE_MEMORY_RESERVED HOB becomes, and what the memory map Windows
 * is given reports as EfiReservedMemoryType. */
STATIC
BOOLEAN
WhollyReservedMemory (
  IN UINT64  Base,
  IN UINT64  Size
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  *Map;
  UINTN                            Count;
  UINTN                            Index;
  UINT64                           Covered;
  UINT64                           End;
  BOOLEAN                          Progress;

  if (EFI_ERROR (gDS->GetMemorySpaceMap (&Count, &Map))) {
    return FALSE;
  }

  Covered = Base;
  do {
    Progress = FALSE;
    for (Index = 0; Index < Count; Index++) {
      End = Map[Index].BaseAddress + Map[Index].Length;
      if ((Map[Index].GcdMemoryType == EfiGcdMemoryTypeReserved) &&
          (Map[Index].BaseAddress <= Covered) && (Covered < End))
      {
        Covered  = End;
        Progress = TRUE;
      }
    }
  } while (Progress && (Covered < Base + Size));

  FreePool (Map);
  return (BOOLEAN)(Covered >= Base + Size);
}

/* The G17 local-memory pool MemoryPeim reserved: exactly one HOB, of the v1
 * shape, 1 GiB with both ends on AURA_J813_GPU_POOL_ALIGNMENT, inside the
 * guest RAM MemoryPeim was given (the range Aura maps identity in its stage
 * 2) and inside 42-bit DRAM.  (The record is a multiple of 8 bytes, so
 * HobLib's rounding leaves its size exact.) */
STATIC
BOOLEAN
ReadGpuPool (
  OUT UINT64  *Base,
  OUT UINT64  *Size
  )
{
  STATIC CONST EFI_GUID  PoolGuid = AURA_J813_GPU_POOL_HOB_GUID;
  VOID                   *Hob;
  AURA_J813_GPU_POOL     Pool;

  Hob = GetFirstGuidHob (&PoolGuid);
  if ((Hob == NULL) || (GET_GUID_HOB_DATA_SIZE (Hob) != sizeof (Pool)) ||
      (GetNextGuidHob (&PoolGuid, GET_NEXT_HOB (Hob)) != NULL))
  {
    return FALSE;
  }

  CopyMem (&Pool, GET_GUID_HOB_DATA (Hob), sizeof (Pool));
  if ((Pool.Signature != AURA_J813_GPU_POOL_SIGNATURE) ||
      (Pool.Version != AURA_J813_GPU_POOL_VERSION) ||
      (Pool.StructureSize != sizeof (Pool)) || (Pool.Reserved != 0) ||
      (Pool.Size != AURA_J813_GPU_POOL_SIZE) ||
      ((Pool.Base & (AURA_J813_GPU_POOL_ALIGNMENT - 1)) != 0) ||
      (Pool.Base < G17_DRAM_BASE) || (Pool.Base >= G17_PHYS_LIMIT) ||
      (Pool.Size > G17_PHYS_LIMIT - Pool.Base) ||
      (Pool.GuestMemoryTop < Pool.GuestMemoryBase) ||
      (Pool.Base < Pool.GuestMemoryBase) ||
      (Pool.Size > Pool.GuestMemoryTop - Pool.GuestMemoryBase) ||
      (Pool.Base > Pool.GuestMemoryTop - Pool.Size))
  {
    return FALSE;
  }

  *Base = Pool.Base;
  *Size = Pool.Size;
  return TRUE;
}

BOOLEAN
AppleG17GpuTableAdmitted (
  IN OUT EFI_ACPI_DESCRIPTION_HEADER  *Table,
  IN     UINTN                        Size
  )
{
  UINT64                 Base[G17_REGIONS];
  UINT64                 Length[G17_REGIONS];
  UINT64                 PoolBase;
  UINT64                 PoolSize;
  UINT32                 Value;
  UINT32                 FwBuild;
  UINTN                  Index;
  UINTN                  Other;
  BOOLEAN                Unified;
  BOOLEAN                Pooled;
  CONST CHAR8            *Hid;
  CONST G17_DATA_LAYOUT  *DataLayout;
  UINTN                  PropertyLength;

  if ((Size < sizeof (*Table)) || (Table->Length > Size)) {
    return FALSE;
  }

  if (Table->Signature != SIGNATURE_32 ('S', 'S', 'D', 'T')) {
    return TRUE;
  }

  Pooled  = CompareMem (&Table->OemTableId, "AURA817P", 8) == 0;
  Unified = Pooled || (CompareMem (&Table->OemTableId, "AURA817F", 8) == 0);
  if (!Unified && (CompareMem (&Table->OemTableId, "AURA817G", 8) != 0)) {
    return TRUE;
  }
  Hid = Unified ? "AURA8171" : "AURA8170";
  /* A unified selection never publishes either legacy device, even when a
   * subsequent new-table/ADT/region admission fails.  Without the host's
   * marker the unified table is withheld on every boot. */
  if (Unified != AppleJ813UnifiedDisplaySelected () ||
      (!Unified && !FixedPcdGetBool (PcdAppleG17GpuProbe))) {
    return FALSE;
  }
  /* The pool PCD picks the one unified template: GPUF without it, GPUP with
   * it.  The other is withheld without a word, so AURA8171 is installed at
   * most once, and a pool image never falls back to sixteen resources. */
  if (Unified && (Pooled != FixedPcdGetBool (PcdAppleJ813GpuLocalPool))) {
    return FALSE;
  }
  if (Unified &&
      ((dt_get_prop ("/arm-io/dcp", "compatible", &PropertyLength) == NULL) ||
       (PropertyLength == 0) ||
       (dt_get_prop ("/arm-io/disp0", "compatible", &PropertyLength) == NULL) ||
       (PropertyLength == 0))) {
    DEBUG ((DEBUG_ERROR, "Aura G17 GPU: ADT has no dcp/disp0; AURA8171 withheld\n"));
    return FALSE;
  }

  Value = 0;
  if (!AuraDtReadU32 ("/chosen", "chip-id", &Value) || (Value != 0x8142)) {
    DEBUG ((DEBUG_ERROR, "Aura G17 GPU: not T8142 (chip-id 0x%x); %a withheld\n", Value, Hid));
    return FALSE;
  }

  for (Index = 0; Index < G17_REGIONS; Index++) {
    CHAR8  Name[48];

    AsciiSPrint (Name, sizeof (Name), "%a-base", mNames[Index]);
    if (!AuraDtReadU64 ("/arm-io/sgx", Name, &Base[Index])) {
      DEBUG ((DEBUG_ERROR, "Aura G17 GPU: %a missing; %a withheld\n", Name, Hid));
      return FALSE;
    }

    AsciiSPrint (Name, sizeof (Name), "%a-size", mNames[Index]);
    if (!AuraDtReadU64 ("/arm-io/sgx", Name, &Length[Index])) {
      DEBUG ((DEBUG_ERROR, "Aura G17 GPU: %a missing; %a withheld\n", Name, Hid));
      return FALSE;
    }

    if ((mExact[Index]
           ? !DataRegionSizeValid (Index, Length[Index])
           : (Length[Index] < mMinimum[Index])) ||
        (Unified && !mExact[Index] && (Length[Index] > G17_UNIFIED_MAXIMUM)) ||
        (((Base[Index] | Length[Index]) & (G17_PAGE - 1)) != 0) ||
        (Base[Index] < G17_DRAM_BASE) || (Base[Index] >= G17_PHYS_LIMIT) ||
        (Length[Index] > G17_PHYS_LIMIT - Base[Index]) ||
        AuraAcpiOverlapsSystemMemory (Base[Index], Length[Index]))
    {
      DEBUG ((
        DEBUG_ERROR,
        "Aura G17 GPU: %a 0x%lx+0x%lx rejected; %a withheld\n",
        mNames[Index],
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
        DEBUG ((DEBUG_ERROR, "Aura G17 GPU: %a overlaps %a\n", mNames[Index], mNames[Other]));
        return FALSE;
      }
    }
  }

  /* Match the DATA region pair against known firmware layouts, and cross-check
   * symmetrically against aura-win's firmware marker when present so a known
   * build cannot be paired with another generation's DATA layout. */
  DataLayout = FindDataLayout (Length[G17_DATA_GFX], Length[G17_DATA_GFX1]);
  if (DataLayout == NULL) {
    DEBUG ((DEBUG_ERROR, "Aura G17 GPU: mixed DATA sizes 0x%lx/0x%lx; %a withheld\n",
            Length[G17_DATA_GFX], Length[G17_DATA_GFX1], Hid));
    return FALSE;
  }

  FwBuild = ReadFirmwareBuild ();
  if ((DataLayout->RequireMarker && (FwBuild != DataLayout->Build)) ||
      ((FwBuild != 0) && (FwBuild != DataLayout->Build)))
  {
    DEBUG ((DEBUG_ERROR,
            "Aura G17 GPU: DATA layout 0x%lx/0x%lx does not match firmware build 0x%x; %a withheld\n",
            Length[G17_DATA_GFX], Length[G17_DATA_GFX1], FwBuild, Hid));
    return FALSE;
  }

  PoolBase = 0;
  PoolSize = 0;
  if (Pooled && !ReadGpuPool (&PoolBase, &PoolSize)) {
    DEBUG ((DEBUG_ERROR, "Aura G17 GPU: no valid local-memory pool HOB; %a withheld\n", Hid));
    return FALSE;
  }

  /* Trust the HOB only as far as the GCD agrees: none of it may be memory
   * Windows is given, all of it must be Reserved.  The six regions lie
   * outside system memory too, so the pool is also compared with them. */
  if (Pooled &&
      (AuraAcpiOverlapsSystemMemory (PoolBase, PoolSize) || !WhollyReservedMemory (PoolBase, PoolSize)))
  {
    DEBUG ((DEBUG_ERROR, "Aura G17 GPU: pool 0x%lx+0x%lx is not wholly reserved memory; %a withheld\n",
            PoolBase, PoolSize, Hid));
    return FALSE;
  }

  for (Index = 0; Pooled && (Index < G17_REGIONS); Index++) {
    if ((PoolBase < Base[Index] + Length[Index]) && (Base[Index] < PoolBase + PoolSize)) {
      DEBUG ((DEBUG_ERROR, "Aura G17 GPU: pool overlaps %a; %a withheld\n", mNames[Index], Hid));
      return FALSE;
    }
  }

  for (Index = 0; Index < G17_REGIONS; Index++) {
    if (!AuraAcpiPatchQwordDescriptor ((UINT8 *)Table, Table->Length, G17_PLACEHOLDER (Index), Base[Index], Length[Index])) {
      DEBUG ((DEBUG_ERROR, "Aura G17 GPU: template descriptor %u malformed\n", (UINT32)Index));
      return FALSE;
    }
  }

  /* The pool is the template's seventeenth descriptor, placeholder 6. */
  if (Pooled && !AuraAcpiPatchQwordDescriptor ((UINT8 *)Table, Table->Length, G17_PLACEHOLDER (G17_REGIONS), PoolBase, PoolSize)) {
    DEBUG ((DEBUG_ERROR, "Aura G17 GPU: pool descriptor malformed; %a withheld\n", Hid));
    return FALSE;
  }

  DEBUG ((DEBUG_INIT | DEBUG_INFO, "Aura G17 GPU: J813 %a resource owner\n",
          Unified ? "unified AURA8171" : "render AURA8170"));
  if (Pooled) {
    DEBUG ((DEBUG_INIT | DEBUG_INFO, "Aura G17 GPU: AURA8171 local-memory pool 0x%lx+0x%lx\n",
            PoolBase, PoolSize));
  }
  return TRUE;
}
