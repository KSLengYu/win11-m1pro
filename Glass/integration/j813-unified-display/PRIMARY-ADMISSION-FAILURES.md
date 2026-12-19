# Unified primary metadata and H17G display admission — before code

This change follows CDD checkpoint 1ad09d2 and graceful DCP quiesce 747eea6.
AURA8171 StartDevice remains closed while the complete startup/stop and Windows
cadence contract is assembled. It is not a FULL/DWM deployment qualification.

1. Standard shared-primary metadata describes PRIMARY|SHAREABLE and requires
   direct CPU access in the owning STANDARDALLOCATION_TYPE and ALLOCATIONINFO2
   descriptions. The WDDM2 NonCpuVisiblePrimary description exempts GDI allocations,
   but does not explicitly exempt every standard shared-primary request. Do not
   convert that metadata to NO_CPU_MAP on inference alone. The current explicit
   GPU-only swapchain primary class remains separate; unsupported standard primary
   still refuses new pool admission. Its CPU-visible coherence/lock contract is
   an unmet startup prerequisite, not permission to manufacture a second alias.
2. ShadowSurface specifies copies in both directions. The current canonical CPU
   producer handles shadow-to-primary; primary-to-shadow and ordinary paging
   TRANSFER require genuine canonical readback semantics before being supported.
   References:
   https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmdt/ne-d3dkmdt-_d3dkmdt_standardallocation_type
   https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dukmdt/ns-d3dukmdt-_d3dddi_allocationinfo2
   https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/ns-d3dkmddi-_dxgk_vidmmcaps
   https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmdt/ns-d3dkmdt-_d3dkmdt_shadowsurfacedata
3. Generic display startup treats !DcpTakeoverActive as POST-only. The J813 owner
   is independent of that G14 boolean. Only an admitted unified J813 adapter may
   negotiate its actual v3 backend; absent/not-ready owner must fail QueryCaps,
   not fall back to legacy CPU copy or another owner's interface.
4. H17G caps promise exact D590 retirement, one outstanding present and no
   periodic VSync or measured frame period. Require that precise capability tuple.
   The practical Windows cadence path is explicitly nominal/emulated: reuse the
   existing high-resolution timer -> PASSIVE worker -> synchronized dxgkrnl
   interrupt/DPC envelope, with the nominal mode interval. The displayed cookie
   advances only after exact D590; neither a timer tick nor a timing estimate may
   release a surface, fabricate a completion, or imply a physical scan position.
   J813 GetScanLine must refuse rather than report a made-up raster location.
   This is hardware-unqualified compositor scheduling, not periodic IRQ evidence.
   Linux's swap-completion/page-flip reporting is supporting implementation context,
   not a Windows API guarantee. Root approved this bounded implementation for real
   compositor/physical-smoothness evaluation after the other contracts close.
5. Capability rejection must happen before surface-reference storage/callback
   publication; failure releases only local unissued resources. An H17G reply
   on a legacy owner, or a legacy reply on a J813 owner, must refuse.

Validation extends the existing source-bound display-interface workflow with
strict H17G vs legacy capability tuples; unchanged queue and genuine DCP
retirement workflows remain authoritative. A native ARM64 build covers real
Windows declarations/call sites. OS standard-primary selection and physical
panel execution remain hardware boundaries; no synthetic VSync satisfies them.
