/*
 * pcie.c: BCM2711 PCIe root complex bring-up for the VL805 xHCI on Pi 4/CM4.
 *
 * Register sequence follows the Linux pcie-brcmstb driver's BCM2711 path:
 * reset the bridge with PERST asserted, configure the SCB/inbound/outbound
 * windows, release PERST and wait for the link, then program the root
 * port's bridge aperture and assign VL805's BAR0.
 */
#include <arch/bcm283x/pcie.h>
#include <ewoksys/mmio.h>
#include <ewoksys/klog.h>
#include <unistd.h>

/* RC internal registers */
#define RC_PRIV1_VENDOR_REG1        0x0188
#define RC_PRIV1_ID_VAL3            0x043c
#define RC_HARD_DEBUG               0x4204
#define RC_MISC_CTRL                0x4008
#define RC_BAR1_CONFIG_LO           0x402c
#define RC_BAR2_CONFIG_LO           0x4034
#define RC_BAR3_CONFIG_LO           0x403c
#define RC_PCIE_STATUS              0x4068
#define RC_MEM_WIN0_LO              0x400c
#define RC_MEM_WIN0_HI              0x4010
#define RC_MEM_WIN0_BASE_LIMIT      0x4070
#define RC_MEM_WIN0_BASE_HI         0x4080
#define RC_MEM_WIN0_LIMIT_HI        0x4084
#define RC_RGR1_SW_INIT_1           0x9210
#define RC_RGR1_TIMEOUT             (RC_RGR1_SW_INIT_1 - 8)
#define RC_EXT_CFG_INDEX            0x9000
#define RC_EXT_CFG_DATA             0x8000

#define RGR1_INIT_GENERIC           (1u << 1)
#define RGR1_PERST                  (1u << 0)
#define HARD_DEBUG_SERDES_IDDQ      (1u << 27)
#define HARD_DEBUG_L1SS_ENABLE      (1u << 21)
#define HARD_DEBUG_CLKREQ_DEBUG     (1u << 1)

#define MISC_CTRL_RCB_64B           (1u << 7)
#define MISC_CTRL_RCB_MPS           (1u << 10)
#define MISC_CTRL_SCB_ACCESS_EN     (1u << 12)
#define MISC_CTRL_CFG_READ_UR       (1u << 13)
#define MISC_CTRL_MAX_BURST_MASK    (3u << 20)
#define MISC_CTRL_SCB0_SIZE_MASK    (0x1fu << 27)

#define PCIE_STATUS_RC_PORT         (1u << 7)
#define PCIE_STATUS_DL_ACTIVE       (1u << 5)
#define PCIE_STATUS_PHY_LINKUP      (1u << 4)

#define XHCI_CLASS_CODE             0x0c0330u
#define VL805_VENDOR_DEVICE         0x34831106u

static void pcie_dmb(void) {
    __asm__ volatile("dmb sy" ::: "memory");
}

static int ilog2_u64(uint64_t v) {
    int r = -1;
    while(v != 0) {
        v >>= 1;
        r++;
    }
    return r;
}

static uint32_t encode_ibar_size(uint64_t size) {
    if(size == 0) {
        return 0;
    }
    int log2_in = ilog2_u64(size);
    if(log2_in >= 12 && log2_in <= 15) {
        return (uint32_t)(log2_in - 12) + 0x1cu;
    }
    if(log2_in >= 16 && log2_in <= 36) {
        return (uint32_t)(log2_in - 15);
    }
    return 0;
}

bool bcm2711_pcie_link_up(ewokos_addr_t rc) {
    uint32_t st = get32(rc + RC_PCIE_STATUS);
    return (st & PCIE_STATUS_DL_ACTIVE) != 0 &&
            (st & PCIE_STATUS_PHY_LINKUP) != 0;
}

uint32_t bcm2711_pcie_cfg_read32(ewokos_addr_t rc, uint32_t bus,
        uint32_t devfn, uint32_t where) {
    where &= 0xffcu;
    if(bus == 0) {
        /* RC itself lives in the root bus; no other root-bus devices */
        return devfn == 0 ? get32(rc + where) : 0xffffffffu;
    }
    if(!bcm2711_pcie_link_up(rc)) {
        return 0xffffffffu;
    }
    put32(rc + RC_EXT_CFG_INDEX, (bus << 20) | (devfn << 12));
    pcie_dmb();
    return get32(rc + RC_EXT_CFG_DATA + where);
}

