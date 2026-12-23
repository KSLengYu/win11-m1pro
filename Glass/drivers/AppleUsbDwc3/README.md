# Apple USB DWC3 Controller Driver

ARM64 KMDF scaffold for the Apple/Synopsys DWC3 dual-role USB controller
(`ACPI\NTAS0040`). This is a **scaffold, not a working USB controller
driver**: the portable register contract is ported and host-tested, but the
KMDF integration that would actually bring hardware up is honestly stubbed
where the source material runs out.

## Layout

- **`AppleUsbDwc3Core.c` / `AppleUsbDwc3Core.h`** — the portable seam, copied
  **verbatim** from `~/Developer/WindowsASi/src/apple-usb-dwc3-core/
  apple_usb_dwc3.{c,h}` (only the file names and the self-include changed;
  every identifier, comment, and the MIT SPDX header are untouched). Ported
  from the MIT-licensed Aura (inherited Asahi m1n1) driver (`repos/aura/src/usb_dwc3.c`,
  `usb_dwc3_regs.h`, `usb.c`, `kboot_atc.c`). It models, with no MMIO/UEFI/
  WDK dependency:
  - the DWC3 *indexed* global registers (`GUSB2PHYCFG(n)`, `GUSB3PIPECTL(n)`,
    `GEVNTADRLO/HI/SIZ/COUNT(n)`) and the endpoint-command block's offset
    math, including the reversed `DEPCMDPAR2/1/0` ordering;
  - `GCTL.PRTCAP` role bit-packing (Aura only ever drives DEVICE mode; this
    seam also models the HOST/OTG encodings Windows' xHCI stack needs);
  - `DCFG` device-address/speed RMW, `SETEPCONFIG` param packing, the
    single-TRB pattern, and the 32-bit event-word decoder;
  - the Apple-specific `usb-drd` pipehandler USB3/USB4/dummy PIPE-source mux
    and `AON_GEN` reset/clamp bits;
  - the ATC PHY 12-byte tunable/fuse wire codec (decode, block-relative
    resolve, RMW apply, `FIELD_PREP`-style eFuse extraction).

  Left deliberately **UNKNOWN / not modeled** (see the header's file comment
  and `~/Developer/WindowsASi/src/apple-usb-dwc3-core/README.md` for the
  full derivation): the HCRST wrapper-ownership sequencing (a live MMIO-
  ordering hazard, not host-testable pure logic), the T6050 ATC tunable
  vocabulary and fuse table, the Type-C orientation register, and
  `dart-usb` bypass. None of these are guessed here either.

- **`AppleUsbDwc3.c` / `.h`** — the KMDF skeleton, modeled on
  `AppleSpi3Diag.c`. `DriverEntry` / `EvtDeviceAdd` / WDFDEVICE creation and
  resource parsing in `EvtDevicePrepareHardware` are ordinary, real KMDF
  code: it walks whatever `CM_PARTIAL_RESOURCE_DESCRIPTOR`s the PnP manager
  hands the driver (sourced from the `ACPI\NTAS0040` device's `_CRS`) and
  maps the first memory window with `MmMapIoSpaceEx` — no physical address
  is hardcoded or guessed.

  Everything past resource mapping is stubbed. `AppleUsbDwc3BringUpController`
  (called from `EvtDeviceD0Entry`) always returns `STATUS_NOT_IMPLEMENTED`:
  reading `GSNPSID`, switching `GCTL.PRTCAP`, and arming the event ring all
  need the *fixed* register offsets for `GCTL`/`GSNPSID`/`DCFG`/`DCTL`/
  `DEVTEN`, and **those offsets are not in the ported seam** — only the
  indexed registers and the endpoint-command block are. Filling them in from
  general Synopsys DWC3 knowledge instead of a live T6050 ADT/MMIO capture
  would be exactly the kind of guessed hardware constant this scaffold must
  not introduce, so every such call site is marked `NEEDS-HARDWARE:` and
  fails closed. The interrupt ISR is wired up structurally (`WdfInterruptCreate`
  in `EvtDeviceAdd`) but never claims a line, since the controller is never
  brought out of the not-implemented state and there is no known-safe way to
  acknowledge an event without the same missing offsets.

## What's tested vs. what's a stub

| Component | Status |
| --- | --- |
| `AppleUsbDwc3Core.c/.h` (register/bit-packing contract) | portable, host-tested, all 35 worked cases from `drivers/AppleUsbDwc3/README.md` SS6.2 plus fail-closed guard cases |
| `AppleUsbDwc3.c` resource enumeration / MMIO mapping | real KMDF code, structurally correct, **unverified on host** (no WDK on macOS) |
| `AppleUsbDwc3.c` controller bring-up / role switch / event ring | `NEEDS-HARDWARE` stub, `STATUS_NOT_IMPLEMENTED` |
| ISR / DPC | wired up, never claims a line (nothing can assert it yet) |

## Running the host tests

```sh
sh tests/run-host-tests.sh
```

This builds and runs `AppleUsbDwc3Core.c` against `tests/AppleUsbDwc3CoreTests.c`
(a copy of the seam's `test_apple_usb_dwc3.c`, updated only to include
`../AppleUsbDwc3Core.h`) with `-std=c11 -Wall -Wextra -Wpedantic -Wconversion
-Werror`, then repeats it under Clang ASan/UBSan when `clang` is available.
No WDK is required — this is the acceptance gate for this driver.

## Building the KMDF driver

```text
powershell -ExecutionPolicy Bypass -File .\Build-Arm64.ps1
```

This requires a Visual Studio Developer Command Prompt with the Windows 11
WDK installed and **has not been run** — there is no WDK on this macOS
development host. `AppleUsbDwc3.vcxproj` is well-formed (KMDF, ARM64
Debug/Release, `WindowsKernelModeDriver10.0`, `Level4` +
`TreatWarningAsError`, every `.c`/`.h` listed, a fresh `ProjectGuid`) but the
KMDF build itself is **unverified-on-host**.

## Provenance and license

`AppleUsbDwc3Core.c/.h` is ported, with its MIT SPDX header and m1n1
provenance comments intact, from
`~/Developer/WindowsASi/src/apple-usb-dwc3-core/` (itself ported from the
MIT-licensed Aura (inherited Asahi m1n1) `usb_dwc3.c`/`usb_dwc3_regs.h`/`usb.c`/`kboot_atc.c`). All
new glue in `AppleUsbDwc3.c/.h`, the `.inx`, and the build scripts is
original and licensed MIT. This driver is **not production-ready**: it
proves the register/bit-packing contract on the host and gives the KMDF
project a structurally correct place to grow into, but it does not yet drive
real hardware.
