/* SPDX-License-Identifier: MIT */
/*
 * T8103/T6000 (Apple M1 / M1 Pro) DisplayPort Alt Mode PHY, LPDPTX AUX,
 * and T6000 display-crossbar helpers for AppleTypeC.
 *
 * Ported from aura/src/dcp/atc_phy_t8103.c and Asahi Linux
 * drivers/mux/apple-display-crossbar.c (apple_dpxbar_hw_t6000).
 * Include after AppleTypeCDpT8142.h (reuses DpRegRd/Wr/Mask/Set/Clr/DpDelayUs).
 */
#pragma once

#include "AppleTypeCT6000Core.h"

#define ATC_T8103_TIMEOUT_US            10000u

/* Core register offsets (relative to Port->Core) */
#define ATC_T8103_AUS_UNK_A20           0x00A20u
#define ATC_T8103_AUS_UNK_A20_CAL_MASK  (0xFu << 20)
#define ATC_T8103_AUS_UNK_A20_CAL_SHIFT 20u
#define ATC_T8103_CMN_SHM_STS_REG0      0x00A74u
#define ATC_T8103_CMN_CMD_READY         (1u << 0)

#define ATC_T8103_PLL_COMMON_CTRL       0x01028u
#define ATC_T8103_PLL_WAIT_CMN_RDY      (1u << 24)

#define ATC_T8103_AUSPLL_APB_CMD_OV     0x02000u
#define ATC_T8103_AUSPLL_APB_CMD_REQ    (1u << 0)
#define ATC_T8103_AUSPLL_APB_CMD_ACK    (1u << 1)
#define ATC_T8103_AUSPLL_APB_CMD_SHIFT  3u
#define ATC_T8103_AUSPLL_APB_CMD_FIELD  0x0FFFFFF8u /* bits 27:3 */
#define ATC_T8103_AUSPLL_APB_CMD_UNK28  (1u << 28)

#define ATC_T8103_AUSPLL_FREQ_DESC_A    0x02080u
#define ATC_T8103_AUSPLL_FREQ_DESC_B    0x02084u
#define ATC_T8103_AUSPLL_FREQ_DESC_C    0x02088u
#define ATC_T8103_AUSPLL_CLKOUT_MASTER  0x02200u
#define ATC_T8103_AUSPLL_DRVR_EN        ((1u << 2) | (1u << 4) | (1u << 6))
#define ATC_T8103_AUSPLL_CLKOUT_DIV     0x02208u
#define ATC_T8103_AUSPLL_REFBUF_DI_MASK (0x1Fu << 16)
#define ATC_T8103_AUSPLL_BGR            0x02214u
#define ATC_T8103_AUSPLL_BGR_CTRL_AVAIL (1u << 0)
#define ATC_T8103_AUSPLL_CLKOUT_DTC_VREG 0x02220u
#define ATC_T8103_AUSPLL_DTC_VREG_BYPASS (1u << 7)
#define ATC_T8103_AUSPLL_FREQ_CFG       0x02224u
#define ATC_T8103_AUSPLL_FREQ_REFCLK    0x3u

#define ATC_T8103_TX_DP_CTRL0           0x07000u
#define ATC_T8103_DP_PMA_BYTECLK_RESET  (1u << 0)
#define ATC_T8103_DP_MAC_DIV20_CLK_SEL  (1u << 1)
#define ATC_T8103_DPTXPHY_PMA_LANE_RST_N  (1u << 2)
#define ATC_T8103_DPTXPHY_PMA_LANE_RST_OV (1u << 3)
#define ATC_T8103_DPTX_PCLK1_SEL_MASK   (0x7u << 4)
#define ATC_T8103_DPTX_PCLK2_SEL_MASK   (0x7u << 7)
#define ATC_T8103_DPRX_PCLK_SEL_MASK    (0x7u << 10)
#define ATC_T8103_DPTX_PCLK1_EN         (1u << 13)
#define ATC_T8103_DPTX_PCLK2_EN         (1u << 14)
#define ATC_T8103_DPRX_PCLK_EN          (1u << 15)
#define ATC_T8103_DP_PCLK_STAT          0x07044u
#define ATC_T8103_AUSPLL_LOCK           (1u << 3)

