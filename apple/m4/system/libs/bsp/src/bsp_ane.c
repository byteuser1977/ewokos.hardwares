/*
 * bsp_ane.c - Apple M4 (T8132) Neural Engine C driver for EwokOS.
 *
 * User-space polled driver: maps the ANE MMIO/DART/PMGR windows, maps the
 * bootloader-preloaded ANE firmware into the three ANE DARTs, brings the
 * controller firmware up through its shared-memory mailbox protocol and
 * submits resident programs.
 *
 * Hardware/resource numbers from the M4 ADT:
 *   engine 0x5_0000_0000 (32 MiB), PMGR 0x3_8070_0000,
 *   DARTs 0x5_0180_0000 / 0x5_0182_0000 / 0x5_0184_0000,
 *   firmware __TEXT @ 0x1_0000_ab8_0000 (0xc0000),
 *            __DATA @ 0x1_0000_d78_0000 (0x2ac000).
 */
#include <bsp/bsp_ane.h>
#include <bsp/bsp_dart.h>
#include <ewoksys/dma.h>
#include <ewoksys/klog.h>
#include <ewoksys/kernel_tic.h>
#include <ewoksys/klog.h>
#include <ewoksys/kernel_tic.h>
#include <ewoksys/syscall.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include "bsp_ane_prog_data.h"

#define ANE_ENGINE_PHYS 0x500000000ULL
#define ANE_ENGINE_SIZE 0x2000000u
#define ANE_ENGINE_VA   0x66000000ULL

#define ANE_DART0_PHYS  0x501800000ULL
#define ANE_DART1_PHYS  0x501820000ULL
#define ANE_DART2_PHYS  0x501840000ULL
#define ANE_DART0_VA    0x65000000ULL
#define ANE_DART1_VA    0x65004000ULL
#define ANE_DART2_VA    0x65008000ULL

#define ANE_PMGR_PHYS   0x380700000ULL
#define ANE_PMGR_SIZE   0x14000u
#define ANE_PMGR_VA     0x6500c000ULL
#define ANE_PMGR_SYS    0x570u
#define ANE_PMGR_MPM    0xc000u
#define ANE_PMGR_CPU    0xc008u
#define ANE_PMGR_TD     0xc010u
#define ANE_PMGR_BASE   0xc018u

#define ANE_FW_TEXT_PHYS 0x10000ab8000ULL
#define ANE_FW_TEXT_SIZE 0xc0000ULL
#define ANE_FW_DATA_PHYS 0x10000d78000ULL
#define ANE_FW_DATA_SIZE 0x2ac000ULL

#define ANE_PAGE         0x4000u
#define ANE_WINDOW       0x10000000000ULL
#define ANE_IMAGE_END    (ANE_WINDOW + 0x36c000ULL)
#define ANE_HEAP_END     (ANE_WINDOW + 0x380000ULL)
#define ANE_CONTROL      (ANE_WINDOW + 0x384000ULL)
#define ANE_CONTROL_SIZE 0x40000u
#define ANE_IPC          (ANE_WINDOW + 0x3d0000ULL)
#define ANE_IPC_SIZE     0x14000u
#define ANE_EXTRA        (ANE_WINDOW + 0x3e8000ULL)
#define ANE_EXTRA_SIZE   0xf00000u
#define ANE_STATIC_IOVA  (ANE_WINDOW + 0x1400000ULL)
#define ANE_TENSOR_IOVA  (ANE_STATIC_IOVA + 5ULL * ANE_PAGE)
#define ANE_DYNAMIC_IOVA (ANE_WINDOW + 0x1600000ULL)
#define ANE_WINDOW_END   (ANE_WINDOW + 0x10000000ULL)
#define ANE_BOOT_SIZE    (ANE_EXTRA + ANE_EXTRA_SIZE - ANE_IMAGE_END)
#define ANE_COMMAND      (ANE_CONTROL + 0x300ULL)
#define ANE_BOOT_READY   0x08042006u

#define ANE_CPU_CONTROL  0x1600044u
#define ANE_DOORBELL     0x1884000u
#define ANE_IRQ_PENDING  0x188c000u
#define ANE_IRQ_ACK      0x1890000u
#define ANE_GPIO_BASE    0x1880020u
#define ANE_LOCAL_ACC0   0x18a4000u
#define ANE_LOCAL_ACC1   0x18a4008u

#define ANE_TENSOR_PAGES 10u

enum {
    CH_TERMINAL = 0,
    CH_IO = 1,
    CH_DEBUG = 2,
    CH_BUF_H2T = 3,
    CH_BUF_T2H = 4,
    CH_SHAREDMALLOC = 5,
    CH_IO_T2H = 6,
    CH_DATA_CHAIN_H2T = 7,
    CH_COUNT = 8
};

static const struct {
    const char* name;
    uint32_t kind;
    uint32_t slots;
} g_chan_desc[CH_COUNT] = {
    { "TERMINAL",       2, 768 },
    { "IO",             0, 16  },
    { "DEBUG",          0, 8   },
    { "BUF_H2T",        0, 64  },
    { "BUF_T2H",        1, 64  },
    { "SHAREDMALLOC",   1, 8   },
    { "IO_T2H",         1, 64  },
    { "DATA_CHAIN_H2T", 0, 16  },
};

