/** @file
  J813 (Mac17,3 / T8142 / M5) FaceTime HD camera ISP17a + Sony IMX958 ACPI device.

  Exposes the T8142 ISP coprocessor, mailbox (with doorbell block at +0x410),
  scratch GPIO words, capture watchdog, three DART v2.4 translation instances,
  DAPF address filter, and exact non-overlapping PMGR power-state windows so
  AppleIsp binds cleanly without colliding with KBL0 (0x380700330) or ANE0.

  Coprocessor window stops at +0x1801000 — short of the secure route table at
  +0x1804000 whose reads latch a sticky SError on T8142.

  Interrupt 425 (IPC mailbox) is below the Windows 1020 GICv3 SPI arbiter
  ceiling and is identity-mapped in Aura's hv_aic_aliases_t8142[].

  Provenance:
    Linux origin/main arch/arm64/boot/dts/apple/t8142-j813-isp.dtsi
    Live J813 ADT (/arm-io/isp, /arm-io/dart-isp, /arm-io/pmgr)

  SPDX-License-Identifier: MIT
**/

DefinitionBlock ("ISP.aml", "SSDT", 2, "AURORA", "J813ISP0", 0x00000001)
{
    Scope (\_SB)
    {
        Device (ISP0)
        {
            Name (_HID, "AURA8190")
            Name (_CID, "NTAS0090")
            Name (_UID, Zero)
            Name (_CCA, One)

            Name (_CRS, ResourceTemplate ()
            {
                // 0: ISP17a coprocessor (stops short of +0x1804000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000004A0000000, 0x00000004A1800FFF, 0, 0x01801000)
                // 1: ISP mailbox (includes mbox2 doorbell block at +0x410)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000004A2920000, 0x00000004A2920FFF, 0, 0x00001000)
                // 2: ISP scratch GPIO words
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000004A2921000, 0x00000004A29210FF, 0, 0x00000100)
                // 3: Capture watchdog (EIC mmio-wd-isp)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000004E3B10000, 0x00000004E3B17FFF, 0, 0x00008000)
                // 4: dart-isp0 (DART v2.4)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000004A28C0000, 0x00000004A28CBFFF, 0, 0x0000C000)
                // 5: dart-isp1 (DART v2.4)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000004A28E0000, 0x00000004A28EBFFF, 0, 0x0000C000)
                // 6: dart-isp2 (DART v2.4)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000004A2900000, 0x00000004A290BFFF, 0, 0x0000C000)
                // 7: dart-isp0 DAPF address filter
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000004A28D0000, 0x00000004A28D3FFF, 0, 0x00004000)
                // 8: PMGR PS_ISP_SYS (exact 4-byte slot; avoids KBL0 @ +0x330)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000003807002F8, 0x00000003807002FB, 0, 0x00000004)
                // 9: PMGR ISP17a sub-domain block (+0x4000..+0x4063)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000380704000, 0x0000000380704063, 0, 0x00000064)
                // AIC line 425: ISP17a IPC mailbox (identity-mapped in Aura)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                {
                    425
                }
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,isp-platform-id", 0x71 },
                    Package () { "ntasp,isp-sensor", "IMX958" },
                    Package () { "ntasp,isp-camera-config-index", 8 },
                    Package () { "ntasp,isp-dart-vm-size", 0xE0000000 },
                    Package () { "ntasp,isp-pmgr-base", 0x380700000 },
                    Package () { "ntasp,isp-dart-fault-gsiv", 443 }
                }
            })

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
