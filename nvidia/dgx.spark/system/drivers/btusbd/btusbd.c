#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdlib.h>
#include <fcntl.h>
#include <sys/time.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>
#include <ewoksys/dma.h>
#include <dgx_spark.h>

#define MMIO_VA 0x6C000000ULL

struct trb {
    volatile uint32_t lo;
    volatile uint32_t hi;
    volatile uint32_t status;
    volatile uint32_t ctrl;
} __attribute__((packed));

static volatile uint8_t* mm;
static uint32_t op_base, rt_base, db_base;
static uint8_t* dcbaa;
static uint64_t dcbaa_pa;
static struct trb* cmd_ring;
static uint64_t cmd_ring_pa;
static uint32_t cmd_idx, cmd_cycle = 1;
static struct trb* ev_ring;
static uint64_t ev_ring_pa;
static uint32_t ev_idx, ev_cycle = 1;
static uint8_t* erst;
static uint64_t erst_pa;
static uint8_t* devctx;
static uint64_t devctx_pa;
static uint8_t* inctx;
static uint64_t inctx_pa;
static struct trb* ep0_ring;
static uint64_t ep0_ring_pa;
static uint32_t ep_idx, ep_cycle = 1;
static uint8_t* databuf;
static uint64_t databuf_pa;
static uint8_t* scratch;
static uint64_t scratch_pa;
static struct trb* ep_ring[6];
static uint64_t ep_ring_pa[6];
static uint8_t* ep_buf[6];
static uint64_t ep_buf_pa[6];
static uint32_t ep_enq[6], ep_cycle_b[6];
static uint64_t ep0_status_pa;
static uint32_t ep0_req_len;
static uint32_t ep0_got;

#define PORTSC_CCS       (1u << 0)
#define PORTSC_PED       (1u << 1)
#define PORTSC_PR        (1u << 4)
#define PORTSC_PP        (1u << 9)
#define PORTSC_SPEED(v)  (((v) >> 10) & 0xfu)
#define PORTSC_PEC       (1u << 18)
#define PORTSC_PRC       (1u << 21)
#define PORTSC_PLS(v)    (((v) >> 5) & 0xfu)
#define PORTSC_CHANGE_BITS (0x7fu << 17)
#define PORTSC_RO_MASK   (PORTSC_CCS | (1u << 3) | (0xfu << 10) | (1u << 30))
#define PORTSC_RWS_MASK  ((0xfu << 5) | PORTSC_PP | (3u << 14) | (7u << 25))
#define PORTSC_PRESERVE  (PORTSC_RO_MASK | PORTSC_RWS_MASK)

static void logmsg(const char* fmt, ...) {
    char buf[256];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    klog("%s", buf);
    (void)write(1, buf, strlen(buf));
}

static inline uint32_t r32(uint32_t off) { return *(volatile uint32_t*)(mm + off); }
static inline void w32(uint32_t off, uint32_t v) { *(volatile uint32_t*)(mm + off) = v; }
static inline uint64_t r64(uint32_t off) { return *(volatile uint64_t*)(mm + off); }
static inline void w64(uint32_t off, uint64_t v) { *(volatile uint64_t*)(mm + off) = v; }

static uint8_t* alloc_buf(uint32_t sz, uint64_t* pa) {
    ewokos_addr_t va = dma_alloc(sz);
    if (va == 0) return NULL;
    *pa = (uint64_t)dma_phy_addr(va);
    memset((void*)(uintptr_t)va, 0, sz);
    return (uint8_t*)(uintptr_t)va;
}

static int wait_clear(uint32_t off, uint32_t mask, int loops) {
    int i;
    for (i = 0; i < loops; i++) {
        if (!(r32(off) & mask)) return 0;
        usleep(100);
    }
    return -1;
}

static int wait_set(uint32_t off, uint32_t mask, int loops) {
    int i;
    for (i = 0; i < loops; i++) {
        if (r32(off) & mask) return 0;
        usleep(100);
    }
    return -1;
}

static void put_link(struct trb* t, uint64_t next_pa, uint32_t cycle) {
    t->lo = (uint32_t)(next_pa & 0xffffffffu);
    t->hi = (uint32_t)(next_pa >> 32);
    t->status = 0;
    t->ctrl = (6u << 10) | (1u << 1) | (cycle & 1u);
}


/* ---- generic ring push with link-TRB wrap ---- */
static uint64_t ring_push(struct trb* ring, uint64_t pa, uint32_t* idx,
        uint32_t* cyc, uint32_t d0, uint32_t d1, uint32_t d2, uint32_t d3) {
    uint32_t i = *idx;
    struct trb* t = &ring[i];
    uint64_t tpa = pa + (uint64_t)i * 16u;
    t->lo = d0;
    t->hi = d1;
    t->status = d2;
    __sync_synchronize();
    t->ctrl = d3 | (*cyc & 1u);
    (*idx)++;
    if (*idx >= 255u) {
        struct trb* l = &ring[255];
        l->lo = (uint32_t)(pa & 0xffffffffu);
        l->hi = (uint32_t)(pa >> 32);
        l->status = 0;
        __sync_synchronize();
        l->ctrl = (6u << 10) | (1u << 1) | (*cyc & 1u);
        *idx = 0;
        *cyc ^= 1u;
    }
    return tpa;
}

/* ---- H4 frame assembly + RX ring ---- */
#define BT_RX_RING 65536u

typedef struct {
    uint8_t* buf;
    uint32_t cap;
    uint32_t have;
    uint32_t want;
    uint8_t h4;
} h4_asm_t;

static uint8_t h4_rx[BT_RX_RING];
static uint32_t h4_rx_r, h4_rx_w, h4_rx_drop;
static uint8_t h4_evt_buf[512], h4_acl_buf[4096];
static h4_asm_t h4_evt, h4_acl;

static uint32_t h4_rx_free(void) {
    return BT_RX_RING - (h4_rx_w - h4_rx_r) - 1u;
}

static void h4_reset(void) {
    h4_rx_r = h4_rx_w = 0;
    h4_evt.have = h4_evt.want = 0;
    h4_acl.have = h4_acl.want = 0;
}

static void h4_init(void) {
    memset(&h4_evt, 0, sizeof(h4_evt));
    memset(&h4_acl, 0, sizeof(h4_acl));
    h4_evt.buf = h4_evt_buf;
    h4_evt.cap = sizeof(h4_evt_buf);
    h4_evt.h4 = 0x04;
    h4_acl.buf = h4_acl_buf;
    h4_acl.cap = sizeof(h4_acl_buf);
    h4_acl.h4 = 0x02;
    h4_reset();
}

