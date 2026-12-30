/* SPDX-License-Identifier: GPL-2.0-only */
/* CSIPHY3 -> CSID3 -> VFE3 RDI0 raw capture (no ISP). */
#ifndef GAOKUN_CAMERA_CAMSS_H
#define GAOKUN_CAMERA_CAMSS_H

#include <stdint.h>

/* link_freq: DDR clock in Hz, half the per-lane bit rate. */
int camss_csiphy3_init(uint32_t link_freq);
/* Leaves the stream halted. */
int camss_csid3_init(void);
int camss_vfe3_init(void);
/* Takes effect at the next frame boundary. */
void camss_vfe3_arm(uint64_t iova, uint32_t stride, uint32_t height);
/* Resumes at frame boundary. */
void camss_csid3_rdi_enable(void);
/* Returns 1 if a frame landed within timeout_ms, else 0. */
int camss_vfe3_wait_frame(uint32_t timeout_ms);

#endif /* GAOKUN_CAMERA_CAMSS_H */