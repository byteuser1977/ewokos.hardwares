#ifndef DGX_SPARK_HW_ARCH_H
#define DGX_SPARK_HW_ARCH_H

#include <stdint.h>
#include <mm/mmu.h>
#include "dgx_spark.h"

/*
 * NVIDIA DGX Spark (GB10 Grace Blackwell Superchip) hardware map.
 *
 * Boot chain: AMI UEFI (ACPI + GOP, no usable device tree) -> BOOTAA64.EFI
 * -> kernel.bin copied to DGX_KERNEL_PHYS.  The loader parses the ACPI tables
 * from the UEFI configuration table, copies the small ones into the bootinfo
 * page, and publishes the core MPIDR list derived from MADT.
 *
 * Verified on GB10 hardware:
 *   - 20 cores: 10x Cortex-X925 + 10x Cortex-A725
 *   - GICv3 family (vgic + 5 SMMUv3 instances present)
 *   - ARM Generic Timer is the only clocksource
 *   - 8250-compatible MMIO UART at 0x16A00000, 921600 8N1, reg-shift=2
 *   - 128 GiB unified LPDDR5x; 6 channel PCIe segments with ECAM from MCFG
 */

#define DGX_RAM_BASE          0x80000000ULL
#define DGX_KERNEL_PHYS       0x80080000ULL  /* RAM base + 512KB (Linux convention) */
#define DGX_BOOTINFO_PHYS     0x80480000ULL  /* 256KB after 4MB kernel reserve */
#define DGX_BOOTINFO_SIZE     0x40000ULL

/* Early boot maps a 64MB window around the kernel. */
#define DGX_EARLY_WIN_BASE    DGX_RAM_BASE
#define DGX_EARLY_WIN_SIZE    (64*MB)
#define DGX_EARLY_WIN_VOFF    (DGX_EARLY_WIN_BASE - DGX_RAM_BASE)

/* MMIO window exposed through sys_info.mmio (capped at MMIO_MAX_SIZE=128MB).
 * Anchored on the UART cluster: UART at 0x16A00000 -> offset 0xA00000. */
#define DGX_MMIO_PHY          0x16000000ULL
#define DGX_MMIO_SIZE         (16*MB)
#define DGX_UART_PHY          0x16A00000ULL
#define DGX_UART_OFF          0x00A00000
#define DGX_UART_BAUD         921600

/* Device virtual slots inside the shared MMIO window span: the generic
 * kernel maps sys_info.mmio at MMIO_BASE (0..16MB) and DMA_V_BASE is
 * MMIO_BASE+MMIO_MAX_SIZE (128MB), so every custom window MUST live in
 * [MMIO_BASE+16MB, MMIO_BASE+128MB) or above the DMA virtual window. */
#define DGX_GICD_WIN_OFF      0x01000000   /* +16MB: 1MB GICD */
#define DGX_GICD_WIN_SIZE     (1*MB)
#define DGX_GICR_WIN_OFF      0x01100000   /* +17MB: 4 x 12MB GICR regions */
#define DGX_GICR_SLOT_SIZE    (12*MB)
#define DGX_GICR_MAX_REGIONS  4

/* SBSA Generic Watchdog frames from the ACPI GTDT (4KB each); two slots of
 * 64KB each (two 16KB pages absorb any 16K-misaligned frame offset). */
#define DGX_WDT_CTRL_WIN_OFF    0x04100000
#define DGX_WDT_REFRESH_WIN_OFF 0x04110000
#define DGX_WDT_WIN_SIZE        (2*PAGE_SIZE)

/* Large device windows sit well above the direct map (128GB from KERNEL_BASE)
 * and the MMIO/DMA windows (~KERNEL_BASE+128GB..+256GB): use KERNEL_BASE+1TB. */
#define DGX_AUX_VA_BASE       (KERNEL_BASE + (1024ULL*GB))

/* GOP linear framebuffer mapped read-write (non-cacheable/device). */
#define DGX_FB_VA_BASE        (DGX_AUX_VA_BASE)
#define DGX_FB_MAX_SIZE       (64*MB)

/* PCIe ECAM windows from ACPI MCFG: up to 16 segments, first 2 buses each
 * (root port on bus 0 + endpoint on bus 1 on GB10), 2MB per slot. */
#define DGX_ECAM_VA_BASE      (DGX_AUX_VA_BASE + 0x10000000ULL)
#define DGX_ECAM_SLOT_SIZE    (2*MB)
#define DGX_ECAM_SCAN_BUSES   2

/* NVMe BAR virtual window (raw polled log writer). */
#define DGX_NVME_VA_BASE      (DGX_AUX_VA_BASE + 0x20000000ULL)
#define DGX_NVME_WIN_SIZE     (128*KB)

/* Virtual timer PPI (CNTV) default: INTID 27 = PPI 11 + 16, the ARM
 * architectural virtual timer.  GTDT may override (see acpi.c). */
#define DGX_GIC_TIMER_IRQ     27
#define DGX_GIC_IPI_IRQ       0

