#include <bsp/bsp_dart.h>

#define PT_ENTRIES 2048u /* 16KB table / 8B PTE */

static void pt_zero(uint64_t* t) {
    for (uint32_t i = 0; i < PT_ENTRIES; i++)
        t[i] = 0;
}

uint64_t bsp_dart_pte_addr_field(uint64_t paddr) {
    /* APPLE_DART2: (paddr >> 4) & GENMASK(37,10) == (paddr>>14) << 10 */
    return ((paddr >> 14) & ((1ULL << 28) - 1ULL)) << 10;
}

uint64_t bsp_dart_pte_table(uint64_t paddr) {
    return bsp_dart_pte_addr_field(paddr) | BSP_DART_PTE_VALID;
}

uint64_t bsp_dart_pte_leaf(uint64_t paddr, uint32_t prot_flags) {
    return bsp_dart_pte_addr_field(paddr) | BSP_DART_PTE_SUBPAGE_ALL |
           (uint64_t)prot_flags | BSP_DART_PTE_VALID;
}

static uint64_t* meta_find(bsp_dart_pt_t* pt, uint64_t pte) {
    uint64_t phys = ((pte & BSP_DART_PTE_ADDR_MASK) >> 10) << 14;
    for (uint32_t i = 0; i < pt->meta_count; i++) {
        if (pt->meta[i].phys == phys)
            return pt->meta[i].va;
    }
    return 0;
}

static uint64_t* get_child(bsp_dart_pt_t* pt, uint64_t* table, uint32_t idx) {
    if ((table[idx] & BSP_DART_PTE_VALID) == 0) {
        if (pt->meta_count >= BSP_DART_MAX_TABLES)
            return 0;
        uint64_t* va = 0;
        uint64_t phys = 0;
        if (pt->alloc_table(pt->alloc_ctx, &va, &phys) != 0 || va == 0 || phys == 0)
            return 0;
        pt_zero(va);
        table[idx] = bsp_dart_pte_table(phys);
        pt->meta[pt->meta_count].phys = phys;
        pt->meta[pt->meta_count].va = va;
        pt->meta_count++;
    } else {
        uint64_t* t = meta_find(pt, table[idx]);
        if (t == 0) {
            /* Pre-existing entry not allocated through this context. */
            return 0;
        }
        return t;
    }
    return pt->meta[pt->meta_count - 1].va;
}

int bsp_dart_pt_init(bsp_dart_pt_t* pt, bsp_dart_alloc_table_fn alloc,
        void* ctx, uint64_t** top_va, uint64_t* top_phys) {
    if (pt == 0 || alloc == 0 || top_va == 0 || top_phys == 0)
        return -1;
    pt->alloc_table = alloc;
    pt->alloc_ctx = ctx;
    pt->meta_count = 0;
    uint64_t* va = 0;
    uint64_t phys = 0;
    if (alloc(ctx, &va, &phys) != 0 || va == 0 || phys == 0)
        return -1;
    pt_zero(va);
    pt->top_va = va;
    pt->top_phys = phys;
    *top_va = va;
    *top_phys = phys;
    return 0;
}

int bsp_dart_pt_map_flags(bsp_dart_pt_t* pt, uint64_t iova, uint64_t paddr,
        uint32_t size, uint32_t prot_flags) {
    if (pt == 0 || pt->top_va == 0 || size == 0)
        return -1;
    if ((iova & (BSP_DART_PAGE_SIZE - 1)) || (paddr & (BSP_DART_PAGE_SIZE - 1)) ||
            (size & (BSP_DART_PAGE_SIZE - 1)))
        return -1;
    if (iova + size < iova || iova + size > (1ULL << BSP_DART_IAS_BITS))
        return -1;
    if (paddr + size < paddr || (paddr + size) > (1ULL << BSP_DART_IAS_BITS))
        return -1;

    while (size > 0) {
        uint32_t top_idx = (uint32_t)((iova >> 36) & 0x7ffu);
        uint32_t mid_idx = (uint32_t)((iova >> 25) & 0x7ffu);
        uint32_t leaf_idx = (uint32_t)((iova >> 14) & 0x7ffu);
        uint64_t* mid = get_child(pt, pt->top_va, top_idx);
        if (mid == 0)
            return -1;
        uint64_t* leaf = get_child(pt, mid, mid_idx);
        if (leaf == 0)
            return -1;
        if (leaf[leaf_idx] & BSP_DART_PTE_VALID)
            return -1;
        leaf[leaf_idx] = bsp_dart_pte_leaf(paddr, prot_flags);
        iova += BSP_DART_PAGE_SIZE;
        paddr += BSP_DART_PAGE_SIZE;
        size -= BSP_DART_PAGE_SIZE;
    }
    return 0;
}

int bsp_dart_pt_map(bsp_dart_pt_t* pt, uint64_t iova, uint64_t paddr, uint32_t size) {
    return bsp_dart_pt_map_flags(pt, iova, paddr, size, 0);
}

int bsp_dart_pt_lookup(const bsp_dart_pt_t* pt, uint64_t iova, uint64_t* paddr) {
    if (pt == 0 || paddr == 0)
        return -1;
    uint32_t top_idx = (uint32_t)((iova >> 36) & 0x7ffu);
    uint32_t mid_idx = (uint32_t)((iova >> 25) & 0x7ffu);
    uint32_t leaf_idx = (uint32_t)((iova >> 14) & 0x7ffu);
    const uint64_t* mid = 0;
    uint64_t te = pt->top_va[top_idx];
    if (!(te & BSP_DART_PTE_VALID))
        return -1;
    uint64_t mid_phys = ((te & BSP_DART_PTE_ADDR_MASK) >> 10) << 14;
    for (uint32_t i = 0; i < pt->meta_count; i++)
        if (pt->meta[i].phys == mid_phys) { mid = pt->meta[i].va; break; }
    if (mid == 0)
        return -1;
    uint64_t le = mid[mid_idx];
    if (!(le & BSP_DART_PTE_VALID))
        return -1;
    uint64_t leaf_phys = ((le & BSP_DART_PTE_ADDR_MASK) >> 10) << 14;
    const uint64_t* leaf = 0;
    for (uint32_t i = 0; i < pt->meta_count; i++)
        if (pt->meta[i].phys == leaf_phys) { leaf = pt->meta[i].va; break; }
    if (leaf == 0)
        return -1;
    uint64_t pte = leaf[leaf_idx];
    if (!(pte & BSP_DART_PTE_VALID))
        return -1;
    *paddr = ((pte & BSP_DART_PTE_ADDR_MASK) >> 10) << 14;
    return 0;
}
