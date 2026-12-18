/* SPDX-License-Identifier: MIT */
#ifndef AURA_J313_GPU_DEVICE_H_
#define AURA_J313_GPU_DEVICE_H_

#include <IndustryStandard/Acpi.h>

#define AURA_J313_UNIFIED_DISPLAY_MARKER  "aura,windows-unified-display-v1"

/* TRUE for every table except the J313 unified GPU+Display SSDT ("AURA810F"),
 * which is admitted only when PcdAppleJ313UnifiedDisplay is TRUE, /chosen
 * carries aura,windows-unified-display-v1 = 1, the machine is T8103/J313
 * (chip 0x8103, board 0x26), /arm-io/dcp, /arm-io/disp0, /arm-io/sgx,
 * /arm-io/gfx-asc, and /arm-io/gfx-asc/iop-gfx-nub exist, and all seven iBoot
 * G13G 27.2 (26B131) GPU DRAM carveouts validate wholly outside UEFI System
 * Memory and patch the placeholder descriptors in place. */
BOOLEAN
AppleJ313GpuTableAdmitted (
  IN OUT EFI_ACPI_DESCRIPTION_HEADER  *Table,
  IN     UINTN                        Size
  );

#endif
