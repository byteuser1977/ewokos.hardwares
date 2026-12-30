#ifndef DGX_DIAG_H
#define DGX_DIAG_H
#include <stdio.h>
#include <stdarg.h>
#include <ewoksys/klog.h>

static inline void dgx_out(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    klog("%s", buf);
    printf("%s", buf);
    fflush(stdout);
}
#endif
