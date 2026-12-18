/** @file
  J516c (Mac15,9 / T6031 / M3 Max) Apple Neural Engine (H15) ACPI device.

  Exposes the T6031 H15 Neural Engine MMIO aperture (including DART0..2 at
  +0x1800000/+0x1810000/+0x1820000 and DAPF at +0x1804000) and exact
  non-overlapping PMGR power-state windows so AppleAne binds cleanly without
  colliding with KBL0 (0x2922801f8/0x218) or ANS0 (0x292280118/0x550..0x570).

  Interrupts 983 (ane0 engine) and 984 (dart-ane0 fault) are below the
  Windows 1020 GICv3 SPI arbiter ceiling and are identity-mapped in Aura's
  hv_aic_aliases_t6031[].

  Provenance:
    Live J516c 27.2 (26B123) ADT (/arm-io/ane0, /arm-io/dart-ane0, /arm-io/pmgr)
    Linux arch/arm64/boot/dts/apple/t6031-die0.dtsi

  SPDX-License-Identifier: MIT
**/

DefinitionBlock ("ANE.aml", "SSDT", 2, "AURORA", "J516ANE0", 0x00000001)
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
                    0x00000003C8000000, 0x00000003C9FFFFFF, 0, 0x02000000)
                // 1: PMGR PS_ANE_SYS (+0x520, exact 4-byte slot)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000292280520, 0x0000000292280523, 0, 0x00000004)
                // 2: PMGR PS_ANE_MPM/CPU/TD/BASE (+0x5A0..+0x5C3)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000002922805A0, 0x00000002922805C3, 0, 0x00000024)
                // AIC line 983: H15 ANE engine IRQ (identity-mapped in Aura)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                {
                    983
                }
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,ane-soc-id", 0x6031 },
                    Package () { "ntasp,ane-type", 0xe0 },
                    Package () { "ntasp,ane-hwx-subtype", 6 },
                    Package () { "ntasp,ane-pmgr-base", 0x292280000 },
                    Package () { "ntasp,ane-dart-fault-gsiv", 984 }
                }
            })

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
