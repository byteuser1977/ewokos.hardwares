#ifndef BSP_M4_GPU_H
#define BSP_M4_GPU_H
/* Shared GPU serialization between the 2D and 3D back ends. */
int bsp_m4_gpu_lock(void);
void bsp_m4_gpu_unlock(void);
#endif
