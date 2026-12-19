# J813 G17 first render job (native triangle)

`drivers/AppleAgxWddm/core/agxw_agx3_job.c` runs the first GPU job of a J813
session (Apple M5, G17G, firmware 25G76) the way the public Linux M5 backend
does at `e50ba38b24140fc0751b811ea093c8f843bcec76`: generation 1 of
`M5Runtime::submit_application`, which also installs the TA (queue 10) and
fragment (queue 11) SKSM queues. It is original C, WDK-free, polled and
bounded, and it runs on top of `agxw_agx3_boot.c` once that reached RUNNING.
The job is the 256x256 native triangle the J813 Linux DRM path qualified on
2026-09-12 (18,432 foreground and 47,104 background pixels, RGBA SHA-256
`ce4e527e…0a13`). Its input is a PRIVATE Apple-derived bundle: it is loaded
from a local file at test time and never compiled in or committed.

## API

```c
int agxw_g17_job_run_triangle(struct agxw_g17_job *job, struct agxw_g17_boot *boot,
                              const struct agxw_g17_bundle *bundle,
                              const struct agxw_g17_job_ops *ops,
                              const uint8_t *gfx_data_view,
                              const struct agxw_g17_job_expect *expect);
void agxw_g17_sha256(const uint8_t *data, size_t size, uint8_t out[32]);
```

`ops->allocate(context, purpose, bytes, &memory)` returns zeroed, physically
contiguous, write-combined, never-freed memory (`cpu`, `physical`, `bytes`).
`gfx_data_view` is a read-only CPU view of the GFX `__DATA` region
(0x134000 bytes); on Windows map it uncached (`MmMapIoSpaceEx` with
`PAGE_READONLY | PAGE_NOCACHE`), which replaces Linux's `dc ivac` loop.
`expect` carries the operator-armed bundle SHA-256 and the expected RGBA
SHA-256 (`agxw_g17_triangle_bundle_sha256`, `agxw_g17_triangle_rgba_sha256`).
`job->trace` (`struct agxw_g17_job_trace`, fixed-width fields, 'G17J') is the
registry blob: placements, TTBAT[5] words, counters, registration and control
words at five points, scheduler, stamps, job list, signalled flags, poll
counts, oracle counts, both digests and the first failure.

## Sequence

Before publication (a failure returns an error; the session continues;
nothing is freed):

1. Admit: boot RUNNING, not faulted or crashed. Re-parse the bundle and check
   its SHA-256 before allocating anything.
2. User VM: owned 42/42 root plus a private empty upper root, a second
   `agxw_kernel_uat` mapper (range `[0x4000, 2^42 - 0x8000)`, non-global
   leaves) using the boot's UAT callbacks. Map the bundle's pages at their VAs
   in contiguous runs (RO `pa | 0x0080_0000_0000_0C8B`, RW
   `pa | 0x00C0_0000_0000_0C8B`); check the output pages still hold 0xa5.
3. Translate the triangle's UAPI values as `translate_render_command` and
   drm.rs:331-362 do (program tag bits stripped, RSRC_SPEC_HI dwords kept,
   `aux_fb_flags` 0x10c000, `store_pipeline_2` pairs, USC 0x7d4000/0x934000),
   with `require_range` against the user VM.
4. Claim context 5 (TTBAT[5] must be empty).
5. USC pool (aux range), parameter buffer, target memory, then compute
   storage, all 0x8000-aligned with unmapped trailing guards, at the
   placements in the J813 log. e50ba38 reserves the compute storage between
   the parameter buffer and the target; the logged kernel had none, so it is
   placed after the auxiliary page to keep every logged placement.
6. Job graph (FW_PRIV_RW at 0xffff_fc20_c100_0000, LOW alias 0x70_0030_0000),
   signals (submitted 2), PB page-list/metrics firmware aliases on the user
   backing, PM/scene/USC owner records, TA/fragment descriptors from the
   proven encoders plus the graphics_job.rs overrides.
7. Queue graph, one shared job list, SKSM rings (HIGH + LOW aliases), stamp-1
   entries, install/runtime configs, kicks, queue states, items, pointers
   (+0x40 = 1), shared control.
8. Attach PB slot 0 and UMA slot 1 (must be empty); invalidate.

After publication (never unwound; any failure drains four times, records
the state, stops both CPUs through `agxw_g17_boot_fault`, keeps everything):

9. Install: preconditions outer `[0,0,0]`, inner `[[0,0,1];2]`, progress
   `[2,0,0,0,0]`, registration empty; records 0/1, producer 2, doorbell
   `0x0083_0000_0000_000a`; 1000 x 1 ms for outer `[2,2,2]`, inner
   `[[1,1,1];2]` and the gfx-data registration.
