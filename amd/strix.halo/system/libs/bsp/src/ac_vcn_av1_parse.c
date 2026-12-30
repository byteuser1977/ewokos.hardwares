#include <string.h>
#include "ac_vcn_av1_parse.h"

#define AV1_NUM_REF_FRAMES 8
#define AV1_REFS_PER_FRAME 7
#define AV1_TOTAL_REFS 8
#define AV1_PRIMARY_REF_NONE 7
#define AV1_MAX_TILE_WIDTH 4096
#define AV1_MAX_TILE_AREA (4096*2304)
#define AV1_MAX_TILE_COLS 64
#define AV1_MAX_TILE_ROWS 64
#define AV1_SELECT_SCREEN_CONTENT_TOOLS 2
#define AV1_SELECT_INTEGER_MV 2
#define WARPEDMODEL_PREC_BITS 16
#define GM_TRANS_PREC_BITS 6
#define GM_ABS_TRANS_BITS 12
#define GM_ABS_TRANS_ONLY_BITS (GM_ABS_TRANS_BITS - GM_TRANS_PREC_BITS + 3)
#define GM_TRANS_PREC_DIFF (WARPEDMODEL_PREC_BITS - GM_TRANS_PREC_BITS)
#define GM_TRANS_ONLY_PREC_DIFF (WARPEDMODEL_PREC_BITS - 3)
#define GM_TRANS_DECODE_FACTOR (1 << GM_TRANS_PREC_DIFF)
#define GM_TRANS_ONLY_DECODE_FACTOR (1 << GM_TRANS_ONLY_PREC_DIFF)
#define GM_ALPHA_PREC_BITS 15
#define GM_ABS_ALPHA_BITS 12
#define GM_ALPHA_PREC_DIFF (WARPEDMODEL_PREC_BITS - GM_ALPHA_PREC_BITS)
#define GM_ALPHA_DECODE_FACTOR (1 << GM_ALPHA_PREC_DIFF)
#define GM_ALPHA_MAX (1 << GM_ABS_ALPHA_BITS)
#define SUBEXPFIN_K 3

struct abr { const uint8_t *p; uint32_t nbits, pos; int err; };
static uint32_t abr_u(struct abr *b, int n) {
    uint32_t v=0;
    if(n<=0) return 0;
    for(int i=0;i<n;i++) {
        if(b->pos >= b->nbits) { b->err=1; return 0; }
        v=(v<<1) | ((b->p[b->pos>>3] >> (7-(b->pos&7))) & 1u);
        b->pos++;
    }
    return v;
}
static int abr_bit(struct abr *b) { return (int)abr_u(b,1); }
static int32_t abr_s(struct abr *b, int n) {
    uint32_t v=abr_u(b,n);
    if(n<32 && (v & (1u<<(n-1)))) v |= ~((1u<<n)-1u);
    return (int32_t)v;
}
static uint32_t abr_uvlc(struct abr *b) {
    uint32_t z=0;
    while(z<32 && !abr_bit(b)) z++;
    if(b->err) return 0;
    if(z>=32) { b->err=1; return 0; }
    return abr_u(b,(int)z) + ((1u<<z)-1u);
}
static uint32_t abr_ns(struct abr *b, uint32_t n) {
    if(n<=1) return 0;
    int w=32-__builtin_clz(n-1)+1; /* floor(log2(n))+1 */
    uint32_t m=(1u<<w)-n;
    uint32_t v=abr_u(b,w-1);
    if(v<m) return v;
    return (v<<1)-m+abr_u(b,1);
}
static uint32_t abr_inc(struct abr *b, uint32_t rmin, uint32_t rmax) {
    uint32_t v=rmin;
    while(v<rmax && abr_bit(b)) v++;
    return v;
}
static uint32_t abr_subexp(struct abr *b, uint32_t range_max) {
    if(range_max<=1) return 0;
    uint32_t max_len=31-__builtin_clz(range_max-1)-3;
    uint32_t len=abr_inc(b,0,max_len);
    uint32_t range_bits, range_offset;
    if(len) { range_bits=2+len; range_offset=1u<<range_bits; }
    else { range_bits=3; range_offset=0; }
    uint32_t value;
    if(len<max_len) value=abr_u(b,(int)range_bits);
    else value=abr_ns(b,range_max-range_offset);
    return value+range_offset;
}
static uint16_t inv_recenter_nonneg(uint16_t r,uint16_t v) {
    if(v > (uint16_t)(r<<1)) return v;
    if((v&1)==0) return (uint16_t)((v>>1)+r);
    return (uint16_t)(r-((v+1)>>1));
}
static uint16_t inv_recenter_finite_nonneg(uint16_t n,uint16_t r,uint16_t v) {
    if((r<<1)<=n) return inv_recenter_nonneg(r,v);
    return (uint16_t)(n-1-inv_recenter_nonneg(n-1-r,v));
}
static int32_t abr_signed_refsubexp(struct abr *b, int n, int k, int ref) {
    int scaled_n=2*n-1;
    uint16_t ref_scaled=(uint16_t)(ref+n-1);
    int16_t v=(int16_t)abr_subexp(b,(uint32_t)scaled_n);
    uint16_t r=inv_recenter_finite_nonneg((uint16_t)scaled_n,ref_scaled,(uint16_t)v);
    return (int32_t)r - n + 1;
}
static int tile_log2(int blksize,int target) { int k=0; while((blksize<<k)<target) k++; return k; }
static int relative_dist(const struct ac_av1_seq *seq, unsigned a, unsigned bb) {
    if(!seq->enable_order_hint) return 0;
    unsigned diff=a-bb, m=1u<<seq->order_hint_bits_minus1;
    diff=(diff & (m-1u))-(diff & m);
    return (int)diff;
}

void ac_av1_reset(struct ac_av1_parse_state *st) {
    memset(st,0,sizeof(*st));
    for(int i=0;i<8;i++) {
        st->gm_wmmat[i][2]=1<<16; st->gm_wmmat[i][5]=1<<16;
    }
}

static uint32_t read_delta_q(struct abr *b) {
    if(abr_bit(b)) return (uint32_t)abr_s(b,7);
    return 0;
}

static int parse_color_config(struct abr *b, struct ac_av1_seq *s) {
    s->high_bitdepth=(uint8_t)abr_bit(b);
    if(s->profile==2 && s->high_bitdepth) {
        s->twelve_bit=(uint8_t)abr_bit(b);
        s->bit_depth=s->twelve_bit?12:10;
    } else s->bit_depth=s->high_bitdepth?10:8;
    if(s->profile==1) s->monocrome=0; else s->monocrome=(uint8_t)abr_bit(b);
    s->num_planes=s->monocrome?1:3;
    s->color_description_present_flag=(uint8_t)abr_bit(b);
    if(s->color_description_present_flag) {
        s->color_primaries=(uint8_t)abr_u(b,8);
        s->transfer_characteristics=(uint8_t)abr_u(b,8);
        s->matrix_coefficients=(uint8_t)abr_u(b,8);
    } else {
        s->color_primaries=2; s->transfer_characteristics=2; s->matrix_coefficients=2;
    }
    if(s->monocrome) {
        s->color_range=(uint8_t)abr_bit(b);
        s->subsampling_x=1; s->subsampling_y=1;
        s->chroma_sample_position=0; s->separate_uv_delta_q=0;
    } else if(s->color_primaries==1 && s->transfer_characteristics==13 && s->matrix_coefficients==0) {
        s->color_range=1; s->subsampling_x=0; s->subsampling_y=0;
        s->separate_uv_delta_q=(uint8_t)abr_bit(b);
    } else {
        s->color_range=(uint8_t)abr_bit(b);
        if(s->profile==0) { s->subsampling_x=1; s->subsampling_y=1; }
        else if(s->profile==1) { s->subsampling_x=0; s->subsampling_y=0; }
        else {
            if(s->bit_depth==12) {
                s->subsampling_x=(uint8_t)abr_bit(b);
                if(s->subsampling_x) s->subsampling_y=(uint8_t)abr_bit(b); else s->subsampling_y=0;
            } else { s->subsampling_x=1; s->subsampling_y=0; }
        }
        if(s->subsampling_x && s->subsampling_y)
            s->chroma_sample_position=(uint8_t)abr_u(b,2);
        s->separate_uv_delta_q=(uint8_t)abr_bit(b);
    }
    return b->err?-1:0;
}

