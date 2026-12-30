#include <stdint.h>
#include <string.h>
#include <kernel/hw_info.h>
#include <mm/mmu.h>
#include "hw_arch.h"
#include "dgx_spark.h"

/*
 * PCIe network probe for the DGX Spark bring-up image.
 *
 * Scans the ACPI MCFG ECAM windows mapped by arch_vm() (first two buses of
 * each segment: root port on bus 0, endpoint on bus 1 on GB10), logs every
 * function found, and publishes the network functions (class 0x02xxxx:
 * RTL8127 10GbE, ConnectX-7, MT7925) in the platform_data extension for the
 * /bin/netprobe user-space tool.  The RTL8127 BAR2 physical address, MEM
 * decode flag and PCIe link status are included so netprobe can read the
 * MAC/link registers itself.
 */

#define ECAM_FN_STRIDE 0x1000u
#define ECAM_DEV_SHIFT 15
#define ECAM_BUS_SHIFT 20

uint64_t dgx_nvme_bar_phy = 0;
uint32_t dgx_nvme_bar_size = 0;
int dgx_nvme_present = 0;

static uint32_t ecam_r32(int idx, uint8_t bus, uint8_t dev, uint8_t fn,
        uint32_t off) {
    const dgx_ecam_region_t* r = &dgx_ecam[idx];
    if (bus < r->start_bus || bus > r->end_bus)
        return 0xFFFFFFFFu;
    uint32_t b = (uint32_t)(bus - r->start_bus);
    if (b >= DGX_ECAM_SCAN_BUSES || off >= ECAM_FN_STRIDE)
        return 0xFFFFFFFFu;
    uint64_t addr = DGX_ECAM_VA_BASE +
            (uint64_t)idx * DGX_ECAM_SLOT_SIZE +
            ((uint64_t)b << ECAM_BUS_SHIFT) +
            ((uint64_t)dev << ECAM_DEV_SHIFT) +
            ((uint64_t)fn << 12) + (off & ~3u);
    return *(volatile uint32_t*)(uintptr_t)addr;
}

static uint16_t ecam_r16(int idx, uint8_t bus, uint8_t dev, uint8_t fn,
        uint32_t off) {
    uint32_t w = ecam_r32(idx, bus, dev, fn, off & ~3u);
    return (uint16_t)((w >> ((off & 3u) * 8u)) & 0xFFFFu);
}

static uint8_t ecam_r8(int idx, uint8_t bus, uint8_t dev, uint8_t fn,
        uint32_t off) {
    uint32_t w = ecam_r32(idx, bus, dev, fn, off & ~3u);
    return (uint8_t)((w >> ((off & 3u) * 8u)) & 0xFFu);
}

static void ecam_w32(int idx, uint8_t bus, uint8_t dev, uint8_t fn,
        uint32_t off, uint32_t val) {
    const dgx_ecam_region_t* r = &dgx_ecam[idx];
    if (bus < r->start_bus || bus > r->end_bus)
        return;
    uint32_t b = (uint32_t)(bus - r->start_bus);
    if (b >= DGX_ECAM_SCAN_BUSES || off >= ECAM_FN_STRIDE)
        return;
    uint64_t addr = DGX_ECAM_VA_BASE +
            (uint64_t)idx * DGX_ECAM_SLOT_SIZE +
            ((uint64_t)b << ECAM_BUS_SHIFT) +
            ((uint64_t)dev << ECAM_DEV_SHIFT) +
            ((uint64_t)fn << 12) + (off & ~3u);
    *(volatile uint32_t*)(uintptr_t)addr = val;
}

static int ecam_idx_of_seg(uint32_t seg) {
    for (uint32_t i = 0; i < dgx_ecam_count && i < DGX_ECAM_MAX; i++) {
        if ((uint32_t)dgx_ecam[i].segment == seg)
            return (int)i;
    }
    return -1;
}

static int ecam_ok(const dgx_ecam_region_t* r, uint8_t bus, uint8_t dev,
        uint8_t fn, uint32_t off) {
    if (!r || r->base == 0)
        return 0;
    if (bus < r->start_bus || bus > r->end_bus)
        return 0;
    if ((uint32_t)(bus - r->start_bus) >= DGX_ECAM_SCAN_BUSES)
        return 0;
    if (dev >= 32 || fn >= 8 || off >= ECAM_FN_STRIDE)
        return 0;
    return 1;
}

