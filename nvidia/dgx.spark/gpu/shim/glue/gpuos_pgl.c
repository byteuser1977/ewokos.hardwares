/* GB10 portablegl fixed-function geometry backend inside /dev/gpu.
 *
 * Port of ga10b_pgl.c (the two-pass compute rasterizer with tile binning)
 * onto the GB10 compute engine: precompiled sm_121a kernels from
 * pgl_geom.cu, CPU-visible RM buffers for uniforms/scratch, and Copy Engine
 * staging for the client's physical-facing buffers (fb, pos, col, ctex).
 */
#include "gpuos_host.h"
#include "nv.h"
#include "gb10_compute.h"
#include "gb10_pgl_geom_cubin.h"
#include "gb10_pgl_fs_table.h"
#include "gb10_pgl_fs_cubins.h"
#include "gb10_pgl_scale_cubin.h"
#include <string.h>
#include <stdio.h>
#include <ewoksys/kernel_tic.h>
extern int gpuos_gpu_fill_phys(unsigned long long dst_pa, unsigned int value,
        unsigned long long size);

#define PGL_MAX_PROGS   64u
#define PGL_MAX_VERTS   131072u
#define PGL_VOUT_BYTES  (PGL_MAX_VERTS * 64u)
#define PGL_UNIF_WORDS  1024u
#define PGL_TREC_BYTES  ((PGL_MAX_VERTS / 3u + 1u) * 160u)
#define PGL_MAX_TILES   65536u
#define PGL_LIST_WORDS  (1u << 20)
#define PGL_CAP_MAX     255u
#define PGL_CAP_MIN     8u

#define BP_TILES_X      0
#define BP_TILES_Y      1
#define BP_CAP          2
#define BP_FLAGS        3
#define BP_CLEAR_COLOR  4
#define BP_CLEAR_DEPTH  5
#define BP_MODE         6
#define BP_VSTRIDE      7
#define BP_NATTR        8
#define BP_CULL         9
#define BP_BLEND        10
#define BP_DEPTH_WRITE  11
#define BP_TEX_W        12
#define BP_TEX_H        13
#define BP_SCISSOR      14
#define BP_WORDS        18
#define BP_FLAG_CLEAR       1u
#define BP_FLAG_UNORDERED   2u
#define BP_MODE_COLOR   0u
#define BP_MODE_TEX     1u
#define BP_MODE_TEXCOL  2u
#define BP_TILE         16u

typedef struct {
    int used;
    gb10_prog_blob_t b;
    int k_xform, k_raster;
    int is_fs;
    int is_vkgeom;
    int mod_fs, k_fs;
    int mod_xf, k_xf;
    const gb10_fs_shader_t *fs;
    const gb10_fs_shader_t *xfs;
} pgl_prog_t;

typedef struct {
    int state;
    int mod;
    int k_fill, k_setup, k_sort, k_raster;
    int k_xform[16];
    int b_vout, b_xu, b_ru, b_trec, b_cnt, b_list, b_bp;
    uint64_t sz_vout, sz_xu, sz_ru, sz_trec, sz_cnt, sz_list, sz_bp;
    int b_screen, b_depth, b_pos, b_col, b_ctex;
    uint64_t sz_screen, sz_depth, sz_pos, sz_col, sz_ctex;
    int b_fs_ssbo, b_fs_unif, b_fs_tex;
    uint64_t sz_fs_ssbo, sz_fs_unif, sz_fs_tex;
    int b_fs_tx[GPU_PGL_MAX_TEX];
    uint64_t sz_fs_tx[GPU_PGL_MAX_TEX];
    int b_cl_arg[GPU_PGL_CL_MAX_ARGS];
    uint64_t sz_cl_arg[GPU_PGL_CL_MAX_ARGS];
    int b_gvout, b_gattr;
    uint64_t sz_gvout, sz_gattr;
    int mod_scale, k_scale, b_scale_src, b_scale_dst;
    uint64_t sz_scale_src, sz_scale_dst;
    uint64_t depth_cache_phy;
    int depth_cache_buf;
    uint64_t tx_cphy[GPU_PGL_MAX_TEX];
    uint32_t tx_cw[GPU_PGL_MAX_TEX], tx_ch[GPU_PGL_MAX_TEX];
    uint32_t tx_cstride[GPU_PGL_MAX_TEX], tx_cflags[GPU_PGL_MAX_TEX];
    int tx_cbuf[GPU_PGL_MAX_TEX];
    uint64_t tiles_x, tiles_y, tiles; /* geometry info for diagnostics */
    pgl_prog_t prog[PGL_MAX_PROGS];
    uint32_t draws, last_tris;
} pgl_state_t;
static pgl_state_t pgl;

static int pgl_ensure(int *id, uint64_t *cur, uint64_t need)
{
    uint64_t sz = (need + 0xfffULL) & ~0xfffULL;
    int nid;
    if (sz == 0) sz = 0x1000;
    if (*id >= 0 && *cur >= sz)
        return 0;
    if (*id >= 0) {
        gb10_buf_free(*id);
        *id = -1;
        *cur = 0;
    }
    nid = gb10_buf_alloc(sz);
    if (nid < 0)
        return -1;
    *id = nid;
    *cur = sz;
    return 0;
}

static int pgl_kernel_id(int id)
{
    static const struct { uint32_t id; const char* name; } tab[] = {
        { GB10_PGL_K_XFORM_COLOR, "pgl_xform_color" },
        { GB10_PGL_K_XFORM_LIT, "pgl_xform_lit" },
        { GB10_PGL_K_XFORM_TEX, "pgl_xform_tex" },
        { GB10_PGL_K_XFORM_TEXCOL, "pgl_xform_texcol" },
        { GB10_PGL_K_XFORM_INST, "pgl_xform_inst" },
        { GB10_PGL_K_XFORM_INSTLIT, "pgl_xform_instlit" },
    };
    unsigned i;
    for (i = 0; i < sizeof(tab) / sizeof(tab[0]); i++)
        if (tab[i].id == (uint32_t)id)
            return gb10_kernel_find(pgl.mod, tab[i].name);
    return -1;
}

