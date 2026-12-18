/** @file
  Aurora CSM - Native Host CLI Runner & E2E Harness (macOS / Linux AArch64/x64).

  Boots real x86 / x86_64 ISOs (Legacy BIOS El Torito AND UEFI x64/IA32) on
  the development host with RWX JIT + framebuffer PPM capture + COM1 serial
  output so full boot paths can be verified before flashing J813.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#else
#define _DARWIN_C_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__) && defined(__aarch64__)
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#endif

#include <pthread.h>
#include "../AuroraCsmMachine.h"

typedef struct {
  int          CdFd;
  CSM_U64      CdSize;
  int          HddFd;
  CSM_U8       *HddRam;
  CSM_U64      HddSize;
  FILE         *SerialLog;
  char         FbOutPath[512];
  CSM_U32      *LastFb;
  CSM_U32      LastW;
  CSM_U32      LastH;
  CSM_U32      PresentCount;
  CSM_U64      FbIntervalNs;
  CSM_U64      LastFbWriteNs;
  CSM_BOOL     Quiet;
  CSM_BOOL     TsoSim;
  CSM_BOOL     AllowHostTso;
  CSM_BOOL     DiagDump;
  CSM_U64      DumpVa;
  CSM_U64      StartNs;
  CSM_U64      MaxSecs;
  CSM_U64      LastStatNs;
  CSM_U64      LastStatInsns;
  CSM_U64      KeyAtSec;
  CSM_U16      KeyScancode;
  CSM_U8       KeyAscii;
  CSM_BOOL     KeySent;
  const char   *TypeStr;
  CSM_U64      TypeAtSec;
  CSM_U32      TypeIdx;
  CSM_U64      TypeNextNs;
  CSM_PXE_TEST_SERVER *PxeSrv;
  CSM_U8       *PxeNbpBuf;
  CSM_U32      PxeNbpLen;
  CSM_U64      AudioFramesOut;
  CSM_MACHINE  *Machine;
} HOST_CTX;

static void HostAudioOutPcm(void *Ctx, const CSM_S16 *Samples, CSM_U32 FrameCount,
                            CSM_U32 SampleRateHz, CSM_U32 Channels) {
  HOST_CTX *H = (HOST_CTX *)Ctx;
  (void)Samples; (void)SampleRateHz; (void)Channels;
  if (H) H->AudioFramesOut += FrameCount;
}

static void HostDumpVgaText(const CSM_MACHINE *M, const char *Tag) {
  if (!M || !M->Ram) return;
  if (M->Vga.VbeEnabled) {
    fprintf(stderr, "[VGA %s] VBE active %ux%ux%u LFB=0x%llx\n",
            Tag, M->Vga.Width, M->Vga.Height, M->Vga.Bpp,
            (unsigned long long)CSM_GPA_LFB_BASE);
    return;
  }
  CSM_BOOL Any = CSM_FALSE;
  for (CSM_U32 r = 0; r < 25; r++) {
    char Line[81];
    int LastNonSpace = -1;
    for (CSM_U32 c = 0; c < 80; c++) {
      CSM_U8 Ch = M->Ram[0xB8000u + (r * 80u + c) * 2u];
      if (Ch >= 0x20 && Ch <= 0x7E) {
        Line[c] = (char)Ch;
        if (Ch != ' ') LastNonSpace = (int)c;
      } else {
        Line[c] = ' ';
      }
    }
    if (LastNonSpace >= 0) {
      if (!Any) {
        fprintf(stderr, "--- [VGA TEXT %s] ---\n", Tag);
        Any = CSM_TRUE;
      }
      Line[LastNonSpace + 1] = '\0';
      fprintf(stderr, "  %02u: %s\n", r, Line);
    }
  }
  if (Any) fprintf(stderr, "--- [END VGA TEXT] ---\n");
}

static CSM_U64 HostGetDiskSize(void *Ctx, CSM_U32 DriveId) {
  HOST_CTX *H = (HOST_CTX *)Ctx;
  if (DriveId == CSM_DRIVE_CDROM) return H->CdSize;
  if (DriveId == CSM_DRIVE_HDD) return H->HddSize;
  return 0;
}

static CSM_BOOL HostReadDisk(void *Ctx, CSM_U32 DriveId, CSM_U64 Off, CSM_U32 Len, void *OutBuf) {
  HOST_CTX *H = (HOST_CTX *)Ctx;
  if (DriveId == CSM_DRIVE_HDD && H->HddRam) {
    if (Off >= H->HddSize) return CSM_FALSE;
    CSM_U64 Avail = H->HddSize - Off;
    CSM_U32 Copy = (Len <= Avail) ? Len : (CSM_U32)Avail;
    memcpy(OutBuf, H->HddRam + Off, Copy);
    if (Copy < Len) memset((CSM_U8 *)OutBuf + Copy, 0, Len - Copy);
    return CSM_TRUE;
  }
  int Fd = (DriveId == CSM_DRIVE_CDROM) ? H->CdFd : H->HddFd;
  CSM_U64 Sz = (DriveId == CSM_DRIVE_CDROM) ? H->CdSize : H->HddSize;
  if (Fd < 0 || Off >= Sz) return CSM_FALSE;
  CSM_U32 Done = 0;
  CSM_U8 *Dst = (CSM_U8 *)OutBuf;
  while (Done < Len) {
    CSM_U64 Pos = Off + Done;
    if (Pos >= Sz) {
      memset(Dst + Done, 0, Len - Done);
      return CSM_TRUE;
    }
    size_t Want = Len - Done;
    if (Pos + Want > Sz) Want = (size_t)(Sz - Pos);
    ssize_t N = pread(Fd, Dst + Done, Want, (off_t)Pos);
    if (N <= 0) return CSM_FALSE;
    Done += (CSM_U32)N;
  }
  return CSM_TRUE;
}

static CSM_BOOL HostWriteDisk(void *Ctx, CSM_U32 DriveId, CSM_U64 Off, CSM_U32 Len, const void *InBuf) {
  HOST_CTX *H = (HOST_CTX *)Ctx;
  if (DriveId == CSM_DRIVE_HDD && H->HddRam) {
    if (Off + Len > H->HddSize) return CSM_FALSE;
    memcpy(H->HddRam + Off, InBuf, Len);
    return CSM_TRUE;
  }
  if (DriveId != CSM_DRIVE_HDD || H->HddFd < 0) return CSM_FALSE;
  CSM_U32 Done = 0;
  const CSM_U8 *Src = (const CSM_U8 *)InBuf;
  while (Done < Len) {
    ssize_t N = pwrite(H->HddFd, Src + Done, Len - Done, (off_t)(Off + Done));
    if (N <= 0) return CSM_FALSE;
    Done += (CSM_U32)N;
  }
  return CSM_TRUE;
}

static void WritePpm(const char *Path, const CSM_U32 *Pixels, CSM_U32 W, CSM_U32 H) {
  FILE *F = fopen(Path, "wb");
  if (!F) return;
  fprintf(F, "P6\n%u %u\n255\n", W, H);
  CSM_U8 *Row = (CSM_U8 *)malloc((size_t)W * 3u);
  if (Row) {
    for (CSM_U32 Y = 0; Y < H; Y++) {
      for (CSM_U32 X = 0; X < W; X++) {
        CSM_U32 Px = Pixels[Y * W + X];
        Row[X * 3 + 0] = (CSM_U8)((Px >> 16) & 0xFFu);
        Row[X * 3 + 1] = (CSM_U8)((Px >> 8) & 0xFFu);
        Row[X * 3 + 2] = (CSM_U8)(Px & 0xFFu);
      }
      fwrite(Row, 1, (size_t)W * 3u, F);
    }
    free(Row);
  }
  fclose(F);
}

static CSM_U64 HostGetTicksNs(void *Ctx);

static void HostPresentFb(void *Ctx, const CSM_U32 *Pixels, CSM_U32 W, CSM_U32 H, CSM_U32 Pitch) {
  HOST_CTX *Hc = (HOST_CTX *)Ctx;
  if (!Pixels || W == 0 || H == 0) return;
  Hc->PresentCount++;
  if (Hc->LastW != W || Hc->LastH != H || !Hc->LastFb) {
    free(Hc->LastFb);
    Hc->LastFb = (CSM_U32 *)malloc((size_t)W * H * sizeof(CSM_U32));
    Hc->LastW = W;
    Hc->LastH = H;
  }
  if (Hc->LastFb) {
    for (CSM_U32 Y = 0; Y < H; Y++) {
      memcpy(Hc->LastFb + Y * W, Pixels + Y * Pitch, (size_t)W * sizeof(CSM_U32));
    }
    if (Hc->FbIntervalNs > 0ULL && Hc->FbOutPath[0] != '\0') {
      CSM_U64 Now = HostGetTicksNs(Ctx);
      if (Now - Hc->LastFbWriteNs >= Hc->FbIntervalNs) {
        Hc->LastFbWriteNs = Now;
        char TmpPath[528];
        snprintf(TmpPath, sizeof(TmpPath), "%s.tmp", Hc->FbOutPath);
        WritePpm(TmpPath, Hc->LastFb, W, H);
        rename(TmpPath, Hc->FbOutPath);
      }
    }
  }
}

static CSM_U16 HostAsciiToPs2(char Ch) {
  static const CSM_U8 kAlpha[26] = {
    0x1E,0x30,0x2E,0x20,0x12,0x21,0x22,0x23,0x17,0x24,0x25,0x26,0x32,
    0x31,0x18,0x19,0x10,0x13,0x1F,0x14,0x16,0x2F,0x11,0x2D,0x15,0x2C
  };
  if (Ch >= 'a' && Ch <= 'z') return kAlpha[Ch - 'a'];
  if (Ch >= 'A' && Ch <= 'Z') return kAlpha[Ch - 'A'];
  if (Ch >= '1' && Ch <= '9') return (CSM_U16)(0x02 + (Ch - '1'));
  if (Ch == '0') return 0x0B;
  switch (Ch) {
    case '\r': case '\n': return 0x1C;
    case ' ':  return 0x39;
    case '\t': return 0x0F;
    case '\b': return 0x0E;
    case '.':  return 0x34;
    case ',':  return 0x33;
    case '/':  return 0x35;
    case '\\': return 0x2B;
    case ':':  return 0x27;
    case '-':  return 0x0C;
    case '=':  return 0x0D;
    case 0x1B: return 0x01;
    default:   return 0;
  }
}

static CSM_U32 HostPollInput(void *Ctx, CSM_INPUT_EVENT *Events, CSM_U32 MaxEvents) {
  HOST_CTX *H = (HOST_CTX *)Ctx;
  CSM_U32 Count = 0;
  CSM_U64 NowNs = HostGetTicksNs(Ctx);
  if (H->StartNs == 0) {
    H->StartNs = NowNs;
    H->LastStatNs = NowNs;
  }
  CSM_U64 ElapNs = NowNs - H->StartNs;

  if (H->KeyScancode != 0 && !H->KeySent && ElapNs >= H->KeyAtSec * 1000000000ULL && MaxEvents >= 2) {
    H->KeySent = CSM_TRUE;
    Events[Count].Kind = CSM_INPUT_KEY_DOWN;
    Events[Count].Param1 = H->KeyScancode;
    Events[Count].Param2 = H->KeyAscii;
    Count++;
    Events[Count].Kind = CSM_INPUT_KEY_UP;
    Events[Count].Param1 = H->KeyScancode;
    Events[Count].Param2 = 0;
    Count++;
    fprintf(stderr, "[HOST] Injected key sc=0x%x ascii=0x%x at %.1fs\n",
            H->KeyScancode, H->KeyAscii, (double)ElapNs / 1e9);
  }

  if (H->TypeStr && H->TypeStr[H->TypeIdx] != '\0' &&
      ElapNs >= H->TypeAtSec * 1000000000ULL && NowNs >= H->TypeNextNs && Count + 2u <= MaxEvents) {
    char Ch = H->TypeStr[H->TypeIdx++];
    if (Ch == '~') {
      H->TypeNextNs = NowNs + 2000000000ULL;
    } else {
      if (Ch == '\\' && H->TypeStr[H->TypeIdx] == 'n') { Ch = '\r'; H->TypeIdx++; }
      else if (Ch == '\\' && H->TypeStr[H->TypeIdx] == 'r') { Ch = '\r'; H->TypeIdx++; }
      CSM_U16 Sc = HostAsciiToPs2(Ch);
      if (Sc != 0) {
        Events[Count].Kind = CSM_INPUT_KEY_DOWN; Events[Count].Param1 = Sc; Events[Count].Param2 = (CSM_U8)Ch; Count++;
        Events[Count].Kind = CSM_INPUT_KEY_UP;   Events[Count].Param1 = Sc; Events[Count].Param2 = 0; Count++;
      }
      H->TypeNextNs = NowNs + 150000000ULL;
    }
  }

  if (H->Machine && NowNs - H->LastStatNs >= 3000000000ULL) {
    CSM_MACHINE *M = H->Machine;
    CSM_U64 TotInsns = CsmTotalInsnCount(M);
    double Dt = (double)(NowNs - H->LastStatNs) / 1e9;
    double Mips = (double)(TotInsns - H->LastStatInsns) / (Dt * 1e6);
    H->LastStatNs = NowNs;
    H->LastStatInsns = TotInsns;
    CSM_U32 OnlineAps = 0;
    for (CSM_U32 v = 1u; v < M->NumVcpus; v++) {
      CSM_AP_VCPU *Ap = CsmGetApVcpu(M, v);
      if (Ap && __atomic_load_n(&Ap->State, __ATOMIC_RELAXED) == CSM_AP_RUNNING) {
        OnlineAps++;
      }
    }
    fprintf(stderr,
            "[STAT %.1fs] Insns=%llu (%.1f MIPS, CPUs=%u/%u) Mode=0x%x CS=%04x RIP=0x%llx CR0=0x%llx CR3=0x%llx EFER=0x%llx HLT=%u Pres=%u VBE=%ux%u\n",
            (double)ElapNs / 1e9,
            (unsigned long long)TotInsns, Mips,
            1u + OnlineAps, M->NumVcpus,
            M->Cpu.ModeFlags, M->Cpu.Seg[X86_SEG_CS].Selector,
            (unsigned long long)M->Cpu.Rip,
            (unsigned long long)M->Cpu.Cr0,
            (unsigned long long)M->Cpu.Cr3,
            (unsigned long long)M->Cpu.Efer,
            M->Cpu.Halted, H->PresentCount,
            M->Vga.VbeEnabled ? M->Vga.Width : 0u,
            M->Vga.VbeEnabled ? M->Vga.Height : 0u);
    if (H->FbOutPath[0] && H->LastFb && H->LastW > 0 && H->LastH > 0) {
      WritePpm(H->FbOutPath, H->LastFb, H->LastW, H->LastH);
    }
  }

  if (H->MaxSecs > 0 && ElapNs >= H->MaxSecs * 1000000000ULL && Count < MaxEvents) {
    Events[Count++].Kind = CSM_INPUT_EXIT_REQUEST;
  }
  return Count;
}

static void HostSerialOut(void *Ctx, CSM_U8 Byte) {
  HOST_CTX *H = (HOST_CTX *)Ctx;
  if (!H->Quiet) {
    fputc((int)Byte, stdout);
    fflush(stdout);
  }
  if (H->SerialLog) {
    fputc((int)Byte, H->SerialLog);
    fflush(H->SerialLog);
  }
}

static CSM_BOOL HostSerialIn(void *Ctx, CSM_U8 *OutByte) {
  (void)Ctx; (void)OutByte;
  return CSM_FALSE;
}

static CSM_U64 HostGetTicksNs(void *Ctx) {
  (void)Ctx;
  struct timespec Ts;
  clock_gettime(CLOCK_MONOTONIC, &Ts);
  return (CSM_U64)Ts.tv_sec * 1000000000ULL + (CSM_U64)Ts.tv_nsec;
}

static void HostGetWallClock(void *Ctx, CSM_U16 *Year, CSM_U8 *Mon, CSM_U8 *Day,
                             CSM_U8 *Hour, CSM_U8 *Min, CSM_U8 *Sec) {
  (void)Ctx;
  time_t Now = time(NULL);
  struct tm Tm;
  gmtime_r(&Now, &Tm);
  *Year = (CSM_U16)(Tm.tm_year + 1900);
  *Mon  = (CSM_U8)(Tm.tm_mon + 1);
  *Day  = (CSM_U8)Tm.tm_mday;
  *Hour = (CSM_U8)Tm.tm_hour;
  *Min  = (CSM_U8)Tm.tm_min;
  *Sec  = (CSM_U8)Tm.tm_sec;
}

static CSM_BOOL HostSetTso(void *Ctx, CSM_BOOL Enable) {
  HOST_CTX *H = (HOST_CTX *)Ctx;
  H->TsoSim = (Enable && H->AllowHostTso);
  return H->TsoSim;
}

static CSM_BOOL HostQueryTso(void *Ctx) {
  HOST_CTX *H = (HOST_CTX *)Ctx;
  return H->TsoSim;
}

static void HostLog(void *Ctx, const char *Msg) {
  (void)Ctx;
  fprintf(stderr, "%s", Msg);
}

static void *HostAllocJit(void *Ctx, CSM_SIZE Bytes) {
  (void)Ctx;
  int Flags = MAP_PRIVATE | MAP_ANON;
#if defined(__APPLE__) && defined(__aarch64__)
  Flags |= MAP_JIT;
#endif
  void *P = mmap(NULL, Bytes, PROT_READ | PROT_WRITE | PROT_EXEC, Flags, -1, 0);
  if (P == MAP_FAILED) return NULL;
  return P;
}

static void HostFreeJit(void *Ctx, void *Ptr, CSM_SIZE Bytes) {
  (void)Ctx;
  if (Ptr) munmap(Ptr, Bytes);
}

static void HostFlushICache(void *Addr, CSM_SIZE Bytes) {
#if defined(__APPLE__) && defined(__aarch64__)
  sys_icache_invalidate(Addr, Bytes);
#elif defined(__GNUC__) || defined(__clang__)
  __builtin___clear_cache((char *)Addr, (char *)Addr + Bytes);
#else
  (void)Addr; (void)Bytes;
#endif
}

static void HostJitWriteProtect(CSM_BOOL WriteEnable) {
#if defined(__APPLE__) && defined(__aarch64__)
  pthread_jit_write_protect_np(WriteEnable ? 0 : 1);
#else
  (void)WriteEnable;
#endif
}

typedef struct {
  CSM_MACHINE *Machine;
  CSM_U32      VcpuId;
} HOST_AP_ARG;

static void *HostApThread(void *Arg) {
  HOST_AP_ARG *A = (HOST_AP_ARG *)Arg;
  CsmRunApWorker(A->Machine, A->VcpuId);
  return NULL;
}

int main(int argc, char **argv) {
  const char *IsoPath = NULL;
  const char *HddPath = NULL;
  const char *PxeNbpPath = NULL;
  CSM_U8 BootDeviceOrder = 0u;
  CSM_BOOL HddCow = CSM_FALSE;
  const char *FbPath = NULL;
  const char *SerialPath = NULL;
  CSM_U64 RamMiB = 512;
  CSM_U64 HddRamMiB = 0;
  CSM_U64 MaxSteps = 0;
  CSM_U64 MaxSecs = 0;
  CSM_U64 KeyEnterAt = 0;
  const char *TypeStr = NULL;
  CSM_U64 TypeAtSec = 0;
  CSM_BOOL DiagDump = CSM_FALSE;
  CSM_U64 DumpVa = 0;
  CSM_U32 NumCpus = 1u;
  CSM_BOOT_MODE Mode = CSM_BOOT_AUTO;
  CSM_BOOL EnableJit = CSM_TRUE;
  CSM_BOOL EnableTso = CSM_TRUE;
  CSM_BOOL NoPeriph  = CSM_FALSE;
  CSM_U64  FbIntervalMs = 0;

  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--iso") == 0 && i + 1 < argc) IsoPath = argv[++i];
    else if (strcmp(argv[i], "--pxe-nbp") == 0 && i + 1 < argc) PxeNbpPath = argv[++i];
    else if (strcmp(argv[i], "--boot-order") == 0 && i + 1 < argc) {
      const char *o = argv[++i];
      if (strcmp(o, "iso") == 0) BootDeviceOrder = 1u;
      else if (strcmp(o, "usb") == 0) BootDeviceOrder = 2u;
      else if (strcmp(o, "hdd") == 0) BootDeviceOrder = 3u;
      else if (strcmp(o, "pxe") == 0) BootDeviceOrder = 4u;
      else BootDeviceOrder = 0u;
    }
    else if (strcmp(argv[i], "--hdd") == 0 && i + 1 < argc) HddPath = argv[++i];
    else if (strcmp(argv[i], "--hdd-cow") == 0 && i + 1 < argc) { HddPath = argv[++i]; HddCow = CSM_TRUE; }
    else if (strcmp(argv[i], "--hdd-mib") == 0 && i + 1 < argc) HddRamMiB = (CSM_U64)strtoull(argv[++i], NULL, 0);
    else if (strcmp(argv[i], "--fb") == 0 && i + 1 < argc) FbPath = argv[++i];
    else if (strcmp(argv[i], "--fb-interval-ms") == 0 && i + 1 < argc) FbIntervalMs = (CSM_U64)strtoull(argv[++i], NULL, 0);
    else if (strcmp(argv[i], "--serial") == 0 && i + 1 < argc) SerialPath = argv[++i];
    else if (strcmp(argv[i], "--ram") == 0 && i + 1 < argc) RamMiB = (CSM_U64)strtoull(argv[++i], NULL, 0);
    else if (strcmp(argv[i], "--cpus") == 0 && i + 1 < argc) NumCpus = (CSM_U32)strtoul(argv[++i], NULL, 0);
    else if (strcmp(argv[i], "--max-steps") == 0 && i + 1 < argc) MaxSteps = (CSM_U64)strtoull(argv[++i], NULL, 0);
    else if (strcmp(argv[i], "--max-secs") == 0 && i + 1 < argc) MaxSecs = (CSM_U64)strtoull(argv[++i], NULL, 0);
    else if (strcmp(argv[i], "--key-enter-at") == 0 && i + 1 < argc) KeyEnterAt = (CSM_U64)strtoull(argv[++i], NULL, 0);
    else if (strcmp(argv[i], "--type") == 0 && i + 1 < argc) TypeStr = argv[++i];
    else if (strcmp(argv[i], "--type-at") == 0 && i + 1 < argc) TypeAtSec = (CSM_U64)strtoull(argv[++i], NULL, 0);
    else if (strcmp(argv[i], "--diag") == 0) DiagDump = CSM_TRUE;
    else if (strcmp(argv[i], "--dump-va") == 0 && i + 1 < argc) DumpVa = (CSM_U64)strtoull(argv[++i], NULL, 0);
    else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
      const char *m = argv[++i];
      if (strcmp(m, "bios") == 0) Mode = CSM_BOOT_LEGACY_BIOS;
      else if (strcmp(m, "uefi64") == 0) Mode = CSM_BOOT_UEFI_X64;
      else if (strcmp(m, "uefi32") == 0) Mode = CSM_BOOT_UEFI_IA32;
      else Mode = CSM_BOOT_AUTO;
    }
    else if (strcmp(argv[i], "--no-jit") == 0) EnableJit = CSM_FALSE;
    else if (strcmp(argv[i], "--no-tso") == 0) EnableTso = CSM_FALSE;
    else if (strcmp(argv[i], "--no-periph") == 0) NoPeriph = CSM_TRUE;
    else {
      fprintf(stderr, "Usage: %s [--iso <path>] [--hdd|--hdd-cow <path>] [--hdd-mib N] [--cpus 1..4] [--mode auto|bios|uefi64|uefi32] [--ram MiB] [--max-steps N] [--max-secs N] [--key-enter-at S] [--fb out.ppm] [--serial out.log] [--no-jit]\n", argv[0]);
      return 2;
    }
  }

  HOST_CTX H;
  memset(&H, 0, sizeof(H));
  H.CdFd = -1;
  H.HddFd = -1;
  H.MaxSecs = MaxSecs;
  H.FbIntervalNs = FbIntervalMs * 1000000ULL;
  H.AllowHostTso = (NumCpus <= 1u); // macOS EL0 lacks ACTLR_EL1.EnTSO; SMP must emit DMB ISHLD/ISHST
  H.DiagDump = DiagDump;
  H.DumpVa = DumpVa;
  H.TypeStr = TypeStr;
  H.TypeAtSec = TypeAtSec;
  if (KeyEnterAt > 0) {
    H.KeyAtSec = KeyEnterAt;
    H.KeyScancode = 0x1Cu;
    H.KeyAscii = '\r';
  }
  if (IsoPath) {
    H.CdFd = open(IsoPath, O_RDONLY);
    if (H.CdFd < 0) { perror("open iso"); return 1; }
    struct stat St;
    if (fstat(H.CdFd, &St) != 0) { perror("fstat iso"); return 1; }
    H.CdSize = (CSM_U64)St.st_size;
  }
  if (PxeNbpPath) {
    int PFd = open(PxeNbpPath, O_RDONLY);
    if (PFd < 0) { perror("open pxe-nbp"); return 1; }
    struct stat St;
    if (fstat(PFd, &St) != 0 || St.st_size <= 0) { perror("fstat pxe-nbp"); close(PFd); return 1; }
    H.PxeNbpLen = (CSM_U32)St.st_size;
    H.PxeNbpBuf = (CSM_U8 *)malloc(H.PxeNbpLen);
    if (!H.PxeNbpBuf || read(PFd, H.PxeNbpBuf, H.PxeNbpLen) != (ssize_t)H.PxeNbpLen) {
      perror("read pxe-nbp"); close(PFd); return 1;
    }
    close(PFd);
    const char *BaseName = strrchr(PxeNbpPath, '/');
    BaseName = BaseName ? (BaseName + 1) : PxeNbpPath;
    H.PxeSrv = (CSM_PXE_TEST_SERVER *)calloc(1, sizeof(CSM_PXE_TEST_SERVER));
    CsmPxeTestServerInit(H.PxeSrv, BaseName, H.PxeNbpBuf, H.PxeNbpLen);
    if (BootDeviceOrder == 0u && !IsoPath && !HddPath) BootDeviceOrder = 4u;
  }
  if (HddPath) {
    H.HddFd = open(HddPath, HddCow ? O_RDONLY : O_RDWR);
    if (H.HddFd < 0) { perror("open hdd"); return 1; }
    struct stat St;
    if (fstat(H.HddFd, &St) != 0) { perror("fstat hdd"); return 1; }
    H.HddSize = (CSM_U64)St.st_size;
    if (HddCow) {
      H.HddRam = (CSM_U8 *)mmap(NULL, (size_t)H.HddSize, PROT_READ | PROT_WRITE, MAP_PRIVATE, H.HddFd, 0);
      if (H.HddRam == MAP_FAILED) { perror("mmap hdd-cow"); return 1; }
    }
  } else if (HddRamMiB > 0) {
    H.HddSize = HddRamMiB * 1024ULL * 1024ULL;
    H.HddRam = (CSM_U8 *)mmap(NULL, (size_t)H.HddSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (H.HddRam == MAP_FAILED) { perror("mmap hdd-ram"); return 1; }
  }
  if (SerialPath) H.SerialLog = fopen(SerialPath, "wb");
  if (FbPath) snprintf(H.FbOutPath, sizeof(H.FbOutPath), "%s", FbPath);

  CSM_U64 RamBytes = RamMiB * 1024ULL * 1024ULL;
  CSM_U8 *Ram = (CSM_U8 *)mmap(NULL, (size_t)RamBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  CSM_U8 *Vram = (CSM_U8 *)mmap(NULL, (size_t)CSM_GPA_LFB_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  CSM_SIZE ScratchSz = 16u * 1024u * 1024u;
  CSM_U8 *Scratch = (CSM_U8 *)calloc(1, ScratchSz);
  if (Ram == MAP_FAILED || Vram == MAP_FAILED || !Scratch) {
    fprintf(stderr, "Failed to allocate guest RAM/VRAM\n");
    return 1;
  }

  CSM_HOST_OPS Ops;
  memset(&Ops, 0, sizeof(Ops));
  Ops.Ctx = &H;
  Ops.GetDiskSize = HostGetDiskSize;
  Ops.ReadDisk = HostReadDisk;
  Ops.WriteDisk = HostWriteDisk;
  Ops.PresentFb = HostPresentFb;
  Ops.PollInput = HostPollInput;
  Ops.SerialOut = HostSerialOut;
  Ops.SerialIn = HostSerialIn;
  Ops.GetTicksNs = HostGetTicksNs;
  Ops.GetWallClock = HostGetWallClock;
  Ops.SetTso = HostSetTso;
  Ops.QueryTso = HostQueryTso;
  Ops.Log = HostLog;
  Ops.AllocJit = HostAllocJit;
  Ops.FreeJit = HostFreeJit;
  Ops.FlushICache = HostFlushICache;
  Ops.JitWriteProtect = HostJitWriteProtect;
  Ops.NumVcpus = NumCpus;
  Ops.BootDeviceOrder = BootDeviceOrder;
  if (NoPeriph) {
    Ops.DisableNic   = 1u;
    Ops.DisablePxe   = 1u;
    Ops.DisableAudio = 1u;
    Ops.DisableUsb   = 1u;
  }
  Ops.Audio.Ctx = &H;
  Ops.Audio.AudioOutPcm = HostAudioOutPcm;
  if (H.PxeSrv) {
    CsmPxeTestServerGetOps(H.PxeSrv, &Ops.Net);
    Ops.Net.GetTicksNs = HostGetTicksNs;
  }

  CSM_MACHINE *M = (CSM_MACHINE *)calloc(1, sizeof(CSM_MACHINE));
  if (!CsmMachineInit(M, &Ops, Ram, RamBytes, Vram, Scratch, ScratchSz, Mode, EnableTso, EnableJit)) {
    fprintf(stderr, "CsmMachineInit failed\n");
    return 1;
  }
  M->MaxSteps = MaxSteps;
  H.Machine = M;

  pthread_t ApThreads[CSM_MAX_VCPUS];
  HOST_AP_ARG ApArgs[CSM_MAX_VCPUS];
  CSM_U32 LaunchedAps = 0u;
  for (CSM_U32 v = 1u; v < M->NumVcpus; v++) {
    ApArgs[v].Machine = M;
    ApArgs[v].VcpuId  = v;
    if (pthread_create(&ApThreads[v], NULL, HostApThread, &ApArgs[v]) == 0) {
      LaunchedAps++;
    }
  }

  CSM_EXIT_REASON Reason = CsmMachineRun(M);

  for (CSM_U32 v = 1u; v < M->NumVcpus; v++) {
    if (v <= LaunchedAps) {
      pthread_join(ApThreads[v], NULL);
    }
  }
  CsmVgaPresentIfDirty(M);
  fprintf(stderr,
          "\n[AURORA-CSM-HOST] ExitReason=%d Insns=%llu (Total=%llu, vCPUs=%u) CS=%04x RIP=0x%llx Mode=0x%x CR0=0x%llx CR2=0x%llx CR3=0x%llx CR4=0x%llx EFER=0x%llx RFLAGS=0x%llx HLT=%u Presents=%u\n"
          "  RAX=0x%llx RBX=0x%llx RCX=0x%llx RDX=0x%llx RSI=0x%llx RDI=0x%llx RBP=0x%llx RSP=0x%llx\n",
          (int)Reason, (unsigned long long)M->Cpu.InsnCount,
          (unsigned long long)CsmTotalInsnCount(M), M->NumVcpus,
          M->Cpu.Seg[X86_SEG_CS].Selector, (unsigned long long)M->Cpu.Rip,
          M->Cpu.ModeFlags, (unsigned long long)M->Cpu.Cr0,
          (unsigned long long)M->Cpu.Cr2, (unsigned long long)M->Cpu.Cr3,
          (unsigned long long)M->Cpu.Cr4, (unsigned long long)M->Cpu.Efer,
          (unsigned long long)M->Cpu.Rflags, M->Cpu.Halted, H.PresentCount,
          (unsigned long long)M->Cpu.Regs[X86_RAX], (unsigned long long)M->Cpu.Regs[X86_RBX],
          (unsigned long long)M->Cpu.Regs[X86_RCX], (unsigned long long)M->Cpu.Regs[X86_RDX],
          (unsigned long long)M->Cpu.Regs[X86_RSI], (unsigned long long)M->Cpu.Regs[X86_RDI],
          (unsigned long long)M->Cpu.Regs[X86_RBP], (unsigned long long)M->Cpu.Regs[X86_RSP]);
  for (CSM_U32 v = 1u; v < M->NumVcpus; v++) {
    CSM_AP_VCPU *Ap = CsmGetApVcpu(M, v);
    if (Ap) {
      fprintf(stderr,
              "  [AP%u] State=%u Insns=%llu Mode=0x%x CS=%04x RIP=0x%llx CR0=0x%llx CR3=0x%llx CR8=%llu RFLAGS=0x%llx HLT=%u LAPIC_ID=0x%x LDR=0x%x SVR=0x%x\n",
              v, Ap->State, (unsigned long long)Ap->Cpu.InsnCount, Ap->Cpu.ModeFlags,
              Ap->Cpu.Seg[X86_SEG_CS].Selector, (unsigned long long)Ap->Cpu.Rip,
              (unsigned long long)Ap->Cpu.Cr0, (unsigned long long)Ap->Cpu.Cr3,
              (unsigned long long)Ap->Cpu.Cr8, (unsigned long long)Ap->Cpu.Rflags,
              Ap->Cpu.Halted, Ap->Lapic.Id, Ap->Lapic.Ldr, Ap->Lapic.Svr);
    }
  }
  if (H.DiagDump) {
    for (CSM_U32 v = 0u; v < M->NumVcpus; v++) {
      CsmSetVcpuId(v);
      CSM_CPU_STATE *Cpu = CsmVcpuCpu(M, v);
      CSM_LAPIC_STATE *L = CsmVcpuLapic(M, v);
      fprintf(stderr, "  [DIAG vCPU%u] CR8=%llu TPR=0x%x LDR=0x%x DFR=0x%x ICR=0x%x:%x LVTT=0x%x IRR=%08x.%08x.%08x.%08x.%08x.%08x.%08x.%08x ISR=%08x.%08x.%08x.%08x.%08x.%08x.%08x.%08x\n",
              v, (unsigned long long)Cpu->Cr8, L->Tpr, L->Ldr, L->Dfr, L->IcrHi, L->IcrLo, L->LvtTimer,
              L->Irr[7], L->Irr[6], L->Irr[5], L->Irr[4], L->Irr[3], L->Irr[2], L->Irr[1], L->Irr[0],
              L->Isr[7], L->Isr[6], L->Isr[5], L->Isr[4], L->Isr[3], L->Isr[2], L->Isr[1], L->Isr[0]);
      fprintf(stderr, "    RAX=%llx RCX=%llx RDX=%llx RBX=%llx RSP=%llx RBP=%llx RSI=%llx RDI=%llx R8=%llx R9=%llx R10=%llx R11=%llx\n",
              (unsigned long long)Cpu->Regs[0], (unsigned long long)Cpu->Regs[1],
              (unsigned long long)Cpu->Regs[2], (unsigned long long)Cpu->Regs[3],
              (unsigned long long)Cpu->Regs[4], (unsigned long long)Cpu->Regs[5],
              (unsigned long long)Cpu->Regs[6], (unsigned long long)Cpu->Regs[7],
              (unsigned long long)Cpu->Regs[8], (unsigned long long)Cpu->Regs[9],
              (unsigned long long)Cpu->Regs[10], (unsigned long long)Cpu->Regs[11]);
      CSM_U64 LinRip = (Cpu->ModeFlags & CSM_MODE_LMA)
                       ? Cpu->Rip
                       : (Cpu->Seg[X86_SEG_CS].Base + (Cpu->Rip & 0xFFFFFFFFULL));
      CSM_U64 BaseRip = (LinRip >= 16u) ? (LinRip - 16u) : 0u;
      fprintf(stderr, "    CODE@0x%llx (LinRIP=0x%llx, -16..+48): ",
              (unsigned long long)BaseRip, (unsigned long long)LinRip);
      for (CSM_U32 b = 0; b < 64u; b++) {
        CSM_U64 Phys = 0;
        CSM_U8 Byte = 0xCCu;
        if (CsmLinearTranslate(M, BaseRip + b, CSM_FALSE, CSM_FALSE, CSM_FALSE, &Phys)) {
          CsmPhysRead(M, Phys, 1u, &Byte);
        }
        fprintf(stderr, "%s%02x", (b == 16u) ? "|" : " ", Byte);
      }
      fprintf(stderr, "\n");
      if (v == 0u && H.DumpVa != 0ULL) {
        CSM_U64 Va0 = H.DumpVa;
        fprintf(stderr, "    DUMPVA@0x%llx (+0..+160):\n", (unsigned long long)Va0);
        for (CSM_U32 q = 0; q < 20u; q++) {
          CSM_U64 P = 0, Val = 0;
          if (CsmLinearTranslate(M, Va0 + q * 8ULL, CSM_FALSE, CSM_FALSE, CSM_FALSE, &P)) {
            CsmPhysRead(M, P, 8u, &Val);
          }
          if ((q % 4u) == 0u) fprintf(stderr, "      +%02x:", q * 8u);
          fprintf(stderr, " %016llx", (unsigned long long)Val);
          if ((q % 4u) == 3u) fprintf(stderr, "\n");
        }
      }
      if (v == 0u && (Cpu->ModeFlags & CSM_MODE_PE)) {
        CSM_BOOL Is64 = (Cpu->ModeFlags & CSM_MODE_CS64) != 0;
        CSM_U32 Step = Is64 ? 8u : 4u;
        fprintf(stderr, "    STACK@0x%llx:", (unsigned long long)Cpu->Regs[X86_RSP]);
        for (CSM_U32 k = 0; k < 160u; k++) {
          CSM_U64 Va = Cpu->Regs[X86_RSP] + (CSM_U64)k * Step;
          CSM_U64 Phys = 0;
          CSM_U64 Val = 0;
          if (CsmLinearTranslate(M, Va, CSM_FALSE, CSM_FALSE, CSM_FALSE, &Phys)) {
            CsmPhysRead(M, Phys, Step, &Val);
          }
          if ((k % 4u) == 0u) fprintf(stderr, "\n      +%03x:", k * Step);
          fprintf(stderr, Is64 ? " %016llx" : " %08llx", (unsigned long long)Val);
        }
        /* Resolve PE modules referenced on stack (RSP and RBP ranges) */
        fprintf(stderr, "\n    STACK_SYMS (RSP..+0x500 & RBP-0x100..+0x900):\n");
        for (int pass = 0; pass < 2; pass++) {
          CSM_U64 BaseSp = (pass == 0) ? Cpu->Regs[X86_RSP] : ((Cpu->Regs[X86_RBP] > Cpu->Regs[X86_RSP] + 0x200ULL) ? (Cpu->Regs[X86_RSP] + 0x500ULL) : (Cpu->Regs[X86_RSP] + 0x400ULL));
          CSM_U32 Count = (pass == 0) ? 160u : 700u;
          if (pass == 1 && (Cpu->Regs[X86_RBP] < 0x10000ULL)) continue;
          for (CSM_U32 k = 0; k < Count; k++) {
            CSM_U64 Va = BaseSp + (CSM_U64)k * Step;
            CSM_U64 Phys = 0, Val = 0;
            if (!CsmLinearTranslate(M, Va, CSM_FALSE, CSM_FALSE, CSM_FALSE, &Phys)) continue;
            CsmPhysRead(M, Phys, Step, &Val);
            if (Is64 ? (Val < 0xFFFFF80000000000ULL) : (Val < 0x80000000ULL || Val > 0xFFFF0000ULL)) continue;
            CSM_U64 Base = Val & ~0xFFFULL;
            for (CSM_U32 pg = 0; pg < 1024u && Base >= 0x1000u; pg++, Base -= 0x1000ULL) {
              CSM_U64 P = 0;
              CSM_U16 Mz = 0;
              if (!CsmLinearTranslate(M, Base, CSM_FALSE, CSM_FALSE, CSM_FALSE, &P)) break;
              CsmPhysRead(M, P, 2u, &Mz);
              if (Mz != 0x5A4Du) continue;
              CSM_U32 PeOff = 0, PeSig = 0;
              if (!CsmLinearTranslate(M, Base + 0x3Cu, CSM_FALSE, CSM_FALSE, CSM_FALSE, &P)) break;
              CsmPhysRead(M, P, 4u, &PeOff);
              if (PeOff > 0x800u) continue;
              if (!CsmLinearTranslate(M, Base + PeOff, CSM_FALSE, CSM_FALSE, CSM_FALSE, &P)) break;
              CsmPhysRead(M, P, 4u, &PeSig);
              if (PeSig != 0x00004550u) continue;
              CSM_U32 SizeOfImg = 0;
              if (CsmLinearTranslate(M, Base + PeOff + 0x50u, CSM_FALSE, CSM_FALSE, CSM_FALSE, &P)) {
                CsmPhysRead(M, P, 4u, &SizeOfImg);
              }
              if (Val - Base >= SizeOfImg) break;
              char Name[48];
              Name[0] = '\0';
              CSM_U32 DbgDirOff = Is64 ? (PeOff + 0x18u + 0x70u + 6u * 8u) : (PeOff + 0x18u + 0x60u + 6u * 8u);
              CSM_U32 DbgRva = 0, DbgSz = 0;
              if (CsmLinearTranslate(M, Base + DbgDirOff, CSM_FALSE, CSM_FALSE, CSM_FALSE, &P)) {
                CsmPhysRead(M, P, 4u, &DbgRva);
                CsmPhysRead(M, P + 4u, 4u, &DbgSz);
              }
              if (DbgRva > 0 && DbgRva < SizeOfImg && DbgSz >= 28u) {
                CSM_U32 CvRva = 0;
                if (CsmLinearTranslate(M, Base + DbgRva + 20u, CSM_FALSE, CSM_FALSE, CSM_FALSE, &P)) {
                  CsmPhysRead(M, P, 4u, &CvRva);
                }
                if (CvRva > 0 && CvRva + 24u < SizeOfImg) {
                  CSM_U32 Sig = 0;
                  if (CsmLinearTranslate(M, Base + CvRva, CSM_FALSE, CSM_FALSE, CSM_FALSE, &P)) {
                    CsmPhysRead(M, P, 4u, &Sig);
                  }
                  if (Sig == 0x53445352u) { /* 'RSDS' */
                    for (CSM_U32 c = 0; c < 47u; c++) {
                      CSM_U8 Ch = 0;
                      if (!CsmLinearTranslate(M, Base + CvRva + 24u + c, CSM_FALSE, CSM_FALSE, CSM_FALSE, &P)) break;
                      CsmPhysRead(M, P, 1u, &Ch);
                      Name[c] = (char)Ch;
                      if (Ch == 0) break;
                    }
                    Name[47] = '\0';
                  }
                }
              }
              fprintf(stderr, "      [%s@0x%llx]: 0x%llx = %s+0x%llx (base=0x%llx sz=0x%x)\n",
                      pass == 0 ? "RSP" : "RBP", (unsigned long long)Va,
                      (unsigned long long)Val, Name[0] ? Name : "<pe>",
                      (unsigned long long)(Val - Base), (unsigned long long)Base, SizeOfImg);
              break;
            }
          }
        }
        if (Cpu->Regs[X86_RDI] >= 0x80000000ULL) {
          CSM_U64 DBase = (Cpu->Regs[X86_RDI] - 16ULL) & ~7ULL;
          fprintf(stderr, "    MEM@RDI-16 (0x%llx):", (unsigned long long)DBase);
          for (CSM_U32 q = 0; q < 16u; q++) {
            CSM_U64 P = 0, Val = 0;
            if (CsmLinearTranslate(M, DBase + q * 8ULL, CSM_FALSE, CSM_FALSE, CSM_FALSE, &P)) {
              CsmPhysRead(M, P, 8u, &Val);
            }
            if ((q % 4u) == 0u) fprintf(stderr, "\n      +%02x:", q * 8u);
            fprintf(stderr, " %016llx", (unsigned long long)Val);
          }
          fprintf(stderr, "\n");
        }
        if (Is64 && Cpu->Seg[X86_SEG_GS].Base >= 0xFFFF000000000000ULL) {
          CSM_U64 P = 0, Kthr = 0, InitStk = 0, StkLim = 0, StkBase = 0;
          if (CsmLinearTranslate(M, Cpu->Seg[X86_SEG_GS].Base + 0x188ULL, CSM_FALSE, CSM_FALSE, CSM_FALSE, &P))
            CsmPhysRead(M, P, 8u, &Kthr);
          if (Kthr >= 0xFFFF000000000000ULL) {
            if (CsmLinearTranslate(M, Kthr + 0x28ULL, CSM_FALSE, CSM_FALSE, CSM_FALSE, &P)) CsmPhysRead(M, P, 8u, &InitStk);
            if (CsmLinearTranslate(M, Kthr + 0x30ULL, CSM_FALSE, CSM_FALSE, CSM_FALSE, &P)) CsmPhysRead(M, P, 8u, &StkLim);
            if (CsmLinearTranslate(M, Kthr + 0x240ULL, CSM_FALSE, CSM_FALSE, CSM_FALSE, &P)) CsmPhysRead(M, P, 8u, &StkBase);
          }
          fprintf(stderr, "    KTHREAD=0x%llx InitialStack=0x%llx StackLimit=0x%llx StackBase=0x%llx (GS=0x%llx)\n",
                  (unsigned long long)Kthr, (unsigned long long)InitStk,
                  (unsigned long long)StkLim, (unsigned long long)StkBase,
                  (unsigned long long)Cpu->Seg[X86_SEG_GS].Base);
        }
        fprintf(stderr, "    IDE0: st=0x%x bm=0x%x/%x prdt=0x%x | IDE1: st=0x%x bm=0x%x/%x prdt=0x%x | AHCI: ghc=0x%x\n",
                M->Ide.Chan[0].Status, M->Ide.Chan[0].BmCmd, M->Ide.Chan[0].BmStatus, M->Ide.Chan[0].BmPrdt,
                M->Ide.Chan[1].Status, M->Ide.Chan[1].BmCmd, M->Ide.Chan[1].BmStatus, M->Ide.Chan[1].BmPrdt,
                M->Ahci.Ghc);
        fprintf(stderr, "    PIC: M(imr=%02x irr=%02x isr=%02x) S(imr=%02x irr=%02x isr=%02x) | RTC: A=%02x B=%02x C=%02x | ACPI: pm1sts=%04x pm1en=%04x pm1cnt=%04x\n",
                M->Pic.Master.Imr, M->Pic.Master.Irr, M->Pic.Master.Isr,
                M->Pic.Slave.Imr, M->Pic.Slave.Irr, M->Pic.Slave.Isr,
                M->Rtc.Cmos[0x0A], M->Rtc.Cmos[0x0B], M->Rtc.Cmos[0x0C],
                M->Pci.Pm1Sts, M->Pci.Pm1En, M->Pci.Pm1Cnt);
        fprintf(stderr, "    IOAPIC unmasked:");
        for (CSM_U32 i = 0; i < 24u; i++) {
          if ((M->IoApic.Redir[i] & (1ULL << 16)) == 0 && (M->IoApic.Redir[i] & 0xFFu) != 0) {
            fprintf(stderr, " [%u]=0x%016llx", i, (unsigned long long)M->IoApic.Redir[i]);
          }
        }
        fprintf(stderr, "\n");
      }
      if (!(Cpu->ModeFlags & CSM_MODE_PE)) {
        CSM_U64 SpLin = Cpu->Seg[X86_SEG_SS].Base + (Cpu->Regs[X86_RSP] & 0xFFFFu);
        fprintf(stderr, "    RM SS=%04x DS=%04x ES=%04x EXC=%u/%u STK@0x%llx:",
                Cpu->Seg[X86_SEG_SS].Selector, Cpu->Seg[X86_SEG_DS].Selector,
                Cpu->Seg[X86_SEG_ES].Selector, Cpu->ExcVector, Cpu->ExcDepth,
                (unsigned long long)SpLin);
        for (CSM_U32 w = 0; w < 8u; w++) {
          CSM_U16 V = CsmPhysRead16(M, SpLin + w * 2u);
          fprintf(stderr, " %04x", V);
        }
        fprintf(stderr, "\n");
      }
    }
    CsmSetVcpuId(0u);
  }
  HostDumpVgaText(M, "EXIT");

  if (H.PxeSrv) {
    fprintf(stderr,
            "  [PXE-WIRE] DHCP_DISC=%u DHCP_REQ=%u ARP_REQ=%u TFTP_RRQ=%u TFTP_ACK=%u TX=%u RX=%u Downloaded=%uB BootFile='%s'\n",
            H.PxeSrv->DhcpDiscoverCount, H.PxeSrv->DhcpRequestCount,
            H.PxeSrv->ArpRequestCount, H.PxeSrv->TftpRrqCount,
            H.PxeSrv->TftpAckCount, H.PxeSrv->TxFrames, H.PxeSrv->RxFrames,
            M->Pxe.DownloadedBytes, M->Pxe.BootFile);
  }
  fprintf(stderr,
          "  [PERIPHERALS] e1000(RCTL=0x%x TCTL=0x%x TX=%u RX=%u) HDA(GCTL=0x%x PCM=%llu) xHCI(CMD=0x%x STS=0x%x) UHCI(CMD=0x%x)\n",
          M->E1000.Rctl, M->E1000.Tctl, M->E1000.StatTpt, M->E1000.StatTpr,
          M->Hda.Gctl, (unsigned long long)M->Hda.TotalPcmFramesOut,
          M->Xhci.UsbCmd, M->Xhci.UsbSts, M->Uhci.UsbCmd);
  if (H.FbOutPath[0] && H.LastFb && H.LastW > 0 && H.LastH > 0) {
    WritePpm(H.FbOutPath, H.LastFb, H.LastW, H.LastH);
    fprintf(stderr, "[AURORA-CSM-HOST] Saved framebuffer %ux%u to %s\n", H.LastW, H.LastH, H.FbOutPath);
  }

  CsmMachineDestroy(M);
  free(M);
  free(H.PxeSrv);
  free(H.PxeNbpBuf);
  free(H.LastFb);
  if (H.HddRam) munmap(H.HddRam, (size_t)H.HddSize);
  if (H.SerialLog) fclose(H.SerialLog);
  if (H.CdFd >= 0) close(H.CdFd);
  if (H.HddFd >= 0) close(H.HddFd);
  munmap(Ram, (size_t)RamBytes);
  munmap(Vram, (size_t)CSM_GPA_LFB_SIZE);
  free(Scratch);
  return (Reason == CSM_EXIT_SHUTDOWN || Reason == CSM_EXIT_MAX_STEPS || Reason == CSM_EXIT_USER_ESC) ? 0 : 1;
}
