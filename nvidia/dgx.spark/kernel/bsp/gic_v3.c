#include <stdint.h>
#include <stddef.h>
#include <mm/mmu.h>
#include <kernel/hw_info.h>
#include <kernel/core.h>
#include "hw_arch.h"

/*
 * GICv3 driver for the DGX Spark (GB10).
 *
 * Unlike the Tegra port, the GICD base and the redistributor regions are not
 * compiled in: they are parsed from the ACPI MADT (APIC table) and mapped by
 * arch_vm().  Redistributor frames are matched to logical cores by affinity
 * (GICR_TYPER), and the logical core table itself is built from the MADT
 * GICC MPIDR entries (the UEFI loader also publishes it in bootinfo), with a
 * GICR_TYPER scan as the final fallback.
 *
 * SPIs are routed to the boot core's affinity; the kernel uses ICC_IAR1/EOIR1
 * (Group 1 non-secure) via the system-register interface.
 */

#define GICD_CTLR          0x0000
#define GICD_TYPER         0x0004
#define GICD_IGROUPR       0x0080
#define GICD_ISENABLER     0x0100
#define GICD_ICENABLER     0x0180
#define GICD_ICPENDR       0x0280
#define GICD_IPRIORITYR    0x0400
#define GICD_IROUTER       0x6000
#define GICD_IGRPMODR      0x0D00

#define GICR_CTLR          0x0000
#define GICR_TYPER         0x0008
#define GICR_WAKER         0x0014
#define GICR_SGI_BASE      0x10000
#define GICR_IGROUPR0      0x0080
#define GICR_ISENABLER0    0x0100
#define GICR_ICENABLER0    0x0180
#define GICR_ICPENDR0      0x0280
#define GICR_IPRIORITYR0   0x0400
#define GICR_IGRPMODR0     0x0D00

#define GICD_CTLR_ENABLE_G0     (1u << 0)
#define GICD_CTLR_ENABLE_G1NS   (1u << 1)
#define GICD_CTLR_ARE_NS        (1u << 4)
#define GICD_CTLR_DS            (1u << 6)
#define GICD_CTLR_RWP           (1u << 31)

#define GICR_WAKER_PROCESSOR_SLEEP (1u << 1)
#define GICR_WAKER_CHILDREN_ASLEEP (1u << 2)

#define GIC_INT_MAX        1020
#define GIC_SPURIOUS       1023
#define GIC_PRIO           0xA0
#define GICR_FRAME_STRIDE  0x20000ULL

static volatile uint8_t* _gicd;
static volatile uint8_t* _gicr_win[DGX_GICR_MAX_REGIONS];
static uint32_t _gicr_win_size[DGX_GICR_MAX_REGIONS];

static inline uint32_t rd32(volatile void* base, uint32_t off) {
    return *(volatile uint32_t*)((volatile uint8_t*)base + off);
}
static inline void wr32(volatile void* base, uint32_t off, uint32_t v) {
    *(volatile uint32_t*)((volatile uint8_t*)base + off) = v;
}
static inline void wr64(volatile void* base, uint32_t off, uint64_t v) {
    *(volatile uint64_t*)((volatile uint8_t*)base + off) = v;
}
static inline uint8_t rd8(volatile void* base, uint32_t off) {
    return *(volatile uint8_t*)((volatile uint8_t*)base + off);
}
static inline void wr8(volatile void* base, uint32_t off, uint8_t v) {
    *(volatile uint8_t*)((volatile uint8_t*)base + off) = v;
}

static inline uint64_t icc_read_sre(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, S3_0_C12_C12_5" : "=r"(v)); /* ICC_SRE_EL1 */
    return v;
}
static inline void icc_write_sre(uint64_t v) {
    __asm__ volatile("msr S3_0_C12_C12_5, %0" :: "r"(v));
}
static inline void icc_write_pmr(uint64_t v) {
    __asm__ volatile("msr S3_0_C4_C6_0, %0" :: "r"(v)); /* ICC_PMR_EL1 */
}
static inline void icc_write_ctlr(uint64_t v) {
    __asm__ volatile("msr S3_0_C12_C12_4, %0" :: "r"(v)); /* ICC_CTLR_EL1 */
}
static inline void icc_write_igrpen1(uint64_t v) {
    __asm__ volatile("msr S3_0_C12_C12_7, %0" :: "r"(v)); /* ICC_IGRPEN1_EL1 */
}
static inline uint64_t icc_read_iar1(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, S3_0_C12_C12_0" : "=r"(v)); /* ICC_IAR1_EL1 */
    return v;
}
static inline void icc_write_eoir1(uint64_t v) {
    __asm__ volatile("msr S3_0_C12_C12_1, %0" :: "r"(v));
}
static inline void icc_write_sgi1r(uint64_t v) {
    __asm__ volatile("msr S3_0_C12_C11_5, %0" :: "r"(v)); /* ICC_SGI1R_EL1 */
}
static inline void isb(void) {
    __asm__ volatile("isb");
}

