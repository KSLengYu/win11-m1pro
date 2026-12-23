/** @file
 *DeviceBootManager  - Ms Device specific extensions to BdsDxe.

 Based on version from SurfaceDuoPkg

Copyright (C) Microsoft Corporation. All rights reserved.
 * Copyright (c) 2026 Aurora Silicon
SPDX-License-Identifier: BSD-2-Clause-Patent

**/

#include <Uefi.h>
#include <PiDxe.h>

#include <DfciSystemSettingTypes.h>

#include <Guid/EventGroup.h>
#include <Guid/GlobalVariable.h>
#include <Guid/ImageAuthentication.h>
#include <Guid/MsBootMenuGuid.h>

#include <IndustryStandard/Acpi.h>
#include <IndustryStandard/AuraJ813GpuPool.h>
#include <IndustryStandard/Pci.h>
#include <Protocol/AcpiSystemDescriptionTable.h>
#include <Protocol/AcpiTable.h>
#include <Protocol/AppleEspNvram.h>
#include <Protocol/AppleMtpConsoleControl.h>
#include <Protocol/BlockIo.h>
#include <Protocol/FirmwareVolume2.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/PciIo.h>
#include <Protocol/PxeBaseCode.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/SimpleNetwork.h>
#include <Protocol/TpmPpProtocol.h>
#include <Protocol/AuroraUsb4Policy.h>
#include <AuroraCsmPostScreen.h>
#include "../../Application/AuroraBios/AuroraBiosConfig.h"
#include "../../Application/AuroraBios/AuroraMtpInput.h"

#include <AuroraCarrier.h>
#include <Library/AppleDTLib.h>
#include <Library/ArmHvcLib.h>
#include <Library/AuroraKblHwLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/ConsoleMsgLib.h>
#include <Library/DebugLib.h>
#include <Library/DebugPrintErrorLevelLib.h>
#include <Library/DeviceBootManagerLib.h>
#include <Library/DevicePathLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/HobLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MsBootManagerSettingsLib.h>
#include <Library/MsBootOptionsLib.h>
//#include <Library/SdBootOptionsLib.h>
#include <Library/MsBootPolicyLib.h>
//#include <Library/SdBootPolicyLib.h>
#include <Library/BootGraphicsLib.h>
#include <Library/GraphicsConsoleHelperLib.h>
#include <Library/MsPlatformDevicesLib.h>
#include <Library/MsPlatformPowerCheckLib.h>
#include <Library/MsNetworkDependencyLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/PrintLib.h>
#include <Library/PowerServicesLib.h>
#include <Library/ThermalServicesLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/MsNVBootReasonLib.h>
#include <Library/MuTelemetryHelperLib.h>
#include <Library/VariablePolicyHelperLib.h>

#include <Settings/BootMenuSettings.h>
#include <Settings/DfciSettings.h>

static EFI_EVENT  mPreReadyToBootEvent;
static EFI_EVENT  mPostReadyToBootEvent;
STATIC EFI_GUID   mAuroraBiosConfigGuid = AURORA_BIOS_CONFIG_GUID_INIT;
STATIC EFI_GUID   mAuroraCsmFileGuid    = AURORA_CSM_FILE_GUID_INIT;
STATIC BOOLEAN    mAuroraCsmRequested   = FALSE;
STATIC BOOLEAN    mAuroraShellRequested = FALSE;
STATIC EFI_PHYSICAL_ADDRESS  mDynamicJ813GpuPoolBase = 0;

STATIC
VOID
AuroraApplyVirtualizationPolicy (
  VOID
  );

STATIC
VOID
AuroraApplyHardwareAndAcpiPolicies (
  VOID
  );

STATIC
BOOLEAN
AuroraLoadBiosConfig (
  OUT AURORA_BIOS_CONFIG  *Cfg
  );

STATIC
VOID
AuroraConnectUsbHostControllers (
  VOID
  );

CHAR8  mMemoryType[][30] = {
  // Value for PcdMemoryMapTypes
  "EfiReservedMemoryType      ",                               // 0x0001
  "EfiLoaderCode              ",                               // 0x0002
  "EfiLoaderData              ",                               // 0x0004
  "EfiBootServicesCode        ",                               // 0x0008
  "EfiBootServicesData        ",                               // 0x0010
  "EfiRuntimeServicesCode     ",                               // 0x0020
  "EfiRuntimeServicesData     ",                               // 0x0040
  "EfiConventionalMemory      ",                               // 0x0080
  "EfiUnusableMemory          ",                               // 0x0100
  "EfiACPIReclaimMemory       ",                               // 0x0200   Both ACPI types would
  "EfiACPIMemoryNVS           ",                               // 0x0400   be 0x0600
  "EfiMemoryMappedIO          ",                               // 0x0800
  "EfiMemoryMappedIOPortSpace ",                               // 0x1000
  "EfiPalCode                 ",                               // 0x2000
  "EfiMaxMemoryType           "
};

static
VOID
ThermalFailureShutdown (
  VOID
  )
{
  EFI_STATUS  Status = EFI_SUCCESS;
  EFI_EVENT   TimerEvent; // Should set to a value
  UINTN       index;
  UINT32      WaitTime = PcdGet32 (PcdShutdownGraphicDisplayTime);

  // Display the too hot picture
  Status = DisplayBootGraphic (BG_CRITICAL_OVER_TEMP);
  if (EFI_ERROR (Status) != FALSE) {
    DEBUG ((DEBUG_ERROR, "%a Unabled to set graphics - %r\n", __FUNCTION__, Status));
  }

  // Wait a few seconds

  // Create an event
  Status = gBS->CreateEvent (EVT_TIMER, 0, NULL, NULL, &TimerEvent);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Create Event failed. %r\n", Status));
  }

  // Set timer using the event
  gBS->SetTimer (TimerEvent, TimerRelative, WaitTime);

  // Wait for event to fire
  Status = gBS->WaitForEvent (1, &TimerEvent, &index);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Wait for Event failed. %r\n", Status));
  }

  gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);
}

static
VOID
PowerFailureShutdown (
  VOID
  )
{
  EFI_STATUS  Status = EFI_SUCCESS;
  EFI_EVENT   TimerEvent; // Should set to a value
  UINTN       index;
  UINT32      WaitTime = PcdGet32 (PcdShutdownGraphicDisplayTime);

  // Display the low battery picture

  DEBUG ((DEBUG_INFO, "Fetch the display picture.\n"));

  Status = DisplayBootGraphic (BG_CRITICAL_LOW_BATTERY);
  if (EFI_ERROR (Status) != FALSE) {
    DEBUG ((DEBUG_ERROR, "%a Unabled to set graphics - %r\n", __FUNCTION__, Status));
  }

  // Wait a few seconds
  // Create an event
  Status = gBS->CreateEvent (EVT_TIMER, 0, NULL, NULL, &TimerEvent);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Create Event failed. %r\n", Status));
  }

  // Set timer using the event
  gBS->SetTimer (TimerEvent, TimerRelative, WaitTime);

  // Wait for event to fire
  Status = gBS->WaitForEvent (1, &TimerEvent, &index);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Wait for Event failed. %r\n", Status));
  }

  gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);
}

static
EFI_STATUS
MsPreBootChecks (
  VOID
  )
{
  EFI_STATUS  Status      = EFI_SUCCESS;
  EFI_STATUS  WaitStatus  = EFI_SUCCESS;
  BOOLEAN     ThermalGood = TRUE;
  BOOLEAN     PowerGood   = TRUE;
  INT32       RetryCount  = PcdGet32 (PcdPowerAndThermalRetries);

  EFI_EVENT  TimerEvent = NULL;
  UINTN      index;
  UINT32     WaitTime = PcdGet32 (PcdThermalControlRetryWait);

  UINT32  ThermalFailureCount = 1;

  // Create an event

  DEBUG ((DEBUG_INFO, "Inside MsPrebootchecks\n"));

  Status = gBS->CreateEvent (EVT_TIMER, 0, NULL, NULL, &TimerEvent);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Create Event failed. %r\n", Status));
    goto CleanUp;
  }

  do {
    // Check to see if the Power situation is good

    DEBUG ((DEBUG_INFO, "SystemPowerCheck\n"));

    Status = SystemPowerCheck (PowerCaseBoot, &PowerGood);

    DEBUG ((DEBUG_INFO, "SystemPowerCheck %r\n", Status));

    if ((!EFI_ERROR (Status)) && (!PowerGood)) {
      DEBUG ((DEBUG_INFO, "SystemPowerMitigate(Boot)\n"));

      Status = SystemPowerMitigate (PowerCaseBoot);
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_INFO, "SystemPowerMitigate(Boot) failed - %r.  Shutdown now\n", Status));

        PowerGood = FALSE;
        goto CleanUp;
      }

      // There should be enough power to boot so fall through to next test.
      // Thermal mitigation may burn battery so we will check power once
      // more before booting.
    } else {
      // change - error retrieving power state should not stop boot
      PowerGood = TRUE;
    }

    // Check to see if the thermal situation is good

    Status = SystemThermalCheck (ThermalCaseBoot, &ThermalGood);

    if ((!EFI_ERROR (Status)) && (!ThermalGood)) {
      if (1 == ThermalFailureCount) {
        // Set active cooling event

        DEBUG ((DEBUG_WARN, "MsPreBootChecks: Thermal mitgation has been started\n"));
      }

      if (2 == ThermalFailureCount) {
        // Set passive cooling event
      }

      if (ThermalFailureCount < 3) {
        ThermalFailureCount++;
      }

      // Wait for cooling to have an effect but not so long we completely
      // drain the battery. ToDo: should consider adding some UI to let the
      // user know what is going on.

      if (RetryCount > 0) {
        // Set timer using the event
        gBS->SetTimer (TimerEvent, TimerRelative, WaitTime);

        // Wait for event to fire
        WaitStatus = gBS->WaitForEvent (1, &TimerEvent, &index);
        if (EFI_ERROR (WaitStatus)) {
          DEBUG ((DEBUG_ERROR, "MsPreBootChecks: WaitForEvent failed. %r\n", Status));
        }
      }
    } else {
      // change - error retrieving thermal should not stop boot
      ThermalGood = TRUE;
    }
  } while ((RetryCount-- > 0) && ((!ThermalGood) || (!PowerGood)));

CleanUp:

  if (TimerEvent != NULL) {
    gBS->CloseEvent (TimerEvent);
  }

  if (!ThermalGood) {
    DEBUG ((DEBUG_ERROR, "MsPreBootChecks failed when calling Thermal Good function. %r\n", Status));
    LogTelemetry (TRUE, NULL, EFI_COMPUTING_UNIT_HOST_PROCESSOR | EFI_CU_HP_EC_THERMAL, NULL, NULL, 0, 0);
    ThermalFailureShutdown ();    // Should never return from this function
  }

  if (!PowerGood) {
    DEBUG ((DEBUG_ERROR, "MsPreBootChecks failed when calling Power Good function. %r\n", Status));
    LogTelemetry (TRUE, NULL, EFI_COMPUTING_UNIT_HOST_PROCESSOR | EFI_CU_HP_EC_LOW_VOLTAGE, NULL, NULL, 0, 0);
    PowerFailureShutdown ();    // Should never return from this function
  }

  return Status;
}

/**
  Lock the required boot variables if LockBootOrder is enabled
*/
static
VOID
BdsBootLockBootVariables (
  VOID
  )
{
  EFI_STATUS                      Status;
  BOOLEAN                         EnableBootOrderLock = FALSE;
  EDKII_VARIABLE_POLICY_PROTOCOL  *VarPolicyProtocol  = NULL;
  UINT16                          *BootOrder;
  UINTN                           BootOrderSize;
  CHAR16                          OptionName[sizeof ("Boot####")];
  UINTN                           i;
  static BOOLEAN                  AlreadyLocked = FALSE;

  if (AlreadyLocked) {
    // This can happen as we may call ready to boot a number of times;
    return;
  }

  Status = GetBootManagerSetting (
             DFCI_SETTING_ID__BOOT_ORDER_LOCK,
             &EnableBootOrderLock
             );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a Unable to get BootOrderLock setting\n", __FUNCTION__));
    return;
  }

  if (!EnableBootOrderLock) {
    DEBUG ((DEBUG_INFO, "%a - BootOrder is not locked\n", __FUNCTION__));
    return;
  }

  Status = gBS->LocateProtocol (&gEdkiiVariablePolicyProtocolGuid, NULL, (VOID **)&VarPolicyProtocol);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a - Failed to locate var policy protocol (%r).  Can't lock variables\n", __FUNCTION__, Status));
    return;
  }

  Status = RegisterBasicVariablePolicy (
             VarPolicyProtocol,
             &gEfiGlobalVariableGuid,
             EFI_BOOT_ORDER_VARIABLE_NAME,
             VARIABLE_POLICY_NO_MIN_SIZE,
             VARIABLE_POLICY_NO_MAX_SIZE,
             VARIABLE_POLICY_NO_MUST_ATTR,
             VARIABLE_POLICY_NO_CANT_ATTR,
             VARIABLE_POLICY_TYPE_LOCK_NOW
             );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Unable to lock BootOrder. Code=%r\n", Status));
  } else {
    DEBUG ((DEBUG_INFO, "Variable BootOrder locked\n"));
  }

  // Delete BootNext as a locked BootNext is a bad thing
  Status = gRT->SetVariable (
                  EFI_BOOT_NEXT_VARIABLE_NAME,
                  &gEfiGlobalVariableGuid,
                  0,
                  0,
                  NULL
                  );
  DEBUG ((DEBUG_INFO, "Status from deleting BootNext prior to lock. Code=%r\n", Status));

  Status = RegisterBasicVariablePolicy (
             VarPolicyProtocol,
             &gEfiGlobalVariableGuid,
             EFI_BOOT_NEXT_VARIABLE_NAME,
             VARIABLE_POLICY_NO_MIN_SIZE,
             VARIABLE_POLICY_NO_MAX_SIZE,
             VARIABLE_POLICY_NO_MUST_ATTR,
             VARIABLE_POLICY_NO_CANT_ATTR,
             VARIABLE_POLICY_TYPE_LOCK_NOW
             );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Unable to lock BootNext. Code=%r\n", Status));
  } else {
    DEBUG ((DEBUG_INFO, "Variable BootNext locked\n"));
  }

  GetVariable2 (
    L"BootOrder",
    &gEfiGlobalVariableGuid,
    (VOID **)&BootOrder,
    &BootOrderSize
    );
  if (BootOrder == NULL) {
    DEBUG ((DEBUG_ERROR, "%a - Failed to locate BootOrder (%r).  Can't lock Boot####\n", __FUNCTION__, Status));
    return;
  }

  for (i = 0; i < (BootOrderSize / sizeof (UINT16)); i++) {
    UnicodeSPrint (OptionName, sizeof (OptionName), L"Boot%04x", BootOrder[i]);
    Status = RegisterBasicVariablePolicy (
               VarPolicyProtocol,
               &gEfiGlobalVariableGuid,
               OptionName,
               VARIABLE_POLICY_NO_MIN_SIZE,
               VARIABLE_POLICY_NO_MAX_SIZE,
               VARIABLE_POLICY_NO_MUST_ATTR,
               VARIABLE_POLICY_NO_CANT_ATTR,
               VARIABLE_POLICY_TYPE_LOCK_NOW
               );
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "Unable to lock %s. Code=%r\n", OptionName, Status));
    } else {
      DEBUG ((DEBUG_INFO, "Variable %s locked\n", OptionName));
    }
  }
}

/**
 * Print Memory Map
 *
 * @return VOID
 */
static
VOID
PrintMemoryMap (
  )
{
  if (PcdGet8 (PcdEnableMemMapOutput)) {
    EFI_STATUS             Status;
    UINTN                  MemoryMapSize = 0;
    EFI_MEMORY_DESCRIPTOR  *MemoryMap    = NULL;
    VOID                   *p;
    CHAR8                  *Entry;
    UINTN                  MapKey;
    UINTN                  DescriptorSize;
    UINT32                 DescriptorVersion;
    UINTN                  Count;
    UINTN                  i;

    Status = gBS->GetMemoryMap (&MemoryMapSize, MemoryMap, &MapKey, &DescriptorSize, &DescriptorVersion);
    if (Status == EFI_BUFFER_TOO_SMALL) {
      MemoryMap = AllocatePool (MemoryMapSize + (sizeof (EFI_MEMORY_DESCRIPTOR) * 2));
      p         = (VOID *)MemoryMap; // Save for FreePool
      if (MemoryMap != NULL) {
        Status = gBS->GetMemoryMap (&MemoryMapSize, MemoryMap, &MapKey, &DescriptorSize, &DescriptorVersion);
        Entry  = (CHAR8 *)MemoryMap;
        if (Status == EFI_SUCCESS) {
          Count = MemoryMapSize / DescriptorSize;
          for (i = 0; i < Count; i++) {
            MemoryMap = (EFI_MEMORY_DESCRIPTOR *)Entry;
            if (MemoryMap->Type <= EfiMaxMemoryType) {
              if (((1 << MemoryMap->Type) & PcdGet32 (PcdEnableMemMapTypes)) != 0) {
                DEBUG ((DEBUG_INFO, "%a at %p for %d pages\n", mMemoryType[MemoryMap->Type], MemoryMap->PhysicalStart, MemoryMap->NumberOfPages));
                if (PcdGet8 (PcdEnableMemMapDumpOutput)) {
                  DUMP_HEX (DEBUG_INFO, 0, (CHAR8 *)MemoryMap->PhysicalStart, 48, "");
                }
              }
            } else {
              DEBUG ((DEBUG_ERROR, "Invalid memory type - %x\n", MemoryMap->Type));
            }

            Entry += DescriptorSize;
          }
        }

        FreePool (p);
      }
    }
  }
}