void bcm2711_pcie_cfg_write32(ewokos_addr_t rc, uint32_t bus,
        uint32_t devfn, uint32_t where, uint32_t val) {
    where &= 0xffcu;
    if(bus == 0) {
        if(devfn == 0) {
            put32(rc + where, val);
        }
        return;
    }
    if(!bcm2711_pcie_link_up(rc)) {
        return;
    }
    put32(rc + RC_EXT_CFG_INDEX, (bus << 20) | (devfn << 12));
    pcie_dmb();
    put32(rc + RC_EXT_CFG_DATA + where, val);
}

static void cfg_write16(ewokos_addr_t rc, uint32_t bus,
        uint32_t devfn, uint32_t where, uint16_t val) {
    uint32_t aligned = where & ~3u;
    uint32_t shift = (where & 3u) * 8u;
    uint32_t old = bcm2711_pcie_cfg_read32(rc, bus, devfn, aligned);
    uint32_t mask = 0xffffu << shift;
    bcm2711_pcie_cfg_write32(rc, bus, devfn, aligned,
            (old & ~mask) | ((uint32_t)val << shift));
}

static void cfg_write8(ewokos_addr_t rc, uint32_t bus,
        uint32_t devfn, uint32_t where, uint8_t val) {
    uint32_t aligned = where & ~3u;
    uint32_t shift = (where & 3u) * 8u;
    uint32_t old = bcm2711_pcie_cfg_read32(rc, bus, devfn, aligned);
    uint32_t mask = 0xffu << shift;
    bcm2711_pcie_cfg_write32(rc, bus, devfn, aligned,
            (old & ~mask) | ((uint32_t)val << shift));
}

/* outbound window registers use MB units split across two 32-bit registers */
static void set_outbound_win0(ewokos_addr_t rc, uint64_t cpu_addr,
        uint64_t pcie_addr, uint64_t size) {
    put32(rc + RC_MEM_WIN0_LO, (uint32_t)pcie_addr);
    put32(rc + RC_MEM_WIN0_HI, (uint32_t)(pcie_addr >> 32));

    uint32_t cpu_mb = (uint32_t)(cpu_addr >> 20);
    uint32_t limit_mb = (uint32_t)((cpu_addr + size - 1) >> 20);

    uint32_t tmp = get32(rc + RC_MEM_WIN0_BASE_LIMIT);
    tmp &= ~0xfff0u;
    tmp |= (cpu_mb << 4) & 0xfff0u;
    tmp &= ~0xfff00000u;
    tmp |= (limit_mb << 20) & 0xfff00000u;
    put32(rc + RC_MEM_WIN0_BASE_LIMIT, tmp);

    /* BASE_BASE_HI/LIMIT_HI carry the MB value shifted by HWEIGHT(0xfff0)=12 */
    tmp = get32(rc + RC_MEM_WIN0_BASE_HI);
    tmp = (tmp & ~0xffu) | ((cpu_mb >> 12) & 0xffu);
    put32(rc + RC_MEM_WIN0_BASE_HI, tmp);

    tmp = get32(rc + RC_MEM_WIN0_LIMIT_HI);
    tmp = (tmp & ~0xffu) | ((limit_mb >> 12) & 0xffu);
    put32(rc + RC_MEM_WIN0_LIMIT_HI, tmp);
}

