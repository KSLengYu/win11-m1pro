# J813 runtime bridge candidate

This is an offline source/build candidate for the single T8142/G17G/M5 adapter.
It does not register a UMD, change the kernel/INF, access hardware, or qualify
DWM, cold compute, resize, shared/primary allocation, presentation or smoothness.

The current Mesa port uses ABI4 with exact Win64 size64, distinct runtime adapter
and device identities, generation plus callback leases, owned publisher module
references, callback-backed device operations and typed device op4 Escape.
Adapter-only raw operations remain raw. The runtime adapter is independently
queried and matched to a complete, uniquely qualifying raw-adapter enumeration;
unknown/ambiguous hardware render adapters refuse. Each distinct handle from a successful bounded enumeration is
closed once; failed-call outputs are not assumed owned. Raw resource open/export fallback cannot consume a bridge sentinel;
real runtime-owned imports use the already opened allocation and trusted query.

Shared process-root main/USC/replay allocation retains current G17 firmware
holes, fixed USC reservation, low-allocation direction and unbind-before-reuse.
Fixed content is initialized before alias publication. Alias handover callbacks
run outside the arena lock while explicit transaction participants stay alive.
Uncertain retirement quarantines later submissions and admissions. Reentrant
claimant teardown deliberately preserves its object/stack until process exit;
it cannot be mistaken for successful cleanup. See the preimplementation and
reviewed failure model in gpu/honeykrisp-port/bridge/FAILURE-MODES-g17-runtime-port.md.

## Reproduce offline validation

Use the installed compiler and cached source inputs only. From this Aurora root:

```sh
python3 integration/agx-runtime-bridge/run.py --mesa MESA_TREE --output NEW_TRANSPORT_DIR
python3 integration/agx-runtime-bridge/run-publisher.py --mesa MESA_TREE --output NEW_PUBLISHER_DIR
python3 integration/agx-runtime-bridge/run-adapter.py --mesa MESA_TREE --output NEW_ADAPTER_DIR
python3 integration/agx-runtime-bridge/run-alias.py --mesa MESA_TREE --output NEW_ALIAS_DIR
WINDDK=STAGED_WDK MESALIB=MESA_TREE/src/asahi/lib TOOLCHAINS=LOCAL_TOOLS zsh gpu/honeykrisp-port/bridge/run-conformance.sh
```

Each replay writes source hashes, exact commands, logs, binary/generated-source
hashes and a result receipt. Transport runs the production bridge, actual KMD
OpenAllocation/QueryAllocationInfo/CloseAllocation/Escape bodies and the real
Mesa import-size code. Publisher runs complete production publisher/resource
code and the real consumer lease functions using modeled Win32 primitives.
Adapter and alias replays use the exact production functions with modeled raw
DDIs/Win32 synchronization. Alias preservation cases intentionally terminate
only benign host child processes after observing the preservation marker and
continued liveness. No receipt implies physical GPU execution.

Existing isolated bridge/core/VA tests remain: their context-token, resource
bookkeeping and allocator boundary matrices cover failures these integration
flows do not exhaust. No low-signal duplicate test was identified in this scope.

## Cached builds

`gpu/dxvk-port/build-d3d11-windows.sh arm64 umd` uses the cached DXVK pin and all
local patches to build dxvk_d3d11.dll plus dxvk_dxgi.dll. Scratch must own its Git
root: otherwise git apply inside an enclosing worktree silently skipped all
hunks. Every patch now passes a reverse postimage check. The failed first UMD
preparation log is retained; it produced no renamed DLL. The earlier stock
app-local build applied no UMD patches and is unaffected. Local glslang/tool
provenance helpers are carried from the already reviewed app-local build work.

`umd/build-macos.sh` consumes that renamed pair and the cached WDK/SDK.
`gpu/honeykrisp-port/build-windows.sh arm64 d3dkmt` consumes the isolated Mesa
tree with the same pinned generated libagx/poly set as the earlier G17 ICD.
Build logs and exact environment/source/tool receipts are retained under the
new isolated build/runtime-bridge directory. Frozen earlier builds are intact.

The publisher replay also enters a real guarded callback and invokes the
consumer teardown preflight. Its separate `reentrant_teardown` evidence records
an explicit preservation diagnostic, continuing process liveness, and no reached
free marker before host-only child termination. This proves containment only:
reentrant destruction is deliberately retained, not completed, and a properly
owned deferred-destruction design remains unimplemented/unqualified.
