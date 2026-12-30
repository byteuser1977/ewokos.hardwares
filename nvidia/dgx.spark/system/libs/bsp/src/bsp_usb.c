/*
 * bsp_usb.c: DGX Spark external USB host abstraction.
 *
 * Drives the four external xHCI controllers (USB0..USB3) through the shared
 * polled xhci.c driver.  USB5 (internal MT7925 Bluetooth) is intentionally
 * left to btusbd so the shared usbhostd and the internal BT path do not
 * reset/claim the same controller.
 */
#include <usb/bsp_usb.h>
#include <bsp/xhci.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>
#include <ewoksys/vfs.h>
#include <ewoksys/proc.h>
#include <ewoksys/usbmsc.h>
#include <dgx_spark.h>
#include <bsp/bsp_init.h>

#define BSP_USB_MAX_HCS 8
#define BSP_USB_MAX_DEVS 16
#define BSP_USB_VA_BASE 0x6D000000ULL
#define BSP_USB_VA_STRIDE 0x20000ULL

struct dgx_hc_desc {
    uint64_t pa;
    uint32_t size;
    ewokos_addr_t va;
    uint32_t uid;
    char hid[16];
};

/* Discovered from the ACPI DSDT (NVDA8000/NVDA8001); the internal BT
 * controller is left to btusbd so the shared usbhostd does not reset it. */
static struct dgx_hc_desc _desc[BSP_USB_MAX_HCS];
static int _hc_num;

struct bsp_usb_dev {
    bool used;
    xhci_dev_t xdev;
};

static xhci_hc_t _hcs[BSP_USB_MAX_HCS];
static bsp_usb_dev_t _devs[BSP_USB_MAX_DEVS];
static uint32_t _hc_dev_count[BSP_USB_MAX_HCS];
static bool _hc_dirty[BSP_USB_MAX_HCS];
static bool _inited;

typedef struct {
    bool ready;
    bool claimed;
    bsp_usb_dev_t* dev;
    uint8_t iface_num;
    uint8_t ep_in;
    uint8_t ep_out;
    uint16_t mps_in;
    uint16_t mps_out;
    uint8_t toggle_in;
    uint8_t toggle_out;
    uint32_t tag;
    uint32_t sector_count;
    uint32_t sector_size;
    int child_pid;
} dgx_usb_msc_t;

static dgx_usb_msc_t _msc;
static bool _msc_auto_mount = true;
static bool _msc_mount_pending;
static void msc_mount_spawn(void);
#define MSC_BULK_TIMEOUT_MS 800u
#define MSC_CBW_TIMEOUT_MS  500u
#define DGX_USB_NODE        "/dev/usb0"

static inline uint32_t be32(const void* p) {
    const uint8_t* b = (const uint8_t*)p;
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
            ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}

static inline void put_be32(void* p, uint32_t v) {
    uint8_t* b = (uint8_t*)p;
    b[0] = (uint8_t)(v >> 24);
    b[1] = (uint8_t)(v >> 16);
    b[2] = (uint8_t)(v >> 8);
    b[3] = (uint8_t)v;
}

static int hc_index(xhci_hc_t* hc) {
    for (int i = 0; i < _hc_num; i++)
        if (&_hcs[i] == hc)
            return i;
    return -1;
}

static xhci_hc_t* port_to_hc(int port, int* hc_port) {
    for (int i = 0; i < _hc_num; i++) {
        if (!_hcs[i].present)
            continue;
        if (port <= (int)_hcs[i].num_ports) {
            if (hc_port)
                *hc_port = port;
            return &_hcs[i];
        }
        port -= (int)_hcs[i].num_ports;
    }
    return NULL;
}

static int xhci_port_count(void) {
    int count = 0;
    for (int i = 0; i < _hc_num; i++)
        if (_hcs[i].present)
            count += (int)_hcs[i].num_ports;
    return count;
}

static int speed_to_xhci(int speed) {
    switch (speed) {
    case BSP_USB_SPEED_LOW: return XHCI_SPEED_LOW;
    case BSP_USB_SPEED_FULL: return XHCI_SPEED_FULL;
    case BSP_USB_SPEED_HIGH: return XHCI_SPEED_HIGH;
    case BSP_USB_SPEED_SUPER:
    case BSP_USB_SPEED_SUPER_PLUS: return XHCI_SPEED_SUPER;
    default: return XHCI_SPEED_FULL;
    }
}

