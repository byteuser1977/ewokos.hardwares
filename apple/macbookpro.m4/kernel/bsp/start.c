#include <mm/mmu.h>
#include <mm/boot_pgt.h>
#include <stdint.h>
#include "hw_arch.h"

/*
 * Apple M4 early boot stage: build static page tables for
 *   - the identity window around .init/bootinfo/stacks,
 *   - its high-half alias (KERNEL_BASE + (phys - RAM_BASE)),
 *   - the AICv3, watchdog, UART and firmware framebuffer windows.
 *
 * The full kernel VM is built later by init_kernel_vm().
 */

#define NUM_PAGE_DIRS PAGE_DIR_NUM

_Static_assert(APPLE_M4_KERNEL_PHYS == APPLE_M4_LOAD_ADDRESS,
        "apple_m4_platform.h KERNEL_PHYS must match kernel/config.mk LOAD_ADDRESS");

static __attribute__((__aligned__(PAGE_DIR_SIZE)))
page_dir_entry_t startup_page_dir[NUM_PAGE_DIRS] = { 0 };

#if defined(PAGE_SIZE_16K)
#define BOOT_PAGE_TABLE_COUNT 32
static __attribute__((__aligned__(PAGE_DIR_SIZE)))
page_table_entry_t startup_page_tables[BOOT_PAGE_TABLE_COUNT][PAGE_DIR_NUM] = { 0 };
static boot_pgt_ctx_t boot_pgt = {
    .page_dir = startup_page_dir,
    .page_table_count = BOOT_PAGE_TABLE_COUNT,
    .page_tables = startup_page_tables,
};
#elif defined(PAGE_SIZE_64K)
#define BOOT_PAGE_TABLE_COUNT 16
static __attribute__((__aligned__(PAGE_DIR_SIZE)))
page_table_entry_t startup_page_tables[BOOT_PAGE_TABLE_COUNT][PAGE_DIR_NUM] = { 0 };
static boot_pgt_ctx_t boot_pgt = {
    .page_dir = startup_page_dir,
    .page_table_count = BOOT_PAGE_TABLE_COUNT,
    .page_tables = startup_page_tables,
};
#else
#define BOOT_PAGE_TABLE_COUNT 32
static __attribute__((__aligned__(PAGE_DIR_SIZE)))
page_table_entry_t startup_page_table[BOOT_PAGE_TABLE_COUNT * PAGE_DIR_NUM] = { 0 };
static boot_pgt_ctx_t boot_pgt = {
    .page_dir = startup_page_dir,
    .page_table_count = BOOT_PAGE_TABLE_COUNT,
    .page_tables = startup_page_table,
};
#endif

static void boot_pgt_init(void) {
    boot_pgt_ctx_init(&boot_pgt);
}

static void set_boot_pgt(uint64_t virt, uint64_t phy, uint32_t len, int is_dev) {
    boot_pgt_map_range(&boot_pgt, virt, phy, len, is_dev);
}

extern void load_boot_pgt(uint64_t page_table);
extern void apple_m4_install_vectors(void);

#ifndef APPLE_M4_QEMU_TEST
/* Identity-map low physical MMIO (0..256GB) with 32MB Device blocks so
 * UEFI RuntimeServices (U-Boot storage/MMIO drivers) can run with our page
 * tables active after ExitBootServices. L1 indices 0..3 sit below the
 * KERNEL_BASE window (index 4) and are unused in kernel_vm. */
static void boot_pgt_map_low_identity(void) {
    for (uint32_t l1 = 0; l1 < 4; l1++) {
        page_table_entry_t* l2 = boot_pgt_get_next_table(&boot_pgt,
                &startup_page_dir[l1]);
        for (uint32_t i = 0; i < PAGE_DIR_NUM; i++) {
            if (l2[i].EntryType != 0)
                continue;
            uint64_t va = ((uint64_t)l1 << PAGE_L1_SHIFT) |
                    ((uint64_t)i << PAGE_L2_SHIFT);
            volatile uint64_t* raw = (volatile uint64_t*)(void*)&l2[i];
            *raw = (va & ~0x1ffffffULL) | (1ULL << 63) | (1ULL << 10) | 1ULL;
        }
    }
}

/* Publish the early identity tables into the final kernel VM low half /
 * 1TiB DRAM window so UEFI runtime calls stay usable after TTBR switch. */
void apple_m4_add_identity_tables(page_dir_entry_t* vm) {
#ifndef APPLE_M4_QEMU_TEST
    for (uint32_t l1 = 0; l1 < 4; l1++) {
        if (vm[l1].EntryType == 0)
            vm[l1] = startup_page_dir[l1];
    }
    uint64_t dram = 0x10000000000ULL;
    uint32_t dl1 = PAGE_L1_INDEX(dram);
    if (vm[dl1].EntryType == 0)
        vm[dl1] = startup_page_dir[dl1];
#else
    (void)vm;
#endif
}

/* Identity-map DRAM (1TiB..1TiB+16GB) with 32MB block descriptors in the
 * early page tables so kernel code can call UEFI runtime SetVariable before
 * switching to the final kernel VM. Existing early-window page-table entries
 * are preserved. */
