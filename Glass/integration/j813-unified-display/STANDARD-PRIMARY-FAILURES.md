# CPU-visible standard primary and shadow coherence

Pre-code contract, 2026-11-10. Base: 747eea6 (including CDD 1ad09d2).
The installed .23.2 driver and every frozen component remain unchanged. FULL
startup remains closed. This slice owns memory/paging, standard-allocation
metadata, and the small CDD reverse-copy caller boundary.

## Actual gap and owning contracts

The standard shared primary is CPU-accessible. Do not change its public role to
PRIMARY|DIRECT_SCANOUT|NO_CPU_MAP. The existing direct-primary pool is a separate
GPU-only role. `GetStandardAllocationDriverData` must continue to describe the
standard primary and its matched lockable shadow with exact geometry/pitch.

Microsoft's shadow-surface contract explicitly requires both shadow-to-primary
and primary-to-shadow copies. The current G17 CDD path accepts only a GPU-only
primary destination, and its native completion path does not publish a
CPU-visible primary's GPU result to the VidMm source pages.

Sources:
- https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmdt/ne-d3dkmdt-_d3dkmdt_standardallocation_type
- https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dukmdt/ns-d3dukmdt-_d3dddi_allocationinfo2
- https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmdt/ns-d3dkmdt-_d3dkmdt_shadowsurfacedata
- https://learn.microsoft.com/en-us/windows-hardware/drivers/display/allocation-usage-tracking

DeviceLock serializes this driver's transactions; it does NOT prevent a user
from writing a mapped allocation. Lock2 synchronization belongs to the UMD.
The supported standard CDD source is an unlocked shadow followed by an ordered
Present, as specified by the shadow contract. Arbitrary simultaneous CPU writes
are not made safe by a KMD lock and are not a qualified client behavior. Standard
GPU use requires exact v6 allocation ownership and runtime synchronization;
there is no claim that the existing GPU-only Triton reopen path supports it.

## Storage and publication design

VidMm-owned CPU pages retain their declared WC/WB attributes and identity.
The standard primary's GPU-native storage is a separate bounded NC mirror, with
explicit copy-in before publication and copy-out only after genuine all-queue
retirement. A failed/partial coherence transaction poisons the allocation and
retains ambiguous GPU ownership. No content/nonzero-byte heuristic chooses an
authority. Source aliases must still belong to the same live allocation and
mapping generation before either direction touches them.

Two additional bounded NC snapshots belong to each standard primary. DCP sees
only immutable snapshots, never the writable CPU/GPU mirror. Snapshot acquire
chooses a slot with zero outstanding physical leases, copies completed content,
then publishes its generation and retained page vector. The previous slot may
remain current. If both are held, refuse without modifying either. Exact
generation release follows real DCP retirement/unmap, not elapsed time.
Display must bypass allocation/address-only cache hits for this role and evict
a genuinely retired surface before acquiring the next snapshot. Peer owns that
small Display.c hook. GPU-only direct-primary behavior is unchanged.

## Failure cases before implementation

1. Standard metadata size-query mutates its union; shape/pitch mismatch; public
   CPU flags accidentally changed; inferred universal NonCpuVisible exemption.
2. Admission accepts direct/adopt/private/sparse/unknown standard roles, bogus
   format, overflowing geometry, insufficient backing, or partial allocation.
3. CPU write/read uses a stale/unmapped VidMm alias, wrong cache attribute,
   foreign allocation/offset, or a fragmented mixed generation.
4. Shadow/primary geometry, byte format, row stride, rectangles, source offset,
   source/destination identity or bounds disagree. Validate before first write.
5. All-zero source must overwrite a previous nonzero image; completed GPU bytes
   must survive next CPU read; neither direction selects by content heuristics.
6. CDD reverse copy accidentally queues a display flip of the shadow. Only a
   primary destination returns the temporary display lease.
7. CPU copy or paging races any pending/inflight/retained GPU owner, mapping
   reference, partial failure, stop, destroy, or quarantine. Refuse/retain.
8. Accepted GPU publication overwrites unretired standard content, skips
   copy-in, copies out before all queues retire, or publishes a successful
   fence after partial copy-out. Preserve exact v6 refs until completion.
9. A single standard allocation is presented repeatedly while DCP holds the
   previous frame. Never overwrite it or require an impossible unrelated flip;
   alternate snapshots, and refuse only when both are still genuinely leased.
10. Stale snapshot release decrements a recycled slot, copied page vector loses
    ownership, failed MapScanout/Unmap frees retained pages, or destroy releases
    the pool while any exact snapshot lease remains. Retain on uncertainty.
11. Source writes race snapshot copying: require the ordered runtime/Present
    contract, and state the unsupported unsynchronized-CPU case explicitly.
12. Paging TRANSFER/FILL/UPDATE or a legacy refresh bypasses coherence and
    writes a current snapshot or copies an obsolete mirror over CPU pages.
13. Failure after a prefix copy is reported as reusable complete content.
    Poison/STOP; no speculative rollback or retry over ambiguous writes.

## Verification scope

Extend an existing actual-source provisioning/ownership workflow, including a
single primary reused for at least three presents, exact alternate snapshot
bytes, delayed predecessor retirement, stale-release refusal, both shadow copy
directions, zero-content overwrite, genuine GPU-retirement boundary, and a
targeted omitted-coherence mutant. Produce source-bound repeatable artifacts.
Native ARM64 build checks the real WDK boundary. Modeled OS/firmware scheduling
is labeled; no new test result constitutes Windows lock or physical scanout
qualification. No broad mirrored unit matrix is planned.

## Capacity correction before the revised snapshot implementation

Root review identified that two snapshots per allocation would consume nine
panel surfaces for a triple-buffer chain, exceeding the 128 MiB pool's seven
full-panel capacity. Replace that draft with **two adapter-wide snapshot slots**,
leased once from the same pool and reused across all standard primaries. Each
slot records its allocation owner, globally increasing snapshot generation and
one release bit per retained page. Its ownership pins that allocation until the
last exact page release. Three full-panel primary GPU mirrors plus the two
snapshots consume five panels; CPU shadow backing remains VidMm-owned. A later
larger mode than the admitted fixed slot capacity refuses, without reallocating
or overwriting live slots. Validate triple-primary allocation and distinct
owner/old-generation releases in the existing workflow.

The initial native-dev-01 build only establishes compilation of the superseded
per-allocation draft. It is not the final component and must not be deployed.
