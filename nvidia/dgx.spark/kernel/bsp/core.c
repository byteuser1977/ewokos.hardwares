#include <kernel/core.h>
#include <kernel/system.h>
#include <kernel/smp/ipi.h>
#include "hw_arch.h"

#ifdef KERNEL_SMP

extern void timer_enable_el0_cnt_access(void);
extern void timer_disable_local(void);

extern void dgx_gic_dump_state(void);
extern void dgx_log_early_dump(void);
extern void dgx_diag_dump(uint32_t stage);
void arch_early_log_dump(void) {
    dgx_diag_dump(1);
    dgx_log_early_dump();
}
void arch_smp_report(void) {
    dgx_gic_dump_state();
    dgx_diag_dump(2);
    dgx_log_early_dump();
}
void arch_diag_stage(uint32_t stage) {
    dgx_diag_dump(stage);
}
void cpu_core_ready(uint32_t core_id) {
    timer_disable_local();
    gic_v3_core_init(core_id);
    set_vector_table((ewokos_addr_t)&interrupt_table_start);
    timer_enable_el0_cnt_access();
    ipi_enable(core_id);
    __irq_enable();
}

inline uint32_t get_cpu_cores(void) {
    return dgx_core_count();
}

/* PSCI CPU_ON (SMCCC SMC, arm64 calling convention).  SBSA platforms expose
 * PSCI through the EL3 secure monitor (TF-A / FF-A firmware). */
#define PSCI_CPU_ON_AARCH64 0xC4000003UL
#define DGX_PSCI_CTX_MAGIC  0x5A5A0000ULL

typedef struct {
    uint64_t a0;
    uint64_t a1;
    uint64_t a2;
    uint64_t a3;
} arm_smccc_res_t;

extern void arm_smccc_smc(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
        uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
        arm_smccc_res_t* res);

extern char __entry[];

volatile uint32_t dgx_ap_stage[DGX_MAX_CORES];
void arch_smp_ap_stage(uint32_t cid, uint32_t st) {
    if (cid < DGX_MAX_CORES)
        dgx_ap_stage[cid] = st;
}
uint32_t arch_smp_ap_stage_get(uint32_t cid) {
    return cid < DGX_MAX_CORES ? dgx_ap_stage[cid] : 0;
}
uint32_t arch_slave_resolve_core(uint32_t boot_core_id, uint32_t detected_cid) {
    if (boot_core_id > 0 && boot_core_id < DGX_MAX_CORES)
        return boot_core_id;
    return detected_cid;
}

void start_core(uint32_t core_id) {
    if (core_id >= dgx_core_count())
        return;

    uint64_t target_mpidr = dgx_core_mpidr(core_id);
    arm_smccc_res_t res;

    flush_dcache();
    uint64_t ctx = DGX_PSCI_CTX_MAGIC | (core_id & 0xFFFFu);
    arm_smccc_smc(PSCI_CPU_ON_AARCH64, target_mpidr,
            (uint64_t)__entry, ctx, 0, 0, 0, 0, &res);
    if (res.a0 != 0) {
        dgx_dbg_puts("dgx: CPU_ON core ");
        dgx_dbg_dec(core_id);
        dgx_dbg_puts(" failed: ");
        dgx_dbg_hex(res.a0);
        dgx_dbg_puts("\n");
    }
}

#endif
