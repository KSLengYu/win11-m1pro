# G17 render-command translator port: failure model (written before the C)

Scope: a WDK-free C11 port of the M5 (J813 / G17G) render-command translation
from public aurora-silicon/linux `e50ba38b24140fc0751b811ea093c8f843bcec76`,
`drivers/gpu/drm/asahi/m5/command.rs` (GPL-2.0-only OR MIT; MIT option):
`UapiRenderCommand::parse`, `UapiAttachmentList::parse`, `require_range`,
`QueueUscWindow::{validate, full_program}`, `validate_sampler`,
`validate_attachments`, `validate_zls`, `validate_m5_reference_depth`,
`translate_render_command` (= `_with_capacity(.., 32_768, false)`) and
`g17p_bg_resource_spec`; plus the render half of `m5/drm.rs`
`M5Queue::submit` (`admit_reference_render`, the depth admission, the profile
copy and the adjustments at drm.rs:329-362). Equality with the unchanged Rust is
the only claim; no hardware, no mapping, no firmware.

Each item names how the port could be wrong (diverge from Rust, or accept what
Rust refuses) and the check that catches it.

## Payload parsing

1. The G18-resources flag is bit 21 in m5/command.rs (`RENDER_G18_RESOURCES`),
   not bit 25 as asahi_drm.h at the same commit says. Using the header value
   changes which payloads are `PayloadTruncated`. Check: lengths 0..8, 271..273,
   351..353 with bit 21, bit 25 and both.
2. The flag is only read when `len >= 4`. A 1..3-byte payload whose zero-extended
   flags have bit 21 set is *not* a G18 payload (no truncation error; the flag is
   refused later as an unknown bit). Check: 3-byte payload `00 00 20`.
3. Zero-extension and tail rules: without the flag, bytes `[272..len)` must all be
   zero (else `PayloadTail`), with it `len >= 352` (else `PayloadTruncated`) and
   `[352..len)` zero (else `PayloadTail`). The C header's
   `agxw_g17_uapi_render_load` *ignores* a long tail, and its 448-byte struct
   puts `ts_frag_end_copies` at 256 and `prior_vdm` at 320 where m5 reads
   `prior_vdm/prior_cdm` at 0x100/0x108: reusing that loader or struct would accept
   payloads Rust refuses. Check: a nonzero byte at every offset 256..449 for
   both flag states, and lengths up to 1000.
4. A field read at the wrong offset or width: 47 fields, unaligned u8 fields at
   0x9c..0x9f, and the *crossed* resource high words (bg 0xf8, eot 0xf0, partial
   bg 0xfc, partial eot 0xf4). Check: the parse op serializes every field of
   `UapiRenderCommand` (including `g18_resources`, prior pointers and
   timestamps) and is compared byte-for-byte; single-field mutation sweeps
   write a distinct value into each field.
5. `g18_resources` are read only when the flag is set; otherwise they stay zero
   even if bytes 272..351 are present (they must then be zero anyway).
6. Attachment lists: `len % 24` before `count > 16` before reserved words
   `+0x10/+0x14` of each entry in order; empty input is a valid empty list.
   Check: lengths 0, 1, 23..25, 384, 408, 409 and a reserved word set in entry
   0, 7 and 15.

## Translation checks and their order

7. Flag masks: `RENDER_FLAGS = 0x40017` (probe cfgs are off, so bits 30/31 are
   refused); bits 0 and 2 are `FlagsUnsupported` only after the unknown-bit
   check; bit 4 selects the 64-bit resource mask. Check: every single bit of
   `flags` on several base commands, plus all 32 bits with bit 0 set.
8. Range checks with off-by-one risk: width/height `1..=16384` (u16), layers
   `1..=2048`, exactly three utile pairs (not (16,32)), samples 1/2/4, utile
   bytes `> 32768` (not `>=`), `div_ceil(.., 2048)` blocks including 0.
   Check: boundary values on both sides of each limit.
9. Address rules: VDM nonzero and 4-aligned, scissor nonzero and 8-aligned,
   depth bias / occlusion query optional but 8-aligned; access kinds Read, Read,
   Read, Write; sizes 4, 8, 8, 8. Wrong access or size is invisible when the
   region is RW and large. Check: every `covers()` call (address, size, access)
   is logged by both engines and compared; regions that are read-only,
   write-only and exactly one byte short.
10. `require_range`: `checked_add` overflow and `size == 0` are refused *without*
   calling `covers()`; `end <= address`. Check: addresses near 2^64, zero-size
   attachments, and the call log.