/* Sized for GB10's 20 cores plus margin.  The logical id table is published
 * by the loader (MADT) or rebuilt from GICR_TYPER affinity by the kernel. */
#define DGX_MAX_CORES         24

/* Full 128GiB unified memory span (UEFI-reserved holes are filtered). */
#define DGX_USABLE_LIMIT      (128ULL*GB)

#define DGX_MAX_RESV          64
#define DGX_ACPI_MAX          12
/* Bootinfo page layout: struct at 0x0, ACPI tables at 0x1000 (108KB),
 * UEFI memory map at 0x1C000 (144KB). */
#define DGX_ACPI_OFF          0x1000UL
#define DGX_ACPI_SIZE         0x1B000UL
#define DGX_MEMMAP_OFF        0x1C000UL
#define DGX_MEMMAP_SIZE       0x24000UL

/*
 * bootinfo hand-off (stub -> kernel), resident at DGX_BOOTINFO_PHYS.
 * Keep the leading fields in sync with early_vectors.S (MMU-off core-id
 * resolution) and with ../efi/main.c.
 */
#define DGX_BOOTINFO_MAGIC    0x4b505347u   /* "GSPK" little-endian */
#define DGX_BOOTINFO_VERSION  1

#define DGX_BOOTINFO_OFF_MAGIC      0
#define DGX_BOOTINFO_OFF_VERSION    4
#define DGX_BOOTINFO_OFF_CORE_COUNT 8
#define DGX_BOOTINFO_OFF_CORE_MPIDR 16

typedef struct {
    char     sig[4];
    uint32_t len;
    uint32_t off;      /* offset from bootinfo base */
} dgx_acpi_tbl_t;

typedef struct {
    uint64_t base;
    uint64_t size;
} dgx_resv_t;

typedef struct {
    uint32_t magic;        /* +0  */
    uint32_t version;      /* +4  */
    uint32_t core_count;   /* +8  */
    uint32_t board_flags;  /* +12 */
    uint64_t core_mpidr[DGX_MAX_CORES]; /* +16 */

    uint64_t ram_base;
    uint64_t ram_size;

    uint64_t fb_addr;
    uint32_t fb_width;
    uint32_t fb_height;
    uint32_t fb_pitch;
    uint32_t fb_bpp;
    uint32_t fb_format;    /* UEFI GOP PixelFormat (0=RGB,1=BGR,2=BitMask) */
    uint32_t _pad_fb;

    uint64_t rd_base;
    uint64_t rd_size;
    uint32_t rd_flags;
    uint32_t boot_source;

    uint64_t kernel_phys;
    uint64_t kernel_size;

    uint64_t memmap_addr;
    uint32_t memmap_count;
    uint32_t memmap_dsize;

    uint32_t resv_count;
    uint32_t serial_flags; /* bit0: UART usable */

    dgx_resv_t resv[DGX_MAX_RESV];

    uint64_t rsdp_addr;
    uint64_t acpi_blob_phys;
    uint32_t acpi_blob_size;
    uint32_t acpi_tbl_count;
    dgx_acpi_tbl_t acpi_tbl[DGX_ACPI_MAX];

    char model[32];

    uint64_t wdt_ctrl_phy;
    uint64_t wdt_refresh_phy;
    uint32_t wdt_gsiv;
    uint32_t wdt_flags;

    /* Preallocated ESP SPARK.LOG cluster map (absolute 512-byte LBAs) and
     * the boot partition/namespace bounds used to validate raw NVMe writes. */
    uint32_t log_cluster_sectors;
    uint32_t log_cluster_count;
    uint32_t log_file_size;
    uint32_t log_nsid;                 /* 0: loader could not determine */
    uint32_t log_cluster_lba[DGX_LOG_MAX_CLUSTERS];
    uint64_t log_part_lba;
    uint64_t log_part_sectors;
    uint64_t diag_phys;
    uint64_t diag_size;
    uint64_t rtc_epoch;   /* UEFI GetTime snapshot (Unix UTC seconds) */
} dgx_bootinfo_t;

/* UEFI memory descriptor subset (shared with the loader) */
typedef struct {
    uint32_t type;
    uint32_t pad;
    uint64_t phys_start;
    uint64_t virt_start;
    uint64_t pages;
    uint64_t attr;
} dgx_efi_memdesc_t;

#define DGX_MEM_USABLE(t) \
    ((t) == 1 || (t) == 2 || (t) == 3 || (t) == 4 || \
     (t) == 7 || (t) == 13)

/* ---- ACPI results (bsp/acpi.c) ---- */
struct dgx_gicr_region {
    uint64_t base;
    uint32_t size;
};

extern int dgx_acpi_ok;
extern uint64_t dgx_gicd_phy;
extern uint32_t dgx_gicd_size;
extern struct dgx_gicr_region dgx_gicr_regions[DGX_GICR_MAX_REGIONS];
extern uint32_t dgx_gicr_region_count;
extern uint32_t dgx_timer_irq;
extern uint64_t dgx_uart_phy;
extern uint32_t dgx_uart_baud;
extern uint32_t dgx_uart_clk;
void dgx_uart_hw_init(void);
extern uint32_t dgx_acpi_cpu_count;
extern uint64_t dgx_madt_mpidr[DGX_MAX_CORES];
extern uint32_t dgx_madt_mpidr_count;

