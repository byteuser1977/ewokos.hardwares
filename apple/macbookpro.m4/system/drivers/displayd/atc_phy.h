/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef DISPLAYD_ATC_PHY_H
#define DISPLAYD_ATC_PHY_H
#include "types.h"

/* Minimal Apple T8132 ATC3 PHY DP bring-up (HBR/HBR2/HBR3). */
int atc_dp_init(void);
int atc_dp_init_idx(int atc_idx);
int atc_dp_set_rate(u32 mbps);
int atc_dp_ready(void);
int atc_usb4_init_idx(int atc_idx, int usb4);

#endif
