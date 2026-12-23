/** @file
  J514s MTP/DockChannel input transport ACPI device (NTAS0050).

  Addresses measured directly from live macOS 27.3 J514s ADT and t6030.dtsi:
    /arm-io/dockchannel-mtp  reg[1] 0x37AB14000  irq/status (0x1000)
                             reg[2] 0x37AB30000  remote FIFO-1 config (0x1000)
                             reg[3] 0x37AB34000  remote FIFO-1 data (0x1000)
                             interrupts = <939>  (< 1020, identity mapped)
    /arm-io/mtp              reg[0] 0x37A400000/+0x6C000  ASC wrap (mbox +0x8000)
    /arm-io/dart-mtp         reg[0] 0x37A808000/+0x4000, interrupts = <937>

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

DefinitionBlock ("MTP.aml", "SSDT", 0x02, "Apple", "J514MTP", 0x00000001)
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
                    0x000000037AB14000,
                    0x000000037AB14FFF,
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
                    0x000000037AB30000,
                    0x000000037AB30FFF,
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
                    0x000000037AB34000,
                    0x000000037AB34FFF,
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
                    939
                }
                //
                // GPIO connection 0 is afe-reset (SMC pin 25) and
                // connection 1 is stm-reset (SMC pin 26), matching live
                // J514s ADT function-afe-reset / function-stm-reset and
                // served by AppleSmcGpio on \_SB.SMCG.
                //
                GpioIo (Exclusive, PullNone, 0, 0, IoRestrictionOutputOnly,
                    "\\_SB.SMCG", 0, ResourceConsumer)
                { 25 }
                GpioIo (Exclusive, PullNone, 0, 0, IoRestrictionOutputOnly,
                    "\\_SB.SMCG", 0, ResourceConsumer)
                { 26 }
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,dockchannel-fifo-index", One },
                    Package () { "ntasp,dockchannel-fifo-size", 0x800 },
                    Package () { "ntasp,mtp-asc-base", 0x000000037A400000 },
                    Package () { "ntasp,mtp-asc-size", 0x4000 },
                    Package () { "ntasp,mtp-mailbox-base", 0x000000037A408000 },
                    Package () { "ntasp,mtp-mailbox-size", 0x4000 },
                    Package () { "ntasp,mtp-dart-base", 0x000000037A808000 },
                    Package () { "ntasp,mtp-dart-size", 0x4000 },
                    Package () { "ntasp,mtp-dart-stream-id", One },
                    Package () { "ntasp,mtp-dart-fault-gsiv", 937 },
                    Package () { "ntasp,mtp-afe-reset-gpio", 25 },
                    Package () { "ntasp,mtp-stm-reset-gpio", 26 },
                    Package () { "ntasp,mtp-firmware-name", "apple/tpmtfw-j514s.bin" },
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
