/** @file
  Unified Apple Silicon Dynamic USB-C & USB4/Thunderbolt ACPI Publisher.

  Extracts live iBoot ADT tunables and router DROM into two 64 KiB
  EfiReservedMemoryType handoff buffers (one for TYPC, one for USB4) and
  dynamically installs their SSDTs with exact, disjoint MMIO windows and
  verified Aura AIC3 GSIVs driven from a declarative per-board descriptor.

  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

#include <PiDxe.h>
#include <IndustryStandard/Acpi.h>
#include <Library/AmlLib/AmlLib.h>
#include <Library/AppleDTLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Drivers/AppleAnsPmgrDomain.h>
#include <Protocol/AuroraUsb4Policy.h>

#include "AuraUsbAcpiPublisher.h"

#define AURA_USB_MAX_PORTS_CAP       4U
#define AURA_USB_MAX_SECTIONS_CAP    128U
#define AURA_USB_USB4_IRQS_PER_PORT  7U
#define AURA_USB_MAX_TYPEC_IRQS      2U

/* T8122/T8142 CIO RX lane quirk from Aura kboot_atc.c: clear BIT(1) at +0x480. */
#define AUSPMA_RX_TOP_PMAFSM_RX_CTRL                     0x480U
#define AUSPMA_RX_TOP_PMAFSM_RX_CTRL_EQ_CDRLOCK_ON_START (1U << 1)

STATIC CONST EFI_GUID  mDsdPropertiesGuid = {
  0xdaffd814, 0x6eba, 0x4d8c,
  { 0x8a, 0x91, 0xbc, 0x9b, 0xbf, 0x4a, 0xa3, 0x01 }
};

#pragma pack(push, 1)
typedef struct {
  UINT32  Location; /* [23:0]=offset, [31:24]=width_bits */
  UINT32  Mask;
  UINT32  Value;
} ADT_COMPACT_TUNABLE;

typedef struct {
  UINT32  Offset;
  UINT32  SizeBytes;
  UINT64  Mask;
  UINT64  Value;
} ADT_LOCAL_TUNABLE;
#pragma pack(pop)

typedef struct {
  CONST CHAR8  *AdtName;
  UINT16       SectionId;
  UINT32       RegOffset;
  UINT32       RegSize;
  BOOLEAN      LocalFormat; /* TRUE = 24-byte ADT_LOCAL_TUNABLE, FALSE = 12-byte ADT_COMPACT_TUNABLE */
} TUNABLE_SPEC;

typedef struct {
  UINT64  Base;
  UINT64  Size;
} AURA_USB_MMIO_WINDOW;

typedef struct {
  UINT64   Offset;
  UINT64   Size;
  BOOLEAN  IsAxi2af;
} AURA_USB_PORT_WINDOW;

typedef struct {
  UINT32                      ChipId;
  UINT32                      BoardId;
  CONST CHAR8                 *BoardName;
  CONST CHAR8                 *PolicyChosenProp; /* Optional /chosen u32 == 1 opt-in */
  UINT32                      MaxPorts;
  UINT32                      MaxSections;

  CONST CHAR8                 *TypecOemTableId;
  CONST CHAR8                 *TypecHid;
  CONST CHAR8                 *TypecCid; /* Optional _CID for generic ADT boards */
  CONST CHAR8                 *Usb4OemTableId;
  CONST CHAR8                 *Usb4Hid;
  CONST CHAR8                 *Usb4Cid;  /* Optional _CID for generic ADT boards */

  UINT64                      AtcPortBase;
  UINT64                      AtcPortStride;
  UINT64                      PortAtcBase[AURA_USB_MAX_PORTS_CAP]; /* Optional per-port override (0 => Base + p*Stride) */
  UINT32                      Axi2afAliasPort; /* 0xFF if none */
  UINT64                      Axi2afAliasIpa;

  /* TYPC shared resources: 3 pre-handoff, handoff at index 3, optional 1 post-handoff. */
  AURA_USB_MMIO_WINDOW        TypecPreHandoffMmio[3];
  AURA_USB_MMIO_WINDOW        TypecPostHandoffMmio; /* Size == 0 if absent */
  CONST AURA_USB_PORT_WINDOW  *TypecPortWindows;
  UINTN                       TypecPortWindowCount;
  UINT32                      TypecIrqs[AURA_USB_MAX_TYPEC_IRQS];
  UINTN                       TypecIrqCount;

  /* USB4 shared resources: 3 pre-handoff, handoff at index 3, optional 1 post-handoff. */
  AURA_USB_MMIO_WINDOW        Usb4PreHandoffMmio[3];
  AURA_USB_MMIO_WINDOW        Usb4PostHandoffMmio; /* Size == 0 if absent */
  CONST AURA_USB_MMIO_WINDOW  *Usb4PortWindows;    /* Offsets relative to AtcPortBase + p * Stride */
  UINTN                       Usb4PortWindowCount;
  UINT64                      EcamBase;
  UINT64                      EcamStride;
  UINT64                      EcamMapSize;
  UINT32                      Usb4PortIrqs[AURA_USB_MAX_PORTS_CAP][AURA_USB_USB4_IRQS_PER_PORT];
  UINT32                      Apciec0MsiGsivBase;  /* 0 if not emitted */

  BOOLEAN                     HasLioaTunable;
  CONST TUNABLE_SPEC          *AcioTunables;
  UINTN                       AcioTunableCount;
  CONST TUNABLE_SPEC          *ApciecTunables;
  UINTN                       ApciecTunableCount;
  UINT32                      DartTunableRegSize;

  /* Optional per-port absolute MMIO tables populated from live ADT when
   * UseDynamicPortWindows is TRUE (zero stride assumptions across SoCs). */
  BOOLEAN                     UseDynamicPortWindows;
  AURA_USB_MMIO_WINDOW        DynTypecPortMmio[AURA_USB_MAX_PORTS_CAP][7];
  AURA_USB_MMIO_WINDOW        DynUsb4PortMmio[AURA_USB_MAX_PORTS_CAP][15];
  UINT64                      DynEcamBase[AURA_USB_MAX_PORTS_CAP];
  /* Optional PMGR / CIO-reset metadata for AURA_USBC_SEC_HW_DESC. */
  BOOLEAN                     HasDynPmgrLayout;
  UINT32                      DynPmgrPortStride;
  UINT32                      DynPmgrCioSubOff;
  UINT32                      DynPmgrPcieSubOff;
  UINT32                      DynPmgrCioUsbSubOff;
  UINT8                       DynPmgrPortSlot[AURA_USB_MAX_PORTS_CAP];
  BOOLEAN                     HasDynCioReset;
  UINT32                      DynCioResetReg;
  UINT8                       DynCioReqStride;
  UINT8                       DynCioBusyBaseBit;
  UINT8                       DynCioBusyStride;
  UINT32                      DynCioPreBusyMask;
} AURA_USB_BOARD_DESC;

/* ATCPHY tunable table matching Aura src/kboot_atc.c atc_tunables_t8122[]. */
STATIC CONST TUNABLE_SPEC  mAtcPhyLioaTunable = {
  "tunable_ATCAXI2AF_LIOA_IOA", AURA_USBC_SEC_ATCPHY_LIOA, 0x00000U, 0x04000U, FALSE
};

STATIC CONST TUNABLE_SPEC  mAtcPhyTunables[] = {
  { "tunable_ATC0AXI2AF",          AURA_USBC_SEC_ATCPHY_AXI2AF,    0x00000U, 0x08000U, FALSE },
  { "tunable_ATC_FABRIC",          AURA_USBC_SEC_ATCPHY_COMMON_B,  0x44000U, 0x04000U, FALSE },
  { "tunable_CIO3PLL_CORE",        AURA_USBC_SEC_ATCPHY_COMMON_B,  0x02A00U, 0x00200U, FALSE },
  { "tunable_CIO3PLL_TOP",         AURA_USBC_SEC_ATCPHY_COMMON_B,  0x02800U, 0x00200U, FALSE },
  { "tunable_ACIOPHY_LANE_USBC0",  AURA_USBC_SEC_ATCPHY_COMMON_B,  0x05000U, 0x01000U, FALSE },
  { "tunable_ACIOPHY_PLL_TOP",     AURA_USBC_SEC_ATCPHY_COMMON_B,  0x01000U, 0x04000U, FALSE },
  { "tunable_ACIOPHY_TOP",         AURA_USBC_SEC_ATCPHY_COMMON_B,  0x00000U, 0x04000U, FALSE },
  { "tunable_AUSCMN_DIG",          AURA_USBC_SEC_ATCPHY_COMMON_B,  0x00800U, 0x00200U, FALSE },
  { "tunable_AUSPLL_CORE",         AURA_USBC_SEC_ATCPHY_COMMON_B,  0x02200U, 0x04000U, FALSE },
  { "tunable_AUX_TOP",             AURA_USBC_SEC_ATCPHY_COMMON_B,  0x16000U, 0x04000U, FALSE },
  { "tunable_AUSCMN_SHM",          AURA_USBC_SEC_ATCPHY_COMMON_B,  0x00A00U, 0x00200U, FALSE },
  { "tunable_CLKMON_CFG",          AURA_USBC_SEC_ATCPHY_COMMON_B,  0x02600U, 0x00100U, FALSE },
  { "tunable_CIO_SHIM",            AURA_USBC_SEC_ATCPHY_COMMON_B,  0x04000U, 0x04000U, FALSE },
  { "tunable_LN0_RX_TOP_USB_DFLT", AURA_USBC_SEC_ATCPHY_LANE0_USB, 0x09000U, 0x01000U, FALSE },
  { "tunable_LN0_RX_TOP_USB_EQA",  AURA_USBC_SEC_ATCPHY_LANE0_USB, 0x09000U, 0x01000U, FALSE },
  { "tunable_LN0_RX_EQ_USB_EQA",   AURA_USBC_SEC_ATCPHY_LANE0_USB, 0x0A000U, 0x01000U, FALSE },
  { "tunable_LN0_RX_SHM_USB_DFLT", AURA_USBC_SEC_ATCPHY_LANE0_USB, 0x0B000U, 0x01000U, FALSE },
  { "tunable_LN0_TX_TOP_USB_DFLT", AURA_USBC_SEC_ATCPHY_LANE0_USB, 0x0C000U, 0x01000U, FALSE },
  { "tunable_LN0_TX_SHM_USB_DFLT", AURA_USBC_SEC_ATCPHY_LANE0_USB, 0x0D000U, 0x01000U, FALSE },
  { "tunable_LN0_RX_TOP_CIO_DFLT", AURA_USBC_SEC_ATCPHY_LANE0_CIO, 0x09000U, 0x01000U, FALSE },
  { "tunable_LN0_RX_EQ_CIO_EQA",   AURA_USBC_SEC_ATCPHY_LANE0_CIO, 0x0A000U, 0x01000U, FALSE },
  { "tunable_LN0_RX_SHM_CIO_DFLT", AURA_USBC_SEC_ATCPHY_LANE0_CIO, 0x0B000U, 0x01000U, FALSE },
  { "tunable_LN0_TX_TOP_CIO_DFLT", AURA_USBC_SEC_ATCPHY_LANE0_CIO, 0x0C000U, 0x01000U, FALSE },
  { "tunable_LN0_TX_SHM_CIO_DFLT", AURA_USBC_SEC_ATCPHY_LANE0_CIO, 0x0D000U, 0x01000U, FALSE },
  { "tunable_LN1_RX_TOP_USB_DFLT", AURA_USBC_SEC_ATCPHY_LANE1_USB, 0x10000U, 0x01000U, FALSE },
  { "tunable_LN1_RX_TOP_USB_EQA",  AURA_USBC_SEC_ATCPHY_LANE1_USB, 0x10000U, 0x01000U, FALSE },
  { "tunable_LN1_RX_EQ_USB_EQA",   AURA_USBC_SEC_ATCPHY_LANE1_USB, 0x11000U, 0x01000U, FALSE },
  { "tunable_LN1_RX_SHM_USB_DFLT", AURA_USBC_SEC_ATCPHY_LANE1_USB, 0x12000U, 0x01000U, FALSE },
  { "tunable_LN1_TX_TOP_USB_DFLT", AURA_USBC_SEC_ATCPHY_LANE1_USB, 0x13000U, 0x01000U, FALSE },
  { "tunable_LN1_TX_SHM_USB_DFLT", AURA_USBC_SEC_ATCPHY_LANE1_USB, 0x14000U, 0x01000U, FALSE },
  { "tunable_LN1_RX_TOP_CIO_DFLT", AURA_USBC_SEC_ATCPHY_LANE1_CIO, 0x10000U, 0x01000U, FALSE },
  { "tunable_LN1_RX_EQ_CIO_EQA",   AURA_USBC_SEC_ATCPHY_LANE1_CIO, 0x11000U, 0x01000U, FALSE },
  { "tunable_LN1_RX_SHM_CIO_DFLT", AURA_USBC_SEC_ATCPHY_LANE1_CIO, 0x12000U, 0x01000U, FALSE },
  { "tunable_LN1_TX_TOP_CIO_DFLT", AURA_USBC_SEC_ATCPHY_LANE1_CIO, 0x13000U, 0x01000U, FALSE },
  { "tunable_LN1_TX_SHM_CIO_DFLT", AURA_USBC_SEC_ATCPHY_LANE1_CIO, 0x14000U, 0x01000U, FALSE },
  { "tunable_USB2PHY_DFLT",        AURA_USBC_SEC_ATCPHY_USB2_DFLT, 0x00000U, 0x04000U, FALSE },
  { "tunable_USB2PHY_HOST",        AURA_USBC_SEC_ATCPHY_USB2_HOST, 0x00000U, 0x04000U, FALSE },
  { "tunable_USB2PHY_DEV",         AURA_USBC_SEC_ATCPHY_USB2_DEV,  0x00000U, 0x04000U, FALSE },
};

STATIC CONST TUNABLE_SPEC  mDrdTunables[] = {
  { "tunable_DRD_USB31_GBL_DEFAULT", AURA_USBC_SEC_DWC3_GBL_DFLT,    0x00000U, 0x00600U, FALSE },
  { "tunable_DRD_USB31_GBL_HOST",    AURA_USBC_SEC_DWC3_GBL_HOST,    0x00000U, 0x00600U, FALSE },
  { "tunable_LINK_REGS_DEFAULT",     AURA_USBC_SEC_DWC3_LINK_DFLT,   0x00000U, 0x00800U, FALSE },
  { "tunable_DRD_USB31_DBG_DEFAULT", AURA_USBC_SEC_DWC3_DBG_DFLT,    0x00000U, 0x00800U, FALSE },
  { "tunable_PIPE_HANDLER_DEFAULT",  AURA_USBC_SEC_DWC3_PIPEHANDLER, 0x00000U, 0x04000U, FALSE },
  { "tunable_DRD_USB31_CFG_HOST",    AURA_USBC_SEC_DWC3_CFG_HOST,    0x00000U, 0x04000U, FALSE },
};

/* ACIO v2 (T8142 / J813) tunables matching Aura src/kboot.c usb4_rc_tunables & usb4_v2_nhi_tunables. */
STATIC CONST TUNABLE_SPEC  mAcioV2Tunables[] = {
  { "top_tunables",                   AURA_USBC_SEC_ACIO_RC,           0x00000U, 0x04000U, TRUE },
  { "hbw_fabric_tunables",            AURA_USBC_SEC_ACIO_RC,           0x04000U, 0x04000U, TRUE },
  { "lbw_fabric_tunables",            AURA_USBC_SEC_ACIO_RC,           0x08000U, 0x04000U, TRUE },
  { "hi_up_tx_desc_fabric_tunables",  AURA_USBC_SEC_ACIO_NHI,          0xE8000U, 0x04000U, TRUE },
  { "hi_up_tx_data_fabric_tunables",  AURA_USBC_SEC_ACIO_NHI,          0xEC000U, 0x04000U, TRUE },
  { "hi_up_rx_desc_fabric_tunables",  AURA_USBC_SEC_ACIO_NHI,          0xF0000U, 0x04000U, TRUE },
  { "hi_up_wr_fabric_tunables",       AURA_USBC_SEC_ACIO_NHI,          0xF4000U, 0x04000U, TRUE },
  { "hi_up_merge_fabric_tunables",    AURA_USBC_SEC_ACIO_NHI,          0xF8000U, 0x04000U, TRUE },
  { "hi_dn_merge_fabric_tunables",    AURA_USBC_SEC_ACIO_NHI,          0xFC000U, 0x04000U, TRUE },
  { "fw_int_ctl_management_tunables", AURA_USBC_SEC_ACIO_NHI,          0x04000U, 0x04000U, TRUE },
  { "pcie_adapter_regs_tunables",     AURA_USBC_SEC_ACIO_PCIE_ADAPTER, 0x00000U, 0x04000U, TRUE },
  { "pcie_router_ap_fw",              AURA_USBC_SEC_ACIO_ROUTER_AP_FW, 0x00000U, 0x04000U, TRUE },
};

