/* SPDX-License-Identifier: MIT */
/*
 * AppleNvramCoreTests.c - Host unit tests for AppleNvram portable cores:
 *   1. ADT discovery (/arm-io/spi1/spinor/anvram + PMGR parent ordering)
 *   2. Apple SPI controller + JEDEC SPI NOR read-only mock & timeout safety
 *   3. Apple NVRAM v3 & v1/v2 parsing, CRC32/Adler32, RLE unescape, var lookup
 *   4. GPT + APFS container scan (leaf & 2-level OMAP B-tree, xid selection)
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../AppleNvramAdtCore.h"
#include "../AppleNvramSpiNor.h"
#include "../AppleNvramFormat.h"
#include "../AppleNvramApfs.h"

static int g_TestsRun = 0;
static int g_TestsFailed = 0;

static void
Check(int Cond, const char *Msg)
{
    g_TestsRun++;
    if (!Cond) {
        fprintf(stderr, "FAIL: %s\n", Msg);
        g_TestsFailed++;
    }
}

/* -------------------------------------------------------------------------- */
/* Helper: Little-endian writers                                              */
/* -------------------------------------------------------------------------- */

static void Wr16(uint8_t *P, uint16_t V)
{
    P[0] = (uint8_t)(V & 0xffu);
    P[1] = (uint8_t)((V >> 8) & 0xffu);
}

static void Wr32(uint8_t *P, uint32_t V)
{
    P[0] = (uint8_t)(V & 0xffu);
    P[1] = (uint8_t)((V >> 8) & 0xffu);
    P[2] = (uint8_t)((V >> 16) & 0xffu);
    P[3] = (uint8_t)((V >> 24) & 0xffu);
}

static void Wr64(uint8_t *P, uint64_t V)
{
    Wr32(P, (uint32_t)(V & 0xffffffffULL));
    Wr32(P + 4, (uint32_t)(V >> 32));
}

/* -------------------------------------------------------------------------- */
/* 1. ADT Builder & Tests                                                     */
/* -------------------------------------------------------------------------- */

typedef struct _ADT_BUILDER {
    uint8_t Buf[8192];
    uint32_t Pos;
} ADT_BUILDER;

static void AdtBeginNode(ADT_BUILDER *B, uint32_t NProps, uint32_t NChildren)
{
    Wr32(B->Buf + B->Pos, NProps);
    Wr32(B->Buf + B->Pos + 4, NChildren);
    B->Pos += 8u;
}

static void AdtProp(ADT_BUILDER *B, const char *Name, const void *Val, uint32_t Len)
{
    uint32_t aligned = (Len + 3u) & ~3u;
    memset(B->Buf + B->Pos, 0, 36u + aligned);
    strncpy((char *)(B->Buf + B->Pos), Name, 31u);
    Wr32(B->Buf + B->Pos + 32u, Len);
    if (Len > 0u)
        memcpy(B->Buf + B->Pos + 36u, Val, Len);
    B->Pos += 36u + aligned;
}

static void AdtPropStr(ADT_BUILDER *B, const char *Name, const char *Str)
{
    AdtProp(B, Name, Str, (uint32_t)strlen(Str) + 1u);
}

static void AdtPropU32(ADT_BUILDER *B, const char *Name, uint32_t Val)
{
    uint8_t tmp[4];
    Wr32(tmp, Val);
    AdtProp(B, Name, tmp, 4u);
}

static uint32_t BuildSyntheticAdt(
    ADT_BUILDER *B,
    const char *CtrlName,
    int IncludeAnvram,
    int Use64BitAnvramReg,
    uint64_t NvramOff,
    uint64_t NvramSize
    )
{
    memset(B, 0, sizeof(*B));

    /* root: device-tree (1 prop, 2 children: chosen, arm-io) */
    AdtBeginNode(B, 1u, 2u);
    AdtPropStr(B, "name", "device-tree");

    /* /chosen */
    AdtBeginNode(B, 2u, 0u);
    AdtPropStr(B, "name", "chosen");
    AdtPropU32(B, "chip-id", 0x6000u);

    /* /arm-io (3 props, 2 children: pmgr, ctrl) */
    AdtBeginNode(B, 3u, 2u);
    AdtPropStr(B, "name", "arm-io");
    {
        const char compat[] = "arm-io,t6000\0";
        AdtProp(B, "compatible", compat, sizeof(compat));
    }
    {
        uint8_t ranges[24];
        Wr64(ranges + 0, 0x0000000000000000ULL);  /* bus */
        Wr64(ranges + 8, 0x0000000200000000ULL);  /* parent PA */
        Wr64(ranges + 16, 0x0000000200000000ULL); /* size 8 GiB */
        AdtProp(B, "ranges", ranges, sizeof(ranges));
    }

    /* /arm-io/pmgr with ps_sio (id=1) -> ps_spi_p (id=2) -> ps_spi1 (id=3) */
    AdtBeginNode(B, 4u, 0u);
    AdtPropStr(B, "name", "pmgr");
    {
        uint8_t reg[16];
        Wr64(reg + 0, 0x000000008e580000ULL); /* -> PA 0x28e580000 */
        Wr64(reg + 8, 0xc000ULL);
        AdtProp(B, "reg", reg, sizeof(reg));
    }
    {
        uint8_t psRegs[12];
        Wr32(psRegs + 0, 0u);
        Wr32(psRegs + 4, 0u);
        Wr32(psRegs + 8, 0xc000u);
        AdtProp(B, "ps-regs", psRegs, sizeof(psRegs));
    }
    {
        uint8_t devs[3u * 48u];
        memset(devs, 0, sizeof(devs));
        /* dev 0: id=1 (sio), no parent, entryOff = 0x30 << 3 = 0x180 */
        devs[0 * 48 + 0x0a] = 0x30u;
        devs[0 * 48 + 0x0b] = 0u;
        Wr16(devs + 0 * 48 + 0x1a, 1u);
        /* dev 1: id=2 (spi_p), parent=1, entryOff = 0x3d << 3 = 0x1e8 */
        Wr16(devs + 1 * 48 + 4, 1u);
        devs[1 * 48 + 0x0a] = 0x3du;
        devs[1 * 48 + 0x0b] = 0u;
        Wr16(devs + 1 * 48 + 0x1a, 2u);
        /* dev 2: id=3 (spi1), parent=2, entryOff = 0x3f << 3 = 0x1f8 */
        Wr16(devs + 2 * 48 + 4, 2u);
        devs[2 * 48 + 0x0a] = 0x3fu;
        devs[2 * 48 + 0x0b] = 0u;
        Wr16(devs + 2 * 48 + 0x1a, 3u);
        AdtProp(B, "devices", devs, sizeof(devs));
    }

    /* /arm-io/<ctrl> */
    AdtBeginNode(B, 3u, 1u);
    AdtPropStr(B, "name", CtrlName);
    {
        uint8_t reg[16];
        Wr64(reg + 0, 0x000000019b104000ULL); /* -> PA 0x39b104000 */
        Wr64(reg + 8, 0x4000ULL);
        AdtProp(B, "reg", reg, sizeof(reg));
    }
    AdtPropU32(B, "clock-gates", 3u);

    /* /arm-io/<ctrl>/spinor */
    AdtBeginNode(B, 3u, IncludeAnvram ? 1u : 0u);
    AdtPropStr(B, "name", "spinor");
    AdtPropU32(B, "#address-cells", Use64BitAnvramReg ? 2u : 1u);
    AdtPropU32(B, "#size-cells", Use64BitAnvramReg ? 2u : 1u);

    if (IncludeAnvram) {
        AdtBeginNode(B, 4u, 0u);
        AdtPropStr(B, "name", "anvram");
        if (Use64BitAnvramReg) {
            uint8_t reg[16];
            Wr64(reg + 0, NvramOff);
            Wr64(reg + 8, NvramSize);
            AdtProp(B, "reg", reg, sizeof(reg));
        } else {
            uint8_t reg[8];
            Wr32(reg + 0, (uint32_t)NvramOff);
            Wr32(reg + 4, (uint32_t)NvramSize);
            AdtProp(B, "reg", reg, sizeof(reg));
        }
        AdtPropU32(B, "nvram-bank-size", 0x10000u);
        AdtPropU32(B, "nvram-bank-count", 2u);
    }

    return B->Pos;
}

