#include <stdint.h>
#include <string.h>
#include <kernel/kernel.h>
#include <kernel/hw_info.h>
#include <mm/mmu.h>
#include <mm/dma.h>
#include <dev/timer.h>
#include <kernel/system.h>
#include <kernel/core.h>
#include <kprintf.h>
#include "hw_arch.h"
#include <dgx_spark.h>

/*
 * Minimal polled NVMe writer for the persistent SPARK.LOG file.
 *
 * The UEFI loader preallocates \EFI\ewokos\SPARK.LOG on the boot ESP, walks
 * its FAT32 cluster chain and publishes the absolute 512-byte LBAs in the
 * bootinfo page.  This driver lazily maps the NVMe BAR, initialises the
 * controller with the admin queue, validates a 512-byte namespace, and
 * writes 64KB console snapshots into rotating file slots.  Only the cluster
 * LBAs owned by SPARK.LOG are ever written; every access is checked against
 * the namespace size.  SMMU translation is assumed bypassed (UEFI default).
 */

#define NVME_REG_CAP   0x00
#define NVME_REG_INTMS 0x0C
#define NVME_REG_CC    0x14
#define NVME_REG_CSTS  0x1C
#define NVME_REG_AQA   0x24
#define NVME_REG_ASQ   0x28
#define NVME_REG_ACQ   0x30

#define NVME_CC_EN     (1u << 0)
#define NVME_CC_IOSQES (6u << 16)
#define NVME_CC_IOCQES (4u << 20)
#define NVME_CSTS_RDY  (1u << 0)
#define NVME_CSTS_CFS  (1u << 1)

#define NVME_ADM_CREATE_IO_SQ 0x01
#define NVME_ADM_CREATE_IO_CQ 0x05
#define NVME_ADM_IDENTIFY     0x06
#define NVME_ADM_GET_LOG_PAGE 0x02
#define NVME_IO_FLUSH         0x00
#define NVME_IO_WRITE         0x01
#define NVME_IO_READ          0x02

#define ADMIN_Q 4u
#define IO_Q    16u
#define CTRL_BYTES (32*1024u)
/* 64 KiB data buffer + one 4 KiB PRP-list page (controller page size 4 KiB). */
#define DATA_BYTES (80*1024u)
#define DATA_MAX_SECTORS 128u          /* 64 KiB per I/O command */
#define PRP_LIST_OFF (64*1024u)

#define CTRL_ASQ    0x0000u
#define CTRL_ACQ    0x1000u
#define CTRL_IOSQ   0x2000u
#define CTRL_IOCQ   0x3000u
#define CTRL_IDBUF  0x4000u

typedef struct __attribute__((packed)) {
    uint8_t  opcode;
    uint8_t  flags;
    uint16_t cid;
    uint32_t nsid;
    uint32_t res0[2];
    uint64_t mptr;
    uint64_t prp1;
    uint64_t prp2;
    uint32_t cdw10;
    uint32_t cdw11;
    uint32_t cdw12;
    uint32_t cdw13;
    uint32_t cdw14;
    uint32_t cdw15;
} nvme_sqe_t;

typedef struct __attribute__((packed)) {
    uint32_t result;
    uint32_t res1;
    uint16_t sq_head;
    uint16_t sq_id;
    uint16_t cid;
    uint16_t status;
} nvme_cqe_t;

_Static_assert(sizeof(nvme_sqe_t) == 64, "nvme sqe");
_Static_assert(sizeof(nvme_cqe_t) == 16, "nvme cqe");

static volatile uint8_t* nv_regs = 0;
static int nv_state = 0;          /* 0 uninit, 1 ready, -1 failed */
static uint32_t nv_stride = 4;
static uint16_t nv_cid = 1;
static uint64_t nv_nsze = 0;
static uint32_t nv_nsid = 0;
static ewokos_addr_t ctrl_phys = 0;
static ewokos_addr_t data_phys = 0;
static volatile uint8_t* ctrl_va = 0;
static volatile uint8_t* data_va = 0;
static uint16_t asq_tail, acq_head, acq_phase = 1;
static uint16_t iosq_tail, iocq_head, iocq_phase = 1;

uint32_t dgx_log_cluster_sectors = 0;
uint32_t dgx_log_cluster_count = 0;
uint32_t dgx_log_file_size = 0;
uint32_t dgx_log_nsid = 0;
uint32_t dgx_log_cluster_lba[DGX_LOG_MAX_CLUSTERS];
uint64_t dgx_log_part_lba = 0;
uint64_t dgx_log_part_sectors = 0;

