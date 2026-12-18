/** @file
  J514s (Mac15,6 / T6030 / M3 Pro) FaceTime HD Camera (ISP15 + IMX558) ACPI device.

  Publishes nine exact non-overlapping MMIO windows (coprocessor, combined
  4 KiB mbox/gpio/mbox2 page, 3x T8110 DART instances, DAPF, and exact PMGR
  slices disjoint from KBL0 and MCA0) plus AIC line 359 (below the Windows
  1020 GICv3 SPI ceiling, identity-mapped in Aura's hv_aic_aliases_t6030[]).

  Provenance:
    Live J514s macOS 27.2/27.3 ADT (/arm-io/isp, /arm-io/dart-isp, /arm-io/pmgr)
    Linux arch/arm64/boot/dts/apple/t6030.dtsi & t6030-pmgr.dtsi

  SPDX-License-Identifier: MIT
**/

DefinitionBlock ("ISP.aml", "SSDT", 2, "AURORA", "J514ISP0", 0x00000001)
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
                    0x00000002C8000000, 0x00000002C9FFFFFF, 0, 0x02000000)
                // 1: Combined 4 KiB page containing mbox (+0x000), gpio (+0x1d0), mbox2 (+0x458)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000002CA4C4000, 0x00000002CA4C4FFF, 0, 0x00001000)
                // 2: dart-isp0 DARTLLT
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000002CA4A8000, 0x00000002CA4ABFFF, 0, 0x00004000)
                // 3: dart-isp1 DARTBULK
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000002CA4B4000, 0x00000002CA4B7FFF, 0, 0x00004000)
                // 4: dart-isp2 DARTRT
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000002CA4BC000, 0x00000002CA4BFFFF, 0, 0x00004000)
                // 5: dart-isp DAPF (address filter)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000002CA4AC000, 0x00000002CA4AFFFF, 0, 0x00004000)
                // 6: PMGR PS_ISP_SYS (+0x3c8, disjoint from MCA0 [0x1f8..0x39f])
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000003507003C8, 0x00000003507003CB, 0, 0x00000004)
                // 7: PMGR ISP15 sub-domains (+0x4000..+0x402B: cpu/fe/dprx/secure/be/clr)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000350704000, 0x000000035070402B, 0, 0x0000002C)
                // 8: PMGR PS_ISPSENS0 (+0x180)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000350700180, 0x0000000350700183, 0, 0x00000004)
                // AIC line 359: ISP15 IPC mailbox IRQ (identity-mapped in Aura)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                {
                    359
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
                    Package () { "ntasp,isp-pmgr-base", 0x350700000 },
                    Package () { "ntasp,isp-dart-fault-gsiv", 364 }
                }
            })

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
