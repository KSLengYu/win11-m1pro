/** @file
  AppleSecBootMeasureDxe - UEFI Secure Boot Audit/Enforce image measurement,
  SEP CSR extension via Aura EL2 HVC (OP_EXTEND), policy measurement
  ("uefi-secboot-policy"), ACPI \_SB.SEC0 handoff synchronization, and
  permanent SEP SKS CSR ratchet-lock (OP_LOCK) on BeforeExitBootServices.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <PiDxe.h>
#include <Guid/EventGroup.h>
#include <Guid/GlobalVariable.h>
#include <Guid/ImageAuthentication.h>
#include <Guid/WinCertificate.h>
#include <IndustryStandard/AuraSecBootHandoff.h>
#include <IndustryStandard/PeImage.h>
#include <Library/AppleDTLib.h>
#include <Library/ArmHvcLib.h>
#include <Library/BaseCryptLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/FirmwareVolume2.h>
#include <Protocol/Security2.h>

#define AURORA_SECBOOT_ACPI_PA_VAR_NAME  L"AuroraSecBootAcpiPa"
#define MAX_PE_SECTIONS_AUDIT            64u

STATIC EFI_SECURITY2_FILE_AUTHENTICATION  mOrigFileAuthentication = NULL;
STATIC BOOLEAN                            mHvcAvailable           = FALSE;
STATIC BOOLEAN                            mPolicyExtended         = FALSE;
STATIC BOOLEAN                            mCsrLocked              = FALSE;
STATIC BOOLEAN                            mInAuthHook             = FALSE;
STATIC UINT32                             mImageCounter           = 0;

/* Pre-allocated aligned scratch buffers for EL2 HVC calls (safe at ExitBootServices) */
STATIC AURA_SECBOOT_EXTEND_REQ  mExtendReq    __attribute__((aligned (64)));
STATIC AURA_SEP_ATTEST_INFO     mAttestInfo   __attribute__((aligned (64)));
STATIC UINT8                    mLockHashBuf[48] __attribute__((aligned (64)));
STATIC UINT32                   mCachedMode       = AURA_UEFI_SECBOOT_DISABLED;
STATIC UINT32                   mCachedSetupMode  = 1u;
STATIC UINT32                   mCachedKeyProfile = AURA_UEFI_KEY_PROFILE_NONE;
STATIC BOOLEAN                  mCachedPolicyValid = FALSE;

STATIC EFI_EVENT  mReadyToBootEvent           = NULL;
STATIC EFI_EVENT  mBeforeExitBootServicesEvent = NULL;
STATIC EFI_EVENT  mExitBootServicesEvent      = NULL;

STATIC
BOOLEAN
AuraHvcInfo (
  OUT UINT32  *LiveFlags     OPTIONAL,
  OUT UINT32  *MblSize       OPTIONAL,
  OUT UINT32  *MblEventCount OPTIONAL
  )
{
  ARM_HVC_ARGS  Call;

  ZeroMem (&Call, sizeof (Call));
  Call.Arg0 = AURA_WIN_SECBOOT_HVC_CALL;
  Call.Arg1 = AURA_SECBOOT_HVC_OP_INFO;
  ArmCallHvc (&Call);

  if ((Call.Arg0 != AURA_WIN_SECBOOT_HVC_ACK) || (Call.Arg1 != 0ULL)) {
    return FALSE;
  }

  if (LiveFlags != NULL) {
    *LiveFlags = (UINT32)Call.Arg2;
  }

  if (MblSize != NULL) {
    *MblSize = (UINT32)(Call.Arg3 & 0xFFFFFFFFULL);
  }

  if (MblEventCount != NULL) {
    *MblEventCount = (UINT32)(Call.Arg3 >> 32);
  }

  return TRUE;
}

STATIC
BOOLEAN
AuraHvcExtend (
  IN UINT32       EventType,
  IN UINT32       Verdict,
  IN UINT32       DataLen,
  IN CONST UINT8  Sha384[48],
  IN CONST CHAR8  *Component
  )
{
  ARM_HVC_ARGS  Call;
  UINTN         Len;

  if (!mHvcAvailable || (Sha384 == NULL) || (Component == NULL)) {
    return FALSE;
  }

  ZeroMem (&mExtendReq, sizeof (mExtendReq));
  mExtendReq.EventType = EventType;
  mExtendReq.Verdict   = Verdict;
  mExtendReq.DataLen   = DataLen;
  mExtendReq.Reserved  = 0u;
  CopyMem (mExtendReq.Sha384, Sha384, sizeof (mExtendReq.Sha384));

  Len = AsciiStrnLenS (Component, sizeof (mExtendReq.Component) - 1u);
  if (Len > 0u) {
    CopyMem (mExtendReq.Component, Component, Len);
  }
  mExtendReq.Component[Len] = '\0';

  WriteBackDataCacheRange (&mExtendReq, sizeof (mExtendReq));

  ZeroMem (&Call, sizeof (Call));
  Call.Arg0 = AURA_WIN_SECBOOT_HVC_CALL;
  Call.Arg1 = AURA_SECBOOT_HVC_OP_EXTEND;
  Call.Arg2 = (UINTN)&mExtendReq;
  Call.Arg3 = sizeof (mExtendReq);
  ArmCallHvc (&Call);

  if ((Call.Arg0 != AURA_WIN_SECBOOT_HVC_ACK) || (Call.Arg1 != 0ULL)) {
    DEBUG ((
      DEBUG_WARN,
      "AppleSecBootMeasure: OP_EXTEND(%a) failed (ack=0x%lx rc=%ld)\n",
      mExtendReq.Component,
      (UINT64)Call.Arg0,
      (INT64)Call.Arg1
      ));
    return FALSE;
  }

  DEBUG ((
    DEBUG_INFO,
    "AppleSecBootMeasure: extended '%a' type=%u verdict=%u mbl=%luB events=%lu\n",
    mExtendReq.Component,
    EventType,
    Verdict,
    (UINT64)Call.Arg2,
    (UINT64)Call.Arg3
    ));
  return TRUE;
}

