/* SPDX-License-Identifier: MIT */
/* Original C. Format and oracle follow the M5GFXR01 capture bundle format. */
#include "agxw_agx3_bundle.h"
#include <string.h>

static const uint64_t window_start[2] = {UINT64_C(0x1000000000), UINT64_C(0x10000000000)};
#define WINDOW_SIZE UINT64_C(0x400000)

static uint32_t ld32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t ld64(const uint8_t *p)
{
    return (uint64_t)ld32(p) | (uint64_t)ld32(p + 4) << 32;
}

uint64_t agxw_g17_fnv1a64(const uint8_t *data, size_t size)
{
    uint64_t value = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < size; i++)
        value = (value ^ data[i]) * UINT64_C(0x100000001b3);
    return value;
}

static int in_window(uint64_t va)
{
    for (int i = 0; i < 2; i++)
        if (va >= window_start[i] && va < window_start[i] + WINDOW_SIZE)
            return 1;
    return 0;
}

int agxw_g17_bundle_parse(const uint8_t *data, size_t size, struct agxw_g17_bundle *b)
{
    uint32_t count;
    uint64_t previous = 0;

    if (b == NULL)
        return AGXW_G17_BUNDLE_ERR_SIZE;
    memset(b, 0, sizeof(*b));
    if (data == NULL || size < AGXW_G17_BUNDLE_HEADER)
        return AGXW_G17_BUNDLE_ERR_SIZE;
    /* <8s8I3Q>: magic @0; u32 version @8, header @12, page @16, count @20,
     * width @24, height @28, stride @32, 3 @36; u64 pixels @40, fnv @48, 0 @56. */
    count = ld32(data + 20);
    if (memcmp(data, "M5GFXR01", 8) != 0 || ld32(data + 8) != 1u ||
        ld32(data + 12) != AGXW_G17_BUNDLE_HEADER || ld32(data + 16) != AGXW_G17_BUNDLE_PAGE ||
        ld32(data + 24) != AGXW_G17_TRIANGLE_WIDTH || ld32(data + 28) != AGXW_G17_TRIANGLE_HEIGHT ||
        ld32(data + 32) != 1024u || ld32(data + 36) != 3u ||
        ld64(data + 40) != AGXW_G17_TRIANGLE_PIXELS || ld64(data + 56) != 0u ||
        count < AGXW_G17_BUNDLE_MIN_PAGES || count > AGXW_G17_BUNDLE_MAX_PAGES)
        return AGXW_G17_BUNDLE_ERR_HEADER;
    if (size != AGXW_G17_BUNDLE_HEADER + (size_t)count * AGXW_G17_BUNDLE_RECORD)
        return AGXW_G17_BUNDLE_ERR_SIZE;
    if (agxw_g17_fnv1a64(data + AGXW_G17_BUNDLE_HEADER, size - AGXW_G17_BUNDLE_HEADER) !=
        ld64(data + 48))
        return AGXW_G17_BUNDLE_ERR_CHECKSUM;
    for (uint32_t i = 0; i < count; i++)
    {
        const uint8_t *r = data + AGXW_G17_BUNDLE_HEADER + (size_t)i * AGXW_G17_BUNDLE_RECORD;
        uint64_t va = ld64(r);
        uint32_t flags = ld32(r + 8);
        if ((va & (AGXW_G17_BUNDLE_PAGE - 1u)) != 0u || !in_window(va) ||
            (flags != AGXW_G17_BUNDLE_RO && flags != AGXW_G17_BUNDLE_RW) ||
            ld32(r + 12) != AGXW_G17_BUNDLE_PAGE)
            return AGXW_G17_BUNDLE_ERR_PAGE;
        if (i && va <= previous)
            return AGXW_G17_BUNDLE_ERR_ORDER;
        previous = va;
        if (va >= AGXW_G17_TRIANGLE_PIXELS && va < AGXW_G17_TRIANGLE_PIXELS + AGXW_G17_TRIANGLE_BYTES)
        {
            if (flags != AGXW_G17_BUNDLE_RW)
                return AGXW_G17_BUNDLE_ERR_OUTPUT;
            for (uint32_t j = 0; j < AGXW_G17_BUNDLE_PAGE; j++)
                if (r[16 + j] != 0xa5u)
                    return AGXW_G17_BUNDLE_ERR_OUTPUT;
            b->output_pages++;
        }
        if (flags == AGXW_G17_BUNDLE_RO)
            b->read_only++;
        else
            b->read_write++;
    }
    if (b->output_pages != AGXW_G17_TRIANGLE_BYTES / AGXW_G17_BUNDLE_PAGE)
    {
        memset(b, 0, sizeof(*b));
        return AGXW_G17_BUNDLE_ERR_OUTPUT;
    }
    b->data = data;
    b->size = size;
    b->page_count = count;
    b->pixel_va = AGXW_G17_TRIANGLE_PIXELS;
    b->fnv = ld64(data + 48);
    return AGXW_G17_BUNDLE_OK;
}

int agxw_g17_bundle_page(const struct agxw_g17_bundle *b, uint32_t index, uint64_t *va,
                         uint32_t *flags, const uint8_t **page)
{
    const uint8_t *r;
    if (b == NULL || b->data == NULL || index >= b->page_count)
        return AGXW_G17_BUNDLE_ERR_PAGE;
    r = b->data + AGXW_G17_BUNDLE_HEADER + (size_t)index * AGXW_G17_BUNDLE_RECORD;
    if (va)
        *va = ld64(r);
    if (flags)
        *flags = ld32(r + 8);
    if (page)
        *page = r + 16;
    return AGXW_G17_BUNDLE_OK;
}

static int near(int value, int expected)
{
    return value - expected <= 1 && expected - value <= 1;
}

void agxw_g17_triangle_check(const uint8_t *rgba, struct agxw_g17_triangle_check *c)
{
    memset(c, 0, sizeof(*c));
    for (uint32_t index = 0; index < AGXW_G17_TRIANGLE_WIDTH * AGXW_G17_TRIANGLE_HEIGHT; index++)
    {
        const uint8_t *p = rgba + (size_t)index * 4u;
        int fg = near(p[0], 64) && near(p[1], 128) && near(p[2], 191) && p[3] >= 254;
        int bg = near(p[0], 16) && near(p[1], 16) && near(p[2], 16) && p[3] >= 254;
        int x = (int)(index % 256u) * 2 + 1, y = (int)(index / 256u) * 2 + 1;
        int inside = y > 68 && y < 444 && 2 * x + y > 584 && 2 * x - y < 440;
        int outside = y < 60 || y > 452 || 2 * x + y < 568 || 2 * x - y > 456;
        c->foreground += (uint32_t)fg;
        c->background += (uint32_t)bg;
        c->unexpected += (uint32_t)(!fg && !bg);
        c->wrong += (uint32_t)((inside && !fg) || (outside && !bg));
    }
    c->passed = c->foreground == 18432u && c->background == 47104u && !c->unexpected && !c->wrong;
}
