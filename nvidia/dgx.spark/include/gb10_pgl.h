#ifndef GB10_PGL_H
#define GB10_PGL_H
#include <stdint.h>

/* value bsp_g2d_version() reports / pglc_version_supported() accepts */
#define GB10_PGL_VERSION      1210u

#define GB10_PGL_PROG_MAGIC    0x31304247u /* 'G','B','0','1' */
#define GB10_PGL_PROG_VERSION  2u

/* kernel ids (the "code" a compiled stage carries) */
#define GB10_PGL_K_NONE          0u
#define GB10_PGL_K_XFORM_COLOR   1u
#define GB10_PGL_K_RASTER        2u
#define GB10_PGL_K_XFORM_LIT     3u
#define GB10_PGL_K_XFORM_TEX     4u
#define GB10_PGL_K_XFORM_TEXCOL  5u
#define GB10_PGL_K_XFORM_INST    6u
#define GB10_PGL_K_XFORM_INSTLIT 7u
#define GB10_PGL_K_RASTER_TEX    8u
#define GB10_PGL_K_RASTER_TEXCOL 9u

/* geom_kind values of a serialized program (pglc_blob_opts.geom_kind) */
#define GB10_PGL_KIND_GOURAUD    1u
#define GB10_PGL_KIND_TEX        2u
#define GB10_PGL_KIND_INST       3u
#define GB10_PGL_KIND_TEXCOL     4u
#define GB10_PGL_KIND_VK         5u

/* uniform word offsets inside each kernel's region (pgl_geom.cu) */
#define GB10_PGL_XF_MVP          0u
#define GB10_PGL_XF_VIEWPORT_WH  16u
#define GB10_PGL_XF_VERT_COUNT   18u
#define GB10_PGL_XF_COL_ALPHA    19u
#define GB10_PGL_XF_DWORDS       20u
#define GB10_PGL_XL_MVP          0u
#define GB10_PGL_XL_MODELVIEW    16u
#define GB10_PGL_XL_NORMALMAT    32u
#define GB10_PGL_XL_MATERIAL     48u
#define GB10_PGL_XL_LIGHT_EYE    52u
#define GB10_PGL_XL_SHADE        56u
#define GB10_PGL_XL_VIEWPORT_WH  60u
#define GB10_PGL_XL_VERT_COUNT   62u
#define GB10_PGL_XL_DWORDS       64u
#define GB10_PGL_XI_LIGHT_EYE    0u
#define GB10_PGL_XI_SHADE        4u
#define GB10_PGL_XI_VIEWPORT_WH  8u
#define GB10_PGL_XI_VERT_COUNT   10u
#define GB10_PGL_XI_DWORDS       12u
#define GB10_PGL_RS_VIEWPORT_WH  0u
#define GB10_PGL_RS_FB_STRIDE    2u
#define GB10_PGL_RS_TRI_FIRST    3u
#define GB10_PGL_RS_TRI_COUNT    4u
#define GB10_PGL_RS_BLEND_MODE   5u
#define GB10_PGL_RS_DEPTH_WRITE  6u
#define GB10_PGL_RS_CULL_SIGN    7u
#define GB10_PGL_RS_DWORDS       8u
#define GB10_PGL_RT_TEX_W        5u
#define GB10_PGL_RT_TEX_H        6u
#define GB10_PGL_RT_DWORDS       8u
#define GB10_PGL_RT_SCISSOR      7u
#define GB10_PGL_RTC_DWORDS      12u

/* sampler descriptor table entry (matches pgl_tex2d in generated kernels) */
typedef struct {
    uint64_t base;
    uint32_t w, h, stride, face_stride;
    uint32_t linear;
    uint32_t depth;
} gb10_tex_desc_t;

/* wire blob carrying a compiled geometry program (kB-side to daemon) */
typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t version;
    uint32_t geom_kind;           /* GB10_PGL_KIND_* */
    uint32_t geom_tpw;
    uint32_t raster_kernel;       /* GB10_PGL_K_* */
    uint32_t xform_kernel;
    uint32_t raster_unif_dwords;
    uint32_t xform_unif_dwords;
    uint32_t xform_local[3];
    uint32_t raster_local[3];
    uint32_t vout_stride;         /* geom_kind 5: floats per vout record */
    uint32_t attr_stride;         /* geom_kind 5: floats per input vertex */
} gb10_prog_blob_t;

/* 2D bilinear scale request (g2d_scale_to fast path) */
typedef struct __attribute__((packed)) {
    uint64_t src_phy;
    uint64_t dst_phy;
    uint32_t src_w, src_h;
    uint32_t dst_w, dst_h;
} gpu_scale_req_t;

/* results match the g2d result codes */
#define GB10_PGL_OK             0
#define GB10_PGL_E_DECLINED     (-1)
#define GB10_PGL_E_UNSUPPORTED  (-2)
#define GB10_PGL_E_TIMEOUT      (-3)

/* dev_cntl payloads */
#define GPU_PGL_MAX_UNIF 256u
#define GPU_PGL_MAX_TEX  4u
typedef struct __attribute__((packed)) {
    uint32_t handle;
    uint32_t w, h, stride, fmt, mode, nverts, fs_id, color;
    int32_t  rb_swap, depth_func, depth_mask, blend_en, cull_en;
    uint64_t fb_phy, pos_phy, col_phy, z_phy;
    uint32_t z_stride;
    uint32_t first_frame;
    uint32_t clear_rgba;
    uint32_t clear_z;
    uint32_t num_uniforms;
    uint32_t unif[GPU_PGL_MAX_UNIF];
    uint64_t ctex_phy[GPU_PGL_MAX_TEX];
    uint32_t ctex_w[GPU_PGL_MAX_TEX];
    uint32_t ctex_h[GPU_PGL_MAX_TEX];
    uint32_t ctex_stride[GPU_PGL_MAX_TEX];
    uint32_t ctex_flags[GPU_PGL_MAX_TEX]; /* bit0: linear (bilinear) sampling */
} gpu_pgl_draw_req_t;

typedef struct __attribute__((packed)) {
    uint64_t fb_phy;
    uint32_t w, h, stride, fmt, color;
    int32_t  rb_swap;
} gpu_pgl_clear_req_t;

/* CL compute dispatch payload (compute-stage programs share the PGL
 * program table; arg buffers are physical bases staged by CE into RM bufs) */
#define GPU_PGL_CL_MAX_ARGS 16u
typedef struct __attribute__((packed)) {
    uint32_t handle;
    uint32_t wg_count[3];
    uint32_t wg_size;
    uint32_t num_args;
    uint64_t arg_phy[GPU_PGL_CL_MAX_ARGS];
    uint32_t arg_size[GPU_PGL_CL_MAX_ARGS];
    uint32_t num_uniforms;
    uint32_t unif[GPU_PGL_MAX_UNIF];
} gpu_cl_dispatch_req_t;

#define GPU_DEV_CNTL_CL_DISPATCH      0x47505515
#define GPU_DEV_CNTL_PGL_VERSION      0x47505510
#define GPU_DEV_CNTL_PGL_PROGRAM      0x47505511
#define GPU_DEV_CNTL_PGL_PROGRAM_FREE 0x47505512
#define GPU_DEV_CNTL_PGL_CLEAR        0x47505513
#define GPU_DEV_CNTL_PGL_DRAW         0x47505514
#define GPU_DEV_CNTL_SCALE_TO         0x47505516

#endif
