/* SPDX-License-Identifier: MIT */
/*
 * AppleNvramSpiNor.c - Portable Apple SPI + JEDEC NOR core (Phase 3B).
 *
 * Register map matches Linux drivers/spi/spi-apple.c and aura/proxyclient/aura/hw/spi.py.
 * Uses single-segment full-duplex transfers (TXCNT == RXCNT) matching AppleSpi3Diag.
 * Polled mode enforces an outer-loop deadline on every iteration so a stuck
 * IF_FIFO bit or gated clock can never hang the kernel.
 */

#include "AppleNvramSpiNor.h"

#define SPI_CTRL                  0x000u
#define SPI_CTRL_RUN              (1u << 0)
#define SPI_CTRL_TX_RESET         (1u << 2)
#define SPI_CTRL_RX_RESET         (1u << 3)

#define SPI_CFG                   0x004u
#define SPI_CFG_MODE_IRQ          (1u << 5)

#define SPI_PIN                   0x00cu
#define SPI_PIN_CS                (1u << 1)

#define SPI_TXDATA                0x010u
#define SPI_RXDATA                0x020u
#define SPI_CLKDIV                0x030u
#define SPI_CLKDIV_MAX            0x7ffu
#define SPI_RXCNT                 0x034u
#define SPI_TXCNT                 0x04cu

#define SPI_FIFOSTAT              0x10cu
#define SPI_FIFOSTAT_TX_SHIFT     8u
#define SPI_FIFOSTAT_RX_SHIFT     24u
#define SPI_FIFOSTAT_LEVEL_MASK   0xffu

#define SPI_IE_XFER               0x130u
#define SPI_IF_XFER               0x134u
#define SPI_XFER_RX_COMPLETE      (1u << 0)
#define SPI_XFER_TX_COMPLETE      (1u << 1)

#define SPI_IE_FIFO               0x138u
#define SPI_IF_FIFO               0x13cu
#define SPI_FIFO_RX_UNDERRUN      (1u << 16)
#define SPI_FIFO_TX_OVERFLOW      (1u << 17)

#define SPI_SHIFTCFG              0x150u
#define SPI_SHIFTCFG_CLK_ENABLE   (1u << 0)
#define SPI_SHIFTCFG_CS_ENABLE    (1u << 1)
#define SPI_SHIFTCFG_RX_FIX       (1u << 2)
#define SPI_SHIFTCFG_TX_ENABLE    (1u << 10)
#define SPI_SHIFTCFG_RX_ENABLE    (1u << 11)
#define SPI_SHIFTCFG_BITS_MASK    (0x3fu << 16)
#define SPI_SHIFTCFG_OVERRIDE_CS  (1u << 24)

#define SPI_PINCFG                0x154u
#define SPI_PINCFG_KEEP_CS        (1u << 1)
#define SPI_PINCFG_CS_IDLE_VAL    (1u << 9)

#define SPI_DELAY_PRE             0x160u
#define SPI_SCKCFG                0x164u
#define SPI_DELAY_POST            0x168u
#define SPI_SCKPHASES             0x180u
#define SPI_UNK_PHASE             0x18cu

#define SPI_FIFO_DEPTH            16u

/* JEDEC SPI NOR opcodes (NEVER includes Status Register Write 0x01) */
#define NOR_OP_PAGE_PROGRAM       0x02u
#define NOR_OP_READ_DATA          0x03u
#define NOR_OP_WRITE_DISABLE      0x04u
#define NOR_OP_READ_STATUS1       0x05u
#define NOR_OP_WRITE_ENABLE       0x06u
#define NOR_OP_SECTOR_ERASE       0x20u
#define NOR_OP_READ_ID            0x9fu
#define NOR_OP_RELEASE_DPD        0xabu

#define NOR_SR1_WIP               0x01u
#define NOR_SR1_WEL               0x02u

static int
SpiIoValid(const APPLE_NVRAM_SPI_IO *Io)
{
    return (Io != NULL &&
            Io->Read32 != NULL &&
            Io->Write32 != NULL &&
            Io->GetTimeUs != NULL &&
            Io->StallUs != NULL);
}

