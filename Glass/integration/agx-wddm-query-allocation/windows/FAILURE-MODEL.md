# Real Windows metadata probe failure model (before implementation)

The frozen driver candidate is efe923f (production C/build commit b1eeb6f),
0.19.22.0. This follow-up adds only probe/invocation/verification sources.
No existing KMD, Mesa, bridge, driver package or live script is changed.

1. Wrong adapter or ambiguous enumeration: require an explicit 64-bit LUID,
   open it with D3DKMTOpenAdapterFromLuid, then require the actual 48-byte
   AGXW identity (magic/version/size/contract, T8142, G17G, params size616).
   Never choose adapter0, a display description, or a guessed handle.
2. Incompatible API layout: reuse the existing D3DKMT mirror but compile
   every used struct/field against the installed real WDK/SDK headers. Probe
   runtime functions come only from system gdi32, not a neighboring DLL.
3. Wrong allocation ABI: use current agxw_alloc_private version1/size32,
   requested bytes65537, WRITEBACK|VM_PRIVATE, alignment16KiB; expect KMD
   requested65537/allocated131072, exact flags and echoed local handle.
   Ordinary private allocation only; no shared resource or OpenResource.
4. The device must be real and owned: create two devices on the verified
   adapter. D3DKMTCreateAllocation2 creates one BO on A (the kernel's creator
   OpenAllocation path establishes device-specific ownership). Query on A
   succeeds; zero/all-ones handles and A's allocation on B must fail. Query
   A again after refusals to detect corruption. Destroy the allocation then
   immediately query its stale handle before any new allocation can reuse it.
5. Unexpected success, wrong geometry, false successful header, output data
   on rejection, malformed reply, or nonzero/pending success status: fail.
   Expected refusals require STATUS_INVALID_PARAMETER or STATUS_INVALID_HANDLE
   and zero output-only fields (not arbitrary device-removed/OOM errors);
   Dxgkrnl may reject before miniport entry, so a negative header status is
   restricted to -22 (KMD rejection) or0 (Dxgkrnl pre-DDI rejection). No
   unrelated negative header or positive STATUS_PENDING counts as completion.
6. Partial setup/query/cleanup failure: destroy every successfully owned
   allocation/device/adapter in reverse order, record every result, and fail
   if cleanup fails. Nonzero output handles from failed creates are ownership
   uncertainty, never fabricated successes. Do not destroy guessed objects.
7. Process hang/crash/missing output: runner waits30s, then invokes system
   taskkill /T /F with bounded waits. Stdout/stderr captures are asynchronous
   and individually bounded; never read an unfinished Task.Result. Timeout,
   incomplete capture, failed kill or missing natural exit is always FAIL,
   never equivalent to successful KMD cleanup. No reset or boot-owner kill.
8. Stale result/reused output/changed executable: fresh exclusive run folder,
   unique run ID, pinned EXE SHA256 before/after, one JSON result, exact case
   inventory and independent host oracle. Default probe and runner modes
   only print a plan; execution must be explicit. Runner verifies the expected
   installed driver file hash, but that alone cannot prove loaded bytes.
9. PowerShell/Windows APIs unavailable on macOS: build the real ARM64 PE and
   execute the same probe core through a modeled KMT-to-production-miniport
   boundary under sanitizers; inject real API failures and wrong replies.
   A separate oracle must reject timeout/crash/truncated/forged receipts.
   Do not claim these replays executed Windows process control or Dxgkrnl.

## Boundaries and future physical prerequisites

No GPU command queue, context, residency, CPU mapping, GPU VA, shader,
submission, registration, elevation, UI or network call belongs in this
probe. Creating a device/allocation still exercises a live KMD and can expose
a kernel bug; bounded user-process termination cannot unhang a kernel.

Root alone must first qualify the current display/baseline GPU gates, install
the separately reviewed candidate package, cleanly reboot/activate it and
bind that boot receipt to the loaded0.19.22 binary. Capture the selected LUID
and hash from that boot. Run once through the existing noninteractive agent,
collect the exact package/run receipts, then verify health and orderly drain.
No shared import, cross-process sharing, runtime callback Escape, rendering,
DWM or smooth desktop qualification follows from a metadata PASS. G17's
shared-create refusal remains unchanged and must not be worked around here.
