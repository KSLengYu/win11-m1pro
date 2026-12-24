/* SPDX-License-Identifier: MIT */
#include "AppleTypeCT6000Core.h"

/*
 * Transcribed from aura/src/kboot_atc.c (atc_fuses_t6000_port0..2).
 * efuse_offset is relative to NTASI_T6000_EFUSE_BASE_PA (0x2922BC000).
 */
const struct ntasi_t6000_atc_fuse
    ntasi_t6000_atc_fuses[NTASI_T6000_NUM_PORTS][NTASI_T6000_FUSES_PER_PORT] = {
    {
        { 0xA14u,  5u, 6u, NTASI_T6000_REG_CIO3PLL_DCO_NCTRL,      0x0000007Fu },
        { 0xA14u, 11u, 6u, NTASI_T6000_REG_CIO3PLL_DCO_NCTRL,      0x00FE0000u },
        { 0xA14u, 17u, 2u, NTASI_T6000_REG_CIO3PLL_FRACN_CAN,      0x00060000u },
        { 0xA14u, 19u, 3u, NTASI_T6000_REG_CIO3PLL_DTC_VREG,       0x0001C000u },
        { 0xA14u,  0u, 5u, NTASI_T6000_REG_AUS_COMMON_SHIM_VREG,   0x0000007Cu },
        { 0xA10u, 25u, 2u, NTASI_T6000_REG_AUSPLL_DCO_EFUSE_SPARE, 0x00000600u },
        { 0xA10u, 22u, 3u, NTASI_T6000_REG_AUSPLL_DCO_EFUSE_SPARE, 0x00007000u },
        { 0xA10u, 30u, 2u, NTASI_T6000_REG_AUSPLL_FRACN_CAN,       0x00060000u },
        { 0xA10u, 27u, 3u, NTASI_T6000_REG_AUSPLL_CLKOUT_DTC_VREG, 0x0001C000u },
        { 0xA14u,  0u, 5u, NTASI_T6000_REG_AUS_COMMON_SHIM_VREG,   0x0000007Cu },
    },
    {
        { 0xA18u, 15u, 6u, NTASI_T6000_REG_CIO3PLL_DCO_NCTRL,      0x0000007Fu },
        { 0xA18u, 21u, 6u, NTASI_T6000_REG_CIO3PLL_DCO_NCTRL,      0x00FE0000u },
        { 0xA18u, 27u, 2u, NTASI_T6000_REG_CIO3PLL_FRACN_CAN,      0x00060000u },
        { 0xA18u, 29u, 3u, NTASI_T6000_REG_CIO3PLL_DTC_VREG,       0x0001C000u },
        { 0xA18u, 10u, 5u, NTASI_T6000_REG_AUS_COMMON_SHIM_VREG,   0x0000007Cu },
        { 0xA18u,  3u, 2u, NTASI_T6000_REG_AUSPLL_DCO_EFUSE_SPARE, 0x00000600u },
        { 0xA18u,  0u, 3u, NTASI_T6000_REG_AUSPLL_DCO_EFUSE_SPARE, 0x00007000u },
        { 0xA18u,  8u, 2u, NTASI_T6000_REG_AUSPLL_FRACN_CAN,       0x00060000u },
        { 0xA18u,  5u, 3u, NTASI_T6000_REG_AUSPLL_CLKOUT_DTC_VREG, 0x0001C000u },
        { 0xA18u, 10u, 5u, NTASI_T6000_REG_AUS_COMMON_SHIM_VREG,   0x0000007Cu },
    },
    {
        { 0xA1Cu, 25u, 6u, NTASI_T6000_REG_CIO3PLL_DCO_NCTRL,      0x0000007Fu },
        { 0xA1Cu, 31u, 6u, NTASI_T6000_REG_CIO3PLL_DCO_NCTRL,      0x00FE0000u },
        { 0xA20u,  5u, 2u, NTASI_T6000_REG_CIO3PLL_FRACN_CAN,      0x00060000u },
        { 0xA20u,  7u, 3u, NTASI_T6000_REG_CIO3PLL_DTC_VREG,       0x0001C000u },
        { 0xA1Cu, 20u, 5u, NTASI_T6000_REG_AUS_COMMON_SHIM_VREG,   0x0000007Cu },
        { 0xA1Cu, 13u, 2u, NTASI_T6000_REG_AUSPLL_DCO_EFUSE_SPARE, 0x00000600u },
        { 0xA1Cu, 10u, 3u, NTASI_T6000_REG_AUSPLL_DCO_EFUSE_SPARE, 0x00007000u },
        { 0xA1Cu, 18u, 2u, NTASI_T6000_REG_AUSPLL_FRACN_CAN,       0x00060000u },
        { 0xA1Cu, 15u, 3u, NTASI_T6000_REG_AUSPLL_CLKOUT_DTC_VREG, 0x0001C000u },
        { 0xA1Cu, 20u, 5u, NTASI_T6000_REG_AUS_COMMON_SHIM_VREG,   0x0000007Cu },
    },
};

const struct ntasi_t6000_tunable_spec ntasi_t6000_common_tunables[8] = {
    { "tunable_ATC_FABRIC",      0x45000u, 0x4000u },
    { "tunable_USB_ACIOPHY_TOP", 0x00000u, 0x4000u },
    { "tunable_AUS_CMN_SHM",     0x00A00u, 0x4000u },
    { "tunable_AUS_CMN_TOP",     0x00800u, 0x4000u },
    { "tunable_AUSPLL_CORE",     0x02200u, 0x4000u },
    { "tunable_AUSPLL_TOP",      0x02000u, 0x4000u },
    { "tunable_CIO3PLL_CORE",    0x02A00u, 0x4000u },
    { "tunable_CIO3PLL_TOP",     0x02800u, 0x4000u },
};