typedef struct {
    uint64_t base;
    uint32_t count;
    uint32_t cursor;
} ane_channel_t;

typedef struct {
    uint64_t iova;
    uint64_t size;
    uint64_t label;
    uint8_t* va;
    int released;
} ane_shared_t;

typedef struct {
    int valid;
    int elapsed_valid;
    int done;
    uint64_t tag;
    uint32_t prog_id;
    uint32_t context_id;
    uint64_t elapsed_ns;
} ane_active_t;

static volatile uint8_t* g_engine;
static volatile uint8_t* g_pmgr;
static bsp_dart_hw_t g_dart[3];
static int g_dart_ready;
static uint8_t* g_boot;
static uint64_t g_boot_phys;
static uint8_t* g_static;
static uint64_t g_static_phys;
static uint8_t* g_tensors;
static uint64_t g_tensors_phys;
static ane_channel_t g_chan[CH_COUNT];
static ane_shared_t g_shared[16];
static int g_shared_count;
static uint64_t g_next_iova;
static int g_resident_valid;
static const bsp_ane_program_t* g_resident_prog;
static uint32_t g_resident_id;
static uint32_t g_resident_ctx;
static ane_active_t g_active;
static uint64_t g_next_tag = 1;
static uint32_t g_clock_hz;
static int g_inited;
static int g_stage;
int bsp_ane_last_stage(void) { return g_stage; }
#define ANE_FW_DATA_VA 0x6a000000ULL
static volatile uint8_t* g_fw_data_cpu;
static uint8_t* g_fw_snapshot;

static int ane_fw_snapshot_setup(void) {
    if (g_fw_data_cpu)
        return 0;
    ewokos_addr_t r = syscall3(SYS_MEM_MAP_NOCACHE,
            (ewokos_addr_t)ANE_FW_DATA_VA,
            (ewokos_addr_t)ANE_FW_DATA_PHYS,
            (ewokos_addr_t)ANE_FW_DATA_SIZE);
    if (r != (ewokos_addr_t)ANE_FW_DATA_VA)
        return -1;
    g_fw_data_cpu = (volatile uint8_t*)(uintptr_t)ANE_FW_DATA_VA;
    g_fw_snapshot = (uint8_t*)(uintptr_t)dma_alloc_cached(ANE_FW_DATA_SIZE);
    if (!g_fw_snapshot)
        return -1;
    memcpy(g_fw_snapshot, (const void*)g_fw_data_cpu, ANE_FW_DATA_SIZE);
    return 0;
}

static void ane_fw_restore(void) {
    if (!g_fw_data_cpu || !g_fw_snapshot)
        return;
    memcpy((void*)g_fw_data_cpu, g_fw_snapshot, ANE_FW_DATA_SIZE);
    __asm__ volatile("dsb sy" ::: "memory");
}


static inline void dsb_sy(void) { __asm__ volatile("dsb sy" ::: "memory"); }
static inline uint64_t ane_now_ns(void) { uint64_t t = 0; kernel_tic_nsec(&t); return t; }
static inline void ane_cpu_relax(void) { __asm__ volatile("yield" ::: "memory"); }
static inline uint32_t er32(uint32_t off) {
    return *(volatile uint32_t*)(g_engine + off);
}
static inline void ew32(uint32_t off, uint32_t v) {
    *(volatile uint32_t*)(g_engine + off) = v;
    dsb_sy();
}
static inline uint64_t er64(uint32_t off) {
    return *(volatile uint64_t*)(g_engine + off);
}
static inline void ew64(uint32_t off, uint64_t v) {
    *(volatile uint64_t*)(g_engine + off) = v;
    dsb_sy();
}

static uint64_t boot_rd64(uint64_t addr) {
    return *(volatile uint64_t*)(g_boot + (addr - ANE_IMAGE_END));
}
static void boot_wr64(uint64_t addr, uint64_t val) {
    *(volatile uint64_t*)(g_boot + (addr - ANE_IMAGE_END)) = val;
}
static uint64_t* boot_ptr(uint64_t addr) {
    return (uint64_t*)(g_boot + (addr - ANE_IMAGE_END));
}


/* ---- PMGR power domains ------------------------------------------------ */
static int pmgr_domain_on(uint32_t off) {
    volatile uint32_t* r = (volatile uint32_t*)(g_pmgr + off);
    uint32_t v = *r;
    v &= ~((1u << 28) | (1u << 9) | (1u << 8) | 0xfu);
    v |= 0xfu;
    *r = v;
    dsb_sy();
    for (int i = 0; i < 2000; i++) {
        if (((*r >> 4) & 0xfu) == 0xfu) {
            v = *r;
            v &= ~((1u << 9) | (1u << 8));
            v |= (1u << 28);
            *r = v;
            dsb_sy();
            return 0;
        }
        usleep(100);
    }
    return -1;
}


