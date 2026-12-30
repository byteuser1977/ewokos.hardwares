/* GB10 (Blackwell sm_121) compute engine inside the /dev/gpu daemon.
 *
 * One GRAPHICS-engine channel with a BLACKWELL_COMPUTE_B (0xCEC0) subchannel
 * on subchannel 1.  Programs are nvcc-generated cubins parsed by the shared
 * kuda cubin parser; a launch builds a QMD v05_00 (Mesa Qmd5_0 layout) over
 * the nvcc sm_121 constant-bank-0 driver region and submits SEND_PCAS.
 *
 * Buffers live in RM sysmem mapped into the compute channel's GPU VA space
 * (SM global loads go through the GMMU, so raw physical addresses fault).
 * Their RM CPU mappings are identity/physical, so the Copy Engine (which
 * accepts raw physical addresses) stages external buffers in and out.
 */
#include "gpuos_host.h"
#include "nv.h"
#include "nv-kernel-rmapi-ops.h"
#include "gb10_compute.h"
#include "gb10_smoke_cubin.h"
#include "class/cl003e.h"
#include "class/cl0002.h"
#include "class/cl0070.h"
#include "class/clca6f.h"
#include "class/clcab5.h"
#include "class/clcdc0.h"
#include "class/clcec0.h"
#include "class/clc9b5.h"
#include "class/clc0b5sw.h"
#include "class/clc8b5.h"
#include "class/clc96f.h"
#include "alloc/alloc_channel.h"
#include "ctrl/ctrla06f/ctrla06fgpfifo.h"
#include "ctrl/ctrlc36f.h"
#include "ctrl/ctrl0080/ctrl0080gpu.h"
#include "ctrl/ctrl2080/ctrl2080gr.h"
#include "class/clc361.h"
#include "class/clc661.h"
#include "class/cl2080_notification.h"
#include "cubin.h"
#include <string.h>
#include <stdio.h>
#include <ewoksys/syscall.h>
#include <ewoksys/kernel_tic.h>

extern int nv_printf(unsigned int level, const char *fmt, ...);
extern int usleep(unsigned int usec);

#define GB10_CB0_OFF        0x200u
#define GB10_QMD_PAGE       0x1000u
#define GB10_QMD_SLOTS      128
#define GB10_PB_BASE        0x4000u
#define GB10_PB_STRIDE      0x180u
#define GB10_SHARED_WINDOW  0x000000fe00000000ULL
#define GB10_LOCAL_WINDOW   0x000000ff00000000ULL
#define GB10_CEC0_SET_OBJECT                         0x0000u
#define GB10_CEC0_SET_SHADER_SHARED_MEMORY_WINDOW_A  0x02a0u
#define GB10_CEC0_SEND_PCAS_A                        0x02b4u
#define GB10_CEC0_SEND_SIGNALING_PCAS2_B             0x02c0u
#define GB10_CEC0_SET_SHADER_LOCAL_MEMORY_NON_THROTTLED_A 0x02e4u
#define GB10_CEC0_SET_SHADER_LOCAL_MEMORY_A          0x0790u
#define GB10_CEC0_SET_SHADER_LOCAL_MEMORY_WINDOW_A   0x07b0u
#define GB10_CEC0_INVALIDATE_SHADER_CACHES_NO_WFI    0x1698u

#define GB10_MAX_PROGS 16
#define GB10_MAX_BUFS  64

typedef struct {
    int used;
    struct cubin_image img;
    uint8_t *cubin;
    uint32_t size;
    NvHandle hImg;
    NvU64 img_cpu, img_gva;
} gb10_prog_t;

typedef struct {
    int used;
    NvHandle hMem;
    NvU64 cpu, gva, size;
} gb10_buf_t;

typedef struct {
    nvidia_stack_t *sp;
    nv_state_t *nv;
    int ready, wedged, put, first;
    NvHandle hVa, hFifo, hUserD, hErrMem, hErrDma, hChan, hComp, hUm, hSema;
    NvU64 fifo_cpu, fifo_va, userd_cpu, err_cpu, sema_cpu, sema_va, umva;
    NvHandle hQmd;
    NvU64 qmd_cpu, qmd_gva;
    int qslot, outstanding;
    int inv_pending;    /* shader caches must be invalidated before next launch */
    NvU32 last_payload;
    NvHandle hLmem;
    NvU64 lmem_cpu, lmem_gva, lmem_size, per_tpc;
    NvU32 token, seq;
    NvU32 sm_version, gpcs, tpc_per_gpc, sm_per_tpc, warps_per_sm;
    NvU32 sass_version;
} gb10_dev_t;

static gb10_dev_t g_dev;
static gb10_prog_t g_progs[GB10_MAX_PROGS];
static gb10_buf_t g_bufs[GB10_MAX_BUFS];

static NvU32 gb10_mhdr(NvU32 sub, NvU32 addr, NvU32 cnt)
{
    return (1u << 29) | ((addr >> 2) & 0xfffu) |
           ((sub & 7u) << 13) | ((cnt & 0x1fffu) << 16);
}