static int speed_from_xhci(int speed) {
    switch (speed) {
    case XHCI_SPEED_LOW: return BSP_USB_SPEED_LOW;
    case XHCI_SPEED_HIGH: return BSP_USB_SPEED_HIGH;
    case XHCI_SPEED_SUPER: return BSP_USB_SPEED_SUPER;
    default: return BSP_USB_SPEED_FULL;
    }
}

static void usb_discover(void) {
    static const char* const hids[] = { "NVDA8000", "NVDA8001" };
    _hc_num = 0;
    for (uint32_t h = 0; h < sizeof(hids) / sizeof(hids[0]); h++) {
        for (uint32_t idx = 0; ; idx++) {
            dgx_acpi_device_t dev;
            memset(&dev, 0, sizeof(dev));
            for (uint32_t k = 0; k < sizeof(dev.hid) - 1 && hids[h][k]; k++)
                dev.hid[k] = hids[h][k];
            dev.index = idx;
            if (syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_ACPI_ENUM,
                        (ewokos_addr_t)&dev, sizeof(dev)) != 0 ||
                    !dev.present)
                break;
            if (dev.mem_count == 0)
                continue;
            if (dev.uid == DGX_ACPI_BT_XHCI_UID &&
                    strcmp(dev.hid, DGX_ACPI_BT_XHCI_HID) == 0)
                continue;
            if (_hc_num >= BSP_USB_MAX_HCS) {
                klog("dgx usb: controller table full\n");
                break;
            }
            struct dgx_hc_desc* d = &_desc[_hc_num];
            memset(d, 0, sizeof(*d));
            d->pa = dev.mem_base[0];
            d->size = dev.mem_size[0] > BSP_USB_VA_STRIDE ?
                    (uint32_t)BSP_USB_VA_STRIDE : (uint32_t)dev.mem_size[0];
            d->va = BSP_USB_VA_BASE + (uint64_t)_hc_num * BSP_USB_VA_STRIDE;
            d->uid = dev.uid;
            for (uint32_t k = 0; k < sizeof(d->hid) - 1 && dev.hid[k]; k++)
                d->hid[k] = dev.hid[k];
            klog("dgx usb: acpi %s uid=%u pa=0x%llx size=0x%x\n",
                    dev.hid, (unsigned)dev.uid,
                    (unsigned long long)d->pa, (unsigned)d->size);
            _hc_num++;
        }
    }
}

static int bring_up(void) {
    if (xhci_dma_init() != 0) {
        klog("dgx usb: xhci dma init failed\n");
        return 0;
    }
    int ready = 0;
    for (int i = 0; i < _hc_num; i++) {
        if (_desc[i].size == 0)
            continue;
        ewokos_addr_t mapped = syscall3(SYS_MEM_MAP_NOCACHE, _desc[i].va,
                (ewokos_addr_t)_desc[i].pa, (ewokos_addr_t)_desc[i].size);
        if (mapped != _desc[i].va) {
            klog("dgx usb: hc%d map failed pa=0x%llx\n", i,
                    (unsigned long long)_desc[i].pa);
            continue;
        }
        if (xhci_init(&_hcs[i], i, _desc[i].va) != 0) {
            klog("dgx usb: hc%d init failed\n", i);
            continue;
        }
        _hc_dev_count[i] = 0;
        _hc_dirty[i] = false;
        ready++;
        klog("dgx usb: hc%d ready pa=0x%llx ports=%u slots=%u\n", i,
                (unsigned long long)_desc[i].pa,
                (unsigned)_hcs[i].num_ports, (unsigned)_hcs[i].max_slots);
    }
    klog("dgx usb: ready hcs=%d ports=%d\n", ready, xhci_port_count());
    return ready;
}

int bsp_usb_init(void) {
    if (_inited)
        return 0;
    _inited = true;
    usb_discover();
    memset(_devs, 0, sizeof(_devs));
    memset(_hcs, 0, sizeof(_hcs));
    memset(_hc_dev_count, 0, sizeof(_hc_dev_count));
    memset(_hc_dirty, 0, sizeof(_hc_dirty));
    (void)bring_up();
    return 0;
}

