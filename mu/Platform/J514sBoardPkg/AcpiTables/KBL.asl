/** @file
  J514s (MacBook Pro 14" M3 Pro / T6030) internal keyboard backlight (FPWM).

  Uses AppleKbdBacklight's chip-independent 3-resource exact-register contract:
    0: /arm-io/pwm0 (fpwm,s5l8920x)  0x289040000 + 0x4000
    1: PMGR leaf ps_fpwm0            0x3507001D8 + 0x4
    2: PMGR parent ps_sio            0x3507001B8 + 0x4

  Provenance: live J514s macOS 27.3 ADT.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: MIT
**/

DefinitionBlock ("KBL.aml", "SSDT", 0x02, "Apple", "J514KBL", 0x00000001)
{
    Scope (\_SB)
    {
        Device (KBL0)
        {
            Name (_HID, "NTAS0051")
            Name (_UID, Zero)
            Name (_CCA, One)

            Name (_CRS, ResourceTemplate ()
            {
                // Window 0: /arm-io/pwm0 (FPWM0)
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x0000000289040000,
                    0x0000000289043FFF,
                    0x0000000000000000,
                    0x0000000000004000
                    )
                // Window 1: PMGR leaf FPWM0
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x00000003507001D8,
                    0x00000003507001DB,
                    0x0000000000000000,
                    0x0000000000000004
                    )
                // Window 2: PMGR parent SIO
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x00000003507001B8,
                    0x00000003507001BB,
                    0x0000000000000000,
                    0x0000000000000004
                    )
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

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
