/** @file
  AppleMtpHidDxe - Native UEFI ConIn keyboard console driver over Apple MTP
  DockChannel (M2-and-later Apple Silicon laptops, including J813 & J815).

  Drives the prebooted MTP DockChannel directly (IRQ/CFG/DATA apertures from
  /arm-io/dockchannel-mtp, never touching /arm-io/mtp ASC registers), enables
  STM and the built-in keyboard, exposes EFI_SIMPLE_TEXT_INPUT_PROTOCOL and
  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL for BDS/UEFI Shell/OS boot loaders, and
  publishes a CRC32-verified 'MTPH' preboot handoff record in the reserved
  MTP staging carveout so both AuroraBios and Windows AppleMtpHid.sys adopt
  the already-enumerated endpoints cleanly.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <PiDxe.h>
#include <IndustryStandard/AuraMtpHandoff.h>
#include <Library/AppleDTLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/UefiLib.h>
#include <Protocol/AppleMtpConsoleControl.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/SimplePointer.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextInEx.h>

#include "../../Application/AuroraBios/AuroraNtfsReader.h"
#include "AppleMtpConInCore.h"

STATIC_ASSERT (
  OFFSET_OF (APPLE_MTP_PREBOOT_HANDOFF_RECORD, Crc32) == 32,
  "APPLE_MTP_PREBOOT_HANDOFF_RECORD Crc32 offset must match Windows AppleMtpPrebootHandoff.h"
  );
STATIC_ASSERT (
  sizeof (APPLE_MTP_PREBOOT_HANDOFF_RECORD) == (40 + APPLE_MTP_HANDOFF_MAX_INIT),
  "APPLE_MTP_PREBOOT_HANDOFF_RECORD size must match Windows AppleMtpPrebootHandoff.h"
  );

#define APPLE_MTP_CONIN_POLL_PERIOD_100NS  100000ULL  // 10 ms
#define APPLE_MTP_NOTIFY_SIGNATURE         SIGNATURE_32 ('M', 'T', 'P', 'N')
#define APPLE_MTP_PENDING_NOTIFY_CAP       16u

#pragma pack(1)
typedef struct {
  VENDOR_DEVICE_PATH        Vendor;
  EFI_DEVICE_PATH_PROTOCOL  End;
} APPLE_MTP_CONSOLE_DEVICE_PATH;
#pragma pack()

typedef struct {
  UINT32                        Signature;
  LIST_ENTRY                    Link;
  EFI_KEY_DATA                  KeyData;
  EFI_KEY_NOTIFY_FUNCTION       NotifyFn;
} APPLE_MTP_KEY_NOTIFY_ENTRY;

typedef struct {
  EFI_HANDLE                           Handle;
  EFI_SIMPLE_TEXT_INPUT_PROTOCOL       TextIn;
  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL    TextInEx;
  EFI_SIMPLE_POINTER_PROTOCOL          SimplePointer;
  EFI_SIMPLE_POINTER_MODE              SimplePointerMode;
  APPLE_MTP_CONSOLE_CONTROL_PROTOCOL   Control;
  APPLE_MTP_CONSOLE_DEVICE_PATH        DevicePath;

  UINT64                               IrqBase;
  UINT64                               CfgBase;
  UINT64                               DataBase;
  UINT64                               StagingVa;
  UINT64                               StagingDva;
  UINT32                               StagingSize;

  BOOLEAN                              Suspended;
  BOOLEAN                              ExitedBootServices;
  BOOLEAN                              MtBootstrapAttempted;

  EFI_EVENT                            PollTimer;
  EFI_EVENT                            KeyNotifyEvent;
  EFI_EVENT                            ExitBootServicesEvent;

  LIST_ENTRY                           NotifyList;
  EFI_KEY_DATA                         PendingNotify[APPLE_MTP_PENDING_NOTIFY_CAP];
  UINT32                               PendingNotifyHead;
  UINT32                               PendingNotifyCount;

  APPLE_MTP_CONIN_CORE                 Core;
} APPLE_MTP_CONIN_DEV;

STATIC APPLE_MTP_CONIN_DEV  *mMtpDev = NULL;

STATIC
UINT32
MtpNowMs (
  VOID
  )
{
  return (UINT32)(GetTimeInNanoSecond (GetPerformanceCounter ()) / 1000000ULL);
}

STATIC
UINT32
MtpRdLe32Local (
  IN CONST UINT8  *Buf
  )
{
  return (UINT32)Buf[0] |
         ((UINT32)Buf[1] << 8) |
         ((UINT32)Buf[2] << 16) |
         ((UINT32)Buf[3] << 24);
}

STATIC
VOID
MtpConvertKeyToEfi (
  IN  CONST APPLE_MTP_UEFI_KEY  *Src,
  OUT EFI_KEY_DATA              *Dst
  )
{
  Dst->Key.ScanCode            = Src->ScanCode;
  Dst->Key.UnicodeChar         = Src->UnicodeChar;
  Dst->KeyState.KeyShiftState  = Src->KeyShiftState;
  Dst->KeyState.KeyToggleState = Src->KeyToggleState;
}

STATIC
VOID
MtpConvertEfiToKey (
  IN  CONST EFI_KEY_DATA    *Src,
  OUT APPLE_MTP_UEFI_KEY    *Dst
  )
{
  Dst->ScanCode       = Src->Key.ScanCode;
  Dst->UnicodeChar    = Src->Key.UnicodeChar;
  Dst->KeyShiftState  = Src->KeyState.KeyShiftState;
  Dst->KeyToggleState = Src->KeyState.KeyToggleState;
}

STATIC
BOOLEAN
MtpTxPacket (
  IN APPLE_MTP_CONIN_DEV  *Dev,
  IN CONST UINT8          *Packet,
  IN UINTN                Length
  )
{
  UINTN   Off = 0u;
  UINT32  StartMs = MtpNowMs ();

  while (Off < Length) {
    UINT32  FreeBytes = MmioRead32 ((UINTN)(Dev->DataBase + APPLE_MTP_DC_DATA_TX_FREE));
    if (FreeBytes == 0u) {
      if ((MtpNowMs () - StartMs) > 500u) {
        return FALSE;
      }

      MicroSecondDelay (500);
      continue;
    }

    while ((Off + 4u <= Length) && (FreeBytes >= 4u)) {
      UINT32  Word = MtpRdLe32Local (Packet + Off);
      MmioWrite32 ((UINTN)(Dev->DataBase + APPLE_MTP_DC_DATA_TX32), Word);
      Off       += 4u;
      FreeBytes -= 4u;
    }

    while ((Off < Length) && (FreeBytes > 0u) && ((Length - Off) < 4u)) {
      MmioWrite32 ((UINTN)(Dev->DataBase + APPLE_MTP_DC_DATA_TX8), (UINT32)Packet[Off]);
      Off++;
      FreeBytes--;
    }
  }

  return TRUE;
}

STATIC
VOID
MtpDrainRxLocked (
  IN OUT APPLE_MTP_CONIN_DEV  *Dev,
  IN     UINT32               NowMs
  )
{
  UINT32  Pass;

  for (Pass = 0u; Pass < 8u; Pass++) {
    UINT32  Avail = MmioRead32 ((UINTN)(Dev->DataBase + APPLE_MTP_DC_DATA_RX_COUNT));
    UINT32  Budget;

    if (Avail == 0u) {
      break;
    }

    Budget = (Avail < APPLE_MTP_DC_FIFO_SIZE) ? Avail : APPLE_MTP_DC_FIFO_SIZE;
    while (Budget >= 4u) {
      UINT32  Val = MmioRead32 ((UINTN)(Dev->DataBase + APPLE_MTP_DC_DATA_RX32));
      UINT32  ByteIdx;

      for (ByteIdx = 0u; ByteIdx < 4u; ByteIdx++) {
        AppleMtpCoreFeedByte (&Dev->Core, (UINT8)((Val >> (ByteIdx * 8u)) & 0xFFu), NowMs);
      }

      Budget -= 4u;
    }

    while (Budget > 0u) {
      UINT32  Val = MmioRead32 ((UINTN)(Dev->DataBase + APPLE_MTP_DC_DATA_RX8));
      AppleMtpCoreFeedByte (&Dev->Core, (UINT8)((Val >> 8) & 0xFFu), NowMs);
      Budget--;
    }
  }
}

STATIC
VOID
MtpQueueMatchingNotifiesLocked (
  IN OUT APPLE_MTP_CONIN_DEV     *Dev,
  IN     CONST APPLE_MTP_UEFI_KEY  *Key
  )
{
  LIST_ENTRY                  *Link;
  BOOLEAN                     Matched = FALSE;
  APPLE_MTP_UEFI_KEY          RegKey;

  if (IsListEmpty (&Dev->NotifyList) || (Dev->KeyNotifyEvent == NULL)) {
    return;
  }

  for (Link = GetFirstNode (&Dev->NotifyList);
       !IsNull (&Dev->NotifyList, Link);
       Link = GetNextNode (&Dev->NotifyList, Link))
  {
    APPLE_MTP_KEY_NOTIFY_ENTRY  *Entry = BASE_CR (Link, APPLE_MTP_KEY_NOTIFY_ENTRY, Link);
    MtpConvertEfiToKey (&Entry->KeyData, &RegKey);
    if (AppleMtpCoreMatchKeyNotify (&RegKey, Key)) {
      Matched = TRUE;
      break;
    }
  }

  if (Matched && (Dev->PendingNotifyCount < APPLE_MTP_PENDING_NOTIFY_CAP)) {
    UINT32  Tail = (Dev->PendingNotifyHead + Dev->PendingNotifyCount) % APPLE_MTP_PENDING_NOTIFY_CAP;
    MtpConvertKeyToEfi (Key, &Dev->PendingNotify[Tail]);
    Dev->PendingNotifyCount++;
    gBS->SignalEvent (Dev->KeyNotifyEvent);
  }
}

STATIC
VOID
MtpPollHardwareLocked (
  IN OUT APPLE_MTP_CONIN_DEV  *Dev
  )
{
  UINT32  NowMs;
  UINT32  BeforeCount;
  UINT32  AfterCount;
  UINT32  Idx;

  if ((Dev == NULL) || Dev->Suspended || Dev->ExitedBootServices) {
    return;
  }

  NowMs       = MtpNowMs ();
  BeforeCount = Dev->Core.QueueCount;

  MtpDrainRxLocked (Dev, NowMs);
  AppleMtpCoreTickRepeat (&Dev->Core, NowMs);

  AfterCount = Dev->Core.QueueCount;
  if (AfterCount > BeforeCount) {
    for (Idx = BeforeCount; Idx < AfterCount; Idx++) {
      UINT32  Slot = (Dev->Core.QueueHead + Idx) % APPLE_MTP_KEY_QUEUE_CAP;
      MtpQueueMatchingNotifiesLocked (Dev, &Dev->Core.Queue[Slot]);
    }
  }
}

STATIC
BOOLEAN
MtpSendCommCmdAndWaitAck (
  IN OUT APPLE_MTP_CONIN_DEV  *Dev,
  IN     CONST UINT8          *Cmd,
  IN     UINTN                CmdLen,
  IN     UINT32               TimeoutMs
  )
{
  UINT8   PktBuf[64];
  UINTN   PktLen = 0u;
  UINT8   Seq;
  UINT32  StartMs;

  if ((Dev == NULL) || (Cmd == NULL) || (CmdLen == 0u)) {
    return FALSE;
  }

  Seq = Dev->Core.TxSeq[APPLE_MTP_IFACE_COMM]++;
  if (!AppleMtpBuildCommandPacket (
         Seq,
         APPLE_MTP_IFACE_COMM,
         2u,
         0u,
         Cmd,
         CmdLen,
         PktBuf,
         sizeof (PktBuf),
         &PktLen
         ))
  {
    return FALSE;
  }

  Dev->Core.AckWaiting       = TRUE;
  Dev->Core.AckExpectedIface = APPLE_MTP_IFACE_COMM;
  Dev->Core.AckExpectedSeq   = Seq;
  Dev->Core.AckExpectedCmd   = Cmd[0];
  Dev->Core.AckReceived      = FALSE;
  Dev->Core.AckReturnCode    = 0xFFFFFFFFu;

  if (!MtpTxPacket (Dev, PktBuf, PktLen)) {
    Dev->Core.AckWaiting = FALSE;
    return FALSE;
  }

  StartMs = MtpNowMs ();
  while ((MtpNowMs () - StartMs) < TimeoutMs) {
    MtpDrainRxLocked (Dev, MtpNowMs ());
    if (Dev->Core.AckReceived) {
      Dev->Core.AckWaiting = FALSE;
      return (Dev->Core.AckReturnCode == 0u);
    }

    MicroSecondDelay (1000);
  }

  Dev->Core.AckWaiting = FALSE;
  return FALSE;
}

STATIC
BOOLEAN
MtpSendEnableInterface (
  IN OUT APPLE_MTP_CONIN_DEV  *Dev,
  IN     UINT8                TargetIface
  )
{
  UINT8  Cmd[2];

  Cmd[0] = APPLE_MTP_CMD_ENABLE;
  Cmd[1] = TargetIface;
  return MtpSendCommCmdAndWaitAck (Dev, Cmd, sizeof (Cmd), 800u);
}

STATIC
BOOLEAN
MtpSendFirmwareCmd (
  IN OUT APPLE_MTP_CONIN_DEV  *Dev,
  IN     UINT8                TargetIface,
  IN     UINT64               Dva,
  IN     UINT32               Size
  )
{
  UINT8  Cmd[16];

  Cmd[0] = APPLE_MTP_CMD_SEND_FW;
  Cmd[1] = 2u;
  Cmd[2] = 0u;
  Cmd[3] = TargetIface;
  CopyMem (Cmd + 4u, &Dva, sizeof (Dva));
  CopyMem (Cmd + 12u, &Size, sizeof (Size));
  return MtpSendCommCmdAndWaitAck (Dev, Cmd, sizeof (Cmd), 1200u);
}

STATIC
BOOLEAN
MtpSendResetInterface (
  IN OUT APPLE_MTP_CONIN_DEV  *Dev,
  IN     UINT8                TargetIface,
  IN     UINT8                State,
  IN     UINT8                Method,
  IN     UINT8                Phase
  )
{
  UINT8   Cmd[9];
  UINT32  Zero = 0u;

  Cmd[0] = APPLE_MTP_CMD_RESET;
  Cmd[1] = Method;
  Cmd[2] = TargetIface;
  Cmd[3] = State;
  if (Method == APPLE_MTP_POWER_DIRECT) {
    return MtpSendCommCmdAndWaitAck (Dev, Cmd, 4u, 800u);
  }

  Cmd[4] = Phase;
  CopyMem (Cmd + 5u, &Zero, sizeof (Zero));
  return MtpSendCommCmdAndWaitAck (Dev, Cmd, 9u, 800u);
}

STATIC
BOOLEAN
MtpPublishHandoffLocked (
  IN APPLE_MTP_CONIN_DEV  *Dev
  )
{
  APPLE_MTP_PREBOOT_HANDOFF_RECORD  *Dst;

  if ((Dev == NULL) ||
      (Dev->StagingVa == 0ULL) ||
      (Dev->StagingSize < (APPLE_MTP_HANDOFF_OFFSET + sizeof (APPLE_MTP_PREBOOT_HANDOFF_RECORD))))
  {
    return FALSE;
  }

  Dst = (APPLE_MTP_PREBOOT_HANDOFF_RECORD *)(UINTN)(Dev->StagingVa + APPLE_MTP_HANDOFF_OFFSET);
  if (!AppleMtpBuildPrebootHandoff (&Dev->Core, Dst)) {
    return FALSE;
  }

  WriteBackInvalidateDataCacheRange ((VOID *)Dst, sizeof (*Dst));
  MemoryFence ();
  return TRUE;
}

STATIC
VOID
MtpQuiesceIrqLocked (
  IN OUT APPLE_MTP_CONIN_DEV  *Dev
  )
{
  UINT32  Mask;

  if ((Dev == NULL) || (Dev->IrqBase == 0ULL) || (Dev->DataBase == 0ULL)) {
    return;
  }

  Mask = MmioRead32 ((UINTN)(Dev->IrqBase + APPLE_MTP_DC_IRQ_MASK));
  MmioWrite32 ((UINTN)(Dev->IrqBase + APPLE_MTP_DC_IRQ_MASK), Mask & ~0x0Cu);
  MtpDrainRxLocked (Dev, MtpNowMs ());
  MmioWrite32 ((UINTN)(Dev->IrqBase + APPLE_MTP_DC_IRQ_FLAG), 0x0Cu);
}

//
// Timer, WaitForKey, KeyNotify, and ExitBootServices callbacks
//
STATIC
VOID
EFIAPI
MtpTimerPollCallback (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = (APPLE_MTP_CONIN_DEV *)Context;

  (VOID)Event;
  if (Dev != NULL) {
    MtpPollHardwareLocked (Dev);
  }
}

STATIC
VOID
EFIAPI
MtpWaitForKeyNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = (APPLE_MTP_CONIN_DEV *)Context;

  if (Dev == NULL) {
    return;
  }

  MtpPollHardwareLocked (Dev);
  if (AppleMtpCoreHasKey (&Dev->Core, FALSE)) {
    gBS->SignalEvent (Event);
  }
}

STATIC
VOID
EFIAPI
MtpWaitForKeyExNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = (APPLE_MTP_CONIN_DEV *)Context;

  if (Dev == NULL) {
    return;
  }

  MtpPollHardwareLocked (Dev);
  if (AppleMtpCoreHasKey (&Dev->Core, TRUE)) {
    gBS->SignalEvent (Event);
  }
}

STATIC
VOID
EFIAPI
MtpWaitForPointerNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = (APPLE_MTP_CONIN_DEV *)Context;

  if ((Dev == NULL) || Dev->Suspended || Dev->ExitedBootServices || !Dev->Core.MultiTouch.Ready) {
    return;
  }

  MtpPollHardwareLocked (Dev);
  if (AppleMtpCoreHasPointerState (&Dev->Core)) {
    gBS->SignalEvent (Event);
  }
}

STATIC
VOID
EFIAPI
MtpDispatchKeyNotifies (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = (APPLE_MTP_CONIN_DEV *)Context;

  (VOID)Event;
  if (Dev == NULL) {
    return;
  }

  for (;;) {
    EFI_TPL       OldTpl;
    EFI_KEY_DATA  KeyData;
    LIST_ENTRY    *Link;

    OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
    if (Dev->PendingNotifyCount == 0u) {
      gBS->RestoreTPL (OldTpl);
      break;
    }

    KeyData                = Dev->PendingNotify[Dev->PendingNotifyHead];
    Dev->PendingNotifyHead = (Dev->PendingNotifyHead + 1u) % APPLE_MTP_PENDING_NOTIFY_CAP;
    Dev->PendingNotifyCount--;
    gBS->RestoreTPL (OldTpl);

    for (Link = GetFirstNode (&Dev->NotifyList);
         !IsNull (&Dev->NotifyList, Link);
         Link = GetNextNode (&Dev->NotifyList, Link))
    {
      APPLE_MTP_KEY_NOTIFY_ENTRY  *Entry = BASE_CR (Link, APPLE_MTP_KEY_NOTIFY_ENTRY, Link);
      APPLE_MTP_UEFI_KEY          RegKey;
      APPLE_MTP_UEFI_KEY          InKey;

      MtpConvertEfiToKey (&Entry->KeyData, &RegKey);
      MtpConvertEfiToKey (&KeyData, &InKey);
      if ((Entry->NotifyFn != NULL) && AppleMtpCoreMatchKeyNotify (&RegKey, &InKey)) {
        Entry->NotifyFn (&KeyData);
      }
    }
  }
}

STATIC
VOID
EFIAPI
MtpOnExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = (APPLE_MTP_CONIN_DEV *)Context;

  (VOID)Event;
  if (Dev == NULL) {
    return;
  }

  if (Dev->PollTimer != NULL) {
    gBS->SetTimer (Dev->PollTimer, TimerCancel, 0);
  }

  Dev->ExitedBootServices    = TRUE;
  Dev->Core.Ptr.StateChanged = FALSE;

  //
  // If AuroraBios/AuroraCsm currently owns DockChannel (Suspended == TRUE),
  // it already published the authoritative 'MTPH' record (possibly including
  // MultiTouch readiness); do not overwrite it.
  //
  if (!Dev->Suspended) {
    MtpQuiesceIrqLocked (Dev);
    (VOID)MtpPublishHandoffLocked (Dev);
  }
}

//
// EFI_SIMPLE_TEXT_INPUT_PROTOCOL
//
STATIC
EFI_STATUS
EFIAPI
MtpTextInReset (
  IN EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,
  IN BOOLEAN                         ExtendedVerification
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = BASE_CR (This, APPLE_MTP_CONIN_DEV, TextIn);
  EFI_TPL              OldTpl;

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (!Dev->Suspended && !Dev->ExitedBootServices) {
    MtpDrainRxLocked (Dev, MtpNowMs ());
  }

  AppleMtpCoreResetQueue (&Dev->Core, ExtendedVerification);
  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtpTextInReadKeyStroke (
  IN  EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,
  OUT EFI_INPUT_KEY                   *Key
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = BASE_CR (This, APPLE_MTP_CONIN_DEV, TextIn);
  APPLE_MTP_UEFI_KEY   Popped;
  EFI_TPL              OldTpl;
  BOOLEAN              GotKey;

  if (Key == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  MtpPollHardwareLocked (Dev);
  GotKey = AppleMtpCorePopKey (&Dev->Core, &Popped, FALSE);
  gBS->RestoreTPL (OldTpl);

  if (!GotKey) {
    return EFI_NOT_READY;
  }

  Key->ScanCode    = Popped.ScanCode;
  Key->UnicodeChar = Popped.UnicodeChar;
  return EFI_SUCCESS;
}

//
// EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL
//
STATIC
EFI_STATUS
EFIAPI
MtpTextInExReset (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN BOOLEAN                            ExtendedVerification
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = BASE_CR (This, APPLE_MTP_CONIN_DEV, TextInEx);

  return MtpTextInReset (&Dev->TextIn, ExtendedVerification);
}

STATIC
EFI_STATUS
EFIAPI
MtpTextInExReadKeyStrokeEx (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  OUT EFI_KEY_DATA                       *KeyData
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = BASE_CR (This, APPLE_MTP_CONIN_DEV, TextInEx);
  APPLE_MTP_UEFI_KEY   Popped;
  EFI_TPL              OldTpl;
  BOOLEAN              GotKey;

  if (KeyData == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  MtpPollHardwareLocked (Dev);
  GotKey = AppleMtpCorePopKey (&Dev->Core, &Popped, TRUE);
  if (!GotKey) {
    KeyData->Key.ScanCode            = SCAN_NULL;
    KeyData->Key.UnicodeChar         = CHAR_NULL;
    KeyData->KeyState.KeyShiftState  = APPLE_MTP_SHIFT_STATE_VALID;
    KeyData->KeyState.KeyToggleState = Dev->Core.ToggleState;
    gBS->RestoreTPL (OldTpl);
    return EFI_NOT_READY;
  }

  gBS->RestoreTPL (OldTpl);
  MtpConvertKeyToEfi (&Popped, KeyData);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtpTextInExSetState (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN EFI_KEY_TOGGLE_STATE               *KeyToggleState
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = BASE_CR (This, APPLE_MTP_CONIN_DEV, TextInEx);
  EFI_TPL              OldTpl;

  if (KeyToggleState == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if ((*KeyToggleState & EFI_TOGGLE_STATE_VALID) == 0u) {
    return EFI_UNSUPPORTED;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  AppleMtpCoreSetToggleState (&Dev->Core, *KeyToggleState);
  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtpTextInExRegisterKeyNotify (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN  EFI_KEY_DATA                       *KeyData,
  IN  EFI_KEY_NOTIFY_FUNCTION            KeyNotificationFunction,
  OUT VOID                               **NotifyHandle
  )
{
  APPLE_MTP_CONIN_DEV         *Dev = BASE_CR (This, APPLE_MTP_CONIN_DEV, TextInEx);
  APPLE_MTP_KEY_NOTIFY_ENTRY  *Entry;
  EFI_TPL                     OldTpl;

  if ((KeyData == NULL) || (KeyNotificationFunction == NULL) || (NotifyHandle == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Entry = AllocateZeroPool (sizeof (*Entry));
  if (Entry == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Entry->Signature = APPLE_MTP_NOTIFY_SIGNATURE;
  Entry->KeyData   = *KeyData;
  Entry->NotifyFn  = KeyNotificationFunction;

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  InsertTailList (&Dev->NotifyList, &Entry->Link);
  gBS->RestoreTPL (OldTpl);

  *NotifyHandle = Entry;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtpTextInExUnregisterKeyNotify (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN VOID                               *NotificationHandle
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = BASE_CR (This, APPLE_MTP_CONIN_DEV, TextInEx);
  LIST_ENTRY           *Link;
  EFI_TPL              OldTpl;

  if (NotificationHandle == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  for (Link = GetFirstNode (&Dev->NotifyList);
       !IsNull (&Dev->NotifyList, Link);
       Link = GetNextNode (&Dev->NotifyList, Link))
  {
    APPLE_MTP_KEY_NOTIFY_ENTRY  *Entry = BASE_CR (Link, APPLE_MTP_KEY_NOTIFY_ENTRY, Link);
    if ((VOID *)Entry == NotificationHandle) {
      RemoveEntryList (&Entry->Link);
      gBS->RestoreTPL (OldTpl);
      FreePool (Entry);
      return EFI_SUCCESS;
    }
  }

  gBS->RestoreTPL (OldTpl);
  return EFI_INVALID_PARAMETER;
}

//
// EFI_SIMPLE_POINTER_PROTOCOL
//
STATIC
EFI_STATUS
EFIAPI
MtpSimplePointerReset (
  IN EFI_SIMPLE_POINTER_PROTOCOL  *This,
  IN BOOLEAN                      ExtendedVerification
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = BASE_CR (This, APPLE_MTP_CONIN_DEV, SimplePointer);
  EFI_TPL              OldTpl;

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (!Dev->Suspended && !Dev->ExitedBootServices) {
    MtpDrainRxLocked (Dev, MtpNowMs ());
  }

  AppleMtpCoreResetPointer (&Dev->Core, ExtendedVerification);
  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtpSimplePointerGetState (
  IN  EFI_SIMPLE_POINTER_PROTOCOL  *This,
  OUT EFI_SIMPLE_POINTER_STATE     *State
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = BASE_CR (This, APPLE_MTP_CONIN_DEV, SimplePointer);
  EFI_TPL              OldTpl;
  BOOLEAN              Ok;

  if (State == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (Dev->Suspended || Dev->ExitedBootServices || !Dev->Core.MultiTouch.Ready) {
    gBS->RestoreTPL (OldTpl);
    return EFI_NOT_READY;
  }

  MtpPollHardwareLocked (Dev);
  Ok = AppleMtpCorePopPointerState (
         &Dev->Core,
         &State->RelativeMovementX,
         &State->RelativeMovementY,
         &State->RelativeMovementZ,
         &State->LeftButton,
         &State->RightButton
         );
  gBS->RestoreTPL (OldTpl);
  return Ok ? EFI_SUCCESS : EFI_NOT_READY;
}

//
// APPLE_MTP_CONSOLE_CONTROL_PROTOCOL
//
STATIC
EFI_STATUS
EFIAPI
MtpControlSuspend (
  IN APPLE_MTP_CONSOLE_CONTROL_PROTOCOL  *This
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = BASE_CR (This, APPLE_MTP_CONIN_DEV, Control);
  EFI_TPL              OldTpl;

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (!Dev->Suspended && !Dev->ExitedBootServices) {
    if (Dev->PollTimer != NULL) {
      gBS->SetTimer (Dev->PollTimer, TimerCancel, 0);
    }

    MtpQuiesceIrqLocked (Dev);
    (VOID)MtpPublishHandoffLocked (Dev);
    Dev->Suspended = TRUE;
  }

  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtpControlResume (
  IN APPLE_MTP_CONSOLE_CONTROL_PROTOCOL  *This
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = BASE_CR (This, APPLE_MTP_CONIN_DEV, Control);
  EFI_TPL              OldTpl;

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (Dev->Suspended && !Dev->ExitedBootServices) {
    //
    // Sync TxSeq and endpoint readiness (especially MultiTouch.Ready) from the
    // 'MTPH' record published by AuroraBios/AuroraCsm before resuming polling.
    //
    if ((Dev->StagingVa != 0ULL) &&
        (Dev->StagingSize >= (APPLE_MTP_HANDOFF_OFFSET + sizeof (APPLE_MTP_PREBOOT_HANDOFF_RECORD))))
    {
      APPLE_MTP_PREBOOT_HANDOFF_RECORD  *Src;
      APPLE_MTP_PREBOOT_HANDOFF_RECORD  *Copy;

      Src  = (APPLE_MTP_PREBOOT_HANDOFF_RECORD *)(UINTN)(Dev->StagingVa + APPLE_MTP_HANDOFF_OFFSET);
      Copy = AllocatePool (sizeof (*Copy));
      if (Copy != NULL) {
        InvalidateDataCacheRange ((VOID *)Src, sizeof (*Src));
        CopyMem (Copy, Src, sizeof (*Copy));
        if (AppleMtpValidatePrebootHandoff (Copy)) {
          CopyMem (Dev->Core.TxSeq, Copy->TxSeq, sizeof (Dev->Core.TxSeq));
          if ((Copy->Flags & APPLE_MTP_HANDOFF_FLAG_STM_READY) != 0u) {
            Dev->Core.Stm.Ready = TRUE;
          }

          if ((Copy->Flags & APPLE_MTP_HANDOFF_FLAG_KB_READY) != 0u) {
            Dev->Core.Keyboard.Ready = TRUE;
          }

          if ((Copy->Flags & APPLE_MTP_HANDOFF_FLAG_MT_READY) != 0u) {
            Dev->Core.MultiTouch.Ready = TRUE;
          }
        }

        FreePool (Copy);
      }
    }

    AppleMtpStreamConsume (&Dev->Core.Stream);
    AppleMtpCoreResetQueue (&Dev->Core, TRUE);
    AppleMtpCoreResetPointer (&Dev->Core, TRUE);

    {
      UINT32  Mask = MmioRead32 ((UINTN)(Dev->IrqBase + APPLE_MTP_DC_IRQ_MASK));
      MmioWrite32 ((UINTN)(Dev->IrqBase + APPLE_MTP_DC_IRQ_MASK), Mask & ~0x0Cu);
      MmioWrite32 ((UINTN)(Dev->IrqBase + APPLE_MTP_DC_IRQ_FLAG), 0x0Cu);
      MmioWrite32 ((UINTN)(Dev->CfgBase + APPLE_MTP_DC_CFG_RX_THRESH), 1u);
    }

    Dev->Suspended = FALSE;
    if (Dev->PollTimer != NULL) {
      gBS->SetTimer (Dev->PollTimer, TimerPeriodic, APPLE_MTP_CONIN_POLL_PERIOD_100NS);
    }
  }

  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtpControlPublishHandoff (
  IN APPLE_MTP_CONSOLE_CONTROL_PROTOCOL  *This
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = BASE_CR (This, APPLE_MTP_CONIN_DEV, Control);
  EFI_TPL              OldTpl;
  BOOLEAN              Ok;

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  Ok     = MtpPublishHandoffLocked (Dev);
  gBS->RestoreTPL (OldTpl);
  return Ok ? EFI_SUCCESS : EFI_NOT_READY;
}

STATIC
BOOLEAN
EFIAPI
MtpControlIsActive (
  IN APPLE_MTP_CONSOLE_CONTROL_PROTOCOL  *This
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = BASE_CR (This, APPLE_MTP_CONIN_DEV, Control);

  return (!Dev->Suspended && !Dev->ExitedBootServices);
}

typedef struct {
  EFI_BLOCK_IO_PROTOCOL  *BlkIo;
  UINT32                 BlockSize;
  UINT8                  *BounceBuf;
  UINTN                  BounceCap;
} MTP_DXE_BLKIO_CTX;

STATIC
BOOLEAN
MtpDxeBlkIoReadBytes (
  VOID    *Context,
  UINT64  ByteOffset,
  UINTN   Length,
  VOID    *OutBuffer
  )
{
  MTP_DXE_BLKIO_CTX  *C   = (MTP_DXE_BLKIO_CTX *)Context;
  UINT32             Bs;
  UINTN              MaxChunkBlocks;
  UINT8              *Dst = (UINT8 *)OutBuffer;
  UINTN              Done = 0u;

  if ((C == NULL) || (C->BlkIo == NULL) || (C->BlockSize == 0u) || (Length == 0u)) {
    return FALSE;
  }

  Bs             = C->BlockSize;
  MaxChunkBlocks = (65536u / Bs);
  if (MaxChunkBlocks == 0u) {
    MaxChunkBlocks = 1u;
  }

  while (Done < Length) {
    UINT64      CurOff     = ByteOffset + (UINT64)Done;
    UINT64      StartLba   = CurOff / Bs;
    UINTN       InBlockOff = (UINTN)(CurOff % Bs);
    UINTN       Rem        = Length - Done;
    UINTN       NeedBlocks = (InBlockOff + Rem + Bs - 1u) / Bs;
    UINTN       TakeBlocks = (NeedBlocks < MaxChunkBlocks) ? NeedBlocks : MaxChunkBlocks;
    UINTN       ReadBytes  = TakeBlocks * (UINTN)Bs;
    UINTN       AvailBytes = ReadBytes - InBlockOff;
    UINTN       CopyBytes  = (Rem < AvailBytes) ? Rem : AvailBytes;
    EFI_STATUS  Status;

    if ((StartLba + (UINT64)TakeBlocks - 1ULL) > C->BlkIo->Media->LastBlock) {
      return FALSE;
    }

    if (ReadBytes > C->BounceCap) {
      if (C->BounceBuf != NULL) {
        FreePool (C->BounceBuf);
      }

      C->BounceBuf = AllocatePool (ReadBytes);
      if (C->BounceBuf == NULL) {
        C->BounceCap = 0u;
        return FALSE;
      }

      C->BounceCap = ReadBytes;
    }

    Status = C->BlkIo->ReadBlocks (C->BlkIo, C->BlkIo->Media->MediaId, StartLba, ReadBytes, C->BounceBuf);
    if (EFI_ERROR (Status)) {
      return FALSE;
    }

    CopyMem (Dst + Done, C->BounceBuf + InBlockOff, CopyBytes);
    Done += CopyBytes;
  }

  return TRUE;
}

STATIC
BOOLEAN
MtpLoadTrackpadFirmware (
  OUT UINT8  *OutBuf,
  IN  UINTN  MaxBytes,
  OUT UINTN  *OutLen,
  OUT CHAR8  *SourceOut,
  IN  UINTN  SourceCap
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0u;
  UINTN       I;

  *OutLen = 0u;
  AsciiStrCpyS (SourceOut, SourceCap, "NONE");

  // 1. Fast path: FAT ESP (\EFI\Aurora\tpmtfw.bin)
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles)) &&
      (Handles != NULL))
  {
    BOOLEAN      IsJ514s = FALSE;
    dt_node_t    *DtRoot = dt_get ("/");
    if (DtRoot != NULL) {
      UINTN        TargetLen = 0u;
      CONST CHAR8  *Target   = (CONST CHAR8 *)dt_node_prop (DtRoot, "target-type", &TargetLen);
      if ((Target != NULL) && (TargetLen >= 4u) && (AsciiStrnCmp (Target, "J514", 4u) == 0)) {
        IsJ514s = TRUE;
      }
    }
    STATIC CONST CHAR16 *CONST  EspPaths[] = {
      L"\\EFI\\Aurora\\tpmtfw.bin",
      L"\\EFI\\Aurora\\tpmtfw-j813.bin",
      L"\\EFI\\Aurora\\tpmtfw-j514s.bin",
      L"\\EFI\\Aurora\\tpmtfw-j516c.bin"
    };
    for (I = 0u; I < Count; I++) {
      EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs   = NULL;
      EFI_FILE_PROTOCOL                *Root = NULL;
      UINTN                            P;

      if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs)) ||
          (Fs == NULL) || EFI_ERROR (Fs->OpenVolume (Fs, &Root)) || (Root == NULL))
      {
        continue;
      }

      for (P = 0u; P < ARRAY_SIZE (EspPaths); P++) {
        EFI_FILE_PROTOCOL  *File  = NULL;
        UINTN              ReadSz = MaxBytes;
        if ((P == 2u) && !IsJ514s) {
          continue;
        }
        if (!EFI_ERROR (Root->Open (Root, &File, (CHAR16 *)EspPaths[P], EFI_FILE_MODE_READ, 0)) && (File != NULL)) {
          if (!EFI_ERROR (File->Read (File, &ReadSz, OutBuf)) &&
              (ReadSz >= APPLE_MTP_FW_HDR_SIZE) &&
              (MtpRdLe32Local (OutBuf) == APPLE_MTP_FW_MAGIC))
          {
            *OutLen = ReadSz;
            AsciiStrCpyS (SourceOut, SourceCap, "ESP");
            File->Close (File);
            Root->Close (Root);
            FreePool (Handles);
            return TRUE;
          }

          File->Close (File);
        }
      }

      Root->Close (Root);
    }

    FreePool (Handles);
  }

  // 2. Fallback: NTFS logical partitions (\Windows\System32\drivers\tpmtfw.bin or HIDF *.bin)
  Handles = NULL;
  Count   = 0u;
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles)) &&
      (Handles != NULL))
  {
    MTP_DXE_BLKIO_CTX  RdCtx;
    ZeroMem (&RdCtx, sizeof (RdCtx));

    for (I = 0u; I < Count; I++) {
      EFI_BLOCK_IO_PROTOCOL  *BlkIo = NULL;
      UINT64                 PartBytes;
      UINTN                  FoundLen = 0u;
      CHAR8                  MatchedName[64];

      if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiBlockIoProtocolGuid, (VOID **)&BlkIo)) ||
          (BlkIo == NULL) || (BlkIo->Media == NULL) || !BlkIo->Media->MediaPresent ||
          !BlkIo->Media->LogicalPartition || (BlkIo->Media->BlockSize == 0u) || (BlkIo->Media->BlockSize > 16384u))
      {
        continue;
      }

      PartBytes       = (BlkIo->Media->LastBlock + 1ULL) * (UINT64)BlkIo->Media->BlockSize;
      RdCtx.BlkIo     = BlkIo;
      RdCtx.BlockSize = BlkIo->Media->BlockSize;

      if (AuroraNtfsReadFile (
            MtpDxeBlkIoReadBytes,
            &RdCtx,
            PartBytes,
            "Windows\\System32\\drivers\\tpmtfw.bin",
            OutBuf,
            MaxBytes,
            &FoundLen
            ) &&
          (FoundLen >= APPLE_MTP_FW_HDR_SIZE) &&
          (MtpRdLe32Local (OutBuf) == APPLE_MTP_FW_MAGIC))
      {
        *OutLen = FoundLen;
        AsciiStrCpyS (SourceOut, SourceCap, "NTFS");
        if (RdCtx.BounceBuf != NULL) {
          FreePool (RdCtx.BounceBuf);
        }

        FreePool (Handles);
        return TRUE;
      }

      if (AuroraNtfsFindMagicBinInDir (
            MtpDxeBlkIoReadBytes,
            &RdCtx,
            PartBytes,
            "Windows\\System32\\drivers",
            APPLE_MTP_FW_MAGIC,
            OutBuf,
            MaxBytes,
            &FoundLen,
            MatchedName,
            sizeof (MatchedName)
            ))
      {
        *OutLen = FoundLen;
        AsciiStrCpyS (SourceOut, SourceCap, "NTFS");
        if (RdCtx.BounceBuf != NULL) {
          FreePool (RdCtx.BounceBuf);
        }

        FreePool (Handles);
        return TRUE;
      }
    }

    if (RdCtx.BounceBuf != NULL) {
      FreePool (RdCtx.BounceBuf);
    }

    FreePool (Handles);
  }

  return FALSE;
}

STATIC
BOOLEAN
MtpBoardRequiresSmcGpioReset (
  VOID
  )
{
  dt_node_t    *Root;
  CONST CHAR8  *Target;
  UINTN        Len = 0u;

  Root = dt_get ("/");
  if (Root == NULL) {
    return FALSE;
  }

  Target = (CONST CHAR8 *)dt_node_prop (Root, "target-type", &Len);
  if ((Target != NULL) && (Len >= 4u) && (AsciiStrnCmp (Target, "J815", 4u) == 0)) {
    // J815 macOS 27.x trackpad FW requires SMC GPIO 28 (gP1c) AFE reset around FW load.
    return TRUE;
  }

  return FALSE;
}

STATIC
EFI_STATUS
EFIAPI
MtpControlBootstrapTrackpad (
  IN APPLE_MTP_CONSOLE_CONTROL_PROTOCOL  *This
  )
{
  APPLE_MTP_CONIN_DEV  *Dev = BASE_CR (This, APPLE_MTP_CONIN_DEV, Control);
  EFI_TPL              CurTpl;
  EFI_TPL              OldTpl;
  UINT8                *FwContainer;
  UINTN                FwLen      = 0u;
  UINTN                PayloadLen = 0u;
  UINTN                SafeCap;
  CHAR8                FwSource[16];
  BOOLEAN              Ok;
  UINT32               StartMs;

  if (Dev == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (Dev->Core.MultiTouch.Ready) {
    return EFI_SUCCESS;
  }

  if (Dev->Suspended || Dev->ExitedBootServices ||
      !Dev->Core.MultiTouch.Present || Dev->MtBootstrapAttempted)
  {
    return EFI_NOT_READY;
  }

  // Must run at <= TPL_CALLBACK because SimpleFileSystem / BlockIo calls are forbidden at TPL_NOTIFY.
  CurTpl = gBS->RaiseTPL (TPL_HIGH_LEVEL);
  gBS->RestoreTPL (CurTpl);
  if (CurTpl > TPL_CALLBACK) {
    return EFI_UNSUPPORTED;
  }

  // Skip platforms requiring SMC GPIO AFE reset until UEFI drives SMC GPIO.
  if (Dev->Core.MultiTouch.HasGpio || MtpBoardRequiresSmcGpioReset ()) {
    Dev->MtBootstrapAttempted = TRUE;
    DEBUG ((DEBUG_INFO, "MTPHID: skipping DXE trackpad FW bootstrap (board requires SMC GPIO AFE reset)\n"));
    return EFI_UNSUPPORTED;
  }

  if ((Dev->StagingVa == 0ULL) || (Dev->StagingDva == 0ULL) ||
      (Dev->StagingSize < (APPLE_MTP_HANDOFF_OFFSET + sizeof (APPLE_MTP_PREBOOT_HANDOFF_RECORD))))
  {
    return EFI_NOT_READY;
  }

  Dev->MtBootstrapAttempted = TRUE;

  FwContainer = AllocatePool (APPLE_MTP_FW_MAX_CONTAINER);
  if (FwContainer == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  if (!MtpLoadTrackpadFirmware (FwContainer, APPLE_MTP_FW_MAX_CONTAINER, &FwLen, FwSource, sizeof (FwSource))) {
    FreePool (FwContainer);
    return EFI_NOT_FOUND;
  }

  SafeCap = (Dev->StagingSize < APPLE_MTP_HANDOFF_OFFSET) ? (UINTN)Dev->StagingSize : (UINTN)APPLE_MTP_HANDOFF_OFFSET;
  if (!AppleMtpCorePrepareFirmware (
         FwContainer,
         FwLen,
         Dev->Core.MultiTouch.Interface,
         (UINT8 *)(UINTN)Dev->StagingVa,
         SafeCap,
         &PayloadLen
         ))
  {
    FreePool (FwContainer);
    return EFI_COMPROMISED_DATA;
  }

  FreePool (FwContainer);
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)Dev->StagingVa, PayloadLen);
  MemoryFence ();

  // Execute transactional MultiTouch bring-up at TPL_NOTIFY so PollTimer cannot race DockChannel.
  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (Dev->Suspended || Dev->ExitedBootServices) {
    gBS->RestoreTPL (OldTpl);
    return EFI_ABORTED;
  }

  Ok = MtpSendEnableInterface (Dev, Dev->Core.MultiTouch.Interface);
  if (Ok) {
    Ok = MtpSendFirmwareCmd (Dev, Dev->Core.MultiTouch.Interface, Dev->StagingDva, (UINT32)PayloadLen);
  }

  if (Ok) {
    Ok = MtpSendResetInterface (Dev, Dev->Core.MultiTouch.Interface, 0u, APPLE_MTP_POWER_TRANSACT, APPLE_MTP_PHASE_WILL);
  }

  if (Ok) {
    Ok = MtpSendResetInterface (Dev, Dev->Core.MultiTouch.Interface, 0u, APPLE_MTP_POWER_TRANSACT, APPLE_MTP_PHASE_HAS);
  }

  if (Ok) {
    Ok = MtpSendResetInterface (Dev, Dev->Core.MultiTouch.Interface, 2u, APPLE_MTP_POWER_TRANSACT, APPLE_MTP_PHASE_WILL);
  }

  if (Ok) {
    StartMs = MtpNowMs ();
    while ((MtpNowMs () - StartMs) < APPLE_MTP_POWER_SETTLE_MS) {
      MtpDrainRxLocked (Dev, MtpNowMs ());
      MicroSecondDelay (2000);
    }

    Ok = MtpSendResetInterface (Dev, Dev->Core.MultiTouch.Interface, 2u, APPLE_MTP_POWER_TRANSACT, APPLE_MTP_PHASE_HAS);
  }

  if (Ok) {
    Dev->Core.MultiTouch.Enabled = TRUE;
    StartMs                      = MtpNowMs ();
    while (!Dev->Core.MultiTouch.Ready && ((MtpNowMs () - StartMs) < 1500u)) {
      MtpDrainRxLocked (Dev, MtpNowMs ());
      MicroSecondDelay (2000);
    }
  }

  // Always publish updated 'MTPH' (even on failure) so TxSeq stays synced for Windows AppleMtpHid.sys.
  (VOID)MtpPublishHandoffLocked (Dev);
  gBS->RestoreTPL (OldTpl);

  DEBUG ((
    DEBUG_ERROR,
    "MTPHID: SimplePointer trackpad bootstrap (%a, %u bytes) iface=%u ready=%u\n",
    FwSource,
    (UINT32)PayloadLen,
    Dev->Core.MultiTouch.Interface,
    Dev->Core.MultiTouch.Ready ? 1u : 0u
    ));

  return Dev->Core.MultiTouch.Ready ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

STATIC
BOOLEAN
MtpHasCarrierInputMailbox (
  VOID
  )
{
  dt_node_t  *Chosen;
  UINTN      Size = 0u;

  Chosen = dt_get ("/chosen");
  if (Chosen == NULL) {
    return FALSE;
  }

  return (dt_node_prop (Chosen, "aura,windows-input-v1", &Size) != NULL);
}

STATIC
BOOLEAN
MtpStagingRangeIsReservedInGcd (
  IN UINT64  Base,
  IN UINT64  Size
  )
{
  UINTN                            Count = 0u;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  *Map  = NULL;
  UINTN                            Idx;
  UINT64                           Top;
  BOOLEAN                          Safe = TRUE;

  if ((Size == 0ULL) || (Base > (MAX_UINT64 - Size)) || (gDS == NULL)) {
    return FALSE;
  }

  Top = Base + Size;
  if (EFI_ERROR (gDS->GetMemorySpaceMap (&Count, &Map)) || (Map == NULL)) {
    return FALSE;
  }

  for (Idx = 0u; Idx < Count; Idx++) {
    UINT64  DescBase;
    UINT64  DescTop;

    if (Map[Idx].GcdMemoryType != EfiGcdMemoryTypeSystemMemory) {
      continue;
    }

    DescBase = Map[Idx].BaseAddress;
    if (Map[Idx].Length > (MAX_UINT64 - DescBase)) {
      Safe = FALSE;
      break;
    }

    DescTop = DescBase + Map[Idx].Length;
    if ((DescBase < Top) && (Base < DescTop)) {
      DEBUG ((
        DEBUG_ERROR,
        "MTPHID: staging range [0x%Lx, 0x%Lx) overlaps GCD system memory [0x%Lx, 0x%Lx); refusing\n",
        Base,
        Top,
        DescBase,
        DescTop
        ));
      Safe = FALSE;
      break;
    }
  }

  FreePool (Map);
  return Safe;
}

/**
  Where this guest reaches the MTP staging carveout.

  The carveout's physical address (PcdAppleMtpStagingBase) is only identity-mapped for the guest
  while it lies inside guest RAM; MemoryInitPeiLib then reserves it. When the host keeps it
  outside guest RAM (MemoryInitPeiLib: "active J813 MTP lies outside guest RAM", the J813
  layout with a chainloaded resident), the only guest view is the window the hypervisor backs
  with the same pages at the IOP's DART address, IPA PcdAppleMtpStagingDva (mtp_handoff.c
  mtp_handoff_map_guest_staging()). That is also the address Windows' AppleMtpHid maps (MTP.asl
  _CRS). Writing the physical address there faulted in this driver (FAR 0x100200F8000).

  Map that window as uncached-capable MMIO space, write-back, non-executable, and use it. It is
  not RAM in the UEFI memory map, so no OS allocates it.
**/
STATIC
EFI_STATUS
MtpResolveStagingVa (
  IN  UINT64  StagingPa,
  IN  UINT32  StagingSize,
  OUT UINT64  *StagingVa
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Desc;
  UINT64                           Window;
  EFI_STATUS                       Status;

  *StagingVa = 0ULL;
  if ((StagingPa == 0ULL) || (StagingSize == 0u) || (gDS == NULL)) {
    return EFI_NOT_FOUND;
  }

  Status = gDS->GetMemorySpaceDescriptor (StagingPa, &Desc);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Desc.GcdMemoryType != EfiGcdMemoryTypeNonExistent) {
    // Inside guest RAM: PEI reserved it (or it is system memory, which the gate refuses).
    *StagingVa = StagingPa;
    return EFI_SUCCESS;
  }

  Window = PcdGet64 (PcdAppleMtpStagingDva);
  if ((Window == 0ULL) || (Window > MAX_UINT64 - StagingSize)) {
    return EFI_NOT_FOUND;
  }

  Status = gDS->GetMemorySpaceDescriptor (Window, &Desc);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Desc.GcdMemoryType == EfiGcdMemoryTypeNonExistent) {
    Status = gDS->AddMemorySpace (
                    EfiGcdMemoryTypeMemoryMappedIo,
                    Window,
                    StagingSize,
                    EFI_MEMORY_UC | EFI_MEMORY_WC | EFI_MEMORY_WT | EFI_MEMORY_WB | EFI_MEMORY_XP
                    );
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "MTPHID: cannot add staging window 0x%Lx/+0x%x: %r\n", Window, StagingSize, Status));
      return Status;
    }
  } else if ((Desc.GcdMemoryType != EfiGcdMemoryTypeMemoryMappedIo) ||
             (Desc.BaseAddress + Desc.Length < Window + StagingSize))
  {
    DEBUG ((DEBUG_ERROR, "MTPHID: staging window 0x%Lx is already GCD type %d; refusing\n", Window, Desc.GcdMemoryType));
    return EFI_ACCESS_DENIED;
  }

  Status = gDS->SetMemorySpaceAttributes (Window, StagingSize, EFI_MEMORY_WB | EFI_MEMORY_XP);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "MTPHID: cannot map staging window 0x%Lx/+0x%x: %r\n", Window, StagingSize, Status));
    return Status;
  }

  DEBUG ((
    DEBUG_INFO,
    "MTPHID: staging 0x%Lx lies outside guest RAM; using its guest window 0x%Lx/+0x%x\n",
    StagingPa,
    Window,
    StagingSize
    ));
  *StagingVa = Window;
  return EFI_SUCCESS;
}