static void h4_emit(const h4_asm_t* a) {
    uint32_t need = 1u + a->want;
    uint32_t w;
    uint32_t i;
    if (h4_rx_free() < need) {
        h4_rx_drop++;
        return;
    }
    w = h4_rx_w % BT_RX_RING;
    h4_rx[w] = a->h4;
    for (i = 0; i < a->want; i++) {
        w = (h4_rx_w + 1u + i) % BT_RX_RING;
        h4_rx[w] = a->buf[i];
    }
    h4_rx_w += need;
}

static void h4_feed(h4_asm_t* a, const uint8_t* data, uint32_t len) {
    uint32_t i;
    for (i = 0; i < len; i++) {
        if (a->have >= a->cap) {
            a->have = 0;
            a->want = 0;
        }
        a->buf[a->have++] = data[i];
        if (a->want == 0) {
            if (a->h4 == 0x04 && a->have >= 2) {
                a->want = 2u + a->buf[1];
                if (a->want > a->cap) {
                    a->have = 0;
                    a->want = 0;
                    continue;
                }
            } else if (a->h4 == 0x02 && a->have >= 4) {
                a->want = 4u + (uint32_t)a->buf[2] +
                        ((uint32_t)a->buf[3] << 8);
                if (a->want > a->cap) {
                    a->have = 0;
                    a->want = 0;
                    continue;
                }
            }
        }
        if (a->want != 0 && a->have == a->want) {
            h4_emit(a);
            a->have = 0;
            a->want = 0;
        }
    }
}

/* ---- endpoint rings and event dispatch ---- */
static int async_mode;
static int ep0_done;
static uint32_t ep0_code, ep0_short_left;
static uint32_t ep_td_len[6];
static volatile int xfer_done[6];
static volatile uint32_t xfer_code[6], xfer_resid[6];
static volatile int cmd_done;
static volatile uint32_t cmd_code, cmd_slot;
static uint32_t _slot_id;
static uint32_t _vid = 0, _pid = 0;
static int _claimed, _ready;

static void arm_ep_in_locked(uint32_t slot, uint32_t dci, uint32_t len) {
    if (!ep_ring[dci] || len == 0 || len > 4096)
        return;
    memset(ep_buf[dci], 0, len);
    ep_td_len[dci] = len;
    ring_push(ep_ring[dci], ep_ring_pa[dci], &ep_enq[dci],
            &ep_cycle_b[dci], (uint32_t)ep_buf_pa[dci],
            (uint32_t)(ep_buf_pa[dci] >> 32), len,
            (1u << 10) | (1u << 2) | (1u << 5));
    __sync_synchronize();
    w32(db_base + slot * 4u, dci);
}

static int drain_events_locked(void) {
    int count = 0;
    for (;;) {
        struct trb* e = &ev_ring[ev_idx];
        uint32_t ctrl = e->ctrl;
        uint32_t status, d0, d1, type, code;
        if ((ctrl & 1u) != ev_cycle)
            break;
        status = e->status;
        d0 = e->lo;
        d1 = e->hi;
        __sync_synchronize();
        ev_idx++;
        if (ev_idx >= 256) {
            ev_idx = 0;
            ev_cycle ^= 1;
        }
        w64(rt_base + 0x38,
                (uint64_t)(ev_ring_pa + (uint64_t)ev_idx * 16u) |
                (1ULL << 3));
        count++;
        type = (ctrl >> 10) & 0x3fu;
        code = (status >> 24) & 0xffu;
        if (type == 33) {
            cmd_done = 1;
            cmd_code = code;
            cmd_slot = (ctrl >> 24) & 0xffu;
            continue;
        }
        if (type == 32) {
            uint32_t slot = (ctrl >> 24) & 0xffu;
            uint32_t dci = (ctrl >> 16) & 0x1fu;
            uint32_t resid = status & 0xffffffu;
            uint64_t trb = (uint64_t)d0 | ((uint64_t)d1 << 32);
            if (dci == 1) {
                if (trb == ep0_status_pa) {
                    ep0_done = 1;
                    ep0_code = code;
                    if (code == 13 && resid <= ep0_req_len)
                        ep0_got = ep0_req_len - resid;
                    else if (code == 1 && ep0_short_left <= ep0_req_len)
                        ep0_got = ep0_req_len - ep0_short_left;
                    else
                        ep0_got = 0;
                } else if (code == 13) {
                    ep0_short_left = resid;
                }
                continue;
            }
            if ((dci == 3 || dci == 5) && async_mode) {
                uint32_t req = ep_td_len[dci];
                uint32_t got = ((code == 1 || code == 13) && resid <= req) ?
                        req - resid : 0;
                if (got > 0) {
                    __sync_synchronize();
                    h4_feed(dci == 3 ? &h4_evt : &h4_acl,
                            ep_buf[dci], got);
                }
                if ((code == 1 || code == 13) && slot == _slot_id)
                    arm_ep_in_locked(slot, dci, dci == 3 ? 260u : 2048u);
                continue;
            }
            if (dci < 6) {
                xfer_done[dci] = 1;
                xfer_code[dci] = code;
                xfer_resid[dci] = resid;
            }
            continue;
        }
    }
    return count;
}

static int cmd_submit(uint32_t lo, uint32_t hi, uint32_t ctrl_hi,
        uint32_t* out_slot, uint32_t* out_code) {
    int i;
    cmd_done = 0;
    cmd_code = 0;
    cmd_slot = 0;
    ring_push(cmd_ring, cmd_ring_pa, &cmd_idx, &cmd_cycle,
            lo, hi, 0, ctrl_hi);
    __sync_synchronize();
    w32(db_base, 0);
    for (i = 0; i < 60000 && !cmd_done; i++) {
        drain_events_locked();
        if (!cmd_done)
            usleep(100);
    }
    if (out_slot) *out_slot = cmd_slot;
    if (out_code) *out_code = cmd_code;
    return cmd_done ? 0 : -1;
}