/**
  Check if current BootCurrent variable is internal shell boot option.

  @retval  TRUE         BootCurrent is internal shell.
  @retval  FALSE        BootCurrent is not internal shell.
**/
static
BOOLEAN
BootCurrentIsInternalShell (
  VOID
  )
{
  UINTN                     VarSize;
  UINT16                    BootCurrent;
  CHAR16                    BootOptionName[16];
  UINT8                     *BootOption;
  UINT8                     *Ptr;
  BOOLEAN                   Result;
  EFI_STATUS                Status;
  EFI_DEVICE_PATH_PROTOCOL  *TempDevicePath;
  EFI_DEVICE_PATH_PROTOCOL  *LastDeviceNode;
  EFI_GUID                  *GuidPoint;

  BootOption = NULL;
  Result     = FALSE;

  //
  // Get BootCurrent variable
  //
  VarSize = sizeof (UINT16);
  Status  = gRT->GetVariable (
                   L"BootCurrent",
                   &gEfiGlobalVariableGuid,
                   NULL,
                   &VarSize,
                   &BootCurrent
                   );
  if (EFI_ERROR (Status)) {
    return FALSE;
  }

  //
  // Create boot option Bootxxxx from BootCurrent
  //
  UnicodeSPrint (BootOptionName, sizeof (BootOptionName), L"Boot%04x", BootCurrent);

  GetEfiGlobalVariable2 (BootOptionName, (VOID **)&BootOption, &VarSize);

  if ((BootOption == NULL) || (VarSize == 0)) {
    return FALSE;
  }

  Ptr            = BootOption;
  Ptr           += sizeof (UINT32);
  Ptr           += sizeof (UINT16);
  Ptr           += StrSize ((CHAR16 *)Ptr);
  TempDevicePath = (EFI_DEVICE_PATH_PROTOCOL *)Ptr;
  LastDeviceNode = TempDevicePath;
  while (!IsDevicePathEnd (TempDevicePath)) {
    LastDeviceNode = TempDevicePath;
    TempDevicePath = NextDevicePathNode (TempDevicePath);
  }

  GuidPoint = EfiGetNameGuidFromFwVolDevicePathNode (
                (MEDIA_FW_VOL_FILEPATH_DEVICE_PATH *)LastDeviceNode
                );
  if ((GuidPoint != NULL) &&
      ((CompareGuid (GuidPoint, PcdGetPtr (PcdShellFile))) ||
       (CompareGuid (GuidPoint, &gUefiShellFileGuid)))
      )
  {
    //
    // if this option is internal shell, return TRUE
    //
    Result = TRUE;
  }

  if (BootOption != NULL) {
    FreePool (BootOption);
    BootOption = NULL;
  }

  return Result;
}

STATIC
BOOLEAN
BootCurrentIsAuroraBios (
  VOID
  )
{
  UINTN                     VarSize;
  UINT16                    BootCurrent;
  CHAR16                    BootOptionName[16];
  UINT8                     *BootOption;
  UINT8                     *Ptr;
  BOOLEAN                   Result;
  EFI_STATUS                Status;
  EFI_DEVICE_PATH_PROTOCOL  *TempDevicePath;
  EFI_DEVICE_PATH_PROTOCOL  *LastDeviceNode;
  EFI_GUID                  *GuidPoint;
  CONST EFI_GUID            *MenuGuid;

  BootOption = NULL;
  Result     = FALSE;
  MenuGuid   = (CONST EFI_GUID *)PcdGetPtr (PcdBootManagerMenuFile);
  if (MenuGuid == NULL) {
    return FALSE;
  }

  VarSize = sizeof (UINT16);
  Status  = gRT->GetVariable (
                   L"BootCurrent",
                   &gEfiGlobalVariableGuid,
                   NULL,
                   &VarSize,
                   &BootCurrent
                   );
  if (EFI_ERROR (Status)) {
    return FALSE;
  }

  UnicodeSPrint (BootOptionName, sizeof (BootOptionName), L"Boot%04x", BootCurrent);
  GetEfiGlobalVariable2 (BootOptionName, (VOID **)&BootOption, &VarSize);
  if ((BootOption == NULL) || (VarSize == 0)) {
    return FALSE;
  }

  Ptr            = BootOption;
  Ptr           += sizeof (UINT32);
  Ptr           += sizeof (UINT16);
  Ptr           += StrSize ((CHAR16 *)Ptr);
  TempDevicePath = (EFI_DEVICE_PATH_PROTOCOL *)Ptr;
  LastDeviceNode = TempDevicePath;
  while (!IsDevicePathEnd (TempDevicePath)) {
    LastDeviceNode = TempDevicePath;
    TempDevicePath = NextDevicePathNode (TempDevicePath);
  }

  GuidPoint = EfiGetNameGuidFromFwVolDevicePathNode (
                (MEDIA_FW_VOL_FILEPATH_DEVICE_PATH *)LastDeviceNode
                );
  if ((GuidPoint != NULL) && CompareGuid (GuidPoint, MenuGuid)) {
    Result = TRUE;
  }

  FreePool (BootOption);
  return Result;
}

/**
Pre ready to boot callback to lock bds variables.

@param  Event                 Event whose notification function is being invoked.
@param  Context               The pointer to the notification function's context,
which is implementation-dependent.
**/
static
VOID
EFIAPI
PreReadyToBoot (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  BdsBootLockBootVariables ();

  gBS->CloseEvent (Event);
  return;
}

/**
Post ready to boot callback to print memory map, and update FACS hardware signature.
For booting the internal shell, set the video resolution to low.

@param  Event                 Event whose notification function is being invoked.
@param  Context               The pointer to the notification function's context,
which is implementation-dependent.
**/
static
VOID
EFIAPI
PostReadyToBoot (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  BOOLEAN         StartNetworkStack = FALSE;
  EFI_STATUS      Status;
  static BOOLEAN  FirstPass = TRUE;

  if (BootCurrentIsInternalShell ()) {
    //
    // This ConnectAll is what stalls J704 (attempt 30/31). BDS has already
    // committed to booting the Shell and signalled ReadyToBoot by the time we get
    // here, so binding every driver to every handle walks into
    // XhciDxe -> UsbBusDxe -> UsbRootHubInit and never comes back -- the Shell
    // image is never started, and the log stops mid-ReadyToBoot looking as though
    // BDS never attempted a boot option at all.
    //
    // Skipping it costs the Shell a populated mapping table (it sees only what is
    // already connected) and buys a live console to debug USB from: `connect -r`
    // at the Shell prompt reproduces the stall interactively.
    //
    if (PcdGetBool (PcdAppleConnectAllForInternalShell)) {
      EfiBootManagerConnectAll ();
    } else {
      DEBUG ((
        DEBUG_INFO,
        "%a: skipping ConnectAll for internal Shell "
        "(PcdAppleConnectAllForInternalShell=FALSE)\n",
        __FUNCTION__
        ));
    }

    if (PcdGetBool (PcdLowResolutionInternalShell)) {
      Status = SetGraphicsConsoleMode (GCM_LOW_RES);
      if (EFI_ERROR (Status) != FALSE) {
        DEBUG ((DEBUG_ERROR, "%a Unable to set console mode - %r\n", __FUNCTION__, Status));
      }
    }
  }

  if (FirstPass) {
    FirstPass = FALSE;
    Status    = GetBootManagerSetting (
                  DFCI_SETTING_ID__START_NETWORK,
                  &StartNetworkStack
                  );
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "%a Unable to get Start Network setting\n", __FUNCTION__));
    } else {
      if (StartNetworkStack) {
        DEBUG ((DEBUG_INFO, "%a - Starting the network stack\n", __FUNCTION__));
        // This will unblock the network stack.
        StartNetworking ();

        // ConnectAll - Convert to ConnetLess in phase 2 (Work Item 1544)
        EfiBootManagerConnectAll ();
      }
    }

    PrintMemoryMap ();
  }

  if (!BootCurrentIsInternalShell () && !BootCurrentIsAuroraBios ()) {
    AuroraApplyVirtualizationPolicy ();
    AuroraApplyHardwareAndAcpiPolicies ();
  }

  return;
}

/**
 * Constructor   - This runs when BdsDxe is loaded, before BdsArch protocol is published
 *
 * @return EFI_STATUS
 */
EFI_STATUS
EFIAPI
DeviceBootManagerConstructor (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  // Install Pre-ReadyToBoot callback to note when the variables need to be locked
  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  PreReadyToBoot,
                  NULL,
                  &gEfiEventPreReadyToBootGuid,
                  &mPreReadyToBootEvent
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "ERROR [BDS]: Failed to register OnReadyToBoot (%r).\r\n", Status));
  }

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  PostReadyToBoot,
                  NULL,
                  &gEfiEventAfterReadyToBootGuid,
                  &mPostReadyToBootEvent
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "ERROR [BDS]: Failed to register OnReadyToBoot (%r).\r\n", Status));
  }

  // Constructor MUST return EFI_SUCCESS as a failure can result in an unusable system
  return EFI_SUCCESS;
}

/**
  OnDemandConInConnect
 */
EFI_DEVICE_PATH_PROTOCOL **
EFIAPI
DeviceBootManagerOnDemandConInConnect (
  VOID
  )
{
  return GetPlatformConnectOnConInList ();
}

/**
  Do the device specific action at start of BdsEntry (callback into BdsArch from DXE Dispatcher)
**/
VOID
EFIAPI
DeviceBootManagerBdsEntry (
  VOID
  )
{
  EfiEventGroupSignal (&gMsStartOfBdsNotifyGuid);

  UpdateRebootReason ();
}

//
// Byte-for-byte copy of MsCorePkg's mUsbClassKeyboardDevicePath
// (Common/MU/MsCorePkg/Library/PlatformBootManagerLib/BdsPlatform.c:13). Its
// declaration lives in that library's private BdsPlatform.h, so it cannot be
// included from here -- the layout is duplicated instead. Keep the two in step:
// EfiBootManagerUpdateConsoleVariable matches on the device path bytes, so any
// divergence silently turns the removal below into a no-op.
//
#define APPLE_USB_CLASS_HID          3
#define APPLE_USB_SUBCLASS_BOOT      1
#define APPLE_USB_PROTOCOL_KEYBOARD  1

typedef struct {
  USB_CLASS_DEVICE_PATH       UsbClass;
  EFI_DEVICE_PATH_PROTOCOL    End;
} APPLE_USB_CLASS_FORMAT_DEVICE_PATH;

STATIC APPLE_USB_CLASS_FORMAT_DEVICE_PATH  mUsbClassKeyboardDevicePath = {
  {
    {
      MESSAGING_DEVICE_PATH,
      MSG_USB_CLASS_DP,
      {
        (UINT8)(sizeof (USB_CLASS_DEVICE_PATH)),
        (UINT8)((sizeof (USB_CLASS_DEVICE_PATH)) >> 8)
      }
    },
    0xffff,                      // VendorId  (any)
    0xffff,                      // ProductId (any)
    APPLE_USB_CLASS_HID,
    APPLE_USB_SUBCLASS_BOOT,
    APPLE_USB_PROTOCOL_KEYBOARD
  },
  {
    END_DEVICE_PATH_TYPE,
    END_ENTIRE_DEVICE_PATH_SUBTYPE,
    { END_DEVICE_PATH_LENGTH, 0 }
  }
};

/**
  Drop the USB class keyboard short-form path from ConIn.

  PlatformBootManagerBeforeConsole appends it unconditionally, a few lines
  before it calls DeviceBootManagerBeforeConsole, so this runs late enough to
  undo it and early enough that nothing has tried to connect ConIn yet.

  On J704 the only keyboard is internal (MTP over dockchannel, no UEFI driver
  yet), so the path can never resolve. What it does instead is make the console
  depend on USB: connecting ConIn walks NonDiscoverablePciDeviceStart ->
  XhciDxe -> UsbBusDxe -> UsbRootHubInit, which currently stalls, and BDS never
  reaches a boot option. Removing it leaves XhciDxe registered and bindable --
  USB media can still be connected explicitly from the Shell with `connect -r`.
**/
STATIC
VOID
RemoveUsbKeyboardFromConIn (
  VOID
  )
{
  EFI_STATUS  Status;

  Status = EfiBootManagerUpdateConsoleVariable (
             ConIn,
             NULL,
             (EFI_DEVICE_PATH_PROTOCOL *)&mUsbClassKeyboardDevicePath
             );

  DEBUG ((
    DEBUG_INFO,
    "%a: dropped USB keyboard from ConIn - %r\n",
    __FUNCTION__,
    Status
    ));
}

/**
  Dump one console variable as text, and report whether each instance in it can
  actually be connected.

  Added for attempt 33. FW-4 reached the Shell but no keystroke ever arrived, and
  the VUART never received the Shell's *ConOut* output either, while the raw
  DEBUG() stream over the same UART kept working perfectly. That combination says
  the serial console's device path is not resolving to a handle, so neither
  EfiBootManagerConnectConsoleVariable (ConOut) at BdsEntry.c:957 nor the ConIn
  equivalent at BdsEntry.c:77 can tag it -- and BmConsole.c *deletes* instances it
  fails to connect, so the evidence erases itself.

  Printing the variable and the per-instance status is the cheapest way to see
  which of those it is, rather than inferring it from absence.
**/
STATIC
VOID
DumpConsoleVariable (
  IN CONSOLE_TYPE  ConsoleType,
  IN CHAR16        *VarName
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *DevicePath;
  EFI_DEVICE_PATH_PROTOCOL  *Walk;
  EFI_DEVICE_PATH_PROTOCOL  *Instance;
  EFI_STATUS                Status;
  CHAR16                    *Text;
  UINTN                     Size;
  UINTN                     Index;

  DevicePath = NULL;
  GetEfiGlobalVariable2 (VarName, (VOID **)&DevicePath, NULL);

  if (DevicePath == NULL) {
    DEBUG ((DEBUG_ERROR, "CONSOLEDUMP: %s is ABSENT\n", VarName));
    return;
  }

  Text = ConvertDevicePathToText (DevicePath, FALSE, FALSE);
  DEBUG ((DEBUG_ERROR, "CONSOLEDUMP: %s = %s\n", VarName, Text != NULL ? Text : L"<untextable>"));
  if (Text != NULL) {
    FreePool (Text);
  }

  //
  // Walk the instances and report connectability per instance. This is
  // read-only: unlike BmConsole.c it never edits the variable on failure.
  //
  Walk  = DevicePath;
  Index = 0;
  while (Walk != NULL) {
    Instance = GetNextDevicePathInstance (&Walk, &Size);
    if (Instance == NULL) {
      break;
    }

    Status = EfiBootManagerConnectDevicePath (Instance, NULL);
    Text   = ConvertDevicePathToText (Instance, FALSE, FALSE);
    DEBUG ((
      DEBUG_ERROR,
      "CONSOLEDUMP:   %s[%d] connect = %r  <- %s\n",
      VarName,
      Index,
      Status,
      Text != NULL ? Text : L"<untextable>"
      ));
    if (Text != NULL) {
      FreePool (Text);
    }

    FreePool (Instance);
    Index++;
  }

  FreePool (DevicePath);
}

/**
  Do the device specific action before the console is connected.

  Such as:

      Initialize the platform boot order
      Supply Console information

  Returns value from GetPlatformPreffered Console, which will be the handle and device path
  of the device console
**/
STATIC
VOID
AddAppleMtpKeyboardToConIn (
  VOID
  )
{
  APPLE_MTP_CONSOLE_CONTROL_PROTOCOL  *MtpCtrl = NULL;
  EFI_STATUS                          Status;
  #pragma pack(1)
  struct {
    VENDOR_DEVICE_PATH        Vendor;
    EFI_DEVICE_PATH_PROTOCOL  End;
  } MtpDevPath;
  #pragma pack()

  Status = gBS->LocateProtocol (&gAppleMtpConsoleControlProtocolGuid, NULL, (VOID **)&MtpCtrl);
  if (EFI_ERROR (Status) || (MtpCtrl == NULL)) {
    return;
  }

  MtpDevPath.Vendor.Header.Type      = HARDWARE_DEVICE_PATH;
  MtpDevPath.Vendor.Header.SubType   = HW_VENDOR_DP;
  MtpDevPath.Vendor.Header.Length[0] = (UINT8)(sizeof (VENDOR_DEVICE_PATH) & 0xFFu);
  MtpDevPath.Vendor.Header.Length[1] = (UINT8)((sizeof (VENDOR_DEVICE_PATH) >> 8) & 0xFFu);
  CopyGuid (&MtpDevPath.Vendor.Guid, &gAppleMtpConsoleDevicePathGuid);
  MtpDevPath.End.Type      = END_DEVICE_PATH_TYPE;
  MtpDevPath.End.SubType   = END_ENTIRE_DEVICE_PATH_SUBTYPE;
  MtpDevPath.End.Length[0] = END_DEVICE_PATH_LENGTH;
  MtpDevPath.End.Length[1] = 0u;

  Status = EfiBootManagerUpdateConsoleVariable (
             ConIn,
             (EFI_DEVICE_PATH_PROTOCOL *)&MtpDevPath,
             NULL
             );
  DEBUG ((
    DEBUG_INFO,
    "%a: registered Apple MTP keyboard in ConIn - %r\n",
    __FUNCTION__,
    Status
    ));
}

STATIC
VOID
AuroraConnectBlockIoForEsp (
  VOID
  );

STATIC
VOID
AuroraLoadPersistentNvramFromEsp (
  VOID
  )
{
  APPLE_ESP_NVRAM_PROTOCOL  *EspNvram = NULL;
  UINTN                     Restored  = 0;
  EFI_STATUS                Status;

  AuroraConnectBlockIoForEsp ();
  Status = gBS->LocateProtocol (&gAppleEspNvramProtocolGuid, NULL, (VOID **)&EspNvram);
  if (!EFI_ERROR (Status) && (EspNvram != NULL) && (EspNvram->Load != NULL)) {
    Status = EspNvram->Load (EspNvram, &Restored);
    DEBUG ((
      DEBUG_INFO,
      "%a: ESP NVRAM load status=%r restored=%u\n",
      __FUNCTION__,
      Status,
      (UINT32)Restored
      ));
  }
}

STATIC
VOID
AuroraFlushPersistentNvramToEsp (
  VOID
  )
{
  APPLE_ESP_NVRAM_PROTOCOL  *EspNvram = NULL;
  BOOLEAN                   Wrote     = FALSE;

  if (!EFI_ERROR (gBS->LocateProtocol (&gAppleEspNvramProtocolGuid, NULL, (VOID **)&EspNvram)) &&
      (EspNvram != NULL) &&
      (EspNvram->Flush != NULL))
  {
    (VOID)EspNvram->Flush (EspNvram, &Wrote);
  }
}

