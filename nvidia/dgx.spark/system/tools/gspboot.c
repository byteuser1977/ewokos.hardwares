#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <ewoksys/klog.h>
#include <ewoksys/syscall.h>
#include <dgx_spark.h>

/* Read-only GB10 FSP/GSP bring-up state probe (Nouveau GH100/GB202 offsets). */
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
    for (uint32_t s = 0; s < 16 && !found; s++)
        for (uint32_t b = 0; b < 2 && !found; b++)
            for (uint32_t d = 0; d < 32 && !found; d++)
                for (uint32_t f = 0; f < 8 && !found; f++) {
                    uint32_t id = 0;
                    if (cfg_read(s, (uint8_t)b, (uint8_t)d, (uint8_t)f, 0, 4, &id) == 0 &&
                            id == 0x2e1210deu) {
                        seg = s; bus = b; dev = d; fn = f; found = 1;
                    }
                }
    if (!found) {
        klog("gspboot: 10de:2e12 not found\n");
        return 1;
    }
    uint32_t bar0 = 0, bar1 = 0;
    cfg_read(seg, bus, dev, fn, 0x10, 4, &bar0);
    cfg_read(seg, bus, dev, fn, 0x14, 4, &bar1);
    uint64_t bar = ((bar0 & 6u) == 4u) ?
        ((uint64_t)(bar0 & ~0xFu) | ((uint64_t)bar1 << 32)) :
        (uint64_t)(bar0 & ~0xFu);
    ewokos_addr_t va = syscall3(SYS_MEM_MAP_NOCACHE,
            (ewokos_addr_t)0x58000000ULL, (ewokos_addr_t)bar, 0x4000000);
    if (va != (ewokos_addr_t)0x58000000ULL) {
        klog("gspboot: BAR0 map failed bar=0x%llx ret=0x%llx\n",
                (unsigned long long)bar, (unsigned long long)va);
        return 1;
    }
    volatile uint32_t* r = (volatile uint32_t*)(uintptr_t)va;
#define RR(off) r[(off) / 4]
    uint32_t boot0 = RR(0x000000);
    uint32_t boot1 = RR(0x000004);
    uint32_t therm_gh = RR(0x0200bc);
    uint32_t therm_gb = RR(0xad00bc);
    uint32_t fsp_msgq_h = RR(0x8f2c80), fsp_msgq_t = RR(0x8f2c84);
    uint32_t fsp_q_h = RR(0x8f2c00), fsp_q_t = RR(0x8f2c04);
    uint32_t fsp_hwcfg2 = RR(0x8f2000 + 0x0f4);
    uint32_t fsp_mbox0 = RR(0x8f2000 + 0x040);
    uint32_t fsp_mbox1 = RR(0x8f2000 + 0x044);
    uint32_t gsp_hwcfg2 = RR(0x110000 + 0x0f4);
    uint32_t gsp_mbox0 = RR(0x110000 + 0x040);
    uint32_t gsp_mbox1 = RR(0x110000 + 0x044);
    klog("gspboot: 10de:2e12 %x:%02x:%02x.%x bar=0x%llx boot0=0x%08x boot1=0x%08x\n",
            seg, bus, dev, fn, (unsigned long long)bar, boot0, boot1);
    klog("gspboot: therm fsp_boot gh=0x%08x gb=0x%08x\n", therm_gh, therm_gb);
    klog("gspboot: fsp q=%08x/%08x msgq=%08x/%08x hwcfg2=%08x mb=%08x/%08x\n",
            fsp_q_h, fsp_q_t, fsp_msgq_h, fsp_msgq_t, fsp_hwcfg2, fsp_mbox0, fsp_mbox1);
    klog("gspboot: gsp hwcfg2=%08x mbox=%08x/%08x\n",
            gsp_hwcfg2, gsp_mbox0, gsp_mbox1);
    klog("gspboot: boot42=%08x scratch_plus2=%08x privmask=%08x\n",
            RR(0x000a00), RR(0x0005e0), RR(0x0005e4));
    klog("gspboot: psec ememc=%08x q=%08x/%08x mb=%08x/%08x\n",
            RR(0x840ac0), RR(0x840c00), RR(0x840c04),
            RR(0x840040), RR(0x840044));
    klog("gspboot: OK\n");
    return 0;
}
