#include "gpuos_host.h"
#include "nv.h"
#include "nv-kernel-rmapi-ops.h"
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
#include "ctrl/ctrl2080/ctrl2080thermal.h"
#include "class/clc361.h"
#include "class/clc661.h"
#include "class/cl2080_notification.h"
#include <string.h>
#include <stdio.h>
#include <ewoksys/syscall.h>
#include <ewoksys/kernel_tic.h>

extern void rm_kernel_rmapi_op(nvidia_stack_t *, void *);
extern int nv_printf(unsigned int level, const char *fmt, ...);
extern int usleep(unsigned int usec);

static void rmop_clr(nvidia_kernel_rmapi_ops_t *o)
{
    unsigned int i;
    for (i = 0; i < sizeof(*o); i++)
        ((char *)o)[i] = 0;
}

NV_STATUS rm_alloc_mem(nvidia_stack_t *sp, nv_state_t *nv,
        NvHandle hMem, NvU64 size, NvU32 flags, NvU64 *cpuva)
{
    nvidia_kernel_rmapi_ops_t o;
    rmop_clr(&o);
    o.op = NV01_ALLOC_MEMORY;
    o.params.allocMemory64.hRoot = nv->rmapi.hClient;
    o.params.allocMemory64.hObjectParent = nv->rmapi.hDevice;
    o.params.allocMemory64.hObjectNew = hMem;
    o.params.allocMemory64.hClass = NV01_MEMORY_SYSTEM;
    o.params.allocMemory64.flags = flags;
    o.params.allocMemory64.pMemory = NvP64_NULL;
    o.params.allocMemory64.limit = size - 1;
    rm_kernel_rmapi_op(sp, &o);
    if (cpuva != NULL)
        *cpuva = (NvU64)(uintptr_t)NvP64_VALUE(o.params.allocMemory64.pMemory);
    return o.params.allocMemory64.status;
}

NV_STATUS rm_free_obj(nvidia_stack_t *sp, nv_state_t *nv, NvHandle hObj)
{
    nvidia_kernel_rmapi_ops_t o;
    rmop_clr(&o);
    o.op = NV01_FREE;
    o.params.free.hRoot = nv->rmapi.hClient;
    o.params.free.hObjectParent = nv->rmapi.hDevice;
    o.params.free.hObjectOld = hObj;
    rm_kernel_rmapi_op(sp, &o);
    return o.params.free.status;
}

NV_STATUS rm_alloc_obj(nvidia_stack_t *sp, nv_state_t *nv,
        NvHandle hParent, NvHandle hObj, NvU32 hClass,
        void *parms, NvU32 parmsSize)
{
    nvidia_kernel_rmapi_ops_t o;
    rmop_clr(&o);
    o.op = NV04_ALLOC;
    o.params.alloc.hRoot = nv->rmapi.hClient;
    o.params.alloc.hObjectParent = hParent;
    o.params.alloc.hObjectNew = hObj;
    o.params.alloc.hClass = hClass;
    o.params.alloc.pAllocParms = NV_PTR_TO_NvP64(parms);
    o.params.alloc.paramsSize = parmsSize;
    rm_kernel_rmapi_op(sp, &o);
    return o.params.alloc.status;
}

NV_STATUS rm_do_control(nvidia_stack_t *sp, nv_state_t *nv,
        NvHandle hObj, NvU32 cmd, void *params, NvU32 paramsSize)
{
    nvidia_kernel_rmapi_ops_t o;
    rmop_clr(&o);
    o.op = NV04_CONTROL;
    o.params.control.hClient = nv->rmapi.hClient;
    o.params.control.hObject = hObj;
    o.params.control.cmd = cmd;
    o.params.control.params = NV_PTR_TO_NvP64(params);
    o.params.control.paramsSize = paramsSize;
    rm_kernel_rmapi_op(sp, &o);
    return o.params.control.status;
}

NV_STATUS rm_do_map_dma(nvidia_stack_t *sp, nv_state_t *nv,
        NvHandle hVa, NvHandle hMem, NvU64 length, NvU64 *gpu_va)
{
    nvidia_kernel_rmapi_ops_t o;
    rmop_clr(&o);
    o.op = NV04_MAP_MEMORY_DMA;
    o.params.mapMemoryDma.hClient = nv->rmapi.hClient;
    o.params.mapMemoryDma.hDevice = nv->rmapi.hDevice;
    o.params.mapMemoryDma.hDma = hVa;
    o.params.mapMemoryDma.hMemory = hMem;
    o.params.mapMemoryDma.offset = 0;
    o.params.mapMemoryDma.length = length;
    o.params.mapMemoryDma.flags = 0;
    o.params.mapMemoryDma.dmaOffset = 0;
    rm_kernel_rmapi_op(sp, &o);
    *gpu_va = o.params.mapMemoryDma.dmaOffset;
    return o.params.mapMemoryDma.status;
}

NV_STATUS rm_do_unmap_dma(nvidia_stack_t *sp, nv_state_t *nv,
        NvHandle hVa, NvHandle hMem, NvU64 gpu_va, NvU64 length)
{
    nvidia_kernel_rmapi_ops_t o;
    rmop_clr(&o);
    o.op = NV04_UNMAP_MEMORY_DMA;
    o.params.unmapMemoryDma.hClient = nv->rmapi.hClient;
    o.params.unmapMemoryDma.hDevice = nv->rmapi.hDevice;
    o.params.unmapMemoryDma.hDma = hVa;
    o.params.unmapMemoryDma.hMemory = hMem;
    o.params.unmapMemoryDma.flags = 0;
    o.params.unmapMemoryDma.dmaOffset = gpu_va;
    o.params.unmapMemoryDma.size = length;
    rm_kernel_rmapi_op(sp, &o);
    return o.params.unmapMemoryDma.status;
}

NV_STATUS rm_free_parent(nvidia_stack_t *sp, nv_state_t *nv,
        NvHandle hParent, NvHandle hObj)
{
    nvidia_kernel_rmapi_ops_t o;
    rmop_clr(&o);
    o.op = NV01_FREE;
    o.params.free.hRoot = nv->rmapi.hClient;
    o.params.free.hObjectParent = hParent;
    o.params.free.hObjectOld = hObj;
    rm_kernel_rmapi_op(sp, &o);
    return o.params.free.status;
}

NV_STATUS rm_do_map_memory(nvidia_stack_t *sp, nv_state_t *nv,
        NvHandle hDev, NvHandle hMem, NvU64 length, NvU64 *va)
{
    nvidia_kernel_rmapi_ops_t o;
    rmop_clr(&o);
    o.op = NV04_MAP_MEMORY;
    o.params.mapMemory.hClient = nv->rmapi.hClient;
    o.params.mapMemory.hDevice = hDev;
    o.params.mapMemory.hMemory = hMem;
    o.params.mapMemory.offset = 0;
    o.params.mapMemory.length = length;
    o.params.mapMemory.pLinearAddress = NvP64_NULL;
    o.params.mapMemory.flags = 0;
    rm_kernel_rmapi_op(sp, &o);
    *va = (NvU64)(uintptr_t)NvP64_VALUE(o.params.mapMemory.pLinearAddress);
    return o.params.mapMemory.status;
}

void print_obj_err(const char *what, NV_STATUS st)
{
    nv_printf(0, "[gpud] chan_test %s status=0x%x\n", what, st);
}

