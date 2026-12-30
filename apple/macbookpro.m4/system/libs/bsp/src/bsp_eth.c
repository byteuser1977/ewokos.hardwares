/*
 * Apple M4 Mac mini on-board Ethernet: Broadcom BCM57762 (14e4:1682) behind
 * PCIe port 2 + Apple DART stream 1.
 *
 * Polled driver derived from the Linux tg3 register/init sequences for the
 * 57766 ASIC family (the ID this BCM57762 reports):
 *   - DART t8110 16KB-granule page tables (bsp_dart_hw) give the MAC its
 *     DMA view; every ring/status/buffer page is a 16KB DMA page.
 *   - Single TX ring (512 BDs) + standard RX producer/return rings.
 *   - No interrupts, no TSO/checksum offload, no EEE firmware download.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <bsp/bsp_dart.h>
#include <bsp/bsp_eth.h>
#include <bsp/bsp_pci.h>
#include <apple_m4_platform.h>
#include <ewoksys/dma.h>
#include <ewoksys/klog.h>
#include <ewoksys/kernel_tic.h>
#include <ewoksys/sys.h>
#include <ewoksys/syscall.h>
#include <sysinfo.h>
#include "bsp_eth_virtio.h"

#define PCI_VENDOR_BROADCOM 0x14e4u
#define PCI_DEVICE_BCM57762 0x1682u

#define ECAM_PHYS 0x1cb0000000ULL
#define ECAM_SIZE 0x01000000u
#define ECAM_VA   0x50000000ULL
#define BAR0_VA   0x52000000ULL
#define BAR0_SIZE 0x00010000u
#define DART_PHYS 0x492000000ULL
#define DART_VA   0x51000000ULL
#define DART_SID  1u

/* ---- tg3 register subset (BAR0 offsets) ------------------------------ */
#define MISC_HOST_CTRL        0x00000068
#define DMA_RW_CTRL           0x0000006c
#define PCISTATE              0x00000070
#define MEM_WIN_BASE          0x0000007c
#define MEM_WIN_DATA          0x00000084
#define IRQ_MBOX              0x00000204
#define RX_RET_CONS_MBOX      0x00000284
#define TX_HOST_PROD_MBOX     0x00000304
#define RX_STD_PROD_MBOX      0x0000026cu
#define RX_JMB_PROD_MBOX      0x00000274u
#define MAC_MODE              0x00000400
#define MAC_STATUS            0x00000404
#define MAC_EVENT             0x00000408
#define MAC_LED_CTRL          0x0000040c
#define MAC_ADDR_0_HIGH       0x00000410
#define MAC_ADDR_0_LOW        0x00000414
#define MAC_TX_BACKOFF_SEED   0x00000438
#define MAC_RX_MTU_SIZE       0x0000043c
#define MAC_MI_COM            0x0000044c
#define MAC_MI_STAT           0x00000450
#define MAC_MI_MODE           0x00000454
#define MAC_TX_MODE           0x0000045c
#define MAC_TX_STATUS         0x00000460
#define MAC_TX_LENGTHS        0x00000464
#define MAC_RX_MODE           0x00000468
#define TX_STATUS_LINK_UP     0x00000008u
#define RX_MODE_PROMISC       0x00000100u
#define RX_MODE_VALUE         0x01000002u /* ENABLE | IPV6_CSUM, no RSS */
#define MAC_HASH_REG_0        0x00000470
#define MAC_RCV_RULE_0        0x00000480
#define MAC_RCV_VALUE_0       0x00000484
#define MAC_RCV_RULE_1        0x00000488
#define MAC_RCV_VALUE_1       0x0000048c
#define MAC_RCV_RULE_4        0x000004a0
#define MAC_RCV_RULE_CFG      0x00000500
#define MAC_LOW_WMARK         0x00000504
#define SNDDATAI_MODE         0x00000c00
#define SNDDATAI_STATSCTRL    0x00000c08
#define SNDDATAI_STATSENAB    0x00000c0c
#define SNDDATAC_MODE         0x00001000
#define SNDBDS_MODE           0x00001400
#define SNDBDI_MODE           0x00001800
#define SNDBDC_MODE           0x00001c00
#define RCVLPC_MODE           0x00002000
#define RCVLPC_CONFIG         0x00002010
#define RCVLPC_STATSCTRL      0x00002014
#define RCVLPC_STATS_ENABLE   0x00002018
#define RCVDBDI_JUMBO_BD      0x00002440
#define RCVDBDI_STD_BD        0x00002450
#define RCVDBDI_MODE          0x00002400
#define RCVDCC_MODE           0x00002800
#define RCVBDI_MODE           0x00002c00
#define RCVBDI_STD_THRESH     0x00002c18
#define STD_REPLENISH_LWM     0x00002d00
#define RCVCC_MODE            0x00003000
#define GRC_MODE              0x00006800
#define GRC_MISC_CFG          0x00006804
#define GRC_LOCAL_CTRL        0x00006808
#define GRC_FASTBOOT_PC       0x00006894
#define MEMARB_MODE           0x00004000
#define CPMU_LSPD_10MB_CLK    0x00003604
#define CPMU_PADRNG_CTL       0x00003668
#define TG3_PCIE_TLDLPL_PORT  0x00007c00
#define TG3_PCIE_DL_LO_FTSMAX 0x0000000c
#define HOSTCC_MODE           0x00003c00
#define HOSTCC_MODE_ENABLE    0x00000002u
#define HOSTCC_MODE_NOW       0x00000008u
#define HOSTCC_MODE_VALUE     0x00000702u
#define HOSTCC_RXCOL_TICKS    0x00003c08
#define HOSTCC_TXCOL_TICKS    0x00003c0c
#define HOSTCC_RXMAX_FRAMES   0x00003c10
#define HOSTCC_TXMAX_FRAMES   0x00003c14
#define HOSTCC_RXCOAL_MAXF    0x00003c20
#define HOSTCC_TXCOAL_MAXF    0x00003c24
#define HOSTCC_STATUS_BLK     0x00003c38
#define BUFMGR_MODE           0x00004400
#define BUFMGR_MB_RDMA_LOW    0x00004410
#define BUFMGR_MB_MACRX_LOW   0x00004414
#define BUFMGR_MB_HIGH        0x00004418
#define BUFMGR_DMA_LOW        0x00004434
#define BUFMGR_DMA_HIGH       0x00004438
#define RDMAC_MODE            0x00004800
#define WDMAC_MODE            0x00004c00
#define RDMAC_STATUS          0x00004804
#define WDMAC_STATUS          0x00004c04
#define RDMA_RSRVCTRL         0x00004900

#define SRAM_SEND_RCB         0x100u
#define SRAM_RCV_RET_RCB      0x200u
#define SRAM_FIRMWARE_MBOX    0xb50u
#define SRAM_MAC_ADDR_HIGH_MBOX 0xc14u
#define SRAM_MAC_ADDR_LOW_MBOX  0xc18u

/* Ring geometry (fixed in hardware). */
#define TX_RING_SIZE          512u
#define TX_RING_MASK          (TX_RING_SIZE - 1u)
#define RX_RING_SIZE          512u
#define RX_RING_MASK          (RX_RING_SIZE - 1u)
#define RX_RET_SIZE           1024u
#define RX_RET_MASK           (RX_RET_SIZE - 1u)
#define RX_PENDING_DEFAULT    200u
#define RX_STD_DMA_SZ         1536u
#define RX_QUEUE_SIZE         128u
#define RX_BUF_MAX            2048u
#define TX_FRAME_MAX          1600u

#define IOVA_BASE             0x40000000ULL
#define DART_PAGE             0x4000u

