/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * camd - Huawei MateBook E Go (gaokun3) HI846 camera daemon.
 *
 * The HI846 (CII2 bus1, 0x20) is wired as a 4-lane MIPI CSI-2 sensor on
 * CSIPHY3 -> CSID3 RDI0 -> VFE3 (no ISP).  The VFE3 RDI write master owns
 * four apps-SMMU frame slots; the daemon snapshots completed frames and
 * serves them through the ewokos /dev/cam0 character-device contract used
 * by the raspix camd:
 *
 *   read()          returns the next frame in 64 KiB-friendly chunks
 *                   (state is kept between read() calls; a new snapshot is
 *                   captured only after the previous one was consumed)
 *   fcntl(cmd=1)    get info: out = (width, height, bpp)
 *   fcntl(cmd=2)    resync the chunked reader (after a lost read return)
 *   fcntl(cmd=3)    get raw info: out = (format, stride, frame_bytes,
 *                   bayer, sensor_stride, sensor_frame_bytes)
 *   devcmd status | exposure <lines> | gain <value> | testpattern 0|1
 *
 * The sensor's VFE output is packed MIPI RAW10 (4 pixels / 5 bytes,
 * stride 1600).  The snapshot handed to read() is unpacked RAW16 (2 bytes
 * per pixel, little endian, stride 2560), so width * height * bpp equals
 * the frame size as the legacy /dev/cam0 callers expect.  fcntl(3) reports
 * the original RAW10 geometry as well (format CAMD_FMT_RAW16 = 2,
 * bayer GBRG = 1).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <ewoksys/klog.h>
#include <ewoksys/proto.h>
#include <ewoksys/vdevice.h>

#include "cam_hw.h"
#include "cam_i2c.h"
#include "cam_rails.h"
#include "camcc.h"
#include "camss.h"
#include "hi846.h"
#include "cam_smmu.h"
#include "camera_service.h"
#include "raw10.h"

#define CAMD_WIDTH CAMERA_WIDTH
#define CAMD_HEIGHT CAMERA_HEIGHT
#define CAMD_BPP 2U /* unpacked RAW16 */
#define CAMD_STRIDE (CAMD_WIDTH * CAMD_BPP)
#define CAMD_FRAME_BYTES (CAMD_STRIDE * CAMD_HEIGHT)
#define CAMD_FMT_RAW16 2U
#define CAMD_BAYER_GBRG 1U
#define CAMD_FCNTL_GET_INFO 1
#define CAMD_FCNTL_RESYNC 2
#define CAMD_FCNTL_GET_RAW_INFO 3

#define CAMD_WAIT_TIMEOUT_MS 5U

enum { CAMD_INIT = 0, CAMD_READY, CAMD_FAILED };

static struct {
    uint8_t* snap;
    uint32_t read_pos;
    bool snap_ready;
    bool in_use;
    bool streaming;
    int state;
    int sensor_ok;
    uint32_t frames;
    uint32_t timeouts;
    uint32_t errors;
    uint32_t drops;
    uint32_t waits;
} _cam;

static char* dup_text(const char* text) {
    char* ret = (char*)malloc(strlen(text) + 1);
    if (ret != NULL)
        strcpy(ret, text);
    return ret;
}

/* Same bring-up order as the reference gaokun-camera main.c.  Runs once in
 * loop_step after the device is mounted, so ipcserv is not held up by the
 * sensor's power/identify retries. */
