/** @file
  Dynamic Wireless DART (DRT0), Media (MCA0/AOPA/ISP0), and Battery (BAT0) ACPI Publishers.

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
#include <Library/DebugLib.h>
#include <Library/HobLib.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include <IndustryStandard/Acpi.h>
#include <IndustryStandard/Acpi63.h>
#include <IndustryStandard/WirelessHandoff.h>

#include "AcpiPlatformInternal.h"

#if NTASI_ENABLE_WIRELESS_DART_HANDOFF
STATIC CONST EFI_GUID  mNtasiWirelessDartReservationHobGuid =
  NTASI_WIRELESS_DART_RESERVATION_HOB_GUID;
#endif

#if NTASI_ENABLE_WIRELESS_DART_HANDOFF
#define NTASI_WIRELESS_DART_APERTURE_BASE \
  ((FixedPcdGet32 (PcdAppleSocIdentifier) == 0x6000U) ? 0x581008000ULL : 0x594000000ULL)
#define NTASI_WIRELESS_DART_APERTURE_SIZE  0x4000ULL

/**
  Publish DRT0 (the wireless SID-1 DART page-table handoff) to Windows.

  Generated dynamically instead of the static WDRT.asl this table used to
  be: the reservation base/size are derived by MemoryInitPeiLib.c's
  NtasiDeriveWirelessReservation() at boot from live boot_args, not known
  at build time, so a compiled-in QWordMemory resource baking a build-time
  constant is no longer possible (nor desirable -- see that function's own
  comment on why a hardcoded reservation address is exactly what produced
  the GPU PEI crash earlier tonight).

  PcdAppleWirelessDartPageTableBase/Size read back whatever PEI derived
  and authenticated against m1n1's own ABI v2 descriptor. Zero means
  wireless was withheld this boot (PEI already logged why -- derivation
  failed, or the descriptor at the derived address did not validate) and
  DRT0 is not published at all: AppleDart/AppleBcmWifi then simply find no
  SID-1 handoff to adopt, the same as a build with
  NTASI_ENABLE_WIRELESS_DART_HANDOFF off. This mirrors
  AcpiPlatformInstallAppleAnsTable()'s own "no ADT node -> EFI_NOT_FOUND,
  not fatal" contract.

  Stage-tagged breadcrumbs match the same pattern the ANS/GPU fixes
  established tonight; DXE has a console and (via CpuDxe, apriori-
  dispatched before this driver runs) working exception vectors, so a bug
  here is diagnosable rather than a silent hang.
**/
EFI_STATUS
NtasiInstallWirelessDartTable (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  )
{
  EFI_STATUS                   Status;
  EFI_STATUS                   DeleteStatus;
  AML_ROOT_NODE_HANDLE         RootNode;
  AML_OBJECT_NODE_HANDLE       ScopeNode;
  AML_OBJECT_NODE_HANDLE       DeviceNode;
  // No CrsNode: DRT0 deliberately publishes no _CRS at all. See the comment
  // at the DRTB/DRTL/RSVB/RSVS methods below.
  EFI_ACPI_DESCRIPTION_HEADER  *Table;
  UINTN                        TableHandle;
  UINT64                       ReservationBase;
  UINT32                       ReservationSize;

  RootNode = NULL;
  Table    = NULL;

  //
  // FIXED 2026-07-30. This used to read
  // PcdAppleWirelessDartPageTableBase/Size, which are
  // [PcdsPatchableInModule] -- a PER-MODULE copy. MemoryInitPeiLib's
  // PatchPcdSet64/32 writes the copy linked into PrePi; this driver's
  // PcdGet64/32 read their own never-patched copies, which are always the DEC
  // default of zero. DRT0 was therefore withheld on EVERY boot regardless of
  // what PEI derived and authenticated, and the log line said "no reservation
  // published by PEI this boot" -- the exact opposite of the truth. Wireless
  // could not work, and the evidence pointed at the wrong phase.
  //
  // PEI now hands the authenticated reservation over in a GUID HOB, the same
  // mechanism it already uses for the appended ramdisk. DXE then
  // re-authenticates the descriptor itself, using the one shared copy of the
  // validator in <IndustryStandard/WirelessHandoff.h>, against the exact
  // guest_top PEI used. That is deliberately not a formality: it proves the
  // reservation survived all of PEI and DXE dispatch byte-intact, and
  // publishing a DART page-table base to Windows on the strength of a HOB
  // alone would mean trusting a structure nothing re-checked.
  //
  // Fail-closed throughout: no HOB, a malformed HOB, or a descriptor that
  // fails re-authentication all withhold DRT0 loudly. A zero is never
  // published.
  //
  DEBUG ((DEBUG_INFO, "WirelessDART ACPI: stage \"read-reservation-hob\"\n"));
  {
    CONST NTASI_WIRELESS_DART_RESERVATION_HOB  *Reservation;
    VOID                                       *GuidHob;

    GuidHob = GetFirstGuidHob (&mNtasiWirelessDartReservationHobGuid);
    if (GuidHob == NULL) {
      DEBUG ((
        DEBUG_ERROR,
        "WirelessDART ACPI: PEI published no reservation HOB this boot; DRT0 withheld. "
        "PEI logs the reason (derivation declined, or the ABI v2 descriptor at the derived "
        "address failed authentication) -- look for \"MemoryInitPeiLib: wireless:\".\n"
        ));
      return EFI_NOT_FOUND;
    }

    Reservation = GET_GUID_HOB_DATA (GuidHob);
    if ((GET_GUID_HOB_DATA_SIZE (GuidHob) < sizeof (*Reservation)) ||
        (Reservation->Signature != NTASI_WIRELESS_DART_RESERVATION_HOB_SIGNATURE) ||
        (Reservation->Version != NTASI_WIRELESS_DART_RESERVATION_HOB_VERSION) ||
        (Reservation->StructureSize != sizeof (*Reservation)))
    {
      DEBUG ((
        DEBUG_ERROR,
        "WirelessDART ACPI: reservation HOB is malformed (size=%u sig=0x%x ver=%u struct=%u); DRT0 withheld\n",
        (UINT32)GET_GUID_HOB_DATA_SIZE (GuidHob),
        Reservation->Signature,
        (UINT32)Reservation->Version,
        (UINT32)Reservation->StructureSize
        ));
      return EFI_NOT_FOUND;
    }

    if ((Reservation->ReservationBase == 0) ||
        (Reservation->ReservationSize == 0) ||
        (Reservation->ReservationSize > MAX_UINT32))
    {
      DEBUG ((
        DEBUG_ERROR,
        "WirelessDART ACPI: reservation HOB carries an unusable 0x%lx/+0x%lx; DRT0 withheld\n",
        Reservation->ReservationBase,
        Reservation->ReservationSize
        ));
      return EFI_NOT_FOUND;
    }

    DEBUG ((DEBUG_INFO, "WirelessDART ACPI: stage \"reauthenticate-descriptor\"\n"));
    if (!NtasiValidateWirelessHandoffV2 (
           Reservation->ReservationBase,
           (UINT32)Reservation->ReservationSize,
           Reservation->GuestMemoryTop
           ))
    {
      DEBUG ((
        DEBUG_ERROR,
        "WirelessDART ACPI: ABI v2 descriptor at 0x%lx/+0x%lx no longer authenticates in DXE "
        "(PEI accepted it, so something modified the reservation after PEI reserved it); DRT0 withheld\n",
        Reservation->ReservationBase,
        Reservation->ReservationSize
        ));
      return EFI_NOT_FOUND;
    }

    ReservationBase = Reservation->ReservationBase;
    ReservationSize = (UINT32)Reservation->ReservationSize;
    DEBUG ((
      DEBUG_INFO,
      "WirelessDART ACPI: reservation 0x%lx/+0x%x re-authenticated in DXE (guest_top 0x%lx)\n",
      ReservationBase,
      ReservationSize,
      Reservation->GuestMemoryTop
      ));
  }

  DEBUG ((DEBUG_INFO, "WirelessDART ACPI: stage \"build-ssdt\" reservation=0x%lx/+0x%x\n", ReservationBase, ReservationSize));

  Status = AmlCodeGenDefinitionBlock ("SSDT", "NTASP ", "J414WDRT", 1, &RootNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenScope ("\\_SB_", RootNode, &ScopeNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenDevice ("DRT0", ScopeNode, &DeviceNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenNameString ("_HID", "NTAS0011", DeviceNode, NULL);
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

  //
  // NO _CRS -- deliberate.
  //
  // DRT0 used to publish two QWordMemory consumer resources: the DART
  // aperture at 0x594000000 and the derived top-of-DRAM reservation (e.g.
  // 0x103FFFF0000 on the measured boot).  The measured result was
  // CM_PROB_NORMAL_CONFLICT (Code 12) on ACPI\NTAS0011 with no resources
  // assigned, which also starves the three PCIe endpoints of their DART
  // provider.
  //
  // THE RESERVATION IS THE ONE THAT CANNOT BE ARBITRATED, AND IT IS NOT A
  // MATTER OF BEING "HIGH".  PEI publishes that exact range as an
  // EFI_RESOURCE_SYSTEM_MEMORY resource HOB *and* an EfiReservedMemoryType
  // allocation HOB (MemoryInitPeiLib; the measured UEFI memory map shows
  // "[0x103FFFF0000, 0x10400000000) 16 pages Reserved").  Windows' root
  // memory arbiter builds its assignable range list by subtracting the
  // firmware-reported system-memory ranges, so a device asking for that range
  // is asking to own loader-owned reserved DRAM and is refused.  A refused
  // descriptor fails the whole devnode -- there is no partial grant, and no
  // fallback -- so this can only ever be data, never a resource.
  //
  // CORRECTION, 2026-07-30.  An earlier version of this comment also claimed
  // that "the only high consumer resource ever tested on this machine (native
  // XHC1 at 0xB02280000) was refused outright".  That claim is FALSE and is
  // the same falsified premise commit 848b3b5 used for the PCIe producer
  // windows, reverted in 1ea4a93: the only CM_PROB_NORMAL_CONFLICT ever
  // measured on ACPI\PNP0D15\1 was cleared by removing its *Interrupt*
  // descriptor (GSIV 1274, inside the 1024..4095 range the ARM64 interrupt
  // arbiter refuses), with the memory descriptor left in place.  No memory
  // descriptor has ever been refused on this machine, at any address.
  //
  // So the DART register aperture at 0x594000000 IS arbitrable in principle:
  // it is genuine MMIO outside DRAM, it does not overlap PCI0's producer
  // windows (0x5A0000000..0x5BFFFFFFF prefetchable and
  // 0x5C0000000..0x5FFFFFFFF non-prefetchable), and nothing else in these
  // tables claims it.  It is nevertheless left out of _CRS for now, for one
  // reason only: AppleDart.sys must implement the method channel regardless
  // (for the reservation), so publishing the aperture as a resource adds an
  // arbiter dependency with no fallback and buys nothing.  Restoring an
  // aperture-only _CRS later is a firmware-only change -- the driver already
  // accepts one and cross-checks it against DRTB/DRTL rather than silently
  // preferring either channel.
  //
  // AppleDart.sys therefore discovers both ranges by evaluating the integer
  // methods below (IOCTL_ACPI_EVAL_METHOD to its own PDO) and maps them with
  // MmMapIoSpaceEx.  The addresses stay TRUE physical addresses, so every
  // physical-equality check of the wireless-handoff ABI v2 descriptor
  // (reservation_base, l1_physical, dart_base, TTBR adoption) is unchanged.
  // The descriptor's signature/CRC validation -- not ACPI -- remains the
  // proof of authenticity, exactly as docs/
  // apple-bcm-wireless-dart-handoff-abi-spec.md specifies; ACPI is only the
  // coarse "where to look" channel, and a method serves that role as well as
  // a _CRS entry without exposing the range to resource arbitration.
  //
  //   DRTB / DRTH  the fixed T8110 DART aperture base (silicon constant), and
  //                its bits 63:32.
  //   DRTL         the aperture length.
  //   RSVB / RSVH  this boot's derived, re-authenticated reservation base,
  //                and its bits 63:32.
  //   RSVS         the reservation size.
  //
  // WHY DRTH/RSVH EXIST.  Both bases are wider than 32 bits (0x5_94000000 and
  // 0x103_FFFF0000), and acpi.sys' reply format is not obviously 64-bit
  // clean: ACPI_METHOD_ARGUMENT's integer union member is `ULONG Argument` in
  // both the V1 and the V2 layouts, and the only ULONG64 fields in
  // acpiioct.h are *input* arguments of the _EX variants.  The reply does
  // carry an explicit DataLength, so an 8-byte integer is representable, but
  // whether this ACPI build ever emits one cannot be established without
  // booting -- and guessing wrong costs a boot and produces a driver that
  // maps a wrong physical address.  Each high half always fits in 32 bits and
  // therefore survives any truncation; AppleDart.sys recombines the pair and
  // logs whether the primary method was already intact or had to be repaired.
  // This is belt-and-braces on purpose: if the ACPI build turns out to be
  // 64-bit clean, DRTH/RSVH are simply redundant cross-checks.
  //
  Status = AmlCodeGenMethodRetInteger ("DRTB", NTASI_WIRELESS_DART_APERTURE_BASE, 0, FALSE, 0, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenMethodRetInteger ("DRTH", NTASI_WIRELESS_DART_APERTURE_BASE >> 32, 0, FALSE, 0, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenMethodRetInteger ("DRTL", NTASI_WIRELESS_DART_APERTURE_SIZE, 0, FALSE, 0, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenMethodRetInteger ("RSVB", ReservationBase, 0, FALSE, 0, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenMethodRetInteger ("RSVH", ReservationBase >> 32, 0, FALSE, 0, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenMethodRetInteger ("RSVS", ReservationSize, 0, FALSE, 0, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenNameInteger ("_STA", 0x0F, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  DEBUG ((DEBUG_INFO, "WirelessDART ACPI: stage \"serialize-and-install\"\n"));
  Status = AmlSerializeDefinitionBlock (RootNode, &Table);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  TableHandle = 0;
  Status      = AcpiTable->InstallAcpiTable (
                              AcpiTable,
                              Table,
                              Table->Length,
                              &TableHandle
                              );
  if (!EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_INFO,
      "WirelessDART ACPI: DRT0 published, dart-aperture=0x%lx/+0x%lx reservation=0x%lx/+0x%x "
      "(methods DRTB/DRTH=0x%x DRTL RSVB/RSVH=0x%x RSVS, no _CRS)\n",
      NTASI_WIRELESS_DART_APERTURE_BASE,
      NTASI_WIRELESS_DART_APERTURE_SIZE,
      ReservationBase,
      ReservationSize,
      (UINT32)(NTASI_WIRELESS_DART_APERTURE_BASE >> 32),
      (UINT32)(ReservationBase >> 32)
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
#endif // NTASI_ENABLE_WIRELESS_DART_HANDOFF

#if NTASI_ENABLE_MCA_PUBLICATION || NTASI_ENABLE_AOP_PUBLICATION || NTASI_ENABLE_ISP_PUBLICATION
//
// ===========================================================================
// J414s MEDIA DEVICES -- MCA0 (NTAS0080), AOPA (NTAS0081), ISP0 (NTAS0090)
// ===========================================================================
//
// Publishes the three ACPI devices the J414s media drivers bind to: the MCA
// I2S/TDM audio complex (speakers and headset jack), the AOP coprocessor
// (whose driver enumerates the internal PDM microphone array and the lid-angle
// sensor as PnP children of NTAS0081 -- firmware declares ONE device, not two),
// and the FaceTime camera ISP coprocessor.
//
// GATING.  THREE INDEPENDENT FLAGS, one per device:
//
//   NTASI_ENABLE_MCA_PUBLICATION  MCA0
//   NTASI_ENABLE_AOP_PUBLICATION  AOPA
//   NTASI_ENABLE_ISP_PUBLICATION  ISP0
//
// They were one flag until this split.  One flag meant a machine that wanted
// working speakers also got a camera devnode and its eight memory windows,
// which is exactly the coupling that makes an experiment unattributable.  There
// is deliberately NO umbrella flag left: a stale one is what would silently
// re-couple them.
//
// This shared machinery -- the three types, the AmlLib emitter and the install
// loop -- compiles if ANY of the three is on.  The per-device window, interrupt
// and property tables and their mNtasiMediaDevices[] entries are each guarded
// by their own flag, so a build that selects one device carries the bytes of
// that device only.
//
// A build with none of the flags therefore compiles byte-identical firmware
// -- not merely "behaviourally identical" -- and this is why the tables are
// generated at runtime with AmlLib instead of being static ASL sources: a
// static .aml would land in the firmware volume of EVERY build, including the
// baseline that boots today.  ANS0 and DRT0 use the same technique for the same
// reason.
//
// INTERRUPTS.  Seven descriptors' worth of vectors across the three devices,
// each list appended AFTER that device's memory windows:
//
//   MCA0  40, 41, 42, 43, 45   PUBLISHED GSIVs; the real lines (1218, 1211,
//                              1213, 1221, 1231) are above the GIC carrier's
//                              1019 limit and are illegal as GSIVs, so the
//                              CSRT ALI2 tail translates them.
//   AOPA  631                  real AIC line, below 1019, identity-mapped.
//   ISP0  569                  real AIC line, below 1019, identity-mapped.
//
// Because MCA0 needs translations, a build with NTASI_ENABLE_MCA_PUBLICATION
// MUST carry the "m2-pro-media" CSRT (8 aliases, 296 bytes,
// sha256 a082eb6c95a12a29...) instead of the ordinary "m2-pro" (3 aliases, 256
// bytes, sha256 cdee0da81d9c54c1...).  CSRT.aslc selects it on that same
// NTASI_ENABLE_MCA_PUBLICATION flag, so the two cannot get out of step.
//
// AOP AND ISP TOUCH NO CSRT BYTE, which is the whole reason the three flags are
// worth separating rather than the split being cosmetic: 631 and 569 are below
// the carrier's 1019 limit, so they are published identity-mapped and need no
// alias.  A build with AOP and/or ISP on and MCA off carries the ordinary
// 3-alias table, byte-for-byte as baseline.
//
// Every non-MCA build's CSRT is byte-for-byte unchanged; the MCA table
// is a strict SUPERSET, so the boot USB controller's 37 -> 1274 alias is
// bit-identical in both.
//
// NOT 44 anywhere: AIC 44 is claimed by /arm-io/i2c0/hpmBusManager.
//
// MEASURED, and the reason these are an investment rather than a fix: of the
// three drivers only AppleIsp consumes an interrupt resource at all.
// AppleMcaAudio and AppleAopAudio contain no CmResourceTypeInterrupt handling
// and no WdfInterrupt object, so six of the seven vectors are inert for the
// shipped binaries, whose bring-up is wholly polled.  They are published so
// the streaming path's resources are already arbitrated and so a grant now is
// evidence of a grant later -- at the cost that every one of them must be
// satisfiable for its devnode to start.  See
// the J414s media GSIV allocation contract retained in this source tree.
//
// _CRS ORDER IS A CONTRACT.  All three drivers match memory descriptors
// POSITIONALLY by index and fail closed only on a SHORT list -- a REORDERED
// list is not detected.  For AppleIsp a reorder would put a DART TTBR write
// into a coprocessor control register.  The window tables below are therefore
// the whole specification; nothing may be inserted, removed or reordered
// without changing the matching NTASI_*_RES_* indices in the drivers.
//   MCA0: 9 windows.  AppleMcaMapResources() accepts exactly 8, 9 or 12 and
//         refuses anything between, because a partial capture set would
//         silently shift every later index.  Nine is the "no capture
//         resources" shape; the three capture windows (i2c2, pinctrl_nub,
//         sio_dart) are added all-three-or-none, and are withheld for first
//         light because they arm code that mutates hardware -- a CS42L84 GPIO
//         reset and a sio_dart stream programming.
//   ISP0: 8 windows.  Window 4's length is 0x4034 EXACTLY, not page-rounded:
//         that is what isp0's own `reg` index 1 publishes in the live ADT and
//         it is one byte past ps_isp_clr at offset 0x4030.
//   AOPA: 4 windows.  The AOP mailbox is deliberately NOT a fifth window -- it
//         is ASC + 0x8000, already inside window 0, and the driver derives it.
//
// NOTHING HERE CAN MAKE A SOUND.  ntasp,mca-allow-render is intentionally
// absent.  The MCA render path is gated by an ACPI opt-in AND a registry
// opt-in AND a compile-time authorisation constant that is 0; all three stay
// closed, and adding that property here would open the first of them.
//
// KNOWN RESOURCE OVERLAP, STATED RATHER THAN HIDDEN.  MCA0 window 4 is
// [0x290280000, 0x290280FFF] and ISP0 window 4 is [0x290280000, 0x290284033].
// KBL0 (NTAS0051) already claims that page exclusively (KBL.asl).  This is the
// same defect class as the NTAS2003-vs-KBL0 pmgr_east collision fixed on
// 2026-07-30 -- see "THE FOUR PMGR WORDS ARE NO LONGER _CRS RESOURCES" below
// -- and the same fix applies: publish the base as _DSD data, not as a
// resource claim.  It is NOT applied here because it is not firmware's to
// make: both drivers index _CRS positionally, so removing window 4 shifts
// every later window and breaks the contract above.  Expect
// CM_PROB_NORMAL_CONFLICT (Code 12) on one of KBL0 / MCA0 / ISP0 whenever
// NTASI_ENABLE_MCA_PUBLICATION or NTASI_ENABLE_ISP_PUBLICATION is on -- both
// devices claim that page, and KBL0 claims it in every build.  AOPA does not:
// none of its four windows touches pmgr_east, so an AOP-only build has no
// overlap at all.  With a flag off its device does not exist.
//
// The specification these tables implement is
// Platform/MacBookProEarly2023Pkg/AcpiTables/Media/{MCA,AOPA,ISP}.asl, which
// the build does not compile.  Tests/test_j414s_media_acpi_contract.py pins
// the two against each other so they cannot drift.
//
// Only the STRING-valued _DSD properties of those files are omitted: this
// AmlLib has AmlAddNameIntegerPackage() but no string equivalent.  No driver
// reads _DSD at all, so the omission is documentary rather than functional.
//

typedef struct {
  UINT64    Base;
  UINT64    Length;
} NTASI_MEDIA_WINDOW;

typedef struct {
  CONST CHAR8    *Name;
  UINT64         Value;
} NTASI_MEDIA_PROPERTY;

//
// The largest published interrupt list of any media device (MCA0's five).
// A fixed bound lets the emitter copy into a stack buffer, which is what keeps
// the tables below CONST: AmlCodeGenRdInterrupt() takes a non-const UINT32 *.
//
#define NTASI_MEDIA_MAX_INTERRUPTS  5u

typedef struct {
  CONST CHAR8                   *DeviceName;
  CONST CHAR8                   *HardwareId;
  CONST CHAR8                   *OemTableId;
  CONST NTASI_MEDIA_WINDOW      *Windows;
  UINTN                         WindowCount;
  CONST UINT32                  *Interrupts;
  UINTN                         InterruptCount;
  CONST NTASI_MEDIA_PROPERTY    *Properties;
  UINTN                         PropertyCount;
} NTASI_MEDIA_DEVICE;

//
// The window/interrupt/property tables for each media device. They name a
// machine, so they live beside the machine rather than in this file: see
// Include/Platform/NtasiMediaJ414s.h and Docs/PLATFORMS.md.
//
#if defined (SILICON_PLATFORM) && (SILICON_PLATFORM == 6030)
#include <Platform/NtasiMediaJ514s.h>
#define NTASI_MEDIA_MCA_OEM_ID  "J514MCA"
#define NTASI_MEDIA_AOP_OEM_ID  "J514AOPA"
#elif defined (SILICON_PLATFORM) && (SILICON_PLATFORM == 6000)
#include <Platform/NtasiMediaJ316s.h>
#define NTASI_MEDIA_MCA_OEM_ID  "J316MCA"
#define NTASI_MEDIA_AOP_OEM_ID  "J316AOPA"
#else
#include <Platform/NtasiMediaJ414s.h>
#define NTASI_MEDIA_MCA_OEM_ID  "J414MCA"
#define NTASI_MEDIA_AOP_OEM_ID  "J414AOPA"
#endif

STATIC CONST NTASI_MEDIA_DEVICE  mNtasiMediaDevices[] = {
 #if NTASI_ENABLE_MCA_PUBLICATION
  {
    "MCA0", "NTAS0080", NTASI_MEDIA_MCA_OEM_ID,
    mNtasiMcaWindows, ARRAY_SIZE (mNtasiMcaWindows),
  #if defined (SILICON_PLATFORM) && (SILICON_PLATFORM == 6000)
    NULL, 0,
  #else
    mNtasiMcaInterrupts, ARRAY_SIZE (mNtasiMcaInterrupts),
  #endif
    mNtasiMcaProperties, ARRAY_SIZE (mNtasiMcaProperties)
  },
 #endif
 #if NTASI_ENABLE_AOP_PUBLICATION
  {
    "AOPA", "NTAS0081", NTASI_MEDIA_AOP_OEM_ID,
    mNtasiAopWindows, ARRAY_SIZE (mNtasiAopWindows),
  #if defined (SILICON_PLATFORM) && (SILICON_PLATFORM == 6000)
    NULL, 0,
  #else
    mNtasiAopInterrupts, ARRAY_SIZE (mNtasiAopInterrupts),
  #endif
    mNtasiAopProperties, ARRAY_SIZE (mNtasiAopProperties)
  },
 #endif
 #if NTASI_ENABLE_ISP_PUBLICATION
  {
    "ISP0", "NTAS0090", "J414ISP",
    mNtasiIspWindows, ARRAY_SIZE (mNtasiIspWindows),
    mNtasiIspInterrupts, ARRAY_SIZE (mNtasiIspInterrupts),
    mNtasiIspProperties, ARRAY_SIZE (mNtasiIspProperties)
  },
 #endif
};

/**
  Build and install one media device's SSDT.

  Fails closed: any AmlLib error abandons the whole device rather than
  installing a table with a short or partial _CRS, because a short list is what
  the drivers detect and a partial one is what they cannot.

  @param[in] AcpiTable  The ACPI table protocol.
  @param[in] Device     The device description to publish.

  @retval EFI_SUCCESS   The SSDT was built and installed.
  @retval other         Nothing was installed.
**/
STATIC
EFI_STATUS
NtasiInstallMediaDevice (
  IN EFI_ACPI_TABLE_PROTOCOL      *AcpiTable,
  IN CONST NTASI_MEDIA_DEVICE     *Device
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

  RootNode = NULL;
  Table    = NULL;

  DEBUG ((
    DEBUG_INFO,
    "AppleMedia ACPI: stage \"build-ssdt\" device=%a hid=%a windows=%u properties=%u\n",
    Device->DeviceName,
    Device->HardwareId,
    (UINT32)Device->WindowCount,
    (UINT32)Device->PropertyCount
    ));

  Status = AmlCodeGenDefinitionBlock ("SSDT", "Apple", Device->OemTableId, 1, &RootNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenScope ("\\_SB_", RootNode, &ScopeNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenDevice (Device->DeviceName, ScopeNode, &DeviceNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenNameString ("_HID", Device->HardwareId, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenNameInteger ("_UID", 0, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  //
  // _CCA = 1 for all three.  Their DMA is coherent with the CPU caches, which
  // is what lets the drivers map their IPC and frame surfaces MmCached and
  // skip explicit flushes.  Changing this to Zero and changing the drivers'
  // surface allocators to MmNonCached are one decision, not two.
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
  // The windows go in strictly in table order, and the interrupt descriptor
  // (if any) is appended only AFTER all of them -- see the loop below for why
  // that ordering is load-bearing.  AppleAnsAddMemoryResource is reused
  // verbatim: it is a plain QWordMemory ResourceConsumer/PosDecode/MinFixed/
  // MaxFixed/NonCacheable/ReadWrite emitter with nothing ANS-specific in it,
  // and duplicating it would create a second copy to keep in step.
  //
  for (Index = 0; Index < Device->WindowCount; Index++) {
    Status = AppleAnsAddMemoryResource (
               CrsNode,
               Device->Windows[Index].Base,
               Device->Windows[Index].Length
               );
    if (EFI_ERROR (Status)) {
      DEBUG ((
        DEBUG_ERROR,
        "AppleMedia ACPI: %a window %u (0x%lx/+0x%lx) refused: %r; device withheld\n",
        Device->DeviceName,
        (UINT32)Index,
        Device->Windows[Index].Base,
        Device->Windows[Index].Length,
        Status
        ));
      goto Exit;
    }
  }

  //
  // Interrupts LAST, after every memory window, as one single-vector
  // descriptor per vector -- the shape the ASL specs in AcpiReference/Media
  // now spell out. AmlCodeGenRdInterrupt overruns its stack descriptor for
  // IrqCount > 1 (Microsoft's AmlLib has no fix), and the ACPI driver expands
  // a multi-vector descriptor into the same per-vector partial descriptors.
  //
  // The ordering is not cosmetic.  All three drivers count memory descriptors
  // in their own index space while handling interrupts in a separate branch,
  // so an interrupt appended at the end cannot shift a window; an interrupt
  // placed FIRST would still not shift a window, but it would put this
  // generator out of step with the ASL that the contract test diffs it
  // against, and there is no reason to invite that.
  //
  // Level-triggered, active-high, exclusive: AIC lines are level/active-high,
  // and the translated descriptor -- not this one -- is what carries the
  // synchronisation IRQL the drivers must use.
  //
  // MCA0's five are PUBLISHED GSIVs that only mean anything because the media
  // CSRT translates them; AOPA's 631 and ISP0's 569 are real AIC lines below
  // the carrier limit, published identity-mapped.
  //
  if (Device->InterruptCount != 0) {
    UINT32  Irqs[NTASI_MEDIA_MAX_INTERRUPTS];

    if (Device->InterruptCount > ARRAY_SIZE (Irqs)) {
      //
      // Fail closed rather than truncate.  A silently shortened interrupt list
      // is exactly the class of bug the _CRS contract exists to prevent.
      //
      DEBUG ((
        DEBUG_ERROR,
        "AppleMedia ACPI: %a declares %u interrupts, max is %u; device withheld\n",
        Device->DeviceName,
        (UINT32)Device->InterruptCount,
        (UINT32)ARRAY_SIZE (Irqs)
        ));
      Status = EFI_INVALID_PARAMETER;
      goto Exit;
    }

    //
    // Copied to a local because AmlCodeGenRdInterrupt() takes a non-const
    // UINT32 *, and the tables above are deliberately CONST.
    //
    for (Index = 0; Index < Device->InterruptCount; Index++) {
      Irqs[Index] = Device->Interrupts[Index];
    }

    for (Index = 0; Index < Device->InterruptCount; Index++) {
      Status = AmlCodeGenRdInterrupt (
                 TRUE,                                  // ResourceConsumer
                 FALSE,                                 // EdgeTriggered -> Level
                 FALSE,                                 // ActiveLow -> ActiveHigh
                 FALSE,                                 // Shared -> Exclusive
                 &Irqs[Index],
                 1,
                 CrsNode,
                 NULL
                 );
      if (EFI_ERROR (Status)) {
        DEBUG ((
          DEBUG_ERROR,
          "AppleMedia ACPI: %a interrupt list refused: %r; device withheld\n",
          Device->DeviceName,
          Status
          ));
        goto Exit;
      }
    }
  }

  //
  // _DSD carries data, never a resource claim, so nothing below is visible to
  // the OS resource arbiter.  ntasp,mca-allow-render is deliberately absent
  // from every table: it is the ACPI half of the MCA render gate and the
  // speakers have no thermal protection on Windows.
  //
  if (Device->PropertyCount != 0) {
    DsdNode        = NULL;
    DsdPackageNode = NULL;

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

    for (Index = 0; Index < Device->PropertyCount; Index++) {
      Status = AmlAddNameIntegerPackage (
                 Device->Properties[Index].Name,
                 Device->Properties[Index].Value,
                 DsdPackageNode
                 );
      if (EFI_ERROR (Status)) {
        goto Exit;
      }
    }
  }

  Status = AmlSerializeDefinitionBlock (RootNode, &Table);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  TableHandle = 0;
  Status      = AcpiTable->InstallAcpiTable (
                             AcpiTable,
                             Table,
                             Table->Length,
                             &TableHandle
                             );
  if (!EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_INFO,
      "AppleMedia ACPI: %a (%a) published, %u memory windows, 0 interrupts, "
      "%u _DSD properties, no render opt-in\n",
      Device->DeviceName,
      Device->HardwareId,
      (UINT32)Device->WindowCount,
      (UINT32)Device->PropertyCount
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
  Publish every media device.  Each is independent: one failing does not
  withhold the others, and none is fatal to the boot.  A machine that reaches
  Windows with two of three media devices is strictly better than one that does
  not reach Windows at all, and this whole feature is an experiment behind a
  default-off build flag.

  @param[in] AcpiTable  The ACPI table protocol.
**/
VOID
NtasiInstallMediaTables (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  )
{
  EFI_STATUS  Status;
  UINTN       Index;

  for (Index = 0; Index < ARRAY_SIZE (mNtasiMediaDevices); Index++) {
    Status = NtasiInstallMediaDevice (AcpiTable, &mNtasiMediaDevices[Index]);
    if (EFI_ERROR (Status)) {
      DEBUG ((
        DEBUG_ERROR,
        "AppleMedia ACPI: %a SSDT installation failed: %r\n",
        mNtasiMediaDevices[Index].DeviceName,
        Status
        ));
    }
  }
}
#endif // NTASI_ENABLE_MCA_PUBLICATION || NTASI_ENABLE_AOP_PUBLICATION || NTASI_ENABLE_ISP_PUBLICATION

// ===== NTASI_BATTERY_BLOCK_BEGIN ============================================
//
// ===========================================================================
// J414s BATTERY -- BAT0 (NTAS0053)
// ===========================================================================
//
// Publishes the ACPI devnode AppleSmcBattery.sys binds to.  That driver is a
// battc.sys (battery class) miniport: it reads the SMC's battery and charger
// keys and hands Windows BATTERY_INFORMATION / BATTERY_STATUS, which is what
// makes a battery icon appear.  CompBatt -> battc -> miniport is the same
// stack CmBatt.sys uses; only the backend differs.
//
// WHY THIS IS NOT A PNP0C0A CONTROL-METHOD BATTERY.  Argued in full in
// the J414s battery power contract. The short
// version, in four independent reasons any one of which is sufficient:
//
//   1. The SMC is not a register file.  Reading one key is an RTKit
//      HELLO/EPMAP/power-state handshake, an endpoint-0x20 command carrying a
//      4-bit rotating message id, a bounded mailbox poll with a result-id
//      match, and a shared-memory window whose address the coprocessor hands
//      back at run time and which must be validated against the SRAM aperture.
//      AML has OperationRegion/Field for flat MMIO and nothing for the rest.
//   2. This AmlLib cannot generate a method with a body -- only
//      AmlCodeGenMethodRetInteger/RetNameString.  _BIF/_BIX/_BST must return
//      Packages, so a control-method battery could only ever be a STATIC .asl,
//      which lands in EVERY build's firmware volume including the baseline
//      that boots.  Default off would stop meaning byte-identical firmware.
//   3. The SMC mailbox has exactly one owner and it is taken.  \_SB.SMCG
//      (NTAS0052) is published unconditionally and AppleSmcGpio.sys drives the
//      same ASC block for the MTP trackpad reset lines.  AML poking that
//      mailbox from arbitrary ACPI thread context, concurrently with a KMDF
//      driver holding a sequential queue over it, would corrupt both.
//   4. A control-method battery refreshes on Notify(BAT0, 0x80) from a GPE.
//      This platform has no ACPI GPE block and no SCI; AIC lines are consumed
//      by the HAL extension.  A CmBatt battery here could never announce a
//      change, so it would show the boot-time charge level forever.
//
// THIS DEVICE CLAIMS NO RESOURCES, DELIBERATELY.  _CRS is an EMPTY resource
// template, and that is the whole point of the design rather than an omission:
//
//   - No memory window.  SMCG already claims [0x2A2400000, +0xC000] and
//     [0x2A3E00000, +0x100000] as exclusive ResourceConsumer ranges.  Naming
//     either one here would produce CM_PROB_NORMAL_CONFLICT (Code 12) on one
//     of the two devnodes -- the same defect class as the NTAS2003-vs-KBL0 and
//     MCA0/ISP0-vs-KBL0 pmgr_east collisions.  AppleSmcBattery reaches the SMC
//     through AppleSmcGpio's device interface instead, so exactly one driver
//     ever touches the mailbox.
//   - No interrupt, so NO GSIV IS ALLOCATED.  There is no battery interrupt on
//     this platform to publish; status changes are found by polling and
//     announced with BatteryClassStatusNotify from a timer.  This matters
//     specifically here: AIC2 GSIVs above 1019 need a CSRT ALI2 alias and a
//     published-GSIV collision is an active suspect in an unrelated boot
//     failure.  The CSRT is byte-for-byte unchanged by this feature, and
//     tools/verify-j414s-gsiv-allocation.py has nothing new to arbitrate.
//
// So the OS resource arbiter has nothing to satisfy, which means this devnode
// cannot fail to start for resource reasons and cannot take a resource away
// from anything that boots.
//
// _DSD IS DATA, NOT A CLAIM.  The properties below let AppleSmcBattery
// cross-check its compiled-in constants against what this firmware actually
// believes, in the same spirit as SMCG's "ntasp,smc-gpio-key-format": a driver
// that disagrees with the firmware about the poll contract or the energy scale
// should say so rather than proceed on its own numbers.
//
// NOTHING HERE ENABLES A WRITE.  Battery reporting is read-only by
// construction -- READ_KEY is the only SMC command in the path.  Charge
// control (CH0I/CH0C/CHTE/CH0B/CH0K), charge limits (CHWA/CHLS) and
// notification arming (NTAP) are absent from the driver and unreachable from
// here; ntasp,battery-write-keys-allowed is 0 and is asserted to stay 0.
//

//
// Deliberately its own type rather than a reuse of NTASI_MEDIA_PROPERTY: that
// struct lives inside the three-flag media region, and the battery is an
// independent switch that must build with all three media flags off.
//
typedef struct {
  CONST CHAR8    *Name;
  UINT64         Value;
} NTASI_BATTERY_PROPERTY;

STATIC CONST NTASI_BATTERY_PROPERTY  mNtasiBatteryProperties[] = {
  //
  // Which pack.  The SMC key family is B0xx for battery 0; this machine has
  // one pack and no second-battery keys exist in its key table.
  //
  { "ntasp,battery-index",             0     },
  //
  // Where the numbers come from.  0x52 is the numeric tail of NTAS0052
  // (\_SB.SMCG), the devnode that owns the SMC ASC mailbox; the battery
  // driver opens that device's interface rather than mapping the mailbox
  // itself.  0x20 is the SMC's RTKit endpoint, the same value SMCG publishes.
  //
  { "ntasp,smc-transport-owner-hid",   0x52  },
  { "ntasp,smc-rtkit-endpoint",        0x20  },
  //
  // The mAh -> mWh energy scale.  The SMC reports charge in mAh but Windows
  // renders energy, and the SMC does not report a pack voltage to convert
  // with; Linux's macsmc-power.c:30 uses 3800 mV per cell and takes the cell
  // count from the BNCB key.  Stating the constant here means a driver built
  // against a different one is detectable instead of merely wrong.
  //
  { "ntasp,battery-nominal-cell-mv",   3800  },
  //
  // Poll cadence, milliseconds.  There is no notification interrupt and there
  // must not be one, so every change Windows sees is found by polling: slow
  // when idle, tighter while charging, tightest at low charge.
  //
  { "ntasp,battery-poll-idle-ms",      30000 },
  { "ntasp,battery-poll-active-ms",    10000 },
  { "ntasp,battery-poll-low-ms",       5000  },
  //
  // Standing statements about this devnode, so a driver can refuse to run
  // against a firmware that changed its mind.  Zero interrupts, zero memory
  // windows, and no SMC write of any kind.
  //
  { "ntasp,battery-interrupt-count",   0     },
  { "ntasp,battery-memory-windows",    0     },
  { "ntasp,battery-write-keys-allowed", 0    },
};

/**
  Publish BAT0 (NTAS0053): a resourceless vendor devnode for the SMC-backed
  battery miniport.

  Emits the same object shape as the media devices minus every resource: an
  SSDT containing \_SB.BAT0 with _HID/_UID/_CCA/_STA, an EMPTY _CRS, and a
  _DSD data package.  The empty _CRS is deliberate and is explained at length
  above -- the SMC windows belong to SMCG and re-claiming them would collide.

  Non-fatal by construction, like every publication after ANS: a machine that
  reaches Windows without a battery icon is strictly better than one that does
  not reach Windows.

  @param[in] AcpiTable  The ACPI table protocol.

  @retval EFI_SUCCESS   The SSDT was built and installed.
  @retval other         Nothing was installed.
**/
EFI_STATUS
NtasiInstallBatteryTable (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  )
{
  EFI_STATUS                   Status;
  EFI_STATUS                   DeleteStatus;
  AML_ROOT_NODE_HANDLE         RootNode;
  AML_OBJECT_NODE_HANDLE       ScopeNode;
  AML_OBJECT_NODE_HANDLE       DeviceNode;
  AML_OBJECT_NODE_HANDLE       DsdNode;
  AML_OBJECT_NODE_HANDLE       DsdPackageNode;
  EFI_ACPI_DESCRIPTION_HEADER  *Table;
  UINTN                        TableHandle;
  UINTN                        Index;

  RootNode = NULL;
  Table    = NULL;

  DEBUG ((
    DEBUG_INFO,
    "AppleBattery ACPI: stage \"build-ssdt\" device=BAT0 hid=NTAS0053 "
    "windows=0 interrupts=0 properties=%u\n",
    (UINT32)ARRAY_SIZE (mNtasiBatteryProperties)
    ));

  Status = AmlCodeGenDefinitionBlock ("SSDT", "Apple", "J414BAT", 1, &RootNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenScope ("\\_SB_", RootNode, &ScopeNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenDevice ("BAT0", ScopeNode, &DeviceNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenNameString ("_HID", "NTAS0053", DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenNameInteger ("_UID", 0, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  //
  // _CCA = 0, matching SMCG.  Moot in practice: this devnode does no DMA at
  // all, because it does no I/O at all -- its driver's only transport is an
  // IOCTL to the devnode that owns the mailbox.  Stated rather than omitted
  // because Windows ARM64 requires _CCA on any device it might map buffers
  // for, and an absent _CCA is a device-start failure, not a default.
  //
  Status = AmlCodeGenNameInteger ("_CCA", 0, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenNameInteger ("_STA", 0x0F, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  //
  // An EMPTY resource template: Name (_CRS, ResourceTemplate () {}).  Nothing
  // is added to CrsNode, on purpose.  Publishing _CRS at all -- rather than
  // omitting it -- makes "this device claims nothing" an assertion the AML
  // carries and a test can check, instead of an absence that could equally be
  // an oversight.
  //
  Status = AmlCodeGenNameResourceTemplate ("_CRS", DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  DsdNode        = NULL;
  DsdPackageNode = NULL;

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

  for (Index = 0; Index < ARRAY_SIZE (mNtasiBatteryProperties); Index++) {
    Status = AmlAddNameIntegerPackage (
               mNtasiBatteryProperties[Index].Name,
               mNtasiBatteryProperties[Index].Value,
               DsdPackageNode
               );
    if (EFI_ERROR (Status)) {
      goto Exit;
    }
  }

  Status = AmlSerializeDefinitionBlock (RootNode, &Table);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  TableHandle = 0;
  Status      = AcpiTable->InstallAcpiTable (
                             AcpiTable,
                             Table,
                             Table->Length,
                             &TableHandle
                             );
  if (!EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_INFO,
      "AppleBattery ACPI: BAT0 (NTAS0053) published, 0 memory windows, "
      "0 interrupts, %u _DSD properties, no SMC write path\n",
      (UINT32)ARRAY_SIZE (mNtasiBatteryProperties)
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
// ===== NTASI_BATTERY_BLOCK_END ==============================================
