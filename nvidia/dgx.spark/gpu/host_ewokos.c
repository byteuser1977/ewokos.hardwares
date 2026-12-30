/* EwokOS host services for the ported NVIDIA open RM (GPUOS shim). */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>
#include <ewoksys/kernel_tic.h>
#include <dgx_spark.h>
#include "gpuos_host.h"

void gpuos_console_puts(const char *s) {
    if (s)
        kout(s, (uint32_t)strlen(s));
}

void *gpuos_alloc(gpuos_size_t size) {
    return malloc((size_t)size);
}

void gpuos_free(void *ptr) {
    free(ptr);
}

/* Identity-mapped contiguous physical pages from high RAM (4GiB..128GiB are
 * below EwokOS KERNEL_BASE=256GiB, so VA==PA keeps the RM's identity
 * assumptions from GPUOS). */
extern int nv_printf(unsigned int level, const char *fmt, ...);
struct gpuos_alloc_rec { uint64_t pa; uint64_t len; };
static struct gpuos_alloc_rec g_alloc_rec[64];
static int g_alloc_n;
static int gpuos_rec_alloc(uint64_t pa, uint64_t len) {
    if (g_alloc_n < 64) { g_alloc_rec[g_alloc_n].pa = pa; g_alloc_rec[g_alloc_n].len = len; g_alloc_n++; }
    return 0;
}
static uint64_t g_pool_base, g_pool_size, g_pool_next;
static int g_pool_logged;
struct pool_free_block { uint64_t off, len; };
static struct pool_free_block g_pool_free[1024];
static int g_pool_free_n;

void gpuos_set_alloc_pool(uint64_t base, uint64_t size)
{
    g_pool_base = base; g_pool_size = size; g_pool_next = 0;
    g_pool_free_n = 0;
    g_pool_logged = 0;
}

static int pool_free_alloc(uint64_t bytes, uint64_t *off_out) {
    for (int i = 0; i < g_pool_free_n; i++) {
        struct pool_free_block *b = &g_pool_free[i];
        if (b->len < bytes)
            continue;
        uint64_t off = b->off;
        b->off += bytes;
        b->len -= bytes;
        if (b->len == 0) {
            g_pool_free[i] = g_pool_free[--g_pool_free_n];
        }
        *off_out = off;
        return 1;
    }
    return 0;
}

static void pool_free_add(uint64_t off, uint64_t bytes) {
    if (bytes == 0 || off >= g_pool_size)
        return;
    if (bytes > g_pool_size - off)
        bytes = g_pool_size - off;
    for (int i = 0; i < g_pool_free_n; i++) {
        struct pool_free_block *b = &g_pool_free[i];
        if (b->off + b->len == off) {
            b->len += bytes;
            /* coalesce with following block */
            for (int j = 0; j < g_pool_free_n; j++) {
                if (j == i) continue;
                struct pool_free_block *n = &g_pool_free[j];
                if (n->off == b->off + b->len) {
                    b->len += n->len;
                    g_pool_free[j] = g_pool_free[--g_pool_free_n];
                    if (j < i) i--;
                    j = -1;
                }
            }
            return;
        }
        if (off + bytes == b->off) {
            b->off = off;
            b->len += bytes;
            for (int j = 0; j < g_pool_free_n; j++) {
                if (j == i) continue;
                struct pool_free_block *n = &g_pool_free[j];
                if (n->off + n->len == b->off) {
                    b->off = n->off;
                    b->len += n->len;
                    g_pool_free[j] = g_pool_free[--g_pool_free_n];
                    if (j < i) i--;
                    j = -1;
                }
            }
            return;
        }
    }
    if (g_pool_free_n < (int)(sizeof(g_pool_free) / sizeof(g_pool_free[0]))) {
        g_pool_free[g_pool_free_n].off = off;
        g_pool_free[g_pool_free_n].len = bytes;
        g_pool_free_n++;
    }
}