static void gb10_qmd_set(NvU32 *q, unsigned hi, unsigned lo, NvU64 v)
{
    unsigned width = hi - lo + 1;
    unsigned word, bit, n;
    NvU32 mask;
    if (width < 64)
        v &= (1ULL << width) - 1;
    word = lo >> 5; bit = lo & 31;
    n = 32 - bit;
    if (n > width) n = width;
    mask = (n == 32) ? 0xFFFFFFFFu : ((1u << n) - 1);
    q[word] = (q[word] & ~(mask << bit)) | ((NvU32)v << bit);
    if (width > n) {
        unsigned rem = width - n;
        NvU32 m2 = (rem == 32) ? 0xFFFFFFFFu : ((1u << rem) - 1);
        q[word + 1] = (q[word + 1] & ~m2) | (NvU32)(v >> n);
    }
}

static void gb10_qmd_init_const(NvU32 *qmd)
{
    NvU32 *cb0 = qmd + (GB10_CB0_OFF >> 2);
    gb10_qmd_set(qmd, 455, 448, g_dev.sass_version);
    gb10_qmd_set(qmd, 511, 480, (NvU32)g_dev.sema_va);
    gb10_qmd_set(qmd, 536, 512, (NvU32)(g_dev.sema_va >> 32) & 0x1ffffffu);
    cb0[188] = (NvU32)GB10_SHARED_WINDOW;
    cb0[189] = (NvU32)(GB10_SHARED_WINDOW >> 32);
    cb0[190] = (NvU32)GB10_LOCAL_WINDOW;
    cb0[191] = (NvU32)(GB10_LOCAL_WINDOW >> 32);
    cb0[223] = 0xfffdc0;
}

static NvU32 gb10_gr_info(nvidia_stack_t *sp, nv_state_t *nv, NvU32 index)
{
    NV2080_CTRL_GR_INFO info;
    NV2080_CTRL_GR_GET_INFO_PARAMS p;
    memset(&info, 0, sizeof(info));
    info.index = index;
    memset(&p, 0, sizeof(p));
    p.grInfoListSize = 1;
    p.grInfoList = NV_PTR_TO_NvP64(&info);
    if (rm_do_control(sp, nv, nv->rmapi.hSubDevice,
                NV2080_CTRL_CMD_GR_GET_INFO, &p, sizeof(p)) != NV_OK)
        return 0;
    return info.data;
}

static int gb10_map_obj(NvHandle hObj, NvU64 len, NvU64 *cpu, NvU64 *gva)
{
    NV_STATUS st = rm_alloc_mem(g_dev.sp, g_dev.nv, hObj, len,
            (NvU32)(1u << 19), cpu);
    if (st != NV_OK) {
        nv_printf(0, "[gpud] cc alloc h=%x len=0x%llx st=0x%x\n",
                hObj, (unsigned long long)len, st);
        return -1;
    }
    st = rm_do_map_dma(g_dev.sp, g_dev.nv, g_dev.hVa, hObj, len, gva);
    if (st != NV_OK) {
        nv_printf(0, "[gpud] cc map h=%x len=0x%llx st=0x%x\n",
                hObj, (unsigned long long)len, st);
        return -1;
    }
    return 0;
}

