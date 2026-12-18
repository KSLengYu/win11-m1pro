/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host ASan/UBSan test suite for AppleMtpHidDxe's portable ConIn core:
 *   - DockChannel framing, checksum, resync, non-zero pad tail on 0xB4 ACK
 *   - Multi-endpoint 0xF0 INIT capture + HID Report ID detection
 *   - 'MTPH' preboot handoff struct layout, CRC32 validation, corruption checks,
 *     and round-trip adoption (matching Windows AppleMtpPrebootHandoff.h)
 *   - HID Usage Page 0x07 -> UEFI SimpleTextInput / SimpleTextInputEx decoding
 *     (modifiers, Shift/CapsLock XOR, Ctrl+A..Z, F1..F12, nav keys, keypad,
 *     Report ID filtering, rollover phantom ignore, EFI_KEY_STATE_EXPOSED,
 *     key repeat timing, 32-entry queue overflow, RegisterKeyNotify matching)
 */

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "AppleMtpConInCore.h"

static void
WrLe16Local (
  uint8_t   *Buf,
  uint16_t  Val
  )
{
  Buf[0] = (uint8_t)(Val & 0xFFu);
  Buf[1] = (uint8_t)((Val >> 8) & 0xFFu);
}

static void
WrLe32Local (
  uint8_t   *Buf,
  uint32_t  Val
  )
{
  Buf[0] = (uint8_t)(Val & 0xFFu);
  Buf[1] = (uint8_t)((Val >> 8) & 0xFFu);
  Buf[2] = (uint8_t)((Val >> 16) & 0xFFu);
  Buf[3] = (uint8_t)((Val >> 24) & 0xFFu);
}

static size_t
BuildReportPacket (
  uint8_t        Channel,
  uint8_t        Seq,
  uint8_t        Iface,
  uint8_t        ReportType,
  uint8_t        RequestType,
  uint32_t       RetCode,
  const uint8_t  *Payload,
  size_t         PayloadLen,
  uint8_t        *Out,
  size_t         OutCap
  )
{
  size_t    Padded = (PayloadLen + 3u) & ~(size_t)3u;
  size_t    Body   = APPLE_MTP_SUBHDR_SIZE + Padded;
  size_t    Total  = APPLE_MTP_DC_HDR_SIZE + Body + APPLE_MTP_DC_CSUM_SIZE;
  uint32_t  Csum;

  assert (Total <= OutCap);
  memset (Out, 0, Total);
  Out[0] = APPLE_MTP_DC_HDR_SIZE;
  Out[1] = Channel;
  WrLe16Local (Out + 2u, (uint16_t)Body);
  Out[4] = Seq;
  Out[5] = Iface;
  Out[8] = (uint8_t)(((ReportType & 3u) << 6) | (RequestType & 0x3Fu));
  WrLe16Local (Out + 10u, (uint16_t)PayloadLen);
  WrLe32Local (Out + 12u, RetCode);
  if (PayloadLen > 0u) {
    memcpy (Out + 16u, Payload, PayloadLen);
  }

  Csum = AppleMtpDcComputeChecksum (Out, APPLE_MTP_DC_HDR_SIZE + Body);
  WrLe32Local (Out + APPLE_MTP_DC_HDR_SIZE + Body, Csum);
  return Total;
}

static size_t
BuildInitPayload (
  uint8_t        Iface,
  const char     *Name,
  uint8_t        MorePackets,
  const uint8_t  *HidDesc,
  uint16_t       HidDescLen,
  uint8_t        *Out,
  size_t         OutCap
  )
{
  size_t  Off = 22u;
  size_t  NameLen = strlen (Name);

  assert (NameLen <= 16u);
  assert (Off + 4u + HidDescLen + 4u <= OutCap);
  memset (Out, 0, OutCap);
  Out[0]  = APPLE_MTP_EVENT_INIT;
  Out[3]  = Iface;
  memcpy (Out + 4u, Name, NameLen);
  Out[20] = MorePackets;
  if (HidDescLen > 0u) {
    WrLe16Local (Out + Off, 0u);
    WrLe16Local (Out + Off + 2u, HidDescLen);
    memcpy (Out + Off + 4u, HidDesc, HidDescLen);
    Off += 4u + HidDescLen;
  }

  WrLe16Local (Out + Off, 2u); // Terminator
  WrLe16Local (Out + Off + 2u, 0u);
  Off += 4u;
  return Off;
}

