/** @file
  J804 (T8152 / Apple M6) SMC GPIO / Transport Hub SSDT (ACPI\NTAS0052).

  T8152 iop,ascwrap-v8 3-window layout, strictly polled (no IRQ):
    0: ASC control/wrapper  0x30C600000..0x30C673FFF (0x74000)
    1: SMC SRAM             0x30DE00000..0x30DF1FFFF (0x120000)
    2: Post-office mailbox  0x30C710000..0x30C713FFF (0x4000; driver adds +0x80)

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

DefinitionBlock ("SMCG.aml", "SSDT", 0x02, "AURORA", "J804SMCG", 0x00000001)
{
    Scope (\_SB)
    {
        Device (SMCG)
        {
            Name (_HID, "NTAS0052")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000030C600000, 0x000000030C673FFF, 0, 0x00074000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000030DE00000, 0x000000030DF1FFFF, 0, 0x00120000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000030C710000, 0x000000030C713FFF, 0, 0x00004000)
            })
        }
    }
}