int gb10_compute_init(nvidia_stack_t *sp, nv_state_t *nv)
{
    gb10_dev_t *c = &g_dev;
    NV_STATUS st;
    if (c->ready)
        return 0;
    memset(c, 0, sizeof(*c));
    c->inv_pending = 1;
    c->sp = sp; c->nv = nv;
    c->hVa = 0x00C0FC00u; c->hFifo = 0x00C0FC01u; c->hUserD = 0x00C0FC02u;
    c->hErrMem = 0x00C0FC03u; c->hErrDma = 0x00C0FC04u;
    c->hChan = 0x00C0FC10u; c->hComp = 0x00C0FC11u;
    c->hUm = 0x00C0FC12u; c->hSema = 0x00C0FC13u;
    c->hQmd = 0x00C0FC14u; c->hLmem = 0x00C0FC15u;

    c->gpcs = gb10_gr_info(sp, nv, NV2080_CTRL_GR_INFO_INDEX_LITTER_NUM_GPCS);
    c->tpc_per_gpc = gb10_gr_info(sp, nv, NV2080_CTRL_GR_INFO_INDEX_LITTER_NUM_TPC_PER_GPC);
    c->sm_per_tpc = gb10_gr_info(sp, nv, NV2080_CTRL_GR_INFO_INDEX_LITTER_NUM_SM_PER_TPC);
    c->warps_per_sm = gb10_gr_info(sp, nv, NV2080_CTRL_GR_INFO_INDEX_MAX_WARPS_PER_SM);
    c->sm_version = gb10_gr_info(sp, nv, NV2080_CTRL_GR_INFO_INDEX_SM_VERSION);
    c->sass_version = ((c->sm_version & 0xf00u) >> 4) | (c->sm_version & 0xfu);
    nv_printf(0, "[gpud] cc gr sm_ver=0x%x sass=0x%x gpcs=%u tpc=%u sm/tpc=%u warps=%u\n",
            c->sm_version, c->sass_version, c->gpcs, c->tpc_per_gpc,
            c->sm_per_tpc, c->warps_per_sm);
    if (c->gpcs == 0 || c->tpc_per_gpc == 0 || c->sm_per_tpc == 0 ||
        c->warps_per_sm == 0 || c->sm_version == 0)
        return -1;

    {
        NV_MEMORY_VIRTUAL_ALLOCATION_PARAMS vap;
        memset(&vap, 0, sizeof(vap));
        st = rm_alloc_obj(sp, nv, nv->rmapi.hDevice, c->hVa,
                NV01_MEMORY_VIRTUAL, &vap, sizeof(vap));
        if (st != NV_OK) { nv_printf(0, "[gpud] cc vaspace st=0x%x\n", st); return -1; }
    }
    if (rm_alloc_mem(sp, nv, c->hFifo, 0x10000, (NvU32)(1u << 19), &c->fifo_cpu) != NV_OK ||
        rm_do_map_dma(sp, nv, c->hVa, c->hFifo, 0x10000, &c->fifo_va) != NV_OK ||
        rm_alloc_mem(sp, nv, c->hUserD, 0x1000, (NvU32)(1u << 19), &c->userd_cpu) != NV_OK ||
        rm_alloc_mem(sp, nv, c->hErrMem, 0x1000, (NvU32)(1u << 19), &c->err_cpu) != NV_OK) {
        nv_printf(0, "[gpud] cc fifo mem failed\n");
        return -1;
    }
    {
        NV_CONTEXT_DMA_ALLOCATION_PARAMS ctxp;
        memset(&ctxp, 0, sizeof(ctxp));
        ctxp.hSubDevice = nv->rmapi.hSubDevice;
        ctxp.hMemory = c->hErrMem;
        ctxp.flags = (NvU32)((1u << 20) | (1u << 29));
        ctxp.offset = 0; ctxp.limit = 0xFFF;
        st = rm_alloc_obj(sp, nv, nv->rmapi.hDevice, c->hErrDma,
                NV01_CONTEXT_DMA, &ctxp, sizeof(ctxp));
        if (st != NV_OK) { nv_printf(0, "[gpud] cc errctx st=0x%x\n", st); return -1; }
    }
    if (rm_alloc_mem(sp, nv, c->hSema, 0x1000, (NvU32)(1u << 19), &c->sema_cpu) != NV_OK ||
        rm_do_map_dma(sp, nv, c->hVa, c->hSema, 0x1000, &c->sema_va) != NV_OK) {
        nv_printf(0, "[gpud] cc sema mem failed\n");
        return -1;
    }
    if (gb10_map_obj(c->hQmd, (NvU64)GB10_QMD_SLOTS * GB10_QMD_PAGE,
                &c->qmd_cpu, &c->qmd_gva) != 0)
        return -1;
    memset((void *)(uintptr_t)c->qmd_cpu, 0,
           (size_t)GB10_QMD_SLOTS * (size_t)GB10_QMD_PAGE);
    {
        int qi;
        for (qi = 0; qi < GB10_QMD_SLOTS; qi++)
            gb10_qmd_init_const((NvU32 *)(uintptr_t)(
                c->qmd_cpu + (NvU64)qi * GB10_QMD_PAGE));
    }
    {
        /* local memory carveout: 0x300 bytes/thread so kernels compiled with
         * a register cap (small per-thread spill stack) still fit the
         * warps*sm_per_tpc worst-case reservation */
        NvU32 slm = 0x300u;
        NvU64 per_sm = ((NvU64)slm * 32u + 0x1ffu) & ~0x1ffULL;
        NvU64 per_tpc = (per_sm * c->warps_per_sm * c->sm_per_tpc + 0x7fffu) & ~0x7fffULL;
        NvU64 total;
        if (per_tpc == 0) per_tpc = 0x8000;
        total = per_tpc * c->tpc_per_gpc * c->gpcs;
        if (gb10_map_obj(c->hLmem, total, &c->lmem_cpu, &c->lmem_gva) != 0) {
            nv_printf(0, "[gpud] cc lmem alloc failed (0x%llx)\n", (unsigned long long)total);
            return -1;
        }
        c->per_tpc = per_tpc;
        c->lmem_size = total;
    }
    {
        NV_CHANNEL_ALLOC_PARAMS chp;
        memset(&chp, 0, sizeof(chp));
        chp.hObjectError = c->hErrDma;
        chp.hObjectBuffer = c->hVa;
        chp.hVASpace = 0;
        chp.gpFifoOffset = c->fifo_va;
        chp.gpFifoEntries = 0x100;
        chp.hUserdMemory[0] = c->hUserD;
        chp.userdOffset[0] = 0;
        chp.engineType = NV2080_ENGINE_TYPE_GRAPHICS;
        st = rm_alloc_obj(sp, nv, nv->rmapi.hDevice, c->hChan,
                BLACKWELL_CHANNEL_GPFIFO_B, &chp, sizeof(chp));
        if (st != NV_OK) { nv_printf(0, "[gpud] cc chan st=0x%x\n", st); return -1; }
    }
    st = rm_alloc_obj(sp, nv, c->hChan, c->hComp, BLACKWELL_COMPUTE_B, NULL, 0);
    if (st != NV_OK) { nv_printf(0, "[gpud] cc comp st=0x%x\n", st); return -1; }
    {
        NVA06F_CTRL_BIND_PARAMS bp;
        NVA06F_CTRL_GPFIFO_SCHEDULE_PARAMS spm;
        memset(&bp, 0, sizeof(bp));
        bp.engineType = NV2080_ENGINE_TYPE_GRAPHICS;
        st = rm_do_control(sp, nv, c->hChan, NVA06F_CTRL_CMD_BIND, &bp, sizeof(bp));
        if (st != NV_OK) { nv_printf(0, "[gpud] cc bind st=0x%x\n", st); return -1; }
        memset(&spm, 0, sizeof(spm));
        spm.bEnable = NV_TRUE;
        st = rm_do_control(sp, nv, c->hChan, NVA06F_CTRL_CMD_GPFIFO_SCHEDULE, &spm, sizeof(spm));
        if (st != NV_OK) { nv_printf(0, "[gpud] cc sched st=0x%x\n", st); return -1; }
    }
    {
        NVC36F_CTRL_GPFIFO_SET_WORK_SUBMIT_TOKEN_NOTIF_INDEX_PARAMS tip;
        NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN_PARAMS tpk;
        memset(&tip, 0, sizeof(tip));
        tip.index = NV_CHANNELGPFIFO_NOTIFICATION_TYPE__SIZE_1;
        (void)rm_do_control(sp, nv, c->hChan,
                NVC36F_CTRL_CMD_GPFIFO_SET_WORK_SUBMIT_TOKEN_NOTIF_INDEX, &tip, sizeof(tip));
        memset(&tpk, 0, sizeof(tpk));
        st = rm_do_control(sp, nv, c->hChan,
                NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN, &tpk, sizeof(tpk));
        c->token = tpk.workSubmitToken;
        if (st != NV_OK || c->token == 0) {
            nv_printf(0, "[gpud] cc token st=0x%x\n", st); return -1;
        }
    }
    {
        NV_HOPPER_USERMODE_A_PARAMS hup;
        memset(&hup, 0, sizeof(hup));
        hup.bBar1Mapping = NV_FALSE;
        hup.bPriv = NV_FALSE;
        st = rm_alloc_obj(sp, nv, nv->rmapi.hSubDevice, c->hUm,
                HOPPER_USERMODE_A, &hup, sizeof(hup));
        if (st == NV_OK)
            st = rm_do_map_memory(sp, nv, nv->rmapi.hSubDevice, c->hUm,
                    NVC361_NV_USERMODE__SIZE, &c->umva);
        if (st != NV_OK || c->umva == 0) {
            nv_printf(0, "[gpud] cc usermode st=0x%x\n", st); return -1;
        }
    }
    *(volatile NvU32 *)(uintptr_t)c->sema_cpu = 0;
    c->put = 0; c->first = 1; c->seq = 0;
    c->qslot = 0; c->outstanding = 0; c->last_payload = 0;
    c->ready = 1;
    nv_printf(0, "[gpud] cc ready qmd_gva=0x%llx lmem=0x%llx/%llu\n",
            (unsigned long long)c->qmd_gva, (unsigned long long)c->lmem_gva,
            (unsigned long long)c->lmem_size);
    (void)gb10_pgl_init();
    return 0;
}