int dgx_pci_cfg_read(uint32_t seg, uint8_t bus, uint8_t dev, uint8_t fn,
        uint32_t off, uint8_t width, uint32_t* val) {
    if (val == 0 || (width != 1 && width != 2 && width != 4))
        return -1;
    int idx = ecam_idx_of_seg(seg);
    if (idx < 0 || !ecam_ok(&dgx_ecam[idx], bus, dev, fn, off))
        return -1;
    if (width == 4) {
        if ((off & 3u) != 0)
            return -1;
        *val = ecam_r32(idx, bus, dev, fn, off);
    } else if (width == 2) {
        if ((off & 1u) != 0)
            return -1;
        *val = ecam_r16(idx, bus, dev, fn, off);
    } else {
        *val = ecam_r8(idx, bus, dev, fn, off);
    }
    return 0;
}

int dgx_pci_cfg_write(uint32_t seg, uint8_t bus, uint8_t dev, uint8_t fn,
        uint32_t off, uint8_t width, uint32_t val) {
    if (width != 1 && width != 2 && width != 4)
        return -1;
    int idx = ecam_idx_of_seg(seg);
    if (idx < 0 || !ecam_ok(&dgx_ecam[idx], bus, dev, fn, off))
        return -1;
    if (width == 4) {
        if ((off & 3u) != 0)
            return -1;
        ecam_w32(idx, bus, dev, fn, off, val);
    } else {
        if ((off & (width - 1u)) != 0)
            return -1;
        uint32_t shift = (off & 3u) * 8u;
        uint32_t mask = (width == 2 ? 0xFFFFu : 0xFFu) << shift;
        uint32_t cur = ecam_r32(idx, bus, dev, fn, off & ~3u);
        cur = (cur & ~mask) | ((val << shift) & mask);
        ecam_w32(idx, bus, dev, fn, off & ~3u, cur);
    }
    return 0;
}

static void dbg_hex_n(uint32_t v, int digits) {
    static const char h[] = "0123456789abcdef";
    char buf[9];
    if (digits > 8)
        digits = 8;
    for (int i = digits - 1; i >= 0; i--) {
        buf[i] = h[v & 0xF];
        v >>= 4;
    }
    buf[digits] = 0;
    dgx_dbg_puts(buf);
}

static void dbg_bdf(uint16_t segment, uint16_t bdf) {
    dbg_hex_n(segment, 4);
    dgx_dbg_puts(":");
    dbg_hex_n((bdf >> 8) & 0xFF, 2);
    dgx_dbg_puts(":");
    dbg_hex_n((bdf >> 3) & 0x1F, 2);
    dgx_dbg_puts(".");
    dgx_dbg_dec(bdf & 0x7);
}

/* Walk the PCI capability list to the PCIe capability and decode the
 * negotiated link speed/width from Link Status. */
static void pcie_link(int idx, uint8_t bus, uint8_t dev, uint8_t fn,
        uint8_t* out_speed, uint8_t* out_width) {
    *out_speed = 0;
    *out_width = 0;
    uint16_t status = ecam_r16(idx, bus, dev, fn, 0x06);
    if (!(status & (1u << 4)))
        return;
    uint32_t cap = ecam_r8(idx, bus, dev, fn, 0x34) & 0xFCu;
    for (int guard = 0; guard < 48 && cap >= 0x40; guard++) {
        uint8_t id = ecam_r8(idx, bus, dev, fn, cap);
        if (id == 0x10) {
            uint16_t ls = ecam_r16(idx, bus, dev, fn, cap + 0x12);
            *out_speed = (uint8_t)(ls & 0xFu);
            *out_width = (uint8_t)((ls >> 4) & 0x3Fu);
            return;
        }
        uint32_t next = ecam_r8(idx, bus, dev, fn, cap + 1) & 0xFCu;
        if (next == 0 || next == cap)
            break;
        cap = next;
    }
}

