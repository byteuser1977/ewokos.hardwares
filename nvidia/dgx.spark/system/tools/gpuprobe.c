#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <ewoksys/klog.h>
#include <ewoksys/syscall.h>
#include <dgx_spark.h>

/* Read-only NVIDIA GB10 GPU probe: config space + BAR0 MMIO identity. */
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
    uint32_t seg = 0, bus = 0, dev = 0, fn = 0;
    int found = 0;
    for (uint32_t s = 0; s < 16 && !found; s++) {
        for (uint32_t b = 0; b < 2 && !found; b++) {
            for (uint32_t d = 0; d < 32 && !found; d++) {
                for (uint32_t f = 0; f < 8 && !found; f++) {
                    uint32_t id = 0;
                    if (cfg_read(s, (uint8_t)b, (uint8_t)d, (uint8_t)f, 0, 4, &id) != 0)
                        continue;
                    if (id == 0x2e1210deu) {
                        seg = s; bus = b; dev = d; fn = f; found = 1;
                    }
                }
            }
        }
    }
    if (!found) {
        klog("gpuprobe: NVIDIA 10de:2e12 not found\n");
        return 1;
    }
    uint32_t bar0 = 0, bar1 = 0, cmd = 0, clas = 0;
    cfg_read(seg, bus, dev, fn, 0x10, 4, &bar0);
    cfg_read(seg, bus, dev, fn, 0x14, 4, &bar1);
    cfg_read(seg, bus, dev, fn, 0x04, 2, &cmd);
    cfg_read(seg, bus, dev, fn, 0x08, 4, &clas);
    uint64_t bar = 0;
    if ((bar0 & 6u) == 4u)
        bar = (uint64_t)(bar0 & ~0xFu) | ((uint64_t)bar1 << 32);
    else
        bar = (uint64_t)(bar0 & ~0xFu);
    klog("gpuprobe: 10de:2e12 at %x:%02x:%02x.%x class=%06x cmd=%04x bar0=0x%llx\n",
            seg, bus, dev, fn, clas >> 8, cmd & 0xFFFFu,
            (unsigned long long)bar);
    if (bar == 0)
        return 1;
    ewokos_addr_t va = syscall3(SYS_MEM_MAP_NOCACHE,
            (ewokos_addr_t)0x55000000ULL, (ewokos_addr_t)bar, 0x1000000);
    if (va != (ewokos_addr_t)0x55000000ULL) {
        klog("gpuprobe: BAR0 map failed ret=0x%llx\n", (unsigned long long)va);
        return 1;
    }
    volatile uint32_t* regs = (volatile uint32_t*)(uintptr_t)va;
    uint32_t boot0 = regs[0];
    uint32_t boot1 = regs[1];
    uint32_t r100 = regs[0x100 / 4];
    klog("gpuprobe: BAR0[0]=0x%08x [1]=0x%08x [0x100]=0x%08x\n",
            boot0, boot1, r100);
    uint32_t gpcs = regs[0x22430 / 4];
    uint32_t tpcpg = regs[0x22434 / 4];
    uint32_t fbps = regs[0x22438 / 4];
    uint32_t ces = regs[0x22444 / 4];
    uint32_t priv_sec = regs[0x820434 / 4];
    uint32_t wpr_en = regs[0x8205ec / 4];
    klog("gpuprobe: top gpcs=%u tpc/gpc=%u fbps=%u ces=%u priv_sec=0x%08x wpr=0x%08x\n",
            gpcs, tpcpg, fbps, ces, priv_sec, wpr_en);
    klog("gpuprobe: OK\n");
    return 0;
}