static void TestAdt(void)
{
    ADT_BUILDER b;
    APPLE_NVRAM_ADT_TOPOLOGY topo;
    uint32_t len;

    /* Valid 32-bit anvram reg */
    len = BuildSyntheticAdt(&b, "spi1", 1, 0, 0x700000ULL, 0x100000ULL);
    Check(AppleNvramAdtQuery(b.Buf, len, &topo) == 1, "ADT 32-bit anvram valid");
    Check(topo.ChipId == 0x6000u, "ADT ChipId == 0x6000");
    Check(topo.SpiPa == 0x39b104000ULL, "ADT SpiPa translated == 0x39b104000");
    Check(topo.SpiSize == 0x4000ULL, "ADT SpiSize == 0x4000");
    Check(topo.NvramOffset == 0x700000ULL, "ADT NvramOffset == 0x700000");
    Check(topo.NvramSize == 0x100000ULL, "ADT NvramSize == 0x100000");
    Check(topo.AnvramBankSize == 0x10000u && topo.AnvramBankCount == 2u, "ADT bank props parsed");
    Check(topo.PmgrPowerCount == 3u, "ADT PMGR count == 3");
    Check(topo.PmgrPowerAddrs[0] == 0x28e580180ULL, "ADT PMGR[0] == ps_sio");
    Check(topo.PmgrPowerAddrs[1] == 0x28e5801e8ULL, "ADT PMGR[1] == ps_spi_p");
    Check(topo.PmgrPowerAddrs[2] == 0x28e5801f8ULL, "ADT PMGR[2] == ps_spi1");

    /* Valid 64-bit anvram reg */
    len = BuildSyntheticAdt(&b, "spi1", 1, 1, 0x700000ULL, 0x80000ULL);
    Check(AppleNvramAdtQuery(b.Buf, len, &topo) == 1, "ADT 64-bit anvram valid");
    Check(topo.NvramSize == 0x80000ULL, "ADT 64-bit NvramSize == 0x80000");

    /* Reject qspi-only */
    len = BuildSyntheticAdt(&b, "qspi", 1, 0, 0x700000ULL, 0x100000ULL);
    Check(AppleNvramAdtQuery(b.Buf, len, &topo) == 0, "ADT rejects qspi-only");

    /* Reject missing anvram */
    len = BuildSyntheticAdt(&b, "spi1", 0, 0, 0, 0);
    Check(AppleNvramAdtQuery(b.Buf, len, &topo) == 0, "ADT rejects missing anvram");

    /* Reject offset < 0x700000 */
    len = BuildSyntheticAdt(&b, "spi1", 1, 0, 0x6f0000ULL, 0x100000ULL);
    Check(AppleNvramAdtQuery(b.Buf, len, &topo) == 0, "ADT rejects offset < 0x700000");

    /* Reject size > 1 MiB */
    len = BuildSyntheticAdt(&b, "spi1", 1, 0, 0x700000ULL, 0x200000ULL);
    Check(AppleNvramAdtQuery(b.Buf, len, &topo) == 0, "ADT rejects size > 1 MiB");
}

/* -------------------------------------------------------------------------- */
/* 2. Mock SPI Controller & JEDEC NOR Tests                                   */
/* -------------------------------------------------------------------------- */

typedef struct _MOCK_SPI {
    uint32_t Regs[0x200 / 4];
    uint8_t Flash[0x800000]; /* 8 MiB */
    uint8_t JedecId[3];
    uint8_t Sr1;

    uint8_t CmdBuf[4200];
    uint32_t CmdLen;
    uint8_t RxQueue[8192];
    uint32_t RxHead;
    uint32_t RxTail;
    uint32_t TxCount;
    uint32_t RxCount;
    uint32_t CsTransitions;
    uint32_t ExtCsTransitions;
    int CsActive;
    int ExtCsActive;
    int InDpd;
    int HangFifo;
    int Wel;
    int FailWel;
    uint32_t WipPolls;
    uint32_t SectorsErased;
    uint32_t PagesProgrammed;
    uint32_t WrdiCount;
    uint32_t CorruptByteAt; /* 0 = disabled */
    uint64_t NowUs;
} MOCK_SPI;

static uint32_t MockSpiRd32(void *Ctx, uint32_t Off)
{
    MOCK_SPI *m = (MOCK_SPI *)Ctx;
    if (Off == 0x020u) {
        if (m->RxHead < m->RxTail)
            return m->RxQueue[m->RxHead++];
        return 0u;
    }
    if (Off == 0x10cu) {
        uint32_t rxLevel = m->RxTail - m->RxHead;
        if (rxLevel > 16u)
            rxLevel = 16u;
        return (rxLevel << 24);
    }
    if (Off == 0x134u) {
        uint32_t v = m->Regs[Off / 4u];
        if (m->RxCount > 0u && !m->HangFifo && m->RxTail > 0u &&
            ((m->RxTail - m->RxHead) <= 16u || m->RxHead + 16u >= m->RxCount))
            v |= (1u << 0);
        return v;
    }
    if (Off < sizeof(m->Regs))
        return m->Regs[Off / 4u];
    return 0u;
}

