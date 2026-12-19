# agx-wddm-g17-va: the J813 client VA layout against Linux

Offline differential for the J813 (M5, T8142, G17G) WDDM KMD's client GPU VA
rules. Linux e50ba38's M5 rules come from `reference.rs`: verbatim excerpts of
`drivers/gpu/drm/asahi/{pgtable,util,file}.rs` and
`m5/{drm,command,vm_layout,live_boot}.rs`, SHA-pinned and compared line by
line with `git show e50ba38:<path>`. The KMD's verdicts come from the
production C: the GET_PARAMS builder, the J813 profile, the DMA fetch
(`agxw_dma_fetch_command_profile`, the call `AgxwSubmitG17Locked` makes), the
contract core the D3DKMT winsys compiles, the paging guard and the job's
`translate_covers`.

```
python3 integration/agx-wddm-g17-va/run.py --output build/agx-wddm-g17-va
```

Needs `clang`, `rustc` and the local Linux tree (`--linux`, default
`/path/to/aurora-silicon/linux`; only `git show` is used). Writes
`result.json` (the receipt: source hashes, every case class, mutants) and
`kmd-owned-ranges.txt` (every range the KMD owns in a client device VM, the
probes sent at it, and how many the KMD refused, the winsys refused and the
paging guard dropped).

## The layout

| | Linux e50ba38 (M5) | KMD before | KMD now |
|---|---|---|---|
| vm_start | 0x4000 | 0x10_0000_0000 | 0x4000 |
| vm_end | 2^42 - 0x8000 | 2^42 - 0x8000 | 2^42 - 0x8000 |
| vm_kernel_min_size | 0x2000_0000 | 0x7_ffc0_0000 | 0x2000_0000 |
| binds (winsys), read ranges, DMA buffers | user range minus the client's VM_CREATE range | [0x10_0000_0000, USER_END) minus the driver range | [0x4000, USER_END) minus the driver range |
| command pointers | [DRIVER_BASE, USER_END) minus the VM_CREATE range | [0, USER_END) minus the driver range | [DRIVER_BASE, USER_END) minus the driver range |
| USC window | 4 GiB aligned, from DRIVER_BASE | page aligned, from 0x10_0000_0000, not over the driver range | 4 GiB aligned, from DRIVER_BASE, not over the driver range (winsys: base page only) |

Binds are the winsys's rule; the KMD does not refuse a bind (see "What the
refusals cover").

The driver range is fixed: `[0x10_0040_0000, 0x18_0000_0000)`, the J813 first
job's VM_CREATE range, which the `vmcreate` cases prove Linux accepts. The
contract core names it (`AGXW_J813_DRIVER_START/END`) instead of deriving it
from `vm_kernel_min_size`, so the winsys's validator and the KMD agree whatever
that field says.

## Checks

