/*
 * Copyright (c) 2026 Aurora Silicon
 * SPDX-License-Identifier: MIT
 */

/** @file
  J516c (MacBook Pro 16" M3 Max / T6031) internal keyboard backlight (FPWM).

  Uses AppleKbdBacklight's chip-independent 3-resource exact-register contract
  (no interrupts, no PMGR page overlap):
    0: /arm-io/pwm0 (fpwm,s5l8920x)   0x391040000 + 0x4000 (24 MHz, 25 kHz)
    1: PMGR leaf ps_fpwm0 (gate 263)  0x292280218 + 0x4
    2: PMGR parent ps_sio (gate 259)  0x2922801F8 + 0x4

  Provenance: live J516c macOS 27.2 / 26B123 ADT (DeviceTree.j516cap.adt.txt).
**/

DefinitionBlock ("KBL.aml", "SSDT", 0x02, "Apple", "J516KBL", 0x00000001)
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
                    0x0000000391040000,
                    0x0000000391043FFF,
                    0x0000000000000000,
                    0x0000000000004000
                    )
                // Window 1: PMGR leaf ps_fpwm0 (id 263, psreg 13 +0x200, psidx 3)
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x0000000292280218,
                    0x000000029228021B,
                    0x0000000000000000,
                    0x0000000000000004
                    )
                // Window 2: PMGR parent ps_sio (id 259, psreg 12 +0x100, psidx 31)
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x00000002922801F8,
                    0x00000002922801FB,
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
