# Canonical J813 CDD submission — pre-code failure model

Frozen provisioning tests execute the actual canonical pool/CPU helpers, but do
not execute the complete legacy CDD packet caller. Auditing that caller found
three concrete integration gaps; this change must fix them without changing
legacy G14 behavior or opening unified StartDevice.

1. The caller takes a display read reference before executing the CPU producer.
   On a canonical primary this correctly prevents the writer from beginning.
   The new path must write without a DCP lease, then acquire a lease for the flip.
   A real pre-existing DCP/GPU reader or writer still refuses the CPU operation.
2. The caller builds a G14 TTBAT source before the memory operation takes
   DeviceLock. G17 must resolve its exact VM/context/TTBAT while DeviceLock is
   held and keep that lock through the canonical copy. No guessed VM identity,
   G14 geometry, physical-page escape, or second source allocation is allowed.
3. Legacy blt flip queuing returns success on a missing reference or a full queue
   and stores an unowned raw allocation handle for later. New primary publication
   must refuse these conditions with no raw pending handle and report the exact
   queue failure in the packet's functional terminal. It must never claim a
   successful display operation from a CPU copy alone.
4. No other GPU writer may enter between CPU completion and flip-reference
   acquisition. The CPU operation takes the first display retirement reference
   under the same DeviceLock before releasing its exclusive producer boundary.
   The queue then acquires its own reference before that temporary reference is
   released. Queue failure releases only the temporary reference; a successful
   queued flip owns its actual allocation reference until real DCP retirement.
5. Color fill has no source. Copy requires a valid same-device VM and genuine
   retained page tables. Invalid/destroyed VM, partial source read, stale mapping,
   failed canonical record, DCP reader, and outstanding queue work all preserve
   the prior refusal/poison semantics. Primary CPU failure never becomes GPU
   completion. Read-only diagnostics must not probe unrelated G14 VM roots.

Validation extends the existing canonical producer workflow and compiles the
actual caller/dispatch portions where practical. OS callbacks and DCP firmware
are modeled and explicitly labeled. Source binding covers the complete caller,
and the full ARM64 build checks real DDI signatures. No new guest workload,
source registration, firmware change, or hardware activation is included.
