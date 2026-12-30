#ifndef __LOG_H__
#define __LOG_H__

#include <ewoksys/klog.h>
#include <ewoksys/proc.h>
#include <ewoksys/kernel_tic.h>

#define usleep	        usleep
#define get_timer(x)    (kernel_tic_ms(0) - (x))

void log_init(void);
void brcm_log(const char *format, ...);
/* Verbose per-frame data-path logs: disabled by default so network traffic
 * does not flood the kout/log ring or the console; set brcm_log_debug=1 to
 * enable them for driver debugging. */
extern int brcm_log_debug;
#define brcm_dbg(...) do { if (brcm_log_debug) brcm_log(__VA_ARGS__); } while (0)
char* brcm_get_log(void);
void brcm_log_set_file(const char *path);
void brcm_log_flush(void);
#endif