const struct ntasi_t6000_tunable_spec ntasi_t6000_usb_lane_tunables[2][4] = {
    {
        { "tunable_USB_LN0_AUSPMA_TX_TOP", 0x0C000u, 0x1000u },
        { "tunable_USB_LN0_AUSPMA_RX_TOP", 0x09000u, 0x1000u },
        { "tunable_USB_LN0_AUSPMA_RX_SHM", 0x0B000u, 0x1000u },
        { "tunable_USB_LN0_AUSPMA_RX_EQ",  0x0A000u, 0x1000u },
    },
    {
        { "tunable_USB_LN1_AUSPMA_TX_TOP", 0x13000u, 0x1000u },
        { "tunable_USB_LN1_AUSPMA_RX_TOP", 0x10000u, 0x1000u },
        { "tunable_USB_LN1_AUSPMA_RX_SHM", 0x12000u, 0x1000u },
        { "tunable_USB_LN1_AUSPMA_RX_EQ",  0x11000u, 0x1000u },
    },
};

const struct ntasi_t6000_tunable_spec ntasi_t6000_dp_lane_tx_tunable[2] = {
    { "tunable_DP_LN0_AUSPMA_TX_TOP", 0x0C000u, 0x1000u },
    { "tunable_DP_LN1_AUSPMA_TX_TOP", 0x13000u, 0x1000u },
};

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

uint32_t ntasi_t6000_fuse_extract(uint32_t word0, uint32_t word1,
                                  uint8_t bit, uint8_t len, uint32_t reg_mask)
{
    uint64_t raw;
    uint32_t field_val;
    uint32_t shift = 0u;
    uint32_t m = reg_mask;

    if (len == 0u || len > 32u || reg_mask == 0u ||
        (unsigned int)bit + (unsigned int)len > 64u) {
        return 0u;
    }

    raw = ((uint64_t)word1 << 32) | (uint64_t)word0;
    raw >>= bit;
    raw &= (len == 32u) ? 0xFFFFFFFFULL : ((1ULL << len) - 1ULL);
    field_val = (uint32_t)raw;

    while ((m & 1u) == 0u) {
        m >>= 1;
        shift++;
    }
    return (field_val << shift) & reg_mask;
}

bool ntasi_t6000_decode_compact_tunable(const uint8_t raw[12], uint32_t span,
                                        uint32_t *out_off, uint32_t *out_mask,
                                        uint32_t *out_val)
{
    uint32_t loc;
    uint32_t off;
    uint32_t bits;

    if (!raw || !out_off || !out_mask || !out_val) {
        return false;
    }
    loc = rd_le32(raw + 0u);
    off = loc & 0xFFFFFFu;
    bits = loc >> 24;
    if (bits != 32u || (off & 3u) != 0u || span < 4u || off > span - 4u) {
        return false;
    }
    *out_off = off;
    *out_mask = rd_le32(raw + 4u);
    *out_val = rd_le32(raw + 8u);
    return true;
}

void ntasi_t6000_usb3_lane_config(bool flipped, uint32_t *out_lane_mode,
                                  uint32_t *out_crossbar, bool *out_lane_swap)
{
    if (!flipped) {
        if (out_lane_mode) *out_lane_mode = (1u << 0) | (1u << 3) | (2u << 6) | (2u << 9);
        if (out_crossbar)  *out_crossbar  = 0x10u | (0x008u << 5);
        if (out_lane_swap) *out_lane_swap = false;
    } else {
        if (out_lane_mode) *out_lane_mode = (2u << 0) | (2u << 3) | (1u << 6) | (1u << 9);
        if (out_crossbar)  *out_crossbar  = 0x11u | (0x008u << 5);
        if (out_lane_swap) *out_lane_swap = true;
    }
}

uint32_t ntasi_t6000_classify_mode(uint32_t status, uint32_t data_status,
                                   bool *out_plug, bool *out_flipped)
{
    bool plug = (status & (1u << 0)) != 0u;
    bool flipped = (status & (1u << 4)) != 0u;
    bool is_dfp = (status & (1u << 6)) != 0u;

    if (out_plug)    *out_plug    = plug;
    if (out_flipped) *out_flipped = flipped;
    if (!plug || !is_dfp) {
        return 1u; /* APPLE_TYPEC_MODE_OFF */
    }
    if ((data_status & (1u << 5)) != 0u) {
        return 3u; /* APPLE_TYPEC_MODE_USB3 */
    }
    if ((data_status & ((1u << 4) | (1u << 8) | (1u << 16) | (1u << 23))) != 0u) {
        return 2u; /* APPLE_TYPEC_MODE_USB2 */
    }
    return 1u; /* APPLE_TYPEC_MODE_OFF (charge-only / no data bits) */
}

bool ntasi_t6000_should_cycle_usb2(uint32_t active_mode, uint32_t reconfig_count,
                                   bool usb2_already_host_running)
{
    if (reconfig_count == 0u && usb2_already_host_running) {
        return false;
    }
    return (active_mode == 1u || !usb2_already_host_running);
}