/* ACIO v1 (T6031 / J516c) tunables: note TX/RX desc fabric offsets are swapped vs ACIO v2. */
STATIC CONST TUNABLE_SPEC  mAcioV1Tunables[] = {
  { "top_tunables",                   AURA_USBC_SEC_ACIO_RC,           0x00000U, 0x04000U, TRUE },
  { "hbw_fabric_tunables",            AURA_USBC_SEC_ACIO_RC,           0x04000U, 0x04000U, TRUE },
  { "lbw_fabric_tunables",            AURA_USBC_SEC_ACIO_RC,           0x08000U, 0x04000U, TRUE },
  { "hi_up_tx_desc_fabric_tunables",  AURA_USBC_SEC_ACIO_NHI,          0xF0000U, 0x04000U, TRUE },
  { "hi_up_tx_data_fabric_tunables",  AURA_USBC_SEC_ACIO_NHI,          0xEC000U, 0x04000U, TRUE },
  { "hi_up_rx_desc_fabric_tunables",  AURA_USBC_SEC_ACIO_NHI,          0xE8000U, 0x04000U, TRUE },
  { "hi_up_wr_fabric_tunables",       AURA_USBC_SEC_ACIO_NHI,          0xF4000U, 0x04000U, TRUE },
  { "hi_up_merge_fabric_tunables",    AURA_USBC_SEC_ACIO_NHI,          0xF8000U, 0x04000U, TRUE },
  { "hi_dn_merge_fabric_tunables",    AURA_USBC_SEC_ACIO_NHI,          0xFC000U, 0x04000U, TRUE },
  { "fw_int_ctl_management_tunables", AURA_USBC_SEC_ACIO_NHI,          0x04000U, 0x04000U, TRUE },
  { "pcie_adapter_regs_tunables",     AURA_USBC_SEC_ACIO_PCIE_ADAPTER, 0x00000U, 0x04000U, TRUE },
};

STATIC CONST TUNABLE_SPEC  mApciecV2Tunables[] = {
  { "atc-apcie-rc-tunables",     AURA_USBC_SEC_APCIEC_RC,        0x00000U, 0x04000U, TRUE },
  { "atc-apcie-fabric-tunables", AURA_USBC_SEC_APCIEC_FABRIC,    0x00000U, 0x04000U, TRUE },
  { "atc-apcie-debug-tunables",  AURA_USBC_SEC_APCIEC_DEBUG,     0x00000U, 0x02000U, TRUE },
  { "apcie-config-tunables",     AURA_USBC_SEC_APCIEC_PORT0_CFG, 0x00000U, 0x04000U, TRUE },
};

STATIC CONST TUNABLE_SPEC  mApciecV1Tunables[] = {
  { "atc-apcie-rc-tunables",     AURA_USBC_SEC_APCIEC_RC,        0x00000U, 0x04000U, TRUE },
  { "atc-apcie-fabric-tunables", AURA_USBC_SEC_APCIEC_FABRIC,    0x00000U, 0x04000U, TRUE },
  { "atc-apcie-debug-tunables",  AURA_USBC_SEC_APCIEC_DEBUG,     0x00000U, 0x04000U, TRUE },
  { "apcie-config-tunables",     AURA_USBC_SEC_APCIEC_PORT0_CFG, 0x00000U, 0x08000U, TRUE },
};

/* Per-port TYPC MMIO windows (relative to AtcPortBase + p * AtcPortStride).
 * Shared across T8142 boards (J813, J815) that use the same SoC ATC block. */
STATIC CONST AURA_USB_PORT_WINDOW  mT8142TypecPortWindows[] = {
  { 0x03000000ULL, 0x58000ULL, FALSE }, /* core + dpxbar + lpdptx */
  { 0x00000000ULL, 0x08000ULL, TRUE  }, /* axi2af */
  { 0x00020000ULL, 0x04000ULL, FALSE }, /* lioa */
  { 0x02A90000ULL, 0x04000ULL, FALSE }, /* usb2phy */
  { 0x02800000ULL, 0x04000ULL, FALSE }, /* usb2_evt (digital) */
  { 0x02A84000ULL, 0x04000ULL, FALSE }, /* pipehandler */
  { 0x02200000ULL, 0x04000ULL, FALSE }, /* drd_cfg */
};

STATIC CONST AURA_USB_PORT_WINDOW  mT8152TypecPortWindows[] = {
  { 0x03000000ULL, 0x58000ULL, FALSE }, /* core + dpxbar + lpdptx */
  { 0x00000000ULL, 0x08000ULL, TRUE  }, /* axi2af */
  { 0x00020000ULL, 0x04000ULL, FALSE }, /* lioa */
  { 0x02418000ULL, 0x04000ULL, FALSE }, /* usb2phy (atc-phy reg[0]) */
  { 0x02410000ULL, 0x04000ULL, FALSE }, /* usb2_evt (usb-drd reg[5]) */
  { 0x02448000ULL, 0x04000ULL, FALSE }, /* pipehandler (atc-phy reg[1]) */
  { 0x02440000ULL, 0x04000ULL, FALSE }, /* drd_cfg (usb-drd reg[1]) */
};

STATIC CONST AURA_USB_MMIO_WINDOW  mT8152Usb4PortWindows[] = {
  { 0x01F00000ULL, 0x100000ULL }, /* 0: acio NHI (Type 7) */
  { 0x01AC0000ULL, 0x00C000ULL }, /* 1: acio RC (top + hbw + lbw) */
  { 0x01E44000ULL, 0x004000ULL }, /* 2: acio pcie_adapter */
  { 0x01C80000ULL, 0x004000ULL }, /* 3: acio aux / router_ap_fw */
  { 0x01100000ULL, 0x004000ULL }, /* 4: acio-cpu cpu */
  { 0x01178000ULL, 0x004000ULL }, /* 5: acio-cpu mbox (acio-cpu reg[0]) */
  { 0x01080000ULL, 0x026000ULL }, /* 6: acio SRAM */
  { 0x01A80000ULL, 0x00C000ULL }, /* 7: dart-acio (Gen3 DART) */
  { 0x04034000ULL, 0x004000ULL }, /* 8: apciec RC */
  { 0x04020000ULL, 0x008000ULL }, /* 9: apciec port0 */
  { 0x04038000ULL, 0x004000ULL }, /* 10: apciec fabric */
  { 0x0402C000ULL, 0x004000ULL }, /* 11: apciec ltssm */
  { 0x04000000ULL, 0x00C000ULL }, /* 12: dart-apciec (Gen3 DART) */
};

STATIC CONST AURA_USB_PORT_WINDOW  mJ516cTypecPortWindows[] = {
  { 0x03000000ULL, 0x58000ULL, FALSE }, /* core + dpxbar + lpdptx */
  { 0x00000000ULL, 0x08000ULL, TRUE  }, /* axi2af (Port 2 uses Stage-2 alias clear of vGIC GICD) */
  { 0x02A90000ULL, 0x04000ULL, FALSE }, /* usb2phy */
  { 0x02800000ULL, 0x04000ULL, FALSE }, /* usb2_evt (digital) */
  { 0x02A84000ULL, 0x04000ULL, FALSE }, /* pipehandler */
  { 0x02200000ULL, 0x04000ULL, FALSE }, /* drd_cfg */
};

/* Per-port USB4 ATC-relative MMIO windows (ECAM appended per port after these).
 * Shared across T8142 boards (J813, J815) that use the same SoC ATC block. */
STATIC CONST AURA_USB_MMIO_WINDOW  mT8142Usb4PortWindows[] = {
  { 0x01F00000ULL, 0x100000ULL }, /* 0: acio NHI (Type 7) */
  { 0x01AC0000ULL, 0x00C000ULL }, /* 1: acio RC (top + hbw + lbw) */
  { 0x01E44000ULL, 0x004000ULL }, /* 2: acio pcie_adapter */
  { 0x01C80000ULL, 0x004000ULL }, /* 3: acio aux / router_ap_fw */
  { 0x01100000ULL, 0x004000ULL }, /* 4: acio-cpu cpu */
  { 0x01108000ULL, 0x004000ULL }, /* 5: acio-cpu mbox */
  { 0x01080000ULL, 0x026000ULL }, /* 6: acio SRAM (__DATA, iova 0x10000000, size 0x26000) */
  { 0x01A80000ULL, 0x00C000ULL }, /* 7: dart-acio */
  { 0x04034000ULL, 0x004000ULL }, /* 8: apciec RC */
  { 0x04020000ULL, 0x008000ULL }, /* 9: apciec port0 */
  { 0x04038000ULL, 0x004000ULL }, /* 10: apciec fabric */
  { 0x0402C000ULL, 0x004000ULL }, /* 11: apciec ltssm */
  { 0x04000000ULL, 0x00C000ULL }, /* 12: dart-apciec */
};

STATIC CONST AURA_USB_MMIO_WINDOW  mJ516cUsb4PortWindows[] = {
  { 0x01F00000ULL, 0x100000ULL }, /* 0: acio NHI (ACIO v1) */
  { 0x01DB0000ULL, 0x030004ULL }, /* 1: acio PDF */
  { 0x01AC0000ULL, 0x00C000ULL }, /* 2: acio RC (top + hbw + lbw) */
  { 0x01E44000ULL, 0x004000ULL }, /* 3: acio pcie_adapter */
  { 0x01100000ULL, 0x004000ULL }, /* 4: acio-cpu cpu */
  { 0x01108000ULL, 0x004000ULL }, /* 5: acio-cpu mbox */
  { 0x01080000ULL, 0x026000ULL }, /* 6: acio SRAM (__DATA, iova 0x10000000, size 0x26000) */
  { 0x01A80000ULL, 0x004000ULL }, /* 7: dart-acio (DART v2.0, 16 KiB) */
  { 0x20000000ULL, 0x004000ULL }, /* 8: apciec RC */
  { 0x21000000ULL, 0x008000ULL }, /* 9: apciec port0 */
  { 0x20004000ULL, 0x004000ULL }, /* 10: apciec fabric */
  { 0x20200000ULL, 0x004000ULL }, /* 11: apciec debug */
  { 0x21010000ULL, 0x004000ULL }, /* 12: apciec ltssm */
  { 0x2100C000ULL, 0x004000ULL }, /* 13: apciec intr2axi */
  { 0x21008000ULL, 0x004000ULL }, /* 14: dart-apciec (DART v2.0, 16 KiB) */
};