EFI_HANDLE
EFIAPI
DeviceBootManagerBeforeConsole (
  EFI_DEVICE_PATH_PROTOCOL   **DevicePath,
  BDS_CONSOLE_CONNECT_ENTRY  **PlatformConsoles
  )
{
  EFI_TIME            RtcNow;
  AURORA_BIOS_CONFIG  BiosCfg;
  BOOLEAN             HaveBiosCfg;
  AURORA_KBL_CONTEXT  KblCtx;

  AuroraLoadPersistentNvramFromEsp ();
  HaveBiosCfg = AuroraLoadBiosConfig (&BiosCfg);
  if (HaveBiosCfg) {
    SetDebugPrintErrorLevel (AuroraBiosDebugLevelToMask (BiosCfg.SerialDebugLevel));
    (VOID)PcdSetBoolS (PcdPcieResizableBarSupport, BiosCfg.PcieResizableBar != 0u);
    (VOID)AuroraKblHwInit (&KblCtx, AuroraBiosKblLevelToPwm (BiosCfg.KbdBacklightLevel));
    DEBUG ((
      DEBUG_INIT,
      "%a: AuroraBios v%u policy applied (ReBAR=%u TbtIommu=%u Dbg=%u)\n",
      __FUNCTION__,
      BiosCfg.Version,
      BiosCfg.PcieResizableBar,
      BiosCfg.TbtIommuMode,
      BiosCfg.SerialDebugLevel
      ));
  } else {
    (VOID)PcdSetBoolS (PcdPcieResizableBarSupport, TRUE);
  }

  if ((gRT != NULL) && !EFI_ERROR (gRT->GetTime (&RtcNow, NULL))) {
    DEBUG ((
      DEBUG_INIT,
      "%a: RTC %04u-%02u-%02u %02u:%02u:%02u.%03u (tz=%d dl=%u)\n",
      __FUNCTION__,
      RtcNow.Year,
      RtcNow.Month,
      RtcNow.Day,
      RtcNow.Hour,
      RtcNow.Minute,
      RtcNow.Second,
      RtcNow.Nanosecond / 1000000u,
      (INTN)RtcNow.TimeZone,
      (UINTN)RtcNow.Daylight
      ));
  }

  if (HaveBiosCfg) {
    if (BiosCfg.UsbHidAutoConnect == 0u) {
      RemoveUsbKeyboardFromConIn ();
    } else if (FixedPcdGet32 (PcdAppleSocIdentifier) != 0x8152u) {
      AuroraConnectUsbHostControllers ();
    }
  } else if (!PcdGetBool (PcdAppleConnectUsbKeyboardConsole)) {
    RemoveUsbKeyboardFromConIn ();
  }

  AddAppleMtpKeyboardToConIn ();

  // Bootstrap built-in MTP trackpad for UEFI SimplePointer once NVMe partitions
  // are connected (skipped when FastBoot=1 to minimize boot latency; AuroraBios
  // still activates trackpad on demand if entered).
  if (!HaveBiosCfg || (BiosCfg.FastBoot == 0u)) {
    APPLE_MTP_CONSOLE_CONTROL_PROTOCOL  *MtpCtl = NULL;
    if (!EFI_ERROR (gBS->LocateProtocol (&gAppleMtpConsoleControlProtocolGuid, NULL, (VOID **)&MtpCtl)) &&
        (MtpCtl != NULL) &&
        (MtpCtl->Revision >= 0x00010001u) &&
        (MtpCtl->BootstrapTrackpad != NULL))
    {
      (VOID)MtpCtl->BootstrapTrackpad (MtpCtl);
    }
  }

  MsBootOptionsLibRegisterDefaultBootOptions ();
  *PlatformConsoles = GetPlatformConsoleList ();

  return GetPlatformPreferredConsole (DevicePath);
}

/**
  Do the device specific action after the console is connected.

  Such as:
**/
EFI_DEVICE_PATH_PROTOCOL **
EFIAPI
DeviceBootManagerAfterConsole (
  VOID
  )
{
  EFI_BOOT_MODE       BootMode;
  TPM_PP_PROTOCOL     *TpmPp = NULL;
  EFI_STATUS          Status;
  AURORA_BIOS_CONFIG  BiosCfg;
  BOOLEAN             HaveBiosCfg;
  BOOLEAN             ShowSplash = TRUE;
  BOOLEAN             FastBoot   = FALSE;

  HaveBiosCfg = AuroraLoadBiosConfig (&BiosCfg);
  if (HaveBiosCfg) {
    ShowSplash = (BiosCfg.BootSplashLogo != 0u);
    FastBoot   = (BiosCfg.FastBoot != 0u);
  }

  //
  // Attempt 33 diagnostic. Skip redundant console variable walks when FastBoot=1.
  //
  if (!FastBoot) {
    DumpConsoleVariable (ConIn, L"ConIn");
    DumpConsoleVariable (ConOut, L"ConOut");
  }

  MsPreBootChecks ();

  PlatformPowerLevelCheck ();

  if (ShowSplash) {
    Status = DisplayBootGraphic (BG_SYSTEM_LOGO);
    if (EFI_ERROR (Status) != FALSE) {
      DEBUG ((DEBUG_ERROR, "%a Unabled to set graphics - %r\n", __FUNCTION__, Status));
    }
  } else if (gST->ConOut != NULL) {
    gST->ConOut->ClearScreen (gST->ConOut);
  }

  ConsoleMsgLibDisplaySystemInfoOnConsole ();

  BootMode = GetBootModeHob ();

  if (BootMode != BOOT_ON_FLASH_UPDATE) {
    Status = gBS->LocateProtocol (&gTpmPpProtocolGuid, NULL, (VOID **)&TpmPp);
    if (!EFI_ERROR (Status) && (TpmPp != NULL)) {
      Status = TpmPp->PromptForConfirmation (TpmPp);
      DEBUG ((DEBUG_ERROR, "%a: Unexpected return from Tpm Physical Presence. Code=%r\n", __FUNCTION__, Status));
    }
  }

  return GetPlatformConnectList ();
}

static
VOID
RebootToFrontPage (
  VOID
  )
{
  UINT64      OsIndication;
  EFI_STATUS  Status;

  OsIndication = EFI_OS_INDICATIONS_BOOT_TO_FW_UI;
  Status       = gRT->SetVariable (
                        L"OsIndications",
                        &gEfiGlobalVariableGuid,
                        EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS | EFI_VARIABLE_NON_VOLATILE,
                        sizeof (UINT64),
                        &OsIndication
                        );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Unable to set OsIndications\n"));
  }

  AuroraFlushPersistentNvramToEsp ();

  DEBUG ((DEBUG_INFO, "%a Resetting system.\n", __FUNCTION__));
  gRT->ResetSystem (EfiResetWarm, EFI_SUCCESS, 0, NULL);

  CpuDeadLoop ();
}

/**
ProcessBootCompletion
*/
VOID
EFIAPI
DeviceBootManagerProcessBootCompletion (
  IN EFI_BOOT_MANAGER_LOAD_OPTION  *BootOption
  )
{
  UINTN       BufferSize;
  BOOLEAN     MsBootNext = FALSE;
  EFI_STATUS  Status;
  EFI_STATUS  RestartStatus;

  BufferSize = sizeof (MsBootNext);
  Status     = gRT->GetVariable (
                      L"MsBootNext",
                      &gMsBootMenuFormsetGuid,
                      NULL,
                      &BufferSize,
                      &MsBootNext
                      );
  if (!EFI_ERROR (Status)) {
    Status = gRT->SetVariable (
                    L"MsBootNext",
                    &gMsBootMenuFormsetGuid,
                    EFI_VARIABLE_BOOTSERVICE_ACCESS,
                    0,
                    NULL
                    );
  }

  RestartStatus = BootOption->Status;
  if (OEM_PREVIOUS_SECURITY_VIOLATION == BootOption->Status) {
    RestartStatus = EFI_SECURITY_VIOLATION;
  }

  if (MsBootNext) {
    //
    // Second RebootToFrontPage() call site, deliberately left as a reset.
    //
    // It has the same underlying problem as the one in
    // DeviceBootManagerUnableToBoot() -- the emulated variable store loses
    // OsIndications across the reset, so this does not actually land in
    // FrontPage. It is not an infinite loop though: MsBootNext is cleared just
    // above, so the following boot falls through to UnableToBoot, which now
    // enters the menu directly. The cost is one wasted reset.
    //
    // Not converted to an in-place EfiBootManagerBoot() because this runs from
    // ProcessBootCompletion, i.e. while unwinding a boot attempt that has just
    // returned; re-entering the boot manager from there is a re-entrancy risk
    // that the UnableToBoot path does not have. Revisit together with real
    // variable persistence.
    //
    SetRebootReason (RestartStatus);
    RebootToFrontPage ();    // Reboot to front page
  }

  SetRebootReason (BootOption->Status);
  Status = SetGraphicsConsoleMode (GCM_NATIVE_RES);
  if ((Status == EFI_UNSUPPORTED) && (gST->ConOut != NULL) && (gST->ConOut->Mode != NULL) &&
      (gST->ConOut->Mode->MaxMode > 0))
  {
    UINTN  TargetMode = (UINTN)(gST->ConOut->Mode->MaxMode - 1);
    if ((UINTN)gST->ConOut->Mode->Mode == TargetMode) {
      Status = EFI_SUCCESS;
    } else {
      Status = gST->ConOut->SetMode (gST->ConOut, TargetMode);
    }
  }
  if (EFI_ERROR (Status) != FALSE) {
    DEBUG ((DEBUG_ERROR, "%a Unabled to set console mode - %r\n", __FUNCTION__, Status));
  }

  return;
}

STATIC
UINT32
AuroraBdsCrc32 (
  IN CONST VOID  *Data,
  IN UINTN       Length
  )
{
  CONST UINT8  *Bytes = (CONST UINT8 *)Data;
  UINT32       Crc    = 0xFFFFFFFFu;
  UINTN        I;
  UINTN        Bit;

  for (I = 0; I < Length; I++) {
    Crc ^= (UINT32)Bytes[I];
    for (Bit = 0; Bit < 8; Bit++) {
      Crc = ((Crc & 1u) != 0) ? ((Crc >> 1) ^ 0xEDB88320u) : (Crc >> 1);
    }
  }
  return ~Crc;
}

STATIC
BOOLEAN
AuroraKeyRequestsBios (
  IN CONST EFI_INPUT_KEY  *Key
  )
{
  if (Key->ScanCode == SCAN_F2 || Key->ScanCode == SCAN_F12 ||
      Key->ScanCode == SCAN_DELETE || Key->ScanCode == SCAN_ESC) {
    return TRUE;
  }
  if (Key->UnicodeChar == L'b' || Key->UnicodeChar == L'B') {
    return TRUE;
  }
  return FALSE;
}

STATIC EFI_GUID  mAuroraBdsConfigGuid = AURORA_BIOS_CONFIG_GUID_INIT;

STATIC
BOOLEAN
AuroraM6InBitmapRequestsBios (
  IN CONST UINT8  *Bitmap
  )
{
  // USB HID Keyboard/Keypad usages: F2=0x3B, F12=0x45, Delete=0x4C, Esc=0x29, B=0x05
  STATIC CONST UINT8  Hotkeys[] = { 0x3Bu, 0x45u, 0x4Cu, 0x29u, 0x05u };
  UINTN               I;

  for (I = 0; I < ARRAY_SIZE (Hotkeys); I++) {
    UINT8  U = Hotkeys[I];
    if ((Bitmap[U >> 3] & (UINT8)(1u << (U & 7u))) != 0u) {
      return TRUE;
    }
  }
  return FALSE;
}

STATIC
BOOLEAN
AuroraCheckJ804MailboxHotkey (
  VOID
  )
{
  dt_node_t                        *Chosen;
  CONST UINT8                      *Prop;
  UINTN                           PropLen   = 0;
  UINT64                           Base;
  UINT32                           Size;
  UINT32                           Gsiv;
  UINT32                           Features;
  UINT32                           Version;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Desc;
  EFI_STATUS                       Status;
  UINT32                           Id;
  UINT32                           Ver;
  UINT32                           Iter;
  BOOLEAN                          Requested = FALSE;

  if (FixedPcdGet32 (PcdAppleSocIdentifier) != 0x8152u) {
    return FALSE;
  }

  if (!AuroraIsCarrierHosted (NULL)) {
    return FALSE;
  }

  Chosen = dt_get ("/chosen");
  if (Chosen == NULL) {
    return FALSE;
  }

  Prop = (CONST UINT8 *)dt_node_prop (Chosen, AURORA_M6IN_ADT_PROP, &PropLen);
  if (Prop == NULL || PropLen != AURORA_M6IN_ADT_PROP_SIZE) {
    return FALSE;
  }

  Base     = ReadUnaligned64 ((CONST UINT64 *)(Prop + 0x00u));
  Size     = ReadUnaligned32 ((CONST UINT32 *)(Prop + 0x08u));
  Gsiv     = ReadUnaligned32 ((CONST UINT32 *)(Prop + 0x0Cu));
  Features = ReadUnaligned32 ((CONST UINT32 *)(Prop + 0x10u));
  Version  = ReadUnaligned32 ((CONST UINT32 *)(Prop + 0x14u));

  if (Base != AURORA_M6IN_BASE || Size != AURORA_M6IN_SIZE ||
      Gsiv != AURORA_M6IN_GSIV || Version != AURORA_M6IN_VERSION_MAJOR ||
      (Features & AURORA_M6IN_FEAT_REPORTS) != AURORA_M6IN_FEAT_REPORTS ||
      (Features & ~(AURORA_M6IN_FEAT_REPORTS | AURORA_M6IN_FEAT_OPTIONAL | AURORA_M6IN_FEAT_SOURCES)) != 0u ||
      (Features & AURORA_M6IN_FEAT_SOURCES) == 0u) {
    return FALSE;
  }

  if (gDS == NULL) {
    return FALSE;
  }

  Status = gDS->GetMemorySpaceDescriptor (Base, &Desc);
  if (EFI_ERROR (Status)) {
    return FALSE;
  }

  if (Desc.GcdMemoryType == EfiGcdMemoryTypeNonExistent) {
    Status = gDS->AddMemorySpace (EfiGcdMemoryTypeMemoryMappedIo, Base, Size, EFI_MEMORY_UC);
  } else if (Desc.GcdMemoryType != EfiGcdMemoryTypeMemoryMappedIo ||
             Desc.BaseAddress > Base ||
             Desc.BaseAddress + Desc.Length < Base + Size) {
    return FALSE;
  }

  if (EFI_ERROR (Status) || EFI_ERROR (gDS->SetMemorySpaceAttributes (Base, Size, EFI_MEMORY_UC))) {
    return FALSE;
  }

  Id  = MmioRead32 ((UINTN)(Base + AURORA_M6IN_REG_ID));
  Ver = MmioRead32 ((UINTN)(Base + AURORA_M6IN_REG_VERSION));
  if (Id != AURORA_M6IN_ID_VALUE || (Ver >> 16) != AURORA_M6IN_VERSION_MAJOR) {
    return FALSE;
  }

  // Enable polled mode briefly (0->1 latches live held keys via emit_state)
  MmioWrite32 ((UINTN)(Base + AURORA_M6IN_REG_CTRL), AURORA_M6IN_CTRL_ENABLE | AURORA_M6IN_CTRL_RESET);
  for (Iter = 0; Iter < 8u; Iter++) {
    UINT32  St = MmioRead32 ((UINTN)(Base + AURORA_M6IN_REG_STATUS));
    UINT32  Rl;
    UINT8   Len;
    UINT8   Rid;
    UINT8   Buf[64];
    UINT32  W;
    if ((St & AURORA_M6IN_STATUS_PENDING) == 0u) {
      break;
    }
    Rl  = MmioRead32 ((UINTN)(Base + AURORA_M6IN_REG_REPORT_LEN));
    Len = (UINT8)(Rl & 0xFFu);
    Rid = (UINT8)((Rl >> 8) & 0xFFu);
    if (Len > 0u && Len <= sizeof (Buf)) {
      UINT32  Words = ((UINT32)Len + 3u) / 4u;
      for (W = 0; W < Words; W++) {
        UINT32  Word = MmioRead32 ((UINTN)(Base + AURORA_M6IN_REG_REPORT + W * 4u));
        Buf[W * 4u + 0u] = (UINT8)(Word & 0xFFu);
        Buf[W * 4u + 1u] = (UINT8)((Word >> 8) & 0xFFu);
        Buf[W * 4u + 2u] = (UINT8)((Word >> 16) & 0xFFu);
        Buf[W * 4u + 3u] = (UINT8)((Word >> 24) & 0xFFu);
      }
      if (Rid == AURORA_M6IN_RID_KEYBOARD && Len >= AURORA_M6IN_LEN_KEYBOARD) {
        if (AuroraM6InBitmapRequestsBios (Buf + 2u)) {
          Requested = TRUE;
        }
      }
    }
    MmioWrite32 ((UINTN)(Base + AURORA_M6IN_REG_POP), 1u);
  }

  // Always reset CTRL back to 0 so Windows m6input.sys or AuroraBios starts clean
  MmioWrite32 ((UINTN)(Base + AURORA_M6IN_REG_CTRL), AURORA_M6IN_CTRL_RESET);
  return Requested;
}

STATIC
BOOLEAN
AuroraLoadNvramBiosConfig (
  OUT AURORA_BIOS_CONFIG  *Cfg
  )
{
  AURORA_BIOS_CONFIG  Tmp;
  UINTN               Sz = sizeof (Tmp);

  if (gRT == NULL) {
    return FALSE;
  }
  ZeroMem (&Tmp, sizeof (Tmp));
  if (!EFI_ERROR (gRT->GetVariable (
                         AURORA_BIOS_CONFIG_VAR_NAME,
                         &mAuroraBdsConfigGuid,
                         NULL,
                         &Sz,
                         &Tmp
                         )) &&
      ((Sz == sizeof (Tmp)) || AuroraBiosConfigMigrateV8InPlace (&Tmp, Sz, AuroraBdsCrc32)) &&
      Tmp.Magic == AURORA_BIOS_CONFIG_MAGIC &&
      Tmp.Version == AURORA_BIOS_CONFIG_VERSION &&
      Tmp.Crc32 == AuroraBdsCrc32 (&Tmp, OFFSET_OF (AURORA_BIOS_CONFIG, Crc32))) {
    CopyMem (Cfg, &Tmp, sizeof (Tmp));
    return TRUE;
  }
  return FALSE;
}

STATIC
VOID
AuroraConnectUsbHostControllers (
  VOID
  )
{
  EFI_HANDLE           *Handles = NULL;
  UINTN                Count    = 0;
  UINTN                I;
  EFI_PCI_IO_PROTOCOL  *PciIo;
  UINT8                ClassCode[3];

  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &Count, &Handles)) &&
      (Handles != NULL))
  {
    for (I = 0; I < Count; I++) {
      if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiPciIoProtocolGuid, (VOID **)&PciIo)) ||
          (PciIo == NULL))
      {
        continue;
      }

      if (EFI_ERROR (PciIo->Pci.Read (PciIo, EfiPciIoWidthUint8, PCI_CLASSCODE_OFFSET, sizeof (ClassCode), ClassCode))) {
        continue;
      }

      // Connect USB host controllers (Base=0x0C Serial Bus, Sub=0x03 USB, PI=0x30 xHCI / 0x20 EHCI / 0x10 OHCI / 0x00 UHCI).
      if ((ClassCode[2] == PCI_CLASS_SERIAL) && (ClassCode[1] == PCI_CLASS_SERIAL_USB)) {
        gBS->ConnectController (Handles[I], NULL, NULL, TRUE);
      }
    }

    FreePool (Handles);
  }
}

