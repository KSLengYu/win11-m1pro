/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_hevc_types.h - Pure-C11 HEVC (H.265) bitstream, DPB, and Apple AVD Rev4 types.
 *
 * Derived from ITU-T H.265 and aurora-silicon/linux drivers/media/platform/apple/avd
 * (GPL-2.0). No Win32 or Linux kernel dependencies.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Return codes (negative errno-style values). */
#define AVD_HEVC_OK          0
#define AVD_HEVC_ERR_INVAL  (-22)
#define AVD_HEVC_ERR_NOSPC  (-28)
#define AVD_HEVC_ERR_NOTSUP (-95)
#define AVD_HEVC_ERR_OVER   (-75)

/* H.265 NAL unit types. */
#define AVD_HEVC_NAL_TRAIL_N    0u
#define AVD_HEVC_NAL_TRAIL_R    1u
#define AVD_HEVC_NAL_TSA_N      2u
#define AVD_HEVC_NAL_TSA_R      3u
#define AVD_HEVC_NAL_STSA_N     4u
#define AVD_HEVC_NAL_STSA_R     5u
#define AVD_HEVC_NAL_RADL_N     6u
#define AVD_HEVC_NAL_RADL_R     7u
#define AVD_HEVC_NAL_RASL_N     8u
#define AVD_HEVC_NAL_RASL_R     9u
#define AVD_HEVC_NAL_BLA_W_LP  16u
#define AVD_HEVC_NAL_BLA_W_RADL 17u
#define AVD_HEVC_NAL_BLA_N_LP  18u
#define AVD_HEVC_NAL_IDR_W_RADL 19u
#define AVD_HEVC_NAL_IDR_N_LP  20u
#define AVD_HEVC_NAL_CRA_NUT   21u
#define AVD_HEVC_NAL_VPS       32u
#define AVD_HEVC_NAL_SPS       33u
#define AVD_HEVC_NAL_PPS       34u
#define AVD_HEVC_NAL_AUD       35u
#define AVD_HEVC_NAL_EOS_NUT   36u
#define AVD_HEVC_NAL_EOB_NUT   37u
#define AVD_HEVC_NAL_FD_NUT    38u
#define AVD_HEVC_NAL_SEI_PREFIX 39u
#define AVD_HEVC_NAL_SEI_SUFFIX 40u

/* H.265 slice types (matching V4L2_HEVC_SLICE_TYPE_*). */
#define AVD_HEVC_SLICE_B  0u
#define AVD_HEVC_SLICE_P  1u
#define AVD_HEVC_SLICE_I  2u

/* Limits. */
#define AVD_HEVC_MAX_VPS          16u
#define AVD_HEVC_MAX_SPS          16u
#define AVD_HEVC_MAX_PPS          64u
#define AVD_HEVC_MAX_STRPS        65u
#define AVD_HEVC_MAX_LT_SPS       32u
#define AVD_HEVC_MAX_DPB_REFS     16u
#define AVD_HEVC_MAX_SLOTS        18u /* 16 refs + 1 cur + 1 headroom */
#define AVD_HEVC_MAX_TILE_COLS    20u
#define AVD_HEVC_MAX_TILE_ROWS    22u
#define AVD_HEVC_MAX_ENTRY_POINTS 512u
#define AVD_HEVC_MAX_WIDTH      4096u
#define AVD_HEVC_MAX_HEIGHT     2304u

/* AVD quirk flags matching Glass/drivers/AppleAvd/AppleAvdIoctl.h. */
#define AVD_HEVC_QUIRK_LSR            (1u << 0)
#define AVD_HEVC_QUIRK_NO_PIPE_STATE  (1u << 1)
#define AVD_HEVC_QUIRK_V5_HEADER      (1u << 2)

struct avd_hevc_nalu {
    uint32_t off;                  /* byte offset of 2-byte NAL header in source */
    uint32_t len;                  /* EBSP length including 2-byte NAL header */
    uint8_t  nal_unit_type;        /* 0..63 */
    uint8_t  nuh_layer_id;         /* 0..63 */
    uint8_t  nuh_temporal_id_plus1;/* 1..7 */
};

/* Raster-ordered scaling lists matching v4l2_ctrl_hevc_scaling_matrix. */
struct avd_hevc_scaling_matrix {
    uint8_t list_4x4[6][16];
    uint8_t list_8x8[6][64];
    uint8_t list_16x16[6][64];
    uint8_t list_32x32[2][64];
    uint8_t dc_16x16[6];
    uint8_t dc_32x32[2];
};

struct avd_hevc_st_rps {
    uint8_t num_negative_pics;
    uint8_t num_positive_pics;
    int32_t delta_poc_s0[16];     /* strictly negative, ordered closest first */
    uint8_t used_by_curr_pic_s0[16];
    int32_t delta_poc_s1[16];     /* strictly positive, ordered closest first */
    uint8_t used_by_curr_pic_s1[16];
};