int bsp_usb_reinit(void) {
    if (!_inited)
        return -1;
    memset(_devs, 0, sizeof(_devs));
    memset(_hc_dev_count, 0, sizeof(_hc_dev_count));
    int ok = 0;
    for (int i = 0; i < _hc_num; i++) {
        if (!_hcs[i].present)
            continue;
        _hc_dirty[i] = true;
        if (xhci_init(&_hcs[i], i, _desc[i].va) == 0)
            ok++;
    }
    return ok > 0 ? 0 : -1;
}

void bsp_usb_poll(void) {
    if (_msc_mount_pending) {
        _msc_mount_pending = false;
        msc_mount_spawn();
    }
    for (int i = 0; i < _hc_num; i++) {
        if (_hcs[i].present && (_hc_dev_count[i] > 0 || _hc_dirty[i])) {
            _hc_dirty[i] = false;
            xhci_process_events(&_hcs[i]);
        }
    }
}

void bsp_usb_set_msc_auto_mount(bool enabled) {
    _msc_auto_mount = enabled;
}

int bsp_usb_root_port_count(void) {
    return xhci_port_count();
}

bool bsp_usb_root_port_connected(int port) {
    int hc_port = 0;
    xhci_hc_t* hc = port_to_hc(port, &hc_port);
    if (hc == NULL)
        return false;
    return xhci_port_connected(hc, hc_port);
}

int bsp_usb_root_port_reset(int port) {
    int hc_port = 0;
    xhci_hc_t* hc = port_to_hc(port, &hc_port);
    if (hc == NULL)
        return -1;
    int speed = xhci_port_reset(hc, hc_port);
    if (speed < 0)
        return -1;
    return speed_from_xhci(speed);
}

uint32_t bsp_usb_root_port_changes(void) {
    uint32_t changes = 0;
    int shift = 0;
    for (int i = 0; i < _hc_num; i++) {
        if (!_hcs[i].present)
            continue;
        changes |= xhci_port_take_changes(&_hcs[i]) << shift;
        shift += (int)_hcs[i].num_ports;
    }
    return changes;
}

bsp_usb_dev_t* bsp_usb_device_attach(int root_port, int speed,
        bsp_usb_dev_t* parent_hub, int hub_port) {
    xhci_hc_t* hc = NULL;
    int hc_port = 0;
    if (parent_hub != NULL) {
        hc = parent_hub->xdev.hc;
        hc_port = parent_hub->xdev.root_port;
    } else {
        hc = port_to_hc(root_port, &hc_port);
        if (hc == NULL)
            return NULL;
    }
    bsp_usb_dev_t* dev = NULL;
    for (int i = 0; i < BSP_USB_MAX_DEVS; i++) {
        if (!_devs[i].used) {
            dev = &_devs[i];
            break;
        }
    }
    if (dev == NULL)
        return NULL;
    memset(dev, 0, sizeof(*dev));
    if (xhci_device_attach(hc, hc_port, speed_to_xhci(speed),
            parent_hub != NULL ? &parent_hub->xdev : NULL, hub_port,
            &dev->xdev) != 0)
        return NULL;
    dev->used = true;
    int idx = hc_index(dev->xdev.hc);
    if (idx >= 0)
        _hc_dev_count[idx]++;
    return dev;
}

void bsp_usb_device_detach(bsp_usb_dev_t* dev) {
    if (dev == NULL || !dev->used)
        return;
    int idx = hc_index(dev->xdev.hc);
    xhci_device_detach(&dev->xdev);
    if (idx >= 0 && _hc_dev_count[idx] > 0) {
        _hc_dev_count[idx]--;
        _hc_dirty[idx] = true;
    }
    memset(dev, 0, sizeof(*dev));
}

int bsp_usb_device_update_mps0(bsp_usb_dev_t* dev, uint8_t mps0) {
    if (dev == NULL || !dev->used)
        return -1;
    return xhci_update_mps0(&dev->xdev, mps0);
}

int bsp_usb_device_configure_hub(bsp_usb_dev_t* dev, int num_ports) {
    if (dev == NULL || !dev->used)
        return -1;
    return xhci_configure_hub(&dev->xdev, num_ports);
}

int bsp_usb_control_xfer(bsp_usb_dev_t* dev, const usb_setup_pkt_t* setup,
        void* data, bool dir_in) {
    if (dev == NULL || !dev->used)
        return -1;
    return xhci_control_xfer(&dev->xdev, setup, data, dir_in);
}

