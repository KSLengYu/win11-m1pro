#
# Board values measured on J516c (MacBook Pro 16-inch, M3 Max, T6031, Board-ID 0x46).
# Provenance: live macOS 27.2 J516c ADT (adt-collection live/27.2/t6031-j516c.txt)
# and live Aura boot log.
#
# Copyright (c) 2026 Aurora Silicon
# SPDX-License-Identifier: BSD-2-Clause-Patent
#

[PcdsFixedAtBuild.common]
  # Three Type-C / Thunderbolt DWC3 controllers (usb-drd0..2) behind six DARTs.
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleNumDwc3Controllers|3
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleNumDwc3Darts|6

  #
  # 2366 is /arm-io/ans interrupts[4] (< Aura timer SWIRQ base 2400); 996 is the
  # published GSIV standing in for it in both T6031 CSRT.aslc and Aura
  # hv_aic_aliases_t6031[].
  #
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPublishedInterrupt|996
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsExpectedPhysicalInterrupt|2366

  #
  # Live J516c /arm-io/pmgr reg[2] = 0x292280000:
  #   APCIE_ST      : psreg[12] (0x292280100) + psidx 3  * 8 = 0x292280118
  #   ANS           : psreg[16] (0x292280500) + psidx 10 * 8 = 0x292280550
  #   APCIE_SYS_ST  : psreg[16] (0x292280500) + psidx 12 * 8 = 0x292280560
  #   APCIE_SYS_ST1 : psreg[16] (0x292280500) + psidx 14 * 8 = 0x292280570
  #
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPmgrResetBase|0x292280550
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPmgrApcieStBase|0x292280118
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPmgrApcieStSysBase|0x292280560
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPmgrApcieSt1SysBase|0x292280570

  # J516c DSDT (AUSD/X*EN) and MTP SSDT participate in Aura runtime policies.
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleUsbDisabledAcpiPolicy|TRUE
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleMtpAcpiPolicy|TRUE
