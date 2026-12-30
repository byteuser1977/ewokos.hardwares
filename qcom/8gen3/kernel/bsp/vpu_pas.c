/* QCOM8GEN3 Iris VPU (SC8280XP, PAS id 9) firmware authentication.
 *
 * The gaokun-vpu reference driver stages the signed qcvss8280.mbn into the
 * pil_video_mem carveout itself and issues the raw SCM PAS sequence through
 * its secure-call capcall.  ewokos has no generic secure-call door, so the
 * SCM half lives here (same model as the GPU / ADSP PAS doors):
 *
 *   PAS_INIT_IMAGE(9, metadata) -> PAS_MEM_SETUP(9, 0x86700000, span)
 *   -> PAS_AUTH_AND_RESET(9) -> mem_protect_video_var()
 *
 * Only PAS 9, the fixed gaokun3 pil_video_mem window and an owned DMA
 * metadata buffer are reachable; no caller-selected SMC function, PAS id or
 * destination address is accepted.
 */
#include <stdint.h>
#include <kernel/proc.h>
#include <kernel/kernel.h>
#include <kernel/system.h>
#include <mm/dma.h>
#include <mm/mmu.h>
#include <kprintf.h>
#include <qcom8gen3_vpu_pas.h>
#include <qcom8gen3_gpu_pas.h>
#include "scm-probe.h"

#define VPU_METADATA_MAX  (64U * 1024U)

#ifndef QCOM8GEN3_QEMU_TEST
extern void qcom8gen3_scm_smc(uint64_t regs[8]);

static int vpu_scm_call(uint32_t fn, uint32_t info, uint64_t a, uint64_t b,
        uint64_t c, uint64_t d, int fast, uint64_t *result) {
    uint64_t input[8] = { (fast ? 0xc2000000u : 0x42000000u) | fn,
        info, a, b, c, d, 0, 0 };
    uint64_t regs[8];
    unsigned n;

    for(n = 0; n < 1024; n++) {
        for(unsigned i = 0; i < 8; i++) regs[i] = input[i];
        __asm__ volatile("dsb sy" ::: "memory");
        qcom8gen3_scm_smc(regs);
        __asm__ volatile("dsb sy" ::: "memory");
        if(regs[0] != 1) break;
        input[0] = 1;
        input[6] = regs[6];
    }
    if((int64_t)regs[0] == -12) return QCOM8GEN3_VPU_PAS_BUSY;
    if(regs[0] == 2) return QCOM8GEN3_GPU_PAS_WAITQ;
    if(regs[0] != 0) return QCOM8GEN3_VPU_PAS_FAILED;
    *result = regs[1];
    return 0;
}

static int vpu_probe(void) {
    uint64_t result = 0;
    int ret;
    const uint32_t calls[] = {0x201, 0x202, 0x205};

    ret = vpu_scm_call(0x601, 1, 0x02000601, 0, 0, 0, 1, &result);
    if(ret) return ret;
    if(result != 1) return QCOM8GEN3_VPU_PAS_UNSUPPORTED;
    for(unsigned i = 0; i < sizeof(calls)/sizeof(calls[0]); i++) {
        ret = vpu_scm_call(0x601, 1, 0x02000000u | calls[i], 0, 0, 0, 0, &result);
        if(ret) return ret;
    }
    /* PAS advertisement is diagnostics only: Linux does not gate PAS_INIT on
       it, and a missing advertisement must not stop authentication. */
    ret = vpu_scm_call(0x207, 1, QCOM8GEN3_VPU_PAS_ID, 0, 0, 0, 0, &result);
    if(ret == QCOM8GEN3_VPU_PAS_BUSY) return ret;
    return 0;
}

static int owned_meta(ewokos_addr_t pa, ewokos_addr_t len) {
    proc_t *p = proc_get_proc(get_current_proc());
    uint32_t capacity = dma_size(p->info.pid, pa);

    return len && len <= VPU_METADATA_MAX && !(pa & 0xfff) &&
            capacity >= len;
}

/* Linux's qcom_scm_mem_protect_video_var(): svc 0x0c, cmd 0x08, four
 * value args.  The same ranges as the reference gaokun-vpu driver. */
static int vpu_video_var(void) {
    uint64_t result = 0;
    int ret = vpu_scm_call(0x0c08, 4, 0U, 0x25800000U, 0x01000000U,
            0x24800000U, 0, &result);
    if(ret == QCOM8GEN3_VPU_PAS_BUSY) return ret;
    return (ret == 0 && result == 0) ? 0 : QCOM8GEN3_VPU_PAS_ERR_VIDEO_VAR;
}
#endif

