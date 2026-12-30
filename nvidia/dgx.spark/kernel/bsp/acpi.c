#include <stdint.h>
#include <kernel/hw_info.h>
#include <mm/mmu.h>
#include "hw_arch.h"

/*
 * Minimal ACPI table consumer for the DGX Spark port.
 *
 * GB10 has no usable device tree: every hardware description comes from the
 * 18 ACPI tables the UEFI loader copies into the bootinfo blob.  This file
 * extracts the pieces the kernel bring-up needs:
 *   APIC (MADT): GICD base/version, GICR regions, per-CPU MPIDRs
 *   GTDT:        ARM generic timer PPI numbers
 *   SPCR:        8250 UART base address / baud rate
 *   MCFG:        PCIe ECAM windows (stored for later PCIe/NVMe work)
 *   DSDT:        copied to a persistent buffer for runtime platform-device
 *                (_HID/_UID/_CRS) lookup; the bootinfo page is reused later
 */

#define DGX_DSDT_MAX (128u * 1024u)
static uint8_t _dsdt_copy[DGX_DSDT_MAX];
static uint32_t _dsdt_len;

int dgx_acpi_ok = 0;
uint64_t dgx_gicd_phy = 0;
uint32_t dgx_gicd_size = 0x10000;
struct dgx_gicr_region dgx_gicr_regions[DGX_GICR_MAX_REGIONS];
uint32_t dgx_gicr_region_count = 0;
uint32_t dgx_timer_irq = DGX_GIC_TIMER_IRQ;
uint64_t dgx_uart_phy = DGX_UART_PHY;
uint32_t dgx_uart_baud = DGX_UART_BAUD;
uint32_t dgx_uart_clk = 0;
uint32_t dgx_acpi_cpu_count = 1;
uint64_t dgx_madt_mpidr[DGX_MAX_CORES];
uint32_t dgx_madt_mpidr_count = 0;

dgx_ecam_region_t dgx_ecam[DGX_ECAM_MAX];
uint32_t dgx_ecam_count = 0;

static uint16_t le16(const uint8_t* p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t le64(const uint8_t* p) {
    return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32);
}

static int sig_eq(const void* p, const char* s) {
    const uint8_t* a = (const uint8_t*)p;
    for (int i = 0; i < 4; i++) {
        if (a[i] != (uint8_t)s[i])
            return 0;
    }
    return 1;
}

static const uint8_t* acpi_find(const char* sig, uint32_t* out_len) {
    dgx_bootinfo_t* bi = dgx_bootinfo();
    if (bi->magic != DGX_BOOTINFO_MAGIC)
        return 0;
    uint32_t n = bi->acpi_tbl_count;
    if (n > DGX_ACPI_MAX)
        n = DGX_ACPI_MAX;
    const uint8_t* base = (const uint8_t*)bi;
    for (uint32_t i = 0; i < n; i++) {
        dgx_acpi_tbl_t* t = &bi->acpi_tbl[i];
        if (!sig_eq(t->sig, sig))
            continue;
        if (t->len < 36 || t->off > DGX_BOOTINFO_SIZE ||
                t->len > DGX_BOOTINFO_SIZE - t->off)
            return 0;
        if (out_len)
            *out_len = t->len;
        return base + t->off;
    }
    return 0;
}

static void add_gicr_region(uint64_t base, uint32_t size) {
    if (base == 0 || size == 0)
        return;
    for (uint32_t i = 0; i < dgx_gicr_region_count; i++) {
        if (dgx_gicr_regions[i].base == base)
            return;
    }
    if (dgx_gicr_region_count >= DGX_GICR_MAX_REGIONS)
        return;
    dgx_gicr_regions[dgx_gicr_region_count].base = base;
    dgx_gicr_regions[dgx_gicr_region_count].size = size;
    dgx_gicr_region_count++;
}

static void add_mpidr(uint64_t mpidr) {
    for (uint32_t i = 0; i < dgx_madt_mpidr_count; i++) {
        if (dgx_madt_mpidr[i] == mpidr)
            return;
    }
    if (dgx_madt_mpidr_count >= DGX_MAX_CORES)
        return;
    dgx_madt_mpidr[dgx_madt_mpidr_count++] = mpidr;
}