/* Descriptor layouts (little-endian). */
typedef struct {
    volatile uint32_t addr_hi;
    volatile uint32_t addr_lo;
    volatile uint32_t len_flags;
    volatile uint32_t vlan_tag;
} tx_bd_t;

typedef struct {
    volatile uint32_t addr_hi;
    volatile uint32_t addr_lo;
    volatile uint32_t idx_len;
    volatile uint32_t type_flags;
    volatile uint32_t ip_tcp_csum;
    volatile uint32_t err_vlan;
    volatile uint32_t reserved;
    volatile uint32_t opaque;
} rx_bd_t;

typedef struct {
    volatile uint32_t status;
    volatile uint32_t status_tag;
    volatile uint16_t rx_jumbo_consumer;
    volatile uint16_t rx_consumer;
    volatile uint16_t rx_mini_consumer;
    volatile uint16_t reserved;
    struct {
        volatile uint16_t rx_producer;
        volatile uint16_t tx_consumer;
    } idx[16];
} hw_status_t;

static volatile uint32_t *_regs;
static bsp_pci_t _pci;
static bsp_pci_loc_t _loc;
static bsp_dart_hw_t _dart;
static uint64_t _next_iova = IOVA_BASE;

static hw_status_t *_status;
static uint64_t _status_iova;
static tx_bd_t *_tx_ring;
static uint64_t _tx_ring_iova;
static rx_bd_t *_rx_ring;
static uint64_t _rx_ring_iova;
static rx_bd_t *_rx_rcb;
static uint64_t _rx_rcb_iova;

static uint8_t *_tx_buf[TX_RING_SIZE];
static uint64_t _tx_buf_iova[TX_RING_SIZE];
static uint8_t *_rx_buf[RX_RING_SIZE];
static uint64_t _rx_buf_iova[RX_RING_SIZE];

static uint32_t _tx_prod, _tx_cons;
static uint32_t _rx_prod, _rx_sw;
static int _link_up;
static int _speed;
static int _full_duplex;
static uint8_t _phy_addr = 0xff;
static uint16_t _adv_base;
static uint16_t _adv_1000;
static int _present;
static int _probed;
static int _hw_ready;
static int _virtio;
static uint8_t _mac[6];
static uint32_t _mac_mode = 0x00e04800u;

typedef struct {
    uint16_t len;
    uint8_t data[RX_BUF_MAX];
} rx_slot_t;
static rx_slot_t _rxq[RX_QUEUE_SIZE];
static uint32_t _rxq_head, _rxq_count;
static uint32_t _rx_packets, _tx_packets, _rx_dropped;

static inline void barrier(void) {
    __asm__ volatile("dsb sy" ::: "memory");
}

static uint32_t r32(uint32_t off) {
    return _regs[off >> 2];
}
static void w32(uint32_t off, uint32_t val) {
    _regs[off >> 2] = val;
}
static void w32f(uint32_t off, uint32_t val) {
    w32(off, val);
    (void)r32(off);
}

/* Linux tg3 mailbox writers double-write and/or read back depending on
 * chip flags; doing both is idempotent and guarantees the MAC sees the
 * producer/consumer index update. */
static void mbox_w32(uint32_t off, uint32_t val) {
    __asm__ volatile("dmb oshst" ::: "memory");
    w32(off, val);
    w32(off, val);
    (void)r32(off);
    __asm__ volatile("dmb oshld" ::: "memory");
}

static void hostcc_kick(void) {
    w32f(HOSTCC_MODE, HOSTCC_MODE_VALUE | HOSTCC_MODE_NOW);
}

static void sram_write(uint32_t off, uint32_t val) {
    w32f(MEM_WIN_BASE, off);
    w32f(MEM_WIN_DATA, val);
    w32f(MEM_WIN_BASE, 0);
}
static uint32_t sram_read(uint32_t off) {    uint32_t v;
    w32f(MEM_WIN_BASE, off);
    v = r32(MEM_WIN_DATA);
    w32f(MEM_WIN_BASE, 0);
    return v;
}

static bool mac_is_valid(const uint8_t mac[6]) {
    static const uint8_t default_mac[6] = { 0x00, 0x10, 0x18, 0, 0, 0 };
    if (mac[0] & 1u)
        return false;
    if (memcmp(mac, default_mac, 6) == 0)
        return false;
    return (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) != 0;
}

/* Match Linux tg3_get_device_address(): SRAM mailbox first, then MAC regs. */
static bool tg3_hw_read_mac(uint8_t mac[6]) {
    uint32_t hi = sram_read(SRAM_MAC_ADDR_HIGH_MBOX);
    if ((hi >> 16) == 0x484bu) {
        uint32_t lo = sram_read(SRAM_MAC_ADDR_LOW_MBOX);
        mac[0] = (uint8_t)((hi >> 8) & 0xffu);
        mac[1] = (uint8_t)(hi & 0xffu);
        mac[2] = (uint8_t)((lo >> 24) & 0xffu);
        mac[3] = (uint8_t)((lo >> 16) & 0xffu);
        mac[4] = (uint8_t)((lo >> 8) & 0xffu);
        mac[5] = (uint8_t)(lo & 0xffu);
        if (mac_is_valid(mac))
            return true;
    }
    hi = r32(MAC_ADDR_0_HIGH);
    uint32_t lo = r32(MAC_ADDR_0_LOW);
    mac[0] = (uint8_t)((hi >> 8) & 0xffu);
    mac[1] = (uint8_t)(hi & 0xffu);
    mac[2] = (uint8_t)((lo >> 24) & 0xffu);
    mac[3] = (uint8_t)((lo >> 16) & 0xffu);
    mac[4] = (uint8_t)((lo >> 8) & 0xffu);
    mac[5] = (uint8_t)(lo & 0xffu);
    return mac_is_valid(mac);
}

static uint64_t map_device(uint64_t va, uint64_t phys, uint32_t size) {
    ewokos_addr_t r = syscall3(SYS_MEM_MAP, (ewokos_addr_t)va,
            (ewokos_addr_t)phys, (ewokos_addr_t)size);
    return (r == va) ? va : 0;
}

/* ---- MDIO (PHY address discovered by scanning, MAC_MI_* frame) ------- */
static int mdio_read_phy(uint8_t phy, unsigned reg, uint32_t *val) {
    uint32_t frame = ((uint32_t)(phy & 0x1fu) << 21) |
                     ((reg & 0x1fu) << 16) | 0x08000000u | 0x20000000u;
    w32f(MAC_MI_COM, frame);
    uint64_t deadline = kernel_tic_ms(0) + 10;
    while (kernel_tic_ms(0) < deadline) {
        frame = r32(MAC_MI_COM);
        if ((frame & 0x20000000u) == 0) {
            usleep(5);
            frame = r32(MAC_MI_COM);
            *val = frame & 0xffffu;
            return 0;
        }
        usleep(100);
    }
    return -1;
}

static int mdio_write_phy(uint8_t phy, unsigned reg, uint32_t val) {
    uint32_t frame = ((uint32_t)(phy & 0x1fu) << 21) |
                     ((reg & 0x1fu) << 16) |
                     (val & 0xffffu) | 0x04000000u | 0x20000000u;
    w32f(MAC_MI_COM, frame);
    uint64_t deadline = kernel_tic_ms(0) + 10;
    while (kernel_tic_ms(0) < deadline) {
        frame = r32(MAC_MI_COM);
        if ((frame & 0x20000000u) == 0) {
            usleep(5);
            return 0;
        }
        usleep(100);
    }
    return -1;
}

