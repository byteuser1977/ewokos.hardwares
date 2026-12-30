/* AVD VP9 support for the legacy open-firmware instruction transport.
 * Bitstream parsing is adapted from FFmpeg's VP9 header parser; probability
 * definitions and adaptation helpers come from the Linux V4L2 VP9 helpers. */

#define V4L2_VP9_LOOP_FILTER_FLAG_DELTA_ENABLED 0x1
#define V4L2_VP9_LOOP_FILTER_FLAG_DELTA_UPDATE 0x2

struct v4l2_vp9_loop_filter {
    int8_t ref_deltas[4];
    int8_t mode_deltas[2];
    uint8_t level;
    uint8_t sharpness;
    uint8_t flags;
    uint8_t reserved[7];
};

struct v4l2_vp9_quantization {
    uint8_t base_q_idx;
    int8_t delta_q_y_dc;
    int8_t delta_q_uv_dc;
    int8_t delta_q_uv_ac;
    uint8_t reserved[4];
};

#define V4L2_VP9_SEGMENTATION_FLAG_ENABLED 0x01
#define V4L2_VP9_SEGMENTATION_FLAG_UPDATE_MAP 0x02
#define V4L2_VP9_SEGMENTATION_FLAG_TEMPORAL_UPDATE 0x04
#define V4L2_VP9_SEGMENTATION_FLAG_UPDATE_DATA 0x08
#define V4L2_VP9_SEGMENTATION_FLAG_ABS_OR_DELTA_UPDATE 0x10

#define V4L2_VP9_SEG_LVL_ALT_Q 0
#define V4L2_VP9_SEG_LVL_ALT_L 1
#define V4L2_VP9_SEG_LVL_REF_FRAME 2
#define V4L2_VP9_SEG_LVL_SKIP 3
#define V4L2_VP9_SEG_LVL_MAX 4

#define V4L2_VP9_SEGMENT_FEATURE_ENABLED(id) (1 << (id))
#define V4L2_VP9_SEGMENT_FEATURE_ENABLED_MASK 0xf

struct v4l2_vp9_segmentation {
    int16_t feature_data[8][4];
    uint8_t feature_enabled[8];
    uint8_t tree_probs[7];
    uint8_t pred_probs[3];
    uint8_t flags;
    uint8_t reserved[5];
};

#define V4L2_VP9_FRAME_FLAG_KEY_FRAME 0x001
#define V4L2_VP9_FRAME_FLAG_SHOW_FRAME 0x002
#define V4L2_VP9_FRAME_FLAG_ERROR_RESILIENT 0x004
#define V4L2_VP9_FRAME_FLAG_INTRA_ONLY 0x008
#define V4L2_VP9_FRAME_FLAG_ALLOW_HIGH_PREC_MV 0x010
#define V4L2_VP9_FRAME_FLAG_REFRESH_FRAME_CTX 0x020
#define V4L2_VP9_FRAME_FLAG_PARALLEL_DEC_MODE 0x040
#define V4L2_VP9_FRAME_FLAG_X_SUBSAMPLING 0x080
#define V4L2_VP9_FRAME_FLAG_Y_SUBSAMPLING 0x100
#define V4L2_VP9_FRAME_FLAG_COLOR_RANGE_FULL_SWING 0x200

#define V4L2_VP9_SIGN_BIAS_LAST 0x1
#define V4L2_VP9_SIGN_BIAS_GOLDEN 0x2
#define V4L2_VP9_SIGN_BIAS_ALT 0x4

#define V4L2_VP9_RESET_FRAME_CTX_NONE 0
#define V4L2_VP9_RESET_FRAME_CTX_SPEC 1
#define V4L2_VP9_RESET_FRAME_CTX_ALL 2

#define V4L2_VP9_INTERP_FILTER_EIGHTTAP 0
#define V4L2_VP9_INTERP_FILTER_EIGHTTAP_SMOOTH 1
#define V4L2_VP9_INTERP_FILTER_EIGHTTAP_SHARP 2
#define V4L2_VP9_INTERP_FILTER_BILINEAR 3
#define V4L2_VP9_INTERP_FILTER_SWITCHABLE 4

#define V4L2_VP9_REFERENCE_MODE_SINGLE_REFERENCE 0
#define V4L2_VP9_REFERENCE_MODE_COMPOUND_REFERENCE 1
#define V4L2_VP9_REFERENCE_MODE_SELECT 2

#define V4L2_VP9_TX_MODE_ONLY_4X4 0
#define V4L2_VP9_TX_MODE_ALLOW_8X8 1
#define V4L2_VP9_TX_MODE_ALLOW_16X16 2
#define V4L2_VP9_TX_MODE_ALLOW_32X32 3
#define V4L2_VP9_TX_MODE_SELECT 4

#define V4L2_VP9_NUM_FRAME_CTX 4

struct v4l2_ctrl_vp9_frame {
    struct v4l2_vp9_loop_filter lf;
    struct v4l2_vp9_quantization quant;
    struct v4l2_vp9_segmentation seg;
    uint32_t flags;
    uint16_t compressed_header_size;
    uint16_t uncompressed_header_size;
    uint16_t frame_width_minus_1;
    uint16_t frame_height_minus_1;
    uint16_t render_width_minus_1;
    uint16_t render_height_minus_1;
    uint64_t last_frame_ts;
    uint64_t golden_frame_ts;
    uint64_t alt_frame_ts;
    uint8_t ref_frame_sign_bias;
    uint8_t reset_frame_context;
    uint8_t frame_context_idx;
    uint8_t profile;
    uint8_t bit_depth;
    uint8_t interpolation_filter;
    uint8_t tile_cols_log2;
    uint8_t tile_rows_log2;
    uint8_t reference_mode;
    uint8_t reserved[7];
};

struct v4l2_vp9_mv_probs {
    uint8_t joint[3];
    uint8_t sign[2];
    uint8_t classes[2][10];
    uint8_t class0_bit[2];
    uint8_t bits[2][10];
    uint8_t class0_fr[2][2][3];
    uint8_t fr[2][3];
    uint8_t class0_hp[2];
    uint8_t hp[2];
};

struct v4l2_ctrl_vp9_compressed_hdr {
    uint8_t tx_mode;
    uint8_t tx8[2][1];
    uint8_t tx16[2][2];
    uint8_t tx32[2][3];
    uint8_t coef[4][2][2][6][6][3];
    uint8_t skip[3];
    uint8_t inter_mode[7][3];
    uint8_t interp_filter[4][2];
    uint8_t is_inter[4];
    uint8_t comp_mode[5];
    uint8_t single_ref[5][2];
    uint8_t comp_ref[5];
    uint8_t y_mode[4][9];
    uint8_t uv_mode[10][9];
    uint8_t partition[16][3];
    struct v4l2_vp9_mv_probs mv;
};

struct v4l2_vp9_frame_mv_context {
    uint8_t joint[3];
    uint8_t sign[2];
    uint8_t classes[2][10];
    uint8_t class0_bit[2];
    uint8_t bits[2][10];
    uint8_t class0_fr[2][2][3];
    uint8_t fr[2][3];
    uint8_t class0_hp[2];
    uint8_t hp[2];
};

struct v4l2_vp9_frame_context {
    uint8_t tx8[2][1];
    uint8_t tx16[2][2];
    uint8_t tx32[2][3];
    uint8_t coef[4][2][2][6][6][3];
    uint8_t skip[3];
    uint8_t inter_mode[7][3];
    uint8_t interp_filter[4][2];
    uint8_t is_inter[4];
    uint8_t comp_mode[5];
    uint8_t single_ref[5][2];
    uint8_t comp_ref[5];
    uint8_t y_mode[4][9];
    uint8_t uv_mode[10][9];
    uint8_t partition[16][3];
    struct v4l2_vp9_frame_mv_context mv;
};

struct v4l2_vp9_frame_symbol_counts {
    uint32_t (*partition)[16][4];
    uint32_t (*skip)[3][2];
    uint32_t (*intra_inter)[4][2];
    uint32_t (*tx32p)[2][4];
    uint32_t (*tx16p)[2][4];
    uint32_t (*tx8p)[2][2];
    uint32_t (*y_mode)[4][10];
    uint32_t (*uv_mode)[10][10];
    uint32_t (*comp)[5][2];
    uint32_t (*comp_ref)[5][2];
    uint32_t (*single_ref)[5][2][2];
    uint32_t (*mv_mode)[7][4];
    uint32_t (*filter)[4][3];
    uint32_t (*mv_joint)[4];
    uint32_t (*sign)[2][2];
    uint32_t (*classes)[2][11];
    uint32_t (*class0)[2][2];
    uint32_t (*bits)[2][10][2];
    uint32_t (*class0_fp)[2][2][4];
    uint32_t (*fp)[2][4];
    uint32_t (*class0_hp)[2][2];
    uint32_t (*hp)[2][2];
    uint32_t (*coeff[4][2][2][6][6])[3];
    uint32_t *eob[4][2][2][6][6][2];
};

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t s32;
typedef uint64_t u64;

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#ifndef clamp
#define clamp(v, l, h) ((v) < (l) ? (l) : ((v) > (h) ? (h) : (v)))
#endif
#ifndef min_t
#define min_t(type, a, b) ((type)(a) < (type)(b) ? (type)(a) : (type)(b))
#endif
#ifndef WARN_ON
#define WARN_ON(x) (x)
#endif

#include "avd_vp9_probs.inc"

#define VP9_Q_IDX(v) FIELD_PREP(GENMASK(31, 15), v)
#define VP9_Q_DC_Y(v) FIELD_PREP(GENMASK(14, 10), v)
#define VP9_Q_DC_UV(v) FIELD_PREP(GENMASK(9, 5), v)
#define VP9_Q_AC_UV(v) FIELD_PREP(GENMASK(4, 0), v)

#define VP9_LF_SHARPNESS(v) FIELD_PREP(GENMASK(31, 28), v)
#define VP9_LF_REF0(v) FIELD_PREP(GENMASK(27, 21), v)
#define VP9_LF_REF1(v) FIELD_PREP(GENMASK(20, 14), v)
#define VP9_LF_REF2(v) FIELD_PREP(GENMASK(13, 7), v)
#define VP9_LF_REF3(v) FIELD_PREP(GENMASK(6, 0), v)
#define VP9_LF_LV(v) FIELD_PREP(GENMASK(31, 14), v)
#define VP9_LF_MODE0(v) FIELD_PREP(GENMASK(13, 7), v)
#define VP9_LF_MODE1(v) FIELD_PREP(GENMASK(6, 0), v)

#define VP9_FEAT_LVL_ALT_Q_EN(v) FIELD_PREP(BIT(21), !!(v))
#define VP9_FEAT_LVL_ALT_Q(v) FIELD_PREP(GENMASK(20, 12), v)
#define VP9_FEAT_LVL_ALT_L_EN(v) FIELD_PREP(BIT(11), !!(v))
#define VP9_FEAT_LVL_ALT_L(v) FIELD_PREP(GENMASK(10, 4), v)
#define VP9_FEAT_LVL_REF_FRAME_EN(v) FIELD_PREP(BIT(3), !!(v))
#define VP9_FEAT_LVL_REF_FRAME(v) FIELD_PREP(GENMASK(2, 1), v)
#define VP9_FEAT_LVL_SKIP_EN(v) FIELD_PREP(BIT(0), !!(v))

