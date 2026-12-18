// SPDX-License-Identifier: MIT
// J804 / J873 (T8152 / Apple M6, G18G) render-only GPU ACPI device
// (_HID "AURA8152", SSDT "AURA815G").
//
// Admitted only when GPUF (AURA8151 unified display) is NOT selected and
// Aura injected /chosen/aura,windows-gpu-fw-v1 with validated iBoot carveouts.
DefinitionBlock ("GPU.aml", "SSDT", 2, "AURORA", "AURA815G", 1)
{
    Scope (\_SB)
    {
        Device (GPU0)
        {
            Name (_HID, "AURA8152")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate ()
            {
                // [0] SGX MMIO (16 MiB)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x580000000, 0x580FFFFFF, 0, 0x1000000)
                // [1] GFX ASCWrap v8 wrapper
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x582600000, 0x582673FFF, 0, 0x74000)
                // [2] GFX1 ASCWrap v8 wrapper
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x582E00000, 0x582E73FFF, 0, 0x74000)
                // [3..8] iBoot GPU carveout placeholders (patched by AuraJ804GpuDevice)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA815000000000000, 0xA815000000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA815001000000000, 0xA815001000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA815002000000000, 0xA815002000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA815003000000000, 0xA815003000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA815004000000000, 0xA815004000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA815005000000000, 0xA815005000003FFF, 0, 0x4000)
                // [9] GFX post-office mailbox #1
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x316020100, 0x31602017F, 0, 0x80)
                // [10] GFX1 post-office mailbox #2
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x316020200, 0x31602027F, 0, 0x80)
                // [11] PMGR2 PSD SGX service 3
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x303A10300, 0x303A103FF, 0, 0x100)
                // [12] PMGR2 PSD GFX service 81
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x303A15100, 0x303A151FF, 0, 0x100)
                // [13] PMGR2 PSD GFX1 service 82
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x303A15200, 0x303A152FF, 0, 0x100)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)
                {
                    260,
                    261
                }
            })
        }
    }
}
