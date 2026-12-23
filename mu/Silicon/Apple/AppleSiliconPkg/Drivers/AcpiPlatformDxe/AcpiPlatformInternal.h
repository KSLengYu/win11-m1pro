/** @file
  Internal shared helpers and publisher entrypoints for AcpiPlatformDxe.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

#ifndef ACPI_PLATFORM_INTERNAL_H_
#define ACPI_PLATFORM_INTERNAL_H_

#include <PiDxe.h>
#include <Protocol/AcpiTable.h>
#include <Library/AmlLib/AmlLib.h>

extern CONST EFI_GUID  gAppleAnsDsdPropertiesGuid;

EFI_STATUS
AppleAnsAddMemoryResource (
  IN AML_OBJECT_NODE_HANDLE  CrsNode,
  IN UINT64                  Base,
  IN UINT64                  Length
  );

#if NTASI_ENABLE_DISPLAY_ACPI_PUBLICATION && (NTASI_GPU_ACPI_HID != 24)
EFI_STATUS
NtasiInstallDisplayTable (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  );
#endif

#if NTASI_GPU_RESOURCE_PROFILE
VOID
NtasiPublishGpuIfEnabled (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  );
#endif

#if NTASI_ENABLE_WIRELESS_DART_HANDOFF
EFI_STATUS
NtasiInstallWirelessDartTable (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  );
#endif

#if NTASI_ENABLE_MCA_PUBLICATION || NTASI_ENABLE_AOP_PUBLICATION || NTASI_ENABLE_ISP_PUBLICATION
VOID
NtasiInstallMediaTables (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  );
#endif

EFI_STATUS
NtasiInstallBatteryTable (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  );

EFI_STATUS
AcpiPlatformInstallAppleAnsTable (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  );

#endif /* ACPI_PLATFORM_INTERNAL_H_ */
