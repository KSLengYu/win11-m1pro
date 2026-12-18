/** @file
  Differentiated System Description Table for J613 (MacBook Air 13-inch, M3).

  The PCIe root bridge and the USB-C xHCI hosts (MTP0 and SMCG have their own SSDTs). The rest
  are added as each is checked on the machine; the processor tree is the SoC family
  package's SSDT (Cpus.asl).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

DefinitionBlock ("DSDT.aml", "DSDT", 0x02, "Apple", "J613", 0x00000001) {
    Scope (\_SB) {
        //
        // AcpiPlatformDxe sets PCEN once Aura has powered apcie and handed its
        // DART over (PcdApplePcieHandoffAcpiPolicy). Until then PCI0 stays
        // absent: reading ECAM of an unpowered root complex ends the boot.
        //
        Name (PCEN, Zero)

        //
        // AcpiPlatformDxe sets AUSD for Aura's explicit no-USB policy, and sets
        // X0EN/X1EN from live guest ADT presence (the proxy port stays hidden).
        //
        Name (AUSD, Zero)
        Name (X0EN, Zero)
        Name (X1EN, Zero)

        Device (PCI0) {
            Name (_HID, EISAID ("PNP0A08"))
            Name (_CID, EISAID ("PNP0A03"))
            Name (_SEG, Zero)
            Name (_BBN, Zero)
            Name (_UID, "PCI0")
            Name (_CCA, One)

            Method (_CBA, 0, NotSerialized) {
                Return (FixedPcdGet64 (PcdPciExpressBaseAddress))
            }

            Name (_CRS, ResourceTemplate () {
                WordBusNumber (ResourceProducer, MinFixed, MaxFixed, PosDecode,
                    0,
                    FixedPcdGet32 (PcdPciBusMin),
                    FixedPcdGet32 (PcdPciBusMax),
                    0,
                    FixedPcdGet32 (PcdPciBusCount))

                //
                // 32-bit window, not prefetchable. Translation is what gets
                // added to a bus address to reach the CPU-physical one, which
                // is exactly the AddressTranslation field.
                //
                QWordMemory (ResourceProducer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    FixedPcdGet64 (PcdPciMmio32Base),
                    FixedPcdGet64 (PcdPciMmio32Limit),
                    FixedPcdGet64 (PcdPciMmio32Translation),
                    FixedPcdGet64 (PcdPciMmio32Size))

                //
                // 64-bit window, prefetchable, mapped 1:1.
                //
                QWordMemory (ResourceProducer, PosDecode, MinFixed, MaxFixed,
                    Prefetchable, ReadWrite, 0,
                    FixedPcdGet64 (PcdPciMmio64Base),
                    FixedPcdGet64 (PcdPciMmio64Limit),
                    FixedPcdGet64 (PcdPciMmio64Translation),
                    FixedPcdGet64 (PcdPciMmio64Size))
            })

            Method (_STA) {
                If (PCEN) {
                    Return (0x0F)
                }
                Return (Zero)
            }
        }

        //
        // XHC0 -- /arm-io/usb-drd0 (Type-C port 1, left-back).
        //   ADT reg[0] = 0x702280000, size = 0x11800
        //   ADT interrupts[0] = 972, below 1020, so published as is
        //
        Device (XHC0) {
            Name (_HID, "PNP0D15")
            Name (_UID, Zero)
            Name (_CCA, One)

            Name (_CRS, ResourceTemplate () {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000702280000, 0x00000007022917FF, 0, 0x0000000000011800)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 972 }
            })

            Method (_STA) {
                If (LOr (AUSD, LNot (X0EN))) {
                    Return (Zero)
                }
                Return (0x0F)
            }
        }

        //
        // XHC1 -- /arm-io/usb-drd1 (Type-C port 2, left-front).
        //   ADT reg[0] = 0xB02280000, size = 0x11800
        //   ADT interrupts[0] = 1030, published as GSIV 983 via the CSRT ALI2 tail & Aura
        //
        Device (XHC1) {
            Name (_HID, "PNP0D15")
            Name (_UID, One)
            Name (_CCA, One)

            Name (_CRS, ResourceTemplate () {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000B02280000, 0x0000000B022917FF, 0, 0x0000000000011800)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 983 }
            })

            Method (_STA) {
                If (LOr (AUSD, LNot (X1EN))) {
                    Return (Zero)
                }
                Return (0x0F)
            }
        }
    }
}