static void pmgr_domain_reset(uint32_t off) {
    volatile uint32_t* r = (volatile uint32_t*)(g_pmgr + off);
    uint32_t v = *r;
    *r = v | (1u << 10);
    dsb_sy();
    *r = (*r) | (1u << 31);
    dsb_sy();
    usleep(2000);
    *r = (*r) & ~(1u << 31);
    dsb_sy();
    *r = (*r) & ~(1u << 10);
    dsb_sy();
    usleep(2000);
}

static int ane_power_on(void);
static int pmgr_domain_off(uint32_t off) {
    volatile uint32_t* r = (volatile uint32_t*)(g_pmgr + off);
    uint32_t v = *r;
    v &= ~((1u << 28) | (1u << 9) | (1u << 8) | 0xfu);
    *r = v;
    dsb_sy();
    for (int i = 0; i < 2000; i++) {
        if (((*r >> 4) & 0xfu) == 0)
            return 0;
        usleep(100);
    }
    return -1;
}

static int ane_power_cycle(void) {
    pmgr_domain_off(ANE_PMGR_CPU);
    pmgr_domain_off(ANE_PMGR_BASE);
    pmgr_domain_off(ANE_PMGR_TD);
    pmgr_domain_off(ANE_PMGR_MPM);
    pmgr_domain_off(ANE_PMGR_SYS);
    usleep(20000);
    return ane_power_on();
}

static int ane_power_on(void) {
    if (pmgr_domain_on(ANE_PMGR_SYS) != 0 ||
            pmgr_domain_on(ANE_PMGR_TD) != 0 ||
            pmgr_domain_on(ANE_PMGR_BASE) != 0 ||
            pmgr_domain_on(ANE_PMGR_MPM) != 0 ||
            pmgr_domain_on(ANE_PMGR_CPU) != 0) {
        klog("ane: pmgr power-on failed\n");
        return -1;
    }
    pmgr_domain_reset(ANE_PMGR_BASE);
    pmgr_domain_reset(ANE_PMGR_TD);
    pmgr_domain_reset(ANE_PMGR_CPU);
    pmgr_domain_reset(ANE_PMGR_MPM);
    pmgr_domain_on(ANE_PMGR_MPM);
    pmgr_domain_on(ANE_PMGR_TD);
    pmgr_domain_on(ANE_PMGR_BASE);
    pmgr_domain_on(ANE_PMGR_CPU);
    return 0;
}

/* ---- DART setup -------------------------------------------------------- */
static int ane_map_all(uint64_t iova, uint64_t paddr, uint32_t size) {
    for (int i = 0; i < 3; i++) {
        if (bsp_dart_hw_map_flags(&g_dart[i], iova, paddr, size, BSP_DART_PTE_NO_CACHE) != 0) {
            klog("ane: dart%d map failed iova=%llx size=%x\n", i,
                    (unsigned long long)iova, size);
            return -1;
        }
    }
    return 0;
}

static int ane_dart_setup(void) {
    static const uint64_t dphys[3] = {
        ANE_DART0_PHYS, ANE_DART1_PHYS, ANE_DART2_PHYS
    };
    static const uint64_t dva[3] = {
        ANE_DART0_VA, ANE_DART1_VA, ANE_DART2_VA
    };
    for (int i = 0; i < 3; i++) {
        if (bsp_dart_hw_init(&g_dart[i], dva[i], dphys[i], 0) != 0) {
            klog("ane: dart%d init failed\n", i);
            return -1;
        }
    }
    if (ane_map_all(ANE_WINDOW, ANE_FW_TEXT_PHYS, ANE_FW_TEXT_SIZE) != 0 ||
            ane_map_all(ANE_WINDOW + ANE_FW_TEXT_SIZE, ANE_FW_DATA_PHYS,
                    ANE_FW_DATA_SIZE) != 0 ||
            ane_map_all(ANE_IMAGE_END, g_boot_phys, (uint32_t)ANE_BOOT_SIZE) != 0 ||
            ane_map_all(ANE_STATIC_IOVA, g_static_phys, 5u * ANE_PAGE) != 0 ||
            ane_map_all(ANE_TENSOR_IOVA, g_tensors_phys,
                    ANE_TENSOR_PAGES * ANE_PAGE) != 0)
        return -1;
    for (int i = 0; i < 3; i++) {
        if (bsp_dart_hw_activate(&g_dart[i]) != 0) {
            klog("ane: dart%d activate failed\n", i);
            return -1;
        }
        uint64_t ttbr = 1u | (g_dart[i].pt.top_phys >> 12);
        for (uint32_t sid = 0; sid < g_dart[i].num_streams; sid++) {
            g_dart[i].regs[0x1400u / 4u + sid] = (uint32_t)ttbr;
            g_dart[i].regs[0x1000u / 4u + sid] = 0x9u;
        }
        __asm__ volatile("dsb sy" ::: "memory");
        for (uint32_t sid = 0; sid < g_dart[i].num_streams; sid++) {
            g_dart[i].regs[0x80u / 4u] = (1u << 8) | sid;
            for (int spin = 0; spin < 100000; spin++) {
                if (!(g_dart[i].regs[0x80u / 4u] & (1u << 31)))
                    break;
            }
        }
    }
    g_dart_ready = 1;
    return 0;
}

