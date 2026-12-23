/** @file
  Portable pure-C core for AppleMtpHidDxe (UEFI ConIn keyboard driver over
  Apple MTP DockChannel).

  Dual-compiled for AArch64 UEFI and host ASan/UBSan tests
  (APPLE_MTP_CONIN_HOST_TEST).

  Wire protocol and preboot handoff layout match:
    - AuroraBios/AuroraMtpInput.{h,c}
    - Glass drivers/AppleMtpHid/AppleMtpPrebootHandoff.h

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef APPLE_MTP_CONIN_CORE_H_
#define APPLE_MTP_CONIN_CORE_H_

#ifdef APPLE_MTP_CONIN_HOST_TEST
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint8_t   UINT8;
typedef uint16_t  UINT16;
typedef uint32_t  UINT32;
typedef uint64_t  UINT64;
typedef int16_t   INT16;
typedef int32_t   INT32;
typedef size_t    UINTN;
typedef uint16_t  CHAR16;
typedef bool      BOOLEAN;
typedef void      VOID;
#ifndef TRUE
#define TRUE  true
#endif
#ifndef FALSE
#define FALSE false
#endif
#else
#include <Uefi.h>
#endif

//
// DockChannel transport constants
//
#define APPLE_MTP_DC_IRQ_MASK          0x0000u
#define APPLE_MTP_DC_IRQ_FLAG          0x0004u
#define APPLE_MTP_DC_CFG_TX_THRESH     0x0000u
#define APPLE_MTP_DC_CFG_RX_THRESH     0x0004u
#define APPLE_MTP_DC_DATA_TX8          0x0004u
#define APPLE_MTP_DC_DATA_TX32         0x0010u
#define APPLE_MTP_DC_DATA_TX_FREE      0x0014u
#define APPLE_MTP_DC_DATA_RX8          0x001Cu
#define APPLE_MTP_DC_DATA_RX32         0x0028u
#define APPLE_MTP_DC_DATA_RX_COUNT     0x002Cu

#define APPLE_MTP_DC_FIFO_SIZE         0x0800u
#define APPLE_MTP_DC_HDR_SIZE          8u
#define APPLE_MTP_DC_CSUM_SIZE         4u
#define APPLE_MTP_DC_CHANNEL_CMD       0x11u
#define APPLE_MTP_DC_CHANNEL_RPT       0x12u
#define APPLE_MTP_DC_MAX_IFACE         16u
#define APPLE_MTP_DC_MAX_PACKET        4352u

//
// MTP protocol constants
//
#define APPLE_MTP_SUBHDR_SIZE          8u
#define APPLE_MTP_IFACE_COMM           0u
#define APPLE_MTP_EVENT_INIT           0xF0u
#define APPLE_MTP_EVENT_READY          0xF1u
#define APPLE_MTP_CMD_RESET            0x40u
#define APPLE_MTP_CMD_SEND_FW          0x95u
#define APPLE_MTP_CMD_ENABLE           0xB4u
#define APPLE_MTP_POWER_DIRECT         1u
#define APPLE_MTP_POWER_TRANSACT       2u
#define APPLE_MTP_PHASE_WILL           0u
#define APPLE_MTP_PHASE_HAS            1u
#define APPLE_MTP_POWER_SETTLE_MS      50u

// Trackpad HIDF container header constants (matches AuroraMtpInput.h)
#define APPLE_MTP_FW_MAGIC             0x46444948u  // 'HIDF'
#define APPLE_MTP_FW_VERSION           1u
#define APPLE_MTP_FW_HDR_SIZE          20u
#define APPLE_MTP_FW_MAX_HDR           4096u
#define APPLE_MTP_FW_MAX_DATA          0x000E0000u
#define APPLE_MTP_FW_MAX_CONTAINER     (APPLE_MTP_FW_MAX_DATA + APPLE_MTP_FW_MAX_HDR)

// Pointer accumulation clamp: prevents signed INT32 overflow inside EDK2
// ConSplitter.c ((Delta * 0x10000) / Resolution).
#define APPLE_MTP_PTR_MAX_ACCUM        4096
#define APPLE_MTP_PTR_RESOLUTION       8u

//
// Shared UEFI -> Windows AppleMtpHid.sys preboot handoff contract
// (byte-for-byte identical to AppleMtpPrebootHandoff.h and AuroraMtpInput.h)
//
#define APPLE_MTP_HANDOFF_OFFSET         0x000F8000u
#define APPLE_MTP_HANDOFF_MAGIC          0x4850544Du  // 'MTPH'
#define APPLE_MTP_HANDOFF_VERSION        1u
#define APPLE_MTP_HANDOFF_MAX_INIT       4096u
#define APPLE_MTP_HANDOFF_FLAG_STM_READY (1u << 0)
#define APPLE_MTP_HANDOFF_FLAG_KB_READY  (1u << 1)
#define APPLE_MTP_HANDOFF_FLAG_MT_READY  (1u << 2)

typedef struct {
  UINT32  Magic;
  UINT32  Version;
  UINT32  Flags;
  UINT32  InitStreamLen;
  UINT8   TxSeq[APPLE_MTP_DC_MAX_IFACE];
  UINT32  Crc32;
  UINT32  Reserved;
  UINT8   InitStream[APPLE_MTP_HANDOFF_MAX_INIT];
} APPLE_MTP_PREBOOT_HANDOFF_RECORD;

//
// Portable UEFI SimpleTextInputEx constants (match MdePkg Protocol/SimpleTextInEx.h)
//
#define APPLE_MTP_SCAN_NULL              0x0000u
#define APPLE_MTP_SCAN_UP                0x0001u
#define APPLE_MTP_SCAN_DOWN              0x0002u
#define APPLE_MTP_SCAN_RIGHT             0x0003u
#define APPLE_MTP_SCAN_LEFT              0x0004u
#define APPLE_MTP_SCAN_HOME              0x0005u
#define APPLE_MTP_SCAN_END               0x0006u
#define APPLE_MTP_SCAN_INSERT            0x0007u
#define APPLE_MTP_SCAN_DELETE            0x0008u
#define APPLE_MTP_SCAN_PAGE_UP           0x0009u
#define APPLE_MTP_SCAN_PAGE_DOWN         0x000Au
#define APPLE_MTP_SCAN_F1                0x000Bu
#define APPLE_MTP_SCAN_F2                0x000Cu
#define APPLE_MTP_SCAN_F3                0x000Du
#define APPLE_MTP_SCAN_F4                0x000Eu
#define APPLE_MTP_SCAN_F5                0x000Fu
#define APPLE_MTP_SCAN_F6                0x0010u
#define APPLE_MTP_SCAN_F7                0x0011u
#define APPLE_MTP_SCAN_F8                0x0012u
#define APPLE_MTP_SCAN_F9                0x0013u
#define APPLE_MTP_SCAN_F10               0x0014u
#define APPLE_MTP_SCAN_F11               0x0015u
#define APPLE_MTP_SCAN_F12               0x0016u
#define APPLE_MTP_SCAN_ESC               0x0017u

#define APPLE_MTP_SHIFT_STATE_VALID      0x80000000u
#define APPLE_MTP_RIGHT_SHIFT_PRESSED    0x00000001u
#define APPLE_MTP_LEFT_SHIFT_PRESSED     0x00000002u
#define APPLE_MTP_RIGHT_CONTROL_PRESSED  0x00000004u
#define APPLE_MTP_LEFT_CONTROL_PRESSED   0x00000008u
#define APPLE_MTP_RIGHT_ALT_PRESSED      0x00000010u
#define APPLE_MTP_LEFT_ALT_PRESSED       0x00000020u
#define APPLE_MTP_RIGHT_LOGO_PRESSED     0x00000040u
#define APPLE_MTP_LEFT_LOGO_PRESSED      0x00000080u

#define APPLE_MTP_TOGGLE_STATE_VALID     0x80u
#define APPLE_MTP_KEY_STATE_EXPOSED      0x40u
#define APPLE_MTP_SCROLL_LOCK_ACTIVE     0x01u
#define APPLE_MTP_NUM_LOCK_ACTIVE        0x02u
#define APPLE_MTP_CAPS_LOCK_ACTIVE       0x04u

#define APPLE_MTP_KEY_QUEUE_CAP          32u
#define APPLE_MTP_REPEAT_DELAY_MS        400u
#define APPLE_MTP_REPEAT_INTERVAL_MS     50u

typedef struct {
  UINT16  ScanCode;
  CHAR16  UnicodeChar;
  UINT32  KeyShiftState;
  UINT8   KeyToggleState;
} APPLE_MTP_UEFI_KEY;

typedef struct {
  UINT8        Channel;
  UINT8        Sequence;
  UINT8        Interface;
  UINT16       BodyLength;
  const UINT8  *Body;
  UINT8        ReportType;
  UINT8        RequestType;
  UINT16       PayloadLength;
  UINT32       ReturnCode;
  const UINT8  *Payload;
} APPLE_MTP_DC_PACKET;

typedef struct {
  UINT8   Buffer[APPLE_MTP_DC_MAX_PACKET];
  UINT32  Length;
  UINT32  ExpectedLength;
} APPLE_MTP_DC_STREAM;

typedef struct {
  BOOLEAN  Present;
  UINT8    Interface;
  BOOLEAN  InitComplete;
  BOOLEAN  UsesReportIds;
  BOOLEAN  HasGpio;
  BOOLEAN  Enabled;
  BOOLEAN  Ready;
  UINT16   DescLength;
} APPLE_MTP_ENDPOINT;

typedef struct {
  BOOLEAN  Active;
  INT16    LastX;
  INT16    LastY;
  INT32    RemX;
  INT32    RemY;
  UINT8    PrevFingerCount;
  BOOLEAN  PhysicalDown;
  BOOLEAN  LatchedRightClick;

  // Tap-to-click 2-phase state for SimplePointer GetState()
  BOOLEAN  TapCandidate;
  UINT32   TapStartMs;
  INT16    TapStartX;
  INT16    TapStartY;
  BOOLEAN  TapPressPending;
  BOOLEAN  TapReleasePending;

  // Accumulated SimplePointer snapshot
  INT32    RelX;
  INT32    RelY;
  INT32    RelZ;
  BOOLEAN  LeftButton;
  BOOLEAN  RightButton;
  BOOLEAN  StateChanged;
  UINT32   TpReports;
} APPLE_MTP_POINTER_STATE;

typedef struct {
  APPLE_MTP_DC_STREAM  Stream;
  UINT8                TxSeq[APPLE_MTP_DC_MAX_IFACE];

  APPLE_MTP_ENDPOINT   Stm;
  APPLE_MTP_ENDPOINT   Keyboard;
  APPLE_MTP_ENDPOINT   MultiTouch;

  // Synchronous command ACK tracking during bring-up
  BOOLEAN              AckWaiting;
  UINT8                AckExpectedIface;
  UINT8                AckExpectedSeq;
  UINT8                AckExpectedCmd;
  BOOLEAN              AckReceived;
  UINT32               AckReturnCode;

  // Keyboard HID report state & repeat tracker
  UINT8                PrevKeys[6];
  UINT8                PrevModifiers;
  UINT8                HeldUsage;
  UINT8                HeldModifiers;
  UINT32               HeldStartMs;
  UINT32               LastRepeatMs;
  UINT8                ToggleState;

  // Circular UEFI keystroke queue
  APPLE_MTP_UEFI_KEY   Queue[APPLE_MTP_KEY_QUEUE_CAP];
  UINT32               QueueHead;
  UINT32               QueueCount;
  UINT32               QueueDropped;

  // MultiTouch trackpad -> EFI_SIMPLE_POINTER_PROTOCOL state
  APPLE_MTP_POINTER_STATE  Ptr;

  // Telemetry counters
  UINT32               PacketsRx;
  UINT32               FramingErrors;
  UINT32               KbReports;

  // Verbatim DockChannel 0xF0 INIT packets captured for 'MTPH' OS handoff
  UINT32               CapturedInitLen;
  UINT8                CapturedInit[APPLE_MTP_HANDOFF_MAX_INIT];
} APPLE_MTP_CONIN_CORE;

VOID
AppleMtpCoreInit (
  APPLE_MTP_CONIN_CORE  *Core
  );

UINT32
AppleMtpDcComputeChecksum (
  const UINT8  *Data,
  UINTN        Length
  );

BOOLEAN
AppleMtpBuildCommandPacket (
  UINT8        Sequence,
  UINT8        Interface,
  UINT8        ReportType,
  UINT8        RequestType,
  const UINT8  *Payload,
  UINTN        PayloadLength,
  UINT8        *OutBuf,
  UINTN        OutCap,
  UINTN        *OutLen
  );

BOOLEAN
AppleMtpStreamPushByte (
  APPLE_MTP_DC_STREAM  *Stream,
  UINT8                Byte,
  APPLE_MTP_DC_PACKET  *OutPacket,
  BOOLEAN              *OutReady
  );

VOID
AppleMtpStreamConsume (
  APPLE_MTP_DC_STREAM  *Stream
  );

BOOLEAN
AppleMtpHidUsesReportIds (
  const UINT8  *Descriptor,
  UINTN        Length,
  BOOLEAN      *UsesReportIds
  );

BOOLEAN
AppleMtpCoreFeedByte (
  APPLE_MTP_CONIN_CORE  *Core,
  UINT8                 Byte,
  UINT32                NowMs
  );

VOID
AppleMtpCoreDecodeKeyboardReport (
  APPLE_MTP_CONIN_CORE  *Core,
  const UINT8           *WireReport,
  UINTN                 WireLen,
  BOOLEAN               UsesReportIds,
  UINT32                NowMs
  );

VOID
AppleMtpCoreTickRepeat (
  APPLE_MTP_CONIN_CORE  *Core,
  UINT32                NowMs
  );

VOID
AppleMtpCoreResetQueue (
  APPLE_MTP_CONIN_CORE  *Core,
  BOOLEAN               ResetState
  );

VOID
AppleMtpCoreSetToggleState (
  APPLE_MTP_CONIN_CORE  *Core,
  UINT8                 KeyToggleState
  );

BOOLEAN
AppleMtpCoreHasKey (
  const APPLE_MTP_CONIN_CORE  *Core,
  BOOLEAN                     IncludePartial
  );

BOOLEAN
AppleMtpCorePopKey (
  APPLE_MTP_CONIN_CORE  *Core,
  APPLE_MTP_UEFI_KEY    *OutKey,
  BOOLEAN               IncludePartial
  );

BOOLEAN
AppleMtpCoreMatchKeyNotify (
  const APPLE_MTP_UEFI_KEY  *Registered,
  const APPLE_MTP_UEFI_KEY  *Incoming
  );

BOOLEAN
AppleMtpBuildPrebootHandoff (
  const APPLE_MTP_CONIN_CORE        *Core,
  APPLE_MTP_PREBOOT_HANDOFF_RECORD  *OutHandoff
  );

BOOLEAN
AppleMtpValidatePrebootHandoff (
  const APPLE_MTP_PREBOOT_HANDOFF_RECORD  *Handoff
  );

BOOLEAN
AppleMtpCoreAdoptHandoff (
  APPLE_MTP_CONIN_CORE                    *Core,
  const APPLE_MTP_PREBOOT_HANDOFF_RECORD  *Handoff
  );

BOOLEAN
AppleMtpCorePrepareFirmware (
  const UINT8  *Container,
  UINTN        ContainerLen,
  UINT8        TargetInterface,
  UINT8        *StagingOut,
  UINTN        StagingCap,
  UINTN        *OutPayloadLen
  );

BOOLEAN
AppleMtpCoreDecodeTrackpadReport (
  APPLE_MTP_CONIN_CORE  *Core,
  const UINT8           *WireReport,
  UINTN                 WireLen,
  UINT32                NowMs
  );

VOID
AppleMtpCoreResetPointer (
  APPLE_MTP_CONIN_CORE  *Core,
  BOOLEAN               ResetAnchor
  );

BOOLEAN
AppleMtpCoreHasPointerState (
  const APPLE_MTP_CONIN_CORE  *Core
  );

BOOLEAN
AppleMtpCorePopPointerState (
  APPLE_MTP_CONIN_CORE  *Core,
  INT32                 *OutRelX,
  INT32                 *OutRelY,
  INT32                 *OutRelZ,
  BOOLEAN               *OutLeftButton,
  BOOLEAN               *OutRightButton
  );

#endif
