/* Auto-generated M4 fullscreen kernel metadata; do not edit. */
#ifndef M4_FS_KERNELS_GEN_H
#define M4_FS_KERNELS_GEN_H
#include <stdint.h>

struct m4_fs_unif {
	const char *name;
	uint32_t offset;
	uint32_t components;
};

struct m4_fs_kernel {
	const char *name;
	uint64_t src_hash;
	uint32_t shader;
	uint8_t local[3];
	uint32_t unif_dwords;
	uint32_t tex_mask;
	const struct m4_fs_unif *unif;
	uint32_t nunif;
};

static const struct m4_fs_unif m4_fs_bricks_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iResolution", 20u, 3u },
	{ "iTime", 23u, 1u },
	{ "uGame0", 24u, 4u },
	{ "uGame1", 28u, 4u },
};

static const struct m4_fs_unif m4_fs_colorglass_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iGlobalTime", 20u, 1u },
	{ "iResolution", 24u, 3u },
};

static const struct m4_fs_unif m4_fs_grass_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iGlobalTime", 20u, 1u },
	{ "iResolution", 24u, 3u },
	{ "iMouse", 28u, 4u },
};

static const struct m4_fs_unif m4_fs_macgl_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iResolution", 20u, 3u },
	{ "iTime", 23u, 1u },
};

static const struct m4_fs_unif m4_fs_ocean_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iGlobalTime", 20u, 1u },
	{ "iResolution", 24u, 3u },
};

static const struct m4_fs_unif m4_fs_pixar_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iResolution", 20u, 3u },
	{ "iGlobalTime", 23u, 1u },
	{ "uCamOrigin", 24u, 3u },
	{ "uFootJoint", 28u, 3u },
	{ "uMidJoint", 32u, 3u },
	{ "uHeadJoint", 36u, 3u },
	{ "uBaseX", 40u, 3u },
	{ "uBaseY", 44u, 3u },
	{ "uBaseZ", 48u, 3u },
	{ "uLarmX", 52u, 3u },
	{ "uLarmY", 56u, 3u },
	{ "uLarmZ", 60u, 3u },
	{ "uUarmX", 64u, 3u },
	{ "uUarmY", 68u, 3u },
	{ "uUarmZ", 72u, 3u },
	{ "uHeadX", 76u, 3u },
	{ "uHeadY", 80u, 3u },
	{ "uHeadZ", 84u, 3u },
	{ "uSph0", 88u, 4u },
	{ "uSph1", 92u, 4u },
	{ "uSph2", 96u, 4u },
	{ "uSph3", 100u, 4u },
	{ "uSph4", 104u, 4u },
	{ "uAnks", 108u, 4u },
	{ "uRankX", 112u, 3u },
	{ "uRankY", 116u, 3u },
	{ "uRankZ", 120u, 3u },
	{ "uFankX", 124u, 3u },
	{ "uFankY", 128u, 3u },
	{ "uFankZ", 132u, 3u },
	{ "uSprX", 136u, 3u },
	{ "uSprY", 140u, 3u },
	{ "uSprZ", 144u, 3u },
	{ "uSprScale", 147u, 1u },
};

static const struct m4_fs_unif m4_fs_rainwin_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iTime", 20u, 1u },
	{ "iResolution", 24u, 3u },
	{ "iMouse", 28u, 4u },
};

static const struct m4_fs_unif m4_fs_shadertoy_0_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iGlobalTime", 20u, 1u },
	{ "iResolution", 24u, 3u },
};

static const struct m4_fs_unif m4_fs_shadertoy_1_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iGlobalTime", 20u, 1u },
	{ "iResolution", 24u, 3u },
};

static const struct m4_fs_unif m4_fs_shadertoy_10_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iGlobalTime", 20u, 1u },
	{ "iResolution", 24u, 3u },
};

static const struct m4_fs_unif m4_fs_shadertoy_2_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iGlobalTime", 20u, 1u },
	{ "iResolution", 24u, 3u },
};

static const struct m4_fs_unif m4_fs_shadertoy_3_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iGlobalTime", 20u, 1u },
	{ "iResolution", 24u, 3u },
};

static const struct m4_fs_unif m4_fs_shadertoy_4_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iGlobalTime", 20u, 1u },
	{ "iResolution", 24u, 3u },
};

static const struct m4_fs_unif m4_fs_shadertoy_5_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iGlobalTime", 20u, 1u },
	{ "iResolution", 24u, 3u },
};

static const struct m4_fs_unif m4_fs_shadertoy_6_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iGlobalTime", 20u, 1u },
	{ "iResolution", 24u, 3u },
};

