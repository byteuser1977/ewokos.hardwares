#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <ewoksys/vfs.h>
#include <ewoksys/vdevice.h>
#include <ewoksys/charbuf.h>
#include <ewoksys/mmio.h>
#include <ewoksys/proc.h>
#include <ewoksys/ipc.h>
#include <ewoksys/interrupt.h>
#include <ewoksys/klog.h>
#include <pthread.h>
#include <sysinfo.h>
#include <apple_m4_platform.h>
#include <ewoksys/syscall.h>
#include "../../../kernel/bsp/fb_font.h"

/* memory mapping for the serial port */
#define QEMU_UART_WIN_OFF 0x01000000u /* PL011 0x09000000 - mmio phy base 0x08000000 */
#define UART0 (_mmio_base+QEMU_UART_WIN_OFF)
/* serial port register offsets */
#define UART_DATA       0x00
#define UART_FLAGS      0x18
#define UART_LCR        0x2C
#define UART_CR         0x30
#define UART_IMASK      0x38
#define UART_ICLR     	0x44

#define UART_INT_ENABLE  0x0e
#define UART_INT_TARGET  0x0f
#define UART_INT_CLEAR   0x11

/* serial port bitmasks */
#define UART_RECEIVE  0x10
#define UART_TRANSMIT 0x20
/* PL011 IMSC bits: RX = bit4, TX = bit5 */
#define UART_RX_IM    0x10
#define UART_TX_IM    0x20

static void uart_init(){
    //enable fifo
    put32(UART0 + UART_LCR, 0x10);
    //enable interrupt
    put32(UART0 + UART_IMASK, UART_RX_IM);
    //enable uart
    put32(UART0 + UART_CR, 0x301);
}

static charbuf_t *_buffer;
static charbuf_t *_txbuf;

/* ---- real-hardware simple-framebuffer console ---- */
#define FB_VA_BASE      0x54000000UL
#define FB_BG           0xff101010u
#define FB_FG           0xffe8e8e8u

static int _fb_mode;
static volatile uint8_t *_fb;
static volatile apple_m4_scratch_t* _scratch;
static uint32_t _fb_w, _fb_h, _fb_pitch, _fb_bpp, _fb_bytes;
static uint32_t _fb_scale, _fb_cols, _fb_rows, _fb_cx, _fb_cy;
static uint32_t _fb_fmt, _fb_rmask, _fb_gmask, _fb_bmask;
static int _keyb_fd = -1;

static inline volatile uint8_t* fb_row(uint32_t y) {
    return _fb + (uint64_t)y * _fb_pitch;
}

static inline uint16_t fb_rgb565(uint32_t c) {
    return (uint16_t)(((c >> 8) & 0xf800u) | ((c >> 5) & 0x07e0u) |
            ((c >> 3) & 0x001fu));
}

static uint32_t fb_mask_channel(uint32_t v, uint32_t mask) {
    if (mask == 0)
        return 0;
    uint32_t shift = 0;
    while (shift < 32 && ((mask >> shift) & 1u) == 0)
        shift++;
    uint32_t width = 0;
    while (width < 32 && ((mask >> (shift + width)) & 1u))
        width++;
    if (width == 0)
        return 0;
    uint32_t max = width >= 32 ? 0xffffffffu : ((1u << width) - 1u);
    uint32_t out = width >= 8 ? ((v * max + 127u) / 255u)
                              : (v >> (8 - width));
    return (out << shift) & mask;
}

static uint32_t fb_native_rgb(uint32_t c) {
    uint32_t r = (c >> 16) & 0xffu;
    uint32_t g = (c >> 8) & 0xffu;
    uint32_t b = c & 0xffu;
    if (_fb_fmt == APPLE_M4_FB_FMT_W30R) {
        /* DCP FMT_w30r is XRGB2101010: R=[29:20], G=[19:10], B=[9:0]. */
        return (r << 22) | (g << 12) | (b << 2);
    }
    if (_fb_fmt == 0) /* UEFI PixelRedGreenBlueReserved */
        return r | (g << 8) | (b << 16);
    if (_fb_fmt == 2 && (_fb_rmask | _fb_gmask | _fb_bmask))
        return fb_mask_channel(r, _fb_rmask) |
               fb_mask_channel(g, _fb_gmask) |
               fb_mask_channel(b, _fb_bmask);
    return c; /* PixelBlueGreenRedReserved / x8r8g8b8 */
}

