#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "gaokun_keys.h"

extern int printf(const char* fmt, ...);

#include "../gaokun_keys.c"

#define NSEC_PER_MSEC 1000000ULL

#define TEST_APIDS 16U
#define MAX_EVENTS 32U

static uint32_t mock_entries[TEST_APIDS];
static uint32_t mock_owners[TEST_APIDS];
static uint8_t mock_pon;
static uint8_t mock_gpio;
static uint32_t mock_obs_addr[TEST_APIDS];
static uint8_t mock_obs_pending[TEST_APIDS];
static uint32_t mock_obs_reads[TEST_APIDS];
static uint8_t mock_obs_status_error;
static uint8_t mock_read_fault;
static int mock_map_fail_at;
static uint32_t mock_map_calls;
static uint64_t mock_now;

static struct {
    uint32_t code;
    uint32_t pressed;
} events[MAX_EVENTS];
static uint32_t event_count;

static unsigned checks;
static unsigned failures;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        checks++;                                                                                  \
        if (!(cond)) {                                                                             \
            failures++;                                                                            \
            printf("  FAIL %u: %s\n", __LINE__, #cond);                                            \
        }                                                                                          \
    } while (0)

#define CHECK_U64(got, want)                                                                       \
    do {                                                                                           \
        uint64_t check_got = (uint64_t)(got);                                                      \
        uint64_t check_want = (uint64_t)(want);                                                    \
        checks++;                                                                                  \
        if (check_got != check_want) {                                                             \
            failures++;                                                                            \
            printf("  FAIL %u: %s: got %llu want %llu\n", __LINE__, #got,                          \
                   (unsigned long long)check_got, (unsigned long long)check_want);                 \
        }                                                                                          \
    } while (0)

static void mock_event(uint32_t code, uint8_t pressed) {
    if (event_count < MAX_EVENTS) {
        events[event_count].code = code;
        events[event_count].pressed = pressed;
    }
    event_count++;
}

static int mock_map(void* ctx, uintptr_t va, uint64_t pa, uint32_t size) {
    (void)ctx;
    mock_map_calls++;
    if (mock_map_fail_at == (int)mock_map_calls)
        return -1;
    if (va == SPMI_CORE_VA && pa == SPMI_CORE_PA && size == SPMI_CORE_SIZE)
        return 0;
    if (va == SPMI_CFG_VA && pa == SPMI_CFG_PA && size == SPMI_CFG_SIZE)
        return 0;
    if (va == SPMI_OBS_VA && pa == SPMI_OBS_PA && size == SPMI_OBS_SIZE)
        return 0;
    return -1;
}

static int mock_read32(void* ctx, uintptr_t address, uint32_t* value) {
    (void)ctx;
    if (mock_read_fault)
        return -1;
    if (address >= SPMI_CORE_VA && address < SPMI_CORE_VA + SPMI_CORE_SIZE) {
        uint32_t offset = (uint32_t)(address - SPMI_CORE_VA);
        if (offset == 0U) {
            *value = SPMI_VERSION_V5;
            return 0;
        }
        if (offset == 4U) {
            *value = TEST_APIDS;
            return 0;
        }
        if (offset >= SPMI_APID_MAP && offset < SPMI_APID_MAP + 4U * TEST_APIDS) {
            *value = mock_entries[(offset - SPMI_APID_MAP) / 4U];
            return 0;
        }
        return -1;
    }
    if (address >= SPMI_CFG_VA && address < SPMI_CFG_VA + SPMI_CFG_SIZE) {
        uint32_t offset = (uint32_t)(address - SPMI_CFG_VA);
        if (offset >= SPMI_APID_OWNER && offset < SPMI_APID_OWNER + 4U * TEST_APIDS) {
            *value = mock_owners[(offset - SPMI_APID_OWNER) / 4U];
            return 0;
        }
        return -1;
    }
    if (address >= SPMI_OBS_VA && address < SPMI_OBS_VA + SPMI_OBS_SIZE) {
        uint32_t offset = (uint32_t)(address - SPMI_OBS_VA);
        uint32_t channel = offset / SPMI_CHANNEL_SIZE;
        uint32_t reg = offset % SPMI_CHANNEL_SIZE;
        if (channel >= TEST_APIDS)
            return -1;
        if (reg == SPMI_CHANNEL_STATUS) {
            *value = SPMI_STATUS_DONE | (mock_obs_status_error ? SPMI_STATUS_ERRORS : 0U);
            return 0;
        }
        if (reg == SPMI_CHANNEL_RDATA) {
            if (!mock_obs_pending[channel])
                return -1;
            mock_obs_pending[channel] = 0U;
            mock_obs_reads[channel]++;
            if (mock_obs_addr[channel] != KEY_PON_RT_STS)
                return -1;
            if (channel == 1U) {
                *value = mock_pon;
                return 0;
            }
            if (channel == 3U) {
                *value = mock_gpio;
                return 0;
            }
            return -1;
        }
        return -1;
    }
    return -1;
}

