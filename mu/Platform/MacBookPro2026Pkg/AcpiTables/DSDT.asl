// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// J804 (MacBook Pro 14-inch, M6) windows profile DSDT, for Mu running at EL1
// under the EL2 carrier (aura WINDOWS=1 personality on T8152).
//
// Described: twelve CPUs in three ACPI0010 clusters with ACPI 6.5 CPPC v3,
// Borealis's native SMC hub SMCG (NTAS0052, polled 3-window ASCWrap-v8) and
// consumer devnodes BAT0 (NTAS0053), SMCS (AURA8155) + TZ00..TZ07 + LID0
// (PNP0C0D), PBTN (NTAS0054), and keyboard backlight KBL0 (NTAS0051), plus
// the internal SSD controller (NTAS2004, present only when J804_WINDOWS_ANS),
// COM0 (J804_WINDOWS_VUART), and the carrier's AHCI disk AHC0
// (J804_WINDOWS_AHCI).
//
// Deliberately NOT described, whatever a driver might want: speaker amps,
// i2c1, i2c3, AOP (AOPS / AURA8156), ADMAC, the hpm USB-PD port controllers,
// GPIO pin 0xca (193), the USB-C xHCI controllers, and anything that reaches
// the QSPI NVRAM (spi controller and NOR). usb-drd1's xHCI (D4,
// J804_WINDOWS_USB) is not in this table: it is the separate SSDT
// SsdtXhc1.asl, which J804XhciAcpiDxe installs only when the launcher's USB
// handshake is present. Nor is the carrier-admitted GPU (G0,
// J804_WINDOWS_GPU): \_SB.GPU0 is the SSDT template SsdtGpu0.asl, which
// J804GpuAcpiDxe patches from the carrier's handoff page and installs only
// with the launcher's GPU handshake. Nor is the carrier's input mailbox (I0,
// J804_WINDOWS_INPUT): \_SB.INP0 is the SSDT SsdtInp0.asl, which
// J804InputAcpiDxe installs only with the launcher's input handshake. Nor is
// the Apple N1 wireless bus (\_SB.N1PC, AURA8040): it is the separate SSDT
// SsdtN1.asl, which J804N1AcpiDxe installs only after validating
// /chosen/aura,windows-n1-v1 and the guarded EL2 census readbacks.
//
// Values shared with the carrier come from J804Windows.h.
//
#include <J804Windows.h>

#ifndef J804_WINDOWS_ANS
#define J804_WINDOWS_ANS 0
#endif
#ifndef J804_WINDOWS_SMC
#define J804_WINDOWS_SMC 1
#endif
#ifndef J804_WINDOWS_VUART
#define J804_WINDOWS_VUART 0
#endif
#ifndef J804_WINDOWS_AHCI
#define J804_WINDOWS_AHCI 0
#endif

DefinitionBlock ("", "DSDT", 2, "AURORA", "J804WIN", 1)
{
    Scope (\_SB)
    {
        //
        // Platform-wide OSPM capabilities: advertise CPPC (bit 5) and CPPC2 (bit 6)
        // so Windows acpi.sys / PPM binds to the _CPC tables on CPU0..CP11.
        //
        Method (_OSC, 4, NotSerialized)
        {
            CreateDWordField (Arg3, 0, STS0)
            CreateDWordField (Arg3, 4, CAP0)
            If ((Arg0 == ToUUID ("0811B06E-4A27-44F9-8D60-3CBBC22E7B48")))
            {
                If ((Arg1 == One))
                {
                    Local0 = (CAP0 & 0x00000060)
                    If ((Local0 != CAP0))
                    {
                        STS0 |= 0x10
                        CAP0 = Local0
                    }
                }
                Else
                {
                    STS0 |= 0x08
                }
            }
            Else
            {
                STS0 |= 0x04
            }
            Return (Arg3)
        }

        //
        // ACPI 6.5 CPPC v3 templates backed by the carrier's dynamic DVFS page at 0xF70000000
        // (Domain 0: ECPU0 972..2940 MHz at +0x000; Domain 1: PCPU0 1440..4788 MHz at +0x100).
        //
#define J804_CPPC_E \
        Name (_PSD, Package () { Package () { 5, 0, 0, 0xFC, 6 } }) \
        Name (_CPC, Package () { \
            23, \
            3, \
            2940, \
            2940, \
            972, \
            972, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 32, 0, 0xF70000000, 3) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 64, 0, 0xF70000008, 4) }, \
            ResourceTemplate () { Register (SystemMemory, 64, 0, 0xF70000010, 4) }, \
            ResourceTemplate () { Register (SystemMemory, 32, 0, 0xF70000018, 3) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            2940, \
            972, \
            2940 \
        })