int gb10_pgl_init(void)
{
    unsigned i;
    if (pgl.state != 0)
        return pgl.state == 1 ? 0 : -1;
    pgl.state = -1;
    memset(&pgl, 0, sizeof(pgl));
    pgl.mod = gb10_prog_load(gb10_pgl_geom_cubin, sizeof(gb10_pgl_geom_cubin));
    if (pgl.mod < 0) {
        nv_printf(0, "[gpud] pgl geom cubin load FAILED\n");
        return -1;
    }
    pgl.k_fill = gb10_kernel_find(pgl.mod, "pgl_fill");
    pgl.k_setup = gb10_kernel_find(pgl.mod, "pgl_tri_setup");
    pgl.k_sort = gb10_kernel_find(pgl.mod, "pgl_bin_sort");
    pgl.k_raster = gb10_kernel_find(pgl.mod, "pgl_raster_tile");
    if (pgl.k_fill < 0 || pgl.k_setup < 0 || pgl.k_sort < 0 ||
        pgl.k_raster < 0) {
        nv_printf(0, "[gpud] pgl kernels missing\n");
        return -1;
    }
    for (i = 0; i < 16; i++)
        pgl.k_xform[i] = -1;
    pgl.k_xform[GB10_PGL_K_XFORM_COLOR] = pgl_kernel_id(GB10_PGL_K_XFORM_COLOR);
    pgl.k_xform[GB10_PGL_K_XFORM_LIT] = pgl_kernel_id(GB10_PGL_K_XFORM_LIT);
    pgl.k_xform[GB10_PGL_K_XFORM_TEX] = pgl_kernel_id(GB10_PGL_K_XFORM_TEX);
    pgl.k_xform[GB10_PGL_K_XFORM_TEXCOL] = pgl_kernel_id(GB10_PGL_K_XFORM_TEXCOL);
    pgl.k_xform[GB10_PGL_K_XFORM_INST] = pgl_kernel_id(GB10_PGL_K_XFORM_INST);
    pgl.k_xform[GB10_PGL_K_XFORM_INSTLIT] = pgl_kernel_id(GB10_PGL_K_XFORM_INSTLIT);
    {
        static const int ids[] = {
            GB10_PGL_K_XFORM_COLOR, GB10_PGL_K_XFORM_LIT, GB10_PGL_K_XFORM_TEX,
            GB10_PGL_K_XFORM_TEXCOL, GB10_PGL_K_XFORM_INST,
            GB10_PGL_K_XFORM_INSTLIT,
        };
        for (i = 0; i < sizeof(ids) / sizeof(ids[0]); i++)
            if (pgl.k_xform[ids[i]] < 0) {
                nv_printf(0, "[gpud] pgl xform kernel %d missing\n", ids[i]);
                return -1;
            }
    }
    pgl.b_vout = pgl.b_xu = pgl.b_ru = pgl.b_trec = -1;
    pgl.b_cnt = pgl.b_list = pgl.b_bp = -1;
    pgl.b_screen = pgl.b_depth = pgl.b_pos = pgl.b_col = pgl.b_ctex = -1;
    pgl.b_gvout = pgl.b_gattr = -1;
    pgl.mod_scale = -1; pgl.k_scale = -1;
    pgl.b_scale_src = pgl.b_scale_dst = -1;
    pgl.depth_cache_phy = 0;
    pgl.depth_cache_buf = -1;
    pgl.b_fs_ssbo = pgl.b_fs_unif = pgl.b_fs_tex = -1;
    {
        unsigned t;
        for (t = 0; t < GPU_PGL_MAX_TEX; t++) {
            pgl.b_fs_tx[t] = -1;
            pgl.sz_fs_tx[t] = 0;
        }
        for (t = 0; t < GPU_PGL_CL_MAX_ARGS; t++) {
            pgl.b_cl_arg[t] = -1;
            pgl.sz_cl_arg[t] = 0;
        }
    }
    if (pgl_ensure(&pgl.b_vout, &pgl.sz_vout, PGL_VOUT_BYTES) != 0 ||
        pgl_ensure(&pgl.b_xu, &pgl.sz_xu, PGL_UNIF_WORDS * 4u) != 0 ||
        pgl_ensure(&pgl.b_ru, &pgl.sz_ru, PGL_UNIF_WORDS * 4u) != 0 ||
        pgl_ensure(&pgl.b_trec, &pgl.sz_trec, PGL_TREC_BYTES) != 0 ||
        pgl_ensure(&pgl.b_cnt, &pgl.sz_cnt, PGL_MAX_TILES * 4u) != 0 ||
        pgl_ensure(&pgl.b_list, &pgl.sz_list, PGL_LIST_WORDS * 4u) != 0 ||
        pgl_ensure(&pgl.b_bp, &pgl.sz_bp, 4096u) != 0 ||
        pgl_ensure(&pgl.b_fs_ssbo, &pgl.sz_fs_ssbo, 256u) != 0 ||
        pgl_ensure(&pgl.b_fs_unif, &pgl.sz_fs_unif, PGL_UNIF_WORDS * 4u) != 0 ||
        pgl_ensure(&pgl.b_fs_tex, &pgl.sz_fs_tex,
                GPU_PGL_MAX_TEX * sizeof(gb10_tex_desc_t)) != 0) {
        nv_printf(0, "[gpud] pgl scratch alloc FAILED\n");
        return -1;
    }
    pgl.state = 1;
    nv_printf(0, "[gpud] pgl ready mod=%d raster=%d setup=%d sort=%d fill=%d\n",
            pgl.mod, pgl.k_raster, pgl.k_setup, pgl.k_sort, pgl.k_fill);
    return 0;
}

uint32_t gb10_pgl_version(void)
{
    return pgl.state == 1 ? GB10_PGL_VERSION : 0u;
}

