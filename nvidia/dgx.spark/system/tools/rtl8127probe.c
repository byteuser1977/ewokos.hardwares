/*
 * RTL8127A (DGX Spark wired 10GbE) bring-up probe.
 *
 * Follows the upstream Linux r8169 RTL8127A path: load rtl8127a-1.fw
 * PHY/MAC-MCU firmware action code, run the RTL8127A PHY register table,
 * MAC reset + rtl8127a hw_start config, then wait for PHY auto-negotiation
 * link-up.  Output goes to klog for the SPARK.LOG boot log.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <sysinfo.h>
#include <qcom8gen3_platform.h>
#include <dgx_spark.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>
#include <sys/stat.h>

#define BIT(x) (1u << (x))

#define RTL_FW_PATH "/lib/firmware/rtl_nic/rtl8127a-1.fw"
#define BAR_VA 0x6A000000ULL
#define BAR_SIZE 0x40000u

static uint32_t _pci_seg;
static uint8_t _pci_bus, _pci_dev, _pci_fn;

static int find_rtl8127(const dgx_spark_ext_t* ext) {
    for (uint32_t i = 0; i < ext->count && i < DGX_NET_MAX; i++) {
        const dgx_net_nic_t* n = &ext->nic[i];
        if (n->vendor != 0x10ec || n->device != 0x8127)
            continue;
        _pci_seg = n->segment;
        _pci_bus = (uint8_t)(n->bdf >> 8);
        _pci_dev = (uint8_t)((n->bdf >> 3) & 0x1fu);
        _pci_fn = (uint8_t)(n->bdf & 7u);
        return 0;
    }
    return -1;
}

static volatile uint8_t* mmio;
static uint32_t ocp_base = 0xa400;

static inline uint32_t r32(uint32_t off) { return *(volatile uint32_t*)(mmio + off); }
static inline uint16_t r16(uint32_t off) { return *(volatile uint16_t*)(mmio + off); }
static inline uint8_t r8(uint32_t off) { return *(volatile uint8_t*)(mmio + off); }
static inline void w32(uint32_t off, uint32_t v) { *(volatile uint32_t*)(mmio + off) = v; }
static inline void w16(uint32_t off, uint16_t v) { *(volatile uint16_t*)(mmio + off) = v; }
static inline void w8(uint32_t off, uint8_t v) { *(volatile uint8_t*)(mmio + off) = v; }

/* register offsets (r8169) */
#define MAC0 0x0000
#define MAC4 0x0004
#define TxDescStartAddrLow 0x20
#define TxDescStartAddrHigh 0x24
#define ChipCmd 0x37
#define TxConfig 0x40
#define RxConfig 0x44
#define Cfg9346 0x50
#define Config1 0x52
#define Config2 0x53
#define Config3 0x54
#define Config5 0x56
#define PHYstatus 0x6c
#define RxMaxSize 0xda
#define CPlusCmd 0xe0
#define RxDescAddrLow 0xe4
#define RxDescAddrHigh 0xe8
#define MISC 0xf0
#define ERIAR 0x74
#define ERIDR 0x70
#define OCPDR 0xb0
#define GPHY_OCP 0xb8
#define CSIAR 0x68
#define CSIDR 0x64
#define INT_CFG0_8125 0x34
#define INT_CFG1_8125 0x7a
#define RSS_CTRL_8125 0x4500
#define Q_NUM_CTRL_8125 0x4800
#define EEE_TXIDLE_TIMER_8125 0x6048
#define ERIAR_FLAG 0x80000000u
#define ERIAR_MASK_1111 (0xf << 12)
#define GPHY_OCP_FLAG 0x80000000u
#define CmdReset 0x10
#define CmdRxEnb 0x08
#define CmdTxEnb 0x04
#define Cfg9346_Lock 0x00
#define Cfg9346_Unlock 0xc0


static void logmsg(const char* fmt, ...) {
    char buf[256];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    klog("%s", buf);
    (void)write(1, buf, strlen(buf));
}

static ewokos_addr_t pctl(uint32_t op, ewokos_addr_t arg, ewokos_addr_t size) {
    return syscall3(SYS_PLATFORM_CTL, op, arg, size);
}

