// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// J804 (MacBook Pro 14-inch, M6, T8152) PCIe Root Bridge (\_SB.PCI0) for the
// Genesys Logic GL9755 SDXC card reader (apcie port 2).
//
// Backed by Aura EL2's synthetic bus-0 ECAM hook at 0xF90000000 (00:00.0 ->
// physical 02:00.0) and a 1 MiB BAR window above N1's reservation
// (bus 0x81000000..0x810FFFFF, CPU 0xB81000000..0xB810FFFFF).
// Installed by J804MediaAcpiDxe only when Aura EL2 J8MEDCAP bit 3 is set.
//
DefinitionBlock ("SsdtPci0.aml", "SSDT", 2, "AURORA", "J804SDXC", 1)
{
    External (\_SB, DeviceObj)

    Scope (\_SB)
    {
        Device (PCI0)
        {
            Name (_HID, EISAID ("PNP0A08"))
            Name (_CID, EISAID ("PNP0A03"))
            Name (_SEG, Zero)
            Name (_BBN, Zero)
            Name (_UID, Zero)
            Name (_CCA, One)

            Method (_CBA, 0, NotSerialized)
            {
                Return (0x0000000F90000000)
            }

            Name (_CRS, ResourceTemplate ()
            {
                WordBusNumber (ResourceProducer, MinFixed, MaxFixed, PosDecode,
                    0, 0, 0, 0, 1)
                QWordMemory (ResourceProducer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000081000000, 0x00000000810FFFFF,
                    0x0000000B00000000, 0x0000000000100000)
            })

            Name (_PRT, Package ()
            {
                Package () { 0x0000FFFF, 0, 0, 136 },
                Package () { 0x0000FFFF, 1, 0, 137 },
                Package () { 0x0000FFFF, 2, 0, 138 },
                Package () { 0x0000FFFF, 3, 0, 139 }
            })

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
