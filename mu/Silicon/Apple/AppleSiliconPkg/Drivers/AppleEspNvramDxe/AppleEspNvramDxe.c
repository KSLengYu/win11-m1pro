/** @file
  AppleEspNvramDxe - Persistent UEFI NVRAM backed by a dual-slot CRC32-verified
  binary store on the GPT FAT32 ESP (\EFI\Aurora\nvram_a.bin and nvram_b.bin).

  Invariants:
    - Only strictly non-volatile (EFI_VARIABLE_NON_VOLATILE | BS) variables are
      persisted; volatile variables (including Mu phase indicators EOD/RTB/EBS)
      and MemoryTypeInformation are never stored or overwritten.
    - All FAT32 I/O executes at <= TPL_CALLBACK (never at TPL_NOTIFY or after
      ExitBootServices).
    - Dual-slot A/B with monotonic generation + dual CRC32 guarantees atomic
      power-loss safety; unchanged snapshots skip flash writes via canonical
      payload CRC32 comparison.
    - Flushes on ReadyToBoot (TPL_CALLBACK), BeforeExitBootServices
      (TPL_CALLBACK), ResetNotification, and explicit protocol Flush().

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <PiDxe.h>

#include <Guid/EventGroup.h>
#include <Guid/FileInfo.h>
#include <Guid/Gpt.h>
#include <Guid/VariableFormat.h>
#include <IndustryStandard/AuraSecBootHandoff.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/AppleEspNvram.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/PartitionInfo.h>
#include <Protocol/ResetNotification.h>
#include <Protocol/SimpleFileSystem.h>

#include "AppleEspNvramCore.h"

#define APPLE_ESP_NVRAM_DIR_PATH        L"\\EFI\\Aurora"
#define APPLE_ESP_NVRAM_SLOT_A_PATH     L"\\EFI\\Aurora\\nvram_a.bin"
#define APPLE_ESP_NVRAM_SLOT_B_PATH     L"\\EFI\\Aurora\\nvram_b.bin"
#define APPLE_ESP_AUTHVARS_SLOT_A_PATH  L"\\EFI\\Aurora\\authvars_a.bin"
#define APPLE_ESP_AUTHVARS_SLOT_B_PATH  L"\\EFI\\Aurora\\authvars_b.bin"

typedef struct {
  UINT8   VendorGuid[16];
  UINT32  Attributes;
  UINT8   *NameUtf16Le;
  UINT16  NameBytes;
  UINT8   *Data;
  UINT32  DataSize;
} COLLECTED_NV_VAR;

typedef struct {
  UINTN  Restored;
  UINTN  Skipped;
} RESTORE_CTX;

STATIC BOOLEAN               mLoaded                = FALSE;
STATIC BOOLEAN               mVolumeBound           = FALSE;
STATIC EFI_GUID              mBoundPartitionGuid;
STATIC UINT32                mBoundPartitionNumber  = 0;
STATIC BOOLEAN               mHasSnapshotOnEsp      = FALSE;
STATIC BOOLEAN               mFlushing              = FALSE;
STATIC BOOLEAN               mExitedBootServices    = FALSE;
STATIC BOOLEAN               mResetNotifyRegistered = FALSE;
STATIC APPLE_ESP_NVRAM_SLOT  mActiveSlot            = APPLE_ESP_NVRAM_SLOT_NONE;
STATIC UINT64                mGeneration            = 0;
STATIC UINT32                mLastFlushedPayloadCrc = 0;

STATIC BOOLEAN               mHasAuthVarsOnEsp         = FALSE;
STATIC APPLE_ESP_NVRAM_SLOT  mAuthVarsActiveSlot       = APPLE_ESP_NVRAM_SLOT_NONE;
STATIC UINT64                mAuthVarsGeneration       = 0;
STATIC UINT32                mAuthVarsLastPayloadCrc   = 0;

STATIC EFI_EVENT  mReadyToBootEvent           = NULL;
STATIC EFI_EVENT  mBeforeExitBootServicesEvent = NULL;
STATIC EFI_EVENT  mExitBootServicesEvent      = NULL;
STATIC EFI_EVENT  mResetNotifyProtocolEvent   = NULL;
STATIC VOID       *mResetNotifyReg            = NULL;
STATIC EFI_HANDLE mProtocolHandle             = NULL;

STATIC
EFI_TPL
GetCurrentTpl (
  VOID
  )
{
  EFI_TPL  Tpl;

  Tpl = gBS->RaiseTPL (TPL_HIGH_LEVEL);
  gBS->RestoreTPL (Tpl);
  return Tpl;
}

STATIC
BOOLEAN
InspectVolumeCandidate (
  IN  EFI_HANDLE                        Handle,
  OUT APPLE_ESP_NVRAM_VOLUME_CANDIDATE  *OutCandidate,
  OUT EFI_GUID                          *OutPartGuid
  )
{
  EFI_BLOCK_IO_PROTOCOL        *BlockIo  = NULL;
  EFI_PARTITION_INFO_PROTOCOL  *PartInfo = NULL;
  EFI_DEVICE_PATH_PROTOCOL     *DevPath  = NULL;
  EFI_DEVICE_PATH_PROTOCOL     *Node;

  ZeroMem (OutCandidate, sizeof (*OutCandidate));
  ZeroMem (OutPartGuid, sizeof (*OutPartGuid));

  if (EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo)) ||
      (BlockIo == NULL) ||
      (BlockIo->Media == NULL))
  {
    return FALSE;
  }

  if (BlockIo->Media->RemovableMedia) {
    OutCandidate->Flags |= APPLE_ESP_VOL_FLAG_REMOVABLE;
  }

  if (!BlockIo->Media->ReadOnly) {
    OutCandidate->Flags |= APPLE_ESP_VOL_FLAG_WRITABLE;
  }

  if (!EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiPartitionInfoProtocolGuid, (VOID **)&PartInfo)) &&
      (PartInfo != NULL) &&
      (PartInfo->Type == PARTITION_TYPE_GPT) &&
      ((PartInfo->System == 1) ||
       CompareGuid (&PartInfo->Info.Gpt.PartitionTypeGUID, &gEfiPartTypeSystemPartGuid)))
  {
    OutCandidate->Flags |= APPLE_ESP_VOL_FLAG_GPT_ESP;
    CopyGuid (OutPartGuid, &PartInfo->Info.Gpt.UniquePartitionGUID);
    CopyMem (OutCandidate->UniquePartitionGuid, &PartInfo->Info.Gpt.UniquePartitionGUID, 16u);
  }

  if (EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiDevicePathProtocolGuid, (VOID **)&DevPath)) ||
      (DevPath == NULL))
  {
    return FALSE;
  }

  for (Node = DevPath; !IsDevicePathEnd (Node); Node = NextDevicePathNode (Node)) {
    UINT8  Type    = DevicePathType (Node);
    UINT8  SubType = DevicePathSubType (Node);

    if (Type == MESSAGING_DEVICE_PATH) {
      if ((SubType == MSG_USB_DP) ||
          (SubType == MSG_USB_CLASS_DP) ||
          (SubType == MSG_USB_WWID_DP) ||
          (SubType == MSG_SD_DP) ||
          (SubType == MSG_EMMC_DP))
      {
        OutCandidate->Flags |= APPLE_ESP_VOL_FLAG_EXTERNAL_BUS;
      }
    } else if (Type == MEDIA_DEVICE_PATH) {
      if ((SubType == MEDIA_PIWG_FW_VOL_DP) ||
          (SubType == MEDIA_PIWG_FW_FILE_DP) ||
          (SubType == MEDIA_CDROM_DP) ||
          (SubType == MEDIA_RAM_DISK_DP))
      {
        OutCandidate->Flags |= APPLE_ESP_VOL_FLAG_NON_DISK_MEDIA;
      } else if ((SubType == MEDIA_HARDDRIVE_DP) &&
                 (DevicePathNodeLength (Node) >= sizeof (HARDDRIVE_DEVICE_PATH)))
      {
        CONST HARDDRIVE_DEVICE_PATH  *Hd = (CONST HARDDRIVE_DEVICE_PATH *)Node;

        if ((Hd->MBRType == MBR_TYPE_EFI_PARTITION_TABLE_HEADER) &&
            (Hd->SignatureType == SIGNATURE_TYPE_GUID))
        {
          OutCandidate->PartitionNumber = Hd->PartitionNumber;
        }
      }
    }
  }

  return TRUE;
}

STATIC
EFI_STATUS
TryOpenWritableEspOnHandle (
  IN  EFI_HANDLE         Handle,
  OUT EFI_FILE_PROTOCOL  **OutRoot
  )
{
  EFI_STATUS                       Status;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *EfiDir;

  Status = gBS->HandleProtocol (Handle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
  if (EFI_ERROR (Status) || (Fs == NULL)) {
    return EFI_NOT_FOUND;
  }

  Root   = NULL;
  Status = Fs->OpenVolume (Fs, &Root);
  if (EFI_ERROR (Status) || (Root == NULL)) {
    return EFI_NOT_FOUND;
  }

  EfiDir = NULL;
  Status = Root->Open (
                   Root,
                   &EfiDir,
                   L"\\EFI",
                   EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE,
                   0
                   );
  if (EFI_ERROR (Status) || (EfiDir == NULL)) {
    Root->Close (Root);
    return EFI_NOT_FOUND;
  }

  EfiDir->Close (EfiDir);
  *OutRoot = Root;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
DiscoverAndBindInternalEsp (
  OUT EFI_FILE_PROTOCOL  **OutRoot
  )
{
  EFI_STATUS                        Status;
  EFI_HANDLE                        *Handles    = NULL;
  UINTN                             Count       = 0;
  APPLE_ESP_NVRAM_VOLUME_CANDIDATE  *Candidates = NULL;
  EFI_GUID                          *PartGuids  = NULL;
  UINTN                             BestIdx     = 0;
  UINTN                             i;

  *OutRoot = NULL;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleFileSystemProtocolGuid,
                  NULL,
                  &Count,
                  &Handles
                  );
  if (EFI_ERROR (Status) || (Handles == NULL) || (Count == 0)) {
    return EFI_NOT_FOUND;
  }

  Candidates = AllocateZeroPool (Count * sizeof (APPLE_ESP_NVRAM_VOLUME_CANDIDATE));
  PartGuids  = AllocateZeroPool (Count * sizeof (EFI_GUID));
  if ((Candidates == NULL) || (PartGuids == NULL)) {
    if (Candidates != NULL) {
      FreePool (Candidates);
    }

    if (PartGuids != NULL) {
      FreePool (PartGuids);
    }

    FreePool (Handles);
    return EFI_OUT_OF_RESOURCES;
  }

  //
  // Strictly evaluate internal, non-removable, non-USB/SD/eMMC GPT EFI System
  // Partitions. External and non-ESP volumes are filtered out before opening
  // SimpleFS so plugged-in USB media is never read or written.
  //
  for (i = 0; i < Count; i++) {
    APPLE_ESP_NVRAM_VOLUME_CANDIDATE  PreCheck;
    EFI_FILE_PROTOCOL                 *ProbeRoot = NULL;

    if (!InspectVolumeCandidate (Handles[i], &Candidates[i], &PartGuids[i])) {
      continue;
    }

    PreCheck        = Candidates[i];
    PreCheck.Flags |= APPLE_ESP_VOL_FLAG_HAS_EFI_DIR;
    if (!AppleEspNvramIsVolumeCandidateEligible (&PreCheck)) {
      continue;
    }

    if (!EFI_ERROR (TryOpenWritableEspOnHandle (Handles[i], &ProbeRoot))) {
      ProbeRoot->Close (ProbeRoot);
      Candidates[i].Flags |= APPLE_ESP_VOL_FLAG_HAS_EFI_DIR;
    }
  }

  if (!AppleEspNvramSelectVolume (Candidates, Count, &BestIdx)) {
    FreePool (PartGuids);
    FreePool (Candidates);
    FreePool (Handles);
    return EFI_NOT_FOUND;
  }

  Status = TryOpenWritableEspOnHandle (Handles[BestIdx], OutRoot);
  if (!EFI_ERROR (Status)) {
    CopyGuid (&mBoundPartitionGuid, &PartGuids[BestIdx]);
    mBoundPartitionNumber = Candidates[BestIdx].PartitionNumber;
    mVolumeBound          = TRUE;
    DEBUG ((
      DEBUG_INFO,
      "AppleEspNvram: bound internal GPT ESP part=%u guid=%g\n",
      mBoundPartitionNumber,
      &mBoundPartitionGuid
      ));
  }

  FreePool (PartGuids);
  FreePool (Candidates);
  FreePool (Handles);
  return Status;
}

STATIC
EFI_STATUS
OpenBoundEspRoot (
  OUT EFI_FILE_PROTOCOL  **OutRoot
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       i;

  *OutRoot = NULL;

  if (!mVolumeBound) {
    return EFI_NOT_READY;
  }

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleFileSystemProtocolGuid,
                  NULL,
                  &Count,
                  &Handles
                  );
  if (EFI_ERROR (Status) || (Handles == NULL) || (Count == 0)) {
    return EFI_NOT_FOUND;
  }

  for (i = 0; i < Count; i++) {
    APPLE_ESP_NVRAM_VOLUME_CANDIDATE  Candidate;
    EFI_GUID                          PartGuid;

    if (!InspectVolumeCandidate (Handles[i], &Candidate, &PartGuid)) {
      continue;
    }

    if ((Candidate.PartitionNumber != mBoundPartitionNumber) ||
        !CompareGuid (&PartGuid, &mBoundPartitionGuid))
    {
      continue;
    }

    Candidate.Flags |= APPLE_ESP_VOL_FLAG_HAS_EFI_DIR;
    if (!AppleEspNvramIsVolumeCandidateEligible (&Candidate)) {
      continue;
    }

    Status = TryOpenWritableEspOnHandle (Handles[i], OutRoot);
    FreePool (Handles);
    return Status;
  }

  FreePool (Handles);
  return EFI_NOT_FOUND;
}

STATIC
EFI_STATUS
ReadEspFileBounded (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CONST CHAR16       *Path,
  OUT UINT8              **OutBuf,
  OUT UINTN              *OutLen
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL  *File = NULL;
  EFI_FILE_INFO      *Info = NULL;
  UINTN              InfoSize;
  UINT64             FileSize;
  UINT8              *Buf;
  UINTN              TotalRead;

  *OutBuf = NULL;
  *OutLen = 0;

  Status = Root->Open (Root, &File, (CHAR16 *)Path, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status) || (File == NULL)) {
    return EFI_NOT_FOUND;
  }

  InfoSize = sizeof (EFI_FILE_INFO) + 256u;
  Info     = AllocateZeroPool (InfoSize);
  if (Info == NULL) {
    File->Close (File);
    return EFI_OUT_OF_RESOURCES;
  }

  Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
  if (Status == EFI_BUFFER_TOO_SMALL) {
    FreePool (Info);
    Info = AllocateZeroPool (InfoSize);
    if (Info == NULL) {
      File->Close (File);
      return EFI_OUT_OF_RESOURCES;
    }

    Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
  }

  if (EFI_ERROR (Status)) {
    FreePool (Info);
    File->Close (File);
    return Status;
  }

  FileSize = Info->FileSize;
  FreePool (Info);

  if ((FileSize < APPLE_ESP_NVRAM_HEADER_SIZE) || (FileSize > APPLE_ESP_NVRAM_MAX_BLOB_SIZE)) {
    File->Close (File);
    return EFI_VOLUME_CORRUPTED;
  }

  Buf = AllocatePool ((UINTN)FileSize);
  if (Buf == NULL) {
    File->Close (File);
    return EFI_OUT_OF_RESOURCES;
  }

  TotalRead = 0;
  while (TotalRead < (UINTN)FileSize) {
    UINTN  Chunk = (UINTN)FileSize - TotalRead;
    Status = File->Read (File, &Chunk, Buf + TotalRead);
    if (EFI_ERROR (Status) || (Chunk == 0)) {
      FreePool (Buf);
      File->Close (File);
      return EFI_DEVICE_ERROR;
    }

    TotalRead += Chunk;
  }

  File->Close (File);
  *OutBuf = Buf;
  *OutLen = TotalRead;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
WriteEspFileAtomicSlot (
  IN EFI_FILE_PROTOCOL  *Root,
  IN CONST CHAR16       *Path,
  IN CONST UINT8        *Buf,
  IN UINTN              Len
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL  *Dir  = NULL;
  EFI_FILE_PROTOCOL  *Old  = NULL;
  EFI_FILE_PROTOCOL  *File = NULL;
  UINTN              Written;

  Status = Root->Open (
                   Root,
                   &Dir,
                   APPLE_ESP_NVRAM_DIR_PATH,
                   EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                   EFI_FILE_DIRECTORY
                   );
  if (EFI_ERROR (Status) || (Dir == NULL)) {
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }

  Dir->Close (Dir);

  //
  // Delete any pre-existing target slot file so shrinking blobs never retain
  // stale trailing bytes in FAT32.
  //
  Status = Root->Open (Root, &Old, (CHAR16 *)Path, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
  if (Status == EFI_SUCCESS) {
    if (Old == NULL) {
      return EFI_DEVICE_ERROR;
    }

    Status = Old->Delete (Old);
    if (Status != EFI_SUCCESS) {
      return Status;
    }
  } else if (Status != EFI_NOT_FOUND) {
    return Status;
  }

  Status = Root->Open (
                   Root,
                   &File,
                   (CHAR16 *)Path,
                   EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                   0
                   );
  if (EFI_ERROR (Status) || (File == NULL)) {
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }

  Written = 0;
  while (Written < Len) {
    UINTN  Chunk = Len - Written;
    Status = File->Write (File, &Chunk, (VOID *)(Buf + Written));
    if ((Status != EFI_SUCCESS) || (Chunk == 0)) {
      File->Close (File);
      return (Status != EFI_SUCCESS) ? Status : EFI_DEVICE_ERROR;
    }

    Written += Chunk;
  }

  Status = File->Flush (File);
  File->Close (File);
  return Status;
}

STATIC
BOOLEAN
ProbeAuthVarsSlot (
  IN  EFI_FILE_PROTOCOL     *Root,
  IN  CONST CHAR16          *Path,
  OUT AURA_AUTHVARS_HEADER  *OutHdr
  )
{
  EFI_STATUS            Status;
  EFI_FILE_PROTOCOL     *File = NULL;
  EFI_FILE_INFO         *Info = NULL;
  UINTN                 InfoSize;
  UINT64                FileSize;
  UINTN                 ExpectedSize;
  UINT8                 *Buf;
  UINTN                 TotalRead;
  AURA_AUTHVARS_HEADER  Hdr;
  UINT32                ExpectedHdrCrc;
  UINT32                ExpectedPayCrc;

  ZeroMem (OutHdr, sizeof (*OutHdr));
  ExpectedSize = sizeof (AURA_AUTHVARS_HEADER) + AURA_AUTHVARS_STORE_SIZE;

  Status = Root->Open (Root, &File, (CHAR16 *)Path, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status) || (File == NULL)) {
    return FALSE;
  }

  InfoSize = sizeof (EFI_FILE_INFO) + 256u;
  Info     = AllocateZeroPool (InfoSize);
  if (Info == NULL) {
    File->Close (File);
    return FALSE;
  }

  Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
  if (Status == EFI_BUFFER_TOO_SMALL) {
    FreePool (Info);
    Info = AllocateZeroPool (InfoSize);
    if (Info == NULL) {
      File->Close (File);
      return FALSE;
    }

    Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
  }

  if (EFI_ERROR (Status)) {
    FreePool (Info);
    File->Close (File);
    return FALSE;
  }

  FileSize = Info->FileSize;
  FreePool (Info);
  if (FileSize != (UINT64)ExpectedSize) {
    File->Close (File);
    return FALSE;
  }

  Buf = AllocatePool (ExpectedSize);
  if (Buf == NULL) {
    File->Close (File);
    return FALSE;
  }

  TotalRead = 0;
  while (TotalRead < ExpectedSize) {
    UINTN  Chunk = ExpectedSize - TotalRead;
    Status = File->Read (File, &Chunk, Buf + TotalRead);
    if (EFI_ERROR (Status) || (Chunk == 0)) {
      FreePool (Buf);
      File->Close (File);
      return FALSE;
    }

    TotalRead += Chunk;
  }

  File->Close (File);

  CopyMem (&Hdr, Buf, sizeof (Hdr));
  if ((Hdr.Magic != AURA_AUTHVARS_MAGIC) ||
      (Hdr.Version != AURA_AUTHVARS_VERSION) ||
      (Hdr.StoreSize != AURA_AUTHVARS_STORE_SIZE))
  {
    FreePool (Buf);
    return FALSE;
  }

  ExpectedHdrCrc = AuraSecBootCrc32 (
                     (CONST UINT8 *)&Hdr,
                     (UINT32)OFFSET_OF (AURA_AUTHVARS_HEADER, HeaderCrc32)
                     );
  if (ExpectedHdrCrc != Hdr.HeaderCrc32) {
    FreePool (Buf);
    return FALSE;
  }

  ExpectedPayCrc = AuraSecBootCrc32 (Buf + sizeof (AURA_AUTHVARS_HEADER), AURA_AUTHVARS_STORE_SIZE);
  FreePool (Buf);
  if (ExpectedPayCrc != Hdr.PayloadCrc32) {
    return FALSE;
  }

  CopyMem (OutHdr, &Hdr, sizeof (Hdr));
  return TRUE;
}

STATIC
VOID
ProbeExistingAuthVarsSlots (
  IN EFI_FILE_PROTOCOL  *Root
  )
{
  AURA_AUTHVARS_HEADER  HdrA;
  AURA_AUTHVARS_HEADER  HdrB;
  BOOLEAN               ValidA;
  BOOLEAN               ValidB;

  ValidA = ProbeAuthVarsSlot (Root, APPLE_ESP_AUTHVARS_SLOT_A_PATH, &HdrA);
  ValidB = ProbeAuthVarsSlot (Root, APPLE_ESP_AUTHVARS_SLOT_B_PATH, &HdrB);

  if (ValidA && (!ValidB || (HdrA.Generation >= HdrB.Generation))) {
    mAuthVarsActiveSlot     = APPLE_ESP_NVRAM_SLOT_A;
    mAuthVarsGeneration     = HdrA.Generation;
    mAuthVarsLastPayloadCrc = HdrA.PayloadCrc32;
    mHasAuthVarsOnEsp       = TRUE;
    DEBUG ((
      DEBUG_INFO,
      "AppleEspNvram: authvars slot A active gen=%Lu crc=0x%08x\n",
      mAuthVarsGeneration,
      mAuthVarsLastPayloadCrc
      ));
  } else if (ValidB) {
    mAuthVarsActiveSlot     = APPLE_ESP_NVRAM_SLOT_B;
    mAuthVarsGeneration     = HdrB.Generation;
    mAuthVarsLastPayloadCrc = HdrB.PayloadCrc32;
    mHasAuthVarsOnEsp       = TRUE;
    DEBUG ((
      DEBUG_INFO,
      "AppleEspNvram: authvars slot B active gen=%Lu crc=0x%08x\n",
      mAuthVarsGeneration,
      mAuthVarsLastPayloadCrc
      ));
  } else {
    mAuthVarsActiveSlot     = APPLE_ESP_NVRAM_SLOT_NONE;
    mAuthVarsGeneration     = 0;
    mAuthVarsLastPayloadCrc = 0;
    mHasAuthVarsOnEsp       = FALSE;
  }
}

STATIC
EFI_STATUS
FlushAuthVarsStoreToEsp (
  IN  EFI_FILE_PROTOCOL  *Root,
  OUT BOOLEAN            *OutWrote
  )
{
  UINT64                       StoreAddr;
  UINT32                       StoreSize;
  CONST VARIABLE_STORE_HEADER  *StoreHdr;
  UINT32                       PayloadCrc;
  UINT64                       NextGen;
  APPLE_ESP_NVRAM_SLOT         TargetSlot;
  CONST CHAR16                 *TargetPath;
  UINTN                        TotalLen;
  UINT8                        *Blob;
  AURA_AUTHVARS_HEADER         Hdr;
  EFI_STATUS                   Status;

  *OutWrote = FALSE;

  StoreAddr = PcdGet64 (PcdEmuVariableNvStoreReserved);
  StoreSize = PcdGet32 (PcdVariableStoreSize);
  if ((StoreAddr == 0ULL) || (StoreSize != AURA_AUTHVARS_STORE_SIZE)) {
    // Ordinary NVRAM may still have been saved on a platform without
    // an authenticated store. Warn callers that need both stores.
    return EFI_WARN_WRITE_FAILURE;
  }

  StoreHdr = (CONST VARIABLE_STORE_HEADER *)(UINTN)StoreAddr;
  if (!CompareGuid (&StoreHdr->Signature, &gEfiAuthenticatedVariableGuid) ||
      (StoreHdr->Size != StoreSize) ||
      (StoreHdr->Format != VARIABLE_STORE_FORMATTED) ||
      (StoreHdr->State != VARIABLE_STORE_HEALTHY))
  {
    return EFI_COMPROMISED_DATA;
  }

  PayloadCrc = AuraSecBootCrc32 ((CONST UINT8 *)(UINTN)StoreAddr, StoreSize);
  if (mHasAuthVarsOnEsp && (PayloadCrc == mAuthVarsLastPayloadCrc)) {
    return EFI_SUCCESS;
  }

  NextGen = mAuthVarsGeneration + 1ULL;
  if (NextGen == 0ULL) {
    NextGen = 1ULL;
  }

  ZeroMem (&Hdr, sizeof (Hdr));
  Hdr.Magic        = AURA_AUTHVARS_MAGIC;
  Hdr.Version      = AURA_AUTHVARS_VERSION;
  Hdr.Generation   = NextGen;
  Hdr.StoreSize    = StoreSize;
  Hdr.PayloadCrc32 = PayloadCrc;
  Hdr.Reserved     = 0u;
  Hdr.HeaderCrc32  = AuraSecBootCrc32 (
                       (CONST UINT8 *)&Hdr,
                       (UINT32)OFFSET_OF (AURA_AUTHVARS_HEADER, HeaderCrc32)
                       );

  TotalLen = sizeof (AURA_AUTHVARS_HEADER) + StoreSize;
  Blob     = AllocatePool (TotalLen);
  if (Blob == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  CopyMem (Blob, &Hdr, sizeof (Hdr));
  CopyMem (Blob + sizeof (Hdr), (CONST VOID *)(UINTN)StoreAddr, StoreSize);

  TargetSlot = (mAuthVarsActiveSlot == APPLE_ESP_NVRAM_SLOT_A)
               ? APPLE_ESP_NVRAM_SLOT_B
               : APPLE_ESP_NVRAM_SLOT_A;
  TargetPath = (TargetSlot == APPLE_ESP_NVRAM_SLOT_A)
               ? APPLE_ESP_AUTHVARS_SLOT_A_PATH
               : APPLE_ESP_AUTHVARS_SLOT_B_PATH;

  Status = WriteEspFileAtomicSlot (Root, TargetPath, Blob, TotalLen);
  FreePool (Blob);

  if (Status == EFI_SUCCESS) {
    mAuthVarsActiveSlot     = TargetSlot;
    mAuthVarsGeneration     = NextGen;
    mAuthVarsLastPayloadCrc = PayloadCrc;
    mHasAuthVarsOnEsp       = TRUE;
    *OutWrote               = TRUE;
    DEBUG ((
      DEBUG_INFO,
      "AppleEspNvram: flushed authvars slot %a gen=%Lu (%u bytes, crc=0x%08x)\n",
      (TargetSlot == APPLE_ESP_NVRAM_SLOT_A) ? "A" : "B",
      NextGen,
      (UINT32)TotalLen,
      PayloadCrc
      ));
  } else {
    DEBUG ((DEBUG_WARN, "AppleEspNvram: authvars flush to %s failed: %r\n", TargetPath, Status));
  }

  return Status;
}

STATIC
BOOLEAN
RestoreOneEntryCb (
  VOID                              *Ctx,
  CONST APPLE_ESP_NVRAM_ENTRY_VIEW  *Entry
  )
{
  RESTORE_CTX  *Restore = (RESTORE_CTX *)Ctx;
  EFI_GUID     VendorGuid;
  CHAR16       NameBuf[(APPLE_ESP_NVRAM_MAX_NAME_BYTES / sizeof (CHAR16)) + 1];
  EFI_STATUS   Status;

  if ((Entry->NameBytes > APPLE_ESP_NVRAM_MAX_NAME_BYTES) || ((Entry->NameBytes & 1u) != 0u)) {
    Restore->Skipped++;
    return TRUE;
  }

  CopyMem (&VendorGuid, Entry->VendorGuid, sizeof (EFI_GUID));
  CopyMem (NameBuf, Entry->NameUtf16Le, Entry->NameBytes);
  NameBuf[Entry->NameBytes / sizeof (CHAR16)] = L'\0';

  // Never restore stale one-shot BootNext or the volatile appended RAMDisk
  // boot option (Boot00FE), whose physical VirtualDisk address changes per boot.
  if (CompareGuid (&VendorGuid, &gEfiGlobalVariableGuid) &&
      ((StrCmp (NameBuf, L"Boot00FE") == 0) || (StrCmp (NameBuf, L"BootNext") == 0)))
  {
    Restore->Skipped++;
    return TRUE;
  }

  Status = gRT->SetVariable (
                  NameBuf,
                  &VendorGuid,
                  Entry->Attributes,
                  Entry->DataSize,
                  (VOID *)Entry->Data
                  );
  if (!EFI_ERROR (Status)) {
    Restore->Restored++;
  } else {
    Restore->Skipped++;
    if ((Status != EFI_WRITE_PROTECTED) && (Status != EFI_ACCESS_DENIED)) {
      DEBUG ((
        DEBUG_WARN,
        "AppleEspNvram: SetVariable(%s) failed: %r\n",
        NameBuf,
        Status
        ));
    }
  }

  return TRUE;
}

STATIC
EFI_STATUS
EFIAPI
AppleEspNvramLoad (
  IN  APPLE_ESP_NVRAM_PROTOCOL  *This,
  OUT UINTN                     *RestoredCount OPTIONAL
  )
{
  EFI_STATUS            Status;
  EFI_FILE_PROTOCOL     *Root   = NULL;
  UINT8                 *BufA   = NULL;
  UINTN                 LenA    = 0;
  UINT8                 *BufB   = NULL;
  UINTN                 LenB    = 0;
  APPLE_ESP_NVRAM_SLOT  Slot;
  UINT64                Gen     = 0;
  UINT32                PayCrc  = 0;
  RESTORE_CTX           Restore;

  (VOID)This;
  if (RestoredCount != NULL) {
    *RestoredCount = 0;
  }

  if (mExitedBootServices || (gRT == NULL)) {
    return EFI_UNSUPPORTED;
  }

  if (mLoaded) {
    return EFI_SUCCESS;
  }

  if (GetCurrentTpl () > TPL_CALLBACK) {
    return EFI_UNSUPPORTED;
  }

  Status = DiscoverAndBindInternalEsp (&Root);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_INFO, "AppleEspNvram: no internal writable GPT ESP mounted yet during Load\n"));
    return EFI_NOT_FOUND;
  }

  (VOID)ReadEspFileBounded (Root, APPLE_ESP_NVRAM_SLOT_A_PATH, &BufA, &LenA);
  (VOID)ReadEspFileBounded (Root, APPLE_ESP_NVRAM_SLOT_B_PATH, &BufB, &LenB);
  ProbeExistingAuthVarsSlots (Root);
  Root->Close (Root);

  Slot = AppleEspNvramSelectSlot (BufA, LenA, BufB, LenB, &Gen, &PayCrc);
  ZeroMem (&Restore, sizeof (Restore));

  if (Slot == APPLE_ESP_NVRAM_SLOT_A) {
    (VOID)AppleEspNvramIterateEntries (BufA, LenA, RestoreOneEntryCb, &Restore, NULL);
    mActiveSlot            = APPLE_ESP_NVRAM_SLOT_A;
    mGeneration            = Gen;
    mLastFlushedPayloadCrc = PayCrc;
    mHasSnapshotOnEsp      = TRUE;
    DEBUG ((
      DEBUG_INFO,
      "AppleEspNvram: loaded slot A gen=%Lu (%u restored, %u skipped, crc=0x%08x)\n",
      (UINT64)Gen,
      (UINT32)Restore.Restored,
      (UINT32)Restore.Skipped,
      (UINT32)PayCrc
      ));
  } else if (Slot == APPLE_ESP_NVRAM_SLOT_B) {
    (VOID)AppleEspNvramIterateEntries (BufB, LenB, RestoreOneEntryCb, &Restore, NULL);
    mActiveSlot            = APPLE_ESP_NVRAM_SLOT_B;
    mGeneration            = Gen;
    mLastFlushedPayloadCrc = PayCrc;
    mHasSnapshotOnEsp      = TRUE;
    DEBUG ((
      DEBUG_INFO,
      "AppleEspNvram: loaded slot B gen=%Lu (%u restored, %u skipped, crc=0x%08x)\n",
      (UINT64)Gen,
      (UINT32)Restore.Restored,
      (UINT32)Restore.Skipped,
      (UINT32)PayCrc
      ));
  } else {
    mActiveSlot            = APPLE_ESP_NVRAM_SLOT_NONE;
    mGeneration            = 0;
    mLastFlushedPayloadCrc = 0;
    mHasSnapshotOnEsp      = FALSE;
    DEBUG ((DEBUG_INFO, "AppleEspNvram: no prior snapshot on ESP, ready for first flush\n"));
  }

  if (BufA != NULL) {
    FreePool (BufA);
  }

  if (BufB != NULL) {
    FreePool (BufB);
  }

  mLoaded = TRUE;
  if (RestoredCount != NULL) {
    *RestoredCount = Restore.Restored;
  }

  return EFI_SUCCESS;
}

STATIC
VOID
FreeCollectedVars (
  IN COLLECTED_NV_VAR  *Vars,
  IN UINTN             Count
  )
{
  UINTN  i;

  if (Vars == NULL) {
    return;
  }

  for (i = 0; i < Count; i++) {
    if (Vars[i].NameUtf16Le != NULL) {
      FreePool (Vars[i].NameUtf16Le);
    }

    if (Vars[i].Data != NULL) {
      FreePool (Vars[i].Data);
    }
  }

  FreePool (Vars);
}

STATIC
EFI_STATUS
CollectNonVolatileVariables (
  OUT COLLECTED_NV_VAR  **OutVars,
  OUT UINTN             *OutCount
  )
{
  EFI_STATUS        Status;
  COLLECTED_NV_VAR  *Vars;
  UINTN             Count       = 0;
  UINTN             NameBufCap  = 256u;
  CHAR16            *NameBuf;
  EFI_GUID          VendorGuid;
  UINTN             DataBufCap  = 4096u;
  UINT8             *DataBuf;

  *OutVars  = NULL;
  *OutCount = 0;

  Vars = AllocateZeroPool (APPLE_ESP_NVRAM_MAX_ENTRIES * sizeof (COLLECTED_NV_VAR));
  if (Vars == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  NameBuf = AllocateZeroPool (NameBufCap);
  DataBuf = AllocatePool (DataBufCap);
  if ((NameBuf == NULL) || (DataBuf == NULL)) {
    if (NameBuf != NULL) {
      FreePool (NameBuf);
    }

    if (DataBuf != NULL) {
      FreePool (DataBuf);
    }

    FreePool (Vars);
    return EFI_OUT_OF_RESOURCES;
  }

  ZeroMem (&VendorGuid, sizeof (VendorGuid));

  for (;;) {
    UINTN   NameSize = NameBufCap;
    UINT32  Attr     = 0;
    UINTN   DataSize;
    UINT8   GuidBytes[16];
    UINTN   ActualNameBytes;

    Status = gRT->GetNextVariableName (&NameSize, NameBuf, &VendorGuid);
    if (Status == EFI_BUFFER_TOO_SMALL) {
      CHAR16  *NewName;
      if (NameSize > APPLE_ESP_NVRAM_MAX_NAME_BYTES) {
        break;
      }

      NewName = AllocateZeroPool (NameSize);
      if (NewName == NULL) {
        Status = EFI_OUT_OF_RESOURCES;
        break;
      }

      CopyMem (NewName, NameBuf, NameBufCap);
      FreePool (NameBuf);
      NameBuf    = NewName;
      NameBufCap = NameSize;
      Status     = gRT->GetNextVariableName (&NameSize, NameBuf, &VendorGuid);
    }

    if (Status == EFI_NOT_FOUND) {
      Status = EFI_SUCCESS;
      break;
    }

    if (EFI_ERROR (Status)) {
      break;
    }

    ActualNameBytes = StrSize (NameBuf);
    if ((ActualNameBytes < 4u) || (ActualNameBytes > APPLE_ESP_NVRAM_MAX_NAME_BYTES)) {
      continue;
    }

    DataSize = DataBufCap;
    Status   = gRT->GetVariable (NameBuf, &VendorGuid, &Attr, &DataSize, DataBuf);
    if (Status == EFI_BUFFER_TOO_SMALL) {
      if (DataSize > APPLE_ESP_NVRAM_MAX_DATA_BYTES) {
        continue;
      }

      FreePool (DataBuf);
      DataBuf    = AllocatePool (DataSize);
      DataBufCap = DataSize;
      if (DataBuf == NULL) {
        Status = EFI_OUT_OF_RESOURCES;
        break;
      }

      Status = gRT->GetVariable (NameBuf, &VendorGuid, &Attr, &DataSize, DataBuf);
    }

    if (EFI_ERROR (Status)) {
      continue;
    }

    CopyMem (GuidBytes, &VendorGuid, 16u);
    if (CompareGuid (&VendorGuid, &gEfiGlobalVariableGuid) &&
        ((StrCmp (NameBuf, L"Boot00FE") == 0) || (StrCmp (NameBuf, L"BootNext") == 0)))
    {
      continue;
    }
    if (!AppleEspNvramShouldPersist (GuidBytes, (CONST UINT8 *)NameBuf, ActualNameBytes, Attr)) {
      continue;
    }

    if (Count >= APPLE_ESP_NVRAM_MAX_ENTRIES) {
      DEBUG ((DEBUG_WARN, "AppleEspNvram: reached max persisted variable count (%u)\n", APPLE_ESP_NVRAM_MAX_ENTRIES));
      break;
    }

    CopyMem (Vars[Count].VendorGuid, GuidBytes, 16u);
    Vars[Count].Attributes  = AppleEspNvramSanitizeAttributes (Attr);
    Vars[Count].NameBytes   = (UINT16)ActualNameBytes;
    Vars[Count].NameUtf16Le = AllocateCopyPool (ActualNameBytes, NameBuf);
    Vars[Count].DataSize    = (UINT32)DataSize;
    Vars[Count].Data        = (DataSize > 0) ? AllocateCopyPool (DataSize, DataBuf) : NULL;

    if ((Vars[Count].NameUtf16Le == NULL) || ((DataSize > 0) && (Vars[Count].Data == NULL))) {
      if (Vars[Count].NameUtf16Le != NULL) {
        FreePool (Vars[Count].NameUtf16Le);
      }

      if (Vars[Count].Data != NULL) {
        FreePool (Vars[Count].Data);
      }

      Status = EFI_OUT_OF_RESOURCES;
      break;
    }

    Count++;
  }

  FreePool (NameBuf);
  if (DataBuf != NULL) {
    FreePool (DataBuf);
  }

  if (EFI_ERROR (Status)) {
    FreeCollectedVars (Vars, Count);
    return Status;
  }

  *OutVars  = Vars;
  *OutCount = Count;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
AppleEspNvramFlush (
  IN  APPLE_ESP_NVRAM_PROTOCOL  *This,
  OUT BOOLEAN                   *WroteToEsp OPTIONAL
  )
{
  EFI_STATUS                  Status;
  EFI_FILE_PROTOCOL           *Root      = NULL;
  COLLECTED_NV_VAR            *Vars      = NULL;
  UINTN                       VarCount   = 0;
  APPLE_ESP_NVRAM_ENTRY_VIEW  *Views     = NULL;
  UINT8                       *Blob      = NULL;
  UINTN                       BlobSize   = 0;
  UINT32                      PayloadCrc = 0;
  UINT32                      Persisted  = 0;
  APPLE_ESP_NVRAM_STATUS      CoreSt;
  APPLE_ESP_NVRAM_SLOT        TargetSlot;
  CONST CHAR16                *TargetPath;
  UINT64                      NextGen;
  UINTN                       i;

  (VOID)This;
  if (WroteToEsp != NULL) {
    *WroteToEsp = FALSE;
  }

  if (mExitedBootServices || mFlushing || (gRT == NULL)) {
    return EFI_UNSUPPORTED;
  }

  if (GetCurrentTpl () > TPL_CALLBACK) {
    return EFI_UNSUPPORTED;
  }

  if (!mLoaded || !mVolumeBound) {
    DEBUG ((DEBUG_INFO, "AppleEspNvram: skipping flush — no internal GPT ESP bound during Load\n"));
    return EFI_NOT_READY;
  }

  mFlushing = TRUE;

  Status = OpenBoundEspRoot (&Root);
  if (EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_WARN,
      "AppleEspNvram: bound internal GPT ESP part=%u guid=%g unavailable during Flush: %r\n",
      mBoundPartitionNumber,
      &mBoundPartitionGuid,
      Status
      ));
    mFlushing = FALSE;
    return Status;
  }

  Status = CollectNonVolatileVariables (&Vars, &VarCount);
  if (EFI_ERROR (Status)) {
    Root->Close (Root);
    mFlushing = FALSE;
    return Status;
  }

  if (VarCount > 0) {
    Views = AllocateZeroPool (VarCount * sizeof (APPLE_ESP_NVRAM_ENTRY_VIEW));
    if (Views == NULL) {
      FreeCollectedVars (Vars, VarCount);
      Root->Close (Root);
      mFlushing = FALSE;
      return EFI_OUT_OF_RESOURCES;
    }

    for (i = 0; i < VarCount; i++) {
      CopyMem (Views[i].VendorGuid, Vars[i].VendorGuid, 16u);
      Views[i].Attributes  = Vars[i].Attributes;
      Views[i].NameUtf16Le = Vars[i].NameUtf16Le;
      Views[i].NameBytes   = Vars[i].NameBytes;
      Views[i].Data        = Vars[i].Data;
      Views[i].DataSize    = Vars[i].DataSize;
    }
  }

  NextGen = mGeneration + 1ULL;
  if (NextGen == 0ULL) {
    NextGen = 1ULL;
  }

  CoreSt = AppleEspNvramSerialize (Views, VarCount, NextGen, NULL, 0, &BlobSize, NULL, &Persisted);
  if ((CoreSt != APPLE_ESP_NVRAM_ERR_BUFFER_SMALL) || (BlobSize == 0)) {
    if (Views != NULL) {
      FreePool (Views);
    }

    FreeCollectedVars (Vars, VarCount);
    Root->Close (Root);
    mFlushing = FALSE;
    return EFI_DEVICE_ERROR;
  }

  Blob = AllocatePool (BlobSize);
  if (Blob == NULL) {
    if (Views != NULL) {
      FreePool (Views);
    }

    FreeCollectedVars (Vars, VarCount);
    Root->Close (Root);
    mFlushing = FALSE;
    return EFI_OUT_OF_RESOURCES;
  }

  CoreSt = AppleEspNvramSerialize (Views, VarCount, NextGen, Blob, BlobSize, &BlobSize, &PayloadCrc, &Persisted);
  if (Views != NULL) {
    FreePool (Views);
  }

  FreeCollectedVars (Vars, VarCount);

  if (CoreSt != APPLE_ESP_NVRAM_OK) {
    FreePool (Blob);
    Root->Close (Root);
    mFlushing = FALSE;
    return EFI_DEVICE_ERROR;
  }

  //
  // Skip nvram_{a,b}.bin write when canonical payload CRC32 is unchanged and a
  // valid snapshot already exists on ESP, but still persist raw 512 KiB
  // authenticated variable store (\EFI\Aurora\authvars_{a,b}.bin) if dirty.
  //
  {
    BOOLEAN     WroteNvram    = FALSE;
    BOOLEAN     WroteAuthVars = FALSE;
    EFI_STATUS  AuthStatus;

    if (mHasSnapshotOnEsp && (PayloadCrc == mLastFlushedPayloadCrc)) {
      FreePool (Blob);
      Status = EFI_SUCCESS;
    } else {
      TargetSlot = (mActiveSlot == APPLE_ESP_NVRAM_SLOT_A)
                   ? APPLE_ESP_NVRAM_SLOT_B
                   : APPLE_ESP_NVRAM_SLOT_A;
      TargetPath = (TargetSlot == APPLE_ESP_NVRAM_SLOT_A)
                   ? APPLE_ESP_NVRAM_SLOT_A_PATH
                   : APPLE_ESP_NVRAM_SLOT_B_PATH;

      Status = WriteEspFileAtomicSlot (Root, TargetPath, Blob, BlobSize);
      FreePool (Blob);

      if (Status == EFI_SUCCESS) {
        mActiveSlot            = TargetSlot;
        mGeneration            = NextGen;
        mLastFlushedPayloadCrc = PayloadCrc;
        mHasSnapshotOnEsp      = TRUE;
        WroteNvram             = TRUE;

        DEBUG ((
          DEBUG_INFO,
          "AppleEspNvram: flushed slot %a gen=%Lu (%u vars, %u bytes, crc=0x%08x, part=%u guid=%g)\n",
          (TargetSlot == APPLE_ESP_NVRAM_SLOT_A) ? "A" : "B",
          (UINT64)NextGen,
          (UINT32)Persisted,
          (UINT32)BlobSize,
          (UINT32)PayloadCrc,
          mBoundPartitionNumber,
          &mBoundPartitionGuid
          ));
      } else {
        DEBUG ((DEBUG_WARN, "AppleEspNvram: flush to %s failed: %r\n", TargetPath, Status));
      }
    }

    AuthStatus = FlushAuthVarsStoreToEsp (Root, &WroteAuthVars);
    Root->Close (Root);

    if ((WroteToEsp != NULL) && (WroteNvram || WroteAuthVars)) {
      *WroteToEsp = TRUE;
    }

    if (!EFI_ERROR (Status) && (AuthStatus != EFI_SUCCESS)) {
      Status = AuthStatus;
    }
  }

  mFlushing = FALSE;
  return Status;
}

STATIC APPLE_ESP_NVRAM_PROTOCOL  mAppleEspNvramProtocol = {
  APPLE_ESP_NVRAM_PROTOCOL_REVISION,
  AppleEspNvramLoad,
  AppleEspNvramFlush
};

STATIC
VOID
EFIAPI
AppleEspNvramFlushEventCb (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  (VOID)Context;
  (VOID)AppleEspNvramFlush (&mAppleEspNvramProtocol, NULL);
}

STATIC
VOID
EFIAPI
AppleEspNvramExitBootServicesCb (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  (VOID)Context;
  // TPL_NOTIFY: strictly flag-only, zero FAT/BlockIO access.
  mExitedBootServices = TRUE;
}

STATIC
VOID
EFIAPI
AppleEspNvramResetSystemCb (
  IN EFI_RESET_TYPE  ResetType,
  IN EFI_STATUS      ResetStatus,
  IN UINTN           DataSize,
  IN VOID            *ResetData OPTIONAL
  )
{
  (VOID)ResetType;
  (VOID)ResetStatus;
  (VOID)DataSize;
  (VOID)ResetData;
  (VOID)AppleEspNvramFlush (&mAppleEspNvramProtocol, NULL);
}

STATIC
VOID
EFIAPI
AppleEspNvramTryRegisterResetNotify (
  IN EFI_EVENT  Event OPTIONAL,
  IN VOID       *Context OPTIONAL
  )
{
  EFI_RESET_NOTIFICATION_PROTOCOL  *ResetNotify;
  EFI_STATUS                       Status;

  (VOID)Event;
  (VOID)Context;

  if (mResetNotifyRegistered) {
    return;
  }

  Status = gBS->LocateProtocol (
                  &gEfiResetNotificationProtocolGuid,
                  NULL,
                  (VOID **)&ResetNotify
                  );
  if (EFI_ERROR (Status) || (ResetNotify == NULL)) {
    return;
  }

  Status = ResetNotify->RegisterResetNotify (ResetNotify, AppleEspNvramResetSystemCb);
  if (!EFI_ERROR (Status)) {
    mResetNotifyRegistered = TRUE;
  }
}

EFI_STATUS
EFIAPI
AppleEspNvramDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  (VOID)ImageHandle;
  (VOID)SystemTable;

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &mProtocolHandle,
                  &gAppleEspNvramProtocolGuid,
                  &mAppleEspNvramProtocol,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  (VOID)gBS->CreateEventEx (
               EVT_NOTIFY_SIGNAL,
               TPL_CALLBACK,
               AppleEspNvramFlushEventCb,
               NULL,
               &gEfiEventReadyToBootGuid,
               &mReadyToBootEvent
               );

  (VOID)gBS->CreateEventEx (
               EVT_NOTIFY_SIGNAL,
               TPL_CALLBACK,
               AppleEspNvramFlushEventCb,
               NULL,
               &gEfiEventBeforeExitBootServicesGuid,
               &mBeforeExitBootServicesEvent
               );

  (VOID)gBS->CreateEventEx (
               EVT_NOTIFY_SIGNAL,
               TPL_NOTIFY,
               AppleEspNvramExitBootServicesCb,
               NULL,
               &gEfiEventExitBootServicesGuid,
               &mExitBootServicesEvent
               );

  AppleEspNvramTryRegisterResetNotify (NULL, NULL);
  if (!mResetNotifyRegistered) {
    mResetNotifyProtocolEvent = EfiCreateProtocolNotifyEvent (
                                  &gEfiResetNotificationProtocolGuid,
                                  TPL_CALLBACK,
                                  AppleEspNvramTryRegisterResetNotify,
                                  NULL,
                                  &mResetNotifyReg
                                  );
  }

  return EFI_SUCCESS;
}