static void
FeedBytes (
  APPLE_MTP_CONIN_CORE  *Core,
  const uint8_t         *Data,
  size_t                Len,
  uint32_t              NowMs
  )
{
  size_t  I;

  for (I = 0u; I < Len; I++) {
    AppleMtpCoreFeedByte (Core, Data[I], NowMs);
  }
}

static void
TestHandoffAbiLayoutAndCrc (
  void
  )
{
  // Exact ABI compatibility with Glass drivers/AppleMtpHid/AppleMtpPrebootHandoff.h
  assert (offsetof (APPLE_MTP_PREBOOT_HANDOFF_RECORD, Magic) == 0u);
  assert (offsetof (APPLE_MTP_PREBOOT_HANDOFF_RECORD, Version) == 4u);
  assert (offsetof (APPLE_MTP_PREBOOT_HANDOFF_RECORD, Flags) == 8u);
  assert (offsetof (APPLE_MTP_PREBOOT_HANDOFF_RECORD, InitStreamLen) == 12u);
  assert (offsetof (APPLE_MTP_PREBOOT_HANDOFF_RECORD, TxSeq) == 16u);
  assert (offsetof (APPLE_MTP_PREBOOT_HANDOFF_RECORD, Crc32) == 32u);
  assert (offsetof (APPLE_MTP_PREBOOT_HANDOFF_RECORD, Reserved) == 36u);
  assert (offsetof (APPLE_MTP_PREBOOT_HANDOFF_RECORD, InitStream) == 40u);
  assert (sizeof (APPLE_MTP_PREBOOT_HANDOFF_RECORD) == 40u + 4096u);

  APPLE_MTP_CONIN_CORE              Core;
  APPLE_MTP_PREBOOT_HANDOFF_RECORD  H;

  AppleMtpCoreInit (&Core);
  assert (!AppleMtpBuildPrebootHandoff (&Core, &H)); // Empty InitStream refused
  assert (!AppleMtpValidatePrebootHandoff (NULL));

  // Build real 3-endpoint INIT stream (stm + keyboard with Report ID + multi-touch)
  static const uint8_t  KbDescWithRid[] = {
    0x05, 0x01, // Usage Page (Generic Desktop)
    0x09, 0x06, // Usage (Keyboard)
    0xA1, 0x01, // Collection (Application)
    0x85, 0x01, // Report ID (1)
    0xC0        // End Collection
  };
  static const uint8_t  MtDesc[] = {
    0x05, 0x0D, 0x09, 0x05, 0xA1, 0x01, 0x85, 0x75, 0xC0
  };
  uint8_t  Payload[128];
  uint8_t  Pkt[256];
  size_t   PLen;
  size_t   PktLen;

  PLen   = BuildInitPayload (1u, "stm", 0u, NULL, 0u, Payload, sizeof (Payload));
  PktLen = BuildReportPacket (APPLE_MTP_DC_CHANNEL_RPT, 0u, 0u, 0u, 0u, 0u, Payload, PLen, Pkt, sizeof (Pkt));
  FeedBytes (&Core, Pkt, PktLen, 10u);

  PLen   = BuildInitPayload (2u, "keyboard", 0u, KbDescWithRid, sizeof (KbDescWithRid), Payload, sizeof (Payload));
  PktLen = BuildReportPacket (APPLE_MTP_DC_CHANNEL_RPT, 1u, 0u, 0u, 0u, 0u, Payload, PLen, Pkt, sizeof (Pkt));
  FeedBytes (&Core, Pkt, PktLen, 12u);

  PLen   = BuildInitPayload (3u, "multi-touch", 0u, MtDesc, sizeof (MtDesc), Payload, sizeof (Payload));
  PktLen = BuildReportPacket (APPLE_MTP_DC_CHANNEL_RPT, 2u, 0u, 0u, 0u, 0u, Payload, PLen, Pkt, sizeof (Pkt));
  FeedBytes (&Core, Pkt, PktLen, 14u);

  assert (Core.Stm.Present && Core.Stm.InitComplete && Core.Stm.Interface == 1u);
  assert (Core.Keyboard.Present && Core.Keyboard.InitComplete && Core.Keyboard.Interface == 2u);
  assert (Core.Keyboard.UsesReportIds);
  assert (Core.MultiTouch.Present && Core.MultiTouch.InitComplete && Core.MultiTouch.Interface == 3u);
  assert (Core.MultiTouch.UsesReportIds);
  assert (Core.CapturedInitLen > 0u);

  Core.TxSeq[0]       = 2u;
  Core.Stm.Ready      = TRUE;
  Core.Keyboard.Ready = TRUE;

  assert (AppleMtpBuildPrebootHandoff (&Core, &H));
  assert (H.Magic == APPLE_MTP_HANDOFF_MAGIC);
  assert (H.Version == APPLE_MTP_HANDOFF_VERSION);
  assert (H.Flags == (APPLE_MTP_HANDOFF_FLAG_STM_READY | APPLE_MTP_HANDOFF_FLAG_KB_READY));
  assert (H.TxSeq[0] == 2u);
  assert (AppleMtpValidatePrebootHandoff (&H));

  // Corruptions must all be rejected
  APPLE_MTP_PREBOOT_HANDOFF_RECORD  Bad = H;
  Bad.Magic ^= 1u;
  assert (!AppleMtpValidatePrebootHandoff (&Bad));

  Bad = H;
  Bad.Version = 2u;
  assert (!AppleMtpValidatePrebootHandoff (&Bad));

  Bad = H;
  Bad.InitStreamLen = 0u;
  assert (!AppleMtpValidatePrebootHandoff (&Bad));

  Bad = H;
  Bad.InitStreamLen = APPLE_MTP_HANDOFF_MAX_INIT + 1u;
  assert (!AppleMtpValidatePrebootHandoff (&Bad));

  Bad = H;
  Bad.Flags ^= APPLE_MTP_HANDOFF_FLAG_MT_READY;
  assert (!AppleMtpValidatePrebootHandoff (&Bad));

  Bad = H;
  Bad.InitStream[0] ^= 0x80u;
  assert (!AppleMtpValidatePrebootHandoff (&Bad));

  // Round-trip adoption reconstructs all 3 endpoints + TxSeq + Ready flags
  APPLE_MTP_CONIN_CORE  Adopted;
  assert (AppleMtpCoreAdoptHandoff (&Adopted, &H));
  assert (Adopted.TxSeq[0] == 2u);
  assert (Adopted.Stm.Present && Adopted.Stm.Ready && Adopted.Stm.Interface == 1u);
  assert (Adopted.Keyboard.Present && Adopted.Keyboard.Ready && Adopted.Keyboard.Interface == 2u);
  assert (Adopted.Keyboard.UsesReportIds);
  assert (Adopted.MultiTouch.Present && !Adopted.MultiTouch.Ready && Adopted.MultiTouch.Interface == 3u);
  assert (Adopted.CapturedInitLen == H.InitStreamLen);

  puts ("ok   MTPH handoff layout, CRC32 validation, and 3-endpoint adoption");
}