static void parse_madt(const uint8_t* t, uint32_t len) {
    uint32_t gicc = 0;
    uint64_t gicr_min = 0, gicr_max = 0;
    uint64_t raw_mpidr[DGX_MAX_CORES];
    uint32_t raw_n = 0;
    int has_nonzero = 0;

    if (len < 44)
        return;
    uint32_t off = 44;
    while (off + 2 <= len) {
        uint8_t type = t[off];
        uint8_t slen = t[off + 1];
        if (slen < 2 || off + slen > len)
            break;
        const uint8_t* p = t + off;

        if (type == 0x0B && slen >= 76) {
            /* GIC CPU Interface (GICC): uid@8, gicr_base@60, mpidr@68 */
            gicc++;
            uint64_t gicr_base = le64(p + 60);
            if (gicr_base != 0) {
                if (gicr_min == 0 || gicr_base < gicr_min)
                    gicr_min = gicr_base;
                if (gicr_base + 0x20000ULL > gicr_max)
                    gicr_max = gicr_base + 0x20000ULL;
            }
            uint64_t m = le64(p + 68) & 0xFFFFFFULL;
            if (m != 0)
                has_nonzero = 1;
            if (raw_n < DGX_MAX_CORES)
                raw_mpidr[raw_n++] = m;
        } else if (type == 0x0C && slen >= 24) {
            /* GIC Distributor (GICD): base@8 */
            uint64_t base = le64(p + 8);
            if (base != 0 && dgx_gicd_phy == 0)
                dgx_gicd_phy = base;
        } else if (type == 0x0E && slen >= 16) {
            /* GIC Redistributor (GICR): base@4, length@12 */
            add_gicr_region(le64(p + 4), le32(p + 12));
        }
        off += slen;
    }

    /* MPIDR 0 is a valid affinity (core 0).  Only treat the GICC MPIDR
     * fields as absent when several entries are all zero (then the loader and
     * GICR_TYPER scan supply the real table). */
    if (gicc == 1 || has_nonzero) {
        for (uint32_t i = 0; i < raw_n; i++)
            add_mpidr(raw_mpidr[i]);
    }

    if (dgx_gicr_region_count == 0 && gicr_min != 0 && gicr_max > gicr_min) {
        uint64_t sz = gicr_max - gicr_min;
        if (sz > 0xFFFFFFFFULL)
            sz = 0xFFFFFFFFULL;
        add_gicr_region(gicr_min, (uint32_t)sz);
    }
    if (gicc > 0)
        dgx_acpi_cpu_count = gicc;
    else if (dgx_madt_mpidr_count > 0)
        dgx_acpi_cpu_count = dgx_madt_mpidr_count;
}

static void parse_gtdt(const uint8_t* t, uint32_t len) {
    if (len < 96)
        return;
    uint32_t virt_irq = le32(t + 64);
    uint32_t virt_flags = le32(t + 68);
    uint32_t phys_irq = le32(t + 56);
    if (virt_irq == 0)
        virt_irq = DGX_GIC_TIMER_IRQ;
    else if (virt_irq < 16)
        virt_irq += 16;  /* PPI index form -> INTID */
    dgx_timer_irq = virt_irq;
    dgx_dbg_puts("dgx: GTDT phys_irq=");
    dgx_dbg_dec(phys_irq);
    dgx_dbg_puts(" virt_irq=");
    dgx_dbg_dec(virt_irq);
    dgx_dbg_puts(" flags=");
    dgx_dbg_hex(virt_flags);
    dgx_dbg_puts("\n");

    /* Platform timer list: look for the non-secure SBSA GWDT entry. */
    uint32_t cnt = le32(t + 88);
    uint32_t off = le32(t + 92);
    if (off < 96 || off >= len)
        return;
    while (cnt-- > 0 && off + 4 <= len) {
        uint8_t type = t[off];
        uint16_t elen = (uint16_t)(le16(t + off + 1));
        if (elen < 4 || off + elen > len)
            break;
        if (type == 1 && elen >= 28) {
            uint64_t refresh = le64(t + off + 4);
            uint64_t ctrl = le64(t + off + 12);
            uint32_t gsiv = le32(t + off + 20);
            uint32_t flags = le32(t + off + 24);
            if (!(flags & 4u) && refresh != 0 && ctrl != 0 &&
                    dgx_wdt_ctrl_phy == 0) {
                dgx_wdt_ctrl_phy = ctrl;
                dgx_wdt_refresh_phy = refresh;
                dgx_wdt_gsiv = gsiv;
                dgx_wdt_flags = flags;
                dgx_wdt_present = 1;
                break;
            }
        }
        off += elen;
    }
}

