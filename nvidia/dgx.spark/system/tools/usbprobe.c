#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>
#include <dgx_diag.h>
#include <dgx_spark.h>

static int probe_one(const char* name, const char* tag, uint64_t pa, uint32_t sz) {
    ewokos_addr_t va = 0x6B000000ULL;
    ewokos_addr_t mapped;
    volatile uint8_t* m;
    uint8_t caplen;
    uint16_t hciver;
    uint32_t hcsp1, hccp1, dboff, rtoff, usbcmd, usbsts, cfg;
    int nports, i;
    mapped = syscall3(SYS_MEM_MAP, va, (ewokos_addr_t)pa, (ewokos_addr_t)sz);
    if (mapped != va) {
        dgx_out("usbprobe: %s %s map pa=0x%llx failed ret=0x%llx\n",
                name, tag, (unsigned long long)pa, (unsigned long long)mapped);
        return -1;
    }
    m = (volatile uint8_t*)(uintptr_t)va;
    caplen = m[0];
    hciver = (uint16_t)(m[2] | ((uint16_t)m[3] << 8));
    hcsp1 = *(volatile uint32_t*)(m + 4);
    hccp1 = *(volatile uint32_t*)(m + 16);
    dboff = *(volatile uint32_t*)(m + 20);
    rtoff = *(volatile uint32_t*)(m + 24);
    usbcmd = 0; usbsts = 0; cfg = 0;
    nports = (int)((hcsp1 >> 24) & 0xffu);
    if (caplen >= 0x20 && caplen < sz) {
        usbcmd = *(volatile uint32_t*)(m + caplen + 0);
        usbsts = *(volatile uint32_t*)(m + caplen + 4);
        cfg = *(volatile uint32_t*)(m + caplen + 0x38);
    }
    dgx_out("usbprobe: %s %s pa=0x%llx cap=%u ver=0x%04x hcs1=0x%08x hcc=0x%08x dboff=0x%x rtoff=0x%x cmd=0x%08x sts=0x%08x cfg=0x%x ports=%d\n",
            name, tag, (unsigned long long)pa, caplen, hciver, hcsp1, hccp1,
            dboff, rtoff, usbcmd, usbsts, cfg, nports);
    if (hciver >= 0x0100 && caplen >= 0x20 && nports > 0 && nports <= 16 &&
            caplen + 0x400 + nports * 0x10 <= sz) {
        for (i = 0; i < nports; i++) {
            uint32_t psc = *(volatile uint32_t*)(m + caplen + 0x400 + i * 0x10);
            dgx_out("usbprobe: %s %s port%d portsc=0x%08x ccs=%u ped=%u\n",
                    name, tag, i + 1, psc, psc & 1u, (psc >> 1) & 1u);
        }
    }
    syscall3(SYS_MEM_UNMAP, va, (ewokos_addr_t)sz, 0);
    return 0;
}

int main(int argc, char** argv) {
    static const char* const hids[] = { "NVDA8000", "NVDA8001" };
    char name[24];
    (void)argc; (void)argv;
    for (unsigned int h = 0; h < sizeof(hids) / sizeof(hids[0]); h++) {
        for (uint32_t idx = 0; ; idx++) {
            dgx_acpi_device_t dev;
            memset(&dev, 0, sizeof(dev));
            strncpy(dev.hid, hids[h], sizeof(dev.hid) - 1);
            dev.index = idx;
            if (syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_ACPI_ENUM,
                        (ewokos_addr_t)&dev, sizeof(dev)) != 0 ||
                    !dev.present)
                break;
            snprintf(name, sizeof(name), "%s:%u", dev.hid, (unsigned)dev.uid);
            if (dev.mem_count > 0)
                probe_one(name, "r0", dev.mem_base[0],
                        (uint32_t)dev.mem_size[0]);
            if (dev.mem_count > 2)
                probe_one(name, "r2", dev.mem_base[2],
                        (uint32_t)dev.mem_size[2]);
        }
    }
    return 0;
}
