/*
 * Copyright (c) 2026 Aurora Silicon
 */

/** @file
  J313 (MacBook Air M1 / T8103) SMC GPIO controller (NTAS0052).

  Addresses from t8103.dtsi and live J313 ADT (arm-io +0x200000000):

    /arm-io/smc               reg[0] 0x23E400000/+0xC000   ASC wrap + mailbox (+0x8000)
    /arm-io/smc/iop-smc-nub   region-base 0x23FE00000, size 0x100000

  No interrupt is published: the SMC mailbox transport is strictly polled.
  AppleSmcGpio (NTAS0052) owns the SMC ASC/SRAM windows exclusively and
  exposes GUID_DEVINTERFACE_APPLE_SMC to AppleSmcBattery (BAT0 / NTAS0053),
  AppleSmcButtons (PBTN / NTAS0054), AppleSmcSensors (SMCS / AURA8155), and
  AppleCpuFreqPep thermal polling.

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
                    0x000000023E400000,
                    0x000000023E40BFFF,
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
                    0x000000023FE00000,
                    0x000000023FEFFFFF,
                    0x0000000000000000,
                    0x0000000000100000
                    )
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,smc-asc-base", 0x000000023E400000 },
                    Package () { "ntasp,smc-asc-size", 0x4000 },
                    Package () { "ntasp,smc-mailbox-base", 0x000000023E408000 },
                    Package () { "ntasp,smc-mailbox-size", 0x4000 },
                    Package () { "ntasp,smc-sram-base", 0x000000023FE00000 },
                    Package () { "ntasp,smc-sram-size", 0x100000 },
                    Package () { "ntasp,smc-rtkit-endpoint", 0x20 },
                    Package () { "ntasp,smc-gpio-key-format", "gP%02x" },
                    Package () { "ntasp,smc-gpio-cmd-output", 0x01000000 },
                    Package () { "ntasp,preboot-owner", "iBoot" }
                }
            })
        }
    }
}
