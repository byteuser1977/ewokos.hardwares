#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>
#include <dgx_spark.h>
#include <dgx_diag.h>

int main(int argc, char** argv) {
    dgx_nvme_smart_t s;
    ewokos_addr_t r;
    (void)argc; (void)argv;
    memset(&s, 0, sizeof(s));
    r = syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_NVME_SMART,
            (ewokos_addr_t)&s, sizeof(s));
    if (r != 0) {
        dgx_out("nvmesmart: op failed r=0x%llx\n", (unsigned long long)r);
        return 1;
    }
    dgx_out("nvmesmart: present=%d model=[%s] serial=[%s] temp_k=%d temp_c=%d "
         "pct_used=%u crit=%u spare=%u/%u data_read=%llu data_written=%llu "
         "power_cycles=%llu power_hours=%llu unsafe=%llu media_err=%llu errlog=%llu\n",
            s.present, s.model, s.serial, s.temp_k, s.temp_k - 273,
            (unsigned)s.pct_used, (unsigned)s.crit_warn,
            (unsigned)s.avail_spare, (unsigned)s.spare_thresh,
            (unsigned long long)s.data_units_read,
            (unsigned long long)s.data_units_written,
            (unsigned long long)s.power_cycles,
            (unsigned long long)s.power_on_hours,
            (unsigned long long)s.unsafe_shutdowns,
            (unsigned long long)s.media_errors,
            (unsigned long long)s.error_log_entries);
    return 0;
}
