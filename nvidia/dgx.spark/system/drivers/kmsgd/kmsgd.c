/*
 * DGX Spark /dev/kmsg: read-only snapshot of the kernel kout log ring via
 * DGX_PLATFORM_KMSG_READ (non-destructive; boot-logd still owns persistence).
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <stdlib.h>
#include <dgx_spark.h>
#include <ewoksys/syscall.h>
#include <ewoksys/vdevice.h>
#include <ewoksys/klog.h>

static int kmsg_read(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
        void* buf, int size, off_t offset, void* p) {
    static char snap[DGX_LOG_SLOT_PAYLOAD];
    ewokos_addr_t r;
    uint32_t n;
    (void)dev; (void)fd; (void)from_pid; (void)info; (void)p;
    if (size <= 0 || offset < 0 || offset >= DGX_LOG_SLOT_PAYLOAD)
        return 0;
    r = syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_KMSG_READ,
            (ewokos_addr_t)(uintptr_t)snap,
            (ewokos_addr_t)sizeof(snap));
    if (r == (ewokos_addr_t)-1)
        return -1;
    n = (uint32_t)r;
    if ((uint32_t)offset >= n)
        return 0;
    if (n - (uint32_t)offset > (uint32_t)size)
        n = (uint32_t)offset + (uint32_t)size;
    if (n <= (uint32_t)offset)
        return 0;
    memcpy(buf, snap + offset, n - (uint32_t)offset);
    return (int)(n - (uint32_t)offset);
}

static int kmsg_write(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
        const void* buf, int size, off_t offset, void* p) {
    char tmp[256];
    int n;
    const char* s = (const char*)buf;
    (void)dev; (void)fd; (void)from_pid; (void)info; (void)offset; (void)p;
    if (size <= 0)
        return 0;
    n = size > (int)sizeof(tmp) - 1 ? (int)sizeof(tmp) - 1 : size;
    memcpy(tmp, s, (size_t)n);
    tmp[n] = 0;
    while (n > 0 && (tmp[n - 1] == '\n' || tmp[n - 1] == '\r'))
        tmp[--n] = 0;
    if (n > 0)
        klog("%s\n", tmp);
    return size;
}

int main(int argc, char** argv) {
    const char* mnt = (argc > 1) ? argv[1] : "/dev/kmsg";
    vdevice_t dev;
    memset(&dev, 0, sizeof(dev));
    strcpy(dev.desc, "kmsg");
    dev.read = kmsg_read;
    dev.write = kmsg_write;
    device_run(&dev, mnt, FS_TYPE_CHAR, 0666, false);
    return 0;
}
