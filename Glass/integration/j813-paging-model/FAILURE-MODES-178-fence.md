# Failure modes: a refused submit's fence (boot 178, REFUSALS-FATAL.md bug 1)

Written 2026-11-21 14:02 EST, before the cases (fence-cases.c) and before the code.

## The rule

The coordinator's shape: "a refused submit's fence counts as completed, in order: it is reported once every
earlier fence on that node has completed, and at once when none is in flight. QueryCurrentFence never stays
behind a refused fence. Monotonic, under the lock Completion.c already uses."

What Microsoft documents (read 2026-11-21):
- DxgkDdiSubmitCommandVirtual
  (https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-dxgkddi_submitcommandvirtual).
  For STATUS_INVALID_PARAMETER the OS puts the calling device in error. The OS itself counts the
  SubmissionFenceId as completed once every earlier packet on the hardware has finished. At that point
  "the driver notion of the last completed fence ID should be updated".
- DxgkDdiQueryCurrentFence
  (https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-dxgkddi_querycurrentfence).
  dxgkrnl calls it when it has waited too long for a fence. The driver calls DxgkCbNotifyInterrupt from it
  only for a hardware-completed fence newer than the last one it reported.
- DXGK_INTERRUPT_TYPE and DXGKARGCB_NOTIFY_INTERRUPT_DATA. DMA_COMPLETED carries the fence of a
  completed DMA buffer.

The decision: a refused fence is never reported with DXGK_INTERRUPT_DMA_COMPLETED.
- The OS counts it completed by its own rule.
- No DMA buffer of it ran.
- A report of a fence VidSch no longer expects is bugcheck 0x119/1 (A8, boot 93).
Only the driver's notion moves. That notion is LastCompletedFence: what QueryCurrentFence returns, what
DMA_PREEMPTED's LastCompletedFenceId carries, and the reference that suppresses older terminals.

## The design under test

- **The predecessor.** Both submit DDIs (AgxwSubmitCommandVirtual, Submit.c; AgxwSubmitCommand,
  Completion.c) record their fence at entry as the newest fence that entered a submit DDI
  (SubmitNewestFence, a valid bit and the fence). The value before that entry is the fence's
  predecessor. It is not F - 1, because dxgkrnl also spends fence IDs that never reach a submit DDI
  (preemption requests).
- **The refusal.** Every exit of AgxwSubmitCommandVirtual that is not STATUS_SUCCESS returns
  STATUS_INVALID_PARAMETER. Each one records the fence with its predecessor in a slot (RefusedFences,
  one LONG64 per fence: fence << 32 | the distance back to its predecessor; 0 is a free slot). Then it
  arms the deferred completion timer, as every CPU-completed fence does. It never calls into dxgkrnl
  from the DDI.
- **The completion.** A refused fence is due once LastCompletedFence has reached its predecessor. Inside
  the DxgkCbSynchronizeExecution routine that writes LastCompletedFence (AgxwCompletionSynchronizedNotify),
  every due refused fence moves LastCompletedFence to the newest of them:
  - before a preempt's snapshot,
  - after a terminal is written, so a fence whose predecessor just completed moves in the same routine.
  The deferred worker and QueryCurrentFence run the same step through their own synchronized routine
  (AgxwCompletionDrainRefusedFences). A refused fence that a newer real terminal passed first is retired
  as covered.
- **QueryCurrentFence** returns the newest fence reachable from LastCompletedFence through due refused
  fences, even when the synchronized boundary is busy.
- **Counters**: RefusedFenceSeen, RefusedFenceCompleted, RefusedFenceCovered, RefusedFenceRepeated,
  RefusedFenceOverflow, and RefusedFenceLast (the newest fence completed this way).
- **The end-of-boot read** is the DDI journal (AgxwG17DdiJournal):
  - reason FENCE_REFUSED, statuses AGXW_REFUSED_FENCE_JOURNAL_*;
  - a refusal on SUBMIT, with predecessor << 32 | fence;
  - a completion on NOTIFY, with count << 32 | fence;
  - the first 16 of each are written, then powers of two.

## Ways it can fail

F1. **Never counted (the bug).**
- What happens: nothing moves LastCompletedFence for a refused fence, so QueryCurrentFence stays below it
  after every earlier fence has finished. dxgkrnl's timeout check asks QueryCurrentFence and sees the
  driver behind a fence the OS counts completed: a TDR or a hang.
- Cases: f1 (idle), f3 (two), f2 (behind an in-flight fence).

F2. **Counted too early.**
- What happens: LastCompletedFence moves to F while an earlier accepted fence G < F is still in flight.
  Then G's own DMA_COMPLETED is suppressed as not newer (AgxwCompletionSynchronizedNotify; the G17 ring
  drops it as stale), so dxgkrnl never learns G finished. A preempt acknowledged then would carry
  LastCompletedFenceId >= F while G runs.
- Check: QueryCurrentFence stays at the newest completed fence below G until G completes; G's report
  reaches dxgkrnl (not subsumed).
- Cases: f2, f2b.

