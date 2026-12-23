/** @file
  Dynamic Display (NTAS0070) and GPU Carveout (NTAS0023/NTAS0024) ACPI Publishers.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

#include <PiDxe.h>
#include <Protocol/AcpiTable.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/AppleDTLib.h>
#include <Library/AmlLib/AmlLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/DebugLib.h>
#include <Library/HobLib.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include <IndustryStandard/Acpi.h>
#include <IndustryStandard/Acpi63.h>
#include <IndustryStandard/GpuBackingPool.h>

#include "AcpiPlatformInternal.h"

#if NTASI_GPU_ACPI_HID == 24
STATIC CONST EFI_GUID  mNtasiGpuBackingPoolHobGuid =
  NTASI_GPU_BACKING_POOL_HOB_GUID;
#endif

#if NTASI_GPU_ACPI_HID == 24
STATIC
EFI_STATUS
NtasiAddCacheableMemoryResource (
  IN AML_OBJECT_NODE_HANDLE  CrsNode,
  IN UINT64                  Base,
  IN UINT64                  Length
  )
{
  if ((Length == 0) || (Base > MAX_UINT64 - (Length - 1))) {
    return EFI_INVALID_PARAMETER;
  }
  return AmlCodeGenRdQWordMemory (
           TRUE, TRUE, TRUE, TRUE, AmlMemoryCacheable, TRUE, 0,
           Base, Base + Length - 1, 0, Length, 0, NULL,
           AmlAddressRangeMemory, TRUE, CrsNode, NULL
           );
}
#endif

#if NTASI_ENABLE_DISPLAY_ACPI_PUBLICATION

typedef struct {
  UINT64  Base;
  UINT64  Length;
} NTASI_DISPLAY_WINDOW;

// Keep the first six entries in lockstep with AppleDisplayDcpResourceCore.
// The live boot framebuffer is appended as entry seven by the emitter.
STATIC CONST NTASI_DISPLAY_WINDOW  mNtasiDisplayWindows[] = {
  { 0x388000000ULL, 0x0061C000ULL },
  { 0x38930C000ULL, 0x00004000ULL },
  { 0x389304000ULL, 0x00004000ULL },
  { 0x389320000ULL, 0x00004000ULL },
  { 0x389344000ULL, 0x00004000ULL },
  { 0x389800000ULL, 0x00800000ULL },
};

//
// J316s/T6000 DCP windows, from this Mac's live IODeviceTree:
// disp0@8A000000, dart-dcp@8B30C000, dart-disp0@8B304000,
// disp0 reg[1] 0x38B320000, reg[2] 0x38B344000, reg[3] 0x38B800000.
// The order matches the T6020 table above and AppleDisplayDcpResourceCore.
//
STATIC CONST NTASI_DISPLAY_WINDOW  mNtasiDisplayWindowsT6000[] = {
  { 0x38A000000ULL, 0x03000000ULL },
  { 0x38B30C000ULL, 0x00004000ULL },
  { 0x38B304000ULL, 0x00004000ULL },
  { 0x38B320000ULL, 0x00004000ULL },
  { 0x38B344000ULL, 0x00004000ULL },
  { 0x38B800000ULL, 0x00800000ULL },
};

STATIC
UINT32
NtasiGpuChipId (
  VOID
  )
{
  dt_node_t  *Chosen;
  VOID       *Raw;
  UINTN      Length;

  Chosen = dt_get ("/chosen");
  if (Chosen != NULL) {
    Raw = dt_node_prop (Chosen, "chip-id", &Length);
    if ((Raw != NULL) && (Length >= sizeof (UINT32))) {
      return *(UINT32 *)Raw;
    }
  }
  return FixedPcdGet32 (PcdAppleSocIdentifier);
}

STATIC
CONST NTASI_DISPLAY_WINDOW *
NtasiDisplayWindowsForChip (
  IN  UINT32  ChipId,
  OUT UINTN   *Count
  )
{
  if ((ChipId == 0x6000U) || (ChipId == 0x6001U) || (ChipId == 0x6002U)) {
    *Count = ARRAY_SIZE (mNtasiDisplayWindowsT6000);
    return mNtasiDisplayWindowsT6000;
  }
  *Count = ARRAY_SIZE (mNtasiDisplayWindows);
  return mNtasiDisplayWindows;
}

STATIC
EFI_STATUS
NtasiResolveBootFramebuffer (
  OUT CONST struct boot_args  **BootArgsOut,
  OUT UINT64                  *FramebufferBaseOut,
  OUT UINT64                  *FramebufferLengthOut
  )
{
  CONST struct boot_args  *BootArgs;
  UINT64                  RawLength;
  UINT64                  MemSizeActual;
  UINT64                  DramBase;
  UINT64                  DramEnd;
  UINT64                  FramebufferLength;

  if ((FramebufferBaseOut == NULL) || (FramebufferLengthOut == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  if (BootArgsOut != NULL) {
    *BootArgsOut = NULL;
  }
  *FramebufferBaseOut  = 0;
  *FramebufferLengthOut = 0;
  BootArgs = (CONST struct boot_args *)(UINTN)FixedPcdGet64 (PcdBootArgsPointer);
  if ((BootArgs == NULL) || (BootArgs->video.base == 0) ||
      (BootArgs->video.width == 0) || (BootArgs->video.height == 0) ||
      ((UINT64)BootArgs->video.stride <
       (UINT64)BootArgs->video.width * 4ULL) ||
      ((BootArgs->video.depth & 0xFFu) != 30u &&
       (BootArgs->video.depth & 0xFFu) != 32u) ||
      ((UINT64)BootArgs->video.stride >
       MAX_UINT64 / (UINT64)BootArgs->video.height)) {
    DEBUG ((DEBUG_ERROR, "AppleDisplay ACPI: invalid boot framebuffer geometry; display ownership withheld\n"));
    return EFI_COMPROMISED_DATA;
  }
  RawLength = (UINT64)BootArgs->video.stride *
              (UINT64)BootArgs->video.height;
  if (RawLength > MAX_UINT64 - 0x3FFFULL) {
    return EFI_COMPROMISED_DATA;
  }
  FramebufferLength = (RawLength + 0x3FFFULL) & ~0x3FFFULL;
  MemSizeActual = 0;
  switch (BootArgs->revision) {
    case 1:
      MemSizeActual = BootArgs->rv1.mem_size_actual;
      break;
    case 2:
      MemSizeActual = BootArgs->rv2.mem_size_actual;
      break;
    case 3:
      MemSizeActual = BootArgs->rv3.mem_size_actual;
      break;
    default:
      DEBUG ((DEBUG_ERROR, "AppleDisplay ACPI: unknown boot_args revision %u\n", BootArgs->revision));
      return EFI_COMPROMISED_DATA;
  }
  DramBase = BootArgs->phys_base & ~(0x100000000ULL - 1ULL);
  if ((MemSizeActual == 0) || (MemSizeActual > (1ULL << 40)) ||
      (MemSizeActual < BootArgs->mem_size) ||
      (DramBase > MAX_UINT64 - MemSizeActual) ||
      (BootArgs->video.base < DramBase) ||
      (BootArgs->video.base > MAX_UINT64 - FramebufferLength)) {
    DEBUG ((DEBUG_ERROR, "AppleDisplay ACPI: framebuffer range overflow/outside DRAM\n"));
    return EFI_COMPROMISED_DATA;
  }
  DramEnd = DramBase + MemSizeActual;
  if (BootArgs->video.base + FramebufferLength > DramEnd) {
    DEBUG ((DEBUG_ERROR, "AppleDisplay ACPI: framebuffer exceeds installed DRAM\n"));
    return EFI_COMPROMISED_DATA;
  }
  if (BootArgsOut != NULL) {
    *BootArgsOut = BootArgs;
  }
  *FramebufferBaseOut   = BootArgs->video.base;
  *FramebufferLengthOut = FramebufferLength;
  return EFI_SUCCESS;
}

#if NTASI_GPU_ACPI_HID != 24
EFI_STATUS
NtasiInstallDisplayTable (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  )
{
  CONST struct boot_args       *BootArgs;
  AML_ROOT_NODE_HANDLE         RootNode;
  AML_OBJECT_NODE_HANDLE       ScopeNode;
  AML_OBJECT_NODE_HANDLE       DeviceNode;
  AML_OBJECT_NODE_HANDLE       CrsNode;
  AML_OBJECT_NODE_HANDLE       DsdNode;
  AML_OBJECT_NODE_HANDLE       DsdPackageNode;
  EFI_ACPI_DESCRIPTION_HEADER  *Table;
  EFI_STATUS                   Status;
  EFI_STATUS                   DeleteStatus;
  UINT64                       FramebufferBase;
  UINT64                       FramebufferLength;
  UINTN                        TableHandle;
  UINTN                        Index;
  UINTN                        DisplayCount;
  CONST NTASI_DISPLAY_WINDOW   *DisplayWindows;

  if (AcpiTable == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Status = NtasiResolveBootFramebuffer (
             &BootArgs, &FramebufferBase, &FramebufferLength);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  RootNode      = NULL;
  ScopeNode     = NULL;
  DeviceNode    = NULL;
  CrsNode       = NULL;
  DsdNode       = NULL;
  DsdPackageNode = NULL;
  Table         = NULL;
  TableHandle   = 0;

  Status = AmlCodeGenDefinitionBlock ("SSDT", "Apple", "J414DSP", 3, &RootNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }
  Status = AmlCodeGenScope ("\\_SB_", RootNode, &ScopeNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }
  Status = AmlCodeGenDevice ("DISP", ScopeNode, &DeviceNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }
  Status = AmlCodeGenNameString ("_HID", "NTAS0070", DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }
  Status = AmlCodeGenNameInteger ("_UID", 0, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }
  Status = AmlCodeGenNameInteger ("_CCA", 1, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }
  Status = AmlCodeGenNameInteger ("_STA", 0x0F, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }
  Status = AmlCodeGenNameResourceTemplate ("_CRS", DeviceNode, &CrsNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }
  DisplayWindows = NtasiDisplayWindowsForChip (NtasiGpuChipId (), &DisplayCount);
  for (Index = 0; Index < DisplayCount; Index++) {
    Status = AppleAnsAddMemoryResource (
               CrsNode,
               DisplayWindows[Index].Base,
               DisplayWindows[Index].Length
               );
    if (EFI_ERROR (Status)) {
      goto Exit;
    }
  }
  // Last by contract: dxgkrnl uses this resource to associate the boot GOP
  // framebuffer with NTAS0070; AppleDisplay never maps it as DCP MMIO.
  Status = AppleAnsAddMemoryResource (CrsNode, FramebufferBase, FramebufferLength);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

#if NTASI_ENABLE_DISPLAY_INTERRUPTS
  {
    UINT32  InterruptsDefault[] = { 911, 932, 933, 934, 935 };
    UINT32  InterruptsT6000[]   = { 845 };
    UINT32  *Interrupts         = (NtasiGpuChipId () == 0x6000U) ? InterruptsT6000 : InterruptsDefault;
    UINTN   IrqCount            = (NtasiGpuChipId () == 0x6000U) ? ARRAY_SIZE (InterruptsT6000) : ARRAY_SIZE (InterruptsDefault);
    UINTN   IrqIndex;

    //
    // One single-vector Extended Interrupt descriptor per vector.
    // AmlCodeGenRdInterrupt (DynamicTablesPkg AmlLib, unfixed in Microsoft's
    // mu_silicon_arm_tiano and mu_basecore) builds a one-vector descriptor on
    // the stack, so any IrqCount above 1 overruns it.
    //
    for (IrqIndex = 0; IrqIndex < IrqCount; IrqIndex++) {
      Status = AmlCodeGenRdInterrupt (
                 TRUE, FALSE, FALSE, FALSE,
                 &Interrupts[IrqIndex], 1,
                 CrsNode, NULL
                 );
      if (EFI_ERROR (Status)) {
        goto Exit;
      }
    }
  }
#endif

  Status = AmlCodeGenNamePackage ("_DSD", DeviceNode, &DsdNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }
  Status = AmlAddDeviceDataDescriptorPackage (
             &gAppleAnsDsdPropertiesGuid,
             DsdNode,
             &DsdPackageNode
             );
  if (EFI_ERROR (Status)) {
    goto Exit;
  }
  Status = AmlAddNameIntegerPackage (
             "ntasp,fb-width", BootArgs->video.width, DsdPackageNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }
  Status = AmlAddNameIntegerPackage (
             "ntasp,fb-height", BootArgs->video.height, DsdPackageNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }
  Status = AmlAddNameIntegerPackage (
             "ntasp,fb-stride", BootArgs->video.stride, DsdPackageNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }
  Status = AmlAddNameIntegerPackage (
             "ntasp,fb-base", FramebufferBase, DsdPackageNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }
  Status = AmlAddNameIntegerPackage (
             "ntasp,fb-length", FramebufferLength, DsdPackageNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlSerializeDefinitionBlock (RootNode, &Table);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }
  Status = AcpiTable->InstallAcpiTable (
                        AcpiTable,
                        Table,
                        Table->Length,
                        &TableHandle
                        );
  if (!EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_INFO,
      "AppleDisplay ACPI: NTAS0070 published, framebuffer=0x%lx/+0x%lx, "
      "seven memory resources\n",
      FramebufferBase,
      FramebufferLength
      ));
  }

Exit:
  if (Table != NULL) {
    FreePool (Table);
  }
  if (RootNode != NULL) {
    DeleteStatus = AmlDeleteTree (RootNode);
    if (!EFI_ERROR (Status) && EFI_ERROR (DeleteStatus)) {
      Status = DeleteStatus;
    }
  }
  return Status;
}
#endif

#endif // NTASI_ENABLE_DISPLAY_ACPI_PUBLICATION


#if NTASI_GPU_RESOURCE_PROFILE
#include "NtasiGpuReservationGuard.h"

//
// The Vulkan and WDDM front ends deliberately bind different IDs so Windows
// can never start both on one physical adapter.  The build chooses one of
// these exact compile-time values; accepting a free-form HID here would make
// the sealed manifest incapable of proving what AML the firmware emits.
//
#if NTASI_GPU_ACPI_HID == 23
#define NTASI_GPU_ACPI_HID_STRING  "NTAS0023"
#elif NTASI_GPU_ACPI_HID == 24
#define NTASI_GPU_ACPI_HID_STRING  "NTAS0024"
#else
#error "NTASI_GPU_ACPI_HID must be 23 (Vulkan) or 24 (WDDM)"
#endif

//
// AppleAgxGpu's _CRS is eight memory resources in a FIXED order, matched
// POSITIONALLY by the driver (ntasi_agx_t6020_resources_validate() in
// drivers/AppleAgxGpu/cores/agx-resource-core/agx_resource.c). Nothing may be
// inserted, removed or reordered here without changing that function.
//
//   0 ASC   1 SGX   2 uat_ttbs   3 uat_pagetables
//   4 uat_handoff   5 hw_data_a  6 hw_data_b      7 globals
//
#define NTASI_GPU_RES_ASC          0
#define NTASI_GPU_RES_SGX          1
#define NTASI_GPU_RES_TTBS         2
#define NTASI_GPU_RES_PAGETABLES   3
#define NTASI_GPU_RES_HANDOFF      4
#define NTASI_GPU_RES_HWDATA_A     5
#define NTASI_GPU_RES_HWDATA_B     6
#define NTASI_GPU_RES_GLOBALS      7
#define NTASI_GPU_RES_COUNT        8

//
// Resources 0 and 1 are MMIO, and the driver validates them against these
// EXACT values -- start AND length -- returning ERR_FIXED for anything else.
// They are therefore a driver ABI constant, not a free derivation: publishing
// the live ADT's own window lengths (gfx-asc reg[0] is 0x6C000, sgx reg[0] is
// 0x100000) would be more "truthful" and would be REFUSED by the driver.
//
// So they are hardcoded here, and then PROVEN against the live ADT before
// anything is published -- NtasiGpuMmioWindowsAgreeWithAdt() below. That is
// the difference between this and the GPU.asl these replaced: a constant that
// is checked against the machine, rather than a constant that is trusted.
//
// SGX deliberately spans 16 MiB rather than sgx's own two reg windows: the
// driver reaches the GPU PMGR page at SgxBase + 0xE80000 (= 0x404E80000,
// /arm-io/pmgr reg[44]) through it, which is outside /arm-io/sgx's reg but
// inside this span. That over-claim is why the check below is "contains the
// real windows", not "equals" them.
//
#define NTASI_GPU_ASC_BASE   0x406400000ULL
#define NTASI_GPU_ASC_SIZE   0x40000ULL
#define NTASI_GPU_SGX_BASE   0x404000000ULL
#define NTASI_GPU_SGX_SIZE   0x1000000ULL

//
// Sizes the driver pins for resources 5-7 (ERR_SIZE otherwise), and the 16 KiB
// alignment it requires of resources 2-7 (ERR_ALIGN otherwise).
//
#define NTASI_GPU_HWDATA_A_SIZE  NTASI_GPU_HANDOFF_HWDATA_A_SIZE
#define NTASI_GPU_HWDATA_B_SIZE  NTASI_GPU_HANDOFF_HWDATA_B_SIZE
#define NTASI_GPU_GLOBALS_SIZE   NTASI_GPU_HANDOFF_GLOBALS_SIZE
#define NTASI_GPU_PAGE_SIZE      NTASI_GPU_HANDOFF_PAGE_SIZE

//
// The granularity the DXE core forces on EfiReservedMemoryType -- 64 KiB on
// AArch64 (MdePkg/Include/AArch64/ProcessorBind.h). Named from the MdePkg
// macro rather than written as 0x10000 so a __DEPRECATED_AARCH64_4K_RUNTIME_
// GRANULARITY build, or another architecture, tracks automatically.
//
#define NTASI_GPU_RESERVED_GRANULARITY  ((UINT64)RUNTIME_PAGE_ALLOCATION_GRANULARITY)

//
// BUILD-TIME GUARD, added 2026-07-31 with the fix for the deadloop this file
// caused on its first boot. It states the two facts that made
// AllocateAlignedReservedPages() fatal here, so a future edit that changes a
// blob size or the requested alignment fails the BUILD instead of wedging a
// machine in DXE:
//
//   1. The alignment the driver needs must be no coarser than the granularity
//      the core already gives reserved memory for free. If it ever became
//      coarser, an alignment wrapper would be needed again -- and the only one
//      MdePkg offers is the one that deadloops on reserved memory, so that
//      must be a conscious decision, not a silent inheritance.
//   2. The three published sizes are individually 16 KiB aligned, which is
//      what makes carving one block into three driver-legal regions valid.
//
// It deliberately does NOT require the total to be a whole number of 64 KiB
// granules -- it is not (0x24000), and that is fine now that the allocation is
// explicitly rounded up rather than handed to a wrapper that trims the
// remainder back with a free the core rejects.
//
STATIC_ASSERT (
  NTASI_GPU_PAGE_SIZE <= NTASI_GPU_RESERVED_GRANULARITY,
  "the GPU _CRS alignment is coarser than the reserved-memory granularity; a plain "
  "AllocateReservedPages() no longer satisfies it, and AllocateAlignedReservedPages() "
  "ASSERT_EFI_ERRORs on the free-back (MemoryAllocationLib.c:222 via Page.c:1938)"
  );
STATIC_ASSERT (
  (NTASI_GPU_HWDATA_A_SIZE % NTASI_GPU_PAGE_SIZE) == 0 &&
  (NTASI_GPU_HWDATA_B_SIZE % NTASI_GPU_PAGE_SIZE) == 0 &&
  (NTASI_GPU_GLOBALS_SIZE % NTASI_GPU_PAGE_SIZE) == 0,
  "hw_data_a/hw_data_b/globals must each be a whole number of 16 KiB pages or carving "
  "one block into three leaves a misaligned region the driver refuses (ERR_ALIGN)"
  );

//
// Published GSIV for the AGX ASC mailbox doorbell. The physical line is AIC
// 1146 (/arm-io/gfx-asc interrupts[2]), which is above the GIC carrier's 1019
// limit and is illegal as a GSIV, so the CSRT ALI2 tail translates 46 -> 1146.
// CSRT.aslc carries that entry under this same NTASI_GPU_RESOURCE_PROFILE
// flag, so the two cannot get out of step.
//
// 46, NOT 40: 40 is the media features's admac-sio. See the CSRT.aslc header.
//
#define NTASI_GPU_PUBLISHED_GSIV  46
#define NTASI_GPU_PHYSICAL_AIC    1146

typedef struct {
  UINT64     Base;
  UINT64     Size;
  BOOLEAN    Resolved;
} NTASI_GPU_REGION;

typedef struct {
  //
  // Indexed by NTASI_GPU_RES_*, so the publication loop cannot get the order
  // wrong by construction. Entries 0 and 1 are filled from the constants
  // above; 2-4 from the live ADT; 5-7 from the live ADT if it ever carries
  // them, and otherwise from a firmware-owned allocation.
  //
  NTASI_GPU_REGION    Resources[NTASI_GPU_RES_COUNT];
  UINTN               AdtResolvedCount;
  BOOLEAN             PrebootHandoffPresent;
  BOOLEAN             PlaceholdersAllocated;
  BOOLEAN             BackingPoolPresent;
  UINT32              ChipId;
  UINT64              GlobalsSize;
  NTASI_GPU_BACKING_POOL_V1  BackingPool;
} NTASI_GPU_HANDOFF;

//
// GPU preboot carveout reservation. Runs from DXE, not PEI -- see
// NtasiGpuReservationGuard.h for the full incident history of why this
// moved here on 2026-07-30. Every stage below logs a breadcrumb before it
// runs, the same pattern that turned ANS's unreported hang into a
// one-line diagnosis: DXE has a console and (via CpuDxe, apriori-
// dispatched before this driver ever runs) an installed exception vector
// table, so a bug here produces a diagnosable fault or a logged failure,
// never 0 bytes of UART output.
//

STATIC
UINT64
NtasiCurrentStackPointer (
  VOID
  )
{
  UINT64  Sp;

  Sp = 0;
  __asm__ __volatile__ ("mov %0, sp" : "=r" (Sp));
  return Sp;
}

//
// Both memory windows the GPU carveout guard needs, derived live from this
// boot's own boot_args.
//
// WHY NOT PcdSystemMemoryBase/PcdSystemMemorySize -- a hardware-confirmed
// trap, 2026-07-30: those two are declared in [PcdsPatchableInModule]
// (T602XFamilyPkg.dsc.inc), so PatchPcdSet64() in PrePi writes PrePi's OWN
// copy. A DXE driver that calls PcdGet64() on them reads its own,
// never-patched copy, i.e. the DSC defaults 0x10000000000/0x400000000 -- the
// whole 16 GiB physical span, not the ~15.4 GiB window m1n1 actually handed
// this firmware. The captured hardware log proves it: every GPU boot printed
//
//   AppleAgxGpu: uat_ttbs: 0x103FFFB8000/+0x4000 unexpectedly overlaps Mu's
//   system-memory window [0x10000000000, 0x10400000000); refusing to reserve
//
// while the real window ends at 0x103DB29C000 (phys_base 0x10001E40000 +
// mem_size 0x3D945C000, printed by PEI as "Top of system RAM"). All three
// carveouts sit safely ABOVE the real top and were rejected purely because
// the comparison window was the unpatched default. The guard was not too
// aggressive -- it was being fed the wrong numbers.
//
// boot_args is the one source that is correct in DXE: PrePi's EarlySetup()
// (AdtParser.c) copies the whole struct to the FIXED address
// PcdBootArgsPointer, and computes SystemMemoryBase/Size from exactly the
// two fields read below. SmbiosInfoDxe.c already reads it this way from DXE.
//
//   Mu window   = [phys_base, phys_base + mem_size)          (what PEI meant)
//   DRAM window = [ALIGN_DOWN(phys_base, 4GiB),
//                  ALIGN_DOWN(phys_base, 4GiB) + mem_size_actual)
//
// The DRAM formula is byte for byte m1n1's own top_of_memory_alloc(), and the
// same one NtasiDeriveWirelessReservation() in MemoryInitPeiLib.c uses. Only
// mem_size_actual exposes the real installed capacity; mem_size is
// deliberately smaller because it excludes m1n1's reservations and Apple's
// preboot carveouts -- which is precisely where the GPU's UAT regions live.
//
// Returns FALSE if boot_args is absent or its fields are unusable. Callers
// treat that as "cannot prove any candidate is backed by DRAM, and cannot
// prove it avoids Mu's own memory" and reserve nothing -- degraded GPU, never
// a boot risk.
//
STATIC
BOOLEAN
NtasiDeriveBootArgsWindows (
  OUT UINT64  *MuWindowBase,
  OUT UINT64  *MuWindowTop,
  OUT UINT64  *DramWindowBase,
  OUT UINT64  *DramWindowTop
  )
{
  CONST struct boot_args  *BootArgs;
  UINT64                  MemSizeActual;
  UINT64                  PhysBase;
  UINT64                  MemSize;

  *MuWindowBase   = 0;
  *MuWindowTop    = 0;
  *DramWindowBase = 0;
  *DramWindowTop  = 0;

  BootArgs = (CONST struct boot_args *)(UINTN)FixedPcdGet64 (PcdBootArgsPointer);
  if (BootArgs == NULL) {
    DEBUG ((DEBUG_ERROR, "AppleAgxGpu: no boot_args at PcdBootArgsPointer; cannot bound carveouts, GPU degraded\n"));
    return FALSE;
  }

  MemSizeActual = 0;
  switch (BootArgs->revision) {
    case 1:
      MemSizeActual = BootArgs->rv1.mem_size_actual;
      break;
    case 2:
      MemSizeActual = BootArgs->rv2.mem_size_actual;
      break;
    case 3:
      MemSizeActual = BootArgs->rv3.mem_size_actual;
      break;
    default:
      DEBUG ((DEBUG_ERROR, "AppleAgxGpu: unknown boot_args revision %u; cannot bound carveouts, GPU degraded\n", BootArgs->revision));
      return FALSE;
  }

  PhysBase = BootArgs->phys_base;
  MemSize  = BootArgs->mem_size;

  if ((PhysBase == 0) || (MemSize == 0) || (MemSize > (1ULL << 40)) ||
      (PhysBase > MAX_UINT64 - MemSize))
  {
    DEBUG ((
      DEBUG_ERROR,
      "AppleAgxGpu: boot_args phys_base/mem_size unusable (0x%lx/0x%lx); cannot bound carveouts, GPU degraded\n",
      PhysBase,
      MemSize
      ));
    return FALSE;
  }

  if ((MemSizeActual == 0) || (MemSizeActual > (1ULL << 40)) ||
      (MemSizeActual < MemSize))
  {
    DEBUG ((
      DEBUG_ERROR,
      "AppleAgxGpu: boot_args mem_size_actual unusable (0x%lx vs mem_size 0x%lx); cannot bound carveouts, GPU degraded\n",
      MemSizeActual,
      MemSize
      ));
    return FALSE;
  }

  *MuWindowBase   = PhysBase;
  *MuWindowTop    = PhysBase + MemSize;
  *DramWindowBase = PhysBase & ~(SIZE_4GB - 1);
  if (*DramWindowBase > MAX_UINT64 - MemSizeActual) {
    DEBUG ((DEBUG_ERROR, "AppleAgxGpu: DRAM window 0x%lx + 0x%lx overflows; GPU degraded\n", *DramWindowBase, MemSizeActual));
    *MuWindowBase   = 0;
    *MuWindowTop    = 0;
    *DramWindowBase = 0;
    return FALSE;
  }

  *DramWindowTop = *DramWindowBase + MemSizeActual;
  if (*DramWindowTop < *MuWindowTop) {
    DEBUG ((
      DEBUG_ERROR,
      "AppleAgxGpu: derived DRAM top 0x%lx is below Mu's own top 0x%lx; refusing to trust either, GPU degraded\n",
      *DramWindowTop,
      *MuWindowTop
      ));
    *MuWindowBase   = 0;
    *MuWindowTop    = 0;
    *DramWindowBase = 0;
    *DramWindowTop  = 0;
    return FALSE;
  }

  return TRUE;
}

//
// Refuse Base/Size if it does not lie entirely inside the machine's real
// installed-DRAM window, if it contains the live stack pointer, or if it
// unexpectedly overlaps Mu's own [SystemMemoryBase, SystemMemoryTop)
// window -- every carveout this function reserves is asserted to live
// entirely outside that window (iBoot's own reservation, above the
// boot_args memory ceiling) but still inside real DRAM, so an overlap or an
// out-of-DRAM address both mean the address is wrong, not that the carveout
// is unusually placed.
//
STATIC
BOOLEAN
NtasiGpuCarveoutIsSafe (
  IN CONST CHAR8           *Label,
  IN UINT64                Base,
  IN UINT64                Size,
  IN EFI_PHYSICAL_ADDRESS  SystemMemoryBase,
  IN EFI_PHYSICAL_ADDRESS  SystemMemoryTop,
  IN UINT64                DramWindowBase,
  IN UINT64                DramWindowTop,
  IN UINT64                CurrentStackPointer
  )
{
  if (!NtasiRangeWithinWindow (Base, Size, DramWindowBase, DramWindowTop)) {
    DEBUG ((
      DEBUG_ERROR,
      "AppleAgxGpu: %a: 0x%lx/+0x%lx is not inside this machine's real DRAM window [0x%lx, 0x%lx) "
      "derived from boot_args mem_size_actual; refusing to reserve, GPU degraded\n",
      Label,
      Base,
      Size,
      DramWindowBase,
      DramWindowTop
      ));
    return FALSE;
  }

  if (NtasiRangeContainsPoint (Base, Size, CurrentStackPointer)) {
    DEBUG ((
      DEBUG_ERROR,
      "AppleAgxGpu: %a: 0x%lx/+0x%lx contains the live stack pointer (0x%lx); refusing to reserve, GPU degraded\n",
      Label,
      Base,
      Size,
      CurrentStackPointer
      ));
    return FALSE;
  }

  if (NtasiRangesOverlap (Base, Size, SystemMemoryBase, SystemMemoryTop - SystemMemoryBase)) {
    DEBUG ((
      DEBUG_ERROR,
      "AppleAgxGpu: %a: 0x%lx/+0x%lx unexpectedly overlaps Mu's system-memory window [0x%lx, 0x%lx); refusing to reserve, GPU degraded\n",
      Label,
      Base,
      Size,
      SystemMemoryBase,
      SystemMemoryTop
      ));
    return FALSE;
  }

  return TRUE;
}

//
// Read a raw 64-bit Apple ADT scalar property (the "-base"/"-size" style
// properties are stored as a bare native UINT64, not an OpenFirmware
// #address-cells/#size-cells encoded "reg" pair -- see m1n1's
// ADT_GETPROP(adt, node, "gfx-handoff-base", &u64_var) in src/adt.h,
// which copies sizeof(UINT64) bytes verbatim).
//
STATIC
BOOLEAN
NtasiGpuDtNodeU64 (
  IN  dt_node_t    *Node,
  IN  CONST CHAR8  *PropName,
  OUT UINT64       *Value
  )
{
  VOID    *Raw;
  UINTN   Length;

  if (Node == NULL) {
    return FALSE;
  }

  Raw = dt_node_prop (Node, PropName, &Length);
  if ((Raw == NULL) || (Length < sizeof (UINT64))) {
    return FALSE;
  }

  *Value = *(UINT64 *)Raw;
  return TRUE;
}

//
// The AGX max frequency is the last/highest perf-states entry on this Mac.
// J316s (/arm-io/sgx perf-states) reports 1296000000 Hz; 1296000 kHz is the
// fallback. G14X keeps its 1398000 kHz DSD contract.
//
STATIC
UINT64
NtasiGpuMaxFrequencyKhz (
  IN  UINT32  ChipId
  )
{
  dt_node_t  *Sgx;
  VOID       *Raw;
  UINTN      Length;
  UINT32     *Words;
  UINT64     MaxHz;
  UINTN      Index;

  if ((ChipId != 0x6000U) && (ChipId != 0x6001U) && (ChipId != 0x6002U)) {
    return 1398000ULL;
  }

  MaxHz = 0;
  Sgx   = dt_get ("/arm-io/sgx");
  if (Sgx != NULL) {
    Raw = dt_node_prop (Sgx, "perf-states", &Length);
    if ((Raw != NULL) && (Length >= 2 * sizeof (UINT32)) &&
        ((Length % (2 * sizeof (UINT32))) == 0)) {
      Words = (UINT32 *)Raw;
      for (Index = 0; Index < Length / (2 * sizeof (UINT32)); Index++) {
        if (Words[Index * 2] > MaxHz) {
          MaxHz = Words[Index * 2];
        }
      }
    }
  }

  return (MaxHz != 0) ? (MaxHz / 1000ULL) : 1296000ULL;
}

STATIC
UINT64
NtasiGpuMailboxAic (
  IN  UINT32  ChipId
  )
{
  return ((ChipId == 0x6000U) || (ChipId == 0x6001U) || (ChipId == 0x6002U))
           ? 1062ULL : NTASI_GPU_PHYSICAL_AIC;
}

//
// uat_ttbs / uat_pagetables / uat_handoff: fixed silicon carveouts read
// live from the "/arm-io/sgx" ADT node, using exactly the property names
// m1n1's dt_set_region() (src/kboot_gpu.c) reads for the same three
// regions ("gpu-region", "gfx-shared-region", "gfx-handoff" + "-base"/
// "-size"). Confirmed against a live m1n1 boot log on 2026-07-30: two of
// the three are byte-exact matches for "MMU: Adding Normal-NC mapping"
// lines printed at 0x103fffb8000 and 0x103fff70000. Every candidate is
// still run through NtasiGpuCarveoutIsSafe() before being reserved.
//
// Uses gDS->AddMemorySpace(..., EfiGcdMemoryTypeReserved, ...) rather than
// a PEI resource HOB: nothing in Mu's own memory map ever claims this
// address range on its own (it sits above SystemMemoryTop), so this is
// purely documentation in the GCD memory space map, not a requirement for
// correctness, and a failure here is logged and never fatal.
//
STATIC
BOOLEAN
NtasiReserveGpuAdtCarveout (
  IN dt_node_t             *SgxNode,
  IN CONST CHAR8           *AdtPropertyPrefix,
  IN CONST CHAR8           *Label,
  IN EFI_PHYSICAL_ADDRESS  SystemMemoryBase,
  IN EFI_PHYSICAL_ADDRESS  SystemMemoryTop,
  IN UINT64                DramWindowBase,
  IN UINT64                DramWindowTop,
  IN UINT64                CurrentStackPointer,
  OUT NTASI_GPU_REGION     *Region OPTIONAL
  )
{
  CHAR8       PropName[40];
  UINT64      Base;
  UINT64      Size;
  EFI_STATUS  Status;

  DEBUG ((DEBUG_INFO, "AppleAgxGpu: stage \"resolve-%a\"\n", Label));

  AsciiSPrint (PropName, sizeof (PropName), "%a-base", AdtPropertyPrefix);
  if (!NtasiGpuDtNodeU64 (SgxNode, PropName, &Base)) {
    DEBUG ((DEBUG_ERROR, "AppleAgxGpu: %a: missing ADT property \"%a\" on /arm-io/sgx; GPU degraded\n", Label, PropName));
    return FALSE;
  }

  AsciiSPrint (PropName, sizeof (PropName), "%a-size", AdtPropertyPrefix);
  if (!NtasiGpuDtNodeU64 (SgxNode, PropName, &Size)) {
    DEBUG ((DEBUG_ERROR, "AppleAgxGpu: %a: missing ADT property \"%a\" on /arm-io/sgx; GPU degraded\n", Label, PropName));
    return FALSE;
  }

  DEBUG ((DEBUG_INFO, "AppleAgxGpu: %a: ADT reports 0x%lx/+0x%lx\n", Label, Base, Size));

  if ((Size == 0) || (Base > MAX_UINT64 - (Size - 1))) {
    DEBUG ((DEBUG_ERROR, "AppleAgxGpu: %a: implausible ADT region 0x%lx/+0x%lx; GPU degraded\n", Label, Base, Size));
    return FALSE;
  }

  DEBUG ((DEBUG_INFO, "AppleAgxGpu: stage \"safety-check-%a\"\n", Label));
  if (!NtasiGpuCarveoutIsSafe (
         Label,
         Base,
         Size,
         SystemMemoryBase,
         SystemMemoryTop,
         DramWindowBase,
         DramWindowTop,
         CurrentStackPointer
         ))
  {
    return FALSE;
  }

  DEBUG ((DEBUG_INFO, "AppleAgxGpu: stage \"gcd-reserve-%a\"\n", Label));
  Status = gDS->AddMemorySpace (EfiGcdMemoryTypeReserved, Base, Size, 0);
  if (EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_ERROR,
      "AppleAgxGpu: %a: gDS->AddMemorySpace(0x%lx, +0x%lx) failed: %r (documentation-only reservation; not fatal)\n",
      Label,
      Base,
      Size,
      Status
      ));
    return FALSE;
  }

  DEBUG ((DEBUG_INFO, "AppleAgxGpu: %a: reserved 0x%lx/+0x%lx (out-of-window carveout, GCD)\n", Label, Base, Size));

  //
  // Only recorded for publication AFTER every safety check above passed and
  // the GCD reservation succeeded. A region that failed any of them leaves
  // Resolved FALSE and can never reach a _CRS.
  //
  if (Region != NULL) {
    Region->Base     = Base;
    Region->Size     = Size;
    Region->Resolved = TRUE;
  }

  return TRUE;
}

//
// THE NTAS0023 PUBLICATION DECISION, MADE EXPLICIT (2026-07-30).
//
// AppleAgxGpu's _CRS contract is eight resources in a fixed order:
//   0 ASC, 1 SGX, 2 uat_ttbs, 3 uat_pagetables, 4 uat_handoff,
//   5 hw_data_a, 6 hw_data_b, 7 globals.
//
// Resources 2-4 are real silicon carveouts and ARE derivable: they come from
// "/arm-io/sgx"'s gpu-region / gfx-shared-region / gfx-handoff "-base"/"-size"
// properties, exactly the ones m1n1's kboot_gpu.c reads for Linux. This
// function resolves them live, bounds them against the machine's real DRAM
// window, and reserves them in the GCD.
//
// Resources 5-7 have NO live source on this boot path:
//   * /arm-io/sgx carries no matching property (a live probe found only
//     gpu-region, gfx-shared-region, gfx-handoff, ttbat-phys-addr-base and
//     rtkit-private-vm-region-base/size).
//   * m1n1's dt_set_gpu() -- the only code that computes anything comparable
//     -- is never called on this project's chainload/HV path.
//   * A prior attempt to compute them from Mu's own memory window crashed the
//     machine twice (see NtasiGpuReservationGuard.h).
//
// Until 2026-07-30 the tree "handled" this by shipping a static GPU.asl whose
// _CRS hardcoded hw_data_a at [0x103db294000, 0x103db29c000) -- inside OS RAM,
// ending exactly at SystemMemoryTop, and containing the exact SP_EL1
// (0x103db29ba10) that crashed PEI. That table was ALSO never installed: its
// FFS GUID was not one of the four Pcd*AcpiTableStorageFile GUIDs
// AcpiPlatformDxe reads, so it was compiled into every gpu-build FV and
// silently ignored. Both facts were accidents.
//
// They are now decisions. GPU.asl and GpuAcpiTables.inf are deleted, so no
// build can ship those addresses again.
//
// HOW THIS IS RESOLVED, 2026-07-31. NTAS0023 is now published behind
// NTASI_ENABLE_GPU_ACPI_PUBLICATION, and the three unsourceable resources are
// no longer guessed OR omitted -- they are BACKED. See
// NtasiGpuAllocatePlaceholderHandoff(): when the live ADT does not carry them,
// firmware allocates one 16 KiB-aligned EfiReservedMemoryType block and carves
// hw_data_a/hw_data_b/globals out of it, zero-filled.
//
// This corrects a factual error in the previous version of this comment, which
// claimed firmware-allocated regions would be refused by "the driver's carveout
// gate" and so "publication buys nothing". That is not what the gate does.
// AgxkmdVerifyCarveoutsNotOsOwned() walks MmGetPhysicalMemoryRanges() and
// refuses ranges Windows OWNS; EfiReservedMemoryType pages are excluded from
// that list, so they are exactly the RESERVED verdict it accepts. The refusal
// happens later and elsewhere -- in the calibration blob validator, which
// detects an all-zero blob deliberately, because the DT reserves zero
// placeholders before m1n1 fills them. So publication buys the machine getting
// all the way to the ONE gate that names the missing thing, instead of the
// device never existing. And the harm the old comment feared -- addresses
// inside memory Windows owns -- is eliminated by construction, not mitigated.
//
// Nothing is claimed falsely: _DSD carries ntasp,preboot-handoff-present = 0
// whenever the blobs are placeholders, and the payload sizes and CRC32s the
// deleted GPU.asl asserted are NOT republished, because they described data
// captured on a different boot.
//
// WHAT STILL UNBLOCKS THE REAL THING. This function probes all six regions
// using one naming convention. The moment "/arm-io/sgx" carries
// hw-data-a-base/-size, hw-data-b-base/-size and gpu-globals-base/-size -- i.e.
// m1n1 publishes the preboot handoff its own _DSD contract already promises --
// all six resolve, PrebootHandoffPresent becomes TRUE, the placeholder path is
// skipped, and _DSD flips to 1 with no other change.
//
// WORTH RAISING WITH THE AGX WORKSTREAM: in Asahi these three are not preboot
// carveouts at all. HwDataA/HwDataB/Globals are AGX *initdata* structures the
// GPU driver builds itself at runtime from the ADT's power/perf tables; m1n1
// only forwards those tables (as DT properties), it never allocates a region
// for them. If AppleAgxGpu built them the same way, resources 5-7 would not
// need to exist at all and the placeholder path could be deleted outright.
// That is a driver-side ABI question, not something firmware can decide
// unilaterally, which is why the 8-resource contract is honoured here rather
// than unilaterally shortened -- a 5-resource _CRS is refused by the driver's
// own ERR_COUNT check and would publish a device that can never start.
//
STATIC
VOID
NtasiReportGpuPublicationDecision (
  IN UINTN  ResolvedRegions,
  IN UINTN  TotalRegions
  )
{
  DEBUG ((
    (ResolvedRegions == TotalRegions) ? DEBUG_INFO : DEBUG_WARN,
    "AppleAgxGpu: %Lu of %Lu preboot regions resolved from the live ADT\n",
    (UINT64)ResolvedRegions,
    (UINT64)TotalRegions
    ));

  if (ResolvedRegions == TotalRegions) {
    DEBUG ((
      DEBUG_WARN,
      "AppleAgxGpu: the live ADT now carries hw-data-a/hw-data-b/gpu-globals -- the real "
      "m1n1 preboot handoff is present and is what gets published. The firmware-owned "
      "placeholder path is not taken this boot.\n"
      ));
  } else {
    DEBUG ((
      DEBUG_WARN,
      "AppleAgxGpu: hw_data_a/hw_data_b/globals are absent from the live ADT, as expected on "
      "this chainload/HV path (m1n1's dt_set_gpu() never runs, and /arm-io/sgx carries only "
      "gpu-region, gfx-shared-region, gfx-handoff, ttbat-phys-addr-base and "
      "rtkit-private-vm-region-*).\n"
      ));
  }

#if !NTASI_ENABLE_GPU_ACPI_PUBLICATION
  DEBUG ((
    DEBUG_ERROR,
    "AppleAgxGpu: %a NOT PUBLISHED -- this build has NTASI_ENABLE_GPU_ACPI_PUBLICATION "
    "off, so the GPU build reserves carveouts only. GPU unavailable; boot unaffected.\n",
    NTASI_GPU_ACPI_HID_STRING
    ));
#endif
}

/**
  Resolve and reserve the GPU's out-of-window ADT carveouts. Called once
  from AcpiPlatformEntryPoint, late in DXE dispatch.
**/
STATIC
VOID
NtasiResolveAndReserveGpuCarveouts (
  OUT NTASI_GPU_HANDOFF  *Handoff
  )
{
  dt_node_t  *SgxNode;
  UINT64     CurrentSp;
  UINT64     SystemMemoryBase;
  UINT64     SystemMemoryTop;
  UINT64     DramWindowBase;
  UINT64     DramWindowTop;
  UINTN      Resolved;
  UINTN      Total;

  Resolved = 0;
  Total    = 6;

  ZeroMem (Handoff, sizeof (*Handoff));
  Handoff->ChipId     = NtasiGpuChipId ();
  Handoff->GlobalsSize = NtasiGpuGlobalsSizeForChip (Handoff->ChipId);

#if NTASI_GPU_ACPI_HID == 24
  {
    EFI_HOB_GUID_TYPE  *GuidHob;
    GuidHob = GetFirstGuidHob (&mNtasiGpuBackingPoolHobGuid);
    if ((GuidHob != NULL) &&
        (GET_GUID_HOB_DATA_SIZE (GuidHob) == sizeof (Handoff->BackingPool)))
    {
      CopyMem (&Handoff->BackingPool, GET_GUID_HOB_DATA (GuidHob), sizeof (Handoff->BackingPool));
      Handoff->BackingPoolPresent = TRUE;
    }
  }
#endif

  DEBUG ((DEBUG_INFO, "AppleAgxGpu: bring-up starting\n"));

  CurrentSp = NtasiCurrentStackPointer ();

  DEBUG ((DEBUG_INFO, "AppleAgxGpu: stage \"derive-memory-windows\"\n"));
  if (!NtasiDeriveBootArgsWindows (
         &SystemMemoryBase,
         &SystemMemoryTop,
         &DramWindowBase,
         &DramWindowTop
         ))
  {
    // Already logged in detail. Without provable windows there is no way to
    // tell a real carveout from a stale constant, so reserve nothing.
    NtasiReportGpuPublicationDecision (0, Total);
    DEBUG ((DEBUG_INFO, "AppleAgxGpu: bring-up finished\n"));
    return;
  }

  DEBUG ((
    DEBUG_INFO,
    "AppleAgxGpu: real DRAM window [0x%lx, 0x%lx); Mu window [0x%lx, 0x%lx); sp=0x%lx\n",
    DramWindowBase,
    DramWindowTop,
    SystemMemoryBase,
    SystemMemoryTop,
    CurrentSp
    ));

  //
  // Make the PatchableInModule trap visible instead of silently misleading.
  // If these ever agree, PrePi's patch has become visible to DXE and the
  // boot_args derivation above can be revisited; until then a disagreement
  // is expected and is exactly why this code does not use them.
  //
  if ((PcdGet64 (PcdSystemMemoryBase) != SystemMemoryBase) ||
      ((PcdGet64 (PcdSystemMemoryBase) + PcdGet64 (PcdSystemMemorySize)) != SystemMemoryTop))
  {
    DEBUG ((
      DEBUG_WARN,
      "AppleAgxGpu: PcdSystemMemoryBase/Size read [0x%lx, 0x%lx) in this module -- "
      "PatchableInModule copies are per-module and PrePi's patch is not visible here; "
      "using the boot_args-derived window above instead\n",
      PcdGet64 (PcdSystemMemoryBase),
      PcdGet64 (PcdSystemMemoryBase) + PcdGet64 (PcdSystemMemorySize)
      ));
  }

  DEBUG ((DEBUG_INFO, "AppleAgxGpu: stage \"find-sgx-node\"\n"));
  SgxNode = dt_get ("/arm-io/sgx");
  if (SgxNode == NULL) {
    DEBUG ((DEBUG_ERROR, "AppleAgxGpu: \"/arm-io/sgx\" ADT node not found; all GPU preboot reservations skipped, GPU degraded\n"));
  } else {
    //
    // All six AppleAgxGpu preboot regions, probed with ONE naming convention.
    // The first three exist today. The last three are what m1n1 must publish
    // before NTAS0023 can be built truthfully -- probing for them now means
    // the day they appear, this log line says so and nothing here has to
    // change to notice.
    //
    STATIC CONST struct {
      CONST CHAR8    *Prefix;
      CONST CHAR8    *Label;
      UINTN          ResourceIndex;
    } Regions[] = {
      { "gpu-region",        "uat_ttbs",       NTASI_GPU_RES_TTBS       },
      { "gfx-shared-region", "uat_pagetables", NTASI_GPU_RES_PAGETABLES },
      { "gfx-handoff",       "uat_handoff",    NTASI_GPU_RES_HANDOFF    },
      { "hw-data-a",         "hw_data_a",      NTASI_GPU_RES_HWDATA_A   },
      { "hw-data-b",         "hw_data_b",      NTASI_GPU_RES_HWDATA_B   },
      { "gpu-globals",       "globals",        NTASI_GPU_RES_GLOBALS    },
    };
    UINTN  Index;

    for (Index = 0; Index < ARRAY_SIZE (Regions); Index++) {
      if (NtasiReserveGpuAdtCarveout (
            SgxNode,
            Regions[Index].Prefix,
            Regions[Index].Label,
            SystemMemoryBase,
            SystemMemoryTop,
            DramWindowBase,
            DramWindowTop,
            CurrentSp,
            &Handoff->Resources[Regions[Index].ResourceIndex]
            ))
      {
        Resolved++;
      }
    }

    Total = ARRAY_SIZE (Regions);
  }

  Handoff->AdtResolvedCount = Resolved;

  //
  // The host has already read back and authenticated m1n1's three stamps, but
  // Mu must not turn that host assertion into firmware provenance merely
  // because six plausible-looking UINT64 properties appeared in the ADT.
  // Independently require the exact reservation m1n1 itself accepts: one
  // canonical, contiguous 0x24000 block below the top-of-DRAM firmware band,
  // split 0x8000/0x4000/0x18000 on 16 KiB boundaries.  This binds the GCD
  // reservation, _CRS publication and m1n1 producer to the same physical
  // bytes.  Any disagreement falls back to firmware-owned zero placeholders.
  //
  if (Handoff->Resources[NTASI_GPU_RES_HWDATA_A].Resolved &&
      Handoff->Resources[NTASI_GPU_RES_HWDATA_B].Resolved &&
      Handoff->Resources[NTASI_GPU_RES_GLOBALS].Resolved &&
      !NtasiGpuHandoffGeometryIsCanonicalFor (
         DramWindowTop,
         Handoff->Resources[NTASI_GPU_RES_HWDATA_A].Base,
         Handoff->Resources[NTASI_GPU_RES_HWDATA_A].Size,
         Handoff->Resources[NTASI_GPU_RES_HWDATA_B].Base,
         Handoff->Resources[NTASI_GPU_RES_HWDATA_B].Size,
         Handoff->Resources[NTASI_GPU_RES_GLOBALS].Base,
         Handoff->Resources[NTASI_GPU_RES_GLOBALS].Size,
         Handoff->GlobalsSize
         ) &&
      !NtasiGpuHandoffGeometryIsOutOfWindowFor (
         SystemMemoryTop,
         DramWindowTop,
         Handoff->Resources[NTASI_GPU_RES_HWDATA_A].Base,
         Handoff->Resources[NTASI_GPU_RES_HWDATA_A].Size,
         Handoff->Resources[NTASI_GPU_RES_HWDATA_B].Base,
         Handoff->Resources[NTASI_GPU_RES_HWDATA_B].Size,
         Handoff->Resources[NTASI_GPU_RES_GLOBALS].Base,
         Handoff->Resources[NTASI_GPU_RES_GLOBALS].Size,
         Handoff->GlobalsSize
         ))
  {
    DEBUG ((
      DEBUG_ERROR,
      "AppleAgxGpu: live-ADT hw_data_a/hw_data_b/globals do not match m1n1's canonical "
      "top-of-DRAM reservation geometry; refusing preboot provenance and using zero "
      "placeholders instead\n"
      ));
    Handoff->Resources[NTASI_GPU_RES_HWDATA_A].Resolved = FALSE;
    Handoff->Resources[NTASI_GPU_RES_HWDATA_B].Resolved = FALSE;
    Handoff->Resources[NTASI_GPU_RES_GLOBALS].Resolved  = FALSE;
    Resolved -= 3;
    Handoff->AdtResolvedCount = Resolved;
  }

  //
  // "The preboot handoff is present" means exactly one thing: all three of
  // hw_data_a/hw_data_b/globals came from the live ADT and survived every
  // safety check. It is NOT inferred from the count, because the count would
  // also be satisfied by a different mix.
  //
  Handoff->PrebootHandoffPresent =
    (BOOLEAN)(Handoff->Resources[NTASI_GPU_RES_HWDATA_A].Resolved &&
              Handoff->Resources[NTASI_GPU_RES_HWDATA_B].Resolved &&
              Handoff->Resources[NTASI_GPU_RES_GLOBALS].Resolved);

  NtasiReportGpuPublicationDecision (Resolved, Total);
  DEBUG ((DEBUG_INFO, "AppleAgxGpu: bring-up finished\n"));
}

