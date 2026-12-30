/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * vpud - Huawei MateBook E Go (gaokun3) Iris VPU daemon.
 *
 * Port of platform/Gaokun3/vendor/drivers/gaokun-vpu (vpu.drv) to ewokos.
 * It brings the SC8280XP Iris VPU up (RPMh -> videocc clocks -> APPS SMMU
 * stream 0x2a00 -> HFI Gen1 queues -> SCM PAS id 9 firmware boot -> HFI
 * SYS_INIT) and exposes the H.264 decoder through /dev/vpu0 devcmd:
 *
 *   devcmd /dev/vpu0 status
 *   devcmd /dev/vpu0 probe
 *   devcmd /dev/vpu0 decode <in.h264> <out.nv12> <width> <height>
 *
 * The decode command is the CLI bring-up test (like camprobe/micprobe for
 * their drivers): it reads an Annex-B access unit from a file, runs the
 * one-shot vpu_decode_h264() transaction and writes the NV12 frame out.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

#include <ewoksys/klog.h>
#include <ewoksys/vdevice.h>
#include <ewoksys/vfs.h>
#include <ewoksys/proto.h>
#include <sys/shm.h>

#include <qcom8gen3_vpud.h>

#include "vpu_core.h"
#include "vpu_decode.h"
#include "vpu_h264.h"

static int _started;
static int _bringup_rc;
static char _msg[512];

static char* dup_text(const char* text) {
    char* p = (char*)malloc(strlen(text) + 1);
    if(p == NULL)
        return NULL;
    strcpy(p, text);
    return p;
}

static char* vpu_status(void) {
    snprintf(_msg, sizeof(_msg),
             "ready=%u stage=%u:%s firmware=\"%s\" started=%d\n",
             (unsigned)vpu_core_is_ready(), (unsigned)vpu_core_get_stage(),
             vpu_core_get_stage_name(), vpu_core_get_firmware_version(), _started);
    return dup_text(_msg);
}

static int write_all(int fd, const uint8_t* buf, size_t size) {
    const uint8_t* p = buf;
    while(size > 0) {
        int r = write(fd, p, (int)size);
        if(r <= 0)
            return -1;
        p += r;
        size -= (size_t)r;
    }
    return 0;
}

