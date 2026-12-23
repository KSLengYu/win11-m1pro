/*
 * Copyright (c) 2026 Aurora Silicon
 */

/** @file
  J516c SMC GPIO controller (NTAS0052).

  Addresses from live macOS 27.2 J516c ADT (arm-io +0x200000000):

    /arm-io/smc               reg[0] 0x2A4400000/+0x6C000  ASC wrap
                              mailbox at +0x8000 -> 0x2A4408000
                              interrupts = <916 915 918 917>
    /arm-io/smc/iop-smc-nub   region-base 0x2A5E00000 (11372855296)
                              region-size 0x100000    (1048576)

    /arm-io/dockchannel-mtp/mtp-transport/multi-touch
        function-afe-reset = 290:pKW4('gp19', 0x10000)  -> pin 25
    /arm-io/dockchannel-mtp/mtp-transport/stm
        function-stm-reset = 290:pKW4('gp1a', 0x10000)  -> pin 26

  No interrupt is published: the SMC mailbox transport is strictly polled.

  Copyright (c) Apple Silicon NT Drivers contributors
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
                    0x00000002A4400000,
                    0x00000002A440BFFF,
                    0x0000000000000000,
                    0x000000000000C000
                    )
                // SMC coprocessor SRAM (iop-smc-nub).
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x00000002A5E00000,
                    0x00000002A5EFFFFF,
                    0x0000000000000000,
                    0x0000000000100000
                    )
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,smc-asc-base", 0x00000002A4400000 },
                    Package () { "ntasp,smc-asc-size", 0x4000 },
                    Package () { "ntasp,smc-mailbox-base", 0x00000002A4408000 },
                    Package () { "ntasp,smc-mailbox-size", 0x4000 },
                    Package () { "ntasp,smc-sram-base", 0x00000002A5E00000 },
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