static int ep0_xfer(const uint8_t setup[8], int len, int dir_in) {
    uint32_t slo = (uint32_t)setup[0] | ((uint32_t)setup[1] << 8) |
            ((uint32_t)setup[2] << 16) | ((uint32_t)setup[3] << 24);
    uint32_t shi = (uint32_t)setup[4] | ((uint32_t)setup[5] << 8) |
            ((uint32_t)setup[6] << 16) | ((uint32_t)setup[7] << 24);
    ep0_req_len = (uint32_t)(len > 0 ? len : 0);
    ep0_got = 0;
    ep0_short_left = 0;
    ep0_done = 0;
    ring_push(ep0_ring, ep0_ring_pa, &ep_idx, &ep_cycle, slo, shi, 8,
            (2u << 10) | (1u << 6) |
            (len > 0 ? (dir_in ? (3u << 16) : (2u << 16)) : 0));
    if (len > 0) {
        ring_push(ep0_ring, ep0_ring_pa, &ep_idx, &ep_cycle,
                (uint32_t)(databuf_pa & 0xffffffffu),
                (uint32_t)(databuf_pa >> 32), (uint32_t)len,
                (3u << 10) | (1u << 2) | (dir_in ? (1u << 16) : 0));
    }
    ep0_status_pa = ring_push(ep0_ring, ep0_ring_pa, &ep_idx, &ep_cycle,
            0, 0, 0, (4u << 10) | (1u << 5) |
            ((len == 0 || !dir_in) ? (1u << 16) : 0));
    __sync_synchronize();
    return 0;
}

static int ring_ep0(uint32_t slot, uint32_t* code) {
    int i;
    w32(db_base + slot * 4u, 1);
    for (i = 0; i < 60000 && !ep0_done; i++) {
        drain_events_locked();
        if (!ep0_done)
            usleep(100);
    }
    if (!ep0_done)
        return -1;
    if (code) *code = ep0_code;
    return 0;
}

static int ep0_ctrl_out(uint32_t slot, const uint8_t setup[8],
        const uint8_t* data, uint32_t len) {
    uint32_t code = 0;
    int r;
    if (len > 4096)
        return -1;
    if (len && data)
        memcpy(databuf, data, len);
    ep0_xfer(setup, (int)len, 0);
    r = ring_ep0(slot, &code);
    return (r == 0 && code == 1) ? 0 : -1;
}

static int ep0_ctrl_in(uint32_t slot, const uint8_t setup[8],
        uint8_t* out, uint32_t len, uint32_t* got) {
    uint32_t code = 0;
    int r;
    if (len > 4096)
        return -1;
    ep0_xfer(setup, (int)len, 1);
    r = ring_ep0(slot, &code);
    if (r != 0 || (code != 1 && code != 13))
        return -1;
    if (got) *got = ep0_got;
    if (out && ep0_got)
        memcpy(out, databuf, ep0_got);
    return 0;
}

static int ep_alloc(uint32_t dci) {
    if (dci >= 6)
        return -1;
    if (!ep_ring[dci]) {
        ep_ring[dci] = (struct trb*)alloc_buf(4096, &ep_ring_pa[dci]);
        ep_buf[dci] = alloc_buf(4096, &ep_buf_pa[dci]);
        if (!ep_ring[dci] || !ep_buf[dci])
            return -1;
        put_link(&ep_ring[dci][255], ep_ring_pa[dci], 1);
        ep_enq[dci] = 0;
        ep_cycle_b[dci] = 1;
    }
    return 0;
}

static int configure_ep(uint32_t slot, uint32_t dci, uint32_t eptype,
        uint32_t mps, uint32_t interval_exp, uint32_t esit) {
    uint32_t* slotin;
    uint32_t* epc;
    uint32_t entries;
    uint32_t code = 0;
    int r;
    if (ep_alloc(dci) != 0)
        return -1;
    memset(inctx, 0, 256);
    *(uint32_t*)(inctx + 4) = 1u | (1u << dci);
    memcpy(inctx + 32, devctx, 32);
    slotin = (uint32_t*)(inctx + 32);
    slotin[3] = 0;
    slotin[7] = 0;
    entries = (slotin[0] >> 27) & 0x1fu;
    if (dci > entries)
        entries = dci;
    slotin[0] = (slotin[0] & ~(0x1fu << 27)) | (entries << 27);
    epc = (uint32_t*)(inctx + 32u * (1u + dci));
    epc[0] = interval_exp << 16;
    epc[1] = (3u << 1) | (eptype << 3) | (mps << 16);
    epc[2] = (uint32_t)(ep_ring_pa[dci] | 1u);
    epc[3] = (uint32_t)(ep_ring_pa[dci] >> 32);
    epc[4] = esit ? (mps | (mps << 16)) : mps;
    __sync_synchronize();
    r = cmd_submit((uint32_t)(inctx_pa & 0xffffffffu),
            (uint32_t)(inctx_pa >> 32),
            (slot << 24) | (12u << 10), NULL, &code);
    if (r != 0 || code != 1) {
        logmsg("btusbd: configep dci=%u r=%d code=%u\n", dci, r, code);
        return -1;
    }
    return 0;
}

static uint32_t vendor_read_reg(uint32_t slot, uint32_t reg, uint32_t* ok) {
    uint8_t setup[8];
    uint32_t code = 0;
    uint32_t v = 0;
    int r;
    setup[0] = 0xc0;
    setup[1] = 0x63;
    setup[2] = (uint8_t)((reg >> 16) & 0xff);
    setup[3] = (uint8_t)((reg >> 24) & 0xff);
    setup[4] = (uint8_t)(reg & 0xff);
    setup[5] = (uint8_t)((reg >> 8) & 0xff);
    setup[6] = 4;
    setup[7] = 0;
    memset(databuf, 0, 4);
    ep0_xfer(setup, 4, 1);
    r = ring_ep0(slot, &code);
    if (r != 0 || (code != 1 && code != 13) || ep0_got < 4) {
        if (ok) *ok = 0;
        return 0;
    }
    v = (uint32_t)databuf[0] | ((uint32_t)databuf[1] << 8) |
            ((uint32_t)databuf[2] << 16) | ((uint32_t)databuf[3] << 24);
    if (ok) *ok = 1;
    return v;
}

static int bulk_out_sync(uint32_t slot, const uint8_t* data, uint32_t len) {
    int i;
    if (!ep_ring[4] || len == 0 || len > 4096)
        return -1;
    memcpy(ep_buf[4], data, len);
    xfer_done[4] = 0;
    xfer_code[4] = 0;
    xfer_resid[4] = 0;
    ep_td_len[4] = len;
    ring_push(ep_ring[4], ep_ring_pa[4], &ep_enq[4], &ep_cycle_b[4],
            (uint32_t)ep_buf_pa[4], (uint32_t)(ep_buf_pa[4] >> 32),
            len, (1u << 10) | (1u << 2) | (1u << 5));
    __sync_synchronize();
    w32(db_base + slot * 4u, 4);
    for (i = 0; i < 60000 && !xfer_done[4]; i++) {
        drain_events_locked();
        if (!xfer_done[4])
            usleep(100);
    }
    if (!xfer_done[4])
        return -1;
    if ((xfer_code[4] != 1 && xfer_code[4] != 13) || xfer_resid[4] != 0)
        return -1;
    return 0;
}

