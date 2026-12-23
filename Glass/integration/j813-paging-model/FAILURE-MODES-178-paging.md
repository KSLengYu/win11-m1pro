# Failure modes for boot 178's list: Paging.c and the core (part 8)

The coordinator's items (a) to (d), on the verdicts of FINDINGS-VERDICTS-36685988.md. Each is written before its case in cases-178-paging.c, or names the case in cases.c that already drives it. Each case is committed red before its fix.

The shape of the fixes, as ruled: "One exit, not eight special cases. Where a system-process or directory-level request meets a refusal the code cannot show impossible, the request succeeds, the range is recorded as not established, a later VIRTUAL op on it takes the existing 'left' path (no byte moved, success), and whoever owns the content is marked. Where nobody can be marked, the adapter goes dead by the confirmed-off path. Never a failure returned to VidMm, never a byte moved through a leaf that was not established."

## (a) No VIRTUAL op moves a byte through a leaf that is not established

Verbatim, the coordinator: "no VIRTUAL op moves a byte through a leaf that is not established, now, for the allocation and address the op names." It is REACHABLE on boot 178 (PART8-A-VIRTUAL-REACHABLE.md): the lift gates only submits, and the VIRTUAL ops are CPU work.

- V1. A VIRTUAL op walks the paging process's leaf at the address it names to a frame that is mapped now, but for another allocation, and writes it. The leaf was rebuilt from VidMm's stale page (the review's C2 in the paging process) or reused as it was (C1). The resolver's rule, "every 4 KiB part is mapped by anyone now", lets it through. Wanted: every frame of the op is mapped now by the op's own allocation (all four 4 KiB parts in live ledger entries of that allocation), or no byte moves. The op takes the "left" path (success, counted), and the owner of the op's allocation (its device's process) is marked. Case p8_virtual_frame_of_another_allocation.

## (b) H1 and M5: a VIRTUAL op fails before its first byte or succeeds

Verbatim, the coordinator: "a VIRTUAL op fails before its first byte or succeeds. It never fails for a leaf our own revoke removed, and never sends an allocation it cannot resolve to a refusing path."

- V2 (H1). The walk of the paging process's tables finds no leaf at an address the op names: our own revoke removed it (VidMm unmapped the aperture range without an invalidating UPDATE for its own VA, then mapped new pages at the same offsets), and today the op is refused (INVALID_ADDRESS, then fatal). Wanted: the range is not established, so the op leaves (success, counted in PagingVirtualNoLeaf) and the content's owner is marked. Cases c16_virtual_op_after_revoke (cases.c, red at a254ea6f) and p8_virtual_no_leaf_marks_owner.
- V3 (M5, point 2). An op names an allocation the driver cannot resolve (no handle, or one it does not know), and the dispatcher sends it to the local-segment path, which refuses it. Wanted: it leaves (success, counted in PagingVirtualUnresolved). Nobody can be marked, so the G17 adapter goes dead by the confirmed-off path. Case p8_virtual_unresolved_allocation.
- V4 (M5, point 1). A chunk after the first fails (its frame mapping) once earlier chunks have moved bytes, and today the op returns that failure (then fatal). Wanted: the op succeeds, the failure is counted (PagingVirtualMidwayFailures) and the content's owner is marked. Case p8_virtual_midway_failure.

## (c) and (d): UPDATE refusals at the system process and the directory levels take the one exit

The verdicts' REACHABLE items on boot 178's path (FINDINGS-VERDICTS-36685988.md, part 2):
- 2.1, INITIAL_PTE;
- 2.2, the leaf and table preparation details at directory level and for the system process;
- 2.3, SPAN and VA for the system process;
- 2.4, SHADOW, CHILD_SHADOW and INITIAL_ENCODE, with 191 and 192.

H2's detail 192 is closed by C1 (the system lookup adopts no process's twin; case c16b).

- U1 (2.1, the coordinator: "segment 1 is our normal segment, so `segment != 0` is a wrong check, not a refusal to convert. Accept what AgxwNormalizeDxgkPteLocked accepts"). The paging process's construction shape names its table page by aperture offset (segment 1), and it is refused INITIAL_PTE, then fatal. Wanted: the entry is normalized (the aperture page's physical page) and admitted. Only a PTE the normalization cannot resolve is refused, and that refusal takes the one exit. Case p8_initial_pte_segment_one.
- U2 (2.3). A system-process UPDATE is refused SPAN or VA, then fatal. Wanted: the one exit. The request succeeds, the touched range is written invalid where it can be placed, and the refusal is counted by its class (PagingNotEstablished). Nobody can be marked, so the adapter goes dead by the confirmed-off path. Case p8_system_va_one_exit.
- U3 (2.2). A directory-level UPDATE of a client process is refused by the table preparation (here detail 186: a valid table entry naming page 0), then fatal: directory levels are never dropped. Wanted: the one exit. The request succeeds, the touched entries are written invalid in the twin and in VidMm's page, the refusal is counted by its class, and the process is marked. Case p8_directory_refusal_one_exit.
- U4. What stays a refusal, because the code shows it impossible or it is the one stop:
  - HEADER, PROCESS, FLAGS and 64K_LEVEL (class 1 by the header and our caps);
  - the level-2 root preflight (NOT REACHABLE, verdicts 2.5);
  - detail 197 (the GPU off not confirmed).

## The counters the end-of-boot read finds

