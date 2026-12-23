# G17 shared direct aperture replay

Run `python3 integration/agx-wddm-g17-shared-aperture/run.py --workspace /path/to/aurora-silicon/asahi-workspace --output build/shared-aperture/replay-01`.

Compiles the complete production miniport at ARM64 /O2 using installed WDK/SDK. Reuses the existing paging replay's identity-mapped kernel and firmware-session model verbatim. All allocation/open/query/close/destroy and page-table updates execute real production DDIs. Handle-data callbacks model Dxgkrnl ownership; source bytes and UAT tables are real host-model RAM. There is no Windows NT handle manager, physical GPU work, cache-coherence, firmware fence or eviction qualification in this replay. Physical producer/consumer acceptance is separate. `result.json` binds every driver/harness/header input and executable/journal artifact.

## Physical candidate and actual client

Version0.19.24.0 changes only G17 shared non-primary allocation policy and the exact pure-refusal paging whitelist. It preserves System-class/NoUmd, primary/scanout/adoption restrictions, VM-private isolation, shared ring/owner and ShadowLive guards. Shared pages must remain directly representable16KiB groups of actual VidMm PFNs; fragmented shared backing is unsupported and quarantines the affected client process. Ordinary fragmented sharing still needs accurate GPU write ownership and all-queue shadow coherence. This is not DWM/full sharing qualification.

`gpu/vktests/vkshared.c` loads only the exact frozen FREE ICD SHA0d280580a3a15cdcf83a9a15911776753b4d833d41a8bc2db123148ddc582d1b through its direct interface; no loader/ICD registration. It requires the standard exact LUID and opaque NT external-memory capability. Producer and consumer use separate sequential VkInstances and VkDevices; each revalidates the same standard LUID/deviceUUID/driverUUID. Each executes one genuine Vulkan buffer copy, external queue ownership barrier and fence. The owning NT handle retains the producer's resource across complete producer device and instance destruction; the consumer imports the same allocation and never maps that shared allocation on CPU. V2 verifies source and shared poison before the producer copy, then never reads or dumps shared producer bytes after release. It verifies the private source remains unchanged, and the single262144-byte consumer dump must match all65536 source words after acquire. Exact two GPU copies/submissions/fences remain; no artificial extra GPU work is added. No render warmup, captured CDM or invented physical pages. Same-process NT ownership is the first physical scope; cross-process Windows security and read-only physical rejection remain unqualified. Model tests check cross-process miniport handle resolution separately.

Example (root owns actual deployment/runner, never execute in host analysis):

```
vkshared-arm64.exe --icd C:\isolated\bin\vulkan_asahi.dll --icd-sha256 0d280580a3a15cdcf83a9a15911776753b4d833d41a8bc2db123148ddc582d1b --adapter-luid HHHHHHHH:LLLLLLLL --output-dir C:\fresh-new-client-output
```

The output directory must not already exist. A controller must impose a bounded child timeout with retained ownership and capture all output; no retry or extra work in that activation. `client/oracle.py` exposes `check_capture(artifact_dir, expected_luid)`. Its passing result is only the client byte/control verdict. The hardware runner must independently bind driver/ICD/client/tool identities, fresh .24 activation, natural child/wtrun0, complete capture, contiguous journal without wrap/loss/new failures, exact compute submissions/fence changes, retired all-queue handoff and zero inflight, no dropped bindings/ShadowLive/faults, settle/collect and retained graceful shutdown. No success may be inferred from host models or handle-open alone.

Reproducible offline commands (fresh output paths):

```
python3 integration/agx-wddm-g17-shared-aperture/run.py --workspace /path/to/aurora-silicon/asahi-workspace --output build/shared-aperture/replay-final
python3 integration/agx-wddm-g17-shared-aperture/mutants.py --workspace /path/to/aurora-silicon/asahi-workspace --out build/shared-aperture/mutants-final
python3 integration/agx-wddm-g17-shared-aperture/client/run.py --out build/shared-aperture/client-model-final
python3 integration/agx-wddm-g17-shared-aperture/client/run-oracle.py --model build/shared-aperture/client-model-final --out build/shared-aperture/client-oracle-final
python3 integration/agx-wddm-g17-shared-aperture/native.py --out build/shared-aperture/native-final
python3 integration/agx-wddm-g17-shared-aperture/client/build.py --out build/shared-aperture/client-native-final
```

Native commands require a clean local commit and existing cached WDK/SDK/LLVM and Vulkan headers; there is no fetch/download step. Driver build emits the generic legacy INF too; candidate deployment must use **AppleAgxWddmJ813.inf**, the source-bound0.19.24 INF, only. Root handles signing/catalog/deployment. The unsigned SYS and native client are offline build candidates until actual Windows/firmware bytes and lifecycle pass.

V1 remains immutable historical evidence; its producer post-release read is not a defined numerical oracle. V2 follows the [Khronos ownership-transfer contract](https://docs.vulkan.org/spec/latest/chapters/synchronization.html#synchronization-queue-transfers). The actual-body model ASan-poisons the released shared mapping until consumer acquire; a targeted forbidden-read mutation must fail. The KMD production tree/version and exact v1 unsigned SYS/INF are reused with their original build receipt, not relabeled as a new build. New client/native/oracle/source receipts bind the followup commit.
