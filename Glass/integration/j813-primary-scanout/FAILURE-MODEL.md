# J813 v3 scanout backend — pre-code failure model

This candidate adds a J813 implementation of the existing Map/Present/Retire
interface. It does not merge AURA8180 and AURA8170, advertise a primary-capable
GPU, change firmware/registration, or provide a physical VSync source. Those
are still separate production integration requirements. D590 is an exact
swap retirement event, never a periodic VSync or a measured frame timestamp.

## Authority and prerequisites

The sole existing J813 owner must have attached a valid full-panel framebuffer
and completed its pending DOD flip. External ownership excludes DOD writes,
brightness/power swaps and another backend owner. The saved framebuffer is
restored by an actual replacement swap before external ownership is released.
There is no second RTKit/DART owner and no whole-stream SID0 invalidate.

The kernel caller supplies an immutable snapshot of physical byte addresses
(one address per 16 KiB page, not Windows 4 KiB PFNs), a stable allocation
reference, matching noncached/coherent alias policy and full-panel linear
BGRA8 geometry. Its GPU scheduling owner must complete all GPU writers and
transfer the allocation lease before Present. It may not resume GPU writes
while the display owns the surface. QuerySurfaceRetired proves only display
retirement. Before Unmap/free the caller must independently release all GPU
uses, retain all pages through a successful Unmap, and retain any nonnull
cleanup handle returned with failure. The unchanged v3 ABI cannot authenticate
these caller obligations from a PFN array; this candidate does not claim that
future KMD primary resource routing already meets them.

## Failure cases (written before implementation)

1. Invalid/overflowing dimensions, format, stride, page count, physical page,
   absent owner, stopped/crashed DCP or unproven initial completion: refuse
   before DART mutation. Snapshot caller addresses before mapping.
2. Scatter input must map the exact supplied pages. Each allocation occupies
   one free L2 window; another allocation, POST mapping or live slot cannot be
   overwritten. Exhaustion refuses without stealing mappings.
3. A map or invalidate failure can leave translations owned. Return a cleanup
   handle and retain pages/range; never discard an uncertain rollback result.
   A DART timeout/fault is terminal for this session, not permission to free.
4. Old, forged or stale handles cannot select a reused slot. Bounded generation
   tokens never wrap into a valid old handle.
5. Reserve the exact old/new transaction and publish swap ID before A408,
   including D590 reentry inside its RPC. A408 success alone retires nothing.
6. One outstanding present. Wrong/stale/duplicate D590 must not retire the
   current surface or skip ownership. A current surface is not retired by its
   own completion: only its exact successful replacement releases it.
7. Transport timeout, malformed response, D593 abort, crash, stop or unknown
   transaction retain both possible scanouts. No invented quiesce/unmap.
   A valid late matching D590 may resolve the exact outstanding transaction.
8. Unmap refuses any surface still current/pending/uncertain. Clearing a
   live-slot invalidation guard is permitted only for that allocation's exact
   retired replacement, never for the saved DOD buffers.
9. Restoration uses the saved full-panel framebuffer and an exact D590. Only
   after that and all external maps are successfully removed may DOD resume.
10. Firmware callbacks run under owner serialization; client callbacks run
    outside it. Registration replacement/unregister drains admitted callbacks
    synchronously. No callback after successful unregister; callback reentry
    into interface methods is forbidden by the existing v3 contract.
11. Stop/power transition cannot silently turn retention into retirement.
    Surface/Run storage survives unresolved ownership; no callbacks after stop.
12. Callback queue loss or inability to record a transaction closes admission
    and preserves ownership, never reports a fabricated success.

## Verification

Extend the existing J813 simulated-DCP end-to-end replay: actual session,
DART handoff tables, A406/A408 packing and D590 callback dispatch are used.
Exercise scatter mapping, replacement/restoration, exact retirement, reentrant
completion, delayed/wrong completion, map invalidation failure, stale handles,
exhaustion and exclusion of DOD/power operations. Save JSONL firmware/host
transcripts and source/build hashes. Firmware timing and GPU lease completion
in this replay are explicit models; physical scanout/GPU coherency remain
hardware gates. Build the complete Windows ARM64 AppleDisplay candidate with
cached tools, preserve the old 0.8.6 artifact, and bind selected source/artifact
bytes. Do not delete tests that cover failures this replay does not catch.

## Actual panel capacity

Boot136 run184/display-collect response SHA256
`d4516d4dedc96c17459d67b579faa341403fbc1631fbf9c6be902204ea139738`
contains StartTelemetry width2560, height1664, pitch10240. Each allocation is
17,039,360 bytes/1040 pages and occupies one separate32MiB L2 window; two
surfaces need two windows. The256MiB arena has eight windows. Existing DOD
front/back reserve two, leaving at most six external surfaces. The E2E uses
this actual geometry, not a small proxy. Slot exhaustion is tested separately.

## Integration limits

The interface caller must quiesce competing DOD consumers before Map. The
normal flip path is serialized and refused by the existing owner while
external ownership is active; early rejection is also added to DOD and
bugcheck entry points. That does not establish a Windows single-adapter
primary ownership transition: current registration still exposes separate
AURA8180/AURA8170 nodes. Stop retains unresolved external pages rather than
claiming shutdown completion. The original v3 poll-only use remains available;
callback registration is not a prerequisite for Map/Present.

13. Firmware ID reuse/decrease/wrap could alias a delayed completion from an
    older transaction. Before A408, require a strictly increasing nonzero ID
    relative to the last terminal/adopted ID. A reused/decreasing ID closes
    presentation for the session, sends no A408 and retains current scanout.
    This conservative bound avoids assuming that a recycled ID proves which
    old/new pair a later D590 describes; firmware behavior is a hardware gate.
