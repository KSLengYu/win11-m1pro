# Apple UART Serial Controller Driver

ARM64 KMDF scaffold for the Apple Silicon serial UART (`ACPI\NTAS0022`). This
is a bring-up skeleton, not a working serial driver: the portable wire-level
codec is host-tested and verified against its Aura source, but the KMDF
integration that would actually talk to hardware is stubbed and honestly
marked as such (see "Status" below).

## Provenance

`AppleUartCore.c`/`.h` are copied verbatim (MIT SPDX header and m1n1
provenance comments intact) from the host-testable seam at
`~/Developer/WindowsASi/src/apple-uart-core/`, itself ported from the
MIT-licensed Aura (inherited Asahi m1n1) drivers `repos/aura/src/uart.c` + `uart_regs.h` and
`dockchannel_uart.c`. No MMIO/UEFI/WDK dependency lives in the core module —
it is pure register bit-layout and arithmetic, so the same verified code can
back a Windows driver, an EFI bootloader console, or a firmware.

Two hardware variants are modeled, both by register offset only (no literal
base addresses — those come from ACPI/ADT at runtime):

- **s5l** (`/arm-io/uartN`): the Samsung-style debug UART. `ULCON`/`UCON`/
  `UFCON`/`UTRSTAT`/`UFSTAT`/`UTXH`/`URXH`/`UBRDIV`/`UFRACVAL` registers, a
  24 MHz reference clock, and the baud-divider identity
  `UBRDIV = ((clock/baud + 7) / 16) - 1` (realized baud
  `clock / (16 * (UBRDIV+1))`). Apple's default debug console is 1.5 Mbaud
  (divider 0).
- **dockchannel** (`/arm-io/dockchannel-uart`): T6050's actual boot console.
  A FIFO channel with `DATA_TX8`/`DATA_TX_FREE`/`DATA_RX8`/`DATA_RX_COUNT`
  words — TX has room when `DATA_TX_FREE != 0`, a byte is waiting when
  `DATA_RX_COUNT != 0`, and the received byte is `DATA_RX8 >> 8`. No baud
  divisor.

## What's modeled vs. left to the runtime

The core module is the pure integer codec only: register offsets and bit
layouts, the baud-divider identity (and its inverse, for verification), and
status decoders (`apple_uart_tx_ready`/`_tx_idle`/`_rx_ready`/
`_tx_fifo_count`/`_rx_fifo_count` for s5l; `apple_dockchannel_tx_ready`/
`_rx_ready`/`_rx_byte` for dockchannel). It fails closed (returns
`UINT32_MAX`) on an invalid baud rather than dividing by zero.

Left entirely to the runtime, and *not* implemented by this scaffold:

- the actual MMIO reads/writes;
- **which variant a given ACPI node is** — a bare `ACPI\NTAS0022` match does
  not distinguish s5l from dockchannel; that requires the real T6050
  ADT/firmware description;
- any transmit/receive timing, retry, or interrupt strategy — Aura itself
  only busy-polls at boot, so there is no timeout/backoff constant to port.

## Status: hardware-gated stubs (`NEEDS-HARDWARE`)

`AppleUart.c` implements real KMDF device creation, PnP/power callbacks, and
generic ACPI resource mapping (`MmMapIoSpaceEx` over the first
`CmResourceTypeMemory` descriptor `EvtDevicePrepareHardware` is handed — the
same pattern `AppleSpi3Diag` uses). Everything past that point requires
information this scaffold does not have and is explicitly marked
`// NEEDS-HARDWARE:` and left fail-closed:

- `AppleUartEvtD0Entry` does not program `UBRDIV`/`UCON`/`UFCON` or bring up
  the dockchannel FIFO; the device stays in an inert (`HardwareReady =
  FALSE`) state. Guessing the variant and issuing a real register write from
  that guess would violate this project's "never guess a hardware constant"
  rule.
- `AppleUartSetBaud`/`AppleUartTransmitByte` are reference implementations
  showing how the portable core's math and decoders wire to real registers,
  but are deliberately **not called** from any `Evt*` path for the same
  reason. Expect an unreferenced-function warning from a real WDK build
  until a validated bring-up sequence calls them.
- No `WDFINTERRUPT` is created; nothing here models an interrupt-driven
  RX/TX path.

The `.vcxproj`/`Build-Arm64.ps1` are well-formed and list every source file,
but **the KMDF build is unverified-on-host** — there is no WDK on macOS to
compile it. Only the portable `AppleUartCore` module is validated, via the
host tests below.

## Host tests

```sh
tests/run-host-tests.sh
```

Strict warnings (`-Wall -Wextra -Wpedantic -Wconversion -Werror`) for
`AppleUartCore.c`, repeated under Clang ASan/UBSan when Clang is available.
Pins the s5l baud-divider math (including the documented 115200/9600/750000/
1500000 cases and the fail-closed zero-baud case), `UTRSTAT`/`UFSTAT`
decoding, and the dockchannel tx-free/rx-count/rx-byte logic against the
Aura behavior.