#define J804_CPPC_P \
        Name (_PSD, Package () { Package () { 5, 0, 1, 0xFC, 6 } }) \
        Name (_CPC, Package () { \
            23, \
            3, \
            4788, \
            4788, \
            1440, \
            1440, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 32, 0, 0xF70000100, 3) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 64, 0, 0xF70000108, 4) }, \
            ResourceTemplate () { Register (SystemMemory, 64, 0, 0xF70000110, 4) }, \
            ResourceTemplate () { Register (SystemMemory, 32, 0, 0xF70000118, 3) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }, \
            4788, \
            1440, \
            4788 \
        })

        //
        // E cluster: ADT cpu0..cpu5, MPIDR 0x0..0x5.
        //
        Device (CLU0)
        {
            Name (_HID, "ACPI0010")
            Name (_UID, 0x100)
            Name (_STA, 0x0F)
            Device (CPU0)
            {
                Name (_HID, "ACPI0007")
                Name (_UID, 0)
                Name (_STA, 0x0F)
                J804_CPPC_E
            }
            Device (CPU1)
            {
                Name (_HID, "ACPI0007")
                Name (_UID, 1)
                Name (_STA, 0x0F)
                J804_CPPC_E
            }
            Device (CPU2)
            {
                Name (_HID, "ACPI0007")
                Name (_UID, 2)
                Name (_STA, 0x0F)
                J804_CPPC_E
            }
            Device (CPU3)
            {
                Name (_HID, "ACPI0007")
                Name (_UID, 3)
                Name (_STA, 0x0F)
                J804_CPPC_E
            }
            Device (CPU4)
            {
                Name (_HID, "ACPI0007")
                Name (_UID, 4)
                Name (_STA, 0x0F)
                J804_CPPC_E
            }
            Device (CPU5)
            {
                Name (_HID, "ACPI0007")
                Name (_UID, 5)
                Name (_STA, 0x0F)
                J804_CPPC_E
            }
        }

        //
        // P cluster: ADT cpu6 (the boot CPU) and cpu7, MPIDR 0x10100/0x10101.
        //
        Device (CLU1)
        {
            Name (_HID, "ACPI0010")
            Name (_UID, 0x101)
            Name (_STA, 0x0F)
            Device (CPU6)
            {
                Name (_HID, "ACPI0007")
                Name (_UID, 6)
                Name (_STA, 0x0F)
                J804_CPPC_P
            }
            Device (CPU7)
            {
                Name (_HID, "ACPI0007")
                Name (_UID, 7)
                Name (_STA, 0x0F)
                J804_CPPC_P
            }
        }

        //
        // M cluster: ADT cpu8..cpu11, MPIDR 0x40102..0x40105.
        //
        Device (CLU2)
        {
            Name (_HID, "ACPI0010")
            Name (_UID, 0x102)
            Name (_STA, 0x0F)
            Device (CPU8)
            {
                Name (_HID, "ACPI0007")
                Name (_UID, 8)
                Name (_STA, 0x0F)
                J804_CPPC_P
            }
            Device (CPU9)
            {
                Name (_HID, "ACPI0007")
                Name (_UID, 9)
                Name (_STA, 0x0F)
                J804_CPPC_P
            }
            Device (CP10)
            {
                Name (_HID, "ACPI0007")
                Name (_UID, 10)
                Name (_STA, 0x0F)
                J804_CPPC_P
            }
            Device (CP11)
            {
                Name (_HID, "ACPI0007")
                Name (_UID, 11)
                Name (_STA, 0x0F)
                J804_CPPC_P
            }
        }

        //
        // Borealis SMC GPIO / Transport Hub (ACPI\NTAS0052) -> AppleSmcGpio.sys.
        // T8152 (J804) iop,ascwrap-v8 3-window layout, strictly polled (no IRQ):
        //   0: ASC control/wrapper  0x30C600000..0x30C673FFF (0x74000)
        //   1: SMC SRAM             0x30DE00000..0x30DF1FFFF (0x120000)
        //   2: Post-office mailbox  0x30C710000..0x30C713FFF (0x4000; driver adds +0x80)
        //
        Device (SMCG)
        {
            Name (_HID, "NTAS0052")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x30C600000, 0x30C673FFF, 0, 0x74000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x30DE00000, 0x30DF1FFFF, 0, 0x120000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x30C710000, 0x30C713FFF, 0, 0x4000)
            })
        }

        //
        // Borealis SMC Battery (ACPI\NTAS0053) -> AppleSmcBattery.sys.
        // Resource-less by contract: reaches SMC exclusively via SMCG (NTAS0052).
        //
        Device (BAT0)
        {
            Name (_HID, "NTAS0053")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate () { })
            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,battery-index", 0 },
                    Package () { "ntasp,smc-transport-owner-hid", 0x52 },
                    Package () { "ntasp,smc-rtkit-endpoint", 0x20 },
                    Package () { "ntasp,battery-nominal-cell-mv", 3800 },
                    Package () { "ntasp,battery-poll-idle-ms", 30000 },
                    Package () { "ntasp,battery-poll-active-ms", 10000 },
                    Package () { "ntasp,battery-poll-low-ms", 5000 },
                    Package () { "ntasp,battery-interrupt-count", 0 },
                    Package () { "ntasp,battery-memory-windows", 0 },
                    Package () { "ntasp,battery-write-keys-allowed", 0 }
                }
            })
        }

        //
        // Borealis SMC Sensors Hub (ACPI\AURA8155) -> AppleSmcSensors.sys
        // plus OEM OperationRegion 0x80 backing TZ00..TZ07 and LID0.
        //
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

        //
        // Native ACPI Thermal Zones (TZ00..TZ07) -> WMI Thermal Sensors.
        //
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

        //
        // Native ACPI Lid Switch (PNP0C0D) backed by SMCS OperationRegion 0x80.
        //
        Device (LID0)
        {
            Name (_HID, EisaId ("PNP0C0D"))
            Name (_UID, Zero)
            Name (_STA, 0x0F)

            Method (_LID, 0, NotSerialized)
            {
                If (\_SB.SMCS.AVAL)
                {
                    Return (\_SB.SMCS.LIDS)
                }
                Return (One)
            }
        }

        //
        // Borealis SMC Power / Touch ID Button (ACPI\NTAS0054) -> AppleSmcButtons.sys.
        //
        Device (PBTN)
        {
            Name (_HID, "NTAS0054")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
        }

        //
        // Borealis Keyboard Backlight (ACPI\NTAS0051) -> AppleKbdBacklight.sys.
        //   0: fpwm0 register block  0x331040000..0x331043FFF (0x4000)
        //   1: PMGR PS_FPWM0         0x300700C40..0x300700C43 (0x4, exact 4-byte slot)
        //
        Device (KBL0)
        {
            Name (_HID, "NTAS0051")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x331040000, 0x331043FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x300700C40, 0x300700C43, 0, 0x4)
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
        }

        //
        // Internal SSD: ANS2 (ADT ans). Resource order as the J873 profile:
        // ASC, NVMe+NVMMU, SART v4, ANS mailbox page, PMGR page.
        //
        // Mailbox: the Linux-proven post-office window 3 at 0x316020300
        // (our t8152-j804.dts ans_mbox, IRQs 302/262; NVMe works with it
        // under Linux on J804). The page below is 0x316020000 and the driver
        // adds +0x300. This is NOT the J873 profile's 0x316010000 page and is
        // NOT taken from the live ADT: /arm-io/ans reg[2] maps
        // 0x316000000 + 0x1c000, which does not cover 0x316020300, and the
        // ADT post-office rule would give 0x316010300 instead (an
        // open question; unverified under Windows).
        //
        // NVMe interrupt: published GSIV 996, which the carrier must alias to
        // physical AIC 1349 (ADT ans interrupts[3]).
        //
        // Emitted only when the build sets J804_WINDOWS_ANS: M2 and M3 run
        // without any internal-storage driver, and the default DSDT names
        // none of the pages below.
        //
        // The last two resources are SHARED pages and are NOT a stage-2
        // mapping request (J804Windows.h, J804_ANS_*): the PMGR page holds
        // ps_spi_p (+0xd40) and ps_qspi (+0x1140) next to ps_ans (+0x8a0),
        // and the mailbox page holds the DCP mailbox at +0x500 (and other
        // coprocessors' post-office windows). The carrier must never map
        // either page; it traps them and passes through only ps_ans and the
        // 0x80-byte mailbox window at +0x300.
        //
