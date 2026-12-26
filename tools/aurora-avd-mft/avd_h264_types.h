/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * avd_h264_types.h - Pure-C11 H.264 bitstream, DPB, and Apple AVD Rev4 types.
 *
 * Derived from ITU-T H.264 and aurora-silicon/linux drivers/media/platform/apple/avd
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
#define AVD_H264_OK          0
#define AVD_H264_ERR_INVAL  (-22)
#define AVD_H264_ERR_NOSPC  (-28)
#define AVD_H264_ERR_NOTSUP (-95)
#define AVD_H264_ERR_OVER   (-75)

/* H.264 NAL unit types. */
#define AVD_H264_NAL_SLICE      1u
#define AVD_H264_NAL_DPA        2u
#define AVD_H264_NAL_DPB        3u
#define AVD_H264_NAL_DPC        4u
#define AVD_H264_NAL_IDR_SLICE  5u
#define AVD_H264_NAL_SEI        6u
#define AVD_H264_NAL_SPS        7u
#define AVD_H264_NAL_PPS        8u
#define AVD_H264_NAL_AUD        9u
#define AVD_H264_NAL_EOSEQ     10u
#define AVD_H264_NAL_EOSTREAM  11u
#define AVD_H264_NAL_FILLER    12u
#define AVD_H264_NAL_PREFIX    14u
#define AVD_H264_NAL_EXT_SLICE 20u

/* H.264 slice types (normalized mod 5). */
#define AVD_H264_SLICE_P  0u
#define AVD_H264_SLICE_B  1u
#define AVD_H264_SLICE_I  2u
#define AVD_H264_SLICE_SP 3u
#define AVD_H264_SLICE_SI 4u

/* Limits. */
#define AVD_H264_MAX_SPS        32u
#define AVD_H264_MAX_PPS       256u
#define AVD_H264_MAX_DPB_REFS   16u
#define AVD_H264_MAX_SLOTS      20u  /* 16 refs + 1 cur + 3 output headroom */
#define AVD_H264_REF_LIST_LEN   32u
#define AVD_H264_MAX_RPLM_OPS   33u
#define AVD_H264_MAX_MMCO_OPS   64u
#define AVD_H264_MAX_WIDTH    4096u
#define AVD_H264_MAX_HEIGHT   2304u

/* AVD quirk flags matching Glass/drivers/AppleAvd/AppleAvdIoctl.h. */
#define AVD_H264_QUIRK_LSR            (1u << 0)
#define AVD_H264_QUIRK_NO_PIPE_STATE  (1u << 1)
#define AVD_H264_QUIRK_MV_128         (1u << 4)

struct avd_h264_nalu {
    uint32_t off;           /* byte offset of NAL header byte in source buffer */
    uint32_t len;           /* EBSP length including NAL header byte */
    uint8_t  nal_ref_idc;   /* 0..3 */
    uint8_t  nal_unit_type; /* 1..31 */
};

struct avd_h264_scaling_matrix {
    uint8_t list_4x4[6][16];
    uint8_t list_8x8[6][64];
};

struct avd_h264_sps {
    bool     valid;
    uint8_t  profile_idc;
    uint8_t  constraint_set_flags; /* bits 7..2 = constraint_set0..5_flag */
    uint8_t  level_idc;
    uint8_t  sps_id;
    uint8_t  chroma_format_idc;
    uint8_t  bit_depth_luma_minus8;
    uint8_t  bit_depth_chroma_minus8;
    bool     separate_colour_plane;
    bool     qpprime_y_zero_transform_bypass;
    bool     seq_scaling_matrix_present;
    struct avd_h264_scaling_matrix scaling;

    uint8_t  log2_max_frame_num_minus4;
    uint8_t  pic_order_cnt_type;
    uint8_t  log2_max_pic_order_cnt_lsb_minus4;
    bool     delta_pic_order_always_zero;
    int32_t  offset_for_non_ref_pic;
    int32_t  offset_for_top_to_bottom_field;
    uint8_t  num_ref_frames_in_poc_cycle;
    int32_t  offset_for_ref_frame[256];

