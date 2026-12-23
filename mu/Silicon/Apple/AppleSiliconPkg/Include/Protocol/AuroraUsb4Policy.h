/** @file
  Protocol published by AcpiPlatformDxe (AuraUsbAcpiPublisher) allowing
  AuroraBios / DeviceBootManagerLib to synchronize live Thunderbolt/USB4
  PCIe IOMMU and Resizable BAR policies into both the 'AUCT' handoff buffer
  and the installed USB4 ACPI SSDT (_DSD) before OS boot.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef AURORA_USB4_POLICY_PROTOCOL_H_
#define AURORA_USB4_POLICY_PROTOCOL_H_

#include <Uefi.h>

// {3A7C9E14-5B28-4F61-8D42-9E10C6A7B351}
#define AURORA_USB4_POLICY_PROTOCOL_GUID \
  { 0x3A7C9E14, 0x5B28, 0x4F61, { 0x8D, 0x42, 0x9E, 0x10, 0xC6, 0xA7, 0xB3, 0x51 } }

typedef struct _AURORA_USB4_POLICY_PROTOCOL AURORA_USB4_POLICY_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *AURORA_USB4_UPDATE_POLICY)(
  IN AURORA_USB4_POLICY_PROTOCOL  *This,
  IN UINT8                        TbtIommuMode,
  IN UINT8                        PcieResizableBar
  );

struct _AURORA_USB4_POLICY_PROTOCOL {
  AURORA_USB4_UPDATE_POLICY  UpdatePolicy;
};

extern EFI_GUID  gAuroraUsb4PolicyProtocolGuid;

#endif  // AURORA_USB4_POLICY_PROTOCOL_H_