STATIC
BOOLEAN
MtpPolicyDisabledInAdt (
  VOID
  )
{
  dt_node_t    *Chosen;
  CONST UINT8  *Policy;
  UINTN        PolicySize = 0u;

  Chosen = dt_get ("/chosen");
  if (Chosen == NULL) {
    return FALSE;
  }

  Policy = (CONST UINT8 *)dt_node_prop (Chosen, AURA_MTP_DISABLED_PROPERTY, &PolicySize);
  if (Policy == NULL) {
    return FALSE;
  }

  if (PolicySize != sizeof (UINT32)) {
    return TRUE;
  }

  return (MtpRdLe32Local (Policy) != 0u);
}

STATIC
BOOLEAN
MtpTryAdoptExistingHandoff (
  IN OUT APPLE_MTP_CONIN_DEV  *Dev
  )
{
  APPLE_MTP_PREBOOT_HANDOFF_RECORD  *Src;
  APPLE_MTP_PREBOOT_HANDOFF_RECORD  *Copy;
  BOOLEAN                           Adopted;

  if ((Dev->StagingVa == 0ULL) ||
      (Dev->StagingSize < (APPLE_MTP_HANDOFF_OFFSET + sizeof (APPLE_MTP_PREBOOT_HANDOFF_RECORD))))
  {
    return FALSE;
  }

  Src  = (APPLE_MTP_PREBOOT_HANDOFF_RECORD *)(UINTN)(Dev->StagingVa + APPLE_MTP_HANDOFF_OFFSET);
  Copy = AllocatePool (sizeof (*Copy));
  if (Copy == NULL) {
    return FALSE;
  }

  InvalidateDataCacheRange ((VOID *)Src, sizeof (*Src));
  CopyMem (Copy, Src, sizeof (*Copy));
  Adopted = AppleMtpCoreAdoptHandoff (&Dev->Core, Copy);
  FreePool (Copy);
  return Adopted;
}

