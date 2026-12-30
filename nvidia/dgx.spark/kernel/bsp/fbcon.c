#include <stdint.h>
#include <mm/mmu.h>
#include "hw_arch.h"

/* 8x16 ASCII 0x20-0x7E bitmap font shared with the x86 UEFI port. */
#include "fb_font.h"

/*
 * Minimal GOP linear framebuffer text console.  The DGX Spark has no
 * physically accessible debug UART (NVIDIA does not expose one), so the
 * kernel mirrors its bring-up log onto the HDMI/UEFI scan-out framebuffer.
 * Rendering uses only symmetric greys, so RGB/BGR pixel order does not matter.
 */

#define GLYPH_W 8
#define GLYPH_H 16
#define FG_32   0x00e0e0e0u
#define BG_32   0x00000000u

static volatile uint8_t* _fb;
static uint32_t _w, _h, _pitch, _bytes;
static uint32_t _scale, _cols, _rows, _cx, _cy;
static int _active;

static inline volatile uint8_t* row_ptr(uint32_t y) {
    return _fb + (uint64_t)y * _pitch;
}

static inline void store_px(volatile uint8_t* p, int fg) {
    if (_bytes == 4) {
        *(volatile uint32_t*)p = fg ? FG_32 : BG_32;
    } else if (_bytes == 2) {
        *(volatile uint16_t*)p = fg ? 0xFFFFu : 0x0000u;
    } else {
        uint8_t v = fg ? 0xE0u : 0x00u;
        p[0] = v; p[1] = v; p[2] = v;
    }
}

static void fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, int fg) {
    if (x + w > _w) w = _w - x;
    if (y + h > _h) h = _h - y;
    for (uint32_t yy = 0; yy < h; yy++) {
        volatile uint8_t* p = row_ptr(y + yy) + (uint64_t)x * _bytes;
        for (uint32_t xx = 0; xx < w; xx++)
            store_px(p + (uint64_t)xx * _bytes, fg);
    }
}

static void clear_screen(void) {
    for (uint32_t y = 0; y < _h; y++)
        fill_rect(0, y, _w, 1, 0);
}

static void scroll(void) {
    uint32_t lines = GLYPH_H * _scale;
    uint32_t copy = _rows * lines;
    if (copy > _h)
        copy = _h;
    uint32_t keep = _h - lines;
    for (uint32_t y = 0; y < keep; y++) {
        volatile uint8_t* dst = row_ptr(y);
        const volatile uint8_t* src = row_ptr(y + lines);
        uint32_t i = 0;
        for (; i + 4 <= _pitch; i += 4)
            *(volatile uint32_t*)(dst + i) = *(const volatile uint32_t*)(src + i);
        for (; i < _pitch; i++)
            dst[i] = src[i];
    }
    fill_rect(0, keep, _w, lines, 0);
    (void)copy;
}

static void draw_glyph(uint32_t col, uint32_t row, char c) {
    if (c < 0x20 || c > 0x7e)
        c = '.';
    const uint8_t* g = fb_font[c - 0x20];
    uint32_t x0 = col * GLYPH_W * _scale;
    uint32_t y0 = row * GLYPH_H * _scale;
    for (uint32_t ry = 0; ry < GLYPH_H; ry++) {
        uint8_t bits = g[ry];
        for (uint32_t rx = 0; rx < GLYPH_W; rx++) {
            int fg = (bits & (0x80 >> rx)) ? 1 : 0;
            if (_scale == 1)
                store_px(row_ptr(y0 + ry) + (uint64_t)(x0 + rx) * _bytes, fg);
            else
                fill_rect(x0 + rx * 2, y0 + ry * 2, 2, 2, fg);
        }
    }
}

void dgx_fbcon_putc(char c) {
    if (!_active)
        return;
    if (c == '\r') {
        _cx = 0;
    } else if (c == '\n') {
        _cx = 0;
        _cy++;
        if (_cy >= _rows) {
            scroll();
            _cy = _rows - 1;
        }
    } else if (c == '\b') {
        if (_cx > 0) {
            _cx--;
            draw_glyph(_cx, _cy, ' ');
        }
    } else {
        draw_glyph(_cx, _cy, c);
        if (++_cx >= _cols) {
            _cx = 0;
            _cy++;
            if (_cy >= _rows) {
                scroll();
                _cy = _rows - 1;
            }
        }
    }
}

int dgx_fbcon_active(void) {
    return _active;
}

void dgx_fbcon_init(void) {
    if (_active)
        return;
    if (dgx_fb_va == 0 || dgx_fb_width == 0 || dgx_fb_height == 0 ||
            dgx_fb_pitch == 0)
        return;
    uint32_t bpp = dgx_fb_bpp;
    if (bpp != 16 && bpp != 24 && bpp != 32)
        bpp = 32;
    _fb = (volatile uint8_t*)dgx_fb_va;
    _w = dgx_fb_width;
    _h = dgx_fb_height;
    _pitch = dgx_fb_pitch;
    _bytes = bpp / 8;
    _scale = (_w >= 2560 || _h >= 1440) ? 2 : 1;
    _cols = _w / (GLYPH_W * _scale);
    _rows = _h / (GLYPH_H * _scale);
    if (_cols == 0 || _rows == 0) {
        return;
    }
    _cx = 0;
    _cy = 0;
    clear_screen();
    _active = 1;
}
