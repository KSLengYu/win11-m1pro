/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_vp9_host_tests.c - Host unit tests for VP9 bitstream, DPB, adaptation, and Rev4 packer.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "avd_vp9_bitstream.h"
#include "avd_vp9_dpb.h"
#include "avd_vp9_pack.h"

static uint32_t g_checks = 0u;

#define CHECK(cond) do {                                                \
    g_checks++;                                                         \
    if (!(cond)) {                                                      \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1);                                                        \
    }                                                                   \
} while (0)

struct bitw {
    uint8_t  buf[256];
    uint32_t bit_pos;
};

static void bw_put(struct bitw *bw, uint32_t val, uint32_t n)
{
    for (int i = (int)n - 1; i >= 0; --i) {
        uint32_t b = (val >> i) & 1u;
        uint32_t byte_idx = bw->bit_pos >> 3;
        uint32_t shift = 7u - (bw->bit_pos & 7u);
        assert(byte_idx < sizeof(bw->buf));
        bw->buf[byte_idx] |= (uint8_t)(b << shift);
        bw->bit_pos++;
    }
}

static void bw_align(struct bitw *bw)
{
    while ((bw->bit_pos & 7u) != 0u)
        bw_put(bw, 0u, 1u);
}

static void test_struct_sizes(void)
{
    CHECK(sizeof(struct avd_vp9_probs) == 1905u);
    CHECK(sizeof(struct avd_vp9_frame_symbol_counts) == 12252u);
}

static void test_tiling(void)
{
    static const struct {
        uint32_t w, h;
        uint8_t  rows_log2, cols_log2;
        int      expect;
    } cases[] = {
        { 1920, 1080, 0, 0, AVD_VP9_OK },
        { 1920, 1080, 1, 0, AVD_VP9_OK },
        { 1920, 1080, 2, 0, AVD_VP9_OK },
        { 1920, 1080, 3, 0, AVD_VP9_ERR_INVAL },
        { 4096, 1080, 26, 6, AVD_VP9_ERR_INVAL },
        { 4096, 1080, 31, 1, AVD_VP9_ERR_INVAL },
        { 1920, 1080, 255, 0, AVD_VP9_ERR_INVAL },
        { 1920, 1080, 0, 2, AVD_VP9_OK },
        { 1920, 1080, 0, 3, AVD_VP9_ERR_INVAL },
        { 4096, 1080, 2, 4, AVD_VP9_OK },
        { 4096, 1080, 0, 5, AVD_VP9_ERR_INVAL },
        { 4096, 1080, 0, 6, AVD_VP9_ERR_INVAL },
        { 64, 1080, 0, 1, AVD_VP9_ERR_INVAL },
        { 8192, 1080, 0, 0, AVD_VP9_ERR_INVAL },
        { 8192, 1080, 0, 1, AVD_VP9_OK },
        { 8192, 1080, 0, 4, AVD_VP9_OK },
        { 8192, 1080, 0, 5, AVD_VP9_ERR_INVAL },
        { 65536, 1080, 0, 4, AVD_VP9_OK },
        { 65536, 1080, 0, 8, AVD_VP9_ERR_INVAL },
        { 1920, 64, 1, 0, AVD_VP9_ERR_INVAL },
        { 1920, 64, 2, 0, AVD_VP9_ERR_INVAL },
        { 1920, 128, 1, 0, AVD_VP9_OK },
        { 1920, 128, 2, 0, AVD_VP9_ERR_INVAL },
        { 1920, 192, 2, 0, AVD_VP9_ERR_INVAL },
        { 1920, 256, 2, 0, AVD_VP9_OK },
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        struct avd_vp9_frame_hdr hdr;
        memset(&hdr, 0, sizeof(hdr));
        hdr.width = cases[i].w;
        hdr.height = cases[i].h;
        hdr.tile_rows_log2 = cases[i].rows_log2;
        hdr.tile_cols_log2 = cases[i].cols_log2;
        CHECK(avd_vp9_check_tiling(&hdr) == cases[i].expect);
    }
}

