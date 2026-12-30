/*
 * image.c - sm_121 cubin loading for the DGX Spark KUDA BSP.
 *
 * Parsing is shared with the machine-independent cubin reader; the hardware
 * path uploads the image into /dev/gpu (gpud holds the GSP-RM state).
 */
#include "internal.h"
#include "cubin.h"
#include "dgx_kuda_bsp.h"
#include "bsp/bsp_gpu.h"
#include <stdlib.h>
#include <string.h>

struct dgx_module {
    int handle;
};

CUresult dgx_module_parse(CUmodule mod, const void *image, size_t size_hint,
                          int upload)
{
    size_t size = cubin_image_size(image, size_hint);
    if (size == 0)
        return KUDA_ERROR_INVALID_IMAGE;
    uint8_t *copy = (uint8_t *)malloc(size);
    if (!copy)
        return KUDA_ERROR_OUT_OF_MEMORY;
    memcpy(copy, image, size);

    struct cubin_image img;
    memset(&img, 0, sizeof(img));
    img.data = copy;
    img.size = size;
    int prc = cubin_parse(&img, copy, size);
    if (prc != KUBIN_OK) {
        free(copy);
        return KUDA_ERROR_INVALID_IMAGE;
    }
    if (img.sm / 10 != DGX_KUDA_SM / 10) {
        free(copy);
        return KUDA_ERROR_NO_BINARY_FOR_GPU;
    }
    if (cubin_needs_relocation(&img)) {
        free(copy);
        return KUDA_ERROR_NOT_SUPPORTED;
    }
    if (img.nkernels > KUDA_MAX_KERNELS) {
        free(copy);
        return KUDA_ERROR_INVALID_IMAGE;
    }

    mod->image_copy = copy;
    mod->image_size = size;
    mod->arch = img.sm;
    mod->nkernels = img.nkernels;
    for (int i = 0; i < img.nkernels; i++) {
        const struct cubin_kernel *k = &img.kernels[i];
        struct kuda_kernel_info *ki = &mod->kernels[i];
        strncpy(ki->name, k->name, KUDA_NAME_MAX - 1);
        ki->name[KUDA_NAME_MAX - 1] = '\0';
        ki->nparams = k->nparams;
        for (unsigned p = 0; p < k->nparams; p++) {
            ki->params[p].ordinal = k->params[p].ordinal;
            ki->params[p].offset = k->params[p].offset;
            ki->params[p].size = k->params[p].size;
        }
        ki->param_base = k->param_base;
        ki->param_total = k->param_total;
        ki->shared_size = k->shared_size;
        ki->frame_size = k->frame_size;
        ki->reg_count = k->reg_count;
        ki->cbank0_size = k->cbank[0].size;
    }

    if (upload) {
        int h = bsp_gpu_prog_load(copy, (uint32_t)size);
        if (h < 0) {
            free(copy);
            mod->image_copy = NULL;
            return KUDA_ERROR_UNKNOWN;
        }
        struct dgx_module *dm = (struct dgx_module *)malloc(sizeof(*dm));
        if (!dm) {
            bsp_gpu_prog_free(h);
            free(copy);
            mod->image_copy = NULL;
            return KUDA_ERROR_OUT_OF_MEMORY;
        }
        dm->handle = h;
        mod->be_priv = dm;
    }
    return KUDA_SUCCESS;
}

CUresult kuda_sim_module_load_image(CUmodule mod, const void *image,
                                    size_t size_hint)
{
    return dgx_module_parse(mod, image, size_hint, 0);
}

int kuda_sim_arch_ok(int arch)
{
    return arch / 10 == DGX_KUDA_SM / 10;
}
