#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <dgx_spark.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>

/*
 * Snapshot the kernel 64KB log ring into the preallocated ESP SPARK.LOG.
 * The kernel owns the NVMe controller and the FAT32 cluster map; this daemon
 * only polls the kout ring through SYS_PLATFORM_CTL, opens a new boot slot
 * once per boot, and rewrites the active slot whenever the log changes.
 */

static ewokos_addr_t pctl(uint32_t op, ewokos_addr_t arg, ewokos_addr_t size) {
    return syscall3(SYS_PLATFORM_CTL, op, arg, size);
}

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    char* buf = (char*)malloc(DGX_LOG_SLOT_PAYLOAD);
    char* last = (char*)malloc(DGX_LOG_SLOT_PAYLOAD);
    if (buf == NULL || last == NULL) {
        klog("boot-logd: out of memory\n");
        return 1;
    }
    int begun = 0;
    int fail_logged = 0;
    int32_t last_len = -1;

    for (;;) {
        ewokos_addr_t n = pctl(DGX_PLATFORM_KMSG_READ,
                (ewokos_addr_t)buf, DGX_LOG_SLOT_PAYLOAD);
        if (n != (ewokos_addr_t)-1) {
            uint32_t len = (uint32_t)n;
            if (len > DGX_LOG_SLOT_PAYLOAD)
                len = DGX_LOG_SLOT_PAYLOAD;
            int changed = !begun || (int32_t)len != last_len ||
                    (len > 0 && memcmp(buf, last, len) != 0);
            if (changed) {
                if (!begun) {
                    ewokos_addr_t b = pctl(DGX_PLATFORM_LOG_BEGIN, 0, 0);
                    if (b == (ewokos_addr_t)-1) {
                        if (!fail_logged) {
                            klog("boot-logd: LOG_BEGIN failed "
                                 "(no persistent log area)\n");
                            fail_logged = 1;
                        }
                    } else {
                        begun = 1;
                        fail_logged = 0;
                        klog("boot-logd: logging to persistent boot log slot #%d\n",
                                (int)b);
                    }
                }
                if (begun && len > 0) {
                    ewokos_addr_t w = pctl(DGX_PLATFORM_LOG_WRITE,
                            (ewokos_addr_t)buf, len);
                    if (w == (ewokos_addr_t)-1) {
                        if (!fail_logged) {
                            klog("boot-logd: LOG_WRITE failed\n");
                            fail_logged = 1;
                        }
                    } else {
                        pctl(DGX_PLATFORM_LOG_FLUSH, 0, 0);
                        memcpy(last, buf, len);
                        last_len = (int32_t)len;
                        fail_logged = 0;
                    }
                }
            }
        }
        usleep(1000000);
    }
    return 0;
}
