/** @file
  Aurora CSM - Virtual PC Chipset, Interrupt Controllers, Timers, PCI, PS/2,
  UART, ACPI PM, and VGA / Bochs VBE Display.

  Implements standard PC/AT + i440FX/PIIX3/PIIX4/ICH9 hardware tailored for
  Microsoft Windows 7 SP1 x64 & x86 inbox drivers (hal.dll, acpi.sys, pci.sys,
  vgapnp.sys, i8042prt.sys, kbdclass.sys, mouclass.sys).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AuroraCsmMachine.h"

// ---------------------------------------------------------------------------
// Static Fallbacks & Time Helper
// ---------------------------------------------------------------------------

// Fallback XRGB8888 render buffer for 640x400 VGA text mode (and small VBE)
#define CSM_VGA_FALLBACK_W       640u
#define CSM_VGA_FALLBACK_H       400u
#define CSM_VGA_FALLBACK_PIXELS  (CSM_VGA_FALLBACK_W * CSM_VGA_FALLBACK_H)

static CSM_U32  sVgaFallbackFb[CSM_VGA_FALLBACK_PIXELS];
static CSM_U64  sSimNowNs = 0;

static CSM_U64
GetNowNs (
  CSM_MACHINE  *M
  )
{
  if (M && M->Host.GetTicksNs) {
    return M->Host.GetTicksNs (M->Host.Ctx);
  }
  return sSimNowNs;
}

static inline CSM_U64
ScaleNsByHz (
  CSM_U64  ElapsedNs,
  CSM_U64  FreqHz
  )
{
  CSM_U64  Sec = ElapsedNs / 1000000000ULL;
  CSM_U64  Rem = ElapsedNs % 1000000000ULL;
  return Sec * FreqHz + (Rem * FreqHz) / 1000000000ULL;
}

// ---------------------------------------------------------------------------
// Forward Declarations
// ---------------------------------------------------------------------------

static void LapicSetIrrVcpu (CSM_MACHINE *M, CSM_U32 VcpuId, CSM_U8 Vec, CSM_BOOL IsLevel);
static void IoApicEoiBroadcast (CSM_MACHINE *M, CSM_U8 Vec);
static void IoApicSetLine (CSM_MACHINE *M, CSM_U8 Gsi, CSM_BOOL Level);
static void PicSetIrq (CSM_MACHINE *M, CSM_U8 Irq, CSM_BOOL Level);

// ---------------------------------------------------------------------------
// Dual 8259A PIC (0x20-0x21, 0xA0-0xA1, 0x4D0-0x4D1 ELCR)
// ---------------------------------------------------------------------------

static CSM_S32
PicFindHighestBit (
  CSM_U8  Mask
  )
{
  CSM_S32  I;

  for (I = 0; I < 8; I++) {
    if (Mask & (1u << I)) {
      return I;
    }
  }
  return -1;
}

static CSM_S32
PicChipPendingIrq (
  const CSM_PIC_CHIP  *C
  )
{
  CSM_U8   Pending;
  CSM_S32  Irq;
  CSM_S32  TopIsr;

  Pending = (CSM_U8)(C->Irr & (CSM_U8)(~C->Imr));
  if (Pending == 0) {
    return -1;
  }

  Irq = PicFindHighestBit (Pending);
  if (C->Isr != 0 && !C->SpecialMask) {
    TopIsr = PicFindHighestBit (C->Isr);
    if (Irq >= TopIsr) {
      return -1;
    }
  }
  return Irq;
}

static void
PicUpdateCascade (
  CSM_MACHINE  *M
  )
{
  if (PicChipPendingIrq (&M->Pic.Slave) >= 0) {
    M->Pic.Master.Irr |= (1u << 2);
  } else {
    M->Pic.Master.Irr &= (CSM_U8)(~(1u << 2));
  }
}

static void
PicRelatchLevel (
  CSM_MACHINE   *M,
  CSM_PIC_CHIP  *C,
  CSM_U8        BaseIrq
  )
{
  CSM_U8  LineByte;

  LineByte = (BaseIrq == 0)
             ? (CSM_U8)(M->Pic.LineState & 0xFFu)
             : (CSM_U8)((M->Pic.LineState >> 8) & 0xFFu);
  C->Irr |= (CSM_U8)(LineByte & C->Elcr);
}

static void
PicSetIrq (
  CSM_MACHINE  *M,
  CSM_U8       Irq,
  CSM_BOOL     Level
  )
{
  CSM_PIC_CHIP  *C;
  CSM_U8        Bit;
  CSM_BOOL      Prev;
  CSM_BOOL      IsLevel;

  if (Irq >= 16u) {
    return;
  }

  Prev = (M->Pic.LineState & (1u << Irq)) != 0;
  if (Level) {
    M->Pic.LineState |= (CSM_U16)(1u << Irq);
  } else {
    M->Pic.LineState &= (CSM_U16)(~(1u << Irq));
  }

  C       = (Irq < 8u) ? &M->Pic.Master : &M->Pic.Slave;
  Bit     = (CSM_U8)(1u << (Irq & 7u));
  IsLevel = (C->Elcr & Bit) != 0;

  if (IsLevel) {
    if (Level) {
      C->Irr |= Bit;
    } else {
      C->Irr &= (CSM_U8)(~Bit);
    }
  } else {
    if (Level && !Prev) {
      C->Irr |= Bit;
    }
  }

  PicUpdateCascade (M);
}

static CSM_S32
PicAcknowledge (
  CSM_MACHINE  *M
  )
{
  CSM_S32  Irq;
  CSM_S32  SIrq;

  PicUpdateCascade (M);
  Irq = PicChipPendingIrq (&M->Pic.Master);
  if (Irq < 0) {
    return -1;
  }

  if (Irq == 2) {
    SIrq = PicChipPendingIrq (&M->Pic.Slave);
    if (SIrq < 0) {
      M->Pic.Master.Irr &= (CSM_U8)(~(1u << 2));
      return -1;
    }
    M->Pic.Slave.Irr &= (CSM_U8)(~(1u << SIrq));
    if (!M->Pic.Slave.AutoEoi) {
      M->Pic.Slave.Isr |= (CSM_U8)(1u << SIrq);
    }
    if (!M->Pic.Master.AutoEoi) {
      M->Pic.Master.Isr |= (1u << 2);
    }
    PicUpdateCascade (M);
    return (CSM_S32)(M->Pic.Slave.VectorOffset + (CSM_U8)SIrq);
  }

  M->Pic.Master.Irr &= (CSM_U8)(~(1u << Irq));
  if (!M->Pic.Master.AutoEoi) {
    M->Pic.Master.Isr |= (CSM_U8)(1u << Irq);
  }
  return (CSM_S32)(M->Pic.Master.VectorOffset + (CSM_U8)Irq);
}

static CSM_U8
PicIoRead (
  CSM_MACHINE  *M,
  CSM_BOOL     IsSlave,
  CSM_BOOL     IsData
  )
{
  CSM_PIC_CHIP  *C = IsSlave ? &M->Pic.Slave : &M->Pic.Master;

  if (IsData) {
    return C->Imr;
  }
  return C->ReadIsr ? C->Isr : C->Irr;
}

static void
PicIoWrite (
  CSM_MACHINE  *M,
  CSM_BOOL     IsSlave,
  CSM_BOOL     IsData,
  CSM_U8       Val
  )
{
  CSM_PIC_CHIP  *C      = IsSlave ? &M->Pic.Slave : &M->Pic.Master;
  CSM_U8        BaseIrq = IsSlave ? 8u : 0u;

  if (!IsData) {
    if (Val & 0x10u) {
      // ICW1
      C->Icw[0]      = Val;
      C->IcwStep     = 1;
      C->Imr         = 0;
      C->Isr         = 0;
      C->Irr         = 0;
      C->ReadIsr     = 0;
      C->AutoEoi     = 0;
      C->SpecialMask = 0;
    } else if ((Val & 0x18u) == 0x00u) {
      // OCW2 (EOI commands)
      CSM_U8  Cmd = (CSM_U8)((Val >> 5) & 0x07u);
      if (Cmd == 1u || Cmd == 5u) {
        // Non-specific EOI
        CSM_S32  Top = PicFindHighestBit (C->Isr);
        if (Top >= 0) {
          C->Isr &= (CSM_U8)(~(1u << Top));
        }
      } else if (Cmd == 3u || Cmd == 7u) {
        // Specific EOI
        C->Isr &= (CSM_U8)(~(1u << (Val & 7u)));
      }
      PicRelatchLevel (M, C, BaseIrq);
      PicUpdateCascade (M);
    } else if ((Val & 0x18u) == 0x08u) {
      // OCW3
      if (Val & 0x02u) {
        C->ReadIsr = (Val & 0x01u) ? 1u : 0u;
      }
      if (Val & 0x40u) {
        C->SpecialMask = (Val & 0x20u) ? 1u : 0u;
      }
    }
    return;
  }

  // Data port (0x21 / 0xA1)
  if (C->IcwStep == 1u) {
    // ICW2: Vector offset
    C->Icw[1]       = Val;
    C->VectorOffset = (CSM_U8)(Val & 0xF8u);
    if (C->Icw[0] & 0x02u) {
      C->IcwStep = (C->Icw[0] & 0x01u) ? 3u : 0u;
    } else {
      C->IcwStep = 2u;
    }
  } else if (C->IcwStep == 2u) {
    // ICW3: Cascade wiring
    C->Icw[2]  = Val;
    C->IcwStep = (C->Icw[0] & 0x01u) ? 3u : 0u;
  } else if (C->IcwStep == 3u) {
    // ICW4: Modes
    C->Icw[3]  = Val;
    C->AutoEoi = (Val & 0x02u) ? 1u : 0u;
    C->IcwStep = 0;
  } else {
    // OCW1: IMR
    C->Imr = Val;
    PicUpdateCascade (M);
  }
}

// ---------------------------------------------------------------------------
// I/O APIC (0xFEC00000: IOREGSEL 0x00, IOWIN 0x10)
// ---------------------------------------------------------------------------

static void
IoApicDeliverToTargets (
  CSM_MACHINE  *M,
  CSM_U64      Ent,
  CSM_U8       Vec,
  CSM_BOOL     IsLevel
  )
{
  CSM_U32   N         = (M->NumVcpus >= 1u && M->NumVcpus <= CSM_MAX_VCPUS) ? M->NumVcpus : 1u;
  CSM_BOOL  Logical   = ((Ent >> 11) & 1ULL) != 0;
  CSM_U32   DelivMode = (CSM_U32)((Ent >> 8) & 0x07u);
  CSM_U8    Dest      = (CSM_U8)((Ent >> 56) & 0xFFu);
  CSM_BOOL  Delivered = CSM_FALSE;

  if (N == 1u) {
    LapicSetIrrVcpu (M, 0u, Vec, IsLevel);
    return;
  }

  for (CSM_U32 Id = 0; Id < N; Id++) {
    CSM_LAPIC_STATE  *L = CsmVcpuLapic (M, Id);
    if (Id > 0u) {
      CSM_AP_VCPU *Ap = CsmGetApVcpu (M, Id);
      if (!Ap || __atomic_load_n (&Ap->State, __ATOMIC_ACQUIRE) != CSM_AP_RUNNING) {
        continue;
      }
    }
    CSM_BOOL Match;
    if (!Logical) {
      CSM_U8 ApicId = (CSM_U8)((L->Id >> 24) & 0xFFu);
      Match = (Dest == ApicId || Dest == 0xFFu);
    } else {
      CSM_U8 Ldr = (CSM_U8)((L->Ldr >> 24) & 0xFFu);
      Match = ((Dest & Ldr) != 0 || Dest == 0xFFu);
    }
    if (Match) {
      LapicSetIrrVcpu (M, Id, Vec, IsLevel);
      Delivered = CSM_TRUE;
      if (DelivMode == 1u) {
        break;
      }
    }
  }
  if (!Delivered) {
    LapicSetIrrVcpu (M, 0u, Vec, IsLevel);
  }
}

static void
IoApicServiceGsi (
  CSM_MACHINE  *M,
  CSM_U8       Gsi,
  CSM_BOOL     RisingEdge
  )
{
  CSM_U64   Ent;
  CSM_U8    Vec;
  CSM_U32   DelivMode;
  CSM_BOOL  IsLevel;
  CSM_BOOL  LineHigh;

  if (Gsi >= 24u) {
    return;
  }

  Ent = M->IoApic.Redir[Gsi];
  if (Ent & (1ULL << 16)) {
    return;  // Masked
  }

  DelivMode = (CSM_U32)((Ent >> 8) & 0x07u);
  if (DelivMode != 0u && DelivMode != 1u) {
    return;  // Only Fixed (0) and Lowest Priority (1) deliver to LAPIC IRR
  }

  Vec = (CSM_U8)(Ent & 0xFFu);
  if (Vec < 0x10u) {
    return;
  }

  IsLevel  = (Ent & (1ULL << 15)) != 0;
  LineHigh = (M->IoApic.LineState & (1u << Gsi)) != 0;

  if (IsLevel) {
    if (LineHigh && (M->IoApic.RemoteIrr & (1u << Gsi)) == 0) {
      M->IoApic.RemoteIrr  |= (1u << Gsi);
      M->IoApic.Redir[Gsi] |= (1ULL << 14);  // Set Remote IRR
      IoApicDeliverToTargets (M, Ent, Vec, CSM_TRUE);
    }
  } else {
    if (RisingEdge) {
      IoApicDeliverToTargets (M, Ent, Vec, CSM_FALSE);
    }
  }
}

static void
IoApicSetLine (
  CSM_MACHINE  *M,
  CSM_U8       Gsi,
  CSM_BOOL     Level
  )
{
  CSM_BOOL  Prev;

  if (Gsi >= 24u) {
    return;
  }

  Prev = (M->IoApic.LineState & (1u << Gsi)) != 0;
  if (Level) {
    M->IoApic.LineState |= (1u << Gsi);
  } else {
    M->IoApic.LineState &= ~(1u << Gsi);
  }

  IoApicServiceGsi (M, Gsi, (Level && !Prev));
}

static void
IoApicEoiBroadcast (
  CSM_MACHINE  *M,
  CSM_U8       Vec
  )
{
  CSM_U8  Gsi;

  for (Gsi = 0; Gsi < 24u; Gsi++) {
    CSM_U64  Ent = M->IoApic.Redir[Gsi];
    if ((Ent & 0xFFu) == Vec &&
        (Ent & (1ULL << 15)) != 0 &&
        (M->IoApic.RemoteIrr & (1u << Gsi)) != 0)
    {
      M->IoApic.RemoteIrr  &= ~(1u << Gsi);
      M->IoApic.Redir[Gsi] &= ~(1ULL << 14);
      IoApicServiceGsi (M, Gsi, CSM_FALSE);
    }
  }
}

CSM_U32
CsmIoApicRead (
  CSM_MACHINE  *M,
  CSM_U32      Off
  )
{
  CSM_U32  Sel;

  if (!M) {
    return 0;
  }

  if (Off == 0x00u) {
    return M->IoApic.RegSel;
  }
  if (Off != 0x10u) {
    return 0;
  }

  Sel = M->IoApic.RegSel;
  if (Sel == 0x00u) {
    return M->IoApic.Id;
  }
  if (Sel == 0x01u) {
    return 0x00170011u;  // 24 entries (max redir 23 = 0x17), version 0x11
  }
  if (Sel == 0x02u) {
    return 0x00000000u;  // Arbitration ID
  }
  if (Sel >= 0x10u && Sel < 0x40u) {
    CSM_U32  Idx = (Sel - 0x10u) >> 1;
    if (Sel & 1u) {
      return (CSM_U32)(M->IoApic.Redir[Idx] >> 32);
    }
    return (CSM_U32)(M->IoApic.Redir[Idx] & 0xFFFFFFFFULL);
  }
  return 0;
}

void
CsmIoApicWrite (
  CSM_MACHINE  *M,
  CSM_U32      Off,
  CSM_U32      Val
  )
{
  CSM_U32  Sel;

  if (!M) {
    return;
  }

  if (Off == 0x00u) {
    M->IoApic.RegSel = Val & 0xFFu;
    return;
  }
  if (Off == 0x40u) {
    // IOAPIC EOI register
    IoApicEoiBroadcast (M, (CSM_U8)(Val & 0xFFu));
    return;
  }
  if (Off != 0x10u) {
    return;
  }

  Sel = M->IoApic.RegSel;
  if (Sel == 0x00u) {
    M->IoApic.Id = Val & 0x0F000000u;
    return;
  }
  if (Sel >= 0x10u && Sel < 0x40u) {
    CSM_U32  Idx = (Sel - 0x10u) >> 1;
    if (Sel & 1u) {
      M->IoApic.Redir[Idx] = (M->IoApic.Redir[Idx] & 0x00000000FFFFFFFFULL) |
                             ((CSM_U64)(Val & 0xFF000000u) << 32);
    } else {
      CSM_U32  RoRemoteIrr;
      // Preserve read-only RemoteIRR bit (14) if still level-triggered; clear if switched to edge
      if ((Val & (1u << 15)) == 0) {
        M->IoApic.RemoteIrr &= ~(1u << Idx);
        RoRemoteIrr          = 0;
      } else {
        RoRemoteIrr = (CSM_U32)(M->IoApic.Redir[Idx] & (1ULL << 14));
      }
      // Mask off RO bits 12 (DeliveryStatus) and 14 (RemoteIRR) from guest write
      Val &= ~((1u << 12) | (1u << 14));
      M->IoApic.Redir[Idx] = (M->IoApic.Redir[Idx] & 0xFFFFFFFF00000000ULL) |
                             (CSM_U64)(Val | RoRemoteIrr);
      // If unmasked & level-triggered & line is currently asserted, deliver immediately
      IoApicServiceGsi (M, (CSM_U8)Idx, CSM_FALSE);
    }
  }
}

// ---------------------------------------------------------------------------
// Local APIC (0xFEE00000)
// ---------------------------------------------------------------------------

static CSM_U32
LapicTimerDivisor (
  CSM_U32  Dcr
  )
{
  CSM_U32  Code = ((Dcr & 0x08u) >> 1) | (Dcr & 0x03u);
  switch (Code) {
    case 0: return 2u;
    case 1: return 4u;
    case 2: return 8u;
    case 3: return 16u;
    case 4: return 32u;
    case 5: return 64u;
    case 6: return 128u;
    case 7: return 1u;
    default: return 1u;
  }
}

static CSM_S32
LapicHighestBit256 (
  const CSM_U32  Bits[8]
  )
{
  CSM_S32  W;
  CSM_S32  B;

  for (W = 7; W >= 0; W--) {
    CSM_U32 Word = __atomic_load_n (&Bits[W], __ATOMIC_ACQUIRE);
    if (Word != 0) {
      for (B = 31; B >= 0; B--) {
        if (Word & (1u << (CSM_U32)B)) {
          return W * 32 + B;
        }
      }
    }
  }
  return -1;
}

static inline void
LapicSyncIrrMaxVcpu (
  CSM_MACHINE  *M,
  CSM_U32      VcpuId
  )
{
  CSM_CPU_STATE    *Cpu = CsmVcpuCpu (M, VcpuId);
  CSM_LAPIC_STATE  *L   = CsmVcpuLapic (M, VcpuId);
  CSM_S32          Top  = LapicHighestBit256 (L->Irr);

  __atomic_store_n (&Cpu->LapicIrrMaxVec, (Top > 0) ? (CSM_U32)Top : 0u, __ATOMIC_RELEASE);
}

static void
LapicSetIrrVcpu (
  CSM_MACHINE  *M,
  CSM_U32      VcpuId,
  CSM_U8       Vec,
  CSM_BOOL     IsLevel
  )
{
  CSM_U32          W   = (CSM_U32)Vec >> 5;
  CSM_U32          Bit = 1u << ((CSM_U32)Vec & 31u);
  CSM_LAPIC_STATE  *L  = CsmVcpuLapic (M, VcpuId);

  if (Vec < 0x10u) {
    return;
  }

  if (IsLevel) {
    __atomic_fetch_or (&L->Tmr[W], Bit, __ATOMIC_RELEASE);
  } else {
    __atomic_fetch_and (&L->Tmr[W], ~Bit, __ATOMIC_RELEASE);
  }
  __atomic_fetch_or (&L->Irr[W], Bit, __ATOMIC_RELEASE);
  LapicSyncIrrMaxVcpu (M, VcpuId);
  __atomic_store_n (&CsmVcpuCpu (M, VcpuId)->IrqCheckPending, 1u, __ATOMIC_RELEASE);
  CsmWakeEvent ();
}

static CSM_U32
LapicEffectiveTprVcpu (
  CSM_MACHINE  *M,
  CSM_U32      VcpuId
  )
{
  CSM_CPU_STATE    *Cpu = CsmVcpuCpu (M, VcpuId);
  CSM_LAPIC_STATE  *L   = CsmVcpuLapic (M, VcpuId);
  return (CSM_U32)(((Cpu->Cr8 & 0x0Fu) << 4) | (L->Tpr & 0x0Fu));
}

static CSM_U32
LapicComputePprVcpu (
  CSM_MACHINE  *M,
  CSM_U32      VcpuId
  )
{
  CSM_LAPIC_STATE  *L      = CsmVcpuLapic (M, VcpuId);
  CSM_U32          Tpr     = LapicEffectiveTprVcpu (M, VcpuId);
  CSM_S32          TopIsr  = LapicHighestBit256 (L->Isr);
  CSM_U32          IsrCls  = (TopIsr >= 0) ? ((CSM_U32)TopIsr & 0xF0u) : 0u;

  if ((Tpr & 0xF0u) >= IsrCls) {
    return Tpr;
  }
  return IsrCls;
}

static CSM_U32
LapicTimerCurrentCountVcpu (
  CSM_MACHINE  *M,
  CSM_U32      VcpuId,
  CSM_U64      NowNs
  )
{
  CSM_LAPIC_STATE  *L = CsmVcpuLapic (M, VcpuId);
  CSM_U64          ElapsedNs;
  CSM_U64          StepNs;
  CSM_U64          RemNs;
  CSM_U32          Mode;

  if (L->TimerInit == 0 || L->TimerPeriodNs == 0) {
    return 0;
  }

  StepNs    = (CSM_U64)LapicTimerDivisor (L->TimerDcr) * 10ULL;
  ElapsedNs = (NowNs >= L->TimerStartNs) ? (NowNs - L->TimerStartNs) : 0ULL;
  Mode      = (L->LvtTimer >> 17) & 0x03u;

  if (Mode == 0u) {
    if (ElapsedNs >= L->TimerPeriodNs) {
      return 0;
    }
    RemNs = L->TimerPeriodNs - ElapsedNs;
    return (CSM_U32)(RemNs / StepNs);
  }
  if (Mode == 1u) {
    RemNs = L->TimerPeriodNs - (ElapsedNs % L->TimerPeriodNs);
    return (CSM_U32)(RemNs / StepNs);
  }
  return 0;
}

void
CsmLapicTickVcpu (
  CSM_MACHINE  *M,
  CSM_U32      VcpuId,
  CSM_U64      NowNs
  )
{
  CSM_LAPIC_STATE  *L = CsmVcpuLapic (M, VcpuId);
  CSM_U32          Mode;
  CSM_U64          Deadline;
  CSM_U8           Vec;
  CSM_BOOL         Masked;

  if (!M || L->TimerInit == 0 || L->TimerPeriodNs == 0) {
    return;
  }

  Deadline = L->TimerStartNs + L->TimerPeriodNs;
  if (NowNs < Deadline) {
    return;
  }

  Mode   = (L->LvtTimer >> 17) & 0x03u;
  Masked = (L->LvtTimer & (1u << 16)) != 0;
  Vec    = (CSM_U8)(L->LvtTimer & 0xFFu);

  if (Mode == 0u) {
    L->TimerPeriodNs = 0;
  } else if (Mode == 1u) {
    CSM_U64  Periods = (NowNs - L->TimerStartNs) / L->TimerPeriodNs;
    L->TimerStartNs += Periods * L->TimerPeriodNs;
  } else {
    return;
  }

  if (!Masked && (L->Svr & 0x100u) != 0 && Vec >= 0x10u) {
    LapicSetIrrVcpu (M, VcpuId, Vec, CSM_FALSE);
  }
}

CSM_U64
CsmLapicRead (
  CSM_MACHINE  *M,
  CSM_U32      Off
  )
{
  CSM_U32          VcpuId;
  CSM_LAPIC_STATE  *L;

  if (!M) {
    return 0;
  }

  VcpuId = CsmGetVcpuId ();
  L      = CsmVcpuLapic (M, VcpuId);
  Off   &= 0xFF0u;

  if (Off >= 0x100u && Off <= 0x170u) {
    return L->Isr[(Off - 0x100u) >> 4];
  }
  if (Off >= 0x180u && Off <= 0x1F0u) {
    return L->Tmr[(Off - 0x180u) >> 4];
  }
  if (Off >= 0x200u && Off <= 0x270u) {
    return __atomic_load_n (&L->Irr[(Off - 0x200u) >> 4], __ATOMIC_ACQUIRE);
  }

  switch (Off) {
    case 0x020: return L->Id;
    case 0x030: return 0x00050014u;
    case 0x080: return LapicEffectiveTprVcpu (M, VcpuId);
    case 0x090: return 0;
    case 0x0A0: return LapicComputePprVcpu (M, VcpuId);
    case 0x0D0: return L->Ldr;
    case 0x0E0: return L->Dfr;
    case 0x0F0: return L->Svr;
    case 0x280: return L->Esr;
    case 0x300: return L->IcrLo & ~(1u << 12);
    case 0x310: return L->IcrHi;
    case 0x320: return L->LvtTimer;
    case 0x330: return L->LvtThermal;
    case 0x340: return L->LvtPerf;
    case 0x350: return L->LvtLint0;
    case 0x360: return L->LvtLint1;
    case 0x370: return L->LvtError;
    case 0x380: return L->TimerInit;
    case 0x390: return LapicTimerCurrentCountVcpu (M, VcpuId, GetNowNs (M));
    case 0x3E0: return L->TimerDcr;
    default:    return 0;
  }
}

void
CsmLapicWrite (
  CSM_MACHINE  *M,
  CSM_U32      Off,
  CSM_U32      Val
  )
{
  CSM_U32          VcpuId;
  CSM_CPU_STATE    *Cpu;
  CSM_LAPIC_STATE  *L;

  if (!M) {
    return;
  }

  VcpuId = CsmGetVcpuId ();
  Cpu    = CsmVcpuCpu (M, VcpuId);
  L      = CsmVcpuLapic (M, VcpuId);
  Off   &= 0xFF0u;

  switch (Off) {
    case 0x020:  // ID
      L->Id = Val & 0xFF000000u;
      break;

    case 0x080:  // TPR (sync with Cpu->Cr8!)
      L->Tpr   = Val & 0xFFu;
      Cpu->Cr8 = (CSM_U64)((Val >> 4) & 0x0Fu);
      __atomic_store_n (&Cpu->IrqCheckPending, 1u, __ATOMIC_RELEASE);
      break;

    case 0x0B0:  // EOI
    {
      CSM_S32  Top = LapicHighestBit256 (L->Isr);
      if (Top >= 0) {
        CSM_U32  W   = (CSM_U32)Top >> 5;
        CSM_U32  Bit = 1u << ((CSM_U32)Top & 31u);
        L->Isr[W] &= ~Bit;
        if (__atomic_load_n (&L->Tmr[W], __ATOMIC_ACQUIRE) & Bit) {
          CsmDevLock (M);
          IoApicEoiBroadcast (M, (CSM_U8)Top);
          CsmDevUnlock (M);
        }
      }
      __atomic_store_n (&Cpu->IrqCheckPending, 1u, __ATOMIC_RELEASE);
      break;
    }

    case 0x0D0:  // LDR
      L->Ldr = Val & 0xFF000000u;
      break;

    case 0x0E0:  // DFR
      L->Dfr = (Val & 0xF0000000u) | 0x0FFFFFFFu;
      break;

    case 0x0F0:  // SVR
    {
      CSM_BOOL  WasEn = (L->Svr & 0x100u) != 0;
      L->Svr = Val & 0x000003FFu;
      if (WasEn && (L->Svr & 0x100u) == 0) {
        L->LvtTimer   |= (1u << 16);
        L->LvtThermal |= (1u << 16);
        L->LvtPerf    |= (1u << 16);
        L->LvtLint0   |= (1u << 16);
        L->LvtLint1   |= (1u << 16);
        L->LvtError   |= (1u << 16);
      } else if ((L->Svr & 0x100u) != 0) {
        __atomic_store_n (&Cpu->IrqCheckPending, 1u, __ATOMIC_RELEASE);
      }
      break;
    }

    case 0x280:  // ESR
      L->Esr = 0;
      break;

    case 0x300:  // ICR_LO (Full SMP IPI Delivery: Self, Broadcast, Physical, Logical, INIT, SIPI, NMI!)
    {
      CSM_U32   Shorthand = (Val >> 18) & 0x03u;
      CSM_U32   DelivMode = (Val >> 8) & 0x07u;
      CSM_BOOL  Logical   = (Val & (1u << 11)) != 0;
      CSM_BOOL  LevelAsrt = (Val & (1u << 14)) != 0;
      CSM_U8    Dest      = (CSM_U8)((L->IcrHi >> 24) & 0xFFu);
      CSM_U8    Vec       = (CSM_U8)(Val & 0xFFu);
      CSM_U32   N         = (M->NumVcpus >= 1u && M->NumVcpus <= CSM_MAX_VCPUS) ? M->NumVcpus : 1u;

      L->IcrLo = Val & ~(1u << 12);

      for (CSM_U32 TId = 0; TId < N; TId++) {
        CSM_BOOL Match = CSM_FALSE;
        if (Shorthand == 1u) {
          Match = (TId == VcpuId);
        } else if (Shorthand == 2u) {
          Match = CSM_TRUE;
        } else if (Shorthand == 3u) {
          Match = (TId != VcpuId);
        } else {
          CSM_LAPIC_STATE *TL = CsmVcpuLapic (M, TId);
          if (!Logical) {
            CSM_U8 TApic = (CSM_U8)((TL->Id >> 24) & 0xFFu);
            Match = (Dest == TApic || Dest == 0xFFu);
          } else {
            CSM_U8 TLdr = (CSM_U8)((TL->Ldr >> 24) & 0xFFu);
            Match = ((Dest & TLdr) != 0 || Dest == 0xFFu);
          }
        }
        if (!Match) {
          continue;
        }

        if ((DelivMode == 0u || DelivMode == 1u) && Vec >= 0x10u) {
          LapicSetIrrVcpu (M, TId, Vec, CSM_FALSE);
        } else if (DelivMode == 4u) {
          if (TId == 0u) {
            __atomic_store_n (&M->BspPendingNmi, 1u, __ATOMIC_RELEASE);
          } else {
            CSM_AP_VCPU *Ap = CsmGetApVcpu (M, TId);
            if (Ap) {
              __atomic_store_n (&Ap->PendingNmi, 1u, __ATOMIC_RELEASE);
            }
          }
          CsmWakeEvent ();
        } else if (DelivMode == 5u && LevelAsrt && TId > 0u) {
          CSM_AP_VCPU *Ap = CsmGetApVcpu (M, TId);
          if (Ap) {
            __atomic_store_n (&Ap->State, CSM_AP_WAIT_SIPI, __ATOMIC_RELEASE);
            CsmWakeEvent ();
          }
        } else if (DelivMode == 6u && TId > 0u) {
          CSM_AP_VCPU *Ap = CsmGetApVcpu (M, TId);
          if (Ap && __atomic_load_n (&Ap->State, __ATOMIC_ACQUIRE) == CSM_AP_WAIT_SIPI) {
            __atomic_store_n (&Ap->SipiVector, (CSM_U32)Vec, __ATOMIC_RELEASE);
            __atomic_store_n (&Ap->State, CSM_AP_RUNNING, __ATOMIC_RELEASE);
            CsmWakeEvent ();
          }
        }
      }
      break;
    }

    case 0x310:  // ICR_HI
      L->IcrHi = Val & 0xFF000000u;
      break;

    case 0x320: L->LvtTimer   = Val; break;
    case 0x330: L->LvtThermal = Val; break;
    case 0x340: L->LvtPerf    = Val; break;
    case 0x350: L->LvtLint0   = Val; break;
    case 0x360: L->LvtLint1   = Val; break;
    case 0x370: L->LvtError   = Val; break;

    case 0x380:  // Timer Initial Count
      L->TimerInit    = Val;
      L->TimerStartNs = GetNowNs (M);
      if (Val == 0) {
        L->TimerPeriodNs = 0;
      } else {
        CSM_U64  StepNs = (CSM_U64)LapicTimerDivisor (L->TimerDcr) * 10ULL;
        L->TimerPeriodNs = (CSM_U64)Val * StepNs;
        if (L->TimerPeriodNs == 0) {
          L->TimerPeriodNs = 1;
        }
      }
      break;

    case 0x3E0:  // Timer Divide Configuration
      L->TimerDcr = Val & 0x0Bu;
      if (L->TimerInit != 0 && L->TimerPeriodNs != 0) {
        CSM_U64  StepNs = (CSM_U64)LapicTimerDivisor (L->TimerDcr) * 10ULL;
        L->TimerPeriodNs = (CSM_U64)L->TimerInit * StepNs;
      }
      break;

    default:
      break;
  }
}

// ---------------------------------------------------------------------------
// Unified IRQ Routing & Interrupt Polling
// ---------------------------------------------------------------------------

void
CsmIrqSetSource (
  CSM_MACHINE  *M,
  CSM_U8       Irq,
  CSM_U8       SrcId,
  CSM_BOOL     Level
  )
{
  CSM_BOOL  Combined;

  if (!M || Irq >= 24u || SrcId >= 8u) {
    return;
  }

  if (Level) {
    M->IrqSrcMask[Irq] |= (CSM_U8)(1u << SrcId);
  } else {
    M->IrqSrcMask[Irq] &= (CSM_U8)(~(1u << SrcId));
  }
  Combined = (M->IrqSrcMask[Irq] != 0u);

  if (Irq < 16u) {
    PicSetIrq (M, Irq, Combined);
  }

  if (Irq == 0u) {
    // ACPI MADT ISO maps ISA IRQ 0 -> GSI 2. Always drive GSI 2;
    // also drive GSI 0 only if GSI 2 is masked and GSI 0 is unmasked Fixed mode.
    IoApicSetLine (M, 2u, Combined);
    if ((M->IoApic.Redir[2] & (1ULL << 16)) != 0 &&
        (M->IoApic.Redir[0] & (1ULL << 16)) == 0 &&
        ((M->IoApic.Redir[0] >> 8) & 7ULL) <= 1ULL)
    {
      IoApicSetLine (M, 0u, Combined);
    }
  } else {
    IoApicSetLine (M, Irq, Combined);
  }
}

void
CsmIrqSet (
  CSM_MACHINE  *M,
  CSM_U8       Irq,
  CSM_BOOL     Level
  )
{
  CsmIrqSetSource (M, Irq, 0u, Level);
}

static CSM_BOOL
PeripheralDmaRead (
  void     *Ctx,
  CSM_U64  PhysAddr,
  CSM_U32  Size,
  void     *Out
  )
{
  return CsmPhysRead ((CSM_MACHINE *)Ctx, PhysAddr, Size, Out);
}

static CSM_BOOL
PeripheralDmaWrite (
  void        *Ctx,
  CSM_U64     PhysAddr,
  CSM_U32     Size,
  const void  *In
  )
{
  return CsmPhysWrite ((CSM_MACHINE *)Ctx, PhysAddr, Size, In);
}

static void PeripheralSetIrqSrc1 (void *Ctx, CSM_U8 Irq, CSM_BOOL Level) { CsmIrqSetSource ((CSM_MACHINE *)Ctx, Irq, 1u, Level); }
static void PeripheralSetIrqSrc2 (void *Ctx, CSM_U8 Irq, CSM_BOOL Level) { CsmIrqSetSource ((CSM_MACHINE *)Ctx, Irq, 2u, Level); }
static void PeripheralSetIrqSrc3 (void *Ctx, CSM_U8 Irq, CSM_BOOL Level) { CsmIrqSetSource ((CSM_MACHINE *)Ctx, Irq, 3u, Level); }
static void PeripheralSetIrqSrc4 (void *Ctx, CSM_U8 Irq, CSM_BOOL Level) { CsmIrqSetSource ((CSM_MACHINE *)Ctx, Irq, 4u, Level); }
static void PeripheralSetIrqSrc5 (void *Ctx, CSM_U8 Irq, CSM_BOOL Level) { CsmIrqSetSource ((CSM_MACHINE *)Ctx, Irq, 5u, Level); }

void
CsmMakeNetBusOps (
  CSM_MACHINE      *M,
  CSM_NET_BUS_OPS  *Out
  )
{
  Out->Ctx      = M;
  Out->DmaRead  = PeripheralDmaRead;
  Out->DmaWrite = PeripheralDmaWrite;
  Out->SetIrq   = PeripheralSetIrqSrc1;
}

void
CsmMakeAuBusOps (
  CSM_MACHINE     *M,
  CSM_U8          IrqSrcId,
  CSM_AU_BUS_OPS  *Out
  )
{
  Out->Ctx      = M;
  Out->DmaRead  = PeripheralDmaRead;
  Out->DmaWrite = PeripheralDmaWrite;
  switch (IrqSrcId) {
    case 2u:  Out->SetIrq = PeripheralSetIrqSrc2; break;
    case 3u:  Out->SetIrq = PeripheralSetIrqSrc3; break;
    case 4u:  Out->SetIrq = PeripheralSetIrqSrc4; break;
    case 5u:  Out->SetIrq = PeripheralSetIrqSrc5; break;
    default:  Out->SetIrq = PeripheralSetIrqSrc1; break;
  }
}

void
CsmIrqPulse (
  CSM_MACHINE  *M,
  CSM_U8       Irq
  )
{
  if (!M) {
    return;
  }
  CsmIrqSet (M, Irq, CSM_FALSE);
  CsmIrqSet (M, Irq, CSM_TRUE);
  CsmIrqSet (M, Irq, CSM_FALSE);
}

CSM_S32
CsmInterruptPollVcpu (
  CSM_MACHINE  *M,
  CSM_U32      VcpuId
  )
{
  CSM_CPU_STATE    *Cpu;
  CSM_LAPIC_STATE  *L;
  CSM_BOOL         LapicHwEn;
  CSM_BOOL         LapicSwEn;
  CSM_BOOL         ExtIntAllowed;

  if (!M) {
    return -1;
  }

  Cpu       = CsmVcpuCpu (M, VcpuId);
  L         = CsmVcpuLapic (M, VcpuId);
  LapicHwEn = (Cpu->MsrApicBase == 0) || ((Cpu->MsrApicBase & (1ULL << 11)) != 0);
  LapicSwEn = LapicHwEn && ((L->Svr & 0x100u) != 0);

  if (LapicSwEn) {
    CSM_S32  Vec = LapicHighestBit256 (L->Irr);
    if (Vec >= 0x10) {
      CSM_U32  Ppr      = LapicComputePprVcpu (M, VcpuId);
      CSM_U32  VecClass = (CSM_U32)Vec >> 4;
      if (VecClass > (Ppr >> 4)) {
        CSM_U32  W   = (CSM_U32)Vec >> 5;
        CSM_U32  Bit = 1u << ((CSM_U32)Vec & 31u);
        __atomic_fetch_and (&L->Irr[W], ~Bit, __ATOMIC_ACQ_REL);
        L->Isr[W] |= Bit;
        LapicSyncIrrMaxVcpu (M, VcpuId);
        return Vec;
      }
    }
  }

  if (VcpuId == 0u) {
    ExtIntAllowed = (!LapicSwEn) ||
                    ((L->LvtLint0 & 0x00010700u) == 0x00000700u) ||
                    ((M->IoApic.Redir[0] & 0x00010700ULL) == 0x00000700ULL);
    if (ExtIntAllowed) {
      CsmDevLock (M);
      CSM_S32  PicVec = PicAcknowledge (M);
      CsmDevUnlock (M);
      if (PicVec >= 0) {
        return PicVec;
      }
    }
  }

  return -1;
}

CSM_S32
CsmInterruptPoll (
  CSM_MACHINE  *M
  )
{
  return CsmInterruptPollVcpu (M, CsmGetVcpuId ());
}

// ---------------------------------------------------------------------------
// 8254 PIT (0x40-0x43, Port 0x61) — 1.193182 MHz
// ---------------------------------------------------------------------------

#define CSM_PIT_FREQ_HZ  1193182ULL

static inline CSM_U32
PitReloadVal (
  const CSM_PIT_CHAN  *C
  )
{
  return (C->Reload == 0) ? 65536u : (CSM_U32)C->Reload;
}

static CSM_U16
PitReadCounter (
  const CSM_PIT_CHAN  *C,
  CSM_U64             NowNs
  )
{
  CSM_U32  Rel;
  CSM_U64  ElapsedNs;
  CSM_U64  Ticks;
  CSM_U32  Cur;

  Rel       = PitReloadVal (C);
  ElapsedNs = (NowNs >= C->StartNs) ? (NowNs - C->StartNs) : 0ULL;
  Ticks     = ScaleNsByHz (ElapsedNs, CSM_PIT_FREQ_HZ);

  if (C->Mode == 0u || C->Mode == 1u) {
    if (Ticks >= Rel) {
      return (CSM_U16)((Rel - ((Ticks - Rel) % 65536ULL)) & 0xFFFFu);
    }
    return (CSM_U16)((Rel - Ticks) & 0xFFFFu);
  }
  Cur = Rel - (CSM_U32)(Ticks % (CSM_U64)Rel);
  return (CSM_U16)(Cur & 0xFFFFu);
}

static CSM_U8
PitChan2LiveOut (
  CSM_MACHINE  *M,
  CSM_U64      NowNs
  )
{
  CSM_PIT_CHAN  *C = &M->Pit.Chan[2];
  CSM_U32       Rel;
  CSM_U64       ElapsedNs;
  CSM_U64       Ticks;

  if (!C->Gate) {
    return C->Out;
  }

  Rel       = PitReloadVal (C);
  ElapsedNs = (NowNs >= C->StartNs) ? (NowNs - C->StartNs) : 0ULL;
  Ticks     = ScaleNsByHz (ElapsedNs, CSM_PIT_FREQ_HZ);

  if (C->Mode == 0u || C->Mode == 1u) {
    C->Out = (Ticks >= (CSM_U64)Rel) ? 1u : 0u;
  } else if (C->Mode == 2u) {
    C->Out = ((Ticks % (CSM_U64)Rel) != (CSM_U64)(Rel - 1u)) ? 1u : 0u;
  } else {
    C->Out = ((Ticks % (CSM_U64)Rel) < (CSM_U64)(Rel / 2u)) ? 1u : 0u;
  }
  return C->Out;
}

static void
PitTick (
  CSM_MACHINE  *M,
  CSM_U64      NowNs
  )
{
  CSM_PIT_CHAN  *C0 = &M->Pit.Chan[0];
  CSM_U32       Rel;
  CSM_U64       PeriodNs;

  // Keep Channel 2 Out fresh
  (void)PitChan2LiveOut (M, NowNs);

  // If HPET Legacy Replacement Route is active, HPET Timer 0 owns IRQ 0
  if ((M->Hpet.Config & 0x03ULL) == 0x03ULL) {
    C0->LastTickNs = NowNs;
    return;
  }

  Rel      = PitReloadVal (C0);
  PeriodNs = ((CSM_U64)Rel * 1000000000ULL) / CSM_PIT_FREQ_HZ;
  if (PeriodNs < 1000ULL) {
    PeriodNs = 1000ULL;
  }

  if (C0->Mode == 0u || C0->Mode == 1u) {
    if (!C0->Out && NowNs >= C0->StartNs + PeriodNs) {
      C0->Out = 1;
      CsmIrqPulse (M, 0);
    }
  } else {
    if (NowNs >= C0->LastTickNs + PeriodNs) {
      CSM_U64  Periods = (NowNs - C0->LastTickNs) / PeriodNs;
      C0->LastTickNs += Periods * PeriodNs;
      CsmIrqPulse (M, 0);
    }
  }
}

static CSM_U8
PitIoRead (
  CSM_MACHINE  *M,
  CSM_U8       ChanIdx
  )
{
  CSM_PIT_CHAN  *C;
  CSM_U16       Val;

  if (ChanIdx >= 3u) {
    return 0xFFu;
  }

  C   = &M->Pit.Chan[ChanIdx];
  Val = C->Latched ? C->Latch : PitReadCounter (C, GetNowNs (M));

  if (C->AccessMode == 1u) {
    C->Latched = 0;
    return (CSM_U8)(Val & 0xFFu);
  }
  if (C->AccessMode == 2u) {
    C->Latched = 0;
    return (CSM_U8)((Val >> 8) & 0xFFu);
  }
  // Lo/Hi
  if (C->ReadLo) {
    C->ReadLo = 0;
    return (CSM_U8)(Val & 0xFFu);
  }
  C->ReadLo  = 1;
  C->Latched = 0;
  return (CSM_U8)((Val >> 8) & 0xFFu);
}

static void
PitIoWrite (
  CSM_MACHINE  *M,
  CSM_U16      Port,
  CSM_U8       Val
  )
{
  CSM_U64  NowNs = GetNowNs (M);

  if (Port == 0x43u) {
    CSM_U8  Ch   = (CSM_U8)((Val >> 6) & 0x03u);
    CSM_U8  Acc  = (CSM_U8)((Val >> 4) & 0x03u);
    CSM_U8  Mode = (CSM_U8)((Val >> 1) & 0x07u);

    if (Ch == 3u) {
      // Read-Back Command: latch count if bit 5 == 0
      if ((Val & 0x20u) == 0) {
        CSM_U8  I;
        for (I = 0; I < 3u; I++) {
          if (Val & (1u << (I + 1u))) {
            M->Pit.Chan[I].Latch   = PitReadCounter (&M->Pit.Chan[I], NowNs);
            M->Pit.Chan[I].Latched = 1;
            M->Pit.Chan[I].ReadLo  = 1;
          }
        }
      }
      return;
    }

    if (Acc == 0u) {
      // Counter Latch Command
      M->Pit.Chan[Ch].Latch   = PitReadCounter (&M->Pit.Chan[Ch], NowNs);
      M->Pit.Chan[Ch].Latched = 1;
      M->Pit.Chan[Ch].ReadLo  = 1;
      return;
    }

    if (Mode >= 6u) {
      Mode = (CSM_U8)(Mode - 4u);  // Modes 6,7 alias to 2,3
    }
    M->Pit.Chan[Ch].AccessMode = Acc;
    M->Pit.Chan[Ch].Mode       = Mode;
    M->Pit.Chan[Ch].ReadLo     = 1;
    M->Pit.Chan[Ch].WriteLo    = 1;
    M->Pit.Chan[Ch].Latched    = 0;
    M->Pit.Chan[Ch].Out        = (Mode == 0u) ? 0u : 1u;
    return;
  }

  // Channel 0..2 Data write
  {
    CSM_U8        Ch       = (CSM_U8)(Port - 0x40u);
    CSM_PIT_CHAN  *C       = &M->Pit.Chan[Ch];
    CSM_BOOL      Complete = CSM_FALSE;

    if (C->AccessMode == 1u) {
      C->Reload = (CSM_U16)((C->Reload & 0xFF00u) | Val);
      Complete  = CSM_TRUE;
    } else if (C->AccessMode == 2u) {
      C->Reload = (CSM_U16)((C->Reload & 0x00FFu) | ((CSM_U16)Val << 8));
      Complete  = CSM_TRUE;
    } else {
      if (C->WriteLo) {
        C->Reload  = (CSM_U16)((C->Reload & 0xFF00u) | Val);
        C->WriteLo = 0;
      } else {
        C->Reload  = (CSM_U16)((C->Reload & 0x00FFu) | ((CSM_U16)Val << 8));
        C->WriteLo = 1;
        Complete   = CSM_TRUE;
      }
    }

    if (Complete) {
      C->StartNs    = NowNs;
      C->LastTickNs = NowNs;
      C->Out        = (C->Mode == 0u) ? 0u : 1u;
    }
  }
}

static CSM_U8
Port61Read (
  CSM_MACHINE  *M
  )
{
  CSM_U64  NowNs   = GetNowNs (M);
  CSM_U8   Refresh = (CSM_U8)(((NowNs / 15085ULL) & 1ULL) << 4);
  CSM_U8   Out2    = (CSM_U8)(PitChan2LiveOut (M, NowNs) << 5);
  return (CSM_U8)((M->Pit.Port61 & 0x0Fu) | Refresh | Out2);
}

static void
Port61Write (
  CSM_MACHINE  *M,
  CSM_U8       Val
  )
{
  CSM_U8   PrevGate = M->Pit.Chan[2].Gate;
  CSM_U8   NewGate  = Val & 0x01u;

  M->Pit.Port61       = Val & 0x0Fu;
  M->Pit.Chan[2].Gate = NewGate;

  if (!PrevGate && NewGate) {
    M->Pit.Chan[2].StartNs = GetNowNs (M);
    M->Pit.Chan[2].Out     = (M->Pit.Chan[2].Mode == 0u) ? 0u : 1u;
  }
}

// ---------------------------------------------------------------------------
// HPET (0xFED00000) — 14.31818 MHz, 64-bit, 3 Timers, Legacy Replacement Route
// ---------------------------------------------------------------------------

#define CSM_HPET_FREQ_HZ   14318180ULL
#define CSM_HPET_CAP_VAL   0x0429B17F0000A201ULL
// Routable GSIs: 0, 2, 8, 10, 11, 16..23
#define CSM_HPET_ROUTE_CAP (0x00FF0D05ULL << 32)

static CSM_U64
HpetGetCounter (
  CSM_MACHINE  *M,
  CSM_U64      NowNs
  )
{
  if ((M->Hpet.Config & 0x01ULL) == 0) {
    return M->Hpet.MainOffset;
  }
  if (NowNs <= M->Hpet.StartNs) {
    return M->Hpet.MainOffset;
  }
  return M->Hpet.MainOffset + ScaleNsByHz (NowNs - M->Hpet.StartNs, CSM_HPET_FREQ_HZ);
}

static CSM_U8
HpetTimerIrq (
  CSM_MACHINE  *M,
  CSM_U32      Idx
  )
{
  if (M->Hpet.Config & 0x02ULL) {
    if (Idx == 0u) {
      return 0u;  // Maps to PIC IRQ 0 and I/O APIC GSI 2
    }
    if (Idx == 1u) {
      return 8u;
    }
  }
  return (CSM_U8)((M->Hpet.TimerCfg[Idx] >> 9) & 0x1Fu);
}

static void
HpetTick (
  CSM_MACHINE  *M,
  CSM_U64      NowNs
  )
{
  CSM_U64  Cur;
  CSM_U32  I;

  if ((M->Hpet.Config & 0x01ULL) == 0) {
    return;
  }

  Cur = HpetGetCounter (M, NowNs);

  for (I = 0; I < 3u; I++) {
    CSM_U64   Cfg      = M->Hpet.TimerCfg[I];
    CSM_BOOL  IsPer;
    CSM_BOOL  Is32;
    CSM_BOOL  Fired;
    CSM_U8    Irq;

    if ((Cfg & (1ULL << 2)) == 0) {
      continue;  // INT_ENB_CNF == 0
    }

    IsPer = (I == 0u) && ((Cfg & (1ULL << 3)) != 0);
    Is32  = (Cfg & (1ULL << 8)) != 0;

    if (!IsPer && M->Hpet.TimerPeriod[I] == 0) {
      continue;  // One-shot already fired / disarmed
    }

    if (Is32) {
      Fired = ((CSM_S32)((CSM_U32)Cur - (CSM_U32)M->Hpet.TimerCmp[I])) >= 0;
    } else {
      Fired = ((CSM_S64)(Cur - M->Hpet.TimerCmp[I])) >= 0;
    }

    if (!Fired) {
      continue;
    }

    if (IsPer && M->Hpet.TimerPeriod[I] > 0) {
      CSM_U64  Per   = M->Hpet.TimerPeriod[I];
      CSM_U64  Steps = ((Cur - M->Hpet.TimerCmp[I]) / Per) + 1ULL;
      M->Hpet.TimerCmp[I] += Steps * Per;
      if (Is32) {
        M->Hpet.TimerCmp[I] &= 0xFFFFFFFFULL;
      }
    } else {
      // Disarm one-shot until comparator is rewritten
      M->Hpet.TimerPeriod[I] = 0;
    }

    Irq = HpetTimerIrq (M, I);
    if (Cfg & (1ULL << 1)) {
      // Level-triggered
      M->Hpet.IntStatus |= (1ULL << I);
      CsmIrqSet (M, Irq, CSM_TRUE);
    } else {
      // Edge-triggered
      CsmIrqPulse (M, Irq);
    }
  }
}

static CSM_U64
HpetReadReg64 (
  CSM_MACHINE  *M,
  CSM_U32      RegOff
  )
{
  if (RegOff == 0x000u) {
    return CSM_HPET_CAP_VAL;
  }
  if (RegOff == 0x010u) {
    return M->Hpet.Config;
  }
  if (RegOff == 0x020u) {
    return M->Hpet.IntStatus;
  }
  if (RegOff == 0x0F0u) {
    return HpetGetCounter (M, GetNowNs (M));
  }
  if (RegOff >= 0x100u && RegOff < 0x160u) {
    CSM_U32  T   = (RegOff - 0x100u) / 0x20u;
    CSM_U32  Sub = (RegOff - 0x100u) % 0x20u;
    if (Sub == 0x00u) {
      return M->Hpet.TimerCfg[T];
    }
    if (Sub == 0x08u) {
      return M->Hpet.TimerCmp[T];
    }
  }
  return 0;
}

static void
HpetWriteReg64 (
  CSM_MACHINE  *M,
  CSM_U32      RegOff,
  CSM_U64      Val
  )
{
  CSM_U64  NowNs = GetNowNs (M);

  if (RegOff == 0x010u) {
    CSM_BOOL  WasEn = (M->Hpet.Config & 1ULL) != 0;
    CSM_BOOL  NewEn = (Val & 1ULL) != 0;
    if (WasEn && !NewEn) {
      M->Hpet.MainOffset = HpetGetCounter (M, NowNs);
    } else if (!WasEn && NewEn) {
      M->Hpet.StartNs = NowNs;
    }
    M->Hpet.Config = Val & 0x03ULL;
    return;
  }

  if (RegOff == 0x020u) {
    CSM_U32  I;
    for (I = 0; I < 3u; I++) {
      if ((Val & (1ULL << I)) != 0 && (M->Hpet.IntStatus & (1ULL << I)) != 0) {
        M->Hpet.IntStatus &= ~(1ULL << I);
        CsmIrqSet (M, HpetTimerIrq (M, I), CSM_FALSE);
      }
    }
    return;
  }

  if (RegOff == 0x0F0u) {
    M->Hpet.MainOffset = Val;
    M->Hpet.StartNs    = NowNs;
    return;
  }

  if (RegOff >= 0x100u && RegOff < 0x160u) {
    CSM_U32  T   = (RegOff - 0x100u) / 0x20u;
    CSM_U32  Sub = (RegOff - 0x100u) % 0x20u;
    if (Sub == 0x00u) {
      CSM_U64  RoCaps = CSM_HPET_ROUTE_CAP | (1ULL << 5) | ((T == 0u) ? (1ULL << 4) : 0ULL);
      CSM_U64  WrMask = 0x00003F4EULL;
      if (T != 0u) {
        WrMask &= ~(1ULL << 3);  // Only Timer 0 periodic capable
      }
      M->Hpet.TimerCfg[T] = RoCaps | (Val & WrMask);
    } else if (Sub == 0x08u) {
      CSM_BOOL  IsPer = (T == 0u) && ((M->Hpet.TimerCfg[T] & (1ULL << 3)) != 0);
      CSM_BOOL  Is32  = (M->Hpet.TimerCfg[T] & (1ULL << 8)) != 0;
      if (Is32) {
        Val &= 0xFFFFFFFFULL;
      }
      if (IsPer) {
        if (M->Hpet.TimerCfg[T] & (1ULL << 6)) {
          // VAL_SET_CNF: first write sets comparator, clears bit 6
          CSM_U64  Cur = HpetGetCounter (M, NowNs);
          M->Hpet.TimerCmp[T]  = Val;
          M->Hpet.TimerCfg[T] &= ~(1ULL << 6);
          if (M->Hpet.TimerPeriod[T] == 0) {
            M->Hpet.TimerPeriod[T] = (Val > Cur) ? (Val - Cur) : Val;
          }
        } else {
          // Second write sets periodic reload interval
          M->Hpet.TimerPeriod[T] = Val;
        }
      } else {
        M->Hpet.TimerCmp[T]    = Val;
        M->Hpet.TimerPeriod[T] = 1ULL;  // Armed for one-shot
      }
    }
  }
}

CSM_U64
CsmHpetRead (
  CSM_MACHINE  *M,
  CSM_U32      Off,
  CSM_U32      Size
  )
{
  CSM_U64  V;

  if (!M) {
    return 0;
  }

  CsmDevLock (M);
  V = HpetReadReg64 (M, Off & ~7u);
  CsmDevUnlock (M);
  if (Size == 8u) {
    return V;
  }
  if (Off & 4u) {
    V >>= 32;
  }
  if (Size == 4u) {
    return V & 0xFFFFFFFFULL;
  }
  if (Size == 2u) {
    return (V >> ((Off & 3u) * 8u)) & 0xFFFFULL;
  }
  return (V >> ((Off & 3u) * 8u)) & 0xFFULL;
}

void
CsmHpetWrite (
  CSM_MACHINE  *M,
  CSM_U32      Off,
  CSM_U32      Size,
  CSM_U64      Val
  )
{
  CSM_U32  RegOff;
  CSM_U64  Cur;

  if (!M) {
    return;
  }

  CsmDevLock (M);
  RegOff = Off & ~7u;
  if (Size == 8u) {
    HpetWriteReg64 (M, RegOff, Val);
    CsmDevUnlock (M);
    return;
  }

  Cur = HpetReadReg64 (M, RegOff);
  if (Size == 4u) {
    if (Off & 4u) {
      Cur = (Cur & 0x00000000FFFFFFFFULL) | ((Val & 0xFFFFFFFFULL) << 32);
    } else {
      Cur = (Cur & 0xFFFFFFFF00000000ULL) | (Val & 0xFFFFFFFFULL);
    }
    HpetWriteReg64 (M, RegOff, Cur);
  }
  CsmDevUnlock (M);
}

// ---------------------------------------------------------------------------
// MC146818 CMOS / RTC (0x70-0x71, IRQ 8)
// ---------------------------------------------------------------------------

static CSM_U8
RtcEncode (
  CSM_MACHINE  *M,
  CSM_U8       Val
  )
{
  if (M->Rtc.Cmos[0x0B] & 0x04u) {
    return Val;  // Binary mode
  }
  return (CSM_U8)(((Val / 10u) << 4) | (Val % 10u));  // BCD mode
}

static CSM_U8
DayOfWeek (
  CSM_U16  Y,
  CSM_U8   Mon,
  CSM_U8   D
  )
{
  static const CSM_U8  T[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
  CSM_U32              Yr    = Y;

  if (Mon < 1u || Mon > 12u) {
    return 1u;
  }
  if (Mon < 3u) {
    Yr--;
  }
  // 1=Sunday .. 7=Saturday
  return (CSM_U8)(((Yr + Yr / 4u - Yr / 100u + Yr / 400u + T[Mon - 1u] + D) % 7u) + 1u);
}

static void
RtcRefreshWallClock (
  CSM_MACHINE  *M
  )
{
  CSM_U16  Year = 2026;
  CSM_U8   Mon  = 12;
  CSM_U8   Day  = 8;
  CSM_U8   Hour = 12;
  CSM_U8   Min  = 0;
  CSM_U8   Sec  = 0;
  CSM_U8   HourEnc;

  if (M->Host.GetWallClock) {
    M->Host.GetWallClock (M->Host.Ctx, &Year, &Mon, &Day, &Hour, &Min, &Sec);
  }
  if (Year < 1980u || Year > 2099u) {
    Year = 2026u;
  }
  if (Mon < 1u || Mon > 12u) {
    Mon = 12u;
  }
  if (Day < 1u || Day > 31u) {
    Day = 8u;
  }
  if (Hour > 23u) {
    Hour = (CSM_U8)(Hour % 24u);
  }
  if (Min > 59u) {
    Min = (CSM_U8)(Min % 60u);
  }
  if (Sec > 59u) {
    Sec = (CSM_U8)(Sec % 60u);
  }

  if ((M->Rtc.Cmos[0x0B] & 0x02u) == 0) {
    // 12-hour mode
    CSM_BOOL  Pm = (Hour >= 12u);
    CSM_U8    H12 = (CSM_U8)(Hour % 12u);
    if (H12 == 0) {
      H12 = 12u;
    }
    HourEnc = (CSM_U8)(RtcEncode (M, H12) | (Pm ? 0x80u : 0x00u));
  } else {
    HourEnc = RtcEncode (M, Hour);
  }

  M->Rtc.Cmos[0x00] = RtcEncode (M, Sec);
  M->Rtc.Cmos[0x02] = RtcEncode (M, Min);
  M->Rtc.Cmos[0x04] = HourEnc;
  M->Rtc.Cmos[0x06] = RtcEncode (M, DayOfWeek (Year, Mon, Day));
  M->Rtc.Cmos[0x07] = RtcEncode (M, Day);
  M->Rtc.Cmos[0x08] = RtcEncode (M, Mon);
  M->Rtc.Cmos[0x09] = RtcEncode (M, (CSM_U8)(Year % 100u));
  M->Rtc.Cmos[0x32] = RtcEncode (M, (CSM_U8)(Year / 100u));
}

static void
RtcTick (
  CSM_MACHINE  *M,
  CSM_U64      NowNs
  )
{
  CSM_U8    RegB  = M->Rtc.Cmos[0x0B];
  CSM_BOOL  Raise = CSM_FALSE;

  // Periodic Interrupt (Reg B bit 6 = PIE)
  if (RegB & 0x40u) {
    CSM_U8  Rs = (CSM_U8)(M->Rtc.Cmos[0x0A] & 0x0Fu);
    if (Rs != 0) {
      CSM_U32  FreqHz;
      CSM_U64  PeriodNs;

      if (Rs == 1u) {
        FreqHz = 256u;
      } else if (Rs == 2u) {
        FreqHz = 128u;
      } else {
        FreqHz = 32768u >> (Rs - 1u);
      }
      PeriodNs = 1000000000ULL / (CSM_U64)FreqHz;
      if (NowNs >= M->Rtc.LastPeriodicNs + PeriodNs) {
        CSM_U64  Steps = (NowNs - M->Rtc.LastPeriodicNs) / PeriodNs;
        M->Rtc.LastPeriodicNs += Steps * PeriodNs;
        M->Rtc.Cmos[0x0C]     |= 0xC0u;  // IRQF | PF
        Raise                  = CSM_TRUE;
      }
    }
  } else {
    M->Rtc.LastPeriodicNs = NowNs;
  }

  // Update-Ended Interrupt (Reg B bit 4 = UIE, once per second)
  if (NowNs >= M->Rtc.LastSecondNs + 1000000000ULL) {
    CSM_U64  Secs = (NowNs - M->Rtc.LastSecondNs) / 1000000000ULL;
    M->Rtc.LastSecondNs += Secs * 1000000000ULL;
    if (RegB & 0x10u) {
      M->Rtc.Cmos[0x0C] |= 0x90u;  // IRQF | UF
      Raise              = CSM_TRUE;
    }
  }

  if (Raise) {
    CsmIrqSet (M, 8u, CSM_TRUE);
  }
}

static CSM_U8
RtcIoRead (
  CSM_MACHINE  *M,
  CSM_U16      Port
  )
{
  CSM_U8  Idx;
  CSM_U8  Val;

  if (Port == 0x70u) {
    return M->Rtc.Index;
  }

  Idx = (CSM_U8)(M->Rtc.Index & 0x7Fu);
  if (Idx <= 0x09u || Idx == 0x32u) {
    RtcRefreshWallClock (M);
  }

  Val = M->Rtc.Cmos[Idx];
  if (Idx == 0x0Au) {
    // MC146818 Status A bit 7 (UIP = Update-In-Progress): pulses high briefly
    // once per second (required by Windows XP/2003 HAL RTC calibration).
    CSM_U64  SubSecNs = GetNowNs (M) % 1000000000ULL;
    Val = (CSM_U8)((Val & 0x7Fu) | ((SubSecNs < 5000000ULL) ? 0x80u : 0x00u));
  } else if (Idx == 0x0Cu) {
    // Reading Status C clears pending flags and deasserts IRQ 8
    M->Rtc.Cmos[0x0C] = 0;
    CsmIrqSet (M, 8u, CSM_FALSE);
  } else if (Idx == 0x0Du) {
    Val = 0x80u;  // VRT (valid RAM and time)
  }
  return Val;
}

static void
RtcIoWrite (
  CSM_MACHINE  *M,
  CSM_U16      Port,
  CSM_U8       Val
  )
{
  CSM_U8  Idx;

  if (Port == 0x70u) {
    M->Rtc.Index = Val & 0x7Fu;
    return;
  }

  Idx = (CSM_U8)(M->Rtc.Index & 0x7Fu);
  if (Idx == 0x0Cu || Idx == 0x0Du) {
    return;  // Read-only status registers
  }
  if (Idx == 0x0Au) {
    M->Rtc.Cmos[0x0A] = Val & 0x7Fu;  // Bit 7 (UIP) is RO
    return;
  }
  M->Rtc.Cmos[Idx] = Val;
  if (Idx == 0x0Bu) {
    if ((Val & 0x40u) != 0) {
      M->Rtc.LastPeriodicNs = GetNowNs (M);
    }
  }
}

// ---------------------------------------------------------------------------
// PCI Bus (0xCF8 / 0xCFC..0xCFF) + PIIX4 ACPI PM (0x0600-0x063F, 0xB2)
// ---------------------------------------------------------------------------

static CSM_PCI_DEV *
PciAddDev (
  CSM_MACHINE  *M,
  CSM_U8       Dev,
  CSM_U8       Fn,
  CSM_U16      VendorId,
  CSM_U16      DeviceId,
  CSM_U8       RevId,
  CSM_U8       ClassCode,
  CSM_U8       SubClass,
  CSM_U8       ProgIf,
  CSM_U8       HeaderType
  )
{
  CSM_PCI_DEV  *D;

  if (M->Pci.DevCount >= CSM_PCI_MAX_DEVS) {
    return NULL;
  }

  D          = &M->Pci.Devs[M->Pci.DevCount++];
  CsmZeroMem (D, sizeof (*D));
  D->Present = CSM_TRUE;
  D->DevFn   = (CSM_U8)((Dev << 3) | (Fn & 7u));

  CsmWriteLe16 (D->Cfg + 0x00, VendorId);
  CsmWriteLe16 (D->Cfg + 0x02, DeviceId);
  D->Cfg[0x08] = RevId;
  D->Cfg[0x09] = ProgIf;
  D->Cfg[0x0A] = SubClass;
  D->Cfg[0x0B] = ClassCode;
  D->Cfg[0x0E] = HeaderType;
  return D;
}

static CSM_PCI_DEV *
PciFindDev (
  CSM_MACHINE  *M,
  CSM_U8       DevFn
  )
{
  CSM_U32  I;

  for (I = 0; I < M->Pci.DevCount; I++) {
    if (M->Pci.Devs[I].Present && M->Pci.Devs[I].DevFn == DevFn) {
      return &M->Pci.Devs[I];
    }
  }
  return NULL;
}

static CSM_U16
PciGetIdeBmBase (
  CSM_MACHINE  *M
  )
{
  CSM_PCI_DEV  *Ide = PciFindDev (M, (1u << 3) | 1u);  // 00:01.1
  CSM_U32      Bar4;

  if (!Ide) {
    return 0xC000u;
  }
  Bar4 = CsmReadLe32 (Ide->Cfg + 0x20);
  if ((Bar4 & 0xFFFFu) == 0xFFF1u) {
    return 0xC000u;  // Being BAR-probed
  }
  return (CSM_U16)(Bar4 & 0xFFF0u);
}

static CSM_BOOL
PciGetBarInfo (
  CSM_U8   DevFn,
  CSM_U8   BarOff,
  CSM_U32  *SizeMaskOut,
  CSM_U32  *TypeBitsOut
  )
{
  // 00:01.1 PIIX3 IDE: BAR4 (0x20) = 16-byte I/O
  if (DevFn == ((1u << 3) | 1u) && BarOff == 0x20u) {
    *SizeMaskOut = 0xFFFFFFF0u;
    *TypeBitsOut = 0x00000001u;
    return CSM_TRUE;
  }
  // 00:01.2 PIIX3 UHCI: BAR4 (0x20) = 32-byte I/O
  if (DevFn == ((CSM_PCI_DEV_UHCI << 3) | CSM_PCI_FN_UHCI) && BarOff == 0x20u) {
    *SizeMaskOut = ~(CSM_U32)(CSM_PIO_UHCI_SIZE - 1u);
    *TypeBitsOut = 0x00000001u;
    return CSM_TRUE;
  }
  // 00:02.0 Bochs VGA: BAR0 (0x10) = 16 MiB prefetchable 32-bit MMIO
  if (DevFn == (2u << 3) && BarOff == 0x10u) {
    *SizeMaskOut = ~(CSM_U32)(CSM_GPA_LFB_SIZE - 1u);
    *TypeBitsOut = 0x00000008u;
    return CSM_TRUE;
  }
  // 00:03.0 Intel 82540EM e1000: BAR0 (0x10) = 128 KiB MMIO, BAR1 (0x14) = 64B I/O
  if (DevFn == ((CSM_PCI_DEV_E1000 << 3) | CSM_PCI_FN_E1000)) {
    if (BarOff == 0x10u) {
      *SizeMaskOut = ~(CSM_U32)(CSM_GPA_E1000_MMIO_SIZE - 1u);
      *TypeBitsOut = 0x00000000u;
      return CSM_TRUE;
    }
    if (BarOff == 0x14u) {
      *SizeMaskOut = ~(CSM_U32)(CSM_PIO_E1000_SIZE - 1u);
      *TypeBitsOut = 0x00000001u;
      return CSM_TRUE;
    }
  }
  // 00:04.0 Intel ICH6 HDA: BAR0 (0x10) = 16 KiB MMIO
  if (DevFn == ((CSM_PCI_DEV_HDA << 3) | CSM_PCI_FN_HDA) && BarOff == 0x10u) {
    *SizeMaskOut = ~(CSM_U32)(CSM_GPA_HDA_MMIO_SIZE - 1u);
    *TypeBitsOut = 0x00000000u;
    return CSM_TRUE;
  }
  // 00:05.0 QEMU xHCI USB 3.0: BAR0 (0x10) = 16 KiB MMIO
  if (DevFn == ((CSM_PCI_DEV_XHCI << 3) | CSM_PCI_FN_XHCI) && BarOff == 0x10u) {
    *SizeMaskOut = ~(CSM_U32)(CSM_GPA_XHCI_MMIO_SIZE - 1u);
    *TypeBitsOut = 0x00000000u;
    return CSM_TRUE;
  }
  // 00:1F.2 ICH9 AHCI: BAR5 (0x24) = 16 KiB non-prefetchable 32-bit MMIO
  if (DevFn == ((0x1Fu << 3) | 2u) && BarOff == 0x24u) {
    *SizeMaskOut = ~(CSM_U32)(CSM_GPA_AHCI_SIZE - 1u);
    *TypeBitsOut = 0x00000000u;
    return CSM_TRUE;
  }
  return CSM_FALSE;
}

static CSM_U32
PciCfgRead (
  CSM_MACHINE  *M,
  CSM_U16      Port,
  CSM_U32      Size
  )
{
  CSM_U32      Addr = M->Pci.CfgAddr;
  CSM_U8       Bus;
  CSM_U8       DevFn;
  CSM_U8       Reg;
  CSM_PCI_DEV  *D;
  CSM_U32      Val;
  CSM_U32      I;

  if ((Addr & 0x80000000u) == 0) {
    return 0xFFFFFFFFu;
  }

  Bus   = (CSM_U8)((Addr >> 16) & 0xFFu);
  DevFn = (CSM_U8)((Addr >> 8) & 0xFFu);
  Reg   = (CSM_U8)((Addr & 0xFCu) + (Port - 0xCFCu));

  if (Bus != 0) {
    return 0xFFFFFFFFu;
  }

  D = PciFindDev (M, DevFn);
  if (!D) {
    return 0xFFFFFFFFu;
  }

  Val = 0;
  for (I = 0; I < Size && I < 4u && (CSM_U32)Reg + I < 256u; I++) {
    Val |= ((CSM_U32)D->Cfg[Reg + I] << (I * 8u));
  }
  return Val;
}

static void
PciCfgWrite (
  CSM_MACHINE  *M,
  CSM_U16      Port,
  CSM_U32      Size,
  CSM_U32      Val
  )
{
  CSM_U32      Addr = M->Pci.CfgAddr;
  CSM_U8       Bus;
  CSM_U8       DevFn;
  CSM_U8       Reg;
  CSM_PCI_DEV  *D;
  CSM_U32      I;

  if ((Addr & 0x80000000u) == 0) {
    return;
  }

  Bus   = (CSM_U8)((Addr >> 16) & 0xFFu);
  DevFn = (CSM_U8)((Addr >> 8) & 0xFFu);
  Reg   = (CSM_U8)((Addr & 0xFCu) + (Port - 0xCFCu));

  if (Bus != 0) {
    return;
  }

  D = PciFindDev (M, DevFn);
  if (!D) {
    return;
  }

  // Handle BAR0..BAR5 (0x10..0x27) and Expansion ROM BAR (0x30..0x33) with exact sizing!
  if ((Reg >= 0x10u && Reg < 0x28u) || (Reg >= 0x30u && Reg < 0x34u)) {
    CSM_U8   BarBase  = (CSM_U8)(Reg & ~3u);
    CSM_U32  SizeMask = 0;
    CSM_U32  TypeBits = 0;
    CSM_U32  Cur;
    CSM_U32  ByteShift;
    CSM_U32  ByteMask;

    if (!PciGetBarInfo (DevFn, BarBase, &SizeMask, &TypeBits)) {
      return;  // Unimplemented BAR is read-only 0
    }

    Cur       = CsmReadLe32 (D->Cfg + BarBase);
    ByteShift = (CSM_U32)(Reg & 3u) * 8u;
    if (Size == 1u) {
      ByteMask = 0xFFu << ByteShift;
    } else if (Size == 2u) {
      ByteMask = 0xFFFFu << ByteShift;
    } else {
      ByteMask = 0xFFFFFFFFu;
    }
    Cur = (Cur & ~ByteMask) | ((Val << ByteShift) & ByteMask);
    Cur = (Cur & SizeMask) | TypeBits;
    CsmWriteLe32 (D->Cfg + BarBase, Cur);

    // Update cached dynamic BAR base addresses when OS reassigns a non-probe address
    if (Cur != (SizeMask | TypeBits) && (Cur & SizeMask) != 0u) {
      if (DevFn == ((CSM_PCI_DEV_UHCI << 3) | CSM_PCI_FN_UHCI) && BarBase == 0x20u) {
        M->UhciIoBase = (CSM_U16)(Cur & 0xFFE0u);
      } else if (DevFn == ((CSM_PCI_DEV_E1000 << 3) | CSM_PCI_FN_E1000) && BarBase == 0x10u) {
        M->E1000MmioBase = (CSM_U64)(Cur & SizeMask);
      } else if (DevFn == ((CSM_PCI_DEV_E1000 << 3) | CSM_PCI_FN_E1000) && BarBase == 0x14u) {
        M->E1000IoBase = (CSM_U16)(Cur & 0xFFC0u);
      } else if (DevFn == ((CSM_PCI_DEV_HDA << 3) | CSM_PCI_FN_HDA) && BarBase == 0x10u) {
        M->HdaMmioBase = (CSM_U64)(Cur & SizeMask);
      } else if (DevFn == ((CSM_PCI_DEV_XHCI << 3) | CSM_PCI_FN_XHCI) && BarBase == 0x10u) {
        M->XhciMmioBase = (CSM_U64)(Cur & SizeMask);
      }
    }
    return;
  }

  for (I = 0; I < Size && I < 4u && (CSM_U32)Reg + I < 256u; I++) {
    CSM_U8  Off  = (CSM_U8)(Reg + I);
    CSM_U8  Byte = (CSM_U8)((Val >> (I * 8u)) & 0xFFu);

    // Protect read-only PCI standard header fields
    if (Off < 0x04u || (Off >= 0x08u && Off <= 0x0Bu) || Off == 0x0Eu || Off == 0x3Du) {
      continue;
    }
    if (Off == 0x06u || Off == 0x07u) {
      // PCI Status upper bits are W1C
      D->Cfg[Off] &= (CSM_U8)(~Byte);
      continue;
    }
    D->Cfg[Off] = Byte;
  }
}

static void
AcpiPmUpdateSci (
  CSM_MACHINE  *M
  )
{
  CSM_BOOL  Sci;

  Sci = ((M->Pci.Pm1Cnt & 0x0001u) != 0) &&
        (((M->Pci.Pm1Sts & M->Pci.Pm1En) != 0) || ((M->Pci.Gpe0Sts & M->Pci.Gpe0En) != 0));
  CsmIrqSet (M, 9u, Sci);
}

static CSM_U32
AcpiPmRead (
  CSM_MACHINE  *M,
  CSM_U16      Off,
  CSM_U32      Size
  )
{
  CSM_U32  Val = 0;

  if (Off < 0x04u) {
    CSM_U32  Comb = (CSM_U32)M->Pci.Pm1Sts | ((CSM_U32)M->Pci.Pm1En << 16);
    Val = Comb >> (Off * 8u);
  } else if (Off >= 0x04u && Off < 0x06u) {
    Val = (CSM_U32)M->Pci.Pm1Cnt >> ((Off - 0x04u) * 8u);
  } else if (Off >= 0x08u && Off < 0x0Cu) {
    // PM_TMR: monotonic 3.579545 MHz 32-bit counter derived from NowNs
    CSM_U64  NowNs     = GetNowNs (M);
    CSM_U64  ElapsedNs = (NowNs >= M->Pci.PmStartNs) ? (NowNs - M->Pci.PmStartNs) : 0ULL;
    CSM_U32  Tmr       = (CSM_U32)ScaleNsByHz (ElapsedNs, 3579545ULL);
    Val = Tmr >> ((Off - 0x08u) * 8u);
  } else if (Off >= 0x20u && Off < 0x24u) {
    Val = M->Pci.Gpe0Sts >> ((Off - 0x20u) * 8u);
  } else if (Off >= 0x24u && Off < 0x28u) {
    Val = M->Pci.Gpe0En >> ((Off - 0x24u) * 8u);
  }

  if (Size == 1u) {
    return Val & 0xFFu;
  }
  if (Size == 2u) {
    return Val & 0xFFFFu;
  }
  return Val;
}

static void
AcpiPmWrite (
  CSM_MACHINE  *M,
  CSM_U16      Off,
  CSM_U32      Size,
  CSM_U32      Val
  )
{
  if (Off == 0x00u && Size == 4u) {
    M->Pci.Pm1Sts &= (CSM_U16)(~(Val & 0xFFFFu));
    M->Pci.Pm1En   = (CSM_U16)((Val >> 16) & 0xFFFFu);
    AcpiPmUpdateSci (M);
    return;
  }

  if (Off < 0x02u) {
    CSM_U16  Shift = (CSM_U16)(Off * 8u);
    CSM_U16  Mask  = (Size == 1u) ? (CSM_U16)(0xFFu << Shift) : 0xFFFFu;
    M->Pci.Pm1Sts &= (CSM_U16)(~((Val << Shift) & Mask));
    AcpiPmUpdateSci (M);
  } else if (Off >= 0x02u && Off < 0x04u) {
    CSM_U16  Shift = (CSM_U16)((Off - 0x02u) * 8u);
    CSM_U16  Mask  = (Size == 1u) ? (CSM_U16)(0xFFu << Shift) : 0xFFFFu;
    M->Pci.Pm1En   = (CSM_U16)((M->Pci.Pm1En & ~Mask) | ((Val << Shift) & Mask));
    AcpiPmUpdateSci (M);
  } else if (Off >= 0x04u && Off < 0x06u) {
    CSM_U16  Shift = (CSM_U16)((Off - 0x04u) * 8u);
    CSM_U16  Mask  = (Size == 1u) ? (CSM_U16)(0xFFu << Shift) : 0xFFFFu;
    CSM_U16  NewV  = (CSM_U16)((M->Pci.Pm1Cnt & ~Mask) | ((Val << Shift) & Mask));

    M->Pci.Pm1Cnt = (CSM_U16)(NewV & ~0x2000u);  // SLP_EN is write-only trigger
    if (NewV & 0x2000u) {
      CSM_U16  SlpTyp = (CSM_U16)((NewV >> 10) & 0x07u);
      if (SlpTyp == 5u) {
        M->ExitReason = CSM_EXIT_SHUTDOWN;
        M->Running    = CSM_FALSE;
      }
    }
    AcpiPmUpdateSci (M);
  } else if (Off >= 0x20u && Off < 0x24u) {
    CSM_U32  Shift = (CSM_U32)(Off - 0x20u) * 8u;
    CSM_U32  Mask  = (Size == 1u) ? (0xFFu << Shift) : ((Size == 2u) ? (0xFFFFu << Shift) : 0xFFFFFFFFu);
    M->Pci.Gpe0Sts &= ~((Val << Shift) & Mask);
    AcpiPmUpdateSci (M);
  } else if (Off >= 0x24u && Off < 0x28u) {
    CSM_U32  Shift = (CSM_U32)(Off - 0x24u) * 8u;
    CSM_U32  Mask  = (Size == 1u) ? (0xFFu << Shift) : ((Size == 2u) ? (0xFFFFu << Shift) : 0xFFFFFFFFu);
    M->Pci.Gpe0En   = (M->Pci.Gpe0En & ~Mask) | ((Val << Shift) & Mask);
    AcpiPmUpdateSci (M);
  }
}

// ---------------------------------------------------------------------------
// i8042 PS/2 Keyboard & Mouse Controller (0x60/0x64, IRQ 1 / IRQ 12)
// ---------------------------------------------------------------------------

// PS/2 Set-1 -> Set-2 Scancode Translation Table (used when i8042 XLAT bit 6 == 0)
static const CSM_U8  sSet1ToSet2[128] = {
  0x00, 0x76, 0x16, 0x1E, 0x26, 0x25, 0x2E, 0x36,  // 0x00..0x07: -, Esc, 1..6
  0x3D, 0x3E, 0x46, 0x45, 0x4E, 0x55, 0x66, 0x0D,  // 0x08..0x0F: 7..=, Bksp, Tab
  0x15, 0x1D, 0x24, 0x2D, 0x2C, 0x35, 0x3C, 0x43,  // 0x10..0x17: Q..I
  0x44, 0x4D, 0x54, 0x5B, 0x5A, 0x14, 0x1C, 0x1B,  // 0x18..0x1F: O..Enter, LCtrl, A, S
  0x23, 0x2B, 0x34, 0x33, 0x3B, 0x42, 0x4B, 0x4C,  // 0x20..0x27: D..;
  0x52, 0x0E, 0x12, 0x5D, 0x1A, 0x22, 0x21, 0x2A,  // 0x28..0x2F: ', `, LShift, \, Z..V
  0x32, 0x31, 0x3A, 0x41, 0x49, 0x4A, 0x59, 0x7C,  // 0x30..0x37: B../, RShift, KP*
  0x11, 0x29, 0x58, 0x05, 0x06, 0x04, 0x0C, 0x03,  // 0x38..0x3F: LAlt, Space, Caps, F1..F5
  0x0B, 0x83, 0x0A, 0x01, 0x09, 0x77, 0x7E, 0x6C,  // 0x40..0x47: F6..F10, Num, Scroll, KP7/Home
  0x75, 0x7D, 0x7B, 0x6B, 0x73, 0x74, 0x79, 0x69,  // 0x48..0x4F: KP8..KP1
  0x72, 0x7A, 0x70, 0x71, 0x00, 0x00, 0x61, 0x78,  // 0x50..0x57: KP2..Del, -, -, <>, F11
  0x07, 0x00, 0x00, 0x1F, 0x27, 0x2F, 0x00, 0x00,  // 0x58..0x5F: F12, -, -, LWin, RWin, Menu
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

static void
Ps2UpdateIrq (
  CSM_MACHINE  *M
  )
{
  CSM_PS2_STATE  *P = &M->Ps2;

  if (P->OutCount == 0) {
    CsmIrqSet (M, 1u, CSM_FALSE);
    CsmIrqSet (M, 12u, CSM_FALSE);
    return;
  }

  if (P->OutAux[P->OutHead]) {
    CsmIrqSet (M, 1u, CSM_FALSE);
    if (P->Config & 0x02u) {
      CsmIrqSet (M, 12u, CSM_TRUE);
    }
  } else {
    CsmIrqSet (M, 12u, CSM_FALSE);
    if (P->Config & 0x01u) {
      CsmIrqSet (M, 1u, CSM_TRUE);
    }
  }
}

static void
Ps2PushByte (
  CSM_MACHINE  *M,
  CSM_U8       Byte,
  CSM_BOOL     IsAux
  )
{
  CSM_PS2_STATE  *P = &M->Ps2;
  CSM_BOOL       WasEmpty;

  if (P->OutCount >= CSM_PS2_QSIZE) {
    return;
  }

  WasEmpty             = (P->OutCount == 0);
  P->OutBuf[P->OutTail] = Byte;
  P->OutAux[P->OutTail] = IsAux ? 1u : 0u;
  P->OutTail            = (P->OutTail + 1u) % CSM_PS2_QSIZE;
  P->OutCount++;

  if (WasEmpty) {
    Ps2UpdateIrq (M);
  }
}

static CSM_U8
Ps2ReadStatus (
  CSM_MACHINE  *M
  )
{
  CSM_PS2_STATE  *P = &M->Ps2;
  CSM_U8         St = (CSM_U8)((P->Status & 0x1Cu) | 0x10u);

  if (P->OutCount > 0) {
    St |= 0x01u;  // OBF
    if (P->OutAux[P->OutHead]) {
      St |= 0x20u;  // AUXB
    }
  }
  return St;
}

static CSM_U8
Ps2ReadData (
  CSM_MACHINE  *M
  )
{
  CSM_PS2_STATE  *P = &M->Ps2;
  CSM_U8         Val;

  if (P->OutCount == 0) {
    return 0;
  }

  Val        = P->OutBuf[P->OutHead];
  P->OutHead = (P->OutHead + 1u) % CSM_PS2_QSIZE;
  P->OutCount--;

  // Drop lines before re-evaluating so edge-triggered IRQ 1/12 fires cleanly for next byte
  CsmIrqSet (M, 1u, CSM_FALSE);
  CsmIrqSet (M, 12u, CSM_FALSE);
  Ps2UpdateIrq (M);
  return Val;
}

static void
Ps2HandleKbdCmd (
  CSM_MACHINE  *M,
  CSM_U8       Val
  )
{
  CSM_PS2_STATE  *P = &M->Ps2;

  if (P->KbdExpectData != 0) {
    CSM_U8  Cmd = P->KbdExpectData;
    P->KbdExpectData = 0;

    if (Cmd == 0xF0u) {
      // Get / Set Scancode Set
      Ps2PushByte (M, 0xFAu, CSM_FALSE);
      if (Val == 0) {
        CSM_U8  Rep = P->KbdScanSet;
        if (P->Config & 0x40u) {
          Rep = (P->KbdScanSet == 2u) ? 0x41u : ((P->KbdScanSet == 1u) ? 0x43u : 0x3Fu);
        }
        Ps2PushByte (M, Rep, CSM_FALSE);
      } else if (Val >= 1u && Val <= 3u) {
        P->KbdScanSet = Val;
      }
      return;
    }
    // 0xED (LEDs), 0xF3 (Typematic)
    Ps2PushByte (M, 0xFAu, CSM_FALSE);
    return;
  }

  switch (Val) {
    case 0xED:  // Set LEDs
    case 0xF0:  // Get/Set Scancode Set
    case 0xF3:  // Set Typematic Rate/Delay
      P->KbdExpectData = Val;
      Ps2PushByte (M, 0xFAu, CSM_FALSE);
      break;

    case 0xEE:  // Echo
      Ps2PushByte (M, 0xEEu, CSM_FALSE);
      break;

    case 0xF2:  // Identify Keyboard (MF2: 0xAB, 0x83)
      Ps2PushByte (M, 0xFAu, CSM_FALSE);
      Ps2PushByte (M, 0xABu, CSM_FALSE);
      Ps2PushByte (M, 0x83u, CSM_FALSE);
      break;

    case 0xF4:  // Enable Scanning
      P->KbdScanning = CSM_TRUE;
      Ps2PushByte (M, 0xFAu, CSM_FALSE);
      break;

    case 0xF5:  // Disable Scanning
      P->KbdScanning = CSM_FALSE;
      Ps2PushByte (M, 0xFAu, CSM_FALSE);
      break;

    case 0xF6:  // Set Defaults
      P->KbdScanning = CSM_TRUE;
      P->KbdScanSet  = 2u;
      Ps2PushByte (M, 0xFAu, CSM_FALSE);
      break;

    case 0xFF:  // Reset & Self-Test
      P->KbdScanning = CSM_TRUE;
      P->KbdScanSet  = 2u;
      Ps2PushByte (M, 0xFAu, CSM_FALSE);
      Ps2PushByte (M, 0xAAu, CSM_FALSE);
      break;

    default:
      Ps2PushByte (M, 0xFAu, CSM_FALSE);
      break;
  }
}

static void
Ps2HandleMouseCmd (
  CSM_MACHINE  *M,
  CSM_U8       Val
  )
{
  CSM_PS2_STATE  *P = &M->Ps2;

  if (P->MouseExpectData != 0) {
    CSM_U8  Cmd = P->MouseExpectData;
    P->MouseExpectData = 0;

    if (Cmd == 0xF3u) {
      // Set Sample Rate + IntelliMouse magic knock (200, 100, 80 -> ID 0x03)
      P->MouseSampleRate = Val;
      if (P->MouseMagicIdx == 0u && Val == 200u) {
        P->MouseMagicIdx = 1u;
      } else if (P->MouseMagicIdx == 1u && Val == 100u) {
        P->MouseMagicIdx = 2u;
      } else if (P->MouseMagicIdx == 2u && Val == 80u) {
        P->MouseId       = 0x03u;
        P->MouseMagicIdx = 0u;
      } else {
        P->MouseMagicIdx = (Val == 200u) ? 1u : 0u;
      }
    }
    Ps2PushByte (M, 0xFAu, CSM_TRUE);
    return;
  }

  switch (Val) {
    case 0xE8:  // Set Resolution
    case 0xF3:  // Set Sample Rate
      P->MouseExpectData = Val;
      Ps2PushByte (M, 0xFAu, CSM_TRUE);
      break;

    case 0xE6:  // Scaling 1:1
    case 0xE7:  // Scaling 2:1
    case 0xEA:  // Set Stream Mode
    case 0xF0:  // Set Remote Mode
      Ps2PushByte (M, 0xFAu, CSM_TRUE);
      break;

    case 0xE9:  // Status Request
      Ps2PushByte (M, 0xFAu, CSM_TRUE);
      Ps2PushByte (M, P->MouseReporting ? 0x20u : 0x00u, CSM_TRUE);
      Ps2PushByte (M, 0x02u, CSM_TRUE);  // 4 counts/mm
      Ps2PushByte (M, P->MouseSampleRate, CSM_TRUE);
      break;

    case 0xEB:  // Read Data
      Ps2PushByte (M, 0xFAu, CSM_TRUE);
      Ps2PushByte (M, 0x08u, CSM_TRUE);
      Ps2PushByte (M, 0x00u, CSM_TRUE);
      Ps2PushByte (M, 0x00u, CSM_TRUE);
      if (P->MouseId == 0x03u) {
        Ps2PushByte (M, 0x00u, CSM_TRUE);
      }
      break;

    case 0xF2:  // Get Device ID
      Ps2PushByte (M, 0xFAu, CSM_TRUE);
      Ps2PushByte (M, P->MouseId, CSM_TRUE);
      break;

    case 0xF4:  // Enable Data Reporting
      P->MouseReporting = CSM_TRUE;
      Ps2PushByte (M, 0xFAu, CSM_TRUE);
      break;

    case 0xF5:  // Disable Data Reporting
      P->MouseReporting = CSM_FALSE;
      Ps2PushByte (M, 0xFAu, CSM_TRUE);
      break;

    case 0xF6:  // Set Defaults
      P->MouseReporting  = CSM_FALSE;
      P->MouseSampleRate = 100u;
      P->MouseId         = 0u;
      P->MouseMagicIdx   = 0u;
      Ps2PushByte (M, 0xFAu, CSM_TRUE);
      break;

    case 0xFF:  // Reset
      P->MouseReporting  = CSM_FALSE;
      P->MouseSampleRate = 100u;
      P->MouseId         = 0u;
      P->MouseMagicIdx   = 0u;
      Ps2PushByte (M, 0xFAu, CSM_TRUE);
      Ps2PushByte (M, 0xAAu, CSM_TRUE);
      Ps2PushByte (M, 0x00u, CSM_TRUE);
      break;

    default:
      Ps2PushByte (M, 0xFAu, CSM_TRUE);
      break;
  }
}

static void
Ps2WriteCmd (
  CSM_MACHINE  *M,
  CSM_U8       Val
  )
{
  CSM_PS2_STATE  *P = &M->Ps2;

  P->PendingCmd   = 0;
  P->WriteAuxNext = CSM_FALSE;

  switch (Val) {
    case 0x20:  // Read Controller Config Byte
      Ps2PushByte (M, P->Config, CSM_FALSE);
      break;

    case 0x60:  // Write Controller Config Byte
    case 0xD1:  // Write Controller Output Port
    case 0xD2:  // Write Keyboard Output Buffer
    case 0xD3:  // Write Mouse Output Buffer
      P->PendingCmd = Val;
      break;

    case 0xA7:  // Disable Mouse
      P->Config      |= 0x20u;
      P->MouseEnabled = CSM_FALSE;
      break;

    case 0xA8:  // Enable Mouse
      P->Config      &= (CSM_U8)(~0x20u);
      P->MouseEnabled = CSM_TRUE;
      break;

    case 0xA9:  // Test Mouse Port
      Ps2PushByte (M, 0x00u, CSM_FALSE);
      break;

    case 0xAA:  // Controller Self-Test
      P->Status |= 0x04u;
      P->Config |= 0x04u;
      Ps2PushByte (M, 0x55u, CSM_FALSE);
      break;

    case 0xAB:  // Test Keyboard Port
      Ps2PushByte (M, 0x00u, CSM_FALSE);
      break;

    case 0xAD:  // Disable Keyboard
      P->Config    |= 0x10u;
      P->KbdEnabled = CSM_FALSE;
      break;

    case 0xAE:  // Enable Keyboard
      P->Config    &= (CSM_U8)(~0x10u);
      P->KbdEnabled = CSM_TRUE;
      break;

    case 0xD0:  // Read Controller Output Port
      Ps2PushByte (M, (CSM_U8)(0x01u | (CsmCurCpu (M)->A20Enabled ? 0x02u : 0x00u)), CSM_FALSE);
      break;

    case 0xD4:  // Write Next Byte to Mouse
      P->WriteAuxNext = CSM_TRUE;
      break;

    case 0xFE:  // Pulse CPU Reset Line
      M->ExitReason = CSM_EXIT_REBOOT;
      M->Running    = CSM_FALSE;
      break;

    default:
      break;
  }
}

static void
Ps2WriteData (
  CSM_MACHINE  *M,
  CSM_U8       Val
  )
{
  CSM_PS2_STATE  *P = &M->Ps2;

  if (P->PendingCmd != 0) {
    CSM_U8  Cmd = P->PendingCmd;
    P->PendingCmd = 0;

    switch (Cmd) {
      case 0x60:  // Write Config Byte
        P->Config       = Val;
        P->KbdEnabled   = (Val & 0x10u) == 0;
        P->MouseEnabled = (Val & 0x20u) == 0;
        if (Val & 0x04u) {
          P->Status |= 0x04u;
        } else {
          P->Status &= (CSM_U8)(~0x04u);
        }
        Ps2UpdateIrq (M);
        break;

      case 0xD1:  // Write Output Port (bit 1 = A20, bit 0 == 0 -> reset)
        CsmSetA20All (M, (Val & 0x02u) ? 1u : 0u);
        if ((Val & 0x01u) == 0) {
          M->ExitReason = CSM_EXIT_REBOOT;
          M->Running    = CSM_FALSE;
        }
        break;

      case 0xD2:
        Ps2PushByte (M, Val, CSM_FALSE);
        break;

      case 0xD3:
        Ps2PushByte (M, Val, CSM_TRUE);
        break;

      default:
        break;
    }
    return;
  }

  if (P->WriteAuxNext) {
    P->WriteAuxNext = CSM_FALSE;
    Ps2HandleMouseCmd (M, Val);
    return;
  }

  Ps2HandleKbdCmd (M, Val);
}

void
CsmDevicesProcessInput (
  CSM_MACHINE            *M,
  const CSM_INPUT_EVENT  *Ev
  )
{
  if (!M || !Ev) {
    return;
  }

  switch (Ev->Kind) {
    case CSM_INPUT_EXIT_REQUEST:
      M->ExitReason = CSM_EXIT_USER_ESC;
      M->Running    = CSM_FALSE;
      return;

    case CSM_INPUT_KEY_DOWN:
    case CSM_INPUT_KEY_UP:
    {
      CSM_BOOL  IsDown = (Ev->Kind == CSM_INPUT_KEY_DOWN);
      CSM_U8    Sc     = (CSM_U8)(Ev->Param1 & 0x7Fu);
      CSM_BOOL  IsExt  = (Ev->Param1 & 0x100) != 0;
      CSM_U8    Ascii  = (CSM_U8)(Ev->Param2 & 0xFF);

      // Mirror key-down into BIOS/UEFI queue only when PS/2 IRQ1->INT 09h is NOT active
      // (UEFI boot modes or disabled PS/2), preventing duplicate characters in MS-DOS/Win9x!
      if (IsDown &&
          (M->ActiveBootMode != CSM_BOOT_LEGACY_BIOS || !M->Ps2.KbdEnabled || !M->Ps2.KbdScanning) &&
          M->Bios.KeyCount < 64u) {
        CSM_U16  KeyWord = (CSM_U16)(((CSM_U16)Sc << 8) | (CSM_U16)Ascii);
        M->Bios.KeyQueue[M->Bios.KeyTail] = KeyWord;
        M->Bios.KeyTail                   = (M->Bios.KeyTail + 1u) % 64u;
        M->Bios.KeyCount++;
      }

      if (!M->Ps2.KbdEnabled || !M->Ps2.KbdScanning || Sc == 0) {
        return;
      }

      if ((M->Ps2.Config & 0x40u) != 0 || M->Ps2.KbdScanSet == 1u) {
        // Set-1 output (i8042 translation ON)
        if (IsExt) {
          Ps2PushByte (M, 0xE0u, CSM_FALSE);
        }
        Ps2PushByte (M, IsDown ? Sc : (CSM_U8)(Sc | 0x80u), CSM_FALSE);
      } else {
        // Set-2 output (i8042 translation OFF)
        CSM_U8  S2 = sSet1ToSet2[Sc];
        if (S2 != 0) {
          if (IsExt) {
            Ps2PushByte (M, 0xE0u, CSM_FALSE);
          }
          if (!IsDown) {
            Ps2PushByte (M, 0xF0u, CSM_FALSE);
          }
          Ps2PushByte (M, S2, CSM_FALSE);
        }
      }
      return;
    }

    case CSM_INPUT_MOUSE_MOVE:
    {
      CSM_S32  Dx;
      CSM_S32  Dy;
      CSM_U8   Btns;
      CSM_S32  Wheel;
      CSM_U8   B0;

      // If guest configured the xHCI USB HID Absolute Tablet (Port 1, EP1 IN active),
      // route absolute pointer coordinates directly to xHCI without PS/2 double-move!
      if (!M->Host.DisableUsb) {
        CSM_BOOL  XhciTabletReady = CSM_FALSE;
        for (CSM_U32 sid = 1u; sid <= CSM_XHCI_MAX_SLOTS; sid++) {
          if (M->Xhci.Slots[sid].Enabled && M->Xhci.Slots[sid].RootPort == 1u &&
              M->Xhci.Slots[sid].Ep[3].Enabled) {
            XhciTabletReady = CSM_TRUE;
            break;
          }
        }
        if (XhciTabletReady) {
          CSM_S32  W = (M->Vga.Width > 0u) ? (CSM_S32)M->Vga.Width : 1024;
          CSM_S32  H = (M->Vga.Height > 0u) ? (CSM_S32)M->Vga.Height : 768;
          M->UsbTabletX += (Ev->Param1 * 32767) / W;
          M->UsbTabletY += (Ev->Param2 * 32767) / H;
          if (M->UsbTabletX < 0) M->UsbTabletX = 0;
          if (M->UsbTabletX > 32767) M->UsbTabletX = 32767;
          if (M->UsbTabletY < 0) M->UsbTabletY = 0;
          if (M->UsbTabletY > 32767) M->UsbTabletY = 32767;
          CSM_AU_BUS_OPS  XhciBus;
          CsmMakeAuBusOps (M, 2u, &XhciBus);
          CsmXhciFeedTablet (&M->Xhci, &XhciBus, (CSM_U16)M->UsbTabletX, (CSM_U16)M->UsbTabletY,
                             (CSM_U8)(Ev->Param3 & 0x07), (CSM_S8)Ev->Param4);
          return;
        }
      }

      if (!M->Ps2.MouseEnabled || !M->Ps2.MouseReporting) {
        return;
      }

      Dx    = Ev->Param1;
      Dy    = -Ev->Param2;  // PS/2 Y+ is upward
      Btns  = (CSM_U8)(Ev->Param3 & 0x07);
      Wheel = Ev->Param4;

      if (Dx < -255) { Dx = -255; }
      if (Dx > 255)  { Dx = 255;  }
      if (Dy < -255) { Dy = -255; }
      if (Dy > 255)  { Dy = 255;  }
      if (Wheel < -8) { Wheel = -8; }
      if (Wheel > 7)  { Wheel = 7;  }

      B0 = (CSM_U8)(0x08u | Btns | ((Dx < 0) ? 0x10u : 0u) | ((Dy < 0) ? 0x20u : 0u));
      Ps2PushByte (M, B0, CSM_TRUE);
      Ps2PushByte (M, (CSM_U8)(Dx & 0xFF), CSM_TRUE);
      Ps2PushByte (M, (CSM_U8)(Dy & 0xFF), CSM_TRUE);
      if (M->Ps2.MouseId == 0x03u) {
        Ps2PushByte (M, (CSM_U8)(Wheel & 0xFF), CSM_TRUE);
      }
      return;
    }

    default:
      return;
  }
}

// ---------------------------------------------------------------------------
// 16550A COM1 UART (0x3F8-0x3FF, IRQ 4)
// ---------------------------------------------------------------------------

static void
UartUpdateIrq (
  CSM_MACHINE  *M
  )
{
  CSM_UART_STATE  *U     = &M->Uart;
  CSM_U8          FifoFl = (U->Fcr & 0x01u) ? 0xC0u : 0x00u;

  if ((U->Ier & 0x01u) != 0 && U->RxCount > 0) {
    U->Iir = (CSM_U8)(FifoFl | 0x04u);  // Received Data Available
    CsmIrqSet (M, 4u, CSM_TRUE);
  } else if ((U->Ier & 0x02u) != 0 && (U->Lsr & 0x20u) != 0 && (U->Iir & 0x07u) == 0x02u) {
    U->Iir = (CSM_U8)(FifoFl | 0x02u);  // THRE
    CsmIrqSet (M, 4u, CSM_TRUE);
  } else {
    U->Iir = (CSM_U8)(FifoFl | 0x01u);  // No interrupt pending
    CsmIrqSet (M, 4u, CSM_FALSE);
  }
}

static void
UartPushRx (
  CSM_MACHINE  *M,
  CSM_U8       Byte
  )
{
  CSM_UART_STATE  *U = &M->Uart;

  if (U->RxCount >= 256u) {
    U->Lsr |= 0x02u;  // Overrun
    return;
  }
  U->RxBuf[U->RxTail] = Byte;
  U->RxTail           = (U->RxTail + 1u) & 0xFFu;
  U->RxCount++;
  U->Lsr |= 0x01u;  // DR
  UartUpdateIrq (M);
}

static void
UartTick (
  CSM_MACHINE  *M
  )
{
  CSM_U8  Byte;

  if (!M->Host.SerialIn) {
    return;
  }
  while (M->Uart.RxCount < 256u && M->Host.SerialIn (M->Host.Ctx, &Byte)) {
    UartPushRx (M, Byte);
  }
}

static CSM_U8
UartRead (
  CSM_MACHINE  *M,
  CSM_U8       Off
  )
{
  CSM_UART_STATE  *U = &M->Uart;

  if ((U->Lcr & 0x80u) != 0 && Off <= 1u) {
    return (Off == 0u) ? U->Dll : U->Dlm;
  }

  switch (Off) {
    case 0:  // RBR
      if (U->RxCount > 0) {
        U->Rbr    = U->RxBuf[U->RxHead];
        U->RxHead = (U->RxHead + 1u) & 0xFFu;
        U->RxCount--;
        if (U->RxCount == 0) {
          U->Lsr &= (CSM_U8)(~0x01u);
        }
        UartUpdateIrq (M);
      }
      return U->Rbr;

    case 1: return U->Ier;

    case 2:  // IIR (reading clears THRE pending)
    {
      CSM_U8  Val = U->Iir;
      if ((Val & 0x0Eu) == 0x02u) {
        U->Iir = (CSM_U8)((U->Iir & 0xC0u) | 0x01u);
        UartUpdateIrq (M);
      }
      return Val;
    }

    case 3: return U->Lcr;
    case 4: return U->Mcr;
    case 5:
    {
      CSM_U8  Val = U->Lsr;
      U->Lsr &= (CSM_U8)(~0x0Eu);  // Clear error bits on read
      return Val;
    }
    case 6: return U->Msr;
    case 7: return U->Scr;
    default: return 0xFFu;
  }
}

static void
UartWrite (
  CSM_MACHINE  *M,
  CSM_U8       Off,
  CSM_U8       Val
  )
{
  CSM_UART_STATE  *U = &M->Uart;

  if ((U->Lcr & 0x80u) != 0 && Off <= 1u) {
    if (Off == 0u) {
      U->Dll = Val;
    } else {
      U->Dlm = Val;
    }
    return;
  }

  switch (Off) {
    case 0:  // THR
      U->Thr  = Val;
      U->Lsr |= 0x60u;  // THRE | TEMT
      if (U->Mcr & 0x10u) {
        // Loopback mode
        UartPushRx (M, Val);
      } else if (M->Host.SerialOut) {
        M->Host.SerialOut (M->Host.Ctx, Val);
      }
      if (U->Ier & 0x02u) {
        U->Iir = (CSM_U8)((U->Fcr & 0x01u ? 0xC0u : 0x00u) | 0x02u);
      }
      UartUpdateIrq (M);
      break;

    case 1:  // IER
      U->Ier = Val & 0x0Fu;
      if ((U->Ier & 0x02u) != 0 && (U->Lsr & 0x20u) != 0) {
        U->Iir = (CSM_U8)((U->Fcr & 0x01u ? 0xC0u : 0x00u) | 0x02u);
      }
      UartUpdateIrq (M);
      break;

    case 2:  // FCR
      U->Fcr = Val;
      if (Val & 0x02u) {
        U->RxHead  = 0;
        U->RxTail  = 0;
        U->RxCount = 0;
        U->Lsr    &= (CSM_U8)(~0x01u);
      }
      UartUpdateIrq (M);
      break;

    case 3: U->Lcr = Val; break;
    case 4: U->Mcr = Val & 0x1Fu; break;
    case 7: U->Scr = Val; break;
    default: break;
  }
}

// ---------------------------------------------------------------------------
// VGA + Bochs VBE Dispi (0x3B0-0x3DF, 0x01CE/0x01CF) + 8x16 Text Renderer
// ---------------------------------------------------------------------------

// Standard 16-color VGA text palette (XRGB8888)
static const CSM_U32  sVgaTextPalette[16] = {
  0x00000000u, 0x000000AAu, 0x0000AA00u, 0x0000AAAAu,
  0x00AA0000u, 0x00AA00AAu, 0x00AA5500u, 0x00AAAAAAu,
  0x00555555u, 0x005555FFu, 0x0055FF55u, 0x0055FFFFu,
  0x00FF5555u, 0x00FF55FFu, 0x00FFFF55u, 0x00FFFFFFu
};

// Compact 8x8 ASCII font (0x20..0x7E), scaled cleanly 2x vertically to 8x16 cells
static const CSM_U8  sFont8x8[95][8] = {
  { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, // ' '
  { 0x18, 0x3C, 0x3C, 0x18, 0x18, 0x00, 0x18, 0x00 }, // '!'
  { 0x66, 0x66, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00 }, // '"'
  { 0x6C, 0x6C, 0xFE, 0x6C, 0xFE, 0x6C, 0x6C, 0x00 }, // '#'
  { 0x18, 0x7E, 0xC0, 0x7C, 0x06, 0xFC, 0x18, 0x00 }, // '$'
  { 0xC6, 0xCC, 0x18, 0x30, 0x66, 0xC6, 0x00, 0x00 }, // '%'
  { 0x38, 0x6C, 0x38, 0x76, 0xDC, 0xCC, 0x76, 0x00 }, // '&'
  { 0x18, 0x18, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00 }, // '''
  { 0x0C, 0x18, 0x30, 0x30, 0x30, 0x18, 0x0C, 0x00 }, // '('
  { 0x30, 0x18, 0x0C, 0x0C, 0x0C, 0x18, 0x30, 0x00 }, // ')'
  { 0x00, 0x66, 0x3C, 0xFF, 0x3C, 0x66, 0x00, 0x00 }, // '*'
  { 0x00, 0x18, 0x18, 0x7E, 0x18, 0x18, 0x00, 0x00 }, // '+'
  { 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x30 }, // ','
  { 0x00, 0x00, 0x00, 0x7E, 0x00, 0x00, 0x00, 0x00 }, // '-'
  { 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00 }, // '.'
  { 0x06, 0x0C, 0x18, 0x30, 0x60, 0xC0, 0x80, 0x00 }, // '/'
  { 0x7C, 0xC6, 0xCE, 0xDE, 0xF6, 0xE6, 0x7C, 0x00 }, // '0'
  { 0x18, 0x38, 0x78, 0x18, 0x18, 0x18, 0x7E, 0x00 }, // '1'
  { 0x7C, 0xC6, 0x06, 0x1C, 0x30, 0x60, 0xFE, 0x00 }, // '2'
  { 0x7C, 0xC6, 0x06, 0x3C, 0x06, 0xC6, 0x7C, 0x00 }, // '3'
  { 0x1C, 0x3C, 0x6C, 0xCC, 0xFE, 0x0C, 0x0C, 0x00 }, // '4'
  { 0xFE, 0xC0, 0xFC, 0x06, 0x06, 0xC6, 0x7C, 0x00 }, // '5'
  { 0x3C, 0x60, 0xC0, 0xFC, 0xC6, 0xC6, 0x7C, 0x00 }, // '6'
  { 0xFE, 0xC6, 0x0C, 0x18, 0x30, 0x30, 0x30, 0x00 }, // '7'
  { 0x7C, 0xC6, 0xC6, 0x7C, 0xC6, 0xC6, 0x7C, 0x00 }, // '8'
  { 0x7C, 0xC6, 0xC6, 0x7E, 0x06, 0x0C, 0x78, 0x00 }, // '9'
  { 0x00, 0x18, 0x18, 0x00, 0x18, 0x18, 0x00, 0x00 }, // ':'
  { 0x00, 0x18, 0x18, 0x00, 0x18, 0x18, 0x30, 0x00 }, // ';'
  { 0x0C, 0x18, 0x30, 0x60, 0x30, 0x18, 0x0C, 0x00 }, // '<'
  { 0x00, 0x00, 0x7E, 0x00, 0x7E, 0x00, 0x00, 0x00 }, // '='
  { 0x60, 0x30, 0x18, 0x0C, 0x18, 0x30, 0x60, 0x00 }, // '>'
  { 0x7C, 0xC6, 0x0C, 0x18, 0x18, 0x00, 0x18, 0x00 }, // '?'
  { 0x7C, 0xC6, 0xDE, 0xDE, 0xDC, 0xC0, 0x7C, 0x00 }, // '@'
  { 0x38, 0x6C, 0xC6, 0xC6, 0xFE, 0xC6, 0xC6, 0x00 }, // 'A'
  { 0xFC, 0x66, 0x66, 0x7C, 0x66, 0x66, 0xFC, 0x00 }, // 'B'
  { 0x3C, 0x66, 0xC0, 0xC0, 0xC0, 0x66, 0x3C, 0x00 }, // 'C'
  { 0xF8, 0x6C, 0x66, 0x66, 0x66, 0x6C, 0xF8, 0x00 }, // 'D'
  { 0xFE, 0x62, 0x68, 0x78, 0x68, 0x62, 0xFE, 0x00 }, // 'E'
  { 0xFE, 0x62, 0x68, 0x78, 0x68, 0x60, 0xF0, 0x00 }, // 'F'
  { 0x3C, 0x66, 0xC0, 0xCE, 0xC6, 0x66, 0x3E, 0x00 }, // 'G'
  { 0xC6, 0xC6, 0xC6, 0xFE, 0xC6, 0xC6, 0xC6, 0x00 }, // 'H'
  { 0x3C, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00 }, // 'I'
  { 0x1E, 0x0C, 0x0C, 0x0C, 0xCC, 0xCC, 0x78, 0x00 }, // 'J'
  { 0xE6, 0x66, 0x6C, 0x78, 0x6C, 0x66, 0xE6, 0x00 }, // 'K'
  { 0xF0, 0x60, 0x60, 0x60, 0x62, 0x66, 0xFE, 0x00 }, // 'L'
  { 0xC6, 0xEE, 0xFE, 0xFE, 0xD6, 0xC6, 0xC6, 0x00 }, // 'M'
  { 0xC6, 0xE6, 0xF6, 0xDE, 0xCE, 0xC6, 0xC6, 0x00 }, // 'N'
  { 0x7C, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0x7C, 0x00 }, // 'O'
  { 0xFC, 0x66, 0x66, 0x7C, 0x60, 0x60, 0xF0, 0x00 }, // 'P'
  { 0x7C, 0xC6, 0xC6, 0xC6, 0xD6, 0xDE, 0x7C, 0x06 }, // 'Q'
  { 0xFC, 0x66, 0x66, 0x7C, 0x6C, 0x66, 0xE6, 0x00 }, // 'R'
  { 0x7C, 0xC6, 0xE0, 0x7C, 0x0E, 0xC6, 0x7C, 0x00 }, // 'S'
  { 0x7E, 0x5A, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00 }, // 'T'
  { 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0x7C, 0x00 }, // 'U'
  { 0xC6, 0xC6, 0xC6, 0xC6, 0x6C, 0x38, 0x10, 0x00 }, // 'V'
  { 0xC6, 0xC6, 0xD6, 0xFE, 0xFE, 0xEE, 0xC6, 0x00 }, // 'W'
  { 0xC6, 0x6C, 0x38, 0x38, 0x6C, 0xC6, 0xC6, 0x00 }, // 'X'
  { 0x66, 0x66, 0x66, 0x3C, 0x18, 0x18, 0x3C, 0x00 }, // 'Y'
  { 0xFE, 0xC6, 0x8C, 0x18, 0x32, 0x66, 0xFE, 0x00 }, // 'Z'
  { 0x3C, 0x30, 0x30, 0x30, 0x30, 0x30, 0x3C, 0x00 }, // '['
  { 0xC0, 0x60, 0x30, 0x18, 0x0C, 0x06, 0x02, 0x00 }, // '\'
  { 0x3C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x3C, 0x00 }, // ']'
  { 0x10, 0x38, 0x6C, 0xC6, 0x00, 0x00, 0x00, 0x00 }, // '^'
  { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF }, // '_'
  { 0x30, 0x18, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00 }, // '`'
  { 0x00, 0x00, 0x78, 0x0C, 0x7C, 0xCC, 0x76, 0x00 }, // 'a'
  { 0xE0, 0x60, 0x7C, 0x66, 0x66, 0x66, 0xDC, 0x00 }, // 'b'
  { 0x00, 0x00, 0x7C, 0xC6, 0xC0, 0xC6, 0x7C, 0x00 }, // 'c'
  { 0x1C, 0x0C, 0x7C, 0xCC, 0xCC, 0xCC, 0x76, 0x00 }, // 'd'
  { 0x00, 0x00, 0x7C, 0xC6, 0xFE, 0xC0, 0x7C, 0x00 }, // 'e'
  { 0x38, 0x6C, 0x60, 0xF0, 0x60, 0x60, 0xF0, 0x00 }, // 'f'
  { 0x00, 0x00, 0x76, 0xCC, 0xCC, 0x7C, 0x0C, 0xF8 }, // 'g'
  { 0xE0, 0x60, 0x6C, 0x76, 0x66, 0x66, 0xE6, 0x00 }, // 'h'
  { 0x18, 0x00, 0x38, 0x18, 0x18, 0x18, 0x3C, 0x00 }, // 'i'
  { 0x0C, 0x00, 0x1C, 0x0C, 0x0C, 0xCC, 0xCC, 0x78 }, // 'j'
  { 0xE0, 0x60, 0x66, 0x6C, 0x78, 0x6C, 0xE6, 0x00 }, // 'k'
  { 0x38, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00 }, // 'l'
  { 0x00, 0x00, 0xCC, 0xFE, 0xFE, 0xD6, 0xC6, 0x00 }, // 'm'
  { 0x00, 0x00, 0xDC, 0x66, 0x66, 0x66, 0x66, 0x00 }, // 'n'
  { 0x00, 0x00, 0x7C, 0xC6, 0xC6, 0xC6, 0x7C, 0x00 }, // 'o'
  { 0x00, 0x00, 0xDC, 0x66, 0x66, 0x7C, 0x60, 0xF0 }, // 'p'
  { 0x00, 0x00, 0x76, 0xCC, 0xCC, 0x7C, 0x0C, 0x1E }, // 'q'
  { 0x00, 0x00, 0xDC, 0x76, 0x60, 0x60, 0xF0, 0x00 }, // 'r'
  { 0x00, 0x00, 0x7C, 0xC0, 0x7C, 0x06, 0xFC, 0x00 }, // 's'
  { 0x30, 0x30, 0x7C, 0x30, 0x30, 0x34, 0x18, 0x00 }, // 't'
  { 0x00, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0x76, 0x00 }, // 'u'
  { 0x00, 0x00, 0xC6, 0xC6, 0x6C, 0x38, 0x10, 0x00 }, // 'v'
  { 0x00, 0x00, 0xC6, 0xD6, 0xFE, 0xFE, 0x6C, 0x00 }, // 'w'
  { 0x00, 0x00, 0xC6, 0x6C, 0x38, 0x6C, 0xC6, 0x00 }, // 'x'
  { 0x00, 0x00, 0xC6, 0xC6, 0xC6, 0x7E, 0x06, 0xFC }, // 'y'
  { 0x00, 0x00, 0xFE, 0x8C, 0x18, 0x32, 0xFE, 0x00 }, // 'z'
  { 0x0E, 0x18, 0x18, 0x70, 0x18, 0x18, 0x0E, 0x00 }, // '{'
  { 0x18, 0x18, 0x18, 0x00, 0x18, 0x18, 0x18, 0x00 }, // '|'
  { 0x70, 0x18, 0x18, 0x0E, 0x18, 0x18, 0x70, 0x00 }, // '}'
  { 0x76, 0xDC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }  // '~'
};

void
CsmVgaSetMode (
  CSM_MACHINE  *M,
  CSM_U32      Width,
  CSM_U32      Height,
  CSM_U32      Bpp,
  CSM_BOOL     Vbe
  )
{
  if (!M) {
    return;
  }

  M->Vga.Width      = (Width > 0) ? Width : 640u;
  M->Vga.Height     = (Height > 0) ? Height : 400u;
  M->Vga.Bpp        = (Bpp > 0) ? Bpp : 32u;
  M->Vga.VbeEnabled = Vbe;
  M->Vga.Dirty      = CSM_TRUE;

  if (Vbe) {
    M->Vga.BgaRegs[1] = (CSM_U16)M->Vga.Width;
    M->Vga.BgaRegs[2] = (CSM_U16)M->Vga.Height;
    M->Vga.BgaRegs[3] = (CSM_U16)M->Vga.Bpp;
    M->Vga.BgaRegs[4] |= 0x41u;  // ENABLED | LFB_ENABLED
    if (M->Vga.BgaRegs[6] < M->Vga.Width) {
      M->Vga.BgaRegs[6] = (CSM_U16)M->Vga.Width;
    }
    if (M->Vga.BgaRegs[7] < M->Vga.Height) {
      M->Vga.BgaRegs[7] = (CSM_U16)M->Vga.Height;
    }
  }
}

CSM_U8
CsmVgaPlanarRead (
  CSM_MACHINE  *M,
  CSM_U32      Offset
  )
{
  CSM_VGA_STATE  *V;
  CSM_U32        Off;
  CSM_U8         P0, P1, P2, P3;
  CSM_U8         ReadMode;

  if (!M || !M->Vram) {
    return 0xFFu;
  }
  V   = &M->Vga;
  Off = Offset & 0xFFFFu;
  P0  = M->Vram[0x00000u + Off];
  P1  = M->Vram[0x10000u + Off];
  P2  = M->Vram[0x20000u + Off];
  P3  = M->Vram[0x30000u + Off];
  V->Latches[0] = P0;
  V->Latches[1] = P1;
  V->Latches[2] = P2;
  V->Latches[3] = P3;

  ReadMode = (V->Gc[5] >> 3) & 1u;
  if (ReadMode == 0u) {
    return V->Latches[V->Gc[4] & 3u];
  } else {
    // Read Mode 1: color compare
    CSM_U8  Cc  = V->Gc[2] & 0x0Fu;
    CSM_U8  Cdc = V->Gc[7] & 0x0Fu;
    CSM_U8  Res = 0xFFu;
    for (CSM_U32 p = 0; p < 4u; p++) {
      if (Cdc & (1u << p)) {
        CSM_U8  Match = (Cc & (1u << p)) ? V->Latches[p] : (CSM_U8)(~V->Latches[p]);
        Res &= Match;
      }
    }
    return Res;
  }
}

void
CsmVgaPlanarWrite (
  CSM_MACHINE  *M,
  CSM_U32      Offset,
  CSM_U8       Val
  )
{
  CSM_VGA_STATE  *V;
  CSM_U32        Off;
  CSM_U8         MapMask;
  CSM_U8         WriteMode;
  CSM_U8         Rot;
  CSM_U8         AluOp;
  CSM_U8         BitMask;
  CSM_U8         Sr;
  CSM_U8         EnSr;

  if (!M || !M->Vram) {
    return;
  }
  V         = &M->Vga;
  Off       = Offset & 0xFFFFu;
  MapMask   = V->Seq[2] & 0x0Fu;
  WriteMode = V->Gc[5] & 0x03u;
  Rot       = V->Gc[3] & 0x07u;
  AluOp     = (V->Gc[3] >> 3) & 0x03u;
  BitMask   = V->Gc[8];
  Sr        = V->Gc[0] & 0x0Fu;
  EnSr      = V->Gc[1] & 0x0Fu;

  for (CSM_U32 p = 0; p < 4u; p++) {
    if ((MapMask & (1u << p)) == 0u) {
      continue;
    }
    CSM_U8  Out = V->Latches[p];
    if (WriteMode == 1u) {
      Out = V->Latches[p];
    } else {
      CSM_U8  Data = Val;
      CSM_U8  Mask = BitMask;
      if (WriteMode == 0u) {
        if (Rot != 0u) {
          Data = (CSM_U8)((Val >> Rot) | (Val << (8u - Rot)));
        }
        if (EnSr & (1u << p)) {
          Data = (Sr & (1u << p)) ? 0xFFu : 0x00u;
        }
      } else if (WriteMode == 2u) {
        Data = (Val & (1u << p)) ? 0xFFu : 0x00u;
      } else {
        // Write Mode 3
        if (Rot != 0u) {
          Data = (CSM_U8)((Val >> Rot) | (Val << (8u - Rot)));
        }
        Mask = Data & BitMask;
        Data = (Sr & (1u << p)) ? 0xFFu : 0x00u;
      }
      if (AluOp == 1u) {
        Data &= V->Latches[p];
      } else if (AluOp == 2u) {
        Data |= V->Latches[p];
      } else if (AluOp == 3u) {
        Data ^= V->Latches[p];
      }
      Out = (CSM_U8)((Data & Mask) | (V->Latches[p] & (CSM_U8)(~Mask)));
    }
    M->Vram[(p << 16) + Off] = Out;
  }
  V->Dirty = CSM_TRUE;
}

void
CsmVgaPresentIfDirty (
  CSM_MACHINE  *M
  )
{
  CSM_U32  *Dst;
  CSM_U32  DstCap;

  if (!M || (!M->Vga.Dirty && !(M->Vga.VbeEnabled && M->Vga.LfbTlbMapped)) || !M->Host.PresentFb || !M->Vram) {
    return;
  }

  M->Vga.Dirty = CSM_FALSE;
  Dst          = (M->Vga.RenderBuf != NULL) ? M->Vga.RenderBuf : sVgaFallbackFb;
  DstCap       = (M->Vga.RenderBuf != NULL) ? M->Vga.RenderCapPixels : CSM_VGA_FALLBACK_PIXELS;

  if (M->Vga.VbeEnabled) {
    CSM_U32  W     = M->Vga.Width;
    CSM_U32  H     = M->Vga.Height;
    CSM_U32  Bpp   = M->Vga.Bpp;
    CSM_U32  VirtW = (M->Vga.BgaRegs[6] >= W) ? M->Vga.BgaRegs[6] : W;
    CSM_U32  XOff  = M->Vga.BgaRegs[8];
    CSM_U32  YOff  = M->Vga.BgaRegs[9];
    CSM_U32  BppBy = (Bpp + 7u) / 8u;
    CSM_U32  Y;
    CSM_U32  X;

    if (W == 0 || H == 0 || BppBy == 0) {
      return;
    }

    // Zero-copy fast path for 32-bpp XRGB8888 LFB when XOff==0 && YOff==0
    if (Bpp == 32u && XOff == 0 && YOff == 0) {
      if ((CSM_U64)VirtW * (CSM_U64)H * 4ULL <= CSM_GPA_LFB_SIZE) {
        M->Host.PresentFb (M->Host.Ctx, (const CSM_U32 *)M->Vram, W, H, VirtW);
        return;
      }
    }

    if ((CSM_U64)W * (CSM_U64)H > (CSM_U64)DstCap) {
      return;
    }

    for (Y = 0; Y < H; Y++) {
      CSM_U64  RowOff = (CSM_U64)(Y + YOff) * (CSM_U64)VirtW * (CSM_U64)BppBy +
                        (CSM_U64)XOff * (CSM_U64)BppBy;
      CSM_U32  *OutRow = Dst + Y * W;

      if (RowOff + (CSM_U64)W * (CSM_U64)BppBy > CSM_GPA_LFB_SIZE) {
        CsmZeroMem (OutRow, (CSM_SIZE)W * 4u);
        continue;
      }

      if (Bpp == 32u) {
        const CSM_U8  *Src = M->Vram + RowOff;
        for (X = 0; X < W; X++) {
          OutRow[X] = CsmReadLe32 (Src + X * 4u) & 0x00FFFFFFu;
        }
      } else if (Bpp == 24u) {
        const CSM_U8  *Src = M->Vram + RowOff;
        for (X = 0; X < W; X++) {
          CSM_U32  B = Src[X * 3u + 0u];
          CSM_U32  G = Src[X * 3u + 1u];
          CSM_U32  R = Src[X * 3u + 2u];
          OutRow[X]  = (R << 16) | (G << 8) | B;
        }
      } else if (Bpp == 16u) {
        const CSM_U8  *Src = M->Vram + RowOff;
        for (X = 0; X < W; X++) {
          CSM_U16  P = CsmReadLe16 (Src + X * 2u);
          CSM_U32  R = (((CSM_U32)(P >> 11) & 0x1Fu) * 255u) / 31u;
          CSM_U32  G = (((CSM_U32)(P >> 5)  & 0x3Fu) * 255u) / 63u;
          CSM_U32  B = (((CSM_U32)P         & 0x1Fu) * 255u) / 31u;
          OutRow[X]  = (R << 16) | (G << 8) | B;
        }
      } else if (Bpp == 15u) {
        const CSM_U8  *Src = M->Vram + RowOff;
        for (X = 0; X < W; X++) {
          CSM_U16  P = CsmReadLe16 (Src + X * 2u);
          CSM_U32  R = (((CSM_U32)(P >> 10) & 0x1Fu) * 255u) / 31u;
          CSM_U32  G = (((CSM_U32)(P >> 5)  & 0x1Fu) * 255u) / 31u;
          CSM_U32  B = (((CSM_U32)P         & 0x1Fu) * 255u) / 31u;
          OutRow[X]  = (R << 16) | (G << 8) | B;
        }
      } else if (Bpp == 8u) {
        const CSM_U8  *Src = M->Vram + RowOff;
        for (X = 0; X < W; X++) {
          CSM_U32  Idx = Src[X];
          CSM_U32  R   = (CSM_U32)(M->Vga.Palette[Idx * 3u + 0u] & 0x3Fu) << 2;
          CSM_U32  G   = (CSM_U32)(M->Vga.Palette[Idx * 3u + 1u] & 0x3Fu) << 2;
          CSM_U32  B   = (CSM_U32)(M->Vga.Palette[Idx * 3u + 2u] & 0x3Fu) << 2;
          OutRow[X]    = (R << 16) | (G << 8) | B;
        }
      }
    }

    M->Host.PresentFb (M->Host.Ctx, Dst, W, H, W);
    return;
  }

  // VGA Planar 640x480x16 (Mode 12h) or 320x200x256 (Mode 13h) when Graphics Mode bit is set
  if ((M->Vga.Gc[6] & 0x01u) != 0u) {
    if ((M->Vga.Gc[5] & 0x40u) != 0u) {
      // Mode 13h: 320x200x256 linear at M->Vram[0..63999]
      if (DstCap >= 320u * 200u) {
        for (CSM_U32 i = 0; i < 320u * 200u; i++) {
          CSM_U32  Idx = M->Vram[i];
          CSM_U32  R   = (CSM_U32)(M->Vga.Palette[Idx * 3u + 0u] & 0x3Fu) << 2;
          CSM_U32  G   = (CSM_U32)(M->Vga.Palette[Idx * 3u + 1u] & 0x3Fu) << 2;
          CSM_U32  B   = (CSM_U32)(M->Vga.Palette[Idx * 3u + 2u] & 0x3Fu) << 2;
          Dst[i]       = (R << 16) | (G << 8) | B;
        }
        M->Host.PresentFb (M->Host.Ctx, Dst, 320u, 200u, 320u);
      }
      return;
    }
    // Mode 12h: 640x480x16 planar (80 bytes/row x 480 rows across 4 planes)
    if (DstCap >= 640u * 480u) {
      CSM_U32  Pal16[16];
      CSM_BOOL DacSet = CSM_FALSE;
      for (CSM_U32 c = 0; c < 16u; c++) {
        CSM_U8   AIdx = M->Vga.Attr[c] & 0x3Fu;
        CSM_U32  R    = (CSM_U32)(M->Vga.Palette[(CSM_U32)AIdx * 3u + 0u] & 0x3Fu);
        CSM_U32  G    = (CSM_U32)(M->Vga.Palette[(CSM_U32)AIdx * 3u + 1u] & 0x3Fu);
        CSM_U32  B    = (CSM_U32)(M->Vga.Palette[(CSM_U32)AIdx * 3u + 2u] & 0x3Fu);
        if (R != 0 || G != 0 || B != 0) DacSet = CSM_TRUE;
        Pal16[c] = ((R << 2) << 16) | ((G << 2) << 8) | (B << 2);
      }
      if (!DacSet) {
        for (CSM_U32 c = 0; c < 16u; c++) {
          Pal16[c] = sVgaTextPalette[c];
        }
      }
      for (CSM_U32 Y = 0; Y < 480u; Y++) {
        CSM_U32  *OutRow = Dst + Y * 640u;
        CSM_U32  RowOff  = Y * 80u;
        for (CSM_U32 Bx = 0; Bx < 80u; Bx++) {
          CSM_U8  B0 = M->Vram[0x00000u + RowOff + Bx];
          CSM_U8  B1 = M->Vram[0x10000u + RowOff + Bx];
          CSM_U8  B2 = M->Vram[0x20000u + RowOff + Bx];
          CSM_U8  B3 = M->Vram[0x30000u + RowOff + Bx];
          for (CSM_U32 Bit = 0; Bit < 8u; Bit++) {
            CSM_U32  Sh  = 7u - Bit;
            CSM_U32  Col = ((B0 >> Sh) & 1u) |
                           (((B1 >> Sh) & 1u) << 1) |
                           (((B2 >> Sh) & 1u) << 2) |
                           (((B3 >> Sh) & 1u) << 3);
            OutRow[Bx * 8u + Bit] = Pal16[Col];
          }
        }
      }
      M->Host.PresentFb (M->Host.Ctx, Dst, 640u, 480u, 640u);
    }
    return;
  }

  // VGA 80x25 Text Mode at M->Vram + 0x18000 (0xB8000) -> 640x400 XRGB8888
  if (DstCap < 640u * 400u) {
    return;
  }
  {
    const CSM_U8  *TextMem  = M->Vram + 0x18000u;
    CSM_U16       CurPos    = (CSM_U16)(((CSM_U16)M->Vga.Crtc[0x0E] << 8) | M->Vga.Crtc[0x0F]);
    CSM_BOOL      CurHidden = (M->Vga.Crtc[0x0A] & 0x20u) != 0;
    CSM_U32       Row;
    CSM_U32       Col;

    for (Row = 0; Row < 25u; Row++) {
      for (Col = 0; Col < 80u; Col++) {
        CSM_U32       CellIdx = Row * 80u + Col;
        CSM_U8        Ch      = TextMem[CellIdx * 2u + 0u];
        CSM_U8        Attr    = TextMem[CellIdx * 2u + 1u];
        CSM_U32       Fg      = sVgaTextPalette[Attr & 0x0Fu];
        CSM_U32       Bg      = sVgaTextPalette[(Attr >> 4) & 0x0Fu];
        const CSM_U8  *Glyph  = (Ch >= 0x20u && Ch <= 0x7Eu) ? sFont8x8[Ch - 0x20u] : sFont8x8[0];
        CSM_BOOL      IsCur   = (!CurHidden && CellIdx == CurPos);
        CSM_U32       Gy;
        CSM_U32       Gx;

        for (Gy = 0; Gy < 16u; Gy++) {
          CSM_U8   Bits   = Glyph[Gy >> 1];
          CSM_U32  *Line  = Dst + (Row * 16u + Gy) * 640u + Col * 8u;
          CSM_BOOL CurRow = IsCur && (Gy >= 14u);

          for (Gx = 0; Gx < 8u; Gx++) {
            CSM_BOOL  Set = ((Bits & (0x80u >> Gx)) != 0) || CurRow;
            Line[Gx] = Set ? Fg : Bg;
          }
        }
      }
    }
    M->Host.PresentFb (M->Host.Ctx, Dst, 640u, 400u, 640u);
  }
}

static CSM_U32
VgaIoRead (
  CSM_MACHINE  *M,
  CSM_U16      Port
  )
{
  CSM_VGA_STATE  *V = &M->Vga;

  switch (Port) {
    case 0x01CE: return V->BgaIndex;
    case 0x01CF:
    case 0x01D0:
      if (V->BgaIndex == 0u) {
        return 0xB0C5u;
      }
      if (V->BgaIndex == 10u) {
        return (CSM_U32)(CSM_GPA_LFB_SIZE / 65536u);  // Video mem in 64K blocks (256 = 16 MiB)
      }
      if (V->BgaIndex < 16u) {
        return V->BgaRegs[V->BgaIndex];
      }
      return 0;

    case 0x03C0: return V->AttrIndex;
    case 0x03C1: return V->Attr[V->AttrIndex & 0x1Fu];
    case 0x03C2: return 0x10u;  // Input Status 0
    case 0x03C4: return V->SeqIndex;
    case 0x03C5: return V->Seq[V->SeqIndex & 0x0Fu];
    case 0x03C7: return 0x03u;  // DAC state
    case 0x03C8: return V->DacWriteIdx;
    case 0x03C9:
    {
      CSM_U8  Val = V->Palette[(CSM_U32)V->DacReadIdx * 3u + V->DacSub];
      V->DacSub++;
      if (V->DacSub >= 3u) {
        V->DacSub = 0;
        V->DacReadIdx++;
      }
      return Val;
    }
    case 0x03CC: return V->MiscOut;
    case 0x03CE: return V->GcIndex;
    case 0x03CF: return V->Gc[V->GcIndex & 0x0Fu];
    case 0x03B4:
    case 0x03D4: return V->CrtcIndex;
    case 0x03B5:
    case 0x03D5: return V->Crtc[V->CrtcIndex & 0x3Fu];
    case 0x03BA:
    case 0x03DA:
    {
      // Input Status #1: reset Attr flip-flop and synthesize 60 Hz VSync pulse
      CSM_U64  Phase = GetNowNs (M) % 16666667ULL;
      CSM_U8   Ret   = (Phase < 1000000ULL) ? 0x09u : 0x00u;
      V->AttrFlipFlop = CSM_FALSE;
      return Ret;
    }
    default:
      return 0xFFu;
  }
}

static void
VgaIoWrite (
  CSM_MACHINE  *M,
  CSM_U16      Port,
  CSM_U32      Val
  )
{
  CSM_VGA_STATE  *V = &M->Vga;

  switch (Port) {
    case 0x01CE:
      V->BgaIndex = (CSM_U16)(Val & 0xFFFFu);
      return;

    case 0x01CF:
    case 0x01D0:
      if (V->BgaIndex < 16u) {
        V->BgaRegs[V->BgaIndex] = (CSM_U16)(Val & 0xFFFFu);
        if (V->BgaIndex == 0u) {
          V->BgaRegs[0] = 0xB0C5u;
        } else if (V->BgaIndex == 4u) {
          // VBE_DISPI_INDEX_ENABLE
          if (Val & 0x0001u) {
            CSM_U32  W   = (V->BgaRegs[1] > 0) ? V->BgaRegs[1] : 640u;
            CSM_U32  H   = (V->BgaRegs[2] > 0) ? V->BgaRegs[2] : 480u;
            CSM_U32  Bpp = (V->BgaRegs[3] > 0) ? V->BgaRegs[3] : 32u;
            CsmVgaSetMode (M, W, H, Bpp, CSM_TRUE);
            if ((Val & 0x0080u) == 0 && M->Vram != NULL) {
              CSM_U64  Bytes = (CSM_U64)W * (CSM_U64)H * (CSM_U64)((Bpp + 7u) / 8u);
              if (Bytes > CSM_GPA_LFB_SIZE) {
                Bytes = CSM_GPA_LFB_SIZE;
              }
              CsmZeroMem (M->Vram, (CSM_SIZE)Bytes);
            }
          } else {
            CsmVgaSetMode (M, 640u, 400u, 32u, CSM_FALSE);
          }
        } else if (V->BgaIndex == 8u || V->BgaIndex == 9u) {
          V->Dirty = CSM_TRUE;
        }
      }
      return;

    case 0x03C0:
      if (!V->AttrFlipFlop) {
        V->AttrIndex = (CSM_U8)Val;
      } else {
        V->Attr[V->AttrIndex & 0x1Fu] = (CSM_U8)Val;
      }
      V->AttrFlipFlop = !V->AttrFlipFlop;
      return;

    case 0x03C2: V->MiscOut = (CSM_U8)Val; return;
    case 0x03C4: V->SeqIndex = (CSM_U8)Val; return;
    case 0x03C5: V->Seq[V->SeqIndex & 0x0Fu] = (CSM_U8)Val; return;
    case 0x03C7: V->DacReadIdx = (CSM_U8)Val; V->DacSub = 0; return;
    case 0x03C8: V->DacWriteIdx = (CSM_U8)Val; V->DacSub = 0; return;
    case 0x03C9:
      V->Palette[(CSM_U32)V->DacWriteIdx * 3u + V->DacSub] = (CSM_U8)(Val & 0x3Fu);
      V->DacSub++;
      if (V->DacSub >= 3u) {
        V->DacSub = 0;
        V->DacWriteIdx++;
      }
      V->Dirty = CSM_TRUE;
      return;
    case 0x03CE: V->GcIndex = (CSM_U8)Val; return;
    case 0x03CF: V->Gc[V->GcIndex & 0x0Fu] = (CSM_U8)Val; return;
    case 0x03B4:
    case 0x03D4: V->CrtcIndex = (CSM_U8)Val; return;
    case 0x03B5:
    case 0x03D5:
      V->Crtc[V->CrtcIndex & 0x3Fu] = (CSM_U8)Val;
      if (V->CrtcIndex == 0x0Eu || V->CrtcIndex == 0x0Fu) {
        V->Dirty = CSM_TRUE;
      }
      return;
    default:
      return;
  }
}

// ---------------------------------------------------------------------------
// Top-Level x86 I/O Port Dispatch (CsmIoRead / CsmIoWrite)
// ---------------------------------------------------------------------------

static CSM_U32
CsmIoReadUnlocked (
  CSM_MACHINE  *M,
  CSM_U16      Port,
  CSM_U32      Size
  )
{
  CSM_U16  BmBase;

  if (!M) {
    return 0xFFFFFFFFu;
  }

  // Dual 8259A PIC
  if (Port == 0x0020u || Port == 0x0021u) {
    return PicIoRead (M, CSM_FALSE, Port == 0x0021u);
  }
  if (Port == 0x00A0u || Port == 0x00A1u) {
    return PicIoRead (M, CSM_TRUE, Port == 0x00A1u);
  }
  if (Port == 0x04D0u) {
    return M->Pic.Master.Elcr;
  }
  if (Port == 0x04D1u) {
    return M->Pic.Slave.Elcr;
  }

  // 8254 PIT & Port 0x61
  if (Port >= 0x0040u && Port <= 0x0042u) {
    return PitIoRead (M, (CSM_U8)(Port - 0x0040u));
  }
  if (Port == 0x0061u) {
    return Port61Read (M);
  }

  // i8042 PS/2 Controller
  if (Port == 0x0060u) {
    return Ps2ReadData (M);
  }
  if (Port == 0x0064u) {
    return Ps2ReadStatus (M);
  }

  // CMOS / RTC
  if (Port == 0x0070u || Port == 0x0071u) {
    return RtcIoRead (M, Port);
  }

  // POST / Delay port
  if (Port == 0x0080u) {
    return 0;
  }

  // Fast A20 / System Control Port A
  if (Port == 0x0092u) {
    return CsmCurCpu (M)->A20Enabled ? 0x02u : 0x00u;
  }

  // SMI Command Port
  if (Port == 0x00B2u || Port == 0x00B3u) {
    return 0;
  }

  // Hypercall / Debug ports
  if (Port == CSM_HYPERCALL_PORT_BIOS) {
    return 0xE9u;
  }
  if (Port == CSM_HYPERCALL_PORT_UEFI) {
    return 0xEAu;
  }

  // Legacy PIIX3 IDE/ATAPI (Primary & Secondary)
  if ((Port >= 0x01F0u && Port <= 0x01F7u) || Port == 0x03F6u || Port == 0x03F7u ||
      (Port >= 0x0170u && Port <= 0x0177u) || Port == 0x0376u || Port == 0x0377u)
  {
    return CsmIdeIoRead (M, Port, Size);
  }

  // Legacy Sound Blaster 16 (0x0220..0x022F) & AdLib OPL2/3 (0x0388..0x038B)
  if (!M->Host.DisableAudio &&
      ((Port >= CSM_PIO_SB16_BASE && Port < CSM_PIO_SB16_BASE + CSM_PIO_SB16_SIZE) ||
       (Port >= CSM_PIO_OPL_BASE  && Port < CSM_PIO_OPL_BASE  + CSM_PIO_OPL_SIZE)))
  {
    CSM_AU_BUS_OPS  SbBus;
    CsmMakeAuBusOps (M, 5u, &SbBus);
    return CsmSb16IoRead (&M->Sb16, &SbBus, Port);
  }

  // Bochs VBE Dispi + Legacy VGA
  if (Port == 0x01CEu || Port == 0x01CFu || Port == 0x01D0u) {
    return VgaIoRead (M, Port);
  }
  if (Port >= 0x03B0u && Port <= 0x03DFu) {
    if (Size == 2u) {
      CSM_U32  Lo = VgaIoRead (M, Port) & 0xFFu;
      CSM_U32  Hi = VgaIoRead (M, (CSM_U16)(Port + 1u)) & 0xFFu;
      return Lo | (Hi << 8);
    }
    return VgaIoRead (M, Port);
  }

  // 16550A COM1 UART
  if (Port >= 0x03F8u && Port <= 0x03FFu) {
    return UartRead (M, (CSM_U8)(Port - 0x03F8u));
  }

  // PIIX4 ACPI PM I/O (0x0600-0x063F)
  if (Port >= 0x0600u && Port <= 0x063Fu) {
    return AcpiPmRead (M, (CSM_U16)(Port - 0x0600u), Size);
  }

  // PCI Configuration Space (0xCF8 / 0xCFC..0xCFF) & PCI Reset (0xCF9)
  if (Port == 0x0CF8u) {
    return M->Pci.CfgAddr;
  }
  if (Port == 0x0CF9u) {
    return 0;
  }
  if (Port >= 0x0CFCu && Port <= 0x0CFFu) {
    return PciCfgRead (M, Port, Size);
  }

  // Bus Master IDE I/O (dynamic BAR4 of 00:01.1, default 0xC000-0xC00F)
  BmBase = PciGetIdeBmBase (M);
  if (BmBase != 0 && Port >= BmBase && Port < (CSM_U16)(BmBase + 16u)) {
    return CsmIdeBmRead (M, (CSM_U16)(Port - BmBase), Size);
  }

  // PIIX3 UHCI USB 1.1 I/O (BAR4 of 00:01.2, default 0xC040..0xC05F)
  if (!M->Host.DisableUsb && M->UhciIoBase != 0 &&
      Port >= M->UhciIoBase && Port < (CSM_U16)(M->UhciIoBase + CSM_PIO_UHCI_SIZE))
  {
    return CsmUhciIoRead (&M->Uhci, (CSM_U16)(Port - M->UhciIoBase), Size);
  }

  // Intel 82540EM e1000 Indirect I/O (BAR1 of 00:03.0, default 0xC080..0xC0BF)
  if (!M->Host.DisableNic && M->E1000IoBase != 0 &&
      Port >= M->E1000IoBase && Port < (CSM_U16)(M->E1000IoBase + CSM_PIO_E1000_SIZE))
  {
    CSM_NET_BUS_OPS  NetBus;
    CsmMakeNetBusOps (M, &NetBus);
    return CsmE1000IoRead (&M->E1000, &M->Host.Net, &NetBus,
                           (CSM_U16)(Port - M->E1000IoBase), Size);
  }

  return 0xFFFFFFFFu;
}

CSM_U32
CsmIoRead (
  CSM_MACHINE  *M,
  CSM_U16      Port,
  CSM_U32      Size
  )
{
  CSM_U32  Val;
  if (!M) {
    return 0xFFFFFFFFu;
  }
  CsmDevLock (M);
  Val = CsmIoReadUnlocked (M, Port, Size);
  CsmDevUnlock (M);
  return Val;
}

static void
CsmIoWriteUnlocked (
  CSM_MACHINE  *M,
  CSM_U16      Port,
  CSM_U32      Size,
  CSM_U32      Val
  )
{
  CSM_U16  BmBase;

  if (!M) {
    return;
  }

  // Dual 8259A PIC
  if (Port == 0x0020u || Port == 0x0021u) {
    PicIoWrite (M, CSM_FALSE, Port == 0x0021u, (CSM_U8)Val);
    return;
  }
  if (Port == 0x00A0u || Port == 0x00A1u) {
    PicIoWrite (M, CSM_TRUE, Port == 0x00A1u, (CSM_U8)Val);
    return;
  }
  if (Port == 0x04D0u) {
    M->Pic.Master.Elcr = (CSM_U8)(Val & 0xF8u);
    return;
  }
  if (Port == 0x04D1u) {
    M->Pic.Slave.Elcr = (CSM_U8)(Val & 0xDEu);
    return;
  }

  // 8254 PIT & Port 0x61
  if (Port >= 0x0040u && Port <= 0x0043u) {
    PitIoWrite (M, Port, (CSM_U8)Val);
    return;
  }
  if (Port == 0x0061u) {
    Port61Write (M, (CSM_U8)Val);
    return;
  }

  // i8042 PS/2 Controller
  if (Port == 0x0060u) {
    Ps2WriteData (M, (CSM_U8)Val);
    return;
  }
  if (Port == 0x0064u) {
    Ps2WriteCmd (M, (CSM_U8)Val);
    return;
  }

  // CMOS / RTC
  if (Port == 0x0070u || Port == 0x0071u) {
    RtcIoWrite (M, Port, (CSM_U8)Val);
    return;
  }

  // POST / Delay port
  if (Port == 0x0080u) {
    return;
  }

  // Fast A20 / Fast Reset (Port 0x92)
  if (Port == 0x0092u) {
    CsmSetA20All (M, (Val & 0x02u) ? 1u : 0u);
    if (Val & 0x01u) {
      M->ExitReason = CSM_EXIT_REBOOT;
      M->Running    = CSM_FALSE;
    }
    return;
  }

  // ACPI SMI_CMD (0xB2)
  if (Port == 0x00B2u) {
    if ((Val & 0xFFu) == 0xF1u) {
      M->Pci.Pm1Cnt |= 0x0001u;   // ACPI_ENABLE -> SCI_EN = 1
      AcpiPmUpdateSci (M);
    } else if ((Val & 0xFFu) == 0xF0u) {
      M->Pci.Pm1Cnt &= ~0x0001u;  // ACPI_DISABLE -> SCI_EN = 0
      AcpiPmUpdateSci (M);
    }
    return;
  }
  if (Port == 0x00B3u) {
    return;
  }

  // Hypercall Ports: 0x00E9 (BIOS hypercall / Bochs debug), 0x00EA (UEFI hypercall)
  if (Port == CSM_HYPERCALL_PORT_BIOS) {
    CsmBiosHypercall (M, Val);
    return;
  }
  if (Port == CSM_HYPERCALL_PORT_UEFI) {
    CsmUefiHypercall (M, Val);
    return;
  }

  // Legacy PXE Option ROM / UNDI Real-Mode Hypercall Trap (0x0518)
  if (Port == CSM_PIO_PXE_TRAP && !M->Host.DisablePxe && !M->Host.DisableNic) {
    CSM_CPU_STATE    *Cpu = CsmCurCpu (M);
    CSM_NET_BUS_OPS  NetBus;
    CSM_U16          Ax = (CSM_U16)(Cpu->Regs[X86_RAX] & 0xFFFFu);
    CsmMakeNetBusOps (M, &NetBus);
    CsmPxeHandleTrap (
      &M->Pxe,
      &M->Host.Net,
      &NetBus,
      (CSM_U8)(Val & 0xFFu),
      &Ax,
      (CSM_U16)(Cpu->Regs[X86_RBX] & 0xFFFFu),
      Cpu->Seg[X86_SEG_ES].Selector,
      (CSM_U16)(Cpu->Regs[X86_RDI] & 0xFFFFu),
      Cpu->Seg[X86_SEG_SS].Selector,
      (CSM_U16)(Cpu->Regs[X86_RSP] & 0xFFFFu)
      );
    Cpu->Regs[X86_RAX] = (Cpu->Regs[X86_RAX] & ~0xFFFFULL) | (CSM_U64)Ax;
    return;
  }

  // Legacy Sound Blaster 16 (0x0220..0x022F) & AdLib OPL2/3 (0x0388..0x038B)
  if (!M->Host.DisableAudio &&
      ((Port >= CSM_PIO_SB16_BASE && Port < CSM_PIO_SB16_BASE + CSM_PIO_SB16_SIZE) ||
       (Port >= CSM_PIO_OPL_BASE  && Port < CSM_PIO_OPL_BASE  + CSM_PIO_OPL_SIZE)))
  {
    CSM_AU_BUS_OPS  SbBus;
    CsmMakeAuBusOps (M, 5u, &SbBus);
    CsmSb16IoWrite (&M->Sb16, &SbBus, Port, (CSM_U8)(Val & 0xFFu));
    return;
  }

  // Legacy PIIX3 IDE/ATAPI (Primary & Secondary)
  if ((Port >= 0x01F0u && Port <= 0x01F7u) || Port == 0x03F6u || Port == 0x03F7u ||
      (Port >= 0x0170u && Port <= 0x0177u) || Port == 0x0376u || Port == 0x0377u)
  {
    CsmIdeIoWrite (M, Port, Size, Val);
    return;
  }

  // Bochs VBE Dispi + Legacy VGA
  if (Port == 0x01CEu || Port == 0x01CFu || Port == 0x01D0u) {
    VgaIoWrite (M, Port, Val);
    return;
  }
  if (Port >= 0x03B0u && Port <= 0x03DFu) {
    if (Size == 2u) {
      VgaIoWrite (M, Port, Val & 0xFFu);
      VgaIoWrite (M, (CSM_U16)(Port + 1u), (Val >> 8) & 0xFFu);
    } else if (Size == 4u) {
      VgaIoWrite (M, Port, Val & 0xFFu);
      VgaIoWrite (M, (CSM_U16)(Port + 1u), (Val >> 8) & 0xFFu);
      VgaIoWrite (M, (CSM_U16)(Port + 2u), (Val >> 16) & 0xFFu);
      VgaIoWrite (M, (CSM_U16)(Port + 3u), (Val >> 24) & 0xFFu);
    } else {
      VgaIoWrite (M, Port, Val);
    }
    return;
  }

  // 16550A COM1 UART
  if (Port >= 0x03F8u && Port <= 0x03FFu) {
    UartWrite (M, (CSM_U8)(Port - 0x03F8u), (CSM_U8)Val);
    return;
  }

  // PIIX4 ACPI PM I/O (0x0600-0x063F)
  if (Port >= 0x0600u && Port <= 0x063Fu) {
    AcpiPmWrite (M, (CSM_U16)(Port - 0x0600u), Size, Val);
    return;
  }

  // PCI Config Address (0xCF8) & PCI Reset (0xCF9) & PCI Config Data (0xCFC..0xCFF)
  if (Port == 0x0CF8u && Size == 4u) {
    M->Pci.CfgAddr = Val;
    return;
  }
  if (Port == 0x0CF9u) {
    if (Val & 0x04u) {
      M->ExitReason = CSM_EXIT_REBOOT;
      M->Running    = CSM_FALSE;
    }
    return;
  }
  if (Port >= 0x0CFCu && Port <= 0x0CFFu) {
    PciCfgWrite (M, Port, Size, Val);
    return;
  }

  // Bus Master IDE I/O
  BmBase = PciGetIdeBmBase (M);
  if (BmBase != 0 && Port >= BmBase && Port < (CSM_U16)(BmBase + 16u)) {
    CsmIdeBmWrite (M, (CSM_U16)(Port - BmBase), Size, Val);
    return;
  }

  // PIIX3 UHCI USB 1.1 I/O (BAR4 of 00:01.2, default 0xC040..0xC05F)
  if (!M->Host.DisableUsb && M->UhciIoBase != 0 &&
      Port >= M->UhciIoBase && Port < (CSM_U16)(M->UhciIoBase + CSM_PIO_UHCI_SIZE))
  {
    CSM_AU_BUS_OPS  UhciBus;
    CsmMakeAuBusOps (M, 3u, &UhciBus);
    CsmUhciIoWrite (&M->Uhci, &UhciBus, (CSM_U16)(Port - M->UhciIoBase), Size, Val);
    return;
  }

  // Intel 82540EM e1000 Indirect I/O (BAR1 of 00:03.0, default 0xC080..0xC0BF)
  if (!M->Host.DisableNic && M->E1000IoBase != 0 &&
      Port >= M->E1000IoBase && Port < (CSM_U16)(M->E1000IoBase + CSM_PIO_E1000_SIZE))
  {
    CSM_NET_BUS_OPS  NetBus;
    CsmMakeNetBusOps (M, &NetBus);
    CsmE1000IoWrite (&M->E1000, &M->Host.Net, &NetBus,
                     (CSM_U16)(Port - M->E1000IoBase), Size, Val);
    return;
  }
}

void
CsmIoWrite (
  CSM_MACHINE  *M,
  CSM_U16      Port,
  CSM_U32      Size,
  CSM_U32      Val
  )
{
  if (!M) {
    return;
  }
  CsmDevLock (M);
  CsmIoWriteUnlocked (M, Port, Size, Val);
  CsmDevUnlock (M);
}

// ---------------------------------------------------------------------------
// Initialization & Periodic Device Tick
// ---------------------------------------------------------------------------

void
CsmDevicesInit (
  CSM_MACHINE  *M
  )
{
  CSM_U64      NowNs;
  CSM_U32      *SavedRenderBuf;
  CSM_U32      SavedRenderCap;
  CSM_U32      I;
  CSM_U64      ExtKb;
  CSM_U64      Above16M64K;
  CSM_U64      High64K;
  CSM_PCI_DEV  *D;

  if (!M) {
    return;
  }

  NowNs          = GetNowNs (M);
  sSimNowNs      = NowNs;
  SavedRenderBuf = M->Vga.RenderBuf;
  SavedRenderCap = M->Vga.RenderCapPixels;

  CsmZeroMem (&M->Pic, sizeof (M->Pic));
  CsmZeroMem (&M->Pit, sizeof (M->Pit));
  CsmZeroMem (&M->Rtc, sizeof (M->Rtc));
  CsmZeroMem (&M->Lapic, sizeof (M->Lapic));
  CsmZeroMem (&M->IoApic, sizeof (M->IoApic));
  CsmZeroMem (&M->Hpet, sizeof (M->Hpet));
  CsmZeroMem (&M->Pci, sizeof (M->Pci));
  CsmZeroMem (&M->Ps2, sizeof (M->Ps2));
  CsmZeroMem (&M->Uart, sizeof (M->Uart));
  CsmZeroMem (&M->Vga, sizeof (M->Vga));
  CsmZeroMem (M->IrqSrcMask, sizeof (M->IrqSrcMask));
  M->LastDevTickNs = NowNs;
  M->UsbTabletX    = 16384;
  M->UsbTabletY    = 16384;
  M->UsbKbdMods    = 0u;
  CsmZeroMem (M->UsbKbdKeys, sizeof (M->UsbKbdKeys));
  M->E1000MmioBase = CSM_GPA_E1000_MMIO_BASE;
  M->E1000IoBase   = CSM_PIO_E1000_BASE;
  M->HdaMmioBase   = CSM_GPA_HDA_MMIO_BASE;
  M->XhciMmioBase  = CSM_GPA_XHCI_MMIO_BASE;
  M->UhciIoBase    = CSM_PIO_UHCI_BASE;

  // --- Dual 8259A PIC ---
  M->Pic.Master.VectorOffset = 0x08u;
  M->Pic.Slave.VectorOffset  = 0x70u;
  M->Pic.Master.Elcr         = 0x00u;
  M->Pic.Slave.Elcr          = 0x0Eu;  // IRQs 9, 10, 11 level-triggered

  // --- I/O APIC ---
  M->IoApic.Id = 0x00000000u;
  for (I = 0; I < 24u; I++) {
    M->IoApic.Redir[I] = (1ULL << 16);  // Masked at reset
  }

  // --- Local APIC ---
  M->Lapic.Id         = 0x00000000u;
  M->Lapic.Dfr        = 0xFFFFFFFFu;
  M->Lapic.Svr        = 0x000000FFu;    // Software-disabled (bit 8 == 0) at reset
  M->Lapic.LvtTimer   = 0x00010000u;
  M->Lapic.LvtThermal = 0x00010000u;
  M->Lapic.LvtPerf    = 0x00010000u;
  M->Lapic.LvtLint0   = 0x00010000u;
  M->Lapic.LvtLint1   = 0x00010000u;
  M->Lapic.LvtError   = 0x00010000u;
  M->Lapic.TimerDcr   = 0x0000000Bu;    // Divide by 1

  // --- 8254 PIT ---
  for (I = 0; I < 3u; I++) {
    M->Pit.Chan[I].Reload     = 0;      // 65536 (~18.2 Hz)
    M->Pit.Chan[I].Mode       = 2u;
    M->Pit.Chan[I].AccessMode = 3u;
    M->Pit.Chan[I].ReadLo     = 1u;
    M->Pit.Chan[I].WriteLo    = 1u;
    M->Pit.Chan[I].Gate       = (I == 2u) ? 0u : 1u;
    M->Pit.Chan[I].Out        = 1u;
    M->Pit.Chan[I].StartNs    = NowNs;
    M->Pit.Chan[I].LastTickNs = NowNs;
  }

  // --- HPET ---
  M->Hpet.StartNs = NowNs;
  for (I = 0; I < 3u; I++) {
    M->Hpet.TimerCfg[I] = CSM_HPET_ROUTE_CAP | (1ULL << 5) | ((I == 0u) ? (1ULL << 4) : 0ULL);
    M->Hpet.TimerCmp[I] = 0xFFFFFFFFFFFFFFFFULL;
  }

  // --- MC146818 CMOS / RTC ---
  M->Rtc.Cmos[0x0A]     = 0x26u;        // 32.768 kHz, 1024 Hz periodic rate
  M->Rtc.Cmos[0x0B]     = 0x02u;        // 24-hour BCD mode
  M->Rtc.Cmos[0x0D]     = 0x80u;        // Battery good
  M->Rtc.Cmos[0x14]     = 0x02u;        // FPU present
  // Base 640K
  M->Rtc.Cmos[0x15]     = 0x80u;
  M->Rtc.Cmos[0x16]     = 0x02u;
  // Extended RAM above 1M in KB (clamped to 65535)
  ExtKb = (M->LowRamSize > 0x100000ULL) ? ((M->LowRamSize - 0x100000ULL) / 1024ULL) : 0ULL;
  if (ExtKb > 0xFFFFULL) {
    ExtKb = 0xFFFFULL;
  }
  M->Rtc.Cmos[0x17]     = (CSM_U8)(ExtKb & 0xFFu);
  M->Rtc.Cmos[0x18]     = (CSM_U8)((ExtKb >> 8) & 0xFFu);
  M->Rtc.Cmos[0x30]     = M->Rtc.Cmos[0x17];
  M->Rtc.Cmos[0x31]     = M->Rtc.Cmos[0x18];
  // RAM above 16M in 64K units
  Above16M64K = (M->LowRamSize > 0x1000000ULL) ? ((M->LowRamSize - 0x1000000ULL) / 65536ULL) : 0ULL;
  if (Above16M64K > 0xFFFFULL) {
    Above16M64K = 0xFFFFULL;
  }
  M->Rtc.Cmos[0x34]     = (CSM_U8)(Above16M64K & 0xFFu);
  M->Rtc.Cmos[0x35]     = (CSM_U8)((Above16M64K >> 8) & 0xFFu);
  // RAM above 4G in 64K units
  High64K               = M->HighRamSize / 65536ULL;
  M->Rtc.Cmos[0x5B]     = (CSM_U8)(High64K & 0xFFu);
  M->Rtc.Cmos[0x5C]     = (CSM_U8)((High64K >> 8) & 0xFFu);
  M->Rtc.Cmos[0x5D]     = (CSM_U8)((High64K >> 16) & 0xFFu);
  M->Rtc.LastPeriodicNs = NowNs;
  M->Rtc.LastSecondNs   = NowNs;
  RtcRefreshWallClock (M);

  // --- PCI Bus Devices ---
  M->Pci.PmStartNs = NowNs;

  // 00:00.0 Intel i440FX Host Bridge
  D = PciAddDev (M, 0x00, 0, 0x8086, 0x1237, 0x02, 0x06, 0x00, 0x00, 0x00);
  if (D) {
    CsmWriteLe16 (D->Cfg + 0x04, 0x0006u);  // Mem | BusMaster
  }

  // 00:01.0 Intel PIIX3 ISA Bridge (Multi-function 0x80)
  D = PciAddDev (M, 0x01, 0, 0x8086, 0x7000, 0x00, 0x06, 0x01, 0x00, 0x80);
  if (D) {
    CsmWriteLe16 (D->Cfg + 0x04, 0x0007u);
    D->Cfg[0x60] = 11u;  // PIRQA
    D->Cfg[0x61] = 10u;  // PIRQB
    D->Cfg[0x62] = 11u;  // PIRQC
    D->Cfg[0x63] = 10u;  // PIRQD
  }

  // 00:01.1 Intel PIIX3 IDE (BAR4 = 0xC001 16B Bus Master I/O)
  D = PciAddDev (M, 0x01, 1, 0x8086, 0x7010, 0x00, 0x01, 0x01, 0x80, 0x00);
  if (D) {
    CsmWriteLe16 (D->Cfg + 0x04, 0x0005u);  // IO | BusMaster
    CsmWriteLe32 (D->Cfg + 0x20, 0x0000C001u);
    // Enable Primary & Secondary IDE decode in PIIX3 IDETIM registers
    D->Cfg[0x40] = 0x00u;
    D->Cfg[0x41] = 0x80u;
    D->Cfg[0x42] = 0x00u;
    D->Cfg[0x43] = 0x80u;
  }

  // 00:01.2 Intel PIIX3 UHCI USB 1.1 (BAR4 = 0xC041 32B I/O, INTD# -> IRQ 11)
  if (!M->Host.DisableUsb) {
    D = PciAddDev (M, CSM_PCI_DEV_UHCI, CSM_PCI_FN_UHCI,
                   CSM_PCI_VEN_INTEL_AU, CSM_PCI_DID_PIIX3_UHCI,
                   0x01, 0x0C, 0x03, 0x00, 0x00);
    if (D) {
      CsmWriteLe16 (D->Cfg + 0x04, 0x0005u);  // IO | BusMaster
      CsmWriteLe32 (D->Cfg + 0x20, (CSM_U32)CSM_PIO_UHCI_BASE | 0x01u);
      D->Cfg[0x3C] = CSM_IRQ_UHCI;            // Interrupt Line = IRQ 11
      D->Cfg[0x3D] = 4u;                      // Interrupt Pin = INTD#
      D->Cfg[0x60] = 0x10u;                   // USB 1.0 SBRN
      CsmWriteLe16 (D->Cfg + 0xC0, 0x2000u);  // USBLEGSUP PIRQD enable
    }
    CsmUhciInit (&M->Uhci, CSM_IRQ_UHCI);
  }

  // 00:01.3 Intel PIIX4 ACPI PM (PMBASE 0x0601, PMIOSE 0x01, IRQ 9)
  D = PciAddDev (M, 0x01, 3, 0x8086, 0x7113, 0x03, 0x06, 0x80, 0x00, 0x00);
  if (D) {
    CsmWriteLe16 (D->Cfg + 0x04, 0x0001u);  // IO
    D->Cfg[0x3C] = 9u;                      // Interrupt Line = IRQ 9
    D->Cfg[0x3D] = 1u;                      // Interrupt Pin = INTA#
    CsmWriteLe32 (D->Cfg + 0x40, 0x00000601u);
    D->Cfg[0x80] = 0x01u;
  }

  // 00:02.0 Bochs/QEMU Standard VGA (BAR0 = CSM_GPA_LFB_BASE 16 MiB prefetchable)
  D = PciAddDev (M, 0x02, 0, 0x1234, 0x1111, 0x02, 0x03, 0x00, 0x00, 0x00);
  if (D) {
    CsmWriteLe16 (D->Cfg + 0x04, 0x0003u);  // IO | Mem
    CsmWriteLe32 (D->Cfg + 0x10, (CSM_U32)CSM_GPA_LFB_BASE | 0x08u);
    CsmWriteLe16 (D->Cfg + 0x2C, 0x1AF4u);  // Subsys Vendor
    CsmWriteLe16 (D->Cfg + 0x2E, 0x1100u);  // Subsys ID
  }

  // 00:03.0 Intel 82540EM (e1000) Gigabit Ethernet NIC (BAR0=0xFEB80000 128K, BAR1=0xC080, IRQ 11)
  if (!M->Host.DisableNic) {
    D = PciAddDev (M, CSM_PCI_DEV_E1000, CSM_PCI_FN_E1000,
                   CSM_PCI_VEN_INTEL, CSM_PCI_DID_E1000_82540,
                   0x03, 0x02, 0x00, 0x00, 0x00);
    if (D) {
      CsmWriteLe16 (D->Cfg + 0x04, 0x0007u);  // IO | Mem | BusMaster
      CsmWriteLe32 (D->Cfg + 0x10, (CSM_U32)CSM_GPA_E1000_MMIO_BASE);
      CsmWriteLe32 (D->Cfg + 0x14, (CSM_U32)CSM_PIO_E1000_BASE | 0x01u);
      CsmWriteLe16 (D->Cfg + 0x2C, CSM_PCI_SUBVEN_E1000);
      CsmWriteLe16 (D->Cfg + 0x2E, CSM_PCI_SUBDID_E1000);
      D->Cfg[0x3C] = CSM_IRQ_E1000;           // Interrupt Line = IRQ 11
      D->Cfg[0x3D] = 1u;                      // Interrupt Pin = INTA#
    }
    CsmE1000Init (&M->E1000, &M->Host.Net, CSM_IRQ_E1000);
  }

  // 00:04.0 Intel ICH6 High Definition Audio (BAR0=0xFEBA0000 16K, IRQ 10) + Legacy SB16/OPL2
  if (!M->Host.DisableAudio) {
    D = PciAddDev (M, CSM_PCI_DEV_HDA, CSM_PCI_FN_HDA,
                   CSM_PCI_VEN_INTEL_AU, CSM_PCI_DID_ICH6_HDA,
                   0x01, 0x04, 0x03, 0x00, 0x00);
    if (D) {
      CsmWriteLe16 (D->Cfg + 0x04, 0x0006u);  // Mem | BusMaster
      CsmWriteLe32 (D->Cfg + 0x10, (CSM_U32)CSM_GPA_HDA_MMIO_BASE);
      CsmWriteLe16 (D->Cfg + 0x2C, 0x1AF4u);
      CsmWriteLe16 (D->Cfg + 0x2E, 0x1100u);
      D->Cfg[0x3C] = CSM_IRQ_HDA;             // Interrupt Line = IRQ 10
      D->Cfg[0x3D] = 1u;                      // Interrupt Pin = INTA#
    }
    CsmHdaInit (&M->Hda, CSM_IRQ_HDA);
    CsmSb16Init (&M->Sb16, CSM_IRQ_SB16);
  }

  // 00:05.0 QEMU xHCI USB 3.0 Host Controller (BAR0=0xFEBA4000 16K, IRQ 11) + USB HID Tablet & Kbd
  if (!M->Host.DisableUsb) {
    D = PciAddDev (M, CSM_PCI_DEV_XHCI, CSM_PCI_FN_XHCI,
                   CSM_PCI_VEN_QEMU_XHCI, CSM_PCI_DID_QEMU_XHCI,
                   0x01, 0x0C, 0x03, 0x30, 0x00);
    if (D) {
      CsmWriteLe16 (D->Cfg + 0x04, 0x0006u);  // Mem | BusMaster
      CsmWriteLe32 (D->Cfg + 0x10, (CSM_U32)CSM_GPA_XHCI_MMIO_BASE);
      CsmWriteLe16 (D->Cfg + 0x2C, 0x1AF4u);
      CsmWriteLe16 (D->Cfg + 0x2E, 0x1100u);
      D->Cfg[0x3C] = CSM_IRQ_XHCI;            // Interrupt Line = IRQ 11
      D->Cfg[0x3D] = 1u;                      // Interrupt Pin = INTA#
      D->Cfg[0x60] = 0x30u;                   // USB 3.0 SBRN
    }
    CsmXhciInit (&M->Xhci, CSM_IRQ_XHCI);
  }

  // 00:1F.0 Multi-function bridge header so Windows 7 pci.sys enumerates 00:1F.2!
  D = PciAddDev (M, 0x1F, 0, 0x8086, 0x2918, 0x02, 0x06, 0x80, 0x00, 0x80);
  if (D) {
    CsmWriteLe16 (D->Cfg + 0x04, 0x0007u);
  }

  // 00:1F.2 Intel ICH9 AHCI (BAR5 = CSM_GPA_AHCI_ABAR 16 KiB, IRQ 11, Pin 1)
  D = PciAddDev (M, 0x1F, 2, 0x8086, 0x2922, 0x02, 0x01, 0x06, 0x01, 0x00);
  if (D) {
    CsmWriteLe16 (D->Cfg + 0x04, 0x0007u);  // IO | Mem | BusMaster
    CsmWriteLe32 (D->Cfg + 0x24, (CSM_U32)CSM_GPA_AHCI_ABAR);
    D->Cfg[0x3C] = 11u;                     // Interrupt Line = IRQ 11
    D->Cfg[0x3D] = 1u;                      // Interrupt Pin = INTA#
    D->Cfg[0x90] = 0x40u;                   // AHCI mode
    D->Cfg[0x92] = 0x03u;                   // Ports 0 & 1 enabled
  }

  // --- i8042 PS/2 Controller ---
  M->Ps2.Status          = 0x14u;       // INH | SYS
  M->Ps2.Config          = 0x47u;       // XLAT | SYS | IRQ12 | IRQ1
  M->Ps2.KbdEnabled      = CSM_TRUE;
  M->Ps2.KbdScanning     = CSM_TRUE;
  M->Ps2.KbdScanSet      = 2u;
  M->Ps2.MouseEnabled    = CSM_TRUE;
  M->Ps2.MouseReporting  = CSM_FALSE;
  M->Ps2.MouseId         = 0u;
  M->Ps2.MouseSampleRate = 100u;

  // --- 16550A COM1 UART ---
  M->Uart.Iir = 0x01u;
  M->Uart.Lsr = 0x60u;                  // THRE | TEMT
  M->Uart.Msr = 0xB0u;                  // DCD | DSR | CTS
  M->Uart.Dll = 0x01u;

  // --- VGA + Bochs VBE ---
  M->Vga.RenderBuf       = SavedRenderBuf;
  M->Vga.RenderCapPixels = SavedRenderCap;
  M->Vga.BgaRegs[0]      = 0xB0C5u;
  M->Vga.BgaRegs[1]      = 1024u;
  M->Vga.BgaRegs[2]      = 768u;
  M->Vga.BgaRegs[3]      = 32u;
  M->Vga.Width           = 640u;
  M->Vga.Height          = 400u;
  M->Vga.Bpp             = 32u;
  M->Vga.VbeEnabled      = CSM_FALSE;
  M->Vga.MiscOut         = 0x67u;
  M->Vga.Seq[2]          = 0x0Fu;       // All 4 planes write-enabled
  M->Vga.Gc[8]           = 0xFFu;       // All 8 bit-mask bits enabled
  for (I = 0; I < 16u; I++) {
    M->Vga.Attr[I] = (CSM_U8)I;
  }
}

void
CsmDevicesTick (
  CSM_MACHINE  *M,
  CSM_U64      NowNs
  )
{
  CSM_U64  DeltaNs;

  if (!M) {
    return;
  }

  CsmDevLock (M);
  DeltaNs          = (NowNs >= M->LastDevTickNs) ? (NowNs - M->LastDevTickNs) : 0ULL;
  M->LastDevTickNs = NowNs;
  sSimNowNs        = NowNs;
  PitTick (M, NowNs);
  HpetTick (M, NowNs);
  CsmLapicTickVcpu (M, 0u, NowNs);
  RtcTick (M, NowNs);
  UartTick (M);
  CsmAhciTick (M, NowNs);

  if (!M->Host.DisableNic) {
    CSM_NET_BUS_OPS  NetBus;
    CsmMakeNetBusOps (M, &NetBus);
    CsmE1000PollRx (&M->E1000, &M->Host.Net, &NetBus);
  }
  if (!M->Host.DisableAudio) {
    CSM_AU_BUS_OPS  HdaBus;
    CSM_AU_BUS_OPS  SbBus;
    CsmMakeAuBusOps (M, 4u, &HdaBus);
    CsmMakeAuBusOps (M, 5u, &SbBus);
    CsmHdaTick (&M->Hda, &HdaBus, &M->Host.Audio, DeltaNs);
    CsmSb16Tick (&M->Sb16, &SbBus, DeltaNs);
  }
  if (!M->Host.DisableUsb) {
    CSM_AU_BUS_OPS  XhciBus;
    CSM_AU_BUS_OPS  UhciBus;
    CsmMakeAuBusOps (M, 2u, &XhciBus);
    CsmMakeAuBusOps (M, 3u, &UhciBus);
    CsmXhciTick (&M->Xhci, &XhciBus, DeltaNs);
    CsmUhciTick (&M->Uhci, &UhciBus, DeltaNs);
  }

  CsmDevUnlock (M);
}
