#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>
#include <dgx_spark.h>
#include <bsp/bsp_gpu.h>

#define CPPC_VA   0x68F00000ULL
#define CPPC_SIZE 0x1000u
#define TS_VA     0x68E00000ULL

static int cppc_acpi_base(uint64_t* base) {
    ewokos_addr_t r = syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_ACPI_CPPC, 0, 0);
    if (r == (ewokos_addr_t)-1 || r == 0)
        return -1;
    *base = (uint64_t)r;
    return 0;
}

static int ts_acpi_range(uint64_t* base, uint32_t* size) {
    dgx_acpi_device_t dev;
    memset(&dev, 0, sizeof(dev));
    strcpy(dev.hid, "NVDA8800");
    dev.uid = 0;
    if (syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_ACPI_FIND,
                (ewokos_addr_t)&dev, sizeof(dev)) != 0 ||
            !dev.present || dev.mem_count == 0)
        return -1;
    uint64_t best_base = 0, best_size = ~0ULL;
    for (uint32_t i = 0; i < dev.mem_count; i++) {
        if (dev.mem_size[i] >= 0x838ULL && dev.mem_size[i] < best_size) {
            best_base = dev.mem_base[i];
            best_size = dev.mem_size[i];
        }
    }
    if (best_base == 0 || best_size > 0x10000ULL)
        return -1;
    *base = best_base;
    *size = (uint32_t)best_size;
    return 0;
}

static inline uint32_t rd32(volatile uint8_t* m, uint32_t off) {
    return *(volatile uint32_t*)(m + off);
}

static inline void wr32(volatile uint8_t* m, uint32_t off, uint32_t v) {
    *(volatile uint32_t*)(m + off) = v;
}

static int raw_to_mc(uint32_t raw) {
    if (raw < 1000u || raw > 10000u)
        return -1;
    return (int)raw * 100 - 273150;
}

static int max_temp_mc(volatile uint8_t* ts) {
    static const uint32_t offs[7] = {
        0x818, 0x820, 0x824, 0x828, 0x82C, 0x830, 0x834
    };
    int max = -1, i;
    for (i = 0; i < 7; i++) {
        int mc = raw_to_mc(rd32(ts, offs[i]));
        if (mc > max)
            max = mc;
    }
    return max;
}

static int gpu_temp_mc(void) {
    char buf[256];
    const char* p;
    int t;
    if (bsp_gpu_get_info(buf, sizeof(buf)) != 0)
        return -1;
    p = strstr(buf, "temp=");
    if (p == NULL)
        return -1;
    p += 5;
    t = atoi(p);
    if (t < -50 || t > 200)
        return -1;
    return t * 1000;
}

static uint32_t choose_target(int temp_mc, uint32_t high, uint32_t throttled,
        int thresh_mc, int resume_mc, uint32_t current) {
    if (temp_mc < 0)
        return current;
    if (temp_mc >= thresh_mc)
        return throttled;
    if (temp_mc <= resume_mc)
        return high;
    return current;
}

static int set_desired(volatile uint8_t* m, uint32_t target) {
    int i, ok = 1;
    for (i = 0; i < 10; i++)
        wr32(m, 0x418u + (uint32_t)i * 0xE8u, target);
    __sync_synchronize();
    usleep(10000);
    for (i = 0; i < 10; i++) {
        if (rd32(m, 0x418u + (uint32_t)i * 0xE8u) != target)
            ok = 0;
    }
    return ok;
}