Every converted refusal, every VIRTUAL op that left, every twin zeroed on reuse, and the operation census (VIRTUAL_TRANSFER, VIRTUAL_FILL, and every other operation code with the last one seen) are registry evidence DWORDs under the driver's key. They are written by AgxwWritePagingEvidence (km/AppleAgxWddmProbe.c) on the next paging call at PASSIVE. The names are in PART8-REPORT.md.

## The review of (b): the one exit must not leave a destination's old content reachable

The automated review (MEDIUM, AgxwVirtualApertureNotEstablishedLocked), in the coordinator's relay: "It is fail-open and leaks uninitialized memory. The new exit returns success when the paging root is missing, or after a midway failure (PagingVirtualMidwayFailures), without the bytes being moved. For a VIRTUAL_FILL that VidMm uses to clear an allocation, or a TRANSFER into it, 'success, no byte moved' leaves the destination holding whatever its pages held before: possibly another process's data. The owner mark refuses that process's GPU submits, but not its CPU access. A CPU Lock of the allocation can still read the old contents." It also says that on non-G17, or with no owner to mark, the success is paired with no enforcement at all.

- V5. A FILL or a TRANSFER that is not established reports success, and the allocation's range keeps its old content. The CPU reaches it: this driver has no DxgkDdiLock, so VidMm maps the allocation's own pages for a CPU Lock and no mark of ours can refuse it. Wanted: the range is written through the allocation's own backing pages, never through the unestablished leaf. Those pages are the PFNs of its live ledger entries, placed by each entry's AllocationPageOffset. A FILL writes its own pattern; a TRANSFER writes zero. A page no live entry of the allocation maps is counted (PagingVirtualClearUncovered). Case p8_virtual_left_fill_clears.
- V6. A failure after the first byte reports success with the rest of the range holding old data. Wanted: the rest is written the same way. Case p8_virtual_midway_clears_rest.
- V7. The conversion reaches the legacy (non-G17) backend. Wanted: there it keeps its old behaviour. A missing leaf, an unresolvable allocation, no root and a failure after the first byte stay the refusals they were; no frame-ownership check, no mark, no clear. Case p8_virtual_legacy_unchanged.
- V8. With nobody to mark, the exit must really take the adapter dead by the confirmed-off path, and a destination must still be cleared. Case p8_virtual_unresolved_allocation, which checks the off.

### The coordinator's conditions on V5-V8 (verbatim, in order of weight)

"1. The worst class still outranks the leak. 'The allocation's own backing pages' may be written only while they are the allocation's now: named by a MAP the driver holds at this moment, not unmapped and not under revocation, found through that allocation's own ledger entries and never by a search for the frame. If they are not live, no byte is written anywhere [...] 2. Where the backing is live, do the op itself through that path instead of clearing: the requested pattern for a FILL. Then the FILL really happened and nobody needs marking. Zeros plus the owner mark are for what cannot be done: a TRANSFER-into whose source cannot be read, and the rest of an op that failed midway. 3. Do not rest anything on 'CPU Lock is refused' until the worker shows [...] that our driver is called for a CPU lock of such an allocation at all [...] If it does not, that fallback does not exist, and the midway failure has to be made impossible instead of handled: a mapping window reserved once at adapter start."

How the cases read now:
- V5 (backing live): the FILL is done through the allocation's own live pages, and nobody is marked (p8_virtual_frame_of_another_allocation, p8_virtual_no_leaf_marks_owner).
- V5 (backing unmapped): no byte is written anywhere (p8_virtual_fill_backing_unmapped).
- V5 (TRANSFER not established, at the destination or at the source): the allocation's live pages are zeroed and its owner marked (p8_virtual_transfer_to_another_allocation, p8_virtual_transfer_source_unreadable).
- V6 (a midway failure): it is made impossible in the kernel by a reserved mapping window. What is left is defensive: the rest is zeroed through the backing and the owner marked (p8_virtual_midway_failure).
- V7 (the legacy backend): p8_virtual_legacy_unchanged.
- V8 (with nobody to mark, the adapter goes dead): p8_virtual_unresolved_allocation. Its FILL writes nothing and needs no mark; its TRANSFER takes the adapter dead.

## The VIRTUAL op in two phases: its table of outcomes

The automated review of a5ad42e4, in the coordinator's relay:
- "HIGH, a regression: cross-allocation writes on the legacy backend. The OWNED_PARTS check is now wrapped in `if (AgxwUsesAgx3Backend(Adapter) && ...)`. So on the legacy backend, a frame not fully owned no longer stops the op, which goes on to the write and copy steps."
- "MEDIUM, fail-open: a FILL through the backing is not checked for completeness. `if (fill_done) { AgxwVirtualWriteThroughBackingLocked(...); return STATUS_SUCCESS; }` ignores whether every byte was written: an early return on revoked backing, uncovered pages, or a write failure."

The coordinator's wording, as amended:
- condition 2: "the op is done through the allocation's own live backing only when every live page of the range was written, checked; otherwise the not-done path";
- the legacy backend: "it keeps its old refusal, every existing check included; no existing check moves inside a backend condition."

The shape, verbatim: "Phase 1 moves no byte: it resolves the whole range into a per-page plan (established leaf; else the allocation's own live backing page; else not live; else cannot be resolved) and decides the outcome from the plan alone: do it all, do it through backing, write nothing, or zero-and-mark. Phase 2 only executes that plan, through a mapping that cannot fail after the first byte."

The reserved window was taken (2254ec27). Each frame copy or fill maps into one of two windows reserved at adapter start, and the map allocates nothing.

### Terms