#define ATC_T8103_LN0_RX_TOP            0x09000u
#define ATC_T8103_LN0_RX_SHM            0x0B000u
#define ATC_T8103_LN0_TX_SHM            0x0D000u
#define ATC_T8103_LN1_RX_TOP            0x10000u
#define ATC_T8103_LN1_RX_SHM            0x12000u
#define ATC_T8103_LN1_TX_SHM            0x14000u

#define ATC_T8103_LN_RX_TOP_TXMODE      0x00F0u
#define ATC_T8103_LN_RX_SHM_CTLE0       0x0000u
#define ATC_T8103_LN_RX_SHM_AFE1        0x0004u
#define ATC_T8103_LN_RX_SHM_DFE10       0x0028u
#define ATC_T8103_LN_RX_SHM_DFE11       0x002Cu
#define ATC_T8103_LN_RX_SHM_DFE12       0x0030u
#define ATC_T8103_LN_RX_SHM_DFE13       0x0034u
#define ATC_T8103_LN_RX_SHM_SAVOS       0x0048u
#define ATC_T8103_LN_RX_SHM_TX17        0x004Cu
#define ATC_T8103_LN_RX_SHM_TX18        0x0050u
#define ATC_T8103_LN_RX_SHM_TERM19      0x0054u
#define ATC_T8103_LN_RX_SHM_VREF22      0x0060u

#define ATC_T8103_LN_TX_SHM_CFG0        0x0000u
#define ATC_T8103_LN_TX_SHM_CFG1        0x0004u
#define ATC_T8103_LN_TX_SHM_IMP0        0x0008u
#define ATC_T8103_LN_TX_SHM_IMP2        0x0010u
#define ATC_T8103_LN_TX_SHM_IMP3        0x0014u
#define ATC_T8103_LN_TX_SHM_LDOCLK      0x0024u

/* LPDPTX AUX registers (relative to Port->Lpdptx) */
#define ATC_T8103_LPDPTX_AUX_CTRL       0x0000u
#define ATC_T8103_LPDPTX_AUX_LDO_CTRL   0x0008u
#define ATC_T8103_LPDPTX_AUX_MARGIN     0x000Cu
#define ATC_T8103_LPDPTX_AUX_SHM_CTRL0  0x0204u
#define ATC_T8103_LPDPTX_AUX_SHM_CTRL1  0x0208u
#define ATC_T8103_LPDPTX_AUX_CONTROL    0x4000u

/* T6000 display crossbar registers (atc{0,1,2}-dpxbar) */
#define ATC_T6000_XBAR_WR_DPTX_CLK_EN   0x0000u
#define ATC_T6000_XBAR_WR_N_CLK_EN      0x0004u
#define ATC_T6000_XBAR_WR_UNK_EN        0x0008u
#define ATC_T6000_XBAR_RD_PCLK1_EN      0x0020u
#define ATC_T6000_XBAR_RD_N_CLK_EN      0x0028u
#define ATC_T6000_XBAR_RD_UNK_EN        0x002Cu
#define ATC_T6000_XBAR_OUT_PCLK1_EN     0x0040u
#define ATC_T6000_XBAR_OUT_N_CLK_EN     0x0048u
#define ATC_T6000_XBAR_OUT_UNK_EN       0x004Cu
#define ATC_T6000_XBAR_DISPEXT_EN       0x0050u
#define ATC_T6000_XBAR_MUX_CTRL         0x0060u
#define ATC_T6000_XBAR_ATC_EN           0x0070u
#define ATC_T6000_XBAR_UNK_TUNABLE      0x0C00u
#define ATC_T6000_XBAR_ATC_DPPHY        (1u << 8)
#define ATC_T6000_XBAR_MUX_DPPHY_MASK   ((0xFu << 20) | (0xFu << 8))

static inline BOOLEAN AtcT8103PollEq(
    volatile uint8_t *Base, uint32_t Off, uint32_t Mask, uint32_t Target, ULONG TimeoutUs)
{
    ULONG elapsed = 0u;
    while (elapsed <= TimeoutUs) {
        if ((DpRegRd(Base, Off) & Mask) == Target) {
            return TRUE;
        }
        DpDelayUs(10u);
        elapsed += 10u;
    }
    return ((DpRegRd(Base, Off) & Mask) == Target);
}

