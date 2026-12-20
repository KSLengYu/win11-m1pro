/** @file
  Pure, freestanding, host-testable safety invariants for GPU preboot
  reservations.

  This header has ZERO dependencies -- no EDK2 headers, no <stdint.h>, no
  <stdbool.h> -- on purpose, so the exact same text compiles unmodified
  both into AcpiPlatform.c (under the EDK2/Clang AArch64 DXE toolchain)
  and into Tests/test_gpu_reservation_guard.c (compiled directly with the
  host cc, no EDK2 involved at all). There is exactly one copy of this
  logic; it is never reimplemented or duplicated by hand.

  WHY THIS EXISTS, AND WHY IT MOVED FROM PEI TO DXE: on 2026-07-30, a GPU
  preboot reservation computed from Mu's own PcdSystemMemoryBase+
  PcdSystemMemorySize placed "hw_data_a" directly on top of Mu's live PEI
  stack (SystemMemoryTop=0x103db29c000, computed hw_data_a=
  [0x103db2953cc, 0x103db29c000), live SP_EL1 observed at 0x103db29ba10 --
  squarely inside that range) and crashed the machine before a vector
  table even existed (ESR 0x82000007, ELR=FAR=0x200). That specific bug
  was fixed (hw_data_a/b/globals are no longer computed at all -- see
  NtasiResolveAndReserveGpuCarveouts() in AcpiPlatform.c), but a *second*
  independent hardware boot with the fix in place crashed again, in early
  PEI, at the *same* SP_EL1 value, with zero UART output either time --
  PEI has no exception vector table and no reliable way to report a fault
  no matter how carefully guarded the reservation logic is. So the GPU
  carveout resolution this header supports moved out of PEI entirely and
  now runs from AcpiPlatformDxe, late in DXE dispatch (after console,
  AIC2, and CpuDxe's exception vectors are all up) -- mirroring the same
  move that turned ANS's unreported hang into a one-line stage diagnosis.
  These two checks remain the hard backstop regardless of where the
  candidate address came from (ADT, a hardcoded constant, or anything
  else): a wrong GPU reservation must degrade the GPU, never touch memory
  Mu itself depends on.

 * Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: MIT
**/

#ifndef NTASI_GPU_RESERVATION_GUARD_H_
#define NTASI_GPU_RESERVATION_GUARD_H_

typedef unsigned long long  NTASI_GUARD_U64;
typedef int                 NTASI_GUARD_BOOL;

#define NTASI_GUARD_TRUE   1
#define NTASI_GUARD_FALSE  0

/*
 * The host and m1n1 place the three generated AGX initdata apertures in one
 * canonical block below the top-of-DRAM firmware band.  Keep Mu's consumer
 * geometry in this host-testable header so the GCD reservation path and the
 * NTAS0023 publication path cannot grow separate copies of the contract.
 *
 * These values mirror m1n1/src/gpu_handoff_abi.h.  m1n1 independently refuses
 * any non-canonical base before writing a byte; Mu independently applies the
 * same derivation before it labels ADT-provided bytes as a real preboot
 * handoff.  A stale or forged set of six ADT scalars therefore degrades to
 * Mu's zero-placeholder path instead of becoming firmware input.
 */
#define NTASI_GPU_HANDOFF_PAGE_SIZE       0x4000ULL
#define NTASI_GPU_HANDOFF_TOP_MARGIN      0x400000ULL
#define NTASI_GPU_HANDOFF_HWDATA_A_SIZE   0x8000ULL
#define NTASI_GPU_HANDOFF_HWDATA_B_SIZE   0x4000ULL
#define NTASI_GPU_HANDOFF_GLOBALS_SIZE    0x18000ULL
#define NTASI_GPU_HANDOFF_RESERVATION_SIZE \
  (NTASI_GPU_HANDOFF_HWDATA_A_SIZE +      \
   NTASI_GPU_HANDOFF_HWDATA_B_SIZE +      \
   NTASI_GPU_HANDOFF_GLOBALS_SIZE)