static int pci_cfg_write(uint32_t seg, uint8_t bus, uint8_t dev, uint8_t fn,
        uint32_t off, uint8_t width, uint32_t val) {
    dgx_pci_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.seg = seg; c.bus = bus; c.dev = dev; c.fn = fn;
    c.width = width; c.off = off; c.val = val;
    return pctl(DGX_PLATFORM_PCI_CFG_WRITE, (ewokos_addr_t)&c, sizeof(c)) == 0 ? 0 : -1;
}

static void mac_ocp_write(uint32_t reg, uint32_t data) {
    if (reg & 0xffff0001u) return;
    w32(OCPDR, 0x80000000u | (reg << 15) | (data & 0xffff));
}

static uint16_t mac_ocp_read(uint32_t reg) {
    if (reg & 0x00010001u) return 0;
    w32(OCPDR, reg << 15);
    return (uint16_t)r32(OCPDR);
}

static void mac_ocp_modify(uint32_t reg, uint16_t mask, uint16_t set) {
    uint16_t d = mac_ocp_read(reg);
    mac_ocp_write(reg, (uint16_t)((d & ~mask) | set));
}

static void gphy_ocp_write(uint32_t reg, uint32_t data) {
    int i;
    if (reg & 0x00010001u) return;
    w32(GPHY_OCP, GPHY_OCP_FLAG | (reg << 15) | data);
    for (i = 0; i < 1000; i++) {
        if (!(r32(GPHY_OCP) & GPHY_OCP_FLAG)) break;
        usleep(10);
    }
}

static int gphy_ocp_read(uint32_t reg) {
    int i;
    if (reg & 0x00010001u) return 0;
    w32(GPHY_OCP, reg << 15);
    for (i = 0; i < 1000; i++) {
        if (r32(GPHY_OCP) & GPHY_OCP_FLAG) return (int)(r32(GPHY_OCP) & 0xffff);
        usleep(10);
    }
    return -1;
}

static void ephy_dummy(void) {}

static void phy_write(int reg, int val) {
    if (reg == 0x1f) {
        ocp_base = val ? ((uint32_t)val << 4) : 0xa400u;
        return;
    }
    if (ocp_base != 0xa400u) reg -= 0x10;
    gphy_ocp_write(ocp_base + (uint32_t)reg * 2, (uint32_t)(val & 0xffff));
}

static int phy_read(int reg) {
    if (reg == 0x1f)
        return ocp_base == 0xa400u ? 0 : (int)(ocp_base >> 4);
    if (ocp_base != 0xa400u) reg -= 0x10;
    return gphy_ocp_read(ocp_base + (uint32_t)reg * 2);
}

static void mac_mcu_write(int reg, int val) {
    if (reg == 0x1f) {
        ocp_base = (uint32_t)val << 4;
        return;
    }
    mac_ocp_write(ocp_base + (uint32_t)reg, (uint32_t)val);
}

static int mac_mcu_read(int reg) {
    return mac_ocp_read(ocp_base + (uint32_t)reg);
}

/* ---- firmware action executor ---- */
static uint8_t fw_mem[16384];
static int fw_loaded;
static uint32_t fw_code_off, fw_code_len;
static char fw_version[40];

static int load_firmware(void) {
    int fd, n, total = 0;
    uint32_t start, len;
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 16; i++) fw_version[i] = 0;
    fd = open(RTL_FW_PATH, O_RDONLY);
    if (fd < 0) return -1;
    while (total < (int)sizeof(fw_mem)) {
        n = (int)read(fd, fw_mem + total, sizeof(fw_mem) - (size_t)total);
        if (n <= 0) break;
        total += n;
    }
    close(fd);
    if (total < 48) return -2;
    memcpy(fw_version, fw_mem + 4, 32);
    fw_version[32] = 0;
    start = (uint32_t)fw_mem[36] | ((uint32_t)fw_mem[37] << 8) |
            ((uint32_t)fw_mem[38] << 16) | ((uint32_t)fw_mem[39] << 24);
    len = (uint32_t)fw_mem[40] | ((uint32_t)fw_mem[41] << 8) |
          ((uint32_t)fw_mem[42] << 16) | ((uint32_t)fw_mem[43] << 24);
    if (start > (uint32_t)total || len > ((uint32_t)total - start) / 4)
        return -3;
    for (int i = 0; i < total; i++) sum += fw_mem[i];
    if (sum != 0) return -4;
    fw_code_off = start;
    fw_code_len = len;
    fw_loaded = 1;
    return total;
}

