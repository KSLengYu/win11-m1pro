# J813 G17 first render job (native triangle): failure model

Written before the job runtime, as the workspace rules require. Reference:
public Linux `e50ba38b24140fc0751b811ea093c8f843bcec76` (m5/live_boot.rs
submit_application, m5/resources.rs 250-492, m5/resources/*, mmu/m5_context.rs)
and the J813 hardware log of 2026-09-12 (first job of a fresh session, native
triangle, RGBA SHA-256 `ce4e527e…a13`). The job runs once, synchronously,
inside the armed probe after the startup reached RUNNING.

## Input (private bundle, local only)

1. Load a bundle that is not the expected one: wrong size, magic, version,
   page size, dimensions, stride, pixel VA, FNV-1a-64 or SHA-256. The driver
   must also check the SHA-256 the operator armed it with.
2. Accept a page outside the two user windows, a misaligned or duplicate VA,
   a permission other than read-only/read-write, or output pages that are not
   read-write and pre-filled with 0xa5.
3. Compile the bundle into the driver, commit it, or leave a copy in any
   repository. It is read from a local file at test time only.

## User VM and context 5

4. Use a TTBAT context other than the lowest free application slot (5), or
   point its upper root at the kernel root instead of a private empty page.
5. Map user pages global, or with protections other than the Linux user
   leaves (read-only `pa | 0x0080_0000_0000_0C8B`, read-write
   `pa | 0x00C0_0000_0000_0C8B`).
6. Place driver objects without 0x8000 alignment or without their unmapped
   trailing guard pages, or overlap the bundle's pages.
7. Publish TTBAT[5] before the queues are installed, or after the draw
   producer moved; skip `dsb sy; tlbi aside1os (5 << 48); dsb sy`.
8. Add lower-root aliases (job graph, SKSM rings) without invalidating every
   context that names the lower root (contexts 0 and 1).

## Records

9. Encode any firmware record differently from Linux. The encoders are
   checked byte for byte against the unchanged public Rust separately; the
   runtime must feed them exactly the triangle parameters plus the
   drm.rs:331-359 adjustments and the graphics_job.rs overrides.
10. Point the TA and fragment queue states at different job lists.
11. Reuse a non-zero SKSM entry slot or command-pointer item.

## Sequence and completion

12. Install before the job graph and descriptor tables exist, or publish the
    draw before install completed (outer `[2,2,2]`, inner `[[1,1,1],[1,1,1]]`,
    registration in the firmware DATA view as logged on J813).
13. Treat counters alone as completion. Completion also needs submitted and
    completed 2/2, linked 0, job list `[0, list]`, stamps 0x100/0x100 and the
    0xc00 event bits from role-0 report channel 0, type 1.
14. Ignore a type-4 report, a crash notification or a timeout while waiting;
    loop without a bound (install 1 s, draw generation 1 up to 200 s at 1 ms).
15. Mistake the unsolicited EP 0x20 `0x0042000000000000` for an error.

## Lifetime and evidence

16. Free, unmap or remap anything after publication. Any failure after
    publication stops both CPUs (GFX then GFX1) and retains everything.
17. Run the job twice in one boot, or from an unarmed start.
18. Report success without the pixel oracle (18,432 foreground, 47,104
    background, 0 unexpected, 0 wrong) and the RGBA SHA-256 matching the
    Linux hardware output.

## Added while porting the runtime (2026-11-09)

Written before `core/agxw_agx3_job.c`, from a second reading of the same
Linux sources. None of these relaxes an item above.

Input and translation

19. Check the bundle SHA-256 after allocating or mapping anything, or not at
    all. The digest is checked first; a mismatch allocates nothing.
20. Translate the triangle UAPI values differently from Linux
    `translate_render_command` + drm.rs:331-359: keep the low three bits of a
    program offset, drop `RSRC_SPEC_HI` high dwords while the flag is set,
    keep the profile's `aux_fb_flags` 0x10c001 instead of 0x10c000, forget
    `store_pipeline_2 = store_pipeline` (and the partial pair), leave a
    non-zero Z/S stride, or accept a VDM stream, scissor, depth-bias array or
    program that is not mapped in the user VM (`require_range`).

User VM and context 5

21. Let the driver-object placements drift from the J813 hardware log
    (USC directory 0x11_0000_0000 and free list 0x11_0040_8000; PB blocks
    0x10_0040_0000, 0x10_0048_8000, 0x10_0051_0000; page list 0x10_0059_8000;
    metrics 0x10_005c_0000; scene 0x10_005d_0000; discard 0x10_005e_0000;
    target 0x10_005f_0000; tpc 0x10_0060_0000; deflake 0x10_0061_0000;
    status 0x10_0062_0000/0x10_0063_0000; aux 0x10_0064_0000). The compute
    storage that e50ba38 reserves between the parameter buffer and the target
    (absent in the logged kernel) must not move them: it goes after the
    auxiliary page.
22. Map anything into the application context's private upper root, or let
    a kernel VA translate through context 5.
23. Claim context 5 while TTBAT[5] is not empty (refuse before publication),
    or overwrite a slot that became non-empty after install (publish must
    refuse with BUSY, and that is after publication, so it faults).

Kernel objects

24. Map a new kernel object over an existing leaf instead of only absent
    leaves, or keep a lower alias that does not translate to the same
    physical page as its HIGH object; let the PB page-list/metrics firmware
    aliases differ from the user-VM backing.
25. Write the PB (slot 0) or UMA (slot 1) descriptor slot over non-zero
    contents.

Sequence

26. Unwind instead of faulting when a precondition fails after the
    descriptor tables are attached: Linux runs install inside its
    never-unwind closure, so a pre-install outer/inner/progress/registration
    mismatch, or a progress word that changed before the draw, stops both
    CPUs.
27. Publish the draw without clearing the accumulated `signalled` flags, so a
    stale 0xc00 satisfies completion.
28. Treat a doorbell send that cannot enter a full outbound FIFO as
    retryable: it is after publication and faults.
29. Write to the gfx-data view, or read it through a cached mapping without
    invalidation.
30. Poll generation 1 faster than once per millisecond (Linux met a
    fragment-queue recovery doing so).

Completion and output

31. Accept completion while only the TA queue retired (fragment inner
    counters behind), while the scheduler is still linked, or while the job
    list still names the scheduler.
32. Report success, or skip the fault, when a retired job's pixels fail the
    oracle or the SHA-256: every failure after publication faults.
33. Read the output before completion, or submit without first checking that
    every GPU-visible output page still holds 0xa5.

Lifetime

34. Free or unmap any job memory (user roots and tables, bundle copies,
    driver objects, kernel objects and aliases) after a refusal before
    publication. The job is single-shot; its memory stays retained because
    kernel mappings may already be visible to the running firmware.
35. Accept a run on a faulted or crashed boot, or a second job on the same
    boot (TTBAT[5] and the fixed kernel VAs are already taken).

## Added after the first J813 hardware run (2026-11-09, boot 57)

Boot 57 installed exactly as Linux logged, then the draw met a type-4
recovery record within two polls (scheduler completed 1, linked 1, list
still holding the scheduler, no 0xc00). The run kept too little evidence
to say why. These items cover the diagnostics added for the next run;
none relaxes an item above.

Report log (boot core)

36. Let capturing a report record change what is drained, the cursor
    written, or the error returned: the log is a copy taken after the
    record is read and before the cursor moves.
37. Overrun the log: channel 0 keeps the first 24 records, channel 1 a
    ring of the last 64; both counts keep counting past the capacity.
38. Lose which record was the recovery: the first type-4 record's index
    is kept separately.

Post-mortem (job core)

39. Read any job memory for diagnosis before both CPUs are stopped, or
    write any firmware-visible byte while taking it.
40. Let a post-mortem image look like success: the oracle counts and the
    output hash of the retained image are recorded, but oracle_passed and
    output_matches stay 0 and the result stays the first failure.
41. Take a post-mortem on a refusal before publication (nothing ran), or
    take it twice.
42. Read past an object: every copy is bounded by the object's own size.

Recovery tracing

43. Set any firmware trace bit except recovery (0x200); the power and
    submission classes need an idle drainer the probe does not have.

## Added after the second J813 hardware run (2026-11-09, boot 58)

Boot 58's post-mortem showed the triangle rendered exactly (18,432 / 47,104
/ 0 / 0, SHA-256 equal to the Linux J813 output). The firmware then raised
a type-4 recovery for queue 11 (record qword 12 = 0xb) with classifier
traces 0x900, 0x902, 0x903 [1,1,2,0], 0x4000909 [1,0,1,0]: Linux's notes
read 0x902 as "no active work, progress interval past its threshold". The
fragment stage's completion was never accounted (completed 1, linked 1).
Two behavioural differences from native Linux are removed next, and the
post-mortem reads the firmware views Linux's capture tooling reads.

Timebase and pacing (Windows glue)

44. Hand the firmware a boot timestamp in a timebase other than the live
    platform counter: under Aura the guest CNTVCT lags the physical
    counter by the hypervisor's stolen time; the physical (trapped
    CNTPCT) count is what native Linux's CNTVCT reads.
45. Run the job within milliseconds of startup (Linux's first job always
    came seconds later), or let the pause stop servicing both mailboxes
    and report rings, or exceed its bound; a poll failure during the
    pause means no job.

Post-mortem v2 (job core)

46. Read a firmware view through an address the kernel mapper does not
    translate to a page of a boot-graph buffer, or write any of it; a view
    that does not resolve is reported, not guessed.
47. Lose the timing: the counter at the draw doorbell and at the failure,
    and one adjacent (virtual, physical) counter pair, are recorded.

## Added after the third J813 hardware run (2026-11-09, boot 59)

Boot 59 (physical-counter timestamp, 2 s pause) failed the same way: the
image is exact, hardware event ring 0 holds only the TA record 0x1413
(Linux's success holds 0x1413 and the fragment's 0x1623), the fragment
descriptor never got its end timestamps, and the firmware's last-progress
stamp (DATA 0x125bf0) is just after TA end. The fragment stage drew every
pixel but never reached end-of-render. The guest's counter lags the
physical one by only 84 ms, so the timestamp change was not the cause.
The next run reads, after the stop, the GPU registers Linux's
read-m5-stopped-ksm.py reads, to see a fragment MMU fault or a stuck slot.

Stopped-register read (boot core)

48. Read any GPU register before both CPUs are confirmed stopped and
    quiescent (ASC +0x44 RUN and bit 5 clear, +0x48 & 0x23 == 0x22) and
    both GPU power domains read fully on; a failed guard reads nothing
    further and says which guard failed.
49. Write anything while reading: no queue selector (0x103a8), no GMMU
    bank selector (0xd800), no event acknowledgement (+0x20); the queue
    registers are read only when queue 11 is already the selected queue.
50. Read outside the list Linux verified on M5 hardware (SGX +0x21168..
    +0x21180, +0x10398, +0xc020..+0xc170 slot/fault/active/DM masks,
    +0x103a8, +0x21008/+0x21020/+0x21028, +0xd800, +0xd8c0).

## Generation N: repeating the job on the installed queues (2026-11-09)

Boot 60 completed generation 1; boots 57-59 did not, each after GFX1 moved
the GPU off performance state 0 right before the job (Linux's logs never
leave state 0). Linux `prepare_application_frame` + `rebuild_retired_frame`
+ `publish_next_draw` + `publish_graphics_records` repeat a retired job on
the same queues. Porting it is the first step of the WDDM submit path and
lets one boot measure many jobs. Written before the code.

Admission

51. Start generation N before generation N-1 fully retired: outer at the
    application head, inner `[[1+3(N-1)]x3]x2`, scheduler 2/0, stamps
    `(N-1)*0x100` for queues 10 and 11, job list `[0, JOB_LIST]`, 0xc00 —
    refuse (BUSY) before writing anything; or run past generation 1 after
    any failure, or past the results capacity.

Frame

52. Restore the descriptors from anything but generation 1's encoded
    template, skip clearing the scheduler's 0xc8 bytes, the scene record or
    the timestamps, or write the per-generation fields other than Linux:
    TA +0x7a0 = stamp (u64), +0x7a8 = N (u64), +0x8b6 = stamp (u32), +0x8c6
    = 1 << 40 | N; fragment +0x2150 = stamp, +0x2160 = 1 << 40 | N; stamp =
    N * 0x100.
53. Host-write a completion stamp: the previous stamps stay until firmware
    supersedes them.

Queues and records

54. Write a non-empty SKSM entry slot (N < 256) or a non-empty item slot
    (absolute < pointer count), or place them differently from Linux:
    entry from prepare_entry(stage, N), kick tags (dm, queue, 2, N, 1) at
    config + 0x200, items at absolute = 1 + 3(N-1) + {descriptor, config +
    0x100, config + 0x200}, both pointer heads 1 + 3N at +0x40.
55. Publish the two outer records before the queues are updated, at any
    index but the application head, or move the producer to anything but
    head + 2 (mod 256); keep stale signalled bits.

Draw and evidence

56. Poll without draining, faster than 50 us or without a bound (10 s), or
    treat a recovery, a crash or a timeout as anything but a fault.
57. Claim generation N drew without first refilling the output pages with
    0xa5 (only after retirement was verified, before its records), or read
    them before its completion.
58. Lose a generation's evidence: each records its status, polls, oracle,
    hash, draw and completion counters and GFX1's decisions while it ran
    (0x3000209 updates and last state, 0x300021d events).

## GPC performance-state fields (after boot 62, 2026-11-09)

Every failure (boots 57-59, 62) coincides with GFX1's limiter engaging
(0x3000209 state 5, 6 or 25 and 0x300021d carrying 74, the target of the
startup data's thermal/power block); the one completion and all of Linux
stayed at 0. Native 3D submit copies bit 0 of SGX 0xe0141c into fragment
+0x2104 and the low nibble of SGX 0xe01480 into +0x210c; Linux's M5 path
leaves both 0, which only matters once the limiter engages.

59. Copy anything but those bits, into other offsets, or sample them earlier
    than the draw publication (native copies at submit); generation N must
    re-sample after restoring the template.
60. Sample them while the GPU is off, after a stop, or write any register;
    lose the raw values (the trace keeps both, per job the generation record).
61. Change the descriptors when both read 0: they must stay byte-identical
    to Linux's (the zero case is today's behaviour).

## Live register capture at the stall (2026-11-09, after boot 66)

Boot 66's 0x203 trace matches Linux's first correct triangle up to the TA
return; Linux then raises event 0x200000 again and dispatches the fragment
stage, J813 under Windows never does, and the watchdog fires 42 ms later,
although the fragment pixels are correct. The post-stop register read was
skipped in every run (ASC status 0x6c/0x6e fails Linux's quiescence guard).
The same registers are therefore read live, at the failure, before the stop.

62. Read anything but Linux's list (event producers, selected slot and its
    fault/active/DM masks, command/queue pointers, state/time/progress, the
    selected queue and its enable/stamp/completed only when queue 11 is
    already selected, the selected GMMU bank's fault info), write any
    selector, or read while the GPU power domains are not fully on.
63. Take the live capture anywhere but a failure past publication, after
    the stop request, or twice; or let it change what follows (the stop,
    post-mortem and results are as before).

## Split TA/fragment publication (2026-11-09, after boot 69)

Boots 66 and 69 traced the same collision. The firmware's TA bookkeeping
(pause bit 0x10, event 0x46) starts about 990 ticks after the TA ends, and
the fragment stage, started 10 ticks after the TA, needs about 970 ticks
at those clocks. It drew every pixel but never posted completion. In
Linux's trace the fragment ends about 900 ticks before that bookkeeping.
Our PMC floor makes the firmware about 2.3x faster than Linux; the GPU is
only about 1.36x faster. An opt-in split publishes the TA record alone,
waits until the TA has finished and the firmware has had time to settle,
then publishes the fragment record. It is a diagnostic, not a fix.

64. Publish anything for queue 11 (its inner head or its outer record)
    before the TA record has been consumed (outer consumers equal the
    producer), the TA end timestamp is nonzero, and the settle has been
    stalled after that; or let queue 11's head move in the first step. The
    TA's stamp is not part of this rule (item 89).
65. Wait without a bound or without servicing the firmware, or wait with
    Windows sleeps inside the driver (their granularity cost 4.6-43 ms a
    frame on boot 72). The TA wait is part of agxw_g17_job_service (items
    71-74): each call runs the boot poll (recovery or crash fails closed)
    and checks the rule once; only the settle is stalled. The caller's
    cadence sets the latency (the WDDM poll worker, or 1 ms in run_next
    and run_triangle). A generation that times out before its TA retired
    (200000 service calls for generation 1, 10000 after) fails with
    TIMEOUT and detail tag 0x5354 ('ST'), with the full evidence (live
    registers, stop, post-mortem), as a draw fault does.
66. Ring other than one doorbell per record: split rings TA then fragment
    (two per generation); off rings one, as before.
67. Change anything else. Off: records, items, descriptors, doorbells and
    trace are identical to today (every existing case passes unchanged). On:
    each record's bytes equal the paired publication's; only the producer
    steps and the timing differ.
68. Lose the timing evidence: the trace keeps the delay, the polls to TA
    done, the TA end timestamp seen, and the counter at both doorbells; each
    generation record keeps the same for its draw.
69. Turn it on by default for the replayed triangle: AgxwG17JobSplitUs
    defaults to 0 (off); its value is the settle stall, capped at 2 ms.
    (The WDDM submit path, checkpoint 2, splits by default.)
70. Split generation N differently. Each generation follows 64-68, after its
    TA timestamps are re-zeroed and against its own outer index.

## Non-blocking submission for the WDDM path (checkpoint 2, 2026-11-09)

WDDM's SubmitCommand must return at once, and the existing 2 ms completion
poll worker drives progress. `agxw_g17_job_submit` publishes a generation
and returns. `agxw_g17_job_service` advances it: it publishes the fragment
record once the TA has retired, then reports retirement. `run_next` becomes
submit plus a service loop.

71. Block in submit on GPU progress, or accept a submit while another
    generation is in flight, after a fault, or before generation 1
    retired. A refused submit writes nothing and the session continues.
72. Publish the fragment record from service before the TA rule of item 64
    holds, twice, or after a fault. A service call may stall only the
    settle (at most 2 ms); otherwise it returns at once.
73. Report a tag before its generation's pair completes (both stamps
    generation x 0x100, scheduler retired, outer and inner heads), report
    it twice, or lose it. With an expectation, the read-back, oracle and
    hash run once, at retirement.
74. Let a recovery, crash or bounded timeout seen by service pass as
    progress. It faults with the full evidence (live registers, stop,
    post-mortem, generation record) and every later call is refused.
    The bound is 10 s per generation, as before.
75. Accept a command that does not translate, or that changes the target
    dimensions, layers or samples set at generation 1. It is refused before
    any write. A NULL command repeats the previous one.
76. Change paired behaviour: with the split off, submit publishes both
    records and service only waits for completion.
77. Refill the output with the 0xa5 sentinel without an expectation. Only
    the test path (an expectation given) refills and reads back.

## Opening on a device VM the job does not own (checkpoint 2, 2b)

In WDDM the device's VM belongs to VidMm and the WDDM device. VidMm owns
its page tables; SetRootPageTable publishes TTBAT[context]; the client's
allocations are already mapped. `agxw_g17_job_open` adopts that VM through
the device's mapper. It translates the first submitted command against the
client's mappings, builds the driver objects in the private range
[0x10_0040_0000, 0x18_0000_0000), and installs the queues. Generation 1 is
then an ordinary submit.

78. Map a driver object over a page the VM already maps (a client
    allocation) or outside the private range. That is refused (MAPPING),
    and no client mapping is ever overwritten.
79. Start generation 1 before the owner published the VM: submit refuses
    (ERR_STATE, nothing written) until TTBAT[context] holds the VM's
    ttb0/ttb1.
80. Write TTBAT, or take the handoff lock, for a VM the job does not own.
81. Build objects for a first command that does not translate against the
    client's current mappings. It is refused (TRANSLATE) before anything is
    allocated.
82. Accept a context outside 5..62, an unconfigured mapper, or a geometry
    other than 42/42.
83. Change the own-VM path (run_triangle, the probe): every earlier case is
    unchanged.
84. Let two sessions share a TTBAT slot. Each open (own VM or device VM)
    reserves its context in the boot session and a second open on the
    same slot is refused (BUSY) before anything is allocated; reservations
    last until reboot, as the jobs do.
85. Let a submitted command name driver memory. The driver's objects (USC
    pool, parameter buffer, target memory, statuses, auxiliary) are mapped
    in the same VM, so a range check that only asks "is it mapped" would let
    a depth/stencil store, query or array point at them. Every address the
    translator checks must lie outside [0x10_0040_0000, 0x18_0000_0000) for
    any access; the command is refused (TRANSLATE) before any write.

## Job memory made ahead of the open (0.19.9.0, after boots 90-91)

The device-VM open asked for ~46 MiB of contiguous write-combined memory in
41 allocations inside SubmitCommandVirtual, under DeviceLock, and took 9.2 s
(render-start FAILURE-MODEL.md A7). The WDDM driver now makes those blocks
ahead of time from `agxw_g17_job_memory_plan`.

86. Prewarm something other than what the open asks for. The plan is the
    exact (purpose, bytes) sequence of a successful device-VM open for a
    first command's geometry (only the target and TPC sizes depend on it;
    256x256, one layer, 32x32 utiles: 41 requests, 46,809,088 bytes). It
    shares its size tables with the builders, and the replay checks that
    the recorded `ops.allocate` sequence of a real open equals it.
87. Hand a prewarmed block out twice, hand out one of another size or
    purpose, wait for the prewarm, or zero memory twice inside the DDI.
    `agxw_g17_job_pool_take` returns only a READY block of exactly
    (purpose, bytes) and marks it TAKEN; anything else is a miss that the
    platform allocates live. A taken slot can be claimed once for a refill.
    `AGXW_G17_JOB_ZEROED` tells the open that every block is already zero and
    unwritten, so it is not zeroed again.

## How far a stalled generation got (0.19.10.0, after boot 95)

Boot 95 crashed in dxgkrnl's TDR handling after `JOB_SUBMIT` with nothing
journaled (render-start FAILURE-MODEL.md A9). The WDDM poll now journals a
STALL record at 700 ms and 1500 ms with the job's progress.

88. Probe progress in a way that changes the job, reads the wrong words,
    or hides a stall in the trace. `agxw_g17_job_stall_progress` reads only
    what service reads anyway. It makes no firmware call and no
    firmware-visible write. It reads:
    - the outer consumers and producer, and the inner pointers;
    - the TA and fragment stamps (signals STAMPS_A + 10/11 * 4) against
      generation * 0x100;
    - the TA end timestamp;
    - the scheduler's submitted, completed and linked words;
    - the session's signalled bits;
    - stage, phase, polls and the faulted flags.

    With `snapshot_trace` it also refreshes the trace's FINAL snapshot and
    completion words, so a persisted AgxwG17JobTrace shows the stall. stage
    stays DRAW_POLL and failed_stage stays 0, so it reads as unfinished.
    Retirement or a fault overwrites the FINAL slot again.

## The split rule waited for a stamp the firmware writes later (0.19.11.0, after boot 97)

Boot 97 (0.19.10.0, render-start A10) submitted generation 1 on the device
VM with the split on. At 710 ms and 1509 ms the probe showed the TA record
consumed (outer 3,3,3), the TA pointers at 4, the TA end timestamp landed
and the scheduler at completed 1, linked 1. The TA's stamp (signals
STAMPS_A + 10 * 4) was still 0, so the fragment record was never published
and TDR fired. Commit 1cfc4c3 had added "the firmware wrote the TA's stamp"
to item 64 after boot 72. Boot 72's 32/32 ran the rule without it. The
firmware writes both stamps only when the pair completes. Boots 71 and 72
show [2,0x100,0,0x100,0] only in the final snapshot. Boots 66 and 69 (TA
retired, fragment stuck) and boot 97 kept them 0. The descriptors and the
translator were not at fault: the job core writes the stamp targets and
values after translation (the translator refuses client timestamps), and the
first submit encodes 0x100 for generation 1, which is what the rule
expected.

89. Make the fragment record wait for anything the firmware writes only
    after the fragment ran. The split rule (item 64) is the TA record
    consumed and the TA end timestamp landed. The stamps are checked only
    by completion (item 73). Also: let a generation's descriptors name stamp
    or timestamp words, or a stamp value, other than the ones those checks
    read, whatever the client's command held. Before each TA record goes
    out, the core checks this itself and fails closed (ENCODE, detail
    0x89000000 | stage << 16 | generation, stage 0 TA, 1 fragment). TA +0x8a6/+0x8ae and fragment +0x2140/+0x2148 must point at
    signals STAMPS_A/B + queue * 4. +0x8b6/+0x2150 must hold generation x
    0x100, +0x8ba/+0x2154 the queue. TA +0x8fe/+0x906 and fragment
    +0x2198/+0x21a0 must point at graph TIMESTAMPS and TIMESTAMPS + 8.

## Successive devices in one boot (0.19.12.0, after boot 98)

Boot 98 ran the D3DKMT client twice (render-start A11). The first device
(slot 5) drew a Linux-matching image; DestroyDevice redirected TTBAT[5] to
its empty root and retained the job. The second device got slot 6, and its
first submit opened a second session. That open took 37 pool blocks and
mapped its user objects, then `map_kernel` in `build_job_graph` found
JOB_HIGH already mapped: MAPPING at JOB_GRAPH (the journal keeps 24 bits of
the detail, and 0xfffffc20c1000000 ends in zeros). The graph, signals,
queues, job list and SKSM rings sit at fixed kernel VAs; queues 10/11, PB
slot 0 and UMA slot 1 are fixed; install expects the CL_2 ring at 0 and
queues 10/11 unregistered. All of it stays with the first session until
reboot. Moving the VAs alone would have failed at attach (PB/UMA slot busy)
or, past publication, at install, which faults the session.

90. Open a second job graph in a boot, or hand the retired one to another
    VM in a way the firmware can see. `agxw_g17_job_open` refuses BUSY at
    JOB_GRAPH (detail 0x900000 | claimed contexts >> 5) before allocating
    anything when JOB_HIGH, QUEUE_HIGH or ENTRY_HIGH has a leaf. The next
    device takes the retired session over instead, as Linux e50ba38 does
    (resources.rs `hand_off_application`, graphics_job.rs `rebind_vm`,
    m5_context.rs `rebind`: "keeping the context number").
    `agxw_g17_job_rebind`:
    - runs only when `agxw_g17_job_handoff_ready`: published, the last
      generation retired with every retirement condition, nothing in
      flight, not faulted, the boot running;
    - keeps the job's context. The installed channel configs, the
      descriptors and the SKSM entries name it, so another slot is
      ARGUMENT;
    - checks that every page and guard page of every driver object is free
      in the new VM before mapping any (MAPPING otherwise, nothing mapped).
      Then it maps each object at its VA, with its backing and RW leaf, and
      verifies the leaves. Nothing firmware-visible is written, freed or
      remapped;
    - makes the next generation carry the new VM's command. NULL is STATE:
      the old command names the old VM's client memory. Every generation
      also checks that TTBAT[context] names the bound VM (STATE otherwise;
      item 79, now for every generation).

    The firmware then sees what a same-VM generation N+1 sees, except
    TTBAT[context]'s root. In 0.19.12.0 the new VM also inherited the old
    one's driver scratch (PB, USC pool, target memory) unzeroed; item 91
    scrubs it. The target memory keeps the first command's size; another
    size is refused (item 75).

## Hand-off scrub (0.19.13.0, security review of 0.19.12.0)

An automated review of 2f9658e (HIGH, cross-tenant disclosure): the rebind
maps every driver object into the next device's VM at the same VA and
backing, RW. If that device belongs to another process, its shaders can
read whatever the previous client's work left there: PB blocks (tiled
vertex data), tile maps, statuses, metrics, the 38 MiB of USC blocks
(shader private memory), the compute storage. The driver range is not
client-addressable by commands (item 85, render-start F1a), but a shader
computes its own addresses. The previous client could also have written
the allocator state there (USC directory and free list, PB page list),
since all of it is mapped RW in its VM too.

91. Let the next VM see anything the previous one's work left, or let
    the reset break the firmware. `agxw_g17_job_scrub` returns the session
    to what a fresh `agxw_g17_job_open` builds before any other VM can map
    it, and the rebind refuses a session that is not scrubbed. The table in
    `agxw_agx3_job.c` classifies every object. Ways it could fail, and the
    guard for each:
    - An object a client VM maps is missed. The scrub walks the same
      `user_objects` list the rebind maps (35 objects, 46,088,192 bytes for
      the 256x256 geometry) and zeroes all of it.
    - Zeroed but not re-initialized: the USC directory and free list, the
      PB page list and the deflake page would be empty, and the firmware's
      allocators would fault. The scrub re-runs the open's own encoders
      (`encode_usc_pool`, `encode_page_list`, `encode_deflake`), the same
      functions the open calls.
    - The lists reset without the firmware's ring state. In 0.19.13.0 only
      the USC owner went back with them; item 92 (boot 101) shows the ring
      counters in PB slot 0 / UMA slot 1 must go back too.
    - Kernel-only bytes holding the previous client's data flow on: its
      command's values in the graph descriptors (and the host template),
      the USC statistics, the timestamps and the host RGBA copy are zeroed.
      The next generation must carry the new VM's command, which encodes the
      descriptors anew before its doorbell (item 90).
    - The scrub disturbs what the queues hold across generations. The
      scheduler block (the retirement proof), signals, queues, job list,
      SKSM rings and outer ring are not written. The session stays
      handoff-ready.
    - The scrub runs while work may still use the objects: refused (STATE,
      nothing written) unless `agxw_g17_job_handoff_ready`.
    - The scrub runs while the previous VM can still reach them: refused
      (STATE, detail 0x5c2b00 | context) while TTBAT[context] names the
      bound VM.
    - A rebind without a scrub: STATE, detail 0x910000 | scrubs, nothing
      mapped. A rebind that maps anything consumes the scrub, so every
      hand-off needs its own (a failed rebind leaves aliases behind).
    - The writes are not complete when the next VM's TTBAT and leaves
      appear: the scrub ends with the platform barrier (the DSB SY the WDDM
      ops use for write-combined memory), and the WDDM driver scrubs before
      the next device exists (render-start A12).
    - The cost lands in a submit (render-start A7's watchdog). A bounded
      memset of 46,088,192 bytes; the core leaves the timing to the caller
      and the WDDM driver never calls it from a submit.
    - The requirement is switched off by accident or by a client. It is
      fail-closed: only a build compiled with
      AGXW_G17_BRINGUP_UNSAFE_HANDOFF honours AGXW_G17_JOB_UNSAFE_NO_SCRUB
      (`agxw_g17_job_scrub_enforced`); any other build ignores the flag and
      requires the scrub. With the opt-out honoured, the hand-off is
      0.19.12.0's (render-start A12: the admin-only driver-key DWORD
      AgxwG17HandoffUnsafeNoScrub, set by the bring-up arm step).

    0.19.13.0 kept the PM records and both descriptor slots; item 92
    replaces that part.

## The scrub left the rings' counters behind (0.19.14.0, after boot 101)

Boot 101 (0.19.13.0, run 33): device 1 drew 8/8; DestroyDevice journaled
REDIRECTED, SCRUB (2813 pages, 5122 us), RETAINED. Device 2 took the job over
(CREATE_DEVICE HANDOFF generation 8, JOB_OPEN HANDOFF OK). Its generations
1-5 matched the Linux image; generation 6 retired normally (no fault, fence 6
in 121 ms) with 864 wrong pixels: 27 groups of 8x4 pixels, x aligned to 8 and
y to 4, every one a clear-colour (16,16,16,255) pixel stored as (0,0,0,0); the
triangle was intact. 0.19.12.0 (no scrub) drew 16/16 on devices 2 and 3 in
boot 100.

92. Rebuild an allocator's lists without its ring state. The native driver
    loads each pool's ring counters into its descriptor before every submit
    and stores them back on completion (Linux g18/fw/submission.rs, decoded
    from the 25G83 kernelcache: halLoadPBDesc/halStorePBDesc, the PB
    counters in descriptor words 2/3; halLoadUMADesc/halStoreUMADesc, the UMA
    ring counters, from a pool state whose fields sit where the USC owner's
    do). g17/fw/buffer.rs reload_descriptor resets both PB counters whenever
    the page list is rebuilt. 0.19.13.0 rebuilt the USC directory, free list
    and owner and the PB page list but kept PB slot 0 and UMA slot 1, so the
    firmware went on from device 1's ring positions over lists that held only
    the open's prefix.
    - Reading of boot 101: the 8x4 groups are 32-pixel thread groups, and
      only background (clear) pixels were lost, the per-thread-group USC
      allocations that the background program uses. That fits the USC ring
      running past the rebuilt 0x2600 units at the sixth render better than
      the PB (a bad PB page would lose tile lists, the triangle with them).
      The receipts hold no allocator state, so this is a reading, not a
      measurement.
    - Fix: the scrub is a fresh open, by the open's own encoders:
      `encode_usc_pool`, `encode_page_list`, `encode_deflake`,
      `encode_allocator_records` (the PB manager records, scene 1 and the
      USC owner, factored out of `build_job_graph`) and `encode_slots` /
      `write_slots` (factored out of `attach`), over zeroed objects and a
      zeroed [PM, timestamps] graph range. PB slot 0 and UMA slot 1 go back
      to their open values with the lists, and the PB control's host reset
      request (+0x60 = 1, g17/fw/buffer.rs Control) is set again.
    - Placement (the client-writable lists): Linux puts the USC directory,
      free list and blocks and the PB page list in the application VM,
      PROT_GPU_SHARED_RW (m5/resources/graphics_usc.rs new_in_range,
      parameter_buffer.rs new_reference via graphics_memory.rs
      allocate_compact), and the hardware reads them through the client VAs
      the descriptors carry. Nothing moves; a client's writes there are
      overwritten by the rebuild before another client can see them.
    - Evidence offline: the replay's firmware model keeps both rings' counters
      in the slots and takes from the lists each render (720 USC units and 2
      PB pages per render). 720 is fitted: it is the rate that puts device
      B's sixth render past the rebuilt prefix after device A's eight. So the
      replay shows the mechanism is consistent with boot 101 and that the fix
      removes it under that model; it is not an independent measurement. The
      shipped 0.19.13.0 core (42ae01e), run against it by `run.py`, draws
      device B's generations 1-5 and gets the sixth wrong with no fault.
    - Not proven: that the M5 firmware takes the counters from the slots
      rather than a private cache (G15's managers are ASC-cached, Linux
      g15/pools.rs, and are reset only through a firmware re-initialization).
      If it caches them, this fix fails like 0.19.13.0 and the hand-off has
      to keep the lists instead.

## Replay coverage

`replay.c` drives the production job core against the startup model plus a
firmware model and injects one fault per case. Item -> case:

| Items | Cases |
|---|---|
| 1, 19 | bundle SHA-256 mismatch (nothing allocated) |
| 2 | bundle-check (synthetic refusals), bundle page walk vs data |
| 4, 22 | happy path: ctx 5, empty private upper root, kernel VA absent via ctx 5 |
| 5 | happy path: every user leaf checked through TTBAT[5] |
| 6, 21 | happy path: logged placements, guards unmapped, no overlap |
| 7, 23 | ordering monitor; TTBAT[5] busy before claim; busy after install |
| 8 | ordering monitor: TLBI after the last lower alias, before install |
| 9, 20 | happy path: descriptors, SKSM entries, configs, kicks, queue state, tables compared byte for byte with an independent encoding from the logged values |
| 10 | happy path: both queue states name one job list |
| 11 | happy path: SKSM slots and items zero beyond the published ones |
| 12, 26 | install never/no registration/bad control/wrong pointer; pre-existing registration; outer not zero; progress changed |
| 13, 31 | no 0xc00, no report, wrong stamps, linked stuck, list not empty, fragment stuck |
| 14 | recovery during install and draw, crash during install and draw, corrupt cursor |
| 15 | happy path: unsolicited EP 0x20 message ignored |
| 16, 34 | every case: nothing freed, mappings intact, stop order GFX then GFX1 |
| 17, 35 | second run, run on a stopped boot |
| 18, 32 | wrong pixels (oracle), off-by-one pixels (hash) |
| 24 | second job on the same boot (fixed VAs taken) |
| 27 | stale 0xc00 drained before the draw does not complete it |
| 28 | outbound FIFO full at the install doorbell |
| 29 | the job takes `const` gfx-data; the model checks its bytes are unchanged |
| 30 | happy path: every job poll sleep is at least 1 ms |
| 33 | happy path: model reads 0xa5 in every output page at the draw doorbell |
| 34 | allocation failure, page-table allocation failure |
| 36, 37 | every case: log counts equal the drained totals; many trace records: ring keeps the last 64 in order, job still succeeds |
| 38 | recovery report during draw: the type-4 record is logged and indexed |
| 39, 41, 42 | every fault: post-mortem taken once after the stop, objects equal retained memory; every refusal: none taken |
| 40 | every fault: never success; recovery during draw: 0xa5 image counted only in the post-mortem |
| 43 | boot core refuses any trace bit but 0x200 (agxw_agx3_boot.c argument check) |
| 46 | recovery report during draw: every firmware view resolves and equals the model's memory at its VA (an unresolved view is reported by page index; not modelled) |
| 47 | recovery report during draw: doorbell and failure counters recorded, failure after doorbell |
| 44, 45 | Windows glue only (hardware run); not modelled |
| 51 | generation 2 before retirement (scheduler linked): refused, no write, session continues; no generation after a failure |
| 52, 53, 54, 55, 57 | generations 2..6: model checks at each doorbell the outer records, items, kicks, stamp fields, cleared scheduler and timestamps, descriptors restored from generation 1, previous stamps untouched, output refilled with 0xa5 (a wrong stamp field is caught: mutation run) |
| 56, 58 | recovery in generation 2: fails closed with the full fault evidence and a generation-2 record; every generation records polls, oracle, hash and counters |
| 59, 60 | nonzero GPC words: raw values recorded per generation, bits copied to +0x2104/+0x210c at every doorbell (a wrong offset is caught: mutation run), copy off leaves zero; the model refuses the reads while off or stopped |
| 61 | happy path: both words read 0, descriptors byte-identical to the independent encoding |
| 62, 63 | every fault: the live snapshot holds the listed registers read while both CPUs ran (RUN set), once; happy path and refusals: no live read |
| 48 | after a job fault: registers read with the guard passed; CPU still busy after the stop: nothing past the ASC status read |
| 64, 66, 67 | split: model checks at the TA doorbell queue 11's head unmoved, producer +1 and the TA record equal to the paired one; at the fragment doorbell the TA retired (not stamped: the model stamps with the pair, item 89) and the delay serviced, then the full paired checks (head moved early, no wait, no settle: mutation runs caught) |
| 65 | split: TA never retires: bounded at generation 1's 200000 service calls, tag 'ST', post-mortem, no fragment doorbell; recovery while waiting fails closed before the fragment record; no short sleeps, settle stalled |
| 68, 70 | split: trace version 2 and every generation record keep delay, polls, TA end and both counters; generations 2..4 split the same way |
| 69 | split settle 1 us runs as 1 us, 1 s is capped at 2 ms; off by default (every paired case unchanged) |
| 71, 72 | wddm: submit returns with only the TA record out and no sleep; a second submit in flight is refused with nothing written; service publishes the fragment after the TA rule (both records at submit despite split: mutation run caught) |
| 73 | wddm: tag 0x1234 retires once, only after the model completed the pair; idle afterwards (retire without the pair check: mutation run caught); generations 2..6 now run through submit + service |
| 74 | wddm recovery: a recovery seen by service fails closed with the fault evidence; later service and submit refused |
| 75 | wddm: a changed width and a zero VDM base are refused before any write, trace untouched, session continues (size check removed: mutation run caught); re-encoding the same command reproduces generation 1's descriptors |
| 76 | wddm paired: one doorbell, service only waits |
| 77 | wddm: a submit without expectation retires without refilling or reading back the output |
| 78 | device vm conflict: a client page at the first driver object VA makes open fail with MAPPING before install; nothing overwritten |
| 79, 80 | device vm: generation 1 refused until the owner publishes TTBAT[5]; after it draws, TTBAT still holds the owner's values (job publishing anyway / no published check: mutation runs caught) |
| 81 | device vm: open translates the first command against the client's pages; a VDM stream left unmapped is refused before any allocation |
| 82 | device vm: slot 4 refused |
| 84 | device vm: a second session on slot 5 refused with BUSY before any allocation |
| 85 | wddm: a command whose scissor array points at the TA status page (a driver object, mapped RW) is refused before any write; the same command at its own scissor array runs |
| 78-83 | device vm: open + generation 1 + generation 2 from a submitted command draw the Linux J813 image into the client's pages; every own-VM case unchanged |
| VA1 | device vm with Linux's user window: client pages at 0x1_0000_0000 and 0x1_0001_0000 (Honeykrisp's zero and scratch pages) do not disturb the open, which is accepted and leaves the scratch page the client's; afterwards every valid leaf of the device VM is a client page or lies in the driver range [0x10_0040_0000, 0x18_0000_0000) (nothing else is the KMD's); a client page in the compute object's guard page or on the last page of the last USC block is refused with MAPPING before install, as one on the first object page (item 78). Failure modes: a KMD object or alias placed outside the driver range, a guard or last-page conflict missed, the open refusing a VM with pages below 0x10_0000_0000 |
| 86 | device vm: the open's recorded `ops.allocate` sequence equals `agxw_g17_job_memory_plan` for the prewarm geometry, count and bytes equal the trace's (a wrong purpose in the plan is caught: mutation run); the plan is written to `memory-plan.txt` |
| 87 | pooled open: a pool from the plan with one USC block and the job list unmade serves 39 blocks, 2 go live, none is left ready or handed out twice; with `AGXW_G17_JOB_ZEROED` generation 1 still draws the Linux J813 image |
| 88 | device vm, split: at submit the probe sees only the TA record out (producer 3, consumers 2), nothing stamped, and leaves the job byte-identical; once the fragment record is out, the TA timed and not yet stamped; at retirement every retirement condition, the render-start A9 "done" detail 0x040404444444a8f3, and the FINAL snapshot refreshed |
| 89 | stamps (device VM, the translated M5 payload, split with a 1000 us settle, first two submits): at each submit the published descriptors name signals STAMPS_A + 10/11 * 4 with generation x 0x100 (0x100, then 0x200 after re-translating) and the TA end at TIMESTAMPS + 8, and the probe expects that value; the model then retires the TA as boot 97 showed (outer at the head, TA pointers moved, TA end landed, scheduler 1/1, stamps still the previous generation's; for generation 1 the probe packs to boot 97's detail 0x030303444111922c); the very next service call publishes the fragment record; completion reads the stamps the model wrote through the descriptors' own targets and values. `run.py` mutation runs, each failing this case: the stamp wait restored (stalls at 200000 polls with the TA retired, boot 97's shape), the first submit encoding generation 0's stamp (caught by the core check, and with it disabled by completion), the TA end timestamp moved (with the core check disabled: the split rule never holds) |
| 90 | handoff (device VMs A then B, split with a 1000 us settle): A opens on slot 5, submits and retires; TTBAT[5] is redirected to A's empty root (A destroyed); a second open on slot 6 is refused BUSY at JOB_GRAPH (detail 0x900001) with nothing allocated or mapped; B on slot 6 is refused; B's owner replaces TTBAT[5] and the job rebinds to B (every object at the same VA, PA and RW leaf through both roots, PB aliases on the same backing, no doorbell); a NULL command is refused; B's command draws generations 2 and 3 into B's pages (0xa5 before, the Linux J813 image after) and A's pages stay untouched. The model checks every driver object through TTBAT[5] at every generation-N doorbell. `run.py` mutation runs, each failing this case: the second open not refused (boot 98: MAPPING at JOB_GRAPH after the objects were allocated and mapped), a rebind that aliases nothing, a rebind onto another slot |
| 91, 92 | handoff: A retires 8 generations (the model's rings move on in the slots); A's shaders then write 0x5a over all 35 driver objects (46,088,192 bytes) through TTBAT[5] and aim the next 64 USC units and PB pages at B's framebuffer, and the USC owner, inner word, statistics, PB read cursor and timestamps are overwritten; a scrub while TTBAT[5] names A is refused (detail 0x5c2b05) with nothing written; after the redirect a rebind before the scrub is refused (detail 0x910000) with nothing mapped; the scrub zeroes 46,088,192 bytes and runs the open's encoders (every object equal to an independent encoding of the open's contents, no byte A wrote left), leaves the graph's [0xc000, 0x38010) and both descriptor slots byte-identical to the open's and A's descriptors zero, leaves the scheduler block, signals, queues, job list, SKSM rings and outer ring byte-identical, and ends with a barrier at which every object already held its final bytes; through B's root every object equals the open's contents; B's 24 generations each retire and give the Linux J813 image, and the model never takes an entry outside the pools. `run.py` mutation runs, each failing this case: a scrub that writes nothing, a scrub without the open's encoders, the ring counters kept (0.19.13.0), the UMA counters kept, the PB counters kept, the client's lists kept. Regression: the 0.19.13.0 core (42ae01e) draws device B's generations 1-5 and gets the sixth wrong with no fault, as boot 101 |
| 91 | handoff-unsafe (built without and, by `run.py`, with AGXW_G17_BRINGUP_UNSAFE_HANDOFF): a job asking for AGXW_G17_JOB_UNSAFE_NO_SCRUB; without the define the rebind without a scrub is refused (detail 0x910000) with nothing mapped, then the scrub and rebind run; with it B rebinds with no scrub and every object aliased as A left it (0.19.12.0's hand-off); B's generation 2 draws the Linux J813 image either way. `run.py` mutation run failing this case: the opt-out honoured without the define |
| 51, 71 | ring (0.19.21.0, `drivers/AppleAgxWddm/FAILURE-MODES-g17-compute.md` F128; until 0.19.20.0 this was the "cap" case, submit 65 refused ERR_STATE): one device-VM job retires 64 generations (every slot filled, no fault); generation 65 is accepted with one doorbell and retires into slot 0, generation 1's record gone, slot 1 still generation 2's, generation_count still 64, nothing in flight afterwards (service IDLE), no fault, the job's next field (the post-mortem) byte-identical: nothing written past generations[63]; the session is still handoff-ready. `run.py` mutation run failing this case: the slot index not wrapped (generation 65 written past generations[]) |
| 49 | every stopped read: no MMIO write between start and end; queue registers skipped unless queue 11 is selected |
| 50 | the model refuses (violation) any SGX read outside the list, and any listed read before both CPUs stop |

## Stage B (2026-11-17): job waits measured in time (waits design 2a-2c, items 32-37)

| Item | Case |
|---|---|
| W2a | install never completes: TIMEOUT at INSTALL_POLL with the old detail at 1.5 s of counter time from the doorbell (1501 polls at 1 ms; 75001 at a fiftieth; 501 at three times); a frozen counter: the backstop after 150000 polls, detail AGXW_G17_WAIT_BACKSTOP(0x10, old) |
| W2b | generation 1 never retires (no 0xc00; the split TA hang keeps 'ST'): TIMEOUT at 200 s from its publication, old detail; a run at a fiftieth for 250000 calls (past the old 200000) then one second per call still expires at 200 s |
| W2c | generation 2 never retires: TIMEOUT at 10 s from its publication, old detail (10001 calls at 1 ms, 500001 at a fiftieth, 3335 at three times); a frozen counter: the backstop after 1000000 calls with its own detail |
| W2E | the happy path measures install and generation 1 from their doorbells (one 1 ms step between polls); generation 2 retires measured; generation 3, submitted after a 30 s idle gap, has a fresh origin and retires |
| W2T | trace version 3 (1472 bytes): the wait record after the 1392-byte v2 layout; decode-job-trace-v3.c reads v3 and v2 blobs |