int gb10_pgl_program_load(const void *blob, uint32_t size)
{
    gb10_prog_blob_t b;
    uint32_t xf_min = 0, rs_min = 0;
    int ok = 0, h, xk;
    if (pgl.state != 1 || blob == NULL || size < sizeof(b))
        return GB10_PGL_E_UNSUPPORTED;
    memcpy(&b, blob, sizeof(b));
    if (b.magic != GB10_PGL_PROG_MAGIC || b.version != GB10_PGL_PROG_VERSION)
        return GB10_PGL_E_UNSUPPORTED;
    if (b.geom_kind == 0) {
        const gb10_fs_shader_t *fs = gb10_fs_find_by_id(b.raster_kernel);
        uint32_t csz = 0;
        const uint8_t *cb;
        int mod, kf;
        if (!fs || b.raster_unif_dwords != fs->unif_dwords ||
            b.raster_unif_dwords > PGL_UNIF_WORDS) {
            nv_printf(0, "[gpud] pgl fs prog reject fs=%d\n", fs != NULL);
            return GB10_PGL_E_UNSUPPORTED;
        }
        if (b.raster_local[0] != fs->local[0] ||
            b.raster_local[1] != fs->local[1] ||
            b.raster_local[2] != fs->local[2] ||
            (uint64_t)fs->local[0] * fs->local[1] * fs->local[2] > 1024u)
            return GB10_PGL_E_UNSUPPORTED;
        cb = gb10_fs_cubin_ptr(fs->id, &csz);
        if (!cb || csz == 0)
            return GB10_PGL_E_UNSUPPORTED;
        mod = gb10_prog_load(cb, csz);
        if (mod < 0)
            return GB10_PGL_E_DECLINED;
        kf = gb10_kernel_find(mod, "pgl_cs");
        if (kf < 0) {
            gb10_prog_free(mod);
            return GB10_PGL_E_UNSUPPORTED;
        }
        for (h = 0; h < (int)PGL_MAX_PROGS; h++)
            if (!pgl.prog[h].used)
                break;
        if (h == (int)PGL_MAX_PROGS) {
            gb10_prog_free(mod);
            return GB10_PGL_E_DECLINED;
        }
        memset(&pgl.prog[h], 0, sizeof(pgl.prog[h]));
        pgl.prog[h].used = 1;
        pgl.prog[h].b = b;
        pgl.prog[h].is_fs = 1;
        pgl.prog[h].mod_fs = mod;
        pgl.prog[h].k_fs = kf;
        pgl.prog[h].fs = fs;
        return h;
    }
    if (b.geom_kind == 5) {
        const gb10_fs_shader_t *rfs = gb10_fs_find_by_id(b.raster_kernel);
        const gb10_fs_shader_t *xfs2 = gb10_fs_find_by_id(b.xform_kernel);
        uint32_t rsz = 0, xsz = 0;
        const uint8_t *rcb, *xcb;
        int rmod, xmod, rk, xk2;
        if (!rfs || !xfs2 ||
            b.raster_unif_dwords != rfs->unif_dwords ||
            b.xform_unif_dwords != xfs2->unif_dwords ||
            b.raster_unif_dwords > PGL_UNIF_WORDS ||
            b.xform_unif_dwords > PGL_UNIF_WORDS ||
            b.vout_stride == 0 || b.vout_stride > 64u ||
            b.attr_stride == 0 || b.attr_stride > 64u ||
            rfs->nssbo != 3 || xfs2->nssbo != 2 ||
            b.raster_local[0] != rfs->local[0] ||
            b.raster_local[1] != rfs->local[1] ||
            b.raster_local[2] != rfs->local[2] ||
            b.xform_local[0] != xfs2->local[0] ||
            b.xform_local[1] != xfs2->local[1] ||
            b.xform_local[2] != xfs2->local[2] ||
            rfs->local[2] != 1 || xfs2->local[2] != 1)
            return GB10_PGL_E_UNSUPPORTED;
        {
            uint64_t rprod = (uint64_t)rfs->local[0] * rfs->local[1] * rfs->local[2];
            uint64_t xprod = (uint64_t)xfs2->local[0] * xfs2->local[1] * xfs2->local[2];
            if (rprod == 0 || rprod > 1024u || xprod == 0 || xprod > 1024u ||
                (b.geom_tpw != 0 && (uint64_t)b.geom_tpw != rprod))
                return GB10_PGL_E_UNSUPPORTED;
        }
        rcb = gb10_fs_cubin_ptr(rfs->id, &rsz);
        xcb = gb10_fs_cubin_ptr(xfs2->id, &xsz);
        if (!rcb || !rsz || !xcb || !xsz)
            return GB10_PGL_E_UNSUPPORTED;
        xmod = gb10_prog_load(xcb, xsz);
        if (xmod < 0)
            return GB10_PGL_E_DECLINED;
        xk2 = gb10_kernel_find(xmod, "pgl_cs");
        rmod = gb10_prog_load(rcb, rsz);
        if (xk2 < 0 || rmod < 0) {
            if (xk2 >= 0) gb10_prog_free(xmod);
            if (rmod >= 0) gb10_prog_free(rmod);
            return GB10_PGL_E_DECLINED;
        }
        rk = gb10_kernel_find(rmod, "pgl_cs");
        if (rk < 0) {
            gb10_prog_free(xmod);
            gb10_prog_free(rmod);
            return GB10_PGL_E_UNSUPPORTED;
        }
        for (h = 0; h < (int)PGL_MAX_PROGS; h++)
            if (!pgl.prog[h].used)
                break;
        if (h == (int)PGL_MAX_PROGS) {
            gb10_prog_free(xmod);
            gb10_prog_free(rmod);
            return GB10_PGL_E_DECLINED;
        }
        memset(&pgl.prog[h], 0, sizeof(pgl.prog[h]));
        pgl.prog[h].used = 1;
        pgl.prog[h].b = b;
        pgl.prog[h].is_vkgeom = 1;
        pgl.prog[h].mod_xf = xmod; pgl.prog[h].k_xf = xk2;
        pgl.prog[h].mod_fs = rmod; pgl.prog[h].k_fs = rk;
        pgl.prog[h].xfs = xfs2; pgl.prog[h].fs = rfs;
        return h;
    }
    xk = (b.xform_kernel < 16) ? pgl.k_xform[b.xform_kernel] : -1;
    if (xk < 0)
        return GB10_PGL_E_UNSUPPORTED;
    switch (b.geom_kind) {
    case GB10_PGL_KIND_GOURAUD:
        ok = (b.raster_kernel == GB10_PGL_K_RASTER) &&
             (b.xform_kernel == GB10_PGL_K_XFORM_COLOR ||
              b.xform_kernel == GB10_PGL_K_XFORM_LIT);
        xf_min = b.xform_kernel == GB10_PGL_K_XFORM_LIT ? GB10_PGL_XL_DWORDS
                                                        : GB10_PGL_XF_DWORDS;
        rs_min = GB10_PGL_RS_DWORDS;
        break;
    case GB10_PGL_KIND_TEX:
        ok = b.raster_kernel == GB10_PGL_K_RASTER_TEX &&
             b.xform_kernel == GB10_PGL_K_XFORM_TEX;
        xf_min = GB10_PGL_XF_VERT_COUNT + 1u;
        rs_min = GB10_PGL_RT_TEX_H + 1u;
        break;
    case GB10_PGL_KIND_INST:
        ok = b.raster_kernel == GB10_PGL_K_RASTER &&
             (b.xform_kernel == GB10_PGL_K_XFORM_INST ||
              b.xform_kernel == GB10_PGL_K_XFORM_INSTLIT);
        xf_min = GB10_PGL_XI_VERT_COUNT + 1u;
        rs_min = GB10_PGL_RS_DWORDS;
        break;
    case GB10_PGL_KIND_TEXCOL:
        ok = b.raster_kernel == GB10_PGL_K_RASTER_TEXCOL &&
             b.xform_kernel == GB10_PGL_K_XFORM_TEXCOL;
        xf_min = GB10_PGL_XF_VERT_COUNT + 1u;
        rs_min = GB10_PGL_RTC_DWORDS;
        break;
    default:
        break;
    }
    if (!ok || b.xform_unif_dwords < xf_min ||
        b.raster_unif_dwords < rs_min ||
        b.xform_unif_dwords > PGL_UNIF_WORDS ||
        b.raster_unif_dwords > PGL_UNIF_WORDS)
        return GB10_PGL_E_UNSUPPORTED;
    for (h = 0; h < (int)PGL_MAX_PROGS; h++)
        if (!pgl.prog[h].used)
            break;
    if (h == (int)PGL_MAX_PROGS)
        return GB10_PGL_E_DECLINED;
    memset(&pgl.prog[h], 0, sizeof(pgl.prog[h]));
    pgl.prog[h].used = 1;
    pgl.prog[h].b = b;
    pgl.prog[h].k_xform = xk;
    pgl.prog[h].k_raster = pgl.k_raster;
    return h;
}

int gb10_pgl_program_free(int handle)
{
    if (handle < 0 || handle >= (int)PGL_MAX_PROGS || !pgl.prog[handle].used)
        return GB10_PGL_E_UNSUPPORTED;
    if (pgl.prog[handle].is_fs && pgl.prog[handle].mod_fs >= 0)
        gb10_prog_free(pgl.prog[handle].mod_fs);
    if (pgl.prog[handle].is_vkgeom) {
        if (pgl.prog[handle].mod_fs >= 0)
            gb10_prog_free(pgl.prog[handle].mod_fs);
        if (pgl.prog[handle].mod_xf >= 0)
            gb10_prog_free(pgl.prog[handle].mod_xf);
    }
    pgl.prog[handle].used = 0;
    return GB10_PGL_OK;
}

