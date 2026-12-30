#ifndef M4_PGL_H
#define M4_PGL_H

#include <stdint.h>

/* Apple M4 portablegl GPU path. */
#define M4_PGL_VERSION 8132u
#define M4_PROG_MAGIC  0x3447504du   /* 'M','P','G','4' little-endian */
#define M4_PROG_VERSION 1u

/* Must match the generated libagx shader table. */
#define M4_PGL_SHADER_XFORM_COLOR   5u
#define M4_PGL_SHADER_XFORM_LIT     6u
#define M4_PGL_SHADER_XFORM_TEX     7u
#define M4_PGL_SHADER_XFORM_TEXCOL  8u
#define M4_PGL_SHADER_XFORM_INST    9u
#define M4_PGL_SHADER_XFORM_INSTLIT 10u
#define M4_PGL_SHADER_RASTER        11u
#define M4_PGL_SHADER_RASTER_TEX    12u
#define M4_PGL_SHADER_RASTER_TEXCOL 13u

/* Precompiled fullscreen compute kernels in libagx (agx_fs_shaders_gen.h). */
#define M4_PGL_SHADER_FS_BASE       16u
#define M4_PGL_SHADER_FS_COUNT      19u

/* Fixed UBO prefix shared by all fullscreen kernels: dword 0 is the fb row
   pitch; dwords 4..19 are four ivec4 texture records (w,h,stride_bytes,flags). */
#define M4_PGL_FS_TEXMETA_DWORD     4u

#define M4_PGL_MAX_VERTS 131072u

typedef struct {
	uint32_t magic;
	uint32_t version;
	uint32_t geom_kind;
	uint32_t geom_tpw;
	uint32_t xform_shader;
	uint32_t raster_shader;
	uint32_t xform_unif_dwords;
	uint32_t raster_unif_dwords;
	uint32_t xform_unif_binding;
	uint32_t raster_unif_binding;
	uint32_t xform_local[3];
	uint32_t raster_local[3];
} m4_pgl_blob_t;

#endif