static inline BOOLEAN AtcT8103AuspllApbCmd(volatile uint8_t *Core, uint32_t Cmd)
{
    uint32_t val = DpRegRd(Core, ATC_T8103_AUSPLL_APB_CMD_OV);
    val &= ~ATC_T8103_AUSPLL_APB_CMD_FIELD;
    val |= ((Cmd << ATC_T8103_AUSPLL_APB_CMD_SHIFT) & ATC_T8103_AUSPLL_APB_CMD_FIELD) |
           ATC_T8103_AUSPLL_APB_CMD_REQ | ATC_T8103_AUSPLL_APB_CMD_UNK28;
    DpRegWr(Core, ATC_T8103_AUSPLL_APB_CMD_OV, val);
    BOOLEAN ok = AtcT8103PollEq(Core, ATC_T8103_AUSPLL_APB_CMD_OV,
                                ATC_T8103_AUSPLL_APB_CMD_ACK,
                                ATC_T8103_AUSPLL_APB_CMD_ACK,
                                ATC_T8103_TIMEOUT_US);
    DpRegClr(Core, ATC_T8103_AUSPLL_APB_CMD_OV, ATC_T8103_AUSPLL_APB_CMD_REQ);
    return ok;
}

static inline BOOLEAN AtcT8103DpAuxOn(volatile uint8_t *Core, volatile uint8_t *Lpdptx)
{
    if (Core == NULL || Lpdptx == NULL) {
        return FALSE;
    }
    DpRegSet(Core, ATC_T8103_TX_DP_CTRL0,
             ATC_T8103_DPTXPHY_PMA_LANE_RST_N | ATC_T8103_DPTXPHY_PMA_LANE_RST_OV);
    DpRegMask(Core, ATC_T8103_TX_DP_CTRL0,
              ATC_T8103_DPRX_PCLK_SEL_MASK | ATC_T8103_DPTX_PCLK1_SEL_MASK | ATC_T8103_DPTX_PCLK2_SEL_MASK,
              (1u << 10) | (1u << 4) | (1u << 7));
    DpRegSet(Core, ATC_T8103_TX_DP_CTRL0,
             ATC_T8103_DPRX_PCLK_EN | ATC_T8103_DPTX_PCLK1_EN | ATC_T8103_DPTX_PCLK2_EN);
    DpRegSet(Core, ATC_T8103_PLL_COMMON_CTRL, ATC_T8103_PLL_WAIT_CMN_RDY);

    DpRegSet(Lpdptx, ATC_T8103_LPDPTX_AUX_CONTROL, 0x04u);
    DpRegSet(Lpdptx, ATC_T8103_LPDPTX_AUX_CONTROL, 0x01u);
    DpDelayUs(10u);
    DpRegSet(Lpdptx, ATC_T8103_LPDPTX_AUX_CONTROL, 0x02u);
    DpDelayUs(10u);
    DpRegClr(Lpdptx, ATC_T8103_LPDPTX_AUX_CONTROL, 0x04u | 0x10u | 0x400u);
    DpRegMask(Lpdptx, ATC_T8103_LPDPTX_AUX_CONTROL, (0x1Fu << 5), (0x16u << 5));
    DpRegSet(Lpdptx, ATC_T8103_LPDPTX_AUX_LDO_CTRL, 0x1C00u);
    DpRegMask(Lpdptx, ATC_T8103_LPDPTX_AUX_SHM_CTRL1, (0x7u << 20), (5u << 20));
    DpRegSet(Lpdptx, ATC_T8103_LPDPTX_AUX_SHM_CTRL1, (1u << 19));
    DpRegClr(Lpdptx, ATC_T8103_LPDPTX_AUX_MARGIN, (1u << 5));
    DpRegClr(Lpdptx, ATC_T8103_LPDPTX_AUX_CTRL, (1u << 4));
    DpRegSet(Lpdptx, ATC_T8103_LPDPTX_AUX_SHM_CTRL0, (1u << 15));
    DpRegMask(Lpdptx, ATC_T8103_LPDPTX_AUX_CTRL, (0xFu << 22), (3u << 22));
    DpRegMask(Lpdptx, ATC_T8103_LPDPTX_AUX_MARGIN, (0x1Fu << 6), (12u << 6));
    return TRUE;
}

static inline void AtcT8103DpAuxOff(volatile uint8_t *Lpdptx)
{
    if (Lpdptx == NULL) {
        return;
    }
    DpRegSet(Lpdptx, ATC_T8103_LPDPTX_AUX_CTRL, (1u << 4));
}