static void setup_root_port_bridge(ewokos_addr_t rc) {
    /* root port is bus 0 / dev 0 / fn 0 */
    uint32_t cmd = bcm2711_pcie_cfg_read32(rc, 0, 0, 0x04);
    cfg_write16(rc, 0, 0, 0x04, (uint16_t)((cmd & 0xffffu) | 0x0006u));

    cfg_write8(rc, 0, 0, 0x18, 0x00);   /* primary bus */
    cfg_write8(rc, 0, 0, 0x19, 0x01);   /* secondary bus */
    cfg_write8(rc, 0, 0, 0x1a, 0x01);   /* subordinate bus */

    cfg_write8(rc, 0, 0, 0x1c, 0xf0);   /* IO base disabled */
    cfg_write8(rc, 0, 0, 0x1d, 0x00);   /* IO limit disabled */

    /* non-prefetchable memory aperture: 0xf8000000..0xfbffffff */
    cfg_write16(rc, 0, 0, 0x20, 0xf800);
    cfg_write16(rc, 0, 0, 0x22, 0xfbf0);

    /* prefetchable aperture disabled (base > limit) */
    cfg_write16(rc, 0, 0, 0x24, 0xfff0);
    cfg_write16(rc, 0, 0, 0x26, 0x0000);
    bcm2711_pcie_cfg_write32(rc, 0, 0, 0x28, 0);
    bcm2711_pcie_cfg_write32(rc, 0, 0, 0x2c, 0);
}

static int find_xhci(ewokos_addr_t rc) {
    for(uint32_t devfn = 0; devfn < 256; devfn++) {
        uint32_t id = bcm2711_pcie_cfg_read32(rc, 1, devfn, 0x00);
        if(id == 0xffffffffu) {
            continue;
        }
        uint32_t class_rev = bcm2711_pcie_cfg_read32(rc, 1, devfn, 0x08);
        uint32_t class_code = (class_rev >> 8) & 0xffffffu;
        if(class_code != XHCI_CLASS_CODE) {
            continue;
        }
        if(id != VL805_VENDOR_DEVICE) {
            slog("pcie: xhci id=%08x at devfn=%02x (not VL805)\n",
                    id, (unsigned)devfn);
        }

        /* probe BAR0 size and assign it inside the outbound window */
        uint32_t bar = bcm2711_pcie_cfg_read32(rc, 1, devfn, 0x10);
        bcm2711_pcie_cfg_write32(rc, 1, devfn, 0x10, 0xffffffffu);
        uint32_t mask = bcm2711_pcie_cfg_read32(rc, 1, devfn, 0x10);
        bcm2711_pcie_cfg_write32(rc, 1, devfn, 0x10, bar);
        if((mask & 0x6u) == 0x4u) {
            /* 64-bit BAR: upper half at 0x14, keep it below 4GB */
            bcm2711_pcie_cfg_write32(rc, 1, devfn, 0x14, 0);
        }
        uint32_t bar_size = (~(mask & ~0xfu)) + 1u;
        if(bar_size < 0x1000u || bar_size > (uint32_t)BCM2711_PCIE_WIN0_SIZE) {
            slog("pcie: unexpected bar0 mask=%08x size=%08x\n",
                    mask, bar_size);
            continue;
        }
        bcm2711_pcie_cfg_write32(rc, 1, devfn, 0x10,
                BCM2711_PCIE_XHCI_BAR_PCI);
        if((mask & 0x6u) == 0x4u) {
            bcm2711_pcie_cfg_write32(rc, 1, devfn, 0x14, 0);
        }

        uint32_t cmd = bcm2711_pcie_cfg_read32(rc, 1, devfn, 0x04);
        cfg_write16(rc, 1, devfn, 0x04, (uint16_t)((cmd & 0xffffu) | 0x0006u));
        usleep(10000);
        slog("pcie: xhci id=%08x bus=1 devfn=%02x bar0=%08x size=%u\n",
                id, (unsigned)devfn, BCM2711_PCIE_XHCI_BAR_PCI, bar_size);
        return 0;
    }
    return -1;
}

