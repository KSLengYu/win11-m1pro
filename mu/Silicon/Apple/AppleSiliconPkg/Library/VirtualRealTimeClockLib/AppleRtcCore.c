/** @file
  Portable Apple Silicon SPMI PMU RTC protocol, epoch/offset math, and
  Gregorian calendar core implementation.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AppleRtcCore.h"

#define APPLE_SPMI_POLL_LIMIT       1000u
#define APPLE_SPMI_POLL_STALL_US    10u
#define APPLE_SPMI_RX_DRAIN_LIMIT   16u

#define APPLE_RTC_SIGNED48_MIN      (-(1LL << 47))
#define APPLE_RTC_SIGNED48_MAX      ((1LL << 47) - 1LL)

static uint64_t
ReadLe48 (
  const uint8_t  Bytes[6]
  )
{
  return ((uint64_t)Bytes[0]) |
         ((uint64_t)Bytes[1] << 8) |
         ((uint64_t)Bytes[2] << 16) |
         ((uint64_t)Bytes[3] << 24) |
         ((uint64_t)Bytes[4] << 32) |
         ((uint64_t)Bytes[5] << 40);
}

static void
WriteLe48 (
  uint64_t  Value,
  uint8_t   OutBytes[6]
  )
{
  OutBytes[0] = (uint8_t)(Value & 0xFFu);
  OutBytes[1] = (uint8_t)((Value >> 8) & 0xFFu);
  OutBytes[2] = (uint8_t)((Value >> 16) & 0xFFu);
  OutBytes[3] = (uint8_t)((Value >> 24) & 0xFFu);
  OutBytes[4] = (uint8_t)((Value >> 32) & 0xFFu);
  OutBytes[5] = (uint8_t)((Value >> 40) & 0xFFu);
}

static uint64_t
ReadLe64 (
  const uint8_t  Bytes[8]
  )
{
  return ((uint64_t)Bytes[0]) |
         ((uint64_t)Bytes[1] << 8) |
         ((uint64_t)Bytes[2] << 16) |
         ((uint64_t)Bytes[3] << 24) |
         ((uint64_t)Bytes[4] << 32) |
         ((uint64_t)Bytes[5] << 40) |
         ((uint64_t)Bytes[6] << 48) |
         ((uint64_t)Bytes[7] << 56);
}

static void
WriteLe64 (
  uint64_t  Value,
  uint8_t   OutBytes[8]
  )
{
  OutBytes[0] = (uint8_t)(Value & 0xFFu);
  OutBytes[1] = (uint8_t)((Value >> 8) & 0xFFu);
  OutBytes[2] = (uint8_t)((Value >> 16) & 0xFFu);
  OutBytes[3] = (uint8_t)((Value >> 24) & 0xFFu);
  OutBytes[4] = (uint8_t)((Value >> 32) & 0xFFu);
  OutBytes[5] = (uint8_t)((Value >> 40) & 0xFFu);
  OutBytes[6] = (uint8_t)((Value >> 48) & 0xFFu);
  OutBytes[7] = (uint8_t)((Value >> 56) & 0xFFu);
}

static int64_t
SignExtend48 (
  uint64_t  Raw48
  )
{
  Raw48 &= 0xFFFFFFFFFFFFULL;
  if ((Raw48 & (1ULL << 47)) != 0ULL) {
    Raw48 |= ~0xFFFFFFFFFFFFULL;
  }

  return (int64_t)Raw48;
}

APPLE_SPMI_REG_PROFILE
AppleSpmiGetRegProfile (
  int32_t  SpmiGen
  )
{
  APPLE_SPMI_REG_PROFILE  Profile;

  if (SpmiGen >= 4) {
    Profile.StatusOffset = APPLE_SPMI_GEN4_STATUS_OFF;
    Profile.CmdOffset    = APPLE_SPMI_GEN4_CMD_OFF;
    Profile.ReplyOffset  = APPLE_SPMI_GEN4_REPLY_OFF;
    Profile.RxEmptyMask  = APPLE_SPMI_GEN4_RX_EMPTY_BIT;
    Profile.TxEmptyMask  = APPLE_SPMI_GEN4_TX_EMPTY_BIT;
    Profile.MinMmioSize  = APPLE_SPMI_GEN4_MMIO_MIN_SIZE;
  } else {
    Profile.StatusOffset = APPLE_SPMI_GEN1_STATUS_OFF;
    Profile.CmdOffset    = APPLE_SPMI_GEN1_CMD_OFF;
    Profile.ReplyOffset  = APPLE_SPMI_GEN1_REPLY_OFF;
    Profile.RxEmptyMask  = APPLE_SPMI_GEN1_RX_EMPTY_BIT;
    Profile.TxEmptyMask  = APPLE_SPMI_GEN1_TX_EMPTY_BIT;
    Profile.MinMmioSize  = APPLE_SPMI_GEN1_MMIO_MIN_SIZE;
  }

  return Profile;
}

static APPLE_RTC_STATUS
SpmiWaitTxEmpty (
  const APPLE_SPMI_MMIO_OPS     *Ops,
  void                          *Ctx,
  const APPLE_SPMI_REG_PROFILE  *Prof
  )
{
  uint32_t  Iter;

  for (Iter = 0; Iter < APPLE_SPMI_POLL_LIMIT; Iter++) {
    if ((Ops->Read32 (Ctx, Prof->StatusOffset) & Prof->TxEmptyMask) != 0u) {
      return APPLE_RTC_OK;
    }

    if (Ops->StallUs != NULL) {
      Ops->StallUs (Ctx, APPLE_SPMI_POLL_STALL_US);
    }
  }

  return APPLE_RTC_ERR_TIMEOUT;
}

static APPLE_RTC_STATUS
SpmiWaitRxNotEmpty (
  const APPLE_SPMI_MMIO_OPS     *Ops,
  void                          *Ctx,
  const APPLE_SPMI_REG_PROFILE  *Prof
  )
{
  uint32_t  Iter;

  for (Iter = 0; Iter < APPLE_SPMI_POLL_LIMIT; Iter++) {
    if ((Ops->Read32 (Ctx, Prof->StatusOffset) & Prof->RxEmptyMask) == 0u) {
      return APPLE_RTC_OK;
    }

    if (Ops->StallUs != NULL) {
      Ops->StallUs (Ctx, APPLE_SPMI_POLL_STALL_US);
    }
  }

  return APPLE_RTC_ERR_TIMEOUT;
}

static APPLE_RTC_STATUS
SpmiDrainStaleRx (
  const APPLE_SPMI_MMIO_OPS     *Ops,
  void                          *Ctx,
  const APPLE_SPMI_REG_PROFILE  *Prof
  )
{
  uint32_t  Iter;

  for (Iter = 0; Iter < APPLE_SPMI_RX_DRAIN_LIMIT; Iter++) {
    if ((Ops->Read32 (Ctx, Prof->StatusOffset) & Prof->RxEmptyMask) != 0u) {
      return APPLE_RTC_OK;
    }

    (void)Ops->Read32 (Ctx, Prof->ReplyOffset);
  }

  if ((Ops->Read32 (Ctx, Prof->StatusOffset) & Prof->RxEmptyMask) != 0u) {
    return APPLE_RTC_OK;
  }

  return APPLE_RTC_ERR_BUS_IO;
}

static APPLE_RTC_STATUS
SpmiRawCommand (
  const APPLE_SPMI_MMIO_OPS  *Ops,
  void                       *Ctx,
  int32_t                    SpmiGen,
  uint8_t                    SlaveId,
  uint8_t                    Opcode,
  uint16_t                   Extra,
  const uint8_t              *DataIn,
  size_t                     LenIn,
  uint8_t                    *DataOut,
  size_t                     LenOut
  )
{
  APPLE_SPMI_REG_PROFILE  Prof;
  APPLE_RTC_STATUS        Status;
  uint32_t                CmdWord;
  uint32_t                ReplyHeader;
  uint32_t                ParityMask;
  size_t                  Idx;

  if ((Ops == NULL) || (Ops->Read32 == NULL) || (Ops->Write32 == NULL)) {
    return APPLE_RTC_ERR_INVALID;
  }

  if (SlaveId > APPLE_SPMI_MAX_SLAVE_ID) {
    return APPLE_RTC_ERR_INVALID;
  }

  if ((LenIn > APPLE_SPMI_EXT_LONG_MAX_LEN) || (LenOut > APPLE_SPMI_EXT_LONG_MAX_LEN)) {
    return APPLE_RTC_ERR_INVALID;
  }

  if (((LenIn > 0u) && (DataIn == NULL)) || ((LenOut > 0u) && (DataOut == NULL))) {
    return APPLE_RTC_ERR_INVALID;
  }

  Prof = AppleSpmiGetRegProfile (SpmiGen);

  Status = SpmiWaitTxEmpty (Ops, Ctx, &Prof);
  if (Status != APPLE_RTC_OK) {
    return Status;
  }

  Status = SpmiDrainStaleRx (Ops, Ctx, &Prof);
  if (Status != APPLE_RTC_OK) {
    return Status;
  }

  CmdWord = ((uint32_t)Extra << 16) |
            APPLE_SPMI_CMD_ACTIVE_BIT |
            ((uint32_t)SlaveId << 8) |
            (uint32_t)Opcode;

  Ops->Write32 (Ctx, Prof.CmdOffset, CmdWord);

  for (Idx = 0; Idx < LenIn; ) {
    uint32_t  Word = 0u;
    size_t    Byte;

    for (Byte = 0; (Byte < 4u) && (Idx < LenIn); Byte++, Idx++) {
      Word |= ((uint32_t)DataIn[Idx]) << (Byte * 8u);
    }

    Ops->Write32 (Ctx, Prof.CmdOffset, Word);
  }

  Status = SpmiWaitRxNotEmpty (Ops, Ctx, &Prof);
  if (Status != APPLE_RTC_OK) {
    return Status;
  }

  ReplyHeader = Ops->Read32 (Ctx, Prof.ReplyOffset);
  if (((ReplyHeader & 0xFFu) != (uint32_t)Opcode) ||
      (((ReplyHeader >> 8) & 0x7Fu) != (uint32_t)SlaveId))
  {
    return APPLE_RTC_ERR_BUS_IO;
  }

  for (Idx = 0; Idx < LenOut; ) {
    uint32_t  Word;
    size_t    Byte;

    Status = SpmiWaitRxNotEmpty (Ops, Ctx, &Prof);
    if (Status != APPLE_RTC_OK) {
      return Status;
    }

    Word = Ops->Read32 (Ctx, Prof.ReplyOffset);
    for (Byte = 0; (Byte < 4u) && (Idx < LenOut); Byte++, Idx++) {
      DataOut[Idx] = (uint8_t)((Word >> (Byte * 8u)) & 0xFFu);
    }
  }

  ParityMask = (LenOut == 0u) ? 0u : ((1u << LenOut) - 1u);
  if (((ReplyHeader >> 16) & 0xFFFFu) != ParityMask) {
    return APPLE_RTC_ERR_BUS_IO;
  }

  if ((LenOut == 0u) && ((ReplyHeader & APPLE_SPMI_REPLY_ACK_BIT) == 0u)) {
    return APPLE_RTC_ERR_BUS_IO;
  }

  return APPLE_RTC_OK;
}

APPLE_RTC_STATUS
AppleSpmiExtReadLong (
  const APPLE_SPMI_MMIO_OPS  *Ops,
  void                       *Ctx,
  int32_t                    SpmiGen,
  uint8_t                    SlaveId,
  uint16_t                   RegAddr,
  uint8_t                    *OutBuf,
  size_t                     Len
  )
{
  if ((Len == 0u) || (Len > APPLE_SPMI_EXT_LONG_MAX_LEN) || (OutBuf == NULL)) {
    return APPLE_RTC_ERR_INVALID;
  }

  if ((uint32_t)RegAddr + (uint32_t)Len > 0x10000u) {
    return APPLE_RTC_ERR_INVALID;
  }

  return SpmiRawCommand (
           Ops,
           Ctx,
           SpmiGen,
           SlaveId,
           (uint8_t)(APPLE_SPMI_OPC_EXT_READL | (uint8_t)(Len - 1u)),
           RegAddr,
           NULL,
           0u,
           OutBuf,
           Len
           );
}

APPLE_RTC_STATUS
AppleSpmiExtWriteLong (
  const APPLE_SPMI_MMIO_OPS  *Ops,
  void                       *Ctx,
  int32_t                    SpmiGen,
  uint8_t                    SlaveId,
  uint16_t                   RegAddr,
  const uint8_t              *InBuf,
  size_t                     Len
  )
{
  if ((Len == 0u) || (Len > APPLE_SPMI_EXT_LONG_MAX_LEN) || (InBuf == NULL)) {
    return APPLE_RTC_ERR_INVALID;
  }

  if ((uint32_t)RegAddr + (uint32_t)Len > 0x10000u) {
    return APPLE_RTC_ERR_INVALID;
  }

  return SpmiRawCommand (
           Ops,
           Ctx,
           SpmiGen,
           SlaveId,
           (uint8_t)(APPLE_SPMI_OPC_EXT_WRITEL | (uint8_t)(Len - 1u)),
           RegAddr,
           InBuf,
           Len,
           NULL,
           0u
           );
}

APPLE_RTC_STATUS
AppleRtcDecodeOffset6 (
  const uint8_t  CounterBytes[APPLE_RTC_COUNTER_LEN],
  const uint8_t  OffsetBytes[APPLE_RTC_OFFSET_LEN_32K],
  uint64_t       *OutEpochSeconds
  )
{
  uint64_t  Counter48;
  int64_t   Offset32k;
  int64_t   Ticks65536;
  uint64_t  EpochSeconds;

  if ((CounterBytes == NULL) || (OffsetBytes == NULL) || (OutEpochSeconds == NULL)) {
    return APPLE_RTC_ERR_INVALID;
  }

  Counter48 = ReadLe48 (CounterBytes);
  Offset32k = SignExtend48 (ReadLe48 (OffsetBytes));

  //
  // Counter48 is in [0, 2^48 - 1] and Offset32k is in [-2^47, 2^47 - 1].
  // Offset32k * 2 + Counter48 fits comfortably in signed 64-bit without overflow.
  //
  Ticks65536 = (int64_t)Counter48 + (Offset32k * 2LL);
  if (Ticks65536 < 0) {
    return APPLE_RTC_ERR_RANGE;
  }

  EpochSeconds = ((uint64_t)Ticks65536) >> 16;
  if (EpochSeconds > APPLE_RTC_MAX_EPOCH) {
    return APPLE_RTC_ERR_RANGE;
  }

  *OutEpochSeconds = EpochSeconds;
  return APPLE_RTC_OK;
}

APPLE_RTC_STATUS
AppleRtcEncodeOffset6 (
  uint64_t       TargetEpochSeconds,
  const uint8_t  CounterBytes[APPLE_RTC_COUNTER_LEN],
  uint8_t        OutOffsetBytes[APPLE_RTC_OFFSET_LEN_32K]
  )
{
  uint64_t  Counter48;
  int64_t   Target32k;
  int64_t   Counter32k;
  int64_t   Offset32k;

  if ((CounterBytes == NULL) || (OutOffsetBytes == NULL)) {
    return APPLE_RTC_ERR_INVALID;
  }

  if (TargetEpochSeconds > APPLE_RTC_MAX_EPOCH) {
    return APPLE_RTC_ERR_RANGE;
  }

  Counter48  = ReadLe48 (CounterBytes);
  Counter32k = (int64_t)(Counter48 >> 1);
  Target32k  = (int64_t)(TargetEpochSeconds << 15);
  Offset32k  = Target32k - Counter32k;

  if ((Offset32k < APPLE_RTC_SIGNED48_MIN) || (Offset32k > APPLE_RTC_SIGNED48_MAX)) {
    return APPLE_RTC_ERR_RANGE;
  }

  WriteLe48 ((uint64_t)Offset32k & 0xFFFFFFFFFFFFULL, OutOffsetBytes);
  return APPLE_RTC_OK;
}

APPLE_RTC_STATUS
AppleRtcDecodeOffset8 (
  const uint8_t  CounterBytes[APPLE_RTC_COUNTER_LEN],
  const uint8_t  OffsetBytes[APPLE_RTC_OFFSET_LEN_SEC],
  uint64_t       *OutEpochSeconds
  )
{
  uint64_t  CounterSecs;
  uint64_t  RawOffset;
  int64_t   SignedOffset;
  int64_t   Combined;

  if ((CounterBytes == NULL) || (OffsetBytes == NULL) || (OutEpochSeconds == NULL)) {
    return APPLE_RTC_ERR_INVALID;
  }

  RawOffset = ReadLe64 (OffsetBytes);
  if (RawOffset == 0ULL) {
    return APPLE_RTC_ERR_UNINITIALIZED;
  }

  CounterSecs  = ReadLe48 (CounterBytes) >> 16; // max 2^32 - 1
  SignedOffset = (int64_t)RawOffset;

  if (SignedOffset > (INT64_MAX - (int64_t)CounterSecs)) {
    return APPLE_RTC_ERR_RANGE;
  }

  Combined = SignedOffset + (int64_t)CounterSecs;
  if ((Combined < 0) || ((uint64_t)Combined > APPLE_RTC_MAX_EPOCH)) {
    return APPLE_RTC_ERR_RANGE;
  }

  *OutEpochSeconds = (uint64_t)Combined;
  return APPLE_RTC_OK;
}

APPLE_RTC_STATUS
AppleRtcEncodeOffset8 (
  uint64_t       TargetEpochSeconds,
  const uint8_t  CounterBytes[APPLE_RTC_COUNTER_LEN],
  uint8_t        OutOffsetBytes[APPLE_RTC_OFFSET_LEN_SEC]
  )
{
  uint64_t  RoundedCounterSecs;
  int64_t   OffsetSecs;

  if ((CounterBytes == NULL) || (OutOffsetBytes == NULL)) {
    return APPLE_RTC_ERR_INVALID;
  }

  if (TargetEpochSeconds > APPLE_RTC_MAX_EPOCH) {
    return APPLE_RTC_ERR_RANGE;
  }

  RoundedCounterSecs = (ReadLe48 (CounterBytes) + 0x8000ULL) >> 16;
  OffsetSecs         = (int64_t)TargetEpochSeconds - (int64_t)RoundedCounterSecs;

  WriteLe64 ((uint64_t)OffsetSecs, OutOffsetBytes);
  return APPLE_RTC_OK;
}

APPLE_RTC_STATUS
AppleRtcValidatePmuConfig (
  const APPLE_RTC_PMU_CONFIG  *Cfg
  )
{
  if (Cfg == NULL) {
    return APPLE_RTC_ERR_INVALID;
  }

  if (Cfg->SlaveId > APPLE_SPMI_MAX_SLAVE_ID) {
    return APPLE_RTC_ERR_INVALID;
  }

  if ((Cfg->ClockOffsetLen != APPLE_RTC_OFFSET_LEN_32K) &&
      (Cfg->ClockOffsetLen != APPLE_RTC_OFFSET_LEN_SEC))
  {
    return APPLE_RTC_ERR_INVALID;
  }

  if (((uint32_t)Cfg->RtcCounterReg + APPLE_RTC_COUNTER_LEN) > 0x10000u) {
    return APPLE_RTC_ERR_INVALID;
  }

  if (((uint32_t)Cfg->ClockOffsetReg + (uint32_t)Cfg->ClockOffsetLen) > 0x10000u) {
    return APPLE_RTC_ERR_INVALID;
  }

  return APPLE_RTC_OK;
}

APPLE_RTC_STATUS
AppleRtcSpmiReadEpoch (
  const APPLE_SPMI_MMIO_OPS   *Ops,
  void                        *Ctx,
  const APPLE_RTC_PMU_CONFIG  *Cfg,
  uint64_t                    *OutEpochSeconds
  )
{
  APPLE_RTC_STATUS  Status;
  uint8_t           CounterBytes[APPLE_RTC_COUNTER_LEN];
  uint8_t           OffsetBytes[APPLE_RTC_OFFSET_LEN_SEC];
  uint64_t          EpochSeconds;

  if ((Ops == NULL) || (Cfg == NULL) || (OutEpochSeconds == NULL)) {
    return APPLE_RTC_ERR_INVALID;
  }

  Status = AppleRtcValidatePmuConfig (Cfg);
  if (Status != APPLE_RTC_OK) {
    return Status;
  }

  Status = AppleSpmiExtReadLong (
             Ops,
             Ctx,
             Cfg->SpmiGen,
             Cfg->SlaveId,
             Cfg->RtcCounterReg,
             CounterBytes,
             APPLE_RTC_COUNTER_LEN
             );
  if (Status != APPLE_RTC_OK) {
    return Status;
  }

  Status = AppleSpmiExtReadLong (
             Ops,
             Ctx,
             Cfg->SpmiGen,
             Cfg->SlaveId,
             Cfg->ClockOffsetReg,
             OffsetBytes,
             Cfg->ClockOffsetLen
             );
  if (Status != APPLE_RTC_OK) {
    return Status;
  }

  if (Cfg->ClockOffsetLen == APPLE_RTC_OFFSET_LEN_32K) {
    Status = AppleRtcDecodeOffset6 (CounterBytes, OffsetBytes, &EpochSeconds);
  } else {
    Status = AppleRtcDecodeOffset8 (CounterBytes, OffsetBytes, &EpochSeconds);
  }

  if (Status != APPLE_RTC_OK) {
    return Status;
  }

  if (EpochSeconds < APPLE_RTC_MIN_HW_EPOCH) {
    return APPLE_RTC_ERR_UNINITIALIZED;
  }

  if (EpochSeconds > APPLE_RTC_MAX_HW_EPOCH) {
    return APPLE_RTC_ERR_RANGE;
  }

  *OutEpochSeconds = EpochSeconds;
  return APPLE_RTC_OK;
}

APPLE_RTC_STATUS
AppleRtcSpmiWriteEpoch (
  const APPLE_SPMI_MMIO_OPS   *Ops,
  void                        *Ctx,
  const APPLE_RTC_PMU_CONFIG  *Cfg,
  uint64_t                    TargetEpochSeconds
  )
{
  APPLE_RTC_STATUS  Status;
  uint8_t           CounterBytes[APPLE_RTC_COUNTER_LEN];
  uint8_t           OffsetBytes[APPLE_RTC_OFFSET_LEN_SEC];

  if ((Ops == NULL) || (Cfg == NULL)) {
    return APPLE_RTC_ERR_INVALID;
  }

  Status = AppleRtcValidatePmuConfig (Cfg);
  if (Status != APPLE_RTC_OK) {
    return Status;
  }

  Status = AppleSpmiExtReadLong (
             Ops,
             Ctx,
             Cfg->SpmiGen,
             Cfg->SlaveId,
             Cfg->RtcCounterReg,
             CounterBytes,
             APPLE_RTC_COUNTER_LEN
             );
  if (Status != APPLE_RTC_OK) {
    return Status;
  }

  if (Cfg->ClockOffsetLen == APPLE_RTC_OFFSET_LEN_32K) {
    Status = AppleRtcEncodeOffset6 (TargetEpochSeconds, CounterBytes, OffsetBytes);
  } else {
    Status = AppleRtcEncodeOffset8 (TargetEpochSeconds, CounterBytes, OffsetBytes);
  }

  if (Status != APPLE_RTC_OK) {
    return Status;
  }

  return AppleSpmiExtWriteLong (
           Ops,
           Ctx,
           Cfg->SpmiGen,
           Cfg->SlaveId,
           Cfg->ClockOffsetReg,
           OffsetBytes,
           Cfg->ClockOffsetLen
           );
}

bool
AppleRtcIsLeapYear (
  uint16_t  Year
  )
{
  return (((Year % 4u) == 0u) && ((Year % 100u) != 0u)) || ((Year % 400u) == 0u);
}

uint8_t
AppleRtcDaysInMonth (
  uint16_t  Year,
  uint8_t   Month
  )
{
  static const uint8_t  kDays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

  if ((Month < 1u) || (Month > 12u)) {
    return 0u;
  }

  if ((Month == 2u) && AppleRtcIsLeapYear (Year)) {
    return 29u;
  }

  return kDays[Month - 1u];
}

bool
AppleRtcIsValidTime (
  const APPLE_RTC_TIME  *Time
  )
{
  if (Time == NULL) {
    return false;
  }

  if ((Time->Year < 1970u) || (Time->Year > 9999u)) {
    return false;
  }

  if ((Time->Month < 1u) || (Time->Month > 12u)) {
    return false;
  }

  if ((Time->Day < 1u) || (Time->Day > AppleRtcDaysInMonth (Time->Year, Time->Month))) {
    return false;
  }

  if ((Time->Hour > 23u) || (Time->Minute > 59u) || (Time->Second > 59u)) {
    return false;
  }

  if (Time->Nanosecond > 999999999u) {
    return false;
  }

  return true;
}

APPLE_RTC_STATUS
AppleRtcEpochToTime (
  uint64_t        EpochSeconds,
  uint32_t        Nanosecond,
  APPLE_RTC_TIME  *OutTime
  )
{
  uint64_t  Days;
  uint64_t  RemSec;
  int64_t   Z;
  int64_t   Era;
  uint64_t  Doe;
  uint64_t  Yoe;
  int64_t   Y;
  uint64_t  Doy;
  uint64_t  Mp;
  uint64_t  D;
  uint64_t  M;

  if ((OutTime == NULL) || (EpochSeconds > APPLE_RTC_MAX_EPOCH) || (Nanosecond > 999999999u)) {
    return APPLE_RTC_ERR_INVALID;
  }

  Days   = EpochSeconds / 86400ULL;
  RemSec = EpochSeconds % 86400ULL;

  //
  // Howard Hinnant's civil-from-days conversion (exact for all proleptic
  // Gregorian dates 1970-01-01 through 9999-12-31).
  //
  Z   = (int64_t)Days + 719468LL;
  Era = (Z >= 0 ? Z : (Z - 146096LL)) / 146097LL;
  Doe = (uint64_t)(Z - Era * 146097LL);
  Yoe = (Doe - (Doe / 1460ULL) + (Doe / 36524ULL) - (Doe / 146096ULL)) / 365ULL;
  Y   = (int64_t)Yoe + Era * 400LL;
  Doy = Doe - (365ULL * Yoe + (Yoe / 4ULL) - (Yoe / 100ULL));
  Mp  = (5ULL * Doy + 2ULL) / 153ULL;
  D   = Doy - ((153ULL * Mp + 2ULL) / 5ULL) + 1ULL;
  M   = (Mp < 10ULL) ? (Mp + 3ULL) : (Mp - 9ULL);
  if (M <= 2ULL) {
    Y += 1LL;
  }

  if ((Y < 1970LL) || (Y > 9999LL)) {
    return APPLE_RTC_ERR_RANGE;
  }

  OutTime->Year       = (uint16_t)Y;
  OutTime->Month      = (uint8_t)M;
  OutTime->Day        = (uint8_t)D;
  OutTime->Hour       = (uint8_t)(RemSec / 3600ULL);
  OutTime->Minute     = (uint8_t)((RemSec % 3600ULL) / 60ULL);
  OutTime->Second     = (uint8_t)(RemSec % 60ULL);
  OutTime->Nanosecond = Nanosecond;
  return APPLE_RTC_OK;
}

APPLE_RTC_STATUS
AppleRtcTimeToEpoch (
  const APPLE_RTC_TIME  *Time,
  uint64_t              *OutEpochSeconds
  )
{
  int64_t   Y;
  uint64_t  M;
  uint64_t  D;
  int64_t   Era;
  uint64_t  Yoe;
  uint64_t  Doy;
  uint64_t  Doe;
  int64_t   Days;

  if ((Time == NULL) || (OutEpochSeconds == NULL) || !AppleRtcIsValidTime (Time)) {
    return APPLE_RTC_ERR_INVALID;
  }

  Y = (int64_t)Time->Year;
  M = (uint64_t)Time->Month;
  D = (uint64_t)Time->Day;

  if (M <= 2ULL) {
    Y -= 1LL;
  }

  Era  = (Y >= 0 ? Y : (Y - 399LL)) / 400LL;
  Yoe  = (uint64_t)(Y - Era * 400LL);
  Doy  = (153ULL * (M > 2ULL ? (M - 3ULL) : (M + 9ULL)) + 2ULL) / 5ULL + D - 1ULL;
  Doe  = Yoe * 365ULL + (Yoe / 4ULL) - (Yoe / 100ULL) + Doy;
  Days = Era * 146097LL + (int64_t)Doe - 719468LL;

  if (Days < 0) {
    return APPLE_RTC_ERR_RANGE;
  }

  *OutEpochSeconds = ((uint64_t)Days * 86400ULL) +
                     ((uint64_t)Time->Hour * 3600ULL) +
                     ((uint64_t)Time->Minute * 60ULL) +
                     (uint64_t)Time->Second;
  return APPLE_RTC_OK;
}

bool
AppleRtcIsValidTimeZone (
  int16_t  TimeZone
  )
{
  return (TimeZone == APPLE_RTC_UNSPECIFIED_TIMEZONE) ||
         ((TimeZone >= APPLE_RTC_MIN_TIMEZONE) && (TimeZone <= APPLE_RTC_MAX_TIMEZONE));
}

bool
AppleRtcIsValidDaylight (
  uint8_t  Daylight
  )
{
  return (Daylight & (uint8_t)~(APPLE_RTC_DAYLIGHT_ADJUST | APPLE_RTC_DAYLIGHT_IN_DAYLIGHT)) == 0u;
}

APPLE_RTC_STATUS
AppleRtcUtcToLocalEpoch (
  uint64_t  UtcEpochSeconds,
  int16_t   TimeZone,
  uint8_t   Daylight,
  uint64_t  *OutLocalEpochSeconds
  )
{
  int64_t  Adjusted;

  if ((OutLocalEpochSeconds == NULL) ||
      (UtcEpochSeconds > APPLE_RTC_MAX_EPOCH) ||
      !AppleRtcIsValidTimeZone (TimeZone) ||
      !AppleRtcIsValidDaylight (Daylight))
  {
    return APPLE_RTC_ERR_INVALID;
  }

  Adjusted = (int64_t)UtcEpochSeconds;

  //
  // Match ArmPlatformPkg/Library/PL031RealTimeClockLib:
  // TimeZone already reflects DST when specified; apply the 1-hour DST
  // shift only when TimeZone is EFI_UNSPECIFIED_TIMEZONE.
  //
  if (TimeZone != APPLE_RTC_UNSPECIFIED_TIMEZONE) {
    Adjusted += (int64_t)TimeZone * 60LL;
  } else if ((Daylight & APPLE_RTC_DAYLIGHT_IN_DAYLIGHT) != 0u) {
    Adjusted += 3600LL;
  }

  if ((Adjusted < 0) || ((uint64_t)Adjusted > APPLE_RTC_MAX_EPOCH)) {
    return APPLE_RTC_ERR_RANGE;
  }

  *OutLocalEpochSeconds = (uint64_t)Adjusted;
  return APPLE_RTC_OK;
}

APPLE_RTC_STATUS
AppleRtcLocalToUtcEpoch (
  uint64_t  LocalEpochSeconds,
  int16_t   TimeZone,
  uint8_t   Daylight,
  uint64_t  *OutUtcEpochSeconds
  )
{
  int64_t  Adjusted;

  if ((OutUtcEpochSeconds == NULL) ||
      (LocalEpochSeconds > APPLE_RTC_MAX_EPOCH) ||
      !AppleRtcIsValidTimeZone (TimeZone) ||
      !AppleRtcIsValidDaylight (Daylight))
  {
    return APPLE_RTC_ERR_INVALID;
  }

  Adjusted = (int64_t)LocalEpochSeconds;

  if (TimeZone != APPLE_RTC_UNSPECIFIED_TIMEZONE) {
    Adjusted -= (int64_t)TimeZone * 60LL;
  } else if ((Daylight & APPLE_RTC_DAYLIGHT_IN_DAYLIGHT) != 0u) {
    Adjusted -= 3600LL;
  }

  if ((Adjusted < 0) || ((uint64_t)Adjusted > APPLE_RTC_MAX_EPOCH)) {
    return APPLE_RTC_ERR_RANGE;
  }

  *OutUtcEpochSeconds = (uint64_t)Adjusted;
  return APPLE_RTC_OK;
}

APPLE_RTC_STATUS
AppleRtcComputeNow (
  uint64_t  BaseEpochSeconds,
  uint64_t  BaseCounter,
  uint64_t  NowCounter,
  uint32_t  CounterFreq,
  uint64_t  *OutEpochSeconds,
  uint32_t  *OutNanosecond
  )
{
  uint64_t  DeltaTicks;
  uint64_t  ElapsedSeconds;
  uint64_t  RemTicks;
  uint64_t  EpochSeconds;
  uint32_t  Nanosecond;

  if ((CounterFreq == 0u) || (OutEpochSeconds == NULL) || (OutNanosecond == NULL)) {
    return APPLE_RTC_ERR_INVALID;
  }

  if (BaseEpochSeconds > APPLE_RTC_MAX_EPOCH) {
    return APPLE_RTC_ERR_RANGE;
  }

  DeltaTicks     = (NowCounter >= BaseCounter) ? (NowCounter - BaseCounter) : 0ULL;
  ElapsedSeconds = DeltaTicks / (uint64_t)CounterFreq;
  RemTicks       = DeltaTicks % (uint64_t)CounterFreq;

  if (ElapsedSeconds > (APPLE_RTC_MAX_EPOCH - BaseEpochSeconds)) {
    return APPLE_RTC_ERR_RANGE;
  }

  EpochSeconds = BaseEpochSeconds + ElapsedSeconds;

  //
  // CounterFreq is uint32_t (<= 4.29e9), so RemTicks < 4.29e9 and
  // RemTicks * 1,000,000,000ULL <= 4.29e18 < UINT64_MAX (no overflow).
  //
  Nanosecond = (uint32_t)((RemTicks * 1000000000ULL) / (uint64_t)CounterFreq);
  if (Nanosecond > 999999999u) {
    Nanosecond = 999999999u;
  }

  *OutEpochSeconds = EpochSeconds;
  *OutNanosecond   = Nanosecond;
  return APPLE_RTC_OK;
}