- Page: one 16 KiB page of the op. It is established when all of these hold:
  - the paging process's tables give a leaf at each side's address, a write leaf for the destination and a read leaf for a transfer's source;
  - each frame's four 4 KiB parts are mapped now, none under revocation;
  - all four parts are mapped by live ledger entries of the op's own allocation;
  - the allocation is not marked revoked.

  Not established, by reason:
  - no leaf: no paging process, no root, or a walk that fails;
  - not owned: the frame is mapped now by anyone but not all by this allocation;
  - not backed: the frame is not mapped now, it is under revocation, or the allocation is revoked.
- Piece: one 4 KiB page of the allocation within the op's range, looked up only through that allocation's own live, non-dummy ledger entries, placed by AllocationPageOffset and never by a search for a frame. A piece is one of:
  - live: an entry maps it now, its PFN is valid, it is not under the display's revocation, and the allocation is not revoked;
  - not live: anything else. Its page is not the allocation's now, so no byte is written there and nothing of the allocation can leak through it. That is the correct outcome, not a gap.
  - cannot be written: live, but the allocation does not resolve, so the frame helpers cannot write it.
- Owner: the KmdProcess of the ledger entry's device. It is marked through AgxwProcessNoteDroppedUpdateLocked. With no owner, the adapter goes dead by the confirmed-off path (AgxwPagingGpuOffLocked). If that off cannot be confirmed, the result is detail 197, the one stop left.

### The outcome is decided in phase 1, before any byte

In this order:
- R (both backends, as before): the request refused before any byte:
  - the destination address is 0;
  - the range runs past the allocation or overflows;
  - the in-page offsets differ;
  - the range runs past the scratch;
  - for a transfer: Flags.Reserved, a bad direction, or no source;
  - a transfer done through its leaves whose chunk writes what another chunk reads.

  For an allocation that does not resolve, only the overflow and scratch bounds apply: its addresses are never walked.
- Legacy (every check computed as on G17; only the outcome differs):
  - the allocation does not resolve: INVALID_HANDLE;
  - no root: INVALID_DEVICE_STATE;
  - a page's walk fails: INVALID_ADDRESS;
  - a page not established for any other reason: left (success, no byte);
  - otherwise, done through the leaves, and a chunk that fails returns its status (no window there).
- G17: zero-and-mark when the plan has a piece that cannot be written, or a transfer has a live piece on a page that is not established. Otherwise the op is done: established pages through their leaves, a FILL's live pieces through the backing with its pattern, and not-live pieces nothing.
- G17, phase 2: a write that fails anyway (not expected with the window) is retried with zeros on the same bytes, counted, and the op ends marked.

### Table

