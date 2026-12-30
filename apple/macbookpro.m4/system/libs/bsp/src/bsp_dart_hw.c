#include <bsp/bsp_dart.h>
#include <ewoksys/dma.h>
#include <ewoksys/syscall.h>
#include <stdint.h>

/* Apple t8110 DART user-space programming layer. Hardware facts derived from
 * Linux drivers/iommu/apple-dart.c + io-pgtable-dart.c (see network-plan.md):
 *   PARAMS1 0x00, PARAMS2 0x04, PARAMS3 0x08, PARAMS4 0x0c
 *   TLB_CMD 0x80, ERROR 0x100, ERROR_MASK 0x104
 *   PROTECT 0x200
 *   ENABLE_STREAMS 0xc00, DISABLE_STREAMS 0xc20
 *   TCR 0x1000 + sid*4, TTBR 0x1400 + sid*4 (ttbr_count=1)
 */

#define DART_PARAMS1        0x00u
#define DART_PARAMS2        0x04u
#define DART_PARAMS3        0x08u
#define DART_PARAMS4        0x0cu
#define DART_TLB_CMD        0x80u
#define DART_TLB_BUSY       (1u << 31)
#define DART_TLB_OP_FLUSH_SID 1u
#define DART_ERROR          0x100u
#define DART_ERROR_MASK     0x104u
#define DART_PROTECT        0x200u
#define DART_ENABLE_STREAMS 0xc00u
#define DART_DISABLE_STREAMS 0xc20u
#define DART_TCR            0x1000u
#define DART_TTBR           0x1400u
#define DART_TCR_TRANSLATE_ENABLE (1u << 0)
#define DART_TCR_FOUR_LEVEL       (1u << 3)
#define DART_TTBR_VALID           (1u << 0)

static uint32_t rd(volatile uint32_t* r, uint32_t off) {
    return r[off >> 2];
}
static void wr(volatile uint32_t* r, uint32_t off, uint32_t v) {
    r[off >> 2] = v;
}

static int dart_alloc_table(void* ctx, uint64_t** va, uint64_t* phys) {
    (void)ctx;
    ewokos_addr_t v = dma_alloc(BSP_DART_PAGE_SIZE);
    if (v == 0)
        return -1;
    ewokos_addr_t p = dma_phy_addr(v);
    if (p == 0 || (p & (BSP_DART_PAGE_SIZE - 1)) != 0) {
        dma_free(v);
        return -1;
    }
    uint8_t* q = (uint8_t*)(uintptr_t)v;
    for (uint32_t i = 0; i < BSP_DART_PAGE_SIZE; i++)
        q[i] = 0;
    *va = (uint64_t*)(uintptr_t)v;
    *phys = (uint64_t)p;
    return 0;
}

