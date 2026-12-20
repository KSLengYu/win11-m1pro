DefinitionBlock ("KBL.aml", "SSDT", 0x02, "Apple", "J316KBL", 0x00000001)
{
    Scope (\_SB)
    {
        Device (KBL0)
        {
            Name (_HID, "NTAS0051")
            Name (_UID, Zero)
            Name (_CCA, One)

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
                    0x000000039B030000,
                    0x000000039B033FFF,
                    0x0000000000000000,
                    0x0000000000004000
                    )
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x000000028E580190,
                    0x000000028E580193,
                    0x0000000000000000,
                    0x0000000000000004
                    )
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x000000028E580180,
                    0x000000028E580183,
                    0x0000000000000000,
                    0x0000000000000004
                    )
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,kbl-pwm-clock-hz", 24000000 },
                    Package () { "ntasp,kbl-pwm-period-ns", 40000 },
                    Package () { "ntasp,kbl-max-brightness", 255 },
                    Package () { "ntasp,preboot-owner", "none" },
                    Package () { "ntasp,preboot-handoff-required", Zero }
                }
            })

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