struct avd_hevc_sps {
    bool     valid;
    uint8_t  vps_id;
    uint8_t  max_sub_layers_minus1;
    uint8_t  sps_id;
    uint8_t  chroma_format_idc;
    bool     separate_colour_plane_flag;
    uint32_t pic_width_in_luma_samples;
    uint32_t pic_height_in_luma_samples;
    bool     conformance_window_flag;
    uint32_t crop_left;           /* in luma samples */
    uint32_t crop_right;
    uint32_t crop_top;
    uint32_t crop_bottom;
    uint32_t disp_w;
    uint32_t disp_h;

    uint8_t  bit_depth_luma_minus8;
    uint8_t  bit_depth_chroma_minus8;
    uint8_t  log2_max_pic_order_cnt_lsb_minus4;
    uint8_t  max_dec_pic_buffering_minus1;
    uint8_t  max_num_reorder_pics;

    uint8_t  log2_min_luma_coding_block_size_minus3;
    uint8_t  log2_diff_max_min_luma_coding_block_size;
    uint8_t  log2_min_luma_transform_block_size_minus2;
    uint8_t  log2_diff_max_min_luma_transform_block_size;
    uint8_t  max_transform_hierarchy_depth_inter;
    uint8_t  max_transform_hierarchy_depth_intra;

    bool     scaling_list_enabled;
    bool     scaling_list_data_present;
    struct avd_hevc_scaling_matrix scaling;

    bool     amp_enabled;
    bool     sample_adaptive_offset_enabled;
    bool     pcm_enabled;
    uint8_t  pcm_sample_bit_depth_luma_minus1;
    uint8_t  pcm_sample_bit_depth_chroma_minus1;
    uint8_t  log2_min_pcm_luma_coding_block_size_minus3;
    uint8_t  log2_diff_max_min_pcm_luma_coding_block_size;
    bool     pcm_loop_filter_disabled;

    uint8_t  num_short_term_ref_pic_sets;
    struct avd_hevc_st_rps st_rps[AVD_HEVC_MAX_STRPS];

    bool     long_term_ref_pics_present;
    uint8_t  num_long_term_ref_pics_sps;
    uint32_t lt_ref_pic_poc_lsb_sps[AVD_HEVC_MAX_LT_SPS];
    uint8_t  used_by_curr_pic_lt_sps[AVD_HEVC_MAX_LT_SPS];

    bool     sps_temporal_mvp_enabled;
    bool     strong_intra_smoothing_enabled;

    /* VUI metadata. */
    bool     vui_present;
    bool     vui_aspect_ratio_present;
    uint16_t sar_width;
    uint16_t sar_height;
    bool     vui_video_signal_present;
    bool     vui_full_range;
    bool     vui_colour_desc_present;
    uint8_t  vui_colour_primaries;
    uint8_t  vui_transfer_chars;
    uint8_t  vui_matrix_coeffs;
};

struct avd_hevc_pps {
    bool     valid;
    uint8_t  pps_id;
    uint8_t  sps_id;
    bool     dependent_slice_segments_enabled;
    bool     output_flag_present;
    uint8_t  num_extra_slice_header_bits;
    bool     sign_data_hiding_enabled;
    bool     cabac_init_present;
    uint8_t  num_ref_idx_l0_default_active_minus1;
    uint8_t  num_ref_idx_l1_default_active_minus1;
    int8_t   init_qp_minus26;
    bool     constrained_intra_pred;
    bool     transform_skip_enabled;
    bool     cu_qp_delta_enabled;
    uint8_t  diff_cu_qp_delta_depth;
    int8_t   pps_cb_qp_offset;
    int8_t   pps_cr_qp_offset;
    bool     pps_slice_chroma_qp_offsets_present;
    bool     weighted_pred;
    bool     weighted_bipred;
    bool     transquant_bypass_enabled;
    bool     tiles_enabled;
    bool     entropy_coding_sync_enabled;
    uint8_t  num_tile_columns_minus1;
    uint8_t  num_tile_rows_minus1;
    bool     uniform_spacing;
    uint16_t column_width_minus1[AVD_HEVC_MAX_TILE_COLS];
    uint16_t row_height_minus1[AVD_HEVC_MAX_TILE_ROWS];
    bool     loop_filter_across_tiles_enabled;
    bool     pps_loop_filter_across_slices_enabled;
    bool     deblocking_filter_control_present;
    bool     deblocking_filter_override_enabled;
    bool     pps_deblocking_filter_disabled;
    int8_t   pps_beta_offset_div2;
    int8_t   pps_tc_offset_div2;
    bool     pps_scaling_list_data_present;
    struct avd_hevc_scaling_matrix scaling;
    bool     lists_modification_present;
    uint8_t  log2_parallel_merge_level_minus2;
    bool     slice_segment_header_extension_present;
};

