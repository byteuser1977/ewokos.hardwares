#include <bsp/bsp_g2d.h>
#include <bsp/bsp_gpu.h>
#include <g2dclient/g2dclient.h>
#include <g2d_arch.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>
#include <ewoksys/klog.h>
#include <ewoksys/proto.h>
#include <ewoksys/vdevice.h>
#include "gb10_pgl.h"
#include "gpu_dev.h"
#include "g2d_gpu.h"

/* DGX Spark 2D backend: the shared aarch64 NEON engine handles every op;
 * eligible full-width fills/1:1 copies are offloaded to the GPU Copy Engine
 * via /dev/gpu (bsp_gpu_*). */

static int g_gpu_ok;
static int g_ce_logged;

static void ce_mark(const char *op) {
    if (!g_ce_logged) {
        g_ce_logged = 1;
        klog("dgx g2d: GPU CE path active (%s)\n", op);
    }
}

static int gpu_ok(void) {
    struct stat st;
    if (g_gpu_ok)
        return 1;
    if (stat("/dev/gpu", &st) != 0)
        return 0;
    {
        char buf[8];
        if (bsp_gpu_get_info(buf, sizeof(buf)) == 0)
            g_gpu_ok = 1;
    }
    return g_gpu_ok;
}


/* ---------------- GPU 2D offload helpers (rect-scoped CE staging) -------- */
static int g2d_gpu_send(uint32_t cmd, const void* req, uint32_t sz) {
    proto_t in, out;
    int r;
    PF->init(&in);
    PF->add(&in, req, sz);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", cmd, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return r;
}

static int g2d_rect_clip(int32_t cw, int32_t ch,
        int32_t* x, int32_t* y, int32_t* w, int32_t* h) {
    if(*x < 0) { *w += *x; *x = 0; }
    if(*y < 0) { *h += *y; *y = 0; }
    if(*w <= 0 || *h <= 0 || *x >= cw || *y >= ch)
        return 0;
    if(*x + *w > cw) *w = cw - *x;
    if(*y + *h > ch) *h = ch - *y;
    return (*w > 0 && *h > 0);
}

static int g2d_blt_clip_i(int32_t src_w, int32_t src_h,
        int32_t* sx, int32_t* sy, int32_t* sw, int32_t* sh,
        int32_t dst_w, int32_t dst_h,
        int32_t* dx, int32_t* dy, int32_t* dw, int32_t* dh) {
    if(*sx < 0) {
        int32_t cut = (int32_t)((int64_t)(-*sx) * *dw / *sw);
        *dx += cut; *dw -= cut; *sw += *sx; *sx = 0;
    }
    if(*sy < 0) {
        int32_t cut = (int32_t)((int64_t)(-*sy) * *dh / *sh);
        *dy += cut; *dh -= cut; *sh += *sy; *sy = 0;
    }
    if(*sx + *sw > src_w) {
        int32_t over = *sx + *sw - src_w;
        int32_t cut = (int32_t)((int64_t)over * *dw / *sw);
        *dw -= cut; *sw -= over;
    }
    if(*sy + *sh > src_h) {
        int32_t over = *sy + *sh - src_h;
        int32_t cut = (int32_t)((int64_t)over * *dh / *sh);
        *dh -= cut; *sh -= over;
    }
    if(*sw <= 0 || *sh <= 0 || *dw <= 0 || *dh <= 0)
        return 0;
    if(*dx < 0) {
        int32_t cut = (int32_t)((int64_t)(-*dx) * *sw / *dw);
        *sx += cut; *sw -= cut; *dx += cut; *dw -= cut;
    }
    if(*dy < 0) {
        int32_t cut = (int32_t)((int64_t)(-*dy) * *sh / *dh);
        *sy += cut; *sh -= cut; *dy += cut; *dh -= cut;
    }
    if(*dx + *dw > dst_w) {
        int32_t over = *dx + *dw - dst_w;
        int32_t cut = (int32_t)((int64_t)over * *sw / *dw);
        *dw -= over; *sw -= cut;
    }
    if(*dy + *dh > dst_h) {
        int32_t over = *dy + *dh - dst_h;
        int32_t cut = (int32_t)((int64_t)over * *sh / *dh);
        *dh -= over; *sh -= cut;
    }
    return (*sw > 0 && *sh > 0 && *dw > 0 && *dh > 0);
}

