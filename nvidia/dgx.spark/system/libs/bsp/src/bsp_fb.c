#include <stdint.h>
#include <string.h>
#include <bsp/bsp_fb.h>
#include <ewoksys/klog.h>
#include <ewoksys/sys.h>
#include <ewoksys/syscall.h>
#include <sysinfo.h>
#include <qcom8gen3_platform.h>

/*
 * DGX Spark GOP framebuffer hand-off.
 *
 * The UEFI loader adopts the GOP linear framebuffer and publishes its
 * physical base/geometry in the shared platform_data block.  user space maps
 * the scan-out by itself through SYS_MEM_MAP_NOCACHE (root driver), matching
 * the Orin/raspix displayd contract; pixel writes go straight to DRAM
 * without cache aliasing.  Headless boots publish phy_base=0.
 */

#define DGX_FB_VA 0x50000000ULL

static disp_info_t _fbinfo;

disp_info_t* bsp_get_fbinfo(void) {
    return &_fbinfo;
}

int32_t bsp_fb_init(uint32_t w, uint32_t h, uint32_t dep) {
    sys_info_t sysinfo;
    if (sys_get_sys_info(&sysinfo) != 0) {
        klog("dgx fb: SYS_GET_SYS_INFO failed\n");
        return -1;
    }

    const qcom8gen3_platform_data_t* pd =
        (const qcom8gen3_platform_data_t*)sysinfo.platform_data;

    if (pd == NULL || pd->fb.phy_base == 0 || pd->fb.width == 0 ||
            pd->fb.height == 0 || pd->fb.pitch == 0) {
        /* Headless boot (no GOP handoff): back the display with a RAM
         * framebuffer so xwin/EGL/Vulkan apps can still render offscreen. */
        uint32_t fbw = (w > 0) ? w : 1024u;
        uint32_t fbh = (h > 0) ? h : 768u;
        uint32_t pitch = fbw * 4u;
        uint32_t bytes = pitch * fbh;
        uint32_t alloc = (bytes + 4095u) & ~4095u;
        ewokos_addr_t va = syscall1(SYS_DMA_ALLOC, (ewokos_addr_t)alloc);
        ewokos_addr_t phy = 0;
        if (va != 0)
            phy = syscall1(SYS_DMA_PHY_ADDR, va);
        if (va == 0 || phy == 0) {
            klog("dgx fb: headless RAM framebuffer alloc failed\n");
            return -1;
        }
        memset((void *)(uintptr_t)va, 0, bytes);
        memset(&_fbinfo, 0, sizeof(_fbinfo));
        _fbinfo.pointer = (uint32_t *)(uintptr_t)va;
        _fbinfo.size = bytes;
        _fbinfo.size_max = alloc;
        _fbinfo.width = fbw;
        _fbinfo.height = fbh;
        _fbinfo.vwidth = fbw;
        _fbinfo.vheight = fbh;
        _fbinfo.depth = 32;
        _fbinfo.pitch = pitch;
        _fbinfo.dma_id = -1;
        _fbinfo.phy_base = phy;
        _fbinfo.bus_base = phy;
        klog("dgx fb: headless RAM framebuffer %ux%u va=0x%llx pa=0x%llx\n",
                fbw, fbh, (unsigned long long)va, (unsigned long long)phy);
        return 0;
    }

    uint64_t bytes64 = (uint64_t)pd->fb.pitch * pd->fb.height;
    uint64_t map_bytes64 = (bytes64 + 4095u) & ~4095ULL;
    if (bytes64 == 0 || map_bytes64 > UINT32_MAX) {
        klog("dgx fb: GOP mapping too large: %llu bytes\n",
                (unsigned long long)bytes64);
        return -1;
    }
    uint32_t bytes = (uint32_t)bytes64;
    uint32_t bytes_max = (uint32_t)map_bytes64;

    memset(&_fbinfo, 0, sizeof(_fbinfo));
    _fbinfo.pointer = DGX_FB_VA;
    _fbinfo.size = bytes;
    _fbinfo.size_max = bytes_max;
    _fbinfo.width = pd->fb.width;
    _fbinfo.height = pd->fb.height;
    _fbinfo.vwidth = pd->fb.width;
    _fbinfo.vheight = pd->fb.height;
    _fbinfo.depth = pd->fb.bpp;
    _fbinfo.pitch = pd->fb.pitch;
    _fbinfo.dma_id = -1;
    _fbinfo.phy_base = pd->fb.phy_base;
    _fbinfo.bus_base = pd->fb.phy_base;

    ewokos_addr_t mapped = syscall3(SYS_MEM_MAP_NOCACHE,
            (ewokos_addr_t)DGX_FB_VA,
            (ewokos_addr_t)pd->fb.phy_base,
            (ewokos_addr_t)bytes_max);
    if (mapped != (ewokos_addr_t)DGX_FB_VA) {
        klog("dgx fb: SYS_MEM_MAP_NOCACHE failed pa=0x%llx size=%u ret=0x%llx\n",
                (unsigned long long)pd->fb.phy_base, bytes_max,
                (unsigned long long)mapped);
        memset(&_fbinfo, 0, sizeof(_fbinfo));
        return -1;
    }

    klog("dgx fb: mapped pa=0x%llx va=0x%llx %ux%u bpp=%u pitch=%u format=%u size=%u\n",
            (unsigned long long)pd->fb.phy_base,
            (unsigned long long)DGX_FB_VA, pd->fb.width, pd->fb.height,
            pd->fb.bpp, pd->fb.pitch, pd->fb.format, bytes);

    (void)w;
    (void)h;
    (void)dep;
    return 0;
}
