/* SPDX-License-Identifier: MIT */
#include "kboot.h"
extern void m4_logf(const char* fmt, ...);

static int kboot_quiet;

void kboot_set_quiet(int quiet) {
    kboot_quiet = !!quiet;
}

int kboot_set_chosen(const char* name, const char* value) {
    if (!kboot_quiet)
        m4_logf("m4: chosen %s=%s\n", name ? name : "?", value ? value : "?");
    return 0;
}
