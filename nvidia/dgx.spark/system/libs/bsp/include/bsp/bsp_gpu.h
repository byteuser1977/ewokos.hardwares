#ifndef BSP_GPU_H
#define BSP_GPU_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
int bsp_gpu_get_info(char* buf, uint32_t len);
int bsp_gpu_copy_phys(uint64_t dst_pa, uint64_t src_pa, uint64_t size);
int bsp_gpu_copy_rect_phys(uint64_t dst_pa, uint32_t dst_pitch, uint64_t src_pa, uint32_t src_pitch, uint32_t width_bytes, uint32_t height);
int bsp_gpu_fill_phys(uint64_t dst_pa, uint32_t value, uint64_t size);
void* bsp_gpu_dma_alloc(uint32_t size, uint64_t* pa);
void bsp_gpu_dma_free(void* va);
int bsp_gpu_mem_alloc(uint64_t size);
int bsp_gpu_mem_free(int id);
int bsp_gpu_mem_upload(int id, uint32_t off, uint64_t src_phys, uint32_t len);
int bsp_gpu_mem_download(int id, uint32_t off, uint64_t dst_phys, uint32_t len);
int bsp_gpu_prog_load(const void* cubin, uint32_t size);
int bsp_gpu_prog_free(int handle);
int bsp_gpu_kernel_find(int handle, const char* name);
int bsp_gpu_compute(int prog, int kernel, const uint32_t grid[3],
        const uint32_t block[3], int nargs, const uint64_t* argv);
int bsp_gpu_compute_async(int prog, int kernel, const uint32_t grid[3],
        const uint32_t block[3], int nargs, const uint64_t* argv);
int bsp_gpu_compute_flush(void);
int bsp_gpu_compute_batch(const void* blob, uint32_t len);
#ifdef __cplusplus
}
#endif
#endif
