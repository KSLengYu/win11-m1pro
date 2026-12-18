/** @file
  J804 (T8152 / Apple M6) unified MTP SCM-over-RTKit input transport ACPI device
  (\_SB.MTP0, ACPI\NTAS0050 -> AppleMtpHid.sys).

  OEM Table ID "J804MTP" matches AcpiPlatformDxe's AppleMtpTableAdmitted() gate
  (/chosen/aura,windows-mtp-disabled).

  5-window _CRS selects AppleMtpTransportScmRtkit in AppleMtpHidDriver.c:
    0: ASCWrap-v8 mailbox (/arm-io/mtp reg[2] + 0x10080 -> 0x314710080, 0x80)
    1: 2 MiB AP->IOP TX byte ring (MTP_AREA + 0x100000 -> 0x10020100000)
    2: 2 MiB IOP->AP RX byte ring (MTP_AREA + 0x300000 -> 0x10020300000)
    3: 1 MiB multitouch firmware staging window (DVA 0x10040700000 identity-backed
       in Stage-2 by Aura to phys 0x10020700000; last 4 KiB = telemetry page)
    4: 16 KiB IOP->AP wake ring (MTP_AREA + 0x500000 -> 0x10020500000)
    IRQ: published GSIV 994 -> physical AIC line 1500 (/arm-io/mtp interrupts[1])

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

DefinitionBlock ("MTP.aml", "SSDT", 0x02, "Apple", "J804MTP", 0x00000001)
{
    Scope (\_SB)
    {
        Device (MTP0)
        {
            Name (_HID, "NTAS0050")
            Name (_UID, Zero)
            Name (_CCA, One)

            Name (_CRS, ResourceTemplate ()
            {
                // 0: T8152 MTP ASCWrap-v8 mailbox (reg[2] 0x314700000 + 0x10080)
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000314710080, 0x00000003147100FF, 0, 0x00000080)
                // 1: 2 MiB SCM TX ring (AP -> IOP)
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000010020100000, 0x00000100202FFFFF, 0, 0x00200000)
                // 2: 2 MiB SCM RX ring (IOP -> AP)
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000010020300000, 0x00000100204FFFFF, 0, 0x00200000)
                // 3: 1 MiB multitouch firmware staging window (DVA == guest IPA)
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000010040700000, 0x00000100407FFFFF, 0, 0x00100000)
                // 4: 16 KiB SCM wake ring (IOP -> AP)
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000010020500000, 0x0000010020503FFF, 0, 0x00004000)
                // Published GSIV 994 -> physical AIC line 1500 (/arm-io/mtp RX)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)
                {
                    994
                }
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,mtp-transport", "scm-rtkit" },
                    Package () { "ntasp,mtp-asc-base", 0x0000000314600000 },
                    Package () { "ntasp,mtp-asc-size", 0x74000 },
                    Package () { "ntasp,mtp-mailbox-base", 0x0000000314710080 },
                    Package () { "ntasp,mtp-mailbox-size", 0x80 },
                    Package () { "ntasp,mtp-dart-base", 0x0000000318100000 },
                    Package () { "ntasp,mtp-dart-stream-id", 4 },
                    Package () { "ntasp,mtp-firmware-name", "apple/tpmtfw-j804.bin" },
                    Package () { "ntasp,mtp-fw-staging-dva", 0x0000010040700000 },
                    Package () { "ntasp,mtp-fw-staging-phys", 0x0000010020700000 },
                    Package () { "ntasp,mtp-fw-staging-size", 0x100000 },
                    Package () { "ntasp,preboot-owner", "aura" },
                    Package () { "ntasp,preboot-handoff-required", One }
                }
            })

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