    uint8_t  max_num_ref_frames;
    bool     gaps_in_frame_num_allowed;
    uint32_t pic_width_in_mbs_minus1;
    uint32_t pic_height_in_map_units_minus1;
    bool     frame_mbs_only;
    bool     mb_adaptive_frame_field;
    bool     direct_8x8_inference;

    bool     frame_cropping;
    uint32_t crop_left;
    uint32_t crop_right;
    uint32_t crop_top;
    uint32_t crop_bottom;

    uint32_t coded_w;
    uint32_t coded_h;
    uint32_t disp_w;
    uint32_t disp_h;

    /* VUI metadata. */
    bool     vui_present;
    bool     vui_aspect_ratio_present;
    uint16_t sar_width;
    uint16_t sar_height;
    bool     vui_video_signal_present;
    uint8_t  vui_video_format;
    bool     vui_full_range;
    bool     vui_colour_desc_present;
    uint8_t  vui_colour_primaries;
    uint8_t  vui_transfer_chars;
    uint8_t  vui_matrix_coeffs;
    bool     vui_timing_present;
    uint32_t vui_num_units_in_tick;
    uint32_t vui_time_scale;
    bool     vui_fixed_frame_rate;
    bool     vui_bitstream_restriction_present;
    uint32_t vui_max_num_reorder_frames;
    uint32_t vui_max_dec_frame_buffering;
};

struct avd_h264_pps {
    bool     valid;
    uint8_t  pps_id;
    uint8_t  sps_id;
    bool     entropy_coding_mode; /* 1=CABAC, 0=CAVLC */
    bool     bottom_field_pic_order_in_frame_present;
    uint8_t  num_slice_groups_minus1;
    uint8_t  num_ref_idx_l0_default_active_minus1;
    uint8_t  num_ref_idx_l1_default_active_minus1;
    bool     weighted_pred;
    uint8_t  weighted_bipred_idc;
    int8_t   pic_init_qp_minus26;
    int8_t   pic_init_qs_minus26;
    int8_t   chroma_qp_index_offset;
    bool     deblocking_filter_control_present;
    bool     constrained_intra_pred;
    bool     redundant_pic_cnt_present;
    bool     transform_8x8_mode;
    bool     pic_scaling_matrix_present;
    bool     scaling_matrix_present; /* effective: SPS or PPS supplied custom matrix */
    struct avd_h264_scaling_matrix scaling;
    int8_t   second_chroma_qp_index_offset;
};

struct avd_h264_ref_mod_op {
    uint8_t  idc;   /* 0=sub_st, 1=add_st, 2=lt, 3=end */
    uint32_t value; /* abs_diff_pic_num_minus1 or long_term_pic_num */
};

struct avd_h264_mmco_op {
    uint8_t  op;      /* 0..6 */
    uint32_t arg1;    /* diff_pic_num_minus1 / lt_pic_num / max_lt_plus1 / lt_frame_idx */
    uint32_t arg2;    /* lt_frame_idx for op==3 */
};

struct avd_h264_weight_factors {
    int16_t luma_weight[AVD_H264_REF_LIST_LEN];
    int16_t luma_offset[AVD_H264_REF_LIST_LEN];
    int16_t chroma_weight[AVD_H264_REF_LIST_LEN][2];
    int16_t chroma_offset[AVD_H264_REF_LIST_LEN][2];
};

struct avd_h264_pred_weights {
    uint8_t luma_log2_weight_denom;
    uint8_t chroma_log2_weight_denom;
    struct avd_h264_weight_factors list[2];
};

