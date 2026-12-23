<!-- SPDX-License-Identifier: MIT -->
# Building m6input.sys without the WDK

Host: arm64 macOS or Linux with LLVM (clang-cl, lld-link, llvm-dlltool,
llvm-readobj). No WDK, no Microsoft headers or libraries.

## Approach

The driver is a WDM HID minidriver, so it needs neither KMDF nor VHF
(`vhf.sys` exports nothing; the VHF API is the WDK's static `vhfkm.lib`).
It is built with clang-cl `/kernel /Zl /GS-`, lld-link
`/DRIVER /SUBSYSTEM:NATIVE,10.0`, and import libraries made from our own
`.def` files with `llvm-dlltool -m arm64`.

| Item | State | With the WDK |
|---|---|---|
| Kernel header | hand-written `driver/include/m6_km.h` + `m6_hid.h`; every touched layout is `_Static_assert`ed against the documented 64-bit offsets and sizes (DRIVER_OBJECT, IRP, IO_STACK_LOCATION, CM resource lists, IO_CSQ, HID structures, IOCTL codes) | `-DM6_USE_WDK` switches `m6_platform.h` to `<wdm.h>`/`<hidport.h>`; the driver source is unchanged (not compiled that way yet) |
| Import names | 36 ntoskrnl + 1 hidclass imports, checked against the Windows 11 26100 ARM64 export tables (`tools/check-sys.sh` with `M6_NTOS_EXPORTS`) | `ntoskrnl.lib`/`hidclass.lib` |
| Load | loads on Windows 11 ARM64 26100 under test signing, in QEMU and on J804 | same |
| Signature | embedded Authenticode test signature by `osslsigncode` (`image/sign-driver.sh`); with testsigning on, kernel Code Integrity accepted it with no catalog | signtool + inf2cat catalog |
| /GS, CFG | off (`/GS-`, no load config): fine under testsigning with HVCI off | `GsDriverEntry`, `/guard:cf` |

## PE facts of the current build (`tools/check-sys.sh`)

- ARM64, NATIVE 10.0, valid PE checksum, DYNAMIC_BASE + NX_COMPAT, no
  TERMINAL_SERVER_AWARE, `.reloc` present (the dispatch table is absolute),
  sections `.text .rdata .data .pdata .reloc` (no pageable code: the ISR and
  DPC paths must be resident).
- Imports only `ntoskrnl.exe` and `hidclass.sys` (`HidRegisterMinidriver`);
  no `__chkstk`, no SEH/CRT/GS symbols.
- Reproducible: two builds give the same SHA-256 (`tools/test.sh`).
- MMIO accesses are single `ldr`/`str` on a base register (inline asm), so
  every trapped access has ESR.ISV = 1; the 64-byte report window is read
  with 64-bit loads.

## Commands

```
tools/build-driver.sh        # out/driver/m6input.sys + .inf
tools/check-sys.sh           # PE checks (M6_NTOS_EXPORTS=<names file> adds the export check)
tools/build-efi.sh           # out/efi/m6acpild.efi (QEMU self-test loader, embeds the SSDT)
image/make-testcert.sh       # once: key + cert in $M6_TESTSIGN_DIR (outside the repository)
image/sign-driver.sh         # out/pkg/: signed m6input.sys + m6input.inf
tools/test.sh                # everything host-side
```

The export-name list for `M6_NTOS_EXPORTS` is made locally from your own
Windows 26100 ARM64 media (`wimlib-imagex extract ... boot.wim 1
/Windows/System32/ntoskrnl.exe`, then `llvm-readobj --coff-exports`) and is
never committed.

## Driver design notes (`docs/DEVICE.md`)

- `DriverEntry` calls `HidRegisterMinidriver` (DevicesArePolled = FALSE).
- PnP START: forward synchronously, take the translated memory resource
  (Memory or MemoryLarge) and require an interrupt; map 16 KiB
  `PAGE_READWRITE | PAGE_NOCACHE`; refuse unless ID = "M6IN" and VERSION
  major = 1; connect the interrupt line-based (`CONNECT_LINE_BASED`), set
  CTRL.ENABLE (the carrier emits current state on 0 to 1).
- ISR: if IRQ_STATUS, clear IRQ_EN (drops the level) and queue the DPC.
- Pump (DPC and READ_REPORT dispatch): pair latched reports (REPORT_LEN
  checked against the descriptor's lengths, ID byte checked, POP) with
  pended reads (cancel-safe queue); re-arm IRQ_EN only when reads wait and
  nothing is held, under the interrupt lock.
- WRITE_REPORT / SET_OUTPUT_REPORT go to OUT_DATA + OUT_LEN (keyboard LEDs).
- STOP / SURPRISE_REMOVAL / REMOVE: CTRL = 0, disconnect, flush DPCs,
  unmap, fail pending reads. hidclass owns and deletes the FDO.
- Self-test (QEMU only): no memory resource **and**
  `HKLM\SYSTEM\CurrentControlSet\Control\M6Input\SelfTest = 1`: a 50 ms
  timer feeds `m6in_selftest_step`. Counters go to the device's
  `Device Parameters` key (`M6InputMode/Reads/LedWrites/CapsToggles`,
  `M6SelfTest*`). Caps Lock LED output reports prove that kbdhid processed
  the bitmap keyboard end to end. The switch is a registry value rather
  than a `_DSD` property because reading `_DSD` from a WDM driver needs the
  ACPI evaluation IOCTL structures (`acpiioct.h`); only the throwaway
  self-test overlay carries it.
