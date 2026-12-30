/* SPDX-License-Identifier: GPL-2.0-only */
/* ewokos hardware layer for the gaokun3 SPMI key reader: map the arbiter
 * windows through SYS_MEM_MAP at the reference device VAs and provide the
 * bounded register access the ported state machine expects. */
#include "gaokun_keys.h"

#include <ewoksys/kernel_tic.h>
#include <ewoksys/syscall.h>
#include <syscalls.h>

static int hw_map(void* ctx, uintptr_t va, uint64_t pa, uint32_t size) {
    (void)ctx;
    return syscall3(SYS_MEM_MAP, (ewokos_addr_t)va, (ewokos_addr_t)pa, (ewokos_addr_t)size) ==
                   (ewokos_addr_t)va
               ? 0
               : -1;
}

static int hw_read32(void* ctx, uintptr_t address, uint32_t* value) {
    (void)ctx;
    __asm__ volatile("dmb sy" ::: "memory");
    *value = *(volatile uint32_t*)address;
    __asm__ volatile("dmb sy" ::: "memory");
    return 0;
}

static void hw_write32(void* ctx, uintptr_t address, uint32_t value) {
    (void)ctx;
    __asm__ volatile("dmb sy" ::: "memory");
    *(volatile uint32_t*)address = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

/* Sub-200us waits spin on CNTVCT (the SPMI status poll asks for 5us); the
 * longer waits sleep.  This is the reference's bounded delay, unchanged. */
static void hw_delay_us(void* ctx, unsigned us) {
    uint64_t freq;
    uint64_t start;
    uint64_t ticks;

    (void)ctx;
    if (us > 200U) {
        usleep(us);
        return;
    }
    __asm__ volatile("mrs %0, CNTFRQ_EL0" : "=r"(freq));
    __asm__ volatile("isb; mrs %0, CNTVCT_EL0" : "=r"(start)::"memory");
    ticks = (uint64_t)us * freq / 1000000ULL;
    for (;;) {
        uint64_t now;
        __asm__ volatile("isb; mrs %0, CNTVCT_EL0" : "=r"(now)::"memory");
        if (now - start >= ticks)
            break;
    }
}

static uint64_t hw_mono_time_ns(void* ctx) {
    uint64_t ns = 0;

    (void)ctx;
    if (kernel_tic_nsec(&ns) != 0)
        return 0;
    return ns;
}

int gaokun_keys_hw_open(gaokun_keys_ops_s* ops) {
    if (ops == NULL)
        return -1;
    ops->ctx = NULL;
    ops->map = hw_map;
    ops->read32 = hw_read32;
    ops->write32 = hw_write32;
    ops->delay_us = hw_delay_us;
    ops->mono_time_ns = hw_mono_time_ns;
    return 0;
}
