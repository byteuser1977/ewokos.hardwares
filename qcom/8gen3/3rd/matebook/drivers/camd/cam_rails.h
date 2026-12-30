/* SPDX-License-Identifier: GPL-2.0-only */
/* Sensor + CSIPHY3 rails: RPMh VRM votes via the apps RSC, plus the GPIO44 fixed 1.2V enable. */
#ifndef GAOKUN_CAMERA_CAM_RAILS_H
#define GAOKUN_CAMERA_CAM_RAILS_H

/* Best-effort: 0 only if every rail voted; missing cmd-db entries are logged, not fatal. */
int cam_rails_init(void);
int cam_rails_sensor_supplies(void);
void cam_rails_mclk_pin(void);

#endif /* GAOKUN_CAMERA_CAM_RAILS_H */