- GET_PARAMS `vm_start`, `vm_end`, `vm_kernel_min_size` equal Linux's.
- Every compared case's verdict equals Linux's:
  - binds: the winsys validator, and the paging guard keeps exactly the
    driver-range pages from the hardware twin, in 4 KiB and 64 KiB leaf
    updates;
  - the pages a byte range touches: v3 and v5 submit records through the
    profile, v3 through the winsys;
  - DMA buffers through `agxw_dma_fetch_command_profile`, over a UAT image
    (built by the UAT core's `map_page`) that maps every page the buffer
    touches, the driver range included. An admitted buffer must return OK
    with the mapped pages' bytes. A refused one must return exactly
    `AGXW_DMA_COPY_ERR_RANGE`. No probe may read a driver-range byte;
  - command pointers;
  - USC bases, the KMD's verdict and the winsys's. The winsys's must equal its
    base-page rule, and every base the KMD admits the winsys admits too.
- Every KMD-owned range is probed at its first byte, its last byte,
  straddling either edge and whole. The ranges are the driver range, its
  compact and USC-pool parts, the per-process reservation and the guarded
  head, each of the 35 job objects, its guard pages, and both together. The
  probes and what refuses or drops them:
  - read range, v5 clean range, DMA buffer, command pointer and USC window:
    refused by the KMD;
  - bind and read range: refused by the winsys;
  - bind: its driver-range pages are dropped by the paging guard.
- Mutants, each weakening one check, must make one of these comparisons fail.

## What the refusals cover

- **Binds are not refused by the KMD.** The bind refusal tested here is the
  winsys's user-mode validator; a client calling
  `D3DKMTMapGpuVirtualAddress` directly bypasses it. The KMD protects binds
  in two ways:
  - the per-process VidMm reservation of `[0x10_0200_0000, 0x18_0000_0000)`;
    its arithmetic is tested, the call is not;
  - the paging guard; its span arithmetic is tested, not the conditions that
    switch it on.

  In the head `[0x10_0040_0000, 0x10_0200_0000)` a raw bind succeeds in
  VidMm and its entries are silently dropped. That protects the objects but
  is not a refusal.
- **What the KMD itself refuses** in all 110 ranges: read and clean ranges
  (submit records), DMA buffers, command pointers (first bytes only, as
  Linux) and USC windows (CreateContext; on J813 that base never reaches
  hardware, the job uses `USC_EXEC_BASE`).
- **"Equal to Linux" is independent of the KMD only for** the user-window
  bounds, `DRIVER_BASE`, `USER_END`, alignment and the USC rules. For the 110
  ranges the Linux side is configured with the KMD's own values (its kernel
  range is `KERNEL_START`/`KERNEL_END`, with no driver mappings and a
  `covers_range` that always passes), so Linux refuses them by construction.
- **The object table is hand-written.** `OBJECTS` must equal the job
  replay's `x_objects`, which the job suite checks against the core's leaves
  for one 256x256 job. Nothing is enumerated at runtime.

## Documented differences

- A USC window over the driver range (bases 0x10..0x17_0000_0000): Linux
  admits it at queue creation and refuses every command pointer into the
  overlap; the KMD refuses it at CreateContext.
- No paging path refuses VidMm PTEs in `[0, 0x4000)` or
  `[2^42 - 0x8000, 2^42)`. A bind there is refused only by the winsys's
  validator. The KMD's read-range, DMA, command-pointer and USC checks
  refuse those pages, and nothing the KMD owns is there.
- Linux refuses command pointers in the client's whole VM_CREATE range (Mesa:
  `[0x10_0000_0000, 0x18_0000_0000)`); the KMD's range is fixed from
  `0x10_0040_0000`, so `[0x10_0000_0000, 0x10_0040_0000)` stays the client's,
  as with the J813 reference's VM_CREATE. The driver range starts 4 MiB above
  `DRIVER_BASE`, inside the same 32 MiB leaf, not one leaf higher. That
  shared leaf is why the head has only the guard.
- The winsys checks only the USC base page, so it admits bases the KMD
  refuses (below `DRIVER_BASE`, off 4 GiB alignment, a window over the driver
  range or past `USER_END`). The KMD refuses them at CreateContext, so only
  error reporting differs.

Last run (rustc 1.99.1, Apple clang 21.0.0, arm64 macOS): PASS. 22,712 cases:
22,705 compared plus 7 VM_CREATE rows that only Linux answers. The compared
cases are binds 604 accepted / 3785 refused, byte ranges 1814 / 3027, DMA
buffers 1837 / 2550, command pointers 1252 / 3628 and USC bases 1117 / 3091.
Every verdict equals Linux's except the 8 documented USC bases; 3065 USC bases
are admitted only by the winsys's base-page check. 14/14 excerpts verbatim,
7/7 replay checks. 110 KMD-owned ranges, 3743 probes:
- 3193/3193 refused by the KMD (read, clean, DMA, command-pointer, USC);
- 1540/1540 bind and read probes refused by the winsys;
- 550/550 bind probes whose driver-range pages the guard dropped.

23/23 mutants caught by the comparisons, including `dma_range_unchecked`
and `winsys_usc_base_page_unchecked`.