static int pgl_fill_bp(uint32_t *bp, uint32_t raster_kernel, const uint32_t *ru,
        uint32_t tiles_x, uint32_t tiles_y, uint32_t cap, int clear,
        uint32_t clear_argb)
{
    uint32_t i;
    for (i = 0; i < BP_WORDS; i++)
        bp[i] = 0;
    bp[BP_TILES_X] = tiles_x;
    bp[BP_TILES_Y] = tiles_y;
    bp[BP_CAP] = cap;
    bp[BP_FLAGS] = clear ? BP_FLAG_CLEAR : 0u;
    bp[BP_CLEAR_COLOR] = clear_argb;
    bp[BP_CLEAR_DEPTH] = 0xffffffffu;
    switch (raster_kernel) {
    case GB10_PGL_K_RASTER:
        bp[BP_MODE] = BP_MODE_COLOR;
        bp[BP_VSTRIDE] = 8;
        bp[BP_NATTR] = 4;
        bp[BP_CULL] = ru[GB10_PGL_RS_CULL_SIGN];
        bp[BP_BLEND] = ru[GB10_PGL_RS_BLEND_MODE];
        bp[BP_DEPTH_WRITE] = ru[GB10_PGL_RS_DEPTH_WRITE];
        if (bp[BP_BLEND] == 0u && bp[BP_DEPTH_WRITE] != 0u)
            bp[BP_FLAGS] |= BP_FLAG_UNORDERED;
        return 0;
    case GB10_PGL_K_RASTER_TEX:
        bp[BP_MODE] = BP_MODE_TEX;
        bp[BP_VSTRIDE] = 8;
        bp[BP_NATTR] = 2;
        bp[BP_DEPTH_WRITE] = 1;
        bp[BP_FLAGS] |= BP_FLAG_UNORDERED;
        bp[BP_TEX_W] = ru[GB10_PGL_RT_TEX_W];
        bp[BP_TEX_H] = ru[GB10_PGL_RT_TEX_H];
        return 0;
    case GB10_PGL_K_RASTER_TEXCOL:
        bp[BP_MODE] = BP_MODE_TEXCOL;
        bp[BP_VSTRIDE] = 12;
        bp[BP_NATTR] = 6;
        bp[BP_TEX_W] = ru[GB10_PGL_RT_TEX_W];
        bp[BP_TEX_H] = ru[GB10_PGL_RT_TEX_H];
        for (i = 0; i < 4; i++)
            bp[BP_SCISSOR + i] = ru[GB10_PGL_RT_SCISSOR + i];
        return 0;
    default:
        return -1;
    }
}

static uint32_t pgl_px(uint32_t c)
{
    return (c & 0xff000000u) | ((c & 0x000000ffu) << 16) |
           (c & 0x0000ff00u) | ((c & 0x00ff0000u) >> 16);
}

static int pgl_launch2(int kernel, const uint32_t g[3], const uint32_t b[3],
        int nargs, const uint64_t *argv)
{
    return gb10_compute_launch(pgl.mod, kernel, g, b, nargs, argv);
}

int gb10_pgl_clear(const gpu_pgl_clear_req_t *r)
{
    uint64_t words;
    uint32_t px;
    uint32_t g[3];
    const uint32_t b[3] = { 256, 1, 1 };
    uint64_t args[3];
    int rc;
    if (pgl.state != 1 || r == NULL)
        return GB10_PGL_E_UNSUPPORTED;
    if (r->w == 0 || r->h == 0 || r->stride != r->w * 4u)
        return GB10_PGL_E_DECLINED;
    if (pgl_ensure(&pgl.b_screen, &pgl.sz_screen, (uint64_t)r->stride * r->h) != 0)
        return GB10_PGL_E_DECLINED;
    /* color is 0xAABBGGRR; the surface word is 0xAARRGGBB */
    px = r->color;
    if (!r->rb_swap)
        px = (r->color & 0xff00ff00u) | ((r->color & 0xffu) << 16) |
             ((r->color >> 16) & 0xffu);
    words = (uint64_t)r->w * r->h;
    /* Opaque clear needs no GPU compute or staging: fill the destination
     * physical surface directly on the Copy Engine. */
    if (r->fb_phy &&
        gpuos_gpu_fill_phys((unsigned long long)r->fb_phy, px,
                words * 4ULL) == 0) {
        pgl.draws++;
        return GB10_PGL_OK;
    }
    g[0] = (uint32_t)((words + 255u) / 256u); g[1] = 1; g[2] = 1;
    args[0] = GB10_ARG_BUF(pgl.b_screen, 0);
    args[1] = px;
    args[2] = words;
    rc = pgl_launch2(pgl.k_fill, g, b, 3, args);
    if (rc != 0)
        return GB10_PGL_E_TIMEOUT;
    if (gb10_buf_download(pgl.b_screen, 0, r->fb_phy,
                (uint32_t)((uint64_t)r->stride * r->h)) != 0)
        return GB10_PGL_E_DECLINED;
    return GB10_PGL_OK;
}

static int pgl_draw_fs(const gpu_pgl_draw_req_t *r, const pgl_prog_t *pr)
{
    const gb10_fs_shader_t *fs = pr->fs;
    uint32_t lx, ly, lz, w, h, fb_bytes, i;
    uint64_t args[3];
    uint32_t g[3], b[3];
    int rc;
    if (!fs || !r)
        return GB10_PGL_E_UNSUPPORTED;
    (void)0;
    lx = fs->local[0]; ly = fs->local[1]; lz = fs->local[2];
    if (lx == 0 || ly == 0 || lz == 0 ||
        (uint64_t)lx * ly * lz > 1024u)
        return GB10_PGL_E_UNSUPPORTED;
    if (r->fmt != 27u || r->w == 0 || r->h == 0 ||
        r->stride != r->w * 4u)
        return GB10_PGL_E_DECLINED;
    if (r->num_uniforms > GPU_PGL_MAX_UNIF ||
        fs->unif_dwords > PGL_UNIF_WORDS)
        return GB10_PGL_E_DECLINED;
    w = r->w; h = r->h;
    fb_bytes = w * h * 4u;
    if (pgl_ensure(&pgl.b_screen, &pgl.sz_screen, fb_bytes) != 0)
        return GB10_PGL_E_DECLINED;
    if (!r->first_frame && (fs->ssbo_read_mask & 1u) &&
        gb10_buf_upload(pgl.b_screen, 0, r->fb_phy, fb_bytes) != 0)
        return GB10_PGL_E_DECLINED;
    {
        uint32_t *u = (uint32_t *)gb10_buf_cpu(pgl.b_fs_unif);
        if (!u)
            return GB10_PGL_E_DECLINED;
        memset(u, 0, PGL_UNIF_WORDS * 4u);
        if (r->num_uniforms)
            memcpy(u, r->unif, r->num_uniforms * 4u);
    }
    {
        uint64_t *t = (uint64_t *)gb10_buf_cpu(pgl.b_fs_ssbo);
        if (!t)
            return GB10_PGL_E_DECLINED;
        for (i = 0; i < 32; i++)
            t[i] = 0;
        t[0] = gb10_buf_gva(pgl.b_screen);
    }
    {
        gb10_tex_desc_t desc[GPU_PGL_MAX_TEX];
        memset(desc, 0, sizeof(desc));
        for (i = 0; i < GPU_PGL_MAX_TEX; i++) {
            uint32_t tw = r->ctex_w[i], th = r->ctex_h[i], ts;
            if (!r->ctex_phy[i] || tw == 0 || th == 0)
                continue;
            ts = r->ctex_stride[i] ? r->ctex_stride[i] : tw * 4u;
            if (ts < tw * 4u)
                return GB10_PGL_E_DECLINED;
            if (pgl_ensure(&pgl.b_fs_tx[i], &pgl.sz_fs_tx[i],
                        (uint64_t)ts * th) != 0)
                return GB10_PGL_E_DECLINED;
            if (pgl.tx_cbuf[i] != pgl.b_fs_tx[i] ||
                pgl.tx_cphy[i] != r->ctex_phy[i] ||
                pgl.tx_cw[i] != tw || pgl.tx_ch[i] != th ||
                pgl.tx_cstride[i] != ts ||
                pgl.tx_cflags[i] != r->ctex_flags[i]) {
                if (gb10_buf_upload(pgl.b_fs_tx[i], 0, r->ctex_phy[i],
                            ts * th) != 0)
                    return GB10_PGL_E_DECLINED;
                pgl.tx_cbuf[i] = pgl.b_fs_tx[i];
                pgl.tx_cphy[i] = r->ctex_phy[i];
                pgl.tx_cw[i] = tw; pgl.tx_ch[i] = th;
                pgl.tx_cstride[i] = ts;
                pgl.tx_cflags[i] = r->ctex_flags[i];
            }
            desc[i].base = gb10_buf_gva(pgl.b_fs_tx[i]);
            desc[i].w = tw;
            desc[i].h = th;
            desc[i].stride = ts;
            desc[i].linear = (r->ctex_flags[i] & 1u) ? 1u : 0u;
        }
        memcpy(gb10_buf_cpu(pgl.b_fs_tex), desc, sizeof(desc));
    }
    __asm__ volatile("dsb sy" ::: "memory");
    args[0] = GB10_ARG_BUF(pgl.b_fs_ssbo, 0);
    args[1] = GB10_ARG_BUF(pgl.b_fs_unif, 0);
    args[2] = GB10_ARG_BUF(pgl.b_fs_tex, 0);
    g[0] = (w + lx - 1u) / lx;
    g[1] = (h + ly - 1u) / ly;
    g[2] = 1;
    b[0] = lx; b[1] = ly; b[2] = lz;
    rc = gb10_compute_launch(pr->mod_fs, pr->k_fs, g, b, 3, args);
    if (rc != 0)
        return GB10_PGL_E_TIMEOUT;
    if (gb10_buf_download(pgl.b_screen, 0, r->fb_phy, fb_bytes) != 0)
        return GB10_PGL_E_DECLINED;
    pgl.draws++;
    return GB10_PGL_OK;
}