11. `validate_zls` (g18_subpage false): five field rules in order, all
   `ZlsFields`; stride low 14 bits must be exactly 1 when nonzero; compression
   stride low 14 bits must be 0; layer strides `((stride >> 14) + 1) * 0x4000`
   and `((cstride >> 14) + 1) * 0x80`; size `stride * (layers - 1) + 1`; access
   ReadWrite; depth before stencil; base check before compression check.
   Check: mutation sweeps of both planes, layers 1 and 2..2048, region edges.
12. `validate_sampler`: count `> 1024` before the heap/count pairing before heap
   alignment before the range `count * 8`. Check: counts 0, 1, 1024, 1025,
   heap 0/misaligned/uncovered, and fault pairs.
13. Helper programs are compared whole (binary, config, data) for both stages and
   checked *after* ZLS and samplers but *before* the USC programs.
14. `full_program` revalidates the window on every call: alignment to 2^32
   (`QueueUscAlignment`), `base + 2^32` overflow, `base < user_start`,
   `end > user_end` (`QueueUscRange`); then tag 0 is `ProgramOffset`, the low
   three bits are stripped (`& !7`, not `!3`), and 4 bytes are read. Programs in
   order bg, eot, partial bg, partial eot; attachments after programs, vertex
   before fragment. Check: window boundaries, tags 0..8 and 0xfffffff8..
   0xffffffff, fault pairs across all checks.
15. Error ordering when several faults coexist is the order above. Check: every
   pair of about thirty named faults, on translate and on the drm.rs path.

## Output values

16. Fields copied with widening (`u16 -> u32`, `u32 -> u64`, `u8`), never
   truncated or sign-extended; `stencil_clear` passes all 32 bits (no `& 0xff`).
17. Derived values: `utile_config`, `tile_config` (`0x280 | layers > 1 |
   PROCESS_EMPTY_TILES << 16`), `partial_depth_flags` (bits 15/19 for depth,
   14/18 for stencil), `process_empty_tiles`.
18. Resource words: low word from the program slot, high word from its crossed
   high slot, masked to 32 bits unless `RSRC_SPEC_HI`; the BG and partial-BG
   binds OR the profile's `bg_resource_prefix`, the EOT binds do not.
   Check: random high words, both flag states, random nonzero prefixes.
19. Every profile field the translator does not own passes through unchanged
   (73-field struct). Check: random profiles, whole-struct comparison.
20. `TranslatedRenderCommand` extras: barriers `0xffff`, default render order, no
   compute wait, the attachment lists and both timestamp pairs copied.
21. On refusal Rust produces nothing; the C must leave every output untouched.
   Check: the C harness pre-fills outputs with a pattern and reports a
   violation if a refusal changed them.

## drm.rs render path

22. `admit_reference_render`: per-sample layouts (1x 32x32; 2x 32x32, 8 bytes,
   0x44cc; 4x 32x16, 8 bytes, 0xeaa26e26), single layer, no samplers or
   occlusion query, all eight timestamp words zero.
23. `validate_m5_reference_depth`: Z16 is `zls & (3 << 25) == 2 << 25`;
   128-byte base alignment; compression needs Z32/S8 and 16x16 samples; data
   size per AIL tile (64x64 / 128x64 / 128x128 per 16 KiB) or the power-of-two
   miptail rounded to 128; metadata size; exact `zls_control` and
   `depth_dimensions` matches; NaN depth clear refused only with a depth plane.
   Check: the admission set (all sample layouts x Z/S formats x compression x
   sizes around the tile and 16-sample boundaries) and one-byte-short regions.
24. Stage order: parse, admission, depth, translate; the WDDM status keeps the
   stage (`Reference`, `Depth(..)`, translate variant) while Rust collapses them
   to ENOTSUPP/EINVAL. Check: the reference engine runs the verbatim drm.rs
   excerpt *and* the staged calls and reports a mismatch between the two.
25. Adjustments: four strides zeroed; for samples > 1 `tib_blocks = samples << 16`,
   fragment `resource_flags |= 1 << 32` (a 64-bit shift), `ptc_max = 0xd6`;
   `aux_fb_flags` 0x10c000 / 0x14c000 (Z16); the second store-program pairs;
   USC sizes `[0x7d4000, 0x934000]`.

## C hazards and harness

26. C integer promotion: `uint8_t`/`uint16_t` products and shifts promote to
   `int`; a shift into bit 31 or a `<< 32` on a 32-bit operand is undefined.
   Precedence differs: Rust `a & b != c` is `(a & b) != c`, C parses
   `a & (b != c)`. Check: UBSan build, full-range fields,
   `-Wconversion -Wsign-conversion -Wparentheses`, mutation sweeps of every
   masked comparison (flags, stride low bits, window alignment, Z16 test).
27. Not WDK clean: libc beyond `memset`/`memcpy`, VLAs, recursion, frames near
   4 KiB. Check: strict freestanding build, import allow-list, clang-cl for
   aarch64 and x86-64 Windows, aarch64 Windows `-fstack-usage` frames < 4096.
