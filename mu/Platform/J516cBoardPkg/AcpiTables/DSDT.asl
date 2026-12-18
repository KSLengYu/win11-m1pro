/** @file
  Differentiated System Description Table for J516c (MacBook Pro 16-inch,
  M3 Max, 16 CPU cores, Mac15,9 / T6031).

  All MMIO apertures and interrupt numbers below come directly from the live
  macOS 27.2 J516c ADT (adt-collection live/27.2/t6031-j516c.txt) and match
  T6031FamilyPkg CSRT.aslc and Aura's hv_aic_aliases_t6031[].

  Note:
    * Processor containers (\_SB.DIE0.CL00..CL02.C000..C015) are emitted by
      T6031FamilyPkg/AcpiTables/Cpus.asl; do not duplicate them here.
    * PCI0 / MCFG describe /arm-io/apcie0 (port 0: BCM4388 Wi-Fi + Bluetooth;
      port 1: GL9755 SDXC), powered and routed by Aura's j516c-v1 PCIe handoff.
    * Internal NVMe (ANS0 / NTAS2003), Display (NTAS0070), DRT0 (NTAS0011),
      and Battery (BAT0 / NTAS0053) SSDTs are installed dynamically by
      AcpiPlatformDxe.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

#include <IndustryStandard/Acpi65.h>

DefinitionBlock ("DSDT.aml", "DSDT", 0x02, "Apple", "J516c", 0x6031)
{
    Scope (\_SB)
    {
        //
        // AcpiPlatformDxe sets AUSD for Aura's explicit no-USB policy, and sets
        // X0EN/X1EN/X2EN from live guest ADT presence (proxy port stays hidden).
        //
        Name (AUSD, Zero)
        Name (X0EN, Zero)
        Name (X1EN, Zero)
        Name (X2EN, Zero)

        //
        // PCI0 -- /arm-io/apcie0 (T6031 PCIe root complex).
        //   ADT reg[0]: ECAM 0x580000000 (size 0x10000000)
        //   ADT ranges:
        //     0x02000000 bus 0xC0000000 -> CPU 0x5C0000000 size 0x40000000 (_TRA 0x500000000)
        //     0x43000000 bus 0x5A0000000 -> CPU 0x5A0000000 size 0x20000000 (_TRA 0)
        //   Port 0 (00:00.0 -> bus 1): BCM4388 C0 Wi-Fi (14e4:4434) & Bluetooth (14e4:5f72)
        //   Port 1 (00:01.0 -> bus 2): Genesys Logic GL9755 SDXC (17a0:9755)
        //   MSI bank: AIC3 [1854, 1886) @ doorbell IOVA 0xFFFFF000
        //
        Device (PCI0)
        {
            Name (_HID, EISAID ("PNP0A08"))
            Name (_CID, EISAID ("PNP0A03"))
            Name (_SEG, Zero)
            Name (_BBN, Zero)
            Name (_UID, "PCI0")
            Name (_CCA, One)

            Method (_CBA, 0, NotSerialized)
            {
                Return (FixedPcdGet64 (PcdPciExpressBaseAddress))
            }

            Name (_CRS, ResourceTemplate ()
            {
                WordBusNumber (ResourceProducer, MinFixed, MaxFixed, PosDecode,
                    0, 0, 4, 0, 5)
                QWordMemory (ResourceProducer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0xC0000000, 0xFFFFFFFF, 0x500000000, 0x40000000)
                QWordMemory (ResourceProducer, PosDecode, MinFixed, MaxFixed,
                    Prefetchable, ReadWrite, 0,
                    0x00000005A0000000, 0x00000005BFFFFFFF, 0, 0x20000000)
            })

            Method (_STA)
            {
                Return (0x0F)
            }
        }

        //
        // XHC0 -- /arm-io/usb-drd0 (Type-C port 1, left-rear).
        //   ADT reg[0] = 0x702280000, size = 0x11800
        //   ADT interrupts[0] = 1362 -> published GSIV 997 via CSRT ALI2 & Aura
        // Kept disabled (_STA = 0) while Aura runs with usb=disabled so
        // USBXHCI does not probe an unpowered/unhanded-off controller.
        //
        Device (XHC0)
        {
            Name (_HID, "PNP0D15")
            Name (_UID, Zero)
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
                        0x0000000702280000,
                        0x00000007022917FF,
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

            Method (_STA)
            {
                If (AUSD)
                {
                    Return (Zero)
                }
                If (LNot (X0EN))
                {
                    Return (Zero)
                }
                Return (0x0F)
            }
        }

        //
        // XHC1 -- /arm-io/usb-drd1 (Type-C port 2, left-front).
        //   ADT reg[0] = 0xB02280000, size = 0x11800
        //   ADT interrupts[0] = 1390 -> published GSIV 995 via CSRT ALI2 & Aura
        // Enabled by AcpiPlatformDxe only when usb-drd1 survives in the guest
        // ADT (i.e. when Aura's debug proxy is not using ATC1).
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
                        0x0000000B02280000,
                        0x0000000B022917FF,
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

            Method (_STA)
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
        // XHC2 -- /arm-io/usb-drd2 (Type-C port 3, right side).
        //   ADT reg[0] = 0xF02280000, size = 0x11800
        //   ADT interrupts[0] = 1418 -> published GSIV 994 via CSRT ALI2 & Aura
        // Enabled by AcpiPlatformDxe only when usb-drd2 survives in the guest
        // ADT (i.e. when Aura's debug proxy is not using ATC2).
        //
        Device (XHC2)
        {
            Name (_HID, "PNP0D15")
            Name (_UID, 2)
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
                        0x0000000F02280000,
                        0x0000000F022917FF,
                        0,
                        0x0000000000011800
                        )
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)
                    {
                        994
                    }
                })
                Return (RBUF)
            }

            Method (_STA)
            {
                If (AUSD)
                {
                    Return (Zero)
                }
                If (LNot (X2EN))
                {
                    Return (Zero)
                }
                Return (0x0F)
            }
        }

        //
        // COM0 -- /arm-io/uart0 (Samsung S5L UART, trapped by Aura as VUART).
        //   ADT reg[0] = 0x191200000 (+0x200000000 arm-io) -> 0x391200000
        //   No Interrupt descriptor: AppleSerial is polled TX/RX and accepts
        //   zero interrupt resources, avoiding any PnP arbiter conflict.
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
                    0x0000000000000000,
                    0x0000000391200000,
                    0x0000000391200FFF,
                    0x0000000000000000,
                    0x0000000000001000
                    )
            })

            Method (_STA)
            {
                Return (0xF)
            }
        }
    }
}
