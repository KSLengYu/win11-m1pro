/** @file
  J516c (Mac15,9 / T6031 / M3 Max) FaceTime HD Camera (ISP15 + IMX558) ACPI device.

  Publishes nine exact non-overlapping MMIO windows (coprocessor, combined
  4 KiB mbox/gpio/mbox2 page, 3x T8110 DART instances, DAPF, and exact PMGR
  slices avoiding KBL0 at +0x1f8/+0x218) plus AIC line 566 (below the Windows
  1020 GICv3 SPI ceiling, identity-mapped in Aura's hv_aic_aliases_t6031[]).

  Provenance:
    Live J516c 27.2 (26B123) ADT (/arm-io/isp0, /arm-io/dart-isp0, /arm-io/pmgr)
    Linux arch/arm64/boot/dts/apple/t6031-die0.dtsi

  SPDX-License-Identifier: MIT
**/

DefinitionBlock ("ISP.aml", "SSDT", 2, "AURORA", "J516ISP0", 0x00000001)
{
    Scope (\_SB)
    {
        Device (ISP0)
        {
            Name (_HID, "AURA6037")
            Name (_CID, "NTAS0090")
            Name (_UID, Zero)
            Name (_CCA, One)

            Name (_CRS, ResourceTemplate ()
            {
                // 0: ISP15 coprocessor register aperture
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000038C000000, 0x000000038DFFFFFF, 0, 0x02000000)
                // 1: Combined 4 KiB page containing mbox (+0x000), gpio (+0x1d0), mbox2 (+0x458)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000038E4C4000, 0x000000038E4C4FFF, 0, 0x00001000)
                // 2: dart-isp0 DARTLLT
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000038E4A8000, 0x000000038E4ABFFF, 0, 0x00004000)
                // 3: dart-isp1 DARTBULK
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000038E4B4000, 0x000000038E4B7FFF, 0, 0x00004000)
                // 4: dart-isp2 DARTRT
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000038E4BC000, 0x000000038E4BFFFF, 0, 0x00004000)
                // 5: dart-isp0 DAPF (address filter)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000038E4AC000, 0x000000038E4AFFFF, 0, 0x00004000)
                // 6: PMGR PS_ISP_SYS (+0x208, disjoint from KBL0 at +0x1f8/+0x218)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000292280208, 0x000000029228020B, 0, 0x00000004)
                // 7: PMGR ISP15 sub-domains (+0x4008..+0x4053: cpu/fe/dprx/secure/be/clr)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000292284008, 0x0000000292284053, 0, 0x0000004C)
                // 8: PMGR PS_ISPSENS0 (+0x100)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000292280100, 0x0000000292280103, 0, 0x00000004)
                // AIC line 566: ISP15 IPC mailbox IRQ (identity-mapped in Aura)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                {
                    566
                }
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,isp-platform-id", 9 },
                    Package () { "ntasp,isp-sensor", "IMX558" },
                    Package () { "ntasp,isp-camera-config-index", 0 },
                    Package () { "ntasp,isp-dart-vm-size", 0xA0000000 },
                    Package () { "ntasp,isp-pmgr-base", 0x292280000 },
                    Package () { "ntasp,isp-dart-fault-gsiv", 571 }
                }
            })

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
