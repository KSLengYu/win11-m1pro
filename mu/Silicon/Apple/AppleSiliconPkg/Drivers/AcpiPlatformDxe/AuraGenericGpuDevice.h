/* SPDX-License-Identifier: MIT */
/*
 * Generic live-ADT unified Apple Silicon GPU + Display ACPI publisher
 * (_HID "AURAAGX0" with SoC-specific _CID fallback, SSDT "AURAGPU0").
 *
 * Runs only as a fallback when no static board GPU SSDT was installed and
 * Aura injected /chosen/aura,windows-unified-display-v1 == 1. Supports all
 * single-ASC (G13/G14/G15/G16) and dual-ASC (G17/G18) Apple Silicon SoCs
 * except T6032 (M3 Ultra), which is explicitly refused.
 */
#ifndef AURA_GENERIC_GPU_DEVICE_H_
#define AURA_GENERIC_GPU_DEVICE_H_

#include <Protocol/AcpiTable.h>
#include <Uefi.h>

#define AURA_GENERIC_UNIFIED_DISPLAY_MARKER  "aura,windows-unified-display-v1"

EFI_STATUS
AuraInstallGenericGpuTable (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  );

#endif /* AURA_GENERIC_GPU_DEVICE_H_ */
