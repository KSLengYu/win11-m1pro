/* SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT */
/*
 * Universal Aurora Modern Standby (LPS0 / PNP0D80) dynamic SSDT publisher.
 *
 * Publishes SSDT AURALPS0 (\_SB.LPS0, _HID PNP0D80, Microsoft LPS0 _DSM UUID
 * c4eb40a0-6cd2-11e2-bcfd-0800200c9a66) across all M1-M6 boards ONLY when BOTH
 * /chosen/aura,windows-s0ix-v1 == 1 and /chosen/aura,windows-psci-suspend-v1 == 1.
 *
 * Without both markers, returns EFI_NOT_FOUND silently so non-sleep boots
 * remain completely unchanged and emit zero missing-property warnings.
 */
#include <PiDxe.h>
#include <IndustryStandard/Acpi.h>
#include <Library/AppleDTLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>

#include "AuraLps0Publisher.h"

/*
 * Compiled with Intel iasl from:
 *
 * DefinitionBlock ("AURALPS0.aml", "SSDT", 2, "AURORA", "AURALPS0", 0x00000001)
 * {
 *     Scope (\_SB)
 *     {
 *         Device (LPS0)
 *         {
 *             Name (_HID, EisaId ("PNP0D80"))
 *             Name (_UID, One)
 *             Name (DOFC, Zero)
 *             Name (DONC, Zero)
 *             Name (ENTC, Zero)
 *             Name (EXTC, Zero)
 *             Method (_STA, 0, NotSerialized) { Return (0x0F) }
 *             Method (_DSM, 4, Serialized) {
 *                 If (LEqual (Arg0, ToUUID ("c4eb40a0-6cd2-11e2-bcfd-0800200c9a66"))) {
 *                     If (LEqual (Arg1, Zero)) {
 *                         If (LEqual (Arg2, Zero)) { Return (Buffer (One) { 0x7B }) }
 *                         If (LEqual (Arg2, One))  { Return (Package (Zero) {}) }
 *                         If (LEqual (Arg2, 0x03)) { Increment (DOFC) Return (Zero) }
 *                         If (LEqual (Arg2, 0x04)) { Increment (DONC) Return (Zero) }
 *                         If (LEqual (Arg2, 0x05)) { Increment (ENTC) Return (Zero) }
 *                         If (LEqual (Arg2, 0x06)) { Increment (EXTC) Return (Zero) }
 *                         Return (Zero)
 *                     }
 *                 }
 *                 Return (Buffer (One) { 0x00 })
 *             }
 *         }
 *     }
 * }
 */
