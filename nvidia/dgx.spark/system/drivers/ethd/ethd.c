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
static uint64_t g_txdesc_pa, g_rxdesc_pa;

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
        logmsg("ethd: aspm cfg write failed\n");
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
    w32(TxDescStartAddrHigh, (uint32_t)(g_txdesc_pa >> 32));
    w32(TxDescStartAddrLow, (uint32_t)(g_txdesc_pa & 0xffffffffu));
    w32(RxDescAddrHigh, (uint32_t)(g_rxdesc_pa >> 32));
    w32(RxDescAddrLow, (uint32_t)(g_rxdesc_pa & 0xffffffffu));
    rtl_lock_config_regs();
    rtl_pci_commit();
    w8(ChipCmd, CmdTxEnb | CmdRxEnb);
    w32(RxConfig, (8u << 27) | (7u << 8) | (1u << 11));
    w32(TxConfig, (7u << 8) | (3u << 24));
    w32(0x0008, 0xffffffffu); /* MAR0 */
    w32(0x000c, 0xffffffffu); /* MAR1 */
    w32(RxConfig, (8u << 27) | (7u << 8) | (1u << 11) | 0x0e);
    w32(0x38, 0); /* IntrMask_8125 */
}


/* ---- EwokOS /dev/eth0 vdevice (RTL8127A) ---- */
#include <pthread.h>
#include <ewoksys/vdevice.h>
#include <ewoksys/vfsc.h>
#include <ewoksys/kernel_tic.h>
#include <ewoksys/netdev.h>
#include <ewoksys/dma.h>

#define NUM_TX_DESC 64
#define NUM_RX_DESC 64
#define RX_BUF_SIZE 0x4000u
#define TX_BUF_SIZE 2048u
#define RXQ_SLOTS 64

struct tx_desc {
    uint32_t opts1;
    uint32_t opts2;
    uint64_t addr;
} __attribute__((packed));

struct rx_desc {
    uint32_t opts1;
    uint32_t opts2;
    uint64_t addr;
} __attribute__((packed));

#define DESC_OWN (1u << 31)
#define DESC_EOR (1u << 30)
#define DESC_FIRSTFRAG (1u << 29)
#define DESC_LASTFRAG (1u << 28)
#define RX_RES (1u << 21)

static volatile struct tx_desc* tx_ring;
static volatile struct rx_desc* rx_ring;
static uint64_t tx_ring_pa, rx_ring_pa;
static uint8_t* tx_buf[NUM_TX_DESC];
static uint64_t tx_buf_pa[NUM_TX_DESC];
static uint8_t* rx_buf[NUM_RX_DESC];
static uint64_t rx_buf_pa[NUM_RX_DESC];
static uint32_t tx_put, tx_clean, rx_cur;
static pthread_mutex_t tx_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t rx_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t eth_mac[6];
static volatile int eth_link_up;
static volatile int eth_link_gen;
static volatile int eth_ready;
static vdevice_t* eth_wdev;

struct rx_slot {
    uint32_t len;
    uint8_t data[1600];
};
static struct rx_slot rxq[RXQ_SLOTS];
static int rxq_head, rxq_count;

static void* dma_buf(uint32_t size, uint64_t* pa) {
    ewokos_addr_t va = dma_alloc(size);
    if (va == 0)
        return NULL;
    *pa = (uint64_t)dma_phy_addr(va);
    memset((void*)(uintptr_t)va, 0, size);
    return (void*)(uintptr_t)va;
}

static void rxq_push(const uint8_t* frame, uint32_t len) {
    int idx;
    if (len > sizeof(rxq[0].data))
        return;
    pthread_mutex_lock(&rx_lock);
    if (rxq_count >= RXQ_SLOTS) {
        pthread_mutex_unlock(&rx_lock);
        return;
    }
    idx = (rxq_head + rxq_count) % RXQ_SLOTS;
    memcpy(rxq[idx].data, frame, len);
    rxq[idx].len = len;
    rxq_count++;
    pthread_mutex_unlock(&rx_lock);
}

