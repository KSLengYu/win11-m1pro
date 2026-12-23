# Apple MCA Clock-Switch Driver

This ARM64 KMDF driver targets `ACPI\NTAS0060`, the Apple MCA (audio)
clock-switch mux. It follows the shape established by
`AppleSpi3Diag`/`AppleSpiHid`: a portable, host-tested core module
(`AppleClkCore.c/.h`) plus a thin KMDF integration layer (`AppleClk.c/.h`).

## What `clk.c` does

Aura's `src/clk.c` is a single routine, `clk_set_mca_muxes()`
(`repos/aura/src/clk.c:14-37`), run once at boot. It looks up the
`/arm-io/mca-switch` ADT node, reads its `reg` property to get a
`(mca_clk_base, mca_clk_size)` MMIO window (clk.c:17-25), and then for every
4-byte mux register in that window (`mca_clk_size / 4` of them, clk.c:33)
read-modify-writes a 4-bit field so mux `i` routes to NCO (numerically
controlled oscillator) `NCO_BASE + min(NUM_NCOS - 1, i)`:

```c
#define CLK_MUX GENMASK(27, 24)   // clk.c:9
#define NCO_BASE 5                // clk.c:11
#define NUM_NCOS 5                // clk.c:12

for (i = 0; i < (mca_clk_size / 4); i++)
    mask32(mca_clk_base + 4 * i, CLK_MUX,
           FIELD_PREP(CLK_MUX, NCO_BASE + min(NUM_NCOS - 1, i)));  // clk.c:34
```

`mask32(addr, clear, set)` (`repos/aura/src/utils.h:133-142`) is a
read-modify-write: `(old & ~clear) | set`. The first four muxes get their own
dedicated NCO (5, 6, 7, 8); every mux from index 4 onward saturates at NCO 9
(`NCO_BASE + NUM_NCOS - 1`).

## Provenance

**`AppleClkCore.c` / `.h`** is ported from the MIT-licensed Aura (inherited Asahi m1n1) driver
`repos/aura/src/clk.c` (+ `clk.h`). It models the pure arithmetic
`clk_set_mca_muxes()` performs, with every constant cited to its source line:

- `NTASI_CLK_MCA_MUX_FIELD` = `CLK_MUX` = `GENMASK(27,24)` = `0x0F000000`
  (clk.c:9), with `NTASI_CLK_MCA_MUX_FIELD_SHIFT` = 24 (its lowest set bit,
  the `FIELD_PREP`/`FIELD_GET` shift per `repos/aura/src/types.h:54-57`).
- `NTASI_CLK_MCA_NCO_BASE` = `NCO_BASE` = 5 (clk.c:11).
- `NTASI_CLK_MCA_NUM_NCOS` = `NUM_NCOS` = 5 (clk.c:12).
- `NTASI_CLK_MCA_MUX_STRIDE` = 4 bytes per mux register (clk.c:34,
  `mca_clk_base + 4 * i`).
- `ntasi_clk_mca_nco_index(mux_index)` = `NCO_BASE + min(NUM_NCOS - 1,
  mux_index)` (clk.c:34), the exact saturating formula, including Aura's
  `min()` (`repos/aura/src/utils.h:25`).
- `ntasi_clk_mca_mux_field_value(mux_index)` = `FIELD_PREP(CLK_MUX,
  ntasi_clk_mca_nco_index(mux_index))` (clk.c:34).
- `ntasi_clk_mca_mux_write_value(old_reg, mux_index)` = the value
  `mask32()` writes back: `(old_reg & ~CLK_MUX) | field_value` -- every other
  bit in the register is preserved, matching Aura's read-modify-write (not a
  blind overwrite).
- `ntasi_clk_mca_mux_offset(mux_index)` = `4 * mux_index` (clk.c:34).
- `ntasi_clk_mca_mux_count(reg_size)` = `reg_size / 4` (clk.c:33), truncating
  exactly as Aura's unsigned integer division does.

