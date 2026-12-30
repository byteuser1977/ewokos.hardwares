/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Polled power / volume keys for gaokun3.
 *
 * Power and volume-down come from the PMK8280 PON block; volume-up is
 * PMC8280_1 GPIO6.  All three are read through the SPMI PMIC arbiter's
 * observer channels, so this driver needs no interrupt setup:
 *
 *   PON (peripheral 0x1300) RT_STS offset 0x10: bit7 KPDPWR, bit6 RESIN;
 *   1 = pressed.
 *   GPIO6 (pad 0x8D00) RT_STS offset 0x10: bit0; 0 = pressed (active low).
 *
 * The main input loop polls every 2 ms; a state change is reported only
 * after it has been stable for 20 ms.  Initial states are treated as
 * released, so a key held at driver start produces a normal press event.
 */
#include "gaokun_keys.h"

#include <ewoksys/klog.h>

#define SPMI_CORE_PA 0x0c440000ULL
#define SPMI_CFG_PA 0x0c40a000ULL
#define SPMI_OBS_PA 0x0e600000ULL
#define SPMI_CORE_VA 0x5c000000U
#define SPMI_CFG_VA 0x5c010000U
#define SPMI_OBS_VA 0x5c020000U
#define SPMI_CORE_SIZE 0x4000U
#define SPMI_CFG_SIZE 0x4000U
#define SPMI_OBS_SIZE 0x10000U
#define SPMI_CHANNEL_SIZE 0x80U
#define SPMI_CHANNEL_STATUS 0x08U
#define SPMI_CHANNEL_RDATA 0x18U
#define SPMI_STATUS_DONE 0x01U
#define SPMI_STATUS_ERRORS 0x0eU
#define SPMI_OBSERVER_READ 0x08000000U
#define SPMI_POLL_LIMIT 200U
#define SPMI_POLL_DELAY_US 5U

#define SPMI_APID_MAP 0x900U
#define SPMI_APID_OWNER 0x700U
#define SPMI_APID_COUNT_MASK 0x7ffU
#define SPMI_APID_MAX 512U
#define SPMI_PPID_MASK 0xfffU
#define SPMI_VERSION_V5 0x50000000U
#define SPMI_VERSION_V7 0x70000000U

/*
 * PPID = (USID << 8) | (SPMI register address >> 8).  The APID selected by
 * the PPID already names the peripheral, so an observer command only carries
 * the low 8 bits of the register address.
 */
#define KEY_PON_PPID 0x013U
#define KEY_GPIO_PPID 0x18DU
#define KEY_PON_RT_STS 0x10U
#define KEY_PON_PWRKEY_BIT 7U
#define KEY_PON_RESIN_BIT 6U
#define KEY_GPIO_RT_STS 0x10U
#define KEY_GPIO_VOLUP_BIT 0U

#define KEY_DEBOUNCE_NS (20ULL * 1000ULL * 1000ULL)
#define KEY_ERROR_BACKOFF_NS (50ULL * 1000ULL * 1000ULL)
#define KEY_RETRY_POLLS 1000U

enum { KEY_SLOT_POWER, KEY_SLOT_VOLUMEDOWN, KEY_SLOT_VOLUMEUP, KEY_SLOT_COUNT };

typedef struct gaokun_key_slot {
    uint32_t code;
    uint8_t raw;
    uint8_t stable;
    uint8_t reported;
    uint64_t raw_since;
} gaokun_key_slot_s;

static gaokun_keys_ops_s g_ops;
static gaokun_keys_event_fn g_event;
static uint8_t g_bound;
static uint8_t g_ready;
static uint8_t g_mapped_core;
static uint8_t g_mapped_cfg;
static uint8_t g_mapped_obs;
static int g_pon_apid = -1;
static int g_gpio_apid = -1;
static uint32_t g_retry_countdown;
static uint32_t g_init_failures;
static uint32_t g_read_errors;
static uint64_t g_backoff_until;
static gaokun_key_slot_s g_keys[KEY_SLOT_COUNT] = {
    {.code = GAOKUN_KEY_POWER_CODE},
    {.code = GAOKUN_KEY_VOLUMEDOWN_CODE},
    {.code = GAOKUN_KEY_VOLUMEUP_CODE},
};

static int gaokun_keys_ops_valid(const gaokun_keys_ops_s* ops) {
    return ops != NULL && ops->map != NULL && ops->read32 != NULL && ops->write32 != NULL &&
           ops->delay_us != NULL && ops->mono_time_ns != NULL;
}

static int gaokun_keys_bind(void) {
    if (g_bound)
        return 1;
    if (gaokun_keys_hw_open(&g_ops) != 0 || !gaokun_keys_ops_valid(&g_ops)) {
        return 0;
    }
    g_bound = 1U;
    return 1;
}

