/* SPDX-License-Identifier: GPL-2.0-only */
#include "cam_i2c.h"
#include "cam_hw.h"
#include "gaokun_i2c.h"
#include <ewoksys/klog.h>
#include <unistd.h>

/* CCI2 bus1: gpio12 = SDA, gpio13 = SCL. */
static const unsigned pins[] = {12U, 13U};
static int opened;
static int last_status;

static void release(void* ctx, unsigned line, int released) {
    (void)ctx;
    cam_gpio_release(pins[line], released);
}

static int level(void* ctx, unsigned line) {
    (void)ctx;
    return cam_gpio_level(pins[line]);
}

static uint64_t now_ns(void* ctx) {
    (void)ctx;
    return cam_time_ns();
}

static void delay_us(void* ctx, unsigned us) {
    (void)ctx;
    cam_delay_us(us);
}

static gaokun_i2c_s bus = {
    .release = release,
    .level = level,
    .now_ns = now_ns,
    .delay_us = delay_us,
};

static int map_status(int rc) {
    if (rc == 0)
        return 0;
    if (rc == GAOKUN_I2C_NACK)
        return 2;
    return 1;
}

int cam_i2c_init(void) {
    if (opened)
        return 0;
    /* Pull-up (3), idle Hi-Z: open-drain bus. */
    for (unsigned i = 0; i < 2; i++) {
        cam_pinmux_gpio(pins[i], 3U);
        cam_gpio_release(pins[i], 1);
    }
    opened = 1;
    cam_delay_us(1000);
    return 0;
}

/* Retry a torn transfer: the bit-banged CCI bus can NACK one byte mid-table. */
static int xfer_retry(uint8_t addr, uint8_t* tx, size_t tx_len, uint8_t* rx, size_t rx_len) {
    int rc = 0;
    for (unsigned attempt = 0; attempt < 4U; attempt++) {
        rc = gaokun_i2c_transfer(&bus, addr, tx, tx_len, rx, rx_len);
        if (rc == 0)
            return 0;
        cam_delay_us(200);
    }
    return rc;
}

int cam_i2c_write_reg(uint8_t addr, uint16_t reg, uint16_t val) {
    uint8_t tx[4] = {
        (uint8_t)(reg >> 8),
        (uint8_t)(reg & 0xff),
        (uint8_t)(val >> 8),
        (uint8_t)(val & 0xff),
    };
    int rc = xfer_retry(addr, tx, sizeof(tx), NULL, 0);

    last_status = map_status(rc);
    return last_status == 0 ? 0 : -1;
}

int cam_i2c_write_reg8(uint8_t addr, uint16_t reg, uint8_t val) {
    uint8_t tx[3] = {
        (uint8_t)(reg >> 8),
        (uint8_t)(reg & 0xff),
        val,
    };
    int rc = xfer_retry(addr, tx, sizeof(tx), NULL, 0);

    last_status = map_status(rc);
    return last_status == 0 ? 0 : -1;
}

int cam_i2c_read_reg(uint8_t addr, uint16_t reg, uint8_t* val) {
    uint8_t tx[2] = {(uint8_t)(reg >> 8), (uint8_t)(reg & 0xff)};
    uint8_t rx = 0;
    int rc = xfer_retry(addr, tx, sizeof(tx), &rx, 1);

    last_status = map_status(rc);
    if (last_status != 0)
        return -1;
    *val = rx;
    return 0;
}

int cam_i2c_probe(uint8_t addr) {
    uint8_t tx[2] = {0x0f, 0x16}; /* hi846 chip-id low register */
    uint8_t rx = 0;
    int rc = gaokun_i2c_transfer(&bus, addr, tx, sizeof(tx), &rx, 1);

    last_status = map_status(rc);
    return last_status == 0 ? 0 : -1;
}

int cam_i2c_last_status(void) {
    return last_status;
}