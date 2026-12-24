/* SPDX-License-Identifier: MIT */
/*
 * AppleNvramFormat.h - Portable zero-allocation Apple NVRAM v3 and v1/v2 parser.
 *
 * Matches WhatAmISupposedToPutHere/asahi-nvram (apple-nvram v0.3.2).
 */
#ifndef APPLE_NVRAM_FORMAT_H_
#define APPLE_NVRAM_FORMAT_H_

#include <stddef.h>
#include <stdint.h>

#define APPLE_NVRAM_MAX_BANKS     16u
#define APPLE_NVRAM_BANK_SIZE     0x10000u

typedef enum _APPLE_NVRAM_FORMAT {
    AppleNvramFormatUnknown = 0,
    AppleNvramFormatV1V2    = 2,
    AppleNvramFormatV3      = 3
} APPLE_NVRAM_FORMAT;

typedef enum _APPLE_NVRAM_BANK_STATUS {
    AppleNvramBankEmpty   = 0,
    AppleNvramBankValid   = 1,
    AppleNvramBankInvalid = 2
} APPLE_NVRAM_BANK_STATUS;

typedef struct _APPLE_NVRAM_BANK_INFO {
    uint32_t Status;         /* APPLE_NVRAM_BANK_STATUS */
    uint32_t Offset;
    uint32_t StoreSize;
    uint32_t Generation;
    uint32_t TotalVarCount;
    uint32_t ActiveVarCount;
    uint32_t SystemUsed;
    uint32_t CommonUsed;
    uint32_t SystemLimit;
    uint32_t CommonLimit;
    uint8_t  State;
    uint8_t  Flags;
    uint8_t  Version;
    uint8_t  Reserved;
} APPLE_NVRAM_BANK_INFO;

typedef struct _APPLE_NVRAM_PARSED {
    uint32_t Format;          /* APPLE_NVRAM_FORMAT */
    uint32_t BankSize;
    uint32_t BankCount;
    uint32_t ValidBanks;
    uint32_t EmptyBanks;
    uint32_t InvalidBanks;
    uint32_t ActiveBankIndex;
    uint32_t ActiveGeneration;
    APPLE_NVRAM_BANK_INFO Banks[APPLE_NVRAM_MAX_BANKS];
} APPLE_NVRAM_PARSED;

typedef int (*APPLE_NVRAM_VAR_CALLBACK)(
    int IsSystem,
    const uint8_t *Key,
    uint32_t KeyLen,
    const uint8_t *Val,
    uint32_t ValLen,
    void *UserCtx
    );

uint32_t
AppleNvramCrc32(const uint8_t *Data, size_t Len);

uint32_t
AppleNvramAdler32(const uint8_t *Data, size_t Len);

/*
 * Parse an Apple NOR NVRAM partition buffer (v3 preferred, falls back to v1/v2).
 * Returns 1 if at least one valid bank was parsed, 0 otherwise.
 */
int
AppleNvramParse(
    const uint8_t *Buf,
    size_t Len,
    APPLE_NVRAM_PARSED *Out
    );

/*
 * Look up an active variable in the active bank of a previously parsed NVRAM buffer.
 * For v1/v2 values, RLE 0xFF escape sequences are decoded into UnescapeBuf (if provided).
 * For v3 values, *ValOut points directly into Buf (unless UnescapeBuf is used).
 * Returns 1 if found, 0 if not found or buffer too small.
 */
int
AppleNvramFindVar(
    const uint8_t *Buf,
    size_t Len,
    const APPLE_NVRAM_PARSED *Parsed,
    int IsSystem,
    const char *Key,
    const uint8_t **ValOut,
    uint32_t *ValLenOut,
    uint8_t *UnescapeBuf,
    size_t UnescapeCap
    );

/*
 * Enumerate all active variables in the active bank.
 * Callback receives unescaped values (uses a 4096-byte stack decode buffer for v1/v2).
 * Return non-zero from callback to continue, 0 to stop early.
 */
int
AppleNvramEnumVars(
    const uint8_t *Buf,
    size_t Len,
    const APPLE_NVRAM_PARSED *Parsed,
    APPLE_NVRAM_VAR_CALLBACK Cb,
    void *UserCtx
    );

/*
 * Strictly validate a single 64 KiB bank image for ExpectedFormat and ExpectedGen.
 * Checks header integrity, CRCs/Adler32, size limits, no trailing garbage (v3),
 * and optionally requires a non-empty system:boot-volume (>= 16 bytes).
 * Returns 1 if valid, 0 otherwise.
 */
int
AppleNvramValidateSingleBank(
    uint32_t ExpectedFormat,
    const uint8_t *Bank64K,
    size_t BankLen,
    uint32_t ExpectedGen,
    int RequireBootVolume
    );

/*
 * Build the next inactive bank image by cloning the active bank and updating
 * or removing (IsSystem, Key). Preserves exact original GUIDs and attrs for all
 * untouched v3 variables and validates the resulting bank before returning 1.
 * Refuses to remove system:boot-volume.
 */
int
AppleNvramBuildNextBank(
    const uint8_t *FullNvram,
    size_t FullLen,
    const APPLE_NVRAM_PARSED *Parsed,
    int IsSystem,
    const char *Key,
    const uint8_t *NewVal,
    uint32_t NewValLen,
    int RemoveVar,
    uint32_t *TargetBankOut,
    uint32_t *NewGenOut,
    uint8_t *OutBank64K,
    size_t OutCap
    );

#endif /* APPLE_NVRAM_FORMAT_H_ */
