/* SPDX-License-Identifier: MIT */
/*
 * Portable DCP EP 0x29 (DCPAVAudioInterface) OSObject audio-element parser
 * and command-table definitions.
 *
 * Derived from dual-licensed (GPL-2.0-only OR MIT) Asahi Linux
 * drivers/gpu/drm/apple/av.c and drivers/gpu/drm/apple/parser.c.
 */
#include "AppleDcpAvAudioCore.h"

#include <string.h>

#define DCP_AV_PARSE_HEADER  0xD3u
#define DCP_AV_TYPE_DICT     1u
#define DCP_AV_TYPE_ARRAY    2u
#define DCP_AV_TYPE_INT64    4u
#define DCP_AV_TYPE_SYMBOL   8u
#define DCP_AV_TYPE_STRING   9u
#define DCP_AV_TYPE_BLOB     10u
#define DCP_AV_TYPE_BOOL     11u

#define DCP_AV_MAX_CHANS_PER_ELEM 8u

const struct asi_dcp_av_audio_cmds asi_dcp_av_audio_cmds_v12_3 = {
    .open = 6u,
    .close = 7u,
    .prepare = 8u,
    .start_link = 9u,
    .stop_link = 12u,
    .unprepare = 13u,
    .get_elements = 18u,
    .get_product_attrs = 20u,
};

const struct asi_dcp_av_audio_cmds asi_dcp_av_audio_cmds_v13_5 = {
    .open = 4u,
    .close = 5u,
    .prepare = 6u,
    .start_link = 7u,
    .stop_link = 10u,
    .unprepare = 11u,
    .get_elements = 16u,
    .get_product_attrs = 18u,
};

struct av_parser {
    const uint8_t *bytes;
    size_t length;
    size_t pos;
};

struct av_tag {
    uint32_t size;
    uint8_t type;
};

static uint32_t rd_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64le(const uint8_t *p)
{
    uint64_t v = 0;
    unsigned int i;

    for (i = 0; i < 8u; i++) {
        v |= (uint64_t)p[i] << (i * 8u);
    }
    return v;
}

static void wr_u64le(uint8_t *p, uint64_t v)
{
    unsigned int i;

    for (i = 0; i < 8u; i++) {
        p[i] = (uint8_t)((v >> (i * 8u)) & 0xFFu);
    }
}

void asi_dcp_av_osobj_pack_hdr(uint8_t out[ASI_DCP_AV_OSOBJ_HDR_SIZE],
                               uint64_t max_size)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, ASI_DCP_AV_OSOBJ_HDR_SIZE);
    wr_u64le(out, max_size);
}

uint64_t asi_dcp_av_osobj_used_size(const uint8_t in[ASI_DCP_AV_OSOBJ_HDR_SIZE])
{
    if (in == NULL) {
        return 0;
    }
    return rd_u64le(in + 32u);
}

static const uint8_t *av_take(struct av_parser *p, size_t count)
{
    const uint8_t *ptr;

    if (p->pos > p->length || count > p->length - p->pos) {
        return NULL;
    }
    ptr = p->bytes + p->pos;
    p->pos += count;
    return ptr;
}

static int av_parse_tag(struct av_parser *p, struct av_tag *tag)
{
    const uint8_t *b;
    uint32_t raw;

    if (p->pos > SIZE_MAX - 3u) {
        return ASI_DCP_AV_ERR_RANGE;
    }
    p->pos = (p->pos + 3u) & ~(size_t)3u;
    b = av_take(p, 4u);
    if (b == NULL) {
        return ASI_DCP_AV_ERR_FORMAT;
    }
    raw = rd_u32le(b);
    if (((raw >> 29) & 3u) != 0u) {
        return ASI_DCP_AV_ERR_FORMAT;
    }
    tag->size = raw & 0x00FFFFFFu;
    tag->type = (uint8_t)((raw >> 24) & 0x1Fu);
    return ASI_DCP_AV_OK;
}

static int av_skip_value(struct av_parser *p, unsigned int depth)
{
    struct av_tag tag;
    uint32_t i;
    int rc;

    if (depth >= ASI_DCP_AV_MAX_DEPTH) {
        return ASI_DCP_AV_ERR_RANGE;
    }
    rc = av_parse_tag(p, &tag);
    if (rc != ASI_DCP_AV_OK) {
        return rc;
    }
    switch (tag.type) {
    case DCP_AV_TYPE_DICT:
        for (i = 0; i < tag.size; i++) {
            rc = av_skip_value(p, depth + 1u);
            if (rc != ASI_DCP_AV_OK) {
                return rc;
            }
            rc = av_skip_value(p, depth + 1u);
            if (rc != ASI_DCP_AV_OK) {
                return rc;
            }
        }
        return ASI_DCP_AV_OK;
    case DCP_AV_TYPE_ARRAY:
        for (i = 0; i < tag.size; i++) {
            rc = av_skip_value(p, depth + 1u);
            if (rc != ASI_DCP_AV_OK) {
                return rc;
            }
        }
        return ASI_DCP_AV_OK;
    case DCP_AV_TYPE_INT64:
        return av_take(p, 8u) == NULL ? ASI_DCP_AV_ERR_FORMAT : ASI_DCP_AV_OK;
    case DCP_AV_TYPE_SYMBOL:
    case DCP_AV_TYPE_STRING:
    case DCP_AV_TYPE_BLOB:
        return av_take(p, tag.size) == NULL ? ASI_DCP_AV_ERR_FORMAT : ASI_DCP_AV_OK;
    case DCP_AV_TYPE_BOOL:
        return ASI_DCP_AV_OK;
    default:
        return ASI_DCP_AV_ERR_FORMAT;
    }
}

