# Producer mode S1 (D3): failure list (before cases and code)

Written 2026-11-18 00:09 EST, before any S1 case or code. Design: N/j813-producer-mode-design-rev5-S1-20261117.md,
sha256 771e531d945bcaa14685a86f763f7a8443278ff8ee4aac96e4c723a9c52db570. That is rev4 (38b68a4c...) plus the reviewer's
part 7: the exact snapshot readiness, the park on a live write set alone, the two mutant replacements, C1.16, and the
27-workflow set. Line numbers are this branch's at 6b5289e; Display.c is 0240a50 + 6 after line 1510 because of S0.

The one rule:
- a standard primary's refill does not depend on GPU state;
- its flip is PARKED like the direct path's instead of dropped;
- the GPU writes only the shadow pages;
- the CPU backing changes only at copy-in or copy-out, under DeviceLock;
- one generation is in flight.

## Assumption A1 (proof (i) and I1.2 rest on it)
No user-mode CPU writer touches a swap-chain (standard primary) buffer.
- The standard plan is cpu_visible (Memory.c:1879). A user-mode Lock2 writer is invisible to the kernel, and it would
  race copy-out and the refill as PM14's undeclared GPU writes do.
- The kernel cannot test this. It is pinned only when the user-mode driver's host test asserts that swap-chain buffers
  are never CPU-mapped (the rebuild worker's tree). Until then it is an assumption.

## Facts in the source this list builds on [checked]
- SubmissionReferenceCount rises only on submission paths: Memory.c:6841, and :7531, which is reached for every page
  of a write set, read or write, from :10338, and from Queue.c:6357 and :6600.
- It falls only in Cancel's unpublished branch (Memory.c:10261-10264).
- A quarantined set keeps every reference for the boot. G17PrimaryWriteQuarantine has one writer (Memory.c:10245-10246)
  and nothing releases it.
- PrimaryWriteReferenceCount is the written pages' subset (Memory.c:115-116, :10341-10343).
- AgxwStandardCpuReadyLocked (:12706-12711) and AgxwPrimaryCpuBeginLocked (:13000-13006) already refuse while
  SubmissionReferenceCount != 0.
- StandardGpuActive is set at publish for every standard primary in the set, read pages included (Memory.c:10428-10431).
  It is cleared after copy-out (:10469-10472).
- A read-only GPU reference touches only the shadow pages. Copy-in only reads the CPU backing (Memory.c:10410-10420).
- In mode 1 every G17 submit is refused before any write set is acquired (G17Render.c:1839 precedes :1971), so no
  standard primary carries a submission reference in tonight's mode.

## Failures
Readiness:
S1-1. The refill still consults the global GPU readiness (Memory.c:12711). Any busy, lost or faulted GPU state then
      freezes CDD content (PM18, M1, M15).
S1-2. With the global term gone, the snapshot copy reads P's CPU backing while a set WRITES P (queued, published or
      quarantined), and copies bytes the GPU has not finished or never finished. Required: the snapshot readiness
      refuses on WriteSetsLive(P) and Quarantined(P). Its callers are SnapshotAcquire :12858 and SnapshotFill :12960.
S1-3. The snapshot readiness stays conservative on READ references (SubmissionReferenceCount,
      ReadMappingReferenceCount). A flip of P with a queued read-only set is then refused BUSY and dropped, as today.
      Required: those two terms are not tested by the two snapshot callers (rev5 b).
S1-4. The CDD write paths lose their conservative test. Required: AgxwStandardCddLocked (:12731 destination, :12744
      source) and AgxwPrimaryCpuBeginLocked (:13003) keep SubmissionReferenceCount; they write.
S1-5. A kernel-visible CPU write (CDD) opens on P while P's set is queued or published. Copy-out then overwrites the
      CDD bytes (N9).
