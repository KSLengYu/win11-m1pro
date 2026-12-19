/* SPDX-License-Identifier: MIT */
#ifndef AGXW_G17_BUNDLE_H
#define AGXW_G17_BUNDLE_H
/*
 * Reader for the private "M5GFXR01" user-resource bundle (the 256x256 native
 * triangle used as the first J813 G17 render job) and the matching pixel
 * oracle. The bundle is local test input built from a captured native
 * workload: it is loaded at test time from a local path and is never
 * compiled in or committed. This code only validates and indexes it.
 *
 * Format (M5GFXR01 test capture bundle): 64-byte header
 * <8s8I3Q> = magic "M5GFXR01", version 1, header size 64, page size 0x4000,
 * page count, width 256, height 256, stride 1024, 3, pixel VA, FNV-1a-64 of
 * the body, 0; then per page <QII> (VA, flags 1 = read-only / 3 = read-write,
 * 0x4000) followed by the 16 KiB page.
 */
#include <stddef.h>
#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

#define AGXW_G17_BUNDLE_PAGE 0x4000u
#define AGXW_G17_BUNDLE_HEADER 64u
#define AGXW_G17_BUNDLE_RECORD (16u + AGXW_G17_BUNDLE_PAGE)
#define AGXW_G17_BUNDLE_MIN_PAGES 16u
#define AGXW_G17_BUNDLE_MAX_PAGES 384u
#define AGXW_G17_TRIANGLE_PIXELS UINT64_C(0x10000058000)
#define AGXW_G17_TRIANGLE_WIDTH 256u
#define AGXW_G17_TRIANGLE_HEIGHT 256u
#define AGXW_G17_TRIANGLE_BYTES (256u * 256u * 4u)
#define AGXW_G17_BUNDLE_RO 1u
#define AGXW_G17_BUNDLE_RW 3u

enum agxw_g17_bundle_result {
    AGXW_G17_BUNDLE_OK = 0,
    AGXW_G17_BUNDLE_ERR_SIZE = -1,
    AGXW_G17_BUNDLE_ERR_HEADER = -2,
    AGXW_G17_BUNDLE_ERR_CHECKSUM = -3,
    AGXW_G17_BUNDLE_ERR_PAGE = -4,
    AGXW_G17_BUNDLE_ERR_ORDER = -5,
    AGXW_G17_BUNDLE_ERR_OUTPUT = -6
};

struct agxw_g17_bundle {
    const uint8_t *data;
    size_t size;
    uint32_t page_count;
    uint32_t read_only;
    uint32_t read_write;
    uint32_t output_pages;
    uint64_t pixel_va;
    uint64_t fnv;
};

/* Validate the whole bundle (header, checksum, every page record, address
 * windows, ascending unique VAs, 16 untouched 0xa5 output pages). On
 * success `bundle` indexes `data`, which must outlive it. */
int agxw_g17_bundle_parse(const uint8_t *data, size_t size, struct agxw_g17_bundle *bundle);

/* Page `index` (0 <= index < page_count): VA, flags and the 16 KiB data. */
int agxw_g17_bundle_page(const struct agxw_g17_bundle *bundle, uint32_t index, uint64_t *va,
                         uint32_t *flags, const uint8_t **page);

uint64_t agxw_g17_fnv1a64(const uint8_t *data, size_t size);

struct agxw_g17_triangle_check {
    uint32_t foreground;
    uint32_t background;
    uint32_t unexpected;
    uint32_t wrong;
    uint32_t passed;
};

/* The Linux m5-drm-render.c oracle for the native fragment program:
 * foreground (64,128,191)+-1, background (16,16,16)+-1, alpha >= 254, plus
 * the inside/outside edge predicates; pass = 18432 / 47104 / 0 / 0.
 * `rgba` is 256*256*4 bytes, row-major. */
void agxw_g17_triangle_check(const uint8_t *rgba, struct agxw_g17_triangle_check *check);

#if defined(__cplusplus)
}
#endif
#endif