static int parse_sequence_header(struct abr *b, struct ac_av1_seq *s) {
    memset(s,0,sizeof(*s));
    s->profile=(uint8_t)abr_u(b,3);
    s->still_picture=(uint8_t)abr_bit(b);
    s->reduced_still_picture_header=(uint8_t)abr_bit(b);
    if(s->reduced_still_picture_header) {
        s->timing_info_present_flag=0; s->decoder_model_info_present_flag=0;
        s->initial_display_delay_present_flag=0; s->operating_points_cnt_minus1=0;
        s->operating_point_idc[0]=0;
        s->seq_level_idx[0]=(uint8_t)abr_u(b,5);
        s->seq_tier[0]=0; s->decoder_model_present_for_this_op[0]=0;
        s->initial_display_delay_present_for_this_op[0]=0;
    } else {
        s->timing_info_present_flag=(uint8_t)abr_bit(b);
        if(s->timing_info_present_flag) {
            abr_u(b,32); abr_u(b,32);
            s->equal_picture_interval=(uint8_t)abr_bit(b);
            if(s->equal_picture_interval) abr_uvlc(b);
            s->decoder_model_info_present_flag=(uint8_t)abr_bit(b);
            if(s->decoder_model_info_present_flag) {
                s->buffer_delay_length_minus1=(uint8_t)abr_u(b,5);
                abr_u(b,32);
                s->buffer_removal_time_length_minus1=(uint8_t)abr_u(b,5);
                s->frame_presentation_time_length_minus1=(uint8_t)abr_u(b,5);
            }
        }
        s->initial_display_delay_present_flag=(uint8_t)abr_bit(b);
        s->operating_points_cnt_minus1=(uint8_t)abr_u(b,5);
        for(int i=0;i<=s->operating_points_cnt_minus1 && i<32;i++) {
            s->operating_point_idc[i]=(uint16_t)abr_u(b,12);
            s->seq_level_idx[i]=(uint8_t)abr_u(b,5);
            if(s->seq_level_idx[i]>7) s->seq_tier[i]=(uint8_t)abr_bit(b);
            if(s->decoder_model_info_present_flag) {
                s->decoder_model_present_for_this_op[i]=(uint8_t)abr_bit(b);
                if(s->decoder_model_present_for_this_op[i]) {
                    int n=s->buffer_delay_length_minus1+1;
                    s->decoder_buffer_delay[i]=abr_u(b,n);
                    s->encoder_buffer_delay[i]=abr_u(b,n);
                    s->low_delay_mode_flag[i]=(uint8_t)abr_bit(b);
                }
            }
            if(s->initial_display_delay_present_flag) {
                s->initial_display_delay_present_for_this_op[i]=(uint8_t)abr_bit(b);
                if(s->initial_display_delay_present_for_this_op[i])
                    s->initial_display_delay_minus1[i]=(uint8_t)abr_u(b,4);
            }
        }
    }
    s->frame_width_bits_minus1=(uint8_t)abr_u(b,4);
    s->frame_height_bits_minus1=(uint8_t)abr_u(b,4);
    s->max_frame_width_minus1=abr_u(b,s->frame_width_bits_minus1+1);
    s->max_frame_height_minus1=abr_u(b,s->frame_height_bits_minus1+1);
    if(s->reduced_still_picture_header) s->frame_id_numbers_present_flag=0;
    else s->frame_id_numbers_present_flag=(uint8_t)abr_bit(b);
    if(s->frame_id_numbers_present_flag) {
        s->delta_frame_id_length_minus2=(uint8_t)abr_u(b,4);
        s->additional_frame_id_length_minus1=(uint8_t)abr_u(b,3);
    }
    s->use_128x128_superblock=(uint8_t)abr_bit(b);
    s->enable_filter_intra=(uint8_t)abr_bit(b);
    s->enable_intra_edge_filter=(uint8_t)abr_bit(b);
    if(s->reduced_still_picture_header) {
        s->enable_interintra_compound=0; s->enable_masked_compound=0;
        s->enable_warped_motion=0; s->enable_dual_filter=0;
        s->enable_order_hint=0; s->enable_jnt_comp=0; s->enable_ref_frame_mvs=0;
        s->seq_force_screen_content_tools=AV1_SELECT_SCREEN_CONTENT_TOOLS;
        s->seq_force_integer_mv=AV1_SELECT_INTEGER_MV;
    } else {
        s->enable_interintra_compound=(uint8_t)abr_bit(b);
        s->enable_masked_compound=(uint8_t)abr_bit(b);
        s->enable_warped_motion=(uint8_t)abr_bit(b);
        s->enable_dual_filter=(uint8_t)abr_bit(b);
        s->enable_order_hint=(uint8_t)abr_bit(b);
        if(s->enable_order_hint) {
            s->enable_jnt_comp=(uint8_t)abr_bit(b);
            s->enable_ref_frame_mvs=(uint8_t)abr_bit(b);
        }
        s->seq_choose_screen_content_tools=(uint8_t)abr_bit(b);
        if(s->seq_choose_screen_content_tools)
            s->seq_force_screen_content_tools=AV1_SELECT_SCREEN_CONTENT_TOOLS;
        else s->seq_force_screen_content_tools=(uint8_t)abr_bit(b);
        if(s->seq_force_screen_content_tools>0) {
            s->seq_choose_integer_mv=(uint8_t)abr_bit(b);
            if(s->seq_choose_integer_mv) s->seq_force_integer_mv=AV1_SELECT_INTEGER_MV;
            else s->seq_force_integer_mv=(uint8_t)abr_bit(b);
        } else s->seq_force_integer_mv=AV1_SELECT_INTEGER_MV;
        if(s->enable_order_hint) s->order_hint_bits_minus1=(uint8_t)abr_u(b,3);
    }
    s->enable_superres=(uint8_t)abr_bit(b);
    s->enable_cdef=(uint8_t)abr_bit(b);
    s->enable_restoration=(uint8_t)abr_bit(b);
    if(parse_color_config(b,s)!=0) return -1;
    s->film_grain_params_present=(uint8_t)abr_bit(b);
    return b->err?-1:0;
}

static void set_frame_refs(const struct ac_av1_seq *seq, const struct ac_av1_ref *refs,
        const struct ac_av1_ref *refs_local, int last_idx, int golden_idx, int order_hint,
        uint8_t ref_frame_idx[7]) {
    const int ref_frame_list[6]={4,5,3,6,7,2}; /* AV1_REF_FRAME_LAST2..ALTREF mapped? use enum */
    /* enum: INTRA=0,LAST=1,LAST2=2,LAST3=3,GOLDEN=4,BWDREF=5,ALTREF2=6,ALTREF=7 */
    const int list[5]={2,3,5,6,7};
    int8_t idx[7]; for(int i=0;i<7;i++) idx[i]=-1;
    idx[0]=last_idx; idx[3]=golden_idx;
    uint8_t used[8]={0}; used[last_idx]=1; used[golden_idx]=1;
    int cur_hint=1<<seq->order_hint_bits_minus1;
    int shifted[8];
    for(int i=0;i<8;i++) shifted[i]=cur_hint+relative_dist(seq,refs[i].order_hint,order_hint);
    int latest=shifted[last_idx], earliest=shifted[golden_idx];
    int ref=-1;
    for(int i=0;i<8;i++) if(!used[i] && shifted[i]>=cur_hint && (ref<0 || shifted[i]>=latest)) { ref=i; latest=shifted[i]; }
    if(ref>=0) { idx[6]=ref; used[ref]=1; } /* ALTREF frame index 7 -> idx6 */
    ref=-1;
    for(int i=0;i<8;i++) if(!used[i] && shifted[i]>=cur_hint && (ref<0 || shifted[i]<earliest)) { ref=i; earliest=shifted[i]; }
    if(ref>=0) { idx[4]=ref; used[ref]=1; } /* BWDREF frame5 -> idx4 */
    ref=-1;
    for(int i=0;i<8;i++) if(!used[i] && shifted[i]>=cur_hint && (ref<0 || shifted[i]<earliest)) { ref=i; earliest=shifted[i]; }
    if(ref>=0) { idx[5]=ref; used[ref]=1; } /* ALTREF2 frame6 -> idx5 */
    for(int k=0;k<5;k++) {
        int rf=list[k];
        int pos=rf-1;
        if(idx[pos]<0) {
            ref=-1;
            for(int j=0;j<8;j++) if(!used[j] && shifted[j]<cur_hint && (ref<0 || shifted[j]>=latest)) { ref=j; latest=shifted[j]; }
            if(ref>=0) { idx[pos]=ref; used[ref]=1; }
        }
    }
    ref=-1;
    for(int i=0;i<8;i++) if(ref<0 || shifted[i]<earliest) { ref=i; earliest=shifted[i]; }
    for(int i=0;i<7;i++) {
        if(idx[i]<0) idx[i]=ref;
        ref_frame_idx[i]=(uint8_t)idx[i];
    }
    (void)ref_frame_list; (void)refs_local;
}