static int probed;
static int probe_rc;
static int booted;

uint64_t platform_control_vpu(uint64_t op, uint64_t arg, uint64_t size) {
#ifdef QCOM8GEN3_QEMU_TEST
    (void)op; (void)arg; (void)size;
    return QCOM8GEN3_VPU_PAS_UNSUPPORTED;
#else
    uint64_t result = 0;
    int ret;

    if(op == QCOM8GEN3_VPU_PAS_QUERY) {
        if(arg || size) return QCOM8GEN3_VPU_PAS_INVALID;
        if(!probed) {
            probe_rc = vpu_probe();
            probed = 1;
        }
        if(probe_rc == QCOM8GEN3_VPU_PAS_BUSY ||
                probe_rc == QCOM8GEN3_GPU_PAS_WAITQ)
            return probe_rc;
        if(probe_rc) return QCOM8GEN3_VPU_PAS_UNSUPPORTED;
        return QCOM8GEN3_VPU_ABI;
    }

    if(op == QCOM8GEN3_VPU_PAS_STATUS) {
        uint64_t state = 0;
        if(arg || size) return QCOM8GEN3_VPU_PAS_INVALID;
        if(booted) state |= QCOM8GEN3_VPU_STATE_BOOTED;
        return state;
    }

    if(!probed) {
        probe_rc = vpu_probe();
        probed = 1;
    }
    if(probe_rc == QCOM8GEN3_VPU_PAS_BUSY || probe_rc == QCOM8GEN3_GPU_PAS_WAITQ)
        return probe_rc;
    if(probe_rc) return QCOM8GEN3_VPU_PAS_UNSUPPORTED;

    if(op == QCOM8GEN3_VPU_PAS_INIT) {
        if(!owned_meta(arg, size)) return QCOM8GEN3_VPU_PAS_INVALID;
        ret = vpu_scm_call(0x201, 0x82, QCOM8GEN3_VPU_PAS_ID, arg, size, 0, 0,
                &result);
        if(ret) return ret == QCOM8GEN3_VPU_PAS_BUSY ? ret : QCOM8GEN3_VPU_PAS_ERR_INIT;
        return result ? QCOM8GEN3_VPU_PAS_ERR_INIT : 0;
    }

    if(op == QCOM8GEN3_VPU_PAS_MEM) {
        if(size || arg == 0 || arg > QCOM8GEN3_VPU_FW_SPAN || (arg & 0xfff))
            return QCOM8GEN3_VPU_PAS_INVALID;
        ret = vpu_scm_call(0x202, 3, QCOM8GEN3_VPU_PAS_ID, QCOM8GEN3_VPU_FW_PA,
                arg, 0, 0, &result);
        if(ret) return ret == QCOM8GEN3_VPU_PAS_BUSY ? ret : QCOM8GEN3_VPU_PAS_ERR_MEM;
        return result ? QCOM8GEN3_VPU_PAS_ERR_MEM : 0;
    }

    if(op == QCOM8GEN3_VPU_PAS_AUTH) {
        if(arg || size) return QCOM8GEN3_VPU_PAS_INVALID;
        ret = vpu_scm_call(0x205, 1, QCOM8GEN3_VPU_PAS_ID, 0, 0, 0, 0, &result);
        if(ret) return ret == QCOM8GEN3_VPU_PAS_BUSY ? ret : QCOM8GEN3_VPU_PAS_ERR_AUTH;
        if(result) return QCOM8GEN3_VPU_PAS_ERR_AUTH;
        booted = 1;
        ret = vpu_video_var();
        if(ret) {
            printf("qcom8gen3 vpu: mem_protect_video_var failed ret=%d\n", ret);
            return ret;
        }
        printf("qcom8gen3 vpu: VPU authenticated and out of reset\n");
        return 0;
    }

    if(op == QCOM8GEN3_VPU_PAS_STOP) {
        if(arg || size) return QCOM8GEN3_VPU_PAS_INVALID;
        if(!booted) return 0;
        ret = vpu_scm_call(0x206, 1, QCOM8GEN3_VPU_PAS_ID, 0, 0, 0, 0, &result);
        if(ret || result) return QCOM8GEN3_VPU_PAS_FAILED;
        booted = 0;
        return 0;
    }

    return QCOM8GEN3_VPU_PAS_INVALID;
#endif
}
