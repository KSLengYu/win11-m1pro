# Copyright (c) 2026 Aurora Silicon


[LibraryClasses.common]
  #
  # Libraries to support Shell
  #
  ShellLib|ShellPkg/Library/UefiShellLib/UefiShellLib.inf
  ShellCommandLib|ShellPkg/Library/UefiShellCommandLib/UefiShellCommandLib.inf
  ShellCEntryLib|ShellPkg/Library/UefiShellCEntryLib/UefiShellCEntryLib.inf
  HandleParsingLib|ShellPkg/Library/UefiHandleParsingLib/UefiHandleParsingLib.inf
  BcfgCommandLib|ShellPkg/Library/UefiShellBcfgCommandLib/UefiShellBcfgCommandLib.inf
  NetLib|NetworkPkg/Library/DxeNetLib/DxeNetLib.inf
  #
  # Contains intrinsics for crypto operations
  #
  IntrinsicLib|CryptoPkg/Library/IntrinsicLib/IntrinsicLib.inf
!if $(SECURE_BOOT_ENABLE) != TRUE
  BaseCryptLib|CryptoPkg/Library/BaseCryptLibNull/BaseCryptLibNull.inf
!endif
  #
  # Library to provide platform version information
  #
  MuUefiVersionLib|OemPkg/Library/MuUefiVersionLib/MuUefiVersionLib.inf
  #
  # This is the Thermal Services Library that encapsulates the platform specific thermal information.
  #
  ThermalServicesLib|PcBdsPkg/Library/ThermalServicesLibNull/ThermalServicesLibNull.inf
  #
  # Null Power Services Library class to support Platforms that dont have battery
  #
  PowerServicesLib|PcBdsPkg/Library/PowerServicesLibNull/PowerServicesLibNull.inf
  #
  # Empty Platform Library of power check.
  #
  MsPlatformPowerCheckLib|PcBdsPkg/Library/MsPlatformPowerCheckLibNull/MsPlatformPowerCheckLibNull.inf
  #
  # Empty Console Message Library
  #
  ConsoleMsgLib|PcBdsPkg/Library/ConsoleMsgLibNull/ConsoleMsgLibNull.inf
  #
  # Library to help set the console to known points (low res, native res)
  #
  GraphicsConsoleHelperLib|PcBdsPkg/Library/GraphicsConsoleHelperLib/GraphicsConsoleHelper.inf
  DeviceStateLib|MdeModulePkg/Library/DeviceStateLib/DeviceStateLib.inf
  #
  # Device specific actions in support of PlatformBootManagerLib.
  # Sort of a wrapper for MsPlatformDevicesLib, which needs to be written for each platform.
  #
  DeviceBootManagerLib|AppleSiliconPkg/Library/DeviceBootManagerLib/DeviceBootManagerLib.inf
  #
  # Device-state notifications are NOT drawn.  This used to be
  # ColorBarDisplayDeviceStateLib, which painted one coloured bar across the
  # panel for each DEVICE_STATE bit ColorbarsDxe sets -- six of them, on every
  # boot, permanently, because this is a development firmware and those bits
  # (secure boot off, manufacturing mode, unit test mode, ...) never clear.
  # It is a Surface manufacturing-line signal, not a state anyone here needs
  # reported.  DisplayBootGraphic() calls DisplayDeviceState() before it draws
  # the logo (BootGraphicsLib.c), so the bars also framed the Aurora logo.
  # The Null instance keeps that call site intact and draws nothing.
  #
  DisplayDeviceStateLib|MsGraphicsPkg/Library/DisplayDeviceStateLibNull/DisplayDeviceStateLibNull.inf
  #
  # interfaces with alternate boot variable
  #
  MsAltBootLib|OemPkg/Library/MsAltBootLib/MsAltBootLib.inf
  #
  # Library that is attached BdsDxe to implement Microsoft extensions to UefiBootManagerLib.
  #
  MsBootOptionsLib|AppleSiliconPkg/Library/MsBootOptionsLib/MsBootOptionsLib.inf
  #
  # Library that is attached to drivers that require networking.
  #
  MsNetworkDependencyLib|PcBdsPkg/Library/MsNetworkDependencyLib/MsNetworkDependencyLib.inf
  #
  # Library to provide interface on Reboot Reason non volatile varialbles
  #
  MsNVBootReasonLib|OemPkg/Library/MsNVBootReasonLib/MsNVBootReasonLib.inf
  #
  # This library is for showing the main system boot graphics.
  #
  BootGraphicsLib|MsGraphicsPkg/Library/BootGraphicsLib/BootGraphicsLib.inf
  #
  # Library to support Device disable Settings  (get/set)
  #
  MsBootManagerSettingsLib|OemPkg/Library/MsBootManagerSettingsDxeLib/MsBootManagerSettingsDxeLib.inf
  #
  # BootGraphicsProviderLib that uses PCDs and raw files in the firmware volumes
  #
  BootGraphicsProviderLib|OemPkg/Library/BootGraphicsProviderLib/BootGraphicsProviderLib.inf
  #
  # Library that platform implemented to determine boot type
  #
  MsBootPolicyLib|AppleSiliconPkg/Library/MsBootPolicyLib/MsBootPolicyLib.inf
  BmpSupportLib|MdeModulePkg/Library/BaseBmpSupportLib/BaseBmpSupportLib.inf
  SafeIntLib|MdePkg/Library/BaseSafeIntLib/BaseSafeIntLib.inf
  ResetUtilityLib|MdeModulePkg/Library/ResetUtilityLib/ResetUtilityLib.inf
  SecurityLockAuditLib|MdeModulePkg/Library/SecurityLockAuditLibNull/SecurityLockAuditLibNull.inf
  MuTelemetryHelperLib|MsWheaPkg/Library/MuTelemetryHelperLib/MuTelemetryHelperLib.inf

