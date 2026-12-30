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

/* ---- VERSION 2: real on-device-compiled AGX programs ---------------------
 * The Vulkan GPU backend compiles the app's generated GLSL kernels with the
 * FE + Apple9 engine (libs/agxcompiler) instead of the fixed lookup table.
 * A v2 blob carries the actual shader packages the daemon registers through
 * agx_shader_register and dispatches through agx_dispatch_kllm:
 *   geom_kind 0 (CL_PROGRAM verb): nkernels 1, kern[0] = the compute kernel;
 *   geom_kind 5 (PGL_PROGRAM verb): nkernels 2, kern[0] = xform, kern[1] =
 *   raster, with the per-vertex stream strides in FLOATS.
 * Each packaged main is the per-thread code at offset 0 followed by the
 * minimal per-threadgroup preamble at code_entry (m4_blob_preamble); the
 * launch blob is the m4_blob branch form with zero entry/branch placeholders
 * the runtime patches at registration.  resource_binding follows the
 * agx_kjob convention: binding 3 is the per-job params UBO (unif_dwords
 * dwords, <= 64), every other resource is an SSBO bound through res_va.
 * The v1 lookup format above is unchanged; the daemon switches on version. */
#define M4_PROG_VERSION2 2u

typedef struct {
	uint32_t main_size;      /* packaged main bytes (code + preamble) */
	uint32_t code_entry;     /* preamble offset within the packaged main */
	uint32_t launch_size;
	uint32_t unif_dwords;    /* params-UBO span (0 = kernel reads no params) */
	uint32_t local[3];
	uint32_t resource_count; /* <= 7 (dynamic launch slot capacity) */
	uint32_t resource_binding[8];
	uint32_t resource_kind[8];   /* 0 = SSBO, 1 = UBO (params at binding 3) */
	uint32_t main_off;       /* byte offset of the main payload in the blob */
	uint32_t launch_off;     /* byte offset of the launch payload */
} m4_pgl_kernel2_t;

typedef struct {
	m4_pgl_blob_t hdr;       /* version == M4_PROG_VERSION2 */
	uint32_t vout_stride;    /* kind 5: vout record stride, floats */
	uint32_t attr_stride;    /* kind 5: attribute stream stride, floats */
	uint32_t nkernels;
	uint32_t reserved;
	m4_pgl_kernel2_t kern[2];
	/* main/launch payloads follow, at the offsets above */
} m4_pgl_blob2_t;

#endif
