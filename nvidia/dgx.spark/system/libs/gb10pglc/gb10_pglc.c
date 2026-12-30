/*
 * gb10_pglc.c - DGX Spark (GB10 / Blackwell sm_121) pglcompiler backend.
 *
 * portablegl's fixed geometry kernels are precompiled offline by nvcc for
 * sm_121a into pgl_geom.cu (embedded in the /dev/gpu daemon); this backend
 * maps the exact GLSL source texts to those kernel ids and publishes each
 * kernel's uniform reflection table.  Other compute/GLSL programs are
 * declined so portablegl keeps its CPU rasterizer.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pglcompiler.h>
#include <geom_raster_cs.h>
#include <g2dclient/g2dclient.h>
#include "gb10_pgl.h"
#include "gb10_pgl_fs_table.h"

struct gb10_unif {
	const char *name;
	uint32_t offset;
	uint32_t components;
};

static const struct gb10_unif xform_color_unif[] = {
	{ "uMVP", GB10_PGL_XF_MVP, 16 },
	{ "uViewportWH", GB10_PGL_XF_VIEWPORT_WH, 2 },
	{ "uVertCount", GB10_PGL_XF_VERT_COUNT, 1 },
	{ "uColAlpha", GB10_PGL_XF_COL_ALPHA, 1 },
};
static const struct gb10_unif xform_tex_unif[] = {
	{ "uMVP", GB10_PGL_XF_MVP, 16 },
	{ "uViewportWH", GB10_PGL_XF_VIEWPORT_WH, 2 },
	{ "uVertCount", GB10_PGL_XF_VERT_COUNT, 1 },
};
static const struct gb10_unif xform_lit_unif[] = {
	{ "uMVP", GB10_PGL_XL_MVP, 16 },
	{ "uModelView", GB10_PGL_XL_MODELVIEW, 16 },
	{ "uNormalMat", GB10_PGL_XL_NORMALMAT, 16 },
	{ "uMaterial", GB10_PGL_XL_MATERIAL, 4 },
	{ "uLightEye", GB10_PGL_XL_LIGHT_EYE, 4 },
	{ "uShade", GB10_PGL_XL_SHADE, 4 },
	{ "uViewportWH", GB10_PGL_XL_VIEWPORT_WH, 2 },
	{ "uVertCount", GB10_PGL_XL_VERT_COUNT, 1 },
};
static const struct gb10_unif xform_inst_unif[] = {
	{ "uLightEye", GB10_PGL_XI_LIGHT_EYE, 4 },
	{ "uShade", GB10_PGL_XI_SHADE, 4 },
	{ "uViewportWH", GB10_PGL_XI_VIEWPORT_WH, 2 },
	{ "uVertCount", GB10_PGL_XI_VERT_COUNT, 1 },
};
static const struct gb10_unif raster_unif[] = {
	{ "uViewportWH", GB10_PGL_RS_VIEWPORT_WH, 2 },
	{ "uFbStride", GB10_PGL_RS_FB_STRIDE, 1 },
	{ "uTriFirst", GB10_PGL_RS_TRI_FIRST, 1 },
	{ "uTriCount", GB10_PGL_RS_TRI_COUNT, 1 },
	{ "uBlendMode", GB10_PGL_RS_BLEND_MODE, 1 },
	{ "uDepthWrite", GB10_PGL_RS_DEPTH_WRITE, 1 },
	{ "uCullSign", GB10_PGL_RS_CULL_SIGN, 1 },
};
static const struct gb10_unif raster_tex_unif[] = {
	{ "uViewportWH", GB10_PGL_RS_VIEWPORT_WH, 2 },
	{ "uFbStride", GB10_PGL_RS_FB_STRIDE, 1 },
	{ "uTriFirst", GB10_PGL_RS_TRI_FIRST, 1 },
	{ "uTriCount", GB10_PGL_RS_TRI_COUNT, 1 },
	{ "uTexW", GB10_PGL_RT_TEX_W, 1 },
	{ "uTexH", GB10_PGL_RT_TEX_H, 1 },
};
static const struct gb10_unif raster_texcol_unif[] = {
	{ "uViewportWH", GB10_PGL_RS_VIEWPORT_WH, 2 },
	{ "uFbStride", GB10_PGL_RS_FB_STRIDE, 1 },
	{ "uTriFirst", GB10_PGL_RS_TRI_FIRST, 1 },
	{ "uTriCount", GB10_PGL_RS_TRI_COUNT, 1 },
	{ "uTexW", GB10_PGL_RT_TEX_W, 1 },
	{ "uTexH", GB10_PGL_RT_TEX_H, 1 },
	{ "uScissor", GB10_PGL_RT_SCISSOR, 4 },
};

struct gb10_kernel {
	const char *src;
	uint32_t id;
	uint8_t local[3];
	uint32_t unif_dwords;
	const struct gb10_unif *unif;
	uint32_t nunif;
};

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define GB10_KERNEL(src, id, lx, ly, dwords, unifs) \
	{ src, id, { lx, ly, 1 }, dwords, unifs, ARRAY_SIZE(unifs) }

static const struct gb10_kernel gb10_kernels[] = {
	GB10_KERNEL(geom_xform_color_cs_glsl, GB10_PGL_K_XFORM_COLOR, 8, 8,
		GB10_PGL_XF_DWORDS, xform_color_unif),
	GB10_KERNEL(geom_xform_cs_glsl, GB10_PGL_K_XFORM_LIT, 8, 8,
		GB10_PGL_XL_DWORDS, xform_lit_unif),
	GB10_KERNEL(geom_xform_tex_cs_glsl, GB10_PGL_K_XFORM_TEX, 8, 8,
		GB10_PGL_XF_DWORDS, xform_tex_unif),
	GB10_KERNEL(geom_xform_texcol_cs_glsl, GB10_PGL_K_XFORM_TEXCOL, 8, 8,
		GB10_PGL_XF_DWORDS, xform_tex_unif),
	GB10_KERNEL(geom_xform_inst_cs_glsl, GB10_PGL_K_XFORM_INST, 8, 8,
		GB10_PGL_XI_DWORDS, xform_inst_unif),
	GB10_KERNEL(geom_xform_instlit_cs_glsl, GB10_PGL_K_XFORM_INSTLIT, 8, 8,
		GB10_PGL_XI_DWORDS, xform_inst_unif),
	GB10_KERNEL(geom_raster_cs_glsl, GB10_PGL_K_RASTER, 16, 16,
		GB10_PGL_RS_DWORDS, raster_unif),
	GB10_KERNEL(geom_raster_tex_cs_glsl, GB10_PGL_K_RASTER_TEX, 8, 8,
		GB10_PGL_RT_DWORDS, raster_tex_unif),
	GB10_KERNEL(geom_raster_texcol_cs_glsl, GB10_PGL_K_RASTER_TEXCOL, 8, 8,
		GB10_PGL_RTC_DWORDS, raster_texcol_unif),
};

static const struct gb10_kernel* find_kernel_by_src(const char *src)
{
	unsigned i;
	for (i = 0; i < ARRAY_SIZE(gb10_kernels); i++)
		if (strcmp(src, gb10_kernels[i].src) == 0)
			return &gb10_kernels[i];
	return NULL;
}

static const struct gb10_kernel* find_kernel_by_id(uint32_t id)
{
	unsigned i;
	for (i = 0; i < ARRAY_SIZE(gb10_kernels); i++)
		if (gb10_kernels[i].id == id)
			return &gb10_kernels[i];
	return NULL;
}

void pglc_set_version(int ver)
{
	(void)ver;
}

bool pglc_version_supported(uint32_t ver)
{
	return ver == GB10_PGL_VERSION;
}

static bool fill_stage(const struct gb10_kernel *k, struct pglc_stage *st,
		char *log, size_t logsz)
{
	uint32_t i;
	st->code = (uint32_t *)malloc(sizeof(uint32_t));
	if (!st->code) {
		snprintf(log, logsz, "gb10pglc: out of memory");
		return false;
	}
	st->code[0] = k->id;
	st->code_words = 1;
	st->local_size[0] = k->local[0];
	st->local_size[1] = k->local[1];
	st->local_size[2] = k->local[2];
	st->uniform_blob_dwords = k->unif_dwords;
	if (k->nunif) {
		st->uniform_bindings = (struct pglc_uniform_binding *)calloc(
			k->nunif, sizeof(struct pglc_uniform_binding));
		if (!st->uniform_bindings) {
			free(st->code);
			memset(st, 0, sizeof(*st));
			snprintf(log, logsz, "gb10pglc: out of memory");
			return false;
		}
		st->num_uniform_bindings = k->nunif;
		for (i = 0; i < k->nunif; i++) {
			strncpy(st->uniform_bindings[i].name, k->unif[i].name,
				PGLC_MAX_UNIF_NAME - 1);
			st->uniform_bindings[i].dword_offset = k->unif[i].offset;
			st->uniform_bindings[i].num_components = k->unif[i].components;
		}
	}
	return true;
}

bool pglc_compile_glsl(const char *vert_src, const char *frag_src,
		struct pglc_program *res)
{
	(void)vert_src; (void)frag_src;
	if (res) {
		memset(res, 0, sizeof(*res));
		snprintf(res->log, sizeof(res->log),
			"gb10pglc: no graphics pipeline port (compute kernels only)");
	}
	return false;
}

static bool fill_stage_fs(const gb10_fs_shader_t *fs, struct pglc_stage *st,
		char *log, size_t logsz)
{
	uint32_t i;
	st->code = (uint32_t *)malloc(sizeof(uint32_t));
	if (!st->code) {
		snprintf(log, logsz, "gb10pglc: out of memory");
		return false;
	}
	st->code[0] = fs->id;
	st->code_words = 1;
	st->local_size[0] = fs->local[0];
	st->local_size[1] = fs->local[1];
	st->local_size[2] = fs->local[2];
	st->uniform_blob_dwords = fs->unif_dwords;
	if (fs->nunifs) {
		st->uniform_bindings = (struct pglc_uniform_binding *)calloc(
			fs->nunifs, sizeof(struct pglc_uniform_binding));
		if (!st->uniform_bindings) {
			free(st->code);
			memset(st, 0, sizeof(*st));
			snprintf(log, logsz, "gb10pglc: out of memory");
			return false;
		}
		st->num_uniform_bindings = fs->nunifs;
		for (i = 0; i < fs->nunifs; i++) {
			strncpy(st->uniform_bindings[i].name, fs->unifs[i].name,
				PGLC_MAX_UNIF_NAME - 1);
			st->uniform_bindings[i].dword_offset = fs->unifs[i].offset;
			st->uniform_bindings[i].num_components = fs->unifs[i].components;
		}
	}
	return true;
}

bool pglc_compile_compute(const char *frag_src, struct pglc_program *res)
{
	const gb10_fs_shader_t *fs;
	uint32_t len;
	if (!res)
		return false;
	memset(res, 0, sizeof(*res));
	if (!frag_src) {
		snprintf(res->log, sizeof(res->log),
			"gb10pglc: fragment source is required");
		return false;
	}
	len = (uint32_t)strlen(frag_src);
	fs = gb10_fs_find_by_src(frag_src, len);
	if (!fs || fs->src_len != len) {
		uint64_t h = 0xcbf29ce484222325ULL;
		uint32_t i;
		for (i = 0; i < len; i++) {
			h ^= (uint8_t)frag_src[i];
			h *= 0x100000001b3ULL;
		}
		snprintf(res->log, sizeof(res->log),
			"gb10pglc: unsupported fullscreen shader len=%u hash=0x%016llx",
			len, (unsigned long long)h);
		return false;
	}
	if (!fill_stage_fs(fs, &res->stage[PGLC_STAGE_COMPUTE],
			res->log, sizeof(res->log))) {
		pglc_program_free(res);
		return false;
	}
	res->success = true;
	return true;
}

bool pglc_compile_compute_raw(const char *cs_src, struct pglc_program *res)
{
	const struct gb10_kernel *k;
	if (!res)
		return false;
	memset(res, 0, sizeof(*res));
	if (!cs_src) {
		snprintf(res->log, sizeof(res->log),
			"gb10pglc: compute source is required");
		return false;
	}
	k = find_kernel_by_src(cs_src);
	if (!k) {
		const gb10_fs_shader_t *fs;
		uint32_t len = (uint32_t)strlen(cs_src);
		fs = gb10_fs_find_by_src(cs_src, len);
		if (!fs || fs->src_len != len) {
			snprintf(res->log, sizeof(res->log),
				"gb10pglc: unsupported compute shader");
			return false;
		}
		/* Vulkan ImGui's generated geom pair is routed to the classic
		 * ordered tile rasterizer (same pair OpenGL ImGui uses): the
		 * kind-5 per-triangle kernel has no triangle ordering, so alpha
		 * blended ImGui primitives race (panel bg / text order flips).
		 * Map the generated sources onto the classic xform/raster stages
		 * so geom_kind 4 serialization finds their kernel ids. */
		if (strcmp(fs->name, "vkimgui_xform") == 0)
			k = find_kernel_by_src(geom_xform_texcol_cs_glsl);
		else if (strcmp(fs->name, "vkimgui_raster") == 0)
			k = find_kernel_by_src(geom_raster_texcol_cs_glsl);
		if (k) {
			if (!fill_stage(k, &res->stage[PGLC_STAGE_COMPUTE],
					res->log, sizeof(res->log)))
				return false;
			res->success = true;
			return true;
		}
		if (!fill_stage_fs(fs, &res->stage[PGLC_STAGE_COMPUTE],
				res->log, sizeof(res->log))) {
			pglc_program_free(res);
			return false;
		}
		res->success = true;
		return true;
	}
	if (!fill_stage(k, &res->stage[PGLC_STAGE_COMPUTE],
			res->log, sizeof(res->log)))
		return false;
	res->success = true;
	return true;
}

