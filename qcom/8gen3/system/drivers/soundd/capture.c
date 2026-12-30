/* SPDX-License-Identifier: GPL-2.0-only */
/* DMIC capture ring: queue empty periods to the DSP read endpoint, drain
 * completed periods into snd_read callers.  The graph is prepared once at
 * bring-up but only STARTed on the first read and STOPped after an idle
 * gap, so the microphones are not live while nobody is recording. */
#include "capture.h"
#include "cap_graph.h"
#include "va.h"
#include "dma.h"
#include "protocol.h"
#include "gk_lock.h"
#include <string.h>
#include <stdio.h>
#include <ewoksys/klog.h>
#include "gk_host.h"

enum { CAP_VA=1, CAP_GRAPH, CAP_MAP, CAP_PREPARE, CAP_START, CAP_ACTIVE,
       CAP_STOP, CAP_FLUSH, CAP_CLOSE, CAP_UNMAP, CAP_RELEASE, CAP_FAILED };
enum { SLOT_EMPTY, SLOT_DSP, SLOT_FULL };
#define CAP_TIMEOUT 5000000000ULL
#define CAP_IDLE_NS 1000000000ULL
#define CAP_MAP 0x0100100cU
#define CAP_UNMAP 0x0100100dU
#define CAP_MAP_REPLY 0x02001001U
#define CAP_RD_BUFFER 0x0400100bU
#define CAP_RD_DONE 0x05001005U
#define CAP_CLIENT_PORT 0x10000000U
#define CAP_KICK_RETRY_NS 200000000ULL
static uint64_t capture_next_kick;

static struct {
    libsync_spinlock_s lock;
    unsigned phase, ready, running, fault, cleaning, start_requested;
    unsigned send_at, read_at;
    uint32_t handle, submitted, completed_buffers, drained_buffers;
    uint32_t peak_max, nonzero_buffers, first_nonzero_total;
    uint64_t last_read;
    struct { unsigned state; uint32_t bytes, offset; uint64_t deadline; } slot[GK_AUDIO_CAPTURE_SLOTS];
    uint8_t *buffer;
    gk_audio_send_fn send;
    void *context;
    gk_audio_checkpoint_fn checkpoint;
    unsigned command, waiting;
    int response;
    uint32_t opcode, token, status, control_sequence;
    uint64_t deadline;
    uint8_t packet[GK_AUDIO_CAP_GRAPH_PACKET_BYTES];
} capture = {.lock=LIBSYNC_SPINLOCK_INIT};

