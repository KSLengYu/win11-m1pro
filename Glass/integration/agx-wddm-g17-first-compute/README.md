# J813 cold compute owner — 0.19.23.0 candidate

This change constructs the common USC/UMA/context owner from an actual compute command, then installs queue 12 and requires its complete acknowledgement and retirement. Graphics generation remains zero until a real graphics command arrives. First graphics construction appends the requested resources, preserves common allocator state and queue-12 completion evidence, and uses the current shared outer-ring head. Render-first placement and existing profile, shape, TIB, shared/primary and single-owner restrictions remain.

Compute-only teardown uses the existing idle/redirect/scrub/rebind ownership path. Its object inventory includes every common allocation. Once graphics is prepared it also includes every graphics allocation. Invalid, partial or capacity-limited inventories return zero and are refused. There is no new free/unmap transaction: a failed lazy extension after allocation is terminal and retains its storage. Successful handoff resets client-visible scratch and reconstructs allocator lists and firmware counters together, while preserving installed queues, context and physical ownership.

## Repeatable offline evidence

Run from the repository root, using the existing cached triangle bundle/RGBA and tools:

```sh
python3 integration/agx-wddm-g17-first-compute/run.py --output "$PWD/build/first-compute/cold-final"
python3 integration/agx-wddm-g17-compute-km/run.py --output "$PWD/build/first-compute/km-final"
python3 integration/agx-wddm-g17-ring/run.py --output "$PWD/build/first-compute/ring-final"
python3 integration/agx-wddm-g17-job/run.py --output "$PWD/build/first-compute/job-final"
python3 integration/agx-wddm-g17-compute/run.py --output "$PWD/build/first-compute/compute-final"
AURORA_ASAHI_WORKSPACE=/path/to/aurora-silicon/asahi-workspace \
BUILD_ROOT="$PWD/build/first-compute/native-final" zsh drivers/AppleAgxWddm/build-macos.sh
```

Each replay writes a result.json with commands, source/input hashes and outcomes. The cold suite saves command/stream bytes, output, complete user inventory and object digests, common/kernel objects, allocator slots/calls, raw and decoded journals, refusal records and generation ring. It injects all 28 cold allocations and 31 cold map transactions, all 18 lazy allocations and every lazy map transaction, plus independent install/completion failures, recovery/TDR/late completion, compute-only scrub/handoff, 64×64 and 256×256 first renders, and 700 renders interleaved with 467 computes. Six source mutations specifically target fabricated render readiness, USC/UMA resets, outer-head resets, ignored queue-12 retirement and truncated inventory. Existing job, compute-KM and ring mutants are retained; their source anchors follow the new state-aware implementation. The historical 0.19.20.0 ring-cap replay alone selects its original render-first opening route.

`cases.json` remains the original pre-code specification. The cold result's `coverage` and `cases` fields distinguish executed model coverage from the separate render-first regression (FC03), unavailable real shutdown/drain (FC22), and deferred render-target resize transactions (FC23–24). Failure sweeps cover map transactions rather than every internal page-table leaf. The miniport routing is mirrored in the host E2E, and the production miniport is compiled by the native ARM64 build. Model fill/copy effects are keyed by pipeline; they do not execute shader machine code.

`bind-baseline.py --baseline <run-58-boot117-gpu-compute> --output <receipt.json>` verifies the saved real render→copy→after oracle, natural exit and fence/journal evidence. It performs no live calls. That run did not capture successful CDM or USC/UMA bytes, so it does not supply a cold-start firmware oracle.

## Candidate and remaining hardware gate

The native build emits AppleAgxWddm.sys and symbols. Deployment must use the source **AppleAgxWddmJ813.inf**, version 0.19.23.0, rather than the generic generated INF. Class/System and NoUmd registration remain unchanged. Root owns signing, catalog generation, installation and all hardware actions.

Offline PASS proves the stated model's lifecycle and refusal behavior only. Firmware acceptance of common USC/UMA plus queue 12 before any graphics is an explicit unqualified hypothesis. A fresh held boot must prove cold compute output and real registration/counters/stamp/report, then compute→real render→compute for both first shapes, compute-only destruction/handoff, no loss/fault, and normal shutdown/drain. The existing full D3D11 probe is unchanged. Different subsequent render dimensions still refuse; shared resources/primary scanout, DWM registration and 60 Hz desktop behavior are not qualified by this candidate.
