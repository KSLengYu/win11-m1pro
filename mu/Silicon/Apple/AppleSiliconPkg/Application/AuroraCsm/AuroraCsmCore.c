/** @file
  Aurora CSM - Top-Level Machine Core, Logging & Execution Loop (Module E).

  Implements freestanding formatted logging (CsmLogMsg), full virtual machine
  initialization & teardown (CsmMachineInit / CsmMachineDestroy), automatic
  Class-2 UEFI x64/IA32 vs Legacy BIOS boot selection, and the main execution
  loop (CsmMachineRun) with 4096-instruction bursts, HLT idle handling, timer
  ticks, IRQ delivery, and 60 Hz input polling + framebuffer presentation.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AuroraCsmMachine.h"

#ifdef AURORA_CSM_HOST
_Thread_local CSM_U32 gCsmTlsVcpuId = 0u;
#endif

#ifdef AURORA_CSM_HOST
#define CSM_VA_LIST        va_list
#define CSM_VA_START(a, f) va_start(a, f)
#define CSM_VA_ARG(a, t)   va_arg(a, t)
#define CSM_VA_END(a)      va_end(a)
#else
#define CSM_VA_LIST        VA_LIST
#define CSM_VA_START(a, f) VA_START(a, f)
#define CSM_VA_ARG(a, t)   VA_ARG(a, t)
#define CSM_VA_END(a)      VA_END(a)
#endif

// ---------------------------------------------------------------------------
// Freestanding Formatted Logger: CsmLogMsg
// ---------------------------------------------------------------------------
typedef struct {
  char     *Buf;
  CSM_SIZE Cap;
  CSM_SIZE Pos;
} LOG_OUT;

static void
LogPutChar(LOG_OUT *Out, char C)
{
  if (Out->Pos + 1u < Out->Cap) {
    Out->Buf[Out->Pos++] = C;
  }
}

static void
LogPutStr(LOG_OUT *Out, const char *S, CSM_U32 Width, char Pad)
{
  if (!S) S = "(null)";
  CSM_SIZE Len = CsmStrLen(S);
  while (Len < (CSM_SIZE)Width) {
    LogPutChar(Out, Pad);
    Width--;
  }
  while (*S) {
    LogPutChar(Out, *S++);
  }
}

static void
LogPutUInt(LOG_OUT *Out, CSM_U64 Val, CSM_U32 Base, CSM_BOOL Upper, CSM_U32 Width, char Pad)
{
  static const char DigLo[] = "0123456789abcdef";
  static const char DigHi[] = "0123456789ABCDEF";
  const char *Dig = Upper ? DigHi : DigLo;
  char Tmp[32];
  CSM_U32 N = 0;

  if (Val == 0ULL) {
    Tmp[N++] = '0';
  } else {
    while (Val > 0ULL && N < sizeof(Tmp)) {
      Tmp[N++] = Dig[Val % Base];
      Val /= Base;
    }
  }
  while (N < Width) {
    LogPutChar(Out, Pad);
    Width--;
  }
  while (N > 0u) {
    LogPutChar(Out, Tmp[--N]);
  }
}

void
CsmLogMsg(CSM_MACHINE *M, const char *Fmt, ...)
{
  if (!M || !M->Host.Log || !Fmt) {
    return;
  }

  char Buf[512];
  LOG_OUT Out = { Buf, sizeof(Buf), 0u };

  CSM_VA_LIST Ap;
  CSM_VA_START(Ap, Fmt);

  const char *P = Fmt;
  while (*P) {
    if (*P != '%') {
      LogPutChar(&Out, *P++);
      continue;
    }
    P++;
    if (*P == '%') {
      LogPutChar(&Out, '%');
      P++;
      continue;
    }

    char Pad = ' ';
    if (*P == '0') {
      Pad = '0';
      P++;
    }
    CSM_U32 Width = 0;
    while (*P >= '0' && *P <= '9') {
      Width = Width * 10u + (CSM_U32)(*P - '0');
      P++;
    }

    CSM_U32 LongCnt = 0;
    while (*P == 'l' || *P == 'z') {
      if (*P == 'z') LongCnt = 2u;
      else if (LongCnt < 2u) LongCnt++;
      P++;
    }

    char Spec = *P;
    if (Spec == '\0') break;
    P++;

    switch (Spec) {
      case 'c':
        LogPutChar(&Out, (char)CSM_VA_ARG(Ap, int));
        break;

      case 's':
        LogPutStr(&Out, CSM_VA_ARG(Ap, const char *), Width, ' ');
        break;

      case 'd':
      case 'i':
      {
        CSM_S64 V;
        if (LongCnt >= 2u)      V = CSM_VA_ARG(Ap, long long);
        else if (LongCnt == 1u) V = CSM_VA_ARG(Ap, long);
        else                    V = CSM_VA_ARG(Ap, int);
        if (V < 0) {
          LogPutChar(&Out, '-');
          if (Width > 0u) Width--;
          LogPutUInt(&Out, (CSM_U64)(-(V + 1)) + 1ULL, 10u, CSM_FALSE, Width, Pad);
        } else {
          LogPutUInt(&Out, (CSM_U64)V, 10u, CSM_FALSE, Width, Pad);
        }
        break;
      }

      case 'u':
      {
        CSM_U64 V;
        if (LongCnt >= 2u)      V = CSM_VA_ARG(Ap, unsigned long long);
        else if (LongCnt == 1u) V = CSM_VA_ARG(Ap, unsigned long);
        else                    V = CSM_VA_ARG(Ap, unsigned int);
        LogPutUInt(&Out, V, 10u, CSM_FALSE, Width, Pad);
        break;
      }

      case 'x':
      case 'X':
      {
        CSM_U64 V;
        if (LongCnt >= 2u)      V = CSM_VA_ARG(Ap, unsigned long long);
        else if (LongCnt == 1u) V = CSM_VA_ARG(Ap, unsigned long);
        else                    V = CSM_VA_ARG(Ap, unsigned int);
        LogPutUInt(&Out, V, 16u, (Spec == 'X'), Width, Pad);
        break;
      }

      case 'p':
      {
        CSM_U64 V = (CSM_U64)(CSM_SIZE)CSM_VA_ARG(Ap, void *);
        LogPutChar(&Out, '0');
        LogPutChar(&Out, 'x');
        LogPutUInt(&Out, V, 16u, CSM_FALSE, 0u, '0');
        break;
      }

      default:
        LogPutChar(&Out, '%');
        LogPutChar(&Out, Spec);
        break;
    }
  }

  CSM_VA_END(Ap);
  Out.Buf[Out.Pos] = '\0';
  M->Host.Log(M->Host.Ctx, Buf);
}

// ---------------------------------------------------------------------------
// Scratch Buffer Sub-Allocator Helper
// ---------------------------------------------------------------------------
static void *
CoreScratchAlloc(CSM_U8 *Base, CSM_SIZE Cap, CSM_SIZE *Off, CSM_SIZE Bytes, CSM_SIZE Align)
{
  CSM_SIZE Aligned = CSM_ALIGN_UP(*Off, Align);
  if (Aligned + Bytes > Cap) {
    return NULL;
  }
  *Off = Aligned + Bytes;
  CsmZeroMem(Base + Aligned, Bytes);
  return Base + Aligned;
}

static CSM_BOOL
CoreTryPxeBoot(CSM_MACHINE *M, CSM_BOOT_MODE BootMode)
{
  if (!M || !M->Ram || M->Host.DisablePxe || M->Host.DisableNic ||
      !M->Host.Net.NetTx || !M->Host.Net.NetRx) {
    return CSM_FALSE;
  }

  CSM_U16 Arch = CSM_PXE_ARCH_BIOS_X86;
  if (BootMode == CSM_BOOT_UEFI_X64)       Arch = CSM_PXE_ARCH_UEFI_X64;
  else if (BootMode == CSM_BOOT_UEFI_IA32) Arch = CSM_PXE_ARCH_UEFI_IA32;

  CSM_U64 Avail = (M->FwReserveBase > 0x00400000ULL) ? (M->FwReserveBase - 0x00400000ULL) : 0ULL;
  CSM_U32 StageCap = (Avail >= 16ULL * 1024ULL * 1024ULL) ? (8u * 1024u * 1024u)
                     : (CSM_U32)(Avail / 2ULL);
  if (StageCap < 64u * 1024u) {
    return CSM_FALSE;
  }
  CSM_U8 *StagePtr = M->Ram + (M->FwReserveBase - (CSM_U64)StageCap);
  CSM_U32 NbpLen   = 0u;

  CsmPxeInit(&M->Pxe, &M->Host.Net, Arch);
  if (!CsmPxeBoot(&M->Pxe, &M->Host.Net, StagePtr, StageCap, &NbpLen) || NbpLen == 0u) {
    CsmLogMsg(M, "[PXE] Network boot failed: %s\n",
              M->Pxe.LastErrorMsg[0] ? M->Pxe.LastErrorMsg : "no DHCP/TFTP response");
    return CSM_FALSE;
  }

  // Detect PE32+ / PE32 UEFI Network Boot Program vs Legacy Real-Mode x86 NBP
  CSM_BOOL IsPe = CSM_FALSE;
  CSM_BOOL IsPe64 = CSM_TRUE;
  if (NbpLen >= 0x100u && StagePtr[0] == 'M' && StagePtr[1] == 'Z') {
    CSM_U32 PeOff = CsmReadLe32(StagePtr + 0x3C);
    if (PeOff + 0x20u <= NbpLen && CsmCmpMem(StagePtr + PeOff, "PE\0\0", 4) == 0) {
      CSM_U16 Mach = CsmReadLe16(StagePtr + PeOff + 4);
      if (Mach == 0x8664u) { IsPe = CSM_TRUE; IsPe64 = CSM_TRUE; }
      else if (Mach == 0x014Cu) { IsPe = CSM_TRUE; IsPe64 = CSM_FALSE; }
    }
  }

  if (IsPe && BootMode != CSM_BOOT_LEGACY_BIOS) {
    if (CsmUefiPrepareBootFromBuffer(M, StagePtr, NbpLen, IsPe64,
                                     M->Pxe.BootFile[0] ? M->Pxe.BootFile : "\\pxeboot.efi")) {
      M->ActiveBootMode = IsPe64 ? CSM_BOOT_UEFI_X64 : CSM_BOOT_UEFI_IA32;
      return CSM_TRUE;
    }
    return CSM_FALSE;
  }

  if (CsmBiosPreparePxeBoot(M, StagePtr, NbpLen)) {
    M->ActiveBootMode = CSM_BOOT_LEGACY_BIOS;
    return CSM_TRUE;
  }
  return CSM_FALSE;
}

// ---------------------------------------------------------------------------
// Public: CsmMachineInit
// ---------------------------------------------------------------------------
CSM_BOOL
CsmMachineInit(CSM_MACHINE *M, const CSM_HOST_OPS *HostOps,
               CSM_U8 *RamBuf, CSM_U64 RamSize,
               CSM_U8 *VramBuf, CSM_U8 *ScratchBuf, CSM_SIZE ScratchSize,
               CSM_BOOT_MODE BootMode, CSM_BOOL EnableTso, CSM_BOOL EnableJit)
{
  if (!M || !HostOps || !RamBuf || !VramBuf || !ScratchBuf) {
    return CSM_FALSE;
  }
  if (RamSize < 16ULL * 1024ULL * 1024ULL) {
    return CSM_FALSE;
  }

  CsmZeroMem(M, sizeof(*M));
  M->Host         = *HostOps;
  M->Ram          = RamBuf;
  M->RamSize      = RamSize;
  M->Vram         = VramBuf;
  M->BootMode     = BootMode;
  M->TsoRequested = EnableTso;

  // Partition guest physical RAM around the 3 GiB PCI MMIO hole
  if (RamSize <= CSM_GPA_PCI_HOLE_BASE) {
    M->LowRamSize  = RamSize;
    M->HighRamSize = 0ULL;
  } else {
    M->LowRamSize  = CSM_GPA_PCI_HOLE_BASE;
    M->HighRamSize = RamSize - CSM_GPA_PCI_HOLE_BASE;
  }
  M->FwReserveBase = CSM_ALIGN_DOWN(M->LowRamSize - CSM_FW_RESERVE_SIZE, 0x100000ULL);

  // Zero low 1 MiB of guest RAM and 16 MiB VRAM
  CsmZeroMem(M->Ram, 0x00100000u);
  CsmZeroMem(M->Vram, CSM_GPA_LFB_SIZE);

  // Carve ROMs, SMC code-page bitmap, storage bounce buffers, and VGA render buffer from ScratchBuf
  CSM_SIZE ScratchOff = 0u;
  M->VgaRom  = (CSM_U8 *)CoreScratchAlloc(ScratchBuf, ScratchSize, &ScratchOff, CSM_GPA_VGAROM_SIZE, 64u);
  M->BiosRom = (CSM_U8 *)CoreScratchAlloc(ScratchBuf, ScratchSize, &ScratchOff, CSM_GPA_BIOS_SIZE, 64u);

  M->CodePageCount = (M->RamSize + 4095ULL) / 4096ULL;
  CSM_SIZE BmpBytes = (CSM_SIZE)((M->CodePageCount + 7ULL) / 8ULL);
  M->CodePageBmp = (CSM_U8 *)CoreScratchAlloc(ScratchBuf, ScratchSize, &ScratchOff, BmpBytes, 64u);

  if (!M->VgaRom || !M->BiosRom || !M->CodePageBmp) {
    CsmLogMsg(M, "[CSM] ScratchBuf too small (%llu bytes)\n", (unsigned long long)ScratchSize);
    return CSM_FALSE;
  }

  // Optional AHCI / IDE bounce buffers
  CSM_U8 *AhciTmp = (CSM_U8 *)CoreScratchAlloc(ScratchBuf, ScratchSize, &ScratchOff, 256u * 1024u, 64u);
  if (AhciTmp) {
    M->Ahci.XferTmp     = AhciTmp;
    M->Ahci.XferTmpSize = 256u * 1024u;
  }
  M->Ide.Chan[0].PioBuf    = (CSM_U8 *)CoreScratchAlloc(ScratchBuf, ScratchSize, &ScratchOff, 128u * 1024u, 64u);
  M->Ide.Chan[0].PioBufCap = M->Ide.Chan[0].PioBuf ? (128u * 1024u) : 0u;
  M->Ide.Chan[1].PioBuf    = (CSM_U8 *)CoreScratchAlloc(ScratchBuf, ScratchSize, &ScratchOff, 128u * 1024u, 64u);
  M->Ide.Chan[1].PioBufCap = M->Ide.Chan[1].PioBuf ? (128u * 1024u) : 0u;

  // Multi-vCPU SMP configuration (1..CSM_MAX_VCPUS; defaults to 1 if unspecified)
  CSM_U32 ReqCpus = HostOps->NumVcpus;
  if (ReqCpus < 1u) ReqCpus = 1u;
  if (ReqCpus > CSM_MAX_VCPUS) ReqCpus = CSM_MAX_VCPUS;
  M->NumVcpus     = ReqCpus;
  M->SmcGlobalGen = 1u;

  if (M->NumVcpus > 1u) {
    CSM_SIZE ApBytes = (CSM_SIZE)(M->NumVcpus - 1u) * sizeof(CSM_AP_VCPU);
    M->ApVcpus = CoreScratchAlloc(ScratchBuf, ScratchSize, &ScratchOff, ApBytes, 64u);
    if (!M->ApVcpus) {
      M->NumVcpus = 1u;
    } else {
      for (CSM_U32 i = 1u; i < M->NumVcpus; i++) {
        CSM_AP_VCPU *Ap = CsmGetApVcpu(M, i);
        Ap->VcpuId      = i;
        Ap->State       = CSM_AP_WAIT_INIT;
        Ap->Lapic.Id    = i << 24;
        Ap->Lapic.Dfr   = 0xFFFFFFFFu;
        Ap->Lapic.Svr   = 0x000001FFu;
      }
    }
  }

  // Optional VGA XRGB8888 presentation render buffer (up to 1920x1080 = ~8 MiB)
  CSM_SIZE AlignedOff = CSM_ALIGN_UP(ScratchOff, 64u);
  if (AlignedOff < ScratchSize) {
    CSM_SIZE RemBytes   = ScratchSize - AlignedOff;
    CSM_SIZE MaxFbBytes = (CSM_SIZE)1920u * 1080u * 4u;
    CSM_SIZE FbBytes    = CSM_MIN(RemBytes, MaxFbBytes) & ~(CSM_SIZE)3u;
    if (FbBytes >= (CSM_SIZE)640u * 400u * 4u) {
      M->Vga.RenderBuf       = (CSM_U32 *)CoreScratchAlloc(ScratchBuf, ScratchSize, &ScratchOff, FbBytes, 64u);
      M->Vga.RenderCapPixels = (CSM_U32)(FbBytes / 4u);
    }
  }

  // Enable Apple Silicon hardware TSO (ACTLR_EL1.EnTSO) when requested
  if (EnableTso && M->Host.SetTso) {
    M->TsoActive = M->Host.SetTso(M->Host.Ctx, CSM_TRUE);
  } else if (M->Host.QueryTso) {
    M->TsoActive = M->Host.QueryTso(M->Host.Ctx);
  } else {
    M->TsoActive = CSM_FALSE;
  }

  // Initialize CPU, virtual PC hardware, storage controllers, ACPI/SMBIOS, and BIOS ROMs
  CsmCpuReset(M);
  M->Cpu.TsoActive = M->TsoActive ? 1u : 0u;
  CsmDevicesInit(M);
  CsmStorageInit(M);
  CsmAcpiBuildTables(M);
  if (!CsmBiosInit(M)) {
    CsmLogMsg(M, "[CSM] CsmBiosInit failed\n");
    return CSM_FALSE;
  }

  // Probe UEFI bootability and select active boot path
  CSM_BOOL HasX64  = CSM_FALSE;
  CSM_BOOL HasIa32 = CSM_FALSE;
  CsmUefiDetectBootable(M, &HasX64, &HasIa32);

  CSM_BOOL BootOk = CSM_FALSE;
  // Honor explicit PXE Network boot order first
  if (M->Host.BootDeviceOrder == 4u) {
    BootOk = CoreTryPxeBoot(M, BootMode);
  }

  if (!BootOk) {
    switch (BootMode) {
      case CSM_BOOT_UEFI_X64:
        if (HasX64 && CsmUefiPrepareBoot(M, CSM_TRUE)) {
          M->ActiveBootMode = CSM_BOOT_UEFI_X64;
          BootOk = CSM_TRUE;
        }
        break;

      case CSM_BOOT_UEFI_IA32:
        if (HasIa32 && CsmUefiPrepareBoot(M, CSM_FALSE)) {
          M->ActiveBootMode = CSM_BOOT_UEFI_IA32;
          BootOk = CSM_TRUE;
        }
        break;

      case CSM_BOOT_LEGACY_BIOS:
        if (CsmBiosPrepareBoot(M)) {
          M->ActiveBootMode = CSM_BOOT_LEGACY_BIOS;
          BootOk = CSM_TRUE;
        }
        break;

      case CSM_BOOT_AUTO:
      default:
        // If user prioritized USB/HDD first, try Legacy BIOS HDD MBR before ISO/UEFI
        if ((M->Host.BootDeviceOrder == 2u || M->Host.BootDeviceOrder == 3u) &&
            M->Bios.HddSizeBytes >= 512u && CsmBiosPrepareBoot(M)) {
          M->ActiveBootMode = CSM_BOOT_LEGACY_BIOS;
          BootOk = CSM_TRUE;
        } else if (M->Bios.ElToritoBootLba != 0u && CsmBiosPrepareBoot(M)) {
          M->ActiveBootMode = CSM_BOOT_LEGACY_BIOS;
          BootOk = CSM_TRUE;
        } else if (HasX64 && CsmUefiPrepareBoot(M, CSM_TRUE)) {
          M->ActiveBootMode = CSM_BOOT_UEFI_X64;
          BootOk = CSM_TRUE;
        } else if (HasIa32 && CsmUefiPrepareBoot(M, CSM_FALSE)) {
          M->ActiveBootMode = CSM_BOOT_UEFI_IA32;
          BootOk = CSM_TRUE;
        } else if (CsmBiosPrepareBoot(M)) {
          M->ActiveBootMode = CSM_BOOT_LEGACY_BIOS;
          BootOk = CSM_TRUE;
        }
        break;
    }
  }

  // Automatic wire-level PXE fallback when no local media is bootable and NIC/PXE is active
  if (!BootOk && M->Host.BootDeviceOrder != 4u) {
    BootOk = CoreTryPxeBoot(M, BootMode);
  }

  // Preserve TSO indicator across PrepareBoot's CsmCpuReset
  M->Cpu.TsoActive = M->TsoActive ? 1u : 0u;

  if (!BootOk) {
    CsmLogMsg(M, "[CSM] No bootable media found (BootMode=%u, HasX64=%u, HasIa32=%u)\n",
              (CSM_U32)BootMode, HasX64 ? 1u : 0u, HasIa32 ? 1u : 0u);
    M->ExitReason = CSM_EXIT_BOOT_ERROR;
    return CSM_FALSE;
  }

  // Initialize AArch64 hardware-TSO JIT if enabled (64 MiB code cache)
  if (EnableJit) {
    CsmJitInit(M, 64u * 1024u * 1024u);
  }

  CSM_U64 NowNs   = M->Host.GetTicksNs ? M->Host.GetTicksNs(M->Host.Ctx) : 0ULL;
  M->BootStartNs   = NowNs;
  M->LastPresentNs = NowNs;
  M->LastPollNs    = NowNs;
  M->Running       = CSM_TRUE;
  M->ExitReason    = CSM_EXIT_NONE;

  CsmLogMsg(M, "[CSM] Initialized: RAM=%lluMiB (Low=%lluMiB High=%lluMiB) vCPUs=%u Mode=%u TSO=%u JIT=%u\n",
            (unsigned long long)(M->RamSize / (1024ULL * 1024ULL)),
            (unsigned long long)(M->LowRamSize / (1024ULL * 1024ULL)),
            (unsigned long long)(M->HighRamSize / (1024ULL * 1024ULL)),
            M->NumVcpus,
            (CSM_U32)M->ActiveBootMode,
            M->TsoActive ? 1u : 0u,
            M->JitEnabled ? 1u : 0u);
  return CSM_TRUE;
}

// ---------------------------------------------------------------------------
// Public: CsmMachineDestroy
// ---------------------------------------------------------------------------
void
CsmMachineDestroy(CSM_MACHINE *M)
{
  if (!M) {
    return;
  }
  if (M->Jit || M->JitEnabled) {
    CsmJitDestroy(M);
  }
  if (M->TsoActive && M->Host.SetTso) {
    M->Host.SetTso(M->Host.Ctx, CSM_FALSE);
    M->TsoActive     = CSM_FALSE;
    M->Cpu.TsoActive = 0u;
  }
  M->Running = CSM_FALSE;
}

// ---------------------------------------------------------------------------
// Execution Loop Helpers
// ---------------------------------------------------------------------------
static CSM_U64
CoreNowNs(CSM_MACHINE *M)
{
  if (M->Host.GetTicksNs) {
    return M->Host.GetTicksNs(M->Host.Ctx);
  }
  return __atomic_load_n(&M->Cpu.InsnCount, __ATOMIC_RELAXED) * 10ULL;
}

static void
CoreServiceInterrupts(CSM_MACHINE *M)
{
  if (__atomic_exchange_n(&M->BspPendingNmi, 0u, __ATOMIC_ACQ_REL) != 0u) {
    M->Cpu.Halted = 0u;
    CsmDeliverExternalInterrupt(M, 2u);
    return;
  }
  if ((M->Cpu.Rflags & X86_FLAG_IF) != 0ULL && M->Cpu.InhibitIrq == 0u) {
    CSM_S32 Vec = CsmInterruptPoll(M);
    if (Vec >= 0) {
      M->Cpu.Halted = 0u;
      CsmDeliverExternalInterrupt(M, (CSM_U8)Vec);
    }
  }
}

static void
CorePollInputAndPresent(CSM_MACHINE *M, CSM_U64 NowNs, CSM_BOOL Force)
{
  static const CSM_U64 kInputPollIntervalNs = 4000000ULL;   // 250 Hz low-latency trackpad/keyboard
  static const CSM_U64 kFrameIntervalNs     = 16666667ULL;  // 60 Hz display present

  if (M->Host.BspService) {
    M->Host.BspService(M->Host.Ctx);
  }

  if (Force || NowNs - M->LastPollNs >= kInputPollIntervalNs) {
    M->LastPollNs = NowNs;
    if (M->Host.PollInput) {
      CSM_INPUT_EVENT Events[32];
      CSM_U32 Count = M->Host.PollInput(M->Host.Ctx, Events, 32u);
      for (CSM_U32 i = 0; i < Count; i++) {
        if (Events[i].Kind == CSM_INPUT_EXIT_REQUEST) {
          M->Running    = CSM_FALSE;
          M->ExitReason = CSM_EXIT_USER_ESC;
          return;
        }
        CsmDevicesProcessInput(M, &Events[i]);
      }
    }
  }

  if (Force || NowNs - M->LastPresentNs >= kFrameIntervalNs) {
    M->LastPresentNs = NowNs;
    CsmVgaPresentIfDirty(M);
  }
}

// ---------------------------------------------------------------------------
// Public: CsmMachineRun
// ---------------------------------------------------------------------------
CSM_EXIT_REASON
CsmMachineRun(CSM_MACHINE *M)
{
  if (!M) {
    return CSM_EXIT_BOOT_ERROR;
  }

  static const CSM_U32 kBurstInsns = 65536u;

  CsmSetVcpuId(0u);
  M->Running    = CSM_TRUE;
  M->ExitReason = CSM_EXIT_NONE;

  while (M->Running) {
    if (M->MaxSteps > 0ULL && M->Cpu.InsnCount >= M->MaxSteps) {
      M->Running    = CSM_FALSE;
      M->ExitReason = CSM_EXIT_MAX_STEPS;
      break;
    }

    CSM_U32 Budget = (M->NumVcpus > 1u) ? 16384u : kBurstInsns;
    if (M->MaxSteps > 0ULL) {
      CSM_U64 Rem = M->MaxSteps - M->Cpu.InsnCount;
      if (Rem < (CSM_U64)Budget) {
        Budget = (CSM_U32)Rem;
      }
    }

    if (M->Cpu.Halted) {
      // Idle cleanly: tick devices, poll input/present, wake on pending IRQ
      CSM_U64 NowNs = CoreNowNs(M);
      CsmDevicesTick(M, NowNs);
      CorePollInputAndPresent(M, NowNs, CSM_FALSE);
      if (!M->Running) {
        break;
      }
      CoreServiceInterrupts(M);
      if (M->Cpu.Halted) {
        if (M->MaxSteps > 0ULL) {
          // Ensure bounded test runs do not stall indefinitely on HLT
          M->Cpu.InsnCount += CSM_MIN((CSM_U64)64u, M->MaxSteps - M->Cpu.InsnCount);
        } else {
#if defined(__aarch64__) || defined(_M_ARM64)
          // Avoid hammering trapped CNTPCT_EL0 at >6M/s while guest is idle in HLT
          for (volatile CSM_U32 y = 0; y < 256u; y++) {
            __asm__ volatile("yield");
          }
#endif
        }
      }
      continue;
    }

    // Run instruction burst via AArch64 TSO JIT or portable interpreter
    if (M->JitEnabled) {
      CsmJitRunBurst(M, Budget);
    } else {
      for (CSM_U32 i = 0; i < Budget && M->Running && !M->Cpu.Halted; i++) {
        CSM_BOOL WasIf      = (M->Cpu.Rflags & X86_FLAG_IF) != 0ULL;
        CSM_BOOL WasInhibit = (M->Cpu.InhibitIrq != 0u);
        if (!CsmCpuStepOne(M)) {
          break;
        }
        if (!M->Cpu.InhibitIrq && (M->Cpu.Rflags & X86_FLAG_IF) != 0ULL) {
          CSM_BOOL Chk = (__atomic_load_n(&M->Cpu.IrqCheckPending, __ATOMIC_ACQUIRE) != 0u);
          if (WasInhibit || !WasIf || Chk) {
            if (Chk) __atomic_store_n(&M->Cpu.IrqCheckPending, 0u, __ATOMIC_RELEASE);
            if (__atomic_load_n(&M->Cpu.LapicIrrMaxVec, __ATOMIC_RELAXED) != 0u ||
                (M->Pic.Master.Irr & (CSM_U8)~M->Pic.Master.Imr) != 0u ||
                (M->Pic.Slave.Irr  & (CSM_U8)~M->Pic.Slave.Imr)  != 0u) {
              break;
            }
          }
        }
      }
    }

    if (!M->Running) {
      break;
    }

    // Periodic device timers, host input, 60 Hz display present, and IRQ delivery
    CSM_U64 NowNs = CoreNowNs(M);
    CsmDevicesTick(M, NowNs);
    CorePollInputAndPresent(M, NowNs, CSM_FALSE);
    if (!M->Running) {
      break;
    }
    CoreServiceInterrupts(M);
  }

  // Final framebuffer flush before exiting
  CsmVgaPresentIfDirty(M);
  __atomic_store_n(&M->Running, CSM_FALSE, __ATOMIC_RELEASE);
  CsmWakeEvent();
  return M->ExitReason;
}

CSM_U64
CsmTotalInsnCount(CSM_MACHINE *M)
{
  if (!M) {
    return 0ULL;
  }
  CSM_U64 Total = __atomic_load_n(&M->Cpu.InsnCount, __ATOMIC_RELAXED);
  for (CSM_U32 i = 1u; i < M->NumVcpus; i++) {
    CSM_AP_VCPU *Ap = CsmGetApVcpu(M, i);
    if (Ap) {
      Total += __atomic_load_n(&Ap->Cpu.InsnCount, __ATOMIC_RELAXED);
    }
  }
  return Total;
}

// ---------------------------------------------------------------------------
// Multi-vCPU AP Worker Loop (runs on secondary P-core via PSCI or host pthread)
// ---------------------------------------------------------------------------
static void
CoreInitApForSipi(CSM_MACHINE *M, CSM_AP_VCPU *Ap, CSM_U8 Vec)
{
  CSM_CPU_STATE *Cpu = &Ap->Cpu;
  CSM_LAPIC_STATE *L = &Ap->Lapic;

  void *SavedHwMmu = Cpu->HwMmu;
  CsmZeroMem(Cpu, sizeof(*Cpu));
  Cpu->HwMmu = SavedHwMmu;
  CsmTlbFlushAll(Cpu);

  // Intel SDM Startup-IPI 16-bit Real Mode reset state (CS = Vec << 8, IP = 0)
  Cpu->Regs[X86_RDX] = 0x000206A7u;
  Cpu->Rip           = 0ULL;
  Cpu->Rflags        = 0x2ULL;
  Cpu->Cr0           = 0x60000010ULL; // CD | NW | ET (Real Mode)
  Cpu->Dr[6]         = 0xFFFF0FF0ULL;
  Cpu->Dr[7]         = 0x00000400ULL;
  Cpu->FpuCw         = 0x037Fu;
  Cpu->FpuTw         = 0xFFFFu;
  Cpu->Mxcsr         = 0x1F80u;
  Cpu->A20Enabled    = 1u;
  Cpu->TsoActive     = M->TsoActive ? 1u : 0u;
  Cpu->MsrApicBase   = CSM_GPA_LAPIC_BASE | (1ULL << 11); // Global Enable, NOT BSP (bit 8 = 0)
  Cpu->MsrPat        = 0x0007040600070406ULL;
  Cpu->MsrMtrrDefType = 0x0000000000000C06ULL;
  Cpu->Xcr0          = 1ULL;

  for (CSM_U32 i = 0; i < 6u; i++) {
    Cpu->Seg[i].Selector = 0u;
    Cpu->Seg[i].Base     = 0ULL;
    Cpu->Seg[i].Limit    = 0xFFFFu;
    Cpu->Seg[i].Attr     = 0x0093u;
  }
  Cpu->Seg[X86_SEG_CS].Selector = (CSM_U16)((CSM_U16)Vec << 8);
  Cpu->Seg[X86_SEG_CS].Base     = (CSM_U64)Vec << 12;
  Cpu->Seg[X86_SEG_CS].Limit    = 0xFFFFu;
  Cpu->Seg[X86_SEG_CS].Attr     = 0x009Bu;
  Cpu->GdtrLimit = 0xFFFFu;
  Cpu->IdtrLimit = 0xFFFFu;
  CsmCpuUpdateMode(Cpu);

  CsmZeroMem(L, sizeof(*L));
  L->Id            = Ap->VcpuId << 24;
  L->Dfr           = 0xFFFFFFFFu;
  L->Svr           = 0x000001FFu;
  L->LvtTimer      = 0x00010000u;
  L->LvtThermal    = 0x00010000u;
  L->LvtPerf       = 0x00010000u;
  L->LvtLint0      = 0x00010000u;
  L->LvtLint1      = 0x00010000u;
  L->LvtError      = 0x00010000u;
  L->TimerDcr      = 0u;
}

void
CsmRunApWorker(CSM_MACHINE *M, CSM_U32 VcpuId)
{
  if (!M || VcpuId == 0u || VcpuId >= M->NumVcpus) {
    return;
  }
  CSM_AP_VCPU *Ap = CsmGetApVcpu(M, VcpuId);
  if (!Ap) {
    return;
  }

  CsmSetVcpuId(VcpuId);

  // Initialize this AP's dedicated lock-free AArch64 JIT cache (32 MiB)
  if (M->JitEnabled) {
    CsmJitInitForVcpu(M, VcpuId, 32u * 1024u * 1024u);
  }

  __atomic_store_n(&Ap->HostOnline, 1u, __ATOMIC_RELEASE);

  static const CSM_U32 kApBurstInsns = 16384u;

  while (__atomic_load_n(&M->Running, __ATOMIC_ACQUIRE)) {
    CSM_U32 St = __atomic_load_n(&Ap->State, __ATOMIC_ACQUIRE);
    if (St != CSM_AP_RUNNING) {
#if defined(__aarch64__) || defined(_M_ARM64)
      // Use yield (never WFE) so platforms with HCR_EL2.TWE=1 never trap while parked
      for (volatile CSM_U32 y = 0; y < 512u; y++) {
        __asm__ volatile ("yield");
      }
#endif
      continue;
    }

    // Entered RUNNING state via SIPI -> reset AP CPU to CS=Vec<<8, IP=0!
    CSM_U8 Vec = (CSM_U8)__atomic_load_n(&Ap->SipiVector, __ATOMIC_ACQUIRE);
    CoreInitApForSipi(M, Ap, Vec);
    CSM_CPU_STATE *Cpu = &Ap->Cpu;

    while (__atomic_load_n(&M->Running, __ATOMIC_ACQUIRE) &&
           __atomic_load_n(&Ap->State, __ATOMIC_ACQUIRE) == CSM_AP_RUNNING) {
      if (Cpu->Halted) {
        CSM_U64 NowNs = CoreNowNs(M);
        CsmLapicTickVcpu(M, VcpuId, NowNs);
        if (__atomic_exchange_n(&Ap->PendingNmi, 0u, __ATOMIC_ACQ_REL) != 0u) {
          Cpu->Halted = 0u;
          CsmDeliverExternalInterrupt(M, 2u);
          continue;
        }
        if ((Cpu->Rflags & X86_FLAG_IF) != 0ULL && Cpu->InhibitIrq == 0u) {
          CSM_S32 IrqVec = CsmInterruptPollVcpu(M, VcpuId);
          if (IrqVec >= 0) {
            Cpu->Halted = 0u;
            CsmDeliverExternalInterrupt(M, (CSM_U8)IrqVec);
            continue;
          }
        }
#if defined(__aarch64__) || defined(_M_ARM64)
#ifndef AURORA_CSM_HOST
        for (volatile CSM_U32 y = 0; y < 128u; y++) __asm__ volatile ("yield");
#else
        for (volatile CSM_U32 y = 0; y < 256u; y++) __asm__ volatile ("yield");
#endif
#endif
        continue;
      }

      if (M->JitEnabled && Ap->Jit) {
        CsmJitRunBurst(M, kApBurstInsns);
      } else {
        for (CSM_U32 i = 0; i < kApBurstInsns &&
             __atomic_load_n(&M->Running, __ATOMIC_RELAXED) &&
             !Cpu->Halted &&
             __atomic_load_n(&Ap->State, __ATOMIC_RELAXED) == CSM_AP_RUNNING; i++) {
          CSM_BOOL WasIf      = (Cpu->Rflags & X86_FLAG_IF) != 0ULL;
          CSM_BOOL WasInhibit = (Cpu->InhibitIrq != 0u);
          if (!CsmCpuStepOne(M)) {
            break;
          }
          if (!Cpu->InhibitIrq && (Cpu->Rflags & X86_FLAG_IF) != 0ULL) {
            CSM_BOOL Chk = (__atomic_load_n(&Cpu->IrqCheckPending, __ATOMIC_ACQUIRE) != 0u);
            if (WasInhibit || !WasIf || Chk) {
              if (Chk) __atomic_store_n(&Cpu->IrqCheckPending, 0u, __ATOMIC_RELEASE);
              if (__atomic_load_n(&Cpu->LapicIrrMaxVec, __ATOMIC_RELAXED) != 0u) {
                break;
              }
            }
          }
        }
      }

      CSM_U64 NowNs = CoreNowNs(M);
      CsmLapicTickVcpu(M, VcpuId, NowNs);
      if (__atomic_exchange_n(&Ap->PendingNmi, 0u, __ATOMIC_ACQ_REL) != 0u) {
        Cpu->Halted = 0u;
        CsmDeliverExternalInterrupt(M, 2u);
      } else if ((Cpu->Rflags & X86_FLAG_IF) != 0ULL && Cpu->InhibitIrq == 0u) {
        CSM_S32 IrqVec = CsmInterruptPollVcpu(M, VcpuId);
        if (IrqVec >= 0) {
          Cpu->Halted = 0u;
          CsmDeliverExternalInterrupt(M, (CSM_U8)IrqVec);
        }
      }
    }
  }

  CsmJitDestroyForVcpu(M, VcpuId);
  __atomic_store_n(&Ap->State, CSM_AP_STOPPED, __ATOMIC_RELEASE);
  __atomic_store_n(&Ap->HostOnline, 0u, __ATOMIC_RELEASE);
}
