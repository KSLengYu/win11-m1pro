/* Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT */

DefinitionBlock ("ACPITABL.DAT", "SSDT", 2, "Apple ", "J316MCA ", 1)
{
    Scope (\_SB)
    {
        Device (MCA0)
        {
            Name (_HID, "NTAS0080")
            Name (_UID, Zero)
            Name (_CCA, One)

            Name (_CRS, ResourceTemplate ()
            {
                // 0: mca clusters (mca0..3)
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x000000039B600000,
                    0x000000039B60FFFF,
                    0x0000000000000000,
                    0x0000000000010000
                )
                // 1: mca-switch / DMA glue
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x000000039B500000,
                    0x000000039B51FFFF,
                    0x0000000000000000,
                    0x0000000000020000
                )
                // 2: admac-sio
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x000000039B400000,
                    0x000000039B433FFF,
                    0x0000000000000000,
                    0x0000000000034000
                )
                // 3: nco (1068000000 Hz)
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x000000028E03C000,
                    0x000000028E04FFFF,
                    0x0000000000000000,
                    0x0000000000014000
                )
                // 4: i2c1 (left 3x TAS2764 @ 0x38..0x3A)
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x000000039B044000,
                    0x000000039B047FFF,
                    0x0000000000000000,
                    0x0000000000004000
                )
                // 5: i2c3 (right 3x TAS2764 @ 0x3B..0x3D)
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x000000039B04C000,
                    0x000000039B04FFFF,
                    0x0000000000000000,
                    0x0000000000004000
                )
                // 6: mca-switch clock mux (6 words)
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x000000028E038098,
                    0x000000028E0380AF,
                    0x0000000000000000,
                    0x0000000000000018
                )
                // 7: i2c2 (CS42L84 jack codec @ 0x4B)
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x000000039B048000,
                    0x000000039B04BFFF,
                    0x0000000000000000,
                    0x0000000000004000
                )
                // 8: 2-bank T6000 dart-sio (0x4000 stride, ADMAC SID 2)
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x000000039B004000,
                    0x000000039B00BFFF,
                    0x0000000000000000,
                    0x0000000000008000
                )
            })

            Name (_DSD, Package ()
            {
                // daffd814-6eba-4d8c-8a91-bc9bbf4aa301
                Buffer (0x10)
                {
                    0x14, 0xD8, 0xFF, 0xDA, 0xBA, 0x6E, 0x8C, 0x4D,
                    0x8A, 0x91, 0xBC, 0x9B, 0xBF, 0x4A, 0xA3, 0x01
                },
                Package ()
                {
                    Package () { "ntasp,mca-soc", 0x6000 },
                    Package () { "ntasp,mca-cluster-count", 4 },
                    Package () { "ntasp,mca-speaker-cluster-left", 0 },
                    Package () { "ntasp,mca-speaker-cluster-right", 1 },
                    Package () { "ntasp,mca-jack-cluster", 2 },
                    Package () { "ntasp,nco-ref-hz", 1068000000 },
                    Package () { "ntasp,mca-slot-width", 32 },
                    Package () { "ntasp,mca-bclk-ratio-speakers", 256 },
                    Package () { "ntasp,mca-bclk-ratio-jack", 64 },
                    Package () { "ntasp,admac-irq-output-index", 1 },
                    Package () { "ntasp,speaker-amp-count", 6 },
                    Package () { "ntasp,speaker-sdz-gpio", 178 },
                    Package () { "ntasp,jack-reset-nub-gpio", 4 },
                    Package () { "ntasp,speaker-safe-dvc-floor", 40 },
                    Package () { "ntasp,speaker-resting-dvc", 200 },
                    Package () { "ntasp,speaker-amp-gain-ceiling", 15 },
                    Package () { "ntasp,preboot-handoff-required", 0 },
                    Package () { "ntasp,clk-mux-window-published", 1 },
                    Package () { "ntasp,clk-mux-register-count", 6 },
                    Package () { "ntasp,mca-interrupts-published", 0 },
                    Package () { "ntasp,mca-csrt-ali2-required", 0 },
                    Package () { "ntasp,mca-capture-windows-published", 1 },
                    Package () { "ntasp,mca-clusters-instantiated", 3 },
                    Package () { "ntasp,adt-speaker-cluster", 0 },
                    Package () { "ntasp,adt-loopback-cluster", 1 },
                    Package () { "ntasp,admac-channel-jack-capture", 11 },
                    Package () { "ntasp,admac-channel-speaker-play", 0 },
                    Package () { "ntasp,pmgr-window-offset", 0 },
                    Package () { "ntasp,mca-allow-render", 1 }
                }
            })

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
