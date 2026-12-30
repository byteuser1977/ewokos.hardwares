/*
 * DGX Spark boot RTC epoch device: /dev/rtc0.
 *
 * The UEFI loader snapshots the firmware RTC via RuntimeServices GetTime
 * before ExitBootServices and publishes it as Unix UTC seconds in the
 * bootinfo page; the kernel exposes it through DGX_PLATFORM_RTC_EPOCH.
 * timed queries "epoch" here to seed /dev/time before NTP sync.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>

#include <dgx_spark.h>
#include <ewoksys/klog.h>
#include <ewoksys/syscall.h>
#include <ewoksys/vdevice.h>

static char* dup_text(const char* s) {
    char* r = (char*)malloc(strlen(s) + 1);
    if (r != NULL)
        strcpy(r, s);
    return r;
}

static uint64_t rtc_epoch_value(void) {
    ewokos_addr_t e = syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_RTC_EPOCH, 0, 0);
    if (e == (ewokos_addr_t)-1)
        return 0;
    return (uint64_t)e;
}

static int rtc_read(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
        void* buf, int size, off_t offset, void* p) {
    char line[32];
    int len;
    (void)dev; (void)fd; (void)from_pid; (void)info; (void)p;
    if (size <= 0 || offset != 0)
        return 0;
    len = snprintf(line, sizeof(line), "%llu\n",
            (unsigned long long)rtc_epoch_value());
    if (len < 0)
        return 0;
    if (len > size)
        len = size;
    memcpy(buf, line, (size_t)len);
    return len;
}

static char* rtc_dev_cmd(vdevice_t* dev, int from_pid, int argc,
        char** argv, void* p) {
    char line[32];
    (void)dev; (void)from_pid; (void)p;
    if (argc <= 0 || argv == NULL || argv[0] == NULL)
        return NULL;
    if (strcmp(argv[0], "epoch") == 0) {
        snprintf(line, sizeof(line), "%llu",
                (unsigned long long)rtc_epoch_value());
        return dup_text(line);
    }
    if (strcmp(argv[0], "help") == 0)
        return dup_text("usage: devcmd /dev/rtc0 epoch|help\n");
    return dup_text("unknown command\n");
}

int main(int argc, char** argv) {
    const char* mnt = (argc > 1) ? argv[1] : "/dev/rtc0";
    vdevice_t dev;
    memset(&dev, 0, sizeof(dev));
    dev.desc[0] = 'r'; dev.desc[1] = 't'; dev.desc[2] = 'c';
    dev.desc[3] = 'd'; dev.desc[4] = 0;
    dev.read = rtc_read;
    dev.cmd = rtc_dev_cmd;
    device_run(&dev, mnt, FS_TYPE_CHAR, 0444, false);
    return 0;
}
