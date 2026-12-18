// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Carrier AHCI disk, D1: the AHCI HBA the carrier (aura) emulates for a
// Windows guest (handshake layout and board table in CarrierAhciHandshake.h).
// One driver for every board in CarrierAhciBoardFind(); it is built from the
// J804 (MacBookPro2026Pkg) and J815 (MacBookAir15M5Pkg) DSCs.
//
// Only acts when all of these hold, otherwise it registers nothing and never
// touches the ABAR:
//   - EL1 (a guest of the carrier) on a device tree whose root target-type
//     or compatible names a board in the table;
//   - the launcher wrote /chosen/aura,windows-ahci-v1 with that board's
//     ABAR, size and GSIV (it does so only after the carrier attached a disk
//     and hooked the ABAR);
//   - the carrier's DRAM store named in the property (40-byte form) is not
//     memory UEFI owns (the launcher passes boot_args mem_size = store base -
//     phys base, so the store lies above the RAM PrePi described and is
//     NonExistent in the GCD map; anything else is a launcher bug and the
//     disk is refused). The 24-byte form names no store and is accepted
//     with a warning.
//
// Then, during DXE dispatch (not at EndOfDxe: BdsDxe caches BootNext before
// it calls PlatformBootManagerBeforeConsole, which signals EndOfDxe):
//   1. the ABAR is added to the GCD as uncached MMIO, which maps it in the
//      stage-1 tables;
//   2. it is registered as a non-discoverable AHCI device (PCI class
//      01/06/01, ABAR as BAR 5, coherent DMA; the resource is marked 32-bit,
//      see CarrierAhciRegister) and connected recursively:
//      NonDiscoverablePciDeviceDxe -> SataControllerDxe + AtaAtapiPassThru
//      -> AtaBusDxe -> DiskIo -> Partition -> Fat;
//   3. on a file system of that disk it looks for
//      \EFI\Microsoft\Boot\bootmgfw.efi, then \EFI\BOOT\BOOTAA64.EFI, and
//      adds a "Windows Boot Manager (AHCI)" load option;
//   4. boot = disk: the option goes first in BootOrder and becomes BootNext,
//      overriding the appended RAM disk (BootRamdiskHelperDxe always runs
//      before this driver: see the INF). boot = ramdisk: the option goes last
//      in BootOrder and becomes BootNext only if nothing set one.
// No disk, no file system or no loader: nothing changes, so the appended RAM
// disk and the shell behave exactly as without this driver.
//
// Log lines start with "<board>_WINDOWS_AHCI" (J804_WINDOWS_AHCI,
// J815_WINDOWS_AHCI), as before the driver was shared.
//
#include <PiDxe.h>
#include <Guid/GlobalVariable.h>
#include <Protocol/DevicePath.h>
#include <Protocol/NonDiscoverableDevice.h>
#include <Protocol/SimpleFileSystem.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/NonDiscoverableDeviceRegistrationLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <AuroraCarrier.h>
#include <Library/AppleDTLib.h>
#include <CarrierAhciHandshake.h>

#define CARRIER_AHCI_OPTION_NAME  L"Windows Boot Manager (AHCI)"

STATIC CONST CHAR16  *mCarrierAhciLoaders[] = {
  L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi",
  L"\\EFI\\BOOT\\BOOTAA64.EFI",
};

STATIC CONST CHAR8  *mCarrierAhciHandshakeError[] = {
  "ok",
  "length is neither 40 nor 24 bytes",
  "ABAR base/size differ from the board's",
  "GSIV differs from the board's",
  "boot selector is neither 0 (disk) nor 1 (ramdisk)",
  "store range empty, unaligned or overlapping the ABAR",
};

//
// The board row CarrierAhciEntry found; every helper below reads its ABAR.
//
STATIC CONST CARRIER_AHCI_BOARD  *mBoard;