int gb10_buf_alloc(uint64_t size)
{
    int id;
    gb10_buf_t *b;
    uint64_t sz = (size + 0xfffULL) & ~0xfffULL;
    if (!g_dev.ready || sz == 0)
        return -1;
    for (id = 0; id < GB10_MAX_BUFS; id++)
        if (!g_bufs[id].used)
            break;
    if (id == GB10_MAX_BUFS)
        return -1;
    b = &g_bufs[id];
    memset(b, 0, sizeof(*b));
    b->hMem = 0x00C0FC80u + (NvHandle)id;
    if (gb10_map_obj(b->hMem, sz, &b->cpu, &b->gva) != 0)
        return -1;
    b->size = sz;
    b->used = 1;
    return id;
}

int gb10_buf_free(int id)
{
    gb10_buf_t *b;
    if (id < 0 || id >= GB10_MAX_BUFS || !g_bufs[id].used)
        return -1;
    b = &g_bufs[id];
    (void)rm_do_unmap_dma(g_dev.sp, g_dev.nv, g_dev.hVa, b->hMem, b->gva, b->size);
    (void)rm_free_obj(g_dev.sp, g_dev.nv, b->hMem);
    memset(b, 0, sizeof(*b));
    return 0;
}

void *gb10_buf_cpu(int id)
{
    if (id < 0 || id >= GB10_MAX_BUFS || !g_bufs[id].used)
        return NULL;
    return (void *)(uintptr_t)g_bufs[id].cpu;
}

uint64_t gb10_buf_gva(int id)
{
    if (id < 0 || id >= GB10_MAX_BUFS || !g_bufs[id].used)
        return 0;
    return g_bufs[id].gva;
}

int gb10_buf_upload(int id, uint32_t off, uint64_t phys, uint32_t len)
{
    gb10_buf_t *b;
    if (id < 0 || id >= GB10_MAX_BUFS || !g_bufs[id].used || len == 0)
        return -1;
    b = &g_bufs[id];
    if ((uint64_t)off + len > b->size)
        return -1;
    __asm__ volatile("dsb sy" ::: "memory");
    return gpuos_gpu_copy_phys(phys, b->cpu + off, (NvU64)len);
}

int gb10_buf_download(int id, uint32_t off, uint64_t phys, uint32_t len)
{
    gb10_buf_t *b;
    if (id < 0 || id >= GB10_MAX_BUFS || !g_bufs[id].used || len == 0)
        return -1;
    b = &g_bufs[id];
    if ((uint64_t)off + len > b->size)
        return -1;
    return gpuos_gpu_copy_phys(b->cpu + off, phys, (NvU64)len);
}