F3. **The earlier fence in another completion source.**
- The legacy FIFO (CPU-completed paging and presents), the G17 ring, the G14 completion store, and
  preempt-held or fence-dependency submits all hold fences that count as earlier.
- The rule must wait for all of them, not only the source it shares a queue with.
- Cases: f2b (a paging fence through DxgkDdiSubmitCommand, CPU-completed through the FIFO), f13
  (a preempt-held submit accepted before the refusal).

F4. **Goes backwards.**
- What happens: after F is counted, a terminal for a lower fence (late, stale or repeated) lowers
  LastCompletedFence, or is sent to dxgkrnl (0x119/1).
- Check: LastCompletedFence never decreases, and nothing not newer than the last report reaches
  DxgkCbNotifyInterrupt.
- Cases: f4; checked after every case.

F5. **DMA_COMPLETED raised for the refused fence.** Against the decision above, and fatal by A8.
- Check: the model's dxgkrnl flags any report of a fence that was refused or never accepted.
- Checked after every case.

F6. **Counted wrong.**
- The counter must rise once per refused fence completed by the rule.
- A refused fence that a newer real terminal passed first counts as covered, not completed.
- Cases: f5 (counter), f6 (covered).

F7. **Repeated.**
- What happens: dxgkrnl resubmits a refused fence (Resubmission after a preempt) and it is refused again.
  It must not take a second slot or count twice. A refusal of a fence at or below LastCompletedFence
  counts as repeated.
- Case: f7.

F8. **Written outside the boundary.**
- What happens: LastCompletedFence is written at PASSIVE while a synchronized terminal routine runs on
  another CPU: a lost update, and the notion goes backwards.
- Check: the model compares LastCompletedFence at every entry into DxgkCbSynchronizeExecution with its
  value at the previous exit.
- Checked after every case.

F9. **A lock or a callback at DIRQL.**
- What happens: the synchronized routine takes a spin lock or writes the DDI journal (a spin lock and a
  work item): IRQL_NOT_LESS_OR_EQUAL.
- Check: the model traps KeAcquireSpinLock and the journal above DISPATCH_LEVEL.
- Checked after every case.

F10. **Lost while the boundary is busy.**
- What happens: AgxwSynchronizeDxgkInterrupt is a try-lock. If another producer holds it at the refusal
  and at QueryCurrentFence, the fence must still be reported by QueryCurrentFence, and must be completed
  later by the deferred worker.
- Case: f8.