static int pgl_vkfill(int buf, uint32_t px, uint32_t words)
{
    uint32_t g[3];
    const uint32_t b[3] = { 256, 1, 1 };
    uint64_t a[3];
    if (words == 0)
        return 0;
    g[0] = (words + 255u) / 256u; g[1] = 1; g[2] = 1;
    a[0] = GB10_ARG_BUF(buf, 0);
    a[1] = px;
    a[2] = words;
    return pgl_launch2(pgl.k_fill, g, b, 3, a);
}

static int pgl_draw_vkgeom(const gpu_pgl_draw_req_t *r, const pgl_prog_t *pr)
{
    const gb10_prog_blob_t *p = &pr->b;
    const gb10_fs_shader_t *xfs = pr->xfs;
    const gb10_fs_shader_t *rfs = pr->fs;
    uint32_t fb_bytes, z_bytes, attr_bytes, vout_bytes, ntris, split, i;
    uint32_t g[3], b[3];
    uint64_t args[3];
    int rc;
    if (!xfs || !rfs || p->geom_kind != 5)
        return GB10_PGL_E_UNSUPPORTED;
    if (r->mode != 4u || r->nverts == 0 || (r->nverts % 3u) != 0 ||
        r->nverts > PGL_MAX_VERTS)
        return GB10_PGL_E_DECLINED;
    if (r->w == 0 || r->h == 0 || r->fmt != 27u ||
        r->stride != r->w * 4u || r->z_phy == 0 || r->z_stride != r->stride ||
        r->pos_phy == 0 || p->vout_stride == 0 || p->attr_stride == 0)
        return GB10_PGL_E_DECLINED;
    split = p->xform_unif_dwords;
    if (r->num_uniforms > GPU_PGL_MAX_UNIF || split > r->num_uniforms ||
        r->num_uniforms - split < p->raster_unif_dwords)
        return GB10_PGL_E_DECLINED;
    ntris = r->nverts / 3u;
    fb_bytes = r->stride * r->h;
    z_bytes = fb_bytes;
    attr_bytes = r->nverts * p->attr_stride * 4u;
    vout_bytes = r->nverts * p->vout_stride * 4u;
    if (pgl_ensure(&pgl.b_screen, &pgl.sz_screen, fb_bytes) != 0 ||
        pgl_ensure(&pgl.b_depth, &pgl.sz_depth, z_bytes) != 0 ||
        pgl_ensure(&pgl.b_gattr, &pgl.sz_gattr, attr_bytes) != 0 ||
        pgl_ensure(&pgl.b_gvout, &pgl.sz_gvout, vout_bytes) != 0)
        return GB10_PGL_E_DECLINED;
    if (pgl.depth_cache_buf != pgl.b_depth)
        pgl.depth_cache_phy = 0;
    if (r->first_frame) {
        rc = pgl_vkfill(pgl.b_screen, pgl_px(r->clear_rgba), r->w * r->h);
        if (rc == 0)
            rc = pgl_vkfill(pgl.b_depth, 0xffffffffu, r->w * r->h);
        if (rc != 0)
            return GB10_PGL_E_TIMEOUT;
    } else {
        if (gb10_buf_upload(pgl.b_screen, 0, r->fb_phy, fb_bytes) != 0)
            return GB10_PGL_E_DECLINED;
        if (pgl.depth_cache_phy != r->z_phy) {
            if (gb10_buf_upload(pgl.b_depth, 0, r->z_phy, z_bytes) != 0)
                return GB10_PGL_E_DECLINED;
        }
    }
    if (gb10_buf_upload(pgl.b_gattr, 0, r->pos_phy, attr_bytes) != 0)
        return GB10_PGL_E_DECLINED;
    /* raster textures (TMU descriptors, unit = dense sampler index) */
    {
        gb10_tex_desc_t desc[GPU_PGL_MAX_TEX];
        memset(desc, 0, sizeof(desc));
        for (i = 0; i < GPU_PGL_MAX_TEX; i++) {
            uint32_t tw, th, ts;
            if (!(rfs->tex_mask & (1u << i)))
                continue;
            tw = r->ctex_w[i]; th = r->ctex_h[i];
            if (!r->ctex_phy[i] || tw == 0 || th == 0)
                return GB10_PGL_E_DECLINED;
            ts = r->ctex_stride[i] ? r->ctex_stride[i] : tw * 4u;
            if (ts < tw * 4u)
                return GB10_PGL_E_DECLINED;
            if (pgl_ensure(&pgl.b_fs_tx[i], &pgl.sz_fs_tx[i],
                        (uint64_t)ts * th) != 0)
                return GB10_PGL_E_DECLINED;
            if (pgl.tx_cbuf[i] != pgl.b_fs_tx[i] ||
                pgl.tx_cphy[i] != r->ctex_phy[i] ||
                pgl.tx_cw[i] != tw || pgl.tx_ch[i] != th ||
                pgl.tx_cstride[i] != ts ||
                pgl.tx_cflags[i] != r->ctex_flags[i]) {
                if (gb10_buf_upload(pgl.b_fs_tx[i], 0, r->ctex_phy[i],
                            ts * th) != 0)
                    return GB10_PGL_E_DECLINED;
                pgl.tx_cbuf[i] = pgl.b_fs_tx[i];
                pgl.tx_cphy[i] = r->ctex_phy[i];
                pgl.tx_cw[i] = tw; pgl.tx_ch[i] = th;
                pgl.tx_cstride[i] = ts;
                pgl.tx_cflags[i] = r->ctex_flags[i];
            }
            desc[i].base = gb10_buf_gva(pgl.b_fs_tx[i]);
            desc[i].w = tw; desc[i].h = th; desc[i].stride = ts;
            /* The Vulkan CPU rasterizer samples textures with truncated
             * nearest; force nearest here too so GPU and CPU pixels match
             * (ImGui's 1-px font glyphs otherwise halve their coverage under
             * bilinear sampling). */
            desc[i].linear = 0u;
        }
        memcpy(gb10_buf_cpu(pgl.b_fs_tex), desc, sizeof(desc));
    }
    {
        uint32_t *xu = (uint32_t *)gb10_buf_cpu(pgl.b_xu);
        uint32_t *ru = (uint32_t *)gb10_buf_cpu(pgl.b_ru);
        uint64_t *t = (uint64_t *)gb10_buf_cpu(pgl.b_fs_ssbo);
        uint32_t rs_words = r->num_uniforms - split;
        if (!xu || !ru || !t)
            return GB10_PGL_E_DECLINED;
        memset(xu, 0, PGL_UNIF_WORDS * 4u);
        memcpy(xu, r->unif, split * 4u);
        memset(ru, 0, PGL_UNIF_WORDS * 4u);
        memcpy(ru, r->unif + split, rs_words * 4u);
        for (i = 0; i < 32; i++)
            t[i] = 0;
        t[0] = gb10_buf_gva(pgl.b_gvout);
        t[1] = gb10_buf_gva(pgl.b_gattr);
        __asm__ volatile("dsb sy" ::: "memory");
        args[0] = GB10_ARG_BUF(pgl.b_fs_ssbo, 0);
        args[1] = GB10_ARG_BUF(pgl.b_xu, 0);
        args[2] = GB10_ARG_BUF(pgl.b_fs_tex, 0);
        b[0] = xfs->local[0]; b[1] = xfs->local[1]; b[2] = xfs->local[2];
        {
            uint32_t xprod = b[0] * b[1] * b[2];
            g[0] = (r->nverts + xprod - 1u) / xprod; g[1] = 1; g[2] = 1;
        }
        rc = gb10_compute_launch(pr->mod_xf, pr->k_xf, g, b, 3, args);
        if (rc != 0)
            return GB10_PGL_E_TIMEOUT;
        for (i = 0; i < 32; i++)
            t[i] = 0;
        t[0] = gb10_buf_gva(pgl.b_screen);
        t[1] = gb10_buf_gva(pgl.b_gvout);
        t[2] = gb10_buf_gva(pgl.b_depth);
        __asm__ volatile("dsb sy" ::: "memory");
        args[1] = GB10_ARG_BUF(pgl.b_ru, 0);
        b[0] = rfs->local[0]; b[1] = rfs->local[1]; b[2] = rfs->local[2];
        if (p->geom_tpw > 0)
            g[0] = (ntris + p->geom_tpw - 1u) / p->geom_tpw;
        else
            g[0] = ntris;
        g[1] = 1; g[2] = 1;
        rc = gb10_compute_launch(pr->mod_fs, pr->k_fs, g, b, 3, args);
        if (rc != 0)
            return GB10_PGL_E_TIMEOUT;
    }
    if (gb10_buf_download(pgl.b_screen, 0, r->fb_phy, fb_bytes) != 0)
        return GB10_PGL_E_DECLINED;
    pgl.depth_cache_phy = r->z_phy;
    pgl.depth_cache_buf = pgl.b_depth;
    pgl.draws++;
    pgl.last_tris = ntris;
    return GB10_PGL_OK;
}

