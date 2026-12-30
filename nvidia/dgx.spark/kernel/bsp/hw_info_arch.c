#include <kernel/hw_info.h>
#include <kernel/kernel.h>
#include <kernel/system.h>
#include <mm/mmu.h>
#include <mm/kalloc.h>
#include <kstring.h>
#include <stdbool.h>
#include <stdint.h>
#include <kprintf.h>
#include "hw_arch.h"
#include "memory_pool.h"
#include "qcom8gen3_platform.h"


/* Bootinfo layout contract (shared with ../efi/main.c and early_vectors.S). */
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, magic) == 0, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, version) == 4, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, core_count) == 8, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, core_mpidr) == 16, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, ram_base) == 208, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, fb_addr) == 224, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, rd_base) == 256, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, memmap_addr) == 296, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, resv_count) == 312, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, rsdp_addr) == 1344, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, acpi_tbl_count) == 1364, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, acpi_tbl) == 1368, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, model) == 1512, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, wdt_ctrl_phy) == 1544, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, wdt_refresh_phy) == 1552, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, wdt_flags) == 1564, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, log_cluster_sectors) == 1568, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, log_nsid) == 1580, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, log_cluster_lba) == 1584, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, log_part_lba) == 3632, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, log_part_sectors) == 3640, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, rtc_epoch) == 3664, "bootinfo layout");
_Static_assert(sizeof(dgx_bootinfo_t) == 3672, "bootinfo layout");

uint64_t _core_base_offset = 0;
/* Serial console decision from the loader (bootinfo serial_flags bit0).
 * The GB10 UART is an ACPI SPCR/DBG2-described 8250 at 0x16A00000; firmware
 * leaves it clocked and programmed, so the kernel drives it polled. */
int dgx_serial_on = 0;

uint64_t dgx_ramdisk_base = 0;
uint64_t dgx_ramdisk_size = 0;
uint32_t dgx_ramdisk_flags = 0;
uint64_t dgx_fb_base = 0;
uint64_t dgx_fb_size = 0;
uint8_t* dgx_fb_va = 0;
uint32_t dgx_fb_width = 0;
uint32_t dgx_fb_height = 0;
uint32_t dgx_fb_pitch = 0;
uint32_t dgx_fb_bpp = 0;
uint32_t dgx_fb_format = 0;

static dgx_bootinfo_t _bi;
static int32_t _bi_valid = 0;
/* Copy of the UEFI memory map from the bootinfo page.  The bootinfo window
 * lies inside the kernel page-table/kmalloc-bootstrap physical core range and
 * gets overwritten once init_allocable_mem() builds page tables, while
 * kalloc_arch() needs the map much later. */
static uint8_t _memmap_copy[DGX_MEMMAP_SIZE] __attribute__((aligned(8)));
static uint32_t _memmap_copy_size = 0;
uint64_t dgx_diag_phys = 0;
uint64_t dgx_rtc_epoch = 0;
uint64_t dgx_diag_size = 0;
#define DGX_DIAG_SCRATCH_MIN 0x10000u

void arch_kernel_entry_early(void) {
}

dgx_bootinfo_t* dgx_bootinfo(void) {
    return (dgx_bootinfo_t*)(KERNEL_BASE +
            (DGX_BOOTINFO_PHYS - DGX_RAM_BASE));
}

