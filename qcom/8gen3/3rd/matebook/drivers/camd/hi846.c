/* SPDX-License-Identifier: GPL-2.0-only */
#include "hi846.h"
#include "hi846_regs.h"
#include "cam_i2c.h"
#include "cam_hw.h"
#include "cam_rails.h"
#include <ewoksys/klog.h>
#include <unistd.h>

#define REG_MODE_SELECT 0x0a00U
#define REG_FLL 0x0006U
#define REG_LLP 0x0008U
#define REG_IMAGE_ORIENTATION 0x000eU
#define REG_EXPOSURE 0x0074U
#define REG_ANALOG_GAIN 0x0077U
#define REG_ISP 0x0a05U
#define REG_TEST_PATTERN 0x020aU
#define REG_CHIP_ID_L 0x0f16U
#define REG_CHIP_ID_H 0x0f17U
#define LINE_LENGTH 3800U

#define MODE_STANDBY 0x00U
#define MODE_STREAMING 0x01U

static uint32_t chip_id_readback = 0xFFFFFFFFU;
static int streaming;

static int write_reg(uint16_t reg, uint16_t val) {
    return cam_i2c_write_reg(HI846_I2C_ADDR, reg, val);
}

static int write_reg8(uint16_t reg, uint8_t val) {
    return cam_i2c_write_reg8(HI846_I2C_ADDR, reg, val);
}

static int write_list(const hi846_reg_s* regs, unsigned count) {
    for (unsigned i = 0; i < count; i++) {
        if (write_reg(regs[i].addr, regs[i].val) != 0) {
            slog("hi846: write reg 0x%04x failed\n", regs[i].addr);
            return -1;
        }
    }
    return 0;
}

int hi846_power_on(void) {
    /* Reset asserted through power-up; MCLK3 reaches the pad only via cam_rails_mclk_pin(). */
    cam_pinmux_gpio(HI846_RESET_GPIO, 0U);
    cam_gpio_output(HI846_RESET_GPIO, 0);
    (void)cam_rails_sensor_supplies();
    cam_rails_mclk_pin();
    cam_delay_us(1000);
    cam_gpio_output(HI846_RESET_GPIO, 1);
    cam_delay_us(20000); /* settle before first access */
    return 0;
}

void hi846_power_off(void) {
    if (streaming)
        (void)hi846_stream(0);
    cam_gpio_output(HI846_RESET_GPIO, 0);
}

int hi846_identify(void) {
    uint8_t lo = 0, hi = 0;

    if (cam_i2c_read_reg(HI846_I2C_ADDR, REG_CHIP_ID_L, &lo) != 0 ||
        cam_i2c_read_reg(HI846_I2C_ADDR, REG_CHIP_ID_H, &hi) != 0) {
        chip_id_readback = 0xFFFFFFFFU;
        return 0;
    }
    chip_id_readback = ((uint32_t)hi << 8) | lo;
    return chip_id_readback == HI846_CHIP_ID;
}

uint32_t hi846_chip_id(void) {
    return chip_id_readback;
}

void hi846_dump_stream(void) {
    uint8_t mode = 0, vis = 0, tx = 0, tg = 0;

    (void)cam_i2c_read_reg(HI846_I2C_ADDR, 0x0a00U, &mode);
    (void)cam_i2c_read_reg(HI846_I2C_ADDR, 0x0034U, &vis);
    (void)cam_i2c_read_reg(HI846_I2C_ADDR, 0x0901U, &tx);
    (void)cam_i2c_read_reg(HI846_I2C_ADDR, 0x004cU, &tg);
    slog("hi846: mode_select=%x vis0034=%x mipi_tx_en=%x tg_en=%x\n", mode, vis, tx, tg);
}

int hi846_init(void) {
    if (write_list(hi846_init_4lane, HI846_INIT_4LANE_COUNT) != 0)
        return -1;
    if (write_list(hi846_mode_1280x720_config, HI846_MODE_1280X720_CONFIG_COUNT) != 0)
        return -1;
    if (write_list(hi846_mode_1280x720_mipi_4lane, HI846_MODE_1280X720_MIPI_4LANE_COUNT) != 0)
        return -1;
    if (write_reg(REG_FLL, HI846_VTS) != 0 || write_reg(REG_LLP, LINE_LENGTH) != 0)
        return -1;
    if (write_reg(REG_EXPOSURE, 0x0344U) != 0 || write_reg8(REG_ANALOG_GAIN, 0x80U) != 0)
        return -1;
    return 0;
}

int hi846_stream(int on) {
    /* MODE_SELECT is 8-bit; a 16-bit write leaves it in standby. */
    if (write_reg8(REG_MODE_SELECT, on ? MODE_STREAMING : MODE_STANDBY) != 0)
        return -1;
    streaming = on ? 1 : 0;
    if (on) {
        uint8_t rb = 0;

        cam_delay_us(2000);
        (void)cam_i2c_read_reg(HI846_I2C_ADDR, REG_MODE_SELECT, &rb);
        slog("hi846: stream on, mode_select readback=%x\n", rb);
    }
    return 0;
}

int hi846_set_exposure_lines(uint32_t lines) {
    uint32_t shutter = lines;
    uint32_t frame_len = HI846_VTS;

    if (shutter == 0)
        return 0;
    if (shutter < 6)
        shutter = 6;
    if (shutter > 0xffffU - 6U)
        shutter = 0xffffU - 6U;
    if (shutter > frame_len - 6U) {
        frame_len = shutter + 6U;
        if (frame_len > 0xffffU)
            frame_len = 0xffffU;
    }
    if (write_reg(REG_FLL, (uint16_t)frame_len) != 0 ||
        write_reg(REG_EXPOSURE, (uint16_t)shutter) != 0)
        return -1;
    return 0;
}

int hi846_set_gain(uint32_t gain) {
    if (gain == 0)
        return 0;
    if (gain > 0xffU)
        gain = 0xffU;
    return write_reg8(REG_ANALOG_GAIN, (uint8_t)gain) == 0 ? 0 : -1;
}

int hi846_set_test_pattern(int on) {
    /* REG_ISP bit0 = TPG enable; pattern 1 = colour bars. */
    if (write_reg8(REG_ISP, on ? 0x01U : 0x00U) != 0 ||
        write_reg8(REG_TEST_PATTERN, on ? 0x01U : 0x00U) != 0)
        return -1;
    return 0;
}