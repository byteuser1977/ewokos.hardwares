/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * gaokun3 power / volume keys (SPMI PMIC observer channels), ported from
 * platform/Gaokun3/vendor/drivers/gaokun-input/gaokun_keys.c.
 *
 * The state machine is host-testable through gaokun_keys_ops_s: the hardware
 * layer (gaokun_keys_hw.c) only maps the SPMI arbiter windows and performs
 * bounded observer reads.
 */
#ifndef GAOKUN_KEYS_H
#define GAOKUN_KEYS_H

#include <stddef.h>
#include <stdint.h>

/* Linux input event codes (input-event-codes.h), the codes the reference
 * input.drv reports.  ewokos's keydef.h has no volume keys; keysd turns
 * these into the system actions instead of feeding them to the X key map. */
#define GAOKUN_KEY_VOLUMEDOWN_CODE 114U
#define GAOKUN_KEY_VOLUMEUP_CODE 115U
#define GAOKUN_KEY_POWER_CODE 116U

typedef struct gaokun_keys_ops {
    void* ctx;
    int (*map)(void* ctx, uintptr_t va, uint64_t pa, uint32_t size);
    int (*read32)(void* ctx, uintptr_t address, uint32_t* value);
    void (*write32)(void* ctx, uintptr_t address, uint32_t value);
    void (*delay_us)(void* ctx, unsigned us);
    uint64_t (*mono_time_ns)(void* ctx);
} gaokun_keys_ops_s;

typedef void (*gaokun_keys_event_fn)(uint32_t code, uint8_t pressed);

typedef struct gaokun_keys_status {
    int pon_apid, gpio_apid;
    uint8_t ready;
    uint8_t raw[3], stable[3], reported[3];
    uint32_t read_errors;
    uint32_t init_failures;
} gaokun_keys_status_s;

int gaokun_keys_hw_open(gaokun_keys_ops_s* ops);
int gaokun_keys_init(void);
void gaokun_keys_poll(void);
void gaokun_keys_set_event(gaokun_keys_event_fn fn);
void gaokun_keys_status(gaokun_keys_status_s* out);

#endif