void *gpuos_alloc_pages(gpuos_size_t npages) {
    uint64_t bytes = (uint64_t)npages * 4096ULL;
    if (bytes == 0 || bytes > 0xFFFFFFF0ULL)
        return NULL;
    ewokos_addr_t pa = 0;
    int from_pool = 0, mapped = 0;
    if (g_pool_base != 0) {
        uint64_t off = 0;
        if (pool_free_alloc(bytes, &off)) {
            pa = g_pool_base + off;
            from_pool = 1;
            mapped = 1;
        } else {
            off = (g_pool_next + 0xFFFULL) & ~0xFFFULL;
            if (off + bytes <= g_pool_size) {
                pa = g_pool_base + off;
                g_pool_next = off + bytes;
                from_pool = 1;
            } else if (!g_pool_logged) {
                g_pool_logged = 1;
                nv_printf(0, "[gpud] pool exhausted need=%llu used=%llu/%llu (fallback)\n",
                        (unsigned long long)bytes, (unsigned long long)g_pool_next,
                        (unsigned long long)g_pool_size);
            }
        }
    }
    if (!from_pool) {
        uint64_t abytes = bytes + 0x200000ULL;
        pa = syscall3(SYS_ALLOC_PHY_CONTIG, (ewokos_addr_t)abytes,
                (ewokos_addr_t)0x80000000ULL, (ewokos_addr_t)0x80000000ULL);
        if (pa == 0)
            pa = syscall3(SYS_ALLOC_PHY_CONTIG, (ewokos_addr_t)abytes,
                    (ewokos_addr_t)0x400000000ULL, (ewokos_addr_t)0x800000000ULL);
        if (pa == 0) {
            nv_printf(0, "[gpud] alloc_pages failed pa=0 bytes=%llu\n", (unsigned long long)bytes);
            return NULL;
        }
        pa = (pa + 0x1FFFFFULL) & ~0x1FFFFFULL;
    }
    if (!mapped) {
        ewokos_addr_t va = syscall3(SYS_MEM_MAP_NOCACHE, pa, pa, (ewokos_addr_t)bytes);
        if (va != pa) {
            if (!from_pool) syscall1(SYS_FREE_PHY_CONTIG, pa);
            else pool_free_add((uint64_t)pa - g_pool_base, bytes);
            return NULL;
        }
    }
    memset((void *)(uintptr_t)pa, 0, (size_t)bytes);
    if (!from_pool)
        gpuos_rec_alloc(pa, bytes);
    return (void *)(uintptr_t)pa;
}

void gpuos_free_pages(void *ptr, gpuos_size_t npages) {
    if (!ptr)
        return;
    uint64_t pa = (uint64_t)(uintptr_t)ptr;
    uint64_t bytes = (uint64_t)npages * 4096ULL;
    if (g_pool_base != 0 && pa >= g_pool_base && pa < g_pool_base + g_pool_size) {
        pool_free_add(pa - g_pool_base, bytes);
        return;
    }
    syscall1(SYS_FREE_PHY_CONTIG, (ewokos_addr_t)pa);
}

gpuos_u64 gpuos_virt_to_phys(void *va) {
    return (gpuos_u64)(uintptr_t)va;
}

void *gpuos_phys_to_virt(gpuos_u64 pa) {
    return (void *)(uintptr_t)pa;
}

gpuos_u64 gpuos_time_ns(void) {
    uint64_t ns = 0;
    if (kernel_tic_nsec(&ns) != 0)
        ns = kernel_tic_ms(0) * 1000000ULL;
    return (gpuos_u64)ns;
}

void gpuos_stall_us(gpuos_u64 us) {
    uint64_t end = gpuos_time_ns() + us * 1000ULL;
    for (;;) {
        uint64_t now = gpuos_time_ns();
        if (now >= end)
            break;
        uint64_t rem_us = (end - now) / 1000ULL;
        if (rem_us > 500)
            usleep((useconds_t)(rem_us > 2000 ? 1000 : rem_us));
    }
}

int gpuos_irq_register(void (*handler)(void *), void *arg) {
    (void)handler; (void)arg;
    return -1;
}
unsigned int gpuos_apic_id(void) { return 0; }
unsigned int gpuos_in_isr(void) { return 0; }

