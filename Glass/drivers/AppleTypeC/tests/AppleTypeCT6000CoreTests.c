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

    /* Plugged SRC/DFP USB3+DP dock */
    assert(ntasi_t6000_classify_mode(1u | (1u << 6), (1u << 4) | (1u << 5) | (1u << 8), &plug, &flipped) == 3u);
    assert(plug && !flipped);

    /* Plugged SRC/DFP USB4+USB3 fallback */
    assert(ntasi_t6000_classify_mode(1u | (1u << 6), (1u << 5) | (1u << 23), &plug, &flipped) == 3u);
    assert(plug && !flipped);

    /* Plugged SRC/DFP DP-only or USB4-only without USB3 falls back to USB2 */
    assert(ntasi_t6000_classify_mode(1u | (1u << 6), (1u << 8), &plug, &flipped) == 2u);
    assert(ntasi_t6000_classify_mode(1u | (1u << 6), (1u << 23), &plug, &flipped) == 2u);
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
    test_classify_mode();
    test_should_cycle_usb2();
    puts("apple-typec-t6000-core: ok");
    return 0;
}
