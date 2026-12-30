#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <ewoksys/klog.h>
#include <dgx_diag.h>

static int has_bytes(const char* buf, int n, const char* pat) {
    int plen = (int)strlen(pat);
    int i;
    if (plen <= 0 || n < plen)
        return 0;
    for (i = 0; i + plen <= n; i++) {
        if (memcmp(buf + i, pat, (size_t)plen) == 0)
            return 1;
    }
    return 0;
}

int main(void) {
    static char buf[65536];
    int fd, n = 0, wn = -1, has_dgx = 0, has_cpu = 0, has_mark = 0;
    fd = open("/dev/kmsg", O_RDWR);
    if (fd >= 0) {
        wn = (int)write(fd, "kmsgchk: write-test\n", 20);
        /* /dev/kmsg reads from offset 0 of the ring snapshot; loop until the
         * whole snapshot is captured so a longer boot log is not truncated. */
        while (n < (int)sizeof(buf)) {
            int r = (int)read(fd, buf + n, sizeof(buf) - (size_t)n);
            if (r <= 0)
                break;
            n += r;
        }
        close(fd);
    }
    if (n > 0) {
        const char* p = buf;
        /* log is a byte ring; search only the returned window safely */
        (void)p;
        has_dgx = has_bytes(buf, n, "dgx:");
        has_cpu = has_bytes(buf, n, "cpufreq:");
        has_mark = has_bytes(buf, n, "kmsgchk: write-test");
    }
    dgx_out("kmsgchk: n=%d wn=%d has_dgx=%d has_cpufreq=%d has_mark=%d ok=%d\n",
            n, wn, has_dgx, has_cpu, has_mark,
            n > 0 && wn == 20 && has_dgx && has_mark);
    return (n > 0 && wn == 20 && has_dgx && has_mark) ? 0 : 1;
}
