#ifndef DGX_SPARK_H
#define DGX_SPARK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* SYS_PLATFORM_CTL operations (CAP_ROOT gated by the kernel). */
#define DGX_PLATFORM_RESET       1u  /* PSCI SYSTEM_RESET */
#define DGX_PLATFORM_POWEROFF    16u /* PSCI SYSTEM_OFF */
#define DGX_PLATFORM_RTC_EPOCH   18u /* -> Unix UTC epoch from loader UEFI GetTime, 0=n/a */
#define DGX_PLATFORM_TRNG        19u /* arg=buf, size=len; ARM SMCCC TRNG -> 0 or -1 */
#define DGX_PLATFORM_ACPI_FIND   20u /* arg=&dgx_acpi_device_t, size=sizeof */
#define DGX_PLATFORM_ACPI_ENUM   21u /* arg=&dgx_acpi_device_t; hid + index */
#define DGX_PLATFORM_ACPI_CPPC   22u /* -> _CPC SystemMemory register base or -1 */

#define DGX_ACPI_MAX_MEM 4u
#define DGX_ACPI_MAX_IRQ 4u
typedef struct __attribute__((packed)) {
    char     hid[16];       /* in: ACPI _HID string, NUL terminated */
    uint32_t uid;           /* FIND in: _UID; out: matched device _UID */
    uint32_t index;         /* ENUM in: 0-based match ordinal */
    uint32_t present;       /* out: 1 if a matching DSDT device was found */
    uint32_t mem_count;     /* out: number of Memory32Fixed ranges */
    uint32_t irq_count;     /* out: number of ExtendedInterrupt vectors */
    uint64_t mem_base[DGX_ACPI_MAX_MEM];
    uint64_t mem_size[DGX_ACPI_MAX_MEM];
    uint32_t irq[DGX_ACPI_MAX_IRQ];
} dgx_acpi_device_t;

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(dgx_acpi_device_t) == 116, "dgx_acpi_device_t layout");
#endif

/* ACPI DSDT identity reserved for the internal MT7925 Bluetooth xHCI
 * controller; MMIO base/size/IRQ still come from its _CRS. */
#define DGX_ACPI_BT_XHCI_HID "NVDA8000"
#define DGX_ACPI_BT_XHCI_UID 5u

#define DGX_PLATFORM_WDT_PET     2u  /* refresh SBSA GWDT */
#define DGX_PLATFORM_WDT_START   3u  /* arg = timeout seconds */
#define DGX_PLATFORM_WDT_STOP    4u
#define DGX_PLATFORM_WDT_STATUS  5u  /* -> bit0 present, bit1 EN, bit2 WS0, bit3 WS1 */

/*
 * Spark platform_data extension, occupying bytes [56..127] of
 * sys_info.platform_data (the shared qcom8gen3 layout only uses bytes
 * 0..55 for fb + ramdisk; its unused sd field starts at 56).
 */
#define DGX_PLATFORM_EXT_OFF 56
#define DGX_NET_MAX 6

/* One discovered PCI network function (packed 9 bytes). */
typedef struct __attribute__((packed)) {
    uint8_t  segment;   /* PCI segment/domain */
    uint16_t bdf;       /* (bus << 8) | (dev << 3) | fn */
    uint16_t vendor;
    uint16_t device;
    uint8_t  subclass;  /* PCI class 0x02 subclass: 0x00 ethernet, 0x80 wireless */
    uint8_t  link;      /* bits[7:4] = log2(negotiated width), bits[3:0] = PCIe speed code */
} dgx_net_nic_t;

typedef struct __attribute__((packed)) {
    uint8_t       count;
    dgx_net_nic_t nic[DGX_NET_MAX];
    uint64_t      rtl8127_bar2;        /* BAR2 physical (64-bit BAR) */
    uint8_t       rtl8127_mem_decode;  /* PCI command MEM decode was enabled */
    uint8_t       rtl8127_speed;       /* PCIe current link speed code */
    uint8_t       rtl8127_width;       /* PCIe negotiated link width */
    uint8_t       rsvd[6];
} dgx_spark_ext_t;

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(dgx_net_nic_t) == 9, "dgx_net_nic_t layout");
_Static_assert(sizeof(dgx_spark_ext_t) == 72, "dgx_spark_ext_t layout");
#endif

/* PCIe speed code (Link Status bits[3:0]). */
#define DGX_PCIE_SPEED_2_5  1
#define DGX_PCIE_SPEED_5    2
#define DGX_PCIE_SPEED_8    3
#define DGX_PCIE_SPEED_16   4
#define DGX_PCIE_SPEED_32   5

static inline uint8_t dgx_link_encode(uint8_t speed, uint8_t width) {
    if (speed == 0 || width == 0)
        return 0;
    uint8_t w = 0;
    while (width > 1) {
        width >>= 1;
        w++;
    }
    return (uint8_t)(((w & 0xF) << 4) | (speed & 0xF));
}

static inline uint8_t dgx_link_width(uint8_t link) {
    if (link == 0)
        return 0;
    uint8_t w = (uint8_t)(link >> 4);
    if (w > 5)
        w = 5;
    return (uint8_t)(1u << w);
}