struct avd_h264_slice_hdr {
    uint8_t  nal_ref_idc;
    uint8_t  nal_unit_type;
    bool     is_idr;
    uint32_t first_mb_in_slice;
    uint8_t  slice_type; /* AVD_H264_SLICE_{P,B,I} */
    uint8_t  pps_id;
    uint8_t  colour_plane_id;
    uint32_t frame_num;
    uint32_t idr_pic_id;
    uint32_t pic_order_cnt_lsb;
    int32_t  delta_pic_order_cnt_bottom;
    int32_t  delta_pic_order_cnt[2];
    uint32_t redundant_pic_cnt;
    bool     direct_spatial_mv_pred;
    uint8_t  num_ref_idx_l0_active_minus1;
    uint8_t  num_ref_idx_l1_active_minus1;

    bool     ref_mod_flag[2];
    uint8_t  ref_mod_count[2];
    struct avd_h264_ref_mod_op ref_mod[2][AVD_H264_MAX_RPLM_OPS];

    struct avd_h264_pred_weights weights;
    bool     pred_weights_present;

    bool     no_output_of_prior_pics;
    bool     long_term_reference;
    bool     adaptive_ref_pic_marking;
    uint8_t  mmco_count;
    struct avd_h264_mmco_op mmco[AVD_H264_MAX_MMCO_OPS];

    uint8_t  cabac_init_idc;
    int8_t   slice_qp_delta;
    uint8_t  disable_deblocking_filter_idc;
    int8_t   slice_alpha_c0_offset_div2;
    int8_t   slice_beta_offset_div2;

    uint32_t header_bit_size;
    uint32_t slice_data_off; /* byte offset from nal[0] */
    uint8_t  slice_bit_off;  /* bit offset (0 for CABAC, 0..7 for CAVLC) */
};

struct avd_h264_ref_entry {
    int      slot;       /* physical DPB slot index 0..AVD_H264_MAX_SLOTS-1, -1 invalid */
    uint8_t  hw_idx;     /* compacted index in AVD stream_refs table 0..15 */
    int32_t  poc;
    bool     is_long_term;
    bool     is_intra_only;
};

struct avd_h264_dpb_slot {
    bool     in_use;             /* allocated for current or pending/ref picture */
    bool     is_ref;             /* marked as short-term or long-term reference */
    bool     is_long_term;
    bool     needed_for_output;
    bool     is_idr;
    bool     is_intra_only;      /* true iff every slice in picture was I-slice */
    uint32_t frame_num;
    int32_t  frame_num_wrap;
    int32_t  pic_num;
    uint32_t long_term_frame_idx;
    uint32_t long_term_pic_num;
    int32_t  poc;
    uint64_t decode_order;
    int64_t  pts;
    int64_t  dur;
    uint32_t coded_w;
    uint32_t coded_h;
    uint32_t disp_w;
    uint32_t disp_h;
    uint32_t crop_left;
    uint32_t crop_right;
    uint32_t crop_top;
    uint32_t crop_bottom;
    uint64_t comp_iova;          /* base IOVA of compressed ref area (pic_iova + comp_off) */
    uint64_t mv_iova;            /* base IOVA of colocated MV buffer (pic_iova + mv_off) */
};

struct avd_h264_comp {
    uint32_t offsets[4];
    uint32_t size;
};

struct avd_h264_pic_layout {
    uint32_t coded_w;
    uint32_t coded_h;
    uint32_t y_stride;
    uint32_t y_off;
    uint32_t uv_off;
    uint32_t comp_off;
    struct avd_h264_comp comp;
    uint32_t mv_off;
    uint32_t mv_size;
    uint32_t total_bytes; /* 16 KiB aligned */
};

struct avd_h264_scratch_layout {
    uint32_t above_info_off;
    uint32_t pipe_state_off;
    uint32_t ip_above_off;
    uint32_t lf_above_off;
    uint32_t lf_above_info_off;
    uint32_t mv_above_info_off;
    uint32_t total_bytes; /* 16 KiB aligned */
};

#ifdef __cplusplus
}
#endif
