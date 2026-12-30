#include <bsp/bsp_init.h>
#include <sysinfo.h>
#include <qcom8gen3_platform.h>

/*
 * DGX Spark boot contract for the shared /sbin/init.
 *
 * The platform data hand-off reuses the qcom8gen3 layout verbatim (GOP
 * framebuffer + boot RAMFS).  The boot profile runs from the RAMFS
 * (rootfs=self) and exposes NVMe/FAT32/ext4 through the platform services.
 */

int bsp_init_has_bootfs(void) {
    return 1;
}

uint32_t bsp_init_boot_source(void) {
    sys_info_t info;
    if (sys_get_sys_info(&info) != 0)
        return BSP_BOOT_SOURCE_UNKNOWN;
    uint32_t src = ((const qcom8gen3_platform_data_t*)info.platform_data)->rd.boot_source;
    switch (src) {
    case QCOM8GEN3_BOOT_SOURCE_SD:   return BSP_BOOT_SOURCE_SD;
    case QCOM8GEN3_BOOT_SOURCE_USB:  return BSP_BOOT_SOURCE_USB;
    case QCOM8GEN3_BOOT_SOURCE_NVME: return BSP_BOOT_SOURCE_NVME;
    case QCOM8GEN3_BOOT_SOURCE_NET:  return BSP_BOOT_SOURCE_NET;
    default:                         return BSP_BOOT_SOURCE_UNKNOWN;
    }
}

const char* bsp_init_driver_dir(void) {
    return "dgx.spark";
}

int bsp_init_early_pcie_owner(void) {
    return 0;
}

const char* bsp_init_serial_driver(void) {
    return "uartd";
}
