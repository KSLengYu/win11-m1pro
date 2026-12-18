/** @file
  J813 (Mac17,3 / T8142 / M5) Mac Sensors ACPI Table.

  Publishes native Windows ACPI devices and thermal zones for all J813
  hardware sensors:
    - \_SB.SMCS (ACPI\AURA8155): AppleSmcSensors.sys hub (VHF HID Sensor
      Collection V2 for 8 SMC temperature sensors + 1 custom power/voltage/
      current telemetry sensor, plus ACPI OEM OperationRegion 0x80).
    - \_SB.TZ00 .. \_SB.TZ07: 8 native ACPI ThermalZones backed by SMCS
      OperationRegion 0x80 (WMI MSAcpi_ThermalZoneTemperature):
        TZ00: TVD0 (SoC Die)      TZ04: TH0T (NVMe SSD)
        TZ01: Tp00 (P-Cluster)    TZ05: TB0T (Battery)
        TZ02: Tg04 (GPU)          TZ06: TW0P (Wi-Fi / BT)
        TZ03: Ts0P (Palm Rest)    TZ07: TCHP (USB-C Charger)
    - \_SB.LID0 (PNP0C0D): Native ACPI Lid Switch backed by live SMC MSLD.
    - \_SB.PBTN (NTAS0054): AppleSmcButtons.sys power / Touch ID button.
    - \_SB.AOPS (ACPI\AURA8156): AppleAopSensors.sys hub driving the T8142
      AOP coprocessor + Setup Port + locked 4-level DART-AOP for live Hinge
      Angle (las), 3D Accelerometer (accel), 3D Gyrometer (gyro), 6-DOF
      Orientation Fusion (devmotion6), Ambient Light + CCT (als / VD6286),
      and AOP Board Temperature (als-temp).

  Provenance:
    Live J813 ADT (/arm-io/aop, /arm-io/dart-aop, /arm-io/aop-exclave-mailbox)
    Linux arch/arm64/boot/dts/apple/t8142-j813-audio.dtsi & t8142-j813.dts

  SPDX-License-Identifier: MIT
**/

DefinitionBlock ("SENS.aml", "SSDT", 2, "AURORA", "J813SENS", 0x00000001)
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
                TMP0, 32,   // 0x00: TVD0 SoC Die (tenths of Kelvin)
                TMP1, 32,   // 0x04: Tp00 P-Cluster
                TMP2, 32,   // 0x08: Tg04 GPU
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

        /* ==============================================================
         * SMC Power / Touch ID Button (NTAS0054) -> AppleSmcButtons.sys
         * ============================================================== */
        Device (PBTN)
        {
            Name (_HID, "NTAS0054")
            Name (_UID, Zero)
            Name (_CCA, One)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }

        /* ==============================================================
         * AOP Coprocessor Sensors Hub (ACPI\AURA8156) -> AppleAopSensors.sys
         * ============================================================== */
        Device (AOPS)
        {
            Name (_HID, "AURA8156")
            Name (_UID, Zero)
            Name (_CCA, One)

#ifdef NTASI_J813_AUDIO
            /* AUDIO.asl's AppleAopAudio owns the AOP; sensors are brokered over it. */
            Name (_CRS, ResourceTemplate ()
            {
            })
#else
            Name (_CRS, ResourceTemplate ()
            {
                // 0: AOP ASC + RTKit Mailbox (+0x8000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000390600000, 0x000000039060BFFF, 0, 0x0000C000)
                // 1: AOP SRAM
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000390C00000, 0x0000000390DDFFFF, 0, 0x001E0000)
                // 2: DART-AOP (rev 0x204, locked 4-level 42-bit)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x0000000390FC0000, 0x0000000390FCBFFF, 0, 0x0000C000)
                // 3: AOP Setup Port Mailbox (aop-exclave-mailbox, untranslated)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x00000003D067C000, 0x00000003D067FFFF, 0, 0x00004000)
            })
#endif

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