static void boot_pgt_map_dram_identity(void) {
    uint64_t base = 0x10000000000ULL;
    page_table_entry_t* l2 = boot_pgt_get_next_table(&boot_pgt,
            &startup_page_dir[PAGE_L1_INDEX(base)]);
    for (uint32_t i = 0; i < 512; i++) {
        uint64_t va = base + (uint64_t)i * 0x2000000ULL;
        uint32_t idx = PAGE_L2_INDEX(va);
        if (l2[idx].EntryType != 0)
            continue;
        volatile uint64_t* raw = (volatile uint64_t*)(void*)&l2[idx];
        *raw = (va & ~0x1ffffffULL) | (1ULL << 63) | 0x70dULL;
    }
}
#endif

/* Resolve the logical core id before the MMU is on.  The boot CPU is P0
 * (MPIDR 0x10100, logical 0); secondaries arrive through m1n1's spin-table
 * release slots with their real MPIDR. */
uint64_t arch_boot_entry(void) {
#ifdef APPLE_M4_QEMU_TEST
    return 0;
#else
    uint64_t mpidr;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    uint32_t cid = apple_m4_mpidr_to_core(mpidr);
    if (cid == 0xffffffffu) {
        for (;;)
            __asm__ volatile("wfi");
    }
    return (uint64_t)cid;
#endif
}

#ifndef APPLE_M4_QEMU_TEST
/* Boot.S calls this from EL2 before dropping to EL1: make the virtual
 * counter start from the physical system counter on every core. */
void arch_el2_boot_init(void) {
    __asm__ volatile("msr cntvoff_el2, xzr\n isb" ::: "memory");
}
#endif

void _boot_start(void) {
#ifndef APPLE_M4_QEMU_TEST
#endif
    boot_pgt_init();

    /* identity window around bootstrap code/bootinfo/stacks */
    set_boot_pgt(APPLE_M4_EARLY_WIN_BASE, APPLE_M4_EARLY_WIN_BASE,
            (uint32_t)APPLE_M4_EARLY_WIN_SIZE, 0);

    /* high-half alias for the same window (V2P/P2V convention) */
    set_boot_pgt(KERNEL_BASE + APPLE_M4_EARLY_WIN_VOFF, APPLE_M4_EARLY_WIN_BASE,
            (uint32_t)APPLE_M4_EARLY_WIN_SIZE, 0);

    /* AICv3 core+event linear window */
    set_boot_pgt(MMIO_BASE, APPLE_M4_MMIO_PHY,
            (uint32_t)APPLE_M4_MMIO_SIZE, 1);

    /* watchdog and UART dedicated windows */
    set_boot_pgt(MMIO_BASE + APPLE_M4_WDT_WIN_OFF, APPLE_M4_WDT_PHYS,
            (uint32_t)APPLE_M4_WDT_SIZE, 1);
    set_boot_pgt(MMIO_BASE + APPLE_M4_UART_WIN_OFF, APPLE_M4_UART_PHYS,
            (uint32_t)APPLE_M4_UART_SIZE, 1);
#ifndef APPLE_M4_QEMU_TEST
    /* reset-persistent debug scratch page */
    set_boot_pgt(MMIO_BASE + APPLE_M4_SCRATCH_WIN_OFF,
            APPLE_M4_SCRATCH_PHYS, (uint32_t)APPLE_M4_SCRATCH_SIZE, 1);
#endif

    /* firmware framebuffer window (geometry from bootinfo, if valid) */
    {
        uint64_t fb_phys = APPLE_M4_FB_DEFAULT_PHYS;
        uint32_t fb_len = APPLE_M4_FB_DEFAULT_PITCH * APPLE_M4_FB_DEFAULT_H;
        const apple_m4_bootinfo_t* bi =
            (const apple_m4_bootinfo_t*)(uintptr_t)APPLE_M4_BOOTINFO_PHYS;
        if (bi->magic == APPLE_M4_BOOTINFO_MAGIC && bi->fb_addr != 0) {
            fb_phys = bi->fb_addr;
            fb_len = bi->fb_pitch * bi->fb_height;
            if (fb_len < APPLE_M4_FB_MIN_SIZE)
                fb_len = (uint32_t)APPLE_M4_FB_MIN_SIZE;
        }
        fb_len = (fb_len + 0x3fffu) & ~0x3fffu;
        if (fb_len > APPLE_M4_FB_MAX_SIZE)
            fb_len = APPLE_M4_FB_MAX_SIZE;
        if (fb_phys != 0 && fb_len != 0)
            set_boot_pgt(MMIO_BASE + APPLE_M4_FB_WIN_OFF, fb_phys, fb_len, 1);
    }
#ifndef APPLE_M4_QEMU_TEST
    boot_pgt_map_dram_identity();
    boot_pgt_map_low_identity();
#endif

    load_boot_pgt((uint64_t)startup_page_dir);
#ifndef APPLE_M4_QEMU_TEST
#endif
    apple_m4_install_vectors();
#ifndef APPLE_M4_QEMU_TEST
#endif
}

/* PSCI/MPIDR secondaries reuse the immutable bootstrap tables (SMP later). */
void _boot_start_secondary(void) {
    load_boot_pgt((uint64_t)startup_page_dir);
    apple_m4_install_vectors();
}
