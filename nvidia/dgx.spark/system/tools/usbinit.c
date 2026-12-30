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

static int wait_event(uint32_t want_type, uint32_t* out_slot,
        uint32_t* out_code, uint32_t* out_ep, uint32_t* out_residue) {
    int i;
    for (i = 0; i < 60000; i++) {
        struct trb* e = &ev_ring[ev_idx];
        uint32_t ctrl = e->ctrl;
        if ((ctrl & 1u) == ev_cycle) {
            uint32_t status = e->status;
            uint32_t type = (ctrl >> 10) & 0x3f;
            uint32_t code = (status >> 24) & 0xff;
            uint32_t slot = (ctrl >> 24) & 0xff;
            uint32_t ep = (ctrl >> 16) & 0x1f;
            __sync_synchronize();
            ev_idx++;
            if (ev_idx >= 256) { ev_idx = 0; ev_cycle ^= 1; }
            w64(rt_base + 0x38, (uint64_t)(ev_ring_pa + (uint64_t)ev_idx * 16) | (1ULL << 3));
            if (type == want_type) {
                if (out_slot) *out_slot = slot;
                if (out_code) *out_code = code;
                if (out_ep) *out_ep = ep;
                if (out_residue) *out_residue = status & 0xffffffu;
                return 0;
            }
            logmsg("usbinit: skip ev type=%u code=%u slot=%u ep=%u\n",
                    type, code, slot, ep);
            continue;
        }
        usleep(100);
    }
    return -1;
}

static int cmd_submit(uint32_t lo, uint32_t hi, uint32_t ctrl_hi,
        uint32_t* out_slot, uint32_t* out_code) {
    struct trb* t = &cmd_ring[cmd_idx];
    t->lo = lo;
    t->hi = hi;
    t->status = 0;
    t->ctrl = ctrl_hi | (cmd_cycle & 1u);
    __sync_synchronize();
    cmd_idx++;
    if (cmd_idx >= 255) { cmd_idx = 0; cmd_cycle ^= 1; }
    w32(db_base, 0);
    return wait_event(33, out_slot, out_code, NULL, NULL);
}

static uint64_t ep0_push_trb(uint32_t lo, uint32_t hi, uint32_t status,
        uint32_t ctrl) {
    uint32_t idx = ep_idx;
    struct trb* t = &ep0_ring[idx];
    uint64_t pa = ep0_ring_pa + (uint64_t)idx * 16u;
    t->lo = lo;
    t->hi = hi;
    t->status = status;
    __sync_synchronize();
    t->ctrl = ctrl | (ep_cycle & 1u);
    ep_idx++;
    if (ep_idx >= 255) {
        struct trb* l = &ep0_ring[255];
        l->lo = (uint32_t)(ep0_ring_pa & 0xffffffffu);
        l->hi = (uint32_t)(ep0_ring_pa >> 32);
        l->status = 0;
        __sync_synchronize();
        l->ctrl = (6u << 10) | (1u << 1) | (ep_cycle & 1u);
        ep_idx = 0;
        ep_cycle ^= 1u;
    }
    return pa;
}

static int ep0_xfer(const uint8_t setup[8], int len, int dir_in) {
    uint32_t slo = (uint32_t)setup[0] | ((uint32_t)setup[1] << 8) |
            ((uint32_t)setup[2] << 16) | ((uint32_t)setup[3] << 24);
    uint32_t shi = (uint32_t)setup[4] | ((uint32_t)setup[5] << 8) |
            ((uint32_t)setup[6] << 16) | ((uint32_t)setup[7] << 24);
    ep0_req_len = (uint32_t)(len > 0 ? len : 0);
    ep0_got = 0;
    ep0_push_trb(slo, shi, 8,
            (2u << 10) | (1u << 6) |
            (len > 0 ? (dir_in ? (3u << 16) : (2u << 16)) : 0));
    if (len > 0) {
        ep0_push_trb((uint32_t)(databuf_pa & 0xffffffffu),
                (uint32_t)(databuf_pa >> 32), (uint32_t)len,
                (3u << 10) | (1u << 2) | (dir_in ? (1u << 16) : 0));
    }
    ep0_status_pa = ep0_push_trb(0, 0, 0,
            (4u << 10) | (1u << 5) |
            ((len == 0 || !dir_in) ? (1u << 16) : 0));
    __sync_synchronize();
    return 0;
}