static int mdio_read(unsigned reg, uint32_t *val) {
    if (_phy_addr == 0xff)
        return -1;
    return mdio_read_phy(_phy_addr, reg, val);
}

static int mdio_write(unsigned reg, uint32_t val) {
    if (_phy_addr == 0xff)
        return -1;
    return mdio_write_phy(_phy_addr, reg, val);
}

static int mdio_discover_phy(void) {
    int found = -1;
    uint32_t best_id1 = 0, best_id2 = 0;
    for (uint8_t a = 0; a < 32; a++) {
        uint32_t id1 = 0, id2 = 0;
        if (mdio_read_phy(a, 2, &id1) != 0 ||
                mdio_read_phy(a, 3, &id2) != 0)
            continue;
        if (id1 == 0 || id1 == 0xffffu || id2 == 0xffffu)
            continue;
        uint32_t bmsr = 0;
        (void)mdio_read_phy(a, 1, &bmsr);
        (void)mdio_read_phy(a, 1, &bmsr);
        if (found < 0) {
            found = a;
            best_id1 = id1;
            best_id2 = id2;
        }
        if (bmsr != 0 && bmsr != 0xffffu &&
                ((bmsr & 0x7800u) != 0 || (bmsr & 0x0004u) != 0)) {
            found = a;
            best_id1 = id1;
            best_id2 = id2;
            break;
        }
    }
    if (found < 0) {
        slog("apple-m4 eth: no MDIO PHY found on bus 0..31\n");
        return -1;
    }
    _phy_addr = (uint8_t)found;
    slog("apple-m4 eth: mdio phy addr=%u id=%04x:%04x\n",
            _phy_addr, best_id1, best_id2);
    return 0;
}

/* ---- DMA backing pages mapped into DART ------------------------------ */
static int dart_map_page(uint64_t va, uint64_t phys, uint32_t size) {
    uint64_t iova = _next_iova;
    if (bsp_dart_hw_map(&_dart, iova, phys, size) != 0)
        return -1;
    _next_iova += size;
    return 0;
}

static int alloc_dma_pages(uint32_t size, void **va, uint64_t *iova) {
    ewokos_addr_t v = dma_alloc(size);
    if (v == 0)
        return -1;
    ewokos_addr_t p = dma_phy_addr(v);
    if (p == 0 || (p & (DART_PAGE - 1)) != 0) {
        dma_free(v);
        return -1;
    }
    memset((void *)(uintptr_t)v, 0, size);
    if (dart_map_page((uint64_t)(uintptr_t)v, (uint64_t)p, size) != 0) {
        dma_free(v);
        return -1;
    }
    *va = (void *)(uintptr_t)v;
    *iova = _next_iova - size;
    return 0;
}

/* ---- PHY link setup (MII copper autonegotiation) --------------------- */
static void mac_status_clear(void) {
    w32(MAC_EVENT, 0);
    w32f(MAC_STATUS, 0x00401018u); /* sync/cfg/mi/lnkstate changed */
    usleep(40);
}

static void phy_bmcr_reset(void) {
    mdio_write(0, 0x8000u);
    uint64_t deadline = kernel_tic_ms(0) + 1000;
    while (kernel_tic_ms(0) < deadline) {
        uint32_t bmcr = 0;
        if (mdio_read(0, &bmcr) == 0 && (bmcr & 0x8000u) == 0)
            break;
        usleep(1000);
    }
}

static int phy_auxctl_read(uint32_t sel, uint32_t* val) {
    if (mdio_write(0x18, (sel << 12) | 0x0007u) != 0)
        return -1;
    return mdio_read(0x18, val);
}

static int phy_auxctl_write(uint32_t sel, uint32_t val) {
    if (sel == 0x0007u)
        val |= 0x8000u; /* MISC_WREN */
    return mdio_write(0x18, val | sel);
}

static void phy_enable_wirespeed_automdix(void) {
    uint32_t val = 0;
    if (phy_auxctl_read(0x0007u, &val) != 0)
        return;
    val |= 0x0200u; /* MISC_FORCE_AMDIX */
    val |= 0x0010u; /* MISC_WIRESPD_EN */
    (void)phy_auxctl_write(0x0007u, val);
}

static void phy_probe_abilities(void) {
    uint32_t bmsr = 0, estatus = 0;
    (void)mdio_read(1, &bmsr);
    (void)mdio_read(1, &bmsr);
    uint16_t adv = 0x0001u; /* 802.3 selector */
    if (bmsr & 0x0800u) adv |= 0x0020u; /* 10BASE-T half */
    if (bmsr & 0x1000u) adv |= 0x0040u; /* 10BASE-T full */
    if (bmsr & 0x2000u) adv |= 0x0080u; /* 100BASE-TX half */
    if (bmsr & 0x4000u) adv |= 0x0100u; /* 100BASE-TX full */
    adv |= 0x0400u; /* symmetric pause capability */
    uint16_t c1000 = 0;
    if (mdio_read(0x0f, &estatus) == 0 && (bmsr & 0x0100u)) {
        if (estatus & 0x2000u) c1000 |= 0x0200u; /* 1000BASE-T full */
        if (estatus & 0x1000u) c1000 |= 0x0100u; /* 1000BASE-T half */
    }
    if (!c1000) {
        uint32_t ctrl1000 = 0;
        if (mdio_read(9, &ctrl1000) == 0 && (ctrl1000 & 0x0300u))
            c1000 = (uint16_t)(ctrl1000 & 0x0300u);
    }
    _adv_base = adv;
    _adv_1000 = c1000;
    slog("apple-m4 eth: phy abilities bmsr=%04x estat=%04x adv=%04x c1000=%04x\n",
            bmsr, estatus, adv, c1000);
}

static void phy_apply_advertising(void) {
    if (_adv_base == 0)
        phy_probe_abilities();
    mdio_write(4, _adv_base);
    mdio_write(9, _adv_1000);
    mdio_write(0, 0x1200); /* BMCR: autoneg enable + restart */
}

static void mac_mode_update(void) {
    uint32_t mode = _mac_mode & ~0x0000000eu;
    if (_link_up) {
        if (_speed == 10 || _speed == 100)
            mode |= 0x00000004u; /* PORT_MODE_MII */
        else
            mode |= 0x00000008u; /* PORT_MODE_GMII */
        if (!_full_duplex)
            mode |= 0x00000002u; /* HALF_DUPLEX */
    } else {
        mode |= 0x00000008u;
    }
    w32f(MAC_MODE, mode);
    usleep(40);
}

static int phy_refresh(int start_autoneg) {
    uint32_t bmsr = 0, aux = 0;
    mdio_read(1, &bmsr);
    mdio_read(1, &bmsr);
    int up = (bmsr & 0x0004u) != 0;
    if (!up) {
        if (_link_up || start_autoneg) {
            if (_link_up)
                slog("apple-m4 eth: link down\n");
            _link_up = 0;
            _speed = 0;
            _full_duplex = 1;
            mac_mode_update();
            phy_apply_advertising();
        }
        return 0;
    }
    if (mdio_read(0x19, &aux) != 0) {
        aux = 0;
    }
    switch ((aux >> 8) & 7u) {
    case 1: _speed = 10; _full_duplex = 0; break;
    case 2: _speed = 10; _full_duplex = 1; break;
    case 3: _speed = 100; _full_duplex = 0; break;
    case 5: _speed = 100; _full_duplex = 1; break;
    case 6: _speed = 1000; _full_duplex = 0; break;
    case 7: _speed = 1000; _full_duplex = 1; break;
    default: _speed = 1000; _full_duplex = 1; break;
    }
    if (!_link_up) {
        _link_up = 1;
        mac_mode_update();
        w32f(MAC_EVENT, 0x00001000u);
        usleep(40);
        slog("apple-m4 eth: link up %dMbps %s\n", _speed,
                _full_duplex ? "full" : "half");
    }
    return 1;
}