STATIC CONST UINT8  mAuraLps0SsdtTemplate[] = {
  0x53, 0x53, 0x44, 0x54, 0xDB, 0x00, 0x00, 0x00,
  0x02, 0xF3, 0x41, 0x55, 0x52, 0x4F, 0x52, 0x41,
  0x41, 0x55, 0x52, 0x41, 0x4C, 0x50, 0x53, 0x30,
  0x01, 0x00, 0x00, 0x00, 0x49, 0x4E, 0x54, 0x4C,
  0x08, 0x04, 0x26, 0x20, 0x10, 0x46, 0x0B, 0x5C,
  0x5F, 0x53, 0x42, 0x5F, 0x5B, 0x82, 0x4D, 0x0A,
  0x4C, 0x50, 0x53, 0x30, 0x08, 0x5F, 0x48, 0x49,
  0x44, 0x0C, 0x41, 0xD0, 0x0D, 0x80, 0x08, 0x5F,
  0x55, 0x49, 0x44, 0x01, 0x08, 0x44, 0x4F, 0x46,
  0x43, 0x00, 0x08, 0x44, 0x4F, 0x4E, 0x43, 0x00,
  0x08, 0x45, 0x4E, 0x54, 0x43, 0x00, 0x08, 0x45,
  0x58, 0x54, 0x43, 0x00, 0x14, 0x09, 0x5F, 0x53,
  0x54, 0x41, 0x00, 0xA4, 0x0A, 0x0F, 0x14, 0x44,
  0x07, 0x5F, 0x44, 0x53, 0x4D, 0x0C, 0xA0, 0x47,
  0x06, 0x93, 0x68, 0x11, 0x13, 0x0A, 0x10, 0xA0,
  0x40, 0xEB, 0xC4, 0xD2, 0x6C, 0xE2, 0x11, 0xBC,
  0xFD, 0x08, 0x00, 0x20, 0x0C, 0x9A, 0x66, 0xA0,
  0x4E, 0x04, 0x93, 0x69, 0x00, 0xA0, 0x09, 0x93,
  0x6A, 0x00, 0xA4, 0x11, 0x03, 0x01, 0x7B, 0xA0,
  0x08, 0x93, 0x6A, 0x01, 0xA4, 0x12, 0x02, 0x00,
  0xA0, 0x0C, 0x93, 0x6A, 0x0A, 0x03, 0x75, 0x44,
  0x4F, 0x46, 0x43, 0xA4, 0x00, 0xA0, 0x0C, 0x93,
  0x6A, 0x0A, 0x04, 0x75, 0x44, 0x4F, 0x4E, 0x43,
  0xA4, 0x00, 0xA0, 0x0C, 0x93, 0x6A, 0x0A, 0x05,
  0x75, 0x45, 0x4E, 0x54, 0x43, 0xA4, 0x00, 0xA0,
  0x0C, 0x93, 0x6A, 0x0A, 0x06, 0x75, 0x45, 0x58,
  0x54, 0x43, 0xA4, 0x00, 0xA4, 0x00, 0xA4, 0x11,
  0x03, 0x01, 0x00
};

STATIC
BOOLEAN
AuraLps0ChosenFlag (
  IN dt_node_t    *Chosen,
  IN CONST CHAR8  *Name
  )
{
  CONST VOID  *Property;
  UINTN       Length = 0;
  UINT32      Value;

  // dt_prop, not dt_get_prop: absent markers are the normal default and must
  // not print a missing-property warning.
  Property = (Chosen != NULL) ? dt_prop (Chosen, Name, &Length) : NULL;
  if ((Property == NULL) || (Length != sizeof (Value))) {
    return FALSE;
  }

  CopyMem (&Value, Property, sizeof (Value));
  return (BOOLEAN)(Value == 1);
}

EFI_STATUS
AuraInstallLps0Table (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  )
{
  dt_node_t                    *Chosen;
  EFI_ACPI_DESCRIPTION_HEADER  *Table;
  UINTN                        TableHandle;
  EFI_STATUS                   Status;

  if (AcpiTable == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Chosen = dt_get ("/chosen");
  if (!AuraLps0ChosenFlag (Chosen, "aura,windows-s0ix-v1") ||
      !AuraLps0ChosenFlag (Chosen, "aura,windows-psci-suspend-v1"))
  {
    return EFI_NOT_FOUND;
  }

  Table = AllocateCopyPool (sizeof (mAuraLps0SsdtTemplate), mAuraLps0SsdtTemplate);
  if (Table == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Table->Checksum = 0;
  Table->Checksum = CalculateCheckSum8 ((CONST UINT8 *)Table, sizeof (mAuraLps0SsdtTemplate));

  TableHandle = 0;
  Status      = AcpiTable->InstallAcpiTable (
                             AcpiTable,
                             Table,
                             sizeof (mAuraLps0SsdtTemplate),
                             &TableHandle
                             );
  FreePool (Table);

  if (!EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_INIT | DEBUG_INFO,
      "Aura LPS0: SSDT AURALPS0 (PNP0D80) published (%u bytes)\n",
      (UINT32)sizeof (mAuraLps0SsdtTemplate)
      ));
  }

  return Status;
}
