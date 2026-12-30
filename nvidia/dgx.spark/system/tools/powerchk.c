#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <ewoksys/klog.h>
#include <ewoksys/vdevice.h>
#include <dgx_diag.h>

int main(int argc, char** argv) {
    struct stat st;
    int i, mounted = 0;
    for (i = 0; i < 600; i++) {
        if (stat("/dev/power0", &st) == 0) { mounted = 1; break; }
        usleep(100000);
    }
    if (!mounted) {
        dgx_out("powerchk: /dev/power0 not mounted\n");
        return 1;
    }
    {
        int fd = open("/dev/power0", O_RDONLY);
        if (fd >= 0) {
            uint8_t b[3] = {0, 0, 0};
            int n = (int)read(fd, b, sizeof(b));
            close(fd);
            dgx_out("powerchk: battery read=%d present=%u ac=%u pct=%u\n",
                    n, b[0], b[1], b[2]);
        } else {
            dgx_out("powerchk: open read failed\n");
        }
    }
    {
        char* r = dev_cmd("/dev/power0", "status");
        if (r != NULL) {
            int n = (int)strlen(r);
            while (n > 0 && (r[n - 1] == '\n' || r[n - 1] == '\r'))
                r[--n] = 0;
            dgx_out("powerchk: status=[%s]\n", r);
            free(r);
        } else {
            dgx_out("powerchk: status query failed\n");
        }
    }
    if (argc > 1 && argv[1] != NULL) {
        char* r = dev_cmd("/dev/power0", argv[1]);
        if (r != NULL) {
            dgx_out("powerchk: cmd %s reply=[%s]\n", argv[1], r);
            free(r);
        } else {
            dgx_out("powerchk: cmd %s failed\n", argv[1]);
        }
    }
    return 0;
}