static void
SpiSetCs(const APPLE_NVRAM_SPI_IO *Io, int Active)
{
    uint32_t pin = Io->Read32(Io->Context, SPI_PIN);
    if (Active)
        pin &= ~SPI_PIN_CS;
    else
        pin |= SPI_PIN_CS;
    Io->Write32(Io->Context, SPI_PIN, pin);
    if (Io->SetExternalCs != NULL) {
        Io->SetExternalCs(Io->Context, Active);
        Io->StallUs(Io->Context, 1u);
    }
}

APPLE_NVRAM_SPI_STATUS
AppleNvramSpiInit(
    const APPLE_NVRAM_SPI_IO *Io,
    uint32_t RefClkHz,
    uint32_t MaxBusHz,
    APPLE_NVRAM_SPI_PREINIT_REGS *PreInitOut,
    uint32_t *ShiftCfgAfter,
    uint32_t *ClkDivOut
    )
{
    uint32_t divider;
    uint32_t shiftCfg;
    uint32_t pinCfg;

    if (!SpiIoValid(Io) || RefClkHz == 0u || MaxBusHz == 0u)
        return AppleNvramSpiInvalidArg;

    divider = RefClkHz / MaxBusHz;
    if ((RefClkHz % MaxBusHz) != 0u)
        divider++;
    if (divider == 0u || divider > SPI_CLKDIV_MAX)
        return AppleNvramSpiClockOutOfRange;

    shiftCfg = Io->Read32(Io->Context, SPI_SHIFTCFG);
    if (PreInitOut != NULL) {
        PreInitOut->Cfg       = Io->Read32(Io->Context, SPI_CFG);
        PreInitOut->Pin       = Io->Read32(Io->Context, SPI_PIN);
        PreInitOut->ClkDiv    = Io->Read32(Io->Context, SPI_CLKDIV);
        PreInitOut->ShiftCfg  = shiftCfg;
        PreInitOut->PinCfg    = Io->Read32(Io->Context, SPI_PINCFG);
        PreInitOut->SckCfg    = Io->Read32(Io->Context, SPI_SCKCFG);
        PreInitOut->SckPhases = Io->Read32(Io->Context, SPI_SCKPHASES);
        PreInitOut->UnkPhase  = Io->Read32(Io->Context, SPI_UNK_PHASE);
    }

    /* Deassert CS before reconfiguring controller. */
    Io->Write32(Io->Context, SPI_PIN, SPI_PIN_CS);

    /* Preserve bit 2 (RX_FIX) and other platform bits; clear OVERRIDE_CS and set 8-bit words. */
    shiftCfg &= ~(SPI_SHIFTCFG_OVERRIDE_CS | SPI_SHIFTCFG_BITS_MASK);
    shiftCfg |= (8u << 16);
    if ((shiftCfg & (SPI_SHIFTCFG_CLK_ENABLE |
                     SPI_SHIFTCFG_TX_ENABLE |
                     SPI_SHIFTCFG_RX_ENABLE)) == 0u) {
        shiftCfg |= SPI_SHIFTCFG_CLK_ENABLE |
                    SPI_SHIFTCFG_CS_ENABLE |
                    SPI_SHIFTCFG_RX_FIX |
                    SPI_SHIFTCFG_TX_ENABLE |
                    SPI_SHIFTCFG_RX_ENABLE;
    }
    Io->Write32(Io->Context, SPI_SHIFTCFG, shiftCfg);

    pinCfg = Io->Read32(Io->Context, SPI_PINCFG);
    pinCfg = (pinCfg & ~SPI_PINCFG_CS_IDLE_VAL) | SPI_PINCFG_KEEP_CS;
    Io->Write32(Io->Context, SPI_PINCFG, pinCfg);

    Io->Write32(Io->Context, SPI_CTRL, SPI_CTRL_RX_RESET | SPI_CTRL_TX_RESET);
    Io->Write32(Io->Context, SPI_CFG, SPI_CFG_MODE_IRQ);
    Io->Write32(Io->Context, SPI_IE_FIFO, 0u);
    Io->Write32(Io->Context, SPI_IE_XFER, 0u);
    Io->Write32(Io->Context, SPI_DELAY_PRE, 0u);
    Io->Write32(Io->Context, SPI_DELAY_POST, 0u);
    Io->Write32(Io->Context, SPI_CLKDIV, divider);

    if (ShiftCfgAfter != NULL)
        *ShiftCfgAfter = Io->Read32(Io->Context, SPI_SHIFTCFG);
    if (ClkDivOut != NULL)
        *ClkDivOut = divider;

    return AppleNvramSpiOk;
}

