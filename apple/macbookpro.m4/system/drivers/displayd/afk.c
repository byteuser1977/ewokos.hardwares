/* SPDX-License-Identifier: GPL-2.0-or-later */

#include "afk.h"
#include "assert.h"
#include "kboot.h"
#include "malloc.h"
#include <string.h>
#include "utils.h"

#include "dcp/parser.h"

struct afk_rb_hdr {
    u32 bufsz;
    u32 unk;
};

struct afk_rb {
    bool ready;
    struct afk_rb_hdr *hdr;
    volatile u32 *rptr;
    volatile u32 *wptr;
    void *buf;
    size_t bufsz;
    size_t block_size;
};

enum EPICType {
    TYPE_NOTIFY = 0,
    TYPE_COMMAND = 3,
    TYPE_REPLY = 4,
    TYPE_NOTIFY_ACK = 8,
};

enum EPICCategory {
    CAT_REPORT = 0x00,
    CAT_NOTIFY = 0x10,
    CAT_REPLY = 0x20,
    CAT_COMMAND = 0x30,
};

struct afk_qe {
    u32 magic;
    u32 size;
    u32 channel;
    u32 type;
    u8 data[];
};

struct epic_hdr {
    u8 version;
    u16 seq;
    u8 _pad;
    u32 unk;
    u64 timestamp;
} PACKED;

struct epic_sub_hdr {
    u32 length;
    u8 version;
    u8 category;
    u16 type;
    u64 timestamp;
    u16 seq;
    u8 unk;
    u8 flags;
    u32 inline_len;
} PACKED;

struct epic_announce {
    char name[32];
    u8 props[];
} PACKED;

struct epic_cmd {
    u32 retcode;
    u64 rxbuf;
    u64 txbuf;
    u32 rxlen;
    u32 txlen;
    u8 rxcookie;
    u8 txcookie;
} PACKED;

/* The repeating compact header excludes the body's timestamp. */
struct epic_compact_hdr {
    u8 seq;
    u8 flags;
    u16 intf;
    u32 length;
} PACKED;

struct epic_compact_sub_hdr {
    u8 type;
    u8 category;
    u8 unk;
    u8 flags;
    u32 reserved;
} PACKED;

struct epic_compact_desc {
    u32 status;
    u32 length;
} PACKED;

#define AFK_COMPACT_MESSAGE_MAX  (64 * 1024)
#define AFK_COMPACT_FRAGMENT_MAX 1028
#define AFK_IBOOT_OUTPUT_MAX     (16 * 1024)
#define AFK_COMPACT_BODY_HDR     (8 + sizeof(struct epic_compact_sub_hdr))

struct afk_compact_rx {
    u16 intf;
    u32 total;
    u32 received;
    u8 next_seq;
    u8 *buffer; /* CPU-owned, never mapped for DMA */
};

struct afk_epic {
    rtkit_dev_t *rtk;

    afk_epic_ep_t *endpoint[0x10];
};

#define AFK_MAX_CHANNEL 8

struct afk_epic_ep {
    int ep;
    afk_epic_t *afk;

    struct rtkit_buffer buf;
    u16 tag;

    struct afk_rb tx;
    struct afk_rb rx;

    struct rtkit_buffer txbuf;
    struct rtkit_buffer rxbuf;

    bool started;
    u16 seq;
    bool compact;
    u8 compact_seq;
    struct afk_compact_rx compact_rx;

    u32 num_channels;

    const afk_epic_service_ops_t *ops;
    void *intf;
    afk_epic_service_t services[AFK_MAX_CHANNEL];

    void (*recv_handler)(afk_epic_ep_t *epic);
};

enum RBEP_MSG {
    RBEP_INIT = 0x80,
    RBEP_INIT_ACK = 0xa0,
    RBEP_GETBUF = 0x89,
    RBEP_GETBUF_ACK = 0xa1,
    RBEP_INIT_TX = 0x8a,
    RBEP_INIT_RX = 0x8b,
    RBEP_START = 0xa3,
    RBEP_START_ACK = 0x86,
    RBEP_SEND = 0xa2,
    RBEP_RECV = 0x85,
    RBEP_SHUTDOWN = 0xc0,
    RBEP_SHUTDOWN_ACK = 0xc1,
};

#define BLOCK_SHIFT 6
#define QE_MAGIC    ' POI'
#define QE_MAGIC2   ' POA'

static inline bool qe_magic_ok(u32 magic)
{
    return magic == (u32)QE_MAGIC || magic == (u32)QE_MAGIC2;
}

#define RBEP_TYPE GENMASK(63, 48)

#define GETBUF_SIZE    GENMASK(31, 16)
#define GETBUF_TAG     GENMASK(15, 0)
#define GETBUF_ACK_DVA GENMASK(47, 0)

#define INITRB_OFFSET GENMASK(47, 32)
#define INITRB_SIZE   GENMASK(31, 16)
#define INITRB_TAG    GENMASK(15, 0)

#define SEND_WPTR GENMASK(31, 0)

#define EPIC_DATA_READY 13

static bool afk_epic_is_iboot(const afk_epic_ep_t *epic);
static const afk_epic_service_ops_t *afk_match_service(afk_epic_ep_t *ep, const char *name);
static void afk_epic_register_announce(afk_epic_ep_t *epic, struct afk_qe *msg);

static size_t afk_rb_align(const struct afk_rb *rb, size_t size)
{
    return ((size + rb->block_size - 1) / rb->block_size) * rb->block_size;
}

bool afk_rb_init(afk_epic_ep_t *epic, struct afk_rb *rb, u64 base, u64 size)
{
    if (rb->ready || !epic->buf.bfr || base >= epic->buf.sz ||
        sizeof(*rb->hdr) > epic->buf.sz - base || size > epic->buf.sz - base) {
        printf("AFK: ring region is out of range or already initialized\n");
        return false;
    }
    struct afk_rb_hdr *hdr = epic->buf.bfr + base;
    dma_rmb();
    size_t data_size = hdr->bufsz;
    if (data_size < sizeof(struct afk_qe) || data_size > size || (size - data_size) % 3) {
        printf("AFK: ring buffer size mismatch\n");
        return false;
    }
    size_t block_size = (size - data_size) / 3;
    if (block_size < sizeof(*hdr) || block_size % (1 << BLOCK_SHIFT)) {
        printf("AFK: invalid ring block stride\n");
        return false;
    }
    rb->hdr = hdr;
    rb->rptr = (void *)hdr + block_size;
    rb->wptr = (void *)hdr + 2 * block_size;
    rb->buf = (void *)hdr + 3 * block_size;
    rb->bufsz = data_size;
    rb->block_size = block_size;
    if (afk_epic_is_iboot(epic)) {
        char value[32];
        snprintf(value, sizeof(value), "%lu", (unsigned long)block_size);
        kboot_set_chosen(rb == &epic->tx ? "asahi,iboot-tx-block" : "asahi,iboot-rx-block", value);
    }
    rb->ready = true;

    return true;
}

static bool afk_epic_is_iboot(const afk_epic_ep_t *epic)
{
    return epic->ep == 0x23 && epic->ops &&
           strcmp(epic->ops[0].name, "disp0-service") == 0;
}

bool afk_epic_is_compact(afk_epic_ep_t *epic)
{
    return epic && epic->compact;
}

static void afk_epic_compact_rx_reset(afk_epic_ep_t *epic)
{
    free(epic->compact_rx.buffer);
    memset(&epic->compact_rx, 0, sizeof(epic->compact_rx));
}

static void afk_epic_compact_negotiate(afk_epic_ep_t *epic)
{
    if (!epic->compact && afk_epic_is_iboot(epic))
        kboot_set_chosen("asahi,iboot-transport", "compact");
    epic->compact = true;
}

static void afk_epic_iboot_state(afk_epic_ep_t *epic, const char *state)
{
    if (afk_epic_is_iboot(epic))
        kboot_set_chosen("asahi,iboot-endpoint-state", state);
}

