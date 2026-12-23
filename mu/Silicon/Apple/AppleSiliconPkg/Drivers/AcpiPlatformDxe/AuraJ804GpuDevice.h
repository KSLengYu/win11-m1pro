/* SPDX-License-Identifier: MIT */
#ifndef AURA_J804_GPU_DEVICE_H_
#define AURA_J804_GPU_DEVICE_H_

#include <IndustryStandard/Acpi.h>

#define AURA_J804_UNIFIED_DISPLAY_MARKER  "aura,windows-unified-display-v1"
#define AURA_J804_GPU_FW_MARKER           "aura,windows-gpu-fw-v1"

/* TRUE for every table except J804 GPU SSDTs ("AURA815F" unified AURA8151 and
 * "AURA815G" render-only AURA8152), which are mutually exclusive and admitted
 * only when PcdAppleJ804UnifiedDisplay is TRUE, chip-id == 0x8152, the required
 * ADT nodes exist, and all six iBoot G18G GPU DRAM carveouts validate wholly
 * outside UEFI System Memory and patch the placeholder descriptors in place. */
BOOLEAN
AppleJ804GpuTableAdmitted (
  IN OUT EFI_ACPI_DESCRIPTION_HEADER  *Table,
  IN     UINTN                        Size
  );

#endif