void dgx_diag_dump(uint32_t stage);

static int log_begun = 0;
static char log_dump_buf[DGX_LOG_SLOT_PAYLOAD];
static uint32_t log_boot_count = 0;
static uint32_t log_active_slot = 0;
static uint32_t log_slot_count = 0;
static uint32_t log_seq = 0;
static uint32_t log_len = 0;

/* Serialize the shared bounce buffer, queue state and file headers across
   the early kernel dump and user-space boot-logd / watchdog reset. */
static int32_t _log_spin = 0;
static inline uint32_t log_lock(void) {
    uint32_t f = __int_off();
#ifdef KERNEL_SMP
    mcore_lock(&_log_spin);
#endif
    return f;
}
static inline void log_unlock(uint32_t f) {
#ifdef KERNEL_SMP
    mcore_unlock(&_log_spin);
#endif
    __int_on(f);
}

static inline uint32_t nv_r32(uint32_t off) {
    return *(volatile uint32_t*)(nv_regs + off);
}

static inline void nv_w32(uint32_t off, uint32_t v) {
    *(volatile uint32_t*)(nv_regs + off) = v;
}

static inline void nv_w64(uint32_t off, uint64_t v) {
    nv_w32(off, (uint32_t)v);
    nv_w32(off + 4, (uint32_t)(v >> 32));
}

static inline void dma_barrier(void) {
    __asm__ volatile("dsb sy" ::: "memory");
}

static int log_lba_ok(uint64_t lba, uint32_t sectors) {
    if (sectors == 0 || dgx_log_part_sectors == 0)
        return 0;
    if (dgx_log_part_lba > UINT64_MAX - dgx_log_part_sectors)
        return 0;
    if (lba < dgx_log_part_lba)
        return 0;
    uint64_t off = lba - dgx_log_part_lba;
    if (off > dgx_log_part_sectors ||
            sectors > dgx_log_part_sectors - off)
        return 0;
    if (lba >= nv_nsze || sectors > nv_nsze - lba)
        return 0;
    return 1;
}

static int log_area_sane(void) {
    if (dgx_log_cluster_count == 0 ||
            dgx_log_cluster_count > DGX_LOG_MAX_CLUSTERS)
        return 0;
    if (dgx_log_cluster_sectors == 0 ||
            dgx_log_cluster_sectors > 128 ||
            (dgx_log_cluster_sectors &
             (dgx_log_cluster_sectors - 1u)) != 0)
        return 0;
    if (dgx_log_file_size < DGX_LOG_HEADER_BYTES + DGX_LOG_SLOT_BYTES ||
            dgx_log_file_size > DGX_LOG_FILE_BYTES)
        return 0;
    if (dgx_log_part_sectors == 0 ||
            dgx_log_part_lba > UINT64_MAX - dgx_log_part_sectors)
        return 0;
    uint64_t cs = (uint64_t)dgx_log_cluster_sectors;
    if (cs > dgx_log_part_sectors ||
            (uint64_t)dgx_log_file_size >
                (uint64_t)dgx_log_cluster_count * cs * 512ULL)
        return 0;
    for (uint32_t i = 0; i < dgx_log_cluster_count; i++) {
        uint64_t base = dgx_log_cluster_lba[i];
        if (base < dgx_log_part_lba ||
                base - dgx_log_part_lba > dgx_log_part_sectors - cs)
            return 0;
        for (uint32_t j = 0; j < i; j++) {
            uint64_t other = dgx_log_cluster_lba[j];
            if (base < other + cs && other < base + cs)
                return 0;
        }
    }
    return 1;
}

static int nv_poll_cq(volatile uint8_t* cq, uint16_t* head, uint16_t* phase,
        uint32_t cq_dbl, uint32_t mask, uint64_t timeout_us) {
    uint64_t start = timer_read_sys_usec();
    uint32_t spin = 0;
    for (;;) {
        volatile uint32_t* dw3 = (volatile uint32_t*)
                (cq + (uint32_t)*head * sizeof(nvme_cqe_t) + 12u);
        uint32_t v = *dw3;
        if (((v >> 16) & 1u) == (uint32_t)*phase) {
            uint32_t sf = (v >> 17) & 0x7FFFu;
            *head = (uint16_t)((*head + 1u) & mask);
            if (*head == 0)
                *phase ^= 1u;
            nv_w32(cq_dbl, *head);
            return sf ? -2 : 0;
        }
        if ((++spin & 0x3FFu) == 0 &&
                timer_read_sys_usec() - start > timeout_us)
            return -1;
    }
}

