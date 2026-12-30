/*
 * QEMU virt test backend for the M4 network bringup profile.
 *
 * Implements a minimal polled virtio-net PCI (modern, VIRTIO_F_VERSION_1)
 * driver so the real EwokOS user-space net driver + netd DHCP path can be
 * exercised end to end under qemu-system-aarch64. Only selected at runtime
 * when sys_info.mmio.size is the 32MB QEMU window; the real M4 uses tg3+DART.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <bsp/bsp_eth.h>
#include <bsp/bsp_pci.h>
#include <ewoksys/dma.h>
#include <ewoksys/klog.h>
#include <ewoksys/syscall.h>
#include "bsp_eth_virtio.h"

#define QEMU_ECAM_PHYS 0x4010000000ULL
#define QEMU_ECAM_SIZE 0x10000000u
#define QEMU_ECAM_VA   0x50000000ULL
#define QEMU_BAR_VA    0x70000000ULL
#define QEMU_BAR_STEP  0x20000u

#define PCI_VENDOR_VIRTIO 0x1af4u
#define PCI_DEV_NET_MODERN 0x1041u
#define PCI_DEV_NET_LEGACY 0x1000u

#define VQ_MAX 64u
#define RX_BUF_SZ 2048u
#define RX_HDR_SZ 12u /* virtio_net_hdr_v1 */
#define TX_FRAME_MAX 1600u
#define RXQ_SW_SIZE 64u

#define VIRTQ_DESC_F_WRITE 2u

typedef struct {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} vq_desc_t;

typedef struct {
    uint32_t id;
    uint32_t len;
} vq_used_t;

typedef struct {
    volatile uint8_t *page;
    uint64_t phys;
    uint16_t index;
    uint16_t qsize;
    uint16_t notify_off;
    volatile vq_desc_t *desc;
    volatile uint16_t *avail_idx;
    volatile uint16_t *avail_ring;
    volatile uint16_t *used_idx;
    volatile vq_used_t *used_ring;
    uint32_t avail_cnt;
    uint32_t used_cnt;
} vq_t;

static bsp_pci_t _pci;
static bsp_pci_loc_t _loc;
static volatile uint8_t *_common;
static volatile uint8_t *_notify;
static volatile uint8_t *_devcfg;
static uint32_t _notify_mult = 4;

static vq_t _rxq, _txq;
static uint8_t *_rx_buf[VQ_MAX];
static uint64_t _rx_phys[VQ_MAX];
static uint8_t *_tx_buf[VQ_MAX];
static uint64_t _tx_phys[VQ_MAX];
static uint8_t _tx_busy[VQ_MAX];
static uint8_t _mac[6];
static int _ready;
static int _probed;
static uint32_t _rx_packets, _tx_packets, _rx_dropped;
static uint32_t _swq_head, _swq_count;
static struct { uint16_t len; uint8_t data[RX_BUF_SZ]; } _swq[RXQ_SW_SIZE];

static inline void barrier(void) {
    __asm__ volatile("dsb sy" ::: "memory");
}

static inline uint8_t mmio8(volatile uint8_t *p, uint32_t o) {
    return p[o];
}
static inline uint16_t mmio16(volatile uint8_t *p, uint32_t o) {
    return *(volatile uint16_t *)(p + o);
}
static inline uint32_t mmio32(volatile uint8_t *p, uint32_t o) {
    return *(volatile uint32_t *)(p + o);
}
static inline void mmio_w8(volatile uint8_t *p, uint32_t o, uint8_t v) {
    p[o] = v;
}
static inline void mmio_w16(volatile uint8_t *p, uint32_t o, uint16_t v) {
    *(volatile uint16_t *)(p + o) = v;
}
static inline void mmio_w32(volatile uint8_t *p, uint32_t o, uint32_t v) {
    *(volatile uint32_t *)(p + o) = v;
}
static inline void mmio_w64(volatile uint8_t *p, uint32_t o, uint64_t v) {
    mmio_w32(p, o, (uint32_t)v);
    mmio_w32(p, o + 4, (uint32_t)(v >> 32));
}

static uint32_t cfg32(unsigned off) {
    return bsp_pci_read32(&_pci, _loc.bus, _loc.dev, _loc.fn, off & ~3u);
}
static uint8_t cfg8(unsigned off) {
    return (uint8_t)(cfg32(off) >> ((off & 3u) * 8u));
}

static uint64_t map_dev(uint64_t va, uint64_t phys, uint32_t size) {
    ewokos_addr_t r = syscall3(SYS_MEM_MAP, (ewokos_addr_t)va,
            (ewokos_addr_t)phys, (ewokos_addr_t)size);
    return (r == va) ? va : 0;
}

