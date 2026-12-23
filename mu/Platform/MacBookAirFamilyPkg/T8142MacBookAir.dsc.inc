#
# Shared T8142 MacBook Air (M5, 2026: J813 13-inch / J815 15-inch) DSC include.
#
# Machine DSCs set their platform identity ([Defines], T8142_SYSTEM_MEMORY_SIZE,
# SMBIOS model strings, board package include, and any machine-specific options)
# and include this file.
#
# Copyright (c) 2026 Aurora Silicon
# SPDX-License-Identifier: BSD-2-Clause-Patent
#

[BuildOptions.common]
  GCC:*_*_AARCH64_CC_FLAGS = -DSILICON_PLATFORM=8142 -DNTASI_J813_EL2_SYSREG_ASSIST=1
  GCC:*_*_AARCH64_PP_FLAGS = -DNTASI_J813_EL2_SYSREG_ASSIST=1

[PcdsFixedAtBuild.common]
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleN1BusHandoff|$(NTASI_ENABLE_N1_BUS)
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleG17GpuProbe|$(NTASI_G17_GPU_PROBE)
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleJ813DisplayDevice|$(NTASI_J813_DISPLAY_DEVICE)
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleJ813UnifiedDisplay|$(NTASI_J813_UNIFIED_DISPLAY)
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleJ813GpuLocalPool|$(NTASI_J813_GPU_LOCAL_POOL)

  # Do not trigger a warm reset loop when DXE Core updates MemoryTypeInformation.
  gEfiMdeModulePkgTokenSpaceGuid.PcdResetOnMemoryTypeInformationChange|FALSE

  gAppleSiliconPkgTokenSpaceGuid.PcdSmbiosLiftAdtIdentity|TRUE
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPublishAcpiDevice|$(NTASI_ANS_PUBLISH_ACPI)
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPerformDxeBringUp|$(NTASI_ANS_DXE_BRINGUP)
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPublishBlockIo|$(NTASI_ANS_PUBLISH_BLOCK_IO)
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPreserveForOs|$(NTASI_ANS_PRESERVE_FOR_OS)

  # UsbBusDxe override uses bounded Stall-backed UsbRootHubInit so USB
  # keyboard console and ConnectAll complete cleanly without stalling.
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleConnectUsbKeyboardConsole|TRUE
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleConnectAllForInternalShell|TRUE

  # Aura reserves uart0 and maps it to the secondary USB CDC endpoint.
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleUartMmioEnabled|TRUE
  gAppleSiliconPkgTokenSpaceGuid.PcdInitializeRamdisk|TRUE

[Components.common]
  $(T8142_BOARD_PKG)/AcpiTables/DeviceAcpiTables.inf

!include $(T8142_BOARD_PKG)/$(T8142_BOARD_PKG).dsc.inc
!include MacBookAirFamilyPkg/MacBookAirFamily.dsc.inc
!include T8142FamilyPkg/T8142FamilyPkg.dsc.inc
!include AppleSiliconPkg/AppleSiliconPkg.dsc.inc
!include AppleSiliconPkg/FrontpageDsc.inc

  # Diagnostic/ramdisk test apps (built only; not placed in the FDF).
  MdeModulePkg/Application/HelloWorld/HelloWorld.inf
  AppleSiliconPkg/Application/StorageProbe/StorageProbe.inf

!if $(NTASI_AURA_WINDOWS) == TRUE
[LibraryClasses.AARCH64]
  CpuExceptionHandlerLib|AppleSiliconPkg/Library/AuraArmExceptionLib/AuraArmExceptionLib.inf
!endif