static int afk_epic_poll(afk_epic_t *afk, int endpoint, bool block)
{
    int ret;
    struct rtkit_message msg;

    do {
        if (rtkit_deadline_expired(afk->rtk))
            return -1;
        ret = rtkit_recv(afk->rtk, &msg);
    } while (ret == 0 && block);

    if (ret < 0) {
        printf("EPIC: rtkit_recv failed!\n");
        return ret;
    }

    if (ret == 0) {
        return 0;
    }

    if (msg.ep < 0x20 || msg.ep >= 0x30 || !afk->endpoint[msg.ep - 0x20]) {
        printf("EPIC: received message for unexpected endpoint 0x%02x\n", msg.ep);
        return 0;
    }

    afk_epic_ep_t *epic = afk->endpoint[msg.ep - 0x20];
    if (!epic) {
        printf("EPIC: received message for idle endpoint 0x%02x\n", msg.ep);
        return 0;
    }

    if (afk_epic_is_iboot(epic)) {
        char message[17];
        snprintf(message, sizeof(message), "%016lx", (unsigned long)msg.msg);
        kboot_set_chosen("asahi,iboot-ring-message", message);
    }

    int type = FIELD_GET(RBEP_TYPE, msg.msg);
    u64 base, size, tag;
    switch (type) {
        case RBEP_INIT: {
            msg.msg = FIELD_PREP(RBEP_TYPE, RBEP_INIT_ACK);
            msg.ep = epic->ep;
            if (!rtkit_send(afk->rtk, &msg)) {
                printf("EPIC: failed to send INIT_ACK\n");
                return -1;
            }
            break;
        }
        case RBEP_INIT_ACK:
            break;

        case RBEP_GETBUF:
            afk_epic_iboot_state(epic, "get-buffer");
            size = FIELD_GET(GETBUF_SIZE, msg.msg) << BLOCK_SHIFT;
            epic->tag = FIELD_GET(GETBUF_TAG, msg.msg);
            if (!rtkit_alloc_buffer(epic->afk->rtk, &epic->buf, size)) {
                printf("EPIC: failed to allocate buffer\n");
                return -1;
            }
            msg.msg = (FIELD_PREP(RBEP_TYPE, RBEP_GETBUF_ACK) |
                       FIELD_PREP(GETBUF_ACK_DVA, epic->buf.dva));
            if (!rtkit_send(epic->afk->rtk, &msg)) {
                printf("EPIC: failed to send buffer address\n");
                return -1;
            }
            break;

        case RBEP_INIT_TX:
        case RBEP_INIT_RX:
            base = FIELD_GET(INITRB_OFFSET, msg.msg) << BLOCK_SHIFT;
            size = FIELD_GET(INITRB_SIZE, msg.msg) << BLOCK_SHIFT;
            tag = FIELD_GET(INITRB_TAG, msg.msg);
            if (tag != epic->tag) {
                printf("EPIC: wrong tag (0x%x != 0x%lx)\n", epic->tag, tag);
                return -1;
            }

            struct afk_rb *rb;
            if (type == RBEP_INIT_RX)
                rb = &epic->rx;
            else
                rb = &epic->tx;

            if (!afk_rb_init(epic, rb, base, size))
                return -1;
            afk_epic_iboot_state(epic, type == RBEP_INIT_RX ? "rx-ring" : "tx-ring");

            if (epic->rx.ready && epic->tx.ready) {
                msg.msg = FIELD_PREP(RBEP_TYPE, RBEP_START);
                if (!rtkit_send(epic->afk->rtk, &msg)) {
                    printf("EPIC: failed to send start\n");
                    return -1;
                }
                afk_epic_iboot_state(epic, "rings-started");
            }
            break;

        case RBEP_RECV: {
            dma_rmb();
            struct afk_rb *rb = &epic->rx;
            if (rb->ready && *rb->rptr != *rb->wptr) {
                if (endpoint == epic->ep)
                    return EPIC_DATA_READY;
                else if (epic->recv_handler)
                    epic->recv_handler(epic);
            }
            break;
        }
        case RBEP_START_ACK:
            epic->started = true;
            afk_epic_iboot_state(epic, "start-acked");
            break;

        case RBEP_SHUTDOWN_ACK:
            epic->started = false;
            break;

        default:
            printf("EPIC: received unknown message type 0x%x\n", type);
            return 0;
            break;
    }

    return rtkit_deadline_expired(afk->rtk) ? -1 : 0;
}

static int afk_epic_rx(afk_epic_ep_t *epic, struct afk_qe **qe)
{
    if (rtkit_deadline_expired(epic->afk->rtk))
        return -1;

    struct afk_rb *rb = &epic->rx;
    if (!rb->ready)
        return -1;
    dma_rmb();
    u32 rptr = *rb->rptr;
    u32 wptr = *rb->wptr;
    if (rptr > rb->bufsz - sizeof(struct afk_qe) || rptr % rb->block_size ||
        wptr >= rb->bufsz || wptr % rb->block_size || rptr == wptr) {
        printf("EPIC: invalid or empty RX ring\n");
        return -1;
    }
    dma_rmb();
    struct afk_qe *hdr = rb->buf + rptr;

    if (!qe_magic_ok(hdr->magic)) {
        printf("EPIC: bad queue entry magic!\n");
        return -1;
    }

    if (hdr->size > rb->bufsz - rptr - sizeof(*hdr)) {
        rptr = 0;
        hdr = rb->buf + rptr;
        if (!qe_magic_ok(hdr->magic)) {
            printf("EPIC: bad queue entry magic!\n");
            return -1;
        }
        *rb->rptr = rptr;
    }
    if (hdr->size > rb->bufsz - rptr - sizeof(*hdr)) {
        printf("EPIC: RX packet exceeds ring buffer\n");
        return -1;
    }

    size_t advance = afk_rb_align(rb, sizeof(*hdr) + hdr->size);
    if (advance > rb->bufsz - rptr || (wptr >= rptr && advance > wptr - rptr)) {
        printf("EPIC: RX packet exceeds published ring data\n");
        return -1;
    }

    *qe = hdr;

    return 1;
}

static int afk_epic_tx(afk_epic_ep_t *epic, u32 channel, u32 type, void *data, size_t size)
{
    if (rtkit_deadline_expired(epic->afk->rtk))
        return -1;

    struct afk_rb *rb = &epic->tx;
    if (!rb->ready || size > rb->bufsz - sizeof(struct afk_qe))
        return -1;

    u32 rptr = *rb->rptr;
    u32 wptr = *rb->wptr;
    if (rptr >= rb->bufsz || wptr > rb->bufsz - sizeof(struct afk_qe) ||
        rptr % rb->block_size || wptr % rb->block_size) {
        printf("EPIC: invalid TX ring pointers\n");
        return -1;
    }
    struct afk_qe *hdr = rb->buf + wptr;
    size_t buf_advance = afk_rb_align(rb, sizeof(struct afk_qe) + size);

    if (wptr < rptr && buf_advance >= rptr - wptr)
        goto buffer_full;
    if (wptr >= rptr) {
        bool fits_above_wptr =
            (buf_advance < rb->bufsz - wptr) || (buf_advance == rb->bufsz - wptr && rptr != 0);

        if (!fits_above_wptr && buf_advance >= rptr)
            goto buffer_full;
    }

    hdr->magic = QE_MAGIC;
    hdr->channel = channel;
    hdr->type = type;
    hdr->size = size;

    wptr += sizeof(struct afk_qe);

    if (size > rb->bufsz - wptr) {
        *(struct afk_qe *)rb->buf = *hdr;
        hdr = rb->buf;
        wptr = sizeof(struct afk_qe);
    }

    wptr += size;
    wptr = afk_rb_align(rb, wptr);
    if (wptr >= rb->bufsz)
        wptr = 0;

    memcpy(hdr + 1, data, size);

    dma_mb();
    *rb->wptr = wptr;
    dma_wmb();

    struct rtkit_message msg = {
        epic->ep,
        FIELD_PREP(RBEP_TYPE, RBEP_SEND) | FIELD_PREP(SEND_WPTR, wptr),
    };

    if (!rtkit_send(epic->afk->rtk, &msg)) {
        printf("EPIC: failed to send TX WPTR message\n");
        return -1;
    }

    return 1;

buffer_full:
    printf("EPIC: TX ring buffer is full\n");
    return -1;
}

static void afk_epic_rx_ack(afk_epic_ep_t *epic)
{
    struct afk_rb *rb = &epic->rx;
    if (!rb->ready)
        return;
    u32 rptr = *rb->rptr;
    if (rptr > rb->bufsz - sizeof(struct afk_qe))
        return;
    struct afk_qe *hdr = rb->buf + rptr;

    if (!qe_magic_ok(hdr->magic) || hdr->size > rb->bufsz - rptr - sizeof(*hdr)) {
        printf("EPIC: invalid queue entry during RX acknowledgement\n");
        return;
    }

    dma_mb();

    rptr = afk_rb_align(rb, rptr + sizeof(*hdr) + hdr->size);
    if (rptr > rb->bufsz)
        return;
    if (rptr == rb->bufsz)
        rptr = 0;
    *rb->rptr = rptr;
}

/* 0: legacy, 1: control/partial, 2: complete CPU-owned body, -1: error.
 * The caller processes a complete body before acknowledging the queue entry.
 */