static int parse_superres(struct abr *b, const struct ac_av1_seq *seq, uint8_t *use_superres,
        uint8_t *denom, uint32_t *frame_w, uint32_t *upscaled_w) {
    *upscaled_w=*frame_w;
    if(seq->enable_superres) *use_superres=(uint8_t)abr_bit(b); else *use_superres=0;
    if(*use_superres) {
        uint8_t coded=(uint8_t)abr_u(b,3);
        *denom=(uint8_t)(coded+9);
    } else *denom=8;
    *frame_w=(*upscaled_w*8u + *denom/2u)/ *denom;
    return b->err?-1:0;
}

static int parse_frame_size(struct abr *b, const struct ac_av1_seq *seq, int override,
        uint32_t *frame_w, uint32_t *frame_h, uint8_t *use_superres, uint8_t *denom, uint32_t *upscaled_w) {
    if(override) {
        *frame_w=abr_u(b,seq->frame_width_bits_minus1+1)+1u;
        *frame_h=abr_u(b,seq->frame_height_bits_minus1+1)+1u;
    } else {
        *frame_w=seq->max_frame_width_minus1+1u;
        *frame_h=seq->max_frame_height_minus1+1u;
    }
    return parse_superres(b,seq,use_superres,denom,frame_w,upscaled_w);
}

static int parse_render_size(struct abr *b, uint32_t frame_w, uint32_t frame_h,
        uint32_t *render_w, uint32_t *render_h) {
    int diff=abr_bit(b);
    if(diff) {
        *render_w=abr_u(b,16)+1u;
        *render_h=abr_u(b,16)+1u;
    } else { *render_w=frame_w; *render_h=frame_h; }
    return b->err?-1:0;
}

static int parse_tile_info(struct abr *b, const struct ac_av1_seq *seq,
        uint32_t frame_w, uint32_t frame_h, struct ac_av1_pkt *pkt) {
    rvcn_dec_message_av1_t *m=&pkt->msg;
    int mi_cols=2*((frame_w+7)>>3);
    int mi_rows=2*((frame_h+7)>>3);
    int sb_cols=seq->use_128x128_superblock?((mi_cols+31)>>5):((mi_cols+15)>>4);
    int sb_rows=seq->use_128x128_superblock?((mi_rows+31)>>5):((mi_rows+15)>>4);
    int sb_shift=seq->use_128x128_superblock?5:4;
    int sb_size=sb_shift+2;
    int max_tile_width_sb=AV1_MAX_TILE_WIDTH>>sb_size;
    int max_tile_area_sb=AV1_MAX_TILE_AREA>>(2*sb_size);
    int min_log2_tile_cols=tile_log2(max_tile_width_sb,sb_cols);
    int max_log2_tile_cols=tile_log2(1, sb_cols<AV1_MAX_TILE_COLS?sb_cols:AV1_MAX_TILE_COLS);
    int max_log2_tile_rows=tile_log2(1, sb_rows<AV1_MAX_TILE_ROWS?sb_rows:AV1_MAX_TILE_ROWS);
    int min_log2_tiles=min_log2_tile_cols;
    int alt=tile_log2(max_tile_area_sb,sb_rows*sb_cols);
    if(alt>min_log2_tiles) min_log2_tiles=alt;
    int uniform=abr_bit(b);
    int tile_cols=0, tile_rows=0, tile_cols_log2=0, tile_rows_log2=0;
    if(uniform) {
        tile_cols_log2=(int)abr_inc(b,(uint32_t)min_log2_tile_cols,(uint32_t)max_log2_tile_cols);
        int tile_width_sb=(sb_cols+(1<<tile_cols_log2)-1)>>tile_cols_log2;
        int j=0;
        for(int off=0; off<sb_cols && j<64; off+=tile_width_sb) {
            m->tile_col_start_sb[j++]=(uint32_t)off;
        }
        tile_cols=(sb_cols+tile_width_sb-1)/tile_width_sb;
        m->tile_col_start_sb[tile_cols]=(uint32_t)sb_cols;
        int min_log2_tile_rows=min_log2_tiles-tile_cols_log2;
        if(min_log2_tile_rows<0) min_log2_tile_rows=0;
        tile_rows_log2=(int)abr_inc(b,(uint32_t)min_log2_tile_rows,(uint32_t)max_log2_tile_rows);
        int tile_height_sb=(sb_rows+(1<<tile_rows_log2)-1)>>tile_rows_log2;
        j=0;
        for(int off=0; off<sb_rows && j<64; off+=tile_height_sb) m->tile_row_start_sb[j++]=(uint32_t)off;
        tile_rows=(sb_rows+tile_height_sb-1)/tile_height_sb;
        m->tile_row_start_sb[tile_rows]=(uint32_t)sb_rows;
    } else {
        int widest=0, start=0, i=0;
        for(i=0; start<sb_cols && i<64; i++) {
            m->tile_col_start_sb[i]=(uint32_t)start;
            int max_width=sb_cols-start; if(max_width>max_tile_width_sb) max_width=max_tile_width_sb;
            int size=(int)abr_ns(b,(uint32_t)max_width)+1;
            if(size>widest) widest=size;
            start+=size;
        }
        tile_cols=i;
        tile_cols_log2=tile_log2(1,i);
        m->tile_col_start_sb[tile_cols]=(uint32_t)sb_cols;
        if(min_log2_tiles>0) max_tile_area_sb=(sb_rows*sb_cols)>>(min_log2_tiles+1);
        else max_tile_area_sb=sb_rows*sb_cols;
        int max_tile_height=max_tile_area_sb/(widest?widest:1);
        if(max_tile_height<1) max_tile_height=1;
        start=0; i=0;
        for(i=0; start<sb_rows && i<64; i++) {
            m->tile_row_start_sb[i]=(uint32_t)start;
            int max_height=sb_rows-start; if(max_height>max_tile_height) max_height=max_tile_height;
            int size=(int)abr_ns(b,(uint32_t)max_height)+1;
            start+=size;
        }
        tile_rows=i;
        tile_rows_log2=tile_log2(1,i);
        m->tile_row_start_sb[tile_rows]=(uint32_t)sb_rows;
    }
    int context_update_tile_id=0;
    int tile_size_bytes_minus1=0;
    if(tile_cols_log2>0 || tile_rows_log2>0) {
        context_update_tile_id=(int)abr_u(b,tile_cols_log2+tile_rows_log2);
        tile_size_bytes_minus1=(int)abr_u(b,2);
    }
    m->tile_cols=(unsigned char)tile_cols;
    m->tile_rows=(unsigned char)tile_rows;
    m->context_update_tile_id=(unsigned)context_update_tile_id;
    pkt->tile_size_bytes_minus1=(uint8_t)tile_size_bytes_minus1;
    pkt->tile_cols_log2=(uint8_t)tile_cols_log2;
    pkt->tile_rows_log2=(uint8_t)tile_rows_log2;
    return b->err?-1:0;
}

static int parse_quantization(struct abr *b, const struct ac_av1_seq *seq, rvcn_dec_message_av1_t *m, int *using_qmatrix_out) {
    m->base_qindex=(unsigned char)abr_u(b,8);
    m->y_dc_delta_q=(signed char)read_delta_q(b);
    if(seq->num_planes>1) {
        int diff_uv=seq->separate_uv_delta_q?abr_bit(b):0;
        m->u_dc_delta_q=(signed char)read_delta_q(b);
        m->u_ac_delta_q=(signed char)read_delta_q(b);
        if(diff_uv) {
            m->v_dc_delta_q=(signed char)read_delta_q(b);
            m->v_ac_delta_q=(signed char)read_delta_q(b);
        } else {
            m->v_dc_delta_q=m->u_dc_delta_q; m->v_ac_delta_q=m->u_ac_delta_q;
        }
    }
    int using_qmatrix=abr_bit(b);
    if(using_qmatrix_out) *using_qmatrix_out=using_qmatrix;
    if(using_qmatrix) {
        m->qm_y=(signed char)abr_u(b,4);
        m->qm_u=(signed char)abr_u(b,4);
        if(seq->separate_uv_delta_q) m->qm_v=(signed char)abr_u(b,4);
        else m->qm_v=m->qm_u;
    } else {
        m->qm_y=(signed char)0xff; m->qm_u=(signed char)0xff; m->qm_v=(signed char)0xff;
    }
    return b->err?-1:0;
}

