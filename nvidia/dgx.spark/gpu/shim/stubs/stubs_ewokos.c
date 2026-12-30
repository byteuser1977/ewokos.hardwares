/* Missing RM host hooks for the EwokOS single-process bring-up. */
#include "gpuos_host.h"
#include "nv.h"
#include "os/os.h"
#include <string.h>

nv_file_private_t *NV_API_CALL nv_get_file_private(NvS32 fd, NvBool b, void **priv)
{
    (void)fd; (void)b;
    if (priv) *priv = NULL;
    return NULL;
}
void NV_API_CALL nv_put_file_private(void *p) { (void)p; }

NV_STATUS NV_API_CALL nv_add_mapping_context_to_file(nv_state_t *nv,
        nv_usermap_access_params_t *params, NvU32 flags, void *file, NvU64 offset,
        NvU32 size)
{
    (void)nv; (void)params; (void)flags; (void)file; (void)offset; (void)size;
    return NV_ERR_NOT_SUPPORTED;
}
NV_STATUS NV_API_CALL nv_check_usermap_access_params(nv_state_t *nv,
        const nv_usermap_access_params_t *params)
{
    (void)nv; (void)params;
    return NV_OK;
}
NV_STATUS NV_API_CALL nv_dma_map_non_pci_peer(nv_dma_device_t *dev,
        NvU64 page_count, NvU64 *dma_addresses)
{
    (void)dev; (void)page_count; (void)dma_addresses;
    return NV_ERR_NOT_SUPPORTED;
}
NV_STATUS NV_API_CALL os_match_mmap_offset(void *p, NvU64 offset, NvU64 *match)
{
    (void)p; (void)offset; (void)match;
    return NV_ERR_NOT_SUPPORTED;
}
NV_STATUS NV_API_CALL os_open_temporary_file(void **file)
{
    (void)file;
    return NV_ERR_NOT_SUPPORTED;
}
NV_STATUS NV_API_CALL nv_set_primary_vga_status(nv_state_t *nv)
{
    (void)nv;
    return NV_OK;
}
char *NV_API_CALL nvswitch_os_strncpy(char *dst, const char *src, NvU64 size)
{
    if (!dst || size == 0) return dst;
    size_t i = 0;
    for (; i + 1 < (size_t)size && src[i]; i++)
        dst[i] = src[i];
    for (; i < (size_t)size; i++)
        dst[i] = 0;
    return dst;
}
int gpuos_gfx_available(void) { return 0; }
