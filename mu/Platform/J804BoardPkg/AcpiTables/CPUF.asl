// SPDX-License-Identifier: MIT
// J804 (T8152 / M6) manual DVFS owner SSDT (ACPI\AURA8142 -> AppleCpuFreqPep.sys).
// AcpiPlatformDxe requires /chosen/aura,windows-cpufreq-v1 == 1 and matching chip-id.
// Addresses from live T8152 ADT / t8152-j873g.dts: E-cluster 0x210E20000, P+M 0x211E20000.
DefinitionBlock ("CPUF.aml", "SSDT", 2, "AURORA", "J804CPUF", 1)
{
    Scope (\_SB)
    {
        Device (CFPM)
        {
            Name (_HID, "AURA8142")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x210E20000, 0x210E20FFF, 0, 0x1000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x211E20000, 0x211E20FFF, 0, 0x1000)
            })
        }
    }
}