#define VP9_REF_SEL_LAST(v) FIELD_PREP(GENMASK(2, 0), v)
#define VP9_REF_BIAS_LAST(v) FIELD_PREP(BIT(3), !!(v))
#define VP9_REF_SEL_GOLDEN(v) FIELD_PREP(GENMASK(6, 4), v)
#define VP9_REF_BIAS_GOLDEN(v) FIELD_PREP(BIT(7), !!(v))
#define VP9_REF_SEL_ALT(v) FIELD_PREP(GENMASK(10, 8), v)
#define VP9_REF_BIAS_ALT(v) FIELD_PREP(BIT(11), !!(v))
#define VP9_REFERENCE_MODE(v) FIELD_PREP(GENMASK(13, 12), v)
#define VP9_PARALLEL_DEC(v) FIELD_PREP(BIT(14), !!(v))
#define VP9_REFRESH_CTX(v) FIELD_PREP(BIT(15), !!(v))
#define VP9_INTERP_FILTER(v) FIELD_PREP(GENMASK(18, 16), v)
#define VP9_HIGH_PREC_MV(v) FIELD_PREP(BIT(19), !!(v))
#define VP9_ERR_RES(v) FIELD_PREP(BIT(20), !!(v))
#define VP9_HAS_REF(v) FIELD_PREP(BIT(21), !!(v))
#define VP9_SEG_ABS(v) FIELD_PREP(BIT(22), !!(v))
#define VP9_SEG_UDATA_TEMP(v) FIELD_PREP(BIT(23), !!(v))
#define VP9_SEG_UPDATE_MAP(v) FIELD_PREP(BIT(24), !!(v))
#define VP9_SEG_ENABLED(v) FIELD_PREP(BIT(25), !!(v))
#define VP9_SEG_RESET(v) FIELD_PREP(BIT(26), !!(v))

#define VP9_MAX_TILE_COLS_LOG2 4
#define VP9_MAX_TILE_COLS BIT(VP9_MAX_TILE_COLS_LOG2)
#define VP9_REF_SCALE_SHIFT 14
#define VP9_LAST_FRAME 1
#define VP9_GOLDEN_FRAME 2
#define VP9_ALTREF_FRAME 3

#define AVD_HDR_FEAT_VP9 FIELD_PREP(BIT(17), 1)
#define AVD_CODEC_VP9 2

#define VP9_MIN_TILE_WIDTH_B64 4
#define VP9_MAX_TILE_WIDTH_B64 64
#define VP9_MAX_TILE_ROWS_LOG2 2

/* ------------------------------------------------------------------ */
/* VP9 bitstream / probability parser                                  */
/* ------------------------------------------------------------------ */

struct vp9_rc {
    int high;
    int bits;
    const uint8_t* buffer;
    const uint8_t* end;
    unsigned int code_word;
    int end_reached;
};

static const uint8_t vp9_norm_shift[256] = {
    8,7,6,6,5,5,5,5,4,4,4,4,4,4,4,4,
    3,3,3,3,3,3,3,3,3,3,3,3,3,3,3,3,
    2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,
    2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
};

static int vp9_rc_init(struct vp9_rc* c, const uint8_t* buf, int size)
{
    c->high = 255;
    c->bits = -16;
    c->buffer = buf;
    c->end = buf + size;
    c->end_reached = 0;
    c->code_word = 0;
    if (size < 1)
        return -1;
    c->code_word = ((unsigned)buf[0] << 16);
    if (size > 1)
        c->code_word |= ((unsigned)buf[1] << 8);
    if (size > 2)
        c->code_word |= buf[2];
    c->buffer = buf + 3;
    return 0;
}

static unsigned int vp9_rc_renorm(struct vp9_rc* c)
{
    int shift = vp9_norm_shift[c->high];
    int bits = c->bits;
    unsigned int code_word = c->code_word;

    c->high <<= shift;
    code_word <<= shift;
    bits += shift;
    if (bits >= 0 && c->buffer < c->end) {
        unsigned int v = 0;
        if (c->buffer < c->end)
            v |= (unsigned int)c->buffer[0] << 8;
        if (c->buffer + 1 < c->end)
            v |= c->buffer[1];
        c->buffer += 2;
        code_word |= v << bits;
        bits -= 16;
    }
    c->bits = bits;
    c->code_word = code_word;
    return code_word;
}

static int vp9_rc_get_prob(struct vp9_rc* c, uint8_t prob)
{
    unsigned int code_word = vp9_rc_renorm(c);
    unsigned int low = 1 + (((c->high - 1) * prob) >> 8);
    unsigned int low_shift = low << 16;
    int bit = code_word >= low_shift;

    c->high = bit ? c->high - low : (int)low;
    c->code_word = bit ? code_word - low_shift : code_word;
    return bit;
}

static int vp9_rc_get(struct vp9_rc* c)
{
    return vp9_rc_get_prob(c, 128);
}

static int vp9_rc_get_uint(struct vp9_rc* c, int bits)
{
    int value = 0;
    while (bits--)
        value = (value << 1) | vp9_rc_get(c);
    return value;
}

static int vp9_recenter_nonneg(int v, int m)
{
    if (v > 2 * m)
        return v;
    if (v & 1)
        return m - ((v + 1) >> 1);
    return m + (v >> 1);
}

static int vp9_parse_prob_update(struct vp9_rc* c, int p)
{
    static const uint8_t inv_map_table[255] = {
        7, 20, 33, 46, 59, 72, 85, 98, 111, 124, 137, 150, 163, 176,
        189, 202, 215, 228, 241, 254, 1, 2, 3, 4, 5, 6, 8, 9,
        10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 21, 22, 23, 24,
        25, 26, 27, 28, 29, 30, 31, 32, 34, 35, 36, 37, 38, 39,
        40, 41, 42, 43, 44, 45, 47, 48, 49, 50, 51, 52, 53, 54,
        55, 56, 57, 58, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69,
        70, 71, 73, 74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84,
        86, 87, 88, 89, 90, 91, 92, 93, 94, 95, 96, 97, 99, 100,
        101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 112, 113, 114, 115,
        116, 117, 118, 119, 120, 121, 122, 123, 125, 126, 127, 128, 129, 130,
        131, 132, 133, 134, 135, 136, 138, 139, 140, 141, 142, 143, 144, 145,
        146, 147, 148, 149, 151, 152, 153, 154, 155, 156, 157, 158, 159, 160,
        161, 162, 164, 165, 166, 167, 168, 169, 170, 171, 172, 173, 174, 175,
        177, 178, 179, 180, 181, 182, 183, 184, 185, 186, 187, 188, 190, 191,
        192, 193, 194, 195, 196, 197, 198, 199, 200, 201, 203, 204, 205, 206,
        207, 208, 209, 210, 211, 212, 213, 214, 216, 217, 218, 219, 220, 221,
        222, 223, 224, 225, 226, 227, 229, 230, 231, 232, 233, 234, 235, 236,
        237, 238, 239, 240, 242, 243, 244, 245, 246, 247, 248, 249, 250, 251,
        252, 253, 253,
    };
    int d;
    if (!vp9_rc_get(c))
        d = vp9_rc_get_uint(c, 4);
    else if (!vp9_rc_get(c))
        d = vp9_rc_get_uint(c, 4) + 16;
    else if (!vp9_rc_get(c))
        d = vp9_rc_get_uint(c, 5) + 32;
    else {
        d = vp9_rc_get_uint(c, 7);
        if (d >= 65)
            d = (d << 1) - 65 + vp9_rc_get(c);
        d += 64;
    }
    if (d < 0 || d >= (int)sizeof(inv_map_table))
        d = (int)sizeof(inv_map_table) - 1;
    return p <= 128 ? 1 + vp9_recenter_nonneg(inv_map_table[d], p - 1) :
        255 - vp9_recenter_nonneg(inv_map_table[d], 255 - p);
}

struct avd_vp9_ref {
    bool valid;
    uint64_t ts;
    uint32_t width, height;
};

struct avd_vp9_seg_feat {
    uint8_t q_enabled;
    uint8_t lf_enabled;
    uint8_t ref_enabled;
    uint8_t skip_enabled;
    int16_t q_val;
    int8_t lf_val;
    uint8_t ref_val;
};

struct avd_vp9_parser {
    struct v4l2_vp9_frame_context frame_ctx[4];
    struct avd_vp9_ref refs[8];
    struct avd_vp9_seg_feat seg_feat[8];
    uint8_t seg_tree_probs[7];
    uint8_t seg_pred_probs[3];
    int8_t lf_ref[4];
    int8_t lf_mode[2];
    uint8_t lf_delta_enabled;
    uint8_t lf_delta_updated;
    uint8_t last_keyframe;
    uint8_t last_invisible;
    uint8_t profile;
    uint8_t bit_depth;
    uint8_t color_range;
    uint8_t color_space;
    uint8_t ss_h, ss_v;
    uint8_t tx_mode;
    uint8_t use_ctx_idx;
    uint8_t save_ctx_idx;
    uint8_t refreshrefmask;
    bool show_existing;
    uint8_t show_idx;
    uint32_t header_size;
    struct v4l2_ctrl_vp9_frame frame;
    struct v4l2_vp9_frame_context cur_probs;
};

static void avd_vp9_parser_init(struct avd_vp9_parser* p)
{
    memset(p, 0, sizeof(*p));
    memcpy(&p->frame_ctx[0], &v4l2_vp9_default_probs, sizeof(v4l2_vp9_default_probs));
    memcpy(&p->frame_ctx[1], &v4l2_vp9_default_probs, sizeof(v4l2_vp9_default_probs));
    memcpy(&p->frame_ctx[2], &v4l2_vp9_default_probs, sizeof(v4l2_vp9_default_probs));
    memcpy(&p->frame_ctx[3], &v4l2_vp9_default_probs, sizeof(v4l2_vp9_default_probs));
    memset(p->seg_tree_probs, 255, sizeof(p->seg_tree_probs));
    memset(p->seg_pred_probs, 255, sizeof(p->seg_pred_probs));
    p->lf_ref[0] = 1;
    p->lf_ref[1] = 0;
    p->lf_ref[2] = -1;
    p->lf_ref[3] = -1;
}

static int vp9_get_sbits_inv(struct br* b, int n)
{
    int v = (int)br_bits(b, n);
    return br_bit(b) ? -v : v;
}

static int vp9_decode012(struct br* b)
{
    int n = br_bit(b);
    if (!n)
        return 0;
    return br_bit(b) + 1;
}

static int vp9_parse_colorspace(struct avd_vp9_parser* p, struct br* b)
{
    int bits = p->profile <= 1 ? 0 : 1 + br_bit(b);
    p->bit_depth = (uint8_t)(8 + bits * 2);
    p->color_space = (uint8_t)br_bits(b, 3);
    if (p->color_space == 7) {
        if (!(p->profile & 1))
            return -1;
        if (br_bit(b))
            return -1;
        p->ss_h = p->ss_v = 0;
        p->color_range = 1;
    } else {
        p->color_range = (uint8_t)br_bit(b);
        if (p->profile & 1) {
            p->ss_h = (uint8_t)br_bit(b);
            p->ss_v = (uint8_t)br_bit(b);
            if (br_bit(b))
                return -1;
        } else {
            p->ss_h = p->ss_v = 1;
        }
    }
    return b->err ? -1 : 0;
}