/**
  Refuse a store that overlaps anything the GCD map knows: system memory,
  reserved memory or MMIO. The carrier's store is DRAM above the RAM PrePi
  described, so every byte of it must still be NonExistent here.
**/
STATIC
EFI_STATUS
CarrierAhciCheckStore (
  IN CONST CARRIER_AHCI_HANDSHAKE  *Handshake
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  *Map;
  EFI_STATUS                       Status;
  UINTN                            Count;
  UINTN                            Index;
  UINT64                           Top;

  if (!Handshake->HasStore) {
    DEBUG ((
      DEBUG_WARN,
      "%a_WINDOWS_AHCI: handshake has no store range (24-byte form); relying on boot_args mem_size alone\n",
      mBoard->Name
      ));
    return EFI_SUCCESS;
  }

  Map    = NULL;
  Status = gDS->GetMemorySpaceMap (&Count, &Map);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a_WINDOWS_AHCI refused: no GCD memory space map: %r\n", mBoard->Name, Status));
    return Status;
  }

  Status = EFI_SUCCESS;
  for (Index = 0; Index < Count; Index++) {
    Top = Map[Index].BaseAddress + Map[Index].Length;
    if ((Map[Index].GcdMemoryType != EfiGcdMemoryTypeNonExistent) &&
        CarrierAhciRangesOverlap (Map[Index].BaseAddress, Top, Handshake->StoreBase, Handshake->StoreTop))
    {
      DEBUG ((
        DEBUG_ERROR,
        "%a_WINDOWS_AHCI refused: carrier store 0x%lx..0x%lx overlaps GCD type %u at 0x%lx..0x%lx (launcher must pass mem_size below the store)\n",
        mBoard->Name,
        Handshake->StoreBase,
        Handshake->StoreTop,
        (UINT32)Map[Index].GcdMemoryType,
        Map[Index].BaseAddress,
        Top
        ));
      Status = EFI_ACCESS_DENIED;
    }
  }

  FreePool (Map);
  return Status;
}

/**
  Add the ABAR to the GCD map as uncached MMIO (CpuDxe then maps it as
  Device-nGnRnE in the stage-1 tables). Refused unless the page is
  NonExistent or already MMIO.
**/
STATIC
EFI_STATUS
CarrierAhciMapAbar (
  VOID
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Desc;
  EFI_STATUS                       Status;

  Status = gDS->GetMemorySpaceDescriptor (mBoard->AbarBase, &Desc);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a_WINDOWS_AHCI refused: no GCD descriptor for the ABAR: %r\n", mBoard->Name, Status));
    return Status;
  }

  if (Desc.GcdMemoryType == EfiGcdMemoryTypeNonExistent) {
    Status = gDS->AddMemorySpace (
                    EfiGcdMemoryTypeMemoryMappedIo,
                    mBoard->AbarBase,
                    mBoard->AbarSize,
                    EFI_MEMORY_UC
                    );
  } else if ((Desc.GcdMemoryType != EfiGcdMemoryTypeMemoryMappedIo) ||
             (Desc.BaseAddress > mBoard->AbarBase) ||
             (Desc.BaseAddress + Desc.Length < mBoard->AbarBase + mBoard->AbarSize))
  {
    Status = EFI_ACCESS_DENIED;
  }

  if (!EFI_ERROR (Status)) {
    Status = gDS->SetMemorySpaceAttributes (mBoard->AbarBase, mBoard->AbarSize, EFI_MEMORY_UC);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_ERROR,
      "%a_WINDOWS_AHCI refused: cannot map the ABAR 0x%lx (GCD type %u): %r\n",
      mBoard->Name,
      mBoard->AbarBase,
      (UINT32)Desc.GcdMemoryType,
      Status
      ));
  }

  return Status;
}

