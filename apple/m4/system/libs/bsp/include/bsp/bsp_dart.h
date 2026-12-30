#ifndef BSP_DART_H
#define BSP_DART_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Apple t8110 DART2 page-table format (16KB granule, 42-bit IOVA/PA).
 * See docs/network-plan.md for the register/PTE derivation from Linux. */
#define BSP_DART_PAGE_SIZE      0x4000u
#define BSP_DART_IAS_BITS       42u

#define BSP_DART_PTE_VALID      (1ULL << 0)
#define BSP_DART_PTE_NO_CACHE   (1ULL << 1)
#define BSP_DART_PTE_NO_WRITE   (1ULL << 2)
#define BSP_DART_PTE_NO_READ    (1ULL << 3)
/* Sub-page protection: whole page allowed (start=0, end=0xfff). */
#define BSP_DART_PTE_SUBPAGE_ALL (0xfffULL << 40)
#define BSP_DART_PTE_ADDR_MASK  (((1ULL << 28) - 1ULL) << 10)

#define BSP_DART_MAX_TABLES     64

typedef int (*bsp_dart_alloc_table_fn)(void* ctx, uint64_t** va, uint64_t* phys);

typedef struct {
    uint64_t* top_va;
    uint64_t top_phys;
    bsp_dart_alloc_table_fn alloc_table;
    void* alloc_ctx;
    struct {
        uint64_t phys;
        uint64_t* va;
    } meta[BSP_DART_MAX_TABLES];
    uint32_t meta_count;
} bsp_dart_pt_t;

uint64_t bsp_dart_pte_addr_field(uint64_t paddr);
uint64_t bsp_dart_pte_table(uint64_t paddr);
uint64_t bsp_dart_pte_leaf(uint64_t paddr, uint32_t prot_flags);

int bsp_dart_pt_init(bsp_dart_pt_t* pt, bsp_dart_alloc_table_fn alloc,
        void* ctx, uint64_t** top_va, uint64_t* top_phys);
int bsp_dart_pt_map(bsp_dart_pt_t* pt, uint64_t iova, uint64_t paddr, uint32_t size);
int bsp_dart_pt_map_flags(bsp_dart_pt_t* pt, uint64_t iova, uint64_t paddr,
        uint32_t size, uint32_t prot_flags);
int bsp_dart_pt_lookup(const bsp_dart_pt_t* pt, uint64_t iova, uint64_t* paddr);

/* ---- DART t8110 hardware wrapper (user space) ---- */
typedef struct {
    volatile uint32_t* regs;
    uint32_t sid;
    uint32_t num_streams;
    uint32_t ias;
    uint32_t oas;
    bsp_dart_pt_t pt;
} bsp_dart_hw_t;

int bsp_dart_hw_init(bsp_dart_hw_t* d, uint64_t va, uint64_t reg_phys, uint32_t sid);
int bsp_dart_hw_map(bsp_dart_hw_t* d, uint64_t iova, uint64_t paddr, uint32_t size);
int bsp_dart_hw_map_flags(bsp_dart_hw_t* d, uint64_t iova, uint64_t paddr,
        uint32_t size, uint32_t prot_flags);
int bsp_dart_hw_activate(bsp_dart_hw_t* d);

#ifdef __cplusplus
}
#endif

#endif