static void test_next_tile(void)
{
    static const uint8_t two_tiles[] = { 0xaa, 0xbb, 0x00, 0x00, 0x00, 0x03, 1, 2, 3, 4, 5 };
    static const uint8_t long_tile[] = { 0xaa, 0xbb, 0x00, 0x00, 0x00, 0x06, 1, 2, 3, 4, 5 };
    static const uint8_t huge_tile[] = { 0xaa, 0xbb, 0xff, 0xff, 0xff, 0xff, 1, 2, 3, 4, 5 };
    static const uint8_t no_last[]   = { 0xaa, 0xbb, 0x00, 0x00, 0x00, 0x05, 1, 2, 3, 4, 5 };
    static const uint8_t empty[]     = { 0xaa, 0xbb, 0x00, 0x00, 0x00, 0x00, 1, 2, 3, 4, 5 };

    uint32_t off = 2u, sz = 0u;
    CHECK(avd_vp9_next_tile(two_tiles, 11u, true, &off, &sz) == AVD_VP9_OK);
    CHECK(off == 2u && sz == 9u);

    off = 2u;
    CHECK(avd_vp9_next_tile(two_tiles, 11u, false, &off, &sz) == AVD_VP9_OK);
    CHECK(off == 6u && sz == 3u);
    off += sz;
    CHECK(avd_vp9_next_tile(two_tiles, 11u, true, &off, &sz) == AVD_VP9_OK);
    CHECK(off == 9u && sz == 2u);

    off = 12u; CHECK(avd_vp9_next_tile(two_tiles, 11u, true, &off, &sz) == AVD_VP9_ERR_INVAL);
    off = 11u; CHECK(avd_vp9_next_tile(two_tiles, 11u, true, &off, &sz) == AVD_VP9_ERR_INVAL);
    off = 2u;  CHECK(avd_vp9_next_tile(two_tiles, 5u, false, &off, &sz) == AVD_VP9_ERR_INVAL);
    off = 2u;  CHECK(avd_vp9_next_tile(two_tiles, 2u, false, &off, &sz) == AVD_VP9_ERR_INVAL);
    off = 2u;  CHECK(avd_vp9_next_tile(long_tile, 11u, false, &off, &sz) == AVD_VP9_ERR_INVAL);
    off = 2u;  CHECK(avd_vp9_next_tile(huge_tile, 11u, false, &off, &sz) == AVD_VP9_ERR_INVAL);
    off = 2u;  CHECK(avd_vp9_next_tile(empty, 11u, false, &off, &sz) == AVD_VP9_ERR_INVAL);
    off = 2u;  CHECK(avd_vp9_next_tile(NULL, 11u, true, &off, &sz) == AVD_VP9_ERR_INVAL);

    off = 2u;
    CHECK(avd_vp9_next_tile(no_last, 11u, false, &off, &sz) == AVD_VP9_OK);
    off += sz;
    CHECK(avd_vp9_next_tile(no_last, 11u, true, &off, &sz) == AVD_VP9_ERR_INVAL);
}

static void test_seg_map_and_ref_scale(void)
{
    static const uint32_t sizes[][2] = {
        { 64, 64 }, { 1080, 1920 }, { 1344, 2112 }, { 1440, 2560 },
        { 2560, 1440 }, { 4096, 2176 },
    };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        uint32_t w = sizes[i][0], h = sizes[i][1];
        uint32_t blocks = ((w + 7u) / 8u) * ((h + 7u) / 8u);
        uint32_t min_bytes = (blocks * 3u + 7u) / 8u;
        CHECK(avd_vp9_seg_map_size(w, h) >= min_bytes);
    }
    CHECK(avd_vp9_seg_map_size(1440u, 2560u) == 23u * 40u * 24u);

    CHECK(!avd_vp9_ref_scale_valid(0, 1080, 1920, 1080));
    CHECK(!avd_vp9_ref_scale_valid(1920, 0, 1920, 1080));
    CHECK(!avd_vp9_ref_scale_valid(1920, 1080, 0, 1080));
    CHECK(avd_vp9_ref_scale_valid(1920, 1080, 1920, 1080));
    CHECK(avd_vp9_ref_scale_valid(1920, 1080, 960, 540));
    CHECK(avd_vp9_ref_scale_valid(64, 64, 1024, 1024));
    CHECK(!avd_vp9_ref_scale_valid(1920, 1080, 959, 540));
    CHECK(!avd_vp9_ref_scale_valid(1920, 1080, 960, 539));
    CHECK(!avd_vp9_ref_scale_valid(1920, 1080, 480, 270));
    CHECK(!avd_vp9_ref_scale_valid(64, 64, 1025, 1024));
    CHECK(!avd_vp9_ref_scale_valid(64, 64, 1024, 1025));
}