#if NTASI_ENABLE_GPU_ACPI_PUBLICATION

/**
  Prove the two hardcoded MMIO windows against the live ADT before publishing.

  Resources 0 and 1 cannot be derived, because AppleAgxGpu validates them
  against exact constants and refuses anything else (ERR_FIXED). They can still
  be CHECKED, and that is the whole difference between this and the GPU.asl it
  replaced. Both checks are containment, not equality:

    * ASC must lie entirely INSIDE /arm-io/gfx-asc reg[0]. The published window
      is a 0x40000 prefix of a real 0x6C000 register block, so a subset is
      correct and an equality check would wrongly fail.
    * SGX must CONTAIN /arm-io/sgx reg[0] and reg[1], because the published
      16 MiB span deliberately over-claims in order to reach the GPU PMGR page
      the driver derives at SgxBase + 0xE80000.

  If this machine's ADT ever disagrees, nothing is published at all.
**/
STATIC
BOOLEAN
NtasiGpuMmioWindowsAgreeWithAdt (
  VOID
  )
{
  dt_node_t  *AscNode;
  dt_node_t  *SgxNode;
  UINT64     AscBase;
  UINT64     AscSize;
  UINT64     SgxBase0;
  UINT64     SgxSize0;
  UINT64     SgxBase1;
  UINT64     SgxSize1;

  DEBUG ((DEBUG_INFO, "AppleAgxGpu: stage \"verify-mmio-against-adt\"\n"));

  AscNode = dt_get ("/arm-io/gfx-asc");
  SgxNode = dt_get ("/arm-io/sgx");
  if ((AscNode == NULL) || (SgxNode == NULL)) {
    DEBUG ((
      DEBUG_ERROR,
      "AppleAgxGpu: \"/arm-io/gfx-asc\" or \"/arm-io/sgx\" missing from the live ADT; "
      "NTAS0023 withheld\n"
      ));
    return FALSE;
  }

  if ((dt_node_reg (AscNode, 0, &AscBase, &AscSize) != 0) ||
      (dt_node_reg (SgxNode, 0, &SgxBase0, &SgxSize0) != 0) ||
      (dt_node_reg (SgxNode, 1, &SgxBase1, &SgxSize1) != 0))
  {
    DEBUG ((DEBUG_ERROR, "AppleAgxGpu: could not read GPU \"reg\" windows from the live ADT; NTAS0023 withheld\n"));
    return FALSE;
  }

  DEBUG ((
    DEBUG_INFO,
    "AppleAgxGpu: ADT gfx-asc reg[0]=0x%lx/+0x%lx sgx reg[0]=0x%lx/+0x%lx reg[1]=0x%lx/+0x%lx\n",
    AscBase,
    AscSize,
    SgxBase0,
    SgxSize0,
    SgxBase1,
    SgxSize1
    ));

  if (!NtasiRangeWithinWindow (
         NTASI_GPU_ASC_BASE,
         NTASI_GPU_ASC_SIZE,
         AscBase,
         AscBase + AscSize
         ))
  {
    DEBUG ((
      DEBUG_ERROR,
      "AppleAgxGpu: published ASC window 0x%lx/+0x%lx is not inside the live ADT's gfx-asc "
      "reg[0] [0x%lx, 0x%lx); NTAS0023 withheld\n",
      NTASI_GPU_ASC_BASE,
      NTASI_GPU_ASC_SIZE,
      AscBase,
      AscBase + AscSize
      ));
    return FALSE;
  }

  if (!NtasiRangeWithinWindow (
         SgxBase0,
         SgxSize0,
         NTASI_GPU_SGX_BASE,
         NTASI_GPU_SGX_BASE + NTASI_GPU_SGX_SIZE
         ) ||
      !NtasiRangeWithinWindow (
         SgxBase1,
         SgxSize1,
         NTASI_GPU_SGX_BASE,
         NTASI_GPU_SGX_BASE + NTASI_GPU_SGX_SIZE
         ))
  {
    DEBUG ((
      DEBUG_ERROR,
      "AppleAgxGpu: published SGX window [0x%lx, 0x%lx) does not contain both live sgx reg "
      "windows; NTAS0023 withheld\n",
      NTASI_GPU_SGX_BASE,
      NTASI_GPU_SGX_BASE + NTASI_GPU_SGX_SIZE
      ));
    return FALSE;
  }

  DEBUG ((DEBUG_INFO, "AppleAgxGpu: MMIO windows agree with the live ADT\n"));
  return TRUE;
}

