#include <mm/mmu.h>
#include <mm/boot_pgt.h>
#include <stdint.h>
#include "hw_arch.h"

/*
 * DGX Spark early boot stage: build page tables that map
 *   - the physical load address identity (the pre-MMU .init code runs there
 *     and keeps executing with the MMU on),
 *   - the high-half kernel alias (KERNEL_BASE + (phys - RAM_BASE)),
 *   - the UART/MMIO window (8250 console at 0x16A00000).
 *
 * GICD/GICR physical bases are only known after the kernel parses the ACPI
 * MADT, so they are installed later by arch_vm().  The real kernel VM is
 * built by init_kernel_vm().
 */

#define NUM_PAGE_DIRS PAGE_DIR_NUM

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
extern void dgx_install_vectors(void);

/* ---- early SBSA GWDT arming (MMU-on bootstrap stage) -------------------
 * The loader publishes the GTDT watchdog frames in the bootinfo page.  Map
 * them into the dedicated MMIO_BASE slots before load_boot_pgt() and arm the
 * hardware watchdog right after the MMU is on, so a kernel failure before
 * init_kernel_vm()/userspace still resets back to the firmware default boot path.
 * Protocol matches upstream sbsa_gwdt: single stage (WS0 ignored, WS1 reset),
 * WOR = (cntfrq/2)*timeout, WCS.EN write also refreshes WCV.
 */
static inline uint32_t wdt_rd32(uint64_t base, uint32_t off) {
    return *(volatile uint32_t*)(uintptr_t)(base + off);
}
static inline void wdt_wr32(uint64_t base, uint32_t off, uint32_t v) {
    *(volatile uint32_t*)(uintptr_t)(base + off) = v;
}

static void early_wdt_arm(uint64_t ctrl_va, uint64_t refresh_va) {
    uint32_t iidr = wdt_rd32(ctrl_va, 0xFCC);
    uint32_t ver = (iidr >> 16) & 0xFu;
    uint64_t frq;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq));
    if (frq == 0)
        frq = 31250000ULL;
    uint64_t wor = (frq / 2ULL) * DGX_WDT_BOOT_TIMEOUT;
    if (wor == 0)
        wor = frq;
    /* Take the watchdog down while programming its offset register. */
    wdt_wr32(ctrl_va, 0x000, 0);
    __asm__ volatile("dsb sy" ::: "memory");
    if (ver == 0) {
        if (wor > 0xFFFFFFFFULL)
            wor = 0xFFFFFFFFULL;
        wdt_wr32(ctrl_va, 0x008, (uint32_t)wor);
    } else {
        wdt_wr32(ctrl_va, 0x008, (uint32_t)wor);
        wdt_wr32(ctrl_va, 0x00C, (uint32_t)(wor >> 32));
    }
    __asm__ volatile("dsb sy" ::: "memory");
    /* EN write performs the explicit refresh that loads WCV. */
    wdt_wr32(ctrl_va, 0x000, 1);
    __asm__ volatile("dsb sy" ::: "memory");
    (void)refresh_va;
}

void _boot_start(void) {
    boot_pgt_init();

    set_boot_pgt(DGX_EARLY_WIN_BASE, DGX_EARLY_WIN_BASE,
            (uint32_t)DGX_EARLY_WIN_SIZE, 0);

    set_boot_pgt(KERNEL_BASE + DGX_EARLY_WIN_VOFF, DGX_EARLY_WIN_BASE,
            (uint32_t)DGX_EARLY_WIN_SIZE, 0);

    /* UART window: 0x16A00000 lives at offset 0xA00000. */
    set_boot_pgt(MMIO_BASE, DGX_MMIO_PHY, (uint32_t)DGX_MMIO_SIZE, 1);

    /* Read the loader's GTDT watchdog frames (MMU off, identity RAM). */
    uint64_t wdt_ctrl = 0, wdt_refresh = 0;
    const dgx_bootinfo_t* bi =
        (const dgx_bootinfo_t*)(uintptr_t)DGX_BOOTINFO_PHYS;
    if (bi->magic == DGX_BOOTINFO_MAGIC && bi->version >= DGX_BOOTINFO_VERSION &&
            bi->wdt_ctrl_phy != 0 && bi->wdt_refresh_phy != 0 &&
            (bi->wdt_flags & 4u) == 0) {  /* 4 = ACPI_GTDT_WATCHDOG_SECURE */
        wdt_ctrl = bi->wdt_ctrl_phy;
        wdt_refresh = bi->wdt_refresh_phy;
        set_boot_pgt(MMIO_BASE + DGX_WDT_CTRL_WIN_OFF,
                ALIGN_DOWN(wdt_ctrl, PAGE_SIZE), (uint32_t)DGX_WDT_WIN_SIZE, 1);
        set_boot_pgt(MMIO_BASE + DGX_WDT_REFRESH_WIN_OFF,
                ALIGN_DOWN(wdt_refresh, PAGE_SIZE), (uint32_t)DGX_WDT_WIN_SIZE, 1);
    }

    load_boot_pgt((uint64_t)startup_page_dir);
    dgx_install_vectors();

    if (wdt_ctrl != 0) {
        uint64_t ctrl_va = MMIO_BASE + DGX_WDT_CTRL_WIN_OFF +
                (wdt_ctrl & (PAGE_SIZE - 1));
        uint64_t refresh_va = MMIO_BASE + DGX_WDT_REFRESH_WIN_OFF +
                (wdt_refresh & (PAGE_SIZE - 1));
        early_wdt_arm(ctrl_va, refresh_va);
    }
}

/* PSCI secondaries reuse the immutable bootstrap table; rebuilding it would
 * race with another core executing through the same mappings. */
void _boot_start_secondary(void) {
    load_boot_pgt((uint64_t)startup_page_dir);
    dgx_install_vectors();
}
