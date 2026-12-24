/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "../AppleTypeCT6000Core.h"

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void test_fuse_extract(void)
{
    /* Normal extraction within word0: port 0 fuse[0], offset 5, len 6 -> mask [6:0] */
    uint32_t v = ntasi_t6000_fuse_extract(0x2Bu << 5, 0u, 5u, 6u, 0x7Fu);
    assert(v == 0x2Bu);

    /* Bit-31 boundary crossing: port 2 fuse[1], bit 31, len 6 -> mask [23:17] */
    uint32_t w0 = 1u << 31;       /* LSB of 6-bit value = 1 */
    uint32_t w1 = 0x15u;          /* upper 5 bits = 0b10101 -> combined 0b101011 = 0x2B */
    v = ntasi_t6000_fuse_extract(w0, w1, 31u, 6u, 0x00FE0000u);
    assert(v == (0x2Bu << 17));

    /* Verify port 2 fuse[1] matches expected table metadata */
    assert(ntasi_t6000_atc_fuses[2][1].efuse_offset == 0xA1Cu);
    assert(ntasi_t6000_atc_fuses[2][1].fuse_bit == 31u);
    assert(ntasi_t6000_atc_fuses[2][1].fuse_len == 6u);
    assert(ntasi_t6000_atc_fuses[2][1].reg_offset == NTASI_T6000_REG_CIO3PLL_DCO_NCTRL);
    assert(ntasi_t6000_atc_fuses[2][1].reg_mask == 0x00FE0000u);

    /* Invalid inputs return 0 */
    assert(ntasi_t6000_fuse_extract(0xFFFFFFFFu, 0xFFFFFFFFu, 60u, 5u, 0xFFu) == 0u);
    assert(ntasi_t6000_fuse_extract(0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u, 0xFFu) == 0u);
    assert(ntasi_t6000_fuse_extract(0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 4u, 0u) == 0u);
    assert(ntasi_t6000_fuse_extract(0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 33u, 0xFFu) == 0u);
}

static void test_decode_compact_tunable(void)
{
    uint8_t raw[12];
    uint32_t off = 0u, mask = 0u, val = 0u;

    /* Valid 32-bit aligned entry inside span */
    put_le32(raw + 0u, (32u << 24) | 0x0100u);
    put_le32(raw + 4u, 0x00FF0000u);
    put_le32(raw + 8u, 0x00420000u);
    assert(ntasi_t6000_decode_compact_tunable(raw, 0x1000u, &off, &mask, &val));
    assert(off == 0x0100u && mask == 0x00FF0000u && val == 0x00420000u);

    /* Reject non-32-bit width */
    put_le32(raw + 0u, (64u << 24) | 0x0100u);
    assert(!ntasi_t6000_decode_compact_tunable(raw, 0x1000u, &off, &mask, &val));

    /* Reject unaligned offset */
    put_le32(raw + 0u, (32u << 24) | 0x0102u);
    assert(!ntasi_t6000_decode_compact_tunable(raw, 0x1000u, &off, &mask, &val));

    /* Reject out-of-span offset */
    put_le32(raw + 0u, (32u << 24) | 0x0FFCu);
    assert(ntasi_t6000_decode_compact_tunable(raw, 0x1000u, &off, &mask, &val));
    put_le32(raw + 0u, (32u << 24) | 0x1000u);
    assert(!ntasi_t6000_decode_compact_tunable(raw, 0x1000u, &off, &mask, &val));
}

static void test_usb3_lane_config(void)
{
    uint32_t lm = 0u, xb = 0u;
    bool sw = true;

    ntasi_t6000_usb3_lane_config(false, &lm, &xb, &sw);
    assert(lm == 0x489u);
    assert(xb == 0x110u);
    assert(!sw);

    ntasi_t6000_usb3_lane_config(true, &lm, &xb, &sw);
    assert(lm == 0x252u);
    assert(xb == 0x111u);
    assert(sw);
}