static const struct m4_fs_unif m4_fs_shadertoy_7_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iGlobalTime", 20u, 1u },
	{ "iResolution", 24u, 3u },
};

static const struct m4_fs_unif m4_fs_shadertoy_8_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iGlobalTime", 20u, 1u },
	{ "iResolution", 24u, 3u },
};

static const struct m4_fs_unif m4_fs_shadertoy_9_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iGlobalTime", 20u, 1u },
	{ "iResolution", 24u, 3u },
};

static const struct m4_fs_unif m4_fs_tuner_unif[] = {
	{ "pglc_cs_stride", 0u, 1u },
	{ "iResolution", 20u, 3u },
	{ "iTime", 23u, 1u },
};

static const struct m4_fs_kernel m4_fs_kernels[] = {
	{ "bricks", 0x4c592ac76d8e833aULL, 16u, { 8, 8, 1 }, 32u, 0x1u, m4_fs_bricks_unif, 5u },
	{ "colorglass", 0x5aeb1a07d47f797bULL, 17u, { 8, 16, 1 }, 27u, 0x3u, m4_fs_colorglass_unif, 3u },
	{ "grass", 0x297b0edc2f96cda2ULL, 18u, { 8, 8, 1 }, 32u, 0x3u, m4_fs_grass_unif, 4u },
	{ "macgl", 0x4ce0038905c78ee5ULL, 19u, { 8, 8, 1 }, 24u, 0x1u, m4_fs_macgl_unif, 3u },
	{ "ocean", 0x1eaa537ed4cb44dbULL, 20u, { 8, 8, 1 }, 27u, 0x0u, m4_fs_ocean_unif, 3u },
	{ "pixar", 0xd66c18eea267cc41ULL, 21u, { 8, 8, 1 }, 148u, 0x3u, m4_fs_pixar_unif, 35u },
	{ "rainwin", 0x8228a1bf33c18a68ULL, 22u, { 16, 8, 1 }, 32u, 0x0u, m4_fs_rainwin_unif, 4u },
	{ "shadertoy_0", 0x708dd5e1d8b2d0bcULL, 23u, { 8, 8, 1 }, 27u, 0x0u, m4_fs_shadertoy_0_unif, 3u },
	{ "shadertoy_1", 0xbf43d9ff62f33032ULL, 24u, { 8, 8, 1 }, 27u, 0x0u, m4_fs_shadertoy_1_unif, 3u },
	{ "shadertoy_10", 0xcb9d78f726a6d8e9ULL, 25u, { 8, 8, 1 }, 27u, 0x0u, m4_fs_shadertoy_10_unif, 3u },
	{ "shadertoy_2", 0xc87b83c9830f490cULL, 26u, { 8, 8, 1 }, 27u, 0x0u, m4_fs_shadertoy_2_unif, 3u },
	{ "shadertoy_3", 0xf65baebe8f654f32ULL, 27u, { 8, 8, 1 }, 27u, 0x1u, m4_fs_shadertoy_3_unif, 3u },
	{ "shadertoy_4", 0x3cb175eaa867f1f2ULL, 28u, { 8, 8, 1 }, 27u, 0x1u, m4_fs_shadertoy_4_unif, 3u },
	{ "shadertoy_5", 0x8e216dc21e883d99ULL, 29u, { 8, 8, 1 }, 27u, 0x3u, m4_fs_shadertoy_5_unif, 3u },
	{ "shadertoy_6", 0x5aedcbd17e393095ULL, 30u, { 8, 8, 1 }, 27u, 0x0u, m4_fs_shadertoy_6_unif, 3u },
	{ "shadertoy_7", 0x03d585ef5f748d51ULL, 31u, { 8, 8, 1 }, 27u, 0x0u, m4_fs_shadertoy_7_unif, 3u },
	{ "shadertoy_8", 0x7e40604832fe88afULL, 32u, { 8, 8, 1 }, 27u, 0x0u, m4_fs_shadertoy_8_unif, 3u },
	{ "shadertoy_9", 0xc41d7286f7a3f311ULL, 33u, { 8, 8, 1 }, 27u, 0x7u, m4_fs_shadertoy_9_unif, 3u },
	{ "tuner", 0x96cd226cb088c86cULL, 34u, { 8, 16, 1 }, 24u, 0x1u, m4_fs_tuner_unif, 3u },
};

#define M4_FS_KERNEL_COUNT (sizeof(m4_fs_kernels) / sizeof(m4_fs_kernels[0]))

#endif
