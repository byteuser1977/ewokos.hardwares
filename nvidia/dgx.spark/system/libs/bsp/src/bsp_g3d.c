/*
 * bsp_g3d.c - DGX Spark (GB10) portablegl 3D offload proxy.
 *
 * The GPU work runs in the /dev/gpu daemon (gpuinit holds the GSP-RM state);
 * this layer marshals the g2dd draw requests over dev_cntl to the daemon's
 * pgl tile rasterizer (gb10_pgl_*).  Compiled program blobs are the backend's
 * gb10_prog_blob_t wire format from libs/gb10pglc.
 */
#include <bsp/bsp_g3d.h>
#include <g2dclient/g2dclient.h>
#include "gb10_pgl.h"
#include "gpu_dev.h"
#include <ewoksys/proto.h>
#include <ewoksys/vdevice.h>
#include <string.h>
#include <ewoksys/klog.h>

static uint32_t g_ver;

uint32_t bsp_g3d_version(void) {
    if (g_ver == 0) {
        proto_t in, out;
        int r;
        PF->init(&in);
        PF->init(&out);
        r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_PGL_VERSION, &in, &out);
        if (r == 0)
            g_ver = (uint32_t)proto_read_int(&out);
        PF->clear(&in);
        PF->clear(&out);
    }
    return g_ver;
}

int32_t bsp_g3d_init(void) {
    (void)bsp_g3d_version();
    return 0;
}

static int32_t pgl_rc(int r) {
    if (r == 0)
        return G2D_OK;
    if (r == GB10_PGL_E_DECLINED)
        return G2D_ERR_FAILED;
    if (r == GB10_PGL_E_UNSUPPORTED)
        return G2D_ERR_NOT_SUPPORTED;
    return G2D_ERR_TIMEOUT;
}

int32_t bsp_g3d_clear(uint32_t* fb, ewokos_addr_t fb_phy, int32_t w, int32_t h,
        uint32_t stride, uint32_t fmt, uint32_t color, int32_t rb_swap) {
    gpu_pgl_clear_req_t req;
    proto_t in, out;
    int r;
    (void)fb;
    if (bsp_g3d_version() == 0 || fmt != G2D_PGL_FMT_RGBA8)
        return G2D_ERR_NOT_SUPPORTED;
    if (fb_phy == 0 || w <= 0 || h <= 0 || (uint32_t)w * 4u != stride)
        return G2D_ERR_FAILED;
    memset(&req, 0, sizeof(req));
    req.fb_phy = (uint64_t)fb_phy;
    req.w = (uint32_t)w;
    req.h = (uint32_t)h;
    req.stride = stride;
    req.fmt = fmt;
    req.color = color;
    req.rb_swap = rb_swap;
    PF->init(&in);
    PF->add(&in, &req, sizeof(req));
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_PGL_CLEAR, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return pgl_rc(r);
}

int32_t bsp_g3d_draw(ewokos_addr_t fb_phy, int32_t w, int32_t h, uint32_t stride,
        uint32_t fmt, uint32_t mode, uint32_t nverts,
        ewokos_addr_t pos_phy, ewokos_addr_t col_phy, uint32_t fs_id,
        uint32_t color, int32_t rb_swap,
        uint32_t depth_func, int32_t depth_mask,
        int32_t blend_en, int32_t cull_en,
        ewokos_addr_t z_phy, uint32_t z_stride, uint8_t first_frame,
        uint32_t clear_rgba, float clear_z, const void* ext, const void* tex,
        int32_t prog_handle, const void* unif, uint32_t num_uniforms,
        const void* ctex) {
    gpu_pgl_draw_req_t req;
    proto_t in, out;
    int r;
    (void)fs_id; (void)color; (void)rb_swap; (void)ext; (void)tex;
    (void)clear_z;
    if (bsp_g3d_version() == 0 || fmt != G2D_PGL_FMT_RGBA8 ||
        prog_handle < 0 || mode != G2D_PGL_MODE_TRIANGLES)
        return G2D_ERR_NOT_SUPPORTED;
    if (fb_phy == 0 || w <= 0 || h <= 0 || nverts == 0)
        return G2D_ERR_FAILED;
    if (num_uniforms > GPU_PGL_MAX_UNIF)
        return G2D_ERR_FAILED;
    memset(&req, 0, sizeof(req));
    req.handle = (uint32_t)prog_handle;
    req.w = (uint32_t)w;
    req.h = (uint32_t)h;
    req.stride = stride;
    req.fmt = fmt;
    req.mode = mode;
    req.nverts = nverts;
    req.fs_id = fs_id;
    req.color = color;
    req.rb_swap = rb_swap;
    req.depth_func = (int32_t)depth_func;
    req.depth_mask = depth_mask;
    req.blend_en = blend_en;
    req.cull_en = cull_en;
    req.fb_phy = (uint64_t)fb_phy;
    req.pos_phy = (uint64_t)pos_phy;
    req.col_phy = (uint64_t)col_phy;
    req.z_phy = (uint64_t)z_phy;
    req.z_stride = z_stride;
    req.first_frame = first_frame;
    req.clear_rgba = clear_rgba;
    req.num_uniforms = num_uniforms;
    if (unif != NULL && num_uniforms > 0)
        memcpy(req.unif, unif, num_uniforms * 4u);
    if (ctex != NULL) {
        const g2d_pgl_ctex_t* c = (const g2d_pgl_ctex_t*)ctex;
        uint32_t u;
        for (u = 0; u < GPU_PGL_MAX_TEX && u < G2D_PGL_MAX_TEX_UNITS; u++) {
            uint32_t lin;
            if (!c->ctex_phy[u] || c->ctex_w[u] == 0 || c->ctex_h[u] == 0)
                continue;
            req.ctex_phy[u] = (uint64_t)c->ctex_phy[u];
            req.ctex_w[u] = c->ctex_w[u];
            req.ctex_h[u] = c->ctex_h[u];
            req.ctex_stride[u] = c->ctex_stride[u] ? c->ctex_stride[u]
                                                   : c->ctex_w[u] * 4u;
            lin = (G2D_PGL_CTEX_FILTER_OF(c->ctex_ub_pad[u]) ==
                   G2D_PGL_CTEX_FILTER_LINEAR) ? 1u : 0u;
            if (c->ctex_levels[u] &&
                (c->ctex_sampler[u] & G2D_PGL_CTEX_SAMPLER_MAG_LINEAR))
                lin = 1u;
            req.ctex_flags[u] = lin;
        }
    }
    PF->init(&in);
    PF->add(&in, &req, sizeof(req));
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_PGL_DRAW, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return pgl_rc(r);
}

int32_t bsp_g3d_program(const void* blob, uint32_t size) {
    proto_t in, out;
    int r;
    if (bsp_g3d_version() == 0 || blob == NULL || size == 0)
        return G2D_ERR_NOT_SUPPORTED;
    PF->init(&in);
    PF->add(&in, blob, size);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_PGL_PROGRAM, &in, &out);
    if (r == 0) {
        int32_t h = proto_read_int(&out);
        PF->clear(&in);
        PF->clear(&out);
        return h;
    }
    PF->clear(&in);
    PF->clear(&out);
    return pgl_rc(r);
}

int32_t bsp_g3d_program_free(int32_t handle) {
    proto_t in, out;
    int r;
    if (bsp_g3d_version() == 0 || handle < 0)
        return G2D_ERR_NOT_SUPPORTED;
    PF->init(&in);
    PF->addi64(&in, (int64_t)handle);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_PGL_PROGRAM_FREE, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return pgl_rc(r);
}