static int afk_epic_compact_receive(afk_epic_ep_t *epic, const struct afk_qe *qe)
{
    struct afk_compact_rx *s = &epic->compact_rx;
    struct epic_compact_hdr hdr;
    size_t size;

    if (rtkit_deadline_expired(epic->afk->rtk))
        goto err;
    if (qe->channel || qe->type || qe->size < sizeof(hdr)) {
        if (epic->compact || s->received)
            goto err;
        return 0;
    }
    memcpy(&hdr, qe->data, sizeof(hdr));
    size = qe->size - sizeof(hdr);

    if (!s->received && !hdr.intf && (hdr.length == 4 || hdr.length == 8) &&
        size == hdr.length) {
        /* Transport controls have no timestamp/subheader. */
        afk_epic_compact_negotiate(epic);
        return 1;
    }
    if (hdr.length < AFK_COMPACT_BODY_HDR || hdr.length > AFK_COMPACT_MESSAGE_MAX ||
        !size || size > hdr.length) {
        if (epic->compact || s->received)
            goto err;
        /* In particular, legacy epic_hdr.unk == 0 is not a compact length. */
        return 0;
    }
    if (s->received) {
        if (s->intf != hdr.intf || s->total != hdr.length || s->next_seq != hdr.seq ||
            s->received > s->total || size > s->total - s->received)
            goto err;
    } else {
        s->buffer = malloc(hdr.length);
        if (!s->buffer)
            goto err;
        s->intf = hdr.intf;
        s->total = hdr.length;
    }
    if (rtkit_deadline_expired(epic->afk->rtk))
        goto err;
    memcpy(s->buffer + s->received, qe->data + sizeof(hdr), size);
    s->received += size;
    s->next_seq = (u8)(hdr.seq + 1);
    if (rtkit_deadline_expired(epic->afk->rtk))
        goto err;

    if (s->received >= AFK_COMPACT_BODY_HDR) {
        const struct epic_compact_sub_hdr *sub = (const void *)(s->buffer + 8);
        if (sub->category > 2)
            goto err;
        if (!epic->compact &&
            (sub->category != 0 || sub->type != 0x11 || s->total < AFK_COMPACT_BODY_HDR + 32)) {
            afk_epic_compact_rx_reset(epic);
            return 0;
        }
    }
    if (s->received != s->total)
        return 1;

    const struct epic_compact_sub_hdr *sub = (const void *)(s->buffer + 8);
    if (sub->category == 0 && sub->type == 0x11) {
        if (s->total < AFK_COMPACT_BODY_HDR + 32 || !s->buffer[AFK_COMPACT_BODY_HDR])
            goto err;
        afk_epic_compact_negotiate(epic);
    }
    return 2;

err:
    printf("EPIC: invalid compact fragment or expired deadline\n");
    afk_epic_compact_rx_reset(epic);
    return -1;
}

static int afk_epic_compact_tx_pointers(afk_epic_ep_t *epic, u32 *rptr, u32 *wptr)
{
    struct afk_rb *rb = &epic->tx;

    if (rtkit_deadline_expired(epic->afk->rtk) || !epic->started || !rb->ready ||
        rb->bufsz / rb->block_size < 2)
        return -1;
    dma_rmb();
    *rptr = *rb->rptr;
    *wptr = *rb->wptr;
    if (*rptr >= rb->bufsz || *wptr > rb->bufsz - sizeof(struct afk_qe) ||
        *rptr % rb->block_size || *wptr % rb->block_size)
        return -1;
    return 0;
}

static int afk_epic_compact_tx_drain(afk_epic_ep_t *epic)
{
    u32 rptr, wptr;

    while (true) {
        if (afk_epic_compact_tx_pointers(epic, &rptr, &wptr) < 0)
            return -1;
        if (rptr == wptr)
            return 0;
        /* No WFI, retry doorbells, or renewed deadlines. RX remains unacked. */
        if (afk_epic_poll(epic->afk, epic->ep, false) < 0)
            return -1;
    }
}

static int afk_epic_compact_send(afk_epic_ep_t *epic, u16 intf, u8 type, u8 category,
                                 const void *payload, size_t payload_size, size_t wire_size)
{
    struct afk_rb *rb = &epic->tx;
    u8 *body;
    int ret = -1;

    if (!epic->compact || rtkit_deadline_expired(epic->afk->rtk) ||
        payload_size > wire_size || (payload_size && !payload) ||
        wire_size > AFK_COMPACT_MESSAGE_MAX - AFK_COMPACT_BODY_HDR)
        return -1;
    size_t total = AFK_COMPACT_BODY_HDR + wire_size;
    body = calloc(1, total);
    if (!body)
        return -1;
    struct epic_compact_sub_hdr *sub = (void *)(body + 8);
    sub->type = type;
    sub->category = category;
    sub->unk = type == 0x12;
    if (payload_size)
        memcpy(body + AFK_COMPACT_BODY_HDR, payload, payload_size);

    for (size_t offset = 0; offset < total;) {
        u32 rptr, wptr;
        if (afk_epic_compact_tx_drain(epic) < 0 ||
            afk_epic_compact_tx_pointers(epic, &rptr, &wptr) < 0)
            goto out;
        u32 old_wptr = wptr;
        /* Retain an empty block and permit small fragments at the wrap boundary. */
        size_t tail = rb->bufsz - wptr;
        if (!rptr)
            tail -= rb->block_size;
        size_t head = rptr > rb->block_size ? rptr - rb->block_size : 0;
        size_t space = max(tail, head);
        space -= space % rb->block_size;
        size_t overhead = sizeof(struct afk_qe) + sizeof(struct epic_compact_hdr);
        if (space <= overhead)
            goto out;
        size_t chunk = min(total - offset, (size_t)AFK_COMPACT_FRAGMENT_MAX);
        chunk = min(chunk, space - overhead);
        size_t size = sizeof(struct epic_compact_hdr) + chunk;
        size_t advance = afk_rb_align(rb, sizeof(struct afk_qe) + size);
        bool fits_tail = advance < rb->bufsz - wptr ||
                         (advance == rb->bufsz - wptr && rptr != 0);
        if (!chunk || (!fits_tail && advance >= rptr))
            goto out;
        if (rtkit_deadline_expired(epic->afk->rtk))
            goto out;

        struct afk_qe *qe = rb->buf + wptr;
        qe->magic = QE_MAGIC;
        qe->size = size;
        qe->channel = 0;
        qe->type = 0;
        wptr += sizeof(*qe);
        if (size > rb->bufsz - wptr) {
            *(struct afk_qe *)rb->buf = *qe;
            qe = rb->buf;
            wptr = sizeof(*qe);
        }
        struct epic_compact_hdr hdr = {
            .seq = epic->compact_seq++,
            .flags = 0,
            .intf = intf,
            .length = total,
        };
        memcpy(qe->data, &hdr, sizeof(hdr));
        memcpy(qe->data + sizeof(hdr), body + offset, chunk);
        wptr = afk_rb_align(rb, wptr + size);
        if (wptr == rb->bufsz)
            wptr = 0;
        if (rtkit_deadline_expired(epic->afk->rtk))
            goto out;
        dma_wmb();
        *rb->wptr = wptr;
        dma_wmb();
        struct rtkit_message msg = {
            epic->ep,
            FIELD_PREP(RBEP_TYPE, RBEP_RECV) | ((u64)(rptr & 0xffff) << 32) |
                ((u64)(wptr & 0xffff) << 16) | (old_wptr & 0xffff),
        };
        if (!rtkit_send(epic->afk->rtk, &msg) || afk_epic_compact_tx_drain(epic) < 0)
            goto out;
        offset += chunk;
    }
    ret = rtkit_deadline_expired(epic->afk->rtk) ? -1 : 0;
out:
    free(body);
    if (ret < 0)
        afk_epic_compact_rx_reset(epic);
    return ret;
}

int afk_epic_work(afk_epic_t *afk, int endpoint)
{
    int i = 0;

    while (i < 0x10) {
        if (rtkit_deadline_expired(afk->rtk))
            return -1;

        afk_epic_ep_t *cur = afk->endpoint[i++];
        if (cur) {
            struct afk_rb *rb = &cur->rx;
            if (rb->ready && *rb->rptr != *rb->wptr) {
                if (cur->ep == endpoint) {
                    return EPIC_DATA_READY;
                }
                if (cur->recv_handler)
                    cur->recv_handler(cur);
                else {
                    struct afk_qe *rmsg;
                    // will net block
                    int ret = afk_epic_rx(cur, &rmsg);
                    if (ret < 0) {
                        return ret;
                    }
                    dprintf("EPIC[0x%02x]: ignoring message type %d\n", cur->ep, rmsg->type);
                    afk_epic_rx_ack(cur);
                }
            }
        }
        if (rtkit_can_recv(afk->rtk)) {
            int ret = afk_epic_poll(afk, endpoint, false);
            if (ret < 0 || ret == EPIC_DATA_READY)
                return ret;
            i = 0;
            continue;
        }
    }

    return rtkit_deadline_expired(afk->rtk) ? -1 : 0;
}