static void MockHandleCommand(MOCK_SPI *m)
{
    m->RxHead = 0u;
    m->RxTail = 0u;
    if (m->CmdLen >= 1u && m->CmdBuf[0] == 0xabu) {
        m->InDpd = 0;
        m->RxQueue[m->RxTail++] = 0x00u;
    } else if (m->CmdLen >= 4u && m->CmdBuf[0] == 0x9fu) {
        m->RxQueue[m->RxTail++] = 0x00u; /* dummy byte shifted during opcode */
        if (m->InDpd) {
            m->RxQueue[m->RxTail++] = 0x00u;
            m->RxQueue[m->RxTail++] = 0x00u;
            m->RxQueue[m->RxTail++] = 0x00u;
        } else {
            m->RxQueue[m->RxTail++] = m->JedecId[0];
            m->RxQueue[m->RxTail++] = m->JedecId[1];
            m->RxQueue[m->RxTail++] = m->JedecId[2];
        }
    } else if (m->CmdLen >= 2u && m->CmdBuf[0] == 0x05u) {
        uint8_t sr = (uint8_t)(m->Sr1 & ~0x03u);
        if (m->Wel)
            sr |= 0x02u;
        if (m->WipPolls > 0u) {
            sr |= 0x01u;
            m->WipPolls--;
        }
        m->RxQueue[m->RxTail++] = 0x00u; /* dummy byte shifted during opcode */
        m->RxQueue[m->RxTail++] = m->InDpd ? 0x00u : sr;
    } else if (m->CmdLen >= 1u && m->CmdBuf[0] == 0x06u) {
        if (!m->InDpd && !m->FailWel)
            m->Wel = 1;
        m->RxQueue[m->RxTail++] = 0x00u;
    } else if (m->CmdLen >= 1u && m->CmdBuf[0] == 0x04u) {
        m->Wel = 0;
        m->WrdiCount++;
        m->RxQueue[m->RxTail++] = 0x00u;
    } else if (m->CmdLen >= 4u && m->CmdBuf[0] == 0x20u) {
        uint32_t addr = ((uint32_t)m->CmdBuf[1] << 16) |
                        ((uint32_t)m->CmdBuf[2] << 8) |
                        (uint32_t)m->CmdBuf[3];
        if (!m->InDpd && m->Wel && addr + 4096u <= sizeof(m->Flash)) {
            uint32_t base = addr & ~0xfffu;
            memset(m->Flash + base, 0xff, 4096u);
            m->Wel = 0;
            m->WipPolls = 2u;
            m->SectorsErased++;
        }
        for (uint32_t i = 0u; i < 4u; ++i)
            m->RxQueue[m->RxTail++] = 0x00u;
    } else if (m->CmdLen >= 4u && m->CmdBuf[0] == 0x02u) {
        uint32_t addr = ((uint32_t)m->CmdBuf[1] << 16) |
                        ((uint32_t)m->CmdBuf[2] << 8) |
                        (uint32_t)m->CmdBuf[3];
        uint32_t dataLen = m->CmdLen - 4u;
        if (!m->InDpd && m->Wel && addr + dataLen <= sizeof(m->Flash)) {
            for (uint32_t i = 0u; i < dataLen; ++i)
                m->Flash[addr + i] &= m->CmdBuf[4u + i];
            m->Wel = 0;
            m->WipPolls = 1u;
            m->PagesProgrammed++;
        }
        for (uint32_t i = 0u; i < m->CmdLen; ++i)
            m->RxQueue[m->RxTail++] = 0x00u;
    } else if (m->CmdLen >= 4u && m->CmdBuf[0] == 0x03u) {
        uint32_t addr = ((uint32_t)m->CmdBuf[1] << 16) |
                        ((uint32_t)m->CmdBuf[2] << 8) |
                        (uint32_t)m->CmdBuf[3];
        uint32_t dataLen = (m->CmdLen > 4u) ? (m->CmdLen - 4u) : 0u;
        m->RxQueue[m->RxTail++] = 0x00u;
        m->RxQueue[m->RxTail++] = 0x00u;
        m->RxQueue[m->RxTail++] = 0x00u;
        m->RxQueue[m->RxTail++] = 0x00u;
        for (uint32_t i = 0u; i < dataLen && addr + i < sizeof(m->Flash); ++i) {
            uint8_t byte = m->Flash[addr + i];
            if (m->CorruptByteAt != 0u && addr + i == m->CorruptByteAt)
                byte ^= 0x55u;
            m->RxQueue[m->RxTail++] = byte;
        }
    }
}

static void MockSpiWr32(void *Ctx, uint32_t Off, uint32_t Val)
{
    MOCK_SPI *m = (MOCK_SPI *)Ctx;
    if (Off == 0x00cu) {
        int newActive = ((Val & (1u << 1)) == 0u);
        if (newActive != m->CsActive) {
            m->CsActive = newActive;
            m->CsTransitions++;
            if (newActive) {
                m->CmdLen = 0u;
                m->RxHead = 0u;
                m->RxTail = 0u;
            }
        }
    } else if (Off == 0x010u) {
        if (m->CmdLen < sizeof(m->CmdBuf))
            m->CmdBuf[m->CmdLen++] = (uint8_t)(Val & 0xffu);
        if (!m->HangFifo && m->TxCount > 0u && m->CmdLen == m->TxCount && m->RxTail == 0u)
            MockHandleCommand(m);
    } else if (Off == 0x034u) {
        m->RxCount = Val;
    } else if (Off == 0x04cu) {
        m->TxCount = Val;
    } else if (Off == 0x134u) {
        m->Regs[Off / 4u] &= ~Val;
    } else if (Off == 0x13cu) {
        m->Regs[Off / 4u] &= ~Val;
    } else if (Off == 0x000u) {
        m->Regs[Off / 4u] = Val;
        if ((Val & 1u) != 0u && !m->HangFifo) {
            if (m->TxCount > 0u) {
                if (m->CmdLen >= m->TxCount)
                    MockHandleCommand(m);
                m->Regs[0x134u / 4u] |= (1u << 1);
            }
        } else if ((Val & 1u) != 0u && m->HangFifo) {
            /* Stuck IF_FIFO bit without IF_XFER completion */
            m->Regs[0x13cu / 4u] |= (1u << 5);
        }
    } else if (Off < sizeof(m->Regs)) {
        m->Regs[Off / 4u] = Val;
    }
}

static uint64_t MockGetTimeUs(void *Ctx)
{
    MOCK_SPI *m = (MOCK_SPI *)Ctx;
    m->NowUs += 100ULL;
    return m->NowUs;
}

static void MockStallUs(void *Ctx, uint32_t Us)
{
    MOCK_SPI *m = (MOCK_SPI *)Ctx;
    m->NowUs += Us;
}

static void MockSetExtCs(void *Ctx, int Active)
{
    MOCK_SPI *m = (MOCK_SPI *)Ctx;
    if (Active != m->ExtCsActive) {
        m->ExtCsActive = Active;
        m->ExtCsTransitions++;
    }
}

