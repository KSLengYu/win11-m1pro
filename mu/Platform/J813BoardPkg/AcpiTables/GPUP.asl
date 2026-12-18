// Unified candidate with the G17 local-memory pool: selected instead of
// GPUF.asl only in images built with PcdAppleJ813GpuLocalPool.
// First sixteen resources are GPUF.asl's, in its order and bytes; the
// seventeenth is the pool. The Mu E2E test (Tests/e2e/j813-gpu-pool.py)
// compares the first sixteen with GPUF.asl's after the region patch.
// SPDX-License-Identifier: MIT
// J813 unified GPU/panel resources plus the pool. Published only when an
// image built with PcdAppleJ813UnifiedDisplay and PcdAppleJ813GpuLocalPool
// sees the host's /chosen aura,windows-unified-display-v1 marker, exact J813
// identity, dcp/disp0 presence, all six non-OS-RAM GPU regions valid, and
// the pool MemoryPeim reserved (AURA_J813_GPU_POOL HOB) valid against the
// GCD and those regions. Otherwise withheld, and GPUF.asl is not used as a
// fallback. See AcpiPlatformDxe/FAILURE-MODES-J813-GPU-POOL.md.
//
// _CRS order is the driver's contract (integration/agx-wddm-g17-boot/README.md):
//   0 SGX, 1 GFX ASCWrap v6, 2 GFX1 ASCWrap v6,
//   3 gfx-handoff, 4 gpu-region (TTBAT), 5 gfx-shared-region (page tables),
//   6 gfx-shared-l2-region, 7 gfx-data, 8 gfx1-data,
//   9-15 the seven DCP windows, as in GPUF.asl,
//   16 the local-memory pool (segment 2): 1 GiB, write-combining,
//      firmware-reserved (EfiReservedMemoryType) out of guest RAM.
DefinitionBlock ("GPUP.aml", "SSDT", 2, "AURORA", "AURA817P", 1)
{
    Scope (\_SB)
    {
        Device (GPU0)
        {
            Name (_HID, "AURA8171")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x580000000, 0x580FFFFFF, 0, 0x1000000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x582600000, 0x582687FFF, 0, 0x88000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x582E00000, 0x582E87FFF, 0, 0x88000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA170000000000000, 0xA170000000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA170001000000000, 0xA170001000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA170002000000000, 0xA170002000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA170003000000000, 0xA170003000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA170004000000000, 0xA170004000003FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    Cacheable, ReadWrite, 0, 0xA170005000000000, 0xA170005000003FFF, 0, 0x4000)
                // disp-0
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x284000000, 0x284B1BFFF, 0, 0xB1C000)
                // disp-1
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x286240000, 0x28624FFFF, 0, 0x10000)
                // disp0 DART (scanout streams 0 and 16)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x286300000, 0x28630BFFF, 0, 0xC000)
                // DCP DART (stream 23)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x286340000, 0x28635FFFF, 0, 0x20000)
                // disp-2
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x2863AC000, 0x2863AFFFF, 0, 0x4000)
                // disp-3 (ASC, mailbox, iop-vbar)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x286800000, 0x286FFFFFF, 0, 0x800000)
                // disp-4 (pmgr bandwidth scratch and doorbell)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0, 0x382700000, 0x382813FFF, 0, 0x114000)
                // local-memory pool (patched at boot from the pool HOB)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    WriteCombining, ReadWrite, 0, 0xA170006000000000, 0xA170006000003FFF, 0, 0x4000)
                // G17G GPU ASCWrap v6 + DCP ASC v4 recv-not-empty IRQs
                // (aliased in Aura hv_aic_aliases_t8142:
                //  998 -> physical AIC 1126 gfx-mbox,
                //  999 -> physical AIC 1130 gfx1-mbox,
                //  779 -> physical AIC 779 dcp-mbox)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)
                {
                    998,
                    999,
                    779
                }
            })
        }
    }
}
