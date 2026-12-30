/* SPDX-License-Identifier: MIT */
#ifndef DISPLAYD_M4_PLAT_H
#define DISPLAYD_M4_PLAT_H
#include "types.h"

void* m4_map_phys(u64 phys, u32 size, u32 attr);
void* m4_map_mmio(u64 phys, u32 size);
void* m4_map_ram_nc(u64 phys, u32 size);
void* m4_map_ram_wc(u64 phys, u32 size);
void* m4_dma_alloc(u32 size, u64* phys_out);
void m4_dma_free(void* va);
u64 m4_dma_phys(void* va);

#endif
