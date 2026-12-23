/*
 * Copyright (c) 2026 Aurora Silicon
 */

/** @file
  J516c MTP/DockChannel input transport ACPI device (NTAS0050).

  Addresses measured directly from live macOS 27.2 J516c ADT
  (arm-io bus_addr 0 -> parent_addr +0x200000000):

    /arm-io/dockchannel-mtp   reg[1] 0x2ACB14000  irq/status (0x1000)
                              reg[2] 0x2ACB30000  remote FIFO-1 config (0x1000)
                              reg[3] 0x2ACB34000  remote FIFO-1 data (0x1000)
                              fifo-size = 2048 (0x800)
                              interrupts = <676>  (< 1020, identity mapped)
    /arm-io/mtp               reg[0] 0x2AC400000/+0x6C000  ASC wrap
                              mailbox at +0x8000 -> 0x2AC408000
    /arm-io/dart-mtp          reg[0] 0x2AC808000/+0x4000
                              interrupts = <675>  (fault line)
    /arm-io/dart-mtp/mapper-mtp  reg = 1 (DART stream ID 1)

  As on J813, _CRS deliberately declares no GpioIo connections against
  \_SB.SMCG so Windows PnP does not park MTP0 on CM_PROB_WAITING_ON_DEPENDENCY
  (problem=51); AppleMtpHid requires only the memory windows and interrupt.

  Copyright (c) Apple Silicon NT Drivers contributors
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

DefinitionBlock ("MTP.aml", "SSDT", 0x02, "Apple", "J516MTP", 0x00000001)
{
    Scope (\_SB)
    {
        Device (MTP0)
        {
            Name (_HID, "NTAS0050")
            Name (_UID, Zero)
            Name (_CCA, One)

            //
            // Ordering matches AppleMtpEvtPrepareHardware:
            //   0: parent interrupt/status registers
            //   1: remote FIFO-1 configuration window
            //   2: remote FIFO-1 data window
            //   3: multitouch firmware staging window (DART bus 0x1800000,
            //      backed by reserved CPU carveout 0x10100000000, 1 MiB)
            //   4: physical AIC line 676 (identity mapped)
            //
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
                    0x00000002ACB14000,
                    0x00000002ACB14FFF,
                    0x0000000000000000,
                    0x0000000000001000
                    )
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x00000002ACB30000,
                    0x00000002ACB30FFF,
                    0x0000000000000000,
                    0x0000000000001000
                    )
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x00000002ACB34000,
                    0x00000002ACB34FFF,
                    0x0000000000000000,
                    0x0000000000001000
                    )
                QWordMemory (
                    ResourceConsumer,
                    PosDecode,
                    MinFixed,
                    MaxFixed,
                    NonCacheable,
                    ReadWrite,
                    0x0000000000000000,
                    0x0000000001800000,
                    0x00000000018FFFFF,
                    0x00000100FE800000,
                    0x0000000000100000
                    )
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)
                {
                    676
                }
            })

            Name (_DSD, Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "ntasp,dockchannel-fifo-index", One },
                    Package () { "ntasp,dockchannel-fifo-size", 0x800 },
                    Package () { "ntasp,mtp-asc-base", 0x00000002AC400000 },
                    Package () { "ntasp,mtp-asc-size", 0x4000 },
                    Package () { "ntasp,mtp-mailbox-base", 0x00000002AC408000 },
                    Package () { "ntasp,mtp-mailbox-size", 0x4000 },
                    Package () { "ntasp,mtp-dart-base", 0x00000002AC808000 },
                    Package () { "ntasp,mtp-dart-size", 0x4000 },
                    Package () { "ntasp,mtp-dart-stream-id", One },
                    Package () { "ntasp,mtp-dart-fault-gsiv", 675 },
                    Package () { "ntasp,mtp-afe-reset-gpio", 25 },
                    Package () { "ntasp,mtp-stm-reset-gpio", 26 },
                    Package () { "ntasp,mtp-firmware-name", "apple/tpmtfw-j516c.bin" },
                    Package () { "ntasp,mtp-fw-staging-dva", 0x0000000001800000 },
                    Package () { "ntasp,mtp-fw-staging-phys", 0x0000010100000000 },
                    Package () { "ntasp,mtp-fw-staging-size", 0x100000 },
                    Package () { "ntasp,preboot-owner", "m1n1" },
                    Package () { "ntasp,preboot-handoff-required", One }
                }
            })

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
    }
}