| Row | Backend | Op | The plan | Outcome | Bytes written | Marked | Case |
|---|---|---|---|---|---|---|---|
| T1 | both | FILL | every page established | done through the leaves | the whole range, its pattern | nobody | c10b_virtual_fill_aperture |
| T2 | both | TRANSFER | every page established, both sides | done through the leaves | the whole range, copied; a chunk onto itself skipped | nobody | c10_virtual_transfer_aperture, c10f_virtual_transfer_overlap (first half) |
| T3 | G17 | FILL | a page not established; its pieces live | done through the backing | established pages through their leaves; live pieces through the ledger PFNs; its pattern | nobody | p8_virtual_frame_of_another_allocation, p8_virtual_no_leaf_marks_owner, c16_virtual_op_after_revoke |
| T4 | G17 | FILL | a page not established; its pieces not live (unmapped, under revocation, revoked, past the allocation's entries) | the live part only | established pages and live pieces, its pattern; not-live pieces nothing | nobody | p8_virtual_fill_backing_unmapped, c10d_virtual_op_range_under_revocation, c10e_virtual_op_unmapped_address, p8_virtual_fill_revoked_mid_range, p8_virtual_fill_uncovered_page, p8_virtual_unresolved_allocation (FILL) |
| T5 | G17 | TRANSFER | pages not established; none of their pieces live | the live part only | established pages copied; nothing else | nobody | c10c_virtual_op_leaves_on_mark, p8_virtual_transfer_live_part, p8_virtual_unresolved_allocation (TRANSFER) |
| T6 | G17 | TRANSFER | a page not established with a live piece (the destination not the allocation's, or the source not readable) | zero-and-mark | every live piece of the range, zero, through the backing | the owner | p8_virtual_transfer_to_another_allocation, p8_virtual_transfer_source_unreadable |
| T7 | G17 | FILL or TRANSFER | a live piece that cannot be written (the allocation does not resolve) | zero-and-mark | none (no live piece can be written) | the owner | p8_virtual_unresolved_live |
| T8 | G17 | as T6 or T7 | nobody to mark | the adapter dead by the confirmed-off path | as T6 or T7 | nobody; adapter dead | p8_virtual_zero_mark_no_owner |
| T9 | G17 | any | phase 2: a write fails through a leaf | that chunk zeroed where it can be; the rest goes on; marked | the plan's bytes, the failed chunk zero | the owner | p8_virtual_midway_failure |
| T10 | G17 | FILL | phase 2: a write fails through the backing | that piece zeroed where it can be; the rest goes on; marked | the plan's bytes, the failed piece zero | the owner | p8_virtual_backing_write_failure |
| T11 | both | any | R | refused before any byte (unchanged) | none | nobody | c10f_virtual_transfer_overlap (second half), p8_virtual_malformed_refused |
| T12 | legacy | any | a page's walk fails (or no root, or the allocation does not resolve) | refused before any byte, as before | none | nobody | p8_virtual_legacy_unchanged |
| T13 | legacy | any | a page not established, any other reason (a frame another allocation maps included) | left: success, no byte | none | nobody | p8_virtual_legacy_not_owned |
| T14 | legacy | any | every page established; a chunk fails | its status, as before | the chunks before it | nobody | p8_virtual_legacy_chunk_failure |

The counters, all G17 only, read at the end of boot (PART8-REPORT.md):
- PagingVirtualOpsLeft: ops not done entirely through their leaves. The legacy left path counts here too, as before.
- PagingVirtualNoLeaf, PagingVirtualNotOwned, PagingVirtualUnresolved: once per op, by reason.
- PagingVirtualNotLive: not-live pieces.
- PagingVirtualZeroMarked: ops that ended marked, T6 to T10.
- PagingVirtualWriteFailures: writes that failed in phase 2.

Two changes from earlier cases:
- p8_virtual_unresolved_allocation's TRANSFER no longer takes the adapter dead. Nothing in its range is live, so by condition 1 there is nothing to leak (T5). T7 and T8 carry the off where something is live.
- T13 replaces V7's "no frame-ownership check" on the legacy backend. The ownership check runs there too, and its outcome is the old left path.

## The coordinator's ruling 1: the paging process's one exit takes no GPU off

Verbatim: "For the paging process (system-flagged, or hProcess NULL) a refusal that takes the one exit should not take the GPU off. It succeeds, writes the entries invalid, counts by class, journals and latches, and stops there. Reason: since the VIRTUAL op now plans from the allocation's own ledger, a missing paging-process leaf costs nothing until content is at stake, and the plan's rows T3 to T8 decide it at that point, with the mark or the off where they belong. An unknown process keeps the off: that is our bookkeeping broken."

- U2' (replaces U2's off). A system-process refusal (hProcess NULL) succeeds with no GPU off. It is counted by its class and in PagingSystemNotEstablished, latched and journalled. Case p8_system_va_one_exit. c14c's second half is the system process's PARTIAL_LIVE.
- U2b. The same holds for a system-flagged process, which is also not marked: the mark refuses nothing there. Case p8_system_flagged_one_exit.
- U2c. The other reader of the paging process's leaves is COPY_PAGE_TABLE_ENTRIES (AgxwCopyRangeTwinLocked). After such a hole, a COPY range that finds no twin leaves a client's table stale. The GPU off is kept for that case, counted in PagingCopyHoleGpuOffs, which is a subset of PagingGpuOffs. Case p8_copy_after_paging_hole.
- An unknown process never reaches the one exit: AgxwUpdatePageTable refuses it first, with detail PROCESS, which is kept. Inside the exit, a process that is gone keeps the off.

## The coordinator's ruling 2: T6's premise, counted

Verbatim: "Row T6 rests on a premise the boot has to test: that a TRANSFER whose other side is not the op's own allocation is never ordinary traffic. If VidMm moves content through its own allocationless scratch mappings, T6 would zero the content and cost the process its device on every such transfer once GPU work is on. Split the count so one boot answers it: not-owned by side (source, destination) and by what maps the frame (another allocation, an allocationless mapping, nothing live). [...] No behaviour change now."

- V9. A side not established, meaning its frame is not mapped now, is under revocation, or is not all the op's allocation's, is counted in PagingVirtualNotOwnedBy, once per op and kind. The index is the side times three plus what maps the frame:
  - sides: 0 the destination, 1 the source;
  - what maps the frame: 0 another allocation (a part in a live entry of a different allocation), 1 an allocationless mapping (a part in a live entry with no allocation), 2 nothing live.
- Outcomes are unchanged. Case p8_virtual_not_owned_by_side_and_mapper.
- For boot 2: admit VidMm's own live allocationless mapping as a transfer side, if the census shows it (MEMORY-MODEL.md).

## The review of ruling 1 (MEDIUM, Paging.c), as relayed

"fail-open, with a stale GPU page-table mapping. `paging = !markable && (Update->hProcess == NULL || AgxwProcessHandleValid(...)); … if (paging) { InterlockedIncrement(&Adapter->PagingSystemNotEstablished); return STATUS_SUCCESS; }` returns success even when the touched entries were NOT written invalid (`placed` is FALSE). The paging process's old entries then stay live, with no off."

- U2d. The no-off exit applies only where the invalidation was placed (`paging && placed`). Where it was not placed, the confirmed-off path applies, as before. Cases p8_system_one_exit_not_placed (not placed: off) and p8_system_va_one_exit (placed: no off).
- U2e. The review also suggested the COPY off on every skipped range once a hole exists. Decided from the code: only a range that finds no twin can come from a hole.
  - Every other skip finds both twins through live paging-process leaves, then refuses the range's shape: the owners differ, the unit or level is unknown or unequal, the entries are not whole, or the range is out of bounds. A hole cannot cause any of these.
  - The leaf base-VA skip walks the destination owner's own hierarchy, never the paging process's for a client. A hole there is the client's own one exit, which marks it. For the paging process's own leaf, the GPU never walks it and the VIRTUAL plan reads it only through its ownership check.
  - Case p8_copy_shape_skip_after_hole: a shape skip after a hole, no off.
## The SetRoot helper: a root's entries from FirstEntry, invalid (after the merge ae44e198)

The coordinator's ruling on 178-setroot's open point 3: honour a smaller NumEntries by forcing the root twin's entries at or above it invalid. The helper is `AgxwRootTwinInvalidateFromLocked(Adapter, RootHardwarePhysical, OwnerProcess, FirstEntry, *ValidBefore)`, with DeviceLock held, declared in AppleAgxWddm.h for Process.c. What it can get wrong:
- S1. It writes past the root, or leaves an entry at or above FirstEntry valid. It must write exactly the entries from FirstEntry to the root's last (agxw_page_table_entry_count(2): 8 at a 39-bit IAS, 64 at J813's 42), and leave the entries below FirstEntry as they were.
- S2. It writes VidMm's page. It must write the twin only.
- S3. It writes a twin that is not OwnerProcess's own root, so one process's SetRoot changes another's tables or a non-root table. Each of these must give FALSE, with nothing written and *ValidBefore 0:
  - another process's root;
  - the process's own leaf or directory;
  - an address no twin has.
