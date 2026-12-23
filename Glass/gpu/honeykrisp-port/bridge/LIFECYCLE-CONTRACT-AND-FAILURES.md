# Device lifetime contract and failure model

## Conclusion before implementation

Do not implement cleanup that returns from D3D DestroyDevice and later invokes
runtime callbacks or accesses its driver-private block. That design violates
the runtime-owned lifetime contract. A same-thread callback cannot unblock by
returning destruction early, then claim completion at the end of a KMT thunk:
HK, DXVK and the enclosing DDI may still be using the device beyond that thunk.

The Vulkan application contract independently forbids destroying an object
while it is being accessed. Objects may be accessed throughout a command;
command duration is call to return. User allocation and debug callbacks cannot
call Vulkan commands. Thus synthetic callback -> vkDestroyDevice/Instance of
an object used by the enclosing command represents invalid Vulkan usage.
This does not prove the opaque Microsoft runtime never reenters UMD destruction.
No such reachable valid runtime path is established by available source.

## Actual source paths

* Triton retains pDev1 and pCtx1 plus higher interfaces after successful nested
  DXVK creation. Normal tritonDestroyDevice releases nested objects and only
  then calls tritonBridgeUnpublish. Creation failure releases any successfully
  constructed nested objects before unpublishing. Runtime owns pDrvPrivate.
* D3D11Device::Release forwards to its D3D11DXGIDevice container. ComObject
  deletes only after final private release. D3D11DeviceChild retains the parent
  on its first public reference; final public Release destroys/releases its
  child state before releasing that parent reference. Ordinary resource
  destructor callbacks therefore finish before that release can delete parent.
* DxvkCsThread owns Rc<DxvkDevice>/Rc<DxvkContext> and joins its worker during
  destruction. Device member ordering tears down submission machinery before
  releasing DeviceFn. DeviceFn destructor is the sole direct vkDestroyDevice
  call. InstanceFn destructor similarly invokes vkDestroyInstance.
* hk_DestroyDevice reaches agx_close_device after its HK children are cleaned.
  hk_DestroyInstance reaches vk_instance_finish -> destroy_physical_devices ->
  hk_physical_device_destroy -> agx_close_device. Direct winsys and construction
  cleanup paths are distinct and already covered by v3 entry preflights.
* The bridge's runtime callback set is kernel-service operations; it contains
  neither state-refresh nor PerformAmortizedProcessing callbacks. A supported
  callback has no source-owned direct edge to a device destructor.

## Primary contracts

1. Microsoft DestroyDevice(D3D10): runtime frees the driver-private object and
   destroys child objects first; the driver cannot keep using that memory.
   https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/nc-d3d10umddi-pfnd3d10ddi_destroydevice
2. Microsoft Changes from Direct3D10, callback rules / deferred destruction:
   all deferred objects must be destroyed before DestroyDevice returns. Resource
   deferred destruction and Flush are supported, but are not device deferral.
   https://learn.microsoft.com/en-us/windows-hardware/drivers/display/changes-from-direct3d-10
3. Vulkan Fundamentals, Object Lifetime and Command Syntax and Duration:
   application owns lifetime and cannot destroy objects still being accessed.
   https://docs.vulkan.org/spec/latest/chapters/fundamentals.html#fundamentals-objectmodel-lifetime
4. Vulkan device/instance destruction requires child objects already destroyed.
   https://docs.vulkan.org/spec/latest/chapters/devsandqueues.html#vkDestroyDevice
   https://docs.vulkan.org/spec/latest/chapters/initialization.html#vkDestroyInstance
5. Vulkan allocation/debug callbacks may not invoke Vulkan commands.
   https://docs.vulkan.org/spec/latest/chapters/memory.html
   https://docs.vulkan.org/refpages/latest/refpages/source/PFN_vkDebugUtilsMessengerCallbackEXT.html

## Real worker callback contract gap

Triton GetCaps still reports D3D11DDICAPS_THREADING Caps=0. DXVK uses independent
CS/submission workers. The bridge checks ownership/generation/lifetime, but has
no outer-DDI admission proof. Microsoft's DXGI1_3_DDI_BASE_FUNCTIONS threading
rules allow callbacks without free threading only while a thread has entered
the driver. Some worker callbacks may satisfy that condition while the DDI
caller blocks, so worker identity alone is not proof of violation. Tasks that
outlive all outer DDI calls need a separate contract and are not established
safe by current source.

https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/dxgiddi/ns-dxgiddi-dxgi1_3_ddi_base_functions

