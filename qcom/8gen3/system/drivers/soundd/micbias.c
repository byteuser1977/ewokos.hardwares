/* SPDX-License-Identifier: GPL-2.0-only */
/* The gaokun3 DMICs send PDM directly to VA, but their supply is WCD9385
 * MIC BIAS1 (board audio-routing), not S10B. Only the TX SoundWire control
 * bus is needed; no headset PCM graph or SoundWire data ports are opened.
 * Sequence/fields: Linux v6.17 wcd938x.c, wcd938x-sdw.c and gaokun3.dts. */
#include "micbias.h"
#include "power.h"
#include "soundwire.h"
#include <string.h>
#include <ewoksys/klog.h>
#include <ewoksys/syscall.h>
#include <syscalls.h>
#include "gk_host.h"

/* 16 KB-page-safe slots (see lpass.c): each window has its own page. */
#define MB_SWR   0x5320040000ULL /* PA 0x3330000 (16K aligned) */
#define MB_PINS  0x5320020000ULL /* PA 0x33c0000 (same linear LPI window as va.c) */
#define MB_CGCR  0x5320044000ULL /* PA 0x33ec000 (16K aligned) */
#define MB_RESET 0x532004a000ULL /* PA 0xf16a000 = page PA 0xf168000 + 0x2000 */
#define MB_BUS_CTRL 0x1044U
#define MB_BUS_CLK_START (1U << 1)
#define WCD_MICB1 0x3022U
#ifndef GK_AUDIO_MICBIAS_READ
#define GK_AUDIO_MICBIAS_READ(a) (*(volatile uint32_t *)(a))
#define GK_AUDIO_MICBIAS_WRITE(a, v) (*(volatile uint32_t *)(a) = (v))
#endif
static struct {
    unsigned opened, device, saved_count, codec_count;
    struct { uint64_t address; uint32_t mask, old; } saved[20];
    struct { uint16_t address; uint8_t mask, old; } codec[12];
    gk_soundwire_s bus;
} micbias;

