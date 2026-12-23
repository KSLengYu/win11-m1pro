DefinitionBlock ("PBTN.aml", "SSDT", 0x02, "Apple", "J316PBTN", 0x00000001)
{
    Scope (\_SB)
    {
        Device (PBTN)
        {
            Name (_HID, "NTAS0054")
            Name (_UID, Zero)
            Name (_CRS, ResourceTemplate () { })
            Method (_STA)
            {
                Return (0x0F)
            }
        }
    }
}