static int gaokun_keys_map(void) {
    if (!g_mapped_core) {
        if (g_ops.map(g_ops.ctx, SPMI_CORE_VA, SPMI_CORE_PA, SPMI_CORE_SIZE) != 0) {
            return 0;
        }
        g_mapped_core = 1U;
    }
    if (!g_mapped_cfg) {
        if (g_ops.map(g_ops.ctx, SPMI_CFG_VA, SPMI_CFG_PA, SPMI_CFG_SIZE) != 0) {
            return 0;
        }
        g_mapped_cfg = 1U;
    }
    if (!g_mapped_obs) {
        if (g_ops.map(g_ops.ctx, SPMI_OBS_VA, SPMI_OBS_PA, SPMI_OBS_SIZE) != 0) {
            return 0;
        }
        g_mapped_obs = 1U;
    }
    return 1;
}

static int gaokun_keys_discover(void) {
    uint32_t version = 0U;
    uint32_t features = 0U;
    uint32_t count;
    int pon_seen = -1, pon_owned = -1;
    int gpio_seen = -1, gpio_owned = -1;

    if (!gaokun_keys_map()) {
        return 0;
    }
    if (g_ops.read32(g_ops.ctx, SPMI_CORE_VA, &version) != 0 ||
        g_ops.read32(g_ops.ctx, SPMI_CORE_VA + 4U, &features) != 0) {
        return 0;
    }
    if (version < SPMI_VERSION_V5 || version >= SPMI_VERSION_V7) {
        return 0;
    }

    count = features & SPMI_APID_COUNT_MASK;
    if (count == 0U)
        count = SPMI_APID_MAX;
    if (count > SPMI_APID_MAX) {
        return 0;
    }

    for (uint32_t i = 0U; i < count; i++) {
        uint32_t entry = 0U;
        uint32_t owner = 0U;
        uint32_t ppid;

        if (g_ops.read32(g_ops.ctx, SPMI_CORE_VA + SPMI_APID_MAP + 4U * i, &entry) != 0) {
            return 0;
        }
        if (g_ops.read32(g_ops.ctx, SPMI_CFG_VA + SPMI_APID_OWNER + 4U * i, &owner) != 0) {
            return 0;
        }
        if (entry == 0U)
            continue;
        ppid = (entry >> 8U) & SPMI_PPID_MASK;
        if (ppid == KEY_PON_PPID) {
            if (pon_seen < 0)
                pon_seen = (int)i;
            if ((owner & 7U) == 0U && pon_owned < 0)
                pon_owned = (int)i;
        } else if (ppid == KEY_GPIO_PPID) {
            if (gpio_seen < 0)
                gpio_seen = (int)i;
            if ((owner & 7U) == 0U && gpio_owned < 0)
                gpio_owned = (int)i;
        }
    }

    g_pon_apid = pon_owned >= 0 ? pon_owned : pon_seen;
    g_gpio_apid = gpio_owned >= 0 ? gpio_owned : gpio_seen;
    return g_pon_apid >= 0 && g_gpio_apid >= 0;
}

static int gaokun_keys_read_byte(int apid, uint32_t address, uint8_t* value) {
    uintptr_t channel = SPMI_OBS_VA + (uint32_t)apid * SPMI_CHANNEL_SIZE;
    uint32_t status = 0U;
    uint32_t data = 0U;

    g_ops.write32(g_ops.ctx, channel, SPMI_OBSERVER_READ | (address << 4U));
    for (uint32_t i = 0U; i < SPMI_POLL_LIMIT; i++) {
        if (g_ops.read32(g_ops.ctx, channel + SPMI_CHANNEL_STATUS, &status) != 0) {
            return 0;
        }
        if ((status & SPMI_STATUS_DONE) != 0U) {
            if ((status & SPMI_STATUS_ERRORS) != 0U)
                return 0;
            if (g_ops.read32(g_ops.ctx, channel + SPMI_CHANNEL_RDATA, &data) != 0) {
                return 0;
            }
            *value = (uint8_t)data;
            return 1;
        }
        g_ops.delay_us(g_ops.ctx, SPMI_POLL_DELAY_US);
    }
    return 0;
}

static int gaokun_keys_read_raw(uint8_t* power, uint8_t* down, uint8_t* up) {
    uint8_t pon = 0U;
    uint8_t gpio = 0U;

    if (!gaokun_keys_read_byte(g_pon_apid, KEY_PON_RT_STS, &pon)) {
        return 0;
    }
    if (!gaokun_keys_read_byte(g_gpio_apid, KEY_GPIO_RT_STS, &gpio)) {
        return 0;
    }
    *power = (uint8_t)((pon >> KEY_PON_PWRKEY_BIT) & 1U);
    *down = (uint8_t)((pon >> KEY_PON_RESIN_BIT) & 1U);
    *up = (uint8_t)(((gpio >> KEY_GPIO_VOLUP_BIT) & 1U) == 0U ? 1U : 0U);
    return 1;
}

