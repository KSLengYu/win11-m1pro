/** @file
  Aurora CSM - Module C: AArch64 Hardware-TSO Dynamic Binary Translator (JIT).

  Translates hot x86_64 Long Mode and flat 32-bit Protected Mode basic blocks
  into native AArch64 machine code with inline Software-TLB checks, exact x86
  RFLAGS materialization, Self-Modifying Code (SMC) page tracking, and Apple
  Silicon Hardware-TSO acceleration (zero DMB ISH barriers when ACTLR_EL1.EnTSO
  is active; conservative DMB ISH store barriers otherwise).

  Falls back seamlessly to CsmCpuStepOne() on non-AArch64 hosts, unsupported
  opcodes, 16-bit Real Mode, non-flat 32-bit segments, TLB misses, MMIO, SMC
  pages, or when Host.AllocJit returns NULL.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AuroraCsmMachine.h"

#ifdef AURORA_CSM_HOST
#include <stdlib.h>
#define CSM_OFFSETOF(Type, Field) offsetof(Type, Field)
#elif defined(OFFSET_OF)
#define CSM_OFFSETOF(Type, Field) OFFSET_OF(Type, Field)
#else
#define CSM_OFFSETOF(Type, Field) __builtin_offsetof(Type, Field)
#endif

// ---------------------------------------------------------------------------
// Compile-Time Contract Verification
// ---------------------------------------------------------------------------
_Static_assert(((CSM_TLB_ENTRIES * sizeof(CSM_TLB_ENTRY)) & 0xFFFu) == 0u &&
               ((CSM_TLB_ENTRIES * sizeof(CSM_TLB_ENTRY)) >> 12) <= 4095u,
               "TlbRead byte size must be a 4 KiB multiple encodable in ADD imm12<<12");
_Static_assert(CSM_TLB_FLAG_WRITABLE == (1u << 3), "JIT TBZ assumes WRITABLE is bit 3");
_Static_assert(CSM_OFFSETOF(CSM_CPU_STATE, Regs) == 0u, "JIT assumes Regs at offset 0");
_Static_assert(CSM_OFFSETOF(CSM_CPU_STATE, Rip) == 0x80u, "JIT assumes Rip at offset 0x80");
_Static_assert(CSM_OFFSETOF(CSM_CPU_STATE, Rflags) == 0x88u, "JIT assumes Rflags at offset 0x88");
_Static_assert(X86_FLAG_CF == (1ULL << 0), "CF bit mismatch");
_Static_assert(X86_FLAG_PF == (1ULL << 2), "PF bit mismatch");
_Static_assert(X86_FLAG_AF == (1ULL << 4), "AF bit mismatch");
_Static_assert(X86_FLAG_ZF == (1ULL << 6), "ZF bit mismatch");
_Static_assert(X86_FLAG_SF == (1ULL << 7), "SF bit mismatch");
_Static_assert(X86_FLAG_OF == (1ULL << 11), "OF bit mismatch");

#if defined(__aarch64__) || defined(_M_ARM64)
#define CSM_JIT_AARCH64 1
_Static_assert(sizeof(CSM_TLB_ENTRY) == 32u, "JIT assumes 32-byte CSM_TLB_ENTRY on AArch64");
_Static_assert(CSM_OFFSETOF(CSM_TLB_ENTRY, Tag) == 0u, "TLB Tag offset mismatch");
_Static_assert(CSM_OFFSETOF(CSM_TLB_ENTRY, HostAddend) == 8u, "TLB HostAddend offset mismatch");
_Static_assert(CSM_OFFSETOF(CSM_TLB_ENTRY, PhysPage) == 16u, "TLB PhysPage offset mismatch");
_Static_assert(CSM_OFFSETOF(CSM_TLB_ENTRY, Flags) == 24u, "TLB Flags offset mismatch");
_Static_assert((CSM_OFFSETOF(CSM_CPU_STATE, TlbWrite) - CSM_OFFSETOF(CSM_CPU_STATE, TlbRead)) ==
               (CSM_TLB_ENTRIES * sizeof(CSM_TLB_ENTRY)),
               "TlbWrite must immediately follow TlbRead");
_Static_assert((CSM_OFFSETOF(CSM_CPU_STATE, Seg) + X86_SEG_GS * sizeof(CSM_SEG) + CSM_OFFSETOF(CSM_SEG, Base)) < 32760u,
               "Seg[].Base must fit AArch64 scaled LDR offset");
_Static_assert((CSM_OFFSETOF(CSM_CPU_STATE, Xmm) & 15u) == 0u &&
               (CSM_OFFSETOF(CSM_CPU_STATE, Xmm) + 16u * sizeof(CSM_XMM)) < 16380u,
               "Xmm[] must be 16B-aligned and fit AArch64 scaled LDR/STR S/D/Q offset");
_Static_assert(CSM_OFFSETOF(CSM_CPU_STATE, Mxcsr) < 16380u, "Mxcsr offset mismatch");
_Static_assert(CSM_OFFSETOF(CSM_CPU_STATE, Cr8) < 32760u, "Cr8 offset mismatch");
_Static_assert(CSM_OFFSETOF(CSM_CPU_STATE, Cr4) < 32760u, "Cr4 offset mismatch");
_Static_assert(CSM_OFFSETOF(CSM_CPU_STATE, MsrKernelGsBase) < 32760u, "MsrKernelGsBase offset mismatch");
_Static_assert(CSM_OFFSETOF(CSM_CPU_STATE, TscOffset) < 32760u, "TscOffset offset mismatch");
_Static_assert(CSM_OFFSETOF(CSM_CPU_STATE, LastRawTsc) < 32760u, "LastRawTsc offset mismatch");
_Static_assert(CSM_OFFSETOF(CSM_CPU_STATE, MsrTscAux) < 16380u, "MsrTscAux offset mismatch");
_Static_assert(CSM_OFFSETOF(CSM_CPU_STATE, LapicIrrMaxVec) < 16380u, "LapicIrrMaxVec offset mismatch");
#else
#define CSM_JIT_AARCH64 0
#endif

// ---------------------------------------------------------------------------
// JIT Cache & Translation Constants
// ---------------------------------------------------------------------------
#define JIT_DEFAULT_CACHE_BYTES (64u * 1024u * 1024u)
#define JIT_MIN_CACHE_BYTES     (64u * 1024u)
#define JIT_BLOCK_SETS          32768u
#define JIT_BLOCK_WAYS          2u
#define JIT_BLOCK_MASK          (JIT_BLOCK_SETS - 1u)
#define JIT_FASTMAP_BITS        16u
#define JIT_FASTMAP_SLOTS       (1u << JIT_FASTMAP_BITS)
#define JIT_FASTMAP_MASK        (JIT_FASTMAP_SLOTS - 1u)
#define JIT_PAGE_GEN_SLOTS      8192u
#define JIT_PAGE_GEN_MASK       (JIT_PAGE_GEN_SLOTS - 1u)
#define JIT_MAX_INSNS_PER_BLOCK 64u
#define JIT_STAGE_WORDS         4096u
#define JIT_MAX_FIXUPS          512u
#define JIT_MAX_BAILS           128u
#define JIT_MAX_HW_EX           256u
#define JIT_MAX_EXT_FIXUPS      256u
#define JIT_MAX_DIRECT_EXITS    5u
#define JIT_MAX_SIDE_EXITS      3u
#define JIT_MAX_CROSS_CHAINS    8192u
#define JIT_RAS_MAX_DEPTH       16u
#define JIT_CODE_ALIGN          16u
#define JIT_MIN_FREE_BYTES      (JIT_STAGE_WORDS * 4u)

#define X86_FLAGS_OSZAPC        (X86_FLAG_OF | X86_FLAG_SF | X86_FLAG_ZF | \
                                 X86_FLAG_AF | X86_FLAG_PF | X86_FLAG_CF)
#define X86_FLAGS_OSZAP         (X86_FLAG_OF | X86_FLAG_SF | X86_FLAG_ZF | \
                                 X86_FLAG_AF | X86_FLAG_PF)

// Persistent JIT Trampoline calling convention:
//   X0 = Ctx, X1 = Cpu, X2 = FirstBlockNativeCode, X3 = Budget
//   Returns: low 32 bits = total x86 insns executed in burst; bit 32 = mid-block bail flag
typedef CSM_U64 (*CSM_JIT_TRAMP_FN)(CSM_JIT_CTX *Ctx, CSM_CPU_STATE *Cpu,
                                    void *FirstBlock, CSM_U64 Budget);

typedef struct CSM_ALIGNED(32) {
  CSM_U64  LinearRip;   // +0x00
  CSM_U64  KeyGen;      // +0x08
  void     *NativeCode; // +0x10
  CSM_U64  Pad;         // +0x18
} CSM_JIT_FAST_ENTRY;

typedef struct {
  CSM_U64  PhysRip;
  CSM_U64  LinearRip;
  CSM_U64  PhysPage;
  CSM_U64  EndRip;
  void     *NativeCode;
  CSM_U32  KeyFlags;
  CSM_U32  GlobalGen;
  CSM_U32  PageGen;
  CSM_U16  InsnCount;
  CSM_U16  Valid;
  // Same-page direct branch chaining patch sites (up to 2 per block: taken + not-taken)
  CSM_U32  *ChainPatchPtr[JIT_MAX_DIRECT_EXITS];
  CSM_U64  ChainTargetRip[JIT_MAX_DIRECT_EXITS];
  CSM_U8   ChainCount;
} CSM_JIT_BLOCK;

#if CSM_JIT_AARCH64
typedef enum {
  FIX_B     = 0,
  FIX_BCOND = 1,
  FIX_CBZ   = 2,
  FIX_TBZ   = 3
} JIT_FIXUP_KIND;

typedef struct {
  CSM_U32        WordIdx;
  CSM_U32        BailIdx;   // Index into Bails[]
  JIT_FIXUP_KIND Kind;
} JIT_FIXUP;

typedef struct {
  CSM_U32  WordIdx;
  void     *TargetAddr;     // External code address inside CodeBase (stub or chained block)
  CSM_BOOL IsCall;          // TRUE -> BL, FALSE -> B
} JIT_EXT_FIXUP;

typedef enum {
  CC_OP_CLEAN = 0u,
  CC_OP_LOGIC = 1u,
  CC_OP_ADD   = 2u, // bit0=0 (add), bit2=0 (update CF)
  CC_OP_SUB   = 3u, // bit0=1 (sub), bit2=0 (update CF)
  CC_OP_INC   = 4u, // bit0=0 (add), bit2=1 (preserve CF)
  CC_OP_DEC   = 5u  // bit0=1 (sub), bit2=1 (preserve CF)
} JIT_CC_OP;

typedef enum {
  CC_ST_UNKNOWN  = 0u,
  CC_ST_CLEAN    = 1u,
  CC_ST_DEFERRED = 2u,
  CC_ST_VIRTUAL  = 3u
} JIT_CC_STATE;

typedef struct {
  CSM_BOOL  Valid;      // TRUE iff deferred flag recipe lives purely in live AArch64 regs/imm
  JIT_CC_OP Kind;       // CC_OP_LOGIC, CC_OP_ADD, CC_OP_SUB, CC_OP_INC, CC_OP_DEC
  CSM_U8    Size;       // 1, 2, 4, or 8
  CSM_BOOL  IsCmp;      // TRUE: Res wasn't kept in a reg -> recompute Res = A - B in cold stub
  CSM_BOOL  InPlace;    // TRUE: ResReg == AReg overwritten in-place -> orig A = Res -/+ B
  CSM_BOOL  HasImmB;    // TRUE: operand B is ImmB (not BReg)
  CSM_BOOL  NeedPrevCf; // TRUE: INC/DEC needs prior Ctx->CcOp materialized into X23.CF first
  CSM_U8    ResReg;     // Pinned A64 reg (or A64_XZR) holding Res
  CSM_U8    AReg;       // Pinned A64 reg holding A (ignored if LOGIC or InPlace)
  CSM_U8    BReg;       // Pinned A64 reg holding B (ignored if LOGIC or HasImmB)
  CSM_U64   ImmB;       // Constant B (when HasImmB == TRUE)
} JIT_VIRT_CC;

typedef enum {
  NZCV_NONE   = 0u,
  NZCV_SUB    = 1u, // SUBS or CMP #0 (C=1,V=0 -> CF=0,OF=0): all 14 non-parity x86 Cc!
  NZCV_ADD    = 2u, // ADDS: O,NO,B,AE,E,NE,S,NS,L,GE,LE,G
  NZCV_LOGIC  = 3u, // ANDS (only N,Z guaranteed; OF=0,CF=0): E,NE,BE,A,S,NS,L,GE
  NZCV_INCDEC = 4u  // ADDS/SUBS #1 (CF preserved): O,NO,E,NE,S,NS,L,GE,LE,G
} JIT_NZCV_KIND;

typedef struct {
  CSM_U64     Rip;
  CSM_U32     InsnsDone;
  JIT_VIRT_CC VirtCc;
} JIT_BAIL;

typedef struct {
  CSM_U32  *PatchPtr;
  CSM_U32  OrigWord;
} CSM_JIT_CROSS_CHAIN;

typedef struct {
  CSM_U64     TargetRip;
  CSM_U32     InsnsDone;
  CSM_U32     BudgetBrWordIdx;      // B.LE -> ColdExit_Target
  CSM_U32     PatchWordIdx;         // B/BL -> DirectTarget or ColdDispatch_Target
  CSM_U32     OrigColdDispWord;     // Fallback B/BL ColdDispatch_Target word for cross-page unpatch
  void        *DirectTarget;        // Pre-resolved target (same-page or cross-page FastMap)
  JIT_VIRT_CC ExitVirtCc;           // Virtual deferred flags to flush on ColdExit / ColdDispatch
  CSM_BOOL    SamePage;
  CSM_BOOL    IsCall;               // TRUE -> BL (hardware RSB CALL), FALSE -> B
  CSM_BOOL    HasBudgetBr;          // TRUE if BudgetBrWordIdx needs ColdExit_Target
  CSM_BOOL    PreChainCrossGlobal;  // Pre-chained cross-page global/flat target
  CSM_BOOL    PreChainCrossLocal;   // Pre-chained cross-page local (per-CR3) target
} JIT_DIRECT_EXIT;

typedef struct {
  CSM_U32  FaultWordIdx;     // Native instruction word offset inside block
  CSM_U32  BailIdx;          // Index into E->Bails[] -> BailStub word offset
} JIT_HW_EX;

typedef struct {
  CSM_BOOL Valid;
  CSM_BOOL IsWrite;     // TRUE if validated for write (implies readable too!)
  CSM_BOOL RipRel;
  CSM_BOOL HasBase;
  CSM_BOOL HasIndex;
  CSM_BOOL HasStoreVal; // TRUE if StoreValReg holds exact value just stored to this RAM EA!
  CSM_U8   StoreValReg; // Pinned A64 GPR holding the stored value
  CSM_U8   StoreSize;   // Stored byte size (4 or 8)
  CSM_U8   Base;
  CSM_U8   Index;
  CSM_U8   Scale;
  CSM_U8   SegPrefix;
  CSM_U8   AddrSize;
  CSM_U8   Size;
  CSM_U64  RipTarget;
  CSM_S64  Disp;
} JIT_MEM_CACHE;

typedef struct {
  CSM_U32      BrWordIdx;
  CSM_U64      TargetRip;
  CSM_U32      InsnsDone;
  JIT_CC_STATE CcState;
  JIT_VIRT_CC  VirtCc;
} JIT_SIDE_EXIT;

typedef struct {
  CSM_U32         *Buf;
  CSM_U32         Cap;
  CSM_U32         Pos;
  CSM_BOOL        Overflow;
  CSM_BOOL        TsoActive;
  CSM_BOOL        HwMmuActive;
  CSM_BOOL        Is64;
  CSM_BOOL        Cpl3;
  CSM_BOOL        SseReady;
  CSM_BOOL        JustZeroedEdx;    // TRUE iff immediately preceding insn zeroed 32/64-bit EDX/RDX
  CSM_U32         LiveFlags;        // OSZAPC bits live after current instruction
  CSM_BOOL        NeedNzcv;         // TRUE if next instruction can fuse live hardware NZCV
  JIT_CC_STATE    CcState;          // Lazy-flag coherence state within current block
  JIT_VIRT_CC     VirtCc;           // Compile-time zero-store deferred flags recipe
  JIT_NZCV_KIND   NzcvKind;         // Valid hardware NZCV kind from immediately preceding ALU op
  JIT_MEM_CACHE   MemCache;         // 1-entry intra-block X5 host/shadow address CSE cache
  CSM_U64         BlockLinearRip;
  CSM_U64         BlockPhysPage;
  CSM_U32         BlockKeyFlags;
  const CSM_U8    *BlockCodePtr;    // Guest bytes starting at BlockLinearRip
  CSM_U32         BlockPageRem;     // Bytes remaining in BlockLinearRip's 4 KiB page
  CSM_BOOL        BlockCodeIsRam;   // TRUE if BlockCodePtr points into contiguous 4 KiB RAM page
  void            *BlockDstCode;
  CSM_JIT_CTX     *Ctx;
  CSM_U32         CurBailIdx;       // Current instruction's bail target index (0xFFFFFFFFu if none)
  CSM_U64         CurInsnRip;
  CSM_U32         CurInsnsDone;
  JIT_FIXUP       Fixups[JIT_MAX_FIXUPS];
  CSM_U32         FixupCount;
  JIT_EXT_FIXUP   ExtFixups[JIT_MAX_EXT_FIXUPS];
  CSM_U32         ExtFixupCount;
  JIT_BAIL        Bails[JIT_MAX_BAILS];
  CSM_U32         BailCount;
  JIT_HW_EX       HwEx[JIT_MAX_HW_EX];
  CSM_U32         HwExCount;
  JIT_DIRECT_EXIT DirectExits[JIT_MAX_DIRECT_EXITS];
  CSM_U32         DirectExitCount;
  JIT_SIDE_EXIT   SideExits[JIT_MAX_SIDE_EXITS];
  CSM_U32         SideExitCount;
} JIT_EMIT;
#endif

struct CSM_JIT_CTX {
  // Hot fields at low fixed offsets accessed directly by stubs & blocks via X20!
  CSM_U64            ActiveKeyGen;                 // Offset 0x000 (invalidated on CR3/TLB/SMC)
  CSM_U64            GlobalKeyGen;                 // Offset 0x008 (survives MOV CR3 for PTE_G kernel code!)
  CSM_U64            CcOp;                         // Offset 0x010 (0=clean X23; else (SzCode<<4)|JIT_CC_OP)
  CSM_U64            CcRes;                        // Offset 0x018 (deferred ALU result)
  CSM_U64            CcA;                          // Offset 0x020 (deferred ALU operand A)
  CSM_U64            CcB;                          // Offset 0x028 (deferred ALU operand B)
  CSM_U64            PadHotLine[2];                // Offset 0x030..0x03F (keep cache line 0 read-hot!)
  CSM_U64            LastPatchPtr;                 // Offset 0x040 (ColdDispatch runtime chain patch site)
  CSM_U64            LastPatchRip;                 // Offset 0x048 (TargetRip for LastPatchPtr)
  CSM_U64            BurstInitBudget;              // Offset 0x050 (BurstDone = BurstInitBudget - X15!)
  CSM_U64            PadPatchLine[5];              // Offset 0x058..0x07F -> 128-byte alignment
  CSM_JIT_FAST_ENTRY FastMap[JIT_FASTMAP_SLOTS];   // Offset 0x080 (2 MiB 64K-slot direct-mapped stub cache)

  CSM_U8        *CodeBase;
  CSM_SIZE      CodeCap;
  CSM_SIZE      CodeUsed;
  CSM_SIZE      StubsEnd;
  void          *TrampolineEntry;
  void          *TrampolineExit;
  void          *IndirectDispatchStub;
  void          *MaterializeFlagsStub;
  CSM_U32       GlobalGen;
  CSM_U32       FastSalt;
  CSM_U32       LastCodePageMarkGen;
  CSM_U32       LastChainSmcGen;
  CSM_U32       LastChainGlobalGen;
  CSM_U32       LastChainLocalGen;
  CSM_U32       LastBurstKeyFlags;
  CSM_U32       LastTlbGenHi;
  CSM_U32       LastTlbGlobalGenHi;
  CSM_U32       LastSmcGenHi;
  CSM_U32       PageGen[JIT_PAGE_GEN_SLOTS];
  CSM_JIT_BLOCK Blocks[JIT_BLOCK_SETS][JIT_BLOCK_WAYS];
  CSM_U8        BlockRepl[JIT_BLOCK_SETS];
#if CSM_JIT_AARCH64
  CSM_JIT_CROSS_CHAIN GlobalCrossChains[JIT_MAX_CROSS_CHAINS];
  CSM_U32             GlobalCrossCount;
  CSM_JIT_CROSS_CHAIN LocalCrossChains[JIT_MAX_CROSS_CHAINS];
  CSM_U32             LocalCrossCount;
  CSM_U32       StageBuf[JIT_STAGE_WORDS];
  JIT_EMIT      Emit;
  CSM_U32       BailWord[JIT_MAX_BAILS];
  // Apple Silicon / ARMv8.4+ Rosetta-class hardware acceleration capabilities
  CSM_U32       FeatFlagM;      // 0=none, 1=FlagM, 2=FlagM2 (CFINV/SETF/XAFLAG)
  CSM_U32       FeatLse;        // >=2 => FEAT_LSE atomics (CAS/LDADD/SWP)
  CSM_U32       FeatAfp;        // >=1 => FEAT_AFP (FPCR.AH | FPCR.NEP for x86 SSE/FP)
  CSM_U32       TscCntvctScale; // Non-zero iff CNTVCT_EL0 * Scale matches CsmReadRawTsc epoch
  CSM_BOOL      FpcrModified;
  CSM_U64       SavedFpcr;
  // Bare-Metal EL1 4 KiB Hardware MMU shadow paging + sorted fault->bail ExTable
  CSM_BOOL      HwMmuActive;
  CSM_U64       *ExTable;     // Sorted ascending: ((FaultWordOff << 32) | BailWordOff)
  CSM_U32       ExCount;
  CSM_U32       ExCap;
#endif
};

#if CSM_JIT_AARCH64
_Static_assert(sizeof(CSM_JIT_FAST_ENTRY) == 32u, "FastMap entry must be 32 bytes (1<<5)");
_Static_assert(CSM_OFFSETOF(CSM_JIT_CTX, ActiveKeyGen) == 0u, "ActiveKeyGen must be at offset 0");
_Static_assert(CSM_OFFSETOF(CSM_JIT_CTX, GlobalKeyGen) == 8u, "GlobalKeyGen must be at offset 8");
_Static_assert(CSM_OFFSETOF(CSM_JIT_CTX, CcOp) == 16u, "CcOp must be at offset 16");
_Static_assert(CSM_OFFSETOF(CSM_JIT_CTX, CcRes) == 24u, "CcRes must be at offset 24");
_Static_assert(CSM_OFFSETOF(CSM_JIT_CTX, CcA) == 32u, "CcA must be at offset 32");
_Static_assert(CSM_OFFSETOF(CSM_JIT_CTX, CcB) == 40u, "CcB must be at offset 40");
_Static_assert(CSM_OFFSETOF(CSM_JIT_CTX, LastPatchPtr) == 64u, "LastPatchPtr must be at offset 64");
_Static_assert(CSM_OFFSETOF(CSM_JIT_CTX, LastPatchRip) == 72u, "LastPatchRip must be at offset 72");
_Static_assert(CSM_OFFSETOF(CSM_JIT_CTX, BurstInitBudget) == 80u, "BurstInitBudget must be at offset 80");
_Static_assert(CSM_OFFSETOF(CSM_JIT_CTX, FastMap) == 128u, "FastMap must be at offset 128");
#endif

#if CSM_JIT_AARCH64 && !defined(AURORA_CSM_HOST)
static CSM_JIT_CTX gStaticJitCtx[CSM_MAX_VCPUS];
static CSM_BOOL    gStaticJitInUse[CSM_MAX_VCPUS];
#endif

// ---------------------------------------------------------------------------
// ICache Coherency & SMC Page Tracking Helpers
// ---------------------------------------------------------------------------
#if CSM_JIT_AARCH64
static void JitFlushICache(CSM_MACHINE *M, void *Addr, CSM_SIZE Bytes) {
  if (Bytes == 0) {
    return;
  }
  if (M && M->Host.FlushICache) {
    M->Host.FlushICache(Addr, Bytes);
    return;
  }
#if defined(AURORA_CSM_HOST) && (defined(__clang__) || defined(__GNUC__))
  __builtin___clear_cache((char *)Addr, (char *)Addr + Bytes);
#elif !defined(_MSC_VER)
  CSM_U64 Ctr = 0;
  __asm__ volatile("mrs %0, ctr_el0" : "=r"(Ctr));
  CSM_SIZE DLine = (CSM_SIZE)4u << ((Ctr >> 16) & 0xFu);
  CSM_SIZE ILine = (CSM_SIZE)4u << (Ctr & 0xFu);
  if (DLine < 16u) {
    DLine = 64u;
  }
  if (ILine < 16u) {
    ILine = 64u;
  }
  CSM_U64 Start = (CSM_U64)(CSM_SIZE)Addr;
  CSM_U64 End   = Start + (CSM_U64)Bytes;
  for (CSM_U64 P = Start & ~(CSM_U64)(DLine - 1u); P < End; P += DLine) {
    __asm__ volatile("dc cvau, %0" :: "r"(P) : "memory");
  }
  __asm__ volatile("dsb ish" ::: "memory");
  for (CSM_U64 P = Start & ~(CSM_U64)(ILine - 1u); P < End; P += ILine) {
    __asm__ volatile("ic ivau, %0" :: "r"(P) : "memory");
  }
  __asm__ volatile("dsb ish\nisb" ::: "memory");
#else
  (void)Addr;
#endif
}
#endif

static void JitClearAllCodePages(CSM_MACHINE *M) {
  if (!M || !M->CodePageBmp || M->CodePageCount == 0) {
    return;
  }
  CSM_SIZE Bytes = (CSM_SIZE)((M->CodePageCount + 7ULL) >> 3);
  CsmZeroMem(M->CodePageBmp, Bytes);
}

static inline CSM_BOOL JitPhysToCodeBit(const CSM_MACHINE *M, CSM_U64 PhysPage, CSM_U64 *BitOut) {
  if (!M || !M->CodePageBmp || M->CodePageCount == 0u) {
    return CSM_FALSE;
  }
  if (PhysPage < M->LowRamSize) {
    CSM_U64 Idx = PhysPage >> 12;
    if (Idx < M->CodePageCount) {
      *BitOut = Idx;
      return CSM_TRUE;
    }
    return CSM_FALSE;
  }
  if (PhysPage >= CSM_GPA_HIGH_RAM_BASE &&
      (PhysPage - CSM_GPA_HIGH_RAM_BASE) < M->HighRamSize) {
    CSM_U64 Idx;
    if (M->CodePageCount >= ((CSM_GPA_HIGH_RAM_BASE + M->HighRamSize) >> 12)) {
      Idx = PhysPage >> 12;
    } else {
      Idx = (M->LowRamSize + (PhysPage - CSM_GPA_HIGH_RAM_BASE)) >> 12;
    }
    if (Idx < M->CodePageCount) {
      *BitOut = Idx;
      return CSM_TRUE;
    }
  }
  return CSM_FALSE;
}

#if CSM_JIT_AARCH64
static void JitMarkCodePage(CSM_MACHINE *M, CSM_U64 PhysPage) {
  CSM_U64 PageIdx = 0;
  if (!JitPhysToCodeBit(M, PhysPage, &PageIdx)) {
    return;
  }
  CSM_U8 Mask = (CSM_U8)(1u << (PageIdx & 7u));
  if ((__atomic_fetch_or(&M->CodePageBmp[PageIdx >> 3], Mask, __ATOMIC_RELEASE) & Mask) == 0) {
    CSM_U64 PageBase = PhysPage & ~0xFFFULL;
    // Notify peer vCPUs to drop cached TlbWrite / writable HWMMU entries so SMC traps on any core
    if (M->NumVcpus > 1u) {
      CSM_U32 Seq = __atomic_load_n(&M->CodePageMarkGen, __ATOMIC_RELAXED);
      __atomic_store_n(&M->SmcCodeMarkRing[Seq & 63u], PageBase, __ATOMIC_RELAXED);
      __atomic_fetch_add(&M->CodePageMarkGen, 1u, __ATOMIC_RELEASE);
    }
    // Invalidate current vCPU's TlbWrite & writable HWMMU entries aliasing this physical page
    CSM_CPU_STATE *Cpu = CsmCurCpu(M);
    if (Cpu->HwMmu != NULL) {
      CsmHwMmuOnMarkCodePage(Cpu, PageBase);
    }
    for (CSM_U32 i = 0; i < CSM_TLB_ENTRIES; i++) {
      if (Cpu->TlbWrite[i].Tag != CSM_TLB_INVALID &&
          Cpu->TlbWrite[i].PhysPage == PageBase) {
        Cpu->TlbWrite[i].Tag = CSM_TLB_INVALID;
        Cpu->TlbWrite[i].Flags &= ~CSM_TLB_FLAG_WRITABLE;
      }
    }
  }
}
#endif

// ===========================================================================
// AArch64 Native Code Emitter & x86_64 / x86_32 Translator
// ===========================================================================
#if CSM_JIT_AARCH64

// AArch64 GPR numbers (Full 16-GPR Rosetta-2 register map: ALL 16 x86-64 GPRs permanently pinned!)
enum {
  A64_X0  = 0,  // Scratch 0 (EA / SrcA / ExitKind)
  A64_X1  = 1,  // Scratch 1 (EA scratch / SrcB / NextRip / TLB idx)
  A64_X2  = 2,  // Scratch 2 (Flag scratch A / TLB ptr / FastMap hash / RAS)
  A64_X3  = 3,  // Scratch 3 (ALU Res / Push val / temp)
  A64_X4  = 4,  // Scratch 4 (Flag scratch B / TLB HostAddend / STLXR status)
  A64_X5  = 5,  // Scratch 5 (Host/Shadow Pointer MemCache)
  A64_X6  = 6,  // Pinned x86 R12 (reg 12)
  A64_X7  = 7,  // Pinned x86 R13 (reg 13)
  A64_X8  = 8,  // Pinned x86 R14 (reg 14)
  A64_X9  = 9,  // Pinned x86 R15 (reg 15)
  A64_X10 = 10, // Pinned x86 RBP (reg 5)
  A64_X11 = 11, // Pinned x86 RSI (reg 6)
  A64_X12 = 12, // Pinned x86 RDI (reg 7)
  A64_X13 = 13, // Pinned x86 R8  (reg 8)
  A64_X14 = 14, // Pinned x86 R9  (reg 9)
  A64_X15 = 15, // Burst BudgetRemaining (BurstDone == BurstInitBudget - X15!)
  A64_X16 = 16, // Pinned x86 R10 (reg 10)
  A64_X17 = 17, // Scratch 6 (Indirect dispatch / MaterializeFlags / REP HostSrc)
  // X18 NEVER touched (Apple/Windows platform register)
  A64_X19 = 19, // CSM_CPU_STATE *Cpu
  A64_X20 = 20, // CSM_JIT_CTX *Ctx
  A64_X21 = 21, // &Cpu->TlbRead[0] (SoftTLB) OR 0xFFFF_8000_0000_0000 (HW MMU)
  A64_X22 = 22, // Pinned x86 R11 (reg 11)
  A64_X23 = 23, // Cached Cpu->Rflags
  A64_X24 = 24, // Pinned x86 RAX (reg 0)
  A64_X25 = 25, // Pinned x86 RCX (reg 1)
  A64_X26 = 26, // Pinned x86 RDX (reg 2)
  A64_X27 = 27, // Pinned x86 RBX (reg 3)
  A64_X28 = 28, // Pinned x86 RSP (reg 4)
  A64_X29 = 29, // FP / Hardware RAS SP anchor
  A64_X30 = 30, // LR
  A64_SP  = 31,
  A64_XZR = 31
};

#define JIT_MAX_PINNED_GPRS 16u
#define JIT_NUM_PINNED_XMMS 8u
#define JIT_XMM_VBASE       16u  // XMM0..XMM7 pinned in AArch64 V16..V23!
static const CSM_U8 kPinnedGpr[JIT_MAX_PINNED_GPRS] = {
  A64_X24, A64_X25, A64_X26, A64_X27, A64_X28, // RAX, RCX, RDX, RBX, RSP
  A64_X10, A64_X11, A64_X12, A64_X13, A64_X14, // RBP, RSI, RDI, R8,  R9
  A64_X16, A64_X22, A64_X6,  A64_X7,  A64_X8,  // R10, R11, R12, R13, R14
  A64_X9                                       // R15
};

static inline CSM_U32 JitNumPinnedGprs(const JIT_EMIT *E) {
  (void)E;
  return 16u;
}

static inline CSM_BOOL JitIsPinnedGpr(const JIT_EMIT *E, CSM_U32 X86Reg) {
  (void)E;
  (void)X86Reg;
  return CSM_TRUE;
}

// AArch64 condition codes
enum {
  A64_CC_EQ = 0,  A64_CC_NE = 1,  A64_CC_CS = 2,  A64_CC_HS = 2,
  A64_CC_CC = 3,  A64_CC_LO = 3,  A64_CC_MI = 4,  A64_CC_PL = 5,
  A64_CC_VS = 6,  A64_CC_VC = 7,  A64_CC_HI = 8,  A64_CC_LS = 9,
  A64_CC_GE = 10, A64_CC_LT = 11, A64_CC_GT = 12, A64_CC_LE = 13
};

// AArch64 shift types
enum {
  A64_SH_LSL = 0,
  A64_SH_LSR = 1,
  A64_SH_ASR = 2
};

// ---------------------------------------------------------------------------
// Low-Level AArch64 Instruction Encoders
// ---------------------------------------------------------------------------
static inline void EmitWord(JIT_EMIT *E, CSM_U32 Word) {
  if (E->Pos >= E->Cap) {
    E->Overflow = CSM_TRUE;
    return;
  }
  E->Buf[E->Pos++] = Word;
}

static inline void EmitMovz(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U16 Imm16, CSM_U32 Hw) {
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | 0x52800000u | ((Hw & 3u) << 21) | ((CSM_U32)Imm16 << 5) | (Rd & 31u));
}

static inline void EmitMovk(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U16 Imm16, CSM_U32 Hw) {
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | 0x72800000u | ((Hw & 3u) << 21) | ((CSM_U32)Imm16 << 5) | (Rd & 31u));
}

static inline void EmitMovn(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U16 Imm16, CSM_U32 Hw) {
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | 0x12800000u | ((Hw & 3u) << 21) | ((CSM_U32)Imm16 << 5) | (Rd & 31u));
}

static void EmitMovImm32(JIT_EMIT *E, CSM_U32 Rd, CSM_U32 Val) {
  CSM_U16 Lo = (CSM_U16)(Val & 0xFFFFu);
  CSM_U16 Hi = (CSM_U16)(Val >> 16);
  if (Hi == 0) {
    EmitMovz(E, CSM_FALSE, Rd, Lo, 0);
  } else if (Hi == 0xFFFFu) {
    EmitMovn(E, CSM_FALSE, Rd, (CSM_U16)(~Lo), 0);
  } else if (Lo == 0) {
    EmitMovz(E, CSM_FALSE, Rd, Hi, 1);
  } else {
    EmitMovz(E, CSM_FALSE, Rd, Lo, 0);
    EmitMovk(E, CSM_FALSE, Rd, Hi, 1);
  }
}

static void EmitMovImm64(JIT_EMIT *E, CSM_U32 Rd, CSM_U64 Val) {
  if (Val <= 0xFFFFFFFFULL) {
    // 32-bit MOVZ/MOVK zero-extends to 64 bits
    EmitMovImm32(E, Rd, (CSM_U32)Val);
    return;
  }
  CSM_U64 Inv = ~Val;
  if (Inv <= 0xFFFFULL) {
    EmitMovn(E, CSM_TRUE, Rd, (CSM_U16)Inv, 0);
    return;
  }
  CSM_U16 H[4];
  H[0] = (CSM_U16)(Val & 0xFFFFULL);
  H[1] = (CSM_U16)((Val >> 16) & 0xFFFFULL);
  H[2] = (CSM_U16)((Val >> 32) & 0xFFFFULL);
  H[3] = (CSM_U16)((Val >> 48) & 0xFFFFULL);

  CSM_U32 ZeroCnt = 0, OnesCnt = 0;
  for (CSM_U32 i = 0; i < 4; i++) {
    if (H[i] == 0x0000u) ZeroCnt++;
    if (H[i] == 0xFFFFu) OnesCnt++;
  }
  if (OnesCnt > ZeroCnt) {
    CSM_BOOL First = CSM_TRUE;
    for (CSM_U32 i = 0; i < 4; i++) {
      if (H[i] != 0xFFFFu) {
        if (First) {
          EmitMovn(E, CSM_TRUE, Rd, (CSM_U16)(~H[i]), i);
          First = CSM_FALSE;
        } else {
          EmitMovk(E, CSM_TRUE, Rd, H[i], i);
        }
      }
    }
    if (First) {
      EmitMovn(E, CSM_TRUE, Rd, 0, 0);
    }
  } else {
    CSM_BOOL First = CSM_TRUE;
    for (CSM_U32 i = 0; i < 4; i++) {
      if (H[i] != 0x0000u) {
        if (First) {
          EmitMovz(E, CSM_TRUE, Rd, H[i], i);
          First = CSM_FALSE;
        } else {
          EmitMovk(E, CSM_TRUE, Rd, H[i], i);
        }
      }
    }
    if (First) {
      EmitMovz(E, CSM_TRUE, Rd, 0, 0);
    }
  }
}

static inline void EmitAddImm12(JIT_EMIT *E, CSM_BOOL Is64, CSM_BOOL SetFlags,
                                CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Imm12, CSM_BOOL Shift12) {
  if (SetFlags) E->NzcvKind = NZCV_NONE;
  CSM_U32 Sf = Is64 ? 1u : 0u;
  CSM_U32 S  = SetFlags ? 1u : 0u;
  CSM_U32 Sh = Shift12 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | (S << 29) | 0x11000000u | (Sh << 22) |
              ((Imm12 & 0xFFFu) << 10) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitSubImm12(JIT_EMIT *E, CSM_BOOL Is64, CSM_BOOL SetFlags,
                                CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Imm12, CSM_BOOL Shift12) {
  if (SetFlags) E->NzcvKind = NZCV_NONE;
  CSM_U32 Sf = Is64 ? 1u : 0u;
  CSM_U32 S  = SetFlags ? 1u : 0u;
  CSM_U32 Sh = Shift12 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | (1u << 30) | (S << 29) | 0x11000000u | (Sh << 22) |
              ((Imm12 & 0xFFFu) << 10) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitCmpImm12(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rn, CSM_U32 Imm12) {
  EmitSubImm12(E, Is64, CSM_TRUE, A64_XZR, Rn, Imm12, CSM_FALSE);
}

static inline void EmitAddReg(JIT_EMIT *E, CSM_BOOL Is64, CSM_BOOL SetFlags,
                              CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm, CSM_U32 ShiftType, CSM_U32 ShiftAmt) {
  if (SetFlags) E->NzcvKind = NZCV_NONE;
  CSM_U32 Sf = Is64 ? 1u : 0u;
  CSM_U32 S  = SetFlags ? 1u : 0u;
  EmitWord(E, (Sf << 31) | (S << 29) | 0x0B000000u | ((ShiftType & 3u) << 22) |
              ((Rm & 31u) << 16) | ((ShiftAmt & 0x3Fu) << 10) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitSubReg(JIT_EMIT *E, CSM_BOOL Is64, CSM_BOOL SetFlags,
                              CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm, CSM_U32 ShiftType, CSM_U32 ShiftAmt) {
  if (SetFlags) E->NzcvKind = NZCV_NONE;
  CSM_U32 Sf = Is64 ? 1u : 0u;
  CSM_U32 S  = SetFlags ? 1u : 0u;
  EmitWord(E, (Sf << 31) | (1u << 30) | (S << 29) | 0x0B000000u | ((ShiftType & 3u) << 22) |
              ((Rm & 31u) << 16) | ((ShiftAmt & 0x3Fu) << 10) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitCmpReg(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rn, CSM_U32 Rm) {
  EmitSubReg(E, Is64, CSM_TRUE, A64_XZR, Rn, Rm, A64_SH_LSL, 0);
}

static inline void EmitLogicReg(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Opc, CSM_BOOL InvertRm,
                                CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm, CSM_U32 ShiftType, CSM_U32 ShiftAmt) {
  if (Opc == 3u) E->NzcvKind = NZCV_NONE;
  CSM_U32 Sf = Is64 ? 1u : 0u;
  CSM_U32 N  = InvertRm ? 1u : 0u;
  EmitWord(E, (Sf << 31) | ((Opc & 3u) << 29) | 0x0A000000u | ((ShiftType & 3u) << 22) |
              (N << 21) | ((Rm & 31u) << 16) | ((ShiftAmt & 0x3Fu) << 10) |
              ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitMovReg(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rm) {
  EmitLogicReg(E, Is64, 1u, CSM_FALSE, Rd, A64_XZR, Rm, A64_SH_LSL, 0);
}

static inline void EmitMvnReg(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rm) {
  EmitLogicReg(E, Is64, 1u, CSM_TRUE, Rd, A64_XZR, Rm, A64_SH_LSL, 0);
}

static inline void EmitAndReg(JIT_EMIT *E, CSM_BOOL Is64, CSM_BOOL SetFlags, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm) {
  EmitLogicReg(E, Is64, SetFlags ? 3u : 0u, CSM_FALSE, Rd, Rn, Rm, A64_SH_LSL, 0);
}

static inline void EmitBicReg(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm) {
  EmitLogicReg(E, Is64, 0u, CSM_TRUE, Rd, Rn, Rm, A64_SH_LSL, 0);
}

static inline void EmitOrrReg(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm) {
  EmitLogicReg(E, Is64, 1u, CSM_FALSE, Rd, Rn, Rm, A64_SH_LSL, 0);
}

static inline void EmitEorReg(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm,
                              CSM_U32 ShiftType, CSM_U32 ShiftAmt) {
  EmitLogicReg(E, Is64, 2u, CSM_FALSE, Rd, Rn, Rm, ShiftType, ShiftAmt);
}

// Logical immediate with verified (N, immr, imms) encoding
static inline void EmitLogicImmRaw(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Opc,
                                   CSM_U32 N, CSM_U32 Immr, CSM_U32 Imms, CSM_U32 Rd, CSM_U32 Rn) {
  if (Opc == 3u) {
    E->NzcvKind = NZCV_NONE;
  }
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | ((Opc & 3u) << 29) | 0x12000000u | ((N & 1u) << 22) |
              ((Immr & 0x3Fu) << 16) | ((Imms & 0x3Fu) << 10) | ((Rn & 31u) << 5) | (Rd & 31u));
}

// Bitfield instructions: SBFM (opc=0), BFM (opc=1), UBFM (opc=2)
static inline void EmitBitfield(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Opc,
                                CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Immr, CSM_U32 Imms) {
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | ((Opc & 3u) << 29) | 0x13000000u | (Sf << 22) |
              ((Immr & 0x3Fu) << 16) | ((Imms & 0x3Fu) << 10) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitUbfx(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Lsb, CSM_U32 Width) {
  EmitBitfield(E, Is64, 2u, Rd, Rn, Lsb, Lsb + Width - 1u);
}

static inline void EmitBfi(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Lsb, CSM_U32 Width) {
  CSM_U32 W = Is64 ? 64u : 32u;
  EmitBitfield(E, Is64, 1u, Rd, Rn, (W - Lsb) & (W - 1u), Width - 1u);
}

static inline void EmitLslImm(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Shift) {
  if (Shift == 0) {
    EmitMovReg(E, Is64, Rd, Rn);
    return;
  }
  CSM_U32 W = Is64 ? 64u : 32u;
  EmitBitfield(E, Is64, 2u, Rd, Rn, (W - Shift) & (W - 1u), W - 1u - Shift);
}

static inline void EmitLsrImm(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Shift) {
  CSM_U32 W = Is64 ? 64u : 32u;
  EmitBitfield(E, Is64, 2u, Rd, Rn, Shift, W - 1u);
}

static inline void EmitAsrImm(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Shift) {
  CSM_U32 W = Is64 ? 64u : 32u;
  EmitBitfield(E, Is64, 0u, Rd, Rn, Shift, W - 1u);
}

static inline void EmitSxt(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 SrcBits) {
  EmitBitfield(E, Is64, 0u, Rd, Rn, 0u, SrcBits - 1u);
}

// Unsigned scaled offset loads & stores
static CSM_U32 GetOrCreateCurBail(JIT_EMIT *E);

static inline void RecordHwExSite(JIT_EMIT *E, CSM_U32 FaultWordIdx) {
  if (!E->HwMmuActive) {
    return;
  }
  CSM_U32 BIdx = GetOrCreateCurBail(E);
  if (E->HwExCount >= JIT_MAX_HW_EX) {
    E->Overflow = CSM_TRUE;
    return;
  }
  E->HwEx[E->HwExCount].FaultWordIdx = FaultWordIdx;
  E->HwEx[E->HwExCount].BailIdx      = BIdx;
  E->HwExCount++;
}

static inline void EmitMemUImm(JIT_EMIT *E, CSM_U32 SizeCode, CSM_U32 Opc,
                               CSM_U32 Rt, CSM_U32 Rn, CSM_U32 ByteOff) {
  if (E->HwMmuActive && (Rn == A64_X5 || Rn == A64_X17)) {
    RecordHwExSite(E, E->Pos);
  }
  CSM_U32 Imm12 = ByteOff >> SizeCode;
  EmitWord(E, ((SizeCode & 3u) << 30) | 0x39000000u | ((Opc & 3u) << 22) |
              ((Imm12 & 0xFFFu) << 10) | ((Rn & 31u) << 5) | (Rt & 31u));
}

static inline void EmitLdrB(JIT_EMIT *E, CSM_U32 Rt, CSM_U32 Rn, CSM_U32 Off) { EmitMemUImm(E, 0, 1, Rt, Rn, Off); }
static inline void EmitStrB(JIT_EMIT *E, CSM_U32 Rt, CSM_U32 Rn, CSM_U32 Off) { EmitMemUImm(E, 0, 0, Rt, Rn, Off); }
static inline void EmitLdrH(JIT_EMIT *E, CSM_U32 Rt, CSM_U32 Rn, CSM_U32 Off) { EmitMemUImm(E, 1, 1, Rt, Rn, Off); }
static inline void EmitStrH(JIT_EMIT *E, CSM_U32 Rt, CSM_U32 Rn, CSM_U32 Off) { EmitMemUImm(E, 1, 0, Rt, Rn, Off); }
static inline void EmitLdrW(JIT_EMIT *E, CSM_U32 Rt, CSM_U32 Rn, CSM_U32 Off) { EmitMemUImm(E, 2, 1, Rt, Rn, Off); }
static inline void EmitStrW(JIT_EMIT *E, CSM_U32 Rt, CSM_U32 Rn, CSM_U32 Off) { EmitMemUImm(E, 2, 0, Rt, Rn, Off); }
static inline void EmitLdrX(JIT_EMIT *E, CSM_U32 Rt, CSM_U32 Rn, CSM_U32 Off) { EmitMemUImm(E, 3, 1, Rt, Rn, Off); }
static inline void EmitStrX(JIT_EMIT *E, CSM_U32 Rt, CSM_U32 Rn, CSM_U32 Off) { EmitMemUImm(E, 3, 0, Rt, Rn, Off); }

static inline void EmitStpPre64(JIT_EMIT *E, CSM_U32 Rt1, CSM_U32 Rt2, CSM_U32 Rn, CSM_S32 Off) {
  CSM_U32 Imm7 = (CSM_U32)(Off / 8) & 0x7Fu;
  EmitWord(E, 0xA9800000u | (Imm7 << 15) | ((Rt2 & 31u) << 10) | ((Rn & 31u) << 5) | (Rt1 & 31u));
}

static inline void EmitStpOff64(JIT_EMIT *E, CSM_U32 Rt1, CSM_U32 Rt2, CSM_U32 Rn, CSM_S32 Off) {
  CSM_U32 Imm7 = (CSM_U32)(Off / 8) & 0x7Fu;
  EmitWord(E, 0xA9000000u | (Imm7 << 15) | ((Rt2 & 31u) << 10) | ((Rn & 31u) << 5) | (Rt1 & 31u));
}

static inline void EmitLdpOff64(JIT_EMIT *E, CSM_U32 Rt1, CSM_U32 Rt2, CSM_U32 Rn, CSM_S32 Off) {
  CSM_U32 Imm7 = (CSM_U32)(Off / 8) & 0x7Fu;
  EmitWord(E, 0xA9400000u | (Imm7 << 15) | ((Rt2 & 31u) << 10) | ((Rn & 31u) << 5) | (Rt1 & 31u));
}

static inline void EmitLdpPost64(JIT_EMIT *E, CSM_U32 Rt1, CSM_U32 Rt2, CSM_U32 Rn, CSM_S32 Off) {
  CSM_U32 Imm7 = (CSM_U32)(Off / 8) & 0x7Fu;
  EmitWord(E, 0xA8C00000u | (Imm7 << 15) | ((Rt2 & 31u) << 10) | ((Rn & 31u) << 5) | (Rt1 & 31u));
}

static inline void EmitMul(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm) {
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | 0x1B007C00u | ((Rm & 31u) << 16) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitSmull(JIT_EMIT *E, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm) {
  EmitWord(E, 0x9B207C00u | ((Rm & 31u) << 16) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitSmulh(JIT_EMIT *E, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm) {
  EmitWord(E, 0x9B407C00u | ((Rm & 31u) << 16) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitUmull(JIT_EMIT *E, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm) {
  EmitWord(E, 0x9BA07C00u | ((Rm & 31u) << 16) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitUmulh(JIT_EMIT *E, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm) {
  EmitWord(E, 0x9BC07C00u | ((Rm & 31u) << 16) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitUdiv(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm) {
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | 0x1AC00800u | ((Rm & 31u) << 16) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitSdiv(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm) {
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | 0x1AC00C00u | ((Rm & 31u) << 16) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitMsub(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm, CSM_U32 Ra) {
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | 0x1B008000u | ((Rm & 31u) << 16) | ((Ra & 31u) << 10) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitAdcs(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm) {
  E->NzcvKind = NZCV_NONE;
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | 0x3A000000u | ((Rm & 31u) << 16) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitSbcs(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm) {
  E->NzcvKind = NZCV_NONE;
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | 0x7A000000u | ((Rm & 31u) << 16) | ((Rn & 31u) << 5) | (Rd & 31u));
}

// Variable shifts/rotates: op2 = 0:LSLV, 1:LSRV, 2:ASRV, 3:RORV
static inline void EmitShiftVar(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Op2, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm) {
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | 0x1AC02000u | ((Rm & 31u) << 16) | ((Op2 & 3u) << 10) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitRorImm(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Shift) {
  CSM_U32 Sf = Is64 ? 1u : 0u;
  CSM_U32 Mask = Is64 ? 63u : 31u;
  EmitWord(E, (Sf << 31) | 0x13800000u | (Sf << 22) | ((Rn & 31u) << 16) |
              (((Shift & Mask) & 0x3Fu) << 10) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitRbit(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn) {
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | 0x5AC00000u | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitClz(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn) {
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | 0x5AC01000u | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitRev(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn) {
  EmitWord(E, (Is64 ? 0xDAC00C00u : 0x5AC00800u) | ((Rn & 31u) << 5) | (Rd & 31u));
}

// Exclusive load-acquire / store-release for SMP-safe atomic LOCK instructions!
static inline void EmitLdaxr(JIT_EMIT *E, CSM_U32 SizeCode, CSM_U32 Rt, CSM_U32 Rn) {
  if (E->HwMmuActive && Rn == A64_X5) RecordHwExSite(E, E->Pos);
  EmitWord(E, ((SizeCode & 3u) << 30) | 0x085FFC00u | ((Rn & 31u) << 5) | (Rt & 31u));
}

static inline void EmitStlxr(JIT_EMIT *E, CSM_U32 SizeCode, CSM_U32 Ws, CSM_U32 Rt, CSM_U32 Rn) {
  E->MemCache.HasStoreVal = CSM_FALSE;
  if (E->HwMmuActive && Rn == A64_X5) RecordHwExSite(E, E->Pos);
  EmitWord(E, ((SizeCode & 3u) << 30) | 0x0800FC00u | ((Ws & 31u) << 16) | ((Rn & 31u) << 5) | (Rt & 31u));
}

static inline void EmitLdaxp64(JIT_EMIT *E, CSM_U32 Rt, CSM_U32 Rt2, CSM_U32 Rn) {
  if (E->HwMmuActive && Rn == A64_X5) RecordHwExSite(E, E->Pos);
  EmitWord(E, 0xC87F8000u | ((Rt2 & 31u) << 10) | ((Rn & 31u) << 5) | (Rt & 31u));
}

static inline void EmitStlxp64(JIT_EMIT *E, CSM_U32 Ws, CSM_U32 Rt, CSM_U32 Rt2, CSM_U32 Rn) {
  E->MemCache.HasStoreVal = CSM_FALSE;
  if (E->HwMmuActive && Rn == A64_X5) RecordHwExSite(E, E->Pos);
  EmitWord(E, 0xC8208000u | ((Ws & 31u) << 16) | ((Rt2 & 31u) << 10) | ((Rn & 31u) << 5) | (Rt & 31u));
}

static inline void EmitClrex(JIT_EMIT *E) {
  EmitWord(E, 0xD5033F5Fu);
}

static inline void EmitFcmpReg(JIT_EMIT *E, CSM_BOOL IsD, CSM_U32 Vn, CSM_U32 Vm) {
  E->NzcvKind = NZCV_NONE;
  EmitWord(E, 0x1E202000u | (IsD ? (1u << 22) : 0u) | ((Vm & 31u) << 16) | ((Vn & 31u) << 5));
}

static inline void EmitScvtfGpr(JIT_EMIT *E, CSM_BOOL Is64Int, CSM_BOOL IsD, CSM_U32 Vd, CSM_U32 Rn) {
  EmitWord(E, (Is64Int ? 0x9E220000u : 0x1E220000u) | (IsD ? (1u << 22) : 0u) | ((Rn & 31u) << 5) | (Vd & 31u));
}

static inline void EmitFcvtToInt(JIT_EMIT *E, CSM_BOOL Is64Int, CSM_BOOL IsD, CSM_BOOL Trunc, CSM_U32 Rd, CSM_U32 Vn) {
  // Trunc: FCVTZS (0x1E380000), else Round-to-Nearest-Even: FCVTNS (0x1E200000)
  CSM_U32 Base = Trunc ? 0x1E380000u : 0x1E200000u;
  EmitWord(E, (Is64Int ? (1u << 31) : 0u) | Base | (IsD ? (1u << 22) : 0u) | ((Vn & 31u) << 5) | (Rd & 31u));
}

// 128-bit / 64-bit / 32-bit NEON & FP load/store/ALU (uses Apple Silicon FPCR.AH|NEP!)
static inline void EmitLdrQ(JIT_EMIT *E, CSM_U32 Vt, CSM_U32 Rn, CSM_U32 ByteOff) {
  if (E->HwMmuActive && Rn == A64_X5) RecordHwExSite(E, E->Pos);
  EmitWord(E, 0x3DC00000u | (((ByteOff >> 4) & 0xFFFu) << 10) | ((Rn & 31u) << 5) | (Vt & 31u));
}
static inline void EmitStrQ(JIT_EMIT *E, CSM_U32 Vt, CSM_U32 Rn, CSM_U32 ByteOff) {
  if (Rn == A64_X5) E->MemCache.HasStoreVal = CSM_FALSE;
  if (E->HwMmuActive && Rn == A64_X5) RecordHwExSite(E, E->Pos);
  EmitWord(E, 0x3D800000u | (((ByteOff >> 4) & 0xFFFu) << 10) | ((Rn & 31u) << 5) | (Vt & 31u));
}
static inline void EmitLdrD(JIT_EMIT *E, CSM_U32 Vt, CSM_U32 Rn, CSM_U32 ByteOff) {
  if (E->HwMmuActive && Rn == A64_X5) RecordHwExSite(E, E->Pos);
  EmitWord(E, 0xFD400000u | (((ByteOff >> 3) & 0xFFFu) << 10) | ((Rn & 31u) << 5) | (Vt & 31u));
}
static inline void EmitStrD(JIT_EMIT *E, CSM_U32 Vt, CSM_U32 Rn, CSM_U32 ByteOff) {
  if (Rn == A64_X5) E->MemCache.HasStoreVal = CSM_FALSE;
  if (E->HwMmuActive && Rn == A64_X5) RecordHwExSite(E, E->Pos);
  EmitWord(E, 0xFD000000u | (((ByteOff >> 3) & 0xFFFu) << 10) | ((Rn & 31u) << 5) | (Vt & 31u));
}
static inline void EmitLdrS(JIT_EMIT *E, CSM_U32 Vt, CSM_U32 Rn, CSM_U32 ByteOff) {
  if (E->HwMmuActive && Rn == A64_X5) RecordHwExSite(E, E->Pos);
  EmitWord(E, 0xBD400000u | (((ByteOff >> 2) & 0xFFFu) << 10) | ((Rn & 31u) << 5) | (Vt & 31u));
}
static inline void EmitStrS(JIT_EMIT *E, CSM_U32 Vt, CSM_U32 Rn, CSM_U32 ByteOff) {
  if (Rn == A64_X5) E->MemCache.HasStoreVal = CSM_FALSE;
  if (E->HwMmuActive && Rn == A64_X5) RecordHwExSite(E, E->Pos);
  EmitWord(E, 0xBD000000u | (((ByteOff >> 2) & 0xFFFu) << 10) | ((Rn & 31u) << 5) | (Vt & 31u));
}
static inline void EmitLdpQOff(JIT_EMIT *E, CSM_U32 Vt1, CSM_U32 Vt2, CSM_U32 Rn, CSM_S32 ByteOff) {
  CSM_U32 Imm7 = ((CSM_U32)(ByteOff >> 4)) & 0x7Fu;
  EmitWord(E, 0xAD400000u | (Imm7 << 15) | ((Vt2 & 31u) << 10) | ((Rn & 31u) << 5) | (Vt1 & 31u));
}
static inline void EmitStpQOff(JIT_EMIT *E, CSM_U32 Vt1, CSM_U32 Vt2, CSM_U32 Rn, CSM_S32 ByteOff) {
  CSM_U32 Imm7 = ((CSM_U32)(ByteOff >> 4)) & 0x7Fu;
  EmitWord(E, 0xAD000000u | (Imm7 << 15) | ((Vt2 & 31u) << 10) | ((Rn & 31u) << 5) | (Vt1 & 31u));
}
static inline void EmitLdpQPost(JIT_EMIT *E, CSM_U32 Vt1, CSM_U32 Vt2, CSM_U32 Rn, CSM_S32 ByteOff) {
  if (E->HwMmuActive && (Rn == A64_X5 || Rn == A64_X17)) RecordHwExSite(E, E->Pos);
  CSM_U32 Imm7 = ((CSM_U32)(ByteOff >> 4)) & 0x7Fu;
  EmitWord(E, 0xACC00000u | (Imm7 << 15) | ((Vt2 & 31u) << 10) | ((Rn & 31u) << 5) | (Vt1 & 31u));
}
static inline void EmitStpQPost(JIT_EMIT *E, CSM_U32 Vt1, CSM_U32 Vt2, CSM_U32 Rn, CSM_S32 ByteOff) {
  if (E->HwMmuActive && (Rn == A64_X5 || Rn == A64_X17)) RecordHwExSite(E, E->Pos);
  CSM_U32 Imm7 = ((CSM_U32)(ByteOff >> 4)) & 0x7Fu;
  EmitWord(E, 0xAC800000u | (Imm7 << 15) | ((Vt2 & 31u) << 10) | ((Rn & 31u) << 5) | (Vt1 & 31u));
}
static inline void EmitDupGpr(JIT_EMIT *E, CSM_U32 ElemSize, CSM_U32 Vd, CSM_U32 Rn) {
  CSM_U32 Imm5 = (ElemSize == 8u) ? 8u : (ElemSize == 4u) ? 4u : (ElemSize == 2u) ? 2u : 1u;
  EmitWord(E, 0x4E000C00u | (Imm5 << 16) | ((Rn & 31u) << 5) | (Vd & 31u));
}
static inline void EmitMovVec16B(JIT_EMIT *E, CSM_U32 Vd, CSM_U32 Vn) {
  if (Vd != Vn) {
    EmitWord(E, 0x4EA01C00u | ((Vn & 31u) << 16) | ((Vn & 31u) << 5) | (Vd & 31u));
  }
}
static inline void EmitInsVecLane0(JIT_EMIT *E, CSM_BOOL IsD, CSM_U32 Vd, CSM_U32 Vn) {
  if (Vd != Vn) {
    EmitWord(E, (IsD ? 0x6E080400u : 0x6E040400u) | ((Vn & 31u) << 5) | (Vd & 31u));
  }
}
static inline void EmitFmovGprFromFp(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Vn) {
  EmitWord(E, (Is64 ? 0x9E660000u : 0x1E260000u) | ((Vn & 31u) << 5) | (Rd & 31u));
}
static inline void EmitFmovFpFromGpr(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Vd, CSM_U32 Rn) {
  EmitWord(E, (Is64 ? 0x9E670000u : 0x1E270000u) | ((Rn & 31u) << 5) | (Vd & 31u));
}
static inline void EmitLoadXmmQ(JIT_EMIT *E, CSM_U32 DstV, CSM_U32 XmmIdx) {
  if (XmmIdx < JIT_NUM_PINNED_XMMS) {
    EmitMovVec16B(E, DstV, JIT_XMM_VBASE + XmmIdx);
  } else {
    EmitLdrQ(E, DstV, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Xmm) + XmmIdx * 16u);
  }
}
static inline void EmitStoreXmmQ(JIT_EMIT *E, CSM_U32 SrcV, CSM_U32 XmmIdx) {
  if (XmmIdx < JIT_NUM_PINNED_XMMS) {
    EmitMovVec16B(E, JIT_XMM_VBASE + XmmIdx, SrcV);
  } else {
    EmitStrQ(E, SrcV, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Xmm) + XmmIdx * 16u);
  }
}
static inline void EmitLoadXmmScalar(JIT_EMIT *E, CSM_BOOL IsDouble, CSM_U32 DstV, CSM_U32 XmmIdx) {
  if (XmmIdx < JIT_NUM_PINNED_XMMS) {
    EmitMovVec16B(E, DstV, JIT_XMM_VBASE + XmmIdx);
  } else if (IsDouble) {
    EmitLdrD(E, DstV, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Xmm) + XmmIdx * 16u);
  } else {
    EmitLdrS(E, DstV, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Xmm) + XmmIdx * 16u);
  }
}
static inline void EmitStoreXmmScalar(JIT_EMIT *E, CSM_BOOL IsDouble, CSM_U32 SrcV, CSM_U32 XmmIdx) {
  if (XmmIdx < JIT_NUM_PINNED_XMMS) {
    EmitInsVecLane0(E, IsDouble, JIT_XMM_VBASE + XmmIdx, SrcV);
  } else if (IsDouble) {
    EmitStrD(E, SrcV, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Xmm) + XmmIdx * 16u);
  } else {
    EmitStrS(E, SrcV, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Xmm) + XmmIdx * 16u);
  }
}
static inline void EmitAdrRel(JIT_EMIT *E, CSM_U32 Rd, CSM_S32 DeltaWords) {
  EmitWord(E, 0x10000000u | (((CSM_U32)DeltaWords & 0x7FFFFu) << 5) | (Rd & 31u));
}
static inline void PatchAdrTo(JIT_EMIT *E, CSM_U32 WordIdx, CSM_U32 TargetWord) {
  if (E->Overflow || WordIdx >= E->Pos) return;
  CSM_S32 Delta = (CSM_S32)TargetWord - (CSM_S32)WordIdx;
  if (Delta < -262144 || Delta > 262143) { E->Overflow = CSM_TRUE; return; }
  E->Buf[WordIdx] = (E->Buf[WordIdx] & 0x9F00001Fu) | (((CSM_U32)Delta & 0x7FFFFu) << 5);
}
static inline void EmitVecBitOp(JIT_EMIT *E, CSM_U32 BaseWord, CSM_U32 Vd, CSM_U32 Vn, CSM_U32 Vm) {
  EmitWord(E, BaseWord | ((Vm & 31u) << 16) | ((Vn & 31u) << 5) | (Vd & 31u));
}
static inline void EmitFpScalarOp(JIT_EMIT *E, CSM_BOOL IsD, CSM_U32 BaseWord, CSM_U32 Vd, CSM_U32 Vn, CSM_U32 Vm) {
  EmitWord(E, BaseWord | (IsD ? (1u << 22) : 0u) | ((Vm & 31u) << 16) | ((Vn & 31u) << 5) | (Vd & 31u));
}

static inline void EmitCset(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Cond) {
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | 0x1A9F07E0u | (((Cond ^ 1u) & 0xFu) << 12) | (Rd & 31u));
}

static inline void EmitCsel(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm, CSM_U32 Cond) {
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | 0x1A800000u | ((Rm & 31u) << 16) | ((Cond & 0xFu) << 12) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitCsinc(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rd, CSM_U32 Rn, CSM_U32 Rm, CSM_U32 Cond) {
  CSM_U32 Sf = Is64 ? 1u : 0u;
  EmitWord(E, (Sf << 31) | 0x1A800400u | ((Rm & 31u) << 16) | ((Cond & 0xFu) << 12) | ((Rn & 31u) << 5) | (Rd & 31u));
}

static inline void EmitMrsNzcv(JIT_EMIT *E, CSM_U32 Rt) {
  EmitWord(E, 0xD53B4200u | (Rt & 31u));
}

static inline void EmitMrsCntvct(JIT_EMIT *E, CSM_U32 Rt) {
  EmitWord(E, 0xD53BE040u | (Rt & 31u));
}

static inline void EmitDmbIsh(JIT_EMIT *E) {
  EmitWord(E, 0xD5033BBFu); // DMB ISH
}
static inline void EmitDmbIshLd(JIT_EMIT *E) {
  EmitWord(E, 0xD50339BFu); // DMB ISHLD (orders prior loads before all subsequent loads & stores)
}
static inline void EmitDmbIshSt(JIT_EMIT *E) {
  EmitWord(E, 0xD5033ABFu); // DMB ISHST (orders prior stores before subsequent stores)
}

static inline void EmitRet(JIT_EMIT *E) {
  EmitWord(E, 0xD65F03C0u);
}

static inline void EmitBr(JIT_EMIT *E, CSM_U32 Rn) {
  EmitWord(E, 0xD61F0000u | ((Rn & 31u) << 5));
}

static inline void EmitBRel(JIT_EMIT *E, CSM_S32 DeltaWords) {
  EmitWord(E, 0x14000000u | ((CSM_U32)DeltaWords & 0x03FFFFFFu));
}

static inline void EmitBlRel(JIT_EMIT *E, CSM_S32 DeltaWords) {
  EmitWord(E, 0x94000000u | ((CSM_U32)DeltaWords & 0x03FFFFFFu));
}

static inline void EmitBCondRel(JIT_EMIT *E, CSM_U32 Cond, CSM_S32 DeltaWords) {
  EmitWord(E, 0x54000000u | (((CSM_U32)DeltaWords & 0x7FFFFu) << 5) | (Cond & 0xFu));
}

static inline void EmitCbzRel(JIT_EMIT *E, CSM_BOOL Is64, CSM_BOOL NonZero, CSM_U32 Rt, CSM_S32 DeltaWords) {
  CSM_U32 Sf = Is64 ? 1u : 0u;
  CSM_U32 Op = NonZero ? 1u : 0u;
  EmitWord(E, (Sf << 31) | 0x34000000u | (Op << 24) | (((CSM_U32)DeltaWords & 0x7FFFFu) << 5) | (Rt & 31u));
}

static inline void EmitTbzRel(JIT_EMIT *E, CSM_BOOL NonZero, CSM_U32 Rt, CSM_U32 Bit, CSM_S32 DeltaWords) {
  CSM_U32 B5  = (Bit >> 5) & 1u;
  CSM_U32 B40 = Bit & 0x1Fu;
  CSM_U32 Op  = NonZero ? 1u : 0u;
  EmitWord(E, (B5 << 31) | 0x36000000u | (Op << 24) | (B40 << 19) |
              (((CSM_U32)DeltaWords & 0x3FFFu) << 5) | (Rt & 31u));
}

// Patch a forward branch emitted at WordIdx to jump to TargetWord
static void PatchBranchTo(JIT_EMIT *E, CSM_U32 WordIdx, JIT_FIXUP_KIND Kind, CSM_U32 TargetWord) {
  if (E->Overflow || WordIdx >= E->Pos) {
    return;
  }
  CSM_S32 Delta = (CSM_S32)TargetWord - (CSM_S32)WordIdx;
  switch (Kind) {
    case FIX_B:
      E->Buf[WordIdx] = (E->Buf[WordIdx] & 0xFC000000u) | ((CSM_U32)Delta & 0x03FFFFFFu);
      break;
    case FIX_BCOND:
    case FIX_CBZ:
      if (Delta < -262144 || Delta > 262143) {
        E->Overflow = CSM_TRUE;
        return;
      }
      E->Buf[WordIdx] = (E->Buf[WordIdx] & 0xFF00001Fu) | (((CSM_U32)Delta & 0x7FFFFu) << 5);
      break;
    case FIX_TBZ:
      if (Delta < -8192 || Delta > 8191) {
        E->Overflow = CSM_TRUE;
        return;
      }
      E->Buf[WordIdx] = (E->Buf[WordIdx] & 0xFFF8001Fu) | (((CSM_U32)Delta & 0x3FFFu) << 5);
      break;
  }
}

static void EmitAddConst64(JIT_EMIT *E, CSM_U32 Rd, CSM_U32 Rn, CSM_U64 Imm, CSM_U32 Scratch) {
  if (Imm == 0) {
    if (Rd != Rn) {
      EmitMovReg(E, CSM_TRUE, Rd, Rn);
    }
    return;
  }
  if (Imm <= 0xFFFULL) {
    EmitAddImm12(E, CSM_TRUE, CSM_FALSE, Rd, Rn, (CSM_U32)Imm, CSM_FALSE);
    return;
  }
  if ((Imm & 0xFFFULL) == 0 && (Imm >> 12) <= 0xFFFULL) {
    EmitAddImm12(E, CSM_TRUE, CSM_FALSE, Rd, Rn, (CSM_U32)(Imm >> 12), CSM_TRUE);
    return;
  }
  if (Imm <= 0xFFFFFFULL) {
    EmitAddImm12(E, CSM_TRUE, CSM_FALSE, Rd, Rn, (CSM_U32)(Imm >> 12), CSM_TRUE);
    EmitAddImm12(E, CSM_TRUE, CSM_FALSE, Rd, Rd, (CSM_U32)(Imm & 0xFFFULL), CSM_FALSE);
    return;
  }
  EmitMovImm64(E, Scratch, Imm);
  EmitAddReg(E, CSM_TRUE, CSM_FALSE, Rd, Rn, Scratch, A64_SH_LSL, 0);
}

// ---------------------------------------------------------------------------
// Bail-out & Exit Registration
// ---------------------------------------------------------------------------
static CSM_U32 GetOrCreateCurBail(JIT_EMIT *E) {
  if (E->CurBailIdx != 0xFFFFFFFFu) {
    return E->CurBailIdx;
  }
  if (E->BailCount >= JIT_MAX_BAILS) {
    E->Overflow = CSM_TRUE;
    return 0;
  }
  CSM_U32 Idx = E->BailCount++;
  E->Bails[Idx].Rip       = E->CurInsnRip;
  E->Bails[Idx].InsnsDone = E->CurInsnsDone;
  E->Bails[Idx].VirtCc    = E->VirtCc;
  E->CurBailIdx           = Idx;
  return Idx;
}

static void RecordFixup(JIT_EMIT *E, CSM_U32 WordIdx, CSM_U32 BailIdx, JIT_FIXUP_KIND Kind) {
  if (E->FixupCount >= JIT_MAX_FIXUPS) {
    E->Overflow = CSM_TRUE;
    return;
  }
  E->Fixups[E->FixupCount].WordIdx = WordIdx;
  E->Fixups[E->FixupCount].BailIdx = BailIdx;
  E->Fixups[E->FixupCount].Kind    = Kind;
  E->FixupCount++;
}

static void EmitBailIfCond(JIT_EMIT *E, CSM_U32 Cond) {
  CSM_U32 BIdx = GetOrCreateCurBail(E);
  CSM_U32 WIdx = E->Pos;
  EmitBCondRel(E, Cond, 0);
  RecordFixup(E, WIdx, BIdx, FIX_BCOND);
}

static void EmitBailIfZero(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rt) {
  CSM_U32 BIdx = GetOrCreateCurBail(E);
  CSM_U32 WIdx = E->Pos;
  EmitCbzRel(E, Is64, CSM_FALSE, Rt, 0);
  RecordFixup(E, WIdx, BIdx, FIX_CBZ);
}

static void EmitBailIfNonZero(JIT_EMIT *E, CSM_BOOL Is64, CSM_U32 Rt) {
  CSM_U32 BIdx = GetOrCreateCurBail(E);
  CSM_U32 WIdx = E->Pos;
  EmitCbzRel(E, Is64, CSM_TRUE, Rt, 0);
  RecordFixup(E, WIdx, BIdx, FIX_CBZ);
}

static void EmitBailIfBitSet(JIT_EMIT *E, CSM_U32 Rt, CSM_U32 Bit) {
  CSM_U32 BIdx = GetOrCreateCurBail(E);
  CSM_U32 WIdx = E->Pos;
  EmitTbzRel(E, CSM_TRUE, Rt, Bit, 0);
  RecordFixup(E, WIdx, BIdx, FIX_TBZ);
}

static void EmitBailIfBitZero(JIT_EMIT *E, CSM_U32 Rt, CSM_U32 Bit) {
  CSM_U32 BIdx = GetOrCreateCurBail(E);
  CSM_U32 WIdx = E->Pos;
  EmitTbzRel(E, CSM_FALSE, Rt, Bit, 0);
  RecordFixup(E, WIdx, BIdx, FIX_TBZ);
}

// Check AddrReg alignment for AlignBytes (4, 8, or 16); bails cleanly if misaligned. Clobbers X4.
static void EmitBailIfUnaligned(JIT_EMIT *E, CSM_U32 AddrReg, CSM_U32 AlignBytes) {
  CSM_U32 Bits = (AlignBytes == 16u) ? 4u : (AlignBytes == 8u) ? 3u : (AlignBytes == 4u) ? 2u : 1u;
  EmitUbfx(E, CSM_FALSE, A64_X4, AddrReg, 0u, Bits);
  EmitBailIfNonZero(E, CSM_FALSE, A64_X4);
}

static inline CSM_U32 JitFastHash(CSM_U64 Rip) {
  return (CSM_U32)((Rip ^ (Rip >> 16)) & JIT_FASTMAP_MASK);
}

static inline CSM_U32 JitBlockSlot(CSM_U64 PhysRip, CSM_U64 LinearRip, CSM_U32 KeyFlags) {
  return (CSM_U32)((PhysRip ^ (PhysRip >> 14) ^
                    ((CSM_U64)KeyFlags << 20) ^
                    (LinearRip >> 12)) & JIT_BLOCK_MASK);
}

static CSM_JIT_BLOCK *JitLookupBlock(CSM_JIT_CTX *Ctx, CSM_U64 PhysRip, CSM_U64 LinearRip, CSM_U32 KeyFlags) {
  CSM_U32 Set = JitBlockSlot(PhysRip, LinearRip, KeyFlags);
  for (CSM_U32 W = 0u; W < JIT_BLOCK_WAYS; W++) {
    CSM_JIT_BLOCK *Blk = &Ctx->Blocks[Set][W];
    if (Blk->Valid != 0u &&
        Blk->GlobalGen == Ctx->GlobalGen &&
        Blk->PageGen == __atomic_load_n(&Ctx->PageGen[(Blk->PhysPage >> 12) & JIT_PAGE_GEN_MASK], __ATOMIC_ACQUIRE) &&
        Blk->PhysRip == PhysRip &&
        Blk->LinearRip == LinearRip &&
        Blk->KeyFlags == KeyFlags) {
      return Blk;
    }
  }
  return NULL;
}

static void RecordExtBranch(JIT_EMIT *E, void *TargetAddr) {
  if (E->ExtFixupCount >= JIT_MAX_EXT_FIXUPS) {
    E->Overflow = CSM_TRUE;
    return;
  }
  CSM_U32 WIdx = E->Pos;
  EmitBRel(E, 0);
  E->ExtFixups[E->ExtFixupCount].WordIdx    = WIdx;
  E->ExtFixups[E->ExtFixupCount].TargetAddr = TargetAddr;
  E->ExtFixups[E->ExtFixupCount].IsCall     = CSM_FALSE;
  E->ExtFixupCount++;
}

static void RecordExtCall(JIT_EMIT *E, void *TargetAddr) {
  if (E->ExtFixupCount >= JIT_MAX_EXT_FIXUPS) {
    E->Overflow = CSM_TRUE;
    return;
  }
  CSM_U32 WIdx = E->Pos;
  EmitBlRel(E, 0);
  E->ExtFixups[E->ExtFixupCount].WordIdx    = WIdx;
  E->ExtFixups[E->ExtFixupCount].TargetAddr = TargetAddr;
  E->ExtFixups[E->ExtFixupCount].IsCall     = CSM_TRUE;
  E->ExtFixupCount++;
}

static void JitEmitMaterializeVirtCcToCtx(JIT_EMIT *E, const JIT_VIRT_CC *V);
static void JitFlushVirtCc(JIT_EMIT *E);
static void JitBeforeWriteA64Reg(JIT_EMIT *E, CSM_U32 A64Reg);
static void JitBeforeWriteX86Gpr(JIT_EMIT *E, CSM_U32 X86Reg, CSM_U32 Size, CSM_BOOL HasRex);
static CSM_BOOL JitTargetKillsFlags(const JIT_EMIT *E, CSM_U64 TargetRip);

// Emit direct exit (JMP rel / Jcc / CALL rel / fallthrough) with same-page + cross-page direct chaining!
static void EmitDirectExitEx(JIT_EMIT *E, CSM_U64 TargetRip, CSM_U32 InsnsDone,
                             CSM_BOOL IsCall, CSM_BOOL EmitBudget, CSM_U32 PreBudgetBr) {
  if (E->DirectExitCount >= JIT_MAX_DIRECT_EXITS) {
    E->Overflow = CSM_TRUE;
    return;
  }
  CSM_BOOL SamePage = ((TargetRip & ~0xFFFULL) == (E->BlockLinearRip & ~0xFFFULL));

  JIT_VIRT_CC ExitVirtCc;
  CsmZeroMem(&ExitVirtCc, sizeof(ExitVirtCc));
  if (E->CcState == CC_ST_VIRTUAL && E->VirtCc.Valid) {
    if (!IsCall && SamePage && JitTargetKillsFlags(E, TargetRip)) {
      // Hot chained target unconditionally kills all OSZAPC flags before any read/bail:
      // skip flushing on the hot path and flush ONLY in ColdExit / ColdDispatch!
      ExitVirtCc = E->VirtCc;
    } else {
      JitFlushVirtCc(E);
    }
  }

  CSM_U32  BudgetBr    = PreBudgetBr;
  CSM_BOOL HasBudgetBr = (PreBudgetBr != 0u);
  if (EmitBudget) {
    EmitSubImm12(E, CSM_TRUE, CSM_TRUE, A64_X15, A64_X15, InsnsDone, CSM_FALSE);
    BudgetBr    = E->Pos;
    HasBudgetBr = CSM_TRUE;
    EmitBCondRel(E, A64_CC_LE, 0); // Patched to ColdExit_Target
  }

  CSM_BOOL PreChainCrossGlobal = CSM_FALSE;
  CSM_BOOL PreChainCrossLocal  = CSM_FALSE;
  void    *DirectTarget        = NULL;

  if (SamePage) {
    if (TargetRip == E->BlockLinearRip) {
      DirectTarget = E->BlockDstCode; // Self-loop -> 1-cycle branch to top of block!
    } else if (E->Ctx) {
      CSM_U64 TPhys = E->BlockPhysPage | (TargetRip & 0xFFFULL);
      CSM_JIT_BLOCK *TBlk = JitLookupBlock(E->Ctx, TPhys, TargetRip, E->BlockKeyFlags);
      if (TBlk) {
        DirectTarget = TBlk->NativeCode;
      }
    }
  } else if (E->Ctx) {
    // Compile-time cross-page direct pre-chaining via hot FastMap!
    const CSM_JIT_FAST_ENTRY *Fe = &E->Ctx->FastMap[JitFastHash(TargetRip)];
    if (Fe->LinearRip == TargetRip && Fe->NativeCode != NULL) {
      CSM_BOOL IsFlatNoPg = ((E->BlockKeyFlags & CSM_MODE_PG) == 0u);
      if ((Fe->KeyGen == E->Ctx->GlobalKeyGen || (IsFlatNoPg && Fe->KeyGen == E->Ctx->ActiveKeyGen)) &&
          (E->Ctx->GlobalCrossCount + E->DirectExitCount + 1u < JIT_MAX_CROSS_CHAINS)) {
        DirectTarget        = Fe->NativeCode;
        PreChainCrossGlobal = CSM_TRUE;
      }
    }
  }

  CSM_U32 PatchWIdx = E->Pos;
  if (DirectTarget != NULL) {
    if (IsCall) {
      RecordExtCall(E, DirectTarget);
    } else {
      RecordExtBranch(E, DirectTarget);
    }
  } else {
    if (IsCall) {
      EmitBlRel(E, 0); // Patched to ColdDispatch_Target; hot-patched later as BL!
    } else {
      EmitBRel(E, 0);  // Patched to ColdDispatch_Target; hot-patched later as B!
    }
  }

  JIT_DIRECT_EXIT *De     = &E->DirectExits[E->DirectExitCount++];
  De->TargetRip           = TargetRip;
  De->InsnsDone           = InsnsDone;
  De->BudgetBrWordIdx     = BudgetBr;
  De->PatchWordIdx        = PatchWIdx;
  De->OrigColdDispWord    = 0u;
  De->DirectTarget        = DirectTarget;
  De->ExitVirtCc          = ExitVirtCc;
  De->SamePage            = SamePage;
  De->IsCall              = IsCall;
  De->HasBudgetBr         = HasBudgetBr;
  De->PreChainCrossGlobal = PreChainCrossGlobal;
  De->PreChainCrossLocal  = PreChainCrossLocal;
}

static void EmitDirectExit(JIT_EMIT *E, CSM_U64 TargetRip, CSM_U32 InsnsDone) {
  EmitDirectExitEx(E, TargetRip, InsnsDone, CSM_FALSE, CSM_TRUE, 0u);
}

// Emit indirect exit (RET / JMP r/m / CALL r/m) with TargetRip already in X1!
static void EmitIndirectExit(JIT_EMIT *E, CSM_U32 InsnsDone) {
  JitFlushVirtCc(E);
  EmitSubImm12(E, CSM_TRUE, CSM_TRUE, A64_X15, A64_X15, InsnsDone, CSM_FALSE);
  RecordExtBranch(E, E->Ctx->IndirectDispatchStub);
}

// ---------------------------------------------------------------------------
// Guest GPR Load/Store Helpers (Pinned X86 Regs 0..10/11 in AArch64 Hardware Regs!)
// ---------------------------------------------------------------------------
static void EmitLoadGpr(JIT_EMIT *E, CSM_U32 DstA64, CSM_U32 X86Reg, CSM_U32 Size, CSM_BOOL HasRex) {
  if (Size == 1u && !HasRex && X86Reg >= 4u && X86Reg <= 7u) {
    // AH, CH, DH, BH -> bits [15:8] of pinned RAX/RCX/RDX/RBX (1 cycle!)
    EmitUbfx(E, CSM_FALSE, DstA64, kPinnedGpr[X86Reg - 4u], 8u, 8u);
    return;
  }
  CSM_U32 Reg = X86Reg & 15u;
  if (Reg < JitNumPinnedGprs(E)) {
    CSM_U32 Pin = kPinnedGpr[Reg];
    switch (Size) {
      case 1u: EmitUbfx(E, CSM_FALSE, DstA64, Pin, 0u, 8u); break;
      case 2u: EmitUbfx(E, CSM_FALSE, DstA64, Pin, 0u, 16u); break;
      case 4u: EmitMovReg(E, CSM_FALSE, DstA64, Pin); break;
      case 8u: if (DstA64 != Pin) EmitMovReg(E, CSM_TRUE, DstA64, Pin); break;
    }
    return;
  }
  CSM_U32 Off = Reg * 8u;
  switch (Size) {
    case 1u: EmitLdrB(E, DstA64, A64_X19, Off); break;
    case 2u: EmitLdrH(E, DstA64, A64_X19, Off); break;
    case 4u: EmitLdrW(E, DstA64, A64_X19, Off); break;
    case 8u: EmitLdrX(E, DstA64, A64_X19, Off); break;
  }
}

static void EmitStoreGpr(JIT_EMIT *E, CSM_U32 SrcA64, CSM_U32 X86Reg, CSM_U32 Size, CSM_BOOL HasRex) {
  JitBeforeWriteX86Gpr(E, X86Reg, Size, HasRex);
  if (Size == 1u && !HasRex && X86Reg >= 4u && X86Reg <= 7u) {
    // AH, CH, DH, BH -> insert into bits [15:8] of 64-bit pinned RAX..RBX (1 cycle!)
    EmitBfi(E, CSM_TRUE, kPinnedGpr[X86Reg - 4u], SrcA64, 8u, 8u);
    return;
  }
  CSM_U32 Reg = X86Reg & 15u;
  if (Reg < JitNumPinnedGprs(E)) {
    CSM_U32 Pin = kPinnedGpr[Reg];
    switch (Size) {
      case 1u: EmitBfi(E, CSM_TRUE, Pin, SrcA64, 0u, 8u); break;
      case 2u: EmitBfi(E, CSM_TRUE, Pin, SrcA64, 0u, 16u); break;
      case 4u: EmitMovReg(E, CSM_FALSE, Pin, SrcA64); break; // Zero-extends [63:32] to 0!
      case 8u: if (Pin != SrcA64) EmitMovReg(E, CSM_TRUE, Pin, SrcA64); break;
    }
    return;
  }
  CSM_U32 Off = Reg * 8u;
  switch (Size) {
    case 1u:
      EmitStrB(E, SrcA64, A64_X19, Off);
      break;
    case 2u:
      EmitStrH(E, SrcA64, A64_X19, Off);
      break;
    case 4u:
      // 32-bit GPR write zero-extends bits [63:32] to 0 in x86_64 (and keeps 32-bit clean in IA32)
      EmitMovReg(E, CSM_FALSE, SrcA64, SrcA64);
      EmitStrX(E, SrcA64, A64_X19, Off);
      break;
    case 8u:
      EmitStrX(E, SrcA64, A64_X19, Off);
      break;
  }
}

// ---------------------------------------------------------------------------
// Ultra-Fast 7-Insn Inline Software TLB Lookup (1 LDP + 1 Branch!)
// Input:  X0 = Guest Linear Address
// Output: X5 = Host pointer (HostAddend + X0 == HostPtr + PageOffset)
// Clobbers: X1, X2, X4, X5
// Invariant (enforced by CsmTlbInsert & JitMarkCodePage):
//   Any valid Tag in TlbRead guarantees RAM/LFB HostPtr != NULL;
//   Any valid Tag in TlbWrite guarantees RAM/LFB HostPtr != NULL && Writable && !CodePage.
//   Comparing end-byte page ((X0 + Size - 1) & ~0xFFF) | Cpl3 against Tlb[X0 >> 12].Tag
//   simultaneously checks TLB hit, cross-page, wraparound, MMIO, RO, and SMC!
// ---------------------------------------------------------------------------
static void EmitTlbLookupReg(JIT_EMIT *E, CSM_U32 AddrReg, CSM_U32 Size, CSM_BOOL IsWrite) {
  E->MemCache.Valid = CSM_FALSE;
  if (E->HwMmuActive) {
    (void)Size;
    (void)IsWrite;
    // Bare-Metal EL1 4 KiB Hardware MMU Fast Path (TTBR1_EL1 shadow page tables):
    //   Pinned X21 = 0xFFFF_8000_0000_0000ULL!
    //   Zero software TLB loads, zero NZCV clobbers, native Apple Silicon HW L1/L2 TLB!
    if (E->Is64) {
      if (E->Cpl3) {
        // Usermode: reject ALL kernel & non-canonical VAs (AddrReg >= 2^47) in ONE branch!
        EmitLsrImm(E, CSM_TRUE, A64_X1, AddrReg, 47u);
        EmitBailIfNonZero(E, CSM_TRUE, A64_X1);
        EmitAddReg(E, CSM_TRUE, CSM_FALSE, A64_X5, AddrReg, A64_X21, A64_SH_LSL, 0);
      } else {
        // Kernel: fold canonical 48-bit VA into TTBR1_EL1; reject TTBR0 wrap via TBZ #63!
        EmitAddReg(E, CSM_TRUE, CSM_FALSE, A64_X5, AddrReg, A64_X21, A64_SH_LSL, 0);
        EmitBailIfBitZero(E, A64_X5, 63u);
      }
    } else {
      // 32-bit flat mode: AddrReg in [0..4GiB-1] -> X5 in [0xFFFF_8000_0000_0000..0xFFFF_8000_FFFF_FFFF] (1 insn!)
      EmitAddReg(E, CSM_TRUE, CSM_FALSE, A64_X5, AddrReg, A64_X21, A64_SH_LSL, 0);
    }
    return;
  }

  // X1 = (AddrReg >> 12) & 0x3FF  (CSM_TLB_BITS == 10)
  EmitUbfx(E, CSM_TRUE, A64_X1, AddrReg, 12u, CSM_TLB_BITS);

  // X2 = &Tlb[X1] (entry size == 32 == 1 << 5; TlbWrite = TlbRead + sizeof(TlbRead))
  if (IsWrite) {
    EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X2, A64_X21,
                 (CSM_U32)((CSM_TLB_ENTRIES * sizeof(CSM_TLB_ENTRY)) >> 12), CSM_TRUE);
    EmitAddReg(E, CSM_TRUE, CSM_FALSE, A64_X2, A64_X2, A64_X1, A64_SH_LSL, 5u);
  } else {
    EmitAddReg(E, CSM_TRUE, CSM_FALSE, A64_X2, A64_X21, A64_X1, A64_SH_LSL, 5u);
  }

  // Issue single LDP early so L1 load latency overlaps end-page tag computation!
  // X5 = Tlb[idx].Tag, X4 = Tlb[idx].HostAddend
  EmitLdpOff64(E, A64_X5, A64_X4, A64_X2, 0);

  // X1 = ((AddrReg + Size - 1) & ~0xFFFULL) | (Cpl3 ? 1 : 0)
  if (Size > 1u) {
    EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X1, AddrReg, Size - 1u, CSM_FALSE);
    EmitLogicImmRaw(E, CSM_TRUE, 0u, 1u, 52u, 51u, A64_X1, A64_X1);
  } else {
    EmitLogicImmRaw(E, CSM_TRUE, 0u, 1u, 52u, 51u, A64_X1, AddrReg);
  }
  if (E->Cpl3) {
    EmitLogicImmRaw(E, CSM_TRUE, 1u, 1u, 0u, 0u, A64_X1, A64_X1);
  }

  EmitCmpReg(E, CSM_TRUE, A64_X5, A64_X1);
  EmitBailIfCond(E, A64_CC_NE);

  // X5 = HostAddend + AddrReg == HostPtr + (AddrReg & 0xFFF)
  EmitAddReg(E, CSM_TRUE, CSM_FALSE, A64_X5, A64_X4, AddrReg, A64_SH_LSL, 0);
}

static inline void EmitTlbLookup(JIT_EMIT *E, CSM_U32 Size, CSM_BOOL IsWrite) {
  EmitTlbLookupReg(E, A64_X0, Size, IsWrite);
}

static void EmitHostLoad(JIT_EMIT *E, CSM_U32 DstA64, CSM_U32 Size) {
  switch (Size) {
    case 1u: EmitLdrB(E, DstA64, A64_X5, 0); break;
    case 2u: EmitLdrH(E, DstA64, A64_X5, 0); break;
    case 4u: EmitLdrW(E, DstA64, A64_X5, 0); break;
    case 8u: EmitLdrX(E, DstA64, A64_X5, 0); break;
  }
  // Hardware TSO (Apple Silicon ACTLR_EL1.EnTSO=1): zero barriers needed!
  // Weak-ordered ARM64 fallback: enforce x86 TSO Load->{Load,Store} ordering.
  if (!E->TsoActive) {
    EmitDmbIshLd(E);
  }
}

static void EmitHostStore(JIT_EMIT *E, CSM_U32 SrcA64, CSM_U32 Size) {
  E->MemCache.HasStoreVal = CSM_FALSE;
  // Weak-ordered ARM64 fallback: enforce x86 TSO Store->Store ordering before store.
  if (!E->TsoActive) {
    EmitDmbIshSt(E);
  }
  switch (Size) {
    case 1u: EmitStrB(E, SrcA64, A64_X5, 0); break;
    case 2u: EmitStrH(E, SrcA64, A64_X5, 0); break;
    case 4u: EmitStrW(E, SrcA64, A64_X5, 0); break;
    case 8u: EmitStrX(E, SrcA64, A64_X5, 0); break;
  }
}

// ---------------------------------------------------------------------------
// Exact x86 RFLAGS Materialization into Cached X23
// ---------------------------------------------------------------------------

// Insert exact x86 PF (even parity of low 8 bits of ResReg) into bit 2 of X23.
// Clobbers X2.
static void EmitUpdatePf(JIT_EMIT *E, CSM_U32 ResReg) {
  EmitEorReg(E, CSM_FALSE, A64_X2, ResReg, ResReg, A64_SH_LSR, 4u);
  EmitEorReg(E, CSM_FALSE, A64_X2, A64_X2, A64_X2, A64_SH_LSR, 2u);
  EmitEorReg(E, CSM_FALSE, A64_X2, A64_X2, A64_X2, A64_SH_LSR, 1u);
  EmitMvnReg(E, CSM_FALSE, A64_X2, A64_X2);
  EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 2u, 1u);
}

// Materialize exact OSZAPC (or OSZAP if PreserveCf) after ADDS/SUBS.
// AReg = original dst operand, BReg = original src operand, ResReg = raw result
// (low bits of AReg/BReg/ResReg hold the exact operands/result for AF & PF).
// Clobbers X2, X4.
static void EmitFlagsFromAddSub(JIT_EMIT *E, CSM_BOOL IsSub, CSM_BOOL PreserveCf,
                                CSM_U32 AReg, CSM_U32 BReg, CSM_U32 ResReg) {
  CSM_U32 Mask = PreserveCf ? X86_FLAGS_OSZAP : X86_FLAGS_OSZAPC;
  if ((E->LiveFlags & Mask) == 0u) {
    return;
  }
  // Capture NZCV immediately before any flag-clobbering instruction
  EmitMrsNzcv(E, A64_X2);

  // Clear target flag bits in X23
  EmitMovz(E, CSM_FALSE, A64_X4, (CSM_U16)Mask, 0);
  EmitBicReg(E, CSM_TRUE, A64_X23, A64_X23, A64_X4);

  // X2[3:0] = {N, Z, C, V}
  EmitLsrImm(E, CSM_FALSE, A64_X2, A64_X2, 28u);
  if (IsSub && !PreserveCf) {
    // Invert ARM C (NOT borrow) -> x86 CF (borrow) at bit 1
    EmitLogicImmRaw(E, CSM_FALSE, 2u, 0u, 31u, 0u, A64_X2, A64_X2);
  }
  // OF = X2[0] -> X23[11]
  EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 11u, 1u);
  EmitLsrImm(E, CSM_FALSE, A64_X2, A64_X2, 1u);
  if (!PreserveCf) {
    // CF = X2[0] -> X23[0]
    EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 0u, 1u);
  }
  EmitLsrImm(E, CSM_FALSE, A64_X2, A64_X2, 1u);
  // {SF, ZF} = X2[1:0] -> X23[7:6]
  EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 6u, 2u);

  if (E->LiveFlags & X86_FLAG_AF) {
    // AF = (A ^ B ^ Res) & 0x10 -> directly bit 4!
    EmitEorReg(E, CSM_FALSE, A64_X2, AReg, BReg, A64_SH_LSL, 0);
    EmitEorReg(E, CSM_FALSE, A64_X2, A64_X2, ResReg, A64_SH_LSL, 0);
    // AND W2, W2, #0x10 (immr=28, imms=0)
    EmitLogicImmRaw(E, CSM_FALSE, 0u, 0u, 28u, 0u, A64_X2, A64_X2);
    EmitOrrReg(E, CSM_TRUE, A64_X23, A64_X23, A64_X2);
  }

  if (E->LiveFlags & X86_FLAG_PF) {
    // PF = even parity of Res[7:0] -> X23[2]
    EmitUpdatePf(E, ResReg);
  }
}

// Materialize exact logic flags (CF=0, OF=0, AF=0, SF, ZF, PF) after ANDS/CMP #0.
// Clobbers X2, X4.
static void EmitFlagsFromLogic(JIT_EMIT *E, CSM_U32 ResReg) {
  if ((E->LiveFlags & X86_FLAGS_OSZAPC) == 0u) {
    return;
  }
  EmitMrsNzcv(E, A64_X2);
  EmitMovz(E, CSM_FALSE, A64_X4, (CSM_U16)X86_FLAGS_OSZAPC, 0);
  EmitBicReg(E, CSM_TRUE, A64_X23, A64_X23, A64_X4);
  // {SF, ZF} = NZCV[31:30] -> X23[7:6]
  EmitLsrImm(E, CSM_FALSE, A64_X2, A64_X2, 30u);
  EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 6u, 2u);
  if (E->LiveFlags & X86_FLAG_PF) {
    EmitUpdatePf(E, ResReg);
  }
}

// ---------------------------------------------------------------------------
// Exact Lazy / Virtual Flags & Direct Hardware NZCV Fusion Helpers
// ---------------------------------------------------------------------------
static inline void JitDiscardVirtCc(JIT_EMIT *E) {
  if (E->CcState == CC_ST_VIRTUAL) {
    E->CcState = CC_ST_UNKNOWN;
  }
  E->VirtCc.Valid = CSM_FALSE;
  E->NzcvKind     = NZCV_NONE;
}

static CSM_BOOL JitVirtCcUsesReg(const JIT_VIRT_CC *V, CSM_U32 A64Reg) {
  if (!V->Valid || A64Reg == A64_XZR) {
    return CSM_FALSE;
  }
  if (!V->IsCmp && (CSM_U32)V->ResReg == A64Reg) {
    return CSM_TRUE;
  }
  if (V->Kind != CC_OP_LOGIC) {
    if (!V->InPlace && (CSM_U32)V->AReg == A64Reg) {
      return CSM_TRUE;
    }
    if (!V->HasImmB && (CSM_U32)V->BReg == A64Reg) {
      return CSM_TRUE;
    }
  }
  return CSM_FALSE;
}

// Materialize a virtual deferred-flag recipe into Ctx->{CcOp,CcRes,CcA,CcB}.
// Preserves hardware NZCV unless V->NeedPrevCf == TRUE (which calls MaterializeFlagsStub).
// Clobbers ONLY X2, X4 (and X17/X30/NZCV if NeedPrevCf == TRUE).
static void JitEmitMaterializeVirtCcToCtx(JIT_EMIT *E, const JIT_VIRT_CC *V) {
  if (!V->Valid) {
    return;
  }
  if (V->NeedPrevCf) {
    // Materialize prior Ctx->CcOp into X23 FIRST so X23.CF is exact before writing CC_OP_INC/DEC!
    EmitLdrX(E, A64_X2, A64_X20, (CSM_U32)CSM_OFFSETOF(CSM_JIT_CTX, CcOp));
    CSM_U32 BrSkip = E->Pos;
    EmitCbzRel(E, CSM_TRUE, CSM_FALSE, A64_X2, 0);
    RecordExtCall(E, E->Ctx->MaterializeFlagsStub);
    PatchBranchTo(E, BrSkip, FIX_CBZ, E->Pos);
  }

  CSM_U32  SzCode = (V->Size == 8u) ? 3u : (V->Size == 4u) ? 2u : (V->Size == 2u) ? 1u : 0u;
  CSM_U32  Code   = (SzCode << 4) | (CSM_U32)V->Kind;
  CSM_BOOL Is64Op = (V->Size == 8u);

  if (V->Kind == CC_OP_LOGIC) {
    EmitMovz(E, CSM_TRUE, A64_X2, (CSM_U16)Code, 0);
    EmitStpOff64(E, A64_X2, V->ResReg, A64_X20, (CSM_S32)CSM_OFFSETOF(CSM_JIT_CTX, CcOp));
    return;
  }

  if (V->IsCmp) {
    if (V->HasImmB) {
      EmitMovImm64(E, A64_X2, V->ImmB);
      EmitSubReg(E, Is64Op, CSM_FALSE, A64_X4, V->AReg, A64_X2, A64_SH_LSL, 0);
      EmitStpOff64(E, V->AReg, A64_X2, A64_X20, (CSM_S32)CSM_OFFSETOF(CSM_JIT_CTX, CcA));
    } else {
      EmitSubReg(E, Is64Op, CSM_FALSE, A64_X4, V->AReg, V->BReg, A64_SH_LSL, 0);
      EmitStpOff64(E, V->AReg, V->BReg, A64_X20, (CSM_S32)CSM_OFFSETOF(CSM_JIT_CTX, CcA));
    }
    EmitMovz(E, CSM_TRUE, A64_X2, (CSM_U16)Code, 0);
    EmitStpOff64(E, A64_X2, A64_X4, A64_X20, (CSM_S32)CSM_OFFSETOF(CSM_JIT_CTX, CcOp));
    return;
  }

  if (V->InPlace) {
    CSM_BOOL IsSub = (V->Kind == CC_OP_SUB || V->Kind == CC_OP_DEC);
    if (V->HasImmB) {
      EmitMovImm64(E, A64_X2, V->ImmB);
      if (IsSub) EmitAddReg(E, Is64Op, CSM_FALSE, A64_X4, V->ResReg, A64_X2, A64_SH_LSL, 0);
      else       EmitSubReg(E, Is64Op, CSM_FALSE, A64_X4, V->ResReg, A64_X2, A64_SH_LSL, 0);
      EmitStpOff64(E, A64_X4, A64_X2, A64_X20, (CSM_S32)CSM_OFFSETOF(CSM_JIT_CTX, CcA));
    } else {
      if (IsSub) EmitAddReg(E, Is64Op, CSM_FALSE, A64_X4, V->ResReg, V->BReg, A64_SH_LSL, 0);
      else       EmitSubReg(E, Is64Op, CSM_FALSE, A64_X4, V->ResReg, V->BReg, A64_SH_LSL, 0);
      EmitStpOff64(E, A64_X4, V->BReg, A64_X20, (CSM_S32)CSM_OFFSETOF(CSM_JIT_CTX, CcA));
    }
    EmitMovz(E, CSM_TRUE, A64_X2, (CSM_U16)Code, 0);
    EmitStpOff64(E, A64_X2, V->ResReg, A64_X20, (CSM_S32)CSM_OFFSETOF(CSM_JIT_CTX, CcOp));
    return;
  }

  if (V->HasImmB) {
    EmitMovImm64(E, A64_X4, V->ImmB);
    EmitStpOff64(E, V->AReg, A64_X4, A64_X20, (CSM_S32)CSM_OFFSETOF(CSM_JIT_CTX, CcA));
  } else {
    EmitStpOff64(E, V->AReg, V->BReg, A64_X20, (CSM_S32)CSM_OFFSETOF(CSM_JIT_CTX, CcA));
  }
  EmitMovz(E, CSM_TRUE, A64_X2, (CSM_U16)Code, 0);
  EmitStpOff64(E, A64_X2, V->ResReg, A64_X20, (CSM_S32)CSM_OFFSETOF(CSM_JIT_CTX, CcOp));
}

static void JitFlushVirtCc(JIT_EMIT *E) {
  if (E->CcState != CC_ST_VIRTUAL || !E->VirtCc.Valid) {
    return;
  }
  CSM_BOOL ClobbersNzcv = E->VirtCc.NeedPrevCf;
  JitEmitMaterializeVirtCcToCtx(E, &E->VirtCc);
  E->CcState      = CC_ST_DEFERRED;
  E->VirtCc.Valid = CSM_FALSE;
  if (ClobbersNzcv) {
    E->NzcvKind = NZCV_NONE;
  }
}

static void JitInvalidateMemCacheForX86(JIT_EMIT *E, CSM_U32 X86Reg) {
  if (!E->MemCache.Valid) {
    return;
  }
  CSM_U32 Reg = X86Reg & 15u;
  if ((E->MemCache.HasBase && (CSM_U32)E->MemCache.Base == Reg) ||
      (E->MemCache.HasIndex && (CSM_U32)E->MemCache.Index == Reg)) {
    E->MemCache.Valid       = CSM_FALSE;
    E->MemCache.HasStoreVal = CSM_FALSE;
    return;
  }
  if (E->MemCache.HasStoreVal && Reg < JitNumPinnedGprs(E) &&
      kPinnedGpr[Reg] == E->MemCache.StoreValReg) {
    E->MemCache.HasStoreVal = CSM_FALSE;
  }
}

static void JitBeforeWriteA64Reg(JIT_EMIT *E, CSM_U32 A64Reg) {
  if (E->MemCache.Valid && A64Reg != A64_XZR) {
    CSM_U32 NumPin = JitNumPinnedGprs(E);
    if ((E->MemCache.HasBase && E->MemCache.Base < NumPin && kPinnedGpr[E->MemCache.Base] == A64Reg) ||
        (E->MemCache.HasIndex && E->MemCache.Index < NumPin && kPinnedGpr[E->MemCache.Index] == A64Reg)) {
      E->MemCache.Valid       = CSM_FALSE;
      E->MemCache.HasStoreVal = CSM_FALSE;
    } else if (E->MemCache.HasStoreVal && E->MemCache.StoreValReg == A64Reg) {
      E->MemCache.HasStoreVal = CSM_FALSE;
    }
  }
  if (E->CcState == CC_ST_VIRTUAL && JitVirtCcUsesReg(&E->VirtCc, A64Reg)) {
    JitFlushVirtCc(E);
  }
}

static void JitBeforeWriteX86Gpr(JIT_EMIT *E, CSM_U32 X86Reg, CSM_U32 Size, CSM_BOOL HasRex) {
  if (Size == 1u && !HasRex && X86Reg >= 4u && X86Reg <= 7u) {
    JitInvalidateMemCacheForX86(E, X86Reg - 4u);
    if (E->CcState == CC_ST_VIRTUAL && E->VirtCc.Valid) {
      JitBeforeWriteA64Reg(E, kPinnedGpr[X86Reg - 4u]);
    }
    return;
  }
  CSM_U32 Reg = X86Reg & 15u;
  JitInvalidateMemCacheForX86(E, Reg);
  if (E->CcState == CC_ST_VIRTUAL && E->VirtCc.Valid && Reg < JitNumPinnedGprs(E)) {
    JitBeforeWriteA64Reg(E, kPinnedGpr[Reg]);
  }
}

static void EmitEnsureFlagsClean(JIT_EMIT *E) {
  if (E->CcState == CC_ST_CLEAN) {
    E->NzcvKind = NZCV_NONE;
    return;
  }
  if (E->CcState == CC_ST_VIRTUAL) {
    JitFlushVirtCc(E);
  }
  if (E->CcState == CC_ST_DEFERRED) {
    RecordExtCall(E, E->Ctx->MaterializeFlagsStub);
  } else {
    EmitLdrX(E, A64_X2, A64_X20, (CSM_U32)CSM_OFFSETOF(CSM_JIT_CTX, CcOp));
    CSM_U32 BrSkip = E->Pos;
    EmitCbzRel(E, CSM_TRUE, CSM_FALSE, A64_X2, 0);
    RecordExtCall(E, E->Ctx->MaterializeFlagsStub);
    PatchBranchTo(E, BrSkip, FIX_CBZ, E->Pos);
  }
  E->CcState      = CC_ST_CLEAN;
  E->VirtCc.Valid = CSM_FALSE;
  E->NzcvKind     = NZCV_NONE;
}

static void EmitMarkFlagsClean(JIT_EMIT *E) {
  E->VirtCc.Valid = CSM_FALSE;
  if (E->CcState != CC_ST_CLEAN) {
    EmitStrX(E, A64_XZR, A64_X20, (CSM_U32)CSM_OFFSETOF(CSM_JIT_CTX, CcOp));
    E->CcState = CC_ST_CLEAN;
  }
}

// Defer exact OSZAPC computation into Ctx->{CcOp,CcRes,CcA,CcB} without touching NZCV!
// Clobbers X2 only.
static void EmitDeferCc(JIT_EMIT *E, JIT_CC_OP Kind, CSM_U32 Size,
                        CSM_U32 ResReg, CSM_U32 AReg, CSM_U32 BReg) {
  CSM_U32 SzCode = (Size == 8u) ? 3u : (Size == 4u) ? 2u : (Size == 2u) ? 1u : 0u;
  CSM_U32 Code   = (SzCode << 4) | (CSM_U32)Kind;
  EmitMovz(E, CSM_TRUE, A64_X2, (CSM_U16)Code, 0);
  EmitStpOff64(E, A64_X2, ResReg, A64_X20, (CSM_S32)CSM_OFFSETOF(CSM_JIT_CTX, CcOp));
  if (Kind != CC_OP_LOGIC) {
    EmitStpOff64(E, AReg, BReg, A64_X20, (CSM_S32)CSM_OFFSETOF(CSM_JIT_CTX, CcA));
  }
  E->CcState      = CC_ST_DEFERRED;
  E->VirtCc.Valid = CSM_FALSE;
}

// Fast CF preservation before INC/DEC (avoids calling MaterializeFlagsStub on hot paths!).
// On return: *NeedPrevCfOut is TRUE only if Ctx->CcOp in memory still holds the pre-INC/DEC op.
static void JitPreserveCfForIncDec(JIT_EMIT *E, CSM_BOOL AllowLazyPrevCf, CSM_BOOL *NeedPrevCfOut) {
  *NeedPrevCfOut = CSM_FALSE;
  if ((E->LiveFlags & X86_FLAG_CF) == 0u) {
    if (E->CcState == CC_ST_VIRTUAL) {
      E->VirtCc.Valid = CSM_FALSE;
    }
    return;
  }
  if (E->CcState == CC_ST_CLEAN) {
    return;
  }
  if (E->CcState == CC_ST_VIRTUAL && E->VirtCc.Valid) {
    if (E->VirtCc.Kind == CC_OP_LOGIC) {
      EmitBfi(E, CSM_TRUE, A64_X23, A64_XZR, 0u, 1u); // Logic ops always set CF = 0 (1 insn!)
      return;
    }
    if (E->VirtCc.Kind == CC_OP_INC || E->VirtCc.Kind == CC_OP_DEC) {
      if (AllowLazyPrevCf || !E->VirtCc.NeedPrevCf) {
        *NeedPrevCfOut = E->VirtCc.NeedPrevCf;
        return;
      }
      // Need X23.CF materialized now before non-virtual EmitDeferCc overwrites Ctx->CcOp
      EmitLdrX(E, A64_X2, A64_X20, (CSM_U32)CSM_OFFSETOF(CSM_JIT_CTX, CcOp));
      CSM_U32 BrSkip = E->Pos;
      EmitCbzRel(E, CSM_TRUE, CSM_FALSE, A64_X2, 0);
      RecordExtCall(E, E->Ctx->MaterializeFlagsStub);
      PatchBranchTo(E, BrSkip, FIX_CBZ, E->Pos);
      E->CcState = CC_ST_CLEAN;
      return;
    }
    if (E->NzcvKind == NZCV_SUB) {
      EmitCset(E, CSM_FALSE, A64_X2, A64_CC_CC);
      EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 0u, 1u); // CF = !ARM_C (2 insns!)
      return;
    }
    if (E->NzcvKind == NZCV_ADD) {
      EmitCset(E, CSM_FALSE, A64_X2, A64_CC_CS);
      EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 0u, 1u); // CF = ARM_C (2 insns!)
      return;
    }
    EmitEnsureFlagsClean(E);
    return;
  }
  if (AllowLazyPrevCf) {
    *NeedPrevCfOut = CSM_TRUE;
  } else {
    EmitEnsureFlagsClean(E);
  }
}

// Map x86 condition code (0..15) directly onto live AArch64 hardware NZCV (-1 if unavailable).
static CSM_S32 JitTryMapNzcvToA64Cc(JIT_NZCV_KIND Kind, CSM_U32 X86Cc) {
  if (Kind == NZCV_NONE) return -1;
  switch (X86Cc & 0xFu) {
    case 0x0u: return (Kind != NZCV_LOGIC) ? (CSM_S32)A64_CC_VS : -1;
    case 0x1u: return (Kind != NZCV_LOGIC) ? (CSM_S32)A64_CC_VC : -1;
    case 0x2u:
      if (Kind == NZCV_SUB) return (CSM_S32)A64_CC_CC;
      if (Kind == NZCV_ADD) return (CSM_S32)A64_CC_CS;
      return -1;
    case 0x3u:
      if (Kind == NZCV_SUB) return (CSM_S32)A64_CC_CS;
      if (Kind == NZCV_ADD) return (CSM_S32)A64_CC_CC;
      return -1;
    case 0x4u: return (CSM_S32)A64_CC_EQ;
    case 0x5u: return (CSM_S32)A64_CC_NE;
    case 0x6u:
      if (Kind == NZCV_SUB)   return (CSM_S32)A64_CC_LS;
      if (Kind == NZCV_LOGIC) return (CSM_S32)A64_CC_EQ;
      return -1;
    case 0x7u:
      if (Kind == NZCV_SUB)   return (CSM_S32)A64_CC_HI;
      if (Kind == NZCV_LOGIC) return (CSM_S32)A64_CC_NE;
      return -1;
    case 0x8u: return (CSM_S32)A64_CC_MI;
    case 0x9u: return (CSM_S32)A64_CC_PL;
    case 0xAu: return -1; // PF
    case 0xBu: return -1; // !PF
    case 0xCu: return (Kind == NZCV_LOGIC) ? (CSM_S32)A64_CC_MI : (CSM_S32)A64_CC_LT;
    case 0xDu: return (Kind == NZCV_LOGIC) ? (CSM_S32)A64_CC_PL : (CSM_S32)A64_CC_GE;
    case 0xEu: return (Kind != NZCV_LOGIC) ? (CSM_S32)A64_CC_LE : -1;
    case 0xFu: return (Kind != NZCV_LOGIC) ? (CSM_S32)A64_CC_GT : -1;
  }
  return -1;
}

// Execute ALU op (ADD=0, OR=1, ADC=2, SBB=3, AND=4, SUB=5, XOR=6, CMP=7) for Size = 1, 2, 4, or 8.
// (ADC/SBB require Size == 4 or 8.)
// Inputs:  AReg = dst value, BReg = src value (must not alias X8/X9 or ResReg)
// Output:  ResReg = result (for CMP, ResReg holds A - B)
// Updates: Lazy Ctx->Cc* + live hardware NZCV for direct B.cc/CSET/CSEL fusion!
// Clobbers: X8, X9, X17 (only on ADC/SBB materialize), ResReg (preserves AReg & BReg).
static void EmitAluOpEx(JIT_EMIT *E, CSM_U32 AluOp, CSM_U32 Size,
                        CSM_U32 ResReg, CSM_U32 AReg, CSM_U32 BReg,
                        CSM_BOOL StoreBeforeFlags) {
  CSM_BOOL Is64      = (Size == 8u);
  CSM_BOOL NeedFlags = ((E->LiveFlags & X86_FLAGS_OSZAPC) != 0u);

  // ADC / SBB (32-bit or 64-bit) using native AArch64 ADCS / SBCS!
  if (AluOp == 2u || AluOp == 3u) {
    EmitEnsureFlagsClean(E);
    EmitUbfx(E, CSM_FALSE, A64_X2, A64_X23, 0u, 1u); // X2 = x86 CF
    if (AluOp == 2u) {
      EmitCmpImm12(E, CSM_FALSE, A64_X2, 1u);        // ARM C=1 iff CF==1
      EmitAdcs(E, Is64, ResReg, AReg, BReg);
      if (StoreBeforeFlags) EmitHostStore(E, ResReg, Size);
      EmitFlagsFromAddSub(E, CSM_FALSE, CSM_FALSE, AReg, BReg, ResReg);
    } else {
      EmitCmpReg(E, CSM_FALSE, A64_XZR, A64_X2);     // ARM C=1 iff CF==0
      EmitSbcs(E, Is64, ResReg, AReg, BReg);
      if (StoreBeforeFlags) EmitHostStore(E, ResReg, Size);
      EmitFlagsFromAddSub(E, CSM_TRUE, CSM_FALSE, AReg, BReg, ResReg);
    }
    return;
  }

  if (!NeedFlags && AluOp != 7u) {
    switch (AluOp) {
      case 0u: EmitAddReg(E, Is64, CSM_FALSE, ResReg, AReg, BReg, A64_SH_LSL, 0); break;
      case 5u: EmitSubReg(E, Is64, CSM_FALSE, ResReg, AReg, BReg, A64_SH_LSL, 0); break;
      case 1u: EmitOrrReg(E, Is64, ResReg, AReg, BReg); break;
      case 4u: EmitAndReg(E, Is64, CSM_FALSE, ResReg, AReg, BReg); break;
      case 6u: EmitEorReg(E, Is64, ResReg, AReg, BReg, A64_SH_LSL, 0); break;
    }
    if (StoreBeforeFlags) EmitHostStore(E, ResReg, Size);
    JitDiscardVirtCc(E);
    return;
  }

  if (Size == 1u || Size == 2u) {
    // Shift operands into top of 32-bit word so AArch64 32-bit NZCV matches 8/16-bit exactly!
    CSM_U32 Sh = (Size == 1u) ? 24u : 16u;
    EmitLslImm(E, CSM_FALSE, A64_X2, AReg, Sh);
    EmitLslImm(E, CSM_FALSE, A64_X4, BReg, Sh);
    switch (AluOp) {
      case 0u: // ADD
        EmitAddReg(E, CSM_FALSE, CSM_TRUE, ResReg, A64_X2, A64_X4, A64_SH_LSL, 0);
        EmitLsrImm(E, CSM_FALSE, ResReg, ResReg, Sh);
        if (StoreBeforeFlags) EmitHostStore(E, ResReg, Size);
        EmitDeferCc(E, CC_OP_ADD, Size, ResReg, AReg, BReg);
        E->NzcvKind = NZCV_ADD;
        return;
      case 5u: // SUB
      case 7u: // CMP
        EmitSubReg(E, CSM_FALSE, CSM_TRUE, ResReg, A64_X2, A64_X4, A64_SH_LSL, 0);
        EmitLsrImm(E, CSM_FALSE, ResReg, ResReg, Sh);
        if (StoreBeforeFlags) EmitHostStore(E, ResReg, Size);
        EmitDeferCc(E, CC_OP_SUB, Size, ResReg, AReg, BReg);
        E->NzcvKind = NZCV_SUB;
        return;
      case 1u: // OR
        EmitOrrReg(E, CSM_FALSE, ResReg, A64_X2, A64_X4);
        EmitCmpImm12(E, CSM_FALSE, ResReg, 0);
        EmitLsrImm(E, CSM_FALSE, ResReg, ResReg, Sh);
        if (StoreBeforeFlags) EmitHostStore(E, ResReg, Size);
        EmitDeferCc(E, CC_OP_LOGIC, Size, ResReg, A64_XZR, A64_XZR);
        E->NzcvKind = NZCV_SUB;
        return;
      case 4u: // AND / TEST
        EmitAndReg(E, CSM_FALSE, CSM_TRUE, ResReg, A64_X2, A64_X4);
        EmitLsrImm(E, CSM_FALSE, ResReg, ResReg, Sh);
        if (StoreBeforeFlags) EmitHostStore(E, ResReg, Size);
        EmitDeferCc(E, CC_OP_LOGIC, Size, ResReg, A64_XZR, A64_XZR);
        E->NzcvKind = NZCV_LOGIC;
        return;
      case 6u: // XOR
        EmitEorReg(E, CSM_FALSE, ResReg, A64_X2, A64_X4, A64_SH_LSL, 0);
        EmitCmpImm12(E, CSM_FALSE, ResReg, 0);
        EmitLsrImm(E, CSM_FALSE, ResReg, ResReg, Sh);
        if (StoreBeforeFlags) EmitHostStore(E, ResReg, Size);
        EmitDeferCc(E, CC_OP_LOGIC, Size, ResReg, A64_XZR, A64_XZR);
        E->NzcvKind = NZCV_SUB;
        return;
    }
    return;
  }

  // 32-bit or 64-bit native ALU: 1 ARM insn + 2-3 insn lazy store, keeping NZCV live for Jcc!
  switch (AluOp) {
    case 0u: // ADD
      EmitAddReg(E, Is64, CSM_TRUE, ResReg, AReg, BReg, A64_SH_LSL, 0);
      if (StoreBeforeFlags) EmitHostStore(E, ResReg, Size);
      EmitDeferCc(E, CC_OP_ADD, Size, ResReg, AReg, BReg);
      E->NzcvKind = NZCV_ADD;
      break;
    case 5u: // SUB
    case 7u: // CMP
      EmitSubReg(E, Is64, CSM_TRUE, ResReg, AReg, BReg, A64_SH_LSL, 0);
      if (StoreBeforeFlags) EmitHostStore(E, ResReg, Size);
      EmitDeferCc(E, CC_OP_SUB, Size, ResReg, AReg, BReg);
      E->NzcvKind = NZCV_SUB;
      break;
    case 1u: // OR
      EmitOrrReg(E, Is64, ResReg, AReg, BReg);
      EmitCmpImm12(E, Is64, ResReg, 0);
      if (StoreBeforeFlags) EmitHostStore(E, ResReg, Size);
      EmitDeferCc(E, CC_OP_LOGIC, Size, ResReg, A64_XZR, A64_XZR);
      E->NzcvKind = NZCV_SUB;
      break;
    case 4u: // AND / TEST
      EmitAndReg(E, Is64, CSM_TRUE, ResReg, AReg, BReg);
      if (StoreBeforeFlags) EmitHostStore(E, ResReg, Size);
      EmitDeferCc(E, CC_OP_LOGIC, Size, ResReg, A64_XZR, A64_XZR);
      E->NzcvKind = NZCV_LOGIC;
      break;
    case 6u: // XOR
      EmitEorReg(E, Is64, ResReg, AReg, BReg, A64_SH_LSL, 0);
      EmitCmpImm12(E, Is64, ResReg, 0);
      if (StoreBeforeFlags) EmitHostStore(E, ResReg, Size);
      EmitDeferCc(E, CC_OP_LOGIC, Size, ResReg, A64_XZR, A64_XZR);
      E->NzcvKind = NZCV_SUB;
      break;
  }
}

static inline void EmitAluOp(JIT_EMIT *E, CSM_U32 AluOp, CSM_U32 Size,
                             CSM_U32 ResReg, CSM_U32 AReg, CSM_U32 BReg) {
  EmitAluOpEx(E, AluOp, Size, ResReg, AReg, BReg, CSM_FALSE);
}

// Direct 1-instruction pinned-GPR ALU (reg, reg) with zero-store Virtual Deferred Flags!
// Handles Size == 4 or 8, AluOp != ADC(2) and != SBB(3). All 16 x86-64 GPRs are permanently pinned!
static void EmitAluDirectRegReg(JIT_EMIT *E, CSM_U32 AluOp, CSM_U32 Size,
                                CSM_U32 DstX86, CSM_U32 SrcX86, CSM_BOOL HasRex) {
  (void)HasRex;
  CSM_BOOL Is64Op    = (Size == 8u);
  CSM_BOOL IsCmp     = (AluOp == 7u);
  CSM_BOOL NeedFlags = ((E->LiveFlags & X86_FLAGS_OSZAPC) != 0u);
  CSM_U32  DstIdx    = DstX86 & 15u;
  CSM_U32  SrcIdx    = SrcX86 & 15u;
  CSM_U32  AReg      = kPinnedGpr[DstIdx];
  CSM_U32  BReg      = kPinnedGpr[SrcIdx];

  if (!NeedFlags && IsCmp) {
    return;
  }

  // Zeroing idiom: XOR reg, reg / SUB reg, reg -> 1-insn MOVZ #0 + zero-reg VirtCc!
  if ((AluOp == 6u || AluOp == 5u) && DstIdx == SrcIdx) {
    JitInvalidateMemCacheForX86(E, DstIdx);
    EmitMovz(E, CSM_FALSE, AReg, 0u, 0u);
    if (DstIdx == X86_RDX) {
      E->JustZeroedEdx = CSM_TRUE;
    }
    if (NeedFlags) {
      if (E->NeedNzcv) {
        EmitCmpImm12(E, CSM_FALSE, A64_XZR, 0u);
        E->NzcvKind = NZCV_SUB;
      } else {
        E->NzcvKind = NZCV_NONE;
      }
      CsmZeroMem(&E->VirtCc, sizeof(E->VirtCc));
      E->VirtCc.Valid  = CSM_TRUE;
      E->VirtCc.Kind   = CC_OP_LOGIC;
      E->VirtCc.Size   = (CSM_U8)Size;
      E->VirtCc.ResReg = A64_XZR;
      E->CcState       = CC_ST_VIRTUAL;
    } else {
      JitDiscardVirtCc(E);
    }
    return;
  }

  if (!NeedFlags) {
    JitInvalidateMemCacheForX86(E, DstIdx);
    switch (AluOp) {
      case 0u: EmitAddReg(E, Is64Op, CSM_FALSE, AReg, AReg, BReg, A64_SH_LSL, 0); break;
      case 5u: EmitSubReg(E, Is64Op, CSM_FALSE, AReg, AReg, BReg, A64_SH_LSL, 0); break;
      case 1u: EmitOrrReg(E, Is64Op, AReg, AReg, BReg); break;
      case 4u: EmitAndReg(E, Is64Op, CSM_FALSE, AReg, AReg, BReg); break;
      case 6u: EmitEorReg(E, Is64Op, AReg, AReg, BReg, A64_SH_LSL, 0); break;
    }
    JitDiscardVirtCc(E);
    return;
  }

  if (IsCmp) {
    EmitCmpReg(E, Is64Op, AReg, BReg);
    CsmZeroMem(&E->VirtCc, sizeof(E->VirtCc));
    E->VirtCc.Valid = CSM_TRUE;
    E->VirtCc.Kind  = CC_OP_SUB;
    E->VirtCc.Size  = (CSM_U8)Size;
    E->VirtCc.IsCmp = CSM_TRUE;
    E->VirtCc.AReg  = (CSM_U8)AReg;
    E->VirtCc.BReg  = (CSM_U8)BReg;
    E->CcState      = CC_ST_VIRTUAL;
    E->NzcvKind     = NZCV_SUB;
    return;
  }

  // Logic ops: OR(1), AND(4), XOR(6) — flags depend ONLY on Res!
  if (AluOp == 1u || AluOp == 4u || AluOp == 6u) {
    JitInvalidateMemCacheForX86(E, DstIdx);
    JIT_NZCV_KIND Nk = NZCV_NONE;
    if (AluOp == 1u) {
      EmitOrrReg(E, Is64Op, AReg, AReg, BReg);
      if (E->NeedNzcv) { EmitCmpImm12(E, Is64Op, AReg, 0u); Nk = NZCV_SUB; }
    } else if (AluOp == 4u) {
      EmitAndReg(E, Is64Op, CSM_TRUE, AReg, AReg, BReg);
      Nk = NZCV_LOGIC;
    } else {
      EmitEorReg(E, Is64Op, AReg, AReg, BReg, A64_SH_LSL, 0);
      if (E->NeedNzcv) { EmitCmpImm12(E, Is64Op, AReg, 0u); Nk = NZCV_SUB; }
    }
    CsmZeroMem(&E->VirtCc, sizeof(E->VirtCc));
    E->VirtCc.Valid  = CSM_TRUE;
    E->VirtCc.Kind   = CC_OP_LOGIC;
    E->VirtCc.Size   = (CSM_U8)Size;
    E->VirtCc.ResReg = (CSM_U8)AReg;
    E->CcState       = CC_ST_VIRTUAL;
    E->NzcvKind      = Nk;
    return;
  }

  // ADD(0) / SUB(5) with NeedFlags
  JitInvalidateMemCacheForX86(E, DstIdx);
  if (DstIdx != SrcIdx) {
    if (AluOp == 0u) EmitAddReg(E, Is64Op, CSM_TRUE, AReg, AReg, BReg, A64_SH_LSL, 0);
    else             EmitSubReg(E, Is64Op, CSM_TRUE, AReg, AReg, BReg, A64_SH_LSL, 0);
    CsmZeroMem(&E->VirtCc, sizeof(E->VirtCc));
    E->VirtCc.Valid   = CSM_TRUE;
    E->VirtCc.Kind    = (AluOp == 0u) ? CC_OP_ADD : CC_OP_SUB;
    E->VirtCc.Size    = (CSM_U8)Size;
    E->VirtCc.InPlace = CSM_TRUE;
    E->VirtCc.ResReg  = (CSM_U8)AReg;
    E->VirtCc.BReg    = (CSM_U8)BReg;
    E->CcState        = CC_ST_VIRTUAL;
    E->NzcvKind       = (AluOp == 0u) ? NZCV_ADD : NZCV_SUB;
  } else {
    if (AluOp == 0u) EmitAddReg(E, Is64Op, CSM_TRUE, A64_X3, AReg, BReg, A64_SH_LSL, 0);
    else             EmitSubReg(E, Is64Op, CSM_TRUE, A64_X3, AReg, BReg, A64_SH_LSL, 0);
    EmitDeferCc(E, (AluOp == 0u) ? CC_OP_ADD : CC_OP_SUB, Size, A64_X3, AReg, BReg);
    EmitMovReg(E, Is64Op, AReg, A64_X3);
    E->NzcvKind = (AluOp == 0u) ? NZCV_ADD : NZCV_SUB;
  }
}

// Direct 1-instruction pinned-GPR ALU (reg, imm) with imm12 folding & Virtual Deferred Flags!
// Handles Size == 4 or 8, AluOp != ADC(2) and != SBB(3). All 16 x86-64 GPRs are permanently pinned!
static void EmitAluDirectRegImm(JIT_EMIT *E, CSM_U32 AluOp, CSM_U32 Size,
                                CSM_U32 DstX86, CSM_U64 Imm, CSM_BOOL HasRex) {
  (void)HasRex;
  CSM_BOOL Is64Op    = (Size == 8u);
  CSM_BOOL IsCmp     = (AluOp == 7u);
  CSM_BOOL NeedFlags = ((E->LiveFlags & X86_FLAGS_OSZAPC) != 0u);
  CSM_U32  DstIdx    = DstX86 & 15u;
  CSM_U32  AReg      = kPinnedGpr[DstIdx];

  if (!NeedFlags && IsCmp) {
    return;
  }

  if (!NeedFlags) {
    JitInvalidateMemCacheForX86(E, DstIdx);
    CSM_U64 NegImm = Is64Op ? (0ULL - Imm) : ((CSM_U64)(0u - (CSM_U32)Imm));
    if (AluOp == 0u && Imm <= 0xFFFULL) {
      EmitAddImm12(E, Is64Op, CSM_FALSE, AReg, AReg, (CSM_U32)Imm, CSM_FALSE);
    } else if (AluOp == 0u && NegImm <= 0xFFFULL) {
      EmitSubImm12(E, Is64Op, CSM_FALSE, AReg, AReg, (CSM_U32)NegImm, CSM_FALSE);
    } else if (AluOp == 5u && Imm <= 0xFFFULL) {
      EmitSubImm12(E, Is64Op, CSM_FALSE, AReg, AReg, (CSM_U32)Imm, CSM_FALSE);
    } else if (AluOp == 5u && NegImm <= 0xFFFULL) {
      EmitAddImm12(E, Is64Op, CSM_FALSE, AReg, AReg, (CSM_U32)NegImm, CSM_FALSE);
    } else {
      EmitMovImm64(E, A64_X1, Imm);
      switch (AluOp) {
        case 0u: EmitAddReg(E, Is64Op, CSM_FALSE, AReg, AReg, A64_X1, A64_SH_LSL, 0); break;
        case 5u: EmitSubReg(E, Is64Op, CSM_FALSE, AReg, AReg, A64_X1, A64_SH_LSL, 0); break;
        case 1u: EmitOrrReg(E, Is64Op, AReg, AReg, A64_X1); break;
        case 4u: EmitAndReg(E, Is64Op, CSM_FALSE, AReg, AReg, A64_X1); break;
        case 6u: EmitEorReg(E, Is64Op, AReg, AReg, A64_X1, A64_SH_LSL, 0); break;
      }
    }
    JitDiscardVirtCc(E);
    return;
  }

  if (IsCmp) {
    if (Imm <= 0xFFFULL) {
      EmitCmpImm12(E, Is64Op, AReg, (CSM_U32)Imm);
    } else {
      EmitMovImm64(E, A64_X1, Imm);
      EmitCmpReg(E, Is64Op, AReg, A64_X1);
    }
    CsmZeroMem(&E->VirtCc, sizeof(E->VirtCc));
    E->VirtCc.Valid   = CSM_TRUE;
    E->VirtCc.Kind    = CC_OP_SUB;
    E->VirtCc.Size    = (CSM_U8)Size;
    E->VirtCc.IsCmp   = CSM_TRUE;
    E->VirtCc.HasImmB = CSM_TRUE;
    E->VirtCc.AReg    = (CSM_U8)AReg;
    E->VirtCc.ImmB    = Imm;
    E->CcState        = CC_ST_VIRTUAL;
    E->NzcvKind       = NZCV_SUB;
    return;
  }

  if (AluOp == 1u || AluOp == 4u || AluOp == 6u) {
    JitInvalidateMemCacheForX86(E, DstIdx);
    EmitMovImm64(E, A64_X1, Imm);
    JIT_NZCV_KIND Nk = NZCV_NONE;
    if (AluOp == 1u) {
      EmitOrrReg(E, Is64Op, AReg, AReg, A64_X1);
      if (E->NeedNzcv) { EmitCmpImm12(E, Is64Op, AReg, 0u); Nk = NZCV_SUB; }
    } else if (AluOp == 4u) {
      EmitAndReg(E, Is64Op, CSM_TRUE, AReg, AReg, A64_X1);
      Nk = NZCV_LOGIC;
    } else {
      EmitEorReg(E, Is64Op, AReg, AReg, A64_X1, A64_SH_LSL, 0);
      if (E->NeedNzcv) { EmitCmpImm12(E, Is64Op, AReg, 0u); Nk = NZCV_SUB; }
    }
    CsmZeroMem(&E->VirtCc, sizeof(E->VirtCc));
    E->VirtCc.Valid  = CSM_TRUE;
    E->VirtCc.Kind   = CC_OP_LOGIC;
    E->VirtCc.Size   = (CSM_U8)Size;
    E->VirtCc.ResReg = (CSM_U8)AReg;
    E->CcState       = CC_ST_VIRTUAL;
    E->NzcvKind      = Nk;
    return;
  }

  // ADD(0) / SUB(5) with NeedFlags
  JitInvalidateMemCacheForX86(E, DstIdx);
  if (AluOp == 0u) {
    if (Imm <= 0xFFFULL) EmitAddImm12(E, Is64Op, CSM_TRUE, AReg, AReg, (CSM_U32)Imm, CSM_FALSE);
    else { EmitMovImm64(E, A64_X1, Imm); EmitAddReg(E, Is64Op, CSM_TRUE, AReg, AReg, A64_X1, A64_SH_LSL, 0); }
  } else {
    if (Imm <= 0xFFFULL) EmitSubImm12(E, Is64Op, CSM_TRUE, AReg, AReg, (CSM_U32)Imm, CSM_FALSE);
    else { EmitMovImm64(E, A64_X1, Imm); EmitSubReg(E, Is64Op, CSM_TRUE, AReg, AReg, A64_X1, A64_SH_LSL, 0); }
  }
  CsmZeroMem(&E->VirtCc, sizeof(E->VirtCc));
  E->VirtCc.Valid   = CSM_TRUE;
  E->VirtCc.Kind    = (AluOp == 0u) ? CC_OP_ADD : CC_OP_SUB;
  E->VirtCc.Size    = (CSM_U8)Size;
  E->VirtCc.InPlace = CSM_TRUE;
  E->VirtCc.HasImmB = CSM_TRUE;
  E->VirtCc.ResReg  = (CSM_U8)AReg;
  E->VirtCc.ImmB    = Imm;
  E->CcState        = CC_ST_VIRTUAL;
  E->NzcvKind       = (AluOp == 0u) ? NZCV_ADD : NZCV_SUB;
}

// Compute x86 condition code (0..15) into W2 (1 if true, 0 if false) from X23.
// Clobbers X2, X4.
static void EmitEvalX86Cc(JIT_EMIT *E, CSM_U32 Cc) {
  switch (Cc & 0xFu) {
    case 0x0u: // O  (OF == 1)
      EmitUbfx(E, CSM_FALSE, A64_X2, A64_X23, 11u, 1u);
      break;
    case 0x1u: // NO (OF == 0)
      EmitUbfx(E, CSM_FALSE, A64_X2, A64_X23, 11u, 1u);
      EmitLogicImmRaw(E, CSM_FALSE, 2u, 0u, 0u, 0u, A64_X2, A64_X2); // EOR #1
      break;
    case 0x2u: // B/C (CF == 1)
      EmitUbfx(E, CSM_FALSE, A64_X2, A64_X23, 0u, 1u);
      break;
    case 0x3u: // AE/NC (CF == 0)
      EmitUbfx(E, CSM_FALSE, A64_X2, A64_X23, 0u, 1u);
      EmitLogicImmRaw(E, CSM_FALSE, 2u, 0u, 0u, 0u, A64_X2, A64_X2);
      break;
    case 0x4u: // E/Z (ZF == 1)
      EmitUbfx(E, CSM_FALSE, A64_X2, A64_X23, 6u, 1u);
      break;
    case 0x5u: // NE/NZ (ZF == 0)
      EmitUbfx(E, CSM_FALSE, A64_X2, A64_X23, 6u, 1u);
      EmitLogicImmRaw(E, CSM_FALSE, 2u, 0u, 0u, 0u, A64_X2, A64_X2);
      break;
    case 0x6u: // BE (CF == 1 || ZF == 1)
      EmitMovz(E, CSM_FALSE, A64_X4, (CSM_U16)(X86_FLAG_CF | X86_FLAG_ZF), 0);
      EmitAndReg(E, CSM_FALSE, CSM_TRUE, A64_XZR, A64_X23, A64_X4);
      EmitCset(E, CSM_FALSE, A64_X2, A64_CC_NE);
      break;
    case 0x7u: // A (CF == 0 && ZF == 0)
      EmitMovz(E, CSM_FALSE, A64_X4, (CSM_U16)(X86_FLAG_CF | X86_FLAG_ZF), 0);
      EmitAndReg(E, CSM_FALSE, CSM_TRUE, A64_XZR, A64_X23, A64_X4);
      EmitCset(E, CSM_FALSE, A64_X2, A64_CC_EQ);
      break;
    case 0x8u: // S (SF == 1)
      EmitUbfx(E, CSM_FALSE, A64_X2, A64_X23, 7u, 1u);
      break;
    case 0x9u: // NS (SF == 0)
      EmitUbfx(E, CSM_FALSE, A64_X2, A64_X23, 7u, 1u);
      EmitLogicImmRaw(E, CSM_FALSE, 2u, 0u, 0u, 0u, A64_X2, A64_X2);
      break;
    case 0xAu: // P/PE (PF == 1)
      EmitUbfx(E, CSM_FALSE, A64_X2, A64_X23, 2u, 1u);
      break;
    case 0xBu: // NP/PO (PF == 0)
      EmitUbfx(E, CSM_FALSE, A64_X2, A64_X23, 2u, 1u);
      EmitLogicImmRaw(E, CSM_FALSE, 2u, 0u, 0u, 0u, A64_X2, A64_X2);
      break;
    case 0xCu: // L (SF != OF): align OF(bit 11) >> 4 -> bit 7, XOR with SF(bit 7)
      EmitEorReg(E, CSM_FALSE, A64_X2, A64_X23, A64_X23, A64_SH_LSR, 4u);
      EmitUbfx(E, CSM_FALSE, A64_X2, A64_X2, 7u, 1u);
      break;
    case 0xDu: // GE (SF == OF)
      EmitEorReg(E, CSM_FALSE, A64_X2, A64_X23, A64_X23, A64_SH_LSR, 4u);
      EmitUbfx(E, CSM_FALSE, A64_X2, A64_X2, 7u, 1u);
      EmitLogicImmRaw(E, CSM_FALSE, 2u, 0u, 0u, 0u, A64_X2, A64_X2);
      break;
    case 0xEu: // LE (ZF == 1 || SF != OF)
      EmitEorReg(E, CSM_FALSE, A64_X2, A64_X23, A64_X23, A64_SH_LSR, 4u);
      EmitUbfx(E, CSM_FALSE, A64_X2, A64_X2, 7u, 1u);
      EmitUbfx(E, CSM_FALSE, A64_X4, A64_X23, 6u, 1u);
      EmitOrrReg(E, CSM_FALSE, A64_X2, A64_X2, A64_X4);
      break;
    case 0xFu: // G (ZF == 0 && SF == OF)
      EmitEorReg(E, CSM_FALSE, A64_X2, A64_X23, A64_X23, A64_SH_LSR, 4u);
      EmitUbfx(E, CSM_FALSE, A64_X2, A64_X2, 7u, 1u);
      EmitUbfx(E, CSM_FALSE, A64_X4, A64_X23, 6u, 1u);
      EmitOrrReg(E, CSM_FALSE, A64_X2, A64_X2, A64_X4);
      EmitLogicImmRaw(E, CSM_FALSE, 2u, 0u, 0u, 0u, A64_X2, A64_X2);
      break;
  }
}

// ---------------------------------------------------------------------------
// x86 ModRM / SIB / Effective Address Decoder & Emitter
// ---------------------------------------------------------------------------
typedef struct {
  CSM_U8   Mod;
  CSM_U8   Reg;       // Includes REX.R
  CSM_U8   Rm;        // Includes REX.B
  CSM_U8   RmLow;     // Low 3 bits of ModRM
  CSM_BOOL HasSib;
  CSM_U8   Scale;     // 0..3
  CSM_U8   Index;     // Includes REX.X (4 = no index)
  CSM_U8   Base;      // Includes REX.B
  CSM_U8   BaseLow;   // Low 3 bits of SIB
  CSM_BOOL HasBase;
  CSM_BOOL HasIndex;
  CSM_BOOL RipRel;
  CSM_BOOL HasDisp;
  CSM_S64  Disp;
} X86_MODRM;

static CSM_BOOL DecodeModRm(const CSM_U8 *Code, CSM_U32 MaxLen, CSM_U32 *Pos,
                            CSM_BOOL Is64, CSM_U8 Rex, X86_MODRM *Out) {
  CsmZeroMem(Out, sizeof(*Out));
  if (*Pos >= MaxLen) {
    return CSM_FALSE;
  }
  CSM_U8 M = Code[(*Pos)++];
  CSM_U8 RexR = (Rex & 0x04u) ? 8u : 0u;
  CSM_U8 RexX = (Rex & 0x02u) ? 8u : 0u;
  CSM_U8 RexB = (Rex & 0x01u) ? 8u : 0u;

  Out->Mod   = (CSM_U8)((M >> 6) & 3u);
  Out->Reg   = (CSM_U8)(((M >> 3) & 7u) | RexR);
  Out->RmLow = (CSM_U8)(M & 7u);
  Out->Rm    = (CSM_U8)(Out->RmLow | RexB);

  if (Out->Mod == 3u) {
    return CSM_TRUE;
  }

  if (Out->RmLow == 4u) {
    // SIB byte follows
    if (*Pos >= MaxLen) {
      return CSM_FALSE;
    }
    CSM_U8 Sib = Code[(*Pos)++];
    Out->HasSib   = CSM_TRUE;
    Out->Scale    = (CSM_U8)((Sib >> 6) & 3u);
    Out->Index    = (CSM_U8)(((Sib >> 3) & 7u) | RexX);
    Out->BaseLow  = (CSM_U8)(Sib & 7u);
    Out->Base     = (CSM_U8)(Out->BaseLow | RexB);
    Out->HasIndex = (Out->Index != 4u); // RSP cannot be index; R12 (12) CAN!
    if (Out->Mod == 0u && Out->BaseLow == 5u) {
      Out->HasBase = CSM_FALSE;
      if (*Pos + 4u > MaxLen) {
        return CSM_FALSE;
      }
      Out->HasDisp = CSM_TRUE;
      Out->Disp    = (CSM_S64)(CSM_S32)CsmReadLe32(Code + *Pos);
      *Pos += 4u;
    } else {
      Out->HasBase = CSM_TRUE;
    }
  } else if (Out->Mod == 0u && Out->RmLow == 5u) {
    if (*Pos + 4u > MaxLen) {
      return CSM_FALSE;
    }
    Out->HasDisp = CSM_TRUE;
    Out->Disp    = (CSM_S64)(CSM_S32)CsmReadLe32(Code + *Pos);
    *Pos += 4u;
    if (Is64) {
      Out->RipRel = CSM_TRUE;
    }
    return CSM_TRUE;
  } else {
    Out->HasBase = CSM_TRUE;
    Out->Base    = Out->Rm;
  }

  if (Out->Mod == 1u) {
    if (*Pos + 1u > MaxLen) {
      return CSM_FALSE;
    }
    Out->HasDisp = CSM_TRUE;
    Out->Disp    = (CSM_S64)(CSM_S8)Code[(*Pos)++];
  } else if (Out->Mod == 2u) {
    if (*Pos + 4u > MaxLen) {
      return CSM_FALSE;
    }
    Out->HasDisp = CSM_TRUE;
    Out->Disp    = (CSM_S64)(CSM_S32)CsmReadLe32(Code + *Pos);
    *Pos += 4u;
  }

  return CSM_TRUE;
}

// Compute effective/linear address into X0 (direct pinned-register folding: saves 1-2 insns/mem op!).
// AddSegBase: true for memory operands (adds FS/GS base in 64-bit mode), false for LEA.
// Clobbers: X0, X1.
static void EmitCalcEa(JIT_EMIT *E, const X86_MODRM *M, CSM_U32 AddrSize,
                       CSM_U64 NextRip, CSM_U8 SegPrefix, CSM_BOOL AddSegBase) {
  CSM_BOOL Addr64 = (AddrSize == 8u);

  if (M->RipRel) {
    CSM_U64 Target = NextRip + (CSM_U64)M->Disp;
    if (!Addr64) {
      Target &= 0xFFFFFFFFULL;
    }
    EmitMovImm64(E, A64_X0, Target);
  } else {
    CSM_BOOL HasVal   = CSM_FALSE;
    CSM_U32  BaseSrc  = A64_X0;
    CSM_BOOL Deferred = CSM_FALSE;

    if (M->HasBase) {
      if (M->Base < JitNumPinnedGprs(E)) {
        BaseSrc  = kPinnedGpr[M->Base];
        Deferred = CSM_TRUE;
      } else {
        EmitLoadGpr(E, A64_X0, M->Base, Addr64 ? 8u : 4u, CSM_TRUE);
      }
      HasVal = CSM_TRUE;
    }

    if (M->HasIndex) {
      CSM_U32 IdxSrc;
      if (M->Index < JitNumPinnedGprs(E)) {
        IdxSrc = kPinnedGpr[M->Index];
      } else {
        EmitLoadGpr(E, A64_X1, M->Index, Addr64 ? 8u : 4u, CSM_TRUE);
        IdxSrc = A64_X1;
      }
      if (!HasVal) {
        if (M->Scale == 0u) {
          EmitMovReg(E, Addr64, A64_X0, IdxSrc);
        } else {
          EmitLslImm(E, Addr64, A64_X0, IdxSrc, M->Scale);
        }
        HasVal   = CSM_TRUE;
        Deferred = CSM_FALSE;
      } else {
        EmitAddReg(E, Addr64, CSM_FALSE, A64_X0, BaseSrc, IdxSrc, A64_SH_LSL, M->Scale);
        BaseSrc  = A64_X0;
        Deferred = CSM_FALSE;
      }
    }

    if (!HasVal) {
      CSM_U64 D = (CSM_U64)M->Disp;
      if (!Addr64) {
        D &= 0xFFFFFFFFULL;
      }
      EmitMovImm64(E, A64_X0, D);
    } else if (M->HasDisp && M->Disp != 0) {
      if (M->Disp > 0 && M->Disp <= 0xFFF) {
        EmitAddImm12(E, Addr64, CSM_FALSE, A64_X0, BaseSrc, (CSM_U32)M->Disp, CSM_FALSE);
      } else if (M->Disp < 0 && -M->Disp <= 0xFFF) {
        EmitSubImm12(E, Addr64, CSM_FALSE, A64_X0, BaseSrc, (CSM_U32)(-M->Disp), CSM_FALSE);
      } else {
        EmitMovImm64(E, A64_X1, Addr64 ? (CSM_U64)M->Disp : ((CSM_U64)M->Disp & 0xFFFFFFFFULL));
        EmitAddReg(E, Addr64, CSM_FALSE, A64_X0, BaseSrc, A64_X1, A64_SH_LSL, 0);
      }
      Deferred = CSM_FALSE;
    } else if (Deferred) {
      EmitMovReg(E, Addr64, A64_X0, BaseSrc);
    }
  }

  // Apply FS:/GS: segment base in 64-bit mode (non-LEA memory accesses)
  if (AddSegBase && E->Is64 && (SegPrefix == 0x64u || SegPrefix == 0x65u)) {
    CSM_U32 SegIdx = (SegPrefix == 0x64u) ? (CSM_U32)X86_SEG_FS : (CSM_U32)X86_SEG_GS;
    CSM_U32 SegBaseOff = (CSM_U32)(CSM_OFFSETOF(CSM_CPU_STATE, Seg) +
                                   SegIdx * sizeof(CSM_SEG) +
                                   CSM_OFFSETOF(CSM_SEG, Base));
    EmitLdrX(E, A64_X1, A64_X19, SegBaseOff);
    EmitAddReg(E, CSM_TRUE, CSM_FALSE, A64_X0, A64_X0, A64_X1, A64_SH_LSL, 0);
  }
}

// Combined EA + TLB/HW-MMU fast path with 1-entry intra-block X5 CSE & HW-MMU folding!
static void EmitCalcEaTlb(JIT_EMIT *E, const X86_MODRM *M, CSM_U32 AddrSize,
                          CSM_U64 NextRip, CSM_U8 SegPrefix, CSM_U32 Size, CSM_BOOL IsWrite) {
  CSM_BOOL Addr64    = (AddrSize == 8u);
  CSM_S64  NormDisp  = M->HasDisp ? M->Disp : 0;
  CSM_U64  RipTarget = 0ULL;
  if (M->RipRel) {
    RipTarget = NextRip + (CSM_U64)M->Disp;
    if (!Addr64) RipTarget &= 0xFFFFFFFFULL;
  }

  // Intra-block X5 CSE hit (exact EA OR same-base small-delta struct/stack offset!)
  if (E->MemCache.Valid &&
      E->MemCache.AddrSize == (CSM_U8)AddrSize &&
      E->MemCache.SegPrefix == SegPrefix &&
      (E->HwMmuActive || E->MemCache.IsWrite || !IsWrite)) {
    CSM_BOOL ExactMatch = CSM_FALSE;
    CSM_BOOL BaseMatch  = CSM_FALSE;
    if (M->RipRel && E->MemCache.RipRel) {
      ExactMatch = (E->MemCache.RipTarget == RipTarget);
    } else if (!M->RipRel && !E->MemCache.RipRel &&
               E->MemCache.HasBase == M->HasBase &&
               E->MemCache.HasIndex == M->HasIndex &&
               (!M->HasBase || E->MemCache.Base == M->Base) &&
               (!M->HasIndex || (E->MemCache.Index == M->Index && E->MemCache.Scale == M->Scale))) {
      BaseMatch  = CSM_TRUE;
      ExactMatch = (E->MemCache.Disp == NormDisp);
    }
    if (ExactMatch && E->MemCache.Size >= (CSM_U8)Size) {
      if (IsWrite) {
        E->MemCache.HasStoreVal = CSM_FALSE;
      }
      return;
    }
    if (BaseMatch && Size <= 16u) {
      CSM_S64 Delta = NormDisp - E->MemCache.Disp;
      if (Delta > 0 && Delta <= 256) {
        CSM_U32 D = (CSM_U32)Delta;
        if (E->HwMmuActive) {
          if (!E->Is64) {
            EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X5, A64_X5, D, CSM_FALSE);
            E->MemCache.Disp        = NormDisp;
            E->MemCache.Size        = (CSM_U8)Size;
            E->MemCache.IsWrite     = IsWrite;
            E->MemCache.HasStoreVal = CSM_FALSE;
            return;
          } else if (!E->Cpl3) {
            EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X5, A64_X5, D, CSM_FALSE);
            EmitBailIfBitZero(E, A64_X5, 63u);
            E->MemCache.Disp        = NormDisp;
            E->MemCache.Size        = (CSM_U8)Size;
            E->MemCache.IsWrite     = IsWrite;
            E->MemCache.HasStoreVal = CSM_FALSE;
            return;
          }
        } else {
          // SoftTLB fast same-page offset delta (4 ALU insns, zero TLB memory load!):
          // Since HostPtr & 0xFFF == GuestVA & 0xFFF, ((X5 & 0xFFF) <= 4096 - D - Size)
          // guarantees identical 4 KiB page, no 32-bit wrap, and no canonical boundary crossing!
          CSM_U32 MaxOff = 4096u - D - Size;
          EmitLogicImmRaw(E, CSM_TRUE, 0u, 1u, 0u, 11u, A64_X1, A64_X5); // X1 = X5 & 0xFFF
          EmitCmpImm12(E, CSM_TRUE, A64_X1, MaxOff);
          CSM_U32 BrFast = E->Pos;
          EmitBCondRel(E, A64_CC_LS, 0);
          EmitCalcEa(E, M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
          EmitTlbLookup(E, Size, IsWrite);
          CSM_U32 BrDone = E->Pos;
          EmitBRel(E, 0);
          PatchBranchTo(E, BrFast, FIX_BCOND, E->Pos);
          EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X5, A64_X5, D, CSM_FALSE);
          PatchBranchTo(E, BrDone, FIX_B, E->Pos);
          E->MemCache.Valid       = CSM_TRUE;
          E->MemCache.Disp        = NormDisp;
          E->MemCache.Size        = (CSM_U8)Size;
          E->MemCache.IsWrite     = IsWrite;
          E->MemCache.HasStoreVal = CSM_FALSE;
          return;
        }
      } else if (Delta < 0 && -Delta <= 256 && Size <= (CSM_U32)(-Delta)) {
        CSM_U32 AbsD = (CSM_U32)(-Delta);
        if (!E->HwMmuActive) {
          // SoftTLB fast same-page negative delta (stack locals [rbp-8], [rbp-16], [rbp-24]!):
          // If (X5 & 0xFFF) >= AbsD and Size <= AbsD, new [off-AbsD .. off-AbsD+Size-1] stays in [0..4095]!
          EmitLogicImmRaw(E, CSM_TRUE, 0u, 1u, 0u, 11u, A64_X1, A64_X5);
          EmitCmpImm12(E, CSM_TRUE, A64_X1, AbsD);
          CSM_U32 BrFast = E->Pos;
          EmitBCondRel(E, A64_CC_HS, 0);
          EmitCalcEa(E, M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
          EmitTlbLookup(E, Size, IsWrite);
          CSM_U32 BrDone = E->Pos;
          EmitBRel(E, 0);
          PatchBranchTo(E, BrFast, FIX_BCOND, E->Pos);
          EmitSubImm12(E, CSM_TRUE, CSM_FALSE, A64_X5, A64_X5, AbsD, CSM_FALSE);
          PatchBranchTo(E, BrDone, FIX_B, E->Pos);
          E->MemCache.Valid       = CSM_TRUE;
          E->MemCache.Disp        = NormDisp;
          E->MemCache.Size        = (CSM_U8)Size;
          E->MemCache.IsWrite     = IsWrite;
          E->MemCache.HasStoreVal = CSM_FALSE;
          return;
        }
      }
    }
  }

  E->MemCache.Valid       = CSM_FALSE;
  E->MemCache.HasStoreVal = CSM_FALSE;
  CSM_BOOL FastDone = CSM_FALSE;

  if (!(E->Is64 && (SegPrefix == 0x64u || SegPrefix == 0x65u))) {
    if (E->HwMmuActive && M->RipRel) {
      CSM_BOOL Ok = !E->Is64 ||
                    (((CSM_U64)((CSM_S64)(RipTarget << 16) >> 16) == RipTarget) &&
                     (!E->Cpl3 || (RipTarget >> 47) == 0ULL));
      if (Ok) {
        // Compile-time folded TTBR1 ShadowVa: zero ADD X5, X0, X21 and zero TBZ/CBNZ branch!
        EmitMovImm64(E, A64_X5, RipTarget + 0xFFFF800000000000ULL);
        FastDone = CSM_TRUE;
      }
    } else if (M->HasBase && !M->HasIndex && NormDisp == 0 &&
               Addr64 && E->Is64 && M->Base < JitNumPinnedGprs(E)) {
      // Zero-copy [PinBase]: feeds Pin directly into HW MMU OR SoftTLB without MOV X0, Pin!
      EmitTlbLookupReg(E, kPinnedGpr[M->Base], Size, IsWrite);
      FastDone = CSM_TRUE;
    }
  }

  if (!FastDone) {
    EmitCalcEa(E, M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
    EmitTlbLookup(E, Size, IsWrite);
  }

  E->MemCache.Valid       = CSM_TRUE;
  E->MemCache.IsWrite     = IsWrite;
  E->MemCache.RipRel      = M->RipRel;
  E->MemCache.HasBase     = M->HasBase;
  E->MemCache.HasIndex    = M->HasIndex;
  E->MemCache.HasStoreVal = CSM_FALSE;
  E->MemCache.Base        = M->Base;
  E->MemCache.Index       = M->Index;
  E->MemCache.Scale       = M->Scale;
  E->MemCache.SegPrefix   = SegPrefix;
  E->MemCache.AddrSize    = (CSM_U8)AddrSize;
  E->MemCache.Size        = (CSM_U8)Size;
  E->MemCache.RipTarget   = RipTarget;
  E->MemCache.Disp        = NormDisp;
}

// Intra-block x86 TSO store-to-load forwarding (Intel SDM Vol 3A §8.2.3.5):
// If an immediately prior RAM store in this block stored a still-live pinned GPR to this exact EA,
// forward that register directly in 0 cycles without re-loading from memory or re-checking TLB!
static CSM_BOOL JitTryGetMemCacheStoreVal(const JIT_EMIT *E, const X86_MODRM *M, CSM_U32 AddrSize,
                                          CSM_U64 NextRip, CSM_U8 SegPrefix, CSM_U32 Size,
                                          CSM_U32 *ValRegOut) {
  if (!E->MemCache.Valid || !E->MemCache.HasStoreVal || !E->MemCache.IsWrite ||
      (Size != 4u && Size != 8u) || (CSM_U32)E->MemCache.StoreSize < Size ||
      E->MemCache.AddrSize != (CSM_U8)AddrSize ||
      E->MemCache.SegPrefix != SegPrefix) {
    return CSM_FALSE;
  }
  CSM_S64 NormDisp = M->HasDisp ? M->Disp : 0;
  if (M->RipRel && E->MemCache.RipRel) {
    CSM_U64 RipTarget = NextRip + (CSM_U64)M->Disp;
    if (AddrSize != 8u) RipTarget &= 0xFFFFFFFFULL;
    if (E->MemCache.RipTarget != RipTarget) return CSM_FALSE;
  } else if (!M->RipRel && !E->MemCache.RipRel &&
             E->MemCache.HasBase == M->HasBase &&
             E->MemCache.HasIndex == M->HasIndex &&
             (!M->HasBase || E->MemCache.Base == M->Base) &&
             (!M->HasIndex || (E->MemCache.Index == M->Index && E->MemCache.Scale == M->Scale)) &&
             E->MemCache.Disp == NormDisp) {
    // Exact EA match!
  } else {
    return CSM_FALSE;
  }
  *ValRegOut = E->MemCache.StoreValReg;
  return CSM_TRUE;
}

// ---------------------------------------------------------------------------
// Single x86 Instruction Translator
// ---------------------------------------------------------------------------
typedef enum {
  JIT_INSN_UNSUP = 0,  // Unsupported or incomplete — terminate block BEFORE this insn
  JIT_INSN_CONT  = 1,  // Translated — continue translating next insn
  JIT_INSN_TERM  = 2   // Translated — block terminates AFTER this insn (branch/call/ret)
} JIT_INSN_STATUS;

static inline CSM_U32 ResolveOpSize(CSM_BOOL Is64, CSM_U8 Rex, CSM_BOOL Has66) {
  if (Is64 && (Rex & 0x08u)) {
    return 8u;
  }
  if (Has66) {
    return 2u;
  }
  return 4u;
}

static inline CSM_U64 MaskRip(CSM_BOOL Is64, CSM_U64 Rip) {
  return Is64 ? Rip : (Rip & 0xFFFFFFFFULL);
}

// Emit 64-bit canonical address check on Reg; bails before commit if non-canonical.
// Clobbers X1.
static void EmitCheckCanonical64(JIT_EMIT *E, CSM_U32 AddrReg) {
  // ASR X1, AddrReg, #47 -> 0 or -1 iff bits[63:47] are all identical
  EmitAsrImm(E, CSM_TRUE, A64_X1, AddrReg, 47u);
  EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X1, A64_X1, 1u, CSM_FALSE);
  EmitCmpImm12(E, CSM_TRUE, A64_X1, 1u);
  EmitBailIfCond(E, A64_CC_HI);
}

// Helper for PUSH value already in SrcA64 (64-bit in CS64, 32-bit in CS32).
// Fault-atomic: checks TlbWrite BEFORE mutating pinned RSP (X28)!
static void EmitPushReg(JIT_EMIT *E, CSM_U32 SrcA64) {
  CSM_U32 StackSize = E->Is64 ? 8u : 4u;
  JitBeforeWriteA64Reg(E, A64_X28);
  if (E->Is64) {
    EmitSubImm12(E, CSM_TRUE, CSM_FALSE, A64_X0, A64_X28, 8u, CSM_FALSE);
  } else {
    EmitSubImm12(E, CSM_FALSE, CSM_FALSE, A64_X0, A64_X28, 4u, CSM_FALSE);
  }
  EmitTlbLookup(E, StackSize, CSM_TRUE);
  EmitHostStore(E, SrcA64, StackSize);
  EmitMovReg(E, CSM_TRUE, A64_X28, A64_X0);
}

static inline void EmitPushX3(JIT_EMIT *E) {
  EmitPushReg(E, A64_X3);
}

static JIT_INSN_STATUS JitTranslateOne(JIT_EMIT *E, const CSM_U8 *Code, CSM_U32 PageRem,
                                       CSM_U64 CurRip, CSM_U32 InsnsDone, CSM_U32 *InsnLenOut) {
  CSM_BOOL PrevZeroedEdx = E->JustZeroedEdx;
  E->JustZeroedEdx       = CSM_FALSE;

  // Respect both x86 15-byte max instruction length and 4 KiB page boundary
  CSM_U32 MaxLen = PageRem < 15u ? PageRem : 15u;
  if (MaxLen == 0u) {
    return JIT_INSN_UNSUP;
  }

  CSM_U32  Pos       = 0u;
  CSM_BOOL Has66     = CSM_FALSE;
  CSM_BOOL Has67     = CSM_FALSE;
  CSM_BOOL HasLock   = CSM_FALSE;
  CSM_U8   RepPrefix = 0u;
  CSM_U8   SegPrefix = 0u;
  CSM_U8   Rex       = 0u;
  CSM_BOOL HasRex    = CSM_FALSE;

  // Parse legacy prefixes and REX (in 64-bit mode, REX must immediately precede opcode)
  while (Pos < MaxLen) {
    CSM_U8 B = Code[Pos];
    if (B == 0x66u) { Has66 = CSM_TRUE; HasRex = CSM_FALSE; Rex = 0; Pos++; continue; }
    if (B == 0x67u) { Has67 = CSM_TRUE; HasRex = CSM_FALSE; Rex = 0; Pos++; continue; }
    if (B == 0xF0u) { HasLock = CSM_TRUE; HasRex = CSM_FALSE; Rex = 0; Pos++; continue; }
    if (B == 0xF2u || B == 0xF3u) { RepPrefix = B; HasRex = CSM_FALSE; Rex = 0; Pos++; continue; }
    if (B == 0x26u || B == 0x2Eu || B == 0x36u || B == 0x3Eu || B == 0x64u || B == 0x65u) {
      SegPrefix = B;
      HasRex = CSM_FALSE;
      Rex = 0;
      Pos++;
      continue;
    }
    if (E->Is64 && B >= 0x40u && B <= 0x4Fu) {
      Rex = B;
      HasRex = CSM_TRUE;
      Pos++;
      continue;
    }
    break;
  }

  if (Pos >= MaxLen) {
    return JIT_INSN_UNSUP;
  }

  // In 32-bit mode, bail on 16-bit addressing (0x67) or FS:/GS: (may have non-flat limits)
  if (!E->Is64 && (Has67 || SegPrefix == 0x64u || SegPrefix == 0x65u)) {
    return JIT_INSN_UNSUP;
  }

  CSM_U32 AddrSize = E->Is64 ? (Has67 ? 4u : 8u) : 4u;
  CSM_U8  Op       = Code[Pos++];

  // Only allow F2/F3 prefixes on PAUSE, REP RET, 0F SSE/SSE2, and REP string ops
  if (RepPrefix != 0u) {
    CSM_BOOL RepOk =
        (Op == 0x0Fu) ||
        (RepPrefix == 0xF3u && (Op == 0x90u || Op == 0xC3u ||
                                Op == 0xA4u || Op == 0xA5u || Op == 0xAAu || Op == 0xABu ||
                                Op == 0xA6u || Op == 0xA7u || Op == 0xAEu || Op == 0xAFu)) ||
        (RepPrefix == 0xF2u && (Op == 0xA6u || Op == 0xA7u || Op == 0xAEu || Op == 0xAFu));
    if (!RepOk || HasLock) {
      return JIT_INSN_UNSUP;
    }
  }

  // Prepare bail-out tracking for this instruction
  E->CurInsnRip   = CurRip;
  E->CurInsnsDone = InsnsDone;
  E->CurBailIdx   = 0xFFFFFFFFu;

  // =========================================================================
  // 2-Byte Opcodes (0x0F ...)
  // =========================================================================
  if (Op == 0x0Fu) {
    if (Pos >= MaxLen) {
      return JIT_INSN_UNSUP;
    }
    CSM_U8 Op2 = Code[Pos++];

    // --- Hot SSE / SSE2 (gated on E->SseReady for exact #NM, native NEON + FPCR.AH|NEP!) ---
    if (E->SseReady && !HasLock) {
      CSM_U32 XmmBase = (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Xmm);

      // MOVUPS/MOVUPD (0F 10/11), MOVSS (F3 0F 10/11), MOVSD (F2 0F 10/11),
      // MOVAPS/MOVAPD (0F 28/29), MOVDQA (66 0F 6F/7F), MOVDQU (F3 0F 6F/7F), MOVNTDQ (66 0F E7)
      CSM_BOOL IsMov128 =
          ((Op2 == 0x10u || Op2 == 0x11u) && RepPrefix == 0u) ||
          ((Op2 == 0x28u || Op2 == 0x29u) && RepPrefix == 0u) ||
          ((Op2 == 0x6Fu || Op2 == 0x7Fu) && (Has66 || RepPrefix == 0xF3u) && RepPrefix != 0xF2u) ||
          (Op2 == 0xE7u && Has66 && RepPrefix == 0u);
      if (IsMov128) {
        X86_MODRM M;
        if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M) || (Op2 == 0xE7u && M.Mod == 3u)) {
          return JIT_INSN_UNSUP;
        }
        CSM_BOOL IsStore   = (Op2 == 0x11u || Op2 == 0x29u || Op2 == 0x7Fu || Op2 == 0xE7u);
        CSM_BOOL NeedAlign = (Op2 == 0x28u || Op2 == 0x29u || Op2 == 0xE7u ||
                              ((Op2 == 0x6Fu || Op2 == 0x7Fu) && Has66 && RepPrefix == 0u));
        CSM_U64  NextRip   = MaskRip(E->Is64, CurRip + Pos);

        if (M.Mod == 3u) {
          CSM_U32 SrcX = IsStore ? (CSM_U32)M.Reg : (CSM_U32)M.Rm;
          CSM_U32 DstX = IsStore ? (CSM_U32)M.Rm  : (CSM_U32)M.Reg;
          if (SrcX < JIT_NUM_PINNED_XMMS && DstX < JIT_NUM_PINNED_XMMS) {
            EmitMovVec16B(E, JIT_XMM_VBASE + DstX, JIT_XMM_VBASE + SrcX);
          } else {
            EmitLoadXmmQ(E, 0u, SrcX);
            EmitStoreXmmQ(E, 0u, DstX);
          }
        } else {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, 16u, IsStore);
          if (NeedAlign) {
            EmitBailIfUnaligned(E, A64_X5, 16u);
          }
          if (IsStore) {
            CSM_U32 SrcV = ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) ? (JIT_XMM_VBASE + (CSM_U32)M.Reg) : 0u;
            if (SrcV == 0u) EmitLoadXmmQ(E, 0u, M.Reg);
            if (!E->TsoActive) EmitDmbIshSt(E);
            EmitStrQ(E, SrcV, A64_X5, 0u);
          } else {
            CSM_U32 DstV = ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) ? (JIT_XMM_VBASE + (CSM_U32)M.Reg) : 0u;
            EmitLdrQ(E, DstV, A64_X5, 0u);
            if (!E->TsoActive) EmitDmbIshLd(E);
            if (DstV == 0u) EmitStoreXmmQ(E, 0u, M.Reg);
          }
        }
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }

      // MOVSS (F3 0F 10/11) and MOVSD (F2 0F 10/11)
      if ((Op2 == 0x10u || Op2 == 0x11u) && (RepPrefix == 0xF3u || RepPrefix == 0xF2u)) {
        X86_MODRM M;
        if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
          return JIT_INSN_UNSUP;
        }
        CSM_BOOL IsDouble = (RepPrefix == 0xF2u);
        CSM_BOOL IsStore  = (Op2 == 0x11u);
        CSM_U32  Size     = IsDouble ? 8u : 4u;
        CSM_U64  NextRip  = MaskRip(E->Is64, CurRip + Pos);

        if (M.Mod == 3u) {
          // Reg-to-reg MOVSS/MOVSD preserves upper bits of destination XMM!
          CSM_U32 SrcX = IsStore ? (CSM_U32)M.Reg : (CSM_U32)M.Rm;
          CSM_U32 DstX = IsStore ? (CSM_U32)M.Rm  : (CSM_U32)M.Reg;
          if (SrcX < JIT_NUM_PINNED_XMMS && DstX < JIT_NUM_PINNED_XMMS) {
            EmitInsVecLane0(E, IsDouble, JIT_XMM_VBASE + DstX, JIT_XMM_VBASE + SrcX);
          } else {
            EmitLoadXmmScalar(E, IsDouble, 0u, SrcX);
            EmitStoreXmmScalar(E, IsDouble, 0u, DstX);
          }
        } else {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, IsStore);
          if (IsStore) {
            CSM_U32 SrcV = ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) ? (JIT_XMM_VBASE + (CSM_U32)M.Reg) : 0u;
            if (SrcV == 0u) EmitLoadXmmScalar(E, IsDouble, 0u, M.Reg);
            if (!E->TsoActive) EmitDmbIshSt(E);
            if (IsDouble) EmitStrD(E, SrcV, A64_X5, 0u);
            else          EmitStrS(E, SrcV, A64_X5, 0u);
          } else {
            // Mem-to-reg MOVSS/MOVSD zeros upper lanes (AArch64 LDR S/D zeros upper bits of Q!)
            CSM_U32 DstV = ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) ? (JIT_XMM_VBASE + (CSM_U32)M.Reg) : 0u;
            if (IsDouble) EmitLdrD(E, DstV, A64_X5, 0u);
            else          EmitLdrS(E, DstV, A64_X5, 0u);
            if (!E->TsoActive) EmitDmbIshLd(E);
            if (DstV == 0u) EmitStoreXmmQ(E, 0u, M.Reg);
          }
        }
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }

      // 66 0F 6E (MOVD/MOVQ xmm, r/m32/64) and 66 0F 7E (MOVD/MOVQ r/m32/64, xmm)
      if ((Op2 == 0x6Eu || Op2 == 0x7Eu) && Has66 && RepPrefix == 0u) {
        X86_MODRM M;
        if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
          return JIT_INSN_UNSUP;
        }
        CSM_U32 Size    = (E->Is64 && (Rex & 0x08u)) ? 8u : 4u;
        CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
        CSM_U32 RegOff  = XmmBase + (CSM_U32)M.Reg * 16u;

        if (Op2 == 0x6Eu) {
          if (M.Mod == 3u) {
            EmitLoadGpr(E, A64_X3, M.Rm, Size, HasRex);
          } else {
            EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, CSM_FALSE);
            EmitHostLoad(E, A64_X3, Size);
          }
          if ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) {
            // FMOV D/S, X/W automatically zeros all upper bits of the 128-bit V register!
            EmitFmovFpFromGpr(E, Size == 8u, JIT_XMM_VBASE + (CSM_U32)M.Reg, A64_X3);
          } else {
            if (Size == 4u) EmitMovReg(E, CSM_FALSE, A64_X3, A64_X3);
            EmitStrX(E, A64_X3, A64_X19, RegOff);
            EmitStrX(E, A64_XZR, A64_X19, RegOff + 8u);
          }
        } else {
          if (M.Mod == 3u) {
            if ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) {
              EmitFmovGprFromFp(E, Size == 8u, A64_X3, JIT_XMM_VBASE + (CSM_U32)M.Reg);
            } else if (Size == 8u) {
              EmitLdrX(E, A64_X3, A64_X19, RegOff);
            } else {
              EmitLdrW(E, A64_X3, A64_X19, RegOff);
            }
            EmitStoreGpr(E, A64_X3, M.Rm, Size, HasRex);
          } else {
            EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, CSM_TRUE);
            if ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) {
              EmitFmovGprFromFp(E, Size == 8u, A64_X3, JIT_XMM_VBASE + (CSM_U32)M.Reg);
            } else if (Size == 8u) {
              EmitLdrX(E, A64_X3, A64_X19, RegOff);
            } else {
              EmitLdrW(E, A64_X3, A64_X19, RegOff);
            }
            EmitHostStore(E, A64_X3, Size);
          }
        }
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }

      // 0F 57 (XORPS/XORPD), 66 0F EF (PXOR), 66 0F EB (POR), 66 0F DB (PAND), 66 0F DF (PANDN)
      if ((Op2 == 0x57u && RepPrefix == 0u) ||
          ((Op2 == 0xEFu || Op2 == 0xEBu || Op2 == 0xDBu || Op2 == 0xDFu) && Has66 && RepPrefix == 0u)) {
        X86_MODRM M;
        if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
          return JIT_INSN_UNSUP;
        }
        CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
        CSM_U32 DstV    = ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) ? (JIT_XMM_VBASE + (CSM_U32)M.Reg) : 0u;
        CSM_U32 SrcV    = 1u;
        if (M.Mod == 3u) {
          if ((CSM_U32)M.Rm < JIT_NUM_PINNED_XMMS) {
            SrcV = JIT_XMM_VBASE + (CSM_U32)M.Rm;
          } else {
            EmitLoadXmmQ(E, 1u, M.Rm);
          }
        } else {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, 16u, CSM_FALSE);
          EmitBailIfUnaligned(E, A64_X5, 16u);
          EmitLdrQ(E, 1u, A64_X5, 0u);
          if (!E->TsoActive) EmitDmbIshLd(E);
        }
        if (DstV == 0u) EmitLoadXmmQ(E, 0u, M.Reg);
        if (Op2 == 0x57u || Op2 == 0xEFu) {
          EmitVecBitOp(E, 0x6E201C00u, DstV, DstV, SrcV); // EOR
        } else if (Op2 == 0xEBu) {
          EmitVecBitOp(E, 0x4EA01C00u, DstV, DstV, SrcV); // ORR
        } else if (Op2 == 0xDBu) {
          EmitVecBitOp(E, 0x4E201C00u, DstV, DstV, SrcV); // AND
        } else {
          EmitVecBitOp(E, 0x4E601C00u, DstV, SrcV, DstV); // BIC (~dst & src)
        }
        if (DstV == 0u) EmitStoreXmmQ(E, 0u, M.Reg);
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }

      // F3/F2 0F 58/59/5C/5E : ADD/MUL/SUB/DIV SS/SD
      if ((RepPrefix == 0xF3u || RepPrefix == 0xF2u) &&
          (Op2 == 0x58u || Op2 == 0x59u || Op2 == 0x5Cu || Op2 == 0x5Eu)) {
        X86_MODRM M;
        if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
          return JIT_INSN_UNSUP;
        }
        CSM_BOOL IsDouble = (RepPrefix == 0xF2u);
        CSM_U32  Size     = IsDouble ? 8u : 4u;
        CSM_U64  NextRip  = MaskRip(E->Is64, CurRip + Pos);
        CSM_U32  SrcV     = 1u;
        if (M.Mod == 3u) {
          if ((CSM_U32)M.Rm < JIT_NUM_PINNED_XMMS) SrcV = JIT_XMM_VBASE + (CSM_U32)M.Rm;
          else EmitLoadXmmScalar(E, IsDouble, 1u, M.Rm);
        } else {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, CSM_FALSE);
          if (IsDouble) EmitLdrD(E, 1u, A64_X5, 0u);
          else          EmitLdrS(E, 1u, A64_X5, 0u);
          if (!E->TsoActive) EmitDmbIshLd(E);
        }
        CSM_U32 RegV = ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) ? (JIT_XMM_VBASE + (CSM_U32)M.Reg) : 0u;
        if (RegV == 0u) EmitLoadXmmScalar(E, IsDouble, 0u, M.Reg);
        CSM_U32 FpWord = (Op2 == 0x58u) ? 0x1E202800u : // FADD
                         (Op2 == 0x59u) ? 0x1E200800u : // FMUL
                         (Op2 == 0x5Cu) ? 0x1E203800u : // FSUB
                                          0x1E201800u;  // FDIV
        // Compute into V0 then insert lane 0 into RegV (preserves upper bits cleanly even without FPCR.NEP!)
        EmitFpScalarOp(E, IsDouble, FpWord, 0u, RegV, SrcV);
        EmitStoreXmmScalar(E, IsDouble, 0u, M.Reg);
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }

      // 0F 58/59/5C/5E (ADD/MUL/SUB/DIV PS) & 66 0F 58/59/5C/5E (ADD/MUL/SUB/DIV PD)
      if (RepPrefix == 0u &&
          (Op2 == 0x58u || Op2 == 0x59u || Op2 == 0x5Cu || Op2 == 0x5Eu)) {
        X86_MODRM M;
        if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
          return JIT_INSN_UNSUP;
        }
        CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
        CSM_U32 DstV    = ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) ? (JIT_XMM_VBASE + (CSM_U32)M.Reg) : 0u;
        CSM_U32 SrcV    = 1u;
        if (M.Mod == 3u) {
          if ((CSM_U32)M.Rm < JIT_NUM_PINNED_XMMS) SrcV = JIT_XMM_VBASE + (CSM_U32)M.Rm;
          else EmitLoadXmmQ(E, 1u, M.Rm);
        } else {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, 16u, CSM_FALSE);
          EmitBailIfUnaligned(E, A64_X5, 16u);
          EmitLdrQ(E, 1u, A64_X5, 0u);
          if (!E->TsoActive) EmitDmbIshLd(E);
        }
        if (DstV == 0u) EmitLoadXmmQ(E, 0u, M.Reg);
        CSM_U32 VecBase;
        if (Has66) {
          VecBase = (Op2 == 0x58u) ? 0x4E60D400u : // FADD.2D
                    (Op2 == 0x59u) ? 0x6E60DC00u : // FMUL.2D
                    (Op2 == 0x5Cu) ? 0x4EE0D400u : // FSUB.2D
                                     0x6E60FC00u;  // FDIV.2D
        } else {
          VecBase = (Op2 == 0x58u) ? 0x4E20D400u : // FADD.4S
                    (Op2 == 0x59u) ? 0x6E20DC00u : // FMUL.4S
                    (Op2 == 0x5Cu) ? 0x4EA0D400u : // FSUB.4S
                                     0x6E20FC00u;  // FDIV.4S
        }
        EmitVecBitOp(E, VecBase, DstV, DstV, SrcV);
        if (DstV == 0u) EmitStoreXmmQ(E, 0u, M.Reg);
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }

      // 0F 54 (ANDPS/PD), 0F 55 (ANDNPS/PD), 0F 56 (ORPS/PD)
      if (RepPrefix == 0u && (Op2 == 0x54u || Op2 == 0x55u || Op2 == 0x56u)) {
        X86_MODRM M;
        if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
          return JIT_INSN_UNSUP;
        }
        CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
        CSM_U32 DstV    = ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) ? (JIT_XMM_VBASE + (CSM_U32)M.Reg) : 0u;
        CSM_U32 SrcV    = 1u;
        if (M.Mod == 3u) {
          if ((CSM_U32)M.Rm < JIT_NUM_PINNED_XMMS) SrcV = JIT_XMM_VBASE + (CSM_U32)M.Rm;
          else EmitLoadXmmQ(E, 1u, M.Rm);
        } else {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, 16u, CSM_FALSE);
          EmitBailIfUnaligned(E, A64_X5, 16u);
          EmitLdrQ(E, 1u, A64_X5, 0u);
          if (!E->TsoActive) EmitDmbIshLd(E);
        }
        if (DstV == 0u) EmitLoadXmmQ(E, 0u, M.Reg);
        if (Op2 == 0x54u)      EmitVecBitOp(E, 0x4E201C00u, DstV, DstV, SrcV); // AND
        else if (Op2 == 0x55u) EmitVecBitOp(E, 0x4E601C00u, DstV, SrcV, DstV); // BIC (~dst & src)
        else                   EmitVecBitOp(E, 0x4EA01C00u, DstV, DstV, SrcV); // ORR
        if (DstV == 0u) EmitStoreXmmQ(E, 0u, M.Reg);
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }

      // F3/F2 0F 51 : SQRTSS / SQRTSD
      if ((RepPrefix == 0xF3u || RepPrefix == 0xF2u) && Op2 == 0x51u) {
        X86_MODRM M;
        if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
          return JIT_INSN_UNSUP;
        }
        CSM_BOOL IsDouble = (RepPrefix == 0xF2u);
        CSM_U32  Size     = IsDouble ? 8u : 4u;
        CSM_U64  NextRip  = MaskRip(E->Is64, CurRip + Pos);
        CSM_U32  SrcV     = 1u;
        if (M.Mod == 3u) {
          if ((CSM_U32)M.Rm < JIT_NUM_PINNED_XMMS) SrcV = JIT_XMM_VBASE + (CSM_U32)M.Rm;
          else EmitLoadXmmScalar(E, IsDouble, 1u, M.Rm);
        } else {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, CSM_FALSE);
          if (IsDouble) EmitLdrD(E, 1u, A64_X5, 0u);
          else          EmitLdrS(E, 1u, A64_X5, 0u);
          if (!E->TsoActive) EmitDmbIshLd(E);
        }
        EmitWord(E, (IsDouble ? 0x1E61C000u : 0x1E21C000u) | ((SrcV & 31u) << 5)); // FSQRT D0/S0, SrcV
        EmitStoreXmmScalar(E, IsDouble, 0u, M.Reg);
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }

      // F3 0F 7E (MOVQ xmm, xmm/m64) & 66 0F D6 (MOVQ xmm/m64, xmm)
      if ((Op2 == 0x7Eu && RepPrefix == 0xF3u) || (Op2 == 0xD6u && Has66 && RepPrefix == 0u)) {
        X86_MODRM M;
        if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
          return JIT_INSN_UNSUP;
        }
        CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
        if (Op2 == 0x7Eu) {
          CSM_U32 DstV = ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) ? (JIT_XMM_VBASE + (CSM_U32)M.Reg) : 0u;
          if (M.Mod == 3u) {
            if ((CSM_U32)M.Rm < JIT_NUM_PINNED_XMMS) {
              // FMOV Dd, Dn copies low 64 bits and zeros upper 64 bits of 128-bit Vd!
              EmitWord(E, 0x1E604000u | (((JIT_XMM_VBASE + (CSM_U32)M.Rm) & 31u) << 5) | (DstV & 31u));
            } else {
              EmitLdrD(E, DstV, A64_X19, XmmBase + (CSM_U32)M.Rm * 16u);
            }
          } else {
            EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, 8u, CSM_FALSE);
            EmitLdrD(E, DstV, A64_X5, 0u);
            if (!E->TsoActive) EmitDmbIshLd(E);
          }
          if (DstV == 0u) EmitStoreXmmQ(E, 0u, M.Reg);
        } else {
          if (M.Mod == 3u) {
            CSM_U32 DstV = ((CSM_U32)M.Rm < JIT_NUM_PINNED_XMMS) ? (JIT_XMM_VBASE + (CSM_U32)M.Rm) : 0u;
            if ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) {
              EmitWord(E, 0x1E604000u | (((JIT_XMM_VBASE + (CSM_U32)M.Reg) & 31u) << 5) | (DstV & 31u));
            } else {
              EmitLdrD(E, DstV, A64_X19, XmmBase + (CSM_U32)M.Reg * 16u);
            }
            if (DstV == 0u) EmitStoreXmmQ(E, 0u, M.Rm);
          } else {
            EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, 8u, CSM_TRUE);
            CSM_U32 SrcV = ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) ? (JIT_XMM_VBASE + (CSM_U32)M.Reg) : 0u;
            if (SrcV == 0u) EmitLdrD(E, 0u, A64_X19, XmmBase + (CSM_U32)M.Reg * 16u);
            if (!E->TsoActive) EmitDmbIshSt(E);
            EmitStrD(E, SrcV, A64_X5, 0u);
          }
        }
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }

      // 0F 2E/2F (UCOMISS/COMISS) & 66 0F 2E/2F (UCOMISD/COMISD) — 22M+ hits in Win7 GUI!
      if ((Op2 == 0x2Eu || Op2 == 0x2Fu) && RepPrefix == 0u) {
        X86_MODRM M;
        if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
          return JIT_INSN_UNSUP;
        }
        CSM_BOOL IsDouble = Has66;
        CSM_U32  Size     = IsDouble ? 8u : 4u;
        CSM_U64  NextRip  = MaskRip(E->Is64, CurRip + Pos);
        CSM_U32  SrcV     = 1u;
        if (M.Mod == 3u) {
          if ((CSM_U32)M.Rm < JIT_NUM_PINNED_XMMS) SrcV = JIT_XMM_VBASE + (CSM_U32)M.Rm;
          else EmitLoadXmmScalar(E, IsDouble, 1u, M.Rm);
        } else {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, CSM_FALSE);
          if (IsDouble) EmitLdrD(E, 1u, A64_X5, 0u);
          else          EmitLdrS(E, 1u, A64_X5, 0u);
          if (!E->TsoActive) EmitDmbIshLd(E);
        }
        CSM_U32 RegV = ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) ? (JIT_XMM_VBASE + (CSM_U32)M.Reg) : 0u;
        if (RegV == 0u) EmitLoadXmmScalar(E, IsDouble, 0u, M.Reg);
        EmitFcmpReg(E, IsDouble, RegV, SrcV);
        if ((E->LiveFlags & X86_FLAGS_OSZAPC) != 0u) {
          EmitMrsNzcv(E, A64_X2);
          EmitMovz(E, CSM_FALSE, A64_X4, (CSM_U16)X86_FLAGS_OSZAPC, 0);
          EmitBicReg(E, CSM_TRUE, A64_X23, A64_X23, A64_X4);
          EmitLsrImm(E, CSM_FALSE, A64_X2, A64_X2, 28u);
          EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 2u, 1u); // PF = V
          EmitLogicReg(E, CSM_FALSE, 1u, CSM_FALSE, A64_X4, A64_X2, A64_X2, A64_SH_LSR, 3u);
          EmitBfi(E, CSM_TRUE, A64_X23, A64_X4, 0u, 1u); // CF = N | V
          EmitLogicReg(E, CSM_FALSE, 1u, CSM_FALSE, A64_X4, A64_X2, A64_X2, A64_SH_LSR, 2u);
          EmitBfi(E, CSM_TRUE, A64_X23, A64_X4, 6u, 1u); // ZF = Z | V
          EmitMarkFlagsClean(E);
        }
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }

      // F3/F2 0F 2A : CVTSI2SS / CVTSI2SD (3M+ hits in Win7 GUI!)
      if (Op2 == 0x2Au && (RepPrefix == 0xF3u || RepPrefix == 0xF2u)) {
        X86_MODRM M;
        if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
          return JIT_INSN_UNSUP;
        }
        CSM_BOOL IsDouble = (RepPrefix == 0xF2u);
        CSM_BOOL Is64Int  = (E->Is64 && (Rex & 0x08u) != 0u);
        CSM_U32  IntSize  = Is64Int ? 8u : 4u;
        CSM_U64  NextRip  = MaskRip(E->Is64, CurRip + Pos);
        if (M.Mod == 3u) {
          EmitLoadGpr(E, A64_X3, M.Rm, IntSize, HasRex);
        } else {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, IntSize, CSM_FALSE);
          EmitHostLoad(E, A64_X3, IntSize);
        }
        EmitScvtfGpr(E, Is64Int, IsDouble, 0u, A64_X3);
        EmitStoreXmmScalar(E, IsDouble, 0u, M.Reg);
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }

      // F3/F2 0F 2C (CVTTSS2SI/CVTTSD2SI) & F3/F2 0F 2D (CVTSS2SI/CVTSD2SI) — 5M+ hits!
      if ((Op2 == 0x2Cu || Op2 == 0x2Du) && (RepPrefix == 0xF3u || RepPrefix == 0xF2u)) {
        X86_MODRM M;
        if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
          return JIT_INSN_UNSUP;
        }
        CSM_BOOL IsDouble = (RepPrefix == 0xF2u);
        CSM_BOOL IsTrunc  = (Op2 == 0x2Cu);
        CSM_BOOL Is64Int  = (E->Is64 && (Rex & 0x08u) != 0u);
        CSM_U32  SrcSize  = IsDouble ? 8u : 4u;
        CSM_U32  DstSize  = Is64Int ? 8u : 4u;
        CSM_U64  NextRip  = MaskRip(E->Is64, CurRip + Pos);
        if (!IsTrunc) {
          EmitLdrW(E, A64_X2, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Mxcsr));
          EmitWord(E, 0x7213045Fu); // TST W2, #0x6000
          E->NzcvKind = NZCV_NONE;
          EmitBailIfCond(E, A64_CC_NE);
        }
        CSM_U32 SrcV = 0u;
        if (M.Mod == 3u) {
          if ((CSM_U32)M.Rm < JIT_NUM_PINNED_XMMS) SrcV = JIT_XMM_VBASE + (CSM_U32)M.Rm;
          else EmitLoadXmmScalar(E, IsDouble, 0u, M.Rm);
        } else {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, SrcSize, CSM_FALSE);
          if (IsDouble) EmitLdrD(E, 0u, A64_X5, 0u);
          else          EmitLdrS(E, 0u, A64_X5, 0u);
          if (!E->TsoActive) EmitDmbIshLd(E);
        }
        EmitFcmpReg(E, IsDouble, SrcV, SrcV);
        EmitBailIfCond(E, A64_CC_VS);
        EmitFcvtToInt(E, Is64Int, IsDouble, IsTrunc, A64_X3, SrcV);
        EmitAddImm12(E, Is64Int, CSM_TRUE, A64_XZR, A64_X3, 1u, CSM_FALSE); // V=1 iff INT_MAX
        EmitBailIfCond(E, A64_CC_VS);
        EmitStoreGpr(E, A64_X3, M.Reg, DstSize, HasRex);
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }

      // 0F 5A : CVTPS2PD (00), CVTPD2PS (66), CVTSS2SD (F3), CVTSD2SS (F2) — 4.7M+ hits!
      if (Op2 == 0x5Au) {
        X86_MODRM M;
        if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
          return JIT_INSN_UNSUP;
        }
        CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
        if (RepPrefix == 0xF3u) {
          CSM_U32 SrcV = 1u;
          if (M.Mod == 3u) { if ((CSM_U32)M.Rm < JIT_NUM_PINNED_XMMS) SrcV = JIT_XMM_VBASE + (CSM_U32)M.Rm; else EmitLoadXmmScalar(E, CSM_FALSE, 1u, M.Rm); }
          else { EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, 4u, CSM_FALSE); EmitLdrS(E, 1u, A64_X5, 0u); if (!E->TsoActive) EmitDmbIshLd(E); }
          EmitWord(E, 0x1E22C000u | ((SrcV & 31u) << 5)); // FCVT D0, S(SrcV)
          EmitStoreXmmScalar(E, CSM_TRUE, 0u, M.Reg);
        } else if (RepPrefix == 0xF2u) {
          CSM_U32 SrcV = 1u;
          if (M.Mod == 3u) { if ((CSM_U32)M.Rm < JIT_NUM_PINNED_XMMS) SrcV = JIT_XMM_VBASE + (CSM_U32)M.Rm; else EmitLoadXmmScalar(E, CSM_TRUE, 1u, M.Rm); }
          else { EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, 8u, CSM_FALSE); EmitLdrD(E, 1u, A64_X5, 0u); if (!E->TsoActive) EmitDmbIshLd(E); }
          EmitWord(E, 0x1E624000u | ((SrcV & 31u) << 5)); // FCVT S0, D(SrcV)
          EmitStoreXmmScalar(E, CSM_FALSE, 0u, M.Reg);
        } else if (Has66) {
          CSM_U32 SrcV = 1u;
          if (M.Mod == 3u) { if ((CSM_U32)M.Rm < JIT_NUM_PINNED_XMMS) SrcV = JIT_XMM_VBASE + (CSM_U32)M.Rm; else EmitLoadXmmQ(E, 1u, M.Rm); }
          else { EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, 16u, CSM_FALSE); EmitBailIfUnaligned(E, A64_X5, 16u); EmitLdrQ(E, 1u, A64_X5, 0u); if (!E->TsoActive) EmitDmbIshLd(E); }
          CSM_U32 DstV = ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) ? (JIT_XMM_VBASE + (CSM_U32)M.Reg) : 0u;
          EmitWord(E, 0x0E616800u | ((SrcV & 31u) << 5) | (DstV & 31u)); // FCVTN Vd.2S, Vn.2D
          if (DstV == 0u) EmitStoreXmmQ(E, 0u, M.Reg);
        } else {
          CSM_U32 SrcV = 1u;
          if (M.Mod == 3u) { if ((CSM_U32)M.Rm < JIT_NUM_PINNED_XMMS) SrcV = JIT_XMM_VBASE + (CSM_U32)M.Rm; else EmitLoadXmmScalar(E, CSM_TRUE, 1u, M.Rm); }
          else { EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, 8u, CSM_FALSE); EmitLdrD(E, 1u, A64_X5, 0u); if (!E->TsoActive) EmitDmbIshLd(E); }
          CSM_U32 DstV = ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) ? (JIT_XMM_VBASE + (CSM_U32)M.Reg) : 0u;
          EmitWord(E, 0x0E617800u | ((SrcV & 31u) << 5) | (DstV & 31u)); // FCVTL Vd.2D, Vn.2S
          if (DstV == 0u) EmitStoreXmmQ(E, 0u, M.Reg);
        }
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }

      // 0F 5B : CVTDQ2PS (00), CVTPS2DQ (66), CVTTPS2DQ (F3) — 12M+ hits in Win7 GUI!
      if (Op2 == 0x5Bu && RepPrefix != 0xF2u) {
        X86_MODRM M;
        if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
          return JIT_INSN_UNSUP;
        }
        CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
        if (Has66 && RepPrefix == 0u) {
          EmitLdrW(E, A64_X2, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Mxcsr));
          EmitWord(E, 0x7213045Fu); // TST W2, #0x6000
          E->NzcvKind = NZCV_NONE;
          EmitBailIfCond(E, A64_CC_NE);
        }
        if (M.Mod == 3u) {
          EmitLoadXmmQ(E, 1u, M.Rm);
        } else {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, 16u, CSM_FALSE);
          EmitBailIfUnaligned(E, A64_X5, 16u);
          EmitLdrQ(E, 1u, A64_X5, 0u);
          if (!E->TsoActive) EmitDmbIshLd(E);
        }
        if (RepPrefix == 0u && !Has66) {
          CSM_U32 DstV = ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) ? (JIT_XMM_VBASE + (CSM_U32)M.Reg) : 0u;
          EmitWord(E, 0x4E21D820u | (DstV & 31u)); // SCVTF Vd.4S, V1.4S
          if (DstV == 0u) EmitStoreXmmQ(E, 0u, M.Reg);
        } else {
          EmitWord(E, (RepPrefix == 0xF3u) ? 0x4EA1B820u : 0x4E21A820u); // FCVTZS / FCVTNS V0.4S, V1.4S
          EmitWord(E, 0x4F0265E2u); // MOVI V2.4S, #0x4F, LSL #24 (2147483648.0f)
          EmitWord(E, 0x6EA1E443u); // FCMGT V3.4S, V2.4S, V1.4S
          EmitWord(E, 0x4F046402u); // MOVI V2.4S, #0x80, LSL #24 (0x80000000)
          EmitWord(E, 0x6E621C03u); // BSL V3.16B, V0.16B, V2.16B
          EmitStoreXmmQ(E, 3u, M.Reg);
        }
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }

      // 0F 14/15 (UNPCKLPS/UNPCKHPS) & 66 0F 14/15 (UNPCKLPD/UNPCKHPD) — 4.7M+ hits!
      if ((Op2 == 0x14u || Op2 == 0x15u) && RepPrefix == 0u) {
        X86_MODRM M;
        if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
          return JIT_INSN_UNSUP;
        }
        CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
        CSM_U32 DstV    = ((CSM_U32)M.Reg < JIT_NUM_PINNED_XMMS) ? (JIT_XMM_VBASE + (CSM_U32)M.Reg) : 0u;
        CSM_U32 SrcV    = 1u;
        if (M.Mod == 3u) {
          if ((CSM_U32)M.Rm < JIT_NUM_PINNED_XMMS) SrcV = JIT_XMM_VBASE + (CSM_U32)M.Rm;
          else EmitLoadXmmQ(E, 1u, M.Rm);
        } else {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, 16u, CSM_FALSE);
          EmitBailIfUnaligned(E, A64_X5, 16u);
          EmitLdrQ(E, 1u, A64_X5, 0u);
          if (!E->TsoActive) EmitDmbIshLd(E);
        }
        if (DstV == 0u) EmitLoadXmmQ(E, 0u, M.Reg);
        CSM_U32 ZipBase = Has66
            ? ((Op2 == 0x14u) ? 0x4EC03800u : 0x4EC07800u)
            : ((Op2 == 0x14u) ? 0x4E803800u : 0x4E807800u);
        EmitVecBitOp(E, ZipBase, DstV, DstV, SrcV);
        if (DstV == 0u) EmitStoreXmmQ(E, 0u, M.Reg);
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }
    }

    // All remaining 0F opcodes reject F2/F3 prefixes
    if (RepPrefix != 0u) {
      return JIT_INSN_UNSUP;
    }

    // 0F 01 F8 (SWAPGS in 64-bit Ring 0) & 0F 01 F9 (RDTSCP) & 0F 31 (RDTSC)
    if (!HasLock && !Has66 && Op2 == 0x01u && Pos < MaxLen) {
      CSM_U8 RmByte = Code[Pos];
      if (RmByte == 0xF8u && E->Is64 && !E->Cpl3) {
        Pos++;
        CSM_U32 GsBaseOff = (CSM_U32)(CSM_OFFSETOF(CSM_CPU_STATE, Seg) +
                                      X86_SEG_GS * sizeof(CSM_SEG) +
                                      CSM_OFFSETOF(CSM_SEG, Base));
        CSM_U32 KGsOff    = (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, MsrKernelGsBase);
        EmitLdrX(E, A64_X0, A64_X19, GsBaseOff);
        EmitLdrX(E, A64_X1, A64_X19, KGsOff);
        EmitStrX(E, A64_X1, A64_X19, GsBaseOff);
        EmitStrX(E, A64_X0, A64_X19, KGsOff);
        if (E->MemCache.Valid && E->MemCache.SegPrefix == 0x65u) {
          E->MemCache.Valid = CSM_FALSE;
        }
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }
      if (RmByte == 0xF9u && E->Ctx && E->Ctx->TscCntvctScale != 0u) {
        Pos++;
        if (E->Cpl3) {
          EmitLdrX(E, A64_X2, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Cr4));
          EmitBailIfBitSet(E, A64_X2, 2u); // CR4.TSD -> #GP(0) in interpreter
        }
        JitBeforeWriteA64Reg(E, A64_X24);
        JitBeforeWriteA64Reg(E, A64_X26);
        JitBeforeWriteA64Reg(E, A64_X25);
        EmitMrsCntvct(E, A64_X0);
        EmitMovz(E, CSM_TRUE, A64_X1, (CSM_U16)E->Ctx->TscCntvctScale, 0);
        EmitMul(E, CSM_TRUE, A64_X0, A64_X0, A64_X1);
        EmitLdrX(E, A64_X1, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, LastRawTsc));
        EmitCmpReg(E, CSM_TRUE, A64_X0, A64_X1);
        E->NzcvKind = NZCV_NONE;
        EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X2, A64_X1, 24u, CSM_FALSE);
        EmitCsel(E, CSM_TRUE, A64_X0, A64_X0, A64_X2, A64_CC_HI);
        EmitStrX(E, A64_X0, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, LastRawTsc));
        EmitLdrX(E, A64_X1, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, TscOffset));
        EmitAddReg(E, CSM_TRUE, CSM_FALSE, A64_X0, A64_X0, A64_X1, A64_SH_LSL, 0);
        EmitMovReg(E, CSM_FALSE, A64_X24, A64_X0);      // RAX = (u32)Tsc
        EmitLsrImm(E, CSM_TRUE, A64_X26, A64_X0, 32u);  // RDX = (u32)(Tsc >> 32)
        EmitLdrW(E, A64_X25, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, MsrTscAux)); // RCX
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }
    }

    if (!HasLock && Op2 == 0x31u && E->Ctx && E->Ctx->TscCntvctScale != 0u) {
      if (E->Cpl3) {
        EmitLdrX(E, A64_X2, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Cr4));
        EmitBailIfBitSet(E, A64_X2, 2u); // CR4.TSD -> #GP(0) in interpreter
      }
      JitBeforeWriteA64Reg(E, A64_X24);
      JitBeforeWriteA64Reg(E, A64_X26);
      EmitMrsCntvct(E, A64_X0);
      EmitMovz(E, CSM_TRUE, A64_X1, (CSM_U16)E->Ctx->TscCntvctScale, 0);
      EmitMul(E, CSM_TRUE, A64_X0, A64_X0, A64_X1);
      EmitLdrX(E, A64_X1, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, LastRawTsc));
      EmitCmpReg(E, CSM_TRUE, A64_X0, A64_X1);
      E->NzcvKind = NZCV_NONE;
      EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X2, A64_X1, 24u, CSM_FALSE);
      EmitCsel(E, CSM_TRUE, A64_X0, A64_X0, A64_X2, A64_CC_HI);
      EmitStrX(E, A64_X0, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, LastRawTsc));
      EmitLdrX(E, A64_X1, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, TscOffset));
      EmitAddReg(E, CSM_TRUE, CSM_FALSE, A64_X0, A64_X0, A64_X1, A64_SH_LSL, 0);
      EmitMovReg(E, CSM_FALSE, A64_X24, A64_X0);      // RAX = (u32)Tsc
      EmitLsrImm(E, CSM_TRUE, A64_X26, A64_X0, 32u);  // RDX = (u32)(Tsc >> 32)
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    // 0F 1F /0 (Multi-byte NOP), 0F 0D (PREFETCHW), 0F 18 (PREFETCH*)
    if (!HasLock && (Op2 == 0x1Fu || Op2 == 0x0Du || Op2 == 0x18u)) {
      X86_MODRM M;
      if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
        return JIT_INSN_UNSUP;
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    // 0F AE : LFENCE (Mod=3,/5), MFENCE (Mod=3,/6), SFENCE (Mod=3,/7), CLFLUSH (Mod!=3,/7)
    if (!HasLock && !Has66 && Op2 == 0xAEu) {
      X86_MODRM M;
      if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
        return JIT_INSN_UNSUP;
      }
      CSM_U32 Sub = (CSM_U32)(M.Reg & 7u);
      if (M.Mod == 3u && (Sub == 5u || Sub == 6u || Sub == 7u)) {
        if (Sub == 6u || !E->TsoActive) {
          EmitDmbIsh(E);
        }
        if (Sub == 5u || Sub == 6u) {
          E->MemCache.HasStoreVal = CSM_FALSE;
        }
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }
      if (M.Mod != 3u && Sub == 7u) {
        // CLFLUSH: verify address fault-accuracy via TLB/HWMMU read, otherwise architectural NOP
        CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
        EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
        EmitTlbLookup(E, 1u, CSM_FALSE);
        if (E->HwMmuActive) {
          EmitLdrB(E, A64_XZR, A64_X5, 0);
        }
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }
      if (E->SseReady && M.Mod != 3u && (Sub == 2u || Sub == 3u)) {
        // 0F AE /2 (LDMXCSR m32) & /3 (STMXCSR m32) — 500K+ hits!
        CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
        EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
        if (Sub == 2u) {
          EmitTlbLookup(E, 4u, CSM_FALSE);
          EmitHostLoad(E, A64_X3, 4u);
          // Reserved bits [31:16] must be 0 (#GP(0) in interpreter if set)
          EmitLsrImm(E, CSM_FALSE, A64_X2, A64_X3, 16u);
          EmitBailIfNonZero(E, CSM_FALSE, A64_X2);
          EmitStrW(E, A64_X3, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Mxcsr));
        } else {
          EmitTlbLookup(E, 4u, CSM_TRUE);
          EmitLdrW(E, A64_X3, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Mxcsr));
          EmitHostStore(E, A64_X3, 4u);
        }
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }
      return JIT_INSN_UNSUP;
    }

    // 0F 20 (MOV r, CR8) & 0F 22 (MOV CR8, r) in ring 0 (6.8M+ hits in Windows/NT IRQL!)
    if (!HasLock && !E->Cpl3 && (Op2 == 0x20u || Op2 == 0x22u)) {
      if (Pos >= MaxLen) {
        return JIT_INSN_UNSUP;
      }
      CSM_U8 ModRmByte = Code[Pos++];
      CSM_U8 CrReg  = (CSM_U8)(((ModRmByte >> 3) & 7u) | ((Rex & 0x04u) ? 8u : 0u));
      CSM_U8 GprReg = (CSM_U8)((ModRmByte & 7u) | ((Rex & 0x01u) ? 8u : 0u));
      if (CrReg != 8u) {
        return JIT_INSN_UNSUP;
      }
      CSM_U32 MoveSize = E->Is64 ? 8u : 4u;
      CSM_U32 Cr8Off   = (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Cr8);
      if (Op2 == 0x20u) {
        EmitLdrX(E, A64_X0, A64_X19, Cr8Off);
        EmitStoreGpr(E, A64_X0, GprReg, MoveSize, CSM_TRUE);
      } else {
        EmitLoadGpr(E, A64_X0, GprReg, MoveSize, CSM_TRUE);
        EmitCmpImm12(E, CSM_TRUE, A64_X0, 15u);
        EmitBailIfCond(E, A64_CC_HI); // > 15 raises #GP(0) in interpreter
        // Intel SDM §10.8.3: if lowering CR8 unblocks a pending LAPIC IRR vector
        // (e.g., Windows XP APC/DPC Self-IPI), bail to interpreter so it fires on the next instruction!
        EmitLdrW(E, A64_X1, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, LapicIrrMaxVec));
        EmitLsrImm(E, CSM_FALSE, A64_X1, A64_X1, 4u);
        EmitCmpReg(E, CSM_FALSE, A64_X1, A64_X0);
        EmitBailIfCond(E, A64_CC_HI);
        EmitStrX(E, A64_X0, A64_X19, Cr8Off);
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    // 0F C3 : MOVNTI m32/64, r32/64 (80M hits in Win7 zeroing/copy!)
    if (!HasLock && Op2 == 0xC3u) {
      X86_MODRM M;
      if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M) || M.Mod == 3u) {
        return JIT_INSN_UNSUP;
      }
      CSM_U32 Size    = (E->Is64 && (Rex & 0x08u)) ? 8u : 4u;
      CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
      EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, CSM_TRUE);
      if (JitIsPinnedGpr(E, M.Reg)) {
        EmitHostStore(E, kPinnedGpr[M.Reg & 15u], Size);
      } else {
        EmitLoadGpr(E, A64_X3, M.Reg, Size, HasRex);
        EmitHostStore(E, A64_X3, Size);
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    // 0F C8..CF : BSWAP r32/64
    if (!HasLock && Op2 >= 0xC8u && Op2 <= 0xCFu) {
      if (Has66 && !(E->Is64 && (Rex & 0x08u))) {
        return JIT_INSN_UNSUP;
      }
      CSM_U32 Size = ResolveOpSize(E->Is64, Rex, CSM_FALSE);
      CSM_U32 Reg  = (CSM_U32)(Op2 & 7u) | ((Rex & 0x01u) ? 8u : 0u);
      if (JitIsPinnedGpr(E, Reg)) {
        CSM_U32 Pin = kPinnedGpr[Reg & 15u];
        JitBeforeWriteA64Reg(E, Pin);
        EmitRev(E, Size == 8u, Pin, Pin);
      } else {
        EmitLoadGpr(E, A64_X0, Reg, Size, HasRex);
        EmitRev(E, Size == 8u, A64_X3, A64_X0);
        EmitStoreGpr(E, A64_X3, Reg, Size, HasRex);
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    // 0F B1 : [LOCK] CMPXCHG r/m32/64, r32/64 (SMP-safe via LDAXR/STLXR!)
    if (Op2 == 0xB1u) {
      if (Has66 && !(E->Is64 && (Rex & 0x08u))) {
        return JIT_INSN_UNSUP;
      }
      X86_MODRM M;
      if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
        return JIT_INSN_UNSUP;
      }
      if (HasLock && M.Mod == 3u) {
        return JIT_INSN_UNSUP; // LOCK on reg -> #UD in interpreter
      }
      CSM_U32  Size    = ResolveOpSize(E->Is64, Rex, CSM_FALSE);
      CSM_BOOL Is64Op  = (Size == 8u);
      CSM_U32  SzCode  = Is64Op ? 3u : 2u;
      CSM_U64  NextRip = MaskRip(E->Is64, CurRip + Pos);

      if (M.Mod == 3u) {
        EmitLoadGpr(E, A64_X0, M.Rm, Size, HasRex);
        EmitLoadGpr(E, A64_X1, X86_RAX, Size, HasRex);
        EmitLoadGpr(E, A64_X17, M.Reg, Size, HasRex);
        EmitAluOp(E, 7u, Size, A64_X3, A64_X1, A64_X0); // CMP RAX, dst
        EmitCmpReg(E, Is64Op, A64_X1, A64_X0);
        CSM_U32 BrNe = E->Pos;
        EmitBCondRel(E, A64_CC_NE, 0);
        EmitStoreGpr(E, A64_X17, M.Rm, Size, HasRex);
        CSM_U32 BrEnd = E->Pos;
        EmitBRel(E, 0);
        PatchBranchTo(E, BrNe, FIX_BCOND, E->Pos);
        EmitStoreGpr(E, A64_X0, X86_RAX, Size, HasRex);
        PatchBranchTo(E, BrEnd, FIX_B, E->Pos);
      } else {
        EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
        EmitTlbLookup(E, Size, CSM_TRUE);
        EmitLoadGpr(E, A64_X1, X86_RAX, Size, HasRex);
        EmitLoadGpr(E, A64_X17, M.Reg, Size, HasRex);
        if (HasLock) {
          EmitBailIfUnaligned(E, A64_X5, Size);
          if (!E->TsoActive) EmitDmbIsh(E);
          CSM_U32 LoopTop = E->Pos;
          EmitLdaxr(E, SzCode, A64_X0, A64_X5);
          EmitCmpReg(E, Is64Op, A64_X1, A64_X0);
          CSM_U32 BrMismatch = E->Pos;
          EmitBCondRel(E, A64_CC_NE, 0);
          EmitStlxr(E, SzCode, A64_X4, A64_X17, A64_X5);
          EmitCbzRel(E, CSM_FALSE, CSM_TRUE, A64_X4, (CSM_S32)LoopTop - (CSM_S32)E->Pos);
          CSM_U32 BrMatched = E->Pos;
          EmitBRel(E, 0);
          PatchBranchTo(E, BrMismatch, FIX_BCOND, E->Pos);
          if (E->HwMmuActive) {
            // x86 CMPXCHG always performs a write cycle even on mismatch (checks RO/SMC/Dirty!)
            EmitStlxr(E, SzCode, A64_X4, A64_X0, A64_X5);
            EmitCbzRel(E, CSM_FALSE, CSM_TRUE, A64_X4, (CSM_S32)LoopTop - (CSM_S32)E->Pos);
          } else {
            EmitClrex(E);
          }
          PatchBranchTo(E, BrMatched, FIX_B, E->Pos);
          if (!E->TsoActive) EmitDmbIsh(E);
          EmitAluOp(E, 7u, Size, A64_X3, A64_X1, A64_X0);
          EmitCmpReg(E, Is64Op, A64_X1, A64_X0);
          CSM_U32 BrEq = E->Pos;
          EmitBCondRel(E, A64_CC_EQ, 0);
          EmitStoreGpr(E, A64_X0, X86_RAX, Size, HasRex);
          PatchBranchTo(E, BrEq, FIX_BCOND, E->Pos);
        } else {
          EmitHostLoad(E, A64_X0, Size);
          EmitCmpReg(E, Is64Op, A64_X1, A64_X0);
          CSM_U32 BrNe = E->Pos;
          EmitBCondRel(E, A64_CC_NE, 0);
          EmitHostStore(E, A64_X17, Size);
          EmitAluOp(E, 7u, Size, A64_X3, A64_X1, A64_X0);
          CSM_U32 BrEnd = E->Pos;
          EmitBRel(E, 0);
          PatchBranchTo(E, BrNe, FIX_BCOND, E->Pos);
          if (E->HwMmuActive) {
            EmitHostStore(E, A64_X0, Size);
          }
          EmitAluOp(E, 7u, Size, A64_X3, A64_X1, A64_X0);
          EmitStoreGpr(E, A64_X0, X86_RAX, Size, HasRex);
          PatchBranchTo(E, BrEnd, FIX_B, E->Pos);
        }
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    // 0F C7 /1 : [LOCK] CMPXCHG16B m128 (64-bit REX.W; SMP-atomic via LDAXP/STLXP!)
    if (Op2 == 0xC7u && E->Is64 && (Rex & 0x08u) != 0u) {
      X86_MODRM M;
      if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M) ||
          M.Mod == 3u || (M.Reg & 7u) != 1u) {
        return JIT_INSN_UNSUP;
      }
      CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
      EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
      EmitTlbLookup(E, 16u, CSM_TRUE);
      EmitBailIfUnaligned(E, A64_X5, 16u); // #GP(0) if not 16-byte aligned
      EmitEnsureFlagsClean(E);
      if (!E->TsoActive) EmitDmbIsh(E);

      CSM_U32 LoopTop = E->Pos;
      EmitLdaxp64(E, A64_X0, A64_X1, A64_X5); // X0=mem.lo, X1=mem.hi
      EmitEorReg(E, CSM_TRUE, A64_X2, A64_X0, A64_X24, A64_SH_LSL, 0); // lo ^ RAX
      EmitEorReg(E, CSM_TRUE, A64_X3, A64_X1, A64_X26, A64_SH_LSL, 0); // hi ^ RDX
      EmitOrrReg(E, CSM_TRUE, A64_X2, A64_X2, A64_X3);
      CSM_U32 BrMismatch = E->Pos;
      EmitCbzRel(E, CSM_TRUE, CSM_TRUE, A64_X2, 0); // CBNZ -> mismatch
      EmitStlxp64(E, A64_X4, A64_X27, A64_X25, A64_X5); // store RBX(lo), RCX(hi)
      EmitCbzRel(E, CSM_FALSE, CSM_TRUE, A64_X4, (CSM_S32)LoopTop - (CSM_S32)E->Pos);
      if (!E->TsoActive) EmitDmbIsh(E);
      // Equal: ZF = 1
      EmitMovz(E, CSM_FALSE, A64_X2, 1u, 0);
      EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 6u, 1u);
      CSM_U32 BrDone = E->Pos;
      EmitBRel(E, 0);

      PatchBranchTo(E, BrMismatch, FIX_CBZ, E->Pos);
      if (E->HwMmuActive) {
        // x86 CMPXCHG16B always writes back on mismatch (enforces RO/SMC/Dirty write check!)
        EmitStlxp64(E, A64_X4, A64_X0, A64_X1, A64_X5);
        EmitCbzRel(E, CSM_FALSE, CSM_TRUE, A64_X4, (CSM_S32)LoopTop - (CSM_S32)E->Pos);
      } else {
        EmitClrex(E);
      }
      if (!E->TsoActive) EmitDmbIsh(E);
      EmitMovReg(E, CSM_TRUE, A64_X24, A64_X0); // RAX = mem.lo
      EmitMovReg(E, CSM_TRUE, A64_X26, A64_X1); // RDX = mem.hi
      EmitBfi(E, CSM_TRUE, A64_X23, A64_XZR, 6u, 1u); // ZF = 0
      PatchBranchTo(E, BrDone, FIX_B, E->Pos);
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    // 0F C1 : [LOCK] XADD r/m16/32/64, r16/32/64 (SMP-safe via LDAXR/STLXR!)
    if (Op2 == 0xC1u) {
      X86_MODRM M;
      if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
        return JIT_INSN_UNSUP;
      }
      if (HasLock && M.Mod == 3u) {
        return JIT_INSN_UNSUP;
      }
      CSM_U32  Size    = ResolveOpSize(E->Is64, Rex, Has66);
      CSM_BOOL Is64Op  = (Size == 8u);
      CSM_U32  SzCode  = Is64Op ? 3u : (Size == 4u) ? 2u : 1u;
      CSM_U64  NextRip = MaskRip(E->Is64, CurRip + Pos);

      if (M.Mod == 3u) {
        EmitLoadGpr(E, A64_X0, M.Rm, Size, HasRex);
        EmitLoadGpr(E, A64_X1, M.Reg, Size, HasRex);
        EmitAluOp(E, 0u, Size, A64_X3, A64_X0, A64_X1);
        EmitStoreGpr(E, A64_X3, M.Rm, Size, HasRex);
        EmitStoreGpr(E, A64_X0, M.Reg, Size, HasRex);
      } else {
        EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
        EmitTlbLookup(E, Size, CSM_TRUE);
        EmitLoadGpr(E, A64_X1, M.Reg, Size, HasRex);
        if (HasLock) {
          EmitBailIfUnaligned(E, A64_X5, Size);
          if (!E->TsoActive) EmitDmbIsh(E);
          CSM_U32 LoopTop = E->Pos;
          EmitLdaxr(E, SzCode, A64_X0, A64_X5);
          EmitAddReg(E, Is64Op, CSM_FALSE, A64_X3, A64_X0, A64_X1, A64_SH_LSL, 0);
          EmitStlxr(E, SzCode, A64_X4, A64_X3, A64_X5);
          EmitCbzRel(E, CSM_FALSE, CSM_TRUE, A64_X4, (CSM_S32)LoopTop - (CSM_S32)E->Pos);
          if (!E->TsoActive) EmitDmbIsh(E);
          EmitAluOp(E, 0u, Size, A64_X3, A64_X0, A64_X1);
        } else {
          EmitHostLoad(E, A64_X0, Size);
          EmitAluOpEx(E, 0u, Size, A64_X3, A64_X0, A64_X1, CSM_TRUE);
        }
        EmitStoreGpr(E, A64_X0, M.Reg, Size, HasRex);
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    // 0F A3 (BT), 0F AB (BTS), 0F B3 (BTR), 0F BB (BTC), 0F BA /4..7 (BT* imm8)
    if (Op2 == 0xA3u || Op2 == 0xABu || Op2 == 0xB3u || Op2 == 0xBBu || Op2 == 0xBAu) {
      if (Has66 && !(E->Is64 && (Rex & 0x08u))) {
        return JIT_INSN_UNSUP;
      }
      X86_MODRM M;
      if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
        return JIT_INSN_UNSUP;
      }
      CSM_BOOL IsImm = (Op2 == 0xBAu);
      CSM_U32  Kind;
      CSM_U8   Imm8 = 0u;
      if (IsImm) {
        CSM_U32 Sub = (CSM_U32)(M.Reg & 7u);
        if (Sub < 4u || Pos >= MaxLen) {
          return JIT_INSN_UNSUP;
        }
        Kind = Sub - 4u; // 0=BT, 1=BTS, 2=BTR, 3=BTC
        Imm8 = Code[Pos++];
      } else {
        Kind = (Op2 == 0xA3u) ? 0u : (Op2 == 0xABu) ? 1u : (Op2 == 0xB3u) ? 2u : 3u;
      }
      if (HasLock && (M.Mod == 3u || Kind == 0u)) {
        return JIT_INSN_UNSUP; // LOCK on reg or plain BT -> #UD
      }
      CSM_U32  Size    = ResolveOpSize(E->Is64, Rex, CSM_FALSE);
      CSM_BOOL Is64Op  = (Size == 8u);
      CSM_U32  Width   = Size * 8u;
      CSM_U64  NextRip = MaskRip(E->Is64, CurRip + Pos);

      if (M.Mod == 3u) {
        EmitEnsureFlagsClean(E);
        EmitLoadGpr(E, A64_X0, M.Rm, Size, HasRex);
        if (IsImm) {
          CSM_U32 Bit = (CSM_U32)Imm8 & (Width - 1u);
          EmitUbfx(E, Is64Op, A64_X2, A64_X0, Bit, 1u);
          EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 0u, 1u);
          if (Kind != 0u) {
            EmitMovImm64(E, A64_X3, 1ULL << Bit);
            if (Kind == 1u) EmitOrrReg(E, Is64Op, A64_X0, A64_X0, A64_X3);
            else if (Kind == 2u) EmitBicReg(E, Is64Op, A64_X0, A64_X0, A64_X3);
            else EmitEorReg(E, Is64Op, A64_X0, A64_X0, A64_X3, A64_SH_LSL, 0);
            EmitStoreGpr(E, A64_X0, M.Rm, Size, HasRex);
          }
        } else {
          EmitLoadGpr(E, A64_X1, M.Reg, Size, HasRex);
          // Shift-var masks by Width-1 automatically!
          EmitShiftVar(E, Is64Op, 1u, A64_X2, A64_X0, A64_X1); // LSRV
          EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 0u, 1u);
          if (Kind != 0u) {
            EmitMovz(E, Is64Op, A64_X3, 1u, 0);
            EmitShiftVar(E, Is64Op, 0u, A64_X3, A64_X3, A64_X1); // LSLV
            if (Kind == 1u) EmitOrrReg(E, Is64Op, A64_X0, A64_X0, A64_X3);
            else if (Kind == 2u) EmitBicReg(E, Is64Op, A64_X0, A64_X0, A64_X3);
            else EmitEorReg(E, Is64Op, A64_X0, A64_X0, A64_X3, A64_SH_LSL, 0);
            EmitStoreGpr(E, A64_X0, M.Rm, Size, HasRex);
          }
        }
      } else {
        // Memory BT/BTS/BTR/BTC: compute exact byte address (EA + (BitOff >> 3)) & bit (BitOff & 7)!
        // Flush lazy flags BEFORE computing BitInByte into X17 (MaterializeFlagsStub clobbers X2/X4/X17)!
        EmitEnsureFlagsClean(E);
        EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
        if (IsImm) {
          CSM_U32 BitOff = (CSM_U32)Imm8 & (Width - 1u);
          CSM_U32 ByteOff = BitOff >> 3;
          CSM_U32 BitInByte = BitOff & 7u;
          if (ByteOff != 0u) {
            EmitAddImm12(E, AddrSize == 8u, CSM_FALSE, A64_X0, A64_X0, ByteOff, CSM_FALSE);
          }
          EmitMovz(E, CSM_FALSE, A64_X3, (CSM_U16)(1u << BitInByte), 0);
          EmitMovz(E, CSM_FALSE, A64_X17, (CSM_U16)BitInByte, 0);
        } else {
          EmitLoadGpr(E, A64_X1, M.Reg, Size, HasRex);
          if (!Is64Op) {
            EmitSxt(E, CSM_TRUE, A64_X1, A64_X1, 32u); // Sign-extend 32-bit bit offset
          }
          EmitAsrImm(E, CSM_TRUE, A64_X2, A64_X1, 3u); // Exact floor(BitOff / 8)
          EmitAddReg(E, AddrSize == 8u, CSM_FALSE, A64_X0, A64_X0, A64_X2, A64_SH_LSL, 0);
          EmitUbfx(E, CSM_FALSE, A64_X17, A64_X1, 0u, 3u); // BitInByte = BitOff & 7
          EmitMovz(E, CSM_FALSE, A64_X3, 1u, 0);
          EmitShiftVar(E, CSM_FALSE, 0u, A64_X3, A64_X3, A64_X17); // X3 = 1 << BitInByte
        }
        // EmitTlbLookup preserves X3 (Mask) and X17 (BitInByte)!
        EmitTlbLookup(E, 1u, Kind != 0u);
        if (HasLock) {
          // Byte-granularity LDAXRB/STLXRB is always aligned and 100% SMP-atomic!
          if (!E->TsoActive) EmitDmbIsh(E);
          CSM_U32 LoopTop = E->Pos;
          EmitLdaxr(E, 0u, A64_X0, A64_X5);
          if (Kind == 1u) EmitOrrReg(E, CSM_FALSE, A64_X1, A64_X0, A64_X3);
          else if (Kind == 2u) EmitBicReg(E, CSM_FALSE, A64_X1, A64_X0, A64_X3);
          else EmitEorReg(E, CSM_FALSE, A64_X1, A64_X0, A64_X3, A64_SH_LSL, 0);
          EmitStlxr(E, 0u, A64_X4, A64_X1, A64_X5);
          EmitCbzRel(E, CSM_FALSE, CSM_TRUE, A64_X4, (CSM_S32)LoopTop - (CSM_S32)E->Pos);
          if (!E->TsoActive) EmitDmbIsh(E);
        } else {
          EmitHostLoad(E, A64_X0, 1u);
          if (Kind != 0u) {
            if (Kind == 1u) EmitOrrReg(E, CSM_FALSE, A64_X1, A64_X0, A64_X3);
            else if (Kind == 2u) EmitBicReg(E, CSM_FALSE, A64_X1, A64_X0, A64_X3);
            else EmitEorReg(E, CSM_FALSE, A64_X1, A64_X0, A64_X3, A64_SH_LSL, 0);
            EmitHostStore(E, A64_X1, 1u);
          }
        }
        EmitShiftVar(E, CSM_FALSE, 1u, A64_X2, A64_X0, A64_X17);
        EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 0u, 1u);
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    // 0F BC (BSF) & 0F BD (BSR) r32/64, r/m32/64
    if (!HasLock && (Op2 == 0xBCu || Op2 == 0xBDu)) {
      if (Has66 && !(E->Is64 && (Rex & 0x08u))) {
        return JIT_INSN_UNSUP;
      }
      X86_MODRM M;
      if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
        return JIT_INSN_UNSUP;
      }
      CSM_U32  Size    = ResolveOpSize(E->Is64, Rex, CSM_FALSE);
      CSM_BOOL Is64Op  = (Size == 8u);
      CSM_U64  NextRip = MaskRip(E->Is64, CurRip + Pos);
      if (M.Mod == 3u) {
        EmitLoadGpr(E, A64_X0, M.Rm, Size, HasRex);
      } else {
        EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
        EmitTlbLookup(E, Size, CSM_FALSE);
        EmitHostLoad(E, A64_X0, Size);
      }
      // If src == 0: ZF=1, dst unchanged. Else: ZF=0, dst = bit index.
      EmitEnsureFlagsClean(E);
      EmitCmpImm12(E, Is64Op, A64_X0, 0u);
      EmitCset(E, CSM_FALSE, A64_X2, A64_CC_EQ);
      EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 6u, 1u);
      CSM_U32 BrZero = E->Pos;
      EmitCbzRel(E, Is64Op, CSM_FALSE, A64_X0, 0);
      if (Op2 == 0xBCu) {
        EmitRbit(E, Is64Op, A64_X3, A64_X0);
        EmitClz(E, Is64Op, A64_X3, A64_X3);
      } else {
        EmitClz(E, Is64Op, A64_X3, A64_X0);
        EmitMovz(E, Is64Op, A64_X2, (CSM_U16)(Size * 8u - 1u), 0);
        EmitSubReg(E, Is64Op, CSM_FALSE, A64_X3, A64_X2, A64_X3, A64_SH_LSL, 0);
      }
      EmitStoreGpr(E, A64_X3, M.Reg, Size, HasRex);
      PatchBranchTo(E, BrZero, FIX_CBZ, E->Pos);
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    // Remaining 0F opcodes reject LOCK
    if (HasLock) {
      return JIT_INSN_UNSUP;
    }

    // 0F 80..8F : Jcc rel32 (terminates block)
    if (Op2 >= 0x80u && Op2 <= 0x8Fu) {
      if (Has66 || Pos + 4u > MaxLen) {
        return JIT_INSN_UNSUP;
      }
      CSM_S32 Rel = (CSM_S32)CsmReadLe32(Code + Pos);
      Pos += 4u;
      CSM_U64 FallRip   = MaskRip(E->Is64, CurRip + Pos);
      CSM_U64 TargetRip = MaskRip(E->Is64, FallRip + (CSM_U64)(CSM_S64)Rel);

      CSM_S32 A64Cc = JitTryMapNzcvToA64Cc(E->NzcvKind, Op2 & 0xFu);
      if (A64Cc >= 0) {
        JIT_CC_STATE SavedSt   = E->CcState;
        JIT_VIRT_CC  SavedVirt = E->VirtCc;
        CSM_U32 BrNotTaken = E->Pos;
        EmitBCondRel(E, (CSM_U32)(A64Cc ^ 1u), 0);
        EmitDirectExit(E, TargetRip, InsnsDone + 1u);
        PatchBranchTo(E, BrNotTaken, FIX_BCOND, E->Pos);
        E->CcState = SavedSt;
        E->VirtCc  = SavedVirt;
        EmitDirectExit(E, FallRip, InsnsDone + 1u);
      } else {
        EmitEnsureFlagsClean(E);
        EmitEvalX86Cc(E, Op2 & 0xFu);
        CSM_U32 BrNotTaken = E->Pos;
        EmitCbzRel(E, CSM_FALSE, CSM_FALSE, A64_X2, 0);
        EmitDirectExit(E, TargetRip, InsnsDone + 1u);
        PatchBranchTo(E, BrNotTaken, FIX_CBZ, E->Pos);
        EmitDirectExit(E, FallRip, InsnsDone + 1u);
      }
      *InsnLenOut = Pos;
      return JIT_INSN_TERM;
    }

    // 0F 40..4F : CMOVcc r32/64, r/m32/64
    if (Op2 >= 0x40u && Op2 <= 0x4Fu) {
      if (Has66 && !(E->Is64 && (Rex & 0x08u))) {
        return JIT_INSN_UNSUP;
      }
      X86_MODRM M;
      if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
        return JIT_INSN_UNSUP;
      }
      CSM_U32 OpSize  = ResolveOpSize(E->Is64, Rex, CSM_FALSE);
      CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);

      if (M.Mod == 3u) {
        CSM_S32 A64Cc = JitTryMapNzcvToA64Cc(E->NzcvKind, Op2 & 0xFu);
        if (A64Cc >= 0 && JitIsPinnedGpr(E, M.Reg) && JitIsPinnedGpr(E, M.Rm)) {
          // Branchless direct pinned-GPR CSEL on live hardware NZCV!
          CSM_U32 DstPin = kPinnedGpr[M.Reg & 15u];
          CSM_U32 SrcPin = kPinnedGpr[M.Rm & 15u];
          if (E->CcState == CC_ST_VIRTUAL && E->VirtCc.Valid &&
              E->VirtCc.NeedPrevCf && JitVirtCcUsesReg(&E->VirtCc, DstPin)) {
            // Flushing NeedPrevCf VirtCc invokes MaterializeFlagsStub (clobbers NZCV):
            // evaluate CSEL into X3 first using live NZCV, flush original DstPin, then move!
            EmitCsel(E, OpSize == 8u, A64_X3, SrcPin, DstPin, (CSM_U32)A64Cc);
            JitBeforeWriteA64Reg(E, DstPin);
            EmitMovReg(E, OpSize == 8u, DstPin, A64_X3);
          } else {
            JitBeforeWriteA64Reg(E, DstPin);
            EmitCsel(E, OpSize == 8u, DstPin, SrcPin, DstPin, (CSM_U32)A64Cc);
          }
        } else {
          EmitLoadGpr(E, A64_X0, M.Rm, OpSize, HasRex);
          EmitLoadGpr(E, A64_X1, M.Reg, OpSize, HasRex);
          if (A64Cc >= 0) {
            EmitCsel(E, OpSize == 8u, A64_X1, A64_X0, A64_X1, (CSM_U32)A64Cc);
          } else {
            EmitEnsureFlagsClean(E);
            EmitEvalX86Cc(E, Op2 & 0xFu);
            CSM_U32 SkipMove = E->Pos;
            EmitCbzRel(E, CSM_FALSE, CSM_FALSE, A64_X2, 0);
            EmitMovReg(E, OpSize == 8u, A64_X1, A64_X0);
            PatchBranchTo(E, SkipMove, FIX_CBZ, E->Pos);
          }
          EmitStoreGpr(E, A64_X1, M.Reg, OpSize, HasRex);
        }
      } else {
        // Load source unconditionally (faults even if cc is false — Intel SDM exact!)
        EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, OpSize, CSM_FALSE);
        EmitHostLoad(E, A64_X0, OpSize);
        CSM_S32 A64Cc = JitTryMapNzcvToA64Cc(E->NzcvKind, Op2 & 0xFu);
        if (A64Cc >= 0 && JitIsPinnedGpr(E, M.Reg)) {
          // Under HW MMU (or X5 CSE hit!), NZCV is still live -> direct CSEL!
          CSM_U32 DstPin = kPinnedGpr[M.Reg & 15u];
          if (E->CcState == CC_ST_VIRTUAL && E->VirtCc.Valid &&
              E->VirtCc.NeedPrevCf && JitVirtCcUsesReg(&E->VirtCc, DstPin)) {
            EmitCsel(E, OpSize == 8u, A64_X3, A64_X0, DstPin, (CSM_U32)A64Cc);
            JitBeforeWriteA64Reg(E, DstPin);
            EmitMovReg(E, OpSize == 8u, DstPin, A64_X3);
          } else {
            JitBeforeWriteA64Reg(E, DstPin);
            EmitCsel(E, OpSize == 8u, DstPin, A64_X0, DstPin, (CSM_U32)A64Cc);
          }
        } else {
          EmitLoadGpr(E, A64_X1, M.Reg, OpSize, HasRex);
          if (A64Cc >= 0) {
            EmitCsel(E, OpSize == 8u, A64_X1, A64_X0, A64_X1, (CSM_U32)A64Cc);
          } else {
            EmitEnsureFlagsClean(E);
            EmitEvalX86Cc(E, Op2 & 0xFu);
            CSM_U32 SkipMove = E->Pos;
            EmitCbzRel(E, CSM_FALSE, CSM_FALSE, A64_X2, 0);
            EmitMovReg(E, OpSize == 8u, A64_X1, A64_X0);
            PatchBranchTo(E, SkipMove, FIX_CBZ, E->Pos);
          }
          EmitStoreGpr(E, A64_X1, M.Reg, OpSize, HasRex);
        }
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    // 0F 90..9F : SETcc r/m8
    if (Op2 >= 0x90u && Op2 <= 0x9Fu) {
      X86_MODRM M;
      if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
        return JIT_INSN_UNSUP;
      }
      CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
      CSM_S32 A64Cc   = JitTryMapNzcvToA64Cc(E->NzcvKind, Op2 & 0xFu);
      if (A64Cc >= 0) {
        // Evaluate directly from live hardware NZCV BEFORE any TLB lookup! (X3 survives CalcEa + TlbLookup)
        EmitCset(E, CSM_FALSE, A64_X3, (CSM_U32)A64Cc);
        if (M.Mod == 3u) {
          EmitStoreGpr(E, A64_X3, M.Rm, 1u, HasRex);
        } else {
          EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
          EmitTlbLookup(E, 1u, CSM_TRUE);
          EmitHostStore(E, A64_X3, 1u);
        }
      } else if (M.Mod == 3u) {
        EmitEnsureFlagsClean(E);
        EmitEvalX86Cc(E, Op2 & 0xFu);
        EmitStoreGpr(E, A64_X2, M.Rm, 1u, HasRex);
      } else {
        EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
        EmitTlbLookup(E, 1u, CSM_TRUE);
        EmitEnsureFlagsClean(E);
        EmitEvalX86Cc(E, Op2 & 0xFu);
        EmitHostStore(E, A64_X2, 1u);
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    // 0F B6 / 0F B7 (MOVZX), 0F BE / 0F BF (MOVSX)
    if (Op2 == 0xB6u || Op2 == 0xB7u || Op2 == 0xBEu || Op2 == 0xBFu) {
      X86_MODRM M;
      if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
        return JIT_INSN_UNSUP;
      }
      CSM_U32 SrcSize = (Op2 == 0xB6u || Op2 == 0xBEu) ? 1u : 2u;
      CSM_BOOL Signed = (Op2 == 0xBEu || Op2 == 0xBFu);
      CSM_U32 DstSize = ResolveOpSize(E->Is64, Rex, Has66);
      CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);

      if ((DstSize == 4u || DstSize == 8u) && JitIsPinnedGpr(E, M.Reg)) {
        CSM_U32 DstPin = kPinnedGpr[M.Reg & 15u];
        JitBeforeWriteA64Reg(E, DstPin);
        if (M.Mod == 3u) {
          EmitLoadGpr(E, DstPin, M.Rm, SrcSize, HasRex);
        } else {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, SrcSize, CSM_FALSE);
          EmitHostLoad(E, DstPin, SrcSize);
          JitInvalidateMemCacheForX86(E, M.Reg);
        }
        if (Signed) {
          EmitSxt(E, DstSize == 8u, DstPin, DstPin, SrcSize * 8u);
        }
      } else {
        if (M.Mod == 3u) {
          EmitLoadGpr(E, A64_X3, M.Rm, SrcSize, HasRex);
        } else {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, SrcSize, CSM_FALSE);
          EmitHostLoad(E, A64_X3, SrcSize);
        }
        if (Signed) {
          EmitSxt(E, DstSize == 8u, A64_X3, A64_X3, SrcSize * 8u);
        }
        EmitStoreGpr(E, A64_X3, M.Reg, DstSize, HasRex);
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    // 0F AF : IMUL r32/64, r/m32/64
    if (Op2 == 0xAFu) {
      if (Has66 && !(E->Is64 && (Rex & 0x08u))) {
        return JIT_INSN_UNSUP;
      }
      X86_MODRM M;
      if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
        return JIT_INSN_UNSUP;
      }
      CSM_U32 OpSize  = ResolveOpSize(E->Is64, Rex, CSM_FALSE);
      CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
      if ((E->LiveFlags & (X86_FLAG_CF | X86_FLAG_OF)) == 0u && JitIsPinnedGpr(E, M.Reg)) {
        // Dead-flag direct pinned-GPR 1-instruction MUL!
        CSM_U32 DstPin = kPinnedGpr[M.Reg & 15u];
        CSM_U32 SrcReg;
        if (M.Mod == 3u) {
          SrcReg = kPinnedGpr[M.Rm & 15u];
        } else {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, OpSize, CSM_FALSE);
          EmitHostLoad(E, A64_X1, OpSize);
          SrcReg = A64_X1;
        }
        JitBeforeWriteA64Reg(E, DstPin);
        EmitMul(E, OpSize == 8u, DstPin, DstPin, SrcReg);
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }
      if (M.Mod == 3u) {
        EmitLoadGpr(E, A64_X1, M.Rm, OpSize, HasRex);
      } else {
        EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, OpSize, CSM_FALSE);
        EmitHostLoad(E, A64_X1, OpSize);
      }
      EmitLoadGpr(E, A64_X0, M.Reg, OpSize, HasRex);
      EmitEnsureFlagsClean(E);
      if (OpSize == 8u) {
        EmitMul(E, CSM_TRUE, A64_X3, A64_X0, A64_X1);
        EmitSmulh(E, A64_X2, A64_X0, A64_X1);
        EmitAsrImm(E, CSM_TRUE, A64_X4, A64_X3, 63u);
        EmitCmpReg(E, CSM_TRUE, A64_X2, A64_X4);
      } else {
        EmitSmull(E, A64_X3, A64_X0, A64_X1);
        EmitSxt(E, CSM_TRUE, A64_X2, A64_X3, 32u);
        EmitCmpReg(E, CSM_TRUE, A64_X3, A64_X2);
      }
      // CF = OF = (overflow ? 1 : 0)
      EmitCset(E, CSM_FALSE, A64_X2, A64_CC_NE);
      EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 0u, 1u);
      EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 11u, 1u);
      EmitStoreGpr(E, A64_X3, M.Reg, OpSize, HasRex);
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    return JIT_INSN_UNSUP;
  }

  // =========================================================================
  // 1-Byte Opcodes
  // =========================================================================

  // --- Native Page-Chunked REP String Operations (10-30 GB/s on Apple Silicon!) ---
  if (RepPrefix != 0u &&
      (Op == 0xA4u || Op == 0xA5u || Op == 0xAAu || Op == 0xABu ||
       Op == 0xA6u || Op == 0xA7u || Op == 0xAEu || Op == 0xAFu)) {
    if (SegPrefix != 0u || Has67) {
      return JIT_INSN_UNSUP;
    }
    CSM_BOOL A64 = E->Is64;
    CSM_U32 ElemSize = (Op == 0xA4u || Op == 0xAAu || Op == 0xA6u || Op == 0xAEu)
                           ? 1u
                           : ResolveOpSize(E->Is64, Rex, Has66);
    CSM_U32 ElemShift = (ElemSize == 8u) ? 3u : (ElemSize == 4u) ? 2u : (ElemSize == 2u) ? 1u : 0u;
    CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);

    // Flush any pending virtual flags before REP mutates RSI/RDI/RCX or terminates!
    JitFlushVirtCc(E);

    // Zero-count REP is an architectural no-op (no mem access, no DF check, no flags)!
    CSM_U32 BrZeroRcx = E->Pos;
    EmitCbzRel(E, A64, CSM_FALSE, A64_X25, 0);

    // Bail to interpreter if DF == 1 (bit 10 of RFLAGS)
    EmitBailIfBitSet(E, A64_X23, 10u);

    if (Op == 0xAAu || Op == 0xABu) {
      // REP STOSB/W/D/Q — 256-bit NEON bulk fills (STP Q0, Q0, [X5], #32 -> 32 bytes/insn!)
      EmitMovReg(E, A64, A64_X0, A64_X12); // X0 = RDI
      EmitTlbLookup(E, ElemSize, CSM_TRUE); // X5 = HostDst
      EmitLogicImmRaw(E, CSM_TRUE, 0u, 1u, 0u, 11u, A64_X3, A64_X0); // X3 = DstOff
      EmitMovz(E, CSM_TRUE, A64_X4, 4096u, 0);
      EmitSubReg(E, CSM_TRUE, CSM_FALSE, A64_X4, A64_X4, A64_X3, A64_SH_LSL, 0);
      if (ElemShift > 0u) {
        EmitLsrImm(E, CSM_TRUE, A64_X4, A64_X4, ElemShift);
      }
      EmitMovReg(E, A64, A64_X1, A64_X25); // X1 = RCX (zero-extended if 32-bit)
      EmitCmpReg(E, CSM_TRUE, A64_X4, A64_X1);
      CSM_U32 BrKeep = E->Pos;
      EmitBCondRel(E, A64_CC_LS, 0);
      EmitMovReg(E, CSM_TRUE, A64_X4, A64_X1);
      PatchBranchTo(E, BrKeep, FIX_BCOND, E->Pos);
      EmitMovReg(E, CSM_TRUE, A64_X2, A64_X4); // X2 = ChunkCount (elements)
      if (E->HwMmuActive) EmitBailIfZero(E, CSM_TRUE, A64_X4);

      // Replicate AL/AX/EAX/RAX across 128-bit V0 in 1 instruction!
      EmitDupGpr(E, ElemSize, 0u, A64_X24);
      if (ElemShift > 0u) {
        EmitLslImm(E, CSM_TRUE, A64_X4, A64_X4, ElemShift); // X4 = ChunkBytes
      }

      // 32-byte/iteration NEON loop (fault-atomic on iter 0; entire chunk is inside 1 4KiB page!)
      CSM_U32 Bulk32 = E->Pos;
      EmitCmpImm12(E, CSM_TRUE, A64_X4, 32u);
      CSM_U32 BrTo8 = E->Pos;
      EmitBCondRel(E, A64_CC_LO, 0);
      EmitStpQPost(E, 0u, 0u, A64_X5, 32);
      EmitSubImm12(E, CSM_TRUE, CSM_TRUE, A64_X4, A64_X4, 32u, CSM_FALSE);
      EmitBCondRel(E, A64_CC_NE, (CSM_S32)Bulk32 - (CSM_S32)E->Pos);
      CSM_U32 BrDone32 = E->Pos;
      EmitBRel(E, 0);

      // 8-byte scalar tail loop
      PatchBranchTo(E, BrTo8, FIX_BCOND, E->Pos);
      CSM_U32 Fill64Reg = A64_X24;
      if (ElemSize < 8u) {
        EmitFmovGprFromFp(E, CSM_TRUE, A64_X3, 0u); // X3 = 64-bit replicated pattern in 1 cycle!
        Fill64Reg = A64_X3;
      }
      CSM_U32 Tail8 = E->Pos;
      EmitCmpImm12(E, CSM_TRUE, A64_X4, 8u);
      CSM_U32 BrToElem = E->Pos;
      EmitBCondRel(E, A64_CC_LO, 0);
      EmitStrX(E, Fill64Reg, A64_X5, 0);
      EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X5, A64_X5, 8u, CSM_FALSE);
      EmitSubImm12(E, CSM_TRUE, CSM_TRUE, A64_X4, A64_X4, 8u, CSM_FALSE);
      EmitBCondRel(E, A64_CC_NE, (CSM_S32)Tail8 - (CSM_S32)E->Pos);

      CSM_U32 BrDone8 = E->Pos;
      if (ElemSize < 8u) {
        EmitBRel(E, 0);
        PatchBranchTo(E, BrToElem, FIX_BCOND, E->Pos);
        CSM_U32 ElemLoop = E->Pos;
        if (ElemSize == 1u)      EmitStrB(E, A64_X24, A64_X5, 0);
        else if (ElemSize == 2u) EmitStrH(E, A64_X24, A64_X5, 0);
        else                     EmitStrW(E, A64_X24, A64_X5, 0);
        EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X5, A64_X5, ElemSize, CSM_FALSE);
        EmitSubImm12(E, CSM_TRUE, CSM_TRUE, A64_X4, A64_X4, ElemSize, CSM_FALSE);
        EmitBCondRel(E, A64_CC_NE, (CSM_S32)ElemLoop - (CSM_S32)E->Pos);
        PatchBranchTo(E, BrDone8, FIX_B, E->Pos);
      } else {
        PatchBranchTo(E, BrToElem, FIX_BCOND, E->Pos);
      }
      PatchBranchTo(E, BrDone32, FIX_B, E->Pos);
      if (!E->TsoActive) EmitDmbIsh(E);

      EmitAddReg(E, A64, CSM_FALSE, A64_X12, A64_X12, A64_X2, A64_SH_LSL, ElemShift);
      EmitSubReg(E, A64, CSM_FALSE, A64_X25, A64_X25, A64_X2, A64_SH_LSL, 0);
      CSM_U32 BrFin = E->Pos;
      EmitCbzRel(E, A64, CSM_FALSE, A64_X25, 0);
      EmitDirectExit(E, CurRip, InsnsDone + 1u);
      CSM_U32 DoneLbl = E->Pos;
      PatchBranchTo(E, BrZeroRcx, FIX_CBZ, DoneLbl);
      PatchBranchTo(E, BrFin,     FIX_CBZ, DoneLbl);
      EmitDirectExit(E, NextRip, InsnsDone + 1u);
      *InsnLenOut = Pos;
      return JIT_INSN_TERM;
    }

    if (Op == 0xA4u || Op == 0xA5u) {
      // REP MOVSB/W/D/Q — 256-bit NEON bulk copies (LDP/STP Q0, Q1 -> 32 bytes/2 insns!)
      EmitMovReg(E, A64, A64_X0, A64_X11); // X0 = RSI
      EmitTlbLookup(E, ElemSize, CSM_FALSE); // X5 = HostSrc
      EmitLogicImmRaw(E, CSM_TRUE, 0u, 1u, 0u, 11u, A64_X1, A64_X0); // X1 = SrcOff
      EmitMovReg(E, CSM_TRUE, A64_X17, A64_X5); // X17 = HostSrc
      EmitMovz(E, CSM_TRUE, A64_X3, 4096u, 0);
      EmitSubReg(E, CSM_TRUE, CSM_FALSE, A64_X3, A64_X3, A64_X1, A64_SH_LSL, 0);
      if (ElemShift > 0u) EmitLsrImm(E, CSM_TRUE, A64_X3, A64_X3, ElemShift); // X3 = SrcChunk (preserved across TlbLookup!)

      EmitMovReg(E, A64, A64_X0, A64_X12); // X0 = RDI
      EmitTlbLookup(E, ElemSize, CSM_TRUE); // X5 = HostDst (preserves X3 and X17!)
      EmitLogicImmRaw(E, CSM_TRUE, 0u, 1u, 0u, 11u, A64_X1, A64_X0); // X1 = DstOff
      EmitMovz(E, CSM_TRUE, A64_X4, 4096u, 0);
      EmitSubReg(E, CSM_TRUE, CSM_FALSE, A64_X4, A64_X4, A64_X1, A64_SH_LSL, 0);
      if (ElemShift > 0u) EmitLsrImm(E, CSM_TRUE, A64_X4, A64_X4, ElemShift);

      EmitCmpReg(E, CSM_TRUE, A64_X4, A64_X3);
      CSM_U32 BrK1 = E->Pos;
      EmitBCondRel(E, A64_CC_LS, 0);
      EmitMovReg(E, CSM_TRUE, A64_X4, A64_X3);
      PatchBranchTo(E, BrK1, FIX_BCOND, E->Pos);

      EmitMovReg(E, A64, A64_X1, A64_X25);
      EmitCmpReg(E, CSM_TRUE, A64_X4, A64_X1);
      CSM_U32 BrK2 = E->Pos;
      EmitBCondRel(E, A64_CC_LS, 0);
      EmitMovReg(E, CSM_TRUE, A64_X4, A64_X1);
      PatchBranchTo(E, BrK2, FIX_BCOND, E->Pos);
      EmitMovReg(E, CSM_TRUE, A64_X2, A64_X4); // X2 = ChunkCount (elements)
      if (E->HwMmuActive) EmitBailIfZero(E, CSM_TRUE, A64_X4);

      if (ElemShift > 0u) {
        EmitLslImm(E, CSM_TRUE, A64_X4, A64_X4, ElemShift); // X4 = ChunkBytes
      }
      // Overlap check: X1 = HostDst - HostSrc (unsigned); safe for 32B NEON if X1 >= 32!
      EmitSubReg(E, CSM_TRUE, CSM_FALSE, A64_X1, A64_X5, A64_X17, A64_SH_LSL, 0);
      EmitCmpImm12(E, CSM_TRUE, A64_X1, 32u);
      CSM_U32 BrOv32 = E->Pos;
      EmitBCondRel(E, A64_CC_LO, 0);

      // 32-byte/iteration NEON loop (fault-atomic on iter 0!)
      CSM_U32 Bulk32 = E->Pos;
      EmitCmpImm12(E, CSM_TRUE, A64_X4, 32u);
      CSM_U32 BrTo8 = E->Pos;
      EmitBCondRel(E, A64_CC_LO, 0);
      EmitLdpQPost(E, 0u, 1u, A64_X17, 32);
      EmitStpQPost(E, 0u, 1u, A64_X5, 32);
      EmitSubImm12(E, CSM_TRUE, CSM_TRUE, A64_X4, A64_X4, 32u, CSM_FALSE);
      EmitBCondRel(E, A64_CC_NE, (CSM_S32)Bulk32 - (CSM_S32)E->Pos);
      CSM_U32 BrDone32 = E->Pos;
      EmitBRel(E, 0);

      // Overlap < 32 check for 8-byte loop (for ElemSize < 8 only; ElemSize == 8 IS element-wise!)
      PatchBranchTo(E, BrOv32, FIX_BCOND, E->Pos);
      CSM_U32 BrOv8 = 0u;
      if (ElemSize < 8u) {
        EmitCmpImm12(E, CSM_TRUE, A64_X1, 8u);
        BrOv8 = E->Pos;
        EmitBCondRel(E, A64_CC_LO, 0);
      }

      // 8-byte bulk / tail loop
      PatchBranchTo(E, BrTo8, FIX_BCOND, E->Pos);
      CSM_U32 Tail8 = E->Pos;
      EmitCmpImm12(E, CSM_TRUE, A64_X4, 8u);
      CSM_U32 BrToElem = E->Pos;
      EmitBCondRel(E, A64_CC_LO, 0);
      EmitLdrX(E, A64_X0, A64_X17, 0);
      EmitStrX(E, A64_X0, A64_X5, 0);
      EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X17, A64_X17, 8u, CSM_FALSE);
      EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X5, A64_X5, 8u, CSM_FALSE);
      EmitSubImm12(E, CSM_TRUE, CSM_TRUE, A64_X4, A64_X4, 8u, CSM_FALSE);
      EmitBCondRel(E, A64_CC_NE, (CSM_S32)Tail8 - (CSM_S32)E->Pos);

      if (ElemSize < 8u) {
        CSM_U32 BrDone8 = E->Pos;
        EmitBRel(E, 0);
        CSM_U32 ElemStart = E->Pos;
        PatchBranchTo(E, BrOv8,    FIX_BCOND, ElemStart);
        PatchBranchTo(E, BrToElem, FIX_BCOND, ElemStart);
        CSM_U32 ElemLoop = E->Pos;
        if (ElemSize == 1u)      { EmitLdrB(E, A64_X0, A64_X17, 0); EmitStrB(E, A64_X0, A64_X5, 0); }
        else if (ElemSize == 2u) { EmitLdrH(E, A64_X0, A64_X17, 0); EmitStrH(E, A64_X0, A64_X5, 0); }
        else                     { EmitLdrW(E, A64_X0, A64_X17, 0); EmitStrW(E, A64_X0, A64_X5, 0); }
        EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X17, A64_X17, ElemSize, CSM_FALSE);
        EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X5, A64_X5, ElemSize, CSM_FALSE);
        EmitSubImm12(E, CSM_TRUE, CSM_TRUE, A64_X4, A64_X4, ElemSize, CSM_FALSE);
        EmitBCondRel(E, A64_CC_NE, (CSM_S32)ElemLoop - (CSM_S32)E->Pos);
        PatchBranchTo(E, BrDone8, FIX_B, E->Pos);
      } else {
        PatchBranchTo(E, BrToElem, FIX_BCOND, E->Pos);
      }
      PatchBranchTo(E, BrDone32, FIX_B, E->Pos);
      if (!E->TsoActive) EmitDmbIsh(E);

      EmitAddReg(E, A64, CSM_FALSE, A64_X11, A64_X11, A64_X2, A64_SH_LSL, ElemShift);
      EmitAddReg(E, A64, CSM_FALSE, A64_X12, A64_X12, A64_X2, A64_SH_LSL, ElemShift);
      EmitSubReg(E, A64, CSM_FALSE, A64_X25, A64_X25, A64_X2, A64_SH_LSL, 0);
      CSM_U32 BrFin = E->Pos;
      EmitCbzRel(E, A64, CSM_FALSE, A64_X25, 0);
      EmitDirectExit(E, CurRip, InsnsDone + 1u);
      CSM_U32 DoneLbl = E->Pos;
      PatchBranchTo(E, BrZeroRcx, FIX_CBZ, DoneLbl);
      PatchBranchTo(E, BrFin,     FIX_CBZ, DoneLbl);
      EmitDirectExit(E, NextRip, InsnsDone + 1u);
      *InsnLenOut = Pos;
      return JIT_INSN_TERM;
    }

    if (Op == 0xA6u || Op == 0xA7u) {
      // REPE/REPNE CMPSB/W/D/Q (#3 & #7 in Win7 boot: 175M+ hits!)
      EmitMovReg(E, A64, A64_X0, A64_X11);
      EmitTlbLookup(E, ElemSize, CSM_FALSE);
      EmitLogicImmRaw(E, CSM_TRUE, 0u, 1u, 0u, 11u, A64_X1, A64_X0);
      EmitMovReg(E, CSM_TRUE, A64_X17, A64_X5); // HostSrc
      EmitMovz(E, CSM_TRUE, A64_X3, 4096u, 0);
      EmitSubReg(E, CSM_TRUE, CSM_FALSE, A64_X3, A64_X3, A64_X1, A64_SH_LSL, 0);
      if (ElemShift > 0u) EmitLsrImm(E, CSM_TRUE, A64_X3, A64_X3, ElemShift); // X3 = SrcChunk

      EmitMovReg(E, A64, A64_X0, A64_X12);
      EmitTlbLookup(E, ElemSize, CSM_FALSE); // X5 = HostDst (preserves X3 & X17!)
      EmitLogicImmRaw(E, CSM_TRUE, 0u, 1u, 0u, 11u, A64_X1, A64_X0);
      EmitMovz(E, CSM_TRUE, A64_X4, 4096u, 0);
      EmitSubReg(E, CSM_TRUE, CSM_FALSE, A64_X4, A64_X4, A64_X1, A64_SH_LSL, 0);
      if (ElemShift > 0u) EmitLsrImm(E, CSM_TRUE, A64_X4, A64_X4, ElemShift);

      EmitCmpReg(E, CSM_TRUE, A64_X4, A64_X3);
      CSM_U32 BrK1 = E->Pos;
      EmitBCondRel(E, A64_CC_LS, 0);
      EmitMovReg(E, CSM_TRUE, A64_X4, A64_X3);
      PatchBranchTo(E, BrK1, FIX_BCOND, E->Pos);

      EmitMovReg(E, A64, A64_X1, A64_X25);
      EmitCmpReg(E, CSM_TRUE, A64_X4, A64_X1);
      CSM_U32 BrK2 = E->Pos;
      EmitBCondRel(E, A64_CC_LS, 0);
      EmitMovReg(E, CSM_TRUE, A64_X4, A64_X1);
      PatchBranchTo(E, BrK2, FIX_BCOND, E->Pos);

      if (E->HwMmuActive) EmitBailIfZero(E, CSM_TRUE, A64_X4);
      EmitMovReg(E, CSM_TRUE, A64_X2, A64_X4); // X2 = OrigChunk, X4 = Remaining
      EmitMovz(E, CSM_FALSE, A64_X0, 0u, 0);   // X0 = StoppedEarly = 0

      CSM_U32 BrBulkExactDone = 0xFFFFFFFFu;
      if (ElemSize == 1u && RepPrefix == 0xF3u) {
        // 8-byte bulk fastpath for REPE CMPSB!
        CSM_U32 Bulk8 = E->Pos;
        EmitCmpImm12(E, CSM_TRUE, A64_X4, 8u);
        CSM_U32 BrToByte1 = E->Pos;
        EmitBCondRel(E, A64_CC_LO, 0);
        EmitLdrX(E, A64_X1, A64_X17, 0);
        EmitLdrX(E, A64_X3, A64_X5, 0);
        EmitCmpReg(E, CSM_TRUE, A64_X1, A64_X3);
        CSM_U32 BrToByte2 = E->Pos;
        EmitBCondRel(E, A64_CC_NE, 0);
        EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X17, A64_X17, 8u, CSM_FALSE);
        EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X5, A64_X5, 8u, CSM_FALSE);
        EmitSubImm12(E, CSM_TRUE, CSM_TRUE, A64_X4, A64_X4, 8u, CSM_FALSE);
        EmitBCondRel(E, A64_CC_NE, (CSM_S32)Bulk8 - (CSM_S32)E->Pos);
        // All bytes matched! (0, 0) produces identical CMP flags to any equal byte pair (a, a).
        EmitMovz(E, CSM_TRUE, A64_X1, 0u, 0);
        EmitMovz(E, CSM_TRUE, A64_X3, 0u, 0);
        BrBulkExactDone = E->Pos;
        EmitBRel(E, 0);
        PatchBranchTo(E, BrToByte1, FIX_BCOND, E->Pos);
        PatchBranchTo(E, BrToByte2, FIX_BCOND, E->Pos);
      }

      CSM_U32 CmpLoop = E->Pos;
      if (ElemSize == 1u)      { EmitLdrB(E, A64_X1, A64_X17, 0); EmitLdrB(E, A64_X3, A64_X5, 0); }
      else if (ElemSize == 2u) { EmitLdrH(E, A64_X1, A64_X17, 0); EmitLdrH(E, A64_X3, A64_X5, 0); }
      else if (ElemSize == 4u) { EmitLdrW(E, A64_X1, A64_X17, 0); EmitLdrW(E, A64_X3, A64_X5, 0); }
      else                     { EmitLdrX(E, A64_X1, A64_X17, 0); EmitLdrX(E, A64_X3, A64_X5, 0); }
      EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X17, A64_X17, ElemSize, CSM_FALSE);
      EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X5, A64_X5, ElemSize, CSM_FALSE);
      EmitSubImm12(E, CSM_TRUE, CSM_FALSE, A64_X4, A64_X4, 1u, CSM_FALSE);
      EmitCmpReg(E, ElemSize == 8u, A64_X1, A64_X3);
      CSM_U32 BrStop = E->Pos;
      EmitBCondRel(E, (RepPrefix == 0xF3u) ? A64_CC_NE : A64_CC_EQ, 0);
      EmitCbzRel(E, CSM_TRUE, CSM_TRUE, A64_X4, (CSM_S32)CmpLoop - (CSM_S32)E->Pos);
      CSM_U32 BrAfter = E->Pos;
      EmitBRel(E, 0);

      PatchBranchTo(E, BrStop, FIX_BCOND, E->Pos);
      EmitMovz(E, CSM_FALSE, A64_X0, 1u, 0); // StoppedEarly = 1

      CSM_U32 AfterCmp = E->Pos;
      PatchBranchTo(E, BrAfter, FIX_B, AfterCmp);
      if (BrBulkExactDone != 0xFFFFFFFFu) {
        PatchBranchTo(E, BrBulkExactDone, FIX_B, AfterCmp);
      }

      // DoneElems = X2 - X4 -> X4; update RSI/RDI/RCX BEFORE EmitAluOp (which clobbers X2, X4, X17 and preserves X0!)
      EmitSubReg(E, CSM_TRUE, CSM_FALSE, A64_X4, A64_X2, A64_X4, A64_SH_LSL, 0);
      EmitAddReg(E, A64, CSM_FALSE, A64_X11, A64_X11, A64_X4, A64_SH_LSL, ElemShift);
      EmitAddReg(E, A64, CSM_FALSE, A64_X12, A64_X12, A64_X4, A64_SH_LSL, ElemShift);
      EmitSubReg(E, A64, CSM_FALSE, A64_X25, A64_X25, A64_X4, A64_SH_LSL, 0);

      // Materialize exact OSZAPC flags ONCE on final compared pair (X1, X3)!
      CSM_U32 SavedLive = E->LiveFlags;
      E->LiveFlags = X86_FLAGS_OSZAPC;
      EmitAluOp(E, 7u, ElemSize, A64_X17, A64_X1, A64_X3);
      E->LiveFlags = SavedLive;

      CSM_U32 BrStopExit = E->Pos;
      EmitCbzRel(E, CSM_FALSE, CSM_TRUE, A64_X0, 0); // StoppedEarly -> NextRip
      CSM_U32 BrRcxDone = E->Pos;
      EmitCbzRel(E, A64, CSM_FALSE, A64_X25, 0);     // RCX == 0 -> NextRip
      EmitDirectExit(E, CurRip, InsnsDone + 1u);
      CSM_U32 DoneLbl = E->Pos;
      PatchBranchTo(E, BrZeroRcx,  FIX_CBZ, DoneLbl);
      PatchBranchTo(E, BrStopExit, FIX_CBZ, DoneLbl);
      PatchBranchTo(E, BrRcxDone,  FIX_CBZ, DoneLbl);
      EmitDirectExit(E, NextRip, InsnsDone + 1u);
      *InsnLenOut = Pos;
      return JIT_INSN_TERM;
    }

    // REPE/REPNE SCASB/W/D/Q (0xAE / 0xAF)
    {
      EmitMovReg(E, A64, A64_X0, A64_X12);
      EmitTlbLookup(E, ElemSize, CSM_FALSE); // X5 = HostDst
      EmitLogicImmRaw(E, CSM_TRUE, 0u, 1u, 0u, 11u, A64_X3, A64_X0); // X3 = DstOff
      EmitMovz(E, CSM_TRUE, A64_X4, 4096u, 0);
      EmitSubReg(E, CSM_TRUE, CSM_FALSE, A64_X4, A64_X4, A64_X3, A64_SH_LSL, 0);
      if (ElemShift > 0u) EmitLsrImm(E, CSM_TRUE, A64_X4, A64_X4, ElemShift);
      EmitMovReg(E, A64, A64_X1, A64_X25);
      EmitCmpReg(E, CSM_TRUE, A64_X4, A64_X1);
      CSM_U32 BrKeep = E->Pos;
      EmitBCondRel(E, A64_CC_LS, 0);
      EmitMovReg(E, CSM_TRUE, A64_X4, A64_X1);
      PatchBranchTo(E, BrKeep, FIX_BCOND, E->Pos);

      if (E->HwMmuActive) EmitBailIfZero(E, CSM_TRUE, A64_X4);
      EmitMovReg(E, CSM_TRUE, A64_X2, A64_X4); // X2 = OrigChunk, X4 = Remaining
      EmitMovz(E, CSM_FALSE, A64_X0, 0u, 0);   // X0 = StoppedEarly = 0
      EmitLoadGpr(E, A64_X1, X86_RAX, ElemSize, HasRex); // X1 = AL/AX/EAX/RAX

      CSM_U32 ScanLoop = E->Pos;
      if (ElemSize == 1u)      EmitLdrB(E, A64_X3, A64_X5, 0);
      else if (ElemSize == 2u) EmitLdrH(E, A64_X3, A64_X5, 0);
      else if (ElemSize == 4u) EmitLdrW(E, A64_X3, A64_X5, 0);
      else                     EmitLdrX(E, A64_X3, A64_X5, 0);
      EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X5, A64_X5, ElemSize, CSM_FALSE);
      EmitSubImm12(E, CSM_TRUE, CSM_FALSE, A64_X4, A64_X4, 1u, CSM_FALSE);
      EmitCmpReg(E, ElemSize == 8u, A64_X1, A64_X3);
      CSM_U32 BrStop = E->Pos;
      EmitBCondRel(E, (RepPrefix == 0xF3u) ? A64_CC_NE : A64_CC_EQ, 0);
      EmitCbzRel(E, CSM_TRUE, CSM_TRUE, A64_X4, (CSM_S32)ScanLoop - (CSM_S32)E->Pos);
      CSM_U32 BrAfter = E->Pos;
      EmitBRel(E, 0);

      PatchBranchTo(E, BrStop, FIX_BCOND, E->Pos);
      EmitMovz(E, CSM_FALSE, A64_X0, 1u, 0);

      PatchBranchTo(E, BrAfter, FIX_B, E->Pos);
      EmitSubReg(E, CSM_TRUE, CSM_FALSE, A64_X4, A64_X2, A64_X4, A64_SH_LSL, 0);
      EmitAddReg(E, A64, CSM_FALSE, A64_X12, A64_X12, A64_X4, A64_SH_LSL, ElemShift);
      EmitSubReg(E, A64, CSM_FALSE, A64_X25, A64_X25, A64_X4, A64_SH_LSL, 0);

      CSM_U32 SavedLive = E->LiveFlags;
      E->LiveFlags = X86_FLAGS_OSZAPC;
      EmitAluOp(E, 7u, ElemSize, A64_X17, A64_X1, A64_X3);
      E->LiveFlags = SavedLive;
      CSM_U32 BrStopExit = E->Pos;
      EmitCbzRel(E, CSM_FALSE, CSM_TRUE, A64_X0, 0);
      CSM_U32 BrRcxDone = E->Pos;
      EmitCbzRel(E, A64, CSM_FALSE, A64_X25, 0);
      EmitDirectExit(E, CurRip, InsnsDone + 1u);
      CSM_U32 DoneLbl = E->Pos;
      PatchBranchTo(E, BrZeroRcx,  FIX_CBZ, DoneLbl);
      PatchBranchTo(E, BrStopExit, FIX_CBZ, DoneLbl);
      PatchBranchTo(E, BrRcxDone,  FIX_CBZ, DoneLbl);
      EmitDirectExit(E, NextRip, InsnsDone + 1u);
      *InsnLenOut = Pos;
      return JIT_INSN_TERM;
    }
  }

  // Only specific 1-byte opcodes permit LOCK (memory ALU, 81/83, 87 XCHG, FF INC/DEC)
  if (HasLock) {
    CSM_BOOL LockOk = ((Op < 0x40u) && ((Op & 7u) == 1u) && ((Op >> 3) != 7u)) ||
                      (Op == 0x81u || Op == 0x83u || Op == 0x87u || Op == 0xFFu);
    if (!LockOk) {
      return JIT_INSN_UNSUP;
    }
  }

  // 0xFA : CLI (Ring 0 fast-path: clears IF bit 9 of X23 in 1 instruction — 512K+ hits!)
  if (Op == 0xFAu && !E->Cpl3) {
    EmitBfi(E, CSM_TRUE, A64_X23, A64_XZR, 9u, 1u);
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0xFC (CLD), 0xFD (STD), 0xF8 (CLC), 0xF9 (STC), 0xF5 (CMC) — 25M+ hits!
  if (Op == 0xFCu || Op == 0xFDu || Op == 0xF8u || Op == 0xF9u || Op == 0xF5u) {
    if (Op == 0xFCu) {
      EmitMovz(E, CSM_FALSE, A64_X2, (CSM_U16)X86_FLAG_DF, 0);
      EmitBicReg(E, CSM_TRUE, A64_X23, A64_X23, A64_X2);
    } else if (Op == 0xFDu) {
      EmitMovz(E, CSM_FALSE, A64_X2, (CSM_U16)X86_FLAG_DF, 0);
      EmitOrrReg(E, CSM_TRUE, A64_X23, A64_X23, A64_X2);
    } else if (Op == 0xF8u) {
      EmitEnsureFlagsClean(E);
      EmitBfi(E, CSM_TRUE, A64_X23, A64_XZR, 0u, 1u); // CF = 0
    } else if (Op == 0xF9u) {
      EmitEnsureFlagsClean(E);
      EmitLogicImmRaw(E, CSM_TRUE, 1u, 1u, 0u, 0u, A64_X23, A64_X23); // ORR X23, X23, #1
    } else {
      EmitEnsureFlagsClean(E);
      EmitLogicImmRaw(E, CSM_TRUE, 2u, 1u, 0u, 0u, A64_X23, A64_X23); // EOR X23, X23, #1
    }
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0xC9 : LEAVE (fault-atomic: load [RBP] before mutating RSP/RBP!)
  if (Op == 0xC9u && !Has66) {
    CSM_U32 StackSize = E->Is64 ? 8u : 4u;
    JitBeforeWriteA64Reg(E, A64_X28);
    JitBeforeWriteA64Reg(E, A64_X10);
    EmitMovReg(E, E->Is64, A64_X0, A64_X10); // X0 = RBP (pinned X10)
    EmitTlbLookup(E, StackSize, CSM_FALSE);
    EmitHostLoad(E, A64_X3, StackSize);
    EmitAddImm12(E, E->Is64, CSM_FALSE, A64_X28, A64_X0, StackSize, CSM_FALSE);
    EmitMovReg(E, E->Is64, A64_X10, A64_X3);
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0x90 : NOP (and PAUSE F3 90; note 41 90 = XCHG R8D, EAX when REX.B=1!)
  if (Op == 0x90u && !(Rex & 0x01u)) {
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0x90..0x97 (when Reg != 0) : XCHG rAX, r16/32/64
  if (Op >= 0x90u && Op <= 0x97u) {
    CSM_U32 Reg  = (CSM_U32)(Op & 7u) | ((Rex & 0x01u) ? 8u : 0u);
    CSM_U32 Size = ResolveOpSize(E->Is64, Rex, Has66);
    EmitLoadGpr(E, A64_X0, X86_RAX, Size, HasRex);
    EmitLoadGpr(E, A64_X1, Reg, Size, HasRex);
    EmitStoreGpr(E, A64_X1, X86_RAX, Size, HasRex);
    EmitStoreGpr(E, A64_X0, Reg, Size, HasRex);
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0x87 : [LOCK] XCHG r/m16/32/64, r16/32/64 (memory XCHG always has implicit LOCK!)
  if (Op == 0x87u) {
    X86_MODRM M;
    if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
      return JIT_INSN_UNSUP;
    }
    CSM_U32 Size = ResolveOpSize(E->Is64, Rex, Has66);
    if (M.Mod == 3u) {
      if (HasLock) return JIT_INSN_UNSUP;
      EmitLoadGpr(E, A64_X0, M.Rm, Size, HasRex);
      EmitLoadGpr(E, A64_X1, M.Reg, Size, HasRex);
      EmitStoreGpr(E, A64_X1, M.Rm, Size, HasRex);
      EmitStoreGpr(E, A64_X0, M.Reg, Size, HasRex);
    } else {
      if (Size != 4u && Size != 8u) {
        return JIT_INSN_UNSUP;
      }
      CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
      CSM_U32 SzCode  = (Size == 8u) ? 3u : 2u;
      EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
      EmitTlbLookup(E, Size, CSM_TRUE);
      EmitBailIfUnaligned(E, A64_X5, Size);
      EmitLoadGpr(E, A64_X1, M.Reg, Size, HasRex);
      if (!E->TsoActive) EmitDmbIsh(E);
      CSM_U32 LoopTop = E->Pos;
      EmitLdaxr(E, SzCode, A64_X0, A64_X5);
      EmitStlxr(E, SzCode, A64_X4, A64_X1, A64_X5);
      EmitCbzRel(E, CSM_FALSE, CSM_TRUE, A64_X4, (CSM_S32)LoopTop - (CSM_S32)E->Pos);
      if (!E->TsoActive) EmitDmbIsh(E);
      EmitStoreGpr(E, A64_X0, M.Reg, Size, HasRex);
    }
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0x98 : CWDE / CDQE (no flags; pinned RAX = X24)
  if (Op == 0x98u && !Has66) {
    JitBeforeWriteA64Reg(E, A64_X24);
    if (E->Is64 && (Rex & 0x08u)) {
      EmitSxt(E, CSM_TRUE, A64_X24, A64_X24, 32u);
    } else {
      EmitSxt(E, CSM_FALSE, A64_X24, A64_X24, 16u);
    }
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0x99 : CDQ / CQO (no flags; pinned RAX = X24, RDX = X26)
  if (Op == 0x99u && !Has66) {
    JitBeforeWriteA64Reg(E, A64_X26);
    if (E->Is64 && (Rex & 0x08u)) {
      EmitAsrImm(E, CSM_TRUE, A64_X26, A64_X24, 63u);
    } else {
      EmitAsrImm(E, CSM_FALSE, A64_X26, A64_X24, 31u);
    }
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0x40..0x4F : INC/DEC r32 in 32-bit mode (in 64-bit mode these were consumed as REX)
  if (!E->Is64 && Op >= 0x40u && Op <= 0x4Fu) {
    CSM_U32  Reg       = (CSM_U32)(Op & 7u);
    CSM_BOOL IsDec     = (Op >= 0x48u);
    CSM_U32  OpSize    = Has66 ? 2u : 4u;
    CSM_BOOL NeedFlags = ((E->LiveFlags & X86_FLAGS_OSZAP) != 0u);
    if (OpSize == 4u) {
      CSM_U32 Pin = kPinnedGpr[Reg];
      if (!NeedFlags) {
        JitBeforeWriteA64Reg(E, Pin);
        if (IsDec) EmitSubImm12(E, CSM_FALSE, CSM_FALSE, Pin, Pin, 1u, CSM_FALSE);
        else       EmitAddImm12(E, CSM_FALSE, CSM_FALSE, Pin, Pin, 1u, CSM_FALSE);
      } else {
        CSM_BOOL NeedPrevCf = CSM_FALSE;
        if ((E->LiveFlags & X86_FLAG_CF) != 0u) {
          JitPreserveCfForIncDec(E, CSM_TRUE, &NeedPrevCf);
        } else {
          JitDiscardVirtCc(E);
        }
        JitInvalidateMemCacheForX86(E, Reg);
        if (IsDec) EmitSubImm12(E, CSM_FALSE, CSM_TRUE, Pin, Pin, 1u, CSM_FALSE);
        else       EmitAddImm12(E, CSM_FALSE, CSM_TRUE, Pin, Pin, 1u, CSM_FALSE);
        CsmZeroMem(&E->VirtCc, sizeof(E->VirtCc));
        E->VirtCc.Valid      = CSM_TRUE;
        E->VirtCc.Kind       = IsDec ? CC_OP_DEC : CC_OP_INC;
        E->VirtCc.Size       = 4u;
        E->VirtCc.InPlace    = CSM_TRUE;
        E->VirtCc.HasImmB    = CSM_TRUE;
        E->VirtCc.NeedPrevCf = NeedPrevCf;
        E->VirtCc.ResReg     = (CSM_U8)Pin;
        E->VirtCc.ImmB       = 1ULL;
        E->CcState           = CC_ST_VIRTUAL;
        E->NzcvKind          = NZCV_INCDEC;
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }
    EmitLoadGpr(E, A64_X0, Reg, OpSize, CSM_FALSE);
    if (!NeedFlags) {
      if (IsDec) EmitSubImm12(E, CSM_FALSE, CSM_FALSE, A64_X3, A64_X0, 1u, CSM_FALSE);
      else       EmitAddImm12(E, CSM_FALSE, CSM_FALSE, A64_X3, A64_X0, 1u, CSM_FALSE);
    } else {
      CSM_BOOL DummyPrevCf = CSM_FALSE;
      JitPreserveCfForIncDec(E, CSM_FALSE, &DummyPrevCf);
      EmitMovImm32(E, A64_X1, 1u);
      EmitLslImm(E, CSM_FALSE, A64_X2, A64_X0, 16u);
      EmitLslImm(E, CSM_FALSE, A64_X4, A64_X1, 16u);
      if (IsDec) EmitSubReg(E, CSM_FALSE, CSM_TRUE, A64_X3, A64_X2, A64_X4, A64_SH_LSL, 0);
      else       EmitAddReg(E, CSM_FALSE, CSM_TRUE, A64_X3, A64_X2, A64_X4, A64_SH_LSL, 0);
      EmitLsrImm(E, CSM_FALSE, A64_X3, A64_X3, 16u);
      EmitDeferCc(E, IsDec ? CC_OP_DEC : CC_OP_INC, OpSize, A64_X3, A64_X0, A64_X1);
      E->NzcvKind = NZCV_INCDEC;
    }
    EmitStoreGpr(E, A64_X3, Reg, OpSize, CSM_FALSE);
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0x50..0x57 : PUSH r64 (64-bit) / PUSH r32 (32-bit)
  if (Op >= 0x50u && Op <= 0x57u) {
    if (Has66) {
      return JIT_INSN_UNSUP;
    }
    CSM_U32 Reg = (CSM_U32)(Op & 7u) | ((Rex & 0x01u) ? 8u : 0u);
    if (JitIsPinnedGpr(E, Reg)) {
      EmitPushReg(E, kPinnedGpr[Reg & 15u]);
    } else {
      EmitLoadGpr(E, A64_X3, Reg, E->Is64 ? 8u : 4u, HasRex);
      EmitPushX3(E);
    }
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0x58..0x5F : POP r64 (64-bit) / POP r32 (32-bit)
  if (Op >= 0x58u && Op <= 0x5Fu) {
    if (Has66) {
      return JIT_INSN_UNSUP;
    }
    CSM_U32 Reg       = (CSM_U32)(Op & 7u) | ((Rex & 0x01u) ? 8u : 0u);
    CSM_U32 StackSize = E->Is64 ? 8u : 4u;
    JitBeforeWriteA64Reg(E, A64_X28);
    if (JitIsPinnedGpr(E, Reg) && (Reg & 15u) != X86_RSP) {
      CSM_U32 DstPin = kPinnedGpr[Reg & 15u];
      JitBeforeWriteA64Reg(E, DstPin);
      EmitMovReg(E, E->Is64, A64_X0, A64_X28);
      EmitTlbLookup(E, StackSize, CSM_FALSE);
      EmitHostLoad(E, DstPin, StackSize);
      EmitAddImm12(E, E->Is64, CSM_FALSE, A64_X28, A64_X0, StackSize, CSM_FALSE);
    } else {
      EmitMovReg(E, E->Is64, A64_X0, A64_X28);
      EmitTlbLookup(E, StackSize, CSM_FALSE);
      EmitHostLoad(E, A64_X3, StackSize);
      EmitAddImm12(E, E->Is64, CSM_FALSE, A64_X28, A64_X0, StackSize, CSM_FALSE);
      // Store popped value AFTER RSP increment (satisfies POP RSP!)
      EmitStoreGpr(E, A64_X3, Reg, StackSize, HasRex);
    }
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0x6A (PUSH imm8) / 0x68 (PUSH imm32)
  if (Op == 0x6Au || Op == 0x68u) {
    if (Has66) {
      return JIT_INSN_UNSUP;
    }
    CSM_U64 Imm;
    if (Op == 0x6Au) {
      if (Pos + 1u > MaxLen) return JIT_INSN_UNSUP;
      Imm = (CSM_U64)(CSM_S64)(CSM_S8)Code[Pos++];
    } else {
      if (Pos + 4u > MaxLen) return JIT_INSN_UNSUP;
      Imm = (CSM_U64)(CSM_S64)(CSM_S32)CsmReadLe32(Code + Pos);
      Pos += 4u;
    }
    if (!E->Is64) {
      Imm &= 0xFFFFFFFFULL;
    }
    EmitMovImm64(E, A64_X3, Imm);
    EmitPushX3(E);
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0x63 : MOVSXD r64, r/m32 (64-bit mode only!)
  if (Op == 0x63u && E->Is64) {
    X86_MODRM M;
    if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
      return JIT_INSN_UNSUP;
    }
    CSM_U32 DstSize = ResolveOpSize(E->Is64, Rex, Has66);
    CSM_U32 SrcSize = (DstSize == 2u) ? 2u : 4u;
    CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
    if ((DstSize == 4u || DstSize == 8u) && JitIsPinnedGpr(E, M.Reg)) {
      CSM_U32 DstPin = kPinnedGpr[M.Reg & 15u];
      JitBeforeWriteA64Reg(E, DstPin);
      if (M.Mod == 3u) {
        if (JitIsPinnedGpr(E, M.Rm)) {
          CSM_U32 SrcPin = kPinnedGpr[M.Rm & 15u];
          if (DstSize == 8u) EmitSxt(E, CSM_TRUE, DstPin, SrcPin, 32u);
          else               EmitMovReg(E, CSM_FALSE, DstPin, SrcPin);
        } else {
          EmitLoadGpr(E, DstPin, M.Rm, SrcSize, HasRex);
          if (DstSize == 8u) EmitSxt(E, CSM_TRUE, DstPin, DstPin, 32u);
        }
      } else {
        EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, SrcSize, CSM_FALSE);
        EmitHostLoad(E, DstPin, SrcSize);
        JitInvalidateMemCacheForX86(E, M.Reg);
        if (DstSize == 8u) EmitSxt(E, CSM_TRUE, DstPin, DstPin, 32u);
      }
    } else {
      if (M.Mod == 3u) {
        EmitLoadGpr(E, A64_X3, M.Rm, SrcSize, HasRex);
      } else {
        EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, SrcSize, CSM_FALSE);
        EmitHostLoad(E, A64_X3, SrcSize);
      }
      if (DstSize == 8u) {
        EmitSxt(E, CSM_TRUE, A64_X3, A64_X3, 32u);
      }
      EmitStoreGpr(E, A64_X3, M.Reg, DstSize, HasRex);
    }
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0x69 (IMUL r, r/m, imm32) / 0x6B (IMUL r, r/m, imm8)
  if (Op == 0x69u || Op == 0x6Bu) {
    if (Has66 && !(E->Is64 && (Rex & 0x08u))) {
      return JIT_INSN_UNSUP;
    }
    X86_MODRM M;
    if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
      return JIT_INSN_UNSUP;
    }
    CSM_U64 Imm;
    if (Op == 0x6Bu) {
      if (Pos + 1u > MaxLen) return JIT_INSN_UNSUP;
      Imm = (CSM_U64)(CSM_S64)(CSM_S8)Code[Pos++];
    } else {
      if (Pos + 4u > MaxLen) return JIT_INSN_UNSUP;
      Imm = (CSM_U64)(CSM_S64)(CSM_S32)CsmReadLe32(Code + Pos);
      Pos += 4u;
    }
    CSM_U32 OpSize  = ResolveOpSize(E->Is64, Rex, CSM_FALSE);
    CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
    if ((E->LiveFlags & (X86_FLAG_CF | X86_FLAG_OF)) == 0u && JitIsPinnedGpr(E, M.Reg)) {
      CSM_U32 DstPin = kPinnedGpr[M.Reg & 15u];
      CSM_U32 SrcReg;
      if (M.Mod == 3u) {
        SrcReg = kPinnedGpr[M.Rm & 15u];
      } else {
        EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, OpSize, CSM_FALSE);
        EmitHostLoad(E, A64_X0, OpSize);
        SrcReg = A64_X0;
      }
      JitBeforeWriteA64Reg(E, DstPin);
      EmitMovImm64(E, A64_X1, (OpSize == 8u) ? Imm : (Imm & 0xFFFFFFFFULL));
      EmitMul(E, OpSize == 8u, DstPin, SrcReg, A64_X1);
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }
    if (M.Mod == 3u) {
      EmitLoadGpr(E, A64_X0, M.Rm, OpSize, HasRex);
    } else {
      EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, OpSize, CSM_FALSE);
      EmitHostLoad(E, A64_X0, OpSize);
    }
    EmitMovImm64(E, A64_X1, (OpSize == 8u) ? Imm : (Imm & 0xFFFFFFFFULL));
    EmitEnsureFlagsClean(E);
    if (OpSize == 8u) {
      EmitMul(E, CSM_TRUE, A64_X3, A64_X0, A64_X1);
      EmitSmulh(E, A64_X2, A64_X0, A64_X1);
      EmitAsrImm(E, CSM_TRUE, A64_X4, A64_X3, 63u);
      EmitCmpReg(E, CSM_TRUE, A64_X2, A64_X4);
    } else {
      EmitSmull(E, A64_X3, A64_X0, A64_X1);
      EmitSxt(E, CSM_TRUE, A64_X2, A64_X3, 32u);
      EmitCmpReg(E, CSM_TRUE, A64_X3, A64_X2);
    }
    EmitCset(E, CSM_FALSE, A64_X2, A64_CC_NE);
    EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 0u, 1u);
    EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 11u, 1u);
    EmitStoreGpr(E, A64_X3, M.Reg, OpSize, HasRex);
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0x70..0x7F : Jcc rel8 (terminates block)
  if (Op >= 0x70u && Op <= 0x7Fu) {
    if (Has66 || Pos + 1u > MaxLen) {
      return JIT_INSN_UNSUP;
    }
    CSM_S8  Rel       = (CSM_S8)Code[Pos++];
    CSM_U64 FallRip   = MaskRip(E->Is64, CurRip + Pos);
    CSM_U64 TargetRip = MaskRip(E->Is64, FallRip + (CSM_U64)(CSM_S64)Rel);

    CSM_S32 A64Cc = JitTryMapNzcvToA64Cc(E->NzcvKind, Op & 0xFu);
    if (A64Cc >= 0) {
      JIT_CC_STATE SavedSt   = E->CcState;
      JIT_VIRT_CC  SavedVirt = E->VirtCc;
      CSM_U32 BrNotTaken = E->Pos;
      EmitBCondRel(E, (CSM_U32)(A64Cc ^ 1u), 0);
      EmitDirectExit(E, TargetRip, InsnsDone + 1u);
      PatchBranchTo(E, BrNotTaken, FIX_BCOND, E->Pos);
      E->CcState = SavedSt;
      E->VirtCc  = SavedVirt;
      EmitDirectExit(E, FallRip, InsnsDone + 1u);
    } else {
      EmitEnsureFlagsClean(E);
      EmitEvalX86Cc(E, Op & 0xFu);
      CSM_U32 BrNotTaken = E->Pos;
      EmitCbzRel(E, CSM_FALSE, CSM_FALSE, A64_X2, 0);
      EmitDirectExit(E, TargetRip, InsnsDone + 1u);
      PatchBranchTo(E, BrNotTaken, FIX_CBZ, E->Pos);
      EmitDirectExit(E, FallRip, InsnsDone + 1u);
    }
    *InsnLenOut = Pos;
    return JIT_INSN_TERM;
  }

  // 0xEB (JMP rel8) / 0xE9 (JMP rel32) (terminates block)
  if (Op == 0xEBu || Op == 0xE9u) {
    if (Has66) {
      return JIT_INSN_UNSUP;
    }
    CSM_S64 Rel;
    if (Op == 0xEBu) {
      if (Pos + 1u > MaxLen) return JIT_INSN_UNSUP;
      Rel = (CSM_S64)(CSM_S8)Code[Pos++];
    } else {
      if (Pos + 4u > MaxLen) return JIT_INSN_UNSUP;
      Rel = (CSM_S64)(CSM_S32)CsmReadLe32(Code + Pos);
      Pos += 4u;
    }
    CSM_U64 TargetRip = MaskRip(E->Is64, CurRip + Pos + (CSM_U64)Rel);
    EmitDirectExit(E, TargetRip, InsnsDone + 1u);
    *InsnLenOut = Pos;
    return JIT_INSN_TERM;
  }

  // 0xE8 : CALL rel32 (terminates block; paired with hardware AArch64 BL/RET RSB!)
  if (Op == 0xE8u) {
    if (Has66 || Pos + 4u > MaxLen) {
      return JIT_INSN_UNSUP;
    }
    CSM_S32 Rel       = (CSM_S32)CsmReadLe32(Code + Pos);
    Pos += 4u;
    CSM_U64 NextRip   = MaskRip(E->Is64, CurRip + Pos);
    CSM_U64 TargetRip = MaskRip(E->Is64, NextRip + (CSM_U64)(CSM_S64)Rel);

    EmitMovImm64(E, A64_X3, NextRip);
    EmitPushX3(E); // Fault-atomic: bails BEFORE modifying RSP or RIP; X3 retains NextRip!
    JitFlushVirtCc(E);

    // Update burst budget BEFORE pushing host RAS frame
    EmitSubImm12(E, CSM_TRUE, CSM_TRUE, A64_X15, A64_X15, InsnsDone + 1u, CSM_FALSE);
    CSM_U32 BudgetBr = E->Pos;
    EmitBCondRel(E, A64_CC_LE, 0);

    // Push { NextRip, L_AfterCall } onto bounded host RAS stack (zero Ctx memory traffic!)
    EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X2, A64_SP, 0u, CSM_FALSE); // X2 = SP
    EmitSubReg(E, CSM_TRUE, CSM_FALSE, A64_X2, A64_X29, A64_X2, A64_SH_LSL, 0); // X2 = depth bytes
    EmitCmpImm12(E, CSM_TRUE, A64_X2, JIT_RAS_MAX_DEPTH * 16u);
    CSM_U32 BrNoRas = E->Pos;
    EmitBCondRel(E, A64_CC_HS, 0);
    CSM_U32 AdrPos = E->Pos;
    EmitAdrRel(E, A64_X4, 0);
    EmitStpPre64(E, A64_X3, A64_X4, A64_SP, -16);
    EmitDirectExitEx(E, TargetRip, InsnsDone + 1u, CSM_TRUE, CSM_FALSE, BudgetBr);

    // L_AfterCall: M5 hardware RSB returns straight here on matching x86 RET!
    CSM_U32 AfterCallPos = E->Pos;
    PatchAdrTo(E, AdrPos, AfterCallPos);
    EmitDirectExitEx(E, NextRip, 0u, CSM_FALSE, CSM_FALSE, 0u);

    // Overflow fallback when recursion depth >= 16: dispatch cleanly without growing host SP
    PatchBranchTo(E, BrNoRas, FIX_BCOND, E->Pos);
    EmitMovImm64(E, A64_X1, TargetRip);
    RecordExtBranch(E, E->Ctx->IndirectDispatchStub);
    *InsnLenOut = Pos;
    return JIT_INSN_TERM;
  }

  // 0xC3 (RET) / 0xC2 (RET imm16) (terminates block; 1-cycle M5 hardware RSB return!)
  if (Op == 0xC3u || Op == 0xC2u) {
    if (Has66) {
      return JIT_INSN_UNSUP;
    }
    CSM_U32 ExtraPop = 0u;
    if (Op == 0xC2u) {
      if (Pos + 2u > MaxLen) return JIT_INSN_UNSUP;
      ExtraPop = (CSM_U32)CsmReadLe16(Code + Pos);
      Pos += 2u;
    }
    CSM_U32 StackSize = E->Is64 ? 8u : 4u;
    JitBeforeWriteA64Reg(E, A64_X28);
    EmitMovReg(E, E->Is64, A64_X0, A64_X28);
    EmitTlbLookup(E, StackSize, CSM_FALSE);
    EmitHostLoad(E, A64_X3, StackSize);
    if (E->Is64) {
      // Canonical check before committing RSP (exact #GP(0) behavior via interpreter bail)
      EmitCheckCanonical64(E, A64_X3);
    }
    CSM_U32 TotalPop = StackSize + ExtraPop;
    if (E->Is64) {
      EmitAddConst64(E, A64_X28, A64_X0, (CSM_U64)TotalPop, A64_X2);
    } else {
      if (TotalPop <= 0xFFFu) {
        EmitAddImm12(E, CSM_FALSE, CSM_FALSE, A64_X28, A64_X0, TotalPop, CSM_FALSE);
      } else {
        EmitMovImm32(E, A64_X2, TotalPop);
        EmitAddReg(E, CSM_FALSE, CSM_FALSE, A64_X28, A64_X0, A64_X2, A64_SH_LSL, 0);
      }
    }
    JitFlushVirtCc(E);
    EmitMovReg(E, E->Is64, A64_X1, A64_X3);

    // Budget update + zero-Ctx-traffic inline hardware RSB return!
    EmitSubImm12(E, CSM_TRUE, CSM_TRUE, A64_X15, A64_X15, InsnsDone + 1u, CSM_FALSE);
    CSM_U32 BrRetBudget = E->Pos;
    EmitBCondRel(E, A64_CC_LE, 0);
    EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X2, A64_SP, 0u, CSM_FALSE);
    EmitCmpReg(E, CSM_TRUE, A64_X2, A64_X29);
    CSM_U32 BrRetEmpty = E->Pos;
    EmitBCondRel(E, A64_CC_EQ, 0);
    EmitLdpPost64(E, A64_X3, A64_X30, A64_SP, 16);
    EmitCmpReg(E, CSM_TRUE, A64_X1, A64_X3);
    CSM_U32 BrRetMismatch = E->Pos;
    EmitBCondRel(E, A64_CC_NE, 0);
    EmitRet(E); // Predicted in 1 cycle by M5 hardware Return Stack Buffer!

    // Mismatch (SwapContext / longjmp / SEH): unwind host RAS cleanly to X29 & fall back
    PatchBranchTo(E, BrRetMismatch, FIX_BCOND, E->Pos);
    EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_SP, A64_X29, 0u, CSM_FALSE);
    PatchBranchTo(E, BrRetBudget, FIX_BCOND, E->Pos);
    PatchBranchTo(E, BrRetEmpty,  FIX_BCOND, E->Pos);
    RecordExtBranch(E, E->Ctx->IndirectDispatchStub);
    *InsnLenOut = Pos;
    return JIT_INSN_TERM;
  }

  // 0x8D : LEA r16/32/64, [mem]
  if (Op == 0x8Du) {
    X86_MODRM M;
    if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M) || M.Mod == 3u) {
      return JIT_INSN_UNSUP;
    }
    CSM_U32 OpSize  = ResolveOpSize(E->Is64, Rex, Has66);
    CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
    // Direct 1-instruction pinned-GPR LEA fast paths ([PinBase + imm12] / [PinBase + PinIdx<<s])!
    if ((OpSize == 4u || OpSize == 8u) && AddrSize == OpSize && !M.RipRel && JitIsPinnedGpr(E, M.Reg)) {
      CSM_U32  DstPin = kPinnedGpr[M.Reg & 15u];
      CSM_BOOL Is64Op = (OpSize == 8u);
      if (M.HasBase && !M.HasIndex && JitIsPinnedGpr(E, M.Base)) {
        CSM_U32 BasePin = kPinnedGpr[M.Base & 15u];
        CSM_S64 D = M.HasDisp ? M.Disp : 0;
        if (D == 0) {
          JitBeforeWriteA64Reg(E, DstPin);
          if (!Is64Op || DstPin != BasePin) EmitMovReg(E, Is64Op, DstPin, BasePin);
          *InsnLenOut = Pos;
          return JIT_INSN_CONT;
        } else if (D > 0 && D <= 0xFFF) {
          JitBeforeWriteA64Reg(E, DstPin);
          EmitAddImm12(E, Is64Op, CSM_FALSE, DstPin, BasePin, (CSM_U32)D, CSM_FALSE);
          *InsnLenOut = Pos;
          return JIT_INSN_CONT;
        } else if (D < 0 && -D <= 0xFFF) {
          JitBeforeWriteA64Reg(E, DstPin);
          EmitSubImm12(E, Is64Op, CSM_FALSE, DstPin, BasePin, (CSM_U32)(-D), CSM_FALSE);
          *InsnLenOut = Pos;
          return JIT_INSN_CONT;
        }
      } else if (M.HasBase && M.HasIndex && (!M.HasDisp || M.Disp == 0) &&
                 JitIsPinnedGpr(E, M.Base) && JitIsPinnedGpr(E, M.Index)) {
        JitBeforeWriteA64Reg(E, DstPin);
        EmitAddReg(E, Is64Op, CSM_FALSE, DstPin, kPinnedGpr[M.Base & 15u],
                   kPinnedGpr[M.Index & 15u], A64_SH_LSL, M.Scale);
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }
    }
    EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_FALSE);
    EmitStoreGpr(E, A64_X0, M.Reg, OpSize, HasRex);
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0x88, 0x89, 0x8A, 0x8B : MOV r/m, r and MOV r, r/m
  if (Op >= 0x88u && Op <= 0x8Bu) {
    X86_MODRM M;
    if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
      return JIT_INSN_UNSUP;
    }
    CSM_U32  Size    = (Op == 0x88u || Op == 0x8Au) ? 1u : ResolveOpSize(E->Is64, Rex, Has66);
    CSM_BOOL ToReg   = (Op == 0x8Au || Op == 0x8Bu);
    CSM_U64  NextRip = MaskRip(E->Is64, CurRip + Pos);

    if (ToReg) {
      if (M.Mod == 3u) {
        if ((Size == 4u || Size == 8u) &&
            JitIsPinnedGpr(E, M.Reg) && JitIsPinnedGpr(E, M.Rm)) {
          if (Size == 4u || M.Reg != M.Rm) {
            JitBeforeWriteA64Reg(E, kPinnedGpr[M.Reg & 15u]);
            EmitMovReg(E, Size == 8u, kPinnedGpr[M.Reg & 15u], kPinnedGpr[M.Rm & 15u]);
          }
        } else {
          EmitLoadGpr(E, A64_X3, M.Rm, Size, HasRex);
          EmitStoreGpr(E, A64_X3, M.Reg, Size, HasRex);
        }
      } else {
        CSM_U32 FwdReg = 0u;
        if (JitTryGetMemCacheStoreVal(E, &M, AddrSize, NextRip, SegPrefix, Size, &FwdReg)) {
          if (JitIsPinnedGpr(E, M.Reg)) {
            CSM_U32 DstPin = kPinnedGpr[M.Reg & 15u];
            JitBeforeWriteA64Reg(E, DstPin);
            if (Size == 4u || DstPin != FwdReg) {
              EmitMovReg(E, Size == 8u, DstPin, FwdReg);
            }
          } else {
            EmitStoreGpr(E, FwdReg, M.Reg, Size, HasRex);
          }
        } else if ((Size == 4u || Size == 8u) && JitIsPinnedGpr(E, M.Reg)) {
          // Direct fault-atomic load straight into pinned GPR (zero extra MOV!)
          JitBeforeWriteA64Reg(E, kPinnedGpr[M.Reg & 15u]);
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, CSM_FALSE);
          EmitHostLoad(E, kPinnedGpr[M.Reg & 15u], Size);
          JitInvalidateMemCacheForX86(E, M.Reg);
        } else {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, CSM_FALSE);
          EmitHostLoad(E, A64_X3, Size);
          EmitStoreGpr(E, A64_X3, M.Reg, Size, HasRex);
        }
      }
    } else {
      if (M.Mod == 3u) {
        if ((Size == 4u || Size == 8u) &&
            JitIsPinnedGpr(E, M.Reg) && JitIsPinnedGpr(E, M.Rm)) {
          if (Size == 4u || M.Reg != M.Rm) {
            JitBeforeWriteA64Reg(E, kPinnedGpr[M.Rm & 15u]);
            EmitMovReg(E, Size == 8u, kPinnedGpr[M.Rm & 15u], kPinnedGpr[M.Reg & 15u]);
          }
        } else {
          EmitLoadGpr(E, A64_X3, M.Reg, Size, HasRex);
          EmitStoreGpr(E, A64_X3, M.Rm, Size, HasRex);
        }
      } else {
        EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, CSM_TRUE);
        CSM_BOOL DirectSrc = JitIsPinnedGpr(E, M.Reg) &&
                             (Size != 1u || HasRex || M.Reg < 4u);
        if (DirectSrc) {
          // Direct store straight from pinned GPR (zero extra MOV!)
          EmitHostStore(E, kPinnedGpr[M.Reg & 15u], Size);
          if ((Size == 4u || Size == 8u) && E->MemCache.Valid) {
            E->MemCache.HasStoreVal = CSM_TRUE;
            E->MemCache.StoreValReg = kPinnedGpr[M.Reg & 15u];
            E->MemCache.StoreSize   = (CSM_U8)Size;
          }
        } else {
          EmitLoadGpr(E, A64_X3, M.Reg, Size, HasRex);
          EmitHostStore(E, A64_X3, Size);
        }
      }
    }
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0xA0..0xA3 : MOV AL/AX/EAX/RAX <-> moffs (very hot in 32-bit bootmgr/XP/Win95!)
  if (Op >= 0xA0u && Op <= 0xA3u) {
    if (Pos + AddrSize > MaxLen) return JIT_INSN_UNSUP;
    CSM_U64 Off = (AddrSize == 8u) ? CsmReadLe64(Code + Pos) : (CSM_U64)CsmReadLe32(Code + Pos);
    Pos += AddrSize;
    CSM_U32  Size   = (Op == 0xA0u || Op == 0xA2u) ? 1u : ResolveOpSize(E->Is64, Rex, Has66);
    CSM_BOOL ToReg  = (Op == 0xA0u || Op == 0xA1u);
    EmitMovImm64(E, A64_X0, Off);
    if (E->Is64 && (SegPrefix == 0x64u || SegPrefix == 0x65u)) {
      CSM_U32 SegIdx = (SegPrefix == 0x64u) ? (CSM_U32)X86_SEG_FS : (CSM_U32)X86_SEG_GS;
      CSM_U32 SegBaseOff = (CSM_U32)(CSM_OFFSETOF(CSM_CPU_STATE, Seg) +
                                     SegIdx * sizeof(CSM_SEG) +
                                     CSM_OFFSETOF(CSM_SEG, Base));
      EmitLdrX(E, A64_X1, A64_X19, SegBaseOff);
      EmitAddReg(E, CSM_TRUE, CSM_FALSE, A64_X0, A64_X0, A64_X1, A64_SH_LSL, 0);
    }
    EmitTlbLookup(E, Size, !ToReg);
    if (ToReg) {
      EmitHostLoad(E, A64_X3, Size);
      EmitStoreGpr(E, A64_X3, X86_RAX, Size, HasRex);
    } else {
      EmitLoadGpr(E, A64_X3, X86_RAX, Size, HasRex);
      EmitHostStore(E, A64_X3, Size);
    }
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0xB0..0xB7 : MOV r8, imm8
  if (Op >= 0xB0u && Op <= 0xB7u) {
    if (Pos + 1u > MaxLen) return JIT_INSN_UNSUP;
    CSM_U32 Reg = (CSM_U32)(Op & 7u) | ((Rex & 0x01u) ? 8u : 0u);
    CSM_U8  Imm = Code[Pos++];
    EmitMovz(E, CSM_FALSE, A64_X3, Imm, 0);
    EmitStoreGpr(E, A64_X3, Reg, 1u, HasRex);
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0xB8..0xBF : MOV r16/32/64, imm16/32/64
  if (Op >= 0xB8u && Op <= 0xBFu) {
    CSM_U32 Reg  = (CSM_U32)(Op & 7u) | ((Rex & 0x01u) ? 8u : 0u);
    CSM_U32 Size = ResolveOpSize(E->Is64, Rex, Has66);
    if (Pos + Size > MaxLen) return JIT_INSN_UNSUP;
    CSM_U64 Imm;
    if (Size == 2u) {
      Imm = (CSM_U64)CsmReadLe16(Code + Pos);
    } else if (Size == 4u) {
      Imm = (CSM_U64)CsmReadLe32(Code + Pos);
    } else {
      Imm = CsmReadLe64(Code + Pos);
    }
    Pos += Size;
    if ((Size == 4u || Size == 8u) && JitIsPinnedGpr(E, Reg)) {
      CSM_U32 DstPin = kPinnedGpr[Reg & 15u];
      JitBeforeWriteA64Reg(E, DstPin);
      EmitMovImm64(E, DstPin, Imm);
      if (Imm == 0ULL && (Reg & 15u) == X86_RDX) {
        E->JustZeroedEdx = CSM_TRUE;
      }
    } else {
      EmitMovImm64(E, A64_X3, Imm);
      EmitStoreGpr(E, A64_X3, Reg, Size, HasRex);
    }
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0xC6 /0 (MOV r/m8, imm8) / 0xC7 /0 (MOV r/m16/32/64, imm16/32)
  if (Op == 0xC6u || Op == 0xC7u) {
    X86_MODRM M;
    if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M) || (M.Reg & 7u) != 0u) {
      return JIT_INSN_UNSUP;
    }
    CSM_U32 Size    = (Op == 0xC6u) ? 1u : ResolveOpSize(E->Is64, Rex, Has66);
    CSM_U32 ImmSize = (Size == 8u) ? 4u : Size;
    if (Pos + ImmSize > MaxLen) return JIT_INSN_UNSUP;
    CSM_U64 Imm;
    if (ImmSize == 1u) {
      Imm = (CSM_U64)Code[Pos];
    } else if (ImmSize == 2u) {
      Imm = (CSM_U64)CsmReadLe16(Code + Pos);
    } else {
      CSM_U32 Raw = CsmReadLe32(Code + Pos);
      Imm = (Size == 8u) ? (CSM_U64)(CSM_S64)(CSM_S32)Raw : (CSM_U64)Raw;
    }
    Pos += ImmSize;
    CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
    if (M.Mod == 3u) {
      if ((Size == 4u || Size == 8u) && JitIsPinnedGpr(E, M.Rm)) {
        CSM_U32 DstPin = kPinnedGpr[M.Rm & 15u];
        JitBeforeWriteA64Reg(E, DstPin);
        EmitMovImm64(E, DstPin, Imm);
        if (Imm == 0ULL && (M.Rm & 15u) == X86_RDX) {
          E->JustZeroedEdx = CSM_TRUE;
        }
      } else {
        EmitMovImm64(E, A64_X3, Imm);
        EmitStoreGpr(E, A64_X3, M.Rm, Size, HasRex);
      }
    } else {
      EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, CSM_TRUE);
      EmitMovImm64(E, A64_X3, Imm);
      EmitHostStore(E, A64_X3, Size);
    }
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // Standard ALU Family: ADD(0), OR(1), ADC(2), SBB(3), AND(4), SUB(5), XOR(6), CMP(7)
  if ((Op < 0x40u) && ((Op & 7u) <= 5u)) {
    CSM_U32 AluOp = (CSM_U32)(Op >> 3);
    CSM_U32 SubOp = (CSM_U32)(Op & 7u);
    CSM_U32 Size  = ((SubOp & 1u) == 0u) ? 1u : ResolveOpSize(E->Is64, Rex, Has66);
    if ((AluOp == 2u || AluOp == 3u) && Size != 4u && Size != 8u) {
      return JIT_INSN_UNSUP; // 8/16-bit ADC/SBB -> interpreter
    }
    CSM_BOOL IsCmp = (AluOp == 7u);

    if (SubOp == 4u || SubOp == 5u) {
      if (HasLock) return JIT_INSN_UNSUP;
      // ALU AL/AX/EAX/RAX, imm
      CSM_U32 ImmSize = (Size == 8u) ? 4u : Size;
      if (Pos + ImmSize > MaxLen) return JIT_INSN_UNSUP;
      CSM_U64 Imm;
      if (ImmSize == 1u) {
        Imm = (CSM_U64)Code[Pos];
      } else if (ImmSize == 2u) {
        Imm = (CSM_U64)CsmReadLe16(Code + Pos);
      } else {
        CSM_U32 Raw = CsmReadLe32(Code + Pos);
        Imm = (Size == 8u) ? (CSM_U64)(CSM_S64)(CSM_S32)Raw : (CSM_U64)Raw;
      }
      Pos += ImmSize;
      if ((Size == 4u || Size == 8u) && AluOp != 2u && AluOp != 3u) {
        EmitAluDirectRegImm(E, AluOp, Size, X86_RAX, Imm, HasRex);
      } else {
        EmitLoadGpr(E, A64_X0, X86_RAX, Size, HasRex);
        EmitMovImm64(E, A64_X1, Imm);
        EmitAluOp(E, AluOp, Size, A64_X3, A64_X0, A64_X1);
        if (!IsCmp) {
          EmitStoreGpr(E, A64_X3, X86_RAX, Size, HasRex);
        }
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    X86_MODRM M;
    if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
      return JIT_INSN_UNSUP;
    }
    CSM_U64  NextRip = MaskRip(E->Is64, CurRip + Pos);
    CSM_BOOL ToReg   = (SubOp == 2u || SubOp == 3u);

    if (ToReg) {
      if (HasLock) return JIT_INSN_UNSUP;
      // ALU reg, r/m
      if (M.Mod == 3u) {
        if ((Size == 4u || Size == 8u) && AluOp != 2u && AluOp != 3u) {
          EmitAluDirectRegReg(E, AluOp, Size, M.Reg, M.Rm, HasRex);
        } else {
          EmitLoadGpr(E, A64_X1, M.Rm, Size, HasRex);
          EmitLoadGpr(E, A64_X0, M.Reg, Size, HasRex);
          EmitAluOp(E, AluOp, Size, A64_X3, A64_X0, A64_X1);
          if (!IsCmp) {
            EmitStoreGpr(E, A64_X3, M.Reg, Size, HasRex);
          }
        }
      } else {
        CSM_U32  SrcValReg = A64_X1;
        CSM_BOOL FwdHit    = JitTryGetMemCacheStoreVal(E, &M, AddrSize, NextRip, SegPrefix, Size, &SrcValReg);
        if (!FwdHit) {
          EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, CSM_FALSE);
          EmitHostLoad(E, A64_X1, Size);
          SrcValReg = A64_X1;
        }
        if ((Size == 4u || Size == 8u) && AluOp != 2u && AluOp != 3u && JitIsPinnedGpr(E, M.Reg)) {
          CSM_U32  DstPin    = kPinnedGpr[M.Reg & 15u];
          CSM_BOOL Is64Op    = (Size == 8u);
          CSM_BOOL NeedFlags = ((E->LiveFlags & X86_FLAGS_OSZAPC) != 0u);
          if (!IsCmp) JitInvalidateMemCacheForX86(E, M.Reg);
          if (!NeedFlags && !IsCmp) {
            switch (AluOp) {
              case 0u: EmitAddReg(E, Is64Op, CSM_FALSE, DstPin, DstPin, SrcValReg, A64_SH_LSL, 0); break;
              case 5u: EmitSubReg(E, Is64Op, CSM_FALSE, DstPin, DstPin, SrcValReg, A64_SH_LSL, 0); break;
              case 1u: EmitOrrReg(E, Is64Op, DstPin, DstPin, SrcValReg); break;
              case 4u: EmitAndReg(E, Is64Op, CSM_FALSE, DstPin, DstPin, SrcValReg); break;
              case 6u: EmitEorReg(E, Is64Op, DstPin, DstPin, SrcValReg, A64_SH_LSL, 0); break;
            }
            JitDiscardVirtCc(E);
          } else if (NeedFlags && (AluOp == 1u || AluOp == 4u || AluOp == 6u)) {
            JIT_NZCV_KIND Nk = NZCV_NONE;
            if (AluOp == 1u) {
              EmitOrrReg(E, Is64Op, DstPin, DstPin, SrcValReg);
              if (E->NeedNzcv) { EmitCmpImm12(E, Is64Op, DstPin, 0u); Nk = NZCV_SUB; }
            } else if (AluOp == 4u) {
              EmitAndReg(E, Is64Op, CSM_TRUE, DstPin, DstPin, SrcValReg);
              Nk = NZCV_LOGIC;
            } else {
              EmitEorReg(E, Is64Op, DstPin, DstPin, SrcValReg, A64_SH_LSL, 0);
              if (E->NeedNzcv) { EmitCmpImm12(E, Is64Op, DstPin, 0u); Nk = NZCV_SUB; }
            }
            CsmZeroMem(&E->VirtCc, sizeof(E->VirtCc));
            E->VirtCc.Valid  = CSM_TRUE;
            E->VirtCc.Kind   = CC_OP_LOGIC;
            E->VirtCc.Size   = (CSM_U8)Size;
            E->VirtCc.ResReg = (CSM_U8)DstPin;
            E->CcState       = CC_ST_VIRTUAL;
            E->NzcvKind      = Nk;
          } else if (NeedFlags) {
            EmitAluOp(E, AluOp, Size, A64_X3, DstPin, SrcValReg);
            if (!IsCmp) EmitMovReg(E, Is64Op, DstPin, A64_X3);
          }
        } else {
          EmitLoadGpr(E, A64_X0, M.Reg, Size, HasRex);
          EmitAluOp(E, AluOp, Size, A64_X3, A64_X0, SrcValReg);
          if (!IsCmp) {
            EmitStoreGpr(E, A64_X3, M.Reg, Size, HasRex);
          }
        }
      }
    } else {
      // ALU r/m, reg
      if (M.Mod == 3u) {
        if (HasLock) return JIT_INSN_UNSUP;
        if ((Size == 4u || Size == 8u) && AluOp != 2u && AluOp != 3u) {
          EmitAluDirectRegReg(E, AluOp, Size, M.Rm, M.Reg, HasRex);
        } else {
          EmitLoadGpr(E, A64_X0, M.Rm, Size, HasRex);
          EmitLoadGpr(E, A64_X1, M.Reg, Size, HasRex);
          EmitAluOp(E, AluOp, Size, A64_X3, A64_X0, A64_X1);
          if (!IsCmp) {
            EmitStoreGpr(E, A64_X3, M.Rm, Size, HasRex);
          }
        }
      } else {
        // Fault-atomic RMW (with SMP-safe LDAXR/STLXR loop when LOCK!)
        if (HasLock && (IsCmp || (Size != 4u && Size != 8u))) {
          return JIT_INSN_UNSUP;
        }
        EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, !IsCmp);
        EmitLoadGpr(E, A64_X1, M.Reg, Size, HasRex);
        if (HasLock) {
          CSM_BOOL Is64Op = (Size == 8u);
          CSM_U32  SzCode = Is64Op ? 3u : 2u;
          EmitBailIfUnaligned(E, A64_X5, Size);
          if (AluOp == 2u || AluOp == 3u) EmitEnsureFlagsClean(E);
          if (!E->TsoActive) EmitDmbIsh(E);
          CSM_U32 LoopTop = E->Pos;
          EmitLdaxr(E, SzCode, A64_X0, A64_X5);
          if (AluOp == 0u)      EmitAddReg(E, Is64Op, CSM_FALSE, A64_X3, A64_X0, A64_X1, A64_SH_LSL, 0);
          else if (AluOp == 1u) EmitOrrReg(E, Is64Op, A64_X3, A64_X0, A64_X1);
          else if (AluOp == 2u) { EmitUbfx(E, CSM_FALSE, A64_X2, A64_X23, 0u, 1u); EmitCmpImm12(E, CSM_FALSE, A64_X2, 1u); EmitAdcs(E, Is64Op, A64_X3, A64_X0, A64_X1); }
          else if (AluOp == 3u) { EmitUbfx(E, CSM_FALSE, A64_X2, A64_X23, 0u, 1u); EmitCmpReg(E, CSM_FALSE, A64_XZR, A64_X2); EmitSbcs(E, Is64Op, A64_X3, A64_X0, A64_X1); }
          else if (AluOp == 4u) EmitAndReg(E, Is64Op, CSM_FALSE, A64_X3, A64_X0, A64_X1);
          else if (AluOp == 5u) EmitSubReg(E, Is64Op, CSM_FALSE, A64_X3, A64_X0, A64_X1, A64_SH_LSL, 0);
          else                  EmitEorReg(E, Is64Op, A64_X3, A64_X0, A64_X1, A64_SH_LSL, 0);
          EmitStlxr(E, SzCode, A64_X4, A64_X3, A64_X5);
          EmitCbzRel(E, CSM_FALSE, CSM_TRUE, A64_X4, (CSM_S32)LoopTop - (CSM_S32)E->Pos);
          if (!E->TsoActive) EmitDmbIsh(E);
          EmitAluOp(E, AluOp, Size, A64_X3, A64_X0, A64_X1);
        } else {
          EmitHostLoad(E, A64_X0, Size);
          EmitAluOpEx(E, AluOp, Size, A64_X3, A64_X0, A64_X1, !IsCmp);
        }
      }
    }
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0x80 (ALU r/m8, imm8), 0x81 (ALU r/m16/32/64, imm16/32), 0x83 (ALU r/m16/32/64, sign-ext imm8)
  if (Op == 0x80u || Op == 0x81u || Op == 0x83u) {
    X86_MODRM M;
    if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
      return JIT_INSN_UNSUP;
    }
    CSM_U32 AluOp = (CSM_U32)(M.Reg & 7u);
    CSM_U32 Size  = (Op == 0x80u) ? 1u : ResolveOpSize(E->Is64, Rex, Has66);
    if ((AluOp == 2u || AluOp == 3u) && Size != 4u && Size != 8u) {
      return JIT_INSN_UNSUP; // 8/16-bit ADC/SBB -> interpreter
    }
    CSM_U32 ImmSize = (Op == 0x80u || Op == 0x83u) ? 1u : ((Size == 8u) ? 4u : Size);
    if (Pos + ImmSize > MaxLen) return JIT_INSN_UNSUP;
    CSM_U64 Imm;
    if (Op == 0x80u) {
      Imm = (CSM_U64)Code[Pos];
    } else if (Op == 0x83u) {
      Imm = (CSM_U64)(CSM_S64)(CSM_S8)Code[Pos];
      if (Size == 2u) Imm &= 0xFFFFULL;
      else if (Size == 4u) Imm &= 0xFFFFFFFFULL;
    } else if (ImmSize == 2u) {
      Imm = (CSM_U64)CsmReadLe16(Code + Pos);
    } else {
      CSM_U32 Raw = CsmReadLe32(Code + Pos);
      Imm = (Size == 8u) ? (CSM_U64)(CSM_S64)(CSM_S32)Raw : (CSM_U64)Raw;
    }
    Pos += ImmSize;
    CSM_U64  NextRip = MaskRip(E->Is64, CurRip + Pos);
    CSM_BOOL IsCmp   = (AluOp == 7u);

    if (M.Mod == 3u) {
      if (HasLock) return JIT_INSN_UNSUP;
      if ((Size == 4u || Size == 8u) && AluOp != 2u && AluOp != 3u) {
        EmitAluDirectRegImm(E, AluOp, Size, M.Rm, Imm, HasRex);
      } else {
        EmitLoadGpr(E, A64_X0, M.Rm, Size, HasRex);
        EmitMovImm64(E, A64_X1, Imm);
        EmitAluOp(E, AluOp, Size, A64_X3, A64_X0, A64_X1);
        if (!IsCmp) {
          EmitStoreGpr(E, A64_X3, M.Rm, Size, HasRex);
        }
      }
    } else {
      if (HasLock && (IsCmp || (Size != 4u && Size != 8u))) {
        return JIT_INSN_UNSUP;
      }
      EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, !IsCmp);
      EmitMovImm64(E, A64_X1, Imm);
      if (HasLock) {
        CSM_BOOL Is64Op = (Size == 8u);
        CSM_U32  SzCode = Is64Op ? 3u : 2u;
        EmitBailIfUnaligned(E, A64_X5, Size);
        if (AluOp == 2u || AluOp == 3u) EmitEnsureFlagsClean(E);
        if (!E->TsoActive) EmitDmbIsh(E);
        CSM_U32 LoopTop = E->Pos;
        EmitLdaxr(E, SzCode, A64_X0, A64_X5);
        if (AluOp == 0u)      EmitAddReg(E, Is64Op, CSM_FALSE, A64_X3, A64_X0, A64_X1, A64_SH_LSL, 0);
        else if (AluOp == 1u) EmitOrrReg(E, Is64Op, A64_X3, A64_X0, A64_X1);
        else if (AluOp == 2u) { EmitUbfx(E, CSM_FALSE, A64_X2, A64_X23, 0u, 1u); EmitCmpImm12(E, CSM_FALSE, A64_X2, 1u); EmitAdcs(E, Is64Op, A64_X3, A64_X0, A64_X1); }
        else if (AluOp == 3u) { EmitUbfx(E, CSM_FALSE, A64_X2, A64_X23, 0u, 1u); EmitCmpReg(E, CSM_FALSE, A64_XZR, A64_X2); EmitSbcs(E, Is64Op, A64_X3, A64_X0, A64_X1); }
        else if (AluOp == 4u) EmitAndReg(E, Is64Op, CSM_FALSE, A64_X3, A64_X0, A64_X1);
        else if (AluOp == 5u) EmitSubReg(E, Is64Op, CSM_FALSE, A64_X3, A64_X0, A64_X1, A64_SH_LSL, 0);
        else                  EmitEorReg(E, Is64Op, A64_X3, A64_X0, A64_X1, A64_SH_LSL, 0);
        EmitStlxr(E, SzCode, A64_X4, A64_X3, A64_X5);
        EmitCbzRel(E, CSM_FALSE, CSM_TRUE, A64_X4, (CSM_S32)LoopTop - (CSM_S32)E->Pos);
        if (!E->TsoActive) EmitDmbIsh(E);
        EmitAluOp(E, AluOp, Size, A64_X3, A64_X0, A64_X1);
      } else {
        EmitHostLoad(E, A64_X0, Size);
        EmitAluOpEx(E, AluOp, Size, A64_X3, A64_X0, A64_X1, !IsCmp);
      }
    }
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0x84 (TEST r/m8, r8), 0x85 (TEST r/m16/32/64, r16/32/64)
  if (Op == 0x84u || Op == 0x85u) {
    X86_MODRM M;
    if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
      return JIT_INSN_UNSUP;
    }
    CSM_U32 Size    = (Op == 0x84u) ? 1u : ResolveOpSize(E->Is64, Rex, Has66);
    CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
    if (M.Mod == 3u && M.Rm == M.Reg) {
      // Ultra-hot TEST reg, reg: 1-insn CMP #0 + zero-store Virtual Deferred Flags!
      if ((E->LiveFlags & X86_FLAGS_OSZAPC) != 0u) {
        if ((Size == 4u || Size == 8u) && JitIsPinnedGpr(E, M.Rm)) {
          CSM_U32 Pin = kPinnedGpr[M.Rm & 15u];
          if (E->NeedNzcv) {
            EmitCmpImm12(E, Size == 8u, Pin, 0u);
            E->NzcvKind = NZCV_SUB;
          } else {
            E->NzcvKind = NZCV_NONE;
          }
          CsmZeroMem(&E->VirtCc, sizeof(E->VirtCc));
          E->VirtCc.Valid  = CSM_TRUE;
          E->VirtCc.Kind   = CC_OP_LOGIC;
          E->VirtCc.Size   = (CSM_U8)Size;
          E->VirtCc.ResReg = (CSM_U8)Pin;
          E->CcState       = CC_ST_VIRTUAL;
        } else {
          EmitLoadGpr(E, A64_X0, M.Rm, Size, HasRex);
          if (Size == 1u || Size == 2u) {
            EmitLslImm(E, CSM_FALSE, A64_X2, A64_X0, (Size == 1u) ? 24u : 16u);
            EmitCmpImm12(E, CSM_FALSE, A64_X2, 0u);
          } else {
            EmitCmpImm12(E, Size == 8u, A64_X0, 0u);
          }
          EmitDeferCc(E, CC_OP_LOGIC, Size, A64_X0, A64_XZR, A64_XZR);
          E->NzcvKind = NZCV_SUB;
        }
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }
    if (M.Mod == 3u) {
      if ((E->LiveFlags & X86_FLAGS_OSZAPC) != 0u) {
        if (Size == 4u || Size == 8u) {
          CSM_U32 AReg = JitIsPinnedGpr(E, M.Rm)  ? kPinnedGpr[M.Rm & 15u]  : A64_X0;
          CSM_U32 BReg = JitIsPinnedGpr(E, M.Reg) ? kPinnedGpr[M.Reg & 15u] : A64_X1;
          if (!JitIsPinnedGpr(E, M.Rm))  EmitLoadGpr(E, A64_X0, M.Rm, Size, HasRex);
          if (!JitIsPinnedGpr(E, M.Reg)) EmitLoadGpr(E, A64_X1, M.Reg, Size, HasRex);
          EmitAluOp(E, 4u, Size, A64_X3, AReg, BReg);
        } else {
          EmitLoadGpr(E, A64_X0, M.Rm, Size, HasRex);
          EmitLoadGpr(E, A64_X1, M.Reg, Size, HasRex);
          EmitAluOp(E, 4u, Size, A64_X3, A64_X0, A64_X1);
        }
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }
    EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, CSM_FALSE);
    EmitHostLoad(E, A64_X0, Size);
    EmitLoadGpr(E, A64_X1, M.Reg, Size, HasRex);
    EmitAluOp(E, 4u, Size, A64_X3, A64_X0, A64_X1);
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0xA8 (TEST AL, imm8), 0xA9 (TEST AX/EAX/RAX, imm16/32)
  if (Op == 0xA8u || Op == 0xA9u) {
    CSM_U32 Size    = (Op == 0xA8u) ? 1u : ResolveOpSize(E->Is64, Rex, Has66);
    CSM_U32 ImmSize = (Size == 8u) ? 4u : Size;
    if (Pos + ImmSize > MaxLen) return JIT_INSN_UNSUP;
    CSM_U64 Imm;
    if (ImmSize == 1u) {
      Imm = (CSM_U64)Code[Pos];
    } else if (ImmSize == 2u) {
      Imm = (CSM_U64)CsmReadLe16(Code + Pos);
    } else {
      CSM_U32 Raw = CsmReadLe32(Code + Pos);
      Imm = (Size == 8u) ? (CSM_U64)(CSM_S64)(CSM_S32)Raw : (CSM_U64)Raw;
    }
    Pos += ImmSize;
    EmitLoadGpr(E, A64_X0, X86_RAX, Size, HasRex);
    EmitMovImm64(E, A64_X1, Imm);
    EmitAluOp(E, 4u, Size, A64_X3, A64_X0, A64_X1);
    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0xF6 (TEST/NOT/NEG r/m8), 0xF7 (TEST/NOT/NEG r/m16/32/64)
  if (Op == 0xF6u || Op == 0xF7u) {
    X86_MODRM M;
    if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
      return JIT_INSN_UNSUP;
    }
    CSM_U32 Sub  = (CSM_U32)(M.Reg & 7u);
    CSM_U32 Size = (Op == 0xF6u) ? 1u : ResolveOpSize(E->Is64, Rex, Has66);

    if (Sub == 0u || Sub == 1u) {
      // TEST r/m, imm
      CSM_U32 ImmSize = (Size == 8u) ? 4u : Size;
      if (Pos + ImmSize > MaxLen) return JIT_INSN_UNSUP;
      CSM_U64 Imm;
      if (ImmSize == 1u) {
        Imm = (CSM_U64)Code[Pos];
      } else if (ImmSize == 2u) {
        Imm = (CSM_U64)CsmReadLe16(Code + Pos);
      } else {
        CSM_U32 Raw = CsmReadLe32(Code + Pos);
        Imm = (Size == 8u) ? (CSM_U64)(CSM_S64)(CSM_S32)Raw : (CSM_U64)Raw;
      }
      Pos += ImmSize;
      CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
      if (M.Mod == 3u) {
        if ((E->LiveFlags & X86_FLAGS_OSZAPC) == 0u) {
          *InsnLenOut = Pos;
          return JIT_INSN_CONT;
        }
        // Ultra-hot TEST r8, power-of-2 (bit 0..6, e.g. `test dl, 1`!): single ANDS!
        if (Size == 1u && (HasRex || M.Rm < 4u) && Imm != 0ULL && Imm < 0x80ULL &&
            (Imm & (Imm - 1ULL)) == 0ULL) {
          CSM_U32 Bit = 0u;
          while (((Imm >> Bit) & 1ULL) == 0ULL) Bit++;
          CSM_U32 Pin = kPinnedGpr[M.Rm & 15u];
          CSM_U32 Immr = (32u - Bit) & 31u;
          EmitLogicImmRaw(E, CSM_FALSE, 3u, 0u, Immr, 0u, A64_X3, Pin); // ANDS W3, Wpin, #(1<<Bit)
          if (E->LiveFlags == X86_FLAG_ZF && E->NeedNzcv) {
            JitDiscardVirtCc(E);
          } else {
            EmitDeferCc(E, CC_OP_LOGIC, 1u, A64_X3, A64_XZR, A64_XZR);
          }
          E->NzcvKind = NZCV_LOGIC;
          *InsnLenOut = Pos;
          return JIT_INSN_CONT;
        }
        EmitLoadGpr(E, A64_X0, M.Rm, Size, HasRex);
      } else {
        EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, CSM_FALSE);
        EmitHostLoad(E, A64_X0, Size);
      }
      EmitMovImm64(E, A64_X1, Imm);
      EmitAluOp(E, 4u, Size, A64_X3, A64_X0, A64_X1);
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    if (Sub == 2u) {
      // NOT r/m (no flags!)
      CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
      if (M.Mod == 3u) {
        if ((Size == 4u || Size == 8u) && JitIsPinnedGpr(E, M.Rm)) {
          CSM_U32 Pin = kPinnedGpr[M.Rm & 15u];
          JitBeforeWriteA64Reg(E, Pin);
          EmitMvnReg(E, Size == 8u, Pin, Pin);
        } else {
          EmitLoadGpr(E, A64_X0, M.Rm, Size, HasRex);
          EmitMvnReg(E, Size == 8u, A64_X3, A64_X0);
          EmitStoreGpr(E, A64_X3, M.Rm, Size, HasRex);
        }
      } else {
        EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, CSM_TRUE);
        EmitHostLoad(E, A64_X0, Size);
        EmitMvnReg(E, Size == 8u, A64_X3, A64_X0);
        EmitHostStore(E, A64_X3, Size);
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    if (Sub == 3u) {
      // NEG r/m (0 - src, exact SUB flags!)
      CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
      if (M.Mod == 3u) {
        EmitLoadGpr(E, A64_X1, M.Rm, Size, HasRex);
        EmitMovz(E, CSM_TRUE, A64_X0, 0, 0);
        EmitAluOp(E, 5u, Size, A64_X3, A64_X0, A64_X1);
        EmitStoreGpr(E, A64_X3, M.Rm, Size, HasRex);
      } else {
        EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
        EmitTlbLookup(E, Size, CSM_TRUE);
        EmitHostLoad(E, A64_X1, Size);
        EmitMovz(E, CSM_TRUE, A64_X0, 0, 0);
        EmitAluOpEx(E, 5u, Size, A64_X3, A64_X0, A64_X1, CSM_TRUE);
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    // 0xF7 /4 MUL, /5 IMUL, /6 DIV, /7 IDIV (32-bit and 64-bit) — #10 (21M hits!)
    if (Op == 0xF7u && (Size == 4u || Size == 8u) && Sub >= 4u) {
      CSM_U64  NextRip = MaskRip(E->Is64, CurRip + Pos);
      CSM_BOOL Is64Op  = (Size == 8u);
      if (M.Mod == 3u) {
        EmitLoadGpr(E, A64_X1, M.Rm, Size, HasRex);
      } else {
        EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, CSM_FALSE);
        EmitHostLoad(E, A64_X1, Size);
      }

      if (Sub == 4u) {
        // MUL r/m32/64: RDX:RAX = RAX * src (unsigned)
        JitInvalidateMemCacheForX86(E, X86_RAX);
        JitInvalidateMemCacheForX86(E, X86_RDX);
        EmitEnsureFlagsClean(E);
        if (Is64Op) {
          EmitMul(E, CSM_TRUE, A64_X3, A64_X24, A64_X1);
          EmitUmulh(E, A64_X2, A64_X24, A64_X1);
          EmitMovReg(E, CSM_TRUE, A64_X24, A64_X3);
          EmitMovReg(E, CSM_TRUE, A64_X26, A64_X2);
          EmitCmpImm12(E, CSM_TRUE, A64_X2, 0u);
        } else {
          EmitUmull(E, A64_X3, A64_X24, A64_X1);
          EmitMovReg(E, CSM_FALSE, A64_X24, A64_X3);
          EmitLsrImm(E, CSM_TRUE, A64_X26, A64_X3, 32u);
          EmitCmpImm12(E, CSM_FALSE, A64_X26, 0u);
        }
        EmitCset(E, CSM_FALSE, A64_X2, A64_CC_NE);
        EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 0u, 1u);
        EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 11u, 1u);
      } else if (Sub == 5u) {
        // IMUL r/m32/64: RDX:RAX = RAX * src (signed)
        JitInvalidateMemCacheForX86(E, X86_RAX);
        JitInvalidateMemCacheForX86(E, X86_RDX);
        EmitEnsureFlagsClean(E);
        if (Is64Op) {
          EmitMul(E, CSM_TRUE, A64_X3, A64_X24, A64_X1);
          EmitSmulh(E, A64_X2, A64_X24, A64_X1);
          EmitMovReg(E, CSM_TRUE, A64_X24, A64_X3);
          EmitMovReg(E, CSM_TRUE, A64_X26, A64_X2);
          EmitAsrImm(E, CSM_TRUE, A64_X4, A64_X3, 63u);
          EmitCmpReg(E, CSM_TRUE, A64_X2, A64_X4);
        } else {
          EmitSmull(E, A64_X3, A64_X24, A64_X1);
          EmitSxt(E, CSM_TRUE, A64_X2, A64_X3, 32u);
          EmitCmpReg(E, CSM_TRUE, A64_X3, A64_X2);
          EmitMovReg(E, CSM_FALSE, A64_X24, A64_X3);
          EmitLsrImm(E, CSM_TRUE, A64_X26, A64_X3, 32u);
        }
        EmitCset(E, CSM_FALSE, A64_X2, A64_CC_NE);
        EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 0u, 1u);
        EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 11u, 1u);
      } else if (Sub == 6u) {
        // DIV r/m32/64 (unsigned; bails cleanly on #DE / 128-bit high dividend)
        JitInvalidateMemCacheForX86(E, X86_RAX);
        JitInvalidateMemCacheForX86(E, X86_RDX);
        EmitBailIfZero(E, Is64Op, A64_X1);
        if (Is64Op) {
          EmitBailIfNonZero(E, CSM_TRUE, A64_X26); // Defer rare RDX!=0 128/64 to interpreter
          if ((E->LiveFlags & X86_FLAGS_OSZAPC) == 0u) JitDiscardVirtCc(E);
          else JitFlushVirtCc(E);
          EmitUdiv(E, CSM_TRUE, A64_X3, A64_X24, A64_X1);
          EmitMsub(E, CSM_TRUE, A64_X2, A64_X3, A64_X1, A64_X24);
          EmitMovReg(E, CSM_TRUE, A64_X24, A64_X3);
          EmitMovReg(E, CSM_TRUE, A64_X26, A64_X2);
        } else if (PrevZeroedEdx) {
          // Ultra-fast 32-bit `xor edx, edx; div r/m32`: overflow impossible, native 32-bit UDIV W!
          if ((E->LiveFlags & X86_FLAGS_OSZAPC) == 0u) JitDiscardVirtCc(E);
          else JitFlushVirtCc(E);
          EmitUdiv(E, CSM_FALSE, A64_X3, A64_X24, A64_X1);
          EmitMsub(E, CSM_FALSE, A64_X26, A64_X3, A64_X1, A64_X24);
          EmitMovReg(E, CSM_FALSE, A64_X24, A64_X3);
        } else {
          // Full 64-bit dividend (EDX << 32) | EAX divided by zero-extended 32-bit X1!
          EmitMovReg(E, CSM_FALSE, A64_X1, A64_X1);
          EmitMovReg(E, CSM_FALSE, A64_X0, A64_X24);
          EmitLogicReg(E, CSM_TRUE, 1u, CSM_FALSE, A64_X0, A64_X0, A64_X26, A64_SH_LSL, 32u);
          EmitUdiv(E, CSM_TRUE, A64_X3, A64_X0, A64_X1);
          EmitLsrImm(E, CSM_TRUE, A64_X2, A64_X3, 32u);
          EmitBailIfNonZero(E, CSM_TRUE, A64_X2); // Quotient overflow -> #DE in interpreter
          if ((E->LiveFlags & X86_FLAGS_OSZAPC) == 0u) JitDiscardVirtCc(E);
          else JitFlushVirtCc(E);
          EmitMsub(E, CSM_TRUE, A64_X2, A64_X3, A64_X1, A64_X0);
          EmitMovReg(E, CSM_FALSE, A64_X24, A64_X3);
          EmitMovReg(E, CSM_FALSE, A64_X26, A64_X2);
        }
      } else {
        // IDIV r/m32/64 (signed; bails cleanly on #DE / 128-bit non-sign-extended dividend)
        JitInvalidateMemCacheForX86(E, X86_RAX);
        JitInvalidateMemCacheForX86(E, X86_RDX);
        EmitBailIfZero(E, Is64Op, A64_X1);
        if (Is64Op) {
          EmitAsrImm(E, CSM_TRUE, A64_X2, A64_X24, 63u);
          EmitCmpReg(E, CSM_TRUE, A64_X26, A64_X2);
          EmitBailIfCond(E, A64_CC_NE); // Non-sign-extended 128-bit dividend -> interpreter
          // Guard INT64_MIN / -1 (#DE!)
          EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X2, A64_X1, 1u, CSM_FALSE);
          CSM_U32 BrNotNeg1 = E->Pos;
          EmitCbzRel(E, CSM_TRUE, CSM_TRUE, A64_X2, 0);
          EmitMovz(E, CSM_TRUE, A64_X4, 0x8000u, 3u);
          EmitCmpReg(E, CSM_TRUE, A64_X24, A64_X4);
          EmitBailIfCond(E, A64_CC_EQ);
          PatchBranchTo(E, BrNotNeg1, FIX_CBZ, E->Pos);
          if ((E->LiveFlags & X86_FLAGS_OSZAPC) == 0u) JitDiscardVirtCc(E);
          else JitFlushVirtCc(E);
          EmitSdiv(E, CSM_TRUE, A64_X3, A64_X24, A64_X1);
          EmitMsub(E, CSM_TRUE, A64_X2, A64_X3, A64_X1, A64_X24);
          EmitMovReg(E, CSM_TRUE, A64_X24, A64_X3);
          EmitMovReg(E, CSM_TRUE, A64_X26, A64_X2);
        } else {
          // Full signed 64-bit dividend (EDX << 32) | EAX divided by sign-extended 32-bit X1
          EmitSxt(E, CSM_TRUE, A64_X1, A64_X1, 32u);
          EmitMovReg(E, CSM_FALSE, A64_X0, A64_X24);
          EmitLogicReg(E, CSM_TRUE, 1u, CSM_FALSE, A64_X0, A64_X0, A64_X26, A64_SH_LSL, 32u);
          EmitSdiv(E, CSM_TRUE, A64_X3, A64_X0, A64_X1);
          EmitSxt(E, CSM_TRUE, A64_X2, A64_X3, 32u);
          EmitCmpReg(E, CSM_TRUE, A64_X3, A64_X2);
          EmitBailIfCond(E, A64_CC_NE); // Quotient out of signed 32-bit range -> #DE!
          if ((E->LiveFlags & X86_FLAGS_OSZAPC) == 0u) JitDiscardVirtCc(E);
          else JitFlushVirtCc(E);
          EmitMsub(E, CSM_TRUE, A64_X2, A64_X3, A64_X1, A64_X0);
          EmitMovReg(E, CSM_FALSE, A64_X24, A64_X3);
          EmitMovReg(E, CSM_FALSE, A64_X26, A64_X2);
        }
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    return JIT_INSN_UNSUP;
  }

  // 0xC0/C1 (imm8), 0xD0/D1 (1), 0xD2/D3 (CL) : ROL(0), ROR(1), SHL(4/6), SHR(5), SAR(7) — 350M+ hits!
  if (Op == 0xC0u || Op == 0xC1u || Op == 0xD0u || Op == 0xD1u || Op == 0xD2u || Op == 0xD3u) {
    X86_MODRM M;
    if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
      return JIT_INSN_UNSUP;
    }
    CSM_U32 Sub = (CSM_U32)(M.Reg & 7u);
    if (Sub == 2u || Sub == 3u) {
      return JIT_INSN_UNSUP; // Defer rare RCL/RCR to interpreter
    }
    if (Sub == 6u) Sub = 4u; // SAL alias == SHL

    CSM_U32  Size     = (Op == 0xC0u || Op == 0xD0u || Op == 0xD2u) ? 1u : ResolveOpSize(E->Is64, Rex, Has66);
    CSM_BOOL IsVarCl  = (Op == 0xD2u || Op == 0xD3u);
    CSM_U32  Width    = Size * 8u;
    CSM_BOOL Is64Op   = (Size == 8u);
    CSM_U32  ConstCnt = 0u;

    if (IsVarCl) {
      if (Size != 4u && Size != 8u) {
        return JIT_INSN_UNSUP; // Defer rare 8/16-bit variable-CL shifts to interpreter
      }
    } else if (Op == 0xD0u || Op == 0xD1u) {
      ConstCnt = 1u;
    } else {
      if (Pos + 1u > MaxLen) return JIT_INSN_UNSUP;
      ConstCnt = (CSM_U32)Code[Pos++] & (Is64Op ? 63u : 31u);
    }

    // For 8/16-bit constant shift >= Width, defer to interpreter (rare edge case)
    if (!IsVarCl && (Size == 1u || Size == 2u) && (Sub >= 4u) && ConstCnt >= Width) {
      return JIT_INSN_UNSUP;
    }

    // Fast 1-instruction direct pinned-GPR constant shift/rotate when flags are dead!
    if (!IsVarCl && M.Mod == 3u && (Size == 4u || Size == 8u) && JitIsPinnedGpr(E, M.Rm)) {
      CSM_BOOL NeedShiftFlags = (ConstCnt != 0u) &&
          ((Sub <= 1u) ? ((E->LiveFlags & (X86_FLAG_CF | X86_FLAG_OF)) != 0u)
                       : ((E->LiveFlags & X86_FLAGS_OSZAPC) != 0u));
      if (!NeedShiftFlags) {
        CSM_U32 Pin = kPinnedGpr[M.Rm & 15u];
        JitInvalidateMemCacheForX86(E, M.Rm);
        if (Sub <= 1u || ConstCnt == 0u) {
          JitBeforeWriteA64Reg(E, Pin);
        } else {
          JitDiscardVirtCc(E);
        }
        if (ConstCnt == 0u) {
          if (!Is64Op) EmitMovReg(E, CSM_FALSE, Pin, Pin); // 32-bit zero-extend
        } else if (Sub == 0u || Sub == 1u) {
          CSM_U32 R = ConstCnt % Width;
          if (R != 0u) {
            EmitRorImm(E, Is64Op, Pin, Pin, (Sub == 0u) ? (Width - R) : R);
          } else if (!Is64Op) {
            EmitMovReg(E, CSM_FALSE, Pin, Pin);
          }
        } else if (Sub == 4u) {
          EmitLslImm(E, Is64Op, Pin, Pin, ConstCnt);
        } else if (Sub == 5u) {
          EmitLsrImm(E, Is64Op, Pin, Pin, ConstCnt);
        } else {
          EmitAsrImm(E, Is64Op, Pin, Pin, ConstCnt);
        }
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }
    }

    CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);
    if (M.Mod == 3u) {
      EmitLoadGpr(E, A64_X0, M.Rm, Size, HasRex);
    } else {
      EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
      EmitTlbLookup(E, Size, CSM_TRUE);
      EmitHostLoad(E, A64_X0, Size);
    }

    if (IsVarCl) {
      // Variable shift/rotate by CL (Size == 4 or 8)
      if ((Sub <= 1u && (E->LiveFlags & (X86_FLAG_CF | X86_FLAG_OF))) ||
          (Sub >= 4u && (E->LiveFlags & X86_FLAGS_OSZAPC))) {
        EmitEnsureFlagsClean(E);
      }
      EmitUbfx(E, CSM_FALSE, A64_X1, A64_X25, 0u, Is64Op ? 6u : 5u); // X1 = CL & (Width-1)
      EmitMovReg(E, Is64Op, A64_X3, A64_X0);
      CSM_U32 BrZeroCnt = E->Pos;
      EmitCbzRel(E, CSM_FALSE, CSM_FALSE, A64_X1, 0); // Count == 0: no flags modified!

      if (Sub == 0u || Sub == 1u) {
        // ROL / ROR by CL (only modifies CF and, when Count==1, OF!)
        if (Sub == 0u) {
          EmitSubReg(E, CSM_FALSE, CSM_FALSE, A64_X2, A64_XZR, A64_X1, A64_SH_LSL, 0);
          EmitShiftVar(E, Is64Op, 3u, A64_X3, A64_X0, A64_X2); // RORV by -CL == ROL by CL
          if (M.Mod != 3u) EmitHostStore(E, A64_X3, Size);
          if (E->LiveFlags & (X86_FLAG_CF | X86_FLAG_OF)) {
            EmitBfi(E, CSM_TRUE, A64_X23, A64_X3, 0u, 1u); // CF = LSB(res)
            if (E->LiveFlags & X86_FLAG_OF) {
              EmitCmpImm12(E, CSM_FALSE, A64_X1, 1u);
              CSM_U32 BrNoOf = E->Pos;
              EmitBCondRel(E, A64_CC_NE, 0);
              EmitLsrImm(E, Is64Op, A64_X2, A64_X3, Width - 1u);
              EmitEorReg(E, CSM_FALSE, A64_X2, A64_X2, A64_X3, A64_SH_LSL, 0);
              EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 11u, 1u);
              PatchBranchTo(E, BrNoOf, FIX_BCOND, E->Pos);
            }
          }
        } else {
          EmitShiftVar(E, Is64Op, 3u, A64_X3, A64_X0, A64_X1); // RORV by CL
          if (M.Mod != 3u) EmitHostStore(E, A64_X3, Size);
          if (E->LiveFlags & (X86_FLAG_CF | X86_FLAG_OF)) {
            EmitLsrImm(E, Is64Op, A64_X17, A64_X3, Width - 1u);
            EmitBfi(E, CSM_TRUE, A64_X23, A64_X17, 0u, 1u); // CF = MSB(res)
            if (E->LiveFlags & X86_FLAG_OF) {
              EmitCmpImm12(E, CSM_FALSE, A64_X1, 1u);
              CSM_U32 BrNoOf = E->Pos;
              EmitBCondRel(E, A64_CC_NE, 0);
              EmitLsrImm(E, Is64Op, A64_X2, A64_X3, Width - 2u);
              EmitEorReg(E, CSM_FALSE, A64_X2, A64_X2, A64_X17, A64_SH_LSL, 0);
              EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 11u, 1u);
              PatchBranchTo(E, BrNoOf, FIX_BCOND, E->Pos);
            }
          }
        }
      } else {
        // SHL(4), SHR(5), SAR(7) by CL
        CSM_U32 Op2 = (Sub == 4u) ? 0u : (Sub == 5u) ? 1u : 2u;
        EmitShiftVar(E, Is64Op, Op2, A64_X3, A64_X0, A64_X1);
        if (M.Mod != 3u) EmitHostStore(E, A64_X3, Size);
        if (E->LiveFlags & X86_FLAGS_OSZAPC) {
          if (Sub == 4u) {
            EmitMovz(E, CSM_FALSE, A64_X2, (CSM_U16)Width, 0);
            EmitSubReg(E, CSM_FALSE, CSM_FALSE, A64_X2, A64_X2, A64_X1, A64_SH_LSL, 0);
            EmitShiftVar(E, Is64Op, 1u, A64_X17, A64_X0, A64_X2); // CF in X17[0]
          } else {
            EmitSubImm12(E, CSM_FALSE, CSM_FALSE, A64_X2, A64_X1, 1u, CSM_FALSE);
            EmitShiftVar(E, Is64Op, 1u, A64_X17, A64_X0, A64_X2); // CF in X17[0]
          }
          EmitCmpImm12(E, Is64Op, A64_X3, 0u);
          EmitFlagsFromLogic(E, A64_X3);
          EmitBfi(E, CSM_TRUE, A64_X23, A64_X17, 0u, 1u);
          if ((E->LiveFlags & X86_FLAG_OF) && Sub != 7u) {
            EmitCmpImm12(E, CSM_FALSE, A64_X1, 1u);
            CSM_U32 BrNoOf = E->Pos;
            EmitBCondRel(E, A64_CC_NE, 0);
            if (Sub == 4u) {
              EmitLsrImm(E, Is64Op, A64_X2, A64_X3, Width - 1u);
              EmitEorReg(E, CSM_FALSE, A64_X2, A64_X2, A64_X17, A64_SH_LSL, 0);
            } else {
              EmitLsrImm(E, Is64Op, A64_X2, A64_X0, Width - 1u);
            }
            EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 11u, 1u);
            PatchBranchTo(E, BrNoOf, FIX_BCOND, E->Pos);
          }
        }
      }
      PatchBranchTo(E, BrZeroCnt, FIX_CBZ, E->Pos);
    } else if (ConstCnt == 0u) {
      EmitMovReg(E, Is64Op, A64_X3, A64_X0);
      if (M.Mod != 3u) EmitHostStore(E, A64_X3, Size);
    } else if (Sub == 0u || Sub == 1u) {
      // Constant ROL / ROR (8/16/32/64-bit)
      CSM_U32 R = ConstCnt % Width;
      if (Size == 4u || Size == 8u) {
        if (R == 0u) {
          EmitMovReg(E, Is64Op, A64_X3, A64_X0);
        } else {
          EmitRorImm(E, Is64Op, A64_X3, A64_X0, (Sub == 0u) ? (Width - R) : R);
        }
      } else {
        if (R == 0u) {
          EmitMovReg(E, CSM_FALSE, A64_X3, A64_X0);
        } else if (Sub == 0u) {
          EmitLslImm(E, CSM_FALSE, A64_X2, A64_X0, R);
          EmitLsrImm(E, CSM_FALSE, A64_X4, A64_X0, Width - R);
          EmitOrrReg(E, CSM_FALSE, A64_X3, A64_X2, A64_X4);
          EmitUbfx(E, CSM_FALSE, A64_X3, A64_X3, 0u, Width);
        } else {
          EmitLsrImm(E, CSM_FALSE, A64_X2, A64_X0, R);
          EmitLslImm(E, CSM_FALSE, A64_X4, A64_X0, Width - R);
          EmitOrrReg(E, CSM_FALSE, A64_X3, A64_X2, A64_X4);
          EmitUbfx(E, CSM_FALSE, A64_X3, A64_X3, 0u, Width);
        }
      }
      if (M.Mod != 3u) EmitHostStore(E, A64_X3, Size);
      if (E->LiveFlags & (X86_FLAG_CF | X86_FLAG_OF)) {
        EmitEnsureFlagsClean(E);
        if (Sub == 0u) {
          EmitBfi(E, CSM_TRUE, A64_X23, A64_X3, 0u, 1u);
          if (ConstCnt == 1u && (E->LiveFlags & X86_FLAG_OF)) {
            EmitLsrImm(E, Is64Op, A64_X2, A64_X3, Width - 1u);
            EmitEorReg(E, CSM_FALSE, A64_X2, A64_X2, A64_X3, A64_SH_LSL, 0);
            EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 11u, 1u);
          }
        } else {
          EmitLsrImm(E, Is64Op, A64_X1, A64_X3, Width - 1u);
          EmitBfi(E, CSM_TRUE, A64_X23, A64_X1, 0u, 1u);
          if (ConstCnt == 1u && (E->LiveFlags & X86_FLAG_OF)) {
            EmitLsrImm(E, Is64Op, A64_X2, A64_X3, Width - 2u);
            EmitEorReg(E, CSM_FALSE, A64_X2, A64_X2, A64_X1, A64_SH_LSL, 0);
            EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 11u, 1u);
          }
        }
      }
      E->NzcvKind = NZCV_NONE;
    } else {
      // Constant SHL(4), SHR(5), SAR(7) (8/16/32/64-bit, ConstCnt in 1..Width-1)
      if (Sub == 4u) {
        EmitLslImm(E, Is64Op, A64_X3, A64_X0, ConstCnt);
        if (Size == 1u || Size == 2u) {
          EmitUbfx(E, CSM_FALSE, A64_X3, A64_X3, 0u, Width);
        }
        EmitUbfx(E, Is64Op, A64_X1, A64_X0, Width - ConstCnt, 1u);
      } else if (Sub == 5u) {
        EmitLsrImm(E, Is64Op, A64_X3, A64_X0, ConstCnt);
        EmitUbfx(E, Is64Op, A64_X1, A64_X0, ConstCnt - 1u, 1u);
      } else {
        if (Size == 1u || Size == 2u) {
          EmitSxt(E, CSM_FALSE, A64_X2, A64_X0, Width);
          EmitAsrImm(E, CSM_FALSE, A64_X3, A64_X2, ConstCnt);
          EmitUbfx(E, CSM_FALSE, A64_X3, A64_X3, 0u, Width);
        } else {
          EmitAsrImm(E, Is64Op, A64_X3, A64_X0, ConstCnt);
        }
        EmitUbfx(E, Is64Op, A64_X1, A64_X0, ConstCnt - 1u, 1u);
      }

      if (M.Mod != 3u) EmitHostStore(E, A64_X3, Size);
      if (E->LiveFlags & X86_FLAGS_OSZAPC) {
        if (ConstCnt > 1u && (E->LiveFlags & X86_FLAG_OF)) {
          EmitEnsureFlagsClean(E);
        }
        if (Size == 1u || Size == 2u) {
          EmitLslImm(E, CSM_FALSE, A64_X2, A64_X3, 32u - Width);
          EmitCmpImm12(E, CSM_FALSE, A64_X2, 0u);
        } else {
          EmitCmpImm12(E, Is64Op, A64_X3, 0u);
        }
        EmitFlagsFromLogic(E, A64_X3);
        EmitBfi(E, CSM_TRUE, A64_X23, A64_X1, 0u, 1u);
        if (ConstCnt == 1u && (E->LiveFlags & X86_FLAG_OF)) {
          if (Sub == 4u) {
            EmitLsrImm(E, Is64Op, A64_X2, A64_X3, Width - 1u);
            EmitEorReg(E, CSM_FALSE, A64_X2, A64_X2, A64_X1, A64_SH_LSL, 0);
            EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 11u, 1u);
          } else if (Sub == 5u) {
            EmitLsrImm(E, Is64Op, A64_X2, A64_X0, Width - 1u);
            EmitBfi(E, CSM_TRUE, A64_X23, A64_X2, 11u, 1u);
          }
        }
        EmitMarkFlagsClean(E);
      }
    }

    if (M.Mod == 3u) {
      EmitStoreGpr(E, A64_X3, M.Rm, Size, HasRex);
    }

    *InsnLenOut = Pos;
    return JIT_INSN_CONT;
  }

  // 0xFE (/0 INC, /1 DEC r/m8) & 0xFF ([LOCK] /0 INC, /1 DEC, /2 CALL, /4 JMP, /6 PUSH)
  if (Op == 0xFEu || Op == 0xFFu) {
    X86_MODRM M;
    if (!DecodeModRm(Code, MaxLen, &Pos, E->Is64, Rex, &M)) {
      return JIT_INSN_UNSUP;
    }
    CSM_U32 Sub     = (CSM_U32)(M.Reg & 7u);
    CSM_U64 NextRip = MaskRip(E->Is64, CurRip + Pos);

    // /0 INC, /1 DEC (preserves CF! SMP-safe LDAXR/STLXR when LOCK!)
    if (Sub == 0u || Sub == 1u) {
      CSM_U32  Size   = (Op == 0xFEu) ? 1u : ResolveOpSize(E->Is64, Rex, Has66);
      CSM_BOOL IsDec  = (Sub == 1u);
      CSM_BOOL Is64Op = (Size == 8u);

      if (HasLock) {
        if (M.Mod == 3u || (Size != 4u && Size != 8u)) {
          return JIT_INSN_UNSUP;
        }
        CSM_U32 SzCode = Is64Op ? 3u : 2u;
        EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
        EmitTlbLookup(E, Size, CSM_TRUE);
        EmitBailIfUnaligned(E, A64_X5, Size);
        if (!E->TsoActive) EmitDmbIsh(E);
        CSM_U32 LoopTop = E->Pos;
        EmitLdaxr(E, SzCode, A64_X0, A64_X5);
        if (IsDec) EmitSubImm12(E, Is64Op, CSM_FALSE, A64_X3, A64_X0, 1u, CSM_FALSE);
        else       EmitAddImm12(E, Is64Op, CSM_FALSE, A64_X3, A64_X0, 1u, CSM_FALSE);
        EmitStlxr(E, SzCode, A64_X4, A64_X3, A64_X5);
        EmitCbzRel(E, CSM_FALSE, CSM_TRUE, A64_X4, (CSM_S32)LoopTop - (CSM_S32)E->Pos);
        if (!E->TsoActive) EmitDmbIsh(E);
        if ((E->LiveFlags & X86_FLAGS_OSZAP) != 0u) {
          CSM_BOOL DummyPrevCf = CSM_FALSE;
          JitPreserveCfForIncDec(E, CSM_FALSE, &DummyPrevCf);
          EmitMovImm32(E, A64_X1, 1u);
          if (IsDec) EmitSubImm12(E, Is64Op, CSM_TRUE, A64_X3, A64_X0, 1u, CSM_FALSE);
          else       EmitAddImm12(E, Is64Op, CSM_TRUE, A64_X3, A64_X0, 1u, CSM_FALSE);
          EmitDeferCc(E, IsDec ? CC_OP_DEC : CC_OP_INC, Size, A64_X3, A64_X0, A64_X1);
          E->NzcvKind = NZCV_INCDEC;
        }
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }

      // Direct 1-instruction pinned-GPR INC/DEC r32/64 with zero-store Virtual Deferred Flags!
      if (M.Mod == 3u && (Size == 4u || Size == 8u) && JitIsPinnedGpr(E, M.Rm)) {
        CSM_U32 Pin = kPinnedGpr[M.Rm & 15u];
        if ((E->LiveFlags & X86_FLAGS_OSZAP) == 0u) {
          JitBeforeWriteA64Reg(E, Pin);
          if (IsDec) EmitSubImm12(E, Is64Op, CSM_FALSE, Pin, Pin, 1u, CSM_FALSE);
          else       EmitAddImm12(E, Is64Op, CSM_FALSE, Pin, Pin, 1u, CSM_FALSE);
        } else {
          CSM_BOOL NeedPrevCf = CSM_FALSE;
          if ((E->LiveFlags & X86_FLAG_CF) != 0u) {
            JitPreserveCfForIncDec(E, CSM_TRUE, &NeedPrevCf);
          } else {
            JitDiscardVirtCc(E);
          }
          JitInvalidateMemCacheForX86(E, M.Rm);
          if (IsDec) EmitSubImm12(E, Is64Op, CSM_TRUE, Pin, Pin, 1u, CSM_FALSE);
          else       EmitAddImm12(E, Is64Op, CSM_TRUE, Pin, Pin, 1u, CSM_FALSE);
          CsmZeroMem(&E->VirtCc, sizeof(E->VirtCc));
          E->VirtCc.Valid      = CSM_TRUE;
          E->VirtCc.Kind       = IsDec ? CC_OP_DEC : CC_OP_INC;
          E->VirtCc.Size       = (CSM_U8)Size;
          E->VirtCc.InPlace    = CSM_TRUE;
          E->VirtCc.HasImmB    = CSM_TRUE;
          E->VirtCc.NeedPrevCf = NeedPrevCf;
          E->VirtCc.ResReg     = (CSM_U8)Pin;
          E->VirtCc.ImmB       = 1ULL;
          E->CcState           = CC_ST_VIRTUAL;
          E->NzcvKind          = NZCV_INCDEC;
        }
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }

      if (M.Mod == 3u) {
        EmitLoadGpr(E, A64_X0, M.Rm, Size, HasRex);
      } else {
        EmitCalcEaTlb(E, &M, AddrSize, NextRip, SegPrefix, Size, CSM_TRUE);
        EmitHostLoad(E, A64_X0, Size);
      }
      if ((E->LiveFlags & X86_FLAGS_OSZAP) == 0u) {
        if (IsDec) EmitSubImm12(E, Is64Op, CSM_FALSE, A64_X3, A64_X0, 1u, CSM_FALSE);
        else       EmitAddImm12(E, Is64Op, CSM_FALSE, A64_X3, A64_X0, 1u, CSM_FALSE);
        if (M.Mod != 3u) EmitHostStore(E, A64_X3, Size);
      } else {
        CSM_BOOL DummyPrevCf = CSM_FALSE;
        JitPreserveCfForIncDec(E, CSM_FALSE, &DummyPrevCf);
        EmitMovImm32(E, A64_X1, 1u);
        if (Size == 1u || Size == 2u) {
          CSM_U32 Sh = (Size == 1u) ? 24u : 16u;
          EmitLslImm(E, CSM_FALSE, A64_X2, A64_X0, Sh);
          EmitLslImm(E, CSM_FALSE, A64_X4, A64_X1, Sh);
          if (IsDec) EmitSubReg(E, CSM_FALSE, CSM_TRUE, A64_X3, A64_X2, A64_X4, A64_SH_LSL, 0);
          else       EmitAddReg(E, CSM_FALSE, CSM_TRUE, A64_X3, A64_X2, A64_X4, A64_SH_LSL, 0);
          EmitLsrImm(E, CSM_FALSE, A64_X3, A64_X3, Sh);
        } else {
          if (IsDec) EmitSubImm12(E, Is64Op, CSM_TRUE, A64_X3, A64_X0, 1u, CSM_FALSE);
          else       EmitAddImm12(E, Is64Op, CSM_TRUE, A64_X3, A64_X0, 1u, CSM_FALSE);
        }
        if (M.Mod != 3u) EmitHostStore(E, A64_X3, Size);
        EmitDeferCc(E, IsDec ? CC_OP_DEC : CC_OP_INC, Size, A64_X3, A64_X0, A64_X1);
        E->NzcvKind = NZCV_INCDEC;
      }
      if (M.Mod == 3u) {
        EmitStoreGpr(E, A64_X3, M.Rm, Size, HasRex);
      }
      *InsnLenOut = Pos;
      return JIT_INSN_CONT;
    }

    if (HasLock) {
      return JIT_INSN_UNSUP;
    }

    if (Op == 0xFFu && !Has66) {
      CSM_U32 StackSize = E->Is64 ? 8u : 4u;

      // FF /4 : JMP r/m64 (or r/m32) — terminates block
      if (Sub == 4u) {
        if (M.Mod == 3u) {
          EmitLoadGpr(E, A64_X3, M.Rm, StackSize, HasRex);
        } else {
          EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
          EmitTlbLookup(E, StackSize, CSM_FALSE);
          EmitHostLoad(E, A64_X3, StackSize);
        }
        if (E->Is64) {
          EmitCheckCanonical64(E, A64_X3);
        }
        EmitMovReg(E, E->Is64, A64_X1, A64_X3);
        EmitIndirectExit(E, InsnsDone + 1u);
        *InsnLenOut = Pos;
        return JIT_INSN_TERM;
      }

      // FF /2 : CALL r/m64 (or r/m32) — terminates block (paired with hardware BL/RET RSB!)
      if (Sub == 2u) {
        if (M.Mod == 3u) {
          EmitLoadGpr(E, A64_X3, M.Rm, StackSize, HasRex);
        } else {
          EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
          EmitTlbLookup(E, StackSize, CSM_FALSE);
          EmitHostLoad(E, A64_X3, StackSize);
        }
        if (E->Is64) {
          EmitCheckCanonical64(E, A64_X3);
        }
        // Flush VirtCc BEFORE loading X17 so EmitPushX3's JitBeforeWriteA64Reg(X28) never touches X17!
        JitFlushVirtCc(E);
        EmitMovReg(E, E->Is64, A64_X17, A64_X3); // X17 = TargetRip (survives EmitPushX3!)
        EmitMovImm64(E, A64_X3, NextRip);
        EmitPushX3(E); // Fault-atomic: bails before modifying RSP or RIP; X3 retains NextRip & X17 retains TargetRip!
        EmitMovReg(E, E->Is64, A64_X1, A64_X17);
        EmitSubImm12(E, CSM_TRUE, CSM_TRUE, A64_X15, A64_X15, InsnsDone + 1u, CSM_FALSE);
        CSM_U32 BrSkip1 = E->Pos;
        EmitBCondRel(E, A64_CC_LE, 0);
        EmitAddImm12(E, CSM_TRUE, CSM_FALSE, A64_X2, A64_SP, 0u, CSM_FALSE);
        EmitSubReg(E, CSM_TRUE, CSM_FALSE, A64_X2, A64_X29, A64_X2, A64_SH_LSL, 0);
        EmitCmpImm12(E, CSM_TRUE, A64_X2, JIT_RAS_MAX_DEPTH * 16u);
        CSM_U32 BrSkip2 = E->Pos;
        EmitBCondRel(E, A64_CC_HS, 0);
        CSM_U32 AdrPos = E->Pos;
        EmitAdrRel(E, A64_X4, 0);
        EmitStpPre64(E, A64_X3, A64_X4, A64_SP, -16);
        RecordExtCall(E, E->Ctx->IndirectDispatchStub); // BL pushes L_AfterCall; stub BRs to callee!
        CSM_U32 AfterCallPos = E->Pos;
        PatchAdrTo(E, AdrPos, AfterCallPos);
        EmitDirectExitEx(E, NextRip, 0u, CSM_FALSE, CSM_FALSE, 0u);
        PatchBranchTo(E, BrSkip1, FIX_BCOND, E->Pos);
        PatchBranchTo(E, BrSkip2, FIX_BCOND, E->Pos);
        RecordExtBranch(E, E->Ctx->IndirectDispatchStub);
        *InsnLenOut = Pos;
        return JIT_INSN_TERM;
      }

      // FF /6 : PUSH r/m64 (or r/m32)
      if (Sub == 6u) {
        if (M.Mod == 3u) {
          EmitLoadGpr(E, A64_X3, M.Rm, StackSize, HasRex);
        } else {
          EmitCalcEa(E, &M, AddrSize, NextRip, SegPrefix, CSM_TRUE);
          EmitTlbLookup(E, StackSize, CSM_FALSE);
          EmitHostLoad(E, A64_X3, StackSize);
        }
        EmitPushX3(E);
        *InsnLenOut = Pos;
        return JIT_INSN_CONT;
      }
    }

    return JIT_INSN_UNSUP;
  }

  return JIT_INSN_UNSUP;
}

// ---------------------------------------------------------------------------
// Runtime Trampoline & Fast Indirect-Branch Dispatch Stubs (CodeBase + 0)
// ---------------------------------------------------------------------------
static CSM_BOOL JitBuildRuntimeStubs(CSM_MACHINE *M, CSM_JIT_CTX *Ctx) {
  JIT_EMIT *Em = &Ctx->Emit;
  CsmZeroMem(Em, sizeof(*Em));
  Em->Buf = Ctx->StageBuf;
  Em->Cap = JIT_STAGE_WORDS;
  Em->Pos = 0u;

  // --- 1. TrampolineEntry(X0=Ctx, X1=Cpu, X2=FirstBlock, X3=Budget) ---
  CSM_U32 EntryWord = Em->Pos;
  EmitStpPre64(Em, A64_X29, A64_X30, A64_SP, -96);
  EmitAddImm12(Em, CSM_TRUE, CSM_FALSE, A64_X29, A64_SP, 0u, CSM_FALSE); // X29 = exact SP frame anchor for RAS unwind!
  EmitStpOff64(Em, A64_X19, A64_X20, A64_SP, 16);
  EmitStpOff64(Em, A64_X21, A64_X22, A64_SP, 32);
  EmitStpOff64(Em, A64_X23, A64_X24, A64_SP, 48);
  EmitStpOff64(Em, A64_X25, A64_X26, A64_SP, 64);
  EmitStpOff64(Em, A64_X27, A64_X28, A64_SP, 80);

  EmitMovReg(Em, CSM_TRUE, A64_X20, A64_X0); // X20 = Ctx
  EmitMovReg(Em, CSM_TRUE, A64_X19, A64_X1); // X19 = Cpu
  EmitMovReg(Em, CSM_TRUE, A64_X15, A64_X3); // X15 = BudgetRemaining
  EmitStrX(Em, A64_X3,  A64_X20, (CSM_U32)CSM_OFFSETOF(CSM_JIT_CTX, BurstInitBudget));
  EmitStrX(Em, A64_XZR, A64_X20, (CSM_U32)CSM_OFFSETOF(CSM_JIT_CTX, LastPatchPtr));
  if (Ctx->HwMmuActive) {
    // Pin TTBR1 shadow base offset 0xFFFF_8000_0000_0000 in X21!
    EmitMovImm64(Em, A64_X21, 0xFFFF800000000000ULL);
  } else {
    // Pin TlbRead in X21 (TlbWrite = X21 + (sizeof(TlbRead)>>12)<<12 in EmitTlbLookupReg, freeing X22 for R11!)
    EmitAddConst64(Em, A64_X21, A64_X19, (CSM_U64)CSM_OFFSETOF(CSM_CPU_STATE, TlbRead), A64_X4);
  }
  EmitLdrX(Em, A64_X23, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Rflags));
  EmitStrX(Em, A64_XZR, A64_X20, (CSM_U32)CSM_OFFSETOF(CSM_JIT_CTX, CcOp)); // Clean lazy flags

  // Load ALL 16 pinned x86-64 GPRs (RAX..R15 -> Rosetta 2 style!) + 8 pinned XMMs (V16..V23)
  EmitLdpOff64(Em, A64_X24, A64_X25, A64_X19, 0);   // RAX, RCX
  EmitLdpOff64(Em, A64_X26, A64_X27, A64_X19, 16);  // RDX, RBX
  EmitLdpOff64(Em, A64_X28, A64_X10, A64_X19, 32);  // RSP, RBP
  EmitLdpOff64(Em, A64_X11, A64_X12, A64_X19, 48);  // RSI, RDI
  EmitLdpOff64(Em, A64_X13, A64_X14, A64_X19, 64);  // R8,  R9
  EmitLdpOff64(Em, A64_X16, A64_X22, A64_X19, 80);  // R10, R11
  EmitLdpOff64(Em, A64_X6,  A64_X7,  A64_X19, 96);  // R12, R13
  EmitLdpOff64(Em, A64_X8,  A64_X9,  A64_X19, 112); // R14, R15
  EmitAddConst64(Em, A64_X4, A64_X19, (CSM_U64)CSM_OFFSETOF(CSM_CPU_STATE, Xmm), A64_X5);
  EmitLdpQOff(Em, 16u, 17u, A64_X4, 0);
  EmitLdpQOff(Em, 18u, 19u, A64_X4, 32);
  EmitLdpQOff(Em, 20u, 21u, A64_X4, 64);
  EmitLdpQOff(Em, 22u, 23u, A64_X4, 96);
  EmitBr(Em, A64_X2);

  // Align to 16 bytes
  while (Em->Pos & 3u) EmitWord(Em, 0xD503201Fu); // NOP

  // --- 1b. MaterializeFlagsStub (clobbers ONLY X2, X4, X17 & NZCV; updates X23 & clears CcOp) ---
  CSM_U32 MatFlagsWord = Em->Pos;
  EmitLdrX(Em, A64_X2,  A64_X20, (CSM_U32)CSM_OFFSETOF(CSM_JIT_CTX, CcOp));
  EmitStrX(Em, A64_XZR, A64_X20, (CSM_U32)CSM_OFFSETOF(CSM_JIT_CTX, CcOp));
  EmitUbfx(Em, CSM_FALSE, A64_X4, A64_X2, 0u, 4u);
  EmitCmpImm12(Em, CSM_FALSE, A64_X4, (CSM_U32)CC_OP_LOGIC);
  CSM_U32 BrMatLogic = Em->Pos;
  EmitBCondRel(Em, A64_CC_EQ, 0);

  // ADD(2) / SUB(3) / INC(4) / DEC(5): bit0=IsSub, bit2=PreserveCf, bits[5:4]=SzCode
  EmitLdpOff64(Em, A64_X17, A64_X4, A64_X20, (CSM_S32)CSM_OFFSETOF(CSM_JIT_CTX, CcA));
  EmitCmpImm12(Em, CSM_FALSE, A64_X2, 0x30u);
  CSM_U32 BrSz64 = Em->Pos;
  EmitBCondRel(Em, A64_CC_HS, 0);
  EmitCmpImm12(Em, CSM_FALSE, A64_X2, 0x20u);
  CSM_U32 BrSz32 = Em->Pos;
  EmitBCondRel(Em, A64_CC_HS, 0);
  EmitCmpImm12(Em, CSM_FALSE, A64_X2, 0x10u);
  CSM_U32 BrSz16 = Em->Pos;
  EmitBCondRel(Em, A64_CC_HS, 0);
  // 8-bit: shift to top of 32-bit word
  EmitLslImm(Em, CSM_FALSE, A64_X17, A64_X17, 24u);
  EmitLslImm(Em, CSM_FALSE, A64_X4,  A64_X4,  24u);
  CSM_U32 Br8To32 = Em->Pos;
  EmitBRel(Em, 0);
  // 16-bit: shift to top of 32-bit word, falls through to 32-bit!
  PatchBranchTo(Em, BrSz16, FIX_BCOND, Em->Pos);
  EmitLslImm(Em, CSM_FALSE, A64_X17, A64_X17, 16u);
  EmitLslImm(Em, CSM_FALSE, A64_X4,  A64_X4,  16u);
  // 32-bit ADDS / SUBS
  PatchBranchTo(Em, BrSz32,  FIX_BCOND, Em->Pos);
  PatchBranchTo(Em, Br8To32, FIX_B,     Em->Pos);
  CSM_U32 BrSub32 = Em->Pos;
  EmitTbzRel(Em, CSM_TRUE, A64_X2, 0u, 0);
  EmitAddReg(Em, CSM_FALSE, CSM_TRUE, A64_XZR, A64_X17, A64_X4, A64_SH_LSL, 0);
  CSM_U32 Br32Done1 = Em->Pos;
  EmitBRel(Em, 0);
  PatchBranchTo(Em, BrSub32, FIX_TBZ, Em->Pos);
  EmitSubReg(Em, CSM_FALSE, CSM_TRUE, A64_XZR, A64_X17, A64_X4, A64_SH_LSL, 0);
  CSM_U32 Br32Done2 = Em->Pos;
  EmitBRel(Em, 0);
  // 64-bit ADDS / SUBS
  PatchBranchTo(Em, BrSz64, FIX_BCOND, Em->Pos);
  CSM_U32 BrSub64 = Em->Pos;
  EmitTbzRel(Em, CSM_TRUE, A64_X2, 0u, 0);
  EmitAddReg(Em, CSM_TRUE, CSM_TRUE, A64_XZR, A64_X17, A64_X4, A64_SH_LSL, 0);
  CSM_U32 Br64Done = Em->Pos;
  EmitBRel(Em, 0);
  PatchBranchTo(Em, BrSub64, FIX_TBZ, Em->Pos);
  EmitSubReg(Em, CSM_TRUE, CSM_TRUE, A64_XZR, A64_X17, A64_X4, A64_SH_LSL, 0);

  // Extract NZCV -> X23 (OSZAP or OSZAPC)
  PatchBranchTo(Em, Br32Done1, FIX_B, Em->Pos);
  PatchBranchTo(Em, Br32Done2, FIX_B, Em->Pos);
  PatchBranchTo(Em, Br64Done,  FIX_B, Em->Pos);
  EmitMrsNzcv(Em, A64_X17);
  EmitLsrImm(Em, CSM_FALSE, A64_X17, A64_X17, 28u);
  CSM_U32 BrUpdCf = Em->Pos;
  EmitTbzRel(Em, CSM_FALSE, A64_X2, 2u, 0); // PreserveCf == 0 -> L_UpdCf
  // PreserveCf == 1 (INC/DEC): keep CF intact
  EmitMovz(Em, CSM_FALSE, A64_X4, (CSM_U16)X86_FLAGS_OSZAP, 0);
  EmitBicReg(Em, CSM_TRUE, A64_X23, A64_X23, A64_X4);
  EmitBfi(Em, CSM_TRUE, A64_X23, A64_X17, 11u, 1u);
  EmitLsrImm(Em, CSM_FALSE, A64_X17, A64_X17, 2u);
  EmitBfi(Em, CSM_TRUE, A64_X23, A64_X17, 6u, 2u);
  CSM_U32 BrToAfPf = Em->Pos;
  EmitBRel(Em, 0);
  // PreserveCf == 0 (ADD/SUB): update CF (invert ARM C on SUB)
  PatchBranchTo(Em, BrUpdCf, FIX_TBZ, Em->Pos);
  EmitMovz(Em, CSM_FALSE, A64_X4, (CSM_U16)X86_FLAGS_OSZAPC, 0);
  EmitBicReg(Em, CSM_TRUE, A64_X23, A64_X23, A64_X4);
  CSM_U32 BrNoInvC = Em->Pos;
  EmitTbzRel(Em, CSM_FALSE, A64_X2, 0u, 0);
  EmitLogicImmRaw(Em, CSM_FALSE, 2u, 0u, 31u, 0u, A64_X17, A64_X17); // EOR W17, W17, #2
  PatchBranchTo(Em, BrNoInvC, FIX_TBZ, Em->Pos);
  EmitBfi(Em, CSM_TRUE, A64_X23, A64_X17, 11u, 1u);
  EmitLsrImm(Em, CSM_FALSE, A64_X17, A64_X17, 1u);
  EmitBfi(Em, CSM_TRUE, A64_X23, A64_X17, 0u, 1u);
  EmitLsrImm(Em, CSM_FALSE, A64_X17, A64_X17, 1u);
  EmitBfi(Em, CSM_TRUE, A64_X23, A64_X17, 6u, 2u);

  // AF = (CcA ^ CcB ^ CcRes) & 0x10; PF = even_parity(CcRes[7:0])
  PatchBranchTo(Em, BrToAfPf, FIX_B, Em->Pos);
  EmitLdpOff64(Em, A64_X2, A64_X4, A64_X20, (CSM_S32)CSM_OFFSETOF(CSM_JIT_CTX, CcA));
  EmitLdrX(Em, A64_X17, A64_X20, (CSM_U32)CSM_OFFSETOF(CSM_JIT_CTX, CcRes));
  EmitEorReg(Em, CSM_FALSE, A64_X2, A64_X2, A64_X4, A64_SH_LSL, 0);
  EmitEorReg(Em, CSM_FALSE, A64_X2, A64_X2, A64_X17, A64_SH_LSL, 0);
  EmitLogicImmRaw(Em, CSM_FALSE, 0u, 0u, 28u, 0u, A64_X2, A64_X2); // AND #0x10
  EmitOrrReg(Em, CSM_TRUE, A64_X23, A64_X23, A64_X2);
  EmitUpdatePf(Em, A64_X17);
  EmitRet(Em);

  // LOGIC (AND/OR/XOR/TEST): CF=0, OF=0, AF=0, SF, ZF, PF
  PatchBranchTo(Em, BrMatLogic, FIX_BCOND, Em->Pos);
  EmitLdrX(Em, A64_X17, A64_X20, (CSM_U32)CSM_OFFSETOF(CSM_JIT_CTX, CcRes));
  EmitCmpImm12(Em, CSM_FALSE, A64_X2, 0x30u);
  CSM_U32 BrL64 = Em->Pos;
  EmitBCondRel(Em, A64_CC_HS, 0);
  EmitCmpImm12(Em, CSM_FALSE, A64_X2, 0x20u);
  CSM_U32 BrL32 = Em->Pos;
  EmitBCondRel(Em, A64_CC_HS, 0);
  EmitCmpImm12(Em, CSM_FALSE, A64_X2, 0x10u);
  CSM_U32 BrL16 = Em->Pos;
  EmitBCondRel(Em, A64_CC_HS, 0);
  EmitLslImm(Em, CSM_FALSE, A64_X4, A64_X17, 24u);
  EmitCmpImm12(Em, CSM_FALSE, A64_X4, 0u);
  CSM_U32 BrLDone8 = Em->Pos;
  EmitBRel(Em, 0);
  PatchBranchTo(Em, BrL16, FIX_BCOND, Em->Pos);
  EmitLslImm(Em, CSM_FALSE, A64_X4, A64_X17, 16u);
  EmitCmpImm12(Em, CSM_FALSE, A64_X4, 0u);
  CSM_U32 BrLDone16 = Em->Pos;
  EmitBRel(Em, 0);
  PatchBranchTo(Em, BrL32, FIX_BCOND, Em->Pos);
  EmitCmpImm12(Em, CSM_FALSE, A64_X17, 0u);
  CSM_U32 BrLDone32 = Em->Pos;
  EmitBRel(Em, 0);
  PatchBranchTo(Em, BrL64, FIX_BCOND, Em->Pos);
  EmitCmpImm12(Em, CSM_TRUE, A64_X17, 0u);
  PatchBranchTo(Em, BrLDone8,  FIX_B, Em->Pos);
  PatchBranchTo(Em, BrLDone16, FIX_B, Em->Pos);
  PatchBranchTo(Em, BrLDone32, FIX_B, Em->Pos);
  EmitMrsNzcv(Em, A64_X2);
  EmitMovz(Em, CSM_FALSE, A64_X4, (CSM_U16)X86_FLAGS_OSZAPC, 0);
  EmitBicReg(Em, CSM_TRUE, A64_X23, A64_X23, A64_X4);
  EmitLsrImm(Em, CSM_FALSE, A64_X2, A64_X2, 30u);
  EmitBfi(Em, CSM_TRUE, A64_X23, A64_X2, 6u, 2u);
  EmitUpdatePf(Em, A64_X17);
  EmitRet(Em);

  // Align to 16 bytes
  while (Em->Pos & 3u) EmitWord(Em, 0xD503201Fu); // NOP

  // --- 2. TrampolineExit (X1 = NextRip, W0 = ExitKind (0=normal, 1=mid-bail)) ---
  CSM_U32 ExitWord = Em->Pos;
  EmitAddImm12(Em, CSM_TRUE, CSM_FALSE, A64_SP, A64_X29, 0u, CSM_FALSE); // Unwind any pending RAS frames cleanly!
  EmitLdrX(Em, A64_X2, A64_X20, (CSM_U32)CSM_OFFSETOF(CSM_JIT_CTX, CcOp));
  CSM_U32 BrExitSkipMat = Em->Pos;
  EmitCbzRel(Em, CSM_TRUE, CSM_FALSE, A64_X2, 0);
  EmitBlRel(Em, (CSM_S32)MatFlagsWord - (CSM_S32)Em->Pos);
  PatchBranchTo(Em, BrExitSkipMat, FIX_CBZ, Em->Pos);
  EmitStrX(Em, A64_X1,  A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Rip));
  EmitStrX(Em, A64_X23, A64_X19, (CSM_U32)CSM_OFFSETOF(CSM_CPU_STATE, Rflags));
  EmitStpOff64(Em, A64_X24, A64_X25, A64_X19, 0);   // RAX, RCX
  EmitStpOff64(Em, A64_X26, A64_X27, A64_X19, 16);  // RDX, RBX
  EmitStpOff64(Em, A64_X28, A64_X10, A64_X19, 32);  // RSP, RBP
  EmitStpOff64(Em, A64_X11, A64_X12, A64_X19, 48);  // RSI, RDI
  EmitStpOff64(Em, A64_X13, A64_X14, A64_X19, 64);  // R8,  R9
  EmitStpOff64(Em, A64_X16, A64_X22, A64_X19, 80);  // R10, R11
  EmitStpOff64(Em, A64_X6,  A64_X7,  A64_X19, 96);  // R12, R13
  EmitStpOff64(Em, A64_X8,  A64_X9,  A64_X19, 112); // R14, R15
  EmitAddConst64(Em, A64_X4, A64_X19, (CSM_U64)CSM_OFFSETOF(CSM_CPU_STATE, Xmm), A64_X5);
  EmitStpQOff(Em, 16u, 17u, A64_X4, 0);
  EmitStpQOff(Em, 18u, 19u, A64_X4, 32);
  EmitStpQOff(Em, 20u, 21u, A64_X4, 64);
  EmitStpQOff(Em, 22u, 23u, A64_X4, 96);
  // BurstDone = BurstInitBudget - X15; X0 = BurstDone | (ExitKind << 32)
  EmitLdrX(Em, A64_X2, A64_X20, (CSM_U32)CSM_OFFSETOF(CSM_JIT_CTX, BurstInitBudget));
  EmitSubReg(Em, CSM_TRUE, CSM_FALSE, A64_X2, A64_X2, A64_X15, A64_SH_LSL, 0);
  EmitLogicReg(Em, CSM_TRUE, 1u, CSM_FALSE, A64_X0, A64_X2, A64_X0, A64_SH_LSL, 32u);
  EmitLdpOff64(Em, A64_X27, A64_X28, A64_SP, 80);
  EmitLdpOff64(Em, A64_X25, A64_X26, A64_SP, 64);
  EmitLdpOff64(Em, A64_X23, A64_X24, A64_SP, 48);
  EmitLdpOff64(Em, A64_X21, A64_X22, A64_SP, 32);
  EmitLdpOff64(Em, A64_X19, A64_X20, A64_SP, 16);
  EmitLdpPost64(Em, A64_X29, A64_X30, A64_SP, 96);
  EmitRet(Em);

  while (Em->Pos & 3u) EmitWord(Em, 0xD503201Fu);

  // --- 3. IndirectDispatchStub (X1 = TargetRip, X15 = BudgetRemaining) ---
  // Looks up TargetRip in Ctx->FastMap[65536] in ~6 cycles without ever returning to C!
  // Keeps Global (PTE_G=1) kernel entries hot across MOV CR3 context switches via GlobalKeyGen!
  CSM_U32 DispWord = Em->Pos;
  EmitCmpImm12(Em, CSM_TRUE, A64_X15, 0);
  CSM_U32 BrBudget = Em->Pos;
  EmitBCondRel(Em, A64_CC_LE, 0);

  // X2 = (X1 ^ (X1 >> 16)) & 0xFFFF  (JIT_FASTMAP_BITS == 16; preserves byte-aligned x86 RIP bits [1:0]!)
  EmitEorReg(Em, CSM_TRUE, A64_X2, A64_X1, A64_X1, A64_SH_LSR, 16u);
  EmitLogicImmRaw(Em, CSM_TRUE, 0u, 1u, 0u, 15u, A64_X2, A64_X2);

  // X3 = &Ctx->FastMap[X2] (FastMap is at offset 32, entry size 32)
  EmitAddImm12(Em, CSM_TRUE, CSM_FALSE, A64_X3, A64_X20, (CSM_U32)CSM_OFFSETOF(CSM_JIT_CTX, FastMap), CSM_FALSE);
  EmitAddReg(Em, CSM_TRUE, CSM_FALSE, A64_X3, A64_X3, A64_X2, A64_SH_LSL, 5u);

  EmitLdpOff64(Em, A64_X4, A64_X5, A64_X3, 0);  // X4 = Entry.LinearRip, X5 = Entry.KeyGen
  EmitLdpOff64(Em, A64_X0, A64_X2, A64_X20, 0); // X0 = Ctx->ActiveKeyGen, X2 = Ctx->GlobalKeyGen
  EmitCmpReg(Em, CSM_TRUE, A64_X4, A64_X1);
  CSM_U32 BrMiss1 = Em->Pos;
  EmitBCondRel(Em, A64_CC_NE, 0);
  EmitCmpReg(Em, CSM_TRUE, A64_X5, A64_X0);
  CSM_U32 BrHit = Em->Pos;
  EmitBCondRel(Em, A64_CC_EQ, 0);
  EmitCmpReg(Em, CSM_TRUE, A64_X5, A64_X2);
  CSM_U32 BrMiss2 = Em->Pos;
  EmitBCondRel(Em, A64_CC_NE, 0);

  PatchBranchTo(Em, BrHit, FIX_BCOND, Em->Pos);
  EmitStrX(Em, A64_XZR, A64_X20, (CSM_U32)CSM_OFFSETOF(CSM_JIT_CTX, LastPatchPtr)); // Clear stale patch hint on FastMap hit
  EmitLdrX(Em, A64_X17, A64_X3, 16u);          // X17 = Entry.NativeCode
  EmitBr(Em, A64_X17);

  CSM_U32 DispExit = Em->Pos;
  PatchBranchTo(Em, BrBudget, FIX_BCOND, DispExit);
  PatchBranchTo(Em, BrMiss1,  FIX_BCOND, DispExit);
  PatchBranchTo(Em, BrMiss2,  FIX_BCOND, DispExit);
  EmitMovz(Em, CSM_FALSE, A64_X0, 0, 0);       // ExitKind = 0 (normal/miss)
  EmitBRel(Em, (CSM_S32)ExitWord - (CSM_S32)Em->Pos);

  if (Em->Overflow) {
    return CSM_FALSE;
  }

  CSM_SIZE Bytes   = (CSM_SIZE)Em->Pos * 4u;
  CSM_SIZE Aligned = CSM_ALIGN_UP(Bytes, JIT_CODE_ALIGN);
  if (Aligned > Ctx->CodeCap) {
    return CSM_FALSE;
  }

  if (M->Host.JitWriteProtect) {
    M->Host.JitWriteProtect(CSM_TRUE);
  }
  CsmCopyMem(Ctx->CodeBase, Em->Buf, Bytes);
  JitFlushICache(M, Ctx->CodeBase, Bytes);
  if (M->Host.JitWriteProtect) {
    M->Host.JitWriteProtect(CSM_FALSE);
  }

  Ctx->TrampolineEntry      = Ctx->CodeBase + (CSM_SIZE)EntryWord    * 4u;
  Ctx->TrampolineExit       = Ctx->CodeBase + (CSM_SIZE)ExitWord     * 4u;
  Ctx->IndirectDispatchStub = Ctx->CodeBase + (CSM_SIZE)DispWord     * 4u;
  Ctx->MaterializeFlagsStub = Ctx->CodeBase + (CSM_SIZE)MatFlagsWord * 4u;
  Ctx->StubsEnd             = Aligned;
  Ctx->CodeUsed             = Aligned;
  return CSM_TRUE;
}

// ---------------------------------------------------------------------------
// Fault-Exact Intra-Block Dead-Flag Liveness Analyzer
// ---------------------------------------------------------------------------
static CSM_U32 JitCcReadMask(CSM_U32 Cc) {
  switch (Cc & 0xFu) {
    case 0x0u: case 0x1u: return X86_FLAG_OF;
    case 0x2u: case 0x3u: return X86_FLAG_CF;
    case 0x4u: case 0x5u: return X86_FLAG_ZF;
    case 0x6u: case 0x7u: return X86_FLAG_CF | X86_FLAG_ZF;
    case 0x8u: case 0x9u: return X86_FLAG_SF;
    case 0xAu: case 0xBu: return X86_FLAG_PF;
    case 0xCu: case 0xDu: return X86_FLAG_SF | X86_FLAG_OF;
    default:              return X86_FLAG_ZF | X86_FLAG_SF | X86_FLAG_OF;
  }
}

// Fast pre-scan of block instruction lengths & flag read/write masks (conservative on memory/bail!)
static CSM_U32 JitPrescanFlagLiveness(const JIT_EMIT *E, const CSM_U8 *Code, CSM_U32 PageRem,
                                      CSM_U64 ScanRip, CSM_BOOL Is64, CSM_BOOL SseReady,
                                      CSM_U32 LiveAfterOut[JIT_MAX_INSNS_PER_BLOCK],
                                      CSM_BOOL NeedNzcvOut[JIT_MAX_INSNS_PER_BLOCK]) {
  CSM_U32  Reads[JIT_MAX_INSNS_PER_BLOCK];
  CSM_U32  Writes[JIT_MAX_INSNS_PER_BLOCK];
  CSM_BOOL ConsumesNzcv[JIT_MAX_INSNS_PER_BLOCK];
  CSM_U32  Count = 0u;
  CSM_U32  Off   = 0u;
  CSM_BOOL TermIsJmp     = CSM_FALSE;
  CSM_BOOL TermIsJcc     = CSM_FALSE;
  CSM_U64  TermTargetRip = 0ULL;
  CSM_U64  TermFallRip   = 0ULL;

  while (Count < JIT_MAX_INSNS_PER_BLOCK && Off < PageRem) {
    CSM_U32 MaxLen = (PageRem - Off) < 15u ? (PageRem - Off) : 15u;
    const CSM_U8 *C = Code + Off;
    CSM_U32 Pos = 0u;
    CSM_BOOL Has66 = CSM_FALSE, Has67 = CSM_FALSE, HasLock = CSM_FALSE;
    CSM_U8 Rep = 0u, Seg = 0u, Rex = 0u;
    while (Pos < MaxLen) {
      CSM_U8 B = C[Pos];
      if (B == 0x66u) { Has66 = CSM_TRUE; Rex = 0; Pos++; continue; }
      if (B == 0x67u) { Has67 = CSM_TRUE; Rex = 0; Pos++; continue; }
      if (B == 0xF0u) { HasLock = CSM_TRUE; Rex = 0; Pos++; continue; }
      if (B == 0xF2u || B == 0xF3u) { Rep = B; Rex = 0; Pos++; continue; }
      if (B == 0x26u || B == 0x2Eu || B == 0x36u || B == 0x3Eu || B == 0x64u || B == 0x65u) {
        Seg = B; Rex = 0; Pos++; continue;
      }
      if (Is64 && B >= 0x40u && B <= 0x4Fu) { Rex = B; Pos++; continue; }
      break;
    }
    if (Pos >= MaxLen || HasLock || (!Is64 && (Has67 || Seg == 0x64u || Seg == 0x65u))) {
      break;
    }
    CSM_U8 Op = C[Pos++];
    if (Rep != 0u && !(Rep == 0xF3u && (Op == 0x90u || Op == 0xC3u))) {
      break;
    }

    CSM_U32 Rd = 0u, Wr = 0u;
    CSM_BOOL Term = CSM_FALSE;
    CSM_BOOL Ok   = CSM_FALSE;
    CSM_BOOL UsesNzcv = CSM_FALSE;
    X86_MODRM Mod;

    if (Op == 0x90u && !(Rex & 1u)) {
      Ok = CSM_TRUE;
    } else if (Op >= 0x90u && Op <= 0x97u) {
      Ok = CSM_TRUE;
    } else if (Op == 0x98u || Op == 0x99u || Op == 0xFCu || Op == 0xFDu) {
      if (Op >= 0xFCu || !Has66) Ok = CSM_TRUE;
    } else if (Op == 0xF8u || Op == 0xF9u) {
      Wr = X86_FLAG_CF; Ok = CSM_TRUE;
    } else if (Op == 0xF5u) {
      Rd = X86_FLAG_CF; Wr = X86_FLAG_CF; Ok = CSM_TRUE;
    } else if (Op == 0xC9u) {
      if (!Has66) { Rd = X86_FLAGS_OSZAPC; Ok = CSM_TRUE; }
    } else if (!Is64 && Op >= 0x40u && Op <= 0x4Fu) {
      Wr = X86_FLAGS_OSZAP; Ok = CSM_TRUE;
    } else if (Op >= 0x50u && Op <= 0x5Fu) {
      if (!Has66) { Rd = X86_FLAGS_OSZAPC; Ok = CSM_TRUE; } // stack mem access can bail
    } else if (Op == 0x8Du) {
      if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod) && Mod.Mod != 3u) Ok = CSM_TRUE;
    } else if ((Op >= 0x87u && Op <= 0x8Bu)) {
      if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod)) {
        if (Mod.Mod != 3u) Rd = X86_FLAGS_OSZAPC; // memory can bail on TLB miss
        Ok = CSM_TRUE;
      }
    } else if (Op >= 0xB0u && Op <= 0xB7u) {
      if (Pos + 1u <= MaxLen) { Pos += 1u; Ok = CSM_TRUE; }
    } else if (Op >= 0xB8u && Op <= 0xBFu) {
      CSM_U32 Sz = ResolveOpSize(Is64, Rex, Has66);
      if (Pos + Sz <= MaxLen) { Pos += Sz; Ok = CSM_TRUE; }
    } else if (Op == 0x63u && Is64) {
      if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod)) {
        if (Mod.Mod != 3u) Rd = X86_FLAGS_OSZAPC;
        Ok = CSM_TRUE;
      }
    } else if (Op < 0x40u && (Op & 7u) <= 5u) {
      CSM_U32 Alu = (CSM_U32)(Op >> 3);
      CSM_U32 Sub = (CSM_U32)(Op & 7u);
      CSM_U32 Sz  = ((Sub & 1u) == 0u) ? 1u : ResolveOpSize(Is64, Rex, Has66);
      if (!((Alu == 2u || Alu == 3u) && Sz != 4u && Sz != 8u)) {
        CSM_U32 BaseRd = (Alu == 2u || Alu == 3u) ? X86_FLAG_CF : 0u;
        if (Sub == 4u || Sub == 5u) {
          CSM_U32 ImmSz = (Sz == 8u) ? 4u : Sz;
          if (Pos + ImmSz <= MaxLen) { Pos += ImmSz; Rd = BaseRd; Wr = X86_FLAGS_OSZAPC; Ok = CSM_TRUE; }
        } else if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod)) {
          Rd = BaseRd | ((Mod.Mod != 3u) ? X86_FLAGS_OSZAPC : 0u);
          Wr = X86_FLAGS_OSZAPC;
          Ok = CSM_TRUE;
        }
      }
    } else if (Op == 0x80u || Op == 0x81u || Op == 0x83u) {
      if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod)) {
        CSM_U32 Alu = (CSM_U32)(Mod.Reg & 7u);
        CSM_U32 Sz  = (Op == 0x80u) ? 1u : ResolveOpSize(Is64, Rex, Has66);
        if (!((Alu == 2u || Alu == 3u) && Sz != 4u && Sz != 8u)) {
          CSM_U32 ImmSz = (Op == 0x80u || Op == 0x83u) ? 1u : ((Sz == 8u) ? 4u : Sz);
          if (Pos + ImmSz <= MaxLen) {
            Pos += ImmSz;
            Rd = ((Alu == 2u || Alu == 3u) ? X86_FLAG_CF : 0u) | ((Mod.Mod != 3u) ? X86_FLAGS_OSZAPC : 0u);
            Wr = X86_FLAGS_OSZAPC;
            Ok = CSM_TRUE;
          }
        }
      }
    } else if (Op == 0x84u || Op == 0x85u) {
      if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod)) {
        if (Mod.Mod != 3u) Rd = X86_FLAGS_OSZAPC;
        Wr = X86_FLAGS_OSZAPC;
        Ok = CSM_TRUE;
      }
    } else if (Op == 0xA8u || Op == 0xA9u) {
      CSM_U32 Sz = (Op == 0xA8u) ? 1u : ResolveOpSize(Is64, Rex, Has66);
      CSM_U32 ImmSz = (Sz == 8u) ? 4u : Sz;
      if (Pos + ImmSz <= MaxLen) { Pos += ImmSz; Wr = X86_FLAGS_OSZAPC; Ok = CSM_TRUE; }
    } else if (Op == 0xC6u || Op == 0xC7u) {
      if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod) && (Mod.Reg & 7u) == 0u) {
        CSM_U32 Sz = (Op == 0xC6u) ? 1u : ResolveOpSize(Is64, Rex, Has66);
        CSM_U32 ImmSz = (Sz == 8u) ? 4u : Sz;
        if (Pos + ImmSz <= MaxLen) {
          Pos += ImmSz;
          if (Mod.Mod != 3u) Rd = X86_FLAGS_OSZAPC;
          Ok = CSM_TRUE;
        }
      }
    } else if (Op == 0xF6u || Op == 0xF7u) {
      if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod)) {
        CSM_U32 Sub = (CSM_U32)(Mod.Reg & 7u);
        CSM_U32 Sz  = (Op == 0xF6u) ? 1u : ResolveOpSize(Is64, Rex, Has66);
        if (Sub == 0u || Sub == 1u) {
          CSM_U32 ImmSz = (Sz == 8u) ? 4u : Sz;
          if (Pos + ImmSz <= MaxLen) {
            Pos += ImmSz;
            if (Mod.Mod != 3u) Rd = X86_FLAGS_OSZAPC;
            Wr = X86_FLAGS_OSZAPC;
            Ok = CSM_TRUE;
          }
        } else if (Sub == 2u) {
          if (Mod.Mod != 3u) Rd = X86_FLAGS_OSZAPC;
          Ok = CSM_TRUE;
        } else if (Sub == 3u) {
          if (Mod.Mod != 3u) Rd = X86_FLAGS_OSZAPC;
          Wr = X86_FLAGS_OSZAPC;
          Ok = CSM_TRUE;
        } else if (Op == 0xF7u && (Sz == 4u || Sz == 8u) && (Sub == 4u || Sub == 5u)) {
          if (Mod.Mod != 3u) Rd = X86_FLAGS_OSZAPC;
          Wr = X86_FLAG_CF | X86_FLAG_OF;
          Ok = CSM_TRUE;
        } else if (Op == 0xF7u && (Sz == 4u || Sz == 8u) && (Sub == 6u || Sub == 7u)) {
          Rd = X86_FLAGS_OSZAPC; // Can bail on #DE or 128-bit dividend
          Wr = 0u;
          Ok = CSM_TRUE;
        }
      }
    } else if (Op == 0xFEu || Op == 0xFFu) {
      if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod)) {
        CSM_U32 Sub = (CSM_U32)(Mod.Reg & 7u);
        if (Sub == 0u || Sub == 1u) {
          if (Mod.Mod != 3u) Rd = X86_FLAGS_OSZAPC;
          Wr = X86_FLAGS_OSZAP;
          Ok = CSM_TRUE;
        } else if (Op == 0xFFu && !Has66 && (Sub == 2u || Sub == 4u)) {
          Rd = X86_FLAGS_OSZAPC; Term = CSM_TRUE; Ok = CSM_TRUE;
        } else if (Op == 0xFFu && !Has66 && Sub == 6u) {
          Rd = X86_FLAGS_OSZAPC; Ok = CSM_TRUE;
        }
      }
    } else if (Op == 0x69u || Op == 0x6Bu) {
      if (!(Has66 && !(Is64 && (Rex & 8u))) && DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod)) {
        CSM_U32 ImmSz = (Op == 0x6Bu) ? 1u : 4u;
        if (Pos + ImmSz <= MaxLen) {
          Pos += ImmSz;
          Rd = (Mod.Mod != 3u) ? X86_FLAGS_OSZAPC : 0u;
          Wr = X86_FLAG_CF | X86_FLAG_OF;
          Ok = CSM_TRUE;
        }
      }
    } else if (Op == 0xC0u || Op == 0xC1u || Op == 0xD0u || Op == 0xD1u || Op == 0xD2u || Op == 0xD3u) {
      if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod)) {
        CSM_U32  Sub     = (CSM_U32)(Mod.Reg & 7u);
        CSM_BOOL NeedImm = (Op == 0xC0u || Op == 0xC1u);
        CSM_BOOL IsVarCl = (Op == 0xD2u || Op == 0xD3u);
        CSM_U32  Sz      = (Op == 0xC0u || Op == 0xD0u || Op == 0xD2u) ? 1u : ResolveOpSize(Is64, Rex, Has66);
        if (Sub != 2u && Sub != 3u && (!NeedImm || Pos + 1u <= MaxLen) &&
            (!IsVarCl || Sz == 4u || Sz == 8u)) {
          CSM_U32 Mask = (Sz == 8u) ? 63u : 31u;
          CSM_U32 Cnt  = NeedImm ? ((CSM_U32)C[Pos++] & Mask) : ((Op == 0xD0u || Op == 0xD1u) ? 1u : 0u);
          if (IsVarCl || !((Sz == 1u || Sz == 2u) && Sub >= 4u && Cnt >= Sz * 8u)) {
            // Only kill flags on known non-zero constant shifts (variable CL can be 0!)
            if (Mod.Mod != 3u) Rd = X86_FLAGS_OSZAPC;
            if (!IsVarCl && Cnt != 0u) {
              if (Sub == 0u || Sub == 1u) {
                Wr = (Cnt == 1u) ? (X86_FLAG_CF | X86_FLAG_OF) : X86_FLAG_CF;
              } else {
                Wr = (Cnt == 1u) ? X86_FLAGS_OSZAPC : (X86_FLAGS_OSZAPC & ~X86_FLAG_OF);
              }
            }
            Ok = CSM_TRUE;
          }
        }
      }
    } else if (Op == 0x70u || (Op > 0x70u && Op <= 0x7Fu)) {
      if (!Has66 && Pos + 1u <= MaxLen) {
        CSM_S8 Rel = (CSM_S8)C[Pos++];
        TermIsJcc     = CSM_TRUE;
        TermFallRip   = MaskRip(Is64, ScanRip + Off + Pos);
        TermTargetRip = MaskRip(Is64, TermFallRip + (CSM_U64)(CSM_S64)Rel);
        Rd = JitCcReadMask(Op & 0xFu); UsesNzcv = CSM_TRUE; Term = CSM_TRUE; Ok = CSM_TRUE;
      }
    } else if (Op == 0xEBu && !Has66 && Pos + 1u <= MaxLen) {
      CSM_S8 Rel = (CSM_S8)C[Pos++];
      TermIsJmp     = CSM_TRUE;
      TermTargetRip = MaskRip(Is64, ScanRip + Off + Pos + (CSM_U64)(CSM_S64)Rel);
      Term = CSM_TRUE; Ok = CSM_TRUE;
    } else if (Op == 0xE9u && !Has66 && Pos + 4u <= MaxLen) {
      CSM_S32 Rel = (CSM_S32)CsmReadLe32(C + Pos);
      Pos += 4u;
      TermIsJmp     = CSM_TRUE;
      TermTargetRip = MaskRip(Is64, ScanRip + Off + Pos + (CSM_U64)(CSM_S64)Rel);
      Term = CSM_TRUE; Ok = CSM_TRUE;
    } else if (Op == 0xEBu || Op == 0xE9u || Op == 0xE8u || Op == 0xC3u || Op == 0xC2u) {
      Term = CSM_TRUE; Ok = CSM_TRUE;
    } else if (Op == 0x0Fu && Pos < MaxLen) {
      CSM_U8 Op2 = C[Pos++];
      if (Op2 >= 0x80u && Op2 <= 0x8Fu && !Has66 && Pos + 4u <= MaxLen) {
        CSM_S32 Rel = (CSM_S32)CsmReadLe32(C + Pos);
        Pos += 4u;
        TermIsJcc     = CSM_TRUE;
        TermFallRip   = MaskRip(Is64, ScanRip + Off + Pos);
        TermTargetRip = MaskRip(Is64, TermFallRip + (CSM_U64)(CSM_S64)Rel);
        Rd = JitCcReadMask(Op2 & 0xFu); UsesNzcv = CSM_TRUE; Term = CSM_TRUE; Ok = CSM_TRUE;
      } else if (Op2 == 0xAFu && !(Has66 && !(Is64 && (Rex & 8u))) &&
                 DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod)) {
        Rd = (Mod.Mod != 3u) ? X86_FLAGS_OSZAPC : 0u;
        Wr = X86_FLAG_CF | X86_FLAG_OF;
        Ok = CSM_TRUE;
      } else if ((Op2 == 0xB6u || Op2 == 0xB7u || Op2 == 0xBEu || Op2 == 0xBFu ||
                  Op2 == 0x1Fu || Op2 == 0x0Du || Op2 == 0x18u || Op2 == 0xC3u) &&
                 DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod)) {
        if (Op2 != 0x1Fu && Op2 != 0x0Du && Op2 != 0x18u && Mod.Mod != 3u) Rd = X86_FLAGS_OSZAPC;
        Ok = CSM_TRUE;
      } else if (Op2 >= 0xC8u && Op2 <= 0xCFu) {
        Ok = CSM_TRUE;
      } else if (Op2 >= 0x40u && Op2 <= 0x4Fu && !(Has66 && !(Is64 && (Rex & 8u))) &&
                 DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod)) {
        Rd = JitCcReadMask(Op2 & 0xFu) | ((Mod.Mod != 3u) ? X86_FLAGS_OSZAPC : 0u);
        UsesNzcv = CSM_TRUE;
        Ok = CSM_TRUE;
      } else if (Op2 >= 0x90u && Op2 <= 0x9Fu && DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod)) {
        Rd = JitCcReadMask(Op2 & 0xFu) | ((Mod.Mod != 3u) ? X86_FLAGS_OSZAPC : 0u);
        UsesNzcv = CSM_TRUE;
        Ok = CSM_TRUE;
      } else if (SseReady && (Op2 == 0x2Eu || Op2 == 0x2Fu) && DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod)) {
        Rd = (Mod.Mod != 3u) ? X86_FLAGS_OSZAPC : 0u;
        Wr = X86_FLAGS_OSZAPC;
        Ok = CSM_TRUE;
      } else if (SseReady && (Op2 == 0x10u || Op2 == 0x11u || Op2 == 0x14u || Op2 == 0x15u ||
                  Op2 == 0x28u || Op2 == 0x29u || Op2 == 0x54u || Op2 == 0x55u ||
                  Op2 == 0x56u || Op2 == 0x57u || Op2 == 0x58u || Op2 == 0x59u ||
                  Op2 == 0x5Au || Op2 == 0x5Bu || Op2 == 0x5Cu || Op2 == 0x5Eu ||
                  Op2 == 0x6Eu || Op2 == 0x6Fu || Op2 == 0x7Eu || Op2 == 0x7Fu ||
                  Op2 == 0xD6u || Op2 == 0xDBu || Op2 == 0xDFu || Op2 == 0xEBu || Op2 == 0xEFu) &&
                 DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod)) {
        if (Mod.Mod != 3u) Rd = X86_FLAGS_OSZAPC;
        Ok = CSM_TRUE;
      }
    }

    if (!Ok) {
      break;
    }
    Reads[Count]        = Rd;
    Writes[Count]       = Wr;
    ConsumesNzcv[Count] = UsesNzcv;
    Count++;
    Off += Pos;
    if (Term) {
      break;
    }
  }

  // Backward liveness propagation (prove dead OSZAPC across same-page JMP/Jcc targets!)
  CSM_U32 Live = X86_FLAGS_OSZAPC;
  if (E != NULL) {
    if (TermIsJmp && JitTargetKillsFlags(E, TermTargetRip)) {
      Live = 0u;
    } else if (TermIsJcc &&
               JitTargetKillsFlags(E, TermTargetRip) &&
               JitTargetKillsFlags(E, TermFallRip)) {
      Live = 0u;
    }
  }
  for (CSM_S32 i = (CSM_S32)Count - 1; i >= 0; i--) {
    LiveAfterOut[i] = Live;
    NeedNzcvOut[i]  = (i + 1 < (CSM_S32)Count) ? ConsumesNzcv[i + 1] : CSM_FALSE;
    Live = (Live & ~Writes[i]) | Reads[i];
  }
  return Count;
}

// Prove whether a same-page branch target unconditionally kills ALL 6 OSZAPC flags
// via non-faulting register-only instructions before any flag read, branch, or bail!
static CSM_BOOL JitTargetKillsFlags(const JIT_EMIT *E, CSM_U64 TargetRip) {
  if (!E || !E->BlockCodePtr || (TargetRip & ~0xFFFULL) != (E->BlockLinearRip & ~0xFFFULL)) {
    return CSM_FALSE;
  }
  const CSM_U8 *TCode = NULL;
  CSM_U32 TRem = 0u;
  if (TargetRip >= E->BlockLinearRip) {
    CSM_U64 Diff = TargetRip - E->BlockLinearRip;
    if (Diff >= (CSM_U64)E->BlockPageRem) {
      return CSM_FALSE;
    }
    TCode = E->BlockCodePtr + (CSM_SIZE)Diff;
    TRem  = E->BlockPageRem - (CSM_U32)Diff;
  } else if (E->BlockCodeIsRam) {
    CSM_U64 Diff = E->BlockLinearRip - TargetRip;
    TCode = E->BlockCodePtr - (CSM_SIZE)Diff;
    TRem  = 4096u - (CSM_U32)(TargetRip & 0xFFFULL);
  } else {
    return CSM_FALSE;
  }

  CSM_U32 Off = 0u;
  for (CSM_U32 Step = 0u; Step < 12u && Off < TRem; Step++) {
    CSM_U32 MaxLen = (TRem - Off) < 15u ? (TRem - Off) : 15u;
    const CSM_U8 *C = TCode + Off;
    CSM_U32 Pos = 0u;
    CSM_BOOL Has66 = CSM_FALSE, Has67 = CSM_FALSE, HasLock = CSM_FALSE;
    CSM_U8 Rep = 0u, Seg = 0u, Rex = 0u;
    while (Pos < MaxLen) {
      CSM_U8 B = C[Pos];
      if (B == 0x66u) { Has66 = CSM_TRUE; Rex = 0; Pos++; continue; }
      if (B == 0x67u) { Has67 = CSM_TRUE; Rex = 0; Pos++; continue; }
      if (B == 0xF0u) { HasLock = CSM_TRUE; Rex = 0; Pos++; continue; }
      if (B == 0xF2u || B == 0xF3u) { Rep = B; Rex = 0; Pos++; continue; }
      if (B == 0x26u || B == 0x2Eu || B == 0x36u || B == 0x3Eu || B == 0x64u || B == 0x65u) {
        Seg = B; Rex = 0; Pos++; continue;
      }
      if (E->Is64 && B >= 0x40u && B <= 0x4Fu) { Rex = B; Pos++; continue; }
      break;
    }
    if (Pos >= MaxLen || HasLock || Rep != 0u || (!E->Is64 && (Has67 || Seg == 0x64u || Seg == 0x65u))) {
      return CSM_FALSE;
    }
    CSM_U8 Op = C[Pos++];
    X86_MODRM Mod;

    // Non-flag-reading, non-bailing reg-only ALU that unconditionally writes ALL OSZAPC!
    if (Op < 0x40u && (Op & 7u) <= 5u) {
      CSM_U32 Alu = (CSM_U32)(Op >> 3);
      CSM_U32 Sub = (CSM_U32)(Op & 7u);
      if (Alu == 2u || Alu == 3u) return CSM_FALSE; // ADC/SBB reads CF!
      CSM_U32 Sz = ((Sub & 1u) == 0u) ? 1u : ResolveOpSize(E->Is64, Rex, Has66);
      if (Sub == 4u || Sub == 5u) {
        CSM_U32 ImmSz = (Sz == 8u) ? 4u : Sz;
        return (Pos + ImmSz <= MaxLen) ? CSM_TRUE : CSM_FALSE;
      }
      return (DecodeModRm(C, MaxLen, &Pos, E->Is64, Rex, &Mod) && Mod.Mod == 3u) ? CSM_TRUE : CSM_FALSE;
    }
    if (Op == 0x80u || Op == 0x81u || Op == 0x83u) {
      if (!DecodeModRm(C, MaxLen, &Pos, E->Is64, Rex, &Mod) || Mod.Mod != 3u) return CSM_FALSE;
      CSM_U32 Alu = (CSM_U32)(Mod.Reg & 7u);
      if (Alu == 2u || Alu == 3u) return CSM_FALSE;
      CSM_U32 Sz = (Op == 0x80u) ? 1u : ResolveOpSize(E->Is64, Rex, Has66);
      CSM_U32 ImmSz = (Op == 0x80u || Op == 0x83u) ? 1u : ((Sz == 8u) ? 4u : Sz);
      return (Pos + ImmSz <= MaxLen) ? CSM_TRUE : CSM_FALSE;
    }
    if (Op == 0x84u || Op == 0x85u) {
      return (DecodeModRm(C, MaxLen, &Pos, E->Is64, Rex, &Mod) && Mod.Mod == 3u) ? CSM_TRUE : CSM_FALSE;
    }
    if (Op == 0xA8u || Op == 0xA9u) {
      CSM_U32 Sz = (Op == 0xA8u) ? 1u : ResolveOpSize(E->Is64, Rex, Has66);
      CSM_U32 ImmSz = (Sz == 8u) ? 4u : Sz;
      return (Pos + ImmSz <= MaxLen) ? CSM_TRUE : CSM_FALSE;
    }
    if (Op == 0xF6u || Op == 0xF7u) {
      if (DecodeModRm(C, MaxLen, &Pos, E->Is64, Rex, &Mod) && Mod.Mod == 3u) {
        CSM_U32 Sub = (CSM_U32)(Mod.Reg & 7u);
        CSM_U32 Sz  = (Op == 0xF6u) ? 1u : ResolveOpSize(E->Is64, Rex, Has66);
        if (Sub == 0u || Sub == 1u) {
          CSM_U32 ImmSz = (Sz == 8u) ? 4u : Sz;
          return (Pos + ImmSz <= MaxLen) ? CSM_TRUE : CSM_FALSE;
        }
        if (Sub == 3u) return CSM_TRUE; // NEG r kills OSZAPC!
        if (Sub == 2u) { Off += Pos; continue; } // NOT r doesn't touch flags!
      }
      return CSM_FALSE;
    }
    if (Op == 0xC0u || Op == 0xC1u || Op == 0xD0u || Op == 0xD1u) {
      if (DecodeModRm(C, MaxLen, &Pos, E->Is64, Rex, &Mod) && Mod.Mod == 3u) {
        CSM_U32  Sub     = (CSM_U32)(Mod.Reg & 7u);
        CSM_BOOL NeedImm = (Op == 0xC0u || Op == 0xC1u);
        CSM_U32  Sz      = (Op == 0xC0u || Op == 0xD0u) ? 1u : ResolveOpSize(E->Is64, Rex, Has66);
        if (Sub != 2u && Sub != 3u && (!NeedImm || Pos + 1u <= MaxLen)) {
          CSM_U32 Mask = (Sz == 8u) ? 63u : 31u;
          CSM_U32 Cnt  = NeedImm ? ((CSM_U32)C[Pos++] & Mask) : 1u;
          if ((Sz == 1u || Sz == 2u) && Sub >= 4u && Cnt >= Sz * 8u) return CSM_FALSE;
          if (Sub == 0u || Sub == 1u) { Off += Pos; continue; } // ROL/ROR imm doesn't read flags!
          if (Cnt == 1u) return CSM_TRUE; // Only Cnt==1 SHL/SHR/SAR writes OF + SZPC!
          Off += Pos;
          continue;
        }
      }
      return CSM_FALSE;
    }
    // Non-bailing, non-flag-touching register instructions we can safely step over:
    if (Op == 0x90u && !(Rex & 1u)) { Off += Pos; continue; }
    if (Op >= 0x90u && Op <= 0x97u) { Off += Pos; continue; }
    if ((Op == 0x98u || Op == 0x99u) && !Has66) { Off += Pos; continue; }
    if (Op == 0x8Du && DecodeModRm(C, MaxLen, &Pos, E->Is64, Rex, &Mod) && Mod.Mod != 3u) { Off += Pos; continue; }
    if ((Op >= 0x88u && Op <= 0x8Bu) && DecodeModRm(C, MaxLen, &Pos, E->Is64, Rex, &Mod) && Mod.Mod == 3u) { Off += Pos; continue; }
    if (Op >= 0xB0u && Op <= 0xB7u && Pos + 1u <= MaxLen) { Off += Pos + 1u; continue; }
    if (Op >= 0xB8u && Op <= 0xBFu) {
      CSM_U32 Sz = ResolveOpSize(E->Is64, Rex, Has66);
      if (Pos + Sz <= MaxLen) { Off += Pos + Sz; continue; }
    }
    if ((Op == 0xC6u || Op == 0xC7u) && DecodeModRm(C, MaxLen, &Pos, E->Is64, Rex, &Mod) &&
        Mod.Mod == 3u && (Mod.Reg & 7u) == 0u) {
      CSM_U32 Sz = (Op == 0xC6u) ? 1u : ResolveOpSize(E->Is64, Rex, Has66);
      CSM_U32 ImmSz = (Sz == 8u) ? 4u : Sz;
      if (Pos + ImmSz <= MaxLen) { Off += Pos + ImmSz; continue; }
    }
    if ((Op == 0x69u || Op == 0x6Bu) && !(Has66 && !(E->Is64 && (Rex & 8u))) &&
        DecodeModRm(C, MaxLen, &Pos, E->Is64, Rex, &Mod) && Mod.Mod == 3u) {
      CSM_U32 ImmSz = (Op == 0x6Bu) ? 1u : 4u;
      if (Pos + ImmSz <= MaxLen) { Off += Pos + ImmSz; continue; }
    }
    if (Op == 0x63u && E->Is64 && DecodeModRm(C, MaxLen, &Pos, E->Is64, Rex, &Mod) && Mod.Mod == 3u) { Off += Pos; continue; }
    if (Op == 0x0Fu && Pos < MaxLen) {
      CSM_U8 Op2 = C[Pos++];
      if (((Op2 == 0xB6u || Op2 == 0xB7u || Op2 == 0xBEu || Op2 == 0xBFu) ||
           (Op2 == 0xAFu && !(Has66 && !(E->Is64 && (Rex & 8u))))) &&
          DecodeModRm(C, MaxLen, &Pos, E->Is64, Rex, &Mod) && Mod.Mod == 3u) { Off += Pos; continue; }
      if (Op2 >= 0xC8u && Op2 <= 0xCFu && !(Has66 && !(E->Is64 && (Rex & 8u)))) { Off += Pos; continue; }
    }
    return CSM_FALSE;
  }
  return CSM_FALSE;
}

// Analyze [BodyCode .. BodyCode + Rel) for a non-bailing, register-only forward Jcc diamond body.
// Returns BodyInsnCount (1..4) if exact length == Rel, else 0.
static CSM_U32 JitAnalyzeDiamondBody(const CSM_U8 *BodyCode, CSM_U32 Rel, CSM_BOOL Is64,
                                     CSM_U32 *BodyWritesOut) {
  CSM_U32 Off = 0u, Count = 0u, WrAll = 0u;
  while (Off < Rel && Count < 4u) {
    CSM_U32 MaxLen = (Rel - Off) < 15u ? (Rel - Off) : 15u;
    const CSM_U8 *C = BodyCode + Off;
    CSM_U32 Pos = 0u;
    CSM_BOOL Has66 = CSM_FALSE, Has67 = CSM_FALSE, HasLock = CSM_FALSE;
    CSM_U8 Rep = 0u, Seg = 0u, Rex = 0u;
    while (Pos < MaxLen) {
      CSM_U8 B = C[Pos];
      if (B == 0x66u) { Has66 = CSM_TRUE; Rex = 0; Pos++; continue; }
      if (B == 0x67u) { Has67 = CSM_TRUE; Rex = 0; Pos++; continue; }
      if (B == 0xF0u) { HasLock = CSM_TRUE; Rex = 0; Pos++; continue; }
      if (B == 0xF2u || B == 0xF3u) { Rep = B; Rex = 0; Pos++; continue; }
      if (B == 0x26u || B == 0x2Eu || B == 0x36u || B == 0x3Eu || B == 0x64u || B == 0x65u) {
        Seg = B; Rex = 0; Pos++; continue;
      }
      if (Is64 && B >= 0x40u && B <= 0x4Fu) { Rex = B; Pos++; continue; }
      break;
    }
    if (Pos >= MaxLen || HasLock || Rep != 0u || (!Is64 && (Has67 || Seg == 0x64u || Seg == 0x65u))) {
      return 0u;
    }
    CSM_U8 Op = C[Pos++];
    CSM_U32 Wr = 0u;
    CSM_BOOL Ok = CSM_FALSE;
    X86_MODRM Mod;

    if (Op == 0x90u && !(Rex & 1u)) {
      Ok = CSM_TRUE;
    } else if (Op >= 0x90u && Op <= 0x97u) {
      Ok = CSM_TRUE;
    } else if ((Op == 0x98u || Op == 0x99u) && !Has66) {
      Ok = CSM_TRUE;
    } else if (Op == 0xFCu || Op == 0xFDu) {
      Ok = CSM_TRUE;
    } else if (!Is64 && Op >= 0x40u && Op <= 0x4Fu) {
      Wr = X86_FLAGS_OSZAP; Ok = CSM_TRUE;
    } else if (Op == 0x8Du) {
      if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod) && Mod.Mod != 3u) Ok = CSM_TRUE;
    } else if (Op >= 0x87u && Op <= 0x8Bu) {
      if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod) && Mod.Mod == 3u) Ok = CSM_TRUE;
    } else if (Op >= 0xB0u && Op <= 0xB7u) {
      if (Pos + 1u <= MaxLen) { Pos += 1u; Ok = CSM_TRUE; }
    } else if (Op >= 0xB8u && Op <= 0xBFu) {
      CSM_U32 Sz = ResolveOpSize(Is64, Rex, Has66);
      if (Pos + Sz <= MaxLen) { Pos += Sz; Ok = CSM_TRUE; }
    } else if (Op == 0xC6u || Op == 0xC7u) {
      if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod) && Mod.Mod == 3u && (Mod.Reg & 7u) == 0u) {
        CSM_U32 Sz = (Op == 0xC6u) ? 1u : ResolveOpSize(Is64, Rex, Has66);
        CSM_U32 ImmSz = (Sz == 8u) ? 4u : Sz;
        if (Pos + ImmSz <= MaxLen) { Pos += ImmSz; Ok = CSM_TRUE; }
      }
    } else if (Op == 0x63u && Is64) {
      if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod) && Mod.Mod == 3u) Ok = CSM_TRUE;
    } else if (Op < 0x40u && (Op & 7u) <= 5u) {
      CSM_U32 Alu = (CSM_U32)(Op >> 3);
      CSM_U32 Sub = (CSM_U32)(Op & 7u);
      if (Alu != 2u && Alu != 3u && Alu != 7u) {
        CSM_U32 Sz = ((Sub & 1u) == 0u) ? 1u : ResolveOpSize(Is64, Rex, Has66);
        if (Sub == 4u || Sub == 5u) {
          CSM_U32 ImmSz = (Sz == 8u) ? 4u : Sz;
          if (Pos + ImmSz <= MaxLen) { Pos += ImmSz; Wr = X86_FLAGS_OSZAPC; Ok = CSM_TRUE; }
        } else if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod) && Mod.Mod == 3u) {
          Wr = X86_FLAGS_OSZAPC; Ok = CSM_TRUE;
        }
      }
    } else if (Op == 0x80u || Op == 0x81u || Op == 0x83u) {
      if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod) && Mod.Mod == 3u) {
        CSM_U32 Alu = (CSM_U32)(Mod.Reg & 7u);
        if (Alu != 2u && Alu != 3u && Alu != 7u) {
          CSM_U32 Sz = (Op == 0x80u) ? 1u : ResolveOpSize(Is64, Rex, Has66);
          CSM_U32 ImmSz = (Op == 0x80u || Op == 0x83u) ? 1u : ((Sz == 8u) ? 4u : Sz);
          if (Pos + ImmSz <= MaxLen) { Pos += ImmSz; Wr = X86_FLAGS_OSZAPC; Ok = CSM_TRUE; }
        }
      }
    } else if (Op == 0xFEu || Op == 0xFFu) {
      if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod) && Mod.Mod == 3u) {
        CSM_U32 Sub = (CSM_U32)(Mod.Reg & 7u);
        if (Sub == 0u || Sub == 1u) { Wr = X86_FLAGS_OSZAP; Ok = CSM_TRUE; }
      }
    } else if (Op == 0xF6u || Op == 0xF7u) {
      if (DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod) && Mod.Mod == 3u) {
        CSM_U32 Sub = (CSM_U32)(Mod.Reg & 7u);
        if (Sub == 2u) { Ok = CSM_TRUE; }
        else if (Sub == 3u) { Wr = X86_FLAGS_OSZAPC; Ok = CSM_TRUE; }
      }
    } else if (Op == 0x0Fu && Pos < MaxLen) {
      CSM_U8 Op2 = C[Pos++];
      if ((Op2 == 0xB6u || Op2 == 0xB7u || Op2 == 0xBEu || Op2 == 0xBFu) &&
          DecodeModRm(C, MaxLen, &Pos, Is64, Rex, &Mod) && Mod.Mod == 3u) {
        Ok = CSM_TRUE;
      } else if (Op2 >= 0xC8u && Op2 <= 0xCFu && !(Has66 && !(Is64 && (Rex & 8u)))) {
        Ok = CSM_TRUE;
      }
    }
    if (!Ok) {
      return 0u;
    }
    WrAll |= Wr;
    Off += Pos;
    Count++;
  }
  if (Off != Rel || Count == 0u) {
    return 0u;
  }
  *BodyWritesOut = WrAll;
  return Count;
}

// Peek whether the instruction at SkipCode unconditionally overwrites OSZAPC or OSZAP without bailing.
static CSM_U32 JitPeekFirstFlagKill(const CSM_U8 *SkipCode, CSM_U32 SkipRem, CSM_BOOL Is64) {
  CSM_U32 MaxLen = SkipRem < 15u ? SkipRem : 15u;
  if (MaxLen == 0u) return 0u;
  CSM_U32 Pos = 0u;
  CSM_BOOL Has66 = CSM_FALSE, Has67 = CSM_FALSE, HasLock = CSM_FALSE;
  CSM_U8 Rep = 0u, Seg = 0u, Rex = 0u;
  while (Pos < MaxLen) {
    CSM_U8 B = SkipCode[Pos];
    if (B == 0x66u) { Has66 = CSM_TRUE; Rex = 0; Pos++; continue; }
    if (B == 0x67u) { Has67 = CSM_TRUE; Rex = 0; Pos++; continue; }
    if (B == 0xF0u) { HasLock = CSM_TRUE; Rex = 0; Pos++; continue; }
    if (B == 0xF2u || B == 0xF3u) { Rep = B; Rex = 0; Pos++; continue; }
    if (B == 0x26u || B == 0x2Eu || B == 0x36u || B == 0x3Eu || B == 0x64u || B == 0x65u) {
      Seg = B; Rex = 0; Pos++; continue;
    }
    if (Is64 && B >= 0x40u && B <= 0x4Fu) { Rex = B; Pos++; continue; }
    break;
  }
  if (Pos >= MaxLen || HasLock || Rep != 0u || (!Is64 && (Has67 || Seg == 0x64u || Seg == 0x65u))) {
    return 0u;
  }
  CSM_U8 Op = SkipCode[Pos++];
  X86_MODRM Mod;
  if (!Is64 && Op >= 0x40u && Op <= 0x4Fu) {
    return X86_FLAGS_OSZAP;
  }
  if (Op == 0xFEu || Op == 0xFFu) {
    if (DecodeModRm(SkipCode, MaxLen, &Pos, Is64, Rex, &Mod) && Mod.Mod == 3u) {
      CSM_U32 Sub = (CSM_U32)(Mod.Reg & 7u);
      if (Sub == 0u || Sub == 1u) return X86_FLAGS_OSZAP;
    }
    return 0u;
  }
  if (Op < 0x40u && (Op & 7u) <= 5u) {
    CSM_U32 Alu = (CSM_U32)(Op >> 3);
    CSM_U32 Sub = (CSM_U32)(Op & 7u);
    if (Alu == 2u || Alu == 3u) return 0u;
    CSM_U32 Sz = ((Sub & 1u) == 0u) ? 1u : ResolveOpSize(Is64, Rex, Has66);
    if (Sub == 4u || Sub == 5u) {
      CSM_U32 ImmSz = (Sz == 8u) ? 4u : Sz;
      return (Pos + ImmSz <= MaxLen) ? X86_FLAGS_OSZAPC : 0u;
    }
    return (DecodeModRm(SkipCode, MaxLen, &Pos, Is64, Rex, &Mod) && Mod.Mod == 3u) ? X86_FLAGS_OSZAPC : 0u;
  }
  if (Op == 0x80u || Op == 0x81u || Op == 0x83u) {
    if (!DecodeModRm(SkipCode, MaxLen, &Pos, Is64, Rex, &Mod) || Mod.Mod != 3u) return 0u;
    CSM_U32 Alu = (CSM_U32)(Mod.Reg & 7u);
    if (Alu == 2u || Alu == 3u) return 0u;
    CSM_U32 Sz = (Op == 0x80u) ? 1u : ResolveOpSize(Is64, Rex, Has66);
    CSM_U32 ImmSz = (Op == 0x80u || Op == 0x83u) ? 1u : ((Sz == 8u) ? 4u : Sz);
    return (Pos + ImmSz <= MaxLen) ? X86_FLAGS_OSZAPC : 0u;
  }
  if (Op == 0x84u || Op == 0x85u) {
    return (DecodeModRm(SkipCode, MaxLen, &Pos, Is64, Rex, &Mod) && Mod.Mod == 3u) ? X86_FLAGS_OSZAPC : 0u;
  }
  if (Op == 0xA8u || Op == 0xA9u) {
    CSM_U32 Sz = (Op == 0xA8u) ? 1u : ResolveOpSize(Is64, Rex, Has66);
    CSM_U32 ImmSz = (Sz == 8u) ? 4u : Sz;
    return (Pos + ImmSz <= MaxLen) ? X86_FLAGS_OSZAPC : 0u;
  }
  return 0u;
}

// ---------------------------------------------------------------------------
// Hot-Patch Same-Page & Cross-Page Direct Branches Between Compiled Blocks
// ---------------------------------------------------------------------------
static void JitUnpatchCrossChains(CSM_MACHINE *M, CSM_JIT_CROSS_CHAIN *Arr, CSM_U32 *CountPtr) {
  CSM_U32 Count = *CountPtr;
  if (Count == 0u) {
    return;
  }
  if (M->Host.JitWriteProtect) {
    M->Host.JitWriteProtect(CSM_TRUE);
  }
  for (CSM_U32 i = 0; i < Count; i++) {
    CSM_U32 *Ptr = Arr[i].PatchPtr;
    if (Ptr != NULL) {
      *Ptr = Arr[i].OrigWord;
      JitFlushICache(M, Ptr, 4u);
    }
  }
  if (M->Host.JitWriteProtect) {
    M->Host.JitWriteProtect(CSM_FALSE);
  }
  *CountPtr = 0u;
}

static void JitPatchCrossChainSite(CSM_MACHINE *M, CSM_JIT_CTX *Ctx, CSM_U32 *PatchPtr,
                                   void *TargetCode, CSM_BOOL IsGlobalOrFlat) {
  if (!PatchPtr || !TargetCode) {
    return;
  }
  CSM_U64 PtrAddr  = (CSM_U64)(CSM_SIZE)PatchPtr;
  CSM_U64 CodeLo   = (CSM_U64)(CSM_SIZE)(Ctx->CodeBase + Ctx->StubsEnd);
  CSM_U64 CodeHi   = (CSM_U64)(CSM_SIZE)(Ctx->CodeBase + Ctx->CodeUsed);
  if (PtrAddr < CodeLo || PtrAddr + 4ULL > CodeHi || (PtrAddr & 3ULL) != 0ULL) {
    return;
  }
  CSM_U32 OrigWord = *PatchPtr;
  if ((OrigWord & 0x7C000000u) != 0x14000000u) {
    return; // Must be B (0x14xxxxxx) or BL (0x94xxxxxx)
  }
  CSM_S64 DeltaWords = ((CSM_S64)(CSM_SIZE)TargetCode - (CSM_S64)(CSM_SIZE)PatchPtr) >> 2;
  if (DeltaWords < -33554432LL || DeltaWords > 33554431LL) {
    return;
  }
  CSM_JIT_CROSS_CHAIN *Arr = IsGlobalOrFlat ? Ctx->GlobalCrossChains : Ctx->LocalCrossChains;
  CSM_U32 *CountPtr        = IsGlobalOrFlat ? &Ctx->GlobalCrossCount : &Ctx->LocalCrossCount;
  if (*CountPtr >= JIT_MAX_CROSS_CHAINS) {
    return;
  }
  Arr[*CountPtr].PatchPtr = PatchPtr;
  Arr[*CountPtr].OrigWord = OrigWord;
  (*CountPtr)++;

  CSM_U32 Word = (OrigWord & 0xFC000000u) | ((CSM_U32)DeltaWords & 0x03FFFFFFu);
  if (M->Host.JitWriteProtect) {
    M->Host.JitWriteProtect(CSM_TRUE);
  }
  *PatchPtr = Word;
  JitFlushICache(M, PatchPtr, 4u);
  if (M->Host.JitWriteProtect) {
    M->Host.JitWriteProtect(CSM_FALSE);
  }
}

static void JitPatchDirectChain(CSM_MACHINE *M, CSM_JIT_BLOCK *PrevBlk, const CSM_JIT_BLOCK *NewBlk) {
  if (!PrevBlk || !NewBlk || PrevBlk->ChainCount == 0u ||
      PrevBlk->PhysPage != NewBlk->PhysPage ||
      PrevBlk->KeyFlags != NewBlk->KeyFlags) {
    return;
  }
  for (CSM_U32 i = 0; i < (CSM_U32)PrevBlk->ChainCount; i++) {
    if (PrevBlk->ChainPatchPtr[i] != NULL && PrevBlk->ChainTargetRip[i] == NewBlk->LinearRip) {
      CSM_U32 *PatchPtr = PrevBlk->ChainPatchPtr[i];
      CSM_S64 DeltaBytes = (CSM_S64)(CSM_SIZE)NewBlk->NativeCode - (CSM_S64)(CSM_SIZE)PatchPtr;
      CSM_S64 DeltaWords = DeltaBytes >> 2;
      if (DeltaWords >= -33554432LL && DeltaWords <= 33554431LL) {
        CSM_U32 Word = (*PatchPtr & 0xFC000000u) | ((CSM_U32)DeltaWords & 0x03FFFFFFu);
        if (M->Host.JitWriteProtect) {
          M->Host.JitWriteProtect(CSM_TRUE);
        }
        *PatchPtr = Word;
        JitFlushICache(M, PatchPtr, 4u);
        if (M->Host.JitWriteProtect) {
          M->Host.JitWriteProtect(CSM_FALSE);
        }
        PrevBlk->ChainPatchPtr[i]  = NULL;
        PrevBlk->ChainTargetRip[i] = 0ULL;
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Basic Block Translator (Zero Prologue, Direct Chaining, Dead-Flag Elision)
// ---------------------------------------------------------------------------
static CSM_JIT_BLOCK *JitTranslateBlock(CSM_MACHINE *M, CSM_JIT_CTX *Ctx,
                                        CSM_U64 LinearRip, CSM_U64 PhysRip, CSM_U64 PhysPage,
                                        const CSM_U8 *CodePtr, CSM_U32 PageRem, CSM_BOOL CodeIsRam,
                                        CSM_U32 KeyFlags, CSM_BOOL Is64, CSM_BOOL Cpl3,
                                        CSM_BOOL TsoActive, CSM_BOOL SseReady, CSM_U32 Slot) {
  // Ensure space in CodeCache (and ExTable when HW MMU active) BEFORE resolving direct branches!
  if (Ctx->CodeUsed + JIT_MIN_FREE_BYTES > Ctx->CodeCap ||
      (Ctx->HwMmuActive && Ctx->ExCount + JIT_MAX_HW_EX > Ctx->ExCap)) {
    CsmJitInvalidateAll(M);
    if (Ctx->CodeUsed + JIT_MIN_FREE_BYTES > Ctx->CodeCap ||
        (Ctx->HwMmuActive && Ctx->ExCount + JIT_MAX_HW_EX > Ctx->ExCap)) {
      return NULL;
    }
  }

  // Mark physical code page in SMC bitmap & snapshot PageGen BEFORE reading any guest code bytes!
  // This prevents an SMP race where another vCPU modifies PhysPage mid-translation and stamps the
  // stale/torn block with the post-modification PageGen.
  JitMarkCodePage(M, PhysPage);
  CSM_U32 PageGenSlot  = (CSM_U32)((PhysPage >> 12) & JIT_PAGE_GEN_MASK);
  CSM_U32 StartPageGen = __atomic_load_n(&Ctx->PageGen[PageGenSlot], __ATOMIC_ACQUIRE);

  void *DstCode = Ctx->CodeBase + Ctx->CodeUsed;

  JIT_EMIT *Em = &Ctx->Emit;
  Em->Buf             = Ctx->StageBuf;
  Em->Cap             = JIT_STAGE_WORDS;
  Em->Pos             = 0u;
  Em->Overflow        = CSM_FALSE;
  Em->TsoActive       = TsoActive;
  Em->Is64            = Is64;
  Em->Cpl3            = Cpl3;
  Em->SseReady        = SseReady;
  Em->HwMmuActive     = Ctx->HwMmuActive;
  Em->JustZeroedEdx   = CSM_FALSE;
  Em->LiveFlags       = X86_FLAGS_OSZAPC;
  Em->NeedNzcv        = CSM_TRUE;
  Em->CcState         = CC_ST_UNKNOWN;
  CsmZeroMem(&Em->VirtCc, sizeof(Em->VirtCc));
  Em->NzcvKind        = NZCV_NONE;
  CsmZeroMem(&Em->MemCache, sizeof(Em->MemCache));
  Em->BlockLinearRip  = LinearRip;
  Em->BlockPhysPage   = PhysPage;
  Em->BlockKeyFlags   = KeyFlags;
  Em->BlockCodePtr    = CodePtr;
  Em->BlockPageRem    = PageRem;
  Em->BlockCodeIsRam  = CodeIsRam;
  Em->BlockDstCode    = DstCode;
  Em->Ctx             = Ctx;
  Em->FixupCount      = 0u;
  Em->ExtFixupCount   = 0u;
  Em->BailCount       = 0u;
  Em->DirectExitCount = 0u;
  Em->SideExitCount   = 0u;
  Em->HwExCount       = 0u;
  Em->CurBailIdx      = 0xFFFFFFFFu;

  // Pre-scan fault-exact intra-block flag liveness & NZCV fusion hints (uses Em->Block* for target kill checks!)
  CSM_U32  LiveAfter[JIT_MAX_INSNS_PER_BLOCK];
  CSM_BOOL NeedNzcvArr[JIT_MAX_INSNS_PER_BLOCK];
  CSM_U32  ScanCount = JitPrescanFlagLiveness(Em, CodePtr, PageRem, LinearRip, Is64, SseReady,
                                              LiveAfter, NeedNzcvArr);

  CSM_U64  CurRip            = LinearRip;
  CSM_U32  CodeOff           = 0u;
  CSM_U32  InsnCount         = 0u;
  CSM_U32  ScanBaseInsn      = 0u;
  CSM_U32  DiamondExtraInsns = 0u;
  CSM_BOOL Terminated        = CSM_FALSE;

  while (InsnCount < JIT_MAX_INSNS_PER_BLOCK && CodeOff < PageRem) {
    // Reserve headroom for fallthrough exit + side exits + direct cold stubs + all cold bail stubs
    CSM_U32 Reserved = 128u + (Em->BailCount + 2u) * 18u + (Em->SideExitCount + 2u) * 40u;
    if (Em->Pos + 200u + Reserved >= Em->Cap ||
        Em->FixupCount + 16u >= JIT_MAX_FIXUPS ||
        Em->BailCount + 2u >= JIT_MAX_BAILS ||
        Em->HwExCount + 16u >= JIT_MAX_HW_EX) {
      break;
    }

    // --- Forward Jcc rel8 Diamond Superblock Inlining (eliminates extra block exit!) ---
    if (InsnCount + 8u < JIT_MAX_INSNS_PER_BLOCK &&
        CodeOff + 3u < PageRem &&
        Em->Pos + 512u + Reserved < Em->Cap) {
      const CSM_U8 *Jc = CodePtr + CodeOff;
      if (Jc[0] >= 0x70u && Jc[0] <= 0x7Fu) {
        CSM_S8 Rel = (CSM_S8)Jc[1];
        CSM_S32 A64Cc = JitTryMapNzcvToA64Cc(Em->NzcvKind, (CSM_U32)(Jc[0] & 0xFu));
        if (A64Cc >= 0 && Rel > 0 && Rel <= 32 &&
            CodeOff + 2u + (CSM_U32)Rel < PageRem) {
          CSM_U32 BodyWr = 0u;
          CSM_U32 BodyCount = JitAnalyzeDiamondBody(Jc + 2u, (CSM_U32)Rel, Is64, &BodyWr);
          if (BodyCount > 0u && InsnCount + 1u + BodyCount + DiamondExtraInsns < JIT_MAX_INSNS_PER_BLOCK) {
            const CSM_U8 *SkipCode = Jc + 2u + (CSM_U32)Rel;
            CSM_U32       SkipRem  = PageRem - (CodeOff + 2u + (CSM_U32)Rel);
            CSM_U64       SkipRip  = MaskRip(Is64, CurRip + 2u + (CSM_U32)Rel);
            CSM_U32       SkipKill = JitPeekFirstFlagKill(SkipCode, SkipRem, Is64);

            CSM_U32  TailLiveAfter[JIT_MAX_INSNS_PER_BLOCK];
            CSM_BOOL TailNeedNzcv[JIT_MAX_INSNS_PER_BLOCK];
            CSM_U32  TailScanCount = JitPrescanFlagLiveness(Em, SkipCode, SkipRem, SkipRip, Is64, SseReady,
                                                            TailLiveAfter, TailNeedNzcv);

            CSM_U32 Mode = 0u; // 1=SkipKillsAll, 2=SkipIncDecPreserveCf, 3=GeneralFlush
            CSM_BOOL AfterNeedPrevCf = CSM_FALSE;
            if (SkipKill == X86_FLAGS_OSZAPC) {
              Mode = 1u;
            } else if (SkipKill == X86_FLAGS_OSZAP && (BodyWr & X86_FLAG_CF) == 0u &&
                       TailScanCount >= 1u && (TailLiveAfter[0] & X86_FLAGS_OSZAP) != 0u) {
              if (Em->CcState == CC_ST_CLEAN) {
                Mode = 2u; AfterNeedPrevCf = CSM_FALSE;
              } else if (Em->CcState == CC_ST_VIRTUAL && Em->VirtCc.Valid) {
                if (Em->VirtCc.Kind == CC_OP_LOGIC || Em->NzcvKind == NZCV_SUB || Em->NzcvKind == NZCV_ADD) {
                  Mode = 2u; AfterNeedPrevCf = CSM_FALSE;
                } else if (Em->VirtCc.Kind == CC_OP_INC || Em->VirtCc.Kind == CC_OP_DEC) {
                  Mode = 2u; AfterNeedPrevCf = Em->VirtCc.NeedPrevCf;
                }
              } else {
                Mode = 2u; AfterNeedPrevCf = CSM_TRUE;
              }
            }
            if (Mode == 0u && !(Em->CcState == CC_ST_VIRTUAL && Em->VirtCc.NeedPrevCf)) {
              Mode = 3u;
            }

            if (Mode != 0u) {
              CSM_U32       SavedPos      = Em->Pos;
              CSM_U32       SavedFixups   = Em->FixupCount;
              CSM_U32       SavedExtFix   = Em->ExtFixupCount;
              CSM_U32       SavedBails    = Em->BailCount;
              CSM_U32       SavedDExits   = Em->DirectExitCount;
              CSM_U32       SavedHwEx     = Em->HwExCount;
              JIT_CC_STATE  SavedCcState  = Em->CcState;
              JIT_VIRT_CC   SavedVirtCc   = Em->VirtCc;
              JIT_NZCV_KIND SavedNzcvKind = Em->NzcvKind;
              JIT_MEM_CACHE SavedMemCache = Em->MemCache;

              if (Mode == 2u && !AfterNeedPrevCf && Em->CcState == CC_ST_VIRTUAL && Em->VirtCc.Valid) {
                if (Em->VirtCc.Kind == CC_OP_LOGIC) {
                  EmitBfi(Em, CSM_TRUE, A64_X23, A64_XZR, 0u, 1u);
                } else if (Em->NzcvKind == NZCV_SUB) {
                  EmitCset(Em, CSM_FALSE, A64_X2, A64_CC_CC);
                  EmitBfi(Em, CSM_TRUE, A64_X23, A64_X2, 0u, 1u);
                } else if (Em->NzcvKind == NZCV_ADD) {
                  EmitCset(Em, CSM_FALSE, A64_X2, A64_CC_CS);
                  EmitBfi(Em, CSM_TRUE, A64_X23, A64_X2, 0u, 1u);
                }
              } else if (Mode == 3u) {
                JitFlushVirtCc(Em); // Preserves NZCV!
              }

              // Branchless CINC / CSEL if-conversion for 1-instruction pinned-GPR diamond bodies!
              // Eliminates branch mispredictions on INC/DEC, ADD/SUB imm8, and reg-reg MOV/ALU!
              CSM_BOOL DidBranchless = CSM_FALSE;
              if ((Mode == 1u || Mode == 2u) && BodyCount == 1u) {
                const CSM_U8 *Bc = Jc + 2u;
                CSM_U32 BPos = 0u;
                CSM_U8  BRex = 0u;
                CSM_BOOL BHas66 = CSM_FALSE;
                while (BPos < (CSM_U32)Rel) {
                  if (Bc[BPos] == 0x66u) { BHas66 = CSM_TRUE; BRex = 0u; BPos++; continue; }
                  if (Is64 && Bc[BPos] >= 0x40u && Bc[BPos] <= 0x4Fu) { BRex = Bc[BPos++]; continue; }
                  break;
                }
                if (!BHas66 && BPos < (CSM_U32)Rel) {
                  CSM_U8 BOp = Bc[BPos++];
                  CSM_U32 BSize = (Is64 && (BRex & 0x08u)) ? 8u : 4u;
                  CSM_BOOL Is64B = (BSize == 8u);
                  if (!Is64 && BOp >= 0x40u && BOp <= 0x4Fu && BPos == (CSM_U32)Rel) {
                    CSM_BOOL BIsDec = (BOp >= 0x48u);
                    CSM_U32  Pin    = kPinnedGpr[BOp & 7u];
                    if (BIsDec) {
                      EmitSubImm12(Em, CSM_FALSE, CSM_FALSE, A64_X2, Pin, 1u, CSM_FALSE);
                      EmitCsel(Em, CSM_FALSE, Pin, Pin, A64_X2, (CSM_U32)A64Cc);
                    } else {
                      EmitCsinc(Em, CSM_FALSE, Pin, Pin, Pin, (CSM_U32)A64Cc);
                    }
                    DidBranchless = CSM_TRUE;
                  } else if (BOp == 0xFFu && BPos + 1u == (CSM_U32)Rel && (Is64B || !Is64)) {
                    CSM_U8 Bm = Bc[BPos];
                    CSM_U32 BSub = (CSM_U32)((Bm >> 3) & 7u);
                    if (((Bm >> 6) & 3u) == 3u && (BSub == 0u || BSub == 1u)) {
                      CSM_U32 Pin = kPinnedGpr[((Bm & 7u) | ((BRex & 0x01u) ? 8u : 0u)) & 15u];
                      if (BSub == 1u) {
                        EmitSubImm12(Em, Is64B, CSM_FALSE, A64_X2, Pin, 1u, CSM_FALSE);
                        EmitCsel(Em, Is64B, Pin, Pin, A64_X2, (CSM_U32)A64Cc);
                      } else {
                        EmitCsinc(Em, Is64B, Pin, Pin, Pin, (CSM_U32)A64Cc);
                      }
                      DidBranchless = CSM_TRUE;
                    }
                  } else if (BOp == 0x83u && BPos + 2u == (CSM_U32)Rel && (Is64B || !Is64)) {
                    CSM_U8 Bm = Bc[BPos];
                    CSM_U32 BSub = (CSM_U32)((Bm >> 3) & 7u);
                    if (((Bm >> 6) & 3u) == 3u && (BSub == 0u || BSub == 5u)) {
                      CSM_S32 SImm = (CSM_S32)(CSM_S8)Bc[BPos + 1u];
                      CSM_U32 Pin  = kPinnedGpr[((Bm & 7u) | ((BRex & 0x01u) ? 8u : 0u)) & 15u];
                      CSM_BOOL DoSub = (BSub == 5u);
                      CSM_U32 Mag;
                      if (SImm < 0) { DoSub = !DoSub; Mag = (CSM_U32)(-SImm); }
                      else          { Mag = (CSM_U32)SImm; }
                      if (DoSub) EmitSubImm12(Em, Is64B, CSM_FALSE, A64_X2, Pin, Mag, CSM_FALSE);
                      else       EmitAddImm12(Em, Is64B, CSM_FALSE, A64_X2, Pin, Mag, CSM_FALSE);
                      EmitCsel(Em, Is64B, Pin, Pin, A64_X2, (CSM_U32)A64Cc);
                      DidBranchless = CSM_TRUE;
                    }
                  } else if (BPos + 1u == (CSM_U32)Rel && (Is64B || !Is64) &&
                             (BOp == 0x89u || BOp == 0x8Bu ||
                              BOp == 0x01u || BOp == 0x03u || BOp == 0x29u || BOp == 0x2Bu ||
                              BOp == 0x09u || BOp == 0x0Bu || BOp == 0x21u || BOp == 0x23u ||
                              BOp == 0x31u || BOp == 0x33u)) {
                    CSM_U8 Bm = Bc[BPos];
                    if (((Bm >> 6) & 3u) == 3u) {
                      CSM_U32 RegR  = (CSM_U32)(((Bm >> 3) & 7u) | ((BRex & 0x04u) ? 8u : 0u));
                      CSM_U32 RegRm = (CSM_U32)((Bm & 7u) | ((BRex & 0x01u) ? 8u : 0u));
                      CSM_BOOL ToReg = ((BOp & 2u) != 0u);
                      CSM_U32 DstPin = kPinnedGpr[(ToReg ? RegR : RegRm) & 15u];
                      CSM_U32 SrcPin = kPinnedGpr[(ToReg ? RegRm : RegR) & 15u];
                      if (BOp == 0x89u || BOp == 0x8Bu) {
                        EmitCsel(Em, Is64B, DstPin, DstPin, SrcPin, (CSM_U32)A64Cc);
                      } else {
                        CSM_U32 Alu = (CSM_U32)(BOp >> 3);
                        if (Alu == 0u)      EmitAddReg(Em, Is64B, CSM_FALSE, A64_X2, DstPin, SrcPin, A64_SH_LSL, 0);
                        else if (Alu == 5u) EmitSubReg(Em, Is64B, CSM_FALSE, A64_X2, DstPin, SrcPin, A64_SH_LSL, 0);
                        else if (Alu == 1u) EmitOrrReg(Em, Is64B, A64_X2, DstPin, SrcPin);
                        else if (Alu == 4u) EmitAndReg(Em, Is64B, CSM_FALSE, A64_X2, DstPin, SrcPin);
                        else                EmitEorReg(Em, Is64B, A64_X2, DstPin, SrcPin, A64_SH_LSL, 0);
                        EmitCsel(Em, Is64B, DstPin, DstPin, A64_X2, (CSM_U32)A64Cc);
                      }
                      DidBranchless = CSM_TRUE;
                    }
                  }
                  if (DidBranchless) {
                    EmitCset(Em, CSM_FALSE, A64_X2, (CSM_U32)(A64Cc ^ 1u));
                    EmitSubReg(Em, CSM_TRUE, CSM_FALSE, A64_X15, A64_X15, A64_X2, A64_SH_LSL, 0);
                  }
                }
              }

              if (DidBranchless) {
                if (Mode == 2u && !AfterNeedPrevCf) {
                  Em->CcState = CC_ST_CLEAN;
                } else {
                  Em->CcState = CC_ST_UNKNOWN;
                }
                Em->VirtCc.Valid   = CSM_FALSE;
                Em->NzcvKind       = NZCV_NONE;
                Em->MemCache.Valid = CSM_FALSE;
                Em->JustZeroedEdx  = CSM_FALSE;

                InsnCount++;
                DiamondExtraInsns += BodyCount;
                CodeOff += 2u + (CSM_U32)Rel;
                CurRip   = MaskRip(Is64, CurRip + 2u + (CSM_U32)Rel);
                ScanBaseInsn = InsnCount;
                ScanCount    = TailScanCount;
                for (CSM_U32 ti = 0u; ti < TailScanCount; ti++) {
                  LiveAfter[ti]   = TailLiveAfter[ti];
                  NeedNzcvArr[ti] = TailNeedNzcv[ti];
                }
                continue;
              }

              // Taken branch skips over the short body to L_Skip!
              CSM_U32 BrSkip = Em->Pos;
              EmitBCondRel(Em, (CSM_U32)A64Cc, 0);

              if (Mode == 1u || Mode == 2u) {
                Em->VirtCc.Valid = CSM_FALSE;
                if (Em->CcState == CC_ST_VIRTUAL) Em->CcState = CC_ST_UNKNOWN;
              }

              CSM_U32  BodyOff = 0u;
              CSM_U64  BodyRip = MaskRip(Is64, CurRip + 2u);
              CSM_BOOL BodyOk  = CSM_TRUE;
              for (CSM_U32 bi = 0u; bi < BodyCount; bi++) {
                Em->LiveFlags = (Mode == 3u && BodyWr != 0u) ? X86_FLAGS_OSZAPC : 0u;
                Em->NeedNzcv  = CSM_FALSE;
                CSM_U32 BLen  = 0u;
                JIT_INSN_STATUS BSt = JitTranslateOne(Em, Jc + 2u + BodyOff, (CSM_U32)Rel - BodyOff,
                                                      BodyRip, InsnCount + 1u + bi, &BLen);
                if (BSt != JIT_INSN_CONT || Em->Overflow || BLen == 0u || Em->BailCount != SavedBails) {
                  BodyOk = CSM_FALSE;
                  break;
                }
                BodyOff += BLen;
                BodyRip  = MaskRip(Is64, BodyRip + BLen);
              }
              if (BodyOk && BodyOff == (CSM_U32)Rel) {
                if (Mode == 3u && BodyWr != 0u) {
                  JitFlushVirtCc(Em);
                }
                EmitSubImm12(Em, CSM_TRUE, CSM_FALSE, A64_X15, A64_X15, BodyCount, CSM_FALSE);
                PatchBranchTo(Em, BrSkip, FIX_BCOND, Em->Pos);

                if (Mode == 2u && !AfterNeedPrevCf) {
                  Em->CcState = CC_ST_CLEAN;
                } else {
                  Em->CcState = CC_ST_UNKNOWN;
                }
                Em->VirtCc.Valid   = CSM_FALSE;
                Em->NzcvKind       = NZCV_NONE;
                Em->MemCache.Valid = CSM_FALSE;
                Em->JustZeroedEdx  = CSM_FALSE;

                InsnCount++;
                DiamondExtraInsns += BodyCount;
                CodeOff += 2u + (CSM_U32)Rel;
                CurRip   = MaskRip(Is64, CurRip + 2u + (CSM_U32)Rel);
                ScanBaseInsn = InsnCount;
                ScanCount    = TailScanCount;
                for (CSM_U32 ti = 0u; ti < TailScanCount; ti++) {
                  LiveAfter[ti]   = TailLiveAfter[ti];
                  NeedNzcvArr[ti] = TailNeedNzcv[ti];
                }
                continue;
              }
              // Roll back cleanly and fall through to side-exit trace / standard Jcc terminator
              Em->Pos             = SavedPos;
              Em->FixupCount      = SavedFixups;
              Em->ExtFixupCount   = SavedExtFix;
              Em->BailCount       = SavedBails;
              Em->DirectExitCount = SavedDExits;
              Em->HwExCount       = SavedHwEx;
              Em->CcState         = SavedCcState;
              Em->VirtCc          = SavedVirtCc;
              Em->NzcvKind        = SavedNzcvKind;
              Em->MemCache        = SavedMemCache;
              Em->Overflow        = CSM_FALSE;
            }
          }
        }
      }
    }

    // --- Forward Jcc Linear Superblock / Side-Exit Trace Extension (1-insn guard B.cc!) ---
    if (Em->SideExitCount < JIT_MAX_SIDE_EXITS &&
        Em->DirectExitCount + Em->SideExitCount + 2u <= JIT_MAX_DIRECT_EXITS &&
        InsnCount + 14u < JIT_MAX_INSNS_PER_BLOCK &&
        Em->Pos + 640u + Reserved < Em->Cap) {
      const CSM_U8 *Jc = CodePtr + CodeOff;
      CSM_U32 JccLen = 0u;
      CSM_U32 JccCc  = 0u;
      CSM_S64 JccRel = 0;
      if (CodeOff + 2u < PageRem && Jc[0] >= 0x70u && Jc[0] <= 0x7Fu) {
        JccRel = (CSM_S64)(CSM_S8)Jc[1];
        if (JccRel > 0) { JccLen = 2u; JccCc = (CSM_U32)(Jc[0] & 0xFu); }
      } else if (CodeOff + 6u < PageRem && Jc[0] == 0x0Fu && Jc[1] >= 0x80u && Jc[1] <= 0x8Fu) {
        JccRel = (CSM_S64)(CSM_S32)CsmReadLe32(Jc + 2u);
        if (JccRel > 0) { JccLen = 6u; JccCc = (CSM_U32)(Jc[1] & 0xFu); }
      }
      if (JccLen != 0u) {
        CSM_S32 A64Cc = JitTryMapNzcvToA64Cc(Em->NzcvKind, JccCc);
        if (A64Cc >= 0) {
          CSM_U64 FallRip   = MaskRip(Is64, CurRip + JccLen);
          CSM_U64 TargetRip = MaskRip(Is64, FallRip + (CSM_U64)JccRel);
          JIT_SIDE_EXIT *Se = &Em->SideExits[Em->SideExitCount++];
          Se->BrWordIdx = Em->Pos;
          Se->TargetRip = TargetRip;
          Se->InsnsDone = InsnCount + 1u;
          Se->CcState   = Em->CcState;
          Se->VirtCc    = Em->VirtCc;
          EmitBCondRel(Em, (CSM_U32)A64Cc, 0);

          InsnCount++;
          CodeOff += JccLen;
          CurRip   = FallRip;
          Em->JustZeroedEdx = CSM_FALSE;
          ScanBaseInsn = InsnCount;
          ScanCount    = JitPrescanFlagLiveness(Em, CodePtr + CodeOff, PageRem - CodeOff, CurRip,
                                                Is64, SseReady, LiveAfter, NeedNzcvArr);
          continue;
        }
      }
    }

    // Use prescanned liveness only while well within buffer headroom so we can't stop early
    CSM_U32  ScanIdx    = InsnCount - ScanBaseInsn;
    CSM_BOOL UsePrescan = (ScanIdx < ScanCount && (Em->Pos + 512u + Reserved < Em->Cap));
    Em->LiveFlags = UsePrescan ? LiveAfter[ScanIdx]   : X86_FLAGS_OSZAPC;
    Em->NeedNzcv  = UsePrescan ? NeedNzcvArr[ScanIdx] : CSM_TRUE;

    // Snapshot emitter state so an unsupported or overflowing instruction rolls back cleanly
    CSM_U32       SavedPos      = Em->Pos;
    CSM_U32       SavedFixups   = Em->FixupCount;
    CSM_U32       SavedExtFix   = Em->ExtFixupCount;
    CSM_U32       SavedBails    = Em->BailCount;
    CSM_U32       SavedDExits   = Em->DirectExitCount;
    CSM_U32       SavedHwEx     = Em->HwExCount;
    JIT_CC_STATE  SavedCcState  = Em->CcState;
    JIT_VIRT_CC   SavedVirtCc   = Em->VirtCc;
    JIT_NZCV_KIND SavedNzcvKind = Em->NzcvKind;
    JIT_MEM_CACHE SavedMemCache = Em->MemCache;
    CSM_U32       InsnLen       = 0u;

    JIT_INSN_STATUS St = JitTranslateOne(Em, CodePtr + CodeOff, PageRem - CodeOff,
                                         CurRip, InsnCount, &InsnLen);
    if (St == JIT_INSN_UNSUP || Em->Overflow || InsnLen == 0u) {
      Em->Pos             = SavedPos;
      Em->FixupCount      = SavedFixups;
      Em->ExtFixupCount   = SavedExtFix;
      Em->BailCount       = SavedBails;
      Em->DirectExitCount = SavedDExits;
      Em->HwExCount       = SavedHwEx;
      Em->CcState         = SavedCcState;
      Em->VirtCc          = SavedVirtCc;
      Em->NzcvKind        = SavedNzcvKind;
      Em->MemCache        = SavedMemCache;
      Em->Overflow        = CSM_FALSE;
      break;
    }

    InsnCount++;
    CodeOff += InsnLen;
    CurRip   = MaskRip(Is64, CurRip + InsnLen);

    if (St == JIT_INSN_TERM) {
      Terminated = CSM_TRUE;
      break;
    }
  }

  if (InsnCount == 0u) {
    return NULL;
  }

  // Normal fallthrough exit (if last instruction wasn't a control-transfer terminator)
  if (!Terminated) {
    EmitDirectExit(Em, CurRip, InsnCount);
  }

  // --- Out-of-Line Side-Exit Superblock Stubs (taken forward Jcc exits -> DirectExit!) ---
  for (CSM_U32 si = 0u; si < Em->SideExitCount; si++) {
    JIT_SIDE_EXIT *Se = &Em->SideExits[si];
    PatchBranchTo(Em, Se->BrWordIdx, FIX_BCOND, Em->Pos);
    Em->CcState  = Se->CcState;
    Em->VirtCc   = Se->VirtCc;
    Em->NzcvKind = NZCV_NONE;
    EmitDirectExit(Em, Se->TargetRip, Se->InsnsDone);
  }

  // --- Cold Direct-Exit Stubs (Budget Exit + Unchained Dispatch with runtime cross-page patch) ---
  for (CSM_U32 i = 0; i < Em->DirectExitCount; i++) {
    JIT_DIRECT_EXIT *De = &Em->DirectExits[i];

    // 1. ColdExit_Target (budget expired -> exit trampoline cleanly to C)
    if (De->HasBudgetBr) {
      CSM_U32 ColdExitWord = Em->Pos;
      PatchBranchTo(Em, De->BudgetBrWordIdx, FIX_BCOND, ColdExitWord);
      if (De->ExitVirtCc.Valid) {
        JitEmitMaterializeVirtCcToCtx(Em, &De->ExitVirtCc);
      }
      EmitMovImm64(Em, A64_X1, De->TargetRip);
      EmitMovz(Em, CSM_FALSE, A64_X0, 0, 0);
      RecordExtBranch(Em, Ctx->TrampolineExit);
    }

    // 2. ColdDispatch_Target (if unchained OR pre-chained cross-page that may later unpatch!)
    if (De->DirectTarget == NULL || De->PreChainCrossGlobal || De->PreChainCrossLocal) {
      CSM_U32 ColdDispWord = Em->Pos;
      if (De->DirectTarget == NULL) {
        PatchBranchTo(Em, De->PatchWordIdx, FIX_B, ColdDispWord);
      } else {
        CSM_S32 FallbackDelta = (CSM_S32)ColdDispWord - (CSM_S32)De->PatchWordIdx;
        De->OrigColdDispWord = (De->IsCall ? 0x94000000u : 0x14000000u) |
                               ((CSM_U32)FallbackDelta & 0x03FFFFFFu);
      }
      if (De->ExitVirtCc.Valid) {
        JitEmitMaterializeVirtCcToCtx(Em, &De->ExitVirtCc);
      }
      EmitMovImm64(Em, A64_X1, De->TargetRip);
      EmitAdrRel(Em, A64_X2, (CSM_S32)De->PatchWordIdx - (CSM_S32)Em->Pos);
      if (De->SamePage) {
        // Bit 0 marks same-page edges so C patches them permanently even when CR4.PGE == 0 or deep in a burst!
        EmitLogicImmRaw(Em, CSM_TRUE, 1u, 1u, 0u, 0u, A64_X2, A64_X2); // ORR X2, X2, #1
      }
      EmitStpOff64(Em, A64_X2, A64_X1, A64_X20, (CSM_S32)CSM_OFFSETOF(CSM_JIT_CTX, LastPatchPtr));
      RecordExtBranch(Em, Ctx->IndirectDispatchStub);
    }
  }

  // --- Cold Bail-Out Stubs (TLB miss / MMIO / SMC / non-canonical -> step 1 insn in C) ---
  CSM_U32 *BailWord = Ctx->BailWord;
  for (CSM_U32 i = 0; i < Em->BailCount; i++) {
    BailWord[i] = Em->Pos;
    if (Em->Bails[i].VirtCc.Valid) {
      JitEmitMaterializeVirtCcToCtx(Em, &Em->Bails[i].VirtCc);
    }
    if (Em->Bails[i].InsnsDone > 0u) {
      EmitSubImm12(Em, CSM_TRUE, CSM_FALSE, A64_X15, A64_X15, Em->Bails[i].InsnsDone, CSM_FALSE);
    }
    EmitMovImm64(Em, A64_X1, Em->Bails[i].Rip);
    EmitMovz(Em, CSM_FALSE, A64_X0, 1, 0); // ExitKind = 1 (mid-block bail)
    RecordExtBranch(Em, Ctx->TrampolineExit);
  }

  // Patch all internal bail fixups
  for (CSM_U32 i = 0; i < Em->FixupCount; i++) {
    PatchBranchTo(Em, Em->Fixups[i].WordIdx, Em->Fixups[i].Kind, BailWord[Em->Fixups[i].BailIdx]);
  }

  // Patch all external B / BL targets relative to final DstCode!
  for (CSM_U32 i = 0; i < Em->ExtFixupCount; i++) {
    CSM_U32 WIdx = Em->ExtFixups[i].WordIdx;
    CSM_U8 *SrcAddr = (CSM_U8 *)DstCode + (CSM_SIZE)WIdx * 4u;
    CSM_S64 DeltaWords = ((CSM_S64)(CSM_SIZE)Em->ExtFixups[i].TargetAddr - (CSM_S64)(CSM_SIZE)SrcAddr) >> 2;
    if (DeltaWords < -33554432LL || DeltaWords > 33554431LL) {
      Em->Overflow = CSM_TRUE;
      break;
    }
    CSM_U32 BaseOp = Em->ExtFixups[i].IsCall ? 0x94000000u : 0x14000000u;
    Em->Buf[WIdx] = BaseOp | ((CSM_U32)DeltaWords & 0x03FFFFFFu);
  }

  if (Em->Overflow) {
    return NULL;
  }

  CSM_SIZE CodeBytes    = (CSM_SIZE)Em->Pos * 4u;
  CSM_SIZE AlignedBytes = CSM_ALIGN_UP(CodeBytes, JIT_CODE_ALIGN);
  if (Ctx->CodeUsed + AlignedBytes > Ctx->CodeCap) {
    return NULL;
  }
  Ctx->CodeUsed += AlignedBytes;

  // Commit sorted HW MMU fault->bail exception table entries for this block!
  if (Ctx->HwMmuActive && Em->HwExCount > 0u && Ctx->ExTable != NULL) {
    CSM_U32 BlockBaseWord = (CSM_U32)(((CSM_U8 *)DstCode - Ctx->CodeBase) >> 2);
    for (CSM_U32 i = 0; i < Em->HwExCount && Ctx->ExCount < Ctx->ExCap; i++) {
      CSM_U32 FOff = BlockBaseWord + Em->HwEx[i].FaultWordIdx;
      CSM_U32 BOff = BlockBaseWord + BailWord[Em->HwEx[i].BailIdx];
      Ctx->ExTable[Ctx->ExCount++] = ((CSM_U64)FOff << 32) | (CSM_U64)BOff;
    }
  }

  // Atomic W^X write -> ICache coherency -> Execute window
  if (M->Host.JitWriteProtect) {
    M->Host.JitWriteProtect(CSM_TRUE);
  }
  CsmCopyMem(DstCode, Em->Buf, CodeBytes);
  JitFlushICache(M, DstCode, CodeBytes);
  if (M->Host.JitWriteProtect) {
    M->Host.JitWriteProtect(CSM_FALSE);
  }

  // If another vCPU modified this physical page while we were translating it, discard the stale block!
  if (__atomic_load_n(&Ctx->PageGen[PageGenSlot], __ATOMIC_ACQUIRE) != StartPageGen) {
    return NULL;
  }

  // Choose free/stale way in 2-way set-associative block cache (else alternate way)
  CSM_U32 Way = 0u;
  CSM_BOOL FoundEmpty = CSM_FALSE;
  for (CSM_U32 w = 0u; w < JIT_BLOCK_WAYS; w++) {
    CSM_JIT_BLOCK *Cand = &Ctx->Blocks[Slot][w];
    if (Cand->Valid == 0u ||
        Cand->GlobalGen != Ctx->GlobalGen ||
        Cand->PageGen != __atomic_load_n(&Ctx->PageGen[(Cand->PhysPage >> 12) & JIT_PAGE_GEN_MASK], __ATOMIC_ACQUIRE)) {
      Way = w;
      FoundEmpty = CSM_TRUE;
      break;
    }
  }
  if (!FoundEmpty) {
    Way = (CSM_U32)(Ctx->BlockRepl[Slot] & (JIT_BLOCK_WAYS - 1u));
    Ctx->BlockRepl[Slot] ^= 1u;
  }

  CSM_JIT_BLOCK *Blk = &Ctx->Blocks[Slot][Way];
  Blk->PhysRip    = PhysRip;
  Blk->LinearRip  = LinearRip;
  Blk->PhysPage   = PhysPage;
  Blk->EndRip     = CurRip;
  Blk->NativeCode = DstCode;
  Blk->KeyFlags   = KeyFlags;
  Blk->GlobalGen  = Ctx->GlobalGen;
  Blk->PageGen    = StartPageGen;
  Blk->InsnCount  = (CSM_U16)(InsnCount + DiamondExtraInsns);
  Blk->Valid      = 1u;
  Blk->ChainCount = 0u;
  for (CSM_U32 i = 0; i < Em->DirectExitCount; i++) {
    JIT_DIRECT_EXIT *De = &Em->DirectExits[i];
    if (De->SamePage && De->DirectTarget == NULL) {
      Blk->ChainPatchPtr[Blk->ChainCount]  = (CSM_U32 *)DstCode + De->PatchWordIdx;
      Blk->ChainTargetRip[Blk->ChainCount] = De->TargetRip;
      Blk->ChainCount++;
    } else if (De->PreChainCrossGlobal && Ctx->GlobalCrossCount < JIT_MAX_CROSS_CHAINS) {
      Ctx->GlobalCrossChains[Ctx->GlobalCrossCount].PatchPtr = (CSM_U32 *)DstCode + De->PatchWordIdx;
      Ctx->GlobalCrossChains[Ctx->GlobalCrossCount].OrigWord = De->OrigColdDispWord;
      Ctx->GlobalCrossCount++;
    } else if (De->PreChainCrossLocal && Ctx->LocalCrossCount < JIT_MAX_CROSS_CHAINS) {
      Ctx->LocalCrossChains[Ctx->LocalCrossCount].PatchPtr = (CSM_U32 *)DstCode + De->PatchWordIdx;
      Ctx->LocalCrossChains[Ctx->LocalCrossCount].OrigWord = De->OrigColdDispWord;
      Ctx->LocalCrossCount++;
    }
  }
  return Blk;
}

// Check if CPU is in a flat 32-bit Protected Mode safe for JIT execution
static CSM_BOOL JitIsFlat32Mode(const CSM_CPU_STATE *Cpu) {
  if ((Cpu->ModeFlags & (CSM_MODE_PE | CSM_MODE_CS32 | CSM_MODE_SS32)) !=
      (CSM_MODE_PE | CSM_MODE_CS32 | CSM_MODE_SS32)) {
    return CSM_FALSE;
  }
  if ((Cpu->ModeFlags & CSM_MODE_LMA) != 0u) {
    return CSM_FALSE; // Compatibility mode: let interpreter handle edge cases
  }
  // If paging is disabled and A20 is off, fall back to interpreter for A20 wrap
  if ((Cpu->ModeFlags & CSM_MODE_PG) == 0u && !Cpu->A20Enabled) {
    return CSM_FALSE;
  }
  // Verify CS, DS, ES, SS are flat 0..4GiB expand-up present segments
  static const X86_SEG_ID CheckSegs[4] = { X86_SEG_CS, X86_SEG_DS, X86_SEG_ES, X86_SEG_SS };
  for (CSM_U32 i = 0; i < 4u; i++) {
    const CSM_SEG *S = &Cpu->Seg[CheckSegs[i]];
    if (S->Base != 0ULL || S->Limit != 0xFFFFFFFFu) {
      return CSM_FALSE;
    }
    if ((S->Attr & (X86_SEG_ATTR_P | X86_SEG_ATTR_S)) != (X86_SEG_ATTR_P | X86_SEG_ATTR_S)) {
      return CSM_FALSE;
    }
    // Reject expand-down data segments (bit 3 = 0 (data) and bit 2 = 1 (expand-down))
    CSM_U16 Type = S->Attr & X86_SEG_ATTR_TYPE_MASK;
    if ((Type & 0x0Cu) == 0x04u) {
      return CSM_FALSE;
    }
  }
  return CSM_TRUE;
}

static inline CSM_BOOL IsCanonical64(CSM_U64 Addr) {
  return ((CSM_U64)((CSM_S64)(Addr << 16) >> 16) == Addr);
}

#endif  // CSM_JIT_AARCH64

// ===========================================================================
// Public Module C API
// ===========================================================================

CSM_BOOL CsmJitInitForVcpu(CSM_MACHINE *M, CSM_U32 VcpuId, CSM_SIZE CodeCacheBytes) {
  if (!M || VcpuId >= CSM_MAX_VCPUS) {
    return CSM_FALSE;
  }
  CSM_JIT_CTX **JitSlot = CsmVcpuJitSlot(M, VcpuId);
  *JitSlot = NULL;
  if (VcpuId == 0u) {
    M->JitEnabled = CSM_FALSE;
  }

#if !CSM_JIT_AARCH64
  (void)CodeCacheBytes;
  return CSM_FALSE;
#else
  if (!M->Host.AllocJit) {
    return CSM_FALSE;
  }
  if (CodeCacheBytes == 0u) {
    CodeCacheBytes = JIT_DEFAULT_CACHE_BYTES;
  }
  if (CodeCacheBytes < JIT_MIN_CACHE_BYTES) {
    CodeCacheBytes = JIT_MIN_CACHE_BYTES;
  }

  CSM_U8 *CodeBase = (CSM_U8 *)M->Host.AllocJit(M->Host.Ctx, CodeCacheBytes);
  if (!CodeBase) {
    return CSM_FALSE;
  }

#ifdef AURORA_CSM_HOST
  CSM_JIT_CTX *Ctx = (CSM_JIT_CTX *)calloc(1u, sizeof(CSM_JIT_CTX));
  if (!Ctx) {
    if (M->Host.FreeJit) {
      M->Host.FreeJit(M->Host.Ctx, CodeBase, CodeCacheBytes);
    }
    return CSM_FALSE;
  }
#else
  if (gStaticJitInUse[VcpuId]) {
    if (M->Host.FreeJit) {
      M->Host.FreeJit(M->Host.Ctx, CodeBase, CodeCacheBytes);
    }
    return CSM_FALSE;
  }
  CSM_JIT_CTX *Ctx = &gStaticJitCtx[VcpuId];
  CsmZeroMem(Ctx, sizeof(*Ctx));
  gStaticJitInUse[VcpuId] = CSM_TRUE;
#endif

  Ctx->CodeBase  = CodeBase;
  Ctx->CodeCap   = CodeCacheBytes;
  Ctx->CodeUsed  = 0u;
  Ctx->GlobalGen = 1u;

  // --- Self-Test: emit `MOVZ W0, #0x42; RET`, flush ICache, execute & verify ---
  CSM_U32 TestCode[2];
  TestCode[0] = 0x52800840u; // MOVZ W0, #0x42
  TestCode[1] = 0xD65F03C0u; // RET

  if (M->Host.JitWriteProtect) {
    M->Host.JitWriteProtect(CSM_TRUE);
  }
  CsmCopyMem(CodeBase, TestCode, sizeof(TestCode));
  JitFlushICache(M, CodeBase, sizeof(TestCode));
  if (M->Host.JitWriteProtect) {
    M->Host.JitWriteProtect(CSM_FALSE);
  }

  typedef CSM_U32 (*JIT_SELFTEST_FN)(void);
  JIT_SELFTEST_FN TestFn = (JIT_SELFTEST_FN)(CSM_SIZE)CodeBase;
  CSM_U32 Res = TestFn();
  if (Res != 0x42u) {
    if (VcpuId == 0u && M->Host.Log) {
      M->Host.Log(M->Host.Ctx, "[AuroraCsmJitA64] Self-test failed; falling back to interpreter\n");
    }
    if (M->Host.FreeJit) {
      M->Host.FreeJit(M->Host.Ctx, CodeBase, CodeCacheBytes);
    }
#ifdef AURORA_CSM_HOST
    free(Ctx);
#else
    CsmZeroMem(Ctx, sizeof(*Ctx));
    gStaticJitInUse[VcpuId] = CSM_FALSE;
#endif
    return CSM_FALSE;
  }

  // Self-test passed; arm EL1 4 KiB Hardware MMU (if available) BEFORE building runtime stubs!
  Ctx->ExTable     = NULL;
  Ctx->ExCap       = 0u;
  Ctx->ExCount     = 0u;
  Ctx->HwMmuActive = CsmHwMmuInitForVcpu(M, VcpuId, &Ctx->ExTable, &Ctx->ExCap);

  // Build persistent TrampolineEntry / TrampolineExit / IndirectDispatchStub!
  Ctx->CodeUsed = 0u;
  Ctx->FastSalt = 1u;
  if (!JitBuildRuntimeStubs(M, Ctx)) {
    if (Ctx->HwMmuActive) {
      CsmHwMmuDestroyForVcpu(M, VcpuId);
      Ctx->HwMmuActive = CSM_FALSE;
    }
    if (M->Host.FreeJit) {
      M->Host.FreeJit(M->Host.Ctx, CodeBase, CodeCacheBytes);
    }
#ifdef AURORA_CSM_HOST
    free(Ctx);
#else
    CsmZeroMem(Ctx, sizeof(*Ctx));
    gStaticJitInUse[VcpuId] = CSM_FALSE;
#endif
    return CSM_FALSE;
  }

  // Probe ARMv8 generic timer (CNTVCT_EL0 / CNTFRQ_EL0) parity with Host.GetTicksNs for zero-bail RDTSC/RDTSCP!
  // 100% platform-agnostic: only arms if 2.4GHz is an exact integer multiple of CNTFRQ_EL0 AND epochs match!
  Ctx->TscCntvctScale = 0u;
  if (M->Host.GetTicksNs) {
    CSM_U64 Frq = 0ULL, Vct = 0ULL;
    __asm__ volatile ("mrs %0, cntfrq_el0" : "=r"(Frq));
    __asm__ volatile ("mrs %0, cntvct_el0" : "=r"(Vct));
    if (Frq > 0ULL && (2400000000ULL % Frq) == 0ULL && (2400000000ULL / Frq) <= 65535ULL) {
      CSM_U64 Scale = 2400000000ULL / Frq;
      CSM_U64 Ns    = M->Host.GetTicksNs(M->Host.Ctx);
      CSM_U64 Ref   = (Ns / 5ULL) * 12ULL + ((Ns % 5ULL) * 12ULL) / 5ULL;
      CSM_U64 Est   = Vct * Scale;
      CSM_U64 Diff  = (Est >= Ref) ? (Est - Ref) : (Ref - Est);
      if (Diff < 120000000ULL) { // Within 50ms -> exact same monotonic epoch!
        Ctx->TscCntvctScale = (CSM_U32)Scale;
      }
    }
  }

  // Probe ARMv8.4+/Apple Silicon Rosetta-class hardware features dynamically
  // (architecture-agnostic: EL1 sysregs on bare-metal UEFI; safe default on host EL0).
#if !defined(AURORA_CSM_HOST)
  {
    CSM_U64 Isar0 = 0, Mmfr1 = 0, Fpcr = 0;
    __asm__ volatile ("mrs %0, id_aa64isar0_el1" : "=r"(Isar0));
    __asm__ volatile ("mrs %0, id_aa64mmfr1_el1" : "=r"(Mmfr1));
    Ctx->FeatFlagM = (CSM_U32)((Isar0 >> 52) & 0xFu);
    Ctx->FeatLse   = (CSM_U32)((Isar0 >> 20) & 0xFu);
    Ctx->FeatAfp   = (CSM_U32)((Mmfr1 >> 44) & 0xFu);
    if (Ctx->FeatAfp >= 1u) {
      __asm__ volatile ("mrs %0, fpcr" : "=r"(Fpcr));
      Ctx->SavedFpcr    = Fpcr;
      Ctx->FpcrModified = CSM_TRUE;
      // Enable FPCR.AH (bit 1: Alternate x86 NaN/FMA) and FPCR.NEP (bit 2: preserve upper NEON lanes)
      Fpcr |= (1ULL << 1) | (1ULL << 2);
      __asm__ volatile ("msr fpcr, %0\n\tisb" : : "r"(Fpcr));
    }
    if (VcpuId == 0u) {
      CsmLogMsg(M, "[CSM-JIT] AArch64 Rosetta-Accel: TSO=%u FlagM=%u AFP=%u LSE=%u FPCR=0x%lx\n",
                M->Cpu.TsoActive ? 1u : 0u, Ctx->FeatFlagM, Ctx->FeatAfp, Ctx->FeatLse,
                Ctx->FpcrModified ? Fpcr : 0ULL);
    }
  }
#endif

  *JitSlot = Ctx;
  if (VcpuId == 0u) {
    M->JitEnabled = CSM_TRUE;
  }
  return CSM_TRUE;
#endif
}

CSM_BOOL CsmJitInit(CSM_MACHINE *M, CSM_SIZE CodeCacheBytes) {
  return CsmJitInitForVcpu(M, 0u, CodeCacheBytes);
}

void CsmJitDestroyForVcpu(CSM_MACHINE *M, CSM_U32 VcpuId) {
  if (!M || VcpuId >= CSM_MAX_VCPUS) {
    return;
  }
  if (VcpuId == 0u) {
    JitClearAllCodePages(M);
  }
  CSM_JIT_CTX **JitSlot = CsmVcpuJitSlot(M, VcpuId);
  CSM_JIT_CTX *Ctx = *JitSlot;
  *JitSlot = NULL;
  if (VcpuId == 0u) {
    M->JitEnabled = CSM_FALSE;
  }
  if (!Ctx) {
    return;
  }
#if CSM_JIT_AARCH64 && !defined(AURORA_CSM_HOST)
  if (Ctx->HwMmuActive) {
    CsmHwMmuDestroyForVcpu(M, VcpuId);
    Ctx->HwMmuActive = CSM_FALSE;
  }
  if (Ctx->FpcrModified) {
    __asm__ volatile ("msr fpcr, %0\n\tisb" : : "r"(Ctx->SavedFpcr));
    Ctx->FpcrModified = CSM_FALSE;
  }
#endif
  if (Ctx->CodeBase && M->Host.FreeJit) {
    M->Host.FreeJit(M->Host.Ctx, Ctx->CodeBase, Ctx->CodeCap);
  }
#ifdef AURORA_CSM_HOST
  free(Ctx);
#elif CSM_JIT_AARCH64
  CsmZeroMem(Ctx, sizeof(*Ctx));
  gStaticJitInUse[VcpuId] = CSM_FALSE;
#endif
}

void CsmJitDestroy(CSM_MACHINE *M) {
  CsmJitDestroyForVcpu(M, 0u);
}

void CsmJitInvalidateAll(CSM_MACHINE *M) {
  if (!M) {
    return;
  }
  if (M->NumVcpus <= 1u) {
    JitClearAllCodePages(M);
  }
  CSM_JIT_CTX *Ctx = *CsmCurJitSlot(M);
  if (!Ctx) {
    return;
  }
  // Keep runtime stubs at [0..StubsEnd) intact!
  Ctx->CodeUsed         = Ctx->StubsEnd;
  Ctx->ExCount          = 0u;
  Ctx->GlobalCrossCount = 0u;
  Ctx->LocalCrossCount  = 0u;
  Ctx->LastPatchPtr     = 0ULL;
  // Always zero FastMap & clear ActiveKeyGen/GlobalKeyGen when resetting CodeUsed so
  // no stale pre-flush NativeCode pointer can ever be pre-chained or dispatched!
  CsmZeroMem(Ctx->FastMap, sizeof(Ctx->FastMap));
  Ctx->ActiveKeyGen     = 0ULL;
  Ctx->GlobalKeyGen     = 0ULL;
  Ctx->GlobalGen++;
  Ctx->FastSalt++;
  if (Ctx->GlobalGen == 0u || Ctx->FastSalt == 0u) {
    CsmZeroMem(Ctx->Blocks, sizeof(Ctx->Blocks));
    CsmZeroMem(Ctx->BlockRepl, sizeof(Ctx->BlockRepl));
    CsmZeroMem(Ctx->PageGen, sizeof(Ctx->PageGen));
    Ctx->GlobalGen = 1u;
    Ctx->FastSalt  = 1u;
  }
}

void CsmJitInvalidatePage(CSM_MACHINE *M, CSM_U64 PhysPage) {
  if (!M) {
    return;
  }
  CSM_U64 BitIdx = 0;
  if (JitPhysToCodeBit(M, PhysPage, &BitIdx)) {
    __atomic_fetch_and(&M->CodePageBmp[BitIdx >> 3], (CSM_U8)~(1u << (BitIdx & 7u)), __ATOMIC_RELEASE);
  }
  // Increment per-vCPU PageGen FIRST, then SmcGlobalGen LAST with RELEASE semantics so
  // any peer vCPU observing the new SmcGlobalGen (ACQUIRE) is guaranteed to see the new PageGen!
  CSM_U32 GenSlot = (CSM_U32)((PhysPage >> 12) & JIT_PAGE_GEN_MASK);
  CSM_U32 N = (M->NumVcpus >= 1u && M->NumVcpus <= CSM_MAX_VCPUS) ? M->NumVcpus : 1u;
  for (CSM_U32 Id = 0; Id < N; Id++) {
    CSM_JIT_CTX *Ctx = *CsmVcpuJitSlot(M, Id);
    if (!Ctx) {
      continue;
    }
    __atomic_fetch_add(&Ctx->PageGen[GenSlot], 1u, __ATOMIC_RELEASE);
  }
  __atomic_fetch_add(&M->SmcGlobalGen, 1u, __ATOMIC_RELEASE);
}

#if CSM_JIT_AARCH64
static inline CSM_BOOL JitHasPendingIrqFast(CSM_MACHINE *M) {
  CSM_LAPIC_STATE *L = CsmCurLapic(M);
  for (CSM_U32 i = 0; i < 8u; i++) {
    if (__atomic_load_n(&L->Irr[i], __ATOMIC_RELAXED) != 0u) {
      return CSM_TRUE;
    }
  }
  if (CsmGetVcpuId() == 0u &&
      ((M->Pic.Master.Irr & (CSM_U8)~M->Pic.Master.Imr) != 0u ||
       (M->Pic.Slave.Irr  & (CSM_U8)~M->Pic.Slave.Imr)  != 0u)) {
    return CSM_TRUE;
  }
  return CSM_FALSE;
}

static inline CSM_BOOL JitShouldBreakForIrq(CSM_MACHINE *M, CSM_CPU_STATE *Cpu,
                                            CSM_BOOL WasIf, CSM_BOOL WasInhibit) {
  if (Cpu->InhibitIrq || (Cpu->Rflags & X86_FLAG_IF) == 0ULL) {
    return CSM_FALSE;
  }
  CSM_BOOL PendingChk = (__atomic_load_n(&Cpu->IrqCheckPending, __ATOMIC_ACQUIRE) != 0u);
  if (!WasInhibit && WasIf && !PendingChk) {
    return CSM_FALSE;
  }
  if (PendingChk) {
    __atomic_store_n(&Cpu->IrqCheckPending, 0u, __ATOMIC_RELEASE);
  }
  return JitHasPendingIrqFast(M);
}
#endif

CSM_U32 CsmJitRunBurst(CSM_MACHINE *M, CSM_U32 MaxInsns) {
  if (!M || MaxInsns == 0u) {
    return 0u;
  }

  CSM_U32        Executed = 0u;
  CSM_CPU_STATE  *Cpu     = CsmCurCpu(M);

#if !CSM_JIT_AARCH64
  while (Executed < MaxInsns && M->Running && !Cpu->Halted) {
    if (!CsmCpuStepOne(M)) {
      break;
    }
    Executed++;
  }
  return Executed;
#else
  CSM_JIT_CTX *Ctx = *CsmCurJitSlot(M);
  if (!M->JitEnabled || !Ctx) {
    while (Executed < MaxInsns && M->Running && !Cpu->Halted) {
      if (!CsmCpuStepOne(M)) {
        break;
      }
      Executed++;
    }
    return Executed;
  }

  CSM_JIT_BLOCK   *PrevBlk = NULL;
  CSM_JIT_TRAMP_FN Tramp   = (CSM_JIT_TRAMP_FN)(CSM_SIZE)Ctx->TrampolineEntry;

  while (Executed < MaxInsns && M->Running && !Cpu->Halted) {
    if (M->NumVcpus > 1u) {
      CSM_U32 MarkGen = __atomic_load_n(&M->CodePageMarkGen, __ATOMIC_ACQUIRE);
      if (MarkGen != Ctx->LastCodePageMarkGen) {
        Ctx->LastCodePageMarkGen = MarkGen;
        for (CSM_U32 w = 0u; w < (CSM_TLB_ENTRIES / 64u); w++) {
          CSM_U64 Mask = Cpu->TlbWriteDirty[w];
          if (Mask == 0ULL) {
            continue;
          }
          Cpu->TlbWriteDirty[w] = 0ULL;
          while (Mask != 0ULL) {
            CSM_U32 Bit = (CSM_U32)__builtin_ctzll(Mask);
            Mask &= Mask - 1ULL;
            CSM_U32 t = (w << 6) | Bit;
            Cpu->TlbWrite[t].Tag = CSM_TLB_INVALID;
            Cpu->TlbWrite[t].Flags &= ~CSM_TLB_FLAG_WRITABLE;
          }
        }
      }
    }
    // Defer to interpreter whenever single-stepping, IRQ shadow, or pending exception is active
    if (Cpu->ExcPending || Cpu->InhibitIrq || (Cpu->Rflags & X86_FLAG_TF)) {
      CSM_BOOL WasInhibit = (Cpu->InhibitIrq != 0u);
      CSM_BOOL WasIf      = (Cpu->Rflags & X86_FLAG_IF) != 0ULL;
      PrevBlk = NULL;
      if (!CsmCpuStepOne(M)) {
        break;
      }
      Executed++;
      if (JitShouldBreakForIrq(M, Cpu, WasIf, WasInhibit)) {
        break;
      }
      continue;
    }

    // Determine if current CPU mode is JIT-eligible (64-bit Long Mode or flat 32-bit Protected Mode)
    CSM_BOOL Is64 = ((Cpu->ModeFlags & (CSM_MODE_PE | CSM_MODE_LMA | CSM_MODE_CS64)) ==
                     (CSM_MODE_PE | CSM_MODE_LMA | CSM_MODE_CS64));
    CSM_BOOL Eligible = Is64 || JitIsFlat32Mode(Cpu);
    if (!Eligible) {
      CSM_BOOL WasIf = (Cpu->Rflags & X86_FLAG_IF) != 0ULL;
      PrevBlk = NULL;
      if (!CsmCpuStepOne(M)) {
        break;
      }
      Executed++;
      if (JitShouldBreakForIrq(M, Cpu, WasIf, CSM_FALSE)) {
        break;
      }
      continue;
    }

    CSM_U64 LinearRip = Is64 ? Cpu->Rip : (Cpu->Rip & 0xFFFFFFFFULL);
    if (Is64 && !IsCanonical64(LinearRip)) {
      PrevBlk = NULL;
      if (!CsmCpuStepOne(M)) {
        break;
      }
      Executed++;
      continue;
    }

    CSM_BOOL Cpl3      = (Cpu->Cpl == 3u);
    CSM_BOOL TsoActive = (Cpu->TsoActive != 0u);
    CSM_BOOL SseReady  = (((Cpu->Cr0 & (X86_CR0_EM | X86_CR0_TS)) == 0ULL) &&
                          ((Cpu->Cr4 & X86_CR4_OSFXSR) != 0ULL));
    CSM_U32  PageOff   = (CSM_U32)(LinearRip & 0xFFFULL);
    CSM_U32  PageRem   = 4096u - PageOff;
    CSM_U64  PhysRip   = 0ULL;
    CSM_U64  PhysPage  = 0ULL;
    const CSM_U8 *CodePtr = NULL;
    CSM_U8   CodeScratch[256];

    // Fast path: check Software Exec TLB (zero page-table walk!)
    CSM_U64 ExpectedTag = (LinearRip & ~0xFFFULL) | (Cpl3 ? 1ULL : 0ULL);
    const CSM_TLB_ENTRY *TlbE = &Cpu->TlbExec[(LinearRip >> 12) & CSM_TLB_MASK];
    CSM_BOOL IsGlobalPage = CSM_FALSE;
    if (CSM_LIKELY(TlbE->Tag == ExpectedTag && (TlbE->Flags & CSM_TLB_FLAG_RAM) != 0u)) {
      PhysPage     = TlbE->PhysPage;
      PhysRip      = PhysPage | (CSM_U64)PageOff;
      CodePtr      = (const CSM_U8 *)(CSM_SIZE)(TlbE->HostAddend + LinearRip);
      IsGlobalPage = ((TlbE->Flags & CSM_TLB_FLAG_GLOBAL) != 0u);
    } else {
      if ((Cpu->ModeFlags & CSM_MODE_PG) == 0u) {
        PhysRip  = LinearRip;
        PhysPage = PhysRip & ~0xFFFULL;
      } else {
        if (!CsmLinearTranslate(M, LinearRip, CSM_FALSE, CSM_TRUE, Cpl3, &PhysRip)) {
          PrevBlk = NULL;
          if (Cpu->ExcPending) {
            CsmDeliverPendingException(M);
            continue;
          }
          break;
        }
        PhysPage = PhysRip & ~0xFFFULL;
        if (TlbE->Tag == ExpectedTag && (TlbE->Flags & CSM_TLB_FLAG_RAM) != 0u) {
          CodePtr      = (const CSM_U8 *)(CSM_SIZE)(TlbE->HostAddend + LinearRip);
          IsGlobalPage = ((TlbE->Flags & CSM_TLB_FLAG_GLOBAL) != 0u);
        }
      }
    }

    CSM_U32 KeyFlags = (Cpu->ModeFlags & 0x3Fu) |
                       (Cpl3 ? 0x40u : 0u) |
                       (TsoActive ? 0x80u : 0u) |
                       (SseReady ? 0x100u : 0u);

    // Keep cross-page direct chains coherent across CR3 / INVLPG / cross-vCPU SMC!
    CSM_U32 SmcGen = __atomic_load_n(&M->SmcGlobalGen, __ATOMIC_ACQUIRE);
    if (SmcGen != Ctx->LastChainSmcGen || Cpu->TlbGlobalGen != Ctx->LastChainGlobalGen) {
      JitUnpatchCrossChains(M, Ctx->LocalCrossChains,  &Ctx->LocalCrossCount);
      JitUnpatchCrossChains(M, Ctx->GlobalCrossChains, &Ctx->GlobalCrossCount);
      Ctx->LastChainSmcGen    = SmcGen;
      Ctx->LastChainGlobalGen = Cpu->TlbGlobalGen;
      Ctx->LastChainLocalGen  = Cpu->TlbGen;
      Ctx->LastPatchPtr       = 0ULL;
    } else if (Cpu->TlbGen != Ctx->LastChainLocalGen) {
      // MOV CR3: unpatch ONLY local chains; PTE_G=1 global kernel chains stay 100% hot!
      JitUnpatchCrossChains(M, Ctx->LocalCrossChains, &Ctx->LocalCrossCount);
      Ctx->LastChainLocalGen = Cpu->TlbGen;
      Ctx->LastPatchPtr      = 0ULL;
    }

    // Update ActiveKeyGen / GlobalKeyGen BEFORE JitTranslateBlock so compile-time cross-page pre-chaining is exact!
    // Use non-overlapping 24-bit SmcGen + 24-bit TlbGen fields with bit 62 always set (never 0ULL, zero XOR cancellation!).
    CSM_U32 TlbGenHi       = Cpu->TlbGen >> 24;
    CSM_U32 TlbGlobalGenHi = Cpu->TlbGlobalGen >> 24;
    CSM_U32 SmcGenHi       = SmcGen >> 24;
    if (TlbGenHi != Ctx->LastTlbGenHi ||
        TlbGlobalGenHi != Ctx->LastTlbGlobalGenHi ||
        SmcGenHi != Ctx->LastSmcGenHi) {
      CsmZeroMem(Ctx->FastMap, sizeof(Ctx->FastMap));
      Ctx->LastTlbGenHi       = TlbGenHi;
      Ctx->LastTlbGlobalGenHi = TlbGlobalGenHi;
      Ctx->LastSmcGenHi       = SmcGenHi;
    }
    CSM_U64 KeyPrefix    = (1ULL << 62) |
                           ((CSM_U64)(KeyFlags & 0x3FFFu) << 48) |
                           ((CSM_U64)(SmcGen & 0xFFFFFFu) << 24);
    CSM_U64 ActiveKeyGen = KeyPrefix | (CSM_U64)(Cpu->TlbGen & 0xFFFFFFu);
    CSM_U64 GlobalKeyGen = (1ULL << 63) | KeyPrefix | (CSM_U64)(Cpu->TlbGlobalGen & 0xFFFFFFu);
    Ctx->ActiveKeyGen = ActiveKeyGen;
    Ctx->GlobalKeyGen = GlobalKeyGen;

    CSM_U32 Slot = JitBlockSlot(PhysRip, LinearRip, KeyFlags);
    CSM_JIT_BLOCK *Blk = JitLookupBlock(Ctx, PhysRip, LinearRip, KeyFlags);

    if (!Blk) {
      CSM_BOOL CodeIsRam = (CodePtr != NULL);
      if (!CodePtr) {
        CSM_U32 FetchLen = PageRem < sizeof(CodeScratch) ? PageRem : (CSM_U32)sizeof(CodeScratch);
        if (!CsmPhysRead(M, PhysRip, FetchLen, CodeScratch)) {
          PrevBlk = NULL;
          Ctx->LastPatchPtr = 0ULL;
          if (!CsmCpuStepOne(M)) {
            break;
          }
          Executed++;
          continue;
        }
        CodePtr = CodeScratch;
        PageRem = FetchLen;
      }

      CSM_U32 GenBefore = Ctx->GlobalGen;
      Blk = JitTranslateBlock(M, Ctx, LinearRip, PhysRip, PhysPage,
                              CodePtr, PageRem, CodeIsRam, KeyFlags, Is64, Cpl3, TsoActive, SseReady, Slot);
      if (Ctx->GlobalGen != GenBefore) {
        PrevBlk = NULL;
        Ctx->LastPatchPtr = 0ULL;
        Ctx->ActiveKeyGen = ActiveKeyGen;
        Ctx->GlobalKeyGen = GlobalKeyGen;
      }
      if (!Blk) {
        CSM_BOOL WasIf = (Cpu->Rflags & X86_FLAG_IF) != 0ULL;
        PrevBlk = NULL;
        Ctx->LastPatchPtr = 0ULL;
        if (!CsmCpuStepOne(M)) {
          break;
        }
        Executed++;
        if (JitShouldBreakForIrq(M, Cpu, WasIf, CSM_FALSE)) {
          break;
        }
        continue;
      }
    }

    // Hot-patch previous block's same-page or cross-page direct exit!
    if (PrevBlk != NULL && PrevBlk->Valid && PrevBlk->GlobalGen == Ctx->GlobalGen &&
        PrevBlk->PhysPage == Blk->PhysPage && PrevBlk->PageGen == Blk->PageGen &&
        PrevBlk->KeyFlags == Blk->KeyFlags) {
      JitPatchDirectChain(M, PrevBlk, Blk);
      Ctx->LastPatchPtr = 0ULL;
    } else if (Ctx->LastPatchPtr != 0ULL && Ctx->LastPatchRip == LinearRip &&
               Ctx->LastBurstKeyFlags == KeyFlags) {
      CSM_BOOL IsSamePagePatch = ((Ctx->LastPatchPtr & 1ULL) != 0ULL);
      CSM_U32 *PatchPtr        = (CSM_U32 *)(CSM_SIZE)(Ctx->LastPatchPtr & ~3ULL);
      Ctx->LastPatchPtr        = 0ULL;
      if (IsSamePagePatch) {
        // Permanent same-page direct patch (crucial for L_AfterCall & deep burst edges!)
        CSM_U64 PtrAddr = (CSM_U64)(CSM_SIZE)PatchPtr;
        CSM_U64 CodeLo  = (CSM_U64)(CSM_SIZE)(Ctx->CodeBase + Ctx->StubsEnd);
        CSM_U64 CodeHi  = (CSM_U64)(CSM_SIZE)(Ctx->CodeBase + Ctx->CodeUsed);
        if (PtrAddr >= CodeLo && PtrAddr + 4ULL <= CodeHi) {
          CSM_U32 OrigWord = *PatchPtr;
          CSM_S64 DeltaWords = ((CSM_S64)(CSM_SIZE)Blk->NativeCode - (CSM_S64)(CSM_SIZE)PatchPtr) >> 2;
          if ((OrigWord & 0x7C000000u) == 0x14000000u &&
              DeltaWords >= -33554432LL && DeltaWords <= 33554431LL) {
            CSM_U32 Word = (OrigWord & 0xFC000000u) | ((CSM_U32)DeltaWords & 0x03FFFFFFu);
            if (M->Host.JitWriteProtect) M->Host.JitWriteProtect(CSM_TRUE);
            *PatchPtr = Word;
            JitFlushICache(M, PatchPtr, 4u);
            if (M->Host.JitWriteProtect) M->Host.JitWriteProtect(CSM_FALSE);
          }
        }
      } else if (IsGlobalPage || ((KeyFlags & CSM_MODE_PG) == 0u)) {
        // Persistent Global (PTE_G=1) or flat non-paged cross-page direct chain!
        JitPatchCrossChainSite(M, Ctx, PatchPtr, Blk->NativeCode, CSM_TRUE);
      }
    } else {
      Ctx->LastPatchPtr = 0ULL;
    }

    // Populate FastMap for 6-cycle indirect/cross-page dispatch in IndirectDispatchStub
    // Global (PTE_G=1) kernel pages use GlobalKeyGen so they survive MOV CR3 context switches!
    CSM_U32 FIdx = JitFastHash(LinearRip);
    Ctx->FastMap[FIdx].LinearRip  = LinearRip;
    Ctx->FastMap[FIdx].KeyGen     = IsGlobalPage ? GlobalKeyGen : ActiveKeyGen;
    Ctx->FastMap[FIdx].NativeCode = Blk->NativeCode;
    CSM_U32 BIdx = (CSM_U32)((LinearRip >> 12) & 0xFFFFu);
    Cpu->ExecVaBloom[BIdx >> 6] |= (1ULL << (BIdx & 63u));
    Cpu->ExecVaBloomDirty = CSM_TRUE;

    // Respect exact MaxSteps budget on bounded test runs
    CSM_U32 Remaining = MaxInsns - Executed;
    if (M->MaxSteps > 0ULL && (CSM_U32)Blk->InsnCount > Remaining) {
      PrevBlk = NULL;
      if (!CsmCpuStepOne(M)) {
        break;
      }
      Executed++;
      continue;
    }

    // Execute chained AArch64 native blocks via persistent TrampolineEntry!
    CSM_U64 TrampBudget = (M->MaxSteps > 0ULL && Remaining > (CSM_U32)Blk->InsnCount)
                              ? (CSM_U64)(Remaining - (CSM_U32)Blk->InsnCount)
                              : (CSM_U64)Remaining;
    if (TrampBudget == 0ULL) TrampBudget = 1ULL;
    if (Ctx->HwMmuActive) {
      CsmHwMmuPrepareRun(M, Cpu, Cpl3);
    }
    Ctx->LastBurstKeyFlags = KeyFlags;
    CSM_U64 Ret     = Tramp(Ctx, Cpu, Blk->NativeCode, TrampBudget);
    CSM_U32 Done    = (CSM_U32)(Ret & 0xFFFFFFFFULL);
    CSM_BOOL Bailed = ((Ret >> 32) != 0ULL);

    Cpu->InsnCount += (CSM_U64)Done;
    Executed       += Done;

    if (Bailed) {
      PrevBlk = NULL;
      Ctx->LastPatchPtr = 0ULL;
      if (Executed < MaxInsns && M->Running && !Cpu->Halted) {
        CSM_BOOL WasIf      = (Cpu->Rflags & X86_FLAG_IF) != 0ULL;
        CSM_BOOL WasInhibit = (Cpu->InhibitIrq != 0u);
        if (!CsmCpuStepOne(M)) {
          break;
        }
        Executed++;
        if (JitShouldBreakForIrq(M, Cpu, WasIf, WasInhibit)) {
          break;
        }
      }
    } else {
      // Remember last entered block for hot-patching forward same-page edges
      PrevBlk = (Done == (CSM_U32)Blk->InsnCount) ? Blk : NULL;
    }
  }

  return Executed;
#endif
}

CSM_BOOL CsmJitHwMmuFindBail(const CSM_JIT_CTX *Ctx, CSM_U64 FaultPc, CSM_U64 *BailPcOut) {
#if !CSM_JIT_AARCH64
  (void)Ctx; (void)FaultPc; (void)BailPcOut;
  return CSM_FALSE;
#else
  if (!Ctx || !Ctx->HwMmuActive || !Ctx->ExTable || !Ctx->CodeBase || Ctx->ExCount == 0u) {
    return CSM_FALSE;
  }
  CSM_U64 Base = (CSM_U64)(CSM_SIZE)Ctx->CodeBase;
  if (FaultPc < Base || FaultPc >= Base + Ctx->CodeUsed || ((FaultPc - Base) & 3ULL) != 0ULL) {
    return CSM_FALSE;
  }
  CSM_U32 TargetOff = (CSM_U32)((FaultPc - Base) >> 2);
  CSM_U32 Lo = 0u;
  CSM_U32 Hi = Ctx->ExCount;
  while (Lo < Hi) {
    CSM_U32 Mid = Lo + ((Hi - Lo) >> 1);
    CSM_U64 Ent = Ctx->ExTable[Mid];
    CSM_U32 Key = (CSM_U32)(Ent >> 32);
    if (Key == TargetOff) {
      if (BailPcOut) {
        *BailPcOut = Base + ((Ent & 0xFFFFFFFFULL) << 2);
      }
      return CSM_TRUE;
    }
    if (Key < TargetOff) {
      Lo = Mid + 1u;
    } else {
      Hi = Mid;
    }
  }
  return CSM_FALSE;
#endif
}