/* ---- MediaTek MT7925 Bluetooth firmware download (btmtk WMT) ---- */
#define BMTK_FW_PATH "/usr/lib/firmware/mediatek/mt7925/BT_RAM_CODE_MT7925_1_1_hdr.bin"
#define BMTK_FW_HDR_SIZE 32u
#define BMTK_FW_GD_SIZE 64u
#define BMTK_SEC_MAP_SIZE 64u
#define BMTK_SEC_MAP_COMMON 12u
#define BMTK_SEC_MAP_SEND 52u
#define BMTK_SEC_MAP_OFF_SECOFFSET 4u
#define BMTK_SEC_MAP_OFF_DLSIZE 16u
#define BMTK_GD_OFF_SECTION_NUM 12u
#define BMTK_WMT_OP_PATCH 1u
#define BMTK_WMT_OP_FUNC 6u
#define BMTK_WMT_PATCH_UNDONE 0
#define BMTK_WMT_PATCH_PROGRESS 1
#define BMTK_WMT_PATCH_DONE 2
#define BMTK_WMT_ON_DONE 0
#define BMTK_WMT_ON_PROGRESS 2

typedef struct {
    uint8_t op;
    uint8_t flag;
    uint32_t length;
    uint8_t data[250];
} bmtk_cmd_t;

typedef enum {
    BMTK_FW_FAILED = 0,
    BMTK_FW_SECTION,
    BMTK_FW_PROBE,
    BMTK_FW_PAYLOAD,
    BMTK_FW_ACTIVATION,
    BMTK_FW_DONE
} bmtk_phase_t;

typedef struct {
    const uint8_t* fw;
    uint32_t fw_len;
    uint32_t section_num;
    uint32_t section;
    uint32_t secoffset;
    uint32_t dlsize;
    uint32_t payloadpos;
    uint32_t retry;
    uint32_t pending_length;
    uint64_t not_before;
    bmtk_phase_t phase;
    uint8_t awaiting;
} bmtk_state_t;

static uint64_t mono_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000u + (uint64_t)(tv.tv_usec / 1000u);
}

static uint32_t bmtk_le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
            ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int bmtk_encode(const bmtk_cmd_t* cmd, uint8_t* frame, uint32_t cap) {
    uint32_t length = cmd->length;
    if (!cmd || !frame || length > sizeof(cmd->data) || cap < 8u + length)
        return -1;
    frame[0] = 0x6f;
    frame[1] = 0xfc;
    frame[2] = (uint8_t)(5u + length);
    frame[3] = 1;
    frame[4] = cmd->op;
    frame[5] = (uint8_t)(length + 1u);
    frame[6] = (uint8_t)((length + 1u) >> 8);
    frame[7] = cmd->flag;
    memcpy(frame + 8, cmd->data, length);
    return (int)(8u + length);
}

static int bmtk_decode(const uint8_t* ev, uint32_t len, uint8_t want_op) {
    if (!ev || len < 7u)
        return -1;
    if (ev[0] != 0xe4 || ev[2] != 2 || ev[3] != want_op ||
            (uint32_t)ev[1] + 2u != len)
        return -1;
    {
        uint32_t dlen = (uint32_t)ev[4] | ((uint32_t)ev[5] << 8);
        if (dlen < 1u || dlen + 4u != ev[1])
            return -1;
    }
    if (want_op == BMTK_WMT_OP_PATCH) {
        if (ev[6] == BMTK_WMT_PATCH_DONE) return BMTK_WMT_PATCH_DONE;
        if (ev[6] == BMTK_WMT_PATCH_PROGRESS) return BMTK_WMT_PATCH_PROGRESS;
        return BMTK_WMT_PATCH_UNDONE;
    }
    if (want_op == BMTK_WMT_OP_FUNC) {
        if (len == 7u)
            return ev[6] ? 1 : BMTK_WMT_ON_DONE;
        if (len != 9u)
            return -1;
        {
            uint32_t status = ((uint32_t)ev[7] << 8) | ev[8];
            if (status == 0x0404) return BMTK_WMT_ON_DONE;
            if (status == 0x0420) return BMTK_WMT_ON_PROGRESS;
            return 1;
        }
    }
    return -1;
}

static int bmtk_fw_fail(bmtk_state_t* st) {
    st->phase = BMTK_FW_FAILED;
    st->awaiting = 0;
    st->pending_length = 0;
    return -1;
}

static const uint8_t* bmtk_fw_map(const bmtk_state_t* st, uint32_t sec) {
    return st->fw + BMTK_FW_HDR_SIZE + BMTK_FW_GD_SIZE +
            BMTK_SEC_MAP_SIZE * sec;
}

static void bmtk_select_section(bmtk_state_t* st, uint64_t now_ms) {
    st->retry = 0;
    st->payloadpos = 0;
    st->not_before = 0;
    for (; st->section < st->section_num; st->section++) {
        const uint8_t* map = bmtk_fw_map(st, st->section);
        st->dlsize = bmtk_le32(map + BMTK_SEC_MAP_OFF_DLSIZE);
        if (!st->dlsize)
            continue;
        st->secoffset = bmtk_le32(map + BMTK_SEC_MAP_OFF_SECOFFSET);
        st->phase = BMTK_FW_PROBE;
        return;
    }
    st->phase = BMTK_FW_ACTIVATION;
    st->not_before = now_ms + 120u;
}

static int bmtk_fw_init(bmtk_state_t* st, const uint8_t* fw, uint32_t len) {
    uint32_t sections, i;
    memset(st, 0, sizeof(*st));
    if (!fw || len < BMTK_FW_HDR_SIZE + BMTK_FW_GD_SIZE)
        return -1;
    sections = bmtk_le32(fw + BMTK_FW_HDR_SIZE + BMTK_GD_OFF_SECTION_NUM);
    if (!sections || sections >
            (len - BMTK_FW_HDR_SIZE - BMTK_FW_GD_SIZE) / BMTK_SEC_MAP_SIZE)
        return -1;
    st->fw = fw;
    st->fw_len = len;
    st->section_num = sections;
    for (i = 0; i < sections; i++) {
        const uint8_t* map = bmtk_fw_map(st, i);
        uint32_t off = bmtk_le32(map + BMTK_SEC_MAP_OFF_SECOFFSET);
        uint32_t size = bmtk_le32(map + BMTK_SEC_MAP_OFF_DLSIZE);
        if (size && (off > len || size > len - off))
            return -1;
    }
    st->phase = BMTK_FW_SECTION;
    return 0;
}

