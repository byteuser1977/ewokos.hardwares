/* SPDX-License-Identifier: GPL-2.0-only */
/* HI846 RAW10 capture slot service, ported from
 * gaokun-camera/service/camera_service.c. */
#include "camera_service.h"
#include "cam_hw.h"
#include "cam_smmu.h"
#include "camss.h"
#include "hi846.h"

#include <ewoksys/klog.h>
#include <string.h>

#define CAM_WIDTH CAMERA_WIDTH
#define CAM_HEIGHT CAMERA_HEIGHT
#define CAM_STRIDE CAMERA_STRIDE
#define CAM_FRAME_BYTES CAMERA_FRAME_BYTES

enum { SLOT_FREE = 0, SLOT_ARMED, SLOT_FULL };

static struct {
    uint8_t state;
} slot[CAM_SLOTS];

static int g_ready;
static uint32_t g_stage = CAMERA_STAGE_BOOT;
static int g_armed = -1;

void camera_service_set_stage(uint32_t stage) {
    g_stage = stage;
}
uint32_t camera_service_get_stage(void) {
    return g_stage;
}
void camera_service_set_ready(int ready) {
    g_ready = ready != 0;
}
int camera_service_ready(void) {
    return g_ready;
}

static int free_slot(void) {
    for (unsigned i = 0; i < CAM_SLOTS; i++)
        if (slot[i].state == SLOT_FREE)
            return (int)i;
    return -1;
}

static void arm_slot(int i) {
    camss_vfe3_arm(cam_smmu_frame_iova((unsigned)i), CAM_STRIDE, CAM_HEIGHT);
    slot[i].state = SLOT_ARMED;
    g_armed = i;
}

int camera_service_dma_init(void) {
    if (cam_smmu_acquire(CAM_FRAME_BYTES) != 0)
        return 0;
    for (unsigned i = 0; i < CAM_SLOTS; i++)
        slot[i].state = SLOT_FREE;
    g_armed = -1;
    arm_slot(0);
    return 1;
}

int camera_service_wait(uint32_t timeout_ms) {
    if (g_armed < 0) {
        int f = free_slot();
        if (f < 0)
            return -1;
        arm_slot(f);
    }
    if (!camss_vfe3_wait_frame(timeout_ms))
        return -1;
    int done = g_armed;
    g_armed = -1;
    slot[done].state = SLOT_FULL;
    return done;
}

void camera_service_release_slot(int i) {
    if (i >= 0 && i < (int)CAM_SLOTS)
        slot[i].state = SLOT_FREE;
}

void* camera_service_frame_va(int i) {
    return cam_smmu_frame_va((unsigned)i);
}

int camera_service_verify_stream(void) {
    int ok = hi846_stream(1) == 0;
    int done = ok ? camera_service_wait(200) : -1;

    if (ok)
        (void)hi846_stream(0);
    if (done >= 0) {
        camera_service_release_slot(done);
    } else if (g_armed >= 0) {
        /* No frame landed; the armed slot may hold a partial one. */
        camera_service_release_slot(g_armed);
        g_armed = -1;
    }
    return done >= 0;
}

int camera_service_set_streaming(int enable) {
    if (!g_ready)
        return 0;
    if (hi846_stream(enable ? 1 : 0) != 0)
        return 0;
    if (enable) {
        g_armed = -1;
        int f = free_slot();
        if (f >= 0)
            arm_slot(f);
    } else if (g_armed >= 0) {
        /* The armed slot may hold a partial frame; reclaim it. */
        camera_service_release_slot(g_armed);
        g_armed = -1;
    }
    slog("gaokun3 camd: set_streaming=%u\n", (unsigned)enable);
    return 1;
}
