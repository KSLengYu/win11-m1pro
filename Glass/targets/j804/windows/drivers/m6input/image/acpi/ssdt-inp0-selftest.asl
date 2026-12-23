/* SPDX-License-Identifier: MIT */
/*
 * Self-test SSDT for QEMU virt (docs/IMAGE.md): the same INP0 /
 * NTAS2040 device the M6's Mu installs, but with no _CRS. With no memory
 * resource, m6input.sys enters self-test mode only when the throwaway
 * overlay's SYSTEM hive has Control\M6Input\SelfTest = 1 (set by the
 * selftest-prep job). Never used on the M6.
 */
DefinitionBlock ("", "SSDT", 2, "M6PROJ", "M6INPST", 0x00000001)
{
    Scope (\_SB)
    {
        Device (INP0)
        {
            Name (_HID, "NTAS2040")
            Name (_UID, Zero)
            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