- S4. It writes a twin an open page-table transaction has prepared, under that transaction. With a transaction open it must give FALSE and write nothing.
- S5. It leaves the twin's records inconsistent:
  - a COPY mark on an entry it wrote invalid must go, as an UPDATE's write clears it, and PagingCopyMarkedTwins must follow;
  - Generation (the binding epoch) must not change;
  - the frame summary and the level must not change.
- S6. It miscounts. *ValidBefore must be exactly the number of entries at or above FirstEntry that were valid before the write.
- S7. It does more than it is for. It must mark no process, flush nothing, journal nothing, poison nothing and take no GPU off: a shrink is legal, and the caller counts and journals.
- S8. FirstEntry 0, which covers NumEntries 0, must write every entry invalid. A FirstEntry past the last entry must give TRUE with nothing written.

Cases p8_root_invalidate_from (S1, S2, S5, S6, S7), p8_root_invalidate_all_and_past_end (S8), p8_root_invalidate_not_its_root (S3) and p8_root_invalidate_transaction_open (S4).

## Point 2: a ledger entry outliving its allocation (a boot 178 finding)

The coordinator asked: "Show, with lines, that a ledger entry cannot outlive its allocation".
- Nothing enforces it. Only MAP and UNMAP write the ledger: Paging.c AgxwApertureOperationLocked, the MAP's entry at 3185 and the UNMAP's dummy at 3517-3523.
- DestroyAllocation (AgxwDestroyAllocationSingle, Memory.c:16789-16942) never touches ApertureMappings. It frees the allocation at 16936 (ExFreePoolWithTag).
- An UNMAP turns the entry into a dummy, and every lookup skips dummies (the piece lookup, the owned-parts and mappers marking). So the guarantee holds only if VidMm always unmaps before DestroyAllocation.
- Each ledger entry keeps the raw handle (AGXW_APERTURE_MAPPING.Allocation, AppleAgxWddm.h:619) and no identity of the allocation. Its Generation is the ledger's, not the allocation's.
- So an allocation destroyed while its MAP is held leaves a live entry, and a new allocation at the recycled pool address matches it.
- V10. Case p8_ledger_outlives_allocation, red: the new allocation's FILL through its backing writes the old pages too. The fix waits for the coordinator.

### Point 2's ruling, (a): the stamp

The coordinator, verbatim: "The stamp: [...] Never reused, 64-bit, taken at create, recorded in the entry at MAP, required by every lookup that matches an entry to an allocation (the piece plan, the owned-parts marking, the mappers marking, the content-owner lookup, rebind). The handle alone never matches again. A stamp of 0 is "no allocation" and matches nothing."

- V10a. The stamp is the allocation's CreateGeneration (Memory.c), which is 64-bit, taken at CreateAllocation, never 0 and never reused.
  - It is recorded in the entry at MAP (AllocationStamp).
  - Every match of an entry to an allocation requires it: in Paging.c, the piece plan, the owned-parts and mappers marking, the content owner and the MAP replay; in Memory.c, every lookup that resolves an entry's handle.
  - A handle that matches with another stamp is counted in PagingLedgerStampMismatches.
  - Cases: p8_ledger_outlives_allocation (a FILL and a TRANSFER of the new allocation, old pages untouched) and p8_ledger_replay_new_allocation (the MAP is not a replay).
- T7 has no case left: a handle that does not resolve has stamp 0 and matches no entry, so p8_virtual_unresolved_live is now row T4 (nothing written, nobody marked).

### Point 2's ruling, (b): the purge at destroy

The coordinator, verbatim: "It is exactly the UNMAP path's work for those entries, by the existing primitive, with UNMAP's outcomes and bounds, not a second implementation. Where an UNMAP would end in the one stop (the GPU off not confirmed), so does this; nothing new is invented for the destroy case. It runs before the allocation's memory is freed and before anything else in the destroy path can drop the last proof of which pages were mapped. Counted and journalled under its own name, "allocation destroyed while still mapped", with how many entries and pages."

- V10b. AgxwDestroyAllocationSingle (Memory.c), first under DeviceLock, calls AgxwApertureUnmapDestroyedAllocationLocked (Paging.c).
  - Each live entry with the allocation's handle and stamp becomes one UNMAP through AgxwApertureRequestLocked, with the entry's device, offset and pages, and no dummy page.
  - It is counted in PagingDestroyedMappedEntries and PagingDestroyedMappedPages, and journalled under rule C detail 36.
  - A failure is the UNMAP's own: the fail-closed record, returned.
- Cases:
  - p8_destroy_mapped_no_new_allocation: the entry is a dummy, the frames are revoked, and VidMm's later UNMAP does nothing twice;
  - p8_destroy_mapped_then_new_allocation;
  - p8_destroy_unmapped_does_nothing.

