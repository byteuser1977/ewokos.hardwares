/* Apple M4 has no USB Bluetooth HCI claim in this bring-up stage. */
#include <bsp/bsp_usb.h>
#include <ewoksys/usbhci.h>

int bsp_usb_bt_probe(bsp_usb_dev_t* dev, uint16_t vid, uint16_t pid,
        const uint8_t* cfg, int cfg_len) {
    (void)dev; (void)vid; (void)pid; (void)cfg; (void)cfg_len;
    return -1;
}
void bsp_usb_bt_detach(bsp_usb_dev_t* dev) { (void)dev; }
bool bsp_usb_bt_attached(bsp_usb_dev_t* dev) { (void)dev; return false; }
int bsp_usb_bt_cntl(vdevice_t* vdev, int from_pid, int cmd,
        proto_t* in, proto_t* out) {
    (void)vdev; (void)from_pid; (void)cmd; (void)in; (void)out;
    return -1;
}
void bsp_usb_bt_poll(void) {}
void bsp_usb_bt_reset(void) {}
