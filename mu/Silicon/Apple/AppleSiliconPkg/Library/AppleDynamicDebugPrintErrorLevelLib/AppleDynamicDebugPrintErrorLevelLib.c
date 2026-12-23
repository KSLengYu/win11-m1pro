/** @file
  Dynamic DebugPrintErrorLevelLib shared across DXE modules via
  gAppleDebugLevelProtocolGuid.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/DebugPrintErrorLevelLib.h>
#include <Library/PcdLib.h>

#define APPLE_DEBUG_LEVEL_SIGNATURE  SIGNATURE_32 ('A', 'D', 'B', 'G')

typedef struct {
  UINT32    Signature;
  UINT32    ErrorLevel;
} APPLE_DEBUG_LEVEL_PROTOCOL;

//
// Cache SystemTable->BootServices from the constructor instead of depending on
// UefiBootServicesTableLib, which consumes DebugLib and would create an EDK2
// library constructor cycle with BaseDebugLibSerialPort.
//
STATIC EFI_BOOT_SERVICES  *mBootServices = NULL;
STATIC volatile UINT32    *mSharedLevel  = NULL;
STATIC UINT32             mLocalLevel    = 0;
STATIC BOOLEAN            mLocalInit     = FALSE;
STATIC BOOLEAN            mBindAttempted = FALSE;

STATIC
VOID
InitLocalLevel (
  VOID
  )
{
  if (!mLocalInit) {
    mLocalLevel = PcdGet32 (PcdDebugPrintErrorLevel);
    mLocalInit  = TRUE;
  }
}

STATIC
EFI_TPL
GetCurrentTplSafe (
  VOID
  )
{
  EFI_TPL  CurrentTpl;

  if ((mBootServices == NULL) ||
      (mBootServices->RaiseTPL == NULL) ||
      (mBootServices->RestoreTPL == NULL))
  {
    return TPL_HIGH_LEVEL;
  }

  CurrentTpl = mBootServices->RaiseTPL (TPL_HIGH_LEVEL);
  mBootServices->RestoreTPL (CurrentTpl);
  return CurrentTpl;
}

STATIC
VOID
BindSharedLevelIfSafe (
  VOID
  )
{
  EFI_STATUS                  Status;
  APPLE_DEBUG_LEVEL_PROTOCOL  *Proto;
  EFI_HANDLE                  Handle;

  if (mSharedLevel != NULL) {
    return;
  }

  InitLocalLevel ();

  if ((mBootServices == NULL) ||
      (mBootServices->LocateProtocol == NULL) ||
      (mBootServices->InstallProtocolInterface == NULL) ||
      (mBootServices->AllocatePool == NULL))
  {
    return;
  }

  //
  // Never invoke Boot Services protocol operations from TPL_NOTIFY /
  // TPL_HIGH_LEVEL (e.g. timer callbacks) — retry lazily at <= TPL_CALLBACK.
  //
  if (GetCurrentTplSafe () > TPL_CALLBACK) {
    return;
  }

  if (mBindAttempted) {
    return;
  }

  mBindAttempted = TRUE;

  Proto  = NULL;
  Status = mBootServices->LocateProtocol (&gAppleDebugLevelProtocolGuid, NULL, (VOID **)&Proto);
  if (!EFI_ERROR (Status) && (Proto != NULL) && (Proto->Signature == APPLE_DEBUG_LEVEL_SIGNATURE)) {
    mSharedLevel = &Proto->ErrorLevel;
    return;
  }

  //
  // Allocate in EfiBootServicesData so the shared ErrorLevel survives if the
  // installing module later unloads.
  //
  Status = mBootServices->AllocatePool (EfiBootServicesData, sizeof (APPLE_DEBUG_LEVEL_PROTOCOL), (VOID **)&Proto);
  if (EFI_ERROR (Status) || (Proto == NULL)) {
    return;
  }

  Proto->Signature  = APPLE_DEBUG_LEVEL_SIGNATURE;
  Proto->ErrorLevel = mLocalLevel;
  Handle            = NULL;
  Status            = mBootServices->InstallProtocolInterface (
                                       &Handle,
                                       &gAppleDebugLevelProtocolGuid,
                                       EFI_NATIVE_INTERFACE,
                                       Proto
                                       );
  if (!EFI_ERROR (Status)) {
    mSharedLevel = &Proto->ErrorLevel;
  } else if (mBootServices->FreePool != NULL) {
    mBootServices->FreePool (Proto);
  }
}

EFI_STATUS
EFIAPI
AppleDynamicDebugPrintErrorLevelLibConstructor (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  if ((SystemTable != NULL) && (SystemTable->BootServices != NULL)) {
    mBootServices = SystemTable->BootServices;
  }

  InitLocalLevel ();
  BindSharedLevelIfSafe ();
  return EFI_SUCCESS;
}

UINT32
EFIAPI
GetDebugPrintErrorLevel (
  VOID
  )
{
  InitLocalLevel ();
  if ((mSharedLevel == NULL) && !mBindAttempted) {
    BindSharedLevelIfSafe ();
  }

  if (mSharedLevel != NULL) {
    return *mSharedLevel;
  }

  return mLocalLevel;
}

BOOLEAN
EFIAPI
SetDebugPrintErrorLevel (
  UINT32  ErrorLevel
  )
{
  InitLocalLevel ();
  mLocalLevel = ErrorLevel;
  if ((mSharedLevel == NULL) && !mBindAttempted) {
    BindSharedLevelIfSafe ();
  }

  if (mSharedLevel != NULL) {
    *mSharedLevel = ErrorLevel;
  }

  return TRUE;
}
