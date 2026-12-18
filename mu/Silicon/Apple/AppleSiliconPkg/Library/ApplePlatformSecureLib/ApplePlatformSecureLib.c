/** @file
  ApplePlatformSecureLib - Interactive physical presence enforcement for
  UEFI Secure Boot policy and key operations on Apple Silicon.

  UserPhysicalPresent() NEVER returns TRUE unconditionally:
    - Defaults to FALSE at boot.
    - Returns TRUE ONLY while AuroraBios (interactive local firmware UI) has
      explicitly armed physical presence via
      APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL.
    - Automatically disarms on ReadyToBoot and ExitBootServices.
    - Always returns FALSE at runtime (after ExitBootServices) without
      touching Boot Services pointers.

  NOTE: Never calls UEFI Variable Services (PlatformSecureLib contract).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/PlatformSecureLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/ApplePlatformPhysicalPresence.h>

STATIC BOOLEAN                                    mPhysicalPresenceArmed = FALSE;
STATIC BOOLEAN                                    mAtRuntime             = FALSE;
STATIC APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL  *mCachedProtocol       = NULL;
STATIC EFI_HANDLE                                 mProtocolHandle        = NULL;
STATIC EFI_EVENT                                  mReadyToBootEvent      = NULL;
STATIC EFI_EVENT                                  mExitBootServicesEvent = NULL;

STATIC
EFI_STATUS
EFIAPI
ApplePlatformSetPhysicalPresence (
  IN APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL  *This,
  IN BOOLEAN                                    Present
  )
{
  (VOID)This;
  if (mAtRuntime) {
    mPhysicalPresenceArmed = FALSE;
    return EFI_ACCESS_DENIED;
  }

  mPhysicalPresenceArmed = Present ? TRUE : FALSE;
  return EFI_SUCCESS;
}

STATIC
BOOLEAN
EFIAPI
ApplePlatformGetPhysicalPresence (
  IN APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL  *This
  )
{
  (VOID)This;
  if (mAtRuntime) {
    return FALSE;
  }

  return mPhysicalPresenceArmed;
}

STATIC APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL  mLocalProtocol = {
  APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL_REVISION,
  ApplePlatformSetPhysicalPresence,
  ApplePlatformGetPhysicalPresence
};

STATIC
VOID
EFIAPI
ApplePlatformSecureReadyToBootCb (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  (VOID)Context;
  mPhysicalPresenceArmed = FALSE;
}

STATIC
VOID
EFIAPI
ApplePlatformSecureExitBootServicesCb (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  (VOID)Context;
  mPhysicalPresenceArmed = FALSE;
  mAtRuntime             = TRUE;
  mCachedProtocol        = NULL;
}

EFI_STATUS
EFIAPI
ApplePlatformSecureLibConstructor (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  (VOID)ImageHandle;
  (VOID)SystemTable;

  if (gBS == NULL) {
    return EFI_SUCCESS;
  }

  // Always track ExitBootServices in every module instance linking this library
  // so UserPhysicalPresent() never dereferences Boot Services at runtime.
  (VOID)gBS->CreateEventEx (
               EVT_NOTIFY_SIGNAL,
               TPL_NOTIFY,
               ApplePlatformSecureExitBootServicesCb,
               NULL,
               &gEfiEventExitBootServicesGuid,
               &mExitBootServicesEvent
               );

  Status = gBS->LocateProtocol (
                  &gApplePlatformPhysicalPresenceProtocolGuid,
                  NULL,
                  (VOID **)&mCachedProtocol
                  );
  if (!EFI_ERROR (Status) && (mCachedProtocol != NULL)) {
    return EFI_SUCCESS;
  }

  // First resident module installs the singleton physical-presence protocol
  // and registers automatic ReadyToBoot disarming.
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &mProtocolHandle,
                  &gApplePlatformPhysicalPresenceProtocolGuid,
                  &mLocalProtocol,
                  NULL
                  );
  if (!EFI_ERROR (Status)) {
    mCachedProtocol = &mLocalProtocol;
    (VOID)gBS->CreateEventEx (
                 EVT_NOTIFY_SIGNAL,
                 TPL_CALLBACK,
                 ApplePlatformSecureReadyToBootCb,
                 NULL,
                 &gEfiEventReadyToBootGuid,
                 &mReadyToBootEvent
                 );
  }

  return EFI_SUCCESS;
}

/**
  Detects whether a physically present user has armed Secure Boot configuration
  through an active interactive AuroraBios setup session.

  @retval TRUE   AuroraBios has explicitly armed physical presence during Boot Services.
  @retval FALSE  Default state, after AuroraBios exits, on ReadyToBoot, or at Runtime.
**/
BOOLEAN
EFIAPI
UserPhysicalPresent (
  VOID
  )
{
  APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL  *Protocol;
  EFI_STATUS                                 Status;

  if (mAtRuntime || (gBS == NULL)) {
    return FALSE;
  }

  Protocol = mCachedProtocol;
  if (Protocol == NULL) {
    Status = gBS->LocateProtocol (
                    &gApplePlatformPhysicalPresenceProtocolGuid,
                    NULL,
                    (VOID **)&Protocol
                    );
    if (EFI_ERROR (Status) || (Protocol == NULL)) {
      return FALSE;
    }

    mCachedProtocol = Protocol;
  }

  if (Protocol->GetPhysicalPresence == NULL) {
    return FALSE;
  }

  return Protocol->GetPhysicalPresence (Protocol);
}
