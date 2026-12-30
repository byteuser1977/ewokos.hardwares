#include <kernel/kernel.h>
#include <kprintf.h>
#include <stdint.h>
#include "hw_arch.h"

#define PLATFORM_RESET 1u
#define PLATFORM_GPU_TLBI 2u
#define PLATFORM_GPU_TLBI_ASID 3u
#define WDT_CUR        0x10u
#define WDT_BITE       0x14u
#define WDT_CTRL       0x1cu
#define WDT_REF_HZ     24000000u
#define WDT_RESET_S    2u

ewokos_addr_t platform_control_arch(ewokos_addr_t op, ewokos_addr_t arg,
        ewokos_addr_t size) {
    (void)arg;
    (void)size;
    if (op == PLATFORM_GPU_TLBI) {
#ifndef APPLE_M4_QEMU_TEST
        __asm__ volatile("dsb sy\n"
                         ".inst 0xd508811f\n" /* tlbi vmalle1os */
                         "dsb sy\n"
                         "isb\n" ::: "memory");
#endif
        return 0;
    }
    if (op == PLATFORM_GPU_TLBI_ASID) {
#ifndef APPLE_M4_QEMU_TEST
        uint64_t operand = ((uint64_t)arg & 0xffffu) << 48;
        __asm__ volatile("mov x0, %0\n"
                         "dsb sy\n"
                         ".inst 0xd5088140\n" /* tlbi aside1os, x0 */
                         "dsb sy\n"
                         "isb\n" :: "r"(operand) : "x0", "memory");
#endif
        return 0;
    }
    if (op != PLATFORM_RESET)
        return (ewokos_addr_t)-1;
#ifdef APPLE_M4_QEMU_TEST
    return (ewokos_addr_t)-1;
#else
    volatile uint32_t* wdt = (volatile uint32_t*)(uintptr_t)
        (MMIO_BASE + APPLE_M4_WDT_WIN_OFF);
    kout_str("apple-m4: platform reset\n");
    __asm__ volatile("dsb sy" ::: "memory");
    wdt[WDT_CUR >> 2] = 0u;
    wdt[WDT_BITE >> 2] = WDT_REF_HZ * WDT_RESET_S;
    __asm__ volatile("dsb sy" ::: "memory");
    wdt[WDT_CTRL >> 2] = 4u; /* RESET_EN */
    __asm__ volatile("dsb sy" ::: "memory");
    for (;;)
        __asm__ volatile("wfi");
#endif
}