STATIC
BOOLEAN
AuraHvcLock (
  IN  UINT32       UefiMode,
  IN  UINT32       SetupMode,
  IN  UINT32       KeyProfile,
  IN  CONST UINT8  *PolicySha384 OPTIONAL,
  OUT UINT32       *LiveFlags    OPTIONAL,
  OUT UINT32       *CsrSlotFlags OPTIONAL
  )
{
  ARM_HVC_ARGS  Call;
  UINTN         HashPa = 0;

  if (!mHvcAvailable) {
    return FALSE;
  }

  if (PolicySha384 != NULL) {
    CopyMem (mLockHashBuf, PolicySha384, sizeof (mLockHashBuf));
    WriteBackDataCacheRange (mLockHashBuf, sizeof (mLockHashBuf));
    HashPa = (UINTN)mLockHashBuf;
  }

  ZeroMem (&Call, sizeof (Call));
  Call.Arg0 = AURA_WIN_SECBOOT_HVC_CALL;
  Call.Arg1 = AURA_SECBOOT_HVC_OP_LOCK;
  Call.Arg2 = ((UINT64)(UefiMode & 0xFFu)) |
              (((UINT64)(SetupMode & 0xFFu)) << 8) |
              (((UINT64)(KeyProfile & 0xFFu)) << 16);
  Call.Arg3 = HashPa;
  ArmCallHvc (&Call);

  if ((Call.Arg0 != AURA_WIN_SECBOOT_HVC_ACK) || (Call.Arg1 != 0ULL)) {
    return FALSE;
  }

  if (LiveFlags != NULL) {
    *LiveFlags = (UINT32)Call.Arg2;
  }

  if (CsrSlotFlags != NULL) {
    *CsrSlotFlags = (UINT32)Call.Arg3;
  }

  return TRUE;
}

STATIC
BOOLEAN
AuraHvcGetInfoStruct (
  OUT AURA_SEP_ATTEST_INFO  *OutInfo
  )
{
  ARM_HVC_ARGS  Call;

  if (!mHvcAvailable || (OutInfo == NULL)) {
    return FALSE;
  }

  ZeroMem (&mAttestInfo, sizeof (mAttestInfo));
  WriteBackInvalidateDataCacheRange (&mAttestInfo, sizeof (mAttestInfo));

  ZeroMem (&Call, sizeof (Call));
  Call.Arg0 = AURA_WIN_SECBOOT_HVC_CALL;
  Call.Arg1 = AURA_SECBOOT_HVC_OP_GET_INFO_STRUCT;
  Call.Arg2 = (UINTN)&mAttestInfo;
  Call.Arg3 = sizeof (mAttestInfo);
  ArmCallHvc (&Call);

  InvalidateDataCacheRange (&mAttestInfo, sizeof (mAttestInfo));

  if ((Call.Arg0 != AURA_WIN_SECBOOT_HVC_ACK) || (Call.Arg1 != 0ULL)) {
    return FALSE;
  }

  CopyMem (OutInfo, &mAttestInfo, sizeof (*OutInfo));
  return TRUE;
}