/* ---- Hardware init --------------------------------------------------- */
static void set_mac_address(const uint8_t mac[6]) {
    uint32_t high = ((uint32_t)mac[0] << 8) | mac[1];
    uint32_t low = ((uint32_t)mac[2] << 24) | ((uint32_t)mac[3] << 16) |
                   ((uint32_t)mac[4] << 8) | mac[5];
    for (int i = 0; i < 4; i++) {
        w32(MAC_ADDR_0_HIGH + (uint32_t)i * 8u, high);
        w32(MAC_ADDR_0_LOW + (uint32_t)i * 8u, low);
    }
    uint32_t seed = (mac[0] + mac[1] + mac[2] + mac[3] + mac[4] + mac[5]) &
                    0x3ffu;
    w32(MAC_TX_BACKOFF_SEED, seed);
}

static int hw_init(void) {
    /* Register access: byte/word swap + indirect + PCISTATE RW + mask int.
     * Preserve the CHIPREV field (bits 31:16) as Linux tg3 does. */
    uint32_t misc_ctrl = bsp_pci_read32(&_pci, _loc.bus, _loc.dev, _loc.fn,
            MISC_HOST_CTRL);
    /* Linux tg3 sets TAGGED_STATUS on 57766 in addition to the base bits. */
    misc_ctrl = (misc_ctrl & 0xffff0000u) | 0x298u;
    bsp_pci_write32(&_pci, _loc.bus, _loc.dev, _loc.fn, MISC_HOST_CTRL,
            misc_ctrl);
    uint32_t chiprev = bsp_pci_read32(&_pci, _loc.bus, _loc.dev, _loc.fn,
            0xfc);
    slog("apple-m4 eth: chiprev=%08x\n", chiprev);

    w32f(MISC_HOST_CTRL, misc_ctrl);
    /* Memory arbiter must be enabled before indirect SRAM window access. */
    w32f(MEMARB_MODE, r32(MEMARB_MODE) | 0x2u);
    if (!mac_is_valid(_mac) && tg3_hw_read_mac(_mac))
        slog("apple-m4 eth: MAC read from pre-reset hardware\n");
    mbox_w32(IRQ_MBOX, 1);
    sram_write(SRAM_FIRMWARE_MBOX, 0x4b657654u);
    if ((chiprev >> 12) == 0x57766u)
        w32f(GRC_FASTBOOT_PC, 0);

    /* Core clock reset (PCIe path sets bit 29 first).  Use write-only
     * accesses here: a readback while the PCIe core is in reset returns
     * all-ones and wedges MMIO access. */
    w32(GRC_MISC_CFG, 1u << 29);
    w32(GRC_MISC_CFG, (1u << 29) | 1u);
    usleep(200);
    (void)bsp_pci_read32(&_pci, _loc.bus, _loc.dev, _loc.fn, 0x04);
    usleep(120);
    /* Restore PCI state. */
    bsp_pci_write32(&_pci, _loc.bus, _loc.dev, _loc.fn, MISC_HOST_CTRL,
            misc_ctrl);
    bsp_pci_write32(&_pci, _loc.bus, _loc.dev, _loc.fn, PCISTATE, 0x60);
    bsp_pci_enable(&_pci, _loc, 1);
    w32f(MEMARB_MODE, r32(MEMARB_MODE) | 0x2u);

    /* Wait for firmware boot completion (timeout tolerated). */
    {
        uint64_t deadline = kernel_tic_ms(0) + 1000;
        while (kernel_tic_ms(0) < deadline) {
            if (sram_read(SRAM_FIRMWARE_MBOX) == ~0x4b657654u)
                break;
            usleep(100);
        }
    }
    if (!mac_is_valid(_mac) && tg3_hw_read_mac(_mac))
        slog("apple-m4 eth: MAC read from hardware after firmware boot\n");

    /* Match Linux rings_reset: clear the internal ring/scratch SRAM
     * window before programming the BD rings. */
    for (uint32_t off = 0x300u; off < 0xb50u; off += 4u)
        sram_write(off, 0);

    w32f(GRC_MODE, 0x04130034u);
    w32f(MAC_MODE, 0);
    usleep(40);
    w32f(MAC_MI_MODE, 0x00008000u); /* 500kHz const */
    usleep(80);

    /* 57766 transmit-hang workarounds. */
    if ((chiprev >> 12) == 0x57766u) {
        w32f(CPMU_PADRNG_CTL, r32(CPMU_PADRNG_CTL) | 0x00040000u);
        uint32_t grc = r32(GRC_MODE);
        /* Access lower 1K DL PCIe block (clear PL_SEL too, keep MCAST). */
        uint32_t win = (grc & ~0xa0400000u) | 0x20000000u;
        w32f(GRC_MODE, win);
        uint32_t v = r32(TG3_PCIE_TLDLPL_PORT + TG3_PCIE_DL_LO_FTSMAX);
        w32f(TG3_PCIE_TLDLPL_PORT + TG3_PCIE_DL_LO_FTSMAX,
                (v & ~0xffu) | 0x2cu);
        w32f(GRC_MODE, grc);
    }
    w32f(CPMU_LSPD_10MB_CLK,
            (r32(CPMU_LSPD_10MB_CLK) & ~0x001f0000u) | 0x00130000u);
    w32f(DMA_RW_CTRL, 0x01f802d0u);

    /* Timer prescalar: 66MHz / (65<<1). */
    w32f(GRC_MISC_CFG, (r32(GRC_MISC_CFG) & ~0xffu) | (65u << 1));

    /* Buffer manager watermarks (57765 family). */
    w32f(BUFMGR_MB_RDMA_LOW, 0x00);
    w32f(BUFMGR_MB_MACRX_LOW, 0x2a);
    w32f(BUFMGR_MB_HIGH, 0xa0);
    w32f(BUFMGR_DMA_LOW, 0x05);
    w32f(BUFMGR_DMA_HIGH, 0x0a);
    w32f(BUFMGR_MODE, 0x00000006u); /* ENABLE | ATTN */
    int ok = 0;
    {
        uint64_t deadline = kernel_tic_ms(0) + 500;
        while (kernel_tic_ms(0) < deadline) {
            if (r32(BUFMGR_MODE) & 0x2u) { ok = 1; break; }
            usleep(100);
        }
    }
    if (!ok) {
        slog("apple-m4 eth: bufmgr enable timeout\n");
        return -1;
    }

    w32(MAC_RCV_RULE_CFG, 0x8);
    w32(RCVLPC_CONFIG, 0x0181);

    /* Receive buffer descriptor rings. */
    w32(RCVDBDI_STD_BD + 0x0, (uint32_t)(_rx_ring_iova >> 32));
    w32(RCVDBDI_STD_BD + 0x4, (uint32_t)_rx_ring_iova);
    w32(RCVDBDI_STD_BD + 0x8,
            (RX_RING_SIZE << 16) | (RX_STD_DMA_SZ << 2));
    w32(RCVDBDI_STD_BD + 0xc, 0x6000u);
    w32(RCVDBDI_JUMBO_BD + 0x8, 0x2u); /* disabled */
    w32(RCVBDI_STD_THRESH, 25u);
    w32(STD_REPLENISH_LWM, 128u);

    /* Disable unused rings, zero mailboxes, set status block. */
    sram_write(SRAM_SEND_RCB + 0x10 + 0x8, 0x2u);
    for (uint32_t i = 1; i < 4; i++)
        sram_write(SRAM_RCV_RET_RCB + i * 0x10 + 0x8, 0x2u);
    mbox_w32(IRQ_MBOX, 1);
    mbox_w32(TX_HOST_PROD_MBOX, 0);
    mbox_w32(RX_RET_CONS_MBOX, 0);
    w32(HOSTCC_STATUS_BLK + 0x0, (uint32_t)(_status_iova >> 32));
    w32(HOSTCC_STATUS_BLK + 0x4, (uint32_t)_status_iova);
    sram_write(SRAM_SEND_RCB + 0x0, (uint32_t)(_tx_ring_iova >> 32));
    sram_write(SRAM_SEND_RCB + 0x4, (uint32_t)_tx_ring_iova);
    sram_write(SRAM_SEND_RCB + 0x8, TX_RING_SIZE << 16);
    sram_write(SRAM_RCV_RET_RCB + 0x0, (uint32_t)(_rx_rcb_iova >> 32));
    sram_write(SRAM_RCV_RET_RCB + 0x4, (uint32_t)_rx_rcb_iova);
    sram_write(SRAM_RCV_RET_RCB + 0x8, RX_RET_SIZE << 16);

    /* MAC address, MTU, backoff timing, receive rules. */
    if (!mac_is_valid(_mac)) {
        slog("apple-m4 eth: no valid MAC from DT or hardware\n");
        return -1;
    }
    set_mac_address(_mac);
    w32(MAC_RX_MTU_SIZE, 1522u);
    w32(MAC_TX_LENGTHS, 0x00002620u);
    w32(MAC_RCV_RULE_0, 0x42000000u);
    w32(MAC_RCV_VALUE_0, 0x7fffffffu);
    w32(MAC_RCV_RULE_1, 0x06000004u);
    w32(MAC_RCV_VALUE_1, 0x7fffffffu);
    for (int i = 4; i < 8; i++) {
        w32(MAC_RCV_RULE_0 + (uint32_t)i * 8u, 0);
        w32(MAC_RCV_VALUE_0 + (uint32_t)i * 8u, 0);
    }
    for (int i = 0; i < 4; i++)
        w32(MAC_HASH_REG_0 + (uint32_t)i * 4u, 0);
    w32(MAC_HASH_REG_0, 0x80000000u);

    /* Statistics blocks. */
    w32(RCVLPC_STATS_ENABLE, r32(RCVLPC_STATS_ENABLE) & ~0x00040000u);
    w32(RCVLPC_STATSCTRL, 1u);
    w32(SNDDATAI_STATSENAB, 0x00ffffffu);
    w32(SNDDATAI_STATSCTRL, 3u);

    /* Host coalescing (polled: use modest default timers). */
    w32f(HOSTCC_MODE, 0);
    for (int i = 0; i < 2000; i++) {
        if (!(r32(HOSTCC_MODE) & 0x2u))
            break;
        usleep(10);
    }
    w32(HOSTCC_RXCOL_TICKS, 0x14u);
    w32(HOSTCC_TXCOL_TICKS, 0x48u);
    w32(HOSTCC_RXMAX_FRAMES, 0x05u);
    w32(HOSTCC_TXMAX_FRAMES, 0x35u);
    w32(HOSTCC_RXCOAL_MAXF, 0x05u);
    w32(HOSTCC_TXCOAL_MAXF, 0x05u);
    w32(HOSTCC_MODE, HOSTCC_MODE_VALUE);

    w32(RCVCC_MODE, 6u);
    w32(RCVLPC_MODE, 2u);

    w32f(MAC_MODE, _mac_mode | 0x00009000u); /* RX/TXSTAT_CLEAR */
    usleep(40);
    /* Keep board GPIO configuration (OE/output bits) as Linux tg3 does. */
    w32f(GRC_LOCAL_CTRL, 0x01009218u); /* Linux active 57766 board GPIO/uart config */
    usleep(100);

    w32f(WDMAC_MODE, 0x200003feu);
    w32(RDMA_RSRVCTRL, r32(RDMA_RSRVCTRL) | 0x00000004u);
    if ((chiprev >> 12) == 0x57766u)
        w32f(RDMAC_MODE, 0x188303feu);
    else
        w32f(RDMAC_MODE, 0x000303feu);
    usleep(40);
    w32(RCVDCC_MODE, 6u);
    w32(SNDDATAC_MODE, 2u);
    w32(SNDBDC_MODE, 6u);
    w32(RCVBDI_MODE, 6u);
    w32(RCVDBDI_MODE, 0x12u);
    w32(SNDDATAI_MODE, 0xau);
    w32(SNDBDI_MODE, 6u);
    w32(SNDBDS_MODE, 6u);

    /* Start packet rings. */
    _rx_prod = 0;
    for (uint32_t i = 0; i < RX_PENDING_DEFAULT; i++) {
        rx_bd_t *d = &_rx_ring[i];
        d->addr_hi = (uint32_t)(_rx_buf_iova[i] >> 32);
        d->addr_lo = (uint32_t)_rx_buf_iova[i];
        d->idx_len = RX_STD_DMA_SZ;
        d->type_flags = 0x4u; /* RXD_FLAG_END */
        d->opaque = 0x10000u | i;
    }
    _rx_prod = RX_PENDING_DEFAULT;
    mbox_w32(RX_STD_PROD_MBOX, _rx_prod & RX_RING_MASK);
    mbox_w32(RX_JMB_PROD_MBOX, 0);

    w32f(MAC_TX_MODE, 0x102u); /* ENABLE | MBUF_LOCKUP_FIX */
    usleep(100);
    w32f(MAC_RX_MODE, RX_MODE_VALUE);
    usleep(10);
    w32(MAC_LED_CTRL, 0x800u);
    w32(MAC_MI_STAT, 1u);
    w32f(MAC_RX_MODE, RX_MODE_VALUE);
    usleep(10);
    w32f(MAC_LOW_WMARK, 1u);

    /* PHY: discover MDIO address, read abilities, start autoneg. */
    if (mdio_discover_phy() != 0)
        return -1;
    _adv_base = 0;
    _adv_1000 = 0;
    mac_status_clear();
    mdio_write(0x18, 0x0002u); /* auxctl PWRCTL shadow = 0 */
    uint32_t dummy = 0;
    (void)mdio_read(0x1a, &dummy);
    (void)mdio_read(0x1a, &dummy);
    mdio_write(0x1b, 0xffffu);
    uint32_t phy_id1 = 0, phy_id2 = 0;
    (void)mdio_read(2, &phy_id1);
    (void)mdio_read(3, &phy_id2);
    _link_up = 0;
    _speed = 0;
    _full_duplex = 1;
    mac_mode_update();
    phy_bmcr_reset();
    phy_enable_wirespeed_automdix();
    phy_apply_advertising();
    uint32_t phy_bmcr = 0, phy_bmsr = 0;
    (void)mdio_read(0, &phy_bmcr);
    (void)mdio_read(1, &phy_bmsr);
    slog("apple-m4 eth: phy id=%04x:%04x bmcr=%04x bmsr=%04x\n",
            phy_id1, phy_id2, phy_bmcr, phy_bmsr);
    phy_refresh(0);
    return 0;
}

