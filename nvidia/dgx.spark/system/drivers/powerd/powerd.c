/*
 * DGX Spark system power daemon: /dev/power0.
 *
 * No battery/EC power telemetry is exposed through ACPI on GB10, so the
 * 3-byte battery protocol reports [0,0,0] (hides the statusbar widget).
 * Actions use the kernel CAP_ROOT PSCI platform ops:
 *   devcmd /dev/power0 reboot    -> PSCI SYSTEM_RESET (+ log flush)
 *   devcmd /dev/power0 shutdown  -> PSCI SYSTEM_OFF
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <dgx_spark.h>
#include <ewoksys/klog.h>
#include <ewoksys/proc.h>
#include <ewoksys/syscall.h>
#include <ewoksys/vdevice.h>

static char* dup_text(const char* text) {
    char* ret = (char*)malloc(strlen(text) + 1);
    if (ret != NULL)
        strcpy(ret, text);
    return ret;
}

static int power_read(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
        void* buf, int size, off_t offset, void* p) {
    uint8_t data[3] = {0, 0, 0};
    int n = size < 3 ? size : 3;
    (void)dev; (void)fd; (void)from_pid; (void)info; (void)offset; (void)p;
    memcpy(buf, data, (size_t)n);
    return n;
}

static char* power_help(void) {
    return dup_text(
        "usage: devcmd /dev/power0 <cmd>\n"
        "  help      show this help\n"
        "  status    show daemon state\n"
        "  reboot    PSCI SYSTEM_RESET (root only)\n"
        "  shutdown  PSCI SYSTEM_OFF (root only)\n");
}

static char* power_status(void) {
    return dup_text("powerd: dgx.spark (no battery, battery=[0,0,0]); "
            "cmds: help status reboot shutdown\n");
}

static bool power_caller_is_system(int from_pid) {
    procinfo_t pinfo;
    if (proc_info(from_pid, &pinfo) != 0)
        return false;
    return pinfo.uid <= 1;
}

static char* power_dev_cmd(vdevice_t* dev, int from_pid, int argc,
        char** argv, void* p) {
    (void)dev; (void)p;
    if (argc <= 0 || argv == NULL || argv[0] == NULL)
        return NULL;
    if (strcmp(argv[0], "help") == 0)
        return power_help();
    if (strcmp(argv[0], "status") == 0)
        return power_status();
    if (strcmp(argv[0], "reboot") == 0) {
        char* ret;
        if (!power_caller_is_system(from_pid))
            return dup_text("reboot: permission denied\n");
        ret = dup_text("rebooting...\n");
        klog("powerd: reboot requested\n");
        (void)syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_RESET, 0, 0);
        return ret;
    }
    if (strcmp(argv[0], "shutdown") == 0) {
        char* ret;
        if (!power_caller_is_system(from_pid))
            return dup_text("shutdown: permission denied\n");
        ret = dup_text("shutting down...\n");
        klog("powerd: shutdown requested\n");
        (void)syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_POWEROFF, 0, 0);
        return ret;
    }
    {
        char* ret = (char*)malloc(96);
        if (ret != NULL)
            snprintf(ret, 96, "unknown command: %s (try: help)\n", argv[0]);
        return ret;
    }
}

int main(int argc, char** argv) {
    const char* mnt = (argc > 1) ? argv[1] : "/dev/power0";
    vdevice_t dev;
    memset(&dev, 0, sizeof(dev));
    dev.desc[0] = 'p'; dev.desc[1] = 'o'; dev.desc[2] = 'w';
    dev.desc[3] = 'e'; dev.desc[4] = 'r'; dev.desc[5] = 'd';
    dev.desc[6] = 0;
    dev.read = power_read;
    dev.cmd = power_dev_cmd;
    device_run(&dev, mnt, FS_TYPE_CHAR, 0444, false);
    return 0;
}
