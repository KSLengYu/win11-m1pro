#
# MacBook Air 13-inch (M5, 2026 / J813 / Mac17,3) UEFI Platform DSC.
#
# Copyright (c) 2026 Aurora Silicon
# SPDX-License-Identifier: BSD-2-Clause-Patent
#

[Defines]
  PLATFORM_NAME                  = MacBookAir2026
  DEFINE NTASI_SOC_HAS_PCIE      = 1
  DEFINE T8142_BOARD_PKG         = J813BoardPkg

  PLATFORM_GUID                  = 35B1C834-FE1C-4656-BBDB-E5C6B6B3D48B
  PLATFORM_VERSION               = 1.0
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/MacBookAir2026-$(ARCH)
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = DEBUG|RELEASE
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = MacBookAir2026Pkg/MacBookAir2026.fdf
  SECURE_BOOT_ENABLE             = TRUE
  DEFINE T8142_SYSTEM_MEMORY_SIZE = 0x400000000

  DEFINE NTASI_ENABLE_ANS             = FALSE
  DEFINE NTASI_ANS_DXE_BRINGUP        = FALSE
  DEFINE NTASI_ANS_PUBLISH_BLOCK_IO   = FALSE
  DEFINE NTASI_ANS_PRESERVE_FOR_OS    = FALSE
  DEFINE NTASI_ANS_PUBLISH_ACPI       = FALSE
  DEFINE NTASI_ENABLE_N1_BUS          = FALSE
  DEFINE NTASI_AURA_WINDOWS           = FALSE
  DEFINE NTASI_G17_GPU_PROBE          = FALSE
  DEFINE NTASI_J813_DISPLAY_DEVICE    = FALSE
  DEFINE NTASI_J813_UNIFIED_DISPLAY   = FALSE
  DEFINE NTASI_J813_GPU_LOCAL_POOL    = FALSE
  # AOP audio (ACPI AURA8157, AppleAopAudio); needs an aura built with WINDOWS_AUDIO=1. Also
  # makes the AOP sensors device (AURA8156) resource-less: its sensors are brokered over audio.
  DEFINE NTASI_J813_AUDIO             = FALSE
  DEFINE MTP_HID_BUILD                = TRUE
  DEFINE NTASI_PLATFORM_BOOT_TIMEOUT  = 0
  DEFINE NTASI_DEBUG_PRINT_ERROR_LEVEL = 0xFFFFEF4F

  AIC_BUILD                      = TRUE
  NETWORK_TLS_ENABLE             = TRUE

[PcdsFixedAtBuild.common]
  gAppleSiliconPkgTokenSpaceGuid.PcdSmbiosSystemModel|"M5 MacBook Air (13-inch)"
  gAppleSiliconPkgTokenSpaceGuid.PcdSmbiosSystemModelNumber|"Mac17,3"
  gAppleSiliconPkgTokenSpaceGuid.PcdSmbiosSystemSku|"MacBook Air (Mac17,3)"
  gAppleSiliconPkgTokenSpaceGuid.PcdSmbiosDisplayProductName|TRUE

!include MacBookAirFamilyPkg/T8142MacBookAir.dsc.inc

[PcdsFixedAtBuild.common]
  # Deliberately after the !includes so machine console scaling wins over family defaults.
  gAppleSiliconPkgTokenSpaceGuid.PcdConsoleScaleDivisor|2

[BuildOptions.common]
  #
  # J813 ASL feature switches (NTASI_J813_* DEFINEs) reach the ASL preprocessor through this one
  # ASLPP_FLAGS line, one macro per switch: a switch DEFINEs its J813_ASL_<NAME> macro as
  # -DNTASI_J813_<NAME>=1 when on and as the harmless -DNTASI_J813_ASL=1 when off, and appends
  # $(J813_ASL_<NAME>) here. A second ASLPP_FLAGS line would replace this one, and a DEFINE that
  # names itself (FLAGS = $(FLAGS) -D...) does not accumulate, so switches must not each write
  # their own line: with two set, only the last would reach the tables.
  #
  DEFINE J813_ASL_BASE = -DNTASI_J813_ASL=1
  DEFINE J813_ASL_AUDIO = -DNTASI_J813_ASL=1
!if $(NTASI_J813_AUDIO) == TRUE
  DEFINE J813_ASL_AUDIO = -DNTASI_J813_AUDIO=1
!endif
  GCC:*_*_AARCH64_ASLPP_FLAGS = $(J813_ASL_BASE) $(J813_ASL_AUDIO)