static afk_epic_service_t *afk_epic_find_service(afk_epic_ep_t *epic, u32 channel)
{
    for (u32 i = 0; i < epic->num_channels; i++)
        if (epic->services[i].enabled && epic->services[i].channel == channel)
            return &epic->services[i];

    return NULL;
}

int afk_epic_start_service(afk_epic_service_t *service)
{
    if (!service || !service->enabled || !service->epic || !afk_epic_is_compact(service->epic) ||
        rtkit_deadline_expired(service->epic->afk->rtk))
        return -1;
    if (service->started)
        return 0;
    int ret = afk_epic_compact_send(service->epic, service->channel, 0x12, 0, NULL, 0, 0);
    if (ret == 0)
        service->started = true;
    return ret;
}

static int afk_epic_auto_start_service(afk_epic_ep_t *epic, u16 channel)
{
    afk_epic_service_t *service = afk_epic_find_service(epic, channel);
    if (!service || rtkit_deadline_expired(epic->afk->rtk))
        return -1;
    return service->defer_start ? 0 : afk_epic_start_service(service);
}

struct epic_std_service_ap_call {
    u32 unk0;
    u32 unk1;
    u32 type;
    u32 len;
    u32 magic;
    u8 _unk[48];
} PACKED;

static int afk_epic_handle_std_service(afk_epic_ep_t *epic, int channel, u8 category, u16 sub_seq,
                                       void *payload, size_t payload_size)
{
    if (rtkit_deadline_expired(epic->afk->rtk))
        return -1;

    afk_epic_service_t *service = afk_epic_find_service(epic, channel);

    if (service && service->ops->call && category == CAT_NOTIFY) {
        struct epic_std_service_ap_call *call = payload;
        size_t call_size;
        void *reply;
        int ret;

        if (payload_size < sizeof(*call))
            return -1;

        call_size = call->len;
        if (payload_size < sizeof(*call) + call_size)
            return -1;

        if (!service->ops->call)
            return 0;
        reply = calloc(payload_size, 1);
        if (!reply)
            return -1;

        ret = service->ops->call(service, 0, call->type, payload + sizeof(*call), call_size,
                                 reply + sizeof(*call), call_size);
        if (ret) {
            free(reply);
            return ret;
        }

        memcpy(reply, call, sizeof(*call));

        size_t tx_size = sizeof(struct epic_hdr) + sizeof(struct epic_sub_hdr) + payload_size;
        void *msg = calloc(tx_size, 1);

        struct epic_hdr *hdr = msg;
        struct epic_sub_hdr *sub = msg + sizeof(struct epic_hdr);

        hdr->version = 2;
        hdr->seq = epic->seq++;

        sub->length = payload_size;
        sub->version = 4;
        sub->category = CAT_REPLY;
        sub->type = SUBTYPE_STD_SERVICE;
        sub->seq = sub_seq; // service->seq++;
        sub->flags = 0x08;
        sub->inline_len = payload_size - 4;

        memcpy(msg + sizeof(struct epic_hdr) + sizeof(struct epic_sub_hdr), reply, payload_size);

        ret = afk_epic_tx(epic, channel, TYPE_NOTIFY_ACK, msg, tx_size);
        free(reply);
        free(msg);

        return ret < 0 ? ret : 0;
    }

    dprintf("AFK: channel %d received unhandled standard service message: %x\n", channel, category);

    return -1;
}

static int afk_epic_compact_announce(afk_epic_ep_t *epic, void *intf);

#define AFK_SERVICE_CALL_MAGIC 0x69706378

struct afk_compact_service_call {
    u8 pad0[2];
    u16 group;
    u32 command;
    u32 data_len;
    u32 magic;
    u8 pad1[48];
} PACKED;

_Static_assert(sizeof(struct afk_compact_service_call) == 64, "compact service header size");

static int afk_epic_compact_call(afk_epic_ep_t *epic)
{
    struct afk_compact_rx packet = epic->compact_rx;
    memset(&epic->compact_rx, 0, sizeof(epic->compact_rx));
    afk_epic_rx_ack(epic);
    int ret = -1;
    size_t payload_size = packet.total - AFK_COMPACT_BODY_HDR;
    struct epic_compact_desc request;
    struct afk_compact_service_call call;
    if (rtkit_deadline_expired(epic->afk->rtk) || payload_size < sizeof(request) + sizeof(call))
        goto out;
    const u8 *payload = packet.buffer + AFK_COMPACT_BODY_HDR;
    memcpy(&request, payload, sizeof(request));
    memcpy(&call, payload + sizeof(request), sizeof(call));
    if (call.magic != AFK_SERVICE_CALL_MAGIC ||
        call.data_len > payload_size - sizeof(request) - sizeof(call)) {
        printf("EPIC: invalid compact service call\n");
        goto out;
    }
    u8 *reply = calloc(payload_size, 1);
    if (!reply)
        goto out;
    struct epic_compact_desc *reply_desc = (void *)reply;
    reply_desc->status = request.status;
    memcpy(reply + sizeof(request), &call, sizeof(call));
    afk_epic_service_t *service = afk_epic_find_service(epic, packet.intf);
    int call_ret = -1;
    if (!rtkit_deadline_expired(epic->afk->rtk) && service && service->ops->call)
        call_ret = service->ops->call(service, call.group, call.command,
                                      payload + sizeof(request) + sizeof(call), call.data_len,
                                      reply + sizeof(request) + sizeof(call), call.data_len);
    if (call_ret)
        reply_desc->status = (u32)call_ret;
    ret = afk_epic_compact_send(epic, packet.intf, SUBTYPE_STD_SERVICE, 2, reply, payload_size,
                                payload_size);
    free(reply);
out:
    free(packet.buffer);
    return ret;
}