## Point 1: three G17 refusals before the plan, given a reason or converted

The coordinator (verbatim): "Arithmetic overflow, DestinationVa 0 and the scratch capacity stay as they are. These three do not have a reason yet: the range against plan.allocation_size [...]; the phase check [...]; STATUS_NOT_SUPPORTED when a chunk would write what another chunk reads."

- **The range.** The size we report to VidMm is plan.allocation_size (Memory.c:16079, `info->Size = (SIZE_T)plan.allocation_size`). Microsoft's pages do not bound the op by it. DXGK_BUILDPAGINGBUFFER_TRANSFERVIRTUAL says only: "AllocationOffsetInBytes: The offset in bytes from the start of the allocation being transferred" and "TransferSizeInBytes: The number of bytes to transfer". FILLVIRTUAL says the same. So the refusal has no reason and is dropped on G17: pieces past the allocation's ledger entries are not live. Counted in PagingVirtualPastAllocation.
- **The phase.** Neither page says anything about the 16 KiB phase of the virtual addresses: TRANSFERVIRTUAL says only that "The offset should not be added to SourceVirtualAddress or DesinationVirtualAddress". So the refusal has no reason and is dropped on G17. The op's leaves are not used, and the plan works from the backing: a FILL is done through it (T3/T4), and a TRANSFER with a live piece is zero-and-mark (T6). Counted in PagingVirtualPhaseMismatch.
- **The overlap.** Converted on G17: such a transfer is zero-and-mark, counted in PagingVirtualOverlapZeroMarked. For boot 2: a correct ordered copy, only if the census shows such transfers.

T11 is split:

| Row | Backend | Op | The plan | Outcome | Bytes written | Marked | Case |
|---|---|---|---|---|---|---|---|
| T11a | both | any | arithmetic overflow, DestinationVa 0, past the scratch | refused before any byte | none | nobody | p8_virtual_malformed_refused |
| T11b | G17 | any | the range past the allocation's size | planned as usual; pieces past its entries not live | the live part | as the plan's row | p8_virtual_range_past_allocation |
| T11c | G17 | FILL / TRANSFER | an address out of the allocation offset's 16 KiB phase | leaves not used: FILL through the backing; TRANSFER zero-and-mark | live pieces: pattern / zero | nobody / the owner | p8_virtual_phase_mismatch |
| T11d | G17 | TRANSFER | every page established, a chunk writing another's source | zero-and-mark | every live piece of the range, zero | the owner | c10f_virtual_transfer_overlap |
| T11L | legacy | any | the phase, the overlap, the range past the allocation | refused before any byte, as before | none | nobody | p8_virtual_legacy_point1_refusals |

## P1 and P2: the fresh reader's two findings in the purge at destroy

The fresh reader, as relayed:
- P1 (Critical): "if the purge's UNMAP fails, DestroyAllocation returns that status with the entries still mapped (Memory.c:16875-16880; the reader saw ALLOCATION_BUSY). It is not the one stop, so if Windows frees the memory, the ledger still maps pages Windows took back."
- P2 (High): "after the purge, VidMm's own later UNMAP of that range still names the destroyed allocation's handle. It fails AgxwPagingOwnersValidLocked and is refused (Paging.c:3451-3463), and a refused paging request is the stop."

P2's gap in the harness was real. p8_destroy_mapped_no_new_allocation never freed the handle, so the model's owner check resolved it where the real one does not. The real AgxwAllocationValid fails on freed memory, because the destroy clears Adapter and Magic. The model now frees the handle (p8_free), and the case is red.

The coordinator's ruling (verbatim, in part): "Part (b), the purge at destroy, comes OUT of the destroy path for boot 178; part (a), the stamp, stays; P2 is fixed in the UNMAP. [...] It never fails and never unmaps. Under DeviceLock it only looks for live entries carrying the allocation's stamp, counts them (entries and pages) and journals "allocation destroyed while still mapped" [...] An UNMAP is governed by its range. It is never refused for the device or allocation handle it names: a handle that does not resolve, is NULL, or does not match the entries is counted and journalled under its own name, and the range is unmapped as for any UNMAP; with nothing live in the range it succeeds and does nothing."

- P1'. DestroyAllocation calls AgxwApertureNoteDestroyedAllocationLocked. It counts and journals, and never fails or unmaps. The entries stay live with a stamp no allocation has any more. Case p8_destroy_counts_only: success; the entry live with the dead stamp; no revoke; counted and journalled; a new allocation at the address reaches no old page.
- P2'. An UNMAP is never refused for its handles: it is unmapped as for any UNMAP, with the mismatch counted (PagingUnmapHandleMismatches, registry AgxwP8UnmapHandleMismatch) and journalled (rule C detail 37). Microsoft's page says nothing about an UNMAP after DestroyAllocation. On UnmapApertureSegment it says only "hAllocation is NULL when a DMA buffer is unmapped from the aperture segment because DMA buffers are not explicitly created by the driver" and "hDevice is NULL for the primary allocation". Cases:
  - p8_unmap_freed_handle, p8_unmap_null_handle and p8_unmap_other_allocation_handle: each revokes what is live and succeeds, and a second UNMAP does nothing more;
  - p8_destroy_mapped_no_new_allocation, whose handle is now freed.
