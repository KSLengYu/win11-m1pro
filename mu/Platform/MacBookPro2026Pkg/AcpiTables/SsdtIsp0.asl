// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// J804 (MacBook Pro 14-inch, M6, T8152) gated FaceTime HD Camera ISP SSDT
// (\_SB.ISP0, ACPI\AURA8190 / NTAS0090).
//
// Installed by J804MediaAcpiDxe only when Aura's EL2 J8MEDCAP HVC confirms
// ISP Stage-2 pass-through, __DATA RW mapping, shared hooks, and Gen3 DART
// TLBI HVC are armed. Strictly polled (no Interrupt resource).
//
DefinitionBlock ("", "SSDT", 2, "AURORA", "J804ISP0", 1)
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
                // 0: ISP base (0x32C000000 + 0x8000) -- unique T8152 detector
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000032C000000, 0x000000032C007FFF, 0, 0x00008000)
                // 1: ISP ASC wrapper (0x32D600000 + 0x74000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000032D600000, 0x000000032D673FFF, 0, 0x00074000)
                // 2: ISP iop-vbar (0x32D050000 + 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000032D050000, 0x000000032D053FFF, 0, 0x00004000)
                // 3: ISP handshake words (0x32E9A1000 + 0x20, hooked page)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000032E9A1000, 0x000000032E9A101F, 0, 0x00000020)
                // 4: ISP post-office mailbox #14 alias (0xF70010000 + 0x80 -> phys 0x316020E00, avoids GPU0 post-office overlap)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000F70010000, 0x0000000F7001007F, 0, 0x00000080)
                // 5: PMGR2 PSD services 34..37 (0x303A12200 + 0x400, hooked page)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000303A12200, 0x0000000303A125FF, 0, 0x00000400)
                // 6: dart-isp0 (Gen3 LLT)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000032E940000, 0x000000032E94BFFF, 0, 0x0000C000)
                // 7: dart-isp1 (Gen3 BLK)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000032E960000, 0x000000032E96BFFF, 0, 0x0000C000)
                // 8: dart-isp2 (Gen3 RT)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000032E980000, 0x000000032E98BFFF, 0, 0x0000C000)
                // 9: dart-isp0 DAPF (dapf-instance-0)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000032E950000, 0x000000032E953FFF, 0, 0x00004000)
                // 10: Capture watchdog (eic mmio-wd-isp)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000036FB10000, 0x000000036FB17FFF, 0, 0x00008000)
                // 11: Secure CIL privacy LED GPIO (pin 208, hooked page)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000035A000340, 0x000000035A000343, 0, 0x00000004)
                // 12: Native RT PIODMA
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000036E92C000, 0x000000036E92FFFF, 0, 0x00004000)
                // 13: Native BULK PIODMA (0x36E92A000 + 0x2000; non-overlapping with RT PIODMA @ 0x36E92C000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000036E92A000, 0x000000036E92BFFF, 0, 0x00002000)
                // 14: Native DescriptorFetch (BULK +0x400, RT +0x420)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000036D804000, 0x000000036D807FFF, 0, 0x00004000)
                // 15: RO ISP Handoff page (struct j804_isp_handoff)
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