static int dma_page(void **va, uint64_t *phys) {
    ewokos_addr_t v = dma_alloc(0x4000u);
    if (v == 0)
        return -1;
    ewokos_addr_t p = dma_phy_addr(v);
    if (p == 0) {
        dma_free(v);
        return -1;
    }
    memset((void *)(uintptr_t)v, 0, 0x4000u);
    *va = (void *)(uintptr_t)v;
    *phys = (uint64_t)p;
    return 0;
}

static int parse_caps(void) {
    unsigned cap = cfg8(0x34);
    int have_common = 0, have_notify = 0, have_dev = 0;
    uint8_t bar_of[5] = {0};
    uint32_t off_of[5] = {0};
    uint32_t len_of[5] = {0};
    for (int n = 0; n < 48 && cap >= 0x40; n++) {
        uint8_t id = cfg8(cap);
        uint8_t next = cfg8(cap + 1);
        uint8_t clen = cfg8(cap + 2);
        if (id == 0x09 && clen >= 16) {
            uint8_t type = cfg8(cap + 3);
            uint8_t bar = cfg8(cap + 4);
            uint32_t off = cfg32(cap + 8);
            uint32_t len = cfg32(cap + 12);
            if (type >= 1 && type <= 4 && type != 5) {
                bar_of[type] = bar;
                off_of[type] = off;
                len_of[type] = len;
                if (type == 1) have_common = 1;
                if (type == 2) have_notify = 1;
                if (type == 4) have_dev = 1;
            }
            if (type == 2 && clen >= 20)
                _notify_mult = cfg32(cap + 16);
        }
        cap = next;
    }
    if (!have_common || !have_notify || !have_dev) {
        klog("virtio-net: missing PCI caps (c=%d n=%d d=%d)\n",
                have_common, have_notify, have_dev);
        return -1;
    }
    if (_notify_mult == 0)
        _notify_mult = 4;

    volatile uint8_t *bar_base[6] = {0};
    for (int t = 1; t <= 4; t++) {
        if (t == 3 || !bar_of[t])
            continue;
        unsigned b = bar_of[t];
        if (b >= 6)
            return -1;
        if (bar_base[b] == 0) {
            uint64_t pa = 0;
            if (bsp_pci_bar_addr(&_pci, _loc, b, &pa) != 0 || pa == 0) {
                klog("virtio-net: BAR%u decode failed\n", b);
                return -1;
            }
            uint64_t va = QEMU_BAR_VA + (uint64_t)b * QEMU_BAR_STEP;
            if (map_dev(va, pa, 0x10000u) == 0) {
                klog("virtio-net: BAR%u map failed pa=0x%llx\n", b,
                        (unsigned long long)pa);
                return -1;
            }
            bar_base[b] = (volatile uint8_t *)(uintptr_t)
                (va + (pa & 0x3fffu));
        }
    }
    _common = bar_base[bar_of[1]] + off_of[1];
    _notify = bar_base[bar_of[2]] + off_of[2];
    _devcfg = bar_base[bar_of[4]] + off_of[4];
    (void)len_of;
    return 0;
}

static int setup_queue(vq_t *q, uint16_t index) {
    void *va = 0;
    uint64_t phys = 0;
    if (dma_page(&va, &phys) != 0)
        return -1;
    memset(&_tx_busy, 0, sizeof(_tx_busy));
    q->page = (volatile uint8_t *)va;
    q->phys = phys;
    q->index = index;
    q->desc = (volatile vq_desc_t *)(q->page + 0x0000);
    q->avail_idx = (volatile uint16_t *)(q->page + 0x0402);
    q->avail_ring = (volatile uint16_t *)(q->page + 0x0404);
    q->used_idx = (volatile uint16_t *)(q->page + 0x1002);
    q->used_ring = (volatile vq_used_t *)(q->page + 0x1004);
    q->avail_cnt = 0;
    q->used_cnt = 0;

    mmio_w16(_common, 22, index); /* queue_select */
    uint16_t maxq = mmio16(_common, 24);
    uint16_t qs = maxq < VQ_MAX ? maxq : (uint16_t)VQ_MAX;
    if (qs == 0 || (qs & (qs - 1)) != 0)
        return -1;
    mmio_w16(_common, 24, qs); /* queue_size */
    mmio_w64(_common, 32, phys); /* queue_desc */
    mmio_w64(_common, 40, phys + 0x400u); /* queue_driver (avail) */
    mmio_w64(_common, 48, phys + 0x1000u); /* queue_device (used) */
    mmio_w16(_common, 28, 1); /* queue_enable */
    q->qsize = qs;
    q->notify_off = mmio16(_common, 30);
    return 0;
}

static void notify_queue(vq_t *q) {
    volatile uint8_t *p = _notify +
        (uint64_t)q->notify_off * (uint64_t)_notify_mult;
    *(volatile uint16_t *)p = q->index;
    barrier();
}

