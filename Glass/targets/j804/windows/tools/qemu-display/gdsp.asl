/* SPDX-License-Identifier: MIT */
// QEMU-only display device for a WDDM display miniport under test. The injector patches the framebuffer from GOP:
// _CRS QWordMemory min/max/len placeholders (framebuffer, then the UMA pool the injector reserves) and
// GFBI { fb lo, fb hi, fb bytes, width, height, stride bytes, pool lo, pool hi, pool 4 KiB pages }.
DefinitionBlock ("", "SSDT", 2, "AURORA", "G18WDISP", 1)
{
    Scope (\_SB)
    {
        Device (GDSP)
        {
            Name (_HID, "AGHN0002")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed, WriteCombining, ReadWrite,
                    0, 0x1111111111111111, 0x2222222222222222, 0, 0x1111111111111112)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed, Cacheable, ReadWrite,
                    0, 0x5555555555555555, 0x7777777777777777, 0, 0x2222222222222223)
            })
            Name (GFBI, Package () { 0x47460001, 0x47460002, 0x47460003, 0x47460004, 0x47460005, 0x47460006,
                0x47460007, 0x47460008, 0x47460009 })
        }
    }
}
