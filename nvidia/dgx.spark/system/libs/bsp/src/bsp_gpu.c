#include <bsp/bsp_gpu.h>
#include <ewoksys/vdevice.h>
#include <ewoksys/proto.h>
#include <ewoksys/syscall.h>
#include "gpu_dev.h"
#include <string.h>
#include <stdio.h>

int bsp_gpu_get_info(char* buf, uint32_t len) {
    proto_t in, out;
    int r;
    PF->init(&in);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_GET_INFO, &in, &out);
    if (r == 0 && buf != NULL && len > 0) {
        const char* s = proto_read_str(&out);
        if (s != NULL)
            snprintf(buf, len, "%s", s);
        else
            buf[0] = 0;
    }
    PF->clear(&in);
    PF->clear(&out);
    return r;
}

int bsp_gpu_copy_phys(uint64_t dst_pa, uint64_t src_pa, uint64_t size) {
    proto_t in, out;
    int r;
    PF->init(&in);
    PF->addi64(&in, (int64_t)src_pa);
    PF->addi64(&in, (int64_t)dst_pa);
    PF->addi64(&in, (int64_t)size);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_COPY_PHYS, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return r;
}

int bsp_gpu_copy_rect_phys(uint64_t dst_pa, uint32_t dst_pitch, uint64_t src_pa,
        uint32_t src_pitch, uint32_t width_bytes, uint32_t height) {
    proto_t in, out;
    int r;
    PF->init(&in);
    PF->addi64(&in, (int64_t)src_pa);
    PF->addi64(&in, (int64_t)dst_pa);
    PF->addi64(&in, (int64_t)dst_pitch);
    PF->addi64(&in, (int64_t)src_pitch);
    PF->addi64(&in, (int64_t)width_bytes);
    PF->addi64(&in, (int64_t)height);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_COPY_RECT_PHYS, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return r;
}

int bsp_gpu_fill_phys(uint64_t dst_pa, uint32_t value, uint64_t size) {
    proto_t in, out;
    int r;
    PF->init(&in);
    PF->addi64(&in, (int64_t)dst_pa);
    PF->addi64(&in, (int64_t)value);
    PF->addi64(&in, (int64_t)size);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_FILL_PHYS, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return r;
}

void* bsp_gpu_dma_alloc(uint32_t size, uint64_t* pa) {
    ewokos_addr_t va = syscall1(SYS_DMA_ALLOC, size);
    if (va == 0)
        return NULL;
    if (pa != NULL) {
        ewokos_addr_t p = syscall1(SYS_DMA_PHY_ADDR, va);
        if (p == 0) {
            syscall1(SYS_DMA_FREE, va);
            return NULL;
        }
        *pa = (uint64_t)p;
    }
    return (void*)(uintptr_t)va;
}

void bsp_gpu_dma_free(void* va) {
    if (va != NULL)
        syscall1(SYS_DMA_FREE, (ewokos_addr_t)(uintptr_t)va);
}

int bsp_gpu_mem_alloc(uint64_t size) {
    proto_t in, out;
    int r;
    PF->init(&in);
    PF->addi64(&in, (int64_t)size);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_MEM_ALLOC, &in, &out);
    if (r == 0)
        r = proto_read_int(&out);
    else
        r = -1;
    PF->clear(&in);
    PF->clear(&out);
    return r;
}

int bsp_gpu_mem_free(int id) {
    proto_t in, out;
    int r;
    PF->init(&in);
    PF->addi64(&in, (int64_t)id);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_MEM_FREE, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return r;
}

int bsp_gpu_mem_upload(int id, uint32_t off, uint64_t src_phys, uint32_t len) {
    proto_t in, out;
    int r;
    PF->init(&in);
    PF->addi64(&in, (int64_t)id);
    PF->addi64(&in, (int64_t)off);
    PF->addi64(&in, (int64_t)src_phys);
    PF->addi64(&in, (int64_t)len);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_MEM_UPLOAD, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return r;
}

int bsp_gpu_mem_download(int id, uint32_t off, uint64_t dst_phys, uint32_t len) {
    proto_t in, out;
    int r;
    PF->init(&in);
    PF->addi64(&in, (int64_t)id);
    PF->addi64(&in, (int64_t)off);
    PF->addi64(&in, (int64_t)dst_phys);
    PF->addi64(&in, (int64_t)len);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_MEM_DOWNLOAD, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return r;
}

int bsp_gpu_prog_load(const void* cubin, uint32_t size) {
    proto_t in, out;
    int r;
    if (cubin == NULL || size == 0)
        return -1;
    PF->init(&in);
    PF->add(&in, cubin, size);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_PROG_LOAD, &in, &out);
    if (r == 0)
        r = proto_read_int(&out);
    else
        r = -1;
    PF->clear(&in);
    PF->clear(&out);
    return r;
}

int bsp_gpu_prog_free(int handle) {
    proto_t in, out;
    int r;
    PF->init(&in);
    PF->addi64(&in, (int64_t)handle);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_PROG_FREE, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return r;
}

int bsp_gpu_kernel_find(int handle, const char* name) {
    proto_t in, out;
    int r;
    if (name == NULL)
        return -1;
    PF->init(&in);
    PF->addi64(&in, (int64_t)handle);
    PF->adds(&in, name);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_KERNEL_FIND, &in, &out);
    if (r == 0)
        r = proto_read_int(&out);
    else
        r = -1;
    PF->clear(&in);
    PF->clear(&out);
    return r;
}

int bsp_gpu_compute(int prog, int kernel, const uint32_t grid[3],
        const uint32_t block[3], int nargs, const uint64_t* argv) {
    proto_t in, out;
    int r, i;
    if (grid == NULL || block == NULL || nargs < 0 || nargs > 32 ||
        (nargs > 0 && argv == NULL))
        return -1;
    PF->init(&in);
    PF->addi64(&in, (int64_t)prog);
    PF->addi64(&in, (int64_t)kernel);
    for (i = 0; i < 3; i++)
        PF->addi64(&in, (int64_t)grid[i]);
    for (i = 0; i < 3; i++)
        PF->addi64(&in, (int64_t)block[i]);
    PF->addi64(&in, (int64_t)nargs);
    for (i = 0; i < nargs; i++)
        PF->addi64(&in, (int64_t)argv[i]);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_COMPUTE, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return r;
}
int bsp_gpu_compute_async(int prog, int kernel, const uint32_t grid[3],
        const uint32_t block[3], int nargs, const uint64_t* argv) {
    proto_t in, out;
    int r, i;
    if (grid == NULL || block == NULL || nargs < 0 || nargs > 32 ||
        (nargs > 0 && argv == NULL))
        return -1;
    PF->init(&in);
    PF->addi64(&in, (int64_t)prog);
    PF->addi64(&in, (int64_t)kernel);
    for (i = 0; i < 3; i++)
        PF->addi64(&in, (int64_t)grid[i]);
    for (i = 0; i < 3; i++)
        PF->addi64(&in, (int64_t)block[i]);
    PF->addi64(&in, (int64_t)nargs);
    for (i = 0; i < nargs; i++)
        PF->addi64(&in, (int64_t)argv[i]);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_COMPUTE_ASYNC, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return r;
}

int bsp_gpu_compute_flush(void) {
    proto_t in, out;
    int r;
    PF->init(&in);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_COMPUTE_FLUSH, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return r;
}


int bsp_gpu_compute_batch(const void* blob, uint32_t len) {
    proto_t in, out;
    int r;
    if (blob == NULL || len == 0)
        return -1;
    PF->init(&in);
    PF->add(&in, blob, (int)len);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_COMPUTE_BATCH, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return r;
}