static inline void AtcT8103DpConfigureLane(
    volatile uint8_t *Core, uint32_t Lane, const struct ntasi_t6000_dp_lr_cfg *Cfg)
{
    volatile uint8_t *tx = Core + (Lane ? ATC_T8103_LN1_TX_SHM : ATC_T8103_LN0_TX_SHM);
    volatile uint8_t *rx = Core + (Lane ? ATC_T8103_LN1_RX_SHM : ATC_T8103_LN0_RX_SHM);
    volatile uint8_t *rt = Core + (Lane ? ATC_T8103_LN1_RX_TOP : ATC_T8103_LN0_RX_TOP);

    DpRegSet(tx, ATC_T8103_LN_TX_SHM_LDOCLK, (1u << 13) | (1u << 12));
    DpDelayUs(10u);
    DpRegSet(tx, ATC_T8103_LN_TX_SHM_LDOCLK, (1u << 15) | (1u << 14));
    DpDelayUs(10u);
    if (Cfg->ldoclk_bypass) {
        DpRegSet(tx, ATC_T8103_LN_TX_SHM_LDOCLK, (1u << 9) | (1u << 8));
        DpDelayUs(10u);
        DpRegSet(tx, ATC_T8103_LN_TX_SHM_LDOCLK, (1u << 11) | (1u << 10));
        DpDelayUs(10u);
    } else {
        DpRegClr(tx, ATC_T8103_LN_TX_SHM_LDOCLK, (1u << 9) | (1u << 8));
        DpDelayUs(10u);
        DpRegClr(tx, ATC_T8103_LN_TX_SHM_LDOCLK, (1u << 11) | (1u << 10));
        DpDelayUs(10u);
    }

    DpRegSet(tx, ATC_T8103_LN_TX_SHM_CFG0, (1u << 6) | (1u << 3) | (1u << 2));
    DpRegClr(tx, ATC_T8103_LN_TX_SHM_CFG0, (1u << 5));
    DpRegSet(tx, ATC_T8103_LN_TX_SHM_CFG0, (1u << 4));

    if (Cfg->txa_div2) {
        DpRegSet(tx, ATC_T8103_LN_TX_SHM_CFG1, (1u << 9));
    } else {
        DpRegClr(tx, ATC_T8103_LN_TX_SHM_CFG1, (1u << 9));
    }
    DpRegSet(tx, ATC_T8103_LN_TX_SHM_CFG1, (1u << 8) | (1u << 23) | (1u << 22));
    DpRegClr(tx, ATC_T8103_LN_TX_SHM_CFG1, (1u << 11));
    DpRegSet(tx, ATC_T8103_LN_TX_SHM_CFG1, (1u << 10));

    DpRegMask(tx, ATC_T8103_LN_TX_SHM_IMP0, (0xFu << 20), (0xFu << 20));
    DpRegSet(tx, ATC_T8103_LN_TX_SHM_IMP0, (1u << 19));

    uint32_t cal = (DpRegRd(Core, ATC_T8103_AUS_UNK_A20) & ATC_T8103_AUS_UNK_A20_CAL_MASK) >>
                   ATC_T8103_AUS_UNK_A20_CAL_SHIFT;
    uint32_t calMaskVal = (cal >= 18u) ? 0x3FFFFu : ((1u << cal) - 1u);
    DpRegMask(tx, ATC_T8103_LN_TX_SHM_IMP0, 0x0007FFFEu, (calMaskVal << 1));
    DpRegSet(tx, ATC_T8103_LN_TX_SHM_IMP0, (1u << 0));

    DpRegMask(tx, ATC_T8103_LN_TX_SHM_IMP2, 0x001FFFFFu, (1u << 0) | (1u << 19));
    DpRegMask(tx, ATC_T8103_LN_TX_SHM_IMP3, 0x03FFFFFFu,
              (1u << 0) | (1u << 11) | (1u << 13) | (1u << 15) | (1u << 22) | (1u << 24));

    DpRegClr(tx, ATC_T8103_LN_TX_SHM_IMP0, (1u << 30));
    DpRegSet(tx, ATC_T8103_LN_TX_SHM_IMP0, (1u << 29));

    /* RXA-as-TX pair */
    DpRegClr(rx, ATC_T8103_LN_RX_SHM_AFE1, (1u << 30));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_AFE1, (1u << 29));
    DpDelayUs(10u);
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_AFE1, (1u << 30));

    DpRegSet(rx, ATC_T8103_LN_RX_SHM_DFE12, (1u << 24) | (1u << 25));
    DpRegMask(rx, ATC_T8103_LN_RX_SHM_SAVOS, (0x1Fu << 25), ((cal & 0x1Fu) << 25));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_SAVOS, (1u << 30));
    DpRegMask(rx, ATC_T8103_LN_RX_SHM_TERM19, (0x7u << 25), (3u << 25));
    DpRegClr(rx, ATC_T8103_LN_RX_SHM_DFE10, 0xF8000000u);
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_DFE13, (1u << 15));
    DpRegClr(rx, ATC_T8103_LN_RX_SHM_SAVOS, (1u << 21));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_SAVOS, (1u << 22));
    DpRegClr(rx, ATC_T8103_LN_RX_SHM_TERM19, (1u << 21));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_TERM19, (1u << 22));

    DpRegSet(rx, ATC_T8103_LN_RX_SHM_VREF22, (1u << 30) | (1u << 31));
    DpRegMask(rx, ATC_T8103_LN_RX_SHM_VREF22,
              (0x3u << 28) | (0x3u << 13) | (0x1Fu << 7),
              (3u << 28) | (2u << 13) | (0x18u << 7));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_VREF22,
             (1u << 15) | (1u << 12) | (1u << 18) | (1u << 19) | (1u << 16) | (1u << 17));
    DpDelayUs(10u);
    DpRegClr(rx, ATC_T8103_LN_RX_SHM_VREF22, (1u << 16));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_VREF22, (1u << 17));
    DpDelayUs(10u);

    DpRegClr(rx, ATC_T8103_LN_RX_SHM_DFE13, (1u << 0) | (1u << 2));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_DFE13, (1u << 1) | (1u << 3));
    DpRegClr(rx, ATC_T8103_LN_RX_SHM_DFE12, (1u << 30));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_DFE12, (1u << 31));
    DpRegClr(rx, ATC_T8103_LN_RX_SHM_SAVOS, (1u << 23));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_SAVOS, (1u << 24));

    DpRegSet(rt, ATC_T8103_LN_RX_TOP_TXMODE, (1u << 0));

    if (Cfg->txa_div2) {
        DpRegSet(rx, ATC_T8103_LN_RX_SHM_TERM19, (1u << 28));
    } else {
        DpRegClr(rx, ATC_T8103_LN_RX_SHM_TERM19, (1u << 28));
    }
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_TERM19, (1u << 29));
    DpRegClr(rx, ATC_T8103_LN_RX_SHM_TERM19, (1u << 30));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_TERM19, (1u << 31));
    DpRegClr(rx, ATC_T8103_LN_RX_SHM_DFE12, (1u << 28));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_DFE12, (1u << 29));

    DpRegMask(rx, ATC_T8103_LN_RX_SHM_TX17, 0x7FFF8000u,
              (1u << 20) | (1u << 22) | (1u << 27) | (1u << 30));
    DpRegMask(rx, ATC_T8103_LN_RX_SHM_TX18, 0x007FFFFFu,
              (1u << 4) | (1u << 7) | (1u << 11) | (1u << 14) | (1u << 17) | (1u << 22));

    DpRegSet(rx, ATC_T8103_LN_RX_SHM_DFE11, (1u << 25) | (1u << 26));
    DpDelayUs(10u);
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_DFE11, (1u << 23) | (1u << 24));
    DpDelayUs(10u);
    DpRegMask(rx, ATC_T8103_LN_RX_SHM_DFE10, 0xF8000000u, (0xAu << 27));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_DFE13, (1u << 15));
    DpDelayUs(10u);

    DpRegSet(rx, ATC_T8103_LN_RX_SHM_TERM19, (1u << 23) | (1u << 24));
    DpDelayUs(10u);
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_CTLE0, (1u << 20) | (1u << 21));
    DpRegClr(rx, ATC_T8103_LN_RX_SHM_DFE12, (1u << 22));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_DFE12, (1u << 23));
}

