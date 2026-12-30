/*
 * dgx_kuda_bsp.h - GB10 (Blackwell, sm_121) KUDA device model and cubin image
 * entry points for the DGX Spark BSP.
 */
#ifndef DGX_KUDA_BSP_H
#define DGX_KUDA_BSP_H

#include <kuda.h>
#include <stdint.h>
#include <stddef.h>

#define DGX_KUDA_SM 121
#define DGX_KUDA_SMS 48
#define DGX_KUDA_WARPS_PER_SM 48

CUresult dgx_kuda_device_attr(CUdevice_attribute attrib, int *pi);

/* Parse a cubin into the core's format-neutral kernel table.  upload != 0
 * also loads the image into the /dev/gpu daemon and stores its handle in
 * mod->be_priv. */
CUresult dgx_module_parse(CUmodule mod, const void *image, size_t size_hint,
                          int upload);

#endif /* DGX_KUDA_BSP_H */
