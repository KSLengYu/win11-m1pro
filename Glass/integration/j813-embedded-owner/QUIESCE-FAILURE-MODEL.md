# J813 exact POST quiesce

Written before implementation after the pre-platform release freeze 9437bc8.
OwnerStop is not retirement. Generic legacy DCP quiesce cannot prove J813 D590.
An external lease may leave the DOD owner on back buffer1; the final replacement
must explicitly use its permanently mapped POST buffer0, not merely the current
surface copied at external acquisition.

Required sequence: close owner-side mutation admission; settle preceding DOD
work; retain the existing external callback/service owner; issue exactly one
NULL-handle restore with the owned POST target; require its exact increasing
swap ID and generation; drain the completion; let the GPU owner query retirement
and unmap each external token. BeginScanoutQuiesce reports the exact POST barrier
before token unmap, because the KMD only reaches its unmap loop after that
success. A separate final stop-ready check requires every token and external
hook gone before normal Stop closes the service thread. No timing or
VSync claim. The original retained Run/DART backing is not freed by this work.

Failures: pending prior present, delayed/wrong/missing D590, D593, A408 rejection
or uncertain transport, crashed/dirty/faulted session, nonzero outstanding token,
map/unmap invalidation failure, callback reentry, repeated stop, attempted new
map/present or DOD/power/brightness during closure, and a back-buffer-current
owner must never become false success or permit early backing release. Retain
the restore transaction across retries, never invent a new restore after an
uncertain first submission. A stopped owner without a prior quiesced proof is
not recoverable proof. New callback registration is refused after closure;
unregistration and existing callback delivery remain allowed.

The existing session/DART/A406/A408/D590 E2E supplies full-panel data and the
actual firmware protocol model. Add a narrow actual-source quiesce workflow to
that fixture before production code, and keep explicit modeled GPU lease/OS
boundaries. Preserve unknown/fault state artifacts. Native compile validates
the complete embedded KMD; no hardware or new broad test framework.