static uint32_t mb_read(uint64_t a) { return GK_AUDIO_MICBIAS_READ(a); }
static void mb_write(uint64_t a, uint32_t v)
{
    GK_AUDIO_MICBIAS_WRITE(a, v);
    __asm__ volatile("dsb sy" ::: "memory");
}
static uint32_t mb_swr_read(void *ctx, uint32_t off) { (void)ctx; return mb_read(MB_SWR + off); }
static void mb_swr_write(void *ctx, uint32_t off, uint32_t v) { (void)ctx; mb_write(MB_SWR + off, v); }
static int mb_update(uint64_t a, uint32_t mask, uint32_t v)
{
    uint32_t old = mb_read(a);
    unsigned i;
    for (i = 0; i < micbias.saved_count; i++) if (micbias.saved[i].address == a) break;
    if (i == micbias.saved_count) {
        if (i == sizeof(micbias.saved) / sizeof(micbias.saved[0])) return -1;
        micbias.saved[i].address = a; micbias.saved[i].old = old;
        micbias.saved_count++;
    }
    micbias.saved[i].mask |= mask;
    mb_write(a, (old & ~mask) | (v & mask));
    uint32_t actual = mb_read(a);
    if ((actual & mask) == (v & mask)) return 0;
    slog("gaokun-snd: WCD bus register mismatch addr=%llx requested=%x actual=%x\n",
              (unsigned long long)a, v, actual);
    return -1;
}
static int mb_codec_update(uint16_t a, uint8_t mask, uint8_t v)
{
    uint8_t old, actual;
    if (gk_soundwire_read8(&micbias.bus, micbias.device, a, &old)) {
        slog("gaokun-snd: WCD mic read failed dev=%u reg=%x\n", micbias.device, a);
        return -1;
    }
    unsigned i;
    for (i = 0; i < micbias.codec_count; i++) if (micbias.codec[i].address == a) break;
    if (i == micbias.codec_count) {
        if (i == sizeof(micbias.codec) / sizeof(micbias.codec[0])) return -1;
        micbias.codec[i].address = a; micbias.codec[i].old = old;
        micbias.codec_count++;
    }
    micbias.codec[i].mask |= mask;
    if (gk_soundwire_write8(&micbias.bus, micbias.device, a, (old & ~mask) | (v & mask)) ||
        gk_soundwire_read8(&micbias.bus, micbias.device, a, &actual)) {
        slog("gaokun-snd: WCD mic write/readback failed dev=%u reg=%x\n", micbias.device, a);
        return -1;
    }
    if ((actual & mask) == (v & mask)) return 0;
    slog("gaokun-snd: WCD mic register mismatch reg=%x requested=%x actual=%x\n", a, v, actual);
    return -1;
}
int gaokun_audio_micbias_enable(unsigned enable)
{
    if (!micbias.opened) return -1;
    /* wcd938x_micbias_control(MICB_ENABLE): TX clocks, then 1.8V bias.
     * Voltage encoding is (mV - 1000) / 50, enable is field [7:6]=1. */
    if (enable && (mb_codec_update(0x3409, 0xf0, 0xf0) ||
                   mb_codec_update(0x3408, 0x10, 0x10) ||
                   mb_codec_update(0x3417, 1, 1))) return -1;
    if (mb_codec_update(WCD_MICB1, 0xff, enable ? 0x50 : 0x10)) return -1;
    if (enable) gk_sleep_ns(1000000ULL);
    slog("gaokun-snd: WCD MIC BIAS1 %s reg=%x (DMIC0/1 supply)\n",
             enable ? "1800mV enabled" : "disabled", enable ? 0x50 : 0x10);
    return 0;
}
int gaokun_audio_micbias_close(void)
{
    int rc = 0;
    /* Restore codec while its control bus is still running. Keep the bus
     * and journal if a write is uncertain, so a later mute can retry. */
    while (micbias.codec_count) {
        unsigned i = micbias.codec_count - 1;
        uint8_t old, actual, mask = micbias.codec[i].mask;
        uint16_t a = micbias.codec[i].address;
        if (gk_soundwire_read8(&micbias.bus, micbias.device, a, &old) ||
            gk_soundwire_write8(&micbias.bus, micbias.device, a,
                               (old & ~mask) | (micbias.codec[i].old & mask)) ||
            gk_soundwire_read8(&micbias.bus, micbias.device, a, &actual) ||
            (actual & mask) != (micbias.codec[i].old & mask)) return -1;
        micbias.codec_count--;
    }
    while (micbias.saved_count) {
        unsigned i = --micbias.saved_count;
        uint64_t a = micbias.saved[i].address;
        uint32_t mask = micbias.saved[i].mask;
        mb_write(a, (mb_read(a) & ~mask) | (micbias.saved[i].old & mask));
        if ((mb_read(a) & mask) != (micbias.saved[i].old & mask)) rc = -1;
    }
    micbias.opened = 0;
    return rc;
}
int gaokun_audio_micbias_open(gk_audio_checkpoint_fn checkpoint)
{
    if (micbias.opened || micbias.saved_count || micbias.codec_count || !checkpoint) return -1;
    memset(&micbias, 0, sizeof(micbias));
    if (checkpoint("WCD-mic-supplies") || gaokun_audio_mic_power_on()) return -1;
    static const struct { uint64_t va, pa; uint32_t bytes; } maps[] = {
        {MB_SWR, 0x3330000, 0x2000}, {MB_PINS, 0x33c0000, 0x3000},
        {MB_CGCR, 0x33ec000, 0x1000}, {MB_RESET, 0xf16a000, 0x1000},
    };
    if (checkpoint("WCD-mic-map")) return -1;
    for (unsigned i = 0; i < sizeof(maps) / sizeof(maps[0]); i++)
        if (syscall3(SYS_MEM_MAP, (ewokos_addr_t)maps[i].va,
                (ewokos_addr_t)maps[i].pa, (ewokos_addr_t)maps[i].bytes)
                != (ewokos_addr_t)maps[i].va) return -1;
    if (checkpoint("WCD-mic-reset")) return -1;
    /* Active-low reset GPIO106: value before output-enable. */
    uint32_t reset_mux = (mb_read(MB_RESET) & (1U << 11)) ? 1U << 12 : 0;
    if (mb_update(MB_RESET + 4, 2, 0) || mb_update(MB_RESET, 0x13ff, reset_mux | 0x200)) goto fail;
    gk_sleep_ns(20000ULL);
    if (mb_update(MB_RESET + 4, 2, 2)) goto fail;
    gk_sleep_ns(20000ULL);
    uint32_t version = mb_read(MB_SWR), params = mb_read(MB_SWR + 0x100);
    if (version < 0x01030000 || version >= 0x01070000 || (mb_read(MB_SWR + 4) & 1)) goto fail;
    micbias.bus = (gk_soundwire_s){.read=mb_swr_read, .write=mb_swr_write,
        .write_depth=(params >> 10) & 31U};
    if (!micbias.bus.write_depth || checkpoint("WCD-mic-SoundWire")) goto fail;
    /* TX macro mclk/FS/SWR gates are owned by va.c and already enabled. */
    if (mb_update(MB_PINS, 0x3ff, 4) || mb_update(MB_PINS + 0x1000, 0x3ff, 6) ||
        mb_update(MB_PINS + 0x2000, 0x3ff, 6) || mb_update(MB_CGCR + 0x10, 2, 2)) goto fail;
    gk_sleep_ns(1000ULL);
    if (mb_update(MB_CGCR + 0x10, 2, 0) ||
        mb_update(MB_SWR + 0x101c, 0xff, 15) || mb_update(MB_SWR + 0x500, 1, 1) ||
        mb_update(MB_SWR + 0x204, 0x1ffff, 0x1ffff) || mb_update(MB_SWR + 0x210, 0xffffffffU, 0) ||
        mb_update(MB_SWR + 0x1048, 0x3e0000, 0x3e0000)) goto fail;
    /* CLK_START is a command strobe: on this board it reads back zero.
     * Like Linux qcom_swrm_init(), issue it without readback or journaling;
     * the bounded slave discovery below verifies that the bus started. */
    mb_write(MB_SWR + MB_BUS_CTRL, MB_BUS_CLK_START);
    if (mb_update(MB_SWR + 0x314, 0x80000007U, version >= 0x01050001 ? 0x80000007U : 7) ||
        mb_update(MB_SWR + 4, 3, 1) || mb_update(MB_SWR + 4, 3, 2) ||
        mb_update(MB_SWR + 4, 3, 3)) goto fail;
    uint64_t deadline = gk_now_ns() + 1000000000ULL;
    do {
        uint32_t status = mb_read(MB_SWR + 0x1090);
        for (unsigned dev = 1; dev <= 11; dev++) {
            unsigned state = (status >> (2 * dev)) & 3U;
            if (state != 1 && state != 2) continue;
            uint32_t a = mb_read(MB_SWR + 0x530 + 8 * dev), b = mb_read(MB_SWR + 0x534 + 8 * dev);
            uint64_t id = ((uint64_t)__builtin_bswap32(a) << 16) |
                          ((b & 255U) << 8) | ((b >> 8) & 255U);
            if (((id >> 24) & 0xffffU) == 0x217 && ((id >> 8) & 0xffffU) == 0x10d &&
                ((id >> 40) & 15U) == 3 && !(id & 255U)) { micbias.device = dev; break; }
        }
        if (micbias.device) break;
        gk_sleep_ns(1000000ULL);
    } while (gk_now_ns() < deadline);
    if (!micbias.device) { slog("gaokun-snd: WCD TX slave missing; DMIC supply unavailable\n"); goto fail; }
    if (checkpoint("WCD-mic-bias-init")) goto fail;
    /* The TX slave is the codec's CSR interface. Restore host-clock /2
     * for both banks as wcd9380_bus_config() does; no data ports needed. */
    if (mb_codec_update(0xe0, 1, 1) || mb_codec_update(0xf0, 1, 1) ||
        mb_codec_update(0x3103, 0x0e, 0x0e) || mb_codec_update(0x3103, 0x80, 0x80)) goto fail;
    gk_sleep_ns(1000000ULL);
    if (mb_codec_update(0x3103, 0x40, 0x40)) goto fail;
    gk_sleep_ns(1000000ULL);
    if (mb_codec_update(0x312a, 0x10, 0) || mb_codec_update(0x3029, 0xf0, 0x80) ||
        mb_codec_update(0x3001, 0xc0, 0xc0)) goto fail;
    gk_sleep_ns(10000000ULL);
    if (mb_codec_update(0x3001, 0x40, 0) || mb_codec_update(0x306b, 0xe0, 0xe0) ||
        mb_codec_update(WCD_MICB1, 0xff, 0x10)) goto fail;
    micbias.opened = 1;
    slog("gaokun-snd: WCD TX dev=%u MIC BIAS1 ready at 1800mV; disabled until capture START\n", micbias.device);
    return 0;
fail:
    slog("gaokun-snd: WCD mic bias init failed; capture unavailable\n");
    (void)gaokun_audio_micbias_close();
    return -1;
}
