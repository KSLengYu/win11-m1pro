/** @file
  Measured CPU topology and native AIC3 geometry for the Apple T6031 / J516c
  (MacBook Pro 16-inch, M3 Max, 16 CPU cores) platform.

  PROVENANCE
  ----------
  Every AIC3 value and bootstrap CPU ID below was read off live J516c hardware
  by Aura (src/aic.c, src/smp.c) and live macOS 27.2 ADT
  (adt-collection live/27.2/t6031-j516c.txt):

    Model: Mac15,9 / Target: J516c / Board-ID: 0x46 / Chip-ID: 0x6031
    CPU init (MIDR: 0x611f0492 smp_id:0x4) -- M3 Max Everest (P-core 0)
    AIC3 with 1/2 dies, 2528/4096 IRQs, reg_size:40004, config:10000,
    extintrcfg_stride:04a00, intmaskset_stride:04a00, intmaskclear_stride:04a00

  The same AIC3 values and published-GSIV <-> physical-AIC-line aliases are
  pinned driver-side by ntasi_aic3_t6031_fixture() / ntasi_aic3_t6031_aliases()
  in AuroraSilicon/drivers/AppleAic/aic3_platform.c and hypervisor-side by
  hv_aic_aliases_t6031[] in aura/src/hv/windows/hv_aic_alias.c.

  THE CORE COUNT IS THE DIE, NOT THE MACHINE
  AcpiPlatformDxe trims the MADT to the CPUs the live ADT reports before
  installing it, so the die-sized 16-core table is also safe for binned T6034
  (14-core) SKUs.

  EFFICIENCY CLASS
  ACPI 6.3 defines a LOWER Processor Power Efficiency Class as MORE efficient,
  so E-cores are 0 and P-cores are 1.

 * Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

#ifndef T6031_TOPOLOGY_H_
#define T6031_TOPOLOGY_H_

#define T6031_CPU_COUNT       16
#define T6031_CLUSTER_COUNT    3

#define T6031_CLUSTER0_CORE_COUNT    4   // E-cores (Sawtooth, UID 0..3)
#define T6031_CLUSTER0_UID_BASE      0
#define T6031_CLUSTER0_L2_SIZE    0x00400000
#define T6031_CLUSTER0_EFFICIENCY    0

#define T6031_CLUSTER1_CORE_COUNT    6   // P-cores (Everest, UID 4..9)
#define T6031_CLUSTER1_UID_BASE      4
#define T6031_CLUSTER1_L2_SIZE    0x01000000
#define T6031_CLUSTER1_EFFICIENCY    1

#define T6031_CLUSTER2_CORE_COUNT    6   // P-cores (Everest, UID 10..15)
#define T6031_CLUSTER2_UID_BASE     10
#define T6031_CLUSTER2_L2_SIZE    0x01000000
#define T6031_CLUSTER2_EFFICIENCY    1

//
// Live J516c Aura boot reports "CPU init (MIDR: 0x611f0492 smp_id:0x4)" --
// cluster 1 P-core 0 (GET_MPIDR(0, 1, 1, 0), UID 4).  ACPI 6.3 section
// 5.2.12.14 requires the bootstrap CPU's GICC to be the first entry in MADT.
//
#define T6031_BOOT_CPU_UID           4

//
// Synthetic vGICv3 startup-carrier apertures emulated by Aura (hv_vgic.c).
// Keep aligned with T6031FamilyPkg.dsc.inc PcdGicDistributorBase /
// PcdGicRedistributorsBase.
//
#define T6031_GICD_CARRIER_BASE      0x0000000F00000000ULL
#define T6031_GICR_CARRIER_BASE      0x0000000F10000000ULL
#define T6031_GICR_FRAME_SIZE        0x0000000000020000ULL

//
// Synthetic GICv2m MSI frame emulated by Aura (hv_vgic.c) for T6031 apcie0
// PCIe MSI delivery under FEAT_NV2 GICv3 (BCM4388 Wi-Fi/BT + GL9755 SDXC).
// MSI_SETSPI_NS lands at 0xFFFFF040, inside DART SID-1's 16 KiB MSI page
// (0xFFFFC000..0xFFFFFFFF) and matched by apcie0 PORT_T602X_MSIADDR.
// SPIs [136..151] are verified unused in live J516c 27.2 ADT and within
// T6031's 256-entry PORT_T602X_MSIMAP table.
//
#define T6031_GIC_V2M_BASE           0x00000000FFFFF000ULL
#define T6031_GIC_V2M_SPI_BASE       136U
#define T6031_GIC_V2M_SPI_COUNT      16U

//
// Architected GIC PPIs for the Windows GTDT / startup-carrier / native AIC3
// HAL extension contract (NTASI_GIC_GTDT_VIRTUAL_LINE == 27 in
// HalExtAppleInterruptController.c, matching T6020J414sTopology.h).
// Firmware DXE keeps its private logical 17/18 sources in T6031FamilyPkg.dsc.inc.
//
#define T6031_GTDT_SECURE_EL1_GSIV    29
#define T6031_GTDT_NONSECURE_EL1_GSIV 30
#define T6031_GTDT_VIRTUAL_EL1_GSIV   27
#define T6031_GTDT_NONSECURE_EL2_GSIV 26

//
// ---------------------------------------------------------------------------
// Native AIC3 geometry (measured live on J516c / T6031).
// ---------------------------------------------------------------------------
//
#define T6031_AIC3_CHIP_ID           0x6031U
#define T6031_J516C_BOARD_ID         0x46U    // Aura: "Board-ID: 0x46"

#define T6031_AIC_BASE               0x0000000292400000ULL
#define T6031_AIC_SIZE               0x00000000001CC000ULL
#define T6031_AIC3_CONTROLLER_BASE   T6031_AIC_BASE
#define T6031_AIC3_CONTROLLER_SIZE   T6031_AIC_SIZE

#define T6031_AIC3_EVENT_OFFSET      0x00040000U
#define T6031_AIC3_EVENT_BASE        0x0000000292440000ULL
#define T6031_AIC3_EVENT_SIZE        0x0000000000004000ULL

#define T6031_AIC3_CAP0_OFFSET       4U
#define T6031_AIC3_MAXNUMIRQ_OFFSET  12U
#define T6031_AIC3_CONFIG_OFFSET     0x00010000U   // ADT extint-baseaddress

#define T6031_AIC3_NR_IRQ            2528U
#define T6031_AIC3_MAX_IRQ           4096U
#define T6031_AIC3_NR_DIE            1U
#define T6031_AIC3_MAX_DIE           2U

#define T6031_AIC3_EXTINTRCFG_STRIDE   0x00004A00U
#define T6031_AIC3_INTMASKSET_STRIDE   0x00004A00U
#define T6031_AIC3_INTMASKCLEAR_STRIDE 0x00004A00U
#define T6031_AIC3_HWSTATE_STRIDE      0x00004A00U

//
// Aura reserves the top 2 * MAX_CPUS (MAX_CPUS == 64 in aura src/smp_asm.h)
// lines for its own timer software IRQs: [2400, 2528).
//
#define T6031_AURA_MAX_CPUS          64U
#define T6031_AIC3_AURA_SWIRQ_BASE   (T6031_AIC3_NR_IRQ - 2U * T6031_AURA_MAX_CPUS)
#define T6031_AIC3_AURA_SWIRQ_LIMIT  T6031_AIC3_NR_IRQ

//
// ---------------------------------------------------------------------------
// Published-GSIV <-> physical-AIC-line aliases (the CSRT "ALI2" tail).
// ---------------------------------------------------------------------------
//
// Bit-identical to hv_aic_aliases_t6031[] in aura src/hv/windows/hv_aic_alias.c
// and ntasi_aic3_t6031_aliases() in AuroraSilicon/drivers/AppleAic/aic3_platform.c.
// All 25 published GSIVs (970..977, 979..982, 985..997) were verified free
// against every `interrupts` property in live macOS 27.2 J516c ADT (636
// distinct lines; note 983/984 are identity-mapped to ANE0/dart-ane0).
//
// Note: dockchannel-mtp (676), nub-spmi-a0/a1 (763/765), and acio0..2-cpu
// mailbox lines (861/862, 869/870, 877/878) are < 1020 and identity-mapped,
// needing no CSRT alias entry.
//
#define T6031_J516C_GSIV_ANS               996U
#define T6031_J516C_AIC_LINE_ANS          2366U   // /arm-io/ans, interrupts[4]

#define T6031_J516C_GSIV_USB0              997U
#define T6031_J516C_AIC_LINE_USB0         1362U   // /arm-io/usb-drd0, interrupts[0]

#define T6031_J516C_GSIV_USB1              995U
#define T6031_J516C_AIC_LINE_USB1         1390U   // /arm-io/usb-drd1, interrupts[0]

#define T6031_J516C_GSIV_USB2              994U
#define T6031_J516C_AIC_LINE_USB2         1418U   // /arm-io/usb-drd2, interrupts[0]

#define T6031_J516C_GSIV_DCP               993U
#define T6031_J516C_AIC_LINE_DCP          1032U   // /arm-io/dcp recv-not-empty

#define T6031_J516C_GSIV_GFX               992U
#define T6031_J516C_AIC_LINE_GFX          1246U   // /arm-io/gfx-asc recv-not-empty

#define T6031_J516C_GSIV_UART0             991U
#define T6031_J516C_AIC_LINE_UART0        1303U   // /arm-io/uart0

#define T6031_J516C_GSIV_DART_USB0         990U
#define T6031_J516C_AIC_LINE_DART_USB0    1366U   // /arm-io/dart-usb0

#define T6031_J516C_GSIV_DART_USB1         989U
#define T6031_J516C_AIC_LINE_DART_USB1    1394U   // /arm-io/dart-usb1

#define T6031_J516C_GSIV_DART_USB2         988U
#define T6031_J516C_AIC_LINE_DART_USB2    1422U   // /arm-io/dart-usb2

#define T6031_J516C_GSIV_ACIO0_TX0         987U
#define T6031_J516C_AIC_LINE_ACIO0_TX0    1540U   // /arm-io/acio0 NHI TX0

#define T6031_J516C_GSIV_ACIO0_RX0         986U
#define T6031_J516C_AIC_LINE_ACIO0_RX0    1552U   // /arm-io/acio0 NHI RX0

#define T6031_J516C_GSIV_DART_ACIO0        985U
#define T6031_J516C_AIC_LINE_DART_ACIO0   1567U   // /arm-io/dart-acio0

#define T6031_J516C_GSIV_APCIEC0           982U
#define T6031_J516C_AIC_LINE_APCIEC0      1347U   // /arm-io/apciec0

#define T6031_J516C_GSIV_DART_APCIEC0      981U
#define T6031_J516C_AIC_LINE_DART_APCIEC0 1348U   // /arm-io/dart-apciec0

#define T6031_J516C_GSIV_ACIO1_TX0         980U
#define T6031_J516C_AIC_LINE_ACIO1_TX0    1588U   // /arm-io/acio1 NHI TX0

#define T6031_J516C_GSIV_ACIO1_RX0         979U
#define T6031_J516C_AIC_LINE_ACIO1_RX0    1600U   // /arm-io/acio1 NHI RX0

#define T6031_J516C_GSIV_DART_ACIO1        977U
#define T6031_J516C_AIC_LINE_DART_ACIO1   1615U   // /arm-io/dart-acio1

#define T6031_J516C_GSIV_APCIEC1           976U
#define T6031_J516C_AIC_LINE_APCIEC1      1375U   // /arm-io/apciec1

#define T6031_J516C_GSIV_DART_APCIEC1      975U
#define T6031_J516C_AIC_LINE_DART_APCIEC1 1376U   // /arm-io/dart-apciec1

#define T6031_J516C_GSIV_ACIO2_TX0         974U
#define T6031_J516C_AIC_LINE_ACIO2_TX0    1636U   // /arm-io/acio2 NHI TX0

#define T6031_J516C_GSIV_ACIO2_RX0         973U
#define T6031_J516C_AIC_LINE_ACIO2_RX0    1648U   // /arm-io/acio2 NHI RX0

#define T6031_J516C_GSIV_DART_ACIO2        972U
#define T6031_J516C_AIC_LINE_DART_ACIO2   1663U   // /arm-io/dart-acio2

#define T6031_J516C_GSIV_APCIEC2           971U
#define T6031_J516C_AIC_LINE_APCIEC2      1403U   // /arm-io/apciec2

#define T6031_J516C_GSIV_DART_APCIEC2      970U
#define T6031_J516C_AIC_LINE_DART_APCIEC2 1404U   // /arm-io/dart-apciec2

#define T6031_J516C_AIC_LINE_MTP           676U   // /arm-io/dockchannel-mtp (< 1020, identity)
#define T6031_J516C_AIC_LINE_SPMI_A0       763U   // /arm-io/nub-spmi-a0 (< 1020, identity)
#define T6031_J516C_AIC_LINE_SPMI_A1       765U   // /arm-io/nub-spmi-a1 (< 1020, identity)

#define T6031_J516C_ALIAS_COUNT             25U

#endif /* T6031_TOPOLOGY_H_ */