static void fw_write_firmware(void) {
    typedef void (*fw_w_t)(int, int);
    typedef int (*fw_r_t)(int);
    fw_w_t fw_write = phy_write;
    fw_r_t fw_read = phy_read;
    const uint32_t* code = (const uint32_t*)(fw_mem + fw_code_off);
    uint32_t idx, size = fw_code_len;
    uint32_t predata = 0, count = 0;
    if (!fw_loaded) return;
    for (idx = 0; idx < size; idx++) {
        uint32_t action = code[idx];
        uint32_t data = action & 0xffff;
        uint32_t regno = (action >> 16) & 0xfff;
        uint32_t opcode = action >> 28;
        switch (opcode) {
        case 0x0: predata = (uint32_t)fw_read((int)regno); count++; break;
        case 0x1: predata |= data; break;
        case 0x2: predata &= data; break;
        case 0x3: idx -= (regno + 1); break;
        case 0x4:
            if (data) { fw_write = mac_mcu_write; fw_read = mac_mcu_read; }
            else { fw_write = phy_write; fw_read = phy_read; }
            break;
        case 0x7: count = 0; break;
        case 0x8: fw_write((int)regno, (int)data); break;
        case 0x9: if (count == data) idx++; break;
        case 0xa: if (predata == data) idx += regno; break;
        case 0xb: if (predata != data) idx += regno; break;
        case 0xc: fw_write((int)regno, (int)predata); break;
        case 0xd: idx += regno; break;
        case 0xe: usleep(data * 1000); break;
        default: break;
        }
    }
}

static void apply_firmware(void) {
    if (fw_loaded) fw_write_firmware();
}

/* ---- PHY helpers ---- */
static void phy_modify_paged(uint32_t page, uint32_t reg, uint32_t mask, uint32_t set) {
    int old = phy_read(0x1f);
    int v;
    if ((uint32_t)old != page) phy_write(0x1f, (int)page);
    v = phy_read((int)reg);
    phy_write((int)reg, (int)(((uint32_t)v & ~mask) | set));
    if (old >= 0) phy_write(0x1f, old);
}

static void phy_write_paged(uint32_t page, uint32_t reg, uint32_t val) {
    int old = phy_read(0x1f);
    if ((uint32_t)old != page) phy_write(0x1f, (int)page);
    phy_write((int)reg, (int)val);
    if (old >= 0) phy_write(0x1f, old);
}

static void mdio_mmd_write(int dev, int reg, int val) {
    phy_write(0x0d, dev & 0x1f);
    phy_write(0x0e, reg & 0xffff);
    phy_write(0x0d, 0x4000 | (dev & 0x1f));
    phy_write(0x0e, val & 0xffff);
}

static int mdio_mmd_read(int dev, int reg) {
    phy_write(0x0d, dev & 0x1f);
    phy_write(0x0e, reg & 0xffff);
    phy_write(0x0d, 0x4000 | (dev & 0x1f));
    (void)phy_read(0x0e);
    return phy_read(0x0e);
}

static void g_phy_param(uint32_t parm, uint32_t mask, uint32_t val) {
    int old = phy_read(0x1f);
    int v;
    phy_write(0x1f, 0x0a43);
    phy_write(0x13, (int)parm);
    v = phy_read(0x14);
    phy_write(0x14, (int)(((uint32_t)v & ~mask) | val));
    if (old >= 0) phy_write(0x1f, old);
}

static void rtl8125_phy_param(uint32_t parm, uint32_t mask, uint32_t val) {
    int v;
    mdio_mmd_write(0x1e, 0xb87c, (int)parm);
    v = mdio_mmd_read(0x1e, 0xb87e);
    mdio_mmd_write(0x1e, 0xb87e, (int)(((uint32_t)v & ~mask) | val));
}

static void rtl8168g_enable_gphy_10m(void) {
    phy_modify_paged(0x0a44, 0x11, 0, BIT(11));
}