/**
  Back hw_data_a/hw_data_b/globals with memory FIRMWARE owns.

  THIS IS THE FIX FOR THE ORIGINAL BUG. GPU.asl published these three at
  [0x103db278000, 0x103db29c000) -- addresses m1n1's dt_set_gpu() had allocated
  with top_of_memory_alloc() during a DIFFERENT session, on the Linux boot path,
  and which nothing shrinks on this project's chainload/HV path. Mu's own
  boot_args therefore still covered them: they were inside OS RAM, ended exactly
  at SystemMemoryTop, and hw_data_a contained the live PEI SP_EL1 0x103db29ba10.

  There is no live ADT source for them (a full probe of /arm-io/sgx finds only
  gpu-region, gfx-shared-region, gfx-handoff, ttbat-phys-addr-base and
  rtkit-private-vm-region-*), and deriving them from Mu's own window is what
  crashed the machine. So when the ADT does not carry them, firmware ALLOCATES
  them instead of guessing: one EfiReservedMemoryType block, zero-filled,
  carved into the three sizes the driver pins.

  WHY THIS ALLOCATES PLAIN PAGES AND NOT AllocateAlignedReservedPages().
  CORRECTED 2026-07-31 after the first boot of this code wedged Mu.

  The first version asked for EFI_SIZE_TO_PAGES(0x24000) = 36 pages at 16 KiB
  alignment via AllocateAlignedReservedPages(). That function is unusable for
  EfiReservedMemoryType on AArch64, and it does not fail gracefully -- it
  DEADLOOPS:

    * MdePkg/Library/UefiMemoryAllocationLib/MemoryAllocationLib.c:189-223
      implements alignment by OVER-allocating (Pages + EFI_SIZE_TO_PAGES
      (Alignment) = 40 pages) and then gBS->FreePages()-ing the unaligned head
      and tail back.
    * MdeModulePkg/Core/Dxe/Mem/Page.c:1649-1657 forces EfiReservedMemoryType
      allocations to RUNTIME_PAGE_ALLOCATION_GRANULARITY, which is 0x10000 on
      AArch64 (MdePkg/Include/AArch64/ProcessorBind.h:169). The base therefore
      comes back 64 KiB aligned and the head free is skipped -- but the TAIL
      free is at Base + EFI_PAGES_TO_SIZE (36) = Base + 0x24000, which is only
      16 KiB aligned.
    * Page.c:1928-1941 rejects a free of a reserved range whose address is not
      64 KiB aligned with EFI_INVALID_PARAMETER, and MemoryAllocationLib.c:222
      turns that into ASSERT_EFI_ERROR() -> CpuDeadLoop() in a DEBUG build.

  Measured, not deduced. The 3450262 boot's last line on the secondary UART is:

      AppleAgxGpu: stage "allocate-placeholder-handoff"
      ASSERT_EFI_ERROR (Status = Invalid Parameter)
      ASSERT [AcpiPlatform] MemoryAllocationLib.c(222): !(((RETURN_STATUS)(Status)) >= 0x8000000000000000ULL)

  and nothing after it. Every DXE driver ordered behind AcpiPlatformDxe never
  ran, Mu never reached ExitBootServices, and Windows never started.

  The alignment wrapper was never needed in the first place: the DXE core
  already rounds a reserved allocation up to 64 KiB and returns a 64 KiB
  aligned base, and 64 KiB alignment satisfies the driver's 16 KiB requirement
  a fortiori. So this asks for a page count that is already a whole number of
  64 KiB granules and takes the base the core hands back. That request is
  exactly what the core would have rounded to anyway, so no memory is wasted
  relative to the broken version, and there is no free-back step to fail.

  That makes the published addresses true by construction rather than by
  assumption. EfiReservedMemoryType is excluded from the OS's usable RAM, so
  these pages never appear in Windows' MmGetPhysicalMemoryRanges() and cannot
  collide with anything Windows owns -- which is exactly what AppleAgxGpu's
  carveout gate checks, and it will pass.

  The blobs are ZERO, and that is stated rather than hidden: _DSD carries
  ntasp,preboot-handoff-present = 0. The driver's own calibration validator
  rejects an all-zero blob by design (it exists precisely because the DT
  reserves zero placeholders before m1n1 fills them), so bring-up stops at a
  named, non-destructive gate instead of the device never appearing at all.

  @retval TRUE   All three are backed and recorded.
  @retval FALSE  Nothing was allocated; the caller must withhold NTAS0023.
**/
STATIC
BOOLEAN
NtasiGpuAllocatePlaceholderHandoff (
  IN OUT NTASI_GPU_HANDOFF  *Handoff,
  IN     UINT64             CurrentStackPointer
  )
{
  UINT64  Total;
  UINT64  Allocation;
  VOID    *Block;
  UINT64  Base;

  if ((Handoff->GlobalsSize == 0) ||
      ((Handoff->GlobalsSize & (NTASI_GPU_PAGE_SIZE - 1)) != 0)) {
    DEBUG ((DEBUG_ERROR, "AppleAgxGpu: invalid Globals aperture size 0x%lx; NTAS0023 withheld\n",
      Handoff->GlobalsSize));
    return FALSE;
  }

  Total = NTASI_GPU_HWDATA_A_SIZE + NTASI_GPU_HWDATA_B_SIZE + Handoff->GlobalsSize;

  //
  // What is actually taken from the core: Total rounded up to the reserved-
  // memory granularity the core enforces anyway. Computed rather than assumed
  // so the tail padding is owned, zeroed and logged instead of being an
  // invisible rounding artefact.
  //
  Allocation = ALIGN_VALUE (Total, (UINT64)NTASI_GPU_RESERVED_GRANULARITY);

  DEBUG ((DEBUG_INFO, "AppleAgxGpu: stage \"allocate-placeholder-handoff\"\n"));

  //
  // One contiguous block. NOT AllocateAlignedReservedPages() -- see the
  // function header for the deadloop that call caused on 2026-07-31. The core
  // returns EfiReservedMemoryType at RUNTIME_PAGE_ALLOCATION_GRANULARITY
  // alignment (Page.c:1649-1657), which is a multiple of the 16 KiB the driver
  // requires, so no alignment wrapper is involved and nothing is freed back.
  //
  Block = AllocateReservedPages (EFI_SIZE_TO_PAGES ((UINTN)Allocation));
  if (Block == NULL) {
    DEBUG ((
      DEBUG_ERROR,
      "AppleAgxGpu: could not allocate 0x%lx bytes of reserved memory for the preboot "
      "handoff placeholders; NTAS0023 withheld\n",
      Allocation
      ));
    return FALSE;
  }

  ZeroMem (Block, (UINTN)Allocation);
  Base = (UINT64)(UINTN)Block;

  //
  // Verified, not assumed, and fail-closed rather than ASSERT-ed: the driver
  // rejects any of resources 2-7 that is not 16 KiB aligned (ERR_ALIGN), and
  // this is the one property of the returned base that the caller depends on.
  // The core's own contract makes it 64 KiB aligned; if a future core, a heap
  // guard or a 4 KiB-granularity build ever weakens that, NTAS0023 is withheld
  // instead of a misaligned _CRS being published.
  //
  // It must never ASSERT here. AcpiPlatformDxe promises the boot is unaffected
  // by a GPU failure, and an ASSERT in a DEBUG build is a CpuDeadLoop() that
  // breaks exactly that promise -- which is what actually happened.
  //
  // NOTHING IS FREED ON THE FAILURE PATHS BELOW, DELIBERATELY.
  // MdePkg's FreePages() is ASSERT_EFI_ERROR (gBS->FreePages (...)) with no
  // way to inspect the status -- the same shape as the wrapper that deadlooped
  // here -- and the misalignment branch would be handing it exactly the
  // unaligned reserved address that Page.c:1938 refuses. Stranding one
  // 192 KiB EfiReservedMemoryType block on a should-never-happen path costs
  // Windows 192 KiB; asserting costs the boot.
  //
  if ((Base & (NTASI_GPU_PAGE_SIZE - 1)) != 0) {
    DEBUG ((
      DEBUG_ERROR,
      "AppleAgxGpu: reserved placeholder block 0x%lx is not %u-byte aligned; NTAS0023 withheld "
      "(block left reserved rather than freed; see the comment above)\n",
      Base,
      (UINT32)NTASI_GPU_PAGE_SIZE
      ));
    return FALSE;
  }

  //
  // Paranoia, not ceremony: the 2026-07-30 incident was a GPU region landing on
  // Mu's live stack. The allocator cannot return the stack, but this is the one
  // invariant whose violation is unrecoverable, so it is checked rather than
  // assumed -- the same reason NtasiGpuCarveoutIsSafe() checks it for the ADT
  // path.
  //
  // Checked over the WHOLE allocation, not just the published prefix: the
  // rounding tail is firmware-owned memory too.
  //
  if (NtasiRangeContainsPoint (Base, Allocation, CurrentStackPointer)) {
    DEBUG ((
      DEBUG_ERROR,
      "AppleAgxGpu: placeholder block 0x%lx/+0x%lx contains the live stack pointer 0x%lx; "
      "NTAS0023 withheld\n",
      Base,
      Allocation,
      CurrentStackPointer
      ));
    return FALSE;
  }

  Handoff->Resources[NTASI_GPU_RES_HWDATA_A].Base     = Base;
  Handoff->Resources[NTASI_GPU_RES_HWDATA_A].Size     = NTASI_GPU_HWDATA_A_SIZE;
  Handoff->Resources[NTASI_GPU_RES_HWDATA_A].Resolved = TRUE;

  Handoff->Resources[NTASI_GPU_RES_HWDATA_B].Base     = Base + NTASI_GPU_HWDATA_A_SIZE;
  Handoff->Resources[NTASI_GPU_RES_HWDATA_B].Size     = NTASI_GPU_HWDATA_B_SIZE;
  Handoff->Resources[NTASI_GPU_RES_HWDATA_B].Resolved = TRUE;

  Handoff->Resources[NTASI_GPU_RES_GLOBALS].Base =
    Base + NTASI_GPU_HWDATA_A_SIZE + NTASI_GPU_HWDATA_B_SIZE;
  Handoff->Resources[NTASI_GPU_RES_GLOBALS].Size     = Handoff->GlobalsSize;
  Handoff->Resources[NTASI_GPU_RES_GLOBALS].Resolved = TRUE;

  Handoff->PlaceholdersAllocated = TRUE;

  DEBUG ((
    DEBUG_WARN,
    "AppleAgxGpu: preboot handoff is ABSENT from the live ADT; published hw_data_a/hw_data_b/"
    "globals are firmware-owned EfiReservedMemoryType placeholders at 0x%lx/+0x%lx (0x%lx bytes "
    "reserved, rounded to the 64 KiB reserved-memory granularity), zero-filled. "
    "They are NOT calibration data: AppleAgxGpu's blob validator will reject them and stop, "
    "which is the intended, non-destructive outcome. _DSD says so via "
    "ntasp,preboot-handoff-present = 0.\n",
    Base,
    Total,
    Allocation
    ));

  return TRUE;
}

