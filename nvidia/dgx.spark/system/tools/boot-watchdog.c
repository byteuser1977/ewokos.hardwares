#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <procinfo.h>
#include <sysinfo.h>
#include <dgx_spark.h>
#include <ewoksys/syscall.h>
#include <ewoksys/vdevice.h>
#include <ewoksys/klog.h>
#include <ewoksys/kernel_tic.h>

/*
 * Boot watchdog guard.
 *
 * The kernel arms the SBSA Generic Watchdog in its bootstrap stage with a
 * 120s timeout.  This daemon starts early from init.ramfs.rd and only takes
 * over petting once the rescue session (session process + /dev/tty0) is up.
 * If any boot stage fails before that, it resets immediately (or the kernel's
 * boot timeout fires); while running it pets periodically and stops petting
 * when the console/session disappears, or resets at the configured lifetime,
 * so the board returns to its firmware default boot path.
 *
 * Usage: boot-watchdog [timeout_sec=30] [pet_sec=10] [lifetime_sec=3600]
 *        lifetime 0 disables the lifetime auto-reset.
 */

static int platform_ctl(uint32_t op, uint32_t arg) {
    ewokos_addr_t r = syscall3(SYS_PLATFORM_CTL, op, arg, 0);
    return r == (ewokos_addr_t)-1 ? -1 : 0;
}

static int session_alive(void) {
    int num = (int)syscall0(SYS_GET_PROCS_NUM);
    if (num <= 0)
        return 0;
    if (num > 4096)
        num = 4096;
    procinfo_t* procs = (procinfo_t*)malloc(sizeof(procinfo_t) * (size_t)num);
    if (procs == NULL)
        return 0;
    int got = (int)syscall2(SYS_GET_PROCS, (ewokos_addr_t)num,
            (ewokos_addr_t)procs);
    int alive = 0;
    for (int i = 0; i < got; i++) {
        if (procs[i].type != TASK_TYPE_PROC)
            continue;
        if (strstr(procs[i].cmd, "/bin/session") != NULL) {
            alive = 1;
            break;
        }
    }
    free(procs);
    return alive;
}

static int console_ready(void) {
    return dev_get_pid("/dev/tty0") > 0 && session_alive();
}

int main(int argc, char** argv) {
    uint32_t timeout = DGX_WDT_RUN_TIMEOUT;
    uint32_t pet = DGX_WDT_RUN_PET;
    uint32_t lifetime = DGX_WDT_RUN_LIFETIME;
    if (argc > 1)
        timeout = (uint32_t)strtoul(argv[1], NULL, 0);
    if (argc > 2)
        pet = (uint32_t)strtoul(argv[2], NULL, 0);
    if (argc > 3)
        lifetime = (uint32_t)strtoul(argv[3], NULL, 0);
    if (timeout < 5)
        timeout = 5;
    if (pet < 1)
        pet = 1;
    if (pet >= timeout)
        pet = timeout / 3 > 0 ? timeout / 3 : 1;

    /* Wait for the rescue console to come up; the kernel boot watchdog is
     * still ticking with its 120s boot timeout. */
    uint32_t boot_wait = timeout * 2;
    if (boot_wait < 20)
        boot_wait = 20;
    uint32_t waited_ms = 0;
    while (!console_ready()) {
        if (waited_ms >= boot_wait * 1000u) {
            klog("watchdog: boot not ready after %us (tty0/session missing); "
                 "resetting board\n", (unsigned)boot_wait);
            platform_ctl(DGX_PLATFORM_RESET, 0);
            return 1;  /* stop petting; kernel boot WDT will also fire */
        }
        usleep(50000);
        waited_ms += 50;
    }

    int hw = (platform_ctl(DGX_PLATFORM_WDT_START, timeout) == 0);
    {
        uint64_t boot_ns = 0;
        if (kernel_tic_nsec(&boot_ns) != 0)
            boot_ns = 0;
        klog("watchdog: boot_ms=%llu\n", (unsigned long long)(boot_ns / 1000000ULL));
    }
    klog("watchdog: boot ready; %s timeout=%us pet=%us lifetime=%us\n",
            hw ? "hw wdt armed" : "hw wdt unavailable (software lifetime only)",
            (unsigned)timeout, (unsigned)pet, (unsigned)lifetime);

    uint32_t elapsed = 0;
    while (1) {
        usleep(1000000);
        elapsed++;
        if (lifetime != 0 && elapsed >= lifetime) {
            klog("watchdog: lifetime %us reached; resetting board\n",
                    (unsigned)elapsed);
            platform_ctl(DGX_PLATFORM_RESET, 0);
            break;
        }
        if ((elapsed % pet) != 0)
            continue;
        if (!console_ready()) {
            klog("watchdog: console/session lost at %us; resetting board\n",
                    (unsigned)elapsed);
            platform_ctl(DGX_PLATFORM_RESET, 0);
            break;
        }
        if (hw && platform_ctl(DGX_PLATFORM_WDT_PET, 0) != 0) {
            klog("watchdog: WDT pet failed\n");
            hw = 0;
        }
    }
    return 1;  /* deliberately stop petting: hardware WDT resets the box */
}