static int cam_bringup(void) {
    int sensor_ok = 0;
    int ready = 0;

    if (cam_hw_map() != 0) {
        slog("gaokun3 camd: MMIO map failed\n");
        return 0;
    }
    (void)cam_i2c_init();
    camera_service_set_stage(CAMERA_STAGE_I2C_BUS);
    (void)cam_rails_init();
    if (camcc_init() != 0)
        slog("gaokun3 camd: CAMCC bring-up incomplete\n");
    camera_service_set_stage(CAMERA_STAGE_SENSOR_PWR);

    (void)hi846_power_on();
    for (int attempt = 0; attempt < 5; attempt++) {
        if (hi846_identify()) {
            sensor_ok = 1;
            break;
        }
        slog("gaokun3 camd: sensor identify attempt %d/5 (id=0x%04x)\n", attempt + 1,
             hi846_chip_id());
        (void)hi846_power_on();
        usleep(500000);
    }
    _cam.sensor_ok = sensor_ok;

    if (sensor_ok) {
        camera_service_set_stage(CAMERA_STAGE_SENSOR_ID);
        if (hi846_init() != 0) {
            slog("gaokun3 camd: sensor mode config failed\n");
        } else {
            camera_service_set_stage(CAMERA_STAGE_SENSOR_CFG);
            if (camss_csiphy3_init(HI846_LINK_FREQ) != 0) {
                slog("gaokun3 camd: CSIPHY3 bring-up failed\n");
            } else {
                camera_service_set_stage(CAMERA_STAGE_DPHY);
                if (camss_csid3_init() != 0 || camss_vfe3_init() != 0) {
                    slog("gaokun3 camd: CSID3/VFE3 bring-up failed\n");
                } else if (!camera_service_dma_init()) {
                    slog("gaokun3 camd: DMA/SMMU bring-up failed\n");
                } else {
                    camera_service_set_stage(CAMERA_STAGE_DMA);
                    camera_service_set_stage(CAMERA_STAGE_VICAP);
                    ready = 1;
                }
            }
        }
    }

    if (ready) {
        camss_csid3_rdi_enable();
        /* One-shot link check, then standby: the sensor streams again only
         * when a client opens /dev/cam0 (same as the reference main.c). */
        if (camera_service_verify_stream())
            camera_service_set_stage(CAMERA_STAGE_STREAMING);
        else
            slog("gaokun3 camd: no frame during boot verify (stage=%u)\n",
                 camera_service_get_stage());
    } else {
        slog("gaokun3 camd: bring-up incomplete (stage=%u)\n", camera_service_get_stage());
    }
    camera_service_set_ready(ready);
    return ready;
}

static void cam_start_stream(void) {
    if (_cam.state != CAMD_READY || !_cam.in_use || _cam.streaming)
        return;
    if (camera_service_set_streaming(1)) {
        _cam.streaming = true;
        _cam.read_pos = 0;
        _cam.snap_ready = false;
    } else {
        _cam.errors++;
    }
}

static void cam_stop_stream(void) {
    if (!_cam.streaming)
        return;
    (void)camera_service_set_streaming(0);
    _cam.streaming = false;
    _cam.snap_ready = false;
    _cam.read_pos = 0;
}

static int cam_loop(vdevice_t* dev, void* p) {
    (void)dev;
    (void)p;

    if (_cam.state == CAMD_INIT) {
        _cam.state = cam_bringup() ? CAMD_READY : CAMD_FAILED;
        if (_cam.state == CAMD_READY)
            cam_start_stream();
        return 0;
    }
    if (_cam.state == CAMD_READY && _cam.streaming && _cam.in_use && !_cam.snap_ready) {
        int slot = camera_service_wait(CAMD_WAIT_TIMEOUT_MS);
        _cam.waits++;
        if (slot >= 0) {
            void* va = camera_service_frame_va(slot);
            if (va != NULL) {
                raw10_to_raw16((const uint8_t*)va, _cam.snap);
                _cam.snap_ready = true;
                _cam.read_pos = 0;
                _cam.frames++;
            } else {
                _cam.errors++;
            }
            camera_service_release_slot(slot);
        } else {
            _cam.timeouts++;
        }
        usleep(1000);
        return 0;
    }
    usleep(1000);
    return 0;
}

static int cam_open(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info, int oflag, void* p) {
    (void)dev;
    (void)fd;
    (void)from_pid;
    (void)info;
    (void)oflag;
    (void)p;
    if (_cam.in_use)
        return VFS_ERR_RETRY;
    _cam.in_use = true;
    _cam.read_pos = 0;
    _cam.snap_ready = false;
    cam_start_stream();
    return 0;
}

static int cam_close(vdevice_t* dev, int fd, int from_pid, uint32_t node, fsinfo_t* info, void* p) {
    (void)dev;
    (void)fd;
    (void)from_pid;
    (void)node;
    (void)info;
    (void)p;
    cam_stop_stream();
    _cam.in_use = false;
    _cam.read_pos = 0;
    _cam.snap_ready = false;
    return 0;
}

static int cam_read(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info, void* buf, int size,
                    off_t offset, void* p) {
    uint32_t remain, n;
    (void)dev;
    (void)fd;
    (void)from_pid;
    (void)info;
    (void)offset;
    (void)p;

    if (buf == NULL || size <= 0)
        return 0;
    if (_cam.read_pos == 0 && !_cam.snap_ready)
        return 0; /* no frame yet: the client polls again */
    remain = CAMD_FRAME_BYTES - _cam.read_pos;
    n = (uint32_t)size < remain ? (uint32_t)size : remain;
    memcpy(buf, _cam.snap + _cam.read_pos, n);
    _cam.read_pos += n;
    if (_cam.read_pos >= CAMD_FRAME_BYTES) {
        _cam.read_pos = 0;
        _cam.snap_ready = false; /* consumed: capture a fresh frame */
    }
    return (int)n;
}

