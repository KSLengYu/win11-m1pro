/* SPDX-License-Identifier: MIT */
#ifndef NTASI_APPLE_TYPEC_T6000_CORE_H
#define NTASI_APPLE_TYPEC_T6000_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NTASI_T6000_NUM_PORTS       3u
#define NTASI_T6000_FUSES_PER_PORT  10u
#define NTASI_T6000_EFUSE_BASE_PA   0x2922BC000ULL
#define NTASI_T6000_EFUSE_LEN       0x4000u

/* T8103/T6000 ATCPHY core register offsets (aura/src/dcp/atc_phy_t8103.c). */
#define NTASI_ATCPHY_T6000_CFG0               0x00008u
#define NTASI_ATCPHY_T6000_CFG0_CMN_BIG       (1u << 0)
#define NTASI_ATCPHY_T6000_CFG0_CMN_BIG_OV    (1u << 1)
#define NTASI_ATCPHY_T6000_CFG0_CMN_SML       (1u << 2)
#define NTASI_ATCPHY_T6000_CFG0_CMN_SML_OV    (1u << 3)
#define NTASI_ATCPHY_T6000_CFG0_CMN_CLAMP_OV  (1u << 5)
#define NTASI_ATCPHY_T6000_CFG0_RX_SML_OV     (3u << 8)
#define NTASI_ATCPHY_T6000_CFG0_RX_BIG_OV     (3u << 12)
#define NTASI_ATCPHY_T6000_CFG0_RX_CLAMP_OV   (3u << 16)

#define NTASI_ATCPHY_T6000_LANE_MODE          0x00048u
#define NTASI_ATCPHY_T6000_CROSSBAR           0x0004Cu

/* T8103/T6000 USB3 host BIST registers (AppleUsbTypeCBringupDxe.c:275-290). */
#define NTASI_ATCPHY_T6000_BIST_CIOPHY_CFG1          0x00084u
#define NTASI_ATCPHY_T6000_BIST_CIOPHY_CFG1_CLK_EN   (1u << 27)
#define NTASI_ATCPHY_T6000_BIST_CIOPHY_CFG1_BIST_EN  (1u << 28)
#define NTASI_ATCPHY_T6000_BIST_OV_CFG               0x0008Cu
#define NTASI_ATCPHY_T6000_BIST_OV_CFG_LN0_RESET_N   (1u << 13)
#define NTASI_ATCPHY_T6000_BIST_OV_CFG_LN0_PWR_DOWN  (1u << 25)
#define NTASI_ATCPHY_T6000_BIST_READ_CTRL            0x00090u
#define NTASI_ATCPHY_T6000_BIST_READ_CTRL_LN0_RE     (1u << 2)
#define NTASI_ATCPHY_T6000_PHY_STAT                  0x0009Cu
#define NTASI_ATCPHY_T6000_PHY_STAT_LN0_UNK0         (1u << 0)
#define NTASI_ATCPHY_T6000_PHY_STAT_LN0_UNK23        (1u << 23)
#define NTASI_ATCPHY_T6000_BIST_PHY_CFG0             0x000A8u
#define NTASI_ATCPHY_T6000_BIST_PHY_CFG0_LN0_RESET_N (1u << 0)
#define NTASI_ATCPHY_T6000_BIST_PHY_CFG1             0x000ACu
#define NTASI_ATCPHY_T6000_BIST_PHY_CFG1_LN0_PD_MASK 0x3C00u
#define NTASI_ATCPHY_T6000_BIST_PHY_CFG1_LN0_PD_SH   10u

#define NTASI_ATCPHY_T6000_SLEEP_CTRL                0x001B0u
#define NTASI_ATCPHY_T6000_SLEEP_CTRL_TX_BIG_OV      (3u << 2)
#define NTASI_ATCPHY_T6000_SLEEP_CTRL_TX_SML_OV      (3u << 6)
#define NTASI_ATCPHY_T6000_SLEEP_CTRL_TX_CLAMP_OV    (3u << 10)

#define NTASI_ATCPHY_T6000_AUSPLL_FSM_CTRL           0x01014u
#define NTASI_ATCPHY_T6000_AUSPLL_APB_CMD_OV         0x02000u
#define NTASI_ATCPHY_T6000_AUSPLL_APB_CMD_UNK28      (1u << 28)

#define NTASI_ATCPHY_T6000_CIO3PLL_CLK_CTRL          0x02A00u
#define NTASI_ATCPHY_T6000_CIO3PLL_CLK_PCLK_EN       (1u << 1)
#define NTASI_ATCPHY_T6000_CIO3PLL_CLK_REFCLK_EN     (1u << 5)

