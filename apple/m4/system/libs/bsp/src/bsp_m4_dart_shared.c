#include <bsp/bsp_m4_dart_shared.h>
#include <bsp/bsp_dart.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>
#include <ewoksys/shm.h>
#include <sys/shm.h>
#include <sys/ipc.h>
#include <string.h>

#define M4_DART_SHM_KEY     0x4d344454u
#define M4_DART_SHM_SIZE    (512u * 1024u)
#define M4_DART_PAGE        0x4000u
#define M4_DART_HDR_PAGE    0u
#define M4_DART_TOP_PAGE    1u
#define M4_DART_TABLE_START 2u
#define M4_DART_MAX_PAGES   (M4_DART_SHM_SIZE / M4_DART_PAGE)
#define M4_DART_MAX_TABLES  (M4_DART_MAX_PAGES - M4_DART_TABLE_START)
#define M4_DART_LOW_BASE    0x10000000ULL
#define M4_DART_HIGH_BASE   0x20000000000ULL

#define DART_PARAMS1        0x00u
#define DART_PARAMS3        0x08u
#define DART_PARAMS4        0x0cu
#define DART_TLB_CMD        0x80u
#define DART_TLB_BUSY       (1u << 31)
#define DART_TLB_OP_FLUSH_SID 1u
#define DART_ERROR          0x100u
#define DART_ERROR_MASK     0x104u
#define DART_PROTECT        0x200u
#define DART_ENABLE_STREAMS 0xc00u
#define DART_TCR            0x1000u
#define DART_TTBR           0x1400u
#define DART_TCR_VALUE      0x9u

#define M4_DART_MAGIC       0x4d345054u

typedef struct {
    volatile uint32_t lock;
    uint32_t magic;
    uint32_t version;
    uint32_t sid;
    uint32_t num_streams;
    uint32_t next_page;
    uint32_t table_count;
    uint64_t top_phys;
    uint64_t low_next;
    uint64_t high_next;
    uint64_t shm_phys;
} m4_dart_shared_hdr_t;

static volatile uint32_t* _regs;
static uint8_t* _shm;
static uint64_t _shm_phys;
static m4_dart_shared_hdr_t* _hdr;
static uint32_t _num_streams;
static int _inited;

static uint32_t rd(uint32_t off) {
    return _regs[off >> 2];
}
static void wr(uint32_t off, uint32_t v) {
    _regs[off >> 2] = v;
    __asm__ volatile("dsb sy" ::: "memory");
}
/* The shared page tables live in SHM_NOCACHE memory; AArch64 exclusives
 * (ldaxr/stxr) fault there (observed data abort in wland). Drivers attach and
 * map their buffers sequentially during init, so a plain volatile flag with
 * barriers is sufficient here. */