D3D11DDICAPS_FREETHREADED is not a cosmetic flag. Enabling it requires proving
all exposed create/destroy/calc/check operations' concurrency, immediate-context
and resource/primary callback constraints, and HCONTEXT serialization. Retain
Caps=0 until those obligations are implemented and checked. SetAsyncCallbacksCb
cannot fix this for D3D11: Microsoft explicitly documents it as NULL in D3D10+.
https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dumddi/nc-d3dumddi-pfnd3dddi_setasynccallbackscb

## Failure model for any next patch

* Early return from DestroyDevice invalidates runtime-owned private state or
  hRTDevice while queued callbacks still require it.
* A consumer count drains before the enclosing Vulkan/DXVK/DDI body stops using
  the device; cleanup at consumer_leave is premature.
* A worker borrows a DLL pointer without module ownership, or unloads the module
  containing its current stack during final release.
* Multiple requests queue duplicate cleanup; generation reuse routes stale work
  to a new device, or a destroyed runtime owner becomes callable again.
* A bounded queue fills; construction failure produces a half-owned ticket; a
  device-lost/process-detach path waits on dead workers or uses expired handles.
* Waiting from a callback on its own completion deadlocks; global locks across
  callbacks/revocation prevent the completion needed to release that lock.
* Caps=0 background callbacks execute outside every outer DDI entry; merely
  serializing them does not establish runtime permission.
* Enabling FREETHREADED exposes unsynchronized intrusive view lists, per-device
  shader/input-layout caches, direct immediate-context access from free-threaded
  entrypoints, or conflicting HCONTEXT callbacks.
* Treating permanent retention as cleanup success hides the unfinished path.

No runtime implementation or capability change is justified by this audit
alone. Frozen v3 remains an unqualified offline candidate. Next work is to
prove or implement the actual worker callback contract with existing tools;
normal and device-lost cleanup must then be exercised through real owning
entrypoints, not a queue-only model. No hardware or downloads were used.

## Selected foreground serialization design (before code)

Use a bounded, separately owned control registry keyed by driver-private device
identity. Foreground entry acquires admission under the registry lock before
waiting on that device's recursive mutex. Leave releases the mutex before the
last admission count. Device destruction closes admission and drains without
holding either mutex/registry lock, so queued admitted calls can finish. It then
executes cleanup synchronously and disposes the control before returning. Creation
has a scoped registration/entry token; every failure path releases it after the
existing nested-backend cleanup. Do not store delayed cleanup in pDrvPrivate.

All mapped D3D/DXGI/video mutable entrypoints must be covered, including macro-
generated setters and versions. Same-thread non-destructive reentry is recursive.
Destructive reentry remains invalid/diagnosed containment, not deferred completion.
Background kernel-service callbacks do not acquire the foreground mutex. A
separate context-callback serialization rule must satisfy single-thread HCONTEXT
use; its lock must not be required by foreground state bookkeeping.

E2E must drive actual foreground guards with production view link/unlink and
shader/layout ownership paths, concurrent creator/destroyer/rotation calls,
background callbacks while foreground waits, queued entrants versus closing,
failed construction, and final one-time disposal. Coverage artifact must list
all published table targets with their entry guards/exemptions. Keep Caps=0
until this coverage, context rules, required-thread callbacks, build and review
are complete. Internal serialization does not prove smoothness or scalability.

## Wait graph (before wiring the serializer)

Foreground F owns only its per-device recursive DDI mutex; it may call DXVK,
wait for CS/submission workers W, and enter the existing present locks P/K.
W may acquire the bridge context gate C and runtime callback R, but never F.
Thus F -> W -> C -> R must have no return edge to F on a different thread.
Same-thread runtime child-destruction/amortized reentry may recursively enter F.
Close waits for admitted F users without holding F or the registry G. G is held
only for lookup/publication and never for callback, worker wait or mutex drain.
C wraps only HCONTEXT-bearing operations, including lookup/removal; CPU fence
waits have no HCONTEXT and must not acquire C, or a signal/submit worker could
be blocked behind the wait it must complete. Existing present K protects its
separate runtime-created present context; it does not share Mesa context tokens.

A runtime callback that synchronously requires another foreground thread to
enter this device would add R -> F and invalidate the design. Kernel-service
bridge callbacks contain no driver-side such scheduling; this remains an actual
runtime qualification obligation, not proven by synthetic tests. Amortized
processing is invoked only on the original foreground thread after its body,
with the foreground mutex and all worker gates released. Admission and TLS
participation remain held until it returns, preventing device reclamation and
recursive processing while allowing child cleanup on either thread.

