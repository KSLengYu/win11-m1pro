/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "../AppleUsb4T6000Core.h"

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_le64(uint8_t *p, uint64_t v)
{
    put_le32(p, (uint32_t)(v & 0xFFFFFFFFULL));
    put_le32(p + 4u, (uint32_t)(v >> 32));
}

static void test_dart_t6000_encoding(void)
{
    uint64_t pte = 0u;
    uint32_t ttbr = 0u;
    const uint64_t pa = 0x0000000A12344000ULL; /* 42-bit valid, 16 KiB aligned */

    assert(NTASI_DART_T6000_MAX_SIDS == 16u);

    assert(ntasi_usb4_t6000_dart_l1_pte(pa, &pte));
    assert(pte == ((pa >> 4) | 1ULL));
    assert((pte & NTASI_DART_T6000_PTE_SP_END_ALL) == 0ULL);

    assert(ntasi_usb4_t6000_dart_l2_pte(pa, &pte));
    assert(pte == ((pa >> 4) | (0xFFFULL << 40) | 1ULL));

    assert(ntasi_usb4_t6000_dart_ttbr(pa, &ttbr));
    assert(ttbr == ((uint32_t)(pa >> 12) | 0x80000000u));

    /* Reject zero, unaligned, and >42-bit physical addresses */
    assert(!ntasi_usb4_t6000_dart_l1_pte(0ULL, &pte));
    assert(!ntasi_usb4_t6000_dart_l1_pte(0x10001000ULL, &pte));
    assert(!ntasi_usb4_t6000_dart_l1_pte(1ULL << 42, &pte));
    assert(!ntasi_usb4_t6000_dart_l2_pte(0ULL, &pte));
    assert(!ntasi_usb4_t6000_dart_l2_pte(0x10002000ULL, &pte));
    assert(!ntasi_usb4_t6000_dart_l2_pte(1ULL << 42, &pte));
    assert(!ntasi_usb4_t6000_dart_ttbr(0ULL, &ttbr));
    assert(!ntasi_usb4_t6000_dart_ttbr(0x10001000ULL, &ttbr));
    assert(!ntasi_usb4_t6000_dart_ttbr(1ULL << 42, &ttbr));
}

static void test_dart_t6000_indices(void)
{
    uint32_t ti = 99u, l1 = 99u, l2 = 99u;

    assert(ntasi_usb4_t6000_dart_iova_indices(NTASI_USB4_T6000_DMA_IOVA_BASE, &ti, &l1, &l2));
    assert(ti == 0u && l1 == 0u && l2 == 4u);

    uint64_t high = (2ULL << 36) | (0x123ULL << 25) | (0x456ULL << 14);
    assert(ntasi_usb4_t6000_dart_iova_indices(high, &ti, &l1, &l2));
    assert(ti == 2u && l1 == 0x123u && l2 == 0x456u);

    assert(!ntasi_usb4_t6000_dart_iova_indices(1ULL << 38, &ti, &l1, &l2));
}

static void test_compact_tunable(void)
{
    uint8_t raw[12];
    uint32_t off = 0u, mask = 0u, val = 0u;

    put_le32(raw + 0u, (32u << 24) | 0x0040u);
    put_le32(raw + 4u, 0x0000FFFFu);
    put_le32(raw + 8u, 0x00001234u);
    assert(ntasi_usb4_t6000_decode_compact_tunable(raw, 0x4000u, &off, &mask, &val));
    assert(off == 0x0040u && mask == 0x0000FFFFu && val == 0x00001234u);

    put_le32(raw + 0u, (64u << 24) | 0x0040u);
    assert(!ntasi_usb4_t6000_decode_compact_tunable(raw, 0x4000u, &off, &mask, &val));
    put_le32(raw + 0u, (32u << 24) | 0x0042u);
    assert(!ntasi_usb4_t6000_decode_compact_tunable(raw, 0x4000u, &off, &mask, &val));
    put_le32(raw + 0u, (32u << 24) | 0x4000u);
    assert(!ntasi_usb4_t6000_decode_compact_tunable(raw, 0x4000u, &off, &mask, &val));
}

