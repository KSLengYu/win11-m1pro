/** @file
  Portable Apple Silicon SPMI PMU RTC protocol, epoch/offset math, and
  Gregorian calendar core.

  Dual-compiled for both EDK2 AArch64 (VirtualRealTimeClockLib inside
  RealTimeClockRuntimeDxe) and standalone host unit tests (ASan/UBSan).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef APPLE_RTC_CORE_H_
#define APPLE_RTC_CORE_H_

#ifdef APPLE_RTC_CORE_HOST_TEST
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#else
#include <Base.h>
typedef UINT8   uint8_t;
typedef UINT16  uint16_t;
typedef UINT32  uint32_t;
typedef UINT64  uint64_t;
typedef INT16   int16_t;
typedef INT32   int32_t;
typedef INT64   int64_t;
typedef UINTN   size_t;
typedef BOOLEAN bool;
#ifndef true
#define true  TRUE
#endif
#ifndef false
#define false FALSE
#endif
#ifndef INT64_MAX
#define INT64_MAX  MAX_INT64
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

//
// Valid calendar bounds:
//   - General epoch conversion supports 1970-01-01 00:00:00 UTC .. 9999-12-31 23:59:59 UTC.
//   - Hardware PMU RTC and /chosen/aura,boot-epoch admission additionally require
//     [2020-01-01, 2100-01-01] UTC so uninitialized, zeroed, or corrupted far-future
//     PMU offset registers (e.g. multi-millennium values) fall back cleanly to build epoch.
//
#define APPLE_RTC_MIN_HW_EPOCH    1577836800ULL   // 2020-01-01 00:00:00 UTC
#define APPLE_RTC_MAX_HW_EPOCH    4102444800ULL   // 2100-01-01 00:00:00 UTC
#define APPLE_RTC_MAX_EPOCH       253402300799ULL // 9999-12-31 23:59:59 UTC
#define APPLE_RTC_FALLBACK_EPOCH  1767225600ULL   // 2026-01-01 00:00:00 UTC

//
// UEFI EFI_TIME TimeZone and Daylight constants (UEFI Spec 8.3).
//
#define APPLE_RTC_UNSPECIFIED_TIMEZONE  2047
#define APPLE_RTC_MIN_TIMEZONE          (-1440)
#define APPLE_RTC_MAX_TIMEZONE          1440
#define APPLE_RTC_DAYLIGHT_ADJUST       0x01u
#define APPLE_RTC_DAYLIGHT_IN_DAYLIGHT  0x02u

//
// Apple SPMI controller register layouts (matches Aura src/spmi.c and Linux spmi-apple-controller).
//
#define APPLE_SPMI_GEN1_STATUS_OFF    0x00u
#define APPLE_SPMI_GEN1_CMD_OFF       0x04u
#define APPLE_SPMI_GEN1_REPLY_OFF     0x08u
#define APPLE_SPMI_GEN1_RX_EMPTY_BIT  (1u << 24)
#define APPLE_SPMI_GEN1_TX_EMPTY_BIT  (1u << 8)
#define APPLE_SPMI_GEN1_MMIO_MIN_SIZE 0x0Cu

#define APPLE_SPMI_GEN4_STATUS_OFF    0x200u
#define APPLE_SPMI_GEN4_CMD_OFF       0x210u
#define APPLE_SPMI_GEN4_REPLY_OFF     0x220u
#define APPLE_SPMI_GEN4_RX_EMPTY_BIT  (1u << 30)
#define APPLE_SPMI_GEN4_TX_EMPTY_BIT  (1u << 14)
#define APPLE_SPMI_GEN4_MMIO_MIN_SIZE 0x224u

#define APPLE_SPMI_OPC_EXT_WRITEL     0x30u
#define APPLE_SPMI_OPC_EXT_READL      0x38u

#define APPLE_SPMI_CMD_ACTIVE_BIT     (1u << 15)
#define APPLE_SPMI_REPLY_ACK_BIT      (1u << 15)

#define APPLE_SPMI_MAX_SLAVE_ID       0x0Fu
#define APPLE_SPMI_EXT_LONG_MAX_LEN   8u

#define APPLE_RTC_COUNTER_LEN         6u
#define APPLE_RTC_OFFSET_LEN_32K      6u // Abbey/Sera/Stowe/Maverick/Chapel (signed 48-bit, 1/32768 s)
#define APPLE_RTC_OFFSET_LEN_SEC      8u // Baku (signed 64-bit, whole seconds; 0 = unset)

typedef enum {
  APPLE_RTC_OK               = 0,
  APPLE_RTC_ERR_INVALID      = -1,
  APPLE_RTC_ERR_TIMEOUT      = -2,
  APPLE_RTC_ERR_BUS_IO       = -3,
  APPLE_RTC_ERR_RANGE        = -4,
  APPLE_RTC_ERR_UNINITIALIZED = -5
} APPLE_RTC_STATUS;

typedef struct {
  uint32_t StatusOffset;
  uint32_t CmdOffset;
  uint32_t ReplyOffset;
  uint32_t RxEmptyMask;
  uint32_t TxEmptyMask;
  uint32_t MinMmioSize;
} APPLE_SPMI_REG_PROFILE;

typedef struct {
  uint32_t (*Read32)(void *Ctx, uint32_t Offset);
  void     (*Write32)(void *Ctx, uint32_t Offset, uint32_t Value);
  void     (*StallUs)(void *Ctx, uint32_t Microseconds);
} APPLE_SPMI_MMIO_OPS;

typedef struct {
  int32_t  SpmiGen;
  uint8_t  SlaveId;
  uint16_t RtcCounterReg;
  uint16_t ClockOffsetReg;
  uint8_t  ClockOffsetLen; // 6 or 8
} APPLE_RTC_PMU_CONFIG;

typedef struct {
  uint16_t Year;       // 1970..9999
  uint8_t  Month;      // 1..12
  uint8_t  Day;        // 1..31
  uint8_t  Hour;       // 0..23
  uint8_t  Minute;     // 0..59
  uint8_t  Second;     // 0..59
  uint32_t Nanosecond; // 0..999,999,999
} APPLE_RTC_TIME;

//
// SPMI profile and register accessors.
//
APPLE_SPMI_REG_PROFILE
AppleSpmiGetRegProfile (
  int32_t  SpmiGen
  );

APPLE_RTC_STATUS
AppleSpmiExtReadLong (
  const APPLE_SPMI_MMIO_OPS  *Ops,
  void                       *Ctx,
  int32_t                    SpmiGen,
  uint8_t                    SlaveId,
  uint16_t                   RegAddr,
  uint8_t                    *OutBuf,
  size_t                     Len
  );

APPLE_RTC_STATUS
AppleSpmiExtWriteLong (
  const APPLE_SPMI_MMIO_OPS  *Ops,
  void                       *Ctx,
  int32_t                    SpmiGen,
  uint8_t                    SlaveId,
  uint16_t                   RegAddr,
  const uint8_t              *InBuf,
  size_t                     Len
  );

//
// Apple PMU RTC counter + offset conversion helpers.
//
APPLE_RTC_STATUS
AppleRtcDecodeOffset6 (
  const uint8_t  CounterBytes[APPLE_RTC_COUNTER_LEN],
  const uint8_t  OffsetBytes[APPLE_RTC_OFFSET_LEN_32K],
  uint64_t       *OutEpochSeconds
  );

APPLE_RTC_STATUS
AppleRtcEncodeOffset6 (
  uint64_t       TargetEpochSeconds,
  const uint8_t  CounterBytes[APPLE_RTC_COUNTER_LEN],
  uint8_t        OutOffsetBytes[APPLE_RTC_OFFSET_LEN_32K]
  );

APPLE_RTC_STATUS
AppleRtcDecodeOffset8 (
  const uint8_t  CounterBytes[APPLE_RTC_COUNTER_LEN],
  const uint8_t  OffsetBytes[APPLE_RTC_OFFSET_LEN_SEC],
  uint64_t       *OutEpochSeconds
  );

APPLE_RTC_STATUS
AppleRtcEncodeOffset8 (
  uint64_t       TargetEpochSeconds,
  const uint8_t  CounterBytes[APPLE_RTC_COUNTER_LEN],
  uint8_t        OutOffsetBytes[APPLE_RTC_OFFSET_LEN_SEC]
  );

//
// High-level SPMI PMU RTC read/write.
//
APPLE_RTC_STATUS
AppleRtcValidatePmuConfig (
  const APPLE_RTC_PMU_CONFIG  *Cfg
  );

APPLE_RTC_STATUS
AppleRtcSpmiReadEpoch (
  const APPLE_SPMI_MMIO_OPS   *Ops,
  void                        *Ctx,
  const APPLE_RTC_PMU_CONFIG  *Cfg,
  uint64_t                    *OutEpochSeconds
  );

APPLE_RTC_STATUS
AppleRtcSpmiWriteEpoch (
  const APPLE_SPMI_MMIO_OPS   *Ops,
  void                        *Ctx,
  const APPLE_RTC_PMU_CONFIG  *Cfg,
  uint64_t                    TargetEpochSeconds
  );

//
// Calendar & monotonic-counter advancement helpers.
//
bool
AppleRtcIsLeapYear (
  uint16_t  Year
  );

uint8_t
AppleRtcDaysInMonth (
  uint16_t  Year,
  uint8_t   Month
  );

bool
AppleRtcIsValidTime (
  const APPLE_RTC_TIME  *Time
  );

APPLE_RTC_STATUS
AppleRtcEpochToTime (
  uint64_t        EpochSeconds,
  uint32_t        Nanosecond,
  APPLE_RTC_TIME  *OutTime
  );

APPLE_RTC_STATUS
AppleRtcTimeToEpoch (
  const APPLE_RTC_TIME  *Time,
  uint64_t              *OutEpochSeconds
  );

bool
AppleRtcIsValidTimeZone (
  int16_t  TimeZone
  );

bool
AppleRtcIsValidDaylight (
  uint8_t  Daylight
  );

APPLE_RTC_STATUS
AppleRtcUtcToLocalEpoch (
  uint64_t  UtcEpochSeconds,
  int16_t   TimeZone,
  uint8_t   Daylight,
  uint64_t  *OutLocalEpochSeconds
  );

APPLE_RTC_STATUS
AppleRtcLocalToUtcEpoch (
  uint64_t  LocalEpochSeconds,
  int16_t   TimeZone,
  uint8_t   Daylight,
  uint64_t  *OutUtcEpochSeconds
  );

APPLE_RTC_STATUS
AppleRtcComputeNow (
  uint64_t  BaseEpochSeconds,
  uint64_t  BaseCounter,
  uint64_t  NowCounter,
  uint32_t  CounterFreq,
  uint64_t  *OutEpochSeconds,
  uint32_t  *OutNanosecond
  );

#ifdef __cplusplus
}
#endif

#endif // APPLE_RTC_CORE_H_