/**
  Publish NTAS0023 (AppleAgxGpu) as a runtime-generated SSDT.

  Generated with AmlLib at DXE rather than compiled from a static .asl, for the
  same reason ANS0 and DRT0 are: a static .aml lands in the firmware volume of
  EVERY build, so a default-off feature could not be default-off on disk. It
  is also what lets the addresses come from this boot's own ADT instead of from
  a constant captured on some other boot -- which is the bug that deleted
  GPU.asl.

  Fails closed everywhere: any missing resource, any failed check, or any AmlLib
  error abandons the whole device. A short or reordered _CRS is worse than no
  device at all, because the driver matches resources positionally.
**/
STATIC
EFI_STATUS
NtasiInstallGpuTable (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable,
  IN NTASI_GPU_HANDOFF        *Handoff
  )
{
  EFI_STATUS                   Status;
  EFI_STATUS                   DeleteStatus;
  AML_ROOT_NODE_HANDLE         RootNode;
  AML_OBJECT_NODE_HANDLE       ScopeNode;
  AML_OBJECT_NODE_HANDLE       DeviceNode;
  AML_OBJECT_NODE_HANDLE       CrsNode;
  AML_OBJECT_NODE_HANDLE       DsdNode;
  AML_OBJECT_NODE_HANDLE       DsdPackageNode;
  EFI_ACPI_DESCRIPTION_HEADER  *Table;
  UINTN                        TableHandle;
  UINTN                        Index;
  UINT32                       Irq;
  UINTN                        DisplayCount;
  CONST NTASI_DISPLAY_WINDOW   *DisplayWindows;
#if NTASI_GPU_ACPI_HID == 24
  UINT64                       FramebufferBase;
  UINT64                       FramebufferLength;
#endif

  RootNode = NULL;
  Table    = NULL;
  DisplayWindows = NtasiDisplayWindowsForChip (Handoff->ChipId, &DisplayCount);

  //
  // Resources 0 and 1 are the checked constants; 2-7 are already in Handoff.
  //
  Handoff->Resources[NTASI_GPU_RES_ASC].Base     = NTASI_GPU_ASC_BASE;
  Handoff->Resources[NTASI_GPU_RES_ASC].Size     = NTASI_GPU_ASC_SIZE;
  Handoff->Resources[NTASI_GPU_RES_ASC].Resolved = TRUE;
  Handoff->Resources[NTASI_GPU_RES_SGX].Base     = NTASI_GPU_SGX_BASE;
  Handoff->Resources[NTASI_GPU_RES_SGX].Size     = NTASI_GPU_SGX_SIZE;
  Handoff->Resources[NTASI_GPU_RES_SGX].Resolved = TRUE;

  //
  // Every one of the eight, or none. The driver's contract is a fixed count in
  // a fixed order; a gap cannot be expressed and must not be improvised.
  //
  for (Index = 0; Index < NTASI_GPU_RES_COUNT; Index++) {
    if (!Handoff->Resources[Index].Resolved) {
      DEBUG ((
        DEBUG_ERROR,
        "AppleAgxGpu: _CRS resource %u is unresolved; NTAS0023 withheld (the contract is "
        "exactly %u resources in a fixed order and a short list cannot be published)\n",
        (UINT32)Index,
        (UINT32)NTASI_GPU_RES_COUNT
        ));
      return EFI_NOT_FOUND;
    }
  }

#if NTASI_GPU_ACPI_HID == 24
  /* The full WDDM adapter is the sole owner of AGX and the internal panel.
   * Append the exact DCP windows and live boot framebuffer to its _CRS; do
   * not publish a second NTAS0070 hardware consumer. */
  if (!Handoff->BackingPoolPresent) {
    DEBUG ((DEBUG_ERROR, "AppleAgxWddm: authenticated AGBP HOB absent; NTAS0024 withheld\n"));
    return EFI_NOT_FOUND;
  }
  Status = NtasiResolveBootFramebuffer (
             NULL, &FramebufferBase, &FramebufferLength);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "AppleAgxWddm: live framebuffer invalid; unified NTAS0024 withheld: %r\n", Status));
    return Status;
  }
  for (Index = 0; Index < DisplayCount; Index++) {
    UINTN  GpuIndex;

    for (GpuIndex = 0; GpuIndex < NTASI_GPU_RES_COUNT; GpuIndex++) {
      if (NtasiRangesOverlap (
            DisplayWindows[Index].Base,
            DisplayWindows[Index].Length,
            Handoff->Resources[GpuIndex].Base,
            Handoff->Resources[GpuIndex].Size)) {
        DEBUG ((DEBUG_ERROR, "AppleAgxWddm: DCP window %u overlaps GPU resource %u; NTAS0024 withheld\n", (UINT32)Index, (UINT32)GpuIndex));
        return EFI_INVALID_PARAMETER;
      }
    }
  }
  for (Index = 0; Index < NTASI_GPU_RES_COUNT; Index++) {
    if (NtasiRangesOverlap (
          FramebufferBase, FramebufferLength,
          Handoff->Resources[Index].Base,
          Handoff->Resources[Index].Size)) {
      DEBUG ((DEBUG_ERROR, "AppleAgxWddm: boot framebuffer overlaps GPU resource %u; NTAS0024 withheld\n", (UINT32)Index));
      return EFI_INVALID_PARAMETER;
    }
    if (NtasiRangesOverlap (
          Handoff->BackingPool.ReservationBase,
          Handoff->BackingPool.ReservationSize,
          Handoff->Resources[Index].Base,
          Handoff->Resources[Index].Size)) {
      DEBUG ((DEBUG_ERROR, "AppleAgxWddm: AGBP overlaps GPU resource %u; NTAS0024 withheld\n", (UINT32)Index));
      return EFI_INVALID_PARAMETER;
    }
  }
  for (Index = 0; Index < DisplayCount; Index++) {
    if (NtasiRangesOverlap (
          Handoff->BackingPool.ReservationBase,
          Handoff->BackingPool.ReservationSize,
          DisplayWindows[Index].Base,
          DisplayWindows[Index].Length)) {
      DEBUG ((DEBUG_ERROR, "AppleAgxWddm: AGBP overlaps DCP window %u; NTAS0024 withheld\n", (UINT32)Index));
      return EFI_INVALID_PARAMETER;
    }
  }
  if (NtasiRangesOverlap (
        Handoff->BackingPool.ReservationBase,
        Handoff->BackingPool.ReservationSize,
        FramebufferBase,
        FramebufferLength)) {
    DEBUG ((DEBUG_ERROR, "AppleAgxWddm: AGBP overlaps boot framebuffer; NTAS0024 withheld\n"));
    return EFI_INVALID_PARAMETER;
  }
