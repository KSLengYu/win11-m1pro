DefinitionBlock ("Cpus.aml", "SSDT", 0x02, "Apple", "T6000CPU", 0x6000) {
    Scope (\_SB) {
    // Per-processor low power states (PSCI 1.1 FFixedHW).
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

        Device (DIE0) {
            Name (_HID, "ACPI0010")
            Name (_UID, 0)

            Device (CL00) {
                Name (_HID, "ACPI0010")
                Name (_UID, 1)

                Device (C000) {
                    Name (_HID, "ACPI0007")
                    Name (_UID, 0)
                    Name (_STR, Unicode ("Apple M1 Pro Efficiency Core 0"))
                    Name (_DDN, "Apple M1 Pro Efficiency Core 0")
                    Method (_LPI, 0, NotSerialized) { Return (PLPI) }
                    Method (_STA) { Return (0xF) }
                }

                Device (C001) {
                    Name (_HID, "ACPI0007")
                    Name (_UID, 1)
                    Name (_STR, Unicode ("Apple M1 Pro Efficiency Core 1"))
                    Name (_DDN, "Apple M1 Pro Efficiency Core 1")
                    Method (_LPI, 0, NotSerialized) { Return (PLPI) }
                    Method (_STA) { Return (0xF) }
                }
            }

            Device (CL01) {
                Name (_HID, "ACPI0010")
                Name (_UID, 2)

                Device (C002) {
                    Name (_HID, "ACPI0007")
                    Name (_UID, 2)
                    Name (_STR, Unicode ("Apple M1 Pro Performance Core 0"))
                    Name (_DDN, "Apple M1 Pro Performance Core 0")
                    Method (_LPI, 0, NotSerialized) { Return (PLPI) }
                    Method (_STA) { Return (0xF) }
                }

                Device (C003) {
                    Name (_HID, "ACPI0007")
                    Name (_UID, 3)
                    Name (_STR, Unicode ("Apple M1 Pro Performance Core 1"))
                    Name (_DDN, "Apple M1 Pro Performance Core 1")
                    Method (_LPI, 0, NotSerialized) { Return (PLPI) }
                    Method (_STA) { Return (0xF) }
                }

                Device (C004) {
                    Name (_HID, "ACPI0007")
                    Name (_UID, 4)
                    Name (_STR, Unicode ("Apple M1 Pro Performance Core 2"))
                    Name (_DDN, "Apple M1 Pro Performance Core 2")
                    Method (_LPI, 0, NotSerialized) { Return (PLPI) }
                    Method (_STA) { Return (0xF) }
                }

                Device (C005) {
                    Name (_HID, "ACPI0007")
                    Name (_UID, 5)
                    Name (_STR, Unicode ("Apple M1 Pro Performance Core 3"))
                    Name (_DDN, "Apple M1 Pro Performance Core 3")
                    Method (_LPI, 0, NotSerialized) { Return (PLPI) }
                    Method (_STA) { Return (0xF) }
                }
            }

            Device (CL02) {
                Name (_HID, "ACPI0010")
                Name (_UID, 3)

                Device (C006) {
                    Name (_HID, "ACPI0007")
                    Name (_UID, 6)
                    Name (_STR, Unicode ("Apple M1 Pro Performance Core 4"))
                    Name (_DDN, "Apple M1 Pro Performance Core 4")
                    Method (_LPI, 0, NotSerialized) { Return (PLPI) }
                    Method (_STA) { Return (0xF) }
                }

                Device (C007) {
                    Name (_HID, "ACPI0007")
                    Name (_UID, 7)
                    Name (_STR, Unicode ("Apple M1 Pro Performance Core 5"))
                    Name (_DDN, "Apple M1 Pro Performance Core 5")
                    Method (_LPI, 0, NotSerialized) { Return (PLPI) }
                    Method (_STA) { Return (0xF) }
                }

                Device (C008) {
                    Name (_HID, "ACPI0007")
                    Name (_UID, 8)
                    Name (_STR, Unicode ("Apple M1 Pro Performance Core 6"))
                    Name (_DDN, "Apple M1 Pro Performance Core 6")
                    Method (_LPI, 0, NotSerialized) { Return (PLPI) }
                    Method (_STA) { Return (0xF) }
                }

                Device (C009) {
                    Name (_HID, "ACPI0007")
                    Name (_UID, 9)
                    Name (_STR, Unicode ("Apple M1 Pro Performance Core 7"))
                    Name (_DDN, "Apple M1 Pro Performance Core 7")
                    Method (_LPI, 0, NotSerialized) { Return (PLPI) }
                    Method (_STA) { Return (0xF) }
                }
            }
        }
    }
}
