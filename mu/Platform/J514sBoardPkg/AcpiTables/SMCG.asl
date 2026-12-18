/** @file
  J514s SMC GPIO controller (NTAS0052).

  Addresses from live macOS 27.3 J514s ADT and t6030.dtsi:
    /arm-io/smc              0x36C400000/+0x6C000 (mailbox at +0x8000 -> 0x36C408000)
    /arm-io/smc/iop-smc-nub  SRAM 0x36DE00000/+0x100000

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

DefinitionBlock ("SMCG.aml", "SSDT", 2, "NTASI ", "SMCGPIO ", 0x00000001)
{
    Scope (\_SB)
    {
        Device (SMCG)
        {
            Name (_HID, "NTAS0052")
            Name (_UID, Zero)
            Name (_CCA, Zero)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()
            {
                // SMC ASC CPU block plus its mailbox at +0x8000.
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x000000036C400000,
                    0x000000036C40BFFF,
                    0x0000000000000000,
                    0x000000000000C000
                    )
                // SMC coprocessor SRAM.
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x000000036DE00000,
                    0x000000036DEFFFFF,
                    0x0000000000000000,
                    0x0000000000100000
                    )
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,smc-asc-base", 0x000000036C400000 },
                    Package () { "ntasp,smc-asc-size", 0x4000 },
                    Package () { "ntasp,smc-mailbox-base", 0x000000036C408000 },
                    Package () { "ntasp,smc-mailbox-size", 0x4000 },
                    Package () { "ntasp,smc-sram-base", 0x000000036DE00000 },
                    Package () { "ntasp,smc-sram-size", 0x100000 },
                    Package () { "ntasp,smc-rtkit-endpoint", 0x20 },
                    Package () { "ntasp,smc-gpio-key-format", "gp%02x" },
                    Package () { "ntasp,smc-gpio-cmd-output", 0x01000000 },
                    Package () { "ntasp,smc-gpio-pin-afe-reset", 25 },
                    Package () { "ntasp,smc-gpio-pin-stm-reset", 26 },
                    Package () { "ntasp,preboot-owner", "iBoot" }
                }
            })
        }
    }
}
