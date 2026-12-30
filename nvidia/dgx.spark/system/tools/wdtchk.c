#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <ewoksys/klog.h>
#include <dgx_diag.h>

int main(void) {
    char line[128];
    int fd, rn = -1, wn = -1, ok = 0;
    memset(line, 0, sizeof(line));
    fd = open("/dev/watchdog", O_RDWR);
    if (fd >= 0) {
        rn = (int)read(fd, line, sizeof(line) - 1);
        wn = (int)write(fd, "1", 1);
        close(fd);
    }
    if (rn > 0) {
        char* p = strchr(line, '\n');
        if (p)
            *p = 0;
    }
    ok = (rn > 0 && strstr(line, "present=1") != NULL && wn == 1);
    dgx_out("wdtchk: %s write=%d ok=%d\n", rn > 0 ? line : "(read failed)", wn, ok);
    return ok ? 0 : 1;
}
