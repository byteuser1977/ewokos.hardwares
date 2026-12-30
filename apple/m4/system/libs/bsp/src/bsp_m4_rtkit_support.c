/* M4 BSP support for the shared ASC/RTKit/SMC source subset. */
#include <stdarg.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <ewoksys/klog.h>
#include <bsp/bsp_sart.h>
#include "sart.h"

void m4_logf(const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0)
        printf("%s", buf);
}

bool sart_add_allowed_region(sart_dev_t* sart, void* phys, size_t sz) {
    (void)sart;
    return bsp_sart_add_allowed_region((uint64_t)(uintptr_t)phys, sz);
}

bool sart_remove_allowed_region(sart_dev_t* sart, void* phys, size_t sz) {
    (void)sart;
    return bsp_sart_remove_allowed_region((uint64_t)(uintptr_t)phys, sz);
}