static int avd_vp9_parse_header(struct avd_vp9_parser* p,
        const uint8_t* data, uint32_t len)
{
    struct br b = { data, len, 0, false };
    struct v4l2_ctrl_vp9_frame* f = &p->frame;
    memset(f, 0, sizeof(*f));
    p->show_existing = false;
    p->show_idx = 0;
    p->header_size = 0;

    if (br_bits(&b, 2) != 2)
        return -1;
    uint32_t profile = br_bit(&b);
    profile |= (uint32_t)br_bit(&b) << 1;
    if (profile == 3)
        profile += br_bit(&b);
    if (profile > 3)
        return -1;
    p->profile = (uint8_t)profile;
    if (br_bit(&b)) {
        p->show_existing = true;
        p->show_idx = (uint8_t)br_bits(&b, 3);
        if (b.err || !p->refs[p->show_idx].valid)
            return -1;
        f->profile = p->profile;
        f->bit_depth = p->bit_depth ? p->bit_depth : 8;
        f->frame_width_minus_1 = (uint16_t)(p->refs[p->show_idx].width - 1);
        f->frame_height_minus_1 = (uint16_t)(p->refs[p->show_idx].height - 1);
        return 0;
    }

    bool key = !br_bit(&b);
    uint8_t last_invisible = p->last_invisible;
    bool invisible = !br_bit(&b);
    bool errorres = br_bit(&b) != 0;
    bool intraonly = false;
    uint32_t resetctx = 0;
    bool highprec = false;
    uint32_t filtermode = 0;
    uint32_t w = 0, h = 0, rw = 0, rh = 0;
    bool allowcomp = false;
    uint8_t refidx[3] = { 0, 0, 0 };
    bool signbias[3] = { false, false, false };
    uint8_t refreshmask = 0;

    p->last_keyframe = key;
    p->last_invisible = invisible;
    (void)last_invisible;

    if (key) {
        if (br_bits(&b, 24) != 0x498342u)
            return -1;
        if (vp9_parse_colorspace(p, &b) != 0)
            return -1;
        refreshmask = 0xff;
        w = br_bits(&b, 16) + 1;
        h = br_bits(&b, 16) + 1;
        rw = w;
        rh = h;
        if (br_bit(&b)) {
            rw = br_bits(&b, 16) + 1;
            rh = br_bits(&b, 16) + 1;
        }
        intraonly = false;
        resetctx = 0;
    } else {
        intraonly = invisible ? (br_bit(&b) != 0) : false;
        resetctx = errorres ? 0 : br_bits(&b, 2);
        if (intraonly) {
            if (br_bits(&b, 24) != 0x498342u)
                return -1;
            if (p->profile >= 1) {
                if (vp9_parse_colorspace(p, &b) != 0)
                    return -1;
            } else {
                p->ss_h = p->ss_v = 1;
                p->bit_depth = 8;
                p->color_space = 1;
                p->color_range = 0;
            }
            refreshmask = (uint8_t)br_bits(&b, 8);
            w = br_bits(&b, 16) + 1;
            h = br_bits(&b, 16) + 1;
            rw = w;
            rh = h;
            if (br_bit(&b)) {
                rw = br_bits(&b, 16) + 1;
                rh = br_bits(&b, 16) + 1;
            }
        } else {
            refreshmask = (uint8_t)br_bits(&b, 8);
            for (int i = 0; i < 3; i++) {
                refidx[i] = (uint8_t)br_bits(&b, 3);
                signbias[i] = br_bit(&b) && !errorres;
            }
            for (int i = 0; i < 3; i++) {
                if (!p->refs[refidx[i]].valid) {
                    printf("avd: vp9 missing ref %u\n", refidx[i]);
                    return -1;
                }
            }
            if (br_bit(&b)) {
                w = p->refs[refidx[0]].width;
                h = p->refs[refidx[0]].height;
            } else if (br_bit(&b)) {
                w = p->refs[refidx[1]].width;
                h = p->refs[refidx[1]].height;
            } else if (br_bit(&b)) {
                w = p->refs[refidx[2]].width;
                h = p->refs[refidx[2]].height;
            } else {
                w = br_bits(&b, 16) + 1;
                h = br_bits(&b, 16) + 1;
            }
            rw = w;
            rh = h;
            if (br_bit(&b)) {
                rw = br_bits(&b, 16) + 1;
                rh = br_bits(&b, 16) + 1;
            }
            highprec = br_bit(&b) != 0;
            filtermode = br_bit(&b) ? 4u : br_bits(&b, 2);
            allowcomp = signbias[0] != signbias[1] ||
                signbias[0] != signbias[2];
        }
    }
    if (b.err || w == 0 || h == 0 || w > 16384 || h > 16384)
        return -1;

    bool refreshctx = errorres ? false : br_bit(&b) != 0;
    bool parallelmode = errorres ? true : br_bit(&b) != 0;
    uint32_t c_raw = br_bits(&b, 2);
    uint8_t save_idx = (key || intraonly) ? 0 : (uint8_t)c_raw;

    if (key || errorres || intraonly) {
        p->lf_ref[0] = 1;
        p->lf_ref[1] = 0;
        p->lf_ref[2] = -1;
        p->lf_ref[3] = -1;
        p->lf_mode[0] = 0;
        p->lf_mode[1] = 0;
        memset(p->seg_feat, 0, sizeof(p->seg_feat));
    }
    uint32_t lf_level = br_bits(&b, 6);
    uint32_t sharp = br_bits(&b, 3);
    bool lf_enabled = br_bit(&b) != 0;
    bool lf_updated = false;
    if (lf_enabled) {
        lf_updated = br_bit(&b) != 0;
        if (lf_updated) {
            for (int i = 0; i < 4; i++)
                if (br_bit(&b))
                    p->lf_ref[i] = (int8_t)vp9_get_sbits_inv(&b, 6);
            for (int i = 0; i < 2; i++)
                if (br_bit(&b))
                    p->lf_mode[i] = (int8_t)vp9_get_sbits_inv(&b, 6);
        }
    }
    p->lf_delta_enabled = lf_enabled ? 1 : 0;
    p->lf_delta_updated = lf_updated ? 1 : 0;

    uint32_t yac_qi = br_bits(&b, 8);
    int ydc = br_bit(&b) ? vp9_get_sbits_inv(&b, 4) : 0;
    int uvdc = br_bit(&b) ? vp9_get_sbits_inv(&b, 4) : 0;
    int uvac = br_bit(&b) ? vp9_get_sbits_inv(&b, 4) : 0;
    bool lossless = yac_qi == 0 && ydc == 0 && uvdc == 0 && uvac == 0;

    bool seg_enabled = br_bit(&b) != 0;
    bool seg_update_map = false, seg_temporal = false, seg_update_data = false;
    bool seg_abs = false;
    if (seg_enabled) {
        seg_update_map = br_bit(&b) != 0;
        if (seg_update_map) {
            for (int i = 0; i < 7; i++)
                p->seg_tree_probs[i] = br_bit(&b) ?
                    (uint8_t)br_bits(&b, 8) : 255;
            seg_temporal = br_bit(&b) != 0;
            if (seg_temporal) {
                for (int i = 0; i < 3; i++)
                    p->seg_pred_probs[i] = br_bit(&b) ?
                        (uint8_t)br_bits(&b, 8) : 255;
            }
        }
        seg_update_data = br_bit(&b) != 0;
        if (seg_update_data) {
            seg_abs = br_bit(&b) != 0;
            for (int i = 0; i < 8; i++) {
                p->seg_feat[i].q_enabled = br_bit(&b);
                if (p->seg_feat[i].q_enabled)
                    p->seg_feat[i].q_val = (int16_t)vp9_get_sbits_inv(&b, 8);
                p->seg_feat[i].lf_enabled = br_bit(&b);
                if (p->seg_feat[i].lf_enabled)
                    p->seg_feat[i].lf_val = (int8_t)vp9_get_sbits_inv(&b, 6);
                p->seg_feat[i].ref_enabled = br_bit(&b);
                if (p->seg_feat[i].ref_enabled)
                    p->seg_feat[i].ref_val = (uint8_t)br_bits(&b, 2);
                p->seg_feat[i].skip_enabled = br_bit(&b);
            }
        }
    }

    uint32_t sb_cols = (w + 63) >> 6;
    uint32_t sb_rows = (h + 63) >> 6;
    uint32_t tile_cols_log2 = 0;
    while (sb_cols > (64u << tile_cols_log2))
        tile_cols_log2++;
    uint32_t max_log2 = 0;
    while ((sb_cols >> max_log2) >= 4)
        max_log2++;
    max_log2 = max_log2 ? max_log2 - 1 : 0;
    while (max_log2 > tile_cols_log2) {
        if (br_bit(&b))
            tile_cols_log2++;
        else
            break;
    }
    uint32_t tile_rows_log2 = vp9_decode012(&b);
    if (b.err)
        return -1;
    if (tile_rows_log2 > VP9_MAX_TILE_ROWS_LOG2 ||
            (1u << tile_rows_log2) > sb_rows)
        return -1;
    uint32_t min_col = 0, max_col = 1;
    while ((VP9_MAX_TILE_WIDTH_B64 << min_col) < sb_cols)
        min_col++;
    while ((sb_cols >> max_col) >= VP9_MIN_TILE_WIDTH_B64)
        max_col++;
    max_col--;
    if (max_col > VP9_MAX_TILE_COLS_LOG2)
        max_col = VP9_MAX_TILE_COLS_LOG2;
    if (tile_cols_log2 < min_col || tile_cols_log2 > max_col)
        return -1;

    /* Context reset semantics follow ffmpeg's VP9 parser. */
    if (key || errorres || (intraonly && resetctx == 3)) {
        for (int i = 0; i < 4; i++)
            memcpy(&p->frame_ctx[i], &v4l2_vp9_default_probs,
                    sizeof(v4l2_vp9_default_probs));
    } else if (intraonly && resetctx == 2) {
        memcpy(&p->frame_ctx[c_raw], &v4l2_vp9_default_probs,
                sizeof(v4l2_vp9_default_probs));
    }
    p->use_ctx_idx = (uint8_t)c_raw;
    p->save_ctx_idx = save_idx;
    memcpy(&p->cur_probs, &p->frame_ctx[c_raw], sizeof(p->cur_probs));

    uint32_t size2 = br_bits(&b, 16);
    uint32_t uncomp_size = (b.bitpos + 7) / 8;
    if (b.err || uncomp_size + size2 > len) {
        printf("avd: vp9 bad header sizes %u+%u > %u\n",
                uncomp_size, size2, len);
        return -1;
    }
    struct vp9_rc rc;
    if (vp9_rc_init(&rc, data + uncomp_size, (int)size2) != 0)
        return -1;
    if (vp9_rc_get_prob(&rc, 128)) {
        printf("avd: vp9 marker bit set\n");
        return -1;
    }

    uint32_t tx_mode;
    if (lossless) {
        tx_mode = 0;
    } else {
        tx_mode = vp9_rc_get_uint(&rc, 2);
        if (tx_mode == 3)
            tx_mode += vp9_rc_get(&rc);
        if (tx_mode > 4)
            return -1;
        if (tx_mode == 4) {
            for (int i = 0; i < 2; i++)
                if (vp9_rc_get_prob(&rc, 252))
                    p->cur_probs.tx8[i][0] = (uint8_t)vp9_parse_prob_update(
                            &rc, p->cur_probs.tx8[i][0]);
            for (int i = 0; i < 2; i++)
                for (int j = 0; j < 2; j++)
                    if (vp9_rc_get_prob(&rc, 252))
                        p->cur_probs.tx16[i][j] = (uint8_t)vp9_parse_prob_update(
                                &rc, p->cur_probs.tx16[i][j]);
            for (int i = 0; i < 2; i++)
                for (int j = 0; j < 3; j++)
                    if (vp9_rc_get_prob(&rc, 252))
                        p->cur_probs.tx32[i][j] = (uint8_t)vp9_parse_prob_update(
                                &rc, p->cur_probs.tx32[i][j]);
        }
    }
    p->tx_mode = (uint8_t)tx_mode;

    for (int i = 0; i < 4; i++) {
        if (vp9_rc_get(&rc)) {
            for (int j = 0; j < 2; j++)
                for (int k = 0; k < 2; k++)
                    for (int l = 0; l < 6; l++) {
                        int max_m = (l == 0) ? 3 : 6;
                        for (int m = 0; m < max_m; m++) {
                            for (int n = 0; n < 3; n++) {
                                uint8_t* pp = &p->cur_probs.coef[i][j][k][l][m][n];
                                if (vp9_rc_get_prob(&rc, 252))
                                    *pp = (uint8_t)vp9_parse_prob_update(&rc, *pp);
                            }
                        }
                    }
        }
        if ((uint32_t)i == tx_mode)
            break;
    }

    for (int i = 0; i < 3; i++)
        if (vp9_rc_get_prob(&rc, 252))
            p->cur_probs.skip[i] = (uint8_t)vp9_parse_prob_update(
                    &rc, p->cur_probs.skip[i]);

    uint32_t comppredmode = 0;
    if (!key && !intraonly) {
        for (int i = 0; i < 7; i++)
            for (int j = 0; j < 3; j++)
                if (vp9_rc_get_prob(&rc, 252))
                    p->cur_probs.inter_mode[i][j] =
                        (uint8_t)vp9_parse_prob_update(&rc,
                            p->cur_probs.inter_mode[i][j]);
        if (filtermode == V4L2_VP9_INTERP_FILTER_SWITCHABLE)
            for (int i = 0; i < 4; i++)
                for (int j = 0; j < 2; j++)
                    if (vp9_rc_get_prob(&rc, 252))
                        p->cur_probs.interp_filter[i][j] =
                            (uint8_t)vp9_parse_prob_update(&rc,
                                p->cur_probs.interp_filter[i][j]);
        for (int i = 0; i < 4; i++)
            if (vp9_rc_get_prob(&rc, 252))
                p->cur_probs.is_inter[i] =
                    (uint8_t)vp9_parse_prob_update(&rc,
                        p->cur_probs.is_inter[i]);
        if (allowcomp) {
            comppredmode = vp9_rc_get(&rc);
            if (comppredmode)
                comppredmode += vp9_rc_get(&rc);
            if (comppredmode == V4L2_VP9_REFERENCE_MODE_SELECT)
                for (int i = 0; i < 5; i++)
                    if (vp9_rc_get_prob(&rc, 252))
                        p->cur_probs.comp_mode[i] =
                            (uint8_t)vp9_parse_prob_update(&rc,
                                p->cur_probs.comp_mode[i]);
        } else {
            comppredmode = V4L2_VP9_REFERENCE_MODE_SINGLE_REFERENCE;
        }
        if (comppredmode != V4L2_VP9_REFERENCE_MODE_COMPOUND_REFERENCE)
            for (int i = 0; i < 5; i++) {
                if (vp9_rc_get_prob(&rc, 252))
                    p->cur_probs.single_ref[i][0] =
                        (uint8_t)vp9_parse_prob_update(&rc,
                            p->cur_probs.single_ref[i][0]);
                if (vp9_rc_get_prob(&rc, 252))
                    p->cur_probs.single_ref[i][1] =
                        (uint8_t)vp9_parse_prob_update(&rc,
                            p->cur_probs.single_ref[i][1]);
            }
        if (comppredmode != V4L2_VP9_REFERENCE_MODE_SINGLE_REFERENCE)
            for (int i = 0; i < 5; i++)
                if (vp9_rc_get_prob(&rc, 252))
                    p->cur_probs.comp_ref[i] =
                        (uint8_t)vp9_parse_prob_update(&rc,
                            p->cur_probs.comp_ref[i]);
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 9; j++)
                if (vp9_rc_get_prob(&rc, 252))
                    p->cur_probs.y_mode[i][j] =
                        (uint8_t)vp9_parse_prob_update(&rc,
                            p->cur_probs.y_mode[i][j]);
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
                for (int k = 0; k < 3; k++)
                    if (vp9_rc_get_prob(&rc, 252))
                        p->cur_probs.partition[i * 4 + j][k] =
                            (uint8_t)vp9_parse_prob_update(&rc,
                                p->cur_probs.partition[i * 4 + j][k]);
        for (int i = 0; i < 3; i++)
            if (vp9_rc_get_prob(&rc, 252))
                p->cur_probs.mv.joint[i] =
                    (uint8_t)((vp9_rc_get_uint(&rc, 7) << 1) | 1);
        for (int i = 0; i < 2; i++) {
            if (vp9_rc_get_prob(&rc, 252))
                p->cur_probs.mv.sign[i] =
                    (uint8_t)((vp9_rc_get_uint(&rc, 7) << 1) | 1);
            for (int j = 0; j < 10; j++)
                if (vp9_rc_get_prob(&rc, 252))
                    p->cur_probs.mv.classes[i][j] =
                        (uint8_t)((vp9_rc_get_uint(&rc, 7) << 1) | 1);
            if (vp9_rc_get_prob(&rc, 252))
                p->cur_probs.mv.class0_bit[i] =
                    (uint8_t)((vp9_rc_get_uint(&rc, 7) << 1) | 1);
            for (int j = 0; j < 10; j++)
                if (vp9_rc_get_prob(&rc, 252))
                    p->cur_probs.mv.bits[i][j] =
                        (uint8_t)((vp9_rc_get_uint(&rc, 7) << 1) | 1);
        }
        for (int i = 0; i < 2; i++) {
            for (int j = 0; j < 2; j++)
                for (int k = 0; k < 3; k++)
                    if (vp9_rc_get_prob(&rc, 252))
                        p->cur_probs.mv.class0_fr[i][j][k] =
                            (uint8_t)((vp9_rc_get_uint(&rc, 7) << 1) | 1);
            for (int j = 0; j < 3; j++)
                if (vp9_rc_get_prob(&rc, 252))
                    p->cur_probs.mv.fr[i][j] =
                        (uint8_t)((vp9_rc_get_uint(&rc, 7) << 1) | 1);
        }
        if (highprec) {
            for (int i = 0; i < 2; i++) {
                if (vp9_rc_get_prob(&rc, 252))
                    p->cur_probs.mv.class0_hp[i] =
                        (uint8_t)((vp9_rc_get_uint(&rc, 7) << 1) | 1);
                if (vp9_rc_get_prob(&rc, 252))
                    p->cur_probs.mv.hp[i] =
                        (uint8_t)((vp9_rc_get_uint(&rc, 7) << 1) | 1);
            }
        }
    }

    /* Fill the driver control struct. */
    f->profile = p->profile;
    f->bit_depth = p->bit_depth;
    f->frame_width_minus_1 = (uint16_t)(w - 1);
    f->frame_height_minus_1 = (uint16_t)(h - 1);
    f->render_width_minus_1 = (uint16_t)(rw - 1);
    f->render_height_minus_1 = (uint16_t)(rh - 1);
    f->uncompressed_header_size = (uint16_t)uncomp_size;
    f->compressed_header_size = (uint16_t)size2;
    f->tile_cols_log2 = (uint8_t)tile_cols_log2;
    f->tile_rows_log2 = (uint8_t)tile_rows_log2;
    f->frame_context_idx = save_idx;
    f->reset_frame_context = (key || errorres) ?
        V4L2_VP9_RESET_FRAME_CTX_ALL : V4L2_VP9_RESET_FRAME_CTX_NONE;
    {
        uint8_t v4l2_fm = (uint8_t)filtermode;
        if (filtermode == 0)
            v4l2_fm = V4L2_VP9_INTERP_FILTER_EIGHTTAP_SMOOTH;
        else if (filtermode == 1)
            v4l2_fm = V4L2_VP9_INTERP_FILTER_EIGHTTAP;
        f->interpolation_filter = v4l2_fm;
    }
    f->reference_mode = (uint8_t)comppredmode;
    f->quant.base_q_idx = (uint8_t)yac_qi;
    f->quant.delta_q_y_dc = (int8_t)ydc;
    f->quant.delta_q_uv_dc = (int8_t)uvdc;
    f->quant.delta_q_uv_ac = (int8_t)uvac;
    f->lf.level = (uint8_t)lf_level;
    f->lf.sharpness = (uint8_t)sharp;
    for (int i = 0; i < 4; i++)
        f->lf.ref_deltas[i] = p->lf_ref[i];
    for (int i = 0; i < 2; i++)
        f->lf.mode_deltas[i] = p->lf_mode[i];
    f->lf.flags = (lf_enabled ? V4L2_VP9_LOOP_FILTER_FLAG_DELTA_ENABLED : 0) |
        (lf_updated ? V4L2_VP9_LOOP_FILTER_FLAG_DELTA_UPDATE : 0);
    memcpy(f->seg.tree_probs, p->seg_tree_probs, sizeof(f->seg.tree_probs));
    memcpy(f->seg.pred_probs, p->seg_pred_probs, sizeof(f->seg.pred_probs));
    f->seg.flags = 0;
    if (seg_enabled) {
        f->seg.flags |= V4L2_VP9_SEGMENTATION_FLAG_ENABLED;
        if (seg_update_map)
            f->seg.flags |= V4L2_VP9_SEGMENTATION_FLAG_UPDATE_MAP;
        if (seg_temporal)
            f->seg.flags |= V4L2_VP9_SEGMENTATION_FLAG_TEMPORAL_UPDATE;
        if (seg_update_data)
            f->seg.flags |= V4L2_VP9_SEGMENTATION_FLAG_UPDATE_DATA;
        if (seg_abs)
            f->seg.flags |= V4L2_VP9_SEGMENTATION_FLAG_ABS_OR_DELTA_UPDATE;
    }
    for (int i = 0; i < 8; i++) {
        struct v4l2_vp9_segmentation* s = &f->seg;
        uint8_t mask = 0;
        if (p->seg_feat[i].q_enabled) {
            mask |= V4L2_VP9_SEGMENT_FEATURE_ENABLED(V4L2_VP9_SEG_LVL_ALT_Q);
            s->feature_data[i][V4L2_VP9_SEG_LVL_ALT_Q] = p->seg_feat[i].q_val;
        }
        if (p->seg_feat[i].lf_enabled) {
            mask |= V4L2_VP9_SEGMENT_FEATURE_ENABLED(V4L2_VP9_SEG_LVL_ALT_L);
            s->feature_data[i][V4L2_VP9_SEG_LVL_ALT_L] = p->seg_feat[i].lf_val;
        }
        if (p->seg_feat[i].ref_enabled) {
            mask |= V4L2_VP9_SEGMENT_FEATURE_ENABLED(V4L2_VP9_SEG_LVL_REF_FRAME);
            s->feature_data[i][V4L2_VP9_SEG_LVL_REF_FRAME] = p->seg_feat[i].ref_val;
        }
        if (p->seg_feat[i].skip_enabled)
            mask |= V4L2_VP9_SEGMENT_FEATURE_ENABLED(V4L2_VP9_SEG_LVL_SKIP);
        s->feature_enabled[i] = mask;
    }

    f->flags = 0;
    if (key)
        f->flags |= V4L2_VP9_FRAME_FLAG_KEY_FRAME;
    if (!invisible)
        f->flags |= V4L2_VP9_FRAME_FLAG_SHOW_FRAME;
    if (errorres)
        f->flags |= V4L2_VP9_FRAME_FLAG_ERROR_RESILIENT;
    if (intraonly)
        f->flags |= V4L2_VP9_FRAME_FLAG_INTRA_ONLY;
    if (highprec)
        f->flags |= V4L2_VP9_FRAME_FLAG_ALLOW_HIGH_PREC_MV;
    if (refreshctx)
        f->flags |= V4L2_VP9_FRAME_FLAG_REFRESH_FRAME_CTX;
    if (parallelmode)
        f->flags |= V4L2_VP9_FRAME_FLAG_PARALLEL_DEC_MODE;
    if (p->ss_h)
        f->flags |= V4L2_VP9_FRAME_FLAG_X_SUBSAMPLING;
    if (p->ss_v)
        f->flags |= V4L2_VP9_FRAME_FLAG_Y_SUBSAMPLING;
    if (p->color_range)
        f->flags |= V4L2_VP9_FRAME_FLAG_COLOR_RANGE_FULL_SWING;
    if (!key && !intraonly) {
        f->last_frame_ts = p->refs[refidx[0]].ts;
        f->golden_frame_ts = p->refs[refidx[1]].ts;
        f->alt_frame_ts = p->refs[refidx[2]].ts;
        f->ref_frame_sign_bias =
            (signbias[0] ? V4L2_VP9_SIGN_BIAS_LAST : 0) |
            (signbias[1] ? V4L2_VP9_SIGN_BIAS_GOLDEN : 0) |
            (signbias[2] ? V4L2_VP9_SIGN_BIAS_ALT : 0);
    }
    p->refreshrefmask = refreshmask;
    p->header_size = uncomp_size + size2;
    return b.err ? -1 : 0;
}

