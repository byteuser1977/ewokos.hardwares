#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>
#include <bsp/bsp_gpu.h>
#include <bsp/bsp_g3d.h>
#include "gb10_pgl.h"
#include <unistd.h>

#ifndef G2D_PGL_FMT_RGBA8
#define G2D_PGL_FMT_RGBA8 27u
#define G2D_PGL_MODE_TRIANGLES 4u
#endif

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    const int w = 64, h = 64;
    uint64_t fb_pa = 0, z_pa = 0, pos_pa = 0, col_pa = 0;
    void* fb = bsp_gpu_dma_alloc(w * h * 4, &fb_pa);
    void* z = bsp_gpu_dma_alloc(w * h * 4, &z_pa);
    void* pos = bsp_gpu_dma_alloc(4096, &pos_pa);
    void* col = bsp_gpu_dma_alloc(4096, &col_pa);
    gb10_prog_blob_t b;
    int prog, r, rc;
    uint32_t unif[28];
    uint32_t* fbp;
    uint32_t* pp;
    uint32_t* cp;
    uint32_t match = 0, i;
    {
        int tries;
        for (tries = 0; tries < 400 && bsp_g3d_version() == 0; tries++)
            usleep(100000);
        klog("pgltest: version=%u tries=%d\n", (unsigned)bsp_g3d_version(), tries);
    }
    if (!fb || !z || !pos || !col) {
        klog("pgltest: dma alloc failed\n");
        return 1;
    }
    fbp = (uint32_t*)fb;
    pp = (uint32_t*)pos;
    cp = (uint32_t*)col;
    for (i = 0; i < (uint32_t)(w * h); i++)
        fbp[i] = 0xdeadbeefu;
    /* clear path */
    r = bsp_g3d_clear((uint32_t*)fb, (ewokos_addr_t)fb_pa, w, h, w * 4,
            G2D_PGL_FMT_RGBA8, 0x80123456u, 1);
    for (i = 0; i < (uint32_t)(w * h); i++)
        if (fbp[i] == 0x80123456u) match++;
    klog("pgltest: clear ret=%d match=%u/%u px0=0x%x\n", r, match, w * h, fbp[0]);

    /* program: gouraud color fixed geometry pair */
    memset(&b, 0, sizeof(b));
    b.magic = GB10_PGL_PROG_MAGIC;
    b.version = GB10_PGL_PROG_VERSION;
    b.geom_kind = GB10_PGL_KIND_GOURAUD;
    b.raster_kernel = GB10_PGL_K_RASTER;
    b.xform_kernel = GB10_PGL_K_XFORM_COLOR;
    b.raster_unif_dwords = 8;
    b.xform_unif_dwords = 20;
    b.xform_local[0] = 8; b.xform_local[1] = 8; b.xform_local[2] = 1;
    b.raster_local[0] = 16; b.raster_local[1] = 16; b.raster_local[2] = 1;
    prog = bsp_g3d_program(&b, sizeof(b));
    klog("pgltest: program handle=%d\n", prog);

    memset(unif, 0, sizeof(unif));
    unif[0] = 0x3f800000u; unif[5] = 0x3f800000u;   /* identity MVP */
    unif[10] = 0x3f800000u; unif[15] = 0x3f800000u;
    unif[16] = 0x42800000u; unif[17] = 0x42800000u; /* viewport 64x64 */
    unif[18] = 3; unif[19] = 0;                     /* uVertCount, uColAlpha=0 */
    unif[20] = 0x42800000u; unif[21] = 0x42800000u; /* raster viewport */
    unif[22] = 64; unif[23] = 0; unif[24] = 1;      /* fb stride, tri first/count */
    unif[25] = 0; unif[26] = 1; unif[27] = 0;       /* blend, depth write, cull */

    /* NDC triangle: (-0.5,-0.5,0) (0.5,-0.5,0) (0,0.5,0); all white */
    pp[0] = 0xbf000000u; pp[1] = 0xbf000000u; pp[2] = 0;
    pp[3] = 0x3f000000u; pp[4] = 0xbf000000u; pp[5] = 0;
    pp[6] = 0;           pp[7] = 0x3f000000u; pp[8] = 0;
    for (i = 0; i < 9; i++)
        cp[i] = 0x3f800000u;
    for (i = 0; i < (uint32_t)(w * h); i++)
        fbp[i] = 0xdeadbeefu;
    __asm__ volatile("dsb sy" ::: "memory");
    rc = bsp_g3d_draw((ewokos_addr_t)fb_pa, w, h, w * 4, G2D_PGL_FMT_RGBA8,
            G2D_PGL_MODE_TRIANGLES, 3,
            (ewokos_addr_t)pos_pa, (ewokos_addr_t)col_pa, 0, 0, 1,
            1, 1, 0, 0,
            (ewokos_addr_t)z_pa, w * 4, 1,
            0x00000000u, 1.0f, NULL, NULL,
            prog, unif, 28, NULL);
    klog("pgltest: draw ret=%d center=0x%x corner=0x%x left=0x%x\n",
            rc, fbp[32 * w + 32], fbp[0], fbp[32 * w + 4]);
    if (prog >= 0)
        bsp_g3d_program_free(prog);
    bsp_gpu_dma_free(fb);
    bsp_gpu_dma_free(z);
    bsp_gpu_dma_free(pos);
    bsp_gpu_dma_free(col);
    return 0;
}
