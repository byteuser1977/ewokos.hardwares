#include <mm/mmu.h>
#include <stdint.h>
#include "hw_arch.h"

#ifndef APPLE_M4_QEMU_TEST

/*
 * Apple AICv3 (apple,t8132-aic3 / apple,t8122-aic3) register access.
 *
 * Layout (Linux irq-apple-aic reference):
 *   core region:  0x381000000 + 0x1cc000   (INFO/CONFIG + die-0 IRQ banks)
 *   event region: 0x381040000 + 0x4000    (read ack/mask event)
 *   IRQ_CFG array starts at 0x10000 for AICv3; each die contains:
 *     IRQ_CFG[max_irq], SW_SET[], SW_CLR[], MASK_SET[], MASK_CLR[], HW_STATE[]
 *   Reading EVENT returns {type[23:16], num[15:0]} and auto-masks that IRQ;
 *   unmasking (MASK_CLR bit) re-arms it.
 */

#define AIC_BASE          (MMIO_BASE + 0)
#define AIC_EVENT_REG     (MMIO_BASE + APPLE_M4_AIC_EVENT_OFF)

#define AIC2_INFO1        0x0004
#define AIC2_INFO3        0x000c
#define AIC2_CONFIG       0x0014
#define AIC2_CONFIG_ENABLE 1u
#define AIC3_IRQ_CFG      0x10000

static uint32_t _aic_nr_irq;
static uint32_t _aic_max_irq;
static uint32_t _aic_sw_set;
static uint32_t _aic_sw_clr;
static uint32_t _aic_mask_set;
static uint32_t _aic_mask_clr;

static inline uint32_t aic_rd(uint32_t off) {
    return *(volatile uint32_t*)(uintptr_t)(AIC_BASE + off);
}

static inline void aic_wr(uint32_t off, uint32_t v) {
    *(volatile uint32_t*)(uintptr_t)(AIC_BASE + off) = v;
}

static inline uint32_t mask_reg(uint32_t irq) {
    return 4u * (irq >> 5);
}

int apple_m4_aic_init(void) {
    uint32_t info1 = aic_rd(AIC2_INFO1);
    uint32_t info3 = aic_rd(AIC2_INFO3);
    _aic_nr_irq = info1 & 0xffffu;
    _aic_max_irq = info3 & 0xffffu;
    if (_aic_max_irq == 0 || _aic_max_irq > 8192)
        _aic_max_irq = 4096;
    if (_aic_nr_irq > _aic_max_irq)
        _aic_nr_irq = _aic_max_irq;

    uint32_t off = AIC3_IRQ_CFG;
    off += 4u * _aic_max_irq;            /* IRQ_CFG */
    _aic_sw_set = off;
    off += 4u * (_aic_max_irq >> 5);     /* SW_SET */
    _aic_sw_clr = off;
    off += 4u * (_aic_max_irq >> 5);     /* SW_CLR */
    _aic_mask_set = off;
    off += 4u * (_aic_max_irq >> 5);     /* MASK_SET */
    _aic_mask_clr = off;

    /* start with every IRQ masked and no software-pending bits */
    uint32_t words = (_aic_nr_irq + 31u) >> 5;
    for (uint32_t i = 0; i < words; i++) {
        aic_wr(_aic_mask_set + i * 4u, 0xffffffffu);
        aic_wr(_aic_sw_clr + i * 4u, 0xffffffffu);
    }

    uint32_t cfg = aic_rd(AIC2_CONFIG);
    aic_wr(AIC2_CONFIG, cfg | AIC2_CONFIG_ENABLE);
    return 0;
}

uint32_t apple_m4_aic_get_event(void) {
    return *(volatile uint32_t*)(uintptr_t)AIC_EVENT_REG;
}

void apple_m4_aic_irq_mask(uint32_t hwirq) {
    if (hwirq >= _aic_nr_irq)
        return;
    aic_wr(_aic_mask_set + mask_reg(hwirq), 1u << (hwirq & 31u));
}

void apple_m4_aic_irq_unmask(uint32_t hwirq) {
    if (hwirq >= _aic_nr_irq)
        return;
    aic_wr(_aic_mask_clr + mask_reg(hwirq), 1u << (hwirq & 31u));
}

void apple_m4_aic_irq_enable(uint32_t hwirq, int enable) {
    if (enable)
        apple_m4_aic_irq_unmask(hwirq);
    else
        apple_m4_aic_irq_mask(hwirq);
}

#endif /* APPLE_M4_QEMU_TEST */
