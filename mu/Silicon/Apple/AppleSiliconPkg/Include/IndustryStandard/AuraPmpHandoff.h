/* SPDX-License-Identifier: MIT */
/*
 * Universal Apple M-Series PMP (Power Management Processor) UEFI -> Windows
 * handoff binary contract ('PMPH' v1).
 *
 * Published by Mu AcpiPlatformDxe (AuraPmpPublisher.c) into a 64 KiB-aligned
 * EfiReservedMemoryType buffer and discovered by ApplePmp.sys via ACPI
 * \_SB.PMP0 (_HID "AURAPMP0") methods PMPB (low 32), PMPH (high 32), PMPL.
 *
 * Kept strictly freestanding / packed so both EDK2/Mu and Windows KMDF/host
 * test builds share identical byte offsets.
 */
#ifndef AURA_PMP_HANDOFF_H_
#define AURA_PMP_HANDOFF_H_

#if defined(_MSC_VER) || defined(__STDC_HOSTED__) || defined(__KERNEL__) || !defined(EFIAPI)
#include <stdint.h>
typedef uint8_t   AURA_PMP_U8;
typedef uint16_t  AURA_PMP_U16;
typedef uint32_t  AURA_PMP_U32;
typedef uint64_t  AURA_PMP_U64;
#else
typedef UINT8     AURA_PMP_U8;
typedef UINT16    AURA_PMP_U16;
typedef UINT32    AURA_PMP_U32;
typedef UINT64    AURA_PMP_U64;
#endif

#define AURA_PMP_HANDOFF_MAGIC          0x48504D50u /* 'PMPH' LE */
#define AURA_PMP_HANDOFF_VERSION        1u
#define AURA_PMP_HANDOFF_ALLOC_BYTES    (256u * 1024u) /* 256 KiB, 64 KiB aligned */

#define AURA_PMP_MAX_PIO_RANGES         40u
#define AURA_PMP_MAX_CLOCK_GATES        8u
#define AURA_PMP_MAX_PROPS              256u
#define AURA_PMP_PROP_NAME_BYTES        48u

/* Header Flags */
#define AURA_PMP_FLAG_HAS_BOARD_ID       (1u << 0)
#define AURA_PMP_FLAG_HAS_DRAM_VENDOR_ID (1u << 1)
#define AURA_PMP_FLAG_HAS_DRAM_CAPACITY  (1u << 2)
#define AURA_PMP_FLAG_HAS_DRAM_CH_DIS    (1u << 3)
#define AURA_PMP_FLAG_HAS_PMC            (1u << 4)
#define AURA_PMP_FLAG_HAS_PMC_MSG_DIS    (1u << 5)
#define AURA_PMP_FLAG_HAS_CHIP_VARIANT   (1u << 6)
#define AURA_PMP_FLAG_HAS_PMC_PMGR       (1u << 7)
#define AURA_PMP_FLAG_HAS_PTD            (1u << 8)
#define AURA_PMP_FLAG_HAS_DART           (1u << 9)
#define AURA_PMP_FLAG_HAS_SRAM_KEEP      (1u << 10)
#define AURA_PMP_FLAG_ASCWRAP_V8         (1u << 11) /* T8152 post-office */
#define AURA_PMP_FLAG_PMP_V1             (1u << 12) /* T8103 PMPv1 */
#define AURA_PMP_FLAG_HAS_PMGR           (1u << 13)
#define AURA_PMP_FLAG_HAS_DART_VM        (1u << 14)

/* DART architectural kind */
#define AURA_PMP_DART_NONE               0u
#define AURA_PMP_DART_T8020              1u
#define AURA_PMP_DART_T6000              2u
#define AURA_PMP_DART_T8110              3u
#define AURA_PMP_DART_GEN3               4u

#pragma pack(push, 1)

typedef struct {
  AURA_PMP_U64  PhysBase;
  AURA_PMP_U64  Size;
} AURA_PMP_PIO_RANGE;

typedef struct {
  char          Name[AURA_PMP_PROP_NAME_BYTES]; /* NUL-terminated ADT key */
  AURA_PMP_U32  DataOffset;                     /* Offset from start of handoff blob */
  AURA_PMP_U32  DataSize;                       /* Exact raw ADT byte length */
  AURA_PMP_U32  Flags;
  AURA_PMP_U32  Reserved;
} AURA_PMP_PROP_ENTRY;