static const int16_t bsp_g2d_sin_table[91] = {
	0, 286, 572, 857, 1143, 1428, 1713, 1997,
	2280, 2563, 2845, 3126, 3406, 3686, 3964, 4240,
	4516, 4790, 5063, 5334, 5604, 5872, 6138, 6402,
	6664, 6924, 7182, 7438, 7692, 7943, 8192, 8438,
	8682, 8923, 9162, 9397, 9630, 9860, 10087, 10311,
	10531, 10749, 10963, 11174, 11381, 11585, 11786, 11982,
	12176, 12365, 12551, 12733, 12911, 13085, 13255, 13421,
	13583, 13741, 13894, 14044, 14189, 14330, 14466, 14598,
	14726, 14849, 14968, 15082, 15191, 15296, 15396, 15491,
	15582, 15668, 15749, 15826, 15897, 15964, 16026, 16083,
	16135, 16182, 16225, 16262, 16294, 16322, 16344, 16362,
	16374, 16382, 16384
};
static int bsp_g2d_norm_deg(int32_t degree) {
    return ((degree % 360) + 360) % 360;
}
static int bsp_g2d_sin_fp(int32_t degree) {
    degree = bsp_g2d_norm_deg(degree);
    if(degree <= 90) return bsp_g2d_sin_table[degree];
    if(degree <= 180) return bsp_g2d_sin_table[180 - degree];
    if(degree <= 270) return -bsp_g2d_sin_table[degree - 180];
    return -bsp_g2d_sin_table[360 - degree];
}
static int bsp_g2d_cos_fp(int32_t degree) {
    return bsp_g2d_sin_fp(degree + 90);
}

int32_t bsp_g2d_init(void) {
    arch_g2d_init();
    (void)gpu_ok();
    return G2D_OK;
}

uint32_t bsp_g2d_clock_hz(void) { return 0; }
uint32_t bsp_g2d_version(void) {
    extern uint32_t bsp_g3d_version(void);
    return bsp_g3d_version();
}

int32_t bsp_g2d_cmd(int argc, char** argv, char* buf, uint32_t len) {
    if (argc > 0 && argv && argv[0] && strcmp(argv[0], "stat") == 0) {
        snprintf(buf, len, "g2d: %s", gpu_ok() ? "GPU-CE+NEON" : "NEON");
        return 0;
    }
    return -1;
}

int32_t bsp_g2d_fill(uint32_t* argb, ewokos_addr_t argb_phy, int32_t argb_w, int32_t argb_h,
            int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
    if (argb_phy && gpu_ok() && argb_w > 0 && h > 0 && x == 0 && w == argb_w &&
            y >= 0 && y + h <= argb_h) {
        uint64_t off = (uint64_t)(uint32_t)y * (uint32_t)argb_w * 4ULL;
        uint64_t bytes = (uint64_t)(uint32_t)h * (uint32_t)argb_w * 4ULL;
        if (bsp_gpu_fill_phys((uint64_t)argb_phy + off, color, bytes) == 0) {
            ce_mark("fill");
            return G2D_OK;
        }
    }
    return arch_g2d_fill(argb, argb_phy, argb_w, argb_h, x, y, w, h, color);
}

int32_t bsp_g2d_clean(uint32_t* argb, ewokos_addr_t argb_phy, int32_t argb_w, int32_t argb_h,
            int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
    if (argb_phy && gpu_ok() && argb_w > 0 && h > 0 && x == 0 && w == argb_w &&
            y >= 0 && y + h <= argb_h) {
        uint64_t off = (uint64_t)(uint32_t)y * (uint32_t)argb_w * 4ULL;
        uint64_t bytes = (uint64_t)(uint32_t)h * (uint32_t)argb_w * 4ULL;
        if (bsp_gpu_fill_phys((uint64_t)argb_phy + off, color, bytes) == 0) {
            ce_mark("clean");
            return G2D_OK;
        }
    }
    return arch_g2d_fill(argb, argb_phy, argb_w, argb_h, x, y, w, h, color);
}