int gb10_prog_load(const void *cubin, uint32_t size)
{
    int h, i;
    gb10_prog_t *p;
    struct cubin_image img;
    uint32_t off_max = 0;
    if (!g_dev.ready || cubin == NULL || size < 64)
        return -1;
    if (cubin_parse(&img, cubin, (size_t)size) != KUBIN_OK || img.nkernels < 1)
        return -1;
    if (cubin_needs_relocation(&img))
        return -1;
    for (i = 0; i < img.nkernels; i++) {
        const struct cubin_kernel *k = &img.kernels[i];
        uint32_t end = (uint32_t)(k->text - (const uint8_t *)cubin) + k->text_size;
        if (end > off_max)
            off_max = end;
    }
    if (off_max > 0x400000u)
        return -1;
    for (h = 0; h < GB10_MAX_PROGS; h++)
        if (!g_progs[h].used)
            break;
    if (h == GB10_MAX_PROGS)
        return -1;
    p = &g_progs[h];
    memset(p, 0, sizeof(*p));
    p->cubin = (uint8_t *)gpuos_alloc((gpuos_size_t)size);
    if (p->cubin == NULL)
        return -1;
    memcpy(p->cubin, cubin, size);
    p->size = size;
    p->hImg = 0x00C0FC40u + (NvHandle)h;
    if (cubin_parse(&p->img, p->cubin, (size_t)size) != KUBIN_OK) {
        gpuos_free(p->cubin);
        return -1;
    }
    {
        uint64_t alloc_sz = ((uint64_t)size + 0x1fffULL) & ~0xfffULL;
        if (gb10_map_obj(p->hImg, alloc_sz, &p->img_cpu, &p->img_gva) != 0) {
            gpuos_free(p->cubin);
            return -1;
        }
        memset((void *)(uintptr_t)p->img_cpu, 0, (size_t)alloc_sz);
        memcpy((void *)(uintptr_t)p->img_cpu, p->cubin, size);
        __asm__ volatile("dsb sy" ::: "memory");
        p->used = 1;
        g_dev.inv_pending = 1;
    }
    return h;
}

int gb10_prog_free(int handle)
{
    gb10_prog_t *p;
    if (handle < 0 || handle >= GB10_MAX_PROGS || !g_progs[handle].used)
        return -1;
    p = &g_progs[handle];
    if (p->img_gva != 0) {
        uint64_t alloc_sz = ((uint64_t)(p->size + 0x1fffULL)) & ~0xfffULL;
        (void)rm_do_unmap_dma(g_dev.sp, g_dev.nv, g_dev.hVa, p->hImg,
                p->img_gva, alloc_sz);
        (void)rm_free_obj(g_dev.sp, g_dev.nv, p->hImg);
    }
    gpuos_free(p->cubin);
    memset(p, 0, sizeof(*p));
    g_dev.inv_pending = 1;
    return 0;
}

int gb10_kernel_find(int handle, const char *name)
{
    gb10_prog_t *p;
    int i;
    if (handle < 0 || handle >= GB10_MAX_PROGS || !g_progs[handle].used ||
        name == NULL)
        return -1;
    p = &g_progs[handle];
    for (i = 0; i < p->img.nkernels; i++)
        if (strcmp(p->img.kernels[i].name, name) == 0)
            return i;
    return -1;
}

static int gb10_wait_sema(NvU32 payload)
{
    gb10_dev_t *c = &g_dev;
    volatile NvU32 *sema = (volatile NvU32 *)(uintptr_t)c->sema_cpu;
    uint64_t t0, t;
    uint32_t n = 0;
    if (kernel_tic_nsec(&t0) != 0)
        t0 = kernel_tic_ms(0) * 1000000ULL;
    for (;;) {
        if (*sema == payload)
            return 0;
        if ((++n & 0x3ffu) == 0) {
            if (kernel_tic_nsec(&t) != 0)
                t = kernel_tic_ms(0) * 1000000ULL;
            if (t - t0 > 3000000000ULL)
                return -1;
        }
    }
}

int gb10_compute_wait(uint32_t payload)
{
    int r = gb10_wait_sema((NvU32)payload);
    if (r != 0) {
        volatile NvNotification *en = (volatile NvNotification *)(uintptr_t)g_dev.err_cpu;
        nv_printf(0, "[gpud] cc wait timeout want=0x%x got=0x%x err=0x%x/0x%x st=0x%x\n",
                (unsigned)payload,
                (unsigned)*(volatile NvU32 *)(uintptr_t)g_dev.sema_cpu,
                (unsigned)en->info32, (unsigned)en->info16, (unsigned)en->status);
        g_dev.wedged = 1;
    }
    return r;
}

int gb10_compute_flush(void);

