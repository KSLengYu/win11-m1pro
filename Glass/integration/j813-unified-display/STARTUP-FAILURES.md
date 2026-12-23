# J813 unified startup and backend routing — pre-code failure model

This follows frozen primary provisioning `162e3e1` and keeps AURA8171 StartDevice
closed. Resource admission is not a published FULL adapter, firmware qualification,
or a physical VSync claim. The production work below prepares the actual G17
consumer of the single-owner resource snapshot; no INF, Mu default, or hardware
action is part of this change.

1. Re-querying the unified PDO in G17 startup sees sixteen resources and either
   refuses them or accidentally treats a DCP window as GPU memory. Retain the
   complete validated inventory on the adapter, then use exactly its nine GPU
   entries. The display setter receives the corresponding seven entries from
   that same transaction. Never silently fall back to a second _CRS query.
2. A failed embedded-display owner claim must not leave a valid GPU snapshot.
   Snapshot publication happens only after all resource and display-owner checks;
   repeated preflight, live/retained adapters, and changed inventories refuse.
3. FULL must not become G17R merely to reach G17 VM/paging/submit code. An explicit
   backend predicate requires a real retained G17 session and either G17R or the
   admitted J813 FULL owner. The display source/child/Present paths keep FULL
   semantics. Old G14 paths and the diagnostic G17R package retain their behavior.
4. J813 profile selection must require the admitted unified owner for FULL;
   selecting the diagnostic profile alone does not grant resources or activate
   firmware. A wrong profile, unadmitted FULL, or a null session cannot select
   G17 runtime branches.
5. Cached resources must still satisfy G17's exact MMIO/region layout. Extract the
   common resource finalizer, use it for both the historical reader and cached
   snapshot, and retain the full core boot admission. The cached path does not
   re-infer cache attributes or manufacture memory reservations.
6. Primary pool and firmware-visible state remain session-owned. Neither a
   startup failure nor an unsuccessful stop can free retained DMA/DCP memory.
   Ordinary G14 rollback must not be reached by a future G17 unified start.
7. A later start transaction needs separate proof of producer/primary compatibility,
   DCP takeover and release, all-queue stop, and truthful display cadence. This
   change must continue returning NOT_SUPPORTED after positive preflight and
   must not consume an arm, map MMIO, boot firmware, or advertise v6/FULL success.

Validation extends the existing Mu -> compiled AML -> actual KMD preflight ->
embedded owner workflow with cached G17 admission and backend/profile selection.
It binds source and artifacts, includes stale/duplicate/foreign-owner and malformed
GPU snapshots, and retains the existing sixteen resource cases. Windows resource
translation and firmware MMIO remain explicitly modeled/unexecuted. A full ARM64
KMD build checks the real shared-DDI call sites and unchanged adapter offset ABI.
