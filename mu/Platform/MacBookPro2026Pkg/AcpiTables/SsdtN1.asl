// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// J804 (MacBook Pro 14-inch, M6, T8152) gated Apple N1 wireless bus SSDT.
//
// Installed by J804N1AcpiDxe only when /chosen/aura,windows-n1-v1 validates
// (NW1H v1, chip 0x8152, board 0x22, exact 6 J804 resource apertures) and all
// guarded EL2 census readbacks (including N1CAPS bit 1 TLBI) pass.
//
DefinitionBlock ("", "SSDT", 2, "AURORA", "AURA804N", 1)
{
    Scope (\_SB)
    {
        Device (N1PC)
        {
            Name (_HID, "AURA8040")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x1CB0000000, 0x1CB01FFFFF, 0, 0x200000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x388000000, 0x38801FFFF, 0, 0x20000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x388028000, 0x38802BFFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x38F010000, 0x38F010FFF, 0, 0x1000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x31A00000C, 0x31A00000F, 0, 4)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0xB80000000, 0xB805FFFFF, 0, 0x600000)
            })
        }
    }
}
