#include <stdint.h>
#include <mm/mmu.h>
#include "hw_arch.h"

/*
 * Runtime SBSA Generic Watchdog driver (GB10).
 *
 * The frames come from the ACPI GTDT watchdog platform-timer entry (parsed by
 * the loader and copied into bootinfo; acpi.c cross-checks them).  The kernel
 * arms the watchdog in start.c right after the MMU is on; user space takes
 * over through SYS_PLATFORM_CTL (pet/start/stop/status) and stops petting if
 * the boot or console fails, so the hardware resets back to the firmware default boot
 * path.  Single-stage mode: WS0 is ignored, WS1 resets at the timeout.
 */

uint64_t dgx_wdt_ctrl_phy = 0;
uint64_t dgx_wdt_refresh_phy = 0;
uint32_t dgx_wdt_gsiv = 0;
uint32_t dgx_wdt_flags = 0;
int dgx_wdt_present = 0;

static volatile uint8_t* wdt_ctrl(void) {
    if (!dgx_wdt_present || dgx_wdt_ctrl_phy == 0)
        return 0;
    return (volatile uint8_t*)(MMIO_BASE + DGX_WDT_CTRL_WIN_OFF +
            (dgx_wdt_ctrl_phy & (PAGE_SIZE - 1)));
}

static volatile uint8_t* wdt_refresh(void) {
    if (!dgx_wdt_present || dgx_wdt_refresh_phy == 0)
        return 0;
    return (volatile uint8_t*)(MMIO_BASE + DGX_WDT_REFRESH_WIN_OFF +
            (dgx_wdt_refresh_phy & (PAGE_SIZE - 1)));
}

static inline uint32_t rd32(volatile uint8_t* b, uint32_t off) {
    return *(volatile uint32_t*)(b + off);
}
static inline void wr32(volatile uint8_t* b, uint32_t off, uint32_t v) {
    *(volatile uint32_t*)(b + off) = v;
}

static inline uint64_t read_cntfrq(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v ? v : 31250000ULL;
}

int dgx_wdt_start(uint32_t timeout_sec) {
    volatile uint8_t* ctrl = wdt_ctrl();
    if (!ctrl)
        return -1;
    if (timeout_sec == 0)
        timeout_sec = DGX_WDT_RUN_TIMEOUT;
    uint32_t iidr = rd32(ctrl, 0xFCC);
    uint32_t ver = (iidr >> 16) & 0xFu;
    uint64_t frq = read_cntfrq();
    /* Single-stage: WS1 fires at WOR * 2 => WOR = cntfrq * timeout / 2. */
    uint64_t wor = (frq / 2ULL) * timeout_sec;
    if (wor == 0)
        wor = frq;

    wr32(ctrl, 0x000, 0);                 /* stop while programming */
    __asm__ volatile("dsb sy" ::: "memory");
    if (ver == 0) {
        if (wor > 0xFFFFFFFFULL)
            wor = 0xFFFFFFFFULL;
        wr32(ctrl, 0x008, (uint32_t)wor);
    } else {
        wr32(ctrl, 0x008, (uint32_t)wor);
        wr32(ctrl, 0x00C, (uint32_t)(wor >> 32));
    }
    __asm__ volatile("dsb sy" ::: "memory");
    wr32(ctrl, 0x000, 1);                 /* EN + explicit refresh (WCV) */
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

void dgx_wdt_pet(void) {
    volatile uint8_t* r = wdt_refresh();
    if (!r)
        return;
    wr32(r, 0x000, 0);                    /* WRR: any write refreshes */
    __asm__ volatile("dsb sy" ::: "memory");
}

void dgx_wdt_stop(void) {
    volatile uint8_t* ctrl = wdt_ctrl();
    if (!ctrl)
        return;
    wr32(ctrl, 0x000, 0);
    __asm__ volatile("dsb sy" ::: "memory");
}

uint32_t dgx_wdt_status(void) {
    volatile uint8_t* ctrl = wdt_ctrl();
    if (!ctrl)
        return 0;
    uint32_t wcs = rd32(ctrl, 0x000);
    uint32_t st = 1u;                     /* present */
    if (wcs & (1u << 0)) st |= 2u;        /* EN  */
    if (wcs & (1u << 1)) st |= 4u;        /* WS0 */
    if (wcs & (1u << 2)) st |= 8u;        /* WS1 */
    return st;
}

int dgx_wdt_reset_caused(void) {
    volatile uint8_t* ctrl = wdt_ctrl();
    if (!ctrl)
        return 0;
    return (rd32(ctrl, 0x000) & (1u << 2)) ? 1 : 0;
}