void gpuos_rm_channel_test(nvidia_stack_t *sp, nv_state_t *nv)
{
    const NvHandle hVa = 0x00C0FFF0u;
    const NvHandle hFifo = 0x00C0FFF1u;
    const NvHandle hUserD = 0x00C0FFF2u;
    const NvHandle hErrMem = 0x00C0FFF3u;
    const NvHandle hErrDma = 0x00C0FFF4u;
    const NvHandle hChan = 0x00C0FFA0u;
    const NvU64 fifoSize = 0x10000;
    NvU64 fifo_cpu = 0, userd_cpu = 0, err_cpu = 0;
    NvU64 fifo_va = 0, umva = 0;
    NvHandle hUm = 0x00C0FFF5u;
    NvU32 token_val = 0;
    NV_STATUS st;
    int i;

    {
        NV_MEMORY_VIRTUAL_ALLOCATION_PARAMS vap;
        memset(&vap, 0, sizeof(vap));
        st = rm_alloc_obj(sp, nv, nv->rmapi.hDevice, hVa,
                NV01_MEMORY_VIRTUAL, &vap, sizeof(vap));
        print_obj_err("vaspace", st);
        if (st != NV_OK)
            return;
    }
    st = rm_alloc_mem(sp, nv, hFifo, fifoSize, (NvU32)(1u << 19), &fifo_cpu);
    print_obj_err("fifo_alloc", st);
    if (st != NV_OK)
        return;
    st = rm_do_map_dma(sp, nv, hVa, hFifo, fifoSize, &fifo_va);
    nv_printf(0, "[gpud] chan_test fifo_map status=0x%x gpu_va=0x%llx cpu=0x%llx\n",
            st, (unsigned long long)fifo_va, (unsigned long long)fifo_cpu);
    if (st != NV_OK)
        return;
    st = rm_alloc_mem(sp, nv, hUserD, 0x1000, (NvU32)(1u << 19), &userd_cpu);
    print_obj_err("userd_alloc", st);
    if (st != NV_OK)
        return;
    st = rm_alloc_mem(sp, nv, hErrMem, 0x1000, (NvU32)(1u << 19), &err_cpu);
    print_obj_err("err_mem_alloc", st);
    if (st != NV_OK)
        return;
    {
        NV_CONTEXT_DMA_ALLOCATION_PARAMS ctxp;
        memset(&ctxp, 0, sizeof(ctxp));
        ctxp.hSubDevice = nv->rmapi.hSubDevice;
        ctxp.hMemory = hErrMem;
        ctxp.flags = (NvU32)((1u << 20) | (1u << 29)); /* MAPPING_KERNEL | HASH_DISABLE */
        ctxp.offset = 0;
        ctxp.limit = 0xFFF;
        st = rm_alloc_obj(sp, nv, nv->rmapi.hDevice, hErrDma,
                NV01_CONTEXT_DMA, &ctxp, sizeof(ctxp));
        print_obj_err("err_ctxdma", st);
        if (st != NV_OK)
            return;
    }

    {
        static const NvU32 classes[2] = {
            BLACKWELL_CHANNEL_GPFIFO_B,
            BLACKWELL_CHANNEL_GPFIFO_A,
        };
        NV_CHANNEL_ALLOC_PARAMS chp;
        NvHandle chParent = nv->rmapi.hDevice;
        int ci;
        st = NV_ERR_GENERIC;
        for (ci = 0; ci < 2; ci++) {
            memset(&chp, 0, sizeof(chp));
            chp.hObjectError = hErrDma;
            chp.hObjectBuffer = hVa;
            chp.hVASpace = 0;
            chp.gpFifoOffset = fifo_va;
            chp.gpFifoEntries = 0x100;
            chp.flags = 0;
            chp.hUserdMemory[0] = hUserD;
            chp.userdOffset[0] = 0;
            chp.engineType = NV2080_ENGINE_TYPE_GRAPHICS;
            st = rm_alloc_obj(sp, nv, chParent, hChan, classes[ci],
                    &chp, sizeof(chp));
            nv_printf(0, "[gpud] chan_test chan_alloc class=%x status=0x%x\n",
                    classes[ci], st);
            if (st == NV_OK)
                break;
        }
        if (st == NV_OK) {
            NVA06F_CTRL_BIND_PARAMS bp;
            NVA06F_CTRL_GPFIFO_SCHEDULE_PARAMS spm;
            memset(&bp, 0, sizeof(bp));
            bp.engineType = NV2080_ENGINE_TYPE_GRAPHICS;
            st = rm_do_control(sp, nv, hChan, NVA06F_CTRL_CMD_BIND,
                    &bp, sizeof(bp));
            print_obj_err("chan_bind", st);
            if (st == NV_OK) {
                memset(&spm, 0, sizeof(spm));
                spm.bEnable = NV_TRUE;
                st = rm_do_control(sp, nv, hChan,
                        NVA06F_CTRL_CMD_GPFIFO_SCHEDULE, &spm, sizeof(spm));
                print_obj_err("chan_schedule", st);
            }
            if (st == NV_OK) {
                NVC36F_CTRL_GPFIFO_SET_WORK_SUBMIT_TOKEN_NOTIF_INDEX_PARAMS tip;
                NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN_PARAMS tpk;
                memset(&tip, 0, sizeof(tip));
                tip.index = NV_CHANNELGPFIFO_NOTIFICATION_TYPE__SIZE_1;
                st = rm_do_control(sp, nv, hChan,
                        NVC36F_CTRL_CMD_GPFIFO_SET_WORK_SUBMIT_TOKEN_NOTIF_INDEX,
                        &tip, sizeof(tip));
                print_obj_err("token_index", st);
                memset(&tpk, 0, sizeof(tpk));
                st = rm_do_control(sp, nv, hChan,
                        NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN,
                        &tpk, sizeof(tpk));
                token_val = tpk.workSubmitToken;
                nv_printf(0, "[gpud] chan_test work_submit_token status=0x%x token=0x%x\n",
                        st, token_val);
                if (err_cpu != 0) {
                    volatile NvNotification *nt =
                        (volatile NvNotification *)(uintptr_t)(err_cpu + NV_CHANNELGPFIFO_NOTIFICATION_TYPE__SIZE_1 * sizeof(NvNotification));
                    nv_printf(0, "[gpud] chan_test notif3 info32=0x%x info16=0x%x status=0x%x\n",
                            (unsigned)nt->info32, (unsigned)nt->info16, (unsigned)nt->status);
                }
            }
            {
                NV_HOPPER_USERMODE_A_PARAMS hup;
                NvHandle umParent = nv->rmapi.hSubDevice;
                memset(&hup, 0, sizeof(hup));
                hup.bBar1Mapping = NV_FALSE;
                hup.bPriv = NV_FALSE;
                st = rm_alloc_obj(sp, nv, umParent, hUm,
                        HOPPER_USERMODE_A, &hup, sizeof(hup));
                nv_printf(0, "[gpud] chan_test usermode_hopper status=0x%x\n", st);
                if (st != NV_OK) {
                    st = rm_alloc_obj(sp, nv, umParent, hUm,
                            VOLTA_USERMODE_A, NULL, 0);
                    nv_printf(0, "[gpud] chan_test usermode_volta status=0x%x\n", st);
                }
                if (st == NV_OK) {
                    st = rm_do_map_memory(sp, nv, umParent, hUm,
                            NVC361_NV_USERMODE__SIZE, &umva);
                    nv_printf(0, "[gpud] chan_test usermode_map status=0x%x va=0x%llx\n",
                            st, (unsigned long long)umva);
                }
            }
            if (umva != 0 && token_val != 0) {
                const NvHandle hSema = 0x00C0FFF6u;
                NvU64 sema_cpu = 0, sema_va = 0;
                NV_STATUS sst;
                sst = rm_alloc_mem(sp, nv, hSema, 0x1000,
                        (NvU32)(1u << 19), &sema_cpu);
                if (sst == NV_OK)
                    sst = rm_do_map_dma(sp, nv, hVa, hSema, 0x1000, &sema_va);
                nv_printf(0, "[gpud] submit sema_alloc status=0x%x cpu=0x%llx gpu_va=0x%llx\n",
                        sst, (unsigned long long)sema_cpu,
                        (unsigned long long)sema_va);
                if (sst == NV_OK && sema_cpu != 0 && sema_va != 0) {
                    volatile NvU32 *sdw = (volatile NvU32 *)(uintptr_t)sema_cpu;
                    volatile NvU32 *pb = (volatile NvU32 *)(uintptr_t)(fifo_cpu + 0x4000);
                    volatile NvU32 *gpf = (volatile NvU32 *)(uintptr_t)fifo_cpu;
                    volatile NvU32 *ud = (volatile NvU32 *)(uintptr_t)userd_cpu;
                    volatile NvU32 *db = (volatile NvU32 *)(uintptr_t)(umva + 0x90);
                    NvU64 pb_gpu = fifo_va + 0x4000;
                    NvU32 payload = 0xdeadbeefu;
                    NvU32 payload_gate = 0xabcd0001u;
                    const NvU32 nwords = 12;
                    const NvU32 sem_hdr = (1u << 29) | (5u << 16) |
                            ((NVCA6F_SEM_ADDR_LO >> 2) & 0xfffu);
                    sdw[0] = 0;
                    sdw[0x100 / 4] = payload_gate;
                    __asm__ volatile("dsb sy" ::: "memory");
                    /* acquire sema2 >= payload_gate */
                    pb[0] = sem_hdr;
                    pb[1] = (NvU32)((sema_va + 0x100) & 0xffffffffULL);
                    pb[2] = (NvU32)((sema_va + 0x100) >> 32);
                    pb[3] = payload_gate;
                    pb[4] = 0;
                    pb[5] = 0x2; /* NVC36F_SEM_EXECUTE_OPERATION_ACQ_STRICT_GEQ */
                    /* release sema1 = payload */
                    pb[6] = sem_hdr;
                    pb[7] = (NvU32)(sema_va & 0xffffffffULL);
                    pb[8] = (NvU32)(sema_va >> 32);
                    pb[9] = payload;
                    pb[10] = 0;
                    pb[11] = NVCA6F_SEM_EXECUTE_OPERATION_RELEASE; /* 32-bit release */
                    /* GPFIFO init pair: extended-base + NOP */
                    gpf[0] = 0;
                    gpf[1] = 4; /* OPCODE_SET_PB_SEGMENT_EXTENDED_BASE */
                    gpf[2] = 0;
                    gpf[3] = 0; /* OPCODE_NOP */
                    /* Kickoff pair: main pushbuffer + NOP */
                    gpf[4] = (NvU32)(pb_gpu & 0xffffffffULL);
                    gpf[5] = (NvU32)((pb_gpu >> 32) & 0xff) |
                             ((nwords << 10) & 0x7ffffc00u);
                    gpf[6] = 0;
                    gpf[7] = 0;
                    nv_printf(0, "[gpud] submit userd=0x%llx gpput_before=0x%x\n",
                            (unsigned long long)userd_cpu, ud[0x8c / 4]);
                    ud[0x8c / 4] = 4; /* GPPut = 4 entries (extbase+NOP+kickoff+NOP) */
                    __asm__ volatile("dsb sy" ::: "memory");
                    nv_printf(0, "[gpud] submit gpput_after=0x%x db_va=0x%llx token=0x%x\n",
                            ud[0x8c / 4], (unsigned long long)(umva + 0x90), token_val);
                    *db = token_val;
                    __asm__ volatile("dsb sy" ::: "memory");
                    for (int w = 0; w < 30; w++) {
                        if (sdw[0] == payload)
                            break;
                        usleep(100000);
                    }
                    nv_printf(0, "[gpud] submit sema readback=0x%x expect=0x%x\n",
                            sdw[0], payload);
                    if (err_cpu != 0) {
                        volatile NvNotification *en =
                            (volatile NvNotification *)(uintptr_t)err_cpu;
                        nv_printf(0, "[gpud] submit errnotif info32=0x%x info16=0x%x status=0x%x\n",
                                (unsigned)en->info32, (unsigned)en->info16, (unsigned)en->status);
                    }
                }
                (void)rm_do_unmap_dma(sp, nv, hVa, hSema, sema_va, 0x1000);
                (void)rm_free_obj(sp, nv, hSema);
            }
            {
                NvHandle hComp = 0x00C0FFF7u;
                NV_STATUS cst = rm_alloc_obj(sp, nv, hChan, hComp,
                        BLACKWELL_COMPUTE_B, NULL, 0);
                nv_printf(0, "[gpud] chan_test compute_alloc class=0xcec0 status=0x%x\n", cst);
                if (cst != NV_OK) {
                    cst = rm_alloc_obj(sp, nv, hChan, hComp,
                            BLACKWELL_COMPUTE_A, NULL, 0);
                    nv_printf(0, "[gpud] chan_test compute_alloc class=0xcdc0 status=0x%x\n", cst);
                }
                if (cst == NV_OK) {
                    nv_printf(0, "[gpud] chan_test compute_free status=0x%x\n",
                            rm_free_parent(sp, nv, hChan, hComp));
                }
            }
            st = rm_free_obj(sp, nv, hChan);
            print_obj_err("chan_free", st);
        }
    }

    (void)rm_do_unmap_dma(sp, nv, hVa, hFifo, fifo_va, fifoSize);
    (void)rm_free_obj(sp, nv, hErrDma);
    (void)rm_free_obj(sp, nv, hErrMem);
    (void)rm_free_obj(sp, nv, hUserD);
    (void)rm_free_obj(sp, nv, hFifo);
    (void)rm_free_obj(sp, nv, hVa);
    (void)i;
    (void)userd_cpu;
    (void)err_cpu;
}


