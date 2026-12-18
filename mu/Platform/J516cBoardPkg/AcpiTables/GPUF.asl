// SPDX-License-Identifier: MIT
// J516c (Mac15,9, T6031, M3 Max) unified GPU + Display ACPI device (AURA6031).
// Published only when built with PcdAppleJ516cUnifiedDisplay=TRUE and Aura sets
// /chosen/aura,windows-unified-display-v1 = 1 (4-byte LE), exact T6031/J516c
// identity, /arm-io/dcp and /arm-io/disp0 present, and all seven iBoot GPU DRAM
// regions validate wholly outside UEFI System Memory.
//
// _CRS contract (16 QWordMemory descriptors + 2 Interrupts, Pure-UMA):
//   0  SGX MMIO (RGX + Fender + PMGR_GFX + GFXCAXI2AF): 0x408000000 + 0x2000000
//   1  GFX-ASC MMIO (iop,ascwrap-v6 + agx_mbox +0x8000): 0x40A400000 + 0x6C000
//   2  gfx-handoff          (patched from /arm-io/sgx)
//   3  gpu-region (TTBAT)   (patched from /arm-io/sgx)
//   4  gfx-shared-region    (patched from /arm-io/sgx)
//   5  gfx-shared-l2-region (patched from /arm-io/sgx)
//   6  gfx-text (__TEXT)    (patched from /arm-io/gfx-asc segment-ranges[0])
//   7  gfx-data (__DATA)    (patched from /arm-io/sgx)
//   8  gfx-data-shared-ro   (patched from /arm-io/sgx)
//   9  disp-0               0x384000000 + 0x690000
//  10  disp-1               0x385320000 + 0x4000
//  11  disp0 DART (SID 0/4) 0x385304000 + 0x4000
//  12  DCP DART   (SID 5)   0x38530C000 + 0x4000
//  13  disp-2               0x385344000 + 0x4000
//  14  disp-3 (vbar+ASC+mb) 0x386800000 + 0x800000
//  15  disp-4 (telemetry)   0x2903D0000 + 0x4000
//  IRQ 992 -> AIC3 1246 (agx_mbox recv-not-empty)
//  IRQ 993 -> AIC3 1032 (dcp_mbox recv-not-empty; IRQ-driven D594 completion)
DefinitionBlock ("GPUF.aml", "SSDT", 2, "AURORA", "AURA603F", 1)
{
    Scope (\_SB)
    {
        Device (GPU0)
        {
            Name (_HID, "AURA6031")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate ()
            {
                // 0: SGX (RGX, Fender, PMGR_GFX, GFXCAXI2AF; strictly below gfx-asc)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x408000000, 0x409FFFFFF, 0, 0x2000000)
                // 1: GFX-ASC (ASCWrap v6 + agx_mbox at +0x8000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x40A400000, 0x40A46BFFF, 0, 0x6C000)
                // 2..8: iBoot preloaded GPU DRAM carveouts (patched by AuraJ516cGpuDevice.c)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA603000000000000, 0xA603000000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA603001000000000, 0xA603001000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA603002000000000, 0xA603002000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA603003000000000, 0xA603003000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA603004000000000, 0xA603004000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA603005000000000, 0xA603005000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA603006000000000, 0xA603006000003FFF, 0, 0x4000)
                // 9: disp-0
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x384000000, 0x38468FFFF, 0, 0x690000)
                // 10: disp-1
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x385320000, 0x385323FFF, 0, 0x4000)
                // 11: disp0 DART (scanout SID 0, piodma SID 4)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x385304000, 0x385307FFF, 0, 0x4000)
                // 12: DCP DART (SID 5)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x38530C000, 0x38530FFFF, 0, 0x4000)
                // 13: disp-2
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x385344000, 0x385347FFF, 0, 0x4000)
                // 14: disp-3 (iop-vbar +0x50000, dcp ASC +0x400000, dcp_mbox +0x408000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x386800000, 0x386FFFFFF, 0, 0x800000)
                // 15: disp-4 (telemetry / pmgr)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x2903D0000, 0x2903D3FFF, 0, 0x4000)
                // Aliased recv-not-empty IRQs (Aura hv_aic_aliases_t6031 & T6031 CSRT):
                //   992 -> AIC3 1246 (agx_mbox recv-not-empty)
                //   993 -> AIC3 1032 (dcp_mbox recv-not-empty)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)
                {
                    992,
                    993
                }
            })
        }
    }
}