/* ---- DMA arenas -------------------------------------------------------- */
static void* ane_dma(uint32_t size, uint64_t* phys) {
    ewokos_addr_t va = dma_alloc(size);
    if (va == 0)
        return NULL;
    ewokos_addr_t pa = dma_phy_addr(va);
    if (pa == 0 || (pa & (ANE_PAGE - 1u)) != 0) {
        klog("ane: dma align fail va=%llx pa=%llx size=%x\n",
                (unsigned long long)va, (unsigned long long)pa, size);
        dma_free(va);
        return NULL;
    }
    memset((void*)(uintptr_t)va, 0, size);
    *phys = (uint64_t)pa;
    return (void*)(uintptr_t)va;
}

/* ---- GPIO / channel helpers ------------------------------------------- */
static uint32_t ane_gpio(int index) {
    return er32(ANE_GPIO_BASE + 4u * (uint32_t)index);
}
static void ane_set_gpio(int index, uint32_t val) {
    ew32(ANE_GPIO_BASE + 4u * (uint32_t)index, val);
}
static int ane_wait_gpio(int index, uint32_t want) {
    uint64_t deadline = ane_now_ns() + 2000000000ULL;
    while (1) {
        if (ane_gpio(index) == want)
            return 0;
        if (ane_now_ns() >= deadline)
            break;
        ane_cpu_relax();
    }
    klog("ane: gpio%d wait %x got %x\n", index, want, ane_gpio(index));
    return -1;
}
static void ane_kick(int source) {
    dsb_sy();
    ew32(ANE_DOORBELL, 1u << source);
}

/* ---- shared-memory service / notifications ---------------------------- */
static ane_shared_t* ane_find_shared(uint64_t iova, uint32_t size) {
    for (int i = 0; i < g_shared_count; i++) {
        ane_shared_t* b = &g_shared[i];
        if (!b->released && b->label != 0 &&
                iova >= b->iova && iova + size <= b->iova + b->size)
            return b;
    }
    return NULL;
}

static int ane_allocate_shared(uint64_t size, uint64_t label) {
    if (size == 0 || size > 0x1000000ULL)
        return -1;
    size = (size + ANE_PAGE - 1u) & ~(uint64_t)(ANE_PAGE - 1u);
    uint64_t iova = g_next_iova;
    if (iova + size + ANE_PAGE > ANE_WINDOW_END)
        return -1;
    if (g_shared_count >= (int)(sizeof(g_shared) / sizeof(g_shared[0])))
        return -1;
    uint64_t phys = 0;
    uint8_t* va = ane_dma((uint32_t)size, &phys);
    if (va == NULL)
        return -1;
    if (ane_map_all(iova, phys, (uint32_t)size) != 0)
        return -1;
    ane_shared_t* b = &g_shared[g_shared_count++];
    b->iova = iova;
    b->size = size;
    b->label = label;
    b->va = va;
    b->released = 0;
    g_next_iova = iova + size + ANE_PAGE;
    return g_shared_count;
}

static void ane_notification(uint64_t addr, uint32_t size) {
    if ((addr & 7u) != 0 || size != 96)
        return;
    ane_shared_t* b = ane_find_shared(addr, size);
    if (b == NULL)
        return;
    volatile uint64_t* p = (volatile uint64_t*)(b->va + (addr - b->iova));
    uint32_t op = (uint32_t)(p[0] >> 32);
    if (op != 0x300)
        return;
    uint64_t tag = p[1];
    uint64_t ids = p[2];
    uint32_t kind = (uint32_t)(p[3] >> 32);
    uint32_t pid = (uint32_t)ids;
    uint32_t ctx = (uint32_t)(ids >> 32);
    if (!(g_active.valid && g_active.tag == tag &&
            g_active.prog_id == pid && g_active.context_id == ctx))
        return;
    if (kind == 1 && !g_active.elapsed_valid) {
        uint64_t start = p[8], end = p[9];
        if (start != 0 && end > start && g_clock_hz != 0) {
            g_active.elapsed_ns = (end - start) * 1000000000ULL / g_clock_hz;
            g_active.elapsed_valid = 1;
        }
    }
}

static void ane_service(void) {
    uint32_t pend = er32(ANE_IRQ_PENDING);
    if (pend) ew32(ANE_IRQ_ACK, pend);
    for (int source = CH_SHAREDMALLOC; source <= CH_IO_T2H; source++) {
        ane_channel_t* ch = &g_chan[source];
        if (ch->count == 0)
            continue;
        for (uint32_t n = 0; n < ch->count; n++) {
            uint64_t slot = ch->base + (uint64_t)ch->cursor * 64u;
            uint64_t first = boot_rd64(slot);
            if (first & 1u)
                break;
            dsb_sy();
            uint64_t size = boot_rd64(slot + 8);
            uint64_t label = boot_rd64(slot + 16);
            if (first == 0 && size == 0 && label == 0)
                break;
            if (source == CH_SHAREDMALLOC) {
                if (first == 0) {
                    int cookie = ane_allocate_shared(size, label);
                    if (cookie <= 0)
                        break;
                    boot_wr64(slot + 8, 0);
                    boot_wr64(slot + 16, (uint64_t)cookie);
                    dsb_sy();
                    boot_wr64(slot, g_shared[cookie - 1].iova | 1u);
                } else {
                    ane_shared_t* b = ane_find_shared(first, 0);
                    if (b != NULL)
                        b->released = 1;
                    boot_wr64(slot, first | 1u);
                }
            } else {
                uint64_t addr = first & ~3ULL;
                ane_notification(addr, (uint32_t)size);
                boot_wr64(slot, first | 1u);
            }
            ane_kick(source);
            ch->cursor = (ch->cursor + 1u) % ch->count;
        }
    }
}