static inline void AtcT8103DpStopLane(volatile uint8_t *Core, uint32_t Lane)
{
    volatile uint8_t *tx = Core + (Lane ? ATC_T8103_LN1_TX_SHM : ATC_T8103_LN0_TX_SHM);
    volatile uint8_t *rx = Core + (Lane ? ATC_T8103_LN1_RX_SHM : ATC_T8103_LN0_RX_SHM);

    DpRegSet(tx, ATC_T8103_LN_TX_SHM_IMP0, (1u << 30) | (1u << 29));
    DpRegClr(tx, ATC_T8103_LN_TX_SHM_CFG1, (1u << 23));
    DpRegSet(tx, ATC_T8103_LN_TX_SHM_CFG1, (1u << 22) | (1u << 11) | (1u << 10));
    DpRegClr(tx, ATC_T8103_LN_TX_SHM_CFG0, (1u << 3));
    DpRegSet(tx, ATC_T8103_LN_TX_SHM_CFG0, (1u << 2));

    DpRegClr(tx, ATC_T8103_LN_TX_SHM_LDOCLK, (1u << 11));
    DpRegSet(tx, ATC_T8103_LN_TX_SHM_LDOCLK, (1u << 10));
    DpDelayUs(10u);
    DpRegClr(tx, ATC_T8103_LN_TX_SHM_LDOCLK, (1u << 9));
    DpRegSet(tx, ATC_T8103_LN_TX_SHM_LDOCLK, (1u << 8));
    DpDelayUs(10u);
    DpRegClr(tx, ATC_T8103_LN_TX_SHM_LDOCLK, (1u << 15));
    DpRegSet(tx, ATC_T8103_LN_TX_SHM_LDOCLK, (1u << 14));
    DpDelayUs(10u);
    DpRegClr(tx, ATC_T8103_LN_TX_SHM_LDOCLK, (1u << 13));
    DpRegSet(tx, ATC_T8103_LN_TX_SHM_LDOCLK, (1u << 12));
    DpDelayUs(10u);

    DpRegClr(rx, ATC_T8103_LN_RX_SHM_CTLE0, (1u << 20));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_CTLE0, (1u << 21));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_TERM19, (1u << 30) | (1u << 31));
    DpDelayUs(10u);
    DpRegClr(rx, ATC_T8103_LN_RX_SHM_TERM19, (1u << 23));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_TERM19, (1u << 24));
    DpDelayUs(10u);
    DpRegClr(rx, ATC_T8103_LN_RX_SHM_DFE11, (1u << 23));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_DFE11, (1u << 24));
    DpDelayUs(10u);
    DpRegClr(rx, ATC_T8103_LN_RX_SHM_DFE11, (1u << 25));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_DFE11, (1u << 26));
    DpDelayUs(10u);
    DpRegClr(rx, ATC_T8103_LN_RX_SHM_VREF22, (1u << 18));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_VREF22, (1u << 19));
    DpDelayUs(10u);
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_DFE12, (1u << 22) | (1u << 23));
    DpRegClr(rx, ATC_T8103_LN_RX_SHM_AFE1, (1u << 30));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_AFE1, (1u << 29));
    DpRegClr(rx, ATC_T8103_LN_RX_SHM_DFE12, (1u << 24));
    DpRegSet(rx, ATC_T8103_LN_RX_SHM_DFE12, (1u << 25));
}