STATIC CONST AURA_USB_BOARD_DESC  mUsbBoards[] = {
  {
    /* J813 (Mac17,3 / T8142 / M5) */
    .ChipId               = 0x8142U,
    .BoardId              = 0x24U,
    .BoardName            = "J813",
    .PolicyChosenProp     = NULL,
    .MaxPorts             = 2U,
    .MaxSections          = 64U,
    .TypecOemTableId      = "J813TYPC",
    .TypecHid             = "AURA8158",
    .Usb4OemTableId       = "J813USB4",
    .Usb4Hid              = "AURA8159",
    .AtcPortBase          = 0x0000000400000000ULL,
    .AtcPortStride        = 0x0000000008000000ULL,
    .Axi2afAliasPort      = 0xFFU,
    .Axi2afAliasIpa       = 0ULL,
    .TypecPreHandoffMmio  = {
      { 0x0000000388908000ULL, 0x00004000ULL }, /* NUB_SPMI_A0 */
      { 0x0000000388280070ULL, 0x00000080ULL }, /* PMGR_NUB_USBC */
      { 0x00000003807002C8ULL, 0x00000010ULL }, /* PMGR_ATC_COMMON */
    },
    .TypecPostHandoffMmio = { 0ULL, 0ULL },
    .TypecPortWindows     = mT8142TypecPortWindows,
    .TypecPortWindowCount = ARRAY_SIZE (mT8142TypecPortWindows),
    .TypecIrqs            = { 591U, 0U },
    .TypecIrqCount        = 1U,
    .Usb4PreHandoffMmio   = {
      { 0x0000000380780000ULL, 0x00004000ULL }, /* CIO_RESET */
      { 0x00000003807003C8ULL, 0x00000020ULL }, /* PMGR_ATC_CIO */
      { 0x00000003807004D8ULL, 0x00000020ULL }, /* PMGR_ATC_CIO_SUB */
    },
    .Usb4PostHandoffMmio  = { 0ULL, 0ULL },
    .Usb4PortWindows      = mT8142Usb4PortWindows,
    .Usb4PortWindowCount  = ARRAY_SIZE (mT8142Usb4PortWindows),
    .EcamBase             = 0x0000001C50000000ULL,
    .EcamStride           = 0x0000000010000000ULL,
    .EcamMapSize          = 0x01000000ULL,
    .Usb4PortIrqs         = {
      { 991U, 976U, 990U, 989U, 988U, 986U, 987U },
      { 985U, 975U, 983U, 982U, 981U, 979U, 980U },
      { 0U },
      { 0U },
    },
    .Apciec0MsiGsivBase   = 950U,
    .HasLioaTunable       = TRUE,
    .AcioTunables         = mAcioV2Tunables,
    .AcioTunableCount     = ARRAY_SIZE (mAcioV2Tunables),
    .ApciecTunables       = mApciecV2Tunables,
    .ApciecTunableCount   = ARRAY_SIZE (mApciecV2Tunables),
    .DartTunableRegSize   = 0x0C000U,
  },
  {
    /* J815 (Mac17,4 / T8142 / M5, 15-inch MacBook Air) */
    .ChipId               = 0x8142U,
    .BoardId              = 0x26U,
    .BoardName            = "J815",
    .PolicyChosenProp     = NULL,
    .MaxPorts             = 2U,
    .MaxSections          = 64U,
    .TypecOemTableId      = "J815TYPC",
    .TypecHid             = "AURA8158",
    .Usb4OemTableId       = "J815USB4",
    .Usb4Hid              = "AURA8159",
    .AtcPortBase          = 0x0000000400000000ULL,
    .AtcPortStride        = 0x0000000008000000ULL,
    .Axi2afAliasPort      = 0xFFU,
    .Axi2afAliasIpa       = 0ULL,
    .TypecPreHandoffMmio  = {
      { 0x0000000388908000ULL, 0x00004000ULL }, /* NUB_SPMI_A0 */
      { 0x0000000388280070ULL, 0x00000080ULL }, /* PMGR_NUB_USBC */
      { 0x00000003807002C8ULL, 0x00000010ULL }, /* PMGR_ATC_COMMON */
    },
    .TypecPostHandoffMmio = { 0ULL, 0ULL },
    .TypecPortWindows     = mT8142TypecPortWindows,
    .TypecPortWindowCount = ARRAY_SIZE (mT8142TypecPortWindows),
    .TypecIrqs            = { 591U, 0U },
    .TypecIrqCount        = 1U,
    .Usb4PreHandoffMmio   = {
      { 0x0000000380780000ULL, 0x00004000ULL }, /* CIO_RESET */
      { 0x00000003807003C8ULL, 0x00000020ULL }, /* PMGR_ATC_CIO */
      { 0x00000003807004D8ULL, 0x00000020ULL }, /* PMGR_ATC_CIO_SUB */
    },
    .Usb4PostHandoffMmio  = { 0ULL, 0ULL },
    .Usb4PortWindows      = mT8142Usb4PortWindows,
    .Usb4PortWindowCount  = ARRAY_SIZE (mT8142Usb4PortWindows),
    .EcamBase             = 0x0000001C50000000ULL,
    .EcamStride           = 0x0000000010000000ULL,
    .EcamMapSize          = 0x01000000ULL,
    .Usb4PortIrqs         = {
      { 991U, 976U, 990U, 989U, 988U, 986U, 987U },
      { 985U, 975U, 983U, 982U, 981U, 979U, 980U },
      { 0U },
      { 0U },
    },
    .Apciec0MsiGsivBase   = 950U,
    .HasLioaTunable       = TRUE,
    .AcioTunables         = mAcioV2Tunables,
    .AcioTunableCount     = ARRAY_SIZE (mAcioV2Tunables),
    .ApciecTunables       = mApciecV2Tunables,
    .ApciecTunableCount   = ARRAY_SIZE (mApciecV2Tunables),
    .DartTunableRegSize   = 0x0C000U,
  },
  {
    /* J516c (Mac15,9 / T6031 / M3 Max) */
    .ChipId               = 0x6031U,
    .BoardId              = 0x46U,
    .BoardName            = "J516c",
    .PolicyChosenProp     = "aura,windows-usb-j516c-v1",
    .MaxPorts             = 3U,
    .MaxSections          = 128U,
    .TypecOemTableId      = "J516TYPC",
    .TypecHid             = "AURA6038",
    .Usb4OemTableId       = "J516USB4",
    .Usb4Hid              = "AURA6039",
    .AtcPortBase          = 0x0000000700000000ULL,
    .AtcPortStride        = 0x0000000400000000ULL,
    /* Stage-2 alias set up by Aura hv.c so Port 2 axi2af avoids vGIC GICD @ 0xF00000000. */
    .Axi2afAliasPort      = 2U,
    .Axi2afAliasIpa       = 0x0000000F00100000ULL,
    .TypecPreHandoffMmio  = {
      { 0x00000002A1188000ULL, 0x00004000ULL }, /* NUB_SPMI_A0 */
      { 0x00000002A0280070ULL, 0x000000F0ULL }, /* PMGR_NUB_USBC */
      { 0x0000000292800448ULL, 0x00000018ULL }, /* PMGR_ATC_COMMON */
    },
    .TypecPostHandoffMmio = { 0x00000002A1198000ULL, 0x00004000ULL }, /* NUB_SPMI_A1 */
    .TypecPortWindows     = mJ516cTypecPortWindows,
    .TypecPortWindowCount = ARRAY_SIZE (mJ516cTypecPortWindows),
    .TypecIrqs            = { 763U, 765U },
    .TypecIrqCount        = 2U,
    .Usb4PreHandoffMmio   = {
      { 0x0000000292818000ULL, 0x00004000ULL }, /* CIO_RESET */
      { 0x00000002928004B0ULL, 0x00000030ULL }, /* PMGR_ATC_CIO */
      { 0x0000000292800598ULL, 0x00000030ULL }, /* PMGR_ATC_CIO_SUB */
    },
    .Usb4PostHandoffMmio  = { 0x00000002A8824000ULL, 0x00004000ULL }, /* AOP_GPIO0 */
    .Usb4PortWindows      = mJ516cUsb4PortWindows,
    .Usb4PortWindowCount  = ARRAY_SIZE (mJ516cUsb4PortWindows),
    .EcamBase             = 0x0000000730000000ULL,
    .EcamStride           = 0x0000000400000000ULL,
    .EcamMapSize          = 0x01000000ULL,
    .Usb4PortIrqs         = {
      { 862U, 861U, 986U, 987U, 985U, 982U, 981U },
      { 870U, 869U, 979U, 980U, 977U, 976U, 975U },
      { 878U, 877U, 973U, 974U, 972U, 971U, 970U },
      { 0U },
    },
    .Apciec0MsiGsivBase   = 0U,
    .HasLioaTunable       = FALSE,
    .AcioTunables         = mAcioV1Tunables,
    .AcioTunableCount     = ARRAY_SIZE (mAcioV1Tunables),
    .ApciecTunables       = mApciecV1Tunables,
    .ApciecTunableCount   = ARRAY_SIZE (mApciecV1Tunables),
    .DartTunableRegSize   = 0x04000U,
  },
  {
    /* J514s (Mac15,6 / T6030 / M3 Pro 14") */
    .ChipId               = 0x6030U,
    .BoardId              = 0x04U,
    .BoardName            = "J514s",
    /* Aura (proxyclient j514s-v1 and the untethered ESP path) writes this once the port 2
     * axi2af stage-2 alias below exists: no USB-C tables against an older Aura. */
    .PolicyChosenProp     = "aura,windows-usb-j514s-v1",
    .MaxPorts             = 3U,
    .MaxSections          = 128U,
    .TypecOemTableId      = "J514TYPC",
    .TypecHid             = "AURA6038",
    .Usb4OemTableId       = "J514USB4",
    .Usb4Hid              = "AURA6039",
    .AtcPortBase          = 0x0000000700000000ULL,
    .AtcPortStride        = 0x0000000400000000ULL,
    /* Stage-2 alias set up by Aura hv.c so Port 2 axi2af avoids vGIC GICD @ 0xF00000000. */
    .Axi2afAliasPort      = 2U,
    .Axi2afAliasIpa       = 0x0000000F00100000ULL,
    .TypecPreHandoffMmio  = {
      { 0x0000000364908000ULL, 0x00004000ULL }, /* NUB_SPMI_A0 */
      { 0x0000000364280070ULL, 0x000000F0ULL }, /* PMGR_NUB_USBC */
      { 0x00000003507004E0ULL, 0x00000018ULL }, /* PMGR_ATC_COMMON */
    },
    .TypecPostHandoffMmio = { 0x0000000364A08000ULL, 0x00004000ULL }, /* NUB_SPMI_A1 */
    .TypecPortWindows     = mJ516cTypecPortWindows,
    .TypecPortWindowCount = ARRAY_SIZE (mJ516cTypecPortWindows),
    .TypecIrqs            = { 509U, 511U },
    .TypecIrqCount        = 2U,
    .Usb4PreHandoffMmio   = {
      { 0x0000000350780000ULL, 0x00004000ULL }, /* CIO_RESET (pmgr_cio, reg @ +0x8) */
      { 0x0000000350700518ULL, 0x00000030ULL }, /* PMGR_ATC_CIO (ATC0..2_PCIE/CIO) */
      { 0x0000000350700570ULL, 0x00000030ULL }, /* PMGR_ATC_CIO_SUB (ATC0..2_CIO_PCIE/USB) */
    },
    .Usb4PostHandoffMmio  = { 0x0000000374824000ULL, 0x00004000ULL }, /* AOP_GPIO0 */
    .Usb4PortWindows      = mJ516cUsb4PortWindows,
    .Usb4PortWindowCount  = ARRAY_SIZE (mJ516cUsb4PortWindows),
    .EcamBase             = 0x0000000730000000ULL,
    .EcamStride           = 0x0000000400000000ULL,
    .EcamMapSize          = 0x01000000ULL,
    .Usb4PortIrqs         = {
      { 987U, 986U, 985U, 984U, 983U, 982U, 981U },
      { 980U, 979U, 978U, 977U, 976U, 975U, 974U },
      { 973U, 970U, 969U, 968U, 967U, 966U, 965U },
      { 0U },
    },
    .Apciec0MsiGsivBase   = 0U,
    .HasLioaTunable       = FALSE,
    .AcioTunables         = mAcioV1Tunables,
    .AcioTunableCount     = ARRAY_SIZE (mAcioV1Tunables),
    .ApciecTunables       = mApciecV1Tunables,
    .ApciecTunableCount   = ARRAY_SIZE (mApciecV1Tunables),
    .DartTunableRegSize   = 0x04000U,
  },
  {
    /* J804 (Mac18,1 / T8152 / M6 MacBook Pro 14-inch).
     * Ports present on J804: 0 (proxy), 1 (left-front), 3 (right-side); port 2 is absent.
     * Opt-in via /chosen/aura,windows-usb-j804-v1 so legacy carrier D4 boots remain unaffected. */
    .ChipId               = 0x8152U,
    .BoardId              = 0x22U,
    .BoardName            = "J804",
    .PolicyChosenProp     = "aura,windows-usb-j804-v1",
    .MaxPorts             = 4U,
    .MaxSections          = 128U,
    .TypecOemTableId      = "J804TYPC",
    .TypecHid             = "AURA8158",
    .Usb4OemTableId       = "J804USB4",
    .Usb4Hid              = "AURA8159",
    .AtcPortBase          = 0x0000000400000000ULL,
    .AtcPortStride        = 0x0000000008000000ULL,
    /* Live J804 ADT: atc-phy0=0x400..., atc-phy1=0x408..., atc-phy3=0x410... */
    .PortAtcBase          = {
      0x0000000400000000ULL,
      0x0000000408000000ULL,
      0ULL,
      0x0000000410000000ULL,
    },
    .Axi2afAliasPort      = 0xFFU,
    .Axi2afAliasIpa       = 0ULL,
    .TypecPreHandoffMmio  = {
      { 0x0000000308908000ULL, 0x00004000ULL }, /* NUB_SPMI_A0 */
      { 0x0000000308290100ULL, 0x00000100ULL }, /* PMGR_NUB_USBC (ATC0..3_USB_AON/USB) */
      { 0x0000000300700960ULL, 0x00000060ULL }, /* PMGR_ATC_COMMON (ATC0/1/3_COMMON) */
    },
    .TypecPostHandoffMmio = { 0x0000000308A08000ULL, 0x00004000ULL }, /* NUB_SPMI_A1 */
    .TypecPortWindows     = mT8152TypecPortWindows,
    .TypecPortWindowCount = ARRAY_SIZE (mT8152TypecPortWindows),
    .TypecIrqs            = { 682U, 684U },
    .TypecIrqCount        = 2U,
    .Usb4PreHandoffMmio   = {
      { 0x0000000300780000ULL, 0x00004000ULL }, /* CIO_RESET */
      { 0x0000000300700F60ULL, 0x000000C0ULL }, /* PMGR_ATC_CIO (ATC0/1/3_PCIE/CIO) */
      { 0x0000000300701300ULL, 0x000000C0ULL }, /* PMGR_ATC_CIO_SUB (ATC0/1/3_CIO_PCIE/USB) */
    },
    .Usb4PostHandoffMmio  = { 0x0000000310824000ULL, 0x00004000ULL }, /* AOP_GPIO0 */
    .Usb4PortWindows      = mT8152Usb4PortWindows,
    .Usb4PortWindowCount  = ARRAY_SIZE (mT8152Usb4PortWindows),
    .EcamBase             = 0x0000001C50000000ULL,
    .EcamStride           = 0x0000000010000000ULL,
    .EcamMapSize          = 0x01000000ULL,
    /* Matched to T8152J804Topology.h / CSRT.aslc aliases:
     *   port 1: tx0=987(1712), rx0=986(1700), dart-acio=985(1727), dart-apciec=984(1681)
     *   port 3: tx0=983(1854), rx0=982(1842), dart-acio=981(1869), dart-apciec=980(1823) */
    .Usb4PortIrqs         = {
      { 0U },
      { 987U, 986U, 985U, 984U, 985U, 987U, 986U },
      { 0U },
      { 983U, 982U, 981U, 980U, 981U, 983U, 982U },
    },
    .Apciec0MsiGsivBase   = 0U,
    .HasLioaTunable       = TRUE,
    .AcioTunables         = mAcioV2Tunables,
    .AcioTunableCount     = ARRAY_SIZE (mAcioV2Tunables),
    .ApciecTunables       = mApciecV2Tunables,
    .ApciecTunableCount   = ARRAY_SIZE (mApciecV2Tunables),
    .DartTunableRegSize   = 0x0C000U,
  },
};

typedef struct {
  UINT8                      *Buffer;
  UINT32                     Capacity;
  UINT32                     MaxSections;
  AURA_USBC_HANDOFF_SECTION  Sections[AURA_USB_MAX_SECTIONS_CAP];
  UINT32                     SectionCount;
  UINT32                     PayloadCursor;
} HANDOFF_BUILDER;

typedef struct {
  AURORA_USB4_POLICY_PROTOCOL  Protocol;
  EFI_ACPI_TABLE_PROTOCOL      *AcpiTable;
  CONST AURA_USB_BOARD_DESC    *Board;
  UINT32                       GuestPortMask;
  UINT8                        *HandoffBuf;
  UINT32                       PolicyOffset;
  UINTN                        Usb4TableHandle;
  AURA_USB4_PCIE_POLICY        Policy;
  BOOLEAN                      Active;
} AURA_USB4_POLICY_STATE;

STATIC AURA_USB4_POLICY_STATE  mUsb4PolicyState;
STATIC AURA_USB_BOARD_DESC     mDynUsbBoard;
STATIC CHAR8                   mDynUsbBoardName[24];

STATIC
VOID
ExtractApciecRanges (
  IN  UINT32                      PortIndex,
  IN  CONST AURA_USB_BOARD_DESC   *Board,
  OUT AURA_USB4_PORT_PCI_WINDOWS  *OutWin
  )
{
  CHAR8         NodeName[16];
  dt_node_t     *Node;
  UINTN         Len = 0;
  CONST UINT32  *Ranges;
  UINTN         Count;
  UINTN         i;

  ZeroMem (OutWin, sizeof (*OutWin));
  if (Board->UseDynamicPortWindows && (PortIndex < AURA_USB_MAX_PORTS_CAP)) {
    OutWin->EcamBase = Board->DynEcamBase[PortIndex];
  } else {
    OutWin->EcamBase = Board->EcamBase + (UINT64)PortIndex * Board->EcamStride;
  }
  OutWin->EcamSize = Board->EcamMapSize;

  AsciiSPrint (NodeName, sizeof (NodeName), "apciec%u", PortIndex);
  Node = dt_get (NodeName);
  if (Node == NULL) {
    return;
  }

  Ranges = (CONST UINT32 *)dt_node_prop (Node, "ranges", &Len);
  if ((Ranges == NULL) || (Len < 28U)) {
    return;
  }

  Count = Len / 28U;
  for (i = 0; i < Count; i++) {
    UINT32   Flags  = Ranges[i * 7U + 0U];
    UINT32   Space  = (Flags >> 24) & 0x03U;
    BOOLEAN  Pref   = ((Flags >> 30) & 0x01U) != 0;
    UINT64   Parent = (UINT64)Ranges[i * 7U + 3U] | ((UINT64)Ranges[i * 7U + 4U] << 32);
    UINT64   Size   = (UINT64)Ranges[i * 7U + 5U] | ((UINT64)Ranges[i * 7U + 6U] << 32);

    if (Size == 0) {
      continue;
    }
    if ((Space == 3U) && (Size > OutWin->Mmio64Size)) {
      OutWin->Mmio64Base = Parent;
      OutWin->Mmio64Size = Size;
    } else if ((Space == 2U) && Pref && (Size > OutWin->Pref32Size)) {
      OutWin->Pref32Base = Parent;
      OutWin->Pref32Size = Size;
    } else if ((Space == 2U) && !Pref && (Size > OutWin->Mmio32Size)) {
      OutWin->Mmio32Base = Parent;
      OutWin->Mmio32Size = Size;
    }
  }
}

STATIC
UINT32
ComputeCrc32 (
  IN CONST UINT8  *Data,
  IN UINTN        Length
  )
{
  UINT32  Crc = 0xFFFFFFFFU;
  UINTN   i;
  UINTN   Bit;

  for (i = 0; i < Length; i++) {
    Crc ^= (UINT32)Data[i];
    for (Bit = 0; Bit < 8; Bit++) {
      if ((Crc & 1U) != 0) {
        Crc = (Crc >> 1) ^ 0xEDB88320U;
      } else {
        Crc >>= 1;
      }
    }
  }
  return ~Crc;
}

