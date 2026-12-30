/* Cooperative polled GPU interrupt servicing (no MSI) for RM bring-up. */
#include "gpuos_host.h"
#include "nv.h"
#include "os/os.h"

extern NvBool rm_isr(nvidia_stack_t *, nv_state_t *, NvU32 *);
extern void rm_isr_bh(nvidia_stack_t *, nv_state_t *);
extern int nv_printf(unsigned int level, const char *fmt, ...);

static nvidia_stack_t *g_isr_sp;
static nv_state_t *g_isr_nv;

void gpuos_gpu_poll_register(nvidia_stack_t *sp, nv_state_t *nv)
{
    g_isr_sp = sp;
    g_isr_nv = nv;
}

void gpuos_poll_isr(void)
{
    static volatile int polling;
    NvU32 need_bh = 0;

    if (polling || !g_isr_nv || gpuos_in_isr())
        return;
    polling = 1;
    if (rm_isr(g_isr_sp, g_isr_nv, &need_bh) && need_bh)
        rm_isr_bh(g_isr_sp, g_isr_nv);
    polling = 0;
}
