#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ewoksys/klog.h>
#include <ewoksys/vdevice.h>

static void trim_nl(char* s) {
    size_t n;
    if (!s) return;
    n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r'))
        s[--n] = 0;
}


static void outlog(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    klog("%s", buf);
    printf("%s", buf);
}

int main(int argc, char** argv) {
    setbuf(stdout, NULL);
    int secs = 3;
    int delay = 0;
    int i, count = 0;
    char* st = NULL;
    char* r;
    char cmd[32];

    if (argc > 1)
        secs = atoi(argv[1]);
    if (secs < 1) secs = 1;
    if (secs > 10) secs = 10;
    if (argc > 2)
        delay = atoi(argv[2]);
    if (delay < 0) delay = 0;
    if (delay > 60) delay = 60;
    for (i = 0; i < delay; i++)
        usleep(1000000);

    for (i = 0; i < 300; i++) {
        r = dev_cmd("/dev/bt0", "state");
        if (r != NULL) {
            if (strstr(r, "powered=1") != NULL && strstr(r, "ready=1") != NULL) {
                st = r;
                break;
            }
            free(r);
        }
        usleep(100000);
    }
    if (st == NULL) {
        outlog("btchk: adapter not ready\n");
        return 1;
    }
    trim_nl(st);
    outlog("btchk: %s\n", st);
    free(st);

    snprintf(cmd, sizeof(cmd), "scan %d", secs);
    r = dev_cmd("/dev/bt0", cmd);
    if (r == NULL) {
        outlog("btchk: scan command failed\n");
        return 1;
    }
    trim_nl(r);
    outlog("btchk: scan=%s\n", r);
    free(r);

    usleep((uint32_t)(secs + 2) * 1000000u);

    r = dev_cmd("/dev/bt0", "devices");
    if (r == NULL) {
        outlog("btchk: devices query failed\n");
        return 1;
    }
    {
        char* p = r;
        while (p != NULL && *p != 0) {
            char* nl = strchr(p, '\n');
            if (nl)
                *nl = 0;
            if (strncmp(p, "devices_done", 12) == 0)
                break;
            if (*p != 0) {
                if (count < 8)
                    outlog("btchk: dev %s\n", p);
                count++;
            }
            if (nl == NULL)
                break;
            p = nl + 1;
        }
    }
    free(r);
    r = dev_cmd("/dev/btusb0", "diag");
    if (r != NULL) {
        trim_nl(r);
        outlog("btchk: transport=%s\n", r);
        free(r);
    }
    outlog("btchk: done devices=%d\n", count);
    return 0;
}
