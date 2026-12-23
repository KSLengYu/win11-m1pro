/** @file
  Aurora CSM - Module B (Part 2): x87 FPU, MMX, SSE/SSE2/SSE3/SSSE3/SSE4.1
  and FXSAVE/FXRSTOR Instruction Executor.

  100% freestanding C (no <math.h> or libc dependencies) for dual compilation
  under AArch64 Project Mu UEFI and host builds (AURORA_CSM_HOST).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AuroraCsmMachine.h"

// ---------------------------------------------------------------------------
// IEEE-754 Bit-Level Helpers & Freestanding Math Library
// ---------------------------------------------------------------------------

static inline CSM_U64 CsmDToU64(double D) {
  union { double D; CSM_U64 U; } V;
  V.D = D;
  return V.U;
}

static inline double CsmU64ToD(CSM_U64 U) {
  union { double D; CSM_U64 U; } V;
  V.U = U;
  return V.D;
}

static inline CSM_U32 CsmFToU32(float F) {
  union { float F; CSM_U32 U; } V;
  V.F = F;
  return V.U;
}

static inline float CsmU32ToF(CSM_U32 U) {
  union { float F; CSM_U32 U; } V;
  V.U = U;
  return V.F;
}

static inline CSM_BOOL CsmIsNanD(double D) {
  CSM_U64 U = CsmDToU64(D) & 0x7FFFFFFFFFFFFFFFULL;
  return U > 0x7FF0000000000000ULL;
}

static inline CSM_BOOL CsmIsInfD(double D) {
  CSM_U64 U = CsmDToU64(D) & 0x7FFFFFFFFFFFFFFFULL;
  return U == 0x7FF0000000000000ULL;
}

static inline CSM_BOOL CsmIsNanF(float F) {
  CSM_U32 U = CsmFToU32(F) & 0x7FFFFFFFu;
  return U > 0x7F800000u;
}

static inline double CsmFabsD(double D) {
  return CsmU64ToD(CsmDToU64(D) & 0x7FFFFFFFFFFFFFFFULL);
}

static inline double CsmTruncD(double X) {
  CSM_U64 U = CsmDToU64(X);
  CSM_S32 Exp = (CSM_S32)((U >> 52) & 0x7FFu) - 1023;
  if (Exp < 0) {
    return CsmU64ToD(U & 0x8000000000000000ULL);
  }
  if (Exp >= 52) {
    return X;
  }
  CSM_U64 Mask = ~((1ULL << (52 - Exp)) - 1ULL);
  return CsmU64ToD(U & Mask);
}

static double CsmFloorD(double X) {
  if (CsmIsNanD(X) || CsmIsInfD(X)) {
    return X;
  }
  double T = CsmTruncD(X);
  if (X < T) {
    return T - 1.0;
  }
  return T;
}

static double CsmCeilD(double X) {
  if (CsmIsNanD(X) || CsmIsInfD(X)) {
    return X;
  }
  double T = CsmTruncD(X);
  if (X > T) {
    return T + 1.0;
  }
  return T;
}

static double CsmRoundEvenD(double X) {
  if (CsmIsNanD(X) || CsmIsInfD(X)) {
    return X;
  }
  double AbsX = CsmFabsD(X);
  if (AbsX >= 4503599627370496.0) {  // 2^52
    return X;
  }
  double T = CsmTruncD(X);
  double Frac = CsmFabsD(X - T);
  if (Frac > 0.5) {
    return (CsmDToU64(X) & 0x8000000000000000ULL) ? (T - 1.0) : (T + 1.0);
  }
  if (Frac == 0.5) {
    CSM_S64 It = (CSM_S64)T;
    if ((It & 1) != 0) {
      return (CsmDToU64(X) & 0x8000000000000000ULL) ? (T - 1.0) : (T + 1.0);
    }
  }
  return T;
}

static double CsmRoundWithRcD(double X, CSM_U32 Rc) {
  switch (Rc & 3u) {
    case 0: return CsmRoundEvenD(X);
    case 1: return CsmFloorD(X);
    case 2: return CsmCeilD(X);
    default: return CsmTruncD(X);
  }
}

static double CsmSqrtD(double X) {
  if (CsmIsNanD(X)) {
    return CsmU64ToD(CsmDToU64(X) | 0x0008000000000000ULL);
  }
  if (X == 0.0) {
    return X;  // Preserves -0.0
  }
  if (X < 0.0) {
    return CsmU64ToD(0xFFF8000000000000ULL);
  }
  if (CsmIsInfD(X)) {
    return X;
  }

  CSM_U64 U = CsmDToU64(X);
  CSM_S32 Exp = (CSM_S32)((U >> 52) & 0x7FFu);
  CSM_S32 ScaleBack = 0;
  if (Exp == 0) {
    // Subnormal: multiply by 2^54
    X *= 18014398509481984.0;
    U = CsmDToU64(X);
    ScaleBack = -27;
  }

  // Initial approximation via halved exponent: ((Exp - 1023)/2) + 1023 == (Exp + 1023)/2
  CSM_U64 GuessU = (U >> 1) + (1023ULL << 51);
  double Y = CsmU64ToD(GuessU);

  // 6 Newton-Raphson iterations -> full 53-bit IEEE-754 accuracy
  for (int I = 0; I < 6; I++) {
    Y = 0.5 * (Y + X / Y);
  }

  if (ScaleBack != 0) {
    CSM_U64 Yu = CsmDToU64(Y);
    CSM_S32 Ye = (CSM_S32)((Yu >> 52) & 0x7FFu) + ScaleBack;
    Yu = (Yu & 0x800FFFFFFFFFFFFFULL) | ((CSM_U64)(CSM_U32)Ye << 52);
    Y = CsmU64ToD(Yu);
  }
  return Y;
}

static float CsmSqrtF(float X) {
  if (CsmIsNanF(X)) {
    return CsmU32ToF(CsmFToU32(X) | 0x00400000u);
  }
  if (X == 0.0f) {
    return X;
  }
  if (X < 0.0f) {
    return CsmU32ToF(0xFFC00000u);
  }
  return (float)CsmSqrtD((double)X);
}

static double CsmSinPoly(double X) {
  double X2 = X * X;
  double R = -1.0 / 355687428096000.0;    // -1/17!
  R = R * X2 + 1.0 / 1307674368000.0;     // +1/15!
  R = R * X2 - 1.0 / 6227020800.0;        // -1/13!
  R = R * X2 + 1.0 / 39916800.0;          // +1/11!
  R = R * X2 - 1.0 / 362880.0;            // -1/9!
  R = R * X2 + 1.0 / 5040.0;              // +1/7!
  R = R * X2 - 1.0 / 120.0;               // -1/5!
  R = R * X2 + 1.0 / 6.0;                 // +1/3!
  return X - X * X2 * R;
}

static double CsmCosPoly(double X) {
  double X2 = X * X;
  double R = 1.0 / 20922789888000.0;      // +1/16!
  R = R * X2 - 1.0 / 87178291200.0;       // -1/14!
  R = R * X2 + 1.0 / 479001600.0;         // +1/12!
  R = R * X2 - 1.0 / 3628800.0;           // -1/10!
  R = R * X2 + 1.0 / 40320.0;             // +1/8!
  R = R * X2 - 1.0 / 720.0;               // -1/6!
  R = R * X2 + 1.0 / 24.0;                // +1/4!
  R = R * X2 - 0.5;                       // -1/2!
  return 1.0 + X2 * R;
}

static void CsmSinCosD(double X, double *SinOut, double *CosOut) {
  if (CsmIsNanD(X) || CsmIsInfD(X)) {
    double Nan = CsmU64ToD(0xFFF8000000000000ULL);
    if (SinOut) *SinOut = Nan;
    if (CosOut) *CosOut = Nan;
    return;
  }
  static const double InvPiO2 = 0.63661977236758134307553505349006;
  static const double PiO2Hi  = 1.57079632673412561417e+00;
  static const double PiO2Lo  = 6.07710050650619224932e-11;
  static const double PiO2Lo2 = 2.02226624879595063154e-21;

  double Kd = CsmRoundEvenD(X * InvPiO2);
  CSM_S64 K = (CsmFabsD(Kd) < 9.0e18) ? (CSM_S64)Kd : 0;
  double R = ((X - Kd * PiO2Hi) - Kd * PiO2Lo) - Kd * PiO2Lo2;
  double S = CsmSinPoly(R);
  double C = CsmCosPoly(R);
  CSM_U32 Q = (CSM_U32)(K & 3);
  double Sv, Cv;
  switch (Q) {
    case 0: Sv =  S; Cv =  C; break;
    case 1: Sv =  C; Cv = -S; break;
    case 2: Sv = -S; Cv = -C; break;
    default: Sv = -C; Cv = S; break;
  }
  if (SinOut) *SinOut = Sv;
  if (CosOut) *CosOut = Cv;
}

static double CsmSinD(double X) {
  double S;
  CsmSinCosD(X, &S, (double *)0);
  return S;
}

static double CsmCosD(double X) {
  double C;
  CsmSinCosD(X, (double *)0, &C);
  return C;
}

static double CsmAtanCore(double Z) {
  // |Z| <= tan(pi/8) ~= 0.41421356237309505
  double Z2 = Z * Z;
  double Sum = 0.0;
  double Term = Z;
  for (int N = 0; N < 14; N++) {
    double Den = (double)(2 * N + 1);
    Sum += ((N & 1) ? -Term : Term) / Den;
    Term *= Z2;
  }
  return Sum;
}

static double CsmAtan2D(double Y, double X) {
  static const double Pi   = 3.1415926535897932384626433832795;
  static const double PiO2 = 1.57079632673412561417e+00 + 6.07710050650619224932e-11;
  static const double PiO4 = 0.78539816339744830961566084581988;
  static const double TanPiO8 = 0.4142135623730950488016887242097;

  if (CsmIsNanD(Y) || CsmIsNanD(X)) {
    return CsmU64ToD(0xFFF8000000000000ULL);
  }
  CSM_BOOL NegY = (CsmDToU64(Y) & 0x8000000000000000ULL) != 0;
  CSM_BOOL NegX = (CsmDToU64(X) & 0x8000000000000000ULL) != 0;

  if (X == 0.0) {
    if (Y == 0.0) {
      double V = NegX ? Pi : 0.0;
      return NegY ? -V : V;
    }
    return NegY ? -PiO2 : PiO2;
  }
  if (Y == 0.0) {
    double V = NegX ? Pi : 0.0;
    return NegY ? -V : V;
  }
  if (CsmIsInfD(Y) && CsmIsInfD(X)) {
    double V = NegX ? (3.0 * PiO4) : PiO4;
    return NegY ? -V : V;
  }
  if (CsmIsInfD(Y)) {
    return NegY ? -PiO2 : PiO2;
  }
  if (CsmIsInfD(X)) {
    double V = NegX ? Pi : 0.0;
    return NegY ? -V : V;
  }

  double Ay = CsmFabsD(Y);
  double Ax = CsmFabsD(X);
  double A;
  if (Ay > Ax) {
    double R = Ax / Ay;
    if (R > TanPiO8) {
      A = PiO4 - CsmAtanCore((R - 1.0) / (R + 1.0));
    } else {
      A = PiO2 - CsmAtanCore(R);
    }
  } else {
    double R = Ay / Ax;
    if (R > TanPiO8) {
      A = PiO4 + CsmAtanCore((R - 1.0) / (R + 1.0));
    } else {
      A = CsmAtanCore(R);
    }
  }
  if (NegX) {
    A = Pi - A;
  }
  return NegY ? -A : A;
}

static double CsmLog2D(double X) {
  if (CsmIsNanD(X)) {
    return CsmU64ToD(CsmDToU64(X) | 0x0008000000000000ULL);
  }
  if (X == 0.0) {
    return CsmU64ToD(0xFFF0000000000000ULL);  // -Inf
  }
  if (X < 0.0) {
    return CsmU64ToD(0xFFF8000000000000ULL);  // -QNaN
  }
  if (CsmIsInfD(X)) {
    return X;
  }

  CSM_U64 U = CsmDToU64(X);
  CSM_S32 Exp = (CSM_S32)((U >> 52) & 0x7FFu) - 1023;
  if (Exp == -1023) {
    X *= 18014398509481984.0;  // 2^54
    U = CsmDToU64(X);
    Exp = (CSM_S32)((U >> 52) & 0x7FFu) - 1023 - 54;
  }
  double M = CsmU64ToD((U & 0x000FFFFFFFFFFFFFULL) | (1023ULL << 52));
  if (M >= 1.4142135623730950488) {
    M *= 0.5;
    Exp++;
  }
  double S = (M - 1.0) / (M + 1.0);
  double S2 = S * S;
  double Poly = 1.0 / 17.0;
  Poly = Poly * S2 + 1.0 / 15.0;
  Poly = Poly * S2 + 1.0 / 13.0;
  Poly = Poly * S2 + 1.0 / 11.0;
  Poly = Poly * S2 + 1.0 / 9.0;
  Poly = Poly * S2 + 1.0 / 7.0;
  Poly = Poly * S2 + 1.0 / 5.0;
  Poly = Poly * S2 + 1.0 / 3.0;
  Poly = Poly * S2 + 1.0;
  double LnM = 2.0 * S * Poly;
  static const double Log2E = 1.44269504088896340735992468100189;
  return (double)Exp + LnM * Log2E;
}

static double CsmExp2D(double X) {
  if (CsmIsNanD(X)) {
    return CsmU64ToD(CsmDToU64(X) | 0x0008000000000000ULL);
  }
  if (X >= 1024.0) {
    return CsmU64ToD(0x7FF0000000000000ULL);
  }
  if (X <= -1075.0) {
    return 0.0;
  }

  double Kd = CsmRoundEvenD(X);
  CSM_S32 K = (CSM_S32)Kd;
  double F = X - Kd;
  static const double Ln2 = 0.69314718055994530941723212145818;
  double U = F * Ln2;
  double P = 1.0 / 479001600.0;  // 1/12!
  P = P * U + 1.0 / 39916800.0;
  P = P * U + 1.0 / 3628800.0;
  P = P * U + 1.0 / 362880.0;
  P = P * U + 1.0 / 40320.0;
  P = P * U + 1.0 / 5040.0;
  P = P * U + 1.0 / 720.0;
  P = P * U + 1.0 / 120.0;
  P = P * U + 1.0 / 24.0;
  P = P * U + 1.0 / 6.0;
  P = P * U + 0.5;
  P = P * U + 1.0;
  P = P * U + 1.0;

  // Scale P by 2^K via two balanced normal powers of two (handles K=1024 and subnormals)
  CSM_S32 K1 = K / 2;
  CSM_S32 K2 = K - K1;
  double S1 = CsmU64ToD((CSM_U64)(CSM_U32)(K1 + 1023) << 52);
  double S2 = CsmU64ToD((CSM_U64)(CSM_U32)(K2 + 1023) << 52);
  return (P * S1) * S2;
}

static CSM_S16 CsmDoubleToS16(double D, CSM_U32 Rc) {
  double R = CsmRoundWithRcD(D, Rc);
  if (CsmIsNanD(R) || R < -32768.0 || R >= 32768.0) {
    return (CSM_S16)(CSM_U16)0x8000u;
  }
  return (CSM_S16)R;
}

static CSM_S32 CsmDoubleToS32(double D, CSM_U32 Rc) {
  double R = CsmRoundWithRcD(D, Rc);
  if (CsmIsNanD(R) || R < -2147483648.0 || R >= 2147483648.0) {
    return (CSM_S32)(CSM_U32)0x80000000u;
  }
  return (CSM_S32)R;
}

static CSM_S64 CsmDoubleToS64(double D, CSM_U32 Rc) {
  double R = CsmRoundWithRcD(D, Rc);
  if (CsmIsNanD(R) || R < -9223372036854775808.0 || R >= 9223372036854775808.0) {
    return (CSM_S64)0x8000000000000000ULL;
  }
  return (CSM_S64)R;
}

// ---------------------------------------------------------------------------
// Exact IEEE 80-bit Extended Precision <-> 64-bit Double Conversion
// ---------------------------------------------------------------------------

static double CsmLoadF80(const CSM_U8 Bytes[10]) {
  CSM_U64 Mant = CsmReadLe64(Bytes);
  CSM_U16 SignExp = CsmReadLe16(Bytes + 8);
  CSM_U64 Sign = ((CSM_U64)(SignExp >> 15)) << 63;
  CSM_U32 Exp = (CSM_U32)(SignExp & 0x7FFFu);

  if (Exp == 0) {
    // Zero or 80-bit denormal (far below double subnormal range)
    return CsmU64ToD(Sign);
  }
  if (Exp == 0x7FFFu) {
    if ((Mant & 0x7FFFFFFFFFFFFFFFULL) == 0) {
      return CsmU64ToD(Sign | 0x7FF0000000000000ULL);
    }
    // Preserve NaN payload bits losslessly (supports MMX bit-exact FXRSTOR too)
    CSM_U64 Payload = (Mant >> 11) & 0x000FFFFFFFFFFFFFULL;
    if (Payload == 0) {
      Payload = 0x0008000000000000ULL;
    }
    return CsmU64ToD(Sign | 0x7FF0000000000000ULL | Payload);
  }

  // Normalize unnormals if integer bit is clear
  if (Mant == 0) {
    return CsmU64ToD(Sign);
  }
  while ((Mant & 0x8000000000000000ULL) == 0 && Exp > 0) {
    Mant <<= 1;
    Exp--;
  }

  CSM_S32 NewExp = (CSM_S32)Exp - 16383 + 1023;
  if (NewExp >= 2047) {
    return CsmU64ToD(Sign | 0x7FF0000000000000ULL);
  }
  if (NewExp <= 0) {
    CSM_U32 Shift = (CSM_U32)(1 - NewExp) + 11u;
    if (Shift >= 64u) {
      return CsmU64ToD(Sign);
    }
    CSM_U64 Frac = Mant >> Shift;
    CSM_U64 Half = 1ULL << (Shift - 1u);
    CSM_U64 Rem = Mant & ((1ULL << Shift) - 1ULL);
    if (Rem > Half || (Rem == Half && (Frac & 1ULL))) {
      Frac++;
    }
    return CsmU64ToD(Sign | Frac);
  }

  CSM_U64 Frac = (Mant >> 11) & 0x000FFFFFFFFFFFFFULL;
  CSM_U64 RoundBit = (Mant >> 10) & 1ULL;
  CSM_U64 Sticky = (Mant & 0x3FFULL) != 0;
  if (RoundBit && (Sticky || (Frac & 1ULL))) {
    Frac++;
    if (Frac >= (1ULL << 52)) {
      Frac = 0;
      NewExp++;
      if (NewExp >= 2047) {
        return CsmU64ToD(Sign | 0x7FF0000000000000ULL);
      }
    }
  }
  return CsmU64ToD(Sign | ((CSM_U64)(CSM_U32)NewExp << 52) | Frac);
}

static void CsmStoreF80(double D, CSM_U8 Bytes[10]) {
  CSM_U64 U = CsmDToU64(D);
  CSM_U16 Sign = (CSM_U16)((U >> 63) << 15);
  CSM_U32 Exp = (CSM_U32)((U >> 52) & 0x7FFu);
  CSM_U64 Frac = U & 0x000FFFFFFFFFFFFFULL;
  CSM_U64 Mant;
  CSM_U16 Exp80;

  if (Exp == 0) {
    if (Frac == 0) {
      Mant = 0;
      Exp80 = 0;
    } else {
      CSM_S32 E = 16383 - 1022;
      while ((Frac & (1ULL << 52)) == 0) {
        Frac <<= 1;
        E--;
      }
      Exp80 = (CSM_U16)E;
      Mant = Frac << 11;
    }
  } else if (Exp == 0x7FFu) {
    Exp80 = 0x7FFFu;
    if (Frac == 0) {
      Mant = 0x8000000000000000ULL;
    } else {
      Mant = 0x8000000000000000ULL | (Frac << 11);
    }
  } else {
    Exp80 = (CSM_U16)(Exp - 1023u + 16383u);
    Mant = 0x8000000000000000ULL | (Frac << 11);
  }

  CsmWriteLe64(Bytes, Mant);
  CsmWriteLe16(Bytes + 8, (CSM_U16)(Sign | Exp80));
}

// ---------------------------------------------------------------------------
// Local Fetch & ModR/M+SIB Decoder for x87 & SSE
// ---------------------------------------------------------------------------

typedef struct {
  CSM_U8     Mod;
  CSM_U8     Reg;      // With REX.R (0..15)
  CSM_U8     Rm;       // With REX.B (0..15)
  CSM_U8     RawReg;   // Raw ModR/M reg field (0..7)
  CSM_BOOL   IsMem;
  CSM_BOOL   IsRipRel;
  X86_SEG_ID Seg;
  CSM_U64    Addr;     // EA, or sign-extended disp32 if IsRipRel
} SSE_MODRM;

static CSM_BOOL SseFetch8(CSM_MACHINE *M, CSM_U64 *CurRip, CSM_U8 *Out) {
  if (!CsmFetchBytes(M, *CurRip, 1, Out)) {
    return CSM_FALSE;
  }
  *CurRip += 1;
  return CSM_TRUE;
}

static CSM_BOOL SseFetch16(CSM_MACHINE *M, CSM_U64 *CurRip, CSM_U16 *Out) {
  CSM_U8 Buf[2];
  if (!CsmFetchBytes(M, *CurRip, 2, Buf)) {
    return CSM_FALSE;
  }
  *CurRip += 2;
  *Out = CsmReadLe16(Buf);
  return CSM_TRUE;
}

static CSM_BOOL SseFetch32(CSM_MACHINE *M, CSM_U64 *CurRip, CSM_U32 *Out) {
  CSM_U8 Buf[4];
  if (!CsmFetchBytes(M, *CurRip, 4, Buf)) {
    return CSM_FALSE;
  }
  *CurRip += 4;
  *Out = CsmReadLe32(Buf);
  return CSM_TRUE;
}

static CSM_BOOL SseDecodeModRm(CSM_MACHINE *M, CSM_U64 *CurRip, CSM_U32 AddrSize,
                               CSM_U8 Rex, X86_SEG_ID SegOvr, SSE_MODRM *Out) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_BOOL Is64 = (Cpu->ModeFlags & CSM_MODE_CS64) != 0;
  CSM_U8 ModRm;
  if (!SseFetch8(M, CurRip, &ModRm)) {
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
      if (!SseFetch16(M, CurRip, &D16)) return CSM_FALSE;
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
        if (!SseFetch8(M, CurRip, &D8)) return CSM_FALSE;
        Disp = (CSM_U16)(CSM_S16)(CSM_S8)D8;
      } else if (Mod == 2u) {
        if (!SseFetch16(M, CurRip, &Disp)) return CSM_FALSE;
      }
      Ea = (CSM_U16)(Base + Disp);
    }
  } else {
    if (RawRm == 4u) {
      CSM_U8 Sib;
      if (!SseFetch8(M, CurRip, &Sib)) return CSM_FALSE;
      CSM_U8 Scale = (Sib >> 6) & 3u;
      CSM_U8 RawIdx = (Sib >> 3) & 7u;
      CSM_U8 RawBase = Sib & 7u;
      CSM_U8 Idx = RawIdx | ((Rex & 2u) ? 8u : 0u);
      CSM_U8 BaseReg = RawBase | ((Rex & 1u) ? 8u : 0u);

      CSM_U64 BaseVal = 0;
      CSM_S64 Disp = 0;
      if (Mod == 0u && RawBase == 5u) {
        CSM_U32 D32;
        if (!SseFetch32(M, CurRip, &D32)) return CSM_FALSE;
        Disp = (CSM_S64)(CSM_S32)D32;
      } else {
        BaseVal = (AddrSize == 4u) ? (CSM_U64)(CSM_U32)Cpu->Regs[BaseReg] : Cpu->Regs[BaseReg];
        if (BaseReg == X86_RSP || (Mod != 0u && BaseReg == X86_RBP)) {
          DefSeg = X86_SEG_SS;
        }
        if (Mod == 1u) {
          CSM_U8 D8;
          if (!SseFetch8(M, CurRip, &D8)) return CSM_FALSE;
          Disp = (CSM_S64)(CSM_S8)D8;
        } else if (Mod == 2u) {
          CSM_U32 D32;
          if (!SseFetch32(M, CurRip, &D32)) return CSM_FALSE;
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
      if (!SseFetch32(M, CurRip, &D32)) return CSM_FALSE;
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
        if (!SseFetch8(M, CurRip, &D8)) return CSM_FALSE;
        Disp = (CSM_S64)(CSM_S8)D8;
      } else if (Mod == 2u) {
        CSM_U32 D32;
        if (!SseFetch32(M, CurRip, &D32)) return CSM_FALSE;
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

static inline CSM_U64 SseResolveEa(const SSE_MODRM *Mrm, CSM_U64 NextRip, CSM_U32 AddrSize) {
  if (!Mrm->IsRipRel) {
    return Mrm->Addr;
  }
  CSM_U64 Ea = NextRip + Mrm->Addr;
  if (AddrSize == 4u) {
    Ea &= 0xFFFFFFFFULL;
  }
  return Ea;
}

// ---------------------------------------------------------------------------
// x87 FPU Stack & Tag Helpers
// ---------------------------------------------------------------------------

static inline CSM_U32 FpuTop(const CSM_CPU_STATE *Cpu) {
  return (CSM_U32)((Cpu->FpuSw >> 11) & 7u);
}

static inline void FpuSetTop(CSM_CPU_STATE *Cpu, CSM_U32 Top) {
  Cpu->FpuSw = (CSM_U16)((Cpu->FpuSw & ~(7u << 11)) | ((Top & 7u) << 11));
}

static inline CSM_U32 FpuPhysIdx(const CSM_CPU_STATE *Cpu, CSM_U32 StIdx) {
  return (FpuTop(Cpu) + StIdx) & 7u;
}

static inline void FpuSetTagVal(CSM_CPU_STATE *Cpu, CSM_U32 Phys, double Val) {
  CSM_U32 Tag;
  if (CsmIsNanD(Val) || CsmIsInfD(Val)) {
    Tag = 2u;
  } else if (Val == 0.0) {
    Tag = 1u;
  } else {
    Tag = 0u;
  }
  CSM_U32 Shift = Phys * 2u;
  Cpu->FpuTw = (CSM_U16)((Cpu->FpuTw & ~(3u << Shift)) | (Tag << Shift));
}

static inline void FpuSetTagEmpty(CSM_CPU_STATE *Cpu, CSM_U32 Phys) {
  CSM_U32 Shift = Phys * 2u;
  Cpu->FpuTw = (CSM_U16)(Cpu->FpuTw | (3u << Shift));
}

static inline CSM_U32 FpuGetTag(const CSM_CPU_STATE *Cpu, CSM_U32 Phys) {
  return (CSM_U32)((Cpu->FpuTw >> (Phys * 2u)) & 3u);
}

static inline double FpuSt(const CSM_CPU_STATE *Cpu, CSM_U32 I) {
  return Cpu->FpuRegs[FpuPhysIdx(Cpu, I)];
}

static inline void FpuSetSt(CSM_CPU_STATE *Cpu, CSM_U32 I, double Val) {
  CSM_U32 P = FpuPhysIdx(Cpu, I);
  Cpu->FpuRegs[P] = Val;
  FpuSetTagVal(Cpu, P, Val);
}

static inline void FpuPush(CSM_CPU_STATE *Cpu, double Val) {
  CSM_U32 NewTop = (FpuTop(Cpu) - 1u) & 7u;
  FpuSetTop(Cpu, NewTop);
  Cpu->FpuRegs[NewTop] = Val;
  FpuSetTagVal(Cpu, NewTop, Val);
}

static inline void FpuPop(CSM_CPU_STATE *Cpu) {
  CSM_U32 Top = FpuTop(Cpu);
  FpuSetTagEmpty(Cpu, Top);
  FpuSetTop(Cpu, (Top + 1u) & 7u);
}

static void FpuSetCondSw(CSM_CPU_STATE *Cpu, double A, double B) {
  // Clear C0(8), C1(9), C2(10), C3(14)
  Cpu->FpuSw &= (CSM_U16)~0x4700u;
  if (CsmIsNanD(A) || CsmIsNanD(B)) {
    Cpu->FpuSw |= 0x4500u;  // C3=1, C2=1, C0=1
  } else if (A < B) {
    Cpu->FpuSw |= 0x0100u;  // C0=1
  } else if (A == B) {
    Cpu->FpuSw |= 0x4000u;  // C3=1
  }
}

static void FpuSetCondFlags(CSM_CPU_STATE *Cpu, double A, double B) {
  Cpu->Rflags &= ~(X86_FLAG_ZF | X86_FLAG_PF | X86_FLAG_CF |
                   X86_FLAG_OF | X86_FLAG_SF | X86_FLAG_AF);
  if (CsmIsNanD(A) || CsmIsNanD(B)) {
    Cpu->Rflags |= (X86_FLAG_ZF | X86_FLAG_PF | X86_FLAG_CF);
  } else if (A < B) {
    Cpu->Rflags |= X86_FLAG_CF;
  } else if (A == B) {
    Cpu->Rflags |= X86_FLAG_ZF;
  }
}

static double FpuLoadBcd80(const CSM_U8 B[10]) {
  CSM_U64 Val = 0;
  for (int I = 8; I >= 0; I--) {
    CSM_U32 Hi = (B[I] >> 4) & 0xFu;
    CSM_U32 Lo = B[I] & 0xFu;
    Val = Val * 100ULL + (CSM_U64)(Hi * 10u + Lo);
  }
  double D = (double)Val;
  return (B[9] & 0x80u) ? -D : D;
}

static void FpuStoreBcd80(double D, CSM_U32 Rc, CSM_U8 B[10]) {
  CsmZeroMem(B, 10);
  double R = CsmRoundWithRcD(D, Rc);
  if (CsmIsNanD(R) || CsmFabsD(R) >= 1.0e18) {
    B[9] = 0xFFu;
    B[8] = 0xC0u;
    return;
  }
  CSM_BOOL Neg = (CsmDToU64(R) & 0x8000000000000000ULL) != 0;
  CSM_U64 Val = (CSM_U64)CsmFabsD(R);
  for (int I = 0; I < 9; I++) {
    CSM_U32 Pair = (CSM_U32)(Val % 100ULL);
    Val /= 100ULL;
    B[I] = (CSM_U8)(((Pair / 10u) << 4) | (Pair % 10u));
  }
  B[9] = Neg ? 0x80u : 0x00u;
}

static CSM_BOOL FpuSaveEnv(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U64 Ea, CSM_BOOL Is32) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if (Is32) {
    CSM_U8 Env[28];
    CsmZeroMem(Env, sizeof(Env));
    CsmWriteLe16(Env + 0,  Cpu->FpuCw);
    CsmWriteLe16(Env + 4,  Cpu->FpuSw);
    CsmWriteLe16(Env + 8,  Cpu->FpuTw);
    CsmWriteLe32(Env + 12, (CSM_U32)Cpu->FpuIp);
    CsmWriteLe16(Env + 16, (CSM_U16)(Cpu->FpuIp >> 32));
    CsmWriteLe16(Env + 18, Cpu->FpuOp);
    CsmWriteLe32(Env + 20, (CSM_U32)Cpu->FpuDp);
    CsmWriteLe16(Env + 24, (CSM_U16)(Cpu->FpuDp >> 32));
    return CsmMemWrite(M, Seg, Ea, 28, Env);
  } else {
    CSM_U8 Env[14];
    CsmZeroMem(Env, sizeof(Env));
    CsmWriteLe16(Env + 0,  Cpu->FpuCw);
    CsmWriteLe16(Env + 2,  Cpu->FpuSw);
    CsmWriteLe16(Env + 4,  Cpu->FpuTw);
    CsmWriteLe16(Env + 6,  (CSM_U16)Cpu->FpuIp);
    CsmWriteLe16(Env + 8,  (CSM_U16)((Cpu->FpuOp & 0x7FFu) | ((Cpu->FpuIp >> 4) & 0xF000u)));
    CsmWriteLe16(Env + 10, (CSM_U16)Cpu->FpuDp);
    CsmWriteLe16(Env + 12, (CSM_U16)((Cpu->FpuDp >> 4) & 0xF000u));
    return CsmMemWrite(M, Seg, Ea, 14, Env);
  }
}

static CSM_BOOL FpuLoadEnv(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U64 Ea, CSM_BOOL Is32) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if (Is32) {
    CSM_U8 Env[28];
    if (!CsmMemRead(M, Seg, Ea, 28, Env)) return CSM_FALSE;
    Cpu->FpuCw = CsmReadLe16(Env + 0);
    Cpu->FpuSw = CsmReadLe16(Env + 4);
    Cpu->FpuTw = CsmReadLe16(Env + 8);
    Cpu->FpuIp = (CSM_U64)CsmReadLe32(Env + 12) | ((CSM_U64)CsmReadLe16(Env + 16) << 32);
    Cpu->FpuOp = CsmReadLe16(Env + 18);
    Cpu->FpuDp = (CSM_U64)CsmReadLe32(Env + 20) | ((CSM_U64)CsmReadLe16(Env + 24) << 32);
  } else {
    CSM_U8 Env[14];
    if (!CsmMemRead(M, Seg, Ea, 14, Env)) return CSM_FALSE;
    Cpu->FpuCw = CsmReadLe16(Env + 0);
    Cpu->FpuSw = CsmReadLe16(Env + 2);
    Cpu->FpuTw = CsmReadLe16(Env + 4);
    Cpu->FpuIp = CsmReadLe16(Env + 6);
    Cpu->FpuOp = CsmReadLe16(Env + 8) & 0x7FFu;
    Cpu->FpuDp = CsmReadLe16(Env + 10);
  }
  return CSM_TRUE;
}

// ---------------------------------------------------------------------------
// Public API: CsmExecX87
// ---------------------------------------------------------------------------

CSM_BOOL CsmExecX87(CSM_MACHINE *M, CSM_U8 Opcode, CSM_U64 StartRip, CSM_U64 *CurRip,
                    X86_SEG_ID SegOvr, CSM_U32 AddrSize, CSM_U8 Rex) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);

  // Check CR0.EM / CR0.TS -> #NM (Device Not Available)
  if ((Cpu->Cr0 & (X86_CR0_EM | X86_CR0_TS)) != 0) {
    CsmRaiseException(M, X86_EXC_NM, CSM_FALSE, 0);
    return CSM_FALSE;
  }

  SSE_MODRM Mrm;
  if (!SseDecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) {
    return CSM_FALSE;
  }

  CSM_U32 Rc = (CSM_U32)((Cpu->FpuCw >> 10) & 3u);
  CSM_U8 Mod = Mrm.Mod;
  CSM_U8 Reg = Mrm.RawReg;
  CSM_U8 Rm = Mrm.Rm & 7u;  // x87 stack index ignores REX.B
  CSM_U64 Ea = Mrm.IsMem ? SseResolveEa(&Mrm, *CurRip, AddrSize) : 0;

  // Track last non-control FPU instruction pointer
  CSM_BOOL IsCtrl = (Opcode == 0xD9 && Mrm.IsMem && (Reg == 4 || Reg == 5 || Reg == 6 || Reg == 7)) ||
                    (Opcode == 0xDB && !Mrm.IsMem && (Reg == 4)) ||
                    (Opcode == 0xDD && Mrm.IsMem && (Reg == 4 || Reg == 6 || Reg == 7)) ||
                    (Opcode == 0xDF && !Mrm.IsMem && Reg == 4 && Rm == 0);
  if (!IsCtrl) {
    Cpu->FpuIp = StartRip;
    Cpu->FpuOp = (CSM_U16)(((CSM_U16)(Opcode & 7u) << 8) | ((CSM_U16)Mod << 6) | ((CSM_U16)Reg << 3) | Rm);
    if (Mrm.IsMem) {
      Cpu->FpuDp = Ea;
    }
  }

  if (Mrm.IsMem) {
    switch (Opcode) {
      case 0xD8: {  // m32fp ALU
        CSM_U8 B[4];
        if (!CsmMemRead(M, Mrm.Seg, Ea, 4, B)) return CSM_FALSE;
        double Val = (double)CsmU32ToF(CsmReadLe32(B));
        double St0 = FpuSt(Cpu, 0);
        switch (Reg) {
          case 0: FpuSetSt(Cpu, 0, St0 + Val); break;
          case 1: FpuSetSt(Cpu, 0, St0 * Val); break;
          case 2: FpuSetCondSw(Cpu, St0, Val); break;
          case 3: FpuSetCondSw(Cpu, St0, Val); FpuPop(Cpu); break;
          case 4: FpuSetSt(Cpu, 0, St0 - Val); break;
          case 5: FpuSetSt(Cpu, 0, Val - St0); break;
          case 6: FpuSetSt(Cpu, 0, St0 / Val); break;
          case 7: FpuSetSt(Cpu, 0, Val / St0); break;
        }
        return CSM_TRUE;
      }

      case 0xD9: {
        switch (Reg) {
          case 0: {  // FLD m32fp
            CSM_U8 B[4];
            if (!CsmMemRead(M, Mrm.Seg, Ea, 4, B)) return CSM_FALSE;
            FpuPush(Cpu, (double)CsmU32ToF(CsmReadLe32(B)));
            return CSM_TRUE;
          }
          case 2:
          case 3: {  // FST / FSTP m32fp
            CSM_U8 B[4];
            float F = (float)FpuSt(Cpu, 0);
            CsmWriteLe32(B, CsmFToU32(F));
            if (!CsmMemWrite(M, Mrm.Seg, Ea, 4, B)) return CSM_FALSE;
            if (Reg == 3) FpuPop(Cpu);
            return CSM_TRUE;
          }
          case 4:  // FLDENV
            return FpuLoadEnv(M, Mrm.Seg, Ea, (Cpu->ModeFlags & (CSM_MODE_CS32 | CSM_MODE_CS64)) != 0);
          case 5: {  // FLDCW m16
            CSM_U8 B[2];
            if (!CsmMemRead(M, Mrm.Seg, Ea, 2, B)) return CSM_FALSE;
            Cpu->FpuCw = CsmReadLe16(B);
            return CSM_TRUE;
          }
          case 6:  // FNSTENV
            return FpuSaveEnv(M, Mrm.Seg, Ea, (Cpu->ModeFlags & (CSM_MODE_CS32 | CSM_MODE_CS64)) != 0);
          case 7: {  // FNSTCW m16
            CSM_U8 B[2];
            CsmWriteLe16(B, Cpu->FpuCw);
            return CsmMemWrite(M, Mrm.Seg, Ea, 2, B);
          }
          default:
            CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
            return CSM_FALSE;
        }
      }

      case 0xDA: {  // m32int ALU
        CSM_U8 B[4];
        if (!CsmMemRead(M, Mrm.Seg, Ea, 4, B)) return CSM_FALSE;
        double Val = (double)(CSM_S32)CsmReadLe32(B);
        double St0 = FpuSt(Cpu, 0);
        switch (Reg) {
          case 0: FpuSetSt(Cpu, 0, St0 + Val); break;
          case 1: FpuSetSt(Cpu, 0, St0 * Val); break;
          case 2: FpuSetCondSw(Cpu, St0, Val); break;
          case 3: FpuSetCondSw(Cpu, St0, Val); FpuPop(Cpu); break;
          case 4: FpuSetSt(Cpu, 0, St0 - Val); break;
          case 5: FpuSetSt(Cpu, 0, Val - St0); break;
          case 6: FpuSetSt(Cpu, 0, St0 / Val); break;
          case 7: FpuSetSt(Cpu, 0, Val / St0); break;
        }
        return CSM_TRUE;
      }

      case 0xDB: {
        switch (Reg) {
          case 0: {  // FILD m32int
            CSM_U8 B[4];
            if (!CsmMemRead(M, Mrm.Seg, Ea, 4, B)) return CSM_FALSE;
            FpuPush(Cpu, (double)(CSM_S32)CsmReadLe32(B));
            return CSM_TRUE;
          }
          case 1: {  // FISTTP m32int (SSE3 truncate)
            CSM_U8 B[4];
            CSM_S32 V = CsmDoubleToS32(FpuSt(Cpu, 0), 3u);
            CsmWriteLe32(B, (CSM_U32)V);
            if (!CsmMemWrite(M, Mrm.Seg, Ea, 4, B)) return CSM_FALSE;
            FpuPop(Cpu);
            return CSM_TRUE;
          }
          case 2:
          case 3: {  // FIST / FISTP m32int
            CSM_U8 B[4];
            CSM_S32 V = CsmDoubleToS32(FpuSt(Cpu, 0), Rc);
            CsmWriteLe32(B, (CSM_U32)V);
            if (!CsmMemWrite(M, Mrm.Seg, Ea, 4, B)) return CSM_FALSE;
            if (Reg == 3) FpuPop(Cpu);
            return CSM_TRUE;
          }
          case 5: {  // FLD m80fp
            CSM_U8 B[10];
            if (!CsmMemRead(M, Mrm.Seg, Ea, 10, B)) return CSM_FALSE;
            FpuPush(Cpu, CsmLoadF80(B));
            return CSM_TRUE;
          }
          case 7: {  // FSTP m80fp
            CSM_U8 B[10];
            CsmStoreF80(FpuSt(Cpu, 0), B);
            if (!CsmMemWrite(M, Mrm.Seg, Ea, 10, B)) return CSM_FALSE;
            FpuPop(Cpu);
            return CSM_TRUE;
          }
          default:
            CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
            return CSM_FALSE;
        }
      }

      case 0xDC: {  // m64fp ALU
        CSM_U8 B[8];
        if (!CsmMemRead(M, Mrm.Seg, Ea, 8, B)) return CSM_FALSE;
        double Val = CsmU64ToD(CsmReadLe64(B));
        double St0 = FpuSt(Cpu, 0);
        switch (Reg) {
          case 0: FpuSetSt(Cpu, 0, St0 + Val); break;
          case 1: FpuSetSt(Cpu, 0, St0 * Val); break;
          case 2: FpuSetCondSw(Cpu, St0, Val); break;
          case 3: FpuSetCondSw(Cpu, St0, Val); FpuPop(Cpu); break;
          case 4: FpuSetSt(Cpu, 0, St0 - Val); break;
          case 5: FpuSetSt(Cpu, 0, Val - St0); break;
          case 6: FpuSetSt(Cpu, 0, St0 / Val); break;
          case 7: FpuSetSt(Cpu, 0, Val / St0); break;
        }
        return CSM_TRUE;
      }

      case 0xDD: {
        switch (Reg) {
          case 0: {  // FLD m64fp
            CSM_U8 B[8];
            if (!CsmMemRead(M, Mrm.Seg, Ea, 8, B)) return CSM_FALSE;
            FpuPush(Cpu, CsmU64ToD(CsmReadLe64(B)));
            return CSM_TRUE;
          }
          case 1: {  // FISTTP m64int
            CSM_U8 B[8];
            CSM_S64 V = CsmDoubleToS64(FpuSt(Cpu, 0), 3u);
            CsmWriteLe64(B, (CSM_U64)V);
            if (!CsmMemWrite(M, Mrm.Seg, Ea, 8, B)) return CSM_FALSE;
            FpuPop(Cpu);
            return CSM_TRUE;
          }
          case 2:
          case 3: {  // FST / FSTP m64fp
            CSM_U8 B[8];
            CsmWriteLe64(B, CsmDToU64(FpuSt(Cpu, 0)));
            if (!CsmMemWrite(M, Mrm.Seg, Ea, 8, B)) return CSM_FALSE;
            if (Reg == 3) FpuPop(Cpu);
            return CSM_TRUE;
          }
          case 4: {  // FRSTOR
            CSM_BOOL Is32 = (Cpu->ModeFlags & (CSM_MODE_CS32 | CSM_MODE_CS64)) != 0;
            CSM_U32 EnvSz = Is32 ? 28u : 14u;
            if (!FpuLoadEnv(M, Mrm.Seg, Ea, Is32)) return CSM_FALSE;
            CSM_U8 Regs[80];
            if (!CsmMemRead(M, Mrm.Seg, Ea + EnvSz, 80, Regs)) return CSM_FALSE;
            CSM_U32 Top = FpuTop(Cpu);
            for (CSM_U32 I = 0; I < 8; I++) {
              Cpu->FpuRegs[(Top + I) & 7u] = CsmLoadF80(Regs + I * 10u);
            }
            return CSM_TRUE;
          }
          case 6: {  // FNSAVE
            CSM_BOOL Is32 = (Cpu->ModeFlags & (CSM_MODE_CS32 | CSM_MODE_CS64)) != 0;
            CSM_U32 EnvSz = Is32 ? 28u : 14u;
            if (!FpuSaveEnv(M, Mrm.Seg, Ea, Is32)) return CSM_FALSE;
            CSM_U8 Regs[80];
            CSM_U32 Top = FpuTop(Cpu);
            for (CSM_U32 I = 0; I < 8; I++) {
              CsmStoreF80(Cpu->FpuRegs[(Top + I) & 7u], Regs + I * 10u);
            }
            if (!CsmMemWrite(M, Mrm.Seg, Ea + EnvSz, 80, Regs)) return CSM_FALSE;
            // FNSAVE re-initializes FPU state after saving
            Cpu->FpuCw = 0x037Fu;
            Cpu->FpuSw = 0x0000u;
            Cpu->FpuTw = 0xFFFFu;
            Cpu->FpuOp = 0;
            Cpu->FpuIp = 0;
            Cpu->FpuDp = 0;
            return CSM_TRUE;
          }
          case 7: {  // FNSTSW m16
            CSM_U8 B[2];
            CsmWriteLe16(B, Cpu->FpuSw);
            return CsmMemWrite(M, Mrm.Seg, Ea, 2, B);
          }
          default:
            CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
            return CSM_FALSE;
        }
      }

      case 0xDE: {  // m16int ALU
        CSM_U8 B[2];
        if (!CsmMemRead(M, Mrm.Seg, Ea, 2, B)) return CSM_FALSE;
        double Val = (double)(CSM_S16)CsmReadLe16(B);
        double St0 = FpuSt(Cpu, 0);
        switch (Reg) {
          case 0: FpuSetSt(Cpu, 0, St0 + Val); break;
          case 1: FpuSetSt(Cpu, 0, St0 * Val); break;
          case 2: FpuSetCondSw(Cpu, St0, Val); break;
          case 3: FpuSetCondSw(Cpu, St0, Val); FpuPop(Cpu); break;
          case 4: FpuSetSt(Cpu, 0, St0 - Val); break;
          case 5: FpuSetSt(Cpu, 0, Val - St0); break;
          case 6: FpuSetSt(Cpu, 0, St0 / Val); break;
          case 7: FpuSetSt(Cpu, 0, Val / St0); break;
        }
        return CSM_TRUE;
      }

      case 0xDF: {
        switch (Reg) {
          case 0: {  // FILD m16int
            CSM_U8 B[2];
            if (!CsmMemRead(M, Mrm.Seg, Ea, 2, B)) return CSM_FALSE;
            FpuPush(Cpu, (double)(CSM_S16)CsmReadLe16(B));
            return CSM_TRUE;
          }
          case 1: {  // FISTTP m16int
            CSM_U8 B[2];
            CSM_S16 V = CsmDoubleToS16(FpuSt(Cpu, 0), 3u);
            CsmWriteLe16(B, (CSM_U16)V);
            if (!CsmMemWrite(M, Mrm.Seg, Ea, 2, B)) return CSM_FALSE;
            FpuPop(Cpu);
            return CSM_TRUE;
          }
          case 2:
          case 3: {  // FIST / FISTP m16int
            CSM_U8 B[2];
            CSM_S16 V = CsmDoubleToS16(FpuSt(Cpu, 0), Rc);
            CsmWriteLe16(B, (CSM_U16)V);
            if (!CsmMemWrite(M, Mrm.Seg, Ea, 2, B)) return CSM_FALSE;
            if (Reg == 3) FpuPop(Cpu);
            return CSM_TRUE;
          }
          case 4: {  // FBLD m80bcd
            CSM_U8 B[10];
            if (!CsmMemRead(M, Mrm.Seg, Ea, 10, B)) return CSM_FALSE;
            FpuPush(Cpu, FpuLoadBcd80(B));
            return CSM_TRUE;
          }
          case 5: {  // FILD m64int
            CSM_U8 B[8];
            if (!CsmMemRead(M, Mrm.Seg, Ea, 8, B)) return CSM_FALSE;
            FpuPush(Cpu, (double)(CSM_S64)CsmReadLe64(B));
            return CSM_TRUE;
          }
          case 6: {  // FBSTP m80bcd
            CSM_U8 B[10];
            FpuStoreBcd80(FpuSt(Cpu, 0), Rc, B);
            if (!CsmMemWrite(M, Mrm.Seg, Ea, 10, B)) return CSM_FALSE;
            FpuPop(Cpu);
            return CSM_TRUE;
          }
          case 7: {  // FISTP m64int
            CSM_U8 B[8];
            CSM_S64 V = CsmDoubleToS64(FpuSt(Cpu, 0), Rc);
            CsmWriteLe64(B, (CSM_U64)V);
            if (!CsmMemWrite(M, Mrm.Seg, Ea, 8, B)) return CSM_FALSE;
            FpuPop(Cpu);
            return CSM_TRUE;
          }
          default:
            CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
            return CSM_FALSE;
        }
      }

      default:
        CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
        return CSM_FALSE;
    }
  }

  // Register-form x87 instructions (Mod == 3)
  CSM_U8 ModRmByte = (CSM_U8)((3u << 6) | (Reg << 3) | Rm);
  switch (Opcode) {
    case 0xD8: {
      double St0 = FpuSt(Cpu, 0);
      double Sti = FpuSt(Cpu, Rm);
      switch (Reg) {
        case 0: FpuSetSt(Cpu, 0, St0 + Sti); break;
        case 1: FpuSetSt(Cpu, 0, St0 * Sti); break;
        case 2: FpuSetCondSw(Cpu, St0, Sti); break;
        case 3: FpuSetCondSw(Cpu, St0, Sti); FpuPop(Cpu); break;
        case 4: FpuSetSt(Cpu, 0, St0 - Sti); break;
        case 5: FpuSetSt(Cpu, 0, Sti - St0); break;
        case 6: FpuSetSt(Cpu, 0, St0 / Sti); break;
        case 7: FpuSetSt(Cpu, 0, Sti / St0); break;
      }
      return CSM_TRUE;
    }

    case 0xD9: {
      if (Reg == 0) {  // FLD ST(i)
        FpuPush(Cpu, FpuSt(Cpu, Rm));
        return CSM_TRUE;
      }
      if (Reg == 1) {  // FXCH ST(i)
        double A = FpuSt(Cpu, 0);
        double B = FpuSt(Cpu, Rm);
        FpuSetSt(Cpu, 0, B);
        FpuSetSt(Cpu, Rm, A);
        return CSM_TRUE;
      }
      if (ModRmByte == 0xD0u) {  // FNOP
        return CSM_TRUE;
      }
      if (Reg == 3) {  // FSTP ST(i) alias (D9 D8+i)
        FpuSetSt(Cpu, Rm, FpuSt(Cpu, 0));
        FpuPop(Cpu);
        return CSM_TRUE;
      }
      switch (ModRmByte) {
        case 0xE0:  // FCHS
          FpuSetSt(Cpu, 0, CsmU64ToD(CsmDToU64(FpuSt(Cpu, 0)) ^ 0x8000000000000000ULL));
          return CSM_TRUE;
        case 0xE1:  // FABS
          FpuSetSt(Cpu, 0, CsmFabsD(FpuSt(Cpu, 0)));
          return CSM_TRUE;
        case 0xE4:  // FTST
          FpuSetCondSw(Cpu, FpuSt(Cpu, 0), 0.0);
          return CSM_TRUE;
        case 0xE5: {  // FXAM
          CSM_U32 P = FpuPhysIdx(Cpu, 0);
          double V = Cpu->FpuRegs[P];
          CSM_U64 U = CsmDToU64(V);
          Cpu->FpuSw &= (CSM_U16)~0x4700u;
          if ((U & 0x8000000000000000ULL) != 0) {
            Cpu->FpuSw |= 0x0200u;  // C1 = sign
          }
          if (FpuGetTag(Cpu, P) == 3u) {
            Cpu->FpuSw |= 0x4100u;  // Empty: C3=1, C2=0, C0=1
          } else if (CsmIsNanD(V)) {
            Cpu->FpuSw |= 0x0100u;  // NaN: C3=0, C2=0, C0=1
          } else if (CsmIsInfD(V)) {
            Cpu->FpuSw |= 0x0500u;  // Inf: C3=0, C2=1, C0=1
          } else if (V == 0.0) {
            Cpu->FpuSw |= 0x4000u;  // Zero: C3=1, C2=0, C0=0
          } else if (((U >> 52) & 0x7FFu) == 0) {
            Cpu->FpuSw |= 0x4400u;  // Denormal: C3=1, C2=1, C0=0
          } else {
            Cpu->FpuSw |= 0x0400u;  // Normal: C3=0, C2=1, C0=0
          }
          return CSM_TRUE;
        }
        case 0xE8: FpuPush(Cpu, 1.0); return CSM_TRUE;                                  // FLD1
        case 0xE9: FpuPush(Cpu, 3.32192809488736234787031942948939); return CSM_TRUE;   // FLDL2T
        case 0xEA: FpuPush(Cpu, 1.44269504088896340735992468100189); return CSM_TRUE;   // FLDL2E
        case 0xEB: FpuPush(Cpu, 3.14159265358979323846264338327950); return CSM_TRUE;   // FLDPI
        case 0xEC: FpuPush(Cpu, 0.30102999566398119521373889472449); return CSM_TRUE;   // FLDLG2
        case 0xED: FpuPush(Cpu, 0.69314718055994530941723212145818); return CSM_TRUE;   // FLDLN2
        case 0xEE: FpuPush(Cpu, 0.0); return CSM_TRUE;                                  // FLDZ
        case 0xF0:  // F2XM1: ST(0) = 2^ST(0) - 1
          FpuSetSt(Cpu, 0, CsmExp2D(FpuSt(Cpu, 0)) - 1.0);
          return CSM_TRUE;
        case 0xF1: {  // FYL2X: ST(1) = ST(1) * log2(ST(0)), pop
          double R = FpuSt(Cpu, 1) * CsmLog2D(FpuSt(Cpu, 0));
          FpuSetSt(Cpu, 1, R);
          FpuPop(Cpu);
          return CSM_TRUE;
        }
        case 0xF2: {  // FPTAN: ST(0) = tan(ST(0)), push 1.0
          double S, C;
          CsmSinCosD(FpuSt(Cpu, 0), &S, &C);
          Cpu->FpuSw &= (CSM_U16)~0x0400u;  // C2 = 0 (in range)
          FpuSetSt(Cpu, 0, S / C);
          FpuPush(Cpu, 1.0);
          return CSM_TRUE;
        }
        case 0xF3: {  // FPATAN: ST(1) = atan2(ST(1), ST(0)), pop
          double R = CsmAtan2D(FpuSt(Cpu, 1), FpuSt(Cpu, 0));
          FpuSetSt(Cpu, 1, R);
          FpuPop(Cpu);
          return CSM_TRUE;
        }
        case 0xF4: {  // FXTRACT
          double V = FpuSt(Cpu, 0);
          if (V == 0.0) {
            FpuSetSt(Cpu, 0, CsmU64ToD(0xFFF0000000000000ULL));
            FpuPush(Cpu, V);
          } else if (CsmIsNanD(V) || CsmIsInfD(V)) {
            FpuSetSt(Cpu, 0, CsmFabsD(V));
            FpuPush(Cpu, V);
          } else {
            CSM_U64 U = CsmDToU64(V);
            CSM_S32 E = (CSM_S32)((U >> 52) & 0x7FFu) - 1023;
            if (E == -1023) {
              V *= 18014398509481984.0;
              U = CsmDToU64(V);
              E = (CSM_S32)((U >> 52) & 0x7FFu) - 1023 - 54;
            }
            double Sig = CsmU64ToD((U & 0x800FFFFFFFFFFFFFULL) | (1023ULL << 52));
            FpuSetSt(Cpu, 0, (double)E);
            FpuPush(Cpu, Sig);
          }
          return CSM_TRUE;
        }
        case 0xF5:    // FPREM1 (IEEE nearest)
        case 0xF8: {  // FPREM (truncate toward 0)
          double A = FpuSt(Cpu, 0);
          double B = FpuSt(Cpu, 1);
          Cpu->FpuSw &= (CSM_U16)~0x4700u;
          if (B == 0.0 || CsmIsNanD(A) || CsmIsNanD(B) || CsmIsInfD(A)) {
            FpuSetSt(Cpu, 0, CsmU64ToD(0xFFF8000000000000ULL));
            return CSM_TRUE;
          }
          double Q = (ModRmByte == 0xF5u) ? CsmRoundEvenD(A / B) : CsmTruncD(A / B);
          double Rem = A - Q * B;
          CSM_S64 Qi = (CsmFabsD(Q) < 9.0e18) ? (CSM_S64)CsmFabsD(Q) : 0;
          if (Qi & 1) Cpu->FpuSw |= 0x0200u;  // C1 = Q0
          if (Qi & 2) Cpu->FpuSw |= 0x4000u;  // C3 = Q1
          if (Qi & 4) Cpu->FpuSw |= 0x0100u;  // C0 = Q2
          FpuSetSt(Cpu, 0, Rem);
          return CSM_TRUE;
        }
        case 0xF6:  // FDECSTP
          FpuSetTop(Cpu, (FpuTop(Cpu) - 1u) & 7u);
          Cpu->FpuSw &= (CSM_U16)~0x0200u;
          return CSM_TRUE;
        case 0xF7:  // FINCSTP
          FpuSetTop(Cpu, (FpuTop(Cpu) + 1u) & 7u);
          Cpu->FpuSw &= (CSM_U16)~0x0200u;
          return CSM_TRUE;
        case 0xF9: {  // FYL2XP1: ST(1) = ST(1) * log2(ST(0) + 1), pop
          double R = FpuSt(Cpu, 1) * CsmLog2D(FpuSt(Cpu, 0) + 1.0);
          FpuSetSt(Cpu, 1, R);
          FpuPop(Cpu);
          return CSM_TRUE;
        }
        case 0xFA:  // FSQRT
          FpuSetSt(Cpu, 0, CsmSqrtD(FpuSt(Cpu, 0)));
          return CSM_TRUE;
        case 0xFB: {  // FSINCOS: ST(0) = sin(ST(0)), push cos(ST(0))
          double S, C;
          CsmSinCosD(FpuSt(Cpu, 0), &S, &C);
          Cpu->FpuSw &= (CSM_U16)~0x0400u;
          FpuSetSt(Cpu, 0, S);
          FpuPush(Cpu, C);
          return CSM_TRUE;
        }
        case 0xFC:  // FRNDINT
          FpuSetSt(Cpu, 0, CsmRoundWithRcD(FpuSt(Cpu, 0), Rc));
          return CSM_TRUE;
        case 0xFD: {  // FSCALE: ST(0) = ST(0) * 2^(trunc(ST(1)))
          double S1 = CsmTruncD(FpuSt(Cpu, 1));
          FpuSetSt(Cpu, 0, FpuSt(Cpu, 0) * CsmExp2D(S1));
          return CSM_TRUE;
        }
        case 0xFE:  // FSIN
          Cpu->FpuSw &= (CSM_U16)~0x0400u;
          FpuSetSt(Cpu, 0, CsmSinD(FpuSt(Cpu, 0)));
          return CSM_TRUE;
        case 0xFF:  // FCOS
          Cpu->FpuSw &= (CSM_U16)~0x0400u;
          FpuSetSt(Cpu, 0, CsmCosD(FpuSt(Cpu, 0)));
          return CSM_TRUE;
        default:
          CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
          return CSM_FALSE;
      }
    }

    case 0xDA: {
      CSM_BOOL Cond = CSM_FALSE;
      switch (Reg) {
        case 0: Cond = (Cpu->Rflags & X86_FLAG_CF) != 0; break;                                   // FCMOVB
        case 1: Cond = (Cpu->Rflags & X86_FLAG_ZF) != 0; break;                                   // FCMOVE
        case 2: Cond = (Cpu->Rflags & (X86_FLAG_CF | X86_FLAG_ZF)) != 0; break;                   // FCMOVBE
        case 3: Cond = (Cpu->Rflags & X86_FLAG_PF) != 0; break;                                   // FCMOVU
        case 5:
          if (Rm == 1) {  // FUCOMPP
            FpuSetCondSw(Cpu, FpuSt(Cpu, 0), FpuSt(Cpu, 1));
            FpuPop(Cpu);
            FpuPop(Cpu);
            return CSM_TRUE;
          }
          CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
          return CSM_FALSE;
        default:
          CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
          return CSM_FALSE;
      }
      if (Cond) {
        FpuSetSt(Cpu, 0, FpuSt(Cpu, Rm));
      }
      return CSM_TRUE;
    }

    case 0xDB: {
      switch (Reg) {
        case 0:  // FCMOVNB
          if ((Cpu->Rflags & X86_FLAG_CF) == 0) FpuSetSt(Cpu, 0, FpuSt(Cpu, Rm));
          return CSM_TRUE;
        case 1:  // FCMOVNE
          if ((Cpu->Rflags & X86_FLAG_ZF) == 0) FpuSetSt(Cpu, 0, FpuSt(Cpu, Rm));
          return CSM_TRUE;
        case 2:  // FCMOVNBE
          if ((Cpu->Rflags & (X86_FLAG_CF | X86_FLAG_ZF)) == 0) FpuSetSt(Cpu, 0, FpuSt(Cpu, Rm));
          return CSM_TRUE;
        case 3:  // FCMOVNU
          if ((Cpu->Rflags & X86_FLAG_PF) == 0) FpuSetSt(Cpu, 0, FpuSt(Cpu, Rm));
          return CSM_TRUE;
        case 4:
          if (Rm == 2) {  // FNCLEX
            Cpu->FpuSw &= (CSM_U16)~0x80FFu;
            return CSM_TRUE;
          }
          if (Rm == 3) {  // FNINIT
            Cpu->FpuCw = 0x037Fu;
            Cpu->FpuSw = 0x0000u;
            Cpu->FpuTw = 0xFFFFu;
            Cpu->FpuOp = 0;
            Cpu->FpuIp = 0;
            Cpu->FpuDp = 0;
            return CSM_TRUE;
          }
          if (Rm == 0 || Rm == 1 || Rm == 4) {  // FNENI / FNDISI / FNSETPM (NOP on 387+)
            return CSM_TRUE;
          }
          CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
          return CSM_FALSE;
        case 5:  // FUCOMI ST(0), ST(i)
        case 6:  // FCOMI ST(0), ST(i)
          FpuSetCondFlags(Cpu, FpuSt(Cpu, 0), FpuSt(Cpu, Rm));
          return CSM_TRUE;
        default:
          CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
          return CSM_FALSE;
      }
    }

    case 0xDC: {
      double St0 = FpuSt(Cpu, 0);
      double Sti = FpuSt(Cpu, Rm);
      switch (Reg) {
        case 0: FpuSetSt(Cpu, Rm, Sti + St0); break;  // FADD ST(i), ST(0)
        case 1: FpuSetSt(Cpu, Rm, Sti * St0); break;  // FMUL ST(i), ST(0)
        case 2: FpuSetCondSw(Cpu, St0, Sti); break;   // FCOM alias
        case 3: FpuSetCondSw(Cpu, St0, Sti); FpuPop(Cpu); break;  // FCOMP alias
        case 4: FpuSetSt(Cpu, Rm, St0 - Sti); break;  // FSUBR ST(i), ST(0)
        case 5: FpuSetSt(Cpu, Rm, Sti - St0); break;  // FSUB ST(i), ST(0)
        case 6: FpuSetSt(Cpu, Rm, St0 / Sti); break;  // FDIVR ST(i), ST(0)
        case 7: FpuSetSt(Cpu, Rm, Sti / St0); break;  // FDIV ST(i), ST(0)
      }
      return CSM_TRUE;
    }

    case 0xDD: {
      switch (Reg) {
        case 0:  // FFREE ST(i)
          FpuSetTagEmpty(Cpu, FpuPhysIdx(Cpu, Rm));
          return CSM_TRUE;
        case 1: {  // FXCH alias
          double A = FpuSt(Cpu, 0);
          double B = FpuSt(Cpu, Rm);
          FpuSetSt(Cpu, 0, B);
          FpuSetSt(Cpu, Rm, A);
          return CSM_TRUE;
        }
        case 2:  // FST ST(i)
          FpuSetSt(Cpu, Rm, FpuSt(Cpu, 0));
          return CSM_TRUE;
        case 3:  // FSTP ST(i)
          FpuSetSt(Cpu, Rm, FpuSt(Cpu, 0));
          FpuPop(Cpu);
          return CSM_TRUE;
        case 4:  // FUCOM ST(i)
          FpuSetCondSw(Cpu, FpuSt(Cpu, 0), FpuSt(Cpu, Rm));
          return CSM_TRUE;
        case 5:  // FUCOMP ST(i)
          FpuSetCondSw(Cpu, FpuSt(Cpu, 0), FpuSt(Cpu, Rm));
          FpuPop(Cpu);
          return CSM_TRUE;
        default:
          CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
          return CSM_FALSE;
      }
    }

    case 0xDE: {
      double St0 = FpuSt(Cpu, 0);
      double Sti = FpuSt(Cpu, Rm);
      switch (Reg) {
        case 0: FpuSetSt(Cpu, Rm, Sti + St0); FpuPop(Cpu); break;  // FADDP
        case 1: FpuSetSt(Cpu, Rm, Sti * St0); FpuPop(Cpu); break;  // FMULP
        case 2: FpuSetCondSw(Cpu, St0, Sti); FpuPop(Cpu); break;   // FCOMP alias
        case 3:
          if (Rm == 1) {  // FCOMPP
            FpuSetCondSw(Cpu, St0, FpuSt(Cpu, 1));
            FpuPop(Cpu);
            FpuPop(Cpu);
            return CSM_TRUE;
          }
          CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
          return CSM_FALSE;
        case 4: FpuSetSt(Cpu, Rm, St0 - Sti); FpuPop(Cpu); break;  // FSUBRP
        case 5: FpuSetSt(Cpu, Rm, Sti - St0); FpuPop(Cpu); break;  // FSUBP
        case 6: FpuSetSt(Cpu, Rm, St0 / Sti); FpuPop(Cpu); break;  // FDIVRP
        case 7: FpuSetSt(Cpu, Rm, Sti / St0); FpuPop(Cpu); break;  // FDIVP
      }
      return CSM_TRUE;
    }

    case 0xDF: {
      switch (Reg) {
        case 0:  // FFREEP ST(i)
          FpuSetTagEmpty(Cpu, FpuPhysIdx(Cpu, Rm));
          FpuPop(Cpu);
          return CSM_TRUE;
        case 4:
          if (Rm == 0) {  // FNSTSW AX
            Cpu->Regs[X86_RAX] = (Cpu->Regs[X86_RAX] & ~0xFFFFULL) | (CSM_U64)Cpu->FpuSw;
            return CSM_TRUE;
          }
          CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
          return CSM_FALSE;
        case 5:  // FUCOMIP ST(0), ST(i)
        case 6:  // FCOMIP ST(0), ST(i)
          FpuSetCondFlags(Cpu, FpuSt(Cpu, 0), FpuSt(Cpu, Rm));
          FpuPop(Cpu);
          return CSM_TRUE;
        default:
          CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
          return CSM_FALSE;
      }
    }

    default:
      CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
      return CSM_FALSE;
  }
}

// ---------------------------------------------------------------------------
// Public API: CsmExecFxsave & CsmExecFxrstor (Exact 512-byte Intel Layout)
// ---------------------------------------------------------------------------

CSM_BOOL CsmExecFxsave(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U64 EffAddr, CSM_BOOL Is64) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if ((Cpu->Cr0 & (X86_CR0_EM | X86_CR0_TS)) != 0) {
    CsmRaiseException(M, X86_EXC_NM, CSM_FALSE, 0);
    return CSM_FALSE;
  }
  if ((EffAddr & 0xFULL) != 0) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
    return CSM_FALSE;
  }

  CSM_U8 Area[512];
  CsmZeroMem(Area, sizeof(Area));

  CsmWriteLe16(Area + 0x00, Cpu->FpuCw);
  CsmWriteLe16(Area + 0x02, Cpu->FpuSw);

  // Convert full 16-bit FTW (11=empty) to abridged 8-bit FTW (1=non-empty, 0=empty)
  CSM_U8 Abridged = 0;
  for (CSM_U32 P = 0; P < 8; P++) {
    if (FpuGetTag(Cpu, P) != 3u) {
      Abridged |= (CSM_U8)(1u << P);
    }
  }
  Area[0x04] = Abridged;
  Area[0x05] = 0;
  CsmWriteLe16(Area + 0x06, Cpu->FpuOp);

  if (Is64) {
    CsmWriteLe64(Area + 0x08, Cpu->FpuIp);
    CsmWriteLe64(Area + 0x10, Cpu->FpuDp);
  } else {
    CsmWriteLe32(Area + 0x08, (CSM_U32)Cpu->FpuIp);
    CsmWriteLe16(Area + 0x0C, (CSM_U16)(Cpu->FpuIp >> 32));
    CsmWriteLe32(Area + 0x10, (CSM_U32)Cpu->FpuDp);
    CsmWriteLe16(Area + 0x14, (CSM_U16)(Cpu->FpuDp >> 32));
  }

  CsmWriteLe32(Area + 0x18, Cpu->Mxcsr);
  CsmWriteLe32(Area + 0x1C, 0x0000FFFFu);  // MXCSR_MASK

  CSM_U32 Top = FpuTop(Cpu);
  for (CSM_U32 I = 0; I < 8; I++) {
    CsmStoreF80(Cpu->FpuRegs[(Top + I) & 7u], Area + 0x20 + I * 16u);
  }

  CSM_U32 XmmCount = ((Cpu->ModeFlags & CSM_MODE_CS64) || Is64) ? 16u : 8u;
  for (CSM_U32 I = 0; I < XmmCount; I++) {
    CsmWriteLe64(Area + 0xA0 + I * 16u,      Cpu->Xmm[I].U64[0]);
    CsmWriteLe64(Area + 0xA0 + I * 16u + 8u, Cpu->Xmm[I].U64[1]);
  }

  // Intel SDM Vol. 2A FXSAVE Table 3-43: bytes 416..511 (0x1A0..0x1FF) in 64-bit
  // mode and 288..511 (0x120..0x1FF) in 32-bit mode are reserved / available for
  // software use and MUST NOT be overwritten (Windows XP/2003 x64 stores thread
  // stack metadata at InitialStack+0x1B0/+0x1D0 inside this tail).
  CSM_U32 SaveLen = (XmmCount == 16u) ? 0x1A0u : 0x120u;
  return CsmMemWrite(M, Seg, EffAddr, SaveLen, Area);
}

CSM_BOOL CsmExecFxrstor(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U64 EffAddr, CSM_BOOL Is64) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if ((Cpu->Cr0 & (X86_CR0_EM | X86_CR0_TS)) != 0) {
    CsmRaiseException(M, X86_EXC_NM, CSM_FALSE, 0);
    return CSM_FALSE;
  }
  if ((EffAddr & 0xFULL) != 0) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
    return CSM_FALSE;
  }

  CSM_U8 Area[512];
  if (!CsmMemRead(M, Seg, EffAddr, 512, Area)) {
    return CSM_FALSE;
  }

  CSM_U32 NewMxcsr = CsmReadLe32(Area + 0x18);
  if ((NewMxcsr & ~0x0000FFFFu) != 0) {
    CsmRaiseException(M, X86_EXC_GP, CSM_TRUE, 0);
    return CSM_FALSE;
  }

  Cpu->FpuCw = CsmReadLe16(Area + 0x00);
  Cpu->FpuSw = CsmReadLe16(Area + 0x02);
  Cpu->FpuOp = CsmReadLe16(Area + 0x06);

  if (Is64) {
    Cpu->FpuIp = CsmReadLe64(Area + 0x08);
    Cpu->FpuDp = CsmReadLe64(Area + 0x10);
  } else {
    Cpu->FpuIp = (CSM_U64)CsmReadLe32(Area + 0x08) | ((CSM_U64)CsmReadLe16(Area + 0x0C) << 32);
    Cpu->FpuDp = (CSM_U64)CsmReadLe32(Area + 0x10) | ((CSM_U64)CsmReadLe16(Area + 0x14) << 32);
  }

  Cpu->Mxcsr = NewMxcsr;

  CSM_U32 Top = FpuTop(Cpu);
  CSM_U8 Abridged = Area[0x04];
  Cpu->FpuTw = 0xFFFFu;
  for (CSM_U32 I = 0; I < 8; I++) {
    CSM_U32 P = (Top + I) & 7u;
    double Val = CsmLoadF80(Area + 0x20 + I * 16u);
    Cpu->FpuRegs[P] = Val;
    if ((Abridged & (1u << P)) != 0) {
      FpuSetTagVal(Cpu, P, Val);
    }
  }

  CSM_U32 XmmCount = ((Cpu->ModeFlags & CSM_MODE_CS64) || Is64) ? 16u : 8u;
  for (CSM_U32 I = 0; I < XmmCount; I++) {
    Cpu->Xmm[I].U64[0] = CsmReadLe64(Area + 0xA0 + I * 16u);
    Cpu->Xmm[I].U64[1] = CsmReadLe64(Area + 0xA0 + I * 16u + 8u);
  }

  return CSM_TRUE;
}

// ---------------------------------------------------------------------------
// SSE / MMX Operand Helpers
// ---------------------------------------------------------------------------

static inline CSM_U64 MmxRead(const CSM_CPU_STATE *Cpu, CSM_U8 Idx) {
  return CsmDToU64(Cpu->FpuRegs[Idx & 7u]);
}

static inline void MmxWrite(CSM_CPU_STATE *Cpu, CSM_U8 Idx, CSM_U64 Val) {
  Cpu->FpuRegs[Idx & 7u] = CsmU64ToD(Val);
  Cpu->FpuTw = 0x0000u;
  FpuSetTop(Cpu, 0);
}

static CSM_BOOL SseReadXmmRm(CSM_MACHINE *M, const SSE_MODRM *Mrm, CSM_U64 NextRip,
                             CSM_U32 AddrSize, CSM_U32 Bytes, CSM_XMM *Out) {
  Out->U64[0] = 0;
  Out->U64[1] = 0;
  if (!Mrm->IsMem) {
    *Out = CsmCurCpu(M)->Xmm[Mrm->Rm];
    return CSM_TRUE;
  }
  CSM_U64 Ea = SseResolveEa(Mrm, NextRip, AddrSize);
  CSM_U8 Buf[16];
  CsmZeroMem(Buf, sizeof(Buf));
  if (!CsmMemRead(M, Mrm->Seg, Ea, Bytes, Buf)) {
    return CSM_FALSE;
  }
  Out->U64[0] = CsmReadLe64(Buf);
  Out->U64[1] = CsmReadLe64(Buf + 8);
  return CSM_TRUE;
}

static CSM_BOOL SseWriteXmmRm(CSM_MACHINE *M, const SSE_MODRM *Mrm, CSM_U64 NextRip,
                              CSM_U32 AddrSize, CSM_U32 Bytes, const CSM_XMM *In) {
  if (!Mrm->IsMem) {
    CsmCurCpu(M)->Xmm[Mrm->Rm] = *In;
    return CSM_TRUE;
  }
  CSM_U64 Ea = SseResolveEa(Mrm, NextRip, AddrSize);
  CSM_U8 Buf[16];
  CsmWriteLe64(Buf, In->U64[0]);
  CsmWriteLe64(Buf + 8, In->U64[1]);
  return CsmMemWrite(M, Mrm->Seg, Ea, Bytes, Buf);
}

static CSM_BOOL SseReadMmxRm(CSM_MACHINE *M, const SSE_MODRM *Mrm, CSM_U64 NextRip,
                             CSM_U32 AddrSize, CSM_U64 *Out) {
  if (!Mrm->IsMem) {
    *Out = MmxRead(CsmCurCpu(M), Mrm->Rm & 7u);
    return CSM_TRUE;
  }
  CSM_U64 Ea = SseResolveEa(Mrm, NextRip, AddrSize);
  CSM_U8 Buf[8];
  if (!CsmMemRead(M, Mrm->Seg, Ea, 8, Buf)) {
    return CSM_FALSE;
  }
  *Out = CsmReadLe64(Buf);
  return CSM_TRUE;
}

static CSM_BOOL SseWriteMmxRm(CSM_MACHINE *M, const SSE_MODRM *Mrm, CSM_U64 NextRip,
                              CSM_U32 AddrSize, CSM_U64 Val) {
  if (!Mrm->IsMem) {
    MmxWrite(CsmCurCpu(M), Mrm->Rm & 7u, Val);
    return CSM_TRUE;
  }
  CSM_U64 Ea = SseResolveEa(Mrm, NextRip, AddrSize);
  CSM_U8 Buf[8];
  CsmWriteLe64(Buf, Val);
  return CsmMemWrite(M, Mrm->Seg, Ea, 8, Buf);
}

static CSM_BOOL SseReadGprRm(CSM_MACHINE *M, const SSE_MODRM *Mrm, CSM_U64 NextRip,
                             CSM_U32 AddrSize, CSM_U32 Bytes, CSM_U64 *Out) {
  if (!Mrm->IsMem) {
    CSM_U64 V = CsmCurCpu(M)->Regs[Mrm->Rm];
    if (Bytes == 1u) *Out = V & 0xFFULL;
    else if (Bytes == 2u) *Out = V & 0xFFFFULL;
    else if (Bytes == 4u) *Out = V & 0xFFFFFFFFULL;
    else *Out = V;
    return CSM_TRUE;
  }
  CSM_U64 Ea = SseResolveEa(Mrm, NextRip, AddrSize);
  CSM_U8 Buf[8];
  CsmZeroMem(Buf, sizeof(Buf));
  if (!CsmMemRead(M, Mrm->Seg, Ea, Bytes, Buf)) {
    return CSM_FALSE;
  }
  *Out = CsmReadLe64(Buf);
  return CSM_TRUE;
}

static CSM_BOOL SseWriteGprRm(CSM_MACHINE *M, const SSE_MODRM *Mrm, CSM_U64 NextRip,
                              CSM_U32 AddrSize, CSM_U32 Bytes, CSM_U64 Val) {
  if (!Mrm->IsMem) {
    CSM_CPU_STATE *Cpu = CsmCurCpu(M);
    if (Bytes == 4u) {
      Cpu->Regs[Mrm->Rm] = (CSM_U64)(CSM_U32)Val;
    } else if (Bytes == 8u) {
      Cpu->Regs[Mrm->Rm] = Val;
    } else if (Bytes == 2u) {
      Cpu->Regs[Mrm->Rm] = (Cpu->Regs[Mrm->Rm] & ~0xFFFFULL) | (Val & 0xFFFFULL);
    } else {
      Cpu->Regs[Mrm->Rm] = (Cpu->Regs[Mrm->Rm] & ~0xFFULL) | (Val & 0xFFULL);
    }
    return CSM_TRUE;
  }
  CSM_U64 Ea = SseResolveEa(Mrm, NextRip, AddrSize);
  CSM_U8 Buf[8];
  CsmWriteLe64(Buf, Val);
  return CsmMemWrite(M, Mrm->Seg, Ea, Bytes, Buf);
}

static inline CSM_S8 SatS8(CSM_S32 V) {
  if (V > 127) return 127;
  if (V < -128) return -128;
  return (CSM_S8)V;
}

static inline CSM_S16 SatS16(CSM_S32 V) {
  if (V > 32767) return 32767;
  if (V < -32768) return -32768;
  return (CSM_S16)V;
}

static inline CSM_U8 SatU8(CSM_S32 V) {
  if (V > 255) return 255;
  if (V < 0) return 0;
  return (CSM_U8)V;
}

static inline CSM_U16 SatU16(CSM_S32 V) {
  if (V > 65535) return 65535;
  if (V < 0) return 0;
  return (CSM_U16)V;
}

static inline CSM_S32 ArithShiftRight32(CSM_S32 V, CSM_U32 Cnt) {
  if (Cnt >= 32u) return (V < 0) ? -1 : 0;
  CSM_U32 U = (CSM_U32)V;
  CSM_U32 Fill = (V < 0 && Cnt > 0) ? (~0u << (32u - Cnt)) : 0u;
  return (CSM_S32)((U >> Cnt) | Fill);
}

static inline CSM_S16 ArithShiftRight16(CSM_S16 V, CSM_U32 Cnt) {
  if (Cnt >= 16u) return (V < 0) ? -1 : 0;
  CSM_U16 U = (CSM_U16)V;
  CSM_U16 Fill = (V < 0 && Cnt > 0) ? (CSM_U16)(0xFFFFu << (16u - Cnt)) : 0u;
  return (CSM_S16)((U >> Cnt) | Fill);
}

static CSM_BOOL SseCmpPredF(float A, float B, CSM_U8 Pred) {
  CSM_BOOL Unord = CsmIsNanF(A) || CsmIsNanF(B);
  switch (Pred & 7u) {
    case 0: return !Unord && (A == B);
    case 1: return !Unord && (A < B);
    case 2: return !Unord && (A <= B);
    case 3: return Unord;
    case 4: return Unord || (A != B);
    case 5: return Unord || !(A < B);
    case 6: return Unord || !(A <= B);
    default: return !Unord;
  }
}

static CSM_BOOL SseCmpPredD(double A, double B, CSM_U8 Pred) {
  CSM_BOOL Unord = CsmIsNanD(A) || CsmIsNanD(B);
  switch (Pred & 7u) {
    case 0: return !Unord && (A == B);
    case 1: return !Unord && (A < B);
    case 2: return !Unord && (A <= B);
    case 3: return Unord;
    case 4: return Unord || (A != B);
    case 5: return Unord || !(A < B);
    case 6: return Unord || !(A <= B);
    default: return !Unord;
  }
}

// ---------------------------------------------------------------------------
// Packed Integer Helper (Unified for 128-bit XMM [Pfx==0x66] & 64-bit MMX [Pfx==0])
// ---------------------------------------------------------------------------

static CSM_BOOL SseExecPackedInt(CSM_MACHINE *M, CSM_U8 Pfx, CSM_U8 Op2,
                                 const SSE_MODRM *Mrm, CSM_U64 NextRip, CSM_U32 AddrSize) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if (Pfx != 0x00u && Pfx != 0x66u) {
    CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
    return CSM_FALSE;
  }
  CSM_BOOL IsXmm = (Pfx == 0x66u);
  if (!IsXmm && (Op2 == 0x6Cu || Op2 == 0x6Du)) {
    CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
    return CSM_FALSE;
  }
  CSM_XMM A, B, R;
  A.U64[0] = A.U64[1] = 0;
  B.U64[0] = B.U64[1] = 0;
  R.U64[0] = R.U64[1] = 0;

  if (IsXmm) {
    A = Cpu->Xmm[Mrm->Reg];
    if (!SseReadXmmRm(M, Mrm, NextRip, AddrSize, 16, &B)) return CSM_FALSE;
  } else {
    A.U64[0] = MmxRead(Cpu, Mrm->RawReg);
    if (!SseReadMmxRm(M, Mrm, NextRip, AddrSize, &B.U64[0])) return CSM_FALSE;
  }

  CSM_U32 NB = IsXmm ? 16u : 8u;
  CSM_U32 NW = IsXmm ? 8u : 4u;
  CSM_U32 ND = IsXmm ? 4u : 2u;
  CSM_U32 NQ = IsXmm ? 2u : 1u;

  switch (Op2) {
    // Unpack Low
    case 0x60:  // PUNPCKLBW
      for (CSM_U32 I = 0; I < NB / 2; I++) { R.U8[2*I] = A.U8[I]; R.U8[2*I+1] = B.U8[I]; }
      break;
    case 0x61:  // PUNPCKLWD
      for (CSM_U32 I = 0; I < NW / 2; I++) { R.U16[2*I] = A.U16[I]; R.U16[2*I+1] = B.U16[I]; }
      break;
    case 0x62:  // PUNPCKLDQ
      for (CSM_U32 I = 0; I < ND / 2; I++) { R.U32[2*I] = A.U32[I]; R.U32[2*I+1] = B.U32[I]; }
      break;
    case 0x6C:  // PUNPCKLQDQ (XMM only)
      R.U64[0] = A.U64[0];
      R.U64[1] = B.U64[0];
      break;

    // Pack
    case 0x63:  // PACKSSWB
      for (CSM_U32 I = 0; I < NW; I++) {
        R.S8[I] = SatS8(A.S16[I]);
        R.S8[I + NW] = SatS8(B.S16[I]);
      }
      break;
    case 0x67:  // PACKUSWB
      for (CSM_U32 I = 0; I < NW; I++) {
        R.U8[I] = SatU8(A.S16[I]);
        R.U8[I + NW] = SatU8(B.S16[I]);
      }
      break;
    case 0x6B:  // PACKSSDW
      for (CSM_U32 I = 0; I < ND; I++) {
        R.S16[I] = SatS16(A.S32[I]);
        R.S16[I + ND] = SatS16(B.S32[I]);
      }
      break;

    // Unpack High
    case 0x68:  // PUNPCKHBW
      for (CSM_U32 I = 0; I < NB / 2; I++) {
        R.U8[2*I] = A.U8[I + NB/2];
        R.U8[2*I+1] = B.U8[I + NB/2];
      }
      break;
    case 0x69:  // PUNPCKHWD
      for (CSM_U32 I = 0; I < NW / 2; I++) {
        R.U16[2*I] = A.U16[I + NW/2];
        R.U16[2*I+1] = B.U16[I + NW/2];
      }
      break;
    case 0x6A:  // PUNPCKHDQ
      for (CSM_U32 I = 0; I < ND / 2; I++) {
        R.U32[2*I] = A.U32[I + ND/2];
        R.U32[2*I+1] = B.U32[I + ND/2];
      }
      break;
    case 0x6D:  // PUNPCKHQDQ (XMM only)
      R.U64[0] = A.U64[1];
      R.U64[1] = B.U64[1];
      break;

    // Compare
    case 0x64:  // PCMPGTB
      for (CSM_U32 I = 0; I < NB; I++) R.U8[I] = (A.S8[I] > B.S8[I]) ? 0xFFu : 0u;
      break;
    case 0x65:  // PCMPGTW
      for (CSM_U32 I = 0; I < NW; I++) R.U16[I] = (A.S16[I] > B.S16[I]) ? 0xFFFFu : 0u;
      break;
    case 0x66:  // PCMPGTD
      for (CSM_U32 I = 0; I < ND; I++) R.U32[I] = (A.S32[I] > B.S32[I]) ? 0xFFFFFFFFu : 0u;
      break;
    case 0x74:  // PCMPEQB
      for (CSM_U32 I = 0; I < NB; I++) R.U8[I] = (A.U8[I] == B.U8[I]) ? 0xFFu : 0u;
      break;
    case 0x75:  // PCMPEQW
      for (CSM_U32 I = 0; I < NW; I++) R.U16[I] = (A.U16[I] == B.U16[I]) ? 0xFFFFu : 0u;
      break;
    case 0x76:  // PCMPEQD
      for (CSM_U32 I = 0; I < ND; I++) R.U32[I] = (A.U32[I] == B.U32[I]) ? 0xFFFFFFFFu : 0u;
      break;

    // Shifts by register/memory count (B.U64[0])
    case 0xD1: {  // PSRLW
      CSM_U64 Cnt = B.U64[0];
      for (CSM_U32 I = 0; I < NW; I++) R.U16[I] = (Cnt >= 16) ? 0u : (CSM_U16)(A.U16[I] >> Cnt);
      break;
    }
    case 0xD2: {  // PSRLD
      CSM_U64 Cnt = B.U64[0];
      for (CSM_U32 I = 0; I < ND; I++) R.U32[I] = (Cnt >= 32) ? 0u : (A.U32[I] >> Cnt);
      break;
    }
    case 0xD3: {  // PSRLQ
      CSM_U64 Cnt = B.U64[0];
      for (CSM_U32 I = 0; I < NQ; I++) R.U64[I] = (Cnt >= 64) ? 0ULL : (A.U64[I] >> Cnt);
      break;
    }
    case 0xE1: {  // PSRAW
      CSM_U32 Cnt = (B.U64[0] >= 16) ? 16u : (CSM_U32)B.U64[0];
      for (CSM_U32 I = 0; I < NW; I++) R.S16[I] = ArithShiftRight16(A.S16[I], Cnt);
      break;
    }
    case 0xE2: {  // PSRAD
      CSM_U32 Cnt = (B.U64[0] >= 32) ? 32u : (CSM_U32)B.U64[0];
      for (CSM_U32 I = 0; I < ND; I++) R.S32[I] = ArithShiftRight32(A.S32[I], Cnt);
      break;
    }
    case 0xF1: {  // PSLLW
      CSM_U64 Cnt = B.U64[0];
      for (CSM_U32 I = 0; I < NW; I++) R.U16[I] = (Cnt >= 16) ? 0u : (CSM_U16)(A.U16[I] << Cnt);
      break;
    }
    case 0xF2: {  // PSLLD
      CSM_U64 Cnt = B.U64[0];
      for (CSM_U32 I = 0; I < ND; I++) R.U32[I] = (Cnt >= 32) ? 0u : (A.U32[I] << Cnt);
      break;
    }
    case 0xF3: {  // PSLLQ
      CSM_U64 Cnt = B.U64[0];
      for (CSM_U32 I = 0; I < NQ; I++) R.U64[I] = (Cnt >= 64) ? 0ULL : (A.U64[I] << Cnt);
      break;
    }

    // Add / Sub / Mul / Bitwise / Min / Max / Avg / Sad
    case 0xD4:  // PADDQ
      for (CSM_U32 I = 0; I < NQ; I++) R.U64[I] = A.U64[I] + B.U64[I];
      break;
    case 0xD5:  // PMULLW
      for (CSM_U32 I = 0; I < NW; I++) R.U16[I] = (CSM_U16)((CSM_S32)A.S16[I] * (CSM_S32)B.S16[I]);
      break;
    case 0xD8:  // PSUBUSB
      for (CSM_U32 I = 0; I < NB; I++) R.U8[I] = (A.U8[I] > B.U8[I]) ? (CSM_U8)(A.U8[I] - B.U8[I]) : 0u;
      break;
    case 0xD9:  // PSUBUSW
      for (CSM_U32 I = 0; I < NW; I++) R.U16[I] = (A.U16[I] > B.U16[I]) ? (CSM_U16)(A.U16[I] - B.U16[I]) : 0u;
      break;
    case 0xDA:  // PMINUB
      for (CSM_U32 I = 0; I < NB; I++) R.U8[I] = (A.U8[I] < B.U8[I]) ? A.U8[I] : B.U8[I];
      break;
    case 0xDB:  // PAND
      for (CSM_U32 I = 0; I < NQ; I++) R.U64[I] = A.U64[I] & B.U64[I];
      break;
    case 0xDC:  // PADDUSB
      for (CSM_U32 I = 0; I < NB; I++) R.U8[I] = SatU8((CSM_S32)A.U8[I] + (CSM_S32)B.U8[I]);
      break;
    case 0xDD:  // PADDUSW
      for (CSM_U32 I = 0; I < NW; I++) R.U16[I] = SatU16((CSM_S32)A.U16[I] + (CSM_S32)B.U16[I]);
      break;
    case 0xDE:  // PMAXUB
      for (CSM_U32 I = 0; I < NB; I++) R.U8[I] = (A.U8[I] > B.U8[I]) ? A.U8[I] : B.U8[I];
      break;
    case 0xDF:  // PANDN
      for (CSM_U32 I = 0; I < NQ; I++) R.U64[I] = (~A.U64[I]) & B.U64[I];
      break;
    case 0xE0:  // PAVGB
      for (CSM_U32 I = 0; I < NB; I++) R.U8[I] = (CSM_U8)(((CSM_U32)A.U8[I] + (CSM_U32)B.U8[I] + 1u) >> 1);
      break;
    case 0xE3:  // PAVGW
      for (CSM_U32 I = 0; I < NW; I++) R.U16[I] = (CSM_U16)(((CSM_U32)A.U16[I] + (CSM_U32)B.U16[I] + 1u) >> 1);
      break;
    case 0xE4:  // PMULHUW
      for (CSM_U32 I = 0; I < NW; I++) R.U16[I] = (CSM_U16)(((CSM_U32)A.U16[I] * (CSM_U32)B.U16[I]) >> 16);
      break;
    case 0xE5:  // PMULHW
      for (CSM_U32 I = 0; I < NW; I++) R.U16[I] = (CSM_U16)((CSM_U32)((CSM_S32)A.S16[I] * (CSM_S32)B.S16[I]) >> 16);
      break;
    case 0xE8:  // PSUBSB
      for (CSM_U32 I = 0; I < NB; I++) R.S8[I] = SatS8((CSM_S32)A.S8[I] - (CSM_S32)B.S8[I]);
      break;
    case 0xE9:  // PSUBSW
      for (CSM_U32 I = 0; I < NW; I++) R.S16[I] = SatS16((CSM_S32)A.S16[I] - (CSM_S32)B.S16[I]);
      break;
    case 0xEA:  // PMINSW
      for (CSM_U32 I = 0; I < NW; I++) R.S16[I] = (A.S16[I] < B.S16[I]) ? A.S16[I] : B.S16[I];
      break;
    case 0xEB:  // POR
      for (CSM_U32 I = 0; I < NQ; I++) R.U64[I] = A.U64[I] | B.U64[I];
      break;
    case 0xEC:  // PADDSB
      for (CSM_U32 I = 0; I < NB; I++) R.S8[I] = SatS8((CSM_S32)A.S8[I] + (CSM_S32)B.S8[I]);
      break;
    case 0xED:  // PADDSW
      for (CSM_U32 I = 0; I < NW; I++) R.S16[I] = SatS16((CSM_S32)A.S16[I] + (CSM_S32)B.S16[I]);
      break;
    case 0xEE:  // PMAXSW
      for (CSM_U32 I = 0; I < NW; I++) R.S16[I] = (A.S16[I] > B.S16[I]) ? A.S16[I] : B.S16[I];
      break;
    case 0xEF:  // PXOR
      for (CSM_U32 I = 0; I < NQ; I++) R.U64[I] = A.U64[I] ^ B.U64[I];
      break;
    case 0xF4:  // PMULUDQ
      for (CSM_U32 I = 0; I < NQ; I++) R.U64[I] = (CSM_U64)A.U32[2*I] * (CSM_U64)B.U32[2*I];
      break;
    case 0xF5:  // PMADDWD
      for (CSM_U32 I = 0; I < ND; I++) {
        R.S32[I] = (CSM_S32)A.S16[2*I] * (CSM_S32)B.S16[2*I] +
                   (CSM_S32)A.S16[2*I+1] * (CSM_S32)B.S16[2*I+1];
      }
      break;
    case 0xF6:  // PSADBW
      for (CSM_U32 G = 0; G < NQ; G++) {
        CSM_U32 Sum = 0;
        for (CSM_U32 I = 0; I < 8; I++) {
          CSM_S32 Diff = (CSM_S32)A.U8[G*8 + I] - (CSM_S32)B.U8[G*8 + I];
          Sum += (CSM_U32)(Diff < 0 ? -Diff : Diff);
        }
        R.U64[G] = Sum;
      }
      break;
    case 0xF8:  // PSUBB
      for (CSM_U32 I = 0; I < NB; I++) R.U8[I] = (CSM_U8)(A.U8[I] - B.U8[I]);
      break;
    case 0xF9:  // PSUBW
      for (CSM_U32 I = 0; I < NW; I++) R.U16[I] = (CSM_U16)(A.U16[I] - B.U16[I]);
      break;
    case 0xFA:  // PSUBD
      for (CSM_U32 I = 0; I < ND; I++) R.U32[I] = A.U32[I] - B.U32[I];
      break;
    case 0xFB:  // PSUBQ
      for (CSM_U32 I = 0; I < NQ; I++) R.U64[I] = A.U64[I] - B.U64[I];
      break;
    case 0xFC:  // PADDB
      for (CSM_U32 I = 0; I < NB; I++) R.U8[I] = (CSM_U8)(A.U8[I] + B.U8[I]);
      break;
    case 0xFD:  // PADDW
      for (CSM_U32 I = 0; I < NW; I++) R.U16[I] = (CSM_U16)(A.U16[I] + B.U16[I]);
      break;
    case 0xFE:  // PADDD
      for (CSM_U32 I = 0; I < ND; I++) R.U32[I] = A.U32[I] + B.U32[I];
      break;
    default:
      CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
      return CSM_FALSE;
  }

  if (IsXmm) {
    Cpu->Xmm[Mrm->Reg] = R;
  } else {
    MmxWrite(Cpu, Mrm->RawReg, R.U64[0]);
  }
  return CSM_TRUE;
}

// ---------------------------------------------------------------------------
// 3-Byte Opcodes: 0F 38 xx (SSSE3 / SSE4.1) & 0F 3A xx (SSSE3 / SSE4.1 imm8)
// ---------------------------------------------------------------------------

static CSM_BOOL SseExec0F38(CSM_MACHINE *M, CSM_U8 Pfx, CSM_U8 Op3,
                            CSM_U64 *CurRip, X86_SEG_ID SegOvr,
                            CSM_U32 AddrSize, CSM_U8 Rex) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  SSE_MODRM Mrm;
  if (!SseDecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
  CSM_U64 NextRip = *CurRip;

  // PMOVSX* (0x20..0x25) & PMOVZX* (0x30..0x35) with exact partial memory reads
  if (Pfx == 0x66u && ((Op3 >= 0x20u && Op3 <= 0x25u) || (Op3 >= 0x30u && Op3 <= 0x35u))) {
    CSM_BOOL ZeroExt = (Op3 >= 0x30u);
    CSM_U8 Sub = Op3 & 0x0Fu;
    CSM_U32 MemBytes = 8u;
    if (Sub == 1u || Sub == 4u) MemBytes = 4u;
    else if (Sub == 2u) MemBytes = 2u;

    CSM_XMM S, R;
    if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, MemBytes, &S)) return CSM_FALSE;
    R.U64[0] = R.U64[1] = 0;
    switch (Sub) {
      case 0:  // BW: 8x i8 -> 8x i16
        for (int I = 0; I < 8; I++) R.U16[I] = ZeroExt ? (CSM_U16)S.U8[I] : (CSM_U16)(CSM_S16)S.S8[I];
        break;
      case 1:  // BD: 4x i8 -> 4x i32
        for (int I = 0; I < 4; I++) R.U32[I] = ZeroExt ? (CSM_U32)S.U8[I] : (CSM_U32)(CSM_S32)S.S8[I];
        break;
      case 2:  // BQ: 2x i8 -> 2x i64
        for (int I = 0; I < 2; I++) R.U64[I] = ZeroExt ? (CSM_U64)S.U8[I] : (CSM_U64)(CSM_S64)S.S8[I];
        break;
      case 3:  // WD: 4x i16 -> 4x i32
        for (int I = 0; I < 4; I++) R.U32[I] = ZeroExt ? (CSM_U32)S.U16[I] : (CSM_U32)(CSM_S32)S.S16[I];
        break;
      case 4:  // WQ: 2x i16 -> 2x i64
        for (int I = 0; I < 2; I++) R.U64[I] = ZeroExt ? (CSM_U64)S.U16[I] : (CSM_U64)(CSM_S64)S.S16[I];
        break;
      case 5:  // DQ: 2x i32 -> 2x i64
        for (int I = 0; I < 2; I++) R.U64[I] = ZeroExt ? (CSM_U64)S.U32[I] : (CSM_U64)(CSM_S64)S.S32[I];
        break;
    }
    Cpu->Xmm[Mrm.Reg] = R;
    return CSM_TRUE;
  }

  // MOVNTDQA (66 0F 38 2A)
  if (Pfx == 0x66u && Op3 == 0x2Au && Mrm.IsMem) {
    CSM_XMM V;
    if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &V)) return CSM_FALSE;
    Cpu->Xmm[Mrm.Reg] = V;
    return CSM_TRUE;
  }

  // PTEST (66 0F 38 17)
  if (Pfx == 0x66u && Op3 == 0x17u) {
    CSM_XMM A = Cpu->Xmm[Mrm.Reg], B;
    if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &B)) return CSM_FALSE;
    Cpu->Rflags &= ~(X86_FLAG_CF | X86_FLAG_ZF | X86_FLAG_OF | X86_FLAG_SF | X86_FLAG_AF | X86_FLAG_PF);
    if (((A.U64[0] & B.U64[0]) | (A.U64[1] & B.U64[1])) == 0) {
      Cpu->Rflags |= X86_FLAG_ZF;
    }
    if ((((~A.U64[0]) & B.U64[0]) | ((~A.U64[1]) & B.U64[1])) == 0) {
      Cpu->Rflags |= X86_FLAG_CF;
    }
    return CSM_TRUE;
  }

  CSM_BOOL IsXmm = (Pfx == 0x66u);
  CSM_XMM A, B, R;
  A.U64[0] = A.U64[1] = 0;
  B.U64[0] = B.U64[1] = 0;
  R.U64[0] = R.U64[1] = 0;
  if (IsXmm) {
    A = Cpu->Xmm[Mrm.Reg];
    if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &B)) return CSM_FALSE;
  } else if (Pfx == 0x00u) {
    A.U64[0] = MmxRead(Cpu, Mrm.RawReg);
    if (!SseReadMmxRm(M, &Mrm, NextRip, AddrSize, &B.U64[0])) return CSM_FALSE;
  } else {
    CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
    return CSM_FALSE;
  }

  CSM_U32 NB = IsXmm ? 16u : 8u;
  CSM_U32 NW = IsXmm ? 8u : 4u;
  CSM_U32 ND = IsXmm ? 4u : 2u;

  switch (Op3) {
    case 0x00:  // PSHUFB
      for (CSM_U32 I = 0; I < NB; I++) {
        R.U8[I] = (B.U8[I] & 0x80u) ? 0u : A.U8[B.U8[I] & (NB - 1u)];
      }
      break;
    case 0x01:  // PHADDW
      for (CSM_U32 I = 0; I < NW / 2; I++) {
        R.U16[I] = (CSM_U16)(A.U16[2*I] + A.U16[2*I+1]);
        R.U16[I + NW/2] = (CSM_U16)(B.U16[2*I] + B.U16[2*I+1]);
      }
      break;
    case 0x02:  // PHADDD
      for (CSM_U32 I = 0; I < ND / 2; I++) {
        R.U32[I] = A.U32[2*I] + A.U32[2*I+1];
        R.U32[I + ND/2] = B.U32[2*I] + B.U32[2*I+1];
      }
      break;
    case 0x03:  // PHADDSW
      for (CSM_U32 I = 0; I < NW / 2; I++) {
        R.S16[I] = SatS16((CSM_S32)A.S16[2*I] + (CSM_S32)A.S16[2*I+1]);
        R.S16[I + NW/2] = SatS16((CSM_S32)B.S16[2*I] + (CSM_S32)B.S16[2*I+1]);
      }
      break;
    case 0x04:  // PMADDUBSW
      for (CSM_U32 I = 0; I < NW; I++) {
        CSM_S32 T = (CSM_S32)A.U8[2*I] * (CSM_S32)B.S8[2*I] +
                    (CSM_S32)A.U8[2*I+1] * (CSM_S32)B.S8[2*I+1];
        R.S16[I] = SatS16(T);
      }
      break;
    case 0x05:  // PHSUBW
      for (CSM_U32 I = 0; I < NW / 2; I++) {
        R.U16[I] = (CSM_U16)(A.U16[2*I] - A.U16[2*I+1]);
        R.U16[I + NW/2] = (CSM_U16)(B.U16[2*I] - B.U16[2*I+1]);
      }
      break;
    case 0x06:  // PHSUBD
      for (CSM_U32 I = 0; I < ND / 2; I++) {
        R.U32[I] = A.U32[2*I] - A.U32[2*I+1];
        R.U32[I + ND/2] = B.U32[2*I] - B.U32[2*I+1];
      }
      break;
    case 0x07:  // PHSUBSW
      for (CSM_U32 I = 0; I < NW / 2; I++) {
        R.S16[I] = SatS16((CSM_S32)A.S16[2*I] - (CSM_S32)A.S16[2*I+1]);
        R.S16[I + NW/2] = SatS16((CSM_S32)B.S16[2*I] - (CSM_S32)B.S16[2*I+1]);
      }
      break;
    case 0x08:  // PSIGNB
      for (CSM_U32 I = 0; I < NB; I++) {
        R.S8[I] = (B.S8[I] < 0) ? (CSM_S8)(0u - A.U8[I]) : (B.S8[I] == 0 ? 0 : A.S8[I]);
      }
      break;
    case 0x09:  // PSIGNW
      for (CSM_U32 I = 0; I < NW; I++) {
        R.S16[I] = (B.S16[I] < 0) ? (CSM_S16)(0u - A.U16[I]) : (B.S16[I] == 0 ? 0 : A.S16[I]);
      }
      break;
    case 0x0A:  // PSIGND
      for (CSM_U32 I = 0; I < ND; I++) {
        R.S32[I] = (B.S32[I] < 0) ? (CSM_S32)(0u - A.U32[I]) : (B.S32[I] == 0 ? 0 : A.S32[I]);
      }
      break;
    case 0x0B:  // PMULHRSW
      for (CSM_U32 I = 0; I < NW; I++) {
        CSM_S32 T = ArithShiftRight32((CSM_S32)A.S16[I] * (CSM_S32)B.S16[I], 14) + 1;
        R.S16[I] = (CSM_S16)ArithShiftRight32(T, 1);
      }
      break;
    case 0x10:  // PBLENDVB (XMM0 mask)
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      for (CSM_U32 I = 0; I < 16; I++) R.U8[I] = (Cpu->Xmm[0].U8[I] & 0x80u) ? B.U8[I] : A.U8[I];
      break;
    case 0x14:  // BLENDVPS (XMM0 mask)
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      for (CSM_U32 I = 0; I < 4; I++) R.U32[I] = (Cpu->Xmm[0].U32[I] & 0x80000000u) ? B.U32[I] : A.U32[I];
      break;
    case 0x15:  // BLENDVPD (XMM0 mask)
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      for (CSM_U32 I = 0; I < 2; I++) R.U64[I] = (Cpu->Xmm[0].U64[I] & 0x8000000000000000ULL) ? B.U64[I] : A.U64[I];
      break;
    case 0x1C:  // PABSB
      for (CSM_U32 I = 0; I < NB; I++) R.U8[I] = (B.S8[I] < 0) ? (CSM_U8)(0u - B.U8[I]) : B.U8[I];
      break;
    case 0x1D:  // PABSW
      for (CSM_U32 I = 0; I < NW; I++) R.U16[I] = (B.S16[I] < 0) ? (CSM_U16)(0u - B.U16[I]) : B.U16[I];
      break;
    case 0x1E:  // PABSD
      for (CSM_U32 I = 0; I < ND; I++) R.U32[I] = (B.S32[I] < 0) ? (0u - B.U32[I]) : B.U32[I];
      break;
    case 0x28:  // PMULDQ (SSE4.1)
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      R.S64[0] = (CSM_S64)A.S32[0] * (CSM_S64)B.S32[0];
      R.S64[1] = (CSM_S64)A.S32[2] * (CSM_S64)B.S32[2];
      break;
    case 0x29:  // PCMPEQQ (SSE4.1)
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      R.U64[0] = (A.U64[0] == B.U64[0]) ? ~0ULL : 0ULL;
      R.U64[1] = (A.U64[1] == B.U64[1]) ? ~0ULL : 0ULL;
      break;
    case 0x2B:  // PACKUSDW (SSE4.1)
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      for (CSM_U32 I = 0; I < 4; I++) {
        R.U16[I]     = SatU16(A.S32[I]);
        R.U16[I + 4] = SatU16(B.S32[I]);
      }
      break;
    case 0x37:  // PCMPGTQ (SSE4.2)
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      R.U64[0] = (A.S64[0] > B.S64[0]) ? ~0ULL : 0ULL;
      R.U64[1] = (A.S64[1] > B.S64[1]) ? ~0ULL : 0ULL;
      break;
    case 0x38:  // PMINSB
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      for (CSM_U32 I = 0; I < 16; I++) R.S8[I] = (A.S8[I] < B.S8[I]) ? A.S8[I] : B.S8[I];
      break;
    case 0x39:  // PMINSD
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      for (CSM_U32 I = 0; I < 4; I++) R.S32[I] = (A.S32[I] < B.S32[I]) ? A.S32[I] : B.S32[I];
      break;
    case 0x3A:  // PMINUW
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      for (CSM_U32 I = 0; I < 8; I++) R.U16[I] = (A.U16[I] < B.U16[I]) ? A.U16[I] : B.U16[I];
      break;
    case 0x3B:  // PMINUD
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      for (CSM_U32 I = 0; I < 4; I++) R.U32[I] = (A.U32[I] < B.U32[I]) ? A.U32[I] : B.U32[I];
      break;
    case 0x3C:  // PMAXSB
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      for (CSM_U32 I = 0; I < 16; I++) R.S8[I] = (A.S8[I] > B.S8[I]) ? A.S8[I] : B.S8[I];
      break;
    case 0x3D:  // PMAXSD
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      for (CSM_U32 I = 0; I < 4; I++) R.S32[I] = (A.S32[I] > B.S32[I]) ? A.S32[I] : B.S32[I];
      break;
    case 0x3E:  // PMAXUW
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      for (CSM_U32 I = 0; I < 8; I++) R.U16[I] = (A.U16[I] > B.U16[I]) ? A.U16[I] : B.U16[I];
      break;
    case 0x3F:  // PMAXUD
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      for (CSM_U32 I = 0; I < 4; I++) R.U32[I] = (A.U32[I] > B.U32[I]) ? A.U32[I] : B.U32[I];
      break;
    case 0x40:  // PMULLD
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      for (CSM_U32 I = 0; I < 4; I++) R.U32[I] = A.U32[I] * B.U32[I];
      break;
    case 0x41: {  // PHMINPOSUW
      if (!IsXmm) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      CSM_U16 MinVal = B.U16[0];
      CSM_U16 MinIdx = 0;
      for (CSM_U16 I = 1; I < 8; I++) {
        if (B.U16[I] < MinVal) { MinVal = B.U16[I]; MinIdx = I; }
      }
      R.U16[0] = MinVal;
      R.U16[1] = MinIdx;
      break;
    }
    default:
      CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
      return CSM_FALSE;
  }

  if (IsXmm) {
    Cpu->Xmm[Mrm.Reg] = R;
  } else {
    MmxWrite(Cpu, Mrm.RawReg, R.U64[0]);
  }
  return CSM_TRUE;
}

static CSM_BOOL SseExec0F3A(CSM_MACHINE *M, CSM_U8 Pfx, CSM_U8 Op3,
                            CSM_U64 *CurRip, X86_SEG_ID SegOvr,
                            CSM_U32 AddrSize, CSM_U8 Rex) {
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  SSE_MODRM Mrm;
  if (!SseDecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) return CSM_FALSE;
  CSM_U8 Imm;
  if (!SseFetch8(M, CurRip, &Imm)) return CSM_FALSE;
  CSM_U64 NextRip = *CurRip;  // AFTER imm8 for RIP-relative addressing!

  CSM_BOOL RexW = (Rex & 8u) != 0;
  CSM_U32 MxRc = (Cpu->Mxcsr >> 13) & 3u;

  if (Op3 == 0x0Fu) {  // PALIGNR
    if (Pfx == 0x66u) {
      CSM_XMM A = Cpu->Xmm[Mrm.Reg], B, R;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &B)) return CSM_FALSE;
      CSM_U8 Cat[32];
      CsmCopyMem(Cat, B.U8, 16);
      CsmCopyMem(Cat + 16, A.U8, 16);
      R.U64[0] = R.U64[1] = 0;
      for (CSM_U32 I = 0; I < 16; I++) {
        CSM_U32 Idx = I + Imm;
        R.U8[I] = (Idx < 32u) ? Cat[Idx] : 0u;
      }
      Cpu->Xmm[Mrm.Reg] = R;
      return CSM_TRUE;
    } else if (Pfx == 0x00u) {
      CSM_U64 A = MmxRead(Cpu, Mrm.RawReg), B;
      if (!SseReadMmxRm(M, &Mrm, NextRip, AddrSize, &B)) return CSM_FALSE;
      CSM_U8 Cat[16];
      CsmWriteLe64(Cat, B);
      CsmWriteLe64(Cat + 8, A);
      CSM_U8 Out[8];
      for (CSM_U32 I = 0; I < 8; I++) {
        CSM_U32 Idx = I + Imm;
        Out[I] = (Idx < 16u) ? Cat[Idx] : 0u;
      }
      MmxWrite(Cpu, Mrm.RawReg, CsmReadLe64(Out));
      return CSM_TRUE;
    }
    CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
    return CSM_FALSE;
  }

  if (Pfx != 0x66u) {
    CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
    return CSM_FALSE;
  }

  switch (Op3) {
    case 0x08: {  // ROUNDPS
      CSM_XMM S, R;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &S)) return CSM_FALSE;
      CSM_U32 Rc = (Imm & 4u) ? MxRc : (Imm & 3u);
      for (int I = 0; I < 4; I++) R.F32[I] = (float)CsmRoundWithRcD((double)S.F32[I], Rc);
      Cpu->Xmm[Mrm.Reg] = R;
      return CSM_TRUE;
    }
    case 0x09: {  // ROUNDPD
      CSM_XMM S, R;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &S)) return CSM_FALSE;
      CSM_U32 Rc = (Imm & 4u) ? MxRc : (Imm & 3u);
      for (int I = 0; I < 2; I++) R.F64[I] = CsmRoundWithRcD(S.F64[I], Rc);
      Cpu->Xmm[Mrm.Reg] = R;
      return CSM_TRUE;
    }
    case 0x0A: {  // ROUNDSS
      CSM_XMM S;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 4, &S)) return CSM_FALSE;
      CSM_U32 Rc = (Imm & 4u) ? MxRc : (Imm & 3u);
      Cpu->Xmm[Mrm.Reg].F32[0] = (float)CsmRoundWithRcD((double)S.F32[0], Rc);
      return CSM_TRUE;
    }
    case 0x0B: {  // ROUNDSD
      CSM_XMM S;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 8, &S)) return CSM_FALSE;
      CSM_U32 Rc = (Imm & 4u) ? MxRc : (Imm & 3u);
      Cpu->Xmm[Mrm.Reg].F64[0] = CsmRoundWithRcD(S.F64[0], Rc);
      return CSM_TRUE;
    }
    case 0x0C: {  // BLENDPS
      CSM_XMM A = Cpu->Xmm[Mrm.Reg], B;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &B)) return CSM_FALSE;
      for (int I = 0; I < 4; I++) if (Imm & (1u << I)) A.U32[I] = B.U32[I];
      Cpu->Xmm[Mrm.Reg] = A;
      return CSM_TRUE;
    }
    case 0x0D: {  // BLENDPD
      CSM_XMM A = Cpu->Xmm[Mrm.Reg], B;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &B)) return CSM_FALSE;
      for (int I = 0; I < 2; I++) if (Imm & (1u << I)) A.U64[I] = B.U64[I];
      Cpu->Xmm[Mrm.Reg] = A;
      return CSM_TRUE;
    }
    case 0x0E: {  // PBLENDW
      CSM_XMM A = Cpu->Xmm[Mrm.Reg], B;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &B)) return CSM_FALSE;
      for (int I = 0; I < 8; I++) if (Imm & (1u << I)) A.U16[I] = B.U16[I];
      Cpu->Xmm[Mrm.Reg] = A;
      return CSM_TRUE;
    }
    case 0x14: {  // PEXTRB r32/m8, xmm, imm8
      CSM_U64 Val = Cpu->Xmm[Mrm.Reg].U8[Imm & 15u];
      if (!Mrm.IsMem) {
        Cpu->Regs[Mrm.Rm] = Val;  // Zero-extends to 32/64 bits
        return CSM_TRUE;
      }
      return SseWriteGprRm(M, &Mrm, NextRip, AddrSize, 1, Val);
    }
    case 0x15: {  // PEXTRW r32/m16, xmm, imm8
      CSM_U64 Val = Cpu->Xmm[Mrm.Reg].U16[Imm & 7u];
      if (!Mrm.IsMem) {
        Cpu->Regs[Mrm.Rm] = Val;
        return CSM_TRUE;
      }
      return SseWriteGprRm(M, &Mrm, NextRip, AddrSize, 2, Val);
    }
    case 0x16: {  // PEXTRD / PEXTRQ r/m32 or r/m64, xmm, imm8
      if (RexW) {
        CSM_U64 Val = Cpu->Xmm[Mrm.Reg].U64[Imm & 1u];
        return SseWriteGprRm(M, &Mrm, NextRip, AddrSize, 8, Val);
      } else {
        CSM_U64 Val = Cpu->Xmm[Mrm.Reg].U32[Imm & 3u];
        return SseWriteGprRm(M, &Mrm, NextRip, AddrSize, 4, Val);
      }
    }
    case 0x17: {  // EXTRACTPS r/m32, xmm, imm8
      CSM_U64 Val = Cpu->Xmm[Mrm.Reg].U32[Imm & 3u];
      return SseWriteGprRm(M, &Mrm, NextRip, AddrSize, 4, Val);
    }
    case 0x20: {  // PINSRB xmm, r32/m8, imm8
      CSM_U64 Val;
      if (!SseReadGprRm(M, &Mrm, NextRip, AddrSize, Mrm.IsMem ? 1u : 4u, &Val)) return CSM_FALSE;
      Cpu->Xmm[Mrm.Reg].U8[Imm & 15u] = (CSM_U8)Val;
      return CSM_TRUE;
    }
    case 0x21: {  // INSERTPS xmm, xmm/m32, imm8
      CSM_XMM S;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, Mrm.IsMem ? 4u : 16u, &S)) return CSM_FALSE;
      CSM_U32 Val = Mrm.IsMem ? S.U32[0] : S.U32[(Imm >> 6) & 3u];
      Cpu->Xmm[Mrm.Reg].U32[(Imm >> 4) & 3u] = Val;
      for (int I = 0; I < 4; I++) {
        if (Imm & (1u << I)) Cpu->Xmm[Mrm.Reg].U32[I] = 0;
      }
      return CSM_TRUE;
    }
    case 0x22: {  // PINSRD / PINSRQ xmm, r/m32 or r/m64, imm8
      CSM_U64 Val;
      if (RexW) {
        if (!SseReadGprRm(M, &Mrm, NextRip, AddrSize, 8, &Val)) return CSM_FALSE;
        Cpu->Xmm[Mrm.Reg].U64[Imm & 1u] = Val;
      } else {
        if (!SseReadGprRm(M, &Mrm, NextRip, AddrSize, 4, &Val)) return CSM_FALSE;
        Cpu->Xmm[Mrm.Reg].U32[Imm & 3u] = (CSM_U32)Val;
      }
      return CSM_TRUE;
    }
    case 0x40: {  // DPPS
      CSM_XMM A = Cpu->Xmm[Mrm.Reg], B, R;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &B)) return CSM_FALSE;
      float Sum = 0.0f;
      for (int I = 0; I < 4; I++) {
        if (Imm & (1u << (4 + I))) Sum += A.F32[I] * B.F32[I];
      }
      for (int I = 0; I < 4; I++) R.F32[I] = (Imm & (1u << I)) ? Sum : 0.0f;
      Cpu->Xmm[Mrm.Reg] = R;
      return CSM_TRUE;
    }
    case 0x41: {  // DPPD
      CSM_XMM A = Cpu->Xmm[Mrm.Reg], B, R;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &B)) return CSM_FALSE;
      double Sum = 0.0;
      for (int I = 0; I < 2; I++) {
        if (Imm & (1u << (4 + I))) Sum += A.F64[I] * B.F64[I];
      }
      for (int I = 0; I < 2; I++) R.F64[I] = (Imm & (1u << I)) ? Sum : 0.0;
      Cpu->Xmm[Mrm.Reg] = R;
      return CSM_TRUE;
    }
    case 0x42: {  // MPSADBW
      CSM_XMM A = Cpu->Xmm[Mrm.Reg], B, R;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &B)) return CSM_FALSE;
      CSM_U32 SrcOff = (Imm & 3u) * 4u;
      CSM_U32 DstOff = ((Imm >> 2) & 1u) * 4u;
      for (CSM_U32 I = 0; I < 8; I++) {
        CSM_U16 Sum = 0;
        for (CSM_U32 J = 0; J < 4; J++) {
          CSM_S32 D = (CSM_S32)A.U8[DstOff + I + J] - (CSM_S32)B.U8[SrcOff + J];
          Sum = (CSM_U16)(Sum + (D < 0 ? -D : D));
        }
        R.U16[I] = Sum;
      }
      Cpu->Xmm[Mrm.Reg] = R;
      return CSM_TRUE;
    }
    case 0x60:  // PCMPESTRM
    case 0x61:  // PCMPESTRI
    case 0x62:  // PCMPISTRM
    case 0x63: {  // PCMPISTRI (SSE4.2 string compare — Intel SDM Vol. 2B)
      CSM_XMM A = Cpu->Xmm[Mrm.Reg], B;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &B)) return CSM_FALSE;
      CSM_BOOL IsWord   = (Imm & 1u) != 0;
      CSM_BOOL IsSigned = (Imm & 2u) != 0;
      CSM_U32  AggMode  = (Imm >> 2) & 3u;
      CSM_U32  Polarity = (Imm >> 4) & 3u;
      CSM_BOOL OutSel   = (Imm & 0x40u) != 0;
      CSM_U32  N        = IsWord ? 8u : 16u;
      CSM_U32  FullMask = (1u << N) - 1u;

      CSM_S32 Ea[16], Eb[16];
      for (CSM_U32 I = 0; I < N; I++) {
        if (IsWord) {
          Ea[I] = IsSigned ? (CSM_S32)A.S16[I] : (CSM_S32)A.U16[I];
          Eb[I] = IsSigned ? (CSM_S32)B.S16[I] : (CSM_S32)B.U16[I];
        } else {
          Ea[I] = IsSigned ? (CSM_S32)A.S8[I] : (CSM_S32)A.U8[I];
          Eb[I] = IsSigned ? (CSM_S32)B.S8[I] : (CSM_S32)B.U8[I];
        }
      }

      CSM_U32 LenA = N, LenB = N;
      if (Op3 == 0x60u || Op3 == 0x61u) {
        CSM_S64 RawA = RexW ? (CSM_S64)Cpu->Regs[X86_RAX] : (CSM_S64)(CSM_S32)Cpu->Regs[X86_RAX];
        CSM_S64 RawB = RexW ? (CSM_S64)Cpu->Regs[X86_RDX] : (CSM_S64)(CSM_S32)Cpu->Regs[X86_RDX];
        CSM_U64 AbsA = (RawA < 0) ? (CSM_U64)(-RawA) : (CSM_U64)RawA;
        CSM_U64 AbsB = (RawB < 0) ? (CSM_U64)(-RawB) : (CSM_U64)RawB;
        LenA = (AbsA > N) ? N : (CSM_U32)AbsA;
        LenB = (AbsB > N) ? N : (CSM_U32)AbsB;
      } else {
        for (CSM_U32 I = 0; I < N; I++) { if (Ea[I] == 0) { LenA = I; break; } }
        for (CSM_U32 I = 0; I < N; I++) { if (Eb[I] == 0) { LenB = I; break; } }
      }

      CSM_U32 IntRes1 = 0;
      if (AggMode == 0u) {  // Equal Any
        for (CSM_U32 J = 0; J < LenB; J++) {
          for (CSM_U32 I = 0; I < LenA; I++) {
            if (Ea[I] == Eb[J]) { IntRes1 |= (1u << J); break; }
          }
        }
      } else if (AggMode == 1u) {  // Ranges
        for (CSM_U32 J = 0; J < LenB; J++) {
          for (CSM_U32 I = 0; I + 1u < LenA; I += 2u) {
            if (Eb[J] >= Ea[I] && Eb[J] <= Ea[I + 1u]) { IntRes1 |= (1u << J); break; }
          }
        }
      } else if (AggMode == 2u) {  // Equal Each
        for (CSM_U32 J = 0; J < N; J++) {
          CSM_BOOL Va = (J < LenA), Vb = (J < LenB);
          if ((!Va && !Vb) || (Va && Vb && Ea[J] == Eb[J])) {
            IntRes1 |= (1u << J);
          }
        }
      } else {  // Equal Ordered (substring)
        for (CSM_U32 J = 0; J < N; J++) {
          CSM_BOOL Match = CSM_TRUE;
          for (CSM_U32 K = 0; K < N - J; K++) {
            if (K >= LenA) {
              break;
            }
            if (J + K >= LenB || Ea[K] != Eb[J + K]) {
              Match = CSM_FALSE;
              break;
            }
          }
          if (Match) IntRes1 |= (1u << J);
        }
      }

      CSM_U32 IntRes2 = IntRes1;
      if (Polarity == 1u) {
        IntRes2 = (~IntRes1) & FullMask;
      } else if (Polarity == 3u) {
        CSM_U32 ValidBMask = (LenB >= N) ? FullMask : ((1u << LenB) - 1u);
        IntRes2 = (IntRes1 ^ ValidBMask) & FullMask;
      }

      if (Op3 == 0x61u || Op3 == 0x63u) {
        // PCMPESTRI / PCMPISTRI -> ECX = bit index (or N if IntRes2 == 0)
        CSM_U32 Idx = N;
        if (IntRes2 != 0u) {
          if (!OutSel) {
            for (CSM_U32 I = 0; I < N; I++) { if (IntRes2 & (1u << I)) { Idx = I; break; } }
          } else {
            for (CSM_S32 I = (CSM_S32)N - 1; I >= 0; I--) { if (IntRes2 & (1u << I)) { Idx = (CSM_U32)I; break; } }
          }
        }
        Cpu->Regs[X86_RCX] = (CSM_U64)Idx;
      } else {
        // PCMPESTRM / PCMPISTRM -> XMM0
        CSM_XMM R;
        R.U64[0] = R.U64[1] = 0ULL;
        if (!OutSel) {
          R.U64[0] = (CSM_U64)IntRes2;
        } else if (IsWord) {
          for (CSM_U32 I = 0; I < 8u; I++) R.U16[I] = (IntRes2 & (1u << I)) ? 0xFFFFu : 0x0000u;
        } else {
          for (CSM_U32 I = 0; I < 16u; I++) R.U8[I] = (IntRes2 & (1u << I)) ? 0xFFu : 0x00u;
        }
        Cpu->Xmm[0] = R;
      }

      Cpu->Rflags &= ~(X86_FLAG_CF | X86_FLAG_ZF | X86_FLAG_SF |
                       X86_FLAG_OF | X86_FLAG_PF | X86_FLAG_AF);
      if (IntRes2 != 0u)      Cpu->Rflags |= X86_FLAG_CF;
      if (LenB < N)           Cpu->Rflags |= X86_FLAG_ZF;
      if (LenA < N)           Cpu->Rflags |= X86_FLAG_SF;
      if ((IntRes2 & 1u) != 0) Cpu->Rflags |= X86_FLAG_OF;
      return CSM_TRUE;
    }
    default:
      CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
      return CSM_FALSE;
  }
}

// ---------------------------------------------------------------------------
// Public API: CsmExecSse
// ---------------------------------------------------------------------------

CSM_BOOL CsmExecSse(CSM_MACHINE *M, CSM_U8 Prefix66F2F3, CSM_U8 Op2, CSM_U8 Op3,
                    CSM_U64 StartRip, CSM_U64 *CurRip, X86_SEG_ID SegOvr,
                    CSM_U32 AddrSize, CSM_U8 Rex) {
  (void)StartRip;
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);

  // Check CR0.TS -> #NM (lazy FPU/SSE context switch in Windows & Linux)
  if ((Cpu->Cr0 & X86_CR0_TS) != 0) {
    CsmRaiseException(M, X86_EXC_NM, CSM_FALSE, 0);
    return CSM_FALSE;
  }
  if ((Cpu->Cr0 & X86_CR0_EM) != 0) {
    CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
    return CSM_FALSE;
  }

  // EMMS (0F 77) has no ModR/M
  if (Op2 == 0x77u) {
    Cpu->FpuTw = 0xFFFFu;
    FpuSetTop(Cpu, 0);
    return CSM_TRUE;
  }

  // 3-byte opcodes: 0F 38 xx and 0F 3A xx
  if (Op2 == 0x38u) {
    return SseExec0F38(M, Prefix66F2F3, Op3, CurRip, SegOvr, AddrSize, Rex);
  }
  if (Op2 == 0x3Au) {
    return SseExec0F3A(M, Prefix66F2F3, Op3, CurRip, SegOvr, AddrSize, Rex);
  }

  SSE_MODRM Mrm;
  if (!SseDecodeModRm(M, CurRip, AddrSize, Rex, SegOvr, &Mrm)) {
    return CSM_FALSE;
  }

  CSM_U8 Pfx = Prefix66F2F3;
  CSM_BOOL RexW = (Rex & 8u) != 0;
  CSM_U32 MxRc = (Cpu->Mxcsr >> 13) & 3u;

  // Opcodes with an immediate byte (fetch imm8 BEFORE resolving RIP-relative EA!)
  if (Op2 == 0x70u || Op2 == 0x71u || Op2 == 0x72u || Op2 == 0x73u ||
      Op2 == 0xC2u || Op2 == 0xC4u || Op2 == 0xC5u || Op2 == 0xC6u) {
    CSM_U8 Imm;
    if (!SseFetch8(M, CurRip, &Imm)) return CSM_FALSE;
    CSM_U64 NextRip = *CurRip;

    switch (Op2) {
      case 0x70: {  // PSHUFD (66), PSHUFHW (F3), PSHUFLW (F2), PSHUFW (00)
        if (Pfx == 0x00u) {
          CSM_U64 S;
          if (!SseReadMmxRm(M, &Mrm, NextRip, AddrSize, &S)) return CSM_FALSE;
          CSM_XMM Sv, Rv;
          Sv.U64[0] = S;
          Rv.U64[0] = 0;
          for (int I = 0; I < 4; I++) Rv.U16[I] = Sv.U16[(Imm >> (2*I)) & 3u];
          MmxWrite(Cpu, Mrm.RawReg, Rv.U64[0]);
          return CSM_TRUE;
        }
        CSM_XMM S, R;
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &S)) return CSM_FALSE;
        R = S;
        if (Pfx == 0x66u) {  // PSHUFD
          for (int I = 0; I < 4; I++) R.U32[I] = S.U32[(Imm >> (2*I)) & 3u];
        } else if (Pfx == 0xF3u) {  // PSHUFHW
          for (int I = 0; I < 4; I++) R.U16[4 + I] = S.U16[4 + ((Imm >> (2*I)) & 3u)];
        } else if (Pfx == 0xF2u) {  // PSHUFLW
          for (int I = 0; I < 4; I++) R.U16[I] = S.U16[(Imm >> (2*I)) & 3u];
        }
        Cpu->Xmm[Mrm.Reg] = R;
        return CSM_TRUE;
      }

      case 0x71:    // PSRLW (/2), PSRAW (/4), PSLLW (/6) imm8
      case 0x72:    // PSRLD (/2), PSRAD (/4), PSLLD (/6) imm8
      case 0x73: {  // PSRLQ (/2), PSRLDQ (/3), PSLLQ (/6), PSLLDQ (/7) imm8
        if (Mrm.IsMem) {
          CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
          return CSM_FALSE;
        }
        CSM_BOOL IsXmm = (Pfx == 0x66u);
        CSM_XMM V;
        V.U64[0] = V.U64[1] = 0;
        if (IsXmm) V = Cpu->Xmm[Mrm.Rm];
        else V.U64[0] = MmxRead(Cpu, Mrm.Rm & 7u);

        CSM_U32 NW = IsXmm ? 8u : 4u;
        CSM_U32 ND = IsXmm ? 4u : 2u;
        CSM_U32 NQ = IsXmm ? 2u : 1u;
        CSM_U8 Sub = Mrm.RawReg;

        if (Op2 == 0x71u) {
          if (Sub == 2u) {
            for (CSM_U32 I = 0; I < NW; I++) V.U16[I] = (Imm >= 16u) ? 0u : (CSM_U16)(V.U16[I] >> Imm);
          } else if (Sub == 4u) {
            for (CSM_U32 I = 0; I < NW; I++) V.S16[I] = ArithShiftRight16(V.S16[I], Imm);
          } else if (Sub == 6u) {
            for (CSM_U32 I = 0; I < NW; I++) V.U16[I] = (Imm >= 16u) ? 0u : (CSM_U16)(V.U16[I] << Imm);
          } else {
            CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
            return CSM_FALSE;
          }
        } else if (Op2 == 0x72u) {
          if (Sub == 2u) {
            for (CSM_U32 I = 0; I < ND; I++) V.U32[I] = (Imm >= 32u) ? 0u : (V.U32[I] >> Imm);
          } else if (Sub == 4u) {
            for (CSM_U32 I = 0; I < ND; I++) V.S32[I] = ArithShiftRight32(V.S32[I], Imm);
          } else if (Sub == 6u) {
            for (CSM_U32 I = 0; I < ND; I++) V.U32[I] = (Imm >= 32u) ? 0u : (V.U32[I] << Imm);
          } else {
            CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
            return CSM_FALSE;
          }
        } else {  // 0x73
          if (Sub == 2u) {
            for (CSM_U32 I = 0; I < NQ; I++) V.U64[I] = (Imm >= 64u) ? 0ULL : (V.U64[I] >> Imm);
          } else if (Sub == 3u && IsXmm) {  // PSRLDQ
            CSM_XMM R;
            R.U64[0] = R.U64[1] = 0;
            if (Imm < 16u) {
              for (CSM_U32 I = 0; I < 16u - Imm; I++) R.U8[I] = V.U8[I + Imm];
            }
            V = R;
          } else if (Sub == 6u) {
            for (CSM_U32 I = 0; I < NQ; I++) V.U64[I] = (Imm >= 64u) ? 0ULL : (V.U64[I] << Imm);
          } else if (Sub == 7u && IsXmm) {  // PSLLDQ
            CSM_XMM R;
            R.U64[0] = R.U64[1] = 0;
            if (Imm < 16u) {
              for (CSM_U32 I = Imm; I < 16u; I++) R.U8[I] = V.U8[I - Imm];
            }
            V = R;
          } else {
            CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
            return CSM_FALSE;
          }
        }

        if (IsXmm) Cpu->Xmm[Mrm.Rm] = V;
        else MmxWrite(Cpu, Mrm.Rm & 7u, V.U64[0]);
        return CSM_TRUE;
      }

      case 0xC2: {  // CMPPS (00), CMPSS (F3), CMPPD (66), CMPSD (F2)
        CSM_XMM A = Cpu->Xmm[Mrm.Reg], B;
        CSM_U32 Sz = (Pfx == 0xF3u) ? 4u : (Pfx == 0xF2u) ? 8u : 16u;
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, Sz, &B)) return CSM_FALSE;
        if (Pfx == 0x00u) {
          for (int I = 0; I < 4; I++) A.U32[I] = SseCmpPredF(A.F32[I], B.F32[I], Imm) ? 0xFFFFFFFFu : 0u;
        } else if (Pfx == 0xF3u) {
          A.U32[0] = SseCmpPredF(A.F32[0], B.F32[0], Imm) ? 0xFFFFFFFFu : 0u;
        } else if (Pfx == 0x66u) {
          for (int I = 0; I < 2; I++) A.U64[I] = SseCmpPredD(A.F64[I], B.F64[I], Imm) ? ~0ULL : 0ULL;
        } else {
          A.U64[0] = SseCmpPredD(A.F64[0], B.F64[0], Imm) ? ~0ULL : 0ULL;
        }
        Cpu->Xmm[Mrm.Reg] = A;
        return CSM_TRUE;
      }

      case 0xC4: {  // PINSRW xmm/mm, r32/m16, imm8
        CSM_U64 Val;
        if (!SseReadGprRm(M, &Mrm, NextRip, AddrSize, Mrm.IsMem ? 2u : 4u, &Val)) return CSM_FALSE;
        if (Pfx == 0x66u) {
          Cpu->Xmm[Mrm.Reg].U16[Imm & 7u] = (CSM_U16)Val;
        } else {
          CSM_XMM T;
          T.U64[0] = MmxRead(Cpu, Mrm.RawReg);
          T.U16[Imm & 3u] = (CSM_U16)Val;
          MmxWrite(Cpu, Mrm.RawReg, T.U64[0]);
        }
        return CSM_TRUE;
      }

      case 0xC5: {  // PEXTRW r32/64, xmm/mm, imm8
        if (Mrm.IsMem) {
          CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
          return CSM_FALSE;
        }
        CSM_U16 Val;
        if (Pfx == 0x66u) {
          Val = Cpu->Xmm[Mrm.Rm].U16[Imm & 7u];
        } else {
          CSM_XMM T;
          T.U64[0] = MmxRead(Cpu, Mrm.Rm & 7u);
          Val = T.U16[Imm & 3u];
        }
        Cpu->Regs[Mrm.Reg] = (CSM_U64)Val;  // Zero-extends to 32/64-bit GPR
        return CSM_TRUE;
      }

      case 0xC6: {  // SHUFPS (00) / SHUFPD (66)
        CSM_XMM A = Cpu->Xmm[Mrm.Reg], B, R;
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &B)) return CSM_FALSE;
        if (Pfx == 0x66u) {
          R.U64[0] = A.U64[Imm & 1u];
          R.U64[1] = B.U64[(Imm >> 1) & 1u];
        } else {
          R.U32[0] = A.U32[Imm & 3u];
          R.U32[1] = A.U32[(Imm >> 2) & 3u];
          R.U32[2] = B.U32[(Imm >> 4) & 3u];
          R.U32[3] = B.U32[(Imm >> 6) & 3u];
        }
        Cpu->Xmm[Mrm.Reg] = R;
        return CSM_TRUE;
      }
    }
  }

  CSM_U64 NextRip = *CurRip;

  // Non-immediate 2-byte SSE/SSE2/SSE3/MMX opcodes
  switch (Op2) {
    // -----------------------------------------------------------------------
    // Data Movement (0F 10..17, 28..2B, 50, 6E, 6F, 7E, 7F, D6, D7, E7, F0, F7)
    // -----------------------------------------------------------------------
    case 0x10: {  // MOVUPS (00), MOVUPD (66), MOVSS (F3), MOVSD (F2)  [reg <- rm]
      if (Pfx == 0xF3u) {
        CSM_XMM S;
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 4, &S)) return CSM_FALSE;
        if (Mrm.IsMem) {
          Cpu->Xmm[Mrm.Reg].U64[0] = S.U32[0];
          Cpu->Xmm[Mrm.Reg].U64[1] = 0;
        } else {
          Cpu->Xmm[Mrm.Reg].U32[0] = S.U32[0];
        }
      } else if (Pfx == 0xF2u) {
        CSM_XMM S;
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 8, &S)) return CSM_FALSE;
        if (Mrm.IsMem) {
          Cpu->Xmm[Mrm.Reg].U64[0] = S.U64[0];
          Cpu->Xmm[Mrm.Reg].U64[1] = 0;
        } else {
          Cpu->Xmm[Mrm.Reg].U64[0] = S.U64[0];
        }
      } else {
        CSM_XMM S;
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &S)) return CSM_FALSE;
        Cpu->Xmm[Mrm.Reg] = S;
      }
      return CSM_TRUE;
    }

    case 0x11: {  // MOVUPS/UPD/SS/SD [rm <- reg]
      if (Pfx == 0xF3u) {
        if (!Mrm.IsMem) {
          Cpu->Xmm[Mrm.Rm].U32[0] = Cpu->Xmm[Mrm.Reg].U32[0];
          return CSM_TRUE;
        }
        return SseWriteXmmRm(M, &Mrm, NextRip, AddrSize, 4, &Cpu->Xmm[Mrm.Reg]);
      } else if (Pfx == 0xF2u) {
        if (!Mrm.IsMem) {
          Cpu->Xmm[Mrm.Rm].U64[0] = Cpu->Xmm[Mrm.Reg].U64[0];
          return CSM_TRUE;
        }
        return SseWriteXmmRm(M, &Mrm, NextRip, AddrSize, 8, &Cpu->Xmm[Mrm.Reg]);
      } else {
        return SseWriteXmmRm(M, &Mrm, NextRip, AddrSize, 16, &Cpu->Xmm[Mrm.Reg]);
      }
    }

    case 0x12: {  // MOVLPS/MOVHLPS (00), MOVLPD (66), MOVDDUP (F2), MOVSLDUP (F3)
      if (Pfx == 0xF2u) {
        CSM_XMM S;
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 8, &S)) return CSM_FALSE;
        Cpu->Xmm[Mrm.Reg].U64[0] = S.U64[0];
        Cpu->Xmm[Mrm.Reg].U64[1] = S.U64[0];
      } else if (Pfx == 0xF3u) {
        CSM_XMM S;
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &S)) return CSM_FALSE;
        Cpu->Xmm[Mrm.Reg].U32[0] = S.U32[0];
        Cpu->Xmm[Mrm.Reg].U32[1] = S.U32[0];
        Cpu->Xmm[Mrm.Reg].U32[2] = S.U32[2];
        Cpu->Xmm[Mrm.Reg].U32[3] = S.U32[2];
      } else if (!Mrm.IsMem && Pfx == 0x00u) {  // MOVHLPS
        Cpu->Xmm[Mrm.Reg].U64[0] = Cpu->Xmm[Mrm.Rm].U64[1];
      } else {  // MOVLPS / MOVLPD m64
        CSM_XMM S;
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 8, &S)) return CSM_FALSE;
        Cpu->Xmm[Mrm.Reg].U64[0] = S.U64[0];
      }
      return CSM_TRUE;
    }

    case 0x13:  // MOVLPS / MOVLPD m64, xmm
      if (!Mrm.IsMem) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      return SseWriteXmmRm(M, &Mrm, NextRip, AddrSize, 8, &Cpu->Xmm[Mrm.Reg]);

    case 0x14: {  // UNPCKLPS (00) / UNPCKLPD (66)
      CSM_XMM A = Cpu->Xmm[Mrm.Reg], B, R;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &B)) return CSM_FALSE;
      if (Pfx == 0x66u) {
        R.U64[0] = A.U64[0]; R.U64[1] = B.U64[0];
      } else {
        R.U32[0] = A.U32[0]; R.U32[1] = B.U32[0];
        R.U32[2] = A.U32[1]; R.U32[3] = B.U32[1];
      }
      Cpu->Xmm[Mrm.Reg] = R;
      return CSM_TRUE;
    }

    case 0x15: {  // UNPCKHPS (00) / UNPCKHPD (66)
      CSM_XMM A = Cpu->Xmm[Mrm.Reg], B, R;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &B)) return CSM_FALSE;
      if (Pfx == 0x66u) {
        R.U64[0] = A.U64[1]; R.U64[1] = B.U64[1];
      } else {
        R.U32[0] = A.U32[2]; R.U32[1] = B.U32[2];
        R.U32[2] = A.U32[3]; R.U32[3] = B.U32[3];
      }
      Cpu->Xmm[Mrm.Reg] = R;
      return CSM_TRUE;
    }

    case 0x16: {  // MOVHPS/MOVLHPS (00), MOVHPD (66), MOVSHDUP (F3)
      if (Pfx == 0xF3u) {
        CSM_XMM S;
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &S)) return CSM_FALSE;
        Cpu->Xmm[Mrm.Reg].U32[0] = S.U32[1];
        Cpu->Xmm[Mrm.Reg].U32[1] = S.U32[1];
        Cpu->Xmm[Mrm.Reg].U32[2] = S.U32[3];
        Cpu->Xmm[Mrm.Reg].U32[3] = S.U32[3];
      } else if (!Mrm.IsMem && Pfx == 0x00u) {  // MOVLHPS
        Cpu->Xmm[Mrm.Reg].U64[1] = Cpu->Xmm[Mrm.Rm].U64[0];
      } else {
        CSM_XMM S;
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 8, &S)) return CSM_FALSE;
        Cpu->Xmm[Mrm.Reg].U64[1] = S.U64[0];
      }
      return CSM_TRUE;
    }

    case 0x17: {  // MOVHPS / MOVHPD m64, xmm
      if (!Mrm.IsMem) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      CSM_XMM Tmp;
      Tmp.U64[0] = Cpu->Xmm[Mrm.Reg].U64[1];
      Tmp.U64[1] = 0;
      return SseWriteXmmRm(M, &Mrm, NextRip, AddrSize, 8, &Tmp);
    }

    case 0x28: {  // MOVAPS (00) / MOVAPD (66) [reg <- rm]
      CSM_XMM S;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &S)) return CSM_FALSE;
      Cpu->Xmm[Mrm.Reg] = S;
      return CSM_TRUE;
    }

    case 0x29:  // MOVAPS (00) / MOVAPD (66) [rm <- reg]
      return SseWriteXmmRm(M, &Mrm, NextRip, AddrSize, 16, &Cpu->Xmm[Mrm.Reg]);

    case 0x2B: {  // MOVNTPS/NTPD/NTSS/NTSD
      if (!Mrm.IsMem) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      CSM_U32 Sz = (Pfx == 0xF3u) ? 4u : (Pfx == 0xF2u) ? 8u : 16u;
      return SseWriteXmmRm(M, &Mrm, NextRip, AddrSize, Sz, &Cpu->Xmm[Mrm.Reg]);
    }

    case 0x50: {  // MOVMSKPS (00) / MOVMSKPD (66)
      if (Mrm.IsMem) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      CSM_XMM S = Cpu->Xmm[Mrm.Rm];
      CSM_U32 Mask = 0;
      if (Pfx == 0x66u) {
        if (S.U64[0] & 0x8000000000000000ULL) Mask |= 1u;
        if (S.U64[1] & 0x8000000000000000ULL) Mask |= 2u;
      } else {
        for (int I = 0; I < 4; I++) {
          if (S.U32[I] & 0x80000000u) Mask |= (1u << I);
        }
      }
      Cpu->Regs[Mrm.Reg] = (CSM_U64)Mask;
      return CSM_TRUE;
    }

    case 0x6E: {  // MOVD / MOVQ xmm/mm, r/m32 or r/m64
      CSM_U64 Val;
      if (!SseReadGprRm(M, &Mrm, NextRip, AddrSize, RexW ? 8u : 4u, &Val)) return CSM_FALSE;
      if (Pfx == 0x66u) {
        Cpu->Xmm[Mrm.Reg].U64[0] = Val;
        Cpu->Xmm[Mrm.Reg].U64[1] = 0;
      } else {
        MmxWrite(Cpu, Mrm.RawReg, Val);
      }
      return CSM_TRUE;
    }

    case 0x6F: {  // MOVDQA (66), MOVDQU (F3), MOVQ mm (00) [reg <- rm]
      if (Pfx == 0x00u) {
        CSM_U64 V;
        if (!SseReadMmxRm(M, &Mrm, NextRip, AddrSize, &V)) return CSM_FALSE;
        MmxWrite(Cpu, Mrm.RawReg, V);
      } else {
        CSM_XMM V;
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &V)) return CSM_FALSE;
        Cpu->Xmm[Mrm.Reg] = V;
      }
      return CSM_TRUE;
    }

    case 0x7E: {  // MOVD/Q r/m, xmm (66) | MOVQ xmm, xmm/m64 (F3) | MOVD/Q r/m, mm (00)
      if (Pfx == 0xF3u) {
        CSM_XMM S;
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 8, &S)) return CSM_FALSE;
        Cpu->Xmm[Mrm.Reg].U64[0] = S.U64[0];
        Cpu->Xmm[Mrm.Reg].U64[1] = 0;
        return CSM_TRUE;
      }
      CSM_U64 Val = (Pfx == 0x66u) ? Cpu->Xmm[Mrm.Reg].U64[0] : MmxRead(Cpu, Mrm.RawReg);
      return SseWriteGprRm(M, &Mrm, NextRip, AddrSize, RexW ? 8u : 4u, Val);
    }

    case 0x7F: {  // MOVDQA (66), MOVDQU (F3), MOVQ mm (00) [rm <- reg]
      if (Pfx == 0x00u) {
        return SseWriteMmxRm(M, &Mrm, NextRip, AddrSize, MmxRead(Cpu, Mrm.RawReg));
      }
      return SseWriteXmmRm(M, &Mrm, NextRip, AddrSize, 16, &Cpu->Xmm[Mrm.Reg]);
    }

    case 0xD6: {  // MOVQ xmm/m64, xmm (66) | MOVQ2DQ (F3) | MOVDQ2Q (F2)
      if (Pfx == 0x66u) {
        if (!Mrm.IsMem) {
          Cpu->Xmm[Mrm.Rm].U64[0] = Cpu->Xmm[Mrm.Reg].U64[0];
          Cpu->Xmm[Mrm.Rm].U64[1] = 0;
          return CSM_TRUE;
        }
        return SseWriteXmmRm(M, &Mrm, NextRip, AddrSize, 8, &Cpu->Xmm[Mrm.Reg]);
      } else if (Pfx == 0xF3u) {
        Cpu->Xmm[Mrm.Reg].U64[0] = MmxRead(Cpu, Mrm.Rm & 7u);
        Cpu->Xmm[Mrm.Reg].U64[1] = 0;
        return CSM_TRUE;
      } else if (Pfx == 0xF2u) {
        MmxWrite(Cpu, Mrm.RawReg, Cpu->Xmm[Mrm.Rm].U64[0]);
        return CSM_TRUE;
      }
      CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
      return CSM_FALSE;
    }

    case 0xD7: {  // PMOVMSKB
      if (Mrm.IsMem) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      CSM_U32 Mask = 0;
      if (Pfx == 0x66u) {
        for (int I = 0; I < 16; I++) {
          if (Cpu->Xmm[Mrm.Rm].U8[I] & 0x80u) Mask |= (1u << I);
        }
      } else {
        CSM_XMM T;
        T.U64[0] = MmxRead(Cpu, Mrm.Rm & 7u);
        for (int I = 0; I < 8; I++) {
          if (T.U8[I] & 0x80u) Mask |= (1u << I);
        }
      }
      Cpu->Regs[Mrm.Reg] = (CSM_U64)Mask;
      return CSM_TRUE;
    }

    case 0xE7:  // MOVNTDQ (66) / MOVNTQ (00)
      if (!Mrm.IsMem) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      if (Pfx == 0x66u) return SseWriteXmmRm(M, &Mrm, NextRip, AddrSize, 16, &Cpu->Xmm[Mrm.Reg]);
      return SseWriteMmxRm(M, &Mrm, NextRip, AddrSize, MmxRead(Cpu, Mrm.RawReg));

    case 0xF0:  // LDDQU (F2 0F F0)
      if (Pfx != 0xF2u || !Mrm.IsMem) {
        CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
        return CSM_FALSE;
      }
      return SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &Cpu->Xmm[Mrm.Reg]);

    case 0xF7: {  // MASKMOVDQU (66) / MASKMOVQ (00)
      if (Mrm.IsMem) { CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0); return CSM_FALSE; }
      X86_SEG_ID DstSeg = ((CSM_U32)SegOvr <= 5u) ? SegOvr : X86_SEG_DS;
      CSM_U64 Base = (AddrSize == 2u) ? (Cpu->Regs[X86_RDI] & 0xFFFFULL) :
                     (AddrSize == 4u) ? (Cpu->Regs[X86_RDI] & 0xFFFFFFFFULL) :
                                        Cpu->Regs[X86_RDI];
      if (Pfx == 0x66u) {
        for (CSM_U32 I = 0; I < 16u; I++) {
          if (Cpu->Xmm[Mrm.Rm].U8[I] & 0x80u) {
            if (!CsmMemWrite(M, DstSeg, Base + I, 1, &Cpu->Xmm[Mrm.Reg].U8[I])) return CSM_FALSE;
          }
        }
      } else {
        CSM_XMM Data, Mask;
        Data.U64[0] = MmxRead(Cpu, Mrm.RawReg);
        Mask.U64[0] = MmxRead(Cpu, Mrm.Rm & 7u);
        for (CSM_U32 I = 0; I < 8u; I++) {
          if (Mask.U8[I] & 0x80u) {
            if (!CsmMemWrite(M, DstSeg, Base + I, 1, &Data.U8[I])) return CSM_FALSE;
          }
        }
      }
      return CSM_TRUE;
    }

    // -----------------------------------------------------------------------
    // Conversions (0F 2A, 2C, 2D, 5A, 5B, E6)
    // -----------------------------------------------------------------------
    case 0x2A: {  // CVTPI2PS (00), CVTPI2PD (66), CVTSI2SS (F3), CVTSI2SD (F2)
      if (Pfx == 0xF3u || Pfx == 0xF2u) {
        CSM_U64 Val;
        if (!SseReadGprRm(M, &Mrm, NextRip, AddrSize, RexW ? 8u : 4u, &Val)) return CSM_FALSE;
        CSM_S64 SVal = RexW ? (CSM_S64)Val : (CSM_S64)(CSM_S32)(CSM_U32)Val;
        if (Pfx == 0xF3u) Cpu->Xmm[Mrm.Reg].F32[0] = (float)SVal;
        else              Cpu->Xmm[Mrm.Reg].F64[0] = (double)SVal;
      } else {
        CSM_U64 Mm;
        if (!SseReadMmxRm(M, &Mrm, NextRip, AddrSize, &Mm)) return CSM_FALSE;
        CSM_S32 Lo = (CSM_S32)(CSM_U32)Mm;
        CSM_S32 Hi = (CSM_S32)(CSM_U32)(Mm >> 32);
        if (Pfx == 0x66u) {
          Cpu->Xmm[Mrm.Reg].F64[0] = (double)Lo;
          Cpu->Xmm[Mrm.Reg].F64[1] = (double)Hi;
        } else {
          Cpu->Xmm[Mrm.Reg].F32[0] = (float)Lo;
          Cpu->Xmm[Mrm.Reg].F32[1] = (float)Hi;
        }
      }
      return CSM_TRUE;
    }

    case 0x2C:    // CVTT(PS2PI/PD2PI/SS2SI/SD2SI) (truncate)
    case 0x2D: {  // CVT(PS2PI/PD2PI/SS2SI/SD2SI)  (MXCSR RC)
      CSM_U32 Rc = (Op2 == 0x2Cu) ? 3u : MxRc;
      if (Pfx == 0xF3u || Pfx == 0xF2u) {
        CSM_XMM S;
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, (Pfx == 0xF3u) ? 4u : 8u, &S)) return CSM_FALSE;
        double D = (Pfx == 0xF3u) ? (double)S.F32[0] : S.F64[0];
        if (RexW) {
          Cpu->Regs[Mrm.Reg] = (CSM_U64)CsmDoubleToS64(D, Rc);
        } else {
          Cpu->Regs[Mrm.Reg] = (CSM_U64)(CSM_U32)CsmDoubleToS32(D, Rc);
        }
      } else if (Pfx == 0x66u) {
        CSM_XMM S;
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &S)) return CSM_FALSE;
        CSM_U32 Lo = (CSM_U32)CsmDoubleToS32(S.F64[0], Rc);
        CSM_U32 Hi = (CSM_U32)CsmDoubleToS32(S.F64[1], Rc);
        MmxWrite(Cpu, Mrm.RawReg, (CSM_U64)Lo | ((CSM_U64)Hi << 32));
      } else {
        CSM_XMM S;
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 8, &S)) return CSM_FALSE;
        CSM_U32 Lo = (CSM_U32)CsmDoubleToS32((double)S.F32[0], Rc);
        CSM_U32 Hi = (CSM_U32)CsmDoubleToS32((double)S.F32[1], Rc);
        MmxWrite(Cpu, Mrm.RawReg, (CSM_U64)Lo | ((CSM_U64)Hi << 32));
      }
      return CSM_TRUE;
    }

    case 0x2E:    // UCOMISS / UCOMISD
    case 0x2F: {  // COMISS / COMISD
      CSM_XMM S;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, (Pfx == 0x66u) ? 8u : 4u, &S)) return CSM_FALSE;
      if (Pfx == 0x66u) {
        FpuSetCondFlags(Cpu, Cpu->Xmm[Mrm.Reg].F64[0], S.F64[0]);
      } else {
        FpuSetCondFlags(Cpu, (double)Cpu->Xmm[Mrm.Reg].F32[0], (double)S.F32[0]);
      }
      return CSM_TRUE;
    }

    case 0x5A: {  // CVTPS2PD (00), CVTPD2PS (66), CVTSS2SD (F3), CVTSD2SS (F2)
      CSM_XMM S;
      if (Pfx == 0x00u) {
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 8, &S)) return CSM_FALSE;
        Cpu->Xmm[Mrm.Reg].F64[0] = (double)S.F32[0];
        Cpu->Xmm[Mrm.Reg].F64[1] = (double)S.F32[1];
      } else if (Pfx == 0x66u) {
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &S)) return CSM_FALSE;
        Cpu->Xmm[Mrm.Reg].F32[0] = (float)S.F64[0];
        Cpu->Xmm[Mrm.Reg].F32[1] = (float)S.F64[1];
        Cpu->Xmm[Mrm.Reg].U64[1] = 0;
      } else if (Pfx == 0xF3u) {
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 4, &S)) return CSM_FALSE;
        Cpu->Xmm[Mrm.Reg].F64[0] = (double)S.F32[0];
      } else {
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 8, &S)) return CSM_FALSE;
        Cpu->Xmm[Mrm.Reg].F32[0] = (float)S.F64[0];
      }
      return CSM_TRUE;
    }

    case 0x5B: {  // CVTDQ2PS (00), CVTPS2DQ (66), CVTTPS2DQ (F3)
      CSM_XMM S, R;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &S)) return CSM_FALSE;
      if (Pfx == 0x00u) {
        for (int I = 0; I < 4; I++) R.F32[I] = (float)S.S32[I];
      } else {
        CSM_U32 Rc = (Pfx == 0xF3u) ? 3u : MxRc;
        for (int I = 0; I < 4; I++) R.S32[I] = CsmDoubleToS32((double)S.F32[I], Rc);
      }
      Cpu->Xmm[Mrm.Reg] = R;
      return CSM_TRUE;
    }

    case 0xE6: {  // CVTDQ2PD (F3), CVTPD2DQ (F2), CVTTPD2DQ (66)
      CSM_XMM S, R;
      R.U64[0] = R.U64[1] = 0;
      if (Pfx == 0xF3u) {
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 8, &S)) return CSM_FALSE;
        R.F64[0] = (double)S.S32[0];
        R.F64[1] = (double)S.S32[1];
      } else if (Pfx == 0xF2u || Pfx == 0x66u) {
        if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &S)) return CSM_FALSE;
        CSM_U32 Rc = (Pfx == 0x66u) ? 3u : MxRc;
        R.S32[0] = CsmDoubleToS32(S.F64[0], Rc);
        R.S32[1] = CsmDoubleToS32(S.F64[1], Rc);
      } else {
        CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
        return CSM_FALSE;
      }
      Cpu->Xmm[Mrm.Reg] = R;
      return CSM_TRUE;
    }

    // -----------------------------------------------------------------------
    // Scalar & Packed FP Arithmetic (0F 51..59, 5C..5F, 7C, 7D, D0)
    // -----------------------------------------------------------------------
    case 0x51: case 0x52: case 0x53:
    case 0x54: case 0x55: case 0x56: case 0x57:
    case 0x58: case 0x59: case 0x5C: case 0x5D: case 0x5E: case 0x5F: {
      CSM_U32 MemSz = (Pfx == 0xF3u) ? 4u : (Pfx == 0xF2u) ? 8u : 16u;
      CSM_XMM A = Cpu->Xmm[Mrm.Reg], B;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, MemSz, &B)) return CSM_FALSE;

      // Bitwise logical (54..57) are always 128-bit
      if (Op2 >= 0x54u && Op2 <= 0x57u) {
        for (int I = 0; I < 2; I++) {
          if (Op2 == 0x54u) A.U64[I] &= B.U64[I];
          else if (Op2 == 0x55u) A.U64[I] = (~A.U64[I]) & B.U64[I];
          else if (Op2 == 0x56u) A.U64[I] |= B.U64[I];
          else                   A.U64[I] ^= B.U64[I];
        }
        Cpu->Xmm[Mrm.Reg] = A;
        return CSM_TRUE;
      }

      if (Pfx == 0x00u || Pfx == 0xF3u) {  // Single-precision (packed or scalar)
        int Count = (Pfx == 0xF3u) ? 1 : 4;
        for (int I = 0; I < Count; I++) {
          float X = A.F32[I], Y = B.F32[I];
          switch (Op2) {
            case 0x51: A.F32[I] = CsmSqrtF(Y); break;
            case 0x52: A.F32[I] = 1.0f / CsmSqrtF(Y); break;
            case 0x53: A.F32[I] = 1.0f / Y; break;
            case 0x58: A.F32[I] = X + Y; break;
            case 0x59: A.F32[I] = X * Y; break;
            case 0x5C: A.F32[I] = X - Y; break;
            case 0x5D: A.F32[I] = (X < Y) ? X : Y; break;
            case 0x5E: A.F32[I] = X / Y; break;
            case 0x5F: A.F32[I] = (X > Y) ? X : Y; break;
          }
        }
      } else {  // Double-precision (66 packed or F2 scalar)
        int Count = (Pfx == 0xF2u) ? 1 : 2;
        for (int I = 0; I < Count; I++) {
          double X = A.F64[I], Y = B.F64[I];
          switch (Op2) {
            case 0x51: A.F64[I] = CsmSqrtD(Y); break;
            case 0x58: A.F64[I] = X + Y; break;
            case 0x59: A.F64[I] = X * Y; break;
            case 0x5C: A.F64[I] = X - Y; break;
            case 0x5D: A.F64[I] = (X < Y) ? X : Y; break;
            case 0x5E: A.F64[I] = X / Y; break;
            case 0x5F: A.F64[I] = (X > Y) ? X : Y; break;
            default:
              CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
              return CSM_FALSE;
          }
        }
      }
      Cpu->Xmm[Mrm.Reg] = A;
      return CSM_TRUE;
    }

    case 0x7C:    // HADDPD (66) / HADDPS (F2)
    case 0x7D:    // HSUBPD (66) / HSUBPS (F2)
    case 0xD0: {  // ADDSUBPD (66) / ADDSUBPS (F2)
      if (Pfx != 0x66u && Pfx != 0xF2u) {
        CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
        return CSM_FALSE;
      }
      CSM_XMM A = Cpu->Xmm[Mrm.Reg], B, R;
      if (!SseReadXmmRm(M, &Mrm, NextRip, AddrSize, 16, &B)) return CSM_FALSE;
      if (Pfx == 0x66u) {
        if (Op2 == 0x7Cu) {
          R.F64[0] = A.F64[0] + A.F64[1];
          R.F64[1] = B.F64[0] + B.F64[1];
        } else if (Op2 == 0x7Du) {
          R.F64[0] = A.F64[0] - A.F64[1];
          R.F64[1] = B.F64[0] - B.F64[1];
        } else {
          R.F64[0] = A.F64[0] - B.F64[0];
          R.F64[1] = A.F64[1] + B.F64[1];
        }
      } else {
        if (Op2 == 0x7Cu) {
          R.F32[0] = A.F32[0] + A.F32[1]; R.F32[1] = A.F32[2] + A.F32[3];
          R.F32[2] = B.F32[0] + B.F32[1]; R.F32[3] = B.F32[2] + B.F32[3];
        } else if (Op2 == 0x7Du) {
          R.F32[0] = A.F32[0] - A.F32[1]; R.F32[1] = A.F32[2] - A.F32[3];
          R.F32[2] = B.F32[0] - B.F32[1]; R.F32[3] = B.F32[2] - B.F32[3];
        } else {
          R.F32[0] = A.F32[0] - B.F32[0]; R.F32[1] = A.F32[1] + B.F32[1];
          R.F32[2] = A.F32[2] - B.F32[2]; R.F32[3] = A.F32[3] + B.F32[3];
        }
      }
      Cpu->Xmm[Mrm.Reg] = R;
      return CSM_TRUE;
    }

    // -----------------------------------------------------------------------
    // Packed Integer (XMM 66 & MMX 00)
    // -----------------------------------------------------------------------
    case 0x60: case 0x61: case 0x62: case 0x63:
    case 0x64: case 0x65: case 0x66: case 0x67:
    case 0x68: case 0x69: case 0x6A: case 0x6B:
    case 0x6C: case 0x6D:
    case 0x74: case 0x75: case 0x76:
    case 0xD1: case 0xD2: case 0xD3: case 0xD4: case 0xD5:
    case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF:
    case 0xE0: case 0xE1: case 0xE2: case 0xE3: case 0xE4: case 0xE5:
    case 0xE8: case 0xE9: case 0xEA: case 0xEB: case 0xEC: case 0xED: case 0xEE: case 0xEF:
    case 0xF1: case 0xF2: case 0xF3: case 0xF4: case 0xF5: case 0xF6:
    case 0xF8: case 0xF9: case 0xFA: case 0xFB: case 0xFC: case 0xFD: case 0xFE:
      return SseExecPackedInt(M, Pfx, Op2, &Mrm, NextRip, AddrSize);

    default:
      CsmRaiseException(M, X86_EXC_UD, CSM_FALSE, 0);
      return CSM_FALSE;
  }
}