/* ------------------------------------------------------------------ */
/* Hardware sequence and buffers                                       */
/* ------------------------------------------------------------------ */

struct avd_vp9_hw_probs {
    struct {
        uint8_t tree_probs[7];
        uint8_t pred_probs[3];
    } seg;
    uint8_t tx8[2][1];
    uint8_t tx16[2][2];
    uint8_t tx32[2][3];
    uint8_t coef[1584];
    uint8_t skip[3];
    uint8_t inter_mode[7][3];
    uint8_t interp_filter[4][2];
    uint8_t is_inter[4];
    uint8_t comp_mode[5];
    uint8_t single_ref[5][2];
    uint8_t comp_ref[5];
    uint8_t y_mode[4][9];
    uint8_t uv_mode[10][9];
    uint8_t partition[16][3];
    uint8_t joint[3];
    struct {
        uint8_t sign;
        uint8_t classes[10];
        uint8_t class0_bit;
        uint8_t bits[10];
    } mv_comp[2];
    struct {
        uint8_t class0_fr[2][3];
        uint8_t fr[3];
    } mv_fr[2];
    struct {
        uint8_t class0_hp;
        uint8_t hp;
    } mv_hp[2];
};

typedef char avd_vp9_probs_size_check[
    (sizeof(struct avd_vp9_hw_probs) == 1905) ? 1 : -1];

