/** @file
  J514s (Mac15,6 / T6030 / M3 Pro) Apple Neural Engine (H15) ACPI device.

  Exposes the T6030 H15 Neural Engine MMIO aperture (including DART0..2 at
  +0x1800000/+0x1810000/+0x1820000 and DAPF at +0x1804000) and exact
  non-overlapping PMGR power-state windows so AppleAne binds cleanly without
  colliding with KBL0, MCA0, ISP0, or ATC/USB4.

  Interrupts 576 (ane engine) and 577 (dart-ane fault) are below the
  Windows 1020 GICv3 SPI arbiter ceiling and are identity-mapped in Aura's
  hv_aic_aliases_t6030[].

  Provenance:
    Live J514s macOS 27.2/27.3 ADT (/arm-io/ane, /arm-io/dart-ane, /arm-io/pmgr)
    Linux arch/arm64/boot/dts/apple/t6030.dtsi & t6030-pmgr.dtsi

  SPDX-License-Identifier: MIT
**/

DefinitionBlock ("ANE.aml", "SSDT", 2, "AURORA", "J514ANE0", 0x00000001)
{
    Scope (\_SB)
    {
        Device (ANE0)
        {
            Name (_HID, "AURA6035")
            Name (_UID, Zero)
            Name (_CCA, One)

            Name (_CRS, ResourceTemplate ()
            {
                // 0: H15 Neural Engine register aperture (includes DART0..2 at
                //    +0x1800000/+0x1810000/+0x1820000, DAPF +0x1804000, scratch +0x1840050)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000308000000, 0x0000000309FFFFFF, 0, 0x02000000)
                // 1: PMGR PS_ANE_SYS (+0x498, exact 4-byte slot)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000350700498, 0x000000035070049B, 0, 0x00000004)
                // 2: PMGR PS_ANE_MPM/CPU/TD/BASE (+0xC000..+0xC01B)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000035070C000, 0x000000035070C01B, 0, 0x0000001C)
                // AIC line 576: H15 ANE engine IRQ (identity-mapped in Aura)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                {
                    576
                }
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,ane-soc-id", 0x6030 },
                    Package () { "ntasp,ane-type", 0xc0 },
                    Package () { "ntasp,ane-hwx-subtype", 6 },
                    Package () { "ntasp,ane-pmgr-base", 0x350700000 },
                    Package () { "ntasp,ane-dart-fault-gsiv", 577 }
                }
            })

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
