/* SPDX-License-Identifier: MIT */
#include "m4_plat.h"
#include "utils.h"
#include <string.h>
#include <ewoksys/syscall.h>
#include <ewoksys/dma.h>

#ifndef SYS_MEM_MAP_WC
#define SYS_MEM_MAP_WC SYS_MEM_MAP_NOCACHE
#endif

static u64 _map_next_va = 0x70000000ULL;

void* m4_map_phys(u64 phys, u32 size, u32 attr) {
    if (size == 0)
        return NULL;
    u64 page = SZ_16K;
    u64 off = phys & (page - 1);
    u64 pbase = phys - off;
    u32 map_size = (u32)ALIGN_UP((u64)size + off, page);
    u64 va = ALIGN_UP(_map_next_va, page);
    _map_next_va = va + map_size + page;
    ewokos_addr_t r = syscall3((int)attr, (ewokos_addr_t)va,
            (ewokos_addr_t)pbase, (ewokos_addr_t)map_size);
    if (r != (ewokos_addr_t)va) {
        printf("displayd: map 0x%lx -> 0x%lx size 0x%x failed (%lx)\n",
                phys, va, map_size, (unsigned long)r);
        return NULL;
    }
    return (void*)(uintptr_t)(va + off);
}

void* m4_map_mmio(u64 phys, u32 size) {
    return m4_map_phys(phys, size, SYS_MEM_MAP);
}

void* m4_map_ram_nc(u64 phys, u32 size) {
    return m4_map_phys(phys, size, SYS_MEM_MAP_NOCACHE);
}

void* m4_map_ram_wc(u64 phys, u32 size) {
    return m4_map_phys(phys, size, SYS_MEM_MAP_WC);
}

void* m4_dma_alloc(u32 size, u64* phys_out) {
    if (size == 0)
        return NULL;
    u32 sz = (u32)ALIGN_UP(size, SZ_16K);
    ewokos_addr_t va = dma_alloc(sz);
    if (va == 0)
        return NULL;
    ewokos_addr_t pa = dma_phy_addr(va);
    if (pa == 0) {
        dma_free(va);
        return NULL;
    }
    if (phys_out)
        *phys_out = (u64)pa;
    memset((void*)(uintptr_t)va, 0, sz);
    return (void*)(uintptr_t)va;
}

void m4_dma_free(void* va) {
    if (va)
        dma_free((ewokos_addr_t)(uintptr_t)va);
}

u64 m4_dma_phys(void* va) {
    if (!va)
        return 0;
    return (u64)dma_phy_addr((ewokos_addr_t)(uintptr_t)va);
}