struct avd_vp9_hw_counts {
    uint32_t padding;
    uint32_t tx8p[2][2];
    uint32_t tx16p[2][3];
    uint32_t tx32p[2][4];
    uint32_t eob_0[528];
    uint32_t ref_cnt[2112];
    uint32_t skip[3][2];
    uint32_t mv_mode[7][4];
    uint32_t filter[4][3];
    uint32_t intra_inter[4][2];
    uint32_t comp[5][2];
    uint32_t single_ref[5][2][2];
    uint32_t comp_ref[5][2];
    uint32_t y_mode[4][10];
    uint32_t uv_mode[10][10];
    uint32_t partition[16][4];
    uint32_t mv_joint[4];
    struct {
        uint32_t sign[2];
        uint32_t classes[11];
        uint32_t class0[2];
        uint32_t bits[10][2];
    } mv_comp[2];
    struct {
        uint32_t class0_fr[2][4];
        uint32_t fr[4];
    } mv_fr[2];
    struct {
        uint32_t class0_hp[2];
        uint32_t hp[2];
    } mv_hp[2];
};

typedef char avd_vp9_counts_size_check[
    (sizeof(struct avd_vp9_hw_counts) == 12252) ? 1 : -1];

struct avd_vp9_frame_info {
    bool valid;
    uint32_t flags;
    uint32_t width;
    uint32_t height;
    uint64_t timestamp;
    uint64_t color;
    struct v4l2_vp9_segmentation seg;
    struct v4l2_vp9_loop_filter lf;
    uint8_t frame_context_idx;
    uint8_t tx_mode;
    uint8_t reference_mode;
    uint8_t interpolation_filter;
};

struct avd_vp9_state {
    struct avd_vp9_parser p;
    struct avd_vp9_frame_info cur;
    struct avd_vp9_frame_info last;
    bool seg_reset;
    unsigned seg_cur;
    struct avd_buf seg_buf[2];
    struct {
        struct avd_buf pipe_state;
        struct avd_buf probs;
        struct avd_buf counts;
        struct avd_buf color;
        struct avd_buf ip_above;
        struct avd_buf lf_above;
        struct avd_buf lf_left;
        struct avd_buf lf_left_info;
        struct avd_buf az_left;
        struct avd_buf above_info;
    } b;
    uint32_t submit_num;
    uint32_t disp_w, disp_h;
};

static bool avd_vp9_needs_counts(uint32_t flags)
{
    return (flags & V4L2_VP9_FRAME_FLAG_REFRESH_FRAME_CTX) &&
        !(flags & (V4L2_VP9_FRAME_FLAG_PARALLEL_DEC_MODE |
                   V4L2_VP9_FRAME_FLAG_ERROR_RESILIENT));
}

static bool avd_vp9_same_size(const struct v4l2_ctrl_vp9_frame* f,
        const struct avd_vp9_frame_info* last)
{
    return last->width == f->frame_width_minus_1 + 1 &&
        last->height == f->frame_height_minus_1 + 1;
}

static bool avd_vp9_uses_prev_mv(const struct v4l2_ctrl_vp9_frame* f,
        const struct avd_vp9_frame_info* last)
{
    return !(f->flags & (V4L2_VP9_FRAME_FLAG_ERROR_RESILIENT |
                         V4L2_VP9_FRAME_FLAG_KEY_FRAME |
                         V4L2_VP9_FRAME_FLAG_INTRA_ONLY)) &&
        last->valid &&
        (last->flags & V4L2_VP9_FRAME_FLAG_SHOW_FRAME) &&
        !(last->flags & (V4L2_VP9_FRAME_FLAG_KEY_FRAME |
                         V4L2_VP9_FRAME_FLAG_INTRA_ONLY)) &&
        avd_vp9_same_size(f, last);
}

static uint32_t avd_vp9_seg_features(const struct v4l2_ctrl_vp9_frame* f,
        unsigned segid)
{
    const struct v4l2_vp9_segmentation* seg = &f->seg;
    uint32_t v = 0;
    if (!(seg->flags & V4L2_VP9_SEGMENTATION_FLAG_ENABLED))
        return 0;
    v |= VP9_FEAT_LVL_ALT_Q_EN(v4l2_vp9_seg_feat_enabled(
                seg->feature_enabled, V4L2_VP9_SEG_LVL_ALT_Q, segid));
    v |= VP9_FEAT_LVL_ALT_Q(seg->feature_data[segid][V4L2_VP9_SEG_LVL_ALT_Q]);
    v |= VP9_FEAT_LVL_ALT_L_EN(v4l2_vp9_seg_feat_enabled(
                seg->feature_enabled, V4L2_VP9_SEG_LVL_ALT_L, segid));
    v |= VP9_FEAT_LVL_ALT_L(seg->feature_data[segid][V4L2_VP9_SEG_LVL_ALT_L]);
    v |= VP9_FEAT_LVL_REF_FRAME_EN(v4l2_vp9_seg_feat_enabled(
                seg->feature_enabled, V4L2_VP9_SEG_LVL_REF_FRAME, segid));
    v |= VP9_FEAT_LVL_REF_FRAME(
            seg->feature_data[segid][V4L2_VP9_SEG_LVL_REF_FRAME]);
    v |= VP9_FEAT_LVL_SKIP_EN(v4l2_vp9_seg_feat_enabled(
                seg->feature_enabled, V4L2_VP9_SEG_LVL_SKIP, segid));
    return v;
}

static uint32_t avd_vp9_make_flags1(struct avd_vp9_state* v,
        const struct v4l2_ctrl_vp9_frame* f,
        struct avd_frame_slot* dst)
{
    bool intra = !!(f->flags & (V4L2_VP9_FRAME_FLAG_KEY_FRAME |
                V4L2_VP9_FRAME_FLAG_INTRA_ONLY));
    (void)dst;
    uint32_t flags = VP9_REF_SEL_LAST(VP9_LAST_FRAME);
    flags |= VP9_REF_BIAS_LAST(f->ref_frame_sign_bias & V4L2_VP9_SIGN_BIAS_LAST);
    bool golden_last = intra ||
        f->golden_frame_ts == f->last_frame_ts;
    bool alt_last = intra || f->alt_frame_ts == f->last_frame_ts;
    bool alt_golden = intra || f->alt_frame_ts == f->golden_frame_ts;
    flags |= VP9_REF_SEL_GOLDEN(golden_last ? VP9_LAST_FRAME : VP9_GOLDEN_FRAME);
    flags |= VP9_REF_BIAS_GOLDEN(f->ref_frame_sign_bias & V4L2_VP9_SIGN_BIAS_GOLDEN);
    flags |= VP9_REF_SEL_ALT(alt_last ? VP9_LAST_FRAME :
            (alt_golden ? VP9_GOLDEN_FRAME : VP9_ALTREF_FRAME));
    flags |= VP9_REF_BIAS_ALT(f->ref_frame_sign_bias & V4L2_VP9_SIGN_BIAS_ALT);
    flags |= VP9_REFERENCE_MODE(f->reference_mode);
    flags |= VP9_PARALLEL_DEC(f->flags & V4L2_VP9_FRAME_FLAG_PARALLEL_DEC_MODE);
    flags |= VP9_REFRESH_CTX(f->flags & V4L2_VP9_FRAME_FLAG_REFRESH_FRAME_CTX);
    flags |= VP9_INTERP_FILTER(f->interpolation_filter);
    flags |= VP9_HIGH_PREC_MV(f->flags & V4L2_VP9_FRAME_FLAG_ALLOW_HIGH_PREC_MV);
    flags |= VP9_ERR_RES(f->flags & V4L2_VP9_FRAME_FLAG_ERROR_RESILIENT);
    flags |= VP9_SEG_ABS(f->seg.flags & V4L2_VP9_SEGMENTATION_FLAG_ABS_OR_DELTA_UPDATE);
    flags |= VP9_SEG_UDATA_TEMP(
            (f->seg.flags & V4L2_VP9_SEGMENTATION_FLAG_UPDATE_DATA) &&
            (f->seg.flags & V4L2_VP9_SEGMENTATION_FLAG_TEMPORAL_UPDATE));
    flags |= VP9_SEG_UPDATE_MAP(f->seg.flags & V4L2_VP9_SEGMENTATION_FLAG_UPDATE_MAP);
    flags |= VP9_SEG_ENABLED(f->seg.flags & V4L2_VP9_SEGMENTATION_FLAG_ENABLED);
    flags |= VP9_HAS_REF(avd_vp9_uses_prev_mv(f, &v->last));
    flags |= VP9_SEG_RESET(
            (f->seg.flags & V4L2_VP9_SEGMENTATION_FLAG_ENABLED) &&
            ((f->flags & (V4L2_VP9_FRAME_FLAG_KEY_FRAME |
                          V4L2_VP9_FRAME_FLAG_INTRA_ONLY |
                          V4L2_VP9_FRAME_FLAG_ERROR_RESILIENT)) ||
             v->seg_reset ||
             (v->last.valid &&
              !(v->last.seg.flags & V4L2_VP9_SEGMENTATION_FLAG_ENABLED) &&
              (v->last.flags & (V4L2_VP9_FRAME_FLAG_KEY_FRAME |
                                V4L2_VP9_FRAME_FLAG_INTRA_ONLY |
                                V4L2_VP9_FRAME_FLAG_ERROR_RESILIENT)))));
    return flags;
}