NvU32 gpuos_ce_class_sel;

static NvU32 mhdr(NvU32 sub, NvU32 addr, NvU32 cnt)
{
    return (1u << 29) | ((addr >> 2) & 0xfffu) |
           ((sub & 7u) << 13) | ((cnt & 0x1fffu) << 16);
}

void gpuos_rm_ce_copy_test(nvidia_stack_t *sp, nv_state_t *nv)
{
    const NvHandle hVa = 0x00C0FEE0u;
    const NvHandle hFifo = 0x00C0FEE1u;
    const NvHandle hUserD = 0x00C0FEE2u;
    const NvHandle hErrMem = 0x00C0FEE3u;
    const NvHandle hErrDma = 0x00C0FEE4u;
    const NvHandle hChan = 0x00C0FEB0u;
    const NvHandle hCeClass = 0x00C0FEB1u;
    const NvHandle hSrc = 0x00C0FEE5u;
    const NvHandle hDst = 0x00C0FEE6u;
    const NvHandle hSema = 0x00C0FEE7u;
    const NvHandle hUm = 0x00C0FEE8u;
    const NvU64 fifoSize = 0x10000;
    NvU64 fifo_cpu = 0, userd_cpu = 0, err_cpu = 0;
    NvU64 fifo_va = 0, src_cpu = 0, dst_cpu = 0, src_va = 0, dst_va = 0;
    NvU64 sema_cpu = 0, sema_va = 0, umva = 0;
    NvU32 token_val = 0;
    NV_STATUS st;
    int i;

    {
        NV_MEMORY_VIRTUAL_ALLOCATION_PARAMS vap;
        memset(&vap, 0, sizeof(vap));
        st = rm_alloc_obj(sp, nv, nv->rmapi.hDevice, hVa,
                NV01_MEMORY_VIRTUAL, &vap, sizeof(vap));
        nv_printf(0, "[gpud] ce_test vaspace status=0x%x\n", st);
        if (st != NV_OK)
            return;
    }
    st = rm_alloc_mem(sp, nv, hFifo, fifoSize, (NvU32)(1u << 19), &fifo_cpu);
    if (st == NV_OK)
        st = rm_do_map_dma(sp, nv, hVa, hFifo, fifoSize, &fifo_va);
    if (st == NV_OK)
        st = rm_alloc_mem(sp, nv, hUserD, 0x1000, (NvU32)(1u << 19), &userd_cpu);
    if (st == NV_OK)
        st = rm_alloc_mem(sp, nv, hErrMem, 0x1000, (NvU32)(1u << 19), &err_cpu);
    if (st == NV_OK) {
        NV_CONTEXT_DMA_ALLOCATION_PARAMS ctxp;
        memset(&ctxp, 0, sizeof(ctxp));
        ctxp.hSubDevice = nv->rmapi.hSubDevice;
        ctxp.hMemory = hErrMem;
        ctxp.flags = (NvU32)((1u << 20) | (1u << 29));
        ctxp.offset = 0;
        ctxp.limit = 0xFFF;
        st = rm_alloc_obj(sp, nv, nv->rmapi.hDevice, hErrDma,
                NV01_CONTEXT_DMA, &ctxp, sizeof(ctxp));
    }
    nv_printf(0, "[gpud] ce_test setup status=0x%x fifo_va=0x%llx\n",
            st, (unsigned long long)fifo_va);
    if (st != NV_OK)
        return;

    {
        NV_CHANNEL_ALLOC_PARAMS chp;
        memset(&chp, 0, sizeof(chp));
        chp.hObjectError = hErrDma;
        chp.hObjectBuffer = hVa;
        chp.hVASpace = 0;
        chp.gpFifoOffset = fifo_va;
        chp.gpFifoEntries = 0x100;
        chp.hUserdMemory[0] = hUserD;
        chp.userdOffset[0] = 0;
        chp.engineType = NV2080_ENGINE_TYPE_COPY0;
        st = rm_alloc_obj(sp, nv, nv->rmapi.hDevice, hChan,
                BLACKWELL_CHANNEL_GPFIFO_B, &chp, sizeof(chp));
        nv_printf(0, "[gpud] ce_test chan_alloc status=0x%x\n", st);
        if (st != NV_OK)
            return;
    }
    {
        NVA06F_CTRL_BIND_PARAMS bp;
        NVA06F_CTRL_GPFIFO_SCHEDULE_PARAMS spm;
        memset(&bp, 0, sizeof(bp));
        bp.engineType = NV2080_ENGINE_TYPE_COPY0;
        st = rm_do_control(sp, nv, hChan, NVA06F_CTRL_CMD_BIND, &bp, sizeof(bp));
        nv_printf(0, "[gpud] ce_test chan_bind status=0x%x\n", st);
        if (st == NV_OK) {
            memset(&spm, 0, sizeof(spm));
            spm.bEnable = NV_TRUE;
            st = rm_do_control(sp, nv, hChan, NVA06F_CTRL_CMD_GPFIFO_SCHEDULE,
                    &spm, sizeof(spm));
            nv_printf(0, "[gpud] ce_test chan_schedule status=0x%x\n", st);
        }
        if (st != NV_OK)
            return;
    }
    {
        NVC36F_CTRL_GPFIFO_SET_WORK_SUBMIT_TOKEN_NOTIF_INDEX_PARAMS tip;
        NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN_PARAMS tpk;
        memset(&tip, 0, sizeof(tip));
        tip.index = NV_CHANNELGPFIFO_NOTIFICATION_TYPE__SIZE_1;
        st = rm_do_control(sp, nv, hChan,
                NVC36F_CTRL_CMD_GPFIFO_SET_WORK_SUBMIT_TOKEN_NOTIF_INDEX,
                &tip, sizeof(tip));
        memset(&tpk, 0, sizeof(tpk));
        if (st == NV_OK)
            st = rm_do_control(sp, nv, hChan,
                    NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN,
                    &tpk, sizeof(tpk));
        token_val = tpk.workSubmitToken;
        nv_printf(0, "[gpud] ce_test token status=0x%x token=0x%x\n", st, token_val);
        if (st != NV_OK || token_val == 0)
            return;
    }
    {
        NV_HOPPER_USERMODE_A_PARAMS hup;
        memset(&hup, 0, sizeof(hup));
        hup.bBar1Mapping = NV_FALSE;
        hup.bPriv = NV_FALSE;
        st = rm_alloc_obj(sp, nv, nv->rmapi.hSubDevice, hUm,
                HOPPER_USERMODE_A, &hup, sizeof(hup));
        if (st == NV_OK)
            st = rm_do_map_memory(sp, nv, nv->rmapi.hSubDevice, hUm,
                    NVC361_NV_USERMODE__SIZE, &umva);
        nv_printf(0, "[gpud] ce_test usermode status=0x%x va=0x%llx\n",
                st, (unsigned long long)umva);
        if (st != NV_OK || umva == 0)
            return;
    }
    {
        static NvU32 cls[512];
        NV0080_CTRL_GPU_GET_CLASSLIST_PARAMS cp;
        NvU32 ce_class = 0;
        memset(&cp, 0, sizeof(cp));
        st = rm_do_control(sp, nv, nv->rmapi.hDevice,
                NV0080_CTRL_CMD_GPU_GET_CLASSLIST, &cp, sizeof(cp));
        nv_printf(0, "[gpud] ce_test classlist count query status=0x%x count=%u\n",
                st, cp.numClasses);
        if (st == NV_OK && cp.numClasses > 0) {
            NvU32 raw = cp.numClasses;
            NvU32 n = raw > 512 ? 512 : raw;
            NvU32 j;
            memset(cls, 0, sizeof(cls));
            memset(&cp, 0, sizeof(cp));
            cp.numClasses = n;
            cp.classList = NV_PTR_TO_NvP64(cls);
            st = rm_do_control(sp, nv, nv->rmapi.hDevice,
                    NV0080_CTRL_CMD_GPU_GET_CLASSLIST, &cp, sizeof(cp));
            nv_printf(0, "[gpud] ce_test classlist get status=0x%x n=%u\n", st, n);
            for (j = 0; j < n; j++) {
                if (cls[j] == BLACKWELL_DMA_COPY_B ||
                    cls[j] == BLACKWELL_DMA_COPY_A ||
                    cls[j] == HOPPER_DMA_COPY_A ||
                    cls[j] == BLACKWELL_CHANNEL_GPFIFO_B)
                    nv_printf(0, "[gpud] ce_test classlist[%u]=0x%x\n", j, cls[j]);
            }
            for (j = 0; j < n; j++) {
                if (cls[j] == BLACKWELL_DMA_COPY_B ||
                    cls[j] == BLACKWELL_DMA_COPY_A ||
                    cls[j] == HOPPER_DMA_COPY_A)
                    if (cls[j] > ce_class) ce_class = cls[j];
            }
        }
        if (ce_class == 0) ce_class = BLACKWELL_DMA_COPY_B;
        nv_printf(0, "[gpud] ce_test using ce_class=0x%x\n", ce_class);
        {
            NVC0B5_ALLOCATION_PARAMETERS cep;
            cep.version = NVC0B5_ALLOCATION_PARAMETERS_VERSION_1;
            cep.engineType = NV2080_ENGINE_TYPE_COPY0;
            st = rm_alloc_obj(sp, nv, hChan, hCeClass, ce_class, &cep, sizeof(cep));
        }
        nv_printf(0, "[gpud] ce_test class_alloc status=0x%x\n", st);
        if (st != NV_OK)
            return;
        /* store in global for pushbuffer build */
        {
            extern NvU32 gpuos_ce_class_sel;
            gpuos_ce_class_sel = ce_class;
        }
    }

    if (rm_alloc_mem(sp, nv, hSrc, 0x10000, (NvU32)(1u << 19), &src_cpu) != NV_OK ||
        rm_do_map_dma(sp, nv, hVa, hSrc, 0x10000, &src_va) != NV_OK ||
        rm_alloc_mem(sp, nv, hDst, 0x10000, (NvU32)(1u << 19), &dst_cpu) != NV_OK ||
        rm_do_map_dma(sp, nv, hVa, hDst, 0x10000, &dst_va) != NV_OK ||
        rm_alloc_mem(sp, nv, hSema, 0x1000, (NvU32)(1u << 19), &sema_cpu) != NV_OK ||
        rm_do_map_dma(sp, nv, hVa, hSema, 0x1000, &sema_va) != NV_OK) {
        nv_printf(0, "[gpud] ce_test buffer setup failed\n");
        return;
    }
    {
        volatile NvU32 *s = (volatile NvU32 *)(uintptr_t)src_cpu;
        volatile NvU32 *d = (volatile NvU32 *)(uintptr_t)dst_cpu;
        volatile NvU32 *sm = (volatile NvU32 *)(uintptr_t)sema_cpu;
        volatile NvU32 *pb = (volatile NvU32 *)(uintptr_t)(fifo_cpu + 0x4000);
        volatile NvU32 *gpf = (volatile NvU32 *)(uintptr_t)fifo_cpu;
        volatile NvU32 *ud = (volatile NvU32 *)(uintptr_t)userd_cpu;
        volatile NvU32 *db = (volatile NvU32 *)(uintptr_t)(umva + 0x90);
        NvU64 pb_gpu = fifo_va + 0x4000;
        NvU32 payload = 0x5555aaaau;
        NvU32 launch_copy, launch_sem;
        NvU32 nw = 0, nwords, matches = 0;
        for (i = 0; i < 16384; i++) {
            s[i] = 0xa0000000u + (NvU32)i;
            d[i] = 0;
        }
        sm[0] = 0;
        __asm__ volatile("dsb sy" ::: "memory");
        /* CE subchannel SET_OBJECT with CE class */
        {
            extern NvU32 gpuos_ce_class_sel;
            pb[nw++] = mhdr(4, 0x00, 1);
            pb[nw++] = gpuos_ce_class_sel ? gpuos_ce_class_sel : BLACKWELL_DMA_COPY_B;
        }
        /* CE source/destination physical modes: COHERENT_SYSMEM */
        pb[nw++] = mhdr(4, 0x260, 2);
        pb[nw++] = 1; /* SET_SRC_PHYS_MODE_TARGET_COHERENT_SYSMEM */
        pb[nw++] = 1; /* SET_DST_PHYS_MODE_TARGET_COHERENT_SYSMEM */
        /* CE offset in/out: physical source/destination addresses */
        pb[nw++] = mhdr(4, NVC8B5_OFFSET_IN_UPPER, 4);
        pb[nw++] = (NvU32)(src_cpu >> 32);
        pb[nw++] = (NvU32)src_cpu;
        pb[nw++] = (NvU32)(dst_cpu >> 32);
        pb[nw++] = (NvU32)dst_cpu;
        /* line length = 65536 bytes */
        pb[nw++] = mhdr(4, NVC8B5_LINE_LENGTH_IN, 1);
        pb[nw++] = 0x10000;
        launch_copy = (2u << 0) /* NON_PIPELINED */ |
                      (1u << 2) /* FLUSH_ENABLE */ |
                      (1u << 7) /* SRC_LAYOUT_PITCH */ |
                      (1u << 8) /* DST_LAYOUT_PITCH */ |
                      (1u << 12) /* SRC_TYPE_PHYSICAL */ |
                      (1u << 13) /* DST_TYPE_PHYSICAL */ |
                      (1u << 26) /* DISABLE_PLC */;
        pb[nw++] = mhdr(4, NVC8B5_LAUNCH_DMA, 1);
        pb[nw++] = launch_copy;
        /* set semaphore address+payload */
        pb[nw++] = mhdr(4, NVC8B5_SET_SEMAPHORE_A, 3);
        pb[nw++] = (NvU32)(sema_va >> 32);
        pb[nw++] = (NvU32)sema_va;
        pb[nw++] = payload;
        launch_sem = (0u << 0) /* DATA_TRANSFER_TYPE_NONE */ |
                     (1u << 2) /* FLUSH_ENABLE */ |
                     (1u << 3) /* RELEASE_ONE_WORD_SEMAPHORE */ |
                     (1u << 26) /* DISABLE_PLC */;
        pb[nw++] = mhdr(4, NVC8B5_LAUNCH_DMA, 1);
        pb[nw++] = launch_sem;
        nwords = nw;
        /* GPFIFO init pair + kickoff pair */
        gpf[0] = 0; gpf[1] = 4;
        gpf[2] = 0; gpf[3] = 0;
        gpf[4] = (NvU32)(pb_gpu & 0xffffffffULL);
        gpf[5] = (NvU32)((pb_gpu >> 32) & 0xff) |
                 ((nwords << 10) & 0x7ffffc00u);
        gpf[6] = 0; gpf[7] = 0;
        ud[0x8c / 4] = 4;
        __asm__ volatile("dsb sy" ::: "memory");
        *db = token_val;
        __asm__ volatile("dsb sy" ::: "memory");
        for (int w = 0; w < 30; w++) {
            if (sm[0] == payload)
                break;
            usleep(100000);
        }
        for (i = 0; i < 16384; i++)
            if (d[i] == s[i]) matches++;
        nv_printf(0, "[gpud] ce_test submit words=%u sema=0x%x expect=0x%x match=%u/16384 d0=0x%x dlast=0x%x\n",
                nwords, sm[0], payload, matches, d[0], d[16383]);
        if (err_cpu != 0) {
            volatile NvNotification *en = (volatile NvNotification *)(uintptr_t)err_cpu;
            nv_printf(0, "[gpud] ce_test errnotif info32=0x%x info16=0x%x status=0x%x\n",
                    (unsigned)en->info32, (unsigned)en->info16, (unsigned)en->status);
        }
    }
    (void)rm_free_parent(sp, nv, hChan, hCeClass);
    (void)rm_free_obj(sp, nv, hChan);
    (void)rm_free_parent(sp, nv, nv->rmapi.hSubDevice, hUm);
    (void)rm_do_unmap_dma(sp, nv, hVa, hSema, sema_va, 0x1000);
    (void)rm_free_obj(sp, nv, hSema);
    (void)rm_do_unmap_dma(sp, nv, hVa, hDst, dst_va, 0x10000);
    (void)rm_free_obj(sp, nv, hDst);
    (void)rm_do_unmap_dma(sp, nv, hVa, hSrc, src_va, 0x10000);
    (void)rm_free_obj(sp, nv, hSrc);
    (void)rm_do_unmap_dma(sp, nv, hVa, hFifo, fifo_va, fifoSize);
    (void)rm_free_obj(sp, nv, hErrDma);
    (void)rm_free_obj(sp, nv, hErrMem);
    (void)rm_free_obj(sp, nv, hUserD);
    (void)rm_free_obj(sp, nv, hFifo);
    (void)rm_free_obj(sp, nv, hVa);
}