/* ---- Polled ring processing ------------------------------------------ */
static void tx_reclaim(void) {
    if (!_hw_ready || _status == 0)
        return;
    uint16_t hw_idx = _status->idx[0].tx_consumer;
    barrier();
    while (_tx_cons != (uint32_t)(hw_idx & TX_RING_MASK))
        _tx_cons = (_tx_cons + 1u) & TX_RING_MASK;
}

static void rx_process(void) {
    if (!_hw_ready || _status == 0)
        return;
    uint16_t hw_idx = _status->idx[0].rx_producer;
    barrier();
    uint32_t budget = RX_RING_SIZE;
    while (_rx_sw != (uint32_t)(hw_idx & RX_RET_MASK) && budget-- > 0) {
        rx_bd_t *desc = &_rx_rcb[_rx_sw];
        uint32_t opaque = desc->opaque;
        uint32_t ring = opaque & 0x00070000u;
        uint32_t idx = opaque & 0x0000ffffu;
        uint32_t flags = desc->type_flags;
        uint32_t errs = desc->err_vlan & 0x01ef0000u;
        uint32_t len = desc->idx_len & 0x0000ffffu;
        barrier();

        if (ring == 0x00010000u && idx < RX_RING_SIZE) {
            if (errs == 0 && (flags & 0x0400u) == 0 && len > 4) {
                uint32_t plen = len - 4u; /* strip FCS */
                if (plen > RX_BUF_MAX)
                    plen = RX_BUF_MAX;
                if (plen > 0 && _rxq_count < RX_QUEUE_SIZE) {
                    uint32_t slot = (_rxq_head + _rxq_count) % RX_QUEUE_SIZE;
                    memcpy(_rxq[slot].data, _rx_buf[idx], plen);
                    _rxq[slot].len = (uint16_t)plen;
                    _rxq_count++;
                    _rx_packets++;
                } else {
                    _rx_dropped++;
                }
            } else {
                _rx_dropped++;
            }
            /* Always recycle the consumed buffer to the next producer slot. */
            uint32_t p = _rx_prod & RX_RING_MASK;
            _rx_buf[p] = _rx_buf[idx];
            _rx_buf_iova[p] = _rx_buf_iova[idx];
            rx_bd_t *pd = &_rx_ring[p];
            pd->addr_hi = (uint32_t)(_rx_buf_iova[p] >> 32);
            pd->addr_lo = (uint32_t)_rx_buf_iova[p];
            pd->idx_len = RX_STD_DMA_SZ;
            pd->type_flags = 0x4u;
            pd->opaque = 0x10000u | p;
            barrier();
            _rx_prod = (_rx_prod + 1u) & RX_RING_MASK;
        } else {
            _rx_dropped++;
        }
        _rx_sw = (_rx_sw + 1u) & RX_RET_MASK;
    }
    if (_status) {
        barrier();
        /* ACK return ring + publish replenished producer index. */
        mbox_w32(RX_RET_CONS_MBOX, _rx_sw);
        mbox_w32(RX_STD_PROD_MBOX, _rx_prod & RX_RING_MASK);
    }
}

