/** @file
  J804 (T8152 / Apple M6) Keyboard Backlight SSDT (ACPI\NTAS0051).

    0: fpwm0 register block  0x331040000..0x331043FFF (0x4000)
    1: PMGR PS_FPWM0         0x300700C40..0x300700C43 (0x4, exact 4-byte slot)

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

DefinitionBlock ("KBL.aml", "SSDT", 0x02, "AURORA", "J804KBL0", 0x00000001)
{
    Scope (\_SB)
    {
        Device (KBL0)
        {
            Name (_HID, "NTAS0051")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000331040000, 0x0000000331043FFF, 0, 0x00004000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000300700C40, 0x0000000300700C43, 0, 0x00000004)
            })
            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,kbl-pwm-clock-hz", 24000000 },
                    Package () { "ntasp,kbl-pwm-period-ns", 40000 },
                    Package () { "ntasp,kbl-max-brightness", 255 },
                    Package () { "ntasp,preboot-owner", "none" },
                    Package () { "ntasp,preboot-handoff-required", Zero }
                }
            })
        }
    }
}