static void avd_vp9_init_probs(struct avd_vp9_state* v,
        const struct v4l2_ctrl_vp9_frame* f,
        const struct v4l2_vp9_frame_context* probs,
        struct avd_vp9_hw_probs* dst)
{
    bool intra = !!(f->flags & (V4L2_VP9_FRAME_FLAG_KEY_FRAME |
                V4L2_VP9_FRAME_FLAG_INTRA_ONLY));
    int count = 0;
    memset(dst, 0, sizeof(*dst));
    memcpy(dst->tx8, probs->tx8, sizeof(dst->tx8));
    memcpy(dst->tx16, probs->tx16, sizeof(dst->tx16));
    memcpy(dst->tx32, probs->tx32, sizeof(dst->tx32));
    memcpy(dst->skip, probs->skip, sizeof(dst->skip));
    memcpy(dst->inter_mode, probs->inter_mode, sizeof(dst->inter_mode));
    memcpy(dst->interp_filter, probs->interp_filter, sizeof(dst->interp_filter));
    memcpy(dst->is_inter, probs->is_inter, sizeof(dst->is_inter));
    memcpy(dst->comp_mode, probs->comp_mode, sizeof(dst->comp_mode));
    memcpy(dst->single_ref, probs->single_ref, sizeof(dst->single_ref));
    memcpy(dst->comp_ref, probs->comp_ref, sizeof(dst->comp_ref));
    memcpy(dst->y_mode, probs->y_mode, sizeof(dst->y_mode));
    if (intra) {
        memcpy(dst->partition, v4l2_vp9_kf_partition_probs,
                sizeof(dst->partition));
        memcpy(dst->uv_mode, v4l2_vp9_kf_uv_mode_prob, sizeof(dst->uv_mode));
    } else {
        memcpy(dst->partition, probs->partition, sizeof(dst->partition));
        memcpy(dst->uv_mode, probs->uv_mode, sizeof(dst->uv_mode));
    }
    memcpy(dst->joint, probs->mv.joint, 3);
    memcpy(dst->mv_comp[0].classes, probs->mv.classes[0], 10);
    memcpy(dst->mv_comp[1].classes, probs->mv.classes[1], 10);
    memcpy(dst->mv_comp[0].bits, probs->mv.bits[0], 10);
    memcpy(dst->mv_comp[1].bits, probs->mv.bits[1], 10);
    for (int i = 0; i < 2; i++) {
        dst->mv_comp[i].sign = probs->mv.sign[i];
        dst->mv_comp[i].class0_bit = probs->mv.class0_bit[i];
        dst->mv_fr[i].class0_fr[0][0] = probs->mv.class0_fr[i][0][0];
        dst->mv_fr[i].class0_fr[0][1] = probs->mv.class0_fr[i][0][1];
        dst->mv_fr[i].class0_fr[0][2] = probs->mv.class0_fr[i][0][2];
        dst->mv_fr[i].class0_fr[1][0] = probs->mv.class0_fr[i][1][0];
        dst->mv_fr[i].class0_fr[1][1] = probs->mv.class0_fr[i][1][1];
        dst->mv_fr[i].class0_fr[1][2] = probs->mv.class0_fr[i][1][2];
        memcpy(dst->mv_fr[i].fr, probs->mv.fr[i], 3);
        dst->mv_hp[i].class0_hp = probs->mv.class0_hp[i];
        dst->mv_hp[i].hp = probs->mv.hp[i];
    }
    for (int t = 0; t < 4; t++)
        for (int i = 0; i < 2; i++)
            for (int j = 0; j < 2; j++)
                for (int k = 0; k < 6; k++) {
                    int max_l = (k == 0) ? 3 : 6;
                    for (int l = 0; l < max_l; l++)
                        for (int n = 0; n < 3; n++)
                            dst->coef[count++] = probs->coef[t][i][j][k][l][n];
                }
    memcpy(dst->seg.tree_probs, f->seg.tree_probs, 7);
    memcpy(dst->seg.pred_probs, f->seg.pred_probs, 3);
}

static int avd_vp9_alloc_bufs(struct avd_ctx* ctx, struct avd_vp9_state* v,
        uint32_t w, uint32_t h)
{
    struct avd_vp9_hw_probs* dummy = NULL;
    (void)dummy;
    if (avd_buf_ensure(ctx, &v->b.pipe_state, 0x200, "vp9_pipe") != 0 ||
        avd_buf_ensure(ctx, &v->b.probs, sizeof(struct avd_vp9_hw_probs),
            "vp9_probs") != 0 ||
        avd_buf_ensure(ctx, &v->b.counts, sizeof(struct avd_vp9_hw_counts),
            "vp9_counts") != 0 ||
        avd_buf_ensure(ctx, &v->b.color,
            div_round_up(w, 16) * div_round_up(h, 64) * 144, "vp9_color") != 0 ||
        avd_buf_ensure(ctx, &v->b.ip_above,
            div_round_up(w, 16) * 4 * 8 + (16 - 1) * 128, "vp9_ip_above") != 0 ||
        avd_buf_ensure(ctx, &v->b.lf_above,
            div_round_up(w, 8) * 16 * 8, "vp9_lf_above") != 0 ||
        avd_buf_ensure(ctx, &v->b.lf_left,
            div_round_up(h, 8) * 16 * 8, "vp9_lf_left") != 0 ||
        avd_buf_ensure(ctx, &v->b.lf_left_info,
            div_round_up(h, 64) * 16, "vp9_lf_left_info") != 0 ||
        avd_buf_ensure(ctx, &v->b.az_left,
            8 * 36 * div_round_up(h, 8) + 8 * 18 * div_round_up(h, 16),
            "vp9_az_left") != 0 ||
        avd_buf_ensure(ctx, &v->b.above_info,
            div_round_up(w, 64) * 288 + (16 - 1) * 128, "vp9_above_info") != 0)
        return -1;
    uint32_t seg_size = div_round_up(w, 64) * div_round_up(h, 64) * 24;
    if (seg_size < 16)
        seg_size = 16;
    if (avd_buf_ensure(ctx, &v->seg_buf[0], seg_size, "vp9_seg0") != 0 ||
        avd_buf_ensure(ctx, &v->seg_buf[1], seg_size, "vp9_seg1") != 0)
        return -1;
    return 0;
}

static void avd_vp9_update_probs(struct avd_ctx* ctx, struct avd_vp9_state* v,
        struct avd_vp9_frame_info* prev)
{
    const struct v4l2_ctrl_vp9_frame* f = &v->p.frame;
    if (!(v->cur.flags & V4L2_VP9_FRAME_FLAG_REFRESH_FRAME_CTX) ||
            (v->cur.flags & V4L2_VP9_FRAME_FLAG_ERROR_RESILIENT))
        return;
    if (avd_vp9_needs_counts(v->cur.flags)) {
        struct avd_vp9_hw_counts* hw = (struct avd_vp9_hw_counts*)v->b.counts.cpu;
        struct v4l2_vp9_frame_symbol_counts sym;
        memset(&sym, 0, sizeof(sym));
        uint32_t tx16p_local[2][4] = {{0}};
        uint32_t sign_local[2][2], classes_local[2][11], class0_local[2][2];
        uint32_t bits_local[2][10][2], class0_fp_local[2][2][4], fp_local[2][4];
        uint32_t class0_hp_local[2][2], hp_local[2][2];
        for (int i = 0; i < 2; i++) {
            memcpy(tx16p_local[i], hw->tx16p[i], sizeof(hw->tx16p[0]));
            memcpy(sign_local[i], hw->mv_comp[i].sign, sizeof(sign_local[0]));
            memcpy(classes_local[i], hw->mv_comp[i].classes,
                    sizeof(classes_local[0]));
            memcpy(class0_local[i], hw->mv_comp[i].class0, sizeof(class0_local[0]));
            memcpy(bits_local[i], hw->mv_comp[i].bits, sizeof(bits_local[0]));
            memcpy(class0_fp_local[i], hw->mv_fr[i].class0_fr,
                    sizeof(class0_fp_local[0]));
            memcpy(fp_local[i], hw->mv_fr[i].fr, sizeof(fp_local[0]));
            memcpy(class0_hp_local[i], hw->mv_hp[i].class0_hp,
                    sizeof(class0_hp_local[0]));
            memcpy(hp_local[i], hw->mv_hp[i].hp, sizeof(hp_local[0]));
        }
        sym.intra_inter = &hw->intra_inter;
        sym.y_mode = &hw->y_mode;
        sym.uv_mode = &hw->uv_mode;
        sym.comp = &hw->comp;
        sym.comp_ref = &hw->comp_ref;
        sym.single_ref = &hw->single_ref;
        sym.filter = &hw->filter;
        sym.mv_mode = &hw->mv_mode;
        sym.mv_joint = &hw->mv_joint;
        sym.tx8p = &hw->tx8p;
        sym.tx32p = &hw->tx32p;
        sym.partition = &hw->partition;
        sym.skip = &hw->skip;
        sym.tx16p = (uint32_t (*)[2][4])&tx16p_local;
        sym.sign = (uint32_t (*)[2][2])&sign_local;
        sym.classes = (uint32_t (*)[2][11])&classes_local;
        sym.class0 = (uint32_t (*)[2][2])&class0_local;
        sym.bits = (uint32_t (*)[2][10][2])&bits_local;
        sym.class0_fp = (uint32_t (*)[2][2][4])&class0_fp_local;
        sym.fp = (uint32_t (*)[2][4])&fp_local;
        sym.class0_hp = (uint32_t (*)[2][2])&class0_hp_local;
        sym.hp = (uint32_t (*)[2][2])&hp_local;
        int coeff_cnts = 0, eob_cnts = 0;
        for (int t = 0; t < 4; t++)
            for (int i = 0; i < 2; i++)
                for (int j = 0; j < 2; j++)
                    for (int k = 0; k < 6; k++) {
                        int max_l = (k == 0) ? 3 : 6;
                        for (int l = 0; l < max_l; l++) {
                            sym.coeff[t][i][j][k][l] =
                                (uint32_t (*)[3])&hw->ref_cnt[coeff_cnts];
                            coeff_cnts += 3;
                            sym.eob[t][i][j][k][l][0] = &hw->eob_0[eob_cnts++];
                            sym.eob[t][i][j][k][l][1] =
                                &hw->ref_cnt[coeff_cnts++];
                        }
                    }
        bool frame_is_intra = !!(v->cur.flags &
                (V4L2_VP9_FRAME_FLAG_KEY_FRAME |
                 V4L2_VP9_FRAME_FLAG_INTRA_ONLY));
        bool use_128 = !prev->valid ||
            !!(prev->flags & V4L2_VP9_FRAME_FLAG_KEY_FRAME);
        (void)f;
        v4l2_vp9_adapt_coef_probs(&v->p.cur_probs, &sym, use_128,
                frame_is_intra);
        if (!frame_is_intra)
            v4l2_vp9_adapt_noncoef_probs(&v->p.cur_probs, &sym,
                    v->cur.reference_mode, v->cur.interpolation_filter,
                    v->cur.tx_mode, v->cur.flags);
    }
    memcpy(&v->p.frame_ctx[v->p.save_ctx_idx], &v->p.cur_probs,
            sizeof(v->p.cur_probs));
}

static void avd_vp9_stream_refs(struct avd_ctx* ctx,
        const struct v4l2_ctrl_vp9_frame* f,
        const struct avd_frame_slot* refs[3],
        const uint32_t ref_w[3], const uint32_t ref_h[3])
{
    uint32_t dst_w = f->frame_width_minus_1 + 1;
    uint32_t dst_h = f->frame_height_minus_1 + 1;
    push_inst(ctx, 0);
    push_inst(ctx, 0);
    push_inst(ctx, 0);
    for (int i = 0; i < 3; i++) {
        if (!refs[i]) {
            ctx->job.overflow = true;
            return;
        }
        uint64_t addr_i = refs[i]->buf.iova + ctx->comp.start_offset;
        uint32_t xscale = (ref_w[i] << VP9_REF_SCALE_SHIFT) / dst_w;
        uint32_t yscale = (ref_h[i] << VP9_REF_SCALE_SHIFT) / dst_h;
        push_inst(ctx, AVD_REF_FLAG_CONST);
        push_inst(ctx, AVD_HDR_HEIGHT(ref_h[i] - 1) |
                AVD_HDR_WIDTH(ref_w[i] - 1));
        push_inst(ctx, AVD_HDR_HEIGHT(yscale) | AVD_HDR_WIDTH(xscale));
        push_comp(ctx, addr_i, ctx->comp.offsets);
    }
}

struct avd_vp9_run {
    const struct v4l2_ctrl_vp9_frame* frame;
    const struct v4l2_vp9_frame_context* probs;
    uint64_t coded_in, y_out, uv_out, comp_out;
    uint32_t payload;
    struct avd_frame_slot* dst;
};

