// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// J804 (MacBook Pro 14-inch, M6, T8152) Apple Neural Engine (H18, \_SB.ANE0,
// ACPI\AURA815A) SSDT for AppleAne.sys (WDDM 2.6 MCDM ComputeOnly NPU).
// Installed by J804MediaAcpiDxe only when Aura EL2 J8MEDCAP bit 4 is set.
//
DefinitionBlock ("SsdtAne0.aml", "SSDT", 2, "AURORA", "J804ANE0", 1)
{
    External (\_SB, DeviceObj)

    Scope (\_SB)
    {
        Device (ANE0)
        {
            Name (_HID, "AURA815A")
            Name (_UID, Zero)
            Name (_CCA, One)

            Name (_CRS, ResourceTemplate ()
            {
                // 0: H18 Neural Engine aperture (RVBAR, ASC, quad Gen3 DARTs, DAPF,
                //    scratch, doorbell, CE, telemetry; stops at 0x419970000, clear of pmgr-child)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000418000000, 0x000000041996FFFF, 0, 0x01970000)
                // 1: Aura EL2 read-only ANE handoff page ("J8NE")
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadOnly, 0,
                    0x0000000F7002C000, 0x0000000F7002FFFF, 0, 0x00004000)
                // 2: Aura EL2 counted post-office mailbox #12 alias (0x316020C00)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000F70034000, 0x0000000F70037FFF, 0, 0x00004000)
                // AIC line 788: primary H18 ANE engine IRQ (identity-mapped in Aura)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                {
                    788
                }
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,ane-soc-id", 0x8152 },
                    Package () { "ntasp,ane-type", 0x310 },
                    Package () { "ntasp,ane-hwx-subtype", 10 }
                }
            })

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