STATIC
VOID
AuroraConnectBlockIoForEsp (
  VOID
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       I;

  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles)) && Count > 0) {
    for (I = 0; I < Count; I++) {
      gBS->ConnectController (Handles[I], NULL, NULL, TRUE);
    }
    FreePool (Handles);
  }
}

STATIC
BOOLEAN
AuroraScanSimpleFsForBiosConfig (
  OUT AURORA_BIOS_CONFIG  *Cfg
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       I;
  BOOLEAN     Found    = FALSE;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles)) || Count == 0) {
    return FALSE;
  }

  for (I = 0; I < Count && !Found; I++) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs   = NULL;
    EFI_FILE_PROTOCOL                *Root = NULL;
    EFI_FILE_PROTOCOL                *File = NULL;
    AURORA_BIOS_CONFIG               Tmp;
    UINTN                            Sz    = sizeof (Tmp);

    if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs)) || Fs == NULL) {
      continue;
    }
    if (EFI_ERROR (Fs->OpenVolume (Fs, &Root)) || Root == NULL) {
      continue;
    }
    if (!EFI_ERROR (Root->Open (Root, &File, AURORA_BIOS_CONFIG_ESP_PATH, EFI_FILE_MODE_READ, 0)) && File != NULL) {
      ZeroMem (&Tmp, sizeof (Tmp));
      if (!EFI_ERROR (File->Read (File, &Sz, &Tmp)) &&
          ((Sz == sizeof (Tmp)) || AuroraBiosConfigMigrateV8InPlace (&Tmp, Sz, AuroraBdsCrc32)) &&
          Tmp.Magic == AURORA_BIOS_CONFIG_MAGIC &&
          Tmp.Version == AURORA_BIOS_CONFIG_VERSION &&
          Tmp.Crc32 == AuroraBdsCrc32 (&Tmp, OFFSET_OF (AURORA_BIOS_CONFIG, Crc32))) {
        CopyMem (Cfg, &Tmp, sizeof (Tmp));
        Found = TRUE;
      }
      File->Close (File);
    }
    Root->Close (Root);
  }

  FreePool (Handles);
  return Found;
}

STATIC
BOOLEAN
AuroraLoadEspBiosConfig (
  OUT AURORA_BIOS_CONFIG  *Cfg
  )
{
  STATIC BOOLEAN  BlockIoConnected = FALSE;

  if (AuroraScanSimpleFsForBiosConfig (Cfg)) {
    return TRUE;
  }

  if (!BlockIoConnected) {
    BlockIoConnected = TRUE;
    AuroraConnectBlockIoForEsp ();
    if (AuroraScanSimpleFsForBiosConfig (Cfg)) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
BOOLEAN
AuroraLoadBiosConfig (
  OUT AURORA_BIOS_CONFIG  *Cfg
  )
{
  AURORA_BIOS_CONFIG  Tmp;
  UINTN               VarSize = sizeof (Tmp);
  EFI_STATUS          Status;

  // Unify precedence with AuroraBios.c and AuroraCsmUefiHost.c: ESP bios.cfg
  // first, then UEFI NVRAM variable.
  if (AuroraLoadEspBiosConfig (Cfg)) {
    return TRUE;
  }

  ZeroMem (&Tmp, sizeof (Tmp));
  Status = gRT->GetVariable (
                  AURORA_BIOS_CONFIG_VAR_NAME,
                  &mAuroraBiosConfigGuid,
                  NULL,
                  &VarSize,
                  &Tmp
                  );
  if (!EFI_ERROR (Status) &&
      ((VarSize == sizeof (Tmp)) || AuroraBiosConfigMigrateV8InPlace (&Tmp, VarSize, AuroraBdsCrc32)) &&
      Tmp.Magic == AURORA_BIOS_CONFIG_MAGIC &&
      Tmp.Version == AURORA_BIOS_CONFIG_VERSION &&
      Tmp.Crc32 == AuroraBdsCrc32 (&Tmp, OFFSET_OF (AURORA_BIOS_CONFIG, Crc32))) {
    CopyMem (Cfg, &Tmp, sizeof (Tmp));
    return TRUE;
  }

  return FALSE;
}

STATIC
VOID
AuroraStripInstalledMadtGicMsiFrames (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable,
  IN EFI_ACPI_SDT_PROTOCOL    *AcpiSdt
  )
{
  EFI_STATUS                   Status;
  EFI_ACPI_SDT_HEADER          *TableHdr = NULL;
  EFI_ACPI_TABLE_VERSION       Version;
  UINTN                        TableKey  = 0;
  UINTN                        Index;
  UINT8                        *Src;
  UINT8                        *Dst;
  UINTN                        OrigLen;
  UINTN                        ReadOff;
  UINTN                        WriteOff;
  UINT32                       Removed   = 0;
  UINTN                        NewKey    = 0;

  if (AcpiTable == NULL || AcpiSdt == NULL) {
    return;
  }

  for (Index = 0; ; Index++) {
    TableHdr = NULL;
    TableKey = 0;
    Status = AcpiSdt->GetAcpiTable (Index, &TableHdr, &Version, &TableKey);
    if (EFI_ERROR (Status)) {
      return;
    }
    if (TableHdr != NULL && TableHdr->Signature == SIGNATURE_32 ('A', 'P', 'I', 'C')) {
      break;
    }
  }

  OrigLen = TableHdr->Length;
  if (OrigLen < 44u) {
    return;
  }
  Src = (UINT8 *)TableHdr;
  Dst = AllocateCopyPool (OrigLen, Src);
  if (Dst == NULL) {
    return;
  }

  ReadOff  = 44u;
  WriteOff = 44u;
  while (ReadOff + 2u <= OrigLen) {
    UINT8  Type = Src[ReadOff];
    UINT8  Len  = Src[ReadOff + 1u];
    if (Len < 2u || ReadOff + Len > OrigLen) {
      FreePool (Dst);
      return;
    }
    if (Type == 0x0Du) { /* EFI_ACPI_6_3_GIC_MSI_FRAME */
      Removed++;
    } else {
      if (WriteOff != ReadOff) {
        CopyMem (Dst + WriteOff, Src + ReadOff, Len);
      }
      WriteOff += Len;
    }
    ReadOff += Len;
  }

  if (Removed > 0) {
    ((EFI_ACPI_DESCRIPTION_HEADER *)Dst)->Length = (UINT32)WriteOff;
    Status = AcpiTable->UninstallAcpiTable (AcpiTable, TableKey);
    if (!EFI_ERROR (Status)) {
      Status = AcpiTable->InstallAcpiTable (AcpiTable, Dst, WriteOff, &NewKey);
    }
    DEBUG ((
      DEBUG_ERROR,
      "[Bds] AuroraBios Virtualization=Disabled -> stripped %u GICv2m MADT subtable(s) (%u -> %u, %r)\n",
      Removed,
      (UINT32)OrigLen,
      (UINT32)WriteOff,
      Status
      ));
  }

  FreePool (Dst);
}

STATIC
VOID
AuroraSyncAcpiCsrt (
  IN BOOLEAN  WantCsrt
  )
{
  EFI_STATUS                   Status;
  EFI_ACPI_TABLE_PROTOCOL      *AcpiTable = NULL;
  EFI_ACPI_SDT_PROTOCOL        *AcpiSdt   = NULL;
  EFI_ACPI_SDT_HEADER          *TableHdr  = NULL;
  EFI_ACPI_TABLE_VERSION       Version;
  UINTN                        TableKey   = 0;
  UINTN                        Index      = 0;
  BOOLEAN                      HasCsrt    = FALSE;
  UINTN                        CsrtKey    = 0;

  if (FixedPcdGet32 (PcdAppleSocIdentifier) == 0x8152u) {
    //
    // Legacy carrier-only J804 builds omit CPUAcpiTables.inf (no CSRT in FV)
    // and rely on the carrier's emulated GICv3 + GICv2m MSI frame for SDXC.
    // Unified 4-tier J804 builds include T8152FamilyPkg/AcpiTables/CSRT.aslc
    // inside PcdSocAcpiTableStorageFile and participate in CSRT/NV2 sync.
    //
    CONST EFI_GUID  *SocAcpiGuid = (CONST EFI_GUID *)PcdGetPtr (PcdSocAcpiTableStorageFile);
    EFI_HANDLE      *CheckFvs    = NULL;
    UINTN           CheckCount   = 0;
    BOOLEAN         FoundSocAcpi = FALSE;

    if ((SocAcpiGuid != NULL) &&
        !EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiFirmwareVolume2ProtocolGuid, NULL, &CheckCount, &CheckFvs)))
    {
      UINTN  FvI;
      for (FvI = 0; (FvI < CheckCount) && !FoundSocAcpi; FvI++) {
        EFI_FIRMWARE_VOLUME2_PROTOCOL  *Fv = NULL;
        EFI_FV_FILETYPE                Ft;
        EFI_FV_FILE_ATTRIBUTES         Fa;
        UINT32                         Fs;
        UINTN                          Sz = 0;

        if (!EFI_ERROR (gBS->HandleProtocol (CheckFvs[FvI], &gEfiFirmwareVolume2ProtocolGuid, (VOID **)&Fv)) &&
            (Fv != NULL) &&
            !EFI_ERROR (Fv->ReadFile (Fv, SocAcpiGuid, NULL, &Sz, &Ft, &Fa, &Fs)))
        {
          FoundSocAcpi = TRUE;
        }
      }
      if (CheckFvs != NULL) {
        gBS->FreePool (CheckFvs);
      }
    }

    if (!FoundSocAcpi) {
      return;
    }
  }

  Status = gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)&AcpiTable);
  if (EFI_ERROR (Status) || AcpiTable == NULL) {
    return;
  }

  Status = gBS->LocateProtocol (&gEfiAcpiSdtProtocolGuid, NULL, (VOID **)&AcpiSdt);
  if (!EFI_ERROR (Status) && AcpiSdt != NULL) {
    for (Index = 0; ; Index++) {
      TableHdr = NULL;
      TableKey = 0;
      Status = AcpiSdt->GetAcpiTable (Index, &TableHdr, &Version, &TableKey);
      if (EFI_ERROR (Status)) {
        break;
      }
      if (TableHdr != NULL && TableHdr->Signature == SIGNATURE_32 ('C', 'S', 'R', 'T')) {
        HasCsrt = TRUE;
        CsrtKey = TableKey;
        break;
      }
    }
  }

  if (!WantCsrt) {
    if (HasCsrt) {
      Status = AcpiTable->UninstallAcpiTable (AcpiTable, CsrtKey);
      DEBUG ((
        DEBUG_ERROR,
        "[Bds] AuroraBios Virtualization=Enabled -> removed CSRT table for Hyper-V GICv3 (%r)\n",
        Status
        ));
    }
    return;
  }

  AuroraStripInstalledMadtGicMsiFrames (AcpiTable, AcpiSdt);

  if (HasCsrt) {
    return;
  }

  // Load the board or SoC CSRT table from PcdDeviceAcpiTableStorageFile /
  // PcdSocAcpiTableStorageFile and install it so Windows binds
  // HalExtAppleInterruptController (AicHal) to native AIC3.
  {
    EFI_HANDLE      *FvHandles = NULL;
    UINTN           FvCount    = 0;
    UINTN           FvIdx;
    CONST EFI_GUID  *AcpiFileGuids[2] = {
      (CONST EFI_GUID *)PcdGetPtr (PcdDeviceAcpiTableStorageFile),
      (CONST EFI_GUID *)PcdGetPtr (PcdSocAcpiTableStorageFile),
    };
    UINTN           GuidIdx;

    Status = gBS->LocateHandleBuffer (
                    ByProtocol,
                    &gEfiFirmwareVolume2ProtocolGuid,
                    NULL,
                    &FvCount,
                    &FvHandles
                    );
    if (EFI_ERROR (Status) || FvCount == 0 || FvHandles == NULL) {
      return;
    }

    for (GuidIdx = 0; GuidIdx < ARRAY_SIZE (AcpiFileGuids) && !HasCsrt; GuidIdx++) {
      CONST EFI_GUID  *AcpiFileGuid = AcpiFileGuids[GuidIdx];
      if (AcpiFileGuid == NULL) {
        continue;
      }

      for (FvIdx = 0; FvIdx < FvCount && !HasCsrt; FvIdx++) {
        EFI_FIRMWARE_VOLUME2_PROTOCOL  *Fv = NULL;
        UINTN                          Instance;

        if (EFI_ERROR (gBS->HandleProtocol (FvHandles[FvIdx], &gEfiFirmwareVolume2ProtocolGuid, (VOID **)&Fv)) ||
            Fv == NULL) {
          continue;
        }

        for (Instance = 0; ; Instance++) {
          VOID    *Buffer = NULL;
          UINTN   Size    = 0;
          UINT32  Auth    = 0;

          Status = Fv->ReadSection (
                         Fv,
                         AcpiFileGuid,
                         EFI_SECTION_RAW,
                         Instance,
                         &Buffer,
                         &Size,
                         &Auth
                         );
          if (EFI_ERROR (Status) || Buffer == NULL) {
            break;
          }

          if (Size >= sizeof (EFI_ACPI_DESCRIPTION_HEADER)) {
            EFI_ACPI_DESCRIPTION_HEADER  *Hdr = (EFI_ACPI_DESCRIPTION_HEADER *)Buffer;
            if (Hdr->Signature == SIGNATURE_32 ('C', 'S', 'R', 'T')) {
              UINTN       NewKey = 0;
              EFI_STATUS  InstSt = AcpiTable->InstallAcpiTable (AcpiTable, Buffer, Size, &NewKey);
              DEBUG ((
                DEBUG_ERROR,
                "[Bds] AuroraBios Virtualization=Disabled -> installed native AIC3 CSRT table (size=%u, %r)\n",
                (UINT32)Size,
                InstSt
                ));
              HasCsrt = !EFI_ERROR (InstSt);
              FreePool (Buffer);
              break;
            }
          }
          FreePool (Buffer);
        }
      }
    }

    FreePool (FvHandles);
  }
}

STATIC
VOID
AuroraApplyVirtualizationPolicy (
  VOID
  )
{
  AURORA_BIOS_CONFIG  Cfg;
  ARM_HVC_ARGS        Call;
  BOOLEAN             HaveCfg;
  BOOLEAN             Nv2Armed = FALSE;

  ZeroMem (&Call, sizeof (Call));
  Call.Arg0 = AURORA_NV2_CTL_MAGIC;
  Call.Arg1 = AURORA_NV2_CTL_OP_QUERY;
  ArmCallHvc (&Call);
  if (Call.Arg0 == AURORA_NV2_CTL_ACK &&
      (Call.Arg1 & AURORA_NV2_CTL_CAP_ARMED) != 0ULL) {
    Nv2Armed = TRUE;
  }

  HaveCfg = AuroraLoadBiosConfig (&Cfg);
  if (!HaveCfg || Cfg.VirtualizationEnable != 0u) {
    if (Nv2Armed) {
      DEBUG ((DEBUG_ERROR, "[Bds] AuroraBios Virtualization=Enabled -> keeping FEAT_NV2 Virtual EL2\n"));
    }
    AuroraSyncAcpiCsrt (!Nv2Armed);
    return;
  }

  if (Nv2Armed) {
    ZeroMem (&Call, sizeof (Call));
    Call.Arg0 = AURORA_NV2_CTL_MAGIC;
    Call.Arg1 = AURORA_NV2_CTL_OP_DISARM;
    ArmCallHvc (&Call);
    DEBUG ((
      DEBUG_ERROR,
      "[Bds] AuroraBios Virtualization=Disabled -> disarmed FEAT_NV2 (ack=0x%lx rc=%lu)\n",
      (UINT64)Call.Arg0,
      (UINT64)Call.Arg1
      ));
    if (Call.Arg0 == AURORA_NV2_CTL_ACK && Call.Arg1 == 0ULL) {
      Nv2Armed = FALSE;
    }
  } else {
    DEBUG ((DEBUG_ERROR, "[Bds] AuroraBios Virtualization=Disabled (already at EL1)\n"));
  }

  AuroraSyncAcpiCsrt (!Nv2Armed);
}

#define AURORA_G17_PLACEHOLDER(n)  (0xA170000000000000ULL | ((UINT64)(n) << 36))
#define AURORA_G17_DRAM_BASE       0x10000000000ULL
#define AURORA_G17_PHYS_LIMIT      (1ULL << 42)
#define AURORA_G17_SGX_COUNT       6u

STATIC
BOOLEAN
AuroraExtractG17SgxRegions (
  IN  CONST UINT8  *Table,
  IN  UINTN        Length,
  OUT UINT64       Bases[AURORA_G17_SGX_COUNT],
  OUT UINT64       Lengths[AURORA_G17_SGX_COUNT]
  )
{
  UINTN   Off;
  UINT32  DescIdx = 0;

  if ((Table == NULL) || (Length < 36u)) {
    return FALSE;
  }

  for (Off = 36u; Off + 46u <= Length; ) {
    if ((Table[Off] == 0x8Au) && (Table[Off + 1u] == 0x2Bu) &&
        (Table[Off + 2u] == 0x00u) && (Table[Off + 3u] == 0x00u))
    {
      UINT64  MinVal;
      UINT64  LenVal;

      CopyMem (&MinVal, Table + Off + 14u, sizeof (MinVal));
      CopyMem (&LenVal, Table + Off + 38u, sizeof (LenVal));
      if ((DescIdx >= 3u) && (DescIdx < 3u + AURORA_G17_SGX_COUNT)) {
        if ((LenVal == 0ULL) || ((MinVal & 0xFFF0000000000000ULL) == 0xA170000000000000ULL)) {
          return FALSE;
        }
        Bases[DescIdx - 3u]   = MinVal;
        Lengths[DescIdx - 3u] = LenVal;
      }
      DescIdx++;
      Off += 46u;
    } else {
      Off++;
    }
  }

  return (DescIdx >= (3u + AURORA_G17_SGX_COUNT));
}

