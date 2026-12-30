#include <kernel/irq.h>
#include <kernel/kernel.h>
#include <kernel/system.h>
#include <kernel/hw_info.h>
#include <kernel/core.h>
#include <stdint.h>
#include "hw_arch.h"

/*
 * Apple M4 interrupt controller glue:
 *   - AICv3 external IRQs (bsp/aic.c) via the IRQ vector;
 *   - per-CPU arch timer (and later fast IPI/PMU) via the FIQ vector.
 * The QEMU virt test variant reuses the shared GICv2 driver and PL011.
 */

#ifdef APPLE_M4_QEMU_TEST

extern void gic_init(void* gicd, void* gicc);
extern void gic_irq_enable(int core_id, int irqno);
extern void gic_irq_disable(int core_id, int irqno);
extern int  gic_get_irq(void);
extern void gic_eoi(uint32_t intn);

#define QEMU_GIC_TIMER_IRQ 27

void irq_init_arch(void) {
    gic_init((void*)(MMIO_BASE), (void*)(MMIO_BASE + 0x10000));
    for (int i = 0; i < 1020; i++)
        gic_irq_disable(0, i);
    set_vector_table((ewokos_addr_t)&interrupt_table_start);
}

inline uint32_t irq_get_arch(void) {
    return (uint32_t)gic_get_irq() & 0x3ffu;
}

inline uint32_t irq_get_unified_arch(uint32_t irqno) {
    if (irqno == QEMU_GIC_TIMER_IRQ)
        return IRQ_TIMER0;
    return irqno;
}

inline void irq_eoi_arch(uint32_t irq_raw) {
    gic_eoi(irq_raw);
}

static uint32_t _timer_enabled;

inline void irq_enable_arch(uint32_t irq) {
    if (irq == IRQ_TIMER0) {
        if (_timer_enabled)
            return;
        _timer_enabled = 1;
        /* Like the GIC ports: only enable the line here; the tick is armed
         * later by kernel.c timer_set_interval() after procs/scheduler setup. */
        timer_disable_local();
        gic_irq_enable(0, QEMU_GIC_TIMER_IRQ);
    } else if (irq > 0 && irq < IRQ_RAW_TOP) {
        gic_irq_enable(0, (int)irq);
    }
}

inline void irq_enable_core_arch(uint32_t core, uint32_t irq) {
    if (irq == IRQ_TIMER0)
        gic_irq_enable((int)core, QEMU_GIC_TIMER_IRQ);
    else if (irq > 0 && irq < IRQ_RAW_TOP)
        gic_irq_enable((int)core, (int)irq);
}

inline void irq_clear_core_arch(uint32_t core, uint32_t irq) {
    (void)core; (void)irq;
}

inline void irq_clear_arch(uint32_t irq) {
    (void)irq;
}

void irq_disable_arch(uint32_t irq) {
    if (irq == IRQ_TIMER0) {
        _timer_enabled = 0;
        timer_disable_local();
        gic_irq_disable(0, QEMU_GIC_TIMER_IRQ);
    } else if (irq > 0 && irq < IRQ_RAW_TOP) {
        gic_irq_disable(0, (int)irq);
    }
}

#else /* Apple AICv3 hardware path */

static volatile uint32_t _fiq_active[CPU_MAX_CORES];
static volatile uint32_t _fiq_raw[CPU_MAX_CORES];

void irq_init_arch(void) {
    set_vector_table((ewokos_addr_t)&interrupt_table_start);
    apple_m4_aic_init();
}

inline uint32_t irq_get_arch(void) {
    uint32_t cid = get_core_id();
    if (cid >= CPU_MAX_CORES)
        cid = 0;
    if (_fiq_active[cid])
        return _fiq_raw[cid];

    uint32_t ev = apple_m4_aic_get_event();
    if (ev == 0)
        return 0;
    uint32_t type = (ev >> APPLE_M4_AIC_EVENT_TYPE_SHIFT) & 0xffu;
    uint32_t num = ev & APPLE_M4_AIC_EVENT_NUM_MASK;
    if (type == APPLE_M4_AIC_EVENT_IRQ)
        return num;
    if (type == APPLE_M4_AIC_EVENT_IPI)
        return APPLE_M4_IRQ_IPI_RAW;
    return 0;
}

