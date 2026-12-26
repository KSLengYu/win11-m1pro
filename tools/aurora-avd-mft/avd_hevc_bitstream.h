/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_hevc_bitstream.h - HEVC (H.265) Annex-B / hvcC / RBSP header parsers.
 */
#pragma once

#include "avd_hevc_types.h"

#ifdef __cplusplus
extern "C" {
#endif

void avd_hevc_default_scaling_matrix(struct avd_hevc_scaling_matrix *out);

/* Annex-B start-code splitter: appends NAL descriptors into out_nals. */
int avd_hevc_split_annexb(const uint8_t *buf, uint32_t len,
                          struct avd_hevc_nalu *out_nals, uint32_t max_nals,
                          uint32_t *out_count);

/* ISO/IEC 14496-15 length-prefixed splitter (hvc1 / hev1 sample payload). */
int avd_hevc_split_hvcc(const uint8_t *buf, uint32_t len, uint8_t nal_len_size,
                        struct avd_hevc_nalu *out_nals, uint32_t max_nals,
                        uint32_t *out_count);

/* Parse HEVCDecoderConfigurationRecord (hvcC) and populate SPS/PPS tables. */
int avd_hevc_parse_hvcc_extradata(const uint8_t *buf, uint32_t len,
                                  uint8_t *out_nal_len_size,
                                  struct avd_hevc_sps sps_tbl[AVD_HEVC_MAX_SPS],
                                  struct avd_hevc_pps pps_tbl[AVD_HEVC_MAX_PPS]);

/* Parse raw NAL unit including 2-byte NAL header (EBSP bytes). */
int avd_hevc_parse_sps(const uint8_t *nal, uint32_t len,
                       struct avd_hevc_sps *out);

int avd_hevc_parse_pps(const uint8_t *nal, uint32_t len,
                       const struct avd_hevc_sps sps_tbl[AVD_HEVC_MAX_SPS],
                       struct avd_hevc_pps *out);

/*
 * Parse slice segment header (raw NAL including 2-byte header).
 * prev_indep may be NULL for an independent slice segment; required when
 * dependent_slice_segment_flag == 1 to inherit header fields.
 */
int avd_hevc_parse_slice_header(const uint8_t *nal, uint32_t len,
                                const struct avd_hevc_sps sps_tbl[AVD_HEVC_MAX_SPS],
                                const struct avd_hevc_pps pps_tbl[AVD_HEVC_MAX_PPS],
                                const struct avd_hevc_slice_hdr *prev_indep,
                                struct avd_hevc_slice_hdr *out);

#ifdef __cplusplus
}
#endif