28. The triangle subset diverges from `agxw_agx3_job.c translate()`. Check: that
   function, its `triangle_command` and `triangle_parameters()` are compiled
   from the working tree with stub `fail()`/`covers()`; its parameters,
   controls and USC sizes must equal the new translator's output, and
   `triangle_parameters()` must equal the verbatim Rust `triangle_parameters()`.
29. The harness proves nothing: edited or wrong reference (SHA-256 pinned via
   `git show`; drm.rs and graphics_job.rs excerpts compared line-for-line with
   the pinned files), engines reading different inputs (one case file, every
   key consumed), vacuous comparison (minimum case counts, every reachable
   status produced, in-range random cases must be accepted), and blind spots
   (mutation testing of plausible porting mistakes).

## UAPI render layout (E1, written before the change)

The m5 parser reads `prior_vdm/prior_cdm` at 0x100/0x108 and the G18 suffix
(flag bit 21) at 272. Mesa cd05d39's `asahi_drm.h` (and Linux e50ba38's own
`g18/uapi/command.rs`) define `struct drm_asahi_cmd_render` as 320 bytes with
`ts_frag_end_copies[8]` at 0x100..0x140, `drm_asahi_cmd_render_with_prior`
(336) with `prior_vdm/prior_cdm` at 0x140/0x148, the ray-query stages at
0x150..0x1c0 (448), and `DRM_ASAHI_RENDER_G18_RESOURCES` = bit 25 with its
80-byte suffix at 448. The KMD now parses that layout; the m5 bug is not
copied. Ways the change could be wrong:

30. Offsets: prior fields still read at 0x100/0x108, or at 0x140 for one and
   0x108 for the other; the ray-query or timestamp-copy span off by 8 or 16.
   Check: the parse op serializes `prior_vdm/prior_cdm` and is compared with a
   reference whose parse is the verbatim e50ba38 `g18/uapi/command.rs`
   `UapiRenderCommand::parse` (layout constants and body, SHA-pinned excerpt);
   a nonzero byte at every offset 0..560 for three flag states.
31. Rules: timestamp copies or ray-query words not required to be zero
   (G17 implements neither), a tail beyond 448 (or 528 with the G18 flag)
   accepted, the G18 flag left at bit 21, or a flagged payload shorter than
   528 accepted. Check: the same tail sweeps; flag-bit sweeps with lengths 320,
   336, 448, 527, 528.
32. Exact-prior admission: G17 advertises no `EXACT_PRIOR_BARRIERS`, so a
   nonzero `prior_vdm` or `prior_cdm` must be refused on the submit path
   (`AGXW_G17_TRANSLATE_PRIOR_REFUSED`, ENOTSUPP, staged before
   `admit_reference_render`); zero ordinals in a 336-byte packet are accepted
   as Linux accepts them. Check: the 336-byte family (zero, vdm-only, cdm-only,
   both), and a mutant that drops the check.
33. Divergence from Linux leaks beyond the documented classes. The fixed
   reference must equal unchanged e50ba38 on every case except those with a
   nonzero byte in 0x100..0x110 (Linux reads them as the unused prior words),
   a nonzero byte in 0x140..0x150 (Linux: PayloadTail; KMD: parsed, refused at
   submit), or flag bit 21 or 25 set. On the submit op the KMD may never accept
   what Linux refuses, and may refuse what Linux accepts only in the first
   class (nonzero timestamp-copy words 0-1, which Mesa never writes). Check:
   run.py classifies every differing case from its payload bytes and fails on
   any other difference; it reports the counts.
34. Mesa's packets: the 320-byte render command Mesa cd05d39 sends on M5 (bytes
   256..319 zero, no prior) and the 448-byte packet of the triangle client must
   keep Linux's verdict and bytes. Check: the admission set re-encoded at 320
   and 448 bytes; run.py reports counts per payload length.

## Single-command barriers (step 3)

35. Linux `UapiCommandParser::next_hardware` admits a render barrier NONE or
   <= the renders before it in the submit, and likewise for compute; with one
   hardware command per submit that is NONE or 0 for each. The KMD could keep
   refusing 0, accept 1, accept 0 only on one of the two fields, or treat
   0xfffe as NONE. Check: a `barrier` op compares every pair from a value set
   (0, 1, 2, 0x7fff, 0x8000, 0xfffe, 0xffff, random) with the Rust parser on a
   one-command buffer.

Out of scope (named so nobody assumes otherwise): `UapiCommandParser` (headers,
command counts; only its first-command barrier rule is checked), compute translation, the G18 adapter, the drm.rs
`GpuAddressSpace` implementation (the space is a callback here), queue
publication and any hardware behaviour.