static int afk_epic_compact_command(afk_epic_ep_t *epic, int channel, u16 sub_type,
                                    const void *txbuf, size_t txsize, void *rxbuf, size_t *rxsize)
{
    size_t cap = rxsize ? *rxsize : 0;
    size_t max_data =
        AFK_COMPACT_MESSAGE_MAX - AFK_COMPACT_BODY_HDR - sizeof(struct epic_compact_desc);
    afk_epic_service_t *service = afk_epic_find_service(epic, channel);
    int ret = -1;

    if (rtkit_deadline_expired(epic->afk->rtk) || channel < 0 || channel > 0xffff ||
        sub_type != SUBTYPE_STD_SERVICE || !service || (txsize && !txbuf) || (cap && !rxbuf) ||
        txsize > max_data || cap > max_data ||
        (afk_epic_is_iboot(epic) && cap > AFK_IBOOT_OUTPUT_MAX))
        goto out;
    bool iboot = afk_epic_is_iboot(epic);
    struct afk_compact_service_call request_call = {0};
    bool standard_call = false;
    if (!iboot && txsize >= sizeof(request_call)) {
        memcpy(&request_call, txbuf, sizeof(request_call));
        standard_call = request_call.magic == AFK_SERVICE_CALL_MAGIC;
        if (standard_call && request_call.data_len > txsize - sizeof(request_call))
            goto out;
    }
    u32 request_status = iboot ? 0 : (u32)service->seq++ << 8;
    size_t wire_size = max(txsize, cap);
    struct epic_compact_desc *desc = malloc(sizeof(*desc) + txsize);
    if (!desc)
        goto out;
    /* Standard services echo a command tag; iBoot requests remain untagged. */
    desc->status = request_status;
    desc->length = wire_size;
    if (txsize)
        memcpy(desc + 1, txbuf, txsize);
    ret = afk_epic_compact_send(epic, channel, sub_type, 1, desc, sizeof(*desc) + txsize,
                                sizeof(*desc) + wire_size);
    free(desc);
    if (ret < 0)
        goto out;

    while (true) {
        struct afk_qe *qe;
        ret = -1;
        if (rtkit_deadline_expired(epic->afk->rtk))
            goto out;
        ret = afk_epic_work(epic->afk, epic->ep);
        if (ret < 0)
            goto out;
        if (ret != EPIC_DATA_READY)
            continue;
        ret = afk_epic_rx(epic, &qe);
        if (ret < 0)
            goto out;
        ret = afk_epic_compact_receive(epic, qe);
        if (ret != 2) {
            afk_epic_rx_ack(epic);
            if (ret <= 0) {
                ret = -1;
                goto out;
            }
            continue;
        }

        struct afk_compact_rx *s = &epic->compact_rx;
        const struct epic_compact_sub_hdr *sub = (const void *)(s->buffer + 8);
        if (sub->category == 1 && sub->type == SUBTYPE_STD_SERVICE) {
            ret = afk_epic_compact_call(epic);
            if (ret < 0)
                goto out;
            continue;
        }
        if (sub->category == 0 && sub->type == 0x11) {
            u16 announced_channel = s->intf;
            ret = afk_epic_compact_announce(epic, service->intf);
            afk_epic_rx_ack(epic);
            afk_epic_compact_rx_reset(epic);
            if (ret < 0)
                goto out;
            if (ret > 0 && afk_epic_auto_start_service(epic, announced_channel) < 0) {
                ret = -1;
                goto out;
            }
            continue;
        }
        if (s->intf != channel || sub->category != 2 || sub->type != sub_type) {
            dprintf("EPIC: ignoring compact message %02x:%02x on interface %u\n", sub->category,
                    sub->type, s->intf);
            afk_epic_rx_ack(epic);
            afk_epic_compact_rx_reset(epic);
            continue;
        }

        size_t payload_size = s->total - AFK_COMPACT_BODY_HDR;
        struct epic_compact_desc reply;
        ret = -1;
        if (payload_size >= sizeof(reply)) {
            memcpy(&reply, s->buffer + AFK_COMPACT_BODY_HDR, sizeof(reply));
            size_t available = payload_size - sizeof(reply);
            if (!iboot && reply.status != request_status) {
                dprintf("EPIC: ignoring compact reply tag 0x%x (expected 0x%x)\n", reply.status,
                        request_status);
                afk_epic_rx_ack(epic);
                afk_epic_compact_rx_reset(epic);
                continue;
            }
            struct afk_compact_service_call response_call = {0};
            if (standard_call && available >= sizeof(response_call))
                memcpy(&response_call, s->buffer + AFK_COMPACT_BODY_HDR + sizeof(reply),
                       sizeof(response_call));
            bool invalid_call =
                standard_call && (available < sizeof(response_call) ||
                                  response_call.magic != AFK_SERVICE_CALL_MAGIC ||
                                  response_call.group != request_call.group ||
                                  response_call.command != request_call.command ||
                                  response_call.data_len > available - sizeof(response_call));
            bool iboot_refused = iboot && available == 0 &&
                    (reply.length & 0xff000000u) == 0xe0000000u;
            if (reply.status == request_status && !invalid_call &&
                !iboot_refused && !rtkit_deadline_expired(epic->afk->rtk)) {
                size_t copy_size = min(cap, available);
                if (copy_size)
                    memcpy(rxbuf, s->buffer + AFK_COMPACT_BODY_HDR + sizeof(reply), copy_size);
                if (rxsize)
                    *rxsize = copy_size;
                ret = rtkit_deadline_expired(epic->afk->rtk) ? -1 : 0;
            } else {
                printf("EPIC: invalid compact RPC result (status=0x%x length=0x%x available=%zu)\n",
                       reply.status, reply.length, available);
            }
        } else {
            printf("EPIC: short compact RPC descriptor\n");
        }
        /* Do not let the producer reuse a reply until its bytes have been copied. */
        afk_epic_rx_ack(epic);
        goto out;
    }

out:
    afk_epic_compact_rx_reset(epic);
    return ret;
}

int afk_epic_notify_rpc(afk_epic_ep_t *epic, u32 channel, u16 subtype,
                        const void *txbuf, size_t txsize,
                        void *rxbuf, size_t *rxsize, u32 timeout_ms, u32 *retcode)
{
    struct aop_epic_sub_hdr {
        u32 length;
        u8 sub_version;
        u8 category;
        u16 subtype;
        u16 tag;
        u16 unk1;
        u64 pad1;
        u32 inline_len;
    } PACKED;
    size_t total = sizeof(struct epic_hdr) + sizeof(struct aop_epic_sub_hdr) + txsize;
    u8 *msg = calloc(1, total);
    if (!msg)
        return -1;
    struct epic_hdr *hdr = (void *)msg;
    struct aop_epic_sub_hdr *sub = (void *)(hdr + 1);
    hdr->version = 2;
    hdr->seq = epic->seq++;
    sub->length = (u32)txsize;
    sub->sub_version = 2;
    sub->category = CAT_NOTIFY;
    sub->subtype = subtype;
    sub->tag = 1;
    if (txsize)
        memcpy((u8 *)(sub + 1), txbuf, txsize);

    printf("AOP-RPC: ep=%02x ch=%08x sub=%04x len=%zu send...\n",
            epic->ep, channel, subtype, txsize);
    int ret = afk_epic_tx(epic, channel, TYPE_NOTIFY, msg, total);
    free(msg);
    if (ret < 0) {
        printf("AOP-RPC: tx failed %d\n", ret);
        return ret;
    }

    u64 deadline = timeout_calculate(timeout_ms * 1000u);
    while (!timeout_expired(deadline)) {
        ret = afk_epic_work(epic->afk, epic->ep);
        if (ret < 0)
            return ret;
        if (ret != EPIC_DATA_READY) {
            usleep(100);
            continue;
        }
        struct afk_qe *qe;
        ret = afk_epic_rx(epic, &qe);
        if (ret < 0)
            return ret;
        struct epic_hdr *rhdr = (void *)qe->data;
        struct epic_sub_hdr *rsub = (void *)(rhdr + 1);
        printf("AOP-RPC: rx qe size=%u ch=%08x type=%u hdr.ver=%u sub=%02x/%04x\n",
                qe->size, qe->channel, qe->type, rhdr->version,
                rsub->category, rsub->type);
        if (qe->size >= sizeof(*rhdr) + sizeof(*rsub) &&
            rsub->category == CAT_REPLY) {
            const u8 *data = (const u8 *)(rsub + 1);
            size_t dlen = qe->size - sizeof(*rhdr) - sizeof(*rsub);
            if (dlen >= 4) {
                u32 rc;
                memcpy(&rc, data, 4);
                if (retcode)
                    *retcode = rc;
                if (rxbuf && rxsize) {
                    size_t n = dlen - 4;
                    if (n > *rxsize)
                        n = *rxsize;
                    memcpy(rxbuf, data + 4, n);
                    *rxsize = n;
                }
                afk_epic_rx_ack(epic);
                return 0;
            }
        } else if (qe->size >= sizeof(*rhdr) + sizeof(*rsub) &&
                   rsub->category == CAT_REPORT) {
            afk_epic_register_announce(epic, qe);
        }
        afk_epic_rx_ack(epic);
    }
    printf("AOP-RPC: timeout\n");
    return -1;
}

