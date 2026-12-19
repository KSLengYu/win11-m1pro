# J813 primary provisioning and CPU compatibility, before code

The producer/lease checkpoint is frozen at Aurora48621c5/Mesa90b34f5. This
follow-up must not enable FULL or alter the existing G17R allocation contract.
The old primary allocator requires AGBP; G17 has no such firmware resource.
Allocating retained session pages for every primary would leak on ordinary
swapchain churn, and allocating large contiguous memory during CreateAllocation
reintroduces the old measured allocator/DPC failure. Do neither.

Provision a bounded pool before adapter publication at PASSIVE_LEVEL, using
real Windows-owned noncached contiguous chunks and their actual physical
addresses. Each native16KiB page remains inside its allocation; no PFN is
invented from a handle or an ACPI MMIO range. Use32 chunks of4MiB plus alignment
padding:8192 native pages/128MiB, enough for six1040-page native panel surfaces.
The pool is distinct from AGBP and from unqualified fragmented shared data.
Never set BackingPoolReady or manufacture an AGBP header. A successfully
published G17 session retains the pool until reboot; individual primary leases
are reusable only after existing allocation/open/GPU/DCP ownership has drained.
Partial pool construction is unpublished and frees every raw chunk exactly once.

Standard CreateAllocation uses the existing real allocation-owned fallback
records, MDLs, generation ledger, source PFN binding, paging and open references.
Only the new negotiated mode may admit the exact GPU-only, noncached,
shareable PRIMARY+DIRECT_SCANOUT class. Donor/adopt, CPU-visible, cached,
VM-private or ambiguous shapes remain refused. Legacy paths stay unchanged.
The new pool must never increment ordinary G17 ShadowLive or weaken that guard:
its canonical primary pages are owned storage, not unqualified shadow copies.

CPU compatibility writes must use the same DeviceLock serialization as GPU
admission and display acquisition. Before the first byte, refuse any destination
with a GPU read/write reference, DCP reference, stale/incomplete backing or
read-only source binding. Invalidate old completed-content history before a
write; restore it only after a successful complete CDD operation plus memory
publication. Failure after partial writes remains unpresentable until a later
complete producer succeeds. Do not refresh or copy over a scanned-out front
buffer. Read sources may coexist with DCP but not an outstanding GPU writer.
Direct primary canonical backing must not be overwritten from stale VidMm
source pages by the legacy map/refresh compatibility paths.

Failure cases / actual-body workflow:
1. Wrong profile/mode/IRQL, existing pool or published adapter refuses before
   any allocation. Each chunk-allocation/physical-bound failure unwinds all
   previously allocated chunks, with no ready pointer or leaked lease.
2. Pool exhaustion, fragmented bitmap, zero/oversized request or duplicate
   release cannot partially publish a lease. No per-primary Mm allocation.
3. Six actual panel-sized leases have distinct backing; release and recreate
   reuses only the freed slots, with zeroed content and fresh allocation ledger.
4. Standard create uses actual Plan and fallback provisioning; cached/visible,
   donor/adopt and old-G17 requests keep their refusals. Pool unavailable means
   CreateAllocation fails, not a fallback to private session pages.
5. Every page MDL/physical/cache identity agrees with the selected pool page.
   Shared opens retain the same canonical allocation backing after creator exit.
6. GPU/DCP references keep allocation destruction deferred; pool bits cannot
   return while a read, queued write, display lease or quarantine remains.
7. CDD fill/copy source and destination checks dominate every write path.
   Front buffer, pending GPU read/write, incomplete/read-only mapping refuses;
   valid idle back-buffer CPU writes become presentable only on full success.
8. Partial CPU failure clears content readiness; a later unrelated success
   cannot repair it. Legacy refresh/map cannot overwrite canonical GPU content.
9. BuildPagingBuffer remap/free/sync uses existing generation/ownership rules;
   new pool does not make incomplete or ordinary fragmented sharing coherent.
10. FULL/start/cadence remain closed until the complete single-owner start and
    stop transaction, UMD primary producer path and truthful cadence work.
11. Actual UPDATE_PAGE_TABLE old-binding validation currently checks submission
    refs but can reach lookup removal/rebind with DCP refs. New-mode mutating
    leaf transactions must refuse while either allocation or record is retained
    by display; unchanged replay may pass only when it preserves bytes, mapping
    and generation. Validate the complete transaction before any commit.

12. Ordinary paging TRANSFER uses VidMm PFNs while canonical primary sync skips
    importing them; it must refuse new-primary transfer before any map until a
    real canonical transfer path exists. Virtual transfer/fill require native-local
    and cannot reach the admitted aperture-primary shape.

CPU path refinement before implementation: support color-fill and the existing
authenticated GPUVA copy source into canonical backing, with the current
geometry and bounded row-work checks. Do not use the old alias/nonzero overwrite
heuristic or write VidMm source aliases. Require genuine all-queue retirement
before CPU access, retain DeviceLock for the entire operation and reject an
unknown/non-GPUVA copy source. New CPU completion history is distinct from GPU
completion history; a partial CPU failure invalidates both. Standard software
CPU-visible primary shapes remain outside this initial GPU-only contract.

Extend the existing source-body producer/lease workflow and native ARM64 build.
OS allocation/PFN/mapping effects are explicitly modeled; actual primary/DDI
hardware operation remains unqualified. Preserve the previous source archives,
artifacts and all frozen/live candidates.

13. A CPU producer begins only after the complete canonical backing validates,
    all GPU queues have genuine retirement proof and GPU/DCP/read mappings are
    absent. It holds DeviceLock and an explicit active flag through all row
    writes and post-write bookkeeping. GPU acquisition/display refuse that flag.
    Completed CPU content is tracked separately from GPU completion. A partial
    CPU operation failure poisons that allocation for later producers/display;
    another partial operation cannot turn an uncertain image into success.
14. Support only non-resident-offset CDD color-fill and authenticated GPUVA copy
    into canonical noncached backing. Use actual bounded copy reader, never
    alias/nonzero heuristics. Source-address overflow, invalid row spans and
    source failure reject/poison. Preserve existing rectangle/format validation
    and source mapping budget; full fill requires no alias maps. Other source or
    primary shape remains refused. CPU-visible software primary is still absent.