static int parse_segmentation(struct abr *b, struct ac_av1_parse_state *st,
        struct ac_av1_pkt *pkt, int primary_ref, const uint8_t ref_frame_idx[7],
        uint8_t feature_enabled[8][8], int16_t feature_value[8][8],
        int *seg_update_map, int *seg_temporal_update, int *seg_update_data) {
    static const uint8_t bits[8]={8,6,6,6,6,3,0,0};
    static const uint8_t sign[8]={1,1,1,1,1,0,0,0};
    int enabled=abr_bit(b);
    pkt->msg.frame_header_flags &= ~0u;
    int update_map=0,temporal=0,update_data=0;
    memset(feature_enabled,0,sizeof(uint8_t)*64);
    memset(feature_value,0,sizeof(int16_t)*64);
    const uint8_t *ref_en=NULL; const int16_t *ref_val=NULL;
    if(primary_ref!=AV1_PRIMARY_REF_NONE) {
        int slot=ref_frame_idx[primary_ref];
        if(slot<8) { ref_en=&st->refs[slot].feature_enabled[0][0]; ref_val=&st->refs[slot].feature_value[0][0]; }
    }
    if(enabled) {
        if(primary_ref==AV1_PRIMARY_REF_NONE) {
            update_map=1; temporal=0; update_data=1;
        } else {
            update_map=abr_bit(b);
            if(update_map) temporal=abr_bit(b); else temporal=0;
            update_data=abr_bit(b);
        }
        for(int i=0;i<8;i++) for(int j=0;j<8;j++) {
            if(update_data) {
                int en=abr_bit(b);
                feature_enabled[i][j]=(uint8_t)en;
                if(en && bits[j]>0) {
                    if(sign[j]) feature_value[i][j]=(int16_t)abr_s(b,1+bits[j]);
                    else feature_value[i][j]=(int16_t)abr_u(b,bits[j]);
                } else feature_value[i][j]=0;
            } else if(ref_en && ref_val) {
                feature_enabled[i][j]=ref_en[i*8+j];
                feature_value[i][j]=ref_val[i*8+j];
            }
        }
    }
    pkt->msg.frame_header_flags |= (unsigned)enabled<<25;
    pkt->msg.frame_header_flags |= (unsigned)update_map<<26;
    pkt->msg.frame_header_flags |= (unsigned)temporal<<27;
    if(seg_update_map) *seg_update_map=update_map;
    if(seg_temporal_update) *seg_temporal_update=temporal;
    if(seg_update_data) *seg_update_data=update_data;
    pkt->msg.preskip_segid=0; pkt->msg.last_active_segid=0;
    for(int i=0;i<8;i++) {
        pkt->msg.feature_mask[i]=0;
        for(int j=0;j<8;j++) {
            pkt->msg.feature_data[i][j]=feature_value[i][j];
            if(feature_enabled[i][j]) {
                pkt->msg.feature_mask[i]|=(uint8_t)(1u<<j);
                pkt->msg.last_active_segid=(uint8_t)i;
                if(j>=5) pkt->msg.preskip_segid=1;
            }
        }
    }
    int seg_lossless=0;
    for(int i=0;i<8;i++) {
        int qindex;
        if(feature_enabled[i][0]) {
            qindex=pkt->msg.base_qindex+feature_value[i][0];
            if(qindex<0) qindex=0; if(qindex>255) qindex=255;
        } else qindex=pkt->msg.base_qindex;
        if(!enabled) qindex=pkt->msg.base_qindex;
        if(qindex==0 && pkt->msg.y_dc_delta_q==0 && pkt->msg.u_dc_delta_q==0 &&
           pkt->msg.v_dc_delta_q==0 && pkt->msg.u_ac_delta_q==0 && pkt->msg.v_ac_delta_q==0)
            seg_lossless |= (1<<i);
    }
    pkt->msg.seg_lossless_flag=(unsigned char)seg_lossless;
    return b->err?-1:0;
}

static int parse_delta_q(struct abr *b, int base_q, int *present, int *res) {
    if(base_q>0) *present=abr_bit(b); else *present=0;
    if(*present) *res=(int)abr_u(b,2); else *res=0;
    return b->err?-1:0;
}

static int parse_delta_lf(struct abr *b, int dq_present, int allow_intrabc,
        int *present, int *res, int *multi) {
    if(dq_present) {
        if(!allow_intrabc) *present=abr_bit(b); else *present=0;
        if(*present) { *res=(int)abr_u(b,2); *multi=abr_bit(b); }
        else { *res=0; *multi=0; }
    } else { *present=0; *res=0; *multi=0; }
    return b->err?-1:0;
}

static int parse_loop_filter(struct abr *b, struct ac_av1_parse_state *st,
        struct ac_av1_pkt *pkt, int coded_lossless, int allow_intrabc,
        int primary_ref, const uint8_t ref_frame_idx[7],
        int8_t lf_ref[8], int8_t lf_mode[2]) {
    static const int8_t def_ref[8]={1,0,0,0,-1,0,-1,-1};
    static const int8_t def_mode[2]={0,0};
    rvcn_dec_message_av1_t *m=&pkt->msg;
    int enabled=0, update=0;
    if(coded_lossless || allow_intrabc) {
        m->filter_level[0]=0; m->filter_level[1]=0; m->filter_level_u=0; m->filter_level_v=0;
        m->sharpness_level=0;
        memcpy(lf_ref,def_ref,8); memcpy(lf_mode,def_mode,2);
    } else {
        m->filter_level[0]=(unsigned char)abr_u(b,6);
        m->filter_level[1]=(unsigned char)abr_u(b,6);
        m->filter_level_u=0; m->filter_level_v=0;
        if(st->seq.num_planes>1 && (m->filter_level[0]||m->filter_level[1])) {
            m->filter_level_u=(unsigned char)abr_u(b,6);
            m->filter_level_v=(unsigned char)abr_u(b,6);
        }
        m->sharpness_level=(unsigned char)abr_u(b,3);
        enabled=abr_bit(b);
        if(enabled) {
            update=abr_bit(b);
            const int8_t *rr=def_ref, *rm=def_mode;
            if(primary_ref!=AV1_PRIMARY_REF_NONE) {
                int slot=ref_frame_idx[primary_ref];
                if(slot<8) { rr=st->refs[slot].lf_ref_deltas; rm=st->refs[slot].lf_mode_deltas; }
            }
            for(int i=0;i<8;i++) {
                if(update && abr_bit(b)) lf_ref[i]=(int8_t)abr_s(b,7);
                else lf_ref[i]=rr[i];
            }
            for(int i=0;i<2;i++) {
                if(update && abr_bit(b)) lf_mode[i]=(int8_t)abr_s(b,7);
                else lf_mode[i]=rm[i];
            }
        } else {
            memcpy(lf_ref,def_ref,8); memcpy(lf_mode,def_mode,2);
        }
    }
    m->frame_header_flags |= (unsigned)enabled<<20;
    m->frame_header_flags |= (unsigned)update<<21;
    for(int i=0;i<8;i++) m->ref_deltas[i]=lf_ref[i];
    for(int i=0;i<2;i++) m->mode_deltas[i]=lf_mode[i];
    return b->err?-1:0;
}

static int parse_cdef(struct abr *b, const struct ac_av1_seq *seq, rvcn_dec_message_av1_t *m,
        int coded_lossless, int allow_intrabc) {
    if(coded_lossless || allow_intrabc || !seq->enable_cdef) {
        m->cdef_damping=0; m->cdef_bits=0;
        for(int i=0;i<16;i++) { m->cdef_strengths[i]=0; m->cdef_uv_strengths[i]=0; }
        return 0;
    }
    m->cdef_damping=(unsigned char)(abr_u(b,2)+3);
    int bits=(int)abr_u(b,2);
    m->cdef_bits=(unsigned char)bits;
    for(int i=0;i<(1<<bits);i++) {
        unsigned yp=abr_u(b,4), ys=abr_u(b,2);
        m->cdef_strengths[i]=(unsigned short)((yp<<2) | ys);
        if(seq->num_planes>1) {
            unsigned up=abr_u(b,4), us=abr_u(b,2);
            m->cdef_uv_strengths[i]=(unsigned short)((up<<2) | us);
        }
    }
    return b->err?-1:0;
}

