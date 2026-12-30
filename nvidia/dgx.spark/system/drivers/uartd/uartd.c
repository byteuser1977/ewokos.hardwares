#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <stdint.h>
#include <ewoksys/vfs.h>
#include <sysinfo.h>
#include <ewoksys/syscall.h>
#include <ewoksys/vdevice.h>
#include <ewoksys/charbuf.h>
#include <ewoksys/proc.h>
#include <ewoksys/ipc.h>
#include <ewoksys/klog.h>

/*
 * DGX Spark serial console: 8250-compatible MMIO UART at 0x16A00000
 * (ACPI SPCR/DBG2; reg-shift=2, 921600 8N1).  Firmware leaves it clocked
 * and programmed; this driver only drives TX/RX.
 *
 * The kernel publishes the UART MMIO window as sysinfo.mmio (0x16000000,
 * 16MB); the UART sits at offset 0xA00000 inside it.  On real hardware the
 * UART has no externally accessible header - the HDMI GOP framebuffer is
 * the primary bring-up display; this driver works once a test point is wired.
 */

#define UART_OFF 0x00A00000

#define UART_RBR_THR 0x00
#define UART_IER     0x04
#define UART_FCR     0x08
#define UART_LSR     0x14
#define UART_SCR     0x1c
#define UART_LSR_DR   0x01
#define UART_LSR_THRE 0x20
#define UART_IIR_FIFO_EN 0x40
/* FCR: ENABLE_FIFO | CLEAR_RCVR | CLEAR_XMIT | R_TRIG_11 | TX_TRIG_16B,
 * with DMA_SELECT (bit3) cleared so RX lands in RBR for PIO polling. */
#define UART_FCR_RX_PIO_INIT 0xC7

static charbuf_t* _RxBuf;
static ewokos_addr_t _uart;

static inline uint32_t rd(uint32_t off) {
    return *(volatile uint32_t*)(uintptr_t)(_uart + off);
}

static inline void wr(uint32_t off, uint32_t v) {
    *(volatile uint32_t*)(uintptr_t)(_uart + off) = v;
}

static int uart_read(vdevice_t* dev, int fd, int from_pid, fsinfo_t* node,
        void* buf, int size, off_t offset, void* p) {
    (void)dev; (void)fd; (void)from_pid; (void)offset; (void)node;
    (void)size; (void)p;

    int i;
    for (i = 0; i < size; i++) {
        if (charbuf_pop(_RxBuf, (char*)buf + i) != 0)
            break;
    }
    return (i == 0) ? VFS_ERR_RETRY : i;
}

static void uart_putc(char c) {
    for (int i = 0; i < 100000; i++) {
        if (rd(UART_LSR) & UART_LSR_THRE)
            break;
    }
    wr(UART_RBR_THR, (uint8_t)c);
}

static int uart_write(vdevice_t* dev, int fd, int from_pid, fsinfo_t* node,
        const void* buf, int size, off_t offset, void* p) {
    (void)dev; (void)fd; (void)from_pid; (void)node; (void)offset; (void)p;

    const char* s = (const char*)buf;
    for (int i = 0; i < size; i++) {
        if (s[i] == '\n')
            uart_putc('\r');
        uart_putc(s[i]);
    }
    return size;
}

static int uart_check_poll_events(vdevice_t* dev, int fd, int from_pid,
        fsinfo_t* node, void* p) {
    (void)dev; (void)fd; (void)from_pid; (void)node; (void)p;
    if (!charbuf_is_empty(_RxBuf))
        return VFS_EVT_RD;
    return 0;
}

static int loop(vdevice_t* dev, void* p) {
    (void)p;

    if ((rd(UART_LSR) & UART_LSR_DR) == 0) {
        /* 921600 baud fills a 32-byte RX FIFO in ~0.35ms; poll at 100us so
         * bursty input never overruns (115200 on Orin could afford 1ms). */
        usleep(100);
        return 0;
    }

    int push = 0;
    ipc_disable();
    for (int i = 0; i < 64 && (rd(UART_LSR) & UART_LSR_DR); i++) {
        char c = (char)(rd(UART_RBR_THR) & 0xFF);
        charbuf_push(_RxBuf, c, true);
        push = 1;
    }
    ipc_enable();

    if (push)
        vfs_wakeup(dev->mnt_info.node, VFS_EVT_RD);
    return 0;
}

static void uart_rx_init(void) {
    wr(UART_FCR, UART_FCR_RX_PIO_INIT);
    rd(UART_SCR);
    for (int i = 0; i < 100; i++) {
        if (rd(UART_FCR) & UART_IIR_FIFO_EN)
            break;
        usleep(10);
    }
    wr(UART_IER, 0x01); /* RDI */
}

int main(int argc, char** argv) {
    const char* mnt_point = argc > 1 ? argv[1] : "/dev/tty0";

    sys_info_t sysinfo;
    sys_get_sys_info(&sysinfo);
    ewokos_addr_t mapped = syscall3(SYS_MEM_MAP,
            (ewokos_addr_t)sysinfo.mmio.v_base,
            (ewokos_addr_t)sysinfo.mmio.phy_base,
            (ewokos_addr_t)sysinfo.mmio.size);
    if (mapped != (ewokos_addr_t)sysinfo.mmio.v_base) {
        klog("dgx uartd: MMIO map failed\n");
        return -1;
    }
    _uart = sysinfo.mmio.v_base + UART_OFF;
    uart_rx_init();

    vdevice_t dev;
    memset(&dev, 0, sizeof(vdevice_t));
    strcpy(dev.desc, "dgx_spark_uart");

    _RxBuf = charbuf_new(0);
    if (_RxBuf == NULL)
        return -1;
    dev.read = uart_read;
    dev.write = uart_write;
    dev.loop_step = loop;
    dev.check_poll_events = uart_check_poll_events;

    device_run(&dev, mnt_point, FS_TYPE_CHAR, 0666, false);

    charbuf_free(_RxBuf);
    return 0;
}
