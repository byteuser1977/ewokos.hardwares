#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <ewoksys/klog.h>
#include <ewoksys/kernel_tic.h>
#include <bsp/bsp_gpu.h>
#include <bsp/bsp_g2d.h>
#include <ewoksys/proto.h>
#include <ewoksys/vdevice.h>
#include "g2d_gpu.h"
#include <sys/stat.h>
#include "gb10_pgl_probe_cubin.h"
#include "gb10_pgl_g2d_cubin.h"

#define ARG_BUF(id, off) (0x8000000000000000ULL | ((uint64_t)(uint32_t)(id) << 32) | (uint32_t)(off))

static uint64_t now_ns(void) { uint64_t t = 0; kernel_tic_nsec(&t); return t; }

static int g2d_raw_send(uint32_t cmd, const void *req, uint32_t sz)
{
    proto_t in, out;
    int r;
    PF->init(&in);
    PF->add(&in, req, (int)sz);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", cmd, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return r;
}

int main(int argc, char **argv)
{
    int W = 1920, H = 1080, naux = argc > 1 ? atoi(argv[1]) : 0;
    uint32_t n = (uint32_t)W * (uint32_t)H;
    int prog, prog2, k_copy, k_fa, k_spin, k_gfa;
    int bs, bd, bsa = -1, bda = -1;
    uint64_t pa_s = 0, pa_d = 0, t0, t1;
    struct stat st;
    (void)naux;
    for (int i = 0; i < 400; i++) {
        if (stat("/dev/gpu", &st) == 0 && bsp_gpu_get_info((char[8]){0}, 8) == 0)
            break;
        usleep(100000);
    }
    prog = bsp_gpu_prog_load(gb10_pgl_probe_cubin, sizeof(gb10_pgl_probe_cubin));
    prog2 = bsp_gpu_prog_load(gb10_pgl_g2d_cubin, sizeof(gb10_pgl_g2d_cubin));
    k_copy = prog >= 0 ? bsp_gpu_kernel_find(prog, "probe_copy") : -1;
    k_fa = prog >= 0 ? bsp_gpu_kernel_find(prog, "probe_fill_alpha") : -1;
    k_spin = prog >= 0 ? bsp_gpu_kernel_find(prog, "probe_spin") : -1;
    k_gfa = prog2 >= 0 ? bsp_gpu_kernel_find(prog2, "g2d_fill_alpha") : -1;
    printf("gpudiag: prog=%d/%d k=%d/%d/%d/%d\n", prog, prog2, k_copy, k_fa, k_spin, k_gfa);
    if (prog2 >= 0) {
        static const char *names[] = { "g2d_fill_alpha", "g2d_blit", "g2d_blit_alpha",
            "g2d_rot90", "g2d_rot180", "g2d_rot270", "g2d_rotate_any",
            "g2d_gauss_h", "g2d_gauss_v" };
        for (unsigned i = 0; i < sizeof(names)/sizeof(names[0]); i++)
            printf("gpudiag: find %s=%d\n", names[i], bsp_gpu_kernel_find(prog2, names[i]));
    }
    bs = bsp_gpu_mem_alloc((uint64_t)n * 4u);
    bd = bsp_gpu_mem_alloc((uint64_t)n * 4u);
    bsa = bsp_gpu_mem_alloc(64 * 1024);
    bda = bsp_gpu_mem_alloc(64 * 1024);
    printf("gpudiag: bufs bs=%d bd=%d bsa=%d bda=%d\n", bs, bd, bsa, bda);
    if (prog < 0 || prog2 < 0 || k_copy < 0 || k_fa < 0 || k_spin < 0 ||
            k_gfa < 0 || bs < 0 || bd < 0 || bsa < 0 || bda < 0)
        return 1;

    {
        volatile uint32_t *dma = (volatile uint32_t *)bsp_gpu_dma_alloc((uint32_t)n * 4u, &pa_d);
        volatile uint32_t *dms = (volatile uint32_t *)bsp_gpu_dma_alloc((uint32_t)n * 4u, &pa_s);
        if (dma && dms) {
            for (uint32_t i = 0; i < n; i++) { dms[i] = i; dma[i] = 0; }
            t0 = now_ns();
            for (int r = 0; r < 10; r++) bsp_gpu_mem_upload(bs, 0, pa_s, n * 4u);
            t1 = now_ns();
            printf("gpudiag: upload 8MB x10 avg=%llu us bw=%llu MB/s\n",
                    (unsigned long long)((t1 - t0) / 10000ULL),
                    (unsigned long long)((uint64_t)n * 4ULL * 1000ULL / ((t1 - t0) / 10ULL ? (t1 - t0) / 10ULL : 1ULL) * 1000ULL / 1048576ULL));
            t0 = now_ns();
            for (int r = 0; r < 10; r++) bsp_gpu_mem_download(bd, 0, pa_d, n * 4u);
            t1 = now_ns();
            printf("gpudiag: download 8MB x10 avg=%llu us\n",
                    (unsigned long long)((t1 - t0) / 10000ULL));

            uint64_t args[4];
            uint32_t gr[3] = { (n + 255u) / 256u, 1, 1 }, bl[3] = { 256, 1, 1 };
            args[0] = ARG_BUF(bd, 0); args[1] = ARG_BUF(bs, 0); args[2] = n; args[3] = 0;
            bsp_gpu_compute(prog, k_copy, gr, bl, 3, args);
            t0 = now_ns();
            for (int r = 0; r < 20; r++) bsp_gpu_compute(prog, k_copy, gr, bl, 3, args);
            t1 = now_ns();
            printf("gpudiag: probe_copy flat grid=%ux%u avg=%llu us (%llu MP/s)\n",
                    gr[0], gr[1], (unsigned long long)((t1 - t0) / 20000ULL),
                    (unsigned long long)((uint64_t)n / ((t1 - t0) / 20000ULL ? (t1 - t0) / 20000ULL : 1ULL)));

            args[0] = ARG_BUF(bd, 0); args[1] = n; args[2] = 0x80206040u; args[3] = 0;
            bsp_gpu_compute(prog, k_fa, gr, bl, 3, args);
            t0 = now_ns();
            for (int r = 0; r < 10; r++) bsp_gpu_compute(prog, k_fa, gr, bl, 3, args);
            t1 = now_ns();
            printf("gpudiag: probe_fill_alpha flat grid=%ux%u avg=%llu us (%llu MP/s)\n",
                    gr[0], gr[1], (unsigned long long)((t1 - t0) / 10000ULL),
                    (unsigned long long)((uint64_t)n / ((t1 - t0) / 10000ULL ? (t1 - t0) / 10000ULL : 1ULL)));

            uint64_t gargs[4];
            uint32_t ggr[3] = { (uint32_t)(W + 255) / 256u, 48, 1 };
            gargs[0] = ARG_BUF(bd, 0); gargs[1] = W; gargs[2] = H; gargs[3] = 0x80206040u;
            bsp_gpu_compute(prog2, k_gfa, ggr, bl, 4, gargs);
            t0 = now_ns();
            for (int r = 0; r < 10; r++) bsp_gpu_compute(prog2, k_gfa, ggr, bl, 4, gargs);
            t1 = now_ns();
            printf("gpudiag: g2d_fill_alpha rowloop grid=%ux%u avg=%llu us (%llu MP/s)\n",
                    ggr[0], ggr[1], (unsigned long long)((t1 - t0) / 10000ULL),
                    (unsigned long long)((uint64_t)n / ((t1 - t0) / 10000ULL ? (t1 - t0) / 10000ULL : 1ULL)));
        }
        if (dma) bsp_gpu_dma_free((void *)dma);
        if (dms) bsp_gpu_dma_free((void *)dms);
    }

    {
        static const uint32_t kss[] = { 64u*1024u, 256u*1024u, 1024u*1024u,
                                        4u*1024u*1024u, 8u*1024u*1024u, 16u*1024u*1024u };
        int big = bsp_gpu_mem_alloc(16u * 1024u * 1024u);
        uint64_t bpa = 0;
        uint8_t *bdma = (uint8_t *)bsp_gpu_dma_alloc(16u * 1024u * 1024u, &bpa);
        if (big >= 0 && bdma) {
            for (unsigned i = 0; i < sizeof(kss)/sizeof(kss[0]); i++) {
                uint32_t sz = kss[i];
                int reps = 20;
                t0 = now_ns();
                for (int r = 0; r < reps; r++) bsp_gpu_mem_upload(big, 0, bpa, sz);
                t1 = now_ns();
                uint64_t up = (t1 - t0) / 1000ULL / reps;
                t0 = now_ns();
                for (int r = 0; r < reps; r++) bsp_gpu_mem_download(big, 0, bpa, sz);
                t1 = now_ns();
                uint64_t dn = (t1 - t0) / 1000ULL / reps;
                printf("gpudiag: ce size=%uK up=%llu us down=%llu us upGBs=%llu downGBs=%llu\n",
                        sz / 1024u, (unsigned long long)up, (unsigned long long)dn,
                        (unsigned long long)((uint64_t)sz * 1000000ULL / ((up ? up : 1ULL) * 1000ULL)),
                        (unsigned long long)((uint64_t)sz * 1000000ULL / ((dn ? dn : 1ULL) * 1000ULL)));
            }
        }
        if (big >= 0 && bdma) {
            uint64_t b2 = 0;
            uint8_t *dma2 = (uint8_t *)bsp_gpu_dma_alloc(16u * 1024u * 1024u, &b2);
            if (dma2) {
                /* copy_rect 1920x1080 RGBA between two DMA buffers, 10 reps */
                t0 = now_ns();
                for (int r = 0; r < 10; r++)
                    bsp_gpu_copy_rect_phys(b2, W * 4u, bpa, W * 4u, W * 4u, H);
                t1 = now_ns();
                printf("gpudiag: ce rect 1920x1080 avg=%llu us\n",
                        (unsigned long long)((t1 - t0) / 10000ULL));
                bsp_gpu_dma_free(dma2);
            }
        }
        if (bdma) bsp_gpu_dma_free(bdma);
        if (big >= 0) bsp_gpu_mem_free(big);
    }
    {
        uint64_t phy = 0;
        uint32_t *fb = (uint32_t *)bsp_gpu_dma_alloc((uint32_t)n * 4u, &phy);
        if (fb) {
            int rr;
            for (uint32_t i = 0; i < n; i++) fb[i] = 0xff102030u;
            {
                gpu_g2d_fill_alpha_req_t q;
                memset(&q, 0, sizeof(q));
                q.dst_phy = phy; q.dst_w = W; q.dst_h = H;
                q.x = 0; q.y = 0; q.w = W; q.h = H; q.color = 0x80206040u;
                t0 = now_ns();
                rr = g2d_raw_send(GPU_DEV_CNTL_G2D_FILL_ALPHA, &q, sizeof(q));
                t1 = now_ns();
                printf("g2d_py: raw fill_alpha ret=%d us=%llu px0=0x%x\n", rr,
                        (unsigned long long)((t1 - t0) / 1000ULL), fb[0]);
            }
            bsp_g2d_init();
            rr = bsp_g2d_fill_alpha(fb, phy, W, H, 0, 0, W, H, 0x80206040u);
            printf("g2d_py: gamma r1=0x%x px0=0x%x\n", (unsigned)rr, fb[0]);
            t0 = now_ns();
            for (int r = 0; r < 5; r++)
                rr = bsp_g2d_fill_alpha(fb, phy, W, H, 0, 0, W, H, 0x80206040u);
            t1 = now_ns();
            printf("g2d_py: fill_alpha ret=%d avg=%llu us px0=0x%x\n", rr,
                    (unsigned long long)((t1 - t0) / 5000ULL), fb[0]);
            t0 = now_ns();
            for (int r = 0; r < 5; r++)
                rr = bsp_g2d_fill(fb, phy, W, H, 0, 0, W, H, 0xff102030u);
            t1 = now_ns();
            printf("g2d_py: fill ret=%d avg=%llu us px0=0x%x\n", rr,
                    (unsigned long long)((t1 - t0) / 5000ULL), fb[0]);
            bsp_gpu_dma_free(fb);
        }
    }
    {
        uint64_t sargs[2];
        sargs[0] = ARG_BUF(bsa, 0);
        sargs[1] = 4096;
        const uint32_t bl[3] = { 256, 1, 1 };
        const uint32_t grids[] = { 1, 4, 12, 48, 96, 384, 1536 };
        for (unsigned i = 0; i < sizeof(grids) / sizeof(grids[0]); i++) {
            uint32_t g[3] = { grids[i], 1, 1 };
            uint64_t reps = 1536u / grids[i];
            if (reps < 1) reps = 1;
            if (reps > 16) reps = 16;
            bsp_gpu_compute(prog, k_spin, g, bl, 2, sargs);
            t0 = now_ns();
            for (uint64_t r = 0; r < reps; r++)
                bsp_gpu_compute(prog, k_spin, g, bl, 2, sargs);
            t1 = now_ns();
            uint64_t us = (t1 - t0) / 1000ULL / reps;
            printf("gpudiag: spin grid=%u iters=4096 avg=%llu us total_ops/s=%llu\n",
                    grids[i], (unsigned long long)us,
                    (unsigned long long)((uint64_t)grids[i] * 256ULL * 4096ULL * 3ULL * 1000000ULL /
                        ((us ? us : 1ULL) * 1000ULL)));
        }
    }
    bsp_gpu_mem_free(bs); bsp_gpu_mem_free(bd);
    bsp_gpu_mem_free(bsa); bsp_gpu_mem_free(bda);
    bsp_gpu_prog_free(prog); bsp_gpu_prog_free(prog2);
    return 0;
}