static inline void fb_store(volatile uint8_t* p, uint32_t c) {
    if (_fb_bytes == 4)
        *(volatile uint32_t*)p = fb_native_rgb(c);
    else if (_fb_bytes == 2)
        *(volatile uint16_t*)p = fb_rgb565(c);
    else {
        uint32_t n = fb_native_rgb(c);
        p[0] = (uint8_t)n;
        p[1] = (uint8_t)(n >> 8);
        p[2] = (uint8_t)(n >> 16);
    }
}

static void fb_fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t c) {
    for (uint32_t yy = 0; yy < h && y + yy < _fb_h; yy++) {
        volatile uint8_t* p = fb_row(y + yy) + (uint64_t)x * _fb_bytes;
        for (uint32_t xx = 0; xx < w && x + xx < _fb_w; xx++)
            fb_store(p + (uint64_t)xx * _fb_bytes, c);
    }
}

static void fb_glyph(uint32_t col, uint32_t row, char ch, uint32_t color) {
    unsigned char c = (unsigned char)ch;
    if (c < 32 || c > 126)
        c = '.';
    const uint8_t* g = apple_m4_font_8x16[c - 32];
    uint32_t x0 = col * 8 * _fb_scale;
    uint32_t y0 = row * 16 * _fb_scale;
    for (uint32_t gy = 0; gy < 16; gy++) {
        for (uint32_t gx = 0; gx < 8; gx++) {
            uint32_t v = (g[gy] & (0x80u >> gx)) ? color : FB_BG;
            if (_fb_scale == 1)
                fb_store(fb_row(y0 + gy) + (uint64_t)(x0 + gx) * _fb_bytes, v);
            else
                fb_fill_rect(x0 + gx * 2, y0 + gy * 2, 2, 2, v);
        }
    }
}

static void fb_cursor(int show) {
    uint32_t x = _fb_cx * 8 * _fb_scale;
    uint32_t y = (_fb_cy * 16 + 14) * _fb_scale;
    fb_fill_rect(x, y, 8 * _fb_scale, 2 * _fb_scale, show ? FB_FG : FB_BG);
}

static void fb_wrap(void) {
    fb_fill_rect(0, 0, _fb_w, _fb_h, FB_BG);
    _fb_cx = 0;
    _fb_cy = 0;
}

static void fb_clear_range(uint32_t row, uint32_t x0, uint32_t x1) {
    if (row >= _fb_rows || x0 >= _fb_cols)
        return;
    if (x1 > _fb_cols)
        x1 = _fb_cols;
    if (x0 >= x1)
        return;
    fb_fill_rect(x0 * 8 * _fb_scale, row * 16 * _fb_scale,
            (x1 - x0) * 8 * _fb_scale, 16 * _fb_scale, FB_BG);
}

static void fb_erase_display(int mode) {
    if (mode == 2 || mode == 3) {
        fb_wrap();
        return;
    }
    if (mode == 0) {
        fb_clear_range(_fb_cy, _fb_cx, _fb_cols);
        for (uint32_t r = _fb_cy + 1; r < _fb_rows; r++)
            fb_clear_range(r, 0, _fb_cols);
    } else if (mode == 1) {
        for (uint32_t r = 0; r < _fb_cy; r++)
            fb_clear_range(r, 0, _fb_cols);
        fb_clear_range(_fb_cy, 0, _fb_cx + 1);
    }
}

static void fb_erase_line(int mode) {
    if (mode == 2)
        fb_clear_range(_fb_cy, 0, _fb_cols);
    else if (mode == 1)
        fb_clear_range(_fb_cy, 0, _fb_cx + 1);
    else
        fb_clear_range(_fb_cy, _fb_cx, _fb_cols);
}

static void fb_put_char(char c) {
    if (c == '\n') {
        _fb_cx = 0;
        _fb_cy++;
    } else if (c == '\r') {
        _fb_cx = 0;
    } else if (c == '\b') {
        if (_fb_cx > 0) _fb_cx--;
    } else if (c == '\t') {
        uint32_t n = 4 - (_fb_cx & 3);
        for (uint32_t k = 0; k < n; k++) {
            fb_glyph(_fb_cx, _fb_cy, ' ', FB_FG);
            if (++_fb_cx >= _fb_cols) { _fb_cx = 0; _fb_cy++; }
        }
    } else if ((unsigned char)c >= 32 && (unsigned char)c != 127) {
        fb_glyph(_fb_cx, _fb_cy, c, FB_FG);
        if (++_fb_cx >= _fb_cols) {
            _fb_cx = 0;
            _fb_cy++;
        }
    }
    if (_fb_cy >= _fb_rows)
        fb_wrap();
}

