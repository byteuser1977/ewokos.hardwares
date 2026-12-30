#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <stdint.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>
#include <bsp/bsp_gpu.h>
#include "gb10_smoke_cubin.h"
#include <sys/stat.h>

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    const uint32_t sz = 0x4000;
    uint64_t src_pa = 0, dst_pa = 0;
    volatile uint32_t* s;
    volatile uint32_t* d;
    uint32_t i, match = 0, fmatch = 0;
    int r = -1, mounted = 0, fill_ok = 0;
    void* src = bsp_gpu_dma_alloc(sz, &src_pa);
    void* dst = bsp_gpu_dma_alloc(sz, &dst_pa);
    if (src == NULL || dst == NULL) {
        klog("gputest: dma alloc failed\n");
        return 1;
    }
    s = (volatile uint32_t*)src;
    d = (volatile uint32_t*)dst;
    for (i = 0; i < sz / 4; i++) {
        s[i] = 0x5a000000u + i;
        d[i] = 0;
    }
    {
        struct stat st;
        for (i = 0; i < 400; i++) {
            if (stat("/dev/gpu", &st) == 0) { mounted = 1; break; }
            usleep(100000);
        }
    }
    if (!mounted) {
        klog("gputest: /dev/gpu not mounted\n");
    } else {
        char info[192];
        info[0] = 0;
        {
            int ir = bsp_gpu_get_info(info, sizeof(info));
            klog("gputest: info status=%d [%s]\n", ir, info);
        }
        int first_bad = -1;
        uint32_t bad_got = 0, bad_want = 0, value = 0x13572468u;
        r = bsp_gpu_copy_phys(dst_pa, src_pa, sz);
        for (i = 0; i < sz / 4; i++) {
            uint32_t sv = s[i], dv = d[i];
            if (dv == sv) match++;
            else if (first_bad < 0) { first_bad = (int)i; bad_got = dv; bad_want = sv; }
        }
        klog("gputest: copy status=%d match=%u/%u bad=%d got=0x%x want=0x%x d0=0x%x dlast=0x%x\n",
                r, match, sz / 4, first_bad, bad_got, bad_want, d[0], d[sz / 4 - 1]);
        r = bsp_gpu_fill_phys(dst_pa, value, sz);
        for (i = 0; i < sz / 4; i++)
            if (d[i] == value) fmatch++;
        fill_ok = (r == 0 && fmatch == sz / 4);
        klog("gputest: fill status=%d match=%u/%u d0=0x%x dlast=0x%x\n",
                r, fmatch, sz / 4, d[0], d[sz / 4 - 1]);
        /* rect copy: copy 32x16 from src (x=4,y=8) to dst (x=16,y=20) */
        {
            uint32_t sw = 32, sh = 16, sx = 4, sy = 8, dx = 16, dy = 20;
            uint32_t pitch = 64 * 4, i2, j2, rmatch = 0;
            int rr = bsp_gpu_copy_rect_phys(dst_pa + dy * pitch + dx * 4, pitch,
                    src_pa + sy * pitch + sx * 4, pitch, sw * 4, sh);
            for (i2 = 0; i2 < sh; i2++)
                for (j2 = 0; j2 < sw; j2++)
                    if (d[(dy + i2) * 64 + dx + j2] == s[(sy + i2) * 64 + sx + j2])
                        rmatch++;
            klog("gputest: rectcopy status=%d match=%u/%u p=0x%x\n",
                    rr, rmatch, sw * sh, d[(dy * 64) + dx]);
        }
        /* GPU compute: upload vadd cubin, dispatch over GPU memory buffers,
         * stage input/output through the Copy Engine */
        {
            int prog = bsp_gpu_prog_load(gb10_smoke_cubin, sizeof(gb10_smoke_cubin));
            int k = prog >= 0 ? bsp_gpu_kernel_find(prog, "vadd") : -1;
            int bs = bsp_gpu_mem_alloc(0x1000), bd = bsp_gpu_mem_alloc(0x1000);
            uint64_t esrc_pa = 0, edst_pa = 0;
            void* esrc = bsp_gpu_dma_alloc(0x1000, &esrc_pa);
            void* edst = bsp_gpu_dma_alloc(0x1000, &edst_pa);
            uint32_t cmatch = 0;
            int ru = -1, rgo = -1, rd = -1;
            if (prog >= 0 && k >= 0 && bs >= 0 && bd >= 0 && esrc && edst) {
                volatile uint32_t* es = (volatile uint32_t*)esrc;
                volatile uint32_t* ed2 = (volatile uint32_t*)edst;
                uint64_t args[4];
                const uint32_t cg[3] = { 4, 1, 1 }, cb[3] = { 256, 1, 1 };
                for (i = 0; i < 1024; i++) { es[i] = 0x3f800000u; ed2[i] = 0xdeadbeefu; }
                ru = bsp_gpu_mem_upload(bs, 0, esrc_pa, 0x1000);
                ru |= bsp_gpu_mem_upload(bd, 0, edst_pa, 0x1000);
                args[0] = 0x8000000000000000ULL | ((uint64_t)(uint32_t)bs << 32);
                args[1] = args[0];
                args[2] = 0x8000000000000000ULL | ((uint64_t)(uint32_t)bd << 32);
                args[3] = 1024;
                rgo = bsp_gpu_compute(prog, k, cg, cb, 4, args);
                rd = bsp_gpu_mem_download(bd, 0, edst_pa, 0x1000);
                for (i = 0; i < 1024; i++)
                    if (ed2[i] == 0x40000000u) cmatch++;
                klog("gputest: compute prog=%d k=%d buf=%d/%d up=%d go=%d down=%d match=%u/1024 out0=0x%x\n",
                        prog, k, bs, bd, ru, rgo, rd, cmatch, ed2[0]);
            } else {
                klog("gputest: compute setup failed prog=%d k=%d buf=%d/%d dma=%d/%d\n",
                        prog, k, bs, bd, esrc != NULL, edst != NULL);
            }
            if (esrc) bsp_gpu_dma_free(esrc);
            if (edst) bsp_gpu_dma_free(edst);
            if (bs >= 0) bsp_gpu_mem_free(bs);
            if (bd >= 0) bsp_gpu_mem_free(bd);
            if (prog >= 0) bsp_gpu_prog_free(prog);
        }
    }
    bsp_gpu_dma_free(src);
    bsp_gpu_dma_free(dst);
    return (mounted && match == sz / 4 && fill_ok) ? 0 : 1;
}