STATIC
BOOLEAN
AuroraPatchG17QwordPlaceholder (
  IN OUT UINT8   *Table,
  IN     UINTN   Length,
  IN     UINT64  Placeholder,
  IN     UINT64  Base,
  IN     UINT64  Size
  )
{
  UINTN   Off;
  UINT32  Hits = 0;
  UINT64  MaxVal;

  if ((Table == NULL) || (Length < 36u) || (Size == 0ULL)) {
    return FALSE;
  }

  MaxVal = Base + Size - 1ULL;
  for (Off = 36u; Off + 46u <= Length; ) {
    if ((Table[Off] == 0x8Au) && (Table[Off + 1u] == 0x2Bu) &&
        (Table[Off + 2u] == 0x00u) && (Table[Off + 3u] == 0x00u))
    {
      UINT64  MinVal;
      CopyMem (&MinVal, Table + Off + 14u, sizeof (MinVal));
      if (MinVal == Placeholder) {
        CopyMem (Table + Off + 14u, &Base, sizeof (Base));
        CopyMem (Table + Off + 22u, &MaxVal, sizeof (MaxVal));
        CopyMem (Table + Off + 38u, &Size, sizeof (Size));
        Hits++;
      }
      Off += 46u;
    } else {
      Off++;
    }
  }

  return (Hits == 1u);
}

STATIC
BOOLEAN
AuroraLoadDeviceAcpiTableByOemId (
  IN  CONST CHAR8  OemId[8],
  OUT VOID         **OutBuf,
  OUT UINTN        *OutLen
  )
{
  CONST EFI_GUID  *AcpiFileGuid;
  EFI_HANDLE      *FvHandles = NULL;
  UINTN           FvCount    = 0;
  UINTN           I;

  *OutBuf = NULL;
  *OutLen = 0;
  AcpiFileGuid = (CONST EFI_GUID *)PcdGetPtr (PcdDeviceAcpiTableStorageFile);
  if (AcpiFileGuid == NULL) {
    return FALSE;
  }

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiFirmwareVolume2ProtocolGuid, NULL, &FvCount, &FvHandles)) ||
      (FvHandles == NULL))
  {
    return FALSE;
  }

  for (I = 0; I < FvCount; I++) {
    EFI_FIRMWARE_VOLUME2_PROTOCOL  *Fv = NULL;
    UINTN                          Instance;

    if (EFI_ERROR (gBS->HandleProtocol (FvHandles[I], &gEfiFirmwareVolume2ProtocolGuid, (VOID **)&Fv)) || (Fv == NULL)) {
      continue;
    }

    for (Instance = 0; ; Instance++) {
      VOID        *Buffer = NULL;
      UINTN       Size    = 0;
      UINT32      Auth    = 0;
      EFI_STATUS  St;

      St = Fv->ReadSection (Fv, AcpiFileGuid, EFI_SECTION_RAW, Instance, &Buffer, &Size, &Auth);
      if (EFI_ERROR (St)) {
        break;
      }

      if ((Buffer != NULL) && (Size >= sizeof (EFI_ACPI_DESCRIPTION_HEADER))) {
        EFI_ACPI_DESCRIPTION_HEADER  *Hdr = (EFI_ACPI_DESCRIPTION_HEADER *)Buffer;
        if ((Hdr->Signature == EFI_ACPI_6_3_SECONDARY_SYSTEM_DESCRIPTION_TABLE_SIGNATURE) &&
            (CompareMem (&Hdr->OemTableId, OemId, 8) == 0) &&
            (Hdr->Length <= Size))
        {
          *OutBuf = Buffer;
          *OutLen = Hdr->Length;
          FreePool (FvHandles);
          return TRUE;
        }
      }

      if (Buffer != NULL) {
        FreePool (Buffer);
      }
    }
  }

  FreePool (FvHandles);
  return FALSE;
}

STATIC
BOOLEAN
AuroraAllocateJ813GpuPool (
  IN  CONST UINT64  SgxBases[AURORA_G17_SGX_COUNT],
  IN  CONST UINT64  SgxLengths[AURORA_G17_SGX_COUNT],
  OUT UINT64        *OutPoolBase
  )
{
  UINTN                  MapSize = 0;
  UINTN                  MapKey  = 0;
  UINTN                  DescSize = 0;
  UINT32                 DescVer  = 0;
  EFI_MEMORY_DESCRIPTOR  *Map     = NULL;
  EFI_STATUS             Status;
  UINTN                  Off;
  UINT64                 BestBase = 0;

  if (mDynamicJ813GpuPoolBase != 0ULL) {
    *OutPoolBase = mDynamicJ813GpuPoolBase;
    return TRUE;
  }

  Status = gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescSize, &DescVer);
  if ((Status != EFI_BUFFER_TOO_SMALL) || (DescSize == 0)) {
    return FALSE;
  }

  MapSize += DescSize * 4;
  Map = AllocatePool (MapSize);
  if (Map == NULL) {
    return FALSE;
  }

  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVer);
  if (EFI_ERROR (Status)) {
    FreePool (Map);
    return FALSE;
  }

  for (Off = 0; Off + DescSize <= MapSize; Off += DescSize) {
    EFI_MEMORY_DESCRIPTOR  *Desc = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Off);
    UINT64                 Start;
    UINT64                 End;
    UINT64                 Cand;
    UINT32                 S;
    BOOLEAN                Overlap;

    if (Desc->Type != EfiConventionalMemory) {
      continue;
    }

    Start = Desc->PhysicalStart;
    End   = Start + (Desc->NumberOfPages << EFI_PAGE_SHIFT);
    if (End > AURORA_G17_PHYS_LIMIT) {
      End = AURORA_G17_PHYS_LIMIT;
    }
    if ((Start < AURORA_G17_DRAM_BASE) && (End > AURORA_G17_DRAM_BASE)) {
      Start = AURORA_G17_DRAM_BASE;
    }
    if ((End <= Start) || ((End - Start) < AURA_J813_GPU_POOL_SIZE)) {
      continue;
    }

    Cand = (End - AURA_J813_GPU_POOL_SIZE) & ~((UINT64)AURA_J813_GPU_POOL_ALIGNMENT - 1ULL);
    if ((Cand < Start) || (Cand < AURORA_G17_DRAM_BASE)) {
      continue;
    }

    Overlap = FALSE;
    for (S = 0; S < AURORA_G17_SGX_COUNT; S++) {
      if ((Cand < SgxBases[S] + SgxLengths[S]) && (SgxBases[S] < Cand + AURA_J813_GPU_POOL_SIZE)) {
        Overlap = TRUE;
        break;
      }
    }
    if (!Overlap && (Cand > BestBase)) {
      BestBase = Cand;
    }
  }

  FreePool (Map);

  if (BestBase == 0ULL) {
    return FALSE;
  }

  {
    EFI_PHYSICAL_ADDRESS  AllocAddr = BestBase;
    Status = gBS->AllocatePages (
                    AllocateAddress,
                    EfiReservedMemoryType,
                    EFI_SIZE_TO_PAGES (AURA_J813_GPU_POOL_SIZE),
                    &AllocAddr
                    );
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "[Bds] AuroraBios GPU Local Pool dynamic alloc at 0x%lx failed: %r\n", BestBase, Status));
      return FALSE;
    }
    mDynamicJ813GpuPoolBase = AllocAddr;
    *OutPoolBase            = AllocAddr;
    return TRUE;
  }
}

STATIC
VOID
AuroraSyncJ813GpuAndDisplayAcpi (
  IN CONST AURORA_BIOS_CONFIG  *Cfg,
  IN EFI_ACPI_TABLE_PROTOCOL   *AcpiTable,
  IN EFI_ACPI_SDT_PROTOCOL     *AcpiSdt
  )
{
  EFI_ACPI_SDT_HEADER     *TableHdr = NULL;
  EFI_ACPI_TABLE_VERSION  Version;
  UINTN                   TableKey  = 0;
  UINTN                   Index;
  CHAR8                   CurrentOemId[8];
  BOOLEAN                 Found = FALSE;
  UINT64                  SgxBases[AURORA_G17_SGX_COUNT];
  UINT64                  SgxLengths[AURORA_G17_SGX_COUNT];
  CONST CHAR8             *TargetOemId;
  VOID                    *NewTable = NULL;
  UINTN                   NewLen    = 0;
  UINT64                  PoolBase  = 0;
  UINT32                  S;
  UINTN                   NewKey    = 0;
  EFI_STATUS              Status;

  if (FixedPcdGet32 (PcdAppleSocIdentifier) != 0x8142u) {
    return;
  }

  for (Index = 0; ; Index++) {
    TableHdr = NULL;
    TableKey = 0;
    if (EFI_ERROR (AcpiSdt->GetAcpiTable (Index, &TableHdr, &Version, &TableKey))) {
      break;
    }
    if ((TableHdr != NULL) &&
        (TableHdr->Signature == EFI_ACPI_6_3_SECONDARY_SYSTEM_DESCRIPTION_TABLE_SIGNATURE) &&
        ((CompareMem (TableHdr->OemTableId, "AURA817F", 8) == 0) ||
         (CompareMem (TableHdr->OemTableId, "AURA817P", 8) == 0) ||
         (CompareMem (TableHdr->OemTableId, "AURA817G", 8) == 0)))
    {
      CopyMem (CurrentOemId, TableHdr->OemTableId, 8);
      Found = TRUE;
      break;
    }
  }

  if (!Found) {
    return;
  }

  if (Cfg->DirectScanout == 0u) {
    TargetOemId = "AURA817G";
  } else if (Cfg->GpuLocalPoolEnable != 0u) {
    TargetOemId = "AURA817P";
  } else {
    TargetOemId = "AURA817F";
  }

  if (CompareMem (CurrentOemId, TargetOemId, 8) == 0) {
    return;
  }

  if (!AuroraExtractG17SgxRegions ((CONST UINT8 *)TableHdr, TableHdr->Length, SgxBases, SgxLengths)) {
    DEBUG ((DEBUG_ERROR, "[Bds] AuroraBios GPU/Display sync: could not extract 6 SGX descriptors\n"));
    return;
  }

  if (CompareMem (TargetOemId, "AURA817P", 8) == 0) {
    if (!AuroraAllocateJ813GpuPool (SgxBases, SgxLengths, &PoolBase)) {
      DEBUG ((DEBUG_ERROR, "[Bds] AuroraBios GPU Local Pool=Enabled: dynamic 1 GiB reservation unavailable; keeping %.8a\n", CurrentOemId));
      return;
    }
  }

  if (!AuroraLoadDeviceAcpiTableByOemId (TargetOemId, &NewTable, &NewLen)) {
    DEBUG ((DEBUG_ERROR, "[Bds] AuroraBios GPU/Display sync: FV template %.8a not found\n", TargetOemId));
    return;
  }

  for (S = 0; S < AURORA_G17_SGX_COUNT; S++) {
    if (!AuroraPatchG17QwordPlaceholder ((UINT8 *)NewTable, NewLen, AURORA_G17_PLACEHOLDER (S), SgxBases[S], SgxLengths[S])) {
      DEBUG ((DEBUG_ERROR, "[Bds] AuroraBios GPU/Display sync: SGX placeholder %u missing in %.8a\n", S, TargetOemId));
      FreePool (NewTable);
      return;
    }
  }

  if (CompareMem (TargetOemId, "AURA817P", 8) == 0) {
    if (!AuroraPatchG17QwordPlaceholder ((UINT8 *)NewTable, NewLen, AURORA_G17_PLACEHOLDER (AURORA_G17_SGX_COUNT), PoolBase, AURA_J813_GPU_POOL_SIZE)) {
      DEBUG ((DEBUG_ERROR, "[Bds] AuroraBios GPU/Display sync: pool placeholder missing in AURA817P\n"));
      FreePool (NewTable);
      return;
    }
  }

  Status = AcpiTable->UninstallAcpiTable (AcpiTable, TableKey);
  if (!EFI_ERROR (Status)) {
    Status = AcpiTable->InstallAcpiTable (AcpiTable, NewTable, NewLen, &NewKey);
  }
  FreePool (NewTable);

  DEBUG ((
    DEBUG_ERROR,
    "[Bds] AuroraBios GPU/Display policy: swapped %.8a -> %.8a (DirectScanout=%u GpuPool=%u pool=0x%lx, %r)\n",
    CurrentOemId,
    TargetOemId,
    Cfg->DirectScanout,
    Cfg->GpuLocalPoolEnable,
    PoolBase,
    Status
    ));
}

STATIC
VOID
AuroraApplyPerformanceProfileAcpi (
  IN UINT8                    Profile,
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable,
  IN EFI_ACPI_SDT_PROTOCOL    *AcpiSdt
  )
{
  EFI_ACPI_SDT_HEADER     *TableHdr = NULL;
  EFI_ACPI_TABLE_VERSION  Version;
  UINTN                   TableKey  = 0;
  UINTN                   Index;
  UINT16                  TargetPsv;
  UINT16                  TargetEMhz;
  UINT16                  TargetPMhz;

  if (Profile == AURORA_PROFILE_PERFORMANCE) {
    TargetPsv  = 3682u;  // 95 C
    TargetEMhz = 2940u;
    TargetPMhz = 4788u;
  } else if (Profile == AURORA_PROFILE_QUIET) {
    TargetPsv  = 3482u;  // 75 C
    TargetEMhz = 1968u;
    TargetPMhz = 2800u;
  } else {
    TargetPsv  = 3582u;  // 85 C (Balanced)
    TargetEMhz = 2940u;
    TargetPMhz = 4000u;
  }

  for (Index = 0; ;) {
    UINT8    *Copy;
    UINTN    Off;
    UINT32   OrigLen;
    CHAR8    OrigOemId[8];
    UINT32   PsvPatched  = 0;
    UINT32   CppcPatched = 0;
    BOOLEAN  IsDsdt;
    BOOLEAN  IsSens;
    BOOLEAN  Reinstalled = FALSE;

    TableHdr = NULL;
    TableKey = 0;
    if (EFI_ERROR (AcpiSdt->GetAcpiTable (Index, &TableHdr, &Version, &TableKey))) {
      break;
    }
    if ((TableHdr == NULL) || (TableHdr->Length < 44u)) {
      Index++;
      continue;
    }

    IsDsdt = (TableHdr->Signature == EFI_ACPI_6_3_DIFFERENTIATED_SYSTEM_DESCRIPTION_TABLE_SIGNATURE);
    IsSens = ((TableHdr->Signature == EFI_ACPI_6_3_SECONDARY_SYSTEM_DESCRIPTION_TABLE_SIGNATURE) &&
              (CompareMem (TableHdr->OemTableId, "J813SENS", 8) == 0));
    if (!IsDsdt && !IsSens) {
      Index++;
      continue;
    }

    OrigLen = TableHdr->Length;
    CopyMem (OrigOemId, TableHdr->OemTableId, sizeof (OrigOemId));

    Copy = AllocateCopyPool (OrigLen, TableHdr);
    if (Copy == NULL) {
      Index++;
      continue;
    }

    for (Off = 36u; Off + 8u <= OrigLen; Off++) {
      if ((Copy[Off] == 0x08u) &&
          (Copy[Off + 1u] == '_') && (Copy[Off + 2u] == 'P') &&
          (Copy[Off + 3u] == 'S') && (Copy[Off + 4u] == 'V') &&
          (Copy[Off + 5u] == 0x0Bu))
      {
        UINT16  Cur = (UINT16)((UINT16)Copy[Off + 6u] | ((UINT16)Copy[Off + 7u] << 8));
        if ((Cur >= 3300u) && (Cur <= 3800u) && (Cur != TargetPsv)) {
          Copy[Off + 6u] = (UINT8)(TargetPsv & 0xFFu);
          Copy[Off + 7u] = (UINT8)((TargetPsv >> 8) & 0xFFu);
          PsvPatched++;
        }
      }
    }

    if (IsDsdt && (FixedPcdGet32 (PcdAppleSocIdentifier) == 0x8152u)) {
      for (Off = 36u; Off + 20u <= OrigLen; Off++) {
        if ((Copy[Off] == '_') && (Copy[Off + 1u] == 'C') &&
            (Copy[Off + 2u] == 'P') && (Copy[Off + 3u] == 'C'))
        {
          UINTN  ScanEnd = MIN ((UINTN)OrigLen - 10u, Off + 16u);
          UINTN  K;
          for (K = Off + 4u; K < ScanEnd; K++) {
            if ((Copy[K] == 0x0Au) && (Copy[K + 1u] == 0x17u) &&
                (Copy[K + 2u] == 0x0Au) && (Copy[K + 3u] == 0x03u) &&
                (Copy[K + 4u] == 0x0Bu) && (Copy[K + 7u] == 0x0Bu))
            {
              UINT16  Highest = (UINT16)((UINT16)Copy[K + 5u] | ((UINT16)Copy[K + 6u] << 8));
              UINT16  NewMax  = (Highest <= 3200u) ? TargetEMhz : TargetPMhz;
              if (Highest != NewMax) {
                Copy[K + 5u] = (UINT8)(NewMax & 0xFFu);
                Copy[K + 6u] = (UINT8)((NewMax >> 8) & 0xFFu);
                Copy[K + 8u] = (UINT8)(NewMax & 0xFFu);
                Copy[K + 9u] = (UINT8)((NewMax >> 8) & 0xFFu);
                CppcPatched++;
              }
              break;
            }
          }
        }
      }
    }

    if ((PsvPatched > 0u) || (CppcPatched > 0u)) {
      UINTN       NewKey = 0;
      EFI_STATUS  St     = AcpiTable->UninstallAcpiTable (AcpiTable, TableKey);
      if (!EFI_ERROR (St)) {
        Reinstalled = TRUE;
        St          = AcpiTable->InstallAcpiTable (AcpiTable, Copy, OrigLen, &NewKey);
      }
      DEBUG ((
        DEBUG_ERROR,
        "[Bds] AuroraBios PerformanceProfile=%u -> patched _PSV=%u (%u zones) _CPC (%u cores) in %.8a (%r)\n",
        Profile,
        TargetPsv,
        PsvPatched,
        CppcPatched,
        OrigOemId,
        St
        ));
    }

    FreePool (Copy);
    if (!Reinstalled) {
      Index++;
    }
  }
}

