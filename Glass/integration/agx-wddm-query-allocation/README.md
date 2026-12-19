# Allocation metadata candidate

This is a KMD metadata prerequisite for the full GPU/DWM path. It adds
QUERY_ALLOCATION op4 without changing GPU submission, G17 shared-allocation
policy, display ownership or the currently frozen runtime artifacts.

Run from the repository root, supplying a fresh output path:

```sh
python3 integration/agx-wddm-query-allocation/run.py --output /absolute/fresh/replay
AURORA_ASAHI_WORKSPACE=/path/to/aurora-silicon/asahi-workspace \
  OUT_DIR=/absolute/fresh/driver-build zsh drivers/AppleAgxWddm/build-macos.sh
```

`result.json` pins production sources, exact extracted function bodies,
compiler commands, binaries and logs. The lifecycle replay executes the
production dispatcher, wire validator, allocation planner and exact
OpenAllocation/query/CloseAllocation bodies against modeled Dxgkrnl
callbacks under ASan/UBSan. Six deliberately broken variants must be caught.
It verifies reference/lock balance and malicious/foreign/stale inputs. It
does not execute Windows or prove kernel scheduling/lifetime semantics.
The separate full WDK build validates the actual WDDM2.0 API, linkage and
kernel stack; the first build caught an accidental2.2-only field in the
initial model and that failed receipt is preserved.

No bridge is enabled in this candidate. Current G17 Mesa must first receive
the existing runtime bridge port. Its device-scoped Escape thunk must hold
the provider lease, reject revoked/mismatched providers, use
`pfnEscapeCb(hRTAdapter, &escape)` with `escape.hDevice = hRTDevice` for
device queries, and retain the raw adapter-scoped thunk for property queries.
The existing provider v3 does not publish hRTAdapter; the port must add an
explicit adapter identity handoff and version that ABI. Add the typed
D3DDDICB_ESCAPE payload and verify its layout against the pinned WDK.
Context tokens must be translated or refused; sentinel devices must never
reach gdi32. Actual
Windows create/open/query/import/close (raw and callback paths), sharing,
full GPU workload and display tests remain necessary before qualification.
