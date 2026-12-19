# G17 retained target lifecycle candidate

This source candidate permits a retained graphics owner to change render width, height and admitted utile geometry after genuine retirement of every installed queue. It is based on reviewed shared-aperture V2 commit 9d96606129fb2970e525d8966b0d5e5df19ba938 and has a distinct 0.19.25.0 J813 INF. Existing .23/.24 components are unchanged. It does not enable DWM, shared-primary allocations, scanout or remove the UMD opt-in.

The existing translator still defines command/profile/TIB/layer limits. Target/TPC storage rounds up to a power of two, at most the existing 256-page (4 MiB) mapping limit per object. Shrinking reuses capacity. Old storage stays mapped/owned, participates in every census, scrub and rebind, and grows at most eight times per category. Total current+old tilemap/TPC capacity is less than 16 MiB; fixed target objects are another 80 KiB. No backing release or new TLB-unmap contract is invented. Larger supported dimensions depend on the actual target-layout calculation; 16384 is the translator ceiling, not a promise that every utile combination fits.

Only after retirement and preflight does a changed shape clear the target/TPC/deflake/status/auxiliary state, rebuild deflake and heap metadata, and regenerate submission descriptors. USC/UMA/PB allocation state, installed queues, actual stamps and monotonically retired generations stay intact. KMD refreshes its complete census whenever growth adds mappings; unchanged geometry does not add a second KMD mapping scan. Partial growth is terminal and retained, never rollback/free or successful cleanup. See the pre-code failure model and its teardown audit.

## Repeatable validation

From this checkout, use the existing cached Python environment:

```sh
PYTHONDONTWRITEBYTECODE=1 /path/to/aurora-silicon/aura/.venv/bin/python3 integration/agx-wddm-g17-target-lifecycle/run.py --output build/target-lifecycle/replay-new --mutants
PYTHONDONTWRITEBYTECODE=1 /path/to/aurora-silicon/aura/.venv/bin/python3 integration/agx-wddm-g17-first-compute/run.py --output build/target-lifecycle/cold-new --no-mutants
PYTHONDONTWRITEBYTECODE=1 /path/to/aurora-silicon/aura/.venv/bin/python3 integration/agx-wddm-g17-shared-aperture/native.py --out build/target-lifecycle/native-new
```

Output paths must be new. Native build requires a clean local commit. The first replay compiles actual boot/job/mapper cores and extracts the complete actual AgxwG17rPublish function. Its OS types, logging and KMD object-check boundary are modeled; the publication body, target preparation, mapping and retirement are production code. Existing firmware scheduling and VDM/compute effects are modeled and never prove shader execution or large-surface raster correctness. The fixtures use explicit geometry/layout arithmetic and captured 256×256 command streams. They exercise lifecycle at 64×64 and 2048×1536, not hardware rendering conformance at those sizes.

Four targeted mutations must fail: omitted all-queue retirement, omitted retained census, omitted deflake reconstruction and omitted KMD preparation. The actual KMD failure case demonstrates stale cached census remains terminal, with old and partial new backing still job-owned and handoff/scrub/rebind refused. No test bypass is compiled into the KMD. Existing cold-owner E2E and the repository host gate are separate regressions; no new isolated unit suite was added.

## Root-owned hardware campaign proposal

Do not install this package before source review, signing, exact Windows trust and a retained fresh policy-1 boot. Preserve the current production stack and prior results. Use a source-bound client that renders real 64×64, 256×256, 2048×1536, then 256×256 and 64×64 targets in one logical device, with exact capture semantics and fence/idle boundaries after each; repeat large/small to prove bounded capacity reuse. Include a real compute copy between graphics sizes. Then destroy the producer device, create a second owner, render a different size and verify complete scrub/rebind without prior output contamination. Do not simply edit a command buffer's dimensions or reuse the 256-pixel reference as a large-surface image oracle.

Record each actual image's complete bytes and source-derived numerical oracle, natural client termination, ordered fence/generation changes, contiguous typed journal, no new faults/resets/lost mappings, and no inflight work before teardown. Keep retained boot ownership and graceful shutdown. A separate fresh activation should exercise refusal of an oversized target followed by a supported target only if the client can report the refusal without ambiguous retry. Hardware fault injection or partial-allocation recovery is not proposed. Actual firmware acceptance, WC clearing cost under the device lock and display/DWM integration remain unqualified.
