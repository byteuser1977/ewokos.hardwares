#include <bsp/bsp_pci.h>
#include <ewoksys/syscall.h>

static uint32_t ecam_off(unsigned bus, unsigned dev, unsigned fn, uint32_t off) {
    return (bus << 20) | ((dev & 0x1fu) << 15) | ((fn & 7u) << 12) |
            (off & 0xffcu);
}

int bsp_pci_map_ecam(bsp_pci_t *pci, uint64_t ecam_phys, uint64_t va,
        uint32_t size) {
    if (pci == 0 || va == 0 || size == 0)
        return -1;
    ewokos_addr_t r = syscall3(SYS_MEM_MAP, (ewokos_addr_t)va,
            (ewokos_addr_t)ecam_phys, (ewokos_addr_t)size);
    if (r != (ewokos_addr_t)va)
        return -1;
    pci->ecam = (volatile uint8_t *)(uintptr_t)va;
    return 0;
}

void bsp_pci_attach(bsp_pci_t *pci, void *ecam_va) {
    if (pci != 0)
        pci->ecam = (volatile uint8_t *)ecam_va;
}

uint32_t bsp_pci_read32(const bsp_pci_t *pci, unsigned bus, unsigned dev,
        unsigned fn, uint32_t off) {
    if (pci == 0 || pci->ecam == 0)
        return 0xffffffffu;
    return *(volatile uint32_t *)(pci->ecam +
            ecam_off(bus, dev, fn, off));
}

void bsp_pci_write32(const bsp_pci_t *pci, unsigned bus, unsigned dev,
        unsigned fn, uint32_t off, uint32_t val) {
    if (pci == 0 || pci->ecam == 0)
        return;
    *(volatile uint32_t *)(pci->ecam + ecam_off(bus, dev, fn, off)) = val;
}

int bsp_pci_find(const bsp_pci_t *pci, unsigned bus, uint16_t vendor,
        uint16_t device, bsp_pci_loc_t *out) {
    if (pci == 0 || pci->ecam == 0 || out == 0)
        return -1;
    for (unsigned dev = 0; dev < 32; dev++) {
        for (unsigned fn = 0; fn < 8; fn++) {
            uint32_t vd = bsp_pci_read32(pci, bus, dev, fn, 0x00);
            if (vd == 0xffffffffu)
                continue;
            if ((vd & 0xffffu) == vendor && (vd >> 16) == device) {
                out->bus = (uint8_t)bus;
                out->dev = (uint8_t)dev;
                out->fn = (uint8_t)fn;
                return 0;
            }
            if (fn == 0) {
                uint32_t hdr = bsp_pci_read32(pci, bus, dev, 0, 0x0c);
                if (((hdr >> 16) & 0x80u) == 0)
                    break;
            }
        }
    }
    return -1;
}


static int pci_find_tree_rec(const bsp_pci_t *pci, unsigned bus,
        uint16_t vendor, uint16_t device, bsp_pci_loc_t *out,
        unsigned depth, uint32_t *seen) {
    if (depth > 8 || bus >= 16 || (seen[bus >> 5] & (1u << (bus & 31))))
        return -1;
    seen[bus >> 5] |= 1u << (bus & 31);
    for (unsigned dev = 0; dev < 32; dev++) {
        int multifn = 0;
        for (unsigned fn = 0; fn < 8; fn++) {
            uint32_t vd = bsp_pci_read32(pci, bus, dev, fn, 0x00);
            if (vd == 0xffffffffu) {
                if (fn == 0)
                    break;
                continue;
            }
            if ((vd & 0xffffu) == vendor && (vd >> 16) == device) {
                out->bus = (uint8_t)bus;
                out->dev = (uint8_t)dev;
                out->fn = (uint8_t)fn;
                return 0;
            }
            uint32_t hdr = bsp_pci_read32(pci, bus, dev, fn, 0x0c);
            uint32_t htype = (hdr >> 16) & 0xffu;
            if (fn == 0)
                multifn = (htype & 0x80u) != 0;
            if ((htype & 0x7fu) == 1u) {
                uint32_t bn = bsp_pci_read32(pci, bus, dev, fn, 0x18);
                unsigned sec = (bn >> 8) & 0xffu;
                if (sec != 0 && sec != bus) {
                    if (pci_find_tree_rec(pci, sec, vendor, device,
                            out, depth + 1u, seen) == 0)
                        return 0;
                }
            }
            if (fn == 0 && !multifn)
                break;
        }
    }
    return -1;
}

int bsp_pci_find_tree(const bsp_pci_t *pci, uint16_t vendor,
        uint16_t device, bsp_pci_loc_t *out) {
    if (pci == 0 || pci->ecam == 0 || out == 0)
        return -1;
    uint32_t seen[1] = {0};
    return pci_find_tree_rec(pci, 0, vendor, device, out, 0, seen);
}

int bsp_pci_bar_addr(const bsp_pci_t *pci, bsp_pci_loc_t loc, unsigned bar,
        uint64_t *addr) {
    if (pci == 0 || pci->ecam == 0 || addr == 0 || bar >= 6)
        return -1;
    uint32_t lo = bsp_pci_read32(pci, loc.bus, loc.dev, loc.fn,
            0x10u + bar * 4u);
    if (lo == 0 || lo == 0xffffffffu)
        return -1;
    unsigned type = (lo >> 1) & 3u;
    if (type == 0) {
        if ((lo & 1u) != 0)
            return -1;
        *addr = lo & ~0xfu;
        return 0;
    }
    if (type == 2 && bar + 1 < 6) {
        uint32_t hi = bsp_pci_read32(pci, loc.bus, loc.dev, loc.fn,
                0x10u + (bar + 1) * 4u);
        *addr = ((uint64_t)hi << 32) | (lo & ~0xfu);
        return 0;
    }
    return -1;
}

int bsp_pci_enable(const bsp_pci_t *pci, bsp_pci_loc_t loc, int bus_master) {
    if (pci == 0 || pci->ecam == 0)
        return -1;
    uint32_t cmd = bsp_pci_read32(pci, loc.bus, loc.dev, loc.fn, 0x04);
    if (cmd == 0xffffffffu)
        return -1;
    uint32_t want = 0x2u | (bus_master ? 0x4u : 0u);
    cmd |= want;
    bsp_pci_write32(pci, loc.bus, loc.dev, loc.fn, 0x04, cmd);
    return 0;
}