static void
TestDockChannelFramingAndRealAckVector (
  void
  )
{
  // Captured real Apple MTP 0xB4 ENABLE ACK packet (note non-zero 0x02 pad tail!)
  static const uint8_t  RealEnableAck[] = {
    0x08u, 0x11u, 0x0Cu, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x80u, 0x00u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0xB4u, 0x02u, 0x00u, 0x00u,
    0xC3u, 0xEBu, 0xF2u, 0xFFu
  };
  APPLE_MTP_CONIN_CORE  Core;
  uint8_t               CmdBuf[64];
  size_t                CmdLen = 0u;
  uint8_t               Cmd[2] = { APPLE_MTP_CMD_ENABLE, 2u };

  assert (AppleMtpBuildCommandPacket (0u, 0u, 2u, 0u, Cmd, sizeof (Cmd), CmdBuf, sizeof (CmdBuf), &CmdLen));
  assert (CmdLen == 24u);

  AppleMtpCoreInit (&Core);
  Core.AckWaiting       = TRUE;
  Core.AckExpectedIface = 0u;
  Core.AckExpectedSeq   = 0u;
  Core.AckExpectedCmd   = APPLE_MTP_CMD_ENABLE;

  // Prefix garbage bytes must resync cleanly without losing the real ACK packet
  uint8_t  Noise[3] = { 0xFFu, 0x00u, 0x55u };
  FeedBytes (&Core, Noise, sizeof (Noise), 1u);
  assert (Core.FramingErrors == 3u);

  FeedBytes (&Core, RealEnableAck, sizeof (RealEnableAck), 2u);
  assert (Core.AckReceived);
  assert (Core.AckReturnCode == 0u);

  // Corrupted checksum must be rejected
  uint8_t  BadCsum[sizeof (RealEnableAck)];
  memcpy (BadCsum, RealEnableAck, sizeof (BadCsum));
  BadCsum[sizeof (BadCsum) - 1u] ^= 0x01u;
  Core.AckReceived = FALSE;
  uint32_t  ErrsBefore = Core.FramingErrors;
  FeedBytes (&Core, BadCsum, sizeof (BadCsum), 3u);
  assert (!Core.AckReceived);
  assert (Core.FramingErrors == ErrsBefore + 1u);

  puts ("ok   DockChannel framing, resync, bad-checksum rejection, and real 0xB4 ACK");
}

