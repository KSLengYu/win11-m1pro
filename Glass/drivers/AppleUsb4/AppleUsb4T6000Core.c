/* SPDX-License-Identifier: MIT */
#include "AppleUsb4T6000Core.h"

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd_le64(const uint8_t *p)
{
    return (uint64_t)rd_le32(p) |
           ((uint64_t)rd_le32(p + 4u) << 32);
}

static bool str_eq_ascii(const char *a, const char *b)
{
    if (!a || !b) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) {
            return false;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

static bool valid_16k_pa42(uint64_t pa)
{
    return (pa != 0ULL) &&
           ((pa & NTASI_DART_T6000_PAGE_MASK) == 0ULL) &&
           ((pa >> 42) == 0ULL);
}

bool ntasi_usb4_t6000_dart_l1_pte(uint64_t l2_pa, uint64_t *out_pte)
{
    if (!out_pte || !valid_16k_pa42(l2_pa)) {
        return false;
    }
    *out_pte = ((l2_pa >> 4) & NTASI_DART_T6000_PTE_OFFSET_MASK) |
               NTASI_DART_T6000_PTE_VALID;
    return true;
}

bool ntasi_usb4_t6000_dart_l2_pte(uint64_t page_pa, uint64_t *out_pte)
{
    if (!out_pte || !valid_16k_pa42(page_pa)) {
        return false;
    }
    *out_pte = ((page_pa >> 4) & NTASI_DART_T6000_PTE_OFFSET_MASK) |
               NTASI_DART_T6000_PTE_SP_END_ALL |
               NTASI_DART_T6000_PTE_VALID;
    return true;
}

bool ntasi_usb4_t6000_dart_ttbr(uint64_t l1_pa, uint32_t *out_ttbr)
{
    if (!out_ttbr || !valid_16k_pa42(l1_pa)) {
        return false;
    }
    *out_ttbr = (uint32_t)(l1_pa >> NTASI_DART_T6000_TTBR_SHIFT) |
                NTASI_DART_T6000_TTBR_VALID;
    return true;
}

bool ntasi_usb4_t6000_dart_iova_indices(uint64_t iova, uint32_t *out_ttbr,
                                        uint32_t *out_l1, uint32_t *out_l2)
{
    /* 16 KiB pages, 2-level table: L2=[24:14] (11b), L1=[35:25] (11b), TTBR=[37:36] (2b). */
    if (!out_ttbr || !out_l1 || !out_l2) {
        return false;
    }
    if ((iova >> 38) != 0ULL) {
        return false;
    }
    *out_l2   = (uint32_t)((iova >> 14) & 0x7FFu);
    *out_l1   = (uint32_t)((iova >> 25) & 0x7FFu);
    *out_ttbr = (uint32_t)((iova >> 36) & 0x3u);
    return true;
}

bool ntasi_usb4_t6000_decode_compact_tunable(const uint8_t raw[12], uint32_t span,
                                             uint32_t *out_off, uint32_t *out_mask,
                                             uint32_t *out_val)
{
    if (!raw || !out_off || !out_mask || !out_val) {
        return false;
    }
    uint32_t loc  = rd_le32(raw + 0u);
    uint32_t off  = loc & 0xFFFFFFu;
    uint32_t bits = loc >> 24;
    if (bits != 32u || (off & 3u) != 0u || span < 4u || off > span - 4u) {
        return false;
    }
    *out_off  = off;
    *out_mask = rd_le32(raw + 4u);
    *out_val  = rd_le32(raw + 8u);
    return true;
}

bool ntasi_usb4_t6000_decode_acio_tunable(const uint8_t raw[24], uint32_t span,
                                          uint32_t *out_off, uint32_t *out_mask,
                                          uint32_t *out_val, bool *out_end)
{
    if (out_end) {
        *out_end = false;
    }
    if (!raw || !out_off || !out_mask || !out_val) {
        return false;
    }
    uint32_t off  = rd_le32(raw + 0u);
    uint32_t size = rd_le32(raw + 4u);
    uint64_t mask = rd_le64(raw + 8u);
    uint64_t val  = rd_le64(raw + 16u);
    if (off == 0u && size == 0u && mask == 0ULL && val == 0ULL) {
        if (out_end) {
            *out_end = true;
        }
        return false;
    }
    if (size != 4u || (off & 3u) != 0u || span < 4u || off > span - 4u ||
        (mask >> 32) != 0ULL || (val >> 32) != 0ULL) {
        return false;
    }
    *out_off  = off;
    *out_mask = (uint32_t)mask;
    *out_val  = (uint32_t)val;
    return true;
}

bool ntasi_usb4_t6000_lookup_tunable(uint8_t adt_node_kind, const char *prop_name,
                                     uint8_t *out_target_kind, uint32_t *out_reg_offset,
                                     uint32_t *out_reg_span)
{
    static const struct {
        uint8_t     adt_node_kind;
        const char *prop_name;
        uint8_t     target_kind;
        uint32_t    reg_offset;
        uint32_t    reg_span;
    } kTable[] = {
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

    if (!prop_name) {
        return false;
    }
    for (size_t i = 0u; i < (sizeof(kTable) / sizeof(kTable[0])); i++) {
        if (kTable[i].adt_node_kind == adt_node_kind &&
            str_eq_ascii(kTable[i].prop_name, prop_name)) {
            if (out_target_kind) *out_target_kind = kTable[i].target_kind;
            if (out_reg_offset)  *out_reg_offset  = kTable[i].reg_offset;
            if (out_reg_span)    *out_reg_span    = kTable[i].reg_span;
            return true;
        }
    }
    return false;
}
