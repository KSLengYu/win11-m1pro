# Failure modes for item 178-flips (written before the tests and the code)

Written 2026-11-21 13:58 EST, at a254ea6f, before the cases (flips-cases.c) and before any change to km/AppleAgxWddmDisplay.c.

## The rule

The coordinator's shape: SetVidPnSourceAddress never fails for a state the driver made itself. That covers:
- the quiesce or publication closed;
- the poison;
- no free flip slot.

For those, the call returns success, and the flip is dropped and counted. The NULL hAllocation case follows Microsoft's page for the DDI.

Microsoft's page for DXGKARG_SETVIDPNSOURCEADDRESS calls hAllocation "If non-NULL, a handle that the display miniport driver assigned to the allocation", and puts the duty to reprogram the hardware on that case only. So NULL is a legal input. The driver then has nothing new to program, and it keeps scanning what it scans.

Every converted case keeps its own counter, and that counter must survive to the end-of-boot read. A dropped flip must not leave dxgkrnl waiting for a completion that never comes. Microsoft's page for DxgkDdiSetVidPnSourceAddress says that after a flip the driver "must pass the DXGK_INTERRUPT_CRTC_VSYNC interrupt type ... to report the effective scan address". An MPO3 flip completes through its PresentId (DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2).

The DDI entry points are:
- DxgkDdiSetVidPnSourceAddress (AgxwSetVidPnSourceAddress);
- the base MPO revision, MPO2 and MPO3, all of which end in AgxwSetVidPnSourceAddressInternal;
- the MPO plane-off path (AgxwDisplayQueueMpoPlaneDisable).

## What the call answers

- F1. A converted case still fails. Any of the following, through any entry, gives a non-success status:
  - the display not started (after the stop);
  - publication closed;
  - poisoned;
  - no free slot;
  - a NULL allocation on the legacy DDI.

  The entries are the legacy DDI, the base MPO, MPO3, and the MPO3 and base plane-off.
- F2. A converted case returns success but keeps something:
  - a flip slot left Busy, which leaks a slot;
  - an allocation reference never dropped;
  - the publication gate entered and not left. Its count then never drains, so the next quiesce returns STATUS_DEVICE_BUSY from the stop, which is worse than today.
- F3. A converted case changes scan-out state it has no business changing:
  - DisplayResyncAllocation or DisplayResyncAddress;
  - DisplayFlipGeneration or DisplaySetAddressAcceptedGeneration;
  - a slot's flags or MPO state;
  - the turnaround stage timestamps.
- F4. A refusal that is not the driver's own state is converted by mistake. These must keep their status, and they must not be counted as drops:
  - NULL Args or the wrong VidPnSourceId;
  - flags outside the mask, or FlipImmediate together with FlipOnNextVSync;
  - driver private data;
  - no QueueDpc callback;
  - an allocation that cannot be referenced;
  - MPO3's FlipImmediate, post-composition, attribute and context refusals (item 6 in REFUSALS-FATAL.md is not this item);
  - the MPO wrappers' NULL plane allocation: their pages carry no "If non-NULL" sentence, and Check refuses those shapes.
- F5. A NULL allocation that also carries an invalid flag (a stereo bit, say) gets success, because the NULL test runs before the flag test. The NULL case must be decided after the parameter checks.
- F6. The ordinary flip changes. That would show in any of these:
  - its status;
  - the slot's view, address, generation or flags (FlipOnNextVSync | FROM_SET_ADDRESS);
  - the resync capture;
  - the accepted counter or the trace reason ACCEPTED;
  - the gate count after the call;
  - the service request (AgxwCompletionQueueServiceDpc).

## Counting and the end-of-boot read

