#ifndef BSP_AC_VCN_AV1_PARSE_H
#define BSP_AC_VCN_AV1_PARSE_H
#include <stdint.h>
#include "ac_vcn_dec.h"

struct ac_av1_seq {
    uint8_t profile, still_picture, reduced_still_picture_header;
    uint8_t timing_info_present_flag, equal_picture_interval;
    uint8_t decoder_model_info_present_flag, initial_display_delay_present_flag;
    uint8_t buffer_delay_length_minus1, buffer_removal_time_length_minus1, frame_presentation_time_length_minus1;
    uint8_t operating_points_cnt_minus1;
    uint16_t operating_point_idc[32];
    uint8_t seq_level_idx[32], seq_tier[32];
    uint8_t decoder_model_present_for_this_op[32];
    uint8_t initial_display_delay_present_for_this_op[32], initial_display_delay_minus1[32];
    uint32_t decoder_buffer_delay[32], encoder_buffer_delay[32];
    uint8_t low_delay_mode_flag[32];
    uint8_t frame_width_bits_minus1, frame_height_bits_minus1;
    uint32_t max_frame_width_minus1, max_frame_height_minus1;
    uint8_t frame_id_numbers_present_flag, delta_frame_id_length_minus2, additional_frame_id_length_minus1;
    uint8_t use_128x128_superblock, enable_filter_intra, enable_intra_edge_filter;
    uint8_t enable_interintra_compound, enable_masked_compound, enable_warped_motion, enable_dual_filter;
    uint8_t enable_order_hint, enable_jnt_comp, enable_ref_frame_mvs;
    uint8_t seq_choose_screen_content_tools, seq_force_screen_content_tools;
    uint8_t seq_choose_integer_mv, seq_force_integer_mv;
    uint8_t order_hint_bits_minus1;
    uint8_t enable_superres, enable_cdef, enable_restoration;
    uint8_t high_bitdepth, twelve_bit, monocrome, color_description_present_flag;
    uint8_t color_primaries, transfer_characteristics, matrix_coefficients, color_range;
    uint8_t subsampling_x, subsampling_y, chroma_sample_position, separate_uv_delta_q;
    uint8_t bit_depth, num_planes, film_grain_params_present;
};

struct ac_av1_ref {
    uint8_t valid, frame_type, bit_depth, subsampling_x, subsampling_y;
    uint32_t frame_id, order_hint;
    uint32_t upscaled_width, frame_width, frame_height, render_width, render_height;
    int8_t lf_ref_deltas[8], lf_mode_deltas[2];
    uint8_t feature_enabled[8][8];
    int16_t feature_value[8][8];
};

struct ac_av1_parse_state {
    struct ac_av1_seq seq;
    int have_seq;
    struct ac_av1_ref refs[8];
    int32_t gm_wmmat[8][6];
    uint8_t gm_type[8];
};

struct ac_av1_pkt {
    rvcn_dec_message_av1_t msg;
    uint32_t width, height, upscaled_width, render_width, render_height, chroma_height;
    uint32_t max_width, max_height;
    uint8_t bit_depth, ten_bit, mono_chrome, subsampling_x, subsampling_y, chroma_format;
    uint8_t show_existing, frame_to_show_map_idx, show_frame, showable_frame, frame_type;
    uint8_t refresh_frame_flags, error_resilient_mode, frame_is_intra, primary_ref_frame;
    uint8_t ref_frame_idx[7];
    uint8_t use_superres, superres_denom;
    uint8_t tile_size_bytes_minus1, tile_cols_log2, tile_rows_log2;
    uint8_t have_frame;
    uint32_t bs_offset, bs_size;
    uint32_t frame_header_bits;
    uint8_t apply_grain;
    uint8_t film_grain_update;
    uint8_t film_grain_ref_idx;
    uint8_t has_film_grain;
    rvcn_dec_film_grain_params_t film_grain;
};

int ac_av1_parse_packet(struct ac_av1_parse_state *st, const uint8_t *data, uint32_t size,
                        struct ac_av1_pkt *pkt);
void ac_av1_reset(struct ac_av1_parse_state *st);
#endif