typedef struct {
    uint64_t base;
    uint16_t segment;
    uint8_t  start_bus;
    uint8_t  end_bus;
} dgx_ecam_region_t;
#define DGX_ECAM_MAX 16
extern dgx_ecam_region_t dgx_ecam[DGX_ECAM_MAX];
extern uint32_t dgx_ecam_count;

void dgx_acpi_parse(void);
int dgx_acpi_find_device(const char* hid, uint32_t uid, dgx_acpi_device_t* out);
int dgx_acpi_enum_device(const char* hid, uint32_t index, dgx_acpi_device_t* out);
int dgx_acpi_cppc_base(uint64_t* out_base);
void dgx_print_summary(void);
extern uint8_t* dgx_fb_va;

/* SBSA Generic Watchdog (bsp/wdt.c) */
extern uint64_t dgx_wdt_ctrl_phy;
extern uint64_t dgx_rtc_epoch;
extern uint64_t dgx_wdt_refresh_phy;
extern uint32_t dgx_wdt_gsiv;
extern uint32_t dgx_wdt_flags;
extern int dgx_wdt_present;
int dgx_wdt_start(uint32_t timeout_sec);
void dgx_wdt_pet(void);
void dgx_wdt_stop(void);
uint32_t dgx_wdt_status(void);
int dgx_wdt_reset_caused(void);
void dgx_system_reset(void);
void dgx_pci_probe_init(void);

/* PCIe network probe (bsp/pci_probe.c); fills platform_data extension. */
extern uint64_t dgx_nvme_bar_phy;
extern uint32_t dgx_nvme_bar_size;
extern int dgx_nvme_present;

/* Persistent log channel (bsp/nvme_log.c). */
extern uint32_t dgx_log_cluster_sectors;
extern uint32_t dgx_log_cluster_count;
extern uint32_t dgx_log_file_size;
extern uint32_t dgx_log_nsid;
extern uint32_t dgx_log_cluster_lba[DGX_LOG_MAX_CLUSTERS];
extern uint64_t dgx_log_part_lba;
extern uint64_t dgx_log_part_sectors;
extern uint64_t dgx_diag_phys;
extern uint64_t dgx_diag_size;
int dgx_log_begin(void);
int dgx_log_write(const void* data, uint32_t len);
int dgx_log_flush(void);
/* PCIe config-space bridge (bsp/pci_probe.c). */
int dgx_pci_cfg_read(uint32_t seg, uint8_t bus, uint8_t dev, uint8_t fn,
        uint32_t off, uint8_t width, uint32_t* val);
int dgx_pci_cfg_write(uint32_t seg, uint8_t bus, uint8_t dev, uint8_t fn,
        uint32_t off, uint8_t width, uint32_t val);

/* Raw NVMe block access over the persistent-log controller (bsp/nvme_log.c). */
int dgx_nvme_block_info(uint64_t* sectors, uint32_t* block_size);
int dgx_nvme_block_read(uint64_t lba, void* buf, uint32_t sectors);
int dgx_nvme_block_write(uint64_t lba, const void* buf, uint32_t sectors);


/* Runtime core table (gic_v3.c), filled from ACPI/MADT/GICR on first use. */
void dgx_cores_init(void);
uint32_t dgx_core_count(void);
uint64_t dgx_core_mpidr(uint32_t core);
uint32_t dgx_core_id(void);

/* low-level debug console (bsp/dbg.c, bsp/fbcon.c) */
extern int dgx_dbg_to_kout;
extern void dgx_dbg_putc(char c);
extern void dgx_dbg_write(const char* s, uint32_t size);
extern void dgx_dbg_write_raw(const char* s, uint32_t size);
extern void dgx_dbg_puts(const char* s);
extern void dgx_dbg_hex(uint64_t v);
extern void dgx_dbg_dec(uint64_t v);

void dgx_fbcon_init(void);
void dgx_fbcon_putc(char c);
int  dgx_fbcon_active(void);

/* GICv3 (bsp/gic_v3.c) */
extern void gic_v3_init(void);
extern void gic_v3_core_init(uint32_t core);
extern void gic_v3_irq_enable(int core, int irq);
extern void gic_v3_irq_disable(int core, int irq);
extern uint32_t gic_v3_get_irq(void);
extern void gic_v3_eoi(uint32_t irq);
extern void gic_v3_send_sgi(int core, int irq);

extern int dgx_serial_on;
extern dgx_bootinfo_t* dgx_bootinfo(void);
extern uint64_t dgx_ramdisk_base;
extern uint64_t dgx_ramdisk_size;
extern uint32_t dgx_ramdisk_flags;
extern uint64_t dgx_fb_base;
extern uint64_t dgx_fb_size;
extern uint32_t dgx_fb_width;
extern uint32_t dgx_fb_height;
extern uint32_t dgx_fb_pitch;
extern uint32_t dgx_fb_bpp;
extern uint32_t dgx_fb_format;

#endif
