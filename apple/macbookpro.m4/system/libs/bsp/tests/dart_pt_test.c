#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <bsp/bsp_dart.h>

typedef struct { uint64_t next_phys; int count; } alloc_ctx_t;
static int test_alloc(void* ctx, uint64_t** va, uint64_t* phys) {
    alloc_ctx_t* c = (alloc_ctx_t*)ctx;
    void* mem = 0;
    if (posix_memalign(&mem, BSP_DART_PAGE_SIZE, BSP_DART_PAGE_SIZE) != 0)
        return -1;
    memset(mem, 0, BSP_DART_PAGE_SIZE);
    *va = (uint64_t*)mem;
    *phys = c->next_phys;
    c->next_phys += BSP_DART_PAGE_SIZE;
    c->count++;
    return 0;
}
int main(void) {
    alloc_ctx_t ac = { 0x10000000000ULL, 0 };
    bsp_dart_pt_t pt;
    uint64_t* top = 0; uint64_t top_phys = 0;
    if (bsp_dart_pt_init(&pt, test_alloc, &ac, &top, &top_phys) != 0) return 1;
    /* DART2 leaf encoding checks */
    uint64_t paddr = 0x10001384000ULL;
    uint64_t leaf = bsp_dart_pte_leaf(paddr, 0);
    if (leaf != ((((paddr >> 14) & ((1ULL << 28) - 1)) << 10) |
                 BSP_DART_PTE_SUBPAGE_ALL | BSP_DART_PTE_VALID)) {
        printf("leaf encode mismatch %llx\n", (unsigned long long)leaf); return 1;
    }
    uint64_t iova = (1ULL << 42) - 4ULL * 0x4000ULL; /* top index 63, mid 2047 */
    for (int i = 0; i < 4; i++) {
        if (bsp_dart_pt_map(&pt, iova + (uint64_t)i * 0x4000,
                    paddr + (uint64_t)i * 0x4000, 0x4000) != 0) {
            printf("map failed at %d\n", i); return 1;
        }
    }
    for (int i = 0; i < 4; i++) {
        uint64_t out = 0;
        if (bsp_dart_pt_lookup(&pt, iova + (uint64_t)i * 0x4000, &out) != 0 ||
                out != paddr + (uint64_t)i * 0x4000) {
            printf("lookup mismatch %d got %llx\n", i, (unsigned long long)out); return 1;
        }
    }
    if (bsp_dart_pt_map(&pt, iova, paddr, 0x4000) == 0) {
        printf("duplicate map accepted\n"); return 1;
    }
    if (bsp_dart_pt_map(&pt, 0x1000, paddr, 0x4000) == 0) {
        printf("unaligned map accepted\n"); return 1;
    }
    printf("dart_pt_test: PASS (tables=%d top=%llx)\n", ac.count, (unsigned long long)top_phys);
    return 0;
}
