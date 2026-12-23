// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// J804 (MacBook Pro 14-inch, M6, T8152) gated Touch ID biometric SSDT
// (\_SB.MESA, ACPI\NTAS00B0): SEP post-office mailbox alias, SPI2 sensor bus,
// GPIO/PMGR alias, RO handoff region, and dart-sep SID 0 DMA arena.
//
// Installed by J804MediaAcpiDxe only when Aura's EL2 J8MEDCAP HVC confirms
// Touch ID Stage-2 pass-through, alias hooks, and dart-sep SID 0 arena
// translation are armed (J8MEDCAP bit 2). Strictly polled/HVC (no Interrupt).
//
DefinitionBlock ("", "SSDT", 2, "AURORA", "J804MES0", 1)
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
                // 0: SEP post-office mailbox alias (0xF70024000 + 0x4000 -> phys 0x28A710080)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000F70024000, 0x0000000F70027FFF, 0, 0x00004000)
                // 1: SPI2 controller (spi-1,spimc)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000331108000, 0x000000033110BFFF, 0, 0x00004000)
                // 2: Mesa GPIO/PMGR alias (+0x00 NUB pin 37, +0x04 AP pin 164, +0x08 ps_spi_p, +0x0C ps_spi2)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000F70028000, 0x0000000F7002BFFF, 0, 0x00004000)
                // 3: 64 KiB RO handoff region (struct j804_mesa_handoff + lpol + ibot)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadOnly, 0,
                    0x0000000F70014000, 0x0000000F70023FFF, 0, 0x00010000)
                // 4: 4 MiB NC SEP DMA arena (mapped in dart-sep SID 0 at DVA 0x10000004000)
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