static void lock_hdr(void) {
    for (;;) {
        __asm__ volatile("dsb sy" ::: "memory");
        if (_hdr->lock == 0u) {
            _hdr->lock = 1u;
            __asm__ volatile("dsb sy" ::: "memory");
            if (_hdr->lock == 1u)
                return;
        }
        __asm__ volatile("yield");
    }
}
static void unlock_hdr(void) {
    __asm__ volatile("dsb sy" ::: "memory");
    _hdr->lock = 0u;
    __asm__ volatile("dsb sy" ::: "memory");
}
static int tlb_flush(uint32_t sid) {
    wr(DART_TLB_CMD, (DART_TLB_OP_FLUSH_SID << 8) | (sid & 0xffu));
    for (uint32_t i = 0; i < 100000; i++) {
        if ((rd(DART_TLB_CMD) & DART_TLB_BUSY) == 0)
            return 0;
    }
    return -1;
}
static void flush_all(void) {
    for (uint32_t s = 0; s < _num_streams; s++)
        (void)tlb_flush(s);
}
static uint64_t* table_va(uint64_t phys) {
    if (phys < _shm_phys || phys >= _shm_phys + M4_DART_SHM_SIZE ||
            ((phys - _shm_phys) & (M4_DART_PAGE - 1u)))
        return 0;
    return (uint64_t*)(uintptr_t)(_shm + (phys - _shm_phys));
}
static uint64_t* alloc_table(void) {
    if (_hdr->next_page >= M4_DART_MAX_PAGES ||
            _hdr->table_count >= M4_DART_MAX_TABLES)
        return 0;
    uint32_t pg = _hdr->next_page++;
    uint64_t* t = (uint64_t*)(uintptr_t)(_shm + (uint64_t)pg * M4_DART_PAGE);
    memset(t, 0, M4_DART_PAGE);
    return t;
}
static uint64_t* get_child(uint64_t* table, uint32_t idx) {
    uint64_t pte = table[idx];
    if ((pte & BSP_DART_PTE_VALID) != 0) {
        uint64_t phys = ((pte & BSP_DART_PTE_ADDR_MASK) >> 10) << 14;
        return table_va(phys);
    }
    uint64_t* child = alloc_table();
    if (!child)
        return 0;
    uint64_t phys = _shm_phys +
            (uint64_t)((uint8_t*)(uintptr_t)child - _shm);
    table[idx] = bsp_dart_pte_table(phys);
    _hdr->table_count++;
    return child;
}
static void program_streams(uint64_t top_phys, int reset) {
    if (reset) {
        for (uint32_t s = 0; s < _num_streams; s++) {
            wr(DART_TCR + s * 4u, 0);
            wr(DART_TTBR + s * 4u, 0);
        }
        uint32_t words = (_num_streams + 31u) >> 5;
        for (uint32_t i = 0; i < words; i++)
            wr(DART_ENABLE_STREAMS + i * 4u, 0xffffffffu);
        wr(DART_ERROR, rd(DART_ERROR));
        wr(DART_ERROR_MASK, 0);
        flush_all();
    }
    uint32_t ttbr = (uint32_t)((top_phys >> 12) | BSP_DART_PTE_VALID);
    for (uint32_t s = 0; s < _num_streams; s++) {
        wr(DART_TTBR + s * 4u, ttbr);
        wr(DART_TCR + s * 4u, DART_TCR_VALUE);
    }
    flush_all();
}

int bsp_m4_dart_shared_init(uint64_t reg_va, uint64_t reg_phys, uint32_t sid) {
    if (_inited)
        return 0;
    if (syscall3(SYS_MEM_MAP, (ewokos_addr_t)reg_va,
            (ewokos_addr_t)reg_phys, (ewokos_addr_t)0x4000u) !=
            (ewokos_addr_t)reg_va) {
        slog("m4dart: map regs failed\n");
        return -1;
    }
    _regs = (volatile uint32_t*)(uintptr_t)reg_va;
    uint32_t p1 = rd(DART_PARAMS1);
    uint32_t p3 = rd(DART_PARAMS3);
    uint32_t p4 = rd(DART_PARAMS4);
    uint32_t pagesize = 1u << ((p1 >> 24) & 0xfu);
    uint32_t ias = (p3 >> 16) & 0x3fu;
    _num_streams = p4 & 0x1ffu;
    if (pagesize != M4_DART_PAGE || ias != BSP_DART_IAS_BITS ||
            _num_streams == 0 || _num_streams > 256 || sid >= _num_streams) {
        slog("m4dart: bad params pagesize=%u ias=%u streams=%u sid=%u\n",
                pagesize, ias, _num_streams, sid);
        return -1;
    }
    if ((rd(DART_PROTECT) & 1u) != 0) {
        slog("m4dart: DART locked\n");
        return -1;
    }

    int id = shmget((key_t)M4_DART_SHM_KEY, M4_DART_SHM_SIZE,
            0666 | IPC_CREAT | SHM_NOCACHE);
    if (id <= 0) {
        slog("m4dart: shmget failed id=%d\n", id);
        return -1;
    }
    _shm = (uint8_t*)shmat(id, 0, 0);
    if (_shm == 0 || _shm == (void*)-1) {
        slog("m4dart: shmat failed\n");
        return -1;
    }
    _shm_phys = shm_phy_addr(id, (ewokos_addr_t)(uintptr_t)_shm);
    if (_shm_phys == 0 || (_shm_phys & (M4_DART_PAGE - 1u)) != 0) {
        slog("m4dart: bad shm phys 0x%lx\n", (unsigned long)_shm_phys);
        return -1;
    }
    _hdr = (m4_dart_shared_hdr_t*)(void*)_shm;
    lock_hdr();
    if (_hdr->magic != M4_DART_MAGIC) {
        memset(_hdr, 0, sizeof(*_hdr));
        _hdr->magic = M4_DART_MAGIC;
        _hdr->version = 1;
        _hdr->sid = sid;
        _hdr->num_streams = _num_streams;
        _hdr->shm_phys = _shm_phys;
        _hdr->next_page = M4_DART_TABLE_START;
        _hdr->table_count = 1;
        _hdr->low_next = M4_DART_LOW_BASE;
        _hdr->high_next = M4_DART_HIGH_BASE;
        uint64_t* top = (uint64_t*)(uintptr_t)(_shm +
                (uint64_t)M4_DART_TOP_PAGE * M4_DART_PAGE);
        memset(top, 0, M4_DART_PAGE);
        _hdr->top_phys = _shm_phys +
                (uint64_t)M4_DART_TOP_PAGE * M4_DART_PAGE;
        program_streams(_hdr->top_phys, 1);
        slog("m4dart: shared init top=0x%lx streams=%u\n",
                (unsigned long)_hdr->top_phys, _num_streams);
    } else {
        if (_hdr->shm_phys != _shm_phys || _hdr->num_streams != _num_streams) {
            unlock_hdr();
            slog("m4dart: shared state mismatch\n");
            return -1;
        }
        program_streams(_hdr->top_phys, 0);
        slog("m4dart: shared attach top=0x%lx streams=%u\n",
                (unsigned long)_hdr->top_phys, _num_streams);
    }
    unlock_hdr();
    _inited = 1;
    return 0;
}

