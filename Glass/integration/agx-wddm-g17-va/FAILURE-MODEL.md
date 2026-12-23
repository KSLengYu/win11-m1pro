# J813 G17 client VA layout: failure model

Written before the code. The change: the J813 KMD's client window becomes
Linux e50ba38's M5 user range `[0x4000, 2^42 - 0x8000)` (`m5/drm.rs`
`user_range`), GET_PARAMS publishes it with Linux's `vm_kernel_min_size`
(512 MiB), and every range the KMD owns in a client device VM stays
protected. Each mode below names the check in `run.py` that catches it.
Modes 14 and 15 were added after the independent review
(`j813/va-refusal-review-20261109.md` F2, F6), before their code.

## What the KMD owns in a client device VM

The device VM is VidMm's process root (TTBR0) plus a per-VM empty upper root
(TTBR1). The only pages the KMD maps into it are the job core's driver objects
(`agxw_agx3_job.c` `user_object`, the hand-off `agxw_g17_job_rebind`), all in
the fixed driver range `[0x10_0040_0000, 0x18_0000_0000)`: the compact objects
in `[0x10_0040_0000, 0x11_0000_0000)`, the USC pool in
`[0x11_0000_0000, 0x18_0000_0000)`, each followed by unmapped guard pages. The
objects are mapped GPU read-write in the client VM. The firmware graph, queues
and rings live in contexts 0/1 (`map_kernel`), never in a client VM.

## How each entry point is protected

- **Binds: not refused by the KMD.** The bind refusal this suite tests is the
  winsys's user-mode validator (`agxw_va_layout_range_is_user` over the
  published params). A client calling `D3DKMTMapGpuVirtualAddress` directly
  bypasses it. The KMD protects binds two ways:
  - a per-process `DxgkCbReserveGpuVirtualAddressRange` of the leaf-aligned
    part `[0x10_0200_0000, 0x18_0000_0000)` (`AppleAgxWddmProcess.c`); only
    its arithmetic is tested here, not the call;
  - the paging guard (`agxw_leaf_update_driver_span`), which keeps
    driver-range entries out of the hardware tables. Only the span arithmetic
    is tested here, not the conditions in `AppleAgxWddmPaging.c` that switch
    it on (leaf level, not the initial table write, not the system process).

  The driver range starts 4 MiB above `DRIVER_BASE`, inside the same 32 MiB
  leaf as the client's `[0x10_0000_0000, 0x10_0040_0000)`, so that leaf
  cannot be reserved. In the head `[0x10_0040_0000, 0x10_0200_0000)` a raw
  bind succeeds in VidMm and the guard silently drops its entries (the GPU
  faults on them). That protects the objects, but it is not a refusal.
- **Read and clean ranges** (v3/v5 submit records): refused by
  `agxw_profile_submit_private_validate`.
- **The DMA buffer**: refused by `agxw_dma_fetch_command_profile`
  (`agxw_dma_copy.c:60`, `agxw_profile_user_range` on the header and then on
  the payload) before the UAT walk.
- **Command pointers**: refused by `translate_covers`, at their first bytes
  only (VDM 4, scissor 8, depth-bias 8), the same as Linux.
- **The USC window**: refused by `agxw_profile_context_private_validate` at
  CreateContext. On J813 the base it checks never reaches hardware: the job
  always uses `USC_EXEC_BASE` 0x100_0000_0000 (review F5). This suite does not
  cover that path.

## What "equal to Linux" means here

Independent of the KMD: the user-window bounds `[0x4000, 2^42 - 0x8000)`,
`DRIVER_BASE`, `USER_END`, 16 KiB alignment and the USC rules
(`QueueUscWindow::validate`). Not independent: for the KMD-owned ranges, the
Linux side is configured with the KMD's own values. `reference.rs`'s kernel
range is `agxw_agx3_job.c`'s `KERNEL_START`/`KERNEL_END`, its driver-mapping
list is empty, and its `covers_range` always passes. So "Linux refuses them
too" holds by construction. The refusal evidence for those ranges is the C
verdicts alone.

## Failure modes

1. **vm_start/vm_end/vm_kernel_min_size differ from Linux.** Mesa then reserves
   and binds differently on Windows (the zero and scratch pages at 4 GiB were
   refused), and command-stream comparisons stop being clean. Caught by: the
   reference's `get_params` values against the C builder's bytes, and the
   params suite (no documented difference left for these three fields).
