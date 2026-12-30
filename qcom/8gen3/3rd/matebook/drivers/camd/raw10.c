/* SPDX-License-Identifier: GPL-2.0-only */
/* Packed MIPI RAW10 -> unpacked little-endian RAW16, shared by the gaokun3
 * camd and its host test. */
#include "raw10.h"

#define RAW10_WIDTH 1280U
#define RAW10_HEIGHT 720U
#define RAW10_SRC_STRIDE (RAW10_WIDTH * 10U / 8U)
#define RAW10_DST_STRIDE (RAW10_WIDTH * 2U)

/* Packed MIPI RAW10 (4 pixels / 5 bytes) -> little-endian 16-bit pixels.
 * Byte 0..3 hold the high 8 bits of pixels 0..3; byte 4 holds the two low
 * bits of each pixel, pixel 0 in bits 1:0. */
void raw10_to_raw16(const uint8_t* src, uint8_t* dst) {
    for (uint32_t y = 0; y < RAW10_HEIGHT; y++) {
        const uint8_t* s = src + (uint32_t)y * RAW10_SRC_STRIDE;
        uint8_t* d = dst + (uint32_t)y * RAW10_DST_STRIDE;
        for (uint32_t x = 0; x < RAW10_WIDTH; x += 4) {
            uint32_t lo = s[4];
            uint32_t p0 = ((uint32_t)s[0] << 2) | (lo & 3U);
            uint32_t p1 = ((uint32_t)s[1] << 2) | ((lo >> 2) & 3U);
            uint32_t p2 = ((uint32_t)s[2] << 2) | ((lo >> 4) & 3U);
            uint32_t p3 = ((uint32_t)s[3] << 2) | ((lo >> 6) & 3U);
            d[0] = (uint8_t)(p0 & 0xffU);
            d[1] = (uint8_t)(p0 >> 8);
            d[2] = (uint8_t)(p1 & 0xffU);
            d[3] = (uint8_t)(p1 >> 8);
            d[4] = (uint8_t)(p2 & 0xffU);
            d[5] = (uint8_t)(p2 >> 8);
            d[6] = (uint8_t)(p3 & 0xffU);
            d[7] = (uint8_t)(p3 >> 8);
            s += 5;
            d += 8;
        }
    }
}