struct avd_hevc_pred_weight_table {
    uint8_t luma_log2_weight_denom;
    int8_t  delta_chroma_log2_weight_denom;
    int8_t  delta_luma_weight_l0[16];
    int16_t luma_offset_l0[16];
    int8_t  delta_chroma_weight_l0[16][2];
    int16_t chroma_offset_l0[16][2];
    int8_t  delta_luma_weight_l1[16];
    int16_t luma_offset_l1[16];
    int8_t  delta_chroma_weight_l1[16][2];
    int16_t chroma_offset_l1[16][2];
};

struct avd_hevc_slice_hdr {
    uint8_t  nal_unit_type;
    uint8_t  nuh_temporal_id_plus1;
    bool     is_rap;
    bool     is_idr;
    bool     is_bla;
    bool     is_cra;
    bool     first_slice_segment_in_pic;
    bool     no_output_of_prior_pics;
    uint8_t  pps_id;
    bool     dependent_slice_segment;
    uint32_t slice_segment_addr;

    uint8_t  slice_type;            /* AVD_HEVC_SLICE_{B,P,I} */
    bool     pic_output_flag;
    uint32_t slice_pic_order_cnt_lsb;

    struct avd_hevc_st_rps st_rps;
    uint8_t  num_long_term_sps;
    uint8_t  num_long_term_pics;
    uint32_t lt_poc_lsb[16];
    uint8_t  lt_used_by_curr[16];
    bool     lt_delta_poc_msb_present[16];
    uint32_t lt_delta_poc_msb_cycle[16];

    bool     slice_temporal_mvp_enabled;
    bool     slice_sao_luma;
    bool     slice_sao_chroma;
    uint8_t  num_ref_idx_l0_active_minus1;
    uint8_t  num_ref_idx_l1_active_minus1;
    bool     ref_pic_list_modification_flag_l0;
    uint8_t  list_entry_l0[16];
    bool     ref_pic_list_modification_flag_l1;
    uint8_t  list_entry_l1[16];
    bool     mvd_l1_zero;
    bool     cabac_init;
    bool     collocated_from_l0;
    uint8_t  collocated_ref_idx;
    struct avd_hevc_pred_weight_table pred_weight_table;
    uint8_t  five_minus_max_num_merge_cand;
    int8_t   slice_qp_delta;
    int8_t   slice_cb_qp_offset;
    int8_t   slice_cr_qp_offset;
    bool     deblocking_filter_disabled;
    int8_t   slice_beta_offset_div2;
    int8_t   slice_tc_offset_div2;
    bool     slice_loop_filter_across_slices_enabled;

    uint32_t num_entry_point_offsets;
    uint32_t entry_point_offsets[AVD_HEVC_MAX_ENTRY_POINTS]; /* byte lengths (minus1 + 1) */

    uint32_t data_byte_offset;      /* exact raw NAL byte offset of slice_segment_data */
    int32_t  slice_pic_order_cnt;   /* populated by DPB */
};

struct avd_hevc_dpb_slot {
    bool     in_use;
    bool     needed_for_output;
    bool     is_ref;
    bool     is_long_term;
    bool     is_intra;
    bool     is_idr;
    int32_t  poc;
    uint32_t poc_lsb;
    int64_t  pts;
    int64_t  dur;
    uint32_t coded_w;
    uint32_t coded_h;
    uint32_t disp_w;
    uint32_t disp_h;
    uint32_t crop_left;
    uint32_t crop_top;
    uint64_t comp_iova;
    uint64_t mv_iova;
};

struct avd_hevc_active_dpb_entry {
    int32_t  slot;
    int32_t  poc;
    bool     is_long_term;
    uint64_t comp_iova;
    uint64_t mv_iova;
};

struct avd_hevc_active_refs {
    uint8_t num_active;
    struct avd_hevc_active_dpb_entry dpb[AVD_HEVC_MAX_DPB_REFS];
    uint8_t ref_idx_l0[16]; /* index into dpb[] (or 0xff if missing) */
    uint8_t ref_idx_l1[16];
};

struct avd_hevc_comp {
    uint32_t offsets[4];
    uint32_t size;
};

struct avd_hevc_pic_layout {
    uint32_t coded_w;
    uint32_t coded_h;
    uint32_t buf_w;    /* align_up(coded_w, 64) */
    uint32_t buf_h;    /* align_up(coded_h, 16) */
    uint32_t y_stride; /* == buf_w * bps (bytes) */
    uint8_t  bit_depth; /* 8 (NV12) or 10 (P010) */
    uint32_t y_off;
    uint32_t uv_off;
    uint32_t comp_off;
    uint32_t mv_off;
    uint32_t mv_size;
    uint32_t total_bytes;
    struct avd_hevc_comp comp;
};

struct avd_hevc_scratch_layout {
    uint32_t ip_above_off;
    uint32_t mv_above_info_off;
    uint32_t lf_above_off;
    uint32_t lf_above_info_off;
    uint32_t az_above_off;
    uint32_t lf_left_off;
    uint32_t lf_left_info_off;
    uint32_t sw_left_off;
    uint32_t total_bytes;
};

#ifdef __cplusplus
}
#endif
