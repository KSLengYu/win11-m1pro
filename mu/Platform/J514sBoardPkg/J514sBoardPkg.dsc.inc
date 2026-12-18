#
# Board values measured on J514s (MacBook Pro 14-inch, M3 Pro, T6030, Board-ID 0x04).
# Provenance: live macOS 27.3 J514s ADT and live Aura boot log.
#
# Copyright (c) 2026 Aurora Silicon
# SPDX-License-Identifier: BSD-2-Clause-Patent
#

[PcdsFixedAtBuild.common]
  # Three Type-C / Thunderbolt DWC3 controllers (usb-drd0..2) behind six DARTs.
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleNumDwc3Controllers|3
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleNumDwc3Darts|6

  #
  # 2 MiB MTP carveout at DRAM + 4 GiB (T6030 MemoryInitPeiLib reserves it only
  # when this is non-zero).
  #
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleMtpStagingBase|0x10100000000

  #
  # Windows' boot partition on J514s is the 512 MiB FAT32 volume WINESP that
  # the install kit creates with diskutil: Basic Data type, empty GPT name
  # (J514s boot log, ReadyToBoot GPT HD(5)). bootmgr writes to it through the
  # firmware's Block I/O. Only that label is admitted next to the ESPs.
  #
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsFat32DataWriteVolumeLabel|"WINESP"

  #
  # USB2 on the Type-C ports goes through eUSB2 repeaters: force only VBUSDET
  # (0x03) in host mode, and keep the USB2 PHY out of suspend and L1.
  #
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleUsb2HostVbusForce|0x03
  gAppleSiliconPkgTokenSpaceGuid.PcdApplePowerOffUsb2WhenIdle|FALSE

  #
  # 851 is /arm-io/ans interrupts[4] (< 1020, identity-mapped; no CSRT alias needed).
  #
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPublishedInterrupt|851
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsExpectedPhysicalInterrupt|851

  #
  # Live J514s /arm-io/pmgr reg[0] = 0x350700000:
  #   ANS           : 0x350700510
  #   APCIE_ST      : 0x350700568
  #   APCIE_SYS_ST  : 0x3507005b0
  #   APCIE_SYS_ST1 : absent (0)
  #
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPmgrResetBase|0x350700510
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPmgrApcieStBase|0x350700568
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPmgrApcieStSysBase|0x3507005b0
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPmgrApcieSt1SysBase|0x0

  # J514s DSDT (AUSD/X*EN) and MTP SSDT participate in Aura runtime policies.
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleUsbDisabledAcpiPolicy|TRUE
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleMtpAcpiPolicy|TRUE
  # PCI0 and MCFG only when Aura powered apcie and handed its DART over.
  gAppleSiliconPkgTokenSpaceGuid.PcdApplePcieHandoffAcpiPolicy|TRUE
