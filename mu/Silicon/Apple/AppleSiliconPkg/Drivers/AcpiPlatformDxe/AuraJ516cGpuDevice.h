/* SPDX-License-Identifier: MIT */
#ifndef AURA_J516C_GPU_DEVICE_H_
#define AURA_J516C_GPU_DEVICE_H_

#include <IndustryStandard/Acpi.h>

#define AURA_J516C_UNIFIED_DISPLAY_MARKER  "aura,windows-unified-display-v1"

/* TRUE for every table except the J516c unified GPU+Display SSDT ("AURA603F"),
 * which is admitted only when PcdAppleJ516cUnifiedDisplay is TRUE, /chosen
 * carries aura,windows-unified-display-v1 = 1, the machine is T6031/J516c
 * (chip 0x6031, board 0x46), /arm-io/dcp and /arm-io/disp0 exist, and all
 * seven iBoot GPU DRAM carveouts validate wholly outside UEFI System Memory
 * and patch the placeholder descriptors in place. */
BOOLEAN
AppleJ516cGpuTableAdmitted (
  IN OUT EFI_ACPI_DESCRIPTION_HEADER  *Table,
  IN     UINTN                        Size
  );

#endif