typedef struct {
    nvidia_stack_t *sp;
    nv_state_t *nv;
    int ready;
    NvHandle hVa, hFifo, hUserD, hErrMem, hErrDma, hChan, hCeClass, hUm, hSema;
    NvU64 fifo_cpu, fifo_va, userd_cpu, err_cpu, sema_cpu, sema_va, umva, pb_gpu;
    NvU32 token, put, seq, first;
    NvU32 ce_class;
    char info[192];
} gpu_svc_t;

static gpu_svc_t g_svc;

int gpuos_gpu_copy_phys(NvU64 src_pa, NvU64 dst_pa, NvU64 size);


static NV_STATUS rm_thermal_exec(nvidia_stack_t* sp, nv_state_t* nv,
        NV2080_CTRL_THERMAL_SYSTEM_EXECUTE_V2_PARAMS* tp) {
    tp->clientAPIVersion = THERMAL_SYSTEM_API_VER;
    tp->clientAPIRevision = THERMAL_SYSTEM_API_REV;
    tp->clientInstructionSizeOf = sizeof(NV2080_CTRL_THERMAL_SYSTEM_INSTRUCTION);
    tp->executeFlags = NV2080_CTRL_THERMAL_SYSTEM_EXECUTE_FLAGS_IGNORE_FAIL;
    tp->instructionListSize = 1;
    return rm_do_control(sp, nv, nv->rmapi.hSubDevice,
            NV2080_CTRL_CMD_THERMAL_SYSTEM_EXECUTE_V2, tp, sizeof(*tp));
}