- F7. A drop is counted wrongly: not at all, under the wrong case, or twice. One way to count twice is in the trace's rejected counter and in the drop counter.
- F8. The counts never reach the registry:
  - The flips run at DIRQL (FlipOnVSyncMmIo is TRUE in Caps.c, so dxgkrnl calls the DDI at DIRQL), and DIRQL cannot write the registry.
  - The drops after the quiesce happen after its last write.
  - A rate-limited writer leaves a stale value.

  Wanted: forced writes at PASSIVE at the end of the quiesce (every stop) and at RemoveDevice (AgxwFinalizeDisplayFlip). Each forced write is followed by ZwFlushKey, so it survives a bugcheck right after.
- F9. The registry is written at DIRQL: ZwSetValueKey or IoOpenDeviceRegistryKey from the DDI. That is a bugcheck. The writer must test PASSIVE and never be reached at DIRQL.
- F10. The record persists a kernel pointer (K1). It may hold counts, reasons and statuses only.
- F11. The record layout drifts and the reader misreads it. The record needs:
  - a magic, a version and its own size;
  - a static assert on the size;
  - one value name.
- F12. The existing AgxwSetAddressTrace changes meaning. Wanted:
  - a drop's status is SUCCESS and its reason is the case's own code (POISONED, NO_SLOT, ...), which is the detail;
  - DisplaySetAddressRejectedCount counts failures only, so that accepted + rejected + drops = calls.
- F13. New AGXW_ADAPTER fields move a frozen crash-forensics offset. Wanted: append at the tail and re-pin only the size assert.

## Completion: dxgkrnl must not wait for a flip that never comes

- F14. A dropped flip is never reported. For a legacy flip, no CRTC_VSYNC ever names its PrimaryAddress. For MPO3, no VSYNC_INFO2 names its PresentId. dxgkrnl then holds the flip outstanding. Display.c records the measured consequence: "0.1.757's SUCCESS return strand the caller and TDR the adapter".
- F15. The completion goes out of order. If a dropped (newer) flip's datum is reported and an older queued flip's completion then reports its older address, the cookie moves backwards. For MPO3, that is a PresentId going backwards. An older flip still counts as outstanding while:
  - a flip slot is Busy;
  - DisplayPendingPresent is in use;
  - an MPO3 completion is still pending (the one completion slot).
- F16. The completion goes out early: it is reported while older flips are still queued. dxgkrnl would then retire buffers the panel may still read. Same rule as F15.
- F17. Under poison the vsync worker never runs, because AgxwDisplayVsyncCanNotify requires DisplayFlipPoisoned == 0. The drop's completion is never reported, so every flip after a poison strands dxgkrnl.
- F18. The poison gate is relaxed too far. Vsync must not report under poison with nothing to retire. Above all it must not report after the stop: no DxgkCbNotifyInterrupt once StopDevice has disabled vsync (DisplayVsyncEnabled 0) or cleared DisplayStarted.
- F18b (added 2026-11-21 14:19 EST, after the GREEN commit e415f997, from reading it). The stop's poison is told apart by DisplayFlipPoisonReason == STOP, but the start clears the poison and not its reason, and the 3915 setter sets none. After a stop and a warm start the reason still reads STOP, so a 3915 poison is taken for the stop's: its drops are latched and never reported. Wanted: the stop's poison is the one with publication closed. Case f13.
- F19. A NULL allocation or a ModeChange-only zero primary becomes the retirement cookie. Display.c records the 0.1.776 capture: a zero cookie stalls every flip.
- F20. The cookie rule for a drop differs from the completion's, at the drain:
  - the J813 unified owner: every SetVidPnSourceAddress present (FROM_SET_ADDRESS);
  - other owners: content-promised flags (FlipImmediate or FlipOnNextVSync) only;
  - a plane-off: never a cookie.
