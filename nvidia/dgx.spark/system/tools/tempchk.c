#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <ewoksys/klog.h>
#include <ewoksys/vdevice.h>
#include <stdlib.h>
#include <dgx_diag.h>

int main(int argc, char** argv) {
    struct stat st;
    int i, mounted = 0;
    (void)argc; (void)argv;
    for (i = 0; i < 600; i++) {
        if (stat("/dev/temp0", &st) == 0) { mounted = 1; break; }
        usleep(100000);
    }
    if (!mounted) {
        dgx_out("tempchk: /dev/temp0 not mounted\n");
        return 1;
    }
    for (i = 0; i < 2; i++) {
        int fd = open("/dev/temp0", O_RDONLY);
        if (fd >= 0) {
            char buf[256];
            int n = (int)read(fd, buf, sizeof(buf) - 1);
            close(fd);
            if (n < 0) n = 0;
            buf[n] = 0;
            while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
                buf[--n] = 0;
            dgx_out("tempchk: read%d=%d [%s]\n", i, n, buf);
        } else {
            dgx_out("tempchk: open failed\n");
        }
        usleep(300000);
    }
    {
        int t;
        for (t = 0; t < 20; t++) {
            char* r = dev_cmd("/dev/wl0", "temp");
            if (r != NULL) {
                if (strncmp(r, "temp_c=", 7) == 0) {
                    dgx_out("tempchk: wlan %s\n", r);
                    free(r);
                    break;
                }
                free(r);
            }
            usleep(500000);
        }
    }
    return 0;
}