static void rtl8168g_disable_aldps(void) {
    phy_modify_paged(0x0a43, 0x10, BIT(2), 0);
}

static void rtl8125_legacy_force_mode(void) {
    phy_modify_paged(0x0a5b, 0x12, BIT(15), 0);
}

static void rtl8125_common_config_eee_phy(void) {
    phy_modify_paged(0x0a6d, 0x14, 0x0010, 0x0000);
    phy_modify_paged(0x0a42, 0x14, 0x0080, 0x0000);
    phy_modify_paged(0x0a4a, 0x11, 0x0200, 0x0000);
}

static void rtl8127a_hw_phy_config(void) {
    apply_firmware();
    rtl8168g_enable_gphy_10m();
	apply_firmware();
	rtl8168g_enable_gphy_10m();

	g_phy_param(0x8415, 0xff00, 0x9300);
	g_phy_param(0x81a3, 0xff00, 0x0f00);
	g_phy_param(0x81ae, 0xff00, 0x0f00);
	g_phy_param(0x81b9, 0xff00, 0xb900);
	rtl8125_phy_param(0x83b0, 0x0e00, 0x0000);
	rtl8125_phy_param(0x83C5, 0x0e00, 0x0000);
	rtl8125_phy_param(0x83da, 0x0e00, 0x0000);
	rtl8125_phy_param(0x83ef, 0x0e00, 0x0000);
	phy_modify_paged(0x0bf3, 0x14, 0x01f0, 0x0160);
	phy_modify_paged(0x0bf3, 0x15, 0x001f, 0x0014);
	phy_modify_paged(0x0bf2, 0x14, 0x6000, 0x0000);
	phy_modify_paged(0x0bf2, 0x16, 0xc000, 0x0000);
	phy_modify_paged(0x0bf2, 0x14, 0x1fff, 0x0187);
	phy_modify_paged(0x0bf2, 0x15, 0x003f, 0x0003);

	g_phy_param(0x8173, 0xffff, 0x8620);
	g_phy_param(0x8175, 0xffff, 0x8671);
	g_phy_param(0x817c, 0x0000, 0x2000);
	g_phy_param(0x8187, 0x0000, 0x2000);
	g_phy_param(0x8192, 0x0000, 0x2000);
	g_phy_param(0x819d, 0x0000, 0x2000);
	g_phy_param(0x81a8, 0x2000, 0x0000);
	g_phy_param(0x81b3, 0x2000, 0x0000);
	g_phy_param(0x81be, 0x0000, 0x2000);
	g_phy_param(0x817d, 0xff00, 0xa600);
	g_phy_param(0x8188, 0xff00, 0xa600);
	g_phy_param(0x8193, 0xff00, 0xa600);
	g_phy_param(0x819e, 0xff00, 0xa600);
	g_phy_param(0x81a9, 0xff00, 0x1400);
	g_phy_param(0x81b4, 0xff00, 0x1400);
	g_phy_param(0x81bf, 0xff00, 0xa600);

	phy_modify_paged(0x0aea, 0x15, 0x0028, 0x0000);

	rtl8125_phy_param(0x84f0, 0xffff, 0x201c);
	rtl8125_phy_param(0x84f2, 0xffff, 0x3117);

	phy_write_paged(0x0aec, 0x13, 0x0000);
	phy_write_paged(0x0ae2, 0x10, 0xffff);
	phy_write_paged(0x0aec, 0x17, 0xffff);
	phy_write_paged(0x0aed, 0x11, 0xffff);
	phy_write_paged(0x0aec, 0x14, 0x0000);
	phy_modify_paged(0x0aed, 0x10, 0x0001, 0x0000);
	phy_write_paged(0x0adb, 0x14, 0x0150);
	rtl8125_phy_param(0x8197, 0xff00, 0x5000);
	rtl8125_phy_param(0x8231, 0xff00, 0x5000);
	rtl8125_phy_param(0x82cb, 0xff00, 0x5000);
	rtl8125_phy_param(0x82cd, 0xff00, 0x5700);
	rtl8125_phy_param(0x8233, 0xff00, 0x5700);
	rtl8125_phy_param(0x8199, 0xff00, 0x5700);

	rtl8125_phy_param(0x815a, 0xffff, 0x0150);
	rtl8125_phy_param(0x81f4, 0xffff, 0x0150);
	rtl8125_phy_param(0x828e, 0xffff, 0x0150);
	rtl8125_phy_param(0x81b1, 0xffff, 0x0000);
	rtl8125_phy_param(0x824b, 0xffff, 0x0000);
	rtl8125_phy_param(0x82e5, 0xffff, 0x0000);

	rtl8125_phy_param(0x84f7, 0xff00, 0x2800);
	phy_modify_paged(0x0aec, 0x11, 0x0000, 0x1000);
	rtl8125_phy_param(0x81b3, 0xff00, 0xad00);
	rtl8125_phy_param(0x824d, 0xff00, 0xad00);
	rtl8125_phy_param(0x82e7, 0xff00, 0xad00);
	phy_modify_paged(0x0ae4, 0x17, 0x000f, 0x0001);
	rtl8125_phy_param(0x82ce, 0xf000, 0x4000);

	rtl8125_phy_param(0x84ac, 0xffff, 0x0000);
	rtl8125_phy_param(0x84ae, 0xffff, 0x0000);
	rtl8125_phy_param(0x84b0, 0xffff, 0xf818);
	rtl8125_phy_param(0x84b2, 0xff00, 0x6000);

	rtl8125_phy_param(0x8ffc, 0xffff, 0x6008);
	rtl8125_phy_param(0x8ffe, 0xffff, 0xf450);

	rtl8125_phy_param(0x8015, 0x0000, 0x0200);
	rtl8125_phy_param(0x8016, 0x0800, 0x0000);
	rtl8125_phy_param(0x8fe6, 0xff00, 0x0800);
	rtl8125_phy_param(0x8fe4, 0xffff, 0x2114);

	rtl8125_phy_param(0x8647, 0xffff, 0xa7b1);
	rtl8125_phy_param(0x8649, 0xffff, 0xbbca);
	rtl8125_phy_param(0x864b, 0xff00, 0xdc00);

	rtl8125_phy_param(0x8154, 0xc000, 0x4000);
	rtl8125_phy_param(0x8158, 0xc000, 0x0000);

	rtl8125_phy_param(0x826c, 0xffff, 0xffff);
	rtl8125_phy_param(0x826e, 0xffff, 0xffff);

	rtl8125_phy_param(0x8872, 0xff00, 0x0e00);
	g_phy_param(0x8012, 0x0000, 0x0800);
	g_phy_param(0x8012, 0x0000, 0x4000);
	phy_modify_paged(0x0b57, 0x13, 0x0000, 0x0001);
	g_phy_param(0x834a, 0xff00, 0x0700);
	rtl8125_phy_param(0x8217, 0x3f00, 0x2a00);
	g_phy_param(0x81b1, 0xff00, 0x0b00);
	rtl8125_phy_param(0x8fed, 0xff00, 0x4e00);

	rtl8125_phy_param(0x88ac, 0xff00, 0x2300);
	phy_modify_paged(0x0bf0, 0x16, 0x0000, 0x3800);
	rtl8125_phy_param(0x88de, 0xff00, 0x0000);
	rtl8125_phy_param(0x80b4, 0xffff, 0x5195);

	g_phy_param(0x8370, 0xffff, 0x8671);
	g_phy_param(0x8372, 0xffff, 0x86c8);

	g_phy_param(0x8401, 0xffff, 0x86c8);
	g_phy_param(0x8403, 0xffff, 0x86da);
	g_phy_param(0x8406, 0x1800, 0x1000);
	g_phy_param(0x8408, 0x1800, 0x1000);
	g_phy_param(0x840a, 0x1800, 0x1000);
	g_phy_param(0x840c, 0x1800, 0x1000);
	g_phy_param(0x840e, 0x1800, 0x1000);
	g_phy_param(0x8410, 0x1800, 0x1000);
	g_phy_param(0x8412, 0x1800, 0x1000);
	g_phy_param(0x8414, 0x1800, 0x1000);
	g_phy_param(0x8416, 0x1800, 0x1000);

	g_phy_param(0x82bd, 0xffff, 0x1f40);

	phy_modify_paged(0x0bfb, 0x12, 0x07ff, 0x0328);
	phy_write_paged(0x0bfb, 0x13, 0x3e14);

	g_phy_param(0x81c4, 0xffff, 0x003b);
	g_phy_param(0x81c6, 0xffff, 0x0086);
	g_phy_param(0x81c8, 0xffff, 0x00b7);
	g_phy_param(0x81ca, 0xffff, 0x00db);
	g_phy_param(0x81cc, 0xffff, 0x00fe);
	g_phy_param(0x81ce, 0xffff, 0x00fe);
	g_phy_param(0x81d0, 0xffff, 0x00fe);
	g_phy_param(0x81d2, 0xffff, 0x00fe);
	g_phy_param(0x81d4, 0xffff, 0x00c3);
	g_phy_param(0x81d6, 0xffff, 0x0078);
	g_phy_param(0x81d8, 0xffff, 0x0047);
	g_phy_param(0x81da, 0xffff, 0x0023);

	rtl8125_phy_param(0x88d7, 0xffff, 0x01a0);
	rtl8125_phy_param(0x88d9, 0xffff, 0x01a0);
	rtl8125_phy_param(0x8ffa, 0xffff, 0x002a);

	rtl8125_phy_param(0x8fee, 0xffff, 0xffdf);
	rtl8125_phy_param(0x8ff0, 0xffff, 0xffff);
	rtl8125_phy_param(0x8ff2, 0xffff, 0x0a4a);
	rtl8125_phy_param(0x8ff4, 0xffff, 0xaa5a);
	rtl8125_phy_param(0x8ff6, 0xffff, 0x0a4a);

	rtl8125_phy_param(0x8ff8, 0xffff, 0xaa5a);
	rtl8125_phy_param(0x88d5, 0xff00, 0x0200);

	g_phy_param(0x84bb, 0xff00, 0x0a00);
	g_phy_param(0x84c0, 0xff00, 0x1600);

	phy_modify_paged(0x0a43, 0x10, 0x0000, 0x0003);

	rtl8125_legacy_force_mode();
	rtl8168g_disable_aldps();
	rtl8125_common_config_eee_phy();

    (void)ephy_dummy;
}

