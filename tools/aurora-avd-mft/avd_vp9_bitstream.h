/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_vp9_bitstream.h - VP9 IVF, superframe, header, range coder, and probability adaptation.
 */
#pragma once

#include "avd_vp9_types.h"

#ifdef __cplusplus
extern "C" {
#endif

struct avd_vp9_ivf_header {
    uint16_t width;
    uint16_t height;
    uint32_t rate;
    uint32_t scale;
    uint32_t num_frames;
};

struct avd_vp9_superframe_entry {
    uint32_t offset;
    uint32_t size;
};

struct avd_vp9_ref_info {
    bool     valid;
    uint32_t width;
    uint32_t height;
    uint8_t  bit_depth;
};

struct avd_vp9_parser_state {
    struct avd_vp9_frame_context frame_context[4];
    int8_t                       lf_ref_deltas[4];
    int8_t                       lf_mode_deltas[2];
    struct avd_vp9_seg           seg;
    struct avd_vp9_ref_info      ref_info[AVD_VP9_NUM_REF_FRAMES];
    bool                         initialized;
};

/* Default VP9 probability tables (VP9 spec 10.4 / 10.5, from v4l2-vp9.c). */
extern const uint8_t avd_vp9_kf_partition_probs[16][3];
extern const uint8_t avd_vp9_kf_uv_mode_prob[10][9];
extern const struct avd_vp9_frame_context avd_vp9_default_probs;

/* IVF container parsing. */
int avd_vp9_ivf_parse_header(const uint8_t *data, size_t len, struct avd_vp9_ivf_header *out);
int avd_vp9_ivf_next_frame(const uint8_t *data, size_t len, size_t *pos,
                           const uint8_t **out_pkt, uint32_t *out_size, uint64_t *out_pts);

/* Annex-B superframe splitter (VP9 spec B.3). Returns AVD_VP9_OK and *out_count in [1..8]. */
int avd_vp9_split_superframe(const uint8_t *data, uint32_t len,
                             struct avd_vp9_superframe_entry *entries,
                             uint32_t max_entries, uint32_t *out_count);

/* Tiling checks and tile offset walk (VP9 6.2.13 / 6.4). */
int avd_vp9_check_tiling(const struct avd_vp9_frame_hdr *hdr);
int avd_vp9_next_tile(const uint8_t *data, uint32_t payload, bool last,
                      uint32_t *offset, uint32_t *size);
int avd_vp9_parse_tiles(const uint8_t *data, uint32_t payload, struct avd_vp9_frame_hdr *hdr);

/* Parser state lifecycle. */
void avd_vp9_parser_reset(struct avd_vp9_parser_state *st);

/*
 * Parse uncompressed header into *out_hdr without mutating *st.
 * Only Profile 0 (8-bit 4:2:0) is accepted; others return AVD_VP9_ERR_UNSUP.
 */
int avd_vp9_parse_uncompressed_header(const struct avd_vp9_parser_state *st,
                                      const uint8_t *data, uint32_t len,
                                      struct avd_vp9_frame_hdr *out_hdr);

/*
 * Reset frame contexts per VP9 spec / v4l2_vp9_reset_frame_ctx() and return
 * effective frame_context_idx (0 for key/intra_only/error_resilient).
 */
uint8_t avd_vp9_reset_frame_ctx(const struct avd_vp9_frame_hdr *hdr,
                                struct avd_vp9_frame_context frame_context[4]);

/*
 * Parse VP9 compressed header and apply forward updates to *working_probs
 * (initialized by caller from frame_context[fctx_idx]). Also sets hdr->tx_mode
 * and hdr->reference_mode.
 */
int avd_vp9_parse_compressed_header(const uint8_t *data, uint32_t len,
                                    struct avd_vp9_frame_hdr *hdr,
                                    struct avd_vp9_frame_context *working_probs);

/*
 * Backward / parallel probability context update (VP9 6.1.2 refresh_probs(),
 * matching avd-vp9.c:avd_vp9_update_probs()).
 */
void avd_vp9_update_probs(struct avd_vp9_frame_context frame_context[4],
                          const struct avd_vp9_frame_hdr *hdr,
                          const struct avd_vp9_frame_context *working_probs,
                          const struct avd_vp9_frame_symbol_counts *hw_counts,
                          bool last_valid, bool last_is_keyframe);

/* Commit lf/seg/ref_info from a successfully decoded frame into *st. */
void avd_vp9_parser_commit_frame(struct avd_vp9_parser_state *st,
                                 const struct avd_vp9_frame_hdr *hdr);

/* Helper for tests/adaptation. */
bool avd_vp9_needs_counts(uint32_t frame_flags);
bool avd_vp9_seg_feat_enabled(const struct avd_vp9_seg *seg, uint32_t feat, uint32_t segid);

#ifdef __cplusplus
}
#endif