STATIC
VOID
ReadLiveUefiSecBootState (
  OUT UINT32   *OutMode,
  OUT UINT32   *OutSetupMode,
  OUT UINT32   *OutKeyProfile,
  OUT BOOLEAN  *OutSecureBootEnabled
  )
{
  UINT8                      SbVal     = 0;
  UINT8                      SetupVal  = 1;
  UINTN                      Size;
  AURORA_SECBOOT_POLICY_VAR  Policy;
  BOOLEAN                    HavePolicy = FALSE;

  Size = sizeof (SbVal);
  if (EFI_ERROR (gRT->GetVariable (EFI_SECURE_BOOT_MODE_NAME, &gEfiGlobalVariableGuid, NULL, &Size, &SbVal))) {
    SbVal = 0;
  }

  Size = sizeof (SetupVal);
  if (EFI_ERROR (gRT->GetVariable (EFI_SETUP_MODE_NAME, &gEfiGlobalVariableGuid, NULL, &Size, &SetupVal))) {
    SetupVal = 1;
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

  *OutSecureBootEnabled = (SbVal == SECURE_BOOT_MODE_ENABLE) ? TRUE : FALSE;
  *OutSetupMode         = (SetupVal != 0u) ? 1u : 0u;

  if (SbVal == SECURE_BOOT_MODE_ENABLE) {
    *OutMode = AURA_UEFI_SECBOOT_ENFORCE;
  } else if (HavePolicy && (Policy.Mode == AURA_UEFI_SECBOOT_AUDIT)) {
    *OutMode = AURA_UEFI_SECBOOT_AUDIT;
  } else {
    *OutMode = AURA_UEFI_SECBOOT_DISABLED;
  }

  if (HavePolicy && (Policy.KeyProfile <= AURA_UEFI_KEY_PROFILE_CUSTOM)) {
    *OutKeyProfile = Policy.KeyProfile;
  } else {
    UINTN  DbLen = 0;
    if (gRT->GetVariable (EFI_IMAGE_SECURITY_DATABASE, &gEfiImageSecurityDatabaseGuid, NULL, &DbLen, NULL) == EFI_BUFFER_TOO_SMALL) {
      *OutKeyProfile = AURA_UEFI_KEY_PROFILE_CUSTOM;
    } else {
      *OutKeyProfile = AURA_UEFI_KEY_PROFILE_NONE;
    }
  }
}

STATIC
VOID
HashVarIntoSha384 (
  IN OUT VOID      *ShaCtx,
  IN     CHAR16    *VarName,
  IN     EFI_GUID  *VendorGuid
  )
{
  EFI_STATUS  Status;
  VOID        *Data   = NULL;
  UINTN       DataLen = 0;
  UINT32      Len32   = 0;

  Status = GetVariable2 (VarName, VendorGuid, &Data, &DataLen);
  if (EFI_ERROR (Status) || (Data == NULL)) {
    Len32 = 0u;
    Sha384Update (ShaCtx, &Len32, sizeof (Len32));
    return;
  }

  Len32 = (UINT32)DataLen;
  Sha384Update (ShaCtx, &Len32, sizeof (Len32));
  if (DataLen > 0u) {
    Sha384Update (ShaCtx, Data, DataLen);
  }

  FreePool (Data);
}

STATIC
BOOLEAN
ComputeUefiPolicyDigest (
  OUT UINT32  *OutMode,
  OUT UINT32  *OutSetupMode,
  OUT UINT32  *OutKeyProfile,
  OUT UINT8   OutSha384[48]
  )
{
  BOOLEAN  SbEnabled = FALSE;
  UINT32   Header[4];
  UINTN    CtxSize;
  VOID     *Ctx;

  ReadLiveUefiSecBootState (OutMode, OutSetupMode, OutKeyProfile, &SbEnabled);
  ZeroMem (OutSha384, 48u);

  CtxSize = Sha384GetContextSize ();
  if (CtxSize == 0u) {
    return FALSE;
  }

  Ctx = AllocatePool (CtxSize);
  if (Ctx == NULL) {
    return FALSE;
  }

  if (!Sha384Init (Ctx)) {
    FreePool (Ctx);
    return FALSE;
  }

  Header[0] = *OutMode;
  Header[1] = *OutSetupMode;
  Header[2] = *OutKeyProfile;
  Header[3] = SbEnabled ? 1u : 0u;
  Sha384Update (Ctx, Header, sizeof (Header));

  HashVarIntoSha384 (Ctx, EFI_PLATFORM_KEY_NAME, &gEfiGlobalVariableGuid);
  HashVarIntoSha384 (Ctx, EFI_KEY_EXCHANGE_KEY_NAME, &gEfiGlobalVariableGuid);
  HashVarIntoSha384 (Ctx, EFI_IMAGE_SECURITY_DATABASE, &gEfiImageSecurityDatabaseGuid);
  HashVarIntoSha384 (Ctx, EFI_IMAGE_SECURITY_DATABASE1, &gEfiImageSecurityDatabaseGuid);

  if (!Sha384Final (Ctx, OutSha384)) {
    FreePool (Ctx);
    return FALSE;
  }

  FreePool (Ctx);
  return TRUE;
}

STATIC
BOOLEAN
IsFileFromFirmwareVolume (
  IN CONST EFI_DEVICE_PATH_PROTOCOL  *File
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Temp;
  EFI_HANDLE                DeviceHandle;
  EFI_STATUS                Status;

  if (File == NULL) {
    return FALSE;
  }

  Temp         = (EFI_DEVICE_PATH_PROTOCOL *)File;
  DeviceHandle = NULL;
  Status       = gBS->LocateDevicePath (&gEfiFirmwareVolume2ProtocolGuid, &Temp, &DeviceHandle);
  if (!EFI_ERROR (Status) && (DeviceHandle != NULL)) {
    return TRUE;
  }

  for (Temp = (EFI_DEVICE_PATH_PROTOCOL *)File; !IsDevicePathEnd (Temp); Temp = NextDevicePathNode (Temp)) {
    if ((DevicePathType (Temp) == MEDIA_DEVICE_PATH) &&
        ((DevicePathSubType (Temp) == MEDIA_PIWG_FW_FILE_DP) ||
         (DevicePathSubType (Temp) == MEDIA_PIWG_FW_VOL_DP)))
    {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
VOID
BuildComponentName (
  IN  CONST EFI_DEVICE_PATH_PROTOCOL  *File,
  IN  UINT32                          Seq,
  OUT CHAR8                           *OutName,
  IN  UINTN                           OutSize,
  OUT UINT32                          *OutEventType
  )
{
  CONST EFI_DEVICE_PATH_PROTOCOL  *Node;
  CONST CHAR16                    *LastPath = NULL;
  CHAR8                           Base[44];
  UINTN                           BaseLen = 0;

  *OutEventType = AURA_MBL_EVENT_UKI;

  if (File != NULL) {
    for (Node = File; !IsDevicePathEnd (Node); Node = NextDevicePathNode (Node)) {
      if ((DevicePathType (Node) == MEDIA_DEVICE_PATH) &&
          (DevicePathSubType (Node) == MEDIA_FILEPATH_DP) &&
          (DevicePathNodeLength (Node) > sizeof (EFI_DEVICE_PATH_PROTOCOL)))
      {
        LastPath = ((CONST FILEPATH_DEVICE_PATH *)Node)->PathName;
      }
    }
  }

  if (LastPath != NULL) {
    CONST CHAR16  *Leaf = LastPath;
    CONST CHAR16  *P;
    for (P = LastPath; *P != L'\0'; P++) {
      if ((*P == L'\\') || (*P == L'/')) {
        Leaf = P + 1;
      }
    }

    for (P = Leaf; (*P != L'\0') && (BaseLen + 1u < sizeof (Base)); P++) {
      CHAR16  Ch = *P;
      CHAR8   Ac;
      if ((Ch >= L'A') && (Ch <= L'Z')) {
        Ac = (CHAR8)(Ch - L'A' + 'a');
      } else if (((Ch >= L'a') && (Ch <= L'z')) ||
                 ((Ch >= L'0') && (Ch <= L'9')) ||
                 (Ch == L'.') || (Ch == L'_') || (Ch == L'-'))
      {
        Ac = (CHAR8)Ch;
      } else {
        Ac = '_';
      }
      Base[BaseLen++] = Ac;
    }
    Base[BaseLen] = '\0';

    // Strip trailing ".efi" for concise component labels
    if ((BaseLen > 4u) && (AsciiStrCmp (Base + BaseLen - 4u, ".efi") == 0)) {
      Base[BaseLen - 4u] = '\0';
      BaseLen           -= 4u;
    }
  }

  if (BaseLen > 0u) {
    if ((AsciiStrStr (Base, "bootmgfw") != NULL) ||
        (AsciiStrStr (Base, "winload") != NULL) ||
        (AsciiStrStr (Base, "bootaa64") != NULL) ||
        (AsciiStrStr (Base, "grub") != NULL) ||
        (AsciiStrStr (Base, "vmlinuz") != NULL) ||
        (AsciiStrStr (Base, "shim") != NULL))
    {
      *OutEventType = AURA_MBL_EVENT_KERNEL;
    }

    if (Seq == 1u) {
      AsciiSPrint (OutName, OutSize, "efi-%a", Base);
    } else {
      AsciiSPrint (OutName, OutSize, "efi-%a-%u", Base, Seq);
    }
  } else {
    AsciiSPrint (OutName, OutSize, "efi-image-%u", Seq);
  }
}

/*
 * Compute PE/COFF Authenticode SHA-256 digest and locate embedded WIN_CERTIFICATE
 * PKCS#7 signature (if present). Strictly bounds-checked against FileSize.
 */
STATIC
BOOLEAN
ComputePeAuthenticodeInfo (
  IN  CONST UINT8  *Image,
  IN  UINTN        ImageSize,
  OUT UINT8        PeSha256[SHA256_DIGEST_SIZE],
  OUT CONST UINT8  **OutPkcs7Data,
  OUT UINTN        *OutPkcs7Size
  )
{
  CONST EFI_IMAGE_DOS_HEADER            *DosHdr;
  UINT32                                PeOff;
  UINT32                                PeSig;
  CONST EFI_IMAGE_FILE_HEADER           *FileHdr;
  UINT16                                Magic;
  UINTN                                 OptOff;
  UINTN                                 CheckSumOff;
  UINTN                                 SecDirEntryOff;
  UINT32                                SizeOfHeaders;
  UINT32                                NumRvas;
  EFI_IMAGE_DATA_DIRECTORY              SecDir;
  UINTN                                 SecTblOff;
  UINT16                                NumSections;
  UINT16                                Idx;
  UINT16                                Jdx;
  CONST EFI_IMAGE_SECTION_HEADER        *Sections[MAX_PE_SECTIONS_AUDIT];
  UINTN                                 CtxSize;
  VOID                                  *Ctx;
  UINTN                                 SumOfBytesHashed;

  *OutPkcs7Data = NULL;
  *OutPkcs7Size = 0;

  if ((Image == NULL) || (ImageSize < sizeof (EFI_IMAGE_DOS_HEADER))) {
    return FALSE;
  }

  DosHdr = (CONST EFI_IMAGE_DOS_HEADER *)Image;
  if (DosHdr->e_magic != EFI_IMAGE_DOS_SIGNATURE) {
    return FALSE;
  }

  PeOff = DosHdr->e_lfanew;
  if ((PeOff < sizeof (EFI_IMAGE_DOS_HEADER)) ||
      (PeOff > ImageSize) ||
      ((ImageSize - PeOff) < (sizeof (UINT32) + sizeof (EFI_IMAGE_FILE_HEADER) + sizeof (UINT16))))
  {
    return FALSE;
  }

  CopyMem (&PeSig, Image + PeOff, sizeof (PeSig));
  if (PeSig != EFI_IMAGE_NT_SIGNATURE) {
    return FALSE;
  }

  FileHdr = (CONST EFI_IMAGE_FILE_HEADER *)(Image + PeOff + sizeof (UINT32));
  OptOff  = PeOff + sizeof (UINT32) + sizeof (EFI_IMAGE_FILE_HEADER);
  CopyMem (&Magic, Image + OptOff, sizeof (Magic));

  if (Magic == EFI_IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
    CONST EFI_IMAGE_OPTIONAL_HEADER64  *Opt64;
    if ((ImageSize - OptOff) < sizeof (EFI_IMAGE_OPTIONAL_HEADER64)) {
      return FALSE;
    }
    Opt64          = (CONST EFI_IMAGE_OPTIONAL_HEADER64 *)(Image + OptOff);
    CheckSumOff    = OptOff + OFFSET_OF (EFI_IMAGE_OPTIONAL_HEADER64, CheckSum);
    SecDirEntryOff = OptOff + OFFSET_OF (EFI_IMAGE_OPTIONAL_HEADER64, DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_SECURITY]);
    SizeOfHeaders  = Opt64->SizeOfHeaders;
    NumRvas        = Opt64->NumberOfRvaAndSizes;
    if (NumRvas > EFI_IMAGE_DIRECTORY_ENTRY_SECURITY) {
      SecDir = Opt64->DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_SECURITY];
    } else {
      ZeroMem (&SecDir, sizeof (SecDir));
    }
  } else if (Magic == EFI_IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
    CONST EFI_IMAGE_OPTIONAL_HEADER32  *Opt32;
    if ((ImageSize - OptOff) < sizeof (EFI_IMAGE_OPTIONAL_HEADER32)) {
      return FALSE;
    }
    Opt32          = (CONST EFI_IMAGE_OPTIONAL_HEADER32 *)(Image + OptOff);
    CheckSumOff    = OptOff + OFFSET_OF (EFI_IMAGE_OPTIONAL_HEADER32, CheckSum);
    SecDirEntryOff = OptOff + OFFSET_OF (EFI_IMAGE_OPTIONAL_HEADER32, DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_SECURITY]);
    SizeOfHeaders  = Opt32->SizeOfHeaders;
    NumRvas        = Opt32->NumberOfRvaAndSizes;
    if (NumRvas > EFI_IMAGE_DIRECTORY_ENTRY_SECURITY) {
      SecDir = Opt32->DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_SECURITY];
    } else {
      ZeroMem (&SecDir, sizeof (SecDir));
    }
  } else {
    return FALSE;
  }

  SecTblOff = OptOff + FileHdr->SizeOfOptionalHeader;
  if ((SizeOfHeaders > ImageSize) ||
      (CheckSumOff + 4u > SizeOfHeaders) ||
      (SecDirEntryOff + sizeof (EFI_IMAGE_DATA_DIRECTORY) > SizeOfHeaders) ||
      (SecTblOff > SizeOfHeaders))
  {
    return FALSE;
  }

  NumSections = FileHdr->NumberOfSections;
  if ((NumSections > MAX_PE_SECTIONS_AUDIT) ||
      ((UINTN)NumSections * sizeof (EFI_IMAGE_SECTION_HEADER) > (SizeOfHeaders - SecTblOff)))
  {
    return FALSE;
  }

  for (Idx = 0; Idx < NumSections; Idx++) {
    Sections[Idx] = (CONST EFI_IMAGE_SECTION_HEADER *)(Image + SecTblOff + Idx * sizeof (EFI_IMAGE_SECTION_HEADER));
  }

  // Sort section headers by PointerToRawData ascending
  for (Idx = 1; Idx < NumSections; Idx++) {
    CONST EFI_IMAGE_SECTION_HEADER  *Key = Sections[Idx];
    Jdx = Idx;
    while ((Jdx > 0) && (Sections[Jdx - 1]->PointerToRawData > Key->PointerToRawData)) {
      Sections[Jdx] = Sections[Jdx - 1];
      Jdx--;
    }
    Sections[Jdx] = Key;
  }

  CtxSize = Sha256GetContextSize ();
  if (CtxSize == 0u) {
    return FALSE;
  }

  Ctx = AllocatePool (CtxSize);
  if (Ctx == NULL) {
    return FALSE;
  }

  if (!Sha256Init (Ctx)) {
    FreePool (Ctx);
    return FALSE;
  }

  // 1. Headers excluding CheckSum (4B) and Security DataDirectory entry (8B)
  Sha256Update (Ctx, Image, CheckSumOff);
  Sha256Update (Ctx, Image + CheckSumOff + 4u, SecDirEntryOff - (CheckSumOff + 4u));
  Sha256Update (
    Ctx,
    Image + SecDirEntryOff + sizeof (EFI_IMAGE_DATA_DIRECTORY),
    SizeOfHeaders - (SecDirEntryOff + sizeof (EFI_IMAGE_DATA_DIRECTORY))
    );
  SumOfBytesHashed = SizeOfHeaders;

  // 2. Sorted sections
  for (Idx = 0; Idx < NumSections; Idx++) {
    UINTN  RawPtr  = Sections[Idx]->PointerToRawData;
    UINTN  RawSize = Sections[Idx]->SizeOfRawData;
    if (RawSize == 0u) {
      continue;
    }
    if ((RawPtr > ImageSize) || (RawSize > ImageSize - RawPtr)) {
      FreePool (Ctx);
      return FALSE;
    }
    Sha256Update (Ctx, Image + RawPtr, RawSize);
    SumOfBytesHashed += RawSize;
  }

  // 3. Remaining data excluding the certificate table
  if ((SecDir.VirtualAddress != 0u) && (SecDir.Size != 0u)) {
    if ((SecDir.VirtualAddress > ImageSize) || (SecDir.Size > ImageSize - SecDir.VirtualAddress)) {
      FreePool (Ctx);
      return FALSE;
    }
    if (ImageSize > SumOfBytesHashed + SecDir.Size) {
      Sha256Update (Ctx, Image + SumOfBytesHashed, ImageSize - SumOfBytesHashed - SecDir.Size);
    }

    if (SecDir.Size > sizeof (WIN_CERTIFICATE)) {
      CONST WIN_CERTIFICATE  *WinCert = (CONST WIN_CERTIFICATE *)(Image + SecDir.VirtualAddress);
      if ((WinCert->dwLength <= SecDir.Size) &&
          (WinCert->dwLength > sizeof (WIN_CERTIFICATE)))
      {
        if (WinCert->wCertificateType == WIN_CERT_TYPE_PKCS_SIGNED_DATA) {
          *OutPkcs7Data = (CONST UINT8 *)(WinCert + 1);
          *OutPkcs7Size = WinCert->dwLength - sizeof (WIN_CERTIFICATE);
        } else if ((WinCert->wCertificateType == WIN_CERT_TYPE_EFI_GUID) &&
                   (WinCert->dwLength > OFFSET_OF (WIN_CERTIFICATE_UEFI_GUID, CertData)))
        {
          CONST WIN_CERTIFICATE_UEFI_GUID  *GuidCert = (CONST WIN_CERTIFICATE_UEFI_GUID *)WinCert;
          if (CompareGuid (&GuidCert->CertType, &gEfiCertPkcs7Guid)) {
            *OutPkcs7Data = GuidCert->CertData;
            *OutPkcs7Size = WinCert->dwLength - OFFSET_OF (WIN_CERTIFICATE_UEFI_GUID, CertData);
          }
        }
      }
    }
  } else if (ImageSize > SumOfBytesHashed) {
    Sha256Update (Ctx, Image + SumOfBytesHashed, ImageSize - SumOfBytesHashed);
  }

  if (!Sha256Final (Ctx, PeSha256)) {
    FreePool (Ctx);
    return FALSE;
  }

  FreePool (Ctx);
  return TRUE;
}

