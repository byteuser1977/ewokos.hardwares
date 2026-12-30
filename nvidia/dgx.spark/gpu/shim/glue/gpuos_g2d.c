/* GB10 GPU 2D op offload inside /dev/gpu: rect-scoped CE staging + compute
 * kernels for fill_alpha, blit, blit_alpha, rotate and gaussian blur. */
#include "gpuos_host.h"
#include "nv.h"
#include "gb10_compute.h"
#include "g2d_gpu.h"
#include "gb10_pgl_g2d_cubin.h"
#include <string.h>

extern int nv_printf(unsigned int level, const char *fmt, ...);
extern int gpuos_gpu_copy_rect_phys(NvU64 dst_pa, NvU32 dst_pitch, NvU64 src_pa,
        NvU32 src_pitch, NvU32 width_bytes, NvU32 height);

#define G2D_NSLOT 3
static int g2d_mod = -1;
static int k_fill_alpha, k_blit, k_blit_alpha, k_rot90, k_rot180, k_rot270;
static int k_rot_any, k_gauss_h, k_gauss_v;
static int g2d_buf[G2D_NSLOT] = { -1, -1, -1 };
static uint64_t g2d_buf_sz[G2D_NSLOT] = { 0, 0, 0 };

static int g2d_ready(void)
{
    if (g2d_mod >= 0)
        return 0;
    g2d_mod = gb10_prog_load(gb10_pgl_g2d_cubin, sizeof(gb10_pgl_g2d_cubin));
    if (g2d_mod < 0) {
        nv_printf(0, "[gpud] g2d prog_load failed\n");
        return -1;
    }
    k_fill_alpha = gb10_kernel_find(g2d_mod, "g2d_fill_alpha");
    k_blit = gb10_kernel_find(g2d_mod, "g2d_blit");
    k_blit_alpha = gb10_kernel_find(g2d_mod, "g2d_blit_alpha");
    k_rot90 = gb10_kernel_find(g2d_mod, "g2d_rot90");
    k_rot180 = gb10_kernel_find(g2d_mod, "g2d_rot180");
    k_rot270 = gb10_kernel_find(g2d_mod, "g2d_rot270");
    k_rot_any = gb10_kernel_find(g2d_mod, "g2d_rotate_any");
    k_gauss_h = gb10_kernel_find(g2d_mod, "g2d_gauss_h");
    k_gauss_v = gb10_kernel_find(g2d_mod, "g2d_gauss_v");
    if (k_fill_alpha < 0 || k_blit < 0 || k_blit_alpha < 0 ||
        k_rot90 < 0 || k_rot180 < 0 || k_rot270 < 0 || k_rot_any < 0 ||
        k_gauss_h < 0 || k_gauss_v < 0) {
        nv_printf(0, "[gpud] g2d missing kernel mod=%d k=%d/%d/%d/%d/%d/%d/%d/%d/%d\n",
                g2d_mod, k_fill_alpha, k_blit, k_blit_alpha, k_rot90,
                k_rot180, k_rot270, k_rot_any, k_gauss_h, k_gauss_v);
        gb10_prog_free(g2d_mod);
        g2d_mod = -1;
        return -1;
    }
    nv_printf(0, "[gpud] g2d ready mod=%d\n", g2d_mod);
    return 0;
}

static int g2d_ensure(int slot, uint64_t bytes)
{
    uint64_t need = (bytes + 0xfffULL) & ~0xfffULL;
    int id;
    if (need == 0)
        need = 0x1000;
    if (slot < 0 || slot >= G2D_NSLOT || g2d_ready() != 0)
        return -1;
    if (g2d_buf[slot] >= 0 && g2d_buf_sz[slot] >= need)
        return g2d_buf[slot];
    if (g2d_buf[slot] >= 0) {
        gb10_buf_free(g2d_buf[slot]);
        g2d_buf[slot] = -1;
        g2d_buf_sz[slot] = 0;
    }
    id = gb10_buf_alloc(need);
    if (id < 0) {
        nv_printf(0, "[gpud] g2d buf alloc fail slot=%d need=0x%llx\n", slot,
                (unsigned long long)need);
        return -1;
    }
    g2d_buf[slot] = id;
    g2d_buf_sz[slot] = need;
    return id;
}

static uint64_t g2d_buf_pa(int slot)
{
    return (uint64_t)(uintptr_t)gb10_buf_cpu(g2d_buf[slot]);
}

static int g2d_stage_in(int slot, uint64_t src_phy, uint32_t pitch,
        int32_t x, int32_t y, uint32_t w, uint32_t h)
{
    uint64_t pa = src_phy + (uint64_t)(uint32_t)y * pitch + (uint64_t)(uint32_t)x * 4ULL;
    uint32_t wb = w * 4u;
    if (x == 0 && wb == pitch)
        return gb10_buf_upload(g2d_buf[slot], 0, pa, wb * h);
    return gpuos_gpu_copy_rect_phys(g2d_buf_pa(slot), wb, pa, pitch, wb, h);
}

