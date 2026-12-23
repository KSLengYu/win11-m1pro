# Apple WDT (SoC Watchdog Timer) Driver

ARM64 KMDF scaffold for Apple Silicon's SoC watchdog timer, enumerated as
`ACPI\NTAS0034`. This directory follows the two-layer shape described in
`drivers/_SCAFFOLD_SPEC.md`: a portable, host-tested register/control
contract (`AppleWdtCore.c/.h`) plus a KMDF integration skeleton
(`AppleWdt.c/.h`) that wires it to real MMIO -- **not yet**, see below.

## Provenance

`AppleWdtCore.c/.h` is the `apple-wdt-core` seam from
`WindowsASi/src/apple-wdt-core`, ported essentially verbatim (MIT SPDX header
and all m1n1 provenance comments preserved; only the filenames and header
guard changed). That seam itself ports the MIT-licensed Aura (inherited Asahi m1n1) driver
(`repos/aura/src/wdt.c`, 58 lines, reproduced in full inside
`AppleWdtCore.h`), which exposes exactly two operations against three
registers relative to a base address the ADT supplies:

```
#define WDT_COUNT 0x10   /* counter */
#define WDT_ALARM 0x14   /* compare/timeout value */
#define WDT_CTL   0x1c   /* control */

wdt_disable():  write32(base + WDT_CTL, 0)
                # + if wdt-version == 2 or 3, also write32(reg[2], 0) for a
                #   second watchdog (reg[2] from the ADT already *is* that
                #   watchdog's control register -- no + WDT_CTL is added)

wdt_reboot():   write32(base + WDT_ALARM, 0x100000)
                write32(base + WDT_COUNT, 0)
                write32(base + WDT_CTL,   4)
```

The core models exactly that and nothing more: the three register offsets,
the two control values `wdt.c` ever writes (`0` disable / `0x4` enable, bit
2), the enable-bit predicate, the `wdt_version == 2 || == 3` secondary-
watchdog gate, and the exact ALARM/COUNT/CTL write-order/values of
`wdt_reboot()` with the tick count parameterized. **No timeout-from-clock
arithmetic is modeled**, because `wdt.c` doesn't do any -- the `0x100000`
alarm value is a bare literal in Aura, not derived from `CNTFRQ_EL0` or any
clock rate. All of this is pinned with `_Static_assert` and mirrored 1:1 in
the host test.

The new glue code (`AppleWdt.c/.h`, `.inx`, `.vcxproj`, `Build-Arm64.ps1`) is
original and MIT licensed.

## What's tested vs. what's stubbed

- **Tested (portable, no MMIO/WDK):** `AppleWdtCore.c/.h` -- register
  offsets, control values, the enable predicate, the secondary-watchdog
  gate, and the reboot-program builder. Run with:

  ```sh
  sh tests/run-host-tests.sh
  ```

- **Stubbed (hardware-gated):** `AppleWdt.c`'s `EvtDevicePrepareHardware`
  generically maps whatever `CmResourceTypeMemory` resources ACPI hands it
  (first as primary, second as secondary) but does not know:
  - the real ACPI `_CRS` MMIO base(s) for the WDT register block(s);
  - the ACPI-side equivalent of the ADT `wdt-version` property, which Aura
    uses to decide whether a second watchdog control register exists and
    where it lives.

  `AppleWdtArmReboot()` and `AppleWdtDisable()` are marked
  `// NEEDS-HARDWARE:` and unconditionally return `STATUS_NOT_IMPLEMENTED`.
  This is intentionally fail-closed: the seam's own README calls an
  unmodeled or incorrect WDT write "an uncontrolled reset," described as "a
  recurring failure mode on this project." No guessed register base or
  `wdt-version` value is ever written to real hardware by this driver.

## Building

The `.vcxproj` requires a Windows 11 WDK host (KMDF, ARM64,
`WindowsKernelModeDriver10.0`) and **cannot be built on this macOS
development machine** -- that is expected. The acceptance gate here is the
host test:

```sh
sh tests/run-host-tests.sh
```

On a Windows WDK host, build with:

```text
powershell -ExecutionPolicy Bypass -File .\Build-Arm64.ps1
```

## License

MIT throughout: the ported core (Aura/m1n1-derived) and the new KMDF glue.