int gb10_pgl_draw(const gpu_pgl_draw_req_t *r)
{
    const pgl_prog_t *pr;
    const gb10_prog_blob_t *p;
    uint32_t kind, split, ntris, tiles_x, tiles_y, tiles, cap;
    int textured, use_depth, use_attr1, unordered, rc;
    uint32_t pos_stride[5] = { 0, 12, 24, 16, 40 };
    const uint32_t *unif, *ru;
    uint32_t ul[GPU_PGL_MAX_UNIF];
    uint64_t need;
    uint32_t *xu, *ru_cpu, *bp;
    uint64_t args[8];
    uint32_t g[3], b[3];
    uint32_t fb_bytes, z_bytes;
    uint32_t clear_px;
    int use_col = 0;

    if (pgl.state != 1 || r == NULL)
        return GB10_PGL_E_UNSUPPORTED;
    if (r->handle >= PGL_MAX_PROGS || !pgl.prog[r->handle].used)
        return GB10_PGL_E_UNSUPPORTED;
    pr = &pgl.prog[r->handle];
    p = &pr->b;
    if (p->geom_kind == 0)
        return pgl_draw_fs(r, pr);
    if (p->geom_kind == 5)
        return pgl_draw_vkgeom(r, pr);
    kind = p->geom_kind;
    split = p->xform_unif_dwords;
    textured = kind == GB10_PGL_KIND_TEX || kind == GB10_PGL_KIND_TEXCOL;
    use_depth = kind != GB10_PGL_KIND_TEXCOL;
    use_attr1 = kind == GB10_PGL_KIND_GOURAUD || kind == GB10_PGL_KIND_INST;
    if (r->nverts == 0 || r->nverts % 3u != 0 || r->nverts > PGL_MAX_VERTS)
        return GB10_PGL_E_DECLINED;
    if (r->w == 0 || r->h == 0 || r->stride < r->w * 4u ||
        (r->stride & 3u) != 0 || r->fmt != 27u)
        return GB10_PGL_E_DECLINED;
    if (use_depth && (r->z_phy == 0 || r->z_stride != r->stride))
        return GB10_PGL_E_DECLINED;
    if (r->pos_phy == 0 || (use_attr1 && r->col_phy == 0))
        return GB10_PGL_E_DECLINED;
    if (r->num_uniforms == 0 || r->num_uniforms > GPU_PGL_MAX_UNIF ||
        split > r->num_uniforms || r->num_uniforms - split < p->raster_unif_dwords)
        return GB10_PGL_E_DECLINED;
    memcpy(ul, r->unif, r->num_uniforms * 4u);
    unif = ul;
    ru = unif + split;
    if (textured &&
        (r->ctex_phy[0] == 0 || r->ctex_w[0] == 0 || r->ctex_h[0] == 0 ||
         r->ctex_stride[0] != r->ctex_w[0] * 4u ||
         ru[GB10_PGL_RT_TEX_W] != r->ctex_w[0] ||
         ru[GB10_PGL_RT_TEX_H] != r->ctex_h[0]))
        return GB10_PGL_E_DECLINED;
    if (kind == GB10_PGL_KIND_INST &&
        (r->ctex_phy[0] == 0 || r->ctex_stride[0] == 0 || r->ctex_h[0] == 0))
        return GB10_PGL_E_DECLINED;

    ntris = r->nverts / 3u;
    tiles_x = (r->w + BP_TILE - 1u) / BP_TILE;
    tiles_y = (r->h + BP_TILE - 1u) / BP_TILE;
    tiles = tiles_x * tiles_y;
    if (tiles > PGL_MAX_TILES)
        return GB10_PGL_E_DECLINED;
    cap = PGL_LIST_WORDS / tiles;
    if (cap > PGL_CAP_MAX) cap = PGL_CAP_MAX;
    if (cap < PGL_CAP_MIN)
        return GB10_PGL_E_DECLINED;

    fb_bytes = r->stride * r->h;
    z_bytes = fb_bytes;
    if (pgl_ensure(&pgl.b_screen, &pgl.sz_screen, fb_bytes) != 0)
        return GB10_PGL_E_DECLINED;
    if (use_depth && pgl_ensure(&pgl.b_depth, &pgl.sz_depth, z_bytes) != 0)
        return GB10_PGL_E_DECLINED;
    need = (uint64_t)r->nverts * pos_stride[kind];
    if (pgl_ensure(&pgl.b_pos, &pgl.sz_pos, need) != 0)
        return GB10_PGL_E_DECLINED;
    if (use_attr1) {
        uint32_t col_bytes = 12u;
        if (p->xform_kernel == GB10_PGL_K_XFORM_COLOR &&
            unif[GB10_PGL_XF_COL_ALPHA] != 0u)
            col_bytes = 16u;
        if (pgl_ensure(&pgl.b_col, &pgl.sz_col,
                    (uint64_t)r->nverts * col_bytes) != 0)
            return GB10_PGL_E_DECLINED;
        use_col = (int)col_bytes;
    }
    if (textured || kind == GB10_PGL_KIND_INST) {
        if (pgl_ensure(&pgl.b_ctex, &pgl.sz_ctex,
                    (uint64_t)r->ctex_stride[0] * r->ctex_h[0]) != 0)
            return GB10_PGL_E_DECLINED;
    }

    /* stage inputs from the client's physical buffers */
    if (!r->first_frame) {
        if (gb10_buf_upload(pgl.b_screen, 0, r->fb_phy, fb_bytes) != 0)
            return GB10_PGL_E_DECLINED;
    }
    if (gb10_buf_upload(pgl.b_pos, 0, r->pos_phy,
                (uint32_t)((uint64_t)r->nverts * pos_stride[kind])) != 0)
        return GB10_PGL_E_DECLINED;
    if (use_attr1 &&
        gb10_buf_upload(pgl.b_col, 0, r->col_phy,
                (uint32_t)((uint64_t)r->nverts * use_col)) != 0)
        return GB10_PGL_E_DECLINED;
    if ((textured || kind == GB10_PGL_KIND_INST) &&
        gb10_buf_upload(pgl.b_ctex, 0, r->ctex_phy[0],
                r->ctex_stride[0] * r->ctex_h[0]) != 0)
        return GB10_PGL_E_DECLINED;

    xu = (uint32_t *)gb10_buf_cpu(pgl.b_xu);
    ru_cpu = (uint32_t *)gb10_buf_cpu(pgl.b_ru);
    bp = (uint32_t *)gb10_buf_cpu(pgl.b_bp);
    if (xu == NULL || ru_cpu == NULL || bp == NULL)
        return GB10_PGL_E_DECLINED;
    clear_px = pgl_px(r->clear_rgba);
    if (pgl_fill_bp(bp, p->raster_kernel, ru, tiles_x, tiles_y, cap,
                r->first_frame, clear_px) != 0)
        return GB10_PGL_E_DECLINED;
    unordered = (bp[BP_FLAGS] & BP_FLAG_UNORDERED) != 0u;
    if (unordered) {
        cap = PGL_LIST_WORDS / tiles;
        bp[BP_CAP] = cap;
    }
    memcpy(xu, unif, split * 4u);
    memcpy(ru_cpu, ru, p->raster_unif_dwords * 4u);
    memset(gb10_buf_cpu(pgl.b_cnt), 0, tiles * 4u);
    __asm__ volatile("dsb sy" ::: "memory");

    {
        int ctex = (textured || kind == GB10_PGL_KIND_INST) ? pgl.b_ctex
                                                            : pgl.b_bp;
        int colb = use_attr1 ? pgl.b_col : pgl.b_bp;
        int na = 0;

        args[na++] = GB10_ARG_BUF(pgl.b_vout, 0);
        args[na++] = GB10_ARG_BUF(pgl.b_pos, 0);
        if (use_attr1)
            args[na++] = GB10_ARG_BUF(colb, 0);
        if (kind == GB10_PGL_KIND_INST)
            args[na++] = GB10_ARG_BUF(ctex, 0);
        args[na++] = GB10_ARG_BUF(pgl.b_xu, 0);
        g[0] = (r->nverts + 63u) / 64u; g[1] = 1; g[2] = 1;
        b[0] = 64; b[1] = 1; b[2] = 1;
        rc = pgl_launch2(pr->k_xform, g, b, na, args);
        if (rc != 0)
            return GB10_PGL_E_TIMEOUT;
    }
    {
        uint64_t sa[6];
        sa[0] = GB10_ARG_BUF(pgl.b_trec, 0);
        sa[1] = GB10_ARG_BUF(pgl.b_cnt, 0);
        sa[2] = GB10_ARG_BUF(pgl.b_list, 0);
        sa[3] = GB10_ARG_BUF(pgl.b_vout, 0);
        sa[4] = GB10_ARG_BUF(pgl.b_ru, 0);
        sa[5] = GB10_ARG_BUF(pgl.b_bp, 0);
        g[0] = (ntris + 255u) / 256u; g[1] = 1; g[2] = 1;
        b[0] = 256; b[1] = 1; b[2] = 1;
        rc = pgl_launch2(pgl.k_setup, g, b, 6, sa);
        if (rc != 0)
            return GB10_PGL_E_TIMEOUT;
    }
    if (!unordered) {
        uint64_t oa[3];
        oa[0] = GB10_ARG_BUF(pgl.b_cnt, 0);
        oa[1] = GB10_ARG_BUF(pgl.b_list, 0);
        oa[2] = GB10_ARG_BUF(pgl.b_bp, 0);
        g[0] = (tiles + 255u) / 256u; g[1] = 1; g[2] = 1;
        b[0] = 256; b[1] = 1; b[2] = 1;
        rc = pgl_launch2(pgl.k_sort, g, b, 3, oa);
        if (rc != 0)
            return GB10_PGL_E_TIMEOUT;
    }
    {
        uint64_t ra[8];
        int ctex_b = (textured || kind == GB10_PGL_KIND_INST) ? pgl.b_ctex
                                                              : pgl.b_bp;
        ra[0] = GB10_ARG_BUF(pgl.b_screen, 0);
        ra[1] = GB10_ARG_BUF(use_depth ? pgl.b_depth : pgl.b_screen, 0);
        ra[2] = GB10_ARG_BUF(pgl.b_trec, 0);
        ra[3] = GB10_ARG_BUF(pgl.b_cnt, 0);
        ra[4] = GB10_ARG_BUF(pgl.b_list, 0);
        ra[5] = GB10_ARG_BUF(ctex_b, 0);
        ra[6] = GB10_ARG_BUF(pgl.b_ru, 0);
        ra[7] = GB10_ARG_BUF(pgl.b_bp, 0);
        g[0] = tiles_x; g[1] = tiles_y; g[2] = 1;
        b[0] = BP_TILE; b[1] = BP_TILE; b[2] = 1;
        rc = pgl_launch2(pgl.k_raster, g, b, 8, ra);
        if (rc != 0)
            return GB10_PGL_E_TIMEOUT;
    }
    if (gb10_buf_download(pgl.b_screen, 0, r->fb_phy, fb_bytes) != 0)
        return GB10_PGL_E_DECLINED;
    pgl.draws++;
    pgl.last_tris = ntris;
    return GB10_PGL_OK;
}