int32_t bsp_g2d_fill_alpha(uint32_t* argb, ewokos_addr_t argb_phy, int32_t argb_w, int32_t argb_h,
            int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
    uint32_t a = (color >> 24) & 0xffu;
    if (a == 0)
        return G2D_OK;
    if (a == 0xffu)
        return bsp_g2d_fill(argb, argb_phy, argb_w, argb_h, x, y, w, h, color);
    if (argb_phy && gpu_ok() && argb_w > 0 && argb_h > 0) {
        int32_t cx = x, cy = y, cw = w, ch = h;
        if (!g2d_rect_clip(argb_w, argb_h, &cx, &cy, &cw, &ch))
            return G2D_OK;
        gpu_g2d_fill_alpha_req_t req;
        memset(&req, 0, sizeof(req));
        req.dst_phy = (uint64_t)argb_phy;
        req.dst_w = (uint32_t)argb_w; req.dst_h = (uint32_t)argb_h;
        req.x = cx; req.y = cy; req.w = cw; req.h = ch;
        req.color = color;
        if (g2d_gpu_send(GPU_DEV_CNTL_G2D_FILL_ALPHA, &req, sizeof(req)) == 0) {
            ce_mark("fill_alpha");
            return G2D_OK;
        }
    }
    return arch_g2d_fill_alpha(argb, argb_w, argb_h, x, y, w, h, color);
}

int32_t bsp_g2d_fill_triangle(uint32_t* argb, ewokos_addr_t argb_phy, int32_t argb_w, int32_t argb_h,
            int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t x3, int32_t y3, uint32_t color) {
    if (((color >> 24) & 0xffu) == 0)
        return G2D_OK;
    return arch_g2d_fill_triangle(argb, argb_phy, argb_w, argb_h, x1, y1, x2, y2, x3, y3,
            0, 0, 0, 0, color);
}

int32_t bsp_g2d_blt(uint32_t* argb_src, ewokos_addr_t src_phy, int32_t src_w, int32_t src_h,
            int32_t sx, int32_t sy, int32_t sw, int32_t sh,
            uint32_t* argb_dst, ewokos_addr_t dst_phy, int32_t dst_w, int32_t dst_h,
            int32_t dx, int32_t dy, int32_t dw, int32_t dh) {
    if (argb_src && argb_dst && src_phy && dst_phy && gpu_ok() &&
            src_w > 0 && src_h > 0 && dst_w > 0 && dst_h > 0 && sw > 0 && sh > 0) {
        int32_t csx = sx, csy = sy, csw = sw, csh = sh;
        int32_t cdx = dx, cdy = dy, cdw = dw, cdh = dh;
        if (!g2d_blt_clip_i(src_w, src_h, &csx, &csy, &csw, &csh,
                dst_w, dst_h, &cdx, &cdy, &cdw, &cdh))
            return G2D_OK;
        /* unscaled rect copy: one Copy-Engine DMA, no staging or kernel */
        if (csw == cdw && csh == cdh && argb_src != argb_dst) {
            uint64_t so = (uint64_t)(uint32_t)csy * (uint32_t)src_w * 4ULL +
                          (uint64_t)(uint32_t)csx * 4ULL;
            uint64_t doff = (uint64_t)(uint32_t)cdy * (uint32_t)dst_w * 4ULL +
                            (uint64_t)(uint32_t)cdx * 4ULL;
            if (bsp_gpu_copy_rect_phys((uint64_t)dst_phy + doff,
                    (uint32_t)dst_w * 4u, (uint64_t)src_phy + so,
                    (uint32_t)src_w * 4u, (uint32_t)csw * 4u, (uint32_t)csh) == 0) {
                ce_mark("blit");
                return G2D_OK;
            }
        }
        gpu_g2d_blit_req_t req;
        memset(&req, 0, sizeof(req));
        req.src_phy = (uint64_t)src_phy; req.dst_phy = (uint64_t)dst_phy;
        req.src_w = (uint32_t)src_w; req.src_h = (uint32_t)src_h;
        req.dst_w = (uint32_t)dst_w; req.dst_h = (uint32_t)dst_h;
        req.sx = csx; req.sy = csy; req.sw = csw; req.sh = csh;
        req.dx = cdx; req.dy = cdy; req.dw = cdw; req.dh = cdh;
        if (g2d_gpu_send(GPU_DEV_CNTL_G2D_BLIT, &req, sizeof(req)) == 0) {
            ce_mark("blit");
            return G2D_OK;
        }
    }
    return arch_g2d_blt(argb_src, src_phy, src_w, src_h, sx, sy, sw, sh,
            argb_dst, dst_phy, dst_w, dst_h, dx, dy, dw, dh);
}