void dgx_pci_probe_init(void) {
    static int done = 0;
    if (done)
        return;
    done = 1;

    dgx_spark_ext_t ext;
    memset(&ext, 0, sizeof(ext));

    uint32_t nvme_count = 0;
    int nvme_mem_bar = 0;
    int nvme_idx = 0;
    uint8_t nvme_bus = 0, nvme_dev = 0, nvme_fn = 0;
    uint64_t nvme_bar = 0;
    dgx_nvme_present = 0;
    dgx_nvme_bar_phy = 0;

    uint32_t found = 0;
    for (uint32_t i = 0; i < dgx_ecam_count && i < DGX_ECAM_MAX; i++) {
        const dgx_ecam_region_t* r = &dgx_ecam[i];
        uint8_t first_bus = r->start_bus;
        uint8_t last_bus = r->end_bus;
        if (last_bus > first_bus + (DGX_ECAM_SCAN_BUSES - 1))
            last_bus = (uint8_t)(first_bus + (DGX_ECAM_SCAN_BUSES - 1));
        for (uint32_t bus = first_bus; bus <= last_bus; bus++) {
            for (uint32_t dev = 0; dev < 32; dev++) {
                for (uint32_t fn = 0; fn < 8; fn++) {
                    uint32_t id = ecam_r32((int)i, (uint8_t)bus,
                            (uint8_t)dev, (uint8_t)fn, 0x00);
                    if (id == 0xFFFFFFFFu || id == 0)
                        continue;
                    uint16_t vendor = (uint16_t)(id & 0xFFFFu);
                    uint16_t device = (uint16_t)(id >> 16);
                    if (vendor == 0xFFFFu) {
                        if (fn == 0)
                            break;
                        continue;
                    }
                    uint32_t classrev = ecam_r32((int)i, (uint8_t)bus,
                            (uint8_t)dev, (uint8_t)fn, 0x08);
                    uint8_t base_class = (uint8_t)(classrev >> 24);
                    uint8_t subclass = (uint8_t)((classrev >> 16) & 0xFFu);
                    uint16_t bdf = (uint16_t)((bus << 8) | (dev << 3) | fn);
                    uint8_t speed = 0, width = 0;
                    pcie_link((int)i, (uint8_t)bus, (uint8_t)dev,
                            (uint8_t)fn, &speed, &width);

                    dgx_dbg_puts("dgx: pci ");
                    dbg_bdf((uint16_t)r->segment, bdf);
                    dgx_dbg_puts(" ");
                    dbg_hex_n(vendor, 4);
                    dgx_dbg_puts(":");
                    dbg_hex_n(device, 4);
                    dgx_dbg_puts(" class=");
                    dbg_hex_n(base_class, 2);
                    dbg_hex_n(subclass, 2);
                    dgx_dbg_puts(" link=");
                    dgx_dbg_dec(speed);
                    dgx_dbg_puts("x");
                    dgx_dbg_dec(width);
                    dgx_dbg_puts("\n");
                    found++;

                    if (base_class == 0x02 && ext.count < DGX_NET_MAX) {
                        dgx_net_nic_t* n = &ext.nic[ext.count];
                        n->segment = (uint8_t)r->segment;
                        n->bdf = bdf;
                        n->vendor = vendor;
                        n->device = device;
                        n->subclass = subclass;
                        n->link = dgx_link_encode(speed, width);
                        ext.count++;
                    }
                    uint8_t progif = (uint8_t)((classrev >> 8) & 0xFFu);
                    if (base_class == 0x01 && subclass == 0x08 &&
                            progif == 0x02) {
                        nvme_count++;
                        if (nvme_count == 1) {
                            uint32_t bar0 = ecam_r32((int)i, (uint8_t)bus,
                                    (uint8_t)dev, (uint8_t)fn, 0x10);
                            uint32_t bar1 = ecam_r32((int)i, (uint8_t)bus,
                                    (uint8_t)dev, (uint8_t)fn, 0x14);
                            if ((bar0 & 1u) == 0) {
                                uint64_t bar = (uint64_t)(bar0 & ~0xFu);
                                if ((bar0 & 0x6u) == 0x4u)
                                    bar |= (uint64_t)bar1 << 32;
                                if (bar != 0) {
                                    nvme_bar = bar;
                                    nvme_mem_bar = 1;
                                    nvme_idx = (int)i;
                                    nvme_bus = (uint8_t)bus;
                                    nvme_dev = (uint8_t)dev;
                                    nvme_fn = (uint8_t)fn;
                                }
                            }
                        }
                    }
                    if (vendor == 0x10ec && device == 0x8127) {
                        uint32_t bar2 = ecam_r32((int)i, (uint8_t)bus,
                                (uint8_t)dev, (uint8_t)fn, 0x18);
                        uint32_t bar3 = ecam_r32((int)i, (uint8_t)bus,
                                (uint8_t)dev, (uint8_t)fn, 0x1C);
                        uint64_t bar = ((uint64_t)bar3 << 32) |
                                (uint64_t)(bar2 & ~0xFu);
                        if ((bar2 & 0x6u) != 0x4u)
                            bar = (uint64_t)(bar2 & ~0xFu);
                        uint16_t cmd = ecam_r16((int)i, (uint8_t)bus,
                                (uint8_t)dev, (uint8_t)fn, 0x04);
                        ext.rtl8127_bar2 = bar;
                        ext.rtl8127_mem_decode = (cmd & 0x2u) ? 1 : 0;
                        ext.rtl8127_speed = speed;
                        ext.rtl8127_width = width;
                    }
                }
            }
        }
    }
    dgx_dbg_puts("dgx: ecam n=");
    dgx_dbg_dec(dgx_ecam_count);
    dgx_dbg_puts("\n");
    for (uint32_t i = 0; i < dgx_ecam_count && i < DGX_ECAM_MAX; i++) {
        dgx_dbg_puts("dgx: ecam[");
        dgx_dbg_dec(i);
        dgx_dbg_puts("] seg=");
        dgx_dbg_dec(dgx_ecam[i].segment);
        dgx_dbg_puts(" bus=");
        dgx_dbg_dec(dgx_ecam[i].start_bus);
        dgx_dbg_puts("-");
        dgx_dbg_dec(dgx_ecam[i].end_bus);
        dgx_dbg_puts(" base=");
        dgx_dbg_hex(dgx_ecam[i].base);
        dgx_dbg_puts("\n");
    }
    dgx_dbg_puts("dgx: nvme count=");
    dgx_dbg_dec(nvme_count);
    dgx_dbg_puts(" mem_bar=");
    dgx_dbg_dec((uint32_t)nvme_mem_bar);
    dgx_dbg_puts(" idx=");
    dgx_dbg_dec((uint32_t)nvme_idx);
    dgx_dbg_puts("\n");
    if (nvme_count == 1 && nvme_mem_bar) {
        uint16_t cmd = ecam_r16(nvme_idx, nvme_bus, nvme_dev, nvme_fn, 0x04);
        ecam_w32(nvme_idx, nvme_bus, nvme_dev, nvme_fn, 0x04,
                ((uint32_t)cmd & 0xFFFFu) | 0x6u);
        dgx_nvme_bar_phy = nvme_bar;
        dgx_nvme_bar_size = 0x4000u;
        dgx_nvme_present = 1;
        dgx_dbg_puts("dgx: nvme bar=");
        dgx_dbg_hex(nvme_bar);
        dgx_dbg_puts("\n");
    } else if (nvme_count > 1) {
        dgx_dbg_puts("dgx: nvme controllers=");
        dgx_dbg_dec(nvme_count);
        dgx_dbg_puts(" (persistent log disabled)\n");
    }
    if (DGX_PLATFORM_EXT_OFF + sizeof(ext) <= PLATFORM_DATA_SIZE) {
        memcpy(_sys_info.platform_data + DGX_PLATFORM_EXT_OFF, &ext,
                sizeof(ext));
    }
    dgx_dbg_puts("dgx: netprobe pci devices=");
    dgx_dbg_dec(found);
    dgx_dbg_puts(" network=");
    dgx_dbg_dec(ext.count);
    dgx_dbg_puts("\n");
}
