# Embedded J813 pre-platform owner release

Written before implementation. This is a reversible resource-inventory claim,
not firmware retirement. Mu already supplies the exact unified 9+7 resources.

The current setter claims global storage, while successful RemoveEmbedded zeros
the device without releasing the claim. A rejected preflight consequently makes
the next otherwise valid device fail, and leaves a stale pointer. The authorized
change is confined to AppleDisplay.c; shared device layout and GPU/Mu code stay
unchanged.

Failure cases and required behavior:

- Invalid or duplicate inventories never replace an existing owner.
- An admitted inventory that has never entered the J813 platform may be removed
  and a subsequent distinct device may claim the same exact resources.
- Removal must close admission before generic cleanup. Failed interface, map,
  handoff, asynchronous-consumer, platform-release or async-owner cleanup keeps
  the claim and device storage, and retries removal without reopening Start.
- Start must atomically mark platform entry before invoking the existing J813
  probe/session function. Even an early failed return is conservatively retained;
  OwnerActive false and a stopped owner are not proof that DMA never started.
- Once platform entry is marked, removal refuses before cleanup/zero/free. This
  intentionally does not solve post-start teardown or advertise successful
  firmware retirement. The outer adapter must preserve storage on failure.
- A foreign device must not release the embedded claim. Concurrent Start versus
  removal is decided by a claim-state CAS; valid WDDM remove callbacks themselves
  remain serialized by the owning miniport lifetime contract.
- Only complete cleanup permits clearing the exact pointer and normalized
  ranges, then publishing the free state, before device storage is zeroed/freed.

Verification is a source-extracted whole claim/start/remove workflow using the
actual setter, resource validator, removal body and new state transitions.
OS cleanup boundaries are explicitly modeled with failure injection; this is
not Windows, firmware or GPU qualification. The unchanged baseline must compile
and fail the real release/reclaim scenario before implementation. A native ARM64
compile checks the actual translation unit. Artifacts bind source, commands,
compiler and results. No generic new test framework or hardware requests.