int bsp_usb_int_in_open(bsp_usb_dev_t* dev, uint8_t ep_addr, uint16_t mps,
        uint8_t interval) {
    if (dev == NULL || !dev->used)
        return -1;
    return xhci_int_in_open(&dev->xdev, ep_addr, mps, interval);
}

int bsp_usb_int_in_poll(bsp_usb_dev_t* dev, uint8_t ep_addr, void* buf,
        int size) {
    if (dev == NULL || !dev->used)
        return -1;
    return xhci_int_in_poll(&dev->xdev, ep_addr, buf, size);
}

int bsp_usb_bulk_open(bsp_usb_dev_t* dev, uint8_t ep_addr, uint16_t mps) {
    if (dev == NULL || !dev->used)
        return -1;
    return xhci_bulk_open(&dev->xdev, ep_addr, mps);
}

int bsp_usb_bulk_xfer(bsp_usb_dev_t* dev, uint8_t ep_addr, void* data,
        int len, bool dir_in) {
    if (dev == NULL || !dev->used || len <= 0 || data == NULL)
        return -1;
    if (dir_in)
        return xhci_bulk_in_xfer(&dev->xdev, ep_addr, data,
                (uint32_t)len, 2000u);
    return xhci_bulk_out_xfer(&dev->xdev, ep_addr, data,
            (uint32_t)len, 2000u);
}

int bsp_usb_bulk_in_poll(bsp_usb_dev_t* dev, uint8_t ep_addr, void* buf,
        int size) {
    if (dev == NULL || !dev->used)
        return -1;
    return xhci_int_in_poll(&dev->xdev, ep_addr, buf, size);
}

int bsp_usb_bulk_in_xfer(bsp_usb_dev_t* dev, uint8_t ep_addr, void* data,
        int len, uint32_t timeout_ms) {
    if (dev == NULL || !dev->used || len <= 0 || data == NULL)
        return -1;
    return xhci_bulk_in_xfer(&dev->xdev, ep_addr, data,
            (uint32_t)len, timeout_ms);
}

int bsp_usb_ep_clear_halt(bsp_usb_dev_t* dev, uint8_t ep_addr) {
    usb_setup_pkt_t setup;
    if (dev == NULL || !dev->used)
        return -1;
    memset(&setup, 0, sizeof(setup));
    setup.bmRequestType = USB_REQTYPE_STD_EP_OUT;
    setup.bRequest = USB_REQ_CLEAR_FEATURE;
    setup.wValue = USB_FEAT_ENDPOINT_HALT;
    setup.wIndex = ep_addr;
    return bsp_usb_control_xfer(dev, &setup, NULL, false);
}

/* ---------------- USB mass storage (bulk-only transport) ---------------- */

static int msc_bulk_xfer(bool dir_in, uint8_t ep_addr, void* data,
        uint32_t len, uint32_t timeout_ms) {
    if (!_msc.dev)
        return -1;
    if (!dir_in)
        return xhci_bulk_out_xfer(&_msc.dev->xdev, ep_addr, data, len, timeout_ms);
    return xhci_bulk_in_xfer(&_msc.dev->xdev, ep_addr, data, len, timeout_ms);
}

static void msc_recover(void) {
    if (!_msc.dev)
        return;
    usb_setup_pkt_t setup;
    memset(&setup, 0, sizeof(setup));
    setup.bmRequestType = USB_REQTYPE_CLASS_IFACE_OUT;
    setup.bRequest = 0xFF; /* bulk-only mass storage reset */
    setup.wIndex = _msc.iface_num;
    (void)bsp_usb_control_xfer(_msc.dev, &setup, NULL, false);
    (void)bsp_usb_ep_clear_halt(_msc.dev, _msc.ep_in);
    (void)bsp_usb_ep_clear_halt(_msc.dev, _msc.ep_out);
    _msc.toggle_in = 0;
    _msc.toggle_out = 0;
}

