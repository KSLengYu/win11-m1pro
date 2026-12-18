/** @file
  Aurora CSM - Bare-Metal AArch64 EL1 4 KiB Hardware MMU Shadow Paging Engine.

  Eliminates Software TLB lookups on bare-metal Apple Silicon (M1-M6) and any
  ARMv8-A EL1 host supporting 4 KiB Stage-1 translation granules by mapping
  the guest x86/x86_64 linear address space natively into unused TTBR1_EL1:

    - UEFI, AuroraCsm, stacks, CSM_MACHINE, JIT code cache, and Guest RAM
      remain 100% untouched in TTBR0_EL1 (identity-mapped 4 KiB Stage-1).
    - TTBR1_EL1 (T1SZ=16, 48-bit VA, TG1=4KB, A1=1 ASID in TTBR1) holds
      per-vCPU shadow page tables for the guest x86/x86_64 address space:
        ShadowVa = GuestVa + 0xFFFF_8000_0000_0000ULL
          * 64-bit User   [0x0000_0000_0000_0000..0x0000_7FFF_FFFF_FFFF]
              -> [0xFFFF_8000_0000_0000..0xFFFF_FFFF_FFFF_FFFF] (L0[256..511])
          * 64-bit Kernel [0xFFFF_8000_0000_0000..0xFFFF_FFFF_FFFF_FFFF]
              -> [0xFFFF_0000_0000_0000..0xFFFF_7FFF_FFFF_FFFF] (L0[0..255])
          * 32-bit Flat   [0x0000_0000..0xFFFF_FFFF]
              -> [0xFFFF_8000_0000_0000..0xFFFF_8000_FFFF_FFFF] (L0[256])
    - Persistent nG=0 global kernel shadow tree + O(1) rolling-ASID local tree:
      MOV CR3 and SYSCALL/SYSRET perform zero TLBI and keep kernel pages hot
      in Apple Silicon's hardware L1/L2 TLB.
    - Custom 2 KiB-aligned EL1 Data Abort vector (VBAR_EL1 + 0x200) handles
      demand shadow-PTE fills in ~200 cycles and ERETs directly back into the
      faulting JIT instruction, or binary-searches Ctx->ExTable to redirect
      MMIO, SMC writes, and guest #PF cleanly to the instruction's BailStub.
    - Automatically degrades to portable SoftTLB on macOS EL0 host builds or
      any CPU lacking 4 KiB Stage-1 support.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AuroraCsmMachine.h"

#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(AURORA_CSM_HOST)
#define CSM_HWMMU_EL1 1
#else
#define CSM_HWMMU_EL1 0
#endif

// Arena layout per vCPU (12 MiB + 12 KiB = 3075 x 4 KiB pages):
//   [0 .. 2]          : 3 fixed L0 root pages (ZeroL0, KernL0, UserL0)
//   [3 .. 1026]       : 1024-page (4 MiB) Global Kernel PT pool
//   [1027 .. 2050]    : 1024-page (4 MiB) Local / User PT pool
//   [2051 .. 3074]    : 1024-page (4 MiB) ExTable (524,288 x 8-byte entries)
#define HWMMU_FIXED_ROOT_PAGES   3u
#define HWMMU_GLOBAL_POOL_PAGES  1024u
#define HWMMU_LOCAL_POOL_PAGES   1024u
#define HWMMU_EXTABLE_PAGES      1024u
#define HWMMU_NONGLOBAL_KERN_MAX 4096u
#define HWMMU_SHADOW_OFFSET      0xFFFF800000000000ULL

#if CSM_HWMMU_EL1

typedef struct CSM_HWMMU_STATE {
  CSM_MACHINE *Machine;
  CSM_U32      VcpuId;
  CSM_BOOL     Active;
  CSM_BOOL     EnabledOnCore;

  // Saved original EL1 registers for exact teardown back to UEFI/AuroraBios
  CSM_U64      OrigTcrEl1;
  CSM_U64      OrigTtbr1El1;
  CSM_U64      OrigVbarEl1;
  CSM_U64      TargetTcrEl1;

  // Dynamic MAIR WBWA attribute index & hardware ASID range
  CSM_U32      AttrIdxWb;
  CSM_U32      AsidMax;
  CSM_U32      KernAsid;
  CSM_U32      UserAsid;

  // Fixed L0 root tables (4 KiB aligned, 1:1 PA == VA in UEFI TTBR0)
  CSM_U64     *ZeroL0;
  CSM_U64     *KernL0;
  CSM_U64     *UserL0;

  // Bump-allocated shadow page table pools (4 KiB aligned)
  CSM_U8      *GlobalPool;
  CSM_U32      GlobalUsed;
  CSM_U8      *LocalPool;
  CSM_U32      LocalUsed;

  // Track which L0 slots were populated in UserL0 / KernL0 for O(dirty) clear
  CSM_U64      KernHighL0Mask[4];  // Bits for KernL0[0..255]
  CSM_U64      KernLowL0Mask[4];   // Bits for KernL0[256..511]
  CSM_U64      UserL0Mask[8];      // Bits for UserL0[0..511]

  // Track non-global (PTE.G == 0) leaves inside KernL0[0..255] (e.g. win32k session space)
  CSM_U64     *NonGlobalKernPtes[HWMMU_NONGLOBAL_KERN_MAX];
  CSM_U32      NonGlobalKernCount;

  // 256K-bit (1 GiB exact) physical-page bloom filters of writable shadow mappings for O(1) SMC check
  CSM_U64      GlobalWrittenBloom[4096];
  CSM_U64      LocalWrittenBloom[4096];
  CSM_BOOL     GlobalWrittenAny;
  CSM_BOOL     LocalWrittenAny;
  CSM_BOOL     HasGlobalMapped;

  // Currently loaded TTBR1_EL1 & mode tracking
  CSM_U64      LoadedTtbr1;
  CSM_BOOL     LastPagingOn;
  CSM_U32      LastCodeMarkGen;

  // Diagnostics counters
  CSM_U64      StatDemandFills;
  CSM_U64      StatSuperFills;
  CSM_U64      StatBails;
  CSM_U64      StatFlushNonGlobal;
  CSM_U64      StatFlushAll;
  CSM_U64      StatInvlpg;
} CSM_HWMMU_STATE;

static CSM_HWMMU_STATE gHwMmuState[CSM_MAX_VCPUS];

static volatile struct {
  CSM_U32  Valid;
  CSM_U32  VcpuId;
  CSM_U32  Insn;
  CSM_U32  Reason;
  CSM_U64  Elr;
  CSM_U64  Far;
  CSM_U64  Esr;
} gHwMmuCrash;

// Assembler-verified (clang -arch arm64 / objdump -d) EL1 Synchronous Data Abort stub
// Installed at VbarPage + 0x800; slot +0x200 branches directly here.
// Clobbers ZERO registers on non-CSM exceptions; preserves X0..X30, Q0..Q3, Q16..Q23, SPSR_EL1 on ERET!
static const CSM_U32 kHwMmuSyncStub[80] = {
  0xA9BF07E0u, // 0x000: stp  x0, x1, [sp, #-16]!
  0xD5385200u, // 0x004: mrs  x0, esr_el1
  0xD35AFC01u, // 0x008: lsr  x1, x0, #26
  0xF100943Fu, // 0x00C: cmp  x1, #0x25 (Data Abort, Current EL)
  0x54000941u, // 0x010: b.ne +0x138 (forward_to_uefi)
  0xD5386001u, // 0x014: mrs  x1, far_el1
  0xD503201Fu, // 0x018: nop (FAR[63] checked in C so unexpected TTBR0 faults log cleanly!)

  0xD10603FFu, // 0x01C: sub  sp, sp, #384
  0xA9000FE2u, // 0x020: stp  x2,  x3,  [sp, #0]
  0xA90117E4u, // 0x024: stp  x4,  x5,  [sp, #16]
  0xA9021FE6u, // 0x028: stp  x6,  x7,  [sp, #32]
  0xA90327E8u, // 0x02C: stp  x8,  x9,  [sp, #48]
  0xA9042FEAu, // 0x030: stp  x10, x11, [sp, #64]
  0xA90537ECu, // 0x034: stp  x12, x13, [sp, #80]
  0xA9063FEEu, // 0x038: stp  x14, x15, [sp, #96]
  0xA90747F0u, // 0x03C: stp  x16, x17, [sp, #112]
  0xA90877F2u, // 0x040: stp  x18, x29, [sp, #128]
  0xD5384022u, // 0x044: mrs  x2, elr_el1
  0xD5384003u, // 0x048: mrs  x3, spsr_el1
  0xA9090BFEu, // 0x04C: stp  x30, x2,  [sp, #144]
  0xF90053E3u, // 0x050: str  x3,       [sp, #160]
  0xAD0587E0u, // 0x054: stp  q0,  q1,  [sp, #176]
  0xAD068FE2u, // 0x058: stp  q2,  q3,  [sp, #208]
  0xAD07C7F0u, // 0x05C: stp  q16, q17, [sp, #240]
  0xAD08CFF2u, // 0x060: stp  q18, q19, [sp, #272]
  0xAD09D7F4u, // 0x064: stp  q20, q21, [sp, #304]
  0xAD0ADFF6u, // 0x068: stp  q22, q23, [sp, #336]

  0xAA0003E5u, // 0x06C: mov  x5, x0
  0xAA0203E0u, // 0x070: mov  x0, x2       (arg0 = Elr)
  0xAA0503E2u, // 0x074: mov  x2, x5       (arg2 = Esr; arg1 x1 already = Far)
  0xAA1403E3u, // 0x078: mov  x3, x20      (arg3 = Ctx)
  0xAA1303E4u, // 0x07C: mov  x4, x19      (arg4 = Cpu)
  0x58000610u, // 0x080: ldr  x16, +0x140  (handler_ptr)
  0xD63F0200u, // 0x084: blr  x16

  0xB40002E0u, // 0x088: cbz  x0, +0xE4    (restore_and_forward)
  0xD5184020u, // 0x08C: msr  elr_el1, x0
  0xF94053E3u, // 0x090: ldr  x3, [sp, #160]
  0xD5184003u, // 0x094: msr  spsr_el1, x3
  0xAD4ADFF6u, // 0x098: ldp  q22, q23, [sp, #336]
  0xAD49D7F4u, // 0x09C: ldp  q20, q21, [sp, #304]
  0xAD48CFF2u, // 0x0A0: ldp  q18, q19, [sp, #272]
  0xAD47C7F0u, // 0x0A4: ldp  q16, q17, [sp, #240]
  0xAD468FE2u, // 0x0A8: ldp  q2,  q3,  [sp, #208]
  0xAD4587E0u, // 0x0AC: ldp  q0,  q1,  [sp, #176]
  0xF9404BFEu, // 0x0B0: ldr  x30,      [sp, #144]
  0xA94877F2u, // 0x0B4: ldp  x18, x29, [sp, #128]
  0xA94747F0u, // 0x0B8: ldp  x16, x17, [sp, #112]
  0xA9463FEEu, // 0x0BC: ldp  x14, x15, [sp, #96]
  0xA94537ECu, // 0x0C0: ldp  x12, x13, [sp, #80]
  0xA9442FEAu, // 0x0C4: ldp  x10, x11, [sp, #64]
  0xA94327E8u, // 0x0C8: ldp  x8,  x9,  [sp, #48]
  0xA9421FE6u, // 0x0CC: ldp  x6,  x7,  [sp, #32]
  0xA94117E4u, // 0x0D0: ldp  x4,  x5,  [sp, #16]
  0xA9400FE2u, // 0x0D4: ldp  x2,  x3,  [sp, #0]
  0x910603FFu, // 0x0D8: add  sp, sp, #384
  0xA8C107E0u, // 0x0DC: ldp  x0,  x1,  [sp], #16
  0xD69F03E0u, // 0x0E0: eret

  // restore_and_forward (0x0E4):
  0xF94053E3u, // 0x0E4: ldr  x3, [sp, #160]
  0xD5184003u, // 0x0E8: msr  spsr_el1, x3
  0xF9404FE2u, // 0x0EC: ldr  x2, [sp, #152]
  0xD5184022u, // 0x0F0: msr  elr_el1, x2
  0xAD4ADFF6u, // 0x0F4: ldp  q22, q23, [sp, #336]
  0xAD49D7F4u, // 0x0F8: ldp  q20, q21, [sp, #304]
  0xAD48CFF2u, // 0x0FC: ldp  q18, q19, [sp, #272]
  0xAD47C7F0u, // 0x100: ldp  q16, q17, [sp, #240]
  0xAD468FE2u, // 0x104: ldp  q2,  q3,  [sp, #208]
  0xAD4587E0u, // 0x108: ldp  q0,  q1,  [sp, #176]
  0xF9404BFEu, // 0x10C: ldr  x30,      [sp, #144]
  0xA94877F2u, // 0x110: ldp  x18, x29, [sp, #128]
  0xA94747F0u, // 0x114: ldp  x16, x17, [sp, #112]
  0xA9463FEEu, // 0x118: ldp  x14, x15, [sp, #96]
  0xA94537ECu, // 0x11C: ldp  x12, x13, [sp, #80]
  0xA9442FEAu, // 0x120: ldp  x10, x11, [sp, #64]
  0xA94327E8u, // 0x124: ldp  x8,  x9,  [sp, #48]
  0xA9421FE6u, // 0x128: ldp  x6,  x7,  [sp, #32]
  0xA94117E4u, // 0x12C: ldp  x4,  x5,  [sp, #16]
  0xA9400FE2u, // 0x130: ldp  x2,  x3,  [sp, #0]
  0x910603FFu, // 0x134: add  sp, sp, #384

  // forward_to_uefi (0x138):
  0xA8C107E0u, // 0x138: ldp  x0,  x1,  [sp], #16
  0xD503201Fu, // 0x13C: patched at runtime to: B (OrigVbar + 0x200)
};

static inline CSM_U32 EncodeBranch26(CSM_U64 FromPc, CSM_U64 ToPc, CSM_BOOL *OkOut) {
  CSM_S64 Delta = (CSM_S64)ToPc - (CSM_S64)FromPc;
  CSM_S64 Words = Delta >> 2;
  if ((Delta & 3LL) != 0LL || Words < -33554432LL || Words > 33554431LL) {
    *OkOut = CSM_FALSE;
    return 0xD503201Fu;
  }
  *OkOut = CSM_TRUE;
  return 0x14000000u | ((CSM_U32)Words & 0x03FFFFFFu);
}

static inline void HwTlbiVmalle1(void) {
  __asm__ volatile (
    "dsb ishst\n\t"
    "tlbi vmalle1\n\t"
    "dsb ish\n\t"
    "isb"
    : : : "memory"
  );
}

static inline void HwTlbiVaae1(CSM_U64 ShadowVa) {
  CSM_U64 Arg = (ShadowVa >> 12) & 0x00000FFFFFFFFFFFULL;
  __asm__ volatile (
    "dsb ishst\n\t"
    "tlbi vaae1, %0\n\t"
    "dsb ish\n\t"
    "isb"
    : : "r"(Arg) : "memory"
  );
}

static inline void HwSetTtbr1(CSM_HWMMU_STATE *S, CSM_U64 Val) {
  if (S->LoadedTtbr1 != Val) {
    __asm__ volatile ("msr ttbr1_el1, %0\n\tisb" : : "r"(Val) : "memory");
    S->LoadedTtbr1 = Val;
  }
}

static inline CSM_U64 MakeTtbr1(CSM_U32 Asid, const CSM_U64 *RootL0) {
  return (((CSM_U64)Asid & 0xFFFFULL) << 48) | ((CSM_U64)(CSM_SIZE)RootL0 & 0x0000FFFFFFFFF000ULL);
}

static inline CSM_U64 *AllocGlobalPtPage(CSM_HWMMU_STATE *S) {
  if (S->GlobalUsed >= HWMMU_GLOBAL_POOL_PAGES) {
    return NULL;
  }
  CSM_U64 *Pg = (CSM_U64 *)(S->GlobalPool + ((CSM_SIZE)S->GlobalUsed << 12));
  S->GlobalUsed++;
  CsmZeroMem(Pg, 4096u);
  return Pg;
}

static inline CSM_U64 *AllocLocalPtPage(CSM_HWMMU_STATE *S) {
  if (S->LocalUsed >= HWMMU_LOCAL_POOL_PAGES) {
    return NULL;
  }
  CSM_U64 *Pg = (CSM_U64 *)(S->LocalPool + ((CSM_SIZE)S->LocalUsed << 12));
  S->LocalUsed++;
  CsmZeroMem(Pg, 4096u);
  return Pg;
}

static inline void MarkBloom(CSM_U64 Bloom[4096], CSM_U64 PhysPage) {
  CSM_U32 Idx = (CSM_U32)((PhysPage >> 12) & 0x3FFFFu);
  Bloom[Idx >> 6] |= (1ULL << (Idx & 63u));
}

static inline void MarkBloom2M(CSM_U64 Bloom[4096], CSM_U64 Phys2M) {
  CSM_U32 Word = (CSM_U32)(((Phys2M >> 12) & 0x3FFFFu) >> 6); // 8-word aligned (512 pages)
  for (CSM_U32 k = 0; k < 8u; k++) {
    Bloom[Word + k] = ~0ULL;
  }
}

static inline CSM_BOOL HasCodeIn2M(const CSM_MACHINE *M, CSM_U64 Phys2M) {
  CSM_U64 Bit0 = 0ULL;
  if (!CsmPhysToCodeBit(M, Phys2M, &Bit0)) {
    return CSM_TRUE;
  }
  if ((Bit0 & 511ULL) != 0ULL || (Bit0 + 512ULL) > M->CodePageCount) {
    return CSM_TRUE;
  }
  const CSM_U64 *Words = (const CSM_U64 *)(M->CodePageBmp + (Bit0 >> 3));
  for (CSM_U32 k = 0; k < 8u; k++) {
    if (__atomic_load_n(&Words[k], __ATOMIC_ACQUIRE) != 0ULL) {
      return CSM_TRUE;
    }
  }
  return CSM_FALSE;
}

static inline CSM_BOOL TestBloom(const CSM_U64 Bloom[4096], CSM_U64 PhysPage) {
  CSM_U32 Idx = (CSM_U32)((PhysPage >> 12) & 0x3FFFFu);
  return ((Bloom[Idx >> 6] & (1ULL << (Idx & 63u))) != 0ULL);
}

// Clear all local/user/non-global shadow mappings & advance rolling 16-bit ASID.
// Keeps GlobalPool (PTE.G == 1 kernel mappings with nG=0) 100% intact & hot in HW TLB!
static void HwMmuResetLocal(CSM_HWMMU_STATE *S) {
  // 1. Clear any non-global leaves (e.g. win32k session space) inside KernL0[0..255]
  for (CSM_U32 i = 0; i < S->NonGlobalKernCount; i++) {
    *S->NonGlobalKernPtes[i] = 0ULL;
  }
  S->NonGlobalKernCount = 0u;

  // 2. Clear only the touched L0 slots in KernL0[256..511]
  for (CSM_U32 w = 0; w < 4u; w++) {
    CSM_U64 M = S->KernLowL0Mask[w];
    if (M == 0ULL) continue;
    S->KernLowL0Mask[w] = 0ULL;
    CSM_U32 Base = 256u + w * 64u;
    while (M != 0ULL) {
      CSM_U32 Bit = (CSM_U32)__builtin_ctzll(M);
      S->KernL0[Base + Bit] = 0ULL;
      M &= (M - 1ULL);
    }
  }

  // 3. Clear only the touched L0 slots in UserL0[0..511]
  for (CSM_U32 w = 0; w < 8u; w++) {
    CSM_U64 M = S->UserL0Mask[w];
    if (M == 0ULL) continue;
    S->UserL0Mask[w] = 0ULL;
    CSM_U32 Base = w * 64u;
    while (M != 0ULL) {
      CSM_U32 Bit = (CSM_U32)__builtin_ctzll(M);
      S->UserL0[Base + Bit] = 0ULL;
      M &= (M - 1ULL);
    }
  }

  // 4. O(1) Local pool reset (pages are zeroed lazily on allocation!)
  S->LocalUsed = 0u;
  if (S->LocalWrittenAny) {
    CsmZeroMem(S->LocalWrittenBloom, sizeof(S->LocalWrittenBloom));
    S->LocalWrittenAny = CSM_FALSE;
  }

  // 5. Advance rolling ASID pair (zero TLBI until 16-bit ASID wraps every ~32K CR3 switches!)
  if (S->KernAsid + 2u >= S->AsidMax) {
    S->KernAsid        = 1u;
    S->UserAsid        = 2u;
    S->HasGlobalMapped = CSM_FALSE;
    HwTlbiVmalle1();
    S->LoadedTtbr1     = 0ULL;
  } else {
    S->KernAsid += 2u;
    S->UserAsid += 2u;
    __asm__ volatile ("dsb ishst" : : : "memory");
  }
  S->StatFlushNonGlobal++;
}

// Clear BOTH Global and Local shadow trees (O(dirty) bitmask clear; O(1) ASID bump when no nG=0 global PTEs!).
static void HwMmuResetAll(CSM_HWMMU_STATE *S) {
  for (CSM_U32 w = 0; w < 4u; w++) {
    CSM_U64 M = S->KernHighL0Mask[w];
    if (M != 0ULL) {
      S->KernHighL0Mask[w] = 0ULL;
      CSM_U32 Base = w * 64u;
      while (M != 0ULL) {
        CSM_U32 Bit = (CSM_U32)__builtin_ctzll(M);
        S->KernL0[Base + Bit] = 0ULL;
        M &= (M - 1ULL);
      }
    }
    M = S->KernLowL0Mask[w];
    if (M != 0ULL) {
      S->KernLowL0Mask[w] = 0ULL;
      CSM_U32 Base = 256u + w * 64u;
      while (M != 0ULL) {
        CSM_U32 Bit = (CSM_U32)__builtin_ctzll(M);
        S->KernL0[Base + Bit] = 0ULL;
        M &= (M - 1ULL);
      }
    }
  }
  for (CSM_U32 w = 0; w < 8u; w++) {
    CSM_U64 M = S->UserL0Mask[w];
    if (M == 0ULL) continue;
    S->UserL0Mask[w] = 0ULL;
    CSM_U32 Base = w * 64u;
    while (M != 0ULL) {
      CSM_U32 Bit = (CSM_U32)__builtin_ctzll(M);
      S->UserL0[Base + Bit] = 0ULL;
      M &= (M - 1ULL);
    }
  }
  if (S->GlobalWrittenAny) {
    CsmZeroMem(S->GlobalWrittenBloom, sizeof(S->GlobalWrittenBloom));
    S->GlobalWrittenAny = CSM_FALSE;
  }
  if (S->LocalWrittenAny) {
    CsmZeroMem(S->LocalWrittenBloom, sizeof(S->LocalWrittenBloom));
    S->LocalWrittenAny = CSM_FALSE;
  }
  S->GlobalUsed         = 0u;
  S->LocalUsed          = 0u;
  S->NonGlobalKernCount = 0u;

  if (S->HasGlobalMapped || S->KernAsid + 2u >= S->AsidMax) {
    S->KernAsid        = 1u;
    S->UserAsid        = 2u;
    S->HasGlobalMapped = CSM_FALSE;
    HwTlbiVmalle1();
    S->LoadedTtbr1     = 0ULL; // Force reload before next JIT entry
  } else {
    // Zero nG=0 global PTEs active (e.g. CR4.PGE==0 in bootmgr/winload/early ntoskrnl):
    // Rolling 16-bit ASID bump invalidates 100% of shadow mappings with ZERO TLBI!
    S->KernAsid += 2u;
    S->UserAsid += 2u;
    __asm__ volatile ("dsb ishst" : : : "memory");
  }
  S->StatFlushAll++;
}

// Install a native ARM64 2 MiB L2 Block descriptor into TTBR1 shadow tree.
// Returns TRUE if installed/upgraded, FALSE if L2 slot is already split or pool full.
static CSM_BOOL HwMmuInstallBlock2M(CSM_HWMMU_STATE *S, CSM_U64 Shadow2M,
                                    CSM_U64 HostPa2M, CSM_U64 Phys2M,
                                    CSM_BOOL IsUserRoot, CSM_BOOL IsGlobalKern,
                                    CSM_BOOL Writable, CSM_BOOL Is1GPage,
                                    CSM_BOOL *PoolFullOut) {
  *PoolFullOut = CSM_FALSE;
  CSM_U32 I0 = (CSM_U32)((Shadow2M >> 39) & 0x1FFu);
  CSM_U32 I1 = (CSM_U32)((Shadow2M >> 30) & 0x1FFu);
  CSM_U32 I2 = (CSM_U32)((Shadow2M >> 21) & 0x1FFu);

  CSM_BOOL UseGlobalPool = (!IsUserRoot && I0 < 256u);
  CSM_U64 *L0 = IsUserRoot ? S->UserL0 : S->KernL0;

  if (UseGlobalPool && !IsGlobalKern && S->NonGlobalKernCount >= HWMMU_NONGLOBAL_KERN_MAX) {
    *PoolFullOut = CSM_TRUE;
    return CSM_FALSE;
  }

  CSM_U64 *L1;
  if ((L0[I0] & 3ULL) == 3ULL) {
    L1 = (CSM_U64 *)(CSM_SIZE)(L0[I0] & 0x0000FFFFFFFFF000ULL);
  } else {
    L1 = UseGlobalPool ? AllocGlobalPtPage(S) : AllocLocalPtPage(S);
    if (!L1) { *PoolFullOut = CSM_TRUE; return CSM_FALSE; }
    L0[I0] = ((CSM_U64)(CSM_SIZE)L1 & 0x0000FFFFFFFFF000ULL) | 0x3ULL;
    if (IsUserRoot) {
      S->UserL0Mask[I0 >> 6] |= (1ULL << (I0 & 63u));
    } else if (I0 >= 256u) {
      CSM_U32 Lo = I0 - 256u;
      S->KernLowL0Mask[Lo >> 6] |= (1ULL << (Lo & 63u));
    } else {
      S->KernHighL0Mask[I0 >> 6] |= (1ULL << (I0 & 63u));
    }
  }

  CSM_U64 *L2;
  if ((L1[I1] & 3ULL) == 3ULL) {
    L2 = (CSM_U64 *)(CSM_SIZE)(L1[I1] & 0x0000FFFFFFFFF000ULL);
  } else {
    L2 = UseGlobalPool ? AllocGlobalPtPage(S) : AllocLocalPtPage(S);
    if (!L2) { *PoolFullOut = CSM_TRUE; return CSM_FALSE; }
    L1[I1] = ((CSM_U64)(CSM_SIZE)L2 & 0x0000FFFFFFFFF000ULL) | 0x3ULL;
  }

  CSM_U64 OldD2 = L2[I2];
  if ((OldD2 & 3ULL) == 3ULL) {
    // Already split into an L3 4 KiB table — fall back to 4 KiB leaf install
    return CSM_FALSE;
  }

  CSM_U64 ApBits = Writable ? 0ULL : (2ULL << 6);
  CSM_U64 NgBit  = IsGlobalKern ? 0ULL : (1ULL << 11);
  CSM_U64 NewBlk = (HostPa2M & 0x0000FFFFFFE00000ULL) |
                   ((Is1GPage ? 1ULL : 0ULL) << 56) | // SW bit 56: 1 GiB huge page
                   (1ULL << 55) |                     // SW bit 55: 2 MiB+ large page
                   (1ULL << 54) |                     // UXN = 1
                   (1ULL << 53) |                     // PXN = 1
                   NgBit |
                   (1ULL << 10) |                     // AF = 1
                   (3ULL << 8) |                      // SH = Inner Shareable
                   ApBits |
                   ((CSM_U64)S->AttrIdxWb << 2) |
                   0x1ULL;                            // Valid 2 MiB L2 Block descriptor

  if (IsGlobalKern) {
    S->HasGlobalMapped = CSM_TRUE;
  }
  if (UseGlobalPool && !IsGlobalKern && OldD2 == 0ULL) {
    S->NonGlobalKernPtes[S->NonGlobalKernCount++] = &L2[I2];
  }
  if (Writable) {
    if (UseGlobalPool) { MarkBloom2M(S->GlobalWrittenBloom, Phys2M); S->GlobalWrittenAny = CSM_TRUE; }
    else               { MarkBloom2M(S->LocalWrittenBloom, Phys2M);  S->LocalWrittenAny  = CSM_TRUE; }
  }

  L2[I2] = NewBlk;
  if ((OldD2 & 1ULL) != 0ULL) {
    HwTlbiVaae1(Shadow2M);
  } else {
    __asm__ volatile ("dsb ishst" : : : "memory");
  }
  S->StatSuperFills++;
  return CSM_TRUE;
}

// Install a 4 KiB ARM64 Stage-1 leaf descriptor into TTBR1 shadow tree.
// Returns TRUE on success (and optionally outputs L3 table pointer for batched sibling prefills).
static CSM_BOOL HwMmuInstallLeaf(CSM_HWMMU_STATE *S, CSM_U64 ShadowVa,
                                 CSM_U64 HostPa, CSM_U64 GuestPhysPage,
                                 CSM_BOOL IsUserRoot, CSM_BOOL IsGlobalKern,
                                 CSM_BOOL Writable, CSM_BOOL IsLargePage, CSM_BOOL Is1GPage,
                                 CSM_U64 **L3Out) {
  CSM_U32 I0 = (CSM_U32)((ShadowVa >> 39) & 0x1FFu);
  CSM_U32 I1 = (CSM_U32)((ShadowVa >> 30) & 0x1FFu);
  CSM_U32 I2 = (CSM_U32)((ShadowVa >> 21) & 0x1FFu);
  CSM_U32 I3 = (CSM_U32)((ShadowVa >> 12) & 0x1FFu);

  CSM_BOOL UseGlobalPool = (!IsUserRoot && I0 < 256u);
  CSM_U64 *L0 = IsUserRoot ? S->UserL0 : S->KernL0;

  if (UseGlobalPool && !IsGlobalKern && S->NonGlobalKernCount >= HWMMU_NONGLOBAL_KERN_MAX) {
    return CSM_FALSE;
  }

  CSM_U64 *L1;
  if ((L0[I0] & 3ULL) == 3ULL) {
    L1 = (CSM_U64 *)(CSM_SIZE)(L0[I0] & 0x0000FFFFFFFFF000ULL);
  } else {
    L1 = UseGlobalPool ? AllocGlobalPtPage(S) : AllocLocalPtPage(S);
    if (!L1) return CSM_FALSE;
    L0[I0] = ((CSM_U64)(CSM_SIZE)L1 & 0x0000FFFFFFFFF000ULL) | 0x3ULL;
    if (IsUserRoot) {
      S->UserL0Mask[I0 >> 6] |= (1ULL << (I0 & 63u));
    } else if (I0 >= 256u) {
      CSM_U32 Lo = I0 - 256u;
      S->KernLowL0Mask[Lo >> 6] |= (1ULL << (Lo & 63u));
    } else {
      S->KernHighL0Mask[I0 >> 6] |= (1ULL << (I0 & 63u));
    }
  }

  CSM_U64 *L2;
  if ((L1[I1] & 3ULL) == 3ULL) {
    L2 = (CSM_U64 *)(CSM_SIZE)(L1[I1] & 0x0000FFFFFFFFF000ULL);
  } else {
    L2 = UseGlobalPool ? AllocGlobalPtPage(S) : AllocLocalPtPage(S);
    if (!L2) return CSM_FALSE;
    L1[I1] = ((CSM_U64)(CSM_SIZE)L2 & 0x0000FFFFFFFFF000ULL) | 0x3ULL;
  }

  CSM_U64 *L3;
  if ((L2[I2] & 3ULL) == 3ULL) {
    L3 = (CSM_U64 *)(CSM_SIZE)(L2[I2] & 0x0000FFFFFFFFF000ULL);
  } else {
    CSM_BOOL WasBlk = ((L2[I2] & 3ULL) == 1ULL);
    L3 = UseGlobalPool ? AllocGlobalPtPage(S) : AllocLocalPtPage(S);
    if (!L3) return CSM_FALSE;
    if (WasBlk) {
      // ARMv8 Break-Before-Make: replace 2 MiB block with L3 table cleanly
      L2[I2] = 0ULL;
      HwTlbiVaae1(ShadowVa & ~0x1FFFFFULL);
    }
    L2[I2] = ((CSM_U64)(CSM_SIZE)L3 & 0x0000FFFFFFFFF000ULL) | 0x3ULL;
  }
  if (Is1GPage) {
    L2[I2] |= (1ULL << 56); // SW bit 56 (IGNORED in Stage-1 Table desc): contains split 1 GiB leaves
  } else if (IsLargePage) {
    L2[I2] |= (1ULL << 55); // SW bit 55 (IGNORED in Stage-1 Table desc): contains split 2 MiB leaves
  }

  CSM_U64 OldPte = L3[I3];
  CSM_U64 ApBits = Writable ? 0ULL : (2ULL << 6);   // AP[2:1] = 00 (EL1 RW) or 10 (EL1 RO)
  CSM_U64 NgBit  = IsGlobalKern ? 0ULL : (1ULL << 11);
  CSM_U64 NewPte = (HostPa & 0x0000FFFFFFFFF000ULL) |
                   ((Is1GPage ? 1ULL : 0ULL) << 56) |    // SW bit 56: originated from x86 1GiB huge page
                   ((IsLargePage ? 1ULL : 0ULL) << 55) | // SW bit 55: originated from x86 2MiB/1GiB large page
                   (1ULL << 54) |                        // UXN = 1
                   (1ULL << 53) |                   // PXN = 1
                   NgBit |
                   (1ULL << 10) |                   // AF = 1
                   (3ULL << 8) |                    // SH = Inner Shareable
                   ApBits |
                   ((CSM_U64)S->AttrIdxWb << 2) |
                   0x3ULL;                          // Valid 4 KiB page

  if (IsGlobalKern) {
    S->HasGlobalMapped = CSM_TRUE;
  }
  if (UseGlobalPool && !IsGlobalKern && OldPte == 0ULL) {
    S->NonGlobalKernPtes[S->NonGlobalKernCount++] = &L3[I3];
  }
  if (Writable && GuestPhysPage != ~0ULL) {
    if (UseGlobalPool) {
      MarkBloom(S->GlobalWrittenBloom, GuestPhysPage);
      S->GlobalWrittenAny = CSM_TRUE;
    } else {
      MarkBloom(S->LocalWrittenBloom, GuestPhysPage);
      S->LocalWrittenAny = CSM_TRUE;
    }
  }

  L3[I3] = NewPte;
  if (L3Out) {
    *L3Out = L3;
  }
  if ((OldPte & 1ULL) != 0ULL) {
    // Upgrading existing valid RO entry -> RW (Dirty bit promotion): shoot down local TLB line
    HwTlbiVaae1(ShadowVa);
  } else {
    // Invalid -> valid translation fault: ARMv8 guarantees invalid PTEs are never cached in TLB!
    __asm__ volatile ("dsb ishst" : : : "memory");
  }
  return CSM_TRUE;
}

// Side-effect-free guest x86/x86_64 page-table walk + demand shadow-PTE fill!
// NEVER sets Cpu->ExcPending or Cpu->Cr2; returns FALSE on any fault/MMIO/SMC so
// the caller redirects cleanly to the instruction's BailStub -> CsmCpuStepOne().
static CSM_BOOL HwMmuDemandFill(CSM_HWMMU_STATE *S, CSM_CPU_STATE *Cpu,
                                CSM_U64 ShadowVa, CSM_BOOL IsWrite) {
  CSM_MACHINE *M = S->Machine;
  CSM_U64 GuestVa = ShadowVa - HWMMU_SHADOW_OFFSET;
  CSM_U64 ShadowPage = ShadowVa & ~0xFFFULL;

  // Never map seam/boundary guard pages (protects cross-boundary unaligned wraparound!)
  if (ShadowPage == 0xFFFFFFFFFFFFF000ULL || ShadowPage == 0xFFFF7FFFFFFFF000ULL) {
    return CSM_FALSE;
  }

  CSM_BOOL Is64     = ((Cpu->ModeFlags & (CSM_MODE_PE | CSM_MODE_LMA | CSM_MODE_CS64)) ==
                       (CSM_MODE_PE | CSM_MODE_LMA | CSM_MODE_CS64));
  CSM_BOOL PagingOn = ((Cpu->ModeFlags & CSM_MODE_PG) != 0u);
  CSM_BOOL Cpl3     = (Cpu->Cpl == 3u);
  CSM_BOOL Cr0Wp    = ((Cpu->Cr0 & X86_CR0_WP) != 0ULL);
  CSM_BOOL Cr4Pge   = ((Cpu->Cr4 & X86_CR4_PGE) != 0ULL);

  CSM_U64  PhysPage  = 0ULL;
  CSM_BOOL CanWrite  = CSM_TRUE;
  CSM_BOOL IsGlobal  = CSM_FALSE;
  CSM_BOOL IsDirty   = CSM_TRUE;
  CSM_BOOL IsLarge   = CSM_FALSE;
  CSM_BOOL Is1GPage  = CSM_FALSE;

  // Context for zero-walk batched 16-page (64 KiB) sibling shadow-PTE prefills!
  const CSM_U64 *PrefillPt64       = NULL;
  CSM_BOOL       PrefillUpperUser  = CSM_FALSE;
  CSM_BOOL       PrefillUpperWrite = CSM_FALSE;

  // Deferred atomic A/D CAS updates (applied ONLY once every permission/RAM/SMC check passes!)
  CSM_U64 *Ad64Ptrs[4];
  CSM_U64  Ad64Vals[4];
  CSM_U64  Ad64Bits[4];
  CSM_U32  Ad64Count = 0u;
  CSM_U32 *Ad32Ptrs[2];
  CSM_U32  Ad32Vals[2];
  CSM_U32  Ad32Bits[2];
  CSM_U32  Ad32Count = 0u;

  if (!PagingOn) {
    if (Is64 || !Cpu->A20Enabled) {
      return CSM_FALSE;
    }
    if (GuestVa >= 0xFFFFF000ULL) {
      return CSM_FALSE; // Guard 32-bit 4 GiB wraparound
    }
    PhysPage = GuestVa & 0xFFFFF000ULL;
    CanWrite = CSM_TRUE;
    IsGlobal = CSM_FALSE;
    IsDirty  = CSM_TRUE;
  } else if ((Cpu->ModeFlags & CSM_MODE_LMA) != 0u) {
    // 64-bit 4-level Long Mode paging
    if (Is64) {
      if ((CSM_U64)((CSM_S64)(GuestVa << 16) >> 16) != GuestVa) {
        return CSM_FALSE; // Non-canonical -> bail to #GP(0)
      }
      if (Cpl3 && (GuestVa >> 47) != 0ULL) {
        return CSM_FALSE;
      }
    } else {
      if (GuestVa >= 0xFFFFF000ULL) {
        return CSM_FALSE;
      }
    }

    CSM_U64 Pml4Phys = Cpu->Cr3 & 0x000FFFFFFFFFF000ULL;
    CSM_U8 *Pml4Pg   = CsmPhysGetRamPagePtr(M, Pml4Phys);
    if (!Pml4Pg) return CSM_FALSE;
    CSM_U64 *Pml4Ep = (CSM_U64 *)(Pml4Pg + (((GuestVa >> 39) & 0x1FFu) << 3));
    CSM_U64  Pml4e  = __atomic_load_n(Pml4Ep, __ATOMIC_ACQUIRE);
    if (!(Pml4e & 1ULL) || (Pml4e & (1ULL << 7))) return CSM_FALSE;
    CSM_BOOL EffUser  = ((Pml4e & 4ULL) != 0ULL);
    CSM_BOOL EffWrite = ((Pml4e & 2ULL) != 0ULL);
    if (Cpl3 && !EffUser) return CSM_FALSE;
    if (!(Pml4e & (1ULL << 5))) { Ad64Ptrs[Ad64Count] = Pml4Ep; Ad64Vals[Ad64Count] = Pml4e; Ad64Bits[Ad64Count] = (1ULL << 5); Ad64Count++; }

    CSM_U8 *PdptPg = CsmPhysGetRamPagePtr(M, Pml4e & 0x000FFFFFFFFFF000ULL);
    if (!PdptPg) return CSM_FALSE;
    CSM_U64 *PdptEp = (CSM_U64 *)(PdptPg + (((GuestVa >> 30) & 0x1FFu) << 3));
    CSM_U64  Pdpte  = __atomic_load_n(PdptEp, __ATOMIC_ACQUIRE);
    if (!(Pdpte & 1ULL)) return CSM_FALSE;
    EffUser  &= ((Pdpte & 4ULL) != 0ULL);
    EffWrite &= ((Pdpte & 2ULL) != 0ULL);
    if (Cpl3 && !EffUser) return CSM_FALSE;
    if (Pdpte & (1ULL << 7)) {
      // 1 GiB huge page
      PhysPage   = (Pdpte & 0x000FFFFFC0000000ULL) | (GuestVa & 0x3FFFF000ULL);
      IsGlobal   = Cr4Pge && ((Pdpte & (1ULL << 8)) != 0ULL);
      IsDirty    = ((Pdpte & (1ULL << 6)) != 0ULL);
      IsLarge    = CSM_TRUE;
      Is1GPage   = CSM_TRUE;
      CSM_U64 Need = (1ULL << 5) | (IsWrite ? (1ULL << 6) : 0ULL);
      if ((Pdpte & Need) != Need) { Ad64Ptrs[Ad64Count] = PdptEp; Ad64Vals[Ad64Count] = Pdpte; Ad64Bits[Ad64Count] = Need; Ad64Count++; }
    } else {
      if (!(Pdpte & (1ULL << 5))) { Ad64Ptrs[Ad64Count] = PdptEp; Ad64Vals[Ad64Count] = Pdpte; Ad64Bits[Ad64Count] = (1ULL << 5); Ad64Count++; }
      CSM_U8 *PdPg = CsmPhysGetRamPagePtr(M, Pdpte & 0x000FFFFFFFFFF000ULL);
      if (!PdPg) return CSM_FALSE;
      CSM_U64 *PdEp = (CSM_U64 *)(PdPg + (((GuestVa >> 21) & 0x1FFu) << 3));
      CSM_U64  Pde  = __atomic_load_n(PdEp, __ATOMIC_ACQUIRE);
      if (!(Pde & 1ULL)) return CSM_FALSE;
      EffUser  &= ((Pde & 4ULL) != 0ULL);
      EffWrite &= ((Pde & 2ULL) != 0ULL);
      if (Cpl3 && !EffUser) return CSM_FALSE;
      if (Pde & (1ULL << 7)) {
        // 2 MiB large page
        PhysPage   = (Pde & 0x000FFFFFFFE00000ULL) | (GuestVa & 0x1FF000ULL);
        IsGlobal   = Cr4Pge && ((Pde & (1ULL << 8)) != 0ULL);
        IsDirty    = ((Pde & (1ULL << 6)) != 0ULL);
        IsLarge    = CSM_TRUE;
        CSM_U64 Need = (1ULL << 5) | (IsWrite ? (1ULL << 6) : 0ULL);
        if ((Pde & Need) != Need) { Ad64Ptrs[Ad64Count] = PdEp; Ad64Vals[Ad64Count] = Pde; Ad64Bits[Ad64Count] = Need; Ad64Count++; }
      } else {
        if (!(Pde & (1ULL << 5))) { Ad64Ptrs[Ad64Count] = PdEp; Ad64Vals[Ad64Count] = Pde; Ad64Bits[Ad64Count] = (1ULL << 5); Ad64Count++; }
        CSM_U8 *PtPg = CsmPhysGetRamPagePtr(M, Pde & 0x000FFFFFFFFFF000ULL);
        if (!PtPg) return CSM_FALSE;
        PrefillPt64       = (const CSM_U64 *)PtPg;
        PrefillUpperUser  = EffUser;
        PrefillUpperWrite = EffWrite;
        CSM_U64 *PtEp = (CSM_U64 *)(PtPg + (((GuestVa >> 12) & 0x1FFu) << 3));
        CSM_U64  Pte  = __atomic_load_n(PtEp, __ATOMIC_ACQUIRE);
        if (!(Pte & 1ULL)) return CSM_FALSE;
        EffUser  &= ((Pte & 4ULL) != 0ULL);
        EffWrite &= ((Pte & 2ULL) != 0ULL);
        if (Cpl3 && !EffUser) return CSM_FALSE;
        PhysPage   = Pte & 0x000FFFFFFFFFF000ULL;
        IsGlobal   = Cr4Pge && ((Pte & (1ULL << 8)) != 0ULL);
        IsDirty    = ((Pte & (1ULL << 6)) != 0ULL);
        CSM_U64 Need = (1ULL << 5) | (IsWrite ? (1ULL << 6) : 0ULL);
        if ((Pte & Need) != Need) { Ad64Ptrs[Ad64Count] = PtEp; Ad64Vals[Ad64Count] = Pte; Ad64Bits[Ad64Count] = Need; Ad64Count++; }
      }
    }
    CanWrite = EffWrite || (!Cpl3 && !Cr0Wp);
    if (IsWrite && !CanWrite) return CSM_FALSE;
  } else if ((Cpu->Cr4 & X86_CR4_PAE) != 0ULL) {
    // 32-bit PAE paging (Windows XP SP3 x86!)
    if (GuestVa >= 0xFFFFF000ULL) return CSM_FALSE;
    CSM_U64 PdptPhys = Cpu->Cr3 & 0xFFFFFFE0ULL;
    CSM_U8 *PdptPg   = CsmPhysGetRamPagePtr(M, PdptPhys & ~0xFFFULL);
    if (!PdptPg) return CSM_FALSE;
    CSM_U64 Pdpte = __atomic_load_n(
        (CSM_U64 *)(PdptPg + (PdptPhys & 0xFFFULL) + (((GuestVa >> 30) & 3u) << 3)),
        __ATOMIC_ACQUIRE);
    if (!(Pdpte & 1ULL)) return CSM_FALSE;

    CSM_U8 *PdPg = CsmPhysGetRamPagePtr(M, Pdpte & 0x000FFFFFFFFFF000ULL);
    if (!PdPg) return CSM_FALSE;
    CSM_U64 *PdEp = (CSM_U64 *)(PdPg + (((GuestVa >> 21) & 0x1FFu) << 3));
    CSM_U64  Pde  = __atomic_load_n(PdEp, __ATOMIC_ACQUIRE);
    if (!(Pde & 1ULL)) return CSM_FALSE;
    CSM_BOOL EffUser  = ((Pde & 4ULL) != 0ULL);
    CSM_BOOL EffWrite = ((Pde & 2ULL) != 0ULL);
    if (Cpl3 && !EffUser) return CSM_FALSE;
    if (Pde & (1ULL << 7)) {
      PhysPage = (Pde & 0x000FFFFFFFE00000ULL) | (GuestVa & 0x1FF000ULL);
      IsGlobal = Cr4Pge && ((Pde & (1ULL << 8)) != 0ULL);
      IsDirty  = ((Pde & (1ULL << 6)) != 0ULL);
      IsLarge  = CSM_TRUE;
      CSM_U64 Need = (1ULL << 5) | (IsWrite ? (1ULL << 6) : 0ULL);
      if ((Pde & Need) != Need) { Ad64Ptrs[Ad64Count] = PdEp; Ad64Vals[Ad64Count] = Pde; Ad64Bits[Ad64Count] = Need; Ad64Count++; }
    } else {
      if (!(Pde & (1ULL << 5))) { Ad64Ptrs[Ad64Count] = PdEp; Ad64Vals[Ad64Count] = Pde; Ad64Bits[Ad64Count] = (1ULL << 5); Ad64Count++; }
      CSM_U8 *PtPg = CsmPhysGetRamPagePtr(M, Pde & 0x000FFFFFFFFFF000ULL);
      if (!PtPg) return CSM_FALSE;
      PrefillPt64       = (const CSM_U64 *)PtPg;
      PrefillUpperUser  = EffUser;
      PrefillUpperWrite = EffWrite;
      CSM_U64 *PtEp = (CSM_U64 *)(PtPg + (((GuestVa >> 12) & 0x1FFu) << 3));
      CSM_U64  Pte  = __atomic_load_n(PtEp, __ATOMIC_ACQUIRE);
      if (!(Pte & 1ULL)) return CSM_FALSE;
      EffUser  &= ((Pte & 4ULL) != 0ULL);
      EffWrite &= ((Pte & 2ULL) != 0ULL);
      if (Cpl3 && !EffUser) return CSM_FALSE;
      PhysPage = Pte & 0x000FFFFFFFFFF000ULL;
      IsGlobal = Cr4Pge && ((Pte & (1ULL << 8)) != 0ULL);
      IsDirty  = ((Pte & (1ULL << 6)) != 0ULL);
      CSM_U64 Need = (1ULL << 5) | (IsWrite ? (1ULL << 6) : 0ULL);
      if ((Pte & Need) != Need) { Ad64Ptrs[Ad64Count] = PtEp; Ad64Vals[Ad64Count] = Pte; Ad64Bits[Ad64Count] = Need; Ad64Count++; }
    }
    CanWrite = EffWrite || (!Cpl3 && !Cr0Wp);
    if (IsWrite && !CanWrite) return CSM_FALSE;
  } else {
    // 32-bit Legacy non-PAE paging
    if (GuestVa >= 0xFFFFF000ULL) return CSM_FALSE;
    CSM_U8 *PdPg = CsmPhysGetRamPagePtr(M, Cpu->Cr3 & 0xFFFFF000ULL);
    if (!PdPg) return CSM_FALSE;
    CSM_U32 *PdEp = (CSM_U32 *)(PdPg + (((GuestVa >> 22) & 0x3FFu) << 2));
    CSM_U32  Pde  = __atomic_load_n(PdEp, __ATOMIC_ACQUIRE);
    if (!(Pde & 1u)) return CSM_FALSE;
    CSM_BOOL EffUser  = ((Pde & 4u) != 0u);
    CSM_BOOL EffWrite = ((Pde & 2u) != 0u);
    if (Cpl3 && !EffUser) return CSM_FALSE;
    if ((Cpu->Cr4 & X86_CR4_PSE) && (Pde & (1u << 7))) {
      PhysPage = (CSM_U64)(Pde & 0xFFC00000u) | (GuestVa & 0x3FF000ULL);
      IsGlobal = Cr4Pge && ((Pde & (1u << 8)) != 0u);
      IsDirty  = ((Pde & (1u << 6)) != 0u);
      IsLarge  = CSM_TRUE;
      CSM_U32 Need = (1u << 5) | (IsWrite ? (1u << 6) : 0u);
      if ((Pde & Need) != Need) { Ad32Ptrs[Ad32Count] = PdEp; Ad32Vals[Ad32Count] = Pde; Ad32Bits[Ad32Count] = Need; Ad32Count++; }
    } else {
      if (!(Pde & (1u << 5))) { Ad32Ptrs[Ad32Count] = PdEp; Ad32Vals[Ad32Count] = Pde; Ad32Bits[Ad32Count] = (1u << 5); Ad32Count++; }
      CSM_U8 *PtPg = CsmPhysGetRamPagePtr(M, (CSM_U64)(Pde & 0xFFFFF000u));
      if (!PtPg) return CSM_FALSE;
      CSM_U32 *PtEp = (CSM_U32 *)(PtPg + (((GuestVa >> 12) & 0x3FFu) << 2));
      CSM_U32  Pte  = __atomic_load_n(PtEp, __ATOMIC_ACQUIRE);
      if (!(Pte & 1u)) return CSM_FALSE;
      EffUser  &= ((Pte & 4u) != 0u);
      EffWrite &= ((Pte & 2u) != 0u);
      if (Cpl3 && !EffUser) return CSM_FALSE;
      PhysPage = (CSM_U64)(Pte & 0xFFFFF000u);
      IsGlobal = Cr4Pge && ((Pte & (1u << 8)) != 0u);
      IsDirty  = ((Pte & (1u << 6)) != 0u);
      CSM_U32 Need = (1u << 5) | (IsWrite ? (1u << 6) : 0u);
      if ((Pte & Need) != Need) { Ad32Ptrs[Ad32Count] = PtEp; Ad32Vals[Ad32Count] = Pte; Ad32Bits[Ad32Count] = Need; Ad32Count++; }
    }
    CanWrite = EffWrite || (!Cpl3 && !Cr0Wp);
    if (IsWrite && !CanWrite) return CSM_FALSE;
  }

  // Resolve guest PhysPage -> host DRAM / VBE LFB physical address (MMIO returns FALSE -> bail!)
  CSM_U8  *HostPtr = CsmPhysGetRamPagePtr(M, PhysPage);
  CSM_BOOL IsLfb   = CSM_FALSE;
  if (!HostPtr && M->Vram != NULL &&
      PhysPage >= CSM_GPA_LFB_BASE &&
      PhysPage + 4096ULL <= (CSM_GPA_LFB_BASE + CSM_GPA_LFB_SIZE)) {
    HostPtr = M->Vram + (PhysPage - CSM_GPA_LFB_BASE);
    IsLfb   = CSM_TRUE;
  }
  if (!HostPtr) {
    return CSM_FALSE; // MMIO (LAPIC, IOAPIC, VGA legacy, AHCI, PCI) -> bail to interpreter!
  }

  CSM_BOOL IsCode = (!IsLfb) && CsmIsCodePage(M, PhysPage);
  if (IsWrite && IsCode) {
    return CSM_FALSE; // Self-modifying code store -> bail so CsmSmcNotifyWrite invalidates cleanly!
  }

  // All architectural checks passed: atomically commit x86 PTE A/D bits via CAS!
  // If another vCPU concurrently changed any PTE, bail cleanly so the interpreter re-walks.
  for (CSM_U32 i = 0; i < Ad64Count; i++) {
    CSM_U64 Exp = Ad64Vals[i];
    if (!__atomic_compare_exchange_n(Ad64Ptrs[i], &Exp, Exp | Ad64Bits[i],
                                     CSM_FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
      return CSM_FALSE;
    }
    if ((Ad64Bits[i] & (1ULL << 6)) != 0ULL) {
      IsDirty = CSM_TRUE;
    }
  }
  for (CSM_U32 i = 0; i < Ad32Count; i++) {
    CSM_U32 Exp = Ad32Vals[i];
    if (!__atomic_compare_exchange_n(Ad32Ptrs[i], &Exp, Exp | Ad32Bits[i],
                                     CSM_FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
      return CSM_FALSE;
    }
    if ((Ad32Bits[i] & (1u << 6)) != 0u) {
      IsDirty = CSM_TRUE;
    }
  }

  if (IsLfb && !M->Vga.LfbTlbMapped) {
    M->Vga.LfbTlbMapped = CSM_TRUE;
  }

  // Map RW only if writable, not a code page, and Dirty bit is already set (or this is a write)!
  CSM_BOOL MapWritable  = CanWrite && !IsCode && (IsDirty || IsWrite);
  // Global nG=0 ONLY for 64-bit upper-half kernel pages (L0[0..255] — strictly unreachable from CPL=3!)
  CSM_BOOL IsGlobalKern = (!Cpl3 && Is64 && PagingOn && IsGlobal && GuestVa >= 0xFFFF800000000000ULL);
  CSM_U64  HostPa       = (CSM_U64)(CSM_SIZE)HostPtr;
  CSM_U64  TrackPhys    = IsLfb ? ~0ULL : PhysPage;

  // Fast-path: install native ARM64 2 MiB L2 superpage for x86 2 MiB / 1 GiB large pages
  // whenever the full 2 MiB range is 2 MiB-aligned contiguous plain RAM with zero code pages!
  if (IsLarge && !IsLfb) {
    CSM_U64 Shadow2M = ShadowVa & ~0x1FFFFFULL;
    CSM_U64 Phys2M   = PhysPage & ~0x1FFFFFULL;
    if (Shadow2M != 0xFFFFFFFFFFE00000ULL && Shadow2M != 0xFFFF7FFFFFE00000ULL &&
        Phys2M >= 0x200000ULL &&
        ((Phys2M + 0x200000ULL <= M->LowRamSize) ||
         (Phys2M >= CSM_GPA_HIGH_RAM_BASE &&
          (Phys2M - CSM_GPA_HIGH_RAM_BASE) + 0x200000ULL <= M->HighRamSize))) {
      CSM_U8 *HostPtr2M = CsmPhysGetRamPagePtr(M, Phys2M);
      CSM_U64 HostPa2M  = (CSM_U64)(CSM_SIZE)HostPtr2M;
      if (HostPtr2M != NULL && (HostPa2M & 0x1FFFFFULL) == 0ULL && !HasCodeIn2M(M, Phys2M)) {
        CSM_BOOL PoolFull = CSM_FALSE;
        if (HwMmuInstallBlock2M(S, Shadow2M, HostPa2M, Phys2M, Cpl3, IsGlobalKern,
                                MapWritable, Is1GPage, &PoolFull)) {
          return CSM_TRUE;
        }
        if (PoolFull) {
          if (!Cpl3 && ((Shadow2M >> 39) & 0x1FFu) < 256u) {
            HwMmuResetAll(S);
            HwSetTtbr1(S, MakeTtbr1(S->KernAsid, S->KernL0));
          } else {
            HwMmuResetLocal(S);
            HwSetTtbr1(S, MakeTtbr1(Cpl3 ? S->UserAsid : S->KernAsid, Cpl3 ? S->UserL0 : S->KernL0));
          }
          if (HwMmuInstallBlock2M(S, Shadow2M, HostPa2M, Phys2M, Cpl3, IsGlobalKern,
                                  MapWritable, Is1GPage, &PoolFull)) {
            return CSM_TRUE;
          }
        }
      }
    }
  }

  CSM_U64 *L3 = NULL;
  if (!HwMmuInstallLeaf(S, ShadowVa, HostPa, TrackPhys, Cpl3, IsGlobalKern, MapWritable, IsLarge, Is1GPage, &L3)) {
    // Pool full: reset local or global tree cleanly and retry once!
    if (!Cpl3 && ((ShadowVa >> 39) & 0x1FFu) < 256u) {
      HwMmuResetAll(S);
      HwSetTtbr1(S, MakeTtbr1(S->KernAsid, S->KernL0));
    } else {
      HwMmuResetLocal(S);
      HwSetTtbr1(S, MakeTtbr1(Cpl3 ? S->UserAsid : S->KernAsid, Cpl3 ? S->UserL0 : S->KernL0));
    }
    if (!HwMmuInstallLeaf(S, ShadowVa, HostPa, TrackPhys, Cpl3, IsGlobalKern, MapWritable, IsLarge, Is1GPage, &L3)) {
      return CSM_FALSE;
    }
  }

  // Batched 16-page (64 KiB) zero-walk sibling shadow-PTE prefill!
  // Strictly architectural: NEVER sets A/D bits on unaccessed/clean guest PTEs,
  // NEVER maps SMC code pages writable, and NEVER maps MMIO or seam guard pages!
  if (L3 != NULL && !IsLarge) {
    CSM_U32  I0            = (CSM_U32)((ShadowVa >> 39) & 0x1FFu);
    CSM_U32  I3            = (CSM_U32)((ShadowVa >> 12) & 0x1FFu);
    CSM_U32  WinLo         = I3 & ~15u;
    CSM_BOOL UseGlobalPool = (!Cpl3 && I0 < 256u);
    CSM_U64  Shadow2M      = ShadowVa & ~0x1FFFFFULL;
    CSM_U32  Prefilled     = 0u;

    if (PrefillPt64 != NULL) {
      CSM_BOOL UpperHalfKern = (!Cpl3 && Is64 && PagingOn && GuestVa >= 0xFFFF800000000000ULL);
      for (CSM_U32 k = WinLo; k < WinLo + 16u; k++) {
        if (k == I3 || L3[k] != 0ULL) continue;
        CSM_U64 SibShadow = Shadow2M | ((CSM_U64)k << 12);
        if (SibShadow == 0xFFFFFFFFFFFFF000ULL || SibShadow == 0xFFFF7FFFFFFFF000ULL) continue;
        CSM_U64 SibGuestPte = __atomic_load_n(&PrefillPt64[k], __ATOMIC_RELAXED);
        // Require Present (bit 0) AND Accessed (bit 5) ALREADY set in guest PT!
        if ((SibGuestPte & 0x21ULL) != 0x21ULL) continue;
        if (Cpl3 && (!PrefillUpperUser || (SibGuestPte & 4ULL) == 0ULL)) continue;
        CSM_BOOL SibIsGlobal     = Cr4Pge && ((SibGuestPte & (1ULL << 8)) != 0ULL);
        CSM_BOOL SibIsGlobalKern = UpperHalfKern && SibIsGlobal;
        if (UseGlobalPool && !SibIsGlobalKern && S->NonGlobalKernCount >= HWMMU_NONGLOBAL_KERN_MAX) continue;
        CSM_U64  SibPhys = SibGuestPte & 0x000FFFFFFFFFF000ULL;
        CSM_U8  *SibHost = CsmPhysGetRamPagePtr(M, SibPhys);
        CSM_BOOL SibLfb  = CSM_FALSE;
        if (!SibHost && M->Vram != NULL &&
            SibPhys >= CSM_GPA_LFB_BASE &&
            SibPhys + 4096ULL <= (CSM_GPA_LFB_BASE + CSM_GPA_LFB_SIZE)) {
          SibHost = M->Vram + (SibPhys - CSM_GPA_LFB_BASE);
          SibLfb  = CSM_TRUE;
        }
        if (!SibHost) continue;
        CSM_BOOL SibCanWrite = (PrefillUpperWrite && ((SibGuestPte & 2ULL) != 0ULL)) || (!Cpl3 && !Cr0Wp);
        CSM_BOOL SibDirty    = ((SibGuestPte & (1ULL << 6)) != 0ULL);
        CSM_BOOL SibCode     = (!SibLfb) && CsmIsCodePage(M, SibPhys);
        CSM_BOOL SibMapRw    = SibCanWrite && SibDirty && !SibCode;
        CSM_U64  SibAp       = SibMapRw ? 0ULL : (2ULL << 6);
        CSM_U64  SibNg       = SibIsGlobalKern ? 0ULL : (1ULL << 11);
        CSM_U64  SibArmPte   = ((CSM_U64)(CSM_SIZE)SibHost & 0x0000FFFFFFFFF000ULL) |
                               (1ULL << 54) | (1ULL << 53) | SibNg |
                               (1ULL << 10) | (3ULL << 8) | SibAp |
                               ((CSM_U64)S->AttrIdxWb << 2) | 0x3ULL;
        if (SibIsGlobalKern) S->HasGlobalMapped = CSM_TRUE;
        if (UseGlobalPool && !SibIsGlobalKern) S->NonGlobalKernPtes[S->NonGlobalKernCount++] = &L3[k];
        if (SibMapRw && !SibLfb) {
          if (UseGlobalPool) { MarkBloom(S->GlobalWrittenBloom, SibPhys); S->GlobalWrittenAny = CSM_TRUE; }
          else               { MarkBloom(S->LocalWrittenBloom, SibPhys);  S->LocalWrittenAny  = CSM_TRUE; }
        }
        L3[k] = SibArmPte;
        Prefilled++;
      }
    } else if (!PagingOn && !IsLfb) {
      // Non-paged 32-bit flat mode: prefill up to 16 contiguous RAM pages in the same L3 table!
      CSM_U64 Guest2M = GuestVa & ~0x1FFFFFULL;
      for (CSM_U32 k = WinLo; k < WinLo + 16u; k++) {
        if (k == I3 || L3[k] != 0ULL) continue;
        CSM_U64 SibPhys = Guest2M | ((CSM_U64)k << 12);
        if (SibPhys >= 0xFFFFF000ULL) continue;
        CSM_U8 *SibHost = CsmPhysGetRamPagePtr(M, SibPhys);
        if (!SibHost) continue;
        CSM_BOOL SibMapRw  = !CsmIsCodePage(M, SibPhys);
        CSM_U64  SibAp     = SibMapRw ? 0ULL : (2ULL << 6);
        CSM_U64  SibArmPte = ((CSM_U64)(CSM_SIZE)SibHost & 0x0000FFFFFFFFF000ULL) |
                             (1ULL << 54) | (1ULL << 53) | (1ULL << 11) |
                             (1ULL << 10) | (3ULL << 8) | SibAp |
                             ((CSM_U64)S->AttrIdxWb << 2) | 0x3ULL;
        if (SibMapRw) {
          MarkBloom(S->LocalWrittenBloom, SibPhys);
          S->LocalWrittenAny = CSM_TRUE;
        }
        L3[k] = SibArmPte;
        Prefilled++;
      }
    }
    if (Prefilled > 0u) {
      __asm__ volatile ("dsb ishst" : : : "memory");
    }
  }

  S->StatDemandFills++;
  return CSM_TRUE;
}

// Called directly from kHwMmuSyncStub on EC==0x25 && FAR[63]==1!
// Returns:
//   - Elr       : demand shadow-PTE fill succeeded -> ERET retries faulting LDR/STR natively!
//   - BailStub  : MMIO / SMC / guest #PF / alignment -> ERET redirects to JIT BailStub!
//   - 0         : Elr outside JIT code cache -> forward to UEFI's original Sync handler!
static CSM_U64 CsmHwMmuSyncAbortC(CSM_U64 Elr, CSM_U64 Far, CSM_U64 Esr,
                                  CSM_JIT_CTX *Ctx, CSM_CPU_STATE *Cpu) {
  if ((Far & (1ULL << 63)) == 0ULL) {
    // TTBR0 fault (not a TTBR1 shadow page): log if inside CSM and forward to UEFI on BSP!
    CSM_U32 Vid = CsmGetVcpuId();
    CSM_U32 Insn = ((Elr & 3ULL) == 0ULL && Elr >= 0x100000000ULL) ? *(const CSM_U32 *)(CSM_SIZE)Elr : 0u;
    if (Vid == 0u && gHwMmuState[0].Machine && gHwMmuState[0].Machine->Host.Log) {
      CsmLogMsg(gHwMmuState[0].Machine, "[HWMMU-TTBR0] v0 elr=0x%llx insn=0x%08x far=0x%llx esr=0x%llx\n",
                (unsigned long long)Elr, Insn, (unsigned long long)Far, (unsigned long long)Esr);
    } else if (Vid > 0u) {
      if (__atomic_exchange_n(&gHwMmuCrash.Valid, 1u, __ATOMIC_ACQ_REL) == 0u) {
        gHwMmuCrash.VcpuId = Vid;
        gHwMmuCrash.Insn   = Insn;
        gHwMmuCrash.Reason = 1u;
        gHwMmuCrash.Elr    = Elr;
        gHwMmuCrash.Far    = Far;
        gHwMmuCrash.Esr    = Esr;
      }
      for (;;) { __asm__ volatile ("wfe"); }
    }
    return 0ULL;
  }
  if (!Cpu || !Cpu->HwMmu || !Ctx) {
    return 0ULL;
  }
  CSM_HWMMU_STATE *S = (CSM_HWMMU_STATE *)Cpu->HwMmu;
  if (!S->Active) {
    return 0ULL;
  }

  // Verify faulting PC is inside this vCPU's JIT code cache
  CSM_U64 BailPc = 0ULL;
  if (!CsmJitHwMmuFindBail(Ctx, Elr, &BailPc)) {
    CSM_U32 Insn = ((Elr & 3ULL) == 0ULL && Elr >= 0x100000000ULL) ? *(const CSM_U32 *)(CSM_SIZE)Elr : 0u;
    if (S->VcpuId == 0u && S->Machine && S->Machine->Host.Log) {
      CsmLogMsg(S->Machine, "[HWMMU-MISS] v0 elr=0x%llx insn=0x%08x far=0x%llx esr=0x%llx\n",
                (unsigned long long)Elr, Insn, (unsigned long long)Far, (unsigned long long)Esr);
    } else if (S->VcpuId > 0u) {
      if (__atomic_exchange_n(&gHwMmuCrash.Valid, 1u, __ATOMIC_ACQ_REL) == 0u) {
        gHwMmuCrash.VcpuId = S->VcpuId;
        gHwMmuCrash.Insn   = Insn;
        gHwMmuCrash.Reason = 2u;
        gHwMmuCrash.Elr    = Elr;
        gHwMmuCrash.Far    = Far;
        gHwMmuCrash.Esr    = Esr;
      }
      for (;;) { __asm__ volatile ("wfe"); }
    }
    return 0ULL;
  }

  CSM_U32 Dfsc    = (CSM_U32)(Esr & 0x3Fu);
  CSM_BOOL IsWrite = ((Esr & (1ULL << 6)) != 0ULL);

  // Translation faults (0x04..0x07) & Permission faults (0x0C..0x0F): try zero-bail demand fill!
  if ((Dfsc >= 0x04u && Dfsc <= 0x07u) || (Dfsc >= 0x0Cu && Dfsc <= 0x0Fu)) {
    if (HwMmuDemandFill(S, Cpu, Far, IsWrite)) {
      return Elr; // Retry the exact LDR/STR/LDAXR/STLXR immediately!
    }
  }

  // MMIO, SMC code-page write, guest #PF, alignment fault (0x21), or address-size fault -> bail cleanly!
  S->StatBails++;
  return BailPc;
}

static CSM_BOOL ProbeMairWbIdx(CSM_U64 MairEl1, CSM_U32 *IdxOut) {
  // Prefer exact Normal Inner/Outer Write-Back Read/Write-Allocate (0xFF),
  // else any Normal Inner/Outer Write-Back slot (0xBB..0xFF).
  for (CSM_U32 i = 0; i < 8u; i++) {
    CSM_U8 B = (CSM_U8)((MairEl1 >> (i * 8u)) & 0xFFULL);
    if (B == 0xFFu) {
      *IdxOut = i;
      return CSM_TRUE;
    }
  }
  for (CSM_U32 i = 0; i < 8u; i++) {
    CSM_U8 B = (CSM_U8)((MairEl1 >> (i * 8u)) & 0xFFULL);
    if ((B & 0xC0u) == 0xC0u && (B & 0x0Cu) == 0x0Cu) {
      *IdxOut = i;
      return CSM_TRUE;
    }
  }
  return CSM_FALSE;
}

static CSM_BOOL VerifyIdentityMap1to1(const void *Ptr) {
  CSM_U64 Va  = (CSM_U64)(CSM_SIZE)Ptr & ~0xFFFULL;
  CSM_U64 Par = 0ULL;
  __asm__ volatile (
    "at s1e1r, %1\n\t"
    "isb\n\t"
    "mrs %0, par_el1"
    : "=r"(Par) : "r"(Va) : "memory"
  );
  if ((Par & 1ULL) != 0ULL) {
    return CSM_FALSE;
  }
  CSM_U64 Pa = Par & 0x0000FFFFFFFFF000ULL;
  return (Pa == Va);
}

#endif // CSM_HWMMU_EL1

// ===========================================================================
// Public Cross-Platform Hardware MMU API (No-Op on Host / Non-EL1 Builds)
// ===========================================================================

CSM_SIZE CsmHwMmuRequiredArenaBytes(void) {
  return (CSM_SIZE)(HWMMU_FIXED_ROOT_PAGES + HWMMU_GLOBAL_POOL_PAGES +
                    HWMMU_LOCAL_POOL_PAGES + HWMMU_EXTABLE_PAGES) * 4096u;
}

CSM_BOOL CsmHwMmuInitForVcpu(CSM_MACHINE *M, CSM_U32 VcpuId,
                             CSM_U64 **ExTableOut, CSM_U32 *ExCapOut) {
  if (ExTableOut) *ExTableOut = NULL;
  if (ExCapOut)   *ExCapOut   = 0u;

#if !CSM_HWMMU_EL1
  (void)M; (void)VcpuId;
  return CSM_FALSE;
#else
  if (!M || VcpuId >= CSM_MAX_VCPUS) {
    return CSM_FALSE;
  }
  if (!M->Host.HwMmuVecPage || !M->Host.HwMmuArena[VcpuId] ||
      M->Host.HwMmuArenaBytes < CsmHwMmuRequiredArenaBytes()) {
    return CSM_FALSE;
  }
  if (VcpuId > 0u && !M->HwMmuEnabled) {
    return CSM_FALSE;
  }

  // 1. Dynamically probe ARMv8-A EL1 + 4 KiB granule + ASID width + MAIR WBWA (100% platform-agnostic!)
  CSM_U64 CurEl = 0, Mmfr0 = 0, Tcr = 0, Ttbr1 = 0, Vbar = 0, Mair = 0;
  __asm__ volatile (
    "mrs %0, CurrentEL\n\t"
    "mrs %1, id_aa64mmfr0_el1\n\t"
    "mrs %2, tcr_el1\n\t"
    "mrs %3, ttbr1_el1\n\t"
    "mrs %4, vbar_el1\n\t"
    "mrs %5, mair_el1"
    : "=r"(CurEl), "=r"(Mmfr0), "=r"(Tcr), "=r"(Ttbr1), "=r"(Vbar), "=r"(Mair)
  );

  if (((CurEl >> 2) & 3ULL) != 1ULL) {
    return CSM_FALSE; // Must be running in EL1
  }
  CSM_U32 TGran4 = (CSM_U32)((Mmfr0 >> 28) & 0xFULL);
  if (TGran4 == 0xFu) {
    return CSM_FALSE; // CPU does not support 4 KiB Stage-1 granule
  }
  if (VcpuId == 0u && (Tcr & (1ULL << 23)) == 0ULL) {
    return CSM_FALSE; // Host UEFI is already using TTBR1_EL1 (EPD1 == 0)
  }

  CSM_U32 AttrIdxWb = 0u;
  if (!ProbeMairWbIdx(Mair, &AttrIdxWb)) {
    return CSM_FALSE;
  }
  if (!VerifyIdentityMap1to1(M->Ram) ||
      (M->Vram != NULL && !VerifyIdentityMap1to1(M->Vram)) ||
      !VerifyIdentityMap1to1(M->Host.HwMmuArena[VcpuId])) {
    return CSM_FALSE; // Shadow PA == VA requires 1:1 identity-mapped UEFI RAM
  }

  // 2. Build shared 4 KiB EL1 Exception Vector Table once on BSP (vCPU 0)
  CSM_U8 *VecPage = (CSM_U8 *)M->Host.HwMmuVecPage;
  CSM_U64 OrigVbar = (VcpuId == 0u) ? Vbar : M->HwMmuOrigVbarEl1;
  if (VcpuId == 0u) {
    CSM_U32 *VecWords = (CSM_U32 *)VecPage;
    for (CSM_U32 i = 0; i < 1024u; i++) {
      VecWords[i] = 0xD503201Fu; // NOP
    }
    // Wire all 16 vector slots: slot 4 (+0x200) opens with `stp x0, x1, [sp, #-16]!`
    // followed by `b +0x804` so hypervisors that hook displaceable slot-0 instructions
    // leave our fast Data Abort vector completely untrapped in EL1!
    for (CSM_U32 Slot = 0; Slot < 16u; Slot++) {
      CSM_U64 SlotPc = (CSM_U64)(CSM_SIZE)(VecPage + Slot * 0x80u);
      CSM_BOOL Ok = CSM_FALSE;
      if (Slot == 4u) {
        VecWords[(Slot * 0x80u) >> 2]       = 0xA9BF07E0u; // stp x0, x1, [sp, #-16]!
        VecWords[((Slot * 0x80u) >> 2) + 1] = EncodeBranch26(SlotPc + 4u, (CSM_U64)(CSM_SIZE)(VecPage + 0x804u), &Ok);
      } else {
        VecWords[(Slot * 0x80u) >> 2] = EncodeBranch26(SlotPc, OrigVbar + (CSM_U64)Slot * 0x80u, &Ok);
      }
      if (!Ok) {
        if (M->Host.Log) {
          CsmLogMsg(M, "[CSM-HWMMU] OrigVbar=0x%llx out of +/-128MiB range from VecPage=0x%llx; using SoftTLB\n",
                    (unsigned long long)OrigVbar, (unsigned long long)(CSM_SIZE)VecPage);
        }
        return CSM_FALSE;
      }
    }
    // Copy assembler-verified sync handler stub to +0x800 and patch UEFI fallback branch + C handler ptr
    CSM_U32 *StubDst = (CSM_U32 *)(VecPage + 0x800u);
    CsmCopyMem(StubDst, kHwMmuSyncStub, sizeof(kHwMmuSyncStub));
    CSM_BOOL OkFwd = CSM_FALSE;
    StubDst[0x13Cu >> 2] = EncodeBranch26((CSM_U64)(CSM_SIZE)(VecPage + 0x800u + 0x13Cu),
                                          OrigVbar + 0x200u, &OkFwd);
    if (!OkFwd) {
      return CSM_FALSE;
    }
    *(CSM_U64 *)(VecPage + 0x800u + 0x140u) = (CSM_U64)(CSM_SIZE)&CsmHwMmuSyncAbortC;

    if (M->Host.FlushICache) {
      M->Host.FlushICache(VecPage, 4096u);
    } else {
      __asm__ volatile ("dsb ish\n\tic iallu\n\tdsb ish\n\tisb" : : : "memory");
    }

    M->HwMmuOrigTcrEl1   = Tcr;
    M->HwMmuOrigTtbr1El1 = Ttbr1;
    M->HwMmuOrigVbarEl1  = Vbar;
    M->HwMmuEnabled      = CSM_TRUE;
  }

  // 3. Partition this vCPU's pre-allocated 4 KiB-aligned shadow arena
  CSM_HWMMU_STATE *S = &gHwMmuState[VcpuId];
  CsmZeroMem(S, sizeof(*S));
  CSM_U8 *Base = (CSM_U8 *)M->Host.HwMmuArena[VcpuId];

  S->Machine       = M;
  S->VcpuId        = VcpuId;
  S->OrigTcrEl1    = Tcr;
  S->OrigTtbr1El1  = Ttbr1;
  S->OrigVbarEl1   = Vbar;
  S->AttrIdxWb     = AttrIdxWb;

  CSM_U32 AsidField = (CSM_U32)((Mmfr0 >> 4) & 0xFULL);
  CSM_BOOL Asid16   = (AsidField == 2u);
  S->AsidMax        = Asid16 ? 65532u : 252u;
  S->KernAsid       = 1u;
  S->UserAsid       = 2u;

  S->ZeroL0     = (CSM_U64 *)(Base + 0u * 4096u);
  S->KernL0     = (CSM_U64 *)(Base + 1u * 4096u);
  S->UserL0     = (CSM_U64 *)(Base + 2u * 4096u);
  S->GlobalPool = Base + (CSM_SIZE)HWMMU_FIXED_ROOT_PAGES * 4096u;
  S->LocalPool  = S->GlobalPool + (CSM_SIZE)HWMMU_GLOBAL_POOL_PAGES * 4096u;
  CSM_U64 *ExTbl = (CSM_U64 *)(S->LocalPool + (CSM_SIZE)HWMMU_LOCAL_POOL_PAGES * 4096u);
  CSM_U32  ExCap = (HWMMU_EXTABLE_PAGES * 4096u) / (CSM_U32)sizeof(CSM_U64);

  CsmZeroMem(S->ZeroL0, 3u * 4096u);

  // Build TCR_EL1: preserve all TTBR0 / IPS / HA / HD bits; enable 48-bit 4 KiB TTBR1 with ASID in TTBR1!
  CSM_U64 NewTcr = Tcr;
  NewTcr &= ~((0x3FULL << 16) |  // T1SZ
              (1ULL << 22)    |  // A1
              (1ULL << 23)    |  // EPD1
              (3ULL << 24)    |  // IRGN1
              (3ULL << 26)    |  // ORGN1
              (3ULL << 28)    |  // SH1
              (3ULL << 30)    |  // TG1
              (1ULL << 36)    |  // AS
              (1ULL << 38));     // TBI1 (MUST be 0 so non-canonical [63:48]!=0xFFFF faults!)
  NewTcr |= (16ULL << 16) |      // T1SZ = 16 (48-bit TTBR1)
            (1ULL << 22)  |      // A1 = 1 (ASID from TTBR1_EL1)
            (0ULL << 23)  |      // EPD1 = 0 (enable TTBR1 walks)
            (1ULL << 24)  |      // IRGN1 = WB RA WA
            (1ULL << 26)  |      // ORGN1 = WB RA WA
            (3ULL << 28)  |      // SH1 = Inner Shareable
            (2ULL << 30)  |      // TG1 = 0b10 (4 KiB granule!)
            ((Asid16 ? 1ULL : 0ULL) << 36);
  S->TargetTcrEl1 = NewTcr;

  // 4. Arm TTBR1_EL1 (empty ZeroL0, ASID 0), VBAR_EL1, and TCR_EL1 atomically on this core!
  CSM_U64 ZeroTtbr1 = MakeTtbr1(0u, S->ZeroL0);
  __asm__ volatile (
    "dsb ish\n\t"
    "msr ttbr1_el1, %0\n\t"
    "msr vbar_el1,  %1\n\t"
    "msr tcr_el1,   %2\n\t"
    "isb\n\t"
    "tlbi vmalle1\n\t"
    "dsb ish\n\t"
    "isb"
    : : "r"(ZeroTtbr1), "r"((CSM_U64)(CSM_SIZE)VecPage), "r"(NewTcr) : "memory"
  );
  S->LoadedTtbr1     = ZeroTtbr1;
  S->LastPagingOn    = CSM_FALSE;
  S->LastCodeMarkGen = __atomic_load_n(&M->CodePageMarkGen, __ATOMIC_ACQUIRE);
  S->EnabledOnCore   = CSM_TRUE;
  S->Active          = CSM_TRUE;

  CSM_CPU_STATE *Cpu = CsmVcpuCpu(M, VcpuId);
  Cpu->HwMmu = S;

  if (ExTableOut) *ExTableOut = ExTbl;
  if (ExCapOut)   *ExCapOut   = ExCap;

  if (VcpuId == 0u) {
    CsmLogMsg(M, "[CSM-HWMMU] EL1 4KiB Hardware Shadow MMU ACTIVE: T1SZ=16 TG1=4KB ASID=%ub AttrWB=%u VBAR=0x%llx\n",
              Asid16 ? 16u : 8u, AttrIdxWb, (unsigned long long)(CSM_SIZE)VecPage);
  }
  return CSM_TRUE;
#endif
}

void CsmHwMmuDestroyForVcpu(CSM_MACHINE *M, CSM_U32 VcpuId) {
#if !CSM_HWMMU_EL1
  (void)M; (void)VcpuId;
#else
  if (!M || VcpuId >= CSM_MAX_VCPUS) {
    return;
  }
  CSM_CPU_STATE *Cpu = CsmVcpuCpu(M, VcpuId);
  CSM_HWMMU_STATE *S = (CSM_HWMMU_STATE *)Cpu->HwMmu;
  Cpu->HwMmu = NULL;
  if (!S || !S->EnabledOnCore) {
    return;
  }
  S->Active = CSM_FALSE;

  // Restore exact original UEFI EL1 TCR_EL1 / TTBR1_EL1 / VBAR_EL1 cleanly
  __asm__ volatile (
    "dsb ish\n\t"
    "msr tcr_el1,   %0\n\t"
    "msr ttbr1_el1, %1\n\t"
    "msr vbar_el1,  %2\n\t"
    "isb\n\t"
    "tlbi vmalle1\n\t"
    "dsb ish\n\t"
    "isb"
    : : "r"(S->OrigTcrEl1), "r"(S->OrigTtbr1El1), "r"(S->OrigVbarEl1) : "memory"
  );
  S->EnabledOnCore = CSM_FALSE;
  if (VcpuId == 0u) {
    CsmLogMsg(M, "[CSM-HWMMU] Shutdown stats (vCPU0): fills4K=%llu fills2M=%llu bails=%llu cr3=%llu flushAll=%llu invlpg=%llu\n",
              (unsigned long long)S->StatDemandFills, (unsigned long long)S->StatSuperFills,
              (unsigned long long)S->StatBails, (unsigned long long)S->StatFlushNonGlobal,
              (unsigned long long)S->StatFlushAll, (unsigned long long)S->StatInvlpg);
  }
#endif
}

void CsmHwMmuPrepareRun(CSM_MACHINE *M, CSM_CPU_STATE *Cpu, CSM_BOOL Cpl3) {
#if !CSM_HWMMU_EL1
  (void)M; (void)Cpu; (void)Cpl3;
#else
  CSM_HWMMU_STATE *S = (CSM_HWMMU_STATE *)Cpu->HwMmu;
  if (!S || !S->Active) {
    return;
  }

  // Sync cross-vCPU SMC code-page marks on SMP
  if (M->NumVcpus > 1u) {
    CSM_U32 CurGen = __atomic_load_n(&M->CodePageMarkGen, __ATOMIC_ACQUIRE);
    if (CurGen != S->LastCodeMarkGen) {
      CSM_U32 Delta = CurGen - S->LastCodeMarkGen;
      if (Delta > 64u) {
        HwMmuResetAll(S);
      } else {
        CSM_BOOL NeedAll = CSM_FALSE, NeedLocal = CSM_FALSE;
        for (CSM_U32 g = S->LastCodeMarkGen; g != CurGen; g++) {
          CSM_U64 Pg = __atomic_load_n(&M->SmcCodeMarkRing[g & 63u], __ATOMIC_RELAXED);
          if (S->GlobalWrittenAny && TestBloom(S->GlobalWrittenBloom, Pg)) {
            NeedAll = CSM_TRUE;
            break;
          }
          if (S->LocalWrittenAny && TestBloom(S->LocalWrittenBloom, Pg)) {
            NeedLocal = CSM_TRUE;
          }
        }
        if (NeedAll)        HwMmuResetAll(S);
        else if (NeedLocal) HwMmuResetLocal(S);
      }
      S->LastCodeMarkGen = CurGen;
    }
  }

  // Detect PG 0<->1 transition (separate address space!)
  CSM_BOOL PagingOn = ((Cpu->ModeFlags & CSM_MODE_PG) != 0u);
  if (PagingOn != S->LastPagingOn) {
    HwMmuResetAll(S);
    S->LastPagingOn = PagingOn;
  }

  // Switch TTBR1_EL1 between KernAsid (CPL=0) and UserAsid (CPL=3) — 1 MSR, zero TLBI!
  CSM_U64 Want = Cpl3 ? MakeTtbr1(S->UserAsid, S->UserL0)
                      : MakeTtbr1(S->KernAsid, S->KernL0);
  HwSetTtbr1(S, Want);
#endif
}

void CsmHwMmuFlushAll(CSM_CPU_STATE *Cpu) {
#if !CSM_HWMMU_EL1
  (void)Cpu;
#else
  if (!Cpu || !Cpu->HwMmu) return;
  CSM_HWMMU_STATE *S = (CSM_HWMMU_STATE *)Cpu->HwMmu;
  if (!S->Active) return;
  HwMmuResetAll(S);
#endif
}

void CsmHwMmuFlushNonGlobal(CSM_CPU_STATE *Cpu) {
#if !CSM_HWMMU_EL1
  (void)Cpu;
#else
  if (!Cpu || !Cpu->HwMmu) return;
  CSM_HWMMU_STATE *S = (CSM_HWMMU_STATE *)Cpu->HwMmu;
  if (!S->Active) return;
  HwMmuResetLocal(S);
#endif
}

#if CSM_HWMMU_EL1
static void HwMmuInvlpgRoot(CSM_HWMMU_STATE *S, CSM_U64 *RootL0, CSM_U64 ShadowVa,
                            CSM_BOOL *NeedResetAllOut) {
  CSM_U64 D0 = RootL0[(ShadowVa >> 39) & 0x1FFu];
  if ((D0 & 3ULL) != 3ULL) return;
  CSM_U64 *L1 = (CSM_U64 *)(CSM_SIZE)(D0 & 0x0000FFFFFFFFF000ULL);
  CSM_U64 D1 = L1[(ShadowVa >> 30) & 0x1FFu];
  if ((D1 & 3ULL) != 3ULL) return;
  CSM_U64 *L2 = (CSM_U64 *)(CSM_SIZE)(D1 & 0x0000FFFFFFFFF000ULL);
  CSM_U32 I2 = (CSM_U32)((ShadowVa >> 21) & 0x1FFu);
  CSM_U64 D2 = L2[I2];
  if ((D2 & 3ULL) == 1ULL) {
    // Native 2 MiB L2 Block descriptor!
    if ((D2 & (1ULL << 56)) != 0ULL) {
      *NeedResetAllOut = CSM_TRUE; // Originated from 1 GiB huge page
    } else {
      L2[I2] = 0ULL;
      HwTlbiVaae1(ShadowVa & ~0x1FFFFFULL);
    }
    return;
  }
  if ((D2 & 3ULL) != 3ULL) return;
  if ((D2 & (1ULL << 56)) != 0ULL) {
    *NeedResetAllOut = CSM_TRUE; // Split 1 GiB huge page (invalidates even if L3[I3] was never faulted)
    return;
  }
  if ((D2 & (1ULL << 55)) != 0ULL) {
    // Split 2 MiB large page: disconnect entire L2 entry even if INVLPG targets an untouched 4 KiB sub-page
    L2[I2] = 0ULL;
    HwTlbiVmalle1();
    return;
  }
  CSM_U64 *L3 = (CSM_U64 *)(CSM_SIZE)(D2 & 0x0000FFFFFFFFF000ULL);
  CSM_U32 I3 = (CSM_U32)((ShadowVa >> 12) & 0x1FFu);
  CSM_U64 Pte = L3[I3];
  if ((Pte & 1ULL) != 0ULL) {
    if ((Pte & (1ULL << 56)) != 0ULL) {
      *NeedResetAllOut = CSM_TRUE; // Split 1 GiB huge page
    } else if ((Pte & (1ULL << 55)) != 0ULL) {
      // Split 2 MiB large page: disconnect ONLY this L2 entry without wiping the rest of the shadow tree!
      L2[I2] = 0ULL;
      HwTlbiVmalle1();
    } else {
      L3[I3] = 0ULL;
      HwTlbiVaae1(ShadowVa);
    }
  }
  (void)S;
}
#endif

void CsmHwMmuFlushPage(CSM_CPU_STATE *Cpu, CSM_U64 LinearAddr) {
#if !CSM_HWMMU_EL1
  (void)Cpu; (void)LinearAddr;
#else
  if (!Cpu || !Cpu->HwMmu) return;
  CSM_HWMMU_STATE *S = (CSM_HWMMU_STATE *)Cpu->HwMmu;
  if (!S->Active) return;

  CSM_U64 ShadowVa = LinearAddr + HWMMU_SHADOW_OFFSET;
  if ((ShadowVa & (1ULL << 63)) == 0ULL) {
    return; // Non-canonical VA could never have been mapped in TTBR1
  }
  CSM_BOOL NeedResetAll = CSM_FALSE;
  HwMmuInvlpgRoot(S, S->KernL0, ShadowVa, &NeedResetAll);
  HwMmuInvlpgRoot(S, S->UserL0, ShadowVa, &NeedResetAll);
  if (NeedResetAll) {
    HwMmuResetAll(S);
  }
  S->StatInvlpg++;
#endif
}

void CsmHwMmuGetStats(const CSM_CPU_STATE *Cpu, CSM_U64 *Fills4K, CSM_U64 *Fills2M,
                      CSM_U64 *Bails, CSM_U64 *Cr3s) {
#if !CSM_HWMMU_EL1
  (void)Cpu;
  if (Fills4K) *Fills4K = 0ULL;
  if (Fills2M) *Fills2M = 0ULL;
  if (Bails)   *Bails   = 0ULL;
  if (Cr3s)    *Cr3s    = 0ULL;
#else
  const CSM_HWMMU_STATE *S = (Cpu != NULL) ? (const CSM_HWMMU_STATE *)Cpu->HwMmu : NULL;
  if (!S || !S->Active) {
    if (Fills4K) *Fills4K = 0ULL;
    if (Fills2M) *Fills2M = 0ULL;
    if (Bails)   *Bails   = 0ULL;
    if (Cr3s)    *Cr3s    = 0ULL;
    return;
  }
  if (Fills4K) *Fills4K = S->StatDemandFills;
  if (Fills2M) *Fills2M = S->StatSuperFills;
  if (Bails)   *Bails   = S->StatBails;
  if (Cr3s)    *Cr3s    = (S->StatFlushNonGlobal & 0xFFFFFFFFULL) | (S->StatFlushAll << 32);
  if (__atomic_load_n(&gHwMmuCrash.Valid, __ATOMIC_ACQUIRE) != 0u && S->Machine && S->Machine->Host.Log) {
    __atomic_store_n(&gHwMmuCrash.Valid, 2u, __ATOMIC_RELEASE);
    CsmLogMsg(S->Machine, "[HWMMU-AP-CRASH] v%u r=%u elr=0x%llx insn=0x%08x far=0x%llx esr=0x%llx\n",
              gHwMmuCrash.VcpuId, gHwMmuCrash.Reason,
              (unsigned long long)gHwMmuCrash.Elr, gHwMmuCrash.Insn,
              (unsigned long long)gHwMmuCrash.Far, (unsigned long long)gHwMmuCrash.Esr);
  }
#endif
}

void CsmHwMmuOnMarkCodePage(CSM_CPU_STATE *Cpu, CSM_U64 PhysPage) {
#if !CSM_HWMMU_EL1
  (void)Cpu; (void)PhysPage;
#else
  if (!Cpu || !Cpu->HwMmu) return;
  CSM_HWMMU_STATE *S = (CSM_HWMMU_STATE *)Cpu->HwMmu;
  if (!S->Active) return;

  if (S->GlobalWrittenAny && TestBloom(S->GlobalWrittenBloom, PhysPage)) {
    HwMmuResetAll(S);
  } else if (S->LocalWrittenAny && TestBloom(S->LocalWrittenBloom, PhysPage)) {
    HwMmuResetLocal(S);
  }
#endif
}
