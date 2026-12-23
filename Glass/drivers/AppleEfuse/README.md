# Apple eFuse / nvmem Driver

ARM64 KMDF scaffold for Apple Silicon's SoC eFuse (nvmem) block, enumerated
as `ACPI\NTAS0067`. This directory follows the two-layer shape described in
`the local driver contract`: a portable, host-tested register/word-index
contract (`AppleEfuseCore.c/.h`) plus a KMDF integration skeleton
(`AppleEfuse.c/.h`) that would wire it to real MMIO -- **not yet**, see
below.

## Provenance -- clean-room reimplementation

**Clean-room reimplementation from documented Apple GPIO/efuse register
behavior; the GPL Linux driver was read as behavioral reference only, no
code copied.**

`AppleEfuseCore.c/.h` was written from scratch for this repository. There
is no MIT-licensed Aura (inherited Asahi m1n1) source to port: `repos/aura/src` has no general
efuse/nvmem block driver (checked 2026-07-24). The one efuse-adjacent file
found, `kboot_atc.c`, only reads specific ATC (USB4/Thunderbolt PHY)
calibration bit fields at fixed, PHY-specific MMIO addresses -- a narrow
consumer of a *different* efuse instance's bits, not a general nvmem
block driver, and not a source of register layout for this generic block.

The block model was derived by reading the GPL-2.0-only Asahi Linux driver
`drivers/nvmem/apple-efuses.c` *only* to understand what the hardware
does -- no source text, identifiers, comments, or structure from that file
were copied. Every constant, function name, and comment in
`AppleEfuseCore.c/.h` is original.

### What the reference driver's behavior establishes

The eFuse block is a plain, **read-only**, memory-mapped array of 32-bit
fuse words: word `i` lives at byte offset `4*i` from the block's MMIO
base, read with an ordinary 32-bit load -- no command/status handshake, no
write path (the reference driver's own `nvmem_config.read_only` is `true`
and it never writes the block). The number of words available is exactly
the mapped MMIO region's byte length divided by 4: real platform/ACPI
resource data (matching the reference driver's own
`config.size = resource_size(res)`), never a hardware constant baked into
the fuse block itself.

`AppleEfuseCore.c/.h` therefore models exactly two things:

1. word-index / byte-offset arithmetic and overflow-safe bounds checking
   against a caller-supplied word count (never a guessed size);
2. a general bit-field extraction primitive (`apple_efuse_extract_bits`)
   over an in-memory array of already-read fuse words.

(2) is an **original addition**, not observed reference-driver behavior --
the reference driver is a raw word-copy loop with no bit-field logic. It
exists because the documented *purpose* of an eFuse block is to hold
packed calibration/trim/identification values at arbitrary bit offsets
that do not necessarily align to a 32-bit word boundary; once a caller has
read the raw words through the word-index API, it needs a correct,
portable way to pull an N-bit field out of them. The function is pure and
independent of any particular chip's fuse map.

The new glue code (`AppleEfuse.c/.h`, `.inx`, `.vcxproj`,
`Build-Arm64.ps1`) is original and MIT licensed.

## What's tested vs. what's stubbed

- **Tested (portable, no MMIO/WDK):** `AppleEfuseCore.c/.h` -- word-offset
  arithmetic, word-index and word-range bounds validation (with
  overflow-safe 64-bit accumulation), byte-range word-alignment checks,
  and `apple_efuse_extract_bits` across single-word, multi-word-spanning,
  full-64-bit, and malformed/out-of-range inputs. Run with:

  ```sh
  sh tests/run-host-tests.sh
  ```

- **Stubbed (hardware-gated):** `AppleEfuse.c`'s `EvtDevicePrepareHardware`
  generically maps the first `CmResourceTypeMemory` resource ACPI hands it,
  read-only, and mechanically derives `WordCount` from that resource's own
  reported length -- this part is real, not stubbed, since it mirrors the
  reference driver's own `resource_size()`-derived size exactly.
  `AppleEfuseReadWord` and `AppleEfuseReadWords` are marked
  `// NEEDS-HARDWARE:` and unconditionally return `STATUS_NOT_IMPLEMENTED`,
  because whether this block is safely readable this early in boot (some
  SoC eFuse blocks may require a power-manager domain enabled first) is
  not confirmed against real ACPI firmware. No guessed base address or
  read-timing assumption is ever exercised against real hardware by this
  driver.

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

MIT throughout: the clean-room core and the new KMDF glue. See
`LICENSES.md` for the repository-wide provenance policy.