[PcdsFixedAtBuild.common]
  #
  # Controls enumeration and connection of ConIn. When TRUE, ConIn is connected
  # lazily: BdsEntry.c:909 creates a gConnectConInEventGuid event and the actual
  # connect happens in that callback, using only the device paths returned by
  # GetPlatformConnectOnConInList().
  #
  # That is fatal on this platform. AppleSiliconPkg's MsPlatformDevicesLib has
  #
  #     EFI_DEVICE_PATH_PROTOCOL *gPlatformConInDeviceList[] = {NULL};
  #
  # i.e. an EMPTY on-demand list, so ConIn was never connected to anything at all
  # even though gPlatformConsoles[] correctly lists SerialConsoleDevicePath as
  # CONSOLE_IN | CONSOLE_OUT | STD_ERROR. Symptom on hardware: the UEFI Shell
  # renders fine on the internal panel (ConOut works) but typing into m1n1's VUART
  # does nothing, because there is no ConIn.
  #
  # Kept TRUE. The empty-list problem is fixed at its source instead: T8142's
  # gPlatformConInDeviceList[] now contains SerialConsoleDevicePath, so the lazy
  # connect finds something and succeeds.
  #
  # FALSE was tried and made things worse. It swaps the narrow
  #   EfiBootManagerConnectConsoleVariable(ConOut/ErrOut)
  # at BdsEntry.c:957 for a full EfiBootManagerConnectAllDefaultConsoles() that
  # runs *before* boot options are enumerated; on hardware that build stopped
  # reaching the Shell at all, whereas the TRUE build reached it and only fell over
  # later on the empty ConIn list.
  #
  # Worth revisiting once input is confirmed working, because FALSE is also what
  # enables the BDS hotkey service -- BdsEntry.c:783 only sets
  # EFI_BOOT_OPTION_SUPPORT_KEY when this is FALSE, so with TRUE the Boot Manager
  # Menu cannot be reached by keypress. Change it on its own, not bundled.
  #
  gEfiMdeModulePkgTokenSpaceGuid.PcdConInConnectOnDemand|TRUE