STATIC
BOOLEAN
BuilderInit (
  OUT HANDOFF_BUILDER  *B,
  IN  UINT32           MaxSections
  )
{
  VOID  *Pages;

  ZeroMem (B, sizeof (*B));
  if ((MaxSections == 0) || (MaxSections > AURA_USB_MAX_SECTIONS_CAP)) {
    return FALSE;
  }
  Pages = AllocateReservedPages (EFI_SIZE_TO_PAGES (AURA_USBC_HANDOFF_SIZE));
  if (Pages == NULL) {
    return FALSE;
  }
  ZeroMem (Pages, AURA_USBC_HANDOFF_SIZE);
  B->Buffer        = (UINT8 *)Pages;
  B->Capacity      = AURA_USBC_HANDOFF_SIZE;
  B->MaxSections   = MaxSections;
  B->PayloadCursor = sizeof (AURA_USBC_HANDOFF_HEADER) +
                     MaxSections * sizeof (AURA_USBC_HANDOFF_SECTION);
  B->PayloadCursor = (B->PayloadCursor + 15U) & ~15U;
  return TRUE;
}

STATIC
AURA_USBC_HANDOFF_SECTION *
BuilderFindOrOpenSection (
  IN OUT HANDOFF_BUILDER  *B,
  IN     UINT16           SectionId,
  IN     UINT16           PortIndex,
  IN     UINT16           Flags
  )
{
  if ((B->SectionCount > 0) &&
      (B->Sections[B->SectionCount - 1].SectionId == SectionId) &&
      (B->Sections[B->SectionCount - 1].PortIndex == PortIndex) &&
      (B->Sections[B->SectionCount - 1].Flags == Flags) &&
      (B->Sections[B->SectionCount - 1].DataOffset +
       B->Sections[B->SectionCount - 1].DataSize == B->PayloadCursor))
  {
    return &B->Sections[B->SectionCount - 1];
  }

  if (B->SectionCount >= B->MaxSections) {
    return NULL;
  }

  B->PayloadCursor = (B->PayloadCursor + 3U) & ~3U;
  AURA_USBC_HANDOFF_SECTION  *Sec = &B->Sections[B->SectionCount++];
  Sec->SectionId  = SectionId;
  Sec->PortIndex  = PortIndex;
  Sec->Flags      = Flags;
  Sec->Reserved   = 0;
  Sec->DataOffset = B->PayloadCursor;
  Sec->DataSize   = 0;
  return Sec;
}

STATIC
VOID
BuilderAppendTriple (
  IN OUT HANDOFF_BUILDER  *B,
  IN     UINT16           SectionId,
  IN     UINT16           PortIndex,
  IN     UINT32           Offset,
  IN     UINT32           Mask,
  IN     UINT32           Value
  )
{
  AURA_USBC_HANDOFF_SECTION  *Sec;
  AURA_USBC_TUNABLE_TRIPLE   Triple;

  if (B->PayloadCursor + sizeof (Triple) > B->Capacity) {
    return;
  }
  Sec = BuilderFindOrOpenSection (B, SectionId, PortIndex, 0);
  if (Sec == NULL) {
    return;
  }
  Triple.Offset = Offset;
  Triple.Mask   = Mask;
  Triple.Value  = Value;
  CopyMem (B->Buffer + B->PayloadCursor, &Triple, sizeof (Triple));
  B->PayloadCursor += sizeof (Triple);
  Sec->DataSize    += sizeof (Triple);
}

STATIC
VOID
BuilderAppendRaw (
  IN OUT HANDOFF_BUILDER  *B,
  IN     UINT16           SectionId,
  IN     UINT16           PortIndex,
  IN     CONST VOID       *Data,
  IN     UINT32           Length
  )
{
  AURA_USBC_HANDOFF_SECTION  *Sec;

  if ((Data == NULL) || (Length == 0) || (B->PayloadCursor + Length > B->Capacity)) {
    return;
  }
  Sec = BuilderFindOrOpenSection (B, SectionId, PortIndex, AURA_USBC_SEC_FLAG_RAW);
  if (Sec == NULL) {
    return;
  }
  CopyMem (B->Buffer + B->PayloadCursor, Data, Length);
  B->PayloadCursor += Length;
  Sec->DataSize    += Length;
}

STATIC
VOID
BuilderExtractFromNode (
  IN OUT HANDOFF_BUILDER     *B,
  IN     dt_node_t           *Node,
  IN     UINT16              PortIndex,
  IN     CONST TUNABLE_SPEC  *Specs,
  IN     UINTN               SpecCount
  )
{
  UINTN  i;

  if (Node == NULL) {
    return;
  }

  for (i = 0; i < SpecCount; i++) {
    CONST TUNABLE_SPEC  *S = &Specs[i];
    UINTN              Len = 0;
    CONST VOID          *Raw = dt_node_prop (Node, S->AdtName, &Len);

    if ((Raw == NULL) && (AsciiStrCmp (S->AdtName, "tunable_ATC0AXI2AF") == 0)) {
      Raw = dt_node_prop (Node, "tunable_ATCAXI2AF", &Len);
    }
    if ((Raw == NULL) || (Len == 0)) {
      continue;
    }

    if (!S->LocalFormat) {
      UINTN  Count = Len / sizeof (ADT_COMPACT_TUNABLE);
      UINTN  j;
      for (j = 0; j < Count; j++) {
        ADT_COMPACT_TUNABLE  T;
        UINT32               Off;
        UINT32               Width;
        CopyMem (&T, (CONST UINT8 *)Raw + j * sizeof (T), sizeof (T));
        Off   = T.Location & 0x00FFFFFFU;
        Width = T.Location >> 24;
        if ((Width != 32U) || ((Off & 3U) != 0) || (Off + 4U > S->RegSize)) {
          continue;
        }
        BuilderAppendTriple (B, S->SectionId, PortIndex, S->RegOffset + Off, T.Mask, T.Value);
      }
    } else {
      UINTN  Count = Len / sizeof (ADT_LOCAL_TUNABLE);
      UINTN  j;
      for (j = 0; j < Count; j++) {
        ADT_LOCAL_TUNABLE  T;
        CopyMem (&T, (CONST UINT8 *)Raw + j * sizeof (T), sizeof (T));
        if ((T.SizeBytes == 0) && (T.Offset == 0) && (T.Mask == 0) && (T.Value == 0)) {
          break;
        }
        if ((T.SizeBytes != 4U) || ((T.Offset & 3U) != 0) || (T.Offset + 4U > S->RegSize)) {
          continue;
        }
        BuilderAppendTriple (
          B, S->SectionId, PortIndex,
          S->RegOffset + T.Offset, (UINT32)T.Mask, (UINT32)T.Value
          );
      }
    }
  }
}

STATIC
VOID
BuilderFinalize (
  IN OUT HANDOFF_BUILDER            *B,
  IN     CONST AURA_USB_BOARD_DESC  *Board,
  IN     UINT32                     GuestPortMask,
  IN     UINT32                     ProxyUsb4PortMask
  )
{
  AURA_USBC_HANDOFF_HEADER  Hdr;

  ZeroMem (&Hdr, sizeof (Hdr));
  Hdr.Magic             = AURA_USBC_HANDOFF_MAGIC;
  Hdr.Version           = AURA_USBC_HANDOFF_VERSION;
  Hdr.TotalSize         = B->Capacity;
  Hdr.UsedBytes         = B->PayloadCursor;
  Hdr.ChipId            = Board->ChipId;
  Hdr.BoardId           = Board->BoardId;
  Hdr.GuestPortMask     = GuestPortMask;
  Hdr.SectionCount      = B->SectionCount;
  Hdr.Crc32             = 0;
  Hdr.ProxyUsb4PortMask = ProxyUsb4PortMask;

  CopyMem (B->Buffer, &Hdr, sizeof (Hdr));
  CopyMem (
    B->Buffer + sizeof (Hdr),
    B->Sections,
    B->SectionCount * sizeof (AURA_USBC_HANDOFF_SECTION)
    );

  Hdr.Crc32 = ComputeCrc32 (B->Buffer, B->PayloadCursor);
  CopyMem (B->Buffer, &Hdr, sizeof (Hdr));
  WriteBackInvalidateDataCacheRange (B->Buffer, B->Capacity);
}

STATIC
EFI_STATUS
AddMmioRes (
  IN AML_OBJECT_NODE_HANDLE  CrsNode,
  IN UINT64                  Base,
  IN UINT64                  Length,
  IN BOOLEAN                 Cacheable
  )
{
  return AmlCodeGenRdQWordMemory (
           TRUE,
           TRUE,
           TRUE,
           TRUE,
           Cacheable ? AmlMemoryCacheable : AmlMemoryNonCacheable,
           TRUE,
           0,
           Base,
           Base + Length - 1ULL,
           0,
           Length,
           0,
           NULL,
           AmlAddressRangeMemory,
           TRUE,
           CrsNode,
           NULL
           );
}

STATIC
EFI_STATUS
AddIrqRes (
  IN AML_OBJECT_NODE_HANDLE  CrsNode,
  IN UINT32                  Gsiv
  )
{
  UINT32  Vec = Gsiv;

  return AmlCodeGenRdInterrupt (TRUE, FALSE, FALSE, FALSE, &Vec, 1, CrsNode, NULL);
}

STATIC
UINT32
ReadHpmUsid (
  IN UINT32  PortIndex
  )
{
  CHAR8        Path[40];
  UINTN       Len = 0;
  CONST UINT8  *Reg;

  AsciiSPrint (Path, sizeof (Path), "/arm-io/nub-spmi-a0/hpm%u", PortIndex);
  Reg = dt_get_prop (Path, "reg", &Len);
  if ((Reg != NULL) && (Len >= 1)) {
    return (UINT32)Reg[0];
  }
  AsciiSPrint (Path, sizeof (Path), "/arm-io/nub-spmi-a1/hpm%u", PortIndex);
  Reg = dt_get_prop (Path, "reg", &Len);
  if ((Reg != NULL) && (Len >= 1)) {
    return (UINT32)Reg[0];
  }
  return 0xFFU;
}

STATIC
UINT64
BoardPortAtcBase (
  IN CONST AURA_USB_BOARD_DESC  *Board,
  IN UINT32                     PortIndex
  )
{
  if ((PortIndex < AURA_USB_MAX_PORTS_CAP) && (Board->PortAtcBase[PortIndex] != 0ULL)) {
    return Board->PortAtcBase[PortIndex];
  }
  return Board->AtcPortBase + (UINT64)PortIndex * Board->AtcPortStride;
}