#endif

  //
  // Last line of defence, and deliberately independent of how each resource got
  // here: no two published resources may overlap. The driver checks this too
  // (ERR_OVERLAP), but a firmware that publishes an overlapping _CRS has
  // already handed the arbiter a conflict, so it is caught here first.
  //
  for (Index = 0; Index < NTASI_GPU_RES_COUNT; Index++) {
    UINTN  Other;

    for (Other = Index + 1; Other < NTASI_GPU_RES_COUNT; Other++) {
      if (NtasiRangesOverlap (
            Handoff->Resources[Index].Base,
            Handoff->Resources[Index].Size,
            Handoff->Resources[Other].Base,
            Handoff->Resources[Other].Size
            ))
      {
        DEBUG ((
          DEBUG_ERROR,
          "AppleAgxGpu: _CRS resources %u (0x%lx/+0x%lx) and %u (0x%lx/+0x%lx) overlap; "
          "NTAS0023 withheld\n",
          (UINT32)Index,
          Handoff->Resources[Index].Base,
          Handoff->Resources[Index].Size,
          (UINT32)Other,
          Handoff->Resources[Other].Base,
          Handoff->Resources[Other].Size
          ));
        return EFI_INVALID_PARAMETER;
      }
    }
  }

  DEBUG ((DEBUG_INFO, "AppleAgxGpu: stage \"build-ssdt\"\n"));

  Status = AmlCodeGenDefinitionBlock ("SSDT", "Apple", "J414GPU", 1, &RootNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenScope ("\\_SB_", RootNode, &ScopeNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenDevice ("GPU0", ScopeNode, &DeviceNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenNameString ("_HID", NTASI_GPU_ACPI_HID_STRING, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenNameInteger ("_UID", 0, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  //
  // _CCA = 1: AGX DMA is coherent with the CPU caches, which is what lets the
  // driver map its ring and BO memory cached.
  //
  Status = AmlCodeGenNameInteger ("_CCA", 1, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenNameInteger ("_STA", 0x0F, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenNameResourceTemplate ("_CRS", DeviceNode, &CrsNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  //
  // The eight windows in index order, then the interrupt LAST -- the same shape
  // the media generator emits and the same shape the deleted GPU.asl had.
  //
  for (Index = 0; Index < NTASI_GPU_RES_COUNT; Index++) {
    Status = AppleAnsAddMemoryResource (
               CrsNode,
               Handoff->Resources[Index].Base,
               Handoff->Resources[Index].Size
               );
    if (EFI_ERROR (Status)) {
      DEBUG ((
        DEBUG_ERROR,
        "AppleAgxGpu: _CRS resource %u (0x%lx/+0x%lx) refused: %r; NTAS0023 withheld\n",
        (UINT32)Index,
        Handoff->Resources[Index].Base,
        Handoff->Resources[Index].Size,
        Status
        ));
      goto Exit;
    }
  }

#if NTASI_GPU_ACPI_HID == 24
  for (Index = 0; Index < DisplayCount; Index++) {
    Status = AppleAnsAddMemoryResource (
               CrsNode,
               DisplayWindows[Index].Base,
               DisplayWindows[Index].Length
               );
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "AppleAgxWddm: DCP _CRS resource %u refused: %r; NTAS0024 withheld\n", (UINT32)Index, Status));
      goto Exit;
    }
  }
  // The framebuffer retains descriptor 14 in the unified KMD contract. The
  // authenticated hidden backing pool is appended as descriptor 15, then the
  // sole AGX mailbox interrupt follows all memory descriptors.
  Status = AppleAnsAddMemoryResource (
             CrsNode, FramebufferBase, FramebufferLength);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "AppleAgxWddm: framebuffer _CRS resource refused: %r; NTAS0024 withheld\n", Status));
    goto Exit;
  }
  // Resource 15: hidden, cacheable native-16K backing pool. The first 15
  // memory descriptors retain their established ABI positions.
  Status = NtasiAddCacheableMemoryResource (
             CrsNode,
             Handoff->BackingPool.ReservationBase,
             Handoff->BackingPool.ReservationSize
             );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "AppleAgxWddm: AGBP _CRS resource refused: %r; NTAS0024 withheld\n", Status));
    goto Exit;
  }