10. Publish: preconditions again, clear `signalled`, TTBAT[5] (tagged user
    root, tagged empty root) under the handoff lock + TLBI, then producers
    +0x40 = 4, records 2/3, producer 4, doorbell.
11. Poll up to 200,000 x 1 ms for outer `[4,4,4]`, inner `[[4,4,4];2]` and
    `pair_complete` (2/2, linked 0, job list `[0, list]`, stamps
    0x100/0x100, signalled & 0xc00).
12. Read the 256x256 RGBA out of the output pages into `job->rgba`, run the
    oracle and compare the SHA-256.

## Repeatable offline validation

```sh
python3 integration/agx-wddm-g17-job/run.py --output build/g17-job-e2e-01
```

`run.py` builds `bundle-check.c` and `replay.c` with the production core
(job, boot, graph, kernel UAT, UAT, render and SKSM encoders, bundle) using
clang `-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined`, runs
both, re-checks the trace blob, the read-back RGBA and the mailbox transcript
in Python against the logged values, and writes `result.json` (source
hashes, input hashes, commands, check counts, failures, trace summary). The
private bundle and the Linux output are used from their local paths when
present (`--synthetic` forces the synthetic inputs) and are never copied;
without them the replay generates a synthetic bundle and pixels.

The replay reuses the startup model (`../agx-wddm-g17-boot/replay.c`, built
with `AGXW_G17_BOOT_MODEL_ONLY`) to reach RUNNING, then adds a firmware model
that walks TTBAT[0], TTBAT[1] and TTBAT[5] itself and checks, at the install
doorbell, every record byte for byte against an independent encoding from
the logged placements (queue states, items, configs, kicks, SKSM entries
via HIGH and LOW, descriptors, PB/UMA slots, PM/scene/USC owner words,
kernel leaf encodings), and at the draw doorbell the publish order, the
TTBAT[5] roots and private upper root, every bundle page and driver object
through TTBAT[5] (leaves, guards, directory, free list, page list, deflake
page byte-exact with the captured one) and the 0xa5 output. It completes
install and draw the way the log shows and writes the pixels through the
user-VM walk, using the Linux J813 output when present. One fault per case
then covers FAILURE-MODEL.md (its coverage table lists them).

Hardware values asserted (2026-09-12 log): the placements; counters and
registration before install; first install poll outer `[0,0,2]`; installed
registration `[[1, 0xfffffc2000390000, 0x70005f0000, 0x400000000, 0],
[1, 0xfffffc20003b0000, 0x7000610000, 0x400000000, 1]]`, scheduler pointers
`0xfffffc20c0018000`, control `[0x2040000, 0xc00]`; the unsolicited EP 0x20
`0x0042000000000000`; the type-1 event payload; completion 2/2, linked 0,
empty list, stamps 0x100, 0xc00; 18,432/47,104 pixels and the RGBA hash.

### Stage 1: tib_blocks per submit (0.19.19.0)

`stage1.c` (built and run by `run.py`, with `agxw_agx3_refusal.c`) reuses the
model through `AGXW_G17_JOB_MODEL_ONLY` for
`drivers/AppleAgxWddm/FAILURE-MODES-stage1-tib.md`. At every draw doorbell
the model requires fragment register 0x10051 and +0x1f38 to hold that
generation's `tib_blocks` (`jm.tib`), +0x1fac to be `0x300` under the forced
+0x1fb0 = 8, and every other TA and fragment byte to equal generation 1's;
it keeps the bytes. Sequences, on device VMs with split publication:

- cube-first: open with the cube shape (`sample_size_B` 8, tib 4), then
  triangle (0), cube (4), a generation without a command (4); tib 5, tib 8
  and a width change are refused before any write, with the evidence and the
  REFUSAL line (`agxw_g17_refusal_account`); then a triangle (0).
- handoff: triangle (0), cube (4), triangle (0) on VM A; scrub and rebind;
  cube (4), triangle (0) on VM B.
- open-refusal: an open at tib 8 is refused before any allocation.

The TA || fragment bytes of each generation (`stage1/*.bin`, `manifest.txt`)
must hash to `stage1-linux-descriptors.json`, the unchanged Linux Rust's
encoding of the same payloads, placements and generations (pinned by
`../agx-wddm-g17-translate`, op `job`). Nine job-core mutants (tib still
compared, width not compared, no cap, cap at `>= 4` and `> 8`, cap without
evidence, tib kept across a command, template not refreshed, stale
generation record) must each fail a `stage1` check, and the 0.19.18.0 core
(14c71e2) must fail with the triangle after the cube refused `-6` (boot 4b).