static volatile uint8_t* _gicr[CPU_MAX_CORES];
static uint64_t _gicr_stride = GICR_FRAME_STRIDE;
static uint64_t _spi_route_aff;
static uint32_t _boot_core;

static uint64_t _core_mpidr[DGX_MAX_CORES];
static uint32_t _core_count;
static int _cores_loaded;

_Static_assert(__builtin_offsetof(dgx_bootinfo_t, magic) ==
        DGX_BOOTINFO_OFF_MAGIC, "early_vectors.S magic offset");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, version) ==
        DGX_BOOTINFO_OFF_VERSION, "early_vectors.S version offset");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, core_count) ==
        DGX_BOOTINFO_OFF_CORE_COUNT, "early_vectors.S core_count offset");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, core_mpidr) ==
        DGX_BOOTINFO_OFF_CORE_MPIDR, "early_vectors.S core_mpidr offset");

static int mpidr_shape_ok(uint64_t v) {
    /* Aff0/Aff1/Aff2 (bits 23:0); Aff3 is 0 on GB10. */
    return (v & ~0xFFFFFFULL) == 0;
}

static void gic_map_ptrs(void) {
    _gicd = 0;
    for (uint32_t i = 0; i < DGX_GICR_MAX_REGIONS; i++) {
        _gicr_win[i] = 0;
        _gicr_win_size[i] = 0;
    }
    if (dgx_gicd_phy != 0)
        _gicd = (volatile uint8_t*)(MMIO_BASE + DGX_GICD_WIN_OFF +
                (dgx_gicd_phy & (PAGE_SIZE - 1)));
    for (uint32_t i = 0; i < dgx_gicr_region_count && i < DGX_GICR_MAX_REGIONS; i++) {
        struct dgx_gicr_region* r = &dgx_gicr_regions[i];
        _gicr_win[i] = (volatile uint8_t*)(MMIO_BASE + DGX_GICR_WIN_OFF +
                (uint64_t)i * DGX_GICR_SLOT_SIZE +
                (r->base & (PAGE_SIZE - 1)));
        _gicr_win_size[i] = r->size;
        if (_gicr_win_size[i] > DGX_GICR_SLOT_SIZE - (uint32_t)(r->base & (PAGE_SIZE - 1)))
            _gicr_win_size[i] = DGX_GICR_SLOT_SIZE - (uint32_t)(r->base & (PAGE_SIZE - 1));
    }
}

/* Collect redistributor affinities straight from GICR_TYPER (last-resort
 * core discovery when ACPI/bootinfo offered no MPIDR table). */
static uint32_t scan_gicr_affinities(uint64_t* out, uint32_t cap, uint64_t self) {
    uint32_t count = 0;
    if (count < cap)
        out[count++] = self;
    for (uint32_t r = 0; r < dgx_gicr_region_count && r < DGX_GICR_MAX_REGIONS; r++) {
        volatile uint8_t* base = _gicr_win[r];
        if (!base || _gicr_win_size[r] == 0)
            continue;
        uint32_t frames = (uint32_t)(_gicr_win_size[r] / GICR_FRAME_STRIDE);
        for (uint32_t f = 0; f < frames && count < cap; f++) {
            volatile uint8_t* rd = base + (uint64_t)f * GICR_FRAME_STRIDE;
            uint32_t lo = rd32(rd, GICR_TYPER);
            uint32_t hi = rd32(rd, GICR_TYPER + 4);
            if (lo == 0xFFFFFFFFu && hi == 0xFFFFFFFFu)
                break;
            uint64_t aff = (uint64_t)(hi & 0xFFFFFFu);
            if (!mpidr_shape_ok(aff))
                continue;
            int dup = 0;
            for (uint32_t i = 0; i < count; i++)
                if (out[i] == aff) {
                    dup = 1;
                    break;
                }
            if (!dup)
                out[count++] = aff;
        }
    }
    return count;
}