static int nv_admin_submit(const nvme_sqe_t* cmd) {
    volatile nvme_sqe_t* sq = (volatile nvme_sqe_t*)(ctrl_va + CTRL_ASQ);
    memcpy((void*)&sq[asq_tail], cmd, sizeof(*cmd));
    dma_barrier();
    asq_tail = (uint16_t)((asq_tail + 1u) & (ADMIN_Q - 1u));
    nv_w32(0x1000u, asq_tail);
    return nv_poll_cq(ctrl_va + CTRL_ACQ, &acq_head, &acq_phase,
            0x1000u + nv_stride, ADMIN_Q - 1u, 5000000u);
}

static int nv_io_submit(const nvme_sqe_t* cmd) {
    volatile nvme_sqe_t* sq = (volatile nvme_sqe_t*)(ctrl_va + CTRL_IOSQ);
    memcpy((void*)&sq[iosq_tail], cmd, sizeof(*cmd));
    dma_barrier();
    iosq_tail = (uint16_t)((iosq_tail + 1u) & (IO_Q - 1u));
    nv_w32(0x1000u + 2u * nv_stride, iosq_tail);
    return nv_poll_cq(ctrl_va + CTRL_IOCQ, &iocq_head, &iocq_phase,
            0x1000u + 3u * nv_stride, IO_Q - 1u, 5000000u);
}

static int nvme_io_rw_bounce_ex(uint64_t lba, uint32_t sectors, int write,
        int log_area) {
    nvme_sqe_t c;
    if (nv_state != 1 || nv_nsid == 0 ||
            sectors == 0 || sectors > DATA_MAX_SECTORS)
        return -1;
    if (log_area) {
        if (!log_lba_ok(lba, sectors))
            return -1;
    } else {
        if (lba >= nv_nsze || sectors > nv_nsze - lba)
            return -1;
    }
    memset(&c, 0, sizeof(c));
    c.opcode = write ? NVME_IO_WRITE : NVME_IO_READ;
    c.cid = nv_cid++;
    c.nsid = nv_nsid;
    c.prp1 = data_phys;
    uint32_t bytes = sectors * 512u;
    if (bytes > 4096u) {
        if (bytes <= 8192u) {
            c.prp2 = data_phys + 4096u;
        } else {
            /* Two pages or more: PRP2 points to a PRP-list page covering
             * pages 1..ceil(bytes/4096)-1 of the contiguous data buffer. */
            uint32_t pages = (bytes + 4095u) / 4096u;
            volatile uint64_t* prp =
                (volatile uint64_t*)(data_va + PRP_LIST_OFF);
            for (uint32_t i = 1; i < pages; i++)
                prp[i - 1] = (uint64_t)data_phys + (uint64_t)i * 4096u;
            c.prp2 = (uint64_t)data_phys + PRP_LIST_OFF;
        }
    }
    c.cdw10 = (uint32_t)lba;
    c.cdw11 = (uint32_t)(lba >> 32);
    c.cdw12 = sectors - 1u;
    dma_barrier();
    return nv_io_submit(&c);
}

static int nvme_io_rw_bounce(uint64_t lba, uint32_t sectors, int write) {
    return nvme_io_rw_bounce_ex(lba, sectors, write, 1);
}

static int nvme_active_ns_info(uint32_t target, uint32_t* first_out,
        uint32_t* count_out, int* found_out, int* terminated_out) {
    memset((void*)((uint8_t*)ctrl_va + CTRL_IDBUF), 0, 4096);
    nvme_sqe_t c;
    memset(&c, 0, sizeof(c));
    c.opcode = NVME_ADM_IDENTIFY;
    c.cid = nv_cid++;
    c.nsid = 0;
    c.prp1 = ctrl_phys + CTRL_IDBUF;
    c.cdw10 = 2u;   /* CNS=2: active namespace ID list */
    if (nv_admin_submit(&c) != 0)
        return -1;
    dma_barrier();
    const volatile uint8_t* id = ctrl_va + CTRL_IDBUF;
    uint32_t cnt = 0, first = 0;
    int found = 0, term = 0;
    for (uint32_t i = 0; i < 1024; i++) {
        uint32_t v = (uint32_t)id[i * 4u] |
                ((uint32_t)id[i * 4u + 1u] << 8) |
                ((uint32_t)id[i * 4u + 2u] << 16) |
                ((uint32_t)id[i * 4u + 3u] << 24);
        if (v == 0) {
            term = 1;
            break;
        }
        if (cnt == 0)
            first = v;
        if (target != 0 && v == target)
            found = 1;
        cnt++;
    }
    *first_out = first;
    *count_out = cnt;
    *found_out = found;
    *terminated_out = term;
    return 0;
}