static int g2d_stage_out(int slot, uint64_t dst_phy, uint32_t pitch,
        int32_t x, int32_t y, uint32_t w, uint32_t h)
{
    uint64_t pa = dst_phy + (uint64_t)(uint32_t)y * pitch + (uint64_t)(uint32_t)x * 4ULL;
    uint32_t wb = w * 4u;
    if (x == 0 && wb == pitch)
        return gb10_buf_download(g2d_buf[slot], 0, pa, wb * h);
    return gpuos_gpu_copy_rect_phys(pa, pitch, g2d_buf_pa(slot), wb, wb, h);
}

static int g2d_launch(int kern, uint32_t gw, uint32_t rows,
        int nargs, uint64_t *args)
{
    uint32_t gy = rows > 48u ? 48u : rows;
    uint32_t g[3] = { gw, gy, 1 };
    const uint32_t b[3] = { 256, 1, 1 };
    if (kern < 0 || gw == 0 || rows == 0)
        return -1;
    return gb10_compute_launch(g2d_mod, kern, g, b, nargs, args);
}

int gpuos_g2d_fill_alpha(const gpu_g2d_fill_alpha_req_t *r)
{
    uint32_t w, h;
    int ba;
    uint64_t args[4];
    if (r == NULL || r->dst_phy == 0 || g2d_ready() != 0) {
        nv_printf(0, "[gpud] g2d fill_alpha pre fail r=%p phy=0x%llx\n",
                (void *)r, r ? (unsigned long long)r->dst_phy : 0ULL);
        return -1;
    }
    if (r->x < 0 || r->y < 0 || r->x + r->w > (int32_t)r->dst_w ||
        r->y + r->h > (int32_t)r->dst_h) {
        nv_printf(0, "[gpud] g2d fill_alpha bounds x=%d y=%d w=%d h=%d dw=%u dh=%u\n",
                r->x, r->y, r->w, r->h, r->dst_w, r->dst_h);
        return -1;
    }
    if (r->w <= 0 || r->h <= 0 || ((r->color >> 24) & 0xffu) == 0)
        return 0;
    w = (uint32_t)r->w;
    h = (uint32_t)r->h;
    ba = g2d_ensure(0, (uint64_t)w * h * 4u);
    if (ba < 0)
        return -1;
    if (g2d_stage_in(0, r->dst_phy, r->dst_w * 4u, r->x, r->y, w, h) != 0) {
        nv_printf(0, "[gpud] g2d fill_alpha stage_in fail\n");
        return -1;
    }
    args[0] = GB10_ARG_BUF(ba, 0);
    args[1] = w;
    args[2] = h;
    args[3] = r->color;
    if (g2d_launch(k_fill_alpha, (w + 255u) / 256u, h, 4, args) != 0) {
        nv_printf(0, "[gpud] g2d fill_alpha launch fail\n");
        return -1;
    }
    if (g2d_stage_out(0, r->dst_phy, r->dst_w * 4u, r->x, r->y, w, h) != 0) {
        nv_printf(0, "[gpud] g2d fill_alpha stage_out fail\n");
        return -1;
    }
    return 0;
}

int gpuos_g2d_blit(const gpu_g2d_blit_req_t *r, int use_alpha)
{
    uint32_t sw, sh, dw, dh;
    int ba, bb;
    uint64_t args[8];
    if (r == NULL || r->src_phy == 0 || r->dst_phy == 0 || g2d_ready() != 0)
        return -1;
    if (r->sx < 0 || r->sy < 0 || r->dx < 0 || r->dy < 0 ||
        r->sx + r->sw > (int32_t)r->src_w || r->sy + r->sh > (int32_t)r->src_h ||
        r->dx + r->dw > (int32_t)r->dst_w || r->dy + r->dh > (int32_t)r->dst_h)
        return -1;
    if (r->sw <= 0 || r->sh <= 0 || r->dw <= 0 || r->dh <= 0 ||
        (use_alpha && r->alpha == 0))
        return 0;
    sw = (uint32_t)r->sw; sh = (uint32_t)r->sh;
    dw = (uint32_t)r->dw; dh = (uint32_t)r->dh;
    ba = g2d_ensure(0, (uint64_t)sw * sh * 4u);
    bb = g2d_ensure(1, (uint64_t)dw * dh * 4u);
    if (ba < 0 || bb < 0)
        return -1;
    if (g2d_stage_in(0, r->src_phy, r->src_w * 4u, r->sx, r->sy, sw, sh) != 0)
        return -1;
    if (use_alpha &&
        g2d_stage_in(1, r->dst_phy, r->dst_w * 4u, r->dx, r->dy, dw, dh) != 0)
        return -1;
    args[0] = GB10_ARG_BUF(bb, 0);
    args[1] = GB10_ARG_BUF(ba, 0);
    args[2] = sw; args[3] = sh; args[4] = dw; args[5] = dh;
    if (use_alpha) {
        args[6] = r->alpha;
        if (g2d_launch(k_blit_alpha, (dw + 255u) / 256u, dh, 7, args) != 0)
            return -1;
    }
    else {
        if (g2d_launch(k_blit, (dw + 255u) / 256u, dh, 6, args) != 0)
            return -1;
    }
    return g2d_stage_out(1, r->dst_phy, r->dst_w * 4u, r->dx, r->dy, dw, dh);
}