static int ane_command(int channel, uint64_t* words, uint32_t size) {
    ane_channel_t* ch = &g_chan[channel];
    if (ch->count == 0 || words == NULL || size < 8 || size > 0x2000u)
        return -1;
    uint32_t nwords = (size + 7u) / 8u;
    uint64_t slot = ch->base + (uint64_t)ch->cursor * 64u;
    if ((boot_rd64(slot) & 1u) == 0)
        return -1;
    uint64_t op = words[0] >> 32;
    uint64_t* cmd = boot_ptr(ANE_COMMAND);
    for (uint32_t i = 0; i < nwords; i++)
        cmd[i] = words[i];
    boot_wr64(slot + 8, size);
    for (uint32_t i = 2; i < 8; i++)
        boot_wr64(slot + (uint64_t)i * 8u, 0);
    dsb_sy();
    boot_wr64(slot, ANE_COMMAND);
    ane_kick(channel);
    int ok = 0;
    uint64_t deadline = ane_now_ns() + 2000000000ULL;
    while (ane_now_ns() < deadline) {
        ane_service();
        if (boot_rd64(slot) == (ANE_COMMAND | 1u)) {
            ok = 1;
            break;
        }
        ane_cpu_relax();
    }
    if (!ok) {
        klog("ane: command %llx timed out ch=%d\n",
                (unsigned long long)op, channel);
        return -1;
    }
    dsb_sy();
    ch->cursor = (ch->cursor + 1u) % ch->count;
    for (uint32_t i = 0; i < nwords; i++)
        words[i] = cmd[i];
    if ((words[0] >> 32) != op) {
        klog("ane: command %llx returned %llx\n", (unsigned long long)op,
                (unsigned long long)(words[0] >> 32));
        return -1;
    }
    return 0;
}

/* ---- firmware boot ----------------------------------------------------- */
static int ane_bootstrap(void) {
    memset(g_boot, 0, (size_t)ANE_BOOT_SIZE);
    dsb_sy();
    for (int i = 0; i < 8; i++)
        ane_set_gpio(i, 0);
    ane_set_gpio(6, 1);
    ew32(ANE_CPU_CONTROL, 0x10);
    if (ane_wait_gpio(7, ANE_BOOT_READY) != 0) { g_stage = 611; return -1; }
    uint32_t count = ane_gpio(0);
    uint32_t args_off = ane_gpio(1);
    if (count != CH_COUNT || args_off + 0x1000u > ANE_IPC_SIZE ||
            ane_gpio(2) != (uint32_t)(ANE_WINDOW >> 32) ||
            ane_gpio(3) != ANE_EXTRA_SIZE) {
        klog("ane: bootstrap mismatch count=%u args=%x hi=%x extra=%x\n",
                count, args_off, ane_gpio(2), ane_gpio(3));
        g_stage = 612;
        return -1;
    }
    boot_wr64(ANE_CONTROL + 0x08, ANE_IPC);
    boot_wr64(ANE_CONTROL + 0x10, ANE_HEAP_END);
    boot_wr64(ANE_CONTROL + 0x18, ANE_WINDOW_END - ANE_HEAP_END);
    boot_wr64(ANE_CONTROL + 0x20, ANE_EXTRA);
    boot_wr64(ANE_CONTROL + 0x28, ANE_EXTRA_SIZE);
    boot_wr64(ANE_CONTROL + 0x50, (uint64_t)args_off | 1u);
    boot_wr64(ANE_CONTROL + 0x58, ANE_CONTROL);
    boot_wr64(ANE_CONTROL + 0x60, ANE_CONTROL_SIZE);
    dsb_sy();
    ane_set_gpio(0, (uint32_t)ANE_CONTROL);
    ane_set_gpio(1, (uint32_t)(ANE_CONTROL >> 32));
    ane_set_gpio(7, ~ANE_BOOT_READY);
    if (ane_wait_gpio(7, ANE_BOOT_READY) != 0) { g_stage = 613; return -1; }
    if (((uint64_t)ane_gpio(0) | ((uint64_t)ane_gpio(1) << 32)) != ANE_IPC) { g_stage = 614; return -1; }

    memset(g_chan, 0, sizeof(g_chan));
    for (uint32_t i = 0; i < count; i++) {
        uint64_t desc = ANE_IPC + (uint64_t)i * 256u;
        char name[65];
        for (int j = 0; j < 8; j++) {
            uint64_t w = boot_rd64(desc + (uint64_t)j * 8u);
            memcpy(&name[j * 8], &w, 8);
        }
        name[64] = 0;
        uint64_t kind_source = boot_rd64(desc + 0x40);
        uint32_t kind = (uint32_t)kind_source;
        uint32_t source = (uint32_t)(kind_source >> 32);
        uint32_t slots = (uint32_t)boot_rd64(desc + 0x48);
        uint64_t base = boot_rd64(desc + 0x50);
        if (source >= CH_COUNT || kind != g_chan_desc[source].kind ||
                slots == 0 || (base & 63u) != 0 ||
                base < ANE_IPC + 256u * count ||
                base + (uint64_t)slots * 64u > ANE_IPC + ANE_IPC_SIZE ||
                strcmp(name, g_chan_desc[source].name) != 0) {
            klog("ane: bad channel %u name=%s src=%u kind=%u slots=%u\n",
                    i, name, source, kind, slots);
            g_stage = 615;
            return -1;
        }
        g_chan[source].base = base;
        g_chan[source].count = slots;
        g_chan[source].cursor = 0;
    }
    for (int source = 0; source < CH_COUNT; source++) {
        if (g_chan_desc[source].kind == 0) {
            for (uint32_t slot = 0; slot < g_chan[source].count; slot++)
                boot_wr64(g_chan[source].base + (uint64_t)slot * 64u, 1);
        }
    }
    dsb_sy();
    ane_set_gpio(3, ANE_BOOT_READY);
    if (ane_wait_gpio(3, 0) != 0) { g_stage = 616; return -1; }

    uint64_t c[2] = { 4ULL << 32, 0 };
    if (ane_command(CH_IO, c, 12) != 0) { g_stage = 617; return -1; }
    uint64_t z[2] = { 0, 0 };
    if (ane_command(CH_IO, z, 12) != 0) { g_stage = 618; return -1; }
    uint64_t cfg[2] = { 3ULL << 32, 0 };
    if (ane_command(CH_IO, cfg, 16) != 0) { g_stage = 619; return -1; }
    g_clock_hz = (uint32_t)cfg[1];
    if (g_clock_hz == 0) { g_stage = 620; return -1; }
    return 0;
}

