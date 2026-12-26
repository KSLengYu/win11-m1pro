/* SPDX-License-Identifier: MIT */
#include "../AppleDcpAvAudioCore.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(int cond, const char *msg)
{
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        exit(1);
    }
}

struct buf_w {
    uint8_t data[2048];
    size_t pos;
};

static void w_align4(struct buf_w *w)
{
    while ((w->pos & 3u) != 0u) {
        w->data[w->pos++] = 0u;
    }
}

static void w_u32(struct buf_w *w, uint32_t v)
{
    w->data[w->pos++] = (uint8_t)(v & 0xFFu);
    w->data[w->pos++] = (uint8_t)((v >> 8) & 0xFFu);
    w->data[w->pos++] = (uint8_t)((v >> 16) & 0xFFu);
    w->data[w->pos++] = (uint8_t)((v >> 24) & 0xFFu);
}

static void w_u64(struct buf_w *w, uint64_t v)
{
    w_u32(w, (uint32_t)(v & 0xFFFFFFFFu));
    w_u32(w, (uint32_t)(v >> 32));
}

static void w_tag(struct buf_w *w, uint8_t type, uint32_t size)
{
    w_align4(w);
    w_u32(w, ((uint32_t)type << 24) | (size & 0x00FFFFFFu));
}

static void w_str(struct buf_w *w, const char *s)
{
    size_t n = strlen(s);
    w_tag(w, 9u, (uint32_t)n);
    memcpy(w->data + w->pos, s, n);
    w->pos += n;
}

static void w_i64(struct buf_w *w, int64_t v)
{
    w_tag(w, 4u, 0u);
    w_u64(w, (uint64_t)v);
}

static void w_blob(struct buf_w *w, const uint8_t *b, uint32_t n)
{
    w_tag(w, 10u, n);
    memcpy(w->data + w->pos, b, n);
    w->pos += n;
}

static void w_layout_elem(struct buf_w *w, int64_t nch)
{
    w_tag(w, 1u, 2u);
    w_str(w, "ActiveChannelCount");
    w_i64(w, nch);
    w_str(w, "ChannelLayout");
    w_tag(w, 2u, 2u);
    w_str(w, "Front Left");
    w_str(w, "Front Right");
}

static void w_audio_elem(struct buf_w *w, int64_t rate, int64_t bits,
                         const uint8_t cookie[24], int64_t ch1, int64_t ch2)
{
    uint32_t nkeys = 5u;
    uint32_t nch = (ch2 > 0) ? 2u : 1u;

    w_tag(w, 1u, nkeys);
    w_str(w, "StreamSampleRate");
    w_i64(w, rate);
    w_str(w, "SampleSize");
    w_i64(w, bits);
    w_str(w, "UnknownBool");
    w_tag(w, 11u, 1u);
    w_str(w, "AudioChannelLayoutElements");
    w_tag(w, 2u, nch);
    w_layout_elem(w, ch1);
    if (ch2 > 0) {
        w_layout_elem(w, ch2);
    }
    w_str(w, "ElementData");
    w_blob(w, cookie, 24u);
}

