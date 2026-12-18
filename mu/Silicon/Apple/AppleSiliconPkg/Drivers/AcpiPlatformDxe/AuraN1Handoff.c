/* SPDX-License-Identifier: MIT */
#include <IndustryStandard/AuraN1Handoff.h>

static uint16_t u16(const unsigned char *p)
{
    return (uint16_t)(p[0] | (uint16_t)p[1] << 8);
}

static uint32_t u32(const unsigned char *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t u64(const unsigned char *p)
{
    return u32(p) | (uint64_t)u32(p + 4) << 32;
}

int aura_n1_validate(const void *record, size_t size, uint32_t chip,
                     uint32_t board, const struct aura_n1_reader *reader)
{
    static const uint64_t resources_t8142[6][2] = {
        {UINT64_C(0x1cb0000000), 0x200000}, {UINT64_C(0x488000000), 0x20000},
        {UINT64_C(0x488028000), 0x4000}, {UINT64_C(0x48f010000), 0x1000},
        {UINT64_C(0x39a000300), 4}, {UINT64_C(0xb80000000), 0x600000}
    };
    static const uint64_t resources_t8152[6][2] = {
        {UINT64_C(0x1cb0000000), 0x200000}, {UINT64_C(0x388000000), 0x20000},
        {UINT64_C(0x388028000), 0x4000}, {UINT64_C(0x38f010000), 0x1000},
        {UINT64_C(0x31a00000c), 4}, {UINT64_C(0xb80000000), 0x600000}
    };
    const uint64_t (*resources)[2];
    const unsigned char *b = record;
    uint64_t ecam_base, dart_base, port_base, bar_base;
    uint32_t value, p1, p3, p4;
    unsigned i;
    int is_t8152;

    if (chip == 0x8142) {
        resources = resources_t8142;
        is_t8152 = 0;
    } else if (chip == 0x8152) {
        resources = resources_t8152;
        is_t8152 = 1;
    } else {
        return -1;
    }

    if (!b || size != AURA_N1_HANDOFF_BYTES || !reader || !reader->read32 ||
        board == 0 || u32(b) != 0x4831574e ||
        u16(b + 4) != 1 || u16(b + 6) != AURA_N1_HANDOFF_BYTES ||
        u32(b + 8) != 7 || u32(b + 12) != chip || u32(b + 16) != board ||
        u32(b + 20) != 0x32354776 || u16(b + 24) != 0x100 ||
        u16(b + 26) != 0x101 || u16(b + 28) != 0x102 || u16(b + 30) != 0)
        return -1;
    for (i = 0; i < 6; i++)
        if (u64(b + 32 + i * 16) != resources[i][0] ||
            u64(b + 40 + i * 16) != resources[i][1])
            return -1;

    ecam_base = resources[0][0];
    dart_base = resources[1][0];
    port_base = resources[2][0];
    bar_base = resources[5][0];

#define READ(address, output) do { \
    if (reader->read32(reader->context, (address), &(output))) return -2; \
} while (0)
    if (is_t8152) {
        /* T8152 uses Gen3 DART: require EL2 N1CAPS TLBI support (bit 1). */
        READ(AURA_N1_CAPS_ADDRESS, value);
        if (!(value & AURA_N1_CAP_TLBI)) return -3;
    }
    /* Endpoint access is only safe after the port confirms link-up. */
    READ(port_base + 0x208u, value);
    if (!(value & 1) || value == UINT32_MAX) return -3;
    READ(ecam_base, value);
    if (is_t8152) {
        if ((value & 0xffffu) != 0x106bu ||
            (value >> 16) < 0x1000u || (value >> 16) > 0x10ffu)
            return -3;
    } else if (value != 0x100c106b) {
        return -3;
    }
    for (i = 0; i < 3; i++) {
        uint64_t ecam = ecam_base + 0x100000u + (uint64_t)i * 0x1000u;
        READ(ecam, value);
        if (i && value == UINT32_MAX) continue; /* Radios can appear after ROM. */
        if (i ? value != ((0x1901u + i) << 16 | 0x106b) :
                value != 0x1900106b && value != 0x1901106b)
            return -3;
        READ(ecam + 4, value);
        if (value & 4) return -3;
        if (!i && !(value & 2)) return -3;
    }
    READ(ecam_base + 0x100010u, value);
    /* PREFETCH bit3 does not change the owned address or memory type bits2:1.
     * Keep the fixed non-cacheable _CRS and reject I/O/unsupported BAR types. */
    if ((value & ~15u) != 0x80000000 || (value & 1) ||
        ((value & 6) != 0 && (value & 6) != 4)) return -3;
    if (value & 4) {
        READ(ecam_base + 0x100014u, value);
        if (value) return -3;
    }
    READ(bar_base + 0x8000u, value);
    if (value) return -3;
    READ(dart_base + 0x0u, p1);
    READ(dart_base + 0x8u, p3);
    READ(dart_base + 0xcu, p4);
    if (is_t8152) {
        if (((p1 >> 24) & 15) != 14 || p3 != 0x2a2a0300u ||
            !(p4 & 511) || (p4 & 511) > 256)
            return -3;
    } else {
        if (((p1 >> 24) & 15) != 14 || ((p3 >> 24) & 63) != 42 ||
            ((p3 >> 16) & 63) < 36 || ((p3 >> 16) & 63) > 42 ||
            (p3 & 0xffff) < 0x100 || (p3 & 0xffff) >= 0x300 ||
            !(p4 & 511) || (p4 & 511) > 256)
            return -3;
    }
    READ(dart_base + 0x200u, value);
    if (value & 1) return -3;
    READ(dart_base + 0x1000u, value);
    if (value) return -3;
    READ(dart_base + 0x1400u, value);
    if (value) return -3;
#undef READ
    return 0;
}