#if J804_WINDOWS_ANS
        Device (ANS0)
        {
            Name (_HID, "NTAS2004")
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x321600000, 0x321673FFF, 0, 0x74000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x325CC0000, 0x325D1FFFF, 0, 0x60000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x325C50000, 0x325C5BFFF, 0, 0xC000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x316020000, 0x316023FFF, 0, 0x4000)
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x300700000, 0x300703FFF, 0, 0x4000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) {J804_GSIV_ANS}
            })
        }
#endif

#if J804_WINDOWS_VUART
        //
        // The carrier's virtual UART at the uart0 address (ADT uart0,
        // uart-1,samsung, 0x331200000). Only built when the carrier offers
        // it; the guest never reaches the physical block.
        //
        Device (COM0)
        {
            Name (_HID, "APPL8900")
            Name (_UID, Zero)
            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0x331200000, 0x331203FFF, 0, 0x4000)
            })
        }
#endif

#if J804_WINDOWS_AHCI
        //
        // D1: the carrier-emulated AHCI 1.3.1 HBA (one SATA port, a DRAM
        // disk; contract in J804Windows.h). _CLS 01/06/01 gives Windows
        // the compatible ID ACPI\CLS_0001&SUBCLS_0006&PI_01, which mshdc.inf
        // binds to the inbox storahci. The _HID is project-local. The ABAR
        // page is hooked by the carrier (never mapped) and the interrupt is
        // a purely virtual level SPI with no AIC line behind it. DMA is
        // cache coherent: the carrier copies through its cached map of
        // guest RAM. Only built with J804_WINDOWS_AHCI. _STA is a constant:
        // the launcher must refuse to start an AHCI FD (raw marker at FD
        // offset 0x110) without an attached disk, or Windows would bind
        // storahci to an ABAR the carrier does not hook. CarrierAhciDxe uses the
        // /chosen handshake to decide the same for UEFI.
        //
        Device (AHC0)
        {
            Name (_HID, "NTAS2010")
            Name (_UID, Zero)
            Name (_CLS, Package (0x03) { 0x01, 0x06, 0x01 })
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    J804_AHCI_BASE, 0xF40003FFF, 0, J804_AHCI_SIZE)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) {J804_GSIV_AHCI}
            })
        }
#endif

    }
}