static void test_ivf_and_superframe(void)
{
    uint8_t ivf[32 + 12 + 4];
    memset(ivf, 0, sizeof(ivf));
    memcpy(ivf, "DKIF", 4);
    ivf[6] = 32;
    memcpy(ivf + 8, "VP90", 4);
    ivf[12] = 0x00; ivf[13] = 0x05; /* 1280 */
    ivf[14] = 0xd0; ivf[15] = 0x02; /* 720 */
    ivf[16] = 30; ivf[20] = 1; ivf[24] = 1;
    ivf[32] = 4;
    ivf[36] = 7; /* pts=7 */
    ivf[44] = 0x82; ivf[45] = 0x49; ivf[46] = 0x83; ivf[47] = 0x42;

    struct avd_vp9_ivf_header ih;
    CHECK(avd_vp9_ivf_parse_header(ivf, sizeof(ivf), &ih) == AVD_VP9_OK);
    CHECK(ih.width == 1280u && ih.height == 720u && ih.rate == 30u && ih.scale == 1u);

    size_t pos = 32u;
    const uint8_t *pkt = NULL;
    uint32_t sz = 0u;
    uint64_t pts = 0u;
    CHECK(avd_vp9_ivf_next_frame(ivf, sizeof(ivf), &pos, &pkt, &sz, &pts) == 1);
    CHECK(sz == 4u && pts == 7u && pkt[0] == 0x82u);
    CHECK(avd_vp9_ivf_next_frame(ivf, sizeof(ivf), &pos, &pkt, &sz, &pts) == 0);

    /* Reject non-VP90 codec tag */
    ivf[8] = 'A'; ivf[9] = 'V'; ivf[10] = '0'; ivf[11] = '1';
    CHECK(avd_vp9_ivf_parse_header(ivf, sizeof(ivf), &ih) == AVD_VP9_ERR_UNSUP);

    /* Superframe: 2 frames (len=5 and len=3), 1-byte lengths -> marker = 0xc0 | (0<<3) | 1 = 0xc1 */
    uint8_t sf[] = { 1, 2, 3, 4, 5, 6, 7, 8, 0xc1, 5, 3, 0xc1 };
    struct avd_vp9_superframe_entry ent[8];
    uint32_t cnt = 0u;
    CHECK(avd_vp9_split_superframe(sf, sizeof(sf), ent, 8u, &cnt) == AVD_VP9_OK);
    CHECK(cnt == 2u);
    CHECK(ent[0].offset == 0u && ent[0].size == 5u);
    CHECK(ent[1].offset == 5u && ent[1].size == 3u);

    /* Invalid superframe sizes must fail */
    uint8_t bad_sf[] = { 1, 2, 3, 4, 0xc1, 10, 10, 0xc1 };
    CHECK(avd_vp9_split_superframe(bad_sf, sizeof(bad_sf), ent, 8u, &cnt) == AVD_VP9_ERR_INVAL);

    /* Non-superframe returns whole packet */
    uint8_t plain[] = { 0x82, 0x49, 0x83, 0x42, 0x00 };
    CHECK(avd_vp9_split_superframe(plain, sizeof(plain), ent, 8u, &cnt) == AVD_VP9_OK);
    CHECK(cnt == 1u && ent[0].offset == 0u && ent[0].size == sizeof(plain));
}