2. **A client page Linux admits is refused.** The zero/scratch pages
   `[0x1_0000_0000, 0x1_0002_0000)`, `vm_start`'s page, the last page below
   the driver range, the data and USC windows: refused by the winsys bind
   validator, a read range (`agxw_profile_submit_private_validate` v3/v5, the
   winsys's `agxw_submit_private_validate_layout`), the DMA fetch
   (`agxw_dma_fetch_command_profile`), or skipped by the paging guard. Caught
   by: the differential (every C verdict equals Linux's VM_BIND verdict on
   page-rounded ranges) and the guard check (pages skipped == pages inside
   the driver range).
3. **A KMD-owned range is admitted.** The driver range, any job object, any
   object's guard pages: admitted by the KMD as a read or clean range, a DMA
   buffer, a command pointer (`translate_covers`) or part of a USC window;
   admitted by the winsys as a bind; or written to the hardware twin by the
   guard. Caught by: the walk (every KMD-owned range, probed at its first
   byte, its last byte, straddling each edge, and whole; byte and page
   granular) and by the differential. The walk's artifact counts the KMD's
   refusals and the winsys's bind refusals separately.
4. **Edge off-by-one.** `<` for `<=` on a half-open interval admits the first
   or last page, or refuses the neighbour outside. Caught by: the walk's edge
   probes plus the differential's grid, which steps one byte and one page
   either side of every boundary.
5. **The winsys's driver range and the KMD's disagree.** Deriving the
   contract's internal range from `vm_kernel_min_size` (the 0698d39 rule) with
   Linux's 512 MiB gives `[0x17_e000_0000, 0x18_0000_0000)`, so the winsys
   would bind into `[0x10_0040_0000, 0x17_e000_0000)`. Caught by: the walk (the
   winsys verdict on every KMD-owned range) and a check that the layout from
   the published params equals the profile's private range; the earlier
   reply (`vm_start 0x10_0000_0000`, `vm_kernel_min_size 0x7_ffc0_0000`) must
   name the same range.
6. **The USC window widens with the user window.** With `user_start` at 0x4000
   a base at 4 GiB, or one off 4 GiB alignment, would pass where Linux's
   `QueueUscWindow::validate` refuses (base from `DRIVER_BASE`, 4 GiB
   aligned). Caught by: the USC differential over every 4 GiB-aligned base and
   off-alignment neighbours. One documented difference: a window overlapping
   the driver range (bases 0x10..0x17_0000_0000) is refused at CreateContext;
   Linux admits it at queue creation and refuses every command pointer into
   the overlap.
7. **Command pointers below DRIVER_BASE.** `translate_covers` lacked
   `user_range_contains`'s lower bound; with client pages now legal at 4 GiB a
   command could point there where Linux refuses. Caught by: the command
   differential (byte granular, against `user_range_contains` with the driver
   range as the reservation).
8. **The window's ends and wrap-around.** `[0, 0x4000)`, `[2^42 - 0x8000,
   2^42)`, and ranges whose end wraps past 2^64 admitted. Caught by: the grid
   (boundaries 0, 0x4000, USER_END, 2^42, 2^64 - page with sizes up to 4 GiB).
   No paging path refuses client PTEs there: a bind there is refused only by
   the winsys's validator. The KMD's read-range, DMA, command-pointer and USC
   checks refuse those pages, and none of them is KMD-owned.
9. **The reservation covers a client page or leaves a hole.** Caught by: the
   reservation plus the guard-covered head equals the driver range exactly and
   contains none of the zero/scratch pages. This is the reservation's
   arithmetic only; the `DxgkCbReserveGpuVirtualAddressRange` call is not run.
10. **Mesa refuses the new params.** `agx_m5_va_layout` (Mesa ab5e5ac02dc's
    rule, held in `run.py` as a transcription) must accept them and its driver
    window must contain the KMD's range. Caught by the params suite (Mesa
    header compiled) and by the Honeykrisp port host test (device open with
    the zero/scratch binds at 4 GiB).
11. **A KMD object moved.** Hardware evidence for the hand-off and scrub is
    only valid for the placements it ran with. Caught by: `OBJECTS` in
    `run.py` (hand-written) must equal the job replay's `x_objects` (also
    hand-written). The job suite checks those against the core's real leaves
    for one 256x256 job, and its VA1 test finds every non-client leaf of a
    device VM inside the driver range. Nothing is enumerated at runtime here.
12. **The verbatim Linux text drifted.** Caught by: each excerpt's lines and
    each file's SHA-256 pinned against `git show e50ba38:<path>`.
13. **A weakened check survives.** Caught by: mutants, each weakening one check
    in the C. A mutant counts as caught only when the suite's own comparisons
    fail on its output (a structural check, GET_PARAMS against Linux, the
    differential or the walk); a changed value that no comparison reads does
    not count.
14. **The DMA buffer reaches KMD memory.** The KMD copies the buffer at
    `DmaBufferVirtualAddress` through the client VM's UAT and parses it as a
    command stream. The client VM maps the driver objects GPU-readable, so the
    range check is the only thing between a client and KMD memory.
    - (a) *The check at `agxw_dma_copy.c:60` deleted or skipped.* A buffer at
      `pb_block0` (0x10_0040_0000) is walked, translated and copied. Caught
      by: DMA probes through `agxw_dma_fetch_command_profile` with the J813
      profile, as `AgxwSubmitG17Locked` calls it. The probes run over a real
      UAT image built with the UAT core's `ntasi_agx_uat_map_page`, in which
      every page each buffer touches, driver range included, is mapped
      GPU-readable. Without the check the walk succeeds. Also caught by the
      mutant `dma_range_unchecked`, which deletes the check.
    - (b) *Header checked, payload not (or the reverse).* The fetch makes two
      copies: the 16-byte header, then the payload. A buffer with a client
      header and a payload whose last byte is the range's first byte
      (`[a-16, a+1)`) needs the payload's check. A buffer with its header in
      the range's last 16 bytes and its payload outside (`[b-16, b+1)`) needs
      the header's check. Caught by: the walk's `straddle_low_byte` and
      `header_inside_high` probes.
    - (c) *Byte-edge off-by-one.* A buffer ending exactly at the range's first
      byte, or starting at its end, refused (a client break); one touching a
      single byte of the range admitted. Caught by: the walk's byte probes,
      and grid buffers that start, and that end, one byte and one page either
      side of every boundary.
    - (d) *Wrap.* `va + size` or `va + 16` past 2^64. Caught by: grid
      boundaries at 2^64 - page.
    - (e) *Refused for the wrong reason.* A translation, permission or header
      error masking a missing range check. Caught by: a refused probe must
      return exactly `AGXW_DMA_COPY_ERR_RANGE`, an admitted one
      `AGXW_DMA_COPY_OK`, with the payload bytes of the pages it maps.
    - (f) *KMD memory read even though the buffer is refused.* The check runs
      after the walk, or only one of the two copies is checked. Caught by:
      the replay counts every byte the fetch reads from a driver-range page.
      The count must be 0 for every probe.
    - (g) *A stub instead of the entry point.* The earlier probe called
      `agxw_profile_user_range` directly (review F2). Caught by: the replay
      links `agxw_dma_copy.c` and has no other DMA verdict.

    Not covered: `AgxwSubmitArgumentsValidate` (WDK-only), which refuses
    `DmaBufferSize <= 16` or `> 16 MiB + 16`, VA 0 and VA overflow. The
    probes stay within those sizes. A range larger than 16 MiB + 16 is probed
    "whole" as the largest buffer starting at its first byte. Also not
    covered: the G14 callers of `agxw_dma_copy_from_gpu` and the real TTBAT
    publication.
15. **The winsys USC verdict drifts unnoticed** (review F6). The winsys
    checks only the base page (`agxw_contract.c`: page aligned, inside the
    published window, outside the driver range). So it admits some bases the
    KMD refuses: below `DRIVER_BASE`, off 4 GiB alignment, a window over the
    driver range or past `USER_END`. That only changes where the error is
    reported, because the KMD refuses those bases at CreateContext. The
    failures that matter:
    - the winsys refuses a base the KMD admits, so CreateContext never
      reaches the KMD (a client break);
    - the winsys admits a base whose page is in the driver range or outside
      the window.

    Caught by: every USC case's winsys verdict must equal the base-page rule
    over the published layout, every base the KMD admits must be admitted by
    the winsys, and the bases admitted only by the winsys are counted in the
    receipt. Also caught by the mutant `winsys_usc_base_page_unchecked`.

## What this suite does not show

- That the KMD refuses a raw bind. It does not: see "Binds" above.
- That the reservation is made, or that the guard is switched on for every
  paging path. The level-1/2 directory writes, the initial-table write and
  the system process are unguarded (review F3, E).
- That a command's later reads stay out of the driver range. Command pointers
  are checked at their first bytes. A `vdm_base` of 0x10_003f_fffc passes,
  and the hardware's continuing reads run into `pb_block0` (review F7, the
  same as Linux).
- That the winsys and the KMD use the same contract version (review F8).