void gpuos_pat_init_wc(void) { }
int gpuos_map_mmio_uc(gpuos_u64 phys, gpuos_u64 size) {
    (void)phys; (void)size; return 0;
}
int gpuos_map_mmio_wc(gpuos_u64 phys, gpuos_u64 size) {
    (void)phys; (void)size; return 0;
}
int gpuos_set_mem_uc(gpuos_u64 phys, gpuos_u64 size) {
    (void)phys; (void)size; return 0;
}
int gpuos_set_mem_wb(gpuos_u64 phys, gpuos_u64 size) {
    (void)phys; (void)size; return 0;
}

int gpuos_conout_off;
int gpuos_gfx_get_fb(unsigned long long *phys, unsigned *w, unsigned *h,
        unsigned *depth, unsigned *pitch, unsigned long long *size) {
    (void)phys; (void)w; (void)h; (void)depth; (void)pitch; (void)size;
    return 0;
}
void gpuos_gfx_set_fb(volatile void *fb, unsigned w, unsigned h, unsigned pitch) {
    (void)fb; (void)w; (void)h; (void)pitch;
}
void gpuos_gfx_enable(int on) { (void)on; }

#define GPUOS_SNAP_MAX 16
unsigned long gpuos_test_fmc_addr = 0ULL;
static uint32_t g_snap[GPUOS_SNAP_MAX][200];
static uint32_t g_snap_seq;

static int gpuos_pci_cfg_rd(unsigned off, uint32_t *out)
{
    dgx_pci_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.seg = 0x0f; c.bus = 1; c.dev = 0; c.fn = 0; c.width = 4; c.off = off;
    if (syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_PCI_CFG_READ,
                 (ewokos_addr_t)&c, sizeof(c)) != 0)
        return -1;
    *out = c.val;
    return 0;
}

void gpuos_pre_cot_snapshot(void)
{
    if (g_snap_seq >= 2)
        return;
    uint32_t *s = g_snap[g_snap_seq % GPUOS_SNAP_MAX];
    int k = 0;
    volatile uint32_t *b = (volatile uint32_t *)(uintptr_t)0x24000000ULL;
    g_snap_seq++;
    s[k++] = 0x534e5030u;
    s[k++] = g_snap_seq;
    s[k++] = b[0x0 / 4];
    s[k++] = b[0xa00 / 4];
    s[k++] = b[0x5e0 / 4];
    for (int i = 0; i < 64; i++)
        s[k++] = b[(0x1400 + i * 4) / 4];
    for (int i = 0; i < 0x140 / 4; i++)
        s[k++] = b[(0x840000 + i * 4) / 4];
    for (int off = 0; off <= 0x7c; off += 4) {
        uint32_t v = 0;
        gpuos_pci_cfg_rd((unsigned)off, &v);
        s[k++] = v;
    }
    for (int off = 0x2e0; off <= 0x2f4; off += 4) {
        uint32_t v = 0;
        gpuos_pci_cfg_rd((unsigned)off, &v);
        s[k++] = v;
    }
    s[k] = (uint32_t)k;
    k++;
}

#define RW_H 8192
static uint32_t rw_a[RW_H], rw_v[RW_H], rw_s[RW_H];
static volatile int rw_rec = 1;
void gpuos_regwr_hook(unsigned int a, unsigned int v, unsigned int sz)
{
    if (!rw_rec || a == 0 || a >= 0x10000000u)
        return;
    uint32_t h = (a * 2654435761u) & (RW_H - 1);
    for (uint32_t i = 0; i < RW_H; i++) {
        uint32_t idx = (h + i) & (RW_H - 1);
        if (rw_a[idx] == a) { rw_v[idx] = v; rw_s[idx] = sz; return; }
        if (rw_a[idx] == 0) { rw_a[idx] = a; rw_v[idx] = v; rw_s[idx] = sz; return; }
    }
}
void gpuos_trace_stop(void)
{
    rw_rec = 0;
}
