/* SPDX-License-Identifier: MIT */
/*
 * Offline check of core/agxw_agx3_bundle.c.
 *  - synthetic bundles (generated here, no captured data): accept + every refusal
 *  - optional real inputs (local only, never committed): the private bundle and
 *    the Linux J813 hardware output RGBA for the oracle
 * usage: bundle-check [bundle.bin output.rgba]
 */
#include "agxw_agx3_bundle.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
static void check(int ok, const char *what)
{
    checks++;
    failures += !ok;
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
}
static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}
static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

/* 16 output pages + 4 other pages, ascending. */
static uint8_t *synthetic(size_t *size)
{
    const uint32_t count = 20;
    uint8_t *b;
    *size = AGXW_G17_BUNDLE_HEADER + (size_t)count * AGXW_G17_BUNDLE_RECORD;
    b = calloc(1, *size);
    memcpy(b, "M5GFXR01", 8);
    put32(b + 8, 1);
    put32(b + 12, 64);
    put32(b + 16, 0x4000);
    put32(b + 20, count);
    put32(b + 24, 256);
    put32(b + 28, 256);
    put32(b + 32, 1024);
    put32(b + 36, 3);
    put64(b + 40, AGXW_G17_TRIANGLE_PIXELS);
    for (uint32_t i = 0; i < count; i++)
    {
        uint8_t *r = b + 64 + (size_t)i * AGXW_G17_BUNDLE_RECORD;
        uint64_t va = i < 2 ? UINT64_C(0x1000000000) + i * 0x4000
                    : i < 18 ? AGXW_G17_TRIANGLE_PIXELS + (i - 2) * 0x4000
                             : UINT64_C(0x10000100000) + (i - 18) * 0x4000;
        put64(r, va);
        put32(r + 8, (i >= 2 && i < 18) || i == 19 ? 3 : 1);
        put32(r + 12, 0x4000);
        memset(r + 16, i >= 2 && i < 18 ? 0xa5 : (int)i, 0x4000);
    }
    put64(b + 48, agxw_g17_fnv1a64(b + 64, *size - 64));
    return b;
}
static void refit(uint8_t *b, size_t size)
{
    put64(b + 48, agxw_g17_fnv1a64(b + 64, size - 64));
}

static uint8_t *slurp(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    uint8_t *data;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    *size = (size_t)ftell(f);
    rewind(f);
    data = malloc(*size);
    if (fread(data, 1, *size, f) != *size)
    {
        fclose(f);
        free(data);
        return NULL;
    }
    fclose(f);
    return data;
}

int main(int argc, char **argv)
{
    struct agxw_g17_bundle b;
    size_t size;
    uint8_t *s = synthetic(&size), *t = malloc(size);
    uint64_t va;
    uint32_t flags;
    const uint8_t *page;

    check(agxw_g17_bundle_parse(s, size, &b) == 0 && b.page_count == 20 && b.output_pages == 16 &&
              b.read_write == 17 && b.read_only == 3,
          "synthetic bundle accepted with exact counts");
    check(agxw_g17_bundle_page(&b, 19, &va, &flags, &page) == 0 &&
              va == UINT64_C(0x10000104000) && flags == 3 && page[0] == 19,
          "page accessor returns VA, flags and data");
    check(agxw_g17_bundle_page(&b, 20, &va, &flags, &page) != 0, "page index bound");
#define REFUSE(edit, refit_it, expect, what)                                     \
    do                                                                           \
    {                                                                            \
        memcpy(t, s, size);                                                      \
        edit;                                                                    \
        if (refit_it)                                                            \
            refit(t, size);                                                      \
        check(agxw_g17_bundle_parse(t, size, &b) == (expect) && b.data == NULL, what); \
    } while (0)
    REFUSE(t[0] = 'X', 0, AGXW_G17_BUNDLE_ERR_HEADER, "wrong magic refused");
    REFUSE(put32(t + 8, 2), 0, AGXW_G17_BUNDLE_ERR_HEADER, "wrong version refused");
    REFUSE(put32(t + 24, 128), 0, AGXW_G17_BUNDLE_ERR_HEADER, "wrong width refused");
    REFUSE(put64(t + 40, 0), 0, AGXW_G17_BUNDLE_ERR_HEADER, "wrong pixel VA refused");
    REFUSE(put64(t + 56, 1), 0, AGXW_G17_BUNDLE_ERR_HEADER, "nonzero reserved refused");
    REFUSE(put32(t + 20, 19), 0, AGXW_G17_BUNDLE_ERR_SIZE, "count/size mismatch refused");
    REFUSE(t[64 + 16 + 5] ^= 1, 0, AGXW_G17_BUNDLE_ERR_CHECKSUM, "body change caught by FNV");
    REFUSE(put64(t + 64, UINT64_C(0x1000000001)), 1, AGXW_G17_BUNDLE_ERR_PAGE, "misaligned VA refused");
    REFUSE(put64(t + 64, UINT64_C(0x2000000000)), 1, AGXW_G17_BUNDLE_ERR_PAGE, "VA outside windows refused");
    REFUSE(put32(t + 64 + 8, 2), 1, AGXW_G17_BUNDLE_ERR_PAGE, "unknown permission refused");
    REFUSE(put64(t + 64 + AGXW_G17_BUNDLE_RECORD, UINT64_C(0x1000000000)), 1,
           AGXW_G17_BUNDLE_ERR_ORDER, "duplicate VA refused");
    REFUSE(t[64 + 2 * AGXW_G17_BUNDLE_RECORD + 16 + 7] = 0, 1, AGXW_G17_BUNDLE_ERR_OUTPUT,
           "touched output page refused");
    REFUSE(put32(t + 64 + 2 * AGXW_G17_BUNDLE_RECORD + 8, 1), 1, AGXW_G17_BUNDLE_ERR_OUTPUT,
           "read-only output page refused");

    {
        uint8_t *img = malloc(AGXW_G17_TRIANGLE_BYTES);
        struct agxw_g17_triangle_check c;
        for (size_t i = 0; i < AGXW_G17_TRIANGLE_BYTES; i += 4)
            img[i] = img[i + 1] = img[i + 2] = 16, img[i + 3] = 255;
        agxw_g17_triangle_check(img, &c);
        check(!c.passed && c.background == 65536 && c.wrong > 0, "background-only image fails the oracle");
        free(img);
    }

    if (argc == 3)
    {
        size_t bs, os;
        uint8_t *real = slurp(argv[1], &bs), *out = slurp(argv[2], &os);
        struct agxw_g17_triangle_check c;
        check(real && agxw_g17_bundle_parse(real, bs, &b) == 0 && b.page_count == 334 &&
                  b.output_pages == 16,
              "private native-triangle bundle accepted (334 pages)");
        printf("bundle: pages=%u ro=%u rw=%u fnv=%016llx\n", b.page_count, b.read_only,
               b.read_write, (unsigned long long)b.fnv);
        check(out && os == AGXW_G17_TRIANGLE_BYTES, "Linux J813 output RGBA present");
        if (out && os == AGXW_G17_TRIANGLE_BYTES)
        {
            agxw_g17_triangle_check(out, &c);
            printf("oracle: fg=%u bg=%u unexpected=%u wrong=%u\n", c.foreground, c.background,
                   c.unexpected, c.wrong);
            check(c.passed, "Linux J813 hardware output passes the C oracle (18432/47104/0/0)");
        }
        free(real);
        free(out);
    }
    printf("RESULT %s %d\n", failures ? "FAIL" : "PASS", checks);
    free(s);
    free(t);
    return failures != 0;
}