static void mock_write32(void* ctx, uintptr_t address, uint32_t value) {
    (void)ctx;
    if (address >= SPMI_OBS_VA && address < SPMI_OBS_VA + SPMI_OBS_SIZE) {
        uint32_t offset = (uint32_t)(address - SPMI_OBS_VA);
        uint32_t channel = offset / SPMI_CHANNEL_SIZE;
        if (offset % SPMI_CHANNEL_SIZE == 0U && channel < TEST_APIDS) {
            mock_obs_addr[channel] = (value & ~SPMI_OBSERVER_READ) >> 4U;
            mock_obs_pending[channel] = 1U;
        }
    }
}

static void mock_delay_us(void* ctx, unsigned us) {
    (void)ctx;
    (void)us;
}

static uint64_t mock_mono_time_ns(void* ctx) {
    (void)ctx;
    return mock_now;
}

int gaokun_keys_hw_open(gaokun_keys_ops_s* ops) {
    ops->ctx = NULL;
    ops->map = mock_map;
    ops->read32 = mock_read32;
    ops->write32 = mock_write32;
    ops->delay_us = mock_delay_us;
    ops->mono_time_ns = mock_mono_time_ns;
    return 0;
}

static void reset_driver(void) {
    g_bound = 0U;
    g_ready = 0U;
    g_mapped_core = g_mapped_cfg = g_mapped_obs = 0U;
    g_pon_apid = g_gpio_apid = -1;
    g_retry_countdown = 0U;
    g_init_failures = 0U;
    g_read_errors = 0U;
    g_backoff_until = 0U;
    for (uint32_t i = 0U; i < KEY_SLOT_COUNT; i++) {
        g_keys[i].raw = 0U;
        g_keys[i].stable = 0U;
        g_keys[i].reported = 0U;
        g_keys[i].raw_since = 0U;
    }
}

static void setup(void) {
    memset(mock_entries, 0, sizeof(mock_entries));
    memset(mock_owners, 0, sizeof(mock_owners));
    memset(mock_obs_addr, 0, sizeof(mock_obs_addr));
    memset(mock_obs_pending, 0, sizeof(mock_obs_pending));
    memset(mock_obs_reads, 0, sizeof(mock_obs_reads));
    mock_pon = 0U;
    mock_gpio = 1U;
    mock_obs_status_error = 0U;
    mock_read_fault = 0U;
    mock_map_fail_at = 0;
    mock_map_calls = 0U;
    mock_now = 1000ULL * NSEC_PER_MSEC;
    event_count = 0U;
    /* A foreign-owned entry first: discovery must prefer the EE0-owned APID. */
    mock_entries[0] = KEY_PON_PPID << 8U;
    mock_owners[0] = 1U;
    mock_entries[1] = KEY_PON_PPID << 8U;
    mock_owners[1] = 0U;
    mock_entries[2] = KEY_GPIO_PPID << 8U;
    mock_owners[2] = 2U;
    mock_entries[3] = KEY_GPIO_PPID << 8U;
    mock_owners[3] = 0U;
    reset_driver();
}

static void poll_advance(uint64_t ms) {
    mock_now += ms * NSEC_PER_MSEC;
    gaokun_keys_poll();
}

static void expect_last(uint32_t code, uint32_t pressed) {
    CHECK(event_count > 0U);
    CHECK(events[event_count - 1U].code == code);
    CHECK(events[event_count - 1U].pressed == pressed);
}