int32_t bsp_g2d_blt_alpha(uint32_t* argb_src, ewokos_addr_t src_phy, int32_t src_w, int32_t src_h,
            int32_t sx, int32_t sy, int32_t sw, int32_t sh,
            uint32_t* argb_dst, ewokos_addr_t dst_phy, int32_t dst_w, int32_t dst_h,
            int32_t dx, int32_t dy, int32_t dw, int32_t dh, uint8_t alpha) {
    if (alpha == 0)
        return G2D_OK;
    if (argb_src && argb_dst && src_phy && dst_phy && gpu_ok() &&
            src_w > 0 && src_h > 0 && dst_w > 0 && dst_h > 0 && sw > 0 && sh > 0) {
        int32_t csx = sx, csy = sy, csw = sw, csh = sh;
        int32_t cdx = dx, cdy = dy, cdw = dw, cdh = dh;
        if (!g2d_blt_clip_i(src_w, src_h, &csx, &csy, &csw, &csh,
                dst_w, dst_h, &cdx, &cdy, &cdw, &cdh))
            return G2D_OK;
        gpu_g2d_blit_req_t req;
        memset(&req, 0, sizeof(req));
        req.src_phy = (uint64_t)src_phy; req.dst_phy = (uint64_t)dst_phy;
        req.src_w = (uint32_t)src_w; req.src_h = (uint32_t)src_h;
        req.dst_w = (uint32_t)dst_w; req.dst_h = (uint32_t)dst_h;
        req.sx = csx; req.sy = csy; req.sw = csw; req.sh = csh;
        req.dx = cdx; req.dy = cdy; req.dw = cdw; req.dh = cdh;
        req.alpha = alpha;
        if (g2d_gpu_send(GPU_DEV_CNTL_G2D_BLIT_ALPHA, &req, sizeof(req)) == 0) {
            ce_mark("blit_alpha");
            return G2D_OK;
        }
    }
    return arch_g2d_blt_alpha(argb_src, src_phy, src_w, src_h, sx, sy, sw, sh,
            argb_dst, dst_phy, dst_w, dst_h, dx, dy, dw, dh, alpha);
}

int32_t bsp_g2d_scale_to(uint32_t* argb_src, ewokos_addr_t src_phy, int32_t src_w, int32_t src_h,
            uint32_t* argb_dst, ewokos_addr_t dst_phy, int32_t dst_w, int32_t dst_h) {
    if (argb_src && argb_dst && src_phy && dst_phy && gpu_ok() &&
            src_w > 0 && src_h > 0 && src_w == dst_w && src_h == dst_h) {
        uint64_t bytes = (uint64_t)(uint32_t)src_w * (uint32_t)src_h * 4ULL;
        if (bsp_gpu_copy_phys((uint64_t)dst_phy, (uint64_t)src_phy, bytes) == 0) {
            ce_mark("scale");
            return G2D_OK;
        }
    }
    /* Scaled (different-size) 2D blits run on the GPU compute engine: the
     * CPU NEON scaler reads/writes NOCACHE shm surfaces and costs tens of ms
     * at desktop sizes.  Fall back to the CPU path if the daemon declines. */
    if (gpu_ok() && argb_src && argb_dst && src_phy && dst_phy &&
            src_w > 0 && src_h > 0 && dst_w > 0 && dst_h > 0 &&
            src_w <= 16384 && src_h <= 16384 && dst_w <= 16384 && dst_h <= 16384) {
        gpu_scale_req_t req;
        proto_t in, out;
        int r;
        memset(&req, 0, sizeof(req));
        req.src_phy = (uint64_t)src_phy;
        req.dst_phy = (uint64_t)dst_phy;
        req.src_w = (uint32_t)src_w; req.src_h = (uint32_t)src_h;
        req.dst_w = (uint32_t)dst_w; req.dst_h = (uint32_t)dst_h;
        PF->init(&in);
        PF->add(&in, &req, sizeof(req));
        PF->init(&out);
        r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_SCALE_TO, &in, &out);
        PF->clear(&in);
        PF->clear(&out);
        if (r == 0) {
            ce_mark("scale");
            return G2D_OK;
        }
    }
    return arch_g2d_scale_to(argb_src, src_phy, src_w, src_h, argb_dst, dst_phy, dst_w, dst_h);
}

