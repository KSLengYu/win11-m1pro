/* SPDX-License-Identifier: MIT */
/*
 * AppleNvramSpiNor.h - Portable Apple SPI + JEDEC SPI NOR core (Phase 3B).
 *
 * Supports read (0x9F RDID, 0x05 RDSR, 0x03 READ, 0xAB DPD wake) and safe
 * single-bank 4 KiB sector erase / 256 B page program (0x06 WREN, 0x04 WRDI,
 * 0x20 SE, 0x02 PP) strictly restricted to >= 0x700000 and 64 KiB banks.
 * Never writes Status Register (0x01).
 * All NOR transactions use single-segment full-duplex framing (TXCNT == RXCNT).
 */
#ifndef APPLE_NVRAM_SPI_NOR_H_
#define APPLE_NVRAM_SPI_NOR_H_

#include <stddef.h>
#include <stdint.h>

#define APPLE_NVRAM_SPI_TIMEOUT_US      500000ULL
#define APPLE_NVRAM_NOR_MIN_SAFE_ADDR   0x700000ULL
#define APPLE_NVRAM_NOR_READ_CHUNK      4096u
#define APPLE_NVRAM_NOR_SECTOR_SIZE     4096u
#define APPLE_NVRAM_NOR_PAGE_SIZE       256u
#define APPLE_NVRAM_NOR_BANK_SIZE       65536u
#define APPLE_NVRAM_NOR_ERASE_TO_US     5000000ULL
#define APPLE_NVRAM_NOR_PROG_TO_US      200000ULL
#define APPLE_NVRAM_NOR_SCRATCH_SIZE    (4u + APPLE_NVRAM_NOR_READ_CHUNK)

typedef uint32_t (*APPLE_NVRAM_SPI_READ32)(void *Context, uint32_t Offset);
typedef void     (*APPLE_NVRAM_SPI_WRITE32)(void *Context, uint32_t Offset, uint32_t Value);
typedef uint64_t (*APPLE_NVRAM_SPI_GET_TIME_US)(void *Context);
typedef void     (*APPLE_NVRAM_SPI_STALL_US)(void *Context, uint32_t Microseconds);
typedef void     (*APPLE_NVRAM_SPI_SET_CS)(void *Context, int Active);

typedef struct _APPLE_NVRAM_SPI_IO {
    void *Context;
    APPLE_NVRAM_SPI_READ32 Read32;
    APPLE_NVRAM_SPI_WRITE32 Write32;
    APPLE_NVRAM_SPI_GET_TIME_US GetTimeUs;
    APPLE_NVRAM_SPI_STALL_US StallUs;
    APPLE_NVRAM_SPI_SET_CS SetExternalCs;
} APPLE_NVRAM_SPI_IO;

typedef struct _APPLE_NVRAM_SPI_PREINIT_REGS {
    uint32_t Cfg;
    uint32_t Pin;
    uint32_t ClkDiv;
    uint32_t ShiftCfg;
    uint32_t PinCfg;
    uint32_t SckCfg;
    uint32_t SckPhases;
    uint32_t UnkPhase;
} APPLE_NVRAM_SPI_PREINIT_REGS;

typedef enum _APPLE_NVRAM_SPI_STATUS {
    AppleNvramSpiOk = 0,
    AppleNvramSpiInvalidArg,
    AppleNvramSpiClockOutOfRange,
    AppleNvramSpiTimeout,
    AppleNvramSpiFifoError,
    AppleNvramSpiIncomplete,
    AppleNvramSpiBadJedecId,
    AppleNvramSpiOutOfBounds,
    AppleNvramSpiWriteEnableFailed,
    AppleNvramSpiVerifyMismatch
} APPLE_NVRAM_SPI_STATUS;

APPLE_NVRAM_SPI_STATUS
AppleNvramSpiInit(
    const APPLE_NVRAM_SPI_IO *Io,
    uint32_t RefClkHz,
    uint32_t MaxBusHz,
    APPLE_NVRAM_SPI_PREINIT_REGS *PreInitOut,
    uint32_t *ShiftCfgAfter,
    uint32_t *ClkDivOut
    );

void
AppleNvramSpiShutdown(
    const APPLE_NVRAM_SPI_IO *Io
    );

APPLE_NVRAM_SPI_STATUS
AppleNvramSpiTransferSegment(
    const APPLE_NVRAM_SPI_IO *Io,
    const uint8_t *Tx,
    uint8_t *Rx,
    size_t Length,
    uint64_t TimeoutUs
    );

APPLE_NVRAM_SPI_STATUS
AppleNvramNorWakeFromDpd(
    const APPLE_NVRAM_SPI_IO *Io
    );

APPLE_NVRAM_SPI_STATUS
AppleNvramNorReadId(
    const APPLE_NVRAM_SPI_IO *Io,
    uint8_t IdOut[3],
    uint32_t *CapacityBytesOut,
    uint8_t RawRxOut[4]
    );

APPLE_NVRAM_SPI_STATUS
AppleNvramNorReadStatus(
    const APPLE_NVRAM_SPI_IO *Io,
    uint8_t *StatusReg1Out
    );

APPLE_NVRAM_SPI_STATUS
AppleNvramNorReadRange(
    const APPLE_NVRAM_SPI_IO *Io,
    uint64_t FlashBase,
    uint64_t FlashLimit,
    uint64_t Addr,
    uint8_t *Buf,
    size_t Length,
    uint8_t *TxScratch,
    uint8_t *RxScratch,
    size_t ScratchCap
    );

APPLE_NVRAM_SPI_STATUS
AppleNvramNorEraseProgramBank(
    const APPLE_NVRAM_SPI_IO *Io,
    uint64_t FlashBase,
    uint64_t FlashLimit,
    uint64_t BankAddr,
    const uint8_t *Data64K,
    uint8_t *VerifyBuf64K,
    uint8_t *TxScratch,
    uint8_t *RxScratch,
    size_t ScratchCap,
    uint32_t *SectorsErasedOut,
    uint32_t *PagesProgrammedOut
    );

#endif /* APPLE_NVRAM_SPI_NOR_H_ */
