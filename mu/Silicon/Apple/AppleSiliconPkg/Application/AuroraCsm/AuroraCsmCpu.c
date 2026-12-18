/** @file
  Aurora CSM - Module B (Part 1): Complete 16-bit Real Mode, 32-bit Protected
  Mode, and 64-bit Long Mode (x86_64) Instruction Decoder & Executor.

  100% freestanding C (no libc calls outside AURORA_CSM_HOST types) for dual
  compilation under AArch64 Project Mu UEFI and host builds.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AuroraCsmMachine.h"

#define CSM_SEG_NONE ((X86_SEG_ID)0xFFu)
#define CSM_MAX_INSN_LEN 15u
#define CSM_REP_MAX_CHUNK 65536u

// ---------------------------------------------------------------------------
// Precomputed Parity Table (1 = even number of set bits in low byte)
// ---------------------------------------------------------------------------
static const CSM_U8 mParityTable[256] = {
  1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1, 0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,
  0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0, 1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,
  0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0, 1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,
  1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1, 0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,
  0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0, 1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,
  1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1, 0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,
  1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1, 0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,
  0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0, 1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1
};

// ---------------------------------------------------------------------------
// Width Masks, Sign Extension & Register Accessors
// ---------------------------------------------------------------------------

static inline CSM_U64 SizeMask(CSM_U32 Size) {
  switch (Size) {
    case 1: return 0xFFULL;
    case 2: return 0xFFFFULL;
    case 4: return 0xFFFFFFFFULL;
    default: return 0xFFFFFFFFFFFFFFFFULL;
  }
}

static inline CSM_U64 SignBitForSize(CSM_U32 Size) {
  switch (Size) {
    case 1: return 0x80ULL;
    case 2: return 0x8000ULL;
    case 4: return 0x80000000ULL;
    default: return 0x8000000000000000ULL;
  }
}

static inline CSM_S64 SignExtend(CSM_U64 Val, CSM_U32 Size) {
  switch (Size) {
    case 1: return (CSM_S64)(CSM_S8)(CSM_U8)Val;
    case 2: return (CSM_S64)(CSM_S16)(CSM_U16)Val;
    case 4: return (CSM_S64)(CSM_S32)(CSM_U32)Val;
    default: return (CSM_S64)Val;
  }
}

static inline CSM_U64 GetReg8(const CSM_CPU_STATE *Cpu, CSM_U8 Idx, CSM_BOOL HasRex) {
  if (!HasRex && Idx >= 4u && Idx <= 7u) {
    return (Cpu->Regs[Idx - 4u] >> 8) & 0xFFULL;
  }
  return Cpu->Regs[Idx & 15u] & 0xFFULL;
}

static inline void SetReg8(CSM_CPU_STATE *Cpu, CSM_U8 Idx, CSM_BOOL HasRex, CSM_U64 Val) {
  if (!HasRex && Idx >= 4u && Idx <= 7u) {
    CSM_U8 R = Idx - 4u;
    Cpu->Regs[R] = (Cpu->Regs[R] & ~0xFF00ULL) | ((Val & 0xFFULL) << 8);
  } else {
    CSM_U8 R = Idx & 15u;
    Cpu->Regs[R] = (Cpu->Regs[R] & ~0xFFULL) | (Val & 0xFFULL);
  }
}

static inline CSM_U64 GetGpr(const CSM_CPU_STATE *Cpu, CSM_U8 Idx, CSM_U32 Size, CSM_BOOL HasRex) {
  switch (Size) {
    case 1: return GetReg8(Cpu, Idx, HasRex);
    case 2: return Cpu->Regs[Idx & 15u] & 0xFFFFULL;
    case 4: return Cpu->Regs[Idx & 15u] & 0xFFFFFFFFULL;
    default: return Cpu->Regs[Idx & 15u];
  }
}

static inline void SetGpr(CSM_CPU_STATE *Cpu, CSM_U8 Idx, CSM_U32 Size, CSM_BOOL HasRex, CSM_U64 Val) {
  switch (Size) {
    case 1:
      SetReg8(Cpu, Idx, HasRex, Val);
      break;
    case 2:
      Cpu->Regs[Idx & 15u] = (Cpu->Regs[Idx & 15u] & ~0xFFFFULL) | (Val & 0xFFFFULL);
      break;
    case 4:
      // 32-bit GPR writes ALWAYS zero-extend to 64 bits in x86_64!
      Cpu->Regs[Idx & 15u] = (CSM_U64)(CSM_U32)Val;
      break;
    default:
      Cpu->Regs[Idx & 15u] = Val;
      break;
  }
}

static inline CSM_U64 GetStackPtr(const CSM_CPU_STATE *Cpu, CSM_U32 StackAddrSize) {
  if (StackAddrSize == 8u) return Cpu->Regs[X86_RSP];
  if (StackAddrSize == 4u) return Cpu->Regs[X86_RSP] & 0xFFFFFFFFULL;
  return Cpu->Regs[X86_RSP] & 0xFFFFULL;
}

static inline void SetStackPtr(CSM_CPU_STATE *Cpu, CSM_U32 StackAddrSize, CSM_U64 Val) {
  if (StackAddrSize == 8u) {
    Cpu->Regs[X86_RSP] = Val;
  } else if (StackAddrSize == 4u) {
    Cpu->Regs[X86_RSP] = (CSM_U64)(CSM_U32)Val;
  } else {
    Cpu->Regs[X86_RSP] = (Cpu->Regs[X86_RSP] & ~0xFFFFULL) | (Val & 0xFFFFULL);
  }
}

// ---------------------------------------------------------------------------
// Portable 128-bit Multiply & Divide Helpers (No libgcc __udivti3/__divti3!)
// ---------------------------------------------------------------------------

static void MulU64x64(CSM_U64 A, CSM_U64 B, CSM_U64 *HiOut, CSM_U64 *LoOut) {
  CSM_U64 Al = A & 0xFFFFFFFFULL;
  CSM_U64 Ah = A >> 32;
  CSM_U64 Bl = B & 0xFFFFFFFFULL;
  CSM_U64 Bh = B >> 32;

  CSM_U64 P0 = Al * Bl;
  CSM_U64 P1 = Al * Bh;
  CSM_U64 P2 = Ah * Bl;
  CSM_U64 P3 = Ah * Bh;

  CSM_U64 Mid = (P0 >> 32) + (P1 & 0xFFFFFFFFULL) + (P2 & 0xFFFFFFFFULL);
  *LoOut = (P0 & 0xFFFFFFFFULL) | (Mid << 32);
  *HiOut = P3 + (P1 >> 32) + (P2 >> 32) + (Mid >> 32);
}

static void MulS64x64(CSM_S64 A, CSM_S64 B, CSM_U64 *HiOut, CSM_U64 *LoOut) {
  CSM_U64 Ua = (CSM_U64)A;
  CSM_U64 Ub = (CSM_U64)B;
  CSM_U64 Hi, Lo;
  MulU64x64(Ua, Ub, &Hi, &Lo);
  if (A < 0) Hi -= Ub;
  if (B < 0) Hi -= Ua;
  *HiOut = Hi;
  *LoOut = Lo;
}

static CSM_BOOL DivU128By64(CSM_U64 Hi, CSM_U64 Lo, CSM_U64 Div, CSM_U64 *QOut, CSM_U64 *ROut) {
  if (Div == 0 || Hi >= Div) {
    return CSM_FALSE;  // #DE (div-by-zero or quotient overflow)
  }
  CSM_U64 Rem = Hi;
  CSM_U64 Quot = 0;
  for (int I = 63; I >= 0; I--) {
    CSM_U64 TopBit = Rem >> 63;
    Rem = (Rem << 1) | ((Lo >> I) & 1ULL);
    if (TopBit || Rem >= Div) {
      Rem -= Div;
      Quot |= (1ULL << I);
    }
  }
  *QOut = Quot;
  *ROut = Rem;
  return CSM_TRUE;
}

static CSM_BOOL DivS128By64(CSM_U64 Hi, CSM_U64 Lo, CSM_S64 Div, CSM_S64 *QOut, CSM_S64 *ROut) {
  if (Div == 0) {
    return CSM_FALSE;
  }
  CSM_BOOL NegNum = (Hi & 0x8000000000000000ULL) != 0;
  CSM_BOOL NegDiv = (Div < 0);

  CSM_U64 Uhi = Hi;
  CSM_U64 Ulo = Lo;
  if (NegNum) {
    Ulo = ~Ulo + 1ULL;
    Uhi = ~Uhi + (Ulo == 0 ? 1ULL : 0ULL);
  }
  CSM_U64 Udiv = NegDiv ? (0ULL - (CSM_U64)Div) : (CSM_U64)Div;

  CSM_U64 Uq, Ur;
  if (!DivU128By64(Uhi, Ulo, Udiv, &Uq, &Ur)) {
    return CSM_FALSE;
  }

  CSM_BOOL NegQ = (NegNum != NegDiv);
  if (NegQ) {
    if (Uq > 0x8000000000000000ULL) return CSM_FALSE;
    *QOut = (CSM_S64)(0ULL - Uq);
  } else {
    if (Uq > 0x7FFFFFFFFFFFFFFFULL) return CSM_FALSE;
    *QOut = (CSM_S64)Uq;
  }
  *ROut = NegNum ? (CSM_S64)(0ULL - Ur) : (CSM_S64)Ur;
  return CSM_TRUE;
}

// ---------------------------------------------------------------------------
// Exact Flag Evaluation & Condition Codes
// ---------------------------------------------------------------------------

static inline void SetFlagsZSP(CSM_CPU_STATE *Cpu, CSM_U64 Res, CSM_U32 Size) {
  CSM_U64 F = Cpu->Rflags & ~(X86_FLAG_ZF | X86_FLAG_SF | X86_FLAG_PF);
  if (Res == 0) F |= X86_FLAG_ZF;
  if (Res & SignBitForSize(Size)) F |= X86_FLAG_SF;
  if (mParityTable[Res & 0xFFu]) F |= X86_FLAG_PF;
  Cpu->Rflags = F;
}

static inline CSM_U64 DoAlu(CSM_CPU_STATE *Cpu, CSM_U8 AluOp, CSM_U64 A, CSM_U64 B, CSM_U32 Size) {
  CSM_U64 Mask = SizeMask(Size);
  CSM_U64 Sign = SignBitForSize(Size);
  A &= Mask;
  B &= Mask;
  CSM_U64 Res = 0;
  CSM_U64 F = Cpu->Rflags & ~(X86_FLAG_CF | X86_FLAG_PF | X86_FLAG_AF |
                              X86_FLAG_ZF | X86_FLAG_SF | X86_FLAG_OF);

  switch (AluOp & 7u) {
    case 0: {  // ADD
      Res = (A + B) & Mask;
      if (Res < A) F |= X86_FLAG_CF;
      if (((~(A ^ B)) & (A ^ Res)) & Sign) F |= X86_FLAG_OF;
      if ((A ^ B ^ Res) & 0x10ULL) F |= X86_FLAG_AF;
      break;
    }
    case 1: {  // OR
      Res = A | B;
      break;
    }
    case 2: {  // ADC
      CSM_U64 Cin = (Cpu->Rflags & X86_FLAG_CF) ? 1ULL : 0ULL;
      Res = (A + B + Cin) & Mask;
      if (Cin ? (Res <= A) : (Res < A)) F |= X86_FLAG_CF;
      if (((~(A ^ B)) & (A ^ Res)) & Sign) F |= X86_FLAG_OF;
      if ((A ^ B ^ Res) & 0x10ULL) F |= X86_FLAG_AF;
      break;
    }
    case 3: {  // SBB
      CSM_U64 Bin = (Cpu->Rflags & X86_FLAG_CF) ? 1ULL : 0ULL;
      Res = (A - B - Bin) & Mask;
      if (Bin ? (A <= B) : (A < B)) F |= X86_FLAG_CF;
      if (((A ^ B) & (A ^ Res)) & Sign) F |= X86_FLAG_OF;
      if ((A ^ B ^ Res) & 0x10ULL) F |= X86_FLAG_AF;
      break;
    }
    case 4: {  // AND
      Res = A & B;
      break;
    }
    case 5:    // SUB
    case 7: {  // CMP
      Res = (A - B) & Mask;
      if (A < B) F |= X86_FLAG_CF;
      if (((A ^ B) & (A ^ Res)) & Sign) F |= X86_FLAG_OF;
      if ((A ^ B ^ Res) & 0x10ULL) F |= X86_FLAG_AF;
      break;
    }
    case 6: {  // XOR
      Res = A ^ B;
      break;
    }
  }

  if (Res == 0) F |= X86_FLAG_ZF;
  if (Res & Sign) F |= X86_FLAG_SF;
  if (mParityTable[Res & 0xFFu]) F |= X86_FLAG_PF;
  Cpu->Rflags = F;
  return Res;
}

static inline CSM_U64 DoIncDec(CSM_CPU_STATE *Cpu, CSM_BOOL IsDec, CSM_U64 A, CSM_U32 Size) {
  CSM_U64 SavedCf = Cpu->Rflags & X86_FLAG_CF;
  CSM_U64 Res = DoAlu(Cpu, IsDec ? 5u : 0u, A, 1ULL, Size);
  Cpu->Rflags = (Cpu->Rflags & ~X86_FLAG_CF) | SavedCf;
  return Res;
}

static inline CSM_BOOL EvalCond(const CSM_CPU_STATE *Cpu, CSM_U8 Cc) {
  CSM_U64 F = Cpu->Rflags;
  CSM_BOOL Cf = (F & X86_FLAG_CF) != 0;
  CSM_BOOL Zf = (F & X86_FLAG_ZF) != 0;
  CSM_BOOL Sf = (F & X86_FLAG_SF) != 0;
  CSM_BOOL Of = (F & X86_FLAG_OF) != 0;
  CSM_BOOL Pf = (F & X86_FLAG_PF) != 0;
  CSM_BOOL Res;
  switch (Cc & 0xEu) {
    case 0x0: Res = Of; break;
    case 0x2: Res = Cf; break;
    case 0x4: Res = Zf; break;
    case 0x6: Res = Cf || Zf; break;
    case 0x8: Res = Sf; break;
    case 0xA: Res = Pf; break;
    case 0xC: Res = (Sf != Of); break;
    default:  Res = Zf || (Sf != Of); break;
  }
  return (Cc & 1u) ? !Res : Res;
}

static CSM_U64 DoShiftRotate(CSM_CPU_STATE *Cpu, CSM_U8 Op, CSM_U64 Val, CSM_U32 RawCnt, CSM_U32 Size) {
  CSM_U32 Bits = Size * 8u;
  CSM_U64 Mask = SizeMask(Size);
  CSM_U64 Sign = SignBitForSize(Size);
  Val &= Mask;

  CSM_U32 Cnt = RawCnt & ((Size == 8u) ? 0x3Fu : 0x1Fu);
  if (Cnt == 0) {
    return Val;  // Count 0 modifies NO flags!
  }

  CSM_U64 Res = Val;
  switch (Op & 7u) {
    case 0: {  // ROL
      CSM_U32 R = Cnt % Bits;
      Res = (R == 0) ? Val : (((Val << R) | (Val >> (Bits - R))) & Mask);
      CSM_U64 Cf = Res & 1ULL;
      Cpu->Rflags = (Cpu->Rflags & ~X86_FLAG_CF) | (Cf ? X86_FLAG_CF : 0ULL);
      if (Cnt == 1u) {
        CSM_U64 Of = ((Res >> (Bits - 1u)) ^ Cf) & 1ULL;
        Cpu->Rflags = (Cpu->Rflags & ~X86_FLAG_OF) | (Of ? X86_FLAG_OF : 0ULL);
      }
      return Res;
    }
    case 1: {  // ROR
      CSM_U32 R = Cnt % Bits;
      Res = (R == 0) ? Val : (((Val >> R) | (Val << (Bits - R))) & Mask);
      CSM_U64 Cf = (Res >> (Bits - 1u)) & 1ULL;
      Cpu->Rflags = (Cpu->Rflags & ~X86_FLAG_CF) | (Cf ? X86_FLAG_CF : 0ULL);
      if (Cnt == 1u) {
        CSM_U64 Of = ((Res >> (Bits - 1u)) ^ (Res >> (Bits - 2u))) & 1ULL;
        Cpu->Rflags = (Cpu->Rflags & ~X86_FLAG_OF) | (Of ? X86_FLAG_OF : 0ULL);
      }
      return Res;
    }
    case 2: {  // RCL
      CSM_U32 R = Cnt % (Bits + 1u);
      CSM_U64 Cf = (Cpu->Rflags & X86_FLAG_CF) ? 1ULL : 0ULL;
      for (CSM_U32 I = 0; I < R; I++) {
        CSM_U64 Msb = (Res >> (Bits - 1u)) & 1ULL;
        Res = ((Res << 1) | Cf) & Mask;
        Cf = Msb;
      }
      Cpu->Rflags = (Cpu->Rflags & ~X86_FLAG_CF) | (Cf ? X86_FLAG_CF : 0ULL);
      if (Cnt == 1u) {
        CSM_U64 Of = ((Res >> (Bits - 1u)) ^ Cf) & 1ULL;
        Cpu->Rflags = (Cpu->Rflags & ~X86_FLAG_OF) | (Of ? X86_FLAG_OF : 0ULL);
      }
      return Res;
    }
    case 3: {  // RCR
      CSM_U32 R = Cnt % (Bits + 1u);
      CSM_U64 OrigCf = (Cpu->Rflags & X86_FLAG_CF) ? 1ULL : 0ULL;
      CSM_U64 Cf = OrigCf;
      for (CSM_U32 I = 0; I < R; I++) {
        CSM_U64 Lsb = Res & 1ULL;
        Res = (Res >> 1) | (Cf << (Bits - 1u));
        Cf = Lsb;
      }
      Cpu->Rflags = (Cpu->Rflags & ~X86_FLAG_CF) | (Cf ? X86_FLAG_CF : 0ULL);
      if (Cnt == 1u) {
        CSM_U64 Of = (((Val >> (Bits - 1u)) & 1ULL) ^ OrigCf);
        Cpu->Rflags = (Cpu->Rflags & ~X86_FLAG_OF) | (Of ? X86_FLAG_OF : 0ULL);
      }
      return Res;
    }
    case 4:    // SHL / SAL
    case 6: {  // SAL alias
      CSM_U64 Cf;
      if (Cnt < Bits) {
        Cf = (Val >> (Bits - Cnt)) & 1ULL;
        Res = (Val << Cnt) & Mask;
      } else {
        Cf = (Cnt == Bits) ? (Val & 1ULL) : 0ULL;
        Res = 0;
      }
      Cpu->Rflags = (Cpu->Rflags & ~(X86_FLAG_CF | X86_FLAG_AF)) | (Cf ? X86_FLAG_CF : 0ULL);
      SetFlagsZSP(Cpu, Res, Size);
      if (Cnt == 1u) {
        CSM_U64 Of = ((Res >> (Bits - 1u)) ^ Cf) & 1ULL;
        Cpu->Rflags = (Cpu->Rflags & ~X86_FLAG_OF) | (Of ? X86_FLAG_OF : 0ULL);
      }
      return Res;
    }
    case 5: {  // SHR
      CSM_U64 Cf;
      if (Cnt < Bits) {
        Cf = (Val >> (Cnt - 1u)) & 1ULL;
        Res = Val >> Cnt;
      } else {
        Cf = (Cnt == Bits) ? ((Val >> (Bits - 1u)) & 1ULL) : 0ULL;
        Res = 0;
      }
      Cpu->Rflags = (Cpu->Rflags & ~(X86_FLAG_CF | X86_FLAG_AF)) | (Cf ? X86_FLAG_CF : 0ULL);
      SetFlagsZSP(Cpu, Res, Size);
      if (Cnt == 1u) {
        CSM_U64 Of = (Val >> (Bits - 1u)) & 1ULL;
        Cpu->Rflags = (Cpu->Rflags & ~X86_FLAG_OF) | (Of ? X86_FLAG_OF : 0ULL);
      }
      return Res;
    }
    default: {  // 7: SAR
      CSM_U64 Cf;
      if (Cnt < Bits) {
        Cf = (Val >> (Cnt - 1u)) & 1ULL;
        CSM_U64 Fill = (Val & Sign) ? (~0ULL << (Bits - Cnt)) : 0ULL;
        Res = ((Val >> Cnt) | Fill) & Mask;
      } else {
        Cf = (Val & Sign) ? 1ULL : 0ULL;
        Res = Cf ? Mask : 0ULL;
      }
      Cpu->Rflags = (Cpu->Rflags & ~(X86_FLAG_CF | X86_FLAG_AF)) | (Cf ? X86_FLAG_CF : 0ULL);
      SetFlagsZSP(Cpu, Res, Size);
      if (Cnt == 1u) {
        Cpu->Rflags &= ~X86_FLAG_OF;
      }
      return Res;
    }
  }
}

// ---------------------------------------------------------------------------
// Instruction Fetch & ModR/M+SIB Decoder
// ---------------------------------------------------------------------------

typedef struct {
  CSM_U8     Mod;
  CSM_U8     RawReg;
  CSM_U8     Reg;      // With REX.R (0..15)
  CSM_U8     Rm;       // With REX.B (0..15)
  CSM_BOOL   IsMem;
  CSM_BOOL   IsRipRel;
  X86_SEG_ID Seg;
  CSM_U64    Addr;     // EA, or sign-extended disp32 if IsRipRel
} CPU_MODRM;

static inline CSM_BOOL Fetch8(CSM_MACHINE *M, CSM_U64 *CurRip, CSM_U8 *Out) {
  if (!CsmFetchBytes(M, *CurRip, 1, Out)) {
    return CSM_FALSE;
  }
  *CurRip += 1;
  return CSM_TRUE;
}

static inline CSM_BOOL Fetch16(CSM_MACHINE *M, CSM_U64 *CurRip, CSM_U16 *Out) {
  CSM_U8 B[2];
  if (!CsmFetchBytes(M, *CurRip, 2, B)) {
    return CSM_FALSE;
  }
  *CurRip += 2;
  *Out = CsmReadLe16(B);
  return CSM_TRUE;
}

static inline CSM_BOOL Fetch32(CSM_MACHINE *M, CSM_U64 *CurRip, CSM_U32 *Out) {
  CSM_U8 B[4];
  if (!CsmFetchBytes(M, *CurRip, 4, B)) {
    return CSM_FALSE;
  }
  *CurRip += 4;
  *Out = CsmReadLe32(B);
  return CSM_TRUE;
}

static inline CSM_BOOL Fetch64(CSM_MACHINE *M, CSM_U64 *CurRip, CSM_U64 *Out) {
  CSM_U8 B[8];
  if (!CsmFetchBytes(M, *CurRip, 8, B)) {
    return CSM_FALSE;
  }
  *CurRip += 8;
  *Out = CsmReadLe64(B);
  return CSM_TRUE;
}

// Fetch immediate according to x86-64 rules (OpSize 8 fetches sign-extended imm32!)
static CSM_BOOL FetchImm(CSM_MACHINE *M, CSM_U64 *CurRip, CSM_U32 OpSize, CSM_U64 *Out) {
  if (OpSize == 1u) {
    CSM_U8 V;
    if (!Fetch8(M, CurRip, &V)) return CSM_FALSE;
    *Out = V;
    return CSM_TRUE;
  }
  if (OpSize == 2u) {
    CSM_U16 V;
    if (!Fetch16(M, CurRip, &V)) return CSM_FALSE;
    *Out = V;
    return CSM_TRUE;
  }
  CSM_U32 V;
  if (!Fetch32(M, CurRip, &V)) return CSM_FALSE;
  *Out = (OpSize == 8u) ? (CSM_U64)(CSM_S64)(CSM_S32)V : (CSM_U64)V;
  return CSM_TRUE;
}

static CSM_BOOL DecodeModRm(CSM_MACHINE *M, CSM_U64 *CurRip, CSM_U32 AddrSize,
                            CSM_U8 Rex, X86_SEG_ID SegOvr, CPU_MODRM *Out) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_BOOL Is64 = (Cpu->ModeFlags & CSM_MODE_CS64) != 0;
  CSM_U8 ModRm;
  if (!Fetch8(M, CurRip, &ModRm)) {
    return CSM_FALSE;
  }

  CSM_U8 Mod = (ModRm >> 6) & 3u;
  CSM_U8 RawReg = (ModRm >> 3) & 7u;
  CSM_U8 RawRm = ModRm & 7u;

  Out->Mod = Mod;
  Out->RawReg = RawReg;
  Out->Reg = RawReg | ((Rex & 4u) ? 8u : 0u);
  Out->Rm = RawRm | ((Rex & 1u) ? 8u : 0u);
  Out->IsMem = (Mod != 3u);
  Out->IsRipRel = CSM_FALSE;
  Out->Seg = X86_SEG_DS;
  Out->Addr = 0;

  if (Mod == 3u) {
    return CSM_TRUE;
  }

  X86_SEG_ID DefSeg = X86_SEG_DS;
  CSM_U64 Ea = 0;

  if (AddrSize == 2u) {
    if (Mod == 0u && RawRm == 6u) {
      CSM_U16 D16;
      if (!Fetch16(M, CurRip, &D16)) return CSM_FALSE;
      Ea = D16;
    } else {
      CSM_U16 Base = 0;
      switch (RawRm) {
        case 0: Base = (CSM_U16)(Cpu->Regs[X86_RBX] + Cpu->Regs[X86_RSI]); break;
        case 1: Base = (CSM_U16)(Cpu->Regs[X86_RBX] + Cpu->Regs[X86_RDI]); break;
        case 2: Base = (CSM_U16)(Cpu->Regs[X86_RBP] + Cpu->Regs[X86_RSI]); DefSeg = X86_SEG_SS; break;
        case 3: Base = (CSM_U16)(Cpu->Regs[X86_RBP] + Cpu->Regs[X86_RDI]); DefSeg = X86_SEG_SS; break;
        case 4: Base = (CSM_U16)Cpu->Regs[X86_RSI]; break;
        case 5: Base = (CSM_U16)Cpu->Regs[X86_RDI]; break;
        case 6: Base = (CSM_U16)Cpu->Regs[X86_RBP]; DefSeg = X86_SEG_SS; break;
        default: Base = (CSM_U16)Cpu->Regs[X86_RBX]; break;
      }
      CSM_U16 Disp = 0;
      if (Mod == 1u) {
        CSM_U8 D8;
        if (!Fetch8(M, CurRip, &D8)) return CSM_FALSE;
        Disp = (CSM_U16)(CSM_S16)(CSM_S8)D8;
      } else if (Mod == 2u) {
        if (!Fetch16(M, CurRip, &Disp)) return CSM_FALSE;
      }
      Ea = (CSM_U16)(Base + Disp);
    }
  } else {
    if (RawRm == 4u) {
      CSM_U8 Sib;
      if (!Fetch8(M, CurRip, &Sib)) return CSM_FALSE;
      CSM_U8 Scale = (Sib >> 6) & 3u;
      CSM_U8 RawIdx = (Sib >> 3) & 7u;
      CSM_U8 RawBase = Sib & 7u;
      CSM_U8 Idx = RawIdx | ((Rex & 2u) ? 8u : 0u);
      CSM_U8 BaseReg = RawBase | ((Rex & 1u) ? 8u : 0u);

      CSM_U64 BaseVal = 0;
      CSM_S64 Disp = 0;
      if (Mod == 0u && RawBase == 5u) {
        CSM_U32 D32;
        if (!Fetch32(M, CurRip, &D32)) return CSM_FALSE;
        Disp = (CSM_S64)(CSM_S32)D32;
      } else {
        BaseVal = (AddrSize == 4u) ? (CSM_U64)(CSM_U32)Cpu->Regs[BaseReg] : Cpu->Regs[BaseReg];
        if (BaseReg == X86_RSP || (Mod != 0u && BaseReg == X86_RBP)) {
          DefSeg = X86_SEG_SS;
        }
        if (Mod == 1u) {
          CSM_U8 D8;
          if (!Fetch8(M, CurRip, &D8)) return CSM_FALSE;
          Disp = (CSM_S64)(CSM_S8)D8;
        } else if (Mod == 2u) {
          CSM_U32 D32;
          if (!Fetch32(M, CurRip, &D32)) return CSM_FALSE;
          Disp = (CSM_S64)(CSM_S32)D32;
        }
      }

      CSM_U64 IdxVal = 0;
      if (Idx != 4u) {
        IdxVal = ((AddrSize == 4u) ? (CSM_U64)(CSM_U32)Cpu->Regs[Idx] : Cpu->Regs[Idx]) << Scale;
      }
      Ea = BaseVal + IdxVal + (CSM_U64)Disp;
    } else if (Mod == 0u && RawRm == 5u) {
      CSM_U32 D32;
      if (!Fetch32(M, CurRip, &D32)) return CSM_FALSE;
      if (Is64) {
        Out->IsRipRel = CSM_TRUE;
        Ea = (CSM_U64)(CSM_S64)(CSM_S32)D32;
      } else {
        Ea = (CSM_U64)D32;
      }
    } else {
      CSM_U8 BaseReg = Out->Rm;
      CSM_U64 BaseVal = (AddrSize == 4u) ? (CSM_U64)(CSM_U32)Cpu->Regs[BaseReg] : Cpu->Regs[BaseReg];
      if (Mod != 0u && BaseReg == X86_RBP) {
        DefSeg = X86_SEG_SS;
      }
      CSM_S64 Disp = 0;
      if (Mod == 1u) {
        CSM_U8 D8;
        if (!Fetch8(M, CurRip, &D8)) return CSM_FALSE;
        Disp = (CSM_S64)(CSM_S8)D8;
      } else if (Mod == 2u) {
        CSM_U32 D32;
        if (!Fetch32(M, CurRip, &D32)) return CSM_FALSE;
        Disp = (CSM_S64)(CSM_S32)D32;
      }
      Ea = BaseVal + (CSM_U64)Disp;
    }
    if (!Out->IsRipRel && AddrSize == 4u) {
      Ea &= 0xFFFFFFFFULL;
    }
  }

  Out->Seg = ((CSM_U32)SegOvr <= 5u) ? SegOvr : DefSeg;
  Out->Addr = Ea;
  return CSM_TRUE;
}

static inline CSM_U64 ResolveEa(const CPU_MODRM *Mrm, CSM_U64 NextRip, CSM_U32 AddrSize) {
  if (!Mrm->IsRipRel) {
    return Mrm->Addr;
  }
  CSM_U64 Ea = NextRip + Mrm->Addr;
  if (AddrSize == 4u) {
    Ea &= 0xFFFFFFFFULL;
  }
  return Ea;
}

static CSM_BOOL MemReadVal(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U64 Offset, CSM_U32 Size, CSM_U64 *Out) {
  CSM_U8 B[8];
  CsmZeroMem(B, sizeof(B));
  if (!CsmMemRead(M, Seg, Offset, Size, B)) {
    return CSM_FALSE;
  }
  *Out = CsmReadLe64(B) & SizeMask(Size);
  return CSM_TRUE;
}

static CSM_BOOL MemWriteVal(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U64 Offset, CSM_U32 Size, CSM_U64 Val) {
  CSM_U8 B[8];
  CsmWriteLe64(B, Val);
  return CsmMemWrite(M, Seg, Offset, Size, B);
}

static CSM_BOOL ReadRm(CSM_MACHINE *M, const CPU_MODRM *Mrm, CSM_U64 NextRip,
                       CSM_U32 AddrSize, CSM_U32 Size, CSM_BOOL HasRex, CSM_U64 *Out) {
  if (!Mrm->IsMem) {
    *Out = GetGpr(CsmCurCpu(M), Mrm->Rm, Size, HasRex);
    return CSM_TRUE;
  }
  return MemReadVal(M, Mrm->Seg, ResolveEa(Mrm, NextRip, AddrSize), Size, Out);
}

static CSM_BOOL WriteRm(CSM_MACHINE *M, const CPU_MODRM *Mrm, CSM_U64 NextRip,
                        CSM_U32 AddrSize, CSM_U32 Size, CSM_BOOL HasRex, CSM_U64 Val) {
  if (!Mrm->IsMem) {
    SetGpr(CsmCurCpu(M), Mrm->Rm, Size, HasRex, Val);
    return CSM_TRUE;
  }
  return MemWriteVal(M, Mrm->Seg, ResolveEa(Mrm, NextRip, AddrSize), Size, Val);
}

// ---------------------------------------------------------------------------
// Hardware-Atomic RAM RMW Helpers (Coherent with JIT LDAXR/STLXR across SMP!)
// ---------------------------------------------------------------------------
static CSM_BOOL AtomicResolveRam(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U64 Offset, CSM_U32 Size,
                                 CSM_U8 **HostOut, CSM_U64 *PhysOut, CSM_BOOL *FaultedOut) {
  *HostOut    = NULL;
  *PhysOut    = 0ULL;
  *FaultedOut = CSM_FALSE;
  if (!M || M->NumVcpus <= 1u || !M->Ram || Size == 0u || (Offset & (Size - 1u)) != 0ULL) {
    return CSM_FALSE;
  }
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U64 Lin;
  if (Cpu->ModeFlags & CSM_MODE_CS64) {
    CSM_U64 Base = (Seg == X86_SEG_FS || Seg == X86_SEG_GS) ? Cpu->Seg[Seg].Base : 0ULL;
    Lin = Base + Offset;
    if ((CSM_U64)((CSM_S64)(Lin << 16) >> 16) != Lin) {
      return CSM_FALSE;
    }
  } else if (Cpu->ModeFlags & CSM_MODE_PE) {
    if (Cpu->Seg[Seg].Base != 0ULL || Cpu->Seg[Seg].Limit != 0xFFFFFFFFu) {
      return CSM_FALSE;
    }
    Lin = Offset & 0xFFFFFFFFULL;
  } else {
    Lin = (Cpu->Seg[Seg].Base + Offset) & 0xFFFFFULL;
  }
  if (((Lin & 0xFFFULL) + (CSM_U64)Size) > 4096ULL) {
    return CSM_FALSE;
  }
  CSM_U64 Phys = 0ULL;
  if (!CsmLinearTranslate(M, Lin, CSM_TRUE, CSM_FALSE, Cpu->Cpl == 3u, &Phys)) {
    *FaultedOut = CSM_TRUE;
    return CSM_FALSE;
  }
  if ((Phys < CSM_GPA_VGA_MEM_BASE && Phys + Size <= M->LowRamSize) ||
      (Phys >= CSM_GPA_EXT_RAM_BASE && Phys + Size <= M->LowRamSize)) {
    *HostOut = M->Ram + Phys;
    *PhysOut = Phys;
    return CSM_TRUE;
  }
  if (Phys >= CSM_GPA_HIGH_RAM_BASE &&
      (Phys - CSM_GPA_HIGH_RAM_BASE) + Size <= M->HighRamSize) {
    *HostOut = M->Ram + M->LowRamSize + (Phys - CSM_GPA_HIGH_RAM_BASE);
    *PhysOut = Phys;
    return CSM_TRUE;
  }
  return CSM_FALSE;
}

static inline CSM_U64 AtomicLoadVal(const CSM_U8 *Ptr, CSM_U32 Size) {
  switch (Size) {
    case 1u: return (CSM_U64)__atomic_load_n((const volatile CSM_U8 *)Ptr, __ATOMIC_ACQUIRE);
    case 2u: return (CSM_U64)__atomic_load_n((const volatile CSM_U16 *)Ptr, __ATOMIC_ACQUIRE);
    case 4u: return (CSM_U64)__atomic_load_n((const volatile CSM_U32 *)Ptr, __ATOMIC_ACQUIRE);
    default: return __atomic_load_n((const volatile CSM_U64 *)Ptr, __ATOMIC_ACQUIRE);
  }
}

static inline CSM_BOOL AtomicCasVal(CSM_U8 *Ptr, CSM_U32 Size, CSM_U64 *Expected, CSM_U64 Desired) {
  switch (Size) {
    case 1u: {
      CSM_U8 E = (CSM_U8)*Expected;
      CSM_BOOL Ok = __atomic_compare_exchange_n((volatile CSM_U8 *)Ptr, &E, (CSM_U8)Desired,
                                                CSM_FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
      *Expected = (CSM_U64)E;
      return Ok;
    }
    case 2u: {
      CSM_U16 E = (CSM_U16)*Expected;
      CSM_BOOL Ok = __atomic_compare_exchange_n((volatile CSM_U16 *)Ptr, &E, (CSM_U16)Desired,
                                                CSM_FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
      *Expected = (CSM_U64)E;
      return Ok;
    }
    case 4u: {
      CSM_U32 E = (CSM_U32)*Expected;
      CSM_BOOL Ok = __atomic_compare_exchange_n((volatile CSM_U32 *)Ptr, &E, (CSM_U32)Desired,
                                                CSM_FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
      *Expected = (CSM_U64)E;
      return Ok;
    }
    default: {
      CSM_U64 E = *Expected;
      CSM_BOOL Ok = __atomic_compare_exchange_n((volatile CSM_U64 *)Ptr, &E, Desired,
                                                CSM_FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
      *Expected = E;
      return Ok;
    }
  }
}

// ---------------------------------------------------------------------------
// Descriptor Table Lookup Helper (for LAR / LSL / VERR / VERW)
// ---------------------------------------------------------------------------

static CSM_BOOL ReadSegmentDescriptor(CSM_MACHINE *M, CSM_U16 Selector, CSM_U64 *DescOut) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if ((Selector & 0xFFFCu) == 0) {
    return CSM_FALSE;
  }
  CSM_BOOL IsLdt = (Selector & 4u) != 0;
  CSM_U32 Offset = Selector & 0xFFF8u;
  CSM_U64 TableBase;
  CSM_U32 TableLimit;
  if (IsLdt) {
    if ((Cpu->Ldtr.Selector & 0xFFFCu) == 0) return CSM_FALSE;
    TableBase = Cpu->Ldtr.Base;
    TableLimit = Cpu->Ldtr.Limit;
  } else {
    TableBase = Cpu->GdtrBase;
    TableLimit = Cpu->GdtrLimit;
  }
  if (Offset + 7u > TableLimit) {
    return CSM_FALSE;
  }
  CSM_U64 Lin = TableBase + Offset;
  CSM_U8 Buf[8];
  for (CSM_U32 I = 0; I < 8u; I++) {
    CSM_U64 Phys;
    if (!CsmLinearTranslate(M, Lin + I, CSM_FALSE, CSM_FALSE, CSM_FALSE, &Phys)) {
      return CSM_FALSE;
    }
    Buf[I] = CsmPhysRead8(M, Phys);
  }
  *DescOut = CsmReadLe64(Buf);
  return CSM_TRUE;
}

// ---------------------------------------------------------------------------
// Fast-Path Restartable String Operations (MOVS/STOS/CMPS/LODS/SCAS/INS/OUTS)
// ---------------------------------------------------------------------------

static CSM_BOOL TryFastTlbPage(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U64 Offset,
                               CSM_BOOL IsWrite, CSM_U32 ElemSize,
                               CSM_U8 **HostOut, CSM_U64 *PhysOut, CSM_U32 *MaxElemsOut) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if (!Cpu->A20Enabled) {
    return CSM_FALSE;
  }
  CSM_BOOL Is64 = (Cpu->ModeFlags & CSM_MODE_CS64) != 0;
  CSM_U64 Lin;
  if (Is64) {
    CSM_U64 Base = (Seg == X86_SEG_FS || Seg == X86_SEG_GS) ? Cpu->Seg[Seg].Base : 0ULL;
    Lin = Base + Offset;
    // Canonical 48-bit address check (bit 47 sign-extended through bit 63)
    CSM_U64 Top17 = Lin >> 47;
    if (Top17 != 0ULL && Top17 != 0x1FFFFULL) {
      return CSM_FALSE;
    }
  } else {
    // Fall back on expand-down data segments
    if ((Cpu->Seg[Seg].Attr & 0x1Cu) == 0x14u) {
      return CSM_FALSE;
    }
    if (Offset + ElemSize - 1ULL > (CSM_U64)Cpu->Seg[Seg].Limit) {
      return CSM_FALSE;
    }
    Lin = (Cpu->Seg[Seg].Base + Offset) & 0xFFFFFFFFULL;
  }

  CSM_U64 PageOff = Lin & 0xFFFULL;
  CSM_U32 PageRem = (CSM_U32)(0x1000ULL - PageOff);
  if (PageRem < ElemSize) {
    return CSM_FALSE;
  }

  // Respect segment limit in non-64-bit modes
  if (!Is64) {
    CSM_U64 SegRem = (CSM_U64)Cpu->Seg[Seg].Limit - Offset + 1ULL;
    if (SegRem < (CSM_U64)PageRem) {
      PageRem = (CSM_U32)SegRem;
    }
  }

  CSM_U32 Idx = (CSM_U32)((Lin >> 12) & CSM_TLB_MASK);
  CSM_U64 ExpectedTag = (Lin & ~0xFFFULL) | ((Cpu->Cpl == 3u) ? 1ULL : 0ULL);
  const CSM_TLB_ENTRY *Te = IsWrite ? &Cpu->TlbWrite[Idx] : &Cpu->TlbRead[Idx];
  CSM_U32 ReqFlags = CSM_TLB_FLAG_RAM | (IsWrite ? CSM_TLB_FLAG_WRITABLE : 0u);
  if (Te->Tag != ExpectedTag || (Te->Flags & ReqFlags) != ReqFlags) {
    return CSM_FALSE;
  }
  if (IsWrite && CsmIsCodePage(M, Te->PhysPage)) {
    return CSM_FALSE;
  }

  *HostOut = (CSM_U8 *)(CSM_SIZE)(Te->HostAddend + Lin);
  *PhysOut = Te->PhysPage + PageOff;
  *MaxElemsOut = PageRem / ElemSize;
  return CSM_TRUE;
}

static CSM_BOOL ExecStringOp(CSM_MACHINE *M, CSM_U8 Op, CSM_U8 Rep,
                             X86_SEG_ID SegOvr, CSM_U32 OpSize, CSM_U32 AddrSize,
                             CSM_U64 StartRip, CSM_BOOL *RipUpdated) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_BOOL IsByte = ((Op & 1u) == 0);
  CSM_U32 ElemSize = IsByte ? 1u : OpSize;
  // INS/OUTS max element size is 4 bytes even with REX.W
  if ((Op >= 0x6Cu && Op <= 0x6Fu) && ElemSize == 8u) {
    ElemSize = 4u;
  }
  X86_SEG_ID SrcSeg = ((CSM_U32)SegOvr <= 5u) ? SegOvr : X86_SEG_DS;
  CSM_S64 Step = (Cpu->Rflags & X86_FLAG_DF) ? -(CSM_S64)ElemSize : (CSM_S64)ElemSize;

  CSM_U64 Count = (Rep != 0) ? GetGpr(Cpu, X86_RCX, AddrSize, CSM_TRUE) : 1ULL;
  if (Count == 0) {
    return CSM_TRUE;
  }

  CSM_U64 Si = GetGpr(Cpu, X86_RSI, AddrSize, CSM_TRUE);
  CSM_U64 Di = GetGpr(Cpu, X86_RDI, AddrSize, CSM_TRUE);
  CSM_U64 AddrMask = SizeMask(AddrSize);

  CSM_U64 Budget = (Rep != 0 && Count > CSM_REP_MAX_CHUNK) ? CSM_REP_MAX_CHUNK : Count;
  CSM_U64 DoneTotal = 0;
  CSM_BOOL StoppedEarly = CSM_FALSE;

  while (DoneTotal < Budget) {
    // Fast bulk path for DF==0 REP STOS & REP MOVS when TLB is warm
    if (Rep != 0 && Step > 0 && (Budget - DoneTotal) >= 4ULL) {
      if (Op == 0xAAu || Op == 0xABu) {  // REP STOS
        CSM_U8 *DstHost;
        CSM_U64 DstPhys;
        CSM_U32 MaxElems;
        if (TryFastTlbPage(M, X86_SEG_ES, Di, CSM_TRUE, ElemSize, &DstHost, &DstPhys, &MaxElems) &&
            MaxElems >= 2u) {
          CSM_U64 N = Budget - DoneTotal;
          if (N > MaxElems) N = MaxElems;
          CSM_U64 Val = GetGpr(Cpu, X86_RAX, ElemSize, CSM_TRUE);
          if (ElemSize == 1u) {
#if defined(__aarch64__) || defined(_M_ARM64)
            if (M->NumVcpus > 1u && !Cpu->TsoActive) __asm__ volatile ("dmb ishst" ::: "memory");
#endif
            CsmSetMem(DstHost, (CSM_U8)Val, (CSM_SIZE)N);
          } else if (ElemSize == 2u) {
#if defined(__aarch64__) || defined(_M_ARM64)
            if (M->NumVcpus > 1u && !Cpu->TsoActive) __asm__ volatile ("dmb ishst" ::: "memory");
#endif
            for (CSM_U64 I = 0; I < N; I++) CsmWriteLe16(DstHost + I * 2ULL, (CSM_U16)Val);
          } else if (ElemSize == 4u) {
#if defined(__aarch64__) || defined(_M_ARM64)
            if (M->NumVcpus > 1u && !Cpu->TsoActive) __asm__ volatile ("dmb ishst" ::: "memory");
#endif
            for (CSM_U64 I = 0; I < N; I++) CsmWriteLe32(DstHost + I * 4ULL, (CSM_U32)Val);
          } else {
#if defined(__aarch64__) || defined(_M_ARM64)
            if (M->NumVcpus > 1u && !Cpu->TsoActive) __asm__ volatile ("dmb ishst" ::: "memory");
#endif
            for (CSM_U64 I = 0; I < N; I++) CsmWriteLe64(DstHost + I * 8ULL, Val);
          }
#if defined(__aarch64__) || defined(_M_ARM64)
          if (M->NumVcpus > 1u && !Cpu->TsoActive) __asm__ volatile ("dmb ish" ::: "memory");
#endif
          Di = (Di + N * ElemSize) & AddrMask;
          DoneTotal += N;
          Count -= N;
          continue;
        }
      } else if (Op == 0xA4u || Op == 0xA5u) {  // REP MOVS
        CSM_U8 *SrcHost, *DstHost;
        CSM_U64 SrcPhys, DstPhys;
        CSM_U32 SrcMax, DstMax;
        if (TryFastTlbPage(M, SrcSeg, Si, CSM_FALSE, ElemSize, &SrcHost, &SrcPhys, &SrcMax) &&
            TryFastTlbPage(M, X86_SEG_ES, Di, CSM_TRUE, ElemSize, &DstHost, &DstPhys, &DstMax)) {
          CSM_U32 MaxElems = (SrcMax < DstMax) ? SrcMax : DstMax;
          CSM_U64 N = Budget - DoneTotal;
          if (N > MaxElems) N = MaxElems;
          CSM_U64 Bytes = N * ElemSize;
          // Only bulk-copy if non-overlapping (or dst <= src so forward copy is exact!)
          CSM_BOOL SafeBulk = (DstPhys + Bytes <= SrcPhys) || (SrcPhys + Bytes <= DstPhys) || (DstPhys <= SrcPhys);
          if (N >= 2ULL && SafeBulk) {
#if defined(__aarch64__) || defined(_M_ARM64)
            if (M->NumVcpus > 1u && !Cpu->TsoActive) __asm__ volatile ("dmb ishst" ::: "memory");
#endif
            CsmMoveMem(DstHost, SrcHost, (CSM_SIZE)Bytes);
#if defined(__aarch64__) || defined(_M_ARM64)
            if (M->NumVcpus > 1u && !Cpu->TsoActive) __asm__ volatile ("dmb ish" ::: "memory");
#endif
            Si = (Si + Bytes) & AddrMask;
            Di = (Di + Bytes) & AddrMask;
            DoneTotal += N;
            Count -= N;
            continue;
          }
        }
      }
    }

    // Exact single-element execution (commits RSI/RDI/RCX only after memory succeeds!)
    CSM_BOOL StopRep = CSM_FALSE;
    switch (Op) {
      case 0xA4:
      case 0xA5: {  // MOVS
        CSM_U64 V;
        if (!MemReadVal(M, SrcSeg, Si, ElemSize, &V)) goto FaultCommit;
        if (!MemWriteVal(M, X86_SEG_ES, Di, ElemSize, V)) goto FaultCommit;
        Si = (Si + (CSM_U64)Step) & AddrMask;
        Di = (Di + (CSM_U64)Step) & AddrMask;
        break;
      }
      case 0xAA:
      case 0xAB: {  // STOS
        CSM_U64 V = GetGpr(Cpu, X86_RAX, ElemSize, CSM_TRUE);
        if (!MemWriteVal(M, X86_SEG_ES, Di, ElemSize, V)) goto FaultCommit;
        Di = (Di + (CSM_U64)Step) & AddrMask;
        break;
      }
      case 0xAC:
      case 0xAD: {  // LODS
        CSM_U64 V;
        if (!MemReadVal(M, SrcSeg, Si, ElemSize, &V)) goto FaultCommit;
        SetGpr(Cpu, X86_RAX, ElemSize, CSM_TRUE, V);
        Si = (Si + (CSM_U64)Step) & AddrMask;
        break;
      }
      case 0xA6:
      case 0xA7: {  // CMPS
        CSM_U64 A, B;
        if (!MemReadVal(M, SrcSeg, Si, ElemSize, &A)) goto FaultCommit;
        if (!MemReadVal(M, X86_SEG_ES, Di, ElemSize, &B)) goto FaultCommit;
        DoAlu(Cpu, 7u, A, B, ElemSize);
        Si = (Si + (CSM_U64)Step) & AddrMask;
        Di = (Di + (CSM_U64)Step) & AddrMask;
        if (Rep == 0xF3u && !(Cpu->Rflags & X86_FLAG_ZF)) StopRep = CSM_TRUE;
        if (Rep == 0xF2u && (Cpu->Rflags & X86_FLAG_ZF))  StopRep = CSM_TRUE;
        break;
      }
      case 0xAE:
      case 0xAF: {  // SCAS
        CSM_U64 A = GetGpr(Cpu, X86_RAX, ElemSize, CSM_TRUE);
        CSM_U64 B;
        if (!MemReadVal(M, X86_SEG_ES, Di, ElemSize, &B)) goto FaultCommit;
        DoAlu(Cpu, 7u, A, B, ElemSize);
        Di = (Di + (CSM_U64)Step) & AddrMask;
        if (Rep == 0xF3u && !(Cpu->Rflags & X86_FLAG_ZF)) StopRep = CSM_TRUE;
        if (Rep == 0xF2u && (Cpu->Rflags & X86_FLAG_ZF))  StopRep = CSM_TRUE;
        break;
      }
      case 0x6C:
      case 0x6D: {  // INS
        CSM_U16 Port = (CSM_U16)Cpu->Regs[X86_RDX];
        if (!CsmCheckIoPerm(M, Port, ElemSize)) goto FaultCommit;
        CSM_U32 Val = CsmIoRead(M, Port, ElemSize);
        if (!MemWriteVal(M, X86_SEG_ES, Di, ElemSize, (CSM_U64)Val)) goto FaultCommit;
        Di = (Di + (CSM_U64)Step) & AddrMask;
        break;
      }
      case 0x6E:
      case 0x6F: {  // OUTS
        CSM_U16 Port = (CSM_U16)Cpu->Regs[X86_RDX];
        if (!CsmCheckIoPerm(M, Port, ElemSize)) goto FaultCommit;
        CSM_U64 Val;
        if (!MemReadVal(M, SrcSeg, Si, ElemSize, &Val)) goto FaultCommit;
        CsmIoWrite(M, Port, ElemSize, (CSM_U32)Val);
        Si = (Si + (CSM_U64)Step) & AddrMask;
        break;
      }
    }

    DoneTotal++;
    Count--;
    if (StopRep) {
      StoppedEarly = CSM_TRUE;
      break;
    }
  }

  // Commit updated RSI/RDI/RCX
  if (Op == 0xA4u || Op == 0xA5u || Op == 0xA6u || Op == 0xA7u ||
      Op == 0xACu || Op == 0xADu || Op == 0x6Eu || Op == 0x6Fu) {
    SetGpr(Cpu, X86_RSI, AddrSize, CSM_TRUE, Si);
  }
  if (Op == 0xA4u || Op == 0xA5u || Op == 0xA6u || Op == 0xA7u ||
      Op == 0xAAu || Op == 0xABu || Op == 0xAEu || Op == 0xAFu ||
      Op == 0x6Cu || Op == 0x6Du) {
    SetGpr(Cpu, X86_RDI, AddrSize, CSM_TRUE, Di);
  }
  if (Rep != 0) {
    SetGpr(Cpu, X86_RCX, AddrSize, CSM_TRUE, Count);
    if (Count > 0 && !StoppedEarly) {
      // Chunk completed; stay at StartRip so IRQs/devices run and next step resumes cleanly
      Cpu->Rip = StartRip;
      *RipUpdated = CSM_TRUE;
    }
  }
  return CSM_TRUE;

FaultCommit:
  // Commit all elements completed PRIOR to the faulting element for exact #PF restartability!
  if (DoneTotal > 0) {
    if (Op == 0xA4u || Op == 0xA5u || Op == 0xA6u || Op == 0xA7u ||
        Op == 0xACu || Op == 0xADu || Op == 0x6Eu || Op == 0x6Fu) {
      SetGpr(Cpu, X86_RSI, AddrSize, CSM_TRUE, Si);
    }
    if (Op == 0xA4u || Op == 0xA5u || Op == 0xA6u || Op == 0xA7u ||
        Op == 0xAAu || Op == 0xABu || Op == 0xAEu || Op == 0xAFu ||
        Op == 0x6Cu || Op == 0x6Du) {
      SetGpr(Cpu, X86_RDI, AddrSize, CSM_TRUE, Di);
    }
    if (Rep != 0) {
      SetGpr(Cpu, X86_RCX, AddrSize, CSM_TRUE, Count);
    }
  }
  return CSM_FALSE;
}

// ---------------------------------------------------------------------------
// CRC32C (Castagnoli) Helper for SSE4.2 F2 0F 38 F0/F1
// ---------------------------------------------------------------------------

static CSM_U32 Crc32cUpdate(CSM_U32 Crc, CSM_U64 Data, CSM_U32 Bytes) {
  for (CSM_U32 B = 0; B < Bytes; B++) {
    Crc ^= (CSM_U32)((Data >> (B * 8u)) & 0xFFu);
    for (int Bit = 0; Bit < 8; Bit++) {
      if (Crc & 1u) Crc = (Crc >> 1) ^ 0x82F63B78u;
      else          Crc >>= 1;
    }
  }
  return Crc;
}

// ---------------------------------------------------------------------------
// 2-Byte Opcode (0F xx) Executor
// ---------------------------------------------------------------------------

static CSM_BOOL Exec0FOpcode(CSM_MACHINE *M, CSM_U64 StartRip, CSM_U64 *CurRip,
                             CSM_U8 Rex, CSM_BOOL HasRex, CSM_BOOL Has66,
                             CSM_U8 Rep, CSM_BOOL Lock, X86_SEG_ID SegOvr,
                             CSM_U32 OpSize, CSM_U32 AddrSize, CSM_BOOL *RipUpdated) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_BOOL Is64 = (Cpu->ModeFlags & CSM_MODE_CS64) != 0;
  CSM_BOOL IsPe = (Cpu->ModeFlags & CSM_MODE_PE) != 0;
  CSM_BOOL RexW = (Rex & 8u) != 0;
  CSM_U32 StackOpSize = Is64 ? ((Has66 && !RexW) ? 2u : 8u) : OpSize;

  CSM_U8 Op2;
  if (!Fetch8(M, CurRip, &Op2)) {
    return CSM_FALSE;
  }

  // Delegate SSE / SSE2 / SSE3 / SSSE3 / SSE4.1 / MMX to CsmExecSse
  if ((Op2 >= 0x10u && Op2 <= 0x17u) ||
      (Op2 >= 0x28u && Op2 <= 0x2Fu) ||
      (Op2 >= 0x50u && Op2 <= 0x7Fu) ||
      Op2 == 0xC2u || (Op2 >= 0xC4u && Op2 <= 0xC6u) ||
      (Op2 >= 0xD0u && Op2 <= 0xFEu)) {
    CSM_U8 Pfx = (Rep != 0) ? Rep : (Has66 ? 0x66u : 0u);
    return CsmExecSse(M, Pfx, Op2, 0, StartRip, CurRip, SegOvr, AddrSize, Rex);
  }

  // 3-byte opcode escapes (0F 38 xx, 0F 3A xx)
  if (Op2 == 0x38u) {
    CSM_U8 Op3;
    if (!Fetch8(M, CurRip, &Op3)) return CSM_FALSE;

    // CRC32 (F2 0F 38 F0/F1)
    if (Rep == 0xF2u && (Op3 == 0xF0u || Op3 == 0xF1u)) {
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      CSM_U32 SrcSize = (Op3 == 0xF0u) ? 1u : OpSize;
      CSM_U64 Val;
      if (!ReadRm(M, &Mrm, *CurRip, AddrSize, SrcSize, HasRex, &Val)) return CSM_FALSE;
      CSM_U32 Crc = Crc32cUpdate((CSM_U32)Cpu->Regs[Mrm.Reg], Val, SrcSize);
      Cpu->Regs[Mrm.Reg] = (CSM_U64)Crc;
      return CSM_TRUE;
    }

    // MOVBE (0F 38 F0/F1 without F2/F3)
    if (Rep == 0 && (Op3 == 0xF0u || Op3 == 0xF1u)) {
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      if (!Mrm.IsMem) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      CSM_U64 Ea = ResolveEa(&Mrm, *CurRip, AddrSize);
      if (Op3 == 0xF0u) {
        CSM_U64 V;
        if (!MemReadVal(M, Mrm.Seg, Ea, OpSize, &V)) return CSM_FALSE;
        CSM_U64 Sw = 0;
        for (CSM_U32 I = 0; I < OpSize; I++) {
          Sw = (Sw << 8) | ((V >> (I * 8u)) & 0xFFULL);
        }
        SetGpr(Cpu, Mrm.Reg, OpSize, HasRex, Sw);
      } else {
        CSM_U64 V = GetGpr(Cpu, Mrm.Reg, OpSize, HasRex);
        CSM_U64 Sw = 0;
        for (CSM_U32 I = 0; I < OpSize; I++) {
          Sw = (Sw << 8) | ((V >> (I * 8u)) & 0xFFULL);
        }
        if (!MemWriteVal(M, Mrm.Seg, Ea, OpSize, Sw)) return CSM_FALSE;
      }
      return CSM_TRUE;
    }

    CSM_U8 Pfx = (Rep != 0) ? Rep : (Has66 ? 0x66u : 0u);
    return CsmExecSse(M, Pfx, 0x38u, Op3, StartRip, CurRip, SegOvr, AddrSize, Rex);
  }

  if (Op2 == 0x3Au) {
    CSM_U8 Op3;
    if (!Fetch8(M, CurRip, &Op3)) return CSM_FALSE;
    CSM_U8 Pfx = (Rep != 0) ? Rep : (Has66 ? 0x66u : 0u);
    return CsmExecSse(M, Pfx, 0x3Au, Op3, StartRip, CurRip, SegOvr, AddrSize, Rex);
  }

  switch (Op2) {
    // -----------------------------------------------------------------------
    // System Group 6 (0F 00): SLDT, STR, LLDT, LTR, VERR, VERW
    // -----------------------------------------------------------------------
    case 0x00: {
      if (!IsPe) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      switch (Mrm.RawReg) {
        case 0:  // SLDT
          return WriteRm(M, &Mrm, *CurRip, AddrSize, Mrm.IsMem ? 2u : OpSize, HasRex, Cpu->Ldtr.Selector);
        case 1:  // STR
          return WriteRm(M, &Mrm, *CurRip, AddrSize, Mrm.IsMem ? 2u : OpSize, HasRex, Cpu->Tr.Selector);
        case 2: {  // LLDT
          if (Cpu->Cpl != 0) { CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0); return CSM_FALSE; }
          CSM_U64 Sel;
          if (!ReadRm(M, &Mrm, *CurRip, AddrSize, 2, HasRex, &Sel)) return CSM_FALSE;
          return CsmLoadLdt(M, (CSM_U16)Sel);
        }
        case 3: {  // LTR
          if (Cpu->Cpl != 0) { CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0); return CSM_FALSE; }
          CSM_U64 Sel;
          if (!ReadRm(M, &Mrm, *CurRip, AddrSize, 2, HasRex, &Sel)) return CSM_FALSE;
          return CsmLoadTr(M, (CSM_U16)Sel);
        }
        case 4:    // VERR
        case 5: {  // VERW
          CSM_U64 SelVal;
          if (!ReadRm(M, &Mrm, *CurRip, AddrSize, 2, HasRex, &SelVal)) return CSM_FALSE;
          CSM_U16 Sel = (CSM_U16)SelVal;
          CSM_U64 Desc;
          CSM_BOOL Ok = CSM_FALSE;
          if (ReadSegmentDescriptor(M, Sel, &Desc)) {
            CSM_U32 Attr = (CSM_U32)((Desc >> 40) & 0xFFFFu);
            CSM_U32 Type = Attr & 0xFu;
            CSM_U32 Dpl = (Attr >> 5) & 3u;
            CSM_U32 Rpl = Sel & 3u;
            if (Attr & X86_SEG_ATTR_S) {
              if (Mrm.RawReg == 4u) {  // VERR: readable code/data
                CSM_BOOL IsCode = (Type & 8u) != 0;
                CSM_BOOL Conforming = IsCode && ((Type & 4u) != 0);
                CSM_BOOL Readable = !IsCode || ((Type & 2u) != 0);
                if (Readable && (Conforming || (Cpu->Cpl <= Dpl && Rpl <= Dpl))) Ok = CSM_TRUE;
              } else {  // VERW: writable data
                CSM_BOOL IsData = (Type & 8u) == 0;
                CSM_BOOL Writable = IsData && ((Type & 2u) != 0);
                if (Writable && Cpu->Cpl <= Dpl && Rpl <= Dpl) Ok = CSM_TRUE;
              }
            }
          }
          if (Ok) Cpu->Rflags |= X86_FLAG_ZF;
          else    Cpu->Rflags &= ~X86_FLAG_ZF;
          return CSM_TRUE;
        }
        default:
          CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
          return CSM_FALSE;
      }
    }

    // -----------------------------------------------------------------------
    // System Group 7 (0F 01): SGDT, SIDT, LGDT, LIDT, SMSW, LMSW, INVLPG,
    //                         SWAPGS, RDTSCP, XGETBV, XSETBV, MONITOR, MWAIT
    // -----------------------------------------------------------------------
    case 0x01: {
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;

      if (!Mrm.IsMem) {
        CSM_U8 Sub = (CSM_U8)((3u << 6) | (Mrm.RawReg << 3) | (Mrm.Rm & 7u));
        switch (Sub) {
          case 0xC8:  // MONITOR
          case 0xC9:  // MWAIT
            return CSM_TRUE;
          case 0xCA:  // CLAC
            if (IsPe && Cpu->Cpl != 0) { CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0); return CSM_FALSE; }
            Cpu->Rflags &= ~X86_FLAG_AC;
            return CSM_TRUE;
          case 0xCB:  // STAC
            if (IsPe && Cpu->Cpl != 0) { CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0); return CSM_FALSE; }
            Cpu->Rflags |= X86_FLAG_AC;
            return CSM_TRUE;
          case 0xD0: {  // XGETBV
            if ((CSM_U32)Cpu->Regs[X86_RCX] != 0) {
              CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
              return CSM_FALSE;
            }
            Cpu->Regs[X86_RAX] = (CSM_U32)Cpu->Xcr0;
            Cpu->Regs[X86_RDX] = (CSM_U32)(Cpu->Xcr0 >> 32);
            return CSM_TRUE;
          }
          case 0xD1: {  // XSETBV
            if ((IsPe && Cpu->Cpl != 0) || (CSM_U32)Cpu->Regs[X86_RCX] != 0) {
              CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
              return CSM_FALSE;
            }
            CSM_U64 Val = ((CSM_U64)(CSM_U32)Cpu->Regs[X86_RDX] << 32) | (CSM_U32)Cpu->Regs[X86_RAX];
            if ((Val & 1ULL) == 0) {
              CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
              return CSM_FALSE;
            }
            Cpu->Xcr0 = Val;
            return CSM_TRUE;
          }
          case 0xF8: {  // SWAPGS
            if (!Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
            if (Cpu->Cpl != 0) { CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0); return CSM_FALSE; }
            CSM_U64 Tmp = Cpu->Seg[X86_SEG_GS].Base;
            Cpu->Seg[X86_SEG_GS].Base = Cpu->MsrKernelGsBase;
            Cpu->MsrKernelGsBase = Tmp;
            return CSM_TRUE;
          }
          case 0xF9: {  // RDTSCP
            CSM_U64 Tsc = CsmReadTsc(M);
            Cpu->Regs[X86_RAX] = (CSM_U32)Tsc;
            Cpu->Regs[X86_RDX] = (CSM_U32)(Tsc >> 32);
            Cpu->Regs[X86_RCX] = (CSM_U32)Cpu->MsrTscAux;
            return CSM_TRUE;
          }
          default:
            break;
        }
        // SMSW r/m and LMSW r/m are valid with Mod==3
        if (Mrm.RawReg == 4u) {  // SMSW reg
          SetGpr(Cpu, Mrm.Rm, OpSize, HasRex, Cpu->Cr0 & 0xFFFFULL);
          return CSM_TRUE;
        }
        if (Mrm.RawReg == 6u) {  // LMSW reg
          if (IsPe && Cpu->Cpl != 0) { CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0); return CSM_FALSE; }
          CSM_U64 V = GetGpr(Cpu, Mrm.Rm, 2, HasRex);
          Cpu->Cr0 = (Cpu->Cr0 & ~0xFULL) | (V & 0xFULL) | (Cpu->Cr0 & X86_CR0_PE);
          CsmCpuUpdateMode(Cpu);
          return CSM_TRUE;
        }
        CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
        return CSM_FALSE;
      }

      CSM_U64 Ea = ResolveEa(&Mrm, *CurRip, AddrSize);
      switch (Mrm.RawReg) {
        case 0: {  // SGDT
          CSM_U8 Buf[10];
          CsmWriteLe16(Buf, Cpu->GdtrLimit);
          if (Is64) {
            CsmWriteLe64(Buf + 2, Cpu->GdtrBase);
            return CsmMemWrite(M, Mrm.Seg, Ea, 10, Buf);
          } else {
            CsmWriteLe32(Buf + 2, (CSM_U32)Cpu->GdtrBase);
            return CsmMemWrite(M, Mrm.Seg, Ea, 6, Buf);
          }
        }
        case 1: {  // SIDT
          CSM_U8 Buf[10];
          CsmWriteLe16(Buf, Cpu->IdtrLimit);
          if (Is64) {
            CsmWriteLe64(Buf + 2, Cpu->IdtrBase);
            return CsmMemWrite(M, Mrm.Seg, Ea, 10, Buf);
          } else {
            CsmWriteLe32(Buf + 2, (CSM_U32)Cpu->IdtrBase);
            return CsmMemWrite(M, Mrm.Seg, Ea, 6, Buf);
          }
        }
        case 2: {  // LGDT
          if (IsPe && Cpu->Cpl != 0) { CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0); return CSM_FALSE; }
          CSM_U8 Buf[10];
          if (Is64) {
            if (!CsmMemRead(M, Mrm.Seg, Ea, 10, Buf)) return CSM_FALSE;
            Cpu->GdtrLimit = CsmReadLe16(Buf);
            Cpu->GdtrBase  = CsmReadLe64(Buf + 2);
          } else {
            if (!CsmMemRead(M, Mrm.Seg, Ea, 6, Buf)) return CSM_FALSE;
            Cpu->GdtrLimit = CsmReadLe16(Buf);
            CSM_U32 Base = CsmReadLe32(Buf + 2);
            if (OpSize == 2u) Base &= 0x00FFFFFFu;
            Cpu->GdtrBase = Base;
          }
          return CSM_TRUE;
        }
        case 3: {  // LIDT
          if (IsPe && Cpu->Cpl != 0) { CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0); return CSM_FALSE; }
          CSM_U8 Buf[10];
          if (Is64) {
            if (!CsmMemRead(M, Mrm.Seg, Ea, 10, Buf)) return CSM_FALSE;
            Cpu->IdtrLimit = CsmReadLe16(Buf);
            Cpu->IdtrBase  = CsmReadLe64(Buf + 2);
          } else {
            if (!CsmMemRead(M, Mrm.Seg, Ea, 6, Buf)) return CSM_FALSE;
            Cpu->IdtrLimit = CsmReadLe16(Buf);
            CSM_U32 Base = CsmReadLe32(Buf + 2);
            if (OpSize == 2u) Base &= 0x00FFFFFFu;
            Cpu->IdtrBase = Base;
          }
          return CSM_TRUE;
        }
        case 4:  // SMSW m16
          return MemWriteVal(M, Mrm.Seg, Ea, 2, Cpu->Cr0 & 0xFFFFULL);
        case 6: {  // LMSW m16
          if (IsPe && Cpu->Cpl != 0) { CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0); return CSM_FALSE; }
          CSM_U64 V;
          if (!MemReadVal(M, Mrm.Seg, Ea, 2, &V)) return CSM_FALSE;
          Cpu->Cr0 = (Cpu->Cr0 & ~0xFULL) | (V & 0xFULL) | (Cpu->Cr0 & X86_CR0_PE);
          CsmCpuUpdateMode(Cpu);
          return CSM_TRUE;
        }
        case 7: {  // INVLPG m
          if (IsPe && Cpu->Cpl != 0) { CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0); return CSM_FALSE; }
          CSM_U64 Base = (Is64 && Mrm.Seg != X86_SEG_FS && Mrm.Seg != X86_SEG_GS) ? 0ULL : Cpu->Seg[Mrm.Seg].Base;
          CSM_U64 Lin = Base + Ea;
          if (!Is64) Lin &= 0xFFFFFFFFULL;
          CsmTlbFlushPage(Cpu, Lin);
          return CSM_TRUE;
        }
        default:
          CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
          return CSM_FALSE;
      }
    }

    // -----------------------------------------------------------------------
    // LAR (0F 02) & LSL (0F 03)
    // -----------------------------------------------------------------------
    case 0x02:
    case 0x03: {
      if (!IsPe) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      CSM_U64 SelVal;
      if (!ReadRm(M, &Mrm, *CurRip, AddrSize, 2, HasRex, &SelVal)) return CSM_FALSE;
      CSM_U16 Sel = (CSM_U16)SelVal;
      CSM_U64 Desc;
      CSM_BOOL Valid = CSM_FALSE;
      if (ReadSegmentDescriptor(M, Sel, &Desc)) {
        CSM_U32 Attr = (CSM_U32)((Desc >> 40) & 0xFFFFu);
        CSM_U32 Type = Attr & 0xFu;
        CSM_U32 Dpl = (Attr >> 5) & 3u;
        CSM_U32 Rpl = Sel & 3u;
        CSM_BOOL IsConformingCode = (Attr & X86_SEG_ATTR_S) && ((Type & 0xCu) == 0xCu);
        CSM_BOOL TypeOk = (Attr & X86_SEG_ATTR_S) != 0;
        if (!TypeOk) {
          // System descriptors valid for LAR/LSL: LDT(2), TSS(1,3,9,11), CallGate(4,12 for LAR only)
          if (Type == 1u || Type == 2u || Type == 3u || Type == 9u || Type == 11u) {
            TypeOk = CSM_TRUE;
          } else if (Op2 == 0x02u && (Type == 4u || Type == 5u || Type == 12u)) {
            TypeOk = CSM_TRUE;
          }
        }
        if (TypeOk && (IsConformingCode || (Cpu->Cpl <= Dpl && Rpl <= Dpl))) {
          Valid = CSM_TRUE;
        }
      }
      if (Valid) {
        Cpu->Rflags |= X86_FLAG_ZF;
        if (Op2 == 0x02u) {  // LAR
          CSM_U64 Ar = (Desc >> 32) & 0x00F0FF00ULL;
          if (OpSize == 2u) Ar &= 0xFF00ULL;
          SetGpr(Cpu, Mrm.Reg, OpSize, HasRex, Ar);
        } else {  // LSL
          CSM_U64 Lim = (Desc & 0xFFFFULL) | ((Desc >> 32) & 0x000F0000ULL);
          if (Desc & (1ULL << 55)) Lim = (Lim << 12) | 0xFFFULL;
          SetGpr(Cpu, Mrm.Reg, OpSize, HasRex, Lim);
        }
      } else {
        Cpu->Rflags &= ~X86_FLAG_ZF;
      }
      return CSM_TRUE;
    }

    // -----------------------------------------------------------------------
    // SYSCALL / CLTS / SYSRET / INVD / WBINVD / UD2 / PREFETCH / Multi-byte NOP
    // -----------------------------------------------------------------------
    case 0x05:  // SYSCALL
      if (CsmDoSyscall(M, *CurRip)) { *RipUpdated = CSM_TRUE; return CSM_TRUE; }
      return CSM_FALSE;

    case 0x06:  // CLTS
      if (IsPe && Cpu->Cpl != 0) { CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0); return CSM_FALSE; }
      Cpu->Cr0 &= ~X86_CR0_TS;
      return CSM_TRUE;

    case 0x07:  // SYSRET
      if (CsmDoSysret(M, RexW)) { *RipUpdated = CSM_TRUE; return CSM_TRUE; }
      return CSM_FALSE;

    case 0x08:  // INVD
    case 0x09:  // WBINVD
      if (IsPe && Cpu->Cpl != 0) { CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0); return CSM_FALSE; }
      return CSM_TRUE;

    case 0x0B:  // UD2
      CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
      return CSM_FALSE;

    case 0x0D:  // PREFETCHW
    case 0x18:  // PREFETCHh
    case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E: case 0x1F: {  // Multi-byte NOP
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      return CSM_TRUE;
    }

    // -----------------------------------------------------------------------
    // Control & Debug Register Moves (0F 20..23)
    // -----------------------------------------------------------------------
    case 0x20:    // MOV r, CRn
    case 0x21:    // MOV r, DRn
    case 0x22:    // MOV CRn, r
    case 0x23: {  // MOV DRn, r
      if (IsPe && Cpu->Cpl != 0) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        return CSM_FALSE;
      }
      CSM_U8 ModRmByte;
      if (!Fetch8(M, CurRip, &ModRmByte)) return CSM_FALSE;
      CSM_U8 CrReg = ((ModRmByte >> 3) & 7u) | ((Rex & 4u) ? 8u : 0u);
      CSM_U8 GprReg = (ModRmByte & 7u) | ((Rex & 1u) ? 8u : 0u);
      CSM_U32 MoveSize = Is64 ? 8u : 4u;

      // Support AMD/32-bit LOCK MOV CR0 -> CR8 encoding
      if ((Op2 == 0x20u || Op2 == 0x22u) && Lock && CrReg == 0) {
        CrReg = 8u;
      }

      if (Op2 == 0x20u) {  // MOV r, CRn
        CSM_U64 Val;
        switch (CrReg) {
          case 0: Val = Cpu->Cr0; break;
          case 2: Val = Cpu->Cr2; break;
          case 3: Val = Cpu->Cr3; break;
          case 4: Val = Cpu->Cr4; break;
          case 8:
            Val = Cpu->Cr8 & 0xFULL;
            break;
          default:
            CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
            return CSM_FALSE;
        }
        SetGpr(Cpu, GprReg, MoveSize, CSM_TRUE, Val);
      } else if (Op2 == 0x22u) {  // MOV CRn, r
        CSM_U64 Val = GetGpr(Cpu, GprReg, MoveSize, CSM_TRUE);
        switch (CrReg) {
          case 0: {
            if ((Val & X86_CR0_PG) && !(Val & X86_CR0_PE)) {
              CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
              return CSM_FALSE;
            }
            CSM_U64 Old = Cpu->Cr0;
            Cpu->Cr0 = (Val & 0xFFFFFFFFULL) | X86_CR0_ET;
            if ((Cpu->Cr0 & X86_CR0_PG) && (Cpu->Efer & X86_EFER_LME)) {
              Cpu->Efer |= X86_EFER_LMA;
            } else if (!(Cpu->Cr0 & X86_CR0_PG)) {
              Cpu->Efer &= ~X86_EFER_LMA;
            }
            CsmCpuUpdateMode(Cpu);
            if ((Old ^ Cpu->Cr0) & (X86_CR0_PG | X86_CR0_WP | X86_CR0_PE | X86_CR0_CD | X86_CR0_NW)) {
              CsmTlbFlushAll(Cpu);
            }
            break;
          }
          case 2:
            Cpu->Cr2 = Val;
            break;
          case 3:
            Cpu->Cr3 = Val;
            CsmTlbFlushNonGlobal(Cpu);
            break;
          case 4: {
            CSM_U64 Old = Cpu->Cr4;
            Cpu->Cr4 = Val;
            CsmCpuUpdateMode(Cpu);
            if ((Old ^ Cpu->Cr4) & (X86_CR4_PGE | X86_CR4_PSE | X86_CR4_PAE | X86_CR4_SMEP | X86_CR4_SMAP)) {
              CsmTlbFlushAll(Cpu);
            }
            break;
          }
          case 8:
            if (Val > 15ULL) {
              CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
              return CSM_FALSE;
            }
            Cpu->Cr8 = Val & 0xFULL;
            CsmCurLapic(M)->Tpr = (CSM_U32)((Val & 0xFULL) << 4);
            CsmLapicWrite(M, 0x080u, CsmCurLapic(M)->Tpr);
            break;
          default:
            CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
            return CSM_FALSE;
        }
      } else {  // DRn (0x21 read, 0x23 write)
        if (CrReg >= 8u) {
          CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
          return CSM_FALSE;
        }
        CSM_U8 DrIdx = CrReg;
        if (DrIdx == 4u || DrIdx == 5u) {
          if (Cpu->Cr4 & X86_CR4_DE) {
            CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
            return CSM_FALSE;
          }
          DrIdx = (CSM_U8)(DrIdx + 2u);
        }
        if (Op2 == 0x21u) {
          SetGpr(Cpu, GprReg, MoveSize, CSM_TRUE, Cpu->Dr[DrIdx]);
        } else {
          Cpu->Dr[DrIdx] = GetGpr(Cpu, GprReg, MoveSize, CSM_TRUE);
        }
      }
      return CSM_TRUE;
    }

    // -----------------------------------------------------------------------
    // MSRs, TSC, PMC, SYSENTER, SYSEXIT (0F 30..35)
    // -----------------------------------------------------------------------
    case 0x30: {  // WRMSR
      if (IsPe && Cpu->Cpl != 0) { CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0); return CSM_FALSE; }
      CSM_U32 Msr = (CSM_U32)Cpu->Regs[X86_RCX];
      CSM_U64 Val = ((CSM_U64)(CSM_U32)Cpu->Regs[X86_RDX] << 32) | (CSM_U32)Cpu->Regs[X86_RAX];
      if (!CsmWriteMsr(M, Msr, Val)) {
        if (!Cpu->ExcPending) CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        return CSM_FALSE;
      }
      if (Msr == 0xC0000080u) {
        CsmCpuUpdateMode(Cpu);
      }
      return CSM_TRUE;
    }

    case 0x31: {  // RDTSC
      if (IsPe && Cpu->Cpl != 0 && (Cpu->Cr4 & X86_CR4_TSD)) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        return CSM_FALSE;
      }
      CSM_U64 Tsc = CsmReadTsc(M);
      Cpu->Regs[X86_RAX] = (CSM_U32)Tsc;
      Cpu->Regs[X86_RDX] = (CSM_U32)(Tsc >> 32);
      return CSM_TRUE;
    }

    case 0x32: {  // RDMSR
      if (IsPe && Cpu->Cpl != 0) { CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0); return CSM_FALSE; }
      CSM_U32 Msr = (CSM_U32)Cpu->Regs[X86_RCX];
      CSM_BOOL Ok = CSM_FALSE;
      CSM_U64 Val = CsmReadMsr(M, Msr, &Ok);
      if (!Ok) {
        if (!Cpu->ExcPending) CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        return CSM_FALSE;
      }
      Cpu->Regs[X86_RAX] = (CSM_U32)Val;
      Cpu->Regs[X86_RDX] = (CSM_U32)(Val >> 32);
      return CSM_TRUE;
    }

    case 0x33: {  // RDPMC
      if (IsPe && Cpu->Cpl != 0 && !(Cpu->Cr4 & X86_CR4_PCE)) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        return CSM_FALSE;
      }
      Cpu->Regs[X86_RAX] = 0;
      Cpu->Regs[X86_RDX] = 0;
      return CSM_TRUE;
    }

    case 0x34:  // SYSENTER
      if (CsmDoSysenter(M)) { *RipUpdated = CSM_TRUE; return CSM_TRUE; }
      return CSM_FALSE;

    case 0x35:  // SYSEXIT
      if (CsmDoSysexit(M, RexW)) { *RipUpdated = CSM_TRUE; return CSM_TRUE; }
      return CSM_FALSE;

    // -----------------------------------------------------------------------
    // CMOVcc (0F 40..4F)
    // -----------------------------------------------------------------------
    case 0x40: case 0x41: case 0x42: case 0x43:
    case 0x44: case 0x45: case 0x46: case 0x47:
    case 0x48: case 0x49: case 0x4A: case 0x4B:
    case 0x4C: case 0x4D: case 0x4E: case 0x4F: {
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      CSM_U64 Src;
      if (!ReadRm(M, &Mrm, *CurRip, AddrSize, OpSize, HasRex, &Src)) return CSM_FALSE;
      if (EvalCond(Cpu, Op2 & 0xFu)) {
        SetGpr(Cpu, Mrm.Reg, OpSize, HasRex, Src);
      } else if (OpSize == 4u) {
        // Intel SDM: 32-bit CMOVcc STILL zero-extends dest in 64-bit mode when false!
        Cpu->Regs[Mrm.Reg] = (CSM_U64)(CSM_U32)Cpu->Regs[Mrm.Reg];
      }
      return CSM_TRUE;
    }

    // -----------------------------------------------------------------------
    // Jcc rel16/rel32 (0F 80..8F)
    // -----------------------------------------------------------------------
    case 0x80: case 0x81: case 0x82: case 0x83:
    case 0x84: case 0x85: case 0x86: case 0x87:
    case 0x88: case 0x89: case 0x8A: case 0x8B:
    case 0x8C: case 0x8D: case 0x8E: case 0x8F: {
      CSM_S64 Rel;
      if (!Is64 && OpSize == 2u) {
        CSM_U16 D16;
        if (!Fetch16(M, CurRip, &D16)) return CSM_FALSE;
        Rel = (CSM_S64)(CSM_S16)D16;
      } else {
        CSM_U32 D32;
        if (!Fetch32(M, CurRip, &D32)) return CSM_FALSE;
        Rel = (CSM_S64)(CSM_S32)D32;
      }
      if (EvalCond(Cpu, Op2 & 0xFu)) {
        CSM_U64 Target = *CurRip + (CSM_U64)Rel;
        if (!Is64) Target &= (OpSize == 2u) ? 0xFFFFULL : 0xFFFFFFFFULL;
        Cpu->Rip = Target;
        *RipUpdated = CSM_TRUE;
      }
      return CSM_TRUE;
    }

    // -----------------------------------------------------------------------
    // SETcc r/m8 (0F 90..9F)
    // -----------------------------------------------------------------------
    case 0x90: case 0x91: case 0x92: case 0x93:
    case 0x94: case 0x95: case 0x96: case 0x97:
    case 0x98: case 0x99: case 0x9A: case 0x9B:
    case 0x9C: case 0x9D: case 0x9E: case 0x9F: {
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      CSM_U64 V = EvalCond(Cpu, Op2 & 0xFu) ? 1ULL : 0ULL;
      return WriteRm(M, &Mrm, *CurRip, AddrSize, 1, HasRex, V);
    }

    // -----------------------------------------------------------------------
    // PUSH/POP FS & GS (0F A0/A1/A8/A9), CPUID (0F A2)
    // -----------------------------------------------------------------------
    case 0xA0: return CsmPush(M, StackOpSize, Cpu->Seg[X86_SEG_FS].Selector);
    case 0xA8: return CsmPush(M, StackOpSize, Cpu->Seg[X86_SEG_GS].Selector);

    case 0xA1:
    case 0xA9: {
      CSM_U64 OldRsp = Cpu->Regs[X86_RSP];
      CSM_U64 Sel;
      if (!CsmPop(M, StackOpSize, &Sel)) return CSM_FALSE;
      X86_SEG_ID Seg = (Op2 == 0xA1u) ? X86_SEG_FS : X86_SEG_GS;
      if (!CsmLoadSegment(M, Seg, (CSM_U16)Sel)) {
        Cpu->Regs[X86_RSP] = OldRsp;
        return CSM_FALSE;
      }
      return CSM_TRUE;
    }

    case 0xA2: {  // CPUID
      CSM_U32 Eax, Ebx, Ecx, Edx;
      CsmCpuid(M, (CSM_U32)Cpu->Regs[X86_RAX], (CSM_U32)Cpu->Regs[X86_RCX], &Eax, &Ebx, &Ecx, &Edx);
      Cpu->Regs[X86_RAX] = Eax;
      Cpu->Regs[X86_RBX] = Ebx;
      Cpu->Regs[X86_RCX] = Ecx;
      Cpu->Regs[X86_RDX] = Edx;
      return CSM_TRUE;
    }

    // -----------------------------------------------------------------------
    // Bit Test (0F A3 BT, 0F AB BTS, 0F B3 BTR, 0F BB BTC, 0F BA imm8)
    // -----------------------------------------------------------------------
    case 0xA3:
    case 0xAB:
    case 0xB3:
    case 0xBB:
    case 0xBA: {
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      CSM_BOOL IsImm = (Op2 == 0xBAu);
      CSM_U8 BtKind;
      CSM_S64 BitOff;
      if (IsImm) {
        if (Mrm.RawReg < 4u) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
        BtKind = (CSM_U8)(Mrm.RawReg - 4u);  // 0=BT, 1=BTS, 2=BTR, 3=BTC
        CSM_U8 Imm8;
        if (!Fetch8(M, CurRip, &Imm8)) return CSM_FALSE;
        BitOff = (CSM_S64)(Imm8 & (OpSize * 8u - 1u));
      } else {
        BtKind = (Op2 == 0xA3u) ? 0u : (Op2 == 0xABu) ? 1u : (Op2 == 0xB3u) ? 2u : 3u;
        BitOff = SignExtend(GetGpr(Cpu, Mrm.Reg, OpSize, HasRex), OpSize);
      }

      if (!Mrm.IsMem) {
        CSM_U32 Bits = OpSize * 8u;
        CSM_U32 B = (CSM_U32)((CSM_U64)BitOff & (Bits - 1u));
        CSM_U64 Val = GetGpr(Cpu, Mrm.Rm, OpSize, HasRex);
        CSM_U64 Bit = (Val >> B) & 1ULL;
        Cpu->Rflags = (Cpu->Rflags & ~X86_FLAG_CF) | (Bit ? X86_FLAG_CF : 0ULL);
        if (BtKind == 1u) Val |= (1ULL << B);
        else if (BtKind == 2u) Val &= ~(1ULL << B);
        else if (BtKind == 3u) Val ^= (1ULL << B);
        if (BtKind != 0u) SetGpr(Cpu, Mrm.Rm, OpSize, HasRex, Val);
      } else {
        CSM_U64 Ea = ResolveEa(&Mrm, *CurRip, AddrSize);
        CSM_S64 ByteOff = (BitOff < 0) ? ((BitOff - 7) / 8) : (BitOff / 8);
        CSM_U32 BitInByte = (CSM_U32)(BitOff - ByteOff * 8);
        CSM_U64 Addr = (Ea + (CSM_U64)ByteOff) & SizeMask(AddrSize);
        CSM_U8 *Hp = NULL; CSM_U64 Phys = 0ULL; CSM_BOOL Faulted = CSM_FALSE;
        if (Lock && BtKind != 0u && AtomicResolveRam(M, Mrm.Seg, Addr, 1u, &Hp, &Phys, &Faulted)) {
          CSM_U8 Mask = (CSM_U8)(1u << BitInByte);
          CSM_U8 Old;
          if (BtKind == 1u)      Old = __atomic_fetch_or((volatile CSM_U8 *)Hp, Mask, __ATOMIC_ACQ_REL);
          else if (BtKind == 2u) Old = __atomic_fetch_and((volatile CSM_U8 *)Hp, (CSM_U8)~Mask, __ATOMIC_ACQ_REL);
          else                   Old = __atomic_fetch_xor((volatile CSM_U8 *)Hp, Mask, __ATOMIC_ACQ_REL);
          CsmSmcNotifyWrite(M, Phys, 1u);
          CSM_U64 Bit = ((CSM_U64)Old >> BitInByte) & 1ULL;
          Cpu->Rflags = (Cpu->Rflags & ~X86_FLAG_CF) | (Bit ? X86_FLAG_CF : 0ULL);
          return CSM_TRUE;
        }
        if (Faulted) return CSM_FALSE;
        CSM_U64 ByteVal;
        if (!MemReadVal(M, Mrm.Seg, Addr, 1, &ByteVal)) return CSM_FALSE;
        CSM_U64 Bit = (ByteVal >> BitInByte) & 1ULL;
        Cpu->Rflags = (Cpu->Rflags & ~X86_FLAG_CF) | (Bit ? X86_FLAG_CF : 0ULL);
        if (BtKind != 0u) {
          if (BtKind == 1u) ByteVal |= (1ULL << BitInByte);
          else if (BtKind == 2u) ByteVal &= ~(1ULL << BitInByte);
          else ByteVal ^= (1ULL << BitInByte);
          if (!MemWriteVal(M, Mrm.Seg, Addr, 1, ByteVal)) return CSM_FALSE;
        }
      }
      return CSM_TRUE;
    }

    // -----------------------------------------------------------------------
    // SHLD (0F A4/A5) & SHRD (0F AC/AD)
    // -----------------------------------------------------------------------
    case 0xA4:
    case 0xA5:
    case 0xAC:
    case 0xAD: {
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      CSM_U32 RawCnt;
      if (Op2 == 0xA4u || Op2 == 0xACu) {
        CSM_U8 Imm8;
        if (!Fetch8(M, CurRip, &Imm8)) return CSM_FALSE;
        RawCnt = Imm8;
      } else {
        RawCnt = (CSM_U32)(Cpu->Regs[X86_RCX] & 0xFFu);
      }

      CSM_U64 Dst;
      if (!ReadRm(M, &Mrm, *CurRip, AddrSize, OpSize, HasRex, &Dst)) return CSM_FALSE;
      CSM_U64 Src = GetGpr(Cpu, Mrm.Reg, OpSize, HasRex);
      CSM_U32 Bits = OpSize * 8u;
      CSM_U64 Mask = SizeMask(OpSize);
      CSM_U32 Cnt = RawCnt & ((OpSize == 8u) ? 0x3Fu : 0x1Fu);
      if (Cnt == 0) {
        return CSM_TRUE;
      }

      CSM_U64 Res, Cf;
      CSM_BOOL IsLeft = (Op2 == 0xA4u || Op2 == 0xA5u);
      if (IsLeft) {
        if (Cnt <= Bits) {
          Cf = (Dst >> (Bits - Cnt)) & 1ULL;
          Res = (Cnt == Bits) ? Src : (((Dst << Cnt) | (Src >> (Bits - Cnt))) & Mask);
        } else {
          CSM_U32 C2 = Cnt - Bits;
          Cf = (Src >> (Bits - C2)) & 1ULL;
          Res = ((Src << C2) | (Dst >> (Bits - C2))) & Mask;
        }
      } else {
        if (Cnt <= Bits) {
          Cf = (Dst >> (Cnt - 1u)) & 1ULL;
          Res = (Cnt == Bits) ? Src : (((Dst >> Cnt) | (Src << (Bits - Cnt))) & Mask);
        } else {
          CSM_U32 C2 = Cnt - Bits;
          Cf = (Src >> (C2 - 1u)) & 1ULL;
          Res = ((Src >> C2) | (Dst << (Bits - C2))) & Mask;
        }
      }

      if (!WriteRm(M, &Mrm, *CurRip, AddrSize, OpSize, HasRex, Res)) return CSM_FALSE;
      Cpu->Rflags = (Cpu->Rflags & ~(X86_FLAG_CF | X86_FLAG_AF)) | (Cf ? X86_FLAG_CF : 0ULL);
      SetFlagsZSP(Cpu, Res, OpSize);
      if (Cnt == 1u) {
        CSM_U64 Of = ((Res ^ Dst) >> (Bits - 1u)) & 1ULL;
        Cpu->Rflags = (Cpu->Rflags & ~X86_FLAG_OF) | (Of ? X86_FLAG_OF : 0ULL);
      }
      return CSM_TRUE;
    }

    // -----------------------------------------------------------------------
    // Group 15 (0F AE): FXSAVE/FXRSTOR/LDMXCSR/STMXCSR/FENCES/CLFLUSH/FSGSBASE
    // -----------------------------------------------------------------------
    case 0xAE: {
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      if (!Mrm.IsMem) {
        if (Rep == 0xF3u && Is64 && Mrm.RawReg <= 3u) {  // RDFSBASE/RDGSBASE/WRFSBASE/WRGSBASE
          CSM_U32 Sz = RexW ? 8u : 4u;
          switch (Mrm.RawReg) {
            case 0: SetGpr(Cpu, Mrm.Rm, Sz, CSM_TRUE, Cpu->Seg[X86_SEG_FS].Base); return CSM_TRUE;
            case 1: SetGpr(Cpu, Mrm.Rm, Sz, CSM_TRUE, Cpu->Seg[X86_SEG_GS].Base); return CSM_TRUE;
            case 2: Cpu->Seg[X86_SEG_FS].Base = GetGpr(Cpu, Mrm.Rm, Sz, CSM_TRUE); return CSM_TRUE;
            case 3: Cpu->Seg[X86_SEG_GS].Base = GetGpr(Cpu, Mrm.Rm, Sz, CSM_TRUE); return CSM_TRUE;
          }
        }
        if (Mrm.RawReg >= 5u) {  // LFENCE / MFENCE / SFENCE
          return CSM_TRUE;
        }
        CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
        return CSM_FALSE;
      }

      CSM_U64 Ea = ResolveEa(&Mrm, *CurRip, AddrSize);
      switch (Mrm.RawReg) {
        case 0:  // FXSAVE
          return CsmExecFxsave(M, Mrm.Seg, Ea, Is64 && RexW);
        case 1:  // FXRSTOR
          return CsmExecFxrstor(M, Mrm.Seg, Ea, Is64 && RexW);
        case 2: {  // LDMXCSR
          if ((Cpu->Cr0 & X86_CR0_TS) != 0) { CsmRaiseException(M, X86_EXC_NM, CSM_FALSE, 0); return CSM_FALSE; }
          CSM_U64 Val;
          if (!MemReadVal(M, Mrm.Seg, Ea, 4, &Val)) return CSM_FALSE;
          if ((Val & ~0xFFFFULL) != 0) { CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0); return CSM_FALSE; }
          Cpu->Mxcsr = (CSM_U32)Val;
          return CSM_TRUE;
        }
        case 3:  // STMXCSR
          if ((Cpu->Cr0 & X86_CR0_TS) != 0) { CsmRaiseException(M, X86_EXC_NM, CSM_FALSE, 0); return CSM_FALSE; }
          return MemWriteVal(M, Mrm.Seg, Ea, 4, Cpu->Mxcsr);
        case 4:    // XSAVE
        case 6: {  // XSAVEOPT
          if (!CsmExecFxsave(M, Mrm.Seg, Ea, Is64 && RexW)) return CSM_FALSE;
          CSM_U8 Hdr[64];
          CsmZeroMem(Hdr, sizeof(Hdr));
          CsmWriteLe64(Hdr, Cpu->Xcr0 & (((CSM_U64)(CSM_U32)Cpu->Regs[X86_RDX] << 32) | (CSM_U32)Cpu->Regs[X86_RAX]));
          return CsmMemWrite(M, Mrm.Seg, Ea + 512ULL, 64, Hdr);
        }
        case 5: {  // XRSTOR
          CSM_U8 Hdr[8];
          if (!CsmMemRead(M, Mrm.Seg, Ea + 512ULL, 8, Hdr)) return CSM_FALSE;
          CSM_U64 Bv = CsmReadLe64(Hdr);
          if ((Bv & 3ULL) != 0) {
            return CsmExecFxrstor(M, Mrm.Seg, Ea, Is64 && RexW);
          }
          return CSM_TRUE;
        }
        case 7:  // CLFLUSH / CLFLUSHOPT
          return CSM_TRUE;
        default:
          CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
          return CSM_FALSE;
      }
    }

    // -----------------------------------------------------------------------
    // IMUL r, r/m (0F AF)
    // -----------------------------------------------------------------------
    case 0xAF: {
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      CSM_U64 Src;
      if (!ReadRm(M, &Mrm, *CurRip, AddrSize, OpSize, HasRex, &Src)) return CSM_FALSE;
      CSM_S64 A = SignExtend(GetGpr(Cpu, Mrm.Reg, OpSize, HasRex), OpSize);
      CSM_S64 B = SignExtend(Src, OpSize);
      CSM_BOOL Ov;
      CSM_U64 Res;
      if (OpSize == 8u) {
        CSM_U64 Hi, Lo;
        MulS64x64(A, B, &Hi, &Lo);
        Res = Lo;
        Ov = (Hi != ((Lo & 0x8000000000000000ULL) ? ~0ULL : 0ULL));
      } else {
        CSM_S64 Prod = A * B;
        Res = (CSM_U64)Prod & SizeMask(OpSize);
        Ov = (Prod != SignExtend(Res, OpSize));
      }
      SetGpr(Cpu, Mrm.Reg, OpSize, HasRex, Res);
      if (Ov) Cpu->Rflags |= (X86_FLAG_CF | X86_FLAG_OF);
      else    Cpu->Rflags &= ~(X86_FLAG_CF | X86_FLAG_OF);
      return CSM_TRUE;
    }

    // -----------------------------------------------------------------------
    // CMPXCHG (0F B0/B1)
    // -----------------------------------------------------------------------
    case 0xB0:
    case 0xB1: {
      CSM_U32 Sz = (Op2 == 0xB0u) ? 1u : OpSize;
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      if (Lock && Mrm.IsMem) {
        CSM_U8 *Hp = NULL; CSM_U64 Phys = 0ULL; CSM_BOOL Faulted = CSM_FALSE;
        if (AtomicResolveRam(M, Mrm.Seg, ResolveEa(&Mrm, *CurRip, AddrSize), Sz, &Hp, &Phys, &Faulted)) {
          CSM_U64 Acc = GetGpr(Cpu, X86_RAX, Sz, HasRex);
          CSM_U64 Src = GetGpr(Cpu, Mrm.Reg, Sz, HasRex);
          CSM_U64 Obs = Acc;
          CSM_BOOL Swapped = AtomicCasVal(Hp, Sz, &Obs, Src);
          DoAlu(Cpu, 7u, Acc, Obs, Sz);
          if (Swapped) {
            CsmSmcNotifyWrite(M, Phys, Sz);
          } else {
            SetGpr(Cpu, X86_RAX, Sz, HasRex, Obs);
          }
          return CSM_TRUE;
        }
        if (Faulted) return CSM_FALSE;
      }
      CSM_U64 Dst;
      if (!ReadRm(M, &Mrm, *CurRip, AddrSize, Sz, HasRex, &Dst)) return CSM_FALSE;
      CSM_U64 Acc = GetGpr(Cpu, X86_RAX, Sz, HasRex);
      DoAlu(Cpu, 7u, Acc, Dst, Sz);  // Sets all flags as CMP Acc, Dst
      if (Acc == Dst) {
        CSM_U64 Src = GetGpr(Cpu, Mrm.Reg, Sz, HasRex);
        return WriteRm(M, &Mrm, *CurRip, AddrSize, Sz, HasRex, Src);
      } else {
        SetGpr(Cpu, X86_RAX, Sz, HasRex, Dst);
        return CSM_TRUE;
      }
    }

    // -----------------------------------------------------------------------
    // LSS (0F B2), LFS (0F B4), LGS (0F B5)
    // -----------------------------------------------------------------------
    case 0xB2:
    case 0xB4:
    case 0xB5: {
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      if (!Mrm.IsMem) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      CSM_U64 Ea = ResolveEa(&Mrm, *CurRip, AddrSize);
      CSM_U64 Off, Sel;
      if (!MemReadVal(M, Mrm.Seg, Ea, OpSize, &Off)) return CSM_FALSE;
      if (!MemReadVal(M, Mrm.Seg, (Ea + OpSize) & SizeMask(AddrSize), 2, &Sel)) return CSM_FALSE;
      X86_SEG_ID TargetSeg = (Op2 == 0xB2u) ? X86_SEG_SS : (Op2 == 0xB4u) ? X86_SEG_FS : X86_SEG_GS;
      if (!CsmLoadSegment(M, TargetSeg, (CSM_U16)Sel)) return CSM_FALSE;
      SetGpr(Cpu, Mrm.Reg, OpSize, HasRex, Off);
      if (TargetSeg == X86_SEG_SS) Cpu->InhibitIrq = 1;
      return CSM_TRUE;
    }

    // -----------------------------------------------------------------------
    // MOVZX (0F B6/B7) & MOVSX (0F BE/BF)
    // -----------------------------------------------------------------------
    case 0xB6:
    case 0xB7:
    case 0xBE:
    case 0xBF: {
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      CSM_U32 SrcSize = (Op2 == 0xB6u || Op2 == 0xBEu) ? 1u : 2u;
      CSM_U64 Val;
      if (!ReadRm(M, &Mrm, *CurRip, AddrSize, SrcSize, HasRex, &Val)) return CSM_FALSE;
      if (Op2 == 0xBEu || Op2 == 0xBFu) {
        Val = (CSM_U64)SignExtend(Val, SrcSize);
      }
      SetGpr(Cpu, Mrm.Reg, OpSize, HasRex, Val);
      return CSM_TRUE;
    }

    // -----------------------------------------------------------------------
    // POPCNT (F3 0F B8)
    // -----------------------------------------------------------------------
    case 0xB8: {
      if (Rep != 0xF3u) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      CSM_U64 Val;
      if (!ReadRm(M, &Mrm, *CurRip, AddrSize, OpSize, HasRex, &Val)) return CSM_FALSE;
      Val &= SizeMask(OpSize);
      CSM_U32 Cnt = 0;
      CSM_U64 T = Val;
      while (T != 0) {
        T &= (T - 1ULL);
        Cnt++;
      }
      SetGpr(Cpu, Mrm.Reg, OpSize, HasRex, Cnt);
      Cpu->Rflags &= ~(X86_FLAG_CF | X86_FLAG_OF | X86_FLAG_SF | X86_FLAG_AF | X86_FLAG_PF | X86_FLAG_ZF);
      if (Val == 0) Cpu->Rflags |= X86_FLAG_ZF;
      return CSM_TRUE;
    }

    // -----------------------------------------------------------------------
    // BSF / TZCNT (0F BC) & BSR / LZCNT (0F BD)
    // -----------------------------------------------------------------------
    case 0xBC:
    case 0xBD: {
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      CSM_U64 Val;
      if (!ReadRm(M, &Mrm, *CurRip, AddrSize, OpSize, HasRex, &Val)) return CSM_FALSE;
      Val &= SizeMask(OpSize);
      CSM_U32 Bits = OpSize * 8u;
      CSM_BOOL IsScanFwd = (Op2 == 0xBCu);

      if (Rep == 0xF3u) {  // TZCNT / LZCNT
        CSM_U32 Res;
        if (Val == 0) {
          Res = Bits;
          Cpu->Rflags = (Cpu->Rflags & ~X86_FLAG_ZF) | X86_FLAG_CF;
        } else {
          if (IsScanFwd) {
            Res = 0;
            while (((Val >> Res) & 1ULL) == 0) Res++;
          } else {
            Res = 0;
            while (((Val >> (Bits - 1u - Res)) & 1ULL) == 0) Res++;
          }
          Cpu->Rflags &= ~(X86_FLAG_CF | X86_FLAG_ZF);
          if (Res == 0) Cpu->Rflags |= X86_FLAG_ZF;
        }
        SetGpr(Cpu, Mrm.Reg, OpSize, HasRex, Res);
      } else {  // BSF / BSR
        if (Val == 0) {
          Cpu->Rflags |= X86_FLAG_ZF;
        } else {
          CSM_U32 Idx;
          if (IsScanFwd) {
            Idx = 0;
            while (((Val >> Idx) & 1ULL) == 0) Idx++;
          } else {
            Idx = Bits - 1u;
            while (((Val >> Idx) & 1ULL) == 0) Idx--;
          }
          Cpu->Rflags &= ~X86_FLAG_ZF;
          SetGpr(Cpu, Mrm.Reg, OpSize, HasRex, Idx);
        }
      }
      return CSM_TRUE;
    }

    // -----------------------------------------------------------------------
    // XADD (0F C0/C1), MOVNTI (0F C3)
    // -----------------------------------------------------------------------
    case 0xC0:
    case 0xC1: {
      CSM_U32 Sz = (Op2 == 0xC0u) ? 1u : OpSize;
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      if (Lock && Mrm.IsMem) {
        CSM_U8 *Hp = NULL; CSM_U64 Phys = 0ULL; CSM_BOOL Faulted = CSM_FALSE;
        if (AtomicResolveRam(M, Mrm.Seg, ResolveEa(&Mrm, *CurRip, AddrSize), Sz, &Hp, &Phys, &Faulted)) {
          CSM_U64 Src = GetGpr(Cpu, Mrm.Reg, Sz, HasRex);
          CSM_U64 Old = AtomicLoadVal(Hp, Sz);
          for (;;) {
            CSM_U64 Sum = (Old + Src) & SizeMask(Sz);
            if (AtomicCasVal(Hp, Sz, &Old, Sum)) break;
          }
          CsmSmcNotifyWrite(M, Phys, Sz);
          DoAlu(Cpu, 0u, Old, Src, Sz);
          SetGpr(Cpu, Mrm.Reg, Sz, HasRex, Old);
          return CSM_TRUE;
        }
        if (Faulted) return CSM_FALSE;
      }
      CSM_U64 Dst;
      if (!ReadRm(M, &Mrm, *CurRip, AddrSize, Sz, HasRex, &Dst)) return CSM_FALSE;
      CSM_U64 Src = GetGpr(Cpu, Mrm.Reg, Sz, HasRex);
      CSM_U64 Sum = DoAlu(Cpu, 0u, Dst, Src, Sz);
      if (!WriteRm(M, &Mrm, *CurRip, AddrSize, Sz, HasRex, Sum)) return CSM_FALSE;
      SetGpr(Cpu, Mrm.Reg, Sz, HasRex, Dst);
      return CSM_TRUE;
    }

    case 0xC3: {  // MOVNTI m32/64, r32/64
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      if (!Mrm.IsMem) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      CSM_U32 Sz = (Is64 && RexW) ? 8u : 4u;
      return MemWriteVal(M, Mrm.Seg, ResolveEa(&Mrm, *CurRip, AddrSize), Sz,
                         GetGpr(Cpu, Mrm.Reg, Sz, HasRex));
    }

    // -----------------------------------------------------------------------
    // Group 9 (0F C7): CMPXCHG8B, CMPXCHG16B, RDRAND, RDSEED, RDPID
    // -----------------------------------------------------------------------
    case 0xC7: {
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
      if (Mrm.IsMem && Mrm.RawReg == 1u) {
        CSM_U64 Ea = ResolveEa(&Mrm, *CurRip, AddrSize);
        if (Is64 && RexW) {  // CMPXCHG16B m128 (CRITICAL for Win7 x64 ntoskrnl!)
          if ((Ea & 0xFULL) != 0) {
            CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
            return CSM_FALSE;
          }
          CSM_U8 *Hp = NULL; CSM_U64 Phys = 0ULL; CSM_BOOL Faulted = CSM_FALSE;
          if (AtomicResolveRam(M, Mrm.Seg, Ea, 16u, &Hp, &Phys, &Faulted)) {
            unsigned __int128 Exp = ((unsigned __int128)Cpu->Regs[X86_RDX] << 64) | Cpu->Regs[X86_RAX];
            unsigned __int128 Rep128 = ((unsigned __int128)Cpu->Regs[X86_RCX] << 64) | Cpu->Regs[X86_RBX];
            if (__atomic_compare_exchange_n((volatile unsigned __int128 *)Hp, &Exp, Rep128,
                                            CSM_FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
              CsmSmcNotifyWrite(M, Phys, 16u);
              Cpu->Rflags |= X86_FLAG_ZF;
            } else {
              Cpu->Regs[X86_RAX] = (CSM_U64)Exp;
              Cpu->Regs[X86_RDX] = (CSM_U64)(Exp >> 64);
              Cpu->Rflags &= ~X86_FLAG_ZF;
            }
            return CSM_TRUE;
          }
          if (Faulted) return CSM_FALSE;
          CSM_U8 Buf[16];
          if (!CsmMemRead(M, Mrm.Seg, Ea, 16, Buf)) return CSM_FALSE;
          CSM_U64 Lo = CsmReadLe64(Buf);
          CSM_U64 Hi = CsmReadLe64(Buf + 8);
          if (Lo == Cpu->Regs[X86_RAX] && Hi == Cpu->Regs[X86_RDX]) {
            CsmWriteLe64(Buf, Cpu->Regs[X86_RBX]);
            CsmWriteLe64(Buf + 8, Cpu->Regs[X86_RCX]);
            if (!CsmMemWrite(M, Mrm.Seg, Ea, 16, Buf)) return CSM_FALSE;
            Cpu->Rflags |= X86_FLAG_ZF;
          } else {
            Cpu->Regs[X86_RAX] = Lo;
            Cpu->Regs[X86_RDX] = Hi;
            Cpu->Rflags &= ~X86_FLAG_ZF;
          }
          return CSM_TRUE;
        } else {  // CMPXCHG8B m64
          CSM_U8 *Hp = NULL; CSM_U64 Phys = 0ULL; CSM_BOOL Faulted = CSM_FALSE;
          if (AtomicResolveRam(M, Mrm.Seg, Ea, 8u, &Hp, &Phys, &Faulted)) {
            CSM_U64 Exp = ((CSM_U64)(CSM_U32)Cpu->Regs[X86_RDX] << 32) | (CSM_U32)Cpu->Regs[X86_RAX];
            CSM_U64 Repl = ((CSM_U64)(CSM_U32)Cpu->Regs[X86_RCX] << 32) | (CSM_U32)Cpu->Regs[X86_RBX];
            if (AtomicCasVal(Hp, 8u, &Exp, Repl)) {
              CsmSmcNotifyWrite(M, Phys, 8u);
              Cpu->Rflags |= X86_FLAG_ZF;
            } else {
              Cpu->Regs[X86_RAX] = (CSM_U32)Exp;
              Cpu->Regs[X86_RDX] = (CSM_U32)(Exp >> 32);
              Cpu->Rflags &= ~X86_FLAG_ZF;
            }
            return CSM_TRUE;
          }
          if (Faulted) return CSM_FALSE;
          CSM_U64 MemVal;
          if (!MemReadVal(M, Mrm.Seg, Ea, 8, &MemVal)) return CSM_FALSE;
          CSM_U64 Expected = ((CSM_U64)(CSM_U32)Cpu->Regs[X86_RDX] << 32) | (CSM_U32)Cpu->Regs[X86_RAX];
          if (MemVal == Expected) {
            CSM_U64 Repl = ((CSM_U64)(CSM_U32)Cpu->Regs[X86_RCX] << 32) | (CSM_U32)Cpu->Regs[X86_RBX];
            if (!MemWriteVal(M, Mrm.Seg, Ea, 8, Repl)) return CSM_FALSE;
            Cpu->Rflags |= X86_FLAG_ZF;
          } else {
            Cpu->Regs[X86_RAX] = (CSM_U32)MemVal;
            Cpu->Regs[X86_RDX] = (CSM_U32)(MemVal >> 32);
            Cpu->Rflags &= ~X86_FLAG_ZF;
          }
          return CSM_TRUE;
        }
      }
      if (!Mrm.IsMem && (Mrm.RawReg == 6u || Mrm.RawReg == 7u)) {
        if (Mrm.RawReg == 7u && Rep == 0xF3u) {  // RDPID
          SetGpr(Cpu, Mrm.Rm, Is64 ? 8u : 4u, HasRex, (CSM_U32)Cpu->MsrTscAux);
          return CSM_TRUE;
        }
        // RDRAND / RDSEED: deterministic high-entropy splitmix64 PRNG seeded from TSC & InsnCount
        CSM_U64 S = CsmReadTsc(M) ^ (Cpu->InsnCount * 0x9E3779B97F4A7C15ULL) ^ 0xD1B54A32D192ED03ULL;
        S = (S ^ (S >> 30)) * 0xBF58476D1CE4E5B9ULL;
        S = (S ^ (S >> 27)) * 0x94D049BB133111EBULL;
        S ^= (S >> 31);
        SetGpr(Cpu, Mrm.Rm, OpSize, HasRex, S);
        Cpu->Rflags = (Cpu->Rflags & ~(X86_FLAG_OF | X86_FLAG_SF | X86_FLAG_ZF | X86_FLAG_AF | X86_FLAG_PF)) | X86_FLAG_CF;
        return CSM_TRUE;
      }
      CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
      return CSM_FALSE;
    }

    // -----------------------------------------------------------------------
    // BSWAP r32/r64 (0F C8..CF)
    // -----------------------------------------------------------------------
    case 0xC8: case 0xC9: case 0xCA: case 0xCB:
    case 0xCC: case 0xCD: case 0xCE: case 0xCF: {
      CSM_U8 Reg = (CSM_U8)((Op2 - 0xC8u) | ((Rex & 1u) ? 8u : 0u));
      if (OpSize == 2u) {
        SetGpr(Cpu, Reg, 2, HasRex, 0);  // Undefined on Intel; hardware clears 16-bit reg
      } else if (OpSize == 4u) {
        CSM_U32 V = (CSM_U32)Cpu->Regs[Reg];
        CSM_U32 S = ((V & 0x000000FFu) << 24) | ((V & 0x0000FF00u) << 8) |
                    ((V & 0x00FF0000u) >> 8)  | ((V & 0xFF000000u) >> 24);
        Cpu->Regs[Reg] = (CSM_U64)S;
      } else {
        CSM_U64 V = Cpu->Regs[Reg];
        CSM_U64 S = ((V & 0x00000000000000FFULL) << 56) | ((V & 0x000000000000FF00ULL) << 40) |
                    ((V & 0x0000000000FF0000ULL) << 24) | ((V & 0x00000000FF000000ULL) << 8)  |
                    ((V & 0x000000FF00000000ULL) >> 8)  | ((V & 0x0000FF0000000000ULL) >> 24) |
                    ((V & 0x00FF000000000000ULL) >> 40) | ((V & 0xFF00000000000000ULL) >> 56);
        Cpu->Regs[Reg] = S;
      }
      return CSM_TRUE;
    }

    default:
      CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
      return CSM_FALSE;
  }
}

// ---------------------------------------------------------------------------
// Public API: CsmCpuStepOne
// ---------------------------------------------------------------------------

CSM_BOOL CsmCpuStepOne(CSM_MACHINE *M) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);

  if (!M->Running) {
    return CSM_FALSE;
  }
  if (Cpu->Halted) {
    return CSM_TRUE;
  }

  // Deliver any latched exception before starting a new instruction
  if (Cpu->ExcPending) {
    CsmDeliverPendingException(M);
    return CSM_TRUE;
  }

  // Clear 1-instruction IRQ shadow at start; STI / MOV SS / POP SS / LSS sets it to 1 for next step
  Cpu->InhibitIrq = 0;

  CSM_U64 StartRip = Cpu->Rip;
  CSM_U64 CurRip = StartRip;
  CSM_BOOL Is64   = (Cpu->ModeFlags & CSM_MODE_CS64) != 0;
  CSM_BOOL Is32   = (Cpu->ModeFlags & CSM_MODE_CS32) != 0;
  CSM_BOOL IsPe   = (Cpu->ModeFlags & CSM_MODE_PE) != 0;
  CSM_BOOL IsSs32 = (Cpu->ModeFlags & CSM_MODE_SS32) != 0;

  // 1. Prefix Decoding
  CSM_BOOL Lock = CSM_FALSE;
  CSM_BOOL Has66 = CSM_FALSE;
  CSM_BOOL Has67 = CSM_FALSE;
  CSM_U8   Rep = 0;
  CSM_U8   Rex = 0;
  X86_SEG_ID SegOvr = CSM_SEG_NONE;
  CSM_U8   Op = 0;

  for (;;) {
    if ((CurRip - StartRip) >= CSM_MAX_INSN_LEN) {
      CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
      goto Finish;
    }
    if (!Fetch8(M, &CurRip, &Op)) {
      goto Finish;
    }
    if (Op == 0xF0u)      { Lock = CSM_TRUE; Rex = 0; continue; }
    if (Op == 0xF2u)      { Rep = 0xF2u; Rex = 0; continue; }
    if (Op == 0xF3u)      { Rep = 0xF3u; Rex = 0; continue; }
    if (Op == 0x66u)      { Has66 = CSM_TRUE; Rex = 0; continue; }
    if (Op == 0x67u)      { Has67 = CSM_TRUE; Rex = 0; continue; }
    if (Op == 0x26u)      { SegOvr = X86_SEG_ES; Rex = 0; continue; }
    if (Op == 0x2Eu)      { SegOvr = X86_SEG_CS; Rex = 0; continue; }
    if (Op == 0x36u)      { SegOvr = X86_SEG_SS; Rex = 0; continue; }
    if (Op == 0x3Eu)      { SegOvr = X86_SEG_DS; Rex = 0; continue; }
    if (Op == 0x64u)      { SegOvr = X86_SEG_FS; Rex = 0; continue; }
    if (Op == 0x65u)      { SegOvr = X86_SEG_GS; Rex = 0; continue; }
    if (Is64 && (Op & 0xF0u) == 0x40u) { Rex = Op; continue; }
    break;
  }

  CSM_BOOL HasRex = (Rex != 0);
  CSM_BOOL RexW = (Rex & 8u) != 0;

  // Compute effective operand size, address size, and stack sizes
  CSM_U32 OpSize;
  CSM_U32 AddrSize;
  if (Is64) {
    OpSize   = RexW ? 8u : (Has66 ? 2u : 4u);
    AddrSize = Has67 ? 4u : 8u;
  } else if (Is32) {
    OpSize   = Has66 ? 2u : 4u;
    AddrSize = Has67 ? 2u : 4u;
  } else {
    OpSize   = Has66 ? 4u : 2u;
    AddrSize = Has67 ? 4u : 2u;
  }
  CSM_U32 StackOpSize   = Is64 ? ((Has66 && !RexW) ? 2u : 8u) : OpSize;
  CSM_U32 StackAddrSize = Is64 ? 8u : (IsSs32 ? 4u : 2u);

  CSM_BOOL RipUpdated = CSM_FALSE;
  Cpu->InsnCount++;

  // 2. Primary 1-Byte Opcode Dispatch (0x00..0xFF)
  switch (Op) {
    // -----------------------------------------------------------------------
    // 2-Byte Opcode Escape (0x0F)
    // -----------------------------------------------------------------------
    case 0x0F:
      Exec0FOpcode(M, StartRip, &CurRip, Rex, HasRex, Has66, Rep, Lock,
                   SegOvr, OpSize, AddrSize, &RipUpdated);
      break;

    // -----------------------------------------------------------------------
    // x87 Floating-Point Escape (0xD8..0xDF)
    // -----------------------------------------------------------------------
    case 0xD8: case 0xD9: case 0xDA: case 0xDB:
    case 0xDC: case 0xDD: case 0xDE: case 0xDF:
      CsmExecX87(M, Op, StartRip, &CurRip, SegOvr, AddrSize, Rex);
      break;

    // -----------------------------------------------------------------------
    // Core ALU: ADD(00), OR(08), ADC(10), SBB(18), AND(20), SUB(28), XOR(30), CMP(38)
    // -----------------------------------------------------------------------
    case 0x00: case 0x08: case 0x10: case 0x18: case 0x20: case 0x28: case 0x30: case 0x38:
    case 0x01: case 0x09: case 0x11: case 0x19: case 0x21: case 0x29: case 0x31: case 0x39: {
      CSM_U8 AluOp = (Op >> 3) & 7u;
      CSM_U32 Sz = (Op & 1u) ? OpSize : 1u;
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      CSM_U64 Src = GetGpr(Cpu, Mrm.Reg, Sz, HasRex);
      if (Lock && Mrm.IsMem && AluOp != 7u) {
        CSM_U8 *Hp = NULL; CSM_U64 Phys = 0ULL; CSM_BOOL Faulted = CSM_FALSE;
        if (AtomicResolveRam(M, Mrm.Seg, ResolveEa(&Mrm, CurRip, AddrSize), Sz, &Hp, &Phys, &Faulted)) {
          CSM_U64 Cf = (Cpu->Rflags & X86_FLAG_CF) ? 1ULL : 0ULL;
          CSM_U64 Old = AtomicLoadVal(Hp, Sz);
          for (;;) {
            CSM_U64 Res = Old;
            switch (AluOp) {
              case 0u: Res = Old + Src; break;
              case 1u: Res = Old | Src; break;
              case 2u: Res = Old + Src + Cf; break;
              case 3u: Res = Old - Src - Cf; break;
              case 4u: Res = Old & Src; break;
              case 5u: Res = Old - Src; break;
              default: Res = Old ^ Src; break;
            }
            if (AtomicCasVal(Hp, Sz, &Old, Res & SizeMask(Sz))) break;
          }
          CsmSmcNotifyWrite(M, Phys, Sz);
          DoAlu(Cpu, AluOp, Old, Src, Sz);
          break;
        }
        if (Faulted) break;
      }
      CSM_U64 Dst;
      if (!ReadRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, &Dst)) break;
      CSM_U64 Res = DoAlu(Cpu, AluOp, Dst, Src, Sz);
      if (AluOp != 7u) {
        WriteRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, Res);
      }
      break;
    }

    case 0x02: case 0x0A: case 0x12: case 0x1A: case 0x22: case 0x2A: case 0x32: case 0x3A:
    case 0x03: case 0x0B: case 0x13: case 0x1B: case 0x23: case 0x2B: case 0x33: case 0x3B: {
      CSM_U8 AluOp = (Op >> 3) & 7u;
      CSM_U32 Sz = (Op & 1u) ? OpSize : 1u;
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      CSM_U64 Src;
      if (!ReadRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, &Src)) break;
      CSM_U64 Dst = GetGpr(Cpu, Mrm.Reg, Sz, HasRex);
      CSM_U64 Res = DoAlu(Cpu, AluOp, Dst, Src, Sz);
      if (AluOp != 7u) {
        SetGpr(Cpu, Mrm.Reg, Sz, HasRex, Res);
      }
      break;
    }

    case 0x04: case 0x0C: case 0x14: case 0x1C: case 0x24: case 0x2C: case 0x34: case 0x3C:
    case 0x05: case 0x0D: case 0x15: case 0x1D: case 0x25: case 0x2D: case 0x35: case 0x3D: {
      CSM_U8 AluOp = (Op >> 3) & 7u;
      CSM_U32 Sz = (Op & 1u) ? OpSize : 1u;
      CSM_U64 Imm;
      if (!FetchImm(M, &CurRip, Sz, &Imm)) break;
      CSM_U64 Dst = GetGpr(Cpu, X86_RAX, Sz, HasRex);
      CSM_U64 Res = DoAlu(Cpu, AluOp, Dst, Imm, Sz);
      if (AluOp != 7u) {
        SetGpr(Cpu, X86_RAX, Sz, HasRex, Res);
      }
      break;
    }

    // Group 1 Immediate ALU (80, 81, 82, 83)
    case 0x80:
    case 0x82:
    case 0x81:
    case 0x83: {
      if (Op == 0x82u && Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CSM_U32 Sz = (Op == 0x80u || Op == 0x82u) ? 1u : OpSize;
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      CSM_U64 Imm;
      if (Op == 0x83u) {
        CSM_U8 B8;
        if (!Fetch8(M, &CurRip, &B8)) break;
        Imm = (CSM_U64)(CSM_S64)(CSM_S8)B8;
      } else {
        if (!FetchImm(M, &CurRip, Sz, &Imm)) break;
      }
      if (Lock && Mrm.IsMem && Mrm.RawReg != 7u) {
        CSM_U8 *Hp = NULL; CSM_U64 Phys = 0ULL; CSM_BOOL Faulted = CSM_FALSE;
        if (AtomicResolveRam(M, Mrm.Seg, ResolveEa(&Mrm, CurRip, AddrSize), Sz, &Hp, &Phys, &Faulted)) {
          CSM_U64 Cf = (Cpu->Rflags & X86_FLAG_CF) ? 1ULL : 0ULL;
          CSM_U64 Old = AtomicLoadVal(Hp, Sz);
          for (;;) {
            CSM_U64 Res = Old;
            switch (Mrm.RawReg) {
              case 0u: Res = Old + Imm; break;
              case 1u: Res = Old | Imm; break;
              case 2u: Res = Old + Imm + Cf; break;
              case 3u: Res = Old - Imm - Cf; break;
              case 4u: Res = Old & Imm; break;
              case 5u: Res = Old - Imm; break;
              default: Res = Old ^ Imm; break;
            }
            if (AtomicCasVal(Hp, Sz, &Old, Res & SizeMask(Sz))) break;
          }
          CsmSmcNotifyWrite(M, Phys, Sz);
          DoAlu(Cpu, Mrm.RawReg, Old, Imm, Sz);
          break;
        }
        if (Faulted) break;
      }
      CSM_U64 Dst;
      if (!ReadRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, &Dst)) break;
      CSM_U64 Res = DoAlu(Cpu, Mrm.RawReg, Dst, Imm, Sz);
      if (Mrm.RawReg != 7u) {
        WriteRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, Res);
      }
      break;
    }

    // -----------------------------------------------------------------------
    // Segment PUSH / POP (non-64-bit: 06/07/0E/16/17/1E/1F)
    // -----------------------------------------------------------------------
    case 0x06: case 0x0E: case 0x16: case 0x1E: {
      if (Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      X86_SEG_ID S = (Op == 0x06u) ? X86_SEG_ES : (Op == 0x0Eu) ? X86_SEG_CS :
                     (Op == 0x16u) ? X86_SEG_SS : X86_SEG_DS;
      CsmPush(M, OpSize, Cpu->Seg[S].Selector);
      break;
    }
    case 0x07: case 0x17: case 0x1F: {
      if (Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      X86_SEG_ID S = (Op == 0x07u) ? X86_SEG_ES : (Op == 0x17u) ? X86_SEG_SS : X86_SEG_DS;
      CSM_U64 OldRsp = Cpu->Regs[X86_RSP];
      CSM_U64 Sel;
      if (!CsmPop(M, OpSize, &Sel)) break;
      if (!CsmLoadSegment(M, S, (CSM_U16)Sel)) {
        Cpu->Regs[X86_RSP] = OldRsp;
        break;
      }
      if (S == X86_SEG_SS) Cpu->InhibitIrq = 1;
      break;
    }

    // -----------------------------------------------------------------------
    // BCD / Decimal Adjust (non-64-bit: DAA 27, DAS 2F, AAA 37, AAS 3F, AAM D4, AAD D5, SALC D6)
    // -----------------------------------------------------------------------
    case 0x27: {  // DAA
      if (Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CSM_U8 OldAl = (CSM_U8)Cpu->Regs[X86_RAX];
      CSM_BOOL OldCf = (Cpu->Rflags & X86_FLAG_CF) != 0;
      CSM_BOOL OldAf = (Cpu->Rflags & X86_FLAG_AF) != 0;
      CSM_U8 Al = OldAl;
      CSM_BOOL NewAf = CSM_FALSE;
      CSM_BOOL NewCf = CSM_FALSE;
      if ((Al & 0x0Fu) > 9u || OldAf) {
        CSM_U16 T = (CSM_U16)Al + 6u;
        Al = (CSM_U8)T;
        NewCf = OldCf || (T > 0xFFu);
        NewAf = CSM_TRUE;
      }
      if (OldAl > 0x99u || OldCf) {
        Al = (CSM_U8)(Al + 0x60u);
        NewCf = CSM_TRUE;
      }
      SetReg8(Cpu, X86_RAX, CSM_FALSE, Al);
      Cpu->Rflags &= ~(X86_FLAG_CF | X86_FLAG_AF);
      if (NewCf) Cpu->Rflags |= X86_FLAG_CF;
      if (NewAf) Cpu->Rflags |= X86_FLAG_AF;
      SetFlagsZSP(Cpu, Al, 1);
      break;
    }

    case 0x2F: {  // DAS
      if (Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CSM_U8 OldAl = (CSM_U8)Cpu->Regs[X86_RAX];
      CSM_BOOL OldCf = (Cpu->Rflags & X86_FLAG_CF) != 0;
      CSM_BOOL OldAf = (Cpu->Rflags & X86_FLAG_AF) != 0;
      CSM_U8 Al = OldAl;
      CSM_BOOL NewAf = CSM_FALSE;
      CSM_BOOL NewCf = CSM_FALSE;
      if ((Al & 0x0Fu) > 9u || OldAf) {
        CSM_S32 T = (CSM_S32)Al - 6;
        Al = (CSM_U8)T;
        NewCf = OldCf || (T < 0);
        NewAf = CSM_TRUE;
      }
      if (OldAl > 0x99u || OldCf) {
        Al = (CSM_U8)(Al - 0x60u);
        NewCf = CSM_TRUE;
      }
      SetReg8(Cpu, X86_RAX, CSM_FALSE, Al);
      Cpu->Rflags &= ~(X86_FLAG_CF | X86_FLAG_AF);
      if (NewCf) Cpu->Rflags |= X86_FLAG_CF;
      if (NewAf) Cpu->Rflags |= X86_FLAG_AF;
      SetFlagsZSP(Cpu, Al, 1);
      break;
    }

    case 0x37:    // AAA
    case 0x3F: {  // AAS
      if (Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CSM_U8 Al = (CSM_U8)Cpu->Regs[X86_RAX];
      CSM_U8 Ah = (CSM_U8)(Cpu->Regs[X86_RAX] >> 8);
      if ((Al & 0x0Fu) > 9u || (Cpu->Rflags & X86_FLAG_AF)) {
        CSM_U16 Ax = (CSM_U16)Cpu->Regs[X86_RAX];
        if (Op == 0x37u) { Ax = (CSM_U16)(Ax + 0x0106u); }
        else             { Ax = (CSM_U16)(Ax - 0x0106u); }
        Al = (CSM_U8)(Ax & 0x0Fu);
        Ah = (CSM_U8)(Ax >> 8);
        Cpu->Rflags |= (X86_FLAG_AF | X86_FLAG_CF);
      } else {
        Al &= 0x0Fu;
        Cpu->Rflags &= ~(X86_FLAG_AF | X86_FLAG_CF);
      }
      SetGpr(Cpu, X86_RAX, 2, CSM_FALSE, ((CSM_U64)Ah << 8) | Al);
      break;
    }

    case 0xD4: {  // AAM imm8
      if (Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CSM_U8 Base;
      if (!Fetch8(M, &CurRip, &Base)) break;
      if (Base == 0) { CsmRaiseException(M, X86_EXC_DE, CSM_FALSE, 0); break; }
      CSM_U8 Al = (CSM_U8)Cpu->Regs[X86_RAX];
      CSM_U8 Ah = Al / Base;
      Al = Al % Base;
      SetGpr(Cpu, X86_RAX, 2, CSM_FALSE, ((CSM_U64)Ah << 8) | Al);
      Cpu->Rflags &= ~(X86_FLAG_CF | X86_FLAG_OF | X86_FLAG_AF);
      SetFlagsZSP(Cpu, Al, 1);
      break;
    }

    case 0xD5: {  // AAD imm8
      if (Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CSM_U8 Base;
      if (!Fetch8(M, &CurRip, &Base)) break;
      CSM_U8 Al = (CSM_U8)Cpu->Regs[X86_RAX];
      CSM_U8 Ah = (CSM_U8)(Cpu->Regs[X86_RAX] >> 8);
      CSM_U8 Res = (CSM_U8)(Al + Ah * Base);
      SetGpr(Cpu, X86_RAX, 2, CSM_FALSE, Res);
      Cpu->Rflags &= ~(X86_FLAG_CF | X86_FLAG_OF | X86_FLAG_AF);
      SetFlagsZSP(Cpu, Res, 1);
      break;
    }

    case 0xD6: {  // SALC
      if (Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      SetReg8(Cpu, X86_RAX, CSM_FALSE, (Cpu->Rflags & X86_FLAG_CF) ? 0xFFULL : 0ULL);
      break;
    }

    // -----------------------------------------------------------------------
    // INC / DEC reg (40..4F, non-64-bit)
    // -----------------------------------------------------------------------
    case 0x40: case 0x41: case 0x42: case 0x43:
    case 0x44: case 0x45: case 0x46: case 0x47:
    case 0x48: case 0x49: case 0x4A: case 0x4B:
    case 0x4C: case 0x4D: case 0x4E: case 0x4F: {
      CSM_U8 Reg = Op & 7u;
      CSM_U64 V = GetGpr(Cpu, Reg, OpSize, CSM_FALSE);
      SetGpr(Cpu, Reg, OpSize, CSM_FALSE, DoIncDec(Cpu, (Op >= 0x48u), V, OpSize));
      break;
    }

    // -----------------------------------------------------------------------
    // PUSH / POP GPR (50..5F), PUSH imm (68, 6A), POP r/m (8F /0)
    // -----------------------------------------------------------------------
    case 0x50: case 0x51: case 0x52: case 0x53:
    case 0x54: case 0x55: case 0x56: case 0x57: {
      CSM_U8 Reg = (CSM_U8)((Op - 0x50u) | ((Rex & 1u) ? 8u : 0u));
      CsmPush(M, StackOpSize, GetGpr(Cpu, Reg, StackOpSize, HasRex));
      break;
    }

    case 0x58: case 0x59: case 0x5A: case 0x5B:
    case 0x5C: case 0x5D: case 0x5E: case 0x5F: {
      CSM_U8 Reg = (CSM_U8)((Op - 0x58u) | ((Rex & 1u) ? 8u : 0u));
      CSM_U64 Val;
      if (CsmPop(M, StackOpSize, &Val)) {
        SetGpr(Cpu, Reg, StackOpSize, HasRex, Val);
      }
      break;
    }

    case 0x68: {  // PUSH imm16/imm32
      CSM_U64 Imm;
      if (!FetchImm(M, &CurRip, StackOpSize, &Imm)) break;
      CsmPush(M, StackOpSize, Imm);
      break;
    }

    case 0x6A: {  // PUSH imm8 (sign-extended)
      CSM_U8 B8;
      if (!Fetch8(M, &CurRip, &B8)) break;
      CsmPush(M, StackOpSize, (CSM_U64)(CSM_S64)(CSM_S8)B8);
      break;
    }

    case 0x8F: {  // POP r/m (Group 1A: /0)
      // Validate ModR/M first (#UD before stack access), then pop, then compute EA with NEW RSP!
      CSM_U64 ModRmRip = CurRip;
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      if (Mrm.RawReg != 0u) {
        CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
        break;
      }
      CSM_U64 OldRsp = Cpu->Regs[X86_RSP];
      CSM_U64 Val;
      if (!CsmPop(M, StackOpSize, &Val)) break;
      if (Mrm.IsMem) {
        // Re-decode EA using post-pop RSP (handles POP [RSP+disp] per Intel SDM!)
        CSM_U64 TmpRip = ModRmRip;
        if (!DecodeModRm(M, &TmpRip, AddrSize, Rex, SegOvr, &Mrm)) {
          Cpu->Regs[X86_RSP] = OldRsp;
          break;
        }
      }
      if (!WriteRm(M, &Mrm, CurRip, AddrSize, StackOpSize, HasRex, Val)) {
        Cpu->Regs[X86_RSP] = OldRsp;
      }
      break;
    }

    // -----------------------------------------------------------------------
    // PUSHA (60) / POPA (61) / BOUND (62) / ARPL or MOVSXD (63)
    // -----------------------------------------------------------------------
    case 0x60: {  // PUSHA
      if (Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CSM_U64 OldRsp = Cpu->Regs[X86_RSP];
      CSM_U64 OrigSp = GetGpr(Cpu, X86_RSP, OpSize, CSM_FALSE);
      CSM_U8 Order[8] = { X86_RAX, X86_RCX, X86_RDX, X86_RBX, X86_RSP, X86_RBP, X86_RSI, X86_RDI };
      for (int I = 0; I < 8; I++) {
        CSM_U64 V = (I == 4) ? OrigSp : GetGpr(Cpu, Order[I], OpSize, CSM_FALSE);
        if (!CsmPush(M, OpSize, V)) {
          Cpu->Regs[X86_RSP] = OldRsp;
          break;
        }
      }
      break;
    }

    case 0x61: {  // POPA
      if (Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CSM_U64 OldRsp = Cpu->Regs[X86_RSP];
      CSM_U64 Vals[8];
      CSM_BOOL Ok = CSM_TRUE;
      for (int I = 0; I < 8; I++) {
        if (!CsmPop(M, OpSize, &Vals[I])) {
          Cpu->Regs[X86_RSP] = OldRsp;
          Ok = CSM_FALSE;
          break;
        }
      }
      if (Ok) {
        SetGpr(Cpu, X86_RDI, OpSize, CSM_FALSE, Vals[0]);
        SetGpr(Cpu, X86_RSI, OpSize, CSM_FALSE, Vals[1]);
        SetGpr(Cpu, X86_RBP, OpSize, CSM_FALSE, Vals[2]);
        // Vals[3] (SP) discarded
        SetGpr(Cpu, X86_RBX, OpSize, CSM_FALSE, Vals[4]);
        SetGpr(Cpu, X86_RDX, OpSize, CSM_FALSE, Vals[5]);
        SetGpr(Cpu, X86_RCX, OpSize, CSM_FALSE, Vals[6]);
        SetGpr(Cpu, X86_RAX, OpSize, CSM_FALSE, Vals[7]);
      }
      break;
    }

    case 0x62: {  // BOUND
      if (Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      if (!Mrm.IsMem) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CSM_U64 Ea = ResolveEa(&Mrm, CurRip, AddrSize);
      CSM_U64 Lo, Hi;
      if (!MemReadVal(M, Mrm.Seg, Ea, OpSize, &Lo)) break;
      if (!MemReadVal(M, Mrm.Seg, (Ea + OpSize) & SizeMask(AddrSize), OpSize, &Hi)) break;
      CSM_S64 Idx = SignExtend(GetGpr(Cpu, Mrm.Reg, OpSize, CSM_FALSE), OpSize);
      if (Idx < SignExtend(Lo, OpSize) || Idx > SignExtend(Hi, OpSize)) {
        CsmRaiseException(M, X86_EXC_BR, CSM_FALSE, 0);
      }
      break;
    }

    case 0x63: {  // MOVSXD (64-bit) / ARPL (non-64-bit)
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      if (Is64) {
        CSM_U32 SrcSize = (OpSize == 2u) ? 2u : 4u;
        CSM_U64 Val;
        if (!ReadRm(M, &Mrm, CurRip, AddrSize, SrcSize, HasRex, &Val)) break;
        if (OpSize == 8u) {
          Val = (CSM_U64)(CSM_S64)(CSM_S32)(CSM_U32)Val;
        }
        SetGpr(Cpu, Mrm.Reg, OpSize, HasRex, Val);
      } else {
        if (!IsPe) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
        CSM_U64 Dst;
        if (!ReadRm(M, &Mrm, CurRip, AddrSize, 2, CSM_FALSE, &Dst)) break;
        CSM_U64 Src = GetGpr(Cpu, Mrm.Reg, 2, CSM_FALSE);
        if ((Dst & 3ULL) < (Src & 3ULL)) {
          Dst = (Dst & ~3ULL) | (Src & 3ULL);
          if (!WriteRm(M, &Mrm, CurRip, AddrSize, 2, CSM_FALSE, Dst)) break;
          Cpu->Rflags |= X86_FLAG_ZF;
        } else {
          Cpu->Rflags &= ~X86_FLAG_ZF;
        }
      }
      break;
    }

    // -----------------------------------------------------------------------
    // IMUL 3-Operand (69 imm16/32, 6B imm8)
    // -----------------------------------------------------------------------
    case 0x69:
    case 0x6B: {
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      CSM_U64 Imm;
      if (Op == 0x6Bu) {
        CSM_U8 B8;
        if (!Fetch8(M, &CurRip, &B8)) break;
        Imm = (CSM_U64)(CSM_S64)(CSM_S8)B8;
      } else {
        if (!FetchImm(M, &CurRip, OpSize, &Imm)) break;
      }
      CSM_U64 Src;
      if (!ReadRm(M, &Mrm, CurRip, AddrSize, OpSize, HasRex, &Src)) break;
      CSM_S64 A = SignExtend(Src, OpSize);
      CSM_S64 B = SignExtend(Imm, OpSize);
      CSM_BOOL Ov;
      CSM_U64 Res;
      if (OpSize == 8u) {
        CSM_U64 Hi, Lo;
        MulS64x64(A, B, &Hi, &Lo);
        Res = Lo;
        Ov = (Hi != ((Lo & 0x8000000000000000ULL) ? ~0ULL : 0ULL));
      } else {
        CSM_S64 Prod = A * B;
        Res = (CSM_U64)Prod & SizeMask(OpSize);
        Ov = (Prod != SignExtend(Res, OpSize));
      }
      SetGpr(Cpu, Mrm.Reg, OpSize, HasRex, Res);
      if (Ov) Cpu->Rflags |= (X86_FLAG_CF | X86_FLAG_OF);
      else    Cpu->Rflags &= ~(X86_FLAG_CF | X86_FLAG_OF);
      break;
    }

    // -----------------------------------------------------------------------
    // String Instructions (INS/OUTS 6C..6F, MOVS/CMPS/STOS/LODS/SCAS A4..AF)
    // -----------------------------------------------------------------------
    case 0x6C: case 0x6D: case 0x6E: case 0x6F:
    case 0xA4: case 0xA5: case 0xA6: case 0xA7:
    case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF:
      ExecStringOp(M, Op, Rep, SegOvr, OpSize, AddrSize, StartRip, &RipUpdated);
      break;

    // -----------------------------------------------------------------------
    // Short Conditional Jumps Jcc rel8 (70..7F)
    // -----------------------------------------------------------------------
    case 0x70: case 0x71: case 0x72: case 0x73:
    case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7A: case 0x7B:
    case 0x7C: case 0x7D: case 0x7E: case 0x7F: {
      CSM_U8 D8;
      if (!Fetch8(M, &CurRip, &D8)) break;
      if (EvalCond(Cpu, Op & 0xFu)) {
        CSM_U64 Target = CurRip + (CSM_U64)(CSM_S64)(CSM_S8)D8;
        if (!Is64) Target &= (OpSize == 2u) ? 0xFFFFULL : 0xFFFFFFFFULL;
        Cpu->Rip = Target;
        RipUpdated = CSM_TRUE;
      }
      break;
    }

    // -----------------------------------------------------------------------
    // TEST (84, 85, A8, A9), XCHG (86, 87, 90..97)
    // -----------------------------------------------------------------------
    case 0x84:
    case 0x85: {
      CSM_U32 Sz = (Op == 0x84u) ? 1u : OpSize;
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      CSM_U64 Dst;
      if (!ReadRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, &Dst)) break;
      DoAlu(Cpu, 4u, Dst, GetGpr(Cpu, Mrm.Reg, Sz, HasRex), Sz);
      break;
    }

    case 0xA8:
    case 0xA9: {
      CSM_U32 Sz = (Op == 0xA8u) ? 1u : OpSize;
      CSM_U64 Imm;
      if (!FetchImm(M, &CurRip, Sz, &Imm)) break;
      DoAlu(Cpu, 4u, GetGpr(Cpu, X86_RAX, Sz, HasRex), Imm, Sz);
      break;
    }

    case 0x86:
    case 0x87: {
      CSM_U32 Sz = (Op == 0x86u) ? 1u : OpSize;
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      if (Mrm.IsMem) {
        CSM_U8 *Hp = NULL; CSM_U64 Phys = 0ULL; CSM_BOOL Faulted = CSM_FALSE;
        if (AtomicResolveRam(M, Mrm.Seg, ResolveEa(&Mrm, CurRip, AddrSize), Sz, &Hp, &Phys, &Faulted)) {
          CSM_U64 Src = GetGpr(Cpu, Mrm.Reg, Sz, HasRex);
          CSM_U64 Old = AtomicLoadVal(Hp, Sz);
          while (!AtomicCasVal(Hp, Sz, &Old, Src)) {}
          CsmSmcNotifyWrite(M, Phys, Sz);
          SetGpr(Cpu, Mrm.Reg, Sz, HasRex, Old);
          break;
        }
        if (Faulted) break;
      }
      CSM_U64 Dst;
      if (!ReadRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, &Dst)) break;
      CSM_U64 Src = GetGpr(Cpu, Mrm.Reg, Sz, HasRex);
      if (!WriteRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, Src)) break;
      SetGpr(Cpu, Mrm.Reg, Sz, HasRex, Dst);
      break;
    }

    case 0x90: case 0x91: case 0x92: case 0x93:
    case 0x94: case 0x95: case 0x96: case 0x97: {
      CSM_U8 Reg = (CSM_U8)((Op - 0x90u) | ((Rex & 1u) ? 8u : 0u));
      if (Reg == 0u) {
        // 0x90 without REX.B is true NOP (MUST NOT zero-extend EAX in 64-bit mode!)
        break;
      }
      CSM_U64 A = GetGpr(Cpu, X86_RAX, OpSize, HasRex);
      CSM_U64 B = GetGpr(Cpu, Reg, OpSize, HasRex);
      SetGpr(Cpu, X86_RAX, OpSize, HasRex, B);
      SetGpr(Cpu, Reg, OpSize, HasRex, A);
      break;
    }

    // -----------------------------------------------------------------------
    // MOV (88..8C, 8E, A0..A3, B0..BF, C6, C7) & LEA (8D)
    // -----------------------------------------------------------------------
    case 0x88:
    case 0x89: {
      CSM_U32 Sz = (Op == 0x88u) ? 1u : OpSize;
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      WriteRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, GetGpr(Cpu, Mrm.Reg, Sz, HasRex));
      break;
    }

    case 0x8A:
    case 0x8B: {
      CSM_U32 Sz = (Op == 0x8Au) ? 1u : OpSize;
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      CSM_U64 Val;
      if (ReadRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, &Val)) {
        SetGpr(Cpu, Mrm.Reg, Sz, HasRex, Val);
      }
      break;
    }

    case 0x8C: {  // MOV r/m16, Sreg
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      if (Mrm.RawReg >= 6u) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CSM_U16 Sel = Cpu->Seg[Mrm.RawReg].Selector;
      WriteRm(M, &Mrm, CurRip, AddrSize, Mrm.IsMem ? 2u : OpSize, HasRex, Sel);
      break;
    }

    case 0x8D: {  // LEA r, m
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      if (!Mrm.IsMem) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CSM_U64 Ea = ResolveEa(&Mrm, CurRip, AddrSize);
      SetGpr(Cpu, Mrm.Reg, OpSize, HasRex, Ea);
      break;
    }

    case 0x8E: {  // MOV Sreg, r/m16
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      if (Mrm.RawReg == 1u || Mrm.RawReg >= 6u) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CSM_U64 Sel;
      if (!ReadRm(M, &Mrm, CurRip, AddrSize, 2, HasRex, &Sel)) break;
      if (CsmLoadSegment(M, (X86_SEG_ID)Mrm.RawReg, (CSM_U16)Sel)) {
        if (Mrm.RawReg == X86_SEG_SS) Cpu->InhibitIrq = 1;
      }
      break;
    }

    case 0xA0: case 0xA1: case 0xA2: case 0xA3: {  // MOV AL/rAX <-> moffs (offset size = AddrSize!)
      CSM_U64 Off = 0;
      if (AddrSize == 2u) {
        CSM_U16 O16;
        if (!Fetch16(M, &CurRip, &O16)) break;
        Off = O16;
      } else if (AddrSize == 4u) {
        CSM_U32 O32;
        if (!Fetch32(M, &CurRip, &O32)) break;
        Off = O32;
      } else {
        if (!Fetch64(M, &CurRip, &Off)) break;
      }
      X86_SEG_ID Seg = ((CSM_U32)SegOvr <= 5u) ? SegOvr : X86_SEG_DS;
      CSM_U32 Sz = (Op == 0xA0u || Op == 0xA2u) ? 1u : OpSize;
      if (Op == 0xA0u || Op == 0xA1u) {
        CSM_U64 Val;
        if (MemReadVal(M, Seg, Off, Sz, &Val)) SetGpr(Cpu, X86_RAX, Sz, HasRex, Val);
      } else {
        MemWriteVal(M, Seg, Off, Sz, GetGpr(Cpu, X86_RAX, Sz, HasRex));
      }
      break;
    }

    case 0xB0: case 0xB1: case 0xB2: case 0xB3:
    case 0xB4: case 0xB5: case 0xB6: case 0xB7: {  // MOV r8, imm8
      CSM_U8 Imm8;
      if (!Fetch8(M, &CurRip, &Imm8)) break;
      CSM_U8 Reg = (CSM_U8)((Op - 0xB0u) | ((Rex & 1u) ? 8u : 0u));
      SetReg8(Cpu, Reg, HasRex, Imm8);
      break;
    }

    case 0xB8: case 0xB9: case 0xBA: case 0xBB:
    case 0xBC: case 0xBD: case 0xBE: case 0xBF: {  // MOV r, imm16/32/64
      CSM_U64 Imm;
      if (OpSize == 8u) {
        if (!Fetch64(M, &CurRip, &Imm)) break;
      } else {
        if (!FetchImm(M, &CurRip, OpSize, &Imm)) break;
      }
      CSM_U8 Reg = (CSM_U8)((Op - 0xB8u) | ((Rex & 1u) ? 8u : 0u));
      SetGpr(Cpu, Reg, OpSize, HasRex, Imm);
      break;
    }

    case 0xC6:
    case 0xC7: {  // MOV r/m, imm (Group 11: /0)
      CSM_U32 Sz = (Op == 0xC6u) ? 1u : OpSize;
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      if (Mrm.RawReg != 0u) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CSM_U64 Imm;
      if (!FetchImm(M, &CurRip, Sz, &Imm)) break;
      WriteRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, Imm);
      break;
    }

    // -----------------------------------------------------------------------
    // CBW/CWDE/CDQE (98), CWD/CDQ/CQO (99), WAIT (9B), PUSHF/POPF (9C/9D), SAHF/LAHF (9E/9F)
    // -----------------------------------------------------------------------
    case 0x98:
      if (OpSize == 2u) {
        SetGpr(Cpu, X86_RAX, 2, HasRex, (CSM_U64)(CSM_S64)(CSM_S8)(CSM_U8)Cpu->Regs[X86_RAX]);
      } else if (OpSize == 4u) {
        SetGpr(Cpu, X86_RAX, 4, HasRex, (CSM_U64)(CSM_S64)(CSM_S16)(CSM_U16)Cpu->Regs[X86_RAX]);
      } else {
        Cpu->Regs[X86_RAX] = (CSM_U64)(CSM_S64)(CSM_S32)(CSM_U32)Cpu->Regs[X86_RAX];
      }
      break;

    case 0x99:
      if (OpSize == 2u) {
        SetGpr(Cpu, X86_RDX, 2, HasRex, (Cpu->Regs[X86_RAX] & 0x8000ULL) ? 0xFFFFULL : 0ULL);
      } else if (OpSize == 4u) {
        SetGpr(Cpu, X86_RDX, 4, HasRex, (Cpu->Regs[X86_RAX] & 0x80000000ULL) ? 0xFFFFFFFFULL : 0ULL);
      } else {
        Cpu->Regs[X86_RDX] = (Cpu->Regs[X86_RAX] & 0x8000000000000000ULL) ? ~0ULL : 0ULL;
      }
      break;

    case 0x9B:  // WAIT / FWAIT
      if ((Cpu->Cr0 & (X86_CR0_MP | X86_CR0_TS)) == (X86_CR0_MP | X86_CR0_TS)) {
        CsmRaiseException(M, X86_EXC_NM, CSM_FALSE, 0);
      }
      break;

    case 0x9C: {  // PUSHF
      if ((Cpu->ModeFlags & CSM_MODE_VM) && ((Cpu->Rflags >> X86_FLAG_IOPL_SHIFT) & 3u) < 3u) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        break;
      }
      CSM_U64 Val = (Cpu->Rflags & ~(X86_FLAG_VM | X86_FLAG_RF)) | 2ULL;
      CsmPush(M, StackOpSize, Val);
      break;
    }

    case 0x9D: {  // POPF
      CSM_U32 Iopl = (CSM_U32)((Cpu->Rflags >> X86_FLAG_IOPL_SHIFT) & 3u);
      if ((Cpu->ModeFlags & CSM_MODE_VM) && Iopl < 3u) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        break;
      }
      CSM_U64 Val;
      if (!CsmPop(M, StackOpSize, &Val)) break;
      CSM_U64 Cur = Cpu->Rflags;
      CSM_U64 Mask = 0x00240DD5ULL;  // ID, AC, NT, OF, DF, TF, SF, ZF, AF, PF, CF
      if (StackOpSize == 2u) {
        Mask &= 0xFFFFULL;
      }
      if (!IsPe || Cpu->Cpl == 0u) {
        Mask |= X86_FLAG_IOPL_MASK | X86_FLAG_IF;
      } else if (Cpu->Cpl <= Iopl) {
        Mask |= X86_FLAG_IF;
      }
      Cpu->Rflags = ((Cur & ~Mask) | (Val & Mask) | 2ULL) & ~X86_FLAG_RF;
      break;
    }

    case 0x9E:  // SAHF
      Cpu->Rflags = (Cpu->Rflags & ~0xD5ULL) | (((Cpu->Regs[X86_RAX] >> 8) & 0xD5ULL)) | 2ULL;
      break;

    case 0x9F:  // LAHF
      SetReg8(Cpu, 4u, CSM_FALSE, (Cpu->Rflags & 0xD5ULL) | 0x02ULL);
      break;

    // -----------------------------------------------------------------------
    // Shifts & Rotates (C0, C1, D0, D1, D2, D3)
    // -----------------------------------------------------------------------
    case 0xC0: case 0xC1:
    case 0xD0: case 0xD1:
    case 0xD2: case 0xD3: {
      CSM_U32 Sz = (Op & 1u) ? OpSize : 1u;
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      CSM_U32 Cnt;
      if (Op == 0xC0u || Op == 0xC1u) {
        CSM_U8 Imm8;
        if (!Fetch8(M, &CurRip, &Imm8)) break;
        Cnt = Imm8;
      } else if (Op == 0xD0u || Op == 0xD1u) {
        Cnt = 1u;
      } else {
        Cnt = (CSM_U32)(Cpu->Regs[X86_RCX] & 0xFFu);
      }
      CSM_U64 Val;
      if (!ReadRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, &Val)) break;
      CSM_U64 Res = DoShiftRotate(Cpu, Mrm.RawReg, Val, Cnt, Sz);
      WriteRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, Res);
      break;
    }

    // -----------------------------------------------------------------------
    // Control Transfer: CALL, RET, RETF, JMP, ENTER, LEAVE, LOOP, INT, IRET
    // -----------------------------------------------------------------------
    case 0x9A: {  // CALL ptr16:16/32 (non-64-bit)
      if (Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CSM_U64 Off;
      if (OpSize == 2u) {
        CSM_U16 O16;
        if (!Fetch16(M, &CurRip, &O16)) break;
        Off = O16;
      } else {
        CSM_U32 O32;
        if (!Fetch32(M, &CurRip, &O32)) break;
        Off = O32;
      }
      CSM_U16 Sel;
      if (!Fetch16(M, &CurRip, &Sel)) break;
      if (CsmFarCall(M, Sel, Off, OpSize, CurRip)) RipUpdated = CSM_TRUE;
      break;
    }

    case 0xEA: {  // JMP ptr16:16/32 (non-64-bit)
      if (Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CSM_U64 Off;
      if (OpSize == 2u) {
        CSM_U16 O16;
        if (!Fetch16(M, &CurRip, &O16)) break;
        Off = O16;
      } else {
        CSM_U32 O32;
        if (!Fetch32(M, &CurRip, &O32)) break;
        Off = O32;
      }
      CSM_U16 Sel;
      if (!Fetch16(M, &CurRip, &Sel)) break;
      if (CsmFarJump(M, Sel, Off, OpSize)) RipUpdated = CSM_TRUE;
      break;
    }

    case 0xC2:    // RET imm16
    case 0xC3: {  // RET
      CSM_U16 Imm16 = 0;
      if (Op == 0xC2u) {
        if (!Fetch16(M, &CurRip, &Imm16)) break;
      }
      CSM_U32 RetSize = Is64 ? 8u : OpSize;
      CSM_U64 Target;
      if (!CsmPop(M, RetSize, &Target)) break;
      if (Imm16 != 0) {
        SetStackPtr(Cpu, StackAddrSize, GetStackPtr(Cpu, StackAddrSize) + Imm16);
      }
      if (!Is64 && OpSize == 2u) Target &= 0xFFFFULL;
      Cpu->Rip = Target;
      RipUpdated = CSM_TRUE;
      break;
    }

    case 0xCA:    // RETF imm16
    case 0xCB: {  // RETF
      CSM_U16 Imm16 = 0;
      if (Op == 0xCAu) {
        if (!Fetch16(M, &CurRip, &Imm16)) break;
      }
      if (CsmFarRet(M, OpSize, Imm16)) RipUpdated = CSM_TRUE;
      break;
    }

    case 0xC4:    // LES (non-64-bit)
    case 0xC5: {  // LDS (non-64-bit)
      if (Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      if (!Mrm.IsMem) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      CSM_U64 Ea = ResolveEa(&Mrm, CurRip, AddrSize);
      CSM_U64 Off, Sel;
      if (!MemReadVal(M, Mrm.Seg, Ea, OpSize, &Off)) break;
      if (!MemReadVal(M, Mrm.Seg, (Ea + OpSize) & SizeMask(AddrSize), 2, &Sel)) break;
      X86_SEG_ID TargetSeg = (Op == 0xC4u) ? X86_SEG_ES : X86_SEG_DS;
      if (!CsmLoadSegment(M, TargetSeg, (CSM_U16)Sel)) break;
      SetGpr(Cpu, Mrm.Reg, OpSize, CSM_FALSE, Off);
      break;
    }

    case 0xC8: {  // ENTER imm16, imm8
      CSM_U16 AllocSize;
      CSM_U8 NestRaw;
      if (!Fetch16(M, &CurRip, &AllocSize)) break;
      if (!Fetch8(M, &CurRip, &NestRaw)) break;
      CSM_U32 Level = NestRaw & 31u;
      CSM_U64 OldRsp = Cpu->Regs[X86_RSP];
      CSM_U64 OldRbp = Cpu->Regs[X86_RBP];

      if (!CsmPush(M, StackOpSize, GetGpr(Cpu, X86_RBP, StackOpSize, CSM_TRUE))) {
        Cpu->Regs[X86_RSP] = OldRsp;
        break;
      }
      CSM_U64 FrameTemp = GetStackPtr(Cpu, StackAddrSize);
      CSM_BOOL Ok = CSM_TRUE;
      if (Level > 0) {
        CSM_U64 CurBp = GetGpr(Cpu, X86_RBP, StackAddrSize, CSM_TRUE);
        for (CSM_U32 I = 1u; I < Level; I++) {
          CurBp = (CurBp - StackOpSize) & SizeMask(StackAddrSize);
          CSM_U64 Val;
          if (!MemReadVal(M, X86_SEG_SS, CurBp, StackOpSize, &Val) ||
              !CsmPush(M, StackOpSize, Val)) {
            Ok = CSM_FALSE;
            break;
          }
        }
        if (Ok && !CsmPush(M, StackOpSize, FrameTemp)) {
          Ok = CSM_FALSE;
        }
      }
      if (!Ok) {
        Cpu->Regs[X86_RSP] = OldRsp;
        Cpu->Regs[X86_RBP] = OldRbp;
        break;
      }
      SetGpr(Cpu, X86_RBP, StackOpSize, CSM_TRUE, FrameTemp);
      SetStackPtr(Cpu, StackAddrSize, GetStackPtr(Cpu, StackAddrSize) - AllocSize);
      break;
    }

    case 0xC9: {  // LEAVE
      CSM_U64 OldRsp = Cpu->Regs[X86_RSP];
      SetStackPtr(Cpu, StackAddrSize, GetGpr(Cpu, X86_RBP, StackAddrSize, CSM_TRUE));
      CSM_U64 NewBp;
      if (!CsmPop(M, StackOpSize, &NewBp)) {
        Cpu->Regs[X86_RSP] = OldRsp;
        break;
      }
      SetGpr(Cpu, X86_RBP, StackOpSize, CSM_TRUE, NewBp);
      break;
    }

    case 0xCC:  // INT3
      if (CsmDeliverSoftwareInt(M, 3, CurRip)) RipUpdated = CSM_TRUE;
      break;

    case 0xCD: {  // INT imm8
      CSM_U8 Vec;
      if (!Fetch8(M, &CurRip, &Vec)) break;
      if (CsmDeliverSoftwareInt(M, Vec, CurRip)) RipUpdated = CSM_TRUE;
      break;
    }

    case 0xCE:  // INTO (non-64-bit)
      if (Is64) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      if (Cpu->Rflags & X86_FLAG_OF) {
        if (CsmDeliverSoftwareInt(M, 4, CurRip)) RipUpdated = CSM_TRUE;
      }
      break;

    case 0xF1:  // INT1 / ICEBP
      if (CsmDeliverSoftwareInt(M, 1, CurRip)) RipUpdated = CSM_TRUE;
      break;

    case 0xCF:  // IRET / IRETD / IRETQ
      if (CsmDoIret(M, OpSize)) RipUpdated = CSM_TRUE;
      break;

    case 0xD7: {  // XLAT
      X86_SEG_ID Seg = ((CSM_U32)SegOvr <= 5u) ? SegOvr : X86_SEG_DS;
      CSM_U64 Off = (GetGpr(Cpu, X86_RBX, AddrSize, CSM_TRUE) + (Cpu->Regs[X86_RAX] & 0xFFULL)) & SizeMask(AddrSize);
      CSM_U64 Val;
      if (MemReadVal(M, Seg, Off, 1, &Val)) {
        SetReg8(Cpu, X86_RAX, CSM_FALSE, Val);
      }
      break;
    }

    case 0xE0:    // LOOPNE
    case 0xE1:    // LOOPE
    case 0xE2:    // LOOP
    case 0xE3: {  // JCXZ / JECXZ / JRCXZ
      CSM_U8 D8;
      if (!Fetch8(M, &CurRip, &D8)) break;
      CSM_U64 Cnt = GetGpr(Cpu, X86_RCX, AddrSize, CSM_TRUE);
      CSM_BOOL Take;
      if (Op == 0xE3u) {
        Take = (Cnt == 0);
      } else {
        Cnt = (Cnt - 1ULL) & SizeMask(AddrSize);
        SetGpr(Cpu, X86_RCX, AddrSize, CSM_TRUE, Cnt);
        if (Op == 0xE2u)      Take = (Cnt != 0);
        else if (Op == 0xE1u) Take = (Cnt != 0) && ((Cpu->Rflags & X86_FLAG_ZF) != 0);
        else                  Take = (Cnt != 0) && ((Cpu->Rflags & X86_FLAG_ZF) == 0);
      }
      if (Take) {
        CSM_U64 Target = CurRip + (CSM_U64)(CSM_S64)(CSM_S8)D8;
        if (!Is64) Target &= (OpSize == 2u) ? 0xFFFFULL : 0xFFFFFFFFULL;
        Cpu->Rip = Target;
        RipUpdated = CSM_TRUE;
      }
      break;
    }

    case 0xE8: {  // CALL rel16/rel32
      CSM_S64 Rel;
      if (!Is64 && OpSize == 2u) {
        CSM_U16 D16;
        if (!Fetch16(M, &CurRip, &D16)) break;
        Rel = (CSM_S64)(CSM_S16)D16;
      } else {
        CSM_U32 D32;
        if (!Fetch32(M, &CurRip, &D32)) break;
        Rel = (CSM_S64)(CSM_S32)D32;
      }
      CSM_U32 PushSz = Is64 ? 8u : OpSize;
      if (!CsmPush(M, PushSz, CurRip)) break;
      CSM_U64 Target = CurRip + (CSM_U64)Rel;
      if (!Is64) Target &= (OpSize == 2u) ? 0xFFFFULL : 0xFFFFFFFFULL;
      Cpu->Rip = Target;
      RipUpdated = CSM_TRUE;
      break;
    }

    case 0xE9: {  // JMP rel16/rel32
      CSM_S64 Rel;
      if (!Is64 && OpSize == 2u) {
        CSM_U16 D16;
        if (!Fetch16(M, &CurRip, &D16)) break;
        Rel = (CSM_S64)(CSM_S16)D16;
      } else {
        CSM_U32 D32;
        if (!Fetch32(M, &CurRip, &D32)) break;
        Rel = (CSM_S64)(CSM_S32)D32;
      }
      CSM_U64 Target = CurRip + (CSM_U64)Rel;
      if (!Is64) Target &= (OpSize == 2u) ? 0xFFFFULL : 0xFFFFFFFFULL;
      Cpu->Rip = Target;
      RipUpdated = CSM_TRUE;
      break;
    }

    case 0xEB: {  // JMP rel8
      CSM_U8 D8;
      if (!Fetch8(M, &CurRip, &D8)) break;
      CSM_U64 Target = CurRip + (CSM_U64)(CSM_S64)(CSM_S8)D8;
      if (!Is64) Target &= (OpSize == 2u) ? 0xFFFFULL : 0xFFFFFFFFULL;
      Cpu->Rip = Target;
      RipUpdated = CSM_TRUE;
      break;
    }

    // -----------------------------------------------------------------------
    // Port I/O: IN / OUT (E4..E7, EC..EF)
    // -----------------------------------------------------------------------
    case 0xE4: case 0xE5:
    case 0xEC: case 0xED: {
      CSM_U16 Port;
      if (Op == 0xE4u || Op == 0xE5u) {
        CSM_U8 P8;
        if (!Fetch8(M, &CurRip, &P8)) break;
        Port = P8;
      } else {
        Port = (CSM_U16)Cpu->Regs[X86_RDX];
      }
      CSM_U32 Sz = (Op == 0xE4u || Op == 0xECu) ? 1u : ((OpSize == 2u) ? 2u : 4u);
      if (!CsmCheckIoPerm(M, Port, Sz)) break;
      CSM_U32 Val = CsmIoRead(M, Port, Sz);
      SetGpr(Cpu, X86_RAX, Sz, CSM_FALSE, Val);
      break;
    }

    case 0xE6: case 0xE7:
    case 0xEE: case 0xEF: {
      CSM_U16 Port;
      if (Op == 0xE6u || Op == 0xE7u) {
        CSM_U8 P8;
        if (!Fetch8(M, &CurRip, &P8)) break;
        Port = P8;
      } else {
        Port = (CSM_U16)Cpu->Regs[X86_RDX];
      }
      CSM_U32 Sz = (Op == 0xE6u || Op == 0xEEu) ? 1u : ((OpSize == 2u) ? 2u : 4u);
      if (!CsmCheckIoPerm(M, Port, Sz)) break;
      CSM_U32 Val = (CSM_U32)GetGpr(Cpu, X86_RAX, Sz, CSM_FALSE);
      // Advance Rip before hypercall-capable I/O write so firmware traps see NextRip cleanly
      Cpu->Rip = CurRip;
      RipUpdated = CSM_TRUE;
      CsmIoWrite(M, Port, Sz, Val);
      break;
    }

    // -----------------------------------------------------------------------
    // HLT & Flag Control (F4, F5, F8..FD)
    // -----------------------------------------------------------------------
    case 0xF4:  // HLT
      if (IsPe && Cpu->Cpl != 0u) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        break;
      }
      Cpu->Halted = 1;
      break;

    case 0xF5: Cpu->Rflags ^= X86_FLAG_CF; break;   // CMC
    case 0xF8: Cpu->Rflags &= ~X86_FLAG_CF; break;  // CLC
    case 0xF9: Cpu->Rflags |= X86_FLAG_CF; break;   // STC
    case 0xFC: Cpu->Rflags &= ~X86_FLAG_DF; break;  // CLD
    case 0xFD: Cpu->Rflags |= X86_FLAG_DF; break;   // STD

    case 0xFA:  // CLI
      if (IsPe && Cpu->Cpl > ((Cpu->Rflags >> X86_FLAG_IOPL_SHIFT) & 3u)) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        break;
      }
      Cpu->Rflags &= ~X86_FLAG_IF;
      break;

    case 0xFB:  // STI
      if (IsPe && Cpu->Cpl > ((Cpu->Rflags >> X86_FLAG_IOPL_SHIFT) & 3u)) {
        CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
        break;
      }
      if ((Cpu->Rflags & X86_FLAG_IF) == 0) {
        Cpu->InhibitIrq = 1;
      }
      Cpu->Rflags |= X86_FLAG_IF;
      break;

    // -----------------------------------------------------------------------
    // Group 3 (F6 8-bit, F7 16/32/64-bit): TEST, NOT, NEG, MUL, IMUL, DIV, IDIV
    // -----------------------------------------------------------------------
    case 0xF6:
    case 0xF7: {
      CSM_U32 Sz = (Op == 0xF6u) ? 1u : OpSize;
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      switch (Mrm.RawReg) {
        case 0:
        case 1: {  // TEST r/m, imm
          CSM_U64 Imm;
          if (!FetchImm(M, &CurRip, Sz, &Imm)) break;
          CSM_U64 Val;
          if (!ReadRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, &Val)) break;
          DoAlu(Cpu, 4u, Val, Imm, Sz);
          break;
        }
        case 2: {  // NOT (no flags!)
          CSM_U64 Val;
          if (!ReadRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, &Val)) break;
          WriteRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, (~Val) & SizeMask(Sz));
          break;
        }
        case 3: {  // NEG
          CSM_U64 Val;
          if (!ReadRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, &Val)) break;
          CSM_U64 Res = DoAlu(Cpu, 5u, 0ULL, Val, Sz);
          WriteRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, Res);
          break;
        }
        case 4: {  // MUL
          CSM_U64 Src;
          if (!ReadRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, &Src)) break;
          CSM_BOOL Ov;
          if (Sz == 1u) {
            CSM_U16 Prod = (CSM_U16)((CSM_U8)Cpu->Regs[X86_RAX] * (CSM_U8)Src);
            SetGpr(Cpu, X86_RAX, 2, HasRex, Prod);
            Ov = ((Prod >> 8) != 0);
          } else if (Sz == 2u) {
            CSM_U32 Prod = (CSM_U32)((CSM_U16)Cpu->Regs[X86_RAX] * (CSM_U16)Src);
            SetGpr(Cpu, X86_RAX, 2, HasRex, Prod & 0xFFFFu);
            SetGpr(Cpu, X86_RDX, 2, HasRex, Prod >> 16);
            Ov = ((Prod >> 16) != 0);
          } else if (Sz == 4u) {
            CSM_U64 Prod = (CSM_U64)(CSM_U32)Cpu->Regs[X86_RAX] * (CSM_U64)(CSM_U32)Src;
            SetGpr(Cpu, X86_RAX, 4, HasRex, Prod & 0xFFFFFFFFULL);
            SetGpr(Cpu, X86_RDX, 4, HasRex, Prod >> 32);
            Ov = ((Prod >> 32) != 0);
          } else {
            CSM_U64 Hi, Lo;
            MulU64x64(Cpu->Regs[X86_RAX], Src, &Hi, &Lo);
            Cpu->Regs[X86_RAX] = Lo;
            Cpu->Regs[X86_RDX] = Hi;
            Ov = (Hi != 0);
          }
          if (Ov) Cpu->Rflags |= (X86_FLAG_CF | X86_FLAG_OF);
          else    Cpu->Rflags &= ~(X86_FLAG_CF | X86_FLAG_OF);
          break;
        }
        case 5: {  // IMUL 1-operand
          CSM_U64 Src;
          if (!ReadRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, &Src)) break;
          CSM_BOOL Ov;
          if (Sz == 1u) {
            CSM_S16 Prod = (CSM_S16)((CSM_S16)(CSM_S8)(CSM_U8)Cpu->Regs[X86_RAX] * (CSM_S16)(CSM_S8)(CSM_U8)Src);
            SetGpr(Cpu, X86_RAX, 2, HasRex, (CSM_U16)Prod);
            Ov = (Prod != (CSM_S16)(CSM_S8)(CSM_U8)Prod);
          } else if (Sz == 2u) {
            CSM_S32 Prod = (CSM_S32)(CSM_S16)(CSM_U16)Cpu->Regs[X86_RAX] * (CSM_S32)(CSM_S16)(CSM_U16)Src;
            SetGpr(Cpu, X86_RAX, 2, HasRex, (CSM_U32)Prod & 0xFFFFu);
            SetGpr(Cpu, X86_RDX, 2, HasRex, ((CSM_U32)Prod >> 16) & 0xFFFFu);
            Ov = (Prod != (CSM_S32)(CSM_S16)(CSM_U16)Prod);
          } else if (Sz == 4u) {
            CSM_S64 Prod = (CSM_S64)(CSM_S32)(CSM_U32)Cpu->Regs[X86_RAX] * (CSM_S64)(CSM_S32)(CSM_U32)Src;
            SetGpr(Cpu, X86_RAX, 4, HasRex, (CSM_U64)Prod & 0xFFFFFFFFULL);
            SetGpr(Cpu, X86_RDX, 4, HasRex, ((CSM_U64)Prod >> 32) & 0xFFFFFFFFULL);
            Ov = (Prod != (CSM_S64)(CSM_S32)(CSM_U32)Prod);
          } else {
            CSM_U64 Hi, Lo;
            MulS64x64((CSM_S64)Cpu->Regs[X86_RAX], (CSM_S64)Src, &Hi, &Lo);
            Cpu->Regs[X86_RAX] = Lo;
            Cpu->Regs[X86_RDX] = Hi;
            Ov = (Hi != ((Lo & 0x8000000000000000ULL) ? ~0ULL : 0ULL));
          }
          if (Ov) Cpu->Rflags |= (X86_FLAG_CF | X86_FLAG_OF);
          else    Cpu->Rflags &= ~(X86_FLAG_CF | X86_FLAG_OF);
          break;
        }
        case 6: {  // DIV
          CSM_U64 Div;
          if (!ReadRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, &Div)) break;
          if (Div == 0) { CsmRaiseException(M, X86_EXC_DE, CSM_FALSE, 0); break; }
          if (Sz == 1u) {
            CSM_U16 Num = (CSM_U16)Cpu->Regs[X86_RAX];
            CSM_U16 Q = Num / (CSM_U8)Div;
            CSM_U16 R = Num % (CSM_U8)Div;
            if (Q > 0xFFu) { CsmRaiseException(M, X86_EXC_DE, CSM_FALSE, 0); break; }
            SetGpr(Cpu, X86_RAX, 2, HasRex, (R << 8) | Q);
          } else if (Sz == 2u) {
            CSM_U32 Num = ((CSM_U32)(CSM_U16)Cpu->Regs[X86_RDX] << 16) | (CSM_U16)Cpu->Regs[X86_RAX];
            CSM_U32 Q = Num / (CSM_U16)Div;
            CSM_U32 R = Num % (CSM_U16)Div;
            if (Q > 0xFFFFu) { CsmRaiseException(M, X86_EXC_DE, CSM_FALSE, 0); break; }
            SetGpr(Cpu, X86_RAX, 2, HasRex, Q);
            SetGpr(Cpu, X86_RDX, 2, HasRex, R);
          } else if (Sz == 4u) {
            CSM_U64 Num = ((CSM_U64)(CSM_U32)Cpu->Regs[X86_RDX] << 32) | (CSM_U32)Cpu->Regs[X86_RAX];
            CSM_U64 Q = Num / (CSM_U32)Div;
            CSM_U64 R = Num % (CSM_U32)Div;
            if (Q > 0xFFFFFFFFULL) { CsmRaiseException(M, X86_EXC_DE, CSM_FALSE, 0); break; }
            SetGpr(Cpu, X86_RAX, 4, HasRex, Q);
            SetGpr(Cpu, X86_RDX, 4, HasRex, R);
          } else {
            CSM_U64 Q, R;
            if (!DivU128By64(Cpu->Regs[X86_RDX], Cpu->Regs[X86_RAX], Div, &Q, &R)) {
              CsmRaiseException(M, X86_EXC_DE, CSM_FALSE, 0);
              break;
            }
            Cpu->Regs[X86_RAX] = Q;
            Cpu->Regs[X86_RDX] = R;
          }
          break;
        }
        case 7: {  // IDIV
          CSM_U64 DivRaw;
          if (!ReadRm(M, &Mrm, CurRip, AddrSize, Sz, HasRex, &DivRaw)) break;
          if (DivRaw == 0) { CsmRaiseException(M, X86_EXC_DE, CSM_FALSE, 0); break; }
          if (Sz == 1u) {
            CSM_S32 Num = (CSM_S16)(CSM_U16)Cpu->Regs[X86_RAX];
            CSM_S32 D = (CSM_S8)(CSM_U8)DivRaw;
            CSM_S32 Q = Num / D;
            CSM_S32 R = Num % D;
            if (Q < -128 || Q > 127) { CsmRaiseException(M, X86_EXC_DE, CSM_FALSE, 0); break; }
            SetGpr(Cpu, X86_RAX, 2, HasRex, (((CSM_U64)(CSM_U8)R) << 8) | (CSM_U8)Q);
          } else if (Sz == 2u) {
            CSM_S32 Num = (CSM_S32)(((CSM_U32)(CSM_U16)Cpu->Regs[X86_RDX] << 16) | (CSM_U16)Cpu->Regs[X86_RAX]);
            CSM_S32 D = (CSM_S16)(CSM_U16)DivRaw;
            if (Num == (-2147483647 - 1) && D == -1) { CsmRaiseException(M, X86_EXC_DE, CSM_FALSE, 0); break; }
            CSM_S32 Q = Num / D;
            CSM_S32 R = Num % D;
            if (Q < -32768 || Q > 32767) { CsmRaiseException(M, X86_EXC_DE, CSM_FALSE, 0); break; }
            SetGpr(Cpu, X86_RAX, 2, HasRex, (CSM_U16)Q);
            SetGpr(Cpu, X86_RDX, 2, HasRex, (CSM_U16)R);
          } else if (Sz == 4u) {
            CSM_S64 Num = (CSM_S64)(((CSM_U64)(CSM_U32)Cpu->Regs[X86_RDX] << 32) | (CSM_U32)Cpu->Regs[X86_RAX]);
            CSM_S64 D = (CSM_S32)(CSM_U32)DivRaw;
            if (Num == (-9223372036854775807LL - 1LL) && D == -1LL) {
              CsmRaiseException(M, X86_EXC_DE, CSM_FALSE, 0);
              break;
            }
            CSM_S64 Q = Num / D;
            CSM_S64 R = Num % D;
            if (Q < -2147483648LL || Q > 2147483647LL) { CsmRaiseException(M, X86_EXC_DE, CSM_FALSE, 0); break; }
            SetGpr(Cpu, X86_RAX, 4, HasRex, (CSM_U32)Q);
            SetGpr(Cpu, X86_RDX, 4, HasRex, (CSM_U32)R);
          } else {
            CSM_S64 Q, R;
            if (!DivS128By64(Cpu->Regs[X86_RDX], Cpu->Regs[X86_RAX], (CSM_S64)DivRaw, &Q, &R)) {
              CsmRaiseException(M, X86_EXC_DE, CSM_FALSE, 0);
              break;
            }
            Cpu->Regs[X86_RAX] = (CSM_U64)Q;
            Cpu->Regs[X86_RDX] = (CSM_U64)R;
          }
          break;
        }
      }
      break;
    }

    // -----------------------------------------------------------------------
    // Group 4 (FE): INC/DEC r/m8
    // -----------------------------------------------------------------------
    case 0xFE: {
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      if (Mrm.RawReg > 1u) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
      if (Lock && Mrm.IsMem) {
        CSM_U8 *Hp = NULL; CSM_U64 Phys = 0ULL; CSM_BOOL Faulted = CSM_FALSE;
        if (AtomicResolveRam(M, Mrm.Seg, ResolveEa(&Mrm, CurRip, AddrSize), 1u, &Hp, &Phys, &Faulted)) {
          CSM_U64 Old = AtomicLoadVal(Hp, 1u);
          for (;;) {
            CSM_U64 Res = (Mrm.RawReg == 1u) ? (Old - 1ULL) : (Old + 1ULL);
            if (AtomicCasVal(Hp, 1u, &Old, Res & 0xFFULL)) break;
          }
          CsmSmcNotifyWrite(M, Phys, 1u);
          DoIncDec(Cpu, (Mrm.RawReg == 1u), Old, 1u);
          break;
        }
        if (Faulted) break;
      }
      CSM_U64 Val;
      if (!ReadRm(M, &Mrm, CurRip, AddrSize, 1, HasRex, &Val)) break;
      CSM_U64 Res = DoIncDec(Cpu, (Mrm.RawReg == 1u), Val, 1);
      WriteRm(M, &Mrm, CurRip, AddrSize, 1, HasRex, Res);
      break;
    }

    // -----------------------------------------------------------------------
    // Group 5 (FF): INC, DEC, CALL, CALLF, JMP, JMPF, PUSH
    // -----------------------------------------------------------------------
    case 0xFF: {
      CPU_MODRM Mrm;
      if (!DecodeModRm(M, &CurRip, AddrSize, Rex, SegOvr, &Mrm)) break;
      switch (Mrm.RawReg) {
        case 0:
        case 1: {  // INC / DEC r/m
          if (Lock && Mrm.IsMem) {
            CSM_U8 *Hp = NULL; CSM_U64 Phys = 0ULL; CSM_BOOL Faulted = CSM_FALSE;
            if (AtomicResolveRam(M, Mrm.Seg, ResolveEa(&Mrm, CurRip, AddrSize), OpSize, &Hp, &Phys, &Faulted)) {
              CSM_U64 Old = AtomicLoadVal(Hp, OpSize);
              for (;;) {
                CSM_U64 Res = (Mrm.RawReg == 1u) ? (Old - 1ULL) : (Old + 1ULL);
                if (AtomicCasVal(Hp, OpSize, &Old, Res & SizeMask(OpSize))) break;
              }
              CsmSmcNotifyWrite(M, Phys, OpSize);
              DoIncDec(Cpu, (Mrm.RawReg == 1u), Old, OpSize);
              break;
            }
            if (Faulted) break;
          }
          CSM_U64 Val;
          if (!ReadRm(M, &Mrm, CurRip, AddrSize, OpSize, HasRex, &Val)) break;
          CSM_U64 Res = DoIncDec(Cpu, (Mrm.RawReg == 1u), Val, OpSize);
          WriteRm(M, &Mrm, CurRip, AddrSize, OpSize, HasRex, Res);
          break;
        }
        case 2: {  // CALL r/m (f64 in 64-bit mode)
          CSM_U32 CallSz = Is64 ? 8u : OpSize;
          CSM_U64 Target;
          if (!ReadRm(M, &Mrm, CurRip, AddrSize, CallSz, HasRex, &Target)) break;
          if (!CsmPush(M, CallSz, CurRip)) break;
          if (!Is64 && OpSize == 2u) Target &= 0xFFFFULL;
          Cpu->Rip = Target;
          RipUpdated = CSM_TRUE;
          break;
        }
        case 3: {  // CALL m16:16/32/64
          if (!Mrm.IsMem) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
          CSM_U64 Ea = ResolveEa(&Mrm, CurRip, AddrSize);
          CSM_U64 Off, Sel;
          if (!MemReadVal(M, Mrm.Seg, Ea, OpSize, &Off)) break;
          if (!MemReadVal(M, Mrm.Seg, (Ea + OpSize) & SizeMask(AddrSize), 2, &Sel)) break;
          if (CsmFarCall(M, (CSM_U16)Sel, Off, OpSize, CurRip)) RipUpdated = CSM_TRUE;
          break;
        }
        case 4: {  // JMP r/m (f64 in 64-bit mode)
          CSM_U32 JmpSz = Is64 ? 8u : OpSize;
          CSM_U64 Target;
          if (!ReadRm(M, &Mrm, CurRip, AddrSize, JmpSz, HasRex, &Target)) break;
          if (!Is64 && OpSize == 2u) Target &= 0xFFFFULL;
          Cpu->Rip = Target;
          RipUpdated = CSM_TRUE;
          break;
        }
        case 5: {  // JMP m16:16/32/64
          if (!Mrm.IsMem) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); break; }
          CSM_U64 Ea = ResolveEa(&Mrm, CurRip, AddrSize);
          CSM_U64 Off, Sel;
          if (!MemReadVal(M, Mrm.Seg, Ea, OpSize, &Off)) break;
          if (!MemReadVal(M, Mrm.Seg, (Ea + OpSize) & SizeMask(AddrSize), 2, &Sel)) break;
          if (CsmFarJump(M, (CSM_U16)Sel, Off, OpSize)) RipUpdated = CSM_TRUE;
          break;
        }
        case 6: {  // PUSH r/m (d64 in 64-bit mode)
          CSM_U64 Val;
          if (!ReadRm(M, &Mrm, CurRip, AddrSize, StackOpSize, HasRex, &Val)) break;
          CsmPush(M, StackOpSize, Val);
          break;
        }
        default:
          CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
          break;
      }
      break;
    }

    default:
      CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
      break;
  }

Finish:
  if (Cpu->ExcPending) {
    // Faulting instruction: keep RIP at StartRip so #PF/#NM/#GP is 100% restartable!
    Cpu->Rip = StartRip;
    CsmDeliverPendingException(M);
    return CSM_TRUE;
  }
  if (!RipUpdated) {
    if (!Is64) {
      CurRip &= Is32 ? 0xFFFFFFFFULL : 0xFFFFULL;
    }
    Cpu->Rip = CurRip;
  }
  return CSM_TRUE;
}