static void bootinfo_load(void) {
    dgx_bootinfo_t* src = dgx_bootinfo();

    if (src->magic != DGX_BOOTINFO_MAGIC || src->version == 0 ||
            src->version > DGX_BOOTINFO_VERSION) {
        _bi_valid = 0;
        /* Bring-up robustness: default the console ON so a broken hand-off
         * is still diagnosable over the UART (every wait is bounded). */
        dgx_serial_on = 1;
        return;
    }
    memcpy(&_bi, src, sizeof(_bi));
    _bi_valid = 1;
    _memmap_copy_size = 0;
    if (_bi.memmap_count != 0 &&
            _bi.memmap_dsize >= sizeof(dgx_efi_memdesc_t) &&
            (_bi.memmap_dsize & 7) == 0 &&
            (_bi.memmap_addr & 7) == 0) {
        uint64_t bytes = (uint64_t)_bi.memmap_count * _bi.memmap_dsize;
        uint64_t lo = DGX_BOOTINFO_PHYS + DGX_MEMMAP_OFF;
        uint64_t hi = DGX_BOOTINFO_PHYS + DGX_BOOTINFO_SIZE;
        if (_bi.memmap_addr >= lo && _bi.memmap_addr < hi &&
                bytes <= DGX_MEMMAP_SIZE && bytes <= hi - _bi.memmap_addr) {
            const uint8_t* m = (const uint8_t*)src +
                    (_bi.memmap_addr - DGX_BOOTINFO_PHYS);
            memcpy(_memmap_copy, m, (uint32_t)bytes);
            _memmap_copy_size = (uint32_t)bytes;
        }
    }

    dgx_serial_on = (_bi.serial_flags & 1u) ? 1 : 0;
    dgx_wdt_ctrl_phy = _bi.wdt_ctrl_phy;
    dgx_wdt_refresh_phy = _bi.wdt_refresh_phy;
    dgx_wdt_gsiv = _bi.wdt_gsiv;
    dgx_wdt_flags = _bi.wdt_flags;
    dgx_rtc_epoch = _bi.rtc_epoch;
    dgx_wdt_present = (dgx_wdt_ctrl_phy != 0 &&
            dgx_wdt_refresh_phy != 0 &&
            (dgx_wdt_flags & 4u) == 0) ? 1 : 0;

    dgx_log_cluster_sectors = _bi.log_cluster_sectors;
    dgx_log_cluster_count = _bi.log_cluster_count;
    dgx_log_file_size = _bi.log_file_size;
    dgx_log_nsid = _bi.log_nsid;
    dgx_log_part_lba = _bi.log_part_lba;
    dgx_log_part_sectors = _bi.log_part_sectors;
    dgx_diag_phys = _bi.diag_phys;
    dgx_diag_size = _bi.diag_size;
    if (dgx_diag_phys < DGX_RAM_BASE || dgx_diag_size < DGX_DIAG_SCRATCH_MIN) {
        dgx_diag_phys = 0;
        dgx_diag_size = 0;
    }
    int log_ok = 1;
    if (dgx_log_cluster_count > DGX_LOG_MAX_CLUSTERS ||
            dgx_log_cluster_sectors == 0 || dgx_log_cluster_sectors > 128 ||
            (dgx_log_cluster_sectors & (dgx_log_cluster_sectors - 1u)) != 0 ||
            dgx_log_part_sectors == 0 ||
            dgx_log_part_lba > UINT64_MAX - dgx_log_part_sectors ||
            dgx_log_file_size < DGX_LOG_HEADER_BYTES + DGX_LOG_SLOT_BYTES ||
            dgx_log_file_size > DGX_LOG_FILE_BYTES ||
            (uint64_t)dgx_log_file_size >
                (uint64_t)dgx_log_cluster_count *
                dgx_log_cluster_sectors * 512ULL) {
        log_ok = 0;
    }
    if (log_ok) {
        uint64_t cs = (uint64_t)dgx_log_cluster_sectors;
        if (cs > dgx_log_part_sectors)
            log_ok = 0;
    }
    if (log_ok) {
        uint64_t cs = (uint64_t)dgx_log_cluster_sectors;
        for (uint32_t i = 0; i < dgx_log_cluster_count; i++) {
            uint64_t lba = _bi.log_cluster_lba[i];
            if (lba < dgx_log_part_lba ||
                    lba - dgx_log_part_lba >
                        dgx_log_part_sectors - cs) {
                log_ok = 0;
                break;
            }
            dgx_log_cluster_lba[i] = _bi.log_cluster_lba[i];
        }
    }
    if (!log_ok) {
        dgx_log_cluster_count = 0;
        dgx_log_file_size = 0;
        dgx_log_part_sectors = 0;
        dgx_log_part_lba = 0;
    }

    dgx_ramdisk_base = _bi.rd_base;
    dgx_ramdisk_size = _bi.rd_size;
    dgx_ramdisk_flags = _bi.rd_flags;
    dgx_fb_base = _bi.fb_addr;
    dgx_fb_width = _bi.fb_width;
    dgx_fb_height = _bi.fb_height;
    dgx_fb_pitch = _bi.fb_pitch;
    dgx_fb_bpp = _bi.fb_bpp;
    dgx_fb_format = _bi.fb_format;
    dgx_fb_size = (uint64_t)_bi.fb_pitch * _bi.fb_height;
    dgx_fb_size = (dgx_fb_size + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    if (dgx_fb_size > DGX_FB_MAX_SIZE)
        dgx_fb_size = DGX_FB_MAX_SIZE;
}

void sys_info_init_arch(void) {
    memset(&_sys_info, 0, sizeof(sys_info_t));
    bootinfo_load();

    if (_bi_valid && _bi.model[0] != 0) {
        uint32_t i = 0;
        for (; i + 1 < sizeof(_sys_info.machine) && _bi.model[i]; i++) {
            char c = _bi.model[i];
            _sys_info.machine[i] = (c >= 0x20 && c <= 0x7e) ? c : ' ';
        }
        _sys_info.machine[i] = 0;
    } else {
        strcpy(_sys_info.machine, "dgx.spark");
    }
    strcpy(_sys_info.arch, "aarch64");

    _sys_info.phy_offset = DGX_RAM_BASE;

    uint64_t ram = _bi_valid ? _bi.ram_size : DGX_USABLE_LIMIT;
    if (ram < 256ULL * MB)
        ram = DGX_USABLE_LIMIT;

    _sys_info.total_phy_mem_size = ram;
    _sys_info.total_usable_mem_size = ram;
    if (_sys_info.total_usable_mem_size > DGX_USABLE_LIMIT)
        _sys_info.total_usable_mem_size = DGX_USABLE_LIMIT;
    if (_sys_info.total_usable_mem_size > MAX_USABLE_MEM_SIZE)
        _sys_info.total_usable_mem_size = MAX_USABLE_MEM_SIZE;

    _sys_info.mmio.phy_base = DGX_MMIO_PHY;
    _sys_info.mmio.size = DGX_MMIO_SIZE;
    if (_sys_info.mmio.size > MMIO_MAX_SIZE)
        _sys_info.mmio.size = MMIO_MAX_SIZE;

    _sys_info.allocable_phy_mem_top = _sys_info.phy_offset +
            _sys_info.total_usable_mem_size;
    _sys_info.sys_dma.size = 0;

    /* Parse ACPI tables copied by the loader before sizing the core count;
     * this also fills the GICD/GICR bases arch_vm maps below. */
    dgx_acpi_parse();

#ifdef KERNEL_SMP
    _sys_info.cores = dgx_acpi_cpu_count;
#else
    _sys_info.cores = 1;
#endif
    if (_sys_info.cores == 0)
        _sys_info.cores = 1;

    _sys_info.vector_base = (ewokos_addr_t)&interrupt_table_start;

    /* Publish the firmware hand-off to user space using the shared
     * qcom8gen3_platform_data_t layout (GOP fb + boot RAMFS). */
    qcom8gen3_platform_data_t pd;
    memset(&pd, 0, sizeof(pd));
    pd.fb.phy_base = _bi.fb_addr;
    pd.fb.width = _bi.fb_width;
    pd.fb.height = _bi.fb_height;
    pd.fb.pitch = _bi.fb_pitch;
    pd.fb.bpp = _bi.fb_bpp;
    pd.fb.format = _bi.fb_format;
    pd.fb._pad = _bi.board_flags;
    pd.rd.phy_base = _bi.rd_base;
    pd.rd.size = (uint32_t)_bi.rd_size;
    pd.rd.flags = _bi.rd_flags;
    pd.rd.boot_source = _bi.boot_source;
    memcpy(_sys_info.platform_data, &pd,
            sizeof(pd) < PLATFORM_DATA_SIZE ? sizeof(pd) : PLATFORM_DATA_SIZE);

    dgx_print_summary();
}

void dgx_print_summary(void) {
    dgx_dbg_puts("\ndgx: model=");
    dgx_dbg_puts(_sys_info.machine);
    dgx_dbg_puts(" cores=");
    dgx_dbg_dec(_sys_info.cores);
    dgx_dbg_puts(" ram=");
    dgx_dbg_dec(_sys_info.total_usable_mem_size / MB);
    dgx_dbg_puts("MB serial=");
    dgx_dbg_dec(dgx_serial_on);
    dgx_dbg_puts("\n");

    if (_bi_valid) {
        dgx_dbg_puts("dgx: bootinfo rd=");
        dgx_dbg_hex(_bi.rd_base);
        dgx_dbg_puts("/");
        dgx_dbg_dec(_bi.rd_size / KB);
        dgx_dbg_puts("KB flags=");
        dgx_dbg_hex(_bi.rd_flags);
        dgx_dbg_puts(" resv=");
        dgx_dbg_dec(_bi.resv_count);
        dgx_dbg_puts(" fb=");
        dgx_dbg_hex(_bi.fb_addr);
        dgx_dbg_puts(" ");
        dgx_dbg_dec(_bi.fb_width);
        dgx_dbg_puts("x");
        dgx_dbg_dec(_bi.fb_height);
        dgx_dbg_puts("\n");
    } else {
        dgx_dbg_puts("dgx: WARNING bootinfo invalid (magic/version)\n");
    }

    dgx_dbg_puts("dgx: acpi gicd=");
    dgx_dbg_hex(dgx_gicd_phy);
    dgx_dbg_puts(" gicr=");
    dgx_dbg_dec(dgx_gicr_region_count);
    for (uint32_t i = 0; i < dgx_gicr_region_count && i < DGX_GICR_MAX_REGIONS; i++) {
        dgx_dbg_puts(" [");
        dgx_dbg_hex(dgx_gicr_regions[i].base);
        dgx_dbg_puts("+");
        dgx_dbg_hex(dgx_gicr_regions[i].size);
        dgx_dbg_puts("]");
    }
    dgx_dbg_puts(" timer=");
    dgx_dbg_dec(dgx_timer_irq);
    dgx_dbg_puts(" uart=");
    dgx_dbg_hex(dgx_uart_phy);
    dgx_dbg_puts(" ecam=");
    dgx_dbg_dec(dgx_ecam_count);
    dgx_dbg_puts("\n");
    dgx_dbg_puts("dgx: wdt ctrl=");
    dgx_dbg_hex(dgx_wdt_ctrl_phy);
    dgx_dbg_puts(" refresh=");
    dgx_dbg_hex(dgx_wdt_refresh_phy);
    dgx_dbg_puts(" gsiv=");
    dgx_dbg_dec(dgx_wdt_gsiv);
    dgx_dbg_puts(dgx_wdt_present ? " (present)\n" : " (absent)\n");
    dgx_dbg_puts("dgx: plog clusters=");
    dgx_dbg_dec(dgx_log_cluster_count);
    dgx_dbg_puts(" x");
    dgx_dbg_dec(dgx_log_cluster_sectors);
    dgx_dbg_puts(" sectors, file=");
    dgx_dbg_dec(dgx_log_file_size / KB);
    dgx_dbg_puts("KB\n");

    if (dgx_ramdisk_size == 0)
        dgx_dbg_puts("dgx: no firmware ramdisk published\n");
}

/* Kernel VM: GIC windows (physical bases parsed from MADT), GOP framebuffer
 * and the boot RAMFS are mapped here.  The UART/MMIO window at MMIO_BASE is
 * installed by the generic set_kernel_vm() from sys_info.mmio. */
void arch_vm(page_dir_entry_t* vm) {
    if (dgx_gicd_phy != 0) {
        uint64_t off = dgx_gicd_phy & (PAGE_SIZE - 1);
        map_pages_size(vm, (MMIO_BASE + DGX_GICD_WIN_OFF) + off,
                ALIGN_DOWN(dgx_gicd_phy, PAGE_SIZE),
                (uint32_t)(dgx_gicd_size + off), AP_RW_D, PTE_ATTR_DEV);
    }
    for (uint32_t i = 0; i < dgx_gicr_region_count && i < DGX_GICR_MAX_REGIONS; i++) {
        struct dgx_gicr_region* r = &dgx_gicr_regions[i];
        uint64_t off = r->base & (PAGE_SIZE - 1);
        uint64_t virt = MMIO_BASE + DGX_GICR_WIN_OFF +
                (uint64_t)i * DGX_GICR_SLOT_SIZE;
        uint32_t size = r->size;
        if (size == 0 || size > DGX_GICR_SLOT_SIZE - off)
            size = (uint32_t)(DGX_GICR_SLOT_SIZE - off);
        map_pages_size(vm, virt + off, ALIGN_DOWN(r->base, PAGE_SIZE),
                (uint32_t)(size + off), AP_RW_D, PTE_ATTR_DEV);
    }

    if (dgx_fb_base != 0 && dgx_fb_size != 0) {
        uint64_t off = dgx_fb_base & (PAGE_SIZE - 1);
        uint64_t virt = DGX_FB_VA_BASE;
        uint32_t size = (uint32_t)dgx_fb_size;
        if (size > DGX_FB_MAX_SIZE - off)
            size = (uint32_t)(DGX_FB_MAX_SIZE - off);
        map_pages_size(vm, virt + off, ALIGN_DOWN(dgx_fb_base, PAGE_SIZE),
                (uint32_t)(size + off), AP_RW_D, PTE_ATTR_NOCACHE);
        dgx_fb_va = (uint8_t*)(virt + off);
    } else {
        dgx_fb_va = 0;
    }

    if (dgx_wdt_ctrl_phy != 0 && dgx_wdt_refresh_phy != 0) {
        uint64_t off = dgx_wdt_ctrl_phy & (PAGE_SIZE - 1);
        map_pages_size(vm, (MMIO_BASE + DGX_WDT_CTRL_WIN_OFF) + off,
                ALIGN_DOWN(dgx_wdt_ctrl_phy, PAGE_SIZE),
                (uint32_t)(DGX_WDT_WIN_SIZE + off), AP_RW_D, PTE_ATTR_DEV);
        off = dgx_wdt_refresh_phy & (PAGE_SIZE - 1);
        map_pages_size(vm, (MMIO_BASE + DGX_WDT_REFRESH_WIN_OFF) + off,
                ALIGN_DOWN(dgx_wdt_refresh_phy, PAGE_SIZE),
                (uint32_t)(DGX_WDT_WIN_SIZE + off), AP_RW_D, PTE_ATTR_DEV);
    }
    for (uint32_t i = 0; i < dgx_ecam_count && i < DGX_ECAM_MAX; i++) {
        dgx_ecam_region_t* r = &dgx_ecam[i];
        uint32_t buses = (r->end_bus >= r->start_bus) ?
                (uint32_t)(r->end_bus - r->start_bus + 1) : 1u;
        if (buses > DGX_ECAM_SCAN_BUSES)
            buses = DGX_ECAM_SCAN_BUSES;
        if (r->base != 0)
            map_pages_size(vm, DGX_ECAM_VA_BASE +
                    (uint64_t)i * DGX_ECAM_SLOT_SIZE, r->base,
                    buses * (1u * MB), AP_RW_D, PTE_ATTR_DEV);
    }

    if (dgx_ramdisk_size == 0)
        return;

    map_pages(vm, P2V(dgx_ramdisk_base), dgx_ramdisk_base,
            dgx_ramdisk_base + dgx_ramdisk_size,
            AP_RW_D, PTE_ATTR_WRBACK);
}

int32_t arch_clone_proc_vm(page_dir_entry_t* vm, page_dir_entry_t* kernel_vm) {
    (void)vm;
    (void)kernel_vm;
    return 0;
}

/* Kernel-core physical range: the low 512KB gap + bootinfo + image + page
 * table pools + kmalloc bootstrap carve-out. */
/* GB10's first usable low 4GB DRAM fragment above the firmware holes is
 * 0xe0020000..0xf9ffffff (416MiB, contiguous System RAM).  Keep the
 * contiguous DMA/shm pool there so 32-bit DMA masters (MT7925 WDFMA
 * descriptors carry 32-bit buffer addresses) and shm_get() both have room;
 * the high >12GiB RAM holds the rest of the heap. */
void arch_dma_range(ewokos_addr_t* base, ewokos_addr_t* top) {
    *base = 0xE0000000ULL;
    *top = 0xFA000000ULL;
}

void arch_kernel_core_range(ewokos_addr_t* base, ewokos_addr_t* top) {
    *base = DGX_RAM_BASE;
    *top = V2P(KMALLOC_BOOT_END);
}

#define DGX_MAX_EXCL (DGX_MAX_RESV + 8)
static uint32_t memory_exclusions(dgx_mem_range_t* ex) {
    uint32_t n = 0;
#define ADD_EXCL(b, s) do { \
        ewokos_addr_t _b = (b); \
        ewokos_addr_t _s = (s); \
        if (_s != 0 && n < DGX_MAX_EXCL) { \
            ex[n].base = _b; \
            ex[n].top = _s > UINT64_MAX - _b ? UINT64_MAX : _b + _s; \
            n++; \
        } \
    } while (0)

    {
        ewokos_addr_t cb, ct;
        arch_kernel_core_range(&cb, &ct);
        if (ct > cb)
            ADD_EXCL(cb, ct - cb);
    }
    ADD_EXCL(DGX_BOOTINFO_PHYS, DGX_BOOTINFO_SIZE);
    if (dgx_diag_phys && dgx_diag_size)
        ADD_EXCL(dgx_diag_phys, dgx_diag_size);
    if (dgx_ramdisk_size)
        ADD_EXCL(dgx_ramdisk_base, dgx_ramdisk_size);
    if (dgx_fb_size)
        ADD_EXCL(dgx_fb_base, dgx_fb_size);
    if (_bi_valid) {
        uint32_t rn = _bi.resv_count;
        if (rn > DGX_MAX_RESV)
            rn = DGX_MAX_RESV;
        for (uint32_t i = 0; i < rn; i++)
            ADD_EXCL(_bi.resv[i].base, _bi.resv[i].size);
    }
#undef ADD_EXCL
    return n;
}

