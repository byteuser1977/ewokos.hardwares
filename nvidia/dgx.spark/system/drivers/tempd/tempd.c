/*
 * DGX Spark thermal zone device: /dev/temp0.
 *
 * The GB10 ACPI DSDT exposes seven thermal zones (TSOC, TS0E, TS0P, TS1E,
 * TS1P, TGPU, TUNC); each _TMP is a direct 32-bit SystemMemory read from the
 * NVDA8800 _CRS register block at offsets 0x818..0x834 returning deci-Kelvin.
 * The block base is resolved from ACPI; map it uncached and convert to
 * milli-Celsius.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <ewoksys/vdevice.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>
#include <dgx_spark.h>

#define TS_VA       0x69000000ULL

static volatile uint32_t* _ts;

static int ts_acpi_locate(uint64_t* pa, uint32_t* size) {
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
    *pa = best_base;
    *size = (uint32_t)best_size;
    return 0;
}

static int raw_to_mc(uint32_t raw) {
    if (raw < 1000u || raw > 10000u)
        return -1;
    return (int)raw * 100 - 273150;
}

static int temp_read(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
        void* buf, int size, off_t offset, void* p) {
    char line[192];
    uint32_t raw[7];
    int mc[7];
    int len, i;
    (void)dev; (void)fd; (void)from_pid; (void)info; (void)p;
    if (size <= 0 || offset != 0)
        return 0;
    if (_ts == NULL)
        return -1;
    raw[0] = _ts[0x818 / 4];
    raw[1] = _ts[0x820 / 4];
    raw[2] = _ts[0x824 / 4];
    raw[3] = _ts[0x828 / 4];
    raw[4] = _ts[0x82C / 4];
    raw[5] = _ts[0x830 / 4];
    raw[6] = _ts[0x834 / 4];
    for (i = 0; i < 7; i++)
        mc[i] = raw_to_mc(raw[i]);
    len = snprintf(line, sizeof(line),
            "soc_mc=%d c0e_mc=%d c0p_mc=%d c1e_mc=%d c1p_mc=%d gpu_mc=%d unc_mc=%d\n",
            mc[0], mc[1], mc[2], mc[3], mc[4], mc[5], mc[6]);
    if (len < 0)
        return 0;
    if (len > size)
        len = size;
    memcpy(buf, line, (size_t)len);
    return len;
}

int main(int argc, char** argv) {
    const char* mnt = (argc > 1) ? argv[1] : "/dev/temp0";
    ewokos_addr_t mapped;
    vdevice_t dev;
    uint64_t ts_pa = 0;
    uint32_t ts_size = 0;

    if (ts_acpi_locate(&ts_pa, &ts_size) != 0) {
        klog("tempd: ACPI NVDA8800 thermal range not found\n");
    } else {
        mapped = syscall3(SYS_MEM_MAP_NOCACHE,
                (ewokos_addr_t)TS_VA, (ewokos_addr_t)ts_pa,
                (ewokos_addr_t)ts_size);
        if (mapped == (ewokos_addr_t)TS_VA) {
            _ts = (volatile uint32_t*)(uintptr_t)TS_VA;
            klog("tempd: mapped thermal zone regs pa=0x%llx size=0x%x va=0x%llx\n",
                    (unsigned long long)ts_pa, (unsigned)ts_size,
                    (unsigned long long)TS_VA);
        } else {
            klog("tempd: map failed pa=0x%llx ret=0x%llx\n",
                    (unsigned long long)ts_pa,
                    (unsigned long long)mapped);
        }
    }

    memset(&dev, 0, sizeof(dev));
    dev.desc[0] = 't'; dev.desc[1] = 'e'; dev.desc[2] = 'm';
    dev.desc[3] = 'p'; dev.desc[4] = 'd'; dev.desc[5] = 0;
    dev.read = temp_read;
    device_run(&dev, mnt, FS_TYPE_CHAR, 0444, false);
    return 0;
}