void dgx_cores_init(void) {
    if (_cores_loaded)
        return;
    _cores_loaded = 1;

    gic_map_ptrs();

    uint64_t self;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(self));
    self &= 0xFFFFFFULL;

    int loaded = 0;
    (void)0;
    if (!loaded && dgx_madt_mpidr_count > 0) {
        uint32_t n = 0;
        _core_mpidr[n++] = self;
        for (uint32_t i = 0; i < dgx_madt_mpidr_count && n < DGX_MAX_CORES; i++) {
            uint64_t v = dgx_madt_mpidr[i] & 0xFFFFFFULL;
            if (!mpidr_shape_ok(v) || v == self)
                continue;
            int dup = 0;
            for (uint32_t j = 0; j < n; j++)
                if (_core_mpidr[j] == v) {
                    dup = 1;
                    break;
                }
            if (!dup)
                _core_mpidr[n++] = v;
        }
        if (n > 0) {
            _core_count = n;
            loaded = 1;
        }
    }

    if (!loaded) {
        _core_count = scan_gicr_affinities(_core_mpidr, DGX_MAX_CORES, self);
        if (_core_count == 0) {
            _core_mpidr[0] = self;
            _core_count = 1;
        }
    }

    /* Do not write back to the bootinfo page: by this point it may already
     * have been reused as kernel page-table memory.  Secondaries get their
     * logical id through the PSCI CPU_ON context_id instead. */
}

uint32_t dgx_core_count(void) {
    dgx_cores_init();
    return _core_count;
}

uint64_t dgx_core_mpidr(uint32_t core) {
    dgx_cores_init();
    if (core >= _core_count)
        return 0;
    return _core_mpidr[core];
}

uint32_t dgx_core_id(void) {
    dgx_cores_init();
    uint64_t mpidr;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    mpidr &= 0xFFFFFFULL;
    for (uint32_t i = 0; i < _core_count; i++) {
        if (_core_mpidr[i] == mpidr)
            return i;
    }
    return 0;
}

static void gicr_discover(void) {
    for (uint32_t i = 0; i < CPU_MAX_CORES; i++)
        _gicr[i] = 0;

    uint32_t cores = dgx_core_count();
    for (uint32_t r = 0; r < dgx_gicr_region_count && r < DGX_GICR_MAX_REGIONS; r++) {
        volatile uint8_t* base = _gicr_win[r];
        if (!base || _gicr_win_size[r] == 0)
            continue;
        uint32_t frames = (uint32_t)(_gicr_win_size[r] / GICR_FRAME_STRIDE);
        uint64_t stride = GICR_FRAME_STRIDE;
        volatile uint8_t* rd = base;
        for (uint32_t f = 0; f < frames; f++) {
            uint32_t lo = rd32(rd, GICR_TYPER);
            uint32_t hi = rd32(rd, GICR_TYPER + 4);
            if (lo == 0xFFFFFFFFu && hi == 0xFFFFFFFFu)
                break;
            uint64_t aff = (uint64_t)(hi & 0xFFFFFFULL);
            for (uint32_t i = 0; i < cores; i++) {
                if (dgx_core_mpidr(i) == aff) {
                    _gicr[i] = rd;
                    break;
                }
            }
            if (lo & (1u << 4)) { /* GICR_TYPER.LAST */
                _gicr_stride = stride;
                break;
            }
            /* GICv4 redistributor with VLPI frames occupies 256KB. */
            stride = (lo & (1u << 1)) ? 0x40000ULL : GICR_FRAME_STRIDE;
            if ((uint64_t)(rd - base) + stride > _gicr_win_size[r])
                break;
            rd += stride;
        }
    }
}

static volatile uint8_t* gicr_rd(uint32_t core) {
    if (core < dgx_core_count() && _gicr[core] != 0)
        return _gicr[core];
    if (_gicr_win[0] != 0)
        return _gicr_win[0] + (uint64_t)core * _gicr_stride;
    return 0;
}

