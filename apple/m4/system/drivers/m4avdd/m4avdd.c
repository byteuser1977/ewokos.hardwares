/* Apple AVD hardware video decoder device (/dev/avd). */
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/errno.h>
#include <ewoksys/vdevice.h>
#include <ewoksys/proc.h>
#include <ewoksys/proto.h>
#include "avd_h264.h"

#define AVD_CMD_OPEN   0x2101
#define AVD_CMD_DECODE 0x2102
#define AVD_CMD_CLOSE  0x2103
#define AVD_CMD_INFO   0x2104

struct avd_open_req {
    int32_t codec;
    uint32_t extra_len;
};

struct avd_decode_req {
    int64_t pts;
    uint32_t len;
    uint32_t reserved;
};

struct avd_info_reply {
    int32_t status;
    int32_t width;
    int32_t height;
    int32_t stride;
};

struct avd_frame_reply {
    int32_t status;
    int32_t width;
    int32_t height;
    int32_t stride;
    int32_t bytes;
    int64_t pts;
    int32_t reserved;
};

static pthread_mutex_t _lock = PTHREAD_MUTEX_INITIALIZER;
static int _opened;
static int _codec;

static int avd_open(vdevice_t* dev, int pid, const char* fname, int flags, void* p) {
    (void)dev; (void)pid; (void)fname; (void)flags; (void)p;
    return 0;
}

static int avd_dev_cntl(vdevice_t* dev, int from_pid, int cmd, proto_t* in,
        proto_t* ret, void* p) {
    (void)dev; (void)from_pid; (void)p;
    pthread_mutex_lock(&_lock);
    int result = 0;
    switch (cmd) {
    case AVD_CMD_OPEN: {
        int codec = 0;
        if (!in || proto_read_to(in, &codec, sizeof(codec)) != (int)sizeof(codec)) {
            result = -EINVAL;
            break;
        }
        int extra_len = 0;
        void* extra = proto_read(in, &extra_len);
        if (extra_len < 0)
            extra_len = 0;
        result = avd_stream_open(codec, (const uint8_t*)extra, (uint32_t)extra_len);
        if (result == 0) {
            _opened = 1;
            _codec = codec;
        }
        struct avd_info_reply rep;
        memset(&rep, 0, sizeof(rep));
        rep.status = result;
        if (result == 0)
            avd_stream_get_info(NULL, &rep.width, &rep.height, &rep.stride);
        PF->add(ret, &rep, sizeof(rep));
        result = 0;
        break;
    }
    case AVD_CMD_DECODE: {
        int64_t pts = proto_read_int64(in);
        int len = 0;
        void* data = proto_read(in, &len);
        if (!_opened || data == NULL || len <= 0 || len > (32 << 20)) {
            result = -EINVAL;
            break;
        }
        int width = 0, height = 0, stride = 0;
        int info_rc = avd_stream_get_info(NULL, &width, &height, &stride);
        uint32_t cap = (info_rc == 0 && stride > 0) ?
            (uint32_t)stride * (uint32_t)height * 3 / 2 + 4096 : 0;
        if (cap == 0)
            cap = 32u << 20; /* first in-band SPS/PPS packet, dimensions unknown */
        uint8_t* frame = (uint8_t*)malloc(cap);
        uint32_t out_len = 0;
        int r = avd_stream_decode((const uint8_t*)data, (uint32_t)len,
                frame, cap, &out_len, &width, &height, &stride);
        struct avd_frame_reply rep;
        memset(&rep, 0, sizeof(rep));
        rep.status = r;
        rep.pts = pts;
        rep.width = width;
        rep.height = height;
        rep.stride = stride;
        rep.bytes = (int32_t)out_len;
        if (r == 0 && out_len > 0) {
            if (frame == NULL || out_len > cap) {
                rep.status = -ENOMEM;
                rep.bytes = 0;
            } else {
                PF->add(ret, &rep, sizeof(rep));
                PF->add(ret, frame, out_len);
            }
        } else {
            PF->add(ret, &rep, sizeof(rep));
        }
        free(frame);
        result = 0;
        break;
    }
    case AVD_CMD_CLOSE:
        avd_stream_close();
        _opened = 0;
        break;
    case AVD_CMD_INFO: {
        struct avd_info_reply rep;
        memset(&rep, 0, sizeof(rep));
        rep.status = _opened ? 0 : -ENODEV;
        if (_opened)
            avd_stream_get_info(&_codec, &rep.width, &rep.height, &rep.stride);
        PF->add(ret, &rep, sizeof(rep));
        break;
    }
    default:
        result = -ENOTTY;
        break;
    }
    pthread_mutex_unlock(&_lock);
    if (result == 0)
        return 0;
    return result;
}

int main(int argc, char** argv) {
    const char* mnt = argc > 1 ? argv[1] : "/dev/avd";
    vdevice_t dev;
    memset(&dev, 0, sizeof(dev));
    strcpy(dev.desc, "m4-avd");
    dev.open = avd_open;
    dev.dev_cntl = avd_dev_cntl;
    return device_run(&dev, mnt, FS_TYPE_CHAR, 0666, false);
}
