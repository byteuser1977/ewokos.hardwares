#include <bsp/bsp_sd.h>

/* No SD/eMMC backend on this board: init boots from the UEFI boot RAMFS
 * through bsp_bootfs and persistent storage is the platform NVMe service. */
int bsp_sd_init(void) {
    return -1;
}

int bsp_sd_init_physical(void) {
    return -1;
}
