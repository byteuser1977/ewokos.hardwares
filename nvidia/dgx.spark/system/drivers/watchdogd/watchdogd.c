/*
 * DGX Spark /dev/watchdog: SBSA GWDT status/pet interface backed by the
 * CAP_ROOT platform ops (boot-watchdog daemon remains the primary petter).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <dgx_spark.h>
#include <ewoksys/syscall.h>
#include <ewoksys/vdevice.h>

static uint32_t wdt_status(void) {
    ewokos_addr_t r = syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_WDT_STATUS, 0, 0);
    if (r == (ewokos_addr_t)-1)
        return 0xffffffffu;
    return (uint32_t)r;
}

static int wdt_read(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
        void* buf, int size, off_t offset, void* p) {
    char line[128];
    uint32_t s;
    int len;
    (void)dev; (void)fd; (void)from_pid; (void)info; (void)offset; (void)p;
    if (size <= 0 || offset != 0)
        return 0;
    s = wdt_status();
    len = snprintf(line, sizeof(line),
            "present=%u en=%u ws0=%u ws1=%u raw=0x%x\n",
            s != 0xffffffffu && (s & 1u) ? 1u : 0u,
            s != 0xffffffffu && (s & 2u) ? 1u : 0u,
            s != 0xffffffffu && (s & 4u) ? 1u : 0u,
            s != 0xffffffffu && (s & 8u) ? 1u : 0u, s);
    if (len < 0)
        return 0;
    if (len > size)
        len = size;
    memcpy(buf, line, (size_t)len);
    return len;
}

static int wdt_write(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
        const void* buf, int size, off_t offset, void* p) {
    (void)dev; (void)fd; (void)from_pid; (void)info; (void)buf;
    (void)offset; (void)p;
    if (size <= 0)
        return 0;
    (void)syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_WDT_PET, 0, 0);
    return size;
}

int main(int argc, char** argv) {
    const char* mnt = (argc > 1) ? argv[1] : "/dev/watchdog";
    vdevice_t dev;
    memset(&dev, 0, sizeof(dev));
    strcpy(dev.desc, "watchdog");
    dev.read = wdt_read;
    dev.write = wdt_write;
    device_run(&dev, mnt, FS_TYPE_CHAR, 0666, false);
    return 0;
}
