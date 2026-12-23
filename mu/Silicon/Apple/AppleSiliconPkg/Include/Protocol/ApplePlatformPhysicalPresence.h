/** @file
  Private platform physical presence coordination protocol between
  ApplePlatformSecureLib and AuroraBios interactive UEFI Setup.

  Allows AuroraBios (an interactive local firmware setup UI) to arm and
  disarm UserPhysicalPresent() strictly while performing user-confirmed
  UEFI Secure Boot policy / key mutations. Automatically disarms on
  ReadyToBoot and ExitBootServices so non-interactive boot code and OS
  runtime services can never assert physical presence.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL_H_
#define APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL_H_

#include <Uefi.h>

#define APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL_GUID \
  { 0x7e41c9b2, 0x5d83, 0x4f16, { 0xa8, 0x2c, 0x91, 0x3f, 0x6b, 0x04, 0x8d, 0xe5 } }

#define APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL_REVISION  0x00010000u

typedef struct _APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *APPLE_PLATFORM_SET_PHYSICAL_PRESENCE)(
  IN APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL  *This,
  IN BOOLEAN                                    Present
  );

typedef
BOOLEAN
(EFIAPI *APPLE_PLATFORM_GET_PHYSICAL_PRESENCE)(
  IN APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL  *This
  );

struct _APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL {
  UINT32                                Revision;
  APPLE_PLATFORM_SET_PHYSICAL_PRESENCE  SetPhysicalPresence;
  APPLE_PLATFORM_GET_PHYSICAL_PRESENCE  GetPhysicalPresence;
};

extern EFI_GUID  gApplePlatformPhysicalPresenceProtocolGuid;

#endif /* APPLE_PLATFORM_PHYSICAL_PRESENCE_PROTOCOL_H_ */