STATIC
EFI_STATUS
InstallTypecSsdt (
  IN EFI_ACPI_TABLE_PROTOCOL    *AcpiTable,
  IN CONST AURA_USB_BOARD_DESC  *Board,
  IN UINT32                     GuestPortMask,
  IN UINT64                     HandoffBase
  )
{
  AML_ROOT_NODE_HANDLE         Root = NULL;
  AML_OBJECT_NODE_HANDLE       Scope = NULL;
  AML_OBJECT_NODE_HANDLE       Dev = NULL;
  AML_OBJECT_NODE_HANDLE       Crs = NULL;
  AML_OBJECT_NODE_HANDLE       Dsd = NULL;
  AML_OBJECT_NODE_HANDLE       DsdPkg = NULL;
  EFI_ACPI_DESCRIPTION_HEADER  *Table = NULL;
  UINTN                        TableHandle = 0;
  EFI_STATUS                   Status;
  UINT32                       p;
  UINTN                        i;

  Status = AmlCodeGenDefinitionBlock ("SSDT", "AURORA", Board->TypecOemTableId, 1, &Root);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenScope ("\\_SB_", Root, &Scope);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenDevice ("TYPC", Scope, &Dev);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameString ("_HID", Board->TypecHid, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  if (Board->TypecCid != NULL) {
    Status = AmlCodeGenNameString ("_CID", Board->TypecCid, Dev, NULL);
    if (EFI_ERROR (Status)) { goto Done; }
  }
  Status = AmlCodeGenNameInteger ("_UID", 0, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameInteger ("_CCA", 1, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameInteger ("_STA", 0x0F, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameResourceTemplate ("_CRS", Dev, &Crs);
  if (EFI_ERROR (Status)) { goto Done; }

  /* Fixed shared resources: [0..2] pre-handoff, [3] handoff, optional [4] post-handoff. */
  for (i = 0; i < ARRAY_SIZE (Board->TypecPreHandoffMmio); i++) {
    Status = AddMmioRes (Crs, Board->TypecPreHandoffMmio[i].Base, Board->TypecPreHandoffMmio[i].Size, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
  }
  Status = AddMmioRes (Crs, HandoffBase, AURA_USBC_HANDOFF_SIZE, TRUE);
  if (EFI_ERROR (Status)) { goto Done; }
  if (Board->TypecPostHandoffMmio.Size != 0) {
    Status = AddMmioRes (Crs, Board->TypecPostHandoffMmio.Base, Board->TypecPostHandoffMmio.Size, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
  }

  /* Per-guest-port resources, in bitmask order. */
  for (p = 0; p < Board->MaxPorts; p++) {
    UINT64  PortBase = BoardPortAtcBase (Board, p);
    if ((GuestPortMask & (1U << p)) == 0) {
      continue;
    }
    if (Board->UseDynamicPortWindows) {
      for (i = 0; i < Board->TypecPortWindowCount; i++) {
        Status = AddMmioRes (
                   Crs,
                   Board->DynTypecPortMmio[p][i].Base,
                   Board->DynTypecPortMmio[p][i].Size,
                   FALSE
                   );
        if (EFI_ERROR (Status)) { goto Done; }
      }
    } else {
      for (i = 0; i < Board->TypecPortWindowCount; i++) {
        UINT64  WinBase = PortBase + Board->TypecPortWindows[i].Offset;
        if (Board->TypecPortWindows[i].IsAxi2af &&
            (p == Board->Axi2afAliasPort) &&
            (Board->Axi2afAliasIpa != 0))
        {
          WinBase = Board->Axi2afAliasIpa;
        }
        Status = AddMmioRes (Crs, WinBase, Board->TypecPortWindows[i].Size, FALSE);
        if (EFI_ERROR (Status)) { goto Done; }
      }
    }
  }

  for (i = 0; i < Board->TypecIrqCount; i++) {
    Status = AddIrqRes (Crs, Board->TypecIrqs[i]);
    if (EFI_ERROR (Status)) { goto Done; }
  }

  Status = AmlCodeGenNamePackage ("_DSD", Dev, &Dsd);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddDeviceDataDescriptorPackage (&mDsdPropertiesGuid, Dsd, &DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddNameIntegerPackage ("aura,guest-port-mask", GuestPortMask, DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  for (p = 0; p < Board->MaxPorts; p++) {
    CHAR8  PropName[24];
    AsciiSPrint (PropName, sizeof (PropName), "aura,hpm%u-usid", p);
    Status = AmlAddNameIntegerPackage (PropName, ReadHpmUsid (p), DsdPkg);
    if (EFI_ERROR (Status)) { goto Done; }
  }
  Status = AmlAddNameIntegerPackage ("aura,handoff-base", HandoffBase, DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddNameIntegerPackage ("aura,handoff-size", AURA_USBC_HANDOFF_SIZE, DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }

  Status = AmlSerializeDefinitionBlock (Root, &Table);
  if (EFI_ERROR (Status)) { goto Done; }

  Status = AcpiTable->InstallAcpiTable (AcpiTable, Table, Table->Length, &TableHandle);
  if (!EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_INIT | DEBUG_INFO,
      "Aura USB-C ACPI (%a): %a (TYPC) published, guest_mask=0x%x, handoff=0x%lx\n",
      Board->BoardName, Board->TypecHid, GuestPortMask, HandoffBase
      ));
  }

Done:
  if (Table != NULL) { FreePool (Table); }
  if (Root != NULL) { AmlDeleteTree (Root); }
  return Status;
}

STATIC
EFI_STATUS
InstallUsb4Ssdt (
  IN  EFI_ACPI_TABLE_PROTOCOL      *AcpiTable,
  IN  CONST AURA_USB_BOARD_DESC    *Board,
  IN  UINT32                       GuestPortMask,
  IN  UINT64                       HandoffBase,
  IN  CONST AURA_USB4_PCIE_POLICY  *Policy,
  OUT UINTN                        *OutTableHandle OPTIONAL
  )
{
  AML_ROOT_NODE_HANDLE         Root = NULL;
  AML_OBJECT_NODE_HANDLE       Scope = NULL;
  AML_OBJECT_NODE_HANDLE       Dev = NULL;
  AML_OBJECT_NODE_HANDLE       Crs = NULL;
  AML_OBJECT_NODE_HANDLE       Dsd = NULL;
  AML_OBJECT_NODE_HANDLE       DsdPkg = NULL;
  EFI_ACPI_DESCRIPTION_HEADER  *Table = NULL;
  UINTN                        TableHandle = 0;
  EFI_STATUS                   Status;
  UINT32                       p;
  UINTN                        i;

  if (OutTableHandle != NULL) {
    *OutTableHandle = 0;
  }

  Status = AmlCodeGenDefinitionBlock ("SSDT", "AURORA", Board->Usb4OemTableId, 1, &Root);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenScope ("\\_SB_", Root, &Scope);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenDevice ("USB4", Scope, &Dev);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameString ("_HID", Board->Usb4Hid, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  if (Board->Usb4Cid != NULL) {
    Status = AmlCodeGenNameString ("_CID", Board->Usb4Cid, Dev, NULL);
    if (EFI_ERROR (Status)) { goto Done; }
  }
  Status = AmlCodeGenNameInteger ("_UID", 0, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameInteger ("_CCA", 1, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameInteger ("_STA", 0x0F, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameResourceTemplate ("_CRS", Dev, &Crs);
  if (EFI_ERROR (Status)) { goto Done; }

  /* Fixed shared resources: [0..2] pre-handoff, [3] handoff, optional [4] post-handoff. */
  for (i = 0; i < ARRAY_SIZE (Board->Usb4PreHandoffMmio); i++) {
    Status = AddMmioRes (Crs, Board->Usb4PreHandoffMmio[i].Base, Board->Usb4PreHandoffMmio[i].Size, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
  }
  Status = AddMmioRes (Crs, HandoffBase, AURA_USBC_HANDOFF_SIZE, TRUE);
  if (EFI_ERROR (Status)) { goto Done; }
  if (Board->Usb4PostHandoffMmio.Size != 0) {
    Status = AddMmioRes (Crs, Board->Usb4PostHandoffMmio.Base, Board->Usb4PostHandoffMmio.Size, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
  }

  /* Per-guest-port resources, in bitmask order (ATC windows + ECAM). */
  for (p = 0; p < Board->MaxPorts; p++) {
    UINT64  PortBase = BoardPortAtcBase (Board, p);
    if ((GuestPortMask & (1U << p)) == 0) {
      continue;
    }
    if (Board->UseDynamicPortWindows) {
      for (i = 0; i < Board->Usb4PortWindowCount; i++) {
        Status = AddMmioRes (
                   Crs,
                   Board->DynUsb4PortMmio[p][i].Base,
                   Board->DynUsb4PortMmio[p][i].Size,
                   FALSE
                   );
        if (EFI_ERROR (Status)) { goto Done; }
      }
      Status = AddMmioRes (Crs, Board->DynEcamBase[p], Board->EcamMapSize, FALSE);
      if (EFI_ERROR (Status)) { goto Done; }
    } else {
      for (i = 0; i < Board->Usb4PortWindowCount; i++) {
        Status = AddMmioRes (
                   Crs,
                   PortBase + Board->Usb4PortWindows[i].Base,
                   Board->Usb4PortWindows[i].Size,
                   FALSE
                   );
        if (EFI_ERROR (Status)) { goto Done; }
      }
      Status = AddMmioRes (
                 Crs,
                 Board->EcamBase + (UINT64)p * Board->EcamStride,
                 Board->EcamMapSize,
                 FALSE
                 );
      if (EFI_ERROR (Status)) { goto Done; }
    }
  }

  for (p = 0; p < Board->MaxPorts; p++) {
    if ((GuestPortMask & (1U << p)) == 0) {
      continue;
    }
    for (i = 0; i < AURA_USB_USB4_IRQS_PER_PORT; i++) {
      Status = AddIrqRes (Crs, Board->Usb4PortIrqs[p][i]);
      if (EFI_ERROR (Status)) { goto Done; }
    }
  }

  Status = AmlCodeGenNamePackage ("_DSD", Dev, &Dsd);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddDeviceDataDescriptorPackage (&mDsdPropertiesGuid, Dsd, &DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddNameIntegerPackage ("aura,guest-port-mask", GuestPortMask, DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddNameIntegerPackage ("aura,handoff-base", HandoffBase, DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddNameIntegerPackage ("aura,handoff-size", AURA_USBC_HANDOFF_SIZE, DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  if (Board->Apciec0MsiGsivBase != 0) {
    Status = AmlAddNameIntegerPackage ("aura,apciec0-msi-gsiv-base", Board->Apciec0MsiGsivBase, DsdPkg);
    if (EFI_ERROR (Status)) { goto Done; }
  }
  if (Policy != NULL) {
    Status = AmlAddNameIntegerPackage ("aura,tbt-iommu-mode", Policy->IommuMode, DsdPkg);
    if (EFI_ERROR (Status)) { goto Done; }
    Status = AmlAddNameIntegerPackage ("aura,pcie-rebar-enable", Policy->ResizableBarEnable, DsdPkg);
    if (EFI_ERROR (Status)) { goto Done; }
    if (Policy->DramSize != 0) {
      Status = AmlAddNameIntegerPackage ("aura,dram-base", Policy->DramBase, DsdPkg);
      if (EFI_ERROR (Status)) { goto Done; }
      Status = AmlAddNameIntegerPackage ("aura,dram-size", Policy->DramSize, DsdPkg);
      if (EFI_ERROR (Status)) { goto Done; }
    }
    for (p = 0; (p < Board->MaxPorts) && (p < AURA_USB4_MAX_POLICY_PORTS); p++) {
      CHAR8  PropName[32];
      if (((GuestPortMask & (1U << p)) == 0) || (Policy->Ports[p].Mmio64Size == 0)) {
        continue;
      }
      AsciiSPrint (PropName, sizeof (PropName), "aura,apciec%u-mmio64-base", p);
      Status = AmlAddNameIntegerPackage (PropName, Policy->Ports[p].Mmio64Base, DsdPkg);
      if (EFI_ERROR (Status)) { goto Done; }
      AsciiSPrint (PropName, sizeof (PropName), "aura,apciec%u-mmio64-size", p);
      Status = AmlAddNameIntegerPackage (PropName, Policy->Ports[p].Mmio64Size, DsdPkg);
      if (EFI_ERROR (Status)) { goto Done; }
    }
  }

  Status = AmlSerializeDefinitionBlock (Root, &Table);
  if (EFI_ERROR (Status)) { goto Done; }

  Status = AcpiTable->InstallAcpiTable (AcpiTable, Table, Table->Length, &TableHandle);
  if (!EFI_ERROR (Status)) {
    if (OutTableHandle != NULL) {
      *OutTableHandle = TableHandle;
    }
    DEBUG ((
      DEBUG_INIT | DEBUG_INFO,
      "Aura USB4 ACPI (%a): %a (USB4) published, guest_mask=0x%x, handoff=0x%lx, iommu=%u, rebar=%u, mmio64[0]=0x%lx+%uMiB\n",
      Board->BoardName, Board->Usb4Hid, GuestPortMask, HandoffBase,
      (Policy != NULL) ? Policy->IommuMode : 0U,
      (Policy != NULL) ? Policy->ResizableBarEnable : 0U,
      (Policy != NULL) ? Policy->Ports[0].Mmio64Base : 0ULL,
      (Policy != NULL) ? (UINT32)(Policy->Ports[0].Mmio64Size >> 20) : 0U
      ));
  }

Done:
  if (Table != NULL) { FreePool (Table); }
  if (Root != NULL) { AmlDeleteTree (Root); }
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
AuraUsb4UpdatePolicy (
  IN AURORA_USB4_POLICY_PROTOCOL  *This,
  IN UINT8                        TbtIommuMode,
  IN UINT8                        PcieResizableBar
  )
{
  AURA_USBC_HANDOFF_HEADER  *Hdr;
  UINT32                    NewCrc;
  EFI_STATUS                Status;
  UINTN                     NewHandle = 0;

  if ((This == NULL) || !mUsb4PolicyState.Active || (mUsb4PolicyState.HandoffBuf == NULL)) {
    return EFI_NOT_READY;
  }
  if ((TbtIommuMode >= AURA_USB4_IOMMU_COUNT) || (PcieResizableBar > 1U)) {
    return EFI_INVALID_PARAMETER;
  }

  mUsb4PolicyState.Policy.IommuMode          = TbtIommuMode;
  mUsb4PolicyState.Policy.ResizableBarEnable = PcieResizableBar;

  if ((mUsb4PolicyState.PolicyOffset + sizeof (AURA_USB4_PCIE_POLICY)) <= AURA_USBC_HANDOFF_SIZE) {
    CopyMem (
      mUsb4PolicyState.HandoffBuf + mUsb4PolicyState.PolicyOffset,
      &mUsb4PolicyState.Policy,
      sizeof (AURA_USB4_PCIE_POLICY)
      );
    Hdr        = (AURA_USBC_HANDOFF_HEADER *)mUsb4PolicyState.HandoffBuf;
    Hdr->Crc32 = 0;
    NewCrc     = ComputeCrc32 (mUsb4PolicyState.HandoffBuf, Hdr->UsedBytes);
    Hdr->Crc32 = NewCrc;
    WriteBackInvalidateDataCacheRange (mUsb4PolicyState.HandoffBuf, AURA_USBC_HANDOFF_SIZE);
  } else {
    NewCrc = 0;
  }

  if (mUsb4PolicyState.Usb4TableHandle != 0) {
    (VOID)mUsb4PolicyState.AcpiTable->UninstallAcpiTable (
                                        mUsb4PolicyState.AcpiTable,
                                        mUsb4PolicyState.Usb4TableHandle
                                        );
    mUsb4PolicyState.Usb4TableHandle = 0;
  }

  Status = InstallUsb4Ssdt (
             mUsb4PolicyState.AcpiTable,
             mUsb4PolicyState.Board,
             mUsb4PolicyState.GuestPortMask,
             (UINT64)(UINTN)mUsb4PolicyState.HandoffBuf,
             &mUsb4PolicyState.Policy,
             &NewHandle
             );
  if (!EFI_ERROR (Status)) {
    mUsb4PolicyState.Usb4TableHandle = NewHandle;
  }
  DEBUG ((
    DEBUG_ERROR,
    "[Bds] Aura USB4/eGPU policy synced (%a): IOMMU=%u ReBAR=%u handoff=0x%lx crc=0x%08x (%r)\n",
    mUsb4PolicyState.Board->BoardName,
    TbtIommuMode,
    PcieResizableBar,
    (UINT64)(UINTN)mUsb4PolicyState.HandoffBuf,
    NewCrc,
    Status
    ));
  return Status;
}

STATIC
CONST AURA_USB_BOARD_DESC *
FindUsbBoardDescriptor (
  IN UINT32  ChipId,
  IN UINT32  BoardId
  )
{
  UINTN  i;

  for (i = 0; i < ARRAY_SIZE (mUsbBoards); i++) {
    if ((mUsbBoards[i].ChipId == ChipId) && (mUsbBoards[i].BoardId == BoardId)) {
      return &mUsbBoards[i];
    }
  }
  return NULL;
}

STATIC
BOOLEAN
ReadHpmBusAndUsid (
  IN  UINT32  PortIndex,
  OUT UINT8   *BusOut,
  OUT UINT8   *UsidOut
  )
{
  CHAR8        Path[40];
  UINTN        Len = 0;
  CONST UINT8  *Reg;

  AsciiSPrint (Path, sizeof (Path), "/arm-io/nub-spmi-a0/hpm%u", PortIndex);
  Reg = dt_get_prop (Path, "reg", &Len);
  if ((Reg != NULL) && (Len >= 1) && (Reg[0] != 0) && (Reg[0] != 0xFFU)) {
    *BusOut  = 0U;
    *UsidOut = Reg[0];
    return TRUE;
  }
  AsciiSPrint (Path, sizeof (Path), "/arm-io/nub-spmi-a1/hpm%u", PortIndex);
  Reg = dt_get_prop (Path, "reg", &Len);
  if ((Reg != NULL) && (Len >= 1) && (Reg[0] != 0) && (Reg[0] != 0xFFU)) {
    *BusOut  = 1U;
    *UsidOut = Reg[0];
    return TRUE;
  }
  *BusOut  = 0U;
  *UsidOut = 0xFFU;
  return FALSE;
}

STATIC
BOOLEAN
ReadNodeIrqAt (
  IN  dt_node_t  *Node,
  IN  UINT32     Index,
  OUT UINT32     *IrqOut
  )
{
  UINTN         Len = 0;
  CONST UINT32  *Irqs;

  if ((Node == NULL) || (IrqOut == NULL)) {
    return FALSE;
  }
  Irqs = (CONST UINT32 *)dt_node_prop (Node, "interrupts", &Len);
  if ((Irqs == NULL) || (Len < ((UINTN)Index + 1U) * sizeof (UINT32))) {
    return FALSE;
  }
  if ((Irqs[Index] == 0U) || (Irqs[Index] >= 1020U)) {
    return FALSE;
  }
  *IrqOut = Irqs[Index];
  return TRUE;
}

STATIC
VOID
PopulateAdtHwDesc (
  IN  CONST AURA_USB_BOARD_DESC  *Board,
  IN  UINT32                     GuestPortMask,
  OUT AURA_USBC_ADT_HW_DESC      *Desc
  )
{
  UINT32     p;
  dt_node_t  *AopNode;
  UINT64     AopPa = 0;
  UINT64     AopSz = 0;
  UINT8      DcpExtMask = 0;
  UINT32     DcpExtCount = 0;

  (VOID)GuestPortMask;
  ZeroMem (Desc, sizeof (*Desc));
  Desc->Version      = AURA_USBC_HW_DESC_VERSION;
  Desc->SpmiBusCount = (Board->TypecPostHandoffMmio.Size != 0) ? 2U : 1U;

  if (Board->HasLioaTunable) {
    Desc->Flags |= AURA_USBC_HW_DESC_FLAG_HAS_LIOA;
  }
  if (Board->AcioTunables == mAcioV1Tunables) {
    Desc->Flags |= AURA_USBC_HW_DESC_FLAG_ACIO_V1;
  }
  if (Board->Usb4PostHandoffMmio.Size != 0) {
    Desc->Flags |= AURA_USBC_HW_DESC_FLAG_HAS_AOP_CRS;
  }

  for (p = 0; p < AURA_USB4_MAX_POLICY_PORTS; p++) {
    CHAR8        NodeName[24];
    dt_node_t    *Node;
    CONST VOID   *Prop;
    UINTN        Len = 0;

    (VOID)ReadHpmBusAndUsid (p, &Desc->HpmBus[p], &Desc->HpmUsid[p]);

    Desc->LstxPins[p] = 0xFFFFFFFFU;
    AsciiSPrint (NodeName, sizeof (NodeName), "acio%u", p);
    Node = dt_get (NodeName);
    if (Node != NULL) {
      Prop = dt_node_prop (Node, "gpio-lstx", &Len);
      if ((Prop != NULL) && (Len >= sizeof (UINT32))) {
        CopyMem (&Desc->LstxPins[p], Prop, sizeof (UINT32));
      }
    }

    AsciiSPrint (NodeName, sizeof (NodeName), "dcpext%u", p);
    if (dt_get (NodeName) != NULL) {
      DcpExtMask |= (UINT8)(1U << p);
      DcpExtCount++;
    }
  }

  Desc->DcpExtMask = DcpExtMask;
  if ((DcpExtCount > 0) && (Board->ChipId != 0x8152U)) {
    BOOLEAN  IsT8142Xbar = (Board->ChipId == 0x8142U) || (Board->ChipId == 0x6050U);
    Desc->Flags       |= AURA_USBC_HW_DESC_FLAG_DP_ALT_MODE;
    Desc->DpXbarKind   = IsT8142Xbar ? 2U : 1U;
    Desc->DpXbarOffset = 0x4C000U;
    for (p = 0; p < AURA_USB4_MAX_POLICY_PORTS; p++) {
      if (IsT8142Xbar) {
        /* T8142/T6050 crossbar encodes dcpext{k} as 2*(k+1) -> 2, 4, 6, 8. */
        Desc->DpXbarState[p] = (p < DcpExtCount) ? (UINT8)(2U * (p + 1U)) : 0U;
      } else if (Board->ChipId == 0x8122U) {
        Desc->DpXbarState[p] = (p < 2U) ? 2U : 0U;
      } else {
        /* T603x/T8132/T604x crossbar encodes dcpext{k} as 2*(p % DcpExtCount). */
        Desc->DpXbarState[p] = (UINT8)(2U * (p % DcpExtCount));
      }
    }
  }

  AopNode = dt_get ("/arm-io/aop-gpio0");
  if (AopNode == NULL) {
    AopNode = dt_get ("/arm-io/aop-gpio");
  }
  if ((AopNode != NULL) && (dt_node_reg (AopNode, 0, &AopPa, &AopSz) == 0) && (AopSz != 0)) {
    Desc->AopGpioPa   = AopPa;
    Desc->AopGpioSize = (UINT32)AopSz;
  }

  if (Board->HasDynPmgrLayout) {
    Desc->Flags           |= AURA_USBC_HW_DESC_FLAG_PMGR_LAYOUT;
    Desc->PmgrPortStride   = Board->DynPmgrPortStride;
    Desc->PmgrCioSubOff    = Board->DynPmgrCioSubOff;
    Desc->PmgrPcieSubOff   = Board->DynPmgrPcieSubOff;
    Desc->PmgrCioUsbSubOff = Board->DynPmgrCioUsbSubOff;
    CopyMem (Desc->PmgrPortSlot, Board->DynPmgrPortSlot, sizeof (Desc->PmgrPortSlot));
  }
  if (Board->HasDynCioReset) {
    Desc->Flags         |= AURA_USBC_HW_DESC_FLAG_CIO_RESET;
    Desc->CioResetReg    = Board->DynCioResetReg;
    Desc->CioReqStride   = Board->DynCioReqStride;
    Desc->CioBusyBaseBit = Board->DynCioBusyBaseBit;
    Desc->CioBusyStride  = Board->DynCioBusyStride;
    Desc->CioPreBusyMask = Board->DynCioPreBusyMask;
  }
}

STATIC
BOOLEAN
ResolvePmgrSpan (
  IN  CONST UINT64  *Addrs,
  IN  UINTN         Count,
  IN  UINT64        MinSize,
  IN  UINT64        MaxSpan,
  OUT UINT64        *BaseOut,
  OUT UINT64        *SizeOut
  )
{
  UINT64  MinAddr = MAX_UINT64;
  UINT64  MaxAddr = 0;
  UINTN   Found   = 0;
  UINTN   i;
  UINT64  Span;

  for (i = 0; i < Count; i++) {
    if (Addrs[i] == 0ULL) {
      continue;
    }
    if (Addrs[i] < MinAddr) { MinAddr = Addrs[i]; }
    if (Addrs[i] > MaxAddr) { MaxAddr = Addrs[i]; }
    Found++;
  }
  if (Found == 0) {
    return FALSE;
  }
  Span = (MaxAddr - MinAddr) + 0x10ULL;
  if (Span < MinSize) {
    Span = MinSize;
  }
  Span = (Span + 0xFULL) & ~0xFULL;
  if (Span > MaxSpan) {
    return FALSE;
  }
  *BaseOut = MinAddr;
  *SizeOut = Span;
  return TRUE;
}

STATIC
BOOLEAN
BuildDynamicUsbBoardFromAdt (
  IN  UINT32               ChipId,
  IN  UINT32               BoardId,
  IN  UINT32               RequestedProxyUsb4Mask,
  OUT AURA_USB_BOARD_DESC  *OutBoard
  )
{
  dt_node_t  *SpmiA0;
  dt_node_t  *SpmiA1;
  UINT64     Base = 0;
  UINT64     Size = 0;
  UINT32     Irq0 = 0;
  UINT32     Irq1 = 0;
  UINT32     ActiveMask = 0;
  UINT32     MaxPortFound = 0;
  UINT32     p;
  BOOLEAN    AnyLioa = FALSE;
  UINT64     NubPmgrAddrs[AURA_USB_MAX_PORTS_CAP * 2];
  UINTN      NubPmgrCount = 0;
  UINT64     CommonPmgrAddrs[AURA_USB_MAX_PORTS_CAP];
  UINTN      CommonPmgrCount = 0;
  UINT64     Axi2afPort2Alias = 0;
  CONST VOID *AliasProp;
  UINTN      AliasLen = 0;

  ZeroMem (OutBoard, sizeof (*OutBoard));

  /* Dynamic Ace3 SPMI USB-C requires /arm-io/nub-spmi-a0 (M3/M4/M5/M6 family).
   * Older CD3217 I2C Macs (M1/M2) lack nub-spmi-a0 and return cleanly here. */
  SpmiA0 = dt_get ("/arm-io/nub-spmi-a0");
  if ((SpmiA0 == NULL) || (dt_node_reg (SpmiA0, 0, &Base, &Size) != 0) || (Size == 0)) {
    return FALSE;
  }
  if (!ReadNodeIrqAt (SpmiA0, 1, &Irq0) && !ReadNodeIrqAt (SpmiA0, 0, &Irq0)) {
    return FALSE;
  }
  OutBoard->TypecPreHandoffMmio[0].Base = Base;
  OutBoard->TypecPreHandoffMmio[0].Size = Size;
  OutBoard->TypecIrqs[0]                = Irq0;
  OutBoard->TypecIrqCount               = 1U;

  SpmiA1 = dt_get ("/arm-io/nub-spmi-a1");
  if ((SpmiA1 != NULL) && (dt_node_reg (SpmiA1, 0, &Base, &Size) == 0) && (Size != 0)) {
    if (ReadNodeIrqAt (SpmiA1, 1, &Irq1) || ReadNodeIrqAt (SpmiA1, 0, &Irq1)) {
      OutBoard->TypecPostHandoffMmio.Base = Base;
      OutBoard->TypecPostHandoffMmio.Size = Size;
      OutBoard->TypecIrqs[1]              = Irq1;
      OutBoard->TypecIrqCount             = 2U;
    }
  }

  AliasProp = dt_get_prop ("/chosen", "aura,axi2af-port2-alias", &AliasLen);
  if ((AliasProp != NULL) && (AliasLen == sizeof (Axi2afPort2Alias))) {
    CopyMem (&Axi2afPort2Alias, AliasProp, sizeof (Axi2afPort2Alias));
  }

  /* Scan active guest USB-C ports and extract per-port apertures via dt_node_reg(). */
  for (p = 0; p < AURA_USB_MAX_PORTS_CAP; p++) {
    CHAR8      PhyName[16];
    CHAR8      DrdName[16];
    CHAR8      AcioName[16];
    dt_node_t  *PhyNode;
    dt_node_t  *DrdNode;
    dt_node_t  *AcioNode;
    UINT64     CoreBase = 0, CoreSz = 0;
    UINT64     Axi2afBase = 0, Axi2afSz = 0;
    UINT64     Usb2PhyBase = 0, Usb2PhySz = 0;
    UINT64     PhyReg1Base = 0, PhyReg1Sz = 0;
    UINT64     DrdReg1Base = 0, DrdReg1Sz = 0;
    UINT64     DrdReg3Base = 0, DrdReg3Sz = 0;
    UINT64     DrdReg4Base = 0, DrdReg4Sz = 0;
    UINT64     DrdReg5Base = 0, DrdReg5Sz = 0;
    UINT64     Usb2EvtBase = 0, PipeBase = 0;
    UINTN      LioaLen = 0;
    INTN       RegIdx;
    CHAR8      DomName[24];
    UINT64     DomAddr = 0;

    AsciiSPrint (PhyName, sizeof (PhyName), "atc-phy%u", p);
    AsciiSPrint (DrdName, sizeof (DrdName), "usb-drd%u", p);
    AsciiSPrint (AcioName, sizeof (AcioName), "acio%u", p);
    PhyNode  = dt_get (PhyName);
    DrdNode  = dt_get (DrdName);
    AcioNode = dt_get (AcioName);

    if (PhyNode == NULL) {
      continue;
    }
    if ((DrdNode == NULL) &&
        (((RequestedProxyUsb4Mask & (1U << p)) == 0) || (AcioNode == NULL)))
    {
      continue;
    }

    if ((dt_node_reg (PhyNode, 3, &CoreBase, &CoreSz) != 0) ||
        (dt_node_reg (PhyNode, 0, &Usb2PhyBase, &Usb2PhySz) != 0) ||
        (dt_node_reg (PhyNode, 1, &PhyReg1Base, &PhyReg1Sz) != 0))
    {
      continue;
    }

    /* Locate axi2af aperture: last reg[] entry on atc-phy{p} whose base sits
     * below CoreBase and is 1 MiB aligned (covers both 0x1000000 and 0x8000 sizes). */
    for (RegIdx = 31; RegIdx >= 4; RegIdx--) {
      UINT64  Rb = 0, Rs = 0;
      if ((dt_node_reg (PhyNode, (UINT32)RegIdx, &Rb, &Rs) == 0) &&
          (Rb < CoreBase) && ((Rb & 0xFFFFFULL) == 0ULL))
      {
        Axi2afBase = Rb;
        Axi2afSz   = 0x8000ULL;
        break;
      }
    }
    if (Axi2afBase == 0ULL) {
      continue;
    }

    /* Never publish an MMIO range colliding with Aura's vGIC GICD IPA (0xF00000000). */
    if (Axi2afBase == 0x0000000F00000000ULL) {
      if ((p == 2U) && (Axi2afPort2Alias != 0ULL)) {
        Axi2afBase = Axi2afPort2Alias;
      } else {
        DEBUG ((DEBUG_WARN, "Aura USB-C ADT: skipping port %u (axi2af collides with vGIC GICD @ 0xF00000000)\n", p));
        continue;
      }
    }

    if (DrdNode != NULL) {
      if (dt_node_reg (DrdNode, 1, &DrdReg1Base, &DrdReg1Sz) != 0) {
        continue;
      }
      (VOID)dt_node_reg (DrdNode, 3, &DrdReg3Base, &DrdReg3Sz);
      (VOID)dt_node_reg (DrdNode, 4, &DrdReg4Base, &DrdReg4Sz);
      (VOID)dt_node_reg (DrdNode, 5, &DrdReg5Base, &DrdReg5Sz);
      if ((DrdReg4Base != 0ULL) && (PhyReg1Base == DrdReg4Base) && (DrdReg3Base != 0ULL)) {
        /* T8122/T603x/T8132/T604x/T8142/T6050 register layout */
        Usb2EvtBase = DrdReg4Base;
        PipeBase    = DrdReg3Base;
      } else if (DrdReg5Base != 0ULL) {
        /* T8152/M6+ layout: atc-phy reg[1] = pipehandler, usb-drd reg[5] = usb2_evt */
        PipeBase    = PhyReg1Base;
        Usb2EvtBase = DrdReg5Base;
      } else {
        continue;
      }
    } else {
      /* Proxy USB4-only port: usb-drd stripped, derive from atc-phy base offsets. */
      Usb2EvtBase = PhyReg1Base;
      PipeBase    = Usb2PhyBase - 0xC000ULL;
      DrdReg1Base = Axi2afBase + 0x02200000ULL;
    }

    if (dt_node_prop (PhyNode, "tunable_ATCAXI2AF_LIOA_IOA", &LioaLen) != NULL) {
      AnyLioa = TRUE;
    }

    /* Resolve PMGR USB-C domains for this port. */
    AsciiSPrint (DomName, sizeof (DomName), "ATC%u_USB_AON", p);
    if (!EFI_ERROR (AppleAnsPmgrResolveDomainEx ("Aura USB ACPI", DomName, TRUE, &DomAddr))) {
      NubPmgrAddrs[NubPmgrCount++] = DomAddr;
    }
    AsciiSPrint (DomName, sizeof (DomName), "ATC%u_USB", p);
    if (!EFI_ERROR (AppleAnsPmgrResolveDomainEx ("Aura USB ACPI", DomName, TRUE, &DomAddr))) {
      NubPmgrAddrs[NubPmgrCount++] = DomAddr;
    }
    AsciiSPrint (DomName, sizeof (DomName), "ATC%u_COMMON", p);
    if (!EFI_ERROR (AppleAnsPmgrResolveDomainEx ("Aura USB ACPI", DomName, TRUE, &DomAddr))) {
      CommonPmgrAddrs[CommonPmgrCount++] = DomAddr;
    }

    /* Populate TYPC per-port window template (LIOA inserted below once AnyLioa finalized). */
    OutBoard->DynTypecPortMmio[p][0].Base = CoreBase;
    OutBoard->DynTypecPortMmio[p][0].Size = 0x58000ULL;
    OutBoard->DynTypecPortMmio[p][1].Base = Axi2afBase;
    OutBoard->DynTypecPortMmio[p][1].Size = Axi2afSz;
    OutBoard->DynTypecPortMmio[p][2].Base = Axi2afBase + 0x20000ULL; /* lioa slot */
    OutBoard->DynTypecPortMmio[p][2].Size = 0x4000ULL;
    OutBoard->DynTypecPortMmio[p][3].Base = Usb2PhyBase;
    OutBoard->DynTypecPortMmio[p][3].Size = 0x4000ULL;
    OutBoard->DynTypecPortMmio[p][4].Base = Usb2EvtBase;
    OutBoard->DynTypecPortMmio[p][4].Size = 0x4000ULL;
    OutBoard->DynTypecPortMmio[p][5].Base = PipeBase;
    OutBoard->DynTypecPortMmio[p][5].Size = 0x4000ULL;
    OutBoard->DynTypecPortMmio[p][6].Base = DrdReg1Base;
    OutBoard->DynTypecPortMmio[p][6].Size = 0x4000ULL;

    ActiveMask  |= (1U << p);
    MaxPortFound = p + 1U;
  }

  if (ActiveMask == 0U) {
    return FALSE;
  }

  if (!ResolvePmgrSpan (NubPmgrAddrs, NubPmgrCount, 0x40ULL, 0x400ULL,
                        &OutBoard->TypecPreHandoffMmio[1].Base,
                        &OutBoard->TypecPreHandoffMmio[1].Size) ||
      !ResolvePmgrSpan (CommonPmgrAddrs, CommonPmgrCount, 0x10ULL, 0x200ULL,
                        &OutBoard->TypecPreHandoffMmio[2].Base,
                        &OutBoard->TypecPreHandoffMmio[2].Size))
  {
    return FALSE;
  }

  /* Compact TYPC per-port windows if no LIOA aperture exists on this SoC (6 vs 7/port). */
  if (!AnyLioa) {
    for (p = 0; p < MaxPortFound; p++) {
      if ((ActiveMask & (1U << p)) == 0U) {
        continue;
      }
      OutBoard->DynTypecPortMmio[p][2] = OutBoard->DynTypecPortMmio[p][3];
      OutBoard->DynTypecPortMmio[p][3] = OutBoard->DynTypecPortMmio[p][4];
      OutBoard->DynTypecPortMmio[p][4] = OutBoard->DynTypecPortMmio[p][5];
      OutBoard->DynTypecPortMmio[p][5] = OutBoard->DynTypecPortMmio[p][6];
    }
    OutBoard->TypecPortWindowCount = 6U;
  } else {
    OutBoard->TypecPortWindowCount = 7U;
  }

  AsciiSPrint (mDynUsbBoardName, sizeof (mDynUsbBoardName), "ADT-%04x-%02x", ChipId, BoardId);
  OutBoard->ChipId                = ChipId;
  OutBoard->BoardId               = BoardId;
  OutBoard->BoardName             = mDynUsbBoardName;
  OutBoard->PolicyChosenProp      = NULL;
  OutBoard->MaxPorts              = MaxPortFound;
  OutBoard->MaxSections           = 128U;
  OutBoard->TypecOemTableId       = "ADTTYPC0";
  OutBoard->TypecHid              = "AURAUSBC";
  OutBoard->TypecCid              = AnyLioa ? "AURA8158" : "AURA6038";
  OutBoard->Axi2afAliasPort       = 0xFFU;
  OutBoard->HasLioaTunable        = AnyLioa;
  OutBoard->UseDynamicPortWindows = TRUE;

  /* Optionally enable dynamic USB4 publication only if every active port's
   * ACIO/DART/APCIEC apertures, PMGR CIO domains, CIO reset, and <1020 IRQs resolve. */
  {
    BOOLEAN    Usb4Ok = TRUE;
    BOOLEAN    IsAcioV1 = FALSE;
    BOOLEAN    AcioVerSet = FALSE;
    UINT64     CioPmgrAddrs[AURA_USB_MAX_PORTS_CAP * 2];
    UINTN      CioPmgrCount = 0;
    UINT64     CioSubPmgrAddrs[AURA_USB_MAX_PORTS_CAP * 2];
    UINTN      CioSubPmgrCount = 0;
    UINT64     PortPciePmgr[AURA_USB_MAX_PORTS_CAP] = { 0 };
    UINT64     PortCioPmgr[AURA_USB_MAX_PORTS_CAP] = { 0 };
    UINT64     PortCioPciePmgr[AURA_USB_MAX_PORTS_CAP] = { 0 };
    UINT64     PortCioUsbPmgr[AURA_USB_MAX_PORTS_CAP] = { 0 };
    dt_node_t  *AopNode;
    dt_node_t  *CioResetNode;
    UINT64     CioResetBase = 0, CioResetSz = 0;

    for (p = 0; p < MaxPortFound; p++) {
      CHAR8      Name[24];
      dt_node_t  *Acio, *AcioCpu, *DartAcio, *Apciec, *DartApciec;
      UINT64     B = 0, S = 0;
      UINT64     CpuBase = 0, CpuSz = 0, MboxBase = 0, MboxSz = 0;
      UINTN      PropLen = 0;
      UINT32     IrqTx = 0, IrqRx = 0, IrqDartA = 0, IrqDartP = 0;
      UINT32     IrqMbox = 0, IrqAp0 = 0, IrqAp1 = 0;

      if ((ActiveMask & (1U << p)) == 0U) {
        continue;
      }

      AsciiSPrint (Name, sizeof (Name), "acio%u", p);       Acio       = dt_get (Name);
      AsciiSPrint (Name, sizeof (Name), "acio-cpu%u", p);   AcioCpu    = dt_get (Name);
      AsciiSPrint (Name, sizeof (Name), "dart-acio%u", p);  DartAcio   = dt_get (Name);
      AsciiSPrint (Name, sizeof (Name), "apciec%u", p);     Apciec     = dt_get (Name);
      AsciiSPrint (Name, sizeof (Name), "dart-apciec%u", p);DartApciec = dt_get (Name);

      if ((Acio == NULL) || (AcioCpu == NULL) || (DartAcio == NULL) ||
          (Apciec == NULL) || (DartApciec == NULL))
      {
        Usb4Ok = FALSE;
        break;
      }

      if (!AcioVerSet) {
        IsAcioV1   = (dt_node_prop (Acio, "pcie_router_ap_fw", &PropLen) == NULL);
        AcioVerSet = TRUE;
      }

      if ((dt_node_reg (AcioCpu, 0, &MboxBase, &MboxSz) != 0) ||
          (dt_node_reg (AcioCpu, 1, &CpuBase, &CpuSz) != 0) ||
          (CpuBase < 0x80000ULL))
      {
        Usb4Ok = FALSE;
        break;
      }

      if (IsAcioV1) {
        /* 15 windows per port (matches mJ516cUsb4PortWindows / HasAcioV1Layout). */
        if ((dt_node_reg (Acio, 0, &OutBoard->DynUsb4PortMmio[p][0].Base, &OutBoard->DynUsb4PortMmio[p][0].Size) != 0) ||
            (dt_node_reg (Acio, 1, &OutBoard->DynUsb4PortMmio[p][1].Base, &OutBoard->DynUsb4PortMmio[p][1].Size) != 0) ||
            (dt_node_reg (Acio, 2, &B, &S) != 0) ||
            (dt_node_reg (Acio, 5, &OutBoard->DynUsb4PortMmio[p][3].Base, &OutBoard->DynUsb4PortMmio[p][3].Size) != 0) ||
            (dt_node_reg (DartAcio, 0, &OutBoard->DynUsb4PortMmio[p][7].Base, &OutBoard->DynUsb4PortMmio[p][7].Size) != 0) ||
            (dt_node_reg (Apciec, 0, &OutBoard->DynEcamBase[p], &S) != 0) ||
            (dt_node_reg (Apciec, 1, &OutBoard->DynUsb4PortMmio[p][8].Base, &OutBoard->DynUsb4PortMmio[p][8].Size) != 0) ||
            (dt_node_reg (Apciec, 2, &OutBoard->DynUsb4PortMmio[p][9].Base, &OutBoard->DynUsb4PortMmio[p][9].Size) != 0) ||
            (dt_node_reg (Apciec, 3, &OutBoard->DynUsb4PortMmio[p][10].Base, &OutBoard->DynUsb4PortMmio[p][10].Size) != 0) ||
            (dt_node_reg (Apciec, 4, &OutBoard->DynUsb4PortMmio[p][11].Base, &OutBoard->DynUsb4PortMmio[p][11].Size) != 0) ||
            (dt_node_reg (Apciec, 5, &OutBoard->DynUsb4PortMmio[p][12].Base, &OutBoard->DynUsb4PortMmio[p][12].Size) != 0) ||
            (dt_node_reg (Apciec, 6, &OutBoard->DynUsb4PortMmio[p][13].Base, &OutBoard->DynUsb4PortMmio[p][13].Size) != 0) ||
            (dt_node_reg (DartApciec, 0, &OutBoard->DynUsb4PortMmio[p][14].Base, &OutBoard->DynUsb4PortMmio[p][14].Size) != 0))
        {
          Usb4Ok = FALSE;
          break;
        }
        OutBoard->DynUsb4PortMmio[p][2].Base = B;
        OutBoard->DynUsb4PortMmio[p][2].Size = 0xC000ULL;
        OutBoard->DynUsb4PortMmio[p][4].Base = CpuBase;
        OutBoard->DynUsb4PortMmio[p][4].Size = CpuSz;
        OutBoard->DynUsb4PortMmio[p][5].Base = MboxBase;
        OutBoard->DynUsb4PortMmio[p][5].Size = MboxSz;
        OutBoard->DynUsb4PortMmio[p][6].Base = CpuBase - 0x80000ULL;
        OutBoard->DynUsb4PortMmio[p][6].Size = 0x26000ULL;
      } else {
        /* 13 windows per port (matches mT8142Usb4PortWindows / ACIO v2). */
        if ((dt_node_reg (Acio, 0, &OutBoard->DynUsb4PortMmio[p][0].Base, &OutBoard->DynUsb4PortMmio[p][0].Size) != 0) ||
            (dt_node_reg (Acio, 1, &B, &S) != 0) ||
            (dt_node_reg (Acio, 4, &OutBoard->DynUsb4PortMmio[p][2].Base, &OutBoard->DynUsb4PortMmio[p][2].Size) != 0) ||
            (dt_node_reg (Acio, 5, &OutBoard->DynUsb4PortMmio[p][3].Base, &OutBoard->DynUsb4PortMmio[p][3].Size) != 0) ||
            (dt_node_reg (DartAcio, 0, &OutBoard->DynUsb4PortMmio[p][7].Base, &OutBoard->DynUsb4PortMmio[p][7].Size) != 0) ||
            (dt_node_reg (Apciec, 0, &OutBoard->DynEcamBase[p], &S) != 0) ||
            (dt_node_reg (Apciec, 1, &OutBoard->DynUsb4PortMmio[p][8].Base, &OutBoard->DynUsb4PortMmio[p][8].Size) != 0) ||
            (dt_node_reg (Apciec, 2, &OutBoard->DynUsb4PortMmio[p][9].Base, &OutBoard->DynUsb4PortMmio[p][9].Size) != 0) ||
            (dt_node_reg (Apciec, 3, &OutBoard->DynUsb4PortMmio[p][10].Base, &OutBoard->DynUsb4PortMmio[p][10].Size) != 0) ||
            (dt_node_reg (Apciec, 4, &OutBoard->DynUsb4PortMmio[p][11].Base, &OutBoard->DynUsb4PortMmio[p][11].Size) != 0) ||
            (dt_node_reg (DartApciec, 0, &OutBoard->DynUsb4PortMmio[p][12].Base, &OutBoard->DynUsb4PortMmio[p][12].Size) != 0))
        {
          Usb4Ok = FALSE;
          break;
        }
        OutBoard->DynUsb4PortMmio[p][1].Base = B;
        OutBoard->DynUsb4PortMmio[p][1].Size = 0xC000ULL;
        OutBoard->DynUsb4PortMmio[p][4].Base = CpuBase;
        OutBoard->DynUsb4PortMmio[p][4].Size = CpuSz;
        OutBoard->DynUsb4PortMmio[p][5].Base = MboxBase;
        OutBoard->DynUsb4PortMmio[p][5].Size = MboxSz;
        OutBoard->DynUsb4PortMmio[p][6].Base = CpuBase - 0x80000ULL;
        OutBoard->DynUsb4PortMmio[p][6].Size = 0x26000ULL;
      }

      /* Require valid GIC SPI range (<1020) for USB4 interrupts; AIC3 boards with
       * raw IRQs >= 1020 without board CSRT aliases cleanly publish TYPC only. */
      if (!ReadNodeIrqAt (Acio, 0, &IrqTx) ||
          !ReadNodeIrqAt (Acio, 12, &IrqRx) ||
          !ReadNodeIrqAt (DartAcio, 0, &IrqDartA) ||
          !ReadNodeIrqAt (DartApciec, 0, &IrqDartP) ||
          !ReadNodeIrqAt (AcioCpu, 0, &IrqMbox) ||
          !ReadNodeIrqAt (Apciec, 0, &IrqAp0))
      {
        Usb4Ok = FALSE;
        break;
      }
      if (!ReadNodeIrqAt (Apciec, 1, &IrqAp1)) {
        IrqAp1 = IrqAp0;
      }
      OutBoard->Usb4PortIrqs[p][0] = IrqMbox;
      OutBoard->Usb4PortIrqs[p][1] = IrqMbox;
      OutBoard->Usb4PortIrqs[p][2] = IrqTx;
      OutBoard->Usb4PortIrqs[p][3] = IrqRx;
      OutBoard->Usb4PortIrqs[p][4] = IrqDartA;
      OutBoard->Usb4PortIrqs[p][5] = IrqDartP;
      OutBoard->Usb4PortIrqs[p][6] = IrqAp1;

      AsciiSPrint (Name, sizeof (Name), "ATC%u_PCIE", p);
      if (!EFI_ERROR (AppleAnsPmgrResolveDomainEx ("Aura USB4 ACPI", Name, TRUE, &PortPciePmgr[p]))) {
        CioPmgrAddrs[CioPmgrCount++] = PortPciePmgr[p];
      }
      AsciiSPrint (Name, sizeof (Name), "ATC%u_CIO", p);
      if (!EFI_ERROR (AppleAnsPmgrResolveDomainEx ("Aura USB4 ACPI", Name, TRUE, &PortCioPmgr[p]))) {
        CioPmgrAddrs[CioPmgrCount++] = PortCioPmgr[p];
      }
      AsciiSPrint (Name, sizeof (Name), "ATC%u_CIO_PCIE", p);
      if (!EFI_ERROR (AppleAnsPmgrResolveDomainEx ("Aura USB4 ACPI", Name, TRUE, &PortCioPciePmgr[p]))) {
        CioSubPmgrAddrs[CioSubPmgrCount++] = PortCioPciePmgr[p];
      }
      AsciiSPrint (Name, sizeof (Name), "ATC%u_CIO_USB", p);
      if (!EFI_ERROR (AppleAnsPmgrResolveDomainEx ("Aura USB4 ACPI", Name, TRUE, &PortCioUsbPmgr[p]))) {
        CioSubPmgrAddrs[CioSubPmgrCount++] = PortCioUsbPmgr[p];
      }
    }

    if (Usb4Ok) {
      CioResetNode = dt_get ("/arm-io/cio-reset");
      if ((CioResetNode != NULL) && (dt_node_reg (CioResetNode, 0, &CioResetBase, &CioResetSz) == 0) &&
          (CioResetSz != 0))
      {
        OutBoard->Usb4PreHandoffMmio[0].Base = CioResetBase;
        OutBoard->Usb4PreHandoffMmio[0].Size = CioResetSz;
      } else {
        /* Standard Apple Silicon CIO reset offset from main PMGR page */
        UINT64  PmgrBase = OutBoard->TypecPreHandoffMmio[2].Base & ~0xFFFFFULL;
        OutBoard->Usb4PreHandoffMmio[0].Base = PmgrBase + (IsAcioV1 ? 0x18000ULL : 0x80000ULL);
        OutBoard->Usb4PreHandoffMmio[0].Size = 0x4000ULL;
      }

      if (!ResolvePmgrSpan (CioPmgrAddrs, CioPmgrCount, 0x20ULL, 0x200ULL,
                            &OutBoard->Usb4PreHandoffMmio[1].Base,
                            &OutBoard->Usb4PreHandoffMmio[1].Size) ||
          !ResolvePmgrSpan (CioSubPmgrAddrs, CioSubPmgrCount, 0x20ULL, 0x200ULL,
                            &OutBoard->Usb4PreHandoffMmio[2].Base,
                            &OutBoard->Usb4PreHandoffMmio[2].Size))
      {
        Usb4Ok = FALSE;
      }
    }

    if (Usb4Ok) {
      AopNode = dt_get ("/arm-io/aop-gpio0");
      if (AopNode == NULL) {
        AopNode = dt_get ("/arm-io/aop-gpio");
      }
      if ((AopNode != NULL) && (dt_node_reg (AopNode, 0, &Base, &Size) == 0) && (Size != 0)) {
        OutBoard->Usb4PostHandoffMmio.Base = Base;
        OutBoard->Usb4PostHandoffMmio.Size = Size;
      }

      OutBoard->Usb4OemTableId      = "ADTUSB40";
      OutBoard->Usb4Hid             = "AURAUSB4";
      OutBoard->Usb4Cid             = IsAcioV1 ? "AURA6039" : "AURA8159";
      OutBoard->Usb4PortWindowCount = IsAcioV1 ? 15U : 13U;
      OutBoard->EcamMapSize         = 0x01000000ULL;
      OutBoard->AcioTunables        = IsAcioV1 ? mAcioV1Tunables : mAcioV2Tunables;
      OutBoard->AcioTunableCount    = IsAcioV1 ? ARRAY_SIZE (mAcioV1Tunables) : ARRAY_SIZE (mAcioV2Tunables);
      OutBoard->ApciecTunables      = IsAcioV1 ? mApciecV1Tunables : mApciecV2Tunables;
      OutBoard->ApciecTunableCount  = IsAcioV1 ? ARRAY_SIZE (mApciecV1Tunables) : ARRAY_SIZE (mApciecV2Tunables);
      OutBoard->DartTunableRegSize  = IsAcioV1 ? 0x04000U : 0x0C000U;

      /* Derive PMGR port stride / sub-offsets dynamically from the resolved addresses. */
      {
        UINT32  FirstP = AURA_USB_MAX_PORTS_CAP;
        UINT32  SecondP = AURA_USB_MAX_PORTS_CAP;
        for (p = 0; p < MaxPortFound; p++) {
          if ((PortCioPmgr[p] != 0ULL) && (PortPciePmgr[p] != 0ULL)) {
            if (FirstP == AURA_USB_MAX_PORTS_CAP) { FirstP = p; }
            else if (SecondP == AURA_USB_MAX_PORTS_CAP) { SecondP = p; }
          }
        }
        if (FirstP < AURA_USB_MAX_PORTS_CAP) {
          UINT64  MinFirst = (PortCioPmgr[FirstP] < PortPciePmgr[FirstP])
                               ? PortCioPmgr[FirstP] : PortPciePmgr[FirstP];
          UINT32  Stride = (SecondP < AURA_USB_MAX_PORTS_CAP)
                             ? (UINT32)(((PortCioPmgr[SecondP] < PortPciePmgr[SecondP]
                                            ? PortCioPmgr[SecondP] : PortPciePmgr[SecondP]) - MinFirst))
                             : 0x10U;
          if ((Stride >= 0x10U) && (Stride <= 0x80U)) {
            OutBoard->HasDynPmgrLayout    = TRUE;
            OutBoard->DynPmgrPortStride   = Stride;
            OutBoard->DynPmgrCioSubOff    = (UINT32)(PortCioPmgr[FirstP] - MinFirst);
            OutBoard->DynPmgrPcieSubOff   = (UINT32)(PortPciePmgr[FirstP] - MinFirst);
            OutBoard->DynPmgrCioUsbSubOff = ((PortCioUsbPmgr[FirstP] != 0ULL) &&
                                             (PortCioPciePmgr[FirstP] != 0ULL) &&
                                             (PortCioUsbPmgr[FirstP] >= PortCioPciePmgr[FirstP]))
                                              ? (UINT32)(PortCioUsbPmgr[FirstP] - PortCioPciePmgr[FirstP])
                                              : 0x08U;
            for (p = 0; p < AURA_USB_MAX_PORTS_CAP; p++) {
              UINT64  PMin = (PortCioPmgr[p] != 0ULL && PortPciePmgr[p] != 0ULL)
                               ? ((PortCioPmgr[p] < PortPciePmgr[p]) ? PortCioPmgr[p] : PortPciePmgr[p])
                               : 0ULL;
              OutBoard->DynPmgrPortSlot[p] = (PMin >= OutBoard->Usb4PreHandoffMmio[1].Base)
                                               ? (UINT8)((PMin - OutBoard->Usb4PreHandoffMmio[1].Base) / Stride)
                                               : 0U;
            }
          }
        }
      }
    }
  }

  DEBUG ((
    DEBUG_INIT | DEBUG_INFO,
    "Aura USB ACPI (%a): synthesized dynamic board from live ADT (ports=0x%x, spmi=%u, lioa=%u, usb4=%a)\n",
    OutBoard->BoardName,
    ActiveMask,
    (UINT32)OutBoard->TypecIrqCount,
    OutBoard->HasLioaTunable ? 1U : 0U,
    (OutBoard->Usb4OemTableId != NULL) ? "yes" : "no"
    ));
  return TRUE;
}

EFI_STATUS
AuraInstallUsbTables (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  )
{
  CONST VOID                 *Prop;
  UINTN                      Len = 0;
  UINT32                     ChipId = 0;
  UINT32                     BoardId = 0;
  CONST AURA_USB_BOARD_DESC  *Board;
  UINT32                     GuestMask = 0;
  UINT32                     ProxyUsb4Mask = 0;
  UINT32                     RequestedProxyUsb4Mask = 0;
  UINT32                     p;
  HANDOFF_BUILDER            TypecBuilder;
  HANDOFF_BUILDER            Usb4Builder;
  AURA_USBC_ADT_HW_DESC      HwDesc;
  EFI_STATUS                 Status;

  if (AcpiTable == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Prop = dt_get_prop ("/chosen", "chip-id", &Len);
  if ((Prop == NULL) || (Len != sizeof (ChipId))) { return EFI_NOT_FOUND; }
  CopyMem (&ChipId, Prop, sizeof (ChipId));
  Prop = dt_get_prop ("/chosen", "board-id", &Len);
  if ((Prop == NULL) || (Len != sizeof (BoardId))) { return EFI_NOT_FOUND; }
  CopyMem (&BoardId, Prop, sizeof (BoardId));

  /* Respect explicit USB-disabled policy before probing dynamic ADT boards. */
  Prop = dt_get_prop ("/chosen", "aura,windows-usb-disabled", &Len);
  if (Prop != NULL) {
    UINT32  Disabled = 0;
    if (Len == sizeof (Disabled)) {
      CopyMem (&Disabled, Prop, sizeof (Disabled));
      if (Disabled != 0) {
        return EFI_NOT_FOUND;
      }
    }
  }

  /* Optional same-port proxy USB2 + guest USB4/CIO mask published by Aura. */
  Prop = dt_get_prop ("/chosen", "aura,proxy-usb4-port-mask", &Len);
  if ((Prop != NULL) && (Len == sizeof (RequestedProxyUsb4Mask))) {
    CopyMem (&RequestedProxyUsb4Mask, Prop, sizeof (RequestedProxyUsb4Mask));
  }

  Board = FindUsbBoardDescriptor (ChipId, BoardId);
  if (Board == NULL) {
    if (!BuildDynamicUsbBoardFromAdt (ChipId, BoardId, RequestedProxyUsb4Mask, &mDynUsbBoard)) {
      return EFI_NOT_FOUND;
    }
    Board = &mDynUsbBoard;
  }

  /* Optional board opt-in policy marker from Aura. */
  if (Board->PolicyChosenProp != NULL) {
    UINT32  UsbPolicy = 0;
    Prop = dt_get_prop ("/chosen", Board->PolicyChosenProp, &Len);
    if ((Prop == NULL) || (Len != sizeof (UsbPolicy))) {
      return EFI_NOT_FOUND;
    }
    CopyMem (&UsbPolicy, Prop, sizeof (UsbPolicy));
    if (UsbPolicy != 1U) {
      return EFI_NOT_FOUND;
    }
  }

  for (p = 0; p < Board->MaxPorts; p++) {
    CHAR8  DrdName[16];
    CHAR8  PhyName[16];
    CHAR8  AcioName[16];
    if (Board->UseDynamicPortWindows && (Board->DynTypecPortMmio[p][0].Size == 0)) {
      continue;
    }
    AsciiSPrint (DrdName, sizeof (DrdName), "usb-drd%u", p);
    AsciiSPrint (PhyName, sizeof (PhyName), "atc-phy%u", p);
    AsciiSPrint (AcioName, sizeof (AcioName), "acio%u", p);
    if ((dt_get (DrdName) != NULL) && (dt_get (PhyName) != NULL)) {
      GuestMask |= (1U << p);
    } else if (((RequestedProxyUsb4Mask & (1U << p)) != 0) &&
               (dt_get (PhyName) != NULL) && (dt_get (AcioName) != NULL))
    {
      GuestMask     |= (1U << p);
      ProxyUsb4Mask |= (1U << p);
    }
  }

  if (GuestMask == 0) {
    DEBUG ((DEBUG_INIT | DEBUG_INFO, "Aura USB-C/USB4 ACPI (%a): no guest USB-C ports in ADT; skipping\n", Board->BoardName));
    return EFI_NOT_FOUND;
  }

  if (!BuilderInit (&TypecBuilder, Board->MaxSections)) {
    DEBUG ((DEBUG_ERROR, "Aura USB-C ACPI (%a): failed to allocate reserved handoff table\n", Board->BoardName));
    return EFI_OUT_OF_RESOURCES;
  }
  if ((Board->Usb4OemTableId != NULL) && !BuilderInit (&Usb4Builder, Board->MaxSections)) {
    DEBUG ((DEBUG_ERROR, "Aura USB4 ACPI (%a): failed to allocate reserved handoff table\n", Board->BoardName));
    return EFI_OUT_OF_RESOURCES;
  }

  for (p = 0; p < Board->MaxPorts; p++) {
    CHAR8      NodeName[32];
    dt_node_t  *Node;

    if ((GuestMask & (1U << p)) == 0) {
      continue;
    }

    /* 1. Extract live ADT ATCPHY tunables + CIO lane RX quirk. */
    AsciiSPrint (NodeName, sizeof (NodeName), "atc-phy%u", p);
    Node = dt_get (NodeName);
    BuilderExtractFromNode (&TypecBuilder, Node, (UINT16)p, mAtcPhyTunables, ARRAY_SIZE (mAtcPhyTunables));
    if (Board->HasLioaTunable) {
      BuilderExtractFromNode (&TypecBuilder, Node, (UINT16)p, &mAtcPhyLioaTunable, 1);
    }
    BuilderAppendTriple (
      &TypecBuilder, AURA_USBC_SEC_ATCPHY_LANE0_CIO, (UINT16)p,
      0x09000U + AUSPMA_RX_TOP_PMAFSM_RX_CTRL,
      AUSPMA_RX_TOP_PMAFSM_RX_CTRL_EQ_CDRLOCK_ON_START, 0U
      );
    BuilderAppendTriple (
      &TypecBuilder, AURA_USBC_SEC_ATCPHY_LANE1_CIO, (UINT16)p,
      0x10000U + AUSPMA_RX_TOP_PMAFSM_RX_CTRL,
      AUSPMA_RX_TOP_PMAFSM_RX_CTRL_EQ_CDRLOCK_ON_START, 0U
      );

    /* 2. Extract live ADT usb-drd tunables (skip on proxy-shared USB4-only ports). */
    if ((ProxyUsb4Mask & (1U << p)) == 0) {
      AsciiSPrint (NodeName, sizeof (NodeName), "usb-drd%u", p);
      Node = dt_get (NodeName);
      BuilderExtractFromNode (&TypecBuilder, Node, (UINT16)p, mDrdTunables, ARRAY_SIZE (mDrdTunables));
    }

    /* 3. Extract live ADT acio + DROM + dart-acio + apciec + dart-apciec tunables. */
    if (Board->Usb4OemTableId != NULL) {
      AsciiSPrint (NodeName, sizeof (NodeName), "acio%u", p);
      Node = dt_get (NodeName);
      if (Node != NULL) {
        CONST VOID  *Drom;
        UINTN       DromLen = 0;
        BuilderExtractFromNode (&Usb4Builder, Node, (UINT16)p, Board->AcioTunables, Board->AcioTunableCount);
        Drom = dt_node_prop (Node, "thunderbolt-drom", &DromLen);
        if ((Drom != NULL) && (DromLen > 0) && (DromLen <= 1024)) {
          BuilderAppendRaw (&Usb4Builder, AURA_USBC_SEC_ACIO_DROM, (UINT16)p, Drom, (UINT32)DromLen);
        }
      }

      AsciiSPrint (NodeName, sizeof (NodeName), "dart-acio%u", p);
      Node = dt_get (NodeName);
      if (Node != NULL) {
        TUNABLE_SPEC  DartSpec = {
          "dart-tunables-instance-0", AURA_USBC_SEC_DART_ACIO, 0x00000U, Board->DartTunableRegSize, TRUE
        };
        BuilderExtractFromNode (&Usb4Builder, Node, (UINT16)p, &DartSpec, 1);
      }

      AsciiSPrint (NodeName, sizeof (NodeName), "apciec%u", p);
      Node = dt_get (NodeName);
      BuilderExtractFromNode (&Usb4Builder, Node, (UINT16)p, Board->ApciecTunables, Board->ApciecTunableCount);

      AsciiSPrint (NodeName, sizeof (NodeName), "dart-apciec%u", p);
      Node = dt_get (NodeName);
      if (Node != NULL) {
        TUNABLE_SPEC  DartSpec = {
          "dart-tunables-instance-0", AURA_USBC_SEC_DART_APCIEC, 0x00000U, Board->DartTunableRegSize, TRUE
        };
        BuilderExtractFromNode (&Usb4Builder, Node, (UINT16)p, &DartSpec, 1);
      }
    }
  }

  PopulateAdtHwDesc (Board, GuestMask, &HwDesc);
  BuilderAppendRaw (&TypecBuilder, AURA_USBC_SEC_HW_DESC, 0U, &HwDesc, sizeof (HwDesc));
  BuilderFinalize (&TypecBuilder, Board, GuestMask, ProxyUsb4Mask);

  if (Board->Usb4OemTableId != NULL) {
    BuilderAppendRaw (&Usb4Builder, AURA_USBC_SEC_HW_DESC, 0U, &HwDesc, sizeof (HwDesc));
    /* 4. Append Thunderbolt PCIe IOMMU & Resizable BAR policy + live ADT BAR windows. */
    ZeroMem (&mUsb4PolicyState, sizeof (mUsb4PolicyState));
    mUsb4PolicyState.Policy.Version            = AURA_USB4_PCIE_POLICY_VERSION;
    mUsb4PolicyState.Policy.IommuMode          = AURA_USB4_IOMMU_IDENTITY;
    mUsb4PolicyState.Policy.ResizableBarEnable = 1U;
    mUsb4PolicyState.Policy.DramBase           = dt_get_u64 ("chosen", "dram-base", 0);
    mUsb4PolicyState.Policy.DramSize           = dt_get_u64 ("chosen", "dram-size", 0);
    for (p = 0; (p < Board->MaxPorts) && (p < AURA_USB4_MAX_POLICY_PORTS); p++) {
      ExtractApciecRanges (p, Board, &mUsb4PolicyState.Policy.Ports[p]);
    }
    {
      UINT32  SecIdxBefore = Usb4Builder.SectionCount;
      BuilderAppendRaw (
        &Usb4Builder,
        AURA_USBC_SEC_PCIE_POLICY,
        0U,
        &mUsb4PolicyState.Policy,
        sizeof (AURA_USB4_PCIE_POLICY)
        );
      if (Usb4Builder.SectionCount > SecIdxBefore) {
        mUsb4PolicyState.PolicyOffset = Usb4Builder.Sections[SecIdxBefore].DataOffset;
      }
    }

    BuilderFinalize (&Usb4Builder, Board, GuestMask, ProxyUsb4Mask);
  }

  DEBUG ((
    DEBUG_INIT | DEBUG_INFO,
    "Aura USB-C/USB4 handoff built (%a): guest=0x%x proxy_usb4=0x%x TYPC=%u sections (%u B), USB4=%u sections (%u B)\n",
    Board->BoardName,
    GuestMask, ProxyUsb4Mask,
    TypecBuilder.SectionCount, TypecBuilder.PayloadCursor,
    (Board->Usb4OemTableId != NULL) ? Usb4Builder.SectionCount : 0U,
    (Board->Usb4OemTableId != NULL) ? Usb4Builder.PayloadCursor : 0U
    ));

  Status = InstallTypecSsdt (AcpiTable, Board, GuestMask, (UINT64)(UINTN)TypecBuilder.Buffer);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Aura USB-C ACPI (%a): TYPC SSDT install failed: %r\n", Board->BoardName, Status));
  }

  if (Board->Usb4OemTableId != NULL) {
    UINTN       Usb4Handle = 0;
    EFI_HANDLE  ProtHandle = NULL;
    Status = InstallUsb4Ssdt (
               AcpiTable,
               Board,
               GuestMask,
               (UINT64)(UINTN)Usb4Builder.Buffer,
               &mUsb4PolicyState.Policy,
               &Usb4Handle
               );
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "Aura USB4 ACPI (%a): USB4 SSDT install failed: %r\n", Board->BoardName, Status));
    } else {
      mUsb4PolicyState.Protocol.UpdatePolicy = AuraUsb4UpdatePolicy;
      mUsb4PolicyState.AcpiTable             = AcpiTable;
      mUsb4PolicyState.Board                 = Board;
      mUsb4PolicyState.GuestPortMask         = GuestMask;
      mUsb4PolicyState.HandoffBuf            = Usb4Builder.Buffer;
      mUsb4PolicyState.Usb4TableHandle       = Usb4Handle;
      mUsb4PolicyState.Active                = TRUE;
      (VOID)gBS->InstallMultipleProtocolInterfaces (
                   &ProtHandle,
                   &gAuroraUsb4PolicyProtocolGuid,
                   &mUsb4PolicyState.Protocol,
                   NULL
                   );
    }
  }

  return EFI_SUCCESS;
}
