/** @file
  Portable dual-slot CRC32-verified UEFI NVRAM serialization and validation
  core for AppleEspNvramDxe.

  Dual-compiled for AArch64 UEFI and standalone host tests (ASan/UBSan).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef APPLE_ESP_NVRAM_CORE_H_
#define APPLE_ESP_NVRAM_CORE_H_

#ifdef APPLE_ESP_NVRAM_HOST_TEST
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#else
#include <Base.h>
typedef UINT8   uint8_t;
typedef UINT16  uint16_t;
typedef UINT32  uint32_t;
typedef UINT64  uint64_t;
typedef UINTN   size_t;
typedef BOOLEAN bool;
#ifndef true
#define true  TRUE
#endif
#ifndef false
#define false FALSE
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

//
// UEFI variable attribute bits (matching MdePkg UefiMultiPhase.h).
//
#define APPLE_NVRAM_ATTR_NV              0x00000001u
#define APPLE_NVRAM_ATTR_BS              0x00000002u
#define APPLE_NVRAM_ATTR_RT              0x00000004u
#define APPLE_NVRAM_ATTR_HR              0x00000008u
#define APPLE_NVRAM_ATTR_AUTH_WRITE      0x00000010u
#define APPLE_NVRAM_ATTR_TIME_AUTH_WRITE 0x00000020u
#define APPLE_NVRAM_ATTR_APPEND_WRITE    0x00000040u
#define APPLE_NVRAM_ATTR_ENHANCED_AUTH   0x00000080u

#define APPLE_NVRAM_ATTR_PERSIST_MASK \
  (APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_RT)

#define APPLE_NVRAM_ATTR_REJECT_MASK \
  (APPLE_NVRAM_ATTR_HR | APPLE_NVRAM_ATTR_AUTH_WRITE | \
   APPLE_NVRAM_ATTR_TIME_AUTH_WRITE | APPLE_NVRAM_ATTR_ENHANCED_AUTH)

//
// On-disk binary snapshot format ('ANVR' v1).
//
#define APPLE_ESP_NVRAM_MAGIC            0x52564E41u // 'ANVR' LE
#define APPLE_ESP_NVRAM_VERSION          1u
#define APPLE_ESP_NVRAM_HEADER_SIZE      32u
#define APPLE_ESP_NVRAM_ENTRY_HDR_SIZE   28u
#define APPLE_ESP_NVRAM_MAX_ENTRIES      512u
#define APPLE_ESP_NVRAM_MAX_NAME_BYTES   1024u
#define APPLE_ESP_NVRAM_MAX_DATA_BYTES   65536u
#define APPLE_ESP_NVRAM_MAX_BLOB_SIZE    (256u * 1024u)

typedef enum {
  APPLE_ESP_NVRAM_OK               = 0,
  APPLE_ESP_NVRAM_ERR_INVALID      = -1,
  APPLE_ESP_NVRAM_ERR_BUFFER_SMALL = -2,
  APPLE_ESP_NVRAM_ERR_CORRUPT      = -3,
  APPLE_ESP_NVRAM_ERR_LIMIT        = -4
} APPLE_ESP_NVRAM_STATUS;

typedef enum {
  APPLE_ESP_NVRAM_SLOT_NONE = 0,
  APPLE_ESP_NVRAM_SLOT_A    = 1,
  APPLE_ESP_NVRAM_SLOT_B    = 2
} APPLE_ESP_NVRAM_SLOT;

//
// Volume selection flags for deterministic internal-only GPT ESP binding.
//
#define APPLE_ESP_VOL_FLAG_GPT_ESP         (1u << 0)
#define APPLE_ESP_VOL_FLAG_WRITABLE        (1u << 1)
#define APPLE_ESP_VOL_FLAG_HAS_EFI_DIR     (1u << 2)
#define APPLE_ESP_VOL_FLAG_REMOVABLE       (1u << 3)
#define APPLE_ESP_VOL_FLAG_EXTERNAL_BUS    (1u << 4) // USB / SD / eMMC
#define APPLE_ESP_VOL_FLAG_NON_DISK_MEDIA  (1u << 5) // FV / CD-ROM / RAM disk

typedef struct {
  uint32_t  Flags;
  uint32_t  PartitionNumber;        // 1-based GPT partition number
  uint8_t   UniquePartitionGuid[16];
} APPLE_ESP_NVRAM_VOLUME_CANDIDATE;

typedef struct {
  uint32_t  Magic;
  uint16_t  Version;
  uint16_t  HeaderSize;
  uint64_t  Generation;
  uint32_t  EntryCount;
  uint32_t  PayloadSize;
  uint32_t  PayloadCrc32;
  uint32_t  HeaderCrc32;
} APPLE_ESP_NVRAM_HEADER;

typedef struct {
  uint8_t        VendorGuid[16];
  uint32_t       Attributes;
  const uint8_t  *NameUtf16Le; // includes trailing 2-byte NUL
  uint16_t       NameBytes;
  const uint8_t  *Data;
  uint32_t       DataSize;
} APPLE_ESP_NVRAM_ENTRY_VIEW;

typedef bool (*APPLE_ESP_NVRAM_ENTRY_CB)(
  void                              *Ctx,
  const APPLE_ESP_NVRAM_ENTRY_VIEW  *Entry
  );

uint32_t
AppleEspNvramCrc32 (
  const uint8_t  *Data,
  size_t         Len
  );

uint32_t
AppleEspNvramSanitizeAttributes (
  uint32_t  Attributes
  );

bool
AppleEspNvramShouldPersist (
  const uint8_t  VendorGuid[16],
  const uint8_t  *NameUtf16Le,
  size_t         NameBytes,
  uint32_t       Attributes
  );

APPLE_ESP_NVRAM_STATUS
AppleEspNvramSerialize (
  const APPLE_ESP_NVRAM_ENTRY_VIEW  *Entries,
  size_t                            EntryCount,
  uint64_t                          Generation,
  uint8_t                           *OutBuf,
  size_t                            OutCap,
  size_t                            *OutTotalSize,
  uint32_t                          *OutPayloadCrc32,
  uint32_t                          *OutPersistedCount
  );

APPLE_ESP_NVRAM_STATUS
AppleEspNvramValidateBlob (
  const uint8_t           *Buf,
  size_t                  Len,
  APPLE_ESP_NVRAM_HEADER  *OutHeader
  );

APPLE_ESP_NVRAM_SLOT
AppleEspNvramSelectSlot (
  const uint8_t  *SlotABuf,
  size_t         SlotALen,
  const uint8_t  *SlotBBuf,
  size_t         SlotBLen,
  uint64_t       *OutGeneration,
  uint32_t       *OutPayloadCrc32
  );

APPLE_ESP_NVRAM_STATUS
AppleEspNvramIterateEntries (
  const uint8_t             *Buf,
  size_t                    Len,
  APPLE_ESP_NVRAM_ENTRY_CB  Callback,
  void                      *Ctx,
  uint32_t                  *OutVisitedCount
  );

bool
AppleEspNvramIsVolumeCandidateEligible (
  const APPLE_ESP_NVRAM_VOLUME_CANDIDATE  *Candidate
  );

bool
AppleEspNvramSelectVolume (
  const APPLE_ESP_NVRAM_VOLUME_CANDIDATE  *Candidates,
  size_t                                  Count,
  size_t                                  *OutSelectedIndex
  );

#ifdef __cplusplus
}
#endif

#endif // APPLE_ESP_NVRAM_CORE_H_