static void
SendKbReport (
  APPLE_MTP_CONIN_CORE  *Core,
  BOOLEAN               WithRid,
  uint8_t               Rid,
  uint8_t               Mods,
  uint8_t               K0,
  uint8_t               K1,
  uint32_t              NowMs
  )
{
  uint8_t  Buf[9];
  memset (Buf, 0, sizeof (Buf));
  if (WithRid) {
    Buf[0] = Rid;
    Buf[1] = Mods;
    Buf[3] = K0;
    Buf[4] = K1;
    AppleMtpCoreDecodeKeyboardReport (Core, Buf, 9u, TRUE, NowMs);
  } else {
    Buf[0] = Mods;
    Buf[2] = K0;
    Buf[3] = K1;
    AppleMtpCoreDecodeKeyboardReport (Core, Buf, 8u, FALSE, NowMs);
  }
}

static void
TestKeyboardTranslationModifiersAndRepeat (
  void
  )
{
  APPLE_MTP_CONIN_CORE  Core;
  APPLE_MTP_UEFI_KEY    Key;

  AppleMtpCoreInit (&Core);

  // Non-0x01 report ID ignored when UsesReportIds=TRUE
  SendKbReport (&Core, TRUE, 0x0Cu, 0u, 0x04u, 0u, 100u);
  assert (!AppleMtpCoreHasKey (&Core, TRUE));

  // 'a' unshifted
  SendKbReport (&Core, TRUE, 0x01u, 0u, 0x04u, 0u, 100u);
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE));
  assert (Key.ScanCode == APPLE_MTP_SCAN_NULL && Key.UnicodeChar == L'a');
  assert (Key.KeyShiftState == APPLE_MTP_SHIFT_STATE_VALID);

  // Release 'a', then Left Shift + 'a' -> 'A'
  SendKbReport (&Core, TRUE, 0x01u, 0u, 0u, 0u, 110u);
  SendKbReport (&Core, TRUE, 0x01u, 0x02u, 0x04u, 0u, 120u);
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE));
  assert (Key.UnicodeChar == L'A');
  assert (Key.KeyShiftState == (APPLE_MTP_SHIFT_STATE_VALID | APPLE_MTP_LEFT_SHIFT_PRESSED));

  // CapsLock toggles uppercase; Shift + CapsLock -> lowercase 'a'
  SendKbReport (&Core, TRUE, 0x01u, 0u, 0x39u, 0u, 130u); // CapsLock ON
  SendKbReport (&Core, TRUE, 0x01u, 0u, 0x04u, 0u, 140u); // 'A'
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE));
  assert (Key.UnicodeChar == L'A');
  assert ((Key.KeyToggleState & APPLE_MTP_CAPS_LOCK_ACTIVE) != 0u);

  SendKbReport (&Core, TRUE, 0x01u, 0u, 0u, 0u, 145u);
  SendKbReport (&Core, TRUE, 0x01u, 0x20u, 0x04u, 0u, 150u); // RShift + CapsLock -> 'a'
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE));
  assert (Key.UnicodeChar == L'a');
  assert ((Key.KeyShiftState & APPLE_MTP_RIGHT_SHIFT_PRESSED) != 0u);

  // CapsLock OFF
  SendKbReport (&Core, TRUE, 0x01u, 0u, 0x39u, 0u, 160u);
  SendKbReport (&Core, TRUE, 0x01u, 0u, 0u, 0u, 165u);

  // Ctrl+C -> 0x03 (UEFI Shell interrupt!)
  SendKbReport (&Core, TRUE, 0x01u, 0x01u, 0x06u, 0u, 170u);
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE));
  assert (Key.UnicodeChar == 0x0003u);
  assert ((Key.KeyShiftState & APPLE_MTP_LEFT_CONTROL_PRESSED) != 0u);
  SendKbReport (&Core, TRUE, 0x01u, 0u, 0u, 0u, 175u);

  // Shifted digit & punctuation: Shift+1='!', Shift+-='_', Shift+/='?'
  SendKbReport (&Core, TRUE, 0x01u, 0x02u, 0x1Eu, 0x2Du, 180u);
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE) && Key.UnicodeChar == L'!');
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE) && Key.UnicodeChar == L'_');
  SendKbReport (&Core, TRUE, 0x01u, 0x02u, 0x38u, 0u, 185u);
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE) && Key.UnicodeChar == L'?');
  SendKbReport (&Core, TRUE, 0x01u, 0u, 0u, 0u, 190u);

  // Special UEFI ScanCodes: F2, F12, ESC, Up, Down, Delete, Home, End, Enter
  SendKbReport (&Core, FALSE, 0u, 0u, 0x3Bu, 0x45u, 200u); // F2, F12 (raw 8-byte boot report)
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE) && Key.ScanCode == APPLE_MTP_SCAN_F2 && Key.UnicodeChar == 0u);
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE) && Key.ScanCode == APPLE_MTP_SCAN_F12 && Key.UnicodeChar == 0u);

  SendKbReport (&Core, FALSE, 0u, 0u, 0x29u, 0x52u, 210u); // ESC, Up
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE) && Key.ScanCode == APPLE_MTP_SCAN_ESC);
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE) && Key.ScanCode == APPLE_MTP_SCAN_UP);

  SendKbReport (&Core, FALSE, 0u, 0u, 0x4Cu, 0x28u, 220u); // Delete, Enter
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE) && Key.ScanCode == APPLE_MTP_SCAN_DELETE);
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE) && Key.ScanCode == 0u && Key.UnicodeChar == 0x000Du);

  // Rollover phantom error (0x01, 0x01) must be ignored without dropping PrevKeys
  SendKbReport (&Core, FALSE, 0u, 0u, 0x01u, 0x01u, 225u);
  assert (!AppleMtpCoreHasKey (&Core, TRUE));
  SendKbReport (&Core, FALSE, 0u, 0u, 0u, 0u, 230u);

  // Key repeat: hold Down arrow at t=1000 -> no repeat at 1399, repeat at 1400, next at 1450
  SendKbReport (&Core, TRUE, 0x01u, 0u, 0x51u, 0u, 1000u);
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE) && Key.ScanCode == APPLE_MTP_SCAN_DOWN);

  AppleMtpCoreTickRepeat (&Core, 1399u);
  assert (!AppleMtpCoreHasKey (&Core, FALSE));

  AppleMtpCoreTickRepeat (&Core, 1400u);
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE) && Key.ScanCode == APPLE_MTP_SCAN_DOWN);

  AppleMtpCoreTickRepeat (&Core, 1449u);
  assert (!AppleMtpCoreHasKey (&Core, FALSE));

  AppleMtpCoreTickRepeat (&Core, 1450u);
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE) && Key.ScanCode == APPLE_MTP_SCAN_DOWN);

  // Release stops repeat
  SendKbReport (&Core, TRUE, 0x01u, 0u, 0u, 0u, 1460u);
  AppleMtpCoreTickRepeat (&Core, 2000u);
  assert (!AppleMtpCoreHasKey (&Core, FALSE));

  puts ("ok   HID Usage Page 0x07 translation, modifiers, rollover guard, and key repeat");
}