static int bmtk_fw_next(bmtk_state_t* st, uint64_t now_ms, bmtk_cmd_t* cmd) {
    if (!st || st->phase == BMTK_FW_FAILED)
        return -1;
    if (!cmd)
        return bmtk_fw_fail(st);
    if (st->awaiting || now_ms < st->not_before)
        return 0;
    if (st->phase == BMTK_FW_SECTION)
        bmtk_select_section(st, now_ms);
    switch (st->phase) {
    case BMTK_FW_PROBE: {
        const uint8_t* map = bmtk_fw_map(st, st->section);
        cmd->op = BMTK_WMT_OP_PATCH;
        cmd->flag = 0;
        cmd->length = BMTK_SEC_MAP_SEND + 1;
        cmd->data[0] = 0;
        memcpy(cmd->data + 1, map + BMTK_SEC_MAP_COMMON, BMTK_SEC_MAP_SEND);
        st->retry++;
        break;
    }
    case BMTK_FW_PAYLOAD: {
        uint32_t left = st->dlsize - st->payloadpos;
        cmd->op = BMTK_WMT_OP_PATCH;
        cmd->length = left > sizeof(cmd->data) ? sizeof(cmd->data) : left;
        cmd->flag = !st->payloadpos ? 1 : (left == cmd->length ? 3 : 2);
        memcpy(cmd->data, st->fw + st->secoffset + st->payloadpos,
                cmd->length);
        break;
    }
    case BMTK_FW_ACTIVATION:
        if (now_ms < st->not_before)
            return 0;
        st->phase = BMTK_FW_DONE;
        return 2;
    case BMTK_FW_DONE:
        return 2;
    default:
        return bmtk_fw_fail(st);
    }
    st->pending_length = cmd->length;
    st->awaiting = 1;
    return 1;
}

static int bmtk_fw_complete(bmtk_state_t* st, int status, uint64_t now_ms) {
    uint32_t length;
    if (!st || st->phase == BMTK_FW_FAILED)
        return -1;
    if (!st->awaiting || status < 0)
        return bmtk_fw_fail(st);
    length = st->pending_length;
    st->awaiting = 0;
    st->pending_length = 0;
    switch (st->phase) {
    case BMTK_FW_PROBE:
        if (status == BMTK_WMT_PATCH_UNDONE) {
            st->phase = BMTK_FW_PAYLOAD;
            st->not_before = 0;
        } else if (status == BMTK_WMT_PATCH_DONE) {
            st->section++;
            bmtk_select_section(st, now_ms);
        } else if (status == BMTK_WMT_PATCH_PROGRESS && st->retry < 20u) {
            st->not_before = now_ms + 100u;
        } else {
            return bmtk_fw_fail(st);
        }
        return 0;
    case BMTK_FW_PAYLOAD:
        if (status == BMTK_WMT_PATCH_PROGRESS)
            return bmtk_fw_fail(st);
        st->payloadpos += length;
        if (st->payloadpos == st->dlsize) {
            st->section++;
            bmtk_select_section(st, now_ms);
        }
        return 0;
    default:
        return bmtk_fw_fail(st);
    }
}

