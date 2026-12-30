#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <ewoksys/klog.h>
#include <ewoksys/kernel_tic.h>
#include <ewoksys/syscall.h>
#include <ewoksys/vdevice.h>
#include <ewoksys/proto.h>
#include "gpuos_host.h"
#include "gpu_dev.h"
#include "gb10_compute.h"
#include "g2d_gpu.h"

extern int gpuos_driver_bringup(void);
extern int gpuos_g2d_fill_alpha(const gpu_g2d_fill_alpha_req_t *r);
extern int gpuos_g2d_blit(const gpu_g2d_blit_req_t *r, int use_alpha);
extern int gpuos_g2d_rotate(const gpu_g2d_rotate_req_t *r);
extern int gpuos_g2d_gauss(const gpu_g2d_gauss_req_t *r);

static uint64_t g_smmu_evtq;
static uint64_t g_cmdq_pa;
static uint64_t g_gpu_pool;
static uint64_t g_gpu_pool_sz = 0xF0000000ULL; /* 3.75 GiB GPU sysmem pool */
static void smmu_gpu_enable_identity(void) {
    /* SMMUv3 for GPU root complex seg0f @ 0x13000000 (IORT). SID = 0x100, SSID 0.
     * Mirror Linux's working GPU stage-1 tables: 48-bit VA, 2-level CD table,
     * Normal-WB user-accessible 1GiB identity blocks (attr index 1). */
    const uint64_t arena_sz = 0xC00000ULL;
    ewokos_addr_t pa = syscall3(SYS_ALLOC_PHY_CONTIG, arena_sz,
            0x80000000ULL, 0x80000000ULL);
    if (pa == 0) { klog("gpud: smmu alloc fail\n"); return; }
    ewokos_addr_t va = syscall3(SYS_MEM_MAP_NOCACHE, pa, pa, arena_sz);
    if (va != pa) { klog("gpud: smmu map fail\n"); return; }
    memset((void *)(uintptr_t)pa, 0, (size_t)arena_sz);
    /* SMMU tables must be naturally aligned (Linux gets this from
     * dma_alloc_coherent). With an unaligned L1 strtab / L2 CD table the
     * hardware lookup misses every STE and SEC2 COT fails with error 0x6. */
    const uint64_t l1_st = (pa + 0xFFFFFULL) & ~0xFFFFFULL;
    const uint64_t l2_by = (l1_st + 0x100000ULL + 0x3FULL) & ~0x3FULL;
    const uint64_t cmdq_pa = (l2_by + 0x4000ULL + 0xFFFULL) & ~0xFFFULL;
    const uint64_t evtq_pa = cmdq_pa + 0x1000ULL;
    g_cmdq_pa = cmdq_pa;
    const uint64_t l1cd_t = (evtq_pa + 0x1000ULL + 0x1FFFULL) & ~0x1FFFULL;
    const uint64_t l2cd_t = (l1cd_t + 0x2000ULL + 0xFFFFULL) & ~0xFFFFULL;
    const uint64_t l0pt  = (l2cd_t + 0x10000ULL + 0xFFFULL) & ~0xFFFULL;
    const uint64_t l1pt  = (l0pt + 0x1000ULL + 0xFFFULL) & ~0xFFFULL;
    const uint64_t priq_pa = (l1pt + 0x1000ULL + 0xFFFULL) & ~0xFFFULL;
    volatile uint64_t *l1s = (volatile uint64_t *)(uintptr_t)l1_st;
    volatile uint64_t *l2b = (volatile uint64_t *)(uintptr_t)l2_by;
    volatile uint64_t *l1cd = (volatile uint64_t *)(uintptr_t)l1cd_t;
    volatile uint64_t *cd  = (volatile uint64_t *)(uintptr_t)l2cd_t;
    volatile uint64_t *pt0 = (volatile uint64_t *)(uintptr_t)l0pt;
    volatile uint64_t *pt1 = (volatile uint64_t *)(uintptr_t)l1pt;
    for (int i = 0; i < 131072; i++)
        l1s[i] = (l2_by & 0x000FFFFFFFFFFFC0ULL) | 9ULL;
    l1cd[0] = (l2cd_t & 0x000FFFFFFFFFF000ULL) | 1ULL;
    cd[0] = 16ULL | (1ULL << 8) | (1ULL << 10) | (3ULL << 12) |
            (1ULL << 30) | (1ULL << 31) | (2ULL << 32) |
            (1ULL << 41) | (1ULL << 45) | (1ULL << 46) |
            (1ULL << 47) | (1ULL << 48);
    cd[1] = (l0pt & 0x000FFFFFFFFFFFF0ULL);
    cd[3] = 0xfffffffff404ff44ULL; /* MAIR: attr0 NC, attr1 Normal WB */
    pt0[0] = (l1pt & 0x000FFFFFFFFFFFF000ULL) | 3ULL;
    for (int i = 0; i < 512; i++)
        pt1[i] = ((uint64_t)i << 30) | 0xF45ULL; /* blk|AF|SH=ISH|AP=user|Attr1|nG */
    /* Map the GPU allocation pool with 4KiB pages like Linux does (L1->L2->L3). */
    uint64_t l3_used = 0;
    const uint64_t l2_4k = (priq_pa + 0x1000ULL + 0xFFFULL) & ~0xFFFULL;
    const uint64_t l3_base = l2_4k + 0x2000ULL;
    if (g_gpu_pool != 0) {
        uint64_t c0 = g_gpu_pool >> 30;
        uint64_t c1 = (g_gpu_pool + g_gpu_pool_sz - 1) >> 30;
        if (c1 >= 512) c1 = 511;
        klog("gpud: smmu 4k pool=0x%llx sz=0x%llx chunks=%llu..%llu l2=0x%llx l3=0x%llx\n",
                (unsigned long long)g_gpu_pool, (unsigned long long)g_gpu_pool_sz,
                (unsigned long long)c0, (unsigned long long)c1,
                (unsigned long long)l2_4k, (unsigned long long)l3_base);
        for (uint64_t c = c0; c <= c1 && l3_used + 512 <= 2560; c++) {
            uint64_t l2pa = l2_4k + (c - c0) * 0x1000ULL;
            volatile uint64_t *l2t = (volatile uint64_t *)(uintptr_t)l2pa;
            uint64_t cbase = c << 30;
            for (int m = 0; m < 512; m++) {
                uint64_t l3pa = l3_base + l3_used * 0x1000ULL;
                l3_used++;
                l2t[m] = (l3pa & 0x000FFFFFFFFFFFF000ULL) | 3ULL;
                volatile uint64_t *l3 = (volatile uint64_t *)(uintptr_t)l3pa;
                uint64_t base = cbase + ((uint64_t)m << 21);
                for (int j = 0; j < 512; j++)
                    l3[j] = ((base + ((uint64_t)j << 12)) & 0x0000FFFFFFFFF000ULL) | 0xF47ULL;
            }
            pt1[c] = (l2pa & 0x000FFFFFFFFFFFF000ULL) | 3ULL;
        }
        klog("gpud: smmu 4k l2ent0=%llx l3ent0=%llx pt1c0=%llx\n",
                (unsigned long long)(*(volatile uint64_t *)(uintptr_t)l2_4k),
                (unsigned long long)(*(volatile uint64_t *)(uintptr_t)l3_base),
                (unsigned long long)pt1[c0]);
    }
    {
        uint64_t ste0 = 1ULL | (5ULL << 1) | (2ULL << 4) |
             (l1cd_t & 0x000FFFFFFFFFFFC0ULL) | (20ULL << 59);
        uint64_t ste1 = 0x980000d6ULL;
        for (int i = 0; i < 256; i++) {
            l2b[i * 8] = ste0; l2b[i * 8 + 1] = ste1;
        }
    }
    __asm__ volatile("dsb sy" ::: "memory");
    volatile uint32_t *r = (volatile uint32_t *)(uintptr_t)0x57020000ULL; /* mapped smmu[1] base 0x13000000 */
    r[0x20 / 4] = 0;
    for (int i = 0; i < 1000000 && r[0x24 / 4] != 0; i++) { }
    r[0x28 / 4] = 0xd75; /* CR1: WB cached tables/queues, ISH (Linux) */
    r[0x2c / 4] = 0x7; /* CR2: PTM|RECINVSID|E2H */
    *(volatile uint64_t *)(uintptr_t)(0x57020000ULL + 0x80) =
            (l1_st & 0x000FFFFFFFFFFFC0ULL) | (1ULL << 62);
    r[0x88 / 4] = (1u << 16) | (8u << 6) | 25u;
    __asm__ volatile("dsb sy" ::: "memory");
    *(volatile uint64_t *)(uintptr_t)(0x57020000ULL + 0x90) = (cmdq_pa & 0x000FFFFFFFFFFFF0ULL) | (1ULL << 62) | 8ULL;
    r[0x98 / 4] = 0; r[0x9c / 4] = 0;
    r[0x20 / 4] = 0x8u; /* CMDQEN */
    int n = 0;
    while (n < 2000000 && r[0x24 / 4] != 0x8u) n++;
    {
        volatile uint64_t *cq = (volatile uint64_t *)(uintptr_t)cmdq_pa;
        cq[0] = 0x4ULL;       /* CFGI_ALL */
        cq[1] = 31ULL;        /* RANGE=all */
        cq[2] = 0x46ULL | (3ULL << 22) | (0xFULL << 24); /* CMD_SYNC CS_NONE */
        cq[3] = 0;
        __asm__ volatile("dsb sy" ::: "memory");
        r[0x98 / 4] = 2;
        int m = 0;
        while (m < 2000000 && (r[0x9c / 4] & 0x3fffffff) != 2u) m++;
        klog("gpud: smmu_cmdq prod=%08x cons=%08x m=%d\n", r[0x98/4], r[0x9c/4], m);
    }
    *(volatile uint64_t *)(uintptr_t)(0x57020000ULL + 0xa0) = (evtq_pa & 0x000FFFFFFFFFFFF0ULL) | (1ULL << 62) | 7ULL;
    r[(0x10000 + 0xa8) / 4] = 0; r[(0x10000 + 0xac) / 4] = 0;
    *(volatile uint64_t *)(uintptr_t)(0x57020000ULL + 0xc0) = (priq_pa & 0x000FFFFFFFFFFFF0ULL) | (1ULL << 62) | 8ULL;
    r[(0x10000 + 0xc8) / 4] = 0; r[(0x10000 + 0xcc) / 4] = 0;
    r[0x20 / 4] = 0x1fu; /* SMMUEN | PRIQEN | EVTQEN | CMDQEN | ATSCHK */
    n = 0;
    while (n < 2000000 && r[0x24 / 4] != 0x1fu) n++;
    g_smmu_evtq = evtq_pa;
    klog("gpud: smmu_enable cr0=%08x ack=%08x gerr=%08x l1=0x%llx l1cd=0x%llx l2cd=0x%llx l0=0x%llx l1pt=0x%llx wait=%d idr0=%08x idr1=%08x idr5=%08x\n",
            r[0x20 / 4], r[0x24 / 4], r[0x60 / 4],
            (unsigned long long)l1_st, (unsigned long long)l1cd_t,
            (unsigned long long)l2cd_t, (unsigned long long)l0pt,
            (unsigned long long)l1pt, n, r[0x0/4], r[0x4/4], r[0x14/4]);
    klog("gpud: smmu_regs strtab=%08x/%08x cfg=%08x l1s0=%llx l1s1=%llx ste0=%llx ste1=%llx cd0=%llx cd1=%llx cd3=%llx l1cd0=%llx pt0=%llx pt1_0=%llx\n",
            r[0x80/4], r[0x84/4], r[0x88/4],
            (unsigned long long)l1s[0], (unsigned long long)l1s[1],
            (unsigned long long)l2b[0], (unsigned long long)l2b[1],
            (unsigned long long)cd[0], (unsigned long long)cd[1], (unsigned long long)cd[3],
            (unsigned long long)l1cd[0], (unsigned long long)pt0[0], (unsigned long long)pt1[0]);
}