static int rxq_pop(uint8_t* out, int max) {
    int len = 0;
    pthread_mutex_lock(&rx_lock);
    if (rxq_count > 0) {
        int idx = rxq_head % RXQ_SLOTS;
        len = (int)rxq[idx].len;
        if (len > max)
            len = max;
        memcpy(out, rxq[idx].data, (size_t)len);
        rxq_head++;
        rxq_count--;
    }
    pthread_mutex_unlock(&rx_lock);
    return len > 0 ? len : VFS_ERR_RETRY;
}

static int rxq_pending(void) {
    int n;
    pthread_mutex_lock(&rx_lock);
    n = rxq_count;
    pthread_mutex_unlock(&rx_lock);
    return n;
}

static void tx_reap_locked(void) {
    while (tx_clean != tx_put) {
        uint32_t idx = tx_clean % NUM_TX_DESC;
        if (tx_ring[idx].opts1 & DESC_OWN)
            break;
        tx_ring[idx].opts1 = 0;
        tx_ring[idx].opts2 = 0;
        tx_clean++;
    }
}

static int tx_submit(const uint8_t* frame, int len) {
    uint32_t entry, opts1;
    int flen;
    if (len < 14 || len > 1514)
        return -1;
    pthread_mutex_lock(&tx_lock);
    tx_reap_locked();
    if (tx_put - tx_clean >= NUM_TX_DESC - 2) {
        pthread_mutex_unlock(&tx_lock);
        return -1;
    }
    entry = tx_put % NUM_TX_DESC;
    flen = len;
    memcpy(tx_buf[entry], frame, (size_t)len);
    if (flen < 60) {
        memset(tx_buf[entry] + flen, 0, (size_t)(60 - flen));
        flen = 60;
    }
    tx_ring[entry].addr = tx_buf_pa[entry];
    tx_ring[entry].opts2 = 0;
    opts1 = DESC_OWN | DESC_FIRSTFRAG | DESC_LASTFRAG | (uint32_t)flen;
    if (entry == NUM_TX_DESC - 1)
        opts1 |= DESC_EOR;
    __sync_synchronize();
    tx_ring[entry].opts1 = opts1;
    __sync_synchronize();
    tx_put++;
    w16(0x90, 1); /* TxPoll_8125 */
    pthread_mutex_unlock(&tx_lock);
    return 0;
}

static void rx_rearm(uint32_t idx) {
    rx_ring[idx].opts2 = 0;
    __sync_synchronize();
    rx_ring[idx].opts1 = DESC_OWN | RX_BUF_SIZE |
            (idx == NUM_RX_DESC - 1 ? DESC_EOR : 0);
}

static void rx_poll(void) {
    int budget;
    for (budget = 0; budget < NUM_RX_DESC; budget++) {
        uint32_t idx = rx_cur % NUM_RX_DESC;
        uint32_t status = rx_ring[idx].opts1;
        uint32_t len;
        if (status & DESC_OWN)
            break;
        __sync_synchronize();
        len = status & 0x3fffu;
        if (!(status & RX_RES) && len > 18 && len <= 1518) {
            uint32_t flen = len - 4; /* strip FCS */
            if (flen >= 14 && flen <= 1514)
                rxq_push(rx_buf[idx], flen);
        }
        rx_rearm(idx);
        rx_cur++;
    }
}

static int hw_rings_init(void) {
    int i;
    tx_ring = (volatile struct tx_desc*)dma_buf(
            NUM_TX_DESC * sizeof(struct tx_desc), &tx_ring_pa);
    rx_ring = (volatile struct rx_desc*)dma_buf(
            NUM_RX_DESC * sizeof(struct rx_desc), &rx_ring_pa);
    if (tx_ring == NULL || rx_ring == NULL) {
        logmsg("ethd: desc alloc failed\n");
        return -1;
    }
    for (i = 0; i < NUM_TX_DESC; i++) {
        tx_buf[i] = (uint8_t*)dma_buf(TX_BUF_SIZE, &tx_buf_pa[i]);
        if (tx_buf[i] == NULL) {
            logmsg("ethd: tx buf alloc failed\n");
            return -1;
        }
    }
    for (i = 0; i < NUM_RX_DESC; i++) {
        rx_buf[i] = (uint8_t*)dma_buf(RX_BUF_SIZE, &rx_buf_pa[i]);
        if (rx_buf[i] == NULL) {
            logmsg("ethd: rx buf alloc failed\n");
            return -1;
        }
        rx_ring[i].addr = rx_buf_pa[i];
        rx_ring[i].opts2 = 0;
        rx_ring[i].opts1 = 0;
    }
    for (i = 0; i < NUM_RX_DESC; i++)
        rx_rearm((uint32_t)i);
    g_txdesc_pa = tx_ring_pa;
    g_rxdesc_pa = rx_ring_pa;
    tx_put = tx_clean = rx_cur = 0;
    return 0;
}