/**
  Register the ABAR as a non-discoverable AHCI device.

  NonDiscoverableDeviceRegistrationLib marks a resource that ends above
  4 GiB as a 64-bit BAR, and NonDiscoverablePciDeviceDxe refuses (ASSERT,
  then no BAR at all) a 64-bit BAR in the last BAR slot, which is where an
  AHCI ABAR lives (BAR 5). The ABAR is at 0xF40000000, so the descriptor is
  set back to 32-bit before anything binds to the device. That only changes
  the emulated BAR 5 register in config space (low 32 bits only); every
  PciIo Mem access uses the 64-bit AddrRangeMin of the descriptor.
**/
STATIC
EFI_STATUS
CarrierAhciRegister (
  OUT EFI_HANDLE  *Controller
  )
{
  NON_DISCOVERABLE_DEVICE  *Device;
  EFI_STATUS               Status;

  *Controller = NULL;
  Status      = RegisterNonDiscoverableMmioDevice (
                  mBoard->UniqueId,
                  NonDiscoverableDeviceTypeAhci,
                  NonDiscoverableDeviceDmaTypeCoherent,
                  NULL,
                  Controller,
                  1,
                  (UINTN)mBoard->AbarBase,
                  (UINTN)mBoard->AbarSize
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->HandleProtocol (*Controller, &gEdkiiNonDiscoverableDeviceProtocolGuid, (VOID **)&Device);
  if (EFI_ERROR (Status) ||
      (Device->Resources[0].AddrRangeMin != mBoard->AbarBase) ||
      (Device->Resources[0].AddrLen != mBoard->AbarSize))
  {
    return EFI_ERROR (Status) ? Status : EFI_COMPROMISED_DATA;
  }

  Device->Resources[0].AddrSpaceGranularity = 32;
  return EFI_SUCCESS;
}

/**
  Return the full device path of the first Windows loader on a file system
  whose device path starts with the controller's, or NULL.
**/
STATIC
EFI_DEVICE_PATH_PROTOCOL *
CarrierAhciFindLoader (
  IN EFI_HANDLE  Controller
  )
{
  EFI_DEVICE_PATH_PROTOCOL         *ControllerPath;
  EFI_DEVICE_PATH_PROTOCOL         *Candidate;
  EFI_DEVICE_PATH_PROTOCOL         *Found;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *File;
  EFI_HANDLE                       *Handles;
  EFI_STATUS                       Status;
  UINTN                            HandleCount;
  UINTN                            Loader;
  UINTN                            Index;
  UINTN                            PrefixSize;

  ControllerPath = DevicePathFromHandle (Controller);
  if (ControllerPath == NULL) {
    return NULL;
  }

  PrefixSize = GetDevicePathSize (ControllerPath) - END_DEVICE_PATH_LENGTH;
  Handles    = NULL;
  Status     = gBS->LocateHandleBuffer (
                      ByProtocol,
                      &gEfiSimpleFileSystemProtocolGuid,
                      NULL,
                      &HandleCount,
                      &Handles
                      );
  if (EFI_ERROR (Status)) {
    return NULL;
  }

  Found = NULL;
  for (Loader = 0; (Loader < ARRAY_SIZE (mCarrierAhciLoaders)) && (Found == NULL); Loader++) {
    for (Index = 0; (Index < HandleCount) && (Found == NULL); Index++) {
      Candidate = DevicePathFromHandle (Handles[Index]);
      if ((Candidate == NULL) ||
          (GetDevicePathSize (Candidate) <= PrefixSize + END_DEVICE_PATH_LENGTH) ||
          (CompareMem (Candidate, ControllerPath, PrefixSize) != 0))
      {
        continue;
      }

      Status = gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
      if (EFI_ERROR (Status)) {
        continue;
      }

      Root   = NULL;
      Status = Fs->OpenVolume (Fs, &Root);
      if (EFI_ERROR (Status) || (Root == NULL)) {
        continue;
      }

      File   = NULL;
      Status = Root->Open (Root, &File, (CHAR16 *)mCarrierAhciLoaders[Loader], EFI_FILE_MODE_READ, 0);
      if (!EFI_ERROR (Status) && (File != NULL)) {
        File->Close (File);
        Found = FileDevicePath (Handles[Index], mCarrierAhciLoaders[Loader]);
        DEBUG ((DEBUG_INFO, "%a_WINDOWS_AHCI: loader %s on file system %u of the AHCI disk\n", mBoard->Name, mCarrierAhciLoaders[Loader], (UINT32)Index));
      }

      Root->Close (Root);
    }
  }

  FreePool (Handles);
  return Found;
}

/**
  Add the boot option and apply the boot rule (file header comment, step 4).
**/
STATIC
EFI_STATUS
CarrierAhciAddBootOption (
  IN EFI_DEVICE_PATH_PROTOCOL  *LoaderPath,
  IN UINT32                    Boot
  )
{
  EFI_BOOT_MANAGER_LOAD_OPTION  Option;
  EFI_STATUS                    Status;
  UINT16                        *Existing;
  UINT16                        BootNext;

  Status = EfiBootManagerInitializeLoadOption (
             &Option,
             LoadOptionNumberUnassigned,
             LoadOptionTypeBoot,
             LOAD_OPTION_ACTIVE,
             CARRIER_AHCI_OPTION_NAME,
             LoaderPath,
             NULL,
             0
             );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = EfiBootManagerAddLoadOptionVariable (
             &Option,
             (Boot == CARRIER_AHCI_BOOT_DISK) ? 0 : MAX_UINTN
             );
  if (EFI_ERROR (Status) || (Option.OptionNumber > MAX_UINT16)) {
    EfiBootManagerFreeLoadOption (&Option);
    return EFI_ERROR (Status) ? Status : EFI_COMPROMISED_DATA;
  }

  BootNext = (UINT16)Option.OptionNumber;
  EfiBootManagerFreeLoadOption (&Option);

  if (Boot == CARRIER_AHCI_BOOT_RAMDISK) {
    Existing = NULL;
    GetEfiGlobalVariable2 (EFI_BOOT_NEXT_VARIABLE_NAME, (VOID **)&Existing, NULL);
    if (Existing != NULL) {
      DEBUG ((DEBUG_INFO, "%a_WINDOWS_AHCI: Boot%04x added last; BootNext=Boot%04x (RAM disk) kept\n", mBoard->Name, BootNext, *Existing));
      FreePool (Existing);
      return EFI_SUCCESS;
    }
  }

  Status = gRT->SetVariable (
                  EFI_BOOT_NEXT_VARIABLE_NAME,
                  &gEfiGlobalVariableGuid,
                  EFI_VARIABLE_NON_VOLATILE |
                  EFI_VARIABLE_BOOTSERVICE_ACCESS |
                  EFI_VARIABLE_RUNTIME_ACCESS,
                  sizeof (BootNext),
                  &BootNext
                  );
  DEBUG ((
    EFI_ERROR (Status) ? DEBUG_ERROR : DEBUG_INFO,
    "%a_WINDOWS_AHCI: BootNext=Boot%04x selects the AHCI disk (%a mode): %r\n",
    mBoard->Name,
    BootNext,
    (Boot == CARRIER_AHCI_BOOT_DISK) ? "disk" : "ramdisk",
    Status
    ));
  return Status;
}

EFI_STATUS
EFIAPI
CarrierAhciEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  CARRIER_AHCI_HANDSHAKE         Handshake;
  CARRIER_AHCI_HANDSHAKE_STATUS  Parsed;
  EFI_DEVICE_PATH_PROTOCOL       *LoaderPath;
  EFI_HANDLE                     Controller;
  EFI_STATUS                     Status;
  dt_node_t                      *Chosen;
  dt_node_t                      *Root;
  CONST VOID                     *Value;
  CONST CHAR8                    *TargetType;
  CONST CHAR8                    *Compatible;
  UINTN                          Length;
  UINTN                          TargetTypeLength;
  UINTN                          CompatibleLength;
  UINT64                         CurrentEl;

  Root             = (dt_node_t *)(UINTN)FixedPcdGet64 (PcdAdtPointer);
  TargetTypeLength = 0;
  CompatibleLength = 0;
  TargetType       = (Root != NULL) ? dt_prop (Root, "target-type", &TargetTypeLength) : NULL;
  Compatible       = (Root != NULL) ? dt_prop (Root, "compatible", &CompatibleLength) : NULL;
  mBoard           = CarrierAhciBoardFind (TargetType, TargetTypeLength, Compatible, CompatibleLength);
  if (mBoard == NULL) {
    DEBUG ((DEBUG_INFO, "CARRIER_AHCI: this board has no carrier AHCI disk\n"));
    return EFI_UNSUPPORTED;
  }

  if (!AuroraIsCarrierHosted (&CurrentEl)) {
    DEBUG ((DEBUG_ERROR, "%a_WINDOWS_AHCI refused: CurrentEL=0x%lx, the AHCI disk exists only under the carrier\n", mBoard->Name, CurrentEl));
    return EFI_UNSUPPORTED;
  }

  Chosen = dt_get ("/chosen");
  Length = 0;
  Value  = (Chosen != NULL) ? dt_prop (Chosen, CARRIER_AHCI_ADT_PROPERTY, &Length) : NULL;
  if (Value == NULL) {
    DEBUG ((DEBUG_INFO, "%a_WINDOWS_AHCI: no /chosen/%a, no AHCI disk this boot\n", mBoard->Name, CARRIER_AHCI_ADT_PROPERTY));
    return EFI_NOT_FOUND;
  }

  Parsed = CarrierAhciParseHandshake (Value, Length, mBoard, &Handshake);
  if (Parsed != CarrierAhciHandshakeOk) {
    DEBUG ((
      DEBUG_ERROR,
      "%a_WINDOWS_AHCI refused: /chosen/%a (%u bytes): %a\n",
      mBoard->Name,
      CARRIER_AHCI_ADT_PROPERTY,
      (UINT32)Length,
      mCarrierAhciHandshakeError[Parsed]
      ));
    return EFI_UNSUPPORTED;
  }

  DEBUG ((
    DEBUG_INFO,
    "%a_WINDOWS_AHCI: ABAR 0x%lx/0x%lx GSIV %u boot %a store 0x%lx..0x%lx\n",
    mBoard->Name,
    Handshake.AbarBase,
    Handshake.AbarSize,
    Handshake.Gsiv,
    (Handshake.Boot == CARRIER_AHCI_BOOT_DISK) ? "disk" : "ramdisk",
    Handshake.StoreBase,
    Handshake.StoreTop
    ));

  Status = CarrierAhciCheckStore (&Handshake);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = CarrierAhciMapAbar ();
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = CarrierAhciRegister (&Controller);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a_WINDOWS_AHCI: cannot register the AHCI device: %r\n", mBoard->Name, Status));
    return Status;
  }

  //
  // From here on the device stays registered even if no loader is found: the
  // shell (map -r) and a RAM-disk WinPE can still see the disk.
  //
  Status = gBS->ConnectController (Controller, NULL, NULL, TRUE);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a_WINDOWS_AHCI: connecting the AHCI controller failed: %r\n", mBoard->Name, Status));
    return EFI_SUCCESS;
  }

  LoaderPath = CarrierAhciFindLoader (Controller);
  if (LoaderPath == NULL) {
    DEBUG ((DEBUG_WARN, "%a_WINDOWS_AHCI: no Windows loader on the AHCI disk, boot order unchanged\n", mBoard->Name));
    return EFI_SUCCESS;
  }

  Status = CarrierAhciAddBootOption (LoaderPath, Handshake.Boot);
  FreePool (LoaderPath);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a_WINDOWS_AHCI: boot option not added: %r\n", mBoard->Name, Status));
  }

  return EFI_SUCCESS;
}
