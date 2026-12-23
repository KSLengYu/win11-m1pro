/*
 * Copyright (c) 2026 Aurora Silicon
 * SPDX-License-Identifier: MIT
 */

/** @file
  J516c (MacBook Pro 16" M3 Max / T6031) SMC power button & lid switch devnode.

  Empty _CRS by contract: AppleSmcButtons (ACPI\NTAS0054) reaches the SMC
  exclusively through AppleSmcGpio's GUID_DEVINTERFACE_APPLE_SMC interface
  to poll `bHLD` (Touch ID / power button) and `MSLD` (lid open/closed).
**/

DefinitionBlock ("PBTN.aml", "SSDT", 0x02, "Apple", "J516PBTN", 0x00000001)
{
    Scope (\_SB)
    {
        Device (PBTN)
        {
            Name (_HID, "NTAS0054")
            Name (_UID, Zero)
            Name (_CRS, ResourceTemplate () { })
            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