static void
TestKeyStateExposedQueueOverflowAndNotifyMatch (
  void
  )
{
  APPLE_MTP_CONIN_CORE  Core;
  APPLE_MTP_UEFI_KEY    Key;
  uint32_t              I;

  AppleMtpCoreInit (&Core);

  // Enable EFI_KEY_STATE_EXPOSED -> pure Left Alt press enqueues partial keystroke
  AppleMtpCoreSetToggleState (&Core, APPLE_MTP_TOGGLE_STATE_VALID | APPLE_MTP_KEY_STATE_EXPOSED);
  SendKbReport (&Core, TRUE, 0x01u, 0x04u, 0u, 0u, 10u);
  assert (AppleMtpCoreHasKey (&Core, TRUE));
  assert (!AppleMtpCoreHasKey (&Core, FALSE)); // Non-Ex ReadKeyStroke must skip partial keystrokes

  assert (AppleMtpCorePopKey (&Core, &Key, TRUE));
  assert (Key.ScanCode == 0u && Key.UnicodeChar == 0u);
  assert ((Key.KeyShiftState & APPLE_MTP_LEFT_ALT_PRESSED) != 0u);
  assert ((Key.KeyToggleState & APPLE_MTP_KEY_STATE_EXPOSED) != 0u);

  // Non-Ex PopKey drops leading partial keystroke and returns subsequent real key
  SendKbReport (&Core, TRUE, 0x01u, 0x00u, 0u, 0u, 20u); // Partial (Alt released)
  SendKbReport (&Core, TRUE, 0x01u, 0x00u, 0x05u, 0u, 30u); // 'b'
  assert (AppleMtpCorePopKey (&Core, &Key, FALSE));
  assert (Key.UnicodeChar == L'b');
  assert (!AppleMtpCoreHasKey (&Core, TRUE));

  // Queue overflow past 32 entries drops cleanly without corruption
  AppleMtpCoreResetQueue (&Core, TRUE);
  AppleMtpCoreSetToggleState (&Core, APPLE_MTP_TOGGLE_STATE_VALID);
  for (I = 0u; I < APPLE_MTP_KEY_QUEUE_CAP + 5u; I++) {
    uint8_t  Usage = (uint8_t)(0x04u + (I % 26u));
    SendKbReport (&Core, FALSE, 0u, 0u, Usage, 0u, 100u + I * 2u);
    SendKbReport (&Core, FALSE, 0u, 0u, 0u, 0u, 101u + I * 2u);
  }

  assert (Core.QueueCount == APPLE_MTP_KEY_QUEUE_CAP);
  assert (Core.QueueDropped == 5u);
  for (I = 0u; I < APPLE_MTP_KEY_QUEUE_CAP; I++) {
    assert (AppleMtpCorePopKey (&Core, &Key, FALSE));
    assert (Key.UnicodeChar == (CHAR16)(L'a' + (I % 26u)));
  }

  assert (!AppleMtpCoreHasKey (&Core, TRUE));

  // RegisterKeyNotify matching per UEFI Spec 12.2.5
  APPLE_MTP_UEFI_KEY  Reg;
  APPLE_MTP_UEFI_KEY  In;
  memset (&Reg, 0, sizeof (Reg));
  memset (&In, 0, sizeof (In));
  In.ScanCode       = APPLE_MTP_SCAN_F2;
  In.KeyShiftState  = APPLE_MTP_SHIFT_STATE_VALID | APPLE_MTP_LEFT_CONTROL_PRESSED;
  In.KeyToggleState = APPLE_MTP_TOGGLE_STATE_VALID;

  // Wildcard (ScanCode=0, UnicodeChar=0, no valid shift/toggle) matches anything
  assert (AppleMtpCoreMatchKeyNotify (&Reg, &In));

  // Exact key without shift constraint matches regardless of Ctrl
  Reg.ScanCode = APPLE_MTP_SCAN_F2;
  assert (AppleMtpCoreMatchKeyNotify (&Reg, &In));

  // Shift constraint enforced when EFI_SHIFT_STATE_VALID is set
  Reg.KeyShiftState = APPLE_MTP_SHIFT_STATE_VALID;
  assert (!AppleMtpCoreMatchKeyNotify (&Reg, &In));
  Reg.KeyShiftState = APPLE_MTP_SHIFT_STATE_VALID | APPLE_MTP_LEFT_CONTROL_PRESSED;
  assert (AppleMtpCoreMatchKeyNotify (&Reg, &In));

  // Different key rejected
  Reg.ScanCode = APPLE_MTP_SCAN_F12;
  assert (!AppleMtpCoreMatchKeyNotify (&Reg, &In));

  puts ("ok   EFI_KEY_STATE_EXPOSED, 32-entry queue overflow, and RegisterKeyNotify matching");
}

int
main (
  void
  )
{
  TestHandoffAbiLayoutAndCrc ();
  TestDockChannelFramingAndRealAckVector ();
  TestKeyboardTranslationModifiersAndRepeat ();
  TestKeyStateExposedQueueOverflowAndNotifyMatch ();
  puts ("APPLE_MTP_CONIN_TEST PASS");
  return 0;
}