/* ---- program residency / dispatch ------------------------------------- */
static inline uint64_t pack32(uint32_t lo, uint32_t hi) {
    return (uint64_t)lo | ((uint64_t)hi << 32);
}

static void sw64(uint64_t* base, uint32_t byte_off, const uint64_t* src, uint32_t n) {
    uint64_t* p = (uint64_t*)((uint8_t*)base + byte_off);
    for (uint32_t i = 0; i < n; i++)
        p[i] = src[i];
}

static int ane_terminate_resident(void) {
    if (!g_resident_valid)
        return 0;
    uint64_t ids = (uint64_t)g_resident_id | ((uint64_t)g_resident_ctx << 32);
    uint64_t cmd1[2] = { 0x203ULL << 32, ids };
    uint64_t cmd2[2] = { 0x201ULL << 32, (uint64_t)g_resident_id };
    g_resident_valid = 0;
    if (ane_command(CH_IO, cmd1, 16) != 0)
        return -1;
    return ane_command(CH_IO, cmd2, 12);
}

static int ane_make_resident(const bsp_ane_program_t* prog) {
    if (g_resident_valid && g_resident_prog == prog)
        return 0;
    if (ane_terminate_resident() != 0)
        return -1;
    memset(g_static, 0, 5u * ANE_PAGE);
    uint64_t* sd = (uint64_t*)g_static;
    uint32_t tw = prog->text_words;
    for (uint32_t i = 0; i < tw; i += 2) {
        uint32_t lo = prog->text[i];
        uint32_t hi = (i + 1 < tw) ? prog->text[i + 1] : 0;
        sd[i / 2] = pack32(lo, hi);
    }
    uint64_t one16[1] = { pack32(1, 16) };
    sw64(sd, ANE_PAGE, one16, 1);
    uint64_t nres[1] = { pack32(0, (uint32_t)prog->resources_count) };
    sw64(sd, ANE_PAGE + 512u, nres, 1);

    int out_index = prog->resources_count - 1;
    int order[8];
    int norder = 0;
    order[norder++] = out_index;
    for (int i = 0; i < out_index; i++)
        order[norder++] = i;
    for (int k = 0; k < norder; k++) {
        const bsp_ane_resource_t* r = &prog->resources[order[k]];
        uint64_t ordinal = (uint64_t)k;
        uint64_t words[6] = {
            pack32(1, r->id), ordinal, r->output ? 2u : 1u, 0,
            (uint64_t)r->span, 0xffffu
        };
        sw64(sd, ANE_PAGE + 520u + (uint32_t)k * 48u, words, 6);
    }

    uint64_t op[8];
    memset(op, 0, sizeof(op));
    int oe = 0;
    op[oe++] = pack32(1, 0);
    op[oe++] = pack32(16, (uint32_t)(1 + prog->zero_resource + prog->resources_count));
    op[oe++] = pack32(0, 2);
    if (prog->zero_resource)
        op[oe++] = pack32(1, 3);
    for (int k = 0; k < norder; k++) {
        const bsp_ane_resource_t* r = &prog->resources[order[k]];
        op[oe++] = pack32(r->selector, r->id);
    }
    sw64(sd, 2u * ANE_PAGE, op, (uint32_t)oe);
    uint64_t p3[7] = { 1, 24, 32, pack32(1, 3), 0, 1, pack32(0xffffffffu, 4) };
    sw64(sd, 3u * ANE_PAGE, p3, 7);
    uint32_t text_size = tw * 4u;
    uint64_t p4[5] = { 1, pack32(0, 1), 0, 0, (uint64_t)text_size };
    sw64(sd, 4u * ANE_PAGE, p4, 5);

    uint64_t page = ANE_STATIC_IOVA;
    uint64_t load[56];
    memset(load, 0, sizeof(load));
    load[0] = 0x200ULL << 32;
    load[55] = 0xffffffffu;
    struct {
        int slot;
        uint32_t resource;
        uint32_t attr;
        uint64_t addr;
        uint64_t size;
    } entries[6] = {
        { 0, 1002, 4, page + 1u * ANE_PAGE, 520u + 48u * (uint64_t)prog->resources_count },
        { 1, 3,    3, ANE_TENSOR_IOVA, ANE_PAGE },
        { 2, 2,    4, page + 0u * ANE_PAGE, text_size },
        { 3, 1003, 4, page + 2u * ANE_PAGE, 1040u },
        { 4, 1004, 4, page + 3u * ANE_PAGE, 56u },
        { 6, 1005, 4, page + 4u * ANE_PAGE, 40u },
    };
    for (int e = 0; e < 6; e++) {
        if (entries[e].resource == 3 && !prog->zero_resource)
            continue;
        int start = 1 + entries[e].slot * 6;
        load[start + 0] = pack32(1, entries[e].resource);
        load[start + 1] = entries[e].attr;
        load[start + 2] = 1;
        load[start + 3] = entries[e].addr;
        load[start + 4] = entries[e].size;
        load[start + 5] = 0;
    }
    if (ane_command(CH_IO, load, 448) != 0)
        return -1;
    uint32_t id = (uint32_t)load[55];
    if (id == 0xffffffffu)
        return -1;
    uint64_t create[75];
    memset(create, 0, sizeof(create));
    create[0] = 0x202ULL << 32;
    create[1] = (uint64_t)id;
    if (ane_command(CH_IO, create, 600) != 0)
        return -1;
    uint32_t ctx = (uint32_t)(create[1] >> 32);
    if (ctx == 0xffffffffu)
        return -1;
    g_resident_prog = prog;
    g_resident_id = id;
    g_resident_ctx = ctx;
    g_resident_valid = 1;
    return 0;
}

