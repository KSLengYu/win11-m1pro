// SPDX-License-Identifier: MIT
// J804 (MacBook Pro 14-inch, T8152 / Apple M6, G18G) unified GPU + panel
// ACPI device (_HID "AURA8151", SSDT "AURA815F").
//
// Published only when PcdAppleJ804UnifiedDisplay is TRUE, Aura injected
// /chosen/aura,windows-unified-display-v1 = 1, chip-id == 0x8152, dcp/disp0
// and sgx/gfx-asc/gfx1-asc exist, and all six iBoot GPU DRAM carveouts
// validate wholly outside UEFI System Memory.
//
// _CRS order is the AppleAgxWddm unified contract (agxw_j804_unified_resources):
//   [0..2]   SGX (0x580000000+0x1000000), GFX-ASC (0x582600000+0x74000),
//            GFX1-ASC (0x582E00000+0x74000)
//   [3..8]   Cacheable iBoot GPU carveouts (patched from /arm-io/sgx):
//            gfx-handoff, gpu-region, gfx-shared-region, gfx-shared-l2-region,
//            gfx-data, gfx1-data
//   [9..15]  J804 internal display windows (disp-0, disp-1, dart-disp0,
//            dart-dcp, disp-2, disp-3, disp-4)
//   [16..21] Disjoint subpage post-office mailboxes & PMGR2 PSD blocks:
//            mbox_gfx (0x316020100+0x80), mbox_gfx1 (0x316020200+0x80),
//            psd_sgx (0x303A10300+0x100), psd_gfx (0x303A15100+0x100),
//            psd_gfx1 (0x303A15200+0x100), mbox_dcp (0x316020500+0x80)
//   IRQs     260 (gfx-mbox), 261 (gfx1-mbox), 264 (dcp-mbox)
DefinitionBlock ("GPUF.aml", "SSDT", 2, "AURORA", "AURA815F", 1)
{
    Scope (\_SB)
    {
        Device (GPU0)
        {
            Name (_HID, "AURA8151")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate ()
            {
                // [0] SGX MMIO (16 MiB, disjoint from GFX/GFX1 wrappers)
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
                // [9] disp-0
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x284000000, 0x284D13FFF, 0, 0xD14000)
                // [10] disp-1
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x286240000, 0x28624FFFF, 0, 0x10000)
                // [11] dart-disp0 (Gen3 DART, scanout SID 0, PIODMA SID 16)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x286300000, 0x28630BFFF, 0, 0xC000)
                // [12] dart-dcp (Gen3 DART, DCP SID 23)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x286340000, 0x28635FFFF, 0, 0x20000)
                // [13] disp-2
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x2863AC000, 0x2863AFFFF, 0, 0x4000)
                // [14] disp-3 (DCP ASC at +0x600000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x286800000, 0x286FF3FFF, 0, 0x7F4000)
                // [15] disp-4
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x302800000, 0x3029D3FFF, 0, 0x1D4000)
                // [16] GFX post-office mailbox #1 (disjoint 0x80 subpage)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x316020100, 0x31602017F, 0, 0x80)
                // [17] GFX1 post-office mailbox #2 (disjoint 0x80 subpage)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x316020200, 0x31602027F, 0, 0x80)
                // [18] PMGR2 PSD SGX service 3 (disjoint 0x100 subpage)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x303A10300, 0x303A103FF, 0, 0x100)
                // [19] PMGR2 PSD GFX service 81 (disjoint 0x100 subpage)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x303A15100, 0x303A151FF, 0, 0x100)
                // [20] PMGR2 PSD GFX1 service 82 (disjoint 0x100 subpage)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x303A15200, 0x303A152FF, 0, 0x100)
                // [21] DCP post-office mailbox #5 (disjoint 0x80 subpage)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x316020500, 0x31602057F, 0, 0x80)
                // ASCWrap v8 recv-not-empty IRQs (identity-aliased in Aura):
                //   260 = gfx-mbox, 261 = gfx1-mbox, 264 = dcp-mbox
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)
                {
                    260,
                    261,
                    264
                }
            })
        }
    }
}