static int parse_lr(struct abr *b, const struct ac_av1_seq *seq, rvcn_dec_message_av1_t *m,
        int all_lossless, int allow_intrabc) {
    for(int i=0;i<3;i++) m->log2_restoration_unit_size_minus5[i]=3;
    for(int i=0;i<3;i++) m->frame_restoration_type[i]=0;
    if(all_lossless || allow_intrabc || !seq->enable_restoration) return 0;
    int uses_lr=0, uses_chroma_lr=0;
    static const unsigned char lr_remap[4]={0,3,1,2};
    for(int i=0;i<seq->num_planes;i++) {
        int raw=(int)abr_u(b,2);
        int t=lr_remap[raw];
        m->frame_restoration_type[i]=(unsigned char)t;
        if(t!=0) { uses_lr=1; if(i>0) uses_chroma_lr=1; }
    }
    if(uses_lr) {
        int lr_unit_shift=0;
        if(seq->use_128x128_superblock) lr_unit_shift=(int)abr_inc(b,1,2);
        else lr_unit_shift=(int)abr_inc(b,0,2);
        int lr_uv_shift=0;
        if(seq->subsampling_x && seq->subsampling_y && uses_chroma_lr) lr_uv_shift=abr_bit(b);
        int lu=1+lr_unit_shift;
        if(lu<0) lu=0;
        m->log2_restoration_unit_size_minus5[0]=(unsigned char)lu;
        int cu=lu-lr_uv_shift;
        if(cu<0) cu=0;
        m->log2_restoration_unit_size_minus5[1]=(unsigned char)cu;
        m->log2_restoration_unit_size_minus5[2]=(unsigned char)cu;
    }
    return b->err?-1:0;
}

static int parse_global_motion(struct abr *b, struct ac_av1_parse_state *st,
        struct ac_av1_pkt *pkt, int frame_type, int allow_hp) {
    if(frame_type==0 || frame_type==2) return 0;
    for(int ref=1;ref<=7;ref++) {
        int type=abr_bit(b);
        if(type) {
            if(abr_bit(b)) type=2; /* ROTZOOM */
            else type=abr_bit(b)?1:3; /* TRANSLATION / AFFINE */
        }
        int32_t *mat=st->gm_wmmat[ref];
        int32_t old[6]; memcpy(old,mat,sizeof(old));
        if(type==0) {
            memset(mat,0,sizeof(int32_t)*6);
            mat[2]=1<<16; mat[5]=1<<16;
        } else {
            memset(mat,0,sizeof(int32_t)*6);
            mat[2]=1<<16; mat[5]=1<<16;
            if(type>=2) {
                int32_t a2=abr_signed_refsubexp(b,GM_ALPHA_MAX+1,SUBEXPFIN_K,
                    (old[2]>>GM_ALPHA_PREC_DIFF)-(1<<GM_ALPHA_PREC_BITS));
                mat[2]=a2*GM_ALPHA_DECODE_FACTOR + (1<<WARPEDMODEL_PREC_BITS);
                int32_t a3=abr_signed_refsubexp(b,GM_ALPHA_MAX+1,SUBEXPFIN_K,
                    (old[3]>>GM_ALPHA_PREC_DIFF));
                mat[3]=a3*GM_ALPHA_DECODE_FACTOR;
            }
            if(type>=3) {
                int32_t a4=abr_signed_refsubexp(b,GM_ALPHA_MAX+1,SUBEXPFIN_K,
                    (old[4]>>GM_ALPHA_PREC_DIFF));
                mat[4]=a4*GM_ALPHA_DECODE_FACTOR;
                int32_t a5=abr_signed_refsubexp(b,GM_ALPHA_MAX+1,SUBEXPFIN_K,
                    (old[5]>>GM_ALPHA_PREC_DIFF)-(1<<GM_ALPHA_PREC_BITS));
                mat[5]=a5*GM_ALPHA_DECODE_FACTOR + (1<<WARPEDMODEL_PREC_BITS);
            } else {
                mat[4]=-mat[3]; mat[5]=mat[2];
            }
            if(type>=1) {
                int trans_bits=(type==1)?(GM_ABS_TRANS_ONLY_BITS-!allow_hp):GM_ABS_TRANS_BITS;
                int trans_dec_factor=(type==1)?(GM_TRANS_ONLY_DECODE_FACTOR*(1<<!allow_hp)):GM_TRANS_DECODE_FACTOR;
                int trans_prec_diff=(type==1)?(GM_TRANS_ONLY_PREC_DIFF+!allow_hp):GM_TRANS_PREC_DIFF;
                int32_t t0=abr_signed_refsubexp(b,(1<<trans_bits)+1,SUBEXPFIN_K,old[0]>>trans_prec_diff);
                mat[0]=t0*trans_dec_factor;
                int32_t t1=abr_signed_refsubexp(b,(1<<trans_bits)+1,SUBEXPFIN_K,old[1]>>trans_prec_diff);
                mat[1]=t1*trans_dec_factor;
            }
        }
        st->gm_type[ref]=(uint8_t)type;
        rvcn_dec_warped_motion_params_t *gm=&pkt->msg.global_motion[ref];
        gm->wmtype=(rvcn_dec_transformation_type_e)type;
        for(int j=0;j<6;j++) gm->wmmat[j]=mat[j];
    }
    return b->err?-1:0;
}

static int parse_film_grain(struct abr *b, const struct ac_av1_seq *seq,
        struct ac_av1_pkt *pkt, int show_frame, int showable_frame) {
    rvcn_dec_message_av1_t *m=&pkt->msg;
    if(!seq->film_grain_params_present || (!show_frame && !showable_frame)) return 0;
    int apply=abr_bit(b);
    pkt->apply_grain=(uint8_t)apply;
    m->film_grain.apply_grain=(unsigned char)apply;
    if(!apply) return b->err?-1:0;
    rvcn_dec_film_grain_params_t *fg=&m->film_grain;
    pkt->has_film_grain=1;
    uint16_t seed=(uint16_t)abr_u(b,16);
    fg->random_seed=seed;
    int update_grain;
    if(m->frame_type==1) update_grain=abr_bit(b); else update_grain=1;
    pkt->film_grain_update=(uint8_t)update_grain;
    if(!update_grain) {
        int idx=(int)abr_u(b,3);
        pkt->film_grain_ref_idx=(uint8_t)idx;
        fg->apply_grain=1;
        return b->err?-1:0;
    }
    int num_y=(int)abr_u(b,4); fg->num_y_points=(unsigned char)num_y;
    for(int i=0;i<num_y;i++) {
        fg->scaling_points_y[i][0]=(unsigned char)abr_u(b,8);
        fg->scaling_points_y[i][1]=(unsigned char)abr_u(b,8);
    }
    int chroma_scaling_from_luma=0;
    if(!seq->monocrome) chroma_scaling_from_luma=abr_bit(b);
    fg->chroma_scaling_from_luma=(unsigned char)chroma_scaling_from_luma;
    int num_cb=0,num_cr=0;
    if(!seq->monocrome && !chroma_scaling_from_luma &&
       !(seq->subsampling_x==1 && seq->subsampling_y==1 && num_y==0)) {
        num_cb=(int)abr_u(b,4);
        for(int i=0;i<num_cb;i++) {
            fg->scaling_points_cb[i][0]=(unsigned char)abr_u(b,8);
            fg->scaling_points_cb[i][1]=(unsigned char)abr_u(b,8);
        }
        num_cr=(int)abr_u(b,4);
        for(int i=0;i<num_cr;i++) {
            fg->scaling_points_cr[i][0]=(unsigned char)abr_u(b,8);
            fg->scaling_points_cr[i][1]=(unsigned char)abr_u(b,8);
        }
    }
    fg->num_cb_points=(unsigned char)num_cb; fg->num_cr_points=(unsigned char)num_cr;
    fg->scaling_shift=(unsigned char)(abr_u(b,2)+8);
    int lag=(int)abr_u(b,2); fg->ar_coeff_lag=(unsigned char)lag;
    int num_pos_luma=2*lag*(lag+1);
    int num_pos_chroma=num_pos_luma+(num_y?1:0);
    if(num_y) for(int i=0;i<num_pos_luma;i++)
        fg->ar_coeffs_y[i]=(signed char)((int)abr_u(b,8)-128);
    if(chroma_scaling_from_luma || num_cb) for(int i=0;i<num_pos_chroma;i++)
        fg->ar_coeffs_cb[i]=(signed char)((int)abr_u(b,8)-128);
    if(chroma_scaling_from_luma || num_cr) for(int i=0;i<num_pos_chroma;i++)
        fg->ar_coeffs_cr[i]=(signed char)((int)abr_u(b,8)-128);
    fg->ar_coeff_shift=(unsigned char)(abr_u(b,2)+6);
    fg->grain_scale_shift=(unsigned char)abr_u(b,2);
    if(num_cb) {
        fg->cb_mult=(unsigned char)abr_u(b,8);
        fg->cb_luma_mult=(unsigned char)abr_u(b,8);
        fg->cb_offset=(unsigned short)abr_u(b,9);
    }
    if(num_cr) {
        fg->cr_mult=(unsigned char)abr_u(b,8);
        fg->cr_luma_mult=(unsigned char)abr_u(b,8);
        fg->cr_offset=(unsigned short)abr_u(b,9);
    }
    fg->overlap_flag=(unsigned char)abr_bit(b);
    fg->clip_to_restricted_range=(unsigned char)abr_bit(b);
    fg->bit_depth_minus_8=(unsigned char)(seq->bit_depth-8);
    return b->err?-1:0;
}

