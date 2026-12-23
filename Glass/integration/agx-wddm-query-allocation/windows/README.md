# Windows ARM64 allocation-query qualification probe

This package tests raw D3DKMT metadata on the separately activated J813
0.19.22.0 KMD. It does not install/register anything, request elevation,
open an interactive UI, create GPU contexts, map/reside allocations or
submit GPU commands. Default executable and PowerShell modes print a plan.

The hardware owner must first complete current display/baseline GPU gates,
install a reviewed candidate package, reboot through the held boot owner,
and bind the activation receipt to its exact loaded driver. The installed
file hash checked here alone cannot prove which bytes are loaded. Obtain
the adapter LUID from that boot's verified AGXW discovery. The probe requires
it explicitly and checks the KMD identity before creating two devices and
one private allocation. Do not use a guessed adapter or a shared allocation.

From the staged package directory, read-only plans:

```powershell
.\op4-probe-arm64.exe --plan
.\invoke.ps1
```

Only after the owner's gates, execute with the actual boot's values:

```powershell
.\invoke.ps1 -Execute -Luid 'HHHHHHHH:LLLLLLLL' -RunId 'UNIQUE_ID' `
  -RunDir 'C:\ProgramData\Aurora\op4-UNIQUE_ID' `
  -ExpectedKmdSha256 'SHA256_FROM_REVIEWED_ACTIVATED_PACKAGE'
```

Placeholders above intentionally do not pass validation. RunDir must be
fresh. The probe gets30s; timeout starts bounded system taskkill /T /F and
bounded capture waits. A timeout is always failure, and cannot certify KMD
cleanup or recover a kernel hang. This runner never resets hardware or kills
the persistent boot-owner session. Preserve a failed run and inspect it
before any further allocation action.

Collect receipt.json, stdout.json and stderr.txt together with the exact
package-manifest.json. Run the independent host oracle with the invocation's
expected bindings (not values inferred from an untrusted result):

```sh
python3 oracle.py /collected/run/receipt.json \
  --package /trusted/package/package-manifest.json \
  --run-id UNIQUE_ID --luid HHHHHHHH:LLLLLLLL \
  --kmd-sha256 SHA256_FROM_REVIEWED_ACTIVATED_PACKAGE
```

PASS requires natural exit0, complete bounded capture, unchanged package,
matching run/LUID/driver-file hashes, all setup and cleanup calls succeeding,
and exactly six ordered cases with independently checked metadata/status:
owned, invalid zero, invalid all-ones, foreign device, owned again, stale.
Expected refusals are only STATUS_INVALID_PARAMETER or STATUS_INVALID_HANDLE;
an unfamiliar error stops qualification for inspection. No negative status
from a broken device is mistaken for a successful ownership refusal.

The offline build runs real-header ARM64 ABI conformance, builds a real
console ARM64 PE, and replays the same probe core through modeled D3DKMT
calls into exact production miniport functions under ASan/UBSan. It injects
API failures, malformed replies and forged capture/oracle artifacts.
No Windows taskkill/PowerShell or live Dxgkrnl execution is claimed by those
offline results. Run post-probe health and orderly drain on the real target.

This does not qualify shared import, cross-process sharing, the runtime
callback bridge, rendering, DWM or smooth desktop behavior. G17 shared-create
guards stay intact. The KMD source/sys candidate is preserved; this follow-up
contains only probe, package and verification files.
