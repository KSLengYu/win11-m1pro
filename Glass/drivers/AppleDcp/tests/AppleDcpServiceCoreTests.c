/* SPDX-License-Identifier: MIT */
#include "../AppleDcpServiceCore.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void put_u16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void put_u64le(uint8_t *p, uint64_t v)
{
    for (unsigned int i = 0; i < 8u; i++) {
        p[i] = (uint8_t)((v >> (i * 8u)) & 0xffu);
    }
}

struct buf {
    uint8_t data[1024];
    size_t len;
};

static void buf_align4(struct buf *b)
{
    while ((b->len & 3u) != 0u) {
        b->data[b->len++] = 0u;
    }
}

static void buf_tag(struct buf *b, uint8_t type, uint32_t size)
{
    buf_align4(b);
    put_u32le(b->data + b->len, ((uint32_t)type << 24) | (size & 0x00ffffffu));
    b->len += 4u;
}

static void buf_bytes(struct buf *b, const void *src, size_t n)
{
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void buf_str(struct buf *b, uint8_t type, const char *s, int with_nul)
{
    uint32_t n = (uint32_t)(strlen(s) + (with_nul ? 1u : 0u));
    buf_tag(b, type, n);
    buf_bytes(b, s, n);
}

static void buf_int64(struct buf *b, int64_t v)
{
    buf_tag(b, 4u, 8u);
    put_u64le(b->data + b->len, (uint64_t)v);
    b->len += 8u;
}

static size_t build_announce(
    uint8_t *out, uint8_t hdr_ver, uint8_t sub_ver, uint8_t cat, uint16_t subtype,
    uint16_t seq, const char *legacy_name, const uint8_t *props, size_t props_len,
    int zero_sub_len)
{
    size_t sub_len = 32u + props_len;
    memset(out, 0, NTASI_EPIC_HDR_SIZE + NTASI_EPIC_SUB_HDR_SIZE + sub_len);
    out[0] = hdr_ver;
    put_u32le(out + NTASI_EPIC_HDR_SIZE + 0u, zero_sub_len ? 0u : (uint32_t)sub_len);
    out[NTASI_EPIC_HDR_SIZE + 4u] = sub_ver;
    out[NTASI_EPIC_HDR_SIZE + 5u] = cat;
    put_u16le(out + NTASI_EPIC_HDR_SIZE + 6u, subtype);
    put_u16le(out + NTASI_EPIC_HDR_SIZE + 16u, seq);
    if (legacy_name != NULL) {
        strncpy((char *)(out + NTASI_EPIC_HDR_SIZE + NTASI_EPIC_SUB_HDR_SIZE),
                legacy_name, 31u);
    }
    if (props != NULL && props_len > 0u) {
        memcpy(out + NTASI_EPIC_HDR_SIZE + NTASI_EPIC_SUB_HDR_SIZE + 32u, props, props_len);
    }
    return NTASI_EPIC_HDR_SIZE + NTASI_EPIC_SUB_HDR_SIZE + sub_len;
}

static void test_legacy_name(void)
{
    uint8_t msg[256];
    struct asi_dcp_service_announcement ann;
    size_t n = build_announce(
        msg, 2u, 4u, NTASI_EPIC_CAT_REPORT, ASI_DCP_EPIC_SUBTYPE_ANNOUNCE,
        7u, "disp0-service", NULL, 0u, 0);

    assert(asi_dcp_service_announcement_parse(msg, n, &ann) == ASI_DCP_SERVICE_OK);
    assert(strcmp(ann.name, "disp0-service") == 0);
    assert(strcmp(ann.provider_class, "disp0-service") == 0);
    assert(ann.unit == 0);
    assert(ann.sequence == 7u);
}

static void test_dict_variants(int with_nul, uint8_t key_type, uint8_t val_type,
                               uint8_t sub_ver, int zero_sub_len)
{
    struct buf p;
    uint8_t msg[1200];
    uint8_t blob[6] = {1u, 2u, 3u, 4u, 5u, 6u};
    struct asi_dcp_service_announcement ann;
    size_t n;

    memset(&p, 0, sizeof(p));
    put_u32le(p.data, 0xd3u);
    p.len = 4u;
    buf_tag(&p, 1u, 4u); /* dict of 4 pairs */

    /* Extra unknown key longer than 32 bytes with nested dict/array/int/bool/blob */
    buf_str(&p, key_type, "com.apple.very.long.unknown.property.key.name", with_nul);
    buf_tag(&p, 1u, 2u);
    buf_str(&p, key_type, "nested_arr", with_nul);
    buf_tag(&p, 2u, 3u);
    buf_int64(&p, 42);
    buf_tag(&p, 11u, 1u); /* bool */
    buf_tag(&p, 10u, (uint32_t)sizeof(blob));
    buf_bytes(&p, blob, sizeof(blob));
    buf_str(&p, key_type, "nested_str", with_nul);
    buf_str(&p, val_type, "ignored", with_nul);

    buf_str(&p, key_type, "EPICName", with_nul);
    buf_str(&p, val_type, "dcpdptx-port-epic", with_nul);

    buf_str(&p, key_type, "EPICProviderClass", with_nul);
    buf_str(&p, val_type, "AppleDCPDPTXRemotePort", with_nul);

    buf_str(&p, key_type, "EPICUnit", with_nul);
    buf_int64(&p, 0);

    buf_align4(&p);
    assert(p.len > 36u);

    n = build_announce(
        msg, 2u, sub_ver, NTASI_EPIC_CAT_REPORT, ASI_DCP_EPIC_SUBTYPE_ANNOUNCE,
        12u, "dispext0", p.data, p.len, zero_sub_len);
    assert(asi_dcp_service_announcement_parse(msg, n, &ann) == ASI_DCP_SERVICE_OK);
    assert(strcmp(ann.name, "dcpdptx-port-epic") == 0);
    assert(strcmp(ann.provider_class, "AppleDCPDPTXRemotePort") == 0);
    assert(ann.unit == 0);
    assert(ann.sequence == 12u);
}

static void test_rejections(void)
{
    uint8_t msg[512];
    struct asi_dcp_service_announcement ann;
    struct buf p;
    size_t n;

    /* Invalid header version */
    n = build_announce(msg, 1u, 4u, NTASI_EPIC_CAT_REPORT, ASI_DCP_EPIC_SUBTYPE_ANNOUNCE,
                       1u, "disp0-service", NULL, 0u, 0);
    assert(asi_dcp_service_announcement_parse(msg, n, &ann) == ASI_DCP_SERVICE_ERR_WIRE);

    /* Wrong category / subtype */
    n = build_announce(msg, 2u, 4u, NTASI_EPIC_CAT_NOTIFY, ASI_DCP_EPIC_SUBTYPE_ANNOUNCE,
                       1u, "disp0-service", NULL, 0u, 0);
    assert(asi_dcp_service_announcement_parse(msg, n, &ann) == ASI_DCP_SERVICE_ERR_WIRE);

    n = build_announce(msg, 2u, 4u, NTASI_EPIC_CAT_REPORT, 0x31u,
                       1u, "disp0-service", NULL, 0u, 0);
    assert(asi_dcp_service_announcement_parse(msg, n, &ann) == ASI_DCP_SERVICE_ERR_WIRE);

    /* Truncated buffer */
    assert(asi_dcp_service_announcement_parse(msg, 20u, &ann) == ASI_DCP_SERVICE_ERR_RANGE);

    /* Missing required key (EPICUnit omitted) */
    memset(&p, 0, sizeof(p));
    put_u32le(p.data, 0xd3u);
    p.len = 4u;
    buf_tag(&p, 1u, 2u);
    buf_str(&p, 9u, "EPICName", 0);
    buf_str(&p, 9u, "dcpdptx-port-epic", 0);
    buf_str(&p, 9u, "EPICProviderClass", 0);
    buf_str(&p, 9u, "AppleDCPDPTXRemotePort", 0);
    buf_align4(&p);
    while (p.len <= 36u) {
        p.data[p.len++] = 0u;
    }
    n = build_announce(msg, 2u, 4u, NTASI_EPIC_CAT_REPORT, ASI_DCP_EPIC_SUBTYPE_ANNOUNCE,
                       1u, "dispext0", p.data, p.len, 0);
    assert(asi_dcp_service_announcement_parse(msg, n, &ann) == ASI_DCP_SERVICE_ERR_PROPERTIES);

    /* Interior NUL in string value */
    memset(&p, 0, sizeof(p));
    put_u32le(p.data, 0xd3u);
    p.len = 4u;
    buf_tag(&p, 1u, 3u);
    buf_str(&p, 9u, "EPICName", 0);
    buf_tag(&p, 9u, 6u);
    buf_bytes(&p, "ab\0cde", 6u);
    buf_str(&p, 9u, "EPICProviderClass", 0);
    buf_str(&p, 9u, "AppleDCPDPTXRemotePort", 0);
    buf_str(&p, 9u, "EPICUnit", 0);
    buf_int64(&p, 0);
    buf_align4(&p);
    n = build_announce(msg, 2u, 4u, NTASI_EPIC_CAT_REPORT, ASI_DCP_EPIC_SUBTYPE_ANNOUNCE,
                       1u, "dispext0", p.data, p.len, 0);
    assert(asi_dcp_service_announcement_parse(msg, n, &ann) == ASI_DCP_SERVICE_ERR_PROPERTIES);
}

int main(void)
{
    test_legacy_name();
    test_dict_variants(0, 9u, 9u, 4u, 0);
    test_dict_variants(1, 9u, 9u, 4u, 0);
    test_dict_variants(1, 8u, 9u, 5u, 0);
    test_dict_variants(0, 8u, 8u, 3u, 1);
    test_rejections();
    puts("AppleDcpServiceCoreTests: PASS");
    return 0;
}