static int bmtk_wmt_roundtrip(uint32_t slot, const bmtk_cmd_t* cmd) {
    uint8_t frame[258];
    uint8_t setup[8] = { 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
    int n = bmtk_encode(cmd, frame, sizeof(frame));
    uint64_t deadline;
    if (n < 0)
        return -1;
    setup[6] = (uint8_t)(n & 0xff);
    setup[7] = (uint8_t)((n >> 8) & 0xff);
    if (ep0_ctrl_out(slot, setup, frame, (uint32_t)n) != 0)
        return -2;
    deadline = mono_ms() + 3000u;
    while (mono_ms() < deadline) {
        uint8_t reply[64];
        uint8_t sin[8] = { 0xc0, 0x01, 48, 0, 0, 0, 64, 0 };
        uint32_t got = 0;
        if (ep0_ctrl_in(slot, sin, reply, sizeof(reply), &got) != 0)
            return -3;
        if (got == 0) {
            usleep(1000);
            continue;
        }
        return bmtk_decode(reply, got, cmd->op);
    }
    return -4;
}

static int bmtk_ep_reset(uint32_t slot) {
    uint8_t val[4] = { 1, 0, 1, 0 };
    uint8_t setup[8] = { 0x5e, 0x02, 0x01, 0x74, 0x90, 0x18, 0x04, 0x00 };
    return ep0_ctrl_out(slot, setup, val, 4);
}

static uint8_t* bmtk_load_fw(uint32_t* out_len) {
    uint32_t cap = 512u * 1024u;
    uint8_t* buf = (uint8_t*)malloc(cap);
    int fd;
    uint32_t len = 0;
    if (!buf)
        return NULL;
    fd = open(BMTK_FW_PATH, O_RDONLY);
    if (fd < 0) {
        free(buf);
        return NULL;
    }
    while (len < cap) {
        int r = (int)read(fd, buf + len, cap - len);
        if (r <= 0)
            break;
        len += (uint32_t)r;
    }
    close(fd);
    if (len == 0) {
        free(buf);
        return NULL;
    }
    *out_len = len;
    return buf;
}

static int bmtk_setup_fw(uint32_t slot, const uint8_t* fw, uint32_t fw_len) {
    bmtk_state_t st;
    bmtk_cmd_t cmd;
    uint32_t iter, last_sec = 0xffffffffu;
    if (bmtk_fw_init(&st, fw, fw_len) < 0)
        return -2;
    logmsg("btmtk: fw len=%u sections=%u\n", fw_len, st.section_num);
    for (iter = 0; iter < 30000; iter++) {
        uint64_t now = mono_ms();
        int res = bmtk_fw_next(&st, now, &cmd);
        if (res < 0) {
            logmsg("btmtk: download failed phase=%u sec=%u\n",
                    (unsigned)st.phase, st.section);
            return -1;
        }
        if (res == 2) {
            bmtk_cmd_t f;
            int status;
            logmsg("btmtk: download done, enabling protocol\n");
            if (bmtk_ep_reset(slot) != 0) {
                logmsg("btmtk: ep reset failed\n");
                return -1;
            }
            memset(&f, 0, sizeof(f));
            f.op = BMTK_WMT_OP_FUNC;
            f.flag = 0;
            f.length = 1;
            f.data[0] = 1;
            status = bmtk_wmt_roundtrip(slot, &f);
            logmsg("btmtk: func ctrl status=%d\n", status);
            return status == 0 ? 0 : -1;
        }
        if (res == 1) {
            int status;
            if (st.section != last_sec) {
                last_sec = st.section;
                logmsg("btmtk: section %u/%u size=%u\n",
                        st.section, st.section_num, st.dlsize);
            }
            status = bmtk_wmt_roundtrip(slot, &cmd);
            if (status < 0) {
                logmsg("btmtk: wmt fail op=%u flag=%u len=%u err=%d\n",
                        cmd.op, cmd.flag, cmd.length, status);
                return -1;
            }
            if (bmtk_fw_complete(&st, status, mono_ms()) < 0) {
                logmsg("btmtk: complete fail phase=%u status=%d\n",
                        (unsigned)st.phase, status);
                return -1;
            }
        } else {
            uint64_t nb = st.not_before;
            if (nb > now) {
                uint64_t wait = nb - now;
                usleep((uint32_t)(wait > 100 ? 100 : wait) * 1000u);
            } else {
                usleep(1000);
            }
        }
    }
    return -1;
}



/* ---- DGX Spark internal MT7925 Bluetooth controller bring-up ---- */

static int bt_hw_init(void) {
    ewokos_addr_t mapped;
    uint32_t hcsp1, max_slots, port = 0, portsc, speed, max_ports;
    uint32_t code = 0, slot = 0, hcs2, n_scratch, k;
    uint32_t total, confval, chip_id = 0, ok = 0;
    dgx_acpi_device_t acpi;
    uint64_t ctrl_pa;
    uint32_t ctrl_size;
    int r, i;
    static const uint32_t regs[4] = {
        0x80000008u, 0x70010200u, 0x80021004u, 0x70010020u
    };

    memset(&acpi, 0, sizeof(acpi));
    strcpy(acpi.hid, DGX_ACPI_BT_XHCI_HID);
    acpi.uid = DGX_ACPI_BT_XHCI_UID;
    if (syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_ACPI_FIND,
                (ewokos_addr_t)&acpi, sizeof(acpi)) != 0 ||
            !acpi.present || acpi.mem_count == 0 ||
            acpi.mem_size[0] < 0x1000) {
        logmsg("btusbd: ACPI %s:%u not found\n",
                DGX_ACPI_BT_XHCI_HID, (unsigned)DGX_ACPI_BT_XHCI_UID);
        return -1;
    }
    ctrl_pa = acpi.mem_base[0];
    ctrl_size = acpi.mem_size[0] > 0x10000ULL ?
            0x10000u : (uint32_t)acpi.mem_size[0];
    logmsg("btusbd: acpi %s:%u pa=0x%llx size=0x%x\n",
            acpi.hid, (unsigned)acpi.uid,
            (unsigned long long)ctrl_pa, (unsigned)ctrl_size);

    mapped = syscall3(SYS_MEM_MAP, (ewokos_addr_t)MMIO_VA,
            (ewokos_addr_t)ctrl_pa, (ewokos_addr_t)ctrl_size);
    if (mapped != MMIO_VA) {
        logmsg("btusbd: MMIO map failed\n");
        return -1;
    }
    mm = (volatile uint8_t*)(uintptr_t)MMIO_VA;
    op_base = mm[0];
    hcsp1 = r32(4);
    rt_base = r32(24);
    db_base = r32(20);
    max_slots = hcsp1 & 0xffu;
    max_ports = (hcsp1 >> 24) & 0xffu;
    if (max_ports > 16)
        max_ports = 16;
    logmsg("btusbd: xhci cap=%u ports=%u slots=%u\n",
            op_base, max_ports, max_slots);

    dcbaa = alloc_buf(4096, &dcbaa_pa);
    cmd_ring = (struct trb*)alloc_buf(4096, &cmd_ring_pa);
    ev_ring = (struct trb*)alloc_buf(4096, &ev_ring_pa);
    erst = alloc_buf(4096, &erst_pa);
    devctx = alloc_buf(4096, &devctx_pa);
    inctx = alloc_buf(4096, &inctx_pa);
    ep0_ring = (struct trb*)alloc_buf(4096, &ep0_ring_pa);
    databuf = alloc_buf(4096, &databuf_pa);
    if (!dcbaa || !cmd_ring || !ev_ring || !erst || !devctx ||
            !inctx || !ep0_ring || !databuf) {
        logmsg("btusbd: dma alloc failed\n");
        return -1;
    }
    put_link(&cmd_ring[255], cmd_ring_pa, 1);
    put_link(&ep0_ring[255], ep0_ring_pa, 1);
    *(uint64_t*)(erst + 0) = ev_ring_pa;
    *(uint16_t*)(erst + 8) = 256;

    w32(op_base + 0, 0);
    wait_set(op_base + 4, 1u, 500);
    w32(op_base + 0, 2);
    wait_clear(op_base + 0, 2u, 1000);
    wait_clear(op_base + 4, 1u << 11, 1000);

    hcs2 = r32(8);
    n_scratch = (((hcs2 >> 21) & 0x1fu) << 5) |
            ((hcs2 >> 27) & 0x1fu);
    if (n_scratch > 0) {
        scratch = alloc_buf(n_scratch * 8, &scratch_pa);
        if (!scratch) {
            logmsg("btusbd: scratchpad array alloc failed\n");
            return -1;
        }
        for (k = 0; k < n_scratch; k++) {
            uint64_t pa = 0;
            uint8_t* pg = alloc_buf(4096, &pa);
            if (!pg) {
                logmsg("btusbd: scratchpad page alloc failed\n");
                return -1;
            }
            *(uint64_t*)(scratch + k * 8) = pa;
        }
        __sync_synchronize();
        *(uint64_t*)dcbaa = scratch_pa;
    }

    w32(op_base + 0x14, 0);
    w32(op_base + 0x38, max_slots & 0xffu);
    w64(op_base + 0x30, dcbaa_pa);
    w64(op_base + 0x18, cmd_ring_pa | 1ULL);
    w32(rt_base + 0x28, 1);
    w64(rt_base + 0x30, erst_pa);
    w64(rt_base + 0x38, ev_ring_pa | (1ULL << 3));
    __sync_synchronize();
    w32(op_base + 0, 1);
    if (wait_clear(op_base + 4, 1u, 1000) != 0) {
        logmsg("btusbd: controller run timeout sts=0x%x\n", r32(op_base + 4));
        return -1;
    }

    for (i = 1; i <= (int)max_ports; i++) {
        uint32_t sc = r32(op_base + 0x400 + (uint32_t)(i - 1) * 0x10);
        if (!(sc & PORTSC_PP)) {
            w32(op_base + 0x400 + (uint32_t)(i - 1) * 0x10,
                    (sc & PORTSC_PRESERVE) | PORTSC_PP);
        }
    }
    for (i = 0; i < 2000 && port == 0; i++) {
        for (uint32_t p = 1; p <= max_ports; p++) {
            uint32_t sc = r32(op_base + 0x400 + (p - 1) * 0x10);
            if (sc & PORTSC_CCS) {
                port = p;
                portsc = sc;
                break;
            }
        }
        if (port == 0)
            usleep(1000);
    }
    if (port == 0) {
        logmsg("btusbd: no connected port (ports=%u)\n", max_ports);
        return -1;
    }
    logmsg("btusbd: connected port%u\n", port);

    portsc = r32(op_base + 0x400 + (port - 1) * 0x10);
    if (!(portsc & PORTSC_PP)) {
        w32(op_base + 0x400 + (port - 1) * 0x10,
                (portsc & PORTSC_PRESERVE) | PORTSC_PP);
    }
    for (i = 0; i < 2000; i++) {
        portsc = r32(op_base + 0x400 + (port - 1) * 0x10);
        if (portsc & PORTSC_CCS)
            break;
        usleep(1000);
    }
    if (!(portsc & PORTSC_CCS)) {
        logmsg("btusbd: no device on port%u portsc=0x%08x\n", port, portsc);
        return -1;
    }
    w32(op_base + 0x400 + (port - 1) * 0x10,
            ((portsc & PORTSC_PRESERVE) & ~PORTSC_CHANGE_BITS) | PORTSC_PR);
    for (i = 0; i < 2000; i++) {
        portsc = r32(op_base + 0x400 + (port - 1) * 0x10);
        if (portsc & PORTSC_PRC)
            break;
        usleep(1000);
    }
    w32(op_base + 0x400 + (port - 1) * 0x10,
            (portsc & PORTSC_PRESERVE) | PORTSC_CHANGE_BITS);
    for (i = 0; i < 2000; i++) {
        portsc = r32(op_base + 0x400 + (port - 1) * 0x10);
        if ((portsc & PORTSC_PED) && (portsc & PORTSC_CCS))
            break;
        usleep(1000);
    }
    usleep(100000);
    speed = PORTSC_SPEED(portsc);
    if (!(portsc & PORTSC_PED) || !(portsc & PORTSC_CCS)) {
        logmsg("btusbd: port reset failed portsc=0x%08x\n", portsc);
        return -1;
    }

    r = cmd_submit(0, 0, 9u << 10, &slot, &code);
    if (r != 0 || code != 1 || slot == 0) {
        logmsg("btusbd: enable slot r=%d code=%u\n", r, code);
        return -1;
    }
    *(uint64_t*)(dcbaa + slot * 8) = devctx_pa;
    __sync_synchronize();

    memset(inctx, 0, 256);
    *(uint32_t*)(inctx + 4) = 3u;
    {
        uint32_t* slotctx = (uint32_t*)(inctx + 32);
        uint32_t* ep0 = (uint32_t*)(inctx + 64);
        slotctx[0] = ((speed & 0xfu) << 20) | (1u << 27);
        slotctx[1] = (port & 0xffu) << 16;
        ep0[0] = 0;
        ep0[1] = (((speed == 1u || speed == 2u) ? 8u : 64u) << 16) |
                (3u << 1) | (4u << 3);
        ep0[2] = (uint32_t)(ep0_ring_pa & 0xffffffffu) | 1u;
        ep0[3] = (uint32_t)(ep0_ring_pa >> 32);
        ep0[4] = 8u;
    }
    __sync_synchronize();
    r = cmd_submit((uint32_t)(inctx_pa & 0xffffffffu),
            (uint32_t)(inctx_pa >> 32),
            (slot << 24) | (11u << 10), NULL, &code);
    if (r != 0 || code != 1) {
        logmsg("btusbd: address device r=%d code=%u\n", r, code);
        return -1;
    }
    _slot_id = slot;

    {
        uint8_t setup[8] = { 0x80, 0x06, 0x00, 0x01, 0x00, 0x00, 0x12, 0x00 };
        ep0_xfer(setup, 18, 1);
        r = ring_ep0(slot, &code);
        if (r != 0 || code != 1 || ep0_got < 18) {
            logmsg("btusbd: device descriptor r=%d code=%u got=%u\n",
                    r, code, ep0_got);
            return -1;
        }
        _vid = (uint16_t)(databuf[8] | ((uint16_t)databuf[9] << 8));
        _pid = (uint16_t)(databuf[10] | ((uint16_t)databuf[11] << 8));
        logmsg("btusbd: usb %04x:%04x class=%02x/%02x/%02x\n",
                _vid, _pid, databuf[4], databuf[5], databuf[6]);
    }

    {
        uint8_t setup[8] = { 0x80, 0x06, 0x00, 0x02, 0x00, 0x00, 0x09, 0x00 };
        ep0_xfer(setup, 9, 1);
        r = ring_ep0(slot, &code);
        if (r != 0 || code != 1) {
            logmsg("btusbd: config header r=%d code=%u\n", r, code);
            return -1;
        }
        total = (uint32_t)(databuf[2] | ((uint32_t)databuf[3] << 8));
        if (total < 9 || total > 512) {
            logmsg("btusbd: bad config length %u\n", total);
            return -1;
        }
        setup[6] = (uint8_t)(total & 0xff);
        setup[7] = (uint8_t)((total >> 8) & 0xff);
        ep0_xfer(setup, (int)total, 1);
        r = ring_ep0(slot, &code);
        if (r != 0 || (code != 1 && code != 13) || ep0_got < total) {
            logmsg("btusbd: config descriptor r=%d code=%u got=%u\n",
                    r, code, ep0_got);
            return -1;
        }
        confval = databuf[5];
        {
            uint8_t cs[8] = { 0x00, 0x09, (uint8_t)confval, 0, 0, 0, 0, 0 };
            ep0_xfer(cs, 0, 0);
            r = ring_ep0(slot, &code);
            if (r != 0 || code != 1) {
                logmsg("btusbd: set config r=%d code=%u\n", r, code);
                return -1;
            }
        }
    }

    for (k = 0; k < 4; k++) {
        uint32_t v = vendor_read_reg(slot, regs[k], &ok);
        if (k == 1)
            chip_id = v;
    }
    if (chip_id == 0x7925u) {
        uint32_t fwlen = 0;
        uint8_t* fw = bmtk_load_fw(&fwlen);
        if (!fw) {
            logmsg("btusbd: bt firmware load failed\n");
            return -1;
        }
        r = bmtk_setup_fw(slot, fw, fwlen);
        free(fw);
        if (r != 0) {
            logmsg("btusbd: btmtk setup failed r=%d\n", r);
            return -1;
        }
    } else {
        logmsg("btusbd: unsupported chip id 0x%08x\n", chip_id);
        return -1;
    }

    if (configure_ep(slot, 3, 7, 16, 0, 1) != 0 ||
            configure_ep(slot, 4, 2, 512, 0, 0) != 0 ||
            configure_ep(slot, 5, 6, 512, 0, 0) != 0) {
        logmsg("btusbd: endpoint configure failed\n");
        return -1;
    }

    h4_init();
    arm_ep_in_locked(slot, 3, 260);
    arm_ep_in_locked(slot, 5, 2048);
    async_mode = 1;
    _claimed = 1;
    _ready = 1;
    logmsg("btusbd: ready %04x:%04x chip=0x%08x\n", _vid, _pid, chip_id);
    return 0;
}

