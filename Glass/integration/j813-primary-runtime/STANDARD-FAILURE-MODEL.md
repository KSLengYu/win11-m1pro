# Standard CPU-visible primary reopen — before implementation

Base UMD ce611b1 and Mesa f98855c already preserve the exact GPU-only primary
handle/layout and authoritative NO_CPU_MAP prohibition. The KMD standard-primary
contract being integrated separately is PRIMARY|SHAREABLE plus optional
PITCH_ALIGN128, a packed BGRA/BGRX descriptor, 64 KiB alignment and an allocation
size of align64KiB(agxw_alloc_pitch(width, flags) * height). CPU pages are WC.
The separate NC GPU mirror and immutable adapter-wide display snapshots are
KMD internals; the UMD must neither invent an allocation nor rewrite public flags.

Failure boundaries:

1. OpenResource still rejects a valid standard primary, or treats it as optimal
   tiled storage because its private DIRECT_SCANOUT flag is absent.
2. Broadening admission accepts NO_CPU_MAP without DIRECT_SCANOUT, WRITEBACK,
   donor/adopt/VM-private roles, unknown bits, missing SHAREABLE, or wrong alignment.
   The exact existing GPU-only role must remain unchanged.
3. Optional aligned pitch is dropped; width/stride/height multiplication or the
   64 KiB allocation rounding overflows. Wrong format, geometry, size, image
   offset, measured pitch or image requirement must fail before publication.
4. CPU-visible is mistaken for a D3D staging image or a new resource. The nested
   texture remains a DEFAULT GPU resource; only the authoritative KMD metadata
   permits the underlying allocation to use the existing Lock2 path.
5. Local import failure falls back to an NT handle or hidden allocation, or a
   returned texture leaks on failure. The runtime's hAllocation/hKMResource must
   remain unchanged and borrowed throughout import, use and destruction.
6. Standard import wrongly inherits NO_CPU_MAP, or admitting it weakens the
   GPU-only map prohibition. Missing/stale pool identity still cannot authorize
   Lock2. A valid standard map must target the same runtime allocation.
7. Read/write coherence is falsely attributed to this UMD change. KMD owns
   copy-in/out after real queue retirement and its standard-primary lease
   contract; arbitrary unsynchronized CPU writes remain unsupported. This
   component alone cannot qualify real GPU/CPU coherence or DWM.

Extend the existing actual-source AllocateCb/OpenResource/Mesa import/map/free/
DestroyResource lifecycle with CPU-visible standard and aligned-pitch cases,
invalid standard roles/layout, and preserved GPU-only/non-primary controls.
Run the new lifecycle against unchanged ce611b1 before implementing admission.
An exact predecessor classifier omission must fail it. Windows callbacks, COM,
backend layout and memory effects remain modeled and explicitly labeled. Build
the actual ARM64 UMD; retain the already-built Mesa component if no Mesa source
change is necessary. Final hardware integration must test real console-user
swapchains, exact allocation identity, measured layout, GPU content and cleanup.