static int nvme_init(void) {
    if (nv_state == 1)
        return 0;
    if (nv_state == -1)
        return -1;
    nv_state = -1;

    if (!dgx_nvme_present || dgx_nvme_bar_phy == 0) {
        dgx_dbg_puts("dgx: plog: no NVMe controller\n");
        return -1;
    }
    if (!log_area_sane()) {
        dgx_dbg_puts("dgx: plog: no valid SPARK.LOG cluster map\n");
        return -1;
    }

    uint64_t bar_page = ALIGN_DOWN(dgx_nvme_bar_phy, PAGE_SIZE);
    uint64_t bar_off = dgx_nvme_bar_phy & (PAGE_SIZE - 1);
    if (bar_off + 0x10000u > DGX_NVME_WIN_SIZE) {
        dgx_dbg_puts("dgx: plog: NVMe BAR offset out of window\n");
        return -1;
    }
    if (map_pages_size(_kernel_info.kernel_vm, DGX_NVME_VA_BASE, bar_page,
                DGX_NVME_WIN_SIZE, AP_RW_D, PTE_ATTR_DEV) != 0) {
        dgx_dbg_puts("dgx: plog: NVMe BAR map failed\n");
        return -1;
    }
    arch_sync_kmalloc(DGX_NVME_VA_BASE, DGX_NVME_WIN_SIZE / PAGE_SIZE, 1);
    flush_tlb();
    nv_regs = (volatile uint8_t*)DGX_NVME_VA_BASE + bar_off;
    nv_w32(NVME_REG_INTMS, 0xFFFFFFFFu);   /* mask all controller interrupts */

    uint32_t cap_lo = nv_r32(NVME_REG_CAP);
    uint32_t cap_hi = nv_r32(NVME_REG_CAP + 4);
    uint32_t mqes = cap_lo & 0xFFFFu;
    uint32_t mpsmin = (cap_hi >> 16) & 0xFu;
    if (mqes == 0 || mpsmin != 0) {
        dgx_dbg_puts("dgx: plog: unsupported NVMe CAP\n");
        return -1;
    }
    nv_stride = 4u << (cap_hi & 0xFu);

    ctrl_phys = dma_alloc(-1, CTRL_BYTES);
    data_phys = dma_alloc(-1, DATA_BYTES);
    if (ctrl_phys == 0 || data_phys == 0) {
        dgx_dbg_puts("dgx: plog: queue DMA allocation failed\n");
        return -1;
    }
    ctrl_va = (volatile uint8_t*)P2V(ctrl_phys);
    data_va = (volatile uint8_t*)P2V(data_phys);
    memset((void*)ctrl_va, 0, CTRL_BYTES);
    memset((void*)data_va, 0, DATA_BYTES);

    /* Reset and re-enable the controller with 4KB queue pages. */
    nv_w32(NVME_REG_CC, 0);
    uint64_t t0 = timer_read_sys_usec();
    while (nv_r32(NVME_REG_CSTS) & NVME_CSTS_RDY) {
        if (timer_read_sys_usec() - t0 > 2000000u) {
            dgx_dbg_puts("dgx: plog: NVMe disable timeout\n");
            return -1;
        }
    }
    if (nv_r32(NVME_REG_CSTS) & NVME_CSTS_CFS) {
        dgx_dbg_puts("dgx: plog: NVMe controller fatal status\n");
        return -1;
    }
    nv_w32(NVME_REG_AQA, ((ADMIN_Q - 1u) & 0xFFFu) |
            (((ADMIN_Q - 1u) & 0xFFFu) << 16));
    nv_w64(NVME_REG_ASQ, ctrl_phys + CTRL_ASQ);
    nv_w64(NVME_REG_ACQ, ctrl_phys + CTRL_ACQ);
    nv_w32(NVME_REG_CC, NVME_CC_EN | NVME_CC_IOSQES | NVME_CC_IOCQES);
    t0 = timer_read_sys_usec();
    while (!(nv_r32(NVME_REG_CSTS) & NVME_CSTS_RDY)) {
        if (timer_read_sys_usec() - t0 > 5000000u) {
            dgx_dbg_puts("dgx: plog: NVMe enable timeout\n");
            return -1;
        }
    }
    if (nv_r32(NVME_REG_CSTS) & NVME_CSTS_CFS) {
        dgx_dbg_puts("dgx: plog: NVMe enable fatal status\n");
        return -1;
    }

    /* Select the boot namespace (either from the loader's NVMe device path
     * or, when absent, only when the controller has exactly one active
     * namespace) and require 512-byte sectors. */
    uint32_t first_ns = 0, ns_count = 0;
    int ns_found = 0, ns_term = 0;
    int list_ok = nvme_active_ns_info(dgx_log_nsid, &first_ns,
            &ns_count, &ns_found, &ns_term) == 0;
    uint32_t chosen = 0;
    if (dgx_log_nsid != 0) {
        if (list_ok && !ns_found &&
                !(ns_count >= 1024 && !ns_term)) {
            dgx_dbg_puts("dgx: plog: boot namespace not active\n");
            return -1;
        }
        chosen = dgx_log_nsid;
    } else {
        if (!list_ok) {
            dgx_dbg_puts("dgx: plog: namespace list unavailable\n");
            return -1;
        }
        if (!ns_term || ns_count != 1 || first_ns == 0) {
            dgx_dbg_puts("dgx: plog: ambiguous NVMe namespaces\n");
            return -1;
        }
        chosen = first_ns;
    }
    nv_nsid = chosen;

    memset((void*)((uint8_t*)ctrl_va + CTRL_IDBUF), 0, 4096);
    nvme_sqe_t c;
    memset(&c, 0, sizeof(c));
    c.opcode = NVME_ADM_IDENTIFY;
    c.cid = nv_cid++;
    c.nsid = nv_nsid;
    c.prp1 = ctrl_phys + CTRL_IDBUF;
    if (nv_admin_submit(&c) != 0) {
        dgx_dbg_puts("dgx: plog: NVMe identify failed\n");
        return -1;
    }
    dma_barrier();
    const volatile uint8_t* id = ctrl_va + CTRL_IDBUF;
    nv_nsze = 0;
    for (uint32_t i = 0; i < 8; i++)
        nv_nsze |= (uint64_t)id[i] << (8u * i);
    uint8_t flbas = id[26];
    uint8_t lbaf = (uint8_t)((flbas & 0xFu) | ((flbas & 0x60u) >> 1));
    uint8_t ds = (uint8_t)(id[128u + lbaf * 4u + 2u] & 0xFFu);
    if (nv_nsze == 0 || ds != 9) {
        dgx_dbg_puts("dgx: plog: NVMe needs a 512-byte namespace\n");
        return -1;
    }

    memset(&c, 0, sizeof(c));
    c.opcode = NVME_ADM_CREATE_IO_CQ;
    c.cid = nv_cid++;
    c.prp1 = ctrl_phys + CTRL_IOCQ;
    c.cdw10 = 1u | ((IO_Q - 1u) << 16);
    c.cdw11 = 1u;
    if (nv_admin_submit(&c) != 0) {
        dgx_dbg_puts("dgx: plog: NVMe create CQ failed\n");
        return -1;
    }
    memset(&c, 0, sizeof(c));
    c.opcode = NVME_ADM_CREATE_IO_SQ;
    c.cid = nv_cid++;
    c.prp1 = ctrl_phys + CTRL_IOSQ;
    c.cdw10 = 1u | ((IO_Q - 1u) << 16);
    c.cdw11 = 1u | (1u << 16);
    if (nv_admin_submit(&c) != 0) {
        dgx_dbg_puts("dgx: plog: NVMe create SQ failed\n");
        return -1;
    }

    nv_state = 1;
    dgx_dbg_puts("dgx: plog: NVMe ready\n");
    return 0;
}

