# G17 runtime-device bridge: failure model before implementation

2026-11-10. This is an offline implementation candidate, not a registration or hardware qualification. Aurora base `efe923febb08a83824bbd178eaf49e825abef005` contains the separately reviewed allocation-query op4 candidate. Mesa base is `d32097a72d4f12d783b17f8fb605beaf90c30f2b`. Frozen builds and source worktrees remain unchanged.

## Contract and scope

Port the existing callback/resource and shared-VA mechanisms onto current G17 Mesa rather than applying the historical overlay wholesale. Preserve the 64-slot consumer registry, context/resource handle domains, process/adapter VA identity, current G17 layout and reserved ranges, trusted allocation-query checks, restricted-aperture shared/primary rejection, and current submit/fence/device-loss behavior. Do not implement a warm-up, weaken probes, infer a kernel handle from a runtime handle, or change kernel/INF registration.

ABI4 appends the runtime adapter to the existing bridge prefix and requires exact version/size plus nonnull callback table, runtime device, runtime adapter, generation cell and in-flight cell. The publisher already captures the runtime adapter at OpenAdapter and the runtime device/callbacks at CreateDevice. Device escapes use `pfnEscapeCb(hRTAdapter, &escape)`, with `escape.hDevice=hRTDevice`; adapter-only operations retain the raw adapter thunk. Verify the vendored escape layout and typed callback against the installed WDK, not assumptions about similar thunk structures.

## Failure cases and required evidence

| Failure | Required behavior / evidence |
| --- | --- |
| v3 consumer/provider silently accepts v4 or missing adapter/lease | Exact ABI and structure size check at both ends; all lifetime fields required; mismatches fail device creation. |
| Runtime device passed as Escape's adapter, or a bridge sentinel reaches raw gdi32 | Callback route uses captured hRTAdapter and hRTDevice in their distinct fields; raw fallback only for adapter scope. Exercise real production routing with distinct synthetic identities. |
| Foreign/zero/stale device or context token reaches another provider | Validate exact owner sentinel before callbacks. Current op4 requires flags zero and context zero; refuse nonzero values rather than silently discarding or translating them. Op3 remains unsupported by the candidate KMD. Any future context-bearing escape needs its own contract. |
| Provider revoked between generation check and callback | Enter the stable in-flight cell before the final generation check; leave after callback. ABI4 never accepts missing lease cells. |
| Publisher DLL unloads while a stale consumer still reads static generation/callback cells | Acquire a real GetModuleHandleEx reference before reading exports/cells, retain it for the installed provider/winsys, release after provider teardown; release every failed-install reference. GetModuleHandle alone is not ownership. |
| Unpublish times out and frees the runtime while a callback still runs | Revoke and exclude acquisition under lock, release the lock, wait for actual drain without a timed success path, then clear/reuse the same tenancy. Never hold the registry lock while draining callbacks. |
| Release build uninstalls a provider with live resources or contexts | Preserve its registry ownership and publisher module reference; report failure instead of relying on an assert that disappears under NDEBUG. Successful cleanup alone permits slot/module release. |
| Re-begin or slot exhaustion leaves a misleading TLS handoff | Reserve successfully before publishing TLS. Return failure to CreateDevice for duplicate owner/no safe slot; never refresh callback storage under an existing tenancy. |
| CreateDevice failure revokes callbacks before nested resource cleanup | Release all nested DXVK/Honeykrisp objects before unpublish/drain on failure, matching normal destruction order. |
| Two winsyses overlap dynamic/fixed GPU VAs or free each other's bootstrap alias | Preserve shared process/adapter-root allocator and exact bootstrap ownership checks; exercise collision, partial-open rollback and independent teardown. |
| A callback runs under a core registry/context/resource lock and re-enters it | Snapshot/resolve under locks, release them before runtime calls, retain the provider lifetime lease across the actual callback. |
| Imported/borrowed geometry is taken from user metadata, or borrowed allocation is freed | Keep KMD op4 validation and local/external size/flag/range checks; preserve borrowed ownership and wrapper-before-owner destruction. |
| Historical runtime-resource overlay discards G17 admission or introduces unsupported exports | Port only the required ownership handoff and capability behavior onto current code; retain G17 restrictions and fail unsupported resource operations explicitly. |
| Obsolete AGBP GET_POOL is treated as a real zero-sized G17 budget | Keep current G17 memory-budget/residency policy; do not graft the old carveout budget hook into it. |
| Backend imports recurse into system d3d11/dxgi or the wrong DXVK pair is used | Build the actual UMD-safe renamed pair with required interop/synchronization patches; retain source/PE/dependency receipts. App-local pair is not a substitute. |
| Offline validation is mistaken for cold-compute, full DWM or smooth desktop qualification | Record exact source/tool/output hashes and test scope. Actual callback device creation, shared resources, completion, first compute, resize, teardown and display/DWM topology still require physical gates. |

## Verification plan

Use the installed WDK/SDK and existing compilers only. Compile ABI/layout assertions against real headers; build actual Mesa ICD and UMD/provider objects; run a production-code host integration flow for bridge acquisition/routing/revocation/resource bookkeeping, with retained artifacts and meaningful negative cases. Preserve existing isolated tests that cover bugs this integration flow does not exercise. Do not add implementation-mirroring unit tests afterward.