static int ane_dispatch(const bsp_ane_program_t* prog,
        const uint8_t* const* inputs, uint8_t* const* outputs,
        uint64_t* elapsed_ns) {
    if (ane_make_resident(prog) != 0)
        return -1;
    uint64_t cmd[405];
    memset(cmd, 0, sizeof(cmd));
    uint64_t tag = g_next_tag++;
    cmd[0] = 0x20cULL << 32;
    cmd[1] = (uint64_t)g_resident_id | ((uint64_t)g_resident_ctx << 32);
    cmd[3] = 3;
    cmd[4] = tag;
    cmd[5] = (uint64_t)prog->resources_count;
    for (int i = 0; i < prog->resources_count; i++) {
        const bsp_ane_resource_t* r = &prog->resources[i];
        uint8_t* dst = g_tensors + (size_t)r->page * ANE_PAGE;
        uint8_t* src = NULL;
        if (r->output) {
            memset(dst, 0, r->size);
        } else {
            src = (inputs != NULL) ? (uint8_t*)inputs[i] : NULL;
            if (src == NULL)
                memset(dst, 0, r->size);
            else
                memcpy(dst, src, r->size);
        }
        int slot = 12 + i * 6;
        cmd[slot + 0] = 1u | ((uint64_t)r->id << 32);
        cmd[slot + 1] = r->output ? 1u : 0u;
        cmd[slot + 2] = 3;
        cmd[slot + 3] = ANE_TENSOR_IOVA + (uint64_t)r->page * ANE_PAGE;
        cmd[slot + 4] = r->size;
        cmd[slot + 5] = 0;
    }
    memset(&g_active, 0, sizeof(g_active));
    g_active.valid = 1;
    g_active.tag = tag;
    g_active.prog_id = g_resident_id;
    g_active.context_id = g_resident_ctx;
    if (ane_command(CH_DATA_CHAIN_H2T, cmd, 3240) != 0) {
        g_active.valid = 0;
        return -1;
    }
    int ok = 0;
    uint64_t deadline = ane_now_ns() + 2000000000ULL;
    while (ane_now_ns() < deadline) {
        ane_service();
        if (g_active.elapsed_valid) {
            ok = 1;
            break;
        }
        ane_cpu_relax();
    }
    g_active.valid = 0;
    if (!ok) {
        klog("ane: job %llu timeout\n", (unsigned long long)tag);
        return -1;
    }
    for (int i = 0; i < prog->resources_count; i++) {
        const bsp_ane_resource_t* r = &prog->resources[i];
        if (r->output && outputs && outputs[i]) {
            const uint8_t* src = g_tensors + (size_t)r->page * ANE_PAGE;
            memcpy(outputs[i], src, r->size);
        }
    }
    if (elapsed_ns)
        *elapsed_ns = g_active.elapsed_valid ? g_active.elapsed_ns : 0;
    return 0;
}