STATIC
BOOLEAN
MatchImageAgainstSigDb (
  IN CHAR16       *DbVarName,
  IN CONST UINT8  PeSha256[SHA256_DIGEST_SIZE],
  IN CONST UINT8  *Pkcs7Data OPTIONAL,
  IN UINTN        Pkcs7Size
  )
{
  EFI_STATUS  Status;
  UINT8       *DbBuf  = NULL;
  UINTN       DbSize  = 0;
  UINTN       Offset  = 0;
  BOOLEAN     Matched = FALSE;

  Status = GetVariable2 (DbVarName, &gEfiImageSecurityDatabaseGuid, (VOID **)&DbBuf, &DbSize);
  if (EFI_ERROR (Status) || (DbBuf == NULL) || (DbSize < sizeof (EFI_SIGNATURE_LIST))) {
    if (DbBuf != NULL) {
      FreePool (DbBuf);
    }
    return FALSE;
  }

  while ((Offset + sizeof (EFI_SIGNATURE_LIST) <= DbSize) && !Matched) {
    CONST EFI_SIGNATURE_LIST  *List = (CONST EFI_SIGNATURE_LIST *)(DbBuf + Offset);
    UINTN                     EntryOff;
    UINTN                     ListEnd;

    if ((List->SignatureListSize < sizeof (EFI_SIGNATURE_LIST)) ||
        (List->SignatureListSize > DbSize - Offset) ||
        (List->SignatureHeaderSize > List->SignatureListSize - sizeof (EFI_SIGNATURE_LIST)) ||
        (List->SignatureSize <= sizeof (EFI_GUID)))
    {
      break;
    }

    EntryOff = Offset + sizeof (EFI_SIGNATURE_LIST) + List->SignatureHeaderSize;
    ListEnd  = Offset + List->SignatureListSize;

    while ((EntryOff + List->SignatureSize <= ListEnd) && !Matched) {
      CONST EFI_SIGNATURE_DATA  *Sig     = (CONST EFI_SIGNATURE_DATA *)(DbBuf + EntryOff);
      UINTN                     DataSize = List->SignatureSize - sizeof (EFI_GUID);

      if (CompareGuid (&List->SignatureType, &gEfiCertSha256Guid) &&
          (DataSize == SHA256_DIGEST_SIZE))
      {
        if (CompareMem (Sig->SignatureData, PeSha256, SHA256_DIGEST_SIZE) == 0) {
          Matched = TRUE;
          break;
        }
      } else if ((Pkcs7Data != NULL) &&
                 (Pkcs7Size > 0u) &&
                 CompareGuid (&List->SignatureType, &gEfiCertX509Guid))
      {
        if (AuthenticodeVerify (
              Pkcs7Data,
              Pkcs7Size,
              Sig->SignatureData,
              DataSize,
              PeSha256,
              SHA256_DIGEST_SIZE
              ))
        {
          Matched = TRUE;
          break;
        }
      }

      EntryOff += List->SignatureSize;
    }

    Offset += List->SignatureListSize;
  }

  FreePool (DbBuf);
  return Matched;
}