static void fb_write_buf(const char* s, uint32_t len) {
    if (len == 0 || _fb == NULL)
        return;
    /* Minimal ANSI/VT100 state kept across write batches (login/shell emit
     * clear-screen, cursor home and line erase sequences). */
    static int state, cur, count, priv;
    static int params[4];
    fb_cursor(0);
    for (uint32_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (state == 1) { /* after ESC */
            if (c == '[') { state = 2; cur = 0; count = 0; priv = 0; }
            else if (c == ']') { state = 3; }
            else if (c == '(' || c == ')') { state = 4; }
            else state = 0;
            continue;
        }
        if (state == 2) { /* CSI */
            if (c >= '0' && c <= '9') {
                cur = cur < 10000 ? cur * 10 + (c - '0') : cur;
                continue;
            }
            if (c == ';') {
                if (count < 4) params[count++] = cur;
                cur = 0;
                continue;
            }
            if (c == '?') { priv = 1; continue; }
            if (c >= 0x40 && c <= 0x7e) {
                if (count < 4) params[count++] = cur;
                int p0 = count > 0 && params[0] ? params[0] : 1;
                int p1 = count > 1 && params[1] ? params[1] : 1;
                if (!priv) {
                    switch (c) {
                    case 'H': case 'f':
                        _fb_cy = (uint32_t)(p0 - 1);
                        _fb_cx = (uint32_t)(p1 - 1);
                        if (_fb_cy >= _fb_rows) _fb_cy = _fb_rows - 1;
                        if (_fb_cx >= _fb_cols) _fb_cx = _fb_cols - 1;
                        break;
                    case 'J':
                        fb_erase_display(count > 0 ? params[0] : 0);
                        break;
                    case 'K':
                        fb_erase_line(count > 0 ? params[0] : 0);
                        break;
                    case 'A':
                        _fb_cy = (uint32_t)((int)_fb_cy - p0 < 0 ? 0 : (int)_fb_cy - p0);
                        break;
                    case 'B':
                        _fb_cy += (uint32_t)p0;
                        if (_fb_cy >= _fb_rows) _fb_cy = _fb_rows - 1;
                        break;
                    case 'C':
                        _fb_cx += (uint32_t)p0;
                        if (_fb_cx >= _fb_cols) _fb_cx = _fb_cols - 1;
                        break;
                    case 'D':
                        _fb_cx = (uint32_t)((int)_fb_cx - p0 < 0 ? 0 : (int)_fb_cx - p0);
                        break;
                    case 'G':
                        _fb_cx = (uint32_t)(p0 - 1);
                        if (_fb_cx >= _fb_cols) _fb_cx = _fb_cols - 1;
                        break;
                    case 'd':
                        _fb_cy = (uint32_t)(p0 - 1);
                        if (_fb_cy >= _fb_rows) _fb_cy = _fb_rows - 1;
                        break;
                    default:
                        break;
                    }
                }
                state = 0;
            }
            continue;
        }
        if (state == 3) { /* OSC until BEL or ESC \ */
            if (c == 0x07) state = 0;
            else if (c == 0x1b) state = 1;
            continue;
        }
        if (state == 4) { state = 0; continue; }
        if (c == 0x1b) { state = 1; continue; }
        fb_put_char((char)c);
    }
    fb_cursor(1);
    __asm__ volatile("dsb sy" ::: "memory");
    static int logged;
    if (logged < 4) {
        logged++;
        slog("ttyd: fb_write len=%u pos=%u,%u state=%d\n",
                len, _fb_cx, _fb_cy, state);
    }
}

