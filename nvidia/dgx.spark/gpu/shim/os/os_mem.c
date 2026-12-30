/* GPUOS: os_* memory services, backed by the GPUOS host hooks.
 *
 * Under UEFI Boot Services the address space is identity-mapped, so virtual ==
 * physical and os_map_kernel_space is a pass-through. This changes when GPUOS
 * installs its own page tables after ExitBootServices; only the host hooks move.
 */
#include "gpuos_host.h"
#include "os-interface.h"
#include <stdint.h>
#include <ewoksys/syscall.h>
#include <dgx_spark.h>
extern int nv_printf(unsigned int level, const char *fmt, ...);

/* MMIO mappings live in the high user VA arena below the 256GiB kernel split
 * (system-memory identity pages occupy 4..128GiB). */
static uint64_t mmio_next_va = 0x3000000000ULL;

NV_STATUS os_alloc_mem(void **address, NvU64 size)
{
    if (!address)
        return NV_ERR_INVALID_ARGUMENT;
    *address = gpuos_alloc((gpuos_size_t)size);
    return *address ? NV_OK : NV_ERR_NO_MEMORY;
}

void os_free_mem(void *address)
{
    gpuos_free(address);
}

/* Allocate `pageCount` 4K pages on `node` (ignored: UMA). Returns the base
 * PHYSICAL address in *pAddress. */
NV_STATUS os_alloc_pages_node(NvS32 node, NvU32 pageCount, NvU32 flags, NvU64 *pAddress)
{
    void *va;
    (void)node;
    (void)flags;
    if (!pAddress)
        return NV_ERR_INVALID_ARGUMENT;
    va = gpuos_alloc_pages((gpuos_size_t)pageCount);
    if (!va)
        return NV_ERR_NO_MEMORY;
    *pAddress = gpuos_virt_to_phys(va);
    return NV_OK;
}

void os_free_pages_phys(NvU64 address, NvU32 pageCount)
{
    gpuos_free_pages(gpuos_phys_to_virt(address), (gpuos_size_t)pageCount);
}

/* Page refcount hooks — no page cache yet; treat as success no-ops. */
NV_STATUS os_get_page(NvU64 address)
{
    (void)address;
    return NV_OK;
}
NV_STATUS os_put_page(NvU64 address)
{
    (void)address;
    return NV_OK;
}

/* Map a physical range into RM-visible CPU VA (dedicated arena). */
void *os_map_kernel_space(NvU64 start, NvU64 size, NvU32 mode)
{
    if (start == 0 || size == 0)
        return NULL;
    uint64_t sz = (size + 4095ULL) & ~4095ULL;
    if (sz > 0x7fffffffULL)
        return NULL;
    uint64_t va;
    if (start < 0x100000000ULL) {
        va = start & ~0xfffULL;
    } else {
        va = mmio_next_va;
        if (va + sz >= 0x3f00000000ULL)
            return NULL;
        mmio_next_va = va + sz + 0x10000ULL;
    }
    ewokos_addr_t ret = syscall3(SYS_MEM_MAP, va, start, sz);
    if (ret != va)
        return NULL;
    nv_printf(0, "[gpud] map phys=0x%llx sz=0x%llx -> va=0x%llx rd0=0x%08x\n",
            (unsigned long long)start, (unsigned long long)sz,
            (unsigned long long)va, *(volatile unsigned int *)(uintptr_t)va);
    (void)mode;
    return (void *)(uintptr_t)va;
}

void os_unmap_kernel_space(void *addr, NvU64 size)
{
    if (!addr || size == 0 || size > 0x7fffffffULL)
        return;
    syscall2(SYS_MEM_UNMAP, (ewokos_addr_t)(uintptr_t)addr, (ewokos_addr_t)size);
}
