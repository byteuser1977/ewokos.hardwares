/* SPDX-License-Identifier: GPL-2.0-only */
/* SK Hynix hi846 front sensor, CCI2 bus1 @ 0x20, 1280x720 RAW10 4-lane. */
#ifndef GAOKUN_CAMERA_HI846_H
#define GAOKUN_CAMERA_HI846_H

#include <stdint.h>

#define HI846_WIDTH 1280U
#define HI846_HEIGHT 720U
#define HI846_STRIDE (HI846_WIDTH * 2U)
#define HI846_FRAME_BYTES (HI846_STRIDE * HI846_HEIGHT)
#define HI846_VTS 842U /* exposure upper bound */
#define HI846_CHIP_ID 0x0846U
#define HI846_LINK_FREQ 180000000U /* 360 Mbps/lane DDR, 4-lane mode */
#define HI846_RESET_GPIO 15U       /* active-low */

/* Rails + MCLK must already be up. */
int hi846_power_on(void);
void hi846_power_off(void);
int hi846_identify(void);
uint32_t hi846_chip_id(void);
void hi846_dump_stream(void);
int hi846_init(void);
int hi846_stream(int on);
int hi846_set_exposure_lines(uint32_t lines);
int hi846_set_gain(uint32_t gain);
int hi846_set_test_pattern(int on);

#endif /* GAOKUN_CAMERA_HI846_H */