int afk_epic_command(afk_epic_ep_t *epic, int channel, u16 sub_type, void *txbuf, size_t txsize,
                     void *rxbuf, size_t *rxsize)
{
    if (epic->compact)
        return afk_epic_compact_command(epic, channel, sub_type, txbuf, txsize, rxbuf, rxsize);
    if (rtkit_deadline_expired(epic->afk->rtk))
        return -1;

    struct {
        struct epic_hdr hdr;
        struct epic_sub_hdr sub;
        struct epic_cmd cmd;
    } PACKED msg;

    assert(txsize <= epic->txbuf.sz);
    assert(!rxsize || *rxsize <= epic->rxbuf.sz);

    memset(&msg, 0, sizeof(msg));

    msg.hdr.version = 2;
    msg.hdr.seq = epic->seq++;
    msg.sub.length = sizeof(msg.cmd);
    msg.sub.version = 4;
    msg.sub.category = CAT_COMMAND;
    msg.sub.type = sub_type;
    msg.sub.seq = 0;
    msg.cmd.txbuf = epic->txbuf.dva;
    msg.cmd.txlen = txsize;
    msg.cmd.rxbuf = epic->rxbuf.dva;
    msg.cmd.rxlen = rxsize ? *rxsize : 0;

    memcpy(epic->txbuf.bfr, txbuf, txsize);

    int ret = afk_epic_tx(epic, channel, TYPE_COMMAND, &msg, sizeof msg);
    if (ret < 0) {
        printf("EPIC: failed to transmit command\n");
        return ret;
    }

    struct afk_qe *rmsg;
    struct epic_cmd *rcmd;

    while (true) {
        if (rtkit_deadline_expired(epic->afk->rtk))
            return -1;

        ret = afk_epic_work(epic->afk, epic->ep);
        if (ret < 0)
            return ret;
        else if (ret != EPIC_DATA_READY)
            continue;
        // will not block
        ret = afk_epic_rx(epic, &rmsg);
        if (ret < 0)
            return ret;

        if (rmsg->type != TYPE_REPLY && rmsg->type != TYPE_NOTIFY) {
            printf("EPIC: got unexpected message type %d during command\n", rmsg->type);
            afk_epic_rx_ack(epic);
            continue;
        }

        if (rmsg->size < sizeof(struct epic_hdr) + sizeof(struct epic_sub_hdr)) {
            printf("EPIC: short command reply\n");
            afk_epic_rx_ack(epic);
            return -1;
        }
        struct epic_hdr *hdr = (void *)(rmsg + 1);
        struct epic_sub_hdr *sub = (void *)(hdr + 1);

        if (sub->category == CAT_NOTIFY && sub->type == SUBTYPE_STD_SERVICE) {
            void *payload = rmsg->data + sizeof(struct epic_hdr) + sizeof(struct epic_sub_hdr);
            size_t payload_size =
                rmsg->size - sizeof(struct epic_hdr) - sizeof(struct epic_sub_hdr);
            afk_epic_rx_ack(epic);
            ret = afk_epic_handle_std_service(epic, channel, sub->category, sub->seq, payload,
                                              payload_size);
            if (ret < 0)
                return ret;
            continue;
        } else if (sub->category != CAT_REPLY || sub->type != sub_type) {
            printf("EPIC: got unexpected message %02x:%04x during command\n", sub->category,
                   sub->type);
            afk_epic_rx_ack(epic);
            continue;
        }

        if (rmsg->size < sizeof(struct epic_hdr) + sizeof(struct epic_sub_hdr) +
                             sizeof(struct epic_cmd)) {
            printf("EPIC: short RPC result\n");
            afk_epic_rx_ack(epic);
            return -1;
        }
        rcmd = (void *)(sub + 1);
        break;
    }

    if (rtkit_deadline_expired(epic->afk->rtk))
        return -1;

    if (rcmd->retcode != 0) {
        printf("EPIC: IOP returned 0x%x\n", rcmd->retcode);
        afk_epic_rx_ack(epic);
        return -1;
    }

    if (rxsize) {
        if (*rxsize < rcmd->rxlen || epic->rxbuf.sz < rcmd->rxlen) {
            printf("EPIC: RPC reply exceeds receive buffer\n");
            afk_epic_rx_ack(epic);
            return -1;
        }
        *rxsize = rcmd->rxlen;

        if (*rxsize && rcmd->rxbuf)
            memcpy(rxbuf, epic->rxbuf.bfr, *rxsize);
    }

    afk_epic_rx_ack(epic);

    return rtkit_deadline_expired(epic->afk->rtk) ? -1 : 0;
}

static void afk_epic_register_announce(afk_epic_ep_t *epic, struct afk_qe *msg)
{
    if (msg->size < sizeof(struct epic_hdr) + sizeof(struct epic_sub_hdr))
        return;
    struct epic_hdr *hdr = (void *)(msg + 1);
    struct epic_sub_hdr *sub = (void *)(hdr + 1);
    if ((hdr->version != 2 && hdr->version != 4) ||
        sub->category != CAT_REPORT ||
        (sub->type != SUBTYPE_ANNOUNCE && sub->type != SUBTYPE_STD_SERVICE))
        return;
    if (sub->length < sizeof(struct epic_announce) ||
        sub->length > msg->size - sizeof(*hdr) - sizeof(*sub)) {
        printf("AFK[ep:%02x]: invalid service announcement length\n", epic->ep);
        return;
    }
    struct epic_announce *announce = (void *)(sub + 1);
    char announce_name[33];
    memcpy(announce_name, announce->name, 32);
    announce_name[32] = 0;
    u32 channel = msg->channel;
    size_t props_size = sub->length - offsetof(struct epic_announce, props);
    char *epic_name = NULL, *epic_class = NULL;
    s64 epic_unit = -1;
    const char *service_name = announce_name;
    if (sub->type == SUBTYPE_STD_SERVICE) {
        channel = (u32)announce->props[0] | ((u32)announce->props[1] << 8) |
                  ((u32)announce->props[2] << 16) | ((u32)announce->props[3] << 24);
        props_size = 0;
    } else if (props_size > 36) {
        struct dcp_parse_ctx ctx;
        if (parse(announce->props, props_size, &ctx) == 0 &&
            parse_epic_service_init(&ctx, &epic_name, &epic_class, &epic_unit) == 0)
            service_name = epic_class ? epic_class : epic_name ? epic_name : announce_name;
    }
    const afk_epic_service_ops_t *ops = afk_match_service(epic, service_name);
    if (!ops)
        ops = afk_match_service(epic, announce_name);
    printf("AFK[ep:%02x]: announce type=%x name='%s' service='%s' props=%zu ch=%u ops=%p\n",
            epic->ep, sub->type, announce_name, service_name, props_size, channel, (void *)ops);
    if (ops) {
        bool dup = false;
        for (u32 i = 0; i < epic->num_channels; i++)
            if (epic->services[i].enabled && epic->services[i].channel == channel)
                dup = true;
        if (!dup && epic->num_channels < AFK_MAX_CHANNEL) {
            afk_epic_service_t *service = &epic->services[epic->num_channels++];
            service->enabled = true;
            service->ops = ops;
            service->intf = epic->intf;
            service->epic = epic;
            service->channel = channel;
            service->seq = 0;
            if (ops->init)
                ops->init(service, epic_name ? epic_name : announce_name,
                          service_name, epic_unit);
        }
    }
    free(epic_name);
    free(epic_class);
}

static void afk_epic_notify_handler(afk_epic_ep_t *epic)
{
    struct afk_qe *rmsg;
    // will not block
    int ret = afk_epic_rx(epic, &rmsg);
    if (ret < 0) {
        afk_epic_compact_rx_reset(epic);
        return;
    }

    ret = afk_epic_compact_receive(epic, rmsg);
    if (ret == 2) {
        const struct afk_compact_rx *packet = &epic->compact_rx;
        const struct epic_compact_sub_hdr *sub = (const void *)(packet->buffer + 8);
        if (sub->category == 1 && sub->type == SUBTYPE_STD_SERVICE) {
            if (afk_epic_compact_call(epic) < 0)
                printf("EPIC: failed to process compact service callback\n");
            return;
        }
        int announced = 0;
        u16 channel = packet->intf;
        if (sub->category == 0 && sub->type == 0x11)
            announced = afk_epic_compact_announce(epic, epic->intf);
        afk_epic_rx_ack(epic);
        afk_epic_compact_rx_reset(epic);
        if (announced > 0 && afk_epic_auto_start_service(epic, channel) < 0)
            printf("EPIC: failed to start announced compact service\n");
        return;
    }
    if (ret) {
        afk_epic_rx_ack(epic);
        if (ret < 0)
            afk_epic_compact_rx_reset(epic);
        return;
    }
    if (rmsg->size < sizeof(struct epic_hdr) + sizeof(struct epic_sub_hdr)) {
        afk_epic_rx_ack(epic);
        return;
    }

    if (rmsg->type != TYPE_NOTIFY) {
        dprintf("EPIC[0x%02x]: got unexpected message type %d in %s\n", epic->ep, rmsg->type,
                __func__);
        afk_epic_rx_ack(epic);
        return;
    }

    struct epic_hdr *hdr = (void *)(rmsg + 1);
    struct epic_sub_hdr *sub = (void *)(hdr + 1);

    if (sub->category == CAT_NOTIFY && sub->type == SUBTYPE_STD_SERVICE) {
        void *payload = rmsg->data + sizeof(struct epic_hdr) + sizeof(struct epic_sub_hdr);
        size_t payload_size = rmsg->size - sizeof(struct epic_hdr) - sizeof(struct epic_sub_hdr);
        afk_epic_handle_std_service(epic, rmsg->channel, sub->category, sub->seq, payload,
                                    payload_size);
    } else if (sub->category == CAT_REPORT &&
               (sub->type == SUBTYPE_ANNOUNCE || sub->type == SUBTYPE_STD_SERVICE)) {
        afk_epic_register_announce(epic, rmsg);
    } else {
        dprintf("EPIC[0x%02x]: %s: rx: Ch %u, Type:0x%02x sub cat:%x type:%x \n", epic->ep,
                __func__, rmsg->channel, rmsg->type, sub->category, sub->type);
    }

    afk_epic_rx_ack(epic);
}