static int log_stream_write(uint64_t off, const void* buf, uint32_t len) {
    if (nv_state != 1 || dgx_log_cluster_count == 0)
        return -1;
    if (len > dgx_log_file_size || off > dgx_log_file_size - len)
        return -1;
    uint32_t cluster_bytes = dgx_log_cluster_sectors * 512u;
    const uint8_t* p = (const uint8_t*)buf;
    while (len > 0) {
        uint32_t ci = (uint32_t)(off / cluster_bytes);
        uint32_t in = (uint32_t)(off % cluster_bytes);
        if (ci >= dgx_log_cluster_count || (in & 511u) != 0)
            return -1;
        uint32_t chunk = len;
        uint32_t avail = cluster_bytes - in;
        if (chunk > avail)
            chunk = avail;
        if (chunk > 8192u)
            chunk = 8192u;
        uint32_t sectors = (chunk + 511u) / 512u;
        uint64_t lba = (uint64_t)dgx_log_cluster_lba[ci] + in / 512u;
        if (sectors == 0 || sectors > 16u)
            return -1;
        memcpy((void*)data_va, p, chunk);
        if (sectors * 512u > chunk)
            memset((void*)((uint8_t*)data_va + chunk), 0, sectors * 512u - chunk);
        dma_barrier();
        if (nvme_io_rw_bounce(lba, sectors, 1) != 0)
            return -1;
        p += chunk;
        off += chunk;
        len -= chunk;
    }
    return 0;
}

