# J813 G17G GET_PARAMS: differential E2E

On a G17 render-only adapter the AppleAgxWddm GET_PARAMS escape returns the
616-byte `drm_asahi_params_global` of Mesa cd05d39's `asahi_drm.h`, built by
`drivers/AppleAgxWddm/core/agxw_agx3_params.c` from the SGX identity words the
G17 boot read (`agxw_g17_boot_trace`). The adapter identity (UMDRIVERPRIVATE)
takes its chip, generation, variant, revision and features from the same
record and announces `params_blob_size = 616`. `FAILURE-MODEL.md` (written
before the C) lists how it could be wrong.

```sh
python3 integration/agx-wddm-g17-params/run.py --output build/g17-params-e2e-NN
```

`--linux` / `--mesa` point at any clones containing Linux `e50ba38` and Mesa
`cd05d39` (read with `git show`, every file SHA-256 pinned; nothing is
fetched); `--no-mutants` skips the mutation runs.

1. `reference.rs` computes what Linux returns for a case: verbatim excerpts of
   `regs.rs` (`get_g17_id`, `split_core_masks`, `gpu_revision`), `m5/mod.rs`
   (the M5 probe gate), `m5/drm.rs` (`get_params`, `user_range`, `USER_END`),
   `gpu.rs` (`feature_flags` and the defaults it calls), `file.rs` (the
   GET_PARAMS initializer), `memacct.rs` (`limits_for`), `hw/mod.rs`,
   `pgtable.rs` and `fw/microseq.rs`, each compared line-for-line with the
   pinned file. The shim supplies the register window, the RAM size and the
   module parameter defaults (checked against `asahi_core.rs`).
2. `replay.c` runs the C core on the same cases. It is compiled against Mesa
   cd05d39's `asahi_drm.h` (every offset and width `_Static_assert`ed against
   the KMD struct) and `agx_m5_va.h`, and `--checks` verifies: Mesa's
   `agx_m5_va_layout()` accepts the reported VA window and its driver window
   contains the KMD's driver range; the M5 contract of
   `agx_params_m5_supported`; the identity equals the params; the shared escape
   validator admits exactly 592 and 616 for GET_PARAMS.
3. Pass requires, for every case: equal refusals (errno), and for accepted
   cases every field equal to Linux except the documented differences below,
   each equal to its exact Windows value (read from the J813 profile).
4. Mutation testing: one plausible mistake per field family and two in the
   escape validator must each be caught.

The artifact is `j813-g17g-params-kmd.bin` / `-linux.bin` (the J813 record,
the identity words the real J813 reports, from both engines) with its decoded
fields in `result.json`.

## Values (J813, one die, one cluster of 10 cores)

| Field | KMD | Source |
|---|---|---|
| features | 0x1 (SOFT_FAULTS) | Linux m5 minus VM_STATUS/VM_STATUS_MIRROR (no VM_STATUS group here) |
| gpu_generation / variant | 17 / 'G' | m5/drm.rs constants; the boot's family 0xb gate |
| gpu_revision | ID_VERSION[15:8] | measured by the G17 boot |
| chip_id | 0x8142 | m5/drm.rs constant (J813 profile) |
| num_dies / clusters / cores | ID_COUNTS_1 | measured by the G17 boot |
| core_masks[] | CORE_MASKS_G14X x3, split per cluster | measured by the G17 boot |
| max_frequency_khz | 0 | as Linux (no clock policy) |
| vm_start | 0x4000 | as Linux (m5/drm.rs user_range: UAT_PGSZ) |
| vm_end | 0x3ff_ffff_8000 | as Linux (USER_END) |
| vm_kernel_min_size | 0x2000_0000 | as Linux (file.rs VM_KERNEL_MIN_SIZE); the KMD's fixed driver range [0x10_0040_0000, 0x18_0000_0000) is named by the contract core, see integration/agx-wddm-g17-va |
| max_commands_per_submission | 1 | as Linux m5 |
| max_attachments | 16 | as Linux |
| command_timestamp_frequency_hz | 1e9 | as Linux (timestamps in ns; GET_TIME is ns) |
| usc_generation / gpu_hal_generation | 3 / 300 | as Linux m5 |
| memory_limit / client_memory_limit | 0 / 0 | no KMD ledger on G17 (Linux: 67 % / 50 % of RAM) |

Last run (rustc 1.99.1, Apple clang 21.0.0, arm64 macOS): PASS, 7697 cases
(1087 accepted by Linux and the KMD, 6610 refused by both with the same errno),
90221 fields compared, 19/19 excerpts verbatim, the Linux and Mesa struct bodies
identical, 19/19 replay checks, 28/28 mutants killed; three documented
differences (features, memory_limit, client_memory_limit). The J813 record
(ID_VERSION 0x0b022000, revision 0x20 = C0; ID_COUNTS_1 0x0011010a; masks
0x3ff/0/0; as measured by Windows boots 103-104, and Linux e50ba38's
GET_PARAMS on the J813 reports gpu_revision 0x20):
KMD bytes SHA-256 6540dd68..., Linux bytes (16 GiB of RAM) 6ea1acef...