static int eth_probe(int wait_link);

/* ---- PHY loopback self-test ------------------------------------------ */
static void phy_shdw_write(uint32_t sel, uint32_t val) {
    (void)mdio_write(0x1c, sel | val | 0x8000u);
}

static void phy_loopback_prepare(void) {
    /* Linux tg3_phy_lpbk_set(): disable APD and auto-MDIX first, otherwise
     * the internal PHY can power down the link while no cable is attached. */
    phy_shdw_write(0x1400u, 0x001fu); /* SCR5: LPED|DLPTLM|SDTL|C125OE|DLLAPD */
    phy_shdw_write(0x2800u, 0x0001u); /* APD: 84ms wake, APD disabled */
    uint32_t misc = 0;
    if (phy_auxctl_read(0x0007u, &misc) == 0) {
        misc &= ~0x0200u; /* MISC_FORCE_AMDIX */
        (void)phy_auxctl_write(0x0007u, misc);
    }
}

static int loopback_one(uint32_t tx_len, uint32_t rx_mode,
        char *msg, uint32_t msg_size) {
    uint32_t rx_mode_save = r32(MAC_RX_MODE);
    uint32_t mtu_save = r32(MAC_RX_MTU_SIZE);
    w32f(MAC_RX_MODE, rx_mode);
    w32f(MAC_RX_MTU_SIZE, tx_len + 4u);
    usleep(1000);

    tx_reclaim();
    __asm__ volatile("dmb oshld" ::: "memory");
    uint16_t rx_start = _status->idx[0].rx_producer & RX_RET_MASK;
    uint32_t slot = _tx_prod & TX_RING_MASK;
    uint8_t *tx = _tx_buf[slot];
    memset(tx, 0, tx_len);
    memcpy(tx, _mac, 6);
    for (uint32_t i = 14; i < tx_len; i++)
        tx[i] = (uint8_t)(i & 0xff);

    tx_bd_t *bd = &_tx_ring[slot];
    bd->addr_hi = (uint32_t)(_tx_buf_iova[slot] >> 32);
    bd->addr_lo = (uint32_t)_tx_buf_iova[slot];
    bd->len_flags = (tx_len << 16) | 0x00000004u; /* TXD_FLAG_END */
    bd->vlan_tag = 0;
    barrier();
    _tx_prod = (_tx_prod + 1u) & TX_RING_MASK;
    mbox_w32(TX_HOST_PROD_MBOX, _tx_prod);
    hostcc_kick();

    uint32_t hw_tx = 0, hw_rx = rx_start;
    for (int i = 0; i < 200; i++) {
        usleep(50);
        hostcc_kick();
        barrier();
        hw_tx = _status->idx[0].tx_consumer & TX_RING_MASK;
        hw_rx = _status->idx[0].rx_producer & RX_RET_MASK;
        if (hw_tx == _tx_prod && hw_rx != rx_start)
            break;
    }

    uint32_t before = _rxq_count;
    uint32_t drop_before = _rx_dropped;
    tx_reclaim();
    rx_process();
    uint32_t after = _rxq_count;

    int rx_ok = (after > before);
    int data_ok = 0;
    uint32_t got_len = 0;
    if (rx_ok) {
        uint32_t qi = (_rxq_head + before) % RX_QUEUE_SIZE;
        got_len = _rxq[qi].len;
        const uint8_t *rd = _rxq[qi].data;
        if (got_len == tx_len && memcmp(rd, _mac, 6) == 0) {
            data_ok = 1;
            for (uint32_t i = 6; i < tx_len; i++) {
                uint8_t want = (i < 14) ? 0u : (uint8_t)(i & 0xffu);
                if (rd[i] != want) {
                    data_ok = 0;
                    break;
                }
            }
        }
        _rxq_count = before; /* remove the test frame from the queue */
    }

    int ok = (hw_tx == _tx_prod) && rx_ok && data_ok &&
             (_rx_dropped == drop_before);
    if (msg && msg_size) {
        uint32_t derr = _dart.regs ? _dart.regs[0x100 / 4] : 0;
        snprintf(msg, msg_size,
                "tx=%u/%u rx=%u->%u txst=%08x wdm=%08x/%08x dart=%08x got=%u/%s",
                hw_tx, _tx_prod, rx_start, hw_rx, r32(MAC_TX_STATUS),
                r32(WDMAC_STATUS), r32(RDMAC_STATUS), derr,
                got_len, data_ok ? "ok" : "bad");
    }
    w32f(MAC_RX_MODE, rx_mode_save);
    w32f(MAC_RX_MTU_SIZE, mtu_save);
    return ok ? 0 : -1;
}

