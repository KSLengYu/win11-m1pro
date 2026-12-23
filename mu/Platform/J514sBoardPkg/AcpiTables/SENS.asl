/** @file
  J514s (Mac15,6 / T6030 / M3 Pro) Mac Sensors ACPI Table.

  Publishes native Windows ACPI devices and thermal zones for J514s hardware
  sensors (parity with J516cBoardPkg/AcpiTables/SENS.asl):
    - \_SB.SMCS (ACPI\AURA8155): AppleSmcSensors.sys hub + OperationRegion 0x80
    - \_SB.TZ00 .. \_SB.TZ07: 8 native ACPI ThermalZones
    - \_SB.LID0 (PNP0C0D): Native ACPI Lid Switch backed by SMC MSLD
    - \_SB.AOPS (ACPI\AURA8156): AppleAopSensors.sys hub for T6030 AOP + DART-AOP

  Provenance: live J514s macOS 27.3 ADT (/arm-io/aop, /arm-io/dart-aop).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: MIT
**/

DefinitionBlock ("SENS.aml", "SSDT", 2, "AURORA", "J514SENS", 0x00000001)
{
    Scope (\_SB)
    {
        Device (SMCS)
        {
            Name (_HID, "AURA8155")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (AVAL, Zero)

            OperationRegion (SMCR, 0x80, 0x00, 0x100)
            Field (SMCR, DWordAcc, NoLock, Preserve)
            {
                TMP0, 32,
                TMP1, 32,
                TMP2, 32,
                TMP3, 32,
                TMP4, 32,
                TMP5, 32,
                TMP6, 32,
                TMP7, 32,
                LIDS, 32,
                PWRM, 32,
                TPRS, 32
            }

            Method (_REG, 2, NotSerialized)
            {
                If (LEqual (Arg0, 0x80))
                {
                    Store (Arg1, AVAL)
                }
            }

            Method (NTFY, 0, NotSerialized)
            {
                If (AVAL)
                {
                    Notify (\_SB.TZ00, 0x80)
                    Notify (\_SB.TZ01, 0x80)
                    Notify (\_SB.TZ02, 0x80)
                    Notify (\_SB.TZ03, 0x80)
                    Notify (\_SB.TZ04, 0x80)
                    Notify (\_SB.TZ05, 0x80)
                    Notify (\_SB.TZ06, 0x80)
                    Notify (\_SB.TZ07, 0x80)
                    Notify (\_SB.LID0, 0x80)
                }
            }

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }

        ThermalZone (TZ00)
        {
            Name (_CRT, 3782)
            Name (_PSV, 3682)
            Name (_TC1, 1)
            Name (_TC2, 5)
            Name (_TSP, 100)
            Name (_TZP, 30)
            Method (_TMP, 0, NotSerialized)
            {
                If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.TMP0) }
                Return (3002)
            }
        }

        ThermalZone (TZ01)
        {
            Name (_CRT, 3782)
            Name (_PSV, 3682)
            Name (_TC1, 1)
            Name (_TC2, 5)
            Name (_TSP, 100)
            Name (_TZP, 30)
            Method (_TMP, 0, NotSerialized)
            {
                If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.TMP1) }
                Return (3002)
            }
        }

        ThermalZone (TZ02)
        {
            Name (_CRT, 3782)
            Name (_PSV, 3682)
            Name (_TC1, 1)
            Name (_TC2, 5)
            Name (_TSP, 100)
            Name (_TZP, 30)
            Method (_TMP, 0, NotSerialized)
            {
                If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.TMP2) }
                Return (3002)
            }
        }

        ThermalZone (TZ03)
        {
            Name (_CRT, 3782)
            Name (_PSV, 3682)
            Name (_TC1, 1)
            Name (_TC2, 5)
            Name (_TSP, 100)
            Name (_TZP, 30)
            Method (_TMP, 0, NotSerialized)
            {
                If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.TMP3) }
                Return (3002)
            }
        }

        ThermalZone (TZ04)
        {
            Name (_CRT, 3782)
            Name (_PSV, 3682)
            Name (_TC1, 1)
            Name (_TC2, 5)
            Name (_TSP, 100)
            Name (_TZP, 30)
            Method (_TMP, 0, NotSerialized)
            {
                If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.TMP4) }
                Return (3002)
            }
        }

        ThermalZone (TZ05)
        {
            Name (_CRT, 3782)
            Name (_PSV, 3682)
            Name (_TC1, 1)
            Name (_TC2, 5)
            Name (_TSP, 100)
            Name (_TZP, 30)
            Method (_TMP, 0, NotSerialized)
            {
                If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.TMP5) }
                Return (3002)
            }
        }

        ThermalZone (TZ06)
        {
            Name (_CRT, 3782)
            Name (_PSV, 3682)
            Name (_TC1, 1)
            Name (_TC2, 5)
            Name (_TSP, 100)
            Name (_TZP, 30)
            Method (_TMP, 0, NotSerialized)
            {
                If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.TMP6) }
                Return (3002)
            }
        }

        ThermalZone (TZ07)
        {
            Name (_CRT, 3782)
            Name (_PSV, 3682)
            Name (_TC1, 1)
            Name (_TC2, 5)
            Name (_TSP, 100)
            Name (_TZP, 30)
            Method (_TMP, 0, NotSerialized)
            {
                If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.TMP7) }
                Return (3002)
            }
        }

        Device (LID0)
        {
            Name (_HID, EisaId ("PNP0C0D"))
            Name (_UID, Zero)

            Method (_LID, 0, NotSerialized)
            {
                If (\_SB.SMCS.AVAL)
                {
                    Return (\_SB.SMCS.LIDS)
                }
                Return (One)
            }

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }

        Device (AOPS)
        {
            Name (_HID, "AURA8156")
            Name (_UID, Zero)
            Name (_CCA, One)

            Name (_CRS, ResourceTemplate ()
            {
                // 0: AOP ASC + RTKit Mailbox (+0x8000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000374400000, 0x000000037440BFFF, 0, 0x0000C000)
                // 1: AOP SRAM (0x1E0000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000374C00000, 0x0000000374DDFFFF, 0, 0x001E0000)
                // 2: DART-AOP (dart,t8110, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000374818000, 0x000000037481BFFF, 0, 0x00004000)
            })

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