static void test_lane_config_and_dp_rates(void)
{
    uint32_t lm = 0u, xb = 0u;
    bool dp0 = false, dp1 = false, sw = false;

    /* Invalid modes rejected */
    assert(!ntasi_t6000_lane_config(0u, false, &lm, &xb, &dp0, &dp1, &sw));
    assert(!ntasi_t6000_lane_config(1u, false, &lm, &xb, &dp0, &dp1, &sw));
    assert(!ntasi_t6000_lane_config(2u, false, &lm, &xb, &dp0, &dp1, &sw));
    assert(!ntasi_t6000_lane_config(6u, false, &lm, &xb, &dp0, &dp1, &sw));

    /* Mode 3 (USB3 + 2-lane DP) */
    assert(ntasi_t6000_lane_config(3u, false, &lm, &xb, &dp0, &dp1, &sw));
    assert(lm == 0x489u && xb == 0x110u && !dp0 && dp1 && !sw);
    assert(ntasi_t6000_lane_config(3u, true, &lm, &xb, &dp0, &dp1, &sw));
    assert(lm == 0x252u && xb == 0x111u && dp0 && !dp1 && sw);

    /* Mode 4 (USB4 / TBT) */
    assert(ntasi_t6000_lane_config(4u, false, &lm, &xb, &dp0, &dp1, &sw));
    assert(lm == 0u && xb == 0x00u && !dp0 && !dp1 && !sw);
    assert(ntasi_t6000_lane_config(4u, true, &lm, &xb, &dp0, &dp1, &sw));
    assert(lm == 0u && xb == 0x01u && !dp0 && !dp1 && !sw);

    /* Mode 5 (4-lane DP) */
    assert(ntasi_t6000_lane_config(5u, false, &lm, &xb, &dp0, &dp1, &sw));
    assert(lm == 0x492u && xb == (0x14u | (0x100u << 5) | (1u << 17)) && dp0 && dp1 && !sw);
    assert(ntasi_t6000_lane_config(5u, true, &lm, &xb, &dp0, &dp1, &sw));
    assert(lm == 0x492u && xb == (0x14u | (0x008u << 5)) && dp0 && dp1 && !sw);

    /* CIO lane tunable table matches T6000 ADT names/offsets */
    assert(ntasi_t6000_cio_lane_tunables[0][0].reg_offset == 0x0C000u &&
           ntasi_t6000_cio_lane_tunables[0][0].reg_span == 0x1000u);
    assert(ntasi_t6000_cio_lane_tunables[1][3].reg_offset == 0x11000u &&
           ntasi_t6000_cio_lane_tunables[1][3].reg_span == 0x1000u);

    /* DP link rate table lookup */
    const struct ntasi_t6000_dp_lr_cfg *r;
    r = ntasi_t6000_dp_rate_lookup(1620u);
    assert(r && r->mhz == 1620u && r->freq_target == 0x21Cu && r->frac_den == 0u &&
           r->pclk_div == 0x13u && r->txa_div2 && r->ldoclk_bypass && r->vreg_bypass);
    r = ntasi_t6000_dp_rate_lookup(2700u);
    assert(r && r->mhz == 2700u && r->freq_target == 0x1C2u && r->frac_num == 0x1FFFu &&
           r->pclk_div == 0x09u && !r->txa_div2 && r->ldoclk_bypass && r->vreg_bypass);
    r = ntasi_t6000_dp_rate_lookup(5400u);
    assert(r && r->mhz == 5400u && r->freq_target == 0x1C2u && r->vclk_op_div == 0u &&
           r->pclk_div == 0x04u && !r->txa_div2 && r->ldoclk_bypass && r->vreg_bypass);
    r = ntasi_t6000_dp_rate_lookup(8100u);
    assert(r && r->mhz == 8100u && r->freq_target == 0x2A3u && r->frac_num == 0x2FFDu &&
           r->lfclk_ctrl == 0x6u && !r->txa_div2 && !r->ldoclk_bypass && !r->vreg_bypass);
    assert(ntasi_t6000_dp_rate_lookup(0u) == NULL);
    assert(ntasi_t6000_dp_rate_lookup(4000u) == NULL);

    /* DPXBAR state routing */
    assert(ntasi_t6000_dpxbar_state_for_port(0u) == 0u);
    assert(ntasi_t6000_dpxbar_state_for_port(1u) == 2u);
    assert(ntasi_t6000_dpxbar_state_for_port(2u) == 0u);
}

