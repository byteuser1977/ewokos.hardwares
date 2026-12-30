/* SPDX-License-Identifier: GPL-2.0-only */
/* Bit-bang I2C via the open-drain gaokun_i2c core on CCI2 pads (gpio12 SDA / gpio13 SCL) muxed to
 * GPIO. */
#ifndef GAOKUN_CAMERA_CAM_I2C_H
#define GAOKUN_CAMERA_CAM_I2C_H

#include <stdint.h>

#define HI846_I2C_ADDR 0x20U

int cam_i2c_init(void);
/* 16-bit big-endian register address, 16-bit big-endian value. */
int cam_i2c_write_reg(uint8_t addr, uint16_t reg, uint16_t val);
/* hi846 mode-select/gain/ISP regs are 8-bit; a 16-bit write spills into the next register. */
int cam_i2c_write_reg8(uint8_t addr, uint16_t reg, uint8_t val);
int cam_i2c_read_reg(uint8_t addr, uint16_t reg, uint8_t* val);
int cam_i2c_probe(uint8_t addr);
/* 0 ok, 1 timeout/bus stuck, 2 nak. */
int cam_i2c_last_status(void);

#endif /* GAOKUN_CAMERA_CAM_I2C_H */