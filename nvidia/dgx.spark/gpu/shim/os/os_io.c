/* EwokOS PCI config + I/O shim for the NVIDIA RM (CAP_ROOT). */
#include "os-interface.h"
#include <string.h>
#include <stdint.h>
#include <ewoksys/syscall.h>
#include <dgx_spark.h>

#define PCI_HANDLE_TAG 0x40000000u

static ewokos_addr_t pctl(uint32_t op, ewokos_addr_t arg, ewokos_addr_t size) {
    return syscall3(SYS_PLATFORM_CTL, op, arg, size);
}

static int cfg_xfer(void *handle, NvU32 offset, NvU32 width, NvU32 *val, int write) {
    uint32_t packed = (uint32_t)(uintptr_t)handle;
    if ((packed & 0xf0000000u) != (PCI_HANDLE_TAG & 0xf0000000u))
        return -1;
    dgx_pci_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.seg = (packed >> 24) & 0x0fu;
    c.bus = (packed >> 16) & 0xffu;
    c.dev = (packed >> 11) & 0x1fu;
    c.fn = (packed >> 8) & 0x7u;
    c.width = (uint8_t)width;
    c.off = offset & 0xfffu;
    if (write) {
        c.val = *val;
        if (pctl(DGX_PLATFORM_PCI_CFG_WRITE, (ewokos_addr_t)&c, sizeof(c)) != 0)
            return -1;
    } else {
        if (pctl(DGX_PLATFORM_PCI_CFG_READ, (ewokos_addr_t)&c, sizeof(c)) != 0)
            return -1;
        *val = c.val;
    }
    return 0;
}

/* Legacy port I/O is unused on ACPI/aarch64; return benign zeros. */
NvU8 os_io_read_byte(NvU32 port) { (void)port; return 0; }
NvU16 os_io_read_word(NvU32 port) { (void)port; return 0; }
NvU32 os_io_read_dword(NvU32 port) { (void)port; return 0; }
void os_io_write_byte(NvU32 port, NvU8 v) { (void)port; (void)v; }
void os_io_write_word(NvU32 port, NvU16 v) { (void)port; (void)v; }
void os_io_write_dword(NvU32 port, NvU32 v) { (void)port; (void)v; }

void *os_pci_init_handle(NvU32 domain, NvU8 bus, NvU8 slot, NvU8 function,
        NvU16 *vendor, NvU16 *device) {
    if (domain > 0x0fu)
        return NULL;
    void *handle = (void *)(uintptr_t)(PCI_HANDLE_TAG | ((domain & 0xffu) << 24) |
            ((NvU32)bus << 16) | ((NvU32)slot << 11) | ((NvU32)function << 8));
    NvU32 id = 0;
    if (cfg_xfer(handle, 0, 4, &id, 0) != 0 || id == 0xffffffffu || id == 0)
        return NULL;
    if (vendor)
        *vendor = (NvU16)(id & 0xffffu);
    if (device)
        *device = (NvU16)(id >> 16);
    return handle;
}

NV_STATUS os_pci_read_byte(void *h, NvU32 off, NvU8 *v) {
    NvU32 x = 0;
    if (!v) return NV_ERR_INVALID_ARGUMENT;
    if (cfg_xfer(h, off, 1, &x, 0) != 0) return NV_ERR_OPERATING_SYSTEM;
    *v = (NvU8)x;
    return NV_OK;
}
NV_STATUS os_pci_read_word(void *h, NvU32 off, NvU16 *v) {
    NvU32 x = 0;
    if (!v) return NV_ERR_INVALID_ARGUMENT;
    if (cfg_xfer(h, off, 2, &x, 0) != 0) return NV_ERR_OPERATING_SYSTEM;
    *v = (NvU16)x;
    return NV_OK;
}
NV_STATUS os_pci_read_dword(void *h, NvU32 off, NvU32 *v) {
    if (!v) return NV_ERR_INVALID_ARGUMENT;
    if (cfg_xfer(h, off, 4, v, 0) != 0) return NV_ERR_OPERATING_SYSTEM;
    return NV_OK;
}
NV_STATUS os_pci_write_byte(void *h, NvU32 off, NvU8 v) {
    NvU32 x = v;
    if (cfg_xfer(h, off, 1, &x, 1) != 0) return NV_ERR_OPERATING_SYSTEM;
    return NV_OK;
}
NV_STATUS os_pci_write_word(void *h, NvU32 off, NvU16 v) {
    NvU32 x = v;
    if (cfg_xfer(h, off, 2, &x, 1) != 0) return NV_ERR_OPERATING_SYSTEM;
    return NV_OK;
}
NV_STATUS os_pci_write_dword(void *h, NvU32 off, NvU32 v) {
    NvU32 x = v;
    if (cfg_xfer(h, off, 4, &x, 1) != 0) return NV_ERR_OPERATING_SYSTEM;
    return NV_OK;
}
