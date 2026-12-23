/** @file
  J313 (MacBookAir10,1 / T8103 / M1) Mac Sensors ACPI Table.

  Publishes native Windows ACPI devices and thermal zones for J313
  hardware sensors (parity with J516cBoardPkg and J813BoardPkg):
    - \_SB.SMCS (ACPI\AURA8155): AppleSmcSensors.sys hub (VHF HID Sensor
      Collection V2 for 8 SMC temperature sensors + 1 custom power/voltage/
      current telemetry sensor, plus ACPI OEM OperationRegion 0x80).
    - \_SB.TZ00 .. \_SB.TZ07: 8 native ACPI ThermalZones backed by SMCS
      OperationRegion 0x80 (WMI MSAcpi_ThermalZoneTemperature).
    - \_SB.LID0 (PNP0C0D): Native ACPI Lid Switch backed by live SMC MSLD.

  SPDX-License-Identifier: MIT
**/

DefinitionBlock ("SENS.aml", "SSDT", 2, "AURORA", "J313SENS", 0x00000001)
{
    Scope (\_SB)
    {
        /* ==============================================================
         * SMC Sensors Hub (ACPI\AURA8155) + OEM OperationRegion 0x80
         * ============================================================== */
        Device (SMCS)
        {
            Name (_HID, "AURA8155")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (AVAL, Zero)

            OperationRegion (SMCR, 0x80, 0x00, 0x100)
            Field (SMCR, DWordAcc, NoLock, Preserve)
            {
                TMP0, 32,   // 0x00: SoC Die (tenths of Kelvin)
                TMP1, 32,   // 0x04: CPU P-Cluster
                TMP2, 32,   // 0x08: GPU Die
                TMP3, 32,   // 0x0C: Chassis Skin / Aux
                TMP4, 32,   // 0x10: NVMe SSD (TH0x)
                TMP5, 32,   // 0x14: Battery (TB0T)
                TMP6, 32,   // 0x18: Wi-Fi/BT (TW0P)
                TMP7, 32,   // 0x1C: Charger IC (TCHP)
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

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }

        /* ==============================================================
         * Native ACPI Thermal Zones (TZ00..TZ07) -> WMI Thermal Sensors
         * ============================================================== */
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

        /* ==============================================================
         * Native ACPI Lid Switch (PNP0C0D) -> Windows ACPI Lid
         * ============================================================== */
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
    }
}