STATIC
UINT32
AuditVerifyPeCoffAgainstDb (
  IN CONST UINT8  *Image,
  IN UINTN        ImageSize
  )
{
  UINT8        PeSha256[SHA256_DIGEST_SIZE];
  CONST UINT8  *Pkcs7Data = NULL;
  UINTN        Pkcs7Size  = 0;

  if (!ComputePeAuthenticodeInfo (Image, ImageSize, PeSha256, &Pkcs7Data, &Pkcs7Size)) {
    return AURA_VERDICT_BAD_FORMAT;
  }

  // Check revocation list dbx first
  if (MatchImageAgainstSigDb (EFI_IMAGE_SECURITY_DATABASE1, PeSha256, Pkcs7Data, Pkcs7Size)) {
    return AURA_VERDICT_BAD_SIGNATURE;
  }

  // Check authorized database db
  if (MatchImageAgainstSigDb (EFI_IMAGE_SECURITY_DATABASE, PeSha256, Pkcs7Data, Pkcs7Size)) {
    return AURA_VERDICT_VERIFIED;
  }

  if ((Pkcs7Data == NULL) || (Pkcs7Size == 0u)) {
    return AURA_VERDICT_UNSIGNED;
  }

  return AURA_VERDICT_BAD_SIGNATURE;
}