static char* vpu_cmd_decode(int argc, char** argv) {
    struct vpu_h264_layout l;
    struct vpu_decode_output out;
    uint32_t w, h, cap;
    int insz = 0;
    uint8_t* in = NULL;
    uint8_t* outbuf = NULL;
    int fd = -1;
    int rc;

    if(argc < 5) {
        return dup_text("usage: decode <in.h264> <out.nv12> <width> <height>\n");
    }
    w = (uint32_t)strtoul(argv[3], NULL, 0);
    h = (uint32_t)strtoul(argv[4], NULL, 0);
    if(vpu_h264_layout(w, h, &l) != 0 || l.out2_size == 0) {
        snprintf(_msg, sizeof(_msg), "decode: bad dimensions %ux%u\n", w, h);
        return dup_text(_msg);
    }
    cap = l.out2_size;

    in = vfs_readfile(argv[1], &insz);
    if(in == NULL || insz <= 0) {
        if(in != NULL)
            free(in);
        snprintf(_msg, sizeof(_msg), "decode: cannot read %s\n", argv[1]);
        return dup_text(_msg);
    }
    outbuf = (uint8_t*)malloc(cap);
    if(outbuf == NULL) {
        free(in);
        return dup_text("decode: output buffer allocation failed\n");
    }
    memset(outbuf, 0, cap);

    rc = vpu_decode_h264(w, h, in, (uint32_t)insz, outbuf, cap, &out);
    if(rc != 0) {
        snprintf(_msg, sizeof(_msg), "decode failed rc=%d\n", rc);
        free(outbuf);
        free(in);
        return dup_text(_msg);
    }

    fd = open(argv[2], O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if(fd < 0 || write_all(fd, outbuf, out.output_bytes) != 0) {
        if(fd >= 0)
            close(fd);
        free(outbuf);
        free(in);
        return dup_text("decode: cannot write output file\n");
    }
    close(fd);
    free(outbuf);
    free(in);

    snprintf(_msg, sizeof(_msg),
             "decoded %ux%u stride=%u out_bytes=%u consumed=%u picture_type=%u\n",
             out.width, out.height, out.stride, out.output_bytes,
             out.input_consumed, out.picture_type);
    return dup_text(_msg);
}

static char* vpu_cmd(vdevice_t* dev, int from_pid, int argc, char** argv, void* p) {
    (void)dev;
    (void)from_pid;
    (void)p;
    if(argc < 1 || argv == NULL || argv[0] == NULL)
        return NULL;
    if(strcmp(argv[0], "status") == 0)
        return vpu_status();
    if(strcmp(argv[0], "help") == 0)
        return dup_text("usage: devcmd /dev/vpu0 <cmd>\n"
                        "  status                          VPU state, stage and firmware version\n"
                        "  probe                           open/close a H.264 decoder session\n"
                        "  decode <in.h264> <out.nv12> <w> <h>  one-shot H.264 decode\n");
    if(strcmp(argv[0], "probe") == 0) {
        int rc = vpu_core_session_probe();
        snprintf(_msg, sizeof(_msg), "session probe: %s (rc=%d)\n", rc == 0 ? "ok" : "failed", rc);
        return dup_text(_msg);
    }
    if(strcmp(argv[0], "decode") == 0)
        return vpu_cmd_decode(argc, argv);
    return NULL;
}

/* ---- streaming client: one shm segment + fcntl BEGIN/STEP/END ------- */

static struct {
    int used;
    int32_t shm_id;
    uint32_t shm_bytes;
    struct vpud_shm_hdr* hdr;
    uint8_t* shm;
    int streaming;
} _client = { .shm_id = -1 };

static int vpud_shm_alloc(void) {
    uint32_t i;

    if(_client.shm != NULL)
        return 0;
    for(i = 0; i < 8; i++) {
        key_t key = (key_t)(0x56504430u + (((uint32_t)getpid() & 0xffffu) << 16) + i);
        int32_t id = shmget(key, (int)VPUD_SHM_TOTAL_BYTES, 0666 | IPC_CREAT | IPC_EXCL);
        void* base;
        if(id < 0)
            continue;
        base = shmat(id, 0, 0);
        if(base == (void*)-1) {
            shmctl(id, IPC_RMID, NULL);
            return -1;
        }
        _client.shm_id = id;
        _client.shm_bytes = VPUD_SHM_TOTAL_BYTES;
        _client.shm = (uint8_t*)base;
        _client.hdr = (struct vpud_shm_hdr*)base;
        memset(base, 0, VPUD_SHM_TOTAL_BYTES);
        _client.hdr->magic = VPUD_SHM_MAGIC;
        return 0;
    }
    return -1;
}

static int vpud_open(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
                     int oflag, void* p) {
    (void)dev; (void)fd; (void)from_pid; (void)info; (void)oflag; (void)p;
    if(_client.used)
        return VFS_ERR_RETRY;
    memset(&_client, 0, sizeof(_client));
    _client.used = 1;
    _client.shm_id = -1;
    return 0;
}

static int vpud_close(vdevice_t* dev, int fd, int from_pid, uint32_t node,
                      fsinfo_t* info, void* p) {
    (void)dev; (void)fd; (void)from_pid; (void)node; (void)info; (void)p;
    if(_client.streaming) {
        vpu_video_end();
        _client.streaming = 0;
    }
    if(_client.shm != NULL) {
        shmdt(_client.shm);
        _client.shm = NULL;
        _client.hdr = NULL;
    }
    if(_client.shm_id >= 0) {
        shmctl(_client.shm_id, IPC_RMID, NULL);
        _client.shm_id = -1;
    }
    _client.used = 0;
    return 0;
}

static int32_t vpud_shm(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
                        int* size, void* p) {
    (void)dev; (void)fd; (void)from_pid; (void)info; (void)p;
    if(!_client.used || vpud_shm_alloc() != 0)
        return -1;
    if(size != NULL)
        *size = (int)_client.shm_bytes;
    return _client.shm_id;
}

static int vpud_fcntl(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
                      int cmd, proto_t* in, proto_t* out, void* p) {
    (void)dev; (void)fd; (void)from_pid; (void)info; (void)p;

    if(cmd == VPUD_FCNTL_INFO) {
        if(out != NULL) {
            PF->addi(out, (int)VPUD_SHM_INPUT_OFF)
              ->addi(out, (int)VPUD_SHM_INPUT_CAP)
              ->addi(out, (int)VPUD_SHM_OUTPUT_OFF)
              ->addi(out, (int)VPUD_SHM_OUTPUT_CAP)
              ->addi(out, (int)VPU_H264_MAX_WIDTH)
              ->addi(out, (int)VPU_H264_MAX_HEIGHT);
        }
        return 0;
    }
    if(cmd == VPUD_FCNTL_BEGIN) {
        int w = 0, h = 0;
        if(in != NULL) {
            w = proto_read_int(in);
            h = proto_read_int(in);
        }
        if(w <= 0 || h <= 0)
            return -1;
        if(_client.streaming) {
            vpu_video_end();
            _client.streaming = 0;
        }
        if(vpu_video_begin((uint32_t)w, (uint32_t)h) != 0)
            return -1;
        _client.streaming = 1;
        if(_client.hdr != NULL) {
            _client.hdr->width = (uint32_t)w;
            _client.hdr->height = (uint32_t)h;
            _client.hdr->out_bytes = 0;
            _client.hdr->accepted = 0;
            _client.hdr->eos_done = 0;
        }
        return 0;
    }
    if(cmd == VPUD_FCNTL_STEP) {
        struct vpu_video_status st;
        int rc;

        if(!_client.streaming || _client.hdr == NULL)
            return -1;
        if(_client.hdr->in_bytes > VPUD_SHM_INPUT_CAP)
            return -1;
        rc = vpu_video_step(_client.shm + VPUD_SHM_INPUT_OFF,
                            _client.hdr->in_bytes,
                            _client.shm + VPUD_SHM_OUTPUT_OFF,
                            VPUD_SHM_OUTPUT_CAP, &st);
        if(rc != 0)
            return -1;
        _client.hdr->out_bytes = st.output_bytes;
        _client.hdr->width = st.width;
        _client.hdr->height = st.height;
        _client.hdr->stride = st.stride;
        _client.hdr->input_consumed = st.input_consumed;
        _client.hdr->picture_type = st.picture_type;
        _client.hdr->flags = st.flags;
        _client.hdr->accepted = st.accepted;
        _client.hdr->eos_done = st.eos_done;
        return 0;
    }
    if(cmd == VPUD_FCNTL_END) {
        if(_client.streaming) {
            vpu_video_end();
            _client.streaming = 0;
        }
        return 0;
    }
    return -1;
}

static int vpu_loop(vdevice_t* dev, void* p) {
    (void)dev;
    (void)p;
    if(!_started) {
        _started = 1;
        _bringup_rc = vpu_core_init();
        if(_bringup_rc != 0)
            slog("vpud: bring-up failed at stage=%s\n", vpu_core_get_stage_name());
        else
            slog("vpud: ready, firmware %s\n", vpu_core_get_firmware_version());
        return 0;
    }
    usleep(200000);
    return 0;
}

int main(int argc, char** argv) {
    const char* mount = argc > 1 ? argv[1] : "/dev/vpu0";
    vdevice_t dev;

    memset(&dev, 0, sizeof(dev));
    strcpy(dev.desc, "gaokun3_iris_vpu");
    dev.cmd = vpu_cmd;
    dev.loop_step = vpu_loop;
    dev.open = vpud_open;
    dev.close = vpud_close;
    dev.shm = vpud_shm;
    dev.fcntl = vpud_fcntl;
    return device_run(&dev, mount, FS_TYPE_CHAR, 0444, false);
}
