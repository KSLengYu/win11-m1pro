# Unified native runtime requirement — pre-code failure model

The existing 48-byte AGXW identity is not a declaration that a process must use
the runtime callback bridge. Do not overload its mirrored GPU feature bits or
depend on a process-wide environment variable to admit DWM.

1. Add one exact-size, 64-byte UMDRIVERPRIVATE query, AGUR version 1. Header is
   magic/version/size/flags at 0/4/8/12; unchanged AGXW identity starts at 16.
   The sole flag means this running unified adapter requires the callback bridge.
2. Pre-start, failed start, stopped/stopping, missing pool/producer contract,
   foreign/non-unified adapter or non-H17G display must not return that flag.
   Source/identity checks remain exact T8142/G17G and submit version 6.
3. Query failure, old-driver 48-byte output, malformed size/version/flags or a
   different runtime/raw identity must not auto-enable a bridge. This is a
   capability/admission snapshot, not a reference extending adapter lifetime.
4. Runtime uses its owning adapter callback. Mesa uses the corresponding typed
   provider requirement under the existing generation/in-flight lifetime guard.
   An admitted required bridge must fail closed on installation failure, never
   silently select raw D3DKMT. Explicit old probe opt-in remains independent.
5. The query performs no registry writes, arm consumption, allocation, mapping,
   or mutation. The legacy identity and diagnostics wire layouts remain unchanged.

Validation binds the actual query helper to the unified startup/stop workflow,
including before-start/active/closing and foreign/malformed capability negatives.
Native ARM64 build checks the real shared ABI offsets. Windows DWM selection
remains a hardware boundary, not a consequence of the modeled query success.