# Enable SHELL to build instead of just taking the binary
  gEfiMdePkgTokenSpaceGuid.PcdUefiLibMaxPrintBufferSize|16000
  gEfiShellPkgTokenSpaceGuid.PcdShellProfileMask|0x1f    # All profiles

  # Point PcdShellFile directly at ShellPkg/Application/Shell/Shell.inf (gUefiShellFileGuid)
  # so FvMain embeds a single Shell binary instead of two ~1 MiB copies.
  gPcBdsPkgTokenSpaceGuid.PcdShellFile|{ 0x83, 0xA5, 0x04, 0x7C, 0x3E, 0x9E, 0x1C, 0x4F, 0xAD, 0x65, 0xE0, 0x52, 0x68, 0xD0, 0xB4, 0xD1 }
  gEfiMdeModulePkgTokenSpaceGuid.PcdBootManagerInBootOrder|TRUE
  # Use Aurora Silicon UEFI Setup (8F3C9A10-4D2B-4E7A-91C5-3A8E7D2F01B4) as the
  # unified interactive Boot Manager Menu / Firmware Setup UI across Apple Silicon.
  gEfiMdeModulePkgTokenSpaceGuid.PcdBootManagerMenuFile|{ 0x10, 0x9A, 0x3C, 0x8F, 0x2B, 0x4D, 0x7A, 0x4E, 0x91, 0xC5, 0x3A, 0x8E, 0x7D, 0x2F, 0x01, 0xB4 }
  gAppleSiliconPkgTokenSpaceGuid.PcdUIApplicationFile|{ 0x10, 0x9A, 0x3C, 0x8F, 0x2B, 0x4D, 0x7A, 0x4E, 0x91, 0xC5, 0x3A, 0x8E, 0x7D, 0x2F, 0x01, 0xB4 }
!ifdef $(AURORA_BOOT_TO_BIOS)
  gAppleSiliconPkgTokenSpaceGuid.PcdAuroraBootToBios|$(AURORA_BOOT_TO_BIOS)
!endif

[Components.common]

  AppleSiliconPkg/Override/PcBdsPkg/MsBootPolicy/MsBootPolicy.inf
  MdeModulePkg/Universal/BootManagerPolicyDxe/BootManagerPolicyDxe.inf

  AppleSiliconPkg/Application/AuroraBios/AuroraBios.inf
  AppleSiliconPkg/Application/AuroraCsm/AuroraCsm.inf

  # Native ARM64 UEFI USB-Ethernet + IPv4 Real PXE Stack (also bridges to AuroraCsm e1000/PXE)
  MdeModulePkg/Bus/Usb/UsbNetwork/NetworkCommon/NetworkCommon.inf
  MdeModulePkg/Bus/Usb/UsbNetwork/UsbCdcEcm/UsbCdcEcm.inf
  MdeModulePkg/Bus/Usb/UsbNetwork/UsbCdcNcm/UsbCdcNcm.inf
  MdeModulePkg/Bus/Usb/UsbNetwork/UsbRndis/UsbRndis.inf
  NetworkPkg/DpcDxe/DpcDxe.inf
  NetworkPkg/SnpDxe/SnpDxe.inf
  NetworkPkg/MnpDxe/MnpDxe.inf
  NetworkPkg/ArpDxe/ArpDxe.inf
  NetworkPkg/Ip4Dxe/Ip4Dxe.inf
  NetworkPkg/Udp4Dxe/Udp4Dxe.inf
  NetworkPkg/Dhcp4Dxe/Dhcp4Dxe.inf
  NetworkPkg/Mtftp4Dxe/Mtftp4Dxe.inf
  NetworkPkg/UefiPxeBcDxe/UefiPxeBcDxe.inf
  
#######################################
#  Shell
#######################################

  ShellPkg/Application/Shell/Shell.inf {
    <LibraryClasses>
      NULL|ShellPkg/Library/UefiShellLevel2CommandsLib/UefiShellLevel2CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellLevel1CommandsLib/UefiShellLevel1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellLevel3CommandsLib/UefiShellLevel3CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellDriver1CommandsLib/UefiShellDriver1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellInstall1CommandsLib/UefiShellInstall1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellDebug1CommandsLib/UefiShellDebug1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellNetwork1CommandsLib/UefiShellNetwork1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellNetwork2CommandsLib/UefiShellNetwork2CommandsLib.inf
    <PcdsFixedAtBuild>
     gEfiShellPkgTokenSpaceGuid.PcdShellLibAutoInitialize|FALSE
  }
