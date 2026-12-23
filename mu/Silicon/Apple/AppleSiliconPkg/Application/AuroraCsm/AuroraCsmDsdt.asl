/*
 * Aurora CSM - PC/AT ACPI 2.0 Differentiated System Description Table (DSDT).
 *
 * Compliant with Microsoft Windows 7 SP1 x64/x86 acpi.sys, pci.sys, msahci.sys,
 * pciide.sys, i8042prt.sys, and hal.dll.
 *
 * Copyright (c) 2026 Aurora Silicon
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */

DefinitionBlock ("AuroraCsmDsdt.aml", "DSDT", 2, "AURORA", "CSMDSDT ", 0x00000001)
{
    /* Interrupt mode: 0 = 8259 PIC, 1 = I/O APIC */
    Name (PICM, 0x00)

    Method (_PIC, 1, NotSerialized)
    {
        Store (Arg0, PICM)
    }

    /* Sleep state packages (S0 Working, S5 Soft-Off) */
    Name (_S0, Package (0x04) { 0x00, 0x00, 0x00, 0x00 })
    Name (_S5, Package (0x04) { 0x05, 0x05, 0x00, 0x00 })

    Scope (_SB)
    {
        Device (CPU0)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 0x00)
        }

        Device (HPET)
        {
            Name (_HID, EisaId ("PNP0103"))
            Name (_UID, 0x00)
            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadOnly, 0xFED00000, 0x00000400)
            })
        }

        Device (PCI0)
        {
            Name (_HID, EisaId ("PNP0A03"))
            Name (_CID, EisaId ("PNP0A03"))
            Name (_BBN, 0x00)
            Name (_UID, 0x00)

            Name (_CRS, ResourceTemplate ()
            {
                WordBusNumber (ResourceProducer, MinFixed, MaxFixed, PosDecode,
                    0x0000,             // Granularity
                    0x0000,             // Range Minimum
                    0x00FF,             // Range Maximum
                    0x0000,             // Translation Offset
                    0x0100)             // Length
                IO (Decode16,
                    0x0CF8,             // Range Minimum
                    0x0CF8,             // Range Maximum
                    0x01,               // Alignment
                    0x08)               // Length
                WordIO (ResourceProducer, MinFixed, MaxFixed, PosDecode, EntireRange,
                    0x0000,             // Granularity
                    0x0000,             // Range Minimum
                    0x0CF7,             // Range Maximum
                    0x0000,             // Translation Offset
                    0x0CF8)             // Length
                WordIO (ResourceProducer, MinFixed, MaxFixed, PosDecode, EntireRange,
                    0x0000,             // Granularity
                    0x0D00,             // Range Minimum
                    0xFFFF,             // Range Maximum
                    0x0000,             // Translation Offset
                    0xF300)             // Length
                DWordMemory (ResourceProducer, PosDecode, MinFixed, MaxFixed, Cacheable, ReadWrite,
                    0x00000000,         // Granularity
                    0x000A0000,         // Range Minimum
                    0x000BFFFF,         // Range Maximum
                    0x00000000,         // Translation Offset
                    0x00020000)         // Length
                DWordMemory (ResourceProducer, PosDecode, MinFixed, MaxFixed, NonCacheable, ReadWrite,
                    0x00000000,         // Granularity
                    0xC0000000,         // Range Minimum
                    0xFEBFFFFF,         // Range Maximum
                    0x00000000,         // Translation Offset
                    0x3EC00000)         // Length
            })

            /* PIIX3 ISA Bridge (00:01.0) */
            Device (LPC0)
            {
                Name (_ADR, 0x00010000)

                OperationRegion (PIRQ, PCI_Config, 0x60, 0x04)
                Field (PIRQ, AnyAcc, NoLock, Preserve)
                {
                    PIRA, 8,
                    PIRB, 8,
                    PIRC, 8,
                    PIRD, 8
                }

                Device (PIC)
                {
                    Name (_HID, EisaId ("PNP0000"))
                    Name (_CRS, ResourceTemplate ()
                    {
                        IO (Decode16, 0x0020, 0x0020, 0x01, 0x02)
                        IO (Decode16, 0x00A0, 0x00A0, 0x01, 0x02)
                        IO (Decode16, 0x04D0, 0x04D0, 0x01, 0x02)
                        IRQNoFlags () { 2 }
                    })
                }

                Device (DMA0)
                {
                    Name (_HID, EisaId ("PNP0200"))
                    Name (_CRS, ResourceTemplate ()
                    {
                        IO (Decode16, 0x0000, 0x0000, 0x01, 0x10)
                        IO (Decode16, 0x0081, 0x0081, 0x01, 0x03)
                        IO (Decode16, 0x0087, 0x0087, 0x01, 0x01)
                        IO (Decode16, 0x0089, 0x0089, 0x01, 0x03)
                        IO (Decode16, 0x008F, 0x008F, 0x01, 0x01)
                        IO (Decode16, 0x00C0, 0x00C0, 0x01, 0x20)
                        DMA (Compatibility, NotBusMaster, Transfer8) { 4 }
                    })
                }

                Device (TIMR)
                {
                    Name (_HID, EisaId ("PNP0100"))
                    Name (_CRS, ResourceTemplate ()
                    {
                        IO (Decode16, 0x0040, 0x0040, 0x01, 0x04)
                        IRQNoFlags () { 0 }
                    })
                }

                Device (RTC0)
                {
                    Name (_HID, EisaId ("PNP0B00"))
                    Name (_CRS, ResourceTemplate ()
                    {
                        IO (Decode16, 0x0070, 0x0070, 0x01, 0x02)
                        IRQNoFlags () { 8 }
                    })
                }

                Device (SPKR)
                {
                    Name (_HID, EisaId ("PNP0800"))
                    Name (_CRS, ResourceTemplate ()
                    {
                        IO (Decode16, 0x0061, 0x0061, 0x01, 0x01)
                    })
                }

                Device (KBD)
                {
                    Name (_HID, EisaId ("PNP0303"))
                    Method (_STA, 0, NotSerialized)
                    {
                        Return (0x0F)
                    }
                    Name (_CRS, ResourceTemplate ()
                    {
                        IO (Decode16, 0x0060, 0x0060, 0x01, 0x01)
                        IO (Decode16, 0x0064, 0x0064, 0x01, 0x01)
                        IRQNoFlags () { 1 }
                    })
                }

                Device (MOU)
                {
                    Name (_HID, EisaId ("PNP0F13"))
                    Method (_STA, 0, NotSerialized)
                    {
                        Return (0x0F)
                    }
                    Name (_CRS, ResourceTemplate ()
                    {
                        IRQNoFlags () { 12 }
                    })
                }

                Device (COM1)
                {
                    Name (_HID, EisaId ("PNP0501"))
                    Name (_UID, 0x01)
                    Method (_STA, 0, NotSerialized)
                    {
                        Return (0x0F)
                    }
                    Name (_CRS, ResourceTemplate ()
                    {
                        IO (Decode16, 0x03F8, 0x03F8, 0x01, 0x08)
                        IRQNoFlags () { 4 }
                    })
                }
            }

            /* Intel PIIX3 UHCI USB 1.1 Controller (00:01.2, INTD# -> LNKD / GSI 11) */
            Device (UHCI)
            {
                Name (_ADR, 0x00010002)
            }

            /* Intel 82540EM Gigabit Ethernet Controller (00:03.0, INTA# -> LNKB / GSI 11) */
            Device (ETH0)
            {
                Name (_ADR, 0x00030000)
            }

            /* Intel ICH6 High Definition Audio Controller (00:04.0, INTA# -> LNKC / GSI 10) */
            Device (HDAU)
            {
                Name (_ADR, 0x00040000)
            }

            /* QEMU-compatible xHCI USB 3.0 Host Controller (00:05.0, INTA# -> LNKD / GSI 11) */
            Device (XHCI)
            {
                Name (_ADR, 0x00050000)
            }

            /* PCI Interrupt Link Devices (LNKA..LNKD) */
            Device (LNKA)
            {
                Name (_HID, EisaId ("PNP0C0F"))
                Name (_UID, 0x01)
                Name (_PRS, ResourceTemplate ()
                {
                    IRQ (Level, ActiveLow, Shared) { 10, 11 }
                })
                Method (_STA, 0, NotSerialized)
                {
                    If (And (\_SB.PCI0.LPC0.PIRA, 0x80))
                    {
                        Return (0x09)
                    }
                    Return (0x0B)
                }
                Method (_DIS, 0, NotSerialized)
                {
                    Or (\_SB.PCI0.LPC0.PIRA, 0x80, \_SB.PCI0.LPC0.PIRA)
                }
                Method (_CRS, 0, Serialized)
                {
                    Name (BUF0, ResourceTemplate ()
                    {
                        IRQ (Level, ActiveLow, Shared, IRQM) {}
                    })
                    CreateWordField (BUF0, IRQM._INT, IRQV)
                    Store (0x0000, IRQV)
                    If (LNot (And (\_SB.PCI0.LPC0.PIRA, 0x80)))
                    {
                        Store (And (\_SB.PCI0.LPC0.PIRA, 0x0F), Local0)
                        If (LNotEqual (Local0, 0x00))
                        {
                            ShiftLeft (0x01, Local0, IRQV)
                        }
                    }
                    Return (BUF0)
                }
                Method (_SRS, 1, NotSerialized)
                {
                    CreateWordField (Arg0, 0x01, IRQV)
                    FindSetRightBit (IRQV, Local0)
                    If (LNotEqual (Local0, 0x00))
                    {
                        Decrement (Local0)
                        Store (Local0, \_SB.PCI0.LPC0.PIRA)
                    }
                    Else
                    {
                        Store (0x80, \_SB.PCI0.LPC0.PIRA)
                    }
                }
            }

            Device (LNKB)
            {
                Name (_HID, EisaId ("PNP0C0F"))
                Name (_UID, 0x02)
                Name (_PRS, ResourceTemplate ()
                {
                    IRQ (Level, ActiveLow, Shared) { 10, 11 }
                })
                Method (_STA, 0, NotSerialized)
                {
                    If (And (\_SB.PCI0.LPC0.PIRB, 0x80))
                    {
                        Return (0x09)
                    }
                    Return (0x0B)
                }
                Method (_DIS, 0, NotSerialized)
                {
                    Or (\_SB.PCI0.LPC0.PIRB, 0x80, \_SB.PCI0.LPC0.PIRB)
                }
                Method (_CRS, 0, Serialized)
                {
                    Name (BUF0, ResourceTemplate ()
                    {
                        IRQ (Level, ActiveLow, Shared, IRQM) {}
                    })
                    CreateWordField (BUF0, IRQM._INT, IRQV)
                    Store (0x0000, IRQV)
                    If (LNot (And (\_SB.PCI0.LPC0.PIRB, 0x80)))
                    {
                        Store (And (\_SB.PCI0.LPC0.PIRB, 0x0F), Local0)
                        If (LNotEqual (Local0, 0x00))
                        {
                            ShiftLeft (0x01, Local0, IRQV)
                        }
                    }
                    Return (BUF0)
                }
                Method (_SRS, 1, NotSerialized)
                {
                    CreateWordField (Arg0, 0x01, IRQV)
                    FindSetRightBit (IRQV, Local0)
                    If (LNotEqual (Local0, 0x00))
                    {
                        Decrement (Local0)
                        Store (Local0, \_SB.PCI0.LPC0.PIRB)
                    }
                    Else
                    {
                        Store (0x80, \_SB.PCI0.LPC0.PIRB)
                    }
                }
            }

            Device (LNKC)
            {
                Name (_HID, EisaId ("PNP0C0F"))
                Name (_UID, 0x03)
                Name (_PRS, ResourceTemplate ()
                {
                    IRQ (Level, ActiveLow, Shared) { 10, 11 }
                })
                Method (_STA, 0, NotSerialized)
                {
                    If (And (\_SB.PCI0.LPC0.PIRC, 0x80))
                    {
                        Return (0x09)
                    }
                    Return (0x0B)
                }
                Method (_DIS, 0, NotSerialized)
                {
                    Or (\_SB.PCI0.LPC0.PIRC, 0x80, \_SB.PCI0.LPC0.PIRC)
                }
                Method (_CRS, 0, Serialized)
                {
                    Name (BUF0, ResourceTemplate ()
                    {
                        IRQ (Level, ActiveLow, Shared, IRQM) {}
                    })
                    CreateWordField (BUF0, IRQM._INT, IRQV)
                    Store (0x0000, IRQV)
                    If (LNot (And (\_SB.PCI0.LPC0.PIRC, 0x80)))
                    {
                        Store (And (\_SB.PCI0.LPC0.PIRC, 0x0F), Local0)
                        If (LNotEqual (Local0, 0x00))
                        {
                            ShiftLeft (0x01, Local0, IRQV)
                        }
                    }
                    Return (BUF0)
                }
                Method (_SRS, 1, NotSerialized)
                {
                    CreateWordField (Arg0, 0x01, IRQV)
                    FindSetRightBit (IRQV, Local0)
                    If (LNotEqual (Local0, 0x00))
                    {
                        Decrement (Local0)
                        Store (Local0, \_SB.PCI0.LPC0.PIRC)
                    }
                    Else
                    {
                        Store (0x80, \_SB.PCI0.LPC0.PIRC)
                    }
                }
            }

            Device (LNKD)
            {
                Name (_HID, EisaId ("PNP0C0F"))
                Name (_UID, 0x04)
                Name (_PRS, ResourceTemplate ()
                {
                    IRQ (Level, ActiveLow, Shared) { 10, 11 }
                })
                Method (_STA, 0, NotSerialized)
                {
                    If (And (\_SB.PCI0.LPC0.PIRD, 0x80))
                    {
                        Return (0x09)
                    }
                    Return (0x0B)
                }
                Method (_DIS, 0, NotSerialized)
                {
                    Or (\_SB.PCI0.LPC0.PIRD, 0x80, \_SB.PCI0.LPC0.PIRD)
                }
                Method (_CRS, 0, Serialized)
                {
                    Name (BUF0, ResourceTemplate ()
                    {
                        IRQ (Level, ActiveLow, Shared, IRQM) {}
                    })
                    CreateWordField (BUF0, IRQM._INT, IRQV)
                    Store (0x0000, IRQV)
                    If (LNot (And (\_SB.PCI0.LPC0.PIRD, 0x80)))
                    {
                        Store (And (\_SB.PCI0.LPC0.PIRD, 0x0F), Local0)
                        If (LNotEqual (Local0, 0x00))
                        {
                            ShiftLeft (0x01, Local0, IRQV)
                        }
                    }
                    Return (BUF0)
                }
                Method (_SRS, 1, NotSerialized)
                {
                    CreateWordField (Arg0, 0x01, IRQV)
                    FindSetRightBit (IRQV, Local0)
                    If (LNotEqual (Local0, 0x00))
                    {
                        Decrement (Local0)
                        Store (Local0, \_SB.PCI0.LPC0.PIRD)
                    }
                    Else
                    {
                        Store (0x80, \_SB.PCI0.LPC0.PIRD)
                    }
                }
            }

            /* PIC-mode PCI Interrupt Routing Table (Slots 1..31, Pins INTA..INTD)
             * Explicit post-boot peripheral bindings:
             *   00:01.2 (UHCI, INTD# pin 3)  -> LNKD / GSI 11
             *   00:03.0 (e1000, INTA# pin 0) -> LNKB / GSI 11
             *   00:04.0 (HDA, INTA# pin 0)   -> LNKC / GSI 10
             *   00:05.0 (xHCI, INTA# pin 0)  -> LNKD / GSI 11
             *   00:1F.2 (AHCI, INTA# pin 0)  -> LNKC / GSI 11
             */
            Name (PICP, Package ()
            {
                Package (4) { 0x0001FFFF, 0, LNKA, 0 }, Package (4) { 0x0001FFFF, 1, LNKB, 0 }, Package (4) { 0x0001FFFF, 2, LNKC, 0 }, Package (4) { 0x0001FFFF, 3, LNKD, 0 },
                Package (4) { 0x0002FFFF, 0, LNKB, 0 }, Package (4) { 0x0002FFFF, 1, LNKC, 0 }, Package (4) { 0x0002FFFF, 2, LNKD, 0 }, Package (4) { 0x0002FFFF, 3, LNKA, 0 },
                Package (4) { 0x0003FFFF, 0, LNKB, 0 }, Package (4) { 0x0003FFFF, 1, LNKC, 0 }, Package (4) { 0x0003FFFF, 2, LNKD, 0 }, Package (4) { 0x0003FFFF, 3, LNKA, 0 },
                Package (4) { 0x0004FFFF, 0, LNKC, 0 }, Package (4) { 0x0004FFFF, 1, LNKD, 0 }, Package (4) { 0x0004FFFF, 2, LNKA, 0 }, Package (4) { 0x0004FFFF, 3, LNKB, 0 },
                Package (4) { 0x0005FFFF, 0, LNKD, 0 }, Package (4) { 0x0005FFFF, 1, LNKA, 0 }, Package (4) { 0x0005FFFF, 2, LNKB, 0 }, Package (4) { 0x0005FFFF, 3, LNKC, 0 },
                Package (4) { 0x0006FFFF, 0, LNKB, 0 }, Package (4) { 0x0006FFFF, 1, LNKC, 0 }, Package (4) { 0x0006FFFF, 2, LNKD, 0 }, Package (4) { 0x0006FFFF, 3, LNKA, 0 },
                Package (4) { 0x0007FFFF, 0, LNKC, 0 }, Package (4) { 0x0007FFFF, 1, LNKD, 0 }, Package (4) { 0x0007FFFF, 2, LNKA, 0 }, Package (4) { 0x0007FFFF, 3, LNKB, 0 },
                Package (4) { 0x0008FFFF, 0, LNKD, 0 }, Package (4) { 0x0008FFFF, 1, LNKA, 0 }, Package (4) { 0x0008FFFF, 2, LNKB, 0 }, Package (4) { 0x0008FFFF, 3, LNKC, 0 },
                Package (4) { 0x0009FFFF, 0, LNKA, 0 }, Package (4) { 0x0009FFFF, 1, LNKB, 0 }, Package (4) { 0x0009FFFF, 2, LNKC, 0 }, Package (4) { 0x0009FFFF, 3, LNKD, 0 },
                Package (4) { 0x000AFFFF, 0, LNKB, 0 }, Package (4) { 0x000AFFFF, 1, LNKC, 0 }, Package (4) { 0x000AFFFF, 2, LNKD, 0 }, Package (4) { 0x000AFFFF, 3, LNKA, 0 },
                Package (4) { 0x000BFFFF, 0, LNKC, 0 }, Package (4) { 0x000BFFFF, 1, LNKD, 0 }, Package (4) { 0x000BFFFF, 2, LNKA, 0 }, Package (4) { 0x000BFFFF, 3, LNKB, 0 },
                Package (4) { 0x000CFFFF, 0, LNKD, 0 }, Package (4) { 0x000CFFFF, 1, LNKA, 0 }, Package (4) { 0x000CFFFF, 2, LNKB, 0 }, Package (4) { 0x000CFFFF, 3, LNKC, 0 },
                Package (4) { 0x000DFFFF, 0, LNKA, 0 }, Package (4) { 0x000DFFFF, 1, LNKB, 0 }, Package (4) { 0x000DFFFF, 2, LNKC, 0 }, Package (4) { 0x000DFFFF, 3, LNKD, 0 },
                Package (4) { 0x000EFFFF, 0, LNKB, 0 }, Package (4) { 0x000EFFFF, 1, LNKC, 0 }, Package (4) { 0x000EFFFF, 2, LNKD, 0 }, Package (4) { 0x000EFFFF, 3, LNKA, 0 },
                Package (4) { 0x000FFFFF, 0, LNKC, 0 }, Package (4) { 0x000FFFFF, 1, LNKD, 0 }, Package (4) { 0x000FFFFF, 2, LNKA, 0 }, Package (4) { 0x000FFFFF, 3, LNKB, 0 },
                Package (4) { 0x0010FFFF, 0, LNKD, 0 }, Package (4) { 0x0010FFFF, 1, LNKA, 0 }, Package (4) { 0x0010FFFF, 2, LNKB, 0 }, Package (4) { 0x0010FFFF, 3, LNKC, 0 },
                Package (4) { 0x0011FFFF, 0, LNKA, 0 }, Package (4) { 0x0011FFFF, 1, LNKB, 0 }, Package (4) { 0x0011FFFF, 2, LNKC, 0 }, Package (4) { 0x0011FFFF, 3, LNKD, 0 },
                Package (4) { 0x0012FFFF, 0, LNKB, 0 }, Package (4) { 0x0012FFFF, 1, LNKC, 0 }, Package (4) { 0x0012FFFF, 2, LNKD, 0 }, Package (4) { 0x0012FFFF, 3, LNKA, 0 },
                Package (4) { 0x0013FFFF, 0, LNKC, 0 }, Package (4) { 0x0013FFFF, 1, LNKD, 0 }, Package (4) { 0x0013FFFF, 2, LNKA, 0 }, Package (4) { 0x0013FFFF, 3, LNKB, 0 },
                Package (4) { 0x0014FFFF, 0, LNKD, 0 }, Package (4) { 0x0014FFFF, 1, LNKA, 0 }, Package (4) { 0x0014FFFF, 2, LNKB, 0 }, Package (4) { 0x0014FFFF, 3, LNKC, 0 },
                Package (4) { 0x0015FFFF, 0, LNKA, 0 }, Package (4) { 0x0015FFFF, 1, LNKB, 0 }, Package (4) { 0x0015FFFF, 2, LNKC, 0 }, Package (4) { 0x0015FFFF, 3, LNKD, 0 },
                Package (4) { 0x0016FFFF, 0, LNKB, 0 }, Package (4) { 0x0016FFFF, 1, LNKC, 0 }, Package (4) { 0x0016FFFF, 2, LNKD, 0 }, Package (4) { 0x0016FFFF, 3, LNKA, 0 },
                Package (4) { 0x0017FFFF, 0, LNKC, 0 }, Package (4) { 0x0017FFFF, 1, LNKD, 0 }, Package (4) { 0x0017FFFF, 2, LNKA, 0 }, Package (4) { 0x0017FFFF, 3, LNKB, 0 },
                Package (4) { 0x0018FFFF, 0, LNKD, 0 }, Package (4) { 0x0018FFFF, 1, LNKA, 0 }, Package (4) { 0x0018FFFF, 2, LNKB, 0 }, Package (4) { 0x0018FFFF, 3, LNKC, 0 },
                Package (4) { 0x0019FFFF, 0, LNKA, 0 }, Package (4) { 0x0019FFFF, 1, LNKB, 0 }, Package (4) { 0x0019FFFF, 2, LNKC, 0 }, Package (4) { 0x0019FFFF, 3, LNKD, 0 },
                Package (4) { 0x001AFFFF, 0, LNKB, 0 }, Package (4) { 0x001AFFFF, 1, LNKC, 0 }, Package (4) { 0x001AFFFF, 2, LNKD, 0 }, Package (4) { 0x001AFFFF, 3, LNKA, 0 },
                Package (4) { 0x001BFFFF, 0, LNKC, 0 }, Package (4) { 0x001BFFFF, 1, LNKD, 0 }, Package (4) { 0x001BFFFF, 2, LNKA, 0 }, Package (4) { 0x001BFFFF, 3, LNKB, 0 },
                Package (4) { 0x001CFFFF, 0, LNKD, 0 }, Package (4) { 0x001CFFFF, 1, LNKA, 0 }, Package (4) { 0x001CFFFF, 2, LNKB, 0 }, Package (4) { 0x001CFFFF, 3, LNKC, 0 },
                Package (4) { 0x001DFFFF, 0, LNKA, 0 }, Package (4) { 0x001DFFFF, 1, LNKB, 0 }, Package (4) { 0x001DFFFF, 2, LNKC, 0 }, Package (4) { 0x001DFFFF, 3, LNKD, 0 },
                Package (4) { 0x001EFFFF, 0, LNKB, 0 }, Package (4) { 0x001EFFFF, 1, LNKC, 0 }, Package (4) { 0x001EFFFF, 2, LNKD, 0 }, Package (4) { 0x001EFFFF, 3, LNKA, 0 },
                Package (4) { 0x001FFFFF, 0, LNKC, 0 }, Package (4) { 0x001FFFFF, 1, LNKD, 0 }, Package (4) { 0x001FFFFF, 2, LNKA, 0 }, Package (4) { 0x001FFFFF, 3, LNKB, 0 }
            })

            /* APIC-mode PCI Interrupt Routing Table (Direct GSIs 10, 11 for Slots 1..31)
             *   00:01.2 (UHCI, INTD# pin 3)  -> GSI 11
             *   00:03.0 (e1000, INTA# pin 0) -> GSI 11
             *   00:04.0 (HDA, INTA# pin 0)   -> GSI 10
             *   00:05.0 (xHCI, INTA# pin 0)  -> GSI 11
             *   00:1F.2 (AHCI, INTA# pin 0)  -> GSI 11
             */
            Name (APCP, Package ()
            {
                Package (4) { 0x0001FFFF, 0, 0, 11 }, Package (4) { 0x0001FFFF, 1, 0, 10 }, Package (4) { 0x0001FFFF, 2, 0, 11 }, Package (4) { 0x0001FFFF, 3, 0, 11 },
                Package (4) { 0x0002FFFF, 0, 0, 10 }, Package (4) { 0x0002FFFF, 1, 0, 11 }, Package (4) { 0x0002FFFF, 2, 0, 10 }, Package (4) { 0x0002FFFF, 3, 0, 11 },
                Package (4) { 0x0003FFFF, 0, 0, 11 }, Package (4) { 0x0003FFFF, 1, 0, 10 }, Package (4) { 0x0003FFFF, 2, 0, 11 }, Package (4) { 0x0003FFFF, 3, 0, 10 },
                Package (4) { 0x0004FFFF, 0, 0, 10 }, Package (4) { 0x0004FFFF, 1, 0, 11 }, Package (4) { 0x0004FFFF, 2, 0, 10 }, Package (4) { 0x0004FFFF, 3, 0, 11 },
                Package (4) { 0x0005FFFF, 0, 0, 11 }, Package (4) { 0x0005FFFF, 1, 0, 10 }, Package (4) { 0x0005FFFF, 2, 0, 11 }, Package (4) { 0x0005FFFF, 3, 0, 10 },
                Package (4) { 0x0006FFFF, 0, 0, 10 }, Package (4) { 0x0006FFFF, 1, 0, 11 }, Package (4) { 0x0006FFFF, 2, 0, 10 }, Package (4) { 0x0006FFFF, 3, 0, 11 },
                Package (4) { 0x0007FFFF, 0, 0, 11 }, Package (4) { 0x0007FFFF, 1, 0, 10 }, Package (4) { 0x0007FFFF, 2, 0, 11 }, Package (4) { 0x0007FFFF, 3, 0, 10 },
                Package (4) { 0x0008FFFF, 0, 0, 10 }, Package (4) { 0x0008FFFF, 1, 0, 11 }, Package (4) { 0x0008FFFF, 2, 0, 10 }, Package (4) { 0x0008FFFF, 3, 0, 11 },
                Package (4) { 0x0009FFFF, 0, 0, 11 }, Package (4) { 0x0009FFFF, 1, 0, 10 }, Package (4) { 0x0009FFFF, 2, 0, 11 }, Package (4) { 0x0009FFFF, 3, 0, 10 },
                Package (4) { 0x000AFFFF, 0, 0, 10 }, Package (4) { 0x000AFFFF, 1, 0, 11 }, Package (4) { 0x000AFFFF, 2, 0, 10 }, Package (4) { 0x000AFFFF, 3, 0, 11 },
                Package (4) { 0x000BFFFF, 0, 0, 11 }, Package (4) { 0x000BFFFF, 1, 0, 10 }, Package (4) { 0x000BFFFF, 2, 0, 11 }, Package (4) { 0x000BFFFF, 3, 0, 10 },
                Package (4) { 0x000CFFFF, 0, 0, 10 }, Package (4) { 0x000CFFFF, 1, 0, 11 }, Package (4) { 0x000CFFFF, 2, 0, 10 }, Package (4) { 0x000CFFFF, 3, 0, 11 },
                Package (4) { 0x000DFFFF, 0, 0, 11 }, Package (4) { 0x000DFFFF, 1, 0, 10 }, Package (4) { 0x000DFFFF, 2, 0, 11 }, Package (4) { 0x000DFFFF, 3, 0, 10 },
                Package (4) { 0x000EFFFF, 0, 0, 10 }, Package (4) { 0x000EFFFF, 1, 0, 11 }, Package (4) { 0x000EFFFF, 2, 0, 10 }, Package (4) { 0x000EFFFF, 3, 0, 11 },
                Package (4) { 0x000FFFFF, 0, 0, 11 }, Package (4) { 0x000FFFFF, 1, 0, 10 }, Package (4) { 0x000FFFFF, 2, 0, 11 }, Package (4) { 0x000FFFFF, 3, 0, 10 },
                Package (4) { 0x0010FFFF, 0, 0, 10 }, Package (4) { 0x0010FFFF, 1, 0, 11 }, Package (4) { 0x0010FFFF, 2, 0, 10 }, Package (4) { 0x0010FFFF, 3, 0, 11 },
                Package (4) { 0x0011FFFF, 0, 0, 11 }, Package (4) { 0x0011FFFF, 1, 0, 10 }, Package (4) { 0x0011FFFF, 2, 0, 11 }, Package (4) { 0x0011FFFF, 3, 0, 10 },
                Package (4) { 0x0012FFFF, 0, 0, 10 }, Package (4) { 0x0012FFFF, 1, 0, 11 }, Package (4) { 0x0012FFFF, 2, 0, 10 }, Package (4) { 0x0012FFFF, 3, 0, 11 },
                Package (4) { 0x0013FFFF, 0, 0, 11 }, Package (4) { 0x0013FFFF, 1, 0, 10 }, Package (4) { 0x0013FFFF, 2, 0, 11 }, Package (4) { 0x0013FFFF, 3, 0, 10 },
                Package (4) { 0x0014FFFF, 0, 0, 10 }, Package (4) { 0x0014FFFF, 1, 0, 11 }, Package (4) { 0x0014FFFF, 2, 0, 10 }, Package (4) { 0x0014FFFF, 3, 0, 11 },
                Package (4) { 0x0015FFFF, 0, 0, 11 }, Package (4) { 0x0015FFFF, 1, 0, 10 }, Package (4) { 0x0015FFFF, 2, 0, 11 }, Package (4) { 0x0015FFFF, 3, 0, 10 },
                Package (4) { 0x0016FFFF, 0, 0, 10 }, Package (4) { 0x0016FFFF, 1, 0, 11 }, Package (4) { 0x0016FFFF, 2, 0, 10 }, Package (4) { 0x0016FFFF, 3, 0, 11 },
                Package (4) { 0x0017FFFF, 0, 0, 11 }, Package (4) { 0x0017FFFF, 1, 0, 10 }, Package (4) { 0x0017FFFF, 2, 0, 11 }, Package (4) { 0x0017FFFF, 3, 0, 10 },
                Package (4) { 0x0018FFFF, 0, 0, 10 }, Package (4) { 0x0018FFFF, 1, 0, 11 }, Package (4) { 0x0018FFFF, 2, 0, 10 }, Package (4) { 0x0018FFFF, 3, 0, 11 },
                Package (4) { 0x0019FFFF, 0, 0, 11 }, Package (4) { 0x0019FFFF, 1, 0, 10 }, Package (4) { 0x0019FFFF, 2, 0, 11 }, Package (4) { 0x0019FFFF, 3, 0, 10 },
                Package (4) { 0x001AFFFF, 0, 0, 10 }, Package (4) { 0x001AFFFF, 1, 0, 11 }, Package (4) { 0x001AFFFF, 2, 0, 10 }, Package (4) { 0x001AFFFF, 3, 0, 11 },
                Package (4) { 0x001BFFFF, 0, 0, 11 }, Package (4) { 0x001BFFFF, 1, 0, 10 }, Package (4) { 0x001BFFFF, 2, 0, 11 }, Package (4) { 0x001BFFFF, 3, 0, 10 },
                Package (4) { 0x001CFFFF, 0, 0, 10 }, Package (4) { 0x001CFFFF, 1, 0, 11 }, Package (4) { 0x001CFFFF, 2, 0, 10 }, Package (4) { 0x001CFFFF, 3, 0, 11 },
                Package (4) { 0x001DFFFF, 0, 0, 11 }, Package (4) { 0x001DFFFF, 1, 0, 10 }, Package (4) { 0x001DFFFF, 2, 0, 11 }, Package (4) { 0x001DFFFF, 3, 0, 10 },
                Package (4) { 0x001EFFFF, 0, 0, 10 }, Package (4) { 0x001EFFFF, 1, 0, 11 }, Package (4) { 0x001EFFFF, 2, 0, 10 }, Package (4) { 0x001EFFFF, 3, 0, 11 },
                Package (4) { 0x001FFFFF, 0, 0, 11 }, Package (4) { 0x001FFFFF, 1, 0, 10 }, Package (4) { 0x001FFFFF, 2, 0, 11 }, Package (4) { 0x001FFFFF, 3, 0, 10 }
            })

            Method (_PRT, 0, NotSerialized)
            {
                If (LEqual (PICM, 0x00))
                {
                    Return (PICP)
                }
                Return (APCP)
            }
        }
    }
}
