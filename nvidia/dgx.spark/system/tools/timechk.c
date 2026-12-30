#include <stdio.h>
#include <unistd.h>
#include <time.h>
#include <ewoksys/klog.h>
#include <dgx_diag.h>

int main(int argc, char** argv) {
    int i;
    time_t t = 0;
    (void)argc; (void)argv;
    for (i = 0; i < 900; i++) {
        t = time(NULL);
        if (t > 1700000000)
            break;
        usleep(100000);
    }
    if (t > 1700000000) {
        struct tm* tm = localtime(&t);
        dgx_out("timechk: synced epoch=%lld %04d-%02d-%02d %02d:%02d:%02d\n",
                (long long)t,
                tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
                tm->tm_hour, tm->tm_min, tm->tm_sec);
    } else {
        dgx_out("timechk: not synced epoch=%lld\n", (long long)t);
    }
    return 0;
}