static void TestSpiNor(void)
{
    MOCK_SPI *m = (MOCK_SPI *)calloc(1, sizeof(*m));
    uint8_t txScratch[APPLE_NVRAM_NOR_SCRATCH_SIZE];
    uint8_t rxScratch[APPLE_NVRAM_NOR_SCRATCH_SIZE];
    Check(m != NULL, "alloc mock spi");
    if (!m)
        return;

    m->Regs[0x150u / 4u] = (1u << 24) | (32u << 16) | (1u << 11) | (1u << 10) | (1u << 2) | (1u << 1) | 1u;
    m->Regs[0x004u / 4u] = 0x20u;
    m->Regs[0x154u / 4u] = 0x02u;
    m->Regs[0x164u / 4u] = 0x1234u;
    m->JedecId[0] = 0xefu;
    m->JedecId[1] = 0x40u;
    m->JedecId[2] = 0x17u; /* 8 MiB */
    m->Sr1 = 0x02u;
    m->InDpd = 1; /* Start in Deep Power-Down to test 0xAB wake */
    for (uint32_t i = 0u; i < 6000u; ++i)
        m->Flash[0x700000u + i] = (uint8_t)((i * 37u + 13u) & 0xffu);

    APPLE_NVRAM_SPI_IO io = { m, MockSpiRd32, MockSpiWr32, MockGetTimeUs, MockStallUs, MockSetExtCs };
    APPLE_NVRAM_SPI_PREINIT_REGS pre;
    uint32_t after = 0u, clkDiv = 0u;
    memset(&pre, 0, sizeof(pre));
    Check(AppleNvramSpiInit(&io, 200000000u, 10000000u, &pre, &after, &clkDiv) == AppleNvramSpiOk,
          "SPI init ok");
    Check(clkDiv == 20u, "SPI clkDiv == 20");
    Check(pre.Cfg == 0x20u && pre.PinCfg == 0x02u && pre.SckCfg == 0x1234u, "SPI preinit snapshot");
    Check((after & (1u << 24)) == 0u, "SPI OVERRIDE_CS cleared");
    Check(((after >> 16) & 0x3fu) == 8u, "SPI BITS == 8");
    Check((after & (1u << 2)) != 0u, "SPI RX_FIX bit 2 preserved");

    /* Before 0xAB wake: RDID returns 00 00 00 */
    uint8_t id[3] = {0};
    uint8_t rawRx[4] = {0};
    uint32_t cap = 0u;
    Check(AppleNvramNorReadId(&io, id, &cap, rawRx) == AppleNvramSpiBadJedecId,
          "NOR RDID returns BadJedecId while in DPD");
    Check(rawRx[1] == 0x00u && rawRx[2] == 0x00u && rawRx[3] == 0x00u,
          "NOR raw RX captured while in DPD");

    /* Wake with 0xAB, then RDID succeeds */
    Check(AppleNvramNorWakeFromDpd(&io) == AppleNvramSpiOk, "NOR 0xAB wake ok");
    Check(AppleNvramNorReadId(&io, id, &cap, rawRx) == AppleNvramSpiOk, "NOR RDID ok after wake");
    Check(id[0] == 0xefu && id[1] == 0x40u && id[2] == 0x17u && cap == 0x800000u,
          "NOR RDID values + 8 MiB cap");
    Check(m->CsActive == 0 && m->ExtCsActive == 0, "CS & ExtCS deasserted after RDID");
    Check(m->ExtCsTransitions >= 4u, "ExtCS toggled around commands");

    /* Verify Macronix MX25U64 (C2 25 37) decodes to 8 MiB */
    m->JedecId[0] = 0xc2u;
    m->JedecId[1] = 0x25u;
    m->JedecId[2] = 0x37u;
    cap = 0u;
    Check(AppleNvramNorReadId(&io, id, &cap, rawRx) == AppleNvramSpiOk && cap == 0x800000u,
          "NOR Macronix C2 25 37 -> 8 MiB");

    uint8_t sr = 0u;
    Check(AppleNvramNorReadStatus(&io, &sr) == AppleNvramSpiOk && sr == 0x00u, "NOR RDSR ok");

    uint8_t readBuf[6000];
    memset(readBuf, 0, sizeof(readBuf));
    Check(AppleNvramNorReadRange(&io, 0x700000ULL, 0x800000ULL, 0x700000ULL,
                                 readBuf, sizeof(readBuf), txScratch, rxScratch,
                                 sizeof(txScratch)) == AppleNvramSpiOk,
          "NOR multi-chunk read ok");
    Check(memcmp(readBuf, m->Flash + 0x700000u, sizeof(readBuf)) == 0,
          "NOR multi-chunk read byte-exact");

    /* Out-of-bounds checks */
    Check(AppleNvramNorReadRange(&io, 0x600000ULL, 0x800000ULL, 0x600000ULL,
                                 readBuf, 16u, txScratch, rxScratch,
                                 sizeof(txScratch)) == AppleNvramSpiOutOfBounds,
          "NOR rejects base < 0x700000");
    Check(AppleNvramNorReadRange(&io, 0x700000ULL, 0x800000ULL, 0x7fff00ULL,
                                 readBuf, 512u, txScratch, rxScratch,
                                 sizeof(txScratch)) == AppleNvramSpiOutOfBounds,
          "NOR rejects read past limit");

    /* Timeout safety on stuck IF_FIFO */
    m->HangFifo = 1;
    m->NowUs = 0ULL;
    Check(AppleNvramNorReadId(&io, id, &cap, rawRx) == AppleNvramSpiTimeout,
          "SPI outer deadline breaks stuck IF_FIFO");
    Check(m->CsActive == 0, "CS deasserted after timeout");

    /* Phase 3B write-bank tests */
    m->HangFifo = 0;
    m->NowUs = 0ULL;
    uint8_t *bankData = (uint8_t *)malloc(APPLE_NVRAM_NOR_BANK_SIZE);
    uint8_t *verifyBuf = (uint8_t *)malloc(APPLE_NVRAM_NOR_BANK_SIZE);
    Check(bankData != NULL && verifyBuf != NULL, "alloc bank write test buffers");
    if (bankData && verifyBuf) {
        uint32_t secErased = 0u, pgProg = 0u;
        memset(bankData, 0xff, APPLE_NVRAM_NOR_BANK_SIZE);
        for (uint32_t i = 0u; i < 2048u; ++i)
            bankData[i] = (uint8_t)((i * 29u + 7u) & 0xffu);

        Check(AppleNvramNorEraseProgramBank(&io, 0x700000ULL, 0x800000ULL, 0x6f0000ULL,
                                            bankData, verifyBuf, txScratch, rxScratch,
                                            sizeof(txScratch), &secErased, &pgProg) == AppleNvramSpiOutOfBounds,
              "NOR write rejects addr < 0x700000");
        Check(AppleNvramNorEraseProgramBank(&io, 0x700000ULL, 0x800000ULL, 0x701000ULL,
                                            bankData, verifyBuf, txScratch, rxScratch,
                                            sizeof(txScratch), &secErased, &pgProg) == AppleNvramSpiOutOfBounds,
              "NOR write rejects unaligned bank addr");
        Check(AppleNvramNorEraseProgramBank(&io, 0x700000ULL, 0x710000ULL, 0x710000ULL,
                                            bankData, verifyBuf, txScratch, rxScratch,
                                            sizeof(txScratch), &secErased, &pgProg) == AppleNvramSpiOutOfBounds,
              "NOR write rejects bank past FlashLimit");

        /* WEL failure leaves flash untouched */
        memset(m->Flash + 0x710000u, 0xaa, APPLE_NVRAM_NOR_BANK_SIZE);
        m->FailWel = 1;
        m->SectorsErased = 0u;
        Check(AppleNvramNorEraseProgramBank(&io, 0x700000ULL, 0x800000ULL, 0x710000ULL,
                                            bankData, verifyBuf, txScratch, rxScratch,
                                            sizeof(txScratch), &secErased, &pgProg) == AppleNvramSpiWriteEnableFailed,
              "NOR write fails cleanly when WEL not set");
        Check(m->SectorsErased == 0u && m->Flash[0x710000u] == 0xaau,
              "NOR WEL failure did not erase flash");

        /* Happy-path sparse bank write (2 KiB data = 8 pages, 16 sectors erased) */
        m->FailWel = 0;
        m->SectorsErased = 0u;
        m->PagesProgrammed = 0u;
        m->WrdiCount = 0u;
        Check(AppleNvramNorEraseProgramBank(&io, 0x700000ULL, 0x800000ULL, 0x710000ULL,
                                            bankData, verifyBuf, txScratch, rxScratch,
                                            sizeof(txScratch), &secErased, &pgProg) == AppleNvramSpiOk,
              "NOR sparse bank erase+program ok");
        Check(secErased == 16u && m->SectorsErased == 16u, "NOR erased 16 x 4 KiB sectors");
        Check(pgProg == 8u && m->PagesProgrammed == 8u, "NOR skipped all-0xFF pages (8 programmed)");
        Check(m->WrdiCount >= 1u && m->Wel == 0, "NOR issued WRDI and left WEL=0");
        Check(memcmp(m->Flash + 0x710000u, bankData, APPLE_NVRAM_NOR_BANK_SIZE) == 0,
              "NOR flash bank byte-exact after write");

        /* Readback mismatch detection */
        m->CorruptByteAt = 0x710010u;
        Check(AppleNvramNorEraseProgramBank(&io, 0x700000ULL, 0x800000ULL, 0x710000ULL,
                                            bankData, verifyBuf, txScratch, rxScratch,
                                            sizeof(txScratch), &secErased, &pgProg) == AppleNvramSpiVerifyMismatch,
              "NOR write detects readback mismatch");
        m->CorruptByteAt = 0u;
    }
    free(bankData);
    free(verifyBuf);

    free(m);
}

