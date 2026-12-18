/** @file
  Aurora Silicon UEFI Setup - UEFI Application Entry Point.

  Provides a mouse, trackpad, and keyboard interactive UEFI Setup for Apple M5
  (J813 / T8142) with zero-lag dirty-rect double-buffered GOP rendering,
  native Apple MTP DockChannel keyboard + multitouch trackpad input, live
  FPWM0 keyboard backlight control, interactive UEFI Boot Manager, and
  dual-backed persistent configuration (UEFI NVRAM + NVMe ESP).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <PiDxe.h>
#include <UefiSecureBoot.h>
#include <Guid/AuthenticatedVariableFormat.h>
#include <Guid/GlobalVariable.h>
#include <Guid/FileInfo.h>
#include <Guid/ImageAuthentication.h>
#include <IndustryStandard/AuraSecBootHandoff.h>
#include <Library/AppleDTLib.h>
#include <Library/ArmHvcLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/CpuLib.h>
#include <Library/DebugLib.h>
#include <Library/DebugPrintErrorLevelLib.h>
#include <Library/DevicePathLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/HobLib.h>
#include <Library/MemoryAllocationLib.h>
#include <IndustryStandard/AuraJ813GpuPool.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include <Library/SecureBootKeyStoreLib.h>
#include <Library/SecureBootVariableLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/AbsolutePointer.h>
#include <Protocol/AppleEspNvram.h>
#include <Protocol/ApplePlatformPhysicalPresence.h>
#include <Protocol/BlockIo.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/PciIo.h>
#include <Protocol/PxeBaseCode.h>
#include <IndustryStandard/Pci.h>
#include <IndustryStandard/PciExpress40.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/SimpleNetwork.h>
#include <Protocol/SimplePointer.h>
#include <Protocol/SimpleTextInEx.h>
#include <Protocol/UsbIo.h>

#include <AuroraCsmCtl.h>
#include "AuroraBiosConfig.h"
#include "AuroraMtpInput.h"

STATIC EFI_GUID  mAuroraBiosConfigGuid = AURORA_BIOS_CONFIG_GUID_INIT;
STATIC EFI_GUID  mAuroraCsmFileGuid    = AURORA_CSM_FILE_GUID_INIT;
STATIC EFI_GUID  mSimpleNetworkGuid    = EFI_SIMPLE_NETWORK_PROTOCOL_GUID;
STATIC EFI_GUID  mPxeBaseCodeGuid      = EFI_PXE_BASE_CODE_PROTOCOL_GUID;

typedef struct {
  BOOLEAN                   InUse;
  BOOLEAN                   IsNvram;
  BOOLEAN                   IsPxe;
  UINT16                    OptionNumber;
  EFI_HANDLE                FsHandle;
  EFI_HANDLE                NetHandle;
  EFI_DEVICE_PATH_PROTOCOL  *DevicePath;
} AURORA_HOST_BOOT_TARGET;

typedef struct {
  EFI_GRAPHICS_OUTPUT_PROTOCOL       *Gop;
  UINT32                             *SceneBuf;     // Logical Width * Height (0x00RRGGBB, no cursor)
  UINT32                             *FbBase;       // Direct GOP linear framebuffer pointer
  UINTN                              FbStride;      // Physical PixelsPerScanLine
  BOOLEAN                            FbIs30Bit;     // TRUE for Apple 10-bit X2R10G10B10 panel
  UINT32                             LogRowBuf[2048];
  UINT32                             PhysRowBuf[4096];

  // Independent zero-lag cursor tracking
  BOOLEAN                            CurDrawn;
  INT32                              DrawnCurX;
  INT32                              DrawnCurY;

  EFI_SIMPLE_POINTER_PROTOCOL        **SimplePtrs;
  UINTN                              SimplePtrCount;
  EFI_ABSOLUTE_POINTER_PROTOCOL      **AbsPtrs;
  UINTN                              AbsPtrCount;
  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  **TextInEx;
  UINTN                              TextInExCount;

  EFI_BOOT_MANAGER_LOAD_OPTION       *BootOptions;
  UINTN                              BootOptionCount;
  AURORA_HOST_BOOT_TARGET            BootTargets[AURORA_BIOS_MAX_BOOT_ENTRIES];
  UINT32                             BootTargetCount;
  UINT16                             HiddenAppOptions[AURORA_BIOS_MAX_BOOT_ENTRIES];
  UINT32                             HiddenAppOptionCount;
  BOOLEAN                            ConfigPersistedFound;

  AURORA_MTP_CONTEXT                 Mtp;
  AURORA_KBL_CONTEXT                 Kbl;
  AURORA_BIOS_STATE                  State;
} AURORA_BIOS_HOST;

STATIC
UINT32
BiosNowMs (
  VOID
  )
{
  return (UINT32)(GetTimeInNanoSecond (GetPerformanceCounter ()) / 1000000ULL);
}

// ---------------------------------------------------------------------------
// ASCII Conversion Helper
// ---------------------------------------------------------------------------
STATIC
VOID
UnicodeToAsciiSafe (
  OUT char          *Dst,
  IN  UINTN         DstSize,
  IN  CONST CHAR16  *Src
  )
{
  UINTN  I = 0;

  if (Dst == NULL || DstSize == 0) {
    return;
  }
  if (Src != NULL) {
    while (I + 1 < DstSize && Src[I] != L'\0') {
      CHAR16  C = Src[I];
      Dst[I] = (C >= 0x20 && C <= 0x7E) ? (char)C : '?';
      I++;
    }
  }
  Dst[I] = '\0';
}

// ---------------------------------------------------------------------------
// ESP (\EFI\Aurora\bios.cfg) + UEFI Runtime Variable Persistence
// ---------------------------------------------------------------------------
STATIC
EFI_STATUS
LoadConfigFromEsp (
  OUT AURORA_BIOS_CONFIG  *Cfg,
  OUT BOOLEAN             *EspWritable
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       I;

  *EspWritable = FALSE;
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleFileSystemProtocolGuid,
                  NULL,
                  &Count,
                  &Handles
                  );
  if (EFI_ERROR (Status) || Count == 0) {
    return EFI_NOT_FOUND;
  }

  Status = EFI_NOT_FOUND;
  for (I = 0; I < Count; I++) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs   = NULL;
    EFI_FILE_PROTOCOL                *Root = NULL;
    EFI_FILE_PROTOCOL                *File = NULL;
    AURORA_BIOS_CONFIG               Tmp;
    UINTN                            ReadSize;

    if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs)) || Fs == NULL) {
      continue;
    }
    if (EFI_ERROR (Fs->OpenVolume (Fs, &Root)) || Root == NULL) {
      continue;
    }

    {
      EFI_FILE_PROTOCOL  *EfiDir = NULL;
      if (!EFI_ERROR (Root->Open (Root, &EfiDir, L"\\EFI", EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0)) && EfiDir != NULL) {
        *EspWritable = TRUE;
        EfiDir->Close (EfiDir);
      }
    }

    if (!EFI_ERROR (Root->Open (Root, &File, AURORA_BIOS_CONFIG_ESP_PATH, EFI_FILE_MODE_READ, 0)) && File != NULL) {
      ReadSize = sizeof (Tmp);
      ZeroMem (&Tmp, sizeof (Tmp));
      if (!EFI_ERROR (File->Read (File, &ReadSize, &Tmp)) &&
          ((ReadSize == sizeof (Tmp)) || AuroraBiosConfigMigrateV8InPlace (&Tmp, ReadSize, AuroraBiosCrc32)) &&
          AuroraBiosConfigValidate (&Tmp)) {
        CopyMem (Cfg, &Tmp, sizeof (Tmp));
        Status = EFI_SUCCESS;
      }
      File->Close (File);
    }

    Root->Close (Root);
    if (!EFI_ERROR (Status)) {
      break;
    }
  }

  FreePool (Handles);
  return Status;
}

STATIC
EFI_STATUS
SaveConfigToEsp (
  IN CONST AURORA_BIOS_CONFIG  *Cfg
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       I;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleFileSystemProtocolGuid,
                  NULL,
                  &Count,
                  &Handles
                  );
  if (EFI_ERROR (Status) || Count == 0) {
    return EFI_NOT_FOUND;
  }

  Status = EFI_NOT_FOUND;
  for (I = 0; I < Count; I++) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs     = NULL;
    EFI_FILE_PROTOCOL                *Root   = NULL;
    EFI_FILE_PROTOCOL                *EfiDir = NULL;
    EFI_FILE_PROTOCOL                *AurDir = NULL;
    EFI_FILE_PROTOCOL                *File   = NULL;
    UINTN                            WriteSize;

    if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs)) || Fs == NULL) {
      continue;
    }
    if (EFI_ERROR (Fs->OpenVolume (Fs, &Root)) || Root == NULL) {
      continue;
    }
    if (EFI_ERROR (Root->Open (Root, &EfiDir, L"\\EFI", EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0)) || EfiDir == NULL) {
      Root->Close (Root);
      continue;
    }
    EfiDir->Close (EfiDir);

    if (!EFI_ERROR (Root->Open (
                            Root,
                            &AurDir,
                            L"\\EFI\\Aurora",
                            EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                            EFI_FILE_DIRECTORY
                            )) && AurDir != NULL) {
      AurDir->Close (AurDir);
    }

    Status = Root->Open (
                     Root,
                     &File,
                     AURORA_BIOS_CONFIG_ESP_PATH,
                     EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                     0
                     );
    if (!EFI_ERROR (Status) && File != NULL) {
      WriteSize = sizeof (*Cfg);
      Status = File->Write (File, &WriteSize, (VOID *)Cfg);
      if (Status == EFI_SUCCESS && WriteSize != sizeof (*Cfg)) {
        Status = EFI_DEVICE_ERROR;
      }
      if (Status == EFI_SUCCESS) {
        Status = File->Flush (File);
      }
      File->Close (File);
    }
    Root->Close (Root);
    if (Status == EFI_SUCCESS) {
      break;
    }
  }

  FreePool (Handles);
  return Status;
}

STATIC
VOID
LoadBiosConfig (
  IN OUT AURORA_BIOS_HOST  *Host
  )
{
  AURORA_BIOS_CONFIG  Loaded;
  UINTN               VarSize     = sizeof (Loaded);
  EFI_STATUS          Status;
  BOOLEAN             EspWritable = FALSE;

  AuroraBiosConfigSetDefaults (&Host->State.Config);

  Host->ConfigPersistedFound = FALSE;
  Status = LoadConfigFromEsp (&Loaded, &EspWritable);
  Host->State.Info.EspWritable = EspWritable;
  if (!EFI_ERROR (Status)) {
    CopyMem (&Host->State.Config, &Loaded, sizeof (Loaded));
    Host->State.Info.EspConfigFound = TRUE;
    Host->ConfigPersistedFound      = TRUE;
  } else {
    Status = gRT->GetVariable (
                    AURORA_BIOS_CONFIG_VAR_NAME,
                    &mAuroraBiosConfigGuid,
                    NULL,
                    &VarSize,
                    &Loaded
                    );
    if (!EFI_ERROR (Status) &&
        ((VarSize == sizeof (Loaded)) || AuroraBiosConfigMigrateV8InPlace (&Loaded, VarSize, AuroraBiosCrc32)) &&
        AuroraBiosConfigValidate (&Loaded)) {
      CopyMem (&Host->State.Config, &Loaded, sizeof (Loaded));
      Host->ConfigPersistedFound = TRUE;
    }
  }

  SetDebugPrintErrorLevel (AuroraBiosDebugLevelToMask (Host->State.Config.SerialDebugLevel));
  CopyMem (&Host->State.SavedConfig, &Host->State.Config, sizeof (AURORA_BIOS_CONFIG));
}

STATIC
VOID
CommitBootOrderVariable (
  IN AURORA_BIOS_HOST  *Host
  )
{
  UINT16  Order[AURORA_BIOS_MAX_BOOT_ENTRIES * 2];
  UINTN   Count      = Host->State.BootEntryCount;
  UINTN   NvramCount = 0;
  UINTN   I;

  if (Count == 0 || !Host->State.BootOrderDirty) {
    return;
  }
  if (Count > AURORA_BIOS_MAX_BOOT_ENTRIES) {
    Count = AURORA_BIOS_MAX_BOOT_ENTRIES;
  }
  for (I = 0; I < Count; I++) {
    if (Host->State.BootEntries[I].OptionNumber != AURORA_BOOT_OPT_DYNAMIC) {
      Order[NvramCount++] = Host->State.BootEntries[I].OptionNumber;
    }
  }
  // Preserve filtered hidden/application boot entries (e.g., AuroraBios) at tail of BootOrder.
  for (I = 0; I < Host->HiddenAppOptionCount && NvramCount < ARRAY_SIZE (Order); I++) {
    Order[NvramCount++] = Host->HiddenAppOptions[I];
  }
  if (NvramCount > 0) {
    gRT->SetVariable (
           EFI_BOOT_ORDER_VARIABLE_NAME,
           &gEfiGlobalVariableGuid,
           EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS | EFI_VARIABLE_NON_VOLATILE,
           NvramCount * sizeof (UINT16),
           Order
           );
  }
  Host->State.BootOrderDirty = FALSE;
}

STATIC
VOID
ReconnectGraphicsConsoleScale (
  IN OUT AURORA_BIOS_HOST  *Host
  )
{
  EFI_HANDLE  *GopHandles = NULL;
  UINTN       GopCount    = 0;
  UINTN       Idx;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiGraphicsOutputProtocolGuid, NULL, &GopCount, &GopHandles)) ||
      GopHandles == NULL)
  {
    return;
  }

  for (Idx = 0; Idx < GopCount; Idx++) {
    (VOID)gBS->DisconnectController (GopHandles[Idx], NULL, NULL);
    (VOID)gBS->ConnectController (GopHandles[Idx], NULL, NULL, TRUE);
  }

  FreePool (GopHandles);
  if (gST->ConOut != NULL) {
    gST->ConOut->EnableCursor (gST->ConOut, FALSE);
  }
  Host->State.FullRedrawNeeded = TRUE;
}

STATIC
VOID
ScanUsbHidOnDemand (
  IN OUT AURORA_BIOS_HOST  *Host
  );

STATIC
VOID
SaveBiosConfig (
  IN OUT AURORA_BIOS_HOST  *Host
  )
{
  EFI_STATUS  EspSt;
  UINT8       PrevScale      = Host->State.SavedConfig.ConsoleScaleMode;
  UINT8       PrevUsbAuto    = Host->State.SavedConfig.UsbHidAutoConnect;
  UINT16      UefiTimeoutSec;

  if (Host->State.BootOrderDirty) {
    AuroraBiosSyncPreferredArmBoot (&Host->State);
  }
  Host->State.Config.EnterBiosOnce = 0;
  AuroraBiosConfigFinalize (&Host->State.Config);

  gRT->SetVariable (
         AURORA_BIOS_CONFIG_VAR_NAME,
         &mAuroraBiosConfigGuid,
         EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS | EFI_VARIABLE_NON_VOLATILE,
         sizeof (AURORA_BIOS_CONFIG),
         &Host->State.Config
         );

  // Sync UEFI Timeout variable with FastBoot / BootTimeoutSec
  UefiTimeoutSec = (Host->State.Config.FastBoot != 0u) ? 0u : (UINT16)Host->State.Config.BootTimeoutSec;
  (VOID)gRT->SetVariable (
               EFI_TIME_OUT_VARIABLE_NAME,
               &gEfiGlobalVariableGuid,
               EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS | EFI_VARIABLE_NON_VOLATILE,
               sizeof (UefiTimeoutSec),
               &UefiTimeoutSec
               );

  // Apply SerialDebugLevel and dynamic PCIe Resizable BAR PCD live across DXE
  SetDebugPrintErrorLevel (AuroraBiosDebugLevelToMask (Host->State.Config.SerialDebugLevel));
  (VOID)PcdSetBoolS (PcdPcieResizableBarSupport, Host->State.Config.PcieResizableBar != 0u);

  EspSt = SaveConfigToEsp (&Host->State.Config);
  Host->State.Info.EspWritable = !EFI_ERROR (EspSt);
  if (!EFI_ERROR (EspSt)) {
    Host->State.Info.EspConfigFound = TRUE;
  }
  Host->ConfigPersistedFound = TRUE;
  DEBUG ((
    DEBUG_ERROR,
    "[AURORA SETUP] Saved config v%u: Theme=%u ReBAR=%u TbtIommu=%u Virt=%u ArmOrder=%u ArmPath=%a CsmOrder=%u Scale=%u Dbg=%u Pool=%u Scanout=%u Perf=%u Fast=%u Splash=%u UsbBoot=%u EspSt=%r\r\n",
    Host->State.Config.Version,
    Host->State.Config.UiTheme,
    Host->State.Config.PcieResizableBar,
    Host->State.Config.TbtIommuMode,
    Host->State.Config.VirtualizationEnable,
    Host->State.Config.ArmBootDeviceOrder,
    Host->State.Config.ArmPreferredBootPath[0] != '\0' ? Host->State.Config.ArmPreferredBootPath : "<auto>",
    Host->State.Config.CsmBootDeviceOrder,
    Host->State.Config.ConsoleScaleMode,
    Host->State.Config.SerialDebugLevel,
    Host->State.Config.GpuLocalPoolEnable,
    Host->State.Config.DirectScanout,
    Host->State.Config.PerformanceProfile,
    Host->State.Config.FastBoot,
    Host->State.Config.BootSplashLogo,
    Host->State.Config.ExternalUsbBoot,
    EspSt
    ));
  CommitBootOrderVariable (Host);
  {
    APPLE_ESP_NVRAM_PROTOCOL  *EspNvram = NULL;
    if (!EFI_ERROR (gBS->LocateProtocol (&gAppleEspNvramProtocolGuid, NULL, (VOID **)&EspNvram)) &&
        (EspNvram != NULL) &&
        (EspNvram->Flush != NULL))
    {
      (VOID)EspNvram->Flush (EspNvram, NULL);
    }
  }
  if (Host->State.Config.ConsoleScaleMode != PrevScale) {
    ReconnectGraphicsConsoleScale (Host);
  }
  if (Host->State.Config.UsbHidAutoConnect != 0u && PrevUsbAuto == 0u) {
    ScanUsbHidOnDemand (Host);
  }
  CopyMem (&Host->State.SavedConfig, &Host->State.Config, sizeof (AURORA_BIOS_CONFIG));
}

// ---------------------------------------------------------------------------
// Hardware & Input Protocol Discovery
// ---------------------------------------------------------------------------
STATIC
VOID
FreeInputProtocols (
  IN OUT AURORA_BIOS_HOST  *Host
  )
{
  if (Host->SimplePtrs != NULL) { FreePool (Host->SimplePtrs); Host->SimplePtrs = NULL; }
  if (Host->AbsPtrs != NULL)    { FreePool (Host->AbsPtrs);    Host->AbsPtrs    = NULL; }
  if (Host->TextInEx != NULL)   { FreePool (Host->TextInEx);   Host->TextInEx   = NULL; }
  Host->SimplePtrCount = 0;
  Host->AbsPtrCount    = 0;
  Host->TextInExCount  = 0;
}

STATIC
VOID
DiscoverInputProtocols (
  IN OUT AURORA_BIOS_HOST  *Host
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       I;

  FreeInputProtocols (Host);

  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimplePointerProtocolGuid, NULL, &Count, &Handles)) && Count > 0) {
    Host->SimplePtrs = AllocateZeroPool (Count * sizeof (EFI_SIMPLE_POINTER_PROTOCOL *));
    if (Host->SimplePtrs != NULL) {
      for (I = 0; I < Count; I++) {
        EFI_SIMPLE_POINTER_PROTOCOL  *Ptr = NULL;
        // Skip ConSplitter's virtual aggregate handle so physical pointers are not double-polled.
        if (Handles[I] == gST->ConsoleInHandle) {
          continue;
        }
        if (!EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiSimplePointerProtocolGuid, (VOID **)&Ptr)) && Ptr != NULL) {
          Ptr->Reset (Ptr, FALSE);
          Host->SimplePtrs[Host->SimplePtrCount++] = Ptr;
        }
      }
    }
    FreePool (Handles);
    Handles = NULL;
  }

  Count = 0;
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiAbsolutePointerProtocolGuid, NULL, &Count, &Handles)) && Count > 0) {
    Host->AbsPtrs = AllocateZeroPool (Count * sizeof (EFI_ABSOLUTE_POINTER_PROTOCOL *));
    if (Host->AbsPtrs != NULL) {
      for (I = 0; I < Count; I++) {
        EFI_ABSOLUTE_POINTER_PROTOCOL  *Ptr = NULL;
        if (!EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiAbsolutePointerProtocolGuid, (VOID **)&Ptr)) && Ptr != NULL) {
          Ptr->Reset (Ptr, FALSE);
          Host->AbsPtrs[Host->AbsPtrCount++] = Ptr;
        }
      }
    }
    FreePool (Handles);
    Handles = NULL;
  }

  Count = 0;
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleTextInputExProtocolGuid, NULL, &Count, &Handles)) && Count > 0) {
    Host->TextInEx = AllocateZeroPool (Count * sizeof (EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *));
    if (Host->TextInEx != NULL) {
      for (I = 0; I < Count; I++) {
        EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *In = NULL;
        if (!EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiSimpleTextInputExProtocolGuid, (VOID **)&In)) && In != NULL) {
          Host->TextInEx[Host->TextInExCount++] = In;
        }
      }
    }
    FreePool (Handles);
  }

  Host->State.Info.SimplePointerCount = (UINT32)Host->SimplePtrCount;
  Host->State.Info.AbsPointerCount    = (UINT32)Host->AbsPtrCount;
  Host->State.Info.KeyboardCount      = (UINT32)(Host->TextInExCount > 0 ? Host->TextInExCount : 1);
}

STATIC
VOID
ConnectStoragePartitions (
  VOID
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       I;

  // Connect raw NVMe/disk BlockIo handles so DiskIoDxe -> PartitionDxe -> Fat.efi
  // publish all GPT logical partitions (FAT ESP + Windows NTFS C:) before we
  // read \EFI\Aurora\bios.cfg or \Windows\System32\drivers\tpmtfw.bin.
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles)) && Count > 0) {
    for (I = 0; I < Count; I++) {
      gBS->ConnectController (Handles[I], NULL, NULL, TRUE);
    }
    FreePool (Handles);
  }
}

STATIC
VOID
ScanUsbHidOnDemand (
  IN OUT AURORA_BIOS_HOST  *Host
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       I;

  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiUsbIoProtocolGuid, NULL, &Count, &Handles)) && Count > 0) {
    for (I = 0; I < Count; I++) {
      gBS->ConnectController (Handles[I], NULL, NULL, TRUE);
    }
    FreePool (Handles);
  }

  DiscoverInputProtocols (Host);
}

// J804 G0 GPU handoff contract constants (matches Include/J804GpuHandoff.h)
#define AURORA_J804_GPU_ADT_PROP       "aura,windows-gpu-v1"
#define AURORA_J804_GPU_ADT_PROP_SIZE  16u
#define AURORA_J804_GPU_HANDOFF_SIZE   0x4000ULL
#define AURORA_J804_GPU_HANDOFF_MAGIC  0x31484741u
#define AURORA_J804_GPU_HO_POOL_SIZE   0x58u

STATIC
UINT64
ReadTotalRamMiB (
  VOID
  )
{
  CONST struct boot_args  *BootArgs = (CONST struct boot_args *)(UINTN)FixedPcdGet64 (PcdBootArgsPointer);
  UINT64                  Bytes     = 0;

  if (BootArgs != NULL) {
    if (BootArgs->version == 2) {
      switch (BootArgs->revision) {
        case 1: Bytes = BootArgs->rv1.mem_size_actual; break;
        case 2: Bytes = BootArgs->rv2.mem_size_actual; break;
        case 3: Bytes = BootArgs->rv3.mem_size_actual; break;
        default: break;
      }
    }
    if (Bytes < (256ULL * 1024ULL * 1024ULL)) {
      Bytes = BootArgs->mem_size;
    }
  }
  if (Bytes < (256ULL * 1024ULL * 1024ULL)) {
    Bytes = PcdGet64 (PcdSystemMemorySize);
  }
  return Bytes / (1024ULL * 1024ULL);
}

STATIC
VOID
ProbeJ804GpuPool (
  OUT BOOLEAN  *OutActive,
  OUT UINT32   *OutPoolMiB
  )
{
  dt_node_t                        *Chosen;
  CONST UINT8                      *Prop;
  UINTN                           PropLen = 0;
  UINT64                           Ipa;
  UINT64                           Size;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Desc;

  *OutActive  = FALSE;
  *OutPoolMiB = 0;

  Chosen = dt_get ("/chosen");
  if (Chosen == NULL) {
    return;
  }
  Prop = (CONST UINT8 *)dt_node_prop (Chosen, AURORA_J804_GPU_ADT_PROP, &PropLen);
  if (Prop == NULL || PropLen != AURORA_J804_GPU_ADT_PROP_SIZE) {
    return;
  }

  Ipa  = ReadUnaligned64 ((CONST UINT64 *)(Prop + 0));
  Size = ReadUnaligned64 ((CONST UINT64 *)(Prop + 8));
  if (Ipa == 0 || Size != AURORA_J804_GPU_HANDOFF_SIZE) {
    return;
  }

  *OutActive = TRUE;
  if (gDS != NULL &&
      !EFI_ERROR (gDS->GetMemorySpaceDescriptor (Ipa, &Desc)) &&
      Desc.GcdMemoryType != EfiGcdMemoryTypeNonExistent) {
    CONST volatile UINT32  *Hdr   = (CONST volatile UINT32 *)(UINTN)Ipa;
    UINT32                 Magic  = Hdr[0];
    if (Magic == AURORA_J804_GPU_HANDOFF_MAGIC) {
      UINT64  PoolBytes = (UINT64)Hdr[AURORA_J804_GPU_HO_POOL_SIZE / 4] |
                          ((UINT64)Hdr[(AURORA_J804_GPU_HO_POOL_SIZE / 4) + 1] << 32);
      if (PoolBytes >= (1024ULL * 1024ULL) && PoolBytes <= (32ULL * 1024ULL * 1024ULL * 1024ULL)) {
        *OutPoolMiB = (UINT32)(PoolBytes / (1024ULL * 1024ULL));
      }
    }
  }
}

STATIC
VOID
FreeBootTargets (
  IN OUT AURORA_BIOS_HOST  *Host
  )
{
  UINT32  I;

  for (I = 0; I < AURORA_BIOS_MAX_BOOT_ENTRIES; I++) {
    if (Host->BootTargets[I].DevicePath != NULL) {
      FreePool (Host->BootTargets[I].DevicePath);
      Host->BootTargets[I].DevicePath = NULL;
    }
  }
  ZeroMem (Host->BootTargets, sizeof (Host->BootTargets));
  Host->BootTargetCount = 0;
}

STATIC
CHAR8
AsciiLowerChar (
  IN CHAR8  C
  )
{
  return (C >= 'A' && C <= 'Z') ? (CHAR8)(C + ('a' - 'A')) : C;
}

STATIC
BOOLEAN
PathsEqualCaseInsensitive (
  IN CONST CHAR8  *A,
  IN CONST CHAR8  *B
  )
{
  if (A == NULL || B == NULL) {
    return FALSE;
  }
  while (*A == '\\' || *A == '/') A++;
  while (*B == '\\' || *B == '/') B++;
  while (*A != '\0' && *B != '\0') {
    CHAR8  Ca = (*A == '/') ? '\\' : AsciiLowerChar (*A);
    CHAR8  Cb = (*B == '/') ? '\\' : AsciiLowerChar (*B);
    if (Ca != Cb) {
      return FALSE;
    }
    A++;
    B++;
  }
  return (*A == '\0' && *B == '\0');
}

STATIC
BOOLEAN
AsciiContainsInsensitive (
  IN CONST CHAR8  *Haystack,
  IN CONST CHAR8  *Needle
  )
{
  UINTN  I;
  UINTN  J;

  if (Haystack == NULL || Needle == NULL || Needle[0] == '\0') {
    return FALSE;
  }
  for (I = 0; Haystack[I] != '\0'; I++) {
    for (J = 0; Needle[J] != '\0' && Haystack[I + J] != '\0'; J++) {
      if (AsciiLowerChar (Haystack[I + J]) != AsciiLowerChar (Needle[J])) {
        break;
      }
    }
    if (Needle[J] == '\0') {
      return TRUE;
    }
  }
  return FALSE;
}

STATIC
BOOLEAN
IsDevicePathUsb (
  IN CONST EFI_DEVICE_PATH_PROTOCOL  *Dp
  )
{
  CONST EFI_DEVICE_PATH_PROTOCOL  *Node = Dp;

  if (Node == NULL) {
    return FALSE;
  }
  while (!IsDevicePathEnd (Node)) {
    if (DevicePathType (Node) == MESSAGING_DEVICE_PATH &&
        (DevicePathSubType (Node) == MSG_USB_DP ||
         DevicePathSubType (Node) == MSG_USB_WWID_DP ||
         DevicePathSubType (Node) == MSG_USB_CLASS_DP)) {
      return TRUE;
    }
    Node = NextDevicePathNode (Node);
  }
  return FALSE;
}

STATIC
BOOLEAN
IsDevicePathNetwork (
  IN CONST EFI_DEVICE_PATH_PROTOCOL  *Dp
  )
{
  CONST EFI_DEVICE_PATH_PROTOCOL  *Node = Dp;

  if (Node == NULL) {
    return FALSE;
  }
  while (!IsDevicePathEnd (Node)) {
    if (DevicePathType (Node) == MESSAGING_DEVICE_PATH &&
        (DevicePathSubType (Node) == MSG_IPv4_DP ||
         DevicePathSubType (Node) == MSG_IPv6_DP ||
         DevicePathSubType (Node) == MSG_MAC_ADDR_DP ||
         DevicePathSubType (Node) == MSG_URI_DP)) {
      return TRUE;
    }
    Node = NextDevicePathNode (Node);
  }
  return FALSE;
}

STATIC
BOOLEAN
IsHandleRemovableUsb (
  IN EFI_HANDLE  Handle
  )
{
  EFI_BLOCK_IO_PROTOCOL  *Blk = NULL;

  if (!EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiBlockIoProtocolGuid, (VOID **)&Blk)) &&
      Blk != NULL && Blk->Media != NULL && Blk->Media->RemovableMedia) {
    return TRUE;
  }
  return IsDevicePathUsb (DevicePathFromHandle (Handle));
}

STATIC
VOID
ClassifyBootDevicePath (
  IN  EFI_DEVICE_PATH_PROTOCOL  *Dp,
  IN  CONST CHAR8               *Desc,
  OUT UINT8                     *OutMediaKind,
  OUT BOOLEAN                   *OutIsRemovable,
  OUT BOOLEAN                   *OutIsShell,
  OUT CHAR8                     *OutLoaderPath,
  IN  UINTN                     OutLoaderSize
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Node;
  UINT8                     Kind       = AURORA_MEDIA_OTHER;
  BOOLEAN                   Removable  = FALSE;
  BOOLEAN                   IsShell    = FALSE;

  OutLoaderPath[0] = '\0';

  if (Dp != NULL) {
    for (Node = Dp; !IsDevicePathEnd (Node); Node = NextDevicePathNode (Node)) {
      UINT8  Type    = DevicePathType (Node);
      UINT8  SubType = DevicePathSubType (Node);

      if (Type == MEDIA_DEVICE_PATH && SubType == MEDIA_FILEPATH_DP) {
        UINTN         NodeLen = DevicePathNodeLength (Node);
        UINTN         MaxCh;
        UINTN         Pos     = 0;
        UINTN         OutIdx  = 0;
        CONST UINT8   *Raw    = ((CONST UINT8 *)Node) + SIZE_OF_FILEPATH_DEVICE_PATH;

        if (NodeLen > SIZE_OF_FILEPATH_DEVICE_PATH && OutLoaderSize > 2u) {
          MaxCh = (NodeLen - SIZE_OF_FILEPATH_DEVICE_PATH) / sizeof (CHAR16);
          for (Pos = 0; Pos < MaxCh && OutIdx + 1u < OutLoaderSize; Pos++) {
            CHAR16  Ch = ReadUnaligned16 ((CONST UINT16 *)(Raw + Pos * sizeof (CHAR16)));
            if (Ch == L'\0') {
              break;
            }
            if (Ch == L'/') {
              Ch = L'\\';
            }
            if (OutIdx == 0 && Ch != L'\\') {
              OutLoaderPath[OutIdx++] = '\\';
              if (OutIdx + 1u >= OutLoaderSize) {
                break;
              }
            }
            OutLoaderPath[OutIdx++] = (Ch >= 0x20 && Ch <= 0x7E) ? (CHAR8)Ch : '?';
          }
          OutLoaderPath[OutIdx] = '\0';
        }
      } else if (Type == MEDIA_DEVICE_PATH && SubType == MEDIA_PIWG_FW_FILE_DP) {
        EFI_GUID  *FvGuid = EfiGetNameGuidFromFwVolDevicePathNode ((MEDIA_FW_VOL_FILEPATH_DEVICE_PATH *)Node);
        if (FvGuid != NULL) {
          if (CompareGuid (FvGuid, PcdGetPtr (PcdShellFile))) {
            IsShell = TRUE;
            Kind    = AURORA_MEDIA_SHELL;
          } else if (CompareGuid (FvGuid, &mAuroraCsmFileGuid)) {
            Kind = AURORA_MEDIA_CSM;
          }
        }
      } else if (Type == MESSAGING_DEVICE_PATH) {
        if (SubType == MSG_USB_DP || SubType == MSG_USB_WWID_DP || SubType == MSG_USB_CLASS_DP) {
          Removable = TRUE;
          Kind      = AURORA_MEDIA_USB;
        } else if (SubType == MSG_IPv4_DP || SubType == MSG_IPv6_DP || SubType == MSG_MAC_ADDR_DP || SubType == MSG_URI_DP) {
          Kind = AURORA_MEDIA_PXE;
        } else if ((SubType == MSG_NVME_NAMESPACE_DP || SubType == MSG_SATA_DP) && Kind == AURORA_MEDIA_OTHER) {
          Kind = AURORA_MEDIA_NVME;
        }
      }
    }

    if (Kind == AURORA_MEDIA_OTHER || Kind == AURORA_MEDIA_NVME) {
      EFI_DEVICE_PATH_PROTOCOL  *Probe     = Dp;
      EFI_HANDLE                BlkHandle  = NULL;
      if (!EFI_ERROR (gBS->LocateDevicePath (&gEfiBlockIoProtocolGuid, &Probe, &BlkHandle)) && BlkHandle != NULL) {
        if (IsHandleRemovableUsb (BlkHandle)) {
          Removable = TRUE;
          Kind      = AURORA_MEDIA_USB;
        } else if (Kind == AURORA_MEDIA_OTHER) {
          Kind = AURORA_MEDIA_NVME;
        }
      }
    }
  }

  if (Kind == AURORA_MEDIA_OTHER && Desc != NULL) {
    if (AsciiContainsInsensitive (Desc, "shell")) {
      IsShell = TRUE;
      Kind    = AURORA_MEDIA_SHELL;
    } else if (AsciiContainsInsensitive (Desc, "csm")) {
      Kind = AURORA_MEDIA_CSM;
    } else if (AsciiContainsInsensitive (Desc, "pxe") ||
               AsciiContainsInsensitive (Desc, "network") ||
               AsciiContainsInsensitive (Desc, "http")) {
      Kind = AURORA_MEDIA_PXE;
    } else if (AsciiContainsInsensitive (Desc, "usb")) {
      Removable = TRUE;
      Kind      = AURORA_MEDIA_USB;
    } else if (OutLoaderPath[0] != '\0' ||
               AsciiContainsInsensitive (Desc, "windows") ||
               AsciiContainsInsensitive (Desc, "ubuntu") ||
               AsciiContainsInsensitive (Desc, "fedora") ||
               AsciiContainsInsensitive (Desc, "debian") ||
               AsciiContainsInsensitive (Desc, "linux") ||
               AsciiContainsInsensitive (Desc, "nvme") ||
               AsciiContainsInsensitive (Desc, "efi")) {
      Kind = AURORA_MEDIA_NVME;
    }
  }

  *OutMediaKind   = Kind;
  *OutIsRemovable = Removable;
  *OutIsShell     = IsShell;
}

typedef struct {
  CONST CHAR16  *Path16;
  CONST CHAR8   *Path8;
  CONST CHAR8   *LabelInternal;
  CONST CHAR8   *LabelRemovable;
} AURORA_ARM_LOADER_SPEC;

STATIC CONST AURORA_ARM_LOADER_SPEC  mAuroraArmLoaders[] = {
  { L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi", "\\EFI\\Microsoft\\Boot\\bootmgfw.efi", "Windows Boot Manager (ARM64)",  "Windows USB Boot Manager (ARM64)" },
  { L"\\EFI\\ubuntu\\grubaa64.efi",          "\\EFI\\ubuntu\\grubaa64.efi",          "Ubuntu Linux (ARM64)",          "Ubuntu Linux USB (ARM64)" },
  { L"\\EFI\\fedora\\grubaa64.efi",          "\\EFI\\fedora\\grubaa64.efi",          "Fedora Linux (ARM64)",          "Fedora Linux USB (ARM64)" },
  { L"\\EFI\\debian\\grubaa64.efi",          "\\EFI\\debian\\grubaa64.efi",          "Debian Linux (ARM64)",          "Debian Linux USB (ARM64)" },
  { L"\\EFI\\arch\\grubaa64.efi",            "\\EFI\\arch\\grubaa64.efi",            "Arch Linux (ARM64)",            "Arch Linux USB (ARM64)" },
  { L"\\EFI\\alpine\\grubaa64.efi",          "\\EFI\\alpine\\grubaa64.efi",          "Alpine Linux (ARM64)",          "Alpine Linux USB (ARM64)" },
  { L"\\EFI\\opensuse\\grubaa64.efi",        "\\EFI\\opensuse\\grubaa64.efi",        "openSUSE Linux (ARM64)",        "openSUSE Linux USB (ARM64)" },
  { L"\\EFI\\BOOT\\BOOTAA64.EFI",            "\\EFI\\BOOT\\BOOTAA64.EFI",            "Fallback ARM64 EFI Loader",     "Removable USB UEFI OS (ARM64)" }
};

STATIC
INT32
FindMatchingBootEntry (
  IN AURORA_BIOS_HOST  *Host,
  IN CONST CHAR8       *LoaderPath,
  IN BOOLEAN           IsRemovable,
  IN EFI_HANDLE        FsHandle
  )
{
  UINT32  I;

  for (I = 0; I < Host->State.BootEntryCount; I++) {
    AURORA_BOOT_ENTRY        *Ent = &Host->State.BootEntries[I];
    AURORA_HOST_BOOT_TARGET  *Tgt = &Host->BootTargets[Ent->HostSlot];

    if (Ent->LoaderPath[0] != '\0' && PathsEqualCaseInsensitive (Ent->LoaderPath, LoaderPath)) {
      if (Ent->IsRemovable == IsRemovable || (Tgt->FsHandle != NULL && Tgt->FsHandle == FsHandle)) {
        return (INT32)I;
      }
    }
    if (Ent->LoaderPath[0] == '\0' &&
        Ent->IsRemovable == IsRemovable &&
        PathsEqualCaseInsensitive (LoaderPath, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi") &&
        AsciiContainsInsensitive (Ent->Description, "windows boot manager")) {
      return (INT32)I;
    }
  }
  return -1;
}

STATIC
VOID
PromoteBootEntryToTop (
  IN OUT AURORA_BIOS_STATE  *State,
  IN     UINT32             Idx
  )
{
  AURORA_BOOT_ENTRY  Saved;
  UINT32             K;

  if (Idx == 0 || Idx >= State->BootEntryCount) {
    return;
  }
  CopyMem (&Saved, &State->BootEntries[Idx], sizeof (Saved));
  for (K = Idx; K > 0; K--) {
    CopyMem (&State->BootEntries[K], &State->BootEntries[K - 1u], sizeof (Saved));
  }
  CopyMem (&State->BootEntries[0], &Saved, sizeof (Saved));
}

STATIC
VOID
DiscoverArm64SimpleFsAndPxeBootEntries (
  IN OUT AURORA_BIOS_HOST  *Host
  )
{
  EFI_HANDLE  *FsHandles = NULL;
  UINTN       FsCount    = 0;
  UINTN       FsIdx;
  BOOLEAN     HasPxe     = FALSE;
  UINT32      I;

  // 1. Scan all SimpleFileSystem volumes (internal NVMe + removable USB) for native ARM64 EFI loaders
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &FsCount, &FsHandles)) &&
      FsHandles != NULL) {
    for (FsIdx = 0; FsIdx < FsCount && Host->State.BootEntryCount < AURORA_BIOS_MAX_BOOT_ENTRIES; FsIdx++) {
      EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Sfs         = NULL;
      EFI_FILE_PROTOCOL                *Root        = NULL;
      BOOLEAN                          IsRemovable  = IsHandleRemovableUsb (FsHandles[FsIdx]);
      UINTN                            LIdx;

      if (EFI_ERROR (gBS->HandleProtocol (FsHandles[FsIdx], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Sfs)) ||
          Sfs == NULL || EFI_ERROR (Sfs->OpenVolume (Sfs, &Root)) || Root == NULL) {
        continue;
      }

      for (LIdx = 0; LIdx < ARRAY_SIZE (mAuroraArmLoaders) && Host->State.BootEntryCount < AURORA_BIOS_MAX_BOOT_ENTRIES; LIdx++) {
        EFI_FILE_PROTOCOL  *File = NULL;
        UINT8              Mz[2];
        UINTN              ReadSz = sizeof (Mz);
        INT32              DupIdx;

        if (EFI_ERROR (Root->Open (Root, &File, (CHAR16 *)mAuroraArmLoaders[LIdx].Path16, EFI_FILE_MODE_READ, 0)) ||
            File == NULL) {
          continue;
        }
        ZeroMem (Mz, sizeof (Mz));
        if (EFI_ERROR (File->Read (File, &ReadSz, Mz)) || ReadSz < 2u || Mz[0] != 'M' || Mz[1] != 'Z') {
          File->Close (File);
          continue;
        }
        File->Close (File);

        DupIdx = FindMatchingBootEntry (Host, mAuroraArmLoaders[LIdx].Path8, IsRemovable, FsHandles[FsIdx]);
        if (DupIdx >= 0) {
          AURORA_BOOT_ENTRY        *Ex  = &Host->State.BootEntries[DupIdx];
          AURORA_HOST_BOOT_TARGET  *Tgt = &Host->BootTargets[Ex->HostSlot];
          if (Ex->LoaderPath[0] == '\0') {
            AsciiStrCpyS (Ex->LoaderPath, sizeof (Ex->LoaderPath), mAuroraArmLoaders[LIdx].Path8);
          }
          if (Ex->MediaKind == AURORA_MEDIA_OTHER) {
            Ex->MediaKind   = IsRemovable ? AURORA_MEDIA_USB : AURORA_MEDIA_NVME;
            Ex->IsRemovable = IsRemovable;
          }
          if (Tgt->FsHandle == NULL) {
            Tgt->FsHandle = FsHandles[FsIdx];
          }
          continue;
        }

        if (Host->BootTargetCount >= AURORA_BIOS_MAX_BOOT_ENTRIES) {
          break;
        }
        {
          UINT32                   Slot = Host->BootTargetCount++;
          AURORA_BOOT_ENTRY        *Dst = &Host->State.BootEntries[Host->State.BootEntryCount++];
          AURORA_HOST_BOOT_TARGET  *Tgt = &Host->BootTargets[Slot];
          CHAR16                   *DpText;

          ZeroMem (Dst, sizeof (*Dst));
          Dst->OptionNumber = AURORA_BOOT_OPT_DYNAMIC;
          Dst->IsActive     = TRUE;
          Dst->IsShell      = FALSE;
          Dst->MediaKind    = IsRemovable ? AURORA_MEDIA_USB : AURORA_MEDIA_NVME;
          Dst->IsRemovable  = IsRemovable;
          Dst->HostSlot     = Slot;
          AsciiStrCpyS (
            Dst->Description,
            sizeof (Dst->Description),
            IsRemovable ? mAuroraArmLoaders[LIdx].LabelRemovable : mAuroraArmLoaders[LIdx].LabelInternal
            );
          AsciiStrCpyS (Dst->LoaderPath, sizeof (Dst->LoaderPath), mAuroraArmLoaders[LIdx].Path8);

          Tgt->InUse        = TRUE;
          Tgt->IsNvram      = FALSE;
          Tgt->IsPxe        = FALSE;
          Tgt->OptionNumber = AURORA_BOOT_OPT_DYNAMIC;
          Tgt->FsHandle     = FsHandles[FsIdx];
          Tgt->DevicePath   = FileDevicePath (FsHandles[FsIdx], (CHAR16 *)mAuroraArmLoaders[LIdx].Path16);

          DpText = (Tgt->DevicePath != NULL) ? ConvertDevicePathToText (Tgt->DevicePath, TRUE, TRUE) : NULL;
          if (DpText != NULL) {
            UnicodeToAsciiSafe (Dst->DeviceHint, sizeof (Dst->DeviceHint), DpText);
            FreePool (DpText);
          } else {
            AsciiStrCpyS (
              Dst->DeviceHint,
              sizeof (Dst->DeviceHint),
              IsRemovable ? "Removable USB Volume" : "Internal NVMe ESP"
              );
          }
        }
      }

      Root->Close (Root);
    }
    FreePool (FsHandles);
  }

  // 2. Probe UEFI PXE / SimpleNetwork protocols and expose [PXE] ARM64 Network Boot when present
  for (I = 0; I < Host->State.BootEntryCount; I++) {
    if (Host->State.BootEntries[I].MediaKind == AURORA_MEDIA_PXE) {
      HasPxe = TRUE;
      break;
    }
  }
  if (!HasPxe &&
      Host->State.BootEntryCount < AURORA_BIOS_MAX_BOOT_ENTRIES &&
      Host->BootTargetCount < AURORA_BIOS_MAX_BOOT_ENTRIES) {
    EFI_HANDLE  *NetHandles = NULL;
    UINTN       NetCount    = 0;
    EFI_STATUS  NetSt;

    NetSt = gBS->LocateHandleBuffer (ByProtocol, &mPxeBaseCodeGuid, NULL, &NetCount, &NetHandles);
    if (EFI_ERROR (NetSt) || NetCount == 0 || NetHandles == NULL) {
      if (NetHandles != NULL) {
        FreePool (NetHandles);
        NetHandles = NULL;
      }
      NetCount = 0;
      NetSt = gBS->LocateHandleBuffer (ByProtocol, &mSimpleNetworkGuid, NULL, &NetCount, &NetHandles);
    }
    if (!EFI_ERROR (NetSt) && NetCount > 0 && NetHandles != NULL) {
      UINT32                    Slot   = Host->BootTargetCount++;
      AURORA_BOOT_ENTRY         *Dst   = &Host->State.BootEntries[Host->State.BootEntryCount++];
      AURORA_HOST_BOOT_TARGET   *Tgt   = &Host->BootTargets[Slot];
      EFI_DEVICE_PATH_PROTOCOL  *NetDp = DevicePathFromHandle (NetHandles[0]);

      ZeroMem (Dst, sizeof (*Dst));
      Dst->OptionNumber = AURORA_BOOT_OPT_DYNAMIC;
      Dst->IsActive     = TRUE;
      Dst->IsShell      = FALSE;
      Dst->MediaKind    = AURORA_MEDIA_PXE;
      Dst->IsRemovable  = FALSE;
      Dst->HostSlot     = Slot;
      AsciiStrCpyS (Dst->Description, sizeof (Dst->Description), "ARM64 Network Boot (PXE)");
      AsciiStrCpyS (Dst->DeviceHint, sizeof (Dst->DeviceHint), "UEFI PXE / SimpleNetwork Adapter");

      Tgt->InUse        = TRUE;
      Tgt->IsNvram      = FALSE;
      Tgt->IsPxe        = TRUE;
      Tgt->OptionNumber = AURORA_BOOT_OPT_DYNAMIC;
      Tgt->NetHandle    = NetHandles[0];
      Tgt->DevicePath   = (NetDp != NULL) ? DuplicateDevicePath (NetDp) : NULL;
    }
    if (NetHandles != NULL) {
      FreePool (NetHandles);
    }
  }

  // 3. Reflect persisted ESP ARM64 boot preference at index 0 in Setup UI
  if (Host->State.BootEntryCount > 1u) {
    if (Host->State.Config.ArmPreferredBootPath[0] != '\0') {
      INT32  BestIdx = -1;
      for (I = 0; I < Host->State.BootEntryCount; I++) {
        if (Host->State.BootEntries[I].LoaderPath[0] != '\0' &&
            PathsEqualCaseInsensitive (Host->State.BootEntries[I].LoaderPath, Host->State.Config.ArmPreferredBootPath)) {
          if (BestIdx < 0) {
            BestIdx = (INT32)I;
          }
          if (Host->State.Config.ArmBootDeviceOrder == AURORA_ARM_BOOT_USB_FIRST && Host->State.BootEntries[I].IsRemovable) {
            BestIdx = (INT32)I;
            break;
          }
          if (Host->State.Config.ArmBootDeviceOrder == AURORA_ARM_BOOT_NVME_FIRST && !Host->State.BootEntries[I].IsRemovable) {
            BestIdx = (INT32)I;
            break;
          }
          if (Host->State.Config.ArmPreferredBootLabel[0] != '\0' &&
              AsciiStrCmp (Host->State.BootEntries[I].Description, Host->State.Config.ArmPreferredBootLabel) == 0) {
            BestIdx = (INT32)I;
            break;
          }
        }
      }
      if (BestIdx > 0) {
        PromoteBootEntryToTop (&Host->State, (UINT32)BestIdx);
      }
    } else if (Host->State.Config.ArmBootDeviceOrder == AURORA_ARM_BOOT_PXE) {
      for (I = 0; I < Host->State.BootEntryCount; I++) {
        if (Host->State.BootEntries[I].MediaKind == AURORA_MEDIA_PXE) {
          PromoteBootEntryToTop (&Host->State, I);
          break;
        }
      }
    }
  }
}

STATIC
VOID
PopulateTelemetryAndBootOptions (
  IN OUT AURORA_BIOS_HOST  *Host
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       I;
  UINT64      MaxBytes = 0;
  UINT32      SocId    = FixedPcdGet32 (PcdAppleSocIdentifier);

  Host->State.Info.CpuCores    = PcdGet32 (PcdCoreCount);
  Host->State.Info.TotalRamMiB = ReadTotalRamMiB ();

  // Populate dynamic platform and SoC identity from live ADT + SMBIOS PCDs
  {
    dt_node_t    *Root     = dt_get ("/");
    CONST CHAR8  *AdtModel = NULL;
    CONST CHAR8  *AdtTgt   = NULL;
    UINTN       Len       = 0;
    CONST CHAR8  *ModelNum = (CONST CHAR8 *)FixedPcdGetPtr (PcdSmbiosSystemModelNumber);
    CONST CHAR8  *Sku      = (CONST CHAR8 *)FixedPcdGetPtr (PcdSmbiosSystemSku);
    CONST CHAR8  *CpuModel = (CONST CHAR8 *)FixedPcdGetPtr (PcdSmbiosCpuModel);
    CONST CHAR8  *CpuId    = (CONST CHAR8 *)FixedPcdGetPtr (PcdSmbiosCpuIdentifier);
    CONST CHAR8  *BoardTag = NULL;

    if (Root != NULL) {
      AdtModel = (CONST CHAR8 *)dt_node_prop (Root, "model", &Len);
      if (AdtModel != NULL && (Len == 0 || AdtModel[0] == '\0')) {
        AdtModel = NULL;
      }
      Len    = 0;
      AdtTgt = (CONST CHAR8 *)dt_node_prop (Root, "target-type", &Len);
      if (AdtTgt != NULL && (Len == 0 || AdtTgt[0] == '\0')) {
        AdtTgt = NULL;
      }
    }

    if (AdtModel != NULL) {
      ModelNum = AdtModel;
    }
    if (AdtTgt != NULL) {
      BoardTag = AdtTgt;
    } else if (Sku != NULL && Sku[0] != '\0' && AsciiStrLen (Sku) <= 12u) {
      BoardTag = Sku;
    } else if (SocId == 0x8152u) {
      BoardTag = "J804";
    } else if (SocId == 0x8142u) {
      BoardTag = "J813";
    } else if (SocId == 0x6030u) {
      BoardTag = "J514s";
    } else if (SocId == 0x6031u) {
      BoardTag = "J516c";
    }

    if (ModelNum != NULL && ModelNum[0] != '\0' && BoardTag != NULL && BoardTag[0] != '\0') {
      AsciiSPrint (
        Host->State.Info.PlatformName,
        sizeof (Host->State.Info.PlatformName),
        "Apple %a (%a)",
        ModelNum,
        BoardTag
        );
    } else if (ModelNum != NULL && ModelNum[0] != '\0') {
      AsciiSPrint (
        Host->State.Info.PlatformName,
        sizeof (Host->State.Info.PlatformName),
        "Apple %a",
        ModelNum
        );
    }

    if (CpuModel != NULL && CpuId != NULL && CpuModel[0] != '\0' && CpuId[0] != '\0') {
      AsciiSPrint (
        Host->State.Info.SocName,
        sizeof (Host->State.Info.SocName),
        "%a (%a) %u-Core",
        CpuModel,
        CpuId,
        Host->State.Info.CpuCores
        );
      AsciiSPrint (
        Host->State.Info.SocShortName,
        sizeof (Host->State.Info.SocShortName),
        "%a %a",
        CpuModel,
        CpuId
        );
    }
  }

  if (SocId == 0x8152u) {
    AsciiStrCpyS (Host->State.Info.GpuName, sizeof (Host->State.Info.GpuName), "Apple G18G (M6)");
    AsciiStrCpyS (Host->State.Info.StorageName, sizeof (Host->State.Info.StorageName), "Carrier AHCI");
    AsciiStrCpyS (Host->State.Info.DisplayPanelName, sizeof (Host->State.Info.DisplayPanelName), "DCP Retina 120Hz");
    ProbeJ804GpuPool (&Host->State.Info.GpuPoolActive, &Host->State.Info.GpuPoolMiB);
  } else if (SocId == 0x8142u) {
    STATIC CONST EFI_GUID  J813PoolGuid = AURA_J813_GPU_POOL_HOB_GUID;
    VOID                   *PoolHob;
    dt_node_t              *ChosenNode;
    CONST UINT8            *UnifiedProp = NULL;
    UINTN                  UnifiedLen   = 0;

    AsciiStrCpyS (Host->State.Info.GpuName, sizeof (Host->State.Info.GpuName), "Apple G17G C0 (M5)");
    AsciiStrCpyS (Host->State.Info.StorageName, sizeof (Host->State.Info.StorageName), "Apple ANS2");
    AsciiStrCpyS (Host->State.Info.DisplayPanelName, sizeof (Host->State.Info.DisplayPanelName), "DCP Retina 60Hz");

    PoolHob = GetFirstGuidHob (&J813PoolGuid);
    if ((PoolHob != NULL) && (GET_GUID_HOB_DATA_SIZE (PoolHob) == sizeof (AURA_J813_GPU_POOL))) {
      AURA_J813_GPU_POOL  Pool;
      CopyMem (&Pool, GET_GUID_HOB_DATA (PoolHob), sizeof (Pool));
      if ((Pool.Signature == AURA_J813_GPU_POOL_SIGNATURE) && (Pool.Size > 0ULL)) {
        Host->State.Info.GpuPoolActive = TRUE;
        Host->State.Info.GpuPoolMiB    = (UINT32)(Pool.Size / (1024ULL * 1024ULL));
      }
    }
    if (!Host->State.Info.GpuPoolActive) {
      // Unified J813 display supports dynamic 1 GiB pool reservation at OS boot via AuroraBios.
      ChosenNode = dt_get ("/chosen");
      if (ChosenNode != NULL) {
        UnifiedProp = dt_node_prop (ChosenNode, "aura,windows-unified-display-v1", &UnifiedLen);
      }
      if ((UnifiedProp != NULL) && (UnifiedLen == 4u) &&
          (UnifiedProp[0] == 1u) && (UnifiedProp[1] == 0u) && (UnifiedProp[2] == 0u) && (UnifiedProp[3] == 0u))
      {
        Host->State.Info.GpuPoolMiB = (UINT32)(AURA_J813_GPU_POOL_SIZE / (1024ULL * 1024ULL));
      } else {
        Host->State.Info.GpuPoolActive = PcdGetBool (PcdAppleJ813GpuLocalPool);
        Host->State.Info.GpuPoolMiB    = Host->State.Info.GpuPoolActive ? (UINT32)(AURA_J813_GPU_POOL_SIZE / (1024ULL * 1024ULL)) : 0u;
      }
    }
  } else if (SocId == 0x6030u) {
    AsciiStrCpyS (Host->State.Info.GpuName, sizeof (Host->State.Info.GpuName), "Apple G15S (M3 Pro)");
    AsciiStrCpyS (Host->State.Info.StorageName, sizeof (Host->State.Info.StorageName), "Apple ANS2");
    AsciiStrCpyS (Host->State.Info.DisplayPanelName, sizeof (Host->State.Info.DisplayPanelName), "DCP Retina 120Hz");
    Host->State.Info.GpuPoolActive = PcdGetBool (PcdAppleJ813GpuLocalPool);
    Host->State.Info.GpuPoolMiB    = Host->State.Info.GpuPoolActive ? 512u : 0u;
  } else if (SocId == 0x6031u) {
    AsciiStrCpyS (Host->State.Info.GpuName, sizeof (Host->State.Info.GpuName), "Apple G15C (M3 Max)");
    AsciiStrCpyS (Host->State.Info.StorageName, sizeof (Host->State.Info.StorageName), "Apple ANS2");
    AsciiStrCpyS (Host->State.Info.DisplayPanelName, sizeof (Host->State.Info.DisplayPanelName), "DCP Retina 120Hz");
    Host->State.Info.GpuPoolActive = PcdGetBool (PcdAppleJ813GpuLocalPool);
    Host->State.Info.GpuPoolMiB    = Host->State.Info.GpuPoolActive ? 512u : 0u;
  } else if (SocId == 0x8103u) {
    AsciiStrCpyS (Host->State.Info.GpuName, sizeof (Host->State.Info.GpuName), "Apple G13G (M1)");
    AsciiStrCpyS (Host->State.Info.StorageName, sizeof (Host->State.Info.StorageName), "Apple ANS2");
    AsciiStrCpyS (Host->State.Info.DisplayPanelName, sizeof (Host->State.Info.DisplayPanelName), "DCP Retina 60Hz");
    Host->State.Info.GpuPoolActive = PcdGetBool (PcdAppleJ813GpuLocalPool);
    Host->State.Info.GpuPoolMiB    = Host->State.Info.GpuPoolActive ? 512u : 0u;
  } else {
    AsciiStrCpyS (Host->State.Info.GpuName, sizeof (Host->State.Info.GpuName), "Apple Silicon GPU");
    AsciiStrCpyS (Host->State.Info.StorageName, sizeof (Host->State.Info.StorageName), "UEFI Block Storage");
    AsciiStrCpyS (Host->State.Info.DisplayPanelName, sizeof (Host->State.Info.DisplayPanelName), "DCP Retina 60Hz");
    Host->State.Info.GpuPoolActive = PcdGetBool (PcdAppleJ813GpuLocalPool);
    Host->State.Info.GpuPoolMiB    = Host->State.Info.GpuPoolActive ? 512u : 0u;
  }

  // Discover Thunderbolt PCIe tunnel ports (apciec0..3) and their 64-bit BAR windows from ADT
  {
    UINT32  P;
    Host->State.Info.TbtPortCount = 0u;
    Host->State.Info.TbtMmio64MiB = 0u;
    for (P = 0u; P < 4u; P++) {
      CHAR8         NodeName[16];
      dt_node_t     *Node;
      UINTN         RangesLen = 0;
      CONST UINT32  *Ranges;
      AsciiSPrint (NodeName, sizeof (NodeName), "apciec%u", P);
      Node = dt_get (NodeName);
      if (Node == NULL) {
        continue;
      }
      Host->State.Info.TbtPortCount++;
      Ranges = (CONST UINT32 *)dt_node_prop (Node, "ranges", &RangesLen);
      if ((Ranges != NULL) && (RangesLen >= 28u)) {
        UINTN  Count = RangesLen / 28u;
        UINTN  Idx;
        for (Idx = 0; Idx < Count; Idx++) {
          UINT32  Flags = Ranges[Idx * 7u + 0u];
          UINT32  Space = (Flags >> 24) & 0x03u;
          UINT64  Sz    = (UINT64)Ranges[Idx * 7u + 5u] | ((UINT64)Ranges[Idx * 7u + 6u] << 32);
          if ((Space == 3u) && ((Sz >> 20) > Host->State.Info.TbtMmio64MiB)) {
            Host->State.Info.TbtMmio64MiB = Sz >> 20;
          }
        }
      }
    }
  }

  // Probe live UEFI PCIe hierarchy for any external GPU (Class 0x03) and Resizable BAR (Cap 0x0015)
  {
    EFI_HANDLE  *PciHandles = NULL;
    UINTN       PciCount    = 0;
    UINTN       Idx;
    AsciiStrCpyS (Host->State.Info.ExternalGpuName, sizeof (Host->State.Info.ExternalGpuName), "None Connected");
    if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &PciCount, &PciHandles)) &&
        (PciHandles != NULL))
    {
      for (Idx = 0; Idx < PciCount; Idx++) {
        EFI_PCI_IO_PROTOCOL  *PciIo = NULL;
        UINT32               IdReg  = 0;
        UINT32               ClsReg = 0;
        if (EFI_ERROR (gBS->HandleProtocol (PciHandles[Idx], &gEfiPciIoProtocolGuid, (VOID **)&PciIo)) ||
            (PciIo == NULL))
        {
          continue;
        }
        if (EFI_ERROR (PciIo->Pci.Read (PciIo, EfiPciIoWidthUint32, 0x00u, 1u, &IdReg)) ||
            EFI_ERROR (PciIo->Pci.Read (PciIo, EfiPciIoWidthUint32, 0x08u, 1u, &ClsReg)))
        {
          continue;
        }
        if (((ClsReg >> 24) & 0xFFu) == 0x03u) {
          UINT16       Vid    = (UINT16)(IdReg & 0xFFFFu);
          UINT16       Did    = (UINT16)((IdReg >> 16) & 0xFFFFu);
          CONST CHAR8  *Brand = (Vid == 0x1002u) ? "AMD Radeon" :
                                (Vid == 0x10DEu) ? "NVIDIA GPU" :
                                (Vid == 0x8086u) ? "Intel Arc"  : "PCIe eGPU";
          UINT32       CapOff = 0x100u;
          UINT32       Steps  = 0u;
          Host->State.Info.ExternalGpuFound = TRUE;
          AsciiSPrint (
            Host->State.Info.ExternalGpuName,
            sizeof (Host->State.Info.ExternalGpuName),
            "%a (%04X:%04X)",
            Brand,
            Vid,
            Did
            );
          while ((CapOff >= 0x100u) && (CapOff <= 0xFFCu) && (Steps < 48u)) {
            UINT32  Hdr = 0;
            if (EFI_ERROR (PciIo->Pci.Read (PciIo, EfiPciIoWidthUint32, CapOff, 1u, &Hdr)) ||
                (Hdr == 0u) || (Hdr == 0xFFFFFFFFu))
            {
              break;
            }
            if ((Hdr & 0xFFFFu) == PCI_EXPRESS_EXTENDED_CAPABILITY_RESIZABLE_BAR_ID) {
              UINT32  Ctrl = 0;
              Host->State.Info.ExternalGpuRebarSupported = TRUE;
              if (!EFI_ERROR (PciIo->Pci.Read (PciIo, EfiPciIoWidthUint32, CapOff + 8u, 1u, &Ctrl))) {
                UINT32  BarSizeCode = (Ctrl >> 8) & 0x1Fu;
                if (BarSizeCode < 20u) {
                  Host->State.Info.ExternalGpuRebarMiB    = 1u << BarSizeCode;
                  Host->State.Info.ExternalGpuRebarActive = (BarSizeCode >= 9u);  // >= 512 MiB
                }
              }
              break;
            }
            CapOff = (Hdr >> 20) & 0xFFCu;
            Steps++;
          }
          break;
        }
      }
      FreePool (PciHandles);
    }
  }

  {
    ARM_HVC_ARGS  Call;
    ZeroMem (&Call, sizeof (Call));
    Call.Arg0 = AURORA_NV2_CTL_MAGIC;
    Call.Arg1 = AURORA_NV2_CTL_OP_QUERY;
    ArmCallHvc (&Call);
    if (Call.Arg0 == AURORA_NV2_CTL_ACK) {
      Host->State.Info.VirtSupported = ((Call.Arg1 & AURORA_NV2_CTL_CAP_SUPPORTED) != 0);
      Host->State.Info.VirtArmed     = ((Call.Arg1 & AURORA_NV2_CTL_CAP_ARMED) != 0);
    }
    ZeroMem (&Call, sizeof (Call));
    Call.Arg0 = AURORA_CSM_CTL_MAGIC;
    Call.Arg1 = AURORA_CSM_CTL_OP_QUERY;
    ArmCallHvc (&Call);
    if (Call.Arg0 == AURORA_CSM_CTL_ACK) {
      Host->State.Info.CsmTsoSupported = ((Call.Arg1 & AURORA_CSM_CTL_CAP_TSO_SUP) != 0);
      Host->State.Info.CsmTsoActive    = ((Call.Arg1 & AURORA_CSM_CTL_CAP_TSO_ACTIVE) != 0);
      Host->State.Info.CsmMaxVcpus     = (Call.Arg2 > 4ULL) ? 4u : ((Call.Arg2 > 0ULL) ? (UINT32)Call.Arg2 : 1u);
    }
#if defined(__aarch64__) || defined(_M_ARM64)
    {
      UINT64  CurEl = 0;
      UINT64  Mmfr0 = 0;
      __asm__ volatile ("mrs %0, CurrentEL\n\tmrs %1, id_aa64mmfr0_el1" : "=r" (CurEl), "=r" (Mmfr0));
      Host->State.Info.CsmHwMmuSupported = ((((CurEl >> 2) & 3ULL) == 1ULL) && (((Mmfr0 >> 28) & 0xFULL) != 0xFULL));
    }
#endif
  }

  // Discover .iso files on mounted SimpleFileSystem roots (\ and \ISOs) for the Boot tab ISO picker
  {
    EFI_HANDLE  *FsHandles = NULL;
    UINTN       FsCount    = 0;
    UINTN       FsIdx;

    Host->State.CsmIsoCount = 0u;
    if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &FsCount, &FsHandles)) &&
        FsHandles != NULL) {
      STATIC CONST CHAR16  *Dirs[2] = { L"\\", L"\\ISOs" };
      for (FsIdx = 0; FsIdx < FsCount && Host->State.CsmIsoCount < AURORA_BIOS_MAX_CSM_ISOS; FsIdx++) {
        EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Sfs  = NULL;
        EFI_FILE_PROTOCOL                *Root = NULL;
        UINTN                            D;
        if (EFI_ERROR (gBS->HandleProtocol (FsHandles[FsIdx], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Sfs)) ||
            Sfs == NULL || EFI_ERROR (Sfs->OpenVolume (Sfs, &Root)) || Root == NULL) {
          continue;
        }
        for (D = 0; D < 2u && Host->State.CsmIsoCount < AURORA_BIOS_MAX_CSM_ISOS; D++) {
          EFI_FILE_PROTOCOL  *Dir = NULL;
          UINT8              InfoBuf[512];
          if (D == 0u) {
            Dir = Root;
          } else if (EFI_ERROR (Root->Open (Root, &Dir, (CHAR16 *)Dirs[D], EFI_FILE_MODE_READ, 0)) || Dir == NULL) {
            continue;
          }
          Dir->SetPosition (Dir, 0);
          while (Host->State.CsmIsoCount < AURORA_BIOS_MAX_CSM_ISOS) {
            UINTN          BufSz = sizeof (InfoBuf);
            EFI_FILE_INFO  *Fi   = (EFI_FILE_INFO *)InfoBuf;
            UINTN          NLen;
            if (EFI_ERROR (Dir->Read (Dir, &BufSz, InfoBuf)) || BufSz == 0) {
              break;
            }
            if ((Fi->Attribute & EFI_FILE_DIRECTORY) != 0) {
              continue;
            }
            NLen = StrLen (Fi->FileName);
            if (NLen > 4u &&
                Fi->FileName[NLen - 4] == L'.' &&
                (Fi->FileName[NLen - 3] == L'i' || Fi->FileName[NLen - 3] == L'I') &&
                (Fi->FileName[NLen - 2] == L's' || Fi->FileName[NLen - 2] == L'S') &&
                (Fi->FileName[NLen - 1] == L'o' || Fi->FileName[NLen - 1] == L'O')) {
              char     AsciiName[64];
              BOOLEAN  Dup = FALSE;
              UINT32   K;
              UnicodeToAsciiSafe (AsciiName, sizeof (AsciiName), Fi->FileName);
              for (K = 0; K < Host->State.CsmIsoCount; K++) {
                if (AsciiStrCmp (Host->State.CsmIsoList[K], AsciiName) == 0) {
                  Dup = TRUE;
                  break;
                }
              }
              if (!Dup) {
                AsciiStrCpyS (Host->State.CsmIsoList[Host->State.CsmIsoCount], 64u, AsciiName);
                Host->State.CsmIsoCount++;
              }
            }
          }
          if (Dir != Root) {
            Dir->Close (Dir);
          }
        }
        Root->Close (Root);
      }
      FreePool (FsHandles);
    }
  }

  // Populate firmware version string cleanly (avoid bare "1.0")
  {
    CONST CHAR16  *FwVer = (CONST CHAR16 *)PcdGetPtr (PcdFirmwareVersionString);
    if (FwVer != NULL && FwVer[0] != L'\0' && StrLen (FwVer) >= 6) {
      UnicodeToAsciiSafe (Host->State.Info.FirmwareVersion, sizeof (Host->State.Info.FirmwareVersion), FwVer);
    } else {
      AsciiStrCpyS (Host->State.Info.FirmwareVersion, sizeof (Host->State.Info.FirmwareVersion), "Aurora Mu 2026");
    }
  }

  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles)) && Count > 0) {
    BOOLEAN  HasRemovableUsbDisk = FALSE;
    Host->State.Info.StorageDeviceCount = (UINT32)Count;
    for (I = 0; I < Count; I++) {
      EFI_BLOCK_IO_PROTOCOL  *Blk = NULL;
      if (!EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiBlockIoProtocolGuid, (VOID **)&Blk)) &&
          Blk != NULL && Blk->Media != NULL && Blk->Media->MediaPresent && !Blk->Media->LogicalPartition) {
        UINT64  Bytes = ((UINT64)Blk->Media->LastBlock + 1ULL) * (UINT64)Blk->Media->BlockSize;
        if (Bytes > MaxBytes) {
          MaxBytes = Bytes;
        }
        if (Blk->Media->LastBlock > 0 && IsHandleRemovableUsb (Handles[I])) {
          HasRemovableUsbDisk = TRUE;
        }
      }
    }
    FreePool (Handles);

    // Expose removable USB block disk alongside discovered .iso files in CSM Boot Media picker
    if (HasRemovableUsbDisk && Host->State.CsmIsoCount < AURORA_BIOS_MAX_CSM_ISOS) {
      BOOLEAN  Dup = FALSE;
      UINT32   K;
      for (K = 0; K < Host->State.CsmIsoCount; K++) {
        if (AsciiStrCmp (Host->State.CsmIsoList[K], "USB-Drive") == 0) {
          Dup = TRUE;
          break;
        }
      }
      if (!Dup) {
        AsciiStrCpyS (Host->State.CsmIsoList[Host->State.CsmIsoCount], 64u, "USB-Drive");
        Host->State.CsmIsoCount++;
      }
    }
  }
  Host->State.Info.PrimaryDiskGiB = MaxBytes / (1024ULL * 1024ULL * 1024ULL);

  FreeBootTargets (Host);
  EfiBootManagerRefreshAllBootOption ();
  Host->BootOptions = EfiBootManagerGetLoadOptions (&Host->BootOptionCount, LoadOptionTypeBoot);
  Host->State.BootEntryCount = 0;
  Host->HiddenAppOptionCount = 0;
  for (I = 0; I < Host->BootOptionCount && Host->State.BootEntryCount < AURORA_BIOS_MAX_BOOT_ENTRIES; I++) {
    BOOLEAN                   IsHiddenOrApp = FALSE;
    EFI_DEVICE_PATH_PROTOCOL  *DpWalk       = Host->BootOptions[I].FilePath;
    CONST EFI_GUID            *MenuGuid     = (CONST EFI_GUID *)PcdGetPtr (PcdBootManagerMenuFile);

    if (((Host->BootOptions[I].Attributes & LOAD_OPTION_CATEGORY) == LOAD_OPTION_CATEGORY_APP) ||
        ((Host->BootOptions[I].Attributes & LOAD_OPTION_HIDDEN) != 0))
    {
      IsHiddenOrApp = TRUE;
    } else if ((DpWalk != NULL) && (MenuGuid != NULL)) {
      while (!IsDevicePathEnd (DpWalk)) {
        EFI_GUID  *NodeGuid = EfiGetNameGuidFromFwVolDevicePathNode ((MEDIA_FW_VOL_FILEPATH_DEVICE_PATH *)DpWalk);
        if ((NodeGuid != NULL) && CompareGuid (NodeGuid, MenuGuid)) {
          IsHiddenOrApp = TRUE;
          break;
        }
        DpWalk = NextDevicePathNode (DpWalk);
      }
    }

    if (IsHiddenOrApp) {
      if (Host->HiddenAppOptionCount < AURORA_BIOS_MAX_BOOT_ENTRIES) {
        Host->HiddenAppOptions[Host->HiddenAppOptionCount++] = (UINT16)Host->BootOptions[I].OptionNumber;
      }
      continue;
    }

    {
    UINT32                   Slot = Host->BootTargetCount++;
    AURORA_BOOT_ENTRY        *Dst = &Host->State.BootEntries[Host->State.BootEntryCount];
    AURORA_HOST_BOOT_TARGET  *Tgt = &Host->BootTargets[Slot];
    CHAR16                   *DpText;

    ZeroMem (Dst, sizeof (*Dst));
    Dst->OptionNumber = (UINT16)Host->BootOptions[I].OptionNumber;
    Dst->IsActive     = ((Host->BootOptions[I].Attributes & LOAD_OPTION_ACTIVE) != 0);
    Dst->HostSlot     = Slot;
    UnicodeToAsciiSafe (
      Dst->Description,
      sizeof (Dst->Description),
      Host->BootOptions[I].Description != NULL ? Host->BootOptions[I].Description : L"UEFI Boot Entry"
      );

    ClassifyBootDevicePath (
      Host->BootOptions[I].FilePath,
      Dst->Description,
      &Dst->MediaKind,
      &Dst->IsRemovable,
      &Dst->IsShell,
      Dst->LoaderPath,
      sizeof (Dst->LoaderPath)
      );

    Tgt->InUse        = TRUE;
    Tgt->IsNvram      = TRUE;
    Tgt->IsPxe        = (Dst->MediaKind == AURORA_MEDIA_PXE);
    Tgt->OptionNumber = Dst->OptionNumber;
    Tgt->DevicePath   = (Host->BootOptions[I].FilePath != NULL) ? DuplicateDevicePath (Host->BootOptions[I].FilePath) : NULL;

    DpText = ConvertDevicePathToText (Host->BootOptions[I].FilePath, TRUE, TRUE);
    if (DpText != NULL) {
      UnicodeToAsciiSafe (Dst->DeviceHint, sizeof (Dst->DeviceHint), DpText);
      FreePool (DpText);
    } else {
      AsciiStrCpyS (Dst->DeviceHint, sizeof (Dst->DeviceHint), "Internal UEFI Device");
    }

    Host->State.BootEntryCount++;
    }
  }

  // On fresh unconfigured boots, align GpuLocalPoolEnable default with actual hardware
  // state so telemetry and dropdown never contradict each other.
  if (!Host->ConfigPersistedFound) {
    Host->State.Config.GpuLocalPoolEnable = Host->State.Info.GpuPoolActive ? 1u : 0u;
    AuroraBiosConfigFinalize (&Host->State.Config);
    CopyMem (&Host->State.SavedConfig, &Host->State.Config, sizeof (AURORA_BIOS_CONFIG));
  }

  DiscoverArm64SimpleFsAndPxeBootEntries (Host);
}

STATIC
VOID
UpdateClock (
  IN OUT AURORA_BIOS_HOST  *Host
  )
{
  EFI_TIME  Now;
  if (!EFI_ERROR (gRT->GetTime (&Now, NULL))) {
    Host->State.Info.ClockHour = Now.Hour;
    Host->State.Info.ClockMin  = Now.Minute;
    Host->State.Info.ClockSec  = Now.Second;
  }
}

// ---------------------------------------------------------------------------
// Direct Write-Combining Framebuffer Blitter + Independent Zero-Lag Cursor
// ---------------------------------------------------------------------------
#define CURSOR_W  18
#define CURSOR_H  20

STATIC
VOID
BlitLogicalRectDirect (
  IN OUT AURORA_BIOS_HOST  *Host,
  IN     INT32             X1,
  IN     INT32             Y1,
  IN     INT32             X2,
  IN     INT32             Y2,
  IN     BOOLEAN           IncludeCursor
  )
{
  AURORA_BIOS_STATE  *S     = &Host->State;
  INT32              Scale  = S->UiScale;
  INT32              Lw, Lh, Ly, Lx, Sy;
  UINTN              RowBytes;
  BOOLEAN            CurOverlap;

  if (Host->FbBase == NULL || Host->SceneBuf == NULL) {
    return;
  }
  if (X1 < 0) X1 = 0;
  if (Y1 < 0) Y1 = 0;
  if (X2 > S->Width)  X2 = S->Width;
  if (Y2 > S->Height) Y2 = S->Height;
  Lw = X2 - X1;
  Lh = Y2 - Y1;
  if (Lw <= 0 || Lh <= 0 || Lw > 2048 || (Lw * Scale) > 4096) {
    return;
  }

  CurOverlap = IncludeCursor && S->MouseVisible &&
               (S->MouseX < X2) && (S->MouseX + CURSOR_W > X1) &&
               (S->MouseY < Y2) && (S->MouseY + CURSOR_H > Y1);
  RowBytes   = (UINTN)(Lw * Scale) * sizeof (UINT32);

  for (Ly = 0; Ly < Lh; Ly++) {
    INT32  AbsY = Y1 + Ly;

    CopyMem (
      Host->LogRowBuf,
      Host->SceneBuf + (UINTN)AbsY * (UINTN)S->Width + (UINTN)X1,
      (UINTN)Lw * sizeof (UINT32)
      );

    // Stamp cursor scanline directly onto L1-cached row if overlapping
    if (CurOverlap && AbsY >= S->MouseY && AbsY < S->MouseY + 18) {
      static const char  *Sprite[18] = {
        "X...............",
        "XX..............",
        "XWX.............",
        "XWWX............",
        "XWWWX...........",
        "XWWWWX..........",
        "XWWWWWX.........",
        "XWWWWWWX........",
        "XWWWWWWWX.......",
        "XWWWWWWWWX......",
        "XWWWWWWWWWX.....",
        "XWWWWWWXXXXX....",
        "XWWXOWWX........",
        "XWX.XWWX........",
        "XX...XWWX.......",
        "X....XWWX.......",
        "......XX........",
        "................"
      };
      const char  *SprRow = Sprite[AbsY - S->MouseY];
      UINT32      CurAcc  = AuroraBiosGetThemeAccentHi (&Host->State);
      INT32       Sx;
      for (Sx = 0; Sx < 16; Sx++) {
        INT32  Px = S->MouseX + Sx - X1;
        char   C  = SprRow[Sx];
        if (C == '.' || Px < 0 || Px >= Lw) continue;
        Host->LogRowBuf[Px] = (C == 'X') ? 0x00000000u : ((C == 'O') ? CurAcc : 0x00FFFFFFu);
      }
    }

    // Encode row into L1-cached PhysRowBuf (exact pixel format + 1x/2x scale)
    if (Host->FbIs30Bit) {
      if (Scale == 2) {
        UINT32  *Dst = Host->PhysRowBuf;
        for (Lx = 0; Lx < Lw; Lx++) {
          UINT32  C = Host->LogRowBuf[Lx];
          UINT32  R = ((C >> 14) & 0x3FCu) | ((C >> 22) & 0x3u);
          UINT32  G = ((C >> 6)  & 0x3FCu) | ((C >> 14) & 0x3u);
          UINT32  B = ((C << 2)  & 0x3FCu) | ((C >> 6)  & 0x3u);
          UINT32  Raw = (R << 20) | (G << 10) | B;
          Dst[0] = Raw;
          Dst[1] = Raw;
          Dst += 2;
        }
      } else {
        for (Lx = 0; Lx < Lw; Lx++) {
          UINT32  C = Host->LogRowBuf[Lx];
          UINT32  R = ((C >> 14) & 0x3FCu) | ((C >> 22) & 0x3u);
          UINT32  G = ((C >> 6)  & 0x3FCu) | ((C >> 14) & 0x3u);
          UINT32  B = ((C << 2)  & 0x3FCu) | ((C >> 6)  & 0x3u);
          Host->PhysRowBuf[Lx] = (R << 20) | (G << 10) | B;
        }
      }
    } else {
      // 32-bit BGRA (0x00RRGGBB in little-endian matches SceneBuf identically!)
      if (Scale == 2) {
        UINT32  *Dst = Host->PhysRowBuf;
        for (Lx = 0; Lx < Lw; Lx++) {
          UINT32  Raw = Host->LogRowBuf[Lx];
          Dst[0] = Raw;
          Dst[1] = Raw;
          Dst += 2;
        }
      } else {
        CopyMem (Host->PhysRowBuf, Host->LogRowBuf, (UINTN)Lw * sizeof (UINT32));
      }
    }

    // Burst write directly to Normal-NC VRAM via ARM64 write-combining CopyMem
    for (Sy = 0; Sy < Scale; Sy++) {
      UINTN   PhysY = (UINTN)(AbsY * Scale + Sy + S->TopInsetPx);
      UINT32  *FbRow = Host->FbBase + PhysY * Host->FbStride + (UINTN)(X1 * Scale);
      CopyMem (FbRow, Host->PhysRowBuf, RowBytes);
    }
  }
}

STATIC
VOID
PresentDirtyRect (
  IN OUT AURORA_BIOS_HOST  *Host
  )
{
  AURORA_BIOS_STATE  *S = &Host->State;

  if (Host->FbBase == NULL || Host->SceneBuf == NULL) {
    return;
  }

  // Case 1: Full redraw (mode/tab switch, modal open/close, initial frame)
  if (S->FullRedrawNeeded) {
    AuroraBiosRender (S, Host->SceneBuf);
    S->FullRedrawNeeded = FALSE;
    S->SceneDirty       = FALSE;
    S->Dirty.Valid      = FALSE;
    BlitLogicalRectDirect (Host, 0, 0, S->Width, S->Height, TRUE);
    Host->CurDrawn  = S->MouseVisible;
    Host->DrawnCurX = S->MouseX;
    Host->DrawnCurY = S->MouseY;
    return;
  }

  // Case 2: Partial scene update (hover highlight change, small control update)
  if (S->SceneDirty || S->Dirty.Valid) {
    INT32  Dx1 = S->Dirty.MinX;
    INT32  Dy1 = S->Dirty.MinY;
    INT32  Dx2 = S->Dirty.MaxX;
    INT32  Dy2 = S->Dirty.MaxY;
    BOOLEAN  HaveDirty = S->Dirty.Valid;

    if (S->SceneDirty) {
      AuroraBiosRender (S, Host->SceneBuf);
      S->SceneDirty = FALSE;
    }
    S->Dirty.Valid = FALSE;

    // Erase previous cursor cleanly if it was outside Dirty
    if (Host->CurDrawn &&
        (Host->DrawnCurX != S->MouseX || Host->DrawnCurY != S->MouseY)) {
      BlitLogicalRectDirect (
        Host,
        Host->DrawnCurX,
        Host->DrawnCurY,
        Host->DrawnCurX + CURSOR_W,
        Host->DrawnCurY + CURSOR_H,
        FALSE
        );
    }

    if (HaveDirty) {
      BlitLogicalRectDirect (Host, Dx1, Dy1, Dx2, Dy2, TRUE);
    }

    // Stamp new cursor (in case cursor sits outside Dirty)
    if (S->MouseVisible) {
      BlitLogicalRectDirect (
        Host,
        S->MouseX,
        S->MouseY,
        S->MouseX + CURSOR_W,
        S->MouseY + CURSOR_H,
        TRUE
        );
      Host->CurDrawn  = TRUE;
      Host->DrawnCurX = S->MouseX;
      Host->DrawnCurY = S->MouseY;
    }
    return;
  }

  // Case 3: Pure cursor movement
  // - If old & new overlap (smooth glide): single atomic union blit (zero flicker, ~15-22 KiB!)
  // - If disjoint (fast flick): two tiny 18x20 patches (11.5 KiB total, never a huge bbox!)
  if (S->MouseVisible &&
      (!Host->CurDrawn || Host->DrawnCurX != S->MouseX || Host->DrawnCurY != S->MouseY)) {
    if (Host->CurDrawn &&
        (Host->DrawnCurX < S->MouseX + CURSOR_W) && (S->MouseX < Host->DrawnCurX + CURSOR_W) &&
        (Host->DrawnCurY < S->MouseY + CURSOR_H) && (S->MouseY < Host->DrawnCurY + CURSOR_H)) {
      INT32  Ux1 = (Host->DrawnCurX < S->MouseX) ? Host->DrawnCurX : S->MouseX;
      INT32  Uy1 = (Host->DrawnCurY < S->MouseY) ? Host->DrawnCurY : S->MouseY;
      INT32  Ux2 = ((Host->DrawnCurX > S->MouseX) ? Host->DrawnCurX : S->MouseX) + CURSOR_W;
      INT32  Uy2 = ((Host->DrawnCurY > S->MouseY) ? Host->DrawnCurY : S->MouseY) + CURSOR_H;
      BlitLogicalRectDirect (Host, Ux1, Uy1, Ux2, Uy2, TRUE);
    } else {
      if (Host->CurDrawn) {
        BlitLogicalRectDirect (
          Host,
          Host->DrawnCurX,
          Host->DrawnCurY,
          Host->DrawnCurX + CURSOR_W,
          Host->DrawnCurY + CURSOR_H,
          FALSE
          );
      }
      BlitLogicalRectDirect (
        Host,
        S->MouseX,
        S->MouseY,
        S->MouseX + CURSOR_W,
        S->MouseY + CURSOR_H,
        TRUE
        );
    }
    Host->CurDrawn  = TRUE;
    Host->DrawnCurX = S->MouseX;
    Host->DrawnCurY = S->MouseY;
  }
}

// ---------------------------------------------------------------------------
// Input Polling (Native Apple MTP DockChannel + UEFI ConIn / Pointer)
// ---------------------------------------------------------------------------
STATIC
AURORA_BIOS_KEY
TranslateInputKey (
  IN CONST EFI_INPUT_KEY  *Key,
  IN UINT32               KeyShiftState
  )
{
  switch (Key->ScanCode) {
    case SCAN_UP:    return AURORA_KEY_UP;
    case SCAN_DOWN:  return AURORA_KEY_DOWN;
    case SCAN_LEFT:  return AURORA_KEY_LEFT;
    case SCAN_RIGHT: return AURORA_KEY_RIGHT;
    case SCAN_ESC:   return AURORA_KEY_ESC;
    case SCAN_F1:    return AURORA_KEY_F1;
    case SCAN_F2:    return AURORA_KEY_F2;
    case SCAN_F3:    return AURORA_KEY_F3;
    case SCAN_F4:    return AURORA_KEY_F4;
    case SCAN_F5:    return AURORA_KEY_F5;
    case SCAN_F7:    return AURORA_KEY_F7;
    case SCAN_F9:    return AURORA_KEY_F9;
    case SCAN_F10:   return AURORA_KEY_F10;
    case SCAN_F11:   return AURORA_KEY_F11;
    default: break;
  }

  switch (Key->UnicodeChar) {
    case CHAR_CARRIAGE_RETURN:
    case CHAR_LINEFEED:
      return AURORA_KEY_ENTER;
    case CHAR_TAB:
      if ((KeyShiftState & (EFI_LEFT_SHIFT_PRESSED | EFI_RIGHT_SHIFT_PRESSED)) != 0) {
        return AURORA_KEY_SHIFT_TAB;
      }
      return AURORA_KEY_TAB;
    case L' ':  return AURORA_KEY_SPACE;
    case L'1':  return AURORA_KEY_F1;
    case L'2':  return AURORA_KEY_F2;
    case L'3':  return AURORA_KEY_F3;
    case L'4':  return AURORA_KEY_F4;
    case L'5':  return AURORA_KEY_F5;
    case L'+':
    case L'=':  return AURORA_KEY_PLUS;
    case L'-':
    case L'_':  return AURORA_KEY_MINUS;
    case L'q':
    case L'Q':  return AURORA_KEY_ESC;
    default:    return AURORA_KEY_NONE;
  }
}

STATIC
VOID
HandleRawKey (
  IN OUT AURORA_BIOS_HOST  *Host,
  IN CONST EFI_INPUT_KEY   *Key,
  IN UINT32                KeyShiftState
  )
{
  AURORA_BIOS_KEY  K = TranslateInputKey (Key, KeyShiftState);
  if (K != AURORA_KEY_NONE) {
    AuroraBiosHandleKey (&Host->State, K);
  }
}

STATIC
VOID
PollInputs (
  IN OUT AURORA_BIOS_HOST  *Host,
  IN     UINT32            NowMs
  )
{
  UINTN  I;

  // 1. Poll Native Apple MTP DockChannel (Built-in MacBook Air Keyboard + Trackpad!)
  AuroraMtpHwPoll (&Host->Mtp, NowMs, &Host->State);

  // 2. Poll Extended Keyboard Protocols (USB / Serial Terminal / ConIn)
  if (Host->TextInExCount > 0) {
    for (I = 0; I < Host->TextInExCount; I++) {
      EFI_KEY_DATA  KeyData;
      while (!EFI_ERROR (Host->TextInEx[I]->ReadKeyStrokeEx (Host->TextInEx[I], &KeyData))) {
        HandleRawKey (Host, &KeyData.Key, KeyData.KeyState.KeyShiftState);
      }
    }
  } else if (gST->ConIn != NULL) {
    EFI_INPUT_KEY  Key;
    while (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
      HandleRawKey (Host, &Key, 0);
    }
  }

  // 3. Poll Relative USB Mice (EFI_SIMPLE_POINTER_PROTOCOL)
  for (I = 0; I < Host->SimplePtrCount; I++) {
    EFI_SIMPLE_POINTER_STATE  St;
    if (!EFI_ERROR (Host->SimplePtrs[I]->GetState (Host->SimplePtrs[I], &St))) {
      INT32  Dx = St.RelativeMovementX;
      INT32  Dy = St.RelativeMovementY;
      if (Host->SimplePtrs[I]->Mode != NULL) {
        if (Host->SimplePtrs[I]->Mode->ResolutionX > 8) {
          Dx = (INT32)((INT64)Dx * 4 / (INT64)Host->SimplePtrs[I]->Mode->ResolutionX);
        }
        if (Host->SimplePtrs[I]->Mode->ResolutionY > 8) {
          Dy = (INT32)((INT64)Dy * 4 / (INT64)Host->SimplePtrs[I]->Mode->ResolutionY);
        }
      }
      if (Dx != 0 || Dy != 0 || St.LeftButton != Host->State.MouseLeftDown) {
        AuroraBiosHandleMouseDelta (&Host->State, Dx, Dy, St.LeftButton);
      }
    }
  }

  // 4. Poll Absolute Pointing Devices (EFI_ABSOLUTE_POINTER_PROTOCOL)
  for (I = 0; I < Host->AbsPtrCount; I++) {
    EFI_ABSOLUTE_POINTER_STATE  St;
    EFI_ABSOLUTE_POINTER_MODE   *Mode = Host->AbsPtrs[I]->Mode;
    if (!EFI_ERROR (Host->AbsPtrs[I]->GetState (Host->AbsPtrs[I], &St)) && Mode != NULL) {
      UINT64   RangeX = (Mode->AbsoluteMaxX > Mode->AbsoluteMinX) ? (Mode->AbsoluteMaxX - Mode->AbsoluteMinX) : 1;
      UINT64   RangeY = (Mode->AbsoluteMaxY > Mode->AbsoluteMinY) ? (Mode->AbsoluteMaxY - Mode->AbsoluteMinY) : 1;
      INT32    X      = (INT32)(((St.CurrentX - Mode->AbsoluteMinX) * (UINT64)Host->State.Width) / RangeX);
      INT32    Y      = (INT32)(((St.CurrentY - Mode->AbsoluteMinY) * (UINT64)Host->State.Height) / RangeY);
      BOOLEAN  Down   = ((St.ActiveButtons & EFI_ABSP_TouchActive) != 0);
      AuroraBiosHandleMouseMove (&Host->State, X, Y, Down);
    }
  }
}

// ---------------------------------------------------------------------------
// Screen Clear & UEFI Shell Launcher
// ---------------------------------------------------------------------------
STATIC
VOID
ClearGopScreen (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Black;
  if (Gop == NULL || Gop->Mode == NULL || Gop->Mode->Info == NULL) {
    return;
  }
  ZeroMem (&Black, sizeof (Black));
  Gop->Blt (
         Gop,
         &Black,
         EfiBltVideoFill,
         0,
         0,
         0,
         0,
         Gop->Mode->Info->HorizontalResolution,
         Gop->Mode->Info->VerticalResolution,
         0
         );
}

STATIC
VOID
LaunchAuroraCsmApp (
  IN EFI_HANDLE  ImageHandle
  )
{
  EFI_STATUS                         Status;
  EFI_LOADED_IMAGE_PROTOCOL          *LoadedImage = NULL;
  MEDIA_FW_VOL_FILEPATH_DEVICE_PATH  FileNode;
  EFI_DEVICE_PATH_PROTOCOL           *CsmPath     = NULL;
  EFI_HANDLE                         CsmHandle    = NULL;

  Status = gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage);
  if (EFI_ERROR (Status) || LoadedImage == NULL) {
    return;
  }

  EfiInitializeFwVolDevicepathNode (&FileNode, &mAuroraCsmFileGuid);
  CsmPath = AppendDevicePathNode (DevicePathFromHandle (LoadedImage->DeviceHandle), (EFI_DEVICE_PATH_PROTOCOL *)&FileNode);
  if (CsmPath == NULL) {
    return;
  }

  Status = gBS->LoadImage (FALSE, ImageHandle, CsmPath, NULL, 0, &CsmHandle);
  FreePool (CsmPath);
  if (!EFI_ERROR (Status) && CsmHandle != NULL) {
    gBS->StartImage (CsmHandle, NULL, NULL);
  }
}

STATIC
VOID
LaunchInternalShell (
  IN EFI_HANDLE  ImageHandle
  )
{
  EFI_STATUS                        Status;
  EFI_LOADED_IMAGE_PROTOCOL         *LoadedImage = NULL;
  MEDIA_FW_VOL_FILEPATH_DEVICE_PATH FileNode;
  EFI_DEVICE_PATH_PROTOCOL          *ShellPath   = NULL;
  EFI_HANDLE                        ShellHandle  = NULL;

  Status = gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage);
  if (EFI_ERROR (Status) || LoadedImage == NULL) {
    return;
  }

  EfiInitializeFwVolDevicepathNode (&FileNode, PcdGetPtr (PcdShellFile));
  ShellPath = AppendDevicePathNode (DevicePathFromHandle (LoadedImage->DeviceHandle), (EFI_DEVICE_PATH_PROTOCOL *)&FileNode);
  if (ShellPath == NULL) {
    return;
  }

  Status = gBS->LoadImage (FALSE, ImageHandle, ShellPath, NULL, 0, &ShellHandle);
  FreePool (ShellPath);
  if (!EFI_ERROR (Status) && ShellHandle != NULL) {
    gBS->StartImage (ShellHandle, NULL, NULL);
  }
}

// ---------------------------------------------------------------------------
// UEFI Secure Boot & Apple SEP Measured Boot Control + Telemetry
// ---------------------------------------------------------------------------
STATIC
BOOLEAN
IsUefiSecureBootEnforced (
  VOID
  )
{
  UINT8       SbVal = 0;
  UINTN       Size  = sizeof (SbVal);
  EFI_STATUS  Status;

  if (gRT == NULL) {
    return FALSE;
  }

  Status = gRT->GetVariable (EFI_SECURE_BOOT_MODE_NAME, &gEfiGlobalVariableGuid, NULL, &Size, &SbVal);
  return (!EFI_ERROR (Status) && (Size == sizeof (SbVal)) && (SbVal == SECURE_BOOT_MODE_ENABLE));
}

STATIC
VOID
ArmPhysicalPresence (
  IN BOOLEAN  Present
  )
{
  APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL  *Pp = NULL;

  if (!EFI_ERROR (gBS->LocateProtocol (&gApplePlatformPhysicalPresenceProtocolGuid, NULL, (VOID **)&Pp)) &&
      (Pp != NULL) &&
      (Pp->SetPhysicalPresence != NULL))
  {
    (VOID)Pp->SetPhysicalPresence (Pp, Present);
  }
}

STATIC
VOID
EnsureEspNvramLoaded (
  VOID
  )
{
  APPLE_ESP_NVRAM_PROTOCOL  *EspNvram = NULL;

  if (!EFI_ERROR (gBS->LocateProtocol (&gAppleEspNvramProtocolGuid, NULL, (VOID **)&EspNvram)) &&
      (EspNvram != NULL) &&
      (EspNvram->Load != NULL))
  {
    (VOID)EspNvram->Load (EspNvram, NULL);
  }
}

STATIC
EFI_STATUS
FlushEspNvramAndAuthVars (
  VOID
  )
{
  APPLE_ESP_NVRAM_PROTOCOL  *EspNvram = NULL;
  BOOLEAN                   Wrote     = FALSE;

  if (EFI_ERROR (gBS->LocateProtocol (&gAppleEspNvramProtocolGuid, NULL, (VOID **)&EspNvram)) ||
      (EspNvram == NULL) ||
      (EspNvram->Flush == NULL))
  {
    return EFI_NOT_FOUND;
  }

  return EspNvram->Flush (EspNvram, &Wrote);
}

STATIC
UINT32
CountSignatureListEntries (
  IN CONST CHAR16  *VarName,
  IN EFI_GUID      *VendorGuid
  )
{
  UINTN       Size  = 0;
  UINT8       *Buf  = NULL;
  UINTN       Off   = 0;
  UINT32      Count = 0;
  EFI_STATUS  Status;

  if (gRT == NULL) {
    return 0;
  }

  Status = gRT->GetVariable ((CHAR16 *)VarName, VendorGuid, NULL, &Size, NULL);
  if ((Status != EFI_BUFFER_TOO_SMALL) || (Size < sizeof (EFI_SIGNATURE_LIST))) {
    return 0;
  }

  Buf = AllocatePool (Size);
  if (Buf == NULL) {
    return 0;
  }

  Status = gRT->GetVariable ((CHAR16 *)VarName, VendorGuid, NULL, &Size, Buf);
  if (EFI_ERROR (Status)) {
    FreePool (Buf);
    return 0;
  }

  while ((Off + sizeof (EFI_SIGNATURE_LIST)) <= Size) {
    EFI_SIGNATURE_LIST  *List = (EFI_SIGNATURE_LIST *)(Buf + Off);
    UINTN               DataStart;
    UINTN               DataBytes;

    if ((List->SignatureListSize < sizeof (EFI_SIGNATURE_LIST)) ||
        (List->SignatureListSize > (Size - Off)))
    {
      break;
    }

    DataStart = sizeof (EFI_SIGNATURE_LIST) + (UINTN)List->SignatureHeaderSize;
    if ((DataStart <= List->SignatureListSize) && (List->SignatureSize > 0u)) {
      DataBytes = (UINTN)List->SignatureListSize - DataStart;
      Count    += (UINT32)(DataBytes / (UINTN)List->SignatureSize);
    }

    Off += (UINTN)List->SignatureListSize;
  }

  FreePool (Buf);
  return Count;
}

STATIC
VOID
FormatHexPrefix8 (
  IN  CONST UINT8  Bytes[8],
  OUT CHAR8        Out[17]
  )
{
  STATIC CONST CHAR8  Hex[] = "0123456789ABCDEF";
  UINTN               I;

  for (I = 0; I < 8u; I++) {
    Out[I * 2u]      = Hex[(Bytes[I] >> 4) & 0x0Fu];
    Out[I * 2u + 1u] = Hex[Bytes[I] & 0x0Fu];
  }

  Out[16] = '\0';
}

STATIC
VOID
RefreshSecBootTelemetry (
  IN OUT AURORA_BIOS_HOST  *Host
  )
{
  AURORA_BIOS_TELEMETRY         *Info = &Host->State.Info;
  UINT8                         SbVal = 0;
  UINT8                         SetupVal = 1;
  UINTN                         Size;
  AURORA_SECBOOT_POLICY_VAR     Policy;
  BOOLEAN                       HavePolicy = FALSE;
  dt_node_t                     *Chosen;
  CONST VOID                    *Prop;
  UINTN                         PropLen;
  AURA_WINDOWS_SECBOOT_HANDOFF  Handoff;
  BOOLEAN                       HaveDigest = FALSE;
  UINT8                         DigestPrefix[8];

  ZeroMem (DigestPrefix, sizeof (DigestPrefix));

  Info->SecureBootEnabled  = FALSE;
  Info->SetupMode          = TRUE;
  Info->SecureBootMode     = AURORA_SECBOOT_MODE_DISABLED;
  Info->KeyProfile         = AURORA_SECBOOT_PROFILE_NONE;
  Info->PkCount            = CountSignatureListEntries (EFI_PLATFORM_KEY_NAME, &gEfiGlobalVariableGuid);
  Info->KekCount           = CountSignatureListEntries (EFI_KEY_EXCHANGE_KEY_NAME, &gEfiGlobalVariableGuid);
  Info->DbCount            = CountSignatureListEntries (EFI_IMAGE_SECURITY_DATABASE, &gEfiImageSecurityDatabaseGuid);
  Info->DbxCount           = CountSignatureListEntries (EFI_IMAGE_SECURITY_DATABASE1, &gEfiImageSecurityDatabaseGuid);
  Info->AuraSecBootPresent = FALSE;
  Info->AuraPolicy         = 0;
  Info->AuraState          = 0;
  Info->AuraFlavour        = 0;
  Info->SepCsrPresent      = FALSE;
  Info->SepCsrLocked       = FALSE;
  Info->SepEventCount      = 0;
  AsciiStrCpyS (Info->SepDigestPrefix, sizeof (Info->SepDigestPrefix), "N/A");

  if (gRT != NULL) {
    Size = sizeof (SbVal);
    if (!EFI_ERROR (gRT->GetVariable (EFI_SECURE_BOOT_MODE_NAME, &gEfiGlobalVariableGuid, NULL, &Size, &SbVal))) {
      Info->SecureBootEnabled = (SbVal == SECURE_BOOT_MODE_ENABLE);
    }

    Size = sizeof (SetupVal);
    if (!EFI_ERROR (gRT->GetVariable (EFI_SETUP_MODE_NAME, &gEfiGlobalVariableGuid, NULL, &Size, &SetupVal))) {
      Info->SetupMode = (SetupVal != 0u);
    }

    ZeroMem (&Policy, sizeof (Policy));
    Size = sizeof (Policy);
    if (!EFI_ERROR (gRT->GetVariable (AURORA_SECBOOT_POLICY_VAR_NAME, &gAuroraSecBootStateGuid, NULL, &Size, &Policy)) &&
        (Size == sizeof (Policy)) &&
        (Policy.Magic == AURORA_SECBOOT_POLICY_MAGIC) &&
        (Policy.Version == AURORA_SECBOOT_POLICY_VERSION) &&
        (Policy.Crc32 == AuraSecBootCrc32 ((CONST UINT8 *)&Policy, (UINT32)OFFSET_OF (AURORA_SECBOOT_POLICY_VAR, Crc32))))
    {
      HavePolicy = TRUE;
    }

    if (Info->SecureBootEnabled) {
      Info->SecureBootMode = AURORA_SECBOOT_MODE_ENFORCE;
    } else if (HavePolicy && (Policy.Mode == AURA_UEFI_SECBOOT_AUDIT)) {
      Info->SecureBootMode = AURORA_SECBOOT_MODE_AUDIT;
    } else {
      Info->SecureBootMode = AURORA_SECBOOT_MODE_DISABLED;
    }

    if (HavePolicy && (Policy.KeyProfile <= AURORA_SECBOOT_PROFILE_CUSTOM)) {
      Info->KeyProfile = Policy.KeyProfile;
    } else if (Info->DbCount > 0u) {
      Info->KeyProfile = (Info->DbCount >= 5u) ? AURORA_SECBOOT_PROFILE_MS_AND_3P :
                         ((Info->DbCount == 2u) ? AURORA_SECBOOT_PROFILE_MS_ONLY : AURORA_SECBOOT_PROFILE_CUSTOM);
    } else {
      Info->KeyProfile = AURORA_SECBOOT_PROFILE_NONE;
    }
  }

  // Read Aura Stage 1/2 -> Mu handoff from /chosen/aura,windows-secboot-v1
  Chosen = dt_get ("/chosen");
  if (Chosen != NULL) {
    PropLen = 0;
    Prop    = dt_prop (Chosen, AURA_WIN_SECBOOT_ADT_PROP, &PropLen);
    if ((Prop == NULL) || (PropLen < sizeof (AURA_WINDOWS_SECBOOT_HANDOFF))) {
      PropLen = 0;
      Prop    = dt_prop (Chosen, AURA_WIN_SECBOOT_ADT_PROP_LEGACY, &PropLen);
    }

    if ((Prop != NULL) && (PropLen >= sizeof (AURA_WINDOWS_SECBOOT_HANDOFF))) {
      ZeroMem (&Handoff, sizeof (Handoff));
      CopyMem (&Handoff, Prop, sizeof (Handoff));
      if (AuraSecBootValidateHandoff (&Handoff, (UINT32)PropLen)) {
        Info->AuraSecBootPresent = TRUE;
        Info->AuraPolicy         = Handoff.AuraPolicy;
        Info->AuraState          = Handoff.AuraState;
        Info->AuraFlavour        = Handoff.Stage2Flavour;
        Info->SepCsrPresent      = ((Handoff.Flags & (AURA_SECBOOT_FLAG_CSR_OPEN | AURA_SECBOOT_FLAG_CSR_LOCKED)) != 0u);
        Info->SepCsrLocked       = ((Handoff.Flags & AURA_SECBOOT_FLAG_CSR_LOCKED) != 0u);
        Info->SepEventCount      = Handoff.MblEventCount;
        if (Info->SepCsrPresent) {
          CopyMem (DigestPrefix, Handoff.CsrDigest, sizeof (DigestPrefix));
          HaveDigest = TRUE;
        }
      }
    }
  }

  // Refresh live SEP CSR flags/count/digest from Aura EL2 (both EL1 and NV2 vEL2)
  if (Info->AuraSecBootPresent) {
    ARM_HVC_ARGS  Call;

    ZeroMem (&Call, sizeof (Call));
    Call.Arg0 = AURA_WIN_SECBOOT_HVC_CALL;
    Call.Arg1 = AURA_SECBOOT_HVC_OP_INFO;
    ArmCallHvc (&Call);
    if ((Call.Arg0 == AURA_WIN_SECBOOT_HVC_ACK) && (Call.Arg1 == 0ULL)) {
      UINT32  LiveFlags = (UINT32)Call.Arg2;
      Info->AuraSecBootPresent = TRUE;
      Info->SepCsrPresent      = ((LiveFlags & (AURA_SECBOOT_FLAG_CSR_OPEN | AURA_SECBOOT_FLAG_CSR_LOCKED)) != 0u);
      Info->SepCsrLocked       = ((LiveFlags & AURA_SECBOOT_FLAG_CSR_LOCKED) != 0u);
      Info->SepEventCount      = (UINT32)(Call.Arg3 >> 32);

      {
        AURA_SEP_ATTEST_INFO  *InfoStruct = AllocatePages (1);
        if (InfoStruct != NULL) {
          ZeroMem (InfoStruct, sizeof (*InfoStruct));
          WriteBackInvalidateDataCacheRange (InfoStruct, sizeof (*InfoStruct));
          ZeroMem (&Call, sizeof (Call));
          Call.Arg0 = AURA_WIN_SECBOOT_HVC_CALL;
          Call.Arg1 = AURA_SECBOOT_HVC_OP_GET_INFO_STRUCT;
          Call.Arg2 = (UINT64)(UINTN)InfoStruct;
          Call.Arg3 = sizeof (*InfoStruct);
          ArmCallHvc (&Call);
          InvalidateDataCacheRange (InfoStruct, sizeof (*InfoStruct));
          if ((Call.Arg0 == AURA_WIN_SECBOOT_HVC_ACK) && (Call.Arg1 == 0ULL)) {
            Info->SepCsrPresent = Info->SepCsrPresent || (InfoStruct->HandoffActive != 0u) || (InfoStruct->SksReady != 0u);
            Info->SepCsrLocked  = Info->SepCsrLocked || (InfoStruct->CsrLocked != 0u);
            if (Info->SepCsrPresent) {
              CopyMem (DigestPrefix, InfoStruct->CsrDigest, sizeof (DigestPrefix));
              HaveDigest = TRUE;
            }
          }
          FreePages (InfoStruct, 1);
        }
      }
    }
  }

  if (HaveDigest) {
    FormatHexPrefix8 (DigestPrefix, Info->SepDigestPrefix);
  }
}

STATIC
EFI_STATUS
WriteSecBootPolicyVar (
  IN UINT8  Mode,
  IN UINT8  KeyProfile
  )
{
  AURORA_SECBOOT_POLICY_VAR  Policy;

  if (gRT == NULL) {
    return EFI_NOT_READY;
  }

  ZeroMem (&Policy, sizeof (Policy));
  Policy.Magic      = AURORA_SECBOOT_POLICY_MAGIC;
  Policy.Version    = AURORA_SECBOOT_POLICY_VERSION;
  Policy.Mode       = Mode;
  Policy.KeyProfile = KeyProfile;
  Policy.Crc32      = AuraSecBootCrc32 ((CONST UINT8 *)&Policy, (UINT32)OFFSET_OF (AURORA_SECBOOT_POLICY_VAR, Crc32));

  return gRT->SetVariable (
                AURORA_SECBOOT_POLICY_VAR_NAME,
                &gAuroraSecBootStateGuid,
                EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                sizeof (Policy),
                &Policy
                );
}

STATIC
EFI_STATUS
EnrollProfileKeys (
  IN UINT8    Profile,
  IN BOOLEAN  IncludePk
  )
{
  SECURE_BOOT_PAYLOAD_INFO  *Keys    = NULL;
  UINT8                     KeyCount = 0;
  UINT8                     Idx;
  EFI_STATUS                Status;
  EFI_STATUS                DelSt;

  Status = GetPlatformKeyStore (&Keys, &KeyCount);
  if (EFI_ERROR (Status) || (Keys == NULL) || (KeyCount == 0u)) {
    return EFI_UNSUPPORTED;
  }

  // Index 0 = Microsoft Only, Index 1 = Microsoft + 3rd Party
  Idx = ((Profile == AURORA_SECBOOT_PROFILE_MS_ONLY) || (KeyCount < 2u)) ? 0u : 1u;

  ArmPhysicalPresence (TRUE);
  (VOID)SetSecureBootMode (CUSTOM_SECURE_BOOT_MODE);

  DelSt = DeletePlatformKey ();
  if (EFI_ERROR (DelSt) && (DelSt != EFI_NOT_FOUND)) {
    Status = DelSt;
    goto Cleanup;
  }

  DelSt = DeleteKEK ();
  if (EFI_ERROR (DelSt) && (DelSt != EFI_NOT_FOUND)) {
    Status = DelSt;
    goto Cleanup;
  }

  DelSt = DeleteDb ();
  if (EFI_ERROR (DelSt) && (DelSt != EFI_NOT_FOUND)) {
    Status = DelSt;
    goto Cleanup;
  }

  if ((Keys[Idx].KekPtr != NULL) && (Keys[Idx].KekSize > 0u)) {
    Status = EnrollFromInput (
               EFI_KEY_EXCHANGE_KEY_NAME,
               &gEfiGlobalVariableGuid,
               Keys[Idx].KekSize,
               (VOID *)Keys[Idx].KekPtr
               );
    if (EFI_ERROR (Status)) {
      goto Cleanup;
    }
  }

  if ((Keys[Idx].DbPtr != NULL) && (Keys[Idx].DbSize > 0u)) {
    Status = EnrollFromInput (
               EFI_IMAGE_SECURITY_DATABASE,
               &gEfiImageSecurityDatabaseGuid,
               Keys[Idx].DbSize,
               (VOID *)Keys[Idx].DbPtr
               );
    if (EFI_ERROR (Status)) {
      goto Cleanup;
    }
  }

  if (IncludePk && (Keys[Idx].PkPtr != NULL) && (Keys[Idx].PkSize > 0u)) {
    Status = EnrollFromInput (
               EFI_PLATFORM_KEY_NAME,
               &gEfiGlobalVariableGuid,
               Keys[Idx].PkSize,
               (VOID *)Keys[Idx].PkPtr
               );
    if (EFI_ERROR (Status)) {
      goto Cleanup;
    }
  }

  Status = EFI_SUCCESS;

Cleanup:
  (VOID)SetSecureBootMode (STANDARD_SECURE_BOOT_MODE);
  ArmPhysicalPresence (FALSE);
  return Status;
}

STATIC
EFI_STATUS
ClearPlatformKeyOnly (
  VOID
  )
{
  EFI_STATUS  Status;

  ArmPhysicalPresence (TRUE);
  (VOID)SetSecureBootMode (CUSTOM_SECURE_BOOT_MODE);

  Status = DeletePlatformKey ();
  if (Status == EFI_NOT_FOUND) {
    Status = EFI_SUCCESS;
  }

  (VOID)SetSecureBootMode (STANDARD_SECURE_BOOT_MODE);
  ArmPhysicalPresence (FALSE);
  return Status;
}

STATIC
EFI_STATUS
ClearAllSecureBootKeys (
  VOID
  )
{
  EFI_STATUS  Status;
  EFI_STATUS  Tmp;

  ArmPhysicalPresence (TRUE);
  (VOID)SetSecureBootMode (CUSTOM_SECURE_BOOT_MODE);

  Status = DeletePlatformKey ();
  if (Status == EFI_NOT_FOUND) {
    Status = EFI_SUCCESS;
  }

  if (!EFI_ERROR (Status)) {
    Tmp = DeleteKEK ();
    if (EFI_ERROR (Tmp) && (Tmp != EFI_NOT_FOUND)) {
      Status = Tmp;
    }

    Tmp = DeleteDb ();
    if (EFI_ERROR (Tmp) && (Tmp != EFI_NOT_FOUND)) {
      Status = Tmp;
    }

    Tmp = DeleteDbx ();
    if (EFI_ERROR (Tmp) && (Tmp != EFI_NOT_FOUND)) {
      Status = Tmp;
    }
  }

  (VOID)SetSecureBootMode (STANDARD_SECURE_BOOT_MODE);
  ArmPhysicalPresence (FALSE);
  return Status;
}

STATIC
EFI_STATUS
PersistCsmDisableToSavedConfig (
  IN OUT AURORA_BIOS_HOST  *Host
  )
{
  AURORA_BIOS_CONFIG  PersistCfg;
  EFI_STATUS          NvSt;
  EFI_STATUS          EspSt;
  EFI_STATUS          FlushSt;

  if (gRT == NULL) {
    return EFI_NOT_READY;
  }

  // Derive strictly from SavedConfig so unrelated unsaved edits (e.g. timeout
  // or pending boot-order reorders) are never persisted and remain discardable.
  CopyMem (&PersistCfg, &Host->State.SavedConfig, sizeof (AURORA_BIOS_CONFIG));
  PersistCfg.CsmEnable = 0u;
  if (PersistCfg.DefaultBootTarget == AURORA_BOOT_TARGET_CSM) {
    PersistCfg.DefaultBootTarget = AURORA_BOOT_TARGET_OS;
  }
  AuroraBiosConfigFinalize (&PersistCfg);

  NvSt = gRT->SetVariable (
                AURORA_BIOS_CONFIG_VAR_NAME,
                &mAuroraBiosConfigGuid,
                EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS | EFI_VARIABLE_NON_VOLATILE,
                sizeof (AURORA_BIOS_CONFIG),
                &PersistCfg
                );
  EspSt = SaveConfigToEsp (&PersistCfg);
  Host->State.Info.EspWritable = (EspSt == EFI_SUCCESS);
  if (EspSt == EFI_SUCCESS) {
    Host->State.Info.EspConfigFound = TRUE;
  }
  FlushSt = FlushEspNvramAndAuthVars ();

  DEBUG ((
    DEBUG_ERROR,
    "[AURORA SETUP] Persisted CSM lockout to saved config (NvSt=%r EspSt=%r FlushSt=%r)\r\n",
    NvSt,
    EspSt,
    FlushSt
    ));

  if (NvSt != EFI_SUCCESS) {
    return NvSt;
  }
  if (EspSt != EFI_SUCCESS) {
    return EspSt;
  }
  if (FlushSt != EFI_SUCCESS) {
    return FlushSt;
  }

  CopyMem (&Host->State.SavedConfig, &PersistCfg, sizeof (AURORA_BIOS_CONFIG));
  return EFI_SUCCESS;
}

STATIC
VOID
HandleSecBootAction (
  IN OUT AURORA_BIOS_HOST    *Host,
  IN     AURORA_BIOS_ACTION  Action,
  IN     UINT32              Arg
  )
{
  EFI_STATUS  Status           = EFI_SUCCESS;
  EFI_STATUS  FlushStatus      = EFI_SUCCESS;
  EFI_STATUS  CsmPersistStatus = EFI_SUCCESS;
  BOOLEAN     SavedHadCsm      = FALSE;
  UINT8       Profile          = Host->State.Info.KeyProfile;
  UINT8       Mode             = Host->State.Info.SecureBootMode;

  if ((Profile != AURORA_SECBOOT_PROFILE_MS_ONLY) && (Profile != AURORA_SECBOOT_PROFILE_MS_AND_3P)) {
    Profile = AURORA_SECBOOT_PROFILE_MS_AND_3P;
  }

  switch (Action) {
    case AURORA_ACTION_SECBOOT_SET_MODE:
      Mode = (UINT8)Arg;
      if (Mode == AURORA_SECBOOT_MODE_DISABLED) {
        Status = ClearPlatformKeyOnly ();
        if (!EFI_ERROR (Status)) {
          Status = WriteSecBootPolicyVar (AURA_UEFI_SECBOOT_DISABLED, Host->State.Info.KeyProfile);
        }
      } else if (Mode == AURORA_SECBOOT_MODE_AUDIT) {
        if ((Host->State.Info.KekCount == 0u) || (Host->State.Info.DbCount == 0u)) {
          Status = EnrollProfileKeys (Profile, FALSE);
        } else {
          Status = ClearPlatformKeyOnly ();
        }
        if (!EFI_ERROR (Status)) {
          Status = WriteSecBootPolicyVar (AURA_UEFI_SECBOOT_AUDIT, Profile);
        }
      } else if (Mode == AURORA_SECBOOT_MODE_ENFORCE) {
        if ((Host->State.Info.KekCount == 0u) || (Host->State.Info.DbCount == 0u) || (Host->State.Info.PkCount == 0u)) {
          Status = EnrollProfileKeys (Profile, TRUE);
        }
        if (!EFI_ERROR (Status)) {
          Status = WriteSecBootPolicyVar (AURA_UEFI_SECBOOT_ENFORCE, Profile);
        }
      }
      break;

    case AURORA_ACTION_SECBOOT_SET_PROFILE:
      Profile = ((Arg == AURORA_SECBOOT_PROFILE_MS_ONLY) ? AURORA_SECBOOT_PROFILE_MS_ONLY : AURORA_SECBOOT_PROFILE_MS_AND_3P);
      if ((Host->State.Info.KekCount > 0u) || (Host->State.Info.DbCount > 0u) || (Host->State.Info.PkCount > 0u) ||
          (Mode == AURORA_SECBOOT_MODE_AUDIT) || (Mode == AURORA_SECBOOT_MODE_ENFORCE))
      {
        Status = EnrollProfileKeys (Profile, (Mode == AURORA_SECBOOT_MODE_ENFORCE));
      }
      if (!EFI_ERROR (Status)) {
        Status = WriteSecBootPolicyVar (Mode, Profile);
      }
      break;

    case AURORA_ACTION_SECBOOT_ENROLL_DEFAULTS:
      Status = EnrollProfileKeys (Profile, (Mode == AURORA_SECBOOT_MODE_ENFORCE));
      if (!EFI_ERROR (Status)) {
        Status = WriteSecBootPolicyVar (Mode, Profile);
      }
      break;

    case AURORA_ACTION_SECBOOT_CLEAR_ALL_KEYS:
      Status = ClearAllSecureBootKeys ();
      if (!EFI_ERROR (Status)) {
        Status = WriteSecBootPolicyVar (AURA_UEFI_SECBOOT_DISABLED, AURORA_SECBOOT_PROFILE_NONE);
      }
      break;

    default:
      return;
  }

  if (!EFI_ERROR (Status)) {
    FlushStatus = FlushEspNvramAndAuthVars ();
  }

  RefreshSecBootTelemetry (Host);

  if (Host->State.Info.SecureBootEnabled) {
    Host->State.Config.CsmEnable = 0u;
    if (Host->State.Config.DefaultBootTarget == AURORA_BOOT_TARGET_CSM) {
      Host->State.Config.DefaultBootTarget = AURORA_BOOT_TARGET_OS;
    }
    SavedHadCsm = (Host->State.SavedConfig.CsmEnable != 0u) ||
                  (Host->State.SavedConfig.DefaultBootTarget == AURORA_BOOT_TARGET_CSM);
    if (SavedHadCsm) {
      CsmPersistStatus = PersistCsmDisableToSavedConfig (Host);
    }
  }

  if (EFI_ERROR (Status)) {
    CHAR8  ErrMsg[96];
    AsciiSPrint (ErrMsg, sizeof (ErrMsg), "Secure Boot update failed (%r)", Status);
    AuroraBiosSetStatus (&Host->State, ErrMsg, 0x00EF4444u);
  } else if (FlushStatus != EFI_SUCCESS) {
    CHAR8  ErrMsg[96];
    AsciiSPrint (ErrMsg, sizeof (ErrMsg), "Secure Boot changed in memory. ESP save unconfirmed (%r)", FlushStatus);
    AuroraBiosSetStatus (&Host->State, ErrMsg, 0x00EF4444u);
  } else if (CsmPersistStatus != EFI_SUCCESS) {
    CHAR8  ErrMsg[96];
    AsciiSPrint (ErrMsg, sizeof (ErrMsg), "Secure Boot Enforce active. CSM config ESP save unconfirmed (%r)", CsmPersistStatus);
    AuroraBiosSetStatus (&Host->State, ErrMsg, 0x00EF4444u);
  } else if (Action == AURORA_ACTION_SECBOOT_CLEAR_ALL_KEYS) {
    AuroraBiosSetStatus (&Host->State, "All Secure Boot keys cleared (SetupMode=1, SecureBoot=0) & flushed to ESP", 0x00F59E0Bu);
  } else if (Action == AURORA_ACTION_SECBOOT_ENROLL_DEFAULTS) {
    AuroraBiosSetStatus (&Host->State, "Default Secure Boot keys enrolled & flushed to ESP authvars", 0x0022C55Eu);
  } else if (Host->State.Info.SecureBootMode == AURORA_SECBOOT_MODE_ENFORCE) {
    AuroraBiosSetStatus (
      &Host->State,
      SavedHadCsm
        ? "UEFI Secure Boot ENABLED (Enforce) - CSM disabled & flushed to ESP"
        : "UEFI Secure Boot ENABLED (Enforce) - flushed to ESP authvars",
      0x0022C55Eu
      );
  } else if (Host->State.Info.SecureBootMode == AURORA_SECBOOT_MODE_AUDIT) {
    AuroraBiosSetStatus (&Host->State, "UEFI Secure Boot AUDIT (Verify & Log) - flushed to ESP authvars", 0x00F59E0Bu);
  } else {
    AuroraBiosSetStatus (&Host->State, "UEFI Secure Boot DISABLED (SetupMode=1) - flushed to ESP authvars", AuroraBiosGetThemeAccentHi (&Host->State));
  }
}

// ---------------------------------------------------------------------------
// Main Application Entry Point (Non-Blocking 125 Hz Live Loop)
// ---------------------------------------------------------------------------
EFI_STATUS
EFIAPI
AuroraBiosEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  AURORA_BIOS_HOST  *Host;
  EFI_STATUS        Status;
  BOOLEAN           Running     = TRUE;
  UINT32            StartMs;
  UINT32            LastSecTick = 0;

  Host = AllocateZeroPool (sizeof (AURORA_BIOS_HOST));
  if (Host == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Host->Gop);
  if (EFI_ERROR (Status) || Host->Gop == NULL || Host->Gop->Mode == NULL || Host->Gop->Mode->Info == NULL) {
    Print (L"Aurora UEFI Setup: Graphics Output Protocol not found (%r)\r\n", Status);
    FreePool (Host);
    return Status;
  }

  gBS->SetWatchdogTimer (0, 0, 0, NULL);

  AuroraBiosStateInit (
    &Host->State,
    (INT32)Host->Gop->Mode->Info->HorizontalResolution,
    (INT32)Host->Gop->Mode->Info->VerticalResolution
    );
  Host->FbBase    = (UINT32 *)(UINTN)Host->Gop->Mode->FrameBufferBase;
  Host->FbStride  = Host->Gop->Mode->Info->PixelsPerScanLine;
  Host->FbIs30Bit = (Host->Gop->Mode->Info->PixelFormat == PixelBitMask);
  Host->State.Info.GopBpp = Host->FbIs30Bit ? 30u : 32u;

  Host->SceneBuf = AllocateZeroPool ((UINTN)Host->State.Width * (UINTN)Host->State.Height * sizeof (UINT32));
  if (Host->SceneBuf == NULL) {
    FreePool (Host);
    return EFI_OUT_OF_RESOURCES;
  }

  ConnectStoragePartitions ();
  EnsureEspNvramLoaded ();
  LoadBiosConfig (Host);
  PopulateTelemetryAndBootOptions (Host);
  RefreshSecBootTelemetry (Host);
  if (Host->State.Info.SecureBootEnabled) {
    Host->State.Config.CsmEnable = 0u;
    if (Host->State.Config.DefaultBootTarget == AURORA_BOOT_TARGET_CSM) {
      Host->State.Config.DefaultBootTarget = AURORA_BOOT_TARGET_OS;
    }
  }
  if (Host->State.Config.UsbHidAutoConnect != 0u) {
    ScanUsbHidOnDemand (Host);
  } else {
    DiscoverInputProtocols (Host);
  }

  // Light up built-in MacBook Air keyboard LEDs via SoC FPWM0 immediately!
  Host->State.Info.KblActive = AuroraKblHwInit (
                                 &Host->Kbl,
                                 AuroraBiosKblLevelToPwm (Host->State.Config.KbdBacklightLevel)
                                 );

  // Bring up built-in Keyboard + Trackpad (J804 Carrier I0 Mailbox or DockChannel MTP)
  (VOID)AuroraMtpHwInit (&Host->Mtp);
  Host->State.Info.MtpActive    = Host->Mtp.Available;
  Host->State.Info.MtpKbReady   = Host->Mtp.Keyboard.Ready;
  Host->State.Info.MtpTpReady   = (Host->Mtp.MultiTouch.Ready || Host->Mtp.MultiTouch.Enabled);
  Host->State.Info.MtpFwLoaded  = Host->Mtp.FwLoaded;
  Host->State.Info.MtpPacketsRx = Host->Mtp.PacketsRx;
  AsciiStrCpyS (Host->State.Info.MtpFwSource, sizeof (Host->State.Info.MtpFwSource), Host->Mtp.FwSource);
  AsciiStrCpyS (
    Host->State.Info.InputBusName,
    sizeof (Host->State.Info.InputBusName),
    Host->Mtp.UseCarrierMailbox ? "Carrier I0 Mailbox" : "DockChannel CH1"
    );

  UpdateClock (Host);
  AuroraBiosBuildLayout (&Host->State);
  Host->State.FullRedrawNeeded = TRUE;

  DEBUG ((
    DEBUG_ERROR,
    "[AURORA SETUP] LIVE at %ux%u (%ux HiDPI, %u bpp, IRQ=%u) | BootEntries=%u | MTP: KB=%u TP=%u FW=%a | KBL=%u | NV2=%u/%u\r\n",
    Host->State.Info.GopWidth,
    Host->State.Info.GopHeight,
    (UINT32)Host->State.UiScale,
    Host->State.Info.GopBpp,
    GetInterruptState () ? 1u : 0u,
    Host->State.BootEntryCount,
    Host->State.Info.MtpKbReady ? 1u : 0u,
    Host->State.Info.MtpTpReady ? 1u : 0u,
    Host->State.Info.MtpFwSource,
    Host->State.Info.KblActive ? 1u : 0u,
    Host->State.Info.VirtSupported ? 1u : 0u,
    Host->State.Info.VirtArmed ? 1u : 0u
    ));

  if (gST->ConOut != NULL) {
    gST->ConOut->EnableCursor (gST->ConOut, FALSE);
  }
  // Clear full physical screen (including top 64px notch strip) to pure obsidian black
  ClearGopScreen (Host->Gop);

  StartMs     = BiosNowMs ();
  LastSecTick = 0;

  while (Running) {
    UINT32  NowMs     = BiosNowMs ();
    UINT32  ElapsedS  = (NowMs - StartMs) / 1000u;

    PresentDirtyRect (Host);
    PollInputs (Host, NowMs);
    Host->State.TickCount++;

    // Surgical 1-second monotonic tick: ONLY updates clock, uptime, and RX counter
    // (< 25 KiB direct VRAM burst instead of re-rendering/blitting 17 MiB!).
    if (ElapsedS != LastSecTick) {
      AURORA_DIRTY_RECT  DynRects[3];
      UINT32             DynCount;
      UINT32             R;

      LastSecTick = ElapsedS;
      Host->State.Info.UptimeSec = ElapsedS;
      UpdateClock (Host);
      DynCount = AuroraBiosRenderDynamicOnly (&Host->State, Host->SceneBuf, DynRects);
      for (R = 0; R < DynCount; R++) {
        BlitLogicalRectDirect (
          Host,
          DynRects[R].MinX,
          DynRects[R].MinY,
          DynRects[R].MaxX,
          DynRects[R].MaxY,
          TRUE
          );
      }
    }

    switch (Host->State.PendingAction) {
      case AURORA_ACTION_NONE:
        break;

      case AURORA_ACTION_SET_KBD_BACKLIGHT:
        AuroraKblHwSetBrightness (&Host->Kbl, Host->State.PendingActionArg);
        Host->State.PendingAction = AURORA_ACTION_NONE;
        break;

      case AURORA_ACTION_SECBOOT_SET_MODE:
      case AURORA_ACTION_SECBOOT_SET_PROFILE:
      case AURORA_ACTION_SECBOOT_ENROLL_DEFAULTS:
      case AURORA_ACTION_SECBOOT_CLEAR_ALL_KEYS: {
        AURORA_BIOS_ACTION  SbAct = Host->State.PendingAction;
        UINT32              SbArg = Host->State.PendingActionArg;
        Host->State.PendingAction = AURORA_ACTION_NONE;
        HandleSecBootAction (Host, SbAct, SbArg);
        break;
      }

      case AURORA_ACTION_SAVE_CONFIG:
        SaveBiosConfig (Host);
        AuroraBiosSetStatus (
          &Host->State,
          Host->State.Info.EspWritable
            ? "Settings saved to UEFI NVRAM + ESP:\\EFI\\Aurora\\bios.cfg"
            : "Settings saved to UEFI NVRAM",
          0x0022C55Eu
          );
        Host->State.PendingAction = AURORA_ACTION_NONE;
        break;

      case AURORA_ACTION_SAVE_AND_BOOT:
        SaveBiosConfig (Host);
        AuroraMtpHwYieldToConIn (&Host->Mtp);
        Host->State.PendingAction = AURORA_ACTION_NONE;
        Running = FALSE;
        break;

      case AURORA_ACTION_SAVE_AND_REBOOT:
        ArmPhysicalPresence (FALSE);
        SaveBiosConfig (Host);
        AuroraMtpHwPublishHandoff (&Host->Mtp);
        ClearGopScreen (Host->Gop);
        gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
        Running = FALSE;
        break;

      case AURORA_ACTION_DISCARD_AND_BOOT:
        AuroraMtpHwYieldToConIn (&Host->Mtp);
        Host->State.PendingAction = AURORA_ACTION_NONE;
        Running = FALSE;
        break;

      case AURORA_ACTION_REORDER_BOOT:
        Host->State.PendingAction = AURORA_ACTION_NONE;
        break;

      case AURORA_ACTION_SCAN_USB_HID:
        ScanUsbHidOnDemand (Host);
        AuroraBiosSetStatus (
          &Host->State,
          (Host->State.Info.MtpKbReady || (Host->SimplePtrCount + Host->AbsPtrCount) > 0)
            ? "Input scan complete: Built-in MTP / HID devices active"
            : "Input scan complete",
          0x0022C55Eu
          );
        Host->State.PendingAction = AURORA_ACTION_NONE;
        break;

      case AURORA_ACTION_BOOT_OPTION: {
        UINT32  Sel = Host->State.PendingActionArg;
        Host->State.PendingAction = AURORA_ACTION_NONE;
        if (Sel < Host->State.BootEntryCount) {
          AURORA_BOOT_ENTRY        *Ent      = &Host->State.BootEntries[Sel];
          AURORA_HOST_BOOT_TARGET  *Tgt      = (Ent->HostSlot < AURORA_BIOS_MAX_BOOT_ENTRIES) ? &Host->BootTargets[Ent->HostSlot] : NULL;
          BOOLEAN                  Attempted = FALSE;
          EFI_STATUS               BootSt    = EFI_NOT_FOUND;

          if (Ent->MediaKind == AURORA_MEDIA_USB && Host->State.Config.ExternalUsbBoot == 0u) {
            AuroraBiosSetStatus (&Host->State, "External USB Boot is disabled in Settings", 0x00EF4444u);
          } else if (Ent->MediaKind == AURORA_MEDIA_CSM && IsUefiSecureBootEnforced ()) {
            DEBUG ((DEBUG_ERROR, "[AURORA SETUP] Blocked CSM boot option while UEFI Secure Boot is Enforced\r\n"));
            AuroraBiosSetStatus (&Host->State, "CSM boot blocked while UEFI Secure Boot is Enforced", 0x00EF4444u);
          } else if (Tgt != NULL && Tgt->InUse) {
            SaveBiosConfig (Host);
            AuroraMtpHwYieldToConIn (&Host->Mtp);
            ClearGopScreen (Host->Gop);
            if (gST->ConOut != NULL) {
              gST->ConOut->EnableCursor (gST->ConOut, TRUE);
            }

            if (Tgt->IsNvram) {
              UINTN  K;
              for (K = 0; K < Host->BootOptionCount; K++) {
                if ((UINT16)Host->BootOptions[K].OptionNumber == Tgt->OptionNumber) {
                  EfiBootManagerBoot (&Host->BootOptions[K]);
                  BootSt    = Host->BootOptions[K].Status;
                  Attempted = TRUE;
                  break;
                }
              }
            } else if (!Tgt->IsPxe && Tgt->DevicePath != NULL) {
              EFI_HANDLE  BootImgHandle = NULL;
              Attempted = TRUE;
              EfiSignalEventReadyToBoot ();
              BootSt = gBS->LoadImage (TRUE, ImageHandle, Tgt->DevicePath, NULL, 0, &BootImgHandle);
              if (!EFI_ERROR (BootSt) && BootImgHandle != NULL) {
                BootSt = gBS->StartImage (BootImgHandle, NULL, NULL);
              }
            } else if (Tgt->IsPxe) {
              UINTN  K;
              for (K = 0; K < Host->BootOptionCount; K++) {
                if (IsDevicePathNetwork (Host->BootOptions[K].FilePath)) {
                  EfiBootManagerBoot (&Host->BootOptions[K]);
                  BootSt    = Host->BootOptions[K].Status;
                  Attempted = TRUE;
                  break;
                }
              }
              if (!Attempted && Tgt->DevicePath != NULL) {
                EFI_BOOT_MANAGER_LOAD_OPTION  PxeOpt;
                Attempted = TRUE;
                BootSt = EfiBootManagerInitializeLoadOption (
                           &PxeOpt,
                           LoadOptionNumberUnassigned,
                           LoadOptionTypeBoot,
                           LOAD_OPTION_ACTIVE,
                           L"ARM64 Network Boot (PXE)",
                           Tgt->DevicePath,
                           NULL,
                           0
                           );
                if (!EFI_ERROR (BootSt)) {
                  EfiBootManagerBoot (&PxeOpt);
                  BootSt = PxeOpt.Status;
                  EfiBootManagerFreeLoadOption (&PxeOpt);
                }
              }
            }

            AuroraMtpHwResume (&Host->Mtp);
            if (gST->ConOut != NULL) {
              gST->ConOut->EnableCursor (gST->ConOut, FALSE);
            }
            ClearGopScreen (Host->Gop);
            Host->State.FullRedrawNeeded = TRUE;
            AuroraBiosSetStatus (
              &Host->State,
              (!Attempted || EFI_ERROR (BootSt))
                ? "Selected boot entry failed or returned to Setup"
                : "Boot option returned to Aurora UEFI Setup",
              0x00F59E0Bu
              );
          }
        }
        break;
      }

      case AURORA_ACTION_LAUNCH_CSM:
        Host->State.PendingAction = AURORA_ACTION_NONE;
        if (IsUefiSecureBootEnforced ()) {
          DEBUG ((DEBUG_ERROR, "[AURORA SETUP] Blocked AuroraCsm launch while UEFI Secure Boot is Enforced\r\n"));
          AuroraBiosSetStatus (
            &Host->State,
            "CSM blocked: UEFI Secure Boot is Enforced (switch Secure Boot to Audit/Disabled first)",
            0x00EF4444u
            );
          break;
        }
        SaveBiosConfig (Host);
        AuroraMtpHwPublishHandoff (&Host->Mtp);
        ClearGopScreen (Host->Gop);
        LaunchAuroraCsmApp (ImageHandle);
        AuroraMtpHwResume (&Host->Mtp);
        if (gST->ConOut != NULL) {
          gST->ConOut->EnableCursor (gST->ConOut, FALSE);
        }
        ClearGopScreen (Host->Gop);
        Host->State.FullRedrawNeeded = TRUE;
        AuroraBiosSetStatus (&Host->State, "Aurora CSM session returned to Setup", 0x00F59E0Bu);
        break;

      case AURORA_ACTION_LAUNCH_SHELL:
        Host->State.PendingAction = AURORA_ACTION_NONE;
        AuroraMtpHwYieldToConIn (&Host->Mtp);
        ClearGopScreen (Host->Gop);
        if (gST->ConOut != NULL) {
          gST->ConOut->EnableCursor (gST->ConOut, TRUE);
        }
        LaunchInternalShell (ImageHandle);
        AuroraMtpHwResume (&Host->Mtp);
        if (gST->ConOut != NULL) {
          gST->ConOut->EnableCursor (gST->ConOut, FALSE);
        }
        ClearGopScreen (Host->Gop);
        Host->State.FullRedrawNeeded = TRUE;
        AuroraBiosSetStatus (&Host->State, "Returned from UEFI Shell", AuroraBiosGetThemeAccentHi (&Host->State));
        break;

      case AURORA_ACTION_POWER_OFF:
        ArmPhysicalPresence (FALSE);
        AuroraMtpHwPublishHandoff (&Host->Mtp);
        ClearGopScreen (Host->Gop);
        gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);
        Running = FALSE;
        break;

      default:
        Host->State.PendingAction = AURORA_ACTION_NONE;
        break;
    }

    if (Running) {
      // Yield via architectural WFI when at EL1 under Aura carrier: HCR_EL2.TWI
      // traps guest WFI safely (preserving GPRs on T8152/T8142/T6031), drives
      // the unlocked 60 FPS BGRA->X2R10G10B10 shadow scanout converter (160
      // lines/WFI), and pumps the EL2 MTP/input loop at 1 kHz. Never execute
      // bare WFI at EL2.
      UINT64  CurrentEl = 0;
      __asm__ volatile ("mrs %0, CurrentEL" : "=r" (CurrentEl));
      if (((CurrentEl >> 2) & 3ULL) == 1ULL && GetInterruptState ()) {
        __asm__ volatile ("wfi" ::: "memory");
      } else {
        gBS->Stall (4000);
      }
    }
  }

  ArmPhysicalPresence (FALSE);
  ClearGopScreen (Host->Gop);
  if (gST->ConOut != NULL) {
    gST->ConOut->EnableCursor (gST->ConOut, TRUE);
  }
  if (Host->BootOptions != NULL) {
    EfiBootManagerFreeLoadOptions (Host->BootOptions, Host->BootOptionCount);
  }
  FreeBootTargets (Host);
  FreeInputProtocols (Host);
  FreePool (Host->SceneBuf);
  FreePool (Host);

  return EFI_ABORTED;
}