- F21. A drop's latched completion leaks into the next epoch. After a stop and a start, an old cookie or PresentId would be reported. Wanted: the latch is cleared at AgxwInitializeDisplayFlip and at AgxwStartDisplayFlip's publication.
- F22. A newer accepted flip does not supersede the latch, so the drop's datum is reported after the newer flip's.
- F23. The DDI (DIRQL, the latch's writer) races the vsync worker (PASSIVE, its publisher):
  - torn values: one drop's cookie published with another's PresentId;
  - the newest drop lost because the worker marked an older one published.

  Wanted: a sequence count around the values, and a compare-exchange on the latch state. (desk: the model is single-threaded.)
- F24. MPO3's one completion slot is overwritten. A drop must not replace a pending PresentId.
- F25. A drop during the stop is reported after the stop. Vsync is off then, and the latch must stay unpublished until it is cleared at the next start.

## The coordinator's follow-ups (added 2026-11-21 14:40 EST, before their cases)

Path: the J813's caps (SupportMultiPlaneOverlay TRUE, MaxQueuedMultiPlaneOverlayFlipVSync 1, MaxQueuedFlipOnVSync 3) and its DDI table (the legacy DDI, the base MPO pair and MPO3 all registered, no gate) make every entry reachable. Boots 164-166's records do not name the DDI that was called, so the items close on every path.

- F29. Point 1 (a): the vsync a poisoned adapter runs for a dropped flip touches a device, a DCP message or a register, or it queues the flip worker. Wanted: only DxgkCbNotifyInterrupt and its DPC. Case f14.
- F30. Point 1 (b): it runs with nothing owed, or while dxgkrnl has vsync disabled. Case f15.
- F31. Point 1 (c): an owed completion is reported twice, or lost. One way to lose it is a newer drop overwriting the one latch, for example two MPO3 drops before a vblank. Wanted: a queue, reported in order, each entry removed once a notification carrying it reached dxgkrnl. Case f16.
- F32. Point 1 (d): an owed completion is reported after our stop has returned. Wanted:
  - the queue cleared at the end of the quiesce and at RemoveDevice;
  - drops while the display is stopped not queued.

  Case f17.
- F33. Point 2: a vsync enable that DxgkDdiControlInterrupt refuses while poisoned leaves no trace, and neither does whether a completion was owed at that moment. Wanted: two counts in AgxwFlipDropsV1. Case f18.
- F34. Point 3 (a): two failures.
  - A newer accepted flip of either kind erases an older owed completion, as e415f997's supersession did.
  - A newer completion reaches dxgkrnl before an older owed one: AgxwDisplayPublishLatchedMpoState notifies an MPO3 PresentId at once.

  Wanted:
  - an owed completion keeps its place: its position is the generation of the newest accepted flip when it was dropped;
  - a newer MPO3 completion is pended behind it;
  - an older pending MPO3 completion is reported first.

  Cases f6 and f19.
- F35. Point 3 (b): a dropped plane-off is never reported as disabled.
  - Base: the type-7 payload keeps the plane enabled.
  - MPO3: the active plane state stays enabled, and the resync capture keeps naming the retired primary.

  Cases f20 and f21.
- F36. Interleaving (b), refined. Under the poison, a worker pass already past its poison check can still complete an older flip. A present still pending with no pass in flight never completes, because AgxwQueueDisplayFlipWorker refuses to queue the worker while poisoned. Wanted: wait while DisplayFlipWorkQueued is set, not for a pending present. Case f4.
- F37. The drain, on the worker thread, races the vsync worker: a drop's cookie applied as the effective scan address after its report overwrites a newer completion's cookie. Wanted: the cookie applied only by a compare-exchange against the address read before the completed generation. (desk)
- F38. The queue overflows. By the caps at most four completions can be owed (three legacy, one MPO). Wanted: an overflow counted, and the newest not queued.

## Kernel constraints

- F26. The DDI's drop path uses something that is not DIRQL-safe: a spin lock, a pushlock, the registry, an allocation, a journal call. AgxwG17RenderJournal takes a spin lock and is "any IRQL <= DISPATCH". The drop path may use interlocked operations only.
- F27. A new import. The kernel check allows only KeReadStateTimer as new.
- F28. A poison setter's state cannot be told apart in the evidence. Wanted: the last poisoned drop keeps DisplayFlipPoisonReason and DisplayFlipLastStatus. 3915 (protocol error) sets no reason, and its status is DEVICE_PROTOCOL_ERROR. The setters:
  - 479, initialize: reason RESET;
  - 912, quiesce: STOP;
  - 1953, completion overflow: NO_SLOT;
  - 2772, abandoned swap: INCOMPAT;
  - 2789, not completed: NOT_COMPLETED;
  - 3915, protocol error: no reason;
  - 4192, 4209 and 4243, the power-wake transaction: OTHER.

## Where the shape may not fit (to settle while writing the code)

- S1. MPO3's page lists STATUS_RETRY for a driver that "failed to queue a request to the hardware due to pending flips". That would be the documented answer for no free slot on MPO3. But it sits in the hardware flip queue model (WDDM 3.0), and this driver is 0x6003. The shape says success, which is what the code does.
- S2. A base-MPO plane-off carries no PresentId. The base vsync payload reports the active plane state. A dropped plane-off is never reported as disabled.
- S3. Flips after StopDevice cannot be completed, since no vsync is left to report from. They are counted only.
- S4. A drop at no-slot while slots stay stuck (a wedged worker) is completed only once the queue drains or a newer accepted flip supersedes it. That is no worse than the older flips stuck in the same queue.

## The harness itself

- H1. The copied functions differ from the tree's. They are taken from the file's text by name, as in display-removal. The new drop helpers are found by their prefix (AgxwDisplayFlipDrop), so an older tree builds without them, and the cases needing them FAIL.
- H2. A stub hides a behaviour:
  - the registry model asserts PASSIVE on every open and write;
  - the lock models assert PASSIVE;
  - the interrupt model records every notification;
  - the reference model counts references, so a leak shows.
- H3. The model is single-threaded, so F23 is read, not driven.

# Boot 178: the flip-drop switch, and D1 (178-flipswitch; written before the cases and the code)

Written 2026-11-21 16:40 EST, at ed4708b8 (Display.c there is 2a07aefb's), before any case or code of this item.

## The ruling

The coordinator, on the fresh reader's D2 to D5: "for boot 178 the drop behaviour is switched OFF and the flip path answers as it did at a254ea6f; (g) is finished on the boot 2 track with D2 to D5 fixed and its interleavings reviewed." One compile-time switch, off in the package build; with it off each hook is its a254ea6f form; the fields stay in the adapter so no offset moves.

## The switch off (the boot 178 build)

- W1. A SetVidPnSourceAddress exit still drops with the switch off, or answers other than at a254ea6f. Wanted, through the legacy DDI and through MPO3 (which ends in the same Internal):
  - NULL hAllocation: STATUS_INVALID_PARAMETER, reason NULL_ALLOCATION, tested before the flag test (a254ea6f:5097-5100), so a NULL allocation with a bad flag still names NULL_ALLOCATION;
  - display not started: STATUS_INVALID_PARAMETER, DISPLAY_STOPPED (5114-5116);
  - publication closed: STATUS_DEVICE_NOT_READY, PUBLICATION_CLOSED (5117-5121);
  - poisoned: STATUS_DEVICE_NOT_READY, POISONED, the gate left (5124-5131);
  - no free slot: STATUS_DEVICE_BUSY, NO_SLOT, the gate left (5132-5137).
- W2. The plane-off path (AgxwDisplayQueueMpoPlaneDisable) drops with the switch off. Wanted as at a254ea6f:4487-4505: not started is INVALID_PARAMETER in the first test, closed and poisoned DEVICE_NOT_READY, no slot DEVICE_BUSY.
- W3. The trace counts a refusal as a drop: wanted, every non-ACCEPTED reason counted rejected and persisted with the FAILURE kind (a254ea6f:4380-4404), and no drop record written from it.
- W4. The vsync gate with the switch off is not a254ea6f's expression (a254ea6f:1424-1436): poisoned means no notification at all, whatever was dropped.
- W5. The vsync worker or the MPO3 completion paths still carry a drop hook with the switch off: the worker's report of an owed completion before its own notification, the MPO3 latch waiting behind an owed drop (AgxwDisplayFlipDropOwedBefore), the retained completion's DisplayMpo3PendingGeneration store.
- W6. DxgkDdiControlInterrupt counts its poisoned refusals with the switch off (VsyncEnableRefusedPoisoned, VsyncEnableRefusedOwed). Wanted: the a254ea6f form (a254ea6f:1672ff), so the two counters stay zero and T4b may expect the whole record zero.
- W7. The drop lock (D5's busy-wait shared between PASSIVE and DIRQL) or a latch clear is taken at AddDevice, the start's publication, the stop or RemoveDevice with the switch off.
- W8. The record exists with the switch off: AgxwFlipDropsV1 written to the driver key (whole, or with only its header), or the adapter's DisplayFlipDrops not all zero (the initializer's Magic, Version and size). Wanted: never written, and all 80 bytes zero, so the T4b decoder knows that a value named AgxwFlipDropsV1 in the driver key is not this boot's.
- W9. A field moves: the adapter size assert leaves 0x5bd90, or a flip field changes offset. Wanted: the fields stay, only code is switched.
- W10. The package build gets the switch on. build-package.py runs build-macos.sh under env -i with a fixed environment and no AGXW_EXTRA_DEFINES; wanted: the default is off in the header, with no build-script change, and the built image has none of the drop code (no UTF-16 AgxwFlipDropsV1 in AppleAgxWddm.sys).
- W11. 2a07aefb's poison re-read in AgxwQueueDisplayFlipWorker stays with the switch off. It exists for drop publication (AgxwDisplayFlipDropPublishable reads DisplayFlipWorkQueued under the poison). It is not independent of D1: the worker pass is what serves an aperture removal first (AgxwDisplayServiceApertureRemoval, before the live check), and the re-read only cancels passes, so it can only widen the time in which no removal runs under the poison. Wanted: behind the switch; off, the a254ea6f form (a254ea6f:4095-4125).
- W12. With the switch off the build warns: an unused static helper or label is an error under /W4 /WX.

## The switch on (the boot 2 track build)

- W13. One of the 27 cases is lost with the switch on.
- W14. The reader's r2 (D2, the cookie ABA in Apply), r3 (D4, Publishable's time-of-check gap) and r4 (D3, a pended MPO3 completion overtaking an older owed drop) are green with the switch on without a fix, or are red in the switch-off build (they must be red only where the drop code is compiled).

## The harness

- W15. The off build defines the switch itself instead of taking the header's default, so it does not test what the package gets. Wanted: off = the header's default, on = -D...=1.
- W16. The two builds share case names, so result.json keeps one verdict for two programs; or r2/r3/r4's red is counted against the gate. Wanted: distinct names and a rule of their own for the boot 2 track's committed red cases.

## D1 (the fresh reader: under the display poison the aperture removal never runs, so a display-held UNMAP stops)

The chain, at ed4708b8: the stop's poison (Display.c:1191); AgxwQueueDisplayFlipWorker returns at once while poisoned; G17 paging goes on through and after the stop (Paging.c:2576-2600); an UNMAP whose range overlaps an entry with DisplayReferenceCount != 0 is refused (Paging.c:3574-3579), requests the removal (3800-3808) and waits up to 1 s (3814-3816); no worker runs, so the refusal stands and the result is 0x10E (the paging program's c7f shows the same end).

- D1a. In the J813's mode, a display reference (an APERTURE reference on a ledger entry) survives a stop that returned success, so a later UNMAP of a former primary's range waits.
- D1b. The same in a mode the J813 does not run: the release of surface pages sits inside the DIRECT_V3 block of the quiesce, while the storage free after it runs in every mode.
- D1c. A stop that fails after the poison (any early exit of AgxwQuiesceDisplayFlip after 1191) leaves the surfaces and their references. StopDevice then fails closed; read, not changed here.
- D1d. An UNMAP inside the stop, between the poison (1191) and the release (1274), waits on a removal the poisoned queue never starts; it completes only if the quiesce releases within the 1 s. Needs VidMm paging concurrently with StopDevice; read, not driven.
