/*
 * Copyright (c) 2026 Aurora Silicon
 * SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
 */

/** @file
  J313 (MacBook Air M1 / T8103) MCA I2S/TDM audio subsystem (NTAS0080).

  Addresses from t8103.dtsi and live J313 ADT (arm-io +0x200000000):
    0: MCA clusters  0x238400000 + 0x18000 (6 clusters)
    1: MCA switch    0x238300000 + 0x30000
    2: ADMAC         0x238200000 + 0x34000
    3: NCO           0x23B044000 + 0x14000
    4: PMGR_EAST     0x23B701000 + 0x1000  (non-overlapping with KBBL 0x23B7001C8..1E3;
                                            AppleMcaAudio maps 0x23B700000 directly on T8103)
    5: I2C1          0x235014000 + 0x4000  (Left TAS5770L @ 0x31)
    6: I2C3          0x23501C000 + 0x4000  (Right TAS5770L @ 0x34)
    7: GPIO_AP       0x23C104000 + 0x1000  (non-overlapping with SPI3 0x23C100000..3FFF;
                                            AppleMcaAudio maps 0x23C100000 directly on T8103)
    8: CLK_MUX       0x23B0400D4 + 0x18    (/arm-io/mca-switch reg[2])
    9: I2C2          0x235018000 + 0x4000
   10: GPIO_NUB      0x238500000 + 0x4000  (/arm-io/mca-switch reg[3], non-overlapping with SPI3)
   11: SIO_DART      0x235004000 + 0x4000  (dart,t8020, SID 2 = ADMAC)

  No interrupt is published: AppleMcaAudio operates strictly polled.
**/

DefinitionBlock ("MCA0.aml", "SSDT", 0x02, "NTASI ", "J313MCA0", 0x00000001)
{
    Scope (\_SB)
    {
        Device (MCA0)
        {
            Name (_HID, "NTAS0080")
            Name (_UID, Zero)
            Name (_CCA, One)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()
            {
                // 0: MCA cluster registers (6 clusters on T8103)
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x0000000238400000,
                    0x0000000238417FFF,
                    0x0000000000000000,
                    0x0000000000018000
                    )
                // 1: MCA switch / DMA glue
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x0000000238300000,
                    0x000000023832FFFF,
                    0x0000000000000000,
                    0x0000000000030000
                    )
                // 2: ADMAC
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x0000000238200000,
                    0x0000000238233FFF,
                    0x0000000000000000,
                    0x0000000000034000
                    )
                // 3: NCO
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x000000023B044000,
                    0x000000023B057FFF,
                    0x0000000000000000,
                    0x0000000000014000
                    )
                // 4: PMGR_EAST placeholder page (avoids KBBL overlap at 0x23B7001C8..1E3)
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x000000023B701000,
                    0x000000023B701FFF,
                    0x0000000000000000,
                    0x0000000000001000
                    )
                // 5: I2C1 (Left TAS5770L @ 0x31)
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x0000000235014000,
                    0x0000000235017FFF,
                    0x0000000000000000,
                    0x0000000000004000
                    )
                // 6: I2C3 (Right TAS5770L @ 0x34)
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x000000023501C000,
                    0x000000023501FFFF,
                    0x0000000000000000,
                    0x0000000000004000
                    )
                // 7: GPIO_AP placeholder page (avoids SPI3 overlap at 0x23C100000..3FFF)
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x000000023C104000,
                    0x000000023C104FFF,
                    0x0000000000000000,
                    0x0000000000001000
                    )
                // 8: /arm-io/mca-switch clock-mux window (reg[2])
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x000000023B0400D4,
                    0x000000023B0400EB,
                    0x0000000000000000,
                    0x0000000000000018
                    )
                // 9: I2C2
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x0000000235018000,
                    0x000000023501BFFF,
                    0x0000000000000000,
                    0x0000000000004000
                    )
                // 10: /arm-io/mca-switch reg[3] placeholder (avoids SPI3 overlap at 0x23D1F0000..3FFF)
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x0000000238500000,
                    0x0000000238503FFF,
                    0x0000000000000000,
                    0x0000000000004000
                    )
                // 11: SIO_DART (dart,t8020, SID 2 = ADMAC)
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x0000000235004000,
                    0x0000000235007FFF,
                    0x0000000000000000,
                    0x0000000000004000
                    )
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,mca-allow-render", 1 },
                    Package () { "ntasp,mca-soc", 0x8103 }
                }
            })
        }
    }
}