static void avd_vp9_header(struct avd_ctx* ctx, struct avd_vp9_state* v,
        struct avd_vp9_run* run)
{
    const struct v4l2_ctrl_vp9_frame* f = run->frame;
    bool intra = !!(f->flags & (V4L2_VP9_FRAME_FLAG_KEY_FRAME |
                V4L2_VP9_FRAME_FLAG_INTRA_ONLY));
    uint32_t bytesperline = ctx->stride;
    push_inst(ctx, AVD_OP_HDR | AVD_OP_HDR_FLAG_DECOMP(ctx->decomp) |
            AVD_OP_HDR_FLAG_INTRA(intra) | AVD_OP_HDR_CONST |
            AVD_OP_HDR_FLAG_PIPE_STATE(1));
    push_inst(ctx, AVD_HDR_CODEC_MODE(AVD_CODEC_VP9));
    push_inst(ctx, AVD_HDR_HEIGHT(f->frame_height_minus_1) |
            AVD_HDR_WIDTH(f->frame_width_minus_1));
    push_inst(ctx, 0);
    push_inst(ctx, AVD_HDR_HEIGHT(f->frame_height_minus_1) |
            AVD_HDR_WIDTH(f->frame_width_minus_1));
    push_inst(ctx, AVD_HDR_COMMON_CHROMA_FORMAT(1) |
            AVD_HDR_COMMON_BIT_DEPTH_C(f->profile) |
            AVD_HDR_COMMON_BIT_DEPTH_L(f->bit_depth - 8) |
            AVD_HDR_COMMON_LUMA_CBS(3) |
            AVD_HDR_COMMON_LUMA_TBS(v->p.tx_mode < 3 ? v->p.tx_mode : 3) |
            AVD_HDR_COMMON_FLAG0(v->p.tx_mode & V4L2_VP9_TX_MODE_SELECT));
    push_inst(ctx, avd_vp9_make_flags1(v, f, run->dst));
    for (int i = 0; i < 8; i++)
        push_inst(ctx, avd_vp9_seg_features(f, i));
    push_inst(ctx, AVD_HDR_FEAT_VP9);
    push_inst(ctx, 0);
    push_inst(ctx, 0);
    push_address(ctx, v->b.counts.iova);
    push_address(ctx, v->b.probs.iova);
    push_address(ctx, v->b.above_info.iova);
    push_address(ctx, v->seg_buf[v->seg_cur].iova);
    push_address(ctx, v->seg_buf[v->seg_cur].iova);
    push_address(ctx, v->b.color.iova);
    push_address(ctx, avd_vp9_uses_prev_mv(f, &v->last) ?
            v->last.color : v->b.color.iova);
    push_inst(ctx, VP9_Q_IDX(f->quant.base_q_idx) |
            VP9_Q_DC_Y(f->quant.delta_q_y_dc) |
            VP9_Q_DC_UV(f->quant.delta_q_uv_dc) |
            VP9_Q_AC_UV(f->quant.delta_q_uv_ac));
    push_inst(ctx, VP9_LF_SHARPNESS(f->lf.sharpness) |
            ((f->lf.flags & V4L2_VP9_LOOP_FILTER_FLAG_DELTA_ENABLED) ?
             (VP9_LF_REF0(f->lf.ref_deltas[0]) |
              VP9_LF_REF1(f->lf.ref_deltas[1]) |
              VP9_LF_REF2(f->lf.ref_deltas[2]) |
              VP9_LF_REF3(f->lf.ref_deltas[3])) : 0));
    push_inst(ctx, VP9_LF_LV(f->lf.level) |
            ((f->lf.flags & V4L2_VP9_LOOP_FILTER_FLAG_DELTA_ENABLED) ?
             (VP9_LF_MODE0(f->lf.mode_deltas[0]) |
              VP9_LF_MODE1(f->lf.mode_deltas[1])) : 0));
    push_inst(ctx, 0);
    push_inst(ctx, 0);
    push_address(ctx, v->b.pipe_state.iova);
    push_address(ctx, v->b.ip_above.iova);
    push_address(ctx, v->b.lf_above.iova);
    push_address(ctx, 0);
    push_address(ctx, v->b.lf_left.iova);
    push_address(ctx, v->b.lf_left_info.iova);
    push_address(ctx, v->b.az_left.iova);
    push_inst(ctx, 0);
    push_comp(ctx, run->comp_out, ctx->comp.offsets);
    push_address(ctx, 0);
    push_address(ctx, run->y_out);
    push_inst(ctx, bytesperline);
    push_address(ctx, run->uv_out);
    push_inst(ctx, bytesperline);
    push_inst(ctx, 0);
    push_inst(ctx, AVD_HDR_HEIGHT(f->frame_height_minus_1) |
            AVD_HDR_WIDTH(f->frame_width_minus_1));
    if (!intra) {
        uint64_t ts[3] = { f->last_frame_ts, f->golden_frame_ts,
            f->alt_frame_ts };
        const struct avd_frame_slot* refs[3] = { NULL, NULL, NULL };
        uint32_t rw[3] = { 0, 0, 0 }, rh[3] = { 0, 0, 0 };
        for (int i = 0; i < 3; i++) {
            refs[i] = find_slot_serial(ctx, ts[i]);
            if (!refs[i]) {
                printf("avd: vp9 missing ref slot ts=%llu\n",
                        (unsigned long long)ts[i]);
                ctx->job.overflow = true;
                return;
            }
            rw[i] = refs[i]->vp9_width;
            rh[i] = refs[i]->vp9_height;
            if (!rw[i] || !rh[i]) {
                rw[i] = f->frame_width_minus_1 + 1;
                rh[i] = f->frame_height_minus_1 + 1;
            }
            uint32_t dw = f->frame_width_minus_1 + 1;
            uint32_t dh = f->frame_height_minus_1 + 1;
            if ((uint64_t)rw[i] > 2ull * dw || (uint64_t)dw > 16ull * rw[i] ||
                    (uint64_t)rh[i] > 2ull * dh || (uint64_t)dh > 16ull * rh[i]) {
                printf("avd: vp9 invalid ref scale %ux%u -> %ux%u\n",
                        rw[i], rh[i], dw, dh);
                ctx->job.overflow = true;
                return;
            }
        }
        avd_vp9_stream_refs(ctx, f, refs, rw, rh);
    }
}

static int avd_vp9_next_tile(const uint8_t* data, uint32_t payload, bool last,
        uint32_t* offset, uint32_t* size)
{
    uint32_t off = *offset, tile_size;
    if (!data || off > payload)
        return -1;
    if (last) {
        tile_size = payload - off;
    } else {
        if (payload - off < 4)
            return -1;
        tile_size = ((uint32_t)data[off] << 24) |
            ((uint32_t)data[off + 1] << 16) |
            ((uint32_t)data[off + 2] << 8) | data[off + 3];
        off += 4;
        if (tile_size > payload - off)
            return -1;
    }
    if (!tile_size)
        return -1;
    *offset = off;
    *size = tile_size;
    return 0;
}

static int avd_vp9_set_tiles(struct avd_ctx* ctx, struct avd_vp9_state* v,
        struct avd_vp9_run* run)
{
    const struct v4l2_ctrl_vp9_frame* f = run->frame;
    const uint8_t* data = ctx->input.cpu;
    uint32_t payload = run->payload;
    uint32_t offset = f->uncompressed_header_size + f->compressed_header_size;
    uint32_t rows = 1u << f->tile_rows_log2;
    uint32_t cols = 1u << f->tile_cols_log2;
    uint32_t sb_cols = (((f->frame_width_minus_1 + 8) >> 3) + 7) >> 3;
    uint32_t sb_rows = (((f->frame_height_minus_1 + 8) >> 3) + 7) >> 3;
    for (uint32_t row = 0; row < rows; row++) {
        for (uint32_t col = 0; col < cols; col++) {
            uint32_t tile_size;
            if (avd_vp9_next_tile(data, payload,
                        row == rows - 1 && col == cols - 1,
                        &offset, &tile_size) != 0) {
                printf("avd: vp9 bad tile row=%u col=%u off=%u payload=%u\n",
                        row, col, offset, payload);
                return -1;
            }
            ctx->job.num++;
            push_coded_data(ctx, run->coded_in + offset, 0);
            push_inst(ctx, tile_size);
            push_inst(ctx, AVD_OP_SL_DIM_START |
                    AVD_OP_SL_DIM_START_Y((row * sb_rows) / rows) |
                    AVD_OP_SL_DIM_START_X((col * sb_cols) / cols));
            push_inst(ctx, AVD_SL_DIM_END_COL(col) |
                    AVD_SL_DIM_END_Y(((row + 1) * sb_rows) / rows - 1) |
                    AVD_SL_DIM_END_X(((col + 1) * sb_cols) / cols - 1));
            offset += tile_size;
            v->submit_num++;
        }
    }
    return 0;
}

static void avd_vp9_clear_stream(struct avd_ctx* ctx)
{
    struct avd_vp9_state* v = (struct avd_vp9_state*)ctx->vp9_state;
    if (!v)
        return;
    avd_vp9_parser_init(&v->p);
    memset(&v->cur, 0, sizeof(v->cur));
    memset(&v->last, 0, sizeof(v->last));
    v->seg_reset = false;
    v->seg_cur = 0;
    v->submit_num = 0;
    if (v->seg_buf[0].cpu)
        memset(v->seg_buf[0].cpu, 0, v->seg_buf[0].size);
    if (v->seg_buf[1].cpu)
        memset(v->seg_buf[1].cpu, 0, v->seg_buf[1].size);
    for (int i = 0; i < ctx->nslots; i++) {
        ctx->slots[i].in_use = false;
        ctx->slots[i].in_dpb = false;
        ctx->slots[i].vp9_width = 0;
        ctx->slots[i].vp9_height = 0;
    }
}

static int avd_vp9_init_codec(struct avd_ctx* ctx, struct avd_vp9_state* v,
        uint32_t fw, uint32_t fh)
{
    uint32_t aw = align_up(fw, 64);
    uint32_t ah = align_up(fh, 16);
    if (aw < 64) aw = 64;
    if (ah < 64) ah = 64;
    if (!v->b.color.cpu || ctx->width != aw || ctx->height != ah ||
            v->disp_w != fw || v->disp_h != fh) {
        ctx->width = aw;
        ctx->height = ah;
        ctx->stride = aw;
        v->disp_w = fw;
        v->disp_h = fh;
        ctx->image_fmt = 1;
        ctx->decomp = true;
        ctx->is_hevc = false;
        ctx->linear_size = ctx->stride * fh * 3 / 2;
        fill_comp(&ctx->comp, aw, ah);
        ctx->comp.start_offset = align_up(ctx->stride * ah * 3 / 2, 256);
        ctx->frame_size = ctx->comp.start_offset + ctx->comp.size;
        ctx->fifo_size = avd_fifo_size(aw, ah);
        printf("avd: vp9 %ux%u (aligned %ux%u) stride=%u linear=%u comp=%u+%u frame=%u fifo=%u\n",
                fw, fh, aw, ah, ctx->stride, ctx->linear_size,
                ctx->comp.start_offset, ctx->comp.size, ctx->frame_size,
                ctx->fifo_size);
        if (avd_buf_ensure(ctx, &ctx->fifo_inst, ctx->fifo_size, "vp9_fifo") != 0)
            return -1;
        if (avd_vp9_alloc_bufs(ctx, v, aw, ah) != 0)
            return -1;
        ctx->nslots = 12;
        ctx->next_serial = 0;
        for (int i = 0; i < ctx->nslots; i++) {
            struct avd_frame_slot* s = &ctx->slots[i];
            struct avd_buf saved = s->buf;
            memset(s, 0, sizeof(*s));
            s->buf = saved;
            if (avd_buf_ensure(ctx, &s->buf, ctx->frame_size, "vp9_frame") != 0)
                return -1;
        }
        memset(v->p.refs, 0, sizeof(v->p.refs));
        v->last.valid = false;
        v->seg_reset = false;
        v->seg_cur = 0;
    }
    return 0;
}

static int avd_vp9_ensure_state(struct avd_ctx* ctx)
{
    if (!ctx->vp9_state) {
        struct avd_vp9_state* v = (struct avd_vp9_state*)calloc(1,
                sizeof(*v));
        if (!v)
            return -1;
        avd_vp9_parser_init(&v->p);
        ctx->vp9_state = v;
    }
    return 0;
}