static int av_parse_key(struct av_parser *p, char *out, size_t out_size)
{
    struct av_tag tag;
    const uint8_t *b;
    size_t eff;
    int rc;

    rc = av_parse_tag(p, &tag);
    if (rc != ASI_DCP_AV_OK) {
        return rc;
    }
    if ((tag.type != DCP_AV_TYPE_STRING && tag.type != DCP_AV_TYPE_SYMBOL) ||
        tag.size == 0u) {
        return ASI_DCP_AV_ERR_FORMAT;
    }
    b = av_take(p, tag.size);
    if (b == NULL) {
        return ASI_DCP_AV_ERR_FORMAT;
    }
    eff = tag.size;
    while (eff > 0u && b[eff - 1u] == 0u) {
        eff--;
    }
    if (eff > 0u && eff < out_size && memchr(b, 0, eff) == NULL) {
        memcpy(out, b, eff);
        out[eff] = '\0';
    } else if (out_size > 0u) {
        out[0] = '\0';
    }
    return ASI_DCP_AV_OK;
}

static int av_parse_int64(struct av_parser *p, int64_t *value)
{
    struct av_tag tag;
    const uint8_t *b;
    int rc;

    rc = av_parse_tag(p, &tag);
    if (rc != ASI_DCP_AV_OK || tag.type != DCP_AV_TYPE_INT64) {
        return ASI_DCP_AV_ERR_FORMAT;
    }
    b = av_take(p, 8u);
    if (b == NULL) {
        return ASI_DCP_AV_ERR_FORMAT;
    }
    *value = (int64_t)rd_u64le(b);
    return ASI_DCP_AV_OK;
}

static int av_parse_layout_array(struct av_parser *p,
                                 uint32_t out_chans[DCP_AV_MAX_CHANS_PER_ELEM],
                                 size_t *out_nchans,
                                 unsigned int depth)
{
    struct av_tag arr;
    uint32_t i;
    int rc;

    *out_nchans = 0u;
    if (depth >= ASI_DCP_AV_MAX_DEPTH) {
        return ASI_DCP_AV_ERR_RANGE;
    }
    rc = av_parse_tag(p, &arr);
    if (rc != ASI_DCP_AV_OK || arr.type != DCP_AV_TYPE_ARRAY) {
        return ASI_DCP_AV_ERR_FORMAT;
    }
    for (i = 0; i < arr.size; i++) {
        struct av_tag dict;
        uint32_t j;
        int64_t active_ch = 0;
        int got_ch = 0;

        rc = av_parse_tag(p, &dict);
        if (rc != ASI_DCP_AV_OK || dict.type != DCP_AV_TYPE_DICT) {
            return ASI_DCP_AV_ERR_FORMAT;
        }
        for (j = 0; j < dict.size; j++) {
            char key[48];

            rc = av_parse_key(p, key, sizeof(key));
            if (rc != ASI_DCP_AV_OK) {
                return rc;
            }
            if (strcmp(key, "ActiveChannelCount") == 0) {
                rc = av_parse_int64(p, &active_ch);
                if (rc != ASI_DCP_AV_OK) {
                    return rc;
                }
                got_ch = 1;
            } else {
                rc = av_skip_value(p, depth + 2u);
                if (rc != ASI_DCP_AV_OK) {
                    return rc;
                }
            }
        }
        if (got_ch && active_ch > 0 && active_ch <= 16) {
            uint32_t ch = (uint32_t)active_ch;
            size_t k;
            int dup = 0;

            for (k = 0; k < *out_nchans; k++) {
                if (out_chans[k] == ch) {
                    dup = 1;
                    break;
                }
            }
            if (!dup && *out_nchans < DCP_AV_MAX_CHANS_PER_ELEM) {
                out_chans[(*out_nchans)++] = ch;
            }
        }
    }
    return ASI_DCP_AV_OK;
}

static int av_is_valid_sample_bits(int64_t bits)
{
    return bits == 16 || bits == 20 || bits == 24 || bits == 32;
}

static int av_mode_exists(const struct asi_dcp_av_audio_mode *modes,
                          size_t count,
                          uint32_t rate,
                          uint32_t bits,
                          uint32_t channels)
{
    size_t i;

    for (i = 0; i < count; i++) {
        if (modes[i].sample_rate == rate &&
            modes[i].sample_bits == bits &&
            modes[i].channels == channels) {
            return 1;
        }
    }
    return 0;
}