STATIC
EFI_STATUS
EFIAPI
AppleSecBootFileAuthentication (
  IN CONST EFI_SECURITY2_ARCH_PROTOCOL  *This,
  IN CONST EFI_DEVICE_PATH_PROTOCOL     *File  OPTIONAL,
  IN VOID                               *FileBuffer,
  IN UINTN                              FileSize,
  IN BOOLEAN                            BootPolicy
  )
{
  EFI_STATUS  OrigStatus;
  UINT8       Sha384[SHA384_DIGEST_SIZE];
  UINT32      Mode       = AURA_UEFI_SECBOOT_DISABLED;
  UINT32      SetupMode  = 1u;
  UINT32      KeyProfile = AURA_UEFI_KEY_PROFILE_NONE;
  BOOLEAN     SbEnabled  = FALSE;
  UINT32      Verdict    = AURA_VERDICT_MEASURED;
  UINT32      EventType  = AURA_MBL_EVENT_UKI;
  CHAR8       Component[64];

  OrigStatus = mOrigFileAuthentication (This, File, FileBuffer, FileSize, BootPolicy);

  if (mInAuthHook || (FileBuffer == NULL) || (FileSize == 0u)) {
    return OrigStatus;
  }

  // FV-internal modules are already covered by Aura Stage 2's mu_sha384 measurement.
  if (IsFileFromFirmwareVolume (File)) {
    return OrigStatus;
  }

  mInAuthHook = TRUE;
  mImageCounter++;

  BuildComponentName (File, mImageCounter, Component, sizeof (Component), &EventType);
  ReadLiveUefiSecBootState (&Mode, &SetupMode, &KeyProfile, &SbEnabled);

  if (SbEnabled) {
    Verdict = EFI_ERROR (OrigStatus) ? AURA_VERDICT_BAD_SIGNATURE : AURA_VERDICT_VERIFIED;
  } else if (Mode == AURA_UEFI_SECBOOT_AUDIT) {
    Verdict = AuditVerifyPeCoffAgainstDb ((CONST UINT8 *)FileBuffer, FileSize);
  } else {
    Verdict = AURA_VERDICT_MEASURED;
  }

  ZeroMem (Sha384, sizeof (Sha384));
  if (Sha384HashAll (FileBuffer, FileSize, Sha384)) {
    DEBUG ((
      DEBUG_INFO,
      "AppleSecBootMeasure: image '%a' (%luB) mode=%u verdict=%u orig=%r\n",
      Component,
      (UINT64)FileSize,
      Mode,
      Verdict,
      OrigStatus
      ));
    (VOID)AuraHvcExtend (EventType, Verdict, (UINT32)FileSize, Sha384, Component);
  }

  mInAuthHook = FALSE;
  return OrigStatus;
}

