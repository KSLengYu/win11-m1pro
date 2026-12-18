// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// J804 (MacBook Pro 14-inch, M6, T8152) gated Borealis Audio SSDT (\_SB.AOPA,
// ACPI\NTAS0081): internal PDM microphones (hpai), 3.5mm headphone jack
// (cout/cin + CS42L84), and protected internal speakers (spkr + 6x SN012776).
//
// Installed by J804MediaAcpiDxe only when Aura's EL2 J8MEDCAP HVC confirms
// audio Stage-2 pass-through, shared hooks, and dart-sbr SID 0/1/39/42
// translation are armed. Strictly polled (no Interrupt resource).
//
DefinitionBlock ("", "SSDT", 2, "AURORA", "J804AUD0", 1)
{
    Scope (\_SB)
    {
        Device (AOPA)
        {
            Name (_HID, "NTAS0081")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)

            Name (_CRS, ResourceTemplate ()
            {
                // 0: AOP ASC wrapper (0x310600000 + 0x4000) -- unique T8152 detector
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000310600000, 0x0000000310603FFF, 0, 0x00004000)
                // 1: AOP ordinary mailbox (0x310740080 + 0x80)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000310740080, 0x00000003107400FF, 0, 0x00000080)
                // 2: AOP setup mailbox (0x350750180 + 0x80)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000350750180, 0x00000003507501FF, 0, 0x00000080)
                // 3: admac_leap_s (hpai mic RX2 @ +0x88000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000353100000, 0x00000003531A3FFF, 0, 0x000A4000)
                // 4: admac_base_ns (spkr TX1, sense RX1, cout TX5, cin RX5)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000313900000, 0x00000003139B3FFF, 0, 0x000B4000)
                // 5: PMGR G1 hooked page (+0x3C0 RO, +0x4E0 RW, +0x560 RW)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000308284000, 0x0000000308287FFF, 0, 0x00004000)
                // 6: I2C1 (CS42L84 @ 0x4b)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000331014000, 0x0000000331017FFF, 0, 0x00004000)
                // 7: I2C3 (6x SN012776 @ 0x38..0x3d)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000033101C000, 0x000000033101FFFF, 0, 0x00004000)
                // 8: PMGR G0 hooked sub-window (+0xCC0 ps_i2c1, +0xD00 ps_i2c3; avoids KBL0 @ +0xC40)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000300700CC0, 0x0000000300700D03, 0, 0x00000044)
                // 9: pinctrl_ap hooked sub-window (audio pins 166..204 @ +0x298..+0x330; avoids N1PC @ +0x00C)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000031A000200, 0x000000031A0003FF, 0, 0x00000200)
                // 10: RO Audio Handoff page (struct j804_audio_handoff)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadOnly, 0,
                    0x0000000F70008000, 0x0000000F7000BFFF, 0, 0x00004000)
                // 11: 16 MiB Audio DMA Arena (mapped in dart-sbr SIDs 0/1/39/42)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000F80000000, 0x0000000F80FFFFFF, 0, 0x01000000)
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,soc", "t8152" },
                    Package () { "ntasp,board", "j804" }
                }
            })
        }

        // Resource-less AOP Sensors consumer node: AppleAopSensors.sys connects
        // over AppleAopAudio's GUID_DEVINTERFACE_APPLE_AOP_AUDIO broker surface
        // without contending for AOP MMIO or dart-sbr ownership.
        Device (AOPS)
        {
            Name (_HID, "AURA8156")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)

            Name (_CRS, ResourceTemplate ()
            {
            })
        }
    }
}
