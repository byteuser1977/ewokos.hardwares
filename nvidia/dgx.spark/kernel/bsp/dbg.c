#include <mm/mmu.h>
#include <stdint.h>
#include <kprintf.h>
#include <kstring.h>
#include "hw_arch.h"

/*
 * Raw 16550 debug output on the GB10 8250-compatible UART (0x16A00000,
 * reg-shift=2, 921600 8N1).  Firmware leaves it clocked and programmed for
 * the console; this driver only drives TX, with bounded waits.  The GOP
 * framebuffer is reserved for fbdisplayd/X (no kernel console mirroring).
 *
 * Once the kernel console is up, dgx_dbg output is routed through kout() so
 * bring-up diagnostics land in the 64KB kernel log ring that boot-logd
 * snapshots to SPARK.LOG.  uart_write() uses the raw path to avoid recursion.
 */

#define UART_THR    0x00
#define UART_LSR    0x14
#define LSR_THRE    (1u << 5)

int dgx_dbg_to_kout = 0;

static uint32_t uart_off(void) {
    uint64_t p = dgx_uart_phy;
    if (p >= DGX_MMIO_PHY && p + 0x100 <= DGX_MMIO_PHY + DGX_MMIO_SIZE)
        return (uint32_t)(p - DGX_MMIO_PHY);
    return DGX_UART_OFF;
}

/* Program the 8250 divisor from the SPCR clock when the resulting rate is
 * within 3% of the target (921600 8N1); otherwise leave firmware's setup. */
void dgx_uart_hw_init(void) {
    if (dgx_uart_clk < 1000000u || dgx_uart_clk > 2000000000u)
        return;
    uint32_t baud = dgx_uart_baud ? dgx_uart_baud : DGX_UART_BAUD;
    uint64_t div = ((uint64_t)dgx_uart_clk + 8ULL * baud) / (16ULL * baud);
    if (div == 0 || div > 0xFFFFULL)
        return;
    uint64_t actual = (uint64_t)dgx_uart_clk / (16ULL * div);
    if (actual * 100ULL < (uint64_t)baud * 97ULL ||
            actual * 100ULL > (uint64_t)baud * 103ULL)
        return;
    ewokos_addr_t base = MMIO_BASE + uart_off();
    put32(base + 0x0C, 0x83);           /* LCR: DLAB + 8N1 */
    put32(base + 0x00, (uint32_t)(div & 0xFF));
    put32(base + 0x04, (uint32_t)((div >> 8) & 0xFF));
    put32(base + 0x0C, 0x03);           /* LCR: 8N1 */
    put32(base + 0x08, 0x07);           /* FCR: enable + clear FIFOs */
}

static void dgx_dbg_putc_raw(char c) {
    if (dgx_serial_on) {
        ewokos_addr_t base = MMIO_BASE + uart_off();
        for (volatile uint32_t i = 0; i < 1000000; i++) {
            if (get32(base + UART_LSR) & LSR_THRE)
                break;
        }
        put32(base + UART_THR, (uint32_t)(uint8_t)c);
    }
}

void dgx_dbg_putc(char c) {
    if (dgx_dbg_to_kout) {
        kout(&c, 1);
        return;
    }
    dgx_dbg_putc_raw(c);
}

void dgx_dbg_write_raw(const char* s, uint32_t size) {
    for (uint32_t i = 0; i < size; i++) {
        if (s[i] == '\n')
            dgx_dbg_putc_raw('\r');
        dgx_dbg_putc_raw(s[i]);
    }
}

void dgx_dbg_write(const char* s, uint32_t size) {
    if (dgx_dbg_to_kout) {
        kout(s, size);
        return;
    }
    dgx_dbg_write_raw(s, size);
}

void dgx_dbg_puts(const char* s) {
    if (dgx_dbg_to_kout) {
        kout(s, (uint32_t)strlen(s));
        return;
    }
    while (*s) {
        if (*s == '\n')
            dgx_dbg_putc_raw('\r');
        dgx_dbg_putc_raw(*s++);
    }
}

void dgx_dbg_hex(uint64_t v) {
    static const char h[] = "0123456789abcdef";
    char buf[20];
    int i = 0;
    buf[i++] = '0';
    buf[i++] = 'x';
    for (int shift = 60; shift >= 0; shift -= 4)
        buf[i++] = h[(v >> shift) & 0xF];
    buf[i] = 0;
    dgx_dbg_puts(buf);
}

void dgx_dbg_dec(uint64_t v) {
    char buf[24];
    int i = (int)sizeof(buf) - 1;
    buf[i] = 0;
    if (v == 0)
        buf[--i] = '0';
    while (v > 0 && i > 0) {
        buf[--i] = (char)('0' + (v % 10));
        v /= 10;
    }
    dgx_dbg_puts(&buf[i]);
}