static void test_header_parsing_and_profile_reject(void)
{
    struct avd_vp9_parser_state st;
    avd_vp9_parser_reset(&st);

    /* Build a minimal valid Profile 0 keyframe (128x128, 1 tile, compressed_hdr=0, 1-byte tile) */
    struct bitw bw;
    memset(&bw, 0, sizeof(bw));
    bw_put(&bw, 2u, 2u);            /* frame_marker */
    bw_put(&bw, 0u, 2u);            /* profile = 0 */
    bw_put(&bw, 0u, 1u);            /* show_existing_frame = 0 */
    bw_put(&bw, 0u, 1u);            /* keyframe (0) */
    bw_put(&bw, 1u, 1u);            /* show_frame = 1 */
    bw_put(&bw, 0u, 1u);            /* error_resilient = 0 */
    bw_put(&bw, 0x498342u, 24u);    /* sync code */
    bw_put(&bw, 2u, 3u);            /* color_space = BT709 */
    bw_put(&bw, 0u, 1u);            /* color_range = limited */
    bw_put(&bw, 127u, 16u);         /* width - 1 */
    bw_put(&bw, 127u, 16u);         /* height - 1 */
    bw_put(&bw, 0u, 1u);            /* render_and_frame_size_different */
    bw_put(&bw, 1u, 1u);            /* refresh_frame_context */
    bw_put(&bw, 0u, 1u);            /* frame_parallel_decoding_mode */
    bw_put(&bw, 2u, 2u);            /* frame_context_idx (forced to 0 on KF) */
    bw_put(&bw, 10u, 6u);           /* lf.level */
    bw_put(&bw, 2u, 3u);            /* lf.sharpness */
    bw_put(&bw, 1u, 1u);            /* lf_delta.enabled */
    bw_put(&bw, 1u, 1u);            /* lf_delta.update */
    bw_put(&bw, 1u, 1u); bw_put(&bw, 3u, 6u); bw_put(&bw, 1u, 1u); /* ref[0] = -3 */
    bw_put(&bw, 0u, 1u); /* ref[1] */
    bw_put(&bw, 0u, 1u); /* ref[2] */
    bw_put(&bw, 0u, 1u); /* ref[3] */
    bw_put(&bw, 1u, 1u); bw_put(&bw, 2u, 6u); bw_put(&bw, 1u, 1u); /* mode[0] = -2 */
    bw_put(&bw, 0u, 1u); /* mode[1] */
    bw_put(&bw, 100u, 8u);          /* base_q_idx */
    bw_put(&bw, 1u, 1u); bw_put(&bw, 5u, 4u); bw_put(&bw, 1u, 1u); /* delta_q_y_dc = -5 */
    bw_put(&bw, 0u, 1u);            /* uv_dc */
    bw_put(&bw, 0u, 1u);            /* uv_ac */
    bw_put(&bw, 0u, 1u);            /* seg.enabled */
    bw_put(&bw, 0u, 1u);            /* tile_cols_log2 = 0 (min=max=0 for 128) */
    bw_put(&bw, 0u, 1u);            /* tile_rows_log2 = 0 */
    bw_put(&bw, 0u, 16u);           /* compressed_header_size = 0 */
    bw_align(&bw);
    uint32_t hdr_bytes = bw.bit_pos >> 3;
    bw.buf[hdr_bytes] = 0x55u;      /* 1-byte tile payload */

    struct avd_vp9_frame_hdr hdr;
    CHECK(avd_vp9_parse_uncompressed_header(&st, bw.buf, hdr_bytes + 1u, &hdr) == AVD_VP9_OK);
    CHECK(hdr.profile == 0u && hdr.width == 128u && hdr.height == 128u);
    CHECK(hdr.refresh_frame_flags == 0xffu);
    CHECK(hdr.frame_context_idx == 0u);
    CHECK(hdr.lf.level == 10u && hdr.lf.sharpness == 2u);
    CHECK(hdr.lf.ref_deltas[0] == -3 && hdr.lf.mode_deltas[0] == -2);
    CHECK(hdr.quant.base_q_idx == 100u && hdr.quant.delta_q_y_dc == -5);
    CHECK(hdr.num_tiles == 1u && hdr.tiles[0].offset == hdr_bytes && hdr.tiles[0].size == 1u);

    /* Parser state must NOT be mutated until commit */
    CHECK(st.lf_ref_deltas[0] == 1 && !st.ref_info[0].valid);
    avd_vp9_parser_commit_frame(&st, &hdr);
    CHECK(st.lf_ref_deltas[0] == -3 && st.ref_info[0].valid && st.ref_info[0].width == 128u);

    /* show_existing_frame = 1, idx = 3 */
    memset(&bw, 0, sizeof(bw));
    bw_put(&bw, 2u, 2u); bw_put(&bw, 0u, 2u); bw_put(&bw, 1u, 1u); bw_put(&bw, 3u, 3u);
    CHECK(avd_vp9_parse_uncompressed_header(&st, bw.buf, 1u, &hdr) == AVD_VP9_OK);
    CHECK(hdr.show_existing_frame && hdr.frame_to_show_map_idx == 3u);

    /* Inter frame literal_to_filter[0] == EIGHTTAP_SMOOTH (1) */
    memset(&bw, 0, sizeof(bw));
    bw_put(&bw, 2u, 2u);            /* marker */
    bw_put(&bw, 0u, 2u);            /* profile 0 */
    bw_put(&bw, 0u, 1u);            /* show_existing = 0 */
    bw_put(&bw, 1u, 1u);            /* inter */
    bw_put(&bw, 1u, 1u);            /* show_frame = 1 */
    bw_put(&bw, 1u, 1u);            /* error_resilient = 1 */
    bw_put(&bw, 0x01u, 8u);         /* refresh_frame_flags */
    bw_put(&bw, 0u, 3u); bw_put(&bw, 1u, 1u); /* ref0=0, sign_bias=1 (must stay set!) */
    bw_put(&bw, 1u, 3u); bw_put(&bw, 0u, 1u); /* ref1=1, sign_bias=0 */
    bw_put(&bw, 2u, 3u); bw_put(&bw, 1u, 1u); /* ref2=2, sign_bias=1 */
    bw_put(&bw, 1u, 1u);            /* found size from ref0 (128x128) */
    bw_put(&bw, 0u, 1u);            /* render_size same */
    bw_put(&bw, 0u, 1u);            /* high_prec_mv */
    bw_put(&bw, 0u, 1u);            /* not switchable */
    bw_put(&bw, 0u, 2u);            /* literal 0 -> EIGHTTAP_SMOOTH (1) */
    bw_put(&bw, 0u, 2u);            /* frame_context_idx */
    bw_put(&bw, 0u, 6u); bw_put(&bw, 0u, 3u); bw_put(&bw, 0u, 1u); /* lf */
    bw_put(&bw, 50u, 8u); bw_put(&bw, 0u, 3u); /* quant */
    bw_put(&bw, 0u, 1u);            /* seg */
    bw_put(&bw, 0u, 1u); bw_put(&bw, 0u, 1u); /* tiles */
    bw_put(&bw, 0u, 16u);           /* compressed_hdr = 0 */
    bw_align(&bw);
    hdr_bytes = bw.bit_pos >> 3;
    bw.buf[hdr_bytes] = 0x77u;
    CHECK(avd_vp9_parse_uncompressed_header(&st, bw.buf, hdr_bytes + 1u, &hdr) == AVD_VP9_OK);
    CHECK(hdr.interpolation_filter == AVD_VP9_INTERP_EIGHTTAP_SMOOTH);
    CHECK((hdr.ref_frame_sign_bias & AVD_VP9_SIGN_BIAS_LAST) != 0u);
    CHECK((hdr.ref_frame_sign_bias & AVD_VP9_SIGN_BIAS_ALT) != 0u);
    CHECK(hdr.allow_comp_inter);

    /* Profile 1 (4:2:2/4:4:4) must be rejected */
    memset(&bw, 0, sizeof(bw));
    bw_put(&bw, 2u, 2u); bw_put(&bw, 1u, 1u); bw_put(&bw, 0u, 1u); /* profile 1: low=1, high=0 */
    CHECK(avd_vp9_parse_uncompressed_header(&st, bw.buf, 4u, &hdr) == AVD_VP9_ERR_UNSUP);

    /* Profile 2 (10-bit 4:2:0) keyframe accepted; 12-bit rejected */
    memset(&bw, 0, sizeof(bw));
    bw_put(&bw, 2u, 2u);
    bw_put(&bw, 0u, 1u); bw_put(&bw, 1u, 1u); /* profile 2: low=0, high=1 */
    bw_put(&bw, 0u, 1u); /* show_existing_frame */
    bw_put(&bw, 0u, 1u); /* key_frame */
    bw_put(&bw, 1u, 1u); /* show_frame */
    bw_put(&bw, 0u, 1u); /* error_resilient */
    bw_put(&bw, 0x498342u, 24u); /* sync code */
    bw_put(&bw, 0u, 1u); /* ten_or_twelve = 0 (10-bit) */
    bw_put(&bw, 2u, 3u); /* BT.709 */
    bw_put(&bw, 0u, 1u); /* limited range */
    bw_put(&bw, 127u, 16u); bw_put(&bw, 127u, 16u); /* 128x128 */
    bw_put(&bw, 0u, 1u); /* render_and_frame_size_different */
    bw_put(&bw, 0u, 1u); /* refresh_ctx */
    bw_put(&bw, 0u, 1u); /* parallel */
    bw_put(&bw, 0u, 2u); /* frame_context_idx */
    bw_put(&bw, 0u, 6u); bw_put(&bw, 0u, 3u); bw_put(&bw, 0u, 1u); /* lf */
    bw_put(&bw, 64u, 8u); bw_put(&bw, 0u, 1u); bw_put(&bw, 0u, 1u); bw_put(&bw, 0u, 1u); /* quant */
    bw_put(&bw, 0u, 1u); /* seg disabled */
    bw_put(&bw, 0u, 1u); bw_put(&bw, 0u, 1u); /* tiles */
    bw_put(&bw, 1u, 16u); /* header_size_in_bytes */
    while (bw.bit_pos & 7u) bw_put(&bw, 0u, 1u);
    hdr_bytes = bw.bit_pos >> 3;
    bw.buf[hdr_bytes] = 0x77u;
    CHECK(avd_vp9_parse_uncompressed_header(&st, bw.buf, hdr_bytes + 1u, &hdr) == AVD_VP9_OK);
    CHECK(hdr.profile == 2u && hdr.bit_depth == 10u && hdr.width == 128u && hdr.height == 128u);

    /* Profile 2 12-bit (ten_or_twelve=1) must be rejected */
    memset(&bw, 0, sizeof(bw));
    bw_put(&bw, 2u, 2u);
    bw_put(&bw, 0u, 1u); bw_put(&bw, 1u, 1u); /* profile 2 */
    bw_put(&bw, 0u, 1u); bw_put(&bw, 0u, 1u); bw_put(&bw, 1u, 1u); bw_put(&bw, 0u, 1u);
    bw_put(&bw, 0x498342u, 24u);
    bw_put(&bw, 1u, 1u); /* ten_or_twelve = 1 (12-bit) */
    CHECK(avd_vp9_parse_uncompressed_header(&st, bw.buf, 16u, &hdr) == AVD_VP9_ERR_UNSUP);
}