int bsp_m4_dart_shared_alloc_iova(uint32_t size, bool low, uint64_t* iova) {
    if (!_inited || !_hdr || !iova)
        return -1;
    uint32_t sz = (size + M4_DART_PAGE - 1u) & ~(M4_DART_PAGE - 1u);
    if (sz == 0)
        sz = M4_DART_PAGE;
    lock_hdr();
    uint64_t base = low ? _hdr->low_next : _hdr->high_next;
    if (base + sz > (low ? 0xfffffe00ULL : (1ULL << BSP_DART_IAS_BITS))) {
        unlock_hdr();
        return -1;
    }
    if (low)
        _hdr->low_next = base + sz;
    else
        _hdr->high_next = base + sz;
    unlock_hdr();
    *iova = base;
    return 0;
}

int bsp_m4_dart_shared_map(uint64_t iova, uint64_t paddr, uint32_t size) {
    if (!_inited || !_hdr)
        return -1;
    if ((iova & (M4_DART_PAGE - 1u)) || (paddr & (M4_DART_PAGE - 1u)) ||
            (size & (M4_DART_PAGE - 1u)) || size == 0)
        return -1;
    if (iova + size < iova || iova + size > (1ULL << BSP_DART_IAS_BITS))
        return -1;
    if (paddr + size < paddr || paddr + size > (1ULL << BSP_DART_IAS_BITS))
        return -1;
    uint64_t* top = table_va(_hdr->top_phys);
    if (!top)
        return -1;
    lock_hdr();
    while (size > 0) {
        uint32_t top_idx = (uint32_t)((iova >> 36) & 0x7ffu);
        uint32_t mid_idx = (uint32_t)((iova >> 25) & 0x7ffu);
        uint32_t leaf_idx = (uint32_t)((iova >> 14) & 0x7ffu);
        uint64_t* mid = get_child(top, top_idx);
        if (!mid) {
            unlock_hdr();
            return -1;
        }
        uint64_t* leaf = get_child(mid, mid_idx);
        if (!leaf) {
            unlock_hdr();
            return -1;
        }
        if (leaf[leaf_idx] & BSP_DART_PTE_VALID) {
            unlock_hdr();
            slog("m4dart: iova 0x%lx already mapped\n", (unsigned long)iova);
            return -1;
        }
        leaf[leaf_idx] = bsp_dart_pte_leaf(paddr, BSP_DART_PTE_NO_CACHE);
        iova += M4_DART_PAGE;
        paddr += M4_DART_PAGE;
        size -= M4_DART_PAGE;
    }
    unlock_hdr();
    __asm__ volatile("dsb sy" ::: "memory");
    flush_all();
    return 0;
}