static int loopback_api_frames(int frames, char *msg, uint32_t msg_size) {
    static uint8_t tx[1514];
    static uint8_t rx[2048];
    int ok = 0;
    int bad = -1;
    for (int f = 0; f < frames; f++) {
        memset(tx, 0, sizeof(tx));
        memcpy(tx, _mac, 6);
        for (uint32_t i = 14; i < sizeof(tx); i++)
            tx[i] = (uint8_t)((i + f * 17u) & 0xffu);
        tx[14] = (uint8_t)(0xa0 + f);

        int wr = bsp_eth_write(tx, sizeof(tx));
        if (wr != (int)sizeof(tx)) {
            bad = f;
            break;
        }
        int pending = 0;
        for (int i = 0; i < 200; i++) {
            bsp_eth_poll();
            pending = bsp_eth_pending_rx();
            if (pending > 0)
                break;
            usleep(50);
        }
        if (pending <= 0) {
            bad = f;
            break;
        }
        int rd = bsp_eth_read(rx, sizeof(rx));
        if (rd != (int)sizeof(tx) || memcmp(rx, tx, sizeof(tx)) != 0) {
            bad = f;
            break;
        }
        ok++;
    }
    if (msg && msg_size) {
        snprintf(msg, msg_size, "api_frames=%d/%d tx_prod=%u bad=%d",
                ok, frames, _tx_prod, bad);
    }
    return ok == frames ? 0 : -1;
}

int bsp_eth_loopback_test(char *out, uint32_t size) {
    if (out && size)
        out[0] = 0;
    if (_virtio) {
        if (out && size)
            snprintf(out, size, "loopback unsupported on virtio backend");
        return -1;
    }
    if (!_probed)
        (void)eth_probe(0);
    if (!_hw_ready || _status == 0 || _regs == 0) {
        if (out && size)
            snprintf(out, size, "tg3 not initialized");
        return -1;
    }

    int was_link = _link_up;
    int was_speed = _speed;
    int was_duplex = _full_duplex;
    uint32_t mode_save = r32(MAC_MODE);
    uint32_t rx_save = r32(MAC_RX_MODE);
    uint32_t mtu_save = r32(MAC_RX_MTU_SIZE);
    int rc = -1;

    phy_loopback_prepare();
    (void)mdio_write(0, 0x4140u);
    usleep(40);
    uint32_t lb_mode = (_mac_mode & ~0x0000000eu) | 0x00000008u;
    w32f(MAC_MODE, lb_mode);
    usleep(40);

    uint32_t tx_status = 0;
    int link_up = 0;
    for (int i = 0; i < 100; i++) {
        tx_status = r32(MAC_TX_STATUS);
        if (tx_status & TX_STATUS_LINK_UP) {
            link_up = 1;
            break;
        }
        usleep(1000);
    }
    uint32_t bmsr = 0, bmcr = 0, aux = 0;
    (void)mdio_read(1, &bmsr);
    (void)mdio_read(1, &bmsr);
    (void)mdio_read(0, &bmcr);
    (void)mdio_read(0x19, &aux);

    if (!link_up) {
        if (out && size)
            snprintf(out, size,
                    "PHY loopback link timeout bmcr=%04x bmsr=%04x aux=%04x tx_status=%08x mode=%08x",
                    bmcr, bmsr, aux, tx_status, r32(MAC_MODE));
    } else {
        usleep(2000);
        char m1[512] = {0}, m2[512] = {0};
        int r1 = loopback_one(1514u, RX_MODE_VALUE, m1, sizeof(m1));
        if (r1 == 0) {
            int was_present = _present;
            int was_link = _link_up;
            int was_speed = _speed;
            int was_duplex = _full_duplex;
            _present = 1;
            _link_up = 1;
            _speed = 1000;
            _full_duplex = 1;
            char m3[256] = {0};
            int ra = loopback_api_frames(4, m3, sizeof(m3));
            _present = was_present;
            _link_up = was_link;
            _speed = was_speed;
            _full_duplex = was_duplex;
            rc = ra;
            if (out && size) {
                if (ra == 0)
                    snprintf(out, size, "PASS normal %s %s", m1, m3);
                else
                    snprintf(out, size, "FAIL api{%s} direct{%s}", m3, m1);
            }
        } else {
            int r2 = loopback_one(1514u, RX_MODE_VALUE | RX_MODE_PROMISC,
                    m2, sizeof(m2));
            if (r2 == 0) {
                rc = 0;
                if (out && size)
                    snprintf(out, size, "PASS promisc %s", m2);
            } else if (out && size) {
                snprintf(out, size, "FAIL normal{%s} promisc{%s}", m1, m2);
            }
        }
    }

    w32f(MAC_MODE, mode_save);
    usleep(40);
    phy_bmcr_reset();
    phy_enable_wirespeed_automdix();
    phy_apply_advertising();
    w32f(MAC_RX_MODE, rx_save);
    w32f(MAC_RX_MTU_SIZE, mtu_save);
    _link_up = was_link;
    _speed = was_speed;
    _full_duplex = was_duplex;
    mac_mode_update();
    return rc;
}