/* ---- EwokOS vdevice /dev/btusb0 serving USBHCI_CMD_* ---- */
#include <ewoksys/vdevice.h>
#include <ewoksys/vfsc.h>
#include <ewoksys/usbhci.h>
#include <pthread.h>

static pthread_mutex_t _bt_lock = PTHREAD_MUTEX_INITIALIZER;

static int bt_dcntl(vdevice_t* dev, int from_pid, int cmd, proto_t* in,
        proto_t* out, void* p) {
    (void)dev;
    (void)from_pid;
    (void)p;
    switch (cmd) {
    case USBHCI_CMD_INFO:
        PF->addi(out, _claimed ? 1 : 0);
        PF->addi(out, _ready ? 1 : 0);
        PF->addi(out, _vid);
        PF->addi(out, _pid);
        return 0;
    case USBHCI_CMD_SETUP:
        return _ready ? 0 : -1;
    case USBHCI_CMD_SEND: {
        int pkt_type;
        int32_t sz = 0;
        void* data;
        int rc = -1;
        if (!_ready)
            return -1;
        pkt_type = proto_read_int(in);
        data = proto_read(in, &sz);
        if (!data || sz <= 0 || sz > 4096)
            return -1;
        pthread_mutex_lock(&_bt_lock);
        if (pkt_type == 0x01) {
            uint8_t setup[8] = { 0x20, 0x00, 0x00, 0x00, 0x00, 0x00,
                    (uint8_t)(sz & 0xff), (uint8_t)((sz >> 8) & 0xff) };
            rc = ep0_ctrl_out(_slot_id, setup, (const uint8_t*)data,
                    (uint32_t)sz);
        } else if (pkt_type == 0x02) {
            rc = bulk_out_sync(_slot_id, (const uint8_t*)data, (uint32_t)sz);
        }
        pthread_mutex_unlock(&_bt_lock);
        return rc;
    }
    case USBHCI_CMD_RECV: {
        int max = proto_read_int(in);
        uint32_t avail, n;
        uint8_t tmp[512];
        if (max <= 0)
            return -1;
        pthread_mutex_lock(&_bt_lock);
        avail = h4_rx_w - h4_rx_r;
        n = avail < (uint32_t)max ? avail : (uint32_t)max;
        while (n > 0) {
            uint32_t step = n > sizeof(tmp) ? (uint32_t)sizeof(tmp) : n;
            uint32_t i;
            for (i = 0; i < step; i++)
                tmp[i] = h4_rx[(h4_rx_r + i) % BT_RX_RING];
            PF->add(out, tmp, step);
            h4_rx_r += step;
            n -= step;
        }
        pthread_mutex_unlock(&_bt_lock);
        return 0;
    }
    case USBHCI_CMD_FLUSH:
        pthread_mutex_lock(&_bt_lock);
        h4_reset();
        pthread_mutex_unlock(&_bt_lock);
        return 0;
    case USBHCI_CMD_DIAG: {
        char s[200];
        snprintf(s, sizeof(s),
                "dgx-xhci-bt claimed=%d ready=%d vid=%04x pid=%04x rx=%u drop=%u",
                _claimed ? 1 : 0, _ready ? 1 : 0, _vid, _pid,
                (unsigned)(h4_rx_w - h4_rx_r), (unsigned)h4_rx_drop);
        PF->add(out, s, strlen(s) + 1);
        return 0;
    }
    default:
        return -1;
    }
}