static int log_stream_read(uint64_t off, void* buf, uint32_t len) {
    if (nv_state != 1 || dgx_log_cluster_count == 0)
        return -1;
    if (len > dgx_log_file_size || off > dgx_log_file_size - len)
        return -1;
    uint32_t cluster_bytes = dgx_log_cluster_sectors * 512u;
    uint8_t* p = (uint8_t*)buf;
    while (len > 0) {
        uint32_t ci = (uint32_t)(off / cluster_bytes);
        uint32_t in = (uint32_t)(off % cluster_bytes);
        if (ci >= dgx_log_cluster_count || (in & 511u) != 0)
            return -1;
        uint32_t chunk = len;
        uint32_t avail = cluster_bytes - in;
        if (chunk > avail)
            chunk = avail;
        if (chunk > 8192u)
            chunk = 8192u;
        uint32_t sectors = (chunk + 511u) / 512u;
        uint64_t lba = (uint64_t)dgx_log_cluster_lba[ci] + in / 512u;
        if (sectors == 0 || sectors > 16u)
            return -1;
        if (nvme_io_rw_bounce(lba, sectors, 0) != 0)
            return -1;
        dma_barrier();
        memcpy(p, (const void*)data_va, chunk);
        p += chunk;
        off += chunk;
        len -= chunk;
    }
    return 0;
}

static int log_write_file_header(void) {
    dgx_log_file_hdr_t h;
    memset(&h, 0, sizeof(h));
    memcpy(h.magic, DGX_LOG_FILE_MAGIC, 8);
    h.version = DGX_LOG_FORMAT_VERSION;
    h.header_bytes = DGX_LOG_HEADER_BYTES;
    h.boot_count = log_boot_count;
    h.active_slot = log_active_slot;
    h.slot_bytes = DGX_LOG_SLOT_BYTES;
    h.slot_count = log_slot_count;
    h.seq = log_seq;
    h.len = log_len;
    h.wdt_status = dgx_wdt_status();
    return log_stream_write(0, &h, sizeof(h));
}

static int log_write_slot_header(void) {
    dgx_log_slot_hdr_t sh;
    memset(&sh, 0, sizeof(sh));
    memcpy(sh.magic, DGX_LOG_SLOT_MAGIC, 8);
    sh.version = DGX_LOG_FORMAT_VERSION;
    sh.boot_count = log_boot_count;
    sh.seq = log_seq;
    sh.len = log_len;
    sh.wdt_status = dgx_wdt_status();
    uint64_t slot_off = (uint64_t)DGX_LOG_HEADER_BYTES +
            (uint64_t)log_active_slot * DGX_LOG_SLOT_BYTES;
    return log_stream_write(slot_off, &sh, sizeof(sh));
}

static int dgx_log_flush_locked(void) {
    if (nv_state != 1)
        return -1;
    nvme_sqe_t c;
    memset(&c, 0, sizeof(c));
    c.opcode = NVME_IO_FLUSH;
    c.cid = nv_cid++;
    c.nsid = nv_nsid;
    return nv_io_submit(&c) == 0 ? 0 : -1;
}

int dgx_log_flush(void) {
    uint32_t f = log_lock();
    int r = dgx_log_flush_locked();
    log_unlock(f);
    return r;
}