int32_t bsp_g2d_rotated_size(int32_t src_w, int32_t src_h, int32_t degree,
            int32_t* dst_w, int32_t* dst_h) {
    return arch_g2d_rotated_size(src_w, src_h, degree, dst_w, dst_h);
}

int32_t bsp_g2d_rotate(uint32_t* argb_src, ewokos_addr_t src_phy, int32_t src_w, int32_t src_h,
            uint32_t* argb_dst, ewokos_addr_t dst_phy, int32_t dst_w, int32_t dst_h, int32_t degree) {
    if (argb_src && argb_dst && src_phy && dst_phy && gpu_ok() &&
            src_w > 0 && src_h > 0 && dst_w > 0 && dst_h > 0) {
        int deg = bsp_g2d_norm_deg(degree);
        int32_t bw = 0, bh = 0;
        arch_g2d_rotated_size(src_w, src_h, degree, &bw, &bh);
        if (bw > 0 && bh > 0 && dst_w >= bw && dst_h >= bh) {
            gpu_g2d_rotate_req_t req;
            memset(&req, 0, sizeof(req));
            req.src_phy = (uint64_t)src_phy; req.dst_phy = (uint64_t)dst_phy;
            req.src_w = (uint32_t)src_w; req.src_h = (uint32_t)src_h;
            req.dst_w = (uint32_t)dst_w; req.dst_h = (uint32_t)dst_h;
            req.degree = deg;
            if (deg == 0) {
                /* plain copy: let the CE/NEON path handle it */
            }
            else if (deg == 90 || deg == 270) {
                if (dst_w == src_h && dst_h == src_w &&
                    g2d_gpu_send(GPU_DEV_CNTL_G2D_ROTATE, &req, sizeof(req)) == 0) {
                    ce_mark("rotate");
                    return G2D_OK;
                }
            }
            else if (deg == 180) {
                if (dst_w == src_w && dst_h == src_h &&
                    g2d_gpu_send(GPU_DEV_CNTL_G2D_ROTATE, &req, sizeof(req)) == 0) {
                    ce_mark("rotate");
                    return G2D_OK;
                }
            }
            else {
                req.c = bsp_g2d_cos_fp(deg);
                req.s = bsp_g2d_sin_fp(deg);
                req.bw = bw; req.bh = bh;
                req.scx = (src_w - 1) << 13;
                req.scy = (src_h - 1) << 13;
                req.dcx = (bw - 1) << 13;
                req.dcy = (bh - 1) << 13;
                if (g2d_gpu_send(GPU_DEV_CNTL_G2D_ROTATE, &req, sizeof(req)) == 0) {
                    ce_mark("rotate");
                    return G2D_OK;
                }
            }
        }
    }
    return arch_g2d_rotate(argb_src, src_phy, src_w, src_h, argb_dst, dst_phy, dst_w, dst_h, degree);
}

int32_t bsp_g2d_blt_phy(uint32_t* argb_src, ewokos_addr_t src_phy, int32_t src_w, int32_t src_h,
            int32_t sx, int32_t sy, int32_t sw, int32_t sh,
            ewokos_addr_t dst_phy, uint32_t dst_size, int32_t dst_w, int32_t dst_h,
            uint32_t dst_pitch, int32_t dx, int32_t dy, int32_t dw, int32_t dh) {
    (void)argb_src;
    if (gpu_ok() && src_phy && dst_phy &&
            sw == dw && sh == dh && sx >= 0 && sy >= 0 && dx >= 0 && dy >= 0 &&
            sx + sw <= src_w && sy + sh <= src_h &&
            dx + dw <= dst_w && dy + dh <= dst_h &&
            dst_pitch >= (uint32_t)dst_w * 4u &&
            (uint64_t)(uint32_t)dst_h * dst_pitch <= dst_size) {
        uint64_t so = (uint64_t)(uint32_t)sy * (uint32_t)src_w * 4ULL +
                      (uint64_t)(uint32_t)sx * 4ULL;
        uint64_t doff = (uint64_t)(uint32_t)dy * dst_pitch + (uint64_t)(uint32_t)dx * 4ULL;
        if (bsp_gpu_copy_rect_phys((uint64_t)dst_phy + doff, dst_pitch,
                (uint64_t)src_phy + so, (uint32_t)src_w * 4u,
                (uint32_t)sw * 4u, (uint32_t)sh) == 0) {
            ce_mark("blit");
            return G2D_OK;
        }
    }
    return G2D_ERR_NOT_SUPPORTED;
}