/* ---- MAC helpers ---- */
static void rtl_lock_config_regs(void) { w8(Cfg9346, Cfg9346_Lock); }
static void rtl_unlock_config_regs(void) { w8(Cfg9346, Cfg9346_Unlock); }
static void rtl_pci_commit(void) { (void)r8(ChipCmd); }

static void rtl_set_aspm_latency(uint8_t val) {
    if (pci_cfg_write(_pci_seg, _pci_bus, _pci_dev, _pci_fn, 0x70f, 1, val) != 0)
        logmsg("rtlprobe: aspm cfg write failed\n");
}

static void rtl_pcie_state_l2l3_disable(void) {
    w8(Config3, (uint8_t)(r8(Config3) & ~0x02));
}

static void rtl_hw_reset(void) {
    int i;
    w8(ChipCmd, CmdReset);
    for (i = 0; i < 1000; i++) {
        if (!(r8(ChipCmd) & CmdReset)) break;
        usleep(10);
    }
}

static void rtl_disable_rxdvgate(void) {
    w32(MISC, r32(MISC) & ~(1u << 19));
}

static void rtl_8127a_hw_start_common(void) {
    int i;
    rtl_pcie_state_l2l3_disable();
    w16(0x382, 0x221b);
    w32(RSS_CTRL_8125, 0);
    w16(Q_NUM_CTRL_8125, 0);
    mac_ocp_modify(0xd40a, 0x0010, 0x0000);
    w8(Config1, (uint8_t)(r8(Config1) & ~0x10));
    mac_ocp_write(0xc140, 0xffff);
    mac_ocp_write(0xc142, 0xffff);
    mac_ocp_modify(0xd3e2, 0x0fff, 0x03a9);
    mac_ocp_modify(0xd3e4, 0x00ff, 0x0000);
    mac_ocp_modify(0xe860, 0x0000, 0x0080);
    mac_ocp_modify(0xeb58, 0x0001, 0x0000);
    w8(0xD8, (uint8_t)(r8(0xD8) & ~0x02));
    mac_ocp_modify(0xe614, 0x0f00, 0x0f00);
    mac_ocp_modify(0xe63e, 0x0c30, 0x0020);
    mac_ocp_modify(0xc0b4, 0x0000, 0x000c);
    mac_ocp_modify(0xeb6a, 0x00ff, 0x0033);
    mac_ocp_modify(0xeb50, 0x03e0, 0x0040);
    mac_ocp_modify(0xe056, 0x00f0, 0x0030);
    mac_ocp_modify(0xe040, 0x1000, 0x0000);
    mac_ocp_modify(0xea1c, 0x0003, 0x0001);
    mac_ocp_modify(0xea1c, 0x0300, 0x0000);
    mac_ocp_modify(0xe0c0, 0x4f0f, 0x4403);
    mac_ocp_modify(0xe052, 0x0080, 0x0068);
    mac_ocp_modify(0xd430, 0x0fff, 0x047f);
    mac_ocp_modify(0xea1c, 0x0004, 0x0000);
    mac_ocp_modify(0xeb54, 0x0000, 0x0001);
    usleep(1);
    mac_ocp_modify(0xeb54, 0x0001, 0x0000);
    w16(0x1880, (uint16_t)(r16(0x1880) & ~0x0030));
    mac_ocp_write(0xe098, 0xc302);
    for (i = 0; i < 1000; i++) {
        if (!(mac_ocp_read(0xe00e) & BIT(13))) break;
        usleep(10);
    }
    mac_ocp_modify(0xe040, 0, BIT(1) | BIT(0));
    rtl_disable_rxdvgate();
}