/**
  TRUE if the half-open range [Base, Base + Size) is non-empty and
  contains Point.

  A range that overflows the 64-bit address space cannot be reasoned
  about safely and is treated as containing every point (fail closed).
**/
static inline NTASI_GUARD_BOOL
NtasiRangeContainsPoint (
  NTASI_GUARD_U64  Base,
  NTASI_GUARD_U64  Size,
  NTASI_GUARD_U64  Point
  )
{
  NTASI_GUARD_U64  Top;

  if (Size == 0) {
    return NTASI_GUARD_FALSE;
  }

  Top = Base + (Size - 1);
  if (Top < Base) {
    return NTASI_GUARD_TRUE;
  }

  return ((Point >= Base) && (Point <= Top)) ? NTASI_GUARD_TRUE : NTASI_GUARD_FALSE;
}

/**
  TRUE if the half-open ranges [Base1, Base1 + Size1) and
  [Base2, Base2 + Size2) share at least one byte.

  Either range overflowing the 64-bit address space is treated as
  overlapping everything (fail closed), same rationale as above.
**/
static inline NTASI_GUARD_BOOL
NtasiRangesOverlap (
  NTASI_GUARD_U64  Base1,
  NTASI_GUARD_U64  Size1,
  NTASI_GUARD_U64  Base2,
  NTASI_GUARD_U64  Size2
  )
{
  NTASI_GUARD_U64  Top1;
  NTASI_GUARD_U64  Top2;

  if ((Size1 == 0) || (Size2 == 0)) {
    return NTASI_GUARD_FALSE;
  }

  Top1 = Base1 + (Size1 - 1);
  Top2 = Base2 + (Size2 - 1);
  if ((Top1 < Base1) || (Top2 < Base2)) {
    return NTASI_GUARD_TRUE;
  }

  return ((Base1 <= Top2) && (Base2 <= Top1)) ? NTASI_GUARD_TRUE : NTASI_GUARD_FALSE;
}

/**
  TRUE if [Base, Base + Size) lies entirely inside [WindowBase, WindowTop).

  This is the "real memory map" bound the 2026-07-30 GPU incident was
  missing. The two predicates above only answer "does this candidate collide
  with something Mu is using"; neither can tell a plausible-looking address
  that is simply not backed by DRAM on THIS machine from one that is. The
  original six hardcoded AGX carveouts included three (0x103fffb8000,
  0x103fff78000, 0x103fff70000) that sit above boot_args' mem_size ceiling,
  and the PEI code of the day tried to reserve them through
  ReserveMemoryRegion()/ReserveAllocatedSystemMemoryRegion(), which can only
  punch holes in an existing SystemMemory HOB -- so the reservation failed
  and MemoryInitPeiLib returned a fatal status before a console existed.

  The correct window is NOT boot_args' mem_size top (SystemMemoryTop): the
  UAT/GUAT carveouts legitimately live ABOVE it, in the pool iBoot and m1n1
  reserve for themselves. It is the machine's real installed-DRAM top,
  ALIGN_DOWN(phys_base, 4GiB) + mem_size_actual -- the same formula m1n1's
  own top_of_memory_alloc() uses, and the same one
  NtasiDeriveWirelessReservation() in MemoryInitPeiLib.c already derives the
  wireless reservation from. A candidate outside that window is not a
  carveout at all and must never be reserved, mapped, or published.

  Zero size, an empty/inverted window, or either range overflowing the
  64-bit address space all return FALSE (fail closed: "not provably inside"
  is treated as "outside").
**/
static inline NTASI_GUARD_BOOL
NtasiRangeWithinWindow (
  NTASI_GUARD_U64  Base,
  NTASI_GUARD_U64  Size,
  NTASI_GUARD_U64  WindowBase,
  NTASI_GUARD_U64  WindowTop
  )
{
  NTASI_GUARD_U64  Top;

  if ((Size == 0) || (WindowTop <= WindowBase)) {
    return NTASI_GUARD_FALSE;
  }

  Top = Base + (Size - 1);
  if (Top < Base) {
    return NTASI_GUARD_FALSE;
  }

  return ((Base >= WindowBase) && (Top <= (WindowTop - 1))) ? NTASI_GUARD_TRUE
                                                            : NTASI_GUARD_FALSE;
}