int main(void)
{
    uint8_t hdr[ASI_DCP_AV_OSOBJ_HDR_SIZE];
    struct buf_w w;
    uint8_t c48_16[24];
    uint8_t c48_24[24];
    uint8_t c44_16[24];
    struct asi_dcp_av_audio_mode modes[ASI_DCP_AV_MAX_MODES];
    struct asi_dcp_av_audio_mode sel;
    size_t count = 0u;
    size_t i;

    check(asi_dcp_av_audio_cmds_v13_5.open == 4u, "v13_5 open");
    check(asi_dcp_av_audio_cmds_v13_5.close == 5u, "v13_5 close");
    check(asi_dcp_av_audio_cmds_v13_5.prepare == 6u, "v13_5 prepare");
    check(asi_dcp_av_audio_cmds_v13_5.start_link == 7u, "v13_5 start_link");
    check(asi_dcp_av_audio_cmds_v13_5.stop_link == 10u, "v13_5 stop_link");
    check(asi_dcp_av_audio_cmds_v13_5.unprepare == 11u, "v13_5 unprepare");
    check(asi_dcp_av_audio_cmds_v13_5.get_elements == 16u, "v13_5 get_elements");
    check(asi_dcp_av_audio_cmds_v12_3.open == 6u, "v12_3 open");
    check(asi_dcp_av_audio_cmds_v12_3.get_elements == 18u, "v12_3 get_elements");

    asi_dcp_av_osobj_pack_hdr(hdr, 16384u);
    check(hdr[0] == 0x00u && hdr[1] == 0x40u && hdr[2] == 0x00u, "osobj max_size LE");
    check(asi_dcp_av_osobj_used_size(hdr) == 0u, "osobj used_size 0");
    hdr[32] = 0x34u;
    hdr[33] = 0x12u;
    check(asi_dcp_av_osobj_used_size(hdr) == 0x1234u, "osobj used_size LE");

    for (i = 0u; i < 24u; i++) {
        c48_16[i] = (uint8_t)(0x10u + i);
        c48_24[i] = (uint8_t)(0x40u + i);
        c44_16[i] = (uint8_t)(0x80u + i);
    }

    memset(&w, 0, sizeof(w));
    w_u32(&w, 0xD3u);
    w_tag(&w, 2u, 4u);
    w_audio_elem(&w, 48000, 16, c48_16, 2, 0);
    w_audio_elem(&w, 48000, 24, c48_24, 2, 6);
    w_audio_elem(&w, 44100, 16, c44_16, 2, 0);
    /* Duplicate 48k/16/2 should be deduplicated. */
    w_audio_elem(&w, 48000, 16, c44_16, 2, 0);

    check(asi_dcp_av_parse_elements(w.data, w.pos, modes, ASI_DCP_AV_MAX_MODES, &count) ==
              ASI_DCP_AV_OK,
          "parse valid elements");
    check(count == 4u, "expected 4 deduplicated modes");

    check(asi_dcp_av_select_mode(modes, count, 48000u, 16u, 2u, &sel) == ASI_DCP_AV_OK,
          "select 48k 16b 2ch");
    check(memcmp(sel.cookie, c48_16, 24u) == 0, "first cookie preserved on dup");

    check(asi_dcp_av_select_mode(modes, count, 48000u, 24u, 6u, &sel) == ASI_DCP_AV_OK,
          "select 48k 24b 6ch");
    check(memcmp(sel.cookie, c48_24, 24u) == 0, "24b 6ch cookie matches");

    check(asi_dcp_av_select_mode(modes, count, 44100u, 16u, 2u, &sel) == ASI_DCP_AV_OK,
          "select 44.1k 16b 2ch");
    check(memcmp(sel.cookie, c44_16, 24u) == 0, "44.1k cookie matches");

    check(asi_dcp_av_select_mode(modes, count, 96000u, 24u, 2u, &sel) ==
              ASI_DCP_AV_ERR_NOT_FOUND,
          "missing mode rejected");

    /* Truncated blob must fail cleanly. */
    check(asi_dcp_av_parse_elements(w.data, w.pos - 5u, modes, ASI_DCP_AV_MAX_MODES, &count) !=
              ASI_DCP_AV_OK,
          "truncated blob rejected");
    check(asi_dcp_av_parse_elements(NULL, 10u, modes, ASI_DCP_AV_MAX_MODES, &count) ==
              ASI_DCP_AV_ERR_ARGUMENT,
          "null blob rejected");

    /* Without leading 0xD3 header. */
    check(asi_dcp_av_parse_elements(w.data + 4u, w.pos - 4u, modes, ASI_DCP_AV_MAX_MODES, &count) ==
              ASI_DCP_AV_OK &&
              count == 4u,
          "parse without 0xD3 header");

    printf("AppleDcpAvAudioCoreTests: PASS\n");
    return 0;
}