static int32_t memory_map_valid(void) {
    if (!_bi_valid || _bi.resv_count > DGX_MAX_RESV ||
            _bi.memmap_count == 0 ||
            _bi.memmap_dsize < sizeof(dgx_efi_memdesc_t) ||
            (_bi.memmap_dsize & 7) != 0)
        return 0;
    uint64_t bytes = (uint64_t)_bi.memmap_count * _bi.memmap_dsize;
    uint64_t lo = DGX_BOOTINFO_PHYS + DGX_MEMMAP_OFF;
    uint64_t hi = DGX_BOOTINFO_PHYS + DGX_BOOTINFO_SIZE;
    return _memmap_copy_size >= bytes &&
            (_bi.memmap_addr & 7) == 0 &&
            _bi.memmap_addr >= lo && _bi.memmap_addr < hi &&
            bytes <= DGX_MEMMAP_SIZE &&
            bytes <= hi - _bi.memmap_addr;
}

int32_t arch_reserve_memory_pools(void) {
    if (!memory_map_valid()) {
        kout_str("dgx: invalid UEFI memory map; resetting\n");
        dgx_system_reset();
        halt();
    }
    return 1;
}

typedef int32_t (*alloc_range_fn)(ewokos_addr_t base, ewokos_addr_t top, void* ctx);