static void parse_spcr(const uint8_t* t, uint32_t len) {
    if (len < 52)
        return;
    uint64_t base = le64(t + 44);
    if (base != 0 && base != 0xFFFFFFFFFFFFFFFFULL)
        dgx_uart_phy = base;
    if (len >= 80)
        dgx_uart_clk = le32(t + 76);   /* UART input clock frequency */
    if (len >= 84) {
        uint32_t baud = le32(t + 80);  /* precise baud rate (SPCR rev 2+) */
        if (baud != 0)
            dgx_uart_baud = baud;
    }
    dgx_uart_hw_init();
}

static void parse_mcfg(const uint8_t* t, uint32_t len) {
    if (len < 44)
        return;
    uint32_t off = 44;
    while (off + 16 <= len && dgx_ecam_count < DGX_ECAM_MAX) {
        const uint8_t* p = t + off;
        uint64_t base = le64(p);
        uint8_t sbus = p[10], ebus = p[11];
        off += 16;
        if (base == 0 || (base & (PAGE_SIZE - 1u)) != 0 || ebus < sbus)
            continue;
        dgx_ecam_region_t* r = &dgx_ecam[dgx_ecam_count++];
        r->base = base;
        r->segment = le16(p + 8);
        r->start_bus = sbus;
        r->end_bus = ebus;
    }
}

static int aml_pkg_len(const uint8_t* p, const uint8_t* end,
        uint32_t* out_len, uint32_t* out_used) {
    if (p >= end)
        return 0;
    uint8_t b0 = p[0];
    uint32_t n = (uint32_t)(b0 >> 6);
    if (n == 0) {
        *out_len = (uint32_t)(b0 & 0x3fu);
        *out_used = 1;
        return 1;
    }
    if (p + n >= end)
        return 0;
    uint32_t v = (uint32_t)(b0 & 0x0fu);
    for (uint32_t i = 1; i <= n; i++)
        v |= ((uint32_t)p[i]) << (4u + 8u * (i - 1u));
    *out_len = v;
    *out_used = 1u + n;
    return 1;
}

static int aml_parse_int(const uint8_t* p, const uint8_t* end,
        uint64_t* out, uint32_t* out_used) {
    if (p >= end)
        return 0;
    uint8_t op = p[0];
    uint32_t used = 0;
    uint64_t v = 0;
    if (op == 0x00) {
        used = 1;
    } else if (op == 0x01) {
        v = 1;
        used = 1;
    } else if (op == 0xFF) {
        v = ~0ULL;
        used = 1;
    } else if (op == 0x0A) {
        if (p + 2 > end)
            return 0;
        v = p[1];
        used = 2;
    } else if (op == 0x0B) {
        if (p + 3 > end)
            return 0;
        v = le16(p + 1);
        used = 3;
    } else if (op == 0x0C) {
        if (p + 5 > end)
            return 0;
        v = le32(p + 1);
        used = 5;
    } else if (op == 0x0E) {
        if (p + 9 > end)
            return 0;
        v = le64(p + 1);
        used = 9;
    } else if (op == 0x0D) {
        /* Decimal _UID strings are allowed by ACPI. */
        const uint8_t* s = p + 1;
        const uint8_t* q = s;
        while (q < end && *q != 0)
            q++;
        if (q >= end || q == s)
            return 0;
        for (const uint8_t* c = s; c < q; c++) {
            if (*c < '0' || *c > '9')
                return 0;
            v = v * 10u + (uint64_t)(*c - '0');
        }
        used = (uint32_t)(q - p) + 1u;
    } else {
        return 0;
    }
    *out = v;
    if (out_used)
        *out_used = used;
    return 1;
}