static void gaokun_keys_seed_raw(uint64_t now, uint8_t power, uint8_t down, uint8_t up) {
    for (uint32_t i = 0U; i < KEY_SLOT_COUNT; i++) {
        g_keys[i].raw = 0U;
        g_keys[i].stable = 0U;
        g_keys[i].reported = 0U;
        g_keys[i].raw_since = now;
    }
    g_keys[KEY_SLOT_POWER].raw = power;
    g_keys[KEY_SLOT_VOLUMEDOWN].raw = down;
    g_keys[KEY_SLOT_VOLUMEUP].raw = up;
}

int gaokun_keys_init(void) {
    uint8_t power = 0U;
    uint8_t down = 0U;
    uint8_t up = 0U;
    uint64_t now;

    g_ready = 0U;
    g_pon_apid = -1;
    g_gpio_apid = -1;
    if (!gaokun_keys_bind()) {
        return 0;
    }
    if (!gaokun_keys_discover()) {
        return 0;
    }
    now = g_ops.mono_time_ns(g_ops.ctx);
    g_backoff_until = 0U;
    g_read_errors = 0U;
    g_init_failures = 0U;
    g_retry_countdown = 0U;
    gaokun_keys_seed_raw(now, 0U, 0U, 0U);
    if (gaokun_keys_read_raw(&power, &down, &up)) {
        gaokun_keys_seed_raw(now, power, down, up);
        slog("gaokun-keys: ready pon_apid=%d gpio_apid=%d power=%u down=%u up=%u\n", g_pon_apid,
             g_gpio_apid, power, down, up);
    } else {
        slog("gaokun-keys: initial read failed; polling will retry\n");
    }
    g_ready = 1U;
    return 1;
}

static void gaokun_keys_update(uint32_t slot_index, uint8_t pressed, uint64_t now) {
    gaokun_key_slot_s* slot = &g_keys[slot_index];

    if (pressed != slot->raw) {
        slot->raw = pressed;
        slot->raw_since = now;
        return;
    }
    if (slot->stable == slot->raw) {
        return;
    }
    if (now - slot->raw_since < KEY_DEBOUNCE_NS) {
        return;
    }
    slot->stable = slot->raw;
    if (slot->stable == slot->reported) {
        return;
    }
    slot->reported = slot->stable;
    slog("gaokun-keys: %s %s\n",
         slot_index == KEY_SLOT_POWER        ? "power"
         : slot_index == KEY_SLOT_VOLUMEDOWN ? "volumedown"
                                             : "volumeup",
         slot->stable ? "pressed" : "released");
    if (g_event != NULL)
        g_event(slot->code, slot->stable);
}

void gaokun_keys_poll(void) {
    uint8_t power = 0U;
    uint8_t down = 0U;
    uint8_t up = 0U;
    uint64_t now;

    if (!g_ready) {
        if (g_retry_countdown != 0U) {
            g_retry_countdown--;
            return;
        }
        g_retry_countdown = KEY_RETRY_POLLS;
        if (!gaokun_keys_init()) {
            g_init_failures++;
            if (g_init_failures == 1U || (g_init_failures & 0x3fU) == 0U) {
                slog("gaokun-keys: init retry failed (%u)\n", g_init_failures);
            }
        }
        return;
    }

    now = g_ops.mono_time_ns(g_ops.ctx);
    if (now < g_backoff_until)
        return;
    if (!gaokun_keys_read_raw(&power, &down, &up)) {
        g_read_errors++;
        if (g_read_errors == 1U || (g_read_errors & 0xffU) == 0U) {
            slog("gaokun-keys: SPMI read failed (%u)\n", g_read_errors);
        }
        g_backoff_until = now + KEY_ERROR_BACKOFF_NS;
        return;
    }
    g_read_errors = 0U;
    gaokun_keys_update(KEY_SLOT_POWER, power, now);
    gaokun_keys_update(KEY_SLOT_VOLUMEDOWN, down, now);
    gaokun_keys_update(KEY_SLOT_VOLUMEUP, up, now);
}

void gaokun_keys_set_event(gaokun_keys_event_fn fn) {
    g_event = fn;
}

void gaokun_keys_status(gaokun_keys_status_s* out) {
    if (out == NULL)
        return;
    out->pon_apid = g_pon_apid;
    out->gpio_apid = g_gpio_apid;
    out->ready = g_ready;
    for (uint32_t i = 0U; i < KEY_SLOT_COUNT; i++) {
        out->raw[i] = g_keys[i].raw;
        out->stable[i] = g_keys[i].stable;
        out->reported[i] = g_keys[i].reported;
    }
    out->read_errors = g_read_errors;
    out->init_failures = g_init_failures;
}