afk_epic_ep_t *afk_epic_begin_ep(afk_epic_t *afk, int endpoint,
                                 const afk_epic_service_ops_t *ops, bool notify)
{
    if (rtkit_deadline_expired(afk->rtk) || endpoint < 0x20 || endpoint >= 0x30)
        return NULL;

    afk_epic_ep_t *epic = calloc(1, sizeof(afk_epic_ep_t));
    if (!epic)
        return NULL;

    epic->ep = endpoint;
    epic->afk = afk;
    epic->ops = ops;
    afk->endpoint[endpoint - 0x20] = epic;
    if (notify)
        epic->recv_handler = afk_epic_notify_handler;

    if (!rtkit_start_ep(afk->rtk, endpoint)) {
        printf("EPIC: failed to start endpoint %d\n", endpoint);
        goto err;
    }
    afk_epic_iboot_state(epic, "start-sent");

    struct rtkit_message msg = {endpoint, FIELD_PREP(RBEP_TYPE, RBEP_INIT)};
    if (!rtkit_send(afk->rtk, &msg)) {
        printf("EPIC: failed to send init message\n");
        goto err;
    }
    afk_epic_iboot_state(epic, "init-sent");
    return epic;

err:
    afk_epic_compact_rx_reset(epic);
    afk->endpoint[endpoint - 0x20] = NULL;
    free(epic);
    return NULL;
}

int afk_epic_wait_ep(afk_epic_ep_t *epic)
{
    while (!epic->started) {
        int ret = afk_epic_poll(epic->afk, epic->ep, true);
        if (ret < 0)
            return ret;
        if (ret > 0)
            printf("EPIC: received unexpected message during init\n");
    }
    return rtkit_deadline_expired(epic->afk->rtk) ? -1 : 0;
}

afk_epic_ep_t *afk_epic_start_ep(afk_epic_t *afk, int endpoint, const afk_epic_service_ops_t *ops,
                                 bool notify)
{
    afk_epic_ep_t *epic = afk_epic_begin_ep(afk, endpoint, ops, notify);
    if (!epic)
        return NULL;
    if (afk_epic_wait_ep(epic) < 0) {
        afk_epic_compact_rx_reset(epic);
        afk->endpoint[endpoint - 0x20] = NULL;
        free(epic);
        return NULL;
    }
    return epic;
}

int afk_epic_shutdown_ep(afk_epic_ep_t *epic)
{
    /* Unlike shared/DMA buffers, the collector is safe to release even if shutdown fails. */
    afk_epic_compact_rx_reset(epic);
    struct rtkit_message msg = {epic->ep, FIELD_PREP(RBEP_TYPE, RBEP_SHUTDOWN)};
    if (!rtkit_send(epic->afk->rtk, &msg)) {
        printf("EPIC: failed to send shutdown message\n");
        return -1;
    }

    while (epic->started) {
        int ret = afk_epic_poll(epic->afk, epic->ep, true);
        if (ret < 0)
            return ret;
    }

    if (rtkit_deadline_expired(epic->afk->rtk))
        return -1;

    rtkit_free_buffer(epic->afk->rtk, &epic->buf);
    rtkit_free_buffer(epic->afk->rtk, &epic->rxbuf);
    rtkit_free_buffer(epic->afk->rtk, &epic->txbuf);

    epic->afk->endpoint[epic->ep - 0x20] = NULL;

    free(epic);
    return 0;
}

static const afk_epic_service_ops_t *afk_match_service(afk_epic_ep_t *ep, const char *name)
{
    const afk_epic_service_ops_t *ops;

    if (!name || !name[0])
        return NULL;
    if (!ep->ops)
        return NULL;

    for (ops = ep->ops; ops->name[0]; ops++) {
        if (strcmp(ops->name, name) == 0)
            return ops;
        /* Logical service templates use 'E' for the external instance
         * (dispextE -> dispext0/dispext1). */
        const char* p = ops->name;
        const char* q = name;
        bool ok = true;
        while (*p && *q) {
            if (*p == 'E' && (*q == '0' || *q == '1' || *q == '2' || *q == '3')) {
                p++;
                q++;
                continue;
            }
            if (*p != *q) {
                ok = false;
                break;
            }
            p++;
            q++;
        }
        if (ok && *p == 0 && *q == 0)
            return ops;
    }

    return NULL;
}

static const afk_epic_service_ops_t *afk_epic_compact_match(afk_epic_ep_t *epic,
                                                          const char *wire_name,
                                                          char name[33], s64 *unit)
{
    memcpy(name, wire_name, 33);
    *unit = -1;
    char *suffix = strrchr(name, ':');
    if (suffix && suffix[1]) {
        const char *digits = suffix + 1;
        bool negative = *digits == '-';
        if (*digits == '-' || *digits == '+')
            digits++;
        u64 limit = negative ? 0x8000000000000000ULL : 0x7fffffffffffffffULL;
        u64 value = 0;
        bool valid = *digits != 0;
        for (const char *p = digits; *p; p++) {
            if (rtkit_deadline_expired(epic->afk->rtk) || *p < '0' || *p > '9' ||
                value > (limit - (u64)(*p - '0')) / 10) {
                valid = false;
                break;
            }
            value = value * 10 + (*p - '0');
        }
        if (valid) {
            *suffix = 0;
            if (negative && value == 0x8000000000000000ULL)
                *unit = -0x7fffffffffffffffLL - 1;
            else
                *unit = negative ? -(s64)value : (s64)value;
        }
    }

    /* Match a registered service with an optional namespace and numeric unit. */
    const afk_epic_service_ops_t *ops = afk_match_service(epic, name);
    if (!ops) {
        char *service_name = strchr(name, ':');
        if (service_name) {
            service_name++;
            memmove(name, service_name, strlen(service_name) + 1);
            ops = afk_match_service(epic, name);
        }
    }
    if (!ops) {
        /* Compact announcements cut the service name to the 32-byte wire
         * field (e.g. dispext0:dcpav-audio-interface-). Match such a cut
         * against the registered canonical name by prefix. */
        size_t len = strlen(name);
        if (len >= 12) {
            for (const afk_epic_service_ops_t *cand = epic->ops;
                 cand && cand->name[0]; cand++) {
                if (!strcmp(cand->name, "*"))
                    continue;
                if (!strncmp(cand->name, name, len)) {
                    ops = cand;
                    break;
                }
            }
        }
    }
    if (ops && !strcmp(ops->name, "*"))
        return NULL;
    return ops;
}

static int afk_epic_compact_announce(afk_epic_ep_t *epic, void *intf)
{
    const struct afk_compact_rx *s = &epic->compact_rx;
    char wire_name[33], name[33];
    s64 unit;

    if (rtkit_deadline_expired(epic->afk->rtk) ||
        s->total < AFK_COMPACT_BODY_HDR + 32 || s->received != s->total)
        return -1;
    memcpy(wire_name, s->buffer + AFK_COMPACT_BODY_HDR, 32);
    wire_name[32] = 0;
    const afk_epic_service_ops_t *ops = afk_epic_compact_match(epic, wire_name, name, &unit);
    if (afk_epic_is_iboot(epic)) {
        char value[32];
        kboot_set_chosen("asahi,iboot-service-name", name);
        kboot_set_chosen("asahi,iboot-service-class", name);
        snprintf(value, sizeof(value), "%lld", (long long)unit);
        kboot_set_chosen("asahi,iboot-service-unit", value);
        kboot_set_chosen("asahi,iboot-service-matched", ops ? "1" : "0");
    }
    if (rtkit_deadline_expired(epic->afk->rtk))
        return -1;
    if (!ops) {
        printf("AFK[ep:%02x]: unable to match compact service %s on interface %u\n",
               epic->ep, wire_name, s->intf);
        return 0;
    }
    if (afk_epic_find_service(epic, s->intf)) {
        dprintf("AFK[ep:%02x]: duplicate compact service on interface %u\n", epic->ep, s->intf);
        return 0;
    }
    if (epic->num_channels >= AFK_MAX_CHANNEL)
        return -1;
    afk_epic_service_t *service = &epic->services[epic->num_channels++];
    service->enabled = true;
    service->ops = ops;
    service->intf = intf;
    service->epic = epic;
    service->channel = s->intf;
    service->seq = 0;
    if (ops->init)
        ops->init(service, name, name, unit);
    dprintf("AFK[ep:%02x]: new compact service %s on interface %u\n", epic->ep, name, s->intf);
    return rtkit_deadline_expired(epic->afk->rtk) ? -1 : 1;
}

