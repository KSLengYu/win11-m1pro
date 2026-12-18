/** @file
  Aurora CSM - Module A: MMU, Paging, Software TLB, Segmentation,
  Exceptions/Interrupts, Control Transfers, System Calls, MSRs, CPUID, TSC.

  Freestanding C11 implementation dual-compiled for AArch64 UEFI (Project Mu)
  and host test harnesses (AURORA_CSM_HOST).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AuroraCsmMachine.h"

// ---------------------------------------------------------------------------
// Internal Constants & Helpers
// ---------------------------------------------------------------------------

#define CSM_CPUID_SIGNATURE   0x000206A7u  // Family 6, Model 0x2A, Stepping 7
#define CSM_PTE_ADDR_MASK     0x000FFFFFFFFFF000ULL
#define CSM_PTE_P             (1ULL << 0)
#define CSM_PTE_RW            (1ULL << 1)
#define CSM_PTE_US            (1ULL << 2)
#define CSM_PTE_A             (1ULL << 5)
#define CSM_PTE_D             (1ULL << 6)
#define CSM_PTE_PS            (1ULL << 7)
#define CSM_PTE_G             (1ULL << 8)
#define CSM_PTE_NX            (1ULL << 63)

#define CSM_RFLAGS_MOD_MASK   0x003F7FD5ULL
#define CSM_RFLAGS_REAL32     0x00257FD5ULL
#define CSM_RFLAGS_REAL16     0x00007FD5ULL

static inline CSM_BOOL CsmIsCanonical(CSM_U64 Addr) {
  CSM_U64 Top = Addr >> 47;
  return (Top == 0ULL) || (Top == 0x1FFFFULL);
}

static inline CSM_U32 CsmStackWidth(const CSM_CPU_STATE *Cpu) {
  if (Cpu->ModeFlags & CSM_MODE_CS64) {
    return 8u;
  }
  if (Cpu->ModeFlags & CSM_MODE_SS32) {
    return 4u;
  }
  return 2u;
}

static inline CSM_U64 CsmGetSp(const CSM_CPU_STATE *Cpu, CSM_U32 Width) {
  if (Width == 8u) {
    return Cpu->Regs[X86_RSP];
  }
  if (Width == 4u) {
    return Cpu->Regs[X86_RSP] & 0xFFFFFFFFULL;
  }
  return Cpu->Regs[X86_RSP] & 0xFFFFULL;
}

static inline void CsmSetSp(CSM_CPU_STATE *Cpu, CSM_U32 Width, CSM_U64 Val) {
  if (Width == 8u) {
    Cpu->Regs[X86_RSP] = Val;
  } else if (Width == 4u) {
    Cpu->Regs[X86_RSP] = Val & 0xFFFFFFFFULL;
  } else {
    Cpu->Regs[X86_RSP] = (Cpu->Regs[X86_RSP] & ~0xFFFFULL) | (Val & 0xFFFFULL);
  }
}

// ---------------------------------------------------------------------------
// CPU Reset, Mode Update, Software TLB & Self-Modifying Code Detection
// ---------------------------------------------------------------------------

static void CsmTlbClearDirtyAll(CSM_TLB_ENTRY *Tlb, CSM_U64 Dirty[CSM_TLB_ENTRIES / 64u]) {
  for (CSM_U32 w = 0u; w < (CSM_TLB_ENTRIES / 64u); w++) {
    CSM_U64 Mask = Dirty[w];
    if (Mask == 0ULL) continue;
    Dirty[w] = 0ULL;
    while (Mask != 0ULL) {
      CSM_U32 Bit = (CSM_U32)__builtin_ctzll(Mask);
      Mask &= Mask - 1ULL;
      Tlb[(w << 6) | Bit].Tag = CSM_TLB_INVALID;
    }
  }
}

static void CsmTlbClearDirtyNonGlobal(CSM_TLB_ENTRY *Tlb, CSM_U64 Dirty[CSM_TLB_ENTRIES / 64u]) {
  for (CSM_U32 w = 0u; w < (CSM_TLB_ENTRIES / 64u); w++) {
    CSM_U64 Mask = Dirty[w];
    if (Mask == 0ULL) continue;
    CSM_U64 Keep = 0ULL;
    while (Mask != 0ULL) {
      CSM_U32 Bit = (CSM_U32)__builtin_ctzll(Mask);
      Mask &= Mask - 1ULL;
      CSM_U32 Idx = (w << 6) | Bit;
      if (Tlb[Idx].Tag != CSM_TLB_INVALID && (Tlb[Idx].Flags & CSM_TLB_FLAG_GLOBAL)) {
        Keep |= (1ULL << Bit);
      } else {
        Tlb[Idx].Tag = CSM_TLB_INVALID;
      }
    }
    Dirty[w] = Keep;
  }
}

static CSM_BOOL CsmTlbSweepLarge(CSM_TLB_ENTRY *Tlb, CSM_U64 Dirty[CSM_TLB_ENTRIES / 64u],
                                 CSM_U32 StartWord, CSM_U32 EndWord,
                                 CSM_U32 LargeFlag, CSM_U64 MatchBase, CSM_U64 MatchMask,
                                 CSM_BOOL *AnyRemainingOut) {
  CSM_BOOL FlushedAny = CSM_FALSE;
  CSM_BOOL Remaining  = CSM_FALSE;
  for (CSM_U32 w = StartWord; w < EndWord; w++) {
    CSM_U64 Mask = Dirty[w];
    if (Mask == 0ULL) continue;
    CSM_U64 Keep = Mask;
    while (Mask != 0ULL) {
      CSM_U32 Bit = (CSM_U32)__builtin_ctzll(Mask);
      Mask &= Mask - 1ULL;
      CSM_U32 Idx = (w << 6) | Bit;
      if ((Tlb[Idx].Flags & LargeFlag) != 0u) {
        if ((Tlb[Idx].Tag & MatchMask) == MatchBase) {
          Tlb[Idx].Tag = CSM_TLB_INVALID;
          Keep &= ~(1ULL << Bit);
          FlushedAny = CSM_TRUE;
        } else {
          Remaining = CSM_TRUE;
        }
      }
    }
    Dirty[w] = Keep;
  }
  if (Remaining) {
    *AnyRemainingOut = CSM_TRUE;
  }
  return FlushedAny;
}

void CsmTlbFlushAll(CSM_CPU_STATE *Cpu) {
  Cpu->TlbGen++;
  Cpu->TlbGlobalGen++;
  Cpu->TlbLarge2MBankMask = 0u;
  Cpu->TlbLarge4MBankMask = 0u;
  Cpu->TlbHasLarge1G      = CSM_FALSE;
  if (Cpu->ExecVaBloomDirty) {
    CsmZeroMem(Cpu->ExecVaBloom, sizeof(Cpu->ExecVaBloom));
    Cpu->ExecVaBloomDirty = CSM_FALSE;
  }
  if (Cpu->HwMmu != NULL) {
    CsmHwMmuFlushAll(Cpu);
  }
  if (!Cpu->TlbInitialized) {
    for (CSM_U32 I = 0; I < CSM_TLB_ENTRIES; I++) {
      Cpu->TlbRead[I].Tag  = CSM_TLB_INVALID;
      Cpu->TlbWrite[I].Tag = CSM_TLB_INVALID;
      Cpu->TlbExec[I].Tag  = CSM_TLB_INVALID;
    }
    CsmZeroMem(Cpu->TlbReadDirty, sizeof(Cpu->TlbReadDirty));
    CsmZeroMem(Cpu->TlbWriteDirty, sizeof(Cpu->TlbWriteDirty));
    CsmZeroMem(Cpu->TlbExecDirty, sizeof(Cpu->TlbExecDirty));
    Cpu->TlbInitialized = CSM_TRUE;
    return;
  }
  CsmTlbClearDirtyAll(Cpu->TlbRead,  Cpu->TlbReadDirty);
  CsmTlbClearDirtyAll(Cpu->TlbWrite, Cpu->TlbWriteDirty);
  CsmTlbClearDirtyAll(Cpu->TlbExec,  Cpu->TlbExecDirty);
}

void CsmTlbFlushNonGlobal(CSM_CPU_STATE *Cpu) {
  if (!(Cpu->Cr4 & X86_CR4_PGE) || !Cpu->TlbInitialized) {
    CsmTlbFlushAll(Cpu);
    return;
  }
  Cpu->TlbGen++;
  if (Cpu->HwMmu != NULL) {
    CsmHwMmuFlushNonGlobal(Cpu);
  }
  CsmTlbClearDirtyNonGlobal(Cpu->TlbRead,  Cpu->TlbReadDirty);
  CsmTlbClearDirtyNonGlobal(Cpu->TlbWrite, Cpu->TlbWriteDirty);
  CsmTlbClearDirtyNonGlobal(Cpu->TlbExec,  Cpu->TlbExecDirty);
}

void CsmTlbFlushPage(CSM_CPU_STATE *Cpu, CSM_U64 LinearAddr) {
  CSM_U32 Idx  = (CSM_U32)((LinearAddr >> 12) & CSM_TLB_MASK);
  CSM_U32 BIdx = (CSM_U32)((LinearAddr >> 12) & 0xFFFFu);
  CSM_BOOL NeedExecFlush = CSM_FALSE;

  if (Cpu->ExecVaBloomDirty && (Cpu->ExecVaBloom[BIdx >> 6] & (1ULL << (BIdx & 63u))) != 0ULL) {
    NeedExecFlush = CSM_TRUE;
  }
  if (Cpu->HwMmu != NULL) {
    CsmHwMmuFlushPage(Cpu, LinearAddr);
  }

  CSM_U64 ClrMask = ~(1ULL << (Idx & 63u));
  Cpu->TlbRead[Idx].Tag  = CSM_TLB_INVALID;
  Cpu->TlbWrite[Idx].Tag = CSM_TLB_INVALID;
  Cpu->TlbExec[Idx].Tag  = CSM_TLB_INVALID;
  Cpu->TlbReadDirty[Idx >> 6]  &= ClrMask;
  Cpu->TlbWriteDirty[Idx >> 6] &= ClrMask;
  Cpu->TlbExecDirty[Idx >> 6]  &= ClrMask;

  // Intel SDM Vol 3A §4.10.4.2: INVLPG on any linear address inside a 2 MiB / 4 MiB / 1 GiB
  // large page must invalidate ALL 4 KiB TLB sub-entries originating from that large page!
  CSM_U32 Bank2M = (CSM_U32)((LinearAddr >> 21) & 7u);
  if ((Cpu->TlbLarge2MBankMask & (CSM_U8)(1u << Bank2M)) != 0u) {
    CSM_U32  Sw = Bank2M * 8u;
    CSM_U32  Ew = Sw + 8u;
    CSM_U64  Base2M = LinearAddr & ~0x1FFFFFULL;
    CSM_BOOL AnyRem = CSM_FALSE;
    CSM_BOOL HitR = CsmTlbSweepLarge(Cpu->TlbRead,  Cpu->TlbReadDirty,  Sw, Ew, CSM_TLB_FLAG_LARGE_2M, Base2M, ~0x1FFFFFULL, &AnyRem);
    CSM_BOOL HitW = CsmTlbSweepLarge(Cpu->TlbWrite, Cpu->TlbWriteDirty, Sw, Ew, CSM_TLB_FLAG_LARGE_2M, Base2M, ~0x1FFFFFULL, &AnyRem);
    CSM_BOOL HitE = CsmTlbSweepLarge(Cpu->TlbExec,  Cpu->TlbExecDirty,  Sw, Ew, CSM_TLB_FLAG_LARGE_2M, Base2M, ~0x1FFFFFULL, &AnyRem);
    if (HitE) {
      NeedExecFlush = CSM_TRUE;
    } else if ((HitR || HitW) && Cpu->ExecVaBloomDirty) {
      CSM_U32 Bw0 = (CSM_U32)(((Base2M >> 12) & 0xFFFFu) >> 6);
      for (CSM_U32 k = 0u; k < 8u; k++) {
        if (Cpu->ExecVaBloom[Bw0 + k] != 0ULL) {
          NeedExecFlush = CSM_TRUE;
          break;
        }
      }
    }
    if (!AnyRem) {
      Cpu->TlbLarge2MBankMask &= (CSM_U8)~(1u << Bank2M);
    }
  }

  CSM_U32 Bank4M = (CSM_U32)((LinearAddr >> 22) & 3u);
  if ((Cpu->TlbLarge4MBankMask & (CSM_U8)(1u << Bank4M)) != 0u) {
    CSM_U32  Sw = Bank4M * 16u;
    CSM_U32  Ew = Sw + 16u;
    CSM_U64  Base4M = LinearAddr & ~0x3FFFFFULL;
    CSM_BOOL AnyRem = CSM_FALSE;
    CSM_BOOL HitR = CsmTlbSweepLarge(Cpu->TlbRead,  Cpu->TlbReadDirty,  Sw, Ew, CSM_TLB_FLAG_LARGE_4M, Base4M, ~0x3FFFFFULL, &AnyRem);
    CSM_BOOL HitW = CsmTlbSweepLarge(Cpu->TlbWrite, Cpu->TlbWriteDirty, Sw, Ew, CSM_TLB_FLAG_LARGE_4M, Base4M, ~0x3FFFFFULL, &AnyRem);
    CSM_BOOL HitE = CsmTlbSweepLarge(Cpu->TlbExec,  Cpu->TlbExecDirty,  Sw, Ew, CSM_TLB_FLAG_LARGE_4M, Base4M, ~0x3FFFFFULL, &AnyRem);
    if (HitE) {
      NeedExecFlush = CSM_TRUE;
    } else if ((HitR || HitW) && Cpu->ExecVaBloomDirty) {
      CSM_U32 Bw0 = (CSM_U32)(((Base4M >> 12) & 0xFFFFu) >> 6);
      for (CSM_U32 k = 0u; k < 16u; k++) {
        if (Cpu->ExecVaBloom[Bw0 + k] != 0ULL) {
          NeedExecFlush = CSM_TRUE;
          break;
        }
      }
    }
    if (!AnyRem) {
      Cpu->TlbLarge4MBankMask &= (CSM_U8)~(1u << Bank4M);
    }
  }

  if (Cpu->TlbHasLarge1G) {
    CSM_U64  Base1G = LinearAddr & ~0x3FFFFFFFULL;
    CSM_BOOL AnyRem = CSM_FALSE;
    CSM_BOOL HitR = CsmTlbSweepLarge(Cpu->TlbRead,  Cpu->TlbReadDirty,  0u, CSM_TLB_ENTRIES / 64u, CSM_TLB_FLAG_LARGE_1G, Base1G, ~0x3FFFFFFFULL, &AnyRem);
    CSM_BOOL HitW = CsmTlbSweepLarge(Cpu->TlbWrite, Cpu->TlbWriteDirty, 0u, CSM_TLB_ENTRIES / 64u, CSM_TLB_FLAG_LARGE_1G, Base1G, ~0x3FFFFFFFULL, &AnyRem);
    CSM_BOOL HitE = CsmTlbSweepLarge(Cpu->TlbExec,  Cpu->TlbExecDirty,  0u, CSM_TLB_ENTRIES / 64u, CSM_TLB_FLAG_LARGE_1G, Base1G, ~0x3FFFFFFFULL, &AnyRem);
    if (HitE || ((HitR || HitW) && Cpu->ExecVaBloomDirty)) {
      NeedExecFlush = CSM_TRUE;
    }
    if (!AnyRem) {
      Cpu->TlbHasLarge1G = CSM_FALSE;
    }
  }

  if (NeedExecFlush) {
    Cpu->TlbGen++;
    Cpu->TlbGlobalGen++;
    if (Cpu->ExecVaBloomDirty) {
      CsmZeroMem(Cpu->ExecVaBloom, sizeof(Cpu->ExecVaBloom));
      Cpu->ExecVaBloomDirty = CSM_FALSE;
    }
  }
}

void CsmCpuUpdateMode(CSM_CPU_STATE *Cpu) {
  CSM_U32 Flags = 0;

  if ((Cpu->Cr0 & X86_CR0_PG) && (Cpu->Efer & X86_EFER_LME)) {
    Cpu->Efer |= X86_EFER_LMA;
  } else {
    Cpu->Efer &= ~X86_EFER_LMA;
  }

  if (Cpu->Cr0 & X86_CR0_PE) {
    Flags |= CSM_MODE_PE;
  }
  if (Cpu->Cr0 & X86_CR0_PG) {
    Flags |= CSM_MODE_PG;
  }
  if (Cpu->Efer & X86_EFER_LMA) {
    Flags |= CSM_MODE_LMA;
  }

  if ((Flags & CSM_MODE_LMA) && (Cpu->Seg[X86_SEG_CS].Attr & X86_SEG_ATTR_L)) {
    Flags |= CSM_MODE_CS64;
  } else if ((Flags & CSM_MODE_PE) && !(Flags & CSM_MODE_LMA) && (Cpu->Rflags & X86_FLAG_VM)) {
    Flags |= CSM_MODE_VM;
    Cpu->Cpl = 3u;
  } else if ((Flags & CSM_MODE_PE) && (Cpu->Seg[X86_SEG_CS].Attr & X86_SEG_ATTR_DB)) {
    Flags |= CSM_MODE_CS32;
  }

  if ((Flags & CSM_MODE_PE) && !(Flags & CSM_MODE_CS64) && !(Flags & CSM_MODE_VM) &&
      (Cpu->Seg[X86_SEG_SS].Attr & X86_SEG_ATTR_DB)) {
    Flags |= CSM_MODE_SS32;
  }

  Cpu->ModeFlags = Flags;
}

void CsmCpuReset(CSM_MACHINE *M) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  void *SavedHwMmu = Cpu->HwMmu;

  CsmZeroMem(Cpu, sizeof(*Cpu));
  Cpu->HwMmu = SavedHwMmu;

  // Initial x86 real-mode reset state
  Cpu->Regs[X86_RDX] = CSM_CPUID_SIGNATURE;
  Cpu->Rip           = 0x000000000000FFF0ULL;
  Cpu->Rflags        = 0x0000000000000002ULL;
  Cpu->Cr0           = 0x0000000060000010ULL;  // CD | NW | ET
  Cpu->Dr[6]         = 0x00000000FFFF0FF0ULL;
  Cpu->Dr[7]         = 0x0000000000000400ULL;

  for (CSM_U32 I = 0; I < 6u; I++) {
    Cpu->Seg[I].Selector = 0x0000u;
    Cpu->Seg[I].Base     = 0x00000000ULL;
    Cpu->Seg[I].Limit    = 0x0000FFFFu;
    Cpu->Seg[I].Attr     = 0x0093u;  // P=1, DPL=0, S=1, writable data, accessed
  }
  Cpu->Seg[X86_SEG_CS].Selector = 0xF000u;
  Cpu->Seg[X86_SEG_CS].Base     = 0x000F0000ULL;
  Cpu->Seg[X86_SEG_CS].Limit    = 0x0000FFFFu;
  Cpu->Seg[X86_SEG_CS].Attr     = 0x009Bu;  // P=1, DPL=0, S=1, readable code, accessed

  Cpu->Ldtr.Selector = 0x0000u;
  Cpu->Ldtr.Base     = 0x00000000ULL;
  Cpu->Ldtr.Limit    = 0x0000FFFFu;
  Cpu->Ldtr.Attr     = 0x0082u;  // P=1, S=0, LDT

  Cpu->Tr.Selector = 0x0000u;
  Cpu->Tr.Base     = 0x00000000ULL;
  Cpu->Tr.Limit    = 0x0000FFFFu;
  Cpu->Tr.Attr     = 0x008Bu;  // P=1, S=0, 32-bit busy TSS

  Cpu->GdtrBase  = 0x00000000ULL;
  Cpu->GdtrLimit = 0xFFFFu;
  Cpu->IdtrBase  = 0x00000000ULL;
  Cpu->IdtrLimit = 0xFFFFu;

  Cpu->FpuCw = 0x037Fu;
  Cpu->FpuSw = 0x0000u;
  Cpu->FpuTw = 0xFFFFu;
  Cpu->Mxcsr = 0x1F80u;

  Cpu->MsrApicBase    = 0x00000000FEE00900ULL;  // BSP | Global Enable | 0xFEE00000
  Cpu->MsrPat         = 0x0007040600070406ULL;
  Cpu->MsrMiscEnable  = 0x0000000000000001ULL;
  Cpu->MsrMtrrDefType = 0x0000000000000C06ULL;  // MTRR E | FE | default WB
  Cpu->Xcr0           = 0x0000000000000001ULL;

  Cpu->A20Enabled = 1u;
  Cpu->TsoActive  = M->TsoActive ? 1u : 0u;

  CsmCpuUpdateMode(Cpu);
  CsmTlbFlushAll(Cpu);
}

void CsmSmcNotifyWrite(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U32 Len) {
  if (Len == 0 || !M->CodePageBmp || M->CodePageCount == 0) {
    return;
  }

  CSM_U64 StartPage = PhysAddr & ~0xFFFULL;
  CSM_U64 EndPage   = (PhysAddr + (CSM_U64)Len - 1ULL) & ~0xFFFULL;
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);

  for (CSM_U64 Page = StartPage; ; Page += 4096ULL) {
    CSM_U64 Bit;
    if (CsmPhysToCodeBit(M, Page, &Bit)) {
      CSM_U8 Mask = (CSM_U8)(1u << (Bit & 7u));
      if ((__atomic_load_n(&M->CodePageBmp[Bit >> 3], __ATOMIC_ACQUIRE) & Mask) != 0) {
        __atomic_fetch_and(&M->CodePageBmp[Bit >> 3], (CSM_U8)~Mask, __ATOMIC_RELEASE);
        CsmJitInvalidatePage(M, Page);
        for (CSM_U32 I = 0; I < CSM_TLB_ENTRIES; I++) {
          if (Cpu->TlbExec[I].Tag != CSM_TLB_INVALID && Cpu->TlbExec[I].PhysPage == Page) {
            Cpu->TlbExec[I].Tag        = CSM_TLB_INVALID;
            Cpu->TlbExec[I].HostAddend = 0;
            Cpu->TlbExec[I].PhysPage   = 0;
            Cpu->TlbExec[I].Flags      = 0;
          }
          if (Cpu->TlbWrite[I].Tag != CSM_TLB_INVALID && Cpu->TlbWrite[I].PhysPage == Page) {
            Cpu->TlbWrite[I].Tag        = CSM_TLB_INVALID;
            Cpu->TlbWrite[I].HostAddend = 0;
            Cpu->TlbWrite[I].PhysPage   = 0;
            Cpu->TlbWrite[I].Flags      = 0;
          }
        }
      }
    }
    if (Page == EndPage) {
      break;
    }
  }
}

// ---------------------------------------------------------------------------
// Physical Memory & MMIO Routing
// ---------------------------------------------------------------------------

static CSM_U32 CsmMmioRead32Dispatch(CSM_MACHINE *M, CSM_U32 Kind, CSM_U32 OffAligned) {
  CSM_U32 Val;
  switch (Kind) {
    case 1u:
      CsmDevLock(M);
      Val = CsmAhciRead(M, OffAligned);
      CsmDevUnlock(M);
      return Val;
    case 2u:
      CsmDevLock(M);
      Val = CsmIoApicRead(M, OffAligned);
      CsmDevUnlock(M);
      return Val;
    case 3u:
      return (CSM_U32)CsmLapicRead(M, OffAligned);
    default:
      return 0xFFFFFFFFu;
  }
}

static void CsmMmioWrite32Dispatch(CSM_MACHINE *M, CSM_U32 Kind, CSM_U32 OffAligned, CSM_U32 Val) {
  switch (Kind) {
    case 1u:
      CsmDevLock(M);
      CsmAhciWrite(M, OffAligned, Val);
      CsmDevUnlock(M);
      break;
    case 2u:
      CsmDevLock(M);
      CsmIoApicWrite(M, OffAligned, Val);
      CsmDevUnlock(M);
      break;
    case 3u:
      CsmLapicWrite(M, OffAligned, Val);
      break;
    default:
      break;
  }
}

static CSM_U32 CsmMmioReadBytes32(CSM_MACHINE *M, CSM_U32 Kind, CSM_U32 Off, CSM_U32 Rem, CSM_U8 *Dst) {
  CSM_U32 Mis   = Off & 3u;
  CSM_U32 Chunk = CSM_MIN(Rem, 4u - Mis);
  CSM_U32 Val   = CsmMmioRead32Dispatch(M, Kind, Off & ~3u);
  CSM_U8  Tmp[4];
  CsmWriteLe32(Tmp, Val);
  CsmCopyMem(Dst, Tmp + Mis, Chunk);
  return Chunk;
}

static CSM_U32 CsmMmioWriteBytes32(CSM_MACHINE *M, CSM_U32 Kind, CSM_U32 Off, CSM_U32 Rem, const CSM_U8 *Src) {
  CSM_U32 Mis   = Off & 3u;
  CSM_U32 Chunk = CSM_MIN(Rem, 4u - Mis);
  CSM_U32 Aligned = Off & ~3u;
  CSM_U32 Val;

  if (Mis == 0 && Chunk == 4u) {
    Val = CsmReadLe32(Src);
  } else {
    CSM_U8 Tmp[4];
    CsmWriteLe32(Tmp, CsmMmioRead32Dispatch(M, Kind, Aligned));
    CsmCopyMem(Tmp + Mis, Src, Chunk);
    Val = CsmReadLe32(Tmp);
  }
  CsmMmioWrite32Dispatch(M, Kind, Aligned, Val);
  return Chunk;
}

static CSM_U32 CsmHpetReadBytes(CSM_MACHINE *M, CSM_U32 Off, CSM_U32 Rem, CSM_U8 *Dst) {
  if ((Off & 7u) == 0 && Rem >= 8u) {
    CSM_U64 Val = CsmHpetRead(M, Off, 8u);
    CsmWriteLe64(Dst, Val);
    return 8u;
  }
  if ((Off & 3u) == 0 && Rem >= 4u) {
    CSM_U64 Val = CsmHpetRead(M, Off, 4u);
    CsmWriteLe32(Dst, (CSM_U32)Val);
    return 4u;
  }
  CSM_U32 Mis   = Off & 3u;
  CSM_U32 Chunk = CSM_MIN(Rem, 4u - Mis);
  CSM_U64 Val   = CsmHpetRead(M, Off & ~3u, 4u);
  CSM_U8  Tmp[4];
  CsmWriteLe32(Tmp, (CSM_U32)Val);
  CsmCopyMem(Dst, Tmp + Mis, Chunk);
  return Chunk;
}

static CSM_U32 CsmHpetWriteBytes(CSM_MACHINE *M, CSM_U32 Off, CSM_U32 Rem, const CSM_U8 *Src) {
  if ((Off & 7u) == 0 && Rem >= 8u) {
    CsmHpetWrite(M, Off, 8u, CsmReadLe64(Src));
    return 8u;
  }
  if ((Off & 3u) == 0 && Rem >= 4u) {
    CsmHpetWrite(M, Off, 4u, (CSM_U64)CsmReadLe32(Src));
    return 4u;
  }
  CSM_U32 Mis   = Off & 3u;
  CSM_U32 Chunk = CSM_MIN(Rem, 4u - Mis);
  CSM_U32 Aligned = Off & ~3u;
  CSM_U8  Tmp[4];
  CsmWriteLe32(Tmp, (CSM_U32)CsmHpetRead(M, Aligned, 4u));
  CsmCopyMem(Tmp + Mis, Src, Chunk);
  CsmHpetWrite(M, Aligned, 4u, (CSM_U64)CsmReadLe32(Tmp));
  return Chunk;
}

static CSM_U32 CsmE1000ReadBytes(CSM_MACHINE *M, CSM_U32 Off, CSM_U32 Rem, CSM_U8 *Dst) {
  CSM_U32 Chunk = (Rem >= 4u && (Off & 3u) == 0u) ? 4u
                  : ((Rem >= 2u && (Off & 1u) == 0u) ? 2u : 1u);
  CSM_NET_BUS_OPS NetBus;
  CsmDevLock(M);
  CsmMakeNetBusOps(M, &NetBus);
  CSM_U32 Val = CsmE1000MmioRead(&M->E1000, &M->Host.Net, &NetBus, Off, Chunk);
  CsmDevUnlock(M);
  if (Chunk == 4u)      CsmWriteLe32(Dst, Val);
  else if (Chunk == 2u) CsmWriteLe16(Dst, (CSM_U16)Val);
  else                  Dst[0] = (CSM_U8)Val;
  return Chunk;
}

static CSM_U32 CsmE1000WriteBytes(CSM_MACHINE *M, CSM_U32 Off, CSM_U32 Rem, const CSM_U8 *Src) {
  CSM_U32 Chunk = (Rem >= 4u && (Off & 3u) == 0u) ? 4u
                  : ((Rem >= 2u && (Off & 1u) == 0u) ? 2u : 1u);
  CSM_U32 Val = (Chunk == 4u) ? CsmReadLe32(Src)
                : ((Chunk == 2u) ? (CSM_U32)CsmReadLe16(Src) : (CSM_U32)Src[0]);
  CSM_NET_BUS_OPS NetBus;
  CsmDevLock(M);
  CsmMakeNetBusOps(M, &NetBus);
  CsmE1000MmioWrite(&M->E1000, &M->Host.Net, &NetBus, Off, Chunk, Val);
  CsmDevUnlock(M);
  return Chunk;
}

static CSM_U32 CsmHdaReadBytes(CSM_MACHINE *M, CSM_U32 Off, CSM_U32 Rem, CSM_U8 *Dst) {
  CSM_U32 Chunk = (Rem >= 4u && (Off & 3u) == 0u) ? 4u
                  : ((Rem >= 2u && (Off & 1u) == 0u) ? 2u : 1u);
  CSM_AU_BUS_OPS HdaBus;
  CsmDevLock(M);
  CsmMakeAuBusOps(M, 4u, &HdaBus);
  CSM_U32 Val = CsmHdaMmioRead(&M->Hda, &HdaBus, Off, Chunk);
  CsmDevUnlock(M);
  if (Chunk == 4u)      CsmWriteLe32(Dst, Val);
  else if (Chunk == 2u) CsmWriteLe16(Dst, (CSM_U16)Val);
  else                  Dst[0] = (CSM_U8)Val;
  return Chunk;
}

static CSM_U32 CsmHdaWriteBytes(CSM_MACHINE *M, CSM_U32 Off, CSM_U32 Rem, const CSM_U8 *Src) {
  CSM_U32 Chunk = (Rem >= 4u && (Off & 3u) == 0u) ? 4u
                  : ((Rem >= 2u && (Off & 1u) == 0u) ? 2u : 1u);
  CSM_U32 Val = (Chunk == 4u) ? CsmReadLe32(Src)
                : ((Chunk == 2u) ? (CSM_U32)CsmReadLe16(Src) : (CSM_U32)Src[0]);
  CSM_AU_BUS_OPS HdaBus;
  CsmDevLock(M);
  CsmMakeAuBusOps(M, 4u, &HdaBus);
  CsmHdaMmioWrite(&M->Hda, &HdaBus, Off, Chunk, Val);
  CsmDevUnlock(M);
  return Chunk;
}

static CSM_U32 CsmXhciReadBytes(CSM_MACHINE *M, CSM_U32 Off, CSM_U32 Rem, CSM_U8 *Dst) {
  CSM_U32 Chunk = (Rem >= 8u && (Off & 7u) == 0u) ? 8u
                  : ((Rem >= 4u && (Off & 3u) == 0u) ? 4u
                     : ((Rem >= 2u && (Off & 1u) == 0u) ? 2u : 1u));
  CSM_AU_BUS_OPS XhciBus;
  CsmDevLock(M);
  CsmMakeAuBusOps(M, 2u, &XhciBus);
  CSM_U64 Val = CsmXhciMmioRead(&M->Xhci, &XhciBus, Off, Chunk);
  CsmDevUnlock(M);
  if (Chunk == 8u)      CsmWriteLe64(Dst, Val);
  else if (Chunk == 4u) CsmWriteLe32(Dst, (CSM_U32)Val);
  else if (Chunk == 2u) CsmWriteLe16(Dst, (CSM_U16)Val);
  else                  Dst[0] = (CSM_U8)Val;
  return Chunk;
}

static CSM_U32 CsmXhciWriteBytes(CSM_MACHINE *M, CSM_U32 Off, CSM_U32 Rem, const CSM_U8 *Src) {
  CSM_U32 Chunk = (Rem >= 8u && (Off & 7u) == 0u) ? 8u
                  : ((Rem >= 4u && (Off & 3u) == 0u) ? 4u
                     : ((Rem >= 2u && (Off & 1u) == 0u) ? 2u : 1u));
  CSM_U64 Val = (Chunk == 8u) ? CsmReadLe64(Src)
                : ((Chunk == 4u) ? (CSM_U64)CsmReadLe32(Src)
                   : ((Chunk == 2u) ? (CSM_U64)CsmReadLe16(Src) : (CSM_U64)Src[0]));
  CSM_AU_BUS_OPS XhciBus;
  CsmDevLock(M);
  CsmMakeAuBusOps(M, 2u, &XhciBus);
  CsmXhciMmioWrite(&M->Xhci, &XhciBus, Off, Chunk, Val);
  CsmDevUnlock(M);
  return Chunk;
}

static inline CSM_U64 CsmGetLapicBase(CSM_MACHINE *M, CSM_BOOL *EnabledOut) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if (Cpu->MsrApicBase == 0) {
    *EnabledOut = CSM_TRUE;
    return CSM_GPA_LAPIC_BASE;
  }
  *EnabledOut = (Cpu->MsrApicBase & 0x800ULL) != 0;
  return Cpu->MsrApicBase & 0x000000FFFFFFF000ULL;
}

static inline void CsmTsoBarrierAfterLoad(const CSM_MACHINE *M, const CSM_CPU_STATE *Cpu) {
#if defined(__aarch64__) || defined(_M_ARM64)
  if (M->NumVcpus > 1u && !Cpu->TsoActive) {
    __asm__ volatile ("dmb ishld" ::: "memory");
  }
#else
  (void)M; (void)Cpu;
#endif
}

static inline void CsmTsoBarrierBeforeStore(const CSM_MACHINE *M, const CSM_CPU_STATE *Cpu) {
#if defined(__aarch64__) || defined(_M_ARM64)
  if (M->NumVcpus > 1u && !Cpu->TsoActive) {
    __asm__ volatile ("dmb ishst" ::: "memory");
  }
#else
  (void)M; (void)Cpu;
#endif
}

// Single-copy atomic guest RAM load/store (Intel SDM Vol 3A §8.1.1) with ARM64 weak-order TSO barriers
static inline void CsmRamLoad(CSM_MACHINE *M, const CSM_CPU_STATE *Cpu,
                              void *Dst, const CSM_U8 *Src, CSM_U32 Size) {
  CSM_SIZE Addr = (CSM_SIZE)Src;
  if (Size == 8u && (Addr & 7u) == 0u) {
    CSM_U64 V = __atomic_load_n((const volatile CSM_U64 *)Src, __ATOMIC_RELAXED);
    CsmCopyMem(Dst, &V, 8u);
  } else if (Size == 4u && (Addr & 3u) == 0u) {
    CSM_U32 V = __atomic_load_n((const volatile CSM_U32 *)Src, __ATOMIC_RELAXED);
    CsmCopyMem(Dst, &V, 4u);
  } else if (Size == 2u && (Addr & 1u) == 0u) {
    CSM_U16 V = __atomic_load_n((const volatile CSM_U16 *)Src, __ATOMIC_RELAXED);
    CsmCopyMem(Dst, &V, 2u);
  } else if (Size == 1u) {
    *(CSM_U8 *)Dst = __atomic_load_n((const volatile CSM_U8 *)Src, __ATOMIC_RELAXED);
  } else {
    CsmCopyMem(Dst, Src, Size);
  }
  CsmTsoBarrierAfterLoad(M, Cpu);
}

static inline void CsmRamStore(CSM_MACHINE *M, const CSM_CPU_STATE *Cpu,
                               CSM_U8 *Dst, const void *Src, CSM_U32 Size) {
  CsmTsoBarrierBeforeStore(M, Cpu);
  CSM_SIZE Addr = (CSM_SIZE)Dst;
  if (Size == 8u && (Addr & 7u) == 0u) {
    CSM_U64 V;
    CsmCopyMem(&V, Src, 8u);
    __atomic_store_n((volatile CSM_U64 *)Dst, V, __ATOMIC_RELAXED);
  } else if (Size == 4u && (Addr & 3u) == 0u) {
    CSM_U32 V;
    CsmCopyMem(&V, Src, 4u);
    __atomic_store_n((volatile CSM_U32 *)Dst, V, __ATOMIC_RELAXED);
  } else if (Size == 2u && (Addr & 1u) == 0u) {
    CSM_U16 V;
    CsmCopyMem(&V, Src, 2u);
    __atomic_store_n((volatile CSM_U16 *)Dst, V, __ATOMIC_RELAXED);
  } else if (Size == 1u) {
    __atomic_store_n((volatile CSM_U8 *)Dst, *(const CSM_U8 *)Src, __ATOMIC_RELAXED);
  } else {
    CsmCopyMem(Dst, Src, Size);
  }
}

CSM_BOOL CsmPhysRead(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U32 Size, void *Out) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U8  *Dst = (CSM_U8 *)Out;
  CSM_U64 Addr = PhysAddr;
  CSM_U32 Rem  = Size;

  while (Rem > 0) {
    CSM_U32 Chunk = 0;

    // 1. Low RAM below VGA (0x00000 .. 0x9FFFF)
    if (Addr < CSM_GPA_VGA_MEM_BASE && Addr < M->LowRamSize) {
      CSM_U64 End = CSM_MIN(CSM_GPA_VGA_MEM_BASE, M->LowRamSize);
      Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, End - Addr);
      if (M->Ram) {
        CsmRamLoad(M, Cpu, Dst, M->Ram + Addr, Chunk);
      } else {
        CsmSetMem(Dst, 0xFFu, Chunk);
      }
    }
    // 2. VGA VRAM window (0xA0000 .. 0xBFFFF)
    else if (Addr >= CSM_GPA_VGA_MEM_BASE &&
             Addr < (CSM_GPA_VGA_MEM_BASE + CSM_GPA_VGA_MEM_SIZE)) {
      CSM_U64 End = CSM_GPA_VGA_MEM_BASE + CSM_GPA_VGA_MEM_SIZE;
      Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, End - Addr);
      if (M->Vram) {
        CSM_U64 Voff = Addr - CSM_GPA_VGA_MEM_BASE;
        if (!M->Vga.VbeEnabled && Addr < 0xB0000ULL &&
            (M->Vga.Gc[6] & 0x01u) != 0 && (M->Vga.Gc[5] & 0x40u) == 0) {
          CSM_U64 PEnd = CSM_MIN(0xB0000ULL, End);
          Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, PEnd - Addr);
          for (CSM_U32 bi = 0; bi < Chunk; bi++) {
            Dst[bi] = CsmVgaPlanarRead(M, (CSM_U32)(Voff + bi));
          }
        } else if (M->Vga.VbeEnabled && Addr < 0xB0000ULL && M->Vga.BgaRegs[5] != 0) {
          CSM_U64 BankOff = ((CSM_U64)M->Vga.BgaRegs[5] << 16) + Voff;
          CSM_U64 BankEnd = CSM_MIN(0xB0000ULL, End);
          Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, BankEnd - Addr);
          if (BankOff < CSM_GPA_LFB_SIZE) {
            CSM_U32 Avail = (CSM_U32)CSM_MIN((CSM_U64)Chunk, CSM_GPA_LFB_SIZE - BankOff);
            CsmCopyMem(Dst, M->Vram + BankOff, Avail);
            if (Avail < Chunk) {
              CsmSetMem(Dst + Avail, 0xFFu, Chunk - Avail);
            }
          } else {
            CsmSetMem(Dst, 0xFFu, Chunk);
          }
        } else {
          CsmCopyMem(Dst, M->Vram + Voff, Chunk);
        }
      } else {
        CsmSetMem(Dst, 0xFFu, Chunk);
      }
    }
    // 3. VGA Option ROM (0xC0000 .. 0xC7FFF, RO)
    else if (Addr >= CSM_GPA_VGAROM_BASE &&
             Addr < (CSM_GPA_VGAROM_BASE + CSM_GPA_VGAROM_SIZE)) {
      CSM_U64 End = CSM_GPA_VGAROM_BASE + CSM_GPA_VGAROM_SIZE;
      Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, End - Addr);
      if (M->VgaRom) {
        CsmCopyMem(Dst, M->VgaRom + (Addr - CSM_GPA_VGAROM_BASE), Chunk);
      } else {
        CsmSetMem(Dst, 0xFFu, Chunk);
      }
    }
    // 4. Upper-low RAM (0xC8000 .. 0xEFFFF; includes RSDP/SMBIOS at 0xE0000)
    else if (Addr >= (CSM_GPA_VGAROM_BASE + CSM_GPA_VGAROM_SIZE) &&
             Addr < CSM_GPA_BIOS_BASE && Addr < M->LowRamSize) {
      CSM_U64 End = CSM_MIN(CSM_GPA_BIOS_BASE, M->LowRamSize);
      Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, End - Addr);
      if (M->Ram) {
        CsmRamLoad(M, Cpu, Dst, M->Ram + Addr, Chunk);
      } else {
        CsmSetMem(Dst, 0xFFu, Chunk);
      }
    }
    // 5. Legacy BIOS ROM (0xF0000 .. 0xFFFFF, RO)
    else if (Addr >= CSM_GPA_BIOS_BASE &&
             Addr < (CSM_GPA_BIOS_BASE + CSM_GPA_BIOS_SIZE)) {
      CSM_U64 End = CSM_GPA_BIOS_BASE + CSM_GPA_BIOS_SIZE;
      Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, End - Addr);
      if (M->BiosRom) {
        CsmCopyMem(Dst, M->BiosRom + (Addr - CSM_GPA_BIOS_BASE), Chunk);
      } else {
        CsmSetMem(Dst, 0xFFu, Chunk);
      }
    }
    // 6. Extended Low RAM (0x100000 .. LowRamSize)
    else if (Addr >= CSM_GPA_EXT_RAM_BASE && Addr < M->LowRamSize) {
      Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, M->LowRamSize - Addr);
      if (M->Ram) {
        CsmRamLoad(M, Cpu, Dst, M->Ram + Addr, Chunk);
      } else {
        CsmSetMem(Dst, 0xFFu, Chunk);
      }
    }
    // 7. Linear Framebuffer (0xE0000000 .. +16 MiB)
    else if (Addr >= CSM_GPA_LFB_BASE &&
             Addr < (CSM_GPA_LFB_BASE + CSM_GPA_LFB_SIZE)) {
      CSM_U64 End = CSM_GPA_LFB_BASE + CSM_GPA_LFB_SIZE;
      Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, End - Addr);
      if (M->Vram) {
        CsmCopyMem(Dst, M->Vram + (Addr - CSM_GPA_LFB_BASE), Chunk);
      } else {
        CsmSetMem(Dst, 0xFFu, Chunk);
      }
    }
    // 8. AHCI ABAR MMIO
    else if (Addr >= CSM_GPA_AHCI_ABAR &&
             Addr < (CSM_GPA_AHCI_ABAR + CSM_GPA_AHCI_SIZE)) {
      Chunk = CsmMmioReadBytes32(M, 1u, (CSM_U32)(Addr - CSM_GPA_AHCI_ABAR), Rem, Dst);
    }
    // 8b. Intel 82540EM e1000 NIC MMIO
    else if (!M->Host.DisableNic && M->E1000MmioBase != 0ULL &&
             Addr >= M->E1000MmioBase &&
             Addr < (M->E1000MmioBase + CSM_GPA_E1000_MMIO_SIZE)) {
      Chunk = CsmE1000ReadBytes(M, (CSM_U32)(Addr - M->E1000MmioBase), Rem, Dst);
    }
    // 8c. Intel ICH6 High Definition Audio MMIO
    else if (!M->Host.DisableAudio && M->HdaMmioBase != 0ULL &&
             Addr >= M->HdaMmioBase &&
             Addr < (M->HdaMmioBase + CSM_GPA_HDA_MMIO_SIZE)) {
      Chunk = CsmHdaReadBytes(M, (CSM_U32)(Addr - M->HdaMmioBase), Rem, Dst);
    }
    // 8d. QEMU xHCI USB 3.0 Host Controller MMIO
    else if (!M->Host.DisableUsb && M->XhciMmioBase != 0ULL &&
             Addr >= M->XhciMmioBase &&
             Addr < (M->XhciMmioBase + CSM_GPA_XHCI_MMIO_SIZE)) {
      Chunk = CsmXhciReadBytes(M, (CSM_U32)(Addr - M->XhciMmioBase), Rem, Dst);
    }
    // 9. I/O APIC MMIO
    else if (Addr >= CSM_GPA_IOAPIC_BASE &&
             Addr < (CSM_GPA_IOAPIC_BASE + 0x1000ULL)) {
      Chunk = CsmMmioReadBytes32(M, 2u, (CSM_U32)(Addr - CSM_GPA_IOAPIC_BASE), Rem, Dst);
    }
    // 10. HPET MMIO
    else if (Addr >= CSM_GPA_HPET_BASE &&
             Addr < (CSM_GPA_HPET_BASE + 0x1000ULL)) {
      Chunk = CsmHpetReadBytes(M, (CSM_U32)(Addr - CSM_GPA_HPET_BASE), Rem, Dst);
    }
    // 11. High RAM (>= 4 GiB)
    else if (Addr >= CSM_GPA_HIGH_RAM_BASE &&
             (Addr - CSM_GPA_HIGH_RAM_BASE) < M->HighRamSize) {
      CSM_U64 HighOff = Addr - CSM_GPA_HIGH_RAM_BASE;
      Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, M->HighRamSize - HighOff);
      if (M->Ram) {
        CsmRamLoad(M, Cpu, Dst, M->Ram + M->LowRamSize + HighOff, Chunk);
      } else {
        CsmSetMem(Dst, 0xFFu, Chunk);
      }
    } else {
      // 12. Check Local APIC MMIO (relocatable via IA32_APIC_BASE)
      CSM_BOOL LapicOn = CSM_FALSE;
      CSM_U64  LapicBase = CsmGetLapicBase(M, &LapicOn);
      if (LapicOn && Addr >= LapicBase && Addr < (LapicBase + 0x1000ULL)) {
        Chunk = CsmMmioReadBytes32(M, 3u, (CSM_U32)(Addr - LapicBase), Rem, Dst);
      } else {
        // Unmapped MMIO: return 0xFF bytes up to next page boundary (or Rem)
        CSM_U64 PageRem = 4096ULL - (Addr & 0xFFFULL);
        Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, PageRem);
        CsmSetMem(Dst, 0xFFu, Chunk);
      }
    }

    Addr += Chunk;
    Dst  += Chunk;
    Rem  -= Chunk;
  }

  return CSM_TRUE;
}

CSM_BOOL CsmPhysWrite(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U32 Size, const void *In) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  const CSM_U8 *Src = (const CSM_U8 *)In;
  CSM_U64      Addr = PhysAddr;
  CSM_U32      Rem  = Size;

  while (Rem > 0) {
    CSM_U32 Chunk = 0;

    // 1. Low RAM below VGA (0x00000 .. 0x9FFFF)
    if (Addr < CSM_GPA_VGA_MEM_BASE && Addr < M->LowRamSize) {
      CSM_U64 End = CSM_MIN(CSM_GPA_VGA_MEM_BASE, M->LowRamSize);
      Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, End - Addr);
      if (M->Ram) {
        CsmRamStore(M, Cpu, M->Ram + Addr, Src, Chunk);
        CsmSmcNotifyWrite(M, Addr, Chunk);
      }
    }
    // 2. VGA VRAM window (0xA0000 .. 0xBFFFF)
    else if (Addr >= CSM_GPA_VGA_MEM_BASE &&
             Addr < (CSM_GPA_VGA_MEM_BASE + CSM_GPA_VGA_MEM_SIZE)) {
      CSM_U64 End = CSM_GPA_VGA_MEM_BASE + CSM_GPA_VGA_MEM_SIZE;
      Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, End - Addr);
      if (M->Vram) {
        CSM_U64 Voff = Addr - CSM_GPA_VGA_MEM_BASE;
        if (!M->Vga.VbeEnabled && Addr < 0xB0000ULL &&
            (M->Vga.Gc[6] & 0x01u) != 0 && (M->Vga.Gc[5] & 0x40u) == 0) {
          CSM_U64 PEnd = CSM_MIN(0xB0000ULL, End);
          Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, PEnd - Addr);
          for (CSM_U32 bi = 0; bi < Chunk; bi++) {
            CsmVgaPlanarWrite(M, (CSM_U32)(Voff + bi), Src[bi]);
          }
        } else if (M->Vga.VbeEnabled && Addr < 0xB0000ULL && M->Vga.BgaRegs[5] != 0) {
          CSM_U64 BankOff = ((CSM_U64)M->Vga.BgaRegs[5] << 16) + Voff;
          CSM_U64 BankEnd = CSM_MIN(0xB0000ULL, End);
          Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, BankEnd - Addr);
          if (BankOff < CSM_GPA_LFB_SIZE) {
            CSM_U32 Avail = (CSM_U32)CSM_MIN((CSM_U64)Chunk, CSM_GPA_LFB_SIZE - BankOff);
            CsmCopyMem(M->Vram + BankOff, Src, Avail);
          }
        } else {
          CsmCopyMem(M->Vram + Voff, Src, Chunk);
        }
        M->Vga.Dirty = CSM_TRUE;
      }
    }
    // 3. VGA Option ROM (0xC0000 .. 0xC7FFF, RO - writes ignored)
    else if (Addr >= CSM_GPA_VGAROM_BASE &&
             Addr < (CSM_GPA_VGAROM_BASE + CSM_GPA_VGAROM_SIZE)) {
      CSM_U64 End = CSM_GPA_VGAROM_BASE + CSM_GPA_VGAROM_SIZE;
      Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, End - Addr);
    }
    // 4. Upper-low RAM (0xC8000 .. 0xEFFFF; RSDP/SMBIOS writable RAM)
    else if (Addr >= (CSM_GPA_VGAROM_BASE + CSM_GPA_VGAROM_SIZE) &&
             Addr < CSM_GPA_BIOS_BASE && Addr < M->LowRamSize) {
      CSM_U64 End = CSM_MIN(CSM_GPA_BIOS_BASE, M->LowRamSize);
      Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, End - Addr);
      if (M->Ram) {
        CsmRamStore(M, Cpu, M->Ram + Addr, Src, Chunk);
        CsmSmcNotifyWrite(M, Addr, Chunk);
      }
    }
    // 5. Legacy BIOS ROM (0xF0000 .. 0xFFFFF, RO - writes ignored)
    else if (Addr >= CSM_GPA_BIOS_BASE &&
             Addr < (CSM_GPA_BIOS_BASE + CSM_GPA_BIOS_SIZE)) {
      CSM_U64 End = CSM_GPA_BIOS_BASE + CSM_GPA_BIOS_SIZE;
      Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, End - Addr);
    }
    // 6. Extended Low RAM (0x100000 .. LowRamSize)
    else if (Addr >= CSM_GPA_EXT_RAM_BASE && Addr < M->LowRamSize) {
      Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, M->LowRamSize - Addr);
      if (M->Ram) {
        CsmRamStore(M, Cpu, M->Ram + Addr, Src, Chunk);
        CsmSmcNotifyWrite(M, Addr, Chunk);
      }
    }
    // 7. Linear Framebuffer (0xE0000000 .. +16 MiB)
    else if (Addr >= CSM_GPA_LFB_BASE &&
             Addr < (CSM_GPA_LFB_BASE + CSM_GPA_LFB_SIZE)) {
      CSM_U64 End = CSM_GPA_LFB_BASE + CSM_GPA_LFB_SIZE;
      Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, End - Addr);
      if (M->Vram) {
        CsmCopyMem(M->Vram + (Addr - CSM_GPA_LFB_BASE), Src, Chunk);
        M->Vga.Dirty = CSM_TRUE;
      }
    }
    // 8. AHCI ABAR MMIO
    else if (Addr >= CSM_GPA_AHCI_ABAR &&
             Addr < (CSM_GPA_AHCI_ABAR + CSM_GPA_AHCI_SIZE)) {
      Chunk = CsmMmioWriteBytes32(M, 1u, (CSM_U32)(Addr - CSM_GPA_AHCI_ABAR), Rem, Src);
    }
    // 8b. Intel 82540EM e1000 NIC MMIO
    else if (!M->Host.DisableNic && M->E1000MmioBase != 0ULL &&
             Addr >= M->E1000MmioBase &&
             Addr < (M->E1000MmioBase + CSM_GPA_E1000_MMIO_SIZE)) {
      Chunk = CsmE1000WriteBytes(M, (CSM_U32)(Addr - M->E1000MmioBase), Rem, Src);
    }
    // 8c. Intel ICH6 High Definition Audio MMIO
    else if (!M->Host.DisableAudio && M->HdaMmioBase != 0ULL &&
             Addr >= M->HdaMmioBase &&
             Addr < (M->HdaMmioBase + CSM_GPA_HDA_MMIO_SIZE)) {
      Chunk = CsmHdaWriteBytes(M, (CSM_U32)(Addr - M->HdaMmioBase), Rem, Src);
    }
    // 8d. QEMU xHCI USB 3.0 Host Controller MMIO
    else if (!M->Host.DisableUsb && M->XhciMmioBase != 0ULL &&
             Addr >= M->XhciMmioBase &&
             Addr < (M->XhciMmioBase + CSM_GPA_XHCI_MMIO_SIZE)) {
      Chunk = CsmXhciWriteBytes(M, (CSM_U32)(Addr - M->XhciMmioBase), Rem, Src);
    }
    // 9. I/O APIC MMIO
    else if (Addr >= CSM_GPA_IOAPIC_BASE &&
             Addr < (CSM_GPA_IOAPIC_BASE + 0x1000ULL)) {
      Chunk = CsmMmioWriteBytes32(M, 2u, (CSM_U32)(Addr - CSM_GPA_IOAPIC_BASE), Rem, Src);
    }
    // 10. HPET MMIO
    else if (Addr >= CSM_GPA_HPET_BASE &&
             Addr < (CSM_GPA_HPET_BASE + 0x1000ULL)) {
      Chunk = CsmHpetWriteBytes(M, (CSM_U32)(Addr - CSM_GPA_HPET_BASE), Rem, Src);
    }
    // 11. High RAM (>= 4 GiB)
    else if (Addr >= CSM_GPA_HIGH_RAM_BASE &&
             (Addr - CSM_GPA_HIGH_RAM_BASE) < M->HighRamSize) {
      CSM_U64 HighOff = Addr - CSM_GPA_HIGH_RAM_BASE;
      Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, M->HighRamSize - HighOff);
      if (M->Ram) {
        CsmRamStore(M, Cpu, M->Ram + M->LowRamSize + HighOff, Src, Chunk);
        CsmSmcNotifyWrite(M, Addr, Chunk);
      }
    } else {
      // 12. Check Local APIC MMIO
      CSM_BOOL LapicOn = CSM_FALSE;
      CSM_U64  LapicBase = CsmGetLapicBase(M, &LapicOn);
      if (LapicOn && Addr >= LapicBase && Addr < (LapicBase + 0x1000ULL)) {
        Chunk = CsmMmioWriteBytes32(M, 3u, (CSM_U32)(Addr - LapicBase), Rem, Src);
      } else {
        // Unmapped MMIO: writes ignored
        CSM_U64 PageRem = 4096ULL - (Addr & 0xFFFULL);
        Chunk = (CSM_U32)CSM_MIN((CSM_U64)Rem, PageRem);
      }
    }

    Addr += Chunk;
    Src  += Chunk;
    Rem  -= Chunk;
  }

  return CSM_TRUE;
}

CSM_U8 CsmPhysRead8(CSM_MACHINE *M, CSM_U64 PhysAddr) {
  if (CSM_LIKELY(M->Ram && PhysAddr >= CSM_GPA_EXT_RAM_BASE && PhysAddr < M->LowRamSize)) {
    CSM_U8 V = __atomic_load_n((const volatile CSM_U8 *)(M->Ram + PhysAddr), __ATOMIC_RELAXED);
    CsmTsoBarrierAfterLoad(M, CsmCurCpu(M));
    return V;
  }
  CSM_U8 V = 0xFFu;
  CsmPhysRead(M, PhysAddr, 1u, &V);
  return V;
}

CSM_U16 CsmPhysRead16(CSM_MACHINE *M, CSM_U64 PhysAddr) {
  if (CSM_LIKELY(M->Ram && PhysAddr >= CSM_GPA_EXT_RAM_BASE &&
                 PhysAddr < M->LowRamSize && (M->LowRamSize - PhysAddr) >= 2ULL)) {
    CSM_U16 V;
    CsmRamLoad(M, CsmCurCpu(M), &V, M->Ram + PhysAddr, 2u);
    return V;
  }
  CSM_U8 Buf[2] = { 0xFFu, 0xFFu };
  CsmPhysRead(M, PhysAddr, 2u, Buf);
  return CsmReadLe16(Buf);
}

CSM_U32 CsmPhysRead32(CSM_MACHINE *M, CSM_U64 PhysAddr) {
  if (CSM_LIKELY(M->Ram && PhysAddr >= CSM_GPA_EXT_RAM_BASE &&
                 PhysAddr < M->LowRamSize && (M->LowRamSize - PhysAddr) >= 4ULL)) {
    CSM_U32 V;
    CsmRamLoad(M, CsmCurCpu(M), &V, M->Ram + PhysAddr, 4u);
    return V;
  }
  CSM_U8 Buf[4] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu };
  CsmPhysRead(M, PhysAddr, 4u, Buf);
  return CsmReadLe32(Buf);
}

CSM_U64 CsmPhysRead64(CSM_MACHINE *M, CSM_U64 PhysAddr) {
  if (CSM_LIKELY(M->Ram && PhysAddr >= CSM_GPA_EXT_RAM_BASE &&
                 PhysAddr < M->LowRamSize && (M->LowRamSize - PhysAddr) >= 8ULL)) {
    CSM_U64 V;
    CsmRamLoad(M, CsmCurCpu(M), &V, M->Ram + PhysAddr, 8u);
    return V;
  }
  CSM_U8 Buf[8] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu };
  CsmPhysRead(M, PhysAddr, 8u, Buf);
  return CsmReadLe64(Buf);
}

void CsmPhysWrite8(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U8 Val) {
  if (CSM_LIKELY(M->Ram && PhysAddr >= CSM_GPA_EXT_RAM_BASE && PhysAddr < M->LowRamSize)) {
    CsmTsoBarrierBeforeStore(M, CsmCurCpu(M));
    __atomic_store_n((volatile CSM_U8 *)(M->Ram + PhysAddr), Val, __ATOMIC_RELAXED);
    CsmSmcNotifyWrite(M, PhysAddr, 1u);
    return;
  }
  CsmPhysWrite(M, PhysAddr, 1u, &Val);
}

void CsmPhysWrite16(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U16 Val) {
  if (CSM_LIKELY(M->Ram && PhysAddr >= CSM_GPA_EXT_RAM_BASE &&
                 PhysAddr < M->LowRamSize && (M->LowRamSize - PhysAddr) >= 2ULL)) {
    CsmRamStore(M, CsmCurCpu(M), M->Ram + PhysAddr, &Val, 2u);
    CsmSmcNotifyWrite(M, PhysAddr, 2u);
    return;
  }
  CSM_U8 Buf[2];
  CsmWriteLe16(Buf, Val);
  CsmPhysWrite(M, PhysAddr, 2u, Buf);
}

void CsmPhysWrite32(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U32 Val) {
  if (CSM_LIKELY(M->Ram && PhysAddr >= CSM_GPA_EXT_RAM_BASE &&
                 PhysAddr < M->LowRamSize && (M->LowRamSize - PhysAddr) >= 4ULL)) {
    CsmRamStore(M, CsmCurCpu(M), M->Ram + PhysAddr, &Val, 4u);
    CsmSmcNotifyWrite(M, PhysAddr, 4u);
    return;
  }
  CSM_U8 Buf[4];
  CsmWriteLe32(Buf, Val);
  CsmPhysWrite(M, PhysAddr, 4u, Buf);
}

void CsmPhysWrite64(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U64 Val) {
  if (CSM_LIKELY(M->Ram && PhysAddr >= CSM_GPA_EXT_RAM_BASE &&
                 PhysAddr < M->LowRamSize && (M->LowRamSize - PhysAddr) >= 8ULL)) {
    CsmRamStore(M, CsmCurCpu(M), M->Ram + PhysAddr, &Val, 8u);
    CsmSmcNotifyWrite(M, PhysAddr, 8u);
    return;
  }
  CSM_U8 Buf[8];
  CsmWriteLe64(Buf, Val);
  CsmPhysWrite(M, PhysAddr, 8u, Buf);
}

// ---------------------------------------------------------------------------
// Exception Latching
// ---------------------------------------------------------------------------

void CsmRaiseException(CSM_MACHINE *M, CSM_U8 Vector, CSM_BOOL HasCode, CSM_U32 Code) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if (Cpu->ExcPending) {
    return;
  }
  Cpu->ExcPending   = CSM_TRUE;
  Cpu->ExcVector    = Vector;
  Cpu->ExcHasCode   = HasCode;
  Cpu->ExcErrorCode = Code;
}

void CsmRaisePageFault(CSM_MACHINE *M, CSM_U64 Cr2, CSM_U32 ErrorCode) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if (Cpu->ExcPending) {
    return;
  }
  Cpu->ExcPending   = CSM_TRUE;
  Cpu->ExcVector    = X86_EXC_PF;
  Cpu->ExcHasCode   = CSM_TRUE;
  Cpu->ExcErrorCode = ErrorCode;
  Cpu->ExcCr2       = Cr2;
  Cpu->Cr2          = Cr2;
}

// ---------------------------------------------------------------------------
// Paging & Software TLB Fill (Long Mode 4-level, 32-bit PAE, 32-bit Legacy)
// ---------------------------------------------------------------------------

static void CsmTlbInsert(CSM_MACHINE *M, CSM_U64 LinearAddr, CSM_U64 PhysAddr,
                         CSM_BOOL IsWrite, CSM_BOOL IsExec, CSM_BOOL IsUser,
                         CSM_BOOL EffUser, CSM_BOOL CanWrite, CSM_BOOL IsGlobal,
                         CSM_U32 LargeFlag) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U64 PhysPage   = PhysAddr & ~0xFFFULL;
  CSM_U8  *HostPtr   = CsmPhysGetRamPagePtr(M, PhysPage);
  CSM_BOOL IsLfb     = CSM_FALSE;

  // Also cache Bochs/VBE linear framebuffer (0xE0000000..0xE0FFFFFF) in Read/Write TLB
  // so guest GUI/fbdev/GOP pixel blits execute natively at full JIT speed without MMIO bails!
  if (!HostPtr && !IsExec && M->Vram != NULL &&
      PhysPage >= CSM_GPA_LFB_BASE &&
      PhysPage + 4096ULL <= (CSM_GPA_LFB_BASE + CSM_GPA_LFB_SIZE)) {
    HostPtr = M->Vram + (PhysPage - CSM_GPA_LFB_BASE);
    IsLfb   = CSM_TRUE;
    if (IsWrite) {
      M->Vga.LfbTlbMapped = CSM_TRUE;
      M->Vga.Dirty        = CSM_TRUE;
    }
  }

  // Only cache entries backed by plain writable RAM or LFB VRAM
  if (!HostPtr) {
    return;
  }

  CSM_BOOL IsCode = (!IsLfb) && CsmIsCodePage(M, PhysPage);
  if (IsWrite && (!CanWrite || IsCode)) {
    // Do not cache non-writable or SMC-protected code pages in TlbWrite so fast-path writes trap cleanly
    return;
  }

  CSM_U32 Idx = (CSM_U32)((LinearAddr >> 12) & CSM_TLB_MASK);
  CSM_U64 PageVa = LinearAddr & ~0xFFFULL;
  CSM_U64 Tag = PageVa | (IsUser ? 1ULL : 0ULL);
  CSM_U32 Flags = CSM_TLB_FLAG_RAM | LargeFlag;

  if (IsGlobal && (Cpu->Cr4 & X86_CR4_PGE)) {
    Flags |= CSM_TLB_FLAG_GLOBAL;
  }
  if (EffUser) {
    Flags |= CSM_TLB_FLAG_USER;
  }
  if (CanWrite && !IsCode) {
    Flags |= CSM_TLB_FLAG_WRITABLE;
  }
  if (LargeFlag == CSM_TLB_FLAG_LARGE_2M) {
    Cpu->TlbLarge2MBankMask |= (CSM_U8)(1u << ((LinearAddr >> 21) & 7u));
  } else if (LargeFlag == CSM_TLB_FLAG_LARGE_4M) {
    Cpu->TlbLarge4MBankMask |= (CSM_U8)(1u << ((LinearAddr >> 22) & 3u));
  } else if (LargeFlag == CSM_TLB_FLAG_LARGE_1G) {
    Cpu->TlbHasLarge1G = CSM_TRUE;
  }

  CSM_TLB_ENTRY *Entry;
  if (IsExec) {
    Entry = &Cpu->TlbExec[Idx];
    Cpu->TlbExecDirty[Idx >> 6] |= (1ULL << (Idx & 63u));
  } else if (IsWrite) {
    Entry = &Cpu->TlbWrite[Idx];
    Cpu->TlbWriteDirty[Idx >> 6] |= (1ULL << (Idx & 63u));
  } else {
    Entry = &Cpu->TlbRead[Idx];
    Cpu->TlbReadDirty[Idx >> 6] |= (1ULL << (Idx & 63u));
  }

  Entry->Tag        = Tag;
  Entry->HostAddend = (CSM_U64)(CSM_SIZE)HostPtr - PageVa;
  Entry->PhysPage   = PhysPage;
  Entry->Flags      = Flags;
}

static CSM_BOOL CsmCheckPagePerms(CSM_MACHINE *M, CSM_U64 FaultAddr,
                                  CSM_BOOL IsWrite, CSM_BOOL IsExec, CSM_BOOL IsUser,
                                  CSM_BOOL EffRw, CSM_BOOL EffUs, CSM_BOOL EffNx,
                                  CSM_BOOL UseNxBit, CSM_BOOL *CanWriteOut) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U32 BaseErr = X86_PF_P |
                    (IsWrite ? X86_PF_W : 0u) |
                    (IsUser  ? X86_PF_U : 0u) |
                    ((IsExec && UseNxBit) ? X86_PF_I : 0u);

  if (IsUser && !EffUs) {
    CsmRaisePageFault(M, FaultAddr, BaseErr);
    return CSM_FALSE;
  }

  CSM_BOOL CanWrite = EffRw || (!IsUser && !(Cpu->Cr0 & X86_CR0_WP));
  if (IsWrite && !CanWrite) {
    CsmRaisePageFault(M, FaultAddr, BaseErr);
    return CSM_FALSE;
  }

  if (IsExec && UseNxBit && EffNx) {
    CsmRaisePageFault(M, FaultAddr, BaseErr);
    return CSM_FALSE;
  }

  // SMEP: supervisor instruction fetch from user page
  if (!IsUser && EffUs && IsExec && (Cpu->Cr4 & X86_CR4_SMEP)) {
    CsmRaisePageFault(M, FaultAddr, BaseErr | X86_PF_I);
    return CSM_FALSE;
  }

  // SMAP: supervisor data access to user page when RFLAGS.AC == 0
  if (!IsUser && EffUs && !IsExec && (Cpu->Cr4 & X86_CR4_SMAP) && !(Cpu->Rflags & X86_FLAG_AC)) {
    CsmRaisePageFault(M, FaultAddr, BaseErr);
    return CSM_FALSE;
  }

  *CanWriteOut = CanWrite;
  return CSM_TRUE;
}

static inline CSM_U8 *CsmPhysRamEntryPtr(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U64 Size) {
  if (!M || !M->Ram || (PhysAddr & (Size - 1ULL)) != 0ULL) {
    return NULL;
  }
  if (PhysAddr + Size <= M->LowRamSize &&
      (PhysAddr + Size <= CSM_GPA_VGA_MEM_BASE ||
       (PhysAddr >= (CSM_GPA_VGAROM_BASE + CSM_GPA_VGAROM_SIZE) && PhysAddr + Size <= CSM_GPA_BIOS_BASE) ||
       PhysAddr >= CSM_GPA_EXT_RAM_BASE)) {
    return M->Ram + PhysAddr;
  }
  if (PhysAddr >= CSM_GPA_HIGH_RAM_BASE &&
      (PhysAddr - CSM_GPA_HIGH_RAM_BASE) + Size <= M->HighRamSize) {
    return M->Ram + M->LowRamSize + (PhysAddr - CSM_GPA_HIGH_RAM_BASE);
  }
  return NULL;
}

static inline CSM_U64 CsmPhysReadPte64(CSM_MACHINE *M, CSM_U64 PhysAddr) {
  CSM_U8 *P = CsmPhysRamEntryPtr(M, PhysAddr, 8ULL);
  if (CSM_LIKELY(P != NULL)) {
    return __atomic_load_n((const volatile CSM_U64 *)P, __ATOMIC_ACQUIRE);
  }
  return CsmPhysRead64(M, PhysAddr);
}

static inline CSM_U32 CsmPhysReadPte32(CSM_MACHINE *M, CSM_U64 PhysAddr) {
  CSM_U8 *P = CsmPhysRamEntryPtr(M, PhysAddr, 4ULL);
  if (CSM_LIKELY(P != NULL)) {
    return __atomic_load_n((const volatile CSM_U32 *)P, __ATOMIC_ACQUIRE);
  }
  return CsmPhysRead32(M, PhysAddr);
}

// Hardware-faithful atomic A/D update via CAS: never corrupts a concurrently cleared/transition Windows PTE!
static inline CSM_BOOL CsmPhysSetPteAd64(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U64 Expected, CSM_U64 Bits) {
  CSM_U8 *P = CsmPhysRamEntryPtr(M, PhysAddr, 8ULL);
  if (CSM_LIKELY(P != NULL)) {
    CSM_U64 Exp = Expected;
    return __atomic_compare_exchange_n((volatile CSM_U64 *)P, &Exp, Expected | Bits,
                                       CSM_FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  }
  CSM_U64 V = CsmPhysRead64(M, PhysAddr);
  if (V != Expected) {
    return CSM_FALSE;
  }
  CsmPhysWrite64(M, PhysAddr, V | Bits);
  return CSM_TRUE;
}

static inline CSM_BOOL CsmPhysSetPteAd32(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U32 Expected, CSM_U32 Bits) {
  CSM_U8 *P = CsmPhysRamEntryPtr(M, PhysAddr, 4ULL);
  if (CSM_LIKELY(P != NULL)) {
    CSM_U32 Exp = Expected;
    return __atomic_compare_exchange_n((volatile CSM_U32 *)P, &Exp, Expected | Bits,
                                       CSM_FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  }
  CSM_U32 V = CsmPhysRead32(M, PhysAddr);
  if (V != Expected) {
    return CSM_FALSE;
  }
  CsmPhysWrite32(M, PhysAddr, V | Bits);
  return CSM_TRUE;
}

CSM_BOOL CsmLinearTranslate(CSM_MACHINE *M, CSM_U64 LinearAddr, CSM_BOOL IsWrite,
                            CSM_BOOL IsExec, CSM_BOOL IsUser, CSM_U64 *PhysOut) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U64 Lin = LinearAddr;

  if (!Cpu->A20Enabled) {
    Lin &= ~(1ULL << 20);
  }

  // Paging disabled: identity mapping
  if (!(Cpu->Cr0 & X86_CR0_PG)) {
    CSM_U64 Phys = Lin & 0xFFFFFFFFULL;
    *PhysOut = Phys;
    CsmTlbInsert(M, Lin, Phys, IsWrite, IsExec, IsUser, CSM_TRUE, CSM_TRUE, CSM_FALSE, 0u);
    return CSM_TRUE;
  }

  CSM_BOOL Nxe = (Cpu->Efer & X86_EFER_NXE) != 0;

  // -------------------------------------------------------------------------
  // Mode 1: 64-bit 4-Level Long Mode Paging (EFER.LMA == 1)
  // -------------------------------------------------------------------------
  if (Cpu->Efer & X86_EFER_LMA) {
    if (!CsmIsCanonical(Lin)) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }

    CSM_U32 NotPresentErr = (IsWrite ? X86_PF_W : 0u) |
                            (IsUser  ? X86_PF_U : 0u) |
                            ((IsExec && (Nxe || (Cpu->Cr4 & X86_CR4_SMEP))) ? X86_PF_I : 0u);
    CSM_BOOL UseNxBit = Nxe || ((Cpu->Cr4 & X86_CR4_SMEP) != 0);

    for (CSM_U32 WalkRetry = 0u; WalkRetry < 16u; WalkRetry++) {
      // Level 4: PML4E
      CSM_U64 Pml4Addr = (Cpu->Cr3 & CSM_PTE_ADDR_MASK) + (((Lin >> 39) & 0x1FFULL) << 3);
      CSM_U64 Pml4e    = CsmPhysReadPte64(M, Pml4Addr);
      if (!(Pml4e & CSM_PTE_P)) {
        CsmRaisePageFault(M, Lin, NotPresentErr);
        return CSM_FALSE;
      }
      if ((Pml4e & CSM_PTE_PS) || (!Nxe && (Pml4e & CSM_PTE_NX))) {
        CsmRaisePageFault(M, Lin, NotPresentErr | X86_PF_P | X86_PF_RSVD);
        return CSM_FALSE;
      }

      // Level 3: PDPTE
      CSM_U64 PdptAddr = (Pml4e & CSM_PTE_ADDR_MASK) + (((Lin >> 30) & 0x1FFULL) << 3);
      CSM_U64 Pdpte    = CsmPhysReadPte64(M, PdptAddr);
      if (!(Pdpte & CSM_PTE_P)) {
        CsmRaisePageFault(M, Lin, NotPresentErr);
        return CSM_FALSE;
      }
      if (!Nxe && (Pdpte & CSM_PTE_NX)) {
        CsmRaisePageFault(M, Lin, NotPresentErr | X86_PF_P | X86_PF_RSVD);
        return CSM_FALSE;
      }

      // 1 GiB Page (PDPTE.PS == 1)
      if (Pdpte & CSM_PTE_PS) {
        CSM_BOOL EffRw = ((Pml4e & Pdpte) & CSM_PTE_RW) != 0;
        CSM_BOOL EffUs = ((Pml4e & Pdpte) & CSM_PTE_US) != 0;
        CSM_BOOL EffNx = Nxe && (((Pml4e | Pdpte) & CSM_PTE_NX) != 0);
        CSM_BOOL CanWrite = CSM_FALSE;

        if (!CsmCheckPagePerms(M, Lin, IsWrite, IsExec, IsUser, EffRw, EffUs, EffNx, UseNxBit, &CanWrite)) {
          return CSM_FALSE;
        }

        if (!(Pml4e & CSM_PTE_A) && !CsmPhysSetPteAd64(M, Pml4Addr, Pml4e, CSM_PTE_A)) {
          continue;
        }
        CSM_U64 PdptAd = CSM_PTE_A | (IsWrite ? CSM_PTE_D : 0ULL);
        if ((Pdpte & PdptAd) != PdptAd && !CsmPhysSetPteAd64(M, PdptAddr, Pdpte, PdptAd)) {
          continue;
        }

        CSM_U64 Phys = (Pdpte & 0x000FFFFFC0000000ULL) | (Lin & 0x3FFFFFFFULL);
        *PhysOut = Phys;
        CsmTlbInsert(M, Lin, Phys, IsWrite, IsExec, IsUser, EffUs, CanWrite, (Pdpte & CSM_PTE_G) != 0, CSM_TLB_FLAG_LARGE_1G);
        return CSM_TRUE;
      }

      // Level 2: PDE
      CSM_U64 PdAddr = (Pdpte & CSM_PTE_ADDR_MASK) + (((Lin >> 21) & 0x1FFULL) << 3);
      CSM_U64 Pde    = CsmPhysReadPte64(M, PdAddr);
      if (!(Pde & CSM_PTE_P)) {
        CsmRaisePageFault(M, Lin, NotPresentErr);
        return CSM_FALSE;
      }
      if (!Nxe && (Pde & CSM_PTE_NX)) {
        CsmRaisePageFault(M, Lin, NotPresentErr | X86_PF_P | X86_PF_RSVD);
        return CSM_FALSE;
      }

      // 2 MiB Page (PDE.PS == 1)
      if (Pde & CSM_PTE_PS) {
        CSM_BOOL EffRw = ((Pml4e & Pdpte & Pde) & CSM_PTE_RW) != 0;
        CSM_BOOL EffUs = ((Pml4e & Pdpte & Pde) & CSM_PTE_US) != 0;
        CSM_BOOL EffNx = Nxe && (((Pml4e | Pdpte | Pde) & CSM_PTE_NX) != 0);
        CSM_BOOL CanWrite = CSM_FALSE;

        if (!CsmCheckPagePerms(M, Lin, IsWrite, IsExec, IsUser, EffRw, EffUs, EffNx, UseNxBit, &CanWrite)) {
          return CSM_FALSE;
        }

        if (!(Pml4e & CSM_PTE_A) && !CsmPhysSetPteAd64(M, Pml4Addr, Pml4e, CSM_PTE_A)) {
          continue;
        }
        if (!(Pdpte & CSM_PTE_A) && !CsmPhysSetPteAd64(M, PdptAddr, Pdpte, CSM_PTE_A)) {
          continue;
        }
        CSM_U64 PdeAd = CSM_PTE_A | (IsWrite ? CSM_PTE_D : 0ULL);
        if ((Pde & PdeAd) != PdeAd && !CsmPhysSetPteAd64(M, PdAddr, Pde, PdeAd)) {
          continue;
        }

        CSM_U64 Phys = (Pde & 0x000FFFFFFFE00000ULL) | (Lin & 0x1FFFFFULL);
        *PhysOut = Phys;
        CsmTlbInsert(M, Lin, Phys, IsWrite, IsExec, IsUser, EffUs, CanWrite, (Pde & CSM_PTE_G) != 0, CSM_TLB_FLAG_LARGE_2M);
        return CSM_TRUE;
      }

      // Level 1: PTE (4 KiB Page)
      CSM_U64 PtAddr = (Pde & CSM_PTE_ADDR_MASK) + (((Lin >> 12) & 0x1FFULL) << 3);
      CSM_U64 Pte    = CsmPhysReadPte64(M, PtAddr);
      if (!(Pte & CSM_PTE_P)) {
        CsmRaisePageFault(M, Lin, NotPresentErr);
        return CSM_FALSE;
      }
      if (!Nxe && (Pte & CSM_PTE_NX)) {
        CsmRaisePageFault(M, Lin, NotPresentErr | X86_PF_P | X86_PF_RSVD);
        return CSM_FALSE;
      }

      CSM_BOOL EffRw = ((Pml4e & Pdpte & Pde & Pte) & CSM_PTE_RW) != 0;
      CSM_BOOL EffUs = ((Pml4e & Pdpte & Pde & Pte) & CSM_PTE_US) != 0;
      CSM_BOOL EffNx = Nxe && (((Pml4e | Pdpte | Pde | Pte) & CSM_PTE_NX) != 0);
      CSM_BOOL CanWrite = CSM_FALSE;

      if (!CsmCheckPagePerms(M, Lin, IsWrite, IsExec, IsUser, EffRw, EffUs, EffNx, UseNxBit, &CanWrite)) {
        return CSM_FALSE;
      }

      if (!(Pml4e & CSM_PTE_A) && !CsmPhysSetPteAd64(M, Pml4Addr, Pml4e, CSM_PTE_A)) {
        continue;
      }
      if (!(Pdpte & CSM_PTE_A) && !CsmPhysSetPteAd64(M, PdptAddr, Pdpte, CSM_PTE_A)) {
        continue;
      }
      if (!(Pde & CSM_PTE_A) && !CsmPhysSetPteAd64(M, PdAddr, Pde, CSM_PTE_A)) {
        continue;
      }
      CSM_U64 PteAd = CSM_PTE_A | (IsWrite ? CSM_PTE_D : 0ULL);
      if ((Pte & PteAd) != PteAd && !CsmPhysSetPteAd64(M, PtAddr, Pte, PteAd)) {
        continue;
      }

      CSM_U64 Phys = (Pte & CSM_PTE_ADDR_MASK) | (Lin & 0xFFFULL);
      *PhysOut = Phys;
      CsmTlbInsert(M, Lin, Phys, IsWrite, IsExec, IsUser, EffUs, CanWrite, (Pte & CSM_PTE_G) != 0, 0u);
      return CSM_TRUE;
    }
    CsmRaisePageFault(M, Lin, NotPresentErr);
    return CSM_FALSE;
  }

  // 32-bit paging modes mask linear address to 32 bits
  Lin &= 0xFFFFFFFFULL;

  // -------------------------------------------------------------------------
  // Mode 2: 32-bit PAE Paging (CR4.PAE == 1, EFER.LMA == 0)
  // -------------------------------------------------------------------------
  if (Cpu->Cr4 & X86_CR4_PAE) {
    CSM_U32 NotPresentErr = (IsWrite ? X86_PF_W : 0u) |
                            (IsUser  ? X86_PF_U : 0u) |
                            ((IsExec && (Nxe || (Cpu->Cr4 & X86_CR4_SMEP))) ? X86_PF_I : 0u);
    CSM_BOOL UseNxBit = Nxe || ((Cpu->Cr4 & X86_CR4_SMEP) != 0);

    for (CSM_U32 WalkRetry = 0u; WalkRetry < 16u; WalkRetry++) {
      // 4-entry PDPT at CR3 & ~0x1F (PDPTE has no R/W, U/S, NX, or A bits!)
      CSM_U64 PdptAddr = (Cpu->Cr3 & 0xFFFFFFE0ULL) + (((Lin >> 30) & 3ULL) << 3);
      CSM_U64 Pdpte    = CsmPhysReadPte64(M, PdptAddr);
      if (!(Pdpte & CSM_PTE_P)) {
        CsmRaisePageFault(M, Lin, NotPresentErr);
        return CSM_FALSE;
      }

      // PDE
      CSM_U64 PdAddr = (Pdpte & CSM_PTE_ADDR_MASK) + (((Lin >> 21) & 0x1FFULL) << 3);
      CSM_U64 Pde    = CsmPhysReadPte64(M, PdAddr);
      if (!(Pde & CSM_PTE_P)) {
        CsmRaisePageFault(M, Lin, NotPresentErr);
        return CSM_FALSE;
      }
      if (!Nxe && (Pde & CSM_PTE_NX)) {
        CsmRaisePageFault(M, Lin, NotPresentErr | X86_PF_P | X86_PF_RSVD);
        return CSM_FALSE;
      }

      // 2 MiB Page (PDE.PS == 1; always enabled in PAE regardless of CR4.PSE)
      if (Pde & CSM_PTE_PS) {
        CSM_BOOL EffRw = (Pde & CSM_PTE_RW) != 0;
        CSM_BOOL EffUs = (Pde & CSM_PTE_US) != 0;
        CSM_BOOL EffNx = Nxe && ((Pde & CSM_PTE_NX) != 0);
        CSM_BOOL CanWrite = CSM_FALSE;

        if (!CsmCheckPagePerms(M, Lin, IsWrite, IsExec, IsUser, EffRw, EffUs, EffNx, UseNxBit, &CanWrite)) {
          return CSM_FALSE;
        }

        CSM_U64 PaePdeAd = CSM_PTE_A | (IsWrite ? CSM_PTE_D : 0ULL);
        if ((Pde & PaePdeAd) != PaePdeAd && !CsmPhysSetPteAd64(M, PdAddr, Pde, PaePdeAd)) {
          continue;
        }

        CSM_U64 Phys = (Pde & 0x000FFFFFFFE00000ULL) | (Lin & 0x1FFFFFULL);
        *PhysOut = Phys;
        CsmTlbInsert(M, Lin, Phys, IsWrite, IsExec, IsUser, EffUs, CanWrite, (Pde & CSM_PTE_G) != 0, CSM_TLB_FLAG_LARGE_2M);
        return CSM_TRUE;
      }

      // PTE (4 KiB Page)
      CSM_U64 PtAddr = (Pde & CSM_PTE_ADDR_MASK) + (((Lin >> 12) & 0x1FFULL) << 3);
      CSM_U64 Pte    = CsmPhysReadPte64(M, PtAddr);
      if (!(Pte & CSM_PTE_P)) {
        CsmRaisePageFault(M, Lin, NotPresentErr);
        return CSM_FALSE;
      }
      if (!Nxe && (Pte & CSM_PTE_NX)) {
        CsmRaisePageFault(M, Lin, NotPresentErr | X86_PF_P | X86_PF_RSVD);
        return CSM_FALSE;
      }

      CSM_BOOL EffRw = ((Pde & Pte) & CSM_PTE_RW) != 0;
      CSM_BOOL EffUs = ((Pde & Pte) & CSM_PTE_US) != 0;
      CSM_BOOL EffNx = Nxe && (((Pde | Pte) & CSM_PTE_NX) != 0);
      CSM_BOOL CanWrite = CSM_FALSE;

      if (!CsmCheckPagePerms(M, Lin, IsWrite, IsExec, IsUser, EffRw, EffUs, EffNx, UseNxBit, &CanWrite)) {
        return CSM_FALSE;
      }

      if (!(Pde & CSM_PTE_A) && !CsmPhysSetPteAd64(M, PdAddr, Pde, CSM_PTE_A)) {
        continue;
      }
      CSM_U64 PaePteAd = CSM_PTE_A | (IsWrite ? CSM_PTE_D : 0ULL);
      if ((Pte & PaePteAd) != PaePteAd && !CsmPhysSetPteAd64(M, PtAddr, Pte, PaePteAd)) {
        continue;
      }

      CSM_U64 Phys = (Pte & CSM_PTE_ADDR_MASK) | (Lin & 0xFFFULL);
      *PhysOut = Phys;
      CsmTlbInsert(M, Lin, Phys, IsWrite, IsExec, IsUser, EffUs, CanWrite, (Pte & CSM_PTE_G) != 0, 0u);
      return CSM_TRUE;
    }
    CsmRaisePageFault(M, Lin, NotPresentErr);
    return CSM_FALSE;
  }

  // -------------------------------------------------------------------------
  // Mode 3: 32-bit Legacy 2-Level Paging (CR4.PAE == 0)
  // -------------------------------------------------------------------------
  {
    CSM_BOOL Smep = (Cpu->Cr4 & X86_CR4_SMEP) != 0;
    CSM_U32 NotPresentErr = (IsWrite ? X86_PF_W : 0u) |
                            (IsUser  ? X86_PF_U : 0u) |
                            ((IsExec && Smep) ? X86_PF_I : 0u);

    for (CSM_U32 WalkRetry = 0u; WalkRetry < 16u; WalkRetry++) {
      CSM_U64 PdAddr = (Cpu->Cr3 & 0xFFFFF000ULL) + (((Lin >> 22) & 0x3FFULL) << 2);
      CSM_U32 Pde    = CsmPhysReadPte32(M, PdAddr);
      if (!(Pde & 1u)) {
        CsmRaisePageFault(M, Lin, NotPresentErr);
        return CSM_FALSE;
      }

      // 4 MiB Page (CR4.PSE && PDE.PS)
      if ((Cpu->Cr4 & X86_CR4_PSE) && (Pde & (1u << 7))) {
        CSM_BOOL EffRw = (Pde & 2u) != 0;
        CSM_BOOL EffUs = (Pde & 4u) != 0;
        CSM_BOOL CanWrite = CSM_FALSE;

        if (!CsmCheckPagePerms(M, Lin, IsWrite, IsExec, IsUser, EffRw, EffUs, CSM_FALSE, Smep, &CanWrite)) {
          return CSM_FALSE;
        }

        CSM_U32 LegPdeAd = (1u << 5) | (IsWrite ? (1u << 6) : 0u);
        if ((Pde & LegPdeAd) != LegPdeAd && !CsmPhysSetPteAd32(M, PdAddr, Pde, LegPdeAd)) {
          continue;
        }

        // PSE-36 high physical bits in PDE[20:13] -> bits 39:32
        CSM_U64 HighBits = ((CSM_U64)((Pde >> 13) & 0xFFu)) << 32;
        CSM_U64 Phys = HighBits | ((CSM_U64)(Pde & 0xFFC00000u)) | (Lin & 0x3FFFFFULL);
        *PhysOut = Phys;
        CsmTlbInsert(M, Lin, Phys, IsWrite, IsExec, IsUser, EffUs, CanWrite, (Pde & (1u << 8)) != 0, CSM_TLB_FLAG_LARGE_4M);
        return CSM_TRUE;
      }

      // 4 KiB Page
      CSM_U64 PtAddr = ((CSM_U64)(Pde & 0xFFFFF000u)) + (((Lin >> 12) & 0x3FFULL) << 2);
      CSM_U32 Pte    = CsmPhysReadPte32(M, PtAddr);
      if (!(Pte & 1u)) {
        CsmRaisePageFault(M, Lin, NotPresentErr);
        return CSM_FALSE;
      }

      CSM_BOOL EffRw = ((Pde & Pte) & 2u) != 0;
      CSM_BOOL EffUs = ((Pde & Pte) & 4u) != 0;
      CSM_BOOL CanWrite = CSM_FALSE;

      if (!CsmCheckPagePerms(M, Lin, IsWrite, IsExec, IsUser, EffRw, EffUs, CSM_FALSE, Smep, &CanWrite)) {
        return CSM_FALSE;
      }

      if (!(Pde & (1u << 5)) && !CsmPhysSetPteAd32(M, PdAddr, Pde, 1u << 5)) {
        continue;
      }
      CSM_U32 LegPteAd = (1u << 5) | (IsWrite ? (1u << 6) : 0u);
      if ((Pte & LegPteAd) != LegPteAd && !CsmPhysSetPteAd32(M, PtAddr, Pte, LegPteAd)) {
        continue;
      }

      CSM_U64 Phys = ((CSM_U64)(Pte & 0xFFFFF000u)) | (Lin & 0xFFFULL);
      *PhysOut = Phys;
      CsmTlbInsert(M, Lin, Phys, IsWrite, IsExec, IsUser, EffUs, CanWrite, (Pte & (1u << 8)) != 0, 0u);
      return CSM_TRUE;
    }
    CsmRaisePageFault(M, Lin, NotPresentErr);
    return CSM_FALSE;
  }
}

// ---------------------------------------------------------------------------
// Linear Memory Read / Write / Fetch (with Software TLB Fast Path)
// ---------------------------------------------------------------------------

static CSM_BOOL CsmLinearRead(CSM_MACHINE *M, CSM_U64 Lin, CSM_U32 Size,
                              CSM_BOOL IsUser, CSM_BOOL IsExec, void *Out) {
  if (Size == 0) {
    return CSM_TRUE;
  }

  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_BOOL Is64      = (Cpu->ModeFlags & CSM_MODE_LMA) != 0;
  CSM_U64  EffLin    = Cpu->A20Enabled ? Lin : (Lin & ~(1ULL << 20));
  CSM_U64  CplBit    = IsUser ? 1ULL : 0ULL;

  // Fast path: single-page software TLB hit
  if (CSM_LIKELY(((EffLin & 0xFFFULL) + (CSM_U64)Size) <= 4096ULL)) {
    CSM_U32       Idx = (CSM_U32)((EffLin >> 12) & CSM_TLB_MASK);
    CSM_TLB_ENTRY *E  = IsExec ? &Cpu->TlbExec[Idx] : &Cpu->TlbRead[Idx];
    CSM_U64       Tag = (EffLin & ~0xFFFULL) | CplBit;
    if (CSM_LIKELY(E->Tag == Tag && (E->Flags & CSM_TLB_FLAG_RAM) != 0u)) {
      CsmRamLoad(M, Cpu, Out, (const CSM_U8 *)(CSM_SIZE)(E->HostAddend + EffLin), Size);
      return CSM_TRUE;
    }
    CSM_U64 Phys;
    if (!CsmLinearTranslate(M, Lin, CSM_FALSE, IsExec, IsUser, &Phys)) {
      return CSM_FALSE;
    }
    return CsmPhysRead(M, Phys, Size, Out);
  }

  // Multi-page path: split cleanly on 4 KiB boundaries
  CSM_U8  *Dst = (CSM_U8 *)Out;
  CSM_U32 Done = 0;
  while (Done < Size) {
    CSM_U64 CurLin = Is64 ? (Lin + Done) : ((Lin + Done) & 0xFFFFFFFFULL);
    CSM_U32 Chunk  = (CSM_U32)CSM_MIN((CSM_U64)(Size - Done), 4096ULL - (CurLin & 0xFFFULL));
    CSM_U64 CurEff = Cpu->A20Enabled ? CurLin : (CurLin & ~(1ULL << 20));
    CSM_U32 Idx    = (CSM_U32)((CurEff >> 12) & CSM_TLB_MASK);
    CSM_TLB_ENTRY *E = IsExec ? &Cpu->TlbExec[Idx] : &Cpu->TlbRead[Idx];
    CSM_U64 Tag    = (CurEff & ~0xFFFULL) | CplBit;

    if (E->Tag == Tag && (E->Flags & CSM_TLB_FLAG_RAM) != 0u) {
      CsmRamLoad(M, Cpu, Dst + Done, (const CSM_U8 *)(CSM_SIZE)(E->HostAddend + CurEff), Chunk);
    } else {
      CSM_U64 Phys;
      if (!CsmLinearTranslate(M, CurLin, CSM_FALSE, IsExec, IsUser, &Phys)) {
        return CSM_FALSE;
      }
      CsmPhysRead(M, Phys, Chunk, Dst + Done);
    }
    Done += Chunk;
  }
  return CSM_TRUE;
}

static CSM_BOOL CsmLinearWrite(CSM_MACHINE *M, CSM_U64 Lin, CSM_U32 Size,
                               CSM_BOOL IsUser, const void *In) {
  if (Size == 0) {
    return CSM_TRUE;
  }

  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_BOOL Is64      = (Cpu->ModeFlags & CSM_MODE_LMA) != 0;
  CSM_U64  EffLin    = Cpu->A20Enabled ? Lin : (Lin & ~(1ULL << 20));
  CSM_U64  CplBit    = IsUser ? 1ULL : 0ULL;

  // Fast path: single-page software TLB hit
  if (CSM_LIKELY(((EffLin & 0xFFFULL) + (CSM_U64)Size) <= 4096ULL)) {
    CSM_U32       Idx = (CSM_U32)((EffLin >> 12) & CSM_TLB_MASK);
    CSM_TLB_ENTRY *E  = &Cpu->TlbWrite[Idx];
    CSM_U64       Tag = (EffLin & ~0xFFFULL) | CplBit;
    if (CSM_LIKELY(E->Tag == Tag && (E->Flags & CSM_TLB_FLAG_RAM) != 0u)) {
      CSM_U64 PhysAddr = E->PhysPage | (EffLin & 0xFFFULL);
      CsmRamStore(M, Cpu, (CSM_U8 *)(CSM_SIZE)(E->HostAddend + EffLin), In, Size);
      if (CSM_UNLIKELY(CsmIsCodePage(M, E->PhysPage))) {
        CsmSmcNotifyWrite(M, PhysAddr, Size);
      }
      return CSM_TRUE;
    }
    CSM_U64 Phys;
    if (!CsmLinearTranslate(M, Lin, CSM_TRUE, CSM_FALSE, IsUser, &Phys)) {
      return CSM_FALSE;
    }
    return CsmPhysWrite(M, Phys, Size, In);
  }

  // Multi-page write: pre-translate ALL pages before mutating memory so #PF is restartable!
  const CSM_U8 *Src = (const CSM_U8 *)In;
  if (Size <= 4096u) {
    // At most 2 pages
    CSM_U32 Chunk0 = (CSM_U32)(4096ULL - (Lin & 0xFFFULL));
    CSM_U32 Chunk1 = Size - Chunk0;
    CSM_U64 Lin1   = Is64 ? (Lin + Chunk0) : ((Lin + Chunk0) & 0xFFFFFFFFULL);
    CSM_U64 Phys0, Phys1;

    if (!CsmLinearTranslate(M, Lin, CSM_TRUE, CSM_FALSE, IsUser, &Phys0)) {
      return CSM_FALSE;
    }
    if (!CsmLinearTranslate(M, Lin1, CSM_TRUE, CSM_FALSE, IsUser, &Phys1)) {
      return CSM_FALSE;
    }
    CsmPhysWrite(M, Phys0, Chunk0, Src);
    CsmPhysWrite(M, Phys1, Chunk1, Src + Chunk0);
    return CSM_TRUE;
  }

  // Large multi-page write (> 4 KiB): two-pass validate then write
  for (CSM_U32 Done = 0; Done < Size; ) {
    CSM_U64 CurLin = Is64 ? (Lin + Done) : ((Lin + Done) & 0xFFFFFFFFULL);
    CSM_U32 Chunk  = (CSM_U32)CSM_MIN((CSM_U64)(Size - Done), 4096ULL - (CurLin & 0xFFFULL));
    CSM_U64 Phys;
    if (!CsmLinearTranslate(M, CurLin, CSM_TRUE, CSM_FALSE, IsUser, &Phys)) {
      return CSM_FALSE;
    }
    Done += Chunk;
  }
  for (CSM_U32 Done = 0; Done < Size; ) {
    CSM_U64 CurLin = Is64 ? (Lin + Done) : ((Lin + Done) & 0xFFFFFFFFULL);
    CSM_U32 Chunk  = (CSM_U32)CSM_MIN((CSM_U64)(Size - Done), 4096ULL - (CurLin & 0xFFFULL));
    CSM_U64 Phys;
    if (!CsmLinearTranslate(M, CurLin, CSM_TRUE, CSM_FALSE, IsUser, &Phys)) {
      return CSM_FALSE;
    }
    CsmPhysWrite(M, Phys, Chunk, Src + Done);
    Done += Chunk;
  }
  return CSM_TRUE;
}

static CSM_BOOL CsmSegCheckLimit(const CSM_SEG *S, CSM_U64 Offset, CSM_U32 Size,
                                 CSM_BOOL IsWrite, CSM_BOOL IsExec) {
  if (!(S->Attr & X86_SEG_ATTR_P)) {
    return CSM_FALSE;
  }
  CSM_U32 Type = S->Attr & 0x0Fu;
  if (!IsExec) {
    if (IsWrite) {
      // Must be writable data segment
      if ((Type & 0x8u) != 0 || (Type & 0x2u) == 0) {
        return CSM_FALSE;
      }
    } else {
      // Code segment must be readable
      if ((Type & 0x8u) != 0 && (Type & 0x2u) == 0) {
        return CSM_FALSE;
      }
    }
  }
  if (Size == 0) {
    return CSM_TRUE;
  }

  CSM_U64 End = Offset + (CSM_U64)(Size - 1u);
  if ((Type & 0xCu) == 0x4u) {
    // Expand-down data segment
    CSM_U64 Upper = (S->Attr & X86_SEG_ATTR_DB) ? 0xFFFFFFFFULL : 0xFFFFULL;
    if (Offset <= (CSM_U64)S->Limit || End > Upper || End < Offset) {
      return CSM_FALSE;
    }
  } else {
    // Expand-up segment
    if (Offset > (CSM_U64)S->Limit || End > (CSM_U64)S->Limit || End < Offset) {
      return CSM_FALSE;
    }
  }
  return CSM_TRUE;
}

static CSM_BOOL CsmComputeLinear(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U64 Offset,
                                 CSM_U32 Size, CSM_BOOL IsWrite, CSM_BOOL IsExec,
                                 CSM_U64 *LinearOut) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U8 FaultVec = (Seg == X86_SEG_SS) ? X86_EXC_SS : X86_EXC_GP;

  if (Cpu->ModeFlags & CSM_MODE_CS64) {
    CSM_U64 Base = (Seg == X86_SEG_FS || Seg == X86_SEG_GS) ? Cpu->Seg[Seg].Base : 0ULL;
    CSM_U64 Lin  = Base + Offset;
    if (!CsmIsCanonical(Lin) || (Size > 1u && !CsmIsCanonical(Lin + (CSM_U64)(Size - 1u)))) {
      CsmRaiseException(M, FaultVec, CSM_TRUE, 0);
      return CSM_FALSE;
    }
    *LinearOut = Lin;
    return CSM_TRUE;
  }

  CSM_U64 Off32 = Offset & 0xFFFFFFFFULL;
  if (Cpu->ModeFlags & CSM_MODE_PE) {
    if (!CsmSegCheckLimit(&Cpu->Seg[Seg], Off32, Size, IsWrite, IsExec)) {
      CsmRaiseException(M, FaultVec, CSM_TRUE, 0);
      return CSM_FALSE;
    }
  }

  *LinearOut = (Cpu->Seg[Seg].Base + Off32) & 0xFFFFFFFFULL;
  return CSM_TRUE;
}

CSM_BOOL CsmMemRead(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U64 Offset, CSM_U32 Size, void *Out) {
  CSM_U64 Lin;
  if (!CsmComputeLinear(M, Seg, Offset, Size, CSM_FALSE, CSM_FALSE, &Lin)) {
    return CSM_FALSE;
  }
  return CsmLinearRead(M, Lin, Size, CsmCurCpu(M)->Cpl == 3u, CSM_FALSE, Out);
}

CSM_BOOL CsmMemWrite(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U64 Offset, CSM_U32 Size, const void *In) {
  CSM_U64 Lin;
  if (!CsmComputeLinear(M, Seg, Offset, Size, CSM_TRUE, CSM_FALSE, &Lin)) {
    return CSM_FALSE;
  }
  return CsmLinearWrite(M, Lin, Size, CsmCurCpu(M)->Cpl == 3u, In);
}

CSM_BOOL CsmFetchBytes(CSM_MACHINE *M, CSM_U64 Rip, CSM_U32 Size, CSM_U8 *Out) {
  CSM_U64 Lin;
  if (!CsmComputeLinear(M, X86_SEG_CS, Rip, Size, CSM_FALSE, CSM_TRUE, &Lin)) {
    return CSM_FALSE;
  }
  return CsmLinearRead(M, Lin, Size, CsmCurCpu(M)->Cpl == 3u, CSM_TRUE, Out);
}

CSM_BOOL CsmPush(CSM_MACHINE *M, CSM_U32 Size, CSM_U64 Val) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U32 Width = CsmStackWidth(Cpu);
  CSM_U64 CurSp = CsmGetSp(Cpu, Width);
  CSM_U64 NewSp = CurSp - (CSM_U64)Size;

  if (Width == 4u) {
    NewSp &= 0xFFFFFFFFULL;
  } else if (Width == 2u) {
    NewSp &= 0xFFFFULL;
  }

  CSM_U8 Buf[8];
  CsmWriteLe64(Buf, Val);

  // Validate and write BEFORE mutating RSP so #PF is cleanly restartable
  if (!CsmMemWrite(M, X86_SEG_SS, NewSp, Size, Buf)) {
    return CSM_FALSE;
  }

  CsmSetSp(Cpu, Width, NewSp);
  return CSM_TRUE;
}

CSM_BOOL CsmPop(CSM_MACHINE *M, CSM_U32 Size, CSM_U64 *ValOut) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U32 Width = CsmStackWidth(Cpu);
  CSM_U64 CurSp = CsmGetSp(Cpu, Width);
  CSM_U8  Buf[8];

  CsmZeroMem(Buf, sizeof(Buf));
  if (!CsmMemRead(M, X86_SEG_SS, CurSp, Size, Buf)) {
    return CSM_FALSE;
  }

  CSM_U64 NewSp = CurSp + (CSM_U64)Size;
  CsmSetSp(Cpu, Width, NewSp);
  *ValOut = CsmReadLe64(Buf);
  return CSM_TRUE;
}

// ---------------------------------------------------------------------------
// Descriptor Table Helpers (GDT / LDT / TSS)
// ---------------------------------------------------------------------------

static void CsmDecodeDesc8(CSM_U64 Raw, CSM_U64 *BaseOut, CSM_U32 *LimitOut, CSM_U16 *AttrOut) {
  CSM_U16 Attr = (CSM_U16)((Raw >> 40) & 0xF0FFu);
  CSM_U32 Lim  = (CSM_U32)(Raw & 0xFFFFULL) | (CSM_U32)(((Raw >> 48) & 0x0FULL) << 16);
  if (Attr & X86_SEG_ATTR_G) {
    Lim = (Lim << 12) | 0xFFFu;
  }
  CSM_U64 Base = ((Raw >> 16) & 0xFFFFFFULL) | (((Raw >> 56) & 0xFFULL) << 24);
  *BaseOut  = Base;
  *LimitOut = Lim;
  *AttrOut  = Attr;
}

// Reads an 8-byte (or 16-byte) descriptor from GDT or LDT.
// Returns CSM_FALSE if out of bounds (sets *TableFault = CSM_TRUE) or if a page fault occurred.
static CSM_BOOL CsmReadDescriptor(CSM_MACHINE *M, CSM_U16 Selector, CSM_BOOL Need16,
                                  CSM_U64 *DescLoOut, CSM_U64 *DescHiOut,
                                  CSM_U64 *LinOut, CSM_BOOL *TableBoundsOut) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U64 TableBase;
  CSM_U32 TableLimit;

  *TableBoundsOut = CSM_FALSE;

  if (Selector & 4u) {
    // LDT
    if ((Cpu->Ldtr.Selector & 0xFFFCu) == 0 || !(Cpu->Ldtr.Attr & X86_SEG_ATTR_P)) {
      *TableBoundsOut = CSM_TRUE;
      return CSM_FALSE;
    }
    TableBase  = Cpu->Ldtr.Base;
    TableLimit = Cpu->Ldtr.Limit;
  } else {
    // GDT
    TableBase  = Cpu->GdtrBase;
    TableLimit = Cpu->GdtrLimit;
  }

  CSM_U32 Index = Selector & 0xFFF8u;
  CSM_U32 Bytes = Need16 ? 16u : 8u;
  if ((CSM_U64)Index + (CSM_U64)Bytes - 1ULL > (CSM_U64)TableLimit) {
    *TableBoundsOut = CSM_TRUE;
    return CSM_FALSE;
  }

  CSM_U64 Lin = TableBase + (CSM_U64)Index;
  if (!(Cpu->ModeFlags & CSM_MODE_LMA)) {
    Lin &= 0xFFFFFFFFULL;
  } else if (!CsmIsCanonical(Lin) || !CsmIsCanonical(Lin + Bytes - 1ULL)) {
    *TableBoundsOut = CSM_TRUE;
    return CSM_FALSE;
  }

  CSM_U8 Buf[16];
  if (!CsmLinearRead(M, Lin, Bytes, CSM_FALSE, CSM_FALSE, Buf)) {
    return CSM_FALSE;
  }

  *DescLoOut = CsmReadLe64(Buf);
  if (DescHiOut) {
    *DescHiOut = Need16 ? CsmReadLe64(Buf + 8) : 0ULL;
  }
  if (LinOut) {
    *LinOut = Lin;
  }
  return CSM_TRUE;
}

static void CsmMarkDescriptorAccessed(CSM_MACHINE *M, CSM_U64 DescLin, CSM_U64 DescLo) {
  if ((DescLo & (1ULL << 40)) == 0) {
    CSM_U8 Byte5 = (CSM_U8)(((DescLo >> 40) & 0xFFULL) | 1ULL);
    CsmLinearWrite(M, DescLin + 5ULL, 1u, CSM_FALSE, &Byte5);
  }
}

static void CsmNullifyPrivilegedDataSegs(CSM_CPU_STATE *Cpu, CSM_U32 NewCpl) {
  static const X86_SEG_ID DataSegs[4] = { X86_SEG_ES, X86_SEG_DS, X86_SEG_FS, X86_SEG_GS };
  for (CSM_U32 I = 0; I < 4u; I++) {
    CSM_SEG *S = &Cpu->Seg[DataSegs[I]];
    if ((S->Selector & 0xFFFCu) == 0) {
      continue;
    }
    CSM_U32 Type = S->Attr & 0x0Fu;
    CSM_U32 Dpl  = (S->Attr & X86_SEG_ATTR_DPL_MASK) >> X86_SEG_ATTR_DPL_SHIFT;
    // Conforming code segments are exempt; data and non-conforming code with DPL < NewCpl are nullified
    if ((Type & 0xCu) != 0xCu && Dpl < NewCpl) {
      S->Selector = 0;
      S->Attr     = 0;
      S->Limit    = 0;
      if (!(Cpu->ModeFlags & CSM_MODE_LMA) ||
          (DataSegs[I] != X86_SEG_FS && DataSegs[I] != X86_SEG_GS)) {
        S->Base = 0;
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Segment Loading, TR, LDTR
// ---------------------------------------------------------------------------

CSM_BOOL CsmLoadSegment(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U16 Selector) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);

  // Real Mode or Virtual-8086 Mode: update Selector and Base = Selector << 4
  if (!(Cpu->ModeFlags & CSM_MODE_PE) || (Cpu->ModeFlags & CSM_MODE_VM)) {
    Cpu->Seg[Seg].Selector = Selector;
    Cpu->Seg[Seg].Base     = (CSM_U64)Selector << 4;
    if (Cpu->ModeFlags & CSM_MODE_VM) {
      Cpu->Seg[Seg].Limit = 0xFFFFu;
      Cpu->Seg[Seg].Attr  = (Seg == X86_SEG_CS) ? 0x00FBu : 0x00F3u;
    }
    if (Seg == X86_SEG_CS || Seg == X86_SEG_SS) {
      CsmCpuUpdateMode(Cpu);
    }
    return CSM_TRUE;
  }

  CSM_U16 SelIdx = Selector & 0xFFFCu;
  CSM_U32 Rpl    = Selector & 3u;

  // Null selector handling
  if (SelIdx == 0) {
    if (Seg == X86_SEG_CS) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }
    if (Seg == X86_SEG_SS) {
      if ((Cpu->ModeFlags & CSM_MODE_CS64) && Cpu->Cpl < 3u && Rpl == Cpu->Cpl) {
        Cpu->Seg[X86_SEG_SS].Selector = Selector;
        Cpu->Seg[X86_SEG_SS].Base     = 0;
        Cpu->Seg[X86_SEG_SS].Limit    = 0xFFFFFFFFu;
        Cpu->Seg[X86_SEG_SS].Attr     = (CSM_U16)(X86_SEG_ATTR_P | X86_SEG_ATTR_S | 0x0003u |
                                                  (Cpu->Cpl << X86_SEG_ATTR_DPL_SHIFT));
        CsmCpuUpdateMode(Cpu);
        return CSM_TRUE;
      }
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }
    // ES, DS, FS, GS null load
    Cpu->Seg[Seg].Selector = Selector;
    Cpu->Seg[Seg].Base     = 0;
    Cpu->Seg[Seg].Limit    = 0;
    Cpu->Seg[Seg].Attr     = 0;
    return CSM_TRUE;
  }

  CSM_U64  DescLo = 0, DescLin = 0;
  CSM_BOOL Bounds = CSM_FALSE;
  if (!CsmReadDescriptor(M, Selector, CSM_FALSE, &DescLo, NULL, &DescLin, &Bounds)) {
    if (Bounds) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    }
    return CSM_FALSE;
  }

  CSM_U64 Base;
  CSM_U32 Limit;
  CSM_U16 Attr;
  CsmDecodeDesc8(DescLo, &Base, &Limit, &Attr);

  CSM_U32 Dpl  = (Attr & X86_SEG_ATTR_DPL_MASK) >> X86_SEG_ATTR_DPL_SHIFT;
  CSM_U32 Type = Attr & 0x0Fu;

  if (!(Attr & X86_SEG_ATTR_S)) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  if (Seg == X86_SEG_SS) {
    if (Rpl != Cpu->Cpl || Dpl != Cpu->Cpl || (Type & 0x8u) != 0 || (Type & 0x2u) == 0) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
      return CSM_FALSE;
    }
    if (!(Attr & X86_SEG_ATTR_P)) {
      CsmRaiseException(M, X86_EXC_SS, CSM_TRUE, SelIdx);
      return CSM_FALSE;
    }
  } else if (Seg == X86_SEG_CS) {
    if ((Type & 0x8u) == 0) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
      return CSM_FALSE;
    }
    if (!(Attr & X86_SEG_ATTR_P)) {
      CsmRaiseException(M, X86_EXC_NP, CSM_TRUE, SelIdx);
      return CSM_FALSE;
    }
  } else {
    // ES, DS, FS, GS: data or readable code
    if ((Type & 0x8u) != 0 && (Type & 0x2u) == 0) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
      return CSM_FALSE;
    }
    if ((Type & 0xCu) != 0xCu) {
      if (Dpl < Cpu->Cpl || Dpl < Rpl) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
        return CSM_FALSE;
      }
    }
    if (!(Attr & X86_SEG_ATTR_P)) {
      CsmRaiseException(M, X86_EXC_NP, CSM_TRUE, SelIdx);
      return CSM_FALSE;
    }
  }

  CsmMarkDescriptorAccessed(M, DescLin, DescLo);
  Attr |= 0x0001u;

  Cpu->Seg[Seg].Selector = Selector;
  Cpu->Seg[Seg].Base     = Base;
  Cpu->Seg[Seg].Limit    = Limit;
  Cpu->Seg[Seg].Attr     = Attr;

  if (Seg == X86_SEG_CS || Seg == X86_SEG_SS) {
    CsmCpuUpdateMode(Cpu);
  }
  return CSM_TRUE;
}

CSM_BOOL CsmLoadTr(CSM_MACHINE *M, CSM_U16 Selector) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);

  if (!(Cpu->ModeFlags & CSM_MODE_PE)) {
    CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
    return CSM_FALSE;
  }
  if (Cpu->Cpl != 0) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
    return CSM_FALSE;
  }

  CSM_U16 SelIdx = Selector & 0xFFFCu;
  if (SelIdx == 0 || (Selector & 4u) != 0) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  CSM_BOOL IsLma  = (Cpu->ModeFlags & CSM_MODE_LMA) != 0;
  CSM_U64  DescLo = 0, DescHi = 0, DescLin = 0;
  CSM_BOOL Bounds = CSM_FALSE;
  if (!CsmReadDescriptor(M, Selector, IsLma, &DescLo, &DescHi, &DescLin, &Bounds)) {
    if (Bounds) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    }
    return CSM_FALSE;
  }

  CSM_U64 Base;
  CSM_U32 Limit;
  CSM_U16 Attr;
  CsmDecodeDesc8(DescLo, &Base, &Limit, &Attr);
  if (IsLma) {
    Base |= (DescHi & 0xFFFFFFFFULL) << 32;
  }

  CSM_U32 Type = Attr & 0x0Fu;
  if ((Attr & X86_SEG_ATTR_S) != 0) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }
  if (IsLma) {
    if (Type != 0x9u) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
      return CSM_FALSE;
    }
  } else {
    if (Type != 0x9u && Type != 0x1u) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
      return CSM_FALSE;
    }
  }
  if (!(Attr & X86_SEG_ATTR_P)) {
    CsmRaiseException(M, X86_EXC_NP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  // Mark TSS busy (set bit 1 of Type in GDT)
  CSM_U8 Byte5 = (CSM_U8)(((DescLo >> 40) & 0xFFULL) | 0x02ULL);
  if (!CsmLinearWrite(M, DescLin + 5ULL, 1u, CSM_FALSE, &Byte5)) {
    return CSM_FALSE;
  }

  Cpu->Tr.Selector = Selector;
  Cpu->Tr.Base     = Base;
  Cpu->Tr.Limit    = Limit;
  Cpu->Tr.Attr     = (CSM_U16)(Attr | 0x0002u);
  return CSM_TRUE;
}

CSM_BOOL CsmLoadLdt(CSM_MACHINE *M, CSM_U16 Selector) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);

  if (!(Cpu->ModeFlags & CSM_MODE_PE)) {
    CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
    return CSM_FALSE;
  }
  if (Cpu->Cpl != 0) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
    return CSM_FALSE;
  }

  CSM_U16 SelIdx = Selector & 0xFFFCu;
  if (SelIdx == 0) {
    Cpu->Ldtr.Selector = 0;
    Cpu->Ldtr.Base     = 0;
    Cpu->Ldtr.Limit    = 0;
    Cpu->Ldtr.Attr     = 0;
    return CSM_TRUE;
  }
  if ((Selector & 4u) != 0) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  CSM_BOOL IsLma  = (Cpu->ModeFlags & CSM_MODE_LMA) != 0;
  CSM_U64  DescLo = 0, DescHi = 0, DescLin = 0;
  CSM_BOOL Bounds = CSM_FALSE;
  if (!CsmReadDescriptor(M, Selector, IsLma, &DescLo, &DescHi, &DescLin, &Bounds)) {
    if (Bounds) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    }
    return CSM_FALSE;
  }

  CSM_U64 Base;
  CSM_U32 Limit;
  CSM_U16 Attr;
  CsmDecodeDesc8(DescLo, &Base, &Limit, &Attr);
  if (IsLma) {
    Base |= (DescHi & 0xFFFFFFFFULL) << 32;
  }

  if ((Attr & X86_SEG_ATTR_S) != 0 || (Attr & 0x0Fu) != 0x2u) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }
  if (!(Attr & X86_SEG_ATTR_P)) {
    CsmRaiseException(M, X86_EXC_NP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  Cpu->Ldtr.Selector = Selector;
  Cpu->Ldtr.Base     = Base;
  Cpu->Ldtr.Limit    = Limit;
  Cpu->Ldtr.Attr     = Attr;
  return CSM_TRUE;
}

// ---------------------------------------------------------------------------
// Far Jump, Far Call, Far Return
// ---------------------------------------------------------------------------

static CSM_BOOL CsmValidateCodeTarget(CSM_MACHINE *M, CSM_U16 Selector, CSM_U64 Offset,
                                      CSM_U32 OpSize, CSM_BOOL AllowHigherPriv,
                                      CSM_SEG *CsOut, CSM_U64 *RipOut,
                                      CSM_U64 *DescLinOut, CSM_U64 *DescLoOut) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U16 SelIdx = Selector & 0xFFFCu;
  if (SelIdx == 0) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
    return CSM_FALSE;
  }

  CSM_U64  DescLo = 0, DescLin = 0;
  CSM_BOOL Bounds = CSM_FALSE;
  if (!CsmReadDescriptor(M, Selector, CSM_FALSE, &DescLo, NULL, &DescLin, &Bounds)) {
    if (Bounds) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    }
    return CSM_FALSE;
  }

  CSM_U64 Base;
  CSM_U32 Limit;
  CSM_U16 Attr;
  CsmDecodeDesc8(DescLo, &Base, &Limit, &Attr);

  CSM_U32 Type = Attr & 0x0Fu;
  CSM_U32 Rpl  = Selector & 3u;
  CSM_U32 Dpl  = (Attr & X86_SEG_ATTR_DPL_MASK) >> X86_SEG_ATTR_DPL_SHIFT;

  if (!(Attr & X86_SEG_ATTR_S) || (Type & 0x8u) == 0) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  if (Type & 0x4u) {
    // Conforming code segment
    if (Dpl > Cpu->Cpl) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
      return CSM_FALSE;
    }
  } else {
    // Non-conforming code segment
    if (AllowHigherPriv) {
      if (Dpl > Cpu->Cpl) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
        return CSM_FALSE;
      }
    } else {
      if (Rpl > Cpu->Cpl || Dpl != Cpu->Cpl) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
        return CSM_FALSE;
      }
    }
  }

  if (!(Attr & X86_SEG_ATTR_P)) {
    CsmRaiseException(M, X86_EXC_NP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  CSM_BOOL IsLma = (Cpu->ModeFlags & CSM_MODE_LMA) != 0;
  if (IsLma && (Attr & X86_SEG_ATTR_L) && (Attr & X86_SEG_ATTR_DB)) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  CSM_U64 TargetRip = Offset;
  if (IsLma && (Attr & X86_SEG_ATTR_L)) {
    if (OpSize == 2u) {
      TargetRip &= 0xFFFFULL;
    } else if (OpSize == 4u) {
      TargetRip &= 0xFFFFFFFFULL;
    }
    if (!CsmIsCanonical(TargetRip)) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }
  } else {
    if (OpSize == 2u) {
      TargetRip &= 0xFFFFULL;
    } else {
      TargetRip &= 0xFFFFFFFFULL;
    }
    if (TargetRip > (CSM_U64)Limit) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }
  }

  CsOut->Selector = (CSM_U16)((Selector & 0xFFFCu) | ((Type & 0x4u) ? Cpu->Cpl : Dpl));
  CsOut->Base     = Base;
  CsOut->Limit    = Limit;
  CsOut->Attr     = (CSM_U16)(Attr | 0x0001u);
  *RipOut         = TargetRip;
  *DescLinOut     = DescLin;
  *DescLoOut      = DescLo;
  return CSM_TRUE;
}

CSM_BOOL CsmFarJump(CSM_MACHINE *M, CSM_U16 Selector, CSM_U64 Offset, CSM_U32 OpSize) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);

  if (!(Cpu->ModeFlags & CSM_MODE_PE) || (Cpu->ModeFlags & CSM_MODE_VM)) {
    Cpu->Seg[X86_SEG_CS].Selector = Selector;
    Cpu->Seg[X86_SEG_CS].Base     = (CSM_U64)Selector << 4;
    if (Cpu->ModeFlags & CSM_MODE_VM) {
      Cpu->Seg[X86_SEG_CS].Limit = 0xFFFFu;
      Cpu->Seg[X86_SEG_CS].Attr  = 0x00FBu;
    }
    Cpu->Rip = (OpSize == 2u) ? (Offset & 0xFFFFULL) : (Offset & 0xFFFFFFFFULL);
    CsmCpuUpdateMode(Cpu);
    return CSM_TRUE;
  }

  CSM_U16 SelIdx = Selector & 0xFFFCu;
  if (SelIdx == 0) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
    return CSM_FALSE;
  }

  CSM_U64  DescLo = 0, DescLin = 0;
  CSM_BOOL Bounds = CSM_FALSE;
  if (!CsmReadDescriptor(M, Selector, CSM_FALSE, &DescLo, NULL, &DescLin, &Bounds)) {
    if (Bounds) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    }
    return CSM_FALSE;
  }

  CSM_U16 Attr = (CSM_U16)((DescLo >> 40) & 0xF0FFu);
  CSM_U32 Type = Attr & 0x0Fu;

  // Call gate transfer on JMP FAR
  if (!(Attr & X86_SEG_ATTR_S) && (Type == 0xCu || Type == 0x4u)) {
    CSM_BOOL IsLma = (Cpu->ModeFlags & CSM_MODE_LMA) != 0;
    CSM_U32  Rpl   = Selector & 3u;
    CSM_U32  Dpl   = (Attr & X86_SEG_ATTR_DPL_MASK) >> X86_SEG_ATTR_DPL_SHIFT;
    if (IsLma && Type != 0xCu) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
      return CSM_FALSE;
    }
    if (Dpl < Cpu->Cpl || Dpl < Rpl) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
      return CSM_FALSE;
    }
    if (!(Attr & X86_SEG_ATTR_P)) {
      CsmRaiseException(M, X86_EXC_NP, CSM_TRUE, SelIdx);
      return CSM_FALSE;
    }

    CSM_U64 GateHi = 0;
    if (IsLma) {
      if (!CsmReadDescriptor(M, Selector, CSM_TRUE, &DescLo, &GateHi, &DescLin, &Bounds)) {
        if (Bounds) {
          CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
        }
        return CSM_FALSE;
      }
    }

    CSM_U16 GateSel = (CSM_U16)((DescLo >> 16) & 0xFFFFULL);
    CSM_U64 GateOff = (DescLo & 0xFFFFULL) | (((DescLo >> 48) & 0xFFFFULL) << 16);
    if (IsLma) {
      GateOff |= (GateHi & 0xFFFFFFFFULL) << 32;
    } else if (Type == 0x4u) {
      GateOff &= 0xFFFFULL;
    }

    CSM_SEG TargetCs;
    CSM_U64 TargetRip = 0, CsLin = 0, CsLo = 0;
    CSM_U32 GateOp = IsLma ? 8u : ((Type == 0xCu) ? 4u : 2u);
    if (!CsmValidateCodeTarget(M, GateSel, GateOff, GateOp, CSM_FALSE,
                               &TargetCs, &TargetRip, &CsLin, &CsLo)) {
      return CSM_FALSE;
    }
    CsmMarkDescriptorAccessed(M, CsLin, CsLo);
    Cpu->Seg[X86_SEG_CS] = TargetCs;
    Cpu->Rip             = TargetRip;
    CsmCpuUpdateMode(Cpu);
    return CSM_TRUE;
  }

  // Normal code segment transfer
  CSM_SEG TargetCs;
  CSM_U64 TargetRip = 0, CsLin = 0, CsLo = 0;
  if (!CsmValidateCodeTarget(M, Selector, Offset, OpSize, CSM_FALSE,
                             &TargetCs, &TargetRip, &CsLin, &CsLo)) {
    return CSM_FALSE;
  }
  CsmMarkDescriptorAccessed(M, CsLin, CsLo);
  Cpu->Seg[X86_SEG_CS] = TargetCs;
  Cpu->Rip             = TargetRip;
  CsmCpuUpdateMode(Cpu);
  return CSM_TRUE;
}

static CSM_BOOL CsmReadTssStack(CSM_MACHINE *M, CSM_U32 TargetCpl, CSM_U32 Ist,
                                CSM_U64 *RspOut, CSM_U16 *SsOut) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if ((Cpu->Tr.Selector & 0xFFFCu) == 0 || !(Cpu->Tr.Attr & X86_SEG_ATTR_P)) {
    CsmRaiseException(M, X86_EXC_TS, CSM_TRUE, Cpu->Tr.Selector & 0xFFFCu);
    return CSM_FALSE;
  }

  if (Cpu->ModeFlags & CSM_MODE_LMA) {
    CSM_U64 Off;
    if (Ist != 0) {
      Off = 36ULL + (CSM_U64)(Ist - 1u) * 8ULL;
    } else {
      Off = 4ULL + (CSM_U64)TargetCpl * 8ULL;
    }
    if (Off + 7ULL > (CSM_U64)Cpu->Tr.Limit) {
      CsmRaiseException(M, X86_EXC_TS, CSM_TRUE, Cpu->Tr.Selector & 0xFFFCu);
      return CSM_FALSE;
    }
    CSM_U8 Buf[8];
    if (!CsmLinearRead(M, Cpu->Tr.Base + Off, 8u, CSM_FALSE, CSM_FALSE, Buf)) {
      return CSM_FALSE;
    }
    *RspOut = CsmReadLe64(Buf);
    *SsOut  = (CSM_U16)TargetCpl;  // Null selector with RPL = TargetCpl in 64-bit mode
    return CSM_TRUE;
  }

  CSM_U32 TrType = Cpu->Tr.Attr & 0x0Fu;
  if (TrType == 0x9u || TrType == 0xBu) {
    // 32-bit TSS
    CSM_U64 Off = 4ULL + (CSM_U64)TargetCpl * 8ULL;
    if (Off + 5ULL > (CSM_U64)Cpu->Tr.Limit) {
      CsmRaiseException(M, X86_EXC_TS, CSM_TRUE, Cpu->Tr.Selector & 0xFFFCu);
      return CSM_FALSE;
    }
    CSM_U8 Buf[6];
    if (!CsmLinearRead(M, (Cpu->Tr.Base + Off) & 0xFFFFFFFFULL, 6u, CSM_FALSE, CSM_FALSE, Buf)) {
      return CSM_FALSE;
    }
    *RspOut = (CSM_U64)CsmReadLe32(Buf);
    *SsOut  = CsmReadLe16(Buf + 4);
    return CSM_TRUE;
  }

  // 16-bit TSS
  CSM_U64 Off = 2ULL + (CSM_U64)TargetCpl * 4ULL;
  if (Off + 3ULL > (CSM_U64)Cpu->Tr.Limit) {
    CsmRaiseException(M, X86_EXC_TS, CSM_TRUE, Cpu->Tr.Selector & 0xFFFCu);
    return CSM_FALSE;
  }
  CSM_U8 Buf[4];
  if (!CsmLinearRead(M, (Cpu->Tr.Base + Off) & 0xFFFFFFFFULL, 4u, CSM_FALSE, CSM_FALSE, Buf)) {
    return CSM_FALSE;
  }
  *RspOut = (CSM_U64)CsmReadLe16(Buf);
  *SsOut  = CsmReadLe16(Buf + 2);
  return CSM_TRUE;
}

static CSM_BOOL CsmValidateStackSeg(CSM_MACHINE *M, CSM_U16 SsSel, CSM_U32 TargetCpl,
                                    CSM_BOOL Is64Target, CSM_BOOL FaultAsTs,
                                    CSM_SEG *SsOut, CSM_U64 *DescLinOut, CSM_U64 *DescLoOut) {
  CSM_U16 SelIdx = SsSel & 0xFFFCu;
  CSM_U32 Rpl    = SsSel & 3u;
  CSM_U8  ErrVec = FaultAsTs ? X86_EXC_TS : X86_EXC_GP;

  if (SelIdx == 0) {
    if (Is64Target && TargetCpl < 3u && Rpl == TargetCpl) {
      SsOut->Selector = SsSel;
      SsOut->Base     = 0;
      SsOut->Limit    = 0xFFFFFFFFu;
      SsOut->Attr     = (CSM_U16)(X86_SEG_ATTR_P | X86_SEG_ATTR_S | 0x0003u |
                                  (TargetCpl << X86_SEG_ATTR_DPL_SHIFT));
      *DescLinOut = 0;
      *DescLoOut  = 0;
      return CSM_TRUE;
    }
    CsmRaiseException(M, ErrVec, CSM_TRUE, 0);
    return CSM_FALSE;
  }

  CSM_U64  DescLo = 0, DescLin = 0;
  CSM_BOOL Bounds = CSM_FALSE;
  if (!CsmReadDescriptor(M, SsSel, CSM_FALSE, &DescLo, NULL, &DescLin, &Bounds)) {
    if (Bounds) {
      CsmRaiseException(M, ErrVec, CSM_TRUE, SelIdx);
    }
    return CSM_FALSE;
  }

  CSM_U64 Base;
  CSM_U32 Limit;
  CSM_U16 Attr;
  CsmDecodeDesc8(DescLo, &Base, &Limit, &Attr);

  CSM_U32 Type = Attr & 0x0Fu;
  CSM_U32 Dpl  = (Attr & X86_SEG_ATTR_DPL_MASK) >> X86_SEG_ATTR_DPL_SHIFT;

  if (!(Attr & X86_SEG_ATTR_S) || (Type & 0x8u) != 0 || (Type & 0x2u) == 0 ||
      Rpl != TargetCpl || Dpl != TargetCpl) {
    CsmRaiseException(M, ErrVec, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }
  if (!(Attr & X86_SEG_ATTR_P)) {
    CsmRaiseException(M, FaultAsTs ? X86_EXC_TS : X86_EXC_SS, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  SsOut->Selector = SsSel;
  SsOut->Base     = Base;
  SsOut->Limit    = Limit;
  SsOut->Attr     = (CSM_U16)(Attr | 0x0001u);
  *DescLinOut     = DescLin;
  *DescLoOut      = DescLo;
  return CSM_TRUE;
}

CSM_BOOL CsmFarCall(CSM_MACHINE *M, CSM_U16 Selector, CSM_U64 Offset,
                    CSM_U32 OpSize, CSM_U64 NextRip) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);

  if (!(Cpu->ModeFlags & CSM_MODE_PE) || (Cpu->ModeFlags & CSM_MODE_VM)) {
    CSM_U64 OldRsp = Cpu->Regs[X86_RSP];
    if (!CsmPush(M, OpSize, Cpu->Seg[X86_SEG_CS].Selector) ||
        !CsmPush(M, OpSize, NextRip)) {
      Cpu->Regs[X86_RSP] = OldRsp;
      return CSM_FALSE;
    }
    Cpu->Seg[X86_SEG_CS].Selector = Selector;
    Cpu->Seg[X86_SEG_CS].Base     = (CSM_U64)Selector << 4;
    if (Cpu->ModeFlags & CSM_MODE_VM) {
      Cpu->Seg[X86_SEG_CS].Limit = 0xFFFFu;
      Cpu->Seg[X86_SEG_CS].Attr  = 0x00FBu;
    }
    Cpu->Rip = (OpSize == 2u) ? (Offset & 0xFFFFULL) : (Offset & 0xFFFFFFFFULL);
    CsmCpuUpdateMode(Cpu);
    return CSM_TRUE;
  }

  CSM_U16 SelIdx = Selector & 0xFFFCu;
  if (SelIdx == 0) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
    return CSM_FALSE;
  }

  CSM_U64  DescLo = 0, DescLin = 0;
  CSM_BOOL Bounds = CSM_FALSE;
  if (!CsmReadDescriptor(M, Selector, CSM_FALSE, &DescLo, NULL, &DescLin, &Bounds)) {
    if (Bounds) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    }
    return CSM_FALSE;
  }

  CSM_U16 Attr = (CSM_U16)((DescLo >> 40) & 0xF0FFu);
  CSM_U32 Type = Attr & 0x0Fu;

  // Call gate
  if (!(Attr & X86_SEG_ATTR_S) && (Type == 0xCu || Type == 0x4u)) {
    CSM_BOOL IsLma = (Cpu->ModeFlags & CSM_MODE_LMA) != 0;
    CSM_U32  Rpl   = Selector & 3u;
    CSM_U32  Dpl   = (Attr & X86_SEG_ATTR_DPL_MASK) >> X86_SEG_ATTR_DPL_SHIFT;
    if (IsLma && Type != 0xCu) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
      return CSM_FALSE;
    }
    if (Dpl < Cpu->Cpl || Dpl < Rpl) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
      return CSM_FALSE;
    }
    if (!(Attr & X86_SEG_ATTR_P)) {
      CsmRaiseException(M, X86_EXC_NP, CSM_TRUE, SelIdx);
      return CSM_FALSE;
    }

    CSM_U64 GateHi = 0;
    if (IsLma) {
      if (!CsmReadDescriptor(M, Selector, CSM_TRUE, &DescLo, &GateHi, &DescLin, &Bounds)) {
        if (Bounds) {
          CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
        }
        return CSM_FALSE;
      }
    }

    CSM_U16 GateSel    = (CSM_U16)((DescLo >> 16) & 0xFFFFULL);
    CSM_U32 ParamCount = IsLma ? 0u : (CSM_U32)((DescLo >> 32) & 0x1FULL);
    CSM_U64 GateOff    = (DescLo & 0xFFFFULL) | (((DescLo >> 48) & 0xFFFFULL) << 16);
    if (IsLma) {
      GateOff |= (GateHi & 0xFFFFFFFFULL) << 32;
    } else if (Type == 0x4u) {
      GateOff &= 0xFFFFULL;
    }

    CSM_U32 GateOp = IsLma ? 8u : ((Type == 0xCu) ? 4u : 2u);
    CSM_SEG TargetCs;
    CSM_U64 TargetRip = 0, CsLin = 0, CsLo = 0;
    if (!CsmValidateCodeTarget(M, GateSel, GateOff, GateOp, CSM_TRUE,
                               &TargetCs, &TargetRip, &CsLin, &CsLo)) {
      return CSM_FALSE;
    }

    CSM_U32 NewCpl = TargetCs.Selector & 3u;
    if (NewCpl < Cpu->Cpl) {
      // Inter-privilege call gate: switch stack via TSS
      CSM_U64 NewRsp = 0;
      CSM_U16 NewSsSel = 0;
      if (!CsmReadTssStack(M, NewCpl, 0, &NewRsp, &NewSsSel)) {
        return CSM_FALSE;
      }

      CSM_SEG NewSs;
      CSM_U64 SsLin = 0, SsLo = 0;
      CSM_BOOL Target64 = IsLma && ((TargetCs.Attr & X86_SEG_ATTR_L) != 0);
      if (!CsmValidateStackSeg(M, NewSsSel, NewCpl, Target64, CSM_TRUE, &NewSs, &SsLin, &SsLo)) {
        return CSM_FALSE;
      }

      // Copy parameters from caller stack (32/16-bit PM only)
      CSM_U8 ParamBuf[32 * 4];
      CSM_U32 ParamBytes = ParamCount * GateOp;
      if (ParamBytes > 0) {
        CSM_U64 CallerSp = CsmGetSp(Cpu, CsmStackWidth(Cpu));
        if (!CsmMemRead(M, X86_SEG_SS, CallerSp, ParamBytes, ParamBuf)) {
          return CSM_FALSE;
        }
      }

      // Build complete callee stack frame: [OldRip][OldCs][Params...][OldEsp][OldSs]
      CSM_U8  Frame[32 * 4 + 32];
      CSM_U32 Pos = 0;
      if (GateOp == 8u) {
        CsmWriteLe64(Frame + Pos, NextRip); Pos += 8u;
        CsmWriteLe64(Frame + Pos, Cpu->Seg[X86_SEG_CS].Selector); Pos += 8u;
        CsmWriteLe64(Frame + Pos, Cpu->Regs[X86_RSP]); Pos += 8u;
        CsmWriteLe64(Frame + Pos, Cpu->Seg[X86_SEG_SS].Selector); Pos += 8u;
      } else if (GateOp == 4u) {
        CsmWriteLe32(Frame + Pos, (CSM_U32)NextRip); Pos += 4u;
        CsmWriteLe32(Frame + Pos, Cpu->Seg[X86_SEG_CS].Selector); Pos += 4u;
        if (ParamBytes > 0) {
          CsmCopyMem(Frame + Pos, ParamBuf, ParamBytes);
          Pos += ParamBytes;
        }
        CsmWriteLe32(Frame + Pos, (CSM_U32)Cpu->Regs[X86_RSP]); Pos += 4u;
        CsmWriteLe32(Frame + Pos, Cpu->Seg[X86_SEG_SS].Selector); Pos += 4u;
      } else {
        CsmWriteLe16(Frame + Pos, (CSM_U16)NextRip); Pos += 2u;
        CsmWriteLe16(Frame + Pos, Cpu->Seg[X86_SEG_CS].Selector); Pos += 2u;
        if (ParamBytes > 0) {
          CsmCopyMem(Frame + Pos, ParamBuf, ParamBytes);
          Pos += ParamBytes;
        }
        CsmWriteLe16(Frame + Pos, (CSM_U16)Cpu->Regs[X86_RSP]); Pos += 2u;
        CsmWriteLe16(Frame + Pos, Cpu->Seg[X86_SEG_SS].Selector); Pos += 2u;
      }

      CSM_U32 NewStackW = Target64 ? 8u : ((NewSs.Attr & X86_SEG_ATTR_DB) ? 4u : 2u);
      CSM_U64 FrameOff  = NewRsp - (CSM_U64)Pos;
      if (NewStackW == 4u) {
        FrameOff &= 0xFFFFFFFFULL;
      } else if (NewStackW == 2u) {
        FrameOff &= 0xFFFFULL;
      }

      CSM_U64 FrameLin;
      if (Target64) {
        FrameLin = FrameOff;
        if (!CsmIsCanonical(FrameLin) || !CsmIsCanonical(FrameLin + Pos - 1ULL)) {
          CsmRaiseException(M, X86_EXC_SS, CSM_TRUE, 0);
          return CSM_FALSE;
        }
      } else {
        if (!CsmSegCheckLimit(&NewSs, FrameOff, Pos, CSM_TRUE, CSM_FALSE)) {
          CsmRaiseException(M, X86_EXC_SS, CSM_TRUE, 0);
          return CSM_FALSE;
        }
        FrameLin = (NewSs.Base + FrameOff) & 0xFFFFFFFFULL;
      }

      if (!CsmLinearWrite(M, FrameLin, Pos, NewCpl == 3u, Frame)) {
        return CSM_FALSE;
      }

      CsmMarkDescriptorAccessed(M, CsLin, CsLo);
      if (SsLin != 0) {
        CsmMarkDescriptorAccessed(M, SsLin, SsLo);
      }
      Cpu->Cpl             = NewCpl;
      Cpu->Seg[X86_SEG_SS] = NewSs;
      CsmSetSp(Cpu, NewStackW, FrameOff);
      Cpu->Seg[X86_SEG_CS] = TargetCs;
      Cpu->Rip             = TargetRip;
      CsmCpuUpdateMode(Cpu);
      return CSM_TRUE;
    }

    // Same-privilege call gate
    CSM_U64 OldRsp = Cpu->Regs[X86_RSP];
    if (!CsmPush(M, GateOp, Cpu->Seg[X86_SEG_CS].Selector) ||
        !CsmPush(M, GateOp, NextRip)) {
      Cpu->Regs[X86_RSP] = OldRsp;
      return CSM_FALSE;
    }
    CsmMarkDescriptorAccessed(M, CsLin, CsLo);
    Cpu->Seg[X86_SEG_CS] = TargetCs;
    Cpu->Rip             = TargetRip;
    CsmCpuUpdateMode(Cpu);
    return CSM_TRUE;
  }

  // Same-privilege direct code segment far call
  CSM_SEG TargetCs;
  CSM_U64 TargetRip = 0, CsLin = 0, CsLo = 0;
  if (!CsmValidateCodeTarget(M, Selector, Offset, OpSize, CSM_FALSE,
                             &TargetCs, &TargetRip, &CsLin, &CsLo)) {
    return CSM_FALSE;
  }

  CSM_U64 OldRsp = Cpu->Regs[X86_RSP];
  if (!CsmPush(M, OpSize, Cpu->Seg[X86_SEG_CS].Selector) ||
      !CsmPush(M, OpSize, NextRip)) {
    Cpu->Regs[X86_RSP] = OldRsp;
    return CSM_FALSE;
  }

  CsmMarkDescriptorAccessed(M, CsLin, CsLo);
  Cpu->Seg[X86_SEG_CS] = TargetCs;
  Cpu->Rip             = TargetRip;
  CsmCpuUpdateMode(Cpu);
  return CSM_TRUE;
}

CSM_BOOL CsmFarRet(CSM_MACHINE *M, CSM_U32 OpSize, CSM_U16 Imm16) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U64 OldRsp = Cpu->Regs[X86_RSP];

  if (!(Cpu->ModeFlags & CSM_MODE_PE) || (Cpu->ModeFlags & CSM_MODE_VM)) {
    CSM_U64 NewRip = 0, NewCs = 0;
    if (!CsmPop(M, OpSize, &NewRip) || !CsmPop(M, OpSize, &NewCs)) {
      Cpu->Regs[X86_RSP] = OldRsp;
      return CSM_FALSE;
    }
    CSM_U32 Width = CsmStackWidth(Cpu);
    CsmSetSp(Cpu, Width, CsmGetSp(Cpu, Width) + (CSM_U64)Imm16);
    Cpu->Seg[X86_SEG_CS].Selector = (CSM_U16)NewCs;
    Cpu->Seg[X86_SEG_CS].Base     = (CSM_U64)((CSM_U16)NewCs) << 4;
    if (Cpu->ModeFlags & CSM_MODE_VM) {
      Cpu->Seg[X86_SEG_CS].Limit = 0xFFFFu;
      Cpu->Seg[X86_SEG_CS].Attr  = 0x00FBu;
    }
    Cpu->Rip = (OpSize == 2u) ? (NewRip & 0xFFFFULL) : (NewRip & 0xFFFFFFFFULL);
    CsmCpuUpdateMode(Cpu);
    return CSM_TRUE;
  }

  CSM_U64 NewRipVal = 0, NewCsVal = 0;
  if (!CsmPop(M, OpSize, &NewRipVal) || !CsmPop(M, OpSize, &NewCsVal)) {
    Cpu->Regs[X86_RSP] = OldRsp;
    return CSM_FALSE;
  }

  CSM_U16 NewCs  = (CSM_U16)NewCsVal;
  CSM_U16 SelIdx = NewCs & 0xFFFCu;
  CSM_U32 NewCpl = NewCs & 3u;

  if (SelIdx == 0 || NewCpl < Cpu->Cpl) {
    Cpu->Regs[X86_RSP] = OldRsp;
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  CSM_U64  CsLo = 0, CsLin = 0;
  CSM_BOOL Bounds = CSM_FALSE;
  if (!CsmReadDescriptor(M, NewCs, CSM_FALSE, &CsLo, NULL, &CsLin, &Bounds)) {
    Cpu->Regs[X86_RSP] = OldRsp;
    if (Bounds) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    }
    return CSM_FALSE;
  }

  CSM_U64 CsBase;
  CSM_U32 CsLimit;
  CSM_U16 CsAttr;
  CsmDecodeDesc8(CsLo, &CsBase, &CsLimit, &CsAttr);

  CSM_U32 CsType = CsAttr & 0x0Fu;
  CSM_U32 CsDpl  = (CsAttr & X86_SEG_ATTR_DPL_MASK) >> X86_SEG_ATTR_DPL_SHIFT;
  if (!(CsAttr & X86_SEG_ATTR_S) || (CsType & 0x8u) == 0) {
    Cpu->Regs[X86_RSP] = OldRsp;
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }
  if (((CsType & 0x4u) && CsDpl > NewCpl) || (!(CsType & 0x4u) && CsDpl != NewCpl)) {
    Cpu->Regs[X86_RSP] = OldRsp;
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }
  if (!(CsAttr & X86_SEG_ATTR_P)) {
    Cpu->Regs[X86_RSP] = OldRsp;
    CsmRaiseException(M, X86_EXC_NP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  CSM_BOOL IsLma    = (Cpu->ModeFlags & CSM_MODE_LMA) != 0;
  CSM_BOOL Target64 = IsLma && ((CsAttr & X86_SEG_ATTR_L) != 0);
  if (Target64 && (CsAttr & X86_SEG_ATTR_DB)) {
    Cpu->Regs[X86_RSP] = OldRsp;
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  CSM_U64 TargetRip = NewRipVal;
  if (Target64) {
    if (!CsmIsCanonical(TargetRip)) {
      Cpu->Regs[X86_RSP] = OldRsp;
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }
  } else {
    TargetRip = (OpSize == 2u) ? (TargetRip & 0xFFFFULL) : (TargetRip & 0xFFFFFFFFULL);
    if (TargetRip > (CSM_U64)CsLimit) {
      Cpu->Regs[X86_RSP] = OldRsp;
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }
  }

  CSM_U32 CurStackW = CsmStackWidth(Cpu);
  CsmSetSp(Cpu, CurStackW, CsmGetSp(Cpu, CurStackW) + (CSM_U64)Imm16);

  if (NewCpl == Cpu->Cpl) {
    CsmMarkDescriptorAccessed(M, CsLin, CsLo);
    Cpu->Seg[X86_SEG_CS].Selector = NewCs;
    Cpu->Seg[X86_SEG_CS].Base     = CsBase;
    Cpu->Seg[X86_SEG_CS].Limit    = CsLimit;
    Cpu->Seg[X86_SEG_CS].Attr     = (CSM_U16)(CsAttr | 0x0001u);
    Cpu->Rip                      = TargetRip;
    CsmCpuUpdateMode(Cpu);
    return CSM_TRUE;
  }

  // Outer-privilege return (NewCpl > Cpu->Cpl)
  CSM_U64 NewRspVal = 0, NewSsVal = 0;
  if (!CsmPop(M, OpSize, &NewRspVal) || !CsmPop(M, OpSize, &NewSsVal)) {
    Cpu->Regs[X86_RSP] = OldRsp;
    return CSM_FALSE;
  }

  CSM_SEG NewSs;
  CSM_U64 SsLin = 0, SsLo = 0;
  if (!CsmValidateStackSeg(M, (CSM_U16)NewSsVal, NewCpl, Target64, CSM_FALSE,
                           &NewSs, &SsLin, &SsLo)) {
    Cpu->Regs[X86_RSP] = OldRsp;
    return CSM_FALSE;
  }

  CsmMarkDescriptorAccessed(M, CsLin, CsLo);
  if (SsLin != 0) {
    CsmMarkDescriptorAccessed(M, SsLin, SsLo);
  }

  Cpu->Cpl                      = NewCpl;
  Cpu->Seg[X86_SEG_CS].Selector = NewCs;
  Cpu->Seg[X86_SEG_CS].Base     = CsBase;
  Cpu->Seg[X86_SEG_CS].Limit    = CsLimit;
  Cpu->Seg[X86_SEG_CS].Attr     = (CSM_U16)(CsAttr | 0x0001u);
  Cpu->Seg[X86_SEG_SS]          = NewSs;
  Cpu->Rip                      = TargetRip;

  CSM_U32 NewStackW = Target64 ? 8u : ((NewSs.Attr & X86_SEG_ATTR_DB) ? 4u : 2u);
  CsmSetSp(Cpu, NewStackW, NewRspVal + (CSM_U64)Imm16);
  CsmNullifyPrivilegedDataSegs(Cpu, NewCpl);
  CsmCpuUpdateMode(Cpu);
  return CSM_TRUE;
}

// ---------------------------------------------------------------------------
// Interrupts, Exceptions, Task Gate & IRET
// ---------------------------------------------------------------------------

static CSM_BOOL CsmTaskSwitch32(CSM_MACHINE *M, CSM_U16 TssSel, CSM_BOOL HasCode, CSM_U32 ErrorCode) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U16 SelIdx = TssSel & 0xFFFCu;
  if (SelIdx == 0 || (TssSel & 4u) != 0) {
    CsmRaiseException(M, X86_EXC_TS, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  CSM_U64  DescLo = 0, DescLin = 0;
  CSM_BOOL Bounds = CSM_FALSE;
  if (!CsmReadDescriptor(M, TssSel, CSM_FALSE, &DescLo, NULL, &DescLin, &Bounds)) {
    if (Bounds) {
      CsmRaiseException(M, X86_EXC_TS, CSM_TRUE, SelIdx);
    }
    return CSM_FALSE;
  }

  CSM_U64 Base;
  CSM_U32 Limit;
  CSM_U16 Attr;
  CsmDecodeDesc8(DescLo, &Base, &Limit, &Attr);

  CSM_U32 Type = Attr & 0x0Fu;
  if ((Attr & X86_SEG_ATTR_S) != 0 || Type != 0x9u || Limit < 0x67u) {
    CsmRaiseException(M, X86_EXC_TS, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }
  if (!(Attr & X86_SEG_ATTR_P)) {
    CsmRaiseException(M, X86_EXC_NP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  // Save current state into old 32-bit TSS if present
  if ((Cpu->Tr.Selector & 0xFFFCu) != 0 && Cpu->Tr.Limit >= 0x67u) {
    CSM_U8 OldTss[0x68];
    if (CsmLinearRead(M, Cpu->Tr.Base & 0xFFFFFFFFULL, 0x68u, CSM_FALSE, CSM_FALSE, OldTss)) {
      CsmWriteLe32(OldTss + 0x20, (CSM_U32)Cpu->Rip);
      CsmWriteLe32(OldTss + 0x24, (CSM_U32)Cpu->Rflags);
      CsmWriteLe32(OldTss + 0x28, (CSM_U32)Cpu->Regs[X86_RAX]);
      CsmWriteLe32(OldTss + 0x2C, (CSM_U32)Cpu->Regs[X86_RCX]);
      CsmWriteLe32(OldTss + 0x30, (CSM_U32)Cpu->Regs[X86_RDX]);
      CsmWriteLe32(OldTss + 0x34, (CSM_U32)Cpu->Regs[X86_RBX]);
      CsmWriteLe32(OldTss + 0x38, (CSM_U32)Cpu->Regs[X86_RSP]);
      CsmWriteLe32(OldTss + 0x3C, (CSM_U32)Cpu->Regs[X86_RBP]);
      CsmWriteLe32(OldTss + 0x40, (CSM_U32)Cpu->Regs[X86_RSI]);
      CsmWriteLe32(OldTss + 0x44, (CSM_U32)Cpu->Regs[X86_RDI]);
      CsmWriteLe16(OldTss + 0x48, Cpu->Seg[X86_SEG_ES].Selector);
      CsmWriteLe16(OldTss + 0x4C, Cpu->Seg[X86_SEG_CS].Selector);
      CsmWriteLe16(OldTss + 0x50, Cpu->Seg[X86_SEG_SS].Selector);
      CsmWriteLe16(OldTss + 0x54, Cpu->Seg[X86_SEG_DS].Selector);
      CsmWriteLe16(OldTss + 0x58, Cpu->Seg[X86_SEG_FS].Selector);
      CsmWriteLe16(OldTss + 0x5C, Cpu->Seg[X86_SEG_GS].Selector);
      CsmLinearWrite(M, Cpu->Tr.Base & 0xFFFFFFFFULL, 0x68u, CSM_FALSE, OldTss);
    }
  }

  CSM_U8 NewTss[0x68];
  if (!CsmLinearRead(M, Base & 0xFFFFFFFFULL, 0x68u, CSM_FALSE, CSM_FALSE, NewTss)) {
    return CSM_FALSE;
  }

  // Write previous task link into new TSS
  CSM_U8 LinkBuf[2];
  CsmWriteLe16(LinkBuf, Cpu->Tr.Selector);
  CsmLinearWrite(M, Base & 0xFFFFFFFFULL, 2u, CSM_FALSE, LinkBuf);

  // Mark new TSS busy
  CSM_U8 Byte5 = (CSM_U8)(((DescLo >> 40) & 0xFFULL) | 0x02ULL);
  CsmLinearWrite(M, DescLin + 5ULL, 1u, CSM_FALSE, &Byte5);

  Cpu->Tr.Selector = TssSel;
  Cpu->Tr.Base     = Base;
  Cpu->Tr.Limit    = Limit;
  Cpu->Tr.Attr     = (CSM_U16)(Attr | 0x0002u);

  CSM_U32 NewCr3 = CsmReadLe32(NewTss + 0x1C);
  if ((Cpu->Cr0 & X86_CR0_PG) && NewCr3 != (CSM_U32)Cpu->Cr3) {
    Cpu->Cr3 = (CSM_U64)NewCr3;
    CsmTlbFlushNonGlobal(Cpu);
  }

  Cpu->Cr0 |= X86_CR0_TS;
  Cpu->Rip            = (CSM_U64)CsmReadLe32(NewTss + 0x20);
  Cpu->Rflags         = ((CSM_U64)CsmReadLe32(NewTss + 0x24) & CSM_RFLAGS_MOD_MASK) | X86_FLAG_NT | 0x2ULL;
  Cpu->Regs[X86_RAX]  = (CSM_U64)CsmReadLe32(NewTss + 0x28);
  Cpu->Regs[X86_RCX]  = (CSM_U64)CsmReadLe32(NewTss + 0x2C);
  Cpu->Regs[X86_RDX]  = (CSM_U64)CsmReadLe32(NewTss + 0x30);
  Cpu->Regs[X86_RBX]  = (CSM_U64)CsmReadLe32(NewTss + 0x34);
  Cpu->Regs[X86_RSP]  = (CSM_U64)CsmReadLe32(NewTss + 0x38);
  Cpu->Regs[X86_RBP]  = (CSM_U64)CsmReadLe32(NewTss + 0x3C);
  Cpu->Regs[X86_RSI]  = (CSM_U64)CsmReadLe32(NewTss + 0x40);
  Cpu->Regs[X86_RDI]  = (CSM_U64)CsmReadLe32(NewTss + 0x44);

  CSM_U16 NewLdt = CsmReadLe16(NewTss + 0x60);
  CSM_U16 NewCs  = CsmReadLe16(NewTss + 0x4C);
  Cpu->Cpl       = NewCs & 3u;

  CsmLoadLdt(M, NewLdt);
  CsmLoadSegment(M, X86_SEG_CS, NewCs);
  CsmLoadSegment(M, X86_SEG_SS, CsmReadLe16(NewTss + 0x50));
  CsmLoadSegment(M, X86_SEG_ES, CsmReadLe16(NewTss + 0x48));
  CsmLoadSegment(M, X86_SEG_DS, CsmReadLe16(NewTss + 0x54));
  CsmLoadSegment(M, X86_SEG_FS, CsmReadLe16(NewTss + 0x58));
  CsmLoadSegment(M, X86_SEG_GS, CsmReadLe16(NewTss + 0x5C));
  CsmCpuUpdateMode(Cpu);

  if (HasCode) {
    if (!CsmPush(M, 4u, ErrorCode)) {
      return CSM_FALSE;
    }
  }
  Cpu->Halted = 0;
  return CSM_TRUE;
}

static CSM_BOOL CsmDeliverVector(CSM_MACHINE *M, CSM_U8 Vector, CSM_BOOL IsException,
                                 CSM_BOOL IsSoftware, CSM_BOOL HasCode,
                                 CSM_U32 ErrorCode, CSM_U64 ReturnRip) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);

  // -------------------------------------------------------------------------
  // Real Mode IVT Delivery
  // -------------------------------------------------------------------------
  if (!(Cpu->ModeFlags & CSM_MODE_PE)) {
    CSM_U64 IvtOff = (CSM_U64)Vector * 4ULL;
    if (IvtOff + 3ULL > (CSM_U64)Cpu->IdtrLimit) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }
    CSM_U8 IvtBuf[4];
    if (!CsmLinearRead(M, (Cpu->IdtrBase + IvtOff) & 0xFFFFFFFFULL, 4u, CSM_FALSE, CSM_FALSE, IvtBuf)) {
      return CSM_FALSE;
    }
    CSM_U16 NewIp = CsmReadLe16(IvtBuf);
    CSM_U16 NewCs = CsmReadLe16(IvtBuf + 2);

    CSM_U64 OldRsp = Cpu->Regs[X86_RSP];
    if (!CsmPush(M, 2u, Cpu->Rflags & 0xFFFFULL) ||
        !CsmPush(M, 2u, Cpu->Seg[X86_SEG_CS].Selector) ||
        !CsmPush(M, 2u, ReturnRip & 0xFFFFULL)) {
      Cpu->Regs[X86_RSP] = OldRsp;
      return CSM_FALSE;
    }

    Cpu->Rflags &= ~(X86_FLAG_IF | X86_FLAG_TF | X86_FLAG_AC);
    Cpu->Seg[X86_SEG_CS].Selector = NewCs;
    Cpu->Seg[X86_SEG_CS].Base     = (CSM_U64)NewCs << 4;
    Cpu->Rip                      = NewIp;
    Cpu->Halted                   = 0;
    Cpu->InhibitIrq               = 0;
    CsmCpuUpdateMode(Cpu);
    return CSM_TRUE;
  }

  CSM_U32 ExtBit = (!IsSoftware && (!IsException || Cpu->ExcDepth > 1u)) ? 1u : 0u;
  CSM_U32 IdtErr = ((CSM_U32)Vector << 3) | 2u | ExtBit;

  // -------------------------------------------------------------------------
  // 64-bit Long Mode IDT Delivery (16-byte gates, IST, 16-byte alignment)
  // -------------------------------------------------------------------------
  if (Cpu->ModeFlags & CSM_MODE_LMA) {
    CSM_U64 IdtOff = (CSM_U64)Vector * 16ULL;
    if (IdtOff + 15ULL > (CSM_U64)Cpu->IdtrLimit) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, IdtErr);
      return CSM_FALSE;
    }
    CSM_U64 GateLin = Cpu->IdtrBase + IdtOff;
    if (!CsmIsCanonical(GateLin) || !CsmIsCanonical(GateLin + 15ULL)) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, IdtErr);
      return CSM_FALSE;
    }
    CSM_U8 GateBuf[16];
    if (!CsmLinearRead(M, GateLin, 16u, CSM_FALSE, CSM_FALSE, GateBuf)) {
      return CSM_FALSE;
    }

    CSM_U64 GateLo     = CsmReadLe64(GateBuf);
    CSM_U64 GateHi     = CsmReadLe64(GateBuf + 8);
    CSM_U16 GateSel    = (CSM_U16)((GateLo >> 16) & 0xFFFFULL);
    CSM_U32 Ist        = (CSM_U32)((GateLo >> 32) & 0x7ULL);
    CSM_U32 GateType   = (CSM_U32)((GateLo >> 40) & 0x0FULL);
    CSM_U32 GateS      = (CSM_U32)((GateLo >> 44) & 1ULL);
    CSM_U32 GateDpl    = (CSM_U32)((GateLo >> 45) & 3ULL);
    CSM_U32 GateP      = (CSM_U32)((GateLo >> 47) & 1ULL);
    CSM_U64 GateOffset = (GateLo & 0xFFFFULL) |
                         (((GateLo >> 48) & 0xFFFFULL) << 16) |
                         ((GateHi & 0xFFFFFFFFULL) << 32);

    if (GateS != 0 || (GateType != 0xEu && GateType != 0xFu)) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, IdtErr);
      return CSM_FALSE;
    }
    if (IsSoftware && GateDpl < Cpu->Cpl) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, IdtErr);
      return CSM_FALSE;
    }
    if (!GateP) {
      CsmRaiseException(M, X86_EXC_NP, CSM_TRUE, IdtErr);
      return CSM_FALSE;
    }

    CSM_U16 SelIdx = GateSel & 0xFFFCu;
    CSM_U32 SelErr = SelIdx | ExtBit;
    if (SelIdx == 0) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, ExtBit);
      return CSM_FALSE;
    }

    CSM_U64  CsLo = 0, CsLin = 0;
    CSM_BOOL Bounds = CSM_FALSE;
    if (!CsmReadDescriptor(M, GateSel, CSM_FALSE, &CsLo, NULL, &CsLin, &Bounds)) {
      if (Bounds) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelErr);
      }
      return CSM_FALSE;
    }

    CSM_U64 CsBase;
    CSM_U32 CsLimit;
    CSM_U16 CsAttr;
    CsmDecodeDesc8(CsLo, &CsBase, &CsLimit, &CsAttr);

    CSM_U32 CsType = CsAttr & 0x0Fu;
    CSM_U32 CsDpl  = (CsAttr & X86_SEG_ATTR_DPL_MASK) >> X86_SEG_ATTR_DPL_SHIFT;
    if (!(CsAttr & X86_SEG_ATTR_S) || (CsType & 0x8u) == 0 ||
        !(CsAttr & X86_SEG_ATTR_L) || (CsAttr & X86_SEG_ATTR_DB) ||
        CsDpl > Cpu->Cpl) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelErr);
      return CSM_FALSE;
    }
    if (!(CsAttr & X86_SEG_ATTR_P)) {
      CsmRaiseException(M, X86_EXC_NP, CSM_TRUE, SelErr);
      return CSM_FALSE;
    }
    if (!CsmIsCanonical(GateOffset)) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }

    CSM_U32  NewCpl      = (CsType & 0x4u) ? Cpu->Cpl : CsDpl;
    CSM_BOOL StackSwitch = (Ist != 0) || (NewCpl < Cpu->Cpl);
    CSM_U64  NewRsp      = Cpu->Regs[X86_RSP];
    CSM_U16  NewSsSel    = Cpu->Seg[X86_SEG_SS].Selector;

    if (StackSwitch) {
      if (!CsmReadTssStack(M, NewCpl, Ist, &NewRsp, &NewSsSel)) {
        return CSM_FALSE;
      }
    }

    // 64-bit interrupt/exception ALWAYS aligns RSP down to 16 bytes
    NewRsp &= ~0xFULL;

    CSM_U32 FrameSize = HasCode ? 48u : 40u;
    CSM_U64 FrameBase = NewRsp - (CSM_U64)FrameSize;
    if (!CsmIsCanonical(FrameBase) || !CsmIsCanonical(NewRsp - 1ULL)) {
      CsmRaiseException(M, X86_EXC_SS, CSM_TRUE, 0);
      return CSM_FALSE;
    }

    CSM_U8  Frame[48];
    CSM_U32 Pos = 0;
    if (HasCode) {
      CsmWriteLe64(Frame + Pos, (CSM_U64)ErrorCode); Pos += 8u;
    }
    CsmWriteLe64(Frame + Pos, ReturnRip); Pos += 8u;
    CsmWriteLe64(Frame + Pos, (CSM_U64)Cpu->Seg[X86_SEG_CS].Selector); Pos += 8u;
    CsmWriteLe64(Frame + Pos, Cpu->Rflags); Pos += 8u;
    CsmWriteLe64(Frame + Pos, Cpu->Regs[X86_RSP]); Pos += 8u;
    CsmWriteLe64(Frame + Pos, (CSM_U64)Cpu->Seg[X86_SEG_SS].Selector);

    if (!CsmLinearWrite(M, FrameBase, FrameSize, NewCpl == 3u, Frame)) {
      return CSM_FALSE;
    }

    CsmMarkDescriptorAccessed(M, CsLin, CsLo);
    Cpu->Cpl = NewCpl;
    if (StackSwitch) {
      Cpu->Seg[X86_SEG_SS].Selector = NewSsSel;
      Cpu->Seg[X86_SEG_SS].Base     = 0;
      Cpu->Seg[X86_SEG_SS].Limit    = 0xFFFFFFFFu;
      Cpu->Seg[X86_SEG_SS].Attr     = (CSM_U16)(X86_SEG_ATTR_P | X86_SEG_ATTR_S | 0x0003u |
                                                (NewCpl << X86_SEG_ATTR_DPL_SHIFT));
    }
    Cpu->Regs[X86_RSP]            = FrameBase;
    Cpu->Seg[X86_SEG_CS].Selector = (CSM_U16)(SelIdx | NewCpl);
    Cpu->Seg[X86_SEG_CS].Base     = CsBase;
    Cpu->Seg[X86_SEG_CS].Limit    = CsLimit;
    Cpu->Seg[X86_SEG_CS].Attr     = (CSM_U16)(CsAttr | 0x0001u);
    Cpu->Rip                      = GateOffset;

    Cpu->Rflags &= ~(X86_FLAG_TF | X86_FLAG_NT | X86_FLAG_RF | X86_FLAG_VM);
    if (GateType == 0xEu) {
      Cpu->Rflags &= ~X86_FLAG_IF;
    }
    Cpu->Halted     = 0;
    Cpu->InhibitIrq = 0;
    CsmCpuUpdateMode(Cpu);
    return CSM_TRUE;
  }

  // -------------------------------------------------------------------------
  // 32-bit Protected Mode IDT Delivery (8-byte gates, TSS stack switch, Task Gates, V8086)
  // -------------------------------------------------------------------------
  {
    CSM_BOOL WasVm = (Cpu->ModeFlags & CSM_MODE_VM) != 0;
    if (WasVm && IsSoftware && Vector != 1u && Vector != 3u && Vector != 4u) {
      CSM_U32 Iopl = (CSM_U32)((Cpu->Rflags >> X86_FLAG_IOPL_SHIFT) & 3u);
      if (Iopl < 3u) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        return CSM_FALSE;
      }
    }

    CSM_U64 IdtOff = (CSM_U64)Vector * 8ULL;
    if (IdtOff + 7ULL > (CSM_U64)Cpu->IdtrLimit) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, IdtErr);
      return CSM_FALSE;
    }
    CSM_U8 GateBuf[8];
    if (!CsmLinearRead(M, (Cpu->IdtrBase + IdtOff) & 0xFFFFFFFFULL, 8u, CSM_FALSE, CSM_FALSE, GateBuf)) {
      return CSM_FALSE;
    }

    CSM_U64 GateLo     = CsmReadLe64(GateBuf);
    CSM_U16 GateSel    = (CSM_U16)((GateLo >> 16) & 0xFFFFULL);
    CSM_U32 GateType   = (CSM_U32)((GateLo >> 40) & 0x0FULL);
    CSM_U32 GateS      = (CSM_U32)((GateLo >> 44) & 1ULL);
    CSM_U32 GateDpl    = (CSM_U32)((GateLo >> 45) & 3ULL);
    CSM_U32 GateP      = (CSM_U32)((GateLo >> 47) & 1ULL);
    CSM_U64 GateOffset = (GateLo & 0xFFFFULL) | (((GateLo >> 48) & 0xFFFFULL) << 16);

    if (GateS != 0) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, IdtErr);
      return CSM_FALSE;
    }
    if (IsSoftware && GateDpl < Cpu->Cpl) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, IdtErr);
      return CSM_FALSE;
    }
    if (!GateP) {
      CsmRaiseException(M, X86_EXC_NP, CSM_TRUE, IdtErr);
      return CSM_FALSE;
    }

    // Task Gate (Type == 0x5)
    if (GateType == 0x5u) {
      return CsmTaskSwitch32(M, GateSel, HasCode, ErrorCode);
    }

    CSM_BOOL GateIs32;
    CSM_BOOL ClearIf;
    if (GateType == 0xEu) {
      GateIs32 = CSM_TRUE;  ClearIf = CSM_TRUE;
    } else if (GateType == 0xFu) {
      GateIs32 = CSM_TRUE;  ClearIf = CSM_FALSE;
    } else if (GateType == 0x6u) {
      GateIs32 = CSM_FALSE; ClearIf = CSM_TRUE;
    } else if (GateType == 0x7u) {
      GateIs32 = CSM_FALSE; ClearIf = CSM_FALSE;
    } else {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, IdtErr);
      return CSM_FALSE;
    }

    if (!GateIs32) {
      GateOffset &= 0xFFFFULL;
    }

    CSM_U16 SelIdx = GateSel & 0xFFFCu;
    CSM_U32 SelErr = SelIdx | ExtBit;
    if (SelIdx == 0) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, ExtBit);
      return CSM_FALSE;
    }

    CSM_U64  CsLo = 0, CsLin = 0;
    CSM_BOOL Bounds = CSM_FALSE;
    if (!CsmReadDescriptor(M, GateSel, CSM_FALSE, &CsLo, NULL, &CsLin, &Bounds)) {
      if (Bounds) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelErr);
      }
      return CSM_FALSE;
    }

    CSM_U64 CsBase;
    CSM_U32 CsLimit;
    CSM_U16 CsAttr;
    CsmDecodeDesc8(CsLo, &CsBase, &CsLimit, &CsAttr);

    CSM_U32 CsType = CsAttr & 0x0Fu;
    CSM_U32 CsDpl  = (CsAttr & X86_SEG_ATTR_DPL_MASK) >> X86_SEG_ATTR_DPL_SHIFT;
    if (!(CsAttr & X86_SEG_ATTR_S) || (CsType & 0x8u) == 0 || CsDpl > Cpu->Cpl) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelErr);
      return CSM_FALSE;
    }
    if (!(CsAttr & X86_SEG_ATTR_P)) {
      CsmRaiseException(M, X86_EXC_NP, CSM_TRUE, SelErr);
      return CSM_FALSE;
    }
    if (GateOffset > (CSM_U64)CsLimit) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }

    CSM_U32  NewCpl      = (CsType & 0x4u) ? Cpu->Cpl : CsDpl;
    if (WasVm && NewCpl != 0u) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelErr);
      return CSM_FALSE;
    }
    CSM_BOOL StackSwitch = WasVm || (NewCpl < Cpu->Cpl);
    CSM_SEG  TargetSs    = Cpu->Seg[X86_SEG_SS];
    CSM_U64  TargetSp    = CsmGetSp(Cpu, CsmStackWidth(Cpu));
    CSM_U64  SsLin       = 0, SsLo = 0;

    if (StackSwitch) {
      CSM_U16 NewSsSel = 0;
      if (!CsmReadTssStack(M, NewCpl, 0, &TargetSp, &NewSsSel)) {
        return CSM_FALSE;
      }
      if (!CsmValidateStackSeg(M, NewSsSel, NewCpl, CSM_FALSE, CSM_TRUE, &TargetSs, &SsLin, &SsLo)) {
        return CSM_FALSE;
      }
    }

    CSM_U8  Frame[40];
    CSM_U32 Pos = 0;
    if (GateIs32) {
      if (HasCode) {
        CsmWriteLe32(Frame + Pos, ErrorCode); Pos += 4u;
      }
      CsmWriteLe32(Frame + Pos, (CSM_U32)ReturnRip); Pos += 4u;
      CsmWriteLe32(Frame + Pos, Cpu->Seg[X86_SEG_CS].Selector); Pos += 4u;
      CsmWriteLe32(Frame + Pos, (CSM_U32)Cpu->Rflags); Pos += 4u;
      if (StackSwitch) {
        CsmWriteLe32(Frame + Pos, (CSM_U32)Cpu->Regs[X86_RSP]); Pos += 4u;
        CsmWriteLe32(Frame + Pos, Cpu->Seg[X86_SEG_SS].Selector); Pos += 4u;
      }
      if (WasVm) {
        CsmWriteLe32(Frame + Pos, Cpu->Seg[X86_SEG_ES].Selector); Pos += 4u;
        CsmWriteLe32(Frame + Pos, Cpu->Seg[X86_SEG_DS].Selector); Pos += 4u;
        CsmWriteLe32(Frame + Pos, Cpu->Seg[X86_SEG_FS].Selector); Pos += 4u;
        CsmWriteLe32(Frame + Pos, Cpu->Seg[X86_SEG_GS].Selector); Pos += 4u;
      }
    } else {
      if (HasCode) {
        CsmWriteLe16(Frame + Pos, (CSM_U16)ErrorCode); Pos += 2u;
      }
      CsmWriteLe16(Frame + Pos, (CSM_U16)ReturnRip); Pos += 2u;
      CsmWriteLe16(Frame + Pos, Cpu->Seg[X86_SEG_CS].Selector); Pos += 2u;
      CsmWriteLe16(Frame + Pos, (CSM_U16)Cpu->Rflags); Pos += 2u;
      if (StackSwitch) {
        CsmWriteLe16(Frame + Pos, (CSM_U16)Cpu->Regs[X86_RSP]); Pos += 2u;
        CsmWriteLe16(Frame + Pos, Cpu->Seg[X86_SEG_SS].Selector); Pos += 2u;
      }
      if (WasVm) {
        CsmWriteLe16(Frame + Pos, Cpu->Seg[X86_SEG_ES].Selector); Pos += 2u;
        CsmWriteLe16(Frame + Pos, Cpu->Seg[X86_SEG_DS].Selector); Pos += 2u;
        CsmWriteLe16(Frame + Pos, Cpu->Seg[X86_SEG_FS].Selector); Pos += 2u;
        CsmWriteLe16(Frame + Pos, Cpu->Seg[X86_SEG_GS].Selector); Pos += 2u;
      }
    }

    CSM_U32 TargetStackW = (TargetSs.Attr & X86_SEG_ATTR_DB) ? 4u : 2u;
    CSM_U64 FrameOff     = TargetSp - (CSM_U64)Pos;
    FrameOff = (TargetStackW == 4u) ? (FrameOff & 0xFFFFFFFFULL) : (FrameOff & 0xFFFFULL);

    if (!CsmSegCheckLimit(&TargetSs, FrameOff, Pos, CSM_TRUE, CSM_FALSE)) {
      CsmRaiseException(M, X86_EXC_SS, CSM_TRUE, StackSwitch ? (TargetSs.Selector & 0xFFFCu) : 0u);
      return CSM_FALSE;
    }

    CSM_U64 FrameLin = (TargetSs.Base + FrameOff) & 0xFFFFFFFFULL;
    if (!CsmLinearWrite(M, FrameLin, Pos, NewCpl == 3u, Frame)) {
      return CSM_FALSE;
    }

    CsmMarkDescriptorAccessed(M, CsLin, CsLo);
    if (StackSwitch && SsLin != 0) {
      CsmMarkDescriptorAccessed(M, SsLin, SsLo);
    }

    Cpu->Cpl = NewCpl;
    if (StackSwitch) {
      Cpu->Seg[X86_SEG_SS] = TargetSs;
    }
    if (WasVm) {
      static const X86_SEG_ID kVmSegs[4] = { X86_SEG_ES, X86_SEG_DS, X86_SEG_FS, X86_SEG_GS };
      for (CSM_U32 s = 0; s < 4u; s++) {
        Cpu->Seg[kVmSegs[s]].Selector = 0;
        Cpu->Seg[kVmSegs[s]].Base     = 0;
        Cpu->Seg[kVmSegs[s]].Limit    = 0;
        Cpu->Seg[kVmSegs[s]].Attr     = 0;
      }
    }
    CsmSetSp(Cpu, TargetStackW, FrameOff);
    Cpu->Seg[X86_SEG_CS].Selector = (CSM_U16)(SelIdx | NewCpl);
    Cpu->Seg[X86_SEG_CS].Base     = CsBase;
    Cpu->Seg[X86_SEG_CS].Limit    = CsLimit;
    Cpu->Seg[X86_SEG_CS].Attr     = (CSM_U16)(CsAttr | 0x0001u);
    Cpu->Rip                      = GateOffset;

    Cpu->Rflags &= ~(X86_FLAG_TF | X86_FLAG_NT | X86_FLAG_RF | X86_FLAG_VM);
    if (ClearIf) {
      Cpu->Rflags &= ~X86_FLAG_IF;
    }
    Cpu->Halted     = 0;
    Cpu->InhibitIrq = 0;
    CsmCpuUpdateMode(Cpu);
    return CSM_TRUE;
  }
}

void CsmDeliverPendingException(CSM_MACHINE *M) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);

  while (Cpu->ExcPending) {
    CSM_U8   Vec     = Cpu->ExcVector;
    CSM_BOOL HasCode = Cpu->ExcHasCode;
    CSM_U32  Code    = Cpu->ExcErrorCode;
    CSM_U64  Cr2     = Cpu->ExcCr2;

    Cpu->ExcPending = CSM_FALSE;
    if (Vec == X86_EXC_PF) {
      Cpu->Cr2 = Cr2;
    }

    Cpu->ExcDepth++;
    if (Cpu->ExcDepth >= 3u) {
      CsmLogMsg(M, "Triple fault at RIP=0x%llx vec=%u cr2=0x%llx\n",
                (unsigned long long)Cpu->Rip, (unsigned)Vec, (unsigned long long)Cpu->Cr2);
      M->ExitReason   = CSM_EXIT_TRIPLE_FAULT;
      M->Running      = CSM_FALSE;
      Cpu->Halted     = 1u;
      Cpu->ExcDepth   = 0;
      Cpu->ExcPending = CSM_FALSE;
      return;
    }

    if (CsmDeliverVector(M, Vec, CSM_TRUE, CSM_FALSE, HasCode, Code, Cpu->Rip)) {
      Cpu->ExcDepth = 0;
      return;
    }

    // Delivery itself faulted: escalate to Double Fault (#DF) or Triple Fault
    if (Cpu->ExcDepth == 1u) {
      Cpu->ExcPending   = CSM_TRUE;
      Cpu->ExcVector    = X86_EXC_DF;
      Cpu->ExcHasCode   = CSM_TRUE;
      Cpu->ExcErrorCode = 0;
    } else {
      CsmLogMsg(M, "Triple fault during #DF delivery at RIP=0x%llx cr2=0x%llx\n",
                (unsigned long long)Cpu->Rip, (unsigned long long)Cpu->Cr2);
      M->ExitReason   = CSM_EXIT_TRIPLE_FAULT;
      M->Running      = CSM_FALSE;
      Cpu->Halted     = 1u;
      Cpu->ExcDepth   = 0;
      Cpu->ExcPending = CSM_FALSE;
      return;
    }
  }
}

CSM_BOOL CsmDeliverExternalInterrupt(CSM_MACHINE *M, CSM_U8 Vector) {
  return CsmDeliverVector(M, Vector, CSM_FALSE, CSM_FALSE, CSM_FALSE, 0, CsmCurCpu(M)->Rip);
}

CSM_BOOL CsmDeliverSoftwareInt(CSM_MACHINE *M, CSM_U8 Vector, CSM_U64 NextRip) {
  return CsmDeliverVector(M, Vector, CSM_FALSE, CSM_TRUE, CSM_FALSE, 0, NextRip);
}

CSM_BOOL CsmDoIret(CSM_MACHINE *M, CSM_U32 OpSize) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U64 OldRsp = Cpu->Regs[X86_RSP];

  // Real Mode IRET / IRETD
  if (!(Cpu->ModeFlags & CSM_MODE_PE)) {
    CSM_U64 NewRip = 0, NewCs = 0, NewFlags = 0;
    if (!CsmPop(M, OpSize, &NewRip) ||
        !CsmPop(M, OpSize, &NewCs) ||
        !CsmPop(M, OpSize, &NewFlags)) {
      Cpu->Regs[X86_RSP] = OldRsp;
      return CSM_FALSE;
    }
    Cpu->Seg[X86_SEG_CS].Selector = (CSM_U16)NewCs;
    Cpu->Seg[X86_SEG_CS].Base     = (CSM_U64)((CSM_U16)NewCs) << 4;
    if (OpSize == 2u) {
      Cpu->Rip    = NewRip & 0xFFFFULL;
      Cpu->Rflags = (Cpu->Rflags & ~0xFFFFULL) | (NewFlags & CSM_RFLAGS_REAL16) | 0x2ULL;
    } else {
      Cpu->Rip    = NewRip & 0xFFFFFFFFULL;
      Cpu->Rflags = (NewFlags & CSM_RFLAGS_REAL32) | 0x2ULL;
    }
    CsmCpuUpdateMode(Cpu);
    return CSM_TRUE;
  }

  // Virtual-8086 Mode IRET / IRETD
  if (Cpu->ModeFlags & CSM_MODE_VM) {
    CSM_U32 Iopl = (CSM_U32)((Cpu->Rflags >> X86_FLAG_IOPL_SHIFT) & 3u);
    if (Iopl < 3u) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }
    CSM_U64 NewRip = 0, NewCs = 0, NewFlags = 0;
    if (!CsmPop(M, OpSize, &NewRip) ||
        !CsmPop(M, OpSize, &NewCs) ||
        !CsmPop(M, OpSize, &NewFlags)) {
      Cpu->Regs[X86_RSP] = OldRsp;
      return CSM_FALSE;
    }
    Cpu->Seg[X86_SEG_CS].Selector = (CSM_U16)NewCs;
    Cpu->Seg[X86_SEG_CS].Base     = (CSM_U64)((CSM_U16)NewCs) << 4;
    Cpu->Seg[X86_SEG_CS].Limit    = 0xFFFFu;
    Cpu->Seg[X86_SEG_CS].Attr     = 0x00FBu;
    if (OpSize == 2u) {
      Cpu->Rip    = NewRip & 0xFFFFULL;
      Cpu->Rflags = (Cpu->Rflags & ~(0xFFFFULL & ~X86_FLAG_IOPL_MASK)) |
                    (NewFlags & CSM_RFLAGS_REAL16 & ~X86_FLAG_IOPL_MASK) | X86_FLAG_VM | 0x2ULL;
    } else {
      Cpu->Rip    = NewRip & 0xFFFFULL;
      Cpu->Rflags = (Cpu->Rflags & (X86_FLAG_VM | X86_FLAG_IOPL_MASK | X86_FLAG_VIP | X86_FLAG_VIF)) |
                    (NewFlags & CSM_RFLAGS_REAL32 & ~(X86_FLAG_VM | X86_FLAG_IOPL_MASK | X86_FLAG_VIP | X86_FLAG_VIF)) |
                    X86_FLAG_VM | 0x2ULL;
    }
    CsmCpuUpdateMode(Cpu);
    return CSM_TRUE;
  }

  // Protected Mode / Compatibility Mode / 64-bit Long Mode IRET
  CSM_BOOL Is64Mode = (Cpu->ModeFlags & CSM_MODE_CS64) != 0;
  CSM_BOOL IsLma    = (Cpu->ModeFlags & CSM_MODE_LMA) != 0;

  CSM_U64 NewRipVal = 0, NewCsVal = 0, NewFlags = 0;
  if (!CsmPop(M, OpSize, &NewRipVal) ||
      !CsmPop(M, OpSize, &NewCsVal) ||
      !CsmPop(M, OpSize, &NewFlags)) {
    Cpu->Regs[X86_RSP] = OldRsp;
    return CSM_FALSE;
  }

  // Return to Virtual-8086 Mode (32-bit IRETD from CPL=0 with popped EFLAGS.VM=1)
  if (!IsLma && Cpu->Cpl == 0u && OpSize == 4u && (NewFlags & X86_FLAG_VM)) {
    CSM_U64 NewEsp = 0, NewSs = 0, NewEs = 0, NewDs = 0, NewFs = 0, NewGs = 0;
    if (!CsmPop(M, 4u, &NewEsp) || !CsmPop(M, 4u, &NewSs) ||
        !CsmPop(M, 4u, &NewEs)  || !CsmPop(M, 4u, &NewDs) ||
        !CsmPop(M, 4u, &NewFs)  || !CsmPop(M, 4u, &NewGs)) {
      Cpu->Regs[X86_RSP] = OldRsp;
      return CSM_FALSE;
    }
    Cpu->Rflags = (NewFlags & CSM_RFLAGS_MOD_MASK) | X86_FLAG_VM | 0x2ULL;
    Cpu->Cpl    = 3u;
    Cpu->Rip    = NewRipVal & 0xFFFFULL;
    Cpu->Regs[X86_RSP] = (Cpu->Regs[X86_RSP] & ~0xFFFFFFFFULL) | (NewEsp & 0xFFFFULL);

    CSM_U16 Sels[6] = {
      (CSM_U16)NewEs, (CSM_U16)NewCsVal, (CSM_U16)NewSs,
      (CSM_U16)NewDs, (CSM_U16)NewFs,    (CSM_U16)NewGs
    };
    for (CSM_U32 s = 0; s < 6u; s++) {
      Cpu->Seg[s].Selector = Sels[s];
      Cpu->Seg[s].Base     = (CSM_U64)Sels[s] << 4;
      Cpu->Seg[s].Limit    = 0xFFFFu;
      Cpu->Seg[s].Attr     = (s == (CSM_U32)X86_SEG_CS) ? 0x00FBu : 0x00F3u;
    }
    CsmCpuUpdateMode(Cpu);
    return CSM_TRUE;
  }

  CSM_U16 NewCs  = (CSM_U16)NewCsVal;
  CSM_U16 SelIdx = NewCs & 0xFFFCu;
  CSM_U32 NewCpl = NewCs & 3u;

  if (SelIdx == 0 || NewCpl < Cpu->Cpl) {
    Cpu->Regs[X86_RSP] = OldRsp;
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  CSM_U64  CsLo = 0, CsLin = 0;
  CSM_BOOL Bounds = CSM_FALSE;
  if (!CsmReadDescriptor(M, NewCs, CSM_FALSE, &CsLo, NULL, &CsLin, &Bounds)) {
    Cpu->Regs[X86_RSP] = OldRsp;
    if (Bounds) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    }
    return CSM_FALSE;
  }

  CSM_U64 CsBase;
  CSM_U32 CsLimit;
  CSM_U16 CsAttr;
  CsmDecodeDesc8(CsLo, &CsBase, &CsLimit, &CsAttr);

  CSM_U32 CsType = CsAttr & 0x0Fu;
  CSM_U32 CsDpl  = (CsAttr & X86_SEG_ATTR_DPL_MASK) >> X86_SEG_ATTR_DPL_SHIFT;
  if (!(CsAttr & X86_SEG_ATTR_S) || (CsType & 0x8u) == 0) {
    Cpu->Regs[X86_RSP] = OldRsp;
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }
  if (((CsType & 0x4u) && CsDpl > NewCpl) || (!(CsType & 0x4u) && CsDpl != NewCpl)) {
    Cpu->Regs[X86_RSP] = OldRsp;
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }
  if (!(CsAttr & X86_SEG_ATTR_P)) {
    Cpu->Regs[X86_RSP] = OldRsp;
    CsmRaiseException(M, X86_EXC_NP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  CSM_BOOL Target64 = IsLma && ((CsAttr & X86_SEG_ATTR_L) != 0);
  if (Target64 && (CsAttr & X86_SEG_ATTR_DB)) {
    Cpu->Regs[X86_RSP] = OldRsp;
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, SelIdx);
    return CSM_FALSE;
  }

  CSM_U64 TargetRip = NewRipVal;
  if (Target64) {
    if (!CsmIsCanonical(TargetRip)) {
      Cpu->Regs[X86_RSP] = OldRsp;
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }
  } else {
    TargetRip = (OpSize == 2u) ? (TargetRip & 0xFFFFULL) : (TargetRip & 0xFFFFFFFFULL);
    if (TargetRip > (CSM_U64)CsLimit) {
      Cpu->Regs[X86_RSP] = OldRsp;
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }
  }

  // In 64-bit mode, IRET ALWAYS pops RSP and SS; in 32-bit/compat mode, only when NewCpl > Cpl
  CSM_BOOL PopStack = Is64Mode || (NewCpl > Cpu->Cpl);
  CSM_U64  NewRspVal = 0, NewSsVal = 0;
  CSM_SEG  NewSs;
  CSM_U64  SsLin = 0, SsLo = 0;

  if (PopStack) {
    if (!CsmPop(M, OpSize, &NewRspVal) || !CsmPop(M, OpSize, &NewSsVal)) {
      Cpu->Regs[X86_RSP] = OldRsp;
      return CSM_FALSE;
    }
    if (!CsmValidateStackSeg(M, (CSM_U16)NewSsVal, NewCpl, Target64, CSM_FALSE,
                             &NewSs, &SsLin, &SsLo)) {
      Cpu->Regs[X86_RSP] = OldRsp;
      return CSM_FALSE;
    }
  }

  // Apply RFLAGS respecting current CPL and IOPL
  CSM_U64 CurFlags = Cpu->Rflags;
  CSM_U32 CurIopl  = (CSM_U32)((CurFlags >> X86_FLAG_IOPL_SHIFT) & 3ULL);
  CSM_U64 AllowMask = (OpSize == 2u) ? CSM_RFLAGS_REAL16 : CSM_RFLAGS_MOD_MASK;
  if (IsLma) {
    AllowMask &= ~X86_FLAG_VM;  // VM86 not permitted in Long Mode
  }
  if (Cpu->Cpl > 0) {
    AllowMask &= ~(X86_FLAG_IOPL_MASK | X86_FLAG_VIF | X86_FLAG_VIP | X86_FLAG_VM);
  }
  if (Cpu->Cpl > CurIopl) {
    AllowMask &= ~X86_FLAG_IF;
  }

  CSM_U64 UpdatedFlags = ((CurFlags & ~AllowMask) | (NewFlags & AllowMask) | 0x2ULL) & CSM_RFLAGS_MOD_MASK;

  CsmMarkDescriptorAccessed(M, CsLin, CsLo);
  if (PopStack && SsLin != 0) {
    CsmMarkDescriptorAccessed(M, SsLin, SsLo);
  }

  CSM_BOOL PrivDrop             = (NewCpl > Cpu->Cpl);
  Cpu->Cpl                      = NewCpl;
  Cpu->Rflags                   = UpdatedFlags;
  Cpu->Seg[X86_SEG_CS].Selector = NewCs;
  Cpu->Seg[X86_SEG_CS].Base     = CsBase;
  Cpu->Seg[X86_SEG_CS].Limit    = CsLimit;
  Cpu->Seg[X86_SEG_CS].Attr     = (CSM_U16)(CsAttr | 0x0001u);
  Cpu->Rip                      = TargetRip;

  if (PopStack) {
    Cpu->Seg[X86_SEG_SS] = NewSs;
    if (Target64) {
      Cpu->Regs[X86_RSP] = (OpSize == 8u) ? NewRspVal : (NewRspVal & 0xFFFFFFFFULL);
    } else {
      CSM_U32 NewStackW = (NewSs.Attr & X86_SEG_ATTR_DB) ? 4u : 2u;
      CsmSetSp(Cpu, NewStackW, NewRspVal);
    }
  }

  if (PrivDrop) {
    CsmNullifyPrivilegedDataSegs(Cpu, NewCpl);
  }

  CsmCpuUpdateMode(Cpu);
  return CSM_TRUE;
}

// Intel SDM Vol. 1 §19.5.2: Check TSS I/O Permission Bitmap when CPL > IOPL or in V8086 mode
CSM_BOOL CsmCheckIoPerm(CSM_MACHINE *M, CSM_U16 Port, CSM_U32 Size) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if (!(Cpu->ModeFlags & CSM_MODE_PE)) {
    return CSM_TRUE;
  }
  CSM_U32 Iopl = (CSM_U32)((Cpu->Rflags >> X86_FLAG_IOPL_SHIFT) & 3u);
  if (!(Cpu->ModeFlags & CSM_MODE_VM) && Cpu->Cpl <= Iopl) {
    return CSM_TRUE;
  }
  // Check 32-bit or 64-bit TSS I/O Permission Bitmap at TR.Base + IoMapBase
  if ((Cpu->Tr.Selector & 0xFFFCu) == 0 || !(Cpu->Tr.Attr & X86_SEG_ATTR_P) || Cpu->Tr.Limit < 0x67u) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
    return CSM_FALSE;
  }
  CSM_U8 IoBaseBuf[2];
  CSM_U64 TssBase = (Cpu->ModeFlags & CSM_MODE_LMA) ? Cpu->Tr.Base : (Cpu->Tr.Base & 0xFFFFFFFFULL);
  if (!CsmLinearRead(M, TssBase + 0x66ULL, 2u, CSM_FALSE, CSM_FALSE, IoBaseBuf)) {
    return CSM_FALSE;
  }
  CSM_U32 IoBase = (CSM_U32)CsmReadLe16(IoBaseBuf);
  for (CSM_U32 i = 0; i < Size; i++) {
    CSM_U32 P = (CSM_U32)Port + i;
    CSM_U32 ByteOff = IoBase + (P >> 3);
    if (P > 0xFFFFu || ByteOff > Cpu->Tr.Limit) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }
    CSM_U8 Byte = 0xFFu;
    if (!CsmLinearRead(M, TssBase + (CSM_U64)ByteOff, 1u, CSM_FALSE, CSM_FALSE, &Byte)) {
      return CSM_FALSE;
    }
    if ((Byte & (1u << (P & 7u))) != 0u) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }
  }
  return CSM_TRUE;
}
// ---------------------------------------------------------------------------

CSM_BOOL CsmDoSyscall(CSM_MACHINE *M, CSM_U64 NextRip) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);

  if (!(Cpu->Efer & X86_EFER_SCE) || !(Cpu->ModeFlags & CSM_MODE_LMA)) {
    CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
    return CSM_FALSE;
  }

  Cpu->Regs[X86_RCX] = NextRip;
  Cpu->Regs[X86_R11] = Cpu->Rflags;
  Cpu->Rip           = (Cpu->ModeFlags & CSM_MODE_CS64) ? Cpu->MsrLstar : Cpu->MsrCstar;
  Cpu->Rflags        = ((Cpu->Rflags & ~Cpu->MsrSfmask) | 0x2ULL) & CSM_RFLAGS_MOD_MASK;

  CSM_U16 StarCs = (CSM_U16)((Cpu->MsrStar >> 32) & 0xFFFFULL);

  Cpu->Seg[X86_SEG_CS].Selector = (CSM_U16)(StarCs & 0xFFFCu);
  Cpu->Seg[X86_SEG_CS].Base     = 0;
  Cpu->Seg[X86_SEG_CS].Limit    = 0xFFFFFFFFu;
  Cpu->Seg[X86_SEG_CS].Attr     = 0xA09Bu;  // G=1, L=1, D=0, P=1, DPL=0, S=1, Code R/A

  Cpu->Seg[X86_SEG_SS].Selector = (CSM_U16)((StarCs + 8u) & 0xFFFCu);
  Cpu->Seg[X86_SEG_SS].Base     = 0;
  Cpu->Seg[X86_SEG_SS].Limit    = 0xFFFFFFFFu;
  Cpu->Seg[X86_SEG_SS].Attr     = 0xC093u;  // G=1, B=1, L=0, P=1, DPL=0, S=1, Data W/A

  Cpu->Cpl = 0;
  CsmCpuUpdateMode(Cpu);
  return CSM_TRUE;
}

CSM_BOOL CsmDoSysret(CSM_MACHINE *M, CSM_BOOL Is64) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);

  if (!(Cpu->Efer & X86_EFER_SCE) || !(Cpu->ModeFlags & CSM_MODE_CS64)) {
    CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
    return CSM_FALSE;
  }
  if (Cpu->Cpl != 0) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
    return CSM_FALSE;
  }

  CSM_U64 NewRip = Is64 ? Cpu->Regs[X86_RCX] : (Cpu->Regs[X86_RCX] & 0xFFFFFFFFULL);
  if (Is64 && !CsmIsCanonical(NewRip)) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
    return CSM_FALSE;
  }

  CSM_U16 StarRet = (CSM_U16)((Cpu->MsrStar >> 48) & 0xFFFFULL);

  if (Is64) {
    Cpu->Seg[X86_SEG_CS].Selector = (CSM_U16)((StarRet + 16u) | 3u);
    Cpu->Seg[X86_SEG_CS].Base     = 0;
    Cpu->Seg[X86_SEG_CS].Limit    = 0xFFFFFFFFu;
    Cpu->Seg[X86_SEG_CS].Attr     = 0xA0FBu;  // G=1, L=1, D=0, P=1, DPL=3, S=1, Code R/A
  } else {
    // 32-bit compatibility mode return
    Cpu->Seg[X86_SEG_CS].Selector = (CSM_U16)(StarRet | 3u);
    Cpu->Seg[X86_SEG_CS].Base     = 0;
    Cpu->Seg[X86_SEG_CS].Limit    = 0xFFFFFFFFu;
    Cpu->Seg[X86_SEG_CS].Attr     = 0xC0FBu;  // G=1, D=1, L=0, P=1, DPL=3, S=1, Code R/A
  }

  Cpu->Seg[X86_SEG_SS].Selector = (CSM_U16)((StarRet + 8u) | 3u);
  Cpu->Seg[X86_SEG_SS].Base     = 0;
  Cpu->Seg[X86_SEG_SS].Limit    = 0xFFFFFFFFu;
  Cpu->Seg[X86_SEG_SS].Attr     = 0xC0F3u;  // G=1, B=1, L=0, P=1, DPL=3, S=1, Data W/A

  // Clear RF (bit 16) and VM (bit 17), force bit 1 = 1
  Cpu->Rflags = (Cpu->Regs[X86_R11] & 0x003C7FD5ULL) | 0x2ULL;
  Cpu->Rip    = NewRip;
  Cpu->Cpl    = 3u;
  CsmCpuUpdateMode(Cpu);
  return CSM_TRUE;
}

CSM_BOOL CsmDoSysenter(CSM_MACHINE *M) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);

  if (!(Cpu->ModeFlags & CSM_MODE_PE)) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
    return CSM_FALSE;
  }

  CSM_U16 Cs = (CSM_U16)(Cpu->MsrSysenterCs & 0xFFFCu);
  if (Cs == 0) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
    return CSM_FALSE;
  }

  Cpu->Rflags &= ~(X86_FLAG_VM | X86_FLAG_IF);
  Cpu->Cpl = 0;

  if (Cpu->ModeFlags & CSM_MODE_LMA) {
    Cpu->Rip                      = Cpu->MsrSysenterEip;
    Cpu->Regs[X86_RSP]            = Cpu->MsrSysenterEsp;
    Cpu->Seg[X86_SEG_CS].Selector = Cs;
    Cpu->Seg[X86_SEG_CS].Base     = 0;
    Cpu->Seg[X86_SEG_CS].Limit    = 0xFFFFFFFFu;
    Cpu->Seg[X86_SEG_CS].Attr     = 0xA09Bu;
  } else {
    Cpu->Rip                      = Cpu->MsrSysenterEip & 0xFFFFFFFFULL;
    Cpu->Regs[X86_RSP]            = Cpu->MsrSysenterEsp & 0xFFFFFFFFULL;
    Cpu->Seg[X86_SEG_CS].Selector = Cs;
    Cpu->Seg[X86_SEG_CS].Base     = 0;
    Cpu->Seg[X86_SEG_CS].Limit    = 0xFFFFFFFFu;
    Cpu->Seg[X86_SEG_CS].Attr     = 0xC09Bu;
  }

  Cpu->Seg[X86_SEG_SS].Selector = (CSM_U16)(Cs + 8u);
  Cpu->Seg[X86_SEG_SS].Base     = 0;
  Cpu->Seg[X86_SEG_SS].Limit    = 0xFFFFFFFFu;
  Cpu->Seg[X86_SEG_SS].Attr     = 0xC093u;

  CsmCpuUpdateMode(Cpu);
  return CSM_TRUE;
}

CSM_BOOL CsmDoSysexit(CSM_MACHINE *M, CSM_BOOL Is64) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);

  if (!(Cpu->ModeFlags & CSM_MODE_PE) || Cpu->Cpl != 0) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
    return CSM_FALSE;
  }

  CSM_U16 BaseCs = (CSM_U16)(Cpu->MsrSysenterCs & 0xFFFCu);
  if (BaseCs == 0) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
    return CSM_FALSE;
  }

  if (Is64) {
    if (!(Cpu->ModeFlags & CSM_MODE_LMA)) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }
    if (!CsmIsCanonical(Cpu->Regs[X86_RDX]) || !CsmIsCanonical(Cpu->Regs[X86_RCX])) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      return CSM_FALSE;
    }
    Cpu->Seg[X86_SEG_CS].Selector = (CSM_U16)((BaseCs + 32u) | 3u);
    Cpu->Seg[X86_SEG_CS].Base     = 0;
    Cpu->Seg[X86_SEG_CS].Limit    = 0xFFFFFFFFu;
    Cpu->Seg[X86_SEG_CS].Attr     = 0xA0FBu;

    Cpu->Seg[X86_SEG_SS].Selector = (CSM_U16)((BaseCs + 40u) | 3u);
    Cpu->Seg[X86_SEG_SS].Base     = 0;
    Cpu->Seg[X86_SEG_SS].Limit    = 0xFFFFFFFFu;
    Cpu->Seg[X86_SEG_SS].Attr     = 0xC0F3u;

    Cpu->Rip           = Cpu->Regs[X86_RDX];
    Cpu->Regs[X86_RSP] = Cpu->Regs[X86_RCX];
  } else {
    Cpu->Seg[X86_SEG_CS].Selector = (CSM_U16)((BaseCs + 16u) | 3u);
    Cpu->Seg[X86_SEG_CS].Base     = 0;
    Cpu->Seg[X86_SEG_CS].Limit    = 0xFFFFFFFFu;
    Cpu->Seg[X86_SEG_CS].Attr     = 0xC0FBu;

    Cpu->Seg[X86_SEG_SS].Selector = (CSM_U16)((BaseCs + 24u) | 3u);
    Cpu->Seg[X86_SEG_SS].Base     = 0;
    Cpu->Seg[X86_SEG_SS].Limit    = 0xFFFFFFFFu;
    Cpu->Seg[X86_SEG_SS].Attr     = 0xC0F3u;

    Cpu->Rip           = Cpu->Regs[X86_RDX] & 0xFFFFFFFFULL;
    Cpu->Regs[X86_RSP] = Cpu->Regs[X86_RCX] & 0xFFFFFFFFULL;
  }

  Cpu->Cpl = 3u;
  CsmCpuUpdateMode(Cpu);
  return CSM_TRUE;
}

// ---------------------------------------------------------------------------
// TSC, MSRs, and CPUID
// ---------------------------------------------------------------------------

static CSM_U64 CsmReadRawTsc(CSM_MACHINE *M) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U64 Raw;
  if (M->Host.GetTicksNs) {
    // Scale nanoseconds monotonically to 2.4 GHz (12 / 5 ticks per ns) without overflow
    CSM_U64 Ns = M->Host.GetTicksNs(M->Host.Ctx);
    Raw = (Ns / 5ULL) * 12ULL + ((Ns % 5ULL) * 12ULL) / 5ULL;
  } else {
    Raw = Cpu->InsnCount * 4ULL;
  }
  // Apple Silicon CNTVCT_EL0 ticks at 24 MHz (~41.7 ns); guarantee strict
  // monotonicity so tight RDTSC pairs (e.g. ntoskrnl KiDetectHypervisor)
  // never observe a zero delta and divide by zero (#DE).
  if (Raw <= Cpu->LastRawTsc) {
    Raw = Cpu->LastRawTsc + 24ULL;
  }
  Cpu->LastRawTsc = Raw;
  return Raw;
}

CSM_U64 CsmReadTsc(CSM_MACHINE *M) {
  return CsmReadRawTsc(M) + CsmCurCpu(M)->TscOffset;
}

CSM_U64 CsmReadMsr(CSM_MACHINE *M, CSM_U32 Msr, CSM_BOOL *Ok) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if (Ok) {
    *Ok = CSM_TRUE;
  }

  // Variable MTRR physical base/mask pairs (0x200 .. 0x20F)
  if (Msr >= 0x200u && Msr <= 0x20Fu) {
    CSM_U32 Idx = (Msr - 0x200u) >> 1;
    return (Msr & 1u) ? Cpu->MsrMtrrPhysMask[Idx] : Cpu->MsrMtrrPhysBase[Idx];
  }
  // Fixed 4K MTRRs (0x268 .. 0x26F)
  if (Msr >= 0x268u && Msr <= 0x26Fu) {
    return Cpu->MsrMtrrFix[3u + (Msr - 0x268u)];
  }

  switch (Msr) {
    case 0x00000010u: return CsmReadTsc(M);
    case 0x0000001Bu: return Cpu->MsrApicBase;
    case 0x0000003Au: return 0x0000000000000001ULL;  // IA32_FEATURE_CONTROL (locked, VMX off)
    case 0x0000008Bu: return 0x0000000100000000ULL;  // IA32_BIOS_SIGN_ID (ucode rev 1)
    case 0x000000FEu: return 0x0000000000000508ULL;  // IA32_MTRRCAP (VCNT=8, FIX=1, WC=1)
    case 0x00000174u: return Cpu->MsrSysenterCs;
    case 0x00000175u: return Cpu->MsrSysenterEsp;
    case 0x00000176u: return Cpu->MsrSysenterEip;
    case 0x00000179u: return 0ULL;                   // IA32_MCG_CAP (0 banks)
    case 0x0000017Au: return 0ULL;                   // IA32_MCG_STATUS
    case 0x0000017Bu: return 0ULL;                   // IA32_MCG_CTL
    case 0x000001A0u: return Cpu->MsrMiscEnable;
    case 0x00000250u: return Cpu->MsrMtrrFix[0];     // MTRR_FIX64K_00000
    case 0x00000258u: return Cpu->MsrMtrrFix[1];     // MTRR_FIX16K_80000
    case 0x00000259u: return Cpu->MsrMtrrFix[2];     // MTRR_FIX16K_A0000
    case 0x00000277u: return Cpu->MsrPat;
    case 0x000002FFu: return Cpu->MsrMtrrDefType;
    case 0xC0000080u: return Cpu->Efer;
    case 0xC0000081u: return Cpu->MsrStar;
    case 0xC0000082u: return Cpu->MsrLstar;
    case 0xC0000083u: return Cpu->MsrCstar;
    case 0xC0000084u: return Cpu->MsrSfmask;
    case 0xC0000100u: return Cpu->Seg[X86_SEG_FS].Base;
    case 0xC0000101u: return Cpu->Seg[X86_SEG_GS].Base;
    case 0xC0000102u: return Cpu->MsrKernelGsBase;
    case 0xC0000103u: return Cpu->MsrTscAux;
    default:
      // Return 0 cleanly on unknown model-specific MSR probes
      return 0ULL;
  }
}

CSM_BOOL CsmWriteMsr(CSM_MACHINE *M, CSM_U32 Msr, CSM_U64 Val) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);

  if (Msr >= 0x200u && Msr <= 0x20Fu) {
    CSM_U32 Idx = (Msr - 0x200u) >> 1;
    if (Msr & 1u) {
      Cpu->MsrMtrrPhysMask[Idx] = Val;
    } else {
      Cpu->MsrMtrrPhysBase[Idx] = Val;
    }
    return CSM_TRUE;
  }
  if (Msr >= 0x268u && Msr <= 0x26Fu) {
    Cpu->MsrMtrrFix[3u + (Msr - 0x268u)] = Val;
    return CSM_TRUE;
  }

  switch (Msr) {
    case 0x00000010u:
      Cpu->TscOffset = Val - CsmReadRawTsc(M);
      return CSM_TRUE;
    case 0x0000001Bu:
      Cpu->MsrApicBase = Val & 0x000000FFFFFFF900ULL;
      return CSM_TRUE;
    case 0x0000003Au:
    case 0x0000008Bu:
    case 0x000000FEu:
    case 0x00000179u:
    case 0x0000017Au:
    case 0x0000017Bu:
      return CSM_TRUE;
    case 0x00000174u:
      Cpu->MsrSysenterCs = Val & 0xFFFFULL;
      return CSM_TRUE;
    case 0x00000175u:
      Cpu->MsrSysenterEsp = Val;
      return CSM_TRUE;
    case 0x00000176u:
      Cpu->MsrSysenterEip = Val;
      return CSM_TRUE;
    case 0x000001A0u:
      Cpu->MsrMiscEnable = Val;
      return CSM_TRUE;
    case 0x00000250u:
      Cpu->MsrMtrrFix[0] = Val;
      return CSM_TRUE;
    case 0x00000258u:
      Cpu->MsrMtrrFix[1] = Val;
      return CSM_TRUE;
    case 0x00000259u:
      Cpu->MsrMtrrFix[2] = Val;
      return CSM_TRUE;
    case 0x00000277u:
      Cpu->MsrPat = Val;
      return CSM_TRUE;
    case 0x000002FFu:
      Cpu->MsrMtrrDefType = Val;
      return CSM_TRUE;
    case 0xC0000080u: {
      // IA32_EFER: cannot toggle LME while CR0.PG is active
      if ((Cpu->Cr0 & X86_CR0_PG) && (((Val ^ Cpu->Efer) & X86_EFER_LME) != 0)) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        return CSM_FALSE;
      }
      CSM_U64 OldEfer  = Cpu->Efer;
      CSM_U64 Writable = X86_EFER_SCE | X86_EFER_LME | X86_EFER_NXE;
      Cpu->Efer = (Cpu->Efer & X86_EFER_LMA) | (Val & Writable);
      CsmCpuUpdateMode(Cpu);
      if (((OldEfer ^ Cpu->Efer) & (X86_EFER_NXE | X86_EFER_LME)) != 0) {
        CsmTlbFlushAll(Cpu);
      }
      return CSM_TRUE;
    }
    case 0xC0000081u:
      Cpu->MsrStar = Val;
      return CSM_TRUE;
    case 0xC0000082u:
      if (!CsmIsCanonical(Val)) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        return CSM_FALSE;
      }
      Cpu->MsrLstar = Val;
      return CSM_TRUE;
    case 0xC0000083u:
      if (!CsmIsCanonical(Val)) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        return CSM_FALSE;
      }
      Cpu->MsrCstar = Val;
      return CSM_TRUE;
    case 0xC0000084u:
      Cpu->MsrSfmask = Val & 0xFFFFFFFFULL;
      return CSM_TRUE;
    case 0xC0000100u:
      if (!CsmIsCanonical(Val)) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        return CSM_FALSE;
      }
      Cpu->Seg[X86_SEG_FS].Base = Val;
      return CSM_TRUE;
    case 0xC0000101u:
      if (!CsmIsCanonical(Val)) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        return CSM_FALSE;
      }
      Cpu->Seg[X86_SEG_GS].Base = Val;
      return CSM_TRUE;
    case 0xC0000102u:
      if (!CsmIsCanonical(Val)) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        return CSM_FALSE;
      }
      Cpu->MsrKernelGsBase = Val;
      return CSM_TRUE;
    case 0xC0000103u:
      Cpu->MsrTscAux = Val & 0xFFFFFFFFULL;
      return CSM_TRUE;
    default:
      // Ignore unknown MSR writes cleanly
      return CSM_TRUE;
  }
}

void CsmCpuid(CSM_MACHINE *M, CSM_U32 Leaf, CSM_U32 SubLeaf,
              CSM_U32 *Eax, CSM_U32 *Ebx, CSM_U32 *Ecx, CSM_U32 *Edx) {
  static const char Brand[48] = "Aurora Silicon CSM x86_64 TSO CPU";
  CSM_U32 A = 0, B = 0, C = 0, D = 0;

  switch (Leaf) {
    case 0x00000000u:
      A = 0x0000000Bu;      // Max standard leaf
      B = 0x756E6547u;      // "Genu"
      D = 0x49656E69u;      // "ineI"
      C = 0x6C65746Eu;      // "ntel"
      break;

    case 0x00000001u: {
      CSM_U32 N = (M->NumVcpus >= 1u && M->NumVcpus <= CSM_MAX_VCPUS) ? M->NumVcpus : 1u;
      CSM_LAPIC_STATE *Lapic = CsmCurLapic(M);
      A = CSM_CPUID_SIGNATURE;
      // Initial APIC ID | Max N logical processors | CLFLUSH=64B (8*8) | Brand=0
      B = (Lapic->Id & 0xFF000000u) | ((N & 0xFFu) << 16) | (8u << 8);
      // ECX: SSE3(0), SSSE3(9), CX16(13), SSE4.1(19), SSE4.2(20), POPCNT(23) -- x86-64-v2 (Win11 24H2!)
      C = (1u << 0) | (1u << 9) | (1u << 13) | (1u << 19) | (1u << 20) | (1u << 23);
      // EDX: FPU(0)..SSE2(26), plus HTT(28) when NumVcpus > 1 so OS reads EBX[23:16]!
      D = (1u << 0)  | (1u << 1)  | (1u << 2)  | (1u << 3)  |
          (1u << 4)  | (1u << 5)  | (1u << 6)  | (1u << 7)  |
          (1u << 8)  | (1u << 9)  | (1u << 11) | (1u << 12) |
          (1u << 13) | (1u << 14) | (1u << 15) | (1u << 16) |
          (1u << 17) | (1u << 19) | (1u << 23) | (1u << 24) |
          (1u << 25) | (1u << 26) | ((N > 1u) ? (1u << 28) : 0u);
      break;
    }

    case 0x00000002u:
      A = 0x00000001u;
      break;

    case 0x00000004u: {
      // Deterministic cache parameters (EAX[31:26] = NumVcpus - 1 cores per package)
      CSM_U32 N = (M->NumVcpus >= 1u && M->NumVcpus <= CSM_MAX_VCPUS) ? M->NumVcpus : 1u;
      CSM_U32 CoreBits = ((N - 1u) & 0x3Fu) << 26;
      if (SubLeaf == 0u) {
        // L1 Data: 32 KiB, 8-way, 64B line, 64 sets
        A = CoreBits | 0x00000121u;
        B = (7u << 22) | 63u;
        C = 63u;
      } else if (SubLeaf == 1u) {
        // L1 Instruction: 32 KiB, 8-way, 64B line, 64 sets
        A = CoreBits | 0x00000122u;
        B = (7u << 22) | 63u;
        C = 63u;
      } else if (SubLeaf == 2u) {
        // L2 Unified: 256 KiB, 8-way, 64B line, 512 sets
        A = CoreBits | 0x00000143u;
        B = (7u << 22) | 63u;
        C = 511u;
      } else if (SubLeaf == 3u) {
        // L3 Unified: 4 MiB, 16-way, 64B line, 4096 sets (shared across all cores)
        A = CoreBits | (((N - 1u) & 0xFFFu) << 14) | 0x00000163u;
        B = (15u << 22) | 63u;
        C = 4095u;
        D = 0x00000002u;
      }
      break;
    }

    case 0x00000006u:
      A = 0x00000004u;  // ARAT (Always-Running APIC Timer)
      break;

    case 0x0000000Bu: {
      // Extended Topology Enumeration
      CSM_U32 N = (M->NumVcpus >= 1u && M->NumVcpus <= CSM_MAX_VCPUS) ? M->NumVcpus : 1u;
      CSM_U32 ApicId = (CsmCurLapic(M)->Id >> 24) & 0xFFu;
      if (SubLeaf == 0u) {
        A = 0u;
        B = 1u;
        C = (1u << 8) | 0u;
        D = ApicId;
      } else if (SubLeaf == 1u) {
        A = (N > 2u) ? 2u : (N > 1u) ? 1u : 0u;
        B = N;
        C = (2u << 8) | 1u;
        D = ApicId;
      } else {
        C = SubLeaf & 0xFFu;
        D = ApicId;
      }
      break;
    }

    case 0x80000000u:
      A = 0x80000008u;  // Max extended leaf
      break;

    case 0x80000001u:
      // ECX: LAHF_LM(0), PREFETCHW(8) — required by Windows 8.1/10 x64!
      C = (1u << 0) | (1u << 8);
      // EDX: SYSCALL(11), NX(20), PDPE1GB(26), RDTSCP(27), LM(29)
      D = (1u << 11) | (1u << 20) | (1u << 26) | (1u << 27) | (1u << 29);
      break;

    case 0x80000002u:
    case 0x80000003u:
    case 0x80000004u: {
      CSM_U32 Off = (Leaf - 0x80000002u) * 16u;
      A = CsmReadLe32(Brand + Off + 0u);
      B = CsmReadLe32(Brand + Off + 4u);
      C = CsmReadLe32(Brand + Off + 8u);
      D = CsmReadLe32(Brand + Off + 12u);
      break;
    }

    case 0x80000006u:
      C = 0x01006040u;  // L2: 256 KiB, 8-way, 64B line
      break;

    case 0x80000007u:
      D = (1u << 8);    // Invariant TSC
      break;

    case 0x80000008u:
      // Physical address bits = 40, Linear address bits = 48
      A = (48u << 8) | 40u;
      break;

    default:
      break;
  }

  *Eax = A;
  *Ebx = B;
  *Ecx = C;
  *Edx = D;
}
