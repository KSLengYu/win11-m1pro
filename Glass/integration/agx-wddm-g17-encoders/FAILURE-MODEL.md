# G17 job-encoder port: failure model (written before the C)

Scope: a WDK-free C11 port of the pure M5 (J813 / G17G / 25G76) job encoders
from public aurora-silicon/linux `e50ba38b24140fc0751b811ea093c8f843bcec76`,
`drivers/gpu/drm/asahi/m5/{render_desc,render,render_target,channel,sksm,
submission,completion}.rs` (GPL-2.0-only OR MIT; MIT option). The encoders
map no memory, publish no producer and ring no doorbell. Equality with the
unchanged Rust is the only claim; it is not hardware qualification.

Each item below names how the port could be wrong and the check that catches it.

## Shape and types

1. A struct loses, gains or renames a field (for example the 73-field
   `G17pRenderParameters`, `M5RenderControls`, `M5SksmOperands`). Check: the
   Rust wrapper builds every public struct with an exhaustive literal (no
   `..`), so the pinned source must have exactly the case file's field set;
   the C harness has an `offsetof` table for the same names; both engines
   refuse a case with a missing or unconsumed key.
2. A field gets the wrong C width or signedness (u8 vs u32 truncates
   silently). Check: random cases use the full range of each field's Rust
   type, including max and max-1; Rust parses with `try_from` (a wider value
   panics), C refuses a value that does not fit the member.
3. `bool` in Rust is 0/1; a C flag holding 2 or 0x80 must encode as 1. The
   generator only emits 0/1 (the Rust type cannot carry more); the C encodes
   `flag != 0`.
4. `Option<T>`: `None` selects sentinel bytes (`+0x3e = u64::MAX`, `+0x46 =
   u32::MAX`, `+0x76..+0x86 = 0xff`) while an absent `gpu_state_update`
   leaves zeros. A `has_` flag or NULL pointer must select exactly that
   branch. Check: both branches in random and profile cases.
5. `u128 signalled` has no C11 equivalent; it becomes two little-endian u64
   words. Bits 64..127 (queue IDs 64..127) and the 0xc00 pair mask must test
   the right word. Check: boundary queue IDs 0, 63, 64, 127, 128.
6. `usize` arithmetic in `render_target.rs` is 64-bit on the targets that
   matter (aarch64 Linux and Windows). The C uses `uint64_t` with the same
   checked add/mul; a 32-bit `size_t` port would refuse different inputs.

## Encoding

7. A register list differs in count, order, number or value: G17P 73/89/16/
   23/10 and M5 82/90/18/25/12 entries, plus the M5 rewrite rules (three TA
   skips and inserts, fragment renames 100b1/100d9/100b8, the first 16068
   replaced by the tile state, the third 16020 dropped after checking it is
   zero, store-program pairs after 15381 or 15309, a739/a741 inserts).
   Check: every register list is compared directly and inside descriptors.
8. A descriptor field lands at the wrong offset or width. Many are
   unaligned (`+0x87a`, `+0x8ce`, `+0x93d`, `+0x1f7c`, `+0x21d7`, tag-15
   `+0x1a..`, kick `+9`). The C must store byte-by-byte little-endian, never
   through a cast pointer (unaligned access is undefined and endian-specific).
9. Later stores overwrite earlier ones (TA `+0x38/+0x3a/+0x3c`, fragment
   `+0x50` and `+0x80..+0x88` are written twice). Reordering changes bytes.
10. Truncation and extension: `as u32` of 64-bit binds and lifecycle halves,
    `usc_flist_hardware_buffer_id as i32 as i64 as u64` (sign extension),
    `(ordinal as u32).wrapping_add(ordinal / 2)`, shifts that discard high
    bits (`tib_blocks << 33`, `(4 * size1) << 24`, tile-count fields). C
    integer promotion of `uint8_t`/`uint16_t` to `int` before a shift can
    overflow a signed int (undefined); every shift must be on an unsigned
    64-bit or 32-bit operand. Check: full-range random values plus UBSan.