static int afk_epic_start_interface_impl(afk_epic_ep_t *epic, void *intf, int expected,
                                          size_t txsize, size_t rxsize)
{
    int services = 0;
    struct afk_qe *msg;
    struct epic_announce *announce;
    bool first_packet = true;
    epic->intf = intf;

    /* consume messages for other endpoints, syslog or ioreport might be noisy
     * at startup */
    while (1) {
        if (rtkit_deadline_expired(epic->afk->rtk))
            return -1;

        int ret = afk_epic_work(epic->afk, epic->ep);
        if (ret < 0)
            return ret;
        if (ret == EPIC_DATA_READY)
            break;
    }

    u64 timeout = timeout_calculate(500000);

    while (epic->compact_rx.received || !timeout_expired(timeout)) {
        if (rtkit_deadline_expired(epic->afk->rtk))
            return -1;

        s64 epic_unit = -1;
        char *epic_name = NULL;
        char *epic_class = NULL;
        const char *service_name = NULL;

        int ret = afk_epic_work(epic->afk, epic->ep);
        if (ret < 0)
            return ret;
        else if (ret != EPIC_DATA_READY)
            continue;

        ret = afk_epic_rx(epic, &msg);
        if (ret < 0)
            return ret;

        if (first_packet && afk_epic_is_iboot(epic)) {
            char value[160];
            snprintf(value, sizeof(value), "%08x:%08x:%08x:", msg->type, msg->channel, msg->size);
            size_t length = msg->size < 64 ? msg->size : 64;
            for (size_t i = 0; i < length; i++)
                snprintf(value + 27 + 2 * i, 3, "%02x", (unsigned int)msg->data[i]);
            value[27 + 2 * length] = 0;
            kboot_set_chosen("asahi,iboot-first-packet", value);
            first_packet = false;
        }

        ret = afk_epic_compact_receive(epic, msg);
        if (ret) {
            u16 channel = epic->compact_rx.intf;
            if (ret == 2) {
                const struct epic_compact_sub_hdr *sub =
                    (const void *)(epic->compact_rx.buffer + 8);
                if (sub->category == 1 && sub->type == SUBTYPE_STD_SERVICE) {
                    ret = afk_epic_compact_call(epic);
                    if (ret < 0)
                        return ret;
                    continue;
                }
                ret = sub->category == 0 && sub->type == 0x11
                          ? afk_epic_compact_announce(epic, intf)
                          : 0;
                afk_epic_rx_ack(epic);
                afk_epic_compact_rx_reset(epic);
                if (ret < 0)
                    return ret;
                if (ret > 0) {
                    /* Start is sent, not acknowledged; upstream needs no start reply. */
                    ret = afk_epic_auto_start_service(epic, channel);
                    if (ret < 0)
                        return ret;
                    if (++services >= expected)
                        break;
                }
            } else {
                afk_epic_rx_ack(epic);
                if (ret < 0)
                    return ret;
            }
            continue;
        }

        if (msg->type != TYPE_NOTIFY && msg->type != TYPE_REPLY) {
            dprintf("AFK[ep:%02x]: got unexpected message type %d during iface start\n", epic->ep,
                    msg->type);
            afk_epic_rx_ack(epic);
            continue;
        }

        if (msg->size < sizeof(struct epic_hdr) + sizeof(struct epic_sub_hdr)) {
            afk_epic_rx_ack(epic);
            continue;
        }
        struct epic_hdr *hdr = (void *)(msg + 1);
        struct epic_sub_hdr *sub = (void *)(hdr + 1);

        if ((hdr->version != 2 && hdr->version != 4) ||
            sub->category != CAT_REPORT ||
            (sub->type != SUBTYPE_ANNOUNCE && sub->type != SUBTYPE_STD_SERVICE)) {
            dprintf("AFK[ep:%02x]: got unexpected message %02x:%04x during iface start\n", epic->ep,
                    sub->category, sub->type);
            afk_epic_rx_ack(epic);
            continue;
        }

        if (epic->num_channels >= AFK_MAX_CHANNEL) {
            printf("AFK[ep:%02x]: Out of free service for service on channel %d\n", epic->ep,
                   msg->channel);
            afk_epic_rx_ack(epic);
            continue;
        }

        if (sub->length < sizeof(struct epic_announce) ||
            sub->length > msg->size - sizeof(*hdr) - sizeof(*sub)) {
            printf("AFK: invalid service announcement length\n");
            afk_epic_rx_ack(epic);
            continue;
        }
        announce = (void *)(sub + 1);
        char announce_name[33];
        memcpy(announce_name, announce->name, 32);
        announce_name[32] = 0;
        if (sub->type == SUBTYPE_STD_SERVICE) {
            msg->channel = (u32)announce->props[0] | ((u32)announce->props[1] << 8) |
                           ((u32)announce->props[2] << 16) | ((u32)announce->props[3] << 24);
        }

        size_t props_size = sub->length - offsetof(struct epic_announce, props);

        if (props_size > 36) {
            struct dcp_parse_ctx ctx;

            int ret = parse(announce->props, props_size, &ctx);
            if (ret) {
                printf("AFK[ep:%02x]: Failed to parse service init props (len=%zu) for %s\n",
                       epic->ep, props_size, announce_name);
                afk_epic_rx_ack(epic);
                continue;
            }
            ret = parse_epic_service_init(&ctx, &epic_name, &epic_class, &epic_unit);
            if (ret) {
                printf("AFK[ep:%02x]: failed to extract init props (len=%zu): %d\n", epic->ep,
                       props_size, ret);
                hexdump(announce->props, props_size);
                afk_epic_rx_ack(epic);
                continue;
            }
            service_name = epic_class ? epic_class : epic_name ? epic_name : announce_name;
        } else {
            service_name = announce_name;
        }

        const afk_epic_service_ops_t *ops = afk_match_service(epic, service_name);
        if (!ops)
            ops = afk_match_service(epic, announce_name);
        if (afk_epic_is_iboot(epic)) {
            char value[128];
            snprintf(value, sizeof(value), "%.*s", 127, epic_name ? epic_name : "");
            kboot_set_chosen("asahi,iboot-service-name", value);
            snprintf(value, sizeof(value), "%.*s", 127, epic_class ? epic_class : "");
            kboot_set_chosen("asahi,iboot-service-class", value);
            snprintf(value, sizeof(value), "%lld", (long long)epic_unit);
            kboot_set_chosen("asahi,iboot-service-unit", value);
            kboot_set_chosen("asahi,iboot-service-matched", ops ? "1" : "0");
        }
        if (!ops) {
            printf("AFK[ep:%02x]: unable to match service %s on channel %d\n", epic->ep,
                   service_name, msg->channel);
            afk_epic_rx_ack(epic);
            continue;
        }

        afk_epic_service_t *service = &epic->services[epic->num_channels++];
        service->enabled = true;
        service->ops = ops;
        service->intf = intf;
        service->epic = epic;
        service->channel = msg->channel;
        service->seq = 0;

        ops->init(service, epic_name, service_name, epic_unit);
        dprintf("AFK[ep:%02x]: new service %s on channel %d\n", epic->ep, service_name,
                msg->channel);
        free(epic_name);
        free(epic_class);

        afk_epic_rx_ack(epic);
        if (++services >= expected)
            break;
    }

    if (rtkit_deadline_expired(epic->afk->rtk))
        return -1;

    if (!services) {
        printf("AFK[ep:%02x]: too many unexpected messages, giving up\n", epic->ep);
        return -1;
    }

    /* Compact commands carry their bytes inline, never through DMA descriptors. */
    if (epic->compact)
        return 0;
    if (afk_epic_is_iboot(epic))
        kboot_set_chosen("asahi,iboot-transport", "legacy");

    if (!rtkit_alloc_buffer(epic->afk->rtk, &epic->rxbuf, rxsize)) {
        printf("AFK[ep:%02x]: failed to allocate rx buffer\n", epic->ep);
        return -1;
    }

    if (!rtkit_alloc_buffer(epic->afk->rtk, &epic->txbuf, txsize)) {
        printf("AFK[ep:%02x]: failed to allocate tx buffer\n", epic->ep);
        return -1;
    }

    dprintf("AFK[ep:%02x]: started interface with %d services\n", epic->ep, services);

    return rtkit_deadline_expired(epic->afk->rtk) ? -1 : 0;
}

int afk_epic_start_interface(afk_epic_ep_t *epic, void *intf, int expected, size_t txsize,
                             size_t rxsize)
{
    int ret = afk_epic_start_interface_impl(epic, intf, expected, txsize, rxsize);
    afk_epic_compact_rx_reset(epic);
    return ret;
}

afk_epic_t *afk_epic_init(rtkit_dev_t *rtkit)
{
    afk_epic_t *afk = calloc(sizeof(*afk), 1);

    if (!afk)
        return NULL;

    afk->rtk = rtkit;

    return afk;
}

int afk_epic_shutdown(afk_epic_t *afk)
{
    for (int i = 0; i < 0x10; i++)
        if (afk->endpoint[i])
            afk_epic_compact_rx_reset(afk->endpoint[i]);

    for (int i = 0; i < 0x10; i++) {
        if (afk->endpoint[i]) {
            int ret = afk_epic_shutdown_ep(afk->endpoint[i]);
            if (ret < 0) {
                /* Polling shutdown may have collected data for another endpoint. */
                for (int j = 0; j < 0x10; j++)
                    if (afk->endpoint[j])
                        afk_epic_compact_rx_reset(afk->endpoint[j]);
                return ret;
            }
        }
    }

    free(afk);

    return 0;
}
