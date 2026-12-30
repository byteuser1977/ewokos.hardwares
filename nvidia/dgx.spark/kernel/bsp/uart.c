#include <dev/uart.h>
#include <kernel/hw_info.h>
#include <mm/mmu.h>
#include <stdint.h>
#include "hw_arch.h"

/*
 * Kernel console on the GB10 8250-compatible UART (0x16A00000, MMIO32 /
 * reg-shift=2).  Firmware (UEFI/SPCR console) leaves it clocked and
 * programmed at 921600 8N1; the kernel only drives TX, polled and bounded.
 */

int32_t uart_dev_init(uint32_t baud) {
    (void)baud;
    /* Kernel logs stay on kout()/SPARK.LOG only: the GOP framebuffer is
     * owned by user-space fbdisplayd/X so the desktop starts clean. */
    static int boot_console_done = 0;
    if (!boot_console_done) {
        boot_console_done = 1;
        /* Route diagnostics through kout from here on so the boot summary
         * and PCIe probe are captured in the kernel log ring. */
        dgx_dbg_to_kout = 1;
        dgx_print_summary();
        /* ECAM/GIC/FB are mapped by arch_vm() now: run the PCIe network
         * probe and publish its result before user space starts. */
        dgx_pci_probe_init();
    }
    return 0;
}

int32_t uart_write(const void* data, uint32_t size) {
    /* Raw sink: kout() has already appended the text to the log ring. */
    dgx_dbg_write_raw((const char*)data, size);
    return (int32_t)size;
}