STATIC
VOID
AuroraApplyHardwareAndAcpiPolicies (
  VOID
  )
{
  AURORA_BIOS_CONFIG       Cfg;
  EFI_ACPI_TABLE_PROTOCOL  *AcpiTable = NULL;
  EFI_ACPI_SDT_PROTOCOL    *AcpiSdt   = NULL;

  if (!AuroraLoadBiosConfig (&Cfg)) {
    return;
  }

  if (EFI_ERROR (gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)&AcpiTable)) ||
      (AcpiTable == NULL))
  {
    return;
  }

  if (EFI_ERROR (gBS->LocateProtocol (&gEfiAcpiSdtProtocolGuid, NULL, (VOID **)&AcpiSdt)) ||
      (AcpiSdt == NULL))
  {
    return;
  }

  AuroraSyncJ813GpuAndDisplayAcpi (&Cfg, AcpiTable, AcpiSdt);
  AuroraApplyPerformanceProfileAcpi (Cfg.PerformanceProfile, AcpiTable, AcpiSdt);
  (VOID)PcdSetBoolS (PcdPcieResizableBarSupport, Cfg.PcieResizableBar != 0u);
  {
    AURORA_USB4_POLICY_PROTOCOL  *Usb4Policy = NULL;
    if (!EFI_ERROR (gBS->LocateProtocol (&gAuroraUsb4PolicyProtocolGuid, NULL, (VOID **)&Usb4Policy)) &&
        (Usb4Policy != NULL) &&
        (Usb4Policy->UpdatePolicy != NULL))
    {
      (VOID)Usb4Policy->UpdatePolicy (Usb4Policy, Cfg.TbtIommuMode, Cfg.PcieResizableBar);
    }
  }
}

// Compact 5x7 ASCII font (0x20..0x7E) for the platform-agnostic GOP bottom-left boot prompt.
// Drawn directly via Gop->Blt so it never triggers GraphicsConsoleDxe's centered 80x25 box
// and stays anchored cleanly to the bottom-left corner on every Mac panel (notch-safe, HiDPI-aware).
typedef struct {
  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop;
  UINTN                         X;
  UINTN                         Y;
  UINTN                         W;
  UINTN                         H;
  BOOLEAN                       Drawn;
} AURORA_BOOT_BANNER_RECT;