Sequential destroy/rebind must clear raw binding pointers before freeing their
metadata, restore or clear a reconciled shader binding, and unlink views before
runtime private memory may disappear. The concurrency mutex cannot repair a
stale pointer that remains after a completed destroy. E2E must exercise reuse
of the same private address and subsequent binding/resolve/rotation.

## Internal backend completion design and failures (before code)

Public COM Release count zero and ID3DDestructionNotifier are insufficient: the
former excludes private references; the latter runs before other device members.
A shared factory singleton can also retain a physical-device winsys attached to
an earlier runtime provider after that UMD device closes.

Add a versioned private renamed-DXVK creation entry for the UMD. It refuses an
external adapter/software module and creates a private factory/Vulkan instance.
The ordinary app-local creation path keeps its current singleton behavior.
The UMD owns a manual-reset completion event; a duplicated backend handle is
owned by an RAII completion object. A shared reference to that object is the
FIRST DxvkInstance data member, so it is destroyed LAST, after all instance
members and all logical devices retaining that instance. Factory construction
holds an extra temporary reference, covering exceptions during instance creation.
The private factory export explicitly reports whether it acquired completion
ownership; an earlier failure has no backend work and is completed synchronously
by the outer creation export. No completion callback points into runtime memory.

The UMD waits for this event after releasing every nested interface, on both
CreateDevice failure and DestroyDevice, before revoking the provider or returning
to the runtime. A diagnostic deadline must never become permission to return
while work or private references remain. Device loss still releases objects and
joins backend workers; failure to complete remains visible and cannot be called
successful cleanup. No detached worker is added.

Failure cases to exercise: two concurrent devices must own distinct instances
and provider identities; one closing must not revoke the other. Failures before
event duplication, factory creation, instance construction, adapter enumeration,
logical device construction and interface handoff must complete exactly once
after all started destruction. Late internal references must delay completion;
public Release zero must not bypass the delay. Callback-capable logical and
physical members must finish before event signaling; provider refs and leases
must be zero before runtime-private memory is invalidated at return. A missing
private export, malformed parameters, event duplication/signaling/wait failure,
and unexpected surviving public refs must fail visibly without late runtime use.
Completion ownership must not leak/double-close on failed construction. Event
signaling is not hardware idle, smoothness, or device-loss qualification.

Completion refinement before final qualification: Vk DeviceFn/InstanceFn have
independent reference counts. The completion owner is also the FIRST member of
InstanceLoader, retained through DeviceLoader's instance reference. Thus a late
DeviceFn keeps completion pending even after DxvkInstance is gone; actual
vkDestroyDevice and vkDestroyInstance return before the last completion owner
can signal. Wrapping allocation failure after successful Vulkan creation must
destroy the just-created handle before rethrowing. Test both late wrapper refs
and both wrapping-allocation failure paths; instance-object lifetime alone is
not adequate proof.

Loader reference deletion must dispatch derived destructors: DeviceLoader owns
Rc<InstanceLoader>, and InstanceLoader owns Rc<LibraryLoader>. Their previous
base destructors were nonvirtual. A last base-typed reference after owner release
could skip InstanceFn's vkDestroyInstance. Make the two owning loader base
destructors virtual in the private backend patch and exercise production Rc
under the late-wrapper scenario; no broad RcObject ABI change is needed.

Present event ownership failure model: the inherited pool can allocate beyond
its retained capacity when all events remain armed, then lose overflow handles.
Track all created events, including checked-out events; refuse creation at the
bound before arming another callback. After foreground drain every event must
be back in the pool. Close those handles only after private-instance completion:
DxvkFence joins its event thread before releasing its DeviceFn, so completion
proves no later SetEvent can target a recycled handle. Check count imbalance as
an explicit invalid-lifetime failure rather than dropping ownership. Exercise
full armed pool, reuse, nested checkout accounting and final one-time close.

## Candidate capability decision

After implementing foreground coverage, same-context callback serialization,
original-caller housekeeping, immutable published entries and synchronous private
backend completion, this isolated candidate enables D3D11DDICAPS_FREETHREADED.
Command-list/deferred-context capability remains disabled. Capability advertising
is an implementation claim to be qualified in the real runtime, not evidence of
rendering, device-loss recovery or desktop smoothness. Invalid API lifetime use
(reentrant device destruction inside an active command) remains visibly preserved
and is never counted as completed cleanup. Whole-process termination is reclaimed
by the OS; no callback worker or runtime-owned pointer is scheduled after a normal
DestroyDevice return. Existing KMD/shared-primary/registration gates are unchanged.
