/** @file
  Aurora CSM - Architecture-Agnostic AArch64 UEFI Host Application.

  Connects AuroraCsm's x86/x86_64 CSM + Class-2 UEFI runtime to:
  - Aura EL2 Hardware TSO & NV2 control HVC (AURORA_CSM_CTL_MAGIC)
  - Multi-source ISO streaming:
      1. Aura HvXfer host block bridge (multi-GiB ISOs from host Mac over USB)
      2. UEFI SimpleFileSystem (ESP / FAT32 / USB drives)
      3. Streaming NTFS reader (internal NVMe Windows partition)
      4. Raw El Torito BlockIo media
  - UEFI Graphics Output Protocol (direct VRAM with 10-bit Apple panel support)
  - Native Apple MTP DockChannel keyboard+trackpad + UEFI HID/Serial input
  - ARM Generic Timer (TimerLib) + UEFI Runtime Wall Clock
  - RWX AArch64 JIT code cache with D/I cache maintenance

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <PiDxe.h>
#include <Guid/FileInfo.h>
#include <Guid/GlobalVariable.h>
#include <Guid/ImageAuthentication.h>
#include <Library/AppleDTLib.h>
#include <Library/ArmHvcLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/Cpu.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/SimpleNetwork.h>
#include <Protocol/SimplePointer.h>
#include <Protocol/SimpleTextInEx.h>

#include <AuroraCsmCtl.h>
#include <AuroraCsmPostScreen.h>
#include "../AuroraBios/AuroraBiosConfig.h"
#include "../AuroraBios/AuroraMtpInput.h"
#include "../AuroraBios/AuroraNtfsReader.h"
#include "AuroraCsmMachine.h"

STATIC EFI_GUID  mAuroraBiosCfgGuid = AURORA_BIOS_CONFIG_GUID_INIT;

// ---------------------------------------------------------------------------
// ISO Backing Store (4-Tier Architecture-Agnostic Storage Bridge + LRU Cache)
// ---------------------------------------------------------------------------
typedef enum {
  ISO_SRC_NONE = 0,
  ISO_SRC_HV_XFER,
  ISO_SRC_UEFI_FILE,
  ISO_SRC_NTFS_STREAM,
  ISO_SRC_RAW_BLOCKIO
} ISO_SOURCE_KIND;

#define ISO_CACHE_SLOTS       32u
#define ISO_CACHE_BLOCK_SIZE  (512u * 1024u) // 512 KiB per slot = 16 MiB LRU cache (fast USB HvXfer!)

typedef struct {
  BOOLEAN  Valid;
  UINT64   BlockIdx;
  UINT64   LastUse;
  UINT8    *Data;
} ISO_CACHE_SLOT;

typedef struct {
  EFI_BLOCK_IO_PROTOCOL  *Blk;
  UINT8                  *Bounce;
  UINTN                  BounceSize;
} NTFS_BLK_READ_CTX;

typedef struct {
  ISO_SOURCE_KIND           Kind;
  UINT64                    SizeBytes;
  char                      Label[96];

  // HV_XFER backing
  UINT64                    XferBase;
  UINT64                    XferWin;
  UINT32                    XferWinSize;
  UINT32                    XferStreamTag;

  // UEFI SimpleFileSystem backing
  EFI_FILE_PROTOCOL         *File;

  // Streaming NTFS backing
  AURORA_NTFS_STREAM        *NtfsStream;
  NTFS_BLK_READ_CTX         NtfsCtx;

  // Raw BlockIo backing
  EFI_BLOCK_IO_PROTOCOL     *RawBlk;
  UINT8                     *RawBounce;
  UINT32                    RawBounceSize;

  // 4 MiB block cache
  ISO_CACHE_SLOT            Cache[ISO_CACHE_SLOTS];
  UINT8                     *CacheBacking;
  UINT64                    CacheClock;
} UEFI_ISO_BACKING;

#define UEFI_AP_STACK_SIZE     (256u * 1024u)
#define UEFI_AP_JIT_CACHE_SIZE (32u * 1024u * 1024u)

typedef struct {
  UINT64  MairEl1;   // +0x00
  UINT64  TcrEl1;    // +0x08
  UINT64  Ttbr0El1;  // +0x10
  UINT64  Ttbr1El1;  // +0x18
  UINT64  SctlrEl1;  // +0x20
  UINT64  CpacrEl1;  // +0x28
  UINT64  VbarEl1;   // +0x30
  UINT64  StackTop;  // +0x38
  UINT64  CEntry;    // +0x40
  UINT64  Machine;   // +0x48
  UINT64  VcpuId;    // +0x50
  UINT64  Reserved;  // +0x58
} UEFI_AP_BOOT_BLOCK;

// BSP Disk I/O Proxy for non-HV_XFER UEFI BlockIo/SimpleFileSystem media under SMP
typedef struct {
  volatile UINT32  State;      // 0 = idle, 1 = pending, 2 = done
  CSM_U32          DriveId;
  CSM_U64          Offset;
  CSM_U32          Length;
  VOID             *Buffer;
  BOOLEAN          IsWrite;
  CSM_BOOL         Result;
} UEFI_BSP_DISK_REQ;

// ---------------------------------------------------------------------------
// UEFI Host Runtime Context
// ---------------------------------------------------------------------------
typedef struct {
  UEFI_ISO_BACKING                   Iso;
  UINT8                              *RamDiskHdd;
  UINT64                             RamDiskHddSize;
  EFI_BLOCK_IO_PROTOCOL              *UsbHddBlk;
  UINT64                             UsbHddSize;
  UINT8                              *UsbHddBounce;
  UINT32                             UsbHddBounceSize;
  BOOLEAN                            BootFromUsbHdd;

  // Display GOP
  EFI_GRAPHICS_OUTPUT_PROTOCOL       *Gop;
  UINT32                             *FbBase;
  UINT32                             GopW;
  UINT32                             GopH;
  UINT32                             FbStride;
  BOOLEAN                            FbIs30Bit;
  BOOLEAN                            FbIsRgb;
  BOOLEAN                            FullHeightScale;
  UINT32                             RowScratch[8192];
  UINT32                             SrcPackScratch[4096];
  UINT16                             ScaleXEnd[4096];
  UINT32                             *LastFrame;
  UINT32                             LastFramePixels;
  BOOLEAN                            LastFrameValid;

  // Input
  AURORA_MTP_CONTEXT                 Mtp;
  BOOLEAN                            MtpReady;
  EFI_SIMPLE_POINTER_PROTOCOL        *Ptrs[8];
  UINTN                              PtrCount;
  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *Keys[8];
  UINTN                              KeyCount;
  UINT8                              PrevHidKeys[6];
  UINT8                              PrevHidMods;
  UINT8                              PrevMouseBtns;
  UINT8                              EscChordCount;

  // Aura EL2 CSM/TSO state
  BOOLEAN                            AuraHvcPresent;
  UINT64                             AuraCaps;
  UINT64                             AuraXferBase;
  BOOLEAN                            TsoActive;

  // Cached wall-clock base (zero gRT calls on APs!)
  UINT64                             WallBaseNs;
  UINT16                             WallBaseYear;
  UINT8                              WallBaseMon;
  UINT8                              WallBaseDay;
  UINT8                              WallBaseHour;
  UINT8                              WallBaseMin;
  UINT8                              WallBaseSec;

  // Platform-agnostic Multi-vCPU PSCI SMP state
  UINT32                             NumVcpus;
  UINT32                             LaunchedAps;
  UINT64                             ApMpidrs[CSM_MAX_VCPUS];
  EFI_PHYSICAL_ADDRESS               ApStackBase[CSM_MAX_VCPUS];
  VOID                               *ApJitBuf[CSM_MAX_VCPUS];
  UEFI_AP_BOOT_BLOCK                 *ApBootBlocks;
  VOID                               *ApTrampolinePage;
  EFI_PHYSICAL_ADDRESS               ApPtPages[256];
  UINTN                              ApPtPageCounts[256];
  UINT32                             ApPtPageCount;
  UEFI_BSP_DISK_REQ                  BspDiskReq;

  // Bare-Metal EL1 4 KiB Hardware MMU Shadow Paging resources (platform-agnostic)
  VOID                               *HwMmuVecPage;
  VOID                               *HwMmuArena[CSM_MAX_VCPUS];
  CSM_SIZE                           HwMmuArenaBytes;

  // Host UEFI SimpleNetworkProtocol bridge (USB-Ethernet -> Guest e1000 + Real PXE)
  EFI_SIMPLE_NETWORK_PROTOCOL        *HostSnp;
  BOOLEAN                            HostSnpReady;
  UINT8                              HostMac[6];
  UINT8                              CsmBootDeviceOrder;
  BOOLEAN                            CsmNicEnable;
  BOOLEAN                            CsmPxeEnable;
  BOOLEAN                            CsmAudioEnable;
  BOOLEAN                            CsmUsbEnable;
  BOOLEAN                            ExternalUsbBoot;

  // Live presentation & serial telemetry
  UINT64                             TimerFreq;
  BOOLEAN                            UseCntvct;
  UINT32                             LastPresentW;
  UINT32                             LastPresentH;
  UINT32                             PresentCount;
  UINT64                             StartNs;
  UINT64                             LastStatNs;
  UINT64                             LastStatInsns;
  CSM_MACHINE                        *Machine;
} UEFI_CSM_HOST_CTX;

STATIC inline UINT64
UefiNowNs (
  IN CONST UEFI_CSM_HOST_CTX  *H
  )
{
#if defined(__aarch64__) || defined(_M_ARM64)
  // Prefer untrapped CNTVCT_EL0 when live so UefiNowNs (PM_TMR/HPET/PIT/RTC/WRMSR TSC)
  // stays locked to the exact same virtual-counter epoch as inline JIT RDTSC even when
  // Aura EL2 advances CNTVOFF_EL2 for stolen_time during HvXfer USB block streaming.
  if (H != NULL && H->UseCntvct) {
    UINT64  Vct = 0ULL;
    __asm__ volatile ("mrs %0, cntvct_el0" : "=r"(Vct));
    if (H->TimerFreq == 24000000ULL) {
      return (Vct / 3ULL) * 125ULL + ((Vct % 3ULL) * 125ULL) / 3ULL;
    }
    return GetTimeInNanoSecond (Vct);
  }
#endif
  UINT64  Ticks = GetPerformanceCounter ();
  if (H != NULL && H->TimerFreq == 1000000000ULL) {
    return Ticks;
  }
  return GetTimeInNanoSecond (Ticks);
}

// ---------------------------------------------------------------------------
// Aura EL2 HVC Helpers (TSO + NV2 + HvXfer Discovery)
// ---------------------------------------------------------------------------
STATIC
BOOLEAN
QueryAuraCsmCaps (
  OUT UINT64  *CapsOut,
  OUT UINT64  *CpuCountOut,
  OUT UINT64  *XferBaseOut
  )
{
  ARM_HVC_ARGS  Args;

  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = AURORA_CSM_CTL_MAGIC;
  Args.Arg1 = AURORA_CSM_CTL_OP_QUERY;
  ArmCallHvc (&Args);
  if (Args.Arg0 != AURORA_CSM_CTL_ACK) {
    return FALSE;
  }
  if (CapsOut != NULL)     *CapsOut     = Args.Arg1;
  if (CpuCountOut != NULL) *CpuCountOut = Args.Arg2;
  if (XferBaseOut != NULL) *XferBaseOut = Args.Arg3;
  return TRUE;
}

STATIC
BOOLEAN
PrepareAuraCsmEl2 (
  IN  BOOLEAN  WantTso,
  IN  BOOLEAN  DisarmNv2,
  OUT UINT64   *CapsOut
  )
{
  ARM_HVC_ARGS  Args;

  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = AURORA_CSM_CTL_MAGIC;
  Args.Arg1 = AURORA_CSM_CTL_OP_PREPARE;
  Args.Arg2 = (WantTso ? AURORA_CSM_CTL_PREP_WANT_TSO : 0ULL) |
              (DisarmNv2 ? AURORA_CSM_CTL_PREP_DISARM_NV2 : 0ULL);
  ArmCallHvc (&Args);
  if (Args.Arg0 != AURORA_CSM_CTL_ACK) {
    return FALSE;
  }
  if (CapsOut != NULL) *CapsOut = Args.Arg2;
  return (Args.Arg1 == 0ULL);
}

STATIC
BOOLEAN
SetAuraTso (
  IN  BOOLEAN  Enable,
  OUT UINT64   *CapsOut
  )
{
  ARM_HVC_ARGS  Args;

  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = AURORA_CSM_CTL_MAGIC;
  Args.Arg1 = AURORA_CSM_CTL_OP_SET_TSO;
  Args.Arg2 = Enable ? 1ULL : 0ULL;
  ArmCallHvc (&Args);
  if (Args.Arg0 != AURORA_CSM_CTL_ACK) {
    return FALSE;
  }
  if (CapsOut != NULL) *CapsOut = Args.Arg2;
  return (Args.Arg1 == 0ULL);
}

STATIC
BOOLEAN
EnumAuraCsmCpu (
  IN  UINT32  DenseIdx,
  OUT UINT64  *MpidrOut,
  OUT UINT64  *MetaOut
  )
{
  ARM_HVC_ARGS  Args;

  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = AURORA_CSM_CTL_MAGIC;
  Args.Arg1 = AURORA_CSM_CTL_OP_ENUM_CPUS;
  Args.Arg2 = (UINT64)DenseIdx;
  ArmCallHvc (&Args);
  if (Args.Arg0 != AURORA_CSM_CTL_ACK || Args.Arg1 != 0ULL) {
    return FALSE;
  }
  if (MpidrOut != NULL) *MpidrOut = Args.Arg2;
  if (MetaOut != NULL)  *MetaOut  = Args.Arg3;
  return TRUE;
}

#if defined(__aarch64__) || defined(_M_ARM64)
STATIC
INT64
PsciCpuOn (
  IN UINT64  TargetMpidr,
  IN UINT64  EntryPhys,
  IN UINT64  ContextId
  )
{
  register UINT64  X0 __asm__ ("x0") = 0xC4000003ULL;  // PSCI_CPU_ON_AARCH64
  register UINT64  X1 __asm__ ("x1") = TargetMpidr;
  register UINT64  X2 __asm__ ("x2") = EntryPhys;
  register UINT64  X3 __asm__ ("x3") = ContextId;

  __asm__ volatile (
    "smc #0"
    : "+r" (X0)
    : "r" (X1), "r" (X2), "r" (X3)
    : "x4", "x5", "x6", "x7", "memory"
  );
  return (INT64)X0;
}

STATIC
VOID
UefiApCEntry (
  IN UEFI_AP_BOOT_BLOCK  *Blk
  )
{
  if (Blk == NULL || Blk->Machine == 0ULL) {
    return;
  }
#if defined(__aarch64__) || defined(_M_ARM64)
  {
    UINT64  Pfr0 = 0;
    __asm__ volatile ("mrs %0, id_aa64pfr0_el1" : "=r" (Pfr0));
    if (((Pfr0 >> 48) & 0xFULL) != 0ULL) {
      UINT64  DitVal = (1ULL << 24);
      __asm__ volatile ("msr S3_3_C4_C2_5, %0\n\tisb" : : "r" (DitVal));
    }
  }
#endif
  CsmSetVcpuId ((CSM_U32)Blk->VcpuId);
  CsmRunApWorker ((CSM_MACHINE *)(UINTN)Blk->Machine, (CSM_U32)Blk->VcpuId);
  // Returning enters the trampoline's PSCI CPU_OFF (0x84000002) park sequence.
}

#if defined(__aarch64__) || defined(_M_ARM64)
// Platform-agnostic ARMv8-A Stage-1 page-table filter for secondary AP cores.
// Clones only tables containing Device/NC/guarded descriptors and drops every
// non-Normal-Cacheable mapping so secondary cores (which never access MMIO)
// cannot trigger Apple P-core DMP speculative L2C access-fault SErrors on
// unpopulated MMIO holes (works identically across M1-M6, 4K/16K granules).
STATIC
UINT64
UefiCloneDramOnlyPt (
  IN OUT UEFI_CSM_HOST_CTX  *H,
  IN     UINT64             SrcPa,
  IN     UINT32             Level,
  IN     UINT32             Entries,
  IN     UINTN              TblBytes,
  IN     UINT64             PaMask,
  IN     UINT64             MairEl1,
  OUT    BOOLEAN            *ChangedOut
  )
{
  CONST UINT64  *Src = (CONST UINT64 *)(UINTN)SrcPa;
  BOOLEAN       HasNonDram = FALSE;
  BOOLEAN       HasTable   = FALSE;
  UINT32        ValidLeaf  = 0;

  *ChangedOut = FALSE;
  for (UINT32 i = 0; i < Entries; i++) {
    UINT64  D = Src[i];
    if ((D & 1ULL) == 0ULL) {
      continue;
    }
    if (Level < 3u && (D & 3ULL) == 3ULL) {
      HasTable = TRUE;
    } else {
      UINT32  AttrIdx  = (UINT32)((D >> 2) & 7ULL);
      UINT8   MairByte = (UINT8)((MairEl1 >> (AttrIdx * 8u)) & 0xFFULL);
      BOOLEAN IsNormalWb = ((D & (1ULL << 10)) != 0ULL) && ((MairByte & 0xF0u) >= 0x80u);
      if (IsNormalWb) {
        ValidLeaf++;
      } else {
        HasNonDram = TRUE;
      }
    }
  }

  if (!HasTable && !HasNonDram) {
    return (ValidLeaf > 0u) ? SrcPa : 0ULL;
  }
  if (!HasTable && ValidLeaf == 0u) {
    *ChangedOut = TRUE;
    return 0ULL;
  }

  if (H->ApPtPageCount >= 256u) {
    return SrcPa;
  }

  UINTN                 AllocPages = EFI_SIZE_TO_PAGES (TblBytes);
  UINTN                 ExtraPages = (TblBytes > EFI_PAGE_SIZE) ? (AllocPages - 1u) : 0u;
  EFI_PHYSICAL_ADDRESS  RawPa      = 0;
  if (EFI_ERROR (gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData, AllocPages + ExtraPages, &RawPa))) {
    return SrcPa;
  }
  UINT64  DstPa = ((UINT64)RawPa + (UINT64)TblBytes - 1ULL) & ~((UINT64)TblBytes - 1ULL);
  UINT64  *Dst  = (UINT64 *)(UINTN)DstPa;
  ZeroMem (Dst, TblBytes);

  BOOLEAN  AnyChanged = HasNonDram;
  UINT32   Kept       = 0;
  for (UINT32 i = 0; i < Entries; i++) {
    UINT64  D = Src[i];
    if ((D & 1ULL) == 0ULL) {
      continue;
    }
    if (Level < 3u && (D & 3ULL) == 3ULL) {
      BOOLEAN  SubChanged = FALSE;
      UINT64   SubPa      = UefiCloneDramOnlyPt (H, D & PaMask, Level + 1u, Entries, TblBytes, PaMask, MairEl1, &SubChanged);
      if (SubChanged) {
        AnyChanged = TRUE;
      }
      if (SubPa != 0ULL) {
        Dst[i] = (D & ~PaMask) | (SubPa & PaMask);
        Kept++;
      } else {
        AnyChanged = TRUE;
      }
    } else {
      UINT32  AttrIdx  = (UINT32)((D >> 2) & 7ULL);
      UINT8   MairByte = (UINT8)((MairEl1 >> (AttrIdx * 8u)) & 0xFFULL);
      if (((D & (1ULL << 10)) != 0ULL) && ((MairByte & 0xF0u) >= 0x80u)) {
        Dst[i] = D;
        Kept++;
      }
    }
  }

  if (!AnyChanged) {
    gBS->FreePages (RawPa, AllocPages + ExtraPages);
    return SrcPa;
  }
  if (Kept == 0u) {
    gBS->FreePages (RawPa, AllocPages + ExtraPages);
    *ChangedOut = TRUE;
    return 0ULL;
  }

  WriteBackDataCacheRange (Dst, TblBytes);
  H->ApPtPages[H->ApPtPageCount]      = RawPa;
  H->ApPtPageCounts[H->ApPtPageCount] = AllocPages + ExtraPages;
  H->ApPtPageCount++;
  *ChangedOut = TRUE;
  return DstPa;
}

STATIC
UINT64
UefiBuildApDramOnlyTtbr0 (
  IN OUT UEFI_CSM_HOST_CTX  *H,
  IN     UINT64             Ttbr0El1,
  IN     UINT64             TcrEl1,
  IN     UINT64             MairEl1
  )
{
  UINT32  Tg0    = (UINT32)((TcrEl1 >> 14) & 3ULL);
  UINT32  T0Sz   = (UINT32)(TcrEl1 & 0x3FULL);
  UINT32  IaBits = (T0Sz < 64u) ? (64u - T0Sz) : 48u;
  UINT32  Entries, StartLevel;
  UINTN   TblBytes;
  UINT64  PaMask;

  if (Tg0 == 0u) {
    Entries    = 512u;
    TblBytes   = 4096u;
    PaMask     = 0x0000FFFFFFFFF000ULL;
    StartLevel = (IaBits > 39u) ? 0u : ((IaBits > 30u) ? 1u : 2u);
  } else if (Tg0 == 2u) {
    Entries    = 2048u;
    TblBytes   = 16384u;
    PaMask     = 0x0000FFFFFFFFC000ULL;
    StartLevel = (IaBits > 47u) ? 0u : ((IaBits > 36u) ? 1u : 2u);
  } else {
    return Ttbr0El1;
  }

  UINT64   RootPa  = Ttbr0El1 & PaMask;
  BOOLEAN  Changed = FALSE;
  UINT64   NewRoot = UefiCloneDramOnlyPt (H, RootPa, StartLevel, Entries, TblBytes, PaMask, MairEl1, &Changed);
  if (NewRoot == 0ULL || NewRoot == RootPa) {
    return Ttbr0El1;
  }
  __asm__ volatile ("dsb sy" : : : "memory");
  return (Ttbr0El1 & ~PaMask) | (NewRoot & PaMask);
}

typedef struct {
  UINT64  Base;
  UINT64  Length;
} UEFI_TTBR0_DEV_RANGE;

STATIC
VOID
UefiWalkTtbr0DeviceRanges (
  IN     UINT64                TablePa,
  IN     UINT32                Level,
  IN     UINT64                VaBase,
  IN     UINT32                Entries,
  IN     UINT32                PageShift,
  IN     UINT32                LevelBits,
  IN     UINT64                PaMask,
  IN     UINT64                MairEl1,
  IN OUT UEFI_TTBR0_DEV_RANGE  *Out,
  IN OUT UINT32                *Count,
  IN     UINT32                MaxCount
  )
{
  CONST UINT64  *Tbl   = (CONST UINT64 *)(UINTN)TablePa;
  UINT32        Shift  = PageShift + (3u - Level) * LevelBits;
  UINT64        Stride = 1ULL << Shift;

  for (UINT32 i = 0; i < Entries && *Count < MaxCount; i++) {
    UINT64  D  = Tbl[i];
    UINT64  Va = VaBase + (UINT64)i * Stride;
    if ((D & 1ULL) == 0ULL) {
      continue;
    }
    if (Level < 3u && (D & 3ULL) == 3ULL) {
      UefiWalkTtbr0DeviceRanges (D & PaMask, Level + 1u, Va, Entries,
                                 PageShift, LevelBits, PaMask, MairEl1,
                                 Out, Count, MaxCount);
    } else {
      UINT32  AttrIdx  = (UINT32)((D >> 2) & 7ULL);
      UINT8   MairByte = (UINT8)((MairEl1 >> (AttrIdx * 8u)) & 0xFFULL);
      // AF=1 and Device memory (MAIR[7:4] == 0)
      if (((D & (1ULL << 10)) != 0ULL) && ((MairByte & 0xF0u) == 0x00u)) {
        if (*Count > 0u && Out[*Count - 1u].Base + Out[*Count - 1u].Length == Va) {
          Out[*Count - 1u].Length += Stride;
        } else {
          Out[*Count].Base   = Va;
          Out[*Count].Length = Stride;
          (*Count)++;
        }
      }
    }
  }
}

STATIC
UINT32
UefiCollectTtbr0DeviceRanges (
  OUT UEFI_TTBR0_DEV_RANGE  *Out,
  IN  UINT32                MaxCount
  )
{
  UINT64  Ttbr0El1 = 0, TcrEl1 = 0, MairEl1 = 0;
  UINT32  Tg0, T0Sz, IaBits, Entries, StartLevel, PageShift, LevelBits;
  UINT64  PaMask;
  UINT32  Count = 0;

  __asm__ volatile (
    "mrs %0, ttbr0_el1\n\t"
    "mrs %1, tcr_el1\n\t"
    "mrs %2, mair_el1\n\t"
    : "=r" (Ttbr0El1), "=r" (TcrEl1), "=r" (MairEl1)
  );
  Tg0    = (UINT32)((TcrEl1 >> 14) & 3ULL);
  T0Sz   = (UINT32)(TcrEl1 & 0x3FULL);
  IaBits = (T0Sz < 64u) ? (64u - T0Sz) : 48u;
  if (Tg0 == 0u) {
    Entries    = 512u;
    PageShift  = 12u;
    LevelBits  = 9u;
    PaMask     = 0x0000FFFFFFFFF000ULL;
    StartLevel = (IaBits > 39u) ? 0u : ((IaBits > 30u) ? 1u : 2u);
  } else if (Tg0 == 2u) {
    Entries    = 2048u;
    PageShift  = 14u;
    LevelBits  = 11u;
    PaMask     = 0x0000FFFFFFFFC000ULL;
    StartLevel = (IaBits > 47u) ? 0u : ((IaBits > 36u) ? 1u : 2u);
  } else {
    return 0u;
  }
  UefiWalkTtbr0DeviceRanges (Ttbr0El1 & PaMask, StartLevel, 0ULL, Entries,
                             PageShift, LevelBits, PaMask, MairEl1,
                             Out, &Count, MaxCount);
  return Count;
}
#endif

// Verified 30-instruction AArch64 MMU-off -> MMU-on -> CEntry -> PSCI_CPU_OFF trampoline
STATIC CONST UINT32  mUefiApTrampolineCode[30] = {
  0xD5034FDFu,  // msr daifset, #0xf
  0xD50041BFu,  // msr spsel, #1
  0xF9400001u,  // ldr x1, [x0, #0x00]  (MairEl1)
  0xD518A201u,  // msr mair_el1, x1
  0xF9400401u,  // ldr x1, [x0, #0x08]  (TcrEl1)
  0xD5182041u,  // msr tcr_el1, x1
  0xF9400801u,  // ldr x1, [x0, #0x10]  (Ttbr0El1)
  0xD5182001u,  // msr ttbr0_el1, x1
  0xF9400C01u,  // ldr x1, [x0, #0x18]  (Ttbr1El1)
  0xD5182021u,  // msr ttbr1_el1, x1
  0xF9401401u,  // ldr x1, [x0, #0x28]  (CpacrEl1)
  0xD5181041u,  // msr cpacr_el1, x1
  0xF9401801u,  // ldr x1, [x0, #0x30]  (VbarEl1)
  0xD518C001u,  // msr vbar_el1, x1
  0xD508871Fu,  // tlbi vmalle1
  0xD508751Fu,  // ic iallu
  0xD5033F9Fu,  // dsb sy
  0xD5033FDFu,  // isb
  0xF9401001u,  // ldr x1, [x0, #0x20]  (SctlrEl1)
  0xD5181001u,  // msr sctlr_el1, x1
  0xD5033FDFu,  // isb
  0xF9401C01u,  // ldr x1, [x0, #0x38]  (StackTop)
  0x9100003Fu,  // mov sp, x1
  0xF9402002u,  // ldr x2, [x0, #0x40]  (CEntry)
  0xD63F0040u,  // blr x2
  0xD2800040u,  // movz x0, #0x0002     (PSCI_CPU_OFF)
  0xF2B08000u,  // movk x0, #0x8400, lsl #16
  0xD4000003u,  // smc #0
  0xD503203Fu,  // 1: yield
  0x17FFFFFFu   // b 1b
};
#endif

// ---------------------------------------------------------------------------
// HvXfer Random-Access Block Streaming Helper (Multi-GiB Host ISO Bridge)
// ---------------------------------------------------------------------------
STATIC
VOID
EnsureGcdMapped (
  IN UINT64               Base,
  IN UINT64               Size,
  IN EFI_GCD_MEMORY_TYPE  MemType,
  IN UINT64               Attributes
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Desc;
  UINT64                           AlignedBase = Base & ~0xFFFULL;
  UINT64                           AlignedEnd  = (Base + Size + 0xFFFULL) & ~0xFFFULL;
  UINT64                           AlignedSize = AlignedEnd - AlignedBase;

  if (gDS == NULL || AlignedSize == 0ULL) {
    return;
  }
  if (EFI_ERROR (gDS->GetMemorySpaceDescriptor (AlignedBase, &Desc)) ||
      Desc.GcdMemoryType == EfiGcdMemoryTypeNonExistent) {
    gDS->AddMemorySpace (
           MemType,
           AlignedBase,
           AlignedSize,
           (MemType == EfiGcdMemoryTypeMemoryMappedIo) ? EFI_MEMORY_UC : EFI_MEMORY_WB
           );
  }
  gDS->SetMemorySpaceAttributes (AlignedBase, AlignedSize, Attributes);
}

STATIC
BOOLEAN
XferOpenBlk (
  IN OUT UEFI_ISO_BACKING  *Iso,
  IN     UINT64            DoorbellBase,
  IN     const char        *FileName
  )
{
  UINT32  Id;
  UINT32  Feat;
  UINTN   I;
  INT32   St;
  UINT64  SizeLo;
  UINT64  SizeHi;

  if (DoorbellBase == 0ULL || FileName == NULL || FileName[0] == '\0') {
    return FALSE;
  }
  EnsureGcdMapped (DoorbellBase, 0x4000ULL, EfiGcdMemoryTypeMemoryMappedIo, EFI_MEMORY_UC);
  Id = MmioRead32 ((UINTN)(DoorbellBase + AURORA_XFER_REG_ID));
  if (Id != AURORA_XFER_ID) {
    return FALSE;
  }
  Feat = MmioRead32 ((UINTN)(DoorbellBase + AURORA_XFER_REG_FEATURES));
  if ((Feat & AURORA_XFER_FEAT_PREAD) == 0u) {
    return FALSE;
  }

  for (I = 0; I < 64u; I++) {
    UINT8  Ch = (I < AsciiStrLen (FileName)) ? (UINT8)FileName[I] : 0u;
    MmioWrite8 ((UINTN)(DoorbellBase + AURORA_XFER_REG_NAME + I), Ch);
  }
  MmioWrite32 ((UINTN)(DoorbellBase + AURORA_XFER_REG_TAG), 1u);
  MmioWrite32 ((UINTN)(DoorbellBase + AURORA_XFER_REG_CMD), AURORA_XFER_CMD_OPEN_BLK);
  St = (INT32)MmioRead32 ((UINTN)(DoorbellBase + AURORA_XFER_REG_STATUS));
  if (St != 0) {
    return FALSE;
  }

  SizeLo = MmioRead32 ((UINTN)(DoorbellBase + AURORA_XFER_REG_SIZE_LO));
  SizeHi = MmioRead32 ((UINTN)(DoorbellBase + AURORA_XFER_REG_SIZE_HI));
  Iso->SizeBytes     = SizeLo | (SizeHi << 32);
  Iso->XferBase      = DoorbellBase;
  Iso->XferWin       = (UINT64)MmioRead32 ((UINTN)(DoorbellBase + AURORA_XFER_REG_WIN_LO)) |
                       ((UINT64)MmioRead32 ((UINTN)(DoorbellBase + AURORA_XFER_REG_WIN_HI)) << 32);
  Iso->XferWinSize   = MmioRead32 ((UINTN)(DoorbellBase + AURORA_XFER_REG_WIN_SIZE));
  if (Iso->XferWin != 0ULL && Iso->XferWinSize > 0u) {
    EnsureGcdMapped (Iso->XferWin, Iso->XferWinSize, EfiGcdMemoryTypeSystemMemory, EFI_MEMORY_WB);
  }
  Iso->XferStreamTag = 1u;
  Iso->Kind          = ISO_SRC_HV_XFER;
  AsciiSPrint (Iso->Label, sizeof (Iso->Label), "HvXfer:%a", FileName);
  return (Iso->SizeBytes > 0ULL && Iso->XferWin != 0ULL && Iso->XferWinSize > 0u);
}

STATIC
BOOLEAN
XferPreadRaw (
  IN UEFI_ISO_BACKING  *Iso,
  IN UINT64            Offset,
  IN UINT32            Length,
  OUT UINT8            *OutBuf
  )
{
  UINT32  Done = 0;

  while (Done < Length) {
    UINT32  Chunk = Length - Done;
    INT32   St;
    UINT32  Got;

    if (Chunk > Iso->XferWinSize) {
      Chunk = Iso->XferWinSize;
    }
    MmioWrite32 ((UINTN)(Iso->XferBase + AURORA_XFER_REG_TAG), Iso->XferStreamTag);
    MmioWrite32 ((UINTN)(Iso->XferBase + AURORA_XFER_REG_OFF), 0u);
    MmioWrite32 ((UINTN)(Iso->XferBase + AURORA_XFER_REG_LEN), Chunk);
    MmioWrite32 ((UINTN)(Iso->XferBase + AURORA_XFER_REG_FOFF_LO), (UINT32)(Offset + Done));
    MmioWrite32 ((UINTN)(Iso->XferBase + AURORA_XFER_REG_FOFF_HI), (UINT32)((Offset + Done) >> 32));
    MmioWrite32 ((UINTN)(Iso->XferBase + AURORA_XFER_REG_CMD), AURORA_XFER_CMD_PREAD);
    St  = (INT32)MmioRead32 ((UINTN)(Iso->XferBase + AURORA_XFER_REG_STATUS));
    Got = MmioRead32 ((UINTN)(Iso->XferBase + AURORA_XFER_REG_RESULT));
    if (St != 0) {
      return FALSE;
    }
    if (Got == 0u) {
      ZeroMem (OutBuf + Done, Length - Done);
      return TRUE;
    }
    // hv_xfer.c already executes dc_civac_range() on XferWin in EL2 before
    // returning from PREAD, and XferWin is Normal-WB coherent in Stage-1.
    // Do NOT issue EL1 DC IVAC (InvalidateDataCacheRange) here.
    MemoryFence ();
    CopyMem (OutBuf + Done, (CONST VOID *)(UINTN)Iso->XferWin, Got);
    Done += Got;
    if (Got < Chunk) {
      ZeroMem (OutBuf + Done, Length - Done);
      return TRUE;
    }
  }
  return TRUE;
}

// ---------------------------------------------------------------------------
// NTFS BlockIo Adapter & Streaming ISO Read + 4 MiB LRU Cache
// ---------------------------------------------------------------------------
STATIC
BOOLEAN
NtfsBlockIoReadAdapter (
  VOID    *Context,
  UINT64  ByteOffset,
  UINTN   Length,
  VOID    *OutBuffer
  )
{
  NTFS_BLK_READ_CTX      *C    = (NTFS_BLK_READ_CTX *)Context;
  EFI_BLOCK_IO_PROTOCOL  *Blk  = C->Blk;
  UINT32                 Bsz   = Blk->Media->BlockSize;
  UINT64                 StartLba;
  UINTN                  LeadOff;
  UINTN                  TotalBytes;
  UINTN                  ReadBlocks;
  EFI_STATUS             Status;

  if (Bsz == 0u || Length == 0u) {
    return FALSE;
  }
  StartLba   = ByteOffset / Bsz;
  LeadOff    = (UINTN)(ByteOffset % Bsz);
  TotalBytes = LeadOff + Length;
  ReadBlocks = (TotalBytes + Bsz - 1u) / Bsz;
  if (ReadBlocks * Bsz > C->BounceSize) {
    UINTN   Done = 0;
    UINT8   *Dst = (UINT8 *)OutBuffer;
    UINTN   MaxChunk = (C->BounceSize > Bsz) ? (C->BounceSize - Bsz) : Bsz;
    while (Done < Length) {
      UINTN  Step = ((Length - Done) < MaxChunk) ? (Length - Done) : MaxChunk;
      if (!NtfsBlockIoReadAdapter (Context, ByteOffset + Done, Step, Dst + Done)) {
        return FALSE;
      }
      Done += Step;
    }
    return TRUE;
  }

  Status = Blk->ReadBlocks (Blk, Blk->Media->MediaId, StartLba, ReadBlocks * Bsz, C->Bounce);
  if (EFI_ERROR (Status)) {
    return FALSE;
  }
  CopyMem (OutBuffer, C->Bounce + LeadOff, Length);
  return TRUE;
}

STATIC
BOOLEAN
IsoReadUncached (
  IN UEFI_ISO_BACKING  *Iso,
  IN UINT64            Offset,
  IN UINT32            Length,
  OUT UINT8            *OutBuf
  )
{
  if (Offset >= Iso->SizeBytes) {
    return FALSE;
  }
  switch (Iso->Kind) {
    case ISO_SRC_HV_XFER:
      return XferPreadRaw (Iso, Offset, Length, OutBuf);

    case ISO_SRC_UEFI_FILE: {
      EFI_STATUS  St;
      UINTN       Sz = Length;
      St = Iso->File->SetPosition (Iso->File, Offset);
      if (EFI_ERROR (St)) return FALSE;
      St = Iso->File->Read (Iso->File, &Sz, OutBuf);
      if (EFI_ERROR (St)) return FALSE;
      if (Sz < Length) ZeroMem (OutBuf + Sz, Length - Sz);
      return TRUE;
    }

    case ISO_SRC_NTFS_STREAM:
      return AuroraNtfsStreamRead (Iso->NtfsStream, Offset, Length, OutBuf);

    case ISO_SRC_RAW_BLOCKIO: {
      NTFS_BLK_READ_CTX  Tmp;
      Tmp.Blk        = Iso->RawBlk;
      Tmp.Bounce     = Iso->RawBounce;
      Tmp.BounceSize = Iso->RawBounceSize;
      return NtfsBlockIoReadAdapter (&Tmp, Offset, Length, OutBuf);
    }

    default:
      return FALSE;
  }
}

STATIC
BOOLEAN
IsoReadCached (
  IN OUT UEFI_ISO_BACKING  *Iso,
  IN     UINT64            Offset,
  IN     UINT32            Length,
  OUT    UINT8             *OutBuf
  )
{
  UINT32  Done = 0;

  if (Iso->Kind == ISO_SRC_NONE || Offset >= Iso->SizeBytes) {
    return FALSE;
  }
  if (Iso->CacheBacking == NULL) {
    return IsoReadUncached (Iso, Offset, Length, OutBuf);
  }

  while (Done < Length) {
    UINT64  Pos      = Offset + Done;
    UINT64  BlkIdx   = Pos / ISO_CACHE_BLOCK_SIZE;
    UINT32  BlkOff   = (UINT32)(Pos % ISO_CACHE_BLOCK_SIZE);
    UINT32  Chunk    = ISO_CACHE_BLOCK_SIZE - BlkOff;
    UINT32  Slot     = ISO_CACHE_SLOTS;
    UINT32  Victim   = 0;
    UINT64  Oldest   = 0xFFFFFFFFFFFFFFFFULL;
    UINT32  I;

    if (Chunk > Length - Done) {
      Chunk = Length - Done;
    }
    if (Pos >= Iso->SizeBytes) {
      ZeroMem (OutBuf + Done, Length - Done);
      return TRUE;
    }

    for (I = 0; I < ISO_CACHE_SLOTS; I++) {
      if (Iso->Cache[I].Valid && Iso->Cache[I].BlockIdx == BlkIdx) {
        Slot = I;
        break;
      }
      if (!Iso->Cache[I].Valid) {
        Victim = I;
        Oldest = 0;
      } else if (Iso->Cache[I].LastUse < Oldest) {
        Oldest = Iso->Cache[I].LastUse;
        Victim = I;
      }
    }

    if (Slot == ISO_CACHE_SLOTS) {
      UINT64  ReadOff = BlkIdx * ISO_CACHE_BLOCK_SIZE;
      UINT32  ReadLen = ISO_CACHE_BLOCK_SIZE;
      if (ReadOff + ReadLen > Iso->SizeBytes) {
        ReadLen = (UINT32)(Iso->SizeBytes - ReadOff);
        ZeroMem (Iso->Cache[Victim].Data, ISO_CACHE_BLOCK_SIZE);
      }
      if (!IsoReadUncached (Iso, ReadOff, ReadLen, Iso->Cache[Victim].Data)) {
        return FALSE;
      }
      Iso->Cache[Victim].Valid    = TRUE;
      Iso->Cache[Victim].BlockIdx = BlkIdx;
      Slot = Victim;
    }

    Iso->Cache[Slot].LastUse = ++Iso->CacheClock;
    CopyMem (OutBuf + Done, Iso->Cache[Slot].Data + BlkOff, Chunk);
    Done += Chunk;
  }
  return TRUE;
}

// ---------------------------------------------------------------------------
// Multi-Source ISO Discovery (HvXfer -> SimpleFileSystem -> NTFS -> Raw BlockIo)
// ---------------------------------------------------------------------------
STATIC
BOOLEAN
TryOpenUefiFileIso (
  IN OUT UEFI_ISO_BACKING  *Iso,
  IN     const char        *PreferredName
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       I;
  CHAR16      CandPaths[6][96];
  UINTN       CandCount = 0;

  if (PreferredName != NULL && PreferredName[0] != '\0') {
    UnicodeSPrint (CandPaths[CandCount++], sizeof (CandPaths[0]), L"\\%a", PreferredName);
    UnicodeSPrint (CandPaths[CandCount++], sizeof (CandPaths[0]), L"\\ISOs\\%a", PreferredName);
  }
  UnicodeSPrint (CandPaths[CandCount++], sizeof (CandPaths[0]), L"\\win7.iso");
  UnicodeSPrint (CandPaths[CandCount++], sizeof (CandPaths[0]), L"\\ISOs\\win7.iso");
  UnicodeSPrint (CandPaths[CandCount++], sizeof (CandPaths[0]), L"\\csm.iso");
  UnicodeSPrint (CandPaths[CandCount++], sizeof (CandPaths[0]), L"\\boot.iso");

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles))) {
    return FALSE;
  }

  for (I = 0; I < Count; I++) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Sfs  = NULL;
    EFI_FILE_PROTOCOL                *Root = NULL;
    UINTN                            C;

    if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Sfs)) || Sfs == NULL) {
      continue;
    }
    if (EFI_ERROR (Sfs->OpenVolume (Sfs, &Root)) || Root == NULL) {
      continue;
    }

    for (C = 0; C < CandCount; C++) {
      EFI_FILE_PROTOCOL  *F = NULL;
      if (!EFI_ERROR (Root->Open (Root, &F, CandPaths[C], EFI_FILE_MODE_READ, 0)) && F != NULL) {
        UINT8          InfoBuf[256];
        UINTN          InfoSz = sizeof (InfoBuf);
        EFI_FILE_INFO  *Info  = (EFI_FILE_INFO *)InfoBuf;
        if (!EFI_ERROR (F->GetInfo (F, &gEfiFileInfoGuid, &InfoSz, Info)) && Info->FileSize >= 32768ULL) {
          Iso->Kind      = ISO_SRC_UEFI_FILE;
          Iso->File      = F;
          Iso->SizeBytes = Info->FileSize;
          AsciiSPrint (Iso->Label, sizeof (Iso->Label), "FS:%s", CandPaths[C]);
          Root->Close (Root);
          FreePool (Handles);
          return TRUE;
        }
        F->Close (F);
      }
    }
    Root->Close (Root);
  }

  FreePool (Handles);
  return FALSE;
}

STATIC
BOOLEAN
TryOpenNtfsIso (
  IN OUT UEFI_ISO_BACKING  *Iso,
  IN     const char        *PreferredName
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       I;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles))) {
    return FALSE;
  }

  for (I = 0; I < Count; I++) {
    EFI_BLOCK_IO_PROTOCOL  *Blk = NULL;
    UINT64                 PartBytes;
    const char             *TryPaths[5];
    UINTN                  TryCount = 0;
    char                   PrefBuf[80];
    char                   PrefIsoDir[80];
    char                   FoundList[4][64];
    UINT32                 FoundN;
    UINTN                  P;

    if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiBlockIoProtocolGuid, (VOID **)&Blk)) ||
        Blk == NULL || Blk->Media == NULL || !Blk->Media->MediaPresent || !Blk->Media->LogicalPartition) {
      continue;
    }
    PartBytes = (UINT64)(Blk->Media->LastBlock + 1ULL) * (UINT64)Blk->Media->BlockSize;
    if (PartBytes < 32ULL * 1024ULL * 1024ULL) {
      continue;
    }

    Iso->NtfsCtx.Blk        = Blk;
    Iso->NtfsCtx.BounceSize = 256u * 1024u;
    Iso->NtfsCtx.Bounce     = AllocatePool (Iso->NtfsCtx.BounceSize);
    if (Iso->NtfsCtx.Bounce == NULL) {
      continue;
    }

    if (PreferredName != NULL && PreferredName[0] != '\0') {
      AsciiSPrint (PrefBuf, sizeof (PrefBuf), "%a", PreferredName);
      AsciiSPrint (PrefIsoDir, sizeof (PrefIsoDir), "ISOs\\%a", PreferredName);
      TryPaths[TryCount++] = PrefBuf;
      TryPaths[TryCount++] = PrefIsoDir;
    }
    TryPaths[TryCount++] = "ISOs\\win7.iso";
    TryPaths[TryCount++] = "win7.iso";
    TryPaths[TryCount++] = "csm.iso";

    for (P = 0; P < TryCount; P++) {
      AURORA_NTFS_STREAM  *S = AuroraNtfsStreamOpen (NtfsBlockIoReadAdapter, &Iso->NtfsCtx, PartBytes, TryPaths[P]);
      if (S != NULL && AuroraNtfsStreamSize (S) >= 32768ULL) {
        Iso->Kind       = ISO_SRC_NTFS_STREAM;
        Iso->NtfsStream = S;
        Iso->SizeBytes  = AuroraNtfsStreamSize (S);
        AsciiSPrint (Iso->Label, sizeof (Iso->Label), "NTFS:\\%a", TryPaths[P]);
        FreePool (Handles);
        return TRUE;
      }
      if (S != NULL) AuroraNtfsStreamClose (S);
    }

    // Auto-discover any *.iso in \ISOs or root of NTFS
    FoundN = AuroraNtfsListExtInDir (NtfsBlockIoReadAdapter, &Iso->NtfsCtx, PartBytes, "ISOs", ".iso", FoundList, 4u);
    if (FoundN > 0u) {
      char  FullPath[96];
      AsciiSPrint (FullPath, sizeof (FullPath), "ISOs\\%a", FoundList[0]);
      AURORA_NTFS_STREAM  *S = AuroraNtfsStreamOpen (NtfsBlockIoReadAdapter, &Iso->NtfsCtx, PartBytes, FullPath);
      if (S != NULL && AuroraNtfsStreamSize (S) >= 32768ULL) {
        Iso->Kind       = ISO_SRC_NTFS_STREAM;
        Iso->NtfsStream = S;
        Iso->SizeBytes  = AuroraNtfsStreamSize (S);
        AsciiSPrint (Iso->Label, sizeof (Iso->Label), "NTFS:\\%a", FullPath);
        FreePool (Handles);
        return TRUE;
      }
      if (S != NULL) AuroraNtfsStreamClose (S);
    }

    FoundN = AuroraNtfsListExtInDir (NtfsBlockIoReadAdapter, &Iso->NtfsCtx, PartBytes, "", ".iso", FoundList, 4u);
    if (FoundN > 0u) {
      AURORA_NTFS_STREAM  *S = AuroraNtfsStreamOpen (NtfsBlockIoReadAdapter, &Iso->NtfsCtx, PartBytes, FoundList[0]);
      if (S != NULL && AuroraNtfsStreamSize (S) >= 32768ULL) {
        Iso->Kind       = ISO_SRC_NTFS_STREAM;
        Iso->NtfsStream = S;
        Iso->SizeBytes  = AuroraNtfsStreamSize (S);
        AsciiSPrint (Iso->Label, sizeof (Iso->Label), "NTFS:\\%a", FoundList[0]);
        FreePool (Handles);
        return TRUE;
      }
      if (S != NULL) AuroraNtfsStreamClose (S);
    }

    FreePool (Iso->NtfsCtx.Bounce);
    Iso->NtfsCtx.Bounce = NULL;
  }

  FreePool (Handles);
  return FALSE;
}

STATIC
BOOLEAN
TryOpenRawBlockIoIso (
  IN OUT UEFI_ISO_BACKING  *Iso
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       I;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles))) {
    return FALSE;
  }
  for (I = 0; I < Count; I++) {
    EFI_BLOCK_IO_PROTOCOL  *Blk = NULL;
    UINT8                  Pvd[4096];
    NTFS_BLK_READ_CTX      Tmp;

    if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiBlockIoProtocolGuid, (VOID **)&Blk)) ||
        Blk == NULL || Blk->Media == NULL || !Blk->Media->MediaPresent || Blk->Media->BlockSize == 0u) {
      continue;
    }
    UINT64  Total = (UINT64)(Blk->Media->LastBlock + 1ULL) * (UINT64)Blk->Media->BlockSize;
    if (Total < 65536ULL) continue;
    Tmp.Blk        = Blk;
    Tmp.BounceSize = 64u * 1024u;
    Tmp.Bounce     = AllocatePool (Tmp.BounceSize);
    if (Tmp.Bounce == NULL) continue;
    if (NtfsBlockIoReadAdapter (&Tmp, 16ULL * 2048ULL, 2048u, Pvd) &&
        Pvd[0] == 1u && Pvd[1] == 'C' && Pvd[2] == 'D' && Pvd[3] == '0' && Pvd[4] == '0' && Pvd[5] == '1') {
      Iso->Kind          = ISO_SRC_RAW_BLOCKIO;
      Iso->RawBlk        = Blk;
      Iso->RawBounce     = Tmp.Bounce;
      Iso->RawBounceSize = (UINT32)Tmp.BounceSize;
      Iso->SizeBytes     = Total;
      AsciiSPrint (Iso->Label, sizeof (Iso->Label), "BlockIo:CD001");
      FreePool (Handles);
      return TRUE;
    }
    FreePool (Tmp.Bounce);
  }
  FreePool (Handles);
  return FALSE;
}

STATIC
BOOLEAN
TryOpenRemovableUsbHdd (
  IN OUT UEFI_CSM_HOST_CTX  *H
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       I;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles))) {
    return FALSE;
  }
  for (I = 0; I < Count; I++) {
    EFI_BLOCK_IO_PROTOCOL  *Blk = NULL;
    UINT8                  Hdr[1024];
    NTFS_BLK_READ_CTX      Tmp;

    if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiBlockIoProtocolGuid, (VOID **)&Blk)) ||
        Blk == NULL || Blk->Media == NULL || !Blk->Media->MediaPresent ||
        Blk->Media->LogicalPartition || !Blk->Media->RemovableMedia ||
        Blk->Media->BlockSize == 0u) {
      continue;
    }
    UINT64  Total = (UINT64)(Blk->Media->LastBlock + 1ULL) * (UINT64)Blk->Media->BlockSize;
    if (Total < 1024ULL * 1024ULL) continue;
    Tmp.Blk        = Blk;
    Tmp.BounceSize = 64u * 1024u;
    Tmp.Bounce     = AllocatePool (Tmp.BounceSize);
    if (Tmp.Bounce == NULL) continue;
    if (NtfsBlockIoReadAdapter (&Tmp, 0, sizeof (Hdr), Hdr) &&
        ((Hdr[510] == 0x55u && Hdr[511] == 0xAAu) ||
         (Hdr[512] == 'E' && Hdr[513] == 'F' && Hdr[514] == 'I' && Hdr[515] == ' '))) {
      H->UsbHddBlk        = Blk;
      H->UsbHddSize       = Total;
      H->UsbHddBounce     = Tmp.Bounce;
      H->UsbHddBounceSize = (UINT32)Tmp.BounceSize;
      H->BootFromUsbHdd   = TRUE;
      AsciiSPrint (H->Iso.Label, sizeof (H->Iso.Label), "USB-BlockIo:MBR/GPT");
      FreePool (Handles);
      return TRUE;
    }
    FreePool (Tmp.Bounce);
  }
  FreePool (Handles);
  return FALSE;
}

STATIC
BOOLEAN
DiscoverAndOpenIso (
  IN OUT UEFI_CSM_HOST_CTX  *H,
  IN     const char         *PreferredName,
  IN     UINT8              BootDeviceOrder
  )
{
  // If user explicitly picked "USB-Drive" or USB-First boot order, check removable USB first
  // (only when AuroraBios ExternalUsbBoot is enabled).
  if (H->ExternalUsbBoot &&
      ((PreferredName != NULL && AsciiStrCmp (PreferredName, "USB-Drive") == 0) ||
       BootDeviceOrder == AURORA_CSM_BOOT_USB_FIRST)) {
    if (TryOpenRemovableUsbHdd (H)) {
      return TRUE;
    }
    if (TryOpenRawBlockIoIso (&H->Iso)) {
      return TRUE;
    }
  }
  // 1. Try Aura HvXfer host block bridge first if active (tethered ISO streaming)
  if (H->AuraXferBase != 0ULL) {
    if (PreferredName != NULL && PreferredName[0] != '\0' &&
        AsciiStrCmp (PreferredName, "USB-Drive") != 0 &&
        XferOpenBlk (&H->Iso, H->AuraXferBase, PreferredName)) {
      return TRUE;
    }
    if (XferOpenBlk (&H->Iso, H->AuraXferBase, "win7.iso") ||
        XferOpenBlk (&H->Iso, H->AuraXferBase, "win7_x64.iso") ||
        XferOpenBlk (&H->Iso, H->AuraXferBase, "csm.iso") ||
        XferOpenBlk (&H->Iso, H->AuraXferBase, "boot.iso")) {
      return TRUE;
    }
  }
  // 2. Raw BlockIo optical / hybrid ISO9660 USB flash drives (e.g. dd'd Linux/Win/BSD ISO!)
  if (H->ExternalUsbBoot && TryOpenRawBlockIoIso (&H->Iso)) return TRUE;
  // 3. UEFI SimpleFileSystem (USB FAT32 / ESP .iso images)
  if (TryOpenUefiFileIso (&H->Iso, PreferredName)) return TRUE;
  // 4. Streaming NTFS (internal NVMe Windows partition .iso images)
  if (TryOpenNtfsIso (&H->Iso, PreferredName)) return TRUE;
  // 5. Generic bootable removable USB flash drive (MBR 0x55AA or GPT/ESP whole-disk!)
  if (H->ExternalUsbBoot && TryOpenRemovableUsbHdd (H)) return TRUE;
  return FALSE;
}

// ---------------------------------------------------------------------------
// Host UEFI SimpleNetworkProtocol Bridge (USB-Ethernet -> Guest e1000 + PXE)
// ---------------------------------------------------------------------------
STATIC
VOID
UefiInitHostSnp (
  IN OUT UEFI_CSM_HOST_CTX  *H
  )
{
  EFI_HANDLE                   *Handles = NULL;
  UINTN                        Count    = 0;
  EFI_SIMPLE_NETWORK_PROTOCOL  *Snp     = NULL;

  H->HostSnp      = NULL;
  H->HostSnpReady = FALSE;
  H->HostMac[0]   = 0x52u; H->HostMac[1] = 0x54u; H->HostMac[2] = 0x00u;
  H->HostMac[3]   = 0x41u; H->HostMac[4] = 0x55u; H->HostMac[5] = 0x01u;

  if (gBS == NULL ||
      EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleNetworkProtocolGuid, NULL, &Count, &Handles)) ||
      Handles == NULL || Count == 0u) {
    return;
  }

  for (UINTN i = 0; i < Count; i++) {
    EFI_SIMPLE_NETWORK_PROTOCOL  *Cand = NULL;
    if (EFI_ERROR (gBS->HandleProtocol (Handles[i], &gEfiSimpleNetworkProtocolGuid, (VOID **)&Cand)) ||
        Cand == NULL || Cand->Mode == NULL) {
      continue;
    }
    if (Cand->Mode->State == EfiSimpleNetworkStopped) {
      EFI_STATUS  St = Cand->Start (Cand);
      if (EFI_ERROR (St) && St != EFI_ALREADY_STARTED) {
        continue;
      }
    }
    if (Cand->Mode->State == EfiSimpleNetworkStarted) {
      EFI_STATUS  St = Cand->Initialize (Cand, 0, 0);
      if (EFI_ERROR (St) && St != EFI_ALREADY_STARTED) {
        continue;
      }
    }
    if (Cand->Mode->State == EfiSimpleNetworkInitialized) {
      Cand->ReceiveFilters (
              Cand,
              EFI_SIMPLE_NETWORK_RECEIVE_UNICAST | EFI_SIMPLE_NETWORK_RECEIVE_BROADCAST,
              0,
              FALSE,
              0,
              NULL
              );
      Snp = Cand;
      break;
    }
  }
  FreePool (Handles);

  if (Snp != NULL && Snp->Mode != NULL) {
    H->HostSnp      = Snp;
    H->HostSnpReady = TRUE;
    CopyMem (H->HostMac, Snp->Mode->CurrentAddress.Addr, 6u);
    DEBUG ((DEBUG_ERROR, "[CSM-NET] Bridged host UEFI SNP (MAC=%02x:%02x:%02x:%02x:%02x:%02x, Link=%u)\r\n",
            H->HostMac[0], H->HostMac[1], H->HostMac[2], H->HostMac[3], H->HostMac[4], H->HostMac[5],
            Snp->Mode->MediaPresent ? 1u : 0u));
  }
}

STATIC CSM_BOOL UefiNetTx (void *Ctx, const CSM_U8 *Frame, CSM_U32 Len) {
  UEFI_CSM_HOST_CTX  *H = (UEFI_CSM_HOST_CTX *)Ctx;
  if (H == NULL || !H->HostSnpReady || H->HostSnp == NULL || CsmGetVcpuId () != 0u ||
      Frame == NULL || Len < 14u || Len > CSM_E1000_MAX_FRAME_SIZE) {
    return CSM_FALSE;
  }
  // Recycle any completed TX buffer before transmitting
  UINT32  IntSts = 0;
  VOID    *TxDone = NULL;
  H->HostSnp->GetStatus (H->HostSnp, &IntSts, &TxDone);
  EFI_STATUS  St = H->HostSnp->Transmit (H->HostSnp, 0, (UINTN)Len, (VOID *)Frame, NULL, NULL, NULL);
  return !EFI_ERROR (St);
}

STATIC CSM_U32 UefiNetRx (void *Ctx, CSM_U8 *OutFrame, CSM_U32 MaxLen) {
  UEFI_CSM_HOST_CTX  *H = (UEFI_CSM_HOST_CTX *)Ctx;
  if (H == NULL || !H->HostSnpReady || H->HostSnp == NULL || CsmGetVcpuId () != 0u ||
      OutFrame == NULL || MaxLen < 60u) {
    return 0u;
  }
  UINTN       BufSz = (UINTN)MaxLen;
  EFI_STATUS  St    = H->HostSnp->Receive (H->HostSnp, NULL, &BufSz, OutFrame, NULL, NULL, NULL);
  if (EFI_ERROR (St) || BufSz == 0u) {
    return 0u;
  }
  return (CSM_U32)BufSz;
}

STATIC CSM_BOOL UefiNetLinkUp (void *Ctx) {
  UEFI_CSM_HOST_CTX  *H = (UEFI_CSM_HOST_CTX *)Ctx;
  if (H == NULL || !H->HostSnpReady || H->HostSnp == NULL || H->HostSnp->Mode == NULL) {
    return CSM_FALSE;
  }
  return H->HostSnp->Mode->MediaPresent ? CSM_TRUE : CSM_FALSE;
}

STATIC void UefiNetGetMac (void *Ctx, CSM_U8 OutMac[6]) {
  UEFI_CSM_HOST_CTX  *H = (UEFI_CSM_HOST_CTX *)Ctx;
  if (H != NULL) {
    CopyMem (OutMac, H->HostMac, 6u);
  }
}

// ---------------------------------------------------------------------------
// CSM_HOST_OPS Callbacks (UEFI GOP + BlockIo + MTP/HID + Timer + Aura TSO)
// ---------------------------------------------------------------------------
STATIC CSM_U64 UefiGetDiskSize (void *Ctx, CSM_U32 DriveId) {
  UEFI_CSM_HOST_CTX  *H = (UEFI_CSM_HOST_CTX *)Ctx;
  if (DriveId == CSM_DRIVE_CDROM) return H->Iso.SizeBytes;
  if (DriveId == CSM_DRIVE_HDD)   return (H->UsbHddBlk != NULL) ? H->UsbHddSize : H->RamDiskHddSize;
  return 0ULL;
}

STATIC CSM_BOOL UefiReadDiskDirect (UEFI_CSM_HOST_CTX *H, CSM_U32 DriveId, CSM_U64 Off, CSM_U32 Len, void *OutBuf) {
  if (DriveId == CSM_DRIVE_CDROM) {
    return (H->Iso.SizeBytes > 0ULL) ? IsoReadCached (&H->Iso, Off, Len, (UINT8 *)OutBuf) : CSM_FALSE;
  }
  if (DriveId == CSM_DRIVE_HDD) {
    if (H->UsbHddBlk != NULL && Off + Len <= H->UsbHddSize) {
      NTFS_BLK_READ_CTX  Tmp;
      Tmp.Blk        = H->UsbHddBlk;
      Tmp.Bounce     = H->UsbHddBounce;
      Tmp.BounceSize = H->UsbHddBounceSize;
      return NtfsBlockIoReadAdapter (&Tmp, Off, Len, (UINT8 *)OutBuf) ? CSM_TRUE : CSM_FALSE;
    }
    if (H->RamDiskHdd != NULL && Off + Len <= H->RamDiskHddSize) {
      CopyMem (OutBuf, H->RamDiskHdd + (UINTN)Off, Len);
      return CSM_TRUE;
    }
  }
  return CSM_FALSE;
}

STATIC CSM_BOOL UefiWriteDiskDirect (UEFI_CSM_HOST_CTX *H, CSM_U32 DriveId, CSM_U64 Off, CSM_U32 Len, const void *InBuf) {
  if (DriveId == CSM_DRIVE_HDD) {
    if (H->UsbHddBlk == NULL && H->RamDiskHdd != NULL && Off + Len <= H->RamDiskHddSize) {
      CopyMem (H->RamDiskHdd + (UINTN)Off, InBuf, Len);
      return CSM_TRUE;
    }
  }
  return CSM_FALSE;
}

STATIC void UefiBspService (void *Ctx) {
  UEFI_CSM_HOST_CTX  *H = (UEFI_CSM_HOST_CTX *)Ctx;
  if (H == NULL || CsmGetVcpuId () != 0u) {
    return;
  }
  if (__atomic_load_n (&H->BspDiskReq.State, __ATOMIC_ACQUIRE) == 1u) {
    if (H->BspDiskReq.IsWrite) {
      H->BspDiskReq.Result = UefiWriteDiskDirect (
                               H,
                               H->BspDiskReq.DriveId,
                               H->BspDiskReq.Offset,
                               H->BspDiskReq.Length,
                               H->BspDiskReq.Buffer
                               );
    } else {
      H->BspDiskReq.Result = UefiReadDiskDirect (
                               H,
                               H->BspDiskReq.DriveId,
                               H->BspDiskReq.Offset,
                               H->BspDiskReq.Length,
                               H->BspDiskReq.Buffer
                               );
    }
    __atomic_store_n (&H->BspDiskReq.State, 2u, __ATOMIC_RELEASE);
  }
}

STATIC CSM_BOOL UefiProxyDiskToBsp (UEFI_CSM_HOST_CTX *H, CSM_U32 DriveId, CSM_U64 Off, CSM_U32 Len, void *Buf, BOOLEAN IsWrite) {
  // Caller already holds CsmDevLock(M), so at most one AP submits a request at a time.
  H->BspDiskReq.DriveId = DriveId;
  H->BspDiskReq.Offset  = Off;
  H->BspDiskReq.Length  = Len;
  H->BspDiskReq.Buffer  = Buf;
  H->BspDiskReq.IsWrite = IsWrite;
  H->BspDiskReq.Result  = CSM_FALSE;
  __atomic_store_n (&H->BspDiskReq.State, 1u, __ATOMIC_RELEASE);
  while (__atomic_load_n (&H->BspDiskReq.State, __ATOMIC_ACQUIRE) != 2u) {
    if (H->Machine != NULL && !__atomic_load_n (&H->Machine->Running, __ATOMIC_ACQUIRE)) {
      __atomic_store_n (&H->BspDiskReq.State, 0u, __ATOMIC_RELEASE);
      return CSM_FALSE;
    }
#if defined(__aarch64__) || defined(_M_ARM64)
    __asm__ volatile ("yield");
#endif
  }
  CSM_BOOL  Res = H->BspDiskReq.Result;
  __atomic_store_n (&H->BspDiskReq.State, 0u, __ATOMIC_RELEASE);
  return Res;
}

STATIC CSM_BOOL UefiReadDisk (void *Ctx, CSM_U32 DriveId, CSM_U64 Off, CSM_U32 Len, void *OutBuf) {
  UEFI_CSM_HOST_CTX  *H = (UEFI_CSM_HOST_CTX *)Ctx;
  if (CsmGetVcpuId () != 0u) {
    // APs run under a DRAM-only Stage-1 TTBR0 (zero MMIO mapped to prevent DMP SErrors),
    // so both HvXfer MMIO (ISO_SRC_HV_XFER) and UEFI BlockIo/SimpleFS/NTFS protocols
    // MUST execute on the BSP via the deadlock-free BspService disk proxy!
    BOOLEAN  NeedsBsp = (DriveId == CSM_DRIVE_CDROM) ||
                        (DriveId == CSM_DRIVE_HDD && H->UsbHddBlk != NULL);
    if (NeedsBsp) {
      return UefiProxyDiskToBsp (H, DriveId, Off, Len, OutBuf, FALSE);
    }
  }
  return UefiReadDiskDirect (H, DriveId, Off, Len, OutBuf);
}

STATIC CSM_BOOL UefiWriteDisk (void *Ctx, CSM_U32 DriveId, CSM_U64 Off, CSM_U32 Len, const void *InBuf) {
  UEFI_CSM_HOST_CTX  *H = (UEFI_CSM_HOST_CTX *)Ctx;
  if (CsmGetVcpuId () != 0u && DriveId == CSM_DRIVE_HDD && H->UsbHddBlk != NULL) {
    return UefiProxyDiskToBsp (H, DriveId, Off, Len, (void *)InBuf, TRUE);
  }
  return UefiWriteDiskDirect (H, DriveId, Off, Len, InBuf);
}

STATIC inline UINT32 PackPixel (const UEFI_CSM_HOST_CTX *H, UINT32 Xrgb) {
  if (H->FbIs30Bit) {
    return 0xC0000000u |
           ((Xrgb & 0x00FF0000u) << 6) |
           ((Xrgb & 0x0000FF00u) << 4) |
           ((Xrgb & 0x000000FFu) << 2);
  }
  if (H->FbIsRgb) {
    UINT32  R = (Xrgb >> 16) & 0xFFu;
    UINT32  G = (Xrgb >> 8)  & 0xFFu;
    UINT32  B = Xrgb & 0xFFu;
    return (0xFFu << 24) | (B << 16) | (G << 8) | R;
  }
  return 0xFF000000u | (Xrgb & 0x00FFFFFFu);
}

#if defined(__aarch64__) || defined(_M_ARM64)
// NEON-accelerated 32-bit XRGB8888 -> 30-bit Apple Display packed row converter (2x horiz scale)
STATIC VOID
PackRow30BitScale2Neon (
  IN  CONST CSM_U32  *Src,
  OUT UINT32         *Dst,
  IN  UINT32         SrcPixels
  )
{
  UINT32  N4 = SrcPixels & ~3u;
  if (N4 > 0u) {
    CONST CSM_U32  *S = Src;
    UINT32         *D = Dst;
    UINT32         Rem = N4;
    UINT32         MaskR = 0x00FF0000u;
    UINT32         MaskG = 0x0000FF00u;
    UINT32         MaskB = 0x000000FFu;
    UINT32         Alpha = 0xC0000000u;
    __asm__ volatile (
      "dup v28.4s, %w[mr]\n\t"
      "dup v29.4s, %w[mg]\n\t"
      "dup v30.4s, %w[mb]\n\t"
      "dup v31.4s, %w[ma]\n\t"
      "1:\n\t"
      "ld1 {v0.4s}, [%[s]], #16\n\t"
      "and v1.16b, v0.16b, v28.16b\n\t"
      "shl v1.4s, v1.4s, #6\n\t"
      "and v2.16b, v0.16b, v29.16b\n\t"
      "shl v2.4s, v2.4s, #4\n\t"
      "and v3.16b, v0.16b, v30.16b\n\t"
      "shl v3.4s, v3.4s, #2\n\t"
      "orr v1.16b, v1.16b, v2.16b\n\t"
      "orr v3.16b, v3.16b, v31.16b\n\t"
      "orr v0.16b, v1.16b, v3.16b\n\t"
      "zip1 v4.4s, v0.4s, v0.4s\n\t"
      "zip2 v5.4s, v0.4s, v0.4s\n\t"
      "st1 {v4.4s, v5.4s}, [%[d]], #32\n\t"
      "subs %w[rem], %w[rem], #4\n\t"
      "b.ne 1b\n\t"
      : [s] "+r"(S), [d] "+r"(D), [rem] "+r"(Rem)
      : [mr] "r"(MaskR), [mg] "r"(MaskG), [mb] "r"(MaskB), [ma] "r"(Alpha)
      : "v0", "v1", "v2", "v3", "v4", "v5", "v28", "v29", "v30", "v31", "cc", "memory"
    );
  }
  for (UINT32 X = N4; X < SrcPixels; X++) {
    UINT32  P = 0xC0000000u |
                ((Src[X] & 0x00FF0000u) << 6) |
                ((Src[X] & 0x0000FF00u) << 4) |
                ((Src[X] & 0x000000FFu) << 2);
    Dst[X * 2u]      = P;
    Dst[X * 2u + 1u] = P;
  }
}

STATIC VOID
PackRow30BitScale1Neon (
  IN  CONST CSM_U32  *Src,
  OUT UINT32         *Dst,
  IN  UINT32         SrcPixels
  )
{
  UINT32  N4 = SrcPixels & ~3u;
  if (N4 > 0u) {
    CONST CSM_U32  *S = Src;
    UINT32         *D = Dst;
    UINT32         Rem = N4;
    UINT32         MaskR = 0x00FF0000u;
    UINT32         MaskG = 0x0000FF00u;
    UINT32         MaskB = 0x000000FFu;
    UINT32         Alpha = 0xC0000000u;
    __asm__ volatile (
      "dup v28.4s, %w[mr]\n\t"
      "dup v29.4s, %w[mg]\n\t"
      "dup v30.4s, %w[mb]\n\t"
      "dup v31.4s, %w[ma]\n\t"
      "1:\n\t"
      "ld1 {v0.4s}, [%[s]], #16\n\t"
      "and v1.16b, v0.16b, v28.16b\n\t"
      "shl v1.4s, v1.4s, #6\n\t"
      "and v2.16b, v0.16b, v29.16b\n\t"
      "shl v2.4s, v2.4s, #4\n\t"
      "and v3.16b, v0.16b, v30.16b\n\t"
      "shl v3.4s, v3.4s, #2\n\t"
      "orr v1.16b, v1.16b, v2.16b\n\t"
      "orr v3.16b, v3.16b, v31.16b\n\t"
      "orr v0.16b, v1.16b, v3.16b\n\t"
      "st1 {v0.4s}, [%[d]], #16\n\t"
      "subs %w[rem], %w[rem], #4\n\t"
      "b.ne 1b\n\t"
      : [s] "+r"(S), [d] "+r"(D), [rem] "+r"(Rem)
      : [mr] "r"(MaskR), [mg] "r"(MaskG), [mb] "r"(MaskB), [ma] "r"(Alpha)
      : "v0", "v1", "v2", "v3", "v28", "v29", "v30", "v31", "cc", "memory"
    );
  }
  for (UINT32 X = N4; X < SrcPixels; X++) {
    Dst[X] = 0xC0000000u |
             ((Src[X] & 0x00FF0000u) << 6) |
             ((Src[X] & 0x0000FF00u) << 4) |
             ((Src[X] & 0x000000FFu) << 2);
  }
}
#endif

STATIC void UefiPresentFb (void *Ctx, const CSM_U32 *Pixels, CSM_U32 W, CSM_U32 H, CSM_U32 Pitch) {
  UEFI_CSM_HOST_CTX  *Host = (UEFI_CSM_HOST_CTX *)Ctx;
  UINT32             DstW, DstH, OffX, OffY;
  UINT32             Y, X;
  BOOLEAN            UseShadow;
  BOOLEAN            AnyDirty = FALSE;

  if (Host->FbBase == NULL || Pixels == NULL || W == 0u || H == 0u ||
      Host->GopW == 0u || Host->GopH == 0u) {
    return;
  }

  // Compute target rect: Aspect-Preserving Full-Height (default ON) vs Centered Integer 1x/2x
  if (Host->FullHeightScale) {
    if ((UINT64)Host->GopW * (UINT64)H >= (UINT64)W * (UINT64)Host->GopH) {
      DstH = Host->GopH;
      DstW = (UINT32)(((UINT64)W * (UINT64)Host->GopH) / (UINT64)H);
    } else {
      DstW = Host->GopW;
      DstH = (UINT32)(((UINT64)H * (UINT64)Host->GopW) / (UINT64)W);
    }
  } else {
    UINT32  Scale = (W * 2u <= Host->GopW && H * 2u <= Host->GopH) ? 2u : 1u;
    DstW = (W * Scale <= Host->GopW) ? (W * Scale) : Host->GopW;
    DstH = (H * Scale <= Host->GopH) ? (H * Scale) : Host->GopH;
  }
  if (DstW == 0u) DstW = 1u;
  if (DstH == 0u) DstH = 1u;
  if (DstW > Host->GopW) DstW = Host->GopW;
  if (DstH > Host->GopH) DstH = Host->GopH;
  if (DstW > (UINT32)(sizeof (Host->RowScratch) / sizeof (Host->RowScratch[0]))) {
    DstW = (UINT32)(sizeof (Host->RowScratch) / sizeof (Host->RowScratch[0]));
  }
  OffX = (Host->GopW - DstW) / 2u;
  OffY = (Host->GopH - DstH) / 2u;

  if (W != Host->LastPresentW || H != Host->LastPresentH) {
    ZeroMem (Host->FbBase, (UINTN)Host->GopH * Host->FbStride * sizeof (UINT32));
    Host->LastPresentW   = W;
    Host->LastPresentH   = H;
    Host->LastFrameValid = FALSE;
    if (W <= (UINT32)(sizeof (Host->ScaleXEnd) / sizeof (Host->ScaleXEnd[0]))) {
      for (UINT32 SrcX = 0u; SrcX < W; SrcX++) {
        UINT32  EndX = (UINT32)(((UINT64)(SrcX + 1u) * (UINT64)DstW) / (UINT64)W);
        if (EndX > DstW) EndX = DstW;
        Host->ScaleXEnd[SrcX] = (UINT16)EndX;
      }
    }
  }
  UseShadow = (Host->LastFrame != NULL && (UINT64)W * (UINT64)H <= (UINT64)Host->LastFramePixels);

  if (DstW == W * 2u && DstH == H * 2u) {
    UINT32  LimitW    = DstW;
    UINT32  SrcPixels = LimitW >> 1;
    UINTN   RowBytes  = (UINTN)W * sizeof (UINT32);
    for (UINT32 SrcY = 0; SrcY < H && (SrcY * 2u) < DstH; SrcY++) {
      const CSM_U32  *Src = Pixels + (UINTN)SrcY * Pitch;
      if (UseShadow) {
        UINT32  *Prev = Host->LastFrame + (UINTN)SrcY * W;
        if (Host->LastFrameValid && CompareMem (Prev, Src, RowBytes) == 0) {
          continue;
        }
        CopyMem (Prev, Src, RowBytes);
      }
      AnyDirty = TRUE;
#if defined(__aarch64__) || defined(_M_ARM64)
      if (Host->FbIs30Bit) {
        PackRow30BitScale2Neon (Src, Host->RowScratch, SrcPixels);
      } else
#endif
      {
        for (X = 0; X < LimitW; X += 2u) {
          UINT32  P = PackPixel (Host, Src[X >> 1]);
          Host->RowScratch[X] = P;
          if (X + 1u < LimitW) Host->RowScratch[X + 1u] = P;
        }
      }
      UINT32  *Dst0 = Host->FbBase + (UINTN)(OffY + SrcY * 2u) * Host->FbStride + OffX;
      CopyMem (Dst0, Host->RowScratch, (UINTN)LimitW * sizeof (UINT32));
      if (SrcY * 2u + 1u < DstH) {
        UINT32  *Dst1 = Dst0 + Host->FbStride;
        CopyMem (Dst1, Host->RowScratch, (UINTN)LimitW * sizeof (UINT32));
      }
    }
  } else if (DstW >= W && DstH >= H &&
             W <= (UINT32)(sizeof (Host->ScaleXEnd) / sizeof (Host->ScaleXEnd[0]))) {
    UINT32  LimitW   = DstW;
    UINTN   RowBytes = (UINTN)W * sizeof (UINT32);
    for (UINT32 SrcY = 0u; SrcY < H; SrcY++) {
      UINT32  DstY0 = (UINT32)(((UINT64)SrcY * (UINT64)DstH) / (UINT64)H);
      UINT32  DstY1 = (UINT32)(((UINT64)(SrcY + 1u) * (UINT64)DstH) / (UINT64)H);
      if (DstY1 > DstH) DstY1 = DstH;
      if (DstY1 <= DstY0) {
        continue;
      }
      const CSM_U32  *Src = Pixels + (UINTN)SrcY * Pitch;
      if (UseShadow) {
        UINT32  *Prev = Host->LastFrame + (UINTN)SrcY * W;
        if (Host->LastFrameValid && CompareMem (Prev, Src, RowBytes) == 0) {
          continue;
        }
        CopyMem (Prev, Src, RowBytes);
      }
      AnyDirty = TRUE;
      if (DstW == W) {
#if defined(__aarch64__) || defined(_M_ARM64)
        if (Host->FbIs30Bit) {
          PackRow30BitScale1Neon (Src, Host->RowScratch, LimitW);
        } else
#endif
        {
          for (X = 0u; X < LimitW; X++) {
            Host->RowScratch[X] = PackPixel (Host, Src[X]);
          }
        }
      } else {
        UINT32  DstX = 0u;
#if defined(__aarch64__) || defined(_M_ARM64)
        if (Host->FbIs30Bit) {
          PackRow30BitScale1Neon (Src, Host->SrcPackScratch, W);
          for (UINT32 SrcX = 0u; SrcX < W; SrcX++) {
            UINT32  P    = Host->SrcPackScratch[SrcX];
            UINT32  EndX = Host->ScaleXEnd[SrcX];
            while (DstX < EndX) {
              Host->RowScratch[DstX++] = P;
            }
          }
        } else
#endif
        {
          for (UINT32 SrcX = 0u; SrcX < W; SrcX++) {
            UINT32  P    = PackPixel (Host, Src[SrcX]);
            UINT32  EndX = Host->ScaleXEnd[SrcX];
            while (DstX < EndX) {
              Host->RowScratch[DstX++] = P;
            }
          }
        }
      }
      for (UINT32 DstY = DstY0; DstY < DstY1; DstY++) {
        UINT32  *Dst = Host->FbBase + (UINTN)(OffY + DstY) * Host->FbStride + OffX;
        CopyMem (Dst, Host->RowScratch, (UINTN)LimitW * sizeof (UINT32));
      }
    }
  } else {
    UINT32  LimitW   = DstW;
    UINTN   RowBytes = (UINTN)W * sizeof (UINT32);
    for (Y = 0; Y < DstH; Y++) {
      UINT32         SrcY = (DstH == H) ? Y : (UINT32)(((UINT64)Y * (UINT64)H) / (UINT64)DstH);
      const CSM_U32  *Src = Pixels + (UINTN)SrcY * Pitch;
      if (UseShadow && DstH == H) {
        UINT32  *Prev = Host->LastFrame + (UINTN)SrcY * W;
        if (Host->LastFrameValid && CompareMem (Prev, Src, RowBytes) == 0) {
          continue;
        }
        CopyMem (Prev, Src, RowBytes);
      }
      AnyDirty = TRUE;
#if defined(__aarch64__) || defined(_M_ARM64)
      if (Host->FbIs30Bit && DstW == W) {
        PackRow30BitScale1Neon (Src, Host->RowScratch, LimitW);
      } else
#endif
      {
        for (X = 0; X < LimitW; X++) {
          UINT32  SrcX = (DstW == W) ? X : (UINT32)(((UINT64)X * (UINT64)W) / (UINT64)DstW);
          Host->RowScratch[X] = PackPixel (Host, Src[SrcX]);
        }
      }
      UINT32  *Dst = Host->FbBase + (UINTN)(OffY + Y) * Host->FbStride + OffX;
      CopyMem (Dst, Host->RowScratch, (UINTN)LimitW * sizeof (UINT32));
    }
  }
  if (UseShadow) {
    Host->LastFrameValid = TRUE;
  }
  if (AnyDirty) {
    Host->PresentCount++;
  }
}

// USB HID usage -> PS/2 Set-1 scancode table (standard US layout)
STATIC CONST UINT16  mHidToPs2Set1[128] = {
  [0x04] = 0x1E, [0x05] = 0x30, [0x06] = 0x2E, [0x07] = 0x20, // A..D
  [0x08] = 0x12, [0x09] = 0x21, [0x0A] = 0x22, [0x0B] = 0x23, // E..H
  [0x0C] = 0x17, [0x0D] = 0x24, [0x0E] = 0x25, [0x0F] = 0x26, // I..L
  [0x10] = 0x32, [0x11] = 0x31, [0x12] = 0x18, [0x13] = 0x19, // M..P
  [0x14] = 0x10, [0x15] = 0x13, [0x16] = 0x1F, [0x17] = 0x14, // Q..T
  [0x18] = 0x16, [0x19] = 0x2F, [0x1A] = 0x11, [0x1B] = 0x2D, // U..X
  [0x1C] = 0x15, [0x1D] = 0x2C,                               // Y..Z
  [0x1E] = 0x02, [0x1F] = 0x03, [0x20] = 0x04, [0x21] = 0x05, // 1..4
  [0x22] = 0x06, [0x23] = 0x07, [0x24] = 0x08, [0x25] = 0x09, // 5..8
  [0x26] = 0x0A, [0x27] = 0x0B,                               // 9..0
  [0x28] = 0x1C, [0x29] = 0x01, [0x2A] = 0x0E, [0x2B] = 0x0F, // Enter, Esc, BS, Tab
  [0x2C] = 0x39, [0x2D] = 0x0C, [0x2E] = 0x0D, [0x2F] = 0x1A, // Space, -, =, [
  [0x30] = 0x1B, [0x31] = 0x2B, [0x33] = 0x27, [0x34] = 0x28, // ], \, ;, '
  [0x35] = 0x29, [0x36] = 0x33, [0x37] = 0x34, [0x38] = 0x35, // `, ,, ., /
  [0x39] = 0x3A,                                              // CapsLock
  [0x3A] = 0x3B, [0x3B] = 0x3C, [0x3C] = 0x3D, [0x3D] = 0x3E, // F1..F4
  [0x3E] = 0x3F, [0x3F] = 0x40, [0x40] = 0x41, [0x41] = 0x42, // F5..F8
  [0x42] = 0x43, [0x43] = 0x44, [0x44] = 0x57, [0x45] = 0x58, // F9..F12
  [0x49] = 0x152, [0x4A] = 0x147, [0x4B] = 0x149, [0x4C] = 0x153, // Ins, Home, PgUp, Del
  [0x4D] = 0x14F, [0x4E] = 0x151, [0x4F] = 0x14D, [0x50] = 0x14B, // End, PgDn, Right, Left
  [0x51] = 0x150, [0x52] = 0x148                                  // Down, Up
};

STATIC UINT16 AsciiToPs2Set1 (CHAR16 Ch) {
  if (Ch >= L'a' && Ch <= L'z') return mHidToPs2Set1[0x04 + (Ch - L'a')];
  if (Ch >= L'A' && Ch <= L'Z') return mHidToPs2Set1[0x04 + (Ch - L'A')];
  if (Ch >= L'1' && Ch <= L'9') return (UINT16)(0x02 + (Ch - L'1'));
  if (Ch == L'0') return 0x0B;
  switch (Ch) {
    case L'\r': case L'\n': return 0x1C;
    case L'\b': return 0x0E;
    case L'\t': return 0x0F;
    case L' ':  return 0x39;
    case 0x1B:  return 0x01;
    case L'-':  return 0x0C;
    case L'=':  return 0x0D;
    case L'.':  return 0x34;
    case L',':  return 0x33;
    case L'/':  return 0x35;
    default:    return 0;
  }
}

STATIC CSM_U32 UefiPollInput (void *Ctx, CSM_INPUT_EVENT *Events, CSM_U32 MaxEvents) {
  UEFI_CSM_HOST_CTX  *H = (UEFI_CSM_HOST_CTX *)Ctx;
  CSM_U32            Count = 0;
  UINT64             NowNs = UefiNowNs (H);

  if (H->StartNs == 0ULL) {
    H->StartNs    = NowNs;
    H->LastStatNs = NowNs;
  }
  if (H->Machine != NULL && NowNs - H->LastStatNs >= 5000000000ULL) {
    CSM_MACHINE  *M       = H->Machine;
    UINT64       TotInsns = CsmTotalInsnCount (M);
    UINT64       DtMs     = (NowNs - H->LastStatNs) / 1000000ULL;
    UINT64       DIns     = (TotInsns >= H->LastStatInsns) ? (TotInsns - H->LastStatInsns) : 0ULL;
    UINT64       Mips     = (DtMs > 0ULL) ? (DIns / (DtMs * 1000ULL)) : 0ULL;
    UINT64       ElapS    = (NowNs - H->StartNs) / 1000000000ULL;
    UINT32       OnlineAps = 0u;
    for (UINT32 v = 1u; v < M->NumVcpus; v++) {
      CSM_AP_VCPU  *Ap = CsmGetApVcpu (M, v);
      if (Ap != NULL && __atomic_load_n (&Ap->State, __ATOMIC_RELAXED) == CSM_AP_RUNNING) {
        OnlineAps++;
      }
    }
    H->LastStatNs    = NowNs;
    H->LastStatInsns = TotInsns;
    CSM_U64  Hw4K = 0, Hw2M = 0, HwBail = 0, HwCr3 = 0;
    CsmHwMmuGetStats (&M->Cpu, &Hw4K, &Hw2M, &HwBail, &HwCr3);
    DEBUG ((DEBUG_ERROR,
            "[CSM-LIVE %lus] Insns=%lu (%lu MIPS, CPUs=%u/%u) Mode=0x%x CS=%04x RIP=0x%lx CR3=0x%lx VBE=%ux%u Pres=%u HWMMU(4K=%lu 2M=%lu bail=%lu cr3=%lu fAll=%lu)\r\n",
            ElapS, TotInsns, Mips, 1u + OnlineAps, M->NumVcpus, M->Cpu.ModeFlags,
            M->Cpu.Seg[X86_SEG_CS].Selector, M->Cpu.Rip, M->Cpu.Cr3,
            M->Vga.VbeEnabled ? M->Vga.Width : 0u,
            M->Vga.VbeEnabled ? M->Vga.Height : 0u,
            H->PresentCount, Hw4K, Hw2M, HwBail,
            HwCr3 & 0xFFFFFFFFULL, HwCr3 >> 32));
  }

  // 1. Native Apple MTP DockChannel Keyboard & Trackpad
  if (H->MtpReady) {
    AURORA_MTP_INPUT_EVENTS  Ev;
    UINT32                   NowMs = (UINT32)(NowNs / 1000000ULL);
    if (AuroraMtpHwPollRaw (&H->Mtp, NowMs, &Ev)) {
      if (Ev.HasPointerEvent && Count < MaxEvents) {
        Events[Count].Kind   = CSM_INPUT_MOUSE_MOVE;
        Events[Count].Param1 = Ev.DeltaX;
        Events[Count].Param2 = Ev.DeltaY;
        Events[Count].Param3 = (Ev.LeftDown ? 1 : 0);
        Events[Count].Param4 = 0;
        Count++;
      }
      if (Ev.TapPulse && Count + 1u < MaxEvents) {
        Events[Count].Kind = CSM_INPUT_MOUSE_MOVE; Events[Count].Param1 = 0; Events[Count].Param2 = 0; Events[Count].Param3 = 1; Events[Count].Param4 = 0; Count++;
        Events[Count].Kind = CSM_INPUT_MOUSE_MOVE; Events[Count].Param1 = 0; Events[Count].Param2 = 0; Events[Count].Param3 = 0; Events[Count].Param4 = 0; Count++;
      }
      for (UINT32 K = 0; K < Ev.KeyCount && Count + 1u < MaxEvents; K++) {
        UINT16  Sc  = 0;
        UINT8   Asc = 0;
        switch ((AURORA_BIOS_KEY)Ev.Keys[K]) {
          case AURORA_KEY_UP:    Sc = 0x148; break;
          case AURORA_KEY_DOWN:  Sc = 0x150; break;
          case AURORA_KEY_LEFT:  Sc = 0x14B; break;
          case AURORA_KEY_RIGHT: Sc = 0x14D; break;
          case AURORA_KEY_ENTER: Sc = 0x1C; Asc = '\r'; break;
          case AURORA_KEY_SPACE: Sc = 0x39; Asc = ' ';  break;
          case AURORA_KEY_TAB:   Sc = 0x0F; Asc = '\t'; break;
          case AURORA_KEY_ESC:   Sc = 0x01; Asc = 0x1B; break;
          case AURORA_KEY_F1:    Sc = 0x3B; break;
          case AURORA_KEY_F2:    Sc = 0x3C; break;
          case AURORA_KEY_F10:   Sc = 0x44; break;
          default: break;
        }
        if (Sc != 0) {
          Events[Count].Kind = CSM_INPUT_KEY_DOWN; Events[Count].Param1 = Sc; Events[Count].Param2 = Asc; Count++;
          Events[Count].Kind = CSM_INPUT_KEY_UP;   Events[Count].Param1 = Sc; Events[Count].Param2 = 0;   Count++;
        }
      }
    }
  }

  // 2. UEFI SimplePointer (USB mouse / trackpad)
  for (UINTN I = 0; I < H->PtrCount && Count < MaxEvents; I++) {
    EFI_SIMPLE_POINTER_STATE  St;
    if (!EFI_ERROR (H->Ptrs[I]->GetState (H->Ptrs[I], &St))) {
      UINT64  ResX = (H->Ptrs[I]->Mode != NULL && H->Ptrs[I]->Mode->ResolutionX > 0ULL) ? H->Ptrs[I]->Mode->ResolutionX : 8ULL;
      UINT64  ResY = (H->Ptrs[I]->Mode != NULL && H->Ptrs[I]->Mode->ResolutionY > 0ULL) ? H->Ptrs[I]->Mode->ResolutionY : 8ULL;
      INT32   DivX = (ResX > 16ULL) ? (INT32)(ResX / 8ULL) : 1;
      INT32   DivY = (ResY > 16ULL) ? (INT32)(ResY / 8ULL) : 1;
      INT32   Dx   = (INT32)(St.RelativeMovementX / DivX);
      INT32   Dy   = (INT32)(St.RelativeMovementY / DivY);
      INT32   Btns = (St.LeftButton ? 1 : 0) | (St.RightButton ? 2 : 0);
      if (Dx != 0 || Dy != 0 || Btns != (INT32)H->PrevMouseBtns) {
        H->PrevMouseBtns = (UINT8)Btns;
        Events[Count].Kind = CSM_INPUT_MOUSE_MOVE;
        Events[Count].Param1 = Dx;
        Events[Count].Param2 = Dy;
        Events[Count].Param3 = Btns;
        Events[Count].Param4 = 0;
        Count++;
      }
    }
  }

  // 3. UEFI ConIn (Serial / USB Keyboard)
  if (gST->ConIn != NULL) {
    EFI_INPUT_KEY  Key;
    while (Count + 1u < MaxEvents && !EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
      if (Key.UnicodeChar == 0x1D) {  // Ctrl-] twice exits CSM back to AuroraBios
        H->EscChordCount++;
        if (H->EscChordCount >= 2u) {
          Events[Count++].Kind = CSM_INPUT_EXIT_REQUEST;
          break;
        }
        continue;
      }
      H->EscChordCount = 0;
      UINT16  Sc = 0;
      UINT8   Asc = (Key.UnicodeChar >= 1 && Key.UnicodeChar <= 127) ? (UINT8)Key.UnicodeChar : 0;
      switch (Key.ScanCode) {
        case SCAN_UP:        Sc = 0x148; break;
        case SCAN_DOWN:      Sc = 0x150; break;
        case SCAN_LEFT:      Sc = 0x14B; break;
        case SCAN_RIGHT:     Sc = 0x14D; break;
        case SCAN_ESC:       Sc = 0x01; Asc = 0x1B; break;
        case SCAN_DELETE:    Sc = 0x153; break;
        case SCAN_PAGE_UP:   Sc = 0x149; break;
        case SCAN_PAGE_DOWN: Sc = 0x151; break;
        case SCAN_F1:        Sc = 0x3B; break;
        case SCAN_F2:        Sc = 0x3C; break;
        case SCAN_F8:        Sc = 0x42; break;
        case SCAN_F10:       Sc = 0x44; break;
        default:             Sc = AsciiToPs2Set1 (Key.UnicodeChar); break;
      }
      if (Sc != 0) {
        Events[Count].Kind = CSM_INPUT_KEY_DOWN; Events[Count].Param1 = Sc; Events[Count].Param2 = Asc; Count++;
        Events[Count].Kind = CSM_INPUT_KEY_UP;   Events[Count].Param1 = Sc; Events[Count].Param2 = 0;   Count++;
      }
    }
  }

  return Count;
}

STATIC void UefiSerialOut (void *Ctx, CSM_U8 Byte) {
  (void)Ctx;
  if (CsmGetVcpuId () != 0u) {
    return;
  }
  if (Byte == '\r' || Byte == '\n' || (Byte >= 0x20 && Byte <= 0x7E)) {
    DEBUG ((DEBUG_ERROR, "%c", (char)Byte));
  }
}

STATIC CSM_BOOL UefiSerialIn (void *Ctx, CSM_U8 *OutByte) {
  (void)Ctx; (void)OutByte;
  return CSM_FALSE;
}

STATIC CSM_U64 UefiGetTicksNs (void *Ctx) {
  return UefiNowNs ((const UEFI_CSM_HOST_CTX *)Ctx);
}

STATIC void UefiInitWallClockBase (UEFI_CSM_HOST_CTX *H) {
  EFI_TIME  T;
  H->WallBaseNs = UefiNowNs (H);
  if (gRT != NULL && !EFI_ERROR (gRT->GetTime (&T, NULL)) &&
      T.Year >= 2000u && T.Year <= 2099u &&
      T.Month >= 1u && T.Month <= 12u &&
      T.Day >= 1u && T.Day <= 31u &&
      T.Hour <= 23u && T.Minute <= 59u && T.Second <= 59u) {
    H->WallBaseYear = T.Year;
    H->WallBaseMon  = T.Month;
    H->WallBaseDay  = T.Day;
    H->WallBaseHour = T.Hour;
    H->WallBaseMin  = T.Minute;
    H->WallBaseSec  = T.Second;
  } else {
    // VirtualRealTimeClockLib on Apple Silicon reports 1900-01-00 (invalid Day=0);
    // synthesize a valid advancing calendar clock so Windows RtlTimeFieldsToTime succeeds.
    H->WallBaseYear = 2026u;
    H->WallBaseMon  = 12u;
    H->WallBaseDay  = 8u;
    H->WallBaseHour = 12u;
    H->WallBaseMin  = 0u;
    H->WallBaseSec  = 0u;
  }
}

STATIC void UefiGetWallClock (void *Ctx, CSM_U16 *Year, CSM_U8 *Mon, CSM_U8 *Day,
                              CSM_U8 *Hour, CSM_U8 *Min, CSM_U8 *Sec) {
  const UEFI_CSM_HOST_CTX  *H = (const UEFI_CSM_HOST_CTX *)Ctx;
  UINT64  NowNs  = UefiNowNs (H);
  UINT64  ElapS  = (NowNs >= H->WallBaseNs) ? ((NowNs - H->WallBaseNs) / 1000000000ULL) : 0ULL;
  UINT64  TotSec = (UINT64)H->WallBaseHour * 3600ULL +
                   (UINT64)H->WallBaseMin * 60ULL +
                   (UINT64)H->WallBaseSec + ElapS;
  UINT64  AddDay = TotSec / 86400ULL;
  UINT64  DaySec = TotSec % 86400ULL;
  *Year = H->WallBaseYear;
  *Mon  = H->WallBaseMon;
  *Day  = (CSM_U8)(1u + ((H->WallBaseDay - 1u + AddDay) % 28u));
  *Hour = (CSM_U8)(DaySec / 3600ULL);
  *Min  = (CSM_U8)((DaySec / 60ULL) % 60ULL);
  *Sec  = (CSM_U8)(DaySec % 60ULL);
}

STATIC CSM_BOOL UefiSetTso (void *Ctx, CSM_BOOL Enable) {
  UEFI_CSM_HOST_CTX  *H = (UEFI_CSM_HOST_CTX *)Ctx;
  if (H->AuraHvcPresent) {
    UINT64  Caps = 0;
    SetAuraTso (Enable, &Caps);
    H->AuraCaps  = Caps;
    H->TsoActive = ((Caps & AURORA_CSM_CTL_CAP_TSO_ACTIVE) != 0ULL);
    return H->TsoActive;
  }
  return CSM_FALSE;
}

STATIC CSM_BOOL UefiQueryTso (void *Ctx) {
  UEFI_CSM_HOST_CTX  *H = (UEFI_CSM_HOST_CTX *)Ctx;
  return H->TsoActive;
}

STATIC void UefiLog (void *Ctx, const char *Msg) {
  (void)Ctx;
  if (CsmGetVcpuId () != 0u) {
    return;
  }
  DEBUG ((DEBUG_ERROR, "%a", Msg));
}

STATIC void *UefiAllocJitDirect (CSM_SIZE Bytes) {
  EFI_PHYSICAL_ADDRESS   Addr  = 0;
  UINTN                  Pages = EFI_SIZE_TO_PAGES (Bytes);
  EFI_STATUS             St;
  EFI_CPU_ARCH_PROTOCOL  *CpuArch = NULL;

  St = gBS->AllocatePages (AllocateAnyPages, EfiBootServicesCode, Pages, &Addr);
  if (EFI_ERROR (St)) {
    return NULL;
  }
  // Ensure RWX on AArch64 EL1 (clear EFI_MEMORY_XP & EFI_MEMORY_RO from DXE NX policy)
  if (!EFI_ERROR (gBS->LocateProtocol (&gEfiCpuArchProtocolGuid, NULL, (VOID **)&CpuArch)) && CpuArch != NULL) {
    CpuArch->SetMemoryAttributes (CpuArch, Addr, Pages * EFI_PAGE_SIZE, EFI_MEMORY_WB);
  }
  if (gDS != NULL) {
    gDS->SetMemorySpaceAttributes (Addr, Pages * EFI_PAGE_SIZE, EFI_MEMORY_WB);
  }
  return (void *)(UINTN)Addr;
}

#if defined(__aarch64__) || defined(_M_ARM64)
STATIC void *UefiAllocJitNear (UINT64 TargetAddr, CSM_SIZE Bytes) {
  EFI_PHYSICAL_ADDRESS   Addr  = 0;
  UINTN                  Pages = EFI_SIZE_TO_PAGES (Bytes);
  EFI_STATUS             St;
  EFI_CPU_ARCH_PROTOCOL  *CpuArch = NULL;

  // Try allocating within +/-64 MiB of TargetAddr (e.g. OrigVbar) so B +/-128MiB always reaches!
  UINT64  MaxAddr = (TargetAddr <= (~0ULL - (64ULL << 20))) ? (TargetAddr + (64ULL << 20)) : ~0ULL;
  Addr = (EFI_PHYSICAL_ADDRESS)MaxAddr;
  St = gBS->AllocatePages (AllocateMaxAddress, EfiBootServicesCode, Pages, &Addr);
  if (!EFI_ERROR (St)) {
    UINT64  Diff = ((UINT64)Addr >= TargetAddr) ? ((UINT64)Addr - TargetAddr) : (TargetAddr - (UINT64)Addr);
    if (Diff >= (120ULL << 20)) {
      gBS->FreePages (Addr, Pages);
      St = EFI_OUT_OF_RESOURCES;
    }
  }
  if (EFI_ERROR (St)) {
    return UefiAllocJitDirect (Bytes);
  }
  if (!EFI_ERROR (gBS->LocateProtocol (&gEfiCpuArchProtocolGuid, NULL, (VOID **)&CpuArch)) && CpuArch != NULL) {
    CpuArch->SetMemoryAttributes (CpuArch, Addr, Pages * EFI_PAGE_SIZE, EFI_MEMORY_WB);
  }
  if (gDS != NULL) {
    gDS->SetMemorySpaceAttributes (Addr, Pages * EFI_PAGE_SIZE, EFI_MEMORY_WB);
  }
  return (void *)(UINTN)Addr;
}
#endif

STATIC void *UefiAllocJit (void *Ctx, CSM_SIZE Bytes) {
  UEFI_CSM_HOST_CTX  *H = (UEFI_CSM_HOST_CTX *)Ctx;
  CSM_U32            V  = CsmGetVcpuId ();
  if (V > 0u && V < CSM_MAX_VCPUS && H != NULL) {
    return (Bytes <= UEFI_AP_JIT_CACHE_SIZE) ? H->ApJitBuf[V] : NULL;
  }
  return UefiAllocJitDirect (Bytes);
}

STATIC void UefiFreeJit (void *Ctx, void *Ptr, CSM_SIZE Bytes) {
  (void)Ctx;
  if (CsmGetVcpuId () != 0u) {
    return; // Pre-allocated AP JIT caches are freed by BSP after APs park!
  }
  if (Ptr != NULL) {
    gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)Ptr, EFI_SIZE_TO_PAGES (Bytes));
  }
}

STATIC void UefiFlushICache (void *Addr, CSM_SIZE Bytes) {
  WriteBackDataCacheRange (Addr, Bytes);
  InvalidateInstructionCacheRange (Addr, Bytes);
}

STATIC void UefiJitWriteProtect (CSM_BOOL WriteEnable) {
  (void)WriteEnable;
}

// ---------------------------------------------------------------------------
// Load AuroraBiosConfig from ESP or NVRAM
// ---------------------------------------------------------------------------
STATIC UINT32 CsmCfgCrc32 (
  IN CONST VOID  *Data,
  IN UINTN       Length
  )
{
  CONST UINT8  *Bytes = (CONST UINT8 *)Data;
  UINT32       Crc    = 0xFFFFFFFFu;
  UINTN        I;
  UINTN        Bit;

  for (I = 0; I < Length; I++) {
    Crc ^= (UINT32)Bytes[I];
    for (Bit = 0; Bit < 8u; Bit++) {
      Crc = ((Crc & 1u) != 0u) ? ((Crc >> 1) ^ 0xEDB88320u) : (Crc >> 1);
    }
  }
  return ~Crc;
}

STATIC BOOLEAN CsmConfigValid (
  IN CONST AURORA_BIOS_CONFIG  *Cfg
  )
{
  return (Cfg->Magic == AURORA_BIOS_CONFIG_MAGIC &&
          Cfg->Version == AURORA_BIOS_CONFIG_VERSION &&
          Cfg->Crc32 == CsmCfgCrc32 (Cfg, OFFSET_OF (AURORA_BIOS_CONFIG, Crc32)));
}

STATIC BOOLEAN LoadCsmConfigFromEsp (
  OUT AURORA_BIOS_CONFIG  *CfgOut
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       Idx;
  BOOLEAN     Found    = FALSE;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles)) ||
      Handles == NULL) {
    return FALSE;
  }

  for (Idx = 0; Idx < Count && !Found; Idx++) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Sfs  = NULL;
    EFI_FILE_PROTOCOL                *Root = NULL;
    EFI_FILE_PROTOCOL                *File = NULL;
    AURORA_BIOS_CONFIG               Tmp;
    UINTN                            ReadSz = sizeof (Tmp);

    if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Sfs)) ||
        Sfs == NULL || EFI_ERROR (Sfs->OpenVolume (Sfs, &Root)) || Root == NULL) {
      continue;
    }
    if (!EFI_ERROR (Root->Open (Root, &File, AURORA_BIOS_CONFIG_ESP_PATH, EFI_FILE_MODE_READ, 0)) && File != NULL) {
      ZeroMem (&Tmp, sizeof (Tmp));
      if (!EFI_ERROR (File->Read (File, &ReadSz, &Tmp)) &&
          ((ReadSz == sizeof (Tmp)) || AuroraBiosConfigMigrateV8InPlace (&Tmp, ReadSz, CsmCfgCrc32)) &&
          CsmConfigValid (&Tmp)) {
        CopyMem (CfgOut, &Tmp, sizeof (Tmp));
        Found = TRUE;
      }
      File->Close (File);
    }
    Root->Close (Root);
  }

  FreePool (Handles);
  return Found;
}

STATIC VOID LoadCsmSettings (
  OUT CSM_BOOT_MODE  *BootMode,
  OUT BOOLEAN        *WantTso,
  OUT BOOLEAN        *WantHwMmu,
  OUT UINT32         *ReqVcpus,
  OUT UINT32         *RamMiB,
  OUT char           IsoName[64],
  OUT UINT8          *BootDeviceOrder,
  OUT BOOLEAN        *NicEnable,
  OUT BOOLEAN        *PxeEnable,
  OUT BOOLEAN        *AudioEnable,
  OUT BOOLEAN        *UsbEnable,
  OUT BOOLEAN        *ExternalUsbBoot,
  OUT BOOLEAN        *FullHeightScale
  )
{
  AURORA_BIOS_CONFIG  Cfg;
  UINTN               Sz     = sizeof (Cfg);
  BOOLEAN             Loaded = FALSE;
  EFI_STATUS          St;

  *BootMode        = CSM_BOOT_AUTO;
  *WantTso         = TRUE;
  *WantHwMmu       = TRUE;
  *ReqVcpus        = 0u;     // 0 = Auto (all P-cores up to CSM_MAX_VCPUS)
  *RamMiB          = 2048u;
  IsoName[0]       = '\0';
  *BootDeviceOrder = AURORA_CSM_BOOT_AUTO;
  *NicEnable       = TRUE;
  *PxeEnable       = TRUE;
  *AudioEnable     = TRUE;
  *UsbEnable       = TRUE;
  *ExternalUsbBoot = TRUE;
  *FullHeightScale = TRUE;

  // Prefer persistent ESP \EFI\Aurora\bios.cfg first (survives reboot), then NVRAM
  if (LoadCsmConfigFromEsp (&Cfg)) {
    Loaded = TRUE;
  } else {
    St = gRT->GetVariable (AURORA_BIOS_CONFIG_VAR_NAME, &mAuroraBiosCfgGuid, NULL, &Sz, &Cfg);
    if (!EFI_ERROR (St) &&
        ((Sz == sizeof (Cfg)) || AuroraBiosConfigMigrateV8InPlace (&Cfg, Sz, CsmCfgCrc32)) &&
        CsmConfigValid (&Cfg)) {
      Loaded = TRUE;
    }
  }

  if (Loaded) {
    if (Cfg.CsmBootMode <= 3u) {
      *BootMode = (CSM_BOOT_MODE)Cfg.CsmBootMode;
    }
    *WantTso   = (Cfg.CsmTsoEnable != 0u);
    *WantHwMmu = (Cfg.CsmHwMmuEnable != 0u);
    if (Cfg.CsmVcpuCount == 1u || Cfg.CsmVcpuCount == 2u || Cfg.CsmVcpuCount == 4u) {
      *ReqVcpus = (UINT32)Cfg.CsmVcpuCount;
    }
    if (Cfg.CsmRamMiB >= 256u && Cfg.CsmRamMiB <= 4096u) {
      *RamMiB = Cfg.CsmRamMiB;
    }
    CopyMem (IsoName, Cfg.CsmIsoName, 63u);
    IsoName[63] = '\0';
    if (Cfg.CsmBootDeviceOrder <= AURORA_CSM_BOOT_PXE) {
      *BootDeviceOrder = Cfg.CsmBootDeviceOrder;
    }
    *NicEnable   = (Cfg.CsmNicEnable != 0u);
    *PxeEnable   = (Cfg.CsmPxeEnable != 0u);
    *AudioEnable     = (Cfg.CsmAudioEnable != 0u);
    *UsbEnable       = (Cfg.CsmUsbEnable != 0u);
    *ExternalUsbBoot = (Cfg.ExternalUsbBoot != 0u);
    *FullHeightScale = (Cfg.CsmFullHeightScale != 0u);
  }
}

STATIC
VOID
UefiDrawCsmPostScreen (
  IN UEFI_CSM_HOST_CTX  *H,
  IN CONST CHAR8        *IsoLabel,
  IN UINT64             IsoBytes,
  IN UINT64             RamBytes,
  IN CSM_BOOT_MODE      BootMode,
  IN BOOLEAN            WantHwMmu,
  IN CONST CHAR8        *StatusLine2
  )
{
  AURORA_CSM_POST_INFO           Info;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Buf;
  CONST CHAR8                    *BoardTag = "AURORA";
  CONST CHAR8                    *ModelTag = "AppleSilicon";
  CONST CHAR8                    *ModeStr  = "Auto (BIOS/UEFI)";
  dt_node_t                      *Root;

  if (H == NULL || H->Gop == NULL || H->GopW < 640u || H->GopH < 400u) {
    return;
  }

  ZeroMem (&Info, sizeof (Info));
  Root = dt_get ("/");
  if (Root != NULL) {
    UINTN        Len = 0;
    CONST CHAR8  *T  = (CONST CHAR8 *)dt_node_prop (Root, "target-type", &Len);
    if (T != NULL && Len > 0 && T[0] != '\0') {
      BoardTag = T;
    }
    Len = 0;
    T   = (CONST CHAR8 *)dt_node_prop (Root, "model", &Len);
    if (T != NULL && Len > 0 && T[0] != '\0') {
      ModelTag = T;
    }
  }

  switch (BootMode) {
    case CSM_BOOT_LEGACY_BIOS: ModeStr = "Legacy BIOS (INT 13h)"; break;
    case CSM_BOOT_UEFI_X64:    ModeStr = "UEFI x64 (Class-2)";    break;
    case CSM_BOOT_UEFI_IA32:   ModeStr = "UEFI IA32 (Class-2)";   break;
    default:                   ModeStr = "Auto (BIOS/UEFI)";      break;
  }

  AsciiSPrint (Info.BoardLine, sizeof (Info.BoardLine), "%a-%a V6.0 2026", BoardTag, ModelTag);
  AsciiSPrint (Info.CpuLine, sizeof (Info.CpuLine), "APPLE SILICON x86-64 JIT (%u vCPU)", H->NumVcpus);
  AsciiSPrint (
    Info.HostBusLine,
    sizeof (Info.HostBusLine),
    ", Host Bus %a/%a",
    H->TsoActive ? "HW-TSO" : "DMB",
    WantHwMmu ? "EL1" : "SoftTLB"
    );
  Info.RamKiB = (UINT32)(RamBytes / 1024ULL);
  AsciiSPrint (Info.PrimaryMaster, sizeof (Info.PrimaryMaster), "%a",
               H->BootFromUsbHdd ? "USB BlockIo HDD" : "64MB Virtual SATA");
  AsciiSPrint (Info.PrimarySlave, sizeof (Info.PrimarySlave), "%a", ModeStr);
  if (IsoLabel != NULL && IsoLabel[0] != '\0') {
    if (IsoBytes >= (1024ULL * 1024ULL)) {
      AsciiSPrint (Info.SecondaryMaster, sizeof (Info.SecondaryMaster), "%a (%lu MiB)",
                   IsoLabel, IsoBytes / (1024ULL * 1024ULL));
    } else {
      AsciiSPrint (Info.SecondaryMaster, sizeof (Info.SecondaryMaster), "%a", IsoLabel);
    }
  } else {
    AsciiSPrint (Info.SecondaryMaster, sizeof (Info.SecondaryMaster), "Scanning...");
  }
  AsciiSPrint (
    Info.SecondarySlave,
    sizeof (Info.SecondarySlave),
    "%a + %a",
    H->TsoActive ? "HW-TSO" : "Soft-TSO",
    WantHwMmu ? "EL1 4K/2M MMU" : "SoftTLB"
    );
  AsciiSPrint (Info.StatusLine1, sizeof (Info.StatusLine1),
               "PCI Peripherals       : %a %a %a",
               H->CsmNicEnable ? (H->CsmPxeEnable ? "e1000/PXE" : "e1000") : "NIC-Off",
               H->CsmAudioEnable ? "HDA+SB16" : "Audio-Off",
               H->CsmUsbEnable ? "xHCI+UHCI" : "USB-Off");
  AsciiSPrint (Info.StatusLine2, sizeof (Info.StatusLine2), "%a",
               (StatusLine2 != NULL && StatusLine2[0] != '\0') ? StatusLine2 : "Initializing CSM Guest...");
  AsciiSPrint (Info.BiosIdLine, sizeof (Info.BiosIdLine), "2026-%a-i440FX-AURORA-CSM6-00", BoardTag);
  Info.PromptMode = 1u;

  Buf = AllocatePool ((UINTN)H->GopW * (UINTN)H->GopH * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (Buf == NULL) {
    return;
  }
  AuroraRenderCsmPostScreen ((unsigned int *)Buf, H->GopW, H->GopH, H->GopW, &Info);
  H->Gop->Blt (H->Gop, Buf, EfiBltBufferToVideo, 0, 0, 0, 0, H->GopW, H->GopH,
               (UINTN)H->GopW * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  FreePool (Buf);
}

// ---------------------------------------------------------------------------
// UEFI Application Entry Point
// ---------------------------------------------------------------------------
EFI_STATUS
EFIAPI
AuroraCsmEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UEFI_CSM_HOST_CTX      *H;
  CSM_MACHINE            *M;
  CSM_HOST_OPS           Ops;
  CSM_BOOT_MODE          BootMode;
  BOOLEAN                WantTso;
  BOOLEAN                WantHwMmu;
  UINT32                 ReqVcpus;
  UINT32                 ReqRamMiB;
  char                   IsoName[64];
  UINT64                 CpuCount = 1;
  EFI_PHYSICAL_ADDRESS   RamAddr = 0;
  EFI_PHYSICAL_ADDRESS   VramAddr = 0;
  EFI_PHYSICAL_ADDRESS   ScratchAddr = 0;
  UINT64                 RamBytes = 0;
  UINTN                  ScratchBytes = 16u * 1024u * 1024u;
  UINT32                 TryMiB[5];
  UINTN                  I;
  CSM_EXIT_REASON        ExitReason;

  (void)ImageHandle;
  (void)SystemTable;

  DEBUG ((DEBUG_ERROR, "\r\n=== AURORA CSM (x86/x86_64 Legacy BIOS + UEFI x64 Runtime) ===\r\n"));

  // UEFI Class-2/3 mutual exclusion: refuse to run unverified x86/x64 CSM code
  // whenever UEFI Secure Boot is Enforced (SecureBoot == 1).
  if (gRT != NULL) {
    UINT8       SbVal = 0;
    UINTN       SbSz  = sizeof (SbVal);
    EFI_STATUS  SbSt;

    SbSt = gRT->GetVariable (EFI_SECURE_BOOT_MODE_NAME, &gEfiGlobalVariableGuid, NULL, &SbSz, &SbVal);
    if (!EFI_ERROR (SbSt) && (SbSz == sizeof (SbVal)) && (SbVal == SECURE_BOOT_MODE_ENABLE)) {
      DEBUG ((
        DEBUG_ERROR,
        "[AURORA CSM] BLOCKED: UEFI Secure Boot is Enforced (SecureBoot=1). Switch Secure Boot to Audit/Disabled in AuroraBios to use CSM.\r\n"
        ));
      if (gST != NULL && gST->ConOut != NULL) {
        gST->ConOut->OutputString (
                       gST->ConOut,
                       L"Aurora CSM blocked: UEFI Secure Boot is Enforced. Disable Secure Boot in Aurora Setup.\r\n"
                       );
      }
      return EFI_SECURITY_VIOLATION;
    }
  }

  // Disarm the UEFI 5-minute BDS boot watchdog so interactive x86 OSes stay live indefinitely
  if (gBS != NULL) {
    gBS->SetWatchdogTimer (0, 0, 0, NULL);
  }

  H = AllocateZeroPool (sizeof (UEFI_CSM_HOST_CTX));
  M = AllocateZeroPool (sizeof (CSM_MACHINE));
  if (H == NULL || M == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  H->TimerFreq = GetPerformanceCounterProperties (NULL, NULL);
#if defined(__aarch64__) || defined(_M_ARM64)
  {
    UINT64  V0 = 0ULL, V1 = 0ULL;
    __asm__ volatile ("mrs %0, cntvct_el0" : "=r"(V0));
    if (gBS != NULL) {
      gBS->Stall (5);
    }
    __asm__ volatile ("mrs %0, cntvct_el0" : "=r"(V1));
    H->UseCntvct = (V1 > V0);
  }
#endif
  UefiInitWallClockBase (H);
  H->NumVcpus = 1u;

#if defined(__aarch64__) || defined(_M_ARM64)
  UINT64  SavedBspTpidrEl0 = 0ULL;
  __asm__ volatile ("mrs %0, tpidr_el0" : "=r" (SavedBspTpidrEl0));
  CsmSetVcpuId (0u);
#endif

  LoadCsmSettings (&BootMode, &WantTso, &WantHwMmu, &ReqVcpus, &ReqRamMiB, IsoName,
                   &H->CsmBootDeviceOrder, &H->CsmNicEnable, &H->CsmPxeEnable,
                   &H->CsmAudioEnable, &H->CsmUsbEnable, &H->ExternalUsbBoot,
                   &H->FullHeightScale);
  if (H->CsmNicEnable) {
    UefiInitHostSnp (H);
  }

  // 1. Query & prepare Aura EL2 (TSO + optional NV2 disarm + HvXfer + SMP discovery)
  if (QueryAuraCsmCaps (&H->AuraCaps, &CpuCount, &H->AuraXferBase)) {
    H->AuraHvcPresent = TRUE;
    DEBUG ((DEBUG_ERROR, "[CSM] Aura EL2 detected: caps=0x%lx cpus=%lu xfer=0x%lx\r\n",
            H->AuraCaps, CpuCount, H->AuraXferBase));
    PrepareAuraCsmEl2 (WantTso, TRUE, &H->AuraCaps);
    H->TsoActive = ((H->AuraCaps & AURORA_CSM_CTL_CAP_TSO_ACTIVE) != 0ULL);
    DEBUG ((DEBUG_ERROR, "[CSM] Aura EL2 prepared: TSO=%u NV2=%u\r\n",
            H->TsoActive ? 1u : 0u,
            (H->AuraCaps & AURORA_CSM_CTL_CAP_NV2_ARMED) ? 1u : 0u));

#if defined(__aarch64__) || defined(_M_ARM64)
    // Platform-agnostic Apple Silicon SMP discovery: enumerate live ADT CPUs via
    // AURORA_CSM_CTL_OP_ENUM_CPUS, preferring P-cores first, then E-cores!
    UINT32  MaxTargetVcpus = (ReqVcpus >= 1u && ReqVcpus <= CSM_MAX_VCPUS) ? ReqVcpus : CSM_MAX_VCPUS;
    if (CpuCount > 1ULL && MaxTargetVcpus > 1u) {
      UINT64  BspMpidr = 0ULL;
      UINT64  PCands[CSM_MAX_VCPUS];
      UINT64  ECands[CSM_MAX_VCPUS];
      UINT32  PCount = 0u;
      UINT32  ECount = 0u;

      __asm__ volatile ("mrs %0, mpidr_el1" : "=r" (BspMpidr));
      BspMpidr &= 0x000000FF00FFFFFFULL;
      for (UINT32 idx = 0u; idx < (UINT32)CpuCount && idx < 64u; idx++) {
        UINT64  Mpidr = 0ULL;
        UINT64  Meta  = 0ULL;
        if (!EnumAuraCsmCpu (idx, &Mpidr, &Meta)) {
          break;
        }
        if ((Meta & AURORA_CSM_CPU_META_ALIVE) == 0ULL) {
          continue;
        }
        if ((Mpidr & 0x000000FF00FFFFFFULL) == BspMpidr) {
          continue;
        }
        if ((Meta & AURORA_CSM_CPU_META_PCORE) != 0ULL) {
          if (PCount < CSM_MAX_VCPUS) PCands[PCount++] = Mpidr;
        } else {
          if (ECount < CSM_MAX_VCPUS) ECands[ECount++] = Mpidr;
        }
      }

      UINT32  TargetAps = 0u;
      for (UINT32 k = 0u; k < PCount && (1u + TargetAps) < MaxTargetVcpus; k++) {
        H->ApMpidrs[1u + TargetAps] = PCands[k];
        TargetAps++;
      }
      for (UINT32 k = 0u; k < ECount && (1u + TargetAps) < MaxTargetVcpus; k++) {
        H->ApMpidrs[1u + TargetAps] = ECands[k];
        TargetAps++;
      }
      if (TargetAps > 0u) {
        H->NumVcpus = 1u + TargetAps;
        DEBUG ((DEBUG_ERROR, "[CSM] SMP: discovered %u secondary cores (P=%u E=%u) -> %u vCPUs\r\n",
                TargetAps, PCount, ECount, H->NumVcpus));
      }
    }
#endif
  } else {
    DEBUG ((DEBUG_ERROR, "[CSM] Running architecture-agnostically (no Aura EL2 HVC)\r\n"));
  }

  // 2. Initialize UEFI GOP Display
  if (!EFI_ERROR (gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&H->Gop)) &&
      H->Gop != NULL && H->Gop->Mode != NULL && H->Gop->Mode->Info != NULL) {
    H->FbBase   = (UINT32 *)(UINTN)H->Gop->Mode->FrameBufferBase;
    H->GopW     = H->Gop->Mode->Info->HorizontalResolution;
    H->GopH     = H->Gop->Mode->Info->VerticalResolution;
    H->FbStride = H->Gop->Mode->Info->PixelsPerScanLine;
    H->FbIsRgb  = (H->Gop->Mode->Info->PixelFormat == PixelRedGreenBlueReserved8BitPerColor);
    if (H->Gop->Mode->Info->PixelFormat == PixelBitMask &&
        H->Gop->Mode->Info->PixelInformation.RedMask == 0x3FF00000u) {
      H->FbIs30Bit = TRUE;
    }
    // Clear panel to pure black and display retro Award-style Aurora CSM POST screen
    ZeroMem (H->FbBase, (UINTN)H->GopH * H->FbStride * sizeof (UINT32));
    UefiDrawCsmPostScreen (H, IsoName[0] ? IsoName : "Auto-Detect", 0ULL,
                           (UINT64)ReqRamMiB * 1024ULL * 1024ULL,
                           BootMode, WantHwMmu, "Detecting Boot ISO & Initializing Guest Memory...");
  }

  // 3. Initialize Input (Apple MTP DockChannel if present + UEFI SimplePointer)
  H->MtpReady = AuroraMtpHwInit (&H->Mtp);
  {
    EFI_HANDLE  *PtrHandles = NULL;
    UINTN       PtrN = 0;
    if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimplePointerProtocolGuid, NULL, &PtrN, &PtrHandles))) {
      for (I = 0; I < PtrN && H->PtrCount < 8u; I++) {
        EFI_SIMPLE_POINTER_PROTOCOL  *P = NULL;
        // Skip ConSplitter's virtual aggregate handle to avoid double-polling and 0x10000 scaling mismatch.
        if (PtrHandles[I] == gST->ConsoleInHandle) {
          continue;
        }
        if (!EFI_ERROR (gBS->HandleProtocol (PtrHandles[I], &gEfiSimplePointerProtocolGuid, (VOID **)&P)) && P != NULL) {
          P->Reset (P, FALSE);
          H->Ptrs[H->PtrCount++] = P;
        }
      }
      FreePool (PtrHandles);
    }
  }

  // 4. Discover & Open Boot ISO / USB / PXE + 16 MiB LRU Cache
  H->Iso.CacheBacking = AllocateZeroPool (ISO_CACHE_SLOTS * ISO_CACHE_BLOCK_SIZE);
  if (H->Iso.CacheBacking != NULL) {
    for (I = 0; I < ISO_CACHE_SLOTS; I++) {
      H->Iso.Cache[I].Data = H->Iso.CacheBacking + I * ISO_CACHE_BLOCK_SIZE;
    }
  }
  {
    BOOLEAN  CanPxe    = (H->CsmNicEnable && H->CsmPxeEnable && H->HostSnpReady);
    BOOLEAN  HaveLocal = FALSE;
    if (H->CsmBootDeviceOrder != AURORA_CSM_BOOT_PXE || !CanPxe) {
      HaveLocal = DiscoverAndOpenIso (H, IsoName, H->CsmBootDeviceOrder);
    }
    if (!HaveLocal) {
      if (CanPxe) {
        AsciiSPrint (H->Iso.Label, sizeof (H->Iso.Label), "PXE:Network (e1000)");
        DEBUG ((DEBUG_ERROR, "[CSM] Booting via wire-level PXE over host UEFI SNP\r\n"));
      } else {
        DEBUG ((DEBUG_ERROR, "[CSM] ERROR: No bootable .iso/USB/PXE source found\r\n"));
        Print (L"\r\n[AURORA CSM] No bootable .iso, USB drive, or PXE network link found!\r\n"
               L"Place an ISO in NVMe C:\\ISOs\\, USB/ESP, plug a USB drive, or connect USB-Ethernet for PXE.\r\n"
               L"Returning to UEFI Boot Manager in 3 seconds...\r\n");
        gBS->Stall (3000000);
        AuroraMtpHwYieldToConIn (&H->Mtp);
        return EFI_NOT_FOUND;
      }
    }
  }
  DEBUG ((DEBUG_ERROR, "[CSM] Mounted ISO: %a (%lu MiB, XferWin=0x%lx/%u)\r\n",
          H->Iso.Label, H->Iso.SizeBytes / (1024ULL * 1024ULL),
          H->Iso.XferWin, H->Iso.XferWinSize));

  // Pre-allocate Bare-Metal EL1 4 KiB HW MMU exception vector page near OrigVbar BEFORE large Guest RAM!
#if defined(__aarch64__) || defined(_M_ARM64)
  if (WantHwMmu) {
    UINT64  CurVbar = 0;
    __asm__ volatile ("mrs %0, vbar_el1" : "=r" (CurVbar));
    H->HwMmuVecPage    = UefiAllocJitNear (CurVbar, EFI_PAGE_SIZE);
    H->HwMmuArenaBytes = CsmHwMmuRequiredArenaBytes ();
  } else {
    DEBUG ((DEBUG_ERROR, "[CSM-HWMMU] Disabled by AuroraBios config -> using portable SoftTLB\r\n"));
  }
#endif

  // 5. Allocate 2 MiB-aligned Guest RAM (enables native ARM64 2 MiB L2 superpages in HW MMU!),
  // VRAM, Scratch & 64 MiB virtual SATA HDD
  EFI_PHYSICAL_ADDRESS  RamAllocAddr  = 0;
  UINT64                RamAllocBytes = 0;
  TryMiB[0] = ReqRamMiB;
  TryMiB[1] = 2048u;
  TryMiB[2] = 1024u;
  TryMiB[3] = 512u;
  TryMiB[4] = 256u;
  for (I = 0; I < 5u; I++) {
    UINT64  Want = (UINT64)TryMiB[I] * 1024ULL * 1024ULL;
    if (!EFI_ERROR (gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData,
                                        EFI_SIZE_TO_PAGES (Want + 0x200000ULL), &RamAllocAddr))) {
      RamAllocBytes = Want + 0x200000ULL;
      RamAddr       = (RamAllocAddr + 0x1FFFFFULL) & ~0x1FFFFFULL;
      RamBytes      = Want;
      break;
    }
    if (!EFI_ERROR (gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData,
                                        EFI_SIZE_TO_PAGES (Want), &RamAllocAddr))) {
      RamAllocBytes = Want;
      RamAddr       = RamAllocAddr;
      RamBytes      = Want;
      break;
    }
  }
  if (RamBytes == 0ULL ||
      EFI_ERROR (gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData,
                                     EFI_SIZE_TO_PAGES (CSM_GPA_LFB_SIZE), &VramAddr)) ||
      EFI_ERROR (gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData,
                                     EFI_SIZE_TO_PAGES (ScratchBytes), &ScratchAddr))) {
    DEBUG ((DEBUG_ERROR, "[CSM] ERROR: Failed to allocate guest RAM/VRAM\r\n"));
    AuroraMtpHwYieldToConIn (&H->Mtp);
    return EFI_OUT_OF_RESOURCES;
  }
  ZeroMem ((VOID *)(UINTN)RamAddr, (UINTN)RamBytes);
  ZeroMem ((VOID *)(UINTN)VramAddr, (UINTN)CSM_GPA_LFB_SIZE);
  ZeroMem ((VOID *)(UINTN)ScratchAddr, ScratchBytes);

  // Allocate 5 MiB cached shadow frame buffer for NEON dirty-row diffing
  {
    EFI_PHYSICAL_ADDRESS  SfAddr = 0;
    UINTN                 SfBytes = 1280u * 1024u * sizeof (UINT32);
    if (!EFI_ERROR (gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData,
                                        EFI_SIZE_TO_PAGES (SfBytes), &SfAddr))) {
      ZeroMem ((VOID *)(UINTN)SfAddr, SfBytes);
      H->LastFrame       = (UINT32 *)(UINTN)SfAddr;
      H->LastFramePixels = 1280u * 1024u;
      H->LastFrameValid  = FALSE;
    }
  }

  // Optional 64 MiB virtual SATA RAM disk so OS installers see an AHCI target disk
  {
    EFI_PHYSICAL_ADDRESS  HddAddr = 0;
    UINT64                HddSz   = 64ULL * 1024ULL * 1024ULL;
    if (!EFI_ERROR (gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData,
                                        EFI_SIZE_TO_PAGES (HddSz), &HddAddr))) {
      ZeroMem ((VOID *)(UINTN)HddAddr, (UINTN)HddSz);
      H->RamDiskHdd     = (UINT8 *)(UINTN)HddAddr;
      H->RamDiskHddSize = HddSz;
    }
  }

  // Pre-allocate AP stacks, RWX JIT caches, trampoline page, and boot blocks on BSP
#if defined(__aarch64__) || defined(_M_ARM64)
  if (H->NumVcpus > 1u) {
    BOOLEAN               ApAllocOk = TRUE;
    EFI_PHYSICAL_ADDRESS  BbAddr = 0;

    H->ApTrampolinePage = UefiAllocJitDirect (EFI_PAGE_SIZE);
    if (H->ApTrampolinePage == NULL ||
        EFI_ERROR (gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData, 1u, &BbAddr))) {
      ApAllocOk = FALSE;
    } else {
      CopyMem (H->ApTrampolinePage, mUefiApTrampolineCode, sizeof (mUefiApTrampolineCode));
      WriteBackDataCacheRange (H->ApTrampolinePage, sizeof (mUefiApTrampolineCode));
      InvalidateInstructionCacheRange (H->ApTrampolinePage, sizeof (mUefiApTrampolineCode));
      H->ApBootBlocks = (UEFI_AP_BOOT_BLOCK *)(UINTN)BbAddr;
      ZeroMem (H->ApBootBlocks, EFI_PAGE_SIZE);
    }

    for (UINT32 v = 1u; v < H->NumVcpus && ApAllocOk; v++) {
      if (EFI_ERROR (gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData,
                                         EFI_SIZE_TO_PAGES (UEFI_AP_STACK_SIZE), &H->ApStackBase[v]))) {
        ApAllocOk = FALSE;
        break;
      }
      ZeroMem ((VOID *)(UINTN)H->ApStackBase[v], UEFI_AP_STACK_SIZE);
      H->ApJitBuf[v] = UefiAllocJitDirect (UEFI_AP_JIT_CACHE_SIZE);
      if (H->ApJitBuf[v] == NULL) {
        ApAllocOk = FALSE;
        break;
      }
    }

    if (!ApAllocOk) {
      DEBUG ((DEBUG_ERROR, "[CSM] SMP: AP resource allocation failed; falling back to 1 vCPU\r\n"));
      H->NumVcpus = 1u;
    }
  }

  // Allocate per-vCPU 4 KiB-aligned Hardware MMU shadow page table + ExTable arenas
  if (H->HwMmuVecPage != NULL && H->HwMmuArenaBytes > 0u) {
    BOOLEAN  ArenaOk = TRUE;
    for (UINT32 v = 0u; v < H->NumVcpus; v++) {
      EFI_PHYSICAL_ADDRESS  ArenaPa = 0;
      if (EFI_ERROR (gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData,
                                         EFI_SIZE_TO_PAGES (H->HwMmuArenaBytes), &ArenaPa))) {
        ArenaOk = FALSE;
        break;
      }
      H->HwMmuArena[v] = (VOID *)(UINTN)ArenaPa;
    }
    if (!ArenaOk) {
      for (UINT32 v = 0u; v < CSM_MAX_VCPUS; v++) {
        if (H->HwMmuArena[v] != NULL) {
          gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)H->HwMmuArena[v],
                          EFI_SIZE_TO_PAGES (H->HwMmuArenaBytes));
          H->HwMmuArena[v] = NULL;
        }
      }
    }
  }
#endif

  // 6. Wire CSM_HOST_OPS and Boot x86/x86_64 Guest!
  ZeroMem (&Ops, sizeof (Ops));
  Ops.Ctx             = H;
  Ops.GetDiskSize     = UefiGetDiskSize;
  Ops.ReadDisk        = UefiReadDisk;
  Ops.WriteDisk       = UefiWriteDisk;
  Ops.PresentFb       = UefiPresentFb;
  Ops.PollInput       = UefiPollInput;
  Ops.SerialOut       = UefiSerialOut;
  Ops.SerialIn        = UefiSerialIn;
  Ops.GetTicksNs      = UefiGetTicksNs;
  Ops.GetWallClock    = UefiGetWallClock;
  Ops.SetTso          = UefiSetTso;
  Ops.QueryTso        = UefiQueryTso;
  Ops.Log             = UefiLog;
  Ops.AllocJit        = UefiAllocJit;
  Ops.FreeJit         = UefiFreeJit;
  Ops.FlushICache     = UefiFlushICache;
  Ops.JitWriteProtect = UefiJitWriteProtect;
  Ops.BspService      = UefiBspService;
  Ops.NumVcpus        = H->NumVcpus;
  Ops.BootDeviceOrder = H->CsmBootDeviceOrder;
  Ops.DisableNic      = H->CsmNicEnable ? 0u : 1u;
  Ops.DisablePxe      = H->CsmPxeEnable ? 0u : 1u;
  Ops.DisableAudio    = H->CsmAudioEnable ? 0u : 1u;
  Ops.DisableUsb      = H->CsmUsbEnable ? 0u : 1u;
  if (H->CsmNicEnable && H->HostSnpReady) {
    Ops.Net.Ctx        = H;
    Ops.Net.NetTx      = UefiNetTx;
    Ops.Net.NetRx      = UefiNetRx;
    Ops.Net.NetLinkUp  = UefiNetLinkUp;
    Ops.Net.NetGetMac  = UefiNetGetMac;
    Ops.Net.GetTicksNs = UefiGetTicksNs;
  }
  Ops.HwMmuVecPage    = H->HwMmuVecPage;
  Ops.HwMmuArenaBytes = H->HwMmuArenaBytes;
  for (UINT32 v = 0u; v < H->NumVcpus; v++) {
    Ops.HwMmuArena[v] = H->HwMmuArena[v];
  }

  if (!CsmMachineInit (M, &Ops, (CSM_U8 *)(UINTN)RamAddr, RamBytes,
                       (CSM_U8 *)(UINTN)VramAddr, (CSM_U8 *)(UINTN)ScratchAddr,
                       ScratchBytes, BootMode, WantTso, TRUE)) {
    DEBUG ((DEBUG_ERROR, "[CSM] ERROR: CsmMachineInit failed for %a\r\n", H->Iso.Label));
    AuroraMtpHwYieldToConIn (&H->Mtp);
    return EFI_LOAD_ERROR;
  }

  DEBUG ((DEBUG_ERROR, "[CSM] Starting x86/x86_64 guest: Mode=%u vCPUs=%u RAM=%luMiB@0x%lx VRAM=0x%lx TSO=%u JIT=%u Scale=%a\r\n",
          (UINT32)M->ActiveBootMode, M->NumVcpus, RamBytes / (1024ULL * 1024ULL),
          (UINT64)RamAddr, (UINT64)VramAddr,
          M->TsoActive ? 1u : 0u, M->JitEnabled ? 1u : 0u,
          H->FullHeightScale ? "AspectFit" : "Centered"));

  // Refresh Award-style Aurora CSM POST screen with final live ISO, RAM, MMU & SMP status
  {
    CHAR8  BootMsg[80];
    AsciiSPrint (BootMsg, sizeof (BootMsg), "Booting El Torito ISO : %a ...", H->Iso.Label);
    UefiDrawCsmPostScreen (H, H->Iso.Label, H->Iso.SizeBytes, RamBytes,
                           M->ActiveBootMode, M->HwMmuEnabled, BootMsg);
  }

  // Platform-agnostic guard of unused GCD MMIO windows (Stage-1 AF=0 / EFI_MEMORY_RP)
  // while CSM runs, preventing Apple P-core DMP speculative prefetching of 64-bit
  // guest data values from hitting unpopulated MMIO/PCIe fabric and raising an L2C
  // access-fault SError. Restored cleanly on CSM exit.
  {
    EFI_CPU_ARCH_PROTOCOL  *CpuArch = NULL;
    struct {
      EFI_PHYSICAL_ADDRESS  Base;
      UINT64                Length;
      UINT64                OrigAttr;
    } Guarded[32];
    UINT32  GuardedCount = 0;

    if (!EFI_ERROR (gBS->LocateProtocol (&gEfiCpuArchProtocolGuid, NULL, (VOID **)&CpuArch)) &&
        CpuArch != NULL && gDS != NULL) {
      UINTN                            DescCount = 0;
      EFI_GCD_MEMORY_SPACE_DESCRIPTOR  *DescMap  = NULL;
      if (!EFI_ERROR (gDS->GetMemorySpaceMap (&DescCount, &DescMap)) && DescMap != NULL) {
        for (UINTN i = 0; i < DescCount && GuardedCount < 32u; i++) {
          if (DescMap[i].GcdMemoryType != EfiGcdMemoryTypeMemoryMappedIo) {
            continue;
          }
          UINT64  Base = DescMap[i].BaseAddress;
          UINT64  Len  = DescMap[i].Length;
          if (Len == 0ULL) {
            continue;
          }
          // Never guard the active HvXfer doorbell or M6 Carrier Input Mailbox windows
          if (H->Iso.XferBase != 0ULL &&
              H->Iso.XferBase >= Base && H->Iso.XferBase < Base + Len) {
            continue;
          }
          if (H->Mtp.UseCarrierMailbox && H->Mtp.MailboxBase != 0ULL &&
              H->Mtp.MailboxBase >= Base && H->Mtp.MailboxBase < Base + Len) {
            continue;
          }
          // Guard unused high SoC/GPU/PCIe/ECAM MMIO windows (>= 0x4C0000000) and
          // standalone display/media coprocessor windows in [0x280000000..0x380000000).
          // Core boot I/O (UART, AIC, MTP, USB, ANS) remains accessible on BSP.
          BOOLEAN  ShouldGuard = (Base >= 0x4C0000000ULL) ||
                                 (Base >= 0x280000000ULL && (Base + Len) <= 0x380000000ULL);
          if (!ShouldGuard) {
            continue;
          }
          if (!EFI_ERROR (CpuArch->SetMemoryAttributes (
                                     CpuArch, Base, Len,
                                     EFI_MEMORY_UC | EFI_MEMORY_RP | EFI_MEMORY_XP))) {
            Guarded[GuardedCount].Base     = Base;
            Guarded[GuardedCount].Length   = Len;
            Guarded[GuardedCount].OrigAttr = (DescMap[i].Attributes & ~EFI_MEMORY_RP) | EFI_MEMORY_UC | EFI_MEMORY_XP;
            GuardedCount++;
          }
        }
        FreePool (DescMap);
        if (GuardedCount > 0u) {
          DEBUG ((DEBUG_ERROR, "[CSM] Guarded %u unused GCD MMIO region(s) on BSP (Stage-1 AF=0)\r\n", GuardedCount));
        }
      }

#if defined(__aarch64__) || defined(_M_ARM64)
      // On Apple SoC families whose platform MMIO windows are mapped directly in
      // TTBR0_EL1 without GCD descriptors (e.g. T6031/T6030/T6032/T602X/T810X),
      // walk live Stage-1 TTBR0_EL1 Device mappings directly and guard unused high
      // GPU/PCIe/media MMIO windows (>= 0x400000000, or >= 0x4C0000000 when a USB
      // BlockIo HDD is active) while preserving all active boot/input/Xfer/SNP MMIO.
      if (GuardedCount == 0u) {
        UEFI_TTBR0_DEV_RANGE  DevRanges[32];
        UINT32                DevCount = UefiCollectTtbr0DeviceRanges (DevRanges, 32u);
        UINT64                MinGuardBase = (H->UsbHddBlk != NULL) ? 0x4C0000000ULL : 0x400000000ULL;

        for (UINT32 d = 0; d < DevCount && GuardedCount < 32u; d++) {
          UINT64  RBase = DevRanges[d].Base;
          UINT64  REnd  = RBase + DevRanges[d].Length;
          if (REnd <= MinGuardBase) {
            continue;
          }
          UINT64  GBase = (RBase < MinGuardBase) ? MinGuardBase : RBase;
          UINT64  GLen  = REnd - GBase;
          // Only guard coarse (>= 256 MiB) unused GPU/PCIe/media windows so small
          // active USB-DRD / DWC3 controller windows (e.g. 32 MiB) stay accessible.
          if (GLen < 0x10000000ULL) {
            continue;
          }
          // Never guard active HvXfer, MTP DockChannel, M6 Carrier Mailbox, or active SNP PCIe
          if (H->Iso.XferBase != 0ULL && H->Iso.XferBase >= GBase && H->Iso.XferBase < REnd) {
            continue;
          }
          if (H->MtpReady) {
            if ((H->Mtp.IrqBase >= GBase && H->Mtp.IrqBase < REnd) ||
                (H->Mtp.CfgBase >= GBase && H->Mtp.CfgBase < REnd) ||
                (H->Mtp.DataBase >= GBase && H->Mtp.DataBase < REnd) ||
                (H->Mtp.UseCarrierMailbox && H->Mtp.MailboxBase >= GBase && H->Mtp.MailboxBase < REnd)) {
              continue;
            }
          }
          if (H->HostSnpReady && GBase < 0x600000000ULL && REnd > 0x580000000ULL) {
            continue;
          }
          if (!EFI_ERROR (CpuArch->SetMemoryAttributes (
                                     CpuArch, GBase, GLen,
                                     EFI_MEMORY_UC | EFI_MEMORY_RP | EFI_MEMORY_XP))) {
            Guarded[GuardedCount].Base     = GBase;
            Guarded[GuardedCount].Length   = GLen;
            Guarded[GuardedCount].OrigAttr = EFI_MEMORY_UC | EFI_MEMORY_XP;
            DEBUG ((DEBUG_ERROR, "[CSM] Guarded Stage-1 MMIO [0x%lx..0x%lx) on BSP (AF=0)\r\n", GBase, REnd));
            GuardedCount++;
          }
        }
        if (GuardedCount > 0u) {
          DEBUG ((DEBUG_ERROR, "[CSM] Guarded %u unused Stage-1 TTBR0 MMIO region(s) on BSP (AF=0)\r\n", GuardedCount));
        }
      }
#endif
    }

    H->Machine = M;
    __atomic_store_n (&M->Running, CSM_TRUE, __ATOMIC_RELEASE);

#if defined(__aarch64__) || defined(_M_ARM64)
    // Enable ARMv8.4 PSTATE.DIT=1 on BSP (disables Apple Silicon M3+ P-core DMP
    // hardware speculative dereferencing of 64-bit guest data values across ALL
    // identity-mapped MMIO windows on TTBR0_EL1 without touching UEFI peripheral
    // mappings). Restored cleanly on CSM exit.
    UINT64   SavedBspDit = 0;
    BOOLEAN  BspDitSet   = FALSE;
    {
      UINT64  Pfr0 = 0;
      __asm__ volatile ("mrs %0, id_aa64pfr0_el1" : "=r" (Pfr0));
      if (((Pfr0 >> 48) & 0xFULL) != 0ULL) {
        UINT64  NewDit;
        UINT64  ReadBack = 0;
        __asm__ volatile ("mrs %0, S3_3_C4_C2_5" : "=r" (SavedBspDit));
        NewDit = SavedBspDit | (1ULL << 24);
        __asm__ volatile ("msr S3_3_C4_C2_5, %0\n\tisb" : : "r" (NewDit));
        __asm__ volatile ("mrs %0, S3_3_C4_C2_5" : "=r" (ReadBack));
        BspDitSet = TRUE;
        DEBUG ((DEBUG_ERROR, "[CSM] Hardware PSTATE.DIT=%u active on BSP (Apple Silicon DMP disabled)\r\n",
                (UINT32)((ReadBack >> 24) & 1ULL)));
      }
    }
#endif

#if defined(__aarch64__) || defined(_M_ARM64)
    // Launch secondary P-cores via standard ARM PSCI CPU_ON (0xC4000003)
    if (M->NumVcpus > 1u && H->ApTrampolinePage != NULL && H->ApBootBlocks != NULL) {
      UINT64  MairEl1 = 0, TcrEl1 = 0, Ttbr0El1 = 0, Ttbr1El1 = 0;
      UINT64  SctlrEl1 = 0, CpacrEl1 = 0, VbarEl1 = 0;

      __asm__ volatile (
        "mrs %0, mair_el1\n\t"
        "mrs %1, tcr_el1\n\t"
        "mrs %2, ttbr0_el1\n\t"
        "mrs %3, ttbr1_el1\n\t"
        "mrs %4, sctlr_el1\n\t"
        "mrs %5, cpacr_el1\n\t"
        "mrs %6, vbar_el1\n\t"
        : "=r" (MairEl1), "=r" (TcrEl1), "=r" (Ttbr0El1), "=r" (Ttbr1El1),
          "=r" (SctlrEl1), "=r" (CpacrEl1), "=r" (VbarEl1)
      );

      // Boot APs with original UEFI EL1 TCR/TTBR1/VBAR (EPD1=1) so each AP arms its own HW MMU cleanly
      UINT64  ApBootTcrEl1   = M->HwMmuEnabled ? M->HwMmuOrigTcrEl1   : TcrEl1;
      UINT64  ApBootTtbr1El1 = M->HwMmuEnabled ? M->HwMmuOrigTtbr1El1 : Ttbr1El1;
      UINT64  ApBootVbarEl1  = M->HwMmuEnabled ? M->HwMmuOrigVbarEl1  : VbarEl1;

      // Build DRAM-only Stage-1 TTBR0 for secondary APs (zero Device/MMIO mapped!)
      UINT64  ApTtbr0El1 = UefiBuildApDramOnlyTtbr0 (H, Ttbr0El1, ApBootTcrEl1, MairEl1);
      DEBUG ((DEBUG_ERROR, "[CSM] SMP: AP DRAM-only TTBR0 0x%lx -> 0x%lx (%u cloned tables, zero MMIO)\r\n",
              Ttbr0El1, ApTtbr0El1, H->ApPtPageCount));

      for (UINT32 v = 1u; v < M->NumVcpus; v++) {
        UEFI_AP_BOOT_BLOCK  *Blk = &H->ApBootBlocks[v];
        Blk->MairEl1  = MairEl1;
        Blk->TcrEl1   = ApBootTcrEl1;
        Blk->Ttbr0El1 = ApTtbr0El1;
        Blk->Ttbr1El1 = ApBootTtbr1El1;
        Blk->SctlrEl1 = SctlrEl1;
        Blk->CpacrEl1 = CpacrEl1;
        Blk->VbarEl1  = ApBootVbarEl1;
        Blk->StackTop = ((UINT64)H->ApStackBase[v] + UEFI_AP_STACK_SIZE) & ~0xFULL;
        Blk->CEntry   = (UINT64)(UINTN)&UefiApCEntry;
        Blk->Machine  = (UINT64)(UINTN)M;
        Blk->VcpuId   = (UINT64)v;
        WriteBackDataCacheRange (Blk, sizeof (*Blk));

        INT64  PsciRet = PsciCpuOn (H->ApMpidrs[v], (UINT64)(UINTN)H->ApTrampolinePage, (UINT64)(UINTN)Blk);
        if (PsciRet == 0) {
          CSM_AP_VCPU  *Ap = CsmGetApVcpu (M, v);
          UINT64       DeadNs = UefiNowNs (H) + 500000000ULL; // 500 ms startup timeout
          while (Ap != NULL && __atomic_load_n (&Ap->HostOnline, __ATOMIC_ACQUIRE) == 0u &&
                 UefiNowNs (H) < DeadNs) {
            __asm__ volatile ("yield");
          }
          if (Ap != NULL && __atomic_load_n (&Ap->HostOnline, __ATOMIC_ACQUIRE) != 0u) {
            H->LaunchedAps++;
            DEBUG ((DEBUG_ERROR, "[CSM] SMP: vCPU%u online on MPIDR=0x%lx (JIT ready)\r\n", v, H->ApMpidrs[v]));
          } else {
            DEBUG ((DEBUG_ERROR, "[CSM] SMP: vCPU%u timed out waiting for HostOnline (MPIDR=0x%lx)\r\n", v, H->ApMpidrs[v]));
          }
        } else {
          DEBUG ((DEBUG_ERROR, "[CSM] SMP: PSCI CPU_ON failed for vCPU%u MPIDR=0x%lx (ret=%ld)\r\n",
                  v, H->ApMpidrs[v], PsciRet));
        }
      }
    }
#endif

    ExitReason = CsmMachineRun (M);
    CsmVgaPresentIfDirty (M);

    // Ensure all AP cores have stopped and parked via PSCI CPU_OFF before freeing memory
    if (H->LaunchedAps > 0u) {
      UINT64  WaitDead = UefiNowNs (H) + 2000000000ULL;
      for (UINT32 v = 1u; v < M->NumVcpus; v++) {
        CSM_AP_VCPU  *Ap = CsmGetApVcpu (M, v);
        while (Ap != NULL && __atomic_load_n (&Ap->HostOnline, __ATOMIC_ACQUIRE) != 0u &&
               UefiNowNs (H) < WaitDead) {
#if defined(__aarch64__) || defined(_M_ARM64)
          __asm__ volatile ("yield");
#endif
        }
      }
      gBS->Stall (5000); // Allow APs to finish PSCI CPU_OFF SMC cleanly
    }

#if defined(__aarch64__) || defined(_M_ARM64)
    if (BspDitSet) {
      __asm__ volatile ("msr S3_3_C4_C2_5, %0\n\tisb" : : "r" (SavedBspDit));
    }
#endif

    if (CpuArch != NULL) {
      for (UINT32 g = 0; g < GuardedCount; g++) {
        CpuArch->SetMemoryAttributes (CpuArch, Guarded[g].Base, Guarded[g].Length, Guarded[g].OrigAttr);
      }
    }
  }

  DEBUG ((DEBUG_ERROR, "[CSM] Guest exited: Reason=%u Insns=%lu (Total=%lu) RIP=0x%lx\r\n",
          (UINT32)ExitReason, M->Cpu.InsnCount, CsmTotalInsnCount (M), M->Cpu.Rip));

  CsmMachineDestroy (M);
  if (H->MtpReady) {
    AuroraMtpHwYieldToConIn (&H->Mtp);
  }

  // Free AP stacks, JIT caches, boot blocks, and trampoline
  for (UINT32 v = 1u; v < CSM_MAX_VCPUS; v++) {
    if (H->ApJitBuf[v] != NULL) {
      gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)H->ApJitBuf[v], EFI_SIZE_TO_PAGES (UEFI_AP_JIT_CACHE_SIZE));
    }
    if (H->ApStackBase[v] != 0ULL) {
      gBS->FreePages (H->ApStackBase[v], EFI_SIZE_TO_PAGES (UEFI_AP_STACK_SIZE));
    }
  }
  if (H->ApBootBlocks != NULL) {
    gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)H->ApBootBlocks, 1u);
  }
  if (H->ApTrampolinePage != NULL) {
    gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)H->ApTrampolinePage, 1u);
  }
  for (UINT32 v = 0u; v < CSM_MAX_VCPUS; v++) {
    if (H->HwMmuArena[v] != NULL && H->HwMmuArenaBytes > 0u) {
      gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)H->HwMmuArena[v],
                      EFI_SIZE_TO_PAGES (H->HwMmuArenaBytes));
    }
  }
  if (H->HwMmuVecPage != NULL) {
    gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)H->HwMmuVecPage, 1u);
  }
  for (UINT32 p = 0; p < H->ApPtPageCount; p++) {
    gBS->FreePages (H->ApPtPages[p], H->ApPtPageCounts[p]);
  }
#if defined(__aarch64__) || defined(_M_ARM64)
  __asm__ volatile ("msr tpidr_el0, %0\n\tisb" : : "r" (SavedBspTpidrEl0));
#endif

  // Clean up ISO & memory
  if (H->Iso.Kind == ISO_SRC_UEFI_FILE && H->Iso.File != NULL) {
    H->Iso.File->Close (H->Iso.File);
  } else if (H->Iso.Kind == ISO_SRC_NTFS_STREAM && H->Iso.NtfsStream != NULL) {
    AuroraNtfsStreamClose (H->Iso.NtfsStream);
    if (H->Iso.NtfsCtx.Bounce != NULL) FreePool (H->Iso.NtfsCtx.Bounce);
  } else if (H->Iso.Kind == ISO_SRC_HV_XFER) {
    MmioWrite32 ((UINTN)(H->Iso.XferBase + AURORA_XFER_REG_TAG), H->Iso.XferStreamTag);
    MmioWrite32 ((UINTN)(H->Iso.XferBase + AURORA_XFER_REG_CMD), AURORA_XFER_CMD_CLOSE);
  }
  if (H->Iso.CacheBacking != NULL) FreePool (H->Iso.CacheBacking);
  if (H->UsbHddBounce != NULL) FreePool (H->UsbHddBounce);
  if (H->LastFrame != NULL) {
    gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)H->LastFrame,
                    EFI_SIZE_TO_PAGES ((UINTN)H->LastFramePixels * sizeof (UINT32)));
  }
  if (H->RamDiskHdd != NULL) gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)H->RamDiskHdd, EFI_SIZE_TO_PAGES (H->RamDiskHddSize));
  gBS->FreePages (RamAllocAddr, EFI_SIZE_TO_PAGES (RamAllocBytes));
  gBS->FreePages (VramAddr, EFI_SIZE_TO_PAGES (CSM_GPA_LFB_SIZE));
  gBS->FreePages (ScratchAddr, EFI_SIZE_TO_PAGES (ScratchBytes));
  FreePool (M);
  FreePool (H);

  if (ExitReason == CSM_EXIT_REBOOT) {
    gRT->ResetSystem (EfiResetWarm, EFI_SUCCESS, 0, NULL);
  }
  return EFI_SUCCESS;
}
