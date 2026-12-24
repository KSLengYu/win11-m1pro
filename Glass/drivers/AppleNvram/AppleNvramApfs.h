/* SPDX-License-Identifier: MIT */
/*
 * AppleNvramApfs.h - Portable zero-allocation GPT + APFS Volume Group scanner.
 *
 * Matches asahi-bless/src/lib.rs, plus multi-level omap B-tree traversal and
 * highest ok_xid <= latest_nx_xid lookup.
 */
#ifndef APPLE_NVRAM_APFS_H_
#define APPLE_NVRAM_APFS_H_

#include <stddef.h>
#include <stdint.h>

#define APPLE_APFS_MAX_CANDIDATES  16u
#define APPLE_APFS_MAX_NAME_LEN    128u
#define APPLE_APFS_BOOT_STR_MAX    128u

typedef int (*APPLE_APFS_READ_BLOCK)(
    void *Context,
    uint64_t ByteOffset,
    uint8_t *Buf,
    size_t Length
    );

typedef struct _APPLE_APFS_BOOT_CANDIDATE {
    uint32_t GptPartNumber;
    uint64_t PartByteOffset;
    uint64_t PartByteSize;
    uint8_t  PartUuidRaw[16];     /* GPT UniquePartitionGuid bytes as stored */
    uint8_t  VgUuid[16];          /* APFS Volume Group UUID (big-endian) */
    uint16_t BestRole;            /* 1 == VOL_ROLE_SYSTEM */
    uint16_t VolumeCount;
    char     Name[APPLE_APFS_MAX_NAME_LEN];
    char     PartUuidStr[37];     /* Uppercase hyphenated iBoot order */
    char     VgUuidStr[37];       /* Uppercase hyphenated */
    char     BootString[APPLE_APFS_BOOT_STR_MAX];
} APPLE_APFS_BOOT_CANDIDATE;

typedef struct _APPLE_APFS_SCRATCH {
    uint8_t GptBuf[4096];
    uint8_t PartBuf[65536];
    uint8_t ScratchA[65536];
    uint8_t ScratchB[65536];
} APPLE_APFS_SCRATCH;

/*
 * Scan GPT + all APFS containers on a block device with logical sector size SectorSize
 * (typically 4096 bytes on Apple Silicon NVMe).
 * Scratch must point to a caller-provided APPLE_APFS_SCRATCH buffer (keeps code reentrant
 * and avoids static writable .data sections).
 * Returns number of bootable volume-group candidates written to Out (0..MaxOut),
 * or -1 on fatal GPT read/format error.
 */
int
AppleNvramApfsScan(
    APPLE_APFS_READ_BLOCK ReadFn,
    void *Context,
    uint32_t SectorSize,
    APPLE_APFS_SCRATCH *Scratch,
    APPLE_APFS_BOOT_CANDIDATE *Out,
    uint32_t MaxOut
    );

#endif /* APPLE_NVRAM_APFS_H_ */