static void rtl8127a_hw_start(void) {
    int i;
    rtl_unlock_config_regs();
    /* aspm/clkreq off before ephy access */
    w8(Config5, (uint8_t)(r8(Config5) & ~0x01));
    w8(INT_CFG0_8125, (uint8_t)(r8(INT_CFG0_8125) & ~0x08));
    mac_ocp_modify(0xe092, 0x00ff, 0);
    w16(CPlusCmd, 0);
    w16(EEE_TXIDLE_TIMER_8125, 1500 + 14 + 0x20);

    w8(INT_CFG0_8125, 0x00);
    for (i = 0xa00; i < 0xb00; i += 4) w32((uint32_t)i, 0);
    w16(INT_CFG1_8125, 0x0000);
    mac_ocp_modify(0xea84, 0, BIT(1) | BIT(0));
    rtl_set_aspm_latency(0x27);
    rtl_8127a_hw_start_common();

    mac_ocp_modify(0xc0ac, 0, 0x1f80);
    /* aspm/clkreq back on */
    w8(Config5, (uint8_t)(r8(Config5) | 0x01));
    w8(INT_CFG0_8125, (uint8_t)(r8(INT_CFG0_8125) | 0x08));
    mac_ocp_modify(0xe094, 0xff00, 0);
    mac_ocp_modify(0xe092, 0x00ff, BIT(2));

    w16(RxMaxSize, 0x4000);
    w32(TxDescStartAddrHigh, 0);
    w32(TxDescStartAddrLow, 0);
    w32(RxDescAddrHigh, 0);
    w32(RxDescAddrLow, 0);
    rtl_lock_config_regs();
    rtl_pci_commit();
    w8(ChipCmd, CmdTxEnb | CmdRxEnb);
    w32(RxConfig, (8u << 27) | (7u << 8) | (1u << 11));
    w32(TxConfig, (7u << 8) | (3u << 24));
    w32(0x38, 0); /* IntrMask_8125 */
}