- P2''. Since P1's ruling a dead allocation's entry stays live, and its handle may name a new allocation at the recycled address. The UNMAP's per-entry owner checks (busy owner, CPU users) must ask only an entry's live allocation, matched by stamp, never the new allocation its handle names. Otherwise an UNMAP of the range waits on unrelated GPU work and, past the bound, takes the GPU off. Case p8_unmap_dead_entry_recycled_busy.
- AgxwApertureUnmapDestroyedAllocationLocked and its cases stay in the tree, not called. The purge goes on boot 2's list, "with P1 settled".
- Left as in boots 164 to 166: a MAP that VidMm sends over a range a dead entry still holds is an overlap that is not a replay, so it is refused. It needs VidMm to destroy without unmapping, which the new counter will show (AgxwP8DestroyedMappedEntries, expected 0).

## The coordinator's P2 addition: the UNMAP reads through neither freed handle

Verbatim: "the UNMAP fix dereferences neither a freed allocation nor a freed device handle; hDevice is treated like hAllocation (resolved by lookup, never by reading through the pointer), with a case for a destroyed device."

- P2a. At ed4708b8 the UNMAP still read through both handles.
  - AgxwAllocationStampLocked resolves the allocation by AgxwAllocationFromDriverHandle, which reads Magic and Adapter.
  - AgxwPagingOwnersValidLocked reads the device's Magic and Adapter.
  - Its owner checks resolved a dead entry's handle the same way (AgxwMappingLiveOwnerLocked).
  - For a destroyed allocation or device, each of these is a read of freed pool.
- Wanted:
  - the UNMAP's allocation handle and every entry's handle are resolved by lookup in the adapter's live allocation list (AllocationList, under DeviceLock), comparing values and reading only live list nodes;
  - its device handle is never read through.
  - There is no device list: UserDevices covers only devices with a VM, and system devices never enter it (AppleAgxWddmDevice.c:200-216). So hDevice is compared by value only, against the live entries the UNMAP takes over. Smallest list proposed (Device.c, not this change): a link in AGXW_DEVICE and an adapter list head, linked in AgxwCreateDevice and unlinked in AgxwDestroyDevice under DeviceLock, with a lookup by value.
- Cases, each with the handle a real heap block that is freed, the UNMAP run in a child process so AddressSanitizer catches a read:
  - p8_unmap_destroyed_allocation_no_read: success, the range unmapped, the mismatch counted;
  - p8_unmap_destroyed_device_no_read: success, the range unmapped. A destroyed device named for its own range has the value the entry recorded, so it cannot be told from a live one without the device list, and is not counted.
- The stamp counter is left as it is. Counting only a different nonzero stamp, once per op, is more than two lines, because the piece plan and the markings call the match once per piece. T4b prints AgxwP8LedgerStampMismatch without judging it.

## N3: the MAP's live-overlap owner check, and the other paging-path reads through an entry's handle

The delta reader, as relayed: "The MAP's live-overlap owner check still passes `current->Allocation` to AgxwApertureOwnerReadyLocked (Paging.c:3178-3179 at 7945373e). That goes through Memory.c:2169-2190 to AgxwAllocationFromDriverHandle (382-397). For a dead entry (an allocation destroyed while mapped, which now stays live) it reads a freed pool block. If the address was recycled, it asks the new allocation whether it is busy, and can mark its CPU users revoked."

The coordinator: "The MAP's live-overlap owner check uses AgxwMappingLiveOwnerLocked like the others; test first in the freed-memory form under AddressSanitizer. While there, show with one grep-level table that no other caller on a paging path still passes an entry's raw handle to anything that reads through it; if one does, it is converted in the same commit."

- N3a. Case p8_map_over_dead_entry_no_read: a MAP partly over a dead entry, whose block is freed, run in a child. AddressSanitizer catches the read in the owner check.
- N3b. Case p8_map_over_dead_entry_recycled_busy: a new allocation at the recycled address, busy and with CPU users, is neither asked (no wait) nor marked (its CPU users not revoked).
- N3c (the table). AgxwAllocationContentOwnerLocked read the entry's device through its handle (`device->Magic`). Case p8_virtual_owner_device_destroyed: W mapped by a device that is then destroyed, and a zero-and-mark TRANSFER of W. Wanted: no read, and W's owner still marked.
- N3d (the table). AgxwAllocationSourcePagesMapped (Memory.c) resolved each entry through AgxwAllocationOfMapping, which reads the entry's handle. It is called on the UPDATE path (AgxwLeafTransactionValidateOldBindingLocked). There is no harness case: the leaf transaction is a stand-in there, so the kernel build checks it.

## N2: a dead allocation's live entry never blocks a MAP

The coordinator (verbatim, in part): "A live entry whose allocation is dead (its stamp names no live allocation) never blocks a MAP. Every such entry that overlaps the MAP's range is unmapped first by the UNMAP path itself, inside the same request, counted and journalled under its own name; then the MAP is planned again from the ledger as it then stands and goes on. [...] If that UNMAP releases DeviceLock while it waits, nothing computed before it is used after it: the MAP's plan is made anew. Its failures are the UNMAP's own, with the UNMAP's record. A live entry of a LIVE allocation that is not an exact replay stays what it is today."

- N2a. A MAP over a dead entry (destroyed while mapped, counted only by P1) was refused: one overlap is a non-replay (203), several are a live overlap (204). Wanted:
  - each dead entry over the range is unmapped first by AgxwApertureRequestLocked, naming the entry's own range, device and allocation as recorded;
  - the MAP is then planned anew;
  - the unmapped entries are counted in PagingMapDeadEntriesUnmapped (registry AgxwP8MapDeadEntryUnmapped) and journalled (rule C detail 38).