void
AppleNvramSpiShutdown(const APPLE_NVRAM_SPI_IO *Io)
{
    if (!SpiIoValid(Io))
        return;
    Io->Write32(Io->Context, SPI_CTRL, 0u);
    Io->Write32(Io->Context, SPI_IE_FIFO, 0u);
    Io->Write32(Io->Context, SPI_IE_XFER, 0u);
    SpiSetCs(Io, 0);
}

static size_t
SpiFillTx(const APPLE_NVRAM_SPI_IO *Io, const uint8_t **Tx, size_t *Rem)
{
    size_t pushed = 0u;
    uint32_t fifo;
    size_t level;
    size_t avail;
    size_t count;

    if (*Tx == NULL || *Rem == 0u)
        return 0u;

    fifo = Io->Read32(Io->Context, SPI_FIFOSTAT);
    level = (fifo >> SPI_FIFOSTAT_TX_SHIFT) & SPI_FIFOSTAT_LEVEL_MASK;
    avail = (level < SPI_FIFO_DEPTH) ? (SPI_FIFO_DEPTH - level) : 0u;
    count = (*Rem < avail) ? *Rem : avail;
    while (count-- != 0u) {
        Io->Write32(Io->Context, SPI_TXDATA, **Tx);
        (*Tx)++;
        (*Rem)--;
        pushed++;
    }
    return pushed;
}

static size_t
SpiDrainRx(const APPLE_NVRAM_SPI_IO *Io, uint8_t **Rx, size_t *Rem)
{
    size_t popped = 0u;
    uint32_t fifo;
    size_t count;

    if (*Rx == NULL || *Rem == 0u)
        return 0u;

    fifo = Io->Read32(Io->Context, SPI_FIFOSTAT);
    count = (fifo >> SPI_FIFOSTAT_RX_SHIFT) & SPI_FIFOSTAT_LEVEL_MASK;
    if (count > *Rem)
        count = *Rem;
    while (count-- != 0u) {
        **Rx = (uint8_t)Io->Read32(Io->Context, SPI_RXDATA);
        (*Rx)++;
        (*Rem)--;
        popped++;
    }
    return popped;
}

