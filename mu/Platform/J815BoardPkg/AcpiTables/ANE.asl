/** @file
  J815 (Mac17,4 / T8142 / M5) Apple Neural Engine (H17) ACPI device.

  Exposes the T8142 H17 Neural Engine MMIO aperture, PWGATE register block,
  three DART v2.4 translation instances, and exact non-overlapping PMGR
  power-state windows so AppleAne binds cleanly without colliding with KBL0
  (0x380700330) or ISP0 (0x3807002F8 / 0x380704000).

  Interrupts 751, 764 (engine) and 752 (ane_dart0..2 fault) are below the
  Windows 1020 GICv3 SPI arbiter ceiling and are identity-mapped in Aura's
  hv_aic_aliases_t8142[].

  Provenance:
    Linux origin/main arch/arm64/boot/dts/apple/t8142-peripherals.dtsi
    Live J813 ADT (/arm-io/ane, /arm-io/dart-ane, /arm-io/pmgr)

  SPDX-License-Identifier: MIT
**/

DefinitionBlock ("ANE.aml", "SSDT", 2, "AURORA", "J815ANE0", 0x00000001)
{
    Scope (\_SB)
    {
        Device (ANE0)
        {
            Name (_HID, "AURA8145")
            Name (_UID, Zero)
            Name (_CCA, One)

            Name (_CRS, ResourceTemplate ()
            {
                // 0: H17 Neural Engine register aperture (includes DART0..2 at
                //    +0x1800000/+0x1820000/+0x1840000, scratch +0x1880000, CE +0x18A4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000420000000, 0x0000000421FFFFFF, 0, 0x02000000)
                // 1: ANE PWGATE block (PMGR +0x27640)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000380727640, 0x0000000380727673, 0, 0x00000034)
                // 2: PMGR PS_ANE_SYS (exact 4-byte slot; avoids KBL0 @ +0x330)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000003807002E8, 0x00000003807002EB, 0, 0x00000004)
                // 3: PMGR ANE sub-domain block (+0xC000..+0xC0FF)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000038070C000, 0x000000038070C0FF, 0, 0x00000100)
                // AIC line 751: primary H17 ANE engine IRQ (identity-mapped in Aura)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                {
                    751
                }
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,ane-soc-id", 0x8142 },
                    Package () { "ntasp,ane-type", 0x210 },
                    Package () { "ntasp,ane-hwx-subtype", 9 },
                    Package () { "ntasp,ane-pmgr-base", 0x380700000 },
                    Package () { "ntasp,ane-secondary-gsiv", 764 },
                    Package () { "ntasp,ane-dart-fault-gsiv", 752 }
                }
            })

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
