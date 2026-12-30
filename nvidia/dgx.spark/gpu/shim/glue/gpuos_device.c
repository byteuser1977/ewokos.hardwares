/* EwokOS GPU adapter bring-up for DGX Spark GB10 (iGPU, BAR0 only). */
#include "gpuos_host.h"
#include "nv.h"
#include "os/os.h"
#include "nv-kernel-rmapi-ops.h"
#include "class/cl003e.h"
#include "class/cl0070.h"
#include "ctrl/ctrl2080/ctrl2080gsp.h"
#include <string.h>

extern NvBool rm_init_private_state(nvidia_stack_t *, nv_state_t *);
extern NvBool rm_init_adapter(nvidia_stack_t *, nv_state_t *);
extern NV_STATUS rm_ref_dynamic_power(nvidia_stack_t *, nv_state_t *,
        nv_dynamic_power_mode_t);
extern void rm_unref_dynamic_power(nvidia_stack_t *, nv_state_t *,
        nv_dynamic_power_mode_t);
extern const NvU8 *rm_get_gpu_uuid_raw(nvidia_stack_t *, nv_state_t *);
extern void rm_request_dnotifier_state(nvidia_stack_t *, nv_state_t *);
extern void gpuos_gpu_poll_register(nvidia_stack_t *, nv_state_t *);
extern int nv_printf(unsigned int level, const char *fmt, ...);
extern void rm_kernel_rmapi_op(nvidia_stack_t *, void *);
extern void gpuos_rm_channel_test(nvidia_stack_t *, nv_state_t *);
extern void gpuos_rm_ce_copy_test(nvidia_stack_t *, nv_state_t *);
extern int gpuos_rm_compute_test(nvidia_stack_t *, nv_state_t *);
extern int gpuos_gpu_service_init(nvidia_stack_t *, nv_state_t *);
extern int gpuos_gpu_service_selftest(void);
extern int gpuos_gpu_fill_smoke(NvU64, NvU64, NvU32);