static int dgx_log_begin_locked(void) {
    if (log_begun)
        return (int)log_boot_count;
    if (nvme_init() != 0)
        return -1;

    uint32_t slots = (dgx_log_file_size - DGX_LOG_HEADER_BYTES) /
            DGX_LOG_SLOT_BYTES;
    if (slots == 0)
        return -1;

    dgx_log_file_hdr_t h;
    memset(&h, 0, sizeof(h));
    if (log_stream_read(0, &h, sizeof(h)) == 0 &&
            memcmp(h.magic, DGX_LOG_FILE_MAGIC, 8) == 0 &&
            h.version == DGX_LOG_FORMAT_VERSION &&
            h.header_bytes == DGX_LOG_HEADER_BYTES &&
            h.slot_bytes == DGX_LOG_SLOT_BYTES &&
            h.slot_count > 0) {
        log_boot_count = h.boot_count;
    }
    if (log_boot_count == 0xFFFFFFFFu)
        log_boot_count = 0;
    log_boot_count++;
    log_slot_count = slots;
    log_active_slot = (log_boot_count - 1u) % log_slot_count;
    log_seq = 0;
    log_len = 0;
    log_begun = 1;

    if (log_write_slot_header() != 0 || log_write_file_header() != 0) {
        log_begun = 0;
        dgx_dbg_puts("dgx: plog: header write failed\n");
        return -1;
    }
    dgx_log_flush_locked();
    dgx_dbg_puts("dgx: plog boot=");
    dgx_dbg_dec(log_boot_count);
    dgx_dbg_puts(" slot=");
    dgx_dbg_dec(log_active_slot);
    dgx_dbg_puts("/");
    dgx_dbg_dec(log_slot_count);
    dgx_dbg_puts("\n");
    return (int)log_boot_count;
}

int dgx_log_begin(void) {
    if (log_begun)
        return (int)log_boot_count;
    uint32_t f = log_lock();
    int r = dgx_log_begin_locked();
    log_unlock(f);
    return r;
}

#define DGX_DIAG_MAGIC 0x31474f4c47414944ULL /* "DIAGLOG1" */
#define DGX_DIAG_LOG_OFF 64u
#define DGX_DIAG_SLOT (128u * 1024u)

static uint32_t diag_csum(const uint8_t* p, uint32_t n) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

void dgx_diag_dump(uint32_t stage) {
    if (dgx_diag_phys == 0 || dgx_diag_size < 2u * DGX_DIAG_SLOT)
        return;
    if (get_core_id() != 0)
        return;
    static volatile int dumping = 0;
    if (dumping)
        return;
    dumping = 1;
    uint8_t* p = (uint8_t*)P2V(dgx_diag_phys);
    uint32_t n = kout_log_read((char*)(p + DGX_DIAG_LOG_OFF), 65536u);
    uint64_t magic = DGX_DIAG_MAGIC;
    uint32_t cs = diag_csum(p + DGX_DIAG_LOG_OFF, n);
    for (uint32_t sl = 0; sl < 2; sl++) {
        uint8_t* q = p + (uint64_t)sl * DGX_DIAG_SLOT;
        if (sl)
            memcpy(q + DGX_DIAG_LOG_OFF, p + DGX_DIAG_LOG_OFF, n);
        memcpy(q + 8, &n, 4);
        memcpy(q + 12, &stage, 4);
        memcpy(q + 16, &cs, 4);
        memcpy(q, &magic, 8);
        dcache_flush_range(q, DGX_DIAG_LOG_OFF + n);
    }
    dumping = 0;
}

void dgx_log_early_dump(void) {
    uint32_t n = kout_log_read(log_dump_buf, (uint32_t)sizeof(log_dump_buf));
    if (n == 0)
        return;
    if (dgx_log_begin() < 0)
        return;
    (void)dgx_log_write(log_dump_buf, n);
}

static int dgx_log_write_locked(const void* data, uint32_t len) {
    if (!log_begun || nv_state != 1 || data == 0)
        return -1;
    if (len > DGX_LOG_SLOT_PAYLOAD)
        len = DGX_LOG_SLOT_PAYLOAD;
    uint64_t slot_off = (uint64_t)DGX_LOG_HEADER_BYTES +
            (uint64_t)log_active_slot * DGX_LOG_SLOT_BYTES;
    if (log_stream_write(slot_off + DGX_LOG_SLOT_HDR_BYTES, data, len) != 0)
        return -1;
    log_len = len;
    log_seq++;
    if (log_write_slot_header() != 0 || log_write_file_header() != 0)
        return -1;
    return dgx_log_flush_locked();
}

static int dgx_nvme_ensure_locked(void) {
    if (nv_state == 1)
        return 0;
    return nvme_init();
}

int dgx_nvme_block_info(uint64_t* sectors, uint32_t* block_size) {
    uint32_t f = log_lock();
    int r = dgx_nvme_ensure_locked();
    if (r == 0) {
        if (sectors)
            *sectors = nv_nsze;
        if (block_size)
            *block_size = 512;
    }
    log_unlock(f);
    return r;
}

