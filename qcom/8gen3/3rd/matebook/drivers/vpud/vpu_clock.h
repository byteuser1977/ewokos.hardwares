/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GAOKUN_VPU_CLOCK_H
#define GAOKUN_VPU_CLOCK_H

/* Power up videocc, PLL0, the MVS0 source and both MVS0 branch clocks. */
int vpu_clock_init(void);
/* Linux calls this after the firmware is booted: MVS0 GDSC moves to HW mode. */
void vpu_clock_switch_to_hwmode(void);

#endif /* GAOKUN_VPU_CLOCK_H */
