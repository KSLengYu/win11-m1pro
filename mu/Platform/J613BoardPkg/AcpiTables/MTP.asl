/** @file
  J613 MTP/DockChannel input transport ACPI device (NTAS0050).

  Addresses measured directly from the live macOS 27.3 J613 ADT:
    /arm-io/dockchannel-mtp  reg[1] 0x2FAB14000  irq/status (0x1000)
                             reg[2] 0x2FAB30000  remote FIFO-1 config (0x1000)
                             reg[3] 0x2FAB34000  remote FIFO-1 data (0x1000)
                             interrupts = <824>  (< 1020, identity mapped)
    /arm-io/mtp              reg[0] 0x2FA400000/+0x6C000  ASC wrap (mbox +0x8000)
    /arm-io/dart-mtp         reg[0] 0x2FA808000/+0x4000, interrupts = <822>

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

DefinitionBlock ("MTP.aml", "SSDT", 0x02, "Apple", "J613MTP", 0x00000001)
{
    Scope (\_SB)
    {
        Device (MTP0)
        {
            Name (_HID, "NTAS0050")
            Name (_UID, Zero)
            Name (_CCA, One)

            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x00000002FAB14000,
                    0x00000002FAB14FFF,
                    0x0000000000000000,
                    0x0000000000001000
                    )
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x00000002FAB30000,
                    0x00000002FAB30FFF,
                    0x0000000000000000,
                    0x0000000000001000
                    )
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x00000002FAB34000,
                    0x00000002FAB34FFF,
                    0x0000000000000000,
                    0x0000000000001000
                    )
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x0000000001800000,
                    0x00000000018FFFFF,
                    0x00000100FE800000,
                    0x0000000000100000
                    )
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)
                {
                    824
                }
                //
                // afe-reset (SMC GPIO 8 = gP08 in the J613 ADT), served by
                // AppleSmcGpio on \_SB.SMCG. The MTP firmware asks for no GPIO
                // itself (power method 2, as on J815), so stm-reset has no
                // consumer and is not published here.
                //
                GpioIo (Exclusive, PullNone, 0, 0, IoRestrictionOutputOnly,
                    "\\_SB.SMCG", 0, ResourceConsumer)
                { 8 }
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,dockchannel-fifo-index", One },
                    Package () { "ntasp,dockchannel-fifo-size", 0x800 },
                    Package () { "ntasp,mtp-asc-base", 0x00000002FA400000 },
                    Package () { "ntasp,mtp-asc-size", 0x4000 },
                    Package () { "ntasp,mtp-mailbox-base", 0x00000002FA408000 },
                    Package () { "ntasp,mtp-mailbox-size", 0x4000 },
                    Package () { "ntasp,mtp-dart-base", 0x00000002FA808000 },
                    Package () { "ntasp,mtp-dart-size", 0x4000 },
                    Package () { "ntasp,mtp-dart-stream-id", One },
                    Package () { "ntasp,mtp-dart-fault-gsiv", 822 },
                    Package () { "ntasp,mtp-afe-reset-gpio", 8 },
                    Package () { "ntasp,mtp-firmware-name", "apple/tpmtfw-j613.bin" },
                    Package () { "ntasp,mtp-fw-staging-dva", 0x0000000001800000 },
                    Package () { "ntasp,mtp-fw-staging-phys", 0x0000010100000000 },
                    Package () { "ntasp,mtp-fw-staging-size", 0x100000 },
                    Package () { "ntasp,preboot-owner", "m1n1" },
                    Package () { "ntasp,preboot-handoff-required", One }
                }
            })

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