static int pgl_scale_ready(void)
{
    if (pgl.mod_scale < 0) {
        pgl.mod_scale = gb10_prog_load(gb10_pgl_scale_cubin,
                sizeof(gb10_pgl_scale_cubin));
        if (pgl.mod_scale < 0)
            return -1;
        pgl.k_scale = gb10_kernel_find(pgl.mod_scale, "pgl_scale");
        if (pgl.k_scale < 0)
            return -1;
    }
    return 0;
}

int gb10_pgl_scale_to(const gpu_scale_req_t *r)
{
    uint64_t src_bytes, dst_bytes, args[8];
    uint32_t g[3];
    const uint32_t b[3] = { 256, 1, 1 };
    int rc;
    if (pgl.state != 1 || r == NULL)
        return GB10_PGL_E_UNSUPPORTED;
    if (r->src_w == 0 || r->src_h == 0 || r->dst_w == 0 || r->dst_h == 0 ||
        r->src_w > 16384u || r->src_h > 16384u ||
        r->dst_w > 16384u || r->dst_h > 16384u ||
        r->src_phy == 0 || r->dst_phy == 0)
        return GB10_PGL_E_DECLINED;
    src_bytes = (uint64_t)r->src_w * r->src_h * 4u;
    dst_bytes = (uint64_t)r->dst_w * r->dst_h * 4u;
    if (src_bytes > 0x10000000ULL || dst_bytes > 0x10000000ULL)
        return GB10_PGL_E_DECLINED;
    if (pgl_scale_ready() != 0)
        return GB10_PGL_E_DECLINED;
    if (pgl_ensure(&pgl.b_scale_src, &pgl.sz_scale_src, src_bytes) != 0 ||
        pgl_ensure(&pgl.b_scale_dst, &pgl.sz_scale_dst, dst_bytes) != 0)
        return GB10_PGL_E_DECLINED;
    if (gb10_buf_upload(pgl.b_scale_src, 0, r->src_phy,
                (uint32_t)src_bytes) != 0)
        return GB10_PGL_E_DECLINED;
    args[0] = GB10_ARG_BUF(pgl.b_scale_dst, 0);
    args[1] = GB10_ARG_BUF(pgl.b_scale_src, 0);
    args[2] = r->src_w;
    args[3] = r->src_h;
    args[4] = r->dst_w;
    args[5] = r->dst_h;
    args[6] = (r->dst_w > 1u) ?
            ((((uint64_t)(r->src_w - 1u) << 15) + r->dst_w - 2u) /
             (r->dst_w - 1u)) : 0u;
    args[7] = (r->dst_h > 1u) ?
            ((((uint64_t)(r->src_h - 1u) << 15) + r->dst_h - 2u) /
             (r->dst_h - 1u)) : 0u;
    g[0] = (r->dst_w + 255u) / 256u;
    g[1] = r->dst_h;
    g[2] = 1;
    rc = gb10_compute_launch(pgl.mod_scale, pgl.k_scale, g, b, 8, args);
    if (rc != 0)
        return GB10_PGL_E_TIMEOUT;
    if (gb10_buf_download(pgl.b_scale_dst, 0, r->dst_phy,
                (uint32_t)dst_bytes) != 0)
        return GB10_PGL_E_DECLINED;
    return GB10_PGL_OK;
}

