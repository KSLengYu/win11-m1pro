// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// J804 (MacBook Pro 14-inch, M6, T8152) Touch ID biometric SSDT
// (\_SB.MESA, ACPI\NTAS00B0). Gated in AcpiPlatformDxe by J8MEDCAP bit 2.
//
DefinitionBlock ("MESA.aml", "SSDT", 2, "AURORA", "J804MES0", 1)
{
    Scope (\_SB)
    {
        Device (MESA)
        {
            Name (_HID, "NTAS00B0")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)

            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000F70024000, 0x0000000F70027FFF, 0, 0x00004000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000331108000, 0x000000033110BFFF, 0, 0x00004000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000F70028000, 0x0000000F7002BFFF, 0, 0x00004000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadOnly, 0,
                    0x0000000F70014000, 0x0000000F70023FFF, 0, 0x00010000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000F81000000, 0x0000000F813FFFFF, 0, 0x00400000)
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,soc", "t8152" },
                    Package () { "ntasp,board", "j804" }
                }
            })
        }
    }
}