/* ---- Public BSP interface -------------------------------------------- */
static int eth_probe(int wait_link) {
    if (_probed)
        return _present ? 0 : -1;
    _probed = 1;

    sys_info_t si;
    int have_si = (sys_get_sys_info(&si) == 0);
    /* QEMU virt test variant publishes the 32MB MMIO window; on the real M4
     * socket mmio.size is the AIC span (~1.8MB). */
    if (have_si && si.mmio.size > 0x01000000u) {
        _virtio = 1;
        _present = (bsp_eth_virtio_init() == 0);
        return _present ? 0 : -1;
    }
    uint8_t eth_bus = 0xff, eth_bus_end = 0xff;
    if (have_si) {
        const apple_m4_platform_data_t *pd =
            (const apple_m4_platform_data_t *)si.platform_data;
        memcpy(_mac, pd->eth_mac, 6);
        eth_bus = pd->eth_pci_bus;
        eth_bus_end = pd->eth_pci_bus_end;
    }
    if (!mac_is_valid(_mac))
        slog("apple-m4 eth: DT MAC invalid, will read hardware MAC\n");

    if (bsp_pci_map_ecam(&_pci, ECAM_PHYS, ECAM_VA, ECAM_SIZE) != 0) {
        slog("apple-m4 eth: ECAM map failed\n");
        return -1;
    }
    int found = -1;
    if (eth_bus <= eth_bus_end && eth_bus_end < 16) {
        slog("apple-m4 eth: PCI bus range from DT %u..%u\n",
                eth_bus, eth_bus_end);
        for (unsigned b = eth_bus; b <= eth_bus_end; b++) {
            if (bsp_pci_find(&_pci, b, PCI_VENDOR_BROADCOM,
                    PCI_DEVICE_BCM57762, &_loc) == 0) {
                found = 0;
                break;
            }
        }
    }
    if (found != 0) {
        slog("apple-m4 eth: BCM57762 not found in DT bus range %u..%u\n",
                eth_bus, eth_bus_end);
        return -1;
    }
    slog("apple-m4 eth: BCM57762 bus=%u dev=%u fn=%u\n",
            _loc.bus, _loc.dev, _loc.fn);
    if (bsp_pci_enable(&_pci, _loc, 1) != 0)
        return -1;
    uint64_t bar0 = 0;
    if (bsp_pci_bar_addr(&_pci, _loc, 0, &bar0) != 0) {
        slog("apple-m4 eth: BAR0 decode failed\n");
        return -1;
    }
    if (map_device(BAR0_VA, bar0, BAR0_SIZE) == 0) {
        slog("apple-m4 eth: BAR0 map failed\n");
        return -1;
    }
    _regs = (volatile uint32_t *)(uintptr_t)BAR0_VA;

    if (bsp_dart_hw_init(&_dart, DART_VA, DART_PHYS, DART_SID) != 0) {
        slog("apple-m4 eth: DART init failed\n");
        return -1;
    }
    if (alloc_dma_pages(DART_PAGE, (void **)&_status, &_status_iova) != 0 ||
            alloc_dma_pages(DART_PAGE, (void **)&_tx_ring,
                &_tx_ring_iova) != 0 ||
            alloc_dma_pages(DART_PAGE, (void **)&_rx_ring,
                &_rx_ring_iova) != 0 ||
            alloc_dma_pages(2 * DART_PAGE, (void **)&_rx_rcb,
                &_rx_rcb_iova) != 0) {
        slog("apple-m4 eth: DMA ring allocation failed\n");
        return -1;
    }
    for (uint32_t i = 0; i < TX_RING_SIZE; i++) {
        if (alloc_dma_pages(DART_PAGE, (void **)&_tx_buf[i],
                &_tx_buf_iova[i]) != 0) {
            slog("apple-m4 eth: TX buffer alloc failed at %u\n", i);
            return -1;
        }
    }
    for (uint32_t i = 0; i < RX_PENDING_DEFAULT; i++) {
        if (alloc_dma_pages(DART_PAGE, (void **)&_rx_buf[i],
                &_rx_buf_iova[i]) != 0) {
            slog("apple-m4 eth: RX buffer alloc failed at %u\n", i);
            return -1;
        }
    }
    if (bsp_dart_hw_activate(&_dart) != 0) {
        slog("apple-m4 eth: DART activate failed\n");
        return -1;
    }
    /* Apple PCIe endpoints may tag DMA with non-default SIDs (same finding as
     * the BCM4388 WiFi DART): propagate the valid TTBR/TCR to all streams. */
    {
        uint32_t ttbr = _dart.regs[(0x1400u + _dart.sid * 4u) / 4u];
        uint32_t tcr = _dart.regs[(0x1000u + _dart.sid * 4u) / 4u];
        for (uint32_t s = 0; s < _dart.num_streams; s++) {
            _dart.regs[(0x1400u + s * 4u) / 4u] = ttbr;
            _dart.regs[(0x1000u + s * 4u) / 4u] = tcr;
        }
        __asm__ volatile("dsb sy" ::: "memory");
        for (uint32_t s = 0; s < _dart.num_streams; s++) {
            _dart.regs[0x80u / 4u] = 0x100u | s;
            for (uint32_t i = 0; i < 100000; i++)
                if ((_dart.regs[0x80u / 4u] & 0x80000000u) == 0)
                    break;
        }
    }
    if (hw_init() != 0) {
        slog("apple-m4 eth: hw init failed\n");
        return -1;
    }
    _hw_ready = 1;
    _present = _link_up ? 1 : 0;
    if (wait_link) {
        /* netd starts DHCP immediately after opening the net device, so wait for
         * carrier (autoneg) here instead of failing the first DHCP exchange. */
        {
            uint64_t deadline = kernel_tic_ms(0) + 5000;
            while (kernel_tic_ms(0) < deadline) {
                if (phy_refresh(0))
                    break;
                usleep(10000);
            }
        }
        if (!_link_up) {
            slog("apple-m4 eth: no link after 5s (check cable)\n");
            return -1;
        }
        _present = 1;
    }
    slog("apple-m4 eth: tg3 ready mac=%02x:%02x:%02x:%02x:%02x:%02x\n",
            _mac[0], _mac[1], _mac[2], _mac[3], _mac[4], _mac[5]);
    return _present ? 0 : -1;
}

int bsp_eth_init(void) {
    return eth_probe(1);
}

int bsp_eth_read_mac(uint8_t mac[6]) {
    if (_virtio)
        return bsp_eth_virtio_read_mac(mac);
    if ((!_present && !_hw_ready) || mac == 0)
        return -1;
    memcpy(mac, _mac, 6);
    return 0;
}

void bsp_eth_poll(void) {
    if (_virtio) {
        bsp_eth_virtio_poll();
        return;
    }
    if (!_present)
        return;
    phy_refresh(0);
    if (_link_up) {
        tx_reclaim();
        rx_process();
    }
}

int bsp_eth_pending_rx(void) {
    if (_virtio)
        return bsp_eth_virtio_pending_rx();
    return _present ? (int)_rxq_count : 0;
}

int bsp_eth_can_write(void) {
    if (_virtio)
        return bsp_eth_virtio_can_write();
    if (!_present)
        return 0;
    tx_reclaim();
    uint32_t in_flight = (_tx_prod - _tx_cons) & TX_RING_MASK;
    return in_flight < (TX_RING_SIZE - 16u);
}

int bsp_eth_read(void *buf, uint32_t size) {
    if (_virtio)
        return bsp_eth_virtio_read(buf, size);
    if (!_present || buf == 0 || _rxq_count == 0)
        return 0;
    uint32_t len = _rxq[_rxq_head].len;
    if (len > size)
        len = size;
    memcpy(buf, _rxq[_rxq_head].data, len);
    _rxq_head = (_rxq_head + 1u) % RX_QUEUE_SIZE;
    _rxq_count--;
    return (int)len;
}

int bsp_eth_write(const void *buf, uint32_t size) {
    if (_virtio)
        return bsp_eth_virtio_write(buf, size);
    if (!_present || !_link_up || buf == 0 || size == 0 || size > TX_FRAME_MAX)
        return 0;
    tx_reclaim();
    uint32_t in_flight = (_tx_prod - _tx_cons) & TX_RING_MASK;
    if (in_flight >= (TX_RING_SIZE - 8u))
        return 0;
    uint32_t slot = _tx_prod & TX_RING_MASK;
    memcpy(_tx_buf[slot], buf, size);
    tx_bd_t *bd = &_tx_ring[slot];
    bd->addr_hi = (uint32_t)(_tx_buf_iova[slot] >> 32);
    bd->addr_lo = (uint32_t)_tx_buf_iova[slot];
    bd->len_flags = (size << 16) | 0x00000004u; /* TXD_FLAG_END */
    bd->vlan_tag = 0;
    barrier();
    _tx_prod = (_tx_prod + 1u) & TX_RING_MASK;
    mbox_w32(TX_HOST_PROD_MBOX, _tx_prod);
    hostcc_kick();
    _tx_packets++;
    return (int)size;
}

void bsp_eth_stats(char *buf, uint32_t size) {
    if (buf == 0 || size == 0)
        return;
    if (_virtio) {
        bsp_eth_virtio_stats(buf, size);
        return;
    }
    if (!_present) {
        snprintf(buf, size, "not present\n");
        return;
    }
    uint32_t bmsr = 0;
    mdio_read(1, &bmsr);
    uint32_t inflight = (_tx_prod - _tx_cons) & TX_RING_MASK;
    uint16_t hw_rx = _status ? _status->idx[0].rx_producer : 0;
    uint16_t hw_tx = _status ? _status->idx[0].tx_consumer : 0;
    snprintf(buf, size,
            "link=%d speed=%d duplex=%d bmsr=%04x phy=%u adv=%04x c1000=%04x mac=%02x:%02x:%02x:%02x:%02x:%02x\n"
            "rx=%u tx=%u dropped=%u queued=%u\n"
            "txprod=%u txcons=%u inflight=%u hw_txcons=%u\n"
            "rxprod=%u rxsw=%u hw_rxprod=%u\n",
            _link_up, _speed, _full_duplex, bmsr, _phy_addr,
            _adv_base, _adv_1000,
            _mac[0], _mac[1], _mac[2], _mac[3], _mac[4], _mac[5],
            _rx_packets, _tx_packets, _rx_dropped, _rxq_count,
            _tx_prod, _tx_cons, inflight, hw_tx,
            _rx_prod, _rx_sw, hw_rx);
}