/**
  T6000/T6001/T6002 (G13) publish a 0x14000 Globals aperture; everything
  else keeps the G14X 0x18000.  Mirrors the G13/G14X split in
  AppleAgxGpu/cores/agx-initdata-core/agx_initdata.h and the live J316s
  /arm-io/sgx reservation.
**/
#define NTASI_GPU_G13_GLOBALS_SIZE 0x14000ULL

static inline NTASI_GUARD_BOOL
NtasiGpuChipIsG13 (
  NTASI_GUARD_U64  ChipId
  )
{
  return (ChipId == 0x6000ULL || ChipId == 0x6001ULL || ChipId == 0x6002ULL)
           ? NTASI_GUARD_TRUE : NTASI_GUARD_FALSE;
}

static inline NTASI_GUARD_U64
NtasiGpuGlobalsSizeForChip (
  NTASI_GUARD_U64  ChipId
  )
{
  return (NtasiGpuChipIsG13 (ChipId) == NTASI_GUARD_TRUE)
           ? NTASI_GPU_G13_GLOBALS_SIZE : NTASI_GPU_HANDOFF_GLOBALS_SIZE;
}

/**
  Derive m1n1's canonical AGX initdata reservation base from real DRAM top,
  for a caller-selected Globals aperture size.

  Returns FALSE on underflow or invalid geometry.  The result is aligned down
  to the GPU's 16 KiB page size exactly like gpu_canonical_reservation_base()
  in m1n1/src/gpu_handoff.c.
**/
static inline NTASI_GUARD_BOOL
NtasiGpuCanonicalHandoffBaseFor (
  NTASI_GUARD_U64  DramWindowTop,
  NTASI_GUARD_U64  GlobalsSize,
  NTASI_GUARD_U64  *Base
  )
{
  NTASI_GUARD_U64  Span;

  if (Base == (NTASI_GUARD_U64 *)0) {
    return NTASI_GUARD_FALSE;
  }

  *Base = 0;
  Span  = NTASI_GPU_HANDOFF_TOP_MARGIN + NTASI_GPU_HANDOFF_HWDATA_A_SIZE +
          NTASI_GPU_HANDOFF_HWDATA_B_SIZE + GlobalsSize;
  if ((Span < NTASI_GPU_HANDOFF_TOP_MARGIN) || (DramWindowTop <= Span)) {
    return NTASI_GUARD_FALSE;
  }

  *Base = (DramWindowTop - Span) & ~(NTASI_GPU_HANDOFF_PAGE_SIZE - 1ULL);
  return (*Base != 0) ? NTASI_GUARD_TRUE : NTASI_GUARD_FALSE;
}

/**
  The G14X form: 0x8000 + 0x4000 + 0x18000.
**/
static inline NTASI_GUARD_BOOL
NtasiGpuCanonicalHandoffBase (
  NTASI_GUARD_U64  DramWindowTop,
  NTASI_GUARD_U64  *Base
  )
{
  return NtasiGpuCanonicalHandoffBaseFor (
           DramWindowTop, NTASI_GPU_HANDOFF_GLOBALS_SIZE, Base);
}