/* ---- built-in program metadata ---------------------------------------- */
static const bsp_ane_resource_t g_square_res[] = {
    { .id = 1, .selector = 6, .size = 0x4000, .span = 0x4000, .page = 1, .output = 0 },
    { .id = 0, .selector = 5, .size = 0x4000, .span = 0x4000, .page = 6, .output = 1 },
};
static const bsp_ane_resource_t g_conv_res[] = {
    { .id = 1, .selector = 6, .size = 0x10000, .span = 0x10000, .page = 1, .output = 0 },
    { .id = 4, .selector = 7, .size = 0x2000,  .span = 0x2000,  .page = 5, .output = 0 },
    { .id = 0, .selector = 5, .size = 0x10000, .span = 0x10000, .page = 6, .output = 1 },
};
static const bsp_ane_resource_t g_pool_res[] = {
    { .id = 1, .selector = 6, .size = 0x4000, .span = 0x4000, .page = 1, .output = 0 },
    { .id = 0, .selector = 5, .size = 0x4000, .span = 0x2000, .page = 6, .output = 1 },
};
static const bsp_ane_program_t g_progs[3] = {
    { "square", ane_square_text, 77, g_square_res, 2, 1 },
    { "conv_relu", ane_convrelu_text, 119, g_conv_res, 3, 0 },
    { "max_pool", ane_maxpool_text, 65, g_pool_res, 2, 0 },
};

const bsp_ane_program_t* bsp_ane_program(int kind) {
    if (kind < 1 || kind > 3)
        return NULL;
    return &g_progs[kind - 1];
}

int bsp_ane_run(const bsp_ane_program_t* prog,
        const uint8_t* const* inputs, uint8_t* const* outputs,
        uint64_t* elapsed_ns) {
    if (!g_inited || prog == NULL)
        return -1;
    int ret = ane_dispatch(prog, inputs, outputs, elapsed_ns);
    if (ret != 0) {
        ew32(ANE_CPU_CONTROL, 0);
        pmgr_domain_reset(ANE_PMGR_CPU);
        pmgr_domain_reset(ANE_PMGR_TD);
        ane_fw_restore();
    }
    return ret;
}

int bsp_ane_init(void) {
    if (g_inited)
        return 0;
    g_stage = 1;
    if (syscall3(SYS_MEM_MAP, ANE_ENGINE_VA, ANE_ENGINE_PHYS, ANE_ENGINE_SIZE) != ANE_ENGINE_VA ||
            syscall3(SYS_MEM_MAP, ANE_PMGR_VA, ANE_PMGR_PHYS, ANE_PMGR_SIZE) != ANE_PMGR_VA) {
        klog("ane: mmio map failed\n");
        g_stage = 2;
        return -1;
    }
    g_engine = (volatile uint8_t*)(uintptr_t)ANE_ENGINE_VA;
    g_pmgr = (volatile uint8_t*)(uintptr_t)ANE_PMGR_VA;
    g_stage = 3;
    if (ane_power_cycle() != 0) { g_stage = 31; return -1; }
    g_boot = ane_dma((uint32_t)ANE_BOOT_SIZE, &g_boot_phys);
    g_static = ane_dma(5u * ANE_PAGE, &g_static_phys);
    g_tensors = ane_dma(ANE_TENSOR_PAGES * ANE_PAGE, &g_tensors_phys);
    if (g_boot == NULL || g_static == NULL || g_tensors == NULL) {
        klog("ane: dma alloc failed\n");
        g_stage = 4;
        return -1;
    }
    if (ane_fw_snapshot_setup() != 0) { g_stage = 45; return -1; }
    g_stage = 5;
    if (ane_dart_setup() != 0) { g_stage = 51; return -1; }
    ew64(ANE_LOCAL_ACC0, 3);
    ew64(ANE_LOCAL_ACC1, 3);
    ew32(ANE_CPU_CONTROL, 0);
    g_next_iova = ANE_DYNAMIC_IOVA;
    g_shared_count = 0;
    g_resident_valid = 0;
    g_resident_prog = NULL;
    g_stage = 6;
    if (ane_bootstrap() != 0) {
        klog("ane: firmware bootstrap failed\n");
        if (g_stage == 6) g_stage = 61;
        return -1;
    }
    g_inited = 1;
    g_stage = 7;
    return 0;
}


void bsp_ane_shutdown(void) {
    if (!g_inited)
        return;
    ew32(ANE_CPU_CONTROL, 0);
    pmgr_domain_reset(ANE_PMGR_CPU);
    pmgr_domain_reset(ANE_PMGR_TD);
    ane_fw_restore();
    pmgr_domain_off(ANE_PMGR_CPU);
    pmgr_domain_off(ANE_PMGR_BASE);
    pmgr_domain_off(ANE_PMGR_TD);
    pmgr_domain_off(ANE_PMGR_MPM);
    pmgr_domain_off(ANE_PMGR_SYS);
    g_inited = 0;
}
