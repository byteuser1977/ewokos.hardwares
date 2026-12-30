/* EwokOS firmware provider for RM: loads the GB10 GSP-RM blob into
 * identity-mapped DMA memory from /firmware/gsp_ga10x.bin. */
#include "gpuos_host.h"
#include "nv-firmware.h"
#include "nv.h"
#include "os/os.h"
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>

extern int nv_printf(unsigned int level, const char *fmt, ...);

#ifndef GPUOS_GSP_FW_SIZE
#define GPUOS_GSP_FW_SIZE 74942448u
#endif
#define GPUOS_FW_PATH "/firmware/gsp_ga10x.bin"

static const void *g_fw_buf;
static NvU32 g_fw_size;

static int load_fw(void)
{
    if (g_fw_buf && g_fw_size)
        return 0;
    const NvU32 size = GPUOS_GSP_FW_SIZE;
    NvU32 pages = (size + 4095u) / 4096u;
    void *buf = gpuos_alloc_pages(pages);
    if (!buf) {
        nv_printf(0, "[gpud] fw: page alloc failed (%u bytes)\n", size);
        return -1;
    }
    int fd = open(GPUOS_FW_PATH, O_RDONLY);
    if (fd < 0) {
        nv_printf(0, "[gpud] fw: open %s failed (%d)\n", GPUOS_FW_PATH, fd);
        gpuos_free_pages(buf, pages);
        return -1;
    }
    NvU32 off = 0;
    while (off < size) {
        NvU32 left = size - off;
        NvU32 chunk = left > (1u << 20) ? (1u << 20) : left;
        int n = (int)read(fd, (uint8_t *)buf + off, chunk);
        if (n <= 0)
            break;
        off += (NvU32)n;
    }
    close(fd);
    if (off != size) {
        nv_printf(0, "[gpud] fw: short read %u/%u\n", off, size);
        gpuos_free_pages(buf, pages);
        return -1;
    }
    g_fw_buf = buf;
    g_fw_size = size;
    nv_printf(0, "[gpud] fw: loaded %u bytes from %s\n", size, GPUOS_FW_PATH);
    return 0;
}

const void *nv_get_firmware(nv_state_t *nv, nv_firmware_type_t fw_type,
        nv_firmware_chip_family_t fw_chip_family, const void **fw_buf,
        NvU32 *fw_size)
{
    (void)nv;
    (void)fw_chip_family;
    if (fw_type == NV_FIRMWARE_TYPE_GSP) {
        if (load_fw() != 0) {
            *fw_buf = NULL;
            *fw_size = 0;
            return NULL;
        }
        *fw_buf = g_fw_buf;
        *fw_size = g_fw_size;
        nv_printf(0, "[gpud] nv_get_firmware: GSP %u bytes\n", g_fw_size);
        return g_fw_buf;
    }
    *fw_buf = NULL;
    *fw_size = 0;
    return NULL;
}

void nv_put_firmware(const void *fw_handle)
{
    (void)fw_handle;
}
