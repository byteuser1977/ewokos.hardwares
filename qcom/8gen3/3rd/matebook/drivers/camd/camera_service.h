/* SPDX-License-Identifier: GPL-2.0-only */
/* HI846 RAW10 capture service for the gaokun3 camd.
 *
 * Ported from gaokun-camera/service/camera_service.c: the VFE3 RDI0 write
 * master owns four SMMU frame slots; a slot is armed with
 * camss_vfe3_arm() and its completion is polled through the VFE bus IRQ
 * status.  The TranquilOS camera_class acquire/release/grant path is
 * replaced by the /dev/cam0 snapshot contract in camd.c, so this file only
 * keeps the slot state machine. */
#ifndef GAOKUN_CAMERA_SERVICE_H
#define GAOKUN_CAMERA_SERVICE_H

#include <stdint.h>

/* Allocates the SMMU frame slots and arms the first one. */
int camera_service_dma_init(void);
/* One-shot boot link check: stream until one frame lands, then stop. */
int camera_service_verify_stream(void);
/* hi846 stream on/off and (re)arm a free slot.  1 = ok. */
int camera_service_set_streaming(int enable);
/* Waits up to timeout_ms for an armed slot to complete; returns the slot
 * index (0..CAM_SLOTS-1) or -1.  The caller copies the frame and releases
 * the slot with camera_service_release_slot(). */
int camera_service_wait(uint32_t timeout_ms);
void camera_service_release_slot(int slot);
void* camera_service_frame_va(int slot);

void camera_service_set_ready(int ready);
int camera_service_ready(void);
void camera_service_set_stage(uint32_t stage);
uint32_t camera_service_get_stage(void);

#define CAMERA_STAGE_BOOT 0U
#define CAMERA_STAGE_I2C_BUS 1U
#define CAMERA_STAGE_SENSOR_PWR 2U
#define CAMERA_STAGE_SENSOR_ID 3U
#define CAMERA_STAGE_SENSOR_CFG 4U
#define CAMERA_STAGE_DPHY 5U
#define CAMERA_STAGE_DMA 6U
#define CAMERA_STAGE_VICAP 7U
#define CAMERA_STAGE_STREAMING 8U

#define CAMERA_WIDTH 1280U
#define CAMERA_HEIGHT 720U
#define CAMERA_STRIDE (CAMERA_WIDTH * 10U / 8U) /* packed MIPI RAW10 */
#define CAMERA_FRAME_BYTES (CAMERA_STRIDE * CAMERA_HEIGHT)
#define CAMERA_FORMAT_RAW10 1U
#define CAMERA_BAYER_GBRG 1U

#endif
