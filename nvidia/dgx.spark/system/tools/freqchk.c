#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/time.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>
#include <dgx_spark.h>

#define CPPC_VA   0x68F00000ULL
#define CPPC_SIZE 0x1000u

static int cppc_acpi_base(uint64_t* base) {
    ewokos_addr_t r = syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_ACPI_CPPC, 0, 0);
    if (r == (ewokos_addr_t)-1 || r == 0)
        return -1;
    *base = (uint64_t)r;
    return 0;
}


static void log_printf(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    klog("%s", buf);
    printf("%s", buf);
}

static inline uint32_t rd(volatile uint8_t* m, uint32_t off) {
    return *(volatile uint32_t*)(m + off);
}

static inline void wr(volatile uint8_t* m, uint32_t off, uint32_t v) {
    *(volatile uint32_t*)(m + off) = v;
}

static void set_desired(volatile uint8_t* m, uint32_t v) {
    int i;
    for (i = 0; i < 10; i++)
        wr(m, 0x404u + (uint32_t)i * 0xE8u + 0x14u, v);
    __sync_synchronize();
}

static uint32_t bench_iters(uint32_t ms) {
    struct timeval t0, t1;
    uint32_t acc = 1, n = 0;
    gettimeofday(&t0, NULL);
    for (;;) {
        uint32_t i;
        for (i = 0; i < 10000; i++)
            __asm__ volatile("add %0, %0, #1" : "+r"(acc));
        n += 10000;
        gettimeofday(&t1, NULL);
        if ((uint32_t)((t1.tv_sec - t0.tv_sec) * 1000000 +
                (t1.tv_usec - t0.tv_usec)) >= ms * 1000u)
            break;
    }
    return n ^ (acc & 1u);
}

int main(int argc, char** argv) {
    setbuf(stdout, NULL);
    ewokos_addr_t mapped;
    volatile uint8_t* m;
    uint64_t cppc_pa = 0;
    uint32_t high, nominal, low_nl, lowest, guaranteed, desired;
    uint32_t refperf, lowmhz, nommhz, enable, autosel, energy, limited;
    uint32_t mhz = 0;
    int i;
    char per[160];
    int pos = 0;

    if (cppc_acpi_base(&cppc_pa) != 0) {
        log_printf("freqchk: ACPI _CPC base not found\n");
        return 1;
    }
    mapped = syscall3(SYS_MEM_MAP_NOCACHE, (ewokos_addr_t)CPPC_VA,
            (ewokos_addr_t)cppc_pa, (ewokos_addr_t)CPPC_SIZE);
    if (mapped != (ewokos_addr_t)CPPC_VA) {
        log_printf("freqchk: map failed ret=0x%llx\n", (unsigned long long)mapped);
        return 1;
    }
    m = (volatile uint8_t*)(uintptr_t)CPPC_VA;

    high = rd(m, 0x404);
    nominal = rd(m, 0x408);
    low_nl = rd(m, 0x40C);
    lowest = rd(m, 0x410);
    guaranteed = rd(m, 0x414);
    desired = rd(m, 0x418);
    limited = rd(m, 0x430);
    enable = rd(m, 0x44C);
    autosel = rd(m, 0x450);
    energy = rd(m, 0x458);
    refperf = rd(m, 0x45C);
    lowmhz = rd(m, 0x460);
    nommhz = rd(m, 0x464);

    if (lowmhz != 0 && nommhz != 0 && nominal > lowest) {
        uint64_t mul = (uint64_t)(nommhz - lowmhz) * 1000ULL;
        uint64_t div = nominal - lowest;
        int64_t offset = (int64_t)nommhz * 1000 -
                (int64_t)((uint64_t)nominal * mul / div);
        int64_t khz = offset + (int64_t)((uint64_t)desired * mul / div);
        if (khz > 0)
            mhz = (uint32_t)(khz / 1000ULL);
    }
    log_printf("freqchk: high=%u nom_perf=%u low_nl=%u low=%u guar=%u desired=%u ref=%u low_mhz=%u nom_mhz=%u enable=%u auto=%u energy=%u limited=%u cur_mhz=%u\n",
            high, nominal, low_nl, lowest, guaranteed, desired, refperf,
            lowmhz, nommhz, enable, autosel, energy, limited, mhz);

    memset(per, 0, sizeof(per));
    for (i = 0; i < 10; i++) {
        uint32_t off = 0x404u + (uint32_t)i * 0xE8u;
        uint32_t d = rd(m, off + 0x14u);
        pos += snprintf(per + pos, sizeof(per) - (size_t)pos,
                "%scpu%d=%u", i == 0 ? "" : " ", i, d);
    }
    log_printf("freqchk: desired %s\n", per);

    if (argc > 1 && strcmp(argv[1], "scale") == 0) {
        uint32_t orig[10];
        uint32_t lo, hi;
        int j;
        for (j = 0; j < 10; j++)
            orig[j] = rd(m, 0x404u + (uint32_t)j * 0xE8u + 0x14u);
        set_desired(m, 13);
        usleep(200000);
        lo = bench_iters(100);
        set_desired(m, 108);
        usleep(200000);
        hi = bench_iters(100);
        for (j = 0; j < 10; j++)
            wr(m, 0x404u + (uint32_t)j * 0xE8u + 0x14u, orig[j]);
        __sync_synchronize();
        usleep(100000);
        log_printf("freqchk: scale low=%u high=%u ratio_x100=%u restored=%u\n",
                lo, hi, hi ? (lo * 100u) / hi : 0,
                rd(m, 0x418));
    }
    log_printf("freqchk: done cur_mhz=%u\n", mhz);
    return 0;
}
