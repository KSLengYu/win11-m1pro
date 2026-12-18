/*
 * Host test (ASan/UBSan) for Silicon/Apple/AppleSiliconPkg/Library/VirtualRealTimeClockLib/AppleRtcCore.{h,c}.
 *
 * Covers every failure mode identified before implementation:
 *  - Gen 1 vs Gen 4 Apple SPMI register offsets and FIFO masks
 *  - TX busy wait, stale RX FIFO drain, RX timeout, short reply, bad parity,
 *    mismatched opcode/slave_id, missing write ACK, invalid slave/len/reg
 *  - 6-byte Abbey/Sera/Stowe/Maverick/Chapel (J813) signed 48-bit 1/32768 s
 *    offset decode (positive & negative sign extension) and SetTime round-trip
 *  - 8-byte Baku whole-second offset decode, unset=0 rejection, SetTime rounding
 *  - Uninitialized / pre-2020 hardware epoch rejection
 *  - Gregorian calendar leap years (2000, 2024, 2028), non-leap century (2100),
 *    year rollover, Y2038+, max UEFI year 9999, invalid dates (Day=0, Feb 29
 *    on non-leap, Year=1969/10000)
 *  - Monotonic advancement, backward-counter clamp (no underflow), nanosecond
 *    accuracy without 64-bit overflow, zero frequency rejection
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "AppleRtcCore.h"

typedef struct {
  int32_t   Gen;
  uint8_t   SlaveRegs[16][65536];
  uint32_t  RxFifo[32];
  size_t    RxHead;
  size_t    RxTail;
  uint32_t  TxBusyReads;
  uint32_t  RxDelayReads;
  bool      DropReply;
  bool      CorruptOpcode;
  bool      CorruptSlave;
  bool      CorruptParity;
  bool      DropWriteAck;
  bool      TruncateReply;
  uint32_t  PendingWriteWords;
  uint8_t   PendingWriteSlave;
  uint16_t  PendingWriteReg;
  size_t    PendingWriteLen;
  size_t    PendingWritePos;
  uint8_t   PendingWriteBuf[8];
  uint8_t   PendingWriteOpc;
  uint32_t  StallCalls;
} MOCK_SPMI;

static void
MockRxPush (
  MOCK_SPMI  *M,
  uint32_t   Word
  )
{
  assert (M->RxTail < 32u);
  M->RxFifo[M->RxTail++] = Word;
}

static uint32_t
MockRead32 (
  void      *Ctx,
  uint32_t  Offset
  )
{
  MOCK_SPMI               *M = (MOCK_SPMI *)Ctx;
  APPLE_SPMI_REG_PROFILE  P  = AppleSpmiGetRegProfile (M->Gen);

  if (Offset == P.StatusOffset) {
    uint32_t  Status = 0u;

    if (M->TxBusyReads > 0u) {
      M->TxBusyReads--;
    } else {
      Status |= P.TxEmptyMask;
    }

    if (M->RxHead >= M->RxTail) {
      Status |= P.RxEmptyMask;
    } else if (M->RxDelayReads > 0u) {
      if ((Status & P.TxEmptyMask) != 0u) {
        M->RxDelayReads--;
      }

      Status |= P.RxEmptyMask;
    }

    return Status;
  }

  if (Offset == P.ReplyOffset) {
    assert (M->RxHead < M->RxTail);
    return M->RxFifo[M->RxHead++];
  }

  assert (0 && "unexpected SPMI MMIO read offset");
  return 0u;
}

static void
MockWrite32 (
  void      *Ctx,
  uint32_t  Offset,
  uint32_t  Value
  )
{
  MOCK_SPMI               *M = (MOCK_SPMI *)Ctx;
  APPLE_SPMI_REG_PROFILE  P  = AppleSpmiGetRegProfile (M->Gen);

  assert (Offset == P.CmdOffset);

  if (M->PendingWriteWords > 0u) {
    size_t  Byte;

    for (Byte = 0; (Byte < 4u) && (M->PendingWritePos < M->PendingWriteLen); Byte++) {
      M->PendingWriteBuf[M->PendingWritePos++] = (uint8_t)((Value >> (Byte * 8u)) & 0xFFu);
    }

    M->PendingWriteWords--;
    if (M->PendingWriteWords == 0u) {
      size_t    i;
      uint32_t  Reply;

      for (i = 0; i < M->PendingWriteLen; i++) {
        M->SlaveRegs[M->PendingWriteSlave][M->PendingWriteReg + i] = M->PendingWriteBuf[i];
      }

      if (!M->DropReply) {
        Reply = ((uint32_t)M->PendingWriteSlave << 8) | (uint32_t)M->PendingWriteOpc;
        if (!M->DropWriteAck) {
          Reply |= APPLE_SPMI_REPLY_ACK_BIT;
        }

        if (M->CorruptOpcode) {
          Reply ^= 1u;
        }

        if (M->CorruptSlave) {
          Reply ^= (1u << 8);
        }

        MockRxPush (M, Reply);
      }
    }

    return;
  }

  // Command word
  uint8_t   Opc     = (uint8_t)(Value & 0xFFu);
  uint8_t   Slave   = (uint8_t)((Value >> 8) & 0x7Fu);
  uint16_t  RegAddr = (uint16_t)(Value >> 16);

  assert ((Value & APPLE_SPMI_CMD_ACTIVE_BIT) != 0u);
  assert (Slave <= APPLE_SPMI_MAX_SLAVE_ID);

  if ((Opc & 0xF8u) == APPLE_SPMI_OPC_EXT_READL) {
    size_t    Len = (size_t)((Opc & 0x07u) + 1u);
    uint32_t  Parity;
    uint32_t  Header;
    size_t    i;

    if (M->DropReply) {
      return;
    }

    Parity = (1u << Len) - 1u;
    if (M->CorruptParity) {
      Parity ^= 1u;
    }

    Header = (Parity << 16) | ((uint32_t)Slave << 8) | (uint32_t)Opc;
    if (M->CorruptOpcode) {
      Header ^= 1u;
    }

    if (M->CorruptSlave) {
      Header ^= (1u << 8);
    }

    MockRxPush (M, Header);

    for (i = 0; i < Len; i += 4u) {
      uint32_t  Word = 0u;
      size_t    b;

      if (M->TruncateReply && (i > 0u)) {
        break;
      }

      for (b = 0; (b < 4u) && ((i + b) < Len); b++) {
        Word |= ((uint32_t)M->SlaveRegs[Slave][RegAddr + i + b]) << (b * 8u);
      }

      MockRxPush (M, Word);
    }
  } else if ((Opc & 0xF8u) == APPLE_SPMI_OPC_EXT_WRITEL) {
    size_t  Len = (size_t)((Opc & 0x07u) + 1u);

    M->PendingWriteSlave = Slave;
    M->PendingWriteReg   = RegAddr;
    M->PendingWriteLen   = Len;
    M->PendingWritePos   = 0u;
    M->PendingWriteOpc   = Opc;
    M->PendingWriteWords = (uint32_t)((Len + 3u) / 4u);
  } else {
    assert (0 && "unexpected SPMI opcode");
  }
}

static void
MockStallUs (
  void      *Ctx,
  uint32_t  Us
  )
{
  MOCK_SPMI  *M = (MOCK_SPMI *)Ctx;

  (void)Us;
  M->StallCalls++;
}

static const APPLE_SPMI_MMIO_OPS  kMockOps = {
  MockRead32,
  MockWrite32,
  MockStallUs
};

static void
WriteLe48Test (
  uint64_t  Val,
  uint8_t   Out[6]
  )
{
  for (size_t i = 0; i < 6; i++) {
    Out[i] = (uint8_t)((Val >> (i * 8u)) & 0xFFu);
  }
}

static void
WriteLe64Test (
  uint64_t  Val,
  uint8_t   Out[8]
  )
{
  for (size_t i = 0; i < 8; i++) {
    Out[i] = (uint8_t)((Val >> (i * 8u)) & 0xFFu);
  }
}

static void
TestSpmiProfilesAndErrors (
  void
  )
{
  APPLE_SPMI_REG_PROFILE  P1 = AppleSpmiGetRegProfile (-1);
  APPLE_SPMI_REG_PROFILE  P3 = AppleSpmiGetRegProfile (3);
  APPLE_SPMI_REG_PROFILE  P4 = AppleSpmiGetRegProfile (4);
  MOCK_SPMI               M;
  uint8_t                 Buf[8];

  assert (P1.StatusOffset == 0x00u && P1.CmdOffset == 0x04u && P1.ReplyOffset == 0x08u);
  assert (P1.RxEmptyMask == (1u << 24) && P1.TxEmptyMask == (1u << 8));
  assert (P3.StatusOffset == 0x00u);
  assert (P4.StatusOffset == 0x200u && P4.CmdOffset == 0x210u && P4.ReplyOffset == 0x220u);
  assert (P4.RxEmptyMask == (1u << 30) && P4.TxEmptyMask == (1u << 14));
  assert (P4.MinMmioSize == 0x224u);

  // Parameter validation
  memset (&M, 0, sizeof (M));
  assert (AppleSpmiExtReadLong (NULL, &M, 4, 0, 0x2002, Buf, 6) == APPLE_RTC_ERR_INVALID);
  assert (AppleSpmiExtReadLong (&kMockOps, &M, 4, 16, 0x2002, Buf, 6) == APPLE_RTC_ERR_INVALID);
  assert (AppleSpmiExtReadLong (&kMockOps, &M, 4, 0, 0x2002, Buf, 0) == APPLE_RTC_ERR_INVALID);
  assert (AppleSpmiExtReadLong (&kMockOps, &M, 4, 0, 0x2002, Buf, 9) == APPLE_RTC_ERR_INVALID);
  assert (AppleSpmiExtReadLong (&kMockOps, &M, 4, 0, 0xFFFC, Buf, 6) == APPLE_RTC_ERR_INVALID);
  assert (AppleSpmiExtWriteLong (&kMockOps, &M, 4, 0, 0x2100, Buf, 0) == APPLE_RTC_ERR_INVALID);
  assert (AppleSpmiExtWriteLong (&kMockOps, &M, 4, 0, 0xFFFC, Buf, 6) == APPLE_RTC_ERR_INVALID);

  // Stale RX FIFO drain + TX busy wait succeeds (2 leftover words drained before command)
  memset (&M, 0, sizeof (M));
  M.Gen = 4;
  M.SlaveRegs[0xE][0x2002] = 0x11;
  M.SlaveRegs[0xE][0x2003] = 0x22;
  MockRxPush (&M, 0xDEADBEEFu);
  MockRxPush (&M, 0xCAFEBABEu);
  M.TxBusyReads = 3;
  assert (AppleSpmiExtReadLong (&kMockOps, &M, 4, 0xE, 0x2002, Buf, 2) == APPLE_RTC_OK);
  assert (Buf[0] == 0x11 && Buf[1] == 0x22);
  assert (M.StallCalls == 3u);

  // Delayed RX reply wait succeeds
  memset (&M, 0, sizeof (M));
  M.Gen = 4;
  M.SlaveRegs[0xE][0x2002] = 0x33;
  M.SlaveRegs[0xE][0x2003] = 0x44;
  M.RxDelayReads = 4;
  assert (AppleSpmiExtReadLong (&kMockOps, &M, 4, 0xE, 0x2002, Buf, 2) == APPLE_RTC_OK);
  assert (Buf[0] == 0x33 && Buf[1] == 0x44);
  assert (M.StallCalls == 4u);

  // RX timeout when hardware drops reply
  memset (&M, 0, sizeof (M));
  M.Gen       = 4;
  M.DropReply = true;
  assert (AppleSpmiExtReadLong (&kMockOps, &M, 4, 0xE, 0x2002, Buf, 6) == APPLE_RTC_ERR_TIMEOUT);

  // TX busy timeout
  memset (&M, 0, sizeof (M));
  M.Gen         = 1;
  M.TxBusyReads = 5000u;
  assert (AppleSpmiExtReadLong (&kMockOps, &M, 1, 0xE, 0x2002, Buf, 6) == APPLE_RTC_ERR_TIMEOUT);

  // Mismatched opcode / slave / parity / truncated reply
  memset (&M, 0, sizeof (M));
  M.Gen           = 4;
  M.CorruptOpcode = true;
  assert (AppleSpmiExtReadLong (&kMockOps, &M, 4, 0xE, 0x2002, Buf, 6) == APPLE_RTC_ERR_BUS_IO);

  memset (&M, 0, sizeof (M));
  M.Gen          = 4;
  M.CorruptSlave = true;
  assert (AppleSpmiExtReadLong (&kMockOps, &M, 4, 0xE, 0x2002, Buf, 6) == APPLE_RTC_ERR_BUS_IO);

  memset (&M, 0, sizeof (M));
  M.Gen           = 4;
  M.CorruptParity = true;
  assert (AppleSpmiExtReadLong (&kMockOps, &M, 4, 0xE, 0x2002, Buf, 6) == APPLE_RTC_ERR_BUS_IO);

  memset (&M, 0, sizeof (M));
  M.Gen           = 4;
  M.TruncateReply = true;
  assert (AppleSpmiExtReadLong (&kMockOps, &M, 4, 0xE, 0x2002, Buf, 6) == APPLE_RTC_ERR_TIMEOUT);

  // Write missing ACK rejected
  memset (&M, 0, sizeof (M));
  M.Gen          = 4;
  M.DropWriteAck = true;
  memset (Buf, 0x5A, sizeof (Buf));
  assert (AppleSpmiExtWriteLong (&kMockOps, &M, 4, 0xE, 0x2100, Buf, 6) == APPLE_RTC_ERR_BUS_IO);
}

static void
TestOffset6And8MathAndSpmi (
  void
  )
{
  MOCK_SPMI             M;
  APPLE_RTC_PMU_CONFIG  J813Cfg = {
    .SpmiGen        = 4,
    .SlaveId        = 0x0Eu,
    .RtcCounterReg  = 0x2002u,
    .ClockOffsetReg = 0x2100u,
    .ClockOffsetLen = 6u
  };
  APPLE_RTC_PMU_CONFIG  BakuCfg = {
    .SpmiGen        = 1,
    .SlaveId        = 0x0Eu,
    .RtcCounterReg  = 0x2002u,
    .ClockOffsetReg = 0xF704u,
    .ClockOffsetLen = 8u
  };
  uint8_t               Cnt[6];
  uint8_t               Off6[6];
  uint8_t               Off8[8];
  uint64_t              Epoch = 0;

  // 1. Real-style J813 2026-12-09 06:00:00 UTC = 1796796000
  //    Choose Counter48 = (1000000ULL << 16) + 0x4321 (uptime ~11.5 days)
  const uint64_t  Target2026 = 1796796000ULL;
  const uint64_t  CounterA   = (1000000ULL << 16) + 0x4321ULL;
  WriteLe48Test (CounterA, Cnt);
  assert (AppleRtcEncodeOffset6 (Target2026, Cnt, Off6) == APPLE_RTC_OK);
  assert (AppleRtcDecodeOffset6 (Cnt, Off6, &Epoch) == APPLE_RTC_OK);
  assert (Epoch == Target2026);

  // 2. Negative 48-bit signed offset (counter ahead of epoch by 500,000 s)
  const uint64_t  CounterAhead = ((Target2026 + 500000ULL) << 16) + 0x8000ULL;
  WriteLe48Test (CounterAhead, Cnt);
  assert (AppleRtcEncodeOffset6 (Target2026, Cnt, Off6) == APPLE_RTC_OK);
  // Top bit of signed 48-bit offset must be 1 (negative)!
  assert ((Off6[5] & 0x80u) != 0u);
  assert (AppleRtcDecodeOffset6 (Cnt, Off6, &Epoch) == APPLE_RTC_OK);
  assert (Epoch == Target2026);

  // 3. Combined negative ticks rejected
  WriteLe48Test (100ULL, Cnt);
  WriteLe48Test ((uint64_t)(-100000LL) & 0xFFFFFFFFFFFFULL, Off6);
  assert (AppleRtcDecodeOffset6 (Cnt, Off6, &Epoch) == APPLE_RTC_ERR_RANGE);

  // 4. Full SPMI Gen 4 J813 read + SetTime write + readback
  memset (&M, 0, sizeof (M));
  M.Gen = 4;
  WriteLe48Test (CounterA, &M.SlaveRegs[0xE][0x2002]);
  assert (AppleRtcEncodeOffset6 (Target2026, &M.SlaveRegs[0xE][0x2002], &M.SlaveRegs[0xE][0x2100]) == APPLE_RTC_OK);
  assert (AppleRtcSpmiReadEpoch (&kMockOps, &M, &J813Cfg, &Epoch) == APPLE_RTC_OK);
  assert (Epoch == Target2026);

  // SetTime to 2027-03-15 14:30:45 UTC = 1805121045
  const uint64_t  Target2027 = 1805121045ULL;
  assert (AppleRtcSpmiWriteEpoch (&kMockOps, &M, &J813Cfg, Target2027) == APPLE_RTC_OK);
  assert (AppleRtcSpmiReadEpoch (&kMockOps, &M, &J813Cfg, &Epoch) == APPLE_RTC_OK);
  assert (Epoch == Target2027);

  // Uninitialized 6-byte PMU (epoch 1970 / pre-2020) rejected by AppleRtcSpmiReadEpoch
  memset (&M.SlaveRegs[0xE][0x2002], 0, 6);
  memset (&M.SlaveRegs[0xE][0x2100], 0, 6);
  assert (AppleRtcSpmiReadEpoch (&kMockOps, &M, &J813Cfg, &Epoch) == APPLE_RTC_ERR_UNINITIALIZED);

  // 5. Baku 8-byte offset: 0 = unset rejected; non-zero round-trip exact
  WriteLe48Test ((50000ULL << 16) + 0x2000ULL, Cnt);
  WriteLe64Test (0ULL, Off8);
  assert (AppleRtcDecodeOffset8 (Cnt, Off8, &Epoch) == APPLE_RTC_ERR_UNINITIALIZED);

  memset (&M, 0, sizeof (M));
  M.Gen = 1;
  WriteLe48Test ((50000ULL << 16) + 0x2000ULL, &M.SlaveRegs[0xE][0x2002]);
  assert (AppleRtcSpmiWriteEpoch (&kMockOps, &M, &BakuCfg, Target2026) == APPLE_RTC_OK);
  assert (AppleRtcSpmiReadEpoch (&kMockOps, &M, &BakuCfg, &Epoch) == APPLE_RTC_OK);
  assert (Epoch == Target2026);

  // Rounding check on 8-byte offset across 0x8000 half-second boundary
  WriteLe48Test ((50000ULL << 16) + 0xC000ULL, Cnt);
  assert (AppleRtcEncodeOffset8 (Target2026, Cnt, Off8) == APPLE_RTC_OK);
  // Encoded offset = Target2026 - 50001, so Decode with counter floor(50000) is Target2026 - 1
  assert (AppleRtcDecodeOffset8 (Cnt, Off8, &Epoch) == APPLE_RTC_OK);
  assert (Epoch == (Target2026 - 1ULL));
}

static void
TestGregorianCalendarAndMonotonic (
  void
  )
{
  struct {
    uint64_t  Epoch;
    uint16_t  Year;
    uint8_t   Month;
    uint8_t   Day;
    uint8_t   Hour;
    uint8_t   Minute;
    uint8_t   Second;
  } const  Vectors[] = {
    { 0ULL,             1970, 1,  1,  0,  0,  0  },
    { 951782400ULL,     2000, 2,  29, 0,  0,  0  }, // leap century
    { 1709164800ULL,    2024, 2,  29, 0,  0,  0  }, // leap year
    { 1709251199ULL,    2024, 2,  29, 23, 59, 59 },
    { 1709251200ULL,    2024, 3,  1,  0,  0,  0  },
    { 1796796000ULL,    2026, 12, 9,  6,  0,  0  },
    { 1798761599ULL,    2026, 12, 31, 23, 59, 59 }, // year rollover
    { 1798761600ULL,    2027, 1,  1,  0,  0,  0  },
    { 1835395200ULL,    2028, 2,  29, 0,  0,  0  }, // next leap year
    { 2147483648ULL,    2038, 1,  19, 3,  14, 8  }, // Y2038+
    { 4107456000ULL,    2100, 2,  28, 0,  0,  0  }, // non-leap century
    { 4107542400ULL,    2100, 3,  1,  0,  0,  0  },
    { 253402300799ULL,  9999, 12, 31, 23, 59, 59 }, // UEFI max
  };

  for (size_t i = 0; i < sizeof (Vectors) / sizeof (Vectors[0]); i++) {
    APPLE_RTC_TIME  T;
    uint64_t        Back = 0;

    assert (AppleRtcEpochToTime (Vectors[i].Epoch, 123456789u, &T) == APPLE_RTC_OK);
    assert (T.Year == Vectors[i].Year);
    assert (T.Month == Vectors[i].Month);
    assert (T.Day == Vectors[i].Day);
    assert (T.Hour == Vectors[i].Hour);
    assert (T.Minute == Vectors[i].Minute);
    assert (T.Second == Vectors[i].Second);
    assert (T.Nanosecond == 123456789u);
    assert (AppleRtcIsValidTime (&T));
    assert (AppleRtcTimeToEpoch (&T, &Back) == APPLE_RTC_OK);
    assert (Back == Vectors[i].Epoch);
  }

  // Reject invalid dates (including Day=0 from old VirtualRealTimeClockLib bug!)
  APPLE_RTC_TIME  Bad;
  memset (&Bad, 0, sizeof (Bad));
  Bad.Year = 2019; Bad.Month = 1; Bad.Day = 0;
  assert (!AppleRtcIsValidTime (&Bad));
  Bad.Year = 2025; Bad.Month = 2; Bad.Day = 29;
  assert (!AppleRtcIsValidTime (&Bad));
  Bad.Year = 2100; Bad.Month = 2; Bad.Day = 29;
  assert (!AppleRtcIsValidTime (&Bad));
  Bad.Year = 1969; Bad.Month = 12; Bad.Day = 31;
  assert (!AppleRtcIsValidTime (&Bad));
  Bad.Year = 2026; Bad.Month = 13; Bad.Day = 1;
  assert (!AppleRtcIsValidTime (&Bad));
  Bad.Year = 2026; Bad.Month = 6; Bad.Day = 15; Bad.Hour = 24;
  assert (!AppleRtcIsValidTime (&Bad));
  Bad.Hour = 12; Bad.Nanosecond = 1000000000u;
  assert (!AppleRtcIsValidTime (&Bad));

  uint64_t  EpochOut = 0;
  uint32_t  NsOut    = 0;

  // Overflow epoch rejected
  assert (AppleRtcEpochToTime (APPLE_RTC_MAX_EPOCH + 1ULL, 0, &Bad) == APPLE_RTC_ERR_INVALID);

  // Monotonic advancement at 24 MHz (Apple Silicon CNTFRQ_EL0)
  assert (AppleRtcComputeNow (1796796000ULL, 1000000ULL, 1000000ULL + 24000000ULL * 5ULL + 12000000ULL, 24000000u, &EpochOut, &NsOut) == APPLE_RTC_OK);
  assert (EpochOut == 1796796005ULL);
  assert (NsOut == 500000000u);

  // Backward counter clamped cleanly (no unsigned underflow)
  assert (AppleRtcComputeNow (1796796000ULL, 5000ULL, 1000ULL, 24000000u, &EpochOut, &NsOut) == APPLE_RTC_OK);
  assert (EpochOut == 1796796000ULL);
  assert (NsOut == 0u);

  // High counter frequency (near UINT32_MAX) does not overflow Nanosecond calculation
  assert (AppleRtcComputeNow (1796796000ULL, 0ULL, 4000000000ULL - 1ULL, 4000000000u, &EpochOut, &NsOut) == APPLE_RTC_OK);
  assert (EpochOut == 1796796000ULL);
  assert (NsOut == 999999999u);

  // Zero frequency rejected
  assert (AppleRtcComputeNow (1796796000ULL, 0ULL, 100ULL, 0u, &EpochOut, &NsOut) == APPLE_RTC_ERR_INVALID);
}

static void
TestTimeZoneAndDaylightRoundTrip (
  void
  )
{
  MOCK_SPMI             M;
  APPLE_RTC_PMU_CONFIG  J813Cfg = {
    .SpmiGen        = 4,
    .SlaveId        = 0x0Eu,
    .RtcCounterReg  = 0x2002u,
    .ClockOffsetReg = 0x2100u,
    .ClockOffsetLen = 6u
  };
  APPLE_RTC_TIME        LocalIn;
  APPLE_RTC_TIME        LocalOut;
  uint64_t              LocalEpoch = 0;
  uint64_t              UtcEpoch   = 0;
  uint64_t              PmuUtc     = 0;
  uint64_t              LocalBack  = 0;

  // Validation checks
  assert (AppleRtcIsValidTimeZone (APPLE_RTC_UNSPECIFIED_TIMEZONE));
  assert (AppleRtcIsValidTimeZone (0));
  assert (AppleRtcIsValidTimeZone (-1440));
  assert (AppleRtcIsValidTimeZone (1440));
  assert (!AppleRtcIsValidTimeZone (-1441));
  assert (!AppleRtcIsValidTimeZone (1441));
  assert (!AppleRtcIsValidTimeZone (2046));
  assert (AppleRtcIsValidDaylight (0u));
  assert (AppleRtcIsValidDaylight (APPLE_RTC_DAYLIGHT_ADJUST));
  assert (AppleRtcIsValidDaylight (APPLE_RTC_DAYLIGHT_IN_DAYLIGHT));
  assert (AppleRtcIsValidDaylight (APPLE_RTC_DAYLIGHT_ADJUST | APPLE_RTC_DAYLIGHT_IN_DAYLIGHT));
  assert (!AppleRtcIsValidDaylight (0x04u));
  assert (!AppleRtcIsValidDaylight (0xFFu));

  // Case 1: SetTime with non-zero TimeZone (-300 min = -5h) writes true UTC to PMU,
  // and GetTime with the same TimeZone returns the original local calendar time.
  // Local: 2026-12-09 01:00:00 at TZ=-300 -> UTC: 2026-12-09 06:00:00 (1796796000)
  memset (&M, 0, sizeof (M));
  M.Gen = 4;
  WriteLe48Test ((1000000ULL << 16) + 0x4321ULL, &M.SlaveRegs[0xE][0x2002]);

  memset (&LocalIn, 0, sizeof (LocalIn));
  LocalIn.Year   = 2026;
  LocalIn.Month  = 12;
  LocalIn.Day    = 9;
  LocalIn.Hour   = 1;
  LocalIn.Minute = 0;
  LocalIn.Second = 0;

  assert (AppleRtcTimeToEpoch (&LocalIn, &LocalEpoch) == APPLE_RTC_OK);
  assert (AppleRtcLocalToUtcEpoch (LocalEpoch, -300, 0u, &UtcEpoch) == APPLE_RTC_OK);
  assert (UtcEpoch == 1796796000ULL);
  assert (AppleRtcSpmiWriteEpoch (&kMockOps, &M, &J813Cfg, UtcEpoch) == APPLE_RTC_OK);
  assert (AppleRtcSpmiReadEpoch (&kMockOps, &M, &J813Cfg, &PmuUtc) == APPLE_RTC_OK);
  assert (PmuUtc == 1796796000ULL);
  assert (AppleRtcUtcToLocalEpoch (PmuUtc, -300, 0u, &LocalBack) == APPLE_RTC_OK);
  assert (AppleRtcEpochToTime (LocalBack, 0u, &LocalOut) == APPLE_RTC_OK);
  assert (LocalOut.Year == 2026 && LocalOut.Month == 12 && LocalOut.Day == 9 &&
          LocalOut.Hour == 1 && LocalOut.Minute == 0 && LocalOut.Second == 0);

  // Case 2: Positive TimeZone (+540 min = +9h) across date boundary, with IN_DAYLIGHT set
  // (matching PL031RealTimeClockLib: TimeZone already reflects DST, so no double +1h shift).
  // UTC: 2026-12-09 20:30:00 (1796848200) -> Local: 2026-12-10 05:30:00
  const uint64_t  UtcCrossDay = 1796848200ULL;
  const uint8_t   DstFlags    = APPLE_RTC_DAYLIGHT_ADJUST | APPLE_RTC_DAYLIGHT_IN_DAYLIGHT;
  assert (AppleRtcUtcToLocalEpoch (UtcCrossDay, 540, DstFlags, &LocalBack) == APPLE_RTC_OK);
  assert (AppleRtcEpochToTime (LocalBack, 0u, &LocalOut) == APPLE_RTC_OK);
  assert (LocalOut.Year == 2026 && LocalOut.Month == 12 && LocalOut.Day == 10 &&
          LocalOut.Hour == 5 && LocalOut.Minute == 30 && LocalOut.Second == 0);
  assert (AppleRtcTimeToEpoch (&LocalOut, &LocalEpoch) == APPLE_RTC_OK);
  assert (AppleRtcLocalToUtcEpoch (LocalEpoch, 540, DstFlags, &UtcEpoch) == APPLE_RTC_OK);
  assert (UtcEpoch == UtcCrossDay);

  // Case 3: Unspecified TimeZone + EFI_TIME_IN_DAYLIGHT applies +/- 1 hour symmetrically
  // UTC: 2026-07-04 12:00:00 (1783166400) -> Local: 2026-07-04 13:00:00
  const uint64_t  UtcSummer = 1783166400ULL;
  assert (AppleRtcUtcToLocalEpoch (UtcSummer, APPLE_RTC_UNSPECIFIED_TIMEZONE, DstFlags, &LocalBack) == APPLE_RTC_OK);
  assert (AppleRtcEpochToTime (LocalBack, 0u, &LocalOut) == APPLE_RTC_OK);
  assert (LocalOut.Year == 2026 && LocalOut.Month == 7 && LocalOut.Day == 4 &&
          LocalOut.Hour == 13 && LocalOut.Minute == 0 && LocalOut.Second == 0);
  assert (AppleRtcTimeToEpoch (&LocalOut, &LocalEpoch) == APPLE_RTC_OK);
  assert (AppleRtcLocalToUtcEpoch (LocalEpoch, APPLE_RTC_UNSPECIFIED_TIMEZONE, DstFlags, &UtcEpoch) == APPLE_RTC_OK);
  assert (UtcEpoch == UtcSummer);

  // Case 4: Unspecified TimeZone without IN_DAYLIGHT is identity (no offset)
  assert (AppleRtcUtcToLocalEpoch (UtcSummer, APPLE_RTC_UNSPECIFIED_TIMEZONE, APPLE_RTC_DAYLIGHT_ADJUST, &LocalBack) == APPLE_RTC_OK);
  assert (LocalBack == UtcSummer);
  assert (AppleRtcLocalToUtcEpoch (UtcSummer, APPLE_RTC_UNSPECIFIED_TIMEZONE, 0u, &UtcEpoch) == APPLE_RTC_OK);
  assert (UtcEpoch == UtcSummer);

  // Case 5: Range underflow/overflow & invalid parameter guards
  assert (AppleRtcUtcToLocalEpoch (0ULL, -60, 0u, &LocalBack) == APPLE_RTC_ERR_RANGE);
  assert (AppleRtcUtcToLocalEpoch (APPLE_RTC_MAX_EPOCH, 60, 0u, &LocalBack) == APPLE_RTC_ERR_RANGE);
  assert (AppleRtcLocalToUtcEpoch (0ULL, 60, 0u, &UtcEpoch) == APPLE_RTC_ERR_RANGE);
  assert (AppleRtcLocalToUtcEpoch (1800ULL, APPLE_RTC_UNSPECIFIED_TIMEZONE, APPLE_RTC_DAYLIGHT_IN_DAYLIGHT, &UtcEpoch) == APPLE_RTC_ERR_RANGE);
  assert (AppleRtcLocalToUtcEpoch (APPLE_RTC_MAX_EPOCH, -60, 0u, &UtcEpoch) == APPLE_RTC_ERR_RANGE);
  assert (AppleRtcUtcToLocalEpoch (UtcSummer, 2000, 0u, &LocalBack) == APPLE_RTC_ERR_INVALID);
  assert (AppleRtcLocalToUtcEpoch (UtcSummer, 0, 0x80u, &UtcEpoch) == APPLE_RTC_ERR_INVALID);
}

int
main (
  void
  )
{
  TestSpmiProfilesAndErrors ();
  TestOffset6And8MathAndSpmi ();
  TestGregorianCalendarAndMonotonic ();
  TestTimeZoneAndDaylightRoundTrip ();
  printf ("apple_rtc_core_test: ALL PASS\n");
  return 0;
}