static inline BOOLEAN AtcT8103DpLinkStart(
    volatile uint8_t *Core, uint32_t LinkRateMbps, uint8_t Pairs)
{
    const struct ntasi_t6000_dp_lr_cfg *cfg = ntasi_t6000_dp_rate_lookup(LinkRateMbps);
    if (Core == NULL || cfg == NULL || Pairs == 0u) {
        return FALSE;
    }
    if (!AtcT8103PollEq(Core, ATC_T8103_CMN_SHM_STS_REG0,
                        ATC_T8103_CMN_CMD_READY, ATC_T8103_CMN_CMD_READY,
                        ATC_T8103_TIMEOUT_US)) {
        return FALSE;
    }

    DpRegClr(Core, ATC_T8103_AUSPLL_FREQ_CFG, ATC_T8103_AUSPLL_FREQ_REFCLK);
    DpRegWr(Core, ATC_T8103_AUSPLL_FREQ_DESC_A,
            ((uint32_t)cfg->freq_target & 0x3FFu) |
                (8u << 14) | (3u << 18) | (8u << 22) | (7u << 26));
    DpRegMask(Core, ATC_T8103_AUSPLL_FREQ_DESC_B, 0x0FFFFFFFu,
              ((uint32_t)cfg->frac_den & 0x3FFFu) | (((uint32_t)cfg->frac_num & 0x3FFFu) << 14));
    DpRegMask(Core, ATC_T8103_AUSPLL_FREQ_DESC_C, 0x007FFFFFu,
              (((uint32_t)cfg->pclk_div & 0x1Fu) << 9) | (1u << 14) |
                  (((uint32_t)cfg->lfclk_ctrl & 0xFu) << 16) |
                  (((uint32_t)cfg->vclk_op_div & 0x3u) << 20) | (1u << 22));
    DpRegMask(Core, ATC_T8103_AUSPLL_CLKOUT_DIV, ATC_T8103_AUSPLL_REFBUF_DI_MASK, (7u << 16));
    if (cfg->vreg_bypass) {
        DpRegSet(Core, ATC_T8103_AUSPLL_CLKOUT_DTC_VREG, ATC_T8103_AUSPLL_DTC_VREG_BYPASS);
    } else {
        DpRegClr(Core, ATC_T8103_AUSPLL_CLKOUT_DTC_VREG, ATC_T8103_AUSPLL_DTC_VREG_BYPASS);
    }
    DpRegSet(Core, ATC_T8103_AUSPLL_BGR, ATC_T8103_AUSPLL_BGR_CTRL_AVAIL);
    DpRegSet(Core, ATC_T8103_AUSPLL_CLKOUT_MASTER, ATC_T8103_AUSPLL_DRVR_EN);

    if (!AtcT8103AuspllApbCmd(Core, 0u)) {
        return FALSE;
    }
    if (!AtcT8103PollEq(Core, ATC_T8103_DP_PCLK_STAT,
                        ATC_T8103_AUSPLL_LOCK, ATC_T8103_AUSPLL_LOCK,
                        ATC_T8103_TIMEOUT_US)) {
        return FALSE;
    }
    if (!AtcT8103AuspllApbCmd(Core, 0x2800u)) {
        return FALSE;
    }

    for (uint32_t lane = 0u; lane < 2u; lane++) {
        if ((Pairs & (1u << lane)) != 0u) {
            AtcT8103DpConfigureLane(Core, lane, cfg);
        }
    }
    DpRegClr(Core, ATC_T8103_TX_DP_CTRL0,
             ATC_T8103_DP_PMA_BYTECLK_RESET | ATC_T8103_DP_MAC_DIV20_CLK_SEL);
    return TRUE;
}