A compile-time assert (`_Static_assert`) pins that the highest NCO index this
formula can ever produce (`NCO_BASE + NUM_NCOS - 1 = 9`) fits the 4-bit
`CLK_MUX` field (max value 15) without `FIELD_PREP` silently truncating it --
a fact worth stating explicitly rather than leaving implicit.

Not modeled here, because it is not arithmetic: the `/arm-io/mca-switch` ADT
lookup itself (`adt_path_offset_trace`, clk.c:17) and the actual MMIO
register access. See `AppleClk.c/.h` below.

## Portable and host-tested vs. hardware-gated

**Portable and host-tested** (`AppleClkCore.c/h`): the `CLK_MUX` field mask,
the `NCO_BASE`/`NUM_NCOS` constants, the per-index NCO selection and its
saturation boundary, the `FIELD_PREP` encoding, the read-modify-write result,
the per-mux byte offset, and the mux-count-from-window-size division. No
MMIO, no ADT parsing, no timing. `tests/AppleClkCoreTests.c` checks the
computed NCO index and mux register word for a wide range of indices (0-32)
against an independently re-derived copy of clk.c:34's formula, in addition
to hand-verified read-modify-write vectors and the field/count/offset
boundary cases.

**Hardware-gated stub** (`AppleClk.c/h`): `AppleClkEvtPrepareHardware`
generically walks the ACPI resource list and maps the first memory resource
(mechanical WDF plumbing), computes `MuxCount` from that resource's reported
length via `ntasi_clk_mca_mux_count` purely for diagnostic logging, and then
returns `STATUS_NOT_IMPLEMENTED`:

- Whether that first (and only) memory resource really is the
  `/arm-io/mca-switch` window is an **unverified positional assumption**
  mirroring Aura's ADT lookup, not a confirmed hardware fact -- this
  repository has not captured the real ACPI `_CRS` description for this node
  from T-series hardware.
- `AppleClkProgramMcaMuxes()` -- the function that would actually drive the
  MMIO read-modify-write loop using `AppleClkCore`'s ported contract -- is
  marked `// NEEDS-HARDWARE:` and unconditionally returns
  `STATUS_NOT_IMPLEMENTED`. Mis-muxing the audio clock switch on real
  hardware has a real (if likely non-destructive) blast radius, so this stub
  fails closed rather than guessing the resource identity is correct.

No hardware constant is guessed anywhere in `AppleClk.c`; what the Aura
source left as an ADT-dependent fact (the MMIO base address) stays an open
question here too.

## Open questions (not resolved here)

- The ACPI `_CRS`/`_DSD` shape for the `ACPI\NTAS0060` node -- specifically,
  whether it exposes exactly one memory resource for the mca-switch window,
  as Aura's single ADT `reg` property implies -- is not hardware-verified.
- The physical MMIO base address itself is an ADT/ACPI fact, supplied at
  runtime by firmware, and is never hardcoded.

## Running the host tests

```sh
sh tests/run-host-tests.sh
```

This builds and runs `AppleClkCoreTests.c` against `AppleClkCore.c` with
strict warnings (`-std=c11 -Wall -Wextra -Wpedantic -Wconversion -Werror`),
and repeats under Clang ASan/UBSan when `clang` is available. **This is the
acceptance gate for this driver** -- the `.vcxproj` requires a Windows 11 WDK
and cannot be built on this macOS host, so it is unverified-on-host by
design; only the host tests above are runnable and required to pass here.

## Provenance and license

`AppleClkCore.c/.h` is ported from the MIT-licensed Aura (inherited Asahi m1n1) driver
`repos/aura/src/clk.c`/`clk.h`. The WDF project shape follows this repo's
`AppleSpi3Diag`/`AppleDart`/`ApplePmgr` templates and Microsoft's public
Windows Driver Samples. All code in this driver directory is
`SPDX-License-Identifier: MIT`.
