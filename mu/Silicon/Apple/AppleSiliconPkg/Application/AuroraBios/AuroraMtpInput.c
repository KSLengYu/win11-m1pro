/** @file
  Native Apple MTP (DockChannel) Keyboard + Trackpad input and FPWM Keyboard
  Backlight controller for Aurora UEFI Setup on Apple Silicon (J813 / M5).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AuroraMtpInput.h"
#include "AuroraNtfsReader.h"

#ifdef AURORA_BIOS_HOST_TEST
#include <string.h>
#define MTP_ZERO(P, S)    memset ((P), 0, (S))
#define MTP_COPY(D, S, N) memcpy ((D), (S), (N))
#else
#include <Uefi.h>
#include <PiDxe.h>
#include <Guid/FileInfo.h>
#include <AuroraCarrier.h>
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
#include <Protocol/AppleMtpConsoleControl.h>
#include <Protocol/BlockIo.h>
#include <Protocol/SimpleFileSystem.h>
#define MTP_ZERO(P, S)    ZeroMem ((P), (S))
#define MTP_COPY(D, S, N) CopyMem ((D), (S), (N))
#endif

// ---------------------------------------------------------------------------
// Little-Endian Helpers
// ---------------------------------------------------------------------------
static UINT16
MtpRdLe16 (
  const UINT8  *P
  )
{
  return (UINT16)((UINT16)P[0] | ((UINT16)P[1] << 8));
}

static INT16
MtpRdLeS16 (
  const UINT8  *P
  )
{
  return (INT16)MtpRdLe16 (P);
}

static UINT32
MtpRdLe32 (
  const UINT8  *P
  )
{
  return (UINT32)P[0] |
         ((UINT32)P[1] << 8) |
         ((UINT32)P[2] << 16) |
         ((UINT32)P[3] << 24);
}

static VOID
MtpWrLe16 (
  UINT8   *P,
  UINT16  V
  )
{
  P[0] = (UINT8)(V & 0xFFu);
  P[1] = (UINT8)((V >> 8) & 0xFFu);
}

static VOID
MtpWrLe32 (
  UINT8   *P,
  UINT32  V
  )
{
  P[0] = (UINT8)(V & 0xFFu);
  P[1] = (UINT8)((V >> 8) & 0xFFu);
  P[2] = (UINT8)((V >> 16) & 0xFFu);
  P[3] = (UINT8)((V >> 24) & 0xFFu);
}

#ifndef AURORA_BIOS_HOST_TEST
static VOID
MtpWrLe64 (
  UINT8   *P,
  UINT64  V
  )
{
  MtpWrLe32 (P, (UINT32)(V & 0xFFFFFFFFULL));
  MtpWrLe32 (P + 4u, (UINT32)((V >> 32) & 0xFFFFFFFFULL));
}

static BOOLEAN
MtpStrEq (
  const UINT8  *Buf,
  UINTN        Len,
  const char   *Lit
  )
{
  UINTN  I = 0;

  while (Lit[I] != '\0') {
    if (I >= Len || Buf[I] != (UINT8)Lit[I]) {
      return FALSE;
    }
    I++;
  }
  return (I == Len);
}
#endif

// ---------------------------------------------------------------------------
// Portable DockChannel + MTP Protocol Core
// ---------------------------------------------------------------------------
UINT32
AuroraDcComputeChecksum (
  const UINT8  *Data,
  UINTN        Length
  )
{
  UINT32  Sum = 0;
  UINTN   Off;

  for (Off = 0; Off + 4u <= Length; Off += 4u) {
    Sum += MtpRdLe32 (Data + Off);
  }
  return 0xFFFFFFFFu - Sum;
}

BOOLEAN
AuroraMtpBuildCommandPacket (
  UINT8        Sequence,
  UINT8        Interface,
  UINT8        ReportType,
  UINT8        RequestType,
  const UINT8  *Payload,
  UINTN        PayloadLength,
  UINT8        *OutBuf,
  UINTN        OutCap,
  UINTN        *OutLen
  )
{
  UINTN   PaddedLen;
  UINTN   BodyLen;
  UINTN   TotalLen;
  UINT8   *Body;
  UINT32  Csum;

  if (OutBuf == NULL || OutLen == NULL || Interface >= AURORA_DC_MAX_IFACE) {
    return FALSE;
  }
  if (Payload == NULL && PayloadLength != 0u) {
    return FALSE;
  }

  PaddedLen = (PayloadLength + 3u) & ~(UINTN)3u;
  BodyLen   = AURORA_MTP_SUBHDR_SIZE + PaddedLen;
  TotalLen  = AURORA_DC_HDR_SIZE + BodyLen + AURORA_DC_CSUM_SIZE;
  if (TotalLen > OutCap || BodyLen > 0xFFFCu) {
    return FALSE;
  }

  // DockChannel 8-byte header
  OutBuf[0] = AURORA_DC_HDR_SIZE;
  OutBuf[1] = AURORA_DC_CHANNEL_CMD;
  MtpWrLe16 (OutBuf + 2u, (UINT16)BodyLen);
  OutBuf[4] = Sequence;
  OutBuf[5] = Interface;
  OutBuf[6] = 0;
  OutBuf[7] = 0;

  // MTP 8-byte subheader + aligned payload
  Body = OutBuf + AURORA_DC_HDR_SIZE;
  Body[0] = (UINT8)(((ReportType & 3u) << 6) | (RequestType & 0x3Fu));
  Body[1] = 0;
  MtpWrLe16 (Body + 2u, (UINT16)PayloadLength);
  MtpWrLe32 (Body + 4u, 0u);
  if (PayloadLength > 0u) {
    MTP_COPY (Body + AURORA_MTP_SUBHDR_SIZE, Payload, PayloadLength);
  }
  if (PaddedLen > PayloadLength) {
    MTP_ZERO (Body + AURORA_MTP_SUBHDR_SIZE + PayloadLength, PaddedLen - PayloadLength);
  }

  Csum = AuroraDcComputeChecksum (OutBuf, AURORA_DC_HDR_SIZE + BodyLen);
  MtpWrLe32 (OutBuf + AURORA_DC_HDR_SIZE + BodyLen, Csum);
  *OutLen = TotalLen;
  return TRUE;
}

static BOOLEAN
ParsePacketBuffer (
  const UINT8        *Buf,
  UINT32             Len,
  AURORA_MTP_PACKET  *Out
  )
{
  UINT16       BodyLen;
  UINT32       ExpectedCsum;
  UINT32       SuppliedCsum;
  const UINT8  *Body;
  UINT8        Flags;
  UINT8        Group;
  UINT8        Req;
  UINT16       PayloadLen;
  UINT32       PaddedLen;

  MTP_ZERO (Out, sizeof (*Out));
  if (Len < AURORA_DC_HDR_SIZE + AURORA_DC_CSUM_SIZE) {
    return FALSE;
  }
  if (Buf[0] != AURORA_DC_HDR_SIZE) {
    return FALSE;
  }
  if (Buf[1] != AURORA_DC_CHANNEL_CMD && Buf[1] != AURORA_DC_CHANNEL_RPT) {
    return FALSE;
  }
  if (Buf[5] >= AURORA_DC_MAX_IFACE || Buf[6] != 0u || Buf[7] != 0u) {
    return FALSE;
  }
  BodyLen = MtpRdLe16 (Buf + 2u);
  if ((BodyLen & 3u) != 0u) {
    return FALSE;
  }
  if (Len != (UINT32)AURORA_DC_HDR_SIZE + (UINT32)BodyLen + (UINT32)AURORA_DC_CSUM_SIZE) {
    return FALSE;
  }

  ExpectedCsum = AuroraDcComputeChecksum (Buf, (UINTN)AURORA_DC_HDR_SIZE + (UINTN)BodyLen);
  SuppliedCsum = MtpRdLe32 (Buf + AURORA_DC_HDR_SIZE + BodyLen);
  if (ExpectedCsum != SuppliedCsum) {
    return FALSE;
  }

  if (BodyLen < AURORA_MTP_SUBHDR_SIZE) {
    return FALSE;
  }
  Body       = Buf + AURORA_DC_HDR_SIZE;
  Flags      = Body[0];
  Group      = (Flags >> 6) & 3u;
  Req        = Flags & 0x3Fu;
  PayloadLen = MtpRdLe16 (Body + 2u);
  PaddedLen  = ((UINT32)PayloadLen + 3u) & ~3u;
  if (Body[1] != 0u || Group > 2u || Req > 1u) {
    return FALSE;
  }
  if ((UINT32)AURORA_MTP_SUBHDR_SIZE + PaddedLen != (UINT32)BodyLen) {
    return FALSE;
  }

  // Note: trailing bytes in [PayloadLen, PaddedLen) are NOT required to be zero
  // (Apple MTP firmware echoes the interface ID in the pad tail on ENABLE ACK).
  Out->Channel       = Buf[1];
  Out->Sequence      = Buf[4];
  Out->Interface     = Buf[5];
  Out->BodyLength    = BodyLen;
  Out->Body          = Body;
  Out->ReportType    = Group;
  Out->RequestType   = Req;
  Out->PayloadLength = PayloadLen;
  Out->ReturnCode    = MtpRdLe32 (Body + 4u);
  Out->Payload       = Body + AURORA_MTP_SUBHDR_SIZE;
  return TRUE;
}

BOOLEAN
AuroraMtpStreamPushByte (
  AURORA_MTP_STREAM  *Stream,
  UINT8              Byte,
  AURORA_MTP_PACKET  *OutPacket,
  BOOLEAN            *OutReady
  )
{
  UINT16  BodyLen;

  *OutReady = FALSE;
  if (Stream == NULL || OutPacket == NULL) {
    return FALSE;
  }
  if (Stream->Length >= sizeof (Stream->Buffer)) {
    MTP_ZERO (Stream, sizeof (*Stream));
    return FALSE;
  }

  // Re-sync byte-by-byte if the very first byte is not valid header length 0x08
  if (Stream->Length == 0u && Byte != AURORA_DC_HDR_SIZE) {
    return FALSE;
  }

  Stream->Buffer[Stream->Length++] = Byte;
  if (Stream->Length == AURORA_DC_HDR_SIZE) {
    if (Stream->Buffer[0] != AURORA_DC_HDR_SIZE ||
        (Stream->Buffer[1] != AURORA_DC_CHANNEL_CMD && Stream->Buffer[1] != AURORA_DC_CHANNEL_RPT) ||
        Stream->Buffer[5] >= AURORA_DC_MAX_IFACE ||
        Stream->Buffer[6] != 0u ||
        Stream->Buffer[7] != 0u) {
      MTP_ZERO (Stream, sizeof (*Stream));
      return FALSE;
    }
    BodyLen = MtpRdLe16 (Stream->Buffer + 2u);
    if ((BodyLen & 3u) != 0u) {
      MTP_ZERO (Stream, sizeof (*Stream));
      return FALSE;
    }
    Stream->ExpectedLength = AURORA_DC_HDR_SIZE + (UINT32)BodyLen + AURORA_DC_CSUM_SIZE;
    if (Stream->ExpectedLength > sizeof (Stream->Buffer)) {
      MTP_ZERO (Stream, sizeof (*Stream));
      return FALSE;
    }
  }

  if (Stream->ExpectedLength == 0u || Stream->Length < Stream->ExpectedLength) {
    return TRUE;
  }

  if (!ParsePacketBuffer (Stream->Buffer, Stream->Length, OutPacket)) {
    MTP_ZERO (Stream, sizeof (*Stream));
    return FALSE;
  }
  *OutReady = TRUE;
  return TRUE;
}

VOID
AuroraMtpStreamConsume (
  AURORA_MTP_STREAM  *Stream
  )
{
  if (Stream != NULL) {
    Stream->Length         = 0;
    Stream->ExpectedLength = 0;
  }
}

BOOLEAN
AuroraMtpHidUsesReportIds (
  const UINT8  *Descriptor,
  UINTN        Length,
  BOOLEAN      *UsesReportIds
  )
{
  UINTN  Off = 0;

  if (Descriptor == NULL || UsesReportIds == NULL || Length == 0u) {
    return FALSE;
  }
  *UsesReportIds = FALSE;
  while (Off < Length) {
    UINT8   Prefix = Descriptor[Off++];
    UINTN   DataLen;
    UINT32  Type;
    UINT32  Tag;

    if (Prefix == 0xFEu) {
      if (Length - Off < 2u) {
        return FALSE;
      }
      DataLen = Descriptor[Off];
      Off += 2u;
      if (DataLen > Length - Off) {
        return FALSE;
      }
      Off += DataLen;
      continue;
    }
    switch (Prefix & 3u) {
      case 0u: DataLen = 0u; break;
      case 1u: DataLen = 1u; break;
      case 2u: DataLen = 2u; break;
      default: DataLen = 4u; break;
    }
    if (DataLen > Length - Off) {
      return FALSE;
    }
    Type = (Prefix >> 2) & 3u;
    Tag  = (Prefix >> 4) & 0x0Fu;
    if (Type == 1u && Tag == 8u) {  // Global item: Report ID
      if (DataLen != 1u || Descriptor[Off] == 0u) {
        return FALSE;
      }
      *UsesReportIds = TRUE;
    }
    Off += DataLen;
  }
  return TRUE;
}

BOOLEAN
AuroraMtpPrepareFirmware (
  const UINT8  *Container,
  UINTN        ContainerLen,
  UINT8        TargetInterface,
  UINT8        *StagingOut,
  UINTN        StagingCap,
  UINTN        *OutPayloadLen
  )
{
  UINT32  Magic;
  UINT32  Version;
  UINT32  HdrLen;
  UINT32  DataLen;
  UINT32  IfaceOff;

  if (Container == NULL || StagingOut == NULL || OutPayloadLen == NULL) {
    return FALSE;
  }
  *OutPayloadLen = 0;
  if (TargetInterface == AURORA_MTP_IFACE_COMM || TargetInterface >= AURORA_DC_MAX_IFACE) {
    return FALSE;
  }
  if (ContainerLen < AURORA_MTP_FW_HDR_SIZE || ContainerLen > AURORA_MTP_FW_MAX_CONTAINER) {
    return FALSE;
  }

  Magic    = MtpRdLe32 (Container + 0u);
  Version  = MtpRdLe32 (Container + 4u);
  HdrLen   = MtpRdLe32 (Container + 8u);
  DataLen  = MtpRdLe32 (Container + 12u);
  IfaceOff = MtpRdLe32 (Container + 16u);
  if (Magic != AURORA_MTP_FW_MAGIC || Version != AURORA_MTP_FW_VERSION) {
    return FALSE;
  }
  if (HdrLen < AURORA_MTP_FW_HDR_SIZE || HdrLen > AURORA_MTP_FW_MAX_HDR || (UINTN)HdrLen > ContainerLen) {
    return FALSE;
  }
  if (DataLen == 0u || DataLen > AURORA_MTP_FW_MAX_DATA || (UINTN)DataLen > ContainerLen - (UINTN)HdrLen) {
    return FALSE;
  }
  if (IfaceOff >= DataLen || (UINTN)DataLen > StagingCap) {
    return FALSE;
  }

  MTP_COPY (StagingOut, Container + HdrLen, DataLen);
  if (IfaceOff != 0u) {
    StagingOut[IfaceOff] = TargetInterface;
  }
  *OutPayloadLen = DataLen;
  return TRUE;
}

// ---------------------------------------------------------------------------
// Apple USB-HID Keyboard Usage Translation + Key Repeat
// ---------------------------------------------------------------------------
AURORA_BIOS_KEY
AuroraMtpHidUsageToKey (
  UINT8    Usage,
  BOOLEAN  ShiftHeld
  )
{
  switch (Usage) {
    case 0x52u: return AURORA_KEY_UP;
    case 0x51u: return AURORA_KEY_DOWN;
    case 0x50u: return AURORA_KEY_LEFT;
    case 0x4Fu: return AURORA_KEY_RIGHT;
    case 0x28u:
    case 0x58u: return AURORA_KEY_ENTER;
    case 0x2Cu: return AURORA_KEY_SPACE;
    case 0x29u:
    case 0x2Au: return AURORA_KEY_ESC;
    case 0x2Bu: return ShiftHeld ? AURORA_KEY_SHIFT_TAB : AURORA_KEY_TAB;
    case 0x3Au: return AURORA_KEY_F1;
    case 0x3Bu: return AURORA_KEY_F2;
    case 0x3Cu: return AURORA_KEY_F3;
    case 0x3Du: return AURORA_KEY_F4;
    case 0x3Eu: return AURORA_KEY_F5;
    case 0x40u: return AURORA_KEY_F7;
    case 0x42u: return AURORA_KEY_F9;
    case 0x43u: return AURORA_KEY_F10;
    case 0x44u: return AURORA_KEY_F11;
    case 0x1Eu: return AURORA_KEY_F1;   // '1' -> Help / Tab 1
    case 0x1Fu: return AURORA_KEY_F2;   // '2' -> Easy/Advanced toggle
    case 0x20u: return AURORA_KEY_F3;   // '3' -> Sub-tab 3
    case 0x21u: return AURORA_KEY_F4;   // '4' -> Sub-tab 4
    case 0x22u: return AURORA_KEY_F5;   // '5' -> Sub-tab 5
    case 0x2Eu:
    case 0x57u: return AURORA_KEY_PLUS;
    case 0x2Du:
    case 0x56u: return AURORA_KEY_MINUS;
    case 0x0Bu: return AURORA_KEY_F1;   // 'H' -> Help
    default:    return AURORA_KEY_NONE;
  }
}

static BOOLEAN
IsUsageRepeatable (
  UINT8  Usage
  )
{
  return (Usage == 0x52u || Usage == 0x51u || Usage == 0x50u || Usage == 0x4Fu ||
          Usage == 0x2Eu || Usage == 0x2Du || Usage == 0x2Bu);
}

static VOID
PushEventKey (
  AURORA_MTP_INPUT_EVENTS  *Events,
  AURORA_BIOS_KEY          Key
  )
{
  if (Key != AURORA_KEY_NONE && Events->KeyCount < 8u) {
    Events->Keys[Events->KeyCount++] = (UINT8)Key;
  }
}

VOID
AuroraMtpDecodeKeyboardReport (
  AURORA_MTP_KB_STATE      *Kb,
  const UINT8              *WireReport,
  UINTN                    WireLen,
  BOOLEAN                  UsesReportIds,
  UINT32                   NowMs,
  AURORA_MTP_INPUT_EVENTS  *Events
  )
{
  const UINT8  *Payload;
  UINTN        PayloadLen;
  UINT8        Modifiers;
  BOOLEAN      ShiftHeld;
  const UINT8  *Keys;
  UINT32       I;
  UINT32       J;
  BOOLEAN      HeldStillPresent = FALSE;

  if (Kb == NULL || WireReport == NULL || Events == NULL || WireLen == 0u) {
    return;
  }

  if (UsesReportIds) {
    // Report ID 0x01 is the standard Apple MTP keyboard report.
    // Ignore non-keyboard reports (Fn/Consumer report IDs like 0x0C, 0xFF).
    if (WireReport[0] != 0x01u || WireLen < 9u) {
      return;
    }
    Payload    = WireReport + 1u;
    PayloadLen = WireLen - 1u;
  } else {
    if (WireLen < 8u) {
      return;
    }
    Payload    = WireReport;
    PayloadLen = WireLen;
  }

  if (PayloadLen < 8u) {
    return;
  }
  Modifiers = Payload[0];
  ShiftHeld = ((Modifiers & 0x22u) != 0u);  // Left Shift (0x02) or Right Shift (0x20)
  Keys      = Payload + 2u;

  // Reject rollover error (all 0x01)
  if (Keys[0] == 0x01u && Keys[1] == 0x01u) {
    return;
  }

  for (I = 0; I < 6u; I++) {
    UINT8    Usage = Keys[I];
    BOOLEAN  WasDown = FALSE;

    if (Usage == 0u) {
      continue;
    }
    if (Usage == Kb->HeldKey) {
      HeldStillPresent = TRUE;
    }
    for (J = 0; J < 6u; J++) {
      if (Kb->PrevKeys[J] == Usage) {
        WasDown = TRUE;
        break;
      }
    }
    if (!WasDown) {
      AURORA_BIOS_KEY  Mapped = AuroraMtpHidUsageToKey (Usage, ShiftHeld);
      PushEventKey (Events, Mapped);
      if (IsUsageRepeatable (Usage)) {
        Kb->HeldKey       = Usage;
        Kb->HeldModifiers = Modifiers;
        Kb->HeldStartMs   = NowMs;
        Kb->LastRepeatMs  = NowMs;
        HeldStillPresent  = TRUE;
      }
    }
  }

  if (!HeldStillPresent) {
    Kb->HeldKey = 0;
  }
  MTP_COPY (Kb->PrevKeys, Keys, 6u);
}

VOID
AuroraMtpTickKeyboardRepeat (
  AURORA_MTP_KB_STATE      *Kb,
  UINT32                   NowMs,
  AURORA_MTP_INPUT_EVENTS  *Events
  )
{
  if (Kb == NULL || Events == NULL || Kb->HeldKey == 0u) {
    return;
  }
  if (NowMs - Kb->HeldStartMs >= 360u && NowMs - Kb->LastRepeatMs >= 55u) {
    BOOLEAN          ShiftHeld = ((Kb->HeldModifiers & 0x22u) != 0u);
    AURORA_BIOS_KEY  Mapped    = AuroraMtpHidUsageToKey (Kb->HeldKey, ShiftHeld);
    PushEventKey (Events, Mapped);
    Kb->LastRepeatMs = NowMs;
  }
}

// ---------------------------------------------------------------------------
// Apple MultiTouch Trackpad Decoder (MTP 0x75 & SPI 0x02 Layouts)
// ---------------------------------------------------------------------------
#define MTP_TP_REPORT_ID         0x75u
#define MTP_TP_HDR_LEN           38u
#define MTP_TP_FINGER_COUNT_OFF  22u
#define MTP_TP_BUTTONS_OFF       23u
#define MTP_TP_FINGER_STRIDE     30u
#define MTP_TP_FINGER_X_OFF      4u
#define MTP_TP_FINGER_Y_OFF      6u
#define MTP_TP_FINGER_MAJOR_OFF  18u

#define SPI_TP_REPORT_ID         0x02u
#define SPI_TP_HDR_LEN           46u
#define SPI_TP_FINGER_COUNT_OFF  30u
#define SPI_TP_BUTTONS_OFF       31u

#define TP_MOTION_DIVISOR        4
#define TP_JUMP_GUARD_RAW        3500
#define TP_TAP_MAX_TIME_MS       220u
#define TP_TAP_MAX_DIST_RAW      260

static INT32
TpScaleMotion (
  INT32  RawDelta,
  INT32  *Remainder
  )
{
  INT32  Total  = RawDelta + *Remainder;
  INT32  Scaled = Total / TP_MOTION_DIVISOR;

  *Remainder = Total - Scaled * TP_MOTION_DIVISOR;
  if (Scaled > 96) {
    Scaled     = 96;
    *Remainder = 0;
  } else if (Scaled < -96) {
    Scaled     = -96;
    *Remainder = 0;
  }
  return Scaled;
}

BOOLEAN
AuroraMtpDecodeTrackpadReport (
  AURORA_MTP_TP_STATE      *Tp,
  const UINT8              *WireReport,
  UINTN                    WireLen,
  UINT32                   NowMs,
  AURORA_MTP_INPUT_EVENTS  *Events
  )
{
  const UINT8  *Frame     = WireReport;
  UINTN        FrameLen   = WireLen;
  UINTN        HdrLen     = MTP_TP_HDR_LEN;
  UINTN        CountOff   = MTP_TP_FINGER_COUNT_OFF;
  UINTN        BtnOff     = MTP_TP_BUTTONS_OFF;
  UINT8        HwCount;
  UINT8        ActiveCount = 0;
  BOOLEAN      PhysDown;
  INT16        PrimaryX = 0;
  INT16        PrimaryY = 0;
  INT32        Dx       = 0;
  INT32        Dy       = 0;
  UINT32       I;

  if (Tp == NULL || WireReport == NULL || Events == NULL || WireLen < MTP_TP_HDR_LEN) {
    return FALSE;
  }

  // Detect MTP 0x75 prefixed frame vs raw 38-byte MTP frame vs SPI 0x02 frame
  if (WireLen >= 1u + MTP_TP_HDR_LEN &&
      WireReport[0] == MTP_TP_REPORT_ID &&
      ((WireLen - 1u - MTP_TP_HDR_LEN) % MTP_TP_FINGER_STRIDE) == 0u) {
    Frame    = WireReport + 1u;
    FrameLen = WireLen - 1u;
  } else if (WireLen >= SPI_TP_HDR_LEN &&
             WireReport[0] == SPI_TP_REPORT_ID &&
             ((WireLen - SPI_TP_HDR_LEN) % MTP_TP_FINGER_STRIDE) == 0u) {
    HdrLen   = SPI_TP_HDR_LEN;
    CountOff = SPI_TP_FINGER_COUNT_OFF;
    BtnOff   = SPI_TP_BUTTONS_OFF;
  } else if (((WireLen - MTP_TP_HDR_LEN) % MTP_TP_FINGER_STRIDE) != 0u) {
    return FALSE;
  }

  HwCount  = Frame[CountOff];
  PhysDown = ((Frame[BtnOff] & 1u) != 0u);
  if (HwCount > 16u || HdrLen + (UINTN)HwCount * MTP_TP_FINGER_STRIDE > FrameLen) {
    return FALSE;
  }

  // Find active contacts (TouchMajor != 0)
  for (I = 0; I < HwCount; I++) {
    const UINT8  *F = Frame + HdrLen + I * MTP_TP_FINGER_STRIDE;
    if (MtpRdLeS16 (F + MTP_TP_FINGER_MAJOR_OFF) == 0) {
      continue;
    }
    if (ActiveCount == 0u) {
      PrimaryX = MtpRdLeS16 (F + MTP_TP_FINGER_X_OFF);
      PrimaryY = MtpRdLeS16 (F + MTP_TP_FINGER_Y_OFF);
    }
    ActiveCount++;
  }

  // Compute smooth relative cursor delta when primary finger is active
  if (ActiveCount >= 1u) {
    if (Tp->Active) {
      INT32  RawDx = (INT32)PrimaryX - (INT32)Tp->LastX;
      INT32  RawDy = (INT32)Tp->LastY - (INT32)PrimaryY;  // Invert Y: trackpad Y grows up
      if (RawDx > -TP_JUMP_GUARD_RAW && RawDx < TP_JUMP_GUARD_RAW &&
          RawDy > -TP_JUMP_GUARD_RAW && RawDy < TP_JUMP_GUARD_RAW) {
        Dx = TpScaleMotion (RawDx, &Tp->RemX);
        Dy = TpScaleMotion (RawDy, &Tp->RemY);
      } else {
        Tp->RemX = 0;
        Tp->RemY = 0;
      }
    } else {
      Tp->Active = TRUE;
      Tp->RemX   = 0;
      Tp->RemY   = 0;
    }
    Tp->LastX = PrimaryX;
    Tp->LastY = PrimaryY;
  } else {
    Tp->Active = FALSE;
    Tp->RemX   = 0;
    Tp->RemY   = 0;
  }

  // Tap-to-click detection (clean brief 1-finger tap without physical click)
  if (PhysDown) {
    Tp->TapCandidate = FALSE;
  } else if (ActiveCount == 1u) {
    if (Tp->PrevFingerCount == 0u) {
      Tp->TapCandidate = TRUE;
      Tp->TapStartMs   = NowMs;
      Tp->TapStartX    = PrimaryX;
      Tp->TapStartY    = PrimaryY;
    } else if (Tp->TapCandidate) {
      INT32  Dtx = (INT32)PrimaryX - (INT32)Tp->TapStartX;
      INT32  Dty = (INT32)PrimaryY - (INT32)Tp->TapStartY;
      if (NowMs - Tp->TapStartMs > TP_TAP_MAX_TIME_MS ||
          Dtx * Dtx + Dty * Dty > TP_TAP_MAX_DIST_RAW * TP_TAP_MAX_DIST_RAW) {
        Tp->TapCandidate = FALSE;
      }
    }
  } else if (ActiveCount == 0u) {
    if (Tp->TapCandidate && Tp->PrevFingerCount == 1u &&
        (NowMs - Tp->TapStartMs) <= TP_TAP_MAX_TIME_MS) {
      Events->TapPulse = TRUE;
    }
    Tp->TapCandidate = FALSE;
  } else {
    Tp->TapCandidate = FALSE;
  }

  Tp->PrevFingerCount = ActiveCount;
  Tp->PhysicalDown    = PhysDown;

  Events->HasPointerEvent = TRUE;
  Events->DeltaX         += Dx;
  Events->DeltaY         += Dy;
  Events->LeftDown        = PhysDown;
  return TRUE;
}

// ---------------------------------------------------------------------------
// Portable Apple FPWM Keyboard Backlight Cycle Formula (host tests; UEFI uses
// shared AppleSiliconPkg/Library/AuroraKblHwLib)
// ---------------------------------------------------------------------------
#ifdef AURORA_BIOS_HOST_TEST
VOID
AuroraKblComputeCycles (
  UINT32  Brightness,
  UINT32  *OnCycles,
  UINT32  *OffCycles
  )
{
  UINT64  DutyNs;
  UINT64  On;

  if (Brightness > 255u) {
    Brightness = 255u;
  }
  DutyNs = ((UINT64)AURORA_KBL_PERIOD_NS * (UINT64)Brightness) / 255ULL;
  On     = (AURORA_KBL_CLOCK_HZ * DutyNs) / 1000000000ULL;
  if (On > AURORA_KBL_TOTAL_CYCLES) {
    On = AURORA_KBL_TOTAL_CYCLES;
  }
  if (OnCycles != NULL) {
    *OnCycles = (UINT32)On;
  }
  if (OffCycles != NULL) {
    *OffCycles = (UINT32)(AURORA_KBL_TOTAL_CYCLES - On);
  }
}
#endif

// ---------------------------------------------------------------------------
// UEFI -> Windows AppleMtpHid.sys Preboot Handoff Builder & Validator
// ---------------------------------------------------------------------------
static UINT32
MtpCrc32Update (
  UINT32       Crc,
  const UINT8  *Data,
  UINTN        Len
  )
{
  UINTN   I;
  UINT32  Bit;

  for (I = 0; I < Len; I++) {
    Crc ^= (UINT32)Data[I];
    for (Bit = 0; Bit < 8u; Bit++) {
      if ((Crc & 1u) != 0u) {
        Crc = (Crc >> 1) ^ 0xEDB88320u;
      } else {
        Crc >>= 1;
      }
    }
  }
  return Crc;
}

static UINT32
MtpComputeHandoffCrc32 (
  const AURORA_MTP_PREBOOT_HANDOFF  *H
  )
{
  UINT32  Crc = 0xFFFFFFFFu;
  Crc = MtpCrc32Update (Crc, (const UINT8 *)H, 32u);
  Crc = MtpCrc32Update (Crc, H->InitStream, H->InitStreamLen);
  return ~Crc;
}

BOOLEAN
AuroraMtpBuildPrebootHandoff (
  const AURORA_MTP_CONTEXT    *Ctx,
  AURORA_MTP_PREBOOT_HANDOFF  *OutHandoff
  )
{
  UINT32  Flags = 0;

  if (Ctx == NULL || OutHandoff == NULL) {
    return FALSE;
  }
  if (Ctx->CapturedInitLen == 0u || Ctx->CapturedInitLen > AURORA_MTP_HANDOFF_MAX_INIT) {
    return FALSE;
  }

  if (Ctx->Stm.Ready) {
    Flags |= AURORA_MTP_HANDOFF_FLAG_STM_READY;
  }
  if (Ctx->Keyboard.Ready) {
    Flags |= AURORA_MTP_HANDOFF_FLAG_KB_READY;
  }
  if (Ctx->MultiTouch.Ready) {
    Flags |= AURORA_MTP_HANDOFF_FLAG_MT_READY;
  }

  MTP_ZERO (OutHandoff, sizeof (*OutHandoff));
  OutHandoff->Magic         = AURORA_MTP_HANDOFF_MAGIC;
  OutHandoff->Version       = AURORA_MTP_HANDOFF_VERSION;
  OutHandoff->Flags         = Flags;
  OutHandoff->InitStreamLen = Ctx->CapturedInitLen;
  MTP_COPY (OutHandoff->TxSeq, Ctx->TxSeq, sizeof (OutHandoff->TxSeq));
  MTP_COPY (OutHandoff->InitStream, Ctx->CapturedInit, Ctx->CapturedInitLen);
  OutHandoff->Reserved      = 0u;
  OutHandoff->Crc32         = MtpComputeHandoffCrc32 (OutHandoff);
  return TRUE;
}

BOOLEAN
AuroraMtpValidatePrebootHandoff (
  const AURORA_MTP_PREBOOT_HANDOFF  *Handoff
  )
{
  if (Handoff == NULL) {
    return FALSE;
  }
  if (Handoff->Magic != AURORA_MTP_HANDOFF_MAGIC ||
      Handoff->Version != AURORA_MTP_HANDOFF_VERSION) {
    return FALSE;
  }
  if (Handoff->InitStreamLen == 0u ||
      Handoff->InitStreamLen > AURORA_MTP_HANDOFF_MAX_INIT) {
    return FALSE;
  }
  return (Handoff->Crc32 == MtpComputeHandoffCrc32 (Handoff));
}

// ---------------------------------------------------------------------------
// J804 (M6 / T8152) Carrier I0 Input Mailbox ("M6IN") Portable HID Decoders
// ---------------------------------------------------------------------------
VOID
AuroraM6InDecodeKeyboardReport (
  AURORA_MTP_KB_STATE      *Kb,
  UINT8                    PrevBitmap[AURORA_M6IN_KBD_BITMAP_LEN],
  const UINT8              *Report,
  UINTN                    ReportLen,
  UINT32                   NowMs,
  AURORA_MTP_INPUT_EVENTS  *Events
  )
{
  UINT8    Modifiers;
  BOOLEAN  ShiftHeld;
  BOOLEAN  HeldStillPresent = FALSE;
  UINT32   Usage;

  if (Kb == NULL || PrevBitmap == NULL || Report == NULL || Events == NULL) {
    return;
  }
  if (ReportLen < AURORA_M6IN_LEN_KEYBOARD || Report[0] != AURORA_M6IN_RID_KEYBOARD) {
    return;
  }

  Modifiers = Report[1];
  ShiftHeld = ((Modifiers & 0x22u) != 0u);

  for (Usage = 0x04u; Usage < (AURORA_M6IN_KBD_BITMAP_LEN * 8u); Usage++) {
    UINTN    ByteIdx = Usage >> 3;
    UINT8    BitMask = (UINT8)(1u << (Usage & 7u));
    BOOLEAN  IsDown  = ((Report[2u + ByteIdx] & BitMask) != 0u);
    BOOLEAN  WasDown = ((PrevBitmap[ByteIdx] & BitMask) != 0u);

    if (!IsDown) {
      continue;
    }
    if ((UINT8)Usage == Kb->HeldKey) {
      HeldStillPresent = TRUE;
    }
    if (!WasDown) {
      AURORA_BIOS_KEY  Mapped = AuroraMtpHidUsageToKey ((UINT8)Usage, ShiftHeld);
      PushEventKey (Events, Mapped);
      if (IsUsageRepeatable ((UINT8)Usage)) {
        Kb->HeldKey       = (UINT8)Usage;
        Kb->HeldModifiers = Modifiers;
        Kb->HeldStartMs   = NowMs;
        Kb->LastRepeatMs  = NowMs;
        HeldStillPresent  = TRUE;
      }
    }
  }

  if (!HeldStillPresent) {
    Kb->HeldKey = 0;
  }
  MTP_COPY (PrevBitmap, Report + 2u, AURORA_M6IN_KBD_BITMAP_LEN);
}

BOOLEAN
AuroraM6InDecodeAbsPointerReport (
  const UINT8  *Report,
  UINTN        ReportLen,
  INT32        CanvasW,
  INT32        CanvasH,
  INT32        *OutX,
  INT32        *OutY,
  BOOLEAN      *OutLeftDown
  )
{
  UINT16  RawX;
  UINT16  RawY;

  if (Report == NULL || OutX == NULL || OutY == NULL || OutLeftDown == NULL) {
    return FALSE;
  }
  if (ReportLen < AURORA_M6IN_LEN_POINTER || Report[0] != AURORA_M6IN_RID_ABSOLUTE) {
    return FALSE;
  }
  if (CanvasW <= 0 || CanvasH <= 0) {
    return FALSE;
  }

  RawX = MtpRdLe16 (Report + 2u);
  RawY = MtpRdLe16 (Report + 4u);
  if (RawX > AURORA_M6IN_ABS_MAX) {
    RawX = AURORA_M6IN_ABS_MAX;
  }
  if (RawY > AURORA_M6IN_ABS_MAX) {
    RawY = AURORA_M6IN_ABS_MAX;
  }

  *OutX        = (INT32)(((UINT64)RawX * (UINT64)(CanvasW - 1)) / AURORA_M6IN_ABS_MAX);
  *OutY        = (INT32)(((UINT64)RawY * (UINT64)(CanvasH - 1)) / AURORA_M6IN_ABS_MAX);
  *OutLeftDown = ((Report[1] & 0x01u) != 0u);
  return TRUE;
}

BOOLEAN
AuroraM6InDecodeRelPointerReport (
  const UINT8              *Report,
  UINTN                    ReportLen,
  AURORA_MTP_INPUT_EVENTS  *Events
  )
{
  INT16  Dx;
  INT16  Dy;

  if (Report == NULL || Events == NULL) {
    return FALSE;
  }
  if (ReportLen < AURORA_M6IN_LEN_POINTER || Report[0] != AURORA_M6IN_RID_RELATIVE) {
    return FALSE;
  }

  Dx = MtpRdLeS16 (Report + 2u);
  Dy = MtpRdLeS16 (Report + 4u);
  Events->HasPointerEvent = TRUE;
  Events->DeltaX         += (INT32)Dx;
  Events->DeltaY         += (INT32)Dy;
  Events->LeftDown        = ((Report[1] & 0x01u) != 0u);
  return TRUE;
}

// ===========================================================================
// UEFI Hardware Driver Section (AArch64 Mu Runtime)
// ===========================================================================
#ifndef AURORA_BIOS_HOST_TEST

static UINT32
UefiNowMs (
  VOID
  )
{
  return (UINT32)(GetTimeInNanoSecond (GetPerformanceCounter ()) / 1000000ULL);
}

// ---------------------------------------------------------------------------
// BlockIo Byte-Level Reader Wrapper for AuroraNtfsReadFile
// ---------------------------------------------------------------------------
typedef struct {
  EFI_BLOCK_IO_PROTOCOL  *BlkIo;
  UINT32                 BlockSize;
  UINT8                  *BounceBuf;
  UINTN                  BounceCap;
} UEFI_BLKIO_READ_CTX;

static BOOLEAN
UefiBlkIoReadBytes (
  VOID    *Context,
  UINT64  ByteOffset,
  UINTN   Length,
  VOID    *OutBuffer
  )
{
  UEFI_BLKIO_READ_CTX  *C = (UEFI_BLKIO_READ_CTX *)Context;
  UINT32               Bs;
  UINTN                MaxChunkBlocks;
  UINT8                *Dst = (UINT8 *)OutBuffer;
  UINTN                Done = 0;

  if (C == NULL || C->BlkIo == NULL || C->BlockSize == 0u || Length == 0u) {
    return FALSE;
  }
  Bs = C->BlockSize;
  MaxChunkBlocks = (65536u / Bs);
  if (MaxChunkBlocks == 0u) {
    MaxChunkBlocks = 1u;
  }

  while (Done < Length) {
    UINT64      CurOff      = ByteOffset + (UINT64)Done;
    UINT64      StartLba    = CurOff / Bs;
    UINTN       InBlockOff  = (UINTN)(CurOff % Bs);
    UINTN       Rem         = Length - Done;
    UINTN       NeedBlocks  = (InBlockOff + Rem + Bs - 1u) / Bs;
    UINTN       TakeBlocks  = (NeedBlocks < MaxChunkBlocks) ? NeedBlocks : MaxChunkBlocks;
    UINTN       ReadBytes   = TakeBlocks * (UINTN)Bs;
    UINTN       AvailBytes  = ReadBytes - InBlockOff;
    UINTN       CopyBytes   = (Rem < AvailBytes) ? Rem : AvailBytes;
    EFI_STATUS  Status;

    if (StartLba + (UINT64)TakeBlocks - 1ULL > C->BlkIo->Media->LastBlock) {
      return FALSE;
    }

    if (ReadBytes > C->BounceCap) {
      if (C->BounceBuf != NULL) {
        FreePool (C->BounceBuf);
      }
      C->BounceBuf = AllocatePool (ReadBytes);
      if (C->BounceBuf == NULL) {
        C->BounceCap = 0;
        return FALSE;
      }
      C->BounceCap = ReadBytes;
    }

    Status = C->BlkIo->ReadBlocks (
                         C->BlkIo,
                         C->BlkIo->Media->MediaId,
                         StartLba,
                         ReadBytes,
                         C->BounceBuf
                         );
    if (EFI_ERROR (Status)) {
      return FALSE;
    }
    CopyMem (Dst + Done, C->BounceBuf + InBlockOff, CopyBytes);
    Done += CopyBytes;
  }
  return TRUE;
}

// Try loading trackpad firmware (HIDF) from FAT ESP first, then Windows NTFS partition!
static BOOLEAN
LoadTrackpadFirmwareContainer (
  OUT UINT8   *OutBuf,
  IN  UINTN   MaxBytes,
  OUT UINTN   *OutLen,
  OUT char    *SourceOut,
  IN  UINTN   SourceCap
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       I;

  *OutLen = 0;
  AsciiStrCpyS (SourceOut, SourceCap, "NONE");

  // 1. Check FAT ESP volumes (\EFI\Aurora\tpmtfw.bin)
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleFileSystemProtocolGuid,
                  NULL,
                  &Count,
                  &Handles
                  );
  if (!EFI_ERROR (Status) && Handles != NULL) {
    for (I = 0; I < Count; I++) {
      EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs   = NULL;
      EFI_FILE_PROTOCOL                *Root = NULL;
      EFI_FILE_PROTOCOL                *File = NULL;
      UINTN                            ReadSz;

      if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs)) || Fs == NULL) {
        continue;
      }
      if (EFI_ERROR (Fs->OpenVolume (Fs, &Root)) || Root == NULL) {
        continue;
      }
      if (!EFI_ERROR (Root->Open (Root, &File, L"\\EFI\\Aurora\\tpmtfw.bin", EFI_FILE_MODE_READ, 0)) && File != NULL) {
        ReadSz = MaxBytes;
        if (!EFI_ERROR (File->Read (File, &ReadSz, OutBuf)) &&
            ReadSz >= AURORA_MTP_FW_HDR_SIZE &&
            MtpRdLe32 (OutBuf) == AURORA_MTP_FW_MAGIC) {
          *OutLen = ReadSz;
          AsciiStrCpyS (SourceOut, SourceCap, "ESP");
          File->Close (File);
          Root->Close (Root);
          FreePool (Handles);
          return TRUE;
        }
        File->Close (File);
      }
      if (FixedPcdGet32 (PcdAppleSocIdentifier) == 0x6030u) {
        if (!EFI_ERROR (Root->Open (Root, &File, L"\\EFI\\Aurora\\tpmtfw-j514s.bin", EFI_FILE_MODE_READ, 0)) && File != NULL) {
          ReadSz = MaxBytes;
          if (!EFI_ERROR (File->Read (File, &ReadSz, OutBuf)) &&
              ReadSz >= AURORA_MTP_FW_HDR_SIZE &&
              MtpRdLe32 (OutBuf) == AURORA_MTP_FW_MAGIC) {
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
      if (!EFI_ERROR (Root->Open (Root, &File, L"\\EFI\\Aurora\\tpmtfw-j516c.bin", EFI_FILE_MODE_READ, 0)) && File != NULL) {
        ReadSz = MaxBytes;
        if (!EFI_ERROR (File->Read (File, &ReadSz, OutBuf)) &&
            ReadSz >= AURORA_MTP_FW_HDR_SIZE &&
            MtpRdLe32 (OutBuf) == AURORA_MTP_FW_MAGIC) {
          *OutLen = ReadSz;
          AsciiStrCpyS (SourceOut, SourceCap, "ESP");
          File->Close (File);
          Root->Close (Root);
          FreePool (Handles);
          return TRUE;
        }
        File->Close (File);
      }
      Root->Close (Root);
    }
    FreePool (Handles);
  }

  // 2. Scan logical BlockIo partitions for NTFS \Windows\System32\drivers\tpmtfw.bin
  Handles = NULL;
  Count   = 0;
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiBlockIoProtocolGuid,
                  NULL,
                  &Count,
                  &Handles
                  );
  DEBUG ((DEBUG_ERROR, "[AURORA MTP] Scanning %u BlockIo handles for NTFS tpmtfw.bin\r\n", (UINT32)Count));
  if (!EFI_ERROR (Status) && Handles != NULL) {
    UEFI_BLKIO_READ_CTX  RdCtx;
    ZeroMem (&RdCtx, sizeof (RdCtx));

    for (I = 0; I < Count; I++) {
      EFI_BLOCK_IO_PROTOCOL  *BlkIo = NULL;
      UINT64                 PartBytes;
      UINTN                  FoundLen = 0;
      UINT8                  BootSig[16];

      if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiBlockIoProtocolGuid, (VOID **)&BlkIo)) ||
          BlkIo == NULL || BlkIo->Media == NULL || !BlkIo->Media->MediaPresent) {
        continue;
      }
      if (!BlkIo->Media->LogicalPartition || BlkIo->Media->BlockSize == 0u || BlkIo->Media->BlockSize > 16384u) {
        continue;
      }
      PartBytes       = (BlkIo->Media->LastBlock + 1ULL) * (UINT64)BlkIo->Media->BlockSize;
      RdCtx.BlkIo     = BlkIo;
      RdCtx.BlockSize = BlkIo->Media->BlockSize;

      ZeroMem (BootSig, sizeof (BootSig));
      if (UefiBlkIoReadBytes (&RdCtx, 0ULL, sizeof (BootSig), BootSig) &&
          BootSig[3] == 'N' && BootSig[4] == 'T' && BootSig[5] == 'F' && BootSig[6] == 'S') {
        DEBUG ((
          DEBUG_ERROR,
          "[AURORA MTP] Found NTFS partition #%u (bs=%u size=%Lu MiB)\r\n",
          (UINT32)I,
          BlkIo->Media->BlockSize,
          PartBytes / (1024ULL * 1024ULL)
          ));
      }

      if (AuroraNtfsReadFile (
            UefiBlkIoReadBytes,
            &RdCtx,
            PartBytes,
            "Windows\\System32\\drivers\\tpmtfw.bin",
            OutBuf,
            MaxBytes,
            &FoundLen
            ) &&
          FoundLen >= AURORA_MTP_FW_HDR_SIZE &&
          MtpRdLe32 (OutBuf) == AURORA_MTP_FW_MAGIC) {
        *OutLen = FoundLen;
        AsciiStrCpyS (SourceOut, SourceCap, "NTFS");
        if (RdCtx.BounceBuf != NULL) {
          FreePool (RdCtx.BounceBuf);
        }
        FreePool (Handles);
        return TRUE;
      }

      // Fallback: auto-discover any HIDF *.bin trackpad firmware inside \Windows\System32\drivers
      {
        char  MatchedName[64];
        if (AuroraNtfsFindMagicBinInDir (
              UefiBlkIoReadBytes,
              &RdCtx,
              PartBytes,
              "Windows\\System32\\drivers",
              AURORA_MTP_FW_MAGIC,
              OutBuf,
              MaxBytes,
              &FoundLen,
              MatchedName,
              sizeof (MatchedName)
              )) {
          DEBUG ((DEBUG_ERROR, "[AURORA MTP] Auto-discovered HIDF firmware in drivers\\%a (%u bytes)\r\n",
                  MatchedName, (UINT32)FoundLen));
          *OutLen = FoundLen;
          AsciiStrCpyS (SourceOut, SourceCap, "NTFS");
          if (RdCtx.BounceBuf != NULL) {
            FreePool (RdCtx.BounceBuf);
          }
          FreePool (Handles);
          return TRUE;
        }
      }
    }

    if (RdCtx.BounceBuf != NULL) {
      FreePool (RdCtx.BounceBuf);
    }
    FreePool (Handles);
  }

  return FALSE;
}

// ---------------------------------------------------------------------------
// DockChannel MMIO TX / RX Helpers
// ---------------------------------------------------------------------------
static BOOLEAN
MtpTxPacket (
  IN AURORA_MTP_CONTEXT  *Ctx,
  IN const UINT8         *Packet,
  IN UINTN               Length
  )
{
  UINT32  Wait;
  UINTN   Off = 0;

  if (Length == 0u || Length > AURORA_DC_FIFO_SIZE) {
    return FALSE;
  }

  // Wait briefly for TX FIFO space
  for (Wait = 0; Wait < 200u; Wait++) {
    UINT32  FreeBytes = MmioRead32 ((UINTN)(Ctx->DataBase + AURORA_DC_DATA_TX_FREE));
    if (FreeBytes >= (UINT32)Length) {
      break;
    }
    MicroSecondDelay (500);
  }
  if (MmioRead32 ((UINTN)(Ctx->DataBase + AURORA_DC_DATA_TX_FREE)) < (UINT32)Length) {
    return FALSE;
  }

  while (Length - Off >= 4u) {
    MmioWrite32 ((UINTN)(Ctx->DataBase + AURORA_DC_DATA_TX32), MtpRdLe32 (Packet + Off));
    Off += 4u;
  }
  while (Off < Length) {
    MmioWrite32 ((UINTN)(Ctx->DataBase + AURORA_DC_DATA_TX8), (UINT32)Packet[Off]);
    Off++;
  }
  return TRUE;
}

static VOID
HandleInitPacket (
  IN OUT AURORA_MTP_CONTEXT     *Ctx,
  IN     const AURORA_MTP_PACKET *Pkt
  )
{
  const UINT8               *P = Pkt->Payload;
  UINT8                     Iface;
  UINTN                     NameLen = 0;
  BOOLEAN                   MorePackets;
  AURORA_MTP_ENDPOINT_INFO  *Ep = NULL;
  UINTN                     Off;
  UINTN                     Rem;

  if (Pkt->PayloadLength < 22u || P[0] != AURORA_MTP_EVENT_INIT || P[1] != 1u || P[2] != 0u) {
    return;
  }
  Iface = P[3];
  if (Iface == AURORA_MTP_IFACE_COMM || Iface >= AURORA_DC_MAX_IFACE) {
    return;
  }
  while (NameLen < 16u && P[4u + NameLen] != 0u) {
    NameLen++;
  }
  MorePackets = (P[20] != 0u);

  if (MtpStrEq (P + 4u, NameLen, "stm")) {
    Ep = &Ctx->Stm;
  } else if (MtpStrEq (P + 4u, NameLen, "keyboard")) {
    Ep = &Ctx->Keyboard;
  } else if (MtpStrEq (P + 4u, NameLen, "multi-touch")) {
    Ep = &Ctx->MultiTouch;
  } else {
    return;
  }

  if (!Ep->Present) {
    Ep->Present   = TRUE;
    Ep->Interface = Iface;
  }

  // Parse TLV init blocks starting at offset 22
  Off = 22u;
  Rem = Pkt->PayloadLength - 22u;
  while (Rem >= 4u) {
    UINT16  BlkType = MtpRdLe16 (P + Off);
    UINT16  BlkLen  = MtpRdLe16 (P + Off + 2u);
    if ((UINTN)BlkLen > Rem - 4u) {
      break;
    }
    if (BlkType == 0u && BlkLen > 0u) {  // HID Descriptor
      BOOLEAN  UsesIds = FALSE;
      if (AuroraMtpHidUsesReportIds (P + Off + 4u, BlkLen, &UsesIds)) {
        Ep->UsesReportIds = UsesIds;
      }
      Ep->DescLength = BlkLen;
    } else if (BlkType == 1u) {          // GPIO request (not present on J813)
      Ep->HasGpio = TRUE;
    } else if (BlkType == 2u) {          // Terminator
      break;
    }
    Off += 4u + (UINTN)BlkLen;
    Rem -= 4u + (UINTN)BlkLen;
  }

  if (!MorePackets) {
    Ep->InitComplete = TRUE;
    DEBUG ((
      DEBUG_ERROR,
      "[AURORA MTP] INIT iface=%u name=%.*a desc=%u reportIds=%u gpio=%u\r\n",
      Iface,
      (INT32)NameLen,
      (const char *)(P + 4u),
      Ep->DescLength,
      Ep->UsesReportIds ? 1u : 0u,
      Ep->HasGpio ? 1u : 0u
      ));
  }
}

static VOID
HandleDecodedPacket (
  IN OUT AURORA_MTP_CONTEXT        *Ctx,
  IN     const AURORA_MTP_PACKET   *Pkt,
  IN     UINT32                    NowMs,
  IN OUT AURORA_MTP_INPUT_EVENTS   *Events  OPTIONAL
  )
{
  Ctx->PacketsRx++;

  // Command ACK channel (0x11)
  if (Pkt->Channel == AURORA_DC_CHANNEL_CMD) {
    if (Ctx->AckWaiting &&
        Pkt->Interface == Ctx->AckExpectedIface &&
        Pkt->Sequence == Ctx->AckExpectedSeq &&
        Pkt->PayloadLength >= 1u &&
        Pkt->Payload[0] == Ctx->AckExpectedCmd) {
      UINT32  CopyLen = (Pkt->PayloadLength > sizeof (Ctx->AckRespData))
                          ? (UINT32)sizeof (Ctx->AckRespData)
                          : (UINT32)Pkt->PayloadLength;
      Ctx->AckReceived   = TRUE;
      Ctx->AckReturnCode = Pkt->ReturnCode;
      Ctx->AckRespLen    = Pkt->PayloadLength;
      if (CopyLen > 0u) {
        MTP_COPY (Ctx->AckRespData, Pkt->Payload, CopyLen);
      }
    }
    return;
  }

  // Control event on COMM interface (0x12, iface 0)
  if (Pkt->Interface == AURORA_MTP_IFACE_COMM) {
    if (Pkt->PayloadLength >= 1u) {
      if (Pkt->Payload[0] == AURORA_MTP_EVENT_INIT) {
        // Capture verbatim raw DockChannel INIT packet for Windows AppleMtpHid handoff
        if (Ctx->Stream.Length > 0u &&
            Ctx->Stream.Length <= sizeof (Ctx->CapturedInit) - Ctx->CapturedInitLen) {
          MTP_COPY (
            Ctx->CapturedInit + Ctx->CapturedInitLen,
            Ctx->Stream.Buffer,
            Ctx->Stream.Length
            );
          Ctx->CapturedInitLen += Ctx->Stream.Length;
        }
        HandleInitPacket (Ctx, Pkt);
      } else if (Pkt->Payload[0] == AURORA_MTP_EVENT_READY && Pkt->PayloadLength >= 4u) {
        UINT8  ReadyIface = Pkt->Payload[1];
        DEBUG ((DEBUG_ERROR, "[AURORA MTP] EVENT_READY iface=%u\r\n", ReadyIface));
        if (Ctx->Stm.Present && Ctx->Stm.Interface == ReadyIface) {
          Ctx->Stm.Ready = TRUE;
        }
        if (Ctx->Keyboard.Present && Ctx->Keyboard.Interface == ReadyIface) {
          Ctx->Keyboard.Ready = TRUE;
        }
        if (Ctx->MultiTouch.Present && Ctx->MultiTouch.Interface == ReadyIface) {
          Ctx->MultiTouch.Ready = TRUE;
        }
      }
    }
    return;
  }

  // Live HID Input Reports (0x12, iface != 0)
  if (Pkt->ReportType == 0u && Pkt->RequestType == 0u && Pkt->PayloadLength > 0u) {
    if (Ctx->Keyboard.Present && Pkt->Interface == Ctx->Keyboard.Interface) {
      Ctx->KbReports++;
      if (Ctx->KbReports <= 2u) {
        DEBUG ((
          DEBUG_ERROR,
          "[AURORA MTP] KB report #%u len=%u b0=0x%02x b1=0x%02x b3=0x%02x\r\n",
          Ctx->KbReports,
          Pkt->PayloadLength,
          Pkt->Payload[0],
          Pkt->PayloadLength > 1u ? Pkt->Payload[1] : 0u,
          Pkt->PayloadLength > 3u ? Pkt->Payload[3] : 0u
          ));
      }
      if (Events != NULL) {
        AuroraMtpDecodeKeyboardReport (
          &Ctx->KbState,
          Pkt->Payload,
          Pkt->PayloadLength,
          Ctx->Keyboard.UsesReportIds,
          NowMs,
          Events
          );
      }
    } else if (Ctx->MultiTouch.Present && Pkt->Interface == Ctx->MultiTouch.Interface) {
      BOOLEAN  Decoded = FALSE;
      INT32    PrevDx  = (Events != NULL) ? Events->DeltaX : 0;
      INT32    PrevDy  = (Events != NULL) ? Events->DeltaY : 0;

      Ctx->TpReports++;
      if (Events != NULL) {
        Decoded = AuroraMtpDecodeTrackpadReport (
                    &Ctx->TpState,
                    Pkt->Payload,
                    Pkt->PayloadLength,
                    NowMs,
                    Events
                    );
      }
      // Log initial status reports + first 10 non-heartbeat touch/button frames
      if (Ctx->TpReports <= 2u ||
          (Pkt->Payload[0] != 0x60u && Pkt->Payload[0] != 0x52u && Ctx->TpTouchLogs < 10u)) {
        UINTN  OffShift = (Pkt->PayloadLength >= 39u && ((Pkt->PayloadLength - 39u) % 30u) == 0u) ? 1u : 0u;
        if (Pkt->Payload[0] != 0x60u && Pkt->Payload[0] != 0x52u) {
          Ctx->TpTouchLogs++;
        }
        DEBUG ((
          DEBUG_ERROR,
          "[AURORA MTP] TP rpt #%u len=%u hdr=%02x %02x %02x %02x cnt=%u btn=%u dec=%u d=(%d,%d)\r\n",
          Ctx->TpReports,
          Pkt->PayloadLength,
          Pkt->Payload[0],
          (Pkt->PayloadLength > 1u) ? Pkt->Payload[1] : 0u,
          (Pkt->PayloadLength > 2u) ? Pkt->Payload[2] : 0u,
          (Pkt->PayloadLength > 3u) ? Pkt->Payload[3] : 0u,
          (Pkt->PayloadLength > 22u + OffShift) ? Pkt->Payload[22u + OffShift] : 0u,
          (Pkt->PayloadLength > 23u + OffShift) ? Pkt->Payload[23u + OffShift] : 0u,
          Decoded ? 1u : 0u,
          (Events != NULL) ? (Events->DeltaX - PrevDx) : 0,
          (Events != NULL) ? (Events->DeltaY - PrevDy) : 0
          ));
      }
    }
  }
}

static VOID
MtpDrainRx (
  IN OUT AURORA_MTP_CONTEXT        *Ctx,
  IN     UINT32                    NowMs,
  IN OUT AURORA_MTP_INPUT_EVENTS   *Events  OPTIONAL
  )
{
  UINT32  Avail;
  UINT32  Budget;
  UINT32  Pass;

  // Drain up to 8 FIFO bursts per poll so rapid 125Hz touch bursts never queue up
  for (Pass = 0; Pass < 8u; Pass++) {
    Avail = MmioRead32 ((UINTN)(Ctx->DataBase + AURORA_DC_DATA_RX_COUNT));
    if (Avail == 0u) {
      break;
    }
    Budget = (Avail < AURORA_DC_FIFO_SIZE) ? Avail : AURORA_DC_FIFO_SIZE;

    while (Budget >= 4u) {
      UINT32             Val = MmioRead32 ((UINTN)(Ctx->DataBase + AURORA_DC_DATA_RX32));
      UINT32             B;
      AURORA_MTP_PACKET  Pkt;
      BOOLEAN            Ready = FALSE;

      for (B = 0; B < 4u; B++) {
        UINT8  Byte = (UINT8)((Val >> (B * 8u)) & 0xFFu);
        if (!AuroraMtpStreamPushByte (&Ctx->Stream, Byte, &Pkt, &Ready)) {
          Ctx->FramingErrors++;
        } else if (Ready) {
          HandleDecodedPacket (Ctx, &Pkt, NowMs, Events);
          AuroraMtpStreamConsume (&Ctx->Stream);
        }
      }
      Budget -= 4u;
    }
    while (Budget > 0u) {
      UINT32             Val  = MmioRead32 ((UINTN)(Ctx->DataBase + AURORA_DC_DATA_RX8));
      UINT8              Byte = (UINT8)((Val >> 8) & 0xFFu);
      AURORA_MTP_PACKET  Pkt;
      BOOLEAN            Ready = FALSE;

      if (!AuroraMtpStreamPushByte (&Ctx->Stream, Byte, &Pkt, &Ready)) {
        Ctx->FramingErrors++;
      } else if (Ready) {
        HandleDecodedPacket (Ctx, &Pkt, NowMs, Events);
        AuroraMtpStreamConsume (&Ctx->Stream);
      }
      Budget--;
    }
  }
}

static BOOLEAN
MtpSendCommCmdAndWaitAck (
  IN OUT AURORA_MTP_CONTEXT  *Ctx,
  IN     const UINT8         *CmdPayload,
  IN     UINTN               CmdLen,
  IN     UINT32              TimeoutMs
  )
{
  UINT8   PktBuf[128];
  UINTN   PktLen = 0;
  UINT8   Seq    = Ctx->TxSeq[AURORA_MTP_IFACE_COMM]++;
  UINT32  StartMs;

  if (!AuroraMtpBuildCommandPacket (
         Seq,
         AURORA_MTP_IFACE_COMM,
         2u,  // Feature report
         0u,  // Set report
         CmdPayload,
         CmdLen,
         PktBuf,
         sizeof (PktBuf),
         &PktLen
         )) {
    return FALSE;
  }

  Ctx->AckWaiting       = TRUE;
  Ctx->AckExpectedIface = AURORA_MTP_IFACE_COMM;
  Ctx->AckExpectedSeq   = Seq;
  Ctx->AckExpectedCmd   = CmdPayload[0];
  Ctx->AckReceived      = FALSE;
  Ctx->AckReturnCode    = 0xFFFFFFFFu;
  Ctx->AckRespLen       = 0;

  if (!MtpTxPacket (Ctx, PktBuf, PktLen)) {
    Ctx->AckWaiting = FALSE;
    return FALSE;
  }

  StartMs = UefiNowMs ();
  while ((UefiNowMs () - StartMs) < TimeoutMs) {
    MtpDrainRx (Ctx, UefiNowMs (), NULL);
    if (Ctx->AckReceived) {
      Ctx->AckWaiting = FALSE;
      return (Ctx->AckReturnCode == 0u);
    }
    MicroSecondDelay (1000);
  }
  Ctx->AckWaiting = FALSE;
  return FALSE;
}

static BOOLEAN
MtpSendEnableInterface (
  IN OUT AURORA_MTP_CONTEXT  *Ctx,
  IN     UINT8               TargetIface
  )
{
  UINT8  Cmd[2];
  Cmd[0] = AURORA_MTP_CMD_ENABLE;
  Cmd[1] = TargetIface;
  return MtpSendCommCmdAndWaitAck (Ctx, Cmd, sizeof (Cmd), 800u);
}

static BOOLEAN
MtpSendFirmwareCmd (
  IN OUT AURORA_MTP_CONTEXT  *Ctx,
  IN     UINT8               TargetIface,
  IN     UINT64              Dva,
  IN     UINT32              Size
  )
{
  UINT8  Cmd[16];
  Cmd[0] = AURORA_MTP_CMD_SEND_FW;
  Cmd[1] = 2u;
  Cmd[2] = 0u;
  Cmd[3] = TargetIface;
  MtpWrLe64 (Cmd + 4u, Dva);
  MtpWrLe32 (Cmd + 12u, Size);
  return MtpSendCommCmdAndWaitAck (Ctx, Cmd, sizeof (Cmd), 1200u);
}

static BOOLEAN
MtpSendResetInterface (
  IN OUT AURORA_MTP_CONTEXT  *Ctx,
  IN     UINT8               TargetIface,
  IN     UINT8               State,
  IN     UINT8               Method,
  IN     UINT8               Phase
  )
{
  UINT8  Cmd[9];
  Cmd[0] = AURORA_MTP_CMD_RESET;
  Cmd[1] = Method;
  Cmd[2] = TargetIface;
  Cmd[3] = State;
  if (Method == AURORA_MTP_POWER_DIRECT) {
    return MtpSendCommCmdAndWaitAck (Ctx, Cmd, 4u, 800u);
  }
  Cmd[4] = Phase;
  MtpWrLe32 (Cmd + 5u, 0u);
  return MtpSendCommCmdAndWaitAck (Ctx, Cmd, 9u, 800u);
}

static BOOLEAN
MtpQuerySensorDimensions (
  IN OUT AURORA_MTP_CONTEXT  *Ctx,
  IN     UINT8               TargetIface
  )
{
  UINT8   PktBuf[64];
  UINTN   PktLen   = 0;
  UINT8   ReportId = 0xD9u;
  UINT8   Seq      = Ctx->TxSeq[TargetIface]++;
  UINT32  StartMs;

  if (!AuroraMtpBuildCommandPacket (
         Seq,
         TargetIface,
         2u,  // Feature report
         1u,  // Get report
         &ReportId,
         1u,
         PktBuf,
         sizeof (PktBuf),
         &PktLen
         )) {
    return FALSE;
  }

  Ctx->AckWaiting       = TRUE;
  Ctx->AckExpectedIface = TargetIface;
  Ctx->AckExpectedSeq   = Seq;
  Ctx->AckExpectedCmd   = ReportId;
  Ctx->AckReceived      = FALSE;
  Ctx->AckReturnCode    = 0xFFFFFFFFu;
  Ctx->AckRespLen       = 0;

  if (!MtpTxPacket (Ctx, PktBuf, PktLen)) {
    Ctx->AckWaiting = FALSE;
    return FALSE;
  }

  StartMs = UefiNowMs ();
  while ((UefiNowMs () - StartMs) < 350u) {
    MtpDrainRx (Ctx, UefiNowMs (), NULL);
    if (Ctx->AckReceived) {
      Ctx->AckWaiting = FALSE;
      return (Ctx->AckReturnCode == 0u);
    }
    MicroSecondDelay (1000);
  }
  Ctx->AckWaiting = FALSE;
  return FALSE;
}

// ---------------------------------------------------------------------------
// J804 (M6 / T8152) Carrier I0 Input Mailbox ("M6IN") UEFI Hardware Path
// ---------------------------------------------------------------------------
static UINT64
MtpRdLe64 (
  const UINT8  *P
  )
{
  return (UINT64)MtpRdLe32 (P) | ((UINT64)MtpRdLe32 (P + 4u) << 32);
}

static BOOLEAN
M6InValidateHandshake (
  OUT UINT64  *OutBase,
  OUT UINT32  *OutSize,
  OUT UINT32  *OutFeatures
  )
{
  dt_node_t    *Chosen;
  CONST UINT8  *Prop;
  UINTN        PropLen = 0;
  UINT64       Base;
  UINT32       Size;
  UINT32       Gsiv;
  UINT32       Features;
  UINT32       Version;

  if (!AuroraIsCarrierHosted (NULL)) {
    return FALSE;
  }

  Chosen = dt_get ("/chosen");
  if (Chosen == NULL) {
    return FALSE;
  }

  Prop = (CONST UINT8 *)dt_node_prop (Chosen, AURORA_M6IN_ADT_PROP, &PropLen);
  if (Prop == NULL || PropLen != AURORA_M6IN_ADT_PROP_SIZE) {
    return FALSE;
  }

  Base     = MtpRdLe64 (Prop + 0x00u);
  Size     = MtpRdLe32 (Prop + 0x08u);
  Gsiv     = MtpRdLe32 (Prop + 0x0Cu);
  Features = MtpRdLe32 (Prop + 0x10u);
  Version  = MtpRdLe32 (Prop + 0x14u);

  if (Base != AURORA_M6IN_BASE || Size != AURORA_M6IN_SIZE ||
      Gsiv != AURORA_M6IN_GSIV || Version != AURORA_M6IN_VERSION_MAJOR) {
    return FALSE;
  }
  if ((Features & AURORA_M6IN_FEAT_REPORTS) != AURORA_M6IN_FEAT_REPORTS) {
    return FALSE;
  }
  if ((Features & ~(AURORA_M6IN_FEAT_REPORTS | AURORA_M6IN_FEAT_OPTIONAL | AURORA_M6IN_FEAT_SOURCES)) != 0u) {
    return FALSE;
  }
  if ((Features & AURORA_M6IN_FEAT_SOURCES) == 0u) {
    return FALSE;
  }

  *OutBase     = Base;
  *OutSize     = Size;
  *OutFeatures = Features;
  return TRUE;
}

static BOOLEAN
M6InMapPage (
  IN UINT64  Base,
  IN UINT32  Size
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Desc;
  EFI_STATUS                       Status;

  if (gDS == NULL) {
    return FALSE;
  }

  Status = gDS->GetMemorySpaceDescriptor (Base, &Desc);
  if (EFI_ERROR (Status)) {
    return FALSE;
  }

  if (Desc.GcdMemoryType == EfiGcdMemoryTypeNonExistent) {
    Status = gDS->AddMemorySpace (
                    EfiGcdMemoryTypeMemoryMappedIo,
                    Base,
                    Size,
                    EFI_MEMORY_UC
                    );
  } else if ((Desc.GcdMemoryType != EfiGcdMemoryTypeMemoryMappedIo) ||
             (Desc.BaseAddress > Base) ||
             (Desc.BaseAddress + Desc.Length < Base + Size)) {
    return FALSE;
  }

  if (!EFI_ERROR (Status)) {
    Status = gDS->SetMemorySpaceAttributes (Base, Size, EFI_MEMORY_UC);
  }
  return !EFI_ERROR (Status);
}

static BOOLEAN
M6InHwInit (
  OUT AURORA_MTP_CONTEXT  *Ctx
  )
{
  UINT64  Base = 0;
  UINT32  Size = 0;
  UINT32  HsFeatures = 0;
  UINT32  Id;
  UINT32  Ver;
  UINT32  Feat;
  UINT32  Drain;

  if (!M6InValidateHandshake (&Base, &Size, &HsFeatures)) {
    return FALSE;
  }

  if (!M6InMapPage (Base, Size)) {
    DEBUG ((DEBUG_ERROR, "[AURORA M6IN] Failed to map I0 input mailbox 0x%Lx\r\n", Base));
    return FALSE;
  }

  Id  = MmioRead32 ((UINTN)(Base + AURORA_M6IN_REG_ID));
  Ver = MmioRead32 ((UINTN)(Base + AURORA_M6IN_REG_VERSION));
  if (Id != AURORA_M6IN_ID_VALUE || (Ver >> 16) != AURORA_M6IN_VERSION_MAJOR) {
    DEBUG ((DEBUG_ERROR, "[AURORA M6IN] Unexpected mailbox ID=0x%08x ver=0x%08x\r\n", Id, Ver));
    return FALSE;
  }

  Feat = MmioRead32 ((UINTN)(Base + AURORA_M6IN_REG_FEATURES));
  if (Feat == 0u) {
    Feat = HsFeatures;
  }

  // Enable polled mode only (NO IRQ_EN so GIC SPI 991 stays quiet during UEFI)
  MmioWrite32 ((UINTN)(Base + AURORA_M6IN_REG_CTRL), AURORA_M6IN_CTRL_ENABLE | AURORA_M6IN_CTRL_RESET);

  // Drain initial latched state reports so held hotkey from BDS isn't replayed
  for (Drain = 0; Drain < 32u; Drain++) {
    UINT32  St = MmioRead32 ((UINTN)(Base + AURORA_M6IN_REG_STATUS));
    UINT32  Rl;
    UINT8   Len;
    UINT8   Rid;
    UINT8   Buf[64];
    UINT32  W;
    if ((St & AURORA_M6IN_STATUS_PENDING) == 0u) {
      break;
    }
    Rl  = MmioRead32 ((UINTN)(Base + AURORA_M6IN_REG_REPORT_LEN));
    Len = (UINT8)(Rl & 0xFFu);
    Rid = (UINT8)((Rl >> 8) & 0xFFu);
    if (Len > 0u && Len <= sizeof (Buf)) {
      UINT32  Words = ((UINT32)Len + 3u) / 4u;
      for (W = 0; W < Words; W++) {
        MtpWrLe32 (Buf + W * 4u, MmioRead32 ((UINTN)(Base + AURORA_M6IN_REG_REPORT + W * 4u)));
      }
      if (Rid == AURORA_M6IN_RID_KEYBOARD && Len >= AURORA_M6IN_LEN_KEYBOARD) {
        MTP_COPY (Ctx->PrevM6InBitmap, Buf + 2u, AURORA_M6IN_KBD_BITMAP_LEN);
      }
    }
    MmioWrite32 ((UINTN)(Base + AURORA_M6IN_REG_POP), 1u);
  }

  Ctx->UseCarrierMailbox   = TRUE;
  Ctx->MailboxBase         = Base;
  Ctx->MailboxFeatures     = Feat;
  Ctx->Available           = TRUE;
  Ctx->Initialized         = TRUE;
  Ctx->Keyboard.Present    = TRUE;
  Ctx->Keyboard.Enabled    = TRUE;
  Ctx->Keyboard.Ready      = TRUE;
  Ctx->MultiTouch.Present  = TRUE;
  Ctx->MultiTouch.Enabled  = ((Feat & (AURORA_M6IN_FEAT_SRC_HOST | AURORA_M6IN_FEAT_SRC_TP)) != 0u);
  Ctx->MultiTouch.Ready    = Ctx->MultiTouch.Enabled;
  Ctx->FwLoaded            = ((Feat & AURORA_M6IN_FEAT_SRC_TP) != 0u);
  if ((Feat & (AURORA_M6IN_FEAT_SRC_KBD | AURORA_M6IN_FEAT_SRC_TP)) != 0u) {
    AsciiStrCpyS (Ctx->FwSource, sizeof (Ctx->FwSource), "M6IN-MTP");
  } else {
    AsciiStrCpyS (Ctx->FwSource, sizeof (Ctx->FwSource), "M6IN-HOST");
  }

  DEBUG ((
    DEBUG_ERROR,
    "[AURORA M6IN] Carrier I0 input mailbox LIVE at 0x%Lx features=0x%08x (%a)\r\n",
    Base,
    Feat,
    Ctx->FwSource
    ));
  return TRUE;
}

static VOID
M6InHwPoll (
  IN OUT AURORA_MTP_CONTEXT  *Ctx,
  IN     UINT32              NowMs,
  IN OUT AURORA_BIOS_STATE   *BiosState
  )
{
  AURORA_MTP_INPUT_EVENTS  Events;
  UINT32                   Iter;
  UINT32                   I;

  ZeroMem (&Events, sizeof (Events));

  for (Iter = 0; Iter < 64u; Iter++) {
    UINT32  St = MmioRead32 ((UINTN)(Ctx->MailboxBase + AURORA_M6IN_REG_STATUS));
    UINT32  Rl;
    UINT8   Len;
    UINT8   Rid;
    UINT8   Buf[64];
    UINT32  Words;
    UINT32  W;

    if ((St & AURORA_M6IN_STATUS_PENDING) == 0u) {
      break;
    }

    Rl  = MmioRead32 ((UINTN)(Ctx->MailboxBase + AURORA_M6IN_REG_REPORT_LEN));
    Len = (UINT8)(Rl & 0xFFu);
    Rid = (UINT8)((Rl >> 8) & 0xFFu);

    if (Len > 0u && Len <= sizeof (Buf)) {
      Words = ((UINT32)Len + 3u) / 4u;
      for (W = 0; W < Words; W++) {
        MtpWrLe32 (
          Buf + W * 4u,
          MmioRead32 ((UINTN)(Ctx->MailboxBase + AURORA_M6IN_REG_REPORT + W * 4u))
          );
      }
    }

    MmioWrite32 ((UINTN)(Ctx->MailboxBase + AURORA_M6IN_REG_POP), 1u);
    Ctx->PacketsRx++;

    if (Rid == AURORA_M6IN_RID_KEYBOARD && Len >= AURORA_M6IN_LEN_KEYBOARD) {
      Ctx->KbReports++;
      AuroraM6InDecodeKeyboardReport (
        &Ctx->KbState,
        Ctx->PrevM6InBitmap,
        Buf,
        Len,
        NowMs,
        &Events
        );
    } else if (Rid == AURORA_M6IN_RID_ABSOLUTE && Len >= AURORA_M6IN_LEN_POINTER) {
      INT32    Ax = 0;
      INT32    Ay = 0;
      BOOLEAN  Down = FALSE;
      Ctx->TpReports++;
      if (AuroraM6InDecodeAbsPointerReport (
            Buf,
            Len,
            BiosState->Width,
            BiosState->Height,
            &Ax,
            &Ay,
            &Down
            )) {
        AuroraBiosHandleMouseMove (BiosState, Ax, Ay, Down);
      }
    } else if (Rid == AURORA_M6IN_RID_RELATIVE && Len >= AURORA_M6IN_LEN_POINTER) {
      Ctx->TpReports++;
      AuroraM6InDecodeRelPointerReport (Buf, Len, &Events);
    }
  }

  AuroraMtpTickKeyboardRepeat (&Ctx->KbState, NowMs, &Events);

  for (I = 0; I < Events.KeyCount; I++) {
    AuroraBiosHandleKey (BiosState, (AURORA_BIOS_KEY)Events.Keys[I]);
  }
  if (Events.HasPointerEvent) {
    if (Events.DeltaX != 0 || Events.DeltaY != 0 ||
        Events.LeftDown != BiosState->MouseLeftDown) {
      AuroraBiosHandleMouseDelta (BiosState, Events.DeltaX, Events.DeltaY, Events.LeftDown);
    }
  }

  BiosState->Info.MtpActive    = Ctx->Available;
  BiosState->Info.MtpKbReady   = Ctx->Keyboard.Ready;
  BiosState->Info.MtpTpReady   = (Ctx->MultiTouch.Ready || Ctx->TpReports > 0u);
  BiosState->Info.MtpFwLoaded  = Ctx->FwLoaded;
  BiosState->Info.MtpPacketsRx = Ctx->PacketsRx;
  BiosState->Info.MtpKbReports = Ctx->KbReports;
  BiosState->Info.MtpTpReports = Ctx->TpReports;
}

static VOID
MtpConsoleControlSuspend (
  VOID
  )
{
  APPLE_MTP_CONSOLE_CONTROL_PROTOCOL  *Ctrl = NULL;

  if (!EFI_ERROR (gBS->LocateProtocol (&gAppleMtpConsoleControlProtocolGuid, NULL, (VOID **)&Ctrl)) &&
      Ctrl != NULL && Ctrl->Suspend != NULL) {
    (VOID)Ctrl->Suspend (Ctrl);
  }
}

static VOID
MtpConsoleControlResume (
  VOID
  )
{
  APPLE_MTP_CONSOLE_CONTROL_PROTOCOL  *Ctrl = NULL;

  if (!EFI_ERROR (gBS->LocateProtocol (&gAppleMtpConsoleControlProtocolGuid, NULL, (VOID **)&Ctrl)) &&
      Ctrl != NULL && Ctrl->Resume != NULL) {
    (VOID)Ctrl->Resume (Ctrl);
  }
}

static BOOLEAN
MtpTryAdoptPrebootHandoff (
  IN OUT AURORA_MTP_CONTEXT  *Ctx
  )
{
  AURORA_MTP_PREBOOT_HANDOFF  *Src;
  AURORA_MTP_PREBOOT_HANDOFF  *Copy;
  UINT32                      Idx;
  BOOLEAN                     Adopted = FALSE;

  if (Ctx == NULL || Ctx->StagingVa == 0ULL ||
      Ctx->StagingSize < AURORA_MTP_HANDOFF_OFFSET + sizeof (AURORA_MTP_PREBOOT_HANDOFF)) {
    return FALSE;
  }

  Src  = (AURORA_MTP_PREBOOT_HANDOFF *)(UINTN)(Ctx->StagingVa + AURORA_MTP_HANDOFF_OFFSET);
  Copy = AllocatePool (sizeof (*Copy));
  if (Copy == NULL) {
    return FALSE;
  }

  InvalidateDataCacheRange ((VOID *)Src, sizeof (*Src));
  CopyMem (Copy, Src, sizeof (*Copy));
  if (AuroraMtpValidatePrebootHandoff (Copy)) {
    MTP_COPY (Ctx->TxSeq, Copy->TxSeq, sizeof (Ctx->TxSeq));
    AuroraMtpStreamConsume (&Ctx->Stream);
    for (Idx = 0u; Idx < Copy->InitStreamLen; Idx++) {
      AURORA_MTP_PACKET  Pkt;
      BOOLEAN            Ready = FALSE;
      if (AuroraMtpStreamPushByte (&Ctx->Stream, Copy->InitStream[Idx], &Pkt, &Ready) && Ready) {
        HandleDecodedPacket (Ctx, &Pkt, 0u, NULL);
        AuroraMtpStreamConsume (&Ctx->Stream);
      }
    }
    AuroraMtpStreamConsume (&Ctx->Stream);

    if (Ctx->Stm.Present && (Copy->Flags & AURORA_MTP_HANDOFF_FLAG_STM_READY) != 0u) {
      Ctx->Stm.Enabled = TRUE;
      Ctx->Stm.Ready   = TRUE;
    }
    if (Ctx->Keyboard.Present && (Copy->Flags & AURORA_MTP_HANDOFF_FLAG_KB_READY) != 0u) {
      Ctx->Keyboard.Enabled = TRUE;
      Ctx->Keyboard.Ready   = TRUE;
    }
    if (Ctx->MultiTouch.Present && (Copy->Flags & AURORA_MTP_HANDOFF_FLAG_MT_READY) != 0u) {
      Ctx->MultiTouch.Enabled = TRUE;
      Ctx->MultiTouch.Ready   = TRUE;
    }

    Adopted = (Ctx->Stm.Present || Ctx->Keyboard.Present || Ctx->MultiTouch.Present);
    if (Adopted) {
      DEBUG ((
        DEBUG_ERROR,
        "[AURORA MTP] Adopted preboot 'MTPH' handoff (flags=0x%x initBytes=%u stm=%u kb=%u mt=%u)\r\n",
        Copy->Flags,
        Copy->InitStreamLen,
        Ctx->Stm.Ready ? 1u : 0u,
        Ctx->Keyboard.Ready ? 1u : 0u,
        Ctx->MultiTouch.Ready ? 1u : 0u
        ));
    }
  }

  FreePool (Copy);
  return Adopted;
}

BOOLEAN
AuroraMtpHwInit (
  OUT AURORA_MTP_CONTEXT  *Ctx
  )
{
  dt_node_t    *Chosen;
  dt_node_t    *DockNode;
  CONST UINT8  *DisabledProp;
  UINTN        PropLen = 0;
  UINT64       RegBase = 0;
  UINT64       RegSize = 0;
  UINT32       StartMs;
  UINT32       LastPacketMs;
  UINT32       LastCount;

  ZeroMem (Ctx, sizeof (*Ctx));
  AsciiStrCpyS (Ctx->FwSource, sizeof (Ctx->FwSource), "NONE");

  // 1. Prefer J804 (M6 / T8152) Carrier I0 Input Mailbox ("M6IN") when present.
  if (M6InHwInit (Ctx)) {
    return TRUE;
  }

  // On T8152 (J804), MTP uses ASCv8 owned by the EL2 carrier and stage-2 is a
  // strict allowlist: never touch J813 DockChannel or J813 staging PA 0x10020000000.
  if (FixedPcdGet32 (PcdAppleSocIdentifier) == 0x8152u) {
    DEBUG ((DEBUG_ERROR, "[AURORA MTP] T8152/J804 without I0 mailbox handshake; using UEFI ConIn/Pointer fallback\r\n"));
    return FALSE;
  }

  // Respect Aura's explicit disable flag if set
  Chosen = dt_get ("/chosen");
  if (Chosen != NULL) {
    DisabledProp = dt_node_prop (Chosen, AURA_MTP_DISABLED_PROPERTY, &PropLen);
    if (DisabledProp != NULL && PropLen == sizeof (UINT32) && MtpRdLe32 (DisabledProp) == 1u) {
      DEBUG ((DEBUG_ERROR, "[AURORA MTP] Disabled by /chosen/%a\r\n", AURA_MTP_DISABLED_PROPERTY));
      return FALSE;
    }
  }

  // Locate /arm-io/dockchannel-mtp MMIO registers from live ADT
  DockNode = dt_get ("/arm-io/dockchannel-mtp");
  if (DockNode == NULL) {
    DEBUG ((DEBUG_ERROR, "[AURORA MTP] /arm-io/dockchannel-mtp absent in ADT\r\n"));
    return FALSE;
  }

  if (dt_node_reg (DockNode, 1, &RegBase, &RegSize) == 0 && RegSize >= 0x1000u) {
    Ctx->IrqBase = RegBase;
  }
  if (dt_node_reg (DockNode, 2, &RegBase, &RegSize) == 0 && RegSize >= 0x1000u) {
    Ctx->CfgBase = RegBase;
  }
  if (dt_node_reg (DockNode, 3, &RegBase, &RegSize) == 0 && RegSize >= 0x1000u) {
    Ctx->DataBase = RegBase;
  } else if (Ctx->CfgBase != 0ULL) {
    Ctx->DataBase = Ctx->CfgBase + 0x4000ULL;
  }

  if (Ctx->IrqBase == 0ULL || Ctx->CfgBase == 0ULL || Ctx->DataBase == 0ULL) {
    DEBUG ((DEBUG_ERROR, "[AURORA MTP] Incomplete dockchannel MMIO regs\r\n"));
    return FALSE;
  }

  Ctx->StagingVa   = PcdGet64 (PcdAppleMtpStagingBase);
  Ctx->StagingDva  = PcdGet64 (PcdAppleMtpStagingDva);
  Ctx->StagingSize = PcdGet32 (PcdAppleMtpStagingSize);

  // Suspend AppleMtpHidDxe (if active) before taking exclusive DockChannel ownership
  MtpConsoleControlSuspend ();

  // Mask channel-1 IRQ while UEFI polls DockChannel directly
  {
    UINT32  Mask = MmioRead32 ((UINTN)(Ctx->IrqBase + AURORA_DC_IRQ_MASK));
    MmioWrite32 ((UINTN)(Ctx->IrqBase + AURORA_DC_IRQ_MASK), Mask & ~0x0Cu);
    MmioWrite32 ((UINTN)(Ctx->IrqBase + AURORA_DC_IRQ_FLAG), 0x0Cu);
    MmioWrite32 ((UINTN)(Ctx->CfgBase + AURORA_DC_CFG_RX_THRESH), 1u);
  }

  DEBUG ((
    DEBUG_ERROR,
    "[AURORA MTP] Probing DockChannel irq=0x%Lx cfg=0x%Lx data=0x%Lx rx=%u\r\n",
    Ctx->IrqBase,
    Ctx->CfgBase,
    Ctx->DataBase,
    MmioRead32 ((UINTN)(Ctx->DataBase + AURORA_DC_DATA_RX_COUNT))
    ));

  // Step 1: Adopt existing 'MTPH' handoff (published by AppleMtpHidDxe) or drain
  // initial 0xF0 INIT packets emitted by prebooted MTP RTKit.
  if (!MtpTryAdoptPrebootHandoff (Ctx)) {
    StartMs      = UefiNowMs ();
    LastPacketMs = StartMs;
    LastCount    = 0;
    while ((UefiNowMs () - StartMs) < 900u) {
      MtpDrainRx (Ctx, UefiNowMs (), NULL);
      if (Ctx->PacketsRx != LastCount) {
        LastCount    = Ctx->PacketsRx;
        LastPacketMs = UefiNowMs ();
      }
      if (Ctx->Stm.InitComplete && Ctx->Keyboard.InitComplete && Ctx->MultiTouch.InitComplete) {
        break;
      }
      if ((Ctx->Stm.InitComplete || Ctx->Keyboard.InitComplete) &&
          (UefiNowMs () - LastPacketMs) >= 250u) {
        break;
      }
      MicroSecondDelay (2000);
    }
  }

  if (!Ctx->Stm.Present && !Ctx->Keyboard.Present && !Ctx->MultiTouch.Present) {
    DEBUG ((DEBUG_ERROR, "[AURORA MTP] No INIT interfaces seen (rxPkts=%u errs=%u)\r\n",
            Ctx->PacketsRx, Ctx->FramingErrors));
    return FALSE;
  }

  Ctx->Available = TRUE;

  // Step 2: Enable STM first (required ordering barrier on Apple MTP firmware)
  if (Ctx->Stm.Present && !Ctx->Stm.Ready) {
    if (MtpSendEnableInterface (Ctx, Ctx->Stm.Interface)) {
      Ctx->Stm.Enabled = TRUE;
      StartMs = UefiNowMs ();
      while (!Ctx->Stm.Ready && (UefiNowMs () - StartMs) < 800u) {
        MtpDrainRx (Ctx, UefiNowMs (), NULL);
        MicroSecondDelay (2000);
      }
      DEBUG ((DEBUG_ERROR, "[AURORA MTP] STM iface=%u enabled ready=%u\r\n",
              Ctx->Stm.Interface, Ctx->Stm.Ready ? 1u : 0u));
    } else {
      DEBUG ((DEBUG_ERROR, "[AURORA MTP] STM iface=%u enable failed\r\n", Ctx->Stm.Interface));
    }
  }

  // Step 3: Enable built-in Keyboard (requires ZERO firmware!)
  if (Ctx->Keyboard.Present && !Ctx->Keyboard.Ready) {
    if (MtpSendEnableInterface (Ctx, Ctx->Keyboard.Interface)) {
      Ctx->Keyboard.Enabled = TRUE;
      Ctx->Keyboard.Ready   = TRUE;
      DEBUG ((DEBUG_ERROR, "[AURORA MTP] KEYBOARD iface=%u LIVE!\r\n", Ctx->Keyboard.Interface));
    } else {
      DEBUG ((DEBUG_ERROR, "[AURORA MTP] KEYBOARD iface=%u enable failed\r\n", Ctx->Keyboard.Interface));
    }
  }

  // Step 4: Load tpmtfw.bin (ESP or Windows NTFS) & bootstrap MultiTouch Trackpad!
  if (Ctx->MultiTouch.Present && Ctx->MultiTouch.Ready && !Ctx->FwLoaded) {
    Ctx->FwLoaded = TRUE;
    AsciiStrCpyS (Ctx->FwSource, sizeof (Ctx->FwSource), "MTPH");
  }
  if (Ctx->MultiTouch.Present && !Ctx->MultiTouch.Ready && Ctx->StagingVa != 0ULL && Ctx->StagingSize >= 0x10000u) {
    UINT8  *FwContainer = AllocatePool (AURORA_MTP_FW_MAX_CONTAINER);
    UINTN  FwLen        = 0;

    if (FwContainer != NULL &&
        LoadTrackpadFirmwareContainer (
          FwContainer,
          AURORA_MTP_FW_MAX_CONTAINER,
          &FwLen,
          Ctx->FwSource,
          sizeof (Ctx->FwSource)
          )) {
      UINTN  PayloadLen = 0;
      UINTN  SafeCap    = (Ctx->StagingSize < AURORA_MTP_HANDOFF_OFFSET)
                          ? (UINTN)Ctx->StagingSize
                          : (UINTN)AURORA_MTP_HANDOFF_OFFSET;

      if (AuroraMtpPrepareFirmware (
            FwContainer,
            FwLen,
            Ctx->MultiTouch.Interface,
            (UINT8 *)(UINTN)Ctx->StagingVa,
            SafeCap,
            &PayloadLen
            )) {
        WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)Ctx->StagingVa, PayloadLen);
        MemoryFence ();
        Ctx->FwLoaded      = TRUE;
        Ctx->FwPayloadSize = (UINT32)PayloadLen;

        DEBUG ((
          DEBUG_ERROR,
          "[AURORA MTP] Trackpad FW loaded (%u bytes from %a) -> staging 0x%Lx (DVA 0x%Lx)\r\n",
          Ctx->FwPayloadSize,
          Ctx->FwSource,
          Ctx->StagingVa,
          Ctx->StagingDva
          ));

        // Exact M5 transactional MultiTouch bootstrap:
        // ENABLE -> SEND_FIRMWARE -> RESET(0,WILL) -> RESET(0,HAS) -> RESET(2,WILL) -> 50ms -> RESET(2,HAS) -> READY
        {
          UINT8    Method = Ctx->MultiTouch.HasGpio ? AURORA_MTP_POWER_DIRECT : AURORA_MTP_POWER_TRANSACT;
          BOOLEAN  Ok;

          Ok = MtpSendEnableInterface (Ctx, Ctx->MultiTouch.Interface);
          if (Ok) {
            Ok = MtpSendFirmwareCmd (Ctx, Ctx->MultiTouch.Interface, Ctx->StagingDva, Ctx->FwPayloadSize);
          }
          if (Ok) {
            Ok = MtpSendResetInterface (Ctx, Ctx->MultiTouch.Interface, 0u, Method, AURORA_MTP_PHASE_WILL);
          }
          if (Ok && Method == AURORA_MTP_POWER_TRANSACT) {
            Ok = MtpSendResetInterface (Ctx, Ctx->MultiTouch.Interface, 0u, Method, AURORA_MTP_PHASE_HAS);
          }
          if (Ok) {
            Ok = MtpSendResetInterface (Ctx, Ctx->MultiTouch.Interface, 2u, Method, AURORA_MTP_PHASE_WILL);
          }
          if (Ok && Method == AURORA_MTP_POWER_TRANSACT) {
            // Pump RX during 50 ms settle window
            UINT32  SettleStart = UefiNowMs ();
            while ((UefiNowMs () - SettleStart) < AURORA_MTP_POWER_SETTLE_MS) {
              MtpDrainRx (Ctx, UefiNowMs (), NULL);
              MicroSecondDelay (2000);
            }
            Ok = MtpSendResetInterface (Ctx, Ctx->MultiTouch.Interface, 2u, Method, AURORA_MTP_PHASE_HAS);
          }

          if (Ok) {
            Ctx->MultiTouch.Enabled = TRUE;
            StartMs = UefiNowMs ();
            while (!Ctx->MultiTouch.Ready && (UefiNowMs () - StartMs) < 1500u) {
              MtpDrainRx (Ctx, UefiNowMs (), NULL);
              MicroSecondDelay (2000);
            }
            DEBUG ((
              DEBUG_ERROR,
              "[AURORA MTP] TRACKPAD iface=%u bootstrap OK ready=%u!\r\n",
              Ctx->MultiTouch.Interface,
              Ctx->MultiTouch.Ready ? 1u : 0u
              ));
            if (Ctx->MultiTouch.Ready) {
              if (MtpQuerySensorDimensions (Ctx, Ctx->MultiTouch.Interface) && Ctx->AckRespLen >= 17u) {
                DEBUG ((
                  DEBUG_ERROR,
                  "[AURORA MTP] TRACKPAD 0xD9 dims: %ux%u rawX=[%d..%d] rawY=[%d..%d]\r\n",
                  MtpRdLe32 (Ctx->AckRespData + 1u),
                  MtpRdLe32 (Ctx->AckRespData + 5u),
                  (INT32)MtpRdLeS16 (Ctx->AckRespData + 9u),
                  (INT32)MtpRdLeS16 (Ctx->AckRespData + 13u),
                  (INT32)MtpRdLeS16 (Ctx->AckRespData + 11u),
                  (INT32)MtpRdLeS16 (Ctx->AckRespData + 15u)
                  ));
              } else {
                DEBUG ((
                  DEBUG_ERROR,
                  "[AURORA MTP] TRACKPAD 0xD9 query: rx=%u ret=0x%x len=%u\r\n",
                  Ctx->AckReceived ? 1u : 0u,
                  Ctx->AckReturnCode,
                  Ctx->AckRespLen
                  ));
              }
            }
          } else {
            DEBUG ((DEBUG_ERROR, "[AURORA MTP] TRACKPAD iface=%u bootstrap cmd failed\r\n",
                    Ctx->MultiTouch.Interface));
          }
        }
      } else {
        DEBUG ((DEBUG_ERROR, "[AURORA MTP] Trackpad FW container invalid\r\n"));
      }
    } else {
      DEBUG ((DEBUG_ERROR, "[AURORA MTP] Trackpad FW (tpmtfw.bin) not found on ESP or NTFS; keyboard still active\r\n"));
    }

    if (FwContainer != NULL) {
      FreePool (FwContainer);
    }
  }

  Ctx->Initialized = (Ctx->Keyboard.Ready || Ctx->MultiTouch.Ready || Ctx->MultiTouch.Enabled);
  if (Ctx->Available) {
    AuroraMtpHwPublishHandoff (Ctx);
  }
  return Ctx->Initialized;
}

VOID
AuroraMtpHwPublishHandoff (
  IN OUT AURORA_MTP_CONTEXT  *Ctx
  )
{
  AURORA_MTP_PREBOOT_HANDOFF  *Dst;

  if (Ctx == NULL || !Ctx->Available) {
    return;
  }

  // On J804 Carrier I0 Input Mailbox: reset and disable CTRL (ENABLE=0, IRQ_EN=0)
  // so Windows' m6input.sys takes over a pristine, empty mailbox.
  if (Ctx->UseCarrierMailbox) {
    if (Ctx->MailboxBase != 0ULL) {
      MmioWrite32 ((UINTN)(Ctx->MailboxBase + AURORA_M6IN_REG_CTRL), AURORA_M6IN_CTRL_RESET);
      DEBUG ((DEBUG_ERROR, "[AURORA M6IN] Reset carrier I0 input mailbox for OS handoff\r\n"));
    }
    return;
  }

  if (Ctx->StagingVa == 0ULL ||
      Ctx->StagingSize < AURORA_MTP_HANDOFF_OFFSET + sizeof (AURORA_MTP_PREBOOT_HANDOFF)) {
    return;
  }

  // Keep DockChannel channel-1 quiet across OS boot and IoConnectInterruptEx
  if (Ctx->IrqBase != 0ULL && Ctx->DataBase != 0ULL) {
    UINT32  Mask = MmioRead32 ((UINTN)(Ctx->IrqBase + AURORA_DC_IRQ_MASK));
    MmioWrite32 ((UINTN)(Ctx->IrqBase + AURORA_DC_IRQ_MASK), Mask & ~0x0Cu);
    MtpDrainRx (Ctx, UefiNowMs (), NULL);
    MmioWrite32 ((UINTN)(Ctx->IrqBase + AURORA_DC_IRQ_FLAG), 0x0Cu);
  }

  Dst = (AURORA_MTP_PREBOOT_HANDOFF *)(UINTN)(Ctx->StagingVa + AURORA_MTP_HANDOFF_OFFSET);
  if (AuroraMtpBuildPrebootHandoff (Ctx, Dst)) {
    WriteBackInvalidateDataCacheRange ((VOID *)Dst, sizeof (*Dst));
    MemoryFence ();
    DEBUG ((
      DEBUG_ERROR,
      "[AURORA MTP] Published OS handoff at 0x%Lx flags=0x%x initBytes=%u crc=0x%08x\r\n",
      Ctx->StagingVa + AURORA_MTP_HANDOFF_OFFSET,
      Dst->Flags,
      Dst->InitStreamLen,
      Dst->Crc32
      ));
  }
}

VOID
AuroraMtpHwYieldToConIn (
  IN OUT AURORA_MTP_CONTEXT  *Ctx
  )
{
  AuroraMtpHwPublishHandoff (Ctx);
  if (Ctx != NULL && !Ctx->UseCarrierMailbox) {
    MtpConsoleControlResume ();
  }
}

VOID
AuroraMtpHwResume (
  IN OUT AURORA_MTP_CONTEXT  *Ctx
  )
{
  if (Ctx == NULL || !Ctx->Available) {
    return;
  }
  if (Ctx->UseCarrierMailbox && Ctx->MailboxBase != 0ULL) {
    MmioWrite32 ((UINTN)(Ctx->MailboxBase + AURORA_M6IN_REG_CTRL), AURORA_M6IN_CTRL_ENABLE | AURORA_M6IN_CTRL_RESET);
    return;
  }

  // Re-acquire exclusive DockChannel ownership from AppleMtpHidDxe and
  // re-sync TxSeq / MultiTouch readiness from 'MTPH' in case DXE sent commands.
  MtpConsoleControlSuspend ();
  if ((Ctx->StagingVa != 0ULL) &&
      (Ctx->StagingSize >= (AURORA_MTP_HANDOFF_OFFSET + sizeof (AURORA_MTP_PREBOOT_HANDOFF))))
  {
    AURORA_MTP_PREBOOT_HANDOFF  *Src  = (AURORA_MTP_PREBOOT_HANDOFF *)(UINTN)(Ctx->StagingVa + AURORA_MTP_HANDOFF_OFFSET);
    AURORA_MTP_PREBOOT_HANDOFF  *Copy = AllocatePool (sizeof (*Copy));
    if (Copy != NULL) {
      InvalidateDataCacheRange ((VOID *)Src, sizeof (*Src));
      CopyMem (Copy, Src, sizeof (*Copy));
      if (AuroraMtpValidatePrebootHandoff (Copy)) {
        CopyMem (Ctx->TxSeq, Copy->TxSeq, sizeof (Ctx->TxSeq));
        if ((Copy->Flags & AURORA_MTP_HANDOFF_FLAG_MT_READY) != 0u) {
          Ctx->MultiTouch.Ready = TRUE;
        }
      }
      FreePool (Copy);
    }
  }
  AuroraMtpStreamConsume (&Ctx->Stream);
  if (Ctx->IrqBase != 0ULL && Ctx->CfgBase != 0ULL) {
    UINT32  Mask = MmioRead32 ((UINTN)(Ctx->IrqBase + AURORA_DC_IRQ_MASK));
    MmioWrite32 ((UINTN)(Ctx->IrqBase + AURORA_DC_IRQ_MASK), Mask & ~0x0Cu);
    MmioWrite32 ((UINTN)(Ctx->IrqBase + AURORA_DC_IRQ_FLAG), 0x0Cu);
    MmioWrite32 ((UINTN)(Ctx->CfgBase + AURORA_DC_CFG_RX_THRESH), 1u);
  }
}

VOID
AuroraMtpHwPoll (
  IN OUT AURORA_MTP_CONTEXT  *Ctx,
  IN     UINT32              NowMs,
  IN OUT AURORA_BIOS_STATE   *BiosState
  )
{
  AURORA_MTP_INPUT_EVENTS  Events;
  UINT32                   I;

  if (Ctx == NULL || !Ctx->Available || BiosState == NULL) {
    return;
  }

  if (Ctx->UseCarrierMailbox) {
    M6InHwPoll (Ctx, NowMs, BiosState);
    return;
  }

  ZeroMem (&Events, sizeof (Events));
  MtpDrainRx (Ctx, NowMs, &Events);
  AuroraMtpTickKeyboardRepeat (&Ctx->KbState, NowMs, &Events);

  for (I = 0; I < Events.KeyCount; I++) {
    AuroraBiosHandleKey (BiosState, (AURORA_BIOS_KEY)Events.Keys[I]);
  }

  if (Events.HasPointerEvent) {
    if (Events.DeltaX != 0 || Events.DeltaY != 0 ||
        Events.LeftDown != BiosState->MouseLeftDown) {
      AuroraBiosHandleMouseDelta (BiosState, Events.DeltaX, Events.DeltaY, Events.LeftDown);
    }
  }
  if (Events.TapPulse) {
    // Clean synthetic tap-to-click: press then immediate release
    AuroraBiosHandleMouseDelta (BiosState, 0, 0, TRUE);
    AuroraBiosHandleMouseDelta (BiosState, 0, 0, FALSE);
  }

  // Update live telemetry snapshot
  BiosState->Info.MtpActive    = Ctx->Available;
  BiosState->Info.MtpKbReady   = Ctx->Keyboard.Ready;
  BiosState->Info.MtpTpReady   = (Ctx->MultiTouch.Ready || Ctx->TpReports > 0u);
  BiosState->Info.MtpFwLoaded  = Ctx->FwLoaded;
  BiosState->Info.MtpPacketsRx = Ctx->PacketsRx;
  BiosState->Info.MtpKbReports = Ctx->KbReports;
  BiosState->Info.MtpTpReports = Ctx->TpReports;
}

BOOLEAN
AuroraMtpHwPollRaw (
  IN OUT AURORA_MTP_CONTEXT       *Ctx,
  IN     UINT32                   NowMs,
  OUT    AURORA_MTP_INPUT_EVENTS  *Events
  )
{
  if (Ctx == NULL || !Ctx->Available || Events == NULL) {
    return FALSE;
  }
  ZeroMem (Events, sizeof (*Events));
  if (Ctx->UseCarrierMailbox) {
    return FALSE;
  }
  MtpDrainRx (Ctx, NowMs, Events);
  AuroraMtpTickKeyboardRepeat (&Ctx->KbState, NowMs, Events);
  return (Events->KeyCount > 0u || Events->HasPointerEvent || Events->TapPulse);
}

#endif  // !AURORA_BIOS_HOST_TEST