static int fb_init(const apple_m4_fb_info_t* f) {
    if (!f || f->phy_base == 0 || f->width == 0 || f->height == 0 ||
            f->pitch == 0 || f->bpp < 16 || f->bpp > 32)
        return -1;
    _fb_w = f->width;
    _fb_h = f->height;
    _fb_pitch = f->pitch;
    _fb_bpp = f->bpp;
    _fb_bytes = _fb_bpp / 8;
    _fb_fmt = f->format;
    _fb_rmask = f->red_mask;
    _fb_gmask = f->green_mask;
    _fb_bmask = f->blue_mask;
    _fb_scale = (_fb_w >= 1600) ? 2 : 1;
    _fb_cols = _fb_w / (8 * _fb_scale);
    _fb_rows = _fb_h / (16 * _fb_scale);
    if (_fb_cols == 0 || _fb_rows == 0)
        return -1;
    uint64_t off = f->phy_base & 0x3fffull;
    uint64_t pbase = f->phy_base - off;
    uint32_t raw = f->pitch * f->height;
    uint32_t map_size = (raw + (uint32_t)off + 0x3fffu) & ~0x3fffu;
    ewokos_addr_t r = syscall3(SYS_MEM_MAP_WC, FB_VA_BASE,
            (ewokos_addr_t)pbase, (ewokos_addr_t)map_size);
    if (r != (ewokos_addr_t)FB_VA_BASE) {
        r = syscall3(SYS_MEM_MAP_NOCACHE, FB_VA_BASE,
                (ewokos_addr_t)pbase, (ewokos_addr_t)map_size);
        if (r != (ewokos_addr_t)FB_VA_BASE) {
            slog("ttyd: framebuffer map failed\n");
            return -1;
        }
    }
    _fb = (volatile uint8_t*)(uintptr_t)(FB_VA_BASE + off);
    if (_scratch) {
        _scratch->fb_owner = 1;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    fb_wrap();
    slog("ttyd: claimed framebuffer console\n");
    slog("ttyd: framebuffer console %ux%u pitch=%u bpp=%u scale=%u\n",
            _fb_w, _fb_h, _fb_pitch, _fb_bpp, _fb_scale);
    fb_write_buf("\n--- EwokOS M4 framebuffer console ---\n",
            strlen("\n--- EwokOS M4 framebuffer console ---\n"));
    return 0;
}

static void keyb_poll(vdevice_t* dev) {
    if (_keyb_fd < 0)
        _keyb_fd = open("/dev/keyb0", O_RDONLY);
    if (_keyb_fd < 0)
        return;
    char kb[32];
    int n = read(_keyb_fd, kb, sizeof(kb));
    if (n <= 0)
        return;
    for (int i = 0; i < n; i++)
        charbuf_push(_buffer, kb[i], true);
    vfs_wakeup(dev->mnt_info.node, VFS_EVT_RD);
}

static pthread_mutex_t _tx_lock = PTHREAD_MUTEX_INITIALIZER;
/* Single-context vdevice: the IPC write handler and loop_step never run
 * concurrently, so the ring needs no lock. Keeping loop_step on the main
 * context (non-threaded) with a bounded batch avoids both IPC-dispatch
 * starvation and scheduler yield-storms. */

/* IPC-context write: stage into the ring and return immediately. SYSTEM
 * STABILITY GUARANTEE: when the ring is full (UART slower than producers, or a
 * broken/slow drain) we DROP the overflow and still report the write accepted,
 * exactly like a real tty overflow. Writers are NEVER parked on the console,
 * so no amount of tty misbehavior can hang the shell or any other process. */
static int32_t uart_write(const void* data, uint32_t size) {
    pthread_mutex_lock(&_tx_lock);
    uint32_t i;
    for(i=0; i<size; i++) {
        char c = ((char*)data)[i];
        if(c == '\r')
            c = '\n';
        if(_txbuf->size < _txbuf->buf_size)
            charbuf_push(_txbuf, c, false);
        /* else: drop overflow byte, never block the writer */
    }
    pthread_mutex_unlock(&_tx_lock);
    return (int32_t)size;
}

/* Main-loop drain: copy a small batch out of the ring, then feed the UART with
 * a bounded pure-MMIO poll (no sched_yield). The bounded batch returns to the
 * device loop promptly so IPC dispatch is never starved. */
static int tty_loop_step(vdevice_t* dev, void* p) {
    (void)p;
    char batch[256];
    int n = 0;
    pthread_mutex_lock(&_tx_lock);
    if(_fb_mode) {
        while(n < (int)sizeof(batch) && charbuf_pop(_txbuf, &batch[n]) == 0)
            n++;
    } else {
        while(n < 64 && charbuf_pop(_txbuf, &batch[n]) == 0)
            n++;
    }
    int space = (_txbuf->size < _txbuf->buf_size);
    pthread_mutex_unlock(&_tx_lock);

    if(_fb_mode) {
        if(n > 0)
            fb_write_buf(batch, (uint32_t)n);
        keyb_poll(dev);
    } else {
        for(int i = 0; i < n; i++) {
            uint32_t spins = 0;
            while(get32(UART0 + UART_FLAGS) & UART_TRANSMIT) {
                proc_block_timeout(0, 200);
                if(++spins > 1000)
                    break;
            }
            put32(UART0 + UART_DATA, batch[i]);
        }
    }
    if(n && space)
        vfs_wakeup(dev->mnt_info.node, VFS_EVT_WR);
    if(n == 0)
        proc_block_timeout(0, 1000);
    return 0;
}

static int tty_read(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
        void* buf, int size, off_t offset, void* p) {
    (void)dev;
    (void)fd;
    (void)from_pid;
    (void)offset;
    (void)size;
    (void)p;

    int i;
    for(i = 0; i < size; i++){
        int res = charbuf_pop(_buffer, buf + i);
        if(res != 0)
            break;
    }

    return (i==0)?VFS_ERR_RETRY:i;
}

static uint32_t tty_check_poll_events(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info, void* p) {
    (void)dev;
    (void)fd;
    (void)from_pid;
    (void)info;
    (void)p;

    if(!charbuf_is_empty(_buffer))
        return VFS_EVT_RD;
    return 0;
}

static int _console_writer_logged;

static int tty_write(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
        const void* buf, int size, off_t offset, void* p) {
    (void)dev;
    (void)fd;
    (void)info;
    (void)from_pid;
    (void)offset;
    (void)p;
    if(!_console_writer_logged && size > 0) {
        _console_writer_logged = 1;
        slog("ttyd: first console write pid=%d size=%d\n", from_pid, size);
    }
    return uart_write(buf, size);
}

static void interrupt_handle(uint32_t interrupt, ewokos_addr_t p) {
        vdevice_t* dev = (vdevice_t*)p;
    int rx = 0;
    put32(UART0 + UART_ICLR, 0x7FF);
    while(!(get32(UART0 + UART_FLAGS) & 0x10)){
        charbuf_push(_buffer,  get32(UART0+UART_DATA), true);
        rx++;
    }

    if(rx){
        vfs_wakeup(dev->mnt_info.node, VFS_EVT_RD);
    }	

    return;
}

#define SCRATCH_VA      0x5a000000UL

static int fb_geom_from_scratch(apple_m4_fb_info_t* f) {
#ifndef APPLE_M4_QEMU_TEST
    if (syscall3(SYS_MEM_MAP, (ewokos_addr_t)SCRATCH_VA,
            (ewokos_addr_t)APPLE_M4_SCRATCH_PHYS,
            (ewokos_addr_t)APPLE_M4_SCRATCH_SIZE) != (ewokos_addr_t)SCRATCH_VA)
        return -1;
    volatile apple_m4_scratch_t* s =
        (volatile apple_m4_scratch_t*)(uintptr_t)SCRATCH_VA;
    _scratch = s;
    if (s->fb_magic != APPLE_M4_FB_GEOM_MAGIC)
        return -1;
    uint32_t w = s->fb_w, h = s->fb_h, pitch = s->fb_pitch, bpp = s->fb_bpp;
    if (w < 320 || h < 128 || pitch < w * 4 || bpp != 32)
        return -1;
    f->width = w;
    f->height = h;
    f->pitch = pitch;
    f->bpp = bpp;
    f->format = s->fb_format;
    f->red_mask = f->green_mask = f->blue_mask = 0;
    return 0;
#else
    (void)f;
    return -1;
#endif
}

int main(int argc, char** argv) {
    const char* mnt_point = argc > 1 ? argv[1]: "/dev/tty0";
    sys_info_t si;
    int real_fb = 0;
    if (sys_get_sys_info(&si) == 0) {
        const apple_m4_platform_data_t* pd =
            (const apple_m4_platform_data_t*)si.platform_data;
        if (pd != NULL && pd->fb.phy_base != 0) {
            real_fb = 1;
            apple_m4_fb_info_t fb = pd->fb;
            if (fb_geom_from_scratch(&fb) == 0)
                slog("ttyd: displayd fb geometry %ux%u pitch=%u fmt=0x%x\n",
                        fb.width, fb.height, fb.pitch, fb.format);
            _fb_mode = fb_init(&fb) == 0;
            if (!_fb_mode) {
                slog("ttyd: real framebuffer init failed, not touching PL011\n");
                return -1;
            }
        }
    }
    (void)real_fb;
    _buffer = charbuf_new(0);
    _txbuf = charbuf_new(65536);
    if (!_fb_mode) {
        if(mmio_map_offset(QEMU_UART_WIN_OFF, 0x1000) == 0) {
            slog("ttyd: mmio_map_offset failed\n");
            return -1;
        }
        uart_init();
        slog("ttyd: PL011 serial console ready\n");
    }

    vdevice_t dev;
    memset(&dev, 0, sizeof(vdevice_t));
    strcpy(dev.desc, "tty");
    dev.read = tty_read;
    dev.write = tty_write;
    dev.check_poll_events = tty_check_poll_events;
    dev.loop_step = tty_loop_step;
    dev.loop_step_threaded = true;

    if (!_fb_mode) {
        interrupt_handler_t handler;
        handler.data = (ewokos_addr_t)&dev;
        handler.handler = interrupt_handle;
        sys_interrupt_setup(33, &handler);
    }

    device_run(&dev, mnt_point, FS_TYPE_CHAR, 0666, false);
    charbuf_free(_buffer);
    return 0;
}
