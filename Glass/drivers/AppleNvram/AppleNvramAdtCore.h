/* SPDX-License-Identifier: MIT */
/*
 * AppleNvramAdtCore.h - Portable ADT discovery for /arm-io/spi1/spinor/anvram.
 *
 * Strictly targets SPI1 (does not fall back to QSPI). Reuses AppleAdtCore.h
 * zero-allocation helpers.
 */
#ifndef APPLE_NVRAM_ADT_CORE_H_
#define APPLE_NVRAM_ADT_CORE_H_

#include <stdint.h>

#define APPLE_NVRAM_ADT_MAX_PMGR_POWER  16u
#define APPLE_NVRAM_ADT_MIN_OFFSET      0x700000ULL
#define APPLE_NVRAM_ADT_MIN_SIZE        0x20000ULL   /* 128 KiB */
#define APPLE_NVRAM_ADT_MAX_SIZE        0x100000ULL  /* 1 MiB */
#define APPLE_NVRAM_ADT_MIN_SPI_SIZE    0x4000ULL

typedef struct _APPLE_NVRAM_ADT_TOPOLOGY {
    uint32_t ChipId;
    uint32_t CompatChipId;
    uint32_t SpiRegValid;
    uint32_t AnvramValid;
    uint32_t PmgrPowerCount;
    uint32_t Reserved;
    uint64_t SpiPa;
    uint64_t SpiSize;
    uint64_t Gpio0Pa;
    uint64_t Gpio0Size;
    uint64_t NvramOffset;
    uint64_t NvramSize;
    uint32_t AnvramBankSize;
    uint32_t AnvramBankCount;
    uint64_t PmgrPowerAddrs[APPLE_NVRAM_ADT_MAX_PMGR_POWER];
} APPLE_NVRAM_ADT_TOPOLOGY;

/*
 * Parse a live ADT buffer to discover /arm-io/spi1 MMIO physical address,
 * PMGR parent-before-child power-state register addresses, and the
 * /arm-io/spi1/spinor/anvram flash partition extent.
 *
 * Returns 1 on valid, safety-checked SPI1 NVRAM topology; 0 otherwise.
 */
int
AppleNvramAdtQuery(
    const uint8_t *Buf,
    uint32_t Size,
    APPLE_NVRAM_ADT_TOPOLOGY *Out
    );

#endif /* APPLE_NVRAM_ADT_CORE_H_ */