static char* bt_dev_cmd(vdevice_t* dev, int from_pid, int argc,
        char** argv, void* p) {
    char buf[200];
    (void)dev;
    (void)from_pid;
    (void)p;
    if (argc > 0 && argv != NULL && argv[0] != NULL &&
            strcmp(argv[0], "help") == 0) {
        strcpy(buf, "usage: devcmd /dev/btusb0 diag|info\n");
    } else {
        pthread_mutex_lock(&_bt_lock);
        snprintf(buf, sizeof(buf),
                "dgx-xhci-bt claimed=%d ready=%d vid=%04x pid=%04x rx=%u drop=%u\n",
                _claimed ? 1 : 0, _ready ? 1 : 0, _vid, _pid,
                (unsigned)(h4_rx_w - h4_rx_r), (unsigned)h4_rx_drop);
        pthread_mutex_unlock(&_bt_lock);
    }
    {
        char* ret = (char*)malloc(strlen(buf) + 1);
        if (ret != NULL)
            strcpy(ret, buf);
        return ret;
    }
}

static uint32_t bt_check_poll(vdevice_t* dev, int fd, int from_pid,
        fsinfo_t* node, void* p) {
    (void)dev;
    (void)fd;
    (void)from_pid;
    (void)node;
    (void)p;
    {
        uint32_t ev;
        pthread_mutex_lock(&_bt_lock);
        ev = (h4_rx_w != h4_rx_r) ? VFS_EVT_RD : 0;
        pthread_mutex_unlock(&_bt_lock);
        return ev;
    }
}

static void* bt_worker(void* arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&_bt_lock);
        drain_events_locked();
        pthread_mutex_unlock(&_bt_lock);
        usleep(1000);
    }
    return NULL;
}

int main(int argc, char** argv) {
    const char* mnt = (argc > 1) ? argv[1] : "/dev/btusb0";
    vdevice_t dev;
    pthread_t tid;

    if (bt_hw_init() != 0) {
        logmsg("btusbd: hardware init failed\n");
        return 1;
    }
    if (pthread_create(&tid, NULL, bt_worker, NULL) != 0) {
        logmsg("btusbd: worker create failed\n");
        return 1;
    }
    pthread_detach(tid);

    memset(&dev, 0, sizeof(dev));
    strcpy(dev.desc, "btusb");
    dev.dev_cntl = bt_dcntl;
    dev.cmd = bt_dev_cmd;
    dev.check_poll_events = bt_check_poll;
    device_run(&dev, mnt, FS_TYPE_CHAR, 0666, false);
    return 0;
}