int gb10_pgl_cl_dispatch(const gpu_cl_dispatch_req_t *r)
{
    const pgl_prog_t *pr;
    const gb10_fs_shader_t *fs;
    uint32_t lx, ly, lz, i, maxb = 0;
    uint64_t args[3];
    uint32_t g[3], b[3];
    int rc;
    if (pgl.state != 1 || r == NULL)
        return GB10_PGL_E_UNSUPPORTED;
    if (r->handle >= PGL_MAX_PROGS || !pgl.prog[r->handle].used ||
        !pgl.prog[r->handle].is_fs)
        return GB10_PGL_E_UNSUPPORTED;
    pr = &pgl.prog[r->handle];
    fs = pr->fs;
    if (!fs || r->num_args > GPU_PGL_CL_MAX_ARGS ||
        r->num_uniforms > GPU_PGL_MAX_UNIF ||
        fs->nssbo == 0 || fs->nssbo > GPU_PGL_CL_MAX_ARGS)
        return GB10_PGL_E_DECLINED;
    lx = fs->local[0]; ly = fs->local[1]; lz = fs->local[2];
    if (lx == 0 || ly == 0 || lz == 0 ||
        (uint64_t)lx * ly * lz > 1024u ||
        (uint64_t)lx * ly * lz != (uint64_t)r->wg_size)
        return GB10_PGL_E_DECLINED;
    if (r->wg_count[0] == 0 || r->wg_count[1] == 0 || r->wg_count[2] == 0)
        return GB10_PGL_E_DECLINED;
    for (i = 0; i < fs->nssbo; i++) {
        uint32_t bind = fs->bindmap[i];
        if (bind >= GPU_PGL_CL_MAX_ARGS || bind >= r->num_args)
            return GB10_PGL_E_DECLINED;
        if (bind > maxb)
            maxb = bind;
    }
    for (i = 0; i <= maxb; i++) {
        if (r->arg_phy[i] == 0 || r->arg_size[i] == 0)
            return GB10_PGL_E_DECLINED;
        if (pgl_ensure(&pgl.b_cl_arg[i], &pgl.sz_cl_arg[i],
                    (uint64_t)r->arg_size[i]) != 0)
            return GB10_PGL_E_DECLINED;
        if (gb10_buf_upload(pgl.b_cl_arg[i], 0, r->arg_phy[i],
                    r->arg_size[i]) != 0)
            return GB10_PGL_E_DECLINED;
    }
    {
        uint32_t *u = (uint32_t *)gb10_buf_cpu(pgl.b_fs_unif);
        uint64_t *t = (uint64_t *)gb10_buf_cpu(pgl.b_fs_ssbo);
        if (!u || !t)
            return GB10_PGL_E_DECLINED;
        memset(u, 0, PGL_UNIF_WORDS * 4u);
        if (r->num_uniforms)
            memcpy(u, r->unif, r->num_uniforms * 4u);
        for (i = 0; i < 32; i++)
            t[i] = 0;
        for (i = 0; i <= maxb; i++)
            t[i] = gb10_buf_gva(pgl.b_cl_arg[i]);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    args[0] = GB10_ARG_BUF(pgl.b_fs_ssbo, 0);
    args[1] = GB10_ARG_BUF(pgl.b_fs_unif, 0);
    args[2] = GB10_ARG_BUF(pgl.b_fs_tex, 0);
    g[0] = r->wg_count[0]; g[1] = r->wg_count[1]; g[2] = r->wg_count[2];
    b[0] = lx; b[1] = ly; b[2] = lz;
    rc = gb10_compute_launch(pr->mod_fs, pr->k_fs, g, b, 3, args);
    if (rc != 0) {
        nv_printf(0, "[gpud] cl dispatch launch FAIL h=%u rc=%d g=%ux%ux%u b=%ux%u\n",
                r->handle, rc, g[0], g[1], g[2], b[0], b[1]);
        return GB10_PGL_E_TIMEOUT;
    }
    for (i = 0; i <= maxb; i++) {
        if (gb10_buf_download(pgl.b_cl_arg[i], 0, r->arg_phy[i],
                    r->arg_size[i]) != 0)
            return GB10_PGL_E_DECLINED;
    }
    pgl.draws++;
    return GB10_PGL_OK;
}
