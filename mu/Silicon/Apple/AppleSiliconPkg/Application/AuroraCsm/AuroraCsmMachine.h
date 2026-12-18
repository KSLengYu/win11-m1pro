/** @file
  Aurora CSM - Central Machine, CPU, MMU, JIT, Device, BIOS & UEFI x64 Contract.

  Architecture-agnostic x86 / x86_64 Compatibility Support Module (CSM) +
  Class-2 UEFI x64/IA32 runtime backed by host UEFI protocols (GOP, BlockIo,
  SimpleFileSystem, NTFS, MTP/PS2, Timers) and accelerated by Apple Silicon
  hardware TSO (ACTLR_EL1.EnTSO) + AArch64 Dynamic Binary Translation.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef AURORA_CSM_MACHINE_H_
#define AURORA_CSM_MACHINE_H_

#include "AuroraCsmTypes.h"
#include "AuroraCsmNetPxe.h"
#include "AuroraCsmAudioUsb.h"

// ---------------------------------------------------------------------------
// Guest Physical Memory Map (Standard PC/AT + PCI + ACPI + Class-2 UEFI)
// ---------------------------------------------------------------------------
#define CSM_GPA_IVT_BASE       0x00000000ULL
#define CSM_GPA_BDA_BASE       0x00000400ULL
#define CSM_GPA_EBDA_BASE      0x0009FC00ULL  // 1 KiB EBDA
#define CSM_GPA_LOW_MEM_END    0x0009FC00ULL  // 639 KiB conventional
#define CSM_GPA_VGA_MEM_BASE   0x000A0000ULL  // 128 KiB VGA VRAM window
#define CSM_GPA_VGA_MEM_SIZE   0x00020000ULL
#define CSM_GPA_VGAROM_BASE    0x000C0000ULL  // 32 KiB VGA/VBE Option ROM
#define CSM_GPA_VGAROM_SIZE    0x00008000ULL
#define CSM_GPA_RSDP_BASE      0x000E0000ULL  // ACPI RSDP + SMBIOS anchor
#define CSM_GPA_BIOS_BASE      0x000F0000ULL  // 64 KiB Legacy BIOS ROM
#define CSM_GPA_BIOS_SIZE      0x00010000ULL
#define CSM_GPA_EXT_RAM_BASE   0x00100000ULL  // 1 MiB
#define CSM_GPA_PCI_HOLE_BASE  0xC0000000ULL  // 3 GiB PCI MMIO hole
#define CSM_GPA_LFB_BASE       0xE0000000ULL  // 16 MiB VBE/GOP Linear FB
#define CSM_GPA_LFB_SIZE       0x01000000ULL
#define CSM_GPA_AHCI_ABAR      0xFEBF0000ULL  // 16 KiB AHCI 1.3 ABAR
#define CSM_GPA_AHCI_SIZE      0x00004000ULL
#define CSM_GPA_IOAPIC_BASE    0xFEC00000ULL  // I/O APIC MMIO
#define CSM_GPA_HPET_BASE      0xFED00000ULL  // HPET MMIO
#define CSM_GPA_LAPIC_BASE     0xFEE00000ULL  // Local APIC MMIO
#define CSM_GPA_HIGH_RAM_BASE  0x100000000ULL // Above-4 GiB RAM

// Reserved top-of-low-RAM region for ACPI Reclaim, ACPI NVS, and x86 UEFI runtime
#define CSM_FW_RESERVE_SIZE    0x00400000ULL  // 4 MiB reserved at top of low RAM
#define CSM_ACPI_RECLAIM_OFF   0x00000000ULL  // 256 KiB ACPI tables
#define CSM_ACPI_RECLAIM_SIZE  0x00040000ULL
#define CSM_ACPI_NVS_OFF       0x00040000ULL  // 256 KiB ACPI NVS (FACS etc.)
#define CSM_ACPI_NVS_SIZE      0x00040000ULL
#define CSM_UEFI_RT_OFF        0x00080000ULL  // 3.5 MiB x86 UEFI stubs/tables/heap
#define CSM_UEFI_RT_SIZE       0x00380000ULL

// Hypercall I/O port (internal BIOS/UEFI firmware bridge; never exposed to OS)
#define CSM_HYPERCALL_PORT_BIOS 0x00E9u  // Debug / Legacy BIOS helper port
#define CSM_HYPERCALL_PORT_UEFI 0x00EAu  // x86_64/IA32 UEFI service trap port
#define CSM_HYPERCALL_MAGIC_BIOS 0x42494F53u // 'BIOS'
#define CSM_HYPERCALL_MAGIC_UEFI 0x55454649u // 'UEFI'

// ---------------------------------------------------------------------------
// x86 / x86_64 Register & Flag Indices
// ---------------------------------------------------------------------------
typedef enum {
  X86_RAX = 0, X86_RCX = 1, X86_RDX = 2, X86_RBX = 3,
  X86_RSP = 4, X86_RBP = 5, X86_RSI = 6, X86_RDI = 7,
  X86_R8  = 8, X86_R9  = 9, X86_R10 = 10, X86_R11 = 11,
  X86_R12 = 12, X86_R13 = 13, X86_R14 = 14, X86_R15 = 15
} X86_GPR;

typedef enum {
  X86_SEG_ES = 0, X86_SEG_CS = 1, X86_SEG_SS = 2,
  X86_SEG_DS = 3, X86_SEG_FS = 4, X86_SEG_GS = 5
} X86_SEG_ID;

// RFLAGS bits
#define X86_FLAG_CF   (1ULL << 0)
#define X86_FLAG_PF   (1ULL << 2)
#define X86_FLAG_AF   (1ULL << 4)
#define X86_FLAG_ZF   (1ULL << 6)
#define X86_FLAG_SF   (1ULL << 7)
#define X86_FLAG_TF   (1ULL << 8)
#define X86_FLAG_IF   (1ULL << 9)
#define X86_FLAG_DF   (1ULL << 10)
#define X86_FLAG_OF   (1ULL << 11)
#define X86_FLAG_IOPL_SHIFT 12
#define X86_FLAG_IOPL_MASK  (3ULL << 12)
#define X86_FLAG_NT   (1ULL << 14)
#define X86_FLAG_RF   (1ULL << 16)
#define X86_FLAG_VM   (1ULL << 17)
#define X86_FLAG_AC   (1ULL << 18)
#define X86_FLAG_VIF  (1ULL << 19)
#define X86_FLAG_VIP  (1ULL << 20)
#define X86_FLAG_ID   (1ULL << 21)

// CR0 / CR4 / EFER bits
#define X86_CR0_PE    (1ULL << 0)
#define X86_CR0_MP    (1ULL << 1)
#define X86_CR0_EM    (1ULL << 2)
#define X86_CR0_TS    (1ULL << 3)
#define X86_CR0_ET    (1ULL << 4)
#define X86_CR0_NE    (1ULL << 5)
#define X86_CR0_WP    (1ULL << 16)
#define X86_CR0_AM    (1ULL << 18)
#define X86_CR0_NW    (1ULL << 29)
#define X86_CR0_CD    (1ULL << 30)
#define X86_CR0_PG    (1ULL << 31)

#define X86_CR4_VME        (1ULL << 0)
#define X86_CR4_PVI        (1ULL << 1)
#define X86_CR4_TSD        (1ULL << 2)
#define X86_CR4_DE         (1ULL << 3)
#define X86_CR4_PSE        (1ULL << 4)
#define X86_CR4_PAE        (1ULL << 5)
#define X86_CR4_MCE        (1ULL << 6)
#define X86_CR4_PGE        (1ULL << 7)
#define X86_CR4_PCE        (1ULL << 8)
#define X86_CR4_OSFXSR     (1ULL << 9)
#define X86_CR4_OSXMMEXCPT (1ULL << 10)
#define X86_CR4_FSGSBASE   (1ULL << 16)
#define X86_CR4_OSXSAVE    (1ULL << 18)
#define X86_CR4_SMEP       (1ULL << 20)
#define X86_CR4_SMAP       (1ULL << 21)

#define X86_EFER_SCE  (1ULL << 0)
#define X86_EFER_LME  (1ULL << 8)
#define X86_EFER_LMA  (1ULL << 10)
#define X86_EFER_NXE  (1ULL << 11)

// Exception vectors
#define X86_EXC_DE  0   // Divide Error
#define X86_EXC_DB  1   // Debug
#define X86_EXC_NMI 2   // NMI
#define X86_EXC_BP  3   // Breakpoint
#define X86_EXC_OF  4   // Overflow
#define X86_EXC_BR  5   // Bound Range
#define X86_EXC_UD  6   // Invalid Opcode
#define X86_EXC_NM  7   // Device Not Available
#define X86_EXC_DF  8   // Double Fault
#define X86_EXC_TS  10  // Invalid TSS
#define X86_EXC_NP  11  // Segment Not Present
#define X86_EXC_SS  12  // Stack-Segment Fault
#define X86_EXC_GP  13  // General Protection
#define X86_EXC_PF  14  // Page Fault
#define X86_EXC_MF  16  // x87 Floating-Point
#define X86_EXC_AC  17  // Alignment Check
#define X86_EXC_MC  18  // Machine Check
#define X86_EXC_XM  19  // SIMD Floating-Point

// Page fault error bits
#define X86_PF_P    (1u << 0)
#define X86_PF_W    (1u << 1)
#define X86_PF_U    (1u << 2)
#define X86_PF_RSVD (1u << 3)
#define X86_PF_I    (1u << 4)

// Segment descriptor attribute bits (stored as [55:40] shifted right by 40, i.e., 16-bit)
// Bits 0..3: Type, Bit 4: S, Bits 5..6: DPL, Bit 7: P, Bit 13: L, Bit 14: D/B, Bit 15: G
#define X86_SEG_ATTR_TYPE_MASK  0x000Fu
#define X86_SEG_ATTR_S          0x0010u
#define X86_SEG_ATTR_DPL_SHIFT  5
#define X86_SEG_ATTR_DPL_MASK   0x0060u
#define X86_SEG_ATTR_P          0x0080u
#define X86_SEG_ATTR_L          0x2000u
#define X86_SEG_ATTR_DB         0x4000u
#define X86_SEG_ATTR_G          0x8000u

// ---------------------------------------------------------------------------
// Software TLB (Direct-Mapped Fast Path for Interpreter + AArch64 TSO JIT)
// ---------------------------------------------------------------------------
#define CSM_TLB_BITS      12u
#define CSM_TLB_ENTRIES   (1u << CSM_TLB_BITS)  // 4096 entries (16 MiB direct-mapped reach)
#define CSM_TLB_MASK      (CSM_TLB_ENTRIES - 1u)
#define CSM_TLB_INVALID   0xFFFFFFFFFFFFFFFFULL

#define CSM_TLB_FLAG_RAM      (1u << 0)  // Backed directly by HostPtr
#define CSM_TLB_FLAG_GLOBAL   (1u << 1)  // PTE G=1 (survives CR3 flush)
#define CSM_TLB_FLAG_USER     (1u << 2)  // Accessible from CPL=3
#define CSM_TLB_FLAG_WRITABLE (1u << 3)  // Writable (and not SMC-protected)
#define CSM_TLB_FLAG_LARGE_2M (1u << 4)  // Originated from a 2 MiB PDE large page
#define CSM_TLB_FLAG_LARGE_4M (1u << 5)  // Originated from a 4 MiB PSE PDE large page
#define CSM_TLB_FLAG_LARGE_1G (1u << 6)  // Originated from a 1 GiB PDPTE huge page

typedef struct {
  CSM_U64  Tag;         // (LinearAddr & ~0xFFFULL) | (Cpl3 ? 1 : 0); CSM_TLB_INVALID if empty
  CSM_U64  HostAddend;  // (uintptr_t)HostPtr - (LinearAddr & ~0xFFFULL) so HostAddend + Lin == HostPtr + PageOff!
  CSM_U64  PhysPage;    // Guest physical page base (4 KiB aligned)
  CSM_U32  Flags;       // CSM_TLB_FLAG_*
  CSM_U32  Pad;
} CSM_TLB_ENTRY;

static inline CSM_U8 *CsmTlbHostPtr(const CSM_TLB_ENTRY *E) {
  if (!E || E->Tag == CSM_TLB_INVALID || (E->Flags & CSM_TLB_FLAG_RAM) == 0u) {
    return (CSM_U8 *)0;
  }
  return (CSM_U8 *)(CSM_SIZE)(E->HostAddend + (E->Tag & ~0xFFFULL));
}

typedef struct {
  CSM_U16  Selector;
  CSM_U16  Attr;
  CSM_U32  Limit;
  CSM_U64  Base;
} CSM_SEG;

typedef union CSM_ALIGNED(16) {
  CSM_U8   U8[16];
  CSM_U16  U16[8];
  CSM_U32  U32[4];
  CSM_U64  U64[2];
  CSM_S8   S8[16];
  CSM_S16  S16[8];
  CSM_S32  S32[4];
  CSM_S64  S64[2];
  float    F32[4];
  double   F64[2];
} CSM_XMM;

typedef struct CSM_ALIGNED(16) {
  // Hot fields at low offsets for single-instruction AArch64 JIT LDR/STR [X19, #off]
  CSM_U64        Regs[16];         // Offset 0x000: RAX..R15
  CSM_U64        Rip;              // Offset 0x080
  CSM_U64        Rflags;           // Offset 0x088
  CSM_U64        Cr0;              // Offset 0x090
  CSM_U64        Cr2;              // Offset 0x098
  CSM_U64        Cr3;              // Offset 0x0A0
  CSM_U64        Cr4;              // Offset 0x0A8
  CSM_U64        Cr8;              // Offset 0x0B0
  CSM_U64        Efer;             // Offset 0x0B8
  CSM_U32        Cpl;              // Offset 0x0C0
  CSM_U32        ModeFlags;        // Offset 0x0C4: bit0=PE, bit1=LMA, bit2=CS64, bit3=CS32, bit4=PG
  CSM_U32        Halted;           // Offset 0x0C8
  CSM_U32        InhibitIrq;       // Offset 0x0CC: STI / MOV SS 1-insn shadow
  CSM_U32        TsoActive;        // Offset 0x0D0: Apple Silicon hardware TSO active
  CSM_U32        A20Enabled;       // Offset 0x0D4
  CSM_U64        InsnCount;        // Offset 0x0D8
  CSM_U64        TscOffset;
  CSM_U64        LastRawTsc;        // Offset 0x0E0

  // Segments & system tables
  CSM_SEG        Seg[6];           // ES, CS, SS, DS, FS, GS
  CSM_SEG        Ldtr;
  CSM_SEG        Tr;
  CSM_U64        GdtrBase;
  CSM_U16        GdtrLimit;
  CSM_U16        IdtrLimit;
  CSM_U32        PadTbl;
  CSM_U64        IdtrBase;

  // Debug & MSRs
  CSM_U64        Dr[8];
  CSM_U64        MsrStar;
  CSM_U64        MsrLstar;
  CSM_U64        MsrCstar;
  CSM_U64        MsrSfmask;
  CSM_U64        MsrKernelGsBase;
  CSM_U64        MsrApicBase;
  CSM_U64        MsrPat;
  CSM_U64        MsrSysenterCs;
  CSM_U64        MsrSysenterEsp;
  CSM_U64        MsrSysenterEip;
  CSM_U64        MsrMiscEnable;
  CSM_U64        MsrTscAux;
  CSM_U64        MsrMtrrDefType;
  CSM_U64        MsrMtrrFix[11];
  CSM_U64        MsrMtrrPhysBase[8];
  CSM_U64        MsrMtrrPhysMask[8];
  CSM_U64        Xcr0;

  // x87 FPU state
  double         FpuRegs[8];
  CSM_U16        FpuCw;
  CSM_U16        FpuSw;
  CSM_U16        FpuTw;            // Tag word (abridged/full)
  CSM_U16        FpuOp;
  CSM_U64        FpuIp;
  CSM_U64        FpuDp;

  // SSE / SSE2 state (16-byte aligned)
  CSM_XMM        Xmm[16];
  CSM_U32        Mxcsr;
  CSM_U32        TlbGen;           // Bumped on every TLB flush for JIT FastMap coherency
  CSM_U32        TlbGlobalGen;     // Bumped only on global/page TLB flush (survives CR3 switch!)
  CSM_U32        LapicIrrMaxVec;   // Highest pending LAPIC IRR vector (0 if none; JIT CR8 fast-check)
  CSM_U32        IrqCheckPending;  // Set when IRR/TPR/CR8/EOI/SVR/PIC may immediately unblock an IRQ

  // Pending exception latch
  CSM_BOOL       ExcPending;
  CSM_BOOL       ExcHasCode;
  CSM_U8         ExcVector;
  CSM_U8         ExcDepth;
  CSM_U32        ExcErrorCode;
  CSM_U64        ExcCr2;

  // Direct-mapped software TLBs (Read / Write / Exec) + O(dirty) invalidation bitmasks
  CSM_TLB_ENTRY  TlbRead[CSM_TLB_ENTRIES];
  CSM_TLB_ENTRY  TlbWrite[CSM_TLB_ENTRIES];
  CSM_TLB_ENTRY  TlbExec[CSM_TLB_ENTRIES];
  CSM_U64        TlbReadDirty[CSM_TLB_ENTRIES / 64u];
  CSM_U64        TlbWriteDirty[CSM_TLB_ENTRIES / 64u];
  CSM_U64        TlbExecDirty[CSM_TLB_ENTRIES / 64u];
  CSM_BOOL       TlbInitialized;
  CSM_BOOL       ExecVaBloomDirty;
  CSM_U8         TlbLarge2MBankMask; // Per-2MiB-bank hint bits (8 x 512 entries = 4096 TLB entries)
  CSM_U8         TlbLarge4MBankMask; // Per-4MiB-bank hint bits (4 x 1024 entries = 4096 TLB entries)
  CSM_BOOL       TlbHasLarge1G;      // Hint that >= 1 entry came from a 1 GiB PDPTE huge page

  // Exact 64K-bit page bloom filter of virtual pages currently cached in JIT FastMap
  // so INVLPG on non-executable data/pool/stack pages never flushes FastMap!
  CSM_U64        ExecVaBloom[1024];

  // Optional Bare-Metal EL1 4 KiB Hardware MMU Shadow Paging state (NULL on host SoftTLB)
  void           *HwMmu;
} CSM_CPU_STATE;

#define CSM_MODE_PE    (1u << 0)
#define CSM_MODE_LMA   (1u << 1)
#define CSM_MODE_CS64  (1u << 2)
#define CSM_MODE_CS32  (1u << 3)
#define CSM_MODE_PG    (1u << 4)
#define CSM_MODE_SS32  (1u << 5)
#define CSM_MODE_VM    (1u << 6)

// ---------------------------------------------------------------------------
// Input Events & Host Backend Callbacks (Architecture-Agnostic!)
// ---------------------------------------------------------------------------
typedef enum {
  CSM_INPUT_NONE = 0,
  CSM_INPUT_KEY_DOWN,      // Param1 = PS/2 Set-1 scancode (high bit 0x100 = E0 extended), Param2 = ASCII
  CSM_INPUT_KEY_UP,        // Param1 = PS/2 Set-1 scancode (0x100 = E0 extended)
  CSM_INPUT_MOUSE_MOVE,    // Param1 = dx (signed), Param2 = dy (signed), Param3 = buttons (bit0=L,1=R,2=M), Param4 = wheel
  CSM_INPUT_EXIT_REQUEST   // User pressed host escape chord (e.g. Ctrl+Alt+Esc)
} CSM_INPUT_KIND;

typedef struct {
  CSM_INPUT_KIND  Kind;
  CSM_S32         Param1;
  CSM_S32         Param2;
  CSM_S32         Param3;
  CSM_S32         Param4;
} CSM_INPUT_EVENT;

#define CSM_DRIVE_CDROM  0u   // Boot ISO (ATAPI CD-ROM / El Torito)
#define CSM_DRIVE_HDD    1u   // Optional virtual SATA/IDE disk

typedef struct {
  void     *Ctx;
  CSM_U64  (*GetDiskSize)(void *Ctx, CSM_U32 DriveId);
  CSM_BOOL (*ReadDisk)(void *Ctx, CSM_U32 DriveId, CSM_U64 ByteOffset, CSM_U32 Length, void *OutBuf);
  CSM_BOOL (*WriteDisk)(void *Ctx, CSM_U32 DriveId, CSM_U64 ByteOffset, CSM_U32 Length, const void *InBuf);
  void     (*PresentFb)(void *Ctx, const CSM_U32 *Pixels, CSM_U32 Width, CSM_U32 Height, CSM_U32 PitchPixels);
  CSM_U32  (*PollInput)(void *Ctx, CSM_INPUT_EVENT *Events, CSM_U32 MaxEvents);
  void     (*SerialOut)(void *Ctx, CSM_U8 Byte);
  CSM_BOOL (*SerialIn)(void *Ctx, CSM_U8 *OutByte);
  CSM_U64  (*GetTicksNs)(void *Ctx);
  void     (*GetWallClock)(void *Ctx, CSM_U16 *Year, CSM_U8 *Mon, CSM_U8 *Day,
                           CSM_U8 *Hour, CSM_U8 *Min, CSM_U8 *Sec);
  CSM_BOOL (*SetTso)(void *Ctx, CSM_BOOL Enable);
  CSM_BOOL (*QueryTso)(void *Ctx);
  void     (*Log)(void *Ctx, const char *Msg);
  void     *(*AllocJit)(void *Ctx, CSM_SIZE Bytes);
  void     (*FreeJit)(void *Ctx, void *Ptr, CSM_SIZE Bytes);
  void     (*FlushICache)(void *Addr, CSM_SIZE Bytes);
  void     (*JitWriteProtect)(CSM_BOOL WriteEnable);
  void     (*BspService)(void *Ctx);   // Optional BSP-only service hook (e.g. UEFI BlockIo proxy)
  CSM_U32  NumVcpus;   // 0 or 1 = UP; 2..CSM_MAX_VCPUS = SMP
  // Optional pre-allocated 4 KiB-aligned EL1 Hardware MMU shadow paging pools (NULL on host SoftTLB)
  void     *HwMmuVecPage;              // 1 x 4 KiB RWX shared EL1 exception vector page
  void     *HwMmuArena[4];             // Per-vCPU Normal WBWA shadow PT + ExTable arenas
  CSM_SIZE HwMmuArenaBytes;
  // Optional post-boot peripherals & boot device priority (all zero-init safe!)
  CSM_NET_HOST_OPS   Net;
  CSM_AUDIO_HOST_OPS Audio;
  CSM_U8             BootDeviceOrder;  // 0=Auto, 1=ISO First, 2=USB First, 3=SATA HDD First, 4=PXE Network
  CSM_U8             DisableNic;       // 0=Intel e1000 enabled (default), 1=disabled
  CSM_U8             DisablePxe;       // 0=PXE Option ROM & boot enabled (default), 1=disabled
  CSM_U8             DisableAudio;     // 0=ICH6 HDA + SB16/OPL2 enabled (default), 1=disabled
  CSM_U8             DisableUsb;       // 0=xHCI + UHCI enabled (default), 1=disabled
} CSM_HOST_OPS;

#define CSM_MAX_VCPUS 4u

typedef enum {
  CSM_AP_OFF       = 0,
  CSM_AP_WAIT_INIT = 1,
  CSM_AP_WAIT_SIPI = 2,
  CSM_AP_RUNNING   = 3,
  CSM_AP_STOPPED   = 4
} CSM_AP_STATE;

#ifdef AURORA_CSM_HOST
extern _Thread_local CSM_U32 gCsmTlsVcpuId;
static inline CSM_U32 CsmGetVcpuId(void) { return gCsmTlsVcpuId; }
static inline void    CsmSetVcpuId(CSM_U32 Id) { gCsmTlsVcpuId = Id; }
#elif defined(__aarch64__) || defined(_M_ARM64)
static inline CSM_U32 CsmGetVcpuId(void) {
  CSM_U64 Val;
  __asm__ volatile ("mrs %0, tpidr_el0" : "=r"(Val));
  return (CSM_U32)Val;
}
static inline void CsmSetVcpuId(CSM_U32 Id) {
  CSM_U64 Val = (CSM_U64)Id;
  __asm__ volatile ("msr tpidr_el0, %0\n\tisb" : : "r"(Val));
}
#else
static inline CSM_U32 CsmGetVcpuId(void) { return 0u; }
static inline void    CsmSetVcpuId(CSM_U32 Id) { (void)Id; }
#endif

static inline void CsmWakeEvent(void) {
#if defined(__aarch64__) || defined(_M_ARM64)
  __asm__ volatile ("sev" : : : "memory");
#endif
}

// ---------------------------------------------------------------------------
// Virtual PC Device States
// ---------------------------------------------------------------------------
typedef struct {
  CSM_U8  Irr, Isr, Imr;
  CSM_U8  VectorOffset;
  CSM_U8  IcwStep, Icw[4];
  CSM_U8  ReadIsr;
  CSM_U8  AutoEoi;
  CSM_U8  SpecialMask;
  CSM_U8  Elcr;
} CSM_PIC_CHIP;

typedef struct {
  CSM_PIC_CHIP Master;
  CSM_PIC_CHIP Slave;
  CSM_U16      LineState;
} CSM_PIC_STATE;

typedef struct {
  CSM_U16  Reload;
  CSM_U16  Latch;
  CSM_U8   Mode;
  CSM_U8   AccessMode;
  CSM_U8   ReadLo;
  CSM_U8   WriteLo;
  CSM_U8   Latched;
  CSM_U8   Gate;
  CSM_U8   Out;
  CSM_U64  StartNs;
  CSM_U64  LastTickNs;
} CSM_PIT_CHAN;

typedef struct {
  CSM_PIT_CHAN Chan[3];
  CSM_U8       Port61;
} CSM_PIT_STATE;

typedef struct {
  CSM_U8   Index;
  CSM_U8   Cmos[128];
  CSM_U64  LastPeriodicNs;
  CSM_U64  LastSecondNs;
} CSM_RTC_STATE;

typedef struct {
  CSM_U32  Id;
  CSM_U32  Tpr;
  CSM_U32  Ldr;
  CSM_U32  Dfr;
  CSM_U32  Svr;
  CSM_U32  Esr;
  CSM_U32  IcrLo, IcrHi;
  CSM_U32  LvtTimer, LvtLint0, LvtLint1, LvtError, LvtThermal, LvtPerf;
  CSM_U32  TimerInit;
  CSM_U32  TimerDcr;
  CSM_U64  TimerStartNs;
  CSM_U64  TimerPeriodNs;
  CSM_U32  Irr[8];
  CSM_U32  Isr[8];
  CSM_U32  Tmr[8];
} CSM_LAPIC_STATE;

typedef struct {
  CSM_U32  RegSel;
  CSM_U32  Id;
  CSM_U64  Redir[24];
  CSM_U32  LineState;
  CSM_U32  RemoteIrr;
} CSM_IOAPIC_STATE;

typedef struct {
  CSM_U64  Config;
  CSM_U64  IntStatus;
  CSM_U64  StartNs;
  CSM_U64  MainOffset;
  CSM_U64  TimerCfg[3];
  CSM_U64  TimerCmp[3];
  CSM_U64  TimerPeriod[3];
} CSM_HPET_STATE;

#define CSM_PCI_MAX_DEVS 32
typedef struct {
  CSM_BOOL Present;
  CSM_U8   DevFn;
  CSM_U8   Cfg[256];
} CSM_PCI_DEV;

typedef struct {
  CSM_U32     CfgAddr;
  CSM_PCI_DEV Devs[CSM_PCI_MAX_DEVS];
  CSM_U32     DevCount;
  // PIIX4 ACPI PM (I/O base 0x0600)
  CSM_U16     Pm1Sts;
  CSM_U16     Pm1En;
  CSM_U16     Pm1Cnt;
  CSM_U32     Gpe0Sts;
  CSM_U32     Gpe0En;
  CSM_U64     PmStartNs;
} CSM_PCI_STATE;

#define CSM_PS2_QSIZE 128
typedef struct {
  CSM_U8   Status;
  CSM_U8   Config;
  CSM_U8   PendingCmd;
  CSM_BOOL WriteAuxNext;
  CSM_BOOL KbdEnabled;
  CSM_BOOL KbdScanning;
  CSM_U8   KbdScanSet;
  CSM_U8   KbdExpectData;
  CSM_BOOL MouseEnabled;
  CSM_BOOL MouseReporting;
  CSM_U8   MouseId;
  CSM_U8   MouseSampleRate;
  CSM_U8   MouseExpectData;
  CSM_U8   MouseMagicIdx;
  CSM_U8   OutBuf[CSM_PS2_QSIZE];
  CSM_U8   OutAux[CSM_PS2_QSIZE];
  CSM_U32  OutHead, OutTail, OutCount;
} CSM_PS2_STATE;

typedef struct {
  CSM_U8   Rbr, Thr, Ier, Iir, Fcr, Lcr, Mcr, Lsr, Msr, Scr;
  CSM_U8   Dll, Dlm;
  CSM_U8   RxBuf[256];
  CSM_U32  RxHead, RxTail, RxCount;
} CSM_UART_STATE;

typedef struct {
  CSM_U16  BgaIndex;
  CSM_U16  BgaRegs[16];     // ID, XRES, YRES, BPP, ENABLE, BANK, VIRT_W, VIRT_H, XOFF, YOFF
  CSM_U8   CrtcIndex;
  CSM_U8   Crtc[64];
  CSM_U8   SeqIndex;
  CSM_U8   Seq[16];
  CSM_U8   GcIndex;
  CSM_U8   Gc[16];
  CSM_U8   AttrIndex;
  CSM_BOOL AttrFlipFlop;
  CSM_U8   Attr[32];
  CSM_U8   MiscOut;
  CSM_U8   DacReadIdx, DacWriteIdx, DacSub;
  CSM_U8   Palette[768];
  CSM_U8   Latches[4];      // VGA 4-plane read latches for Mode 12h planar graphics
  CSM_BOOL VbeEnabled;
  CSM_U32  Width, Height, Bpp;
  CSM_BOOL Dirty;
  CSM_BOOL LfbTlbMapped;    // True once LFB (0xE0000000) is cached directly in TlbWrite
  CSM_U32  *RenderBuf;      // Width * Height XRGB8888 output for PresentFb
  CSM_U32  RenderCapPixels;
} CSM_VGA_STATE;

// AHCI 1.3 Port State (Port 0 = ATAPI CD-ROM, Port 1 = SATA HDD)
#define CSM_AHCI_PORTS 2
typedef struct {
  CSM_U32  Clb, Clbu, Fb, Fbu;
  CSM_U32  Is, Ie, Cmd, Tfd, Sig, Ssts, Sctl, Serr, Sact, Ci;
  CSM_U32  PendingCi;
  CSM_U64  PendingDeadlineNs;
  CSM_BOOL Present;
  CSM_BOOL IsAtapi;
  CSM_U32  DriveId;
  CSM_U8   SenseKey, Asc, Ascq;
} CSM_AHCI_PORT;

typedef struct {
  CSM_U32       Cap, Ghc, Is, Pi, Vs, Cap2;
  CSM_AHCI_PORT Ports[CSM_AHCI_PORTS];
  CSM_U8        *XferTmp;      // 256 KiB bounce buffer
  CSM_U32       XferTmpSize;
} CSM_AHCI_STATE;

// Legacy PIIX3 IDE/ATAPI Channel State (Primary 0x1F0/IRQ14, Secondary 0x170/IRQ15)
typedef struct {
  CSM_U8   DataErr, Features, SectorCount, LbaLow, LbaMid, LbaHigh, DriveHead, Status, DevCtrl;
  CSM_U8   SelectedDrive;
  CSM_BOOL IrqPending;
  CSM_U8   BmCmd, BmStatus;
  CSM_U32  BmPrdt;
  // PIO / ATAPI transfer state
  CSM_U8   *PioBuf;
  CSM_U32  PioBufCap;
  CSM_U32  PioSize;
  CSM_U32  PioPos;
  CSM_BOOL PioWrite;
  CSM_BOOL PioStreamActive;
  CSM_U32  PioStreamDriveId;
  CSM_U64  PioStreamDiskOff;
  CSM_U32  PioStreamRem;
  CSM_U32  PioChunkRem;
  CSM_BOOL AtapiPacketPhase;
  CSM_U8   AtapiCmd[12];
  CSM_U32  AtapiCmdPos;
  CSM_U8   AtapiDma;
  CSM_U8   SenseKey, Asc, Ascq;
} CSM_IDE_CHAN;

typedef struct {
  CSM_IDE_CHAN Chan[2];  // 0: Primary (HDD), 1: Secondary (ATAPI CD-ROM)
} CSM_IDE_STATE;

// Legacy BIOS CSM State
typedef struct {
  CSM_BOOL BootFromCd;
  CSM_U8   BootDrive;          // 0xE0 for CD-ROM, 0x80 for HDD
  CSM_U32  ElToritoBootLba;    // 2048-byte sector LBA of BIOS boot image
  CSM_U16  ElToritoBootSectors;// 512-byte sector count
  CSM_U16  ElToritoLoadSeg;
  CSM_U8   ElToritoMediaType;  // 0=No emulation, 1-3=Floppy, 4=HDD
  CSM_U32  ElToritoEfiLba;     // 2048-byte sector LBA of UEFI 0xEF efisys.bin
  CSM_U32  ElToritoEfiSectors; // 512-byte sector count of efisys.bin
  CSM_U64  CdSizeBytes;
  CSM_U64  HddSizeBytes;
  // BIOS keyboard ring buffer mirror (for INT 16h)
  CSM_U16  KeyQueue[64];
  CSM_U32  KeyHead, KeyTail, KeyCount;
} CSM_BIOS_STATE;

// x86_64 / IA32 UEFI Guest Runtime State
#define CSM_UEFI_MAX_HANDLES  32
#define CSM_UEFI_MAX_FILES    64
#define CSM_UEFI_MAX_EVENTS   32
#define CSM_UEFI_MAX_MEMDESC  128

typedef struct {
  CSM_BOOL Active;
  CSM_BOOL Is64Bit;
  CSM_BOOL BootServicesExited;
  CSM_U64  MapKey;
  CSM_U64  NextAllocAddr;       // Bump/page allocator for guest UEFI allocations
  CSM_U64  AllocLimit;
  CSM_U64  SystemTableGpa;
  CSM_U64  BootServicesGpa;
  CSM_U64  RuntimeServicesGpa;
  CSM_U64  TrampolineBaseGpa;
  CSM_U64  GopProtocolGpa;
  CSM_U64  GopModeGpa;
  CSM_U64  GopModeInfoGpa;
  CSM_U64  ImageHandleGpa;
  CSM_U64  LoadedImageGpa;
  CSM_U64  FsHandleGpa;
  CSM_U64  FsProtocolGpa;
  CSM_U64  BlockIoProtocolGpa;
  CSM_U64  BlockIoMediaGpa;
  CSM_U64  DiskIoProtocolGpa;
  CSM_U64  DevicePathGpa;
  CSM_U64  ConInProtocolGpa;
  CSM_U64  ConOutProtocolGpa;
  CSM_U64  UnicodeCollationGpa;
  CSM_U64  EntryPointGpa;
  CSM_U64  StackTopGpa;
  CSM_U64  ImageBaseGpa;
  CSM_U64  ImageSize;
  // Guest memory map entries
  struct {
    CSM_U32 Type;
    CSM_U64 PhysStart;
    CSM_U64 NumPages;
    CSM_U64 Attribute;
  } MemMap[CSM_UEFI_MAX_MEMDESC];
  CSM_U32  MemMapCount;
  // Open file handles (backing FAT/ISO9660/UDF files on ISO)
  struct {
    CSM_BOOL Used;
    CSM_BOOL IsDir;
    CSM_BOOL IsUdf;
    CSM_BOOL IsFat;
    CSM_U64  DataOffset;       // Byte offset in ISO (or FAT start cluster)
    CSM_U64  FileSize;
    CSM_U64  Position;
    CSM_U32  FatCluster;
    CSM_U32  DirEntryIdx;
    char     Path[256];
    CSM_U64  GuestProtoGpa;
  } Files[CSM_UEFI_MAX_FILES];
  // UEFI Events
  struct {
    CSM_BOOL Used;
    CSM_U32  Type;
    CSM_U64  NotifyTpl;
    CSM_U64  NotifyFn;
    CSM_U64  NotifyCtx;
    CSM_BOOL Signaled;
    CSM_U64  TimerDeadlineNs;
    CSM_U64  TimerPeriodNs;
  } Events[CSM_UEFI_MAX_EVENTS];
  // Backing filesystem info on ISO
  CSM_BOOL HasFatBootImg;
  CSM_U64  FatImgOffset;
  CSM_U64  FatImgSize;
  CSM_BOOL HasUdf;
  CSM_U32  UdfPartStartLba;
  CSM_U32  UdfRootIcbLoc;
  CSM_U32  UdfRootIcbLen;
  CSM_BOOL HasIso9660;
  CSM_U32  IsoRootLba;
  CSM_U32  IsoRootSize;
} CSM_UEFI_STATE;

// Boot Mode & Exit Reasons
typedef enum {
  CSM_BOOT_AUTO        = 0,
  CSM_BOOT_LEGACY_BIOS = 1,
  CSM_BOOT_UEFI_X64    = 2,
  CSM_BOOT_UEFI_IA32   = 3
} CSM_BOOT_MODE;

typedef enum {
  CSM_EXIT_NONE = 0,
  CSM_EXIT_SHUTDOWN,
  CSM_EXIT_REBOOT,
  CSM_EXIT_USER_ESC,
  CSM_EXIT_TRIPLE_FAULT,
  CSM_EXIT_BOOT_ERROR,
  CSM_EXIT_MAX_STEPS
} CSM_EXIT_REASON;

// Forward declaration for AArch64 TSO JIT context
typedef struct CSM_JIT_CTX CSM_JIT_CTX;

// ---------------------------------------------------------------------------
// Complete Aurora CSM Virtual Machine Instance
// ---------------------------------------------------------------------------
typedef struct CSM_MACHINE {
  CSM_HOST_OPS     Host;

  // Guest RAM & VRAM
  CSM_U8           *Ram;
  CSM_U64          RamSize;        // Total allocated RAM bytes
  CSM_U64          LowRamSize;     // RAM below 0xC0000000 (includes 0..LowRamSize)
  CSM_U64          HighRamSize;    // RAM above 0x100000000 (if RamSize > LowRamSize)
  CSM_U8           *Vram;          // 16 MiB linear framebuffer + legacy VGA VRAM
  CSM_U8           *VgaRom;        // 32 KiB 0xC0000 VGA/VBE Option ROM
  CSM_U8           *BiosRom;       // 64 KiB 0xF0000 Legacy BIOS ROM
  CSM_U8           *CodePageBmp;   // 1 bit per 4 KiB physical RAM page (SMC detection!)
  CSM_U64          CodePageCount;

  // Firmware reserved region base (top of LowRamSize - CSM_FW_RESERVE_SIZE)
  CSM_U64          FwReserveBase;
  CSM_U64          AcpiRsdpGpa;
  CSM_U64          SmbiosGpa;

  // CPU + AArch64 TSO JIT
  CSM_CPU_STATE    Cpu;
  CSM_JIT_CTX      *Jit;
  CSM_BOOL         JitEnabled;
  CSM_BOOL         TsoRequested;
  CSM_BOOL         TsoActive;

  // Virtual PC Hardware Devices
  CSM_PIC_STATE    Pic;
  CSM_PIT_STATE    Pit;
  CSM_RTC_STATE    Rtc;
  CSM_LAPIC_STATE  Lapic;
  CSM_IOAPIC_STATE IoApic;
  CSM_HPET_STATE   Hpet;
  CSM_PCI_STATE    Pci;
  CSM_PS2_STATE    Ps2;
  CSM_UART_STATE   Uart;
  CSM_VGA_STATE    Vga;
  CSM_AHCI_STATE   Ahci;
  CSM_IDE_STATE    Ide;
  CSM_E1000_STATE  E1000;
  CSM_PXE_STATE    Pxe;
  CSM_HDA_STATE    Hda;
  CSM_SB16_STATE   Sb16;
  CSM_XHCI_STATE   Xhci;
  CSM_UHCI_STATE   Uhci;
  CSM_BIOS_STATE   Bios;
  CSM_UEFI_STATE   Uefi;

  // Dynamic PCI BAR caches & wired-OR shared IRQ source bitmasks (8 sources per IRQ)
  CSM_U64          E1000MmioBase;
  CSM_U16          E1000IoBase;
  CSM_U16          UhciIoBase;
  CSM_U64          HdaMmioBase;
  CSM_U64          XhciMmioBase;
  CSM_U8           IrqSrcMask[24];
  CSM_U64          LastDevTickNs;
  CSM_S32          UsbTabletX;
  CSM_S32          UsbTabletY;
  CSM_U8           UsbKbdMods;
  CSM_U8           UsbKbdKeys[6];

  // Boot & Lifecycle state
  CSM_BOOT_MODE    BootMode;
  CSM_BOOT_MODE    ActiveBootMode;
  volatile CSM_BOOL Running;
  CSM_EXIT_REASON  ExitReason;
  CSM_U64          BootStartNs;
  CSM_U64          LastPresentNs;
  CSM_U64          LastPollNs;
  CSM_U64          MaxSteps;       // 0 = unlimited
  CSM_BOOL         TraceSerial;
  CSM_U32          SerialCol;

  // Multi-vCPU SMP state (vCPU 0 = embedded Cpu/Lapic/Jit; APs 1..N-1 in ApVcpus)
  CSM_U32           NumVcpus;
  void              *ApVcpus;      // CSM_AP_VCPU[CSM_MAX_VCPUS - 1]
  volatile CSM_U32  DevLockOwner;  // Re-entrant spinlock owner (VcpuId + 1, or 0 = unlocked)
  CSM_U32           DevLockDepth;
  volatile CSM_U32  SmcGlobalGen;    // Bumped on cross-vCPU SMC page invalidation
  volatile CSM_U32  CodePageMarkGen; // Bumped when any vCPU marks a new code page
  CSM_U64           SmcCodeMarkRing[64]; // Recently marked code PhysPages for peer SMP HWMMU sync
  volatile CSM_U32  BspPendingNmi;   // Pending NMI targeted at BSP

  // Bare-Metal EL1 Hardware MMU shared state (saved original UEFI EL1 regs for APs & teardown)
  CSM_BOOL          HwMmuEnabled;
  CSM_U64           HwMmuOrigTcrEl1;
  CSM_U64           HwMmuOrigTtbr1El1;
  CSM_U64           HwMmuOrigVbarEl1;
} CSM_MACHINE;

typedef struct CSM_ALIGNED(64) {
  CSM_CPU_STATE    Cpu;
  CSM_LAPIC_STATE  Lapic;
  CSM_JIT_CTX      *Jit;
  CSM_U32          VcpuId;
  volatile CSM_U32 State;          // CSM_AP_STATE
  volatile CSM_U32 SipiVector;     // Pending SIPI vector (CS = Vec << 8, IP = 0)
  volatile CSM_U32 PendingNmi;
  volatile CSM_U32 HostOnline;     // 1 while host AP thread / PSCI core is active
} CSM_AP_VCPU;

static inline CSM_AP_VCPU *CsmGetApVcpu(CSM_MACHINE *M, CSM_U32 VcpuId) {
  if (!M || !M->ApVcpus || VcpuId == 0u || VcpuId >= M->NumVcpus) {
    return NULL;
  }
  return &((CSM_AP_VCPU *)M->ApVcpus)[VcpuId - 1u];
}

static inline CSM_CPU_STATE *CsmVcpuCpu(CSM_MACHINE *M, CSM_U32 VcpuId) {
  CSM_AP_VCPU *Ap = CsmGetApVcpu(M, VcpuId);
  return Ap ? &Ap->Cpu : &M->Cpu;
}

static inline CSM_LAPIC_STATE *CsmVcpuLapic(CSM_MACHINE *M, CSM_U32 VcpuId) {
  CSM_AP_VCPU *Ap = CsmGetApVcpu(M, VcpuId);
  return Ap ? &Ap->Lapic : &M->Lapic;
}

static inline CSM_JIT_CTX **CsmVcpuJitSlot(CSM_MACHINE *M, CSM_U32 VcpuId) {
  CSM_AP_VCPU *Ap = CsmGetApVcpu(M, VcpuId);
  return Ap ? &Ap->Jit : &M->Jit;
}

static inline CSM_CPU_STATE   *CsmCurCpu(CSM_MACHINE *M)     { return CsmVcpuCpu(M, CsmGetVcpuId()); }
static inline CSM_LAPIC_STATE *CsmCurLapic(CSM_MACHINE *M)   { return CsmVcpuLapic(M, CsmGetVcpuId()); }
static inline CSM_JIT_CTX    **CsmCurJitSlot(CSM_MACHINE *M) { return CsmVcpuJitSlot(M, CsmGetVcpuId()); }

static inline void CsmSetA20All(CSM_MACHINE *M, CSM_U32 Enable) {
  CSM_U32 Val = Enable ? 1u : 0u;
  __atomic_store_n(&M->Cpu.A20Enabled, Val, __ATOMIC_RELEASE);
  for (CSM_U32 i = 1u; i < M->NumVcpus; i++) {
    CSM_AP_VCPU *Ap = CsmGetApVcpu(M, i);
    if (Ap) {
      __atomic_store_n(&Ap->Cpu.A20Enabled, Val, __ATOMIC_RELEASE);
    }
  }
}

static inline void CsmDevLock(CSM_MACHINE *M) {
  if (!M || M->NumVcpus <= 1u) {
    return;
  }
  CSM_U32 Me = CsmGetVcpuId() + 1u;
  if (__atomic_load_n(&M->DevLockOwner, __ATOMIC_RELAXED) == Me) {
    M->DevLockDepth++;
    return;
  }
  CSM_U32 Expected = 0u;
  while (!__atomic_compare_exchange_n(&M->DevLockOwner, &Expected, Me, CSM_TRUE,
                                      __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
    Expected = 0u;
    while (__atomic_load_n(&M->DevLockOwner, __ATOMIC_RELAXED) != 0u) {
      if (Me == 1u && M->Host.BspService) {
        M->Host.BspService(M->Host.Ctx);
      }
#if defined(__aarch64__) || defined(_M_ARM64)
      __asm__ volatile ("yield");
#endif
    }
  }
  M->DevLockDepth = 1u;
}

static inline void CsmDevUnlock(CSM_MACHINE *M) {
  if (!M || M->NumVcpus <= 1u) {
    return;
  }
  if (--M->DevLockDepth == 0u) {
    __atomic_store_n(&M->DevLockOwner, 0u, __ATOMIC_RELEASE);
  }
}

// ---------------------------------------------------------------------------
// Cross-Module API Prototypes
// ---------------------------------------------------------------------------

// Logging helper
void CsmLogMsg(CSM_MACHINE *M, const char *Fmt, ...);

// --- Module A: MMU, Segmentation, Exceptions, Interrupts, MSRs (AuroraCsmMmu.c) ---
void     CsmCpuReset(CSM_MACHINE *M);
void     CsmCpuUpdateMode(CSM_CPU_STATE *Cpu);
void     CsmTlbFlushAll(CSM_CPU_STATE *Cpu);
void     CsmTlbFlushNonGlobal(CSM_CPU_STATE *Cpu);
void     CsmTlbFlushPage(CSM_CPU_STATE *Cpu, CSM_U64 LinearAddr);
void     CsmSmcNotifyWrite(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U32 Len);

CSM_BOOL CsmPhysRead(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U32 Size, void *Out);
CSM_BOOL CsmPhysWrite(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U32 Size, const void *In);
CSM_U8   CsmPhysRead8(CSM_MACHINE *M, CSM_U64 PhysAddr);
CSM_U16  CsmPhysRead16(CSM_MACHINE *M, CSM_U64 PhysAddr);
CSM_U32  CsmPhysRead32(CSM_MACHINE *M, CSM_U64 PhysAddr);
CSM_U64  CsmPhysRead64(CSM_MACHINE *M, CSM_U64 PhysAddr);
void     CsmPhysWrite8(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U8 Val);
void     CsmPhysWrite16(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U16 Val);
void     CsmPhysWrite32(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U32 Val);
void     CsmPhysWrite64(CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U64 Val);

// Linear memory access (checks segmentation/canonical + paging + TLB, latches #PF/#GP on fault)
CSM_BOOL CsmLinearTranslate(CSM_MACHINE *M, CSM_U64 LinearAddr, CSM_BOOL IsWrite,
                            CSM_BOOL IsExec, CSM_BOOL IsUser, CSM_U64 *PhysOut);
CSM_BOOL CsmMemRead(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U64 Offset, CSM_U32 Size, void *Out);
CSM_BOOL CsmMemWrite(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U64 Offset, CSM_U32 Size, const void *In);
CSM_BOOL CsmFetchBytes(CSM_MACHINE *M, CSM_U64 Rip, CSM_U32 Size, CSM_U8 *Out);
CSM_BOOL CsmPush(CSM_MACHINE *M, CSM_U32 Size, CSM_U64 Val);
CSM_BOOL CsmPop(CSM_MACHINE *M, CSM_U32 Size, CSM_U64 *ValOut);

// Exception / Interrupt / Control Transfer / System
void     CsmRaiseException(CSM_MACHINE *M, CSM_U8 Vector, CSM_BOOL HasCode, CSM_U32 Code);
void     CsmRaisePageFault(CSM_MACHINE *M, CSM_U64 Cr2, CSM_U32 ErrorCode);
void     CsmDeliverPendingException(CSM_MACHINE *M);
CSM_BOOL CsmDeliverExternalInterrupt(CSM_MACHINE *M, CSM_U8 Vector);
CSM_BOOL CsmDeliverSoftwareInt(CSM_MACHINE *M, CSM_U8 Vector, CSM_U64 NextRip);
CSM_BOOL CsmDoIret(CSM_MACHINE *M, CSM_U32 OpSize);
CSM_BOOL CsmCheckIoPerm(CSM_MACHINE *M, CSM_U16 Port, CSM_U32 Size);
CSM_BOOL CsmLoadSegment(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U16 Selector);
CSM_BOOL CsmFarJump(CSM_MACHINE *M, CSM_U16 Selector, CSM_U64 Offset, CSM_U32 OpSize);
CSM_BOOL CsmFarCall(CSM_MACHINE *M, CSM_U16 Selector, CSM_U64 Offset, CSM_U32 OpSize, CSM_U64 NextRip);
CSM_BOOL CsmFarRet(CSM_MACHINE *M, CSM_U32 OpSize, CSM_U16 Imm16);
CSM_BOOL CsmDoSyscall(CSM_MACHINE *M, CSM_U64 NextRip);
CSM_BOOL CsmDoSysret(CSM_MACHINE *M, CSM_BOOL Is64);
CSM_BOOL CsmDoSysenter(CSM_MACHINE *M);
CSM_BOOL CsmDoSysexit(CSM_MACHINE *M, CSM_BOOL Is64);
CSM_BOOL CsmLoadTr(CSM_MACHINE *M, CSM_U16 Selector);
CSM_BOOL CsmLoadLdt(CSM_MACHINE *M, CSM_U16 Selector);
CSM_U64  CsmReadMsr(CSM_MACHINE *M, CSM_U32 Msr, CSM_BOOL *Ok);
CSM_BOOL CsmWriteMsr(CSM_MACHINE *M, CSM_U32 Msr, CSM_U64 Val);
void     CsmCpuid(CSM_MACHINE *M, CSM_U32 Leaf, CSM_U32 SubLeaf,
                  CSM_U32 *Eax, CSM_U32 *Ebx, CSM_U32 *Ecx, CSM_U32 *Edx);
CSM_U64  CsmReadTsc(CSM_MACHINE *M);

// --- Module B: x86/x86_64 Instruction Executor & SSE/x87 (AuroraCsmCpu.c, AuroraCsmSseFpu.c) ---
CSM_BOOL CsmCpuStepOne(CSM_MACHINE *M);
CSM_BOOL CsmExecX87(CSM_MACHINE *M, CSM_U8 Opcode, CSM_U64 StartRip, CSM_U64 *CurRip,
                    X86_SEG_ID SegOvr, CSM_U32 AddrSize, CSM_U8 Rex);
CSM_BOOL CsmExecSse(CSM_MACHINE *M, CSM_U8 Prefix66F2F3, CSM_U8 Op2, CSM_U8 Op3,
                    CSM_U64 StartRip, CSM_U64 *CurRip, X86_SEG_ID SegOvr,
                    CSM_U32 AddrSize, CSM_U8 Rex);
CSM_BOOL CsmExecFxsave(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U64 EffAddr, CSM_BOOL Is64);
CSM_BOOL CsmExecFxrstor(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U64 EffAddr, CSM_BOOL Is64);

// --- Module C: AArch64 Hardware-TSO JIT (AuroraCsmJitA64.c) ---
CSM_BOOL CsmJitInit(CSM_MACHINE *M, CSM_SIZE CodeCacheBytes);
CSM_BOOL CsmJitInitForVcpu(CSM_MACHINE *M, CSM_U32 VcpuId, CSM_SIZE CodeCacheBytes);
void     CsmJitDestroy(CSM_MACHINE *M);
void     CsmJitDestroyForVcpu(CSM_MACHINE *M, CSM_U32 VcpuId);
void     CsmJitInvalidateAll(CSM_MACHINE *M);
void     CsmJitInvalidatePage(CSM_MACHINE *M, CSM_U64 PhysPage);
CSM_U32  CsmJitRunBurst(CSM_MACHINE *M, CSM_U32 MaxInsns);
CSM_BOOL CsmJitHwMmuFindBail(const CSM_JIT_CTX *Ctx, CSM_U64 FaultPc, CSM_U64 *BailPcOut);

// --- Module C2: Bare-Metal EL1 4 KiB Hardware MMU Shadow Paging (AuroraCsmHwMmu.c) ---
static inline CSM_BOOL CsmPhysToCodeBit(const CSM_MACHINE *M, CSM_U64 PhysAddr, CSM_U64 *BitOut) {
  if (!M->CodePageBmp || M->CodePageCount == 0) {
    return CSM_FALSE;
  }
  if (PhysAddr < M->LowRamSize) {
    CSM_U64 Idx = PhysAddr >> 12;
    if (Idx < M->CodePageCount) {
      *BitOut = Idx;
      return CSM_TRUE;
    }
    return CSM_FALSE;
  }
  if (PhysAddr >= CSM_GPA_HIGH_RAM_BASE &&
      (PhysAddr - CSM_GPA_HIGH_RAM_BASE) < M->HighRamSize) {
    CSM_U64 Idx;
    if (M->CodePageCount >= ((CSM_GPA_HIGH_RAM_BASE + M->HighRamSize) >> 12)) {
      Idx = PhysAddr >> 12;
    } else {
      Idx = (M->LowRamSize + (PhysAddr - CSM_GPA_HIGH_RAM_BASE)) >> 12;
    }
    if (Idx < M->CodePageCount) {
      *BitOut = Idx;
      return CSM_TRUE;
    }
  }
  return CSM_FALSE;
}

static inline CSM_BOOL CsmIsCodePage(const CSM_MACHINE *M, CSM_U64 PhysPage) {
  CSM_U64 Bit;
  if (!CsmPhysToCodeBit(M, PhysPage, &Bit)) {
    return CSM_FALSE;
  }
  return (__atomic_load_n(&M->CodePageBmp[Bit >> 3], __ATOMIC_ACQUIRE) &
          (CSM_U8)(1u << (Bit & 7u))) != 0;
}

// Returns direct pointer into M->Ram if the entire 4 KiB page at PhysPage
// is backed by plain writable RAM (not VGA, VgaRom, BiosRom, or MMIO).
static inline CSM_U8 *CsmPhysGetRamPagePtr(const CSM_MACHINE *M, CSM_U64 PhysPage) {
  if (!M->Ram) {
    return NULL;
  }
  if (PhysPage < CSM_GPA_VGA_MEM_BASE) {
    if (PhysPage + 4096ULL <= M->LowRamSize) {
      return M->Ram + PhysPage;
    }
    return NULL;
  }
  if (PhysPage < (CSM_GPA_VGAROM_BASE + CSM_GPA_VGAROM_SIZE)) {
    return NULL;
  }
  if (PhysPage < CSM_GPA_BIOS_BASE) {
    if (PhysPage + 4096ULL <= M->LowRamSize) {
      return M->Ram + PhysPage;
    }
    return NULL;
  }
  if (PhysPage < (CSM_GPA_BIOS_BASE + CSM_GPA_BIOS_SIZE)) {
    return NULL;
  }
  if (PhysPage < M->LowRamSize) {
    if (PhysPage + 4096ULL <= M->LowRamSize) {
      return M->Ram + PhysPage;
    }
    return NULL;
  }
  if (PhysPage >= CSM_GPA_HIGH_RAM_BASE) {
    CSM_U64 HighOff = PhysPage - CSM_GPA_HIGH_RAM_BASE;
    if (HighOff < M->HighRamSize && (M->HighRamSize - HighOff) >= 4096ULL) {
      return M->Ram + M->LowRamSize + HighOff;
    }
  }
  return NULL;
}

CSM_SIZE CsmHwMmuRequiredArenaBytes(void);
CSM_BOOL CsmHwMmuInitForVcpu(CSM_MACHINE *M, CSM_U32 VcpuId, CSM_U64 **ExTableOut, CSM_U32 *ExCapOut);
void     CsmHwMmuDestroyForVcpu(CSM_MACHINE *M, CSM_U32 VcpuId);
void     CsmHwMmuPrepareRun(CSM_MACHINE *M, CSM_CPU_STATE *Cpu, CSM_BOOL Cpl3);
void     CsmHwMmuFlushAll(CSM_CPU_STATE *Cpu);
void     CsmHwMmuFlushNonGlobal(CSM_CPU_STATE *Cpu);
void     CsmHwMmuFlushPage(CSM_CPU_STATE *Cpu, CSM_U64 LinearAddr);
void     CsmHwMmuOnMarkCodePage(CSM_CPU_STATE *Cpu, CSM_U64 PhysPage);
void     CsmHwMmuGetStats(const CSM_CPU_STATE *Cpu, CSM_U64 *Fills4K, CSM_U64 *Fills2M, CSM_U64 *Bails, CSM_U64 *Cr3s);

// --- Module D: Virtual PC Devices, Storage & ACPI (AuroraCsmDevices.c, Storage.c, Acpi.c) ---
void     CsmDevicesInit(CSM_MACHINE *M);
void     CsmDevicesTick(CSM_MACHINE *M, CSM_U64 NowNs);
void     CsmLapicTickVcpu(CSM_MACHINE *M, CSM_U32 VcpuId, CSM_U64 NowNs);
CSM_S32  CsmInterruptPollVcpu(CSM_MACHINE *M, CSM_U32 VcpuId);
void     CsmDevicesProcessInput(CSM_MACHINE *M, const CSM_INPUT_EVENT *Ev);
void     CsmIrqSet(CSM_MACHINE *M, CSM_U8 Irq, CSM_BOOL Level);
void     CsmIrqSetSource(CSM_MACHINE *M, CSM_U8 Irq, CSM_U8 SrcId, CSM_BOOL Level);
void     CsmIrqPulse(CSM_MACHINE *M, CSM_U8 Irq);
void     CsmMakeNetBusOps(CSM_MACHINE *M, CSM_NET_BUS_OPS *Out);
void     CsmMakeAuBusOps(CSM_MACHINE *M, CSM_U8 IrqSrcId, CSM_AU_BUS_OPS *Out);
CSM_S32  CsmInterruptPoll(CSM_MACHINE *M);
CSM_U32  CsmIoRead(CSM_MACHINE *M, CSM_U16 Port, CSM_U32 Size);
void     CsmIoWrite(CSM_MACHINE *M, CSM_U16 Port, CSM_U32 Size, CSM_U32 Val);
CSM_U64  CsmLapicRead(CSM_MACHINE *M, CSM_U32 Off);
void     CsmLapicWrite(CSM_MACHINE *M, CSM_U32 Off, CSM_U32 Val);
CSM_U32  CsmIoApicRead(CSM_MACHINE *M, CSM_U32 Off);
void     CsmIoApicWrite(CSM_MACHINE *M, CSM_U32 Off, CSM_U32 Val);
CSM_U64  CsmHpetRead(CSM_MACHINE *M, CSM_U32 Off, CSM_U32 Size);
void     CsmHpetWrite(CSM_MACHINE *M, CSM_U32 Off, CSM_U32 Size, CSM_U64 Val);
void     CsmVgaPresentIfDirty(CSM_MACHINE *M);
void     CsmVgaSetMode(CSM_MACHINE *M, CSM_U32 Width, CSM_U32 Height, CSM_U32 Bpp, CSM_BOOL Vbe);
CSM_U8   CsmVgaPlanarRead(CSM_MACHINE *M, CSM_U32 Offset);
void     CsmVgaPlanarWrite(CSM_MACHINE *M, CSM_U32 Offset, CSM_U8 Val);

// Storage (AHCI + IDE/ATAPI)
void     CsmStorageInit(CSM_MACHINE *M);
CSM_U32  CsmAhciRead(CSM_MACHINE *M, CSM_U32 Off);
void     CsmAhciWrite(CSM_MACHINE *M, CSM_U32 Off, CSM_U32 Val);
void     CsmAhciTick(CSM_MACHINE *M, CSM_U64 NowNs);
CSM_U32  CsmIdeIoRead(CSM_MACHINE *M, CSM_U16 Port, CSM_U32 Size);
void     CsmIdeIoWrite(CSM_MACHINE *M, CSM_U16 Port, CSM_U32 Size, CSM_U32 Val);
CSM_U32  CsmIdeBmRead(CSM_MACHINE *M, CSM_U16 Off, CSM_U32 Size);
void     CsmIdeBmWrite(CSM_MACHINE *M, CSM_U16 Off, CSM_U32 Size, CSM_U32 Val);

// ACPI 2.0 + SMBIOS
void     CsmAcpiBuildTables(CSM_MACHINE *M);

// --- Module E: Legacy BIOS CSM & x86_64/IA32 UEFI Runtime (AuroraCsmBios.c, AuroraCsmUefi.c) ---
CSM_BOOL CsmBiosInit(CSM_MACHINE *M);
CSM_BOOL CsmBiosPrepareBoot(CSM_MACHINE *M);
CSM_BOOL CsmBiosPreparePxeBoot(CSM_MACHINE *M, const CSM_U8 *NbpBuf, CSM_U32 NbpLen);
void     CsmBiosHypercall(CSM_MACHINE *M, CSM_U32 ServiceId);

CSM_BOOL CsmUefiDetectBootable(CSM_MACHINE *M, CSM_BOOL *HasX64, CSM_BOOL *HasIa32);
CSM_BOOL CsmUefiPrepareBoot(CSM_MACHINE *M, CSM_BOOL Boot64Bit);
CSM_BOOL CsmUefiPrepareBootFromBuffer(CSM_MACHINE *M, const CSM_U8 *PeBuf, CSM_U32 PeLen,
                                      CSM_BOOL Boot64Bit, const char *BootPath);
void     CsmUefiHypercall(CSM_MACHINE *M, CSM_U32 ServiceId);

// --- Top-Level Machine Lifecycle (AuroraCsmCore.c) ---
CSM_BOOL CsmMachineInit(CSM_MACHINE *M, const CSM_HOST_OPS *HostOps,
                        CSM_U8 *RamBuf, CSM_U64 RamSize,
                        CSM_U8 *VramBuf, CSM_U8 *ScratchBuf, CSM_SIZE ScratchSize,
                        CSM_BOOT_MODE BootMode, CSM_BOOL EnableTso, CSM_BOOL EnableJit);
void     CsmMachineDestroy(CSM_MACHINE *M);
CSM_EXIT_REASON CsmMachineRun(CSM_MACHINE *M);
void     CsmRunApWorker(CSM_MACHINE *M, CSM_U32 VcpuId);
CSM_U64  CsmTotalInsnCount(CSM_MACHINE *M);

#endif  // AURORA_CSM_MACHINE_H_
