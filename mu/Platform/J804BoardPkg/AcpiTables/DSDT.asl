/** @file
  Unified Differentiated System Description Table (DSDT) for the
  MacBook Pro (14-inch, M6, 2026 / J804 / T8152 / Mac18,1).

  Follows the 4-tier unified layout (J813BoardPkg / J516cBoardPkg):
    - 12 CPUs across 3 asymmetric clusters (6E + 2P + 4M), matching
      T8152FamilyPkg/AcpiTables/{MADT_Static,PPTT}.aslc.
    - No inline _CPC by default: CPU DVFS is owned by AppleCpuFreqPep.sys via
      CPUF.asl (ACPI\AURA8142), gated by /chosen/aura,windows-cpufreq-v1.
    - XHC1 (usb-drd1) and XHC3 (usb-drd3) use unified _HID "PNP0D15" and are
      dynamically gated by AcpiPlatformDxe via AUSD / X1EN / X3EN from live ADT
      presence (keeping usb-drd0 proxy hidden).
    - BAT0 (NTAS0053) is published dynamically by AcpiMediaBatteryPublisher.
    - ANS0 (NTAS2004), TYPC (AURA8158), USB4 (AURA8159) are published
      dynamically by AcpiPlatformDxe from the live ADT.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

DefinitionBlock ("DSDT.aml", "DSDT", 0x02, "Apple", "J804", 0x8152)
{
    Scope (\_SB)
    {
        // AcpiPlatformDxe sets AUSD for Aura's explicit no-USB policy, and sets
        // X1EN/X3EN from live guest ADT presence (usb-drd0 proxy stays hidden).
        Name (AUSD, Zero)
        Name (X1EN, One)
        Name (X3EN, One)

        // Per-processor low power states (PSCI 1.1 FFixedHW).
        Name (PLPI, Package ()
        {
            0, // Version
            0, // Level Index
            2, // Count
            Package () // Architectural WFI
            {
                1, // Min residency (uS)
                1, // Wake latency (uS)
                1, // Flags (Enabled)
                0, // Arch Context Flags (retention)
                0, // Residency Counter Frequency
                0, // No parent state
                ResourceTemplate ()
                {
                    Register (FFixedHW,
                        32,                  // Bit Width
                        0,                   // Bit Offset
                        0x00000000FFFFFFFF,  // Architectural WFI
                        4                    // Access Size (QWord)
                        )
                },
                ResourceTemplate ()
                {
                    Register (SystemMemory, 0, 0, 0, 0)
                },
                ResourceTemplate ()
                {
                    Register (SystemMemory, 0, 0, 0, 0)
                },
                "WFI"
            },
            Package () // PSCI 1.1 CPU_SUSPEND CorePowerDown
            {
                100, // Min residency (uS)
                30,  // Wake latency (uS)
                1,   // Flags (Enabled)
                0,   // Arch Context Flags (retention)
                0,   // Residency Counter Frequency
                0,   // No parent state
                ResourceTemplate ()
                {
                    Register (FFixedHW,
                        32,                  // Bit Width
                        0,                   // Bit Offset
                        0x0000000000010000,  // PSCI CPU_SUSPEND power_state
                        4                    // Access Size (QWord)
                        )
                },
                ResourceTemplate ()
                {
                    Register (SystemMemory, 0, 0, 0, 0)
                },
                ResourceTemplate ()
                {
                    Register (SystemMemory, 0, 0, 0, 0)
                },
                "CorePowerDown"
            }
        })

        // Cluster 0: 6 E-cores (ADT cpu0..cpu5, MPIDR 0x00000..0x00005).
        Device (CLU0)
        {
            Name (_HID, "ACPI0010")
            Name (_UID, 0x100)
            Name (_STA, 0x0F)

            Device (CPU0) { Name (_HID, "ACPI0007") Name (_UID, 0) Method (_LPI, 0, NotSerialized) { Return (PLPI) } Name (_STA, 0x0F) }
            Device (CPU1) { Name (_HID, "ACPI0007") Name (_UID, 1) Method (_LPI, 0, NotSerialized) { Return (PLPI) } Name (_STA, 0x0F) }
            Device (CPU2) { Name (_HID, "ACPI0007") Name (_UID, 2) Method (_LPI, 0, NotSerialized) { Return (PLPI) } Name (_STA, 0x0F) }
            Device (CPU3) { Name (_HID, "ACPI0007") Name (_UID, 3) Method (_LPI, 0, NotSerialized) { Return (PLPI) } Name (_STA, 0x0F) }
            Device (CPU4) { Name (_HID, "ACPI0007") Name (_UID, 4) Method (_LPI, 0, NotSerialized) { Return (PLPI) } Name (_STA, 0x0F) }
            Device (CPU5) { Name (_HID, "ACPI0007") Name (_UID, 5) Method (_LPI, 0, NotSerialized) { Return (PLPI) } Name (_STA, 0x0F) }
        }

        // Cluster 1: 2 P-cores (ADT cpu6..cpu7, MPIDR 0x10100..0x10101; cpu6 = boot CPU).
        Device (CLU1)
        {
            Name (_HID, "ACPI0010")
            Name (_UID, 0x101)
            Name (_STA, 0x0F)

            Device (CPU6) { Name (_HID, "ACPI0007") Name (_UID, 6) Method (_LPI, 0, NotSerialized) { Return (PLPI) } Name (_STA, 0x0F) }
            Device (CPU7) { Name (_HID, "ACPI0007") Name (_UID, 7) Method (_LPI, 0, NotSerialized) { Return (PLPI) } Name (_STA, 0x0F) }
        }

        // Cluster 2: 4 M-cores (ADT cpu8..cpu11, MPIDR 0x40102..0x40105).
        Device (CLU2)
        {
            Name (_HID, "ACPI0010")
            Name (_UID, 0x102)
            Name (_STA, 0x0F)

            Device (CPU8) { Name (_HID, "ACPI0007") Name (_UID, 8)  Method (_LPI, 0, NotSerialized) { Return (PLPI) } Name (_STA, 0x0F) }
            Device (CPU9) { Name (_HID, "ACPI0007") Name (_UID, 9)  Method (_LPI, 0, NotSerialized) { Return (PLPI) } Name (_STA, 0x0F) }
            Device (CP10) { Name (_HID, "ACPI0007") Name (_UID, 10) Method (_LPI, 0, NotSerialized) { Return (PLPI) } Name (_STA, 0x0F) }
            Device (CP11) { Name (_HID, "ACPI0007") Name (_UID, 11) Method (_LPI, 0, NotSerialized) { Return (PLPI) } Name (_STA, 0x0F) }
        }

        //
        // XHC1 -- Left-front Type-C port (ADT /arm-io/usb-drd1, reg[0]=0x40A430000
        // size 0x11800, GSIV 995 -> physical AIC 1692).
        //
        Device (XHC1)
        {
            Name (_HID, "PNP0D15")
            Name (_UID, One)
            Name (_CCA, One)

            Method (_CRS, 0, Serialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    QWordMemory (
                        ResourceConsumer,
                        PosDecode,
                        MinFixed,
                        MaxFixed,
                        NonCacheable,
                        ReadWrite,
                        0,
                        0x000000040A430000,
                        0x000000040A4417FF,
                        0,
                        0x0000000000011800
                        )
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)
                    {
                        995
                    }
                })
                Return (RBUF)
            }

            Method (_STA, 0, NotSerialized)
            {
                If (AUSD)
                {
                    Return (Zero)
                }
                If (LNot (X1EN))
                {
                    Return (Zero)
                }
                Return (0x0F)
            }
        }

        //
        // XHC3 -- Right-side Type-C port (ADT /arm-io/usb-drd3, reg[0]=0x412430000
        // size 0x11800, GSIV 997 -> physical AIC 1834).
        //
        Device (XHC3)
        {
            Name (_HID, "PNP0D15")
            Name (_UID, 3)
            Name (_CCA, One)

            Method (_CRS, 0, Serialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    QWordMemory (
                        ResourceConsumer,
                        PosDecode,
                        MinFixed,
                        MaxFixed,
                        NonCacheable,
                        ReadWrite,
                        0,
                        0x0000000412430000,
                        0x00000004124417FF,
                        0,
                        0x0000000000011800
                        )
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)
                    {
                        997
                    }
                })
                Return (RBUF)
            }

            Method (_STA, 0, NotSerialized)
            {
                If (AUSD)
                {
                    Return (Zero)
                }
                If (LNot (X3EN))
                {
                    Return (Zero)
                }
                Return (0x0F)
            }
        }

        //
        // COM0 -- T8152 uart0 (0x331200000, GSIV 993 -> AIC 1397; trapped as
        // Aura's vUART when running under the hypervisor).
        //
        Device (COM0)
        {
            Name (_HID, "APPL8900")
            Name (_UID, Zero)
            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0,
                    0x0000000331200000,
                    0x0000000331200FFF,
                    0,
                    0x0000000000001000
                    )
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)
                {
                    993
                }
            })
            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
