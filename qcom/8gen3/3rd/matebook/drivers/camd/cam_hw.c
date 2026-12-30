/* SPDX-License-Identifier: GPL-2.0-only */
#include "cam_hw.h"
#include <ewoksys/klog.h>
#include <ewoksys/syscall.h>
#include <syscalls.h>
#include <unistd.h>

#define OE (1U << 9)
#define OUT (1U << 1)

uint32_t cam_rd(uintptr_t base, unsigned offset) {
    uint32_t value = *(volatile uint32_t*)(base + offset);
    __asm__ volatile("dmb oshld" ::: "memory");
    return value;
}

void cam_wr(uintptr_t base, unsigned offset, uint32_t value) {
    __asm__ volatile("dmb oshst" ::: "memory");
    *(volatile uint32_t*)(base + offset) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

void cam_mb(void) {
    __asm__ volatile("dsb sy" ::: "memory");
}

static int hw_map(uintptr_t va, uintptr_t pa, unsigned size) {
    return syscall3(SYS_MEM_MAP, (ewokos_addr_t)va, (ewokos_addr_t)pa, (ewokos_addr_t)size) ==
                   (ewokos_addr_t)va
               ? 0
               : -1;
}

static uint64_t fine_cnt(void) {
    uint64_t v;

    __asm__ volatile("isb; mrs %0, CNTVCT_EL0" : "=r"(v)::"memory");
    return v;
}

static uint64_t fine_hz(void) {
    static uint64_t hz;

    if (hz == 0)
        __asm__ volatile("mrs %0, CNTFRQ_EL0" : "=r"(hz));
    return hz;
}

void cam_delay_us(unsigned us) {
    if (us > 200U) {
        usleep(us);
        return;
    }
    uint64_t ticks = (uint64_t)us * fine_hz() / 1000000ULL;
    uint64_t start = fine_cnt();

    while (fine_cnt() - start < ticks)
        ;
}

uint64_t cam_time_us(void) {
    uint64_t hz = fine_hz();
    if (hz == 0)
        return 0;
    return fine_cnt() * 1000000ULL / hz;
}

uint64_t cam_time_ns(void) {
    uint64_t hz = fine_hz();
    if (hz == 0)
        return 0;
    return fine_cnt() * 1000000000ULL / hz;
}

int cam_hw_map(void) {
    static int mapped;

    if (mapped)
        return 0;
    if (hw_map(CAMCC_VA, CAMCC_PA, CAMCC_SIZE) != 0 ||
        hw_map(CSIPHY3_VA, CSIPHY3_PA, CSIPHY3_SIZE) != 0 ||
        hw_map(CSID3_VA, CSID3_PA, CSID3_SIZE) != 0 || hw_map(VFE3_VA, VFE3_PA, VFE3_SIZE) != 0 ||
        hw_map(GCC_VA, GCC_PA, GCC_SIZE) != 0 || hw_map(TLMM_VA, TLMM_PA, TLMM_SIZE) != 0 ||
        hw_map(RSC_VA, RSC_PA, RSC_SIZE) != 0 || hw_map(CMDDB_VA, CMDDB_PA, CMDDB_SIZE) != 0 ||
        hw_map(APPS_SMMU_VA, APPS_SMMU_PA, APPS_SMMU_SIZE) != 0) {
        slog("camera: MMIO map failed\n");
        return -1;
    }
    mapped = 1;
    return 0;
}

static uint32_t gpio_rd(unsigned pin, unsigned offset) {
    return cam_rd(TLMM_VA, pin * 0x1000U + offset);
}

static void gpio_wr(unsigned pin, unsigned offset, uint32_t value) {
    cam_wr(TLMM_VA, pin * 0x1000U + offset, value);
}

void cam_pinmux_gpio(unsigned pin, unsigned pull) {
    uint32_t ctl = gpio_rd(pin, 0);

    /* CTL: bits 5:2 func 0 (GPIO), 8:6 drive 0 (2 mA), 1:0 pull. */
    ctl &= ~((0x0fU << 2) | (7U << 6) | 3U);
    ctl |= (pull & 3U);
    gpio_wr(pin, 0, ctl);
    (void)gpio_rd(pin, 0);
}

void cam_pinmux_func(unsigned pin, unsigned func) {
    uint32_t ctl = gpio_rd(pin, 0);

    ctl &= ~(0x0fU << 2);
    ctl |= ((func & 0x0fU) << 2);
    gpio_wr(pin, 0, ctl);
    (void)gpio_rd(pin, 0);
}

void cam_gpio_output(unsigned pin, int high) {
    uint32_t ctl = gpio_rd(pin, 0);

    gpio_wr(pin, 4, high ? gpio_rd(pin, 4) | OUT : gpio_rd(pin, 4) & ~OUT);
    ctl &= ~(0x0fU << 2);
    gpio_wr(pin, 0, ctl | OE);
}

void cam_gpio_release(unsigned pin, int released) {
    if (released) {
        gpio_wr(pin, 0, gpio_rd(pin, 0) & ~OE);
    } else {
        gpio_wr(pin, 4, gpio_rd(pin, 4) & ~OUT);
        gpio_wr(pin, 0, gpio_rd(pin, 0) | OE);
    }
}

int cam_gpio_level(unsigned pin) {
    return !!(gpio_rd(pin, 4) & 1U);
}