int main(int argc, char** argv) {
    ewokos_addr_t cmap, tmap;
    volatile uint8_t* cm;
    volatile uint8_t* ts;
    uint32_t high, low, throttled, target, cur;
    int thresh_c = 90, resume_c = 80, poll_ms = 2000;
    int selftest = 0;

    if (argc > 1 && strcmp(argv[1], "selftest") == 0) {
        selftest = 1;
    } else {
        if (argc > 1) thresh_c = atoi(argv[1]);
        if (argc > 2) resume_c = atoi(argv[2]);
        if (argc > 3) poll_ms = atoi(argv[3]);
    }
    if (thresh_c < 30) thresh_c = 30;
    if (thresh_c > 120) thresh_c = 120;
    if (resume_c >= thresh_c) resume_c = thresh_c - 5;
    if (resume_c < 20) resume_c = 20;
    if (poll_ms < 100) poll_ms = 100;
    if (poll_ms > 30000) poll_ms = 30000;

    if (selftest) {
        uint32_t seq[5] = { 95000, 85000, 75000, 100000, -1 };
        uint32_t exp[5] = { 81, 81, 108, 81, 81 };
        uint32_t cur = 108;
        uint64_t cppc_pa = 0;
        int i, ok = 1, hw_thr = 0, hw_rst = 0;
        for (i = 0; i < 5; i++) {
            uint32_t t = choose_target((int)seq[i], 108, 81, 90000, 80000, cur);
            if (t != exp[i])
                ok = 0;
            cur = t;
        }
        if (cppc_acpi_base(&cppc_pa) == 0) {
            cmap = syscall3(SYS_MEM_MAP_NOCACHE, (ewokos_addr_t)CPPC_VA,
                    (ewokos_addr_t)cppc_pa, (ewokos_addr_t)CPPC_SIZE);
        } else {
            cmap = (ewokos_addr_t)-1;
        }
        if (cmap == (ewokos_addr_t)CPPC_VA) {
            cm = (volatile uint8_t*)(uintptr_t)CPPC_VA;
            high = rd32(cm, 0x404);
            low = rd32(cm, 0x410);
            throttled = (high * 3u) / 4u;
            if (throttled < low)
                throttled = low;
            hw_thr = set_desired(cm, throttled);
            hw_rst = set_desired(cm, high);
        }
        klog("cpufreqd: selftest logic=%d hw_throttle=%d hw_restore=%d\n",
                ok, hw_thr, hw_rst);
        return (ok && hw_thr && hw_rst) ? 0 : 1;
    }

    uint64_t cppc_pa = 0, ts_pa = 0;
    uint32_t ts_size = 0;
    if (cppc_acpi_base(&cppc_pa) != 0 || ts_acpi_range(&ts_pa, &ts_size) != 0) {
        klog("cpufreqd: ACPI CPPC/thermal range not found\n");
        return 1;
    }
    cmap = syscall3(SYS_MEM_MAP_NOCACHE, (ewokos_addr_t)CPPC_VA,
            (ewokos_addr_t)cppc_pa, (ewokos_addr_t)CPPC_SIZE);
    tmap = syscall3(SYS_MEM_MAP_NOCACHE, (ewokos_addr_t)TS_VA,
            (ewokos_addr_t)ts_pa, (ewokos_addr_t)ts_size);
    if (cmap != (ewokos_addr_t)CPPC_VA ||
            tmap != (ewokos_addr_t)TS_VA) {
        klog("cpufreqd: map failed c=0x%llx t=0x%llx\n",
                (unsigned long long)cmap, (unsigned long long)tmap);
        return 1;
    }
    cm = (volatile uint8_t*)(uintptr_t)CPPC_VA;
    ts = (volatile uint8_t*)(uintptr_t)TS_VA;
    high = rd32(cm, 0x404);
    low = rd32(cm, 0x410);
    throttled = (high * 3u) / 4u;
    if (throttled < low)
        throttled = low;

    {
        int t = max_temp_mc(ts);
        int g = gpu_temp_mc();
        int sok;
        if (g > t)
            t = g;
        target = choose_target(t, high, throttled, thresh_c * 1000,
                resume_c * 1000, high);
        sok = set_desired(cm, target);
        klog("cpufreqd: start temp_mc=%d gpu_mc=%d high=%u low=%u throttled=%u target=%u set_ok=%d thresh=%dC resume=%dC\n",
                t, g, high, low, throttled, target, sok, thresh_c, resume_c);
        if (!sok)
            target = rd32(cm, 0x418u);
    }

    {
    int gpu_logged = 0;
    for (;;) {
        int t;
        int g;
        cur = target;
        t = max_temp_mc(ts);
        g = gpu_temp_mc();
        if (g >= 0 && !gpu_logged) {
            klog("cpufreqd: gpu_temp_mc=%d\n", g);
            gpu_logged = 1;
        }
        if (g > t)
            t = g;
        {
            uint32_t next = choose_target(t, high, throttled,
                    thresh_c * 1000, resume_c * 1000, cur);
            if (next != cur) {
                int ok = set_desired(cm, next);
                klog("cpufreqd: temp_mc=%d target=%u ok=%d\n",
                        t, next, ok);
                if (ok)
                    target = next;
            }
        }
        usleep((uint32_t)poll_ms * 1000u);
    }
    }
    return 0;
}
