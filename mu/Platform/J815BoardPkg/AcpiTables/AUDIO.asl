/** @file
  J815 (T8142 / 15-inch M5 MacBook Air) AOP Audio device for AppleAopAudio.

  Same 13 windows as J813: J804's twelve windows on T8142 addresses (Linux
  t8142.dtsi and t8142-j815.dts) plus the NUB GPIO window for the CS42L84
  headphone codec reset pin. Windows 10 and 11 are Aura's read-only handoff
  page and 16 MiB dart-aop DMA arena (hv_audio_j813.c, WINDOWS_AUDIO=1).

  Build this table in only with that Aura (NTASI_J813_AUDIO=TRUE); SENS.asl
  then drops its own AOP resources so AppleAopSensors binds to the broker.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifdef NTASI_J813_AUDIO
DefinitionBlock ("AUDIO.aml", "SSDT", 0x02, "Apple", "J815AUD0", 0x00000001)
{
    Scope (\_SB)
    {
        Device (AUD0)
        {
            Name (_HID, "AURA8157")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)

            Name (_CRS, ResourceTemplate ()
            {
                // 0: AOP ASC (CPU_CONTROL) -- the T8142 detector
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000390600000, 0x0000000390603FFF, 0, 0x00004000)
                // 1: AOP RTKit mailbox, ASC v4 (ASC + 0x8000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000390608000, 0x000000039060BFFF, 0, 0x00004000)
                // 2: AOP Setup Port Mailbox (aop-exclave-mailbox, SID 1)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000003D067C000, 0x00000003D067FFFF, 0, 0x00004000)
                // 3: admac-leap-s through its RX0 proxy (microphones, leap-s RX0)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000003D3200000, 0x00000003D3233FFF, 0, 0x00034000)
                // 4: admac-base-ns (speakers TX0 + sense RX0, jack TX2/RX2)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000393800000, 0x0000000393833FFF, 0, 0x00034000)
                // 5: AOP PMGR (AUDIO_BASE_NS_A RO, LEAP_MCA, MCA0..5, LEAP_S_A, LEAP_RX0)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000388284000, 0x00000003882841FF, 0, 0x00000200)
                // 6: I2C1 (CS42L84 @ 0x4b)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000003A5014000, 0x00000003A5017FFF, 0, 0x00004000)
                // 7: I2C3 (6x SN012776 @ 0x38, 0x3b, 0x39, 0x3c, 0x3a, 0x3d)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000003A501C000, 0x00000003A501FFFF, 0, 0x00004000)
                // 8: PMGR ps_i2c1 (+0x350) and ps_i2c3 (+0x360)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000380700350, 0x0000000380700363, 0, 0x00000014)
                // 9: pinctrl_ap pins 100 (jack IRQ), 150 (amp IRQ), 151 (amp shutdown)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000039A000190, 0x000000039A00025F, 0, 0x000000D0)
                // 10: RO audio handoff page (struct j804_audio_handoff + T8142 extension)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadOnly, 0,
                    0x0000000F70008000, 0x0000000F7000BFFF, 0, 0x00004000)
                // 11: 16 MiB audio DMA arena (dart-aop SIDs 0/8/11 @ 0x110_0000_0000, SID 1 @ 0x200_0000_0000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000F80000000, 0x0000000F80FFFFFF, 0, 0x01000000)
                // 12: pinctrl_nub pin 18 (CS42L84 reset)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000003881F0048, 0x00000003881F004B, 0, 0x00000004)
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,soc", "t8142" },
                    Package () { "ntasp,board", "j815" }
                }
            })
        }
    }
}
#else
DefinitionBlock ("AUDIO.aml", "SSDT", 0x02, "Apple", "J815AUD0", 0x00000001)
{
}
#endif