static inline BOOLEAN AtcT8103DpLinkStop(volatile uint8_t *Core, uint8_t ActivePairs)
{
    if (Core == NULL) {
        return FALSE;
    }
    DpRegSet(Core, ATC_T8103_TX_DP_CTRL0, ATC_T8103_DP_PMA_BYTECLK_RESET);
    for (uint32_t lane = 0u; lane < 2u; lane++) {
        if ((ActivePairs & (1u << lane)) != 0u) {
            AtcT8103DpStopLane(Core, lane);
        }
    }
    DpRegClr(Core, ATC_T8103_AUSPLL_CLKOUT_MASTER, ATC_T8103_AUSPLL_DRVR_EN);
    BOOLEAN cmdOk = AtcT8103AuspllApbCmd(Core, 3u);
    BOOLEAN unlockOk = AtcT8103PollEq(Core, ATC_T8103_DP_PCLK_STAT,
                                      ATC_T8103_AUSPLL_LOCK, 0u,
                                      ATC_T8103_TIMEOUT_US);
    return (cmdOk && unlockOk) ? TRUE : FALSE;
}

static inline void AtcT6000DpxbarInit(volatile uint8_t *Xbar)
{
    if (Xbar == NULL) {
        return;
    }
    /* T6000 crossbar tunable value = 5 (Asahi apple-display-crossbar.c). */
    (void)DpRegRd(Xbar, ATC_T6000_XBAR_UNK_TUNABLE);
    DpRegWr(Xbar, ATC_T6000_XBAR_UNK_TUNABLE, 5u);
    (void)DpRegRd(Xbar, ATC_T6000_XBAR_UNK_TUNABLE);
}