int bcm2711_pcie_init(ewokos_addr_t rc, uint64_t inbound_size) {
    uint32_t tmp;

    if(inbound_size == 0 || (inbound_size & (inbound_size - 1u)) != 0) {
        slog("pcie: invalid inbound size %llx\n",
                (unsigned long long)inbound_size);
        return -1;
    }

    /* assert bridge reset and PERST# */
    tmp = get32(rc + RC_RGR1_SW_INIT_1);
    tmp |= RGR1_INIT_GENERIC | RGR1_PERST;
    put32(rc + RC_RGR1_SW_INIT_1, tmp);
    usleep(200);

    /* release bridge reset, clear SerDes IDDQ */
    tmp = get32(rc + RC_RGR1_SW_INIT_1);
    tmp &= ~RGR1_INIT_GENERIC;
    put32(rc + RC_RGR1_SW_INIT_1, tmp);

    tmp = get32(rc + RC_HARD_DEBUG);
    tmp &= ~HARD_DEBUG_SERDES_IDDQ;
    put32(rc + RC_HARD_DEBUG, tmp);
    usleep(200);

    /* SCB burst / RCB / access enables (BCM2711 burst = 128B) */
    tmp = get32(rc + RC_MISC_CTRL);
    tmp &= ~MISC_CTRL_MAX_BURST_MASK;
    tmp |= MISC_CTRL_SCB_ACCESS_EN | MISC_CTRL_CFG_READ_UR |
            MISC_CTRL_RCB_MPS | MISC_CTRL_RCB_64B;
    put32(rc + RC_MISC_CTRL, tmp);

    /* inbound windows: BAR1 off, BAR2 main DMA viewport, BAR3 off */
    put32(rc + RC_BAR1_CONFIG_LO, 0);
    put32(rc + RC_BAR1_CONFIG_LO + 4, 0);
    uint32_t ibar = encode_ibar_size(inbound_size);
    put32(rc + RC_BAR2_CONFIG_LO, ibar & 0x1fu);
    put32(rc + RC_BAR2_CONFIG_LO + 4, 0);
    put32(rc + RC_BAR3_CONFIG_LO, 0);
    put32(rc + RC_BAR3_CONFIG_LO + 4, 0);

    if((get32(rc + RC_PCIE_STATUS) & PCIE_STATUS_RC_PORT) == 0) {
        slog("pcie: controller misconfigured as endpoint\n");
        return -1;
    }

    int log2_in = ilog2_u64(inbound_size);
    if(log2_in < 15 || log2_in > 36) {
        slog("pcie: unsupported inbound size %llx\n",
                (unsigned long long)inbound_size);
        return -1;
    }
    tmp = get32(rc + RC_MISC_CTRL);
    tmp &= ~MISC_CTRL_SCB0_SIZE_MASK;
    tmp |= ((uint32_t)(log2_in - 15) << 27) & MISC_CTRL_SCB0_SIZE_MASK;
    put32(rc + RC_MISC_CTRL, tmp);

    /* advertise RC as a PCIe-to-PCIe bridge */
    tmp = get32(rc + RC_PRIV1_ID_VAL3);
    tmp = (tmp & ~0xffffffu) | 0x060400u;
    put32(rc + RC_PRIV1_ID_VAL3, tmp);

    /* outbound window 0: CPU 0x6_00000000 -> PCIe 0xf8000000 (64MB) */
    set_outbound_win0(rc, BCM2711_PCIE_WIN0_CPU,
            BCM2711_PCIE_WIN0_PCI, BCM2711_PCIE_WIN0_SIZE);

    /* PCIe->SCB endian mode for inbound window: little endian */
    tmp = get32(rc + RC_PRIV1_VENDOR_REG1);
    tmp &= ~0xcu;
    put32(rc + RC_PRIV1_VENDOR_REG1, tmp);

    /* release PERST# and wait for link-up */
    tmp = get32(rc + RC_RGR1_SW_INIT_1);
    tmp &= ~RGR1_PERST;
    put32(rc + RC_RGR1_SW_INIT_1, tmp);
    usleep(100000);

    int up = 0;
    for(int i = 0; i < 20; i++) {
        if(bcm2711_pcie_link_up(rc)) {
            up = 1;
            break;
        }
        usleep(5000);
    }
    if(!up) {
        slog("pcie: link down\n");
        return -1;
    }

    /* default clkreq mode: enable L1SS and extend the internal bus timeout */
    tmp = get32(rc + RC_HARD_DEBUG);
    tmp &= ~HARD_DEBUG_CLKREQ_DEBUG;
    tmp &= ~HARD_DEBUG_L1SS_ENABLE;
    tmp |= HARD_DEBUG_L1SS_ENABLE;
    put32(rc + RC_HARD_DEBUG, tmp);
    put32(rc + RC_RGR1_TIMEOUT, 216u * 4000000u);

    setup_root_port_bridge(rc);

    if(find_xhci(rc) != 0) {
        slog("pcie: no xhci endpoint behind bridge\n");
        return -1;
    }
    return 0;
}
