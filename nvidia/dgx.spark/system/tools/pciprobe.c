#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <ewoksys/klog.h>
#include <ewoksys/syscall.h>
#include <dgx_spark.h>
#include <dgx_diag.h>

/* Read-only PCIe config-space inventory (no MMIO/decode writes). */
static ewokos_addr_t pctl(uint32_t op, ewokos_addr_t arg, ewokos_addr_t size) {
    return syscall3(SYS_PLATFORM_CTL, op, arg, size);
}

static int cfg_read(uint32_t seg, uint8_t bus, uint8_t dev, uint8_t fn,
        uint32_t off, uint8_t width, uint32_t* val) {
    dgx_pci_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.seg = seg; c.bus = bus; c.dev = dev; c.fn = fn;
    c.width = width; c.off = off;
    if (pctl(DGX_PLATFORM_PCI_CFG_READ, (ewokos_addr_t)&c, sizeof(c)) != 0)
        return -1;
    *val = c.val;
    return 0;
}

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    int count = 0;
    for (uint32_t seg = 0; seg < 16; seg++) {
        for (uint8_t bus = 0; bus < 2; bus++) {
            for (uint8_t dev = 0; dev < 32; dev++) {
                for (uint8_t fn = 0; fn < 8; fn++) {
                    uint32_t id = 0;
                    if (cfg_read(seg, bus, dev, fn, 0, 4, &id) != 0)
                        continue;
                    if (id == 0 || id == 0xFFFFFFFFu) {
                        if (fn == 0)
                            break;
                        continue;
                    }
                    uint32_t clas = 0, cmd = 0;
                    cfg_read(seg, bus, dev, fn, 8, 4, &clas);
                    cfg_read(seg, bus, dev, fn, 4, 2, &cmd);
                    dgx_out("pciprobe: %04x:%02x:%02x.%x %04x:%04x class=%02x%02x cmd=%04x\n",
                        seg, bus, dev, fn, id & 0xFFFFu, id >> 16,
                        (clas >> 24) & 0xFFu, (clas >> 16) & 0xFFu, cmd & 0xFFFFu);
                    /* PCI bridges (class 06xxxx) use 0x10.. for windows, not BARs. */
                    if (((clas >> 24) & 0xFFu) != 0x06u) {
                        for (int b = 0; b < 6; b++) {
                            uint32_t bar = 0;
                            if (cfg_read(seg, bus, dev, fn, 0x10 + b * 4, 4, &bar) != 0)
                                break;
                            if (bar == 0 || bar == 0xFFFFFFFFu)
                                continue;
                            if (bar & 1u) {
                                dgx_out("pciprobe:   bar%d io=0x%x\n", b, bar & ~3u);
                            } else if ((bar & 6u) == 4u) {
                                uint32_t hi = 0;
                                cfg_read(seg, bus, dev, fn, 0x10 + (b + 1) * 4, 4, &hi);
                                uint64_t a = ((uint64_t)hi << 32) | (bar & ~0xFu);
                                dgx_out("pciprobe:   bar%d mem64=0x%llx\n", b,
                                        (unsigned long long)a);
                                b++;
                            } else {
                                dgx_out("pciprobe:   bar%d mem32=0x%x\n", b,
                                        bar & ~0xFu);
                            }
                        }
                    }
                    count++;
                }
            }
        }
    }
    dgx_out("pciprobe: %d function(s)\n", count);
    return 0;
}
