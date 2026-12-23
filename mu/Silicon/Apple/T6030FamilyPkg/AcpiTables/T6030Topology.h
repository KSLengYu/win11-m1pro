/** @file
  Measured CPU topology and native AIC3 geometry for the Apple T6030 / J514s
  (MacBook Pro 14-inch, M3 Pro, 12-core die / 11-core 6E+5P bin) platform.

  PROVENANCE
  ----------
  Measured live on J514s hardware (Mac15,6, Board-ID 0x04, Chip-ID 0x6030) via
  Aura boot log and macOS 27.3 ADT:
    CPU init (MIDR: 0x611f0451 smp_id:0x6) -- M3 Pro Everest (P-core 0)
    AIC: Version 3 @ 0x351000000
    AIC3 with 1/8 dies, 1920/4096 IRQs, reg_size:40004, config:10000,
    extintrcfg_stride:00000, intmaskset_stride:00000, intmaskclear_stride:00000

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

#ifndef T6030_TOPOLOGY_H_
#define T6030_TOPOLOGY_H_

#define T6030_CPU_COUNT       12
#define T6030_CLUSTER_COUNT    2

#define T6030_CLUSTER0_CORE_COUNT    6   // E-cores (Sawtooth, UID 0..5)
#define T6030_CLUSTER0_UID_BASE      0
#define T6030_CLUSTER0_L2_SIZE    0x00400000
#define T6030_CLUSTER0_EFFICIENCY    0

#define T6030_CLUSTER1_CORE_COUNT    6   // P-cores (Everest, UID 6..11; 5 live on 11C bin)
#define T6030_CLUSTER1_UID_BASE      6
#define T6030_CLUSTER1_L2_SIZE    0x01000000
#define T6030_CLUSTER1_EFFICIENCY    1

//
// Live J514s Aura boot reports "CPU init (MIDR: 0x611f0451 smp_id:0x6)" --
// cluster 1 P-core 0 (GET_MPIDR(0, 1, 1, 0), UID 6). ACPI 6.3 section
// 5.2.12.14 requires the bootstrap CPU's GICC to be the first entry in MADT.
//
#define T6030_BOOT_CPU_UID           6

//
// Synthetic vGICv3 startup-carrier apertures emulated by Aura (hv_vgic.c).
//
#define T6030_GICD_CARRIER_BASE      0x0000000F00000000ULL
#define T6030_GICR_CARRIER_BASE      0x0000000F10000000ULL
#define T6030_GICR_FRAME_SIZE        0x0000000000020000ULL

//
// Synthetic GICv2m MSI Frame for FEAT_NV2 GICv3 boots (bridged by Aura to
// T6030 /arm-io/apcie AIC3 MSI lines 1342..1357; T6030 error-handler uses
// 135/137/139/141 so [144..159] is collision-free and < 256 for MSIMAP).
//
#define T6030_GIC_V2M_BASE           0x00000000FFFFF000ULL
#define T6030_GIC_V2M_SPI_BASE       144U
#define T6030_GIC_V2M_SPI_COUNT      16U

//
// Architected GIC PPIs for the Windows GTDT / startup-carrier / native AIC3
// HAL extension contract (NTASI_GIC_GTDT_VIRTUAL_LINE == 27 in
// HalExtAppleInterruptController.c, matching T6031Topology.h).
// Firmware DXE keeps its private logical 17/18 sources in T6030FamilyPkg.dsc.inc.
//
#define T6030_GTDT_SECURE_EL1_GSIV    29
#define T6030_GTDT_NONSECURE_EL1_GSIV 30
#define T6030_GTDT_VIRTUAL_EL1_GSIV   27
#define T6030_GTDT_NONSECURE_EL2_GSIV 26

//
// Native AIC3 geometry (measured live on J514s / T6030).
//
#define T6030_AIC3_CHIP_ID           0x6030U
#define T6030_J514S_BOARD_ID         0x04U

#define T6030_AIC_BASE               0x0000000351000000ULL
#define T6030_AIC_SIZE               0x0000000000184000ULL
#define T6030_AIC3_CONTROLLER_BASE   T6030_AIC_BASE
#define T6030_AIC3_CONTROLLER_SIZE   T6030_AIC_SIZE

#define T6030_AIC3_EVENT_OFFSET      0x00040000U
#define T6030_AIC3_EVENT_BASE        0x0000000351040000ULL
#define T6030_AIC3_EVENT_SIZE        0x0000000000004000ULL

#define T6030_AIC3_CAP0_OFFSET       4U
#define T6030_AIC3_MAXNUMIRQ_OFFSET  12U
#define T6030_AIC3_CONFIG_OFFSET     0x00010000U

#define T6030_AIC3_NR_IRQ            1920U
#define T6030_AIC3_MAX_IRQ           4096U
#define T6030_AIC3_NR_DIE            1U
#define T6030_AIC3_MAX_DIE           8U

//
// Published-GSIV <-> physical-AIC-line aliases (the CSRT "ALI2" tail).
// Bit-identical to hv_aic_aliases_t6030[] in aura and ntasi_aic3_t6030_aliases() in Glass.
//
#define T6030_J514S_GSIV_USB0        997U
#define T6030_J514S_AIC_LINE_USB0   1087U
#define T6030_J514S_GSIV_USB1        995U
#define T6030_J514S_AIC_LINE_USB1   1145U
#define T6030_J514S_GSIV_USB2        994U
#define T6030_J514S_AIC_LINE_USB2   1203U
#define T6030_J514S_GSIV_DART_USB0   990U
#define T6030_J514S_AIC_LINE_DART_USB0 1091U
#define T6030_J514S_GSIV_DART_USB1   989U
#define T6030_J514S_AIC_LINE_DART_USB1 1149U
#define T6030_J514S_GSIV_DART_USB2   988U
#define T6030_J514S_AIC_LINE_DART_USB2 1207U

// USB4 / ACIO / TBT PCIe (21 aliases; skips 971/972 used by dart-apr/apr)
#define T6030_J514S_GSIV_ACIO0_RNE       987U
#define T6030_J514S_AIC_LINE_ACIO0_RNE  1131U
#define T6030_J514S_GSIV_ACIO0_RE        986U
#define T6030_J514S_AIC_LINE_ACIO0_RE   1130U
#define T6030_J514S_GSIV_ACIO0_RX0       985U
#define T6030_J514S_AIC_LINE_ACIO0_RX0  1111U
#define T6030_J514S_GSIV_ACIO0_TX0       984U
#define T6030_J514S_AIC_LINE_ACIO0_TX0  1099U
#define T6030_J514S_GSIV_DART_ACIO0      983U
#define T6030_J514S_AIC_LINE_DART_ACIO0 1126U
#define T6030_J514S_GSIV_APCIEC0         982U
#define T6030_J514S_AIC_LINE_APCIEC0    1076U
#define T6030_J514S_GSIV_DART_APCIEC0    981U
#define T6030_J514S_AIC_LINE_DART_APCIEC0 1077U
#define T6030_J514S_GSIV_ACIO1_RNE       980U
#define T6030_J514S_AIC_LINE_ACIO1_RNE  1189U
#define T6030_J514S_GSIV_ACIO1_RE        979U
#define T6030_J514S_AIC_LINE_ACIO1_RE   1188U
#define T6030_J514S_GSIV_ACIO1_RX0       978U
#define T6030_J514S_AIC_LINE_ACIO1_RX0  1169U
#define T6030_J514S_GSIV_ACIO1_TX0       977U
#define T6030_J514S_AIC_LINE_ACIO1_TX0  1157U
#define T6030_J514S_GSIV_DART_ACIO1      976U
#define T6030_J514S_AIC_LINE_DART_ACIO1 1184U
#define T6030_J514S_GSIV_APCIEC1         975U
#define T6030_J514S_AIC_LINE_APCIEC1    1134U
#define T6030_J514S_GSIV_DART_APCIEC1    974U
#define T6030_J514S_AIC_LINE_DART_APCIEC1 1135U
#define T6030_J514S_GSIV_ACIO2_RNE       973U
#define T6030_J514S_AIC_LINE_ACIO2_RNE  1247U
#define T6030_J514S_GSIV_ACIO2_RE        970U
#define T6030_J514S_AIC_LINE_ACIO2_RE   1246U
#define T6030_J514S_GSIV_ACIO2_RX0       969U
#define T6030_J514S_AIC_LINE_ACIO2_RX0  1227U
#define T6030_J514S_GSIV_ACIO2_TX0       968U
#define T6030_J514S_AIC_LINE_ACIO2_TX0  1215U
#define T6030_J514S_GSIV_DART_ACIO2      967U
#define T6030_J514S_AIC_LINE_DART_ACIO2 1242U
#define T6030_J514S_GSIV_APCIEC2         966U
#define T6030_J514S_AIC_LINE_APCIEC2    1192U
#define T6030_J514S_GSIV_DART_APCIEC2    965U
#define T6030_J514S_AIC_LINE_DART_APCIEC2 1193U

#define T6030_J514S_AIC_LINE_ANS     851U
#define T6030_J514S_AIC_LINE_UART0   866U
#define T6030_J514S_AIC_LINE_MTP     939U
#define T6030_J514S_AIC_LINE_DART_MTP 937U

#endif /* T6030_TOPOLOGY_H_ */