STATIC
VOID
SyncAcpiHandoffBuffer (
  IN UINT32                      Mode,
  IN UINT32                      SetupMode,
  IN UINT32                      KeyProfile,
  IN CONST UINT8                 PolicySha384[48],
  IN BOOLEAN                     HaveLiveFlags,
  IN UINT32                      LiveFlags,
  IN BOOLEAN                     HaveMblInfo,
  IN UINT32                      MblSize,
  IN UINT32                      MblEventCount,
  IN CONST AURA_SEP_ATTEST_INFO  *AttestInfo OPTIONAL
  )
{
  UINT64                        AcpiPa = 0;
  UINTN                         Size   = sizeof (AcpiPa);
  AURA_WINDOWS_SECBOOT_HANDOFF  *Hdr;

  if (EFI_ERROR (gRT->GetVariable (AURORA_SECBOOT_ACPI_PA_VAR_NAME, &gAuroraSecBootStateGuid, NULL, &Size, &AcpiPa)) ||
      (Size != sizeof (AcpiPa)) ||
      (AcpiPa == 0ULL))
  {
    return;
  }

  Hdr = (AURA_WINDOWS_SECBOOT_HANDOFF *)(UINTN)AcpiPa;
  if ((Hdr->Magic != AURA_WIN_SECBOOT_MAGIC) ||
      (Hdr->Version != AURA_WIN_SECBOOT_VERSION) ||
      (Hdr->TotalSize < sizeof (AURA_WINDOWS_SECBOOT_HANDOFF)))
  {
    return;
  }

  Hdr->UefiSecbootMode = Mode;
  Hdr->UefiSetupMode   = SetupMode;
  Hdr->UefiKeyProfile  = KeyProfile;
  CopyMem (Hdr->UefiPolicySha384, PolicySha384, sizeof (Hdr->UefiPolicySha384));

  if (HaveLiveFlags) {
    Hdr->Flags = LiveFlags;
  }

  if (Mode == AURA_UEFI_SECBOOT_ENFORCE) {
    Hdr->Flags |= AURA_SECBOOT_FLAG_ENFORCING;
  }

  if (HaveMblInfo) {
    Hdr->MblSize       = MblSize;
    Hdr->MblEventCount = MblEventCount;
  }

  if (AttestInfo != NULL) {
    Hdr->CsrSlotFlags = AttestInfo->CsrSlotFlags;
    CopyMem (Hdr->CsrSlotUuid, AttestInfo->CsrSlotUuid, sizeof (Hdr->CsrSlotUuid));
    CopyMem (Hdr->CsrDigest, AttestInfo->CsrDigest, sizeof (Hdr->CsrDigest));
    if (AttestInfo->CsrLocked != 0u) {
      Hdr->Flags |= AURA_SECBOOT_FLAG_CSR_LOCKED;
    }
    if (AttestInfo->MblLen != 0u) {
      Hdr->MblSize = AttestInfo->MblLen;
    }
  }

  Hdr->Crc32 = AuraSecBootCrc32 ((CONST UINT8 *)Hdr + 16u, Hdr->TotalSize - 16u);
  WriteBackDataCacheRange (Hdr, Hdr->TotalSize);
}

STATIC
VOID
ExtendPolicySnapshotIfNeeded (
  VOID
  )
{
  UINT32  Mode       = AURA_UEFI_SECBOOT_DISABLED;
  UINT32  SetupMode  = 1u;
  UINT32  KeyProfile = AURA_UEFI_KEY_PROFILE_NONE;
  UINT8   PolicySha384[48];
  UINT32  Verdict;

  if (!ComputeUefiPolicyDigest (&Mode, &SetupMode, &KeyProfile, PolicySha384)) {
    return;
  }

  mCachedMode        = Mode;
  mCachedSetupMode   = SetupMode;
  mCachedKeyProfile  = KeyProfile;
  CopyMem (mLockHashBuf, PolicySha384, sizeof (mLockHashBuf));
  mCachedPolicyValid = TRUE;

  if (!mPolicyExtended && mHvcAvailable) {
    Verdict = (Mode == AURA_UEFI_SECBOOT_ENFORCE) ? AURA_VERDICT_VERIFIED : AURA_VERDICT_MEASURED;
    if (AuraHvcExtend (
          AURA_MBL_EVENT_SECBOOT_POLICY,
          Verdict,
          sizeof (PolicySha384),
          PolicySha384,
          "uefi-secboot-policy"
          ))
    {
      mPolicyExtended = TRUE;
    }
  }
}

STATIC
VOID
EFIAPI
OnReadyToBoot (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UINT32                LiveFlags = 0;
  UINT32                MblSize   = 0;
  UINT32                MblEvents = 0;
  BOOLEAN               HaveInfo;
  AURA_SEP_ATTEST_INFO  Attest;
  BOOLEAN               HaveAttest;

  (VOID)Event;
  (VOID)Context;

  // Refresh policy digest (may be called again if AuroraBios edits keys before boot).
  if (ComputeUefiPolicyDigest (&mCachedMode, &mCachedSetupMode, &mCachedKeyProfile, mLockHashBuf)) {
    mCachedPolicyValid = TRUE;
    HaveInfo   = AuraHvcInfo (&LiveFlags, &MblSize, &MblEvents);
    HaveAttest = AuraHvcGetInfoStruct (&Attest);
    SyncAcpiHandoffBuffer (
      mCachedMode,
      mCachedSetupMode,
      mCachedKeyProfile,
      mLockHashBuf,
      HaveInfo,
      LiveFlags,
      HaveInfo,
      MblSize,
      MblEvents,
      HaveAttest ? &Attest : NULL
      );
  }
}

