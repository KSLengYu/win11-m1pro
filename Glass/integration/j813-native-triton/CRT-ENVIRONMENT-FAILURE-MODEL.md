# Native170 environment split and supplemental probe

Written before changing the probe. The original native package c835c745 and
probe 61da1f05 remain immutable, as does run170's STOP.

## Observed failure

Run170 completed the native System32 D3D11 workload naturally: all 64 compute
words and all 4096 graphics pixels match, both child lifetimes closed, and the
owned ICD transaction restored. The UMD provider was published and revoked.
The capture nevertheless has zero `agx_d3dkmt_bridge: installed` records and
fails the unchanged oracle. A published provider is not consumer adoption.

The exact probe imports UCRT `_initialize_narrow_environment`; its ARM64 CRT
startup calls that function before `main`. Its foreign-environment admission
requires HONEYKRISP_* to be absent. `j813_hold_modules` subsequently sets only
Win32 environment variables. The exact 6ed738 ICD's
`agx_d3dkmt_bridge_enabled` uses CRT `getenv`, while the exact selected UMD's
CreateDevice gate uses `GetEnvironmentVariableA`. The ICD's false branch uses
`d3dkmt_device_lease_acquire`. Successful bridge installation logs
unconditionally. This is a source-backed explanation of the observed raw-device
fallback, not a retrospective bridge qualification.

Microsoft documents the separate CRT environment copy and startup initialization:
https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/getenv-wgetenv
https://learn.microsoft.com/en-us/cpp/c-runtime-library/environ-wenviron
The selected probe and ICD both import the shared UCRT environment API set.

## Required correction and failure cases

- Before any Vulkan/System32 graphics/backend load, synchronize and read back
  each of the five already-owned environment settings in both Win32 and UCRT.
  Setting only either view must not admit bridge execution.
- A failing Win32 setter, CRT setter, missing CRT value, differing value,
  truncated/oversized Win32 read or either readback failure must stop before
  loading graphics. Partial setup belongs to this short-lived child process;
  it does not authorize a retry or parent environment mutation.
- Preserve the foreign-environment rejection. Pre-seeding the opt-in in the
  launcher is not an equivalent correction because the old probe rejects it.
- Bind actual selected shared-UCRT imports, the complete unchanged numerical
  body, module/adapter checks, provider lifetime and all original oracle gates.
  No synthetic bridge-install line and no fallback acceptance are allowed.
- The old package, eight installed catalog members, UMD, ICD, driver version,
  catalog and signed SYS remain unchanged. Deliver a new probe identity and
  create-only supplemental staging path. No installation or aliases here.
- Offline API effects are modeled. They can prove the actual source rejects a
  split environment, but only a future fresh activation can prove real Windows
  bridge callback operation. Run170 remains STOP.

## Focused verification prepared before correction

Compile the actual new environment helper together with the exact owning Mesa
`agx_d3dkmt_bridge_enabled` and UMD Win32 opt-in predicate, using independent
modeled OS/CRT environment views. Preserve the old Win32-only setup as a RED
case: UMD true, ICD false. Exercise success, either setter failure, either
readback mismatch/missing/truncation and overlength input. Produce a repeatable
source-bound receipt. Build the ARM64 probe with the exact prior compiler/link
recipe and compare repeated outputs; bind compiler inputs and all unchanged
installed members. No mirrored GPU workload or extra broad suite is needed.

## Separate pre-existing bridge transcript cardinality defect

Recorded before changing any supplemental oracle. The frozen oracle expects
one installed consumer. Selected Honeykrisp instead opens a winsys for its
physical device (hk_physical_device.c:2425) and another for its logical device
(hk_device.c:949). The provider-slot allocator does not deduplicate these.
Triton publishes the current-thread handoff before private DXVK enumeration and
device creation (tritonDDI.c:1068–1082), and explicitly waits for both logical
and private physical winsyses before revoking it (858–871). Thus the exact
successful path should log two consumers, live=1 then live=2, on distinct
slots, both bound to the one reported native provider and callback table.

The supplemental oracle may require exactly that pair. It must reject zero,
one or three events, repeated slots, wrong owner/callback in either event,
reversed/other live counts, out-of-range slots, refusal and retained teardown.
Every other original oracle condition and numerical byte remains unchanged.
Run170's zero events still fail. Positive pair transcripts are offline modeled
fixtures, not evidence of Windows bridge operation. The old oracle is retained.
