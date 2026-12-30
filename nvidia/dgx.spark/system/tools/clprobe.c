#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <bsp/bsp_cl.h>
#include <bsp/bsp_gpu.h>
#include "gb10_pgl.h"
#include <ewoksys/klog.h>
#include <dgx_diag.h>

#define CL_N 1024
#define CL_LSZ 256

int main(void) {
    float* sx;
    float* sy;
    uint64_t sx_pa = 0, sy_pa = 0;
    gb10_prog_blob_t b;
    bsp_cl_dispatch_t d;
    uint32_t bytes = CL_N * sizeof(float);
    int h = -1, r = -1, tries, match = 0, i;

    sx = (float*)bsp_gpu_dma_alloc(bytes, &sx_pa);
    sy = (float*)bsp_gpu_dma_alloc(bytes, &sy_pa);
    if (sx == NULL || sy == NULL) {
        dgx_out("clprobe: dma alloc failed\n");
        if (sx) bsp_gpu_dma_free(sx);
        if (sy) bsp_gpu_dma_free(sy);
        return 1;
    }
    for (i = 0; i < CL_N; i++) {
        sx[i] = (float)(i % 100) * 0.01f;
        sy[i] = (float)(CL_N - i) * 0.25f;
    }
    __sync_synchronize();

    memset(&b, 0, sizeof(b));
    b.magic = GB10_PGL_PROG_MAGIC;
    b.version = GB10_PGL_PROG_VERSION;
    b.geom_kind = 0;
    b.raster_kernel = 0x103u; /* vksaxpy */
    b.raster_unif_dwords = 0;
    b.raster_local[0] = CL_LSZ;
    b.raster_local[1] = 1;
    b.raster_local[2] = 1;

    for (tries = 0; tries < 200; tries++) {
        h = bsp_cl_program(&b, sizeof(b));
        if (h >= 0)
            break;
        usleep(100000);
    }
    if (h < 0) {
        dgx_out("clprobe: program failed h=%d tries=%d\n", h, tries);
        bsp_gpu_dma_free(sx);
        bsp_gpu_dma_free(sy);
        return 1;
    }

    memset(&d, 0, sizeof(d));
    d.wg_count[0] = (CL_N / 4) / CL_LSZ;
    d.wg_count[1] = 1;
    d.wg_count[2] = 1;
    d.wg_size = CL_LSZ;
    d.num_args = 2;
    d.arg_phy[0] = (ewokos_addr_t)sx_pa;
    d.arg_size[0] = bytes;
    d.arg_phy[1] = (ewokos_addr_t)sy_pa;
    d.arg_size[1] = bytes;
    r = bsp_cl_dispatch(h, &d);
    if (r == 0) {
        for (i = 0; i < CL_N; i++) {
            float want = 2.5f * sx[i] + ((float)(CL_N - i) * 0.25f);
            float diff = sy[i] - want;
            if (diff < 0.0f) diff = -diff;
            if (diff < 0.01f)
                match++;
        }
    }
    bsp_cl_program_free(h);
    bsp_gpu_dma_free(sx);
    bsp_gpu_dma_free(sy);
    dgx_out("clprobe: prog=%d dispatch=%d match=%d/%d ok=%d\n",
            h, r, match, CL_N, h >= 0 && r == 0 && match == CL_N);
    return (h >= 0 && r == 0 && match == CL_N) ? 0 : 1;
}