static void case_discovery_and_initial_state(void) {
    setup();
    CHECK(gaokun_keys_init() == 1);
    CHECK(g_pon_apid == 1);
    CHECK(g_gpio_apid == 3);
    CHECK(event_count == 0U);
    CHECK(mock_obs_reads[1] > 0U && mock_obs_reads[3] > 0U);
    CHECK(mock_obs_reads[0] == 0U && mock_obs_reads[2] == 0U);
    poll_advance(100);
    CHECK(event_count == 0U);
}

static void case_power_debounce(void) {
    setup();
    CHECK(gaokun_keys_init() == 1);
    mock_pon = (uint8_t)(1U << KEY_PON_PWRKEY_BIT);
    gaokun_keys_poll();
    CHECK(event_count == 0U);
    poll_advance(19);
    CHECK(event_count == 0U);
    poll_advance(1);
    CHECK(event_count == 1U);
    expect_last(GAOKUN_KEY_POWER_CODE, 1U);
    poll_advance(100);
    CHECK(event_count == 1U);
    mock_pon = 0U;
    gaokun_keys_poll();
    poll_advance(19);
    CHECK(event_count == 1U);
    poll_advance(1);
    CHECK(event_count == 2U);
    expect_last(GAOKUN_KEY_POWER_CODE, 0U);
}

static void case_volume_down(void) {
    setup();
    CHECK(gaokun_keys_init() == 1);
    mock_pon = (uint8_t)(1U << KEY_PON_RESIN_BIT);
    gaokun_keys_poll();
    poll_advance(20);
    CHECK(event_count == 1U);
    expect_last(GAOKUN_KEY_VOLUMEDOWN_CODE, 1U);
    mock_pon = 0U;
    gaokun_keys_poll();
    poll_advance(20);
    CHECK(event_count == 2U);
    expect_last(GAOKUN_KEY_VOLUMEDOWN_CODE, 0U);
}

static void case_volume_up_active_low(void) {
    setup();
    CHECK(gaokun_keys_init() == 1);
    mock_gpio = 0U;
    gaokun_keys_poll();
    poll_advance(20);
    CHECK(event_count == 1U);
    expect_last(GAOKUN_KEY_VOLUMEUP_CODE, 1U);
    mock_gpio = 1U;
    gaokun_keys_poll();
    poll_advance(20);
    CHECK(event_count == 2U);
    expect_last(GAOKUN_KEY_VOLUMEUP_CODE, 0U);
}

static void case_simultaneous_keys(void) {
    setup();
    CHECK(gaokun_keys_init() == 1);
    mock_pon = (uint8_t)((1U << KEY_PON_PWRKEY_BIT) | (1U << KEY_PON_RESIN_BIT));
    mock_gpio = 0U;
    gaokun_keys_poll();
    poll_advance(20);
    CHECK(event_count == 3U);
    CHECK(events[0].code == GAOKUN_KEY_POWER_CODE && events[0].pressed == 1U);
    CHECK(events[1].code == GAOKUN_KEY_VOLUMEDOWN_CODE && events[1].pressed == 1U);
    CHECK(events[2].code == GAOKUN_KEY_VOLUMEUP_CODE && events[2].pressed == 1U);
    mock_pon = 0U;
    mock_gpio = 1U;
    gaokun_keys_poll();
    poll_advance(20);
    CHECK(event_count == 6U);
    CHECK(events[3].code == GAOKUN_KEY_POWER_CODE && events[3].pressed == 0U);
    CHECK(events[4].code == GAOKUN_KEY_VOLUMEDOWN_CODE && events[4].pressed == 0U);
    CHECK(events[5].code == GAOKUN_KEY_VOLUMEUP_CODE && events[5].pressed == 0U);
}

static void case_bounce_is_ignored(void) {
    setup();
    CHECK(gaokun_keys_init() == 1);
    mock_pon = (uint8_t)(1U << KEY_PON_PWRKEY_BIT);
    gaokun_keys_poll();
    poll_advance(10);
    mock_pon = 0U;
    gaokun_keys_poll();
    poll_advance(10);
    poll_advance(100);
    CHECK(event_count == 0U);
}

static void case_initial_held_key(void) {
    setup();
    mock_pon = (uint8_t)(1U << KEY_PON_PWRKEY_BIT);
    CHECK(gaokun_keys_init() == 1);
    CHECK(event_count == 0U);
    poll_advance(19);
    CHECK(event_count == 0U);
    poll_advance(1);
    CHECK(event_count == 1U);
    expect_last(GAOKUN_KEY_POWER_CODE, 1U);
}

