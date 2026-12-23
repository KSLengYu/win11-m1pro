# G17 graphics target replacement — before implementation

Base: reviewed shared-aperture V2 commit
`9d96606129fb2970e525d8966b0d5e5df19ba938`. The installed .23.1 package,
its .23 SYS, and frozen .24 source/packages remain unchanged. This work concerns
only driver-owned target metadata/storage and the submission/census lifecycle.
Client color/depth allocations, shared-resource security, scanout leases,
display topology, activation policy and UMD selection are outside this change.

Observed source defect: after the first retired graphics generation,
`check_command` refuses width/height/layers/utile changes solely because the
driver objects were sized for the first shape. DWM and ordinary applications
need different target sizes on one device/context. Deleting that comparison
would allow the firmware to overrun tilemap/TPC storage and reuse stale deflake
state. The accepted command must instead have a complete, correctly sized owned
target state before publication.

## Failure and lifetime model

1. A shape change arrives while graphics work, compute work, a queue entry,
   firmware stamp, outer/inner ring head, or completion signal is outstanding.
   Refuse with no backing, mapping, descriptor, queue, slot, or generation writes.
   Software `inflight == 0` alone is insufficient: use the existing all-queue
   `owner_retired` proof, including queue12 after any compute generation.
2. Wrong/unpublished TTBAT, changed root, stale object leaf, permission mismatch,
   crashed firmware or broken owner: refuse or preserve the existing terminal
   classification. Target rebuilding must not bypass KM's full object census.
3. Malformed command, unsupported layer/sample/utile/size, uncovered client VA,
   overflowing layout, capacity/journal limit or exhausted VA arena: refuse
   before destructive changes. Existing translator and allocation bounds stay.
4. Allocation or mapping fails after mutation starts. There is no job memory
   free callback; allocation failure may itself retain backing. Never fabricate
   rollback or free a firmware-visible object. Record a terminal retained fault
   after a partial mapping/unmapping/state rewrite; no submit or owner handoff
   may proceed from incomplete target state.
5. A larger target reuses too-small storage, heap metadata overlaps tile lists,
   TPC uses the old size, or deflake/status/auxiliary bytes retain old geometry.
   Validate actual physical capacity and current mapping, rebuild the geometry
   state and descriptors, and establish ordering before any doorbell.
6. Repeated grow/shrink/alternation leaks unbounded backing or VA space. Use an
   explicit bounded capacity/lifetime policy, reuse sufficient storage after
   retirement, and account every retained allocation. Do not describe retained
   old backing as reclaimed. The maximum admitted layout remains explicit.
7. Partial target replacement is omitted from KM's object census, leaf checking,
   destruction, scrub or rebind. The actual current target objects must be
   collected and verified before publication. Old mappings must either remain
   explicitly owned/censused or be demonstrably removed; forgetting them is not
   cleanup. Mapping failures remain diagnosable and terminal.
8. Resizing resets live USC/UMA/PB ownership, queue registration, compute state,
   completion stamps, counters or global generation. Preserve these owners and
   the original generation sequence; change only target-dependent state. The
   fresh first graphics and compute-first/lazy graphics paths remain valid.
9. A shape change follows creator/device handoff. New client VAs must be
   translated against the new VM, mandatory scrub/rebind must remain enforced,
   and no previous client's content may survive into the new owner.
10. A refused command poisons the next valid same-shape submission. Admission
    evidence may change, but no persistent target/generation state may change
    before admission; a valid later command must still work.
11. An oversized or failed state replacement is accidentally reported as a
    completed fence. Completion occurs only after the existing firmware/ring/
    signal proof; errors cannot manufacture a generation or successful fence.
12. Kernel stack use grows with a target/object copy. Use bounded small plans or
    explicitly allocated driver state; inspect the real ARM64 linked stack and
    fail builds that exceed the existing contract.

## Planned meaningful verification

Extend the existing actual-production-core first-compute/job E2E, preserving its
explicit firmware/OS modeling boundary. First record the old shape-refusal on
the desired retired sequence. Exercise actual compute→graphics64→graphics256
→smaller→larger, repeated alternating sizes, compute between resizes, and
scrub/rebind to a new context. Verify current object capacities/VA/PTEs, all
queue heads/stamps, untouched compute/USC state, generation/fence order and
artifact journals. Inject incomplete retirement, allocation/map failures and
actual command/layout faults at the replacement boundary. A targeted mutant
that skips retirement or rebuilding must fail for a causal reason.

Reuse existing .24 shared-aperture and cold/render regression evidence as
appropriate; run changed-source regressions once, not a mirrored unit matrix.
Record compiler/source/input hashes and reproducible logs/artifacts, plus a
real Windows ARM64 SYS build. Modeled firmware cannot qualify hardware target
replacement, arbitrary DWM workloads, scanout, shared-primary or smoothness.

The hardware proposal will use a future separately activated boot, exact
before/after images for multiple target sizes on the same device/context,
interleaved compute, genuine fence/journal retirement, and retained graceful
shutdown. Root alone chooses and executes it after independent review.

## Selected storage policy (before implementation)

Grow the tilemap and TPC to power-of-two capacities from 16 KiB through the existing 256-page/4 MiB per-object mapper limit. Shrink and same-capacity changes reuse backing. A maximum of eight replaced objects per category (sixteen total) remains mapped, owned and included in the complete census, scrub and rebind. Thus cumulative storage is less than twice the peak capacity per category, plus unchanged fixed target objects; no unbounded allocation per resize, no new free/unmap/TLB lifetime. Increase the KMD census capacity from 48 to the shared public bound of 51. Partial growth keeps both old and partially allocated new backing reachable from the faulted job; it does not publish, hand off or pretend rollback.

Before mutation, translate the entire command and check all capacities, retirement, slots and arena reservations. An admitted shape change resets all six target objects and rebuilds deflake/heap metadata after retirement, preserving USC/UMA/PB, queues, stamps and generation history. The KMD calls graphics preparation for each graphics command and refreshes the complete census before the existing submission doorbell. Direct core callers also enter the same preparation path.

The focused replay is lifecycle evidence with modeled firmware and fixed captured command streams/output effects. It cannot prove actual large-surface shader correctness or firmware acceptance. Real varied-size GPU captures remain a separate campaign requirement.

## Partial-growth teardown audit

The job owns each old object before the active field is reused for allocation; user_object writes partial new allocations directly into that active field. Failure calls fault(), quarantines/stops the boot and sets job->faulted. AgxwG17rPublish takes its existing Lost path before refreshing Vm.Objects; SubmitLocked invokes Lose/DropOutstanding before adding a published fence. This cached list is intentionally not treated as a complete successful census. DestroyDevice retains the entire Job pointer/backing in its retained record. Both AgxwG17rScrubLocked and reusable-job selection require handoff_ready, which refuses faulted jobs before scrub/rebind. The focused E2E executes the actual publication body with second-allocation failure and verifies retained old/new fields, Lost, no publication and all three handoff/scrub/rebind refusals. No cleanup/free success is claimed for this terminal state.