static void aml_parse_resources(const uint8_t* p, uint32_t len,
        dgx_acpi_device_t* out) {
    uint32_t off = 0;
    while (off < len) {
        uint8_t tag = p[off];
        if (tag == 0x79)
            break;
        if (tag & 0x80) {
            if (off + 3 > len)
                break;
            uint8_t type = (uint8_t)(tag & 0x7fu);
            uint32_t dlen = (uint32_t)p[off + 1] |
                    ((uint32_t)p[off + 2] << 8);
            if (dlen > len - off - 3)
                break;
            const uint8_t* pl = p + off + 3;
            if (type == 0x06 && dlen >= 9) {
                uint64_t base = le32(pl + 1);
                uint64_t size = le32(pl + 5);
                if (base != 0 && size != 0 &&
                        out->mem_count < DGX_ACPI_MAX_MEM) {
                    out->mem_base[out->mem_count] = base;
                    out->mem_size[out->mem_count] = size;
                    out->mem_count++;
                }
            } else if (type == 0x09 && dlen >= 6) {
                uint32_t count = pl[1];
                if (count > (dlen - 2u) / 4u)
                    count = (dlen - 2u) / 4u;
                for (uint32_t i = 0; i < count &&
                        out->irq_count < DGX_ACPI_MAX_IRQ; i++)
                    out->irq[out->irq_count++] = le32(pl + 2 + i * 4u);
            }
            off += 3 + dlen;
        } else {
            uint32_t slen = (uint32_t)(tag & 0x07u);
            if (slen > len - off - 1)
                break;
            off += 1 + slen;
        }
    }
}

static int aml_name_eq(const uint8_t* p, const char* s) {
    for (int i = 0; i < 4; i++) {
        if (p[i] != (uint8_t)s[i])
            return 0;
    }
    return 1;
}

static int aml_parse_buffer_op(const uint8_t* bufop, const uint8_t* end,
        dgx_acpi_device_t* out) {
    if (bufop >= end || *bufop != 0x11)
        return 0;
    uint32_t pkg = 0, used = 0;
    const uint8_t* pkg_start = bufop + 1;
    if (!aml_pkg_len(pkg_start, end, &pkg, &used))
        return 0;
    if (pkg == 0 || pkg > (uint32_t)(end - pkg_start) || used >= pkg)
        return 0;
    const uint8_t* pkg_end = pkg_start + pkg;
    const uint8_t* body = pkg_start + used;
    uint64_t bsz = 0;
    uint32_t iu = 0;
    if (!aml_parse_int(body, pkg_end, &bsz, &iu) ||
            bsz == 0 || bsz > (uint64_t)(pkg_end - body - iu))
        return 0;
    aml_parse_resources(body + iu, (uint32_t)bsz, out);
    return out->mem_count != 0 || out->irq_count != 0;
}

static int aml_parse_crs(const uint8_t* p, const uint8_t* end,
        dgx_acpi_device_t* out) {
    const uint8_t* scan_end = p + 32;
    if (scan_end > end)
        scan_end = end;
    for (const uint8_t* scan = p; scan < scan_end; scan++) {
        if (*scan != 0x11)
            continue;
        if (aml_parse_buffer_op(scan, end, out))
            return 1;
    }
    return 0;
}