static int32_t walk_emit(alloc_range_fn fn, ewokos_addr_t base,
        ewokos_addr_t top, void* ctx) {
    base = ALIGN_UP(base, PAGE_SIZE);
    top = ALIGN_DOWN(top, PAGE_SIZE);
    if (top <= base)
        return 0;
    return fn(base, top, ctx);
}

static int32_t walk_emit_interval(alloc_range_fn fn, ewokos_addr_t range_base,
        ewokos_addr_t range_top, const dgx_mem_range_t* ex, uint32_t n,
        void* ctx) {
    ewokos_addr_t cur = range_base;
    for (uint32_t i = 0; i < n; i++) {
        if (ex[i].top <= cur || ex[i].base >= range_top)
            continue;
        if (ex[i].base > cur) {
            if (walk_emit(fn, cur, ex[i].base, ctx) != 0)
                return -1;
        }
        if (ex[i].top > cur)
            cur = ex[i].top;
    }
    if (cur < range_top) {
        if (walk_emit(fn, cur, range_top, ctx) != 0)
            return -1;
    }
    return 0;
}

#define DGX_MAX_WALK_SEGS 512
static dgx_mem_range_t _walk_segs[DGX_MAX_WALK_SEGS];

/*
 * Visit every UEFI-usable RAM span inside the allocable window, with the
 * kernel/ramdisk/fb/firmware-reserved exclusions punched out.  Unlike the
 * Orin port this stays conservative: only UEFI-usable descriptor types are
 * mapped/allocated (RuntimeServices/NVS/Reserved are left untouched).
 */
