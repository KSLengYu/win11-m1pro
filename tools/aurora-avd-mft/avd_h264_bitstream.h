/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_h264_bitstream.h - H.264 Annex-B / AVCC framing and SPS/PPS/slice parser.
 */
#pragma once

#include "avd_h264_types.h"

#ifdef __cplusplus
extern "C" {
#endif

struct avd_h264_br {
    const uint8_t *data;
    uint32_t len;
    uint32_t pos;
    uint32_t rbsp_bits;
    uint8_t  bit;
    uint8_t  zeros;
    bool     err;
};

void avd_h264_br_init(struct avd_h264_br *br, const uint8_t *data, uint32_t len, uint32_t pos);
void avd_h264_br_skip_epb(struct avd_h264_br *br);
uint32_t avd_h264_br_read_bit(struct avd_h264_br *br);
uint32_t avd_h264_br_read_bits(struct avd_h264_br *br, unsigned int n);
uint32_t avd_h264_br_read_ue(struct avd_h264_br *br);
int32_t  avd_h264_br_read_se(struct avd_h264_br *br);
bool     avd_h264_br_more_rbsp_data(const struct avd_h264_br *br);

/*
 * Scan Annex-B buffer for next NALU (all valid types except forbidden-bit=1,
 * DPA..DPC, SVC/MVC). Returns 1 if found, 0 at end, or negative error.
 */
int avd_h264_next_nalu_annexb(const uint8_t *buf, uint32_t len,
                              uint32_t *cursor, struct avd_h264_nalu *nalu);

/*
 * Scan AVCC length-prefixed buffer (nal_len_size = 1, 2, or 4).
 * Returns 1 if found, 0 at end, or negative error.
 */
int avd_h264_next_nalu_avcc(const uint8_t *buf, uint32_t len,
                            uint8_t nal_len_size, uint32_t *cursor,
                            struct avd_h264_nalu *nalu);

/* Parse ITU-T H.264 7.3.2.1.1 SPS NALU (starting at NAL header byte). */
int avd_h264_parse_sps(const uint8_t *nal, uint32_t nal_len,
                       struct avd_h264_sps *out);

/* Parse ITU-T H.264 7.3.2.2 PPS NALU using sps_table[AVD_H264_MAX_SPS]. */
int avd_h264_parse_pps(const uint8_t *nal, uint32_t nal_len,
                       const struct avd_h264_sps *sps_table,
                       struct avd_h264_pps *out);

/*
 * Parse ISO/IEC 14496-15 avcC configuration record into sps_table/pps_table.
 * Also sets *nal_len_size (1..4).
 */
int avd_h264_parse_avcc_extradata(const uint8_t *buf, uint32_t len,
                                  uint8_t *nal_len_size,
                                  struct avd_h264_sps *sps_table,
                                  struct avd_h264_pps *pps_table);

/*
 * Parse ITU-T H.264 7.3.3 slice header NALU (starting at NAL header byte).
 * Ref list modification ops and MMCO ops are stored in *sl for DPB handling.
 * Sets *out_sps_id if non-NULL.
 */
int avd_h264_parse_slice_header(const uint8_t *nal, uint32_t nal_len,
                                uint8_t nal_ref_idc, uint8_t nal_unit_type,
                                const struct avd_h264_sps *sps_table,
                                const struct avd_h264_pps *pps_table,
                                struct avd_h264_slice_hdr *sl,
                                uint8_t *out_sps_id);

#ifdef __cplusplus
}
#endif
