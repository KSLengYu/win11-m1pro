// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// J804 (MacBook Pro 14-inch, M6, T8152) FaceTime HD Camera ISP SSDT
// (\_SB.ISP0, ACPI\AURA8190 / NTAS0090). Gated in AcpiPlatformDxe by J8MEDCAP bit 1.
//
DefinitionBlock ("ISP.aml", "SSDT", 2, "AURORA", "J804ISP0", 1)
{
    Scope (\_SB)
    {
        Device (ISP0)
        {
            Name (_HID, "AURA8190")
            Name (_CID, "NTAS0090")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)

            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000032C000000, 0x000000032C007FFF, 0, 0x00008000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000032D600000, 0x000000032D673FFF, 0, 0x00074000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000032D050000, 0x000000032D053FFF, 0, 0x00004000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000032E9A1000, 0x000000032E9A101F, 0, 0x00000020)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000F70010000, 0x0000000F7001007F, 0, 0x00000080)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000303A12200, 0x0000000303A125FF, 0, 0x00000400)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000032E940000, 0x000000032E94BFFF, 0, 0x0000C000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000032E960000, 0x000000032E96BFFF, 0, 0x0000C000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000032E980000, 0x000000032E98BFFF, 0, 0x0000C000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000032E950000, 0x000000032E953FFF, 0, 0x00004000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000036FB10000, 0x000000036FB17FFF, 0, 0x00008000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000035A000340, 0x000000035A000343, 0, 0x00000004)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000036E92C000, 0x000000036E92FFFF, 0, 0x00004000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000036E92A000, 0x000000036E92BFFF, 0, 0x00002000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000036D804000, 0x000000036D807FFF, 0, 0x00004000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadOnly, 0,
                    0x0000000F7000C000, 0x0000000F7000FFFF, 0, 0x00004000)
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,isp-platform-id", 0x78 },
                    Package () { "ntasp,isp-sensor", "IMX958" },
                    Package () { "ntasp,isp-camera-config-index", 7 },
                    Package () { "ntasp,isp-dart-vm-size", 0xDDC00000 }
                }
            })
        }
    }
}