void pglc_compile_set_cs_local_size(unsigned x, unsigned y)
{
	(void)x; (void)y;
}

void pglc_program_free(struct pglc_program *res)
{
	int i;
	if (!res)
		return;
	for (i = 0; i < PGLC_STAGE_COUNT; i++) {
		struct pglc_stage *st = &res->stage[i];
		free(st->code);
		free(st->uniform_bindings);
		memset(st, 0, sizeof(*st));
	}
	res->success = false;
}

static uint32_t pad_blob(uint32_t n)
{
	if (n < sizeof(g2d_pgl_program_blob_t))
		n = sizeof(g2d_pgl_program_blob_t);
	return (n + 3u) & ~3u;
}

uint32_t pglc_program_serialize(const struct pglc_program *main_prog,
		const struct pglc_program *xform_prog,
		const struct pglc_blob_opts *opts,
		void *out, uint32_t cap)
{
	if (!main_prog || !opts)
		return 0;
	if (opts->geom_kind == 0) {
		const struct pglc_stage *fs_st = &main_prog->stage[PGLC_STAGE_COMPUTE];
		const gb10_fs_shader_t *fs;
		gb10_prog_blob_t b;
		uint32_t total = pad_blob(sizeof(b));
		if (fs_st->code_words != 1 || !fs_st->code)
			return 0;
		fs = gb10_fs_find_by_id(fs_st->code[0]);
		if (!fs)
			return 0;
		if (!out)
			return total;
		if (cap < total)
			return 0;
		memset(out, 0, total);
		memset(&b, 0, sizeof(b));
		b.magic = GB10_PGL_PROG_MAGIC;
		b.version = GB10_PGL_PROG_VERSION;
		b.geom_kind = 0;
		b.raster_kernel = fs->id;
		b.raster_unif_dwords = fs->unif_dwords;
		b.raster_local[0] = fs->local[0];
		b.raster_local[1] = fs->local[1];
		b.raster_local[2] = fs->local[2];
		memcpy(out, &b, sizeof(b));
		return total;
	}
	if (opts->geom_kind == 5) {
		const struct pglc_stage *rs = &main_prog->stage[PGLC_STAGE_COMPUTE];
		const struct pglc_stage *xs = xform_prog ? &xform_prog->stage[PGLC_STAGE_COMPUTE] : NULL;
		const gb10_fs_shader_t *rfs, *xfs;
		gb10_prog_blob_t b;
		uint32_t total = pad_blob(sizeof(b));
		if (!xs || rs->code_words != 1 || !rs->code ||
		    xs->code_words != 1 || !xs->code)
			return 0;
		rfs = gb10_fs_find_by_id(rs->code[0]);
		xfs = gb10_fs_find_by_id(xs->code[0]);
		if (!rfs || !xfs)
			return 0;
		if (!out)
			return total;
		if (cap < total)
			return 0;
		memset(out, 0, total);
		memset(&b, 0, sizeof(b));
		b.magic = GB10_PGL_PROG_MAGIC;
		b.version = GB10_PGL_PROG_VERSION;
		b.geom_kind = 5;
		b.geom_tpw = opts->geom_tpw;
		b.raster_kernel = rfs->id;
		b.xform_kernel = xfs->id;
		b.raster_unif_dwords = rfs->unif_dwords;
		b.xform_unif_dwords = xfs->unif_dwords;
		memcpy(b.xform_local, xfs->local, sizeof(b.xform_local));
		memcpy(b.raster_local, rfs->local, sizeof(b.raster_local));
		b.vout_stride = opts->vout_stride;
		b.attr_stride = opts->attr_stride;
		memcpy(out, &b, sizeof(b));
		return total;
	}
	if (opts->geom_kind < 1 || opts->geom_kind > 4 || !xform_prog)
		return 0;
	{
		const struct pglc_stage *rs = &main_prog->stage[PGLC_STAGE_COMPUTE];
		const struct pglc_stage *xs = &xform_prog->stage[PGLC_STAGE_COMPUTE];
		const struct gb10_kernel *rk, *xk;
		gb10_prog_blob_t b;
		uint32_t total = pad_blob(sizeof(b));
		if (rs->code_words != 1 || !rs->code ||
		    xs->code_words != 1 || !xs->code)
			return 0;
		rk = find_kernel_by_id(rs->code[0]);
		xk = find_kernel_by_id(xs->code[0]);
		if (!rk || !xk)
			return 0;
		if (!out)
			return total;
		if (cap < total)
			return 0;
		memset(out, 0, total);
		memset(&b, 0, sizeof(b));
		b.magic = GB10_PGL_PROG_MAGIC;
		b.version = GB10_PGL_PROG_VERSION;
		b.geom_kind = opts->geom_kind;
		b.geom_tpw = opts->geom_tpw;
		b.raster_kernel = rk->id;
		b.xform_kernel = xk->id;
		b.raster_unif_dwords = rs->uniform_blob_dwords;
		b.xform_unif_dwords = xs->uniform_blob_dwords;
		memcpy(b.xform_local, xs->local_size, sizeof(b.xform_local));
		memcpy(b.raster_local, rs->local_size, sizeof(b.raster_local));
		memcpy(out, &b, sizeof(b));
		return total;
	}
}

