/* Host-oracle config for the agxcompiler build (kudacc-m4 backend executable
 * on the development host). Same shim as the raspi5 kuda host oracle: native
 * libc headers first, then the shared device mesa_config.h (which already
 * carries HAVE_OPENGL for the desktop-450 kllm corpus). Force-included via
 * -include port/host_config.h by the host build only; the device build uses
 * port/mesa_config.h directly. */
#include <stdio.h>
#include <stdint.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <time.h>
#include "mesa_config.h"
#ifndef HAVE_SYSCONF
#define HAVE_SYSCONF 1
#endif
#if defined(__clang__)
#undef HAVE___BUILTIN_ADD_OVERFLOW_P
#undef HAVE___BUILTIN_SUB_OVERFLOW_P
#endif
#if defined(__APPLE__)
#ifdef __cplusplus
extern "C" {
#endif
int pthread_getcpuclockid(pthread_t thread, clockid_t *clock_id);
#ifdef __cplusplus
}
#endif
#endif