APPLE_NVRAM_SPI_STATUS
AppleNvramSpiTransferSegment(
    const APPLE_NVRAM_SPI_IO *Io,
    const uint8_t *Tx,
    uint8_t *Rx,
    size_t Length,
    uint64_t TimeoutUs
    )
{
    const uint8_t *txPtr = Tx;
    uint8_t *rxPtr = Rx;
    size_t remTx;
    size_t remRx;
    uint32_t xferFlags = 0u;
    uint64_t startUs;
    uint32_t fifoStatus;
    APPLE_NVRAM_SPI_STATUS status = AppleNvramSpiOk;

    if (!SpiIoValid(Io) || Length == 0u || Length > 0xffffffffu || (Tx == NULL && Rx == NULL))
        return AppleNvramSpiInvalidArg;
    if (TimeoutUs == 0ULL)
        TimeoutUs = APPLE_NVRAM_SPI_TIMEOUT_US;

    remTx = (Tx != NULL) ? Length : 0u;
    remRx = (Rx != NULL) ? Length : 0u;
    if (Tx != NULL)
        xferFlags |= SPI_XFER_TX_COMPLETE;
    if (Rx != NULL)
        xferFlags |= SPI_XFER_RX_COMPLETE;

    Io->Write32(Io->Context, SPI_CTRL, SPI_CTRL_RX_RESET | SPI_CTRL_TX_RESET);
    Io->Write32(Io->Context, SPI_IF_XFER, 0xffffffffu);
    Io->Write32(Io->Context, SPI_IF_FIFO, 0xffffffffu);
    Io->Write32(Io->Context, SPI_TXCNT, (uint32_t)remTx);
    Io->Write32(Io->Context, SPI_RXCNT, (uint32_t)remRx);

    (void)SpiFillTx(Io, &txPtr, &remTx);
    Io->Write32(Io->Context, SPI_CTRL, SPI_CTRL_RUN);
    (void)SpiFillTx(Io, &txPtr, &remTx);

    startUs = Io->GetTimeUs(Io->Context);
    while (xferFlags != 0u) {
        uint32_t ifXfer = Io->Read32(Io->Context, SPI_IF_XFER);
        uint32_t beforeFlags = xferFlags;
        size_t pushed;
        size_t popped;

        xferFlags &= ~ifXfer;
        pushed = SpiFillTx(Io, &txPtr, &remTx);
        popped = SpiDrainRx(Io, &rxPtr, &remRx);

        if (xferFlags == 0u)
            break;

        if ((Io->GetTimeUs(Io->Context) - startUs) >= TimeoutUs) {
            status = AppleNvramSpiTimeout;
            goto Stop;
        }

        if (pushed == 0u && popped == 0u && xferFlags == beforeFlags)
            Io->StallUs(Io->Context, 1u);
    }

    for (unsigned retries = 0u; retries < 100u && remRx != 0u; ++retries)
        (void)SpiDrainRx(Io, &rxPtr, &remRx);

    if (remTx != 0u || remRx != 0u)
        status = AppleNvramSpiIncomplete;

Stop:
    fifoStatus = Io->Read32(Io->Context, SPI_IF_FIFO);
    if (status == AppleNvramSpiOk &&
        (fifoStatus & (SPI_FIFO_RX_UNDERRUN | SPI_FIFO_TX_OVERFLOW)) != 0u) {
        status = AppleNvramSpiFifoError;
    }
    Io->Write32(Io->Context, SPI_CTRL, 0u);
    return status;
}

APPLE_NVRAM_SPI_STATUS
AppleNvramNorWakeFromDpd(const APPLE_NVRAM_SPI_IO *Io)
{
    uint8_t tx[1] = { NOR_OP_RELEASE_DPD };
    uint8_t rx[1] = { 0u };
    APPLE_NVRAM_SPI_STATUS st;

    if (!SpiIoValid(Io))
        return AppleNvramSpiInvalidArg;

    SpiSetCs(Io, 1);
    st = AppleNvramSpiTransferSegment(Io, tx, rx, sizeof(tx), APPLE_NVRAM_SPI_TIMEOUT_US);
    SpiSetCs(Io, 0);

    if (st == AppleNvramSpiOk)
        Io->StallUs(Io->Context, 100u);
    return st;
}

