// SPDX-License-Identifier: MIT
// J313 (MacBookAir10,1, T8103, Apple M1 G13G) unified GPU + Display ACPI device (AURA8101).
// Published only when built with PcdAppleJ313UnifiedDisplay=TRUE and Aura sets
// /chosen/aura,windows-unified-display-v1 = 1 (4-byte LE), exact T8103/J313
// identity (chip 0x8103, board 0x26), /arm-io/dcp, /arm-io/disp0, /arm-io/sgx,
// /arm-io/gfx-asc, and /arm-io/gfx-asc/iop-gfx-nub present, and all seven iBoot
// G13G 27.2 (26B131) GPU DRAM carveouts validate wholly outside UEFI System Memory.
//
// _CRS contract (16 QWordMemory descriptors + 2 Interrupts, Pure-UMA, exact
// positional parity with J516c AURA6031):
//   0  SGX MMIO (RGX + Fender, strictly below gfx-asc): 0x204000000 + 0x1000000
//   1  GFX-ASC MMIO (iop,ascwrap-v4 + agx_mbox +0x8000): 0x206400000 + 0x40000
//   2  gfx-handoff          (patched from /arm-io/sgx)
//   3  gpu-region (TTBAT)   (patched from /arm-io/sgx)
//   4  gfx-shared-region    (patched from /arm-io/sgx)
//   5  gfx-shared-l2-region (patched from /arm-io/sgx)
//   6  gfx-text (__TEXT)    (patched from /arm-io/gfx-asc segment-ranges[0], 0x50000)
//   7  gfx-data (__DATA)    (patched from /arm-io/sgx, 0x9C000)
//   8  gfx-data-shared-ro   (patched from /arm-io/sgx, 0x8000)
//   9  disp-0               0x230000000 + 0x3E8000
//  10  disp-1               0x231320000 + 0x4000
//  11  disp0 DART (T8020, scanout SID 0, piodma SID 4): 0x231304000 + 0x4000
//  12  DCP DART   (T8020, DCP SID 0):                   0x23130C000 + 0x4000
//  13  disp-2               0x231344000 + 0x4000
//  14  disp-3 (iop-vbar +0x50000, dcp ASC +0x400000, dcp_mbox +0x408000):
//                           0x231800000 + 0x800000
//  15  disp-4 (telemetry)   0x23B3D0000 + 0x4000
//  IRQ 578 -> AIC1 578 (agx_mbox recv-not-empty)
//  IRQ 430 -> AIC1 430 (dcp_mbox recv-not-empty)
//
// Shared PMGR/BW addresses (ps_gfx 0x23B7003F8, bw-scratch 0x23B738000,
// bw-doorbell 0x23BC3C000) are published in _DSD rather than _CRS so AURA8101
// never collides with KBBL (NTAS0051) in the 0x23B700000 PMGR page (Code 12)
// and preserves the exact 16-descriptor unified _CRS contract.
DefinitionBlock ("GPUF.aml", "SSDT", 2, "AURORA", "AURA810F", 1)
{
    Scope (\_SB)
    {
        Device (GPU0)
        {
            Name (_HID, "AURA8101")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate ()
            {
                // 0: SGX (RGX + Fender; strictly below gfx-asc)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x204000000, 0x204FFFFFF, 0, 0x1000000)
                // 1: GFX-ASC (ASCWrap v4 + agx_mbox at +0x8000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x206400000, 0x20643FFFF, 0, 0x40000)
                // 2..8: iBoot preloaded G13G 27.2 GPU DRAM carveouts (patched by AuraJ313GpuDevice.c)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA810000000000000, 0xA810000000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA810001000000000, 0xA810001000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA810002000000000, 0xA810002000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA810003000000000, 0xA810003000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA810004000000000, 0xA810004000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA810005000000000, 0xA810005000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA810006000000000, 0xA810006000003FFF, 0, 0x4000)
                // 9: disp-0
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x230000000, 0x2303E7FFF, 0, 0x3E8000)
                // 10: disp-1
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x231320000, 0x231323FFF, 0, 0x4000)
                // 11: disp0 DART (T8020; scanout SID 0, piodma SID 4)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x231304000, 0x231307FFF, 0, 0x4000)
                // 12: DCP DART (T8020; DCP SID 0)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x23130C000, 0x23130FFFF, 0, 0x4000)
                // 13: disp-2
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x231344000, 0x231347FFF, 0, 0x4000)
                // 14: disp-3 (iop-vbar +0x50000, dcp ASC +0x400000, dcp_mbox +0x408000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x231800000, 0x231FFFFFF, 0, 0x800000)
                // 15: disp-4 (telemetry / pmgr)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x23B3D0000, 0x23B3D3FFF, 0, 0x4000)
                // Native AIC1 recv-not-empty IRQs (identity in T8103 CSRT & hv_aic_aliases_t8103):
                //   578 -> AIC1 578 (agx_mbox recv-not-empty)
                //   430 -> AIC1 430 (dcp_mbox recv-not-empty)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)
                {
                    578,
                    430
                }
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,gpu-chip-id",               0x8103 },
                    Package () { "ntasp,gpu-generation",            13 },
                    Package () { "ntasp,gpu-variant",               "G13G" },
                    Package () { "ntasp,gpu-firmware-compat-major", 27 },
                    Package () { "ntasp,gpu-firmware-compat-minor", 2 },
                    Package () { "ntasp,gpu-max-frequency-khz",     1278000 },
                    Package () { "ntasp,gpu-mailbox-aic-line",      578 },
                    Package () { "ntasp,gpu-mailbox-gsiv",          578 },
                    Package () { "ntasp,gpu-pmgr-base",             0x000000023B700000 },
                    Package () { "ntasp,gpu-pmgr-ps-gfx-offset",    0x3F8 },
                    Package () { "ntasp,gpu-pmgr-ps-gfx-addr",      0x000000023B7003F8 },
                    Package () { "ntasp,dcp-mailbox-aic-line",      430 },
                    Package () { "ntasp,dcp-mailbox-gsiv",          430 },
                    Package () { "ntasp,dcp-dart-aic-line",         445 },
                    Package () { "ntasp,dcp-bw-scratch-addr",       0x000000023B738000 },
                    Package () { "ntasp,dcp-bw-doorbell-addr",      0x000000023BC3C000 },
                    Package () { "ntasp,panel-width",               2560 },
                    Package () { "ntasp,panel-height",              1600 },
                    Package () { "ntasp,panel-refresh-hz",          60 },
                    Package () { "ntasp,panel-width-mm",            286 },
                    Package () { "ntasp,panel-height-mm",           179 },
                    Package () { "ntasp,ram-budget-mb",             8192 },
                    Package () { "ntasp,preboot-handoff-present",   1 },
                    Package () { "ntasp,preboot-owner",             "iBoot" }
                }
            })
        }
    }
}