static void test_dpb_and_no_aliasing(void)
{
    struct avd_vp9_dpb dpb;
    avd_vp9_dpb_init(&dpb);

    struct avd_vp9_frame_hdr hdr;
    struct avd_vp9_comp comp;
    memset(&hdr, 0, sizeof(hdr));
    memset(&comp, 0, sizeof(comp));
    hdr.width = 1280u;
    hdr.height = 720u;
    hdr.flags = AVD_VP9_FRAME_FLAG_KEY_FRAME;
    hdr.refresh_frame_flags = 0xffu;

    int s0 = avd_vp9_dpb_alloc_slot(&dpb);
    CHECK(s0 == 0);
    avd_vp9_dpb_commit(&dpb, s0, &hdr, &comp, 100, 33);
    for (uint8_t i = 0; i < 8u; ++i)
        CHECK(avd_vp9_dpb_get_ref_slot(&dpb, i) == 0);

    /* Next slot must never alias slot 0 */
    int s1 = avd_vp9_dpb_alloc_slot(&dpb);
    CHECK(s1 != 0 && s1 >= 0);
    hdr.flags = 0u;
    hdr.refresh_frame_flags = 0x01u; /* update only slot 0 */
    avd_vp9_dpb_commit(&dpb, s1, &hdr, &comp, 200, 33);
    CHECK(avd_vp9_dpb_get_ref_slot(&dpb, 0u) == s1);
    CHECK(avd_vp9_dpb_get_ref_slot(&dpb, 1u) == s0);

    dpb.slots[0].comp_iova = 0x12340000ULL;
    avd_vp9_dpb_reset(&dpb);
    CHECK(dpb.slots[0].comp_iova == 0x12340000ULL);
    CHECK(avd_vp9_dpb_get_ref_slot(&dpb, 0u) == -1);
}