static int32_t walk_alloc_ranges(alloc_range_fn fn, void* ctx) {
    ewokos_addr_t base = _sys_info.allocable_phy_mem_base;
    ewokos_addr_t top = _sys_info.allocable_phy_mem_top;
    if (top <= base)
        return 0;

    dgx_mem_range_t ex[DGX_MAX_EXCL];
    uint32_t n = memory_exclusions(ex);
    for (uint32_t i = 1; i < n; i++) {
        dgx_mem_range_t key = ex[i];
        int32_t j = (int32_t)i - 1;
        while (j >= 0 && ex[j].base > key.base) {
            ex[j + 1] = ex[j];
            j--;
        }
        ex[j + 1] = key;
    }

    int32_t map_valid = memory_map_valid();
    uint32_t ranges = map_valid ? _bi.memmap_count : 1;
    uint32_t segs = 0;
    for (uint32_t m = 0; m < ranges; m++) {
        ewokos_addr_t range_base = base;
        ewokos_addr_t range_top = top;

        if (map_valid) {
            dgx_efi_memdesc_t* d = (dgx_efi_memdesc_t*)
                    (_memmap_copy + (uint64_t)m * _bi.memmap_dsize);
            if (!DGX_MEM_USABLE(d->type) || d->pages == 0)
                continue;
            if (d->pages > UINT64_MAX / 4096ULL)
                continue;
            range_base = d->phys_start;
            range_top = range_base + d->pages * 4096ULL;
            if (range_top < range_base)
                continue;
            if (range_base < base)
                range_base = base;
            if (range_top > top)
                range_top = top;
            if (range_top <= range_base)
                continue;
        }

        if (segs >= DGX_MAX_WALK_SEGS) {
            if (walk_emit_interval(fn, range_base, range_top, ex, n, ctx) != 0)
                return -1;
            continue;
        }
        _walk_segs[segs].base = range_base;
        _walk_segs[segs].top = range_top;
        segs++;
    }

    for (uint32_t i = 1; i < segs; i++) {
        dgx_mem_range_t key = _walk_segs[i];
        int32_t j = (int32_t)i - 1;
        while (j >= 0 && _walk_segs[j].base > key.base) {
            _walk_segs[j + 1] = _walk_segs[j];
            j--;
        }
        _walk_segs[j + 1] = key;
    }
    uint32_t merged = 0;
    for (uint32_t i = 0; i < segs; i++) {
        dgx_mem_range_t s = _walk_segs[i];
        if (merged > 0 && s.base <= _walk_segs[merged - 1].top) {
            if (s.top > _walk_segs[merged - 1].top)
                _walk_segs[merged - 1].top = s.top;
        } else {
            _walk_segs[merged++] = s;
        }
    }
    for (uint32_t i = 0; i < merged; i++) {
        if (walk_emit_interval(fn, _walk_segs[i].base, _walk_segs[i].top,
                ex, n, ctx) != 0)
            return -1;
    }
    return 0;
}

static int32_t map_alloc_range(ewokos_addr_t base, ewokos_addr_t top, void* ctx) {
    page_dir_entry_t* vm = (page_dir_entry_t*)ctx;
    if (base >= top)
        return 0;
    return map_pages(vm, P2V(base), base, top, AP_RW_D, PTE_ATTR_WRBACK);
}

int32_t arch_map_allocable_pages(page_dir_entry_t* vm) {
    /* The diag scratch is excluded from the allocator (memory_exclusions)
     * but must still be direct-mapped for the kernel to write its log. */
    if (dgx_diag_phys && dgx_diag_size) {
        if (map_pages_size(vm, P2V(dgx_diag_phys), dgx_diag_phys,
                    dgx_diag_size, AP_RW_D, PTE_ATTR_WRBACK) != 0)
            return -1;
    }
    return walk_alloc_ranges(map_alloc_range, vm);
}

static int32_t append_alloc_range(ewokos_addr_t base, ewokos_addr_t top, void* ctx) {
    (void)ctx;
    if (base < top)
        kalloc_append(P2V(base), P2V(top));
    return 0;
}

void kalloc_arch(void) {
    (void)walk_alloc_ranges(append_alloc_range, 0);
}