#endif

  //
  // One level-triggered, active-high, exclusive vector: the AGX ASC mailbox
  // "recv not empty" doorbell. Published as GSIV 46; the CSRT ALI2 tail
  // translates it to physical AIC line 1146. AIC lines are level/active-high,
  // and the ASC v4 mailbox has no ack register, so the driver drains it.
  //
  Irq    = NTASI_GPU_PUBLISHED_GSIV;
  Status = AmlCodeGenRdInterrupt (
             TRUE,                              // ResourceConsumer
             FALSE,                             // EdgeTriggered -> Level
             FALSE,                             // ActiveLow -> ActiveHigh
             FALSE,                             // Shared -> Exclusive
             &Irq,
             1,
             CrsNode,
             NULL
             );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "AppleAgxGpu: interrupt descriptor refused: %r; NTAS0023 withheld\n", Status));
    goto Exit;
  }

#if NTASI_GPU_ACPI_HID == 24 && NTASI_ENABLE_DISPLAY_INTERRUPTS
  {
    //
    // The unified node also owns DCP, so it must carry DCP's vectors: 911 is
    // the DART fault shared by dcp_dart/disp0_dart, and 932/933/934/935 are
    // the ASC mailbox quad (send-empty, send-not-empty, recv-empty,
    // recv-not-empty). The D589 swap-complete callback -- this platform's ONLY
    // present-completion signal, and therefore the only route out of the
    // per-present CPU copy -- arrives on 935.
    //
    // Appended AFTER the AGX doorbell on purpose: the miniport takes the first
    // interrupt descriptor as its own and hands the remainder to the display
    // resource validator, which accepts this exact five-vector set all-or-none.
    //
    // Off by default for the reason DISP.asl documents: publishing a resource
    // is a promise PnP must keep, so a line that cannot be routed costs the
    // whole device rather than just the completion path.
    //
    UINT32  DisplayInterruptsDefault[] = { 911, 932, 933, 934, 935 };
    UINT32  DisplayInterruptsT6000[]   = { 845 };
    UINT32  *DisplayInterrupts         = (NtasiGpuChipId () == 0x6000U) ? DisplayInterruptsT6000 : DisplayInterruptsDefault;
    UINTN   DisplayIrqCount            = (NtasiGpuChipId () == 0x6000U) ? ARRAY_SIZE (DisplayInterruptsT6000) : ARRAY_SIZE (DisplayInterruptsDefault);
    UINTN   IrqIndex;

    for (IrqIndex = 0; IrqIndex < DisplayIrqCount; IrqIndex++) {
      Status = AmlCodeGenRdInterrupt (
                 TRUE,                              // ResourceConsumer
                 FALSE,                             // EdgeTriggered -> Level
                 FALSE,                             // ActiveLow -> ActiveHigh
                 FALSE,                             // Shared -> Exclusive
                 &DisplayInterrupts[IrqIndex],
                 1,
                 CrsNode,
                 NULL
                 );
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "AppleAgxWddm: DCP interrupt descriptors refused: %r; NTAS0024 withheld\n", Status));
        goto Exit;
      }
    }
  }
