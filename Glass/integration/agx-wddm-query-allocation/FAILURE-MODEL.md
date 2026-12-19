# QUERY_ALLOCATION failure model (written before implementation)

Baseline: 39f5f497004bd7428b0e00d3ef69306021c83709, driver 0.19.21.0.
This candidate adds read-only escape op 4 for current G17 Mesa's 32-byte
allocation-info version 1. Op 3 remains reserved and rejected. Nothing here
allocates GPU storage, maps, submits, changes residency, or registers a UMD.

## Failure cases and intended boundaries

1. Unknown op, old op3 collision, bad header magic/version/reserved, truncated
   header or payload, wrong payload width: reject before handle lookup.
2. Wrong payload version/size, zero allocation, nonzero output-only fields:
   reject without returning metadata or resolving a handle.
3. Adapter-only request, wrong driver device/adapter, non-PASSIVE IRQL,
   context-bearing/hardware-access request, foreign calling process handle:
   reject; no fallback to a global allocation lookup.
4. Missing/short Dxgkrnl callback interface, missing acquire/release, adapter
   not ready: reject before lookup; never replace the callback with a cast.
5. Invalid, stale or other-process allocation handle: callback returns no
   referenced open; reject. Acquire/release happen on the calling DDI thread.
6. A real allocation exists but was not opened on this device: resolve the
   device-specific open (DeviceSpecific=1), validate open magic, adapter,
   device, exact runtime handle, underlying allocation and open counts under
   the existing memory lock. A global allocation alone is insufficient.
7. Shared allocation legitimately opened by a second device: accept its
   second open and report the same trusted geometry. The first device's
   handle must fail on the second device. VM-private cross-device opens
   remain refused by the existing OpenAllocation path.
8. Concurrent close/destruction: retain the Dxgkrnl reference until all
   metadata has been copied, and use the existing memory lock. Fail if the
   allocation is destroy-pending or counts/identity are invalid. Release
   every successful acquisition exactly once, outside the memory lock.
9. User claims forged geometry, cache/share flags, or high-bit handle data:
   never interpret it as a pointer; publish only Plan.flags, requested_size
   and allocation_size. No address or opaque kernel handle is returned.
10. Corrupt geometry (zero size, rounded size below request, non-64KiB size,
    unknown plan flags): fail closed. The reply is constructed separately
    and committed only after every check. Once a well-sized op4 payload is
    admitted, failures clear output-only fields. Malformed/truncated outer
    envelopes are rejected before accessing their payload and return no KMD
    metadata; existing caller-supplied bytes may remain unchanged.
11. ABI drift: compile-time offsets/width checks plus the real pinned WDK
    ARM64 driver build. Preserve outer escape ABI version and existing ops.

## Verification planned before implementation

An offline end-to-end replay will compile the production escape dispatcher,
shared validator and the actual OpenAllocation/query/CloseAllocation function
bodies with a small host model of the documented Dxgkrnl callbacks. It will
exercise create-plan -> open -> query -> shared second open -> cross-device
refusal -> close -> stale query, then inject the failures above. Callback
references and memory-lock balance must return to zero. Source extraction
must be exact and recorded in a hashed, repeatable artifact; the replay is
not Windows execution. ASan/UBSan cover the host replay. A real WDK build
checks the full miniport types, linkage, imports and kernel stack.

The local WDK 10.0.26100 header defines DXGKARGCB_GETHANDLEDATA.Flags.
DeviceSpecific and the acquire/release pair. Microsoft documents that the
device-specific lookup returns the data published by OpenAllocation, and
that handle callbacks from Escape run on the calling DDI thread:

- https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-dxgkcb_gethandledata
- https://learn.microsoft.com/en-us/windows-hardware/drivers/display/gpu-paravirtualization

Build-01 correction: the driver selects WDDM2.0, whose DXGKARG_ESCAPE has
no hKmdProcessHandle (that field starts at2.2). The initial replay shim was
too new; the real WDK build caught this before hardware. Use the actual2.0
layout. The callback resolves in the invoking process; explicit adapter,
device and RuntimeAllocation matching then binds the resolved open. Do not
invent a process pointer field or cast a process-local allocation handle.

## Bridge boundary and remaining physical gates

Current G17 Mesa has no runtime-device bridge installed. The older overlay
has per-device provider leases/revocation and pfnEscapeCb in its ABI but
does not replace fns.Escape. The pinned WDK callback's first argument is
the runtime adapter handle, while D3DDDICB_ESCAPE.hDevice carries the
runtime device. A future port must explicitly publish hRTAdapter alongside
hRTDevice (v3 currently publishes only the latter), version that provider
ABI, and call pfnEscapeCb(hRTAdapter, &escape) with escape.hDevice set to
hRTDevice under the same in-flight lifetime guard. The UMD already stores
the adapter in pD->pAdapter->hRTAdapter. Add a typed D3DDDICB_ESCAPE mirror
and real-WDK layout assertions: the old callback slot has only a void-pointer
argument. Adapter-only GET_PARAMS/GET_POOL may keep the original raw thunk.
Translate or refuse context tokens and never forward the bridge sentinel
to gdi32. This is a separate bridge port, not silently enabled by this KMD
addition. Passing hRTDevice as the callback's first argument is incorrect.

Physical tests must prove actual Dxgkrnl handle scope/reference lifetime,
create/open/import/query/close on both raw D3DKMT and runtime callback paths,
same-process and cross-process sharing, malicious/stale/foreign handles,
and the unchanged GPU/display campaign. This candidate does not qualify
first compute, DWM, scanout or smooth desktop behavior.

The current G17 aperture planner also rejects shareable/primary/donor/adopt
and direct-scanout allocations. Keep that guard: replay shared opens only
under the mature non-G17 allocation policy and explicitly prove G17 still
refuses creating a shared plan. Op4 is necessary but insufficient for G17
shared-resource import.