static int usb_msc_command(const uint8_t* cdb, uint8_t cdb_len, bool dir_in,
        void* data, uint32_t data_len) {
    usb_cbw_t cbw;
    usb_csw_t csw;
    uint8_t* payload = NULL;
    uint32_t tag;
    int ret = -1;

    if (!_msc.claimed || _msc.dev == NULL || cdb_len > 16)
        return -1;
    if (data_len > 0) {
        payload = (uint8_t*)malloc(data_len);
        if (payload == NULL)
            return -1;
        memset(payload, 0, data_len);
        if (!dir_in)
            memcpy(payload, data, data_len);
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
        tag = ++_msc.tag;
        if (tag == 0)
            tag = ++_msc.tag;
        memset(&cbw, 0, sizeof(cbw));
        cbw.dCBWSignature = USB_MSC_CBW_SIG;
        cbw.dCBWTag = tag;
        cbw.dCBWDataTransferLength = data_len;
        cbw.bmCBWFlags = dir_in ? 0x80u : 0x00u;
        cbw.bCBWLUN = 0;
        cbw.bCBWCBLength = cdb_len;
        memcpy(cbw.CBWCB, cdb, cdb_len);

        if (msc_bulk_xfer(false, _msc.ep_out, &cbw, sizeof(cbw),
                MSC_CBW_TIMEOUT_MS) != (int)sizeof(cbw)) {
            msc_recover();
            continue;
        }
        if (data_len > 0) {
            int xret = msc_bulk_xfer(dir_in,
                    dir_in ? _msc.ep_in : _msc.ep_out,
                    payload, data_len, MSC_BULK_TIMEOUT_MS);
            if (dir_in) {
                if (xret < 0 || xret > (int)data_len) {
                    msc_recover();
                    continue;
                }
            }
            else if (xret != (int)data_len) {
                msc_recover();
                continue;
            }
        }
        if (msc_bulk_xfer(true, _msc.ep_in, &csw, sizeof(csw),
                MSC_BULK_TIMEOUT_MS) != (int)sizeof(csw)) {
            msc_recover();
            continue;
        }
        if (csw.dCSWSignature != USB_MSC_CSW_SIG || csw.dCSWTag != tag) {
            msc_recover();
            continue;
        }
        if (csw.bCSWStatus == 2) {
            msc_recover();
            ret = -1;
            goto out;
        }
        if (csw.bCSWStatus != 0) {
            ret = -1;
            goto out;
        }
        if (dir_in && data != NULL && data_len > 0)
            memcpy(data, payload, data_len);
        ret = 0;
        goto out;
    }
out:
    free(payload);
    return ret;
}

static int usb_msc_test_unit_ready(void) {
    uint8_t cdb[6];
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_OPCODE_TEST_UNIT_READY;
    return usb_msc_command(cdb, 6, false, NULL, 0);
}

static int usb_msc_sync_cache(void) {
    uint8_t cdb[10];
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_OPCODE_SYNC_CACHE10;
    return usb_msc_command(cdb, 10, false, NULL, 0);
}

static int msc_attach(bsp_usb_dev_t* dev, uint8_t iface_num,
        uint8_t ep_in, uint8_t ep_out, uint16_t mps_in, uint16_t mps_out) {
    uint8_t inquiry[36];
    uint8_t capacity[8];
    uint8_t cdb[10];

    memset(&_msc, 0, sizeof(_msc));
    _msc.claimed = true;
    _msc.dev = dev;
    _msc.iface_num = iface_num;
    _msc.ep_in = ep_in;
    _msc.ep_out = ep_out;
    _msc.mps_in = mps_in == 0 ? 64 : mps_in;
    _msc.mps_out = mps_out == 0 ? 64 : mps_out;
    _msc.tag = 1;

    if (bsp_usb_bulk_open(dev, ep_in, _msc.mps_in) != 0 ||
            bsp_usb_bulk_open(dev, ep_out, _msc.mps_out) != 0) {
        klog("dgx usb: msc bulk_open_failed\n");
        memset(&_msc, 0, sizeof(_msc));
        return -1;
    }

    memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_OPCODE_INQUIRY;
    cdb[4] = sizeof(inquiry);
    memset(inquiry, 0, sizeof(inquiry));
    if (usb_msc_command(cdb, 6, true, inquiry, sizeof(inquiry)) != 0) {
        klog("dgx usb: msc inquiry_failed\n");
        memset(&_msc, 0, sizeof(_msc));
        return -1;
    }
    int ready = -1;
    for (int i = 0; i < 20; ++i) {
        ready = usb_msc_test_unit_ready();
        if (ready == 0)
            break;
        usleep(100000);
    }
    if (ready != 0) {
        klog("dgx usb: msc not_ready\n");
        memset(&_msc, 0, sizeof(_msc));
        return -1;
    }

    memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_OPCODE_READ_CAPACITY10;
    memset(capacity, 0, sizeof(capacity));
    if (usb_msc_command(cdb, 10, true, capacity, sizeof(capacity)) != 0) {
        klog("dgx usb: msc read_capacity_failed\n");
        memset(&_msc, 0, sizeof(_msc));
        return -1;
    }
    _msc.sector_count = be32(capacity) + 1u;
    _msc.sector_size = be32(capacity + 4);
    if (_msc.sector_size != USB_MSC_SECTOR_SIZE) {
        klog("dgx usb: msc unsupported_sector_size=%u\n",
                (unsigned)_msc.sector_size);
        memset(&_msc, 0, sizeof(_msc));
        return -1;
    }
    _msc.ready = true;
    klog("dgx usb: msc ready sectors=%u\n", (unsigned)_msc.sector_count);
    if (_msc_auto_mount)
        _msc_mount_pending = true;
    return 0;
}