static int dgx_nvme_block_io(uint64_t lba, void* buf, uint32_t sectors,
        int write) {
    if (buf == 0)
        return -1;
    uint32_t f = log_lock();
    if (dgx_nvme_ensure_locked() != 0) {
        log_unlock(f);
        return -1;
    }
    if (sectors != 0 && (lba >= nv_nsze || sectors > nv_nsze - lba)) {
        log_unlock(f);
        return -1;
    }
    uint8_t* p = (uint8_t*)buf;
    uint32_t left = sectors;
    uint64_t cur = lba;
    int rc = 0;
    while (left > 0) {
        uint32_t chunk = left > DATA_MAX_SECTORS ? DATA_MAX_SECTORS : left;
        uint32_t bytes = chunk * 512u;
        if (!write) {
            if (nvme_io_rw_bounce_ex(cur, chunk, 0, 0) != 0) {
                rc = -1;
                break;
            }
            dma_barrier();
            memcpy(p, (const void*)data_va, bytes);
        } else {
            memcpy((void*)data_va, p, bytes);
            dma_barrier();
            if (nvme_io_rw_bounce_ex(cur, chunk, 1, 0) != 0) {
                rc = -1;
                break;
            }
        }
        p += bytes;
        cur += chunk;
        left -= chunk;
    }
    log_unlock(f);
    return rc;
}

int dgx_nvme_block_read(uint64_t lba, void* buf, uint32_t sectors) {
    return dgx_nvme_block_io(lba, buf, sectors, 0);
}

int dgx_nvme_block_write(uint64_t lba, const void* buf, uint32_t sectors) {
    return dgx_nvme_block_io(lba, (void*)buf, sectors, 1);
}

int dgx_log_write(const void* data, uint32_t len) {
    uint32_t f = log_lock();
    int r = dgx_log_write_locked(data, len);
    log_unlock(f);
    return r;
}

static uint64_t nv_smart_le64(const volatile uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--)
        v = (v << 8) | (uint64_t)p[i];
    return v;
}

static void nv_copy_trim(char* dst, const volatile uint8_t* src, int len) {
    int n = len;
    while (n > 0 && (src[n - 1] == ' ' || src[n - 1] == 0))
        n--;
    int i;
    for (i = 0; i < n; i++)
        dst[i] = (char)src[i];
    dst[i] = 0;
}

int dgx_nvme_smart(dgx_nvme_smart_t* out) {
    nvme_sqe_t c;
    uint32_t f;
    if (out == 0)
        return -1;
    memset(out, 0, sizeof(*out));
    f = log_lock();
    if (dgx_nvme_ensure_locked() != 0) {
        log_unlock(f);
        return -1;
    }
    /* Identify Controller (CNS=1) for model/serial */
    memset((void*)((uint8_t*)ctrl_va + CTRL_IDBUF), 0, 4096);
    memset(&c, 0, sizeof(c));
    c.opcode = NVME_ADM_IDENTIFY;
    c.cid = nv_cid++;
    c.nsid = 0;
    c.prp1 = ctrl_phys + CTRL_IDBUF;
    c.cdw10 = 1u;
    if (nv_admin_submit(&c) != 0) {
        log_unlock(f);
        return -1;
    }
    dma_barrier();
    {
        const volatile uint8_t* id = ctrl_va + CTRL_IDBUF;
        nv_copy_trim(out->serial, id + 4, 20);
        nv_copy_trim(out->model, id + 24, 40);
    }
    /* SMART / Health Information log page (LID=0x02, 512 bytes) */
    memset((void*)data_va, 0, 512);
    memset(&c, 0, sizeof(c));
    c.opcode = NVME_ADM_GET_LOG_PAGE;
    c.cid = nv_cid++;
    c.nsid = nv_nsid;
    c.prp1 = data_phys;
    c.cdw10 = 0x02u | (0x7fu << 16);
    c.cdw11 = 0;
    if (nv_admin_submit(&c) != 0) {
        log_unlock(f);
        return -1;
    }
    dma_barrier();
    {
        const volatile uint8_t* s = data_va;
        out->crit_warn = s[0];
        out->temp_k = (int32_t)(s[1] | ((uint32_t)s[2] << 8));
        out->avail_spare = s[3];
        out->spare_thresh = s[4];
        out->pct_used = s[5];
        out->data_units_read = nv_smart_le64(s + 32);
        out->data_units_written = nv_smart_le64(s + 48);
        out->power_cycles = nv_smart_le64(s + 112);
        out->power_on_hours = nv_smart_le64(s + 128);
        out->unsafe_shutdowns = nv_smart_le64(s + 144);
        out->media_errors = nv_smart_le64(s + 160);
        out->error_log_entries = nv_smart_le64(s + 176);
        out->present = 1;
    }
    log_unlock(f);
    return 0;
}