STATIC CONST UINT8  mAuroraBootFont5x7[95][7] = {
  {0x00,0x00,0x00,0x00,0x00,0x00,0x00}, // ' '
  {0x04,0x04,0x04,0x04,0x04,0x00,0x04}, // '!'
  {0x0A,0x0A,0x00,0x00,0x00,0x00,0x00}, // '"'
  {0x0A,0x1F,0x0A,0x0A,0x1F,0x0A,0x00}, // '#'
  {0x04,0x0F,0x14,0x0E,0x05,0x1E,0x04}, // '$'
  {0x18,0x19,0x02,0x04,0x08,0x13,0x03}, // '%'
  {0x08,0x14,0x14,0x08,0x15,0x12,0x0D}, // '&'
  {0x04,0x04,0x00,0x00,0x00,0x00,0x00}, // '\''
  {0x02,0x04,0x08,0x08,0x08,0x04,0x02}, // '('
  {0x08,0x04,0x02,0x02,0x02,0x04,0x08}, // ')'
  {0x00,0x04,0x15,0x0E,0x15,0x04,0x00}, // '*'
  {0x00,0x04,0x04,0x1F,0x04,0x04,0x00}, // '+'
  {0x00,0x00,0x00,0x00,0x04,0x04,0x08}, // ','
  {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}, // '-'
  {0x00,0x00,0x00,0x00,0x00,0x00,0x04}, // '.'
  {0x01,0x01,0x02,0x04,0x08,0x10,0x10}, // '/'
  {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, // '0'
  {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, // '1'
  {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, // '2'
  {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}, // '3'
  {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, // '4'
  {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, // '5'
  {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, // '6'
  {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, // '7'
  {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, // '8'
  {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, // '9'
  {0x00,0x00,0x04,0x00,0x00,0x04,0x00}, // ':'
  {0x00,0x00,0x04,0x00,0x00,0x04,0x08}, // ';'
  {0x02,0x04,0x08,0x10,0x08,0x04,0x02}, // '<'
  {0x00,0x00,0x1F,0x00,0x1F,0x00,0x00}, // '='
  {0x08,0x04,0x02,0x01,0x02,0x04,0x08}, // '>'
  {0x0E,0x11,0x01,0x02,0x04,0x00,0x04}, // '?'
  {0x0E,0x11,0x17,0x15,0x17,0x10,0x0E}, // '@'
  {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, // 'A'
  {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, // 'B'
  {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, // 'C'
  {0x1E,0x11,0x11,0x11,0x11,0x11,0x1E}, // 'D'
  {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, // 'E'
  {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, // 'F'
  {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, // 'G'
  {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, // 'H'
  {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, // 'I'
  {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, // 'J'
  {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, // 'K'
  {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, // 'L'
  {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, // 'M'
  {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, // 'N'
  {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, // 'O'
  {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, // 'P'
  {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, // 'Q'
  {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, // 'R'
  {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, // 'S'
  {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, // 'T'
  {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, // 'U'
  {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, // 'V'
  {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}, // 'W'
  {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, // 'X'
  {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, // 'Y'
  {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, // 'Z'
  {0x0E,0x08,0x08,0x08,0x08,0x08,0x0E}, // '['
  {0x10,0x10,0x08,0x04,0x02,0x01,0x01}, // '\\'
  {0x0E,0x02,0x02,0x02,0x02,0x02,0x0E}, // ']'
  {0x04,0x0A,0x11,0x00,0x00,0x00,0x00}, // '^'
  {0x00,0x00,0x00,0x00,0x00,0x00,0x1F}, // '_'
  {0x08,0x04,0x00,0x00,0x00,0x00,0x00}, // '`'
  {0x00,0x00,0x0E,0x01,0x0F,0x11,0x0F}, // 'a'
  {0x10,0x10,0x1E,0x11,0x11,0x11,0x1E}, // 'b'
  {0x00,0x00,0x0E,0x10,0x10,0x11,0x0E}, // 'c'
  {0x01,0x01,0x0F,0x11,0x11,0x11,0x0F}, // 'd'
  {0x00,0x00,0x0E,0x11,0x1F,0x10,0x0E}, // 'e'
  {0x06,0x08,0x1E,0x08,0x08,0x08,0x08}, // 'f'
  {0x00,0x00,0x0F,0x11,0x0F,0x01,0x0E}, // 'g'
  {0x10,0x10,0x1E,0x11,0x11,0x11,0x11}, // 'h'
  {0x04,0x00,0x0C,0x04,0x04,0x04,0x0E}, // 'i'
  {0x02,0x00,0x06,0x02,0x02,0x12,0x0C}, // 'j'
  {0x10,0x10,0x12,0x14,0x18,0x14,0x12}, // 'k'
  {0x0C,0x04,0x04,0x04,0x04,0x04,0x0E}, // 'l'
  {0x00,0x00,0x1A,0x15,0x15,0x15,0x11}, // 'm'
  {0x00,0x00,0x1E,0x11,0x11,0x11,0x11}, // 'n'
  {0x00,0x00,0x0E,0x11,0x11,0x11,0x0E}, // 'o'
  {0x00,0x00,0x1E,0x11,0x1E,0x10,0x10}, // 'p'
  {0x00,0x00,0x0F,0x11,0x0F,0x01,0x01}, // 'q'
  {0x00,0x00,0x16,0x19,0x10,0x10,0x10}, // 'r'
  {0x00,0x00,0x0F,0x10,0x0E,0x01,0x1E}, // 's'
  {0x08,0x08,0x1E,0x08,0x08,0x09,0x06}, // 't'
  {0x00,0x00,0x11,0x11,0x11,0x13,0x0D}, // 'u'
  {0x00,0x00,0x11,0x11,0x11,0x0A,0x04}, // 'v'
  {0x00,0x00,0x11,0x11,0x15,0x15,0x0A}, // 'w'
  {0x00,0x00,0x11,0x0A,0x04,0x0A,0x11}, // 'x'
  {0x00,0x00,0x11,0x11,0x0F,0x01,0x0E}, // 'y'
  {0x00,0x00,0x1F,0x02,0x04,0x08,0x1F}, // 'z'
  {0x02,0x04,0x04,0x08,0x04,0x04,0x02}, // '{'
  {0x04,0x04,0x04,0x04,0x04,0x04,0x04}, // '|'
  {0x08,0x04,0x04,0x02,0x04,0x04,0x08}, // '}'
  {0x00,0x08,0x15,0x02,0x00,0x00,0x00}  // '~'
};

STATIC
VOID
AuroraDrawBootCornerBanner (
  IN  BOOLEAN                  CsmEnabled,
  IN  UINT8                    UiTheme,
  OUT AURORA_BOOT_BANNER_RECT  *OutRect
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL   *Gop = NULL;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Buf = NULL;
  CONST CHAR8                    *Text;
  UINTN                          TextLen = 0;
  UINTN                          GopW;
  UINTN                          GopH;
  UINTN                          Scale;
  UINTN                          CharStep;
  UINTN                          PadX;
  UINTN                          PadY;
  UINTN                          MarginX;
  UINTN                          MarginY;
  UINTN                          Bw;
  UINTN                          Bh;
  UINTN                          Bx;
  UINTN                          By;
  UINTN                          AccentW;
  UINTN                          Idx;
  UINTN                          Px;
  UINTN                          Py;

  ZeroMem (OutRect, sizeof (*OutRect));
  if (EFI_ERROR (gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop)) ||
      Gop == NULL || Gop->Mode == NULL || Gop->Mode->Info == NULL) {
    return;
  }

  GopW = Gop->Mode->Info->HorizontalResolution;
  GopH = Gop->Mode->Info->VerticalResolution;
  if (GopW < 320 || GopH < 200) {
    return;
  }

  Text = CsmEnabled
           ? "F2 / F12 / DEL: Setup   |   C: CSM x86/x64"
           : "F2 / F12 / DEL: Aurora UEFI Setup";
  while (Text[TextLen] != '\0') {
    TextLen++;
  }

  // Adaptive HiDPI scaling across all Mac displays (Retina 2560x1664 / 3024x1964 / 4K -> 2x, 1080p -> 1x)
  Scale    = (GopW >= 2000u || GopH >= 1300u) ? 2u : 1u;
  CharStep = 6u * Scale;
  PadX     = 14u * Scale;
  PadY     = 9u * Scale;
  MarginX  = 24u * Scale;
  MarginY  = 22u * Scale;
  AccentW  = 3u * Scale;

  Bw = AccentW + TextLen * CharStep + 2u * PadX;
  Bh = 7u * Scale + 2u * PadY;
  if (Bw + 2u * MarginX > GopW) {
    Bw = GopW - 2u * MarginX;
  }
  if (Bh + 2u * MarginY > GopH) {
    return;
  }

  // Strictly anchor to bottom-left corner (clear of center logo AND top camera notch on all Macs)
  Bx = MarginX;
  By = GopH - MarginY - Bh;

  Buf = AllocateZeroPool (Bw * Bh * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (Buf == NULL) {
    return;
  }

  for (Py = 0; Py < Bh; Py++) {
    for (Px = 0; Px < Bw; Px++) {
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *P = &Buf[Py * Bw + Px];
      if (Px < AccentW) {
        if (UiTheme == AURORA_THEME_ORANGE) {
          // Classic Orange left accent bar (#F26522)
          P->Red = 0xF2; P->Green = 0x65; P->Blue = 0x22;
        } else {
          // Aurora logo vertical sunrise-gold (#F5AF72) -> cobalt sapphire (#4764D1) accent bar
          UINTN  T = (Bh > 1u) ? ((Py * 255u) / (Bh - 1u)) : 0u;
          UINTN  Inv = 255u - T;
          P->Red   = (UINT8)((0xF5u * Inv + 0x47u * T) / 255u);
          P->Green = (UINT8)((0xAFu * Inv + 0x64u * T) / 255u);
          P->Blue  = (UINT8)((0x72u * Inv + 0xD1u * T) / 255u);
        }
      } else if (Py == 0 || Py + 1 == Bh || Px + 1 == Bw) {
        if (UiTheme == AURORA_THEME_ORANGE) {
          // Subtle metallic hairline border (#38383E)
          P->Red = 0x38; P->Green = 0x38; P->Blue = 0x3E;
        } else {
          // Sapphire metallic hairline border (#2B4070)
          P->Red = 0x2B; P->Green = 0x40; P->Blue = 0x70;
        }
      } else {
        if (UiTheme == AURORA_THEME_ORANGE) {
          // Obsidian card fill (#121216)
          P->Red = 0x12; P->Green = 0x12; P->Blue = 0x16;
        } else {
          // Midnight obsidian-sapphire fill (#090F1E)
          P->Red = 0x09; P->Green = 0x0F; P->Blue = 0x1E;
        }
      }
    }
  }

  // Render crisp 5x7 glyphs with highlighted key tokens (orange/white) and neutral labels
  for (Idx = 0; Idx < TextLen; Idx++) {
    UINT8  Ch = (UINT8)Text[Idx];
    UINTN  Gx = AccentW + PadX + Idx * CharStep;
    UINTN  Row;
    UINTN  Col;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Fg;

    if (Ch < 0x20u || Ch > 0x7Eu) {
      continue;
    }
    if (Ch == '|') {
      Fg.Red = 0x5A; Fg.Green = 0x5A; Fg.Blue = 0x62; Fg.Reserved = 0;
    } else if (Idx < 14u || (CsmEnabled && Idx == 28u)) {
      // Key hints ("F2 / F12 / DEL" and "C") in crisp bright white
      Fg.Red = 0xFF; Fg.Green = 0xFF; Fg.Blue = 0xFF; Fg.Reserved = 0;
    } else {
      // Labels in clean cool light-gray
      Fg.Red = 0xB8; Fg.Green = 0xBC; Fg.Blue = 0xC6; Fg.Reserved = 0;
    }

    for (Row = 0; Row < 7u; Row++) {
      UINT8  Bits = mAuroraBootFont5x7[Ch - 0x20u][Row];
      for (Col = 0; Col < 5u; Col++) {
        if ((Bits & (1u << (4u - Col))) != 0u) {
          UINTN  Sy;
          UINTN  Sx;
          for (Sy = 0; Sy < Scale; Sy++) {
            UINTN  Dy = PadY + Row * Scale + Sy;
            if (Dy >= Bh) continue;
            for (Sx = 0; Sx < Scale; Sx++) {
              UINTN  Dx = Gx + Col * Scale + Sx;
              if (Dx < Bw) {
                Buf[Dy * Bw + Dx] = Fg;
              }
            }
          }
        }
      }
    }
  }

  if (!EFI_ERROR (Gop->Blt (Gop, Buf, EfiBltBufferToVideo, 0, 0, Bx, By, Bw, Bh, Bw * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL)))) {
    OutRect->Gop   = Gop;
    OutRect->X     = Bx;
    OutRect->Y     = By;
    OutRect->W     = Bw;
    OutRect->H     = Bh;
    OutRect->Drawn = TRUE;
  }

  FreePool (Buf);
}

STATIC
VOID
AuroraDrawCsmPostScreen (
  IN  CONST AURORA_BIOS_CONFIG  *Cfg,
  OUT AURORA_BOOT_BANNER_RECT   *OutRect
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL   *Gop = NULL;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Buf = NULL;
  AURORA_CSM_POST_INFO           Info;
  UINTN                          GopW;
  UINTN                          GopH;
  CONST CHAR8                    *BoardTag  = "AURORA";
  CONST CHAR8                    *ModelTag  = "AppleSilicon";
  UINT32                         RamMiB     = 4096u;
  UINT32                         VcpuCount  = 0u;
  UINT32                         BootMode   = 0u;
  UINT32                         BootOrder  = AURORA_CSM_BOOT_AUTO;
  BOOLEAN                        TsoOn      = TRUE;
  BOOLEAN                        HwMmuOn    = TRUE;
  BOOLEAN                        NicOn      = TRUE;
  BOOLEAN                        PxeOn      = TRUE;
  BOOLEAN                        AudioOn    = TRUE;
  BOOLEAN                        UsbOn      = TRUE;
  CONST CHAR8                    *ModeStr   = "Auto (BIOS/UEFI)";
  CONST CHAR8                    *OrderStr  = "Auto (ISO/USB)";
  CONST CHAR8                    *NetStr    = "e1000/PXE";
  CONST CHAR8                    *IsoStr    = "Auto-Detect ISO";
  dt_node_t                      *Root      = dt_get ("/");

  ZeroMem (OutRect, sizeof (*OutRect));
  ZeroMem (&Info, sizeof (Info));

  if (EFI_ERROR (gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop)) ||
      Gop == NULL || Gop->Mode == NULL || Gop->Mode->Info == NULL) {
    return;
  }

  GopW = Gop->Mode->Info->HorizontalResolution;
  GopH = Gop->Mode->Info->VerticalResolution;
  if (GopW < 640u || GopH < 400u) {
    return;
  }

  if (Root != NULL) {
    UINTN        Len = 0;
    CONST CHAR8  *T  = (CONST CHAR8 *)dt_node_prop (Root, "target-type", &Len);
    if (T != NULL && Len > 0 && T[0] != '\0') {
      BoardTag = T;
    }
    Len = 0;
    T   = (CONST CHAR8 *)dt_node_prop (Root, "model", &Len);
    if (T != NULL && Len > 0 && T[0] != '\0') {
      ModelTag = T;
    }
  }

  if (Cfg != NULL) {
    if (Cfg->CsmRamMiB >= 256u && Cfg->CsmRamMiB <= 4096u) {
      RamMiB = Cfg->CsmRamMiB;
    }
    VcpuCount = Cfg->CsmVcpuCount;
    BootMode  = Cfg->CsmBootMode;
    BootOrder = Cfg->CsmBootDeviceOrder;
    TsoOn     = (Cfg->CsmTsoEnable != 0u);
    HwMmuOn   = (Cfg->CsmHwMmuEnable != 0u);
    NicOn     = (Cfg->CsmNicEnable != 0u);
    PxeOn     = (Cfg->CsmPxeEnable != 0u);
    AudioOn   = (Cfg->CsmAudioEnable != 0u);
    UsbOn     = (Cfg->CsmUsbEnable != 0u);
    if (Cfg->CsmIsoName[0] != '\0') {
      IsoStr = Cfg->CsmIsoName;
    }
  }

  switch (BootMode) {
    case 1u: ModeStr = "Legacy BIOS (INT 13h)"; break;
    case 2u: ModeStr = "UEFI x64 (Class-2)";    break;
    case 3u: ModeStr = "UEFI IA32 (Class-2)";   break;
    default: ModeStr = "Auto (BIOS/UEFI)";      break;
  }

  switch (BootOrder) {
    case AURORA_CSM_BOOT_ISO_FIRST: OrderStr = "ISO First";      break;
    case AURORA_CSM_BOOT_USB_FIRST: OrderStr = "USB First";      break;
    case AURORA_CSM_BOOT_HDD_FIRST: OrderStr = "SATA HDD First"; break;
    case AURORA_CSM_BOOT_PXE:       OrderStr = "PXE Network";    break;
    default:                        OrderStr = "Auto (ISO/USB)"; break;
  }

  if (NicOn && PxeOn) {
    NetStr = "e1000/PXE";
  } else if (NicOn) {
    NetStr = "e1000";
  } else if (PxeOn) {
    NetStr = "PXE";
  } else {
    NetStr = "No-NIC";
  }

  if (Cfg == NULL || Cfg->CsmIsoName[0] == '\0') {
    if (BootOrder == AURORA_CSM_BOOT_PXE) {
      IsoStr = "PXE Network (e1000)";
    } else if (BootOrder == AURORA_CSM_BOOT_USB_FIRST) {
      IsoStr = "USB Drive (Auto)";
    }
  }

  AsciiSPrint (Info.BoardLine, sizeof (Info.BoardLine), "%a-%a V6.0 2026", BoardTag, ModelTag);
  if (VcpuCount > 0u) {
    AsciiSPrint (Info.CpuLine, sizeof (Info.CpuLine), "APPLE SILICON x86-64 JIT (%u vCPU)", VcpuCount);
  } else {
    AsciiSPrint (Info.CpuLine, sizeof (Info.CpuLine), "APPLE SILICON x86-64 JIT (Auto SMP)");
  }
  AsciiSPrint (
    Info.HostBusLine,
    sizeof (Info.HostBusLine),
    ", Host Bus %a/%a",
    TsoOn ? "HW-TSO" : "DMB",
    HwMmuOn ? "EL1" : "SoftTLB"
    );
  Info.RamKiB = RamMiB * 1024u;
  AsciiSPrint (Info.PrimaryMaster, sizeof (Info.PrimaryMaster), "Apple ANS2 NVMe");
  AsciiSPrint (Info.PrimarySlave, sizeof (Info.PrimarySlave), "%a", ModeStr);
  AsciiSPrint (Info.SecondaryMaster, sizeof (Info.SecondaryMaster), "%a", IsoStr);
  AsciiSPrint (
    Info.SecondarySlave,
    sizeof (Info.SecondarySlave),
    "%a + %a",
    TsoOn ? "HW-TSO" : "Soft-TSO",
    HwMmuOn ? "EL1 4K/2M MMU" : "SoftTLB"
    );
  AsciiSPrint (Info.StatusLine1, sizeof (Info.StatusLine1), "Aurora EL2 Hypervisor : Active (TSO + SMP Ready)");
  AsciiSPrint (
    Info.StatusLine2,
    sizeof (Info.StatusLine2),
    "CSM Boot: %a | %a%a%a",
    OrderStr,
    NetStr,
    AudioOn ? " + HDA" : "",
    UsbOn ? " + xHCI" : ""
    );
  AsciiSPrint (Info.BiosIdLine, sizeof (Info.BiosIdLine), "2026-%a-i440FX-AURORA-CSM6-00", BoardTag);
  Info.PromptMode = 0u;

  Buf = AllocatePool (GopW * GopH * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (Buf == NULL) {
    AuroraDrawBootCornerBanner (TRUE, (Cfg != NULL) ? Cfg->UiTheme : AURORA_THEME_AURORA, OutRect);
    return;
  }

  AuroraRenderCsmPostScreen ((unsigned int *)Buf, (unsigned int)GopW, (unsigned int)GopH, (unsigned int)GopW, &Info);
  if (!EFI_ERROR (Gop->Blt (Gop, Buf, EfiBltBufferToVideo, 0, 0, 0, 0, GopW, GopH, GopW * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL)))) {
    OutRect->Gop   = Gop;
    OutRect->X     = 0;
    OutRect->Y     = 0;
    OutRect->W     = GopW;
    OutRect->H     = GopH;
    OutRect->Drawn = TRUE;
  }

  FreePool (Buf);
}

STATIC
VOID
AuroraClearBootCornerBanner (
  IN OUT AURORA_BOOT_BANNER_RECT  *Rect
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Black;

  if (Rect == NULL || !Rect->Drawn || Rect->Gop == NULL) {
    return;
  }
  ZeroMem (&Black, sizeof (Black));
  Rect->Gop->Blt (Rect->Gop, &Black, EfiBltVideoFill, 0, 0, Rect->X, Rect->Y, Rect->W, Rect->H, 0);
  Rect->Drawn = FALSE;
}

STATIC
BOOLEAN
AuroraIsSecureBootEnforced (
  VOID
  )
{
  UINT8       SbVal = 0;
  UINTN       Size  = sizeof (SbVal);
  EFI_STATUS  Status;

  if (gRT == NULL) {
    return FALSE;
  }

  Status = gRT->GetVariable (EFI_SECURE_BOOT_MODE_NAME, &gEfiGlobalVariableGuid, NULL, &Size, &SbVal);
  return (!EFI_ERROR (Status) && (Size == sizeof (SbVal)) && (SbVal == SECURE_BOOT_MODE_ENABLE));
}

STATIC
BOOLEAN
AuroraCheckBiosBootRequest (
  VOID
  )
{
  EFI_INPUT_KEY            Key;
  AURORA_BIOS_CONFIG       Cfg;
  AURORA_BOOT_BANNER_RECT  Banner;
  BOOLEAN                  HaveCfg    = FALSE;
  BOOLEAN                  CsmEnabled = FALSE;
  UINT32                   TimeoutMs  = 0;
  UINT32                   ElapsedMs  = 0;

  // 0. Direct-to-BIOS build flag (e.g. interactive BIOS showcase boot).
  if (FixedPcdGetBool (PcdAuroraBootToBios)) {
    DEBUG ((DEBUG_ERROR, "[Bds] PcdAuroraBootToBios=TRUE -> entering Aurora UEFI Setup\n"));
    return TRUE;
  }

  // Load persistent ESP/NVRAM config first so hotkey behavior respects CsmEnable & BootTimeoutSec.
  HaveCfg = (AuroraLoadEspBiosConfig (&Cfg) || AuroraLoadNvramBiosConfig (&Cfg));
  if (HaveCfg) {
    CsmEnabled = (Cfg.CsmEnable != 0u);
    if (CsmEnabled && AuroraIsSecureBootEnforced ()) {
      DEBUG ((
        DEBUG_ERROR,
        "[Bds] CSM suppressed: UEFI Secure Boot is Enforced (ignoring CsmEnable=1, 'C' hotkey, and CSM target)\n"
        ));
      CsmEnabled = FALSE;
    }
  }

  // 1. Always check pending boot hotkey (F2 / F12 / DEL / ESC / B = Setup, C = Direct CSM ISO boot).
  if (gST->ConIn != NULL) {
    while (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
      if (CsmEnabled && (Key.UnicodeChar == L'c' || Key.UnicodeChar == L'C')) {
        DEBUG ((DEBUG_ERROR, "[Bds] Aurora CSM hotkey 'C' detected -> launching AuroraCsm\n"));
        mAuroraCsmRequested = TRUE;
        return FALSE;
      }
      if (AuroraKeyRequestsBios (&Key)) {
        DEBUG ((DEBUG_INFO, "[Bds] Aurora BIOS hotkey detected (scan=0x%x ch=0x%x)\n", Key.ScanCode, Key.UnicodeChar));
        return TRUE;
      }
    }
  }

  // 1b. Zero-delay check of J804 carrier I0 input mailbox for held F2/F12/DEL/ESC/B.
  if (AuroraCheckJ804MailboxHotkey ()) {
    DEBUG ((DEBUG_ERROR, "[Bds] Aurora BIOS hotkey detected via J804 carrier I0 mailbox\n"));
    return TRUE;
  }

  // 2. Consult persistent ESP config or NVRAM variable if present.
  if (HaveCfg) {
    if (Cfg.EnterBiosOnce != 0 || Cfg.DefaultBootTarget == AURORA_BOOT_TARGET_BIOS) {
      DEBUG ((DEBUG_INFO, "[Bds] Aurora BIOS entry requested by persistent config/NVRAM\n"));
      return TRUE;
    }
    if (CsmEnabled && Cfg.DefaultBootTarget == AURORA_BOOT_TARGET_CSM) {
      DEBUG ((DEBUG_ERROR, "[Bds] Aurora CSM requested by persistent config/NVRAM\n"));
      mAuroraCsmRequested = TRUE;
      return FALSE;
    }
    if (Cfg.DefaultBootTarget == AURORA_BOOT_TARGET_SHELL) {
      DEBUG ((DEBUG_ERROR, "[Bds] Aurora UEFI Shell requested by persistent config/NVRAM\n"));
      mAuroraShellRequested = TRUE;
    }
    if (Cfg.FastBoot != 0u) {
      // FastBoot bypasses the multi-second countdown and banner while keeping a
      // brief 150ms anti-lockout held-key check (PcdConInConnectOnDemand=TRUE).
      TimeoutMs = 150u;
    } else if (Cfg.BootTimeoutSec > 0 && Cfg.BootTimeoutSec <= 10) {
      TimeoutMs = Cfg.BootTimeoutSec * 1000u;
    }
  }

  // Give a comfortable hotkey window after ConIn connects so F2/F12/DEL/B (Setup)
  // or C (CSM) can reliably be pressed on a fresh config (4s) or when BootTimeoutSec=0 (2s).
  // Pressing Enter or Space skips the wait immediately.
  if (TimeoutMs == 0) {
    TimeoutMs = HaveCfg ? 2000u : 4000u;
  }

  if (TimeoutMs > 0 && gST->ConIn != NULL) {
    BOOLEAN  FastMode   = (HaveCfg && Cfg.FastBoot != 0u);
    BOOLEAN  ShowSplash = (!HaveCfg || Cfg.BootSplashLogo != 0u);

    DEBUG ((DEBUG_ERROR, "[Bds] Aurora hotkey window (%u ms%a): F2/F12/DEL/B=Setup%a\n",
            TimeoutMs, FastMode ? ", FastBoot" : "", CsmEnabled ? ", C=CSM" : ""));
    if (!FastMode) {
      if (ShowSplash) {
        if (CsmEnabled) {
          AuroraDrawCsmPostScreen (HaveCfg ? &Cfg : NULL, &Banner);
        } else {
          AuroraDrawBootCornerBanner (FALSE, HaveCfg ? Cfg.UiTheme : AURORA_THEME_AURORA, &Banner);
        }
      } else if (gST->ConOut != NULL) {
        gST->ConOut->OutputString (
                       gST->ConOut,
                       CsmEnabled
                         ? L"Press F2/DEL for Aurora Setup, C for CSM...\r\n"
                         : L"Press F2/DEL for Aurora Setup...\r\n"
                       );
      }
    }
    while (ElapsedMs < TimeoutMs) {
      if (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
        if (CsmEnabled && (Key.UnicodeChar == L'c' || Key.UnicodeChar == L'C')) {
          DEBUG ((DEBUG_ERROR, "[Bds] Aurora CSM hotkey 'C' detected -> launching AuroraCsm\n"));
          mAuroraShellRequested = FALSE;
          mAuroraCsmRequested   = TRUE;
          return FALSE;
        }
        if (AuroraKeyRequestsBios (&Key)) {
          mAuroraShellRequested = FALSE;
          AuroraClearBootCornerBanner (&Banner);
          return TRUE;
        }
        if (Key.UnicodeChar == CHAR_CARRIAGE_RETURN || Key.UnicodeChar == L' ') {
          break;
        }
      }
      if (AuroraCheckJ804MailboxHotkey ()) {
        mAuroraShellRequested = FALSE;
        AuroraClearBootCornerBanner (&Banner);
        return TRUE;
      }
      gBS->Stall (50000); // 50 ms poll slice
      ElapsedMs += 50;
    }
    AuroraClearBootCornerBanner (&Banner);
    // When CSM POST screen was rendered full-screen and cleared on timeout,
    // restore the centered BGRT boot logo so Windows keeps it during boot.
    if (!FastMode && ShowSplash && CsmEnabled) {
      (VOID)DisplayBootGraphic (BG_SYSTEM_LOGO);
    }
  }

  return FALSE;
}

STATIC
EFI_STATUS
AuroraBuildShellBootOption (
  OUT EFI_BOOT_MANAGER_LOAD_OPTION  *BootOption
  )
{
  CONST EFI_GUID                     *ShellGuid;
  EFI_HANDLE                         *FvHandles = NULL;
  UINTN                              FvCount    = 0;
  UINTN                              I;
  EFI_STATUS                         Status     = EFI_NOT_FOUND;

  ShellGuid = (CONST EFI_GUID *)PcdGetPtr (PcdShellFile);
  if (ShellGuid == NULL) {
    ShellGuid = &gUefiShellFileGuid;
  }

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiFirmwareVolume2ProtocolGuid, NULL, &FvCount, &FvHandles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (I = 0; I < FvCount; I++) {
    EFI_FIRMWARE_VOLUME2_PROTOCOL      *Fv   = NULL;
    VOID                               *Buf  = NULL;
    UINTN                              Sz    = 0;
    EFI_FV_FILETYPE                    Type;
    EFI_FV_FILE_ATTRIBUTES             Attr;
    UINT32                             Auth  = 0;
    MEDIA_FW_VOL_FILEPATH_DEVICE_PATH  FileNode;
    EFI_DEVICE_PATH_PROTOCOL           *DevPath;

    if (EFI_ERROR (gBS->HandleProtocol (FvHandles[I], &gEfiFirmwareVolume2ProtocolGuid, (VOID **)&Fv)) || Fv == NULL) {
      continue;
    }
    Status = Fv->ReadFile (Fv, ShellGuid, &Buf, &Sz, &Type, &Attr, &Auth);
    if (Buf != NULL) {
      FreePool (Buf);
    }
    if (!EFI_ERROR (Status)) {
      EfiInitializeFwVolDevicepathNode (&FileNode, ShellGuid);
      DevPath = AppendDevicePathNode (DevicePathFromHandle (FvHandles[I]), (EFI_DEVICE_PATH_PROTOCOL *)&FileNode);
      if (DevPath != NULL) {
        Status = EfiBootManagerInitializeLoadOption (
                   BootOption,
                   LoadOptionNumberUnassigned,
                   LoadOptionTypeBoot,
                   LOAD_OPTION_ACTIVE,
                   L"UEFI Internal Shell",
                   DevPath,
                   NULL,
                   0
                   );
        FreePool (DevPath);
        FreePool (FvHandles);
        return Status;
      }
    }
  }

  FreePool (FvHandles);
  return EFI_NOT_FOUND;
}

/**
 * Check for HardKeys during boot.  If the hard keys are pressed, builds
 * a boot option for the specific hard key setting.
 *
 *
 * @param BootOption   - Boot Option filled in based on which hard key is pressed
 *
 * @return EFI_STATUS  - EFI_NOT_FOUND - no hard key pressed, no BootOption
 *                       EFI_SUCCESS   - BootOption is valid
 *                       other error   - Unable to build BootOption
 */
STATIC
EFI_STATUS
AuroraBuildCsmBootOption (
  OUT EFI_BOOT_MANAGER_LOAD_OPTION  *BootOption
  )
{
  EFI_HANDLE                         *FvHandles = NULL;
  UINTN                              FvCount    = 0;
  UINTN                              I;
  EFI_STATUS                         Status     = EFI_NOT_FOUND;

  if (AuroraIsSecureBootEnforced ()) {
    DEBUG ((DEBUG_ERROR, "[Bds] Refusing to build Aurora CSM boot option while UEFI Secure Boot is Enforced\n"));
    return EFI_SECURITY_VIOLATION;
  }

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiFirmwareVolume2ProtocolGuid, NULL, &FvCount, &FvHandles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (I = 0; I < FvCount; I++) {
    EFI_FIRMWARE_VOLUME2_PROTOCOL      *Fv   = NULL;
    VOID                               *Buf  = NULL;
    UINTN                              Sz    = 0;
    EFI_FV_FILETYPE                    Type;
    EFI_FV_FILE_ATTRIBUTES             Attr;
    UINT32                             Auth  = 0;
    MEDIA_FW_VOL_FILEPATH_DEVICE_PATH  FileNode;
    EFI_DEVICE_PATH_PROTOCOL           *DevPath;

    if (EFI_ERROR (gBS->HandleProtocol (FvHandles[I], &gEfiFirmwareVolume2ProtocolGuid, (VOID **)&Fv)) || Fv == NULL) {
      continue;
    }
    Status = Fv->ReadFile (Fv, &mAuroraCsmFileGuid, &Buf, &Sz, &Type, &Attr, &Auth);
    if (Buf != NULL) {
      FreePool (Buf);
    }
    if (!EFI_ERROR (Status)) {
      EfiInitializeFwVolDevicepathNode (&FileNode, &mAuroraCsmFileGuid);
      DevPath = AppendDevicePathNode (DevicePathFromHandle (FvHandles[I]), (EFI_DEVICE_PATH_PROTOCOL *)&FileNode);
      if (DevPath != NULL) {
        Status = EfiBootManagerInitializeLoadOption (
                   BootOption,
                   LoadOptionNumberUnassigned,
                   LoadOptionTypeBoot,
                   LOAD_OPTION_ACTIVE,
                   L"Aurora CSM (x86/x64)",
                   DevPath,
                   NULL,
                   0
                   );
        FreePool (DevPath);
        FreePool (FvHandles);
        return Status;
      }
    }
  }

  FreePool (FvHandles);
  return EFI_NOT_FOUND;
}

STATIC
BOOLEAN
AuroraIsFsHandleRemovable (
  IN EFI_HANDLE  Handle
  )
{
  EFI_BLOCK_IO_PROTOCOL           *Blk = NULL;
  CONST EFI_DEVICE_PATH_PROTOCOL  *Node;

  if (!EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiBlockIoProtocolGuid, (VOID **)&Blk)) &&
      Blk != NULL && Blk->Media != NULL && Blk->Media->RemovableMedia) {
    return TRUE;
  }

  Node = DevicePathFromHandle (Handle);
  if (Node != NULL) {
    while (!IsDevicePathEnd (Node)) {
      if (DevicePathType (Node) == MESSAGING_DEVICE_PATH &&
          (DevicePathSubType (Node) == MSG_USB_DP ||
           DevicePathSubType (Node) == MSG_USB_WWID_DP ||
           DevicePathSubType (Node) == MSG_USB_CLASS_DP)) {
        return TRUE;
      }
      Node = NextDevicePathNode (Node);
    }
  }
  return FALSE;
}

STATIC
BOOLEAN
AuroraDevicePathIsNetwork (
  IN CONST EFI_DEVICE_PATH_PROTOCOL  *Dp
  )
{
  CONST EFI_DEVICE_PATH_PROTOCOL  *Node = Dp;

  if (Node == NULL) {
    return FALSE;
  }
  while (!IsDevicePathEnd (Node)) {
    if (DevicePathType (Node) == MESSAGING_DEVICE_PATH &&
        (DevicePathSubType (Node) == MSG_IPv4_DP ||
         DevicePathSubType (Node) == MSG_IPv6_DP ||
         DevicePathSubType (Node) == MSG_MAC_ADDR_DP ||
         DevicePathSubType (Node) == MSG_URI_DP)) {
      return TRUE;
    }
    Node = NextDevicePathNode (Node);
  }
  return FALSE;
}

STATIC
VOID
AuroraAsciiPathToUnicode (
  IN  CONST CHAR8  *Src,
  OUT CHAR16       *Dst,
  IN  UINTN        DstChars
  )
{
  UINTN  O = 0;

  if (Dst == NULL || DstChars == 0) {
    return;
  }
  if (Src != NULL && Src[0] != '\0') {
    if (Src[0] != '\\' && Src[0] != '/' && O + 1u < DstChars) {
      Dst[O++] = L'\\';
    }
    while (*Src != '\0' && O + 1u < DstChars) {
      CHAR8  C = *Src++;
      Dst[O++] = (C == '/') ? L'\\' : (CHAR16)(UINT8)C;
    }
  }
  Dst[O] = L'\0';
}

STATIC
EFI_STATUS
AuroraBootFsLoaderPath (
  IN EFI_HANDLE    FsHandle,
  IN CONST CHAR16  *Path16
  )
{
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs        = NULL;
  EFI_FILE_PROTOCOL                *Root      = NULL;
  EFI_FILE_PROTOCOL                *File      = NULL;
  UINT8                            Mz[2];
  UINTN                            ReadSz     = sizeof (Mz);
  EFI_DEVICE_PATH_PROTOCOL         *DevPath   = NULL;
  EFI_HANDLE                       ImgHandle  = NULL;
  EFI_STATUS                       Status;

  if (FsHandle == NULL || Path16 == NULL || Path16[0] == L'\0') {
    return EFI_INVALID_PARAMETER;
  }

  Status = gBS->HandleProtocol (FsHandle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
  if (EFI_ERROR (Status) || Fs == NULL) {
    return EFI_NOT_FOUND;
  }
  Status = Fs->OpenVolume (Fs, &Root);
  if (EFI_ERROR (Status) || Root == NULL) {
    return EFI_NOT_FOUND;
  }

  Status = Root->Open (Root, &File, (CHAR16 *)Path16, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status) || File == NULL) {
    Root->Close (Root);
    return EFI_NOT_FOUND;
  }

  ZeroMem (Mz, sizeof (Mz));
  Status = File->Read (File, &ReadSz, Mz);
  File->Close (File);
  Root->Close (Root);
  if (EFI_ERROR (Status) || ReadSz < 2u || Mz[0] != 'M' || Mz[1] != 'Z') {
    return EFI_NOT_FOUND;
  }

  DevPath = FileDevicePath (FsHandle, (CHAR16 *)Path16);
  if (DevPath == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  DEBUG ((DEBUG_ERROR, "[Bds] Aurora ARM64 preferred boot: %s\n", Path16));
  EfiSignalEventReadyToBoot ();
  Status = gBS->LoadImage (TRUE, gImageHandle, DevPath, NULL, 0, &ImgHandle);
  FreePool (DevPath);
  if (EFI_ERROR (Status) || ImgHandle == NULL) {
    DEBUG ((DEBUG_ERROR, "[Bds] Aurora ARM64 LoadImage(%s) failed: %r\n", Path16, Status));
    return Status;
  }

  Status = gBS->StartImage (ImgHandle, NULL, NULL);
  DEBUG ((DEBUG_ERROR, "[Bds] Aurora ARM64 StartImage(%s) returned: %r\n", Path16, Status));
  return Status;
}

STATIC
EFI_STATUS
AuroraProbeFsVolumesForLoader (
  IN BOOLEAN       WantRemovable,
  IN BOOLEAN       FilterRemovable,
  IN CONST CHAR16  *PreferredPath16,
  IN BOOLEAN       TryFallbackLoaders
  )
{
  STATIC CONST CHAR16 * CONST  UsbLoaders[] = {
    L"\\EFI\\BOOT\\BOOTAA64.EFI",
    L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi",
    L"\\EFI\\ubuntu\\grubaa64.efi",
    L"\\EFI\\fedora\\grubaa64.efi",
    L"\\EFI\\debian\\grubaa64.efi",
    L"\\EFI\\arch\\grubaa64.efi",
    L"\\EFI\\alpine\\grubaa64.efi",
    L"\\EFI\\opensuse\\grubaa64.efi"
  };
  STATIC CONST CHAR16 * CONST  NvmeLoaders[] = {
    L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi",
    L"\\EFI\\ubuntu\\grubaa64.efi",
    L"\\EFI\\fedora\\grubaa64.efi",
    L"\\EFI\\debian\\grubaa64.efi",
    L"\\EFI\\arch\\grubaa64.efi",
    L"\\EFI\\alpine\\grubaa64.efi",
    L"\\EFI\\opensuse\\grubaa64.efi",
    L"\\EFI\\BOOT\\BOOTAA64.EFI"
  };
  EFI_HANDLE           *Handles = NULL;
  UINTN                Count    = 0;
  UINTN                I;
  EFI_STATUS           Status;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || Count == 0 || Handles == NULL) {
    if (Handles != NULL) {
      FreePool (Handles);
    }
    return EFI_NOT_FOUND;
  }

  for (I = 0; I < Count; I++) {
    BOOLEAN  IsRem = AuroraIsFsHandleRemovable (Handles[I]);

    if (FilterRemovable && (IsRem != WantRemovable)) {
      continue;
    }
    if (!WantRemovable && IsRem) {
      AURORA_BIOS_CONFIG  UsbCfg;
      if (AuroraLoadBiosConfig (&UsbCfg) && (UsbCfg.ExternalUsbBoot == 0u)) {
        continue;
      }
    }

    if (PreferredPath16 != NULL && PreferredPath16[0] != L'\0') {
      Status = AuroraBootFsLoaderPath (Handles[I], PreferredPath16);
      if (!EFI_ERROR (Status)) {
        FreePool (Handles);
        return EFI_SUCCESS;
      }
    }

    if (TryFallbackLoaders) {
      CONST CHAR16 * CONST  *List      = WantRemovable ? UsbLoaders : NvmeLoaders;
      UINTN                 ListCount  = WantRemovable ? ARRAY_SIZE (UsbLoaders) : ARRAY_SIZE (NvmeLoaders);
      UINTN                 L;
      for (L = 0; L < ListCount; L++) {
        Status = AuroraBootFsLoaderPath (Handles[I], List[L]);
        if (!EFI_ERROR (Status)) {
          FreePool (Handles);
          return EFI_SUCCESS;
        }
      }
    }
  }

  FreePool (Handles);
  return EFI_NOT_FOUND;
}

STATIC
EFI_STATUS
AuroraTryPreferredArmBoot (
  IN CONST AURORA_BIOS_CONFIG  *Cfg
  )
{
  CHAR16      PrefPath16[104];
  BOOLEAN     HasPref = FALSE;
  EFI_STATUS  Status  = EFI_NOT_FOUND;

  if (Cfg == NULL) {
    return EFI_NOT_FOUND;
  }

  PrefPath16[0] = L'\0';
  if (Cfg->ArmPreferredBootPath[0] != '\0') {
    AuroraAsciiPathToUnicode (Cfg->ArmPreferredBootPath, PrefPath16, ARRAY_SIZE (PrefPath16));
    HasPref = (PrefPath16[0] != L'\0');
  }

  if (Cfg->ArmBootDeviceOrder == AURORA_ARM_BOOT_PXE) {
    EFI_BOOT_MANAGER_LOAD_OPTION  *Options = NULL;
    UINTN                         OptCount = 0;
    UINTN                         I;

    DEBUG ((DEBUG_ERROR, "[Bds] Aurora ARM64 Boot Order = PXE Network Boot\n"));
    StartNetworking ();
    EfiBootManagerRefreshAllBootOption ();
    Options = EfiBootManagerGetLoadOptions (&OptCount, LoadOptionTypeBoot);
    if (Options != NULL) {
      for (I = 0; I < OptCount; I++) {
        if (AuroraDevicePathIsNetwork (Options[I].FilePath)) {
          DEBUG ((DEBUG_ERROR, "[Bds] Aurora ARM64 booting UEFI PXE option Boot%04x (%s)\n",
                  Options[I].OptionNumber,
                  Options[I].Description != NULL ? Options[I].Description : L"PXE"));
          EfiBootManagerBoot (&Options[I]);
          Status = Options[I].Status;
          if (!EFI_ERROR (Status)) {
            EfiBootManagerFreeLoadOptions (Options, OptCount);
            return EFI_SUCCESS;
          }
        }
      }
      EfiBootManagerFreeLoadOptions (Options, OptCount);
    }

    // Fallback: locate UEFI PXE / SimpleNetwork handle directly
    {
      EFI_HANDLE  *NetHandles = NULL;
      UINTN       NetCount    = 0;
      EFI_STATUS  NetSt;

      NetSt = gBS->LocateHandleBuffer (ByProtocol, &gEfiPxeBaseCodeProtocolGuid, NULL, &NetCount, &NetHandles);
      if (EFI_ERROR (NetSt) || NetCount == 0 || NetHandles == NULL) {
        if (NetHandles != NULL) {
          FreePool (NetHandles);
          NetHandles = NULL;
        }
        NetCount = 0;
        NetSt = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleNetworkProtocolGuid, NULL, &NetCount, &NetHandles);
      }
      if (!EFI_ERROR (NetSt) && NetCount > 0 && NetHandles != NULL) {
        EFI_DEVICE_PATH_PROTOCOL  *NetDp = DevicePathFromHandle (NetHandles[0]);
        if (NetDp != NULL) {
          EFI_BOOT_MANAGER_LOAD_OPTION  PxeOpt;
          Status = EfiBootManagerInitializeLoadOption (
                     &PxeOpt,
                     LoadOptionNumberUnassigned,
                     LoadOptionTypeBoot,
                     LOAD_OPTION_ACTIVE,
                     L"ARM64 Network Boot (PXE)",
                     NetDp,
                     NULL,
                     0
                     );
          if (!EFI_ERROR (Status)) {
            EfiBootManagerBoot (&PxeOpt);
            Status = PxeOpt.Status;
            EfiBootManagerFreeLoadOption (&PxeOpt);
          }
        }
      }
      if (NetHandles != NULL) {
        FreePool (NetHandles);
      }
    }
    return Status;
  }

  AuroraConnectBlockIoForEsp ();

  if (Cfg->ArmBootDeviceOrder == AURORA_ARM_BOOT_USB_FIRST) {
    if (Cfg->ExternalUsbBoot == 0u) {
      DEBUG ((DEBUG_ERROR, "[Bds] Aurora ARM64 Boot Order = External USB First skipped (ExternalUsbBoot=Disabled)\n"));
      if (HasPref) {
        return AuroraProbeFsVolumesForLoader (FALSE, TRUE, PrefPath16, FALSE);
      }
      return EFI_NOT_FOUND;
    }
    DEBUG ((DEBUG_ERROR, "[Bds] Aurora ARM64 Boot Order = External USB First\n"));
    AuroraConnectUsbHostControllers ();
    AuroraConnectBlockIoForEsp ();
    Status = AuroraProbeFsVolumesForLoader (TRUE, TRUE, HasPref ? PrefPath16 : NULL, TRUE);
    if (!EFI_ERROR (Status)) {
      return EFI_SUCCESS;
    }
    if (HasPref) {
      return AuroraProbeFsVolumesForLoader (FALSE, FALSE, PrefPath16, FALSE);
    }
    return EFI_NOT_FOUND;
  }

  if (Cfg->ArmBootDeviceOrder == AURORA_ARM_BOOT_NVME_FIRST) {
    DEBUG ((DEBUG_ERROR, "[Bds] Aurora ARM64 Boot Order = Internal NVMe First\n"));
    Status = AuroraProbeFsVolumesForLoader (FALSE, TRUE, HasPref ? PrefPath16 : NULL, TRUE);
    if (!EFI_ERROR (Status)) {
      return EFI_SUCCESS;
    }
    if (HasPref) {
      return AuroraProbeFsVolumesForLoader (FALSE, FALSE, PrefPath16, FALSE);
    }
    return EFI_NOT_FOUND;
  }

  if (HasPref) {
    DEBUG ((DEBUG_ERROR, "[Bds] Aurora ARM64 Preferred Boot Path = %s\n", PrefPath16));
    return AuroraProbeFsVolumesForLoader (FALSE, FALSE, PrefPath16, FALSE);
  }

  return EFI_NOT_FOUND;
}

EFI_STATUS
EFIAPI
DeviceBootManagerPriorityBoot (
  EFI_BOOT_MANAGER_LOAD_OPTION  *BootOption
  )
{
  BOOLEAN     FrontPageBoot;
  BOOLEAN     UFPBoot;
  BOOLEAN     AltDeviceBoot;
  EFI_STATUS  Status = EFI_SUCCESS;

  mAuroraCsmRequested   = FALSE;
  mAuroraShellRequested = FALSE;
  FrontPageBoot = MsBootPolicyLibIsSettingsBoot () || AuroraCheckBiosBootRequest ();
  UFPBoot = FALSE;
  AltDeviceBoot = MsBootPolicyLibIsAltBoot ();
  MsBootPolicyLibClearBootRequests ();

  if (mAuroraCsmRequested) {
    mAuroraCsmRequested = FALSE;
    DEBUG ((DEBUG_ERROR, "[Bds] Building Aurora CSM FV priority boot option\n"));
    Status = AuroraBuildCsmBootOption (BootOption);
    if (!EFI_ERROR (Status)) {
      return Status;
    }
  }

  if (mAuroraShellRequested) {
    mAuroraShellRequested = FALSE;
    DEBUG ((DEBUG_ERROR, "[Bds] Building UEFI Internal Shell priority boot option\n"));
    Status = AuroraBuildShellBootOption (BootOption);
    if (!EFI_ERROR (Status)) {
      return Status;
    }
  }

  // There are four cases:
  //   1. Nothing pressed.             return EFI_NOT_FOUND
  //   2. FrontPageBoot                load FrontPage
  //   2. UFPBoot                      load UFP
  //   3. AltDeviceBoot                load alternate boot order
  //   4. Both indicators are present  Load NetworkUnlock

  // if (UFPBoot) {
    // Front Page Boot Option
    //DEBUG ((DEBUG_INFO, "[Bds] enter UFP\n"));
    //Status = SdBootOptionsLibGetUFPMenu (BootOption, "VOL-");
  // } else 
  if (AltDeviceBoot) {
    // Alternate boot or Network Unlock option
    if (FrontPageBoot) {
      DEBUG ((DEBUG_INFO, "[Bds] both detected. NetworkUnlock\n"));
      Status = MsBootOptionsLibGetDefaultBootApp (BootOption, "NS");
    } else {
      DEBUG ((DEBUG_INFO, "[Bds] alternate boot\n"));
      Status = MsBootOptionsLibGetDefaultBootApp (BootOption, "MA");
    }
  } else if (FrontPageBoot) {
    // Front Page Boot Option
    DEBUG ((DEBUG_INFO, "[Bds] enter Front Page\n"));
    Status = MsBootOptionsLibGetBootManagerMenu (BootOption, "VOL+");
    SetRebootReason (OEM_REBOOT_TO_SETUP_KEY);
  } else {
    AURORA_BIOS_CONFIG  ArmCfg;
    if (AuroraLoadBiosConfig (&ArmCfg) &&
        (ArmCfg.ArmBootDeviceOrder != AURORA_ARM_BOOT_UEFI_ORDER ||
         ArmCfg.ArmPreferredBootPath[0] != '\0')) {
      AuroraTryPreferredArmBoot (&ArmCfg);
    }
    Status = EFI_NOT_FOUND;
  }

  return Status;
}

/**
 This is called from BDS right before going into front page
 when no bootable devices/options found
*/
VOID
EFIAPI
DeviceBootManagerUnableToBoot (
  VOID
  )
{
  EFI_STATUS                    Status;
  EFI_BOOT_MANAGER_LOAD_OPTION  BootManagerMenu;

  //
  // Boot the Boot Manager Menu in place rather than calling RebootToFrontPage().
  //
  // The original comment read "Have to reboot to front page as settings are
  // locked at ReadyToBoot", and the mechanism was: set OsIndications =
  // EFI_OS_INDICATIONS_BOOT_TO_FW_UI, warm reset, and let the next boot notice
  // the variable and enter FrontPage early -- before ReadyToBoot locks settings.
  //
  // That mechanism cannot work here. AppleSiliconPkg.dsc.inc sets
  // PcdEmuVariableNvModeEnable|TRUE, so the variable store is emulated and lives
  // in RAM only; nothing survives a reset. (This is the same missing persistence
  // that made PcdResetOnMemoryTypeInformationChange|FALSE necessary.) So
  // OsIndications is gone by the time the next boot reads it, BDS again finds
  // nothing bootable, calls UnableToBoot, and resets again -- an unconditional
  // reboot loop in which FrontPage is never reached. m1n1 sees each one as PSCI
  // SYSTEM_RESET.
  //
  // Booting the menu directly costs the "settings unlocked" property that the
  // reboot was buying, so settings pages may be read-only this late in BDS. That
  // is a fair trade for a boot menu that appears at all, and it is the only
  // option until the variable store is actually backed by something persistent.
  // Revisit if/when that lands.
  //
  Status = MsBootOptionsLibGetBootManagerMenu (&BootManagerMenu, NULL);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: no Boot Manager Menu option (%r), falling back to reset\n", __FUNCTION__, Status));
    RebootToFrontPage ();
    return;
  }

  DEBUG ((DEBUG_INFO, "%a: nothing bootable, entering Boot Manager Menu\n", __FUNCTION__));
  EfiBootManagerBoot (&BootManagerMenu);
  EfiBootManagerFreeLoadOption (&BootManagerMenu);

  //
  // Returning hands control back to BDS, which loops and calls this again. That
  // is the correct behaviour for a menu the user exited -- it re-displays --
  // and unlike the old path it does not reset the machine to do it.
  //
  DEBUG ((DEBUG_INFO, "%a: returned from Boot Manager Menu\n", __FUNCTION__));
}