/* -------------------------------------------------------------------------- */
/* 3. NVRAM v3 & v1/v2 Tests                                                  */
/* -------------------------------------------------------------------------- */

static uint32_t AppendV3Var(uint8_t *Bank, uint32_t Pos, uint8_t State,
                            const uint8_t Guid[16], const char *Key,
                            const uint8_t *Val, uint32_t ValLen)
{
    uint32_t nameSize = (uint32_t)strlen(Key) + 1u;
    Wr16(Bank + Pos + 0, 0x55aau);
    Bank[Pos + 2] = State;
    Bank[Pos + 3] = 0u;
    Wr32(Bank + Pos + 4, 0u);
    Wr32(Bank + Pos + 8, nameSize);
    Wr32(Bank + Pos + 12, ValLen);
    memcpy(Bank + Pos + 16, Guid, 16u);
    Wr32(Bank + Pos + 32, AppleNvramCrc32(Val, ValLen));
    memcpy(Bank + Pos + 36, Key, nameSize);
    if (ValLen > 0u)
        memcpy(Bank + Pos + 36 + nameSize, Val, ValLen);
    return Pos + 36u + nameSize + ValLen;
}

static uint8_t ChrpCalcChecksum(const uint8_t *H)
{
    uint8_t c = 0u;
    uint32_t len = 12u;
    while (len > 0u && H[4u + len - 1u] == 0u)
        len--;
    for (uint32_t i = 0u; i < len; ++i) {
        uint16_t s = (uint16_t)c + H[4u + i];
        c = (uint8_t)((s & 0xffu) + (s >> 8));
    }
    { uint16_t s = (uint16_t)c + H[0]; c = (uint8_t)((s & 0xffu) + (s >> 8)); }
    { uint16_t s = (uint16_t)c + H[2]; c = (uint8_t)((s & 0xffu) + (s >> 8)); }
    { uint16_t s = (uint16_t)c + H[3]; c = (uint8_t)((s & 0xffu) + (s >> 8)); }
    return c;
}

static void WriteChrpHdr(uint8_t *H, uint8_t Sig, uint16_t Blocks, const char *Name)
{
    memset(H, 0, 16u);
    H[0] = Sig;
    Wr16(H + 2, Blocks);
    strncpy((char *)(H + 4), Name, 12u);
    H[1] = ChrpCalcChecksum(H);
}