static bool udisk_mounted(void) {
    for (int i = 0; ; i++) {
        mount_t m;
        int r = vfs_get_mount_by_id(i, &m);
        if (r == FS_MOUNT_ITER_END)
            break;
        if (r != 0)
            continue;
        if (strcmp(m.org_name, "/mnt/udisk0") == 0)
            return true;
    }
    return false;
}

static void msc_mount_spawn(void) {
    if (udisk_mounted()) {
        klog("dgx usb: msc mount busy, /mnt/udisk0 still mounted\n");
        return;
    }
    int pid = fork();
    if (pid == 0) {
        proc_detach();
        char cmd[160];
        snprintf(cmd, sizeof(cmd),
                "/drivers/%s/usbfat32fsd -u %s /mnt/udisk0",
                bsp_init_driver_dir(), DGX_USB_NODE);
        if (proc_exec(cmd) != 0)
            exit(-1);
    }
    else if (pid > 0) {
        _msc.child_pid = pid;
    }
    else {
        klog("dgx usb: msc mount_fork_failed\n");
    }
}

int bsp_usb_msc_probe(bsp_usb_dev_t* dev, const uint8_t* cfg, int cfg_len) {
    const usb_iface_desc_t* msc_iface = NULL;
    uint8_t ep_in = 0, ep_out = 0;
    uint16_t mps_in = 0, mps_out = 0;

    if (dev == NULL || cfg == NULL || _msc.claimed || _msc.ready)
        return -1;
    for (int off = 0; off + 2 <= cfg_len; ) {
        uint8_t len = cfg[off];
        uint8_t type = cfg[off + 1];
        if (len < 2 || off + len > cfg_len)
            break;
        if (type == USB_DESC_INTERFACE && len >= sizeof(usb_iface_desc_t)) {
            const usb_iface_desc_t* iface = (const usb_iface_desc_t*)(cfg + off);
            if (iface->bInterfaceClass == USB_CLASS_MSC &&
                    iface->bInterfaceProtocol == USB_MSC_PROTO_BBB &&
                    (iface->bInterfaceSubClass == USB_MSC_SUBCLASS_SCSI ||
                     iface->bInterfaceSubClass == USB_MSC_SUBCLASS_UFI)) {
                if (msc_iface == NULL) {
                    msc_iface = iface;
                    ep_in = 0;
                    ep_out = 0;
                }
            }
            else {
                msc_iface = NULL;
            }
        }
        else if (type == USB_DESC_ENDPOINT && msc_iface != NULL &&
                len >= sizeof(usb_ep_desc_t)) {
            const usb_ep_desc_t* ep = (const usb_ep_desc_t*)(cfg + off);
            if ((ep->bmAttributes & 0x3u) == USB_ENDPOINT_XFER_BULK) {
                if ((ep->bEndpointAddress & USB_ENDPOINT_IN) != 0) {
                    ep_in = ep->bEndpointAddress;
                    mps_in = (uint16_t)(ep->wMaxPacketSize & 0x07FFu);
                }
                else {
                    ep_out = ep->bEndpointAddress;
                    mps_out = (uint16_t)(ep->wMaxPacketSize & 0x07FFu);
                }
            }
        }
        off += len;
    }
    if (msc_iface == NULL || ep_in == 0 || ep_out == 0)
        return -1;
    return msc_attach(dev, msc_iface->bInterfaceNumber,
            ep_in, ep_out, mps_in, mps_out);
}

