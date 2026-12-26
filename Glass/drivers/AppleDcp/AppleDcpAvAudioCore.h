/* SPDX-License-Identifier: MIT */
/*
 * Portable DCP EP 0x29 (DCPAVAudioInterface) OSObject audio-element parser
 * and command-table definitions.
 *
 * Derived from dual-licensed (GPL-2.0-only OR MIT) Asahi Linux
 * drivers/gpu/drm/apple/av.c and drivers/gpu/drm/apple/parser.c.
 */
#ifndef ASI_APPLE_DCP_AV_AUDIO_CORE_H
#define ASI_APPLE_DCP_AV_AUDIO_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ASI_DCP_AV_COOKIE_SIZE      24u
#define ASI_DCP_AV_OSOBJ_HDR_SIZE   48u
#define ASI_DCP_AV_MAX_MODES        32u
#define ASI_DCP_AV_MAX_DEPTH        8u

enum asi_dcp_av_status {
    ASI_DCP_AV_OK = 0,
    ASI_DCP_AV_ERR_ARGUMENT = -1,
    ASI_DCP_AV_ERR_FORMAT = -2,
    ASI_DCP_AV_ERR_RANGE = -3,
    ASI_DCP_AV_ERR_NOT_FOUND = -4,
};

struct asi_dcp_av_audio_cmds {
    /* group 0 */
    uint32_t open;
    uint32_t close;
    uint32_t prepare;
    uint32_t start_link;
    uint32_t stop_link;
    uint32_t unprepare;
    /* group 1 */
    uint32_t get_elements;
    uint32_t get_product_attrs;
};

struct asi_dcp_av_audio_mode {
    uint32_t sample_rate;
    uint32_t sample_bits;
    uint32_t channels;
    uint8_t cookie[ASI_DCP_AV_COOKIE_SIZE];
};

extern const struct asi_dcp_av_audio_cmds asi_dcp_av_audio_cmds_v12_3;
extern const struct asi_dcp_av_audio_cmds asi_dcp_av_audio_cmds_v13_5;

void asi_dcp_av_osobj_pack_hdr(uint8_t out[ASI_DCP_AV_OSOBJ_HDR_SIZE],
                               uint64_t max_size);
uint64_t asi_dcp_av_osobj_used_size(const uint8_t in[ASI_DCP_AV_OSOBJ_HDR_SIZE]);

int asi_dcp_av_parse_elements(const uint8_t *blob, size_t len,
                              struct asi_dcp_av_audio_mode *out_modes,
                              size_t max_modes,
                              size_t *out_count);

int asi_dcp_av_select_mode(const struct asi_dcp_av_audio_mode *modes,
                           size_t count,
                           uint32_t rate,
                           uint32_t bits,
                           uint32_t channels,
                           struct asi_dcp_av_audio_mode *out);

#ifdef __cplusplus
}
#endif

#endif