#endif

  //
  // _DSD carries data, never a resource claim, so nothing below is visible to
  // the OS resource arbiter. This is the same lesson as NTAS2003-vs-KBL0: a
  // base address the driver merely needs to READ belongs here, not in _CRS.
  //
  Status = AmlCodeGenNamePackage ("_DSD", DeviceNode, &DsdNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlAddDeviceDataDescriptorPackage (
             &gAppleAnsDsdPropertiesGuid,
             DsdNode,
             &DsdPackageNode
             );
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  {
    //
    // Integer-valued only: this AmlLib has AmlAddNameIntegerPackage() but no
    // string equivalent, so the deleted GPU.asl's string properties
    // ("ntasp,gpu-variant" = "G14X", "ntasp,preboot-owner" = "m1n1") are
    // omitted. The driver reads none of them.
    //
    // The payload sizes and CRC32s that GPU.asl carried are omitted for a
    // different and deliberate reason: they described calibration blobs
    // captured on another boot. Publishing them next to placeholder memory
    // would assert a checksum for data that does not exist.
    //
    UINT64  GpuChipId;
    UINT64  GpuGeneration;
    UINT64  GpuMaxFrequencyKhz;
    UINT64  GpuMailboxAic;
    struct {
      CONST CHAR8    *Name;
      UINT64         Value;
    } Properties[] = {
      { "ntasp,gpu-chip-id",              0 },
      { "ntasp,gpu-generation",           0 },
      { "ntasp,gpu-firmware-compat-major", 13 },
      { "ntasp,gpu-firmware-compat-minor", 5  },
      { "ntasp,gpu-max-frequency-khz",    0 },
      { "ntasp,gpu-mailbox-aic-line",     0 },
      { "ntasp,gpu-mailbox-gsiv",         NTASI_GPU_PUBLISHED_GSIV },
      { "ntasp,gpu-pmgr-gpx-offset",      0x0     },
      { "ntasp,gpu-pmgr-afr-offset",      0x100   },
      { "ntasp,gpu-pmgr-gfx-offset",      0x108   },
      { "ntasp,gpu-pmgr-afr-min-state",   4       },
      { "ntasp,gpu-pmgr-gpx-always-on",   1       },
    };

    GpuChipId = (Handoff->ChipId != 0) ? Handoff->ChipId : NtasiGpuChipId ();
    GpuGeneration = ((GpuChipId == 0x6000U) || (GpuChipId == 0x6001U) ||
                     (GpuChipId == 0x6002U)) ? 13 : 14;
    GpuMaxFrequencyKhz = NtasiGpuMaxFrequencyKhz ((UINT32)GpuChipId);
    GpuMailboxAic = NtasiGpuMailboxAic ((UINT32)GpuChipId);

    Properties[0].Value = GpuChipId;
    Properties[1].Value = GpuGeneration;
    Properties[4].Value = GpuMaxFrequencyKhz;
    Properties[5].Value = GpuMailboxAic;

    for (Index = 0; Index < ARRAY_SIZE (Properties); Index++) {
      Status = AmlAddNameIntegerPackage (
                 Properties[Index].Name,
                 Properties[Index].Value,
                 DsdPackageNode
                 );
      if (EFI_ERROR (Status)) {
        goto Exit;
      }
    }
  }

  //
  // THE property that makes this publication honest. 1 means hw_data_a/
  // hw_data_b/globals are real m1n1 calibration data resolved from the live
  // ADT; 0 means they are firmware-owned zeroed placeholders and the driver
  // must not treat their contents as calibration.
  //
  Status = AmlAddNameIntegerPackage (
             "ntasp,preboot-handoff-present",
             Handoff->PrebootHandoffPresent ? 1 : 0,
             DsdPackageNode
             );
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlAddNameIntegerPackage (
             "ntasp,preboot-handoff-required",
             1,
             DsdPackageNode
             );
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlSerializeDefinitionBlock (RootNode, &Table);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  TableHandle = 0;
  Status      = AcpiTable->InstallAcpiTable (AcpiTable, Table, Table->Length, &TableHandle);
  if (!EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_WARN,
      "AppleAgxGpu: %a PUBLISHED, %u memory resources + 1 interrupt (GSIV %u -> AIC %u). "
      "uat_ttbs=0x%lx/+0x%lx uat_pagetables=0x%lx/+0x%lx uat_handoff=0x%lx/+0x%lx (live ADT); "
      "hw_data_a=0x%lx hw_data_b=0x%lx globals=0x%lx (%a). preboot-handoff-present=%u\n",
      NTASI_GPU_ACPI_HID_STRING,
#if NTASI_GPU_ACPI_HID == 24
      (UINT32)(NTASI_GPU_RES_COUNT + DisplayCount + 2),
#else
      (UINT32)NTASI_GPU_RES_COUNT,
#endif
      (UINT32)NTASI_GPU_PUBLISHED_GSIV,
      (UINT32)NtasiGpuMailboxAic (Handoff->ChipId),
      Handoff->Resources[NTASI_GPU_RES_TTBS].Base,
      Handoff->Resources[NTASI_GPU_RES_TTBS].Size,
      Handoff->Resources[NTASI_GPU_RES_PAGETABLES].Base,
      Handoff->Resources[NTASI_GPU_RES_PAGETABLES].Size,
      Handoff->Resources[NTASI_GPU_RES_HANDOFF].Base,
      Handoff->Resources[NTASI_GPU_RES_HANDOFF].Size,
      Handoff->Resources[NTASI_GPU_RES_HWDATA_A].Base,
      Handoff->Resources[NTASI_GPU_RES_HWDATA_B].Base,
      Handoff->Resources[NTASI_GPU_RES_GLOBALS].Base,
      Handoff->PlaceholdersAllocated ? "firmware-owned placeholders" : "live ADT",
      (UINT32)(Handoff->PrebootHandoffPresent ? 1 : 0)
      ));
  }