## Not ported or assumed

- Only generation 1: no `publish_next_application_job`, VM handoff
  (`rebind_vm`), target cache, or compute (queue 12). (Later drivers added
  generations, hand-off and, in 0.19.20.0, queue 12: the model runs it for
  `integration/agx-wddm-g17-compute-km`.)
- The UAPI command is the fixed triangle; the general Mesa command parser is
  not ported. Program-offset tag stripping is not exercised (the triangle's
  offsets are 8-aligned).
- The spec says the deflake viewport words are binary32 of the size; the
  Linux code and the captured page carry binary32 of half the size
  (0x43000000 for 256). The port follows the code.
- Context 5 is published with the boot's `tlbi vmalle1os`, stronger than
  Linux's `tlbi aside1os (5 << 48)`. Whether a guest-EL1 TLBI reaches the
  GPU's UAT under the hypervisor is still open.
- The firmware model is built from the spec and one hardware log; firmware
  behaviour beyond that log (timing, partial renders, recovery) is not
  modelled. CLPC GPU input (drm.rs:31-111) is not driven.
- The km wiring (registry arming, the gfx-data view, allocation callbacks,
  room in the platform's page-table pool for about seven more tables) is not
  part of this change.

## Hardware runs

Boot 57 (J813, 2026-11-09 02:15 EST, driver 0.17.2.0): the startup reached
RUNNING again and install matched the Linux log exactly: outer `[2,2,2]`,
inner `[[1,1,1],[1,1,1]]`, both registrations, scheduler pointers
`0xfffffc20c0018000`, control `[0x2040000, 0xc00]`, the unsolicited EP 0x20
`0x0042000000000000`. Two polls after the draw doorbell, role 0 report
channel 0 delivered a type-4 recovery record (the only channel-0 record).
Final outer `[4,4,4]` and inner `[[4,4,4],[4,4,4]]`, but scheduler completed
1 / linked 1, the job list still held the scheduler
(`[0xfffffc20c1008000, 0xfffffc20c1008098]`), stamps 0 and no 0xc00. The
job faulted at DRAW_POLL with the boot's REPORT error; both CPUs were asked
to stop and Windows stayed up. That run kept no record bytes and no image
(the file it wrote was the untouched job buffer), so the next run keeps the
report log, a post-mortem and the recovery classifier trace (0x200).

Boot 58 (02:39 EST, driver 0.17.3.0, recovery trace on): same course, but
the post-mortem copy of the retained output pages, taken after both CPUs
were asked to stop, is the triangle: 18,432 / 47,104 / 0 / 0 and SHA-256
`ce4e527e…0a13`, byte for byte the Linux J813 output. The GPU rendered it.
The only channel-0 record was the type-4 recovery with qword 12 = 0xb
(queue 11, fragment); role 0 traced the classifier 0x900, 0x902, 0x903
`[1,1,2,0]`, 0x4000909 `[1,0,1,0]`. Linux's notes read 0x902 as no active
work with the progress interval past its threshold. Completion was never
accounted (completed 1, linked 1, stamps 0, no 0xc00). Run 3 takes the boot
timestamp from the physical counter, pauses 2 s before the job, and reads
the firmware's event rings and progress state in the post-mortem.

Boot 59 (03:01 EST, 0.17.4.0: physical-counter timestamp, 2 s pause) failed
the same way; the guest counter lagged the physical one by only 84 ms.
Hardware event ring 0 held only the TA record 0x1413; Linux's success also
has the fragment's 0x1623. The fragment descriptor never got its end
timestamps.

Boot 60 (03:20 EST, 0.17.5.0, identical on the success path) COMPLETED:
stage DONE, outer `[4,4,4]`, inner `[[4,4,4],[4,4,4]]`, scheduler 2/0, job
list `[0, 0xfffffc20c0020000]`, signalled 0xc00, a type-1 record and no
recovery, oracle 18,432 / 47,104 / 0 / 0, RGBA SHA-256 equal to the Linux
J813 output. Completion is therefore intermittent (1 of 4). The visible
difference is in GFX1's power traces: every failure moved the GPU to
performance state 6 at job start (0x3000209 / 0x3000217 argument 6, then
0x300021d); the success ran in state 0 and changed state only after
completion. Receipts: windows-hardware/gpu-g17-job-0{1..4}/hardware-result.json.
