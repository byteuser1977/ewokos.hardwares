/*
 * DGX Spark /dev/random: ARM SMCCC TRNG firmware entropy via
 * DGX_PLATFORM_TRNG.  Each read fills the caller buffer from the
 * firmware randomness source (no blocking pool).
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>

#include <dgx_spark.h>
#include <ewoksys/klog.h>
#include <ewoksys/syscall.h>
#include <ewoksys/vdevice.h>

static int rng_read(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
        void* buf, int size, off_t offset, void* p) {
    uint8_t* out = (uint8_t*)buf;
    uint8_t tmp[256];
    uint32_t done = 0;
    (void)dev; (void)fd; (void)from_pid; (void)info; (void)offset; (void)p;
    if (size <= 0)
        return 0;
    while (done < (uint32_t)size) {
        uint32_t n = (uint32_t)size - done;
        ewokos_addr_t r;
        if (n > sizeof(tmp))
            n = sizeof(tmp);
        memset(tmp, 0, n);
        r = syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_TRNG,
                (ewokos_addr_t)(uintptr_t)tmp, (ewokos_addr_t)n);
        if (r != 0)
            return done > 0 ? (int)done : -1;
        memcpy(out + done, tmp, n);
        done += n;
    }
    return (int)done;
}

int main(int argc, char** argv) {
    const char* mnt = (argc > 1) ? argv[1] : "/dev/random";
    vdevice_t dev;
    memset(&dev, 0, sizeof(dev));
    strcpy(dev.desc, "random");
    dev.read = rng_read;
    device_run(&dev, mnt, FS_TYPE_CHAR, 0444, false);
    return 0;
}