The inherited UMD's separately bounded `presentInFlight` destruction path is an additional runtime lifetime limitation. This bridge port must not claim that source inspection or its callback drain proves the entire D3D/DWM destruction path safe.

## Build isolation failure observed before the fix

The first UMD DXVK preparation under the new Aurora worktree returned success
from git apply while printing Skipped patch for every hunk: git discovered the
enclosing repository and its subdirectory filter excluded the archived files.
No renamed target existed, so the build correctly stopped without output DLLs.
The fix must give scratch its own Git root, prove that exact root, and reverse
check every patch after applying it. Validate inside a real enclosing repository,
including a context mismatch negative; never change targets to stock DLL names.
The frozen app-local build had no UMD patches and is not affected.

## Reviewed lifetime/identity refinements

Every device callback, including context-create failure cleanup, takes the
publisher lease; a generation precheck alone is insufficient. ABI4 also carries
the runtime adapter's QueryAdapterInfo callback (Win64 structure size64). The
consumer validates independent runtime/raw private identities, then requires a
complete bounded enumeration with exactly one qualifying Aurora adapter and the
selected LUID. This establishes only the supported unique-adapter case, not
generic equality of opaque runtime handles and LUIDs. The current-Mesa port
requires T8142/G17G/M5; other nonbridge chips keep their existing paths.

Current-Mesa shared arenas preserve firmware holes, capture/replay partition and
fixed USC base reservation. A fixed-alias transaction drops its lock for runtime
calls and retains a pending owner. A failed bind/unbind quarantines the root;
existing siblings reject subsequent submit as device-lost, and future allocations
and registrations fail. Poison uses atomic accesses. Already submitted physical
work cannot be recalled by this host code and remains a hardware recovery gate.

A same-thread nested bootstrap create fails before claiming an alias. A teardown
that reenters while its backing is part of the enclosing callback cannot safely
return to code that frees it: top-level Vulkan destroy and common/partial Mesa
cleanup wait before freeing; same-thread claimant teardown explicitly preserves
the object/stack indefinitely (process exit is required), with no finite-success
path. A nested failed open with no alias stake may clean up. Lifecycle replay
must prove these preserve/refuse cases, ordinary foreign-thread drain, and root
quarantine. This is containment of invalid teardown reentry, not smooth runtime
qualification or an assertion that every higher D3D teardown path is safe.

The current runtime callback table has no OpenResource operation. The outer D3D
runtime supplies an already opened allocation, imported through the existing
private tagged-local path and trusted op4 query. Bridge-mode raw create/destroy,
global/NT query/open and ShareObjects entries now explicitly refuse before a
sentinel/resource token can reach gdi32. This keeps real runtime-owned local
imports and preserves the existing G17 shared/primary gates; standard Vulkan
Win32 global/NT imports are not qualified by this private UMD bridge.

Fixed content readiness: a deferred sibling or handover must never observe an
uninitialized USC stage-helper backing. In bridge mode initialize the page
before registering/binding its fixed alias. Explicitly initialize the zero page
before its claim as well; scratch contents are undefined by their existing
contract. Compare guard size and sparse-alias offset when joining an arena.

Enumeration output ownership: close each distinct nonzero handle from a
successful bounded EnumAdapters2 result exactly once, even when subsequent
identity validation fails. Zero/duplicate output handles refuse acceptance.
Failure status has no documented partial-output ownership and leaves count
undefined; do not close unproven values or call this clean retirement. An
impossible oversized successful count likewise refuses without treating the
buffer as a proven output list. Any such failure prevents bridge installation.

Consumer teardown has a separate lifetime: publisher leases cover runtime
callbacks, but a thunk still updates its consumer context/resource bookkeeping
after a callback returns. Before freeing a consumer slot or module reference,
close admission and drain stable per-slot whole-thunk counts outside the registry
lock. Never reset shared counters during reuse. The lifecycle replay must hold
a callback, begin both publisher revocation and consumer close, verify neither
returns early, and reject subsequent consumer entry after close.

Reentrant consumer teardown: a runtime callback may synchronously reach device
destruction while its own whole-thunk lease is active. Waiting only on the global
call count silently self-deadlocks; returning instead lets enclosing HK/common
cleanup free active state. Track per-thread admitted depth in stable slot cells.
At each HK/common/winsys teardown entry, before any cleanup (including construction
failure), detect participation in that slot and close further admission, diagnose,
and preserve the active stack/object/module indefinitely. Repeat this check in
consumer_close as defense in depth. This is explicit fail-closed containment,
not successful or worker-deferred destruction. Foreign-thread close still drains
normally. E2E replay must enter a real guarded callback, reach actual teardown
preflight, observe the preservation marker/liveness, and prove a following free
marker is never reached. Child termination is host-only test cleanup.
This retention is an interim safety measure. Reentrant destruction remains
unqualified; implementing and validating a properly owned deferred-destruction
path remains required for full lifecycle completion. The normal teardown path
can be qualified independently; retaining a process is never a cleanup PASS.
