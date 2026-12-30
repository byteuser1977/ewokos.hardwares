/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef DISPLAYD_DPXBAR_H
#define DISPLAYD_DPXBAR_H

#include "types.h"

int m4_dpxbar_set_dpphy_state(u64 base_phys, u32 state);
int m4_dpxbar_link(bool up);

#endif
