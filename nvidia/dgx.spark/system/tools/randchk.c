#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <fcntl.h>
#include <sys/random.h>
#include <dgx_spark.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>

static int hex_prefix(const uint8_t* b, int n, char* out, int cap) {
    int i, pos = 0;
    for (i = 0; i < n && pos + 2 < cap; i++)
        pos += snprintf(out + pos, (size_t)(cap - pos), "%02x", b[i]);
    return pos;
}


static void outlog(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    klog("%s", buf);
    printf("%s", buf);
    fflush(stdout);
}

int main(void) {
    setbuf(stdout, NULL);
    uint8_t a[32], b[32], c[32], d[32], e[32], big1[600], big2[600];
    char ha[80], hb[80], hc[80], hd[80], he[80];
    int i, nz = 0, diff = 0, devn = -1, urandn = -1, hwrngn = -1, ok = 0;
    int grn = -1, grdiff = 0, udiff = 0, hdiff = 0, bign = -1, bigdiff = 0;
    ewokos_addr_t r;

    memset(a, 0, sizeof(a));
    memset(b, 0, sizeof(b));
    memset(c, 0, sizeof(c));
    memset(d, 0, sizeof(d));
    memset(e, 0, sizeof(e));
    memset(big1, 0, sizeof(big1));
    memset(big2, 0, sizeof(big2));
    r = syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_TRNG,
            (ewokos_addr_t)(uintptr_t)a, (ewokos_addr_t)sizeof(a));
    for (i = 0; i < (int)sizeof(a); i++)
        if (a[i] != 0)
            nz++;
    hex_prefix(a, 16, ha, sizeof(ha));

    for (i = 0; i < 30; i++) {
        int fd = open("/dev/random", O_RDONLY);
        if (fd >= 0) {
            devn = (int)read(fd, b, sizeof(b));
            close(fd);
            break;
        }
        usleep(100000);
    }
    diff = memcmp(a, b, sizeof(a)) != 0;
    hex_prefix(b, 16, hb, sizeof(hb));
    for (i = 0; i < 30; i++) {
        int fd = open("/dev/urandom", O_RDONLY);
        if (fd >= 0) {
            urandn = (int)read(fd, d, sizeof(d));
            close(fd);
            break;
        }
        usleep(100000);
    }
    udiff = memcmp(d, a, sizeof(d)) != 0 && memcmp(d, b, sizeof(d)) != 0;
    for (i = 0; i < 30; i++) {
        int fd = open("/dev/hwrng", O_RDONLY);
        if (fd >= 0) {
            hwrngn = (int)read(fd, e, sizeof(e));
            close(fd);
            break;
        }
        usleep(100000);
    }
    hdiff = memcmp(e, a, sizeof(e)) != 0 && memcmp(e, b, sizeof(e)) != 0 &&
            memcmp(e, d, sizeof(e)) != 0;
    grn = (int)getrandom(c, sizeof(c), 0);
    grdiff = memcmp(c, a, sizeof(c)) != 0 && memcmp(c, b, sizeof(c)) != 0 &&
            memcmp(c, d, sizeof(c)) != 0 && memcmp(c, e, sizeof(c)) != 0;
    hex_prefix(c, 16, hc, sizeof(hc));
    hex_prefix(d, 16, hd, sizeof(hd));
    hex_prefix(e, 16, he, sizeof(he));
    {
        ewokos_addr_t br = syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_TRNG,
                (ewokos_addr_t)(uintptr_t)big1,
                (ewokos_addr_t)sizeof(big1));
        int fd = open("/dev/urandom", O_RDONLY);
        if (br == 0 && fd >= 0) {
            bign = (int)read(fd, big2, sizeof(big2));
            bigdiff = memcmp(big1, big2, sizeof(big1)) != 0;
        }
        if (fd >= 0)
            close(fd);
    }
    ok = (r == 0 && nz > 0 && devn == (int)sizeof(b) && diff &&
            urandn == (int)sizeof(d) && udiff &&
            hwrngn == (int)sizeof(e) && hdiff &&
            grn == (int)sizeof(c) && grdiff &&
            bign == (int)sizeof(big2) && bigdiff);

    outlog("randchk: trng ret=%lld nonzero=%d sampleA=%s\n",
            (long long)(int64_t)r, nz, ha);
    outlog("randchk: devrandom n=%d diff=%d sampleB=%s\n", devn, diff, hb);
    outlog("randchk: devurandom n=%d diff=%d sampleD=%s\n", urandn, udiff, hd);
    outlog("randchk: devhwrng n=%d diff=%d sampleE=%s\n", hwrngn, hdiff, he);
    outlog("randchk: getrandom n=%d diff=%d sampleC=%s\n", grn, grdiff, hc);
    outlog("randchk: big n=%d diff=%d\n", bign, bigdiff);
    outlog("randchk: done ok=%d\n", ok);
    return ok ? 0 : 1;
}