int gpuos_gpu_init_adapter(nvidia_stack_t *sp, unsigned char domain,
        unsigned char bus, unsigned char slot, unsigned char func)
{
    NvU16 vendor = 0, device = 0, cmd = 0;
    NvU32 subsys = 0, bar0lo = 0, bar0hi = 0;
    NvU64 bar0;
    nv_state_t *nv;
    unsigned int i;

    void *h = os_pci_init_handle(domain, bus, slot, func, &vendor, &device);
    if (!h || vendor != 0x10de) {
        nv_printf(0, "[gpud] init_adapter: no NVIDIA GPU at %x:%02x:%02x.%x\n",
                domain, bus, slot, func);
        return -1;
    }
    nv_printf(0, "[gpud] init_adapter: %04x:%04x at %x:%02x:%02x.%x\n",
            vendor, device, domain, bus, slot, func);

    nv = gpuos_alloc(sizeof(*nv));
    if (!nv) {
        nv_printf(0, "[gpud] init_adapter: nv_state alloc failed\n");
        return -1;
    }
    for (i = 0; i < sizeof(*nv); i++)
        ((char *)nv)[i] = 0;

    nv->pci_info.domain = domain;
    nv->pci_info.bus = bus;
    nv->pci_info.slot = slot;
    nv->pci_info.function = func;
    nv->pci_info.vendor_id = vendor;
    nv->pci_info.device_id = device;
    os_pci_read_dword(h, 0x2C, &subsys);
    nv->subsystem_vendor = (NvU16)(subsys & 0xFFFF);
    nv->subsystem_id = (NvU16)(subsys >> 16);

    /* Enable memory decode + bus master. */
    os_pci_read_word(h, 0x04, &cmd);
    NV_STATUS pci_st = os_pci_write_word(h, 0x04, (NvU16)(cmd | 0x6));
    { NvU16 cmd2 = 0; os_pci_read_word(h, 0x04, &cmd2);
      nv_printf(0, "[gpud] pci cmd 0x%x -> 0x%x (write st 0x%x)\n", cmd, cmd2, pci_st); }

    os_pci_read_dword(h, 0x10, &bar0lo);
    if (((bar0lo >> 1) & 0x3) == 0x2)
        os_pci_read_dword(h, 0x14, &bar0hi);
    if ((bar0lo & 1u) || bar0lo == 0xffffffffu) {
        nv_printf(0, "[gpud] init_adapter: bad BAR0 0x%08x\n", bar0lo);
        return -1;
    }
    bar0 = ((NvU64)bar0hi << 32) | (NvU64)(bar0lo & ~0xFu);

    nv->bars[NV_GPU_BAR_INDEX_REGS].cpu_address = bar0;
    nv->bars[NV_GPU_BAR_INDEX_REGS].size = 0x4000000ULL; /* 64 MiB */
    nv->bars[NV_GPU_BAR_INDEX_REGS].offset = 0x10;
    /* GB10 is an iGPU with zero FB BAR; RM detects zero-fb via nv->fb->size. */
    nv->bars[NV_GPU_BAR_INDEX_FB].cpu_address = 0;
    nv->bars[NV_GPU_BAR_INDEX_FB].size = 0;
    nv->bars[NV_GPU_BAR_INDEX_FB].offset = 0x14;
    nv->bars[NV_GPU_BAR_INDEX_IMEM].cpu_address = 0;
    nv->bars[NV_GPU_BAR_INDEX_IMEM].size = 0;
    nv->bars[NV_GPU_BAR_INDEX_IMEM].offset = 0x1c;
    nv->regs = &nv->bars[NV_GPU_BAR_INDEX_REGS];
    nv->fb = &nv->bars[NV_GPU_BAR_INDEX_FB];

    for (i = 0; i < NVRM_PCICFG_NUM_DWORDS; i++)
        os_pci_read_dword(h, i * 4, &nv->pci_cfg_space[i]);
    { NvU32 a=0,b=0,c=0,d=0,e=0,f=0;
      os_pci_read_dword(h, 0x2e0, &a); os_pci_read_dword(h, 0x2e4, &b);
      os_pci_read_dword(h, 0x2e8, &c); os_pci_read_dword(h, 0x2ec, &d);
      os_pci_read_dword(h, 0x60, &e); os_pci_read_dword(h, 0x68, &f);
      nv_printf(0, "[gpud] pci ext ats=%08x/%08x pasid=%08x/%08x devctl=%08x devctl2=%08x\n", a,b,c,d,e,f);
      if ((b & 0x80000000u) == 0) { b |= 0x80000000u; os_pci_write_dword(h, 0x2e4, b); }
      if ((d & 0x00010000u) == 0) { d |= 0x00010000u; os_pci_write_dword(h, 0x2ec, d); }
      { NvU32 b2=0,d2=0; os_pci_read_dword(h,0x2e4,&b2); os_pci_read_dword(h,0x2ec,&d2);
        nv_printf(0, "[gpud] pci ats/pasid after: ats=%08x pasid=%08x\n", b2, d2); } }

    nv->handle = h;
    nv->ats_support = NV_TRUE;
    nv->dma_mask = 0xFFFFFFFFFFFFFFFFULL;
    nv->request_firmware = NV_TRUE;
    nv->request_fw_client_rm = NV_TRUE;
    nv->allow_fallback_to_monolithic_rm = NV_FALSE;

    nv_printf(0, "[gpud] BAR0=0x%llx (64MiB), pci cfg saved, init private state\n",
            (unsigned long long)bar0);
    if (!rm_init_private_state(sp, nv)) {
        nv_printf(0, "[gpud] rm_init_private_state FAILED\n");
        return -1;
    }
    nv_printf(0, "[gpud] rm_init_private_state ok\n");

    gpuos_gpu_poll_register(sp, nv);
    (void)rm_ref_dynamic_power(sp, nv, NV_DYNAMIC_PM_COARSE);

    nv_printf(0, "[gpud] calling rm_init_adapter...\n");
    if (!rm_init_adapter(sp, nv)) {
        nv_printf(0, "[gpud] rm_init_adapter FAILED\n");
        return -1;
    }
    nv_printf(0, "[gpud] *** rm_init_adapter SUCCEEDED ***\n");

    {
        const NvU8 *uuid = rm_get_gpu_uuid_raw(sp, nv);
        char ub[40];
        unsigned int ul = 0;
        static const char hx[] = "0123456789abcdef";
        if (uuid) {
            for (i = 0; i < 16 && ul + 2 < sizeof(ub); i++) {
                ub[ul++] = hx[uuid[i] >> 4];
                ub[ul++] = hx[uuid[i] & 0xf];
            }
            ub[ul] = 0;
            nv_printf(0, "[gpud] gpu uuid=%s\n", ub);
        } else {
            nv_printf(0, "[gpud] gpu uuid=NULL\n");
        }
        {
            char fw[64];
            char vb[32];
            NV_STATUS ast;
            const char *dn;
            for (i = 0; i < sizeof(fw); i++) fw[i] = 0;
            for (i = 0; i < sizeof(vb); i++) vb[i] = 0;
            rm_get_firmware_version(sp, nv, fw, sizeof(fw));
            nv_printf(0, "[gpud] gsp firmware version: %s\n", fw);
            rm_get_vbios_version(sp, nv, vb);
            nv_printf(0, "[gpud] vbios version: %s\n", vb);
            ast = rm_get_adapter_status_external(sp, nv);
            nv_printf(0, "[gpud] adapter status external: 0x%x\n", ast);
            dn = rm_get_device_name(0x10de, 0x2e12, 0);
            nv_printf(0, "[gpud] device name: %s\n", dn ? dn : "(null)");
        }
    }
    {
        nvidia_kernel_rmapi_ops_t ops;
        NvHandle hMem = 0x00C0FFEE;
        int pass;
        nv_printf(0, "[gpud] rmapi handles client=%x device=%x subdev=%x\n",
                nv->rmapi.hClient, nv->rmapi.hDevice, nv->rmapi.hSubDevice);
        (void)pass;
        for (i = 0; i < sizeof(ops); i++) ((char *)&ops)[i] = 0;
        ops.op = NV01_ALLOC_MEMORY;
        ops.params.allocMemory64.hRoot = nv->rmapi.hClient;
        ops.params.allocMemory64.hObjectParent = nv->rmapi.hDevice;
        ops.params.allocMemory64.hObjectNew = hMem;
        ops.params.allocMemory64.hClass = NV01_MEMORY_SYSTEM;
        ops.params.allocMemory64.flags = (NvU32)(1u << 19); /* KERNEL_MAPPING_MAP */
        ops.params.allocMemory64.pMemory = NvP64_NULL;
        ops.params.allocMemory64.limit = 0xFFF;
        rm_kernel_rmapi_op(sp, &ops);
        nv_printf(0, "[gpud] sysmem alloc parent=%x status=0x%x mem=%x paddr=%llx lim=%llx\n",
                ops.params.allocMemory64.hObjectParent,
                ops.params.allocMemory64.status,
                ops.params.allocMemory64.hObjectNew,
                (unsigned long long)(uintptr_t)NvP64_VALUE(ops.params.allocMemory64.pMemory),
                (unsigned long long)ops.params.allocMemory64.limit);
        if (ops.params.allocMemory64.status == NV_OK) {
            NvU64 va = (NvU64)(uintptr_t)NvP64_VALUE(ops.params.allocMemory64.pMemory);
            if (va != 0) {
                volatile NvU32 *p = (volatile NvU32 *)(uintptr_t)va;
                p[0] = 0x11223344u;
                nv_printf(0, "[gpud] sysmem mapped rw=%08x\n", p[0]);
            } else {
                nv_printf(0, "[gpud] sysmem mapped va=NULL\n");
            }
            {
                nvidia_kernel_rmapi_ops_t cops;
                NV2080_CTRL_GSP_GET_FEATURES_PARAMS feat;
                for (i = 0; i < sizeof(cops); i++) ((char *)&cops)[i] = 0;
                for (i = 0; i < sizeof(feat); i++) ((char *)&feat)[i] = 0;
                cops.op = NV04_CONTROL;
                cops.params.control.hClient = nv->rmapi.hClient;
                cops.params.control.hObject = nv->rmapi.hSubDevice;
                cops.params.control.cmd = NV2080_CTRL_CMD_GSP_GET_FEATURES;
                cops.params.control.params = NV_PTR_TO_NvP64(&feat);
                cops.params.control.paramsSize = sizeof(feat);
                rm_kernel_rmapi_op(sp, &cops);
                nv_printf(0, "[gpud] ctrl gsp_features status=0x%x feat=%x valid=%u ver=%s\n",
                        cops.params.control.status, feat.gspFeatures, (unsigned)feat.bValid,
                        feat.firmwareVersion);
            }
            {
                nvidia_kernel_rmapi_ops_t vops, mops, uops;
                NV_MEMORY_VIRTUAL_ALLOCATION_PARAMS vap;
                NvHandle hVa = 0x00C0FFF0u;
                for (i = 0; i < sizeof(vops); i++) ((char *)&vops)[i] = 0;
                for (i = 0; i < sizeof(vap); i++) ((char *)&vap)[i] = 0;
                vap.offset = 0;
                vap.limit = 0;
                vap.hVASpace = 0;
                vops.op = NV04_ALLOC;
                vops.params.alloc.hRoot = nv->rmapi.hClient;
                vops.params.alloc.hObjectParent = nv->rmapi.hDevice;
                vops.params.alloc.hObjectNew = hVa;
                vops.params.alloc.hClass = NV01_MEMORY_VIRTUAL;
                vops.params.alloc.pAllocParms = NV_PTR_TO_NvP64(&vap);
                vops.params.alloc.paramsSize = sizeof(vap);
                rm_kernel_rmapi_op(sp, &vops);
                nv_printf(0, "[gpud] vaspace alloc status=0x%x handle=%x limit=0x%llx\n",
                        vops.params.alloc.status, hVa,
                        (unsigned long long)vap.limit);
                if (vops.params.alloc.status == NV_OK) {
                    for (i = 0; i < sizeof(mops); i++) ((char *)&mops)[i] = 0;
                    mops.op = NV04_MAP_MEMORY_DMA;
                    mops.params.mapMemoryDma.hClient = nv->rmapi.hClient;
                    mops.params.mapMemoryDma.hDevice = nv->rmapi.hDevice;
                    mops.params.mapMemoryDma.hDma = hVa;
                    mops.params.mapMemoryDma.hMemory = hMem;
                    mops.params.mapMemoryDma.offset = 0;
                    mops.params.mapMemoryDma.length = 0x1000;
                    mops.params.mapMemoryDma.flags = 0;
                    mops.params.mapMemoryDma.dmaOffset = 0;
                    rm_kernel_rmapi_op(sp, &mops);
                    nv_printf(0, "[gpud] map_mem_dma status=0x%x gpu_va=0x%llx\n",
                            mops.params.mapMemoryDma.status,
                            (unsigned long long)mops.params.mapMemoryDma.dmaOffset);
                    if (mops.params.mapMemoryDma.status == NV_OK) {
                        for (i = 0; i < sizeof(uops); i++) ((char *)&uops)[i] = 0;
                        uops.op = NV04_UNMAP_MEMORY_DMA;
                        uops.params.unmapMemoryDma.hClient = nv->rmapi.hClient;
                        uops.params.unmapMemoryDma.hDevice = nv->rmapi.hDevice;
                        uops.params.unmapMemoryDma.hDma = hVa;
                        uops.params.unmapMemoryDma.hMemory = hMem;
                        uops.params.unmapMemoryDma.flags = 0;
                        uops.params.unmapMemoryDma.dmaOffset = mops.params.mapMemoryDma.dmaOffset;
                        uops.params.unmapMemoryDma.size = 0x1000;
                        rm_kernel_rmapi_op(sp, &uops);
                        nv_printf(0, "[gpud] unmap_mem_dma status=0x%x\n",
                                uops.params.unmapMemoryDma.status);
                    }
                    {
                        nvidia_kernel_rmapi_ops_t vfops;
                        for (i = 0; i < sizeof(vfops); i++) ((char *)&vfops)[i] = 0;
                        vfops.op = NV01_FREE;
                        vfops.params.free.hRoot = nv->rmapi.hClient;
                        vfops.params.free.hObjectParent = nv->rmapi.hDevice;
                        vfops.params.free.hObjectOld = hVa;
                        rm_kernel_rmapi_op(sp, &vfops);
                        nv_printf(0, "[gpud] vaspace free status=0x%x\n", vfops.params.free.status);
                    }
                }
            }
            {
                nvidia_kernel_rmapi_ops_t fops;
                for (i = 0; i < sizeof(fops); i++) ((char *)&fops)[i] = 0;
                fops.op = NV01_FREE;
                fops.params.free.hRoot = nv->rmapi.hClient;
                fops.params.free.hObjectParent = nv->rmapi.hDevice;
                fops.params.free.hObjectOld = hMem;
                rm_kernel_rmapi_op(sp, &fops);
                nv_printf(0, "[gpud] sysmem free status=0x%x\n", fops.params.free.status);
            }
        }
    }
    gpuos_rm_channel_test(sp, nv);
    gpuos_rm_ce_copy_test(sp, nv);
    (void)gpuos_gpu_service_init(sp, nv);
    (void)gpuos_gpu_service_selftest();
    (void)gpuos_rm_compute_test(sp, nv);
    rm_request_dnotifier_state(sp, nv);
    rm_unref_dynamic_power(sp, nv, NV_DYNAMIC_PM_FINE);
    nv_printf(0, "[gpud] GSP-RM adapter fully initialized\n");
    return 0;
}
