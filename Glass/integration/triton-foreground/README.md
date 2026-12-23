# Triton foreground and backend lifecycle

The failure model is `gpu/honeykrisp-port/bridge/LIFECYCLE-CONTRACT-AND-FAILURES.md`.
This suite runs production foreground guards and selected DDI bodies, actual
context translation/callback/token retirement, private DXVK creation exports,
reference-counted Vulkan loader destruction, and the UMD completion wait. Host
Windows/COM/Vulkan boundaries are modeled and labeled in every receipt. The
ARM64 build separately verifies the real WDK declarations and exports.

Run with existing tools and an already reconstructed, patched DXVK source tree:

```
python3 integration/triton-foreground/verify.py \
  --mesa /absolute/path/to/isolated-mesa \
  --dxvk /absolute/path/to/verified-dxvk-build-scratch \
  --compiler /absolute/path/to/aarch64-w64-mingw32-clang \
  --winddk /absolute/path/to/aurora-umd/winddk \
  --output /absolute/path/to/new-receipt-directory
```

The aggregate verifies every child source hash after execution and requires the
Mesa/overlay bridge bytes to agree. DDI coverage preprocesses real ARM64 source
to include cast assignments and macro-generated setters. Regression mutations
must compile and fail the same lifecycle scenarios; they are separate artifacts,
never changes to production source. Invalid destructive reentry remains an
explicit diagnosed-preservation observation, not completed destruction.

The candidate advertises `D3D11DDICAPS_FREETHREADED`, without command-list support.
Foreground mutable metadata is serialized; housekeeping runs on the original
caller after releasing its mutex while admission still protects lifetime.
Runtime HCONTEXT operations serialize token lookup through callback/retirement;
CPU fence waits remain outside that gate. Private backend creation isolates
Vulkan instances and retains completion through both instance and function-table
references. Completion precedes provider revocation and runtime-private memory
reclamation. Missing housekeeping/private backend ABI fails creation.

Offline results do not qualify Windows runtime loading, GPU work, device-loss
recovery, presentation, frame pacing, or smoothness. KMD metadata, shared/primary
allocation, registration and physical display gates remain separately owned.