APPLE_NVRAM_SPI_STATUS
AppleNvramNorReadId(
    const APPLE_NVRAM_SPI_IO *Io,
    uint8_t IdOut[3],
    uint32_t *CapacityBytesOut,
    uint8_t RawRxOut[4]
    )
{
    uint8_t tx[4] = { NOR_OP_READ_ID, 0x00u, 0x00u, 0x00u };
    uint8_t rx[4] = { 0u, 0u, 0u, 0u };
    APPLE_NVRAM_SPI_STATUS st;

    if (!SpiIoValid(Io) || IdOut == NULL)
        return AppleNvramSpiInvalidArg;

    SpiSetCs(Io, 1);
    st = AppleNvramSpiTransferSegment(Io, tx, rx, sizeof(tx), APPLE_NVRAM_SPI_TIMEOUT_US);
    SpiSetCs(Io, 0);

    if (RawRxOut != NULL) {
        RawRxOut[0] = rx[0];
        RawRxOut[1] = rx[1];
        RawRxOut[2] = rx[2];
        RawRxOut[3] = rx[3];
    }

    if (st != AppleNvramSpiOk)
        return st;

    IdOut[0] = rx[1];
    IdOut[1] = rx[2];
    IdOut[2] = rx[3];

    if ((rx[1] == 0x00u && rx[2] == 0x00u && rx[3] == 0x00u) ||
        (rx[1] == 0xffu && rx[2] == 0xffu && rx[3] == 0xffu)) {
        return AppleNvramSpiBadJedecId;
    }

    uint8_t exp = rx[3];
    /* Macronix (0xC2) 1.8V MX25U series encodes density in 0x30..0x3C (e.g. C2 25 37 = 8 MiB). */
    if (rx[1] == 0xc2u && exp >= 0x30u && exp <= 0x3cu)
        exp = (uint8_t)(exp - 0x20u);

    if (exp < 0x10u || exp > 0x1cu)
        return AppleNvramSpiBadJedecId;

    if (CapacityBytesOut != NULL)
        *CapacityBytesOut = 1u << exp;

    return AppleNvramSpiOk;
}

APPLE_NVRAM_SPI_STATUS
AppleNvramNorReadStatus(
    const APPLE_NVRAM_SPI_IO *Io,
    uint8_t *StatusReg1Out
    )
{
    uint8_t tx[2] = { NOR_OP_READ_STATUS1, 0x00u };
    uint8_t rx[2] = { 0u, 0u };
    APPLE_NVRAM_SPI_STATUS st;

    if (!SpiIoValid(Io) || StatusReg1Out == NULL)
        return AppleNvramSpiInvalidArg;

    SpiSetCs(Io, 1);
    st = AppleNvramSpiTransferSegment(Io, tx, rx, sizeof(tx), APPLE_NVRAM_SPI_TIMEOUT_US);
    SpiSetCs(Io, 0);

    if (st == AppleNvramSpiOk)
        *StatusReg1Out = rx[1];
    return st;
}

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
    )
{
    size_t maxChunk;
    size_t done = 0u;

    if (!SpiIoValid(Io) || Buf == NULL || Length == 0u ||
        TxScratch == NULL || RxScratch == NULL || ScratchCap < (4u + 256u)) {
        return AppleNvramSpiInvalidArg;
    }
    if (FlashBase < APPLE_NVRAM_NOR_MIN_SAFE_ADDR || FlashLimit <= FlashBase)
        return AppleNvramSpiOutOfBounds;
    if (Addr < FlashBase || Addr > FlashLimit || (uint64_t)Length > (FlashLimit - Addr))
        return AppleNvramSpiOutOfBounds;
    /* 3-byte address opcode (0x03) requires < 16 MiB. */
    if ((Addr + (uint64_t)Length) > 0x1000000ULL)
        return AppleNvramSpiOutOfBounds;

    maxChunk = ScratchCap - 4u;
    if (maxChunk > APPLE_NVRAM_NOR_READ_CHUNK)
        maxChunk = APPLE_NVRAM_NOR_READ_CHUNK;

    while (done < Length) {
        size_t chunk = Length - done;
        uint64_t curAddr = Addr + (uint64_t)done;
        APPLE_NVRAM_SPI_STATUS st;

        if (chunk > maxChunk)
            chunk = maxChunk;

        TxScratch[0] = NOR_OP_READ_DATA;
        TxScratch[1] = (uint8_t)((curAddr >> 16) & 0xffu);
        TxScratch[2] = (uint8_t)((curAddr >> 8) & 0xffu);
        TxScratch[3] = (uint8_t)(curAddr & 0xffu);
        for (size_t i = 0u; i < chunk; ++i)
            TxScratch[4u + i] = 0x00u;

        SpiSetCs(Io, 1);
        st = AppleNvramSpiTransferSegment(Io, TxScratch, RxScratch, 4u + chunk,
                                          APPLE_NVRAM_SPI_TIMEOUT_US);
        SpiSetCs(Io, 0);

        if (st != AppleNvramSpiOk)
            return st;

        for (size_t i = 0u; i < chunk; ++i)
            Buf[done + i] = RxScratch[4u + i];

        done += chunk;
    }

    return AppleNvramSpiOk;
}