static void* eth_worker(void* p) {
    int tick = 0;
    (void)p;
    while (1) {
        int had_rx = rxq_pending();
        rx_poll();
        pthread_mutex_lock(&tx_lock);
        tx_reap_locked();
        pthread_mutex_unlock(&tx_lock);

        if (++tick >= 20) {
            int up;
            tick = 0;
            up = (r8(PHYstatus) & 0x02) ? 1 : 0;
            if (up && !eth_link_up) {
                eth_link_up = 1;
                eth_link_gen++;
                logmsg("ethd: link up gen=%d phy_status=0x%02x\n",
                        eth_link_gen, r8(PHYstatus));
            } else if (!up && eth_link_up) {
                eth_link_up = 0;
                logmsg("ethd: link down\n");
            }
        }
        if (!had_rx && rxq_pending() > 0 && eth_wdev != NULL)
            vfs_wakeup(eth_wdev->mnt_info.node, VFS_EVT_RD);
        usleep(500);
    }
    return NULL;
}

static int net_read(vdevice_t* dev, int fd, int from_pid, fsinfo_t* node,
        void* buf, int size, off_t offset, void* p) {
    (void)dev; (void)fd; (void)from_pid; (void)node; (void)p;
    if (offset == NETDEV_RX_BATCH_OFFSET) {
        uint8_t* out = (uint8_t*)buf;
        int total = 0, frames = 0;
        while (frames < (int)NETDEV_RX_BATCH_FRAMES && total + 2 <= size) {
            uint8_t frame[1600];
            int len = rxq_pop(frame, sizeof(frame));
            if (len <= 0)
                break;
            if (total + 2 + len > size)
                break;
            out[total] = (uint8_t)len;
            out[total + 1] = (uint8_t)(len >> 8);
            memcpy(out + total + 2, frame, (size_t)len);
            total += 2 + len;
            frames++;
        }
        return total > 0 ? total : VFS_ERR_RETRY;
    }
    {
        uint8_t frame[1600];
        int len = rxq_pop(frame, sizeof(frame));
        if (len <= 0)
            return VFS_ERR_RETRY;
        if (len > size)
            len = size;
        memcpy(buf, frame, (size_t)len);
        return len;
    }
}

static int net_write(vdevice_t* dev, int fd, int from_pid, fsinfo_t* node,
        const void* buf, int size, off_t offset, void* p) {
    const uint8_t* in = (const uint8_t*)buf;
    int off = 0;
    (void)dev; (void)fd; (void)from_pid; (void)node; (void)offset; (void)p;
    while (off + 2 <= size) {
        int flen = in[off] | (in[off + 1] << 8);
        if (flen <= 0 || flen > 1514 || off + 2 + flen > size)
            break;
        if (tx_submit(in + off + 2, flen) != 0)
            break;
        off += 2 + flen;
    }
    return off > 0 ? off : VFS_ERR_RETRY;
}

static int net_dcntl(vdevice_t* dev, int from_pid, int cmd, proto_t* in,
        proto_t* ret, void* p) {
    (void)dev; (void)from_pid; (void)in; (void)p;
    switch (cmd) {
    case 0:
        PF->add(ret, eth_mac, 6);
        break;
    case 1:
        PF->addi(ret, rxq_pending());
        break;
    case NETDEV_LINK_QUERY:
        PF->addi(ret, eth_link_gen);
        break;
    case NETDEV_RX_BATCH_QUERY:
        PF->addi(ret, NETDEV_RX_BATCH_V1);
        break;
    default:
        break;
    }
    return 0;
}

