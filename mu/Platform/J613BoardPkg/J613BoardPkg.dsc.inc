#
# Board values for J613 (MacBook Air 13-inch, M3, Mac15,12, Board-ID 0x30).
#
# Provenance: live macOS 27.3 J613 ADT.
#
# Zero means "not pinned" to the consumers, as in GenericBoardPkg: the ANS
# interrupt and PMGR words are read from the live ADT at boot.
#
# Copyright (c) 2026 Aurora Silicon
# SPDX-License-Identifier: BSD-2-Clause-Patent
#

[PcdsFixedAtBuild.common]
  # Two Type-C / Thunderbolt DWC3 controllers (usb-drd0..1) behind four DARTs.
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleNumDwc3Controllers|2
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleNumDwc3Darts|4
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleUsb3PipeSwitchPortMask|0
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleUsb4RoutedPipeSwitchPortMask|0

  #
  # Same atc-phy,t8122 as J514s, so start from its USB2 host settings: force only
  # VBUSDET (0x03), and keep the USB2 PHY out of suspend and L1.
  #
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleUsb2HostVbusForce|0x03
  gAppleSiliconPkgTokenSpaceGuid.PcdApplePowerOffUsb2WhenIdle|FALSE

  # The DSDT's AUSD and X*EN take part in Aura's runtime USB policy.
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleUsbDisabledAcpiPolicy|TRUE

  #
  # Windows' boot partition is the FAT32 volume WINESP made with diskutil, of type
  # Basic Data until Windows retypes it. As on J514s, only that label is admitted
  # for firmware writes next to the ESPs.
  #
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsFat32DataWriteVolumeLabel|"WINESP"

  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPublishedInterrupt|0
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsExpectedPhysicalInterrupt|0

  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPmgrResetBase|0
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPmgrApcieStBase|0
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPmgrApcieStSysBase|0
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPmgrApcieSt1SysBase|0

  # PCI0 and MCFG only when Aura powered apcie and handed its DART over.
  gAppleSiliconPkgTokenSpaceGuid.PcdApplePcieHandoffAcpiPolicy|TRUE

  #
  # 2 MiB MTP carveout at DRAM + 4 GiB (T8122 MemoryInitPeiLib reserves it only
  # when this is non-zero, and only when Aura has not disabled MTP).
  #
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleMtpStagingBase|0x10100000000
  # MTP0 is published only when Aura prepared the handoff.
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleMtpAcpiPolicy|TRUE