int gpuos_gpu_service_init(nvidia_stack_t *sp, nv_state_t *nv)
{
    gpu_svc_t *sv = &g_svc;
    NV_STATUS st;
    if (sv->ready)
        return 0;
    memset(sv, 0, sizeof(*sv));
    sv->sp = sp; sv->nv = nv;
    sv->hVa = 0x00C0FD00u; sv->hFifo = 0x00C0FD01u; sv->hUserD = 0x00C0FD02u;
    sv->hErrMem = 0x00C0FD03u; sv->hErrDma = 0x00C0FD04u; sv->hChan = 0x00C0FD10u;
    sv->hCeClass = 0x00C0FD11u; sv->hUm = 0x00C0FD12u; sv->hSema = 0x00C0FD13u;
    {
        NV_MEMORY_VIRTUAL_ALLOCATION_PARAMS vap;
        memset(&vap, 0, sizeof(vap));
        st = rm_alloc_obj(sp, nv, nv->rmapi.hDevice, sv->hVa,
                NV01_MEMORY_VIRTUAL, &vap, sizeof(vap));
        if (st != NV_OK) { nv_printf(0, "[gpud] svc vaspace st=0x%x\n", st); return -1; }
    }
    st = rm_alloc_mem(sp, nv, sv->hFifo, 0x10000, (NvU32)(1u << 19), &sv->fifo_cpu);
    if (st == NV_OK) st = rm_do_map_dma(sp, nv, sv->hVa, sv->hFifo, 0x10000, &sv->fifo_va);
    if (st == NV_OK) st = rm_alloc_mem(sp, nv, sv->hUserD, 0x1000, (NvU32)(1u << 19), &sv->userd_cpu);
    if (st == NV_OK) st = rm_alloc_mem(sp, nv, sv->hErrMem, 0x1000, (NvU32)(1u << 19), &sv->err_cpu);
    if (st == NV_OK) {
        NV_CONTEXT_DMA_ALLOCATION_PARAMS ctxp;
        memset(&ctxp, 0, sizeof(ctxp));
        ctxp.hSubDevice = nv->rmapi.hSubDevice;
        ctxp.hMemory = sv->hErrMem;
        ctxp.flags = (NvU32)((1u << 20) | (1u << 29));
        ctxp.offset = 0; ctxp.limit = 0xFFF;
        st = rm_alloc_obj(sp, nv, nv->rmapi.hDevice, sv->hErrDma,
                NV01_CONTEXT_DMA, &ctxp, sizeof(ctxp));
    }
    if (st == NV_OK) st = rm_alloc_mem(sp, nv, sv->hSema, 0x1000, (NvU32)(1u << 19), &sv->sema_cpu);
    if (st == NV_OK) st = rm_do_map_dma(sp, nv, sv->hVa, sv->hSema, 0x1000, &sv->sema_va);
    if (st != NV_OK) { nv_printf(0, "[gpud] svc mem st=0x%x\n", st); return -1; }
    {
        NV_CHANNEL_ALLOC_PARAMS chp;
        memset(&chp, 0, sizeof(chp));
        chp.hObjectError = sv->hErrDma;
        chp.hObjectBuffer = sv->hVa;
        chp.hVASpace = 0;
        chp.gpFifoOffset = sv->fifo_va;
        chp.gpFifoEntries = 0x100;
        chp.hUserdMemory[0] = sv->hUserD;
        chp.userdOffset[0] = 0;
        chp.engineType = NV2080_ENGINE_TYPE_COPY0;
        st = rm_alloc_obj(sp, nv, nv->rmapi.hDevice, sv->hChan,
                BLACKWELL_CHANNEL_GPFIFO_B, &chp, sizeof(chp));
        if (st != NV_OK) { nv_printf(0, "[gpud] svc chan st=0x%x\n", st); return -1; }
    }
    {
        NVA06F_CTRL_BIND_PARAMS bp;
        NVA06F_CTRL_GPFIFO_SCHEDULE_PARAMS spm;
        memset(&bp, 0, sizeof(bp));
        bp.engineType = NV2080_ENGINE_TYPE_COPY0;
        st = rm_do_control(sp, nv, sv->hChan, NVA06F_CTRL_CMD_BIND, &bp, sizeof(bp));
        if (st == NV_OK) {
            memset(&spm, 0, sizeof(spm));
            spm.bEnable = NV_TRUE;
            st = rm_do_control(sp, nv, sv->hChan, NVA06F_CTRL_CMD_GPFIFO_SCHEDULE,
                    &spm, sizeof(spm));
        }
        if (st != NV_OK) { nv_printf(0, "[gpud] svc bind/sched st=0x%x\n", st); return -1; }
    }
    {
        NVC36F_CTRL_GPFIFO_SET_WORK_SUBMIT_TOKEN_NOTIF_INDEX_PARAMS tip;
        NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN_PARAMS tpk;
        memset(&tip, 0, sizeof(tip));
        tip.index = NV_CHANNELGPFIFO_NOTIFICATION_TYPE__SIZE_1;
        st = rm_do_control(sp, nv, sv->hChan,
                NVC36F_CTRL_CMD_GPFIFO_SET_WORK_SUBMIT_TOKEN_NOTIF_INDEX,
                &tip, sizeof(tip));
        memset(&tpk, 0, sizeof(tpk));
        if (st == NV_OK)
            st = rm_do_control(sp, nv, sv->hChan,
                    NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN,
                    &tpk, sizeof(tpk));
        sv->token = tpk.workSubmitToken;
        if (st != NV_OK || sv->token == 0) {
            nv_printf(0, "[gpud] svc token st=0x%x\n", st); return -1;
        }
    }
    {
        NV_HOPPER_USERMODE_A_PARAMS hup;
        memset(&hup, 0, sizeof(hup));
        hup.bBar1Mapping = NV_FALSE;
        hup.bPriv = NV_FALSE;
        st = rm_alloc_obj(sp, nv, nv->rmapi.hSubDevice, sv->hUm,
                HOPPER_USERMODE_A, &hup, sizeof(hup));
        if (st == NV_OK)
            st = rm_do_map_memory(sp, nv, nv->rmapi.hSubDevice, sv->hUm,
                    NVC361_NV_USERMODE__SIZE, &sv->umva);
        if (st != NV_OK || sv->umva == 0) {
            nv_printf(0, "[gpud] svc usermode st=0x%x\n", st); return -1;
        }
    }
    {
        NVC0B5_ALLOCATION_PARAMETERS cep;
        cep.version = NVC0B5_ALLOCATION_PARAMETERS_VERSION_1;
        cep.engineType = NV2080_ENGINE_TYPE_COPY0;
        sv->ce_class = BLACKWELL_DMA_COPY_B;
        st = rm_alloc_obj(sp, nv, sv->hChan, sv->hCeClass, sv->ce_class, &cep, sizeof(cep));
        if (st != NV_OK) { nv_printf(0, "[gpud] svc ceclass st=0x%x\n", st); return -1; }
    }
    sv->pb_gpu = sv->fifo_va + 0x4000;
    sv->put = 0; sv->seq = 0; sv->first = 1;
    *(volatile NvU32 *)(uintptr_t)sv->sema_cpu = 0;
    {
        extern const NvU8 *rm_get_gpu_uuid_raw(nvidia_stack_t *, nv_state_t *);
        extern void rm_get_firmware_version(nvidia_stack_t *, nv_state_t *, char *, NvLength);
        extern void rm_get_vbios_version(nvidia_stack_t *, nv_state_t *, char *);
        const NvU8 *uuid = rm_get_gpu_uuid_raw(sp, nv);
        char fw[64], vb[32], ub[40];
        unsigned int ul = 0, k;
        int gtemp = -9999;
        static const char hx[] = "0123456789abcdef";
        for (k = 0; k < sizeof(fw); k++) fw[k] = 0;
        for (k = 0; k < sizeof(vb); k++) vb[k] = 0;
        rm_get_firmware_version(sp, nv, fw, sizeof(fw));
        rm_get_vbios_version(sp, nv, vb);
        if (uuid) {
            for (k = 0; k < 16 && ul + 2 < sizeof(ub); k++) {
                ub[ul++] = hx[uuid[k] >> 4];
                ub[ul++] = hx[uuid[k] & 0xf];
            }
        }
        ub[ul] = 0;
        {
            static NV2080_CTRL_THERMAL_SYSTEM_EXECUTE_V2_PARAMS tp;
            NV_STATUS tst;
            memset(&tp, 0, sizeof(tp));
            tp.clientAPIVersion = THERMAL_SYSTEM_API_VER;
            tp.clientAPIRevision = THERMAL_SYSTEM_API_REV;
            tp.clientInstructionSizeOf = sizeof(NV2080_CTRL_THERMAL_SYSTEM_INSTRUCTION);
            tp.executeFlags = NV2080_CTRL_THERMAL_SYSTEM_EXECUTE_FLAGS_IGNORE_FAIL;
            tp.instructionListSize = 1;
            tp.instructionList[0].opcode =
                NV2080_CTRL_THERMAL_SYSTEM_GET_STATUS_SENSOR_READING_OPCODE;
            tp.instructionList[0].operands.getStatusSensorReading.sensorIndex = 0;
            tst = rm_do_control(sp, nv, nv->rmapi.hSubDevice,
                    NV2080_CTRL_CMD_THERMAL_SYSTEM_EXECUTE_V2, &tp, sizeof(tp));
            nv_printf(0, "[gpud] thermal q status=0x%x ok=%u exec=%u res=0x%x temp=%d\n",
                    tst, tp.successfulInstructions, tp.instructionList[0].executed,
                    tp.instructionList[0].result,
                    (int)tp.instructionList[0].operands.getStatusSensorReading.value);
            if (tst == NV_OK && tp.instructionList[0].executed &&
                    tp.instructionList[0].result == NV_OK)
                gtemp = (int)tp.instructionList[0].operands.getStatusSensorReading.value;
        }
        {
            static NV2080_CTRL_THERMAL_SYSTEM_EXECUTE_V2_PARAMS ts;
            NV_STATUS st2;
            int nsens = 0, si;
            memset(&ts, 0, sizeof(ts));
            ts.instructionList[0].opcode =
                NV2080_CTRL_THERMAL_SYSTEM_GET_INFO_SENSORS_AVAILABLE_OPCODE;
            st2 = rm_thermal_exec(sp, nv, &ts);
            if (st2 == NV_OK && ts.instructionList[0].executed &&
                    ts.instructionList[0].result == NV_OK)
                nsens = (int)ts.instructionList[0].operands.getInfoSensorsAvailable.availableSensors;
            nv_printf(0, "[gpud] thermal sensors avail=%d st=0x%x\n", nsens, st2);
            for (si = 0; si < nsens && si < 16; si++) {
                int val = 0, tgt = -1, pvd = -1, ttype = -1, ptype = -1;
                int rmin = 0, rmax = 0;
                memset(&ts, 0, sizeof(ts));
                ts.instructionList[0].opcode =
                    NV2080_CTRL_THERMAL_SYSTEM_GET_STATUS_SENSOR_READING_OPCODE;
                ts.instructionList[0].operands.getStatusSensorReading.sensorIndex = (NvU32)si;
                if (rm_thermal_exec(sp, nv, &ts) == NV_OK &&
                        ts.instructionList[0].executed &&
                        ts.instructionList[0].result == NV_OK)
                    val = (int)ts.instructionList[0].operands.getStatusSensorReading.value;
                memset(&ts, 0, sizeof(ts));
                ts.instructionList[0].opcode =
                    NV2080_CTRL_THERMAL_SYSTEM_GET_INFO_SENSOR_TARGET_OPCODE;
                ts.instructionList[0].operands.getInfoSensorTarget.sensorIndex = (NvU32)si;
                if (rm_thermal_exec(sp, nv, &ts) == NV_OK &&
                        ts.instructionList[0].executed &&
                        ts.instructionList[0].result == NV_OK)
                    tgt = (int)ts.instructionList[0].operands.getInfoSensorTarget.targetIndex;
                memset(&ts, 0, sizeof(ts));
                ts.instructionList[0].opcode =
                    NV2080_CTRL_THERMAL_SYSTEM_GET_INFO_SENSOR_PROVIDER_OPCODE;
                ts.instructionList[0].operands.getInfoSensorProvider.sensorIndex = (NvU32)si;
                if (rm_thermal_exec(sp, nv, &ts) == NV_OK &&
                        ts.instructionList[0].executed &&
                        ts.instructionList[0].result == NV_OK)
                    pvd = (int)ts.instructionList[0].operands.getInfoSensorProvider.providerIndex;
                memset(&ts, 0, sizeof(ts));
                ts.instructionList[0].opcode =
                    NV2080_CTRL_THERMAL_SYSTEM_GET_INFO_SENSOR_READING_RANGE_OPCODE;
                ts.instructionList[0].operands.getInfoSensorReadingRange.sensorIndex = (NvU32)si;
                if (rm_thermal_exec(sp, nv, &ts) == NV_OK &&
                        ts.instructionList[0].executed &&
                        ts.instructionList[0].result == NV_OK) {
                    rmin = (int)ts.instructionList[0].operands.getInfoSensorReadingRange.minimum;
                    rmax = (int)ts.instructionList[0].operands.getInfoSensorReadingRange.maximum;
                }
                if (tgt >= 0) {
                    memset(&ts, 0, sizeof(ts));
                    ts.instructionList[0].opcode =
                        NV2080_CTRL_THERMAL_SYSTEM_GET_INFO_TARGET_TYPE_OPCODE;
                    ts.instructionList[0].operands.getInfoTargetType.targetIndex = (NvU32)tgt;
                    if (rm_thermal_exec(sp, nv, &ts) == NV_OK &&
                            ts.instructionList[0].executed &&
                            ts.instructionList[0].result == NV_OK)
                        ttype = (int)ts.instructionList[0].operands.getInfoTargetType.type;
                }
                if (pvd >= 0) {
                    memset(&ts, 0, sizeof(ts));
                    ts.instructionList[0].opcode =
                        NV2080_CTRL_THERMAL_SYSTEM_GET_INFO_PROVIDER_TYPE_OPCODE;
                    ts.instructionList[0].operands.getInfoProviderType.providerIndex = (NvU32)pvd;
                    if (rm_thermal_exec(sp, nv, &ts) == NV_OK &&
                            ts.instructionList[0].executed &&
                            ts.instructionList[0].result == NV_OK)
                        ptype = (int)ts.instructionList[0].operands.getInfoProviderType.type;
                }
                nv_printf(0, "[gpud] thermal sensor%d val=%d target=%d ttype=0x%x provider=%d ptype=0x%x range=%d..%d\n",
                        si, val, tgt, ttype, pvd, ptype, rmin, rmax);
            }
        }
        if (gtemp > -1000)
            snprintf(sv->info, sizeof(sv->info), "uuid=%s gsp=%s vbios=%s temp=%dC",
                    uuid ? ub : "null", fw, vb, gtemp);
        else
            snprintf(sv->info, sizeof(sv->info), "uuid=%s gsp=%s vbios=%s",
                    uuid ? ub : "null", fw, vb);
    }
    sv->ready = 1;
    nv_printf(0, "[gpud] service ready: ce_chan=%x token=%x umva=0x%llx sema=0x%llx\n",
            sv->hChan, sv->token, (unsigned long long)sv->umva,
            (unsigned long long)sv->sema_va);
    return 0;
}

