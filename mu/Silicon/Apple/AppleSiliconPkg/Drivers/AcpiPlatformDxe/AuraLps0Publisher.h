/* SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT */
#ifndef AURA_LPS0_PUBLISHER_H_
#define AURA_LPS0_PUBLISHER_H_

#include <PiDxe.h>
#include <Protocol/AcpiTable.h>

EFI_STATUS
AuraInstallLps0Table (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  );

#endif /* AURA_LPS0_PUBLISHER_H_ */
