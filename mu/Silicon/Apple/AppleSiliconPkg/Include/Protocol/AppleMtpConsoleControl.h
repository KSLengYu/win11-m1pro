/** @file
  Coordination protocol for AppleMtpHidDxe's UEFI ConIn keyboard console.

  Allows full-screen UEFI applications that drive the Apple MTP DockChannel
  directly (such as AuroraBios for trackpad + keyboard setup, or AuroraCsm)
  to suspend AppleMtpHidDxe's timer polling while active and resume it when
  returning to BDS, UEFI Shell, or an OS loader, while keeping the shared
  'MTPH' preboot handoff record synchronized for Windows AppleMtpHid.sys.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef APPLE_MTP_CONSOLE_CONTROL_PROTOCOL_H_
#define APPLE_MTP_CONSOLE_CONTROL_PROTOCOL_H_

#include <Uefi.h>

#define APPLE_MTP_CONSOLE_CONTROL_PROTOCOL_REVISION  0x00010001u

typedef struct _APPLE_MTP_CONSOLE_CONTROL_PROTOCOL APPLE_MTP_CONSOLE_CONTROL_PROTOCOL;

/**
  Stop AppleMtpHidDxe's periodic DockChannel poll timer and flush an up-to-date
  'MTPH' preboot handoff record so another UEFI component can safely assume
  exclusive DockChannel ownership.
**/
typedef
EFI_STATUS
(EFIAPI *APPLE_MTP_CONSOLE_SUSPEND)(
  IN APPLE_MTP_CONSOLE_CONTROL_PROTOCOL  *This
  );

/**
  Re-synchronize AppleMtpHidDxe's sequence numbers and endpoint readiness flags
  from the 'MTPH' preboot handoff record (if valid) and resume periodic
  DockChannel polling for UEFI ConIn.
**/
typedef
EFI_STATUS
(EFIAPI *APPLE_MTP_CONSOLE_RESUME)(
  IN APPLE_MTP_CONSOLE_CONTROL_PROTOCOL  *This
  );

/**
  Write an up-to-date CRC32-verified 'MTPH' preboot handoff record to the
  reserved MTP staging window immediately.
**/
typedef
EFI_STATUS
(EFIAPI *APPLE_MTP_CONSOLE_PUBLISH_HANDOFF)(
  IN APPLE_MTP_CONSOLE_CONTROL_PROTOCOL  *This
  );

/**
  Returns TRUE when AppleMtpHidDxe currently owns and polls DockChannel.
**/
typedef
BOOLEAN
(EFIAPI *APPLE_MTP_CONSOLE_IS_ACTIVE)(
  IN APPLE_MTP_CONSOLE_CONTROL_PROTOCOL  *This
  );

/**
  Optionally load trackpad firmware (tpmtfw.bin from ESP or NTFS) at
  <= TPL_CALLBACK once block storage is connected, bootstrap MultiTouch, and
  publish 'MTPH' with MT_READY so EFI_SIMPLE_POINTER_PROTOCOL goes live.
**/
typedef
EFI_STATUS
(EFIAPI *APPLE_MTP_CONSOLE_BOOTSTRAP_TRACKPAD)(
  IN APPLE_MTP_CONSOLE_CONTROL_PROTOCOL  *This
  );

struct _APPLE_MTP_CONSOLE_CONTROL_PROTOCOL {
  UINT32                                Revision;
  APPLE_MTP_CONSOLE_SUSPEND             Suspend;
  APPLE_MTP_CONSOLE_RESUME              Resume;
  APPLE_MTP_CONSOLE_PUBLISH_HANDOFF     PublishHandoff;
  APPLE_MTP_CONSOLE_IS_ACTIVE           IsActive;
  APPLE_MTP_CONSOLE_BOOTSTRAP_TRACKPAD  BootstrapTrackpad;
};

extern EFI_GUID  gAppleMtpConsoleControlProtocolGuid;
extern EFI_GUID  gAppleMtpConsoleDevicePathGuid;

#endif
