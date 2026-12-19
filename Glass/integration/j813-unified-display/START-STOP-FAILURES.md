# Unified J813 start/stop transaction — pre-code failure model

This prepares the real startup/retained-stop path behind the still-closed
AURA8171 preflight. It does not activate FULL, change firmware, or free any
firmware-visible allocation. The first package remains gated on standard-primary
coherence and the final producer/present integration.

1. A unified start must not consume the diagnostic G17R arm or run G14 stages.
   Use its own exact one-shot driver-key arm, the already validated 9+7 resource
   snapshot, J813 profile and FULL policy. The separate DCP session arm is still
   consumed by its owning platform code; absence/failure cannot publish an adapter.
2. All interface, identity and snapshot checks precede arm consumption. The
   process-wide once-per-boot marker precedes firmware work. No restart or retry
   replaces a retained session, pool, display owner or resource snapshot.
3. The bounded NC primary pool is created before firmware/adapter publication.
   GPU boot and G17 VM/queue initialization, embedded DCP start, exact one-source /
   one-target validation, nominal mode timing and exact H17G capability admission
   must all succeed before Started/source counts are published. A partial start
   leaves every firmware-visible object retained and records failure; it never
   invokes the G14 rollback or advertises an empty successful adapter.
4. Stop first closes and drains public submission admission. The actual G17
   all-queue owner-retirement predicate must hold, including pending writes and
   quarantines, before display memory ownership can be released. A software
   fence count, timeout or a stop request alone is not that proof.
5. DCP delivery remains running through exact POST-target D590 completion and
   event drain. KMD then unmaps every token; OwnerTryStop must independently prove
   no handles/hooks remain. Timer notifications never satisfy this barrier.
6. Completion workers and prewarm must drain before the G17 CPUs stop. Preserve
   the existing two-ASC stop sequence and poll only the existing control/status
   predicates. An unsuccessful readback is terminal closed admission with all
   memory retained; no invented crash is recorded to reuse fault cleanup.
7. Successful retained stop means no admitted client work, exact display release,
   stopped ASC CPUs and retained backing. It does NOT prove permission to reclaim
   arbitrary firmware DMA mappings. Do not advance the lifecycle DMA-reclamation
   boundary or permit ordinary Remove/G14 finalization/warm restart. Reboot is
   the recovery and reclamation boundary for this candidate.
8. StopAndReleasePostDisplayOwnership must return the actual nonempty POST
   description only after those barriers, using the embedded owner's real API.
   Failure after closing display admission stays closed. Retry may finish the
   same retained transaction but cannot issue a new firmware start or swap epoch.
9. Poll/flip callbacks may already be queued under dxgkrnl synchronization.
   Preserve existing bounded deferred drains; do not wait on a global DPC flush
   from the PnP callback or hold DeviceLock across a worker/firmware wait.

Validation reuses the compiled production startup/lifecycle/boot bodies with
modeled OS and firmware effects, including failure at each publication boundary,
outstanding queues, failed POST retirement, token cleanup failure, deferred worker
failure, ASC readback failure and idempotent retained-stop retry. Existing full
DCP/DART and G17 queue retirement workflows remain the owning lower-level proofs.
The artifact explicitly labels modeled effects and binds all selected source.
