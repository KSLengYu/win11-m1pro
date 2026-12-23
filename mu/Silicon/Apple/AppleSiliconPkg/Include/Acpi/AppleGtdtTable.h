/** @file
  Shared Apple Silicon ACPI 6.4 Generic Timer Description Table (GTDT).

  SoC packages include this header from their AcpiTables/GTDT.aslc, optionally
  overriding APPLE_GTDT_*_GSIV / APPLE_GTDT_VIRTUAL_EL2_FLAGS before inclusion.

  Copyright (c) 2023, amarioguy (AppleWOA authors).
  Copyright (c) 2026 Aurora Silicon.
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

#ifndef APPLE_GTDT_TABLE_H_
#define APPLE_GTDT_TABLE_H_

#include <Library/PcdLib.h>
#include <Library/AcpiLib.h>
#include <IndustryStandard/Acpi64.h>
#include <Acpi/AcpiHeader.h>

#define SYSTEM_TIMER_BASE_ADDRESS   0xFFFFFFFFFFFFFFFFULL
#define CNT_READ_BASE_ADDRESS       0xFFFFFFFFFFFFFFFFULL

#define GTDT_TIMER_EDGE_TRIGGERED   EFI_ACPI_6_4_GTDT_TIMER_FLAG_TIMER_INTERRUPT_MODE
#define GTDT_TIMER_LEVEL_TRIGGERED  0
#define GTDT_TIMER_ACTIVE_LOW       EFI_ACPI_6_4_GTDT_TIMER_FLAG_TIMER_INTERRUPT_POLARITY
#define GTDT_TIMER_ACTIVE_HIGH      0
#define GTDT_TIMER_SAVE_CONTEXT     EFI_ACPI_6_4_GTDT_TIMER_FLAG_ALWAYS_ON_CAPABILITY
#define GTDT_TIMER_LOSE_CONTEXT     0

#define GTDT_GTIMER_FLAGS           (GTDT_TIMER_LOSE_CONTEXT | GTDT_TIMER_ACTIVE_HIGH | GTDT_TIMER_LEVEL_TRIGGERED)

#ifndef APPLE_GTDT_SECURE_EL1_GSIV
#define APPLE_GTDT_SECURE_EL1_GSIV     FixedPcdGet32 (PcdArmArchTimerSecIntrNum)
#endif
#ifndef APPLE_GTDT_NONSECURE_EL1_GSIV
#define APPLE_GTDT_NONSECURE_EL1_GSIV  FixedPcdGet32 (PcdArmArchTimerIntrNum)
#endif
#ifndef APPLE_GTDT_VIRTUAL_EL1_GSIV
#define APPLE_GTDT_VIRTUAL_EL1_GSIV    FixedPcdGet32 (PcdArmArchTimerVirtIntrNum)
#endif
#ifndef APPLE_GTDT_NONSECURE_EL2_GSIV
#define APPLE_GTDT_NONSECURE_EL2_GSIV  FixedPcdGet32 (PcdArmArchTimerHypIntrNum)
#endif
#ifndef APPLE_GTDT_VIRTUAL_EL2_GSIV
#define APPLE_GTDT_VIRTUAL_EL2_GSIV    0
#endif
#ifndef APPLE_GTDT_VIRTUAL_EL2_FLAGS
#define APPLE_GTDT_VIRTUAL_EL2_FLAGS   0
#endif

#pragma pack (1)
typedef struct {
  EFI_ACPI_6_4_GENERIC_TIMER_DESCRIPTION_TABLE  Gtdt;
} EFI_ACPI_6_4_GENERIC_TIMER_DESCRIPTION_TABLES;
#pragma pack ()

EFI_ACPI_6_4_GENERIC_TIMER_DESCRIPTION_TABLES  Gtdt = {
  {
    __ACPI_HEADER (
      EFI_ACPI_6_4_GENERIC_TIMER_DESCRIPTION_TABLE_SIGNATURE,
      EFI_ACPI_6_4_GENERIC_TIMER_DESCRIPTION_TABLES,
      EFI_ACPI_6_4_GENERIC_TIMER_DESCRIPTION_TABLE_REVISION
      ),
    SYSTEM_TIMER_BASE_ADDRESS,                             // UINT64  CntControlBasePhysicalAddress
    EFI_ACPI_RESERVED_DWORD,                               // UINT32  Reserved
    APPLE_GTDT_SECURE_EL1_GSIV,                            // UINT32  SecurePL1TimerGSIV
    GTDT_GTIMER_FLAGS,                                     // UINT32  SecurePL1TimerFlags
    APPLE_GTDT_NONSECURE_EL1_GSIV,                         // UINT32  NonSecurePL1TimerGSIV
    GTDT_GTIMER_FLAGS,                                     // UINT32  NonSecurePL1TimerFlags
    APPLE_GTDT_VIRTUAL_EL1_GSIV,                           // UINT32  VirtualTimerGSIV
    GTDT_GTIMER_FLAGS,                                     // UINT32  VirtualTimerFlags
    APPLE_GTDT_NONSECURE_EL2_GSIV,                         // UINT32  NonSecurePL2TimerGSIV
    GTDT_GTIMER_FLAGS,                                     // UINT32  NonSecurePL2TimerFlags
    CNT_READ_BASE_ADDRESS,                                 // UINT64  CntReadBasePhysicalAddress
    0,                                                     // UINT32  PlatformTimerCount
    sizeof (EFI_ACPI_6_4_GENERIC_TIMER_DESCRIPTION_TABLE), // UINT32  PlatformTimerOffset
    APPLE_GTDT_VIRTUAL_EL2_GSIV,                           // UINT32  VirtualPL2TimerGSIV
    APPLE_GTDT_VIRTUAL_EL2_FLAGS                           // UINT32  VirtualPL2TimerFlags
  }
};

VOID *CONST  ReferenceAcpiTable = &Gtdt;

#endif /* APPLE_GTDT_TABLE_H_ */