static int ring_ep0(uint32_t slot, uint32_t* code) {
    uint32_t i, short_left = 0;
    w32(db_base + slot * 4, 1);
    for (i = 0; i < 60000; i++) {
        struct trb* e = &ev_ring[ev_idx];
        uint32_t ctrl = e->ctrl;
        if ((ctrl & 1u) == ev_cycle) {
            uint32_t status = e->status;
            uint32_t type = (ctrl >> 10) & 0x3f;
            uint32_t cc = (status >> 24) & 0xff;
            uint32_t es = (ctrl >> 24) & 0xff;
            uint32_t ed = (ctrl >> 16) & 0x1f;
            uint64_t trb = (uint64_t)e->lo | ((uint64_t)e->hi << 32);
            uint32_t resid = status & 0xffffffu;
            __sync_synchronize();
            ev_idx++;
            if (ev_idx >= 256) { ev_idx = 0; ev_cycle ^= 1; }
            w64(rt_base + 0x38, (uint64_t)(ev_ring_pa + (uint64_t)ev_idx * 16) | (1ULL << 3));
            if (type == 32 && es == slot && ed == 1) {
                if (trb == ep0_status_pa) {
                    if (code) *code = cc;
                    if (cc == 13 && resid <= ep0_req_len)
                        ep0_got = ep0_req_len - resid;
                    else if (cc == 1 && short_left <= ep0_req_len)
                        ep0_got = ep0_req_len - short_left;
                    else
                        ep0_got = 0;
                    return 0;
                }
                if (cc == 13) {
                    short_left = resid;
                    continue;
                }
                continue;
            }
            continue;
        }
        usleep(100);
    }
    return -1;
}

static int ep0_ctrl_out(uint32_t slot, const uint8_t setup[8],
        const uint8_t* data, uint32_t len) {
    uint32_t code = 0;
    int r;
    if (len > 4096) return -1;
    if (len && data) memcpy(databuf, data, len);
    ep0_xfer(setup, (int)len, 0);
    r = ring_ep0(slot, &code);
    return (r == 0 && code == 1) ? 0 : -1;
}

static int ep0_ctrl_in(uint32_t slot, const uint8_t setup[8],
        uint8_t* out, uint32_t len, uint32_t* got) {
    uint32_t code = 0;
    int r;
    if (len > 4096) return -1;
    ep0_xfer(setup, (int)len, 1);
    r = ring_ep0(slot, &code);
    if (r != 0 || (code != 1 && code != 13))
        return -1;
    if (got) *got = ep0_got;
    if (out && ep0_got) memcpy(out, databuf, ep0_got);
    return 0;
}