static void TestNvramFormats(void)
{
    static const uint8_t kSysGuid[16] = {
        0x40u,0xa0u,0xddu,0xd2u,0x77u,0xf8u,0x43u,0x92u,
        0xb4u,0xa3u,0x1eu,0x73u,0x04u,0x20u,0x65u,0x16u
    };
    static const uint8_t kComGuid[16] = {
        0x7cu,0x43u,0x61u,0x10u,0xabu,0x2au,0x4bu,0xbbu,
        0xa8u,0x80u,0xfeu,0x41u,0x99u,0x5cu,0x9fu,0x82u
    };

    /* 4-bank v3 image: bank0 valid gen=5, bank1 empty, bank2 corrupt CRC, bank3 valid gen=7 */
    uint8_t *img = (uint8_t *)malloc(4u * 0x10000u);
    Check(img != NULL, "alloc v3 img");
    if (!img)
        return;
    memset(img, 0xff, 4u * 0x10000u);

    /* Bank 0 (gen 5) */
    {
        uint8_t *b = img + 0x00000u;
        memcpy(b, "3VVN", 4u);
        Wr32(b + 4, 0x10000u);
        Wr32(b + 8, 5u);
        b[12] = 0xfeu; b[13] = 0u; b[14] = 1u; b[15] = 0u;
        Wr32(b + 16, 0x4000u);
        Wr32(b + 20, 0x8000u);
        const char *oldBoot = "EF57347C-0000-AA11-AA11-00306543ECAC:OLD:OLD";
        AppendV3Var(b, 24u, 0x7fu, kSysGuid, "boot-volume",
                    (const uint8_t *)oldBoot, (uint32_t)strlen(oldBoot));
    }

    /* Bank 2 (corrupt CRC) */
    {
        uint8_t *b = img + 0x20000u;
        memcpy(b, "3VVN", 4u);
        Wr32(b + 4, 0x10000u);
        Wr32(b + 8, 99u);
        b[12] = 0xfeu; b[13] = 0u; b[14] = 1u; b[15] = 0u;
        Wr32(b + 16, 0x4000u);
        Wr32(b + 20, 0x8000u);
        const char *bad = "CORRUPT";
        uint32_t end = AppendV3Var(b, 24u, 0x7fu, kSysGuid, "boot-volume",
                                   (const uint8_t *)bad, (uint32_t)strlen(bad));
        b[end - 1u] ^= 0x01u;
    }

    /* Bank 3 (gen 7, active, has deleted + active boot-volume + common boot-args) */
    const char *curBoot = "EF57347C-0000-AA11-AA11-00306543ECAC:PART-1:VG-1";
    const char *args = "-v keepsyms=1";
    {
        uint8_t *b = img + 0x30000u;
        memcpy(b, "3VVN", 4u);
        Wr32(b + 4, 0x10000u);
        Wr32(b + 8, 7u);
        b[12] = 0xfeu; b[13] = 0u; b[14] = 1u; b[15] = 0u;
        Wr32(b + 16, 0x4000u);
        Wr32(b + 20, 0x8000u);
        uint32_t p = 24u;
        const char *delVal = "DELETED";
        p = AppendV3Var(b, p, 0x7du, kSysGuid, "boot-volume",
                        (const uint8_t *)delVal, (uint32_t)strlen(delVal));
        p = AppendV3Var(b, p, 0x7fu, kSysGuid, "boot-volume",
                        (const uint8_t *)curBoot, (uint32_t)strlen(curBoot));
        p = AppendV3Var(b, p, 0x7fu, kComGuid, "boot-args",
                        (const uint8_t *)args, (uint32_t)strlen(args));
    }

    APPLE_NVRAM_PARSED parsed;
    Check(AppleNvramParse(img, 4u * 0x10000u, &parsed) == 1, "v3 parse ok");
    Check(parsed.Format == AppleNvramFormatV3, "format == V3");
    Check(parsed.ValidBanks == 2u && parsed.EmptyBanks == 1u && parsed.InvalidBanks == 1u,
          "v3 bank status counts");
    Check(parsed.ActiveBankIndex == 3u && parsed.ActiveGeneration == 7u,
          "v3 active bank == 3 gen == 7");

    const uint8_t *val = NULL;
    uint32_t valLen = 0u;
    Check(AppleNvramFindVar(img, 4u * 0x10000u, &parsed, 1, "boot-volume",
                            &val, &valLen, NULL, 0u) == 1, "v3 find boot-volume");
    Check(valLen == strlen(curBoot) && memcmp(val, curBoot, valLen) == 0,
          "v3 boot-volume skips deleted entry");
    Check(AppleNvramFindVar(img, 4u * 0x10000u, &parsed, 0, "boot-args",
                            &val, &valLen, NULL, 0u) == 1, "v3 find common boot-args");
    Check(valLen == strlen(args) && memcmp(val, args, valLen) == 0, "v3 boot-args match");

    /* v1/v2 2-bank image with RLE escape */
    memset(img, 0xff, 2u * 0x10000u);
    {
        uint8_t *b = img + 0x10000u; /* bank 1 valid */
        memset(b, 0, 0x10000u);
        WriteChrpHdr(b, 0x5au, 0x1000u, "nvram");
        Wr32(b + 20, 12u); /* gen */
        /* common section at +32 (0x200 bytes = 0x20 blocks) */
        WriteChrpHdr(b + 32, 0x70u, 0x20u, "common");
        const uint8_t escEntry[] = { 'r','l','e','=', 0xffu, 0x03u, 0xffu, 0x82u, 'X', 0x00u };
        memcpy(b + 32 + 16, escEntry, sizeof(escEntry));
        /* system section at +32+0x200 (0x200 bytes) */
        WriteChrpHdr(b + 32 + 0x200, 0x70u, 0x20u, "system");
        const char *sysEntry = "boot-volume=EF57347C-0000-AA11-AA11-00306543ECAC:P:V";
        memcpy(b + 32 + 0x200 + 16, sysEntry, strlen(sysEntry) + 1u);
        uint32_t adler = AppleNvramAdler32(b + 20u, (32u + 0x400u) - 20u);
        Wr32(b + 16, adler);
    }

    Check(AppleNvramParse(img, 2u * 0x10000u, &parsed) == 1, "v1/v2 parse ok");
    Check(parsed.Format == AppleNvramFormatV1V2, "format == V1V2");
    Check(parsed.ActiveBankIndex == 1u && parsed.ActiveGeneration == 12u,
          "v1/v2 active bank == 1 gen == 12");

    uint8_t dec[64];
    Check(AppleNvramFindVar(img, 2u * 0x10000u, &parsed, 0, "rle",
                            &val, &valLen, dec, sizeof(dec)) == 1, "v1/v2 find rle");
    const uint8_t expectRle[] = { 0x00u, 0x00u, 0x00u, 0xffu, 0xffu, 'X' };
    Check(valLen == sizeof(expectRle) && memcmp(val, expectRle, sizeof(expectRle)) == 0,
          "v1/v2 RLE unescape exact");

    /* Phase 3B: v1/v2 build next bank round-trip (set alt-boot-volume -> clear) */
    uint8_t *nextBank = (uint8_t *)malloc(0x10000u);
    Check(nextBank != NULL, "alloc nextBank");
    if (nextBank) {
        const char *altBoot = "EF57347C-0000-AA11-AA11-00306543ECAC:MAC-PART:MAC-VG";
        uint32_t tb = 0u, ng = 0u;
        Check(AppleNvramBuildNextBank(img, 2u * 0x10000u, &parsed, 1, "alt-boot-volume",
                                      (const uint8_t *)altBoot, (uint32_t)strlen(altBoot), 0,
                                      &tb, &ng, nextBank, 0x10000u) == 1,
              "v1/v2 build next bank set alt-boot-volume");
        Check(tb == 0u && ng == 13u, "v1/v2 target bank == 0 gen == 13");
        memcpy(img + tb * 0x10000u, nextBank, 0x10000u);
        Check(AppleNvramParse(img, 2u * 0x10000u, &parsed) == 1 &&
              parsed.ActiveBankIndex == 0u && parsed.ActiveGeneration == 13u,
              "v1/v2 re-parse after set");
        Check(AppleNvramFindVar(img, 2u * 0x10000u, &parsed, 1, "alt-boot-volume",
                                &val, &valLen, dec, sizeof(dec)) == 1 &&
              valLen == strlen(altBoot) && memcmp(val, altBoot, valLen) == 0,
              "v1/v2 alt-boot-volume exact");
        Check(AppleNvramFindVar(img, 2u * 0x10000u, &parsed, 0, "rle",
                                &val, &valLen, dec, sizeof(dec)) == 1 &&
              valLen == sizeof(expectRle) && memcmp(val, expectRle, sizeof(expectRle)) == 0,
              "v1/v2 preserved RLE var across rollover");

        Check(AppleNvramBuildNextBank(img, 2u * 0x10000u, &parsed, 1, "alt-boot-volume",
                                      NULL, 0u, 1, &tb, &ng, nextBank, 0x10000u) == 1,
              "v1/v2 build next bank clear alt-boot-volume");
        Check(tb == 1u && ng == 14u, "v1/v2 clear target bank == 1 gen == 14");
        memcpy(img + tb * 0x10000u, nextBank, 0x10000u);
        Check(AppleNvramParse(img, 2u * 0x10000u, &parsed) == 1 &&
              parsed.ActiveBankIndex == 1u && parsed.ActiveGeneration == 14u,
              "v1/v2 re-parse after clear");
        Check(AppleNvramFindVar(img, 2u * 0x10000u, &parsed, 1, "alt-boot-volume",
                                &val, &valLen, dec, sizeof(dec)) == 0,
              "v1/v2 alt-boot-volume removed");

        /* Phase 3B: v3 serialization preserving custom vendor GUID & attrs */
        static const uint8_t kVendorGuid[16] = {
            0x11u,0x22u,0x33u,0x44u,0x55u,0x66u,0x77u,0x88u,
            0x99u,0xaau,0xbbu,0xccu,0xddu,0xeeu,0xffu,0x00u
        };
        memset(img, 0xff, 4u * 0x10000u);
        {
            uint8_t *b = img + 0x30000u; /* bank 3 active, gen 7 */
            memcpy(b, "3VVN", 4u);
            Wr32(b + 4, 0x10000u);
            Wr32(b + 8, 7u);
            b[12] = 0xfeu; b[13] = 0u; b[14] = 1u; b[15] = 0u;
            Wr32(b + 16, 0x4000u);
            Wr32(b + 20, 0x8000u);
            uint32_t p = 24u;
            const char *delVal = "OLD_DEL";
            p = AppendV3Var(b, p, 0x7du, kSysGuid, "boot-volume",
                            (const uint8_t *)delVal, (uint32_t)strlen(delVal));
            p = AppendV3Var(b, p, 0x7fu, kSysGuid, "boot-volume",
                            (const uint8_t *)curBoot, (uint32_t)strlen(curBoot));
            const char *vendVal = "VVAL";
            uint32_t vStart = p;
            p = AppendV3Var(b, p, 0x7fu, kVendorGuid, "vend-key",
                            (const uint8_t *)vendVal, (uint32_t)strlen(vendVal));
            Wr32(b + vStart + 4u, 0x12345678u); /* custom attrs */
            p = AppendV3Var(b, p, 0x7fu, kComGuid, "boot-args",
                            (const uint8_t *)args, (uint32_t)strlen(args));
        }

        Check(AppleNvramParse(img, 4u * 0x10000u, &parsed) == 1 &&
              parsed.ActiveBankIndex == 3u && parsed.ActiveGeneration == 7u,
              "v3 vendor setup parse ok");

        /* Refuse removing system:boot-volume */
        Check(AppleNvramBuildNextBank(img, 4u * 0x10000u, &parsed, 1, "boot-volume",
                                      NULL, 0u, 1, &tb, &ng, nextBank, 0x10000u) == 0,
              "v3 refuses removing system:boot-volume");

        /* Add alt-boot-volume -> wraps bank 3 -> 0, gen 7 -> 8 */
        Check(AppleNvramBuildNextBank(img, 4u * 0x10000u, &parsed, 1, "alt-boot-volume",
                                      (const uint8_t *)altBoot, (uint32_t)strlen(altBoot), 0,
                                      &tb, &ng, nextBank, 0x10000u) == 1,
              "v3 build next bank set alt-boot-volume");
        Check(tb == 0u && ng == 8u, "v3 wraps to bank 0 gen 8");
        memcpy(img + tb * 0x10000u, nextBank, 0x10000u);

        /* Confirm deleted entry compacted away and vendor GUID + attrs preserved verbatim */
        Check(AppleNvramParse(img, 4u * 0x10000u, &parsed) == 1 &&
              parsed.ActiveBankIndex == 0u && parsed.ActiveGeneration == 8u,
              "v3 re-parse active bank 0 gen 8");
        Check(parsed.Banks[0].TotalVarCount == 4u && parsed.Banks[0].ActiveVarCount == 4u,
              "v3 deleted entry compacted away (4/4 active)");
        {
            uint32_t pos = 24u;
            int foundVendor = 0;
            while (pos + 36u <= 0x10000u && nextBank[pos] == 0xaau && nextBank[pos + 1u] == 0x55u) {
                uint32_t attrs = (uint32_t)nextBank[pos + 4] | ((uint32_t)nextBank[pos + 5] << 8) |
                                 ((uint32_t)nextBank[pos + 6] << 16) | ((uint32_t)nextBank[pos + 7] << 24);
                uint32_t nSz = (uint32_t)nextBank[pos + 8] | ((uint32_t)nextBank[pos + 9] << 8) |
                               ((uint32_t)nextBank[pos + 10] << 16) | ((uint32_t)nextBank[pos + 11] << 24);
                uint32_t dSz = (uint32_t)nextBank[pos + 12] | ((uint32_t)nextBank[pos + 13] << 8) |
                               ((uint32_t)nextBank[pos + 14] << 16) | ((uint32_t)nextBank[pos + 15] << 24);
                if (memcmp(nextBank + pos + 16u, kVendorGuid, 16u) == 0 && attrs == 0x12345678u)
                    foundVendor = 1;
                pos += 36u + nSz + dSz;
            }
            Check(foundVendor == 1, "v3 preserved exact vendor GUID and attrs=0x12345678");
        }
        Check(AppleNvramFindVar(img, 4u * 0x10000u, &parsed, 1, "alt-boot-volume",
                                &val, &valLen, NULL, 0u) == 1 &&
              valLen == strlen(altBoot) && memcmp(val, altBoot, valLen) == 0,
              "v3 alt-boot-volume readable");

        /* ValidateSingleBank rejects wrong gen, corrupted CRC, trailing garbage, missing boot-volume */
        Check(AppleNvramValidateSingleBank(AppleNvramFormatV3, nextBank, 0x10000u, 9u, 1) == 0,
              "validate rejects wrong gen");
        nextBank[0xffffu] = 0x55u;
        Check(AppleNvramValidateSingleBank(AppleNvramFormatV3, nextBank, 0x10000u, 8u, 1) == 0,
              "validate rejects trailing garbage");
        nextBank[0xffffu] = 0xffu;
        nextBank[24u + 32u] ^= 0x01u;
        Check(AppleNvramValidateSingleBank(AppleNvramFormatV3, nextBank, 0x10000u, 8u, 1) == 0,
              "validate rejects corrupted CRC");

        /* Remove alt-boot-volume -> bank 1, gen 9 */
        Check(AppleNvramBuildNextBank(img, 4u * 0x10000u, &parsed, 1, "alt-boot-volume",
                                      NULL, 0u, 1, &tb, &ng, nextBank, 0x10000u) == 1,
              "v3 build next bank clear alt-boot-volume");
        Check(tb == 1u && ng == 9u, "v3 clear advances to bank 1 gen 9");
        memcpy(img + tb * 0x10000u, nextBank, 0x10000u);
        Check(AppleNvramParse(img, 4u * 0x10000u, &parsed) == 1 &&
              parsed.ActiveBankIndex == 1u && parsed.ActiveGeneration == 9u,
              "v3 re-parse active bank 1 gen 9");
        Check(AppleNvramFindVar(img, 4u * 0x10000u, &parsed, 1, "alt-boot-volume",
                                &val, &valLen, NULL, 0u) == 0,
              "v3 alt-boot-volume removed");
        Check(AppleNvramFindVar(img, 4u * 0x10000u, &parsed, 1, "boot-volume",
                                &val, &valLen, NULL, 0u) == 1 &&
              valLen == strlen(curBoot) && memcmp(val, curBoot, valLen) == 0,
              "v3 boot-volume intact after clear");

        /* Reject missing boot-volume in ValidateSingleBank */
        {
            uint8_t *noBv = (uint8_t *)malloc(0x10000u);
            Check(noBv != NULL, "alloc noBv");
            if (noBv) {
                memset(noBv, 0xff, 0x10000u);
                memcpy(noBv, "3VVN", 4u);
                Wr32(noBv + 4, 0x10000u);
                Wr32(noBv + 8, 1u);
                noBv[12] = 0xfeu; noBv[13] = 0u; noBv[14] = 1u; noBv[15] = 0u;
                Wr32(noBv + 16, 0x4000u);
                Wr32(noBv + 20, 0x8000u);
                AppendV3Var(noBv, 24u, 0x7fu, kComGuid, "boot-args",
                            (const uint8_t *)args, (uint32_t)strlen(args));
                Check(AppleNvramValidateSingleBank(AppleNvramFormatV3, noBv, 0x10000u, 1u, 1) == 0,
                      "validate rejects missing boot-volume");
                free(noBv);
            }
        }
    }
    free(nextBank);

    free(img);
}