static void post_rx(vq_t *q, uint16_t id) {
    uint32_t slot = q->avail_cnt & (q->qsize - 1u);
    q->avail_ring[slot] = id;
    q->avail_cnt++;
    barrier();
    *q->avail_idx = (uint16_t)q->avail_cnt;
}

static int post_rx_descs(void) {
    if (_rxq.qsize > VQ_MAX)
        return -1;
    for (uint16_t i = 0; i < _rxq.qsize; i++) {
        if (dma_page((void **)&_rx_buf[i], &_rx_phys[i]) != 0)
            return -1;
        _rxq.desc[i].addr = _rx_phys[i];
        _rxq.desc[i].len = RX_BUF_SZ;
        _rxq.desc[i].flags = VIRTQ_DESC_F_WRITE;
        _rxq.desc[i].next = 0;
        post_rx(&_rxq, i);
    }
    notify_queue(&_rxq);
    return 0;
}

static int virtio_init(void) {
    if (bsp_pci_map_ecam(&_pci, QEMU_ECAM_PHYS, QEMU_ECAM_VA,
            QEMU_ECAM_SIZE) != 0) {
        klog("virtio-net: ECAM map failed\n");
        return -1;
    }
    if (bsp_pci_find(&_pci, 0, PCI_VENDOR_VIRTIO, PCI_DEV_NET_MODERN,
            &_loc) != 0 &&
            bsp_pci_find(&_pci, 0, PCI_VENDOR_VIRTIO, PCI_DEV_NET_LEGACY,
                &_loc) != 0) {
        klog("virtio-net: device not found\n");
        return -1;
    }
    if (bsp_pci_enable(&_pci, _loc, 1) != 0)
        return -1;
    if (parse_caps() != 0)
        return -1;

    /* Reset and ACK/DRIVER status. */
    mmio_w8(_common, 20, 0);
    for (int i = 0; i < 100; i++) {
        if (mmio8(_common, 20) == 0)
            break;
        usleep(1000);
    }
    mmio_w8(_common, 20, 1);
    mmio_w8(_common, 20, 3);

    mmio_w32(_common, 0, 0);
    uint32_t f0 = mmio32(_common, 4);
    mmio_w32(_common, 0, 1);
    uint32_t f1 = mmio32(_common, 4);
    uint32_t g0 = f0 & (1u << 5); /* VIRTIO_NET_F_MAC */
    uint32_t g1 = f1 & 1u; /* VIRTIO_F_VERSION_1 */
    if ((g1 & 1u) == 0) {
        klog("virtio-net: modern VERSION_1 not offered\n");
        return -1;
    }
    mmio_w32(_common, 8, 0);
    mmio_w32(_common, 12, g0);
    mmio_w32(_common, 8, 1);
    mmio_w32(_common, 12, g1);
    mmio_w8(_common, 20, 3 | 8);
    if ((mmio8(_common, 20) & 8) == 0) {
        klog("virtio-net: FEATURES_OK rejected\n");
        return -1;
    }

    if (setup_queue(&_rxq, 0) != 0 || setup_queue(&_txq, 1) != 0) {
        klog("virtio-net: queue setup failed\n");
        return -1;
    }
    mmio_w8(_common, 20, 3 | 8 | 4); /* DRIVER_OK */
    if (post_rx_descs() != 0) {
        klog("virtio-net: RX buffer alloc failed\n");
        return -1;
    }
    for (uint16_t i = 0; i < _txq.qsize; i++) {
        if (dma_page((void **)&_tx_buf[i], &_tx_phys[i]) != 0) {
            klog("virtio-net: TX buffer alloc failed\n");
            return -1;
        }
    }

    if (g0)
        for (int i = 0; i < 6; i++)
            _mac[i] = mmio8(_devcfg, (uint32_t)i);
    int any = 0;
    for (int i = 0; i < 6; i++)
        any |= _mac[i];
    if (!any) {
        static const uint8_t def[6] = {0x52,0x54,0x00,0x12,0x34,0x56};
        memcpy(_mac, def, 6);
    }
    _ready = 1;
    klog("virtio-net: ready mac=%02x:%02x:%02x:%02x:%02x:%02x q=%u\n",
            _mac[0], _mac[1], _mac[2], _mac[3], _mac[4], _mac[5],
            _rxq.qsize);
    return 0;
}

int bsp_eth_virtio_init(void) {
    if (_probed)
        return _ready ? 0 : -1;
    _probed = 1;
    return virtio_init();
}

int bsp_eth_virtio_read_mac(uint8_t mac[6]) {
    if (!_ready || mac == 0)
        return -1;
    memcpy(mac, _mac, 6);
    return 0;
}