static void test_classify_mode(void)
{
    bool plug = true, flipped = true;

    /* Unplugged */
    assert(ntasi_t6000_classify_mode(0u, 0xFFFFFFFFu, &plug, &flipped) == 1u);
    assert(!plug && !flipped);

    /* Plugged SNK/UFP (no bit 6) stays OFF even with USB2|USB3 bits set */
    assert(ntasi_t6000_classify_mode(1u, (1u << 4) | (1u << 5), &plug, &flipped) == 1u);
    assert(plug && !flipped);

    /* Plugged SRC/DFP charge-only (no data bits) stays OFF */
    assert(ntasi_t6000_classify_mode(1u | (1u << 5) | (1u << 6), 0u, &plug, &flipped) == 1u);
    assert(plug && !flipped);

    /* Plugged SRC/DFP USB2-only */
    assert(ntasi_t6000_classify_mode(1u | (1u << 6), (1u << 4), &plug, &flipped) == 2u);
    assert(plug && !flipped);

    /* Plugged SRC/DFP USB3 flipped */
    assert(ntasi_t6000_classify_mode(1u | (1u << 4) | (1u << 6), (1u << 5), &plug, &flipped) == 3u);
    assert(plug && flipped);

    /* Plugged SRC/DFP USB3+DP dock stays USB3 (2-lane USB3 + 2-lane DP) */
    assert(ntasi_t6000_classify_mode(1u | (1u << 6), (1u << 4) | (1u << 5) | (1u << 8), &plug, &flipped) == 3u);
    assert(plug && !flipped);

    /* Plugged SRC/DFP USB4 and TBT select mode 4 (APPLE_TYPEC_MODE_USB4) */
    assert(ntasi_t6000_classify_mode(1u | (1u << 6), (1u << 5) | (1u << 23), &plug, &flipped) == 4u);
    assert(ntasi_t6000_classify_mode(1u | (1u << 6), (1u << 23), &plug, &flipped) == 4u);
    assert(ntasi_t6000_classify_mode(1u | (1u << 6), (1u << 16), &plug, &flipped) == 4u);
    assert(plug && !flipped);

    /* Plugged SRC/DFP DP-only (without USB3) selects mode 5 (APPLE_TYPEC_MODE_DP) */
    assert(ntasi_t6000_classify_mode(1u | (1u << 6), (1u << 8), &plug, &flipped) == 5u);
    assert(ntasi_t6000_classify_mode(1u | (1u << 6), (1u << 4) | (1u << 8), &plug, &flipped) == 5u);
    assert(plug && !flipped);
}

static void test_should_cycle_usb2(void)
{
    /* Initial attach preserves live USB2 host PHY (e.g. Port 2 Ethernet) */
    assert(!ntasi_t6000_should_cycle_usb2(1u, 0u, true));
    /* Initial attach cycles when USB2 host PHY is not running */
    assert(ntasi_t6000_should_cycle_usb2(1u, 0u, false));

    /* Post-unplug re-attach (reconfig_count > 0, active_mode == OFF) always cycles */
    assert(ntasi_t6000_should_cycle_usb2(1u, 1u, true));
    assert(ntasi_t6000_should_cycle_usb2(1u, 1u, false));

    /* Active USB2 -> USB3 transition does not drop running USB2 PHY */
    assert(!ntasi_t6000_should_cycle_usb2(2u, 1u, true));
    assert(ntasi_t6000_should_cycle_usb2(2u, 1u, false));
}

int main(void)
{
    test_fuse_extract();
    test_decode_compact_tunable();
    test_usb3_lane_config();
    test_lane_config_and_dp_rates();
    test_classify_mode();
    test_should_cycle_usb2();
    puts("apple-typec-t6000-core: ok");
    return 0;
}