static void test_acio_tunable(void)
{
    uint8_t raw[24];
    uint32_t off = 0u, mask = 0u, val = 0u;
    bool end = true;

    put_le32(raw + 0u, 0x0040u);
    put_le32(raw + 4u, 4u);
    put_le64(raw + 8u, 0x0000FFFFULL);
    put_le64(raw + 16u, 0x00001234ULL);
    assert(ntasi_usb4_t6000_decode_acio_tunable(raw, 0x4000u, &off, &mask, &val, &end));
    assert(!end && off == 0x0040u && mask == 0x0000FFFFu && val == 0x00001234u);

    /* All-zero terminator */
    for (size_t i = 0u; i < sizeof(raw); i++) raw[i] = 0u;
    assert(!ntasi_usb4_t6000_decode_acio_tunable(raw, 0x4000u, &off, &mask, &val, &end));
    assert(end);

    /* Bad size != 4 */
    put_le32(raw + 0u, 0x0040u);
    put_le32(raw + 4u, 8u);
    put_le64(raw + 8u, 0xFFULL);
    put_le64(raw + 16u, 0x01ULL);
    assert(!ntasi_usb4_t6000_decode_acio_tunable(raw, 0x4000u, &off, &mask, &val, &end));
    assert(!end);

    /* Unaligned offset */
    put_le32(raw + 0u, 0x0042u);
    put_le32(raw + 4u, 4u);
    assert(!ntasi_usb4_t6000_decode_acio_tunable(raw, 0x4000u, &off, &mask, &val, &end));
    assert(!end);

    /* Out of span */
    put_le32(raw + 0u, 0x4000u);
    assert(!ntasi_usb4_t6000_decode_acio_tunable(raw, 0x4000u, &off, &mask, &val, &end));
    assert(!end);

    /* >32-bit mask */
    put_le32(raw + 0u, 0x0040u);
    put_le64(raw + 8u, 1ULL << 32);
    assert(!ntasi_usb4_t6000_decode_acio_tunable(raw, 0x4000u, &off, &mask, &val, &end));
    assert(!end);

    /* >32-bit value */
    put_le64(raw + 8u, 0xFFFFFFFFULL);
    put_le64(raw + 16u, 1ULL << 32);
    assert(!ntasi_usb4_t6000_decode_acio_tunable(raw, 0x4000u, &off, &mask, &val, &end));
    assert(!end);
}

static void test_lookup_tunable(void)
{
    static const struct {
        uint8_t     node_kind;
        const char *name;
        uint8_t     target_kind;
        uint32_t    reg_off;
        uint32_t    reg_span;
    } kCases[] = {
        { 0u, "top_tunables",                   NTASI_USB4_T6000_TUNE_RC,   0x00000u, 0x4000u },
        { 0u, "hbw_fabric_tunables",            NTASI_USB4_T6000_TUNE_RC,   0x04000u, 0x4000u },
        { 0u, "lbw_fabric_tunables",            NTASI_USB4_T6000_TUNE_RC,   0x08000u, 0x4000u },
        { 0u, "hi_up_tx_desc_fabric_tunables",  NTASI_USB4_T6000_TUNE_NHI,  0xF0000u, 0x4000u },
        { 0u, "hi_up_tx_data_fabric_tunables",  NTASI_USB4_T6000_TUNE_NHI,  0xEC000u, 0x4000u },
        { 0u, "hi_up_rx_desc_fabric_tunables",  NTASI_USB4_T6000_TUNE_NHI,  0xE8000u, 0x4000u },
        { 0u, "hi_up_wr_fabric_tunables",       NTASI_USB4_T6000_TUNE_NHI,  0xF4000u, 0x4000u },
        { 0u, "hi_up_merge_fabric_tunables",    NTASI_USB4_T6000_TUNE_NHI,  0xF8000u, 0x4000u },
        { 0u, "hi_dn_merge_fabric_tunables",    NTASI_USB4_T6000_TUNE_NHI,  0xFC000u, 0x4000u },
        { 0u, "fw_int_ctl_management_tunables", NTASI_USB4_T6000_TUNE_NHI,  0x04000u, 0x4000u },
        { 1u, "dart-tunables-instance-0",       NTASI_USB4_T6000_TUNE_DART, 0x00000u, 0x4000u },
    };

    uint8_t tk = 0xFFu;
    uint32_t off = 0xFFFFFFFFu, span = 0u;
    for (size_t i = 0u; i < (sizeof(kCases) / sizeof(kCases[0])); i++) {
        assert(ntasi_usb4_t6000_lookup_tunable(kCases[i].node_kind, kCases[i].name, &tk, &off, &span));
        assert(tk == kCases[i].target_kind && off == kCases[i].reg_off && span == kCases[i].reg_span);
        assert(!ntasi_usb4_t6000_lookup_tunable((uint8_t)(kCases[i].node_kind ^ 1u), kCases[i].name, &tk, &off, &span));
    }
    assert(!ntasi_usb4_t6000_lookup_tunable(0u, "pcie_adapter_regs_tunables", &tk, &off, &span));
    assert(!ntasi_usb4_t6000_lookup_tunable(1u, "dart-tunables-instance-1", &tk, &off, &span));
}

int main(void)
{
    test_dart_t6000_encoding();
    test_dart_t6000_indices();
    test_compact_tunable();
    test_acio_tunable();
    test_lookup_tunable();
    puts("apple-usb4-t6000-core: ok");
    return 0;
}
