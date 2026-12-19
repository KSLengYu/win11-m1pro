<!-- SPDX-License-Identifier: MIT -->
# The guest-visible input device (contract v1.0)

The J804 carrier emulates one input device for its Windows guest. This file
is the contract between the carrier, Mu's SSDT and `m6input.sys`.
`driver/src/m6in_regs.h` is its machine-readable form.

## ACPI

Mu installs an SSDT with one device only when the carrier's launcher has
attached the input service and published its handshake:

```asl
Device (INP0)
{
    Name (_HID, "NTAS2040")
    Name (_UID, Zero)
    Name (_CCA, One)
    Name (_STA, 0x0F)
    Name (_CRS, ResourceTemplate () {
        QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed, NonCacheable, ReadWrite,
            0, 0xF50000000, 0xF50003FFF, 0, 0x4000)
        Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 991 }
    })
}
```

There are no `_PSx`, `_PRW` or `_S0W` methods and no D-states. Mu never
touches the page. The handshake is the `/chosen/aura,windows-input-v1`
property (24 bytes: base, size, GSIV, feature mask, version 1); Mu refuses
the SSDT when the property is missing or malformed.

`NTAS2040` sits in the `NTAS` namespace that other Apple Silicon Windows
work also uses. It is not used by any driver in this repository; the
reservation should be agreed before the ID ships beyond J804.

## MMIO page

IPA `0xF50000000`, 16 KiB. Every access traps to the carrier. Only 32- and
64-bit aligned single-register accesses are valid (ESR.ISV = 1: no LDP/STP,
no writeback addressing); anything else is read-as-zero/write-ignored and
logged once. Offsets `0x200`-`0x3FFF` are RAZ/WI.

| Off | Name | Access | Meaning |
|---|---|---|---|
| 0x000 | ID | RO | `0x4E49364D` ("M6IN") |
| 0x004 | VERSION | RO | major << 16 \| minor; the driver refuses major != 1 |
| 0x008 | FEATURES | RO | bit 0 keyboard (report ID 1), 1 absolute pointer (ID 2), 2 relative pointer (ID 3), 3 consumer (ID 4), 4 precision touchpad (reserved); bits 16-18 live sources: host feed, internal keyboard, trackpad |
| 0x00C | CTRL | RW | bit 0 ENABLE (the driver is ready; the carrier queues reports), bit 1 IRQ_EN, bit 2 PTP_MODE (reserved), bit 31 RESET (flush the queue, re-emit current state). ENABLE 1 to 0 flushes the queue |
| 0x010 | STATUS | RO | bit 0 PENDING (queue not empty), bit 1 OVERFLOW (sticky until RESET), bits 16-31 queue depth |
| 0x014 | IRQ_STATUS | RO | bit 0 = the line level |
| 0x018 | SEQ | RO | sequence number of the latched report |
| 0x01C | DROPPED | RO | reports dropped or coalesced since ENABLE |
| 0x020 | POP | WO | write 1: retire the latched report, latch the next |
| 0x024 | REPORT_LEN | RO | bits 7:0 length (0 = nothing latched, at most 64), bits 15:8 report ID |
| 0x040 | OUT_LEN | WO | bits 7:0 length, bits 15:8 report ID, bit 31 FEATURE; the write submits OUT_DATA |
| 0x080 | OUT_DATA | WO | 64 bytes: output or feature report (keyboard LEDs) |
| 0x100 | REPORT | RO | 64 bytes: the latched input report, byte 0 = report ID |
| 0x180 | STATS | RO | 64 bytes of counters (host frames ok/bad, MTP reports, queue high water) |

Queue (carrier side): 256 entries. On overflow the oldest pointer report is
dropped first; when only keyboard and consumer reports are queued, the tail
is replaced by the current merged state and OVERFLOW/DROPPED count it.
Every report carries full state, so a dropped intermediate report never
leaves a key down. A press and release that both fall inside one coalesced
window is lost (counted). On ENABLE 0 to 1, RESET, guest reset and carrier
exit the carrier emits one current-state report per collection; at exit it
emits all-up.

## Interrupt

GSIV 991, level, active high, purely virtual:
`line = ENABLE && IRQ_EN && PENDING`. The driver's ISR clears IRQ_EN (which
drops the line) and queues a DPC. The DPC pairs latched reports with pended
`IOCTL_HID_READ_REPORT` requests and re-arms IRQ_EN only while reads wait,
so undelivered reports wait in the carrier, not in Windows.

## Reports

Report IDs are always present; lengths include the ID byte.

| ID | Collection | In | Out | Bound by |
|---|---|---|---|---|
| 1 | keyboard: 8 modifier bits + a 160-bit usage bitmap (usages 0x00-0x9F, no rollover limit) | 22 | 2 (5 LED bits) | kbdhid |
| 2 | absolute pointer: 5 buttons, X/Y 0-32767 over the primary display, wheel, AC Pan | 8 | - | mouhid |
| 3 | relative pointer: 5 buttons, X/Y 16-bit relative, wheel, AC Pan | 8 | - | mouhid |
| 4 | consumer control: one 16-bit usage (0 = released) | 3 | - | HID consumer |

The descriptor is generated in `driver/src/m6in_core.c` and checked byte by
byte in `driver/tests/test_core.c`. Sources are merged by the carrier: the
keyboard report is the bitwise OR of the host and internal keyboard states;
pointer reports keep their source's ID (host absolute to 2, host relative
and trackpad to 3).

## Self-test mode (QEMU only)

When the device has no memory resource and
`HKLM\SYSTEM\CurrentControlSet\Control\M6Input\SelfTest = 1`, the driver
touches no MMIO and feeds a fixed script from a 50 ms timer (a pointer
square, a relative nudge, Caps Lock on and off, a Shift tap; 30 cycles of
4 s). Counters go to the device's `Device Parameters` key. Only the
throwaway self-test overlay carries the switch (`docs/IMAGE.md`).