static int ep_alloc(uint32_t dci) {
    if (dci >= 6) return -1;
    if (!ep_ring[dci]) {
        ep_ring[dci] = (struct trb*)alloc_buf(4096, &ep_ring_pa[dci]);
        ep_buf[dci] = alloc_buf(1024, &ep_buf_pa[dci]);
        if (!ep_ring[dci] || !ep_buf[dci]) return -1;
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
    logmsg("usbinit: configep dci=%u type=%u mps=%u r=%d code=%u\n",
            dci, eptype, mps, r, code);
    if (r == 0 && code == 1) {
        uint32_t* outep = (uint32_t*)(devctx + 32u * dci);
        __sync_synchronize();
        logmsg("usbinit: outep dci=%u d0=0x%08x d1=0x%08x deq=0x%08x:%08x\n",
                dci, outep[0], outep[1], outep[3], outep[2]);
    }
    return (r == 0 && code == 1) ? 0 : -1;
}

static int ep_submit(uint32_t slot, uint32_t dci, uint32_t len) {
    struct trb* t;
    if (ep_enq[dci] >= 255) return -1;
    t = &ep_ring[dci][ep_enq[dci]++];
    t->lo = (uint32_t)(ep_buf_pa[dci] & 0xffffffffu);
    t->hi = (uint32_t)(ep_buf_pa[dci] >> 32);
    t->status = len;
    t->ctrl = (1u << 10) | (1u << 2) | (1u << 5) | (ep_cycle_b[dci] & 1u);
    __sync_synchronize();
    w32(db_base + slot * 4, dci);
    return 0;
}

static int wait_xfer(uint32_t slot, uint32_t dci, uint32_t req,
        uint32_t* got, uint32_t* code) {
    uint32_t i;
    for (i = 0; i < 30000; i++) {
        struct trb* e = &ev_ring[ev_idx];
        uint32_t ctrl = e->ctrl;
        if ((ctrl & 1u) == ev_cycle) {
            uint32_t status = e->status;
            uint32_t type = (ctrl >> 10) & 0x3f;
            uint32_t c = (status >> 24) & 0xff;
            uint32_t eslot = (ctrl >> 24) & 0xff;
            uint32_t edci = (ctrl >> 16) & 0x1f;
            uint32_t resid = status & 0xffffffu;
            __sync_synchronize();
            ev_idx++;
            if (ev_idx >= 256) { ev_idx = 0; ev_cycle ^= 1; }
            w64(rt_base + 0x38, (uint64_t)(ev_ring_pa + (uint64_t)ev_idx * 16) | (1ULL << 3));
            if (type == 32 && eslot == slot) {
                logmsg("usbinit: ev32 dci=%u code=%u res=%u\n", edci, c, resid);
                if (edci == dci) {
                    if (code) *code = c;
                    if (got) *got = (c == 1 || c == 13) && resid <= req ? req - resid : 0;
                    return 0;
                }
            } else {
                logmsg("usbinit: skip ev type=%u code=%u slot=%u dci=%u\n",
                        type, c, eslot, edci);
            }
            continue;
        }
        usleep(100);
    }
    return -1;
}

static uint32_t vendor_read_reg(uint32_t slot, uint32_t reg, uint32_t* ok) {
    uint8_t setup[8];
    uint32_t code = 0;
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
    if (r != 0 || (code != 1 && code != 13)) {
        if (ok) *ok = 0;
        logmsg("usbinit: vend reg=0x%08x r=%d code=%u\n", reg, r, code);
        return 0;
    }
    if (ok) *ok = 1;
    {
        uint32_t v = (uint32_t)databuf[0] | ((uint32_t)databuf[1] << 8) |
                ((uint32_t)databuf[2] << 16) | ((uint32_t)databuf[3] << 24);
        logmsg("usbinit: vend reg=0x%08x val=0x%08x\n", reg, v);
        return v;
    }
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

static int hci_send_cmd(uint32_t slot, uint16_t opcode,
        const uint8_t* params, int plen, uint8_t* ev, uint32_t* evlen) {
    uint8_t frame[264];
    uint8_t setup[8] = { 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
    uint32_t len = (uint32_t)(3 + plen);
    uint32_t got = 0, code = 0;
    frame[0] = (uint8_t)(opcode & 0xff);
    frame[1] = (uint8_t)(opcode >> 8);
    frame[2] = (uint8_t)plen;
    if (plen > 0 && params)
        memcpy(frame + 3, params, (size_t)plen);
    setup[6] = (uint8_t)(len & 0xff);
    setup[7] = (uint8_t)((len >> 8) & 0xff);
    if (ep0_ctrl_out(slot, setup, frame, len) != 0)
        return -1;
    memset(ep_buf[3], 0, 16);
    if (ep_submit(slot, 3, 16) != 0)
        return -1;
    if (wait_xfer(slot, 3, 16, &got, &code) != 0)
        return -1;
    if (ev && evlen) {
        memcpy(ev, ep_buf[3], got > 16 ? 16 : got);
        *evlen = got;
    }
    return 0;
}

int main(int argc, char** argv) {
    ewokos_addr_t mapped;
    uint32_t hcsp1, hccp1, max_ports, max_slots, port = 0, portsc, speed;
    uint32_t code = 0, slot = 0;
    dgx_acpi_device_t acpi;
    uint64_t ctrl_pa;
    uint32_t ctrl_size;
    int r;
    (void)argc; (void)argv;

    memset(&acpi, 0, sizeof(acpi));
    strcpy(acpi.hid, DGX_ACPI_BT_XHCI_HID);
    acpi.uid = DGX_ACPI_BT_XHCI_UID;
    if (syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_ACPI_FIND,
                (ewokos_addr_t)&acpi, sizeof(acpi)) != 0 ||
            !acpi.present || acpi.mem_count == 0 ||
            acpi.mem_size[0] < 0x1000) {
        logmsg("usbinit: ACPI %s:%u not found\n",
                DGX_ACPI_BT_XHCI_HID, (unsigned)DGX_ACPI_BT_XHCI_UID);
        return 1;
    }
    ctrl_pa = acpi.mem_base[0];
    ctrl_size = acpi.mem_size[0] > 0x10000ULL ?
            0x10000u : (uint32_t)acpi.mem_size[0];
    logmsg("usbinit: acpi %s:%u pa=0x%llx size=0x%x\n",
            acpi.hid, (unsigned)acpi.uid,
            (unsigned long long)ctrl_pa, (unsigned)ctrl_size);

    mapped = syscall3(SYS_MEM_MAP, (ewokos_addr_t)MMIO_VA,
            (ewokos_addr_t)ctrl_pa, (ewokos_addr_t)ctrl_size);
    if (mapped != MMIO_VA) {
        logmsg("usbinit: map failed\n");
        return 1;
    }
    mm = (volatile uint8_t*)(uintptr_t)MMIO_VA;
    op_base = mm[0];
    hcsp1 = r32(4);
    hccp1 = r32(16);
    rt_base = r32(24);
    db_base = r32(20);
    max_ports = (hcsp1 >> 24) & 0xffu;
    max_slots = hcsp1 & 0xffu;
    logmsg("usbinit: cap=%u rt=0x%x db=0x%x ports=%u slots=%u hcc=0x%08x\n",
            op_base, rt_base, db_base, max_ports, max_slots, hccp1);

    for (uint32_t p = 1; p <= max_ports; p++) {
        uint32_t sc = r32(op_base + 0x400 + (p - 1) * 0x10);
        if (sc & 1u) {
            port = p;
            break;
        }
    }
    if (port == 0) {
        logmsg("usbinit: no device on any port\n");
        return 2;
    }
    portsc = r32(op_base + 0x400 + (port - 1) * 0x10);
    speed = (portsc >> 10) & 0xfu;
    logmsg("usbinit: port%u portsc=0x%08x ccs=%u ped=%u speed=%u\n",
            port, portsc, portsc & 1u, (portsc >> 1) & 1u, speed);
    if (!(portsc & 1u)) {
        logmsg("usbinit: no device on port\n");
        return 2;
    }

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
        logmsg("usbinit: dma alloc failed\n");
        return 3;
    }
    put_link(&cmd_ring[255], cmd_ring_pa, 1);
    put_link(&ep0_ring[255], ep0_ring_pa, 1);
    *(uint64_t*)(erst + 0) = ev_ring_pa;
    *(uint16_t*)(erst + 8) = 256;

    /* controller reset (HCRST) to clear any firmware/Linux slot state */
    w32(op_base + 0, 0);
    wait_set(op_base + 4, 1u, 500);
    w32(op_base + 0, 2);
    wait_clear(op_base + 0, 2u, 1000);
    wait_clear(op_base + 4, 1u << 11, 1000);
    w32(op_base + 0x14, 0);
    {
        uint32_t hcs2 = r32(8);
        uint32_t n_scratch = (((hcs2 >> 21) & 0x1fu) << 5) |
                ((hcs2 >> 27) & 0x1fu);
        uint32_t page_bits = r32(op_base + 8);
        uint32_t page_size = 4096;
        uint32_t i;
        logmsg("usbinit: hcs2=0x%08x scratch=%u pagesz_bits=0x%x\n",
                hcs2, n_scratch, page_bits);
        if (n_scratch > 0) {
            scratch = alloc_buf(n_scratch * 8, &scratch_pa);
            if (!scratch) {
                logmsg("usbinit: scratch array alloc failed\n");
                return 3;
            }
            for (i = 0; i < n_scratch; i++) {
                uint64_t pa = 0;
                uint8_t* pg = alloc_buf(page_size, &pa);
                if (!pg) {
                    logmsg("usbinit: scratch page %u alloc failed\n", i);
                    return 3;
                }
                *(uint64_t*)(scratch + i * 8) = pa;
            }
            __sync_synchronize();
            *(uint64_t*)dcbaa = scratch_pa;
        }
    }
    w32(op_base + 0x38, max_slots & 0xffu);
    w64(op_base + 0x30, dcbaa_pa);
    w64(op_base + 0x18, cmd_ring_pa | 1ULL);
    w32(rt_base + 0x28, 1);
    w64(rt_base + 0x30, erst_pa);
    w64(rt_base + 0x38, ev_ring_pa | (1ULL << 3));
    __sync_synchronize();
    w32(op_base + 0, 1);
    r = wait_clear(op_base + 4, 1u, 1000);
    logmsg("usbinit: run r=%d cmd=0x%x sts=0x%x\n", r,
            r32(op_base + 0), r32(op_base + 4));
    if (r != 0)
        return 4;

    /* Enable Slot */
    /* after HCRST ports restart in RxDetect: wait for reconnect, then reset */
    {
        int i;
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
        speed = PORTSC_SPEED(portsc);
        logmsg("usbinit: waitconnect i=%d portsc=0x%08x ccs=%u ped=%u speed=%u pls=%u\n",
                i, portsc, (portsc & PORTSC_CCS) != 0,
                (portsc & PORTSC_PED) != 0, speed, PORTSC_PLS(portsc));
        if (!(portsc & PORTSC_CCS))
            return 5;
        if (!((portsc & PORTSC_PED) && speed >= 4)) {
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
            logmsg("usbinit: portreset i=%d portsc=0x%08x ccs=%u ped=%u speed=%u pls=%u\n",
                    i, portsc, (portsc & PORTSC_CCS) != 0,
                    (portsc & PORTSC_PED) != 0, speed, PORTSC_PLS(portsc));
        }
        if (!(portsc & PORTSC_CCS) || !(portsc & PORTSC_PED))
            return 5;
    }

    r = cmd_submit(0, 0, (9u << 10), &slot, &code);
    logmsg("usbinit: enable slot r=%d slot=%u code=%u\n", r, slot, code);
    if (r != 0 || code != 1 || slot == 0) {
        w32(op_base + 0, 0); wait_set(op_base + 4, 1u, 500);
        w32(op_base + 0, 2); wait_clear(op_base + 0, 2u, 1000);
        return 5;
    }
    *(uint64_t*)(dcbaa + slot * 8) = devctx_pa;
    __sync_synchronize();

    /* Input context: ICC(add slot+ep0) + slot + ep0 */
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
    logmsg("usbinit: address device r=%d code=%u\n", r, code);
    if (r != 0 || code != 1) {
        logmsg("usbinit: addr fail portsc=0x%08x sts=0x%08x ev_idx=%u cyc=%u\n",
                r32(op_base + 0x400 + (port - 1) * 0x10),
                r32(op_base + 4), ev_idx, ev_cycle);
        w32(op_base + 0, 0); wait_set(op_base + 4, 1u, 500);
        w32(op_base + 0, 2); wait_clear(op_base + 0, 2u, 1000);
        return 6;
    }

    /* GET_DESCRIPTOR (Device, 18 bytes) */
    {
        uint8_t setup[8] = { 0x80, 0x06, 0x00, 0x01, 0x00, 0x00, 0x12, 0x00 };
        ep0_xfer(setup, 18, 1);
        r = ring_ep0(slot, &code);
        logmsg("usbinit: getdesc r=%d code=%u\n", r, code);
    }
    if (r == 0) {
        uint8_t* d = databuf;
        uint16_t vid = (uint16_t)(d[8] | ((uint16_t)d[9] << 8));
        uint16_t pid = (uint16_t)(d[10] | ((uint16_t)d[11] << 8));
        logmsg("usbinit: desc len=%u type=%u usb=0x%04x class=%02x/%02x/%02x mps0=%u vid=%04x pid=%04x\n",
                d[0], d[1],
                (unsigned)(d[2] | ((unsigned)d[3] << 8)),
                d[4], d[5], d[6], d[7], vid, pid);
    } else {
        w32(op_base + 0, 0); wait_set(op_base + 4, 1u, 500);
        w32(op_base + 0, 2); wait_clear(op_base + 0, 2u, 1000);
        return 7;
    }

    /* GET_DESCRIPTOR (Configuration header, then full descriptor) */
    {
        uint8_t setup[8] = { 0x80, 0x06, 0x00, 0x02, 0x00, 0x00, 0x09, 0x00 };
        uint32_t total, off;
        uint8_t* d = databuf;
        ep0_xfer(setup, 9, 1);
        r = ring_ep0(slot, &code);
        total = (uint32_t)(d[2] | ((uint32_t)d[3] << 8));
        logmsg("usbinit: cfghead r=%d code=%u len=%u type=%u total=%u nif=%u val=%u\n",
                r, code, d[0], d[1], total, d[4], d[5]);
        if (r != 0 || code != 1 || total < 9 || total > 512) {
            w32(op_base + 0, 0); wait_set(op_base + 4, 1u, 500);
            w32(op_base + 0, 2); wait_clear(op_base + 0, 2u, 1000);
            return 7;
        }
        setup[6] = (uint8_t)(total & 0xff);
        setup[7] = (uint8_t)((total >> 8) & 0xff);
        ep0_xfer(setup, (int)total, 1);
        r = ring_ep0(slot, &code);
        logmsg("usbinit: cfgfull r=%d code=%u total=%u\n", r, code, total);
        if (r != 0 || (code != 1 && code != 13)) {
            w32(op_base + 0, 0); wait_set(op_base + 4, 1u, 500);
            w32(op_base + 0, 2); wait_clear(op_base + 0, 2u, 1000);
            return 7;
        }
        off = 0;
        while (off + 2 <= total) {
            uint32_t blen = d[off];
            uint8_t dtype = d[off + 1];
            if (blen < 2 || off + blen > total)
                break;
            if (dtype == 4 && blen >= 9) {
                logmsg("usbinit: if%u alt%u eps=%u class=%02x/%02x/%02x\n",
                        d[off + 2], d[off + 3], d[off + 4],
                        d[off + 5], d[off + 6], d[off + 7]);
            } else if (dtype == 5 && blen >= 7) {
                uint16_t mps = (uint16_t)(d[off + 4] | ((uint16_t)d[off + 5] << 8));
                logmsg("usbinit:   ep=0x%02x attr=0x%02x mps=0x%04x iv=%u\n",
                        d[off + 2], d[off + 3], mps, d[off + 6]);
            }
            off += blen;
        }
    }

    /* SET_CONFIGURATION */
    {
        uint8_t confval = databuf[5];
        uint8_t setup[8] = { 0x00, 0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
        setup[2] = confval;
        ep0_xfer(setup, 0, 0);
        r = ring_ep0(slot, &code);
        logmsg("usbinit: setcfg val=%u r=%d code=%u\n", confval, r, code);
    }

    {
        static const uint32_t regs[4] = {
            0x80000008u, 0x70010200u, 0x80021004u, 0x70010020u
        };
        uint32_t i, ok = 0, v;
        uint32_t chip_id = 0, fw_flavor = 0;
        for (i = 0; i < 4; i++) {
            v = vendor_read_reg(slot, regs[i], &ok);
            if (i == 1) chip_id = v;
            if (i == 3) fw_flavor = (v >> 7) & 1u;
        }
        (void)fw_flavor;
        if (chip_id == 0x7925u) {
            uint32_t fwlen = 0;
            uint8_t* fw = bmtk_load_fw(&fwlen);
            if (!fw) {
                logmsg("usbinit: bt fw read failed\n");
            } else {
                r = bmtk_setup_fw(slot, fw, fwlen);
                logmsg("usbinit: btmtk setup r=%d\n", r);
                free(fw);
            }
        }
    }

    /* Configure endpoints from interface 0 alternative 0:
       0x81 INT IN (mps 16), 0x82 BULK IN (mps 512), 0x02 BULK OUT (mps 512) */
    if (configure_ep(slot, 3, 7, 16, 0, 1) == 0 &&
            configure_ep(slot, 4, 2, 512, 0, 0) == 0 &&
            configure_ep(slot, 5, 6, 512, 0, 0) == 0) {
        /* HCI commands use EP0 class request bmRequestType 0x20 per
           Bluetooth USB transport; events arrive on INT IN 0x81 (dci 3). */
        uint8_t evbuf[16];
        uint32_t goti = 0;
        if (hci_send_cmd(slot, 0x0c03, NULL, 0, evbuf, &goti) == 0) {
            logmsg("usbinit: hci reset event len=%u type=%02x op=%02x%02x status=%u\n",
                    goti, evbuf[0], evbuf[4], evbuf[3],
                    goti >= 6 ? evbuf[5] : 0xffu);
        } else {
            logmsg("usbinit: hci reset failed\n");
        }
        if (hci_send_cmd(slot, 0x1001, NULL, 0, evbuf, &goti) == 0) {
            if (goti >= 14 && evbuf[0] == 0x0e) {
                uint16_t manuf = (uint16_t)(evbuf[10] | ((uint16_t)evbuf[11] << 8));
                uint16_t rev = (uint16_t)(evbuf[7] | ((uint16_t)evbuf[8] << 8));
                uint16_t sub = (uint16_t)(evbuf[12] | ((uint16_t)evbuf[13] << 8));
                logmsg("usbinit: hci ver status=%u hci=%u lmp=%u manuf=%u rev=0x%04x sub=0x%04x\n",
                        evbuf[5], evbuf[6], evbuf[9], manuf, rev, sub);
            } else {
                logmsg("usbinit: hci ver short len=%u\n", goti);
            }
        } else {
            logmsg("usbinit: hci read version failed\n");
        }
        if (hci_send_cmd(slot, 0x1009, NULL, 0, evbuf, &goti) == 0) {
            if (goti >= 12 && evbuf[0] == 0x0e) {
                logmsg("usbinit: hci bdaddr status=%u %02x:%02x:%02x:%02x:%02x:%02x\n",
                        evbuf[5], evbuf[11], evbuf[10], evbuf[9],
                        evbuf[8], evbuf[7], evbuf[6]);
            } else {
                logmsg("usbinit: hci bdaddr short len=%u\n", goti);
            }
        } else {
            logmsg("usbinit: hci read bdaddr failed\n");
        }
    }

    /* Halt + reset controller to avoid dangling DMA rings */
    w32(op_base + 0, 0);
    wait_set(op_base + 4, 1u, 500);
    w32(op_base + 0, 2);
    wait_clear(op_base + 0, 2u, 1000);
    wait_clear(op_base + 4, 1u << 11, 1000);
    logmsg("usbinit: done halted/reset sts=0x%x\n", r32(op_base + 4));
    syscall3(SYS_MEM_UNMAP, (ewokos_addr_t)MMIO_VA, (ewokos_addr_t)ctrl_size, 0);
    return 0;
}