static uint32_t net_check_poll_events(vdevice_t* dev, int fd, int from_pid,
        fsinfo_t* node, void* p) {
    uint32_t events = 0;
    (void)dev; (void)fd; (void)from_pid; (void)node; (void)p;
    if (rxq_pending() > 0)
        events |= VFS_EVT_RD;
    if (eth_link_up)
        events |= VFS_EVT_WR;
    return events;
}

static int net_mounted(vdevice_t* dev, ewokos_addr_t node, void* p) {
    (void)node; (void)p;
    eth_wdev = dev;
    vfs_wakeup(dev->mnt_info.node, VFS_EVT_WR);
    return 0;
}

int main(int argc, char** argv) {
    const char* mnt = (argc > 1) ? argv[1] : "/dev/eth0";
    sys_info_t info;
    dgx_spark_ext_t ext;
    ewokos_addr_t mapped;
    uint32_t maclo, machi;
    vdevice_t dev;
    pthread_t tid;

    if (sys_get_sys_info(&info) != 0) {
        logmsg("ethd: sys_get_sys_info failed\n");
        return 1;
    }
    memcpy(&ext, info.platform_data + DGX_PLATFORM_EXT_OFF, sizeof(ext));
    if (!ext.rtl8127_bar2) {
        logmsg("ethd: no rtl8127 BAR2\n");
        return 1;
    }
    if (find_rtl8127(&ext) != 0) {
        logmsg("ethd: rtl8127 PCI identity not found\n");
        return 1;
    }
    if (pci_cfg_write(_pci_seg, _pci_bus, _pci_dev, _pci_fn, 0x04, 2, 0x0007) != 0)
        logmsg("ethd: pci cmd write failed\n");
    mapped = syscall3(SYS_MEM_MAP, (ewokos_addr_t)BAR_VA,
            (ewokos_addr_t)ext.rtl8127_bar2, (ewokos_addr_t)BAR_SIZE);
    if (mapped != (ewokos_addr_t)BAR_VA) {
        logmsg("ethd: BAR2 map failed\n");
        return 1;
    }
    mmio = (volatile uint8_t*)(uintptr_t)BAR_VA;

    maclo = r32(MAC0);
    machi = r32(MAC4);
    eth_mac[0] = (uint8_t)(maclo & 0xff);
    eth_mac[1] = (uint8_t)((maclo >> 8) & 0xff);
    eth_mac[2] = (uint8_t)((maclo >> 16) & 0xff);
    eth_mac[3] = (uint8_t)((maclo >> 24) & 0xff);
    eth_mac[4] = (uint8_t)(machi & 0xff);
    eth_mac[5] = (uint8_t)((machi >> 8) & 0xff);
    logmsg("ethd: rtl8127 txcfg=0x%08x mac=%02x:%02x:%02x:%02x:%02x:%02x\n",
            r32(TxConfig), eth_mac[0], eth_mac[1], eth_mac[2],
            eth_mac[3], eth_mac[4], eth_mac[5]);

    if (load_firmware() < 0) {
        logmsg("ethd: firmware load failed\n");
        return 1;
    }
    if (hw_rings_init() != 0)
        return 1;

    rtl8127a_hw_phy_config();
    rtl_hw_reset();
    rtl8127a_hw_start();
    phy_write(0x1f, 0);
    phy_write(0, 0x1200);
    eth_ready = 1;
    logmsg("ethd: init ok cmd=0x%02x txcfg=0x%08x rxcfg=0x%08x phy=0x%02x\n",
            r8(ChipCmd), r32(TxConfig), r32(RxConfig), r8(PHYstatus));

    if (pthread_create(&tid, NULL, eth_worker, NULL) != 0) {
        logmsg("ethd: worker create failed\n");
        return 1;
    }
    pthread_detach(tid);

    memset(&dev, 0, sizeof(dev));
    strcpy(dev.desc, "eth");
    dev.mounted = net_mounted;
    dev.read = net_read;
    dev.write = net_write;
    dev.dev_cntl = net_dcntl;
    dev.check_poll_events = net_check_poll_events;
    device_run(&dev, mnt, FS_TYPE_CHAR, 0666, false);
    return 0;
}