S1-6. A CPU write is refused while only ANOTHER VM is busy (today's global term at :13006): unrelated GPU work blocks
      CDD content (M15).
S1-7. The unified stop's stage 0 (AppleAgxWddm.c:2625) or the paging transfer (Memory.c:9865-9874) loses the global
      check: a stop with a job in flight, or paging a busy primary. Required: unchanged (I1.7); the transaction
      workflow's STOP cases do not move.
Park:
S1-8. A flip of P is copied while P's write set is queued or published: a stale or half-written frame (M5).
S1-9. A flip parks on something that is not a live write set. StandardGpuActive is set by publish for read pages too,
      so a published read-only set would park for nothing. Required: park on WriteSetsLive(P) alone (rev5 b).
S1-10. A parked flip is released without a completion (today's drop at Display.c:3418-3430). dxgkrnl then retires it
       only by its ~1.3 s timeout (M4).
S1-11. A park is never woken. The oldest READY slot blocks every later flip, forever (PM19).
S1-12. A wake site fires twice for one set, or a count moves twice (B3). Required:
       - PrimaryWriteReferenceCount falls only in Cancel's unpublished branch;
       - QuarantinedWriteRefs rises only in Quarantine;
       - the wake fires only at those two sites.
S1-13. A wake after a keep or stop queues a worker that calls into the DCP after the display owner stopped (B1).
S1-14. A park with no bound. A set that never completes, with the poll stopped (lost, faulted or nothing outstanding;
       G17Render.c:2207-2211), stalls the panel forever (B2).
S1-15. A stale timer DPC from an earlier park expires the next park early (E1).
S1-16. The timer is freed or re-initialised under a queued DPC, or an allocation inside the flip start can now fail
       tonight's start (E2).
S1-17. The park timer is left armed through a keep, the unified stop or Remove.
S1-18. A parked worker re-queues itself at once and spins (the 0.1.715/0.1.717 lesson), starving completion.
S1-19. Park state is not cleared when the park ends, so the next flip is judged against the old deadline or cause.
S1-20. Both slots busy (a late or missing D590) still drops the flip, as today. Or it parks forever when no D590 comes
       (a failed present closed the external scanout, ScanoutCore.c:236-256).
Complete with retained content (CWRC):
S1-21. CWRC advances the generation but leaves DisplayFlipDisplayedAddress. dxgkrnl then waits out its timeout.
S1-22. CWRC of an MPO3 flip does not publish its PresentId, or publishes it twice.
S1-23. CWRC leaks or double-drops the allocation reference, or does not release the slot.
S1-24. CWRC touches DisplayResyncAllocation.
S1-25. CWRC (a) (never-written) is active while AgxwUnifiedProducerMode is FALSE (all of S1), changing tonight's path.
S1-26. The never-written HOLD is reused for standard primaries: it spins, then publishes black (Display.c:2975-3041,
       held=192 forced=24) (PM15).
S1-27. A size or format mismatch at a mode set (PM17, Display.c:2310-2319) drops the flip instead of CWRC.
S1-28. A quarantined P is copied or scanned again (I1.6), or its flip parks to the deadline instead of an immediate
       CWRC.
S1-29. A P whose CPU write failed (PrimaryCpuWriteFailed) is copied (partial bytes).
Records:
S1-30. AgxwJ813SnapshotCopyV2 changes V1's bytes or layout. Required: V1 unchanged, V2 a new value.
S1-31. copies_with_gpu_outstanding is miscounted (it is the D8 boot's central counter).
S1-32. busy_gpu becomes nonzero for a standard primary.
Mode 1:
S1-33. Tonight's path changes beyond I1.10 (i)-(v). Required: the 27 workflows green, with agx-wddm-g17-paging on its
       recorded baseline. Each moved expectation is listed with the C1 case that asserts it.
Proof (i):
Proof (i) is "proven by reading the source; not yet pinned by any case". No existing case creates a primary
allocation or drives a paging update over one; the 57 passing paging cases are no evidence for it. C1.14 will be the
FIRST case on that path.
S1-34. An allocation leaf maps a standard primary's CPU page when its sources coalesce, so GPU writes bypass the shadow.
       The source's guard is "!Allocation->Plan.primary" (Memory.c:3706-3712).
S1-35. A handle-less InitialUpdate encodes a primary's aperture pages zero-copy (N7). The source's guard is the
       Allocation != NULL skip (Paging.c:2379-2380).
The ways C1.14 itself could be wrong (written before it; the case waits for the reviewer's word on the harness repair):
S1-36. The primary it creates is not really standard. A plan that fails AgxwG17StandardPrimaryPlanValid
       (Memory.c:1875-1882), a size that misses the standard size rule (Memory.c:15136-15149), or a direct plan would
       exercise another branch. Required: the case asserts the plan the production AgxwCreateAllocation recorded (primary
       set, the standard flags, no direct scanout) before any paging.
S1-37. Its paging update never reaches the allocation leaf transaction. A handle-less update, a 64 KiB single-page
       update that only writes invalid entries (Paging.c:3345-3371), or a refused update would pass vacuously. Required:
       the update goes through BuildPagingBuffer and AgxwUpdatePageTable (Paging.c:3548) into
       AgxwPrepareAllocationLeafTransactionLocked. The case asserts that the leaf was written VALID, and with what PA.
S1-38. Its sources do not coalesce, so the primary test is never the deciding term. Required: the four 4 KiB sources of a
       16 KiB group are contiguous and aligned, so a non-primary allocation with the same sources WOULD be encoded
       zero-copy. The case asserts that contrast with an ordinary allocation in the same run.
S1-39. Its mutant fails for another reason: a compile error, a trap, a crash or a different case failing. Required: the
       mutant only removes the primary term; it is built and run whole; it is counted killed only when C1.14's own leaf
       PA check fails with the source PA where the record's backing PA was required, and every other case still
       passes.
S1-40. The N7 half names pages that are not the primary's aperture pages, or uses a handle-less update the driver
       refuses earlier for another reason. Required: the same allocation's pages, and a refusal recorded as "not
       encoded" by the skip, not by an earlier check.
Recorded, nothing to fix (rev5 d): after a GPU loss, a quarantined primary stays pinned against paging and its
destroy stays deferred for the rest of the boot (Memory.c:1892-1897, :16106-16123). That is a bounded leak.

## Cases (rev5, 16), red before the code
C1.1-C1.13, C1.15 and C1.16 fail on today's source. C1.6's predicate-FALSE half passes by design. C1.14 is the first
case on the primary-leaf path. It must pass on today's source with both mutants failing (S1-36..S1-40). It is
written only after the driver reviewer has seen the paging harness repair (coordinator, 2026-11-18). The gate for S1's build: the 26 pass, and agx-wddm-g17-paging shows exactly
its recorded baseline (57 of 58, compute_routing_through_the_miniport failing by name; regression-set.py).