static int gpu_svc_submit(NvU32 nw, NvU32 payload, const char *what)
{
    gpu_svc_t *sv = &g_svc;
    volatile NvU32 *gpf = (volatile NvU32 *)(uintptr_t)sv->fifo_cpu;
    volatile NvU32 *ud = (volatile NvU32 *)(uintptr_t)sv->userd_cpu;
    volatile NvU32 *db = (volatile NvU32 *)(uintptr_t)(sv->umva + 0x90);
    volatile NvU32 *sm = (volatile NvU32 *)(uintptr_t)sv->sema_cpu;
    NvU32 put = sv->put, next;
    int i;
    if (sv->first) {
        gpf[put * 2] = 0; gpf[put * 2 + 1] = 4;
        gpf[(put + 1) * 2] = 0; gpf[(put + 1) * 2 + 1] = 0;
        put = (put + 2) & 0xff;
        sv->first = 0;
    }
    gpf[put * 2] = (NvU32)(sv->pb_gpu & 0xffffffffULL);
    gpf[put * 2 + 1] = (NvU32)((sv->pb_gpu >> 32) & 0xff) |
                       ((nw << 10) & 0x7ffffc00u);
    gpf[(put + 1) * 2] = 0; gpf[(put + 1) * 2 + 1] = 0;
    next = (put + 2) & 0xff;
    sv->put = next;
    sm[0] = 0;
    ud[0x8c / 4] = next;
    __asm__ volatile("dsb sy" ::: "memory");
    *db = sv->token;
    __asm__ volatile("dsb sy" ::: "memory");
    (void)i;
    {
        uint64_t t0 = 0, t = 0;
        uint32_t n = 0;
        kernel_tic_nsec(&t0);
        for (;;) {
            if (sm[0] == payload)
                break;
            if ((++n & 0x3ffu) == 0u) {
                kernel_tic_nsec(&t);
                if (t - t0 > 3000000000ULL)
                    break;
            }
        }
    }
    if (sm[0] != payload) {
        nv_printf(0, "[gpud] svc %s timeout sema=0x%x want=0x%x\n", what, sm[0], payload);
        return -2;
    }
    if (sv->err_cpu != 0) {
        volatile NvNotification *en = (volatile NvNotification *)(uintptr_t)sv->err_cpu;
        if (en->status == 0xffff) {
            nv_printf(0, "[gpud] svc %s channel error info32=0x%x\n",
                    what, (unsigned)en->info32);
            return -3;
        }
    }
    return 0;
}

