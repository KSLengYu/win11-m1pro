/** @file
  J815 (T8142 / 15-inch M5 MacBook Air) Touch ID device for AppleMesaBio.

  AppleMesaBio's J804 backend (ACPI\NTAS00B0) takes J804's five windows. All
  but SPI2 are Aura's (src/hv/windows/hv_sep_j804.c), which maps them only when
  built with WINDOWS_TOUCHID=1; build this table in only with that Aura
  (NTASI_J813_TOUCHID=TRUE). Polled, no interrupt.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifdef NTASI_J813_TOUCHID
DefinitionBlock ("MESA.aml", "SSDT", 0x02, "Apple", "J815MESA", 0x00000001)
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
                // 0: SEP mailbox, as J804's post office (Aura emulates it on the ASC v4 mailbox)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000F70024000, 0x0000000F70027FFF, 0, 0x00004000)
                // 1: SPI2 controller (spi-1,spimc)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000003A5108000, 0x00000003A510BFFF, 0, 0x00004000)
                // 2: Mesa GPIO/PMGR alias (+0x00 NUB pin 36, +0x04 AP pin 200, +0x08 ps_spi_p, +0x0C ps_spi2)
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
                    Package () { "ntasp,soc", "t8142" },
                    Package () { "ntasp,board", "j815" }
                }
            })
        }
    }
}
#else
DefinitionBlock ("MESA.aml", "SSDT", 0x02, "Apple", "J815MESA", 0x00000001)
{
}
#endif