static const char* chip_name(uint32_t txcfg) {
    uint32_t reg = txcfg & 0x7c800000u;
    uint32_t id = txcfg & 0x00700000u;
    (void)id;
    return reg == 0x6c800000u ? "RTL8127A" : "unknown";
}

int main(int argc, char** argv) {
    sys_info_t info;
    dgx_spark_ext_t ext;
    ewokos_addr_t mapped;
    uint32_t txcfg, maclo, machi, cmd;
    char mac[24];
    int r, i, phy_status = 0, bmsr = 0, bmcr = 0, link = 0;
    int do_init = (argc > 1 && strcmp(argv[1], "init") == 0);

    if (sys_get_sys_info(&info) != 0) {
        logmsg("rtlprobe: sys_get_sys_info failed\n");
        return 1;
    }
    memcpy(&ext, info.platform_data + DGX_PLATFORM_EXT_OFF, sizeof(ext));
    if (!ext.rtl8127_bar2) {
        logmsg("rtlprobe: no rtl8127 bar2\n");
        return 1;
    }
    if (find_rtl8127(&ext) != 0) {
        logmsg("rtlprobe: rtl8127 PCI identity not found\n");
        return 1;
    }

    /* enable PCI MEM + BUS MASTER */
    if (pci_cfg_write(_pci_seg, _pci_bus, _pci_dev, _pci_fn, 0x04, 2, 0x0007) != 0)
        logmsg("rtlprobe: pci cmd write failed\n");

    mapped = syscall3(SYS_MEM_MAP, (ewokos_addr_t)BAR_VA,
            (ewokos_addr_t)ext.rtl8127_bar2, (ewokos_addr_t)BAR_SIZE);
    if (mapped != (ewokos_addr_t)BAR_VA) {
        logmsg("rtlprobe: map bar2=0x%llx failed ret=0x%llx\n",
                (unsigned long long)ext.rtl8127_bar2,
                (unsigned long long)mapped);
        return 1;
    }
    mmio = (volatile uint8_t*)(uintptr_t)BAR_VA;

    txcfg = r32(TxConfig);
    maclo = r32(MAC0);
    machi = r32(MAC4);
    cmd = r8(ChipCmd);
    snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x",
            (maclo >> 0) & 0xff, (maclo >> 8) & 0xff,
            (maclo >> 16) & 0xff, (maclo >> 24) & 0xff,
            (machi >> 0) & 0xff, (machi >> 8) & 0xff);
    logmsg("rtlprobe: bar2=0x%llx txcfg=0x%08x chip=%s mac=%s cmd=0x%02x\n",
            (unsigned long long)ext.rtl8127_bar2, txcfg, chip_name(txcfg),
            mac, cmd);

    r = load_firmware();
    logmsg("rtlprobe: fw load=%d len=%d code_off=0x%x code_len=%d ver=%s\n",
            r >= 0 ? 0 : r, r, (unsigned)fw_code_off,
            (int)fw_code_len, fw_version);
    if (r < 0)
        return 1;

    logmsg("rtlprobe: phy id1=0x%04x id2=0x%04x ocp_base=0x%x\n",
            phy_read(2) & 0xffff, phy_read(3) & 0xffff, ocp_base);

    if (!do_init) {
        logmsg("rtlprobe: read-only mode ok (pass init to configure)\n");
        return 0;
    }
    logmsg("rtlprobe: applying phy config+firmware...\n");
    rtl8127a_hw_phy_config();

    logmsg("rtlprobe: mac reset+start...\n");
    rtl_hw_reset();
    rtl8127a_hw_start();
    logmsg("rtlprobe: after start cmd=0x%02x txcfg=0x%08x rxcfg=0x%08x phy_status=0x%02x\n",
            r8(ChipCmd), r32(TxConfig), r32(RxConfig), r8(PHYstatus));

    /* restart auto-negotiation on PHY page 0 */
    phy_write(0x1f, 0);
    bmcr = phy_read(0);
    logmsg("rtlprobe: bmcr=0x%04x bmsr=0x%04x\n", bmcr & 0xffff, phy_read(1) & 0xffff);
    phy_write(0, 0x1200);
    for (i = 0; i < 600; i++) {
        phy_status = r8(PHYstatus);
        bmsr = phy_read(1);
        if ((phy_status & 0x02) && (bmsr & 0x0004)) { link = 1; break; }
        usleep(10000);
    }
    bmcr = phy_read(0);
    logmsg("rtlprobe: link=%d wait=%d phy_status=0x%02x bmsr=0x%04x bmcr=0x%04x aad=0x%x\n",
            link, i, r8(PHYstatus), phy_read(1) & 0xffff,
            phy_read(0) & 0xffff, phy_read(5) & 0xffff);
    logmsg("rtlprobe: %s\n", link ? "LINK UP" : "NO LINK");
    return link ? 0 : 2;
}