EFI_STATUS
EFIAPI
AppleMtpHidDxeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  dt_node_t            *DockNode;
  UINT64               IrqBase  = 0ULL;
  UINT64               CfgBase  = 0ULL;
  UINT64               DataBase = 0ULL;
  UINT64               RegBase  = 0ULL;
  UINT64               RegSize  = 0ULL;
  UINT64               StagingVa;
  UINT32               StagingSize;
  APPLE_MTP_CONIN_DEV  *Dev;
  UINT32               StartMs;
  UINT32               LastPacketMs;
  UINT32               LastCount;
  BOOLEAN              Adopted;
  EFI_STATUS           Status;

  (VOID)ImageHandle;
  (VOID)SystemTable;

  //
  // Gate 1: Skip DockChannel if Aura exposes an EL2 carrier input mailbox
  // (/chosen/aura,windows-input-v1) instead of direct DockChannel access.
  //
  if (MtpHasCarrierInputMailbox ()) {
    DEBUG ((DEBUG_INFO, "MTPHID: carrier input mailbox present; leaving DockChannel untouched\n"));
    return EFI_SUCCESS;
  }

  //
  // Gate 2: Respect Aura's explicit /chosen/aura,windows-mtp-disabled policy.
  //
  if (MtpPolicyDisabledInAdt ()) {
    DEBUG ((DEBUG_INFO, "MTPHID: disabled by /chosen/%a\n", AURA_MTP_DISABLED_PROPERTY));
    return EFI_SUCCESS;
  }

  //
  // Gate 3: Require a valid reserved MTP staging carveout covering the full
  // [StagingVa, StagingVa + StagingSize) DMA + 'MTPH' handoff window without
  // overlapping live DXE SystemMemory in the GCD map.
  //
  StagingSize = PcdGet32 (PcdAppleMtpStagingSize);
  if (EFI_ERROR (MtpResolveStagingVa (PcdGet64 (PcdAppleMtpStagingBase), StagingSize, &StagingVa))) {
    StagingVa = 0ULL;
  }

  if ((StagingVa == 0ULL) ||
      (StagingSize < (APPLE_MTP_HANDOFF_OFFSET + sizeof (APPLE_MTP_PREBOOT_HANDOFF_RECORD))) ||
      !MtpStagingRangeIsReservedInGcd (StagingVa, (UINT64)StagingSize))
  {
    DEBUG ((DEBUG_INFO, "MTPHID: no reserved MTP staging carveout; leaving DockChannel untouched\n"));
    return EFI_SUCCESS;
  }

  //
  // Gate 4: Locate /arm-io/dockchannel-mtp MMIO apertures from live ADT.
  // Never touch /arm-io/mtp ASC registers.
  //
  DockNode = dt_get ("/arm-io/dockchannel-mtp");
  if (DockNode == NULL) {
    return EFI_SUCCESS;
  }

  if ((dt_node_reg (DockNode, 1, &RegBase, &RegSize) == 0) && (RegSize >= 0x1000u)) {
    IrqBase = RegBase;
  }

  if ((dt_node_reg (DockNode, 2, &RegBase, &RegSize) == 0) && (RegSize >= 0x1000u)) {
    CfgBase = RegBase;
  }

  if ((dt_node_reg (DockNode, 3, &RegBase, &RegSize) == 0) && (RegSize >= 0x1000u)) {
    DataBase = RegBase;
  } else if (CfgBase != 0ULL) {
    DataBase = CfgBase + 0x4000ULL;
  }

  if ((IrqBase == 0ULL) || (CfgBase == 0ULL) || (DataBase == 0ULL)) {
    DEBUG ((DEBUG_INFO, "MTPHID: incomplete /arm-io/dockchannel-mtp registers\n"));
    return EFI_SUCCESS;
  }

  Dev = AllocateZeroPool (sizeof (*Dev));
  if (Dev == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Dev->IrqBase     = IrqBase;
  Dev->CfgBase     = CfgBase;
  Dev->DataBase    = DataBase;
  Dev->StagingVa   = StagingVa;
  Dev->StagingDva  = PcdGet64 (PcdAppleMtpStagingDva);
  Dev->StagingSize = StagingSize;
  InitializeListHead (&Dev->NotifyList);
  AppleMtpCoreInit (&Dev->Core);

  //
  // Mask DockChannel channel-1 interrupts while UEFI polls the FIFO.
  //
  {
    UINT32  Mask = MmioRead32 ((UINTN)(Dev->IrqBase + APPLE_MTP_DC_IRQ_MASK));
    MmioWrite32 ((UINTN)(Dev->IrqBase + APPLE_MTP_DC_IRQ_MASK), Mask & ~0x0Cu);
    MmioWrite32 ((UINTN)(Dev->IrqBase + APPLE_MTP_DC_IRQ_FLAG), 0x0Cu);
    MmioWrite32 ((UINTN)(Dev->CfgBase + APPLE_MTP_DC_CFG_RX_THRESH), 1u);
  }

  Adopted = MtpTryAdoptExistingHandoff (Dev);
  if (!Adopted) {
    //
    // Drain initial 0xF0 INIT packets emitted by prebooted MTP RTKit.
    // Exits immediately once STM + Keyboard + MultiTouch INIT complete
    // (~1-5 ms on J813), or bails after 100 ms if the FIFO stays silent.
    //
    StartMs      = MtpNowMs ();
    LastPacketMs = StartMs;
    LastCount    = 0u;
    while ((MtpNowMs () - StartMs) < 900u) {
      MtpDrainRxLocked (Dev, MtpNowMs ());
      if (Dev->Core.PacketsRx != LastCount) {
        LastCount    = Dev->Core.PacketsRx;
        LastPacketMs = MtpNowMs ();
      }

      if (Dev->Core.Stm.InitComplete &&
          Dev->Core.Keyboard.InitComplete &&
          Dev->Core.MultiTouch.InitComplete)
      {
        break;
      }

      if ((Dev->Core.PacketsRx == 0u) && ((MtpNowMs () - StartMs) >= 100u)) {
        break;
      }

      if ((Dev->Core.Stm.InitComplete || Dev->Core.Keyboard.InitComplete) &&
          ((MtpNowMs () - LastPacketMs) >= 250u))
      {
        break;
      }

      MicroSecondDelay (2000);
    }
  }

  if (!Dev->Core.Stm.Present && !Dev->Core.Keyboard.Present) {
    DEBUG ((
      DEBUG_INFO,
      "MTPHID: no prebooted MTP INIT stream (rxPkts=%u errs=%u)\n",
      Dev->Core.PacketsRx,
      Dev->Core.FramingErrors
      ));
    FreePool (Dev);
    return EFI_SUCCESS;
  }

  //
  // Enable STM first (required ordering barrier on Apple MTP firmware).
  //
  if (Dev->Core.Stm.Present && !Dev->Core.Stm.Ready) {
    if (MtpSendEnableInterface (Dev, Dev->Core.Stm.Interface)) {
      Dev->Core.Stm.Enabled = TRUE;
      StartMs               = MtpNowMs ();
      while (!Dev->Core.Stm.Ready && ((MtpNowMs () - StartMs) < 800u)) {
        MtpDrainRxLocked (Dev, MtpNowMs ());
        MicroSecondDelay (2000);
      }
    }
  }

  //
  // Enable built-in keyboard (requires zero firmware upload).
  //
  if (Dev->Core.Keyboard.Present && !Dev->Core.Keyboard.Ready) {
    if (MtpSendEnableInterface (Dev, Dev->Core.Keyboard.Interface)) {
      Dev->Core.Keyboard.Enabled = TRUE;
      Dev->Core.Keyboard.Ready   = TRUE;
    }
  }

  //
  // Always publish 'MTPH' once we have consumed any 0xF0 INIT packets so
  // Windows AppleMtpHid.sys and AuroraBios can adopt the endpoints cleanly.
  //
  (VOID)MtpPublishHandoffLocked (Dev);

  if (!Dev->Core.Keyboard.Present || !Dev->Core.Keyboard.Ready) {
    DEBUG ((
      DEBUG_ERROR,
      "MTPHID: keyboard not ready (stm=%u kbPresent=%u kbReady=%u initBytes=%u); handoff preserved\n",
      Dev->Core.Stm.Ready ? 1u : 0u,
      Dev->Core.Keyboard.Present ? 1u : 0u,
      Dev->Core.Keyboard.Ready ? 1u : 0u,
      Dev->Core.CapturedInitLen
      ));
    FreePool (Dev);
    return EFI_SUCCESS;
  }

  //
  // Build VenHw(gAppleMtpConsoleDevicePathGuid) device path and protocol tables.
  //
  Dev->DevicePath.Vendor.Header.Type      = HARDWARE_DEVICE_PATH;
  Dev->DevicePath.Vendor.Header.SubType   = HW_VENDOR_DP;
  Dev->DevicePath.Vendor.Header.Length[0] = (UINT8)(sizeof (VENDOR_DEVICE_PATH) & 0xFFu);
  Dev->DevicePath.Vendor.Header.Length[1] = (UINT8)((sizeof (VENDOR_DEVICE_PATH) >> 8) & 0xFFu);
  CopyGuid (&Dev->DevicePath.Vendor.Guid, &gAppleMtpConsoleDevicePathGuid);
  Dev->DevicePath.End.Type      = END_DEVICE_PATH_TYPE;
  Dev->DevicePath.End.SubType   = END_ENTIRE_DEVICE_PATH_SUBTYPE;
  Dev->DevicePath.End.Length[0] = (UINT8)sizeof (EFI_DEVICE_PATH_PROTOCOL);
  Dev->DevicePath.End.Length[1] = 0u;

  Dev->TextIn.Reset         = MtpTextInReset;
  Dev->TextIn.ReadKeyStroke = MtpTextInReadKeyStroke;

  Dev->TextInEx.Reset               = MtpTextInExReset;
  Dev->TextInEx.ReadKeyStrokeEx     = MtpTextInExReadKeyStrokeEx;
  Dev->TextInEx.SetState            = MtpTextInExSetState;
  Dev->TextInEx.RegisterKeyNotify   = MtpTextInExRegisterKeyNotify;
  Dev->TextInEx.UnregisterKeyNotify = MtpTextInExUnregisterKeyNotify;

  Dev->Control.Revision          = APPLE_MTP_CONSOLE_CONTROL_PROTOCOL_REVISION;
  Dev->Control.Suspend           = MtpControlSuspend;
  Dev->Control.Resume            = MtpControlResume;
  Dev->Control.PublishHandoff    = MtpControlPublishHandoff;
  Dev->Control.IsActive          = MtpControlIsActive;
  Dev->Control.BootstrapTrackpad = MtpControlBootstrapTrackpad;

  Dev->SimplePointerMode.ResolutionX = APPLE_MTP_PTR_RESOLUTION;
  Dev->SimplePointerMode.ResolutionY = APPLE_MTP_PTR_RESOLUTION;
  Dev->SimplePointerMode.ResolutionZ = 0u;
  Dev->SimplePointerMode.LeftButton  = TRUE;
  Dev->SimplePointerMode.RightButton = TRUE;
  Dev->SimplePointer.Reset           = MtpSimplePointerReset;
  Dev->SimplePointer.GetState        = MtpSimplePointerGetState;
  Dev->SimplePointer.Mode            = &Dev->SimplePointerMode;

  Status = gBS->CreateEvent (
                  EVT_NOTIFY_WAIT,
                  TPL_NOTIFY,
                  MtpWaitForKeyNotify,
                  Dev,
                  &Dev->TextIn.WaitForKey
                  );
  if (EFI_ERROR (Status)) {
    goto ErrorCleanup;
  }

  Status = gBS->CreateEvent (
                  EVT_NOTIFY_WAIT,
                  TPL_NOTIFY,
                  MtpWaitForKeyExNotify,
                  Dev,
                  &Dev->TextInEx.WaitForKeyEx
                  );
  if (EFI_ERROR (Status)) {
    goto ErrorCleanup;
  }

  Status = gBS->CreateEvent (
                  EVT_NOTIFY_WAIT,
                  TPL_NOTIFY,
                  MtpWaitForPointerNotify,
                  Dev,
                  &Dev->SimplePointer.WaitForInput
                  );
  if (EFI_ERROR (Status)) {
    goto ErrorCleanup;
  }

  Status = gBS->CreateEvent (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  MtpDispatchKeyNotifies,
                  Dev,
                  &Dev->KeyNotifyEvent
                  );
  if (EFI_ERROR (Status)) {
    goto ErrorCleanup;
  }

  Status = gBS->CreateEvent (
                  EVT_TIMER | EVT_NOTIFY_SIGNAL,
                  TPL_NOTIFY,
                  MtpTimerPollCallback,
                  Dev,
                  &Dev->PollTimer
                  );
  if (EFI_ERROR (Status)) {
    goto ErrorCleanup;
  }

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_NOTIFY,
                  MtpOnExitBootServices,
                  Dev,
                  &gEfiEventExitBootServicesGuid,
                  &Dev->ExitBootServicesEvent
                  );
  if (EFI_ERROR (Status)) {
    goto ErrorCleanup;
  }

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Dev->Handle,
                  &gEfiDevicePathProtocolGuid,
                  &Dev->DevicePath,
                  &gEfiSimpleTextInProtocolGuid,
                  &Dev->TextIn,
                  &gEfiSimpleTextInputExProtocolGuid,
                  &Dev->TextInEx,
                  &gAppleMtpConsoleControlProtocolGuid,
                  &Dev->Control,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    goto ErrorCleanup;
  }

  if (Dev->Core.MultiTouch.Present) {
    Status = gBS->InstallProtocolInterface (
                    &Dev->Handle,
                    &gEfiSimplePointerProtocolGuid,
                    EFI_NATIVE_INTERFACE,
                    &Dev->SimplePointer
                    );
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_WARN, "MTPHID: failed to install SimplePointer protocol: %r\n", Status));
    }
  }

  mMtpDev = Dev;
  gBS->SetTimer (Dev->PollTimer, TimerPeriodic, APPLE_MTP_CONIN_POLL_PERIOD_100NS);

  DEBUG ((
    DEBUG_ERROR,
    "MTPHID: ConIn keyboard%a ready (stm=%u kb=%u mt=%u rptIds=%u initBytes=%u handoff=0x%Lx)\n",
    Dev->Core.MultiTouch.Present ? " + SimplePointer" : "",
    Dev->Core.Stm.Ready ? 1u : 0u,
    Dev->Core.Keyboard.Interface,
    Dev->Core.MultiTouch.Present ? Dev->Core.MultiTouch.Interface : 0u,
    Dev->Core.Keyboard.UsesReportIds ? 1u : 0u,
    Dev->Core.CapturedInitLen,
    Dev->StagingVa + APPLE_MTP_HANDOFF_OFFSET
    ));

  return EFI_SUCCESS;

ErrorCleanup:
  if (Dev->ExitBootServicesEvent != NULL) {
    gBS->CloseEvent (Dev->ExitBootServicesEvent);
  }

  if (Dev->PollTimer != NULL) {
    gBS->CloseEvent (Dev->PollTimer);
  }

  if (Dev->KeyNotifyEvent != NULL) {
    gBS->CloseEvent (Dev->KeyNotifyEvent);
  }

  if (Dev->SimplePointer.WaitForInput != NULL) {
    gBS->CloseEvent (Dev->SimplePointer.WaitForInput);
  }

  if (Dev->TextInEx.WaitForKeyEx != NULL) {
    gBS->CloseEvent (Dev->TextInEx.WaitForKeyEx);
  }

  if (Dev->TextIn.WaitForKey != NULL) {
    gBS->CloseEvent (Dev->TextIn.WaitForKey);
  }

  FreePool (Dev);
  return Status;
}
