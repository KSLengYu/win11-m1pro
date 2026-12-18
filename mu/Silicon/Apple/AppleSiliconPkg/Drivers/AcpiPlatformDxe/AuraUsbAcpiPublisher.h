/** @file
  Unified Apple Silicon Dynamic USB-C & USB4/Thunderbolt ACPI Publisher.

  Extracts live iBoot ADT tunables and router DROM into EfiReservedMemoryType
  handoff buffers (zero proprietary blobs in firmware or driver sources) and
  publishes board-configured TYPC (AppleTypeC.sys) and USB4 (AppleUsb4.sys)
  SSDTs for guest-owned ports surviving Aura's proxy-port strip.

  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

#ifndef AURA_USB_ACPI_PUBLISHER_H_
#define AURA_USB_ACPI_PUBLISHER_H_

#include <Protocol/AcpiTable.h>
#include <Uefi.h>

#define AURA_USBC_HANDOFF_MAGIC    0x54435541U /* 'AUCT' */
#define AURA_USBC_HANDOFF_VERSION  1U
#define AURA_USBC_HANDOFF_SIZE     0x10000U    /* 64 KiB EfiReservedMemoryType */

/* Tagged tunable / data section IDs inside the reserved handoff table. */
#define AURA_USBC_SEC_ATCPHY_AXI2AF       0x01U
#define AURA_USBC_SEC_ATCPHY_COMMON_B     0x02U
#define AURA_USBC_SEC_ATCPHY_LANE0_USB    0x03U
#define AURA_USBC_SEC_ATCPHY_LANE1_USB    0x04U
#define AURA_USBC_SEC_ATCPHY_LANE0_CIO    0x05U
#define AURA_USBC_SEC_ATCPHY_LANE1_CIO    0x06U
#define AURA_USBC_SEC_ATCPHY_USB2_DFLT    0x07U
#define AURA_USBC_SEC_ATCPHY_USB2_HOST    0x08U
#define AURA_USBC_SEC_ATCPHY_USB2_DEV     0x09U
#define AURA_USBC_SEC_ATCPHY_LIOA         0x0AU
#define AURA_USBC_SEC_DWC3_GBL_DFLT       0x10U
#define AURA_USBC_SEC_DWC3_GBL_HOST       0x11U
#define AURA_USBC_SEC_DWC3_LINK_DFLT      0x12U
#define AURA_USBC_SEC_DWC3_DBG_DFLT       0x13U
#define AURA_USBC_SEC_DWC3_PIPEHANDLER    0x14U
#define AURA_USBC_SEC_DWC3_CFG_HOST       0x15U
#define AURA_USBC_SEC_ACIO_RC             0x20U
#define AURA_USBC_SEC_ACIO_NHI            0x21U
#define AURA_USBC_SEC_ACIO_PCIE_ADAPTER   0x22U
#define AURA_USBC_SEC_ACIO_ROUTER_AP_FW   0x23U
#define AURA_USBC_SEC_ACIO_DROM           0x24U
#define AURA_USBC_SEC_DART_ACIO           0x25U
#define AURA_USBC_SEC_APCIEC_RC           0x30U
#define AURA_USBC_SEC_APCIEC_FABRIC       0x31U
#define AURA_USBC_SEC_APCIEC_DEBUG        0x32U
#define AURA_USBC_SEC_APCIEC_PORT0_CFG    0x33U
#define AURA_USBC_SEC_DART_APCIEC         0x34U
#define AURA_USBC_SEC_PCIE_POLICY         0x35U
#define AURA_USBC_SEC_HW_DESC             0x36U

#define AURA_USBC_SEC_FLAG_RAW            0x0001U /* Payload is raw bytes, not triples */

#define AURA_USBC_HW_DESC_VERSION          1U
#define AURA_USBC_HW_DESC_FLAG_HAS_LIOA    (1U << 0)
#define AURA_USBC_HW_DESC_FLAG_ACIO_V1     (1U << 1)
#define AURA_USBC_HW_DESC_FLAG_HAS_AOP_CRS (1U << 2)
#define AURA_USBC_HW_DESC_FLAG_DP_ALT_MODE (1U << 3)
#define AURA_USBC_HW_DESC_FLAG_PMGR_LAYOUT (1U << 4)
#define AURA_USBC_HW_DESC_FLAG_CIO_RESET   (1U << 5)

#define AURA_USB4_PCIE_POLICY_VERSION     1U
#define AURA_USB4_MAX_POLICY_PORTS        4U