static void gicd_wait_rwp(void) {
    if (!_gicd)
        return;
    for (volatile uint32_t i = 0; i < 1000000; i++) {
        if (!(rd32(_gicd, GICD_CTLR) & GICD_CTLR_RWP))
            return;
    }
}

static void redist_wake(uint32_t core) {
    volatile uint8_t* rd = gicr_rd(core);
    if (!rd)
        return;
    if (rd32(rd, GICR_TYPER) == 0xFFFFFFFFu ||
            rd32(rd, GICR_TYPER + 4) == 0xFFFFFFFFu)
        return;

    uint32_t waker = rd32(rd, GICR_WAKER);
    waker &= ~GICR_WAKER_PROCESSOR_SLEEP;
    wr32(rd, GICR_WAKER, waker);
    for (volatile uint32_t i = 0; i < 1000000; i++) {
        if (!(rd32(rd, GICR_WAKER) & GICR_WAKER_CHILDREN_ASLEEP))
            return;
    }
}

static void redist_set_prio(volatile uint8_t* rd, uint32_t irq) {
    wr8(rd, GICR_SGI_BASE + GICR_IPRIORITYR0 + irq, GIC_PRIO);
}

static void redist_irq_enable(uint32_t core, uint32_t irq) {
    if (irq >= 32)
        return;
    volatile uint8_t* rd = gicr_rd(core);
    if (!rd)
        return;
    volatile uint8_t* sgi = rd + GICR_SGI_BASE;

    wr32(sgi, GICR_IGROUPR0, rd32(sgi, GICR_IGROUPR0) | (1u << irq));
    wr32(sgi, GICR_IGRPMODR0, rd32(sgi, GICR_IGRPMODR0) & ~(1u << irq));
    redist_set_prio(rd, irq);
    wr32(sgi, GICR_ISENABLER0, 1u << irq);
}

static void redist_irq_disable(uint32_t core, uint32_t irq) {
    if (irq >= 32)
        return;
    volatile uint8_t* rd = gicr_rd(core);
    if (!rd)
        return;
    volatile uint8_t* sgi = rd + GICR_SGI_BASE;
    wr32(sgi, GICR_ICENABLER0, 1u << irq);
    wr32(sgi, GICR_ICPENDR0, 1u << irq);
}

static void spi_irq_enable(uint32_t irq) {
    if (!_gicd)
        return;
    uint32_t reg = irq / 32;
    uint32_t bit = irq % 32;

    wr32(_gicd, GICD_IGROUPR + reg * 4,
            rd32(_gicd, GICD_IGROUPR + reg * 4) | (1u << bit));
    wr8(_gicd, GICD_IPRIORITYR + irq, GIC_PRIO);
    wr64(_gicd, GICD_IROUTER + irq * 8, _spi_route_aff);
    wr32(_gicd, GICD_ISENABLER + reg * 4, 1u << bit);
}

static void spi_irq_disable(uint32_t irq) {
    if (!_gicd)
        return;
    uint32_t reg = irq / 32;
    uint32_t bit = irq % 32;
    wr32(_gicd, GICD_ICENABLER + reg * 4, 1u << bit);
    wr32(_gicd, GICD_ICPENDR + reg * 4, 1u << bit);
}