int gpuos_gpu_copy_phys(NvU64 src_pa, NvU64 dst_pa, NvU64 size)
{
    gpu_svc_t *sv = &g_svc;
    volatile NvU32 *pb;
    NvU32 nw = 0, payload, launch;
    if (!sv->ready || size == 0 || size > 0xFFFFFFFFULL)
        return -1;
    pb = (volatile NvU32 *)(uintptr_t)(sv->fifo_cpu + 0x4000);
    payload = ++sv->seq;
    if (payload == 0) payload = ++sv->seq;
    pb[nw++] = mhdr(4, 0x00, 1); pb[nw++] = sv->ce_class;
    pb[nw++] = mhdr(4, 0x260, 2); pb[nw++] = 2; pb[nw++] = 2;
    pb[nw++] = mhdr(4, NVC8B5_OFFSET_IN_UPPER, 4);
    pb[nw++] = (NvU32)(src_pa >> 32); pb[nw++] = (NvU32)src_pa;
    pb[nw++] = (NvU32)(dst_pa >> 32); pb[nw++] = (NvU32)dst_pa;
    pb[nw++] = mhdr(4, NVC8B5_LINE_LENGTH_IN, 1); pb[nw++] = (NvU32)size;
    pb[nw++] = mhdr(4, NVC8B5_SET_SEMAPHORE_A, 3);
    pb[nw++] = (NvU32)(sv->sema_va >> 32);
    pb[nw++] = (NvU32)sv->sema_va;
    pb[nw++] = payload;
    launch = (1u << 0) | (1u << 2) | (1u << 3) | (1u << 7) | (1u << 8) |
             (1u << 12) | (1u << 13) | (1u << 26);
    pb[nw++] = mhdr(4, NVC8B5_LAUNCH_DMA, 1); pb[nw++] = launch;
    return gpu_svc_submit(nw, payload, "copy");
}

