#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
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

int main(int argc, char** argv) {
    setbuf(stdout, NULL);
    ewokos_addr_t mapped;
    volatile uint8_t* m;
    uint64_t cppc_pa = 0;
    const char* mode = argc > 1 ? argv[1] : "status";
    uint32_t high, nominal_perf, lowest;
    uint32_t target = 0, check = 0;
    int set = 0, ok = 1, i;
    char list[160];
    int pos = 0;

    if (cppc_acpi_base(&cppc_pa) != 0) {
        log_printf("cpufreq: ACPI _CPC base not found\n");
        return 1;
    }
    mapped = syscall3(SYS_MEM_MAP_NOCACHE, (ewokos_addr_t)CPPC_VA,
            (ewokos_addr_t)cppc_pa, (ewokos_addr_t)CPPC_SIZE);
    if (mapped != (ewokos_addr_t)CPPC_VA) {
        log_printf("cpufreq: map failed ret=0x%llx\n", (unsigned long long)mapped);
        return 1;
    }
    m = (volatile uint8_t*)(uintptr_t)CPPC_VA;
    high = rd(m, 0x404);
    nominal_perf = rd(m, 0x408);
    lowest = rd(m, 0x410);

    if (strcmp(mode, "max") == 0) {
        target = high;
        set = 1;
    } else if (strcmp(mode, "nominal") == 0) {
        target = nominal_perf;
        set = 1;
    } else if (strcmp(mode, "low") == 0) {
        target = lowest;
        set = 1;
    } else if (strcmp(mode, "perf") == 0 && argc > 2) {
        target = (uint32_t)strtoul(argv[2], NULL, 0);
        set = 1;
    } else {
        target = rd(m, 0x418);
        set = 0;
    }

    if (set) {
        for (i = 0; i < 10; i++)
            wr(m, 0x418u + (uint32_t)i * 0xE8u, target);
        __sync_synchronize();
        usleep(20000);
        check = target;
    } else {
        check = target;
    }

    memset(list, 0, sizeof(list));
    pos = 0;
    for (i = 0; i < 10; i++) {
        uint32_t d = rd(m, 0x418u + (uint32_t)i * 0xE8u);
        if (set && d != check)
            ok = 0;
        pos += snprintf(list + pos, sizeof(list) - (size_t)pos,
                "%scpu%d=%u", i == 0 ? "" : " ", i, d);
    }
    log_printf("cpufreq: mode=%s set=%d high=%u low=%u target=%u low_mhz=%u nom_mhz=%u desired=[%s] ok=%d\n",
            mode, set, high, lowest, target, rd(m, 0x460), rd(m, 0x464),
            list, ok);
    return ok ? 0 : 1;
}