static inline void AtcT6000DpxbarRoute(volatile uint8_t *Xbar, uint32_t State)
{
    if (Xbar == NULL || State >= 9u) {
        return;
    }
    DpRegSet(Xbar, ATC_T6000_XBAR_OUT_N_CLK_EN, ATC_T6000_XBAR_ATC_DPPHY);
    DpRegClr(Xbar, ATC_T6000_XBAR_OUT_UNK_EN, ATC_T6000_XBAR_ATC_DPPHY);
    DpRegClr(Xbar, ATC_T6000_XBAR_OUT_PCLK1_EN, ATC_T6000_XBAR_ATC_DPPHY);
    DpRegClr(Xbar, ATC_T6000_XBAR_ATC_EN, ATC_T6000_XBAR_ATC_DPPHY);
    DpRegMask(Xbar, ATC_T6000_XBAR_MUX_CTRL, ATC_T6000_XBAR_MUX_DPPHY_MASK,
              ((State & 0xFu) << 20) | ((State & 0xFu) << 8));
}

static inline BOOLEAN AtcT6000DpxbarLinkUp(volatile uint8_t *Xbar, uint32_t State)
{
    if (Xbar == NULL || State >= 9u) {
        return FALSE;
    }
    uint32_t dispBit   = 1u << State;
    uint32_t dispBitEn = 1u << (2u * State);
    uint32_t atcBit    = ATC_T6000_XBAR_ATC_DPPHY;

    DpRegClr(Xbar, ATC_T6000_XBAR_WR_N_CLK_EN, dispBit);
    DpRegClr(Xbar, ATC_T6000_XBAR_RD_N_CLK_EN, dispBit);
    DpRegClr(Xbar, ATC_T6000_XBAR_OUT_N_CLK_EN, atcBit);
    DpDelayUs(1u);
    DpRegSet(Xbar, ATC_T6000_XBAR_WR_UNK_EN, dispBit);
    DpRegSet(Xbar, ATC_T6000_XBAR_RD_UNK_EN, dispBitEn);
    DpRegSet(Xbar, ATC_T6000_XBAR_OUT_UNK_EN, atcBit);
    DpRegSet(Xbar, ATC_T6000_XBAR_WR_DPTX_CLK_EN, dispBit);
    DpRegSet(Xbar, ATC_T6000_XBAR_RD_PCLK1_EN, dispBit);
    DpRegSet(Xbar, ATC_T6000_XBAR_OUT_PCLK1_EN, atcBit);
    DpRegSet(Xbar, ATC_T6000_XBAR_ATC_EN, atcBit);
    DpRegSet(Xbar, ATC_T6000_XBAR_DISPEXT_EN, dispBit);

    /* T8103/T6000 crossbar cycle-slip quirk */
    DpRegClr(Xbar, ATC_T6000_XBAR_RD_PCLK1_EN, dispBit);
    DpDelayUs(10u);
    DpRegSet(Xbar, ATC_T6000_XBAR_RD_PCLK1_EN, dispBit);
    return TRUE;
}

static inline BOOLEAN AtcT6000DpxbarLinkDown(volatile uint8_t *Xbar, uint32_t State)
{
    if (Xbar == NULL || State >= 9u) {
        return FALSE;
    }
    uint32_t dispBit   = 1u << State;
    uint32_t dispBitEn = 1u << (2u * State);
    uint32_t atcBit    = ATC_T6000_XBAR_ATC_DPPHY;

    DpRegClr(Xbar, ATC_T6000_XBAR_DISPEXT_EN, dispBit);
    DpRegClr(Xbar, ATC_T6000_XBAR_WR_DPTX_CLK_EN, dispBit);
    DpRegClr(Xbar, ATC_T6000_XBAR_RD_PCLK1_EN, dispBit);
    DpRegClr(Xbar, ATC_T6000_XBAR_OUT_PCLK1_EN, atcBit);
    DpRegClr(Xbar, ATC_T6000_XBAR_ATC_EN, atcBit);
    DpRegClr(Xbar, ATC_T6000_XBAR_WR_UNK_EN, dispBit);
    DpRegClr(Xbar, ATC_T6000_XBAR_RD_UNK_EN, dispBitEn);
    DpRegClr(Xbar, ATC_T6000_XBAR_OUT_UNK_EN, atcBit);
    DpDelayUs(1u);
    DpRegSet(Xbar, ATC_T6000_XBAR_WR_N_CLK_EN, dispBit);
    DpRegSet(Xbar, ATC_T6000_XBAR_RD_N_CLK_EN, dispBit);
    DpRegSet(Xbar, ATC_T6000_XBAR_OUT_N_CLK_EN, atcBit);
    return TRUE;
}
