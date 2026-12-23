// SPDX-License-Identifier: MIT
// Unified Apple N1 wireless bus (\_SB.N1PC, ACPI\AURA8130) for J804 (T8152 / M6).
// Installed only by the validated Aura N1 handoff gate in AcpiPlatformDxe
// (OEM Table ID "AURA813N" -> aura_n1_validate() with T8152 resources + N1CAPS TLBI).
DefinitionBlock ("N1.aml", "SSDT", 2, "AURORA", "AURA813N", 1)
{
    Scope (\_SB)
    {
        Device (N1PC)
        {
            Name (_HID, "AURA8130")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate ()
            {
                // 0: ECAM (buses 0..1)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x1CB0000000, 0x1CB01FFFFF, 0, 0x200000)
                // 1: Gen3 DART (dart-apcie0)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x388000000, 0x38801FFFF, 0, 0x20000)
                // 2: Port 0 control registers
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x388028000, 0x38802BFFF, 0, 0x4000)
                // 3: Port 0 PHY
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x38F010000, 0x38F010FFF, 0, 0x1000)
                // 4: PERST# GPIO (pinctrl_ap pin 3)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x31A00000C, 0x31A00000F, 0, 4)
                // 5: N1 control BAR window
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0xB80000000, 0xB805FFFFF, 0, 0x600000)
            })
        }
    }
}