/**
  TRUE only when the three ADT-provided initdata apertures are the exact
  canonical m1n1 reservation for this boot's real DRAM top and Globals size.
**/
static inline NTASI_GUARD_BOOL
NtasiGpuHandoffGeometryIsCanonicalFor (
  NTASI_GUARD_U64  DramWindowTop,
  NTASI_GUARD_U64  HwDataABase,
  NTASI_GUARD_U64  HwDataASize,
  NTASI_GUARD_U64  HwDataBBase,
  NTASI_GUARD_U64  HwDataBSize,
  NTASI_GUARD_U64  GlobalsBase,
  NTASI_GUARD_U64  GlobalsSize,
  NTASI_GUARD_U64  ExpectedGlobalsSize
  )
{
  NTASI_GUARD_U64  CanonicalBase;
  NTASI_GUARD_U64  Span;

  if (!NtasiGpuCanonicalHandoffBaseFor (DramWindowTop, ExpectedGlobalsSize, &CanonicalBase)) {
    return NTASI_GUARD_FALSE;
  }

  if ((HwDataASize != NTASI_GPU_HANDOFF_HWDATA_A_SIZE) ||
      (HwDataBSize != NTASI_GPU_HANDOFF_HWDATA_B_SIZE) ||
      (GlobalsSize != ExpectedGlobalsSize))
  {
    return NTASI_GUARD_FALSE;
  }

  if (((HwDataABase | HwDataBBase | GlobalsBase) &
       (NTASI_GPU_HANDOFF_PAGE_SIZE - 1ULL)) != 0)
  {
    return NTASI_GUARD_FALSE;
  }

  Span = NTASI_GPU_HANDOFF_HWDATA_A_SIZE + NTASI_GPU_HANDOFF_HWDATA_B_SIZE +
         GlobalsSize;
  if ((HwDataABase != CanonicalBase) ||
      (HwDataBBase != HwDataABase + HwDataASize) ||
      (GlobalsBase != HwDataBBase + HwDataBSize) ||
      (GlobalsBase > ~0ULL - GlobalsSize) ||
      (GlobalsBase + GlobalsSize != CanonicalBase + Span))
  {
    return NTASI_GUARD_FALSE;
  }

  return NTASI_GUARD_TRUE;
}

/**
  TRUE when the three apertures are one contiguous, 16 KiB aligned block of the
  expected sizes that lies wholly above Mu's RAM window and below the DRAM top:
  the T6000 Windows producer places it at the top of the guest RAM window,
  because the top-of-DRAM band is a TZ carveout there.
**/
static inline NTASI_GUARD_BOOL
NtasiGpuHandoffGeometryIsOutOfWindowFor (
  NTASI_GUARD_U64  SystemMemoryTop,
  NTASI_GUARD_U64  DramWindowTop,
  NTASI_GUARD_U64  HwDataABase,
  NTASI_GUARD_U64  HwDataASize,
  NTASI_GUARD_U64  HwDataBBase,
  NTASI_GUARD_U64  HwDataBSize,
  NTASI_GUARD_U64  GlobalsBase,
  NTASI_GUARD_U64  GlobalsSize,
  NTASI_GUARD_U64  ExpectedGlobalsSize
  )
{
  if ((HwDataASize != NTASI_GPU_HANDOFF_HWDATA_A_SIZE) ||
      (HwDataBSize != NTASI_GPU_HANDOFF_HWDATA_B_SIZE) ||
      (GlobalsSize != ExpectedGlobalsSize))
  {
    return NTASI_GUARD_FALSE;
  }

  if (((HwDataABase | HwDataBBase | GlobalsBase) &
       (NTASI_GPU_HANDOFF_PAGE_SIZE - 1ULL)) != 0)
  {
    return NTASI_GUARD_FALSE;
  }

  if ((HwDataBBase != HwDataABase + HwDataASize) ||
      (GlobalsBase != HwDataBBase + HwDataBSize) ||
      (GlobalsBase > ~0ULL - GlobalsSize) ||
      (HwDataABase < SystemMemoryTop) ||
      (GlobalsBase + GlobalsSize > DramWindowTop))
  {
    return NTASI_GUARD_FALSE;
  }

  return NTASI_GUARD_TRUE;
}

/**
  The G14X form.  Kept for the existing host tests and callers.
**/
static inline NTASI_GUARD_BOOL
NtasiGpuHandoffGeometryIsCanonical (
  NTASI_GUARD_U64  DramWindowTop,
  NTASI_GUARD_U64  HwDataABase,
  NTASI_GUARD_U64  HwDataASize,
  NTASI_GUARD_U64  HwDataBBase,
  NTASI_GUARD_U64  HwDataBSize,
  NTASI_GUARD_U64  GlobalsBase,
  NTASI_GUARD_U64  GlobalsSize
  )
{
  return NtasiGpuHandoffGeometryIsCanonicalFor (
           DramWindowTop, HwDataABase, HwDataASize, HwDataBBase, HwDataBSize,
           GlobalsBase, GlobalsSize, NTASI_GPU_HANDOFF_GLOBALS_SIZE);
}

#endif // NTASI_GPU_RESERVATION_GUARD_H_
