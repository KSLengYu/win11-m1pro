/** @file
  Differentiated System Description Table for the MacBook Pro (16-inch,
  M1 Pro, 2021), J316s.

  PCI0 comes from PCDs the T600X family package sets from Asahi's device tree.
  SPI3 comes from this Mac's live ADT and Asahi's t600x device tree:

    SPI3 controller   0x39b10c000, length 0x4000
    AP GPIO           0x39b028000, length 0x4000
    NUB GPIO          0x2921f0000, length 0x4000
    keyboard ready    NUB GPIO 6, IRQ group 0 -> AIC 623 (published as GSIV 623)
    SPI3 interrupt    AIC 1109    -> published as GSIV 40 (CSRT 40 -> 1109)

  NTAS0001 is the AppleSpi3Diag/AppleSpiHid devnode. The driver matches the
  three windows by physical address and requires exactly two interrupts.

  The PCIe root bridge is true without measuring anything:

    * the PCIe root bridge, entirely from PCDs the SoC family package sets from
      Asahi's device tree
    * the processor container tree, included from the SoC family package

  ACPI publication for the DCP/display, GPU, ANS/NVMe, USB, camera and audio is
  handled by AcpiPlatformDxe from live ADT data when the matching feature is
  enabled. Those devices are not declared statically here.

  What works in the minimal profile: the machine boots, enumerates PCIe, uses
  the iBoot framebuffer, reads its ADT through DBG2, and takes input from SPI3.

 * Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

DefinitionBlock ("DSDT.aml", "DSDT", 0x02, "Apple", "J316S", 0x00000001) {
    Scope (\_SB) {
        //
        // PCIe root bridge. Every number below is a PCD that
        // <SoC>FamilyPkg.dsc.inc sets from the apcie node's `reg` and `ranges`,
        // so this is the same description the hardware gives of itself.
        //
        // Declared only when the SoC family package actually found a root
        // complex. Asahi's tree describes none for T8132 (M4) -- its /soc has
        // fifteen children, none of them a pcie node -- so the PCDs are zero
        // there, and a root bridge whose window is zero-length is both a lie
        // and an iasl error. A machine without it boots and runs from its
        // internal NVMe, because AppleNANDStorageDxe reads the live ADT; what
        // it loses is PCIe enumeration, which there is nothing to enumerate
        // without an address for the config space.
        //
        // The test cannot be on the PCD itself: the ASL toolchain substitutes
        // PCD references after the preprocessor has already run, so a #if on
        // one is evaluated against the unsubstituted text and is always true.
        // NTASI_SOC_HAS_PCIE arrives through ASLPP_FLAGS, which is how
        // NTASI_ENABLE_XHC2 already reaches ASL.
        //
#if NTASI_SOC_HAS_PCIE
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

            Name (_PRT, Package () {
                Package () { 0x0000FFFF, 0, GSI0, 0 },
                Package () { 0x0000FFFF, 1, GSI0, 0 },
                Package () { 0x0000FFFF, 2, GSI0, 0 },
                Package () { 0x0000FFFF, 3, GSI0, 0 },
                Package () { 0x0001FFFF, 0, GSI0, 0 },
                Package () { 0x0001FFFF, 1, GSI0, 0 },
                Package () { 0x0001FFFF, 2, GSI0, 0 },
                Package () { 0x0001FFFF, 3, GSI0, 0 },
            })

            Device (GSI0) {
                Name (_HID, EISAID ("PNP0C0F"))
                Name (_UID, 0)
                Name (_PRS, ResourceTemplate () {
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Shared, , , ) { 960 }
                })
                Name (_CRS, ResourceTemplate () {
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Shared, , , ) { 960 }
                })
                Method (_SRS, 1) { }
            }

            Method (_STA) {
                Return (0xF)
            }
        }
#endif

        //
        // Apple SPI-HID keyboard and trackpad. Physical addresses and the two
        // interrupt lines are from this Mac's ADT (Asahi t600x-die0.dtsi and
        // t600x-pinctrl): SPI3 AIC 1109, NUB GPIO 6 in IRQ group 0, AIC 623.
        //
        Device (SPI3) {
            Name (_HID, "NTAS0001")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)

            Name (_CRS, ResourceTemplate () {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000039B10C000, 0x000000039B10FFFF, 0,
                    0x0000000000004000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x000000039B028000, 0x000000039B02BFFF, 0,
                    0x0000000000004000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000002921F0000, 0x00000002921F3FFF, 0,
                    0x0000000000004000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , ) { 623 }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , ) { 40 }
            })
        }

#if NTASI_ENABLE_XHC2
        Device (XHC2) {
            Name (_HID, "PNP0D15")
            Name (_UID, 0x02)
            Name (_CCA, One)
            Name (_STA, 0x0F)

            Name (_CRS, ResourceTemplate () {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000060000000, 0x000000006000FEFF, 0,
                    0x000000000000FF00)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 39 }
            })
        }
#endif

#if NTASI_ENABLE_XHC01
        Device (XHC0) {
            Name (_HID, "PNP0D15")
            Name (_UID, 0x00)
            Name (_CCA, One)
            Name (_STA, 0x0F)

            Name (_CRS, ResourceTemplate () {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000060010000, 0x000000006001FEFF, 0,
                    0x000000000000FF00)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 36 }
            })
        }

        Device (XHC1) {
            Name (_HID, "PNP0D15")
            Name (_UID, 0x01)
            Name (_CCA, One)
            Name (_STA, 0x0F)

            Name (_CRS, ResourceTemplate () {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000060020000, 0x000000006002FEFF, 0,
                    0x000000000000FF00)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 37 }
            })
        }
#endif

        Device (COM0) {
            Name (_HID, "APPL8900")
            Name (_UID, Zero)
            Name (_CRS, ResourceTemplate () {
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x000000039B200000,
                    0x000000039B200FFF,
                    0x0000000000000000,
                    0x0000000000001000
                )
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 47 }
            })
            Method (_STA) {
                Return (0x0F)
            }
        }

        //
        // The processor containers are not here. They are the die's topology,
        // not the board's, so the SoC family package emits them as its own SSDT
        // (Cpus.asl, generated by Tools/add-soc.py). That is what lets this one
        // DSDT serve machines built on different silicon.
        //
    }
}
