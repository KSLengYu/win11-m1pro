/**
 * Copyright (c) 2023, amarioguy (AppleWOA authors).
 * 
 * Module Name:
 *     DSDT.asl
 * 
 * Abstract:
 *     Differentiated System Description Table. This source file implements the DSDT table
 *     for the MacBook Air (Mid 2020) platform.
 * 
 * Environment:
 *     UEFI firmware/runtime services.
 * 
 * License:
 *     SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
 * 
 **/
#include <IndustryStandard/Acpi65.h>

 DefinitionBlock("DSDT.aml", "DSDT", 0x02, "Apple", "J31x", 0x8103) {
    Scope(\_SB) {
        //
        // AcpiPlatformDxe sets AUSD for Aura's explicit no-USB policy, and sets
        // X0EN/X1EN from live guest ADT presence (proxy port stays hidden).
        //
        Name (AUSD, Zero)
        Name (X0EN, Zero)
        Name (X1EN, Zero)

        //
        // Cluster low power states. On T8101/T8103, there are only 2 clusters, the P and E core clusters,
        // so should be easier to track
        //
        Name (CLPI, Package() {
            0, // Version
            0, // Level Index
            1, // Count
            Package() { // Power Gating state for Cluster
            1, // Min residency (uS)
            1, // Wake latency (uS)
            1, // Flags
            1, // Arch Context Flags
            0, //Residency Counter Frequency
            0, // No Parent State
            0x00000000, // Integer Entry method (currently NULL, TODO actually add an entry method)
            ResourceTemplate() { // Null Residency Counter
                Register (SystemMemory, 0, 0, 0, 0)
            },
            ResourceTemplate() { // Null Usage Counter
                Register (SystemMemory, 0, 0, 0, 0)
            },
            "ClusterRetention"
            },
        })

        //
        // Per processor low power states.
        //
        Name (PLPI, Package () {
            0, // Version
            0, // Level Index
            2, // Count
            Package () { // Architectural WFI
                1, // Min residency (uS)
                1, // Wake latency (uS)
                1, // Flags (Enabled)
                0, // Arch Context Flags (retention)
                0, // Residency Counter Frequency
                0, // No parent state
                ResourceTemplate () {
                    Register (FFixedHW,
                        32,                  // Bit Width
                        0,                   // Bit Offset
                        0x00000000FFFFFFFF,  // Architectural WFI
                        4                    // Access Size (QWord)
                    )
                },
                ResourceTemplate () { // Null Residency Counter
                    Register (SystemMemory, 0, 0, 0, 0)
                },
                ResourceTemplate () { // Null Usage Counter
                    Register (SystemMemory, 0, 0, 0, 0)
                },
                "WFI"
            },
            Package () { // PSCI 1.1 CPU_SUSPEND CorePowerDown
                100, // Min residency (uS)
                30,  // Wake latency (uS)
                1,   // Flags (Enabled)
                0,   // Arch Context Flags (retention)
                0,   // Residency Counter Frequency
                0,   // No parent state
                ResourceTemplate () {
                    Register (FFixedHW,
                        32,                  // Bit Width
                        0,                   // Bit Offset
                        0x0000000000010000,  // PSCI CPU_SUSPEND power_state
                        4                    // Access Size (QWord)
                    )
                },
                ResourceTemplate () { // Null Residency Counter
                    Register (SystemMemory, 0, 0, 0, 0)
                },
                ResourceTemplate () { // Null Usage Counter
                    Register (SystemMemory, 0, 0, 0, 0)
                },
                "CorePowerDown"
            }
        })

        Device (PCI0) {
            Name (_HID, EISAID ("PNP0A08"))
            Name (_CID, EISAID ("PNP0A03"))
            Name (_SEG, Zero)
            Name (_BBN, Zero)
            Name (_UID, "PCI0")
            Name (_CCA, One)
            Method (_CBA, 0, NotSerialized) {
                Return (0x0000000690000000)
            }
            Name (_CRS, ResourceTemplate () {
                WordBusNumber (ResourceProducer, MinFixed, MaxFixed, PosDecode,
                    0, 0, 3, 0, 4)
                QWordMemory (ResourceProducer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0xc0000000, 0xffffffff, 0x600000000, 0x40000000)
                QWordMemory (ResourceProducer, PosDecode, MinFixed, MaxFixed,
                    Prefetchable, ReadWrite, 0,
                    0x00000006a0000000, 0x00000006bfffffff, 0, 0x20000000)
            })
            // T8103 apcie0 delivers PCIe device interrupts as hardware MSIs via
            // PORT_MSIADDR 0xfffff000 -> AIC1 lines [704, 736) (32 vectors),
            // registered by HalExtAppleInterruptController as a V2m MSI bank.
            // Omit _PRT (matching J414s/J516c) so pci.sys never falls back to
            // Active-Low legacy INTx lines that Apple AIC hardware cannot express.
            Method (_STA) { Return (0x0f) }
        }

        Device(COM0) {
            Name(_HID, "APPL8900") // naming it APPL8900 since the Samsung based UART was used since the 8900
            Name(_UID, Zero)
            Name (_CRS, ResourceTemplate () {
                QWordMemory (
                ResourceConsumer,     // ResourceUsage
                PosDecode,            // Decode
                MinFixed,             // IsMinFixed
                MaxFixed,             // IsMaxFixed
                NonCacheable,         // Cacheable
                ReadWrite,            // ReadAndWrite
                0x0000000000000000,   // AddressGranularity - GRA
                0x0000000235200000,   // AddressMinimum - MIN
                0x0000000235200FFF,   // AddressMaximum - MAX
                0x0000000000000000,   // AddressTranslation - TRA
                0x0000000000001000    // RangeLength - LEN
                )
            })
            Method (_STA) {
                Return (0xF)
            }
        }

        Device(SPI3) {
            Name(_HID, "NTAS0001")
            Name(_UID, Zero)
            Name(_CRS, ResourceTemplate () {
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x23510C000,
                    0x23510FFFF,
                    0x0000000000000000,
                    0x0000000000004000
                )
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x23C100000,
                    0x23C103FFF,
                    0x0000000000000000,
                    0x0000000000004000
                )
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x23D1F0000,
                    0x23D1F3FFF,
                    0x0000000000000000,
                    0x0000000000004000
                )
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 336 }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 617 }
            })
            Method (_STA) {
                Return (0xF)
            }
        }

        // SMC mailbox + SRAM are owned exclusively by \_SB.SMCG (NTAS0052) in SMCG.asl
        // so AppleSmcGpio serves AppleSmcBattery (BAT0), AppleSmcButtons (PBTN),
        // and AppleSmcSensors (SMCS / TZ00..TZ07 / LID0) without a Code 12 conflict.

        Device(KBBL) {
            Name(_HID, "NTAS0051")
            Name(_UID, Zero)
            Name(_CRS, ResourceTemplate () {
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x235044000,
                    0x235047FFF,
                    0x0000000000000000,
                    0x0000000000004000
                )
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x23B7001E0,
                    0x23B7001E3,
                    0x0000000000000000,
                    0x0000000000000004
                )
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x23B7001C8,
                    0x23B7001CB,
                    0x0000000000000000,
                    0x0000000000000004
                )
            })
            Method (_STA) {
                Return (0xF)
            }
        }

        Device(XHC0) {
            Name(_HID, "PNP0D15")
            Name(_UID, Zero)
            Name(_CCA, One)
            Name(_CRS, ResourceTemplate () {
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x382280000,
                    0x38228FEFF,
                    0x0000000000000000,
                    0x000000000000FF00
                )
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 777 }
            })
            Method (_STA) {
                If (LNot (X0EN)) {
                    Return (Zero)
                }
                Return (0xF)
            }
        }

        Device(XHC1) {
            Name(_HID, "PNP0D15")
            Name(_UID, One)
            Name(_CCA, One)
            Name(_CRS, ResourceTemplate () {
                QWordMemory (
                    ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite,
                    0x0000000000000000,
                    0x502280000,
                    0x50228FEFF,
                    0x0000000000000000,
                    0x000000000000FF00
                )
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 857 }
            })
            Method (_STA) {
                If (LNot (X1EN)) {
                    Return (Zero)
                }
                Return (0xF)
            }
        }

        //
        // T8101/T8103 *only* have 1 CPU die, ever, so everything in this node will comprise
        // most of the SoC.
        //
        Device(SOC) {
            Name(_HID, "ACPI0010") // all "processor containers" must have this HID
            Name(_UID, Zero) // unique identifier of the container

            //
            // E-core cluster, typically bootstrap core is here
            //
            Device(CLU0) {
                Name(_HID, "ACPI0010") // all "processor containers" must have this HID
                Name(_UID, 0x1) // unique identifier of the container

                Device(CPU0) {
                    Name(_HID, "ACPI0007")
                    Name(_UID, 0)
                    Method (_LPI, 0, NotSerialized) {
                        Return (PLPI)
                    }
                    Method (_STA) {
                        Return (0xF)
                    }
                }

                Device(CPU1) {
                    Name(_HID, "ACPI0007")
                    Name(_UID, 1)
                    Method (_LPI, 0, NotSerialized) {
                        Return (PLPI)
                    }
                    Method (_STA) {
                        Return (0xF)
                    }
                }
                Device(CPU2) {
                    Name(_HID, "ACPI0007")
                    Name(_UID, 2)
                    Method (_LPI, 0, NotSerialized) {
                        Return (PLPI)
                    }
                    Method (_STA) {
                        Return (0xF)
                    }
                }
                Device(CPU3) {
                    Name(_HID, "ACPI0007")
                    Name(_UID, 3)
                    Method (_LPI, 0, NotSerialized) {
                        Return (PLPI)
                    }
                    Method (_STA) {
                        Return (0xF)
                    }
                }
            }

            //
            // P-core cluster.
            //
            Device(CLU1) {
                Name(_HID, "ACPI0010") // all "processor containers" must have this HID
                Name(_UID, 0x2) // unique identifier of the container
                Device(CPU4) {
                    Name(_HID, "ACPI0007")
                    Name(_UID, 4)
                    Method (_LPI, 0, NotSerialized) {
                        Return (PLPI)
                    }
                    Method (_STA) {
                        Return (0xF)
                    }
                }

                Device(CPU5) {
                    Name(_HID, "ACPI0007")
                    Name(_UID, 5)
                    Method (_LPI, 0, NotSerialized) {
                        Return (PLPI)
                    }
                    Method (_STA) {
                        Return (0xF)
                    }
                }
                Device(CPU6) {
                    Name(_HID, "ACPI0007")
                    Name(_UID, 6)
                    Method (_LPI, 0, NotSerialized) {
                        Return (PLPI)
                    }
                    Method (_STA) {
                        Return (0xF)
                    }
                }
                Device(CPU7) {
                    Name(_HID, "ACPI0007")
                    Name(_UID, 7)
                    Method (_LPI, 0, NotSerialized) {
                        Return (PLPI)
                    }
                    Method (_STA) {
                        Return (0xF)
                    }
                }
            }
        }
    }
 }
