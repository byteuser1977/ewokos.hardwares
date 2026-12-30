#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <ewoksys/syscall.h>
#include <ewoksys/sys.h>
#include <sysinfo.h>
#include <dgx_diag.h>

int main(void) {
    sys_info_t info;
    sys_state_t st;
    struct stat sb;
    for (int i = 0; i < 100; i++) {
        if (stat("/dev/gpu", &sb) == 0)
            break;
        usleep(100000);
    }
    memset(&info, 0, sizeof(info));
    memset(&st, 0, sizeof(st));
    sys_get_sys_info(&info);
    syscall1(SYS_GET_SYS_STATE, (ewokos_addr_t)&st);
    dgx_out("memchk: usable=%llu free=%llu kfree=%llu shared=%llu "
            "dma_used=%llu free_1k=%llu allocable_ram=%llu kernel_ram=%llu "
            "cores=%u max_task=%u page=%u\n",
            (unsigned long long)info.total_usable_mem_size,
            (unsigned long long)st.mem.free,
            (unsigned long long)st.mem.kfree,
            (unsigned long long)st.mem.shared,
            (unsigned long long)st.dma_used,
            (unsigned long long)st.free_1k,
            (unsigned long long)st.allocable_ram,
            (unsigned long long)st.kernel_ram,
            (unsigned)info.cores, (unsigned)info.max_task_num,
            (unsigned)info.page_size);
    return 0;
}
