#ifndef BSP_M4_DART_SHARED_H
#define BSP_M4_DART_SHARED_H

#include <stdint.h>
#include <stdbool.h>

/* Wi-Fi (0000:01:00.0) and Bluetooth (0000:01:00.1) share the Port0 DART
 * (0x490000000) and its single per-stream TTBR. All drivers that map DMA
 * through that DART must allocate IOVAs and page tables from one shared
 * address space. This module keeps the page tables in a named SysV shm
 * segment so both wland and btd can add mappings without clobbering each
 * other. low=true reserves IOVAs below BCM4377_DMA_MASK for the BT function;
 * high=false uses the 1TB+ window used by the Wi-Fi msgbuf rings. */
int bsp_m4_dart_shared_init(uint64_t reg_va, uint64_t reg_phys, uint32_t sid);
int bsp_m4_dart_shared_alloc_iova(uint32_t size, bool low, uint64_t* iova);
int bsp_m4_dart_shared_map(uint64_t iova, uint64_t paddr, uint32_t size);

#endif