int asi_dcp_av_parse_elements(const uint8_t *blob, size_t len,
                              struct asi_dcp_av_audio_mode *out_modes,
                              size_t max_modes,
                              size_t *out_count)
{
    struct av_parser p;
    struct av_tag arr;
    uint32_t i;
    size_t count = 0u;
    int rc;

    if (blob == NULL || out_modes == NULL || out_count == NULL) {
        return ASI_DCP_AV_ERR_ARGUMENT;
    }
    *out_count = 0u;
    if (len < 4u) {
        return ASI_DCP_AV_ERR_FORMAT;
    }

    p.bytes = blob;
    p.length = len;
    p.pos = 0u;
    if (rd_u32le(blob) == DCP_AV_PARSE_HEADER) {
        p.pos = 4u;
    }

    rc = av_parse_tag(&p, &arr);
    if (rc != ASI_DCP_AV_OK || arr.type != DCP_AV_TYPE_ARRAY) {
        return ASI_DCP_AV_ERR_FORMAT;
    }

    for (i = 0; i < arr.size; i++) {
        struct av_tag dict;
        uint32_t j;
        int64_t rate = 0;
        int64_t bits = 0;
        int got_rate = 0;
        int got_bits = 0;
        int got_cookie = 0;
        uint8_t cookie[ASI_DCP_AV_COOKIE_SIZE];
        uint32_t chans[DCP_AV_MAX_CHANS_PER_ELEM];
        size_t nchans = 0u;
        size_t k;

        memset(cookie, 0, sizeof(cookie));
        rc = av_parse_tag(&p, &dict);
        if (rc != ASI_DCP_AV_OK || dict.type != DCP_AV_TYPE_DICT) {
            return ASI_DCP_AV_ERR_FORMAT;
        }
        for (j = 0; j < dict.size; j++) {
            char key[48];

            rc = av_parse_key(&p, key, sizeof(key));
            if (rc != ASI_DCP_AV_OK) {
                return rc;
            }
            if (strcmp(key, "StreamSampleRate") == 0) {
                rc = av_parse_int64(&p, &rate);
                if (rc != ASI_DCP_AV_OK) {
                    return rc;
                }
                got_rate = 1;
            } else if (strcmp(key, "SampleSize") == 0) {
                rc = av_parse_int64(&p, &bits);
                if (rc != ASI_DCP_AV_OK) {
                    return rc;
                }
                got_bits = 1;
            } else if (strcmp(key, "AudioChannelLayoutElements") == 0) {
                rc = av_parse_layout_array(&p, chans, &nchans, 2u);
                if (rc != ASI_DCP_AV_OK) {
                    return rc;
                }
            } else if (strcmp(key, "ElementData") == 0) {
                struct av_tag btag;
                const uint8_t *bptr;

                rc = av_parse_tag(&p, &btag);
                if (rc != ASI_DCP_AV_OK || btag.type != DCP_AV_TYPE_BLOB) {
                    return ASI_DCP_AV_ERR_FORMAT;
                }
                bptr = av_take(&p, btag.size);
                if (bptr == NULL) {
                    return ASI_DCP_AV_ERR_FORMAT;
                }
                if (btag.size >= ASI_DCP_AV_COOKIE_SIZE) {
                    memcpy(cookie, bptr, ASI_DCP_AV_COOKIE_SIZE);
                    got_cookie = 1;
                }
            } else {
                rc = av_skip_value(&p, 2u);
                if (rc != ASI_DCP_AV_OK) {
                    return rc;
                }
            }
        }

        if (!got_rate || !got_bits || !got_cookie ||
            rate <= 0 || rate > 384000 || !av_is_valid_sample_bits(bits)) {
            continue;
        }
        for (k = 0; k < nchans && count < max_modes; k++) {
            if (!av_mode_exists(out_modes, count,
                                (uint32_t)rate, (uint32_t)bits, chans[k])) {
                out_modes[count].sample_rate = (uint32_t)rate;
                out_modes[count].sample_bits = (uint32_t)bits;
                out_modes[count].channels = chans[k];
                memcpy(out_modes[count].cookie, cookie, ASI_DCP_AV_COOKIE_SIZE);
                count++;
            }
        }
    }

    *out_count = count;
    return ASI_DCP_AV_OK;
}

int asi_dcp_av_select_mode(const struct asi_dcp_av_audio_mode *modes,
                           size_t count,
                           uint32_t rate,
                           uint32_t bits,
                           uint32_t channels,
                           struct asi_dcp_av_audio_mode *out)
{
    size_t i;

    if (modes == NULL || out == NULL) {
        return ASI_DCP_AV_ERR_ARGUMENT;
    }
    for (i = 0; i < count; i++) {
        if (modes[i].sample_rate == rate &&
            modes[i].sample_bits == bits &&
            modes[i].channels == channels) {
            *out = modes[i];
            return ASI_DCP_AV_OK;
        }
    }
    return ASI_DCP_AV_ERR_NOT_FOUND;
}
