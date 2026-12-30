#ifndef GB10_RM_OPS_H
#define GB10_RM_OPS_H
#include "nv.h"

NV_STATUS rm_alloc_mem(nvidia_stack_t *sp, nv_state_t *nv,
        NvHandle hMem, NvU64 size, NvU32 flags, NvU64 *cpuva);
NV_STATUS rm_free_obj(nvidia_stack_t *sp, nv_state_t *nv, NvHandle hObj);
NV_STATUS rm_alloc_obj(nvidia_stack_t *sp, nv_state_t *nv,
        NvHandle hParent, NvHandle hObj, NvU32 hClass,
        void *parms, NvU32 parmsSize);
NV_STATUS rm_do_control(nvidia_stack_t *sp, nv_state_t *nv,
        NvHandle hObj, NvU32 cmd, void *params, NvU32 paramsSize);
NV_STATUS rm_do_map_dma(nvidia_stack_t *sp, nv_state_t *nv,
        NvHandle hVa, NvHandle hMem, NvU64 length, NvU64 *gpu_va);
NV_STATUS rm_do_unmap_dma(nvidia_stack_t *sp, nv_state_t *nv,
        NvHandle hVa, NvHandle hMem, NvU64 gpu_va, NvU64 length);
NV_STATUS rm_free_parent(nvidia_stack_t *sp, nv_state_t *nv,
        NvHandle hParent, NvHandle hObj);
NV_STATUS rm_do_map_memory(nvidia_stack_t *sp, nv_state_t *nv,
        NvHandle hDev, NvHandle hMem, NvU64 length, NvU64 *va);
void print_obj_err(const char *what, NV_STATUS st);

int gpuos_gpu_copy_phys(NvU64 src_pa, NvU64 dst_pa, NvU64 size);

#define GB10_ARG_BUF(id, off) \
    (0x8000000000000000ULL | ((uint64_t)(uint32_t)(id) << 32) | \
     (uint32_t)(off))

int gb10_compute_init(nvidia_stack_t *sp, nv_state_t *nv);
int gb10_prog_load(const void *cubin, uint32_t size);
int gb10_prog_free(int handle);
int gb10_kernel_find(int handle, const char *name);
int gb10_buf_alloc(uint64_t size);
int gb10_buf_free(int id);
void *gb10_buf_cpu(int id);
uint64_t gb10_buf_gva(int id);
int gb10_buf_upload(int id, uint32_t off, uint64_t phys, uint32_t len);
int gb10_buf_download(int id, uint32_t off, uint64_t phys, uint32_t len);
int gb10_compute_launch(int prog, int kernel, const uint32_t grid[3],
        const uint32_t block[3], int nargs, const uint64_t *argv);
int gb10_compute_launch_slot(int prog, int kernel, const uint32_t grid[3],
        const uint32_t block[3], int nargs, const uint64_t *argv);
int gb10_compute_wait(uint32_t payload);

#include "gb10_pgl.h"
uint32_t gb10_pgl_version(void);
int gb10_pgl_init(void);
int gb10_pgl_program_load(const void *blob, uint32_t size);
int gb10_pgl_program_free(int handle);
int gb10_pgl_clear(const gpu_pgl_clear_req_t *r);
int gb10_pgl_draw(const gpu_pgl_draw_req_t *r);
int gb10_pgl_cl_dispatch(const gpu_cl_dispatch_req_t *r);
int gb10_pgl_scale_to(const gpu_scale_req_t *r);

#endif
