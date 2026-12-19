# Failure modes for boot 2's paging items

Boot 2 turns GPU work on for the off-screen test program only. These are the GPU's side of the damage class, in the coordinator's order. Each section is written before its cases in cases-boot2-paging.c, which are committed red through the real code before the fix.

## 1. a16 and a16b, and the rest of C2: a rebuilt leaf is the allocation's, at its address

Verbatim, the coordinator: "no rebuilt or kept leaf names a frame that is not mapped, now, for the allocation and address the entry stands for."

Today's keep test (AgxwTwinEntriesResolveLocked, level 0): a leaf of VidMm's page is kept when all four 4 KiB parts of its 16 KiB frame are in the PFN snapshot of any live ledger entry and none is under the display's revocation. Nothing ties the frame to the allocation the entry was written for, to the offset in it, or to the GPU address.

- A16. The independent review's C2, same process. X's leaf at B's VA; VidMm unmaps X's range with no invalidating UPDATE (the revoke zeroes our twin; VidMm's page still names X's frame); the system reuses X's pages for W (B's); VidMm moves the table. The rebuilt leaf names W's pages. Case a16_rebuild_reused_frame_other_allocation (cases.c, red since part 7).
- A17. The same, W another process's. Case a16b_rebuild_reused_frame_other_process (cases.c).
- A18. The delta reader's widening (7945373e): an allocation destroyed with its MAP held is dead, but its entry stays live (P1, as ruled), so its freed pages still count as "mapped now". X's leaf; X destroyed and freed with no unmap; VidMm moves the table. The rebuild keeps a leaf naming pages Windows has taken back. Our own old twin still holds the leaf too, since no unmap revoked it, so "our twin agrees" alone does not close this. Wanted: a frame any of whose parts is mapped only by a dead allocation's entry is never kept. Case b2_rebuild_dead_allocation_frame.
- A19. The same for an allocation whose destroy we deferred (DestroyPending: a flip slot or an open count still holds it). Windows has destroyed it, so its VA mapping is stale in VidMm's own terms; the coordinator's ruling on DestroyPending treats such an entry as dead at the MAP. Wanted: not kept. Case b2_rebuild_destroy_pending_frame.
- A20. The same allocation, another offset. X (two frames, F0 at offsets 0-3, F1 at 4-7) mapped and F0's leaf written at B's VA; X unmapped (the revoke) and mapped again at another aperture range with its pages in another order, so F0 is now X's offsets 4-7. VidMm moves the table; the stale leaf names F0, mapped now and by X. Today kept: the GPU address reads X's wrong offset. Wanted: invalid, since that address's leaf was revoked. Case b2_rebuild_same_allocation_other_offset.
- A21. The rest of C2: the paging process (hProcess NULL). The same sequence as A16 on a system-process leaf table. The paging process's rebuilt leaf names W's pages. Its CPU writes through it are closed (part 8 (a): a VIRTUAL op moves no byte through a frame that is not all its own allocation's), but COPY walks the paging process's tables to find page tables and would write what such a leaf names. Wanted: not kept. Case b2_rebuild_paging_process_reused_frame.
- A22. Over-reach, which must not happen: a leaf of an allocation of another process that B legitimately maps (a shared surface, as dwm opens one) survives a table move. A process check instead of an allocation check would drop it. Case b2_rebuild_shared_allocation_kept.
- A23. The change of behaviour, stated: a table first seen by a non-initial UPDATE, with no twin of ours ever written at that address, keeps no aperture leaf. Today it keeps every leaf whose frame is mapped now. Wanted: every such leaf invalid in the twin and in VidMm's page, counted and the process marked (detail 28). That is the safe direction: no twin of ours ever established those leaves, so nothing says what VidMm's entries stand for. Case b2_rebuild_no_twin_at_address.

How the fix can itself go wrong, each guarded in the code and named here:
- F1. The wrong twin taken as the authority for an address: an older twin of the same process and base whose entry is still current but no longer VidMm's view. The authority is the most recent twin written (the highest Generation), of the same process, at level 0, with the same base VA.
- F2. The base VA computed wrongly (FirstPteVirtualAddress less StartIndex times the logical page size; 64 KiB units; an underflow). A wrong base finds no authority or one at another address, whose entries differ: the leaves are written invalid (the safe direction). An underflow gives no base, so no authority.
- F3. A twin that changes hands (C1's zeroing at an InitialUpdate, a claim, a level change) keeps its old base and serves as the authority for an address it no longer covers. The zeroing resets the base; the next UPDATE sets it.
- F4. A twin written at two different bases (VidMm's UPDATEs disagree) serves either. It is then mixed and is no one's authority.
- F5. The owner pass costs a lookup per ledger entry: it asks the live list only for entries with a page in the build's frames, once per entry.
- F6. The owner pass's anchor (the stamp and base offset of the first part seen) is stored in the frame scratch above the frames; with a scratch smaller than three tables nothing is kept.

## 2. M3: no translation of memory Windows took back survives a change

Verbatim, the coordinator: "every unmap returns only after the GPU's translation cache can hold nothing of its pages", and the ruling on the design (M3-DESIGN, accepted): case B (work in flight) waits for the address space to be idle on its bound and then takes the confirmed off; case A (a later job) is answered by the fallback: a walked process whose valid entry changed never runs again, and its walked slot goes to nobody until reboot (the fence worker's (c)). Step 2 of M3-REFERENCE: an invalidate at the end of every change that removed or replaced a valid entry. Nothing here rests on the TLB invalidate reaching the GPU; the invalidate is issued anyway.

Words: a process is walked once any VM of it had an accepted G17 submit (AgxwG17RenderProcessWalkedLocked, sticky); it is in flight while any of its VMs has work in flight, queued, unproven, faulted, broken or lost (AgxwG17RenderProcessInflightLocked). A change is a write that removes or replaces a valid entry of a twin: the unmap's revoke, an UPDATE (its commit, or the zeroing of a found twin that changes hands), the drop path, COPY.

- M1-flush. An unmap whose range VidMm invalidated first (an UPDATE, then the UNMAP) revokes nothing, and the revoke returns before its flush (Paging.c:3449-3450 at 118ba1ad): a translation VidMm has not yet flushed survives the unmap. Wanted: every unmap of a range with mapped pages flushes. Case b2_m3_unmap_nothing_revoked_flushes.
- M2-flush. An UPDATE that writes a valid leaf invalid, or replaces it with another, relies on VidMm's own FLUSH_TLB, which may come late or not at all. Wanted: the change ends with the invalidate (AgxwG17RenderNoteFlushTlb), as Linux does inside every unmap; counted (PagingChangeFlushes). The same for the drop path and for COPY over a valid entry. An UPDATE that only makes invalid entries valid needs none. Cases b2_m3_update_invalidate_flushes, b2_m3_update_replace_flushes, b2_m3_update_new_entry_no_flush, b2_m3_drop_flushes, b2_m3_copy_over_valid_flushes.
- MB1 (case B). VidMm unmaps an ordinary (non-primary) allocation whose leaf a walked process holds while that process's job is in flight. Only a standard primary's owner is busy today (Memory.c:2195-2202), so the unmap revokes and returns at once, and the job may still use a cached translation of pages Windows now gives away. Wanted: the unmap waits outside DeviceLock in 10 ms polls, bounded at 11 s, until no walked process whose twin names the range is in flight, then completes. Case b2_m3_unmap_waits_for_walked_job.
- MB2. The same with the job hung (in flight never clears). Wanted: past the bound, the GPU off, confirmed, before the unmap applies and returns; an off not confirmed is the one stop (197). Case b2_m3_unmap_hung_job_gpu_off.
- MB3. An UPDATE of a walked process while its work is in flight (VidMm's idle requirement not honoured, or a retained, lost VM). Wanted: the same wait, then the off past the bound, before the UPDATE changes anything. Cases b2_m3_update_waits_for_walked_job, b2_m3_update_hung_job_gpu_off.
- MB4. Over-reach: a walked process with nothing in flight, or one never walked, waits for nothing. Case b2_m3_unmap_idle_walked_no_wait.
- MB5. The check races with a submit: the lock is released while waiting, a new job is accepted, then the change applies. Wanted: the check runs under DeviceLock immediately before the change, every round (the G17 submit runs under DeviceLock). By construction; the waits re-run the request from its arguments.
- MA1 (case A). After a change of a walked process's valid entry, its next submit may start with the old translation still cached (VA reuse: a new allocation at the same GPU address). Wanted: the process is marked (rule A detail 39, its submits refused), counted by kind (PagingWalkedChangeKind: revoke, update, drop, copy) and journalled; its walked slot is retired by the fence worker. Cases b2_m3_update_walked_marks, b2_m3_revoke_walked_counts.
- MA2. Over-reach: a change in a process never walked marks nothing for M3 (the revoke's own mark stays). Case b2_m3_update_not_walked_no_mark.
- MA3. The measurement: every submit refused while the M3 mark stands is counted (PagingWalkedMarkRefusals, at the submit's mark check). Case b2_m3_refusal_counted.

## 3. M4: a twin is never freed or reused while any live twin still names it

Verbatim, the coordinator: "a twin is never freed or reused while any live twin still names it." The independent review's M4: AgxwPageTableTransactionPreflightOwnerLocked reclaims an unbound, non-root twin of another process when its owner has no device and no VM reference, and the commit frees it and zeroes the record, which the next twin may take. Nothing looks at the twins that name it.

- M4a. A's directory twin names A's leaf twin (a table pointer: its hardware address, TYPE, VALID). A drops its devices but keeps its process object; VidMm recycles the leaf's page for B, whose InitialUpdate reclaims A's leaf twin. A's directory still names the record, which B's new twin then takes: if A opens a device again, its GPU walks root, directory, then B's table. Wanted: before the reclaimed twin is freed, every valid entry of every live twin that names its frame is written invalid; A is marked (its hierarchy has a hole VidMm does not know about, rule B detail 40), the invalidation counted (PagingReclaimNamesInvalidated) and ended with the invalidate. B's update succeeds as before. Case b2_m4_reclaim_named_by_directory.
- M4b. The paging process names page-table twins as data (the initial-table leaf substitutes the child twin's hardware address). A system leaf naming the reclaimed twin would let a VIRTUAL op or COPY reach the record B now owns. Wanted: written invalid as in M4a (no process to mark). Case b2_m4_reclaim_named_by_paging_leaf.
- M4c. Over-reach: a reclaim of a twin nothing names changes no other twin and marks nobody. Case b2_m4_reclaim_unnamed_changes_nothing.
- M4d. The scan costs a pass over the live twins per reclaimed twin; the frame summary (LeafFrameBloom, kept for every level by the UPDATE commit) skips twins that cannot name it. A twin whose summary is not valid is scanned.

## 4. M1: past its bound the GPU is taken off only after the bound has really elapsed

Verbatim, the coordinator: "past its bound the GPU is taken off only after the bound has really elapsed" ("it does not damage, but a GPU taken off with no wait would end the boot for nothing"). The independent review's M1: on detail 185 (the old binding's allocation still has submission references), BuildPagingBuffer releases DeviceLock, acquires the shadow gate, re-runs the UPDATE and, on 185 again, takes the GPU off at once. On J813 nothing but BuildPagingBuffer holds the gate, and 185 is raised for any submission reference, reads included, so the gate is free and the wait is zero.

- M1a. The writer's work completes a few polls later, but the GPU is already off. Wanted: after the gate, the UPDATE is re-run after each 10 ms wait outside DeviceLock until 185 clears, then applies with the GPU on. Case b2_m1_writer_clears_after_gate.
- M1b. The writer never clears. Wanted: the GPU off only once the bound (11 s, the firmware's job timeout, from the first 185) has elapsed, then the UPDATE through its normal path. Case b2_m1_writer_holds_past_bound.
- M1c. The gate held past its own bound (IO_TIMEOUT): that bound has elapsed; the off as before (c12_update_gate_past_bound_gpu_off unchanged).
- M1d. A wait releases DeviceLock: a walked process's work may start meanwhile. The M3 walked check is made again after each wait.

## 5. Item 21: detail 197's two meanings

Two defines share 197: AGXW_PAGING_DETAIL_GPU_OFF_UNCONFIRMED (Paging.c:48, set only by AgxwPagingGpuOffLocked with STATUS_INVALID_DEVICE_STATE, counting PagingGpuOffFailures) and AGXW_PAGING_DETAIL_SHARED_REQUIRES_DIRECT (core/agxw_paging.h:6, set by Memory.c's leaf transaction with STATUS_NOT_SUPPORTED for a shared surface whose group is not one contiguous 16 KiB frame). Boot 178's record (operation 11, 0xC00000BB, detail 197, failure count 0, dropped updates 2) is the second: its status is NOT_SUPPORTED, PagingGpuOffFailures was 0, and a drop latched it (the analyst's BOOT178-ANALYSIS.md point 1, cross-checked: the only 197 site returning 0xC00000BB is Memory.c:4058-4067).

- D197a. A record or counter reading 197 cannot say which happened. Wanted: distinct numbers. Case b2_197_distinct.
- D197b. The UPDATE one exit treats every 197 as GPU_OFF_UNCONFIRMED (the stop it must keep), although its own class table files SHARED_REQUIRES_DIRECT as a leaf refusal. A shared-surface refusal that the drop cannot take (the paging process, hProcess NULL) skips the exit, reaches AgxwPagingFailClosed and ALLOCATION_BUSY, a 0x10E. Wanted: it takes the one exit (success, written invalid, counted as a leaf refusal) and never reaches the stop. Case b2_197_shared_system_one_exit.
- D197c (item 20). The latched record of a drop does not say which process it marked: the mark lives only in the process object, the journal entry carries no process id. Wanted: the owner pid (AgxwProcessOwnerPidLocked's value) and the process's create flags saved with the latched shape, and written beside the latched record (AgxwPagingFailureProcessId, AgxwPagingFailureProcessFlags; 0 and 0xffffffff for no process). Case b2_197_latched_drop_names_process.

## 6. K5 (the delta reader at 118ba1ad): the implied UNMAP names the entry's allocation

- K5. The MAP's implied UNMAP of an entry MAPped with an open-allocation handle names the recorded open handle, whose value no live allocation has, so every such UNMAP counts in PagingUnmapHandleMismatches (expected 0). Wanted: the implied UNMAP names the allocation the entry resolved to at MAP (ResolvedAllocation), so it is not counted. Case b2_k5_implied_unmap_open_handle_not_mismatch.

## 7. M4 after a directory-level COPY (the coordinator's reading of merge 9)

AgxwReclaimedTwinUnnameLocked skips a twin whose frame summary is valid and shares no bit with the reclaimed twin's frame. The summary is complete only where every store of a valid entry adds to it.

The stores of a valid entry into a twin:
1. The build (AgxwPageTableTwinBuildLocked): the summary is taken over all 2,048 entries when the twin is made (AgxwTwinFrameBloom).
2. UPDATE's commit: each valid staged entry, at every level.
3. COPY_PAGE_TABLE_ENTRIES: the store runs at every level (the geometry check wants only equal levels), but the summary was added to only for leaves.
4. The G17 device-VM mapper (G17Render.c AgxwG17rUatWrite, reaching VidMm's tables through their twins by AgxwG17rUatResolve): the driver range's leaves, naming driver pages, and pointers to tables the mapper allocated itself (AgxwG17rUatAllocate). It adds nothing to the summary.
5. The legacy user-UAT mapper (km/AppleAgxWddmUat.c AgxwUserUatResolvePage, G13/G14 only): the same shape as 4.

Every other store into a twin writes 0.

- M4e. VidMm copies directory or root entries (a root that grows or moves) with COPY. The destination now names child twins its summary does not hold, and LeafSummaryValid is still TRUE. When such a child is reclaimed for another process, M4 passes over the destination, so the freed record stays named by a live directory, which the next owner's twin then takes. Wanted: the entry written invalid, its owner marked (detail 40), counted once. Case b2_m4_reclaim_named_by_directory_copy.
- M4f. Wanted: M4 uses the summary for leaf twins only. A twin whose level is not a known leaf (a directory, a root, a level never recorded, or a mixed one) is scanned whole: 2,048 words, and a reclaim is rare. That scan is a belt against a store nobody recorded, not a protection against writer 4.
  - Corrected after the delta reader at 0e449f47 (L1, L2). What protects M4 and rule A against writer 4 is frame disjointness. Its pages come from an allocator that never frees (AgxwG17SessionAllocate, then AgxwG17AllocateContiguous), and neither the twin reserve nor the aperture can sit inside them, so none of its unrecorded stores names a reserve twin or an aperture frame.
  - Writer 4 writes leaves and table pointers alike, and not only into directory twins: the driver range's 28 MiB head shares VidMm's first 32 MiB leaf at 0x1000000000 (Process.c:29-36), so it also writes into a leaf twin whose summary M4 trusts.
  - Writer 5 (G13/G14 only) frees its table frames, so its disjointness is not established (the delta reader's L3).
  - No model case exercises writer 4 or 5. A case for writer 4 is on the list for after boot 2.
- M4g. The header's "recorded when they are written" must hold at every level for the writers in this file. Wanted: COPY adds every valid entry it writes to the summary, at every level. Case b2_copy_directory_summary_holds_frame.

## 8. The fresh reader at 01b242a5: C2, M3, L2, L9

**C2. A user process's tree holds only that process's own twins.**

The resolver's table-pointer admission (AgxwTwinEntriesResolveLocked, level other than 0) keeps a pointer to a twin that is "its own or one of no process". So a rebuilt directory, or a directory COPY, can point process P's tree at an unowned twin U. Two legs then escape both case B and case A:
- an UPDATE of U with hProcess NULL waits for nothing (AgxwPagingWalkedBusyLocked wants a process) and marks nobody;
- an UNMAP whose frames only U names is skipped by AgxwRangeWalkedInflightLocked, which passes over unowned twins.

The path an unresolved table pointer takes today, which the rule keeps:
- In a rebuild, the entry is written invalid in the new twin and, after the commit, in VidMm's page. It is counted (PagingRebuildInvalidatedEntries), and the owner is marked (rule A detail 28) and journalled (PagingDroppedUpdates). The UPDATE succeeds.
- In a COPY, the entry is written invalid in the destination twin (COPY never writes VidMm's page). It is counted (PagingCopyEntriesInvalidated), and the destination's owner is marked (rule C detail 30) and journalled. The COPY succeeds.
- Both paths mark the process.

Cases:
- C2a. A directory VidMm restored (a rebuild) names an unowned twin. Today it is kept. Wanted: invalid, counted once (PagingUnownedTwinRefused, registry AgxwP8UnownedTwinRefused), the process marked by the rebuild as today. Case b2_c2_rebuilt_directory_unowned_refused.
- C2b. A directory COPY copies a pointer to an unowned twin into P's directory. Today it is copied. Wanted: invalid, counted once, marked as today. Case b2_c2_copy_directory_unowned_refused.
- C2c. The paging process's own resolution (owner NULL) is unchanged: it may name unowned twins (the existing cases a13c, c13*).

**M3 (abort). A twin zeroed in prepare is a change, even when the UPDATE then fails.** AgxwTwinZeroForNewUseLocked zeroes a found twin's valid entries in prepare and counts them in the transaction (ChangedValid). If the UPDATE then fails, the abort's scrub resets the count. The drop path prepares again, finds nothing valid, and issues no invalidate. Wanted: the zeroing is ended with the invalidate even on the abort, before the request returns. Case b2_m3_abort_zeroed_twin_flushes.

**L2. A kept failure leaves the latched process stale.** AgxwPagingFailClosed replaces the latched detail, status and operation but not the latched process (item 20). The record can then name an earlier drop's process, or read 0/0, where the documentation says 0/0xffffffff. Wanted: replaced with the detail. For an UPDATE that is its hProcess; for any other operation it is "no process" (0, 0xffffffff). Case b2_l2_fail_closed_replaces_process.

**L9. The M4 un-naming double-counts a walked owner.** It journals and marks the owner (detail 40), then AgxwPagingChangeEndLocked marks and journals it again as a walked change, which gives two drop records and two counts per twin. Wanted: one record. The owner's mark (detail 40) already refuses its submits. Case b2_l9_unname_walked_owner_once.

## 9. C2, round 3 (the delta reader at 22fd4848: C-1, C-2, M-1, M-2, M-3)

The reader found C2 not closed. UPDATE's table resolution by aperture offset (AgxwPrepareTableEntries → AgxwNormalizeDxgkPteLocked → the resolver's TABLE branch → AgxwFindPageTableShadowByCanonicalPhysicalLocked) lets a user directory or root name an unowned twin. It does not claim the twin, zero it or check its level. The segment-0 path claims and zeroes, but throws away the zeroing's count (M-1). The initial-table-leaf shape is accepted for any hProcess (M-3). DestroyProcess releases twins without un-naming them (M-2).

**The coordinator's rule, on every path (G17).**
- **A.** A valid entry at level L (1 or 2) of a twin owned by P may name twin T only if all of these hold:
  - T's owner is P;
  - T's recorded level is L-1;
  - T is nobody's root.
  A twin with no owner or no recorded level qualifies only when this same transaction creates it, or claims it empty for P at that level.
- **B.** Before a twin changes hands, changes level, is reclaimed or is released (DestroyProcess included), it is un-named everywhere:
  - every valid entry of every other live twin naming its frame is written invalid;
  - each affected owner is marked as M4 marks;
  - the count is kept.
  Its own zeroing counts into the transaction's changed count. No count is discarded.
- **C.** A pointer that fails A is not adopted. It takes the R0 unresolved path (success, entry invalid, counted, owner marked). There is one census by reason: no owner (AgxwP8UnownedTwinRefused, kept as the first), another owner, wrong level, a root.
- **D.** The initial-table-leaf shape is special only for the paging process. A table twin is never data in a tree the GPU walks.
- **E.** The paging process's admission is today's: any twin that is not a process's root. One addition: D1 re-purposes a paging-process child whose recorded level does not match, where it used to adopt it. B's un-naming covers its directories and initial-table leaves too. Reason: COPY finds its source and destination twins by walking the paging process's tree (AgxwCopyRangeTwinLocked), so a stale system name can send one process's entries into another's twin.

**The one admission function** is AgxwTableChildAdmitLocked(P, L, T, CreatedOrClaimedHere). It returns admit, or a reason: no owner, another owner, wrong level, a root. With P NULL it refuses only a twin recorded as a process's root (E).

A twin's recorded level is TableLevel when one of these holds:
- its own UPDATEs set TableUnit;
- LevelRecorded is set, by the door that created, claimed, zeroed or re-purposed the twin.

TableUnit stays 0 until the table's own UPDATE, so COPY's geometry check is unchanged.

| Door | Where | Today | Now |
| --- | --- | --- | --- |
| D1 UPDATE, segment-0 pointer | AgxwPrepareTableEntries, prepare | own, claimed (zeroed), new or reclaimed; another's unreclaimable twin sends the whole update to the one exit (191, 196); another level zeroed with the count lost; P's own root passes | admission with create-or-claim. A root (P's own included) is refused before the prepare. Another's unreclaimable twin makes that entry invalid (other owner) and the update's other entries are written. A level change or a twin with no recorded level is re-purposed: B, zeroed into ChangedValid, then L-1 recorded. A created or claimed twin gets L-1 recorded. |
| D2 UPDATE, aperture pointer | the same function, the TABLE resolve | own, or unowned for P; any for NULL; bound to the page and generation; level never checked | admission without create or claim: unowned, wrong level, a root or another owner is refused (C) |
| D3 Rebuild | AgxwTwinEntriesResolveLocked, level ≠ 0 | P's own twins only; other roots skipped uncounted; level never checked | admission per frame without create or claim, each refusal counted by reason |
| D4 COPY | the same resolver, with the destination's owner | as D3 | as D3 |
| D5 Root bind | AgxwBindEmptyRootTwinLocked | its prepare zeroes (claims) an unowned twin, then aborts (L-1) | a lookup before the prepare: a twin the prepare would take or claim (P's own or an unowned one) aborts the bind with nothing touched. Another process's twin is never taken: the bind still makes P's own fresh twin (o1, o4). |
| D6 SetRoot, D7 level-2 publish, D8 device-VM mapper | Process.c; UPDATE's commit; G17Render.c and core agxw_kernel_uat.c | unchanged | unchanged. The mapper names no twin: it imports one only by resolving an existing pointer, and writes pointers only to its own tables, which are never freed. |

**B's events.** One un-naming routine, AgxwTwinFramesUnnameLocked, is the M4 scan generalised to a sorted set of frames.
- Claim of an unowned twin, at the claim in PrepareShadowLocked: un-named first, then zeroed into ChangedValid. Counted: PagingUnnamedClaim (AgxwP8UnnamedClaim).
- Level change, both kinds: the table's own UPDATE at another recorded level (an InitialUpdate included), and a segment-0 child at another level. Un-named, then zeroed into ChangedValid; the segment-0 count is no longer discarded (M-1). Counted: PagingUnnamedLevel (AgxwP8UnnamedLevel).
- Reclaim: the same routine, as M4 had it. Counted: PagingReclaimNamesInvalidated.
- Release at DestroyProcess: see condition (a).
- Not B events, and unchanged:
  - the rebind at a new aperture page: how a provisional twin meets its MAP, and how an evicted table comes back with its own contents and level;
  - the unmap that keeps contents: a parent or root may still reach the twin;
  - the InitialUpdate zero of a found twin at its own recorded level (condition (ii)): it un-names nothing, its zeroing still counts as a change and ends with the invalidate.

**Conditions (the coordinator's answer).**
- **(a) Release at DestroyProcess** runs at every process exit, so ordinary events must cost nothing.
  - Its un-naming allocates nothing (it uses the revoke's scratch, ApertureRevokeFrames, under DeviceLock) and cannot fail (VOID).
  - Bound, with all three passes over the shadow array (capacity 4,096):
    - one pass collects P's frames;
    - one heapsort over at most P's live twins;
    - one pass scans each live twin not P's at most once: 2,048 words, and a binary search over P's frames per valid entry. A leaf twin whose frame summary shares no bit with the summary of P's frames is skipped.
  - In the ordinary case nobody is marked. The only entries naming P's twins are P's own (released together) and possibly the paging process's. A paging-process entry is written invalid and counted (PagingReleaseSystemUnnamed, AgxwP8ReleaseSystemUnnamed), with no mark: the paging process has none.
  - An entry still naming P's twin from another client's twin is an anomaly. A forbids it, so it is counted on its own (PagingReleaseClientNamed, AgxwP8ReleaseClientNamed) and that owner is marked (rule B detail 40).
  - What the release could touch, and what it does:
    - the paging process's hole state, PagingSystemNotEstablished, which arms COPY's GPU off: never written;
    - the GPU off itself (AgxwPagingGpuOffLocked, PagingGpuOffs, the dead state): never in the ordinary case. In the anomaly the marked client's work in flight or queued takes the confirmed off, as any mark does (AgxwG17RenderNoteDroppedLocked → AgxwG17rLose → the halt; an off not confirmed is the 'G17H' stop), here inside DestroyProcess. The model stubs that function, so its anomaly case shows the mark only (the delta reader at df9d4936, N-6);
    - PagingPoisoned: never written;
    - PagingFailureDetail, PagingFailureCount and the latched record: never written;
    - the walked mark (case A, WalkedChangeMarked): its change end passes no process, so no process is marked walked-changed;
    - PagingDroppedUpdates and the drop journal: only for the anomaly;
    - the TLBI: one AgxwG17RenderNoteFlushTlb (through AgxwPagingChangeEndLocked, counted in PagingChangeFlushes) when it wrote at least one entry invalid, none otherwise;
    - PagingEvidencePending: the census and part-8 bits only, so the registry write at its cadence.
- **(b) Anomalous events** (a claim of an unowned twin, a level change) take the conservative setting when they un-name a system entry: the paging process's hole state (PagingSystemNotEstablished, the one exit's setting for a system-process hole).
  - Why: the paging process's tree now has a hole VidMm does not know about. COPY and the VIRTUAL plan read that tree for live clients' tables, and a COPY range that then finds no twin may leave a client's table stale. So COPY takes the GPU off there, as after the one exit.
  - The release does not take it: the twins it un-names are a destroyed process's, and VidMm issues no COPY into a destroyed process's tables.
  - Boot 178 had neither event: AgxwP8TwinZeroOwner 0, AgxwP8TwinZeroLevel 0.
- **(c)** Condition (ii) stands. The InitialUpdate zero of a found twin un-names nothing, counts as a change and ends with the invalidate.
- **(d)** D1: another process's twin that cannot be reclaimed (preflight refusal 191, or 196) makes that entry invalid (other owner). The update's other entries are still written. The transaction's reclaim list and the failure detail are restored to their state before that entry.
- **(e)** Controls that pass before and after: see the cases.
- **(f)** The census: AgxwP8UnownedTwinRefused, AgxwP8TableRefusedOwner, AgxwP8TableRefusedLevel, AgxwP8TableRefusedRoot; by door and form AgxwP8DoorSeg0Created, AgxwP8DoorSeg0Found, AgxwP8DoorApertureFound; B's AgxwP8UnnamedClaim and AgxwP8UnnamedLevel; and (a)'s AgxwP8ReleaseClientNamed and AgxwP8ReleaseSystemUnnamed. All are written in the part-8 block, a fixed set of values. A door event makes the census part due, written at most once a second.

**D. Where a table twin is never data.**
- The initial-table leaf is the only place a twin's address is written as a leaf: AgxwUpdatePageTable substitutes the child twin into the leaf. It is now the paging process's alone (hProcess NULL), whose tree the GPU never walks.
- For a client, the same shape (level 0, one valid PTE, flags exactly 0x2, no allocation) is an ordinary update. When its PTE names a page VidMm keeps a table in, it is refused by the R0 drop (success, entry invalid, counted, the process marked as a drop marks). Such a page is the canonical page of a live twin. The refusal's detail is 41 (AGXW_RULE_D_DETAIL_TABLE_AS_DATA): it has its own number in the rule-detail space, because 25 is rule B's table entry (the delta reader at df9d4936, N-5).
- How the door tells the shape apart from the two allocationless leaves today's rules keep:
  - the process's paging DMA twin is a separate contiguous allocation (AgxwAllocatePagingDmaTwin), never a twin's canonical page;
  - the pages of one allocationless aperture MAP (the DMA pool's) are VidMm pages that hold no table, so no live twin has them as its canonical page.
  - The test is "the normalized PTE's page is a live twin's CanonicalPhysicalAddress". Only a page-table page meets it.
- Every other leaf path names VidMm memory:
  - a LEAF resolve never answers with a twin;
  - a valid UPDATE leaf is the allocation's own page (proved against that page's source alias, AgxwPrepareAllocationLeafTransactionLocked), one allocationless aperture MAP's pages (AgxwAllocationlessDmaRunMappedLocked), or the process's paging DMA twin;
  - the rebuild and COPY keep a leaf only on frames the aperture maps now;
  - the device-VM mapper writes only its own pages.
- Twins are the driver's own reserve (MmAllocateContiguousMemory slabs) and are never in a VidMm MDL or the aperture's PFN snapshot.

**The ordinary flow (from the code and boot 178's T4b values).**
- Page tables live in the aperture segment. A table's own UPDATE makes its twin. The parent names the child either by aperture offset (the twin must be bound already) or by segment 0, its canonical PFN. The segment-0 form creates the twin when there is none (D1); that door is where "creates or claims it empty" lives.
- Boot 178 is consistent with child first, or parent first by segment 0:
  - AgxwP8TwinZeroInitial 16;
  - AgxwP8TwinZeroOwner 0 and AgxwP8TwinZeroLevel 0;
  - at most one table pointer met "no twin".
- Under A and C neither order is refused or marked:
  - D1 records L-1 on what it creates;
  - the child's InitialUpdate at L-1 is not a level change and un-names nothing;
  - the parent by aperture finds the child's own twin at its recorded level.
- Nothing is adopted with contents. A created, claimed or re-purposed twin is zeroed. Only the owner's own twin at its recorded level keeps its contents (the restore).

**Cases** (cases-boot2-reader.c is the reader's file unchanged; the others are in cases-boot2-r3.c).
- The reader's seven, red:
  - reader_c2_aperture_pointer_unowned;
  - reader_c2_recycled_page_unowned;
  - reader_c2_aperture_unmap_skips_walked;
  - reader_c2_aperture_null_update_skips_walked;
  - reader_level_leaf_named_as_directory;
  - reader_level_aperture_pointer_not_zeroed;
  - reader_m3_level_zero_counts_as_change.
  The reader's control, reader_c2_segment0_pointer_claims, passes before and after.
- D: b2_r3_d_initial_leaf_client.
  - B sends the shape naming its own table page.
  - Wanted: success, no table twin as data in B's leaf, no twin made or claimed for that page, the drop counted and B marked with detail 41.
- Release: b2_r3_release_unnames_system_directory.
  - The paging process's directory names B's leaf twin; then DestroyProcess(B), and the freed record becomes another process's twin.
  - Wanted: the system entry invalid and counted; it never names the new twin; nobody marked; no hole state.
- (a)'s anomaly: b2_r3_release_client_named_anomaly.
  - Another client's directory still names a twin of the process being destroyed. The entry is written past the doors, since rule A forbids it.
  - Wanted: the entry invalid, counted on its own (AgxwP8ReleaseClientNamed), that owner marked (detail 40); no hole state, no GPU off.
  - Added after the code commit; red against the code before it (checked on a scratch copy).
- (d): b2_r3_seg0_other_owner_entry_only.
  - B's directory names, by segment 0, a page whose twin is another live process's table that cannot be reclaimed, together with a pointer to B's own leaf.
  - Wanted: success. That entry is invalid and counted as another owner; B's other entry is written.
- Claim under B (b): b2_r3_claim_unnames_system_entry.
  - The paging process's directory names an unowned twin; B's own InitialUpdate of that page claims it.
  - Wanted: the system entry invalid, counted (AgxwP8UnnamedClaim), the hole state set.
- D5: b2_r3_bind_root_unowned_untouched.
  - SetRoot on a page whose twin is unowned and holds entries.
  - Wanted: nothing zeroed or un-named, the bind aborted, B marked (o3's outcome, now with the twin's contents kept).
- The census by door and form: b2_r3_door_census.
- M-1 with B walked:
  - b2_r3_m1_level_zero_walked_idle: B walked and idle. The level change through D1 ends with the invalidate, and B is marked.
  - b2_r3_m1_level_zero_walked_inflight_off: the reader's original setup, B walked with a job that never retires.
    - The UPDATE waits to the bound, and the GPU off is taken and confirmed.
    - The level change is counted and ends the change (PagingChangeFlushes 0 → 1), and B is marked.
    - No invalidate is issued after the off, and the request succeeds.
  - Both are red before the code: the zeroing's count is lost there, so the change neither ends nor marks.
- The reader's reader_m3_level_zero_counts_as_change: the in-tree copy takes one edit, the coordinator's ruling of 21 November, b2_walked(TRUE, 0u) → b2_walked(FALSE, 0u).
  - Why: in the model, 0 means the job never retires, so case B's wait takes the GPU off before the level change, and by design no invalidate is issued after the off. The case's "flushes > f" could therefore never hold.
  - The delivered file stays unchanged in rules/boot2-paging/reader-cases-22fd4848.c as the record.
- b6_table_entry_written_invalid's bound twin (bind_twin, a fixture) is given the level its own UPDATE would record (TableLevel 0, TableUnit 1). Under rule A, a level-1 entry names only a twin recorded at level 0.
- Controls, passing before and after:
  - b2_r3_ctl_parent_first_seg0: the parent by segment 0, then the child's InitialUpdate. The entry is kept, nobody marked.
  - b2_r3_ctl_child_first_aperture: the child first, then the parent by aperture. Admitted, nobody marked.
  - b2_r3_ctl_exit_replace_twenty: a process builds a tree, exits and is replaced, twenty times, with a second process alive and walked. Nobody marked, no GPU off, no hole state, nothing un-named.
  - b2_r3_ctl_exit_paging_names: the same with the paging process still naming the exiting process's twins at each destroy. Un-named and counted (one per destroy), nobody marked, no hole state.
  - b2_r3_ctl_evict_rebind_aperture: a table evicted and rebound at a new aperture page with its own contents and level, then named by its parent by aperture. Admitted with its contents.