11. A write escapes the nominal record into a larger caller buffer. Check:
    descriptor cases pass buffers longer than 0x9c0/0x2240 pre-filled with a
    pattern and compare the whole buffer.

## Validation and side effects

12. Refusal order differs. When several inputs are invalid, Rust returns
    the first failing check (`geometry` before resource offsets before the
    deflake, VDM, dispatch and tile checks; SKSM queue, full, dependency
    count, QoS, RCE kind/tag, mcache, per-dependency queue then kind, RCE
    addresses). Check: random multi-fault cases, every refusal variant at
    least once, and equality of the reported variant (including the
    `Common(...)` wrapping of M5 errors).
13. Boundaries of checked arithmetic: TA user offset `u32::MAX` accepted
    and `+1` refused; VDM offset `2^39 - 1` accepted and `2^39` refused;
    `low_alias + 0x60/0x9c0/0x2240` overflow; `ordinal + ordinal / 2`
    overflow; USC `address + size` overflow; target layout multiplication
    overflow; channel `ring_low < 2^42`; SKSM stamp `< 2^40`, packed
    addresses `>> 5 <= 2^38 - 1`, `count == 32` valid mask, kick count 256.
14. Rust has side effects before some refusals: the G17P TA descriptor
    zero-fills and writes the common header before refusing a bad deflake
    address, and the G17P fragment descriptor zero-fills before refusing
    its geometry. The C must leave the caller buffer in the same state.
    Every other refusal (and every M5-level refusal) leaves the buffer as
    it was. Check: buffers are compared on refusal too. Where Rust returns
    no value on error (register arrays, tag-15, kick, SKSM entry, layout),
    the C leaves its output untouched; the C harness asserts that.
15. Kernel Rust panics where C cannot. With `CONFIG_RUST_OVERFLOW_CHECKS`,
    three reachable sites panic: TA descriptor `sampler_count + 1` at
    `u32::MAX`, G17P fragment descriptor `register_count - 3` with 1 or 2
    main registers, and `graphics_pointer_head` for generation >=
    0x55555555. Check: the reference is built twice. The checked build
    must panic on exactly these "wrap" cases and on no other case; the C
    must equal the wrapping (release-semantics) build on every case.

## Generation and completion

16. SKSM: stamp header `stamp << 2 | qid << 42 | priority << 59`, the
    implicit predecessor (`previous_stamp` or `first_predecessor`), slot
    offset `(stamp as u32 & 255) * 0x200` wrapping at 256, `queue_after`
    stamp wrapping at 2^40, two-bit dependency kinds up to shift 62.
    Check: generations 1..5, 255..257, random stamps up to 2^40 - 1.
17. Completion: `(1 + 3g) % 0x500` wraps the 0x500-entry item ring at
    g = 427; the pair predicate needs all conjuncts; the compute predicate
    tests one bit of 128. Check: boundary tables for each conjunct.

## Toolchain and harness

18. Not C11/clang-cl clean: VLAs, allocation, libc beyond `<string.h>`,
    implicit narrowing. Check: the two encoder units build with
    `-std=c11 -Wall -Wextra -Werror -pedantic -Wvla -Wconversion
    -Wsign-conversion -ffreestanding`, and their object files may import
    only `memset`/`memcpy`-family symbols.
19. The harness proves nothing: wrong or edited reference source (SHA-256
    pinned, extracted with `git show` at the exact commit, bodies never
    edited), engines reading different inputs (one generated case file),
    a vacuous comparison (minimum case count, every refusal variant
    exercised, non-empty outputs), or a profile that is not the first job
    (spec anchors such as TA `+0x38 = 79`, SKSM header
    `0x1000_2800_0000_0004`, and Python's `source_rsrc8` transcription
    checked against the reference's own output).

Out of scope here (named so nobody assumes otherwise): graphics_job.rs and
graphics_queues.rs composition (job overrides, item-ring first-use checks,
outer records), memory mapping, firmware publication and any hardware
behaviour. The harness reproduces the job overrides only as test input.