static APPLE_NVRAM_SPI_STATUS
NorWriteEnable(const APPLE_NVRAM_SPI_IO *Io)
{
    uint8_t tx[1] = { NOR_OP_WRITE_ENABLE };
    uint8_t rx[1] = { 0u };
    uint8_t sr = 0u;
    APPLE_NVRAM_SPI_STATUS st;

    SpiSetCs(Io, 1);
    st = AppleNvramSpiTransferSegment(Io, tx, rx, 1u, APPLE_NVRAM_SPI_TIMEOUT_US);
    SpiSetCs(Io, 0);
    if (st != AppleNvramSpiOk)
        return st;

    st = AppleNvramNorReadStatus(Io, &sr);
    if (st != AppleNvramSpiOk)
        return st;
    if ((sr & NOR_SR1_WEL) == 0u)
        return AppleNvramSpiWriteEnableFailed;
    return AppleNvramSpiOk;
}

static void
NorWriteDisable(const APPLE_NVRAM_SPI_IO *Io)
{
    uint8_t tx[1] = { NOR_OP_WRITE_DISABLE };
    uint8_t rx[1] = { 0u };

    SpiSetCs(Io, 1);
    (void)AppleNvramSpiTransferSegment(Io, tx, rx, 1u, APPLE_NVRAM_SPI_TIMEOUT_US);
    SpiSetCs(Io, 0);
}