F11. **The deferred worker never runs.**
- What happens: the timer's worker is queued only when AgxwCompletionPollWorkOutstanding sees work. An
  idle adapter with one due refused fence (boot 178's shape) would never complete it.
- Case: f8 (work seen while due, not after).

F12. **Retried for ever.**
- What happens: a drain that cannot reach the boundary for good (no interface, wrong IRQL) re-arms the
  timer every 500 us. Only a busy boundary re-arms.
- Case: f16.

F13. **Slots full.**
- What happens: more refused fences waiting than slots. An overflowing fence must never be counted early.
  It is counted as overflow and journalled, and a newer terminal covers it.
- Accepted limit: until that terminal, QueryCurrentFence may stay behind it.
- Why it cannot happen at boot 178's scale: each pending refused fence is a different device, because the
  OS fails every later call on a device in error, so 32 slots need 32 devices refused while the GPU is
  busy.
- Case: f9.

F14. **Wrap.** Fence IDs wrap at 2^32. Every comparison must be modular (AgxwFenceIdIsNewer).
- Case: f10 (fences across 0xffffffff -> 0).

F15. **The predecessor taken as F - 1.** A fence ID dxgkrnl spent without a submit (a preemption
request) would make the refused fence wait for ever.
- Case: f11 (a gap before F, nothing in flight: counted at once).

F16. **A refusal path missed.**
- Every way AgxwSubmitCommandVirtual answers STATUS_INVALID_PARAMETER must be converted: the inner
  refusal (the no-producer refusal of boot 178), the TDR drain gate, and a preempt-held record that
  could not be queued.
- A status other than SUCCESS and INVALID_PARAMETER must not leave the DDI (bugcheck).
- Cases: f1 (inner refusal), f12 (drain gate), f13 (held record not queued), f14 (an internal status
  that is not INVALID_PARAMETER).

F17. **The preempt snapshot behind.** A DMA_PREEMPTED delivered while a refused fence is due must carry
LastCompletedFenceId at or past it. Its snapshot and the refused fence are applied in the same
synchronized routine.
- Case: f15.

F18. **Out-of-order entry.**
- What happens: if dxgkrnl ever entered a submit DDI with a fence older than the newest that had
  entered, the refused fence's predecessor is that newest. The fence is then never counted by the rule,
  only covered by a terminal at or past the newest. It is late, never early.
- Case: f17.

F19. **Evidence lost.** The counters live in memory only.
- The end-of-boot read needs the DDI journal: a SUBMIT entry for the refusal (fence and predecessor) and
  a NOTIFY entry for the completion (fence and count).
- Neither may flood the 64-entry ring: the first 16 of each are written, then powers of two.
- Cases: f1 (both entries), f5 (the count in the entry).

F20. **A fault as the earlier terminal.** A DMA_PAGE_FAULTED for the earlier fence is that fence's
terminal; the refused fence after it then counts completed.
- Case: f18.

F21. **The crash snapshot's layout.**
- The adapter's size assert must move with the appended fields.
- The 64-bit slots and SubmitNewestFence must be 8-byte aligned. An unaligned 64-bit interlocked
  operation faults on ARM64.
- Check: the kernel build's static asserts (kernel-check). Not a harness case.

F22. **Reset and PnP stop.**
- Pending refused fences survive a TDR reset or a PnP stop. By the rule they are counted only once their
  predecessor is reported. A predecessor discarded with the old epoch is never reported, so they wait
  until a newer terminal covers them. Late, never early.
- Not a harness case: AgxwCompletionAbandonAfterDmaStopLocked is G14-only and not touched.

F24. **A refusing exit left out** (the coordinator's addition, 2026-11-21).
- The rule must hold at every exit where DxgkDdiSubmitCommandVirtual refuses on the J813, not only at
  the lift-off refusal.
- Each exit is driven through the real DDI, the real AgxwSubmitCommandVirtualAdmitted and, where the
  exit lives in Submit.c or J813.c, through the real code. Inner itself is condensed to its G17 path in
  fence-model.c; G17Render.c's own checks are stood in for, with that function's status and journal
  reason.
- For each exit: 12 refused there while 11 runs waits, then counts in order; 13 refused there at idle
  counts at once.

The exits found, and their cases:

| exit | where | case |
| --- | --- | --- |
| lift off (no producer) | J813.c AgxwUnifiedNoProducerRefuse, from G17Render.c:2086 | e1, f1-f11 |
| marked process (binds dropped) | Submit.c:912, G17Render.c:2390-2416 | e2 |
| poisoned adapter: PagingPoisoned | Inner, Submit.c:8396 | e3 |
| poisoned adapter: CompletionPoisoned | Inner | e4 |
| poisoned adapter: MailboxPoisoned | Inner | e5 |
| stop gate: Stopping | Inner, Submit.c:8407-8413 | e6 |
| stop gate: not started, hardware not prepared, firmware not booted, no context backend | Inner, Submit.c:8407-8413 | e7 (firmware not booted) |
| malformed arguments | Submit.c AgxwSubmitArgumentsValidate, from Inner | e8 |
| context not resolved | Submit.c AgxwSubmitG17Locked | e9 |
| private data refused | AgxwSubmitG17Locked | e10 |
| VM not published | AgxwSubmitG17Locked | e11 |
| DMA fetch failed | AgxwSubmitG17Locked | e12 |
| the G17 session lost (and G17Render.c's later command checks) | G17Render.c, after the no-producer check | e13 |
| the TDR drain gate | the DDI | f12 |
| a preempt-held record not queued | the DDI | f13 |
| an inner status that is not the DDI's | any exit that skips Inner's tail | f14 |

Three exits have no case:
- The scratch allocation failure in Inner. It leaves through the same tail as e3-e7.
- The write-contract mismatch in AgxwSubmitG17Locked. AgxwSubmitArgumentsValidate refuses both of its
  conditions first, so it is unreachable behind e8.
- The fence-dependency path. It is not taken on G17.

DxgkDdiSubmitCommand never refuses: every exit answers STATUS_SUCCESS, so it has no refused fence.

F25. **A completion arrives for a refused fence** (the coordinator, 2026-11-21: "a submit that returns
non-success has left nothing behind that can complete later under that fence").
- What happens: an exit fails after a job, a pending entry or a fence record exists for the fence, and a
  late completion reports a fence the scheduler has already counted (0x119). While the fence still waits
  for its predecessor, the report also moves LastCompletedFence past an earlier fence still in flight.
- The rule at the boundary: every fence terminal reaches dxgkrnl through
  AgxwCompletionSynchronizedNotify. A terminal for a fence the DDI refused is silenced there. It is
  answered as subsumed, so its producer retires it, nothing is sent, and it is counted
  (RefusedFenceLateSilenced, and the journal's AGXW_REFUSED_FENCE_JOURNAL_SILENCED). The refused fence
  itself still counts once, in order.
  - A fence that has already counted is not newer than LastCompletedFence, so the existing subsumed test
    silences it.
  - A fence still waiting is matched against its slot.
- Known gap: an overflowed refused fence (F13) has no slot and is not silenced. On the J813 no exit leaves
  anything that could complete (the exit table in REPORT.md), so the gap goes with boot 2's item 3.
- Case: g1 (late completions while the fence waits and after it counted).

F23. **The QueryCurrentFence view racing a concurrent completion.**
- What happens: a completion on another CPU clears the slots before it writes LastCompletedFence, and
  the view misses both.
- Prevention: the completion writes LastCompletedFence first and then clears the slots, and the view
  re-reads LastCompletedFence after its scan.
- By construction; the host model is single-threaded.