- "Dead" uses AgxwAllocationStampByLookupLocked against the entry's AllocationStamp. A stamp of 0 (allocationless entries, dummies) is never dead.
- Cases:
  - p8_map_dead_exact_range;
  - p8_map_dead_partial_from_below and p8_map_dead_partial_from_above;
  - p8_map_dead_and_dummy (a MAP spanning a dead entry and a dummy);
  - p8_map_dead_recycled_busy (the new allocation at the recycled address neither asked nor marked);
  - p8_map_dead_unmap_waits (the implied UNMAP waits for the display with DeviceLock released, and the MAP is planned anew after it).
- On CPU users: a dead allocation has none the UNMAP can wait out, because its owner checks ask only a live allocation (P2, N3). The wait case is therefore the display's hold.

## The review of 524c583e: the owner process's ABA

As relayed: if the process an entry recorded at MAP is destroyed and a new process is created at the same address, the old entry's OwnerProcess matches the new process. A zero-and-mark would then mark an innocent process: the wrong one loses its devices, and the right one goes unmarked. It is the same ABA the allocation stamp closed for allocations.

- N3e. The entry also records the process's never-reused identity at MAP. That is AgxwProcessOrdinalLocked: the process found in the list by value, then its DirectBindingGeneration, assigned at CreateProcess from a monotonic adapter counter and never 0. The content-owner lookup requires both the value and the ordinal to match a live process. With no live owner, the path is that of an entry whose owner is gone (the GPU off).
- Case p8_virtual_owner_process_recycled: P maps W through its device; P is destroyed and Q is created in the same block with a new ordinal; a zero-and-mark on W's entry marks no one and takes the GPU off.

## The ruling on DestroyPending: a deferred destroy's entry never blocks a MAP

The coordinator (verbatim, in part): "For the MAP's implied unmap, an entry whose allocation Windows has destroyed (DestroyPending set, found by value in the live list, never read through a raw handle) is treated as a dead allocation's entry. Nothing else changes: the UNMAP path governs it with its display-reference wait, its bounds and its failures, and a live, not-destroyed allocation's entry that is not an exact replay is still refused."

- N2b. With the destroy deferred (a flip slot or an open count holds the allocation), the allocation stays in the live list, so N2's dead test still found it, and the MAP over its entry was refused. That is the dwm restart loop's likeliest case.
  - Wanted: the MAP unmaps it first by the UNMAP path, counted in PagingMapDestroyPendingUnmapped (registry AgxwP8MapDestroyPendingUnmapped), apart from the dead count.
  - DestroyPending is read from the live allocation found by value whose CreateGeneration equals the entry's stamp (AgxwAllocationDestroyPendingByLookupLocked), so a recycled address is never taken for it.
- Cases:
  - p8_map_pending_flip_slot_exact and p8_map_pending_flip_slot_partial;
  - p8_map_pending_open_count_exact and p8_map_pending_open_count_partial (the model's DestroyPending stands for both holds);
  - p8_map_pending_display_wait_then_retire: the implied unmap waits for the display, the MAP goes on, the pending destroy retires, and VidMm's own later UNMAP of the range does nothing twice.
- The retire (AgxwReapPendingDestroyAllocations, then AgxwRetireAllocationBackingLocked) never touches the ledger. The entries the implied unmap left are dummies, which no lookup asks. So nothing is unmapped or freed twice, and P1's destroy count was taken once, at DestroyAllocation.

## The delta reader's M3 and M2 (DELTA-READER-REPORT-77307100.md)

- M3 (Low). AgxwApertureMapUnmapDeadLocked ran before the MAP's own argument check, so a malformed MAP could unmap dead entries before it was refused. That breaks "nothing changes unless the plan returns OK". Wanted: the MAP's argument and range checks first, then the implied unmaps, then the plan. Case p8_map_malformed_over_dead_changes_nothing.
  - On the record of a failed implied UNMAP: the first-failure record keeps operation 5 (the MAP) with the UNMAP's 21x detail. Moving the operation field to 6 is not two lines: BuildPagingBuffer's fail-closed writes the request's operation after the fact. So the record is left as it is, and the implied UNMAP's failure gets its own journal line (rule C detail 38, the where's flags 2, the UNMAP's status), which tells the two apart.
- M2 (Low). The lookup by value walked only AGXW_ALLOCATION nodes, but a MAP admits an open-allocation handle (AgxwAllocationFromDriverHandle). An entry MAPped with an open handle then looked dead: N2 would unmap it under an overlapping MAP, and the owner checks (AgxwMappingLiveOwnerLocked) would skip its allocation.
  - There is no open-allocation list to look in: an AGXW_OPEN_ALLOCATION node is a pool block of its own, counted only by the allocation's OpenCount and the device's OpenAllocationCount.
  - A lookup through such a list would also make the entry dead at CloseAllocation while its allocation lives, which is the same hazard again. The entry is its allocation's, so it is dead only when that allocation is.
  - Wanted: the MAP records, beside the handle VidMm named, the allocation that handle resolved to. It reads through the handle only there, the MAP's own, validated by its argument check. Every later lookup takes that recorded allocation by value in the allocation list, and the stamp decides as for a direct handle. The open handle is never read again.
  - Cases:
    - p8_map_open_handle_not_dead (the coordinator's);
    - p8_unmap_open_handle_owner_checked (the owner checks are asked);
    - p8_map_open_handle_destroy_pending (the ruling on DestroyPending applies through the open handle);
    - p8_map_open_handle_closed_allocation_live (the open node freed, the allocation live: still a live overlap, and nothing reads the freed node).
