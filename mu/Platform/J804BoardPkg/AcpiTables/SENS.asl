/** @file
  J804 (T8152 / Apple M6) SMC Sensors Hub (ACPI\AURA8155), Thermal Zones
  (TZ00..TZ07), Lid Switch (PNP0C0D), and Power/Touch ID Button (ACPI\NTAS0054).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

DefinitionBlock ("SENS.aml", "SSDT", 0x02, "AURORA", "J804SENS", 0x00000001)
{
    Scope (\_SB)
    {
        Device (SMCS)
        {
            Name (_HID, "AURA8155")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (AVAL, Zero)

            OperationRegion (SMCR, 0x80, 0x00, 0x100)
            Field (SMCR, DWordAcc, NoLock, Preserve)
            {
                TMP0, 32,   // 0x00: TVD0 SoC Die (tenths of Kelvin)
                TMP1, 32,   // 0x04: Tp00 P-Cluster
                TMP2, 32,   // 0x08: Tg04 Graphics
                TMP3, 32,   // 0x0C: Ts0P Palm Rest
                TMP4, 32,   // 0x10: TH0T NVMe SSD
                TMP5, 32,   // 0x14: TB0T Battery
                TMP6, 32,   // 0x18: TW0P Wi-Fi/BT
                TMP7, 32,   // 0x1C: TCHP Charger
                LIDS, 32,   // 0x20: Lid Open (1=open, 0=closed)
                PWRM, 32,   // 0x24: System Power (mW)
                TPRS, 32    // 0x28: Thermal Pressure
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
        }

        ThermalZone (TZ00)
        {
            Name (_CRT, 3782) Name (_PSV, 3682) Name (_TC1, 1) Name (_TC2, 5) Name (_TSP, 100) Name (_TZP, 30)
            Method (_TMP, 0, NotSerialized) { If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.TMP0) } Return (3002) }
        }
        ThermalZone (TZ01)
        {
            Name (_CRT, 3782) Name (_PSV, 3682) Name (_TC1, 1) Name (_TC2, 5) Name (_TSP, 100) Name (_TZP, 30)
            Method (_TMP, 0, NotSerialized) { If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.TMP1) } Return (3002) }
        }
        ThermalZone (TZ02)
        {
            Name (_CRT, 3782) Name (_PSV, 3682) Name (_TC1, 1) Name (_TC2, 5) Name (_TSP, 100) Name (_TZP, 30)
            Method (_TMP, 0, NotSerialized) { If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.TMP2) } Return (3002) }
        }
        ThermalZone (TZ03)
        {
            Name (_CRT, 3782) Name (_PSV, 3682) Name (_TC1, 1) Name (_TC2, 5) Name (_TSP, 100) Name (_TZP, 30)
            Method (_TMP, 0, NotSerialized) { If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.TMP3) } Return (3002) }
        }
        ThermalZone (TZ04)
        {
            Name (_CRT, 3782) Name (_PSV, 3682) Name (_TC1, 1) Name (_TC2, 5) Name (_TSP, 100) Name (_TZP, 30)
            Method (_TMP, 0, NotSerialized) { If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.TMP4) } Return (3002) }
        }
        ThermalZone (TZ05)
        {
            Name (_CRT, 3782) Name (_PSV, 3682) Name (_TC1, 1) Name (_TC2, 5) Name (_TSP, 100) Name (_TZP, 30)
            Method (_TMP, 0, NotSerialized) { If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.TMP5) } Return (3002) }
        }
        ThermalZone (TZ06)
        {
            Name (_CRT, 3782) Name (_PSV, 3682) Name (_TC1, 1) Name (_TC2, 5) Name (_TSP, 100) Name (_TZP, 30)
            Method (_TMP, 0, NotSerialized) { If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.TMP6) } Return (3002) }
        }
        ThermalZone (TZ07)
        {
            Name (_CRT, 3782) Name (_PSV, 3682) Name (_TC1, 1) Name (_TC2, 5) Name (_TSP, 100) Name (_TZP, 30)
            Method (_TMP, 0, NotSerialized) { If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.TMP7) } Return (3002) }
        }

        Device (LID0)
        {
            Name (_HID, EisaId ("PNP0C0D"))
            Name (_UID, Zero)
            Name (_STA, 0x0F)
            Method (_LID, 0, NotSerialized)
            {
                If (\_SB.SMCS.AVAL) { Return (\_SB.SMCS.LIDS) }
                Return (One)
            }
        }

        Device (PBTN)
        {
            Name (_HID, "NTAS0054")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
        }
    }
}