void dgx_gic_dump_state(void) {
    uint64_t sre = icc_read_sre();
    uint64_t pmr, grp1, ctlr, vbar, daif, cntvctl, tval;
    __asm__ volatile("mrs %0, S3_0_C4_C6_0" : "=r"(pmr));
    __asm__ volatile("mrs %0, S3_0_C12_C12_7" : "=r"(grp1));
    __asm__ volatile("mrs %0, S3_0_C12_C12_4" : "=r"(ctlr));
    __asm__ volatile("mrs %0, vbar_el1" : "=r"(vbar));
    __asm__ volatile("mrs %0, daif" : "=r"(daif));
    __asm__ volatile("mrs %0, cntv_ctl_el0" : "=r"(cntvctl));
    __asm__ volatile("mrs %0, cntv_tval_el0" : "=r"(tval));
    dgx_dbg_puts("dgx: dip sre="); dgx_dbg_hex(sre); dgx_dbg_puts("\n");
    dgx_dbg_puts("dgx: dip pmr="); dgx_dbg_hex(pmr); dgx_dbg_puts("\n");
    dgx_dbg_puts("dgx: dip grp1="); dgx_dbg_hex(grp1); dgx_dbg_puts("\n");
    dgx_dbg_puts("dgx: dip ctlr="); dgx_dbg_hex(ctlr); dgx_dbg_puts("\n");
    dgx_dbg_puts("dgx: dip vbar="); dgx_dbg_hex(vbar); dgx_dbg_puts("\n");
    dgx_dbg_puts("dgx: dip daif="); dgx_dbg_hex(daif); dgx_dbg_puts("\n");
    dgx_dbg_puts("dgx: dip cntvctl="); dgx_dbg_hex(cntvctl); dgx_dbg_puts("\n");
    dgx_dbg_puts("dgx: dip tval="); dgx_dbg_hex(tval); dgx_dbg_puts("\n");
    dgx_dbg_puts("dgx: dgp gicd="); dgx_dbg_hex((uint64_t)(uintptr_t)_gicd); dgx_dbg_puts("\n");
    dgx_dbg_puts("dgx: dgp gicd_typer="); dgx_dbg_hex(_gicd ? rd32(_gicd, GICD_TYPER) : 0); dgx_dbg_puts("\n");
    dgx_dbg_puts("dgx: dgp gicd_ctlr="); dgx_dbg_hex(_gicd ? rd32(_gicd, GICD_CTLR) : 0); dgx_dbg_puts("\n");
    dgx_dbg_puts("dgx: dgp gicr0="); dgx_dbg_hex((uint64_t)(uintptr_t)_gicr[0]); dgx_dbg_puts("\n");
    if (_gicr[0]) {
        dgx_dbg_puts("dgx: dgp waker="); dgx_dbg_hex(rd32(_gicr[0], GICR_WAKER)); dgx_dbg_puts("\n");
        dgx_dbg_puts("dgx: dgp isen0="); dgx_dbg_hex(rd32(_gicr[0] + GICR_SGI_BASE, GICR_ISENABLER0)); dgx_dbg_puts("\n");
        dgx_dbg_puts("dgx: dgp group0="); dgx_dbg_hex(rd32(_gicr[0] + GICR_SGI_BASE, GICR_IGROUPR0)); dgx_dbg_puts("\n");
        dgx_dbg_puts("dgx: dgp mod0="); dgx_dbg_hex(rd32(_gicr[0] + GICR_SGI_BASE, GICR_IGRPMODR0)); dgx_dbg_puts("\n");
        dgx_dbg_puts("dgx: dgp typ_lo="); dgx_dbg_hex(rd32(_gicr[0], GICR_TYPER)); dgx_dbg_puts("\n");
        dgx_dbg_puts("dgx: dgp typ_hi="); dgx_dbg_hex(rd32(_gicr[0], GICR_TYPER + 4)); dgx_dbg_puts("\n");
    }
}

