/* SPDX-License-Identifier: MIT */
#ifndef AURA_SECBOOT_PUBLISHER_H_
#define AURA_SECBOOT_PUBLISHER_H_

#include <PiDxe.h>
#include <Protocol/AcpiTable.h>

EFI_STATUS
AuraInstallSecBootTable (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  );

#endif /* AURA_SECBOOT_PUBLISHER_H_ */