int gpuos_g2d_rotate(const gpu_g2d_rotate_req_t *r)
{
    uint32_t sw, sh, dw, dh;
    int ba, bb;
    uint64_t args[14];
    int deg;
    if (r == NULL || r->src_phy == 0 || r->dst_phy == 0 || g2d_ready() != 0)
        return -1;
    sw = r->src_w; sh = r->src_h; dw = r->dst_w; dh = r->dst_h;
    if (sw == 0 || sh == 0 || dw == 0 || dh == 0)
        return -1;
    ba = g2d_ensure(0, (uint64_t)sw * sh * 4u);
    bb = g2d_ensure(1, (uint64_t)dw * dh * 4u);
    if (ba < 0 || bb < 0)
        return -1;
    if (gb10_buf_upload(ba, 0, r->src_phy, sw * sh * 4u) != 0)
        return -1;
    deg = ((r->degree % 360) + 360) % 360;
    args[0] = GB10_ARG_BUF(bb, 0);
    args[1] = GB10_ARG_BUF(ba, 0);
    args[2] = sw;
    args[3] = sh;
    if (deg == 90) {
        if (sh != dw || sw != dh) return -1;
        if (g2d_launch(k_rot90, (sh + 255u) / 256u, sw, 4, args) != 0) return -1;
    }
    else if (deg == 270) {
        if (sh != dw || sw != dh) return -1;
        if (g2d_launch(k_rot270, (sh + 255u) / 256u, sw, 4, args) != 0) return -1;
    }
    else if (deg == 180) {
        if (sw != dw || sh != dh) return -1;
        if (g2d_launch(k_rot180, (sw + 255u) / 256u, sh, 4, args) != 0) return -1;
    }
    else {
        args[4] = dw; args[5] = dh;
        args[6] = (uint32_t)r->bw; args[7] = (uint32_t)r->bh;
        args[8] = (uint32_t)r->c; args[9] = (uint32_t)r->s;
        args[10] = (uint32_t)r->scx; args[11] = (uint32_t)r->scy;
        args[12] = (uint32_t)r->dcx; args[13] = (uint32_t)r->dcy;
        if (g2d_launch(k_rot_any, (dw + 255u) / 256u, dh, 14, args) != 0)
            return -1;
    }
    return gb10_buf_download(bb, 0, r->dst_phy, dw * dh * 4u);
}

int gpuos_g2d_gauss(const gpu_g2d_gauss_req_t *r)
{
    uint32_t w, h;
    int ba, bb;
    uint64_t args[5];
    if (r == NULL || r->dst_phy == 0 || g2d_ready() != 0)
        return -1;
    if (r->x < 0 || r->y < 0 || r->x + r->w > (int32_t)r->dst_w ||
        r->y + r->h > (int32_t)r->dst_h)
        return -1;
    if (r->radius < 1 || r->radius > 4 || r->w <= 0 || r->h <= 0)
        return -1;
    w = (uint32_t)r->w;
    h = (uint32_t)r->h;
    ba = g2d_ensure(0, (uint64_t)w * h * 4u);
    bb = g2d_ensure(1, (uint64_t)w * h * 4u);
    if (ba < 0 || bb < 0)
        return -1;
    if (g2d_stage_in(0, r->dst_phy, r->dst_w * 4u, r->x, r->y, w, h) != 0)
        return -1;
    args[0] = GB10_ARG_BUF(ba, 0);
    args[1] = GB10_ARG_BUF(bb, 0);
    args[2] = w; args[3] = h; args[4] = (uint32_t)r->radius;
    if (g2d_launch(k_gauss_h, (w + 255u) / 256u, h, 5, args) != 0)
        return -1;
    args[0] = GB10_ARG_BUF(bb, 0);
    args[1] = GB10_ARG_BUF(ba, 0);
    if (g2d_launch(k_gauss_v, (w + 255u) / 256u, h, 5, args) != 0)
        return -1;
    if (g2d_stage_out(0, r->dst_phy, r->dst_w * 4u, r->x, r->y, w, h) != 0)
        return -1;
    return 0;
}
