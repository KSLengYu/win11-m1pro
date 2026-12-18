#
# Board values measured on J804 (MacBook Pro 14-inch, M6, T8152, Board-ID 0x22).
#
# Copyright (c) 2026 Aurora Silicon
# SPDX-License-Identifier: BSD-2-Clause-Patent
#

[PcdsFixedAtBuild.common]
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleNumDwc3Controllers|4
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleNumDwc3Darts|8

  #
  # 1349 is /arm-io/ans interrupts[3] on T8152; 996 is the published GSIV
  # aliased in T8152FamilyPkg/AcpiTables/CSRT.aslc and Aura hv_aic_alias.c.
  #
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPublishedInterrupt|996
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsExpectedPhysicalInterrupt|1349

  #
  # Live T8152 /arm-io/pmgr-child storage domains (no APCIE_SYS_ST1 on T8152).
  #
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPmgrResetBase|0x3007008A0
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPmgrApcieStBase|0x300700EA0
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPmgrApcieStSysBase|0x300701280
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsPmgrApcieSt1SysBase|0

  # Reserved 8 MiB MTP SCM-over-RTKit ring & staging carveout (DRAM + 512 MiB).
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleMtpStagingBase|0x10020000000

  # J804 DSDT (AUSD/X1EN/X3EN) and CPUF/MTP/N1 SSDTs participate in Aura runtime policies.
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleUsbDisabledAcpiPolicy|TRUE
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleCpuFreqAcpiPolicy|TRUE
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleMtpAcpiPolicy|TRUE
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleN1BusHandoff|TRUE
  gAppleSiliconPkgTokenSpaceGuid.PcdAppleJ804UnifiedDisplay|TRUE
