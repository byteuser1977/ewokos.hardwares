#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <ewoksys/klog.h>
#include <ewoksys/kernel_tic.h>
#include <bsp/bsp_gpu.h>
#include <sys/stat.h>
#include "fsbench_cubins.h"

#define ARG_BUF(id, off) (0x8000000000000000ULL | ((uint64_t)(uint32_t)(id) << 32) | (uint32_t)(off))

int main(int argc, char **argv) {
    int W = 1024, H = 768, frames = 8;
    int bfb, bunif, btex, i, v, s;
    uint64_t pa;
    unsigned char *dma;
    struct stat st;
    static const uint32_t blocks[][2] = { { 0, 0 } };
    (void)argc; (void)argv;
    klog("fsbench: start\n");
    for (i = 0; i < 400; i++) {
        if (stat("/dev/gpu", &st) == 0 && bsp_gpu_get_info((char[8]){0}, 8) == 0)
            break;
        usleep(100000);
    }
    klog("fsbench: gpu ready i=%d\n", i);
    bfb = bunif = btex = -1;
    for (s = 0; s < 100; s++) {
        bfb = bsp_gpu_mem_alloc((uint64_t)W * H * 4);
        bunif = bsp_gpu_mem_alloc(4096);
        btex = bsp_gpu_mem_alloc(256);
        if (bfb >= 0 && bunif >= 0 && btex >= 0)
            break;
        if (bfb >= 0) bsp_gpu_mem_free(bfb);
        if (bunif >= 0) bsp_gpu_mem_free(bunif);
        if (btex >= 0) bsp_gpu_mem_free(btex);
        bfb = bunif = btex = -1;
        usleep(100000);
    }
    dma = (unsigned char *)bsp_gpu_dma_alloc(4096, &pa);
    klog("fsbench: bufs %d %d %d dma=%d\n", bfb, bunif, btex, dma != 0);
    if (bfb < 0 || bunif < 0 || btex < 0 || !dma) {
        klog("fsbench: alloc failed %d %d %d %d\n", bfb, bunif, btex, dma != 0);
        return 1;
    }
    memset(dma, 0, 4096);
    {
        uint32_t *u = (uint32_t *)dma;
        float res[3] = { (float)W, (float)H, 1.0f };
        u[0] = (uint32_t)W;           /* pglc_cs_stride */
        memcpy(&u[1], res, 12);       /* iResolution */
        u[4] = 0;                     /* iTime */
    }
    bsp_gpu_mem_upload(bunif, 0, pa, 4096);
    memset(dma, 0, 4096);
    bsp_gpu_mem_upload(btex, 0, pa, 256);
    for (v = 0; v < (int)(sizeof(fbc_tab) / sizeof(fbc_tab[0])); v++) {
        int prog = bsp_gpu_prog_load(fbc_tab[v].data, fbc_tab[v].size);
        int k = prog >= 0 ? bsp_gpu_kernel_find(prog, "pgl_cs") : -1;
        klog("fsbench: load %s prog=%d k=%d\n", fbc_tab[v].name, prog, k);
        if (prog < 0 || k < 0) {
            klog("fsbench: %s load failed prog=%d k=%d\n", fbc_tab[v].name, prog, k);
            continue;
        }
        for (s = 0; s < 1; s++) {
            uint32_t bx = fbc_tab[v].bx, by = fbc_tab[v].by;
            (void)blocks;
            uint32_t grid[3] = { (W + bx - 1) / bx, (H + by - 1) / by, 1 };
            uint32_t block[3] = { bx, by, 1 };
            uint64_t args[3];
            uint64_t t0 = 0, t1 = 0;
            int j, rc = 0;
            args[0] = ARG_BUF(bfb, 0);
            args[1] = ARG_BUF(bunif, 0);
            args[2] = ARG_BUF(btex, 0);
            for (j = 0; j < 2; j++)
                bsp_gpu_compute(prog, k, grid, block, 3, args);
            kernel_tic_nsec(&t0);
            for (j = 0; j < frames; j++)
                rc = bsp_gpu_compute(prog, k, grid, block, 3, args);
            kernel_tic_nsec(&t1);
            {
                uint64_t us = (t1 - t0) / 1000ULL / (uint64_t)frames;
                klog("fsbench: %-16s b=%2ux%-2u grid=%ux%-2u rc=%d %lluus (%llu MP/s)\n",
                        fbc_tab[v].name, bx, by, grid[0], grid[1], rc,
                        (unsigned long long)us,
                        (unsigned long long)((uint64_t)W * H / (us ? us : 1)));
            }
        }
        bsp_gpu_prog_free(prog);
    }
    bsp_gpu_dma_free(dma);
    return 0;
}