typedef struct {
  /* CRC32 covers bytes [16 .. TotalSize) */
  AURA_PMP_U32        Magic;
  AURA_PMP_U32        Version;
  AURA_PMP_U32        TotalSize;
  AURA_PMP_U32        Crc32;

  /* SoC & bootarg scalars from live ADT (/chosen, /arm-io/pmgr, iop-pmp-nub) */
  AURA_PMP_U32        Flags;
  AURA_PMP_U32        ChipId;
  AURA_PMP_U32        ChipRevision;
  AURA_PMP_U32        BoardId;
  AURA_PMP_U32        DramVendorId;
  AURA_PMP_U32        DramCapacity;
  AURA_PMP_U32        DramChannelDisable;
  AURA_PMP_U32        Pmc;
  AURA_PMP_U32        PmcMsgDisabled;
  AURA_PMP_U32        SocChipVariant;
  AURA_PMP_U32        PmcPmgr;
  AURA_PMP_U32        Reserved0;

  /* Core PMP MMIO windows */
  AURA_PMP_U64        AscBase;
  AURA_PMP_U64        AscSize;
  AURA_PMP_U64        MboxBase;
  AURA_PMP_U64        MboxSize;
  AURA_PMP_U64        SramBase;
  AURA_PMP_U64        SramSize;
  AURA_PMP_U64        PtdBase;
  AURA_PMP_U64        PtdSize;
  AURA_PMP_U32        PtdUpdateOffset; /* Normally 0x10000 */
  AURA_PMP_U32        SramKeepOffset;
  AURA_PMP_U32        SramKeepSize;
  AURA_PMP_U32        Reserved1;

  /* Resolved PMP DART window & stream metadata */
  AURA_PMP_U64        DartBase;
  AURA_PMP_U64        DartSize;
  AURA_PMP_U64        DartVmBase;
  AURA_PMP_U64        DartVmSize;
  AURA_PMP_U32        DartType;
  AURA_PMP_U32        DartSid;
  AURA_PMP_U32        DartPageSize;
  AURA_PMP_U32        Reserved2;

  /* PMGR info */
  AURA_PMP_U64        PmgrBase;
  AURA_PMP_U64        PmgrSize;
  AURA_PMP_U32        ClockGateCount;
  AURA_PMP_U32        ClockGates[AURA_PMP_MAX_CLOCK_GATES];
  AURA_PMP_U32        Reserved3;

  /* PIO ranges from /arm-io/pmp* reg[] (used on T600x & T8103) */
  AURA_PMP_U32        PioRangeCount;
  AURA_PMP_U32        Reserved4;
  AURA_PMP_PIO_RANGE  PioRanges[AURA_PMP_MAX_PIO_RANGES];

  /* Verbatim packed iop-pmp*-nub property table */
  AURA_PMP_U32        PropCount;
  AURA_PMP_U32        PropTableOffset;
  AURA_PMP_U32        PayloadOffset;
  AURA_PMP_U32        PayloadSize;

  /* Diagnostic strings from ADT */
  char                PmpNodeName[32];
  char                PmpCompat[64];
  char                DartCompat[64];
} AURA_PMP_HANDOFF_HEADER;

#pragma pack(pop)

static inline AURA_PMP_U32
AuraPmpCrc32 (
  const AURA_PMP_U8  *Data,
  AURA_PMP_U32        Length
  )
{
  AURA_PMP_U32  Crc = 0xFFFFFFFFu;
  AURA_PMP_U32  i;
  AURA_PMP_U32  Bit;

  for (i = 0; i < Length; i++) {
    Crc ^= (AURA_PMP_U32)Data[i];
    for (Bit = 0; Bit < 8u; Bit++) {
      if ((Crc & 1u) != 0u) {
        Crc = (Crc >> 1) ^ 0xEDB88320u;
      } else {
        Crc >>= 1;
      }
    }
  }
  return ~Crc;
}

#endif /* AURA_PMP_HANDOFF_H_ */