inline uint32_t irq_get_unified_arch(uint32_t irqno) {
    if (irqno == APPLE_M4_IRQ_TIMER_RAW)
        return IRQ_TIMER0;
    if (irqno == APPLE_M4_IRQ_IPI_RAW)
        return IRQ_IPI;
    return irqno;
}

inline void irq_eoi_arch(uint32_t irq_raw) {
    if (irq_raw != APPLE_M4_IRQ_TIMER_RAW &&
            irq_raw != APPLE_M4_IRQ_IPI_RAW &&
            irq_raw > 0 && irq_raw < IRQ_RAW_TOP) {
        /* AIC auto-masks on EVENT read; re-arm the handled line. */
        apple_m4_aic_irq_unmask(irq_raw);
    }
}

static uint32_t _timer_enabled;

inline void irq_enable_arch(uint32_t irq) {
    if (irq == IRQ_TIMER0) {
        if (_timer_enabled)
            return;
        _timer_enabled = 1;
        /* Keep CNTV masked + FIQ masked until timer_set_interval() arms the
         * tick after scheduler/proc setup (same ordering as GIC ports). */
        timer_disable_local();
    } else if (irq > 0 && irq < IRQ_RAW_TOP) {
        apple_m4_aic_irq_unmask(irq);
    }
}

inline void irq_enable_core_arch(uint32_t core, uint32_t irq) {
    (void)core;
    if (irq == IRQ_TIMER0) {
        /* AP path calls timer_set_interval() itself right before this. */
    } else if (irq > 0 && irq < IRQ_RAW_TOP) {
        apple_m4_aic_irq_unmask(irq);
    }
}

inline void irq_clear_core_arch(uint32_t core, uint32_t irq) {
    (void)core; (void)irq;
}

inline void irq_clear_arch(uint32_t irq) {
    (void)irq;
}

void irq_disable_arch(uint32_t irq) {
    if (irq == IRQ_TIMER0) {
        _timer_enabled = 0;
        timer_disable_local();
    } else if (irq > 0 && irq < IRQ_RAW_TOP) {
        apple_m4_aic_irq_mask(irq);
    }
}

/*
 * Strong override of the shared weak arch_fiq_handler (interrupt.S FIQ
 * vector). Apple routes the arch timer as FIQ; feed it through the generic
 * IRQ dispatch as IRQ_TIMER0 so scheduling/accounting is identical to the
 * GIC platforms. FIQ stays masked while inside the handler and is restored
 * on return (the timer is re-armed by timer_clear_interrupt in the tick).
 */
void arch_fiq_handler(context_t* ctx) {
    uint64_t daif;
    __asm__ volatile("mrs %0, daif" : "=r"(daif) : : "memory");
    __asm__ volatile("msr daifset, #1" ::: "memory");
    uint32_t cid = get_core_id();
    if (cid >= CPU_MAX_CORES)
        cid = 0;

    if (apple_m4_ipi_sr_read() & 1u) {
        _fiq_raw[cid] = APPLE_M4_IRQ_IPI_RAW;
        _fiq_active[cid] = 1;
        irq_handler(ctx);
        _fiq_active[cid] = 0;
    } else {
        uint64_t ctl;
        __asm__ volatile("mrs %0, cntv_ctl_el0" : "=r"(ctl) : : "memory");
        /* ENABLE | ISTATUS set and IMASK clear => virtual timer firing */
        if ((ctl & 7u) == 5u) {
            _fiq_raw[cid] = APPLE_M4_IRQ_TIMER_RAW;
            _fiq_active[cid] = 1;
            irq_handler(ctx);
            _fiq_active[cid] = 0;
        }
    }

    if (cid == 0u)
        __asm__ volatile("sev" ::: "memory");
    __asm__ volatile("msr daif, %0" :: "r"(daif) : "memory");
}

#endif /* APPLE_M4_QEMU_TEST */