static int gb10_compute_submit_impl(int prog, int kernel, const uint32_t grid[3],
        const uint32_t block[3], int nargs, const uint64_t *argv)
{
    gb10_dev_t *c = &g_dev;
    gb10_prog_t *p;
    const struct cubin_kernel *k;
    NvU32 *qmd, *cb0;
    NvU32 cb0_sz, slm, shmem, smem_cfg, payload, nw = 0;
    NvU64 prog_gva, cbg;
    volatile NvU32 *pb;
    int i;

    if (!c->ready || c->wedged)
        return -1;
    if (prog < 0 || prog >= GB10_MAX_PROGS || !g_progs[prog].used ||
        kernel < 0 || kernel >= g_progs[prog].img.nkernels)
        return -1;
    p = &g_progs[prog];
    k = &p->img.kernels[kernel];
    if (grid[0] == 0 || grid[1] == 0 || grid[2] == 0 ||
        block[0] == 0 || block[1] == 0 || block[2] == 0 ||
        block[0] * block[1] * block[2] > 1024)
        return -1;
    if (nargs < k->nparams)
        return -1;
    for (i = 0; i < k->nparams; i++)
        if (k->params[i].size > 8)
            return -1;

    slm = (NvU32)((k->min_stack + 0x240u + 31u) & ~31u);
    {
        NvU64 per_sm = ((NvU64)slm * 32u + 0x1ffu) & ~0x1ffULL;
        NvU64 per_tpc = (per_sm * c->warps_per_sm * c->sm_per_tpc + 0x7fffu) & ~0x7fffULL;
        if (per_tpc == 0) per_tpc = 0x8000;
        if (per_tpc > c->per_tpc) {
            nv_printf(0, "[gpud] cc kernel %s needs slm 0x%x > lmem\n",
                    k->name, slm);
            return -1;
        }
    }
    shmem = (k->shared_size + 127u) & ~127u;
    cb0_sz = k->cbank[0].size;
    if (cb0_sz < (NvU32)k->param_base + k->param_total)
        cb0_sz = (NvU32)k->param_base + k->param_total;
    cb0_sz = (cb0_sz + 0xffu) & ~0xffu;
    if (cb0_sz > GB10_QMD_PAGE - GB10_CB0_OFF)
        return -1;

    if (c->outstanding >= GB10_QMD_SLOTS - 8) {
        if (gb10_compute_flush() != 0)
            return -1;
    }
    int slot = c->qslot;
    NvU64 qmd_gva_slot = c->qmd_gva + (NvU64)slot * GB10_QMD_PAGE;
    qmd = (NvU32 *)(uintptr_t)(c->qmd_cpu + (NvU64)slot * GB10_QMD_PAGE);
    cb0 = (NvU32 *)(uintptr_t)((uint8_t *)(uintptr_t)qmd + GB10_CB0_OFF);
    cb0[216] = block[0]; cb0[217] = block[1]; cb0[218] = block[2];
    cb0[220] = grid[0];  cb0[221] = grid[1];  cb0[222] = grid[2];
    for (i = 0; i < k->nparams; i++) {
        const struct cubin_param *cp = &k->params[i];
        uint64_t v;
        uint8_t *dst;
        if (cp->size == 0)
            continue;
        v = argv[i];
        if (v & 0x8000000000000000ULL) {
            int bid = (int)((v >> 32) & 0x7fffffffULL);
            uint32_t off = (uint32_t)(v & 0xffffffffULL);
            if (bid < 0 || bid >= GB10_MAX_BUFS || !g_bufs[bid].used)
                return -1;
            v = g_bufs[bid].gva + off;
        }
        dst = (uint8_t *)cb0 + k->param_base + cp->offset;
        memcpy(dst, &v, cp->size);
    }

    prog_gva = p->img_gva + (uint64_t)(k->text - p->cubin);
    cbg = qmd_gva_slot + GB10_CB0_OFF;
    gb10_qmd_set(qmd, 471, 468, 5);
    gb10_qmd_set(qmd, 467, 464, 0);
    gb10_qmd_set(qmd, 153, 151, 2);
    gb10_qmd_set(qmd, 149, 144, 0x1f);
    gb10_qmd_set(qmd, 1136, 1128, k->reg_count);
    gb10_qmd_set(qmd, 1162, 1152, shmem >> 7);
    gb10_qmd_set(qmd, 1199, 1184, slm >> 4);
    gb10_qmd_set(qmd, 1215, 1200, 0);
    gb10_qmd_set(qmd, 456, 456, 1);
    gb10_qmd_set(qmd, 457, 457, 1);
    gb10_qmd_set(qmd, 1141, 1137, 1);
    gb10_qmd_set(qmd, 625, 624, 1);
    gb10_qmd_set(qmd, 1859, 1859, 1);
    smem_cfg = (shmem <= 32768u ? 32768u : (shmem <= 65536u ? 65536u : 102400u)) / 4096u + 1u;
    gb10_qmd_set(qmd, 1168, 1163, smem_cfg);
    gb10_qmd_set(qmd, 1174, 1169, 0x1a);
    gb10_qmd_set(qmd, 1180, 1175, smem_cfg);
    gb10_qmd_set(qmd, 1085, 1077,
            (k->text_size >> 8) < 0x1ff ? (k->text_size >> 8) : 0x1ff);
    gb10_qmd_set(qmd, 1103, 1088, block[0]);
    gb10_qmd_set(qmd, 1119, 1104, block[1]);
    gb10_qmd_set(qmd, 1127, 1120, block[2]);
    gb10_qmd_set(qmd, 1279, 1248, grid[0]);
    gb10_qmd_set(qmd, 1295, 1280, grid[1]);
    gb10_qmd_set(qmd, 1327, 1312, grid[2]);
    gb10_qmd_set(qmd, 1055, 1024, (prog_gva >> 4) & 0xffffffffULL);
    gb10_qmd_set(qmd, 1076, 1056, (prog_gva >> 4) >> 32);
    gb10_qmd_set(qmd, 1919, 1888, (prog_gva >> 8) & 0xffffffffULL);
    gb10_qmd_set(qmd, 1936, 1920, (prog_gva >> 8) >> 32);
    gb10_qmd_set(qmd, 1375, 1344, (cbg >> 6) & 0xffffffffULL);
    gb10_qmd_set(qmd, 1394, 1376, (cbg >> 6) >> 32);
    gb10_qmd_set(qmd, 1407, 1395, cb0_sz >> 4);
    gb10_qmd_set(qmd, 1856, 1856, 1);
    gb10_qmd_set(qmd, 472, 472, 1);
    gb10_qmd_set(qmd, 473, 473, 1);
    gb10_qmd_set(qmd, 474, 474, 1);
    gb10_qmd_set(qmd, 475, 475, 1);
    gb10_qmd_set(qmd, 476, 476, 1);
    gb10_qmd_set(qmd, 477, 477, 1);
    payload = ++c->seq;
    if (payload == 0) payload = ++c->seq;
    gb10_qmd_set(qmd, 288, 288, 1);
    gb10_qmd_set(qmd, 290, 289, 2);
    gb10_qmd_set(qmd, 291, 291, 1);
    gb10_qmd_set(qmd, 575, 544, payload);
    gb10_qmd_set(qmd, 607, 576, 0);

    pb = (volatile NvU32 *)(uintptr_t)(c->fifo_cpu + GB10_PB_BASE +
            (NvU64)slot * GB10_PB_STRIDE);
    pb[nw++] = gb10_mhdr(1, GB10_CEC0_SET_OBJECT, 1); pb[nw++] = BLACKWELL_COMPUTE_B;
    pb[nw++] = gb10_mhdr(1, GB10_CEC0_SET_SHADER_LOCAL_MEMORY_WINDOW_A, 2);
    pb[nw++] = (NvU32)(GB10_LOCAL_WINDOW >> 32); pb[nw++] = (NvU32)GB10_LOCAL_WINDOW;
    pb[nw++] = gb10_mhdr(1, GB10_CEC0_SET_SHADER_SHARED_MEMORY_WINDOW_A, 2);
    pb[nw++] = (NvU32)(GB10_SHARED_WINDOW >> 32); pb[nw++] = (NvU32)GB10_SHARED_WINDOW;
    pb[nw++] = gb10_mhdr(1, GB10_CEC0_SET_SHADER_LOCAL_MEMORY_A, 2);
    pb[nw++] = (NvU32)(c->lmem_gva >> 32); pb[nw++] = (NvU32)c->lmem_gva;
    pb[nw++] = gb10_mhdr(1, GB10_CEC0_SET_SHADER_LOCAL_MEMORY_NON_THROTTLED_A, 3);
    pb[nw++] = (NvU32)(c->per_tpc >> 32); pb[nw++] = (NvU32)c->per_tpc; pb[nw++] = 0xff;
    if (c->inv_pending) {
        pb[nw++] = gb10_mhdr(1, GB10_CEC0_INVALIDATE_SHADER_CACHES_NO_WFI, 1);
        pb[nw++] = (1u << 0) | (1u << 4) | (1u << 12);
        c->inv_pending = 0;
    }
    pb[nw++] = gb10_mhdr(1, GB10_CEC0_SEND_PCAS_A, 1);
    pb[nw++] = (NvU32)(qmd_gva_slot >> 8);
    pb[nw++] = gb10_mhdr(1, GB10_CEC0_SEND_SIGNALING_PCAS2_B, 1);
    pb[nw++] = 9;

    {
        volatile NvU32 *gpf = (volatile NvU32 *)(uintptr_t)c->fifo_cpu;
        volatile NvU32 *ud = (volatile NvU32 *)(uintptr_t)c->userd_cpu;
        volatile NvU32 *db = (volatile NvU32 *)(uintptr_t)(c->umva + 0x90);
        NvU64 pb_gpu = c->fifo_va + GB10_PB_BASE + (NvU64)slot * GB10_PB_STRIDE;
        NvU32 put = (NvU32)c->put, next;
        if (c->first) {
            gpf[put * 2] = 0; gpf[put * 2 + 1] = 4;
            gpf[(put + 1) * 2] = 0; gpf[(put + 1) * 2 + 1] = 0;
            put = (put + 2) & 0xff;
            c->first = 0;
        }
        gpf[put * 2] = (NvU32)(pb_gpu & 0xffffffffULL);
        gpf[put * 2 + 1] = (NvU32)((pb_gpu >> 32) & 0xff) | ((nw << 10) & 0x7ffffc00u);
        gpf[(put + 1) * 2] = 0; gpf[(put + 1) * 2 + 1] = 0;
        next = (put + 2) & 0xff;
        c->put = (int)next;
        ud[0x8c / 4] = next;
        __asm__ volatile("dsb sy" ::: "memory");
        *db = c->token;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    c->qslot = (slot + 1) % GB10_QMD_SLOTS;
    c->outstanding++;
    c->last_payload = payload;
    return (int)payload;
}

int gb10_compute_flush(void)
{
    gb10_dev_t *c = &g_dev;
    if (!c->ready)
        return -1;
    if (c->outstanding == 0)
        return 0;
    if (gb10_wait_sema(c->last_payload) != 0) {
        volatile NvNotification *en =
                (volatile NvNotification *)(uintptr_t)c->err_cpu;
        nv_printf(0, "[gpud] cc flush timeout want=0x%x got=0x%x out=%d "
                "err=0x%x/0x%x st=0x%x\n",
                (unsigned)c->last_payload,
                (unsigned)*(volatile NvU32 *)(uintptr_t)c->sema_cpu,
                c->outstanding,
                c->err_cpu ? (unsigned)en->info32 : 0u,
                c->err_cpu ? (unsigned)en->info16 : 0u,
                c->err_cpu ? (unsigned)en->status : 0u);
        c->wedged = 1;
        return -1;
    }
    c->outstanding = 0;
    return 0;
}

int gb10_compute_async(int prog, int kernel, const uint32_t grid[3],
        const uint32_t block[3], int nargs, const uint64_t *argv)
{
    int r = gb10_compute_submit_impl(prog, kernel, grid, block, nargs, argv);
    return r < 0 ? -1 : 0;
}

int gb10_compute_launch_slot(int prog, int kernel, const uint32_t grid[3],
        const uint32_t block[3], int nargs, const uint64_t *argv)
{
    int r = gb10_compute_submit_impl(prog, kernel, grid, block, nargs, argv);
    if (r < 0)
        return r;
    if (gb10_wait_sema((NvU32)r) != 0) {
        g_dev.wedged = 1;
        return -1;
    }
    g_dev.outstanding = 0;
    return r;
}

int gb10_compute_launch(int prog, int kernel, const uint32_t grid[3],
        const uint32_t block[3], int nargs, const uint64_t *argv)
{
    int r = gb10_compute_launch_slot(prog, kernel, grid, block, nargs, argv);
    return r < 0 ? -1 : 0;
}

int gpuos_rm_compute_test(nvidia_stack_t *sp, nv_state_t *nv)
{
    int prog, k, bsrc, bdst, match = 0, i;
    const NvHandle hExt = 0x00C0FC30u, hExt2 = 0x00C0FC31u;
    NvU64 ext_cpu = 0, ext2_cpu = 0;
    volatile NvU32 *es, *ed;
    const uint32_t g[3] = { 4, 1, 1 }, blk[3] = { 256, 1, 1 };
    uint64_t args[4];
    int rc;
    if (gb10_compute_init(sp, nv) != 0) {
        nv_printf(0, "[gpud] cc init FAILED\n");
        return -1;
    }
    prog = gb10_prog_load(gb10_smoke_cubin, sizeof(gb10_smoke_cubin));
    if (prog < 0) { nv_printf(0, "[gpud] cc smoke prog load FAILED\n"); return -1; }
    k = gb10_kernel_find(prog, "vadd");
    if (k < 0) { nv_printf(0, "[gpud] cc smoke kernel missing\n"); return -1; }
    bsrc = gb10_buf_alloc(0x1000);
    bdst = gb10_buf_alloc(0x1000);
    if (bsrc < 0 || bdst < 0) { nv_printf(0, "[gpud] cc smoke buf FAILED\n"); return -1; }
    if (rm_alloc_mem(sp, nv, hExt, 0x1000, (NvU32)(1u << 19), &ext_cpu) != NV_OK ||
        rm_alloc_mem(sp, nv, hExt2, 0x1000, (NvU32)(1u << 19), &ext2_cpu) != NV_OK) {
        nv_printf(0, "[gpud] cc smoke ext alloc FAILED\n");
        return -1;
    }
    es = (volatile NvU32 *)(uintptr_t)ext_cpu;
    ed = (volatile NvU32 *)(uintptr_t)ext2_cpu;
    for (i = 0; i < 1024; i++) {
        es[i] = 0x3f800000u; /* 1.0f */
        ed[i] = 0xdeadbeefu;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    rc = gb10_buf_upload(bsrc, 0, ext_cpu, 0x1000);
    rc |= gb10_buf_upload(bdst, 0, ext2_cpu, 0x1000);
    if (rc != 0) { nv_printf(0, "[gpud] cc smoke upload rc=%d\n", rc); return -1; }
    args[0] = GB10_ARG_BUF(bsrc, 0);
    args[1] = GB10_ARG_BUF(bsrc, 0);
    args[2] = GB10_ARG_BUF(bdst, 0);
    args[3] = 1024;
    rc = gb10_compute_launch(prog, k, g, blk, 4, args);
    rc |= gb10_buf_download(bdst, 0, ext2_cpu, 0x1000);
    if (rc != 0) { nv_printf(0, "[gpud] cc smoke launch/download rc=%d\n", rc); return -1; }
    for (i = 0; i < 1024; i++)
        if (ed[i] == 0x40000000u)
            match++;
    nv_printf(0, "[gpud] cc smoke vadd match=%d/1024 out0=0x%x out1023=0x%x\n",
            match, (unsigned)ed[0], (unsigned)ed[1023]);
    gb10_buf_free(bsrc);
    gb10_buf_free(bdst);
    gb10_prog_free(prog);
    (void)rm_free_obj(sp, nv, hExt);
    (void)rm_free_obj(sp, nv, hExt2);
    return match == 1024 ? 0 : -1;
}
