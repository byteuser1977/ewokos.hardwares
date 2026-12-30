/* Host test for the packed RAW10 -> RAW16 unpack used by camd. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../raw10.h"

#define W 1280U
#define H 720U
#define SRC_STRIDE (W * 10U / 8U)
#define DST_STRIDE (W * 2U)
#define FRAME_BYTES (DST_STRIDE * H)

static unsigned checks, failures;
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        checks++;                                                                                  \
        if (!(x)) {                                                                                \
            printf("FAIL %d: %s\n", __LINE__, #x);                                                 \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static void encode_group(uint8_t* s, uint32_t p0, uint32_t p1, uint32_t p2, uint32_t p3) {
    s[0] = (uint8_t)(p0 >> 2);
    s[1] = (uint8_t)(p1 >> 2);
    s[2] = (uint8_t)(p2 >> 2);
    s[3] = (uint8_t)(p3 >> 2);
    s[4] = (uint8_t)((p0 & 3U) | ((p1 & 3U) << 2) | ((p2 & 3U) << 4) | ((p3 & 3U) << 6));
}

int main(void) {
    uint8_t* src = calloc(1, SRC_STRIDE * H);
    uint8_t* dst = calloc(1, FRAME_BYTES);
    if (!src || !dst)
        return 1;

    /* The corner pixel group exercises the little-endian high/low split. */
    encode_group(src, 0x3ff, 0x000, 0x2aa, 0x155);
    raw10_to_raw16(src, dst);
    CHECK(dst[0] == 0xff && dst[1] == 0x03); /* 0x3ff */
    CHECK(dst[2] == 0x00 && dst[3] == 0x00); /* 0 */
    CHECK(dst[4] == 0xaa && dst[5] == 0x02); /* 0x2aa */
    CHECK(dst[6] == 0x55 && dst[7] == 0x01); /* 0x155 */

    /* A deterministic sweep over every pixel: decode must invert encode. */
    for (uint32_t y = 0; y < H; y++) {
        uint8_t* s = src + y * SRC_STRIDE;
        for (uint32_t x = 0; x < W; x += 4) {
            uint32_t v0 = (x * 7U + y * 13U) & 0x3ffU;
            uint32_t v1 = (x * 5U + y * 17U + 1U) & 0x3ffU;
            uint32_t v2 = (x * 3U + y * 11U + 2U) & 0x3ffU;
            uint32_t v3 = (x + y * 3U + 3U) & 0x3ffU;
            encode_group(s + (x / 4U) * 5U, v0, v1, v2, v3);
        }
    }
    raw10_to_raw16(src, dst);
    for (uint32_t y = 0; y < H; y++) {
        const uint8_t* d = dst + y * DST_STRIDE;
        for (uint32_t x = 0; x < W; x++) {
            uint32_t g = x & ~3U; /* encode computes from the group start */
            uint32_t v = (g * 7U + y * 13U) & 0x3ffU;
            if (x % 4U == 1)
                v = (g * 5U + y * 17U + 1U) & 0x3ffU;
            if (x % 4U == 2)
                v = (g * 3U + y * 11U + 2U) & 0x3ffU;
            if (x % 4U == 3)
                v = (g + y * 3U + 3U) & 0x3ffU;
            uint32_t got = (uint32_t)d[2U * x] | ((uint32_t)d[2U * x + 1U] << 8);
            if (got != v) {
                printf("FAIL pixel %u,%u got %u want %u\n", x, y, got, v);
                failures++;
                break;
            }
            checks++;
        }
    }

    /* Geometry: 5 source bytes become 8 destination bytes (4 pixels). */
    CHECK(SRC_STRIDE == 1600U);
    CHECK(DST_STRIDE == 2560U);
    CHECK(FRAME_BYTES == 1843200U);
    CHECK(FRAME_BYTES == W * H * 2U);

    free(src);
    free(dst);
    printf("camd raw10: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