static int aml_parse_crs_named(const uint8_t* crs_pos, const uint8_t* props,
        const uint8_t* prop_end, dgx_acpi_device_t* out) {
    const uint8_t* lim = crs_pos + 24;
    if (lim > prop_end)
        lim = prop_end;
    for (const uint8_t* r = crs_pos + 4; r + 5 <= lim; r++) {
        if (r[0] != 0xa4)
            continue;
        const uint8_t* name = r + 1;
        for (const uint8_t* s = props; s + 6 <= prop_end; s++) {
            if (s[0] == 0x08 && aml_name_eq(s + 1, (const char*)name) &&
                    s[5] == 0x11) {
                if (aml_parse_buffer_op(s + 5, prop_end, out))
                    return 1;
            }
        }
    }
    return 0;
}

static int acpi_lookup_device(const char* hid, int match_uid, uint32_t arg,
        dgx_acpi_device_t* out) {
    if (hid == 0 || out == 0)
        return -1;
    char query[16];
    uint32_t qi = 0;
    while (qi < sizeof(query) - 1 && hid[qi] != 0) {
        query[qi] = hid[qi];
        qi++;
    }
    query[qi] = 0;

    uint8_t* dst = (uint8_t*)out;
    for (uint32_t i = 0; i < sizeof(*out); i++)
        dst[i] = 0;

    uint32_t tlen = _dsdt_len;
    if (tlen <= 36)
        return -1;
    const uint8_t* p = _dsdt_copy + 36;
    const uint8_t* end = _dsdt_copy + tlen;
    uint32_t match_idx = 0;

    for (const uint8_t* q = p; q + 2 <= end; q++) {
        if (q[0] != 0x5b || q[1] != 0x82)
            continue;
        uint32_t pkg = 0, used = 0;
        const uint8_t* pkg_start = q + 2;
        if (!aml_pkg_len(pkg_start, end, &pkg, &used))
            continue;
        if (pkg == 0 || pkg > (uint32_t)(end - pkg_start))
            continue;
        const uint8_t* pkg_end = pkg_start + pkg;
        const uint8_t* props = pkg_start + used + 4;
        if (props > pkg_end)
            continue;
        const uint8_t* prop_end = pkg_end;
        for (const uint8_t* r = props; r + 1 < prop_end; r++) {
            if (r[0] == 0x5b && r[1] == 0x82) {
                prop_end = r;
                break;
            }
        }

        int have_hid = 0;
        char dev_hid[16];
        for (uint32_t i = 0; i < sizeof(dev_hid); i++)
            dev_hid[i] = 0;
        for (const uint8_t* r = props; r + 5 <= prop_end; r++) {
            if (r[0] != 0x08 || !aml_name_eq(r + 1, "_HID"))
                continue;
            const uint8_t* v = r + 5;
            if (v < prop_end && *v == 0x0d) {
                const uint8_t* s = v + 1;
                uint32_t n = 0;
                while (s + n < prop_end && n < sizeof(dev_hid) - 1 &&
                        s[n] != 0) {
                    dev_hid[n] = (char)s[n];
                    n++;
                }
                dev_hid[n] = 0;
                have_hid = 1;
            }
            break;
        }
        if (!have_hid)
            continue;
        int match = 1;
        for (uint32_t i = 0; i < sizeof(dev_hid); i++) {
            if (dev_hid[i] != query[i]) {
                match = 0;
                break;
            }
            if (query[i] == 0)
                break;
        }
        if (!match)
            continue;

        uint32_t dev_uid = 0;
        for (const uint8_t* r = props; r + 5 <= prop_end; r++) {
            if (r[0] != 0x08 || !aml_name_eq(r + 1, "_UID"))
                continue;
            uint64_t v = 0;
            if (aml_parse_int(r + 5, prop_end, &v, 0))
                dev_uid = (uint32_t)v;
            break;
        }
        if (match_uid) {
            if (dev_uid != arg)
                continue;
        } else {
            if (match_idx != arg) {
                match_idx++;
                continue;
            }
        }

        for (const uint8_t* r = props; r + 4 <= prop_end; r++) {
            if (!aml_name_eq(r, "_CRS"))
                continue;
            if (aml_parse_crs(r + 4, prop_end, out) ||
                    aml_parse_crs_named(r, props, prop_end, out))
                break;
        }
        out->present = 1;
        out->uid = dev_uid;
        for (uint32_t i = 0; i < sizeof(out->hid) - 1 && query[i] != 0; i++)
            out->hid[i] = query[i];
        return 0;
    }
    return -1;
}