int32_t bsp_g2d_rotate_phy(uint32_t* argb_src, ewokos_addr_t src_phy, int32_t src_w, int32_t src_h,
        int32_t sx, int32_t sy, int32_t sw, int32_t sh,
        ewokos_addr_t dst_phy, uint32_t dst_size, int32_t dst_w, int32_t dst_h,
        uint32_t dst_pitch, int32_t dx, int32_t dy, int32_t degree) {
    (void)argb_src; (void)src_phy; (void)src_w; (void)src_h; (void)sx; (void)sy;
    (void)sw; (void)sh; (void)dst_phy; (void)dst_size; (void)dst_w; (void)dst_h;
    (void)dst_pitch; (void)dx; (void)dy; (void)degree;
    return G2D_ERR_NOT_SUPPORTED;
}

/* Decompose radius N > 4 into r1..r4 stages (N^2 = sum ri^2, greedy
 * {16,9,4,1}); r6 -> {4,4,2}, matching g2dtest's composed r6 reference. */
static int g2d_gauss_decompose(int radius, int* stages) {
    static const struct { int sq; int r; } cand[4] = {
        { 16, 4 }, { 9, 3 }, { 4, 2 }, { 1, 1 }
    };
    int rem = radius * radius;
    int n = 0;
    for (int i = 0; i < 4; i++) {
        while (rem >= cand[i].sq) {
            stages[n++] = cand[i].r;
            rem -= cand[i].sq;
        }
    }
    return n;
}

static int g2d_gpu_gauss_stage(uint32_t* argb, ewokos_addr_t argb_phy,
            int32_t argb_w, int32_t argb_h,
            int32_t rect_x, int32_t rect_y, int32_t rect_w, int32_t rect_h,
            int32_t radius) {
    if (argb == NULL || argb_phy == 0 || !gpu_ok() ||
            radius < 1 || radius > 4 || argb_w <= 0 || argb_h <= 0)
        return 0;
    int32_t cx = rect_x, cy = rect_y, cw = rect_w, ch = rect_h;
    if (!g2d_rect_clip(argb_w, argb_h, &cx, &cy, &cw, &ch))
        return 1; /* clipped empty: nothing to do, success */
    gpu_g2d_gauss_req_t req;
    memset(&req, 0, sizeof(req));
    req.dst_phy = (uint64_t)argb_phy;
    req.dst_w = (uint32_t)argb_w; req.dst_h = (uint32_t)argb_h;
    req.x = cx; req.y = cy; req.w = cw; req.h = ch;
    req.radius = radius;
    if (g2d_gpu_send(GPU_DEV_CNTL_G2D_GAUSS, &req, sizeof(req)) == 0) {
        ce_mark("gauss");
        return 1;
    }
    return 0;
}

int32_t bsp_g2d_gaussian_blur(uint32_t* argb, ewokos_addr_t argb_phy, uint32_t* tmp, ewokos_addr_t tmp_phy,
            int32_t argb_w, int32_t argb_h, int32_t rect_x, int32_t rect_y,
            int32_t rect_w, int32_t rect_h, int32_t radius) {
    (void)tmp; (void)tmp_phy;
    if (radius > 4 && radius <= 64) {
        int stages[264];
        int ns = g2d_gauss_decompose(radius, stages);
        for (int si = 0; si < ns; si++) {
            if (!g2d_gpu_gauss_stage(argb, argb_phy, argb_w, argb_h,
                    rect_x, rect_y, rect_w, rect_h, stages[si]))
                arch_g2d_gaussian(argb, argb_phy, argb_w, argb_h,
                        rect_x, rect_y, rect_w, rect_h, stages[si]);
        }
        return 0;
    }
    if (g2d_gpu_gauss_stage(argb, argb_phy, argb_w, argb_h,
            rect_x, rect_y, rect_w, rect_h, radius))
        return 0;
    return arch_g2d_gaussian(argb, argb_phy, argb_w, argb_h, rect_x, rect_y, rect_w, rect_h, radius);
}