static APPLE_NVRAM_SPI_STATUS
NorWaitWipClear(const APPLE_NVRAM_SPI_IO *Io, uint64_t TimeoutUs, uint32_t PollDelayUs)
{
    uint64_t startUs = Io->GetTimeUs(Io->Context);
    for (;;) {
        uint8_t sr = 0u;
        APPLE_NVRAM_SPI_STATUS st = AppleNvramNorReadStatus(Io, &sr);
        if (st != AppleNvramSpiOk)
            return st;
        if ((sr & NOR_SR1_WIP) == 0u)
            return AppleNvramSpiOk;
        if ((Io->GetTimeUs(Io->Context) - startUs) >= TimeoutUs)
            return AppleNvramSpiTimeout;
        if (PollDelayUs > 0u)
            Io->StallUs(Io->Context, PollDelayUs);
    }
}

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
    )
{
    APPLE_NVRAM_SPI_STATUS st = AppleNvramSpiOk;
    uint32_t sectorsErased = 0u;
    uint32_t pagesProgrammed = 0u;

    if (!SpiIoValid(Io) || Data64K == NULL || VerifyBuf64K == NULL ||
        TxScratch == NULL || RxScratch == NULL ||
        ScratchCap < (4u + APPLE_NVRAM_NOR_PAGE_SIZE)) {
        return AppleNvramSpiInvalidArg;
    }
    if (FlashBase < APPLE_NVRAM_NOR_MIN_SAFE_ADDR ||
        FlashLimit <= FlashBase ||
        FlashLimit > 0x1000000ULL) {
        return AppleNvramSpiOutOfBounds;
    }
    if ((BankAddr & 0xffffULL) != 0ULL)
        return AppleNvramSpiOutOfBounds;
    if (BankAddr < FlashBase || BankAddr >= FlashLimit ||
        (uint64_t)APPLE_NVRAM_NOR_BANK_SIZE > (FlashLimit - BankAddr)) {
        return AppleNvramSpiOutOfBounds;
    }

    st = NorWaitWipClear(Io, APPLE_NVRAM_NOR_ERASE_TO_US, 100u);
    if (st != AppleNvramSpiOk)
        return st;

    /* Erase 16 x 4 KiB sectors covering this 64 KiB bank. */
    for (uint32_t s = 0u; s < (APPLE_NVRAM_NOR_BANK_SIZE / APPLE_NVRAM_NOR_SECTOR_SIZE); ++s) {
        uint64_t sectorAddr = BankAddr + (uint64_t)s * APPLE_NVRAM_NOR_SECTOR_SIZE;
        uint8_t tx[4];
        uint8_t rx[4] = { 0u, 0u, 0u, 0u };

        st = NorWriteEnable(Io);
        if (st != AppleNvramSpiOk)
            goto Out;

        tx[0] = NOR_OP_SECTOR_ERASE;
        tx[1] = (uint8_t)((sectorAddr >> 16) & 0xffu);
        tx[2] = (uint8_t)((sectorAddr >> 8) & 0xffu);
        tx[3] = (uint8_t)(sectorAddr & 0xffu);

        SpiSetCs(Io, 1);
        st = AppleNvramSpiTransferSegment(Io, tx, rx, 4u, APPLE_NVRAM_SPI_TIMEOUT_US);
        SpiSetCs(Io, 0);
        if (st != AppleNvramSpiOk)
            goto Out;

        st = NorWaitWipClear(Io, APPLE_NVRAM_NOR_ERASE_TO_US, 1000u);
        if (st != AppleNvramSpiOk)
            goto Out;

        sectorsErased++;
    }

    /* Program only non-all-0xFF 256-byte pages. */
    for (uint32_t p = 0u; p < (APPLE_NVRAM_NOR_BANK_SIZE / APPLE_NVRAM_NOR_PAGE_SIZE); ++p) {
        uint32_t pageOff = p * APPLE_NVRAM_NOR_PAGE_SIZE;
        uint64_t pageAddr = BankAddr + (uint64_t)pageOff;
        int allFf = 1;

        for (uint32_t i = 0u; i < APPLE_NVRAM_NOR_PAGE_SIZE; ++i) {
            if (Data64K[pageOff + i] != 0xffu) {
                allFf = 0;
                break;
            }
        }
        if (allFf)
            continue;

        st = NorWriteEnable(Io);
        if (st != AppleNvramSpiOk)
            goto Out;

        TxScratch[0] = NOR_OP_PAGE_PROGRAM;
        TxScratch[1] = (uint8_t)((pageAddr >> 16) & 0xffu);
        TxScratch[2] = (uint8_t)((pageAddr >> 8) & 0xffu);
        TxScratch[3] = (uint8_t)(pageAddr & 0xffu);
        for (uint32_t i = 0u; i < APPLE_NVRAM_NOR_PAGE_SIZE; ++i)
            TxScratch[4u + i] = Data64K[pageOff + i];

        SpiSetCs(Io, 1);
        st = AppleNvramSpiTransferSegment(Io, TxScratch, RxScratch,
                                          4u + APPLE_NVRAM_NOR_PAGE_SIZE,
                                          APPLE_NVRAM_SPI_TIMEOUT_US);
        SpiSetCs(Io, 0);
        if (st != AppleNvramSpiOk)
            goto Out;

        st = NorWaitWipClear(Io, APPLE_NVRAM_NOR_PROG_TO_US, 100u);
        if (st != AppleNvramSpiOk)
            goto Out;

        pagesProgrammed++;
    }

Out:
    NorWriteDisable(Io);

    if (st != AppleNvramSpiOk)
        return st;

    st = AppleNvramNorReadRange(Io, FlashBase, FlashLimit, BankAddr,
                                VerifyBuf64K, APPLE_NVRAM_NOR_BANK_SIZE,
                                TxScratch, RxScratch, ScratchCap);
    if (st != AppleNvramSpiOk)
        return st;

    for (uint32_t i = 0u; i < APPLE_NVRAM_NOR_BANK_SIZE; ++i) {
        if (VerifyBuf64K[i] != Data64K[i])
            return AppleNvramSpiVerifyMismatch;
    }

    if (SectorsErasedOut != NULL)
        *SectorsErasedOut = sectorsErased;
    if (PagesProgrammedOut != NULL)
        *PagesProgrammedOut = pagesProgrammed;

    return AppleNvramSpiOk;
}