static int avd_vp9_decode_packet(struct avd_ctx* ctx, const uint8_t* data,
        uint32_t len, uint8_t* out_buf, uint32_t out_cap, uint32_t* out_len,
        uint32_t* out_w, uint32_t* out_h, uint32_t* out_stride, int frame_no,
        bool quiet)
{
    if (!ctx || !data || len == 0)
        return -1;
    if (out_len) *out_len = 0;
    if (avd_vp9_ensure_state(ctx) != 0)
        return -1;
    struct avd_vp9_state* v = (struct avd_vp9_state*)ctx->vp9_state;
    if (avd_vp9_parse_header(&v->p, data, len) != 0)
        return -1;
    struct v4l2_ctrl_vp9_frame* f = &v->p.frame;
    if (v->p.profile != 0 || v->p.bit_depth != 8) {
        printf("avd: vp9 profile=%u depth=%u unsupported\n",
                v->p.profile, v->p.bit_depth);
        return -1;
    }
    if (v->p.show_existing) {
        uint8_t idx = v->p.show_idx;
        struct avd_frame_slot* ref = find_slot_serial(ctx, v->p.refs[idx].ts);
        if (!ref)
            return -1;
        if (out_w) *out_w = v->disp_w;
        if (out_h) *out_h = v->disp_h;
        if (out_stride) *out_stride = ctx->stride;
        if (out_buf) {
            if (out_cap < ctx->linear_size)
                return -1;
            memcpy(out_buf, ref->buf.cpu, ctx->linear_size);
        }
        if (out_len) *out_len = ctx->linear_size;
        return 0;
    }
    uint32_t fw = f->frame_width_minus_1 + 1;
    uint32_t fh = f->frame_height_minus_1 + 1;
    if (!f->frame_width_minus_1 || !f->frame_height_minus_1)
        return -1;
    if (avd_vp9_init_codec(ctx, v, fw, fh) != 0)
        return -1;
    if (ctx->input.size < len) {
        if (ctx->input.cpu)
            avd_dma_free(ctx, &ctx->input);
        if (avd_dma_alloc(ctx, &ctx->input, align_up(len, 65536), "vp9_input") != 0)
            return -1;
        dart_flush_sid(ctx, 0);
        dart_flush_sid(ctx, 1);
    }
    memcpy(ctx->input.cpu, data, len);
    struct avd_frame_slot* slot = choose_slot(ctx);
    if (!slot) {
        printf("avd: vp9 frame %d no free slot\n", frame_no);
        return -1;
    }
    slot->vp9_width = fw;
    slot->vp9_height = fh;
    uint32_t num_tiles = (1u << f->tile_rows_log2) *
        (1u << f->tile_cols_log2);
    if (avd_init_job(ctx, AVD_CODEC_VP9, num_tiles + 1) != 0) {
        slot->in_use = false;
        return -1;
    }
    bool past_indep = !!(f->flags & (V4L2_VP9_FRAME_FLAG_KEY_FRAME |
                V4L2_VP9_FRAME_FLAG_INTRA_ONLY |
                V4L2_VP9_FRAME_FLAG_ERROR_RESILIENT));
    if (v->last.valid &&
            (past_indep || !avd_vp9_same_size(f, &v->last))) {
        v->seg_cur ^= 1;
        if (v->seg_buf[v->seg_cur].cpu)
            memset(v->seg_buf[v->seg_cur].cpu, 0, v->seg_buf[v->seg_cur].size);
        v->seg_reset = true;
    } else if (past_indep) {
        v->seg_reset = true;
    }
    memset(&v->cur, 0, sizeof(v->cur));
    v->cur.valid = true;
    v->cur.flags = f->flags;
    v->cur.width = fw;
    v->cur.height = fh;
    v->cur.timestamp = slot->serial;
    v->cur.color = v->b.color.iova;
    v->cur.seg = f->seg;
    v->cur.lf = f->lf;
    v->cur.frame_context_idx = v->p.save_ctx_idx;
    v->cur.tx_mode = v->p.tx_mode;
    v->cur.reference_mode = f->reference_mode;
    v->cur.interpolation_filter = f->interpolation_filter;
    avd_vp9_init_probs(v, f, &v->p.cur_probs,
            (struct avd_vp9_hw_probs*)v->b.probs.cpu);
    struct avd_vp9_run run;
    memset(&run, 0, sizeof(run));
    run.frame = f;
    run.probs = &v->p.cur_probs;
    run.coded_in = ctx->input.iova;
    run.y_out = slot->buf.iova;
    run.uv_out = run.y_out + ctx->stride * fh;
    run.comp_out = run.y_out + ctx->comp.start_offset;
    run.payload = len;
    run.dst = slot;
    avd_vp9_header(ctx, v, &run);
    v->submit_num = 0;
    if (ctx->job.overflow || avd_vp9_set_tiles(ctx, v, &run) != 0) {
        printf("avd: vp9 frame %d build failed overflow=%d\n",
                frame_no, ctx->job.overflow);
        slot->in_use = false;
        return -1;
    }
    if (!quiet) {
        uint32_t words = 1;
        for (uint32_t i = 0; i <= ctx->job.num; i++) {
            words += ctx->job.segments[i].num;
            if (i) words++;
        }
        printf("avd: vp9 frame %d tiles=%u words=%u segs=%u\n",
                frame_no, v->submit_num, words, ctx->job.num + 1);
    }
    ctx->pp_kicks = v->submit_num ? v->submit_num : 1;
    if (avd_open_submit(ctx, 8) != 0) {
        printf("avd: vp9 frame %d submit failed\n", frame_no);
        slot->in_use = false;
        return -1;
    }
    if (avd_wait_complete(ctx, 8) != 0) {
        printf("avd: vp9 frame %d wait failed\n", frame_no);
        slot->in_use = false;
        return -1;
    }
    struct avd_vp9_frame_info prev = v->last;
    avd_vp9_update_probs(ctx, v, &prev);
    slot->in_use = false;
    for (int i = 0; i < 8; i++) {
        if (v->p.refreshrefmask & (1u << i)) {
            v->p.refs[i].valid = true;
            v->p.refs[i].ts = slot->serial;
            v->p.refs[i].width = fw;
            v->p.refs[i].height = fh;
        }
    }
    for (int i = 0; i < ctx->nslots; i++)
        ctx->slots[i].in_dpb = false;
    for (int i = 0; i < 8; i++) {
        if (!v->p.refs[i].valid)
            continue;
        for (int j = 0; j < ctx->nslots; j++) {
            if (ctx->slots[j].serial == v->p.refs[i].ts) {
                ctx->slots[j].in_dpb = true;
                break;
            }
        }
    }
    v->last = v->cur;
    if ((v->last.seg.flags & V4L2_VP9_SEGMENTATION_FLAG_ENABLED) &&
            (v->last.seg.flags & V4L2_VP9_SEGMENTATION_FLAG_UPDATE_MAP))
        v->seg_reset = false;
    uint32_t fnv = 2166136261u;
    for (uint32_t i = 0; i < ctx->linear_size; i++) {
        fnv ^= slot->buf.cpu[i];
        fnv *= 16777619u;
    }
    if (!quiet)
        printf("avd: vp9 frame %d decoded %ux%u stride=%u fnv=%08x y0=%02x %02x %02x %02x\n",
                frame_no, fw, fh, ctx->stride, fnv,
                slot->buf.cpu[0], slot->buf.cpu[1],
                slot->buf.cpu[2], slot->buf.cpu[3]);
    bool show = !!(f->flags & V4L2_VP9_FRAME_FLAG_SHOW_FRAME);
    if (show && out_buf) {
        if (out_cap < ctx->linear_size)
            return -1;
        memcpy(out_buf, slot->buf.cpu, ctx->linear_size);
    }
    if (out_len) *out_len = show ? ctx->linear_size : 0;
    if (out_w) *out_w = fw;
    if (out_h) *out_h = fh;
    if (out_stride) *out_stride = ctx->stride;
    return 0;
}

static int avd_vp9_split_frames(const uint8_t* data, uint32_t len,
        uint32_t* offsets, uint32_t* sizes, int max_frames)
{
    if (!data || len == 0 || max_frames < 1)
        return -1;
    uint8_t marker = data[len - 1];
    if ((marker & 0xe0u) == 0xc0u) {
        int length_size = 1 + ((marker >> 3) & 3);
        int nb_frames = 1 + (marker & 7);
        int idx_size = 2 + nb_frames * length_size;
        if (nb_frames <= max_frames && len >= (uint32_t)idx_size &&
                data[len - idx_size] == marker) {
            uint32_t pos = 0;
            uint32_t idx = len + 1 - (uint32_t)idx_size;
            int ok = 1;
            for (int i = 0; i < nb_frames; i++) {
                uint32_t sz = 0;
                for (int j = 0; j < length_size; j++)
                    sz |= (uint32_t)data[idx++] << (j * 8);
                if (sz == 0 || pos + sz > len - (uint32_t)idx_size) {
                    ok = 0;
                    break;
                }
                offsets[i] = pos;
                sizes[i] = sz;
                pos += sz;
            }
            if (ok && pos == len - (uint32_t)idx_size)
                return nb_frames;
        }
    }
    offsets[0] = 0;
    sizes[0] = len;
    return 1;
}

int avd_vp9_decode_file(const char* in_path, const char* out_path,
        int max_frames)
{
    uint8_t* data = NULL;
    uint32_t size = 0;
    if (read_file_all(in_path, &data, &size) != 0) {
        printf("avd: vp9 read %s failed\n", in_path);
        return -1;
    }
    if (size < 32 || memcmp(data, "DKIF", 4) != 0) {
        printf("avd: vp9 input is not IVF\n");
        free(data);
        return -1;
    }
    uint32_t off = 32;
    uint32_t frame_idx = 0;
    struct avd_ctx* ctx = (struct avd_ctx*)calloc(1, sizeof(*ctx));
    if (!ctx) {
        free(data);
        return -1;
    }
    if (avd_hw_init(ctx) != 0) {
        printf("avd: vp9 hw init failed\n");
        free(ctx);
        free(data);
        return -1;
    }
    if (avd_vp9_ensure_state(ctx) != 0) {
        free(ctx);
        free(data);
        return -1;
    }
    avd_vp9_clear_stream(ctx);
    int out_fd = -1;
    if (out_path && out_path[0])
        out_fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    uint32_t cap = 0;
    uint8_t* out = NULL;
    int decoded = 0;
    while (off + 12 <= size) {
        uint32_t flen = data[off] | ((uint32_t)data[off + 1] << 8) |
            ((uint32_t)data[off + 2] << 16) | ((uint32_t)data[off + 3] << 24);
        off += 12;
        if (flen > size - off)
            break;
        if (max_frames > 0 && (int)frame_idx >= max_frames)
            break;
        uint32_t sub_off[8], sub_size[8];
        int nsub = avd_vp9_split_frames(data + off, flen, sub_off, sub_size, 8);
        if (nsub <= 0) {
            printf("avd: vp9 bad superframe frame %u\n", frame_idx);
            break;
        }
        bool failed = false;
        for (int si = 0; si < nsub; si++) {
            if (max_frames > 0 && (int)frame_idx >= max_frames)
                break;
            uint32_t out_len = 0, ow = 0, oh = 0, ostride = 0;
            if (cap < (16u << 20)) {
                uint8_t* np = (uint8_t*)realloc(out, 16u << 20);
                if (!np) {
                    failed = true;
                    break;
                }
                out = np;
                cap = 16u << 20;
            }
            if (avd_vp9_decode_packet(ctx, data + off + sub_off[si],
                        sub_size[si], out, cap, &out_len,
                        &ow, &oh, &ostride, (int)frame_idx, false) != 0) {
                printf("avd: vp9 frame %u decode failed\n", frame_idx);
                failed = true;
                break;
            }
            if (out_fd >= 0 && out_len) {
                uint32_t woff = 0;
                while (woff < out_len) {
                    int w = (int)write(out_fd, out + woff, out_len - woff);
                    if (w <= 0)
                        break;
                    woff += (uint32_t)w;
                }
            }
            decoded++;
            frame_idx++;
        }
        if (failed)
            break;
        off += flen;
    }
    if (out_fd >= 0)
        close(out_fd);
    free(out);
    printf("avd: vp9 decoded %d frame(s)\n", decoded);
    free(ctx);
    free(data);
    return decoded > 0 ? 0 : -1;
}