/* -------------------------------------------------------------------------- */
/* 4. GPT + APFS (Leaf + 2-level OMAP B-tree) Tests                           */
/* -------------------------------------------------------------------------- */

static int MockDiskRead(void *Ctx, uint64_t Off, uint8_t *Buf, size_t Len)
{
    const uint8_t *disk = (const uint8_t *)Ctx;
    if (Off + Len > 256u * 4096u)
        return 0;
    memcpy(Buf, disk + Off, Len);
    return 1;
}

static void WriteLeafOmapNode(uint8_t *Node, uint16_t Flags, uint64_t Oid, uint64_t Xid, uint64_t Paddr,
                              uint64_t Oid2, uint64_t Xid2, uint64_t Paddr2)
{
    uint32_t bs = 4096u;
    uint32_t nkeys = (Oid2 != 0ULL) ? 2u : 1u;
    uint32_t tocLen = nkeys * 4u;
    uint32_t keyStart = 56u + tocLen;
    uint32_t valEnd = bs - ((Flags & 1u) ? 40u : 0u);
    memset(Node, 0, bs);
    Wr16(Node + 32, (uint16_t)(Flags | 4u)); /* FIXED_KV_SIZE */
    Wr16(Node + 34, 0u);                     /* level 0 */
    Wr32(Node + 36, nkeys);
    Wr16(Node + 40, 0u);
    Wr16(Node + 42, (uint16_t)tocLen);
    /* Entry 0 */
    Wr16(Node + 56, 0u);
    Wr16(Node + 58, 16u);
    Wr64(Node + keyStart, Oid);
    Wr64(Node + keyStart + 8, Xid);
    Wr64(Node + valEnd - 16u + 8u, Paddr);
    if (nkeys == 2u) {
        Wr16(Node + 60, 16u);
        Wr16(Node + 62, 32u);
        Wr64(Node + keyStart + 16, Oid2);
        Wr64(Node + keyStart + 24, Xid2);
        Wr64(Node + valEnd - 32u + 8u, Paddr2);
    }
}

