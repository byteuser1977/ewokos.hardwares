#include <stdint.h>
#include <string.h>
#include <ewoksys/syscall.h>
#include <dgx_spark.h>
#include <bsp/bsp_nvme.h>

/*
 * DGX Spark NVMe block backend.
 *
 * The kernel owns the Samsung NVMe controller (it also drives the persistent
 * SPARK.LOG writer), so user space talks to it through CAP_ROOT-gated
 * SYS_PLATFORM_CTL NVMe ops instead of re-initialising the controller on its
 * own.  Bounce buffers and namespace bounds live in the kernel.
 */

static ewokos_addr_t pctl(uint32_t op, ewokos_addr_t arg, ewokos_addr_t size) {
    return syscall3(SYS_PLATFORM_CTL, op, arg, size);
}

static uint64_t _block_count;
static uint32_t _block_size = 512;

int bsp_nvme_init(void) {
    dgx_nvme_info_t info;
    memset(&info, 0, sizeof(info));
    if (pctl(DGX_PLATFORM_NVME_INFO, (ewokos_addr_t)&info, sizeof(info)) != 0 ||
            !info.present || info.sectors == 0 || info.block_size == 0)
        return -1;
    _block_count = info.sectors;
    _block_size = info.block_size;
    return 0;
}

int bsp_nvme_last_init_stage(void) {
    return 0;
}

uint32_t bsp_nvme_last_cc(void) {
    return 0;
}

uint32_t bsp_nvme_last_csts(void) {
    return 0;
}

static int32_t nvme_io(uint64_t start_lba, void* buf, uint32_t count,
        uint32_t op) {
    if (buf == NULL || count == 0)
        return -1;
    dgx_nvme_req_t req;
    memset(&req, 0, sizeof(req));
    req.lba = start_lba;
    req.buf = (uint64_t)(uintptr_t)buf;
    req.sectors = count;
    if (pctl(op, (ewokos_addr_t)&req, sizeof(req)) != 0)
        return -1;
    return (int32_t)req.status;
}

int32_t bsp_nvme_read(uint64_t start_lba, void* buf, uint32_t count) {
    return nvme_io(start_lba, buf, count, DGX_PLATFORM_NVME_READ);
}

int32_t bsp_nvme_write(uint64_t start_lba, const void* buf, uint32_t count) {
    return nvme_io(start_lba, (void*)buf, count, DGX_PLATFORM_NVME_WRITE);
}

uint64_t bsp_nvme_get_block_count(void) {
    return _block_count;
}

uint32_t bsp_nvme_get_block_size(void) {
    return _block_size;
}

int32_t bsp_nvme_flush(void) {
    return pctl(DGX_PLATFORM_NVME_FLUSH, 0, 0) == 0 ? 0 : -1;
}

int32_t bsp_nvme_read_phys(uint64_t start_lba, void* buf, uint64_t buf_phys,
        uint32_t count) {
    (void)start_lba; (void)buf; (void)buf_phys; (void)count;
    return -1;
}

int32_t bsp_nvme_write_phys(uint64_t start_lba, const void* buf,
        uint64_t buf_phys, uint32_t count) {
    (void)start_lba; (void)buf; (void)buf_phys; (void)count;
    return -1;
}

int32_t bsp_nvme_read_sg(const bsp_nvme_sg_t* segs, uint32_t nseg) {
    (void)segs; (void)nseg;
    return -1;
}

uint32_t bsp_nvme_caps(void) {
    return 0;
}