int gpuos_gpu_copy_rect_phys(NvU64 dst_pa, NvU32 dst_pitch, NvU64 src_pa,
        NvU32 src_pitch, NvU32 width_bytes, NvU32 height)
{
    gpu_svc_t *sv = &g_svc;
    volatile NvU32 *pb;
    NvU32 nw = 0, payload, launch;
    if (!sv->ready || width_bytes == 0 || height == 0 ||
            dst_pitch < width_bytes || src_pitch < width_bytes)
        return -1;
    pb = (volatile NvU32 *)(uintptr_t)(sv->fifo_cpu + 0x4000);
    payload = ++sv->seq;
    if (payload == 0) payload = ++sv->seq;
    pb[nw++] = mhdr(4, 0x00, 1); pb[nw++] = sv->ce_class;
    pb[nw++] = mhdr(4, 0x260, 2); pb[nw++] = 2; pb[nw++] = 2;
    pb[nw++] = mhdr(4, NVC8B5_OFFSET_IN_UPPER, 4);
    pb[nw++] = (NvU32)(src_pa >> 32); pb[nw++] = (NvU32)src_pa;
    pb[nw++] = (NvU32)(dst_pa >> 32); pb[nw++] = (NvU32)dst_pa;
    pb[nw++] = mhdr(4, 0x410, 4);
    pb[nw++] = src_pitch;
    pb[nw++] = dst_pitch;
    pb[nw++] = width_bytes;
    pb[nw++] = height;
    pb[nw++] = mhdr(4, NVC8B5_SET_SEMAPHORE_A, 3);
    pb[nw++] = (NvU32)(sv->sema_va >> 32);
    pb[nw++] = (NvU32)sv->sema_va;
    pb[nw++] = payload;
    launch = (2u << 0) | (1u << 2) | (1u << 3) | (1u << 7) | (1u << 8) |
             (1u << 9) | (1u << 12) | (1u << 13) | (1u << 26);
    pb[nw++] = mhdr(4, NVC8B5_LAUNCH_DMA, 1); pb[nw++] = launch;
    return gpu_svc_submit(nw, payload, "copy_rect");
}

int gpuos_gpu_fill_phys(NvU64 dst_pa, NvU32 value, NvU64 size)
{
    gpu_svc_t *sv = &g_svc;
    volatile NvU32 *pb;
    NvU32 nw = 0, payload, launch;
    if (!sv->ready || size == 0 || (size & 3) != 0 || size > 0xFFFFFFFFULL)
        return -1;
    pb = (volatile NvU32 *)(uintptr_t)(sv->fifo_cpu + 0x4000);
    payload = ++sv->seq;
    if (payload == 0) payload = ++sv->seq;
    pb[nw++] = mhdr(4, 0x00, 1); pb[nw++] = sv->ce_class;
    pb[nw++] = mhdr(4, NVC8B5_SET_DST_PHYS_MODE, 1); pb[nw++] = 2;
    pb[nw++] = mhdr(4, NVC8B5_OFFSET_OUT_UPPER, 2);
    pb[nw++] = (NvU32)(dst_pa >> 32); pb[nw++] = (NvU32)dst_pa;
    pb[nw++] = mhdr(4, 0x704, 2);
    pb[nw++] = value;
    pb[nw++] = 0x00030005u; /* DST_X=CONST_B(5) | COMPONENT_SIZE=FOUR(3<<16) */
    pb[nw++] = mhdr(4, NVC8B5_LINE_LENGTH_IN, 1); pb[nw++] = (NvU32)(size >> 2);
    pb[nw++] = mhdr(4, NVC8B5_SET_SEMAPHORE_A, 3);
    pb[nw++] = (NvU32)(sv->sema_va >> 32);
    pb[nw++] = (NvU32)sv->sema_va;
    pb[nw++] = payload;
    launch = (2u << 0) | (1u << 2) | (1u << 3) | (1u << 7) | (1u << 8) |
             (1u << 10) | (1u << 13) | (1u << 26);
    pb[nw++] = mhdr(4, NVC8B5_LAUNCH_DMA, 1); pb[nw++] = launch;
    return gpu_svc_submit(nw, payload, "fill");
}

int gpuos_gpu_service_selftest(void)
{
    nv_state_t *nv = g_svc.nv;
    nvidia_stack_t *sp = g_svc.sp;
    NvHandle hs = 0x00C0FD20u, hd = 0x00C0FD21u;
    NvU64 sc = 0, dc = 0;
    int i, matches = 0, r;
    if (!g_svc.ready) { nv_printf(0, "[gpud] svc_selftest not ready\n"); return -1; }
    if (rm_alloc_mem(sp, nv, hs, 0x4000, (NvU32)(1u << 19), &sc) != NV_OK ||
        rm_alloc_mem(sp, nv, hd, 0x4000, (NvU32)(1u << 19), &dc) != NV_OK) {
        nv_printf(0, "[gpud] svc_selftest alloc failed\n");
        return -1;
    }
    {
        volatile NvU32 *s = (volatile NvU32 *)(uintptr_t)sc;
        volatile NvU32 *d = (volatile NvU32 *)(uintptr_t)dc;
        for (i = 0; i < 4096; i++) { s[i] = 0x77000000u + (NvU32)i; d[i] = 0; }
        __asm__ volatile("dsb sy" ::: "memory");
        r = gpuos_gpu_copy_phys(sc, dc, 0x4000);
        for (i = 0; i < 4096; i++) if (d[i] == s[i]) matches++;
        nv_printf(0, "[gpud] svc_selftest copy ret=%d match=%d/4096 d0=0x%x dlast=0x%x\n",
                r, matches, d[0], d[4095]);
    }
    (void)rm_free_obj(sp, nv, hs);
    (void)rm_free_obj(sp, nv, hd);
    return (matches == 4096) ? 0 : -1;
}


int gpuos_gpu_fill_smoke(NvU64 dst_cpu, NvU64 size, NvU32 value)
{
    volatile NvU32 *d = (volatile NvU32 *)(uintptr_t)dst_cpu;
    NvU32 i, match = 0;
    int r = gpuos_gpu_fill_phys(dst_cpu, value, size);
    for (i = 0; i < size / 4; i++)
        if (d[i] == value) match++;
    nv_printf(0, "[gpud] svc_fill_smoke ret=%d match=%u/%llu v0=0x%x\n",
            r, match, (unsigned long long)(size / 4), d[0]);
    return (r == 0 && match == size / 4) ? 0 : -1;
}


const char *gpuos_gpu_info_str(void)
{
    return g_svc.ready ? g_svc.info : "";
}