static void WriteVsb(uint8_t *Block, const char *Name, uint16_t Role, const uint8_t VgUuid[16])
{
    memset(Block, 0, 4096u);
    Wr32(Block + 32, 0x42535041u); /* 'APSB' */
    strncpy((char *)(Block + 704), Name, 127u);
    Wr16(Block + 964, Role);
    memcpy(Block + 1008, VgUuid, 16u);
}

static void TestApfsScan(void)
{
    uint8_t *disk = (uint8_t *)calloc(256u, 4096u);
    Check(disk != NULL, "alloc mock disk");
    if (!disk)
        return;

    /* GPT header at LBA 1 (offset 4096) */
    uint8_t *gpt = disk + 4096u;
    memcpy(gpt, "EFI PART", 8u);
    Wr64(gpt + 72, 2u);   /* entries LBA 2 */
    Wr32(gpt + 80, 4u);   /* 4 entries */
    Wr32(gpt + 84, 128u); /* entry size */

    static const uint8_t kApfsType[16] = {
        0xefu,0x57u,0x34u,0x7cu,0x00u,0x00u,0xaau,0x11u,
        0xaau,0x11u,0x00u,0x30u,0x65u,0x43u,0xecu,0xacu
    };

    /* Part 1 (entry 0): LBA 10..29, leaf-only OMAP */
    const uint8_t p1Uuid[16] = { 0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff,0x01 };
    const uint8_t v1Uuid[16] = { 0xaa,0xbb,0xcc,0xdd,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0x00,0x11,0x22 };
    uint8_t *e1 = disk + 2u * 4096u;
    memcpy(e1, kApfsType, 16u);
    memcpy(e1 + 16, p1Uuid, 16u);
    Wr64(e1 + 32, 10u);
    Wr64(e1 + 40, 29u);
    {
        uint8_t *c = disk + 10u * 4096u;
        /* NXSB at block 0 (xid=5, omap=1, fs_oid[0]=0x400) */
        Wr64(c + 16, 5u);
        Wr32(c + 32, 0x4253584eu);
        Wr32(c + 36, 4096u);
        Wr64(c + 160, 1u);
        Wr64(c + 184, 0x400u);
        /* OMAP at block 1 -> tree_oid=2 */
        Wr64(c + 4096u + 48u, 2u);
        /* Leaf ROOT at block 2 -> fs_oid 0x400 -> block 3 */
        WriteLeafOmapNode(c + 2u * 4096u, 1u, 0x400u, 5u, 3u, 0u, 0u, 0u);
        /* VSB at block 3 */
        WriteVsb(c + 3u * 4096u, "Macintosh HD", 1u, v1Uuid);
    }

    /* Part 2 (entry 1): LBA 40..79, 2-level OMAP with older + newer xid for 0x401 */
    const uint8_t p2Uuid[16] = { 0xde,0xad,0xbe,0xef,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c };
    const uint8_t v2Uuid[16] = { 0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f,0x10 };
    uint8_t *e2 = disk + 2u * 4096u + 128u;
    memcpy(e2, kApfsType, 16u);
    memcpy(e2 + 16, p2Uuid, 16u);
    Wr64(e2 + 32, 40u);
    Wr64(e2 + 40, 79u);
    {
        uint8_t *c = disk + 40u * 4096u;
        /* Block 0: stale NXSB xid=10, xp_desc_base=1, xp_desc_blocks=2 */
        Wr64(c + 16, 10u);
        Wr32(c + 32, 0x4253584eu);
        Wr32(c + 36, 4096u);
        Wr32(c + 104, 2u);
        Wr64(c + 112, 1u);
        Wr64(c + 160, 3u);
        /* Block 1: newer NXSB xid=20, omap=3, fs_oid[0]=0x401 */
        uint8_t *nx2 = c + 1u * 4096u;
        Wr64(nx2 + 16, 20u);
        Wr32(nx2 + 32, 0x4253584eu);
        Wr32(nx2 + 36, 4096u);
        Wr32(nx2 + 104, 2u);
        Wr64(nx2 + 112, 1u);
        Wr64(nx2 + 160, 3u);
        Wr64(nx2 + 184, 0x401u);
        /* Block 3: OMAP -> root index node 4 */
        Wr64(c + 3u * 4096u + 48u, 4u);
        /* Block 4: internal ROOT level=1 pointing to leaf 5 */
        uint8_t *idx = c + 4u * 4096u;
        uint32_t valEnd = 4096u - 40u;
        Wr16(idx + 32, 1u | 4u);
        Wr16(idx + 34, 1u); /* level 1 */
        Wr32(idx + 36, 1u);
        Wr16(idx + 40, 0u);
        Wr16(idx + 42, 4u);
        Wr16(idx + 56, 0u);
        Wr16(idx + 58, 8u);
        Wr64(idx + 60, 0x401u);
        Wr64(idx + 68, 12u);
        Wr64(idx + valEnd - 8u, 5u);
        /* Block 5: leaf with xid=12 -> stale block 6, xid=18 -> current block 7 */
        WriteLeafOmapNode(c + 5u * 4096u, 0u, 0x401u, 12u, 6u, 0x401u, 18u, 7u);
        WriteVsb(c + 6u * 4096u, "StaleWin", 1u, v2Uuid);
        WriteVsb(c + 7u * 4096u, "AuroraStub", 1u, v2Uuid);
    }

    APPLE_APFS_SCRATCH *scratch = (APPLE_APFS_SCRATCH *)calloc(1, sizeof(*scratch));
    Check(scratch != NULL, "alloc apfs scratch");
    APPLE_APFS_BOOT_CANDIDATE cands[8];
    int n = scratch ? AppleNvramApfsScan(MockDiskRead, disk, 4096u, scratch, cands, 8u) : -1;
    free(scratch);
    Check(n == 2, "APFS scan finds 2 candidates");
    if (n == 2) {
        Check(strcmp(cands[0].Name, "Macintosh HD") == 0, "cand0 name == Macintosh HD");
        Check(strcmp(cands[0].BootString,
              "EF57347C-0000-AA11-AA11-00306543ECAC:11223344-5566-7788-99AA-BBCCDDEEFF01:AABBCCDD-1122-3344-5566-778899001122") == 0,
              "cand0 boot string exact");
        Check(strcmp(cands[1].Name, "AuroraStub") == 0, "cand1 picked latest xid (AuroraStub)");
        Check(strcmp(cands[1].PartUuidStr, "DEADBEEF-0102-0304-0506-0708090A0B0C") == 0,
              "cand1 PartUuid exact");
    }

    free(disk);
}

int main(void)
{
    TestAdt();
    TestSpiNor();
    TestNvramFormats();
    TestApfsScan();

    printf("AppleNvramCoreTests: %d/%d passed (%d failed)\n",
           g_TestsRun - g_TestsFailed, g_TestsRun, g_TestsFailed);
    return g_TestsFailed == 0 ? 0 : 1;
}
