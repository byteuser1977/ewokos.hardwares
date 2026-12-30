/* EwokOS GPU bringup entry for the NVIDIA open RM (GSP-RM 580). */
#include "gpuos_host.h"
#include "nv.h"
#include "os/os.h"

extern NvBool rm_init_rm(nvidia_stack_t *);
extern int gpuos_gpu_init_adapter(nvidia_stack_t *, unsigned char, unsigned char,
                                  unsigned char, unsigned char);

int gpuos_driver_bringup(void)
{
    nvidia_stack_t *sp;
    NvBool ok;
    NvU32 i;

    gpuos_console_puts("[gpud] bringup: enter\n");
    sp = gpuos_alloc(sizeof(*sp));
    if (!sp) {
        gpuos_console_puts("[gpud] bringup: stack alloc failed\n");
        return -1;
    }
    for (i = 0; i < sizeof(*sp); i++)
        ((char *)sp)[i] = 0;
    sp->size = sizeof(sp->stack);
    sp->top = sp->stack + sp->size;

    ok = rm_init_rm(sp);
    gpuos_console_puts(ok ? "[gpud] rm_init_rm ok\n" : "[gpud] rm_init_rm FAILED\n");
    if (!ok)
        return -1;

    /* DGX Spark GB10 GPU: PCI domain 0x0f, bus 1, device 0, function 0. */
    return gpuos_gpu_init_adapter(sp, 0x0f, 0x01, 0x00, 0x00);
}
