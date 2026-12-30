#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sysinfo.h>
#include <qcom8gen3_platform.h>
#include <dgx_spark.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>

/*
 * DGX Spark network probe for the minimal debug ramfs.
 *
 * The kernel's PCIe ECAM scan publishes its findings in sys_info.platform_data
 * (bytes 56..127): every class-02 network function with BDF/ID/subclass/PCIe
 * link status, plus the RTL8127 BAR2 address.  This tool prints the list and
 * reads the RTL8127 MAC/ChipCmd/PHYstatus registers directly over BAR2 when
 * MEM decode is enabled.  Output goes to klog() (kernel console: UART + HDMI
 * framebuffer), so it is visible both when auto-started and from the rescue
 * shell.
 */

static const char* speed_name(uint8_t s) {
    switch (s) {
    case DGX_PCIE_SPEED_2_5: return "2.5GT/s";
    case DGX_PCIE_SPEED_5:   return "5.0GT/s";
    case DGX_PCIE_SPEED_8:   return "8.0GT/s";
    case DGX_PCIE_SPEED_16:  return "16GT/s";
    case DGX_PCIE_SPEED_32:  return "32GT/s";
    default: return "unknown";
    }
}

static const char* nic_name(uint16_t vendor, uint16_t device) {
    if (vendor == 0x10ec && device == 0x8127) return "Realtek RTL8127 10GbE";
    if (vendor == 0x15b3 && device == 0x1021) return "Mellanox ConnectX-7";
    if (vendor == 0x14c3 && device == 0x7925) return "MediaTek MT7925 Wi-Fi 7";
    return "network";
}

static int probe_rtl8127(const dgx_spark_ext_t* ext) {
    if (ext->rtl8127_bar2 == 0) {
        klog("netprobe: rtl8127 not present\n");
        return -1;
    }
    if (!ext->rtl8127_mem_decode) {
        klog("netprobe: rtl8127 bar2=0x%llx MEM decode disabled; skipping MMIO\n",
                (unsigned long long)ext->rtl8127_bar2);
        return -1;
    }
    const ewokos_addr_t va = 0x68000000ULL;
    ewokos_addr_t mapped = syscall3(SYS_MEM_MAP, va,
            (ewokos_addr_t)ext->rtl8127_bar2, 4096);
    if (mapped != va) {
        klog("netprobe: rtl8127 BAR2 map failed (0x%llx)\n",
                (unsigned long long)ext->rtl8127_bar2);
        return -1;
    }
    volatile uint8_t* bar = (volatile uint8_t*)(uintptr_t)va;
    uint8_t mac[6];
    for (int i = 0; i < 6; i++)
        mac[i] = bar[0x00 + i];
    uint8_t chipcmd = bar[0x37];
    uint8_t phy_status = bar[0x6C];
    uint16_t intr = (uint16_t)(bar[0x3E] | ((uint16_t)bar[0x3F] << 8));
    syscall3(SYS_MEM_UNMAP, va, 4096, 0);

    klog("netprobe: rtl8127 bar2=0x%llx mac=%02x:%02x:%02x:%02x:%02x:%02x "
         "chipcmd=0x%02x phy_status=0x%02x intr_status=0x%04x link=%s x%u\n",
            (unsigned long long)ext->rtl8127_bar2,
            mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
            chipcmd, phy_status, intr,
            speed_name(ext->rtl8127_speed), ext->rtl8127_width);
    return 0;
}

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    sys_info_t info;
    if (sys_get_sys_info(&info) != 0) {
        klog("netprobe: sys_get_sys_info failed\n");
        return 1;
    }
    dgx_spark_ext_t ext;
    memcpy(&ext, info.platform_data + DGX_PLATFORM_EXT_OFF, sizeof(ext));
    klog("netprobe: %u network function(s) from kernel PCIe scan\n",
            (unsigned)ext.count);
    for (uint32_t i = 0; i < ext.count && i < DGX_NET_MAX; i++) {
        const dgx_net_nic_t* n = &ext.nic[i];
        uint16_t bdf = n->bdf;
        klog("netprobe: [%u] %04x:%02x:%02x.%u %04x:%04x %s class=02/%02x "
             "link=%s x%u\n",
                (unsigned)i, (unsigned)n->segment,
                (bdf >> 8) & 0xFF, (bdf >> 3) & 0x1F, bdf & 0x7,
                n->vendor, n->device, nic_name(n->vendor, n->device),
                n->subclass,
                speed_name(dgx_link_speed(n->link)),
                dgx_link_width(n->link));
    }
    probe_rtl8127(&ext);
    if (ext.count == 0) {
        klog("netprobe: FAILED (no PCIe network device found)\n");
        return 1;
    }
    klog("netprobe: OK\n");
    return 0;
}