Exit:
  if (Table != NULL) {
    FreePool (Table);
  }

  if (RootNode != NULL) {
    DeleteStatus = AmlDeleteTree (RootNode);
    if (!EFI_ERROR (Status) && EFI_ERROR (DeleteStatus)) {
      Status = DeleteStatus;
    }
  }

  return Status;
}

/**
  Resolve, reserve, back and publish the GPU. Non-fatal throughout.
**/
STATIC
VOID
NtasiPublishGpu (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable,
  IN NTASI_GPU_HANDOFF        *Handoff
  )
{
  EFI_STATUS  Status;

  if (!NtasiGpuMmioWindowsAgreeWithAdt ()) {
    return;
  }

  //
  // The three UAT carveouts are the ones that MUST come from the live ADT.
  // They are real silicon addresses that legitimately live above boot_args'
  // mem_size ceiling, and there is no honest way to invent them.
  //
  if (!Handoff->Resources[NTASI_GPU_RES_TTBS].Resolved ||
      !Handoff->Resources[NTASI_GPU_RES_PAGETABLES].Resolved ||
      !Handoff->Resources[NTASI_GPU_RES_HANDOFF].Resolved)
  {
    DEBUG ((
      DEBUG_ERROR,
      "AppleAgxGpu: one or more UAT carveouts did not resolve from the live ADT or failed a "
      "safety check; NTAS0023 withheld. GPU unavailable; boot unaffected.\n"
      ));
    return;
  }

  if (!Handoff->PrebootHandoffPresent) {
    if (!NtasiGpuAllocatePlaceholderHandoff (Handoff, NtasiCurrentStackPointer ())) {
      return;
    }
  }

  Status = NtasiInstallGpuTable (AcpiTable, Handoff);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "AppleAgxGpu: NTAS0023 SSDT installation failed: %r\n", Status));
  }
}

#endif // NTASI_ENABLE_GPU_ACPI_PUBLICATION

VOID
NtasiPublishGpuIfEnabled (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  )
{
  NTASI_GPU_HANDOFF  GpuHandoff;

  NtasiResolveAndReserveGpuCarveouts (&GpuHandoff);
#if NTASI_ENABLE_GPU_ACPI_PUBLICATION
  NtasiPublishGpu (AcpiTable, &GpuHandoff);
#else
  (VOID)AcpiTable;
#endif
}
#endif // NTASI_GPU_RESOURCE_PROFILE