#define AURA_USB4_IOMMU_IDENTITY          0U
#define AURA_USB4_IOMMU_STRICT            1U
#define AURA_USB4_IOMMU_BYPASS            2U
#define AURA_USB4_IOMMU_DISABLED          3U
#define AURA_USB4_IOMMU_COUNT             4U

#pragma pack(push, 1)

typedef struct {
  UINT32  Offset;
  UINT32  Mask;
  UINT32  Value;
} AURA_USBC_TUNABLE_TRIPLE;

typedef struct {
  UINT16  SectionId;
  UINT16  PortIndex;
  UINT16  Flags;
  UINT16  Reserved;
  UINT32  DataOffset; /* Byte offset from start of handoff buffer */
  UINT32  DataSize;   /* Byte size of payload */
} AURA_USBC_HANDOFF_SECTION;

typedef struct {
  UINT32  Magic;
  UINT32  Version;
  UINT32  TotalSize;
  UINT32  UsedBytes;
  UINT32  ChipId;
  UINT32  BoardId;
  UINT32  GuestPortMask;
  UINT32  SectionCount;
  UINT32  Crc32;
  UINT32  ProxyUsb4PortMask; /* Subset of GuestPortMask where Aura owns USB2/DWC3 and guest owns USB4/CIO only */
  /* Followed by SectionCount AURA_USBC_HANDOFF_SECTION descriptors, then payload bytes. */
} AURA_USBC_HANDOFF_HEADER;

typedef struct {
  UINT64  EcamBase;
  UINT64  EcamSize;
  UINT64  Mmio64Base;
  UINT64  Mmio64Size;
  UINT64  Mmio32Base;
  UINT64  Mmio32Size;
  UINT64  Pref32Base;
  UINT64  Pref32Size;
} AURA_USB4_PORT_PCI_WINDOWS;

typedef struct {
  UINT32                      Version;
  UINT8                       IommuMode;
  UINT8                       ResizableBarEnable;
  UINT16                      Reserved0;
  UINT64                      DramBase;
  UINT64                      DramSize;
  AURA_USB4_PORT_PCI_WINDOWS  Ports[AURA_USB4_MAX_POLICY_PORTS];
} AURA_USB4_PCIE_POLICY;

typedef struct {
  UINT32  Version;                             /* AURA_USBC_HW_DESC_VERSION (1) */
  UINT32  Flags;                               /* AURA_USBC_HW_DESC_FLAG_* */
  UINT8   SpmiBusCount;                        /* 1 or 2 */
  UINT8   DpXbarKind;                          /* 0=None, 1=T6030, 2=T8142 */
  UINT8   DcpExtMask;                          /* bit d = /arm-io/dcpext{d} present */
  UINT8   Reserved0;
  UINT8   HpmBus[AURA_USB4_MAX_POLICY_PORTS];  /* 0=nub-spmi-a0, 1=nub-spmi-a1 */
  UINT8   HpmUsid[AURA_USB4_MAX_POLICY_PORTS]; /* 0xFF if absent */
  UINT8   DpXbarState[AURA_USB4_MAX_POLICY_PORTS];
  UINT32  LstxPins[AURA_USB4_MAX_POLICY_PORTS]; /* 0xFFFFFFFF if absent */
  UINT64  AopGpioPa;                           /* Translated PA of /arm-io/aop-gpio{,0} */
  UINT32  AopGpioSize;                         /* Size of /arm-io/aop-gpio{,0} */
  UINT32  DpXbarOffset;                        /* 0x4C000 or 0 */
  UINT32  PmgrPortStride;
  UINT32  PmgrCioSubOff;
  UINT32  PmgrPcieSubOff;
  UINT32  PmgrCioUsbSubOff;
  UINT8   PmgrPortSlot[AURA_USB4_MAX_POLICY_PORTS];
  UINT32  CioResetReg;
  UINT8   CioReqStride;
  UINT8   CioBusyBaseBit;
  UINT8   CioBusyStride;
  UINT8   Reserved1;
  UINT32  CioPreBusyMask;
} AURA_USBC_ADT_HW_DESC;

#pragma pack(pop)

STATIC_ASSERT (sizeof (AURA_USBC_ADT_HW_DESC) == 88, "AURA_USBC_ADT_HW_DESC ABI size");

EFI_STATUS
AuraInstallUsbTables (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  );

#endif /* AURA_USB_ACPI_PUBLISHER_H_ */