static int parse_frame_header(struct ac_av1_parse_state *st, struct abr *b, struct ac_av1_pkt *pkt) {
    const struct ac_av1_seq *seq=&st->seq;
    rvcn_dec_message_av1_t *m=&pkt->msg;
    memset(m,0,sizeof(*m));
    memset(pkt->ref_frame_idx,0,sizeof(pkt->ref_frame_idx));
    pkt->width=0; pkt->height=0; pkt->upscaled_width=0; pkt->render_width=0; pkt->render_height=0;
    pkt->show_existing=0; pkt->show_frame=0; pkt->frame_type=0; pkt->refresh_frame_flags=0;
    pkt->error_resilient_mode=0; pkt->frame_is_intra=0; pkt->primary_ref_frame=7;
    pkt->use_superres=0; pkt->superres_denom=8; pkt->apply_grain=0;
    int all_frames=0xff;
    int id_len=seq->additional_frame_id_length_minus1+seq->delta_frame_id_length_minus2+3;
    int frame_type=0, show_frame=0, showable_frame=0, error_resilient=0, frame_is_intra=0;
    int show_existing=0;
    if(seq->reduced_still_picture_header) {
        show_existing=0; frame_type=0; show_frame=1; showable_frame=0; frame_is_intra=1;
    } else {
        show_existing=abr_bit(b);
        if(show_existing) {
            pkt->show_existing=1;
            pkt->show_frame=1;
            int idx=(int)abr_u(b,3);
            pkt->frame_to_show_map_idx=(uint8_t)idx;
            if(seq->decoder_model_info_present_flag && !seq->equal_picture_interval)
                abr_u(b,seq->frame_presentation_time_length_minus1+1);
            if(seq->frame_id_numbers_present_flag) abr_u(b,id_len);
            const struct ac_av1_ref *r=&st->refs[idx];
            if(!r->valid) return -1;
            pkt->frame_type=r->frame_type;
            pkt->width=r->frame_width; pkt->height=r->frame_height;
            pkt->upscaled_width=r->upscaled_width;
            pkt->render_width=r->render_width; pkt->render_height=r->render_height;
            pkt->bit_depth=r->bit_depth; pkt->ten_bit=(r->bit_depth==10);
            pkt->mono_chrome=seq->monocrome; pkt->subsampling_x=seq->subsampling_x; pkt->subsampling_y=seq->subsampling_y;
            pkt->chroma_format=(pkt->mono_chrome?0:(pkt->subsampling_x && pkt->subsampling_y)?1:pkt->subsampling_x?2:3);
            { uint32_t ah=(pkt->height+63u)&~63u; pkt->chroma_height=seq->subsampling_y?ah/2u:ah; }
            pkt->refresh_frame_flags=(r->frame_type==0)?0xff:0;
            m->frame_header_flags=1u | (!seq->enable_ref_frame_mvs ? 0x80000000u : 0u); /* show frame */
            m->frame_type=(unsigned char)r->frame_type;
            m->profile=seq->profile;
            m->width=pkt->width; m->height=pkt->height;
            m->max_width=seq->max_frame_width_minus1+1; m->max_height=seq->max_frame_height_minus1+1;
            m->order_hint_bits=(unsigned char)(seq->order_hint_bits_minus1+1);
            pkt->have_frame=1;
            return b->err?-1:0;
        }
        frame_type=(int)abr_u(b,2);
        frame_is_intra=(frame_type==0 || frame_type==2);
        show_frame=abr_bit(b);
        if(show_frame && seq->decoder_model_info_present_flag && !seq->equal_picture_interval)
            abr_u(b,seq->frame_presentation_time_length_minus1+1);
        if(show_frame) showable_frame=(frame_type!=0);
        else showable_frame=abr_bit(b);
        if(frame_type==3 || (frame_type==0 && show_frame)) error_resilient=1;
        else error_resilient=abr_bit(b);
    }
    pkt->frame_type=(uint8_t)frame_type; pkt->show_frame=(uint8_t)show_frame;
    pkt->showable_frame=(uint8_t)showable_frame; pkt->error_resilient_mode=(uint8_t)error_resilient;
    pkt->frame_is_intra=(uint8_t)frame_is_intra;
    if(frame_type==0 && show_frame) {
        for(int i=0;i<8;i++) { st->refs[i].valid=0; st->refs[i].order_hint=0; }
    }
    int disable_cdf_update=abr_bit(b);
    int allow_screen_content_tools;
    if(seq->seq_force_screen_content_tools==AV1_SELECT_SCREEN_CONTENT_TOOLS)
        allow_screen_content_tools=abr_bit(b);
    else allow_screen_content_tools=seq->seq_force_screen_content_tools;
    int force_integer_mv=0;
    if(allow_screen_content_tools) {
        if(seq->seq_force_integer_mv==AV1_SELECT_INTEGER_MV) force_integer_mv=abr_bit(b);
        else force_integer_mv=seq->seq_force_integer_mv;
    }
    uint32_t current_frame_id=0;
    if(seq->frame_id_numbers_present_flag) {
        current_frame_id=abr_u(b,id_len);
        int diff_len=seq->delta_frame_id_length_minus2+2;
        for(int i=0;i<8;i++) {
            if(current_frame_id > (1u<<diff_len)) {
                if(st->refs[i].frame_id > current_frame_id ||
                   st->refs[i].frame_id < current_frame_id-(1u<<diff_len))
                    st->refs[i].valid=0;
            } else {
                if(st->refs[i].frame_id > current_frame_id &&
                   st->refs[i].frame_id < ((1u<<id_len)+current_frame_id-(1u<<diff_len)))
                    st->refs[i].valid=0;
            }
        }
    }
    int frame_size_override_flag;
    if(frame_type==3) frame_size_override_flag=1;
    else if(seq->reduced_still_picture_header) frame_size_override_flag=0;
    else frame_size_override_flag=abr_bit(b);
    int order_hint_bits=seq->enable_order_hint?seq->order_hint_bits_minus1+1:0;
    uint32_t order_hint=0;
    if(order_hint_bits>0) order_hint=abr_u(b,order_hint_bits);
    int primary_ref;
    if(frame_is_intra || error_resilient) primary_ref=AV1_PRIMARY_REF_NONE;
    else primary_ref=(int)abr_u(b,3);
    if(seq->decoder_model_info_present_flag) {
        int present=abr_bit(b);
        if(present) {
            for(int i=0;i<=seq->operating_points_cnt_minus1 && i<32;i++) {
                if(seq->decoder_model_present_for_this_op[i]) {
                    int op_idc=seq->operating_point_idc[i];
                    if(seq->operating_point_idc[i]==0 || ((op_idc>>0)&1 && (op_idc>>8)&1))
                        abr_u(b,seq->buffer_removal_time_length_minus1+1);
                }
            }
        }
    }
    int refresh_flags;
    if(frame_type==3 || (frame_type==0 && show_frame)) refresh_flags=all_frames;
    else refresh_flags=(int)abr_u(b,8);
    if(!frame_is_intra || refresh_flags!=all_frames) {
        if(seq->enable_order_hint) {
            for(int i=0;i<8;i++) {
                uint32_t roh;
                if(error_resilient) roh=abr_u(b,order_hint_bits);
                else roh=st->refs[i].order_hint;
                if(roh != st->refs[i].order_hint) st->refs[i].valid=0;
            }
        }
    }
    uint32_t frame_w=0,frame_h=0,upscaled_w=0,render_w=0,render_h=0;
    uint8_t use_superres=0, denom=8;
    int allow_intrabc=0;
    int allow_high_precision_mv=0;
    int interpolation_filter=0;
    int is_motion_mode_switchable=0;
    int use_ref_frame_mvs=0;
    int reference_select=0;
    int skip_mode_present=0;
    int allow_warped_motion=0;
    int reduced_tx_set=0;
    uint8_t ref_frame_idx[7]={0};
    if(frame_type==0 || frame_type==2) {
        if(parse_frame_size(b,seq,frame_size_override_flag,&frame_w,&frame_h,
                &use_superres,&denom,&upscaled_w)!=0) return -1;
        if(parse_render_size(b,frame_w,frame_h,&render_w,&render_h)!=0) return -1;
        if(allow_screen_content_tools && upscaled_w==frame_w) allow_intrabc=abr_bit(b);
        else allow_intrabc=0;
    } else {
        int frame_refs_short_signaling=0;
        if(!seq->enable_order_hint) frame_refs_short_signaling=0;
        else {
            frame_refs_short_signaling=abr_bit(b);
            if(frame_refs_short_signaling) {
                int last_idx=(int)abr_u(b,3);
                int golden_idx=(int)abr_u(b,3);
                set_frame_refs(seq,st->refs,st->refs,last_idx,golden_idx,(int)order_hint,ref_frame_idx);
            }
        }
        for(int i=0;i<7;i++) {
            if(!frame_refs_short_signaling) ref_frame_idx[i]=(uint8_t)abr_u(b,3);
            if(seq->frame_id_numbers_present_flag) abr_u(b,seq->delta_frame_id_length_minus2+2);
        }
        if(frame_size_override_flag && !error_resilient) {
            int found=0;
            for(int i=0;i<7;i++) {
                int fr=abr_bit(b);
                if(fr) {
                    const struct ac_av1_ref *r=&st->refs[ref_frame_idx[i]];
                    if(!r->valid) return -1;
                    frame_w=r->frame_width; frame_h=r->frame_height;
                    upscaled_w=r->upscaled_width; render_w=r->render_width; render_h=r->render_height;
                    found=1; break;
                }
            }
            if(!found) {
                if(parse_frame_size(b,seq,1,&frame_w,&frame_h,&use_superres,&denom,&upscaled_w)!=0) return -1;
                if(parse_render_size(b,frame_w,frame_h,&render_w,&render_h)!=0) return -1;
            } else {
                if(parse_superres(b,seq,&use_superres,&denom,&frame_w,&upscaled_w)!=0) return -1;
            }
        } else {
            if(parse_frame_size(b,seq,frame_size_override_flag,&frame_w,&frame_h,
                    &use_superres,&denom,&upscaled_w)!=0) return -1;
            if(parse_render_size(b,frame_w,frame_h,&render_w,&render_h)!=0) return -1;
        }
        if(force_integer_mv) allow_high_precision_mv=0;
        else allow_high_precision_mv=abr_bit(b);
        if(abr_bit(b)) interpolation_filter=3; else interpolation_filter=(int)abr_u(b,2);
        is_motion_mode_switchable=abr_bit(b);
        if(error_resilient || !seq->enable_ref_frame_mvs) use_ref_frame_mvs=0;
        else use_ref_frame_mvs=abr_bit(b);
        allow_intrabc=0;
    }
    int disable_frame_end_update_cdf;
    if(seq->reduced_still_picture_header || disable_cdf_update) disable_frame_end_update_cdf=1;
    else disable_frame_end_update_cdf=abr_bit(b);
    if(parse_tile_info(b,seq,frame_w,frame_h,pkt)!=0) return -1;
    int using_qmatrix=0;
    if(parse_quantization(b,seq,m,&using_qmatrix)!=0) return -1;
    uint8_t fe[8][8]; int16_t fv[8][8]; int seg_update_map=0,seg_temporal=0,seg_update_data=0;
    if(parse_segmentation(b,st,pkt,primary_ref,ref_frame_idx,fe,fv,
            &seg_update_map,&seg_temporal,&seg_update_data)!=0) return -1;
    int delta_q_present=0,delta_q_res=0;
    if(parse_delta_q(b,m->base_qindex,&delta_q_present,&delta_q_res)!=0) return -1;
    int delta_lf_present=0,delta_lf_res=0,delta_lf_multi=0;
    if(parse_delta_lf(b,delta_q_present,allow_intrabc,&delta_lf_present,&delta_lf_res,&delta_lf_multi)!=0) return -1;
    int coded_lossless=1;
    for(int i=0;i<8;i++) {
        int qidx;
        if(fe[i][0]) qidx=m->base_qindex+fv[i][0]; else qidx=m->base_qindex;
        if(qidx<0) qidx=0; if(qidx>255) qidx=255;
        if(qidx || m->y_dc_delta_q || m->u_dc_delta_q || m->v_dc_delta_q || m->u_ac_delta_q || m->v_ac_delta_q)
            coded_lossless=0;
    }
    int all_lossless=coded_lossless && frame_w==upscaled_w;
    m->coded_lossless=(unsigned char)coded_lossless;
    int8_t lf_ref[8], lf_mode[2];
    if(parse_loop_filter(b,st,pkt,coded_lossless,allow_intrabc,primary_ref,ref_frame_idx,lf_ref,lf_mode)!=0) return -1;
    if(parse_cdef(b,seq,m,coded_lossless,allow_intrabc)!=0) return -1;
    if(parse_lr(b,seq,m,all_lossless,allow_intrabc)!=0) return -1;
    int tx_mode;
    if(coded_lossless) tx_mode=0;
    else tx_mode=(int)abr_inc(b,1,2);
    if(frame_type==2 || frame_type==0) reference_select=0;
    else reference_select=abr_bit(b);
    int skip_mode_allowed=0;
    if(frame_type!=0 && frame_type!=2 && reference_select && seq->enable_order_hint) {
        int forward_idx=-1, backward_idx=-1, forward_hint=0, backward_hint=0;
        for(int i=0;i<7;i++) {
            int ref_hint=st->refs[ref_frame_idx[i]].order_hint;
            int dist=relative_dist(seq,ref_hint,order_hint);
            if(dist<0) {
                if(forward_idx<0 || relative_dist(seq,ref_hint,forward_hint)>0) { forward_idx=i; forward_hint=ref_hint; }
            } else if(dist>0) {
                if(backward_idx<0 || relative_dist(seq,ref_hint,backward_hint)<0) { backward_idx=i; backward_hint=ref_hint; }
            }
        }
        if(forward_idx>=0) {
            if(backward_idx>=0) skip_mode_allowed=1;
            else {
                int second=-1, second_hint=0;
                for(int i=0;i<7;i++) {
                    int ref_hint=st->refs[ref_frame_idx[i]].order_hint;
                    if(relative_dist(seq,ref_hint,forward_hint)<0) {
                        if(second<0 || relative_dist(seq,ref_hint,second_hint)>0) { second=i; second_hint=ref_hint; }
                    }
                }
                if(second>=0) skip_mode_allowed=1;
            }
        }
    }
    if(skip_mode_allowed) skip_mode_present=abr_bit(b);
    if(frame_is_intra || error_resilient || !seq->enable_warped_motion) allow_warped_motion=0;
    else allow_warped_motion=abr_bit(b);
    reduced_tx_set=abr_bit(b);
    if(parse_global_motion(b,st,pkt,frame_type,allow_high_precision_mv)!=0) return -1;
    if(parse_film_grain(b,seq,pkt,show_frame,showable_frame)!=0) return -1;
    /* Fill message */
    m->frame_offset=order_hint;
    m->current_frame_id=0;
    m->profile=seq->profile;
    m->is_annexb=0;
    m->frame_type=(unsigned char)frame_type;
    m->primary_ref_frame=(unsigned char)primary_ref;
    m->curr_pic_idx=0x7f;
    m->sb_size=seq->use_128x128_superblock;
    m->interp_filter=(unsigned char)interpolation_filter;
    m->tile_cols=(unsigned char)pkt->msg.tile_cols;
    m->tile_rows=(unsigned char)pkt->msg.tile_rows;
    m->tx_mode=(unsigned char)tx_mode;
    m->reference_mode=(unsigned char)(reference_select?2:0);
    if(seq->monocrome) m->chroma_format=0;
    else if(seq->subsampling_x && seq->subsampling_y) m->chroma_format=1;
    else if(seq->subsampling_x) m->chroma_format=2;
    else m->chroma_format=3;
    m->tile_size_bytes=0xff;
    m->max_width=seq->max_frame_width_minus1+1;
    m->max_height=seq->max_frame_height_minus1+1;
    m->width=frame_w; m->height=frame_h;
    m->superres_upscaled_width=upscaled_w;
    m->superres_scale_denominator=denom;
    m->order_hint_bits=(unsigned char)(seq->order_hint_bits_minus1+1);
    for(int i=0;i<AV1_REFS_PER_FRAME;i++) {
        if(frame_is_intra) m->ref_frame_sign_bias[i]=0;
        else {
            uint8_t logical=ref_frame_idx[i];
            int hint=st->refs[logical].order_hint;
            m->ref_frame_sign_bias[i]=(unsigned char)(relative_dist(seq,hint,order_hint)>0);
        }
    }
    m->bit_depth_luma_minus8=(unsigned char)(seq->bit_depth-8);
    m->bit_depth_chroma_minus8=(unsigned char)(seq->bit_depth-8);
    m->delta_q_res=(signed char)(1<<delta_q_res);
    m->delta_lf_res=(signed char)(1<<delta_lf_res);
    m->av1_intrabc_workaround=0;
    unsigned flags=0;
    flags |= (unsigned)(show_frame?1:0)<<0;
    flags |= (unsigned)disable_cdf_update<<1;
    flags |= (unsigned)(!disable_frame_end_update_cdf)<<2;
    flags |= (unsigned)(frame_type==2)<<3;
    flags |= (unsigned)allow_intrabc<<4;
    flags |= (unsigned)allow_high_precision_mv<<5;
    flags |= (unsigned)seq->monocrome<<6;
    flags |= (unsigned)skip_mode_present<<7;
    flags |= (unsigned)using_qmatrix<<8;
    flags |= (unsigned)seq->enable_filter_intra<<9;
    flags |= (unsigned)seq->enable_intra_edge_filter<<10;
    flags |= (unsigned)seq->enable_interintra_compound<<11;
    flags |= (unsigned)seq->enable_masked_compound<<12;
    flags |= (unsigned)allow_warped_motion<<13;
    flags |= (unsigned)seq->enable_dual_filter<<14;
    flags |= (unsigned)seq->enable_order_hint<<15;
    flags |= (unsigned)seq->enable_jnt_comp<<16;
    flags |= (unsigned)use_ref_frame_mvs<<17;
    flags |= (unsigned)allow_screen_content_tools<<18;
    flags |= (unsigned)force_integer_mv<<19;
    flags |= (unsigned)((m->frame_header_flags>>20)&3u)<<20; /* loop filter enabled/update */
    flags |= (unsigned)delta_q_present<<22;
    flags |= (unsigned)delta_lf_present<<23;
    flags |= (unsigned)reduced_tx_set<<24;
    flags |= (unsigned)((m->frame_header_flags>>25)&3u)<<25;
    flags |= (unsigned)delta_lf_multi<<28;
    flags |= (unsigned)is_motion_mode_switchable<<29;
    flags |= (unsigned)(refresh_flags?0:1)<<30;
    flags |= (unsigned)(!seq->enable_ref_frame_mvs)<<31;
    m->frame_header_flags=flags;
    /* copy segmentation arrays */
    for(int i=0;i<8;i++) {
        unsigned char mask=0;
        for(int j=0;j<8;j++) {
            m->feature_data[i][j]=fv[i][j];
            if(fe[i][j]) mask|=(1u<<j);
        }
        m->feature_mask[i]=mask;
    }
    /* Update parser refs */
    for(int i=0;i<8;i++) if(refresh_flags & (1<<i)) {
        struct ac_av1_ref *r=&st->refs[i];
        r->valid=1; r->frame_id=current_frame_id; r->upscaled_width=upscaled_w;
        r->frame_width=frame_w; r->frame_height=frame_h;
        r->render_width=render_w; r->render_height=render_h;
        r->frame_type=(uint8_t)frame_type; r->subsampling_x=seq->subsampling_x;
        r->subsampling_y=seq->subsampling_y; r->bit_depth=seq->bit_depth;
        r->order_hint=order_hint;
        memcpy(r->lf_ref_deltas,lf_ref,8); memcpy(r->lf_mode_deltas,lf_mode,2);
        memcpy(r->feature_enabled,fe,sizeof(fe)); memcpy(r->feature_value,fv,sizeof(fv));
    }
    pkt->width=frame_w; pkt->height=frame_h; pkt->upscaled_width=upscaled_w;
    pkt->render_width=render_w; pkt->render_height=render_h;
    pkt->bit_depth=seq->bit_depth; pkt->ten_bit=(seq->bit_depth==10);
    pkt->mono_chrome=seq->monocrome; pkt->subsampling_x=seq->subsampling_x; pkt->subsampling_y=seq->subsampling_y;
    pkt->chroma_format=m->chroma_format; { uint32_t ah=(frame_h+63u)&~63u; pkt->chroma_height=seq->subsampling_y?ah/2u:ah; }
    pkt->max_width=seq->max_frame_width_minus1+1; pkt->max_height=seq->max_frame_height_minus1+1;
    pkt->refresh_frame_flags=(uint8_t)refresh_flags;
    pkt->error_resilient_mode=(uint8_t)error_resilient;
    pkt->primary_ref_frame=(uint8_t)primary_ref;
    memcpy(pkt->ref_frame_idx,ref_frame_idx,7);
    pkt->use_superres=use_superres; pkt->superres_denom=denom;
    pkt->have_frame=1;
    return b->err?-1:0;
}