static int cam_fcntl(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info, int cmd, proto_t* in,
                     proto_t* out, void* p) {
    (void)dev;
    (void)fd;
    (void)from_pid;
    (void)info;
    (void)p;
    (void)in;

    if (cmd == CAMD_FCNTL_GET_INFO) {
        if (out != NULL) {
            PF->addi(out, (int)CAMD_WIDTH);
            PF->addi(out, (int)CAMD_HEIGHT);
            PF->addi(out, (int)CAMD_BPP);
        }
        return 0;
    }
    if (cmd == CAMD_FCNTL_RESYNC) {
        _cam.read_pos = 0;
        _cam.snap_ready = false;
        return 0;
    }
    if (cmd == CAMD_FCNTL_GET_RAW_INFO) {
        if (out != NULL) {
            PF->addi(out, (int)CAMD_FMT_RAW16);
            PF->addi(out, (int)CAMD_STRIDE);
            PF->addi(out, (int)CAMD_FRAME_BYTES);
            PF->addi(out, (int)CAMD_BAYER_GBRG);
            PF->addi(out, (int)CAMERA_STRIDE);
            PF->addi(out, (int)CAMERA_FRAME_BYTES);
        }
        return 0;
    }
    return -1;
}

static char* cam_status(void) {
    char buf[512];
    int n = snprintf(buf, sizeof(buf),
                     "ready=%u state=%d stage=%u sensor=%u chip_id=0x%04x "
                     "streaming=%u in_use=%u snapshot=%u read_pos=%u "
                     "frames=%u waits=%u timeouts=%u errors=%u i2c_status=%d\n",
                     camera_service_ready() ? 1U : 0U, _cam.state, camera_service_get_stage(),
                     _cam.sensor_ok ? 1U : 0U, hi846_chip_id(), _cam.streaming ? 1U : 0U,
                     _cam.in_use ? 1U : 0U, _cam.snap_ready ? 1U : 0U, _cam.read_pos, _cam.frames,
                     _cam.waits, _cam.timeouts, _cam.errors, cam_i2c_last_status());
    if (n < 0)
        return dup_text("");
    return dup_text(buf);
}

static char* cam_cmd(vdevice_t* dev, int from_pid, int argc, char** argv, void* p) {
    (void)dev;
    (void)from_pid;
    (void)p;
    if (argc < 1 || argv == NULL || argv[0] == NULL)
        return NULL;
    if (strcmp(argv[0], "status") == 0)
        return cam_status();
    if (strcmp(argv[0], "help") == 0)
        return dup_text("usage: devcmd /dev/cam0 <cmd>\n"
                        "  status            camera state, stage and counters\n"
                        "  exposure <lines>  set the sensor exposure (0..VTS)\n"
                        "  gain <value>      set the sensor analog gain (0..255)\n"
                        "  testpattern 0|1   sensor test pattern\n");
    if (strcmp(argv[0], "exposure") == 0 && argc >= 2) {
        uint32_t lines = (uint32_t)strtoul(argv[1], NULL, 0);
        return dup_text(hi846_set_exposure_lines(lines) == 0 ? "exposure set\n"
                                                             : "exposure failed\n");
    }
    if (strcmp(argv[0], "gain") == 0 && argc >= 2) {
        uint32_t gain = (uint32_t)strtoul(argv[1], NULL, 0);
        return dup_text(hi846_set_gain(gain) == 0 ? "gain set\n" : "gain failed\n");
    }
    if (strcmp(argv[0], "testpattern") == 0 && argc >= 2) {
        int on = atoi(argv[1]) != 0;
        return dup_text(hi846_set_test_pattern(on) == 0 ? "test pattern set\n"
                                                        : "test pattern failed\n");
    }
    return NULL;
}

int main(int argc, char** argv) {
    const char* mount = argc > 1 ? argv[1] : "/dev/cam0";
    vdevice_t dev;

    _cam.snap = (uint8_t*)malloc(CAMD_FRAME_BYTES);
    if (_cam.snap == NULL) {
        slog("gaokun3 camd: snapshot buffer allocation failed\n");
        return 1;
    }
    memset(_cam.snap, 0, CAMD_FRAME_BYTES);
    _cam.state = CAMD_INIT;

    memset(&dev, 0, sizeof(dev));
    strcpy(dev.desc, "gaokun3_hi846_camera");
    dev.open = cam_open;
    dev.close = cam_close;
    dev.read = cam_read;
    dev.fcntl = cam_fcntl;
    dev.cmd = cam_cmd;
    dev.loop_step = cam_loop;
    return device_run(&dev, mount, FS_TYPE_CHAR, 0444, false);
}
