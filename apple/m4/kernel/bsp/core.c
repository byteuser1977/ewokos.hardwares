#include <kernel/core.h>
#include <kernel/system.h>
#include <kernel/smp/ipi.h>
#include "hw_arch.h"

#ifndef APPLE_M4_QEMU_TEST
uint32_t arch_core_id(void) {
    uint64_t mpidr;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr) : : "memory");
    uint32_t cid = apple_m4_mpidr_to_core(mpidr);
    return cid == 0xffffffffu ? 0u : cid;
}
#endif

#ifdef KERNEL_SMP

extern char __entry[];

void start_core(uint32_t core_id) {
    if (core_id == 0u || core_id >= APPLE_M4_CORES)
        return;
    volatile apple_m4_scratch_t* s = apple_m4_scratch();
    if (s)
        s->smp_start_state[core_id] = 1;
    uint64_t rel = apple_m4_cpu_release_addr(core_id);
    if (rel == 0) {
        if (s)
            s->smp_start_state[core_id] = 2;
        return;
    }
    uint64_t page = rel & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t off = rel & (uint64_t)(PAGE_SIZE - 1);
    volatile uint64_t* slot = (volatile uint64_t*)(P2V(page) + off);
    uint64_t before = *slot;
    if (s) {
        s->smp_slot_before[core_id] = before;
        s->smp_start_state[core_id] = 3;
    }
    *slot = (uint64_t)(uintptr_t)__entry;
    __asm__ volatile("dsb sy\nsev" ::: "memory");
    if (s) {
        s->smp_slot_after[core_id] = *slot;
        s->smp_start_state[core_id] = 4;
        __asm__ volatile("dsb sy" ::: "memory");
    }
}

void cpu_core_ready(uint32_t core_id) {
    timer_disable_local();
    set_vector_table((ewokos_addr_t)&interrupt_table_start);
    ipi_enable(core_id);
}

uint32_t get_cpu_cores(void) {
    return APPLE_M4_CORES;
}

void ipi_enable(uint32_t core_id) {
    if (core_id == get_core_id())
        apple_m4_ipi_sr_clear();
}

void ipi_clear(uint32_t core_id) {
    if (core_id == get_core_id())
        apple_m4_ipi_sr_clear();
}

void ipi_send(uint32_t core_id) {
    uint32_t cpu;
    uint32_t cluster;
    if (core_id == 0u) {
        cluster = 1;
        cpu = 0;
    } else if (core_id <= 6u) {
        cluster = 0;
        cpu = core_id - 1u;
    } else if (core_id <= 9u) {
        cluster = 1;
        cpu = core_id - 6u;
    } else {
        return;
    }
    uint64_t val = (uint64_t)(cpu & 0xffu) |
            ((uint64_t)(cluster & 0xffu) << 16);
    apple_m4_ipi_rr_global(val);
}

#endif