static inline uint8_t dgx_link_speed(uint8_t link) {
    return (uint8_t)(link & 0xF);
}

/* ---- persistent log channel ------------------------------------------
 * Loader writes its own console log to \EFI\ewokos\LOADER.LOG through the
 * UEFI SimpleFileSystem.  Kernel/user-space logs go to SPARK.LOG: the loader
 * parses the FAT32 cluster chain of the preallocated file (1MB) and passes
 * the absolute NVMe LBAs to the kernel; the kernel drives the NVMe controller
 * polled and stores one 64KB ring-buffer snapshot per boot in a slot.
 */
#define DGX_PLATFORM_KMSG_READ   6u  /* arg=buf, size=capacity */
#define DGX_PLATFORM_LOG_BEGIN   7u  /* -> boot_count (>=1) or -1 */
#define DGX_PLATFORM_LOG_WRITE   8u  /* arg=text, size=len */
#define DGX_PLATFORM_LOG_FLUSH   9u  /* flush controller write cache */

/* ---- PCIe config-space access (CAP_ROOT gated) ---- */
#define DGX_PLATFORM_PCI_CFG_READ  10u /* arg=&dgx_pci_cfg_t, size=sizeof */
#define DGX_PLATFORM_PCI_CFG_WRITE 11u

typedef struct __attribute__((packed)) {
    uint32_t seg;
    uint8_t  bus;
    uint8_t  dev;
    uint8_t  fn;
    uint8_t  width;   /* 1, 2 or 4 bytes */
    uint32_t off;
    uint32_t val;
} dgx_pci_cfg_t;

/* ---- NVMe raw block access (CAP_ROOT gated) ---- */
#define DGX_PLATFORM_NVME_INFO  12u /* arg=&dgx_nvme_info_t, size=sizeof */
#define DGX_PLATFORM_NVME_READ  13u /* arg=&dgx_nvme_req_t, size=sizeof */
#define DGX_PLATFORM_NVME_WRITE 14u
#define DGX_PLATFORM_NVME_FLUSH 15u
#define DGX_PLATFORM_NVME_SMART 17u

typedef struct __attribute__((packed)) {
    uint64_t sectors;
    uint32_t block_size;
    int32_t  present;
} dgx_nvme_info_t;

typedef struct __attribute__((packed)) {
    int32_t  present;
    int32_t  temp_k;
    uint16_t crit_warn;
    uint16_t avail_spare;
    uint16_t spare_thresh;
    uint16_t pct_used;
    uint64_t data_units_read;
    uint64_t data_units_written;
    uint64_t power_cycles;
    uint64_t power_on_hours;
    uint64_t unsafe_shutdowns;
    uint64_t media_errors;
    uint64_t error_log_entries;
    char     model[40];
    char     serial[20];
} dgx_nvme_smart_t;


typedef struct __attribute__((packed)) {
    uint64_t lba;
    uint64_t buf;      /* user pointer */
    uint32_t sectors;
    uint32_t status;   /* out: sectors done on success */
} dgx_nvme_req_t;

#define DGX_LOG_MAX_CLUSTERS  512
#define DGX_LOG_FILE_BYTES    (1024u * 1024u)
#define DGX_LOG_HEADER_BYTES  4096u
#define DGX_LOG_SLOT_BYTES    66048u   /* 512-byte header + 64KB payload */
#define DGX_LOG_SLOT_HDR_BYTES 512u
#define DGX_LOG_SLOT_PAYLOAD  (DGX_LOG_SLOT_BYTES - DGX_LOG_SLOT_HDR_BYTES)

#define DGX_LOG_FILE_MAGIC    "SPKLOG01"
#define DGX_LOG_SLOT_MAGIC    "SPKSLOT1"
#define DGX_LOG_FORMAT_VERSION 1u

typedef struct __attribute__((packed)) {
    char     magic[8];
    uint32_t version;
    uint32_t header_bytes;
    uint32_t boot_count;
    uint32_t active_slot;
    uint32_t slot_bytes;
    uint32_t slot_count;
    uint32_t seq;
    uint32_t len;
    uint32_t wdt_status;
    uint8_t  pad[512 - 8 - 9 * 4];
} dgx_log_file_hdr_t;

typedef struct __attribute__((packed)) {
    char     magic[8];
    uint32_t version;
    uint32_t boot_count;
    uint32_t seq;
    uint32_t len;
    uint32_t wdt_status;
    uint8_t  pad[512 - 8 - 5 * 4];
} dgx_log_slot_hdr_t;

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(dgx_log_file_hdr_t) == 512, "log file header size");
_Static_assert(sizeof(dgx_log_slot_hdr_t) == 512, "log slot header size");
#endif

/* Watchdog defaults (seconds). */
#define DGX_WDT_BOOT_TIMEOUT   120u  /* kernel early arm until userspace ready */
#define DGX_WDT_RUN_TIMEOUT    30u   /* boot-watchdog runtime timeout */
#define DGX_WDT_RUN_PET        10u
#define DGX_WDT_RUN_LIFETIME   3600u /* run lifetime; 0 disables */

#ifdef __cplusplus
}
#endif

#endif
