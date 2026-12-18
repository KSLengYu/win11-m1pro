/* SPDX-License-Identifier: MIT */
#ifndef AURA_PMP_PUBLISHER_H_
#define AURA_PMP_PUBLISHER_H_

#include <PiDxe.h>
#include <Protocol/AcpiTable.h>

EFI_STATUS
AuraInstallPmpTable (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  );

#endif /* AURA_PMP_PUBLISHER_H_ */