static void test_prob_adaptation_and_pack(void)
{
    struct avd_vp9_frame_context fctx[4];
    for (int i = 0; i < 4; ++i)
        fctx[i] = avd_vp9_default_probs;

    struct avd_vp9_frame_hdr hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.width = 1280u;
    hdr.height = 720u;
    hdr.profile = 0u;
    hdr.bit_depth = 8u;
    hdr.flags = AVD_VP9_FRAME_FLAG_REFRESH_FRAME_CTX | AVD_VP9_FRAME_FLAG_SHOW_FRAME;
    hdr.frame_context_idx = 1u;
    hdr.tx_mode = AVD_VP9_TX_MODE_SELECT;
    hdr.interpolation_filter = AVD_VP9_INTERP_SWITCHABLE;
    hdr.reference_mode = AVD_VP9_REF_MODE_SELECT;
    hdr.quant.base_q_idx = 128u;
    hdr.quant.delta_q_y_dc = -7;
    hdr.quant.delta_q_uv_dc = -3;
    hdr.quant.delta_q_uv_ac = 4;
    hdr.lf.flags = AVD_VP9_LF_FLAG_DELTA_ENABLED;
    hdr.lf.level = 16u;
    hdr.lf.sharpness = 3u;
    hdr.lf.ref_deltas[0] = 1;
    hdr.lf.ref_deltas[2] = -1;
    hdr.lf.mode_deltas[0] = -2;
    hdr.num_tiles = 2u;
    hdr.tile_cols_log2 = 1u;
    hdr.tile_rows_log2 = 0u;
    hdr.tiles[0].offset = 64u; hdr.tiles[0].size = 100u;
    hdr.tiles[1].offset = 168u; hdr.tiles[1].size = 200u;

    struct avd_vp9_frame_symbol_counts *cnts = calloc(1, sizeof(*cnts));
    CHECK(cnts != NULL);
    cnts->tx16p[0][0] = 100u;
    cnts->tx16p[0][1] = 0u;
    cnts->tx16p[0][2] = 0u;
    cnts->eob_0[0] = 50u;
    cnts->ref_cnt[0] = 40u;
    cnts->ref_cnt[3] = 25u;

    struct avd_vp9_frame_context work = fctx[1];
    uint8_t orig_tx16 = fctx[1].tx16[0][0];
    uint8_t orig_c0 = fctx[1].coef[0][0][0][0][0][0];
    avd_vp9_update_probs(fctx, &hdr, &work, cnts, true, false);
    CHECK(fctx[1].tx16[0][0] != orig_tx16);
    CHECK(fctx[1].coef[0][0][0][0][0][0] != orig_c0);
    free(cnts);

    /* Pack intra-only probs DMA: partition & uv_mode must use kf tables */
    struct avd_vp9_probs dma_probs;
    hdr.flags |= AVD_VP9_FRAME_FLAG_KEY_FRAME;
    avd_vp9_fill_probs_dma(&dma_probs, &hdr, &fctx[1]);
    CHECK(memcmp(dma_probs.partition, avd_vp9_kf_partition_probs, sizeof(dma_probs.partition)) == 0);
    CHECK(memcmp(dma_probs.uv_mode, avd_vp9_kf_uv_mode_prob, sizeof(dma_probs.uv_mode)) == 0);

    /* Pack Rev4 instruction stream and verify negative delta bitmasks do not bleed */
    struct avd_vp9_pic_layout pl;
    avd_vp9_calc_pic_layout(1280u, 720u, &pl);
    struct avd_vp9_scratch_layout sl;
    avd_vp9_calc_scratch_layout(1280u, 720u, 8u, &sl);
    CHECK(sl.total_bytes >= 16384u && (sl.total_bytes & 16383u) == 0u);

    struct avd_vp9_last_info last;
    memset(&last, 0, sizeof(last));
    struct avd_vp9_pack_params pp;
    memset(&pp, 0, sizeof(pp));
    pp.hdr = &hdr;
    pp.last = &last;
    pp.quirks = AVD_VP9_QUIRK_LSR | AVD_VP9_QUIRK_NO_PIPE_STATE;
    pp.y_iova = 0x100000ULL;
    pp.uv_iova = 0x200000ULL;
    pp.y_stride = pl.y_stride;
    pp.comp_iova = 0x300000ULL;
    pp.comp = &pl.comp;
    pp.counts_iova = 0x400000ULL;
    pp.probs_iova = 0x404000ULL;
    pp.above_info_iova = 0x408000ULL;
    pp.seg_iova = 0x40c000ULL;
    pp.cur_color_iova = 0x410000ULL;
    pp.ip_above_iova = 0x420000ULL;
    pp.lf_above_iova = 0x424000ULL;
    pp.lf_left_iova = 0x428000ULL;
    pp.lf_left_info_iova = 0x42c000ULL;
    pp.az_left_iova = 0x430000ULL;
    pp.coded_iova = 0x500000ULL;

    uint32_t words[256];
    uint32_t wc = 0u, kicks = 0u;
    CHECK(avd_vp9_pack_picture(&pp, words, 256u, &wc, &kicks) == AVD_VP9_OK);
    CHECK(kicks == 2u);
    CHECK(words[0] == ((0x2bu << 24) | (1u << 9))); /* START_REV4 | FIFO_IDX(0) */
    CHECK(words[wc - 1u] == ((0x2bu << 24) | (1u << 10))); /* END | FIFO_IDX(0) */
    /* Verify Q and LF words have no upper bleed from negative deltas:
     * base_q=128<<15 | (-7&31)<<10 | (-3&31)<<5 | 4 */
    uint32_t expect_q = (128u << 15) | ((uint32_t)(-7 & 0x1f) << 10) | ((uint32_t)(-3 & 0x1f) << 5) | 4u;
    CHECK(words[26] == expect_q);
    uint32_t expect_lf0 = (3u << 28) | (1u << 21) | ((uint32_t)(-1 & 0x7f) << 7);
    CHECK(words[27] == expect_lf0);
    uint32_t expect_lf1 = (16u << 14) | ((uint32_t)(-2 & 0x7f) << 7);
    CHECK(words[28] == expect_lf1);
    /* Pack 10-bit Profile 2 layout & scratch check */
    struct avd_vp9_pic_layout pl10;
    avd_vp9_calc_pic_layout_bd(1280u, 720u, 10u, &pl10);
    CHECK(pl10.bit_depth == 10u && pl10.y_stride == 2560u);
    CHECK(pl10.uv_off == 2560u * 720u);
    CHECK(pl10.comp.offsets[0] == (1280u / 32u) * ((720u + 31u) / 32u) * (32u * 32u * 2u));

    struct avd_vp9_scratch_layout sl10;
    avd_vp9_calc_scratch_layout(1280u, 720u, 10u, &sl10);
    CHECK(sl10.total_bytes >= sl.total_bytes && (sl10.total_bytes & 16383u) == 0u);

    /* Pack Rev4 instruction stream for Profile 2 10-bit header word */
    struct avd_vp9_frame_hdr hdr10 = hdr;
    hdr10.profile = 2u;
    hdr10.bit_depth = 10u;
    pp.hdr = &hdr10;
    pp.y_stride = pl10.y_stride;
    pp.comp = &pl10.comp;
    uint32_t words10[256];
    uint32_t wc10 = 0u, kicks10 = 0u;
    CHECK(avd_vp9_pack_picture(&pp, words10, 256u, &wc10, &kicks10) == AVD_VP9_OK);
    CHECK(((words10[6] >> 19) & 0x1fu) == 2u); /* BIT_DEPTH_C(profile=2) */
    CHECK(((words10[6] >> 15) & 0xfu) == 2u);  /* BIT_DEPTH_L(10-8=2) */
}

int main(void)
{
    test_struct_sizes();
    test_tiling();
    test_next_tile();
    test_seg_map_and_ref_scale();
    test_ivf_and_superframe();
    test_header_parsing_and_profile_reject();
    test_dpb_and_no_aliasing();
    test_prob_adaptation_and_pack();
    printf("VP9_HOST_TESTS_PASS: %u checks\n", g_checks);
    return 0;
}