STATIC
VOID
EFIAPI
OnBeforeExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UINT32                LiveFlags    = 0;
  UINT32                CsrSlotFlags = 0;
  UINT32                MblSize      = 0;
  UINT32                MblEvents    = 0;
  BOOLEAN               HaveLock     = FALSE;
  BOOLEAN               HaveInfo     = FALSE;
  AURA_SEP_ATTEST_INFO  Attest;
  BOOLEAN               HaveAttest   = FALSE;

  (VOID)Event;
  (VOID)Context;

  if (mCsrLocked) {
    return;
  }

  ExtendPolicySnapshotIfNeeded ();

  if (mHvcAvailable) {
    HaveLock = AuraHvcLock (
                 mCachedMode,
                 mCachedSetupMode,
                 mCachedKeyProfile,
                 mCachedPolicyValid ? mLockHashBuf : NULL,
                 &LiveFlags,
                 &CsrSlotFlags
                 );
    if (HaveLock) {
      mCsrLocked = TRUE;
      DEBUG ((
        DEBUG_INFO,
        "AppleSecBootMeasure: OP_LOCK succeeded (flags=0x%x csr_slot_flags=0x%x mode=%u setup=%u profile=%u)\n",
        LiveFlags,
        CsrSlotFlags,
        mCachedMode,
        mCachedSetupMode,
        mCachedKeyProfile
        ));
    } else {
      DEBUG ((DEBUG_WARN, "AppleSecBootMeasure: OP_LOCK returned error or unavailable\n"));
    }

    HaveInfo   = AuraHvcInfo (&LiveFlags, &MblSize, &MblEvents);
    HaveAttest = AuraHvcGetInfoStruct (&Attest);
  }

  if (mCachedPolicyValid) {
    SyncAcpiHandoffBuffer (
      mCachedMode,
      mCachedSetupMode,
      mCachedKeyProfile,
      mLockHashBuf,
      HaveLock || HaveInfo,
      LiveFlags,
      HaveInfo,
      MblSize,
      MblEvents,
      HaveAttest ? &Attest : NULL
      );
  }
}

STATIC
VOID
EFIAPI
OnExitBootServicesFallback (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  (VOID)Context;

  // TPL_NOTIFY fallback: zero allocations, zero BootServices/Variable calls.
  if (!mCsrLocked && mHvcAvailable) {
    if (AuraHvcLock (
          mCachedMode,
          mCachedSetupMode,
          mCachedKeyProfile,
          mCachedPolicyValid ? mLockHashBuf : NULL,
          NULL,
          NULL
          ))
    {
      mCsrLocked = TRUE;
    }
  }
}

EFI_STATUS
EFIAPI
AppleSecBootMeasureDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                   Status;
  EFI_SECURITY2_ARCH_PROTOCOL  *Security2 = NULL;
  UINT32                       LiveFlags  = 0;
  UINT32                       MblSize    = 0;
  UINT32                       MblEvents  = 0;
  dt_node_t                    *Chosen;
  CONST VOID                   *Prop      = NULL;
  UINTN                        PropLen    = 0;

  (VOID)ImageHandle;
  (VOID)SystemTable;

  Chosen = dt_get ("/chosen");
  if (Chosen != NULL) {
    Prop = dt_prop (Chosen, AURA_WIN_SECBOOT_ADT_PROP, &PropLen);
    if ((Prop == NULL) || (PropLen < sizeof (AURA_WINDOWS_SECBOOT_HANDOFF))) {
      PropLen = 0;
      Prop    = dt_prop (Chosen, AURA_WIN_SECBOOT_ADT_PROP_LEGACY, &PropLen);
    }
  }

  if (Prop != NULL) {
    AURA_WINDOWS_SECBOOT_HANDOFF  Handoff;
    ZeroMem (&Handoff, sizeof (Handoff));
    CopyMem (&Handoff, Prop, sizeof (Handoff));
    if (AuraSecBootValidateHandoff (&Handoff, (UINT32)PropLen)) {
      mHvcAvailable = AuraHvcInfo (&LiveFlags, &MblSize, &MblEvents);
    }
  }
  DEBUG ((
    DEBUG_INFO,
    "AppleSecBootMeasure: init adt=%u hvc=%u flags=0x%x mbl=%uB events=%u\n",
    (Prop != NULL) ? 1u : 0u,
    mHvcAvailable ? 1u : 0u,
    LiveFlags,
    MblSize,
    MblEvents
    ));

  Status = gBS->LocateProtocol (&gEfiSecurity2ArchProtocolGuid, NULL, (VOID **)&Security2);
  if (!EFI_ERROR (Status) && (Security2 != NULL) && (Security2->FileAuthentication != NULL)) {
    mOrigFileAuthentication       = Security2->FileAuthentication;
    Security2->FileAuthentication = AppleSecBootFileAuthentication;
  } else {
    DEBUG ((DEBUG_WARN, "AppleSecBootMeasure: Security2ArchProtocol unavailable: %r\n", Status));
  }

  // Pre-seed cached policy digest so even an early ExitBootServices fallback has valid state.
  if (ComputeUefiPolicyDigest (&mCachedMode, &mCachedSetupMode, &mCachedKeyProfile, mLockHashBuf)) {
    mCachedPolicyValid = TRUE;
  }

  (VOID)gBS->CreateEventEx (
               EVT_NOTIFY_SIGNAL,
               TPL_CALLBACK,
               OnReadyToBoot,
               NULL,
               &gEfiEventReadyToBootGuid,
               &mReadyToBootEvent
               );

  (VOID)gBS->CreateEventEx (
               EVT_NOTIFY_SIGNAL,
               TPL_CALLBACK,
               OnBeforeExitBootServices,
               NULL,
               &gEfiEventBeforeExitBootServicesGuid,
               &mBeforeExitBootServicesEvent
               );

  (VOID)gBS->CreateEventEx (
               EVT_NOTIFY_SIGNAL,
               TPL_NOTIFY,
               OnExitBootServicesFallback,
               NULL,
               &gEfiEventExitBootServicesGuid,
               &mExitBootServicesEvent
               );

  return EFI_SUCCESS;
}