#define NTASI_ATCPHY_T6000_LN0_RX_TOP_PMAFSM         0x09010u
#define NTASI_ATCPHY_T6000_LN1_RX_TOP_PMAFSM         0x10010u
#define NTASI_ATCPHY_T6000_PMAFSM_PCS_OV             (1u << 0)
#define NTASI_ATCPHY_T6000_PMAFSM_PCS_REQ            (1u << 9)

#define NTASI_ATCPHY_T6000_POWER_CTRL                0x20000u
#define NTASI_ATCPHY_T6000_POWER_STAT                0x20004u
#define NTASI_ATCPHY_T6000_MISC                      0x20008u
#define NTASI_ATCPHY_T6000_MISC_RESET_N              (1u << 0)
#define NTASI_ATCPHY_T6000_MISC_LANE_SWAP            (1u << 2)

/* Fuse target registers (aura/src/atc_fuses.h). */
#define NTASI_T6000_REG_CIO3PLL_DCO_NCTRL      0x2A38u
#define NTASI_T6000_REG_CIO3PLL_FRACN_CAN      0x2AA4u
#define NTASI_T6000_REG_CIO3PLL_DTC_VREG       0x2A20u
#define NTASI_T6000_REG_AUS_COMMON_SHIM_VREG   0x0A04u
#define NTASI_T6000_REG_AUSPLL_DCO_EFUSE_SPARE 0x222Cu
#define NTASI_T6000_REG_AUSPLL_FRACN_CAN       0x22A4u
#define NTASI_T6000_REG_AUSPLL_CLKOUT_DTC_VREG 0x2220u

struct ntasi_t6000_atc_fuse {
    uint32_t efuse_offset;
    uint8_t  fuse_bit;
    uint8_t  fuse_len;
    uint32_t reg_offset;
    uint32_t reg_mask;
};

struct ntasi_t6000_tunable_spec {
    const char *adt_name;
    uint32_t    reg_offset;
    uint32_t    reg_span;
};

extern const struct ntasi_t6000_atc_fuse
    ntasi_t6000_atc_fuses[NTASI_T6000_NUM_PORTS][NTASI_T6000_FUSES_PER_PORT];

extern const struct ntasi_t6000_tunable_spec ntasi_t6000_common_tunables[8];
extern const struct ntasi_t6000_tunable_spec ntasi_t6000_usb_lane_tunables[2][4];
extern const struct ntasi_t6000_tunable_spec ntasi_t6000_dp_lane_tx_tunable[2];
extern const struct ntasi_t6000_tunable_spec ntasi_t6000_cio_lane_tunables[2][4];

struct ntasi_t6000_dp_lr_cfg {
    uint16_t mhz;
    uint16_t freq_target;
    uint16_t frac_den;
    uint16_t frac_num;
    uint8_t  pclk_div;
    uint8_t  lfclk_ctrl;
    uint8_t  vclk_op_div;
    bool     vreg_bypass;
    bool     ldoclk_bypass;
    bool     txa_div2;
};

const struct ntasi_t6000_dp_lr_cfg *ntasi_t6000_dp_rate_lookup(uint32_t link_rate_mbps);

uint32_t ntasi_t6000_fuse_extract(uint32_t word0, uint32_t word1,
                                  uint8_t bit, uint8_t len, uint32_t reg_mask);

bool ntasi_t6000_decode_compact_tunable(const uint8_t raw[12], uint32_t span,
                                        uint32_t *out_off, uint32_t *out_mask,
                                        uint32_t *out_val);

bool ntasi_t6000_lane_config(uint32_t mode, bool flipped,
                             uint32_t *out_lane_mode, uint32_t *out_crossbar,
                             bool *out_dp_lane0, bool *out_dp_lane1,
                             bool *out_lane_swap);

void ntasi_t6000_usb3_lane_config(bool flipped, uint32_t *out_lane_mode,
                                  uint32_t *out_crossbar, bool *out_lane_swap);

uint8_t ntasi_t6000_dpxbar_state_for_port(uint32_t port);

uint32_t ntasi_t6000_classify_mode(uint32_t status, uint32_t data_status,
                                   bool *out_plug, bool *out_flipped);

bool ntasi_t6000_should_cycle_usb2(uint32_t active_mode, uint32_t reconfig_count,
                                   bool usb2_already_host_running);

#endif /* NTASI_APPLE_TYPEC_T6000_CORE_H */