void gic_v3_init(void) {
    dgx_cores_init();
    gic_map_ptrs();
    uint32_t cores = dgx_core_count();
    _boot_core = dgx_core_id();
    _spi_route_aff = dgx_core_mpidr(_boot_core) & 0xFFFFFFULL;
    gicr_discover();

    uint32_t matched = 0;
    for (uint32_t c = 0; c < cores; c++)
        if (_gicr[c] != 0)
            matched++;
    dgx_dbg_puts("dgx: gic boot-core=");
    dgx_dbg_dec(_boot_core);
    dgx_dbg_puts(" gicd=");
    dgx_dbg_hex((uint64_t)(uintptr_t)_gicd);
    dgx_dbg_puts(" gicr=");
    dgx_dbg_dec(matched);
    dgx_dbg_puts("/");
    dgx_dbg_dec(cores);
    dgx_dbg_puts(" spi-aff=");
    dgx_dbg_hex(_spi_route_aff);
    dgx_dbg_puts("\n");
    if (matched != cores)
        dgx_dbg_puts("dgx: WARNING gicr affinity match incomplete\n");
    if (!_gicd) {
        dgx_dbg_puts("dgx: FATAL no GICD base from ACPI MADT\n");
        return;
    }

    uint64_t sre = icc_read_sre();
    sre |= (1u << 0);  /* SRE */
    sre |= (1u << 2);  /* DIB */
    sre |= (1u << 3);  /* DFB */
    icc_write_sre(sre);
    isb();

    uint32_t ctlr = rd32(_gicd, GICD_CTLR);
    wr32(_gicd, GICD_CTLR, ctlr & ~(GICD_CTLR_ENABLE_G0 |
            GICD_CTLR_ENABLE_G1NS));
    gicd_wait_rwp();
    wr32(_gicd, GICD_CTLR, (ctlr & ~(GICD_CTLR_ENABLE_G0 |
            GICD_CTLR_ENABLE_G1NS)) | GICD_CTLR_ARE_NS);
    gicd_wait_rwp();

    uint32_t lines = ((rd32(_gicd, GICD_TYPER) & 0x1F) + 1) * 32;
    if (lines > GIC_INT_MAX)
        lines = GIC_INT_MAX;
    if (lines < 32)
        lines = 32;

    for (uint32_t i = 0; i < lines; i += 32) {
        wr32(_gicd, GICD_IGROUPR + (i / 32) * 4, 0xFFFFFFFFu);
        wr32(_gicd, GICD_IGRPMODR + (i / 32) * 4, 0);
    }
    for (uint32_t i = 32; i < lines; i++)
        wr8(_gicd, GICD_IPRIORITYR + i, GIC_PRIO);
    for (uint32_t i = 32; i < lines; i++)
        wr64(_gicd, GICD_IROUTER + i * 8, _spi_route_aff);

    wr32(_gicd, GICD_CTLR, rd32(_gicd, GICD_CTLR) | GICD_CTLR_ARE_NS |
            GICD_CTLR_ENABLE_G1NS);
    gicd_wait_rwp();

    for (uint32_t c = 0; c < cores; c++) {
        redist_wake(c);
        redist_irq_enable(c, DGX_GIC_IPI_IRQ);
        if (c == _boot_core)
            redist_irq_enable(c, dgx_timer_irq);
        else
            redist_irq_disable(c, dgx_timer_irq);
    }
}

void gic_v3_core_init(uint32_t core) {
    uint64_t sre = icc_read_sre();
    sre |= (1u << 0);
    icc_write_sre(sre);
    isb();

    icc_write_pmr(0xFF);
    icc_write_ctlr(0);
    icc_write_igrpen1(1);
    isb();

    redist_wake(core);
    redist_irq_enable(core, DGX_GIC_IPI_IRQ);
    if (core == _boot_core)
        redist_irq_enable(core, dgx_timer_irq);
    else
        redist_irq_disable(core, dgx_timer_irq);
}

void gic_v3_irq_enable(int core, int irq) {
    if (irq < 0 || irq > GIC_INT_MAX)
        return;
    if (irq < 32)
        redist_irq_enable((uint32_t)core, (uint32_t)irq);
    else
        spi_irq_enable((uint32_t)irq);
}

void gic_v3_irq_disable(int core, int irq) {
    if (irq < 0 || irq > GIC_INT_MAX)
        return;
    if (irq < 32)
        redist_irq_disable((uint32_t)core, (uint32_t)irq);
    else
        spi_irq_disable((uint32_t)irq);
}

uint32_t gic_v3_get_irq(void) {
    uint64_t iar = icc_read_iar1();
    uint32_t irq = (uint32_t)(iar & 0xFFFFFF);
    return (irq == GIC_SPURIOUS) ? 1023 : irq;
}

void gic_v3_eoi(uint32_t irq) {
    if (irq >= 1020)
        return;
    icc_write_eoir1(irq);
}

void gic_v3_send_sgi(int core, int irq) {
    if (core < 0 || (uint32_t)core >= dgx_core_count())
        return;
    uint64_t mpidr = dgx_core_mpidr((uint32_t)core);
    uint64_t aff0 = mpidr & 0xFF;
    uint64_t aff1 = (mpidr >> 8) & 0xFF;
    uint64_t aff2 = (mpidr >> 16) & 0xFF;
    uint64_t aff3 = (mpidr >> 32) & 0xFF;
    uint64_t rs = (aff0 >> 4) & 0xF;
    uint64_t val = (aff1 << 16) | (1ULL << (aff0 & 0xF)) |
            ((uint64_t)(irq & 0xF) << 24) | (aff2 << 32) |
            (rs << 44) | (aff3 << 48);
    __asm__ volatile("dsb ishst" ::: "memory");
    icc_write_sgi1r(val);
    isb();
}