void bsp_usb_msc_detach(bsp_usb_dev_t* dev) {
    if (!_msc.claimed || _msc.dev != dev)
        return;
    _msc_mount_pending = false;
    if (_msc.child_pid > 0)
        dev_cntl_by_pid(_msc.child_pid, USBFS_CMD_QUIT, NULL, NULL);
    memset(&_msc, 0, sizeof(_msc));
}

bool bsp_usb_msc_attached(bsp_usb_dev_t* dev) {
    return _msc.claimed && _msc.dev == dev;
}

static int usb_msc_read_sectors(uint32_t sector, uint32_t count, proto_t* out) {
    uint8_t cdb[10];
    uint32_t len = count * USB_MSC_SECTOR_SIZE;
    uint8_t buf[USBMSC_MAX_SECTORS * USB_MSC_SECTOR_SIZE];

    if (len > sizeof(buf))
        return -1;
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_OPCODE_READ10;
    put_be32(cdb + 2, sector);
    cdb[7] = (uint8_t)(count >> 8);
    cdb[8] = (uint8_t)(count & 0xFFu);
    if (usb_msc_command(cdb, 10, true, buf, len) != 0)
        return -1;
    PF->add(out, buf, (int)len);
    return 0;
}

static int usb_msc_write_sectors(uint32_t sector, uint32_t count,
        const void* data, int32_t data_len) {
    uint8_t cdb[10];
    uint32_t len = count * USB_MSC_SECTOR_SIZE;

    if (data_len < 0 || (uint32_t)data_len < len)
        return -1;
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_OPCODE_WRITE10;
    put_be32(cdb + 2, sector);
    cdb[7] = (uint8_t)(count >> 8);
    cdb[8] = (uint8_t)(count & 0xFFu);
    return usb_msc_command(cdb, 10, false, (void*)data, len);
}

int bsp_usb_msc_cntl(vdevice_t* vdev, int from_pid, int cmd,
        proto_t* in, proto_t* out) {
    (void)vdev;
    (void)from_pid;
    switch (cmd) {
    case USBMSC_CMD_INFO:
        PF->addi(out, _msc.ready ? 1 : 0);
        PF->addi(out, _msc.sector_count);
        PF->addi(out, _msc.sector_size);
        return 0;
    case USBMSC_CMD_READ: {
        uint32_t sector = (uint32_t)proto_read_int(in);
        uint32_t count = (uint32_t)proto_read_int(in);
        if (!_msc.ready || count == 0 || count > USBMSC_MAX_SECTORS ||
                sector + count > _msc.sector_count)
            return -1;
        return usb_msc_read_sectors(sector, count, out);
    }
    case USBMSC_CMD_WRITE: {
        uint32_t sector = (uint32_t)proto_read_int(in);
        uint32_t count = (uint32_t)proto_read_int(in);
        int32_t sz = 0;
        void* data = proto_read(in, &sz);
        if (!_msc.ready || count == 0 || count > USBMSC_MAX_SECTORS ||
                sector + count > _msc.sector_count || data == NULL)
            return -1;
        return usb_msc_write_sectors(sector, count, data, sz);
    }
    case USBMSC_CMD_FLUSH:
        if (!_msc.ready)
            return 0;
        return (usb_msc_sync_cache() == 0) ? 0 : -1;
    default:
        return -1;
    }
}

int bsp_usb_bt_probe(bsp_usb_dev_t* dev, uint16_t vid, uint16_t pid,
        const uint8_t* cfg, int cfg_len) {
    (void)dev; (void)vid; (void)pid; (void)cfg; (void)cfg_len;
    return -1;
}

void bsp_usb_bt_detach(bsp_usb_dev_t* dev) {
    (void)dev;
}

bool bsp_usb_bt_attached(bsp_usb_dev_t* dev) {
    (void)dev;
    return false;
}

int bsp_usb_bt_cntl(vdevice_t* vdev, int from_pid, int cmd,
        proto_t* in, proto_t* out) {
    (void)vdev; (void)from_pid; (void)cmd; (void)in; (void)out;
    return -1;
}