static void case_read_error_backoff(void) {
    uint32_t before;
    setup();
    CHECK(gaokun_keys_init() == 1);
    before = mock_obs_reads[1];
    mock_read_fault = 1U;
    gaokun_keys_poll();
    CHECK(event_count == 0U);
    CHECK_U64(g_read_errors, 1U);
    mock_read_fault = 0U;
    poll_advance(49);
    CHECK_U64(mock_obs_reads[1], before);
    poll_advance(1);
    CHECK_U64(g_read_errors, 0U);
    CHECK(mock_obs_reads[1] > before);
}

static void case_status_error(void) {
    setup();
    CHECK(gaokun_keys_init() == 1);
    mock_obs_status_error = 1U;
    gaokun_keys_poll();
    CHECK(event_count == 0U);
    CHECK_U64(g_read_errors, 1U);
    mock_obs_status_error = 0U;
    poll_advance(50);
    CHECK_U64(g_read_errors, 0U);
}

static void case_pressed_state_survives_errors(void) {
    setup();
    CHECK(gaokun_keys_init() == 1);
    mock_pon = (uint8_t)(1U << KEY_PON_PWRKEY_BIT);
    gaokun_keys_poll();
    poll_advance(20);
    CHECK(event_count == 1U);
    mock_read_fault = 1U;
    gaokun_keys_poll();
    poll_advance(60);
    CHECK(event_count == 1U);
    mock_read_fault = 0U;
    poll_advance(60);
    CHECK(event_count == 1U);
    expect_last(GAOKUN_KEY_POWER_CODE, 1U);
}

static void case_missing_apid_retry(void) {
    setup();
    mock_entries[2] = 0U;
    mock_entries[3] = 0U;
    CHECK(gaokun_keys_init() == 0);
    CHECK(g_ready == 0U);
    mock_entries[2] = KEY_GPIO_PPID << 8U;
    mock_owners[2] = 2U;
    mock_entries[3] = KEY_GPIO_PPID << 8U;
    mock_owners[3] = 0U;
    gaokun_keys_poll();
    CHECK(g_ready == 1U);
    CHECK(g_pon_apid == 1 && g_gpio_apid == 3);
}

static void case_map_failure_retry(void) {
    setup();
    mock_map_fail_at = 1;
    CHECK(gaokun_keys_init() == 0);
    CHECK(g_ready == 0U);
    mock_map_fail_at = 0;
    gaokun_keys_poll();
    CHECK(g_ready == 1U);
    CHECK(g_pon_apid == 1 && g_gpio_apid == 3);
}

void slog(const char* format, ...) {
    (void)format;
}

#define NSEC_PER_MSEC 1000000ULL

static void case_status_accessor(void) {
    gaokun_keys_status_s st;
    setup();
    CHECK(gaokun_keys_init() == 1);
    mock_pon = (uint8_t)(1U << KEY_PON_PWRKEY_BIT);
    gaokun_keys_poll();
    poll_advance(20);
    gaokun_keys_status(&st);
    CHECK(st.ready == 1U);
    CHECK(st.pon_apid == 1 && st.gpio_apid == 3);
    CHECK(st.raw[0] == 1U && st.stable[0] == 1U && st.reported[0] == 1U);
    CHECK(st.read_errors == 0U && st.init_failures == 0U);
    gaokun_keys_status(NULL);
}

int main(void) {
    printf("running suite: gaokun_keys\n");
    gaokun_keys_set_event(mock_event);
    case_discovery_and_initial_state();
    case_power_debounce();
    case_volume_down();
    case_volume_up_active_low();
    case_simultaneous_keys();
    case_bounce_is_ignored();
    case_initial_held_key();
    case_read_error_backoff();
    case_status_error();
    case_pressed_state_survives_errors();
    case_missing_apid_retry();
    case_map_failure_retry();
    case_status_accessor();
    printf("gaokun_keys: %u checks, %u failures\n", checks, failures);
    if (failures != 0U) {
        printf("suite gaokun_keys: FAILED\n");
        return 1;
    }
    printf("suite gaokun_keys: all cases passed\n");
    return 0;
}