int dgx_acpi_find_device(const char* hid, uint32_t uid,
        dgx_acpi_device_t* out) {
    return acpi_lookup_device(hid, 1, uid, out);
}

int dgx_acpi_enum_device(const char* hid, uint32_t index,
        dgx_acpi_device_t* out) {
    return acpi_lookup_device(hid, 0, index, out);
}

/* Locate the _CPC SystemMemory register block base from the first CPU's
 * _CPC package (GenericRegister descriptors, 32-bit DWord access). */
int dgx_acpi_cppc_base(uint64_t* out_base) {
    if (out_base == 0 || _dsdt_len <= 36)
        return -1;
    const uint8_t* p = _dsdt_copy + 36;
    const uint8_t* end = _dsdt_copy + _dsdt_len;
    for (const uint8_t* c = p; c + 16 <= end; c++) {
        if (!aml_name_eq(c, "_CPC"))
            continue;
        const uint8_t* ret = 0;
        for (const uint8_t* r = c + 4; r + 5 <= end && r < c + 20; r++) {
            if (r[0] == 0xa4) {
                ret = r;
                break;
            }
        }
        if (ret == 0)
            continue;
        const uint8_t* name = ret + 1;
        for (const uint8_t* n = p; n + 6 <= end; n++) {
            if (n[0] != 0x08 || !aml_name_eq(n + 1, (const char*)name))
                continue;
            if (n[5] != 0x12)
                break;
            uint32_t pkg = 0, used = 0;
            const uint8_t* pkg_start = n + 6;
            if (!aml_pkg_len(pkg_start, end, &pkg, &used) ||
                    pkg == 0 || pkg > (uint32_t)(end - pkg_start))
                break;
            const uint8_t* pkg_end = pkg_start + pkg;
            const uint8_t* q = pkg_start + used + 1; /* skip NumElements */
            for (; q + 15 <= pkg_end; q++) {
                if (q[0] != 0x82 || q[1] != 0x0c || q[2] != 0x00 ||
                        q[3] != 0x00)
                    continue;
                uint8_t width = q[4];
                uint64_t addr = le64(q + 7);
                if (width == 32 && addr != 0) {
                    *out_base = addr & ~0xfffULL;
                    return 0;
                }
            }
            break;
        }
    }
    return -1;
}

void dgx_acpi_parse(void) {
    uint32_t len = 0;
    const uint8_t* t;

    dgx_gicd_phy = 0;
    dgx_gicr_region_count = 0;
    dgx_madt_mpidr_count = 0;
    dgx_acpi_cpu_count = 1;
    dgx_ecam_count = 0;
    dgx_timer_irq = DGX_GIC_TIMER_IRQ;
    dgx_uart_phy = DGX_UART_PHY;
    dgx_uart_baud = DGX_UART_BAUD;
    dgx_uart_clk = 0;
    dgx_acpi_ok = 0;

    t = acpi_find("APIC", &len);
    if (t) {
        parse_madt(t, len);
        dgx_acpi_ok = 1;
    } else {
        dgx_dbg_puts("dgx: WARNING no ACPI MADT in bootinfo\n");
    }

    t = acpi_find("GTDT", &len);
    if (t)
        parse_gtdt(t, len);

    t = acpi_find("SPCR", &len);
    if (t)
        parse_spcr(t, len);

    t = acpi_find("MCFG", &len);
    if (t)
        parse_mcfg(t, len);

    t = acpi_find("DSDT", &len);
    _dsdt_len = 0;
    if (t && len > 36 && len <= sizeof(_dsdt_copy)) {
        for (uint32_t i = 0; i < len; i++)
            _dsdt_copy[i] = t[i];
        _dsdt_len = len;
    } else if (t) {
        dgx_dbg_puts("dgx: WARNING DSDT too large\n");
    }
}