static void tx_poll(void) {
    if (!_ready)
        return;
    barrier();
    uint16_t used = *_txq.used_idx;
    while ((uint16_t)_txq.used_cnt != used) {
        uint32_t slot = _txq.used_cnt & (_txq.qsize - 1u);
        uint32_t id = _txq.used_ring[slot].id;
        if (id < _txq.qsize)
            _tx_busy[id] = 0;
        _txq.used_cnt++;
    }
}

static void rx_poll(void) {
    if (!_ready)
        return;
    barrier();
    uint16_t used = *_rxq.used_idx;
    int posted = 0;
    while ((uint16_t)_rxq.used_cnt != used) {
        uint32_t slot = _rxq.used_cnt & (_rxq.qsize - 1u);
        uint32_t id = _rxq.used_ring[slot].id;
        uint32_t len = _rxq.used_ring[slot].len;
        if (id < _rxq.qsize) {
            if (len > RX_HDR_SZ) {
                uint32_t plen = len - RX_HDR_SZ;
                if (plen > RX_BUF_SZ - RX_HDR_SZ)
                    plen = RX_BUF_SZ - RX_HDR_SZ;
                if (_swq_count < RXQ_SW_SIZE) {
                    uint32_t s = (_swq_head + _swq_count) % RXQ_SW_SIZE;
                    memcpy(_swq[s].data, _rx_buf[id] + RX_HDR_SZ, plen);
                    _swq[s].len = (uint16_t)plen;
                    _swq_count++;
                    _rx_packets++;
                } else {
                    _rx_dropped++;
                }
            } else {
                _rx_dropped++;
            }
            _rxq.desc[id].addr = _rx_phys[id];
            _rxq.desc[id].len = RX_BUF_SZ;
            _rxq.desc[id].flags = VIRTQ_DESC_F_WRITE;
            _rxq.desc[id].next = 0;
            barrier();
            post_rx(&_rxq, (uint16_t)id);
            posted = 1;
        }
        _rxq.used_cnt++;
    }
    if (posted)
        notify_queue(&_rxq);
}

void bsp_eth_virtio_poll(void) {
    tx_poll();
    rx_poll();
}

int bsp_eth_virtio_pending_rx(void) {
    return _ready ? (int)_swq_count : 0;
}

int bsp_eth_virtio_can_write(void) {
    if (!_ready)
        return 0;
    tx_poll();
    for (uint16_t i = 0; i < _txq.qsize; i++)
        if (!_tx_busy[i])
            return 1;
    return 0;
}

int bsp_eth_virtio_read(void *buf, uint32_t size) {
    if (!_ready || buf == 0 || _swq_count == 0)
        return 0;
    uint32_t len = _swq[_swq_head].len;
    if (len > size)
        len = size;
    memcpy(buf, _swq[_swq_head].data, len);
    _swq_head = (_swq_head + 1u) % RXQ_SW_SIZE;
    _swq_count--;
    return (int)len;
}

int bsp_eth_virtio_write(const void *buf, uint32_t size) {
    if (!_ready || buf == 0 || size == 0 || size > TX_FRAME_MAX)
        return 0;
    tx_poll();
    uint16_t id = _txq.qsize;
    for (uint16_t i = 0; i < _txq.qsize; i++) {
        if (!_tx_busy[i]) {
            id = i;
            break;
        }
    }
    if (id == _txq.qsize)
        return 0;
    _tx_busy[id] = 1;
    memset(_tx_buf[id], 0, RX_HDR_SZ);
    memcpy(_tx_buf[id] + RX_HDR_SZ, buf, size);
    _txq.desc[id].addr = _tx_phys[id];
    _txq.desc[id].len = RX_HDR_SZ + size;
    _txq.desc[id].flags = 0;
    _txq.desc[id].next = 0;
    barrier();
    uint32_t slot = _txq.avail_cnt & (_txq.qsize - 1u);
    _txq.avail_ring[slot] = id;
    _txq.avail_cnt++;
    barrier();
    *_txq.avail_idx = (uint16_t)_txq.avail_cnt;
    barrier();
    notify_queue(&_txq);
    _tx_packets++;
    return (int)size;
}

void bsp_eth_virtio_stats(char *buf, uint32_t size) {
    if (buf == 0 || size == 0)
        return;
    if (!_ready) {
        snprintf(buf, size, "virtio-net not ready\n");
        return;
    }
    snprintf(buf, size,
            "link=1 virtio-net mac=%02x:%02x:%02x:%02x:%02x:%02x\n"
            "rx=%u tx=%u dropped=%u queued=%u\n",
            _mac[0], _mac[1], _mac[2], _mac[3], _mac[4], _mac[5],
            _rx_packets, _tx_packets, _rx_dropped, _swq_count);
}