static int parse_tile_group(struct ac_av1_parse_state *st, struct abr *b, struct ac_av1_pkt *pkt,
        const uint8_t *obu_payload, uint32_t obu_size, uint32_t payload_pos) {
    (void)st;
    rvcn_dec_message_av1_t *m=&pkt->msg;
    int num_tiles=m->tile_cols*m->tile_rows;
    int tg_start=0,tg_end=num_tiles-1;
    if(num_tiles>1) {
        int present=abr_bit(b);
        if(present) {
            int bits=0;
            int tc=m->tile_cols, tr=m->tile_rows;
            bits=tile_log2(1,tc)+tile_log2(1,tr);
            tg_start=(int)abr_u(b,bits);
            tg_end=(int)abr_u(b,bits);
        }
    }
    b->pos=(b->pos+7)&~7u;
    if(b->err) return -1;
    uint32_t data_start=b->pos/8u;
    if(data_start>obu_size) return -1;
    uint32_t remaining=obu_size-data_start;
    const uint8_t *td=obu_payload+data_start;
    uint32_t cur=0;
    int size_bytes=pkt->tile_size_bytes_minus1+1;
    for(int tn=tg_start; tn<=tg_end; tn++) {
        uint32_t tsize, toff;
        if(tn==tg_end) { tsize=remaining-cur; toff=cur; }
        else {
            if(cur+(uint32_t)size_bytes>remaining) return -1;
            uint32_t sz=0;
            for(int k=0;k<size_bytes;k++) sz|=(uint32_t)td[cur+k]<<(8*k);
            cur+=size_bytes;
            tsize=sz+1;
            if(cur+tsize>remaining) return -1;
            toff=cur;
            cur+=tsize;
        }
        if(tn<256) { m->tile_info[tn].offset=toff; m->tile_info[tn].size=tsize; }
    }
    pkt->bs_offset=payload_pos+data_start;
    pkt->bs_size=remaining;
    return 0;
}