static int64_t gpu_rd64(const void *p)
{
    int64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

int gpu_dev_cntl_impl(vdevice_t *dev, int from_pid, int cmd, proto_t *in,
        proto_t *ret, void *p)
{
    extern int gpuos_gpu_copy_phys(unsigned long long, unsigned long long,
            unsigned long long);
    int64_t src, dst, size;
    int r;
    (void)dev; (void)from_pid; (void)ret; (void)p;
    if (in == NULL)
        return -1;
    if (cmd == GPU_DEV_CNTL_COPY_PHYS) {
        src = proto_read_int64(in);
        dst = proto_read_int64(in);
        size = proto_read_int64(in);
        if (src <= 0 || dst <= 0 || size <= 0)
            return -1;
        r = gpuos_gpu_copy_phys((unsigned long long)src, (unsigned long long)dst,
                (unsigned long long)size);
        if (r != 0)
            klog("gpud: copy_phys failed %d\n", r);
        return r;
    }
    if (cmd == GPU_DEV_CNTL_GET_INFO) {
        extern const char *gpuos_gpu_info_str(void);
        PF->adds(ret, gpuos_gpu_info_str());
        return 0;
    }
    if (cmd == GPU_DEV_CNTL_COPY_RECT_PHYS) {
        extern int gpuos_gpu_copy_rect_phys(unsigned long long, unsigned int,
                unsigned long long, unsigned int, unsigned int, unsigned int);
        int64_t dpitch, spitch, wb, h;
        src = proto_read_int64(in);
        dst = proto_read_int64(in);
        dpitch = proto_read_int64(in);
        spitch = proto_read_int64(in);
        wb = proto_read_int64(in);
        h = proto_read_int64(in);
        if (src <= 0 || dst <= 0 || dpitch <= 0 || spitch <= 0 || wb <= 0 || h <= 0)
            return -1;
        r = gpuos_gpu_copy_rect_phys((unsigned long long)dst, (unsigned int)dpitch,
                (unsigned long long)src, (unsigned int)spitch,
                (unsigned int)wb, (unsigned int)h);
        if (r != 0)
            klog("gpud: copy_rect_phys failed %d\n", r);
        return r;
    }
    if (cmd == GPU_DEV_CNTL_FILL_PHYS) {
        extern int gpuos_gpu_fill_phys(unsigned long long, unsigned int,
                unsigned long long);
        int64_t val;
        dst = proto_read_int64(in);
        val = proto_read_int64(in);
        size = proto_read_int64(in);
        if (dst <= 0 || size <= 0)
            return -1;
        r = gpuos_gpu_fill_phys((unsigned long long)dst,
                (unsigned int)val, (unsigned long long)size);
        if (r != 0)
            klog("gpud: fill_phys failed %d\n", r);
        return r;
    }
    if (cmd == GPU_DEV_CNTL_MEM_ALLOC) {
        int32_t id;
        size = proto_read_int64(in);
        if (size <= 0 || size > 0x40000000)
            return -1;
        id = (int32_t)gb10_buf_alloc((uint64_t)size);
        if (id < 0)
            return -1;
        PF->add(ret, &id, sizeof(id));
        return 0;
    }
    if (cmd == GPU_DEV_CNTL_MEM_FREE) {
        int64_t id = proto_read_int64(in);
        return gb10_buf_free((int)id);
    }
    if (cmd == GPU_DEV_CNTL_MEM_UPLOAD || cmd == GPU_DEV_CNTL_MEM_DOWNLOAD) {
        int64_t id = proto_read_int64(in);
        int64_t off = proto_read_int64(in);
        int64_t phys = proto_read_int64(in);
        int64_t len = proto_read_int64(in);
        if (id < 0 || off < 0 || phys <= 0 || len <= 0 || len > 0x40000000)
            return -1;
        if (cmd == GPU_DEV_CNTL_MEM_UPLOAD)
            return gb10_buf_upload((int)id, (uint32_t)off, (uint64_t)phys,
                    (uint32_t)len);
        return gb10_buf_download((int)id, (uint32_t)off, (uint64_t)phys,
                (uint32_t)len);
    }
    if (cmd == GPU_DEV_CNTL_PROG_LOAD) {
        int32_t sz = 0, h;
        void *blob = proto_read(in, &sz);
        if (blob == NULL || sz <= 0)
            return -1;
        h = (int32_t)gb10_prog_load(blob, (uint32_t)sz);
        if (h < 0)
            return -1;
        PF->add(ret, &h, sizeof(h));
        return 0;
    }
    if (cmd == GPU_DEV_CNTL_PROG_FREE) {
        int64_t h = proto_read_int64(in);
        return gb10_prog_free((int)h);
    }
    if (cmd == GPU_DEV_CNTL_KERNEL_FIND) {
        int64_t h = proto_read_int64(in);
        const char *name = proto_read_str(in);
        int32_t k;
        if (name == NULL)
            return -1;
        k = (int32_t)gb10_kernel_find((int)h, name);
        if (k < 0)
            return -1;
        PF->add(ret, &k, sizeof(k));
        return 0;
    }
    if (cmd == GPU_DEV_CNTL_COMPUTE || cmd == GPU_DEV_CNTL_COMPUTE_ASYNC) {
        int64_t prog = proto_read_int64(in);
        int64_t kern = proto_read_int64(in);
        uint32_t grid[3], block[3];
        uint64_t argv[32];
        int64_t nargs;
        int i;
        grid[0] = (uint32_t)proto_read_int64(in);
        grid[1] = (uint32_t)proto_read_int64(in);
        grid[2] = (uint32_t)proto_read_int64(in);
        block[0] = (uint32_t)proto_read_int64(in);
        block[1] = (uint32_t)proto_read_int64(in);
        block[2] = (uint32_t)proto_read_int64(in);
        nargs = proto_read_int64(in);
        if (nargs < 0 || nargs > 32)
            return -1;
        for (i = 0; i < (int)nargs; i++)
            argv[i] = (uint64_t)proto_read_int64(in);
        if (cmd == GPU_DEV_CNTL_COMPUTE_ASYNC) {
            extern int gb10_compute_async(int, int, const uint32_t *, const uint32_t *,
                    int, const uint64_t *);
            return gb10_compute_async((int)prog, (int)kern, grid, block,
                    (int)nargs, argv);
        }
        return gb10_compute_launch((int)prog, (int)kern, grid, block,
                (int)nargs, argv);
    }
    if (cmd == GPU_DEV_CNTL_COMPUTE_FLUSH) {
        extern int gb10_compute_flush(void);
        return gb10_compute_flush();
    }
    if (cmd == GPU_DEV_CNTL_COMPUTE_BATCH) {
        int32_t sz = 0;
        const uint8_t *blob = (const uint8_t *)proto_read(in, &sz);
        if (blob == NULL || sz < 8 || (sz & 7) != 0)
            return -1;
        int64_t nwords = sz / 8, idx = 0;
        int64_t count = gpu_rd64(blob + idx * 8);
        idx++;
        if (count < 0 || count > 4096)
            return -1;
        for (int64_t c = 0; c < count; c++) {
            if (idx + 9 > nwords)
                return -1;
            int prog = (int)gpu_rd64(blob + (idx + 0) * 8);
            int kern = (int)gpu_rd64(blob + (idx + 1) * 8);
            uint32_t grid[3], block[3];
            grid[0] = (uint32_t)gpu_rd64(blob + (idx + 2) * 8);
            grid[1] = (uint32_t)gpu_rd64(blob + (idx + 3) * 8);
            grid[2] = (uint32_t)gpu_rd64(blob + (idx + 4) * 8);
            block[0] = (uint32_t)gpu_rd64(blob + (idx + 5) * 8);
            block[1] = (uint32_t)gpu_rd64(blob + (idx + 6) * 8);
            block[2] = (uint32_t)gpu_rd64(blob + (idx + 7) * 8);
            int64_t nargs = gpu_rd64(blob + (idx + 8) * 8);
            idx += 9;
            if (nargs < 0 || nargs > 32 || idx + nargs > nwords)
                return -1;
            uint64_t argv[32];
            for (int64_t i = 0; i < nargs; i++)
                argv[i] = (uint64_t)gpu_rd64(blob + (idx + i) * 8);
            idx += nargs;
            extern int gb10_compute_async(int, int, const uint32_t *, const uint32_t *,
                    int, const uint64_t *);
            if (gb10_compute_async(prog, kern, grid, block, (int)nargs, argv) != 0)
                return -1;
        }
        return 0;
    }
    if (cmd == GPU_DEV_CNTL_PGL_VERSION) {
        int32_t v = (int32_t)gb10_pgl_version();
        PF->add(ret, &v, sizeof(v));
        return 0;
    }
    if (cmd == GPU_DEV_CNTL_PGL_PROGRAM) {
        int32_t sz = 0;
        void *blob = proto_read(in, &sz);
        int32_t h;
        if (blob == NULL || sz < (int32_t)sizeof(gb10_prog_blob_t))
            return -1;
        h = (int32_t)gb10_pgl_program_load(blob, (uint32_t)sz);
        if (h < 0)
            return h;
        PF->add(ret, &h, sizeof(h));
        return 0;
    }
    if (cmd == GPU_DEV_CNTL_PGL_PROGRAM_FREE) {
        int64_t h = proto_read_int64(in);
        return gb10_pgl_program_free((int)h);
    }
    if (cmd == GPU_DEV_CNTL_PGL_CLEAR) {
        int32_t sz = 0;
        void *blob = proto_read(in, &sz);
        if (blob == NULL || sz < (int32_t)sizeof(gpu_pgl_clear_req_t))
            return -1;
        return gb10_pgl_clear((const gpu_pgl_clear_req_t *)blob);
    }
    if (cmd == GPU_DEV_CNTL_PGL_DRAW) {
        int32_t sz = 0;
        void *blob = proto_read(in, &sz);
        if (blob == NULL || sz < (int32_t)sizeof(gpu_pgl_draw_req_t))
            return -1;
        return gb10_pgl_draw((const gpu_pgl_draw_req_t *)blob);
    }
    if (cmd == GPU_DEV_CNTL_SCALE_TO) {
        int32_t sz = 0;
        void *blob = proto_read(in, &sz);
        if (blob == NULL || sz < (int32_t)sizeof(gpu_scale_req_t))
            return -1;
        return gb10_pgl_scale_to((const gpu_scale_req_t *)blob);
    }
    if (cmd == GPU_DEV_CNTL_CL_DISPATCH) {
        int32_t sz = 0;
        void *blob = proto_read(in, &sz);
        if (blob == NULL || sz < (int32_t)sizeof(gpu_cl_dispatch_req_t))
            return -1;
        return gb10_pgl_cl_dispatch((const gpu_cl_dispatch_req_t *)blob);
    }
    if (cmd == GPU_DEV_CNTL_G2D_FILL_ALPHA) {
        int32_t sz = 0;
        void *blob = proto_read(in, &sz);
        if (blob == NULL || sz < (int32_t)sizeof(gpu_g2d_fill_alpha_req_t))
            return -1;
        return gpuos_g2d_fill_alpha((const gpu_g2d_fill_alpha_req_t *)blob);
    }
    if (cmd == GPU_DEV_CNTL_G2D_BLIT || cmd == GPU_DEV_CNTL_G2D_BLIT_ALPHA) {
        int32_t sz = 0;
        void *blob = proto_read(in, &sz);
        if (blob == NULL || sz < (int32_t)sizeof(gpu_g2d_blit_req_t))
            return -1;
        return gpuos_g2d_blit((const gpu_g2d_blit_req_t *)blob,
                cmd == GPU_DEV_CNTL_G2D_BLIT_ALPHA);
    }
    if (cmd == GPU_DEV_CNTL_G2D_ROTATE) {
        int32_t sz = 0;
        void *blob = proto_read(in, &sz);
        if (blob == NULL || sz < (int32_t)sizeof(gpu_g2d_rotate_req_t))
            return -1;
        return gpuos_g2d_rotate((const gpu_g2d_rotate_req_t *)blob);
    }
    if (cmd == GPU_DEV_CNTL_G2D_GAUSS) {
        int32_t sz = 0;
        void *blob = proto_read(in, &sz);
        if (blob == NULL || sz < (int32_t)sizeof(gpu_g2d_gauss_req_t))
            return -1;
        return gpuos_g2d_gauss((const gpu_g2d_gauss_req_t *)blob);
    }
    return -1;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    uint64_t t_start = gpuos_time_ns();
    kout("[gpud] gpuinit start\n", strlen("[gpud] gpuinit start\n"));
    {
        static const uint64_t smmus[3] = { 0x13800000ULL, 0x13000000ULL, 0x14900000ULL };
        for (int i = 0; i < 3; i++) {
            ewokos_addr_t va = syscall3(SYS_MEM_MAP, 0x57000000ULL + (ewokos_addr_t)i * 0x20000ULL,
                    (ewokos_addr_t)smmus[i], 0x20000);
            if (va != 0x57000000ULL + (ewokos_addr_t)i * 0x20000ULL) {
                klog("gpud: smmu[%d] map fail 0x%llx\n", i, (unsigned long long)smmus[i]);
            } else {
                volatile uint32_t *r = (volatile uint32_t *)(uintptr_t)va;
                uint32_t gbpa = r[0x44/4];
                klog("gpud: smmu[%d] base=0x%llx cr0=0x%08x cr0ack=0x%08x cr1=0x%08x gbpa=0x%08x strtab=0x%08x/0x%08x\n",
                        i, (unsigned long long)smmus[i], r[0x20/4], r[0x24/4], r[0x28/4], gbpa, r[0x80/4], r[0x84/4]);
                if (gbpa & (1u << 20)) { /* GBPA.ABORT set: clear to allow untranslated bypass */
                    r[0x44/4] = (gbpa & ~(1u << 20)) | (1u << 31);
                    while (r[0x44/4] & (1u << 31)) { }
                    klog("gpud: smmu[%d] gbpa cleared -> 0x%08x\n", i, r[0x44/4]);
                }
            }
        }
    }
    {
        extern void gpuos_set_alloc_pool(uint64_t base, uint64_t size);
        g_gpu_pool = syscall3(SYS_ALLOC_PHY_CONTIG, g_gpu_pool_sz,
                0x400000000ULL, 0x800000000ULL);
        if (g_gpu_pool == 0) {
            g_gpu_pool_sz = 0xC0000000ULL;
            g_gpu_pool = syscall3(SYS_ALLOC_PHY_CONTIG, g_gpu_pool_sz,
                    0x400000000ULL, 0x800000000ULL);
        }
        if (g_gpu_pool == 0) {
            g_gpu_pool_sz = 0x80000000ULL;
            g_gpu_pool = syscall3(SYS_ALLOC_PHY_CONTIG, g_gpu_pool_sz,
                    0x100000000ULL, 0x180000000ULL);
        }
        if (g_gpu_pool == 0)
            g_gpu_pool = syscall3(SYS_ALLOC_PHY_CONTIG, g_gpu_pool_sz,
                    0x400000000ULL, 0x800000000ULL);
        klog("gpud: pool alloc pa=0x%llx sz=0x%llx\n",
                (unsigned long long)g_gpu_pool, (unsigned long long)g_gpu_pool_sz);
        if (g_gpu_pool) gpuos_set_alloc_pool(g_gpu_pool, g_gpu_pool_sz);
    }
    smmu_gpu_enable_identity();
    int r = gpuos_driver_bringup();
    {
        uint64_t took_ms = (gpuos_time_ns() - t_start) / 1000000ULL;
        klog("gpud: init_took_ms=%llu\n", (unsigned long long)took_ms);
    }
    if (r == 0)
        kout("[gpud] gpuinit OK\n", strlen("[gpud] gpuinit OK\n"));
    else
        kout("[gpud] gpuinit FAILED\n", strlen("[gpud] gpuinit FAILED\n"));
    {
        volatile uint32_t *r = (volatile uint32_t *)(uintptr_t)0x57020000ULL;
        klog("gpud: smmu_post cr0=%08x ack=%08x gerr=%08x gerrn=%08x statusr=%08x evtq_prod=%08x cons=%08x\n",
                r[0x20/4], r[0x24/4], r[0x60/4], r[0x64/4], r[0x30/4],
                r[(0x10000+0xa8)/4], r[(0x10000+0xac)/4]);
        if (g_smmu_evtq) {
            volatile uint32_t *e = (volatile uint32_t *)(uintptr_t)g_smmu_evtq;
            for (int j = 0; j < 8; j++)
                klog("gpud: smmu_evt%d %08x %08x %08x %08x %08x %08x %08x %08x\n", j,
                        e[j*8+0],e[j*8+1],e[j*8+2],e[j*8+3],e[j*8+4],e[j*8+5],e[j*8+6],e[j*8+7]);
        }
    }
    {
        vdevice_t dev;
        extern int gpuos_gpu_copy_phys(unsigned long long, unsigned long long,
                unsigned long long);
        int gpu_dev_cntl_impl(vdevice_t *, int, int, proto_t *, proto_t *, void *);
        memset(&dev, 0, sizeof(dev));
        strcpy(dev.desc, "gpu");
        dev.dev_cntl = gpu_dev_cntl_impl;
        klog("gpud: /dev/gpu service loop start\n");
        device_run(&dev, "/dev/gpu", FS_TYPE_CHAR, 0666, false);
    }
    for (;;)
        sleep(1);
    return 0;
}