uint32_t pglc_blob_format_version(void)
{
	return GB10_PGL_PROG_VERSION;
}

bool pglc_tex_layout_2d(uint32_t w, uint32_t h, uint32_t cpp,
		struct pglc_tex_layout *out)
{
	if (!out || w == 0 || h == 0 || cpp == 0)
		return false;
	memset(out, 0, sizeof(*out));
	out->tiling = PGLC_TEX_TILING_RASTER;
	out->padded_w = w;
	out->padded_h = h;
	out->stride = w * cpp;
	out->size = out->stride * h;
	return true;
}

bool pglc_tex_layout_mip_chain(uint32_t w, uint32_t h, uint32_t cpp,
		uint32_t last_level, struct pglc_tex_layout *out)
{
	if (last_level != 0)
		return false;
	return pglc_tex_layout_2d(w, h, cpp, out);
}

bool pglc_tex_sampler_cube_supported(void)
{
	return true;
}

void pglc_tex_store_2d(void *dst, const void *src, uint32_t src_stride,
		uint32_t w, uint32_t h, uint32_t cpp,
		const struct pglc_tex_layout *l)
{
	uint32_t y, row;
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	if (!dst || !src || !l)
		return;
	row = w * cpp;
	for (y = 0; y < h; y++) {
		memcpy(d, s, row);
		d += l->stride;
		s += src_stride;
	}
}

bool pglc_tex_sampler_reads_raster(void)
{
	return true;
}