int ac_av1_parse_packet(struct ac_av1_parse_state *st, const uint8_t *data, uint32_t size,
        struct ac_av1_pkt *pkt) {
    memset(pkt,0,sizeof(*pkt));
    pkt->primary_ref_frame=7;
    pkt->superres_denom=8;
    uint32_t pos=0;
    while(pos<size) {
        uint8_t h=data[pos++];
        int type=(h>>3)&0xf;
        int ext=(h>>2)&1;
        int has_size=(h>>1)&1;
        if(ext) { if(pos>=size) return -1; pos++; }
        uint32_t psize;
        if(has_size) {
            psize=0; int sh=0;
            for(int i=0;i<8;i++) {
                if(pos>=size) return -1;
                uint8_t bb=data[pos++];
                psize|=(uint32_t)(bb&0x7f)<<sh;
                if(!(bb&0x80)) break;
                sh+=7;
            }
        } else psize=size-pos;
        if(pos+psize>size) return -1;
        uint32_t payload_pos=pos;
        if(type==1) {
            struct abr b={data+pos,psize*8,0,0};
            if(parse_sequence_header(&b,&st->seq)!=0) return -1;
            st->have_seq=1;
        } else if(type==2) {
            /* temporal delimiter */
        } else if(type==3 || type==6) {
            if(!st->have_seq) return -1;
            struct abr b={data+pos,psize*8,0,0};
            if(parse_frame_header(st,&b,pkt)!=0) return -1;
            if(pkt->show_existing) { pos+=psize; return 0; }
            b.pos=(b.pos+7)&~7u;
            if(type==6) {
                if(parse_tile_group(st,&b,pkt,data+pos,psize,payload_pos)!=0) {
                    /* If no tile group bits for single tile, data begins right after aligned header */
                    return -1;
                }
                pos+=psize; return 0;
            }
        } else if(type==4) {
            if(!pkt->have_frame) return -1;
            struct abr b={data+pos,psize*8,0,0};
            if(parse_tile_group(st,&b,pkt,data+pos,psize,payload_pos)!=0) return -1;
            pos+=psize; return 0;
        } else if(type==15) {
            /* padding */
        }
        pos+=psize;
    }
    return pkt->have_frame?0:-1;
}