unsigned gaokun_audio_capture_ready(void)
{
    libsync_spinlock_acquire(&capture.lock);
    unsigned ready = capture.ready;
    libsync_spinlock_release(&capture.lock);
    return ready;
}
uint64_t gaokun_audio_capture_read(void *data, uint64_t capacity)
{
    if (!data || !capacity || (capacity & 3U)) return 0;
    libsync_spinlock_acquire(&capture.lock);
    if (!capture.ready || capture.fault) {
        libsync_spinlock_release(&capture.lock); return 0;
    }
    capture.last_read = gk_now_ns();
    if (!capture.running) capture.start_requested = 1;
    uint64_t copied = 0;
    while (copied < capacity) {
        unsigned at = capture.read_at;
        if (capture.slot[at].state != SLOT_FULL) break;
        uint32_t avail = capture.slot[at].bytes - capture.slot[at].offset;
        uint32_t take = avail > capacity - copied ? (uint32_t)(capacity - copied) : avail;
        memcpy((uint8_t *)data + copied,
               capture.buffer + at * GK_AUDIO_CAPTURE_PERIOD_BYTES + capture.slot[at].offset, take);
        copied += take;
        capture.slot[at].offset += take;
        if (capture.slot[at].offset >= capture.slot[at].bytes) {
            capture.slot[at].state = SLOT_EMPTY;
            capture.slot[at].bytes = capture.slot[at].offset = 0;
            capture.read_at = (at + 1) % GK_AUDIO_CAPTURE_SLOTS;
            capture.drained_buffers++;
        }
    }
    libsync_spinlock_release(&capture.lock);
    return copied;
}
int gaokun_audio_capture_begin(gk_audio_send_fn send, void *context, gk_audio_checkpoint_fn checkpoint)
{
    if (capture.phase || !send || !checkpoint) return -1;
    capture.send = send; capture.context = context; capture.checkpoint = checkpoint;
    capture.control_sequence = 0x5000;
    capture.phase = CAP_VA;
    return 0;
}
void gaokun_audio_capture_abort(void)
{
    if (!capture.phase || capture.phase == CAP_FAILED) return;
    libsync_spinlock_acquire(&capture.lock);
    capture.ready = 0; capture.fault = 1;
    libsync_spinlock_release(&capture.lock);
    (void)gaokun_audio_va_mute(1);
    capture.phase = CAP_FAILED;
    if (capture.checkpoint) (void)capture.checkpoint("PCM-capture-quarantined");
    slog("gaokun-snd: capture quarantined; uncertain DSP/DMA ownership retained until reboot\n");
}
static void capture_fail(void)
{
    libsync_spinlock_acquire(&capture.lock);
    capture.ready = 0; capture.fault = 1;
    libsync_spinlock_release(&capture.lock);
    (void)capture.checkpoint("PCM-capture-failed");
    slog("gaokun-snd: capture failure phase=%u opcode=%x status=%x\n",
              capture.phase, capture.opcode, capture.status);
    (void)gaokun_audio_va_mute(1);
    if (capture.cleaning) { gaokun_audio_capture_abort(); return; }
    capture.cleaning = 1;
    capture.command = capture.waiting = 0;
    capture.phase = capture.running ? CAP_STOP : CAP_CLOSE;
}
void gaokun_audio_capture_receive(const uint8_t *p, uint32_t bytes)
{
    if (capture.phase == CAP_GRAPH) { gaokun_audio_cap_graph_receive(p, bytes); return; }
    if (!p || bytes < 24) return;
    uint32_t h = gk_audio_le32(p), hdr = ((h >> 4) & 15U) * 4;
    if ((h & 15U) || hdr < 24 || hdr > bytes || (h >> 8) != bytes ||
        (gk_audio_le32(p + 4) & GK_AUDIO_GPR_DOMAIN_MASK) != 0x203) return;
    uint32_t op = gk_audio_le32(p + 20), token = gk_audio_le32(p + 16);
    if (op == CAP_RD_DONE && (bytes - hdr == 56 || bytes - hdr == 60) &&
        gk_audio_le32(p + 8) == GK_AUDIO_CAP_SHMEM_IID && gk_audio_le32(p + 12) == CAP_CLIENT_PORT) {
        unsigned data_probe = 0;
        libsync_spinlock_acquire(&capture.lock);
        if (token < GK_AUDIO_CAPTURE_SLOTS && capture.slot[token].state == SLOT_DSP &&
            gk_audio_le32(p + hdr + 4) == GK_AUDIO_CAPTURE_IOVA + token * GK_AUDIO_CAPTURE_PERIOD_BYTES &&
            gk_audio_le32(p + hdr + 8) == GK_AUDIO_DMA_DSP_ADDR_HI &&
            gk_audio_le32(p + hdr + 12) == capture.handle) {
            uint32_t status = gk_audio_le32(p + hdr), size = gk_audio_le32(p + hdr + 16);
            if (status || size > GK_AUDIO_CAPTURE_PERIOD_BYTES) {
                capture.fault = 1;
            } else {
                capture.slot[token].state = SLOT_FULL;
                capture.slot[token].bytes = size;
                capture.completed_buffers++;
                uint32_t peak = 0;
                if (capture.buffer) {
                    const uint8_t *period = capture.buffer + token * GK_AUDIO_CAPTURE_PERIOD_BYTES;
                    for (uint32_t i = 0; i + 1 < size; i += 2) {
                        int32_t sample = (int16_t)gk_audio_le16(period + i);
                        uint32_t magnitude = sample < 0 ? (uint32_t)-sample : (uint32_t)sample;
                        if (magnitude > peak) peak = magnitude;
                    }
                }
                if (peak > capture.peak_max) capture.peak_max = peak;
                if (peak) {
                    capture.nonzero_buffers++;
                    if (!capture.first_nonzero_total) capture.first_nonzero_total = capture.completed_buffers;
                }
                if (capture.completed_buffers <= 4 || !(capture.completed_buffers % 128))
                    slog("gaokun-snd: capture completed slot=%u bytes=%u peak=%u total=%u\n",
                             token, size, peak, capture.completed_buffers);
                if (peak && capture.nonzero_buffers == 1)
                    slog("gaokun-snd: capture first non-zero period slot=%u peak=%u total=%u\n",
                             token, peak, capture.completed_buffers);
                if (capture.completed_buffers == 8) data_probe = 1;
            }
        }
        libsync_spinlock_release(&capture.lock);
        if (data_probe) gaokun_audio_va_data_check("stream");
        return;
    }
    if (capture.waiting && !capture.response && token == capture.token &&
        gk_audio_le32(p + 8) == 1 && gk_audio_le32(p + 12) ==
        (capture.phase == CAP_MAP || capture.phase == CAP_UNMAP ? CAP_CLIENT_PORT : 1)) {
        if (capture.phase == CAP_MAP && op == CAP_MAP_REPLY && bytes - hdr == 4) {
            capture.handle = gk_audio_le32(p + hdr);
            if (capture.handle) capture.response = 1;
        } else if (op == GK_AUDIO_BASIC_RSP && bytes - hdr >= 8 &&
                   gk_audio_le32(p + hdr) == capture.opcode) {
            capture.status = gk_audio_le32(p + hdr + 4);
            capture.response = capture.status ? -1 : 1;
        }
    }
}
static int capture_command(unsigned phase)
{
    uint32_t bytes;
    if (!capture.command) {
        capture.token = ++capture.control_sequence;
        if (phase == CAP_MAP || phase == CAP_UNMAP) {
            bytes = phase == CAP_MAP ? 44 : 28;
            memset(capture.packet, 0, bytes);
            gk_audio_put32(capture.packet, (bytes << 8) | 0x60);
            gk_audio_put32(capture.packet + 4, 0x302);
            gk_audio_put32(capture.packet + 8, CAP_CLIENT_PORT);
            gk_audio_put32(capture.packet + 12, 1);
            gk_audio_put32(capture.packet + 16, capture.token);
            gk_audio_put32(capture.packet + 20, phase == CAP_MAP ? CAP_MAP : CAP_UNMAP);
            if (phase == CAP_MAP) {
                gk_audio_put16(capture.packet + 24, 3);
                gk_audio_put16(capture.packet + 26, 1);
                gk_audio_put32(capture.packet + 32, GK_AUDIO_CAPTURE_IOVA);
                gk_audio_put32(capture.packet + 36, GK_AUDIO_DMA_DSP_ADDR_HI);
                gk_audio_put32(capture.packet + 40, GK_AUDIO_CAPTURE_DMA_BYTES);
            } else {
                gk_audio_put32(capture.packet + 24, capture.handle);
            }
        } else {
            bytes = gk_audio_cap_graph_packet(capture.packet, sizeof(capture.packet), 5, capture.token);
            uint32_t op = phase == CAP_PREPARE ? 0x01001001 : phase == CAP_START ? 0x01001002 :
                          phase == CAP_STOP ? 0x01001003 : phase == CAP_FLUSH ? 0x01001005 : 0x01001004;
            gk_audio_put32(capture.packet + 20, op);
        }
        capture.opcode = gk_audio_le32(capture.packet + 20);
        capture.deadline = gk_now_ns() + CAP_TIMEOUT;
        capture.response = capture.waiting = capture.status = 0;
        capture.command = bytes;
        char stage[64]; snprintf(stage, sizeof(stage), "PCM-cap-command-%x", capture.opcode);
        if (capture.checkpoint(stage)) return -1;
    }
    if (!capture.waiting) {
        int rc = capture.send(capture.context, capture.packet, capture.command);
        if (rc < 0) return -1;
        if (!rc) {
            capture.waiting = 1;
            capture.deadline = gk_now_ns() + CAP_TIMEOUT;
            slog("gaokun-snd: capture command sent opcode=%x token=%u\n", capture.opcode, capture.token);
        }
    }
    if (capture.response) {
        int rc = capture.response < 0 ? -1 : 0;
        slog("gaokun-snd: capture command reply opcode=%x token=%u status=%x handle=%x\n",
                 capture.opcode, capture.token, capture.status, capture.handle);
        capture.command = capture.waiting = 0;
        return rc;
    }
    return gk_now_ns() < capture.deadline ? 1 : -1;
}
static int capture_submit(void)
{
    for (unsigned sent = 0; sent < GK_AUDIO_CAPTURE_SLOTS; sent++) {
        uint8_t p[56] = {0};
        libsync_spinlock_acquire(&capture.lock);
        unsigned at = capture.send_at;
        if (capture.slot[at].state != SLOT_EMPTY) {
            libsync_spinlock_release(&capture.lock); break;
        }
        capture.slot[at].state = SLOT_DSP;
        capture.slot[at].deadline = gk_now_ns() + CAP_TIMEOUT;
        libsync_spinlock_release(&capture.lock);
        gk_audio_put32(p, (sizeof(p) << 8) | 0x60); gk_audio_put32(p + 4, 0x302);
        gk_audio_put32(p + 8, CAP_CLIENT_PORT); gk_audio_put32(p + 12, GK_AUDIO_CAP_SHMEM_IID);
        gk_audio_put32(p + 16, at); gk_audio_put32(p + 20, CAP_RD_BUFFER);
        gk_audio_put32(p + 24, GK_AUDIO_CAPTURE_IOVA + at * GK_AUDIO_CAPTURE_PERIOD_BYTES);
        gk_audio_put32(p + 28, GK_AUDIO_DMA_DSP_ADDR_HI);
        gk_audio_put32(p + 32, capture.handle);
        gk_audio_put32(p + 36, GK_AUDIO_CAPTURE_PERIOD_BYTES);
        gaokun_audio_dma_publish();
        int rc = capture.send(capture.context, p, sizeof(p));
        libsync_spinlock_acquire(&capture.lock);
        if (rc > 0) capture.slot[at].state = SLOT_EMPTY;
        else if (!rc) capture.send_at = (at + 1) % GK_AUDIO_CAPTURE_SLOTS;
        libsync_spinlock_release(&capture.lock);
        if (rc < 0) return -1;
        if (rc > 0) break;
        capture.submitted++;
        if (capture.submitted <= 4 || !(capture.submitted % 128))
            slog("gaokun-snd: capture queued slot=%u total=%u\n", at, capture.submitted);
    }
    return 0;
}
int gaokun_audio_capture_poll(void)
{
    if (!capture.phase || capture.phase == CAP_FAILED) return -1;
    int rc;
    switch (capture.phase) {
    case CAP_VA:
        if (gaokun_audio_va_open(capture.checkpoint)) { capture_fail(); break; }
        if (gaokun_audio_cap_graph_open(capture.send, capture.context, capture.checkpoint)) { capture_fail(); break; }
        capture.phase = CAP_GRAPH;
        break;
    case CAP_GRAPH:
        rc = gaokun_audio_cap_graph_poll();
        if (rc < 0) { capture_fail(); break; }
        if (!rc) capture.phase = CAP_MAP;
        break;
    case CAP_MAP:
        rc = capture_command(CAP_MAP);
        if (rc < 0) { capture_fail(); break; }
        if (!rc) {
            if (!capture.handle || !(capture.buffer = gaokun_audio_dma_capture_buffer())) { capture_fail(); break; }
            capture.phase = CAP_PREPARE;
        }
        break;
    case CAP_PREPARE: case CAP_START: case CAP_STOP: case CAP_FLUSH: case CAP_CLOSE:
        if (capture.phase == CAP_CLOSE && !gaokun_audio_cap_graph_is_open()) rc = 0;
        else rc = capture_command(capture.phase);
        if (rc < 0) { capture_fail(); break; }
        if (rc) break;
        if (capture.phase == CAP_PREPARE) {
            if (gaokun_audio_va_mute(1)) { capture_fail(); break; }
            if (capture.checkpoint("PCM-cap-ready-48k-stereo")) { capture_fail(); break; }
            libsync_spinlock_acquire(&capture.lock);
            capture.ready = 1;
            libsync_spinlock_release(&capture.lock);
            capture.phase = CAP_ACTIVE;
            slog("gaokun-snd: capture ready 48000Hz S16_LE stereo; idle until first read\n");
        } else if (capture.phase == CAP_START) {
            if (gaokun_audio_va_mute(0)) { capture_fail(); break; }
            gaokun_audio_va_dmic_kick();
            libsync_spinlock_acquire(&capture.lock);
            capture.running = 1;
            capture.send_at = capture.read_at = 0;
            memset(capture.slot, 0, sizeof(capture.slot));
            capture.last_read = gk_now_ns();
            libsync_spinlock_release(&capture.lock);
            capture_next_kick = gk_now_ns() + CAP_KICK_RETRY_NS;
            capture.phase = CAP_ACTIVE;
            slog("gaokun-snd: capture started; queuing %u read periods\n", GK_AUDIO_CAPTURE_SLOTS);
        } else if (capture.phase == CAP_STOP) {
            capture.running = 0; capture.phase = CAP_FLUSH;
        } else if (capture.phase == CAP_FLUSH) {
            if (gaokun_audio_va_mute(1)) { capture_fail(); break; }
            libsync_spinlock_acquire(&capture.lock);
            memset(capture.slot, 0, sizeof(capture.slot));
            capture.send_at = capture.read_at = 0;
            uint32_t periods = capture.completed_buffers, nonzero = capture.nonzero_buffers;
            uint32_t peak_max = capture.peak_max, first_nonzero = capture.first_nonzero_total;
            libsync_spinlock_release(&capture.lock);
            capture.phase = capture.cleaning ? CAP_CLOSE : CAP_ACTIVE;
            slog("gaokun-snd: capture idle; microphones muted periods=%u nonzero=%u peak_max=%u first_nonzero=%u\n",
                     periods, nonzero, peak_max, first_nonzero);
        } else {
            gaokun_audio_cap_graph_close_confirmed();
            if (capture.handle) { capture.phase = CAP_UNMAP; }
            else {
                if (gaokun_audio_va_close()) { gaokun_audio_capture_abort(); break; }
                capture.phase = CAP_FAILED;
                (void)capture.checkpoint("PCM-capture-stopped");
            }
        }
        break;
    case CAP_ACTIVE: {
        libsync_spinlock_acquire(&capture.lock);
        unsigned start = capture.start_requested, fault = capture.fault, running = capture.running;
        unsigned nonzero = capture.nonzero_buffers;
        uint64_t now = gk_now_ns(), last = capture.last_read;
        for (unsigned i = 0; i < GK_AUDIO_CAPTURE_SLOTS; i++)
            if (capture.slot[i].state == SLOT_DSP && now >= capture.slot[i].deadline) fault = 1;
        capture.start_requested = 0;
        libsync_spinlock_release(&capture.lock);
        if (fault) { gaokun_audio_dma_dump_fault(); capture_fail(); break; }
        if (!running) {
            if (start) capture.phase = CAP_START;
            break;
        }
        if (now - last >= CAP_IDLE_NS) { capture.phase = CAP_STOP; break; }
        if (!nonzero && now >= capture_next_kick) {
            /* The first divider handshake can land before the AFE VA port is
             * clocking; retry until real DMIC data arrives. */
            gaokun_audio_va_dmic_kick_quiet();
            capture_next_kick = now + CAP_KICK_RETRY_NS;
        }
        if (capture_submit()) capture_fail();
        break;
    }
    case CAP_UNMAP:
        rc = capture_command(CAP_UNMAP);
        if (rc < 0) { gaokun_audio_capture_abort(); break; }
        if (!rc) {
            capture.handle = 0; capture.buffer = 0;
            if (gaokun_audio_va_close()) { gaokun_audio_capture_abort(); break; }
            capture.phase = CAP_FAILED;
            (void)capture.checkpoint("PCM-capture-stopped");
        }
        break;
    default: gaokun_audio_capture_abort(); break;
    }
    return capture.phase == CAP_FAILED ? -1 : 0;
}