int bsp_dart_hw_init(bsp_dart_hw_t* d, uint64_t va, uint64_t reg_phys, uint32_t sid) {
    if (d == 0 || va == 0)
        return -1;
    ewokos_addr_t r = syscall3(SYS_MEM_MAP, (ewokos_addr_t)va,
            (ewokos_addr_t)reg_phys, (ewokos_addr_t)0x4000u);
    if (r != (ewokos_addr_t)va)
        return -1;
    d->regs = (volatile uint32_t*)(uintptr_t)va;
    d->sid = sid;
    uint32_t p1 = rd(d->regs, DART_PARAMS1);
    uint32_t p3 = rd(d->regs, DART_PARAMS3);
    uint32_t p4 = rd(d->regs, DART_PARAMS4);
    uint32_t pagesize = 1u << ((p1 >> 24) & 0xfu);
    d->ias = (p3 >> 16) & 0x3fu;
    d->oas = (p3 >> 24) & 0x3fu;
    d->num_streams = p4 & 0x1ffu;
    if (pagesize != BSP_DART_PAGE_SIZE || d->ias != BSP_DART_IAS_BITS)
        return -1;
    if (d->num_streams == 0 || d->num_streams > 256 || sid >= d->num_streams)
        return -1;
    uint64_t* top_va = 0;
    uint64_t top_phys = 0;
    if (bsp_dart_pt_init(&d->pt, dart_alloc_table, 0, &top_va, &top_phys) != 0)
        return -1;
    /* Reference dart_init enables the target stream before map() issues
     * per-SID TLB invalidations. */
    uint32_t en_off = DART_ENABLE_STREAMS + (sid >> 5) * 4u;
    wr(d->regs, en_off, rd(d->regs, en_off) | (1u << (sid & 31u)));
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

static int dart_tlb_flush_sid(bsp_dart_hw_t* d, uint32_t sid) {
    /* Make page-table/TTBR/TCR stores visible before invalidating the TLB. */
    __asm__ volatile("dsb sy" ::: "memory");
    wr(d->regs, DART_TLB_CMD,
            (DART_TLB_OP_FLUSH_SID << 8) | (sid & 0xffu));
    for (uint32_t i = 0; i < 100000; i++) {
        if ((rd(d->regs, DART_TLB_CMD) & DART_TLB_BUSY) == 0)
            return 0;
    }
    return -1;
}

int bsp_dart_hw_map_flags(bsp_dart_hw_t* d, uint64_t iova, uint64_t paddr,
        uint32_t size, uint32_t prot_flags) {
    if (d == 0 || d->regs == 0)
        return -1;
    if (bsp_dart_pt_map_flags(&d->pt, iova, paddr, size, prot_flags) != 0)
        return -1;
    return dart_tlb_flush_sid(d, d->sid);
}

int bsp_dart_hw_map(bsp_dart_hw_t* d, uint64_t iova, uint64_t paddr, uint32_t size) {
    /* USB/tg3 are non-coherent DMA masters (no DT dma-coherent): match
     * Linux io-pgtable-dart by marking device mappings NO_CACHE. */
    return bsp_dart_hw_map_flags(d, iova, paddr, size, BSP_DART_PTE_NO_CACHE);
}

int bsp_dart_hw_activate(bsp_dart_hw_t* d) {
    if (d == 0 || d->regs == 0)
        return -1;
    if (rd(d->regs, DART_PROTECT) & 1u)
        return -1; /* locked until reboot */
    /* Disable translation on all streams and clear their TTBRs. */
    for (uint32_t s = 0; s < d->num_streams; s++) {
        wr(d->regs, DART_TCR + s * 4u, 0);
        wr(d->regs, DART_TTBR + s * 4u, 0);
    }
    /* Enable all streams globally (Linux apple_dart_hw_reset); per-stream
     * TCR=0 above keeps them isolated until a stream is programmed. */
    uint32_t words = (d->num_streams + 31u) >> 5;
    for (uint32_t i = 0; i < words; i++)
        wr(d->regs, DART_ENABLE_STREAMS + i * 4u, 0xffffffffu);
    wr(d->regs, DART_ERROR, rd(d->regs, DART_ERROR));
    wr(d->regs, DART_ERROR_MASK, 0);
    for (uint32_t s = 0; s < d->num_streams; s++) {
        if (dart_tlb_flush_sid(d, s) != 0)
            return -1;
    }
    /* Program our stream: TTBR valid | (top_phys >> 12) for 16K tables,
     * TCR = TRANSLATE_ENABLE | FOUR_LEVEL (IAS=42). */
    uint64_t ttbr = DART_TTBR_VALID |
        ((d->pt.top_phys >> 14) << 2);
    wr(d->regs, DART_TTBR + d->sid * 4u, (uint32_t)ttbr);
    wr(d->regs, DART_TCR + d->sid * 4u,
            DART_TCR_TRANSLATE_ENABLE | DART_TCR_FOUR_LEVEL);
    return dart_tlb_flush_sid(d, d->sid);
}
