/* SPDX-License-Identifier: GPL-2.0-only */
/* VA macro DMIC0/DMIC1 stereo capture path, mirroring Linux v6.17
 * lpass-va-macro.c (sc8280xp = sm8450_va_data) and the gaokun3 DTS
 * dmic01_default pin state.  The VA fsgen and TX mclk/npl votes are already
 * held by the playback LPASS bring-up; this file owns the DMIC clock, the two
 * decimators, the LPI DMIC pins and the TX macro clock gates (TX shares the
 * VA clock domain), and restores them on close. */
#include "va.h"
#include "micbias.h"
#include <string.h>
#include <ewoksys/klog.h>
#include <ewoksys/syscall.h>
#include <syscalls.h>
#include "gk_host.h"

/* 16 KB-page-safe layout: the whole LPI pad window is mapped linearly with
 * VA = 0x5320020000 + (PA - 0x33c0000), so pad p sits at the same
 * 0x1000 stride in both spaces even though the kernel page is 16 KB. */
#define VA_BASE 0x5320000000ULL   /* PA 0x3370000, 16K aligned */
#define VA_PINS 0x5320026000ULL   /* PA 0x33c6000 (pads 6..9) */
#define VA_PINS_PA 0x33c6000ULL
#define VA_PINS_LOW 0x5320020000ULL /* PA 0x33c0000 (pads 0..5) */
#define VA_PINS_LOW_PA 0x33c0000ULL
#define VA_PINS_LOW_BYTES 0x6000U
#define VA_PINS_HIGH 0x532002a000ULL /* PA 0x33ca000 (pads 10..18) */
#define VA_PINS_HIGH_PA 0x33ca000ULL
#define VA_PINS_HIGH_BYTES 0x9000U
#define LPI_PAD_COUNT 19U
#define LPI_PAD_LOW 6U
#define LPI_PAD_WSA 10U
#define LPI_PAD_STRIDE 0x1000U
/* Same VA as lpass.c's LP_PINS window (PA 0x33ca000): shared on purpose. */
#define LPI_PAD_WSA_BASE 0x532002a000ULL
#define LPI_SCAN_SAMPLES 4000U
#define TX_BASE 0x532003c000ULL   /* PA 0x3220000, 16K aligned */
#define TX_BASE_PA 0x3220000ULL
#define TX_BYTES 0x1000U
#ifndef GK_AUDIO_VA_READ
#define GK_AUDIO_VA_READ(address) (*(volatile uint32_t *)(address))
#define GK_AUDIO_VA_WRITE(address, value) (*(volatile uint32_t *)(address) = (value))
#endif

/* VA macro byte offsets (CDC_VA_*). */
#define VA_DMIC0_CTL 0x0084U
#define VA_DMIC1_CTL 0x0088U
#define VA_DMIC2_CTL 0x008CU
#define VA_DMIC3_CTL 0x0090U
#define VA_DMIC_CFG 0x0094U
#define VA_MUX0_CFG0 0x0100U
#define VA_MUX0_CFG1 0x0104U
#define VA_MUX1_CFG0 0x0108U
#define VA_MUX1_CFG1 0x010CU
#define VA_TX_PATH_CTL 0x0400U
#define VA_TX_PATH_CFG0 0x0404U
#define VA_TX_VOL_CTL 0x040CU
#define VA_TX_PATH_SEC2 0x0418U
#define VA_TX_OFFSET 0x80U
/* LPI TLMM pin config: 0x1000 per pin, gpio6 at +0, gpio7 at +0x1000. */
#define VA_PIN6_CFG 0x0000U
#define VA_PIN6_VALUE 0x0004U
#define VA_PIN7_CFG 0x1000U
/* func=1 (dmic1_clk/data) in bits 5:2, drive 8mA -> 3 in bits 8:6. */
#define VA_PIN_CLK_CFG ((1U << 2) | (3U << 6) | (1U << 9))
#define VA_PIN_DATA_CFG ((1U << 2) | (3U << 6))
/* UCM VA_DEC0/1 Volume 112; the register value v maps to v - 84 dB. */
#define VA_DEC_GAIN 112U

static struct {
    unsigned opened, muted, low_mapped, high_mapped, tx_mapped;
    struct { uint64_t address; uint32_t mask, old; } saved[48];
    unsigned saved_count;
    gk_audio_checkpoint_fn checkpoint;
} va;

static uint32_t va_read(uint64_t address) { return GK_AUDIO_VA_READ(address); }
static void va_write(uint64_t address, uint32_t value)
{
    GK_AUDIO_VA_WRITE(address, value);
    __asm__ volatile("dsb sy" ::: "memory");
}
static int va_stage(const char *name) { return va.checkpoint ? va.checkpoint(name) : -1; }
static int va_update(uint64_t address, uint32_t mask, uint32_t value)
{
    uint32_t before = va_read(address);
    unsigned i;
    for (i = 0; i < va.saved_count; i++) if (va.saved[i].address == address) break;
    if (i == va.saved_count) {
        if (i == sizeof(va.saved) / sizeof(va.saved[0])) return -1;
        va.saved[i].address = address; va.saved[i].old = before;
        va.saved[i].mask = 0; va.saved_count++;
    }
    va.saved[i].mask |= mask;
    va_write(address, (before & ~mask) | (value & mask));
    uint32_t actual = va_read(address);
    if ((actual & mask) != (value & mask)) {
        slog("gaokun-snd: VA register mismatch off=%llx requested=%x actual=%x mask=%x\n",
                  (unsigned long long)(address - VA_BASE), value, actual, mask);
        return -1;
    }
    return 0;
}
static int va_map_at(uintptr_t va, uint64_t pa, uint32_t bytes)
{
    return syscall3(SYS_MEM_MAP, (ewokos_addr_t)va, (ewokos_addr_t)pa,
                    (ewokos_addr_t)bytes) == (ewokos_addr_t)va ? 0 : -1;
}
static int va_map(void)
{
    if (va_stage("VA-map")) return -1;
    if (va_map_at(VA_BASE, 0x3370000, 0x1000)) return -1;
    if (va_map_at(VA_PINS, VA_PINS_PA, 0x4000)) return -1;
    va.low_mapped = va_map_at(VA_PINS_LOW, VA_PINS_LOW_PA, VA_PINS_LOW_BYTES) == 0;
    if (!va.low_mapped)
        slog("gaokun-snd: LPI pads 0-%u window unavailable; scanning pads %u-%u only\n",
                 LPI_PAD_LOW - 1, LPI_PAD_LOW, LPI_PAD_COUNT - 1);
    va.high_mapped = va_map_at(VA_PINS_HIGH, VA_PINS_HIGH_PA, VA_PINS_HIGH_BYTES) == 0;
    if (!va.high_mapped)
        slog("gaokun-snd: LPI pads %u-%u window unavailable; scanning pads 0-%u only\n",
                 LPI_PAD_WSA, LPI_PAD_COUNT - 1, LPI_PAD_WSA - 1);
    va.tx_mapped = va_map_at(TX_BASE, TX_BASE_PA, TX_BYTES) == 0;
    if (!va.tx_mapped)
        slog("gaokun-snd: TX macro window unavailable; skipping TX register dump\n");
    return 0;
}
static void gaokun_audio_va_dump_tx(void)
{
    static const unsigned offsets[24] = {
        0x000, 0x004, 0x008, 0x00c, 0x080, 0x084,
        0x088, 0x08c, 0x090, 0x094, 0x098, 0x09c,
        0x400, 0x404, 0x408, 0x40c, 0x410, 0x414,
        0x418, 0x420, 0x424, 0x428, 0x42c, 0x430
    };
    if (!va.tx_mapped) return;
    for (unsigned i = 0; i < 24; i += 6) {
        slog("gaokun-snd: TX regs %03x=%08x %03x=%08x %03x=%08x %03x=%08x %03x=%08x %03x=%08x\n",
                 offsets[i], va_read(TX_BASE + offsets[i]),
                 offsets[i + 1], va_read(TX_BASE + offsets[i + 1]),
                 offsets[i + 2], va_read(TX_BASE + offsets[i + 2]),
                 offsets[i + 3], va_read(TX_BASE + offsets[i + 3]),
                 offsets[i + 4], va_read(TX_BASE + offsets[i + 4]),
                 offsets[i + 5], va_read(TX_BASE + offsets[i + 5]));
    }
}
static int va_decimator(unsigned dec)
{
    uint32_t ctl = VA_TX_PATH_CTL + dec * VA_TX_OFFSET;
    uint32_t cfg = VA_TX_PATH_CFG0 + dec * VA_TX_OFFSET;
    uint32_t vol = VA_TX_VOL_CTL + dec * VA_TX_OFFSET;
    uint32_t sec2 = VA_TX_PATH_SEC2 + dec * VA_TX_OFFSET;
    /* Decimator filter defaults from Linux regcache_sync (hardware reset values differ); best-effort. */
    (void)va_update(VA_BASE + 0x408U + dec * VA_TX_OFFSET, 0xffU, 0x0BU);
    (void)va_update(VA_BASE + 0x41CU + dec * VA_TX_OFFSET, 0xffU, 0x3CU);
    (void)va_update(VA_BASE + 0x420U + dec * VA_TX_OFFSET, 0xffU, 0x20U);
    (void)va_update(VA_BASE + 0x42CU + dec * VA_TX_OFFSET, 0xffU, 0x25U);
    /* ADC mode default, DMIC input select, 48 kHz frame rate. */
    if (va_update(VA_BASE + cfg, 0x86U, 0x80U) ||
        va_update(VA_BASE + ctl, 0x0fU, 4U) ||
        va_update(VA_BASE + ctl, 0x10U, 0x10U)) return -1;
    /* Enable TX clock and gate the HPF zero while the cutoff is programmed.
     * CDC_VA_TX_HPF_ZERO_GATE=0 zeroes the output; ZERO_NO_GATE=BIT(0) passes
     * it, so the path must end with bit0 set or every sample stays zero. */
    if (va_update(VA_BASE + ctl, 0x20U, 0x20U) ||
        va_update(VA_BASE + sec2, 1U, 0)) return -1;
    gk_sleep_ns(1000000ULL);
    if ((va_read(VA_BASE + cfg) & 0x60U) != (2U << 5)) {
        if (va_update(VA_BASE + cfg, 0x60U, 2U << 5) ||
            va_update(VA_BASE + sec2, 2U, 2U)) return -1;
        gk_sleep_ns(1000000ULL);
        if (va_update(VA_BASE + sec2, 2U, 0)) return -1;
    }
    gk_sleep_ns(1000000ULL);
    if (va_update(VA_BASE + sec2, 1U, 1U)) return -1;
    gk_sleep_ns(6000000ULL);
    /* Apply the digital gain and leave the PGA unmuted. */
    if (va_update(VA_BASE + vol, 0xffU, VA_DEC_GAIN)) return -1;
    gk_sleep_ns(40000000ULL);
    if (va_update(VA_BASE + ctl, 0x10U, 0)) return -1;
    return 0;
}
unsigned gaokun_audio_va_is_open(void) { return va.opened; }
int gaokun_audio_va_mute(unsigned mute)
{
    if (!va.opened) return -1;
    if (!mute) {
        if (gaokun_audio_micbias_enable(1)) return -1;
        gk_sleep_ns(40000000ULL);
    }
    for (unsigned dec = 0; dec < 2; dec++)
        if (va_update(VA_BASE + VA_TX_PATH_CTL + dec * VA_TX_OFFSET, 0x10U, mute ? 0x10U : 0))
            return -1;
    if (mute) {
        /* Called after STOP/FLUSH (or before the first START). Gate only the
         * DMIC dividers owned here; shared VA/TX clocks remain available to
         * playback. The post-START kick re-enables and latches them. */
        for (unsigned d = 0; d < 4; d++)
            if (va_update(VA_BASE + VA_DMIC0_CTL + d * 4U, 1U, 0)) return -1;
        if (gaokun_audio_micbias_enable(0)) return -1;
    }
    va.muted = mute;
    return 0;
}
/* Re-enable the DMIC divider after DSP START (AFE VA port active); enabling it at bring-up leaves the PDM clock flat. */
static void va_dmic_kick(unsigned trace)
{
    if (!va.opened) return;
    va_update(VA_BASE + VA_DMIC_CFG, 0x80U, 0);
    for (unsigned d = 0; d < 4; d++) {
        va_update(VA_BASE + VA_DMIC0_CTL + d * 4U, 1U, 0);
        va_update(VA_BASE + VA_DMIC0_CTL + d * 4U, 1U, 1U);
    }
    va_update(VA_BASE + VA_DMIC_CFG, 1U, 1U);
    va_update(VA_BASE + VA_DMIC0_CTL, 0x0eU, 2U);
    va_update(VA_BASE + VA_DMIC1_CTL, 0x0eU, 2U);
    va_update(VA_BASE + VA_DMIC_CFG, 1U, 0);
    unsigned toggles = 0, last = 0, in = 0;
    for (unsigned i = 0; i < 4000; i++) {
        in = va_read(VA_PINS + VA_PIN6_VALUE) & 1U;
        if (i && in != last) toggles++;
        last = in;
    }
    if (trace)
        slog("gaokun-snd: VA DMIC kick after START gpio6 toggles=%u in=%u /4000 dmic0=%x\n",
                 toggles, in, va_read(VA_BASE + VA_DMIC0_CTL));
}
void gaokun_audio_va_dmic_kick(void) { va_dmic_kick(1); }
/* Retrying the divider handshake while the DSP/VA port is still waking up;
 * no register trace/poll so it can be issued from the capture poll loop. */
void gaokun_audio_va_dmic_kick_quiet(void) { va_dmic_kick(0); }
/* gpio6 input reader never reflects the func-driven PDM clock; gpio7 (data) does, so gpio7 toggles > 0 means the mic is delivering data. */
void gaokun_audio_va_data_check(const char *tag)
{
    if (!va.opened) return;
    unsigned toggles = 0, last = 0, in = 0;
    for (unsigned i = 0; i < 4000; i++) {
        in = va_read(VA_PINS + 0x1004U) & 1U;   /* gpio7 dmic1_data value */
        if (i && in != last) toggles++;
        last = in;
    }
    slog("gaokun-snd: VA PDM data[%s] gpio7 toggles=%u in=%u /4000 (>0 = mic delivering data)\n",
             tag, toggles, in);
}
void gaokun_audio_va_snapshot(const char *tag)
{
    slog("gaokun-snd: VA regs[%s] mclk=%x fs=%x swr=%x top=%x dmic_cfg=%x dmic0=%x dmic1=%x dmic2=%x dmic3=%x mux0=%x/%x tx0_ctl=%x tx0_cfg=%x tx0_sec2=%x tx0_vol=%x\n",
             tag, va_read(VA_BASE + 0x00U), va_read(VA_BASE + 0x04U), va_read(VA_BASE + 0x08U),
             va_read(VA_BASE + 0x80U), va_read(VA_BASE + VA_DMIC_CFG),
             va_read(VA_BASE + VA_DMIC0_CTL), va_read(VA_BASE + VA_DMIC1_CTL),
             va_read(VA_BASE + VA_DMIC2_CTL), va_read(VA_BASE + VA_DMIC3_CTL),
             va_read(VA_BASE + VA_MUX0_CFG0), va_read(VA_BASE + VA_MUX0_CFG1),
             va_read(VA_BASE + VA_TX_PATH_CTL), va_read(VA_BASE + VA_TX_PATH_CFG0),
             va_read(VA_BASE + VA_TX_PATH_SEC2), va_read(VA_BASE + VA_TX_VOL_CTL));
}
void gaokun_audio_va_probe_pins(const char *tag)
{
    unsigned ct = 0, dt = 0, wt = 0, c2 = 0, d2 = 0, lc = 0, ld = 0, lw = 0, l2 = 0, m2 = 0, ch = 0;
    gaokun_audio_va_snapshot(tag);
    for (unsigned i = 0; i < 4000; i++) {
        unsigned c = va_read(VA_PINS + VA_PIN6_VALUE) & 1U;
        unsigned d = va_read(VA_PINS + 0x1004U) & 1U;
        unsigned w = va_read(LPI_PAD_WSA_BASE + 4) & 1U;
        unsigned e = va_read(VA_PINS + 0x2004U) & 1U;
        unsigned f = va_read(VA_PINS + 0x3004U) & 1U;
        ch += c;
        if (i && c != lc) ct++;
        if (i && d != ld) dt++;
        if (i && w != lw) wt++;
        if (i && e != l2) c2++;
        if (i && f != m2) d2++;
        lc = c; ld = d; lw = w; l2 = e; m2 = f;
    }
    slog("gaokun-snd: VA pins[%s] clk=%u data=%u wsa=%u clk2=%u data2=%u clk_hi=%u /4000\n",
             tag, ct, dt, wt, c2, d2, ch);
    unsigned follow = 0;
    uint32_t cfg6 = va_read(VA_PINS + VA_PIN6_CFG);
    uint32_t value6 = va_read(VA_PINS + VA_PIN6_VALUE) & 2U;
    va_write(VA_PINS + VA_PIN6_CFG, 0x200U);
    for (unsigned i = 0; i < 8; i++) {
        unsigned v = (i & 1U) ? 2U : 0U;
        va_write(VA_PINS + VA_PIN6_VALUE, v);
        __asm__ volatile("dsb sy" ::: "memory");
        if ((va_read(VA_PINS + VA_PIN6_VALUE) & 1U) == (v >> 1)) follow++;
    }
    va_write(VA_PINS + VA_PIN6_VALUE, value6);
    va_write(VA_PINS + VA_PIN6_CFG, cfg6);
    slog("gaokun-snd: VA gpio6 selftest follow=%u/8\n", follow);
    uint32_t cfg10 = va_read(LPI_PAD_WSA_BASE);
    unsigned oe_toggles = 0, oe_high = 0, oe_last = 0, oe_in = 0;
    va_write(LPI_PAD_WSA_BASE, cfg10 | (1U << 9));
    __asm__ volatile("dsb sy" ::: "memory");
    for (unsigned i = 0; i < LPI_SCAN_SAMPLES; i++) {
        oe_in = va_read(LPI_PAD_WSA_BASE + 4) & 1U;
        if (oe_in) oe_high++;
        if (i && oe_in != oe_last) oe_toggles++;
        oe_last = oe_in;
    }
    va_write(LPI_PAD_WSA_BASE, cfg10);
    __asm__ volatile("dsb sy" ::: "memory");
    slog("gaokun-snd: LPI pad[10] oe=1 control toggles=%u high=%u/%u\n",
             oe_toggles, oe_high, LPI_SCAN_SAMPLES);
    gaokun_audio_va_dump_tx();
    gaokun_audio_va_scan_pins(tag);
}
static uint64_t lpi_pad_cfg(unsigned pad)
{
    if (pad < LPI_PAD_LOW) return VA_PINS_LOW + pad * LPI_PAD_STRIDE;
    if (pad < LPI_PAD_WSA) return VA_PINS + (pad - LPI_PAD_LOW) * LPI_PAD_STRIDE;
    return VA_PINS_HIGH + (pad - LPI_PAD_WSA) * LPI_PAD_STRIDE;
}
void gaokun_audio_va_scan_pins(const char *tag)
{
    for (unsigned pad = 0; pad < LPI_PAD_COUNT; pad++) {
        if (pad < LPI_PAD_LOW && !va.low_mapped) continue;
        if (pad >= LPI_PAD_WSA && !va.high_mapped) continue;
        uint64_t address = lpi_pad_cfg(pad);
        uint32_t cfg = va_read(address);
        unsigned toggles = 0, high = 0, in = 0, last = 0;
        for (unsigned i = 0; i < LPI_SCAN_SAMPLES; i++) {
            in = va_read(address + 4) & 1U;
            if (in) high++;
            if (i && in != last) toggles++;
            last = in;
        }
        slog("gaokun-snd: LPI pad[%u][%s] cfg=%x func=%u oe=%u in=%u toggles=%u high=%u/%u\n",
                 pad, tag, cfg, (cfg >> 2) & 15U, (cfg >> 9) & 1U, in, toggles, high, LPI_SCAN_SAMPLES);
    }
}
/* Route gpio6 to i2s1_clk (func2) and enable the VA I2S clock to test the VA core clock independent of the DMIC divider; restores afterwards. Best-effort. */
static void va_i2s_clock_probe(void)
{
    uint32_t i2s_clk = va_read(VA_BASE + 0xA8U);
    uint32_t i2s_rst = va_read(VA_BASE + 0xACU);
    uint32_t i2s_ctl = va_read(VA_BASE + 0xA4U);
    va_write(VA_BASE + 0xACU, i2s_rst & ~1U);
    va_write(VA_BASE + 0xA8U, i2s_clk | 1U);
    va_write(VA_PINS + VA_PIN6_CFG, (2U << 2) | (3U << 6) | (1U << 9));
    gk_sleep_ns(2000000ULL);
    unsigned toggles = 0, last = 0, in = 0;
    for (unsigned i = 0; i < 4000; i++) {
        in = va_read(VA_PINS + VA_PIN6_VALUE) & 1U;
        if (i && in != last) toggles++;
        last = in;
    }
    slog("gaokun-snd: VA I2S clk gpio6 func2 toggles=%u in=%u /4000 i2s_ctl=%x clk=%x (VA core clocked if >0)\n",
             toggles, in, va_read(VA_BASE + 0xA4U), va_read(VA_BASE + 0xA8U));
    va_write(VA_PINS + VA_PIN6_CFG, VA_PIN_CLK_CFG);
    va_write(VA_BASE + 0xA8U, i2s_clk);
    va_write(VA_BASE + 0xACU, i2s_rst);
    (void)i2s_ctl;
}
int gaokun_audio_va_open(gk_audio_checkpoint_fn checkpoint)
{
    if (va.opened || !checkpoint) return -1;
    memset(&va, 0, sizeof(va));
    va.checkpoint = checkpoint;
    if (va_map() || va_stage("VA-DMIC-pins")) goto fail;
    /* TX macro shares the VA core clock domain; enable its SWR/mclk/FS gates so the core mclk reaches the VA DMIC divider. Best-effort: TX readback may mismatch. */
    if (va.tx_mapped) {
        (void)va_update(TX_BASE + 0x08U, 2U, 2U);
        (void)va_update(TX_BASE + 0x08U, 1U, 1U);
        (void)va_update(TX_BASE + 0x08U, 2U, 0);
        (void)va_update(TX_BASE + 0x00U, 1U, 1U);
        (void)va_update(TX_BASE + 0x04U, 1U, 1U);
    }
    /* SWR-master mic-clock dividers + SWR reset, omitted by the playback LPASS probe (Linux va_macro_probe has_swr_master). */
    if (va_update(VA_BASE + 0xD0U, 0xEEU, 0xCCU) ||
        va_update(VA_BASE + 0xD4U, 0xEEU, 0xCCU) ||
        va_update(VA_BASE + 0xD8U, 0xEEU, 0xCCU) ||
        va_update(VA_BASE + 0x08U, 2U, 2U) ||
        va_update(VA_BASE + 0x08U, 1U, 1U) ||
        va_update(VA_BASE + 0x08U, 2U, 0)) goto fail;
    /* DMIC clock pins output-high (value before OE), data pins input. */
    if (va_update(VA_PINS + VA_PIN6_VALUE, 2U, 2U) ||
        va_update(VA_PINS + 0x2004U, 2U, 2U) ||
        va_update(VA_PINS + VA_PIN6_CFG, 0x3ffU, VA_PIN_CLK_CFG) ||
        va_update(VA_PINS + VA_PIN7_CFG, 0x3ffU, VA_PIN_DATA_CFG) ||
        va_update(VA_PINS + 0x2000U, 0x3ffU, VA_PIN_CLK_CFG) ||
        va_update(VA_PINS + 0x3000U, 0x3ffU, VA_PIN_DATA_CFG)) goto fail;
    if (va.high_mapped &&
        (va_update(VA_PINS_HIGH + 0x2004U, 2U, 2U) ||
         va_update(VA_PINS_HIGH + 0x7004U, 2U, 2U) ||
         va_update(VA_PINS_HIGH + 0x2000U, 0x3ffU, VA_PIN_CLK_CFG) ||
         va_update(VA_PINS_HIGH + 0x3000U, 0x3ffU, VA_PIN_DATA_CFG) ||
         va_update(VA_PINS_HIGH + 0x7000U, 0x3ffU, VA_PIN_CLK_CFG) ||
         va_update(VA_PINS_HIGH + 0x8000U, 0x3ffU, VA_PIN_DATA_CFG))) goto fail;
    if (va_stage("VA-clock-gates")) goto fail;
    va_update(VA_BASE + 0x00U, 1U, 0);
    va_update(VA_BASE + 0x00U, 1U, 1U);
    va_update(VA_BASE + 0x04U, 3U, 3U);
    va_update(VA_BASE + 0x04U, 3U, 1U);
    va_update(VA_BASE + 0x80U, 2U, 2U);
    if (gaokun_audio_micbias_open(checkpoint)) goto fail;
    if (va_stage("VA-DMIC-mux")) goto fail;
    /* DEC0 <- DMIC0, DEC1 <- DMIC1, both on the VA_DMIC input. */
    if (va_update(VA_BASE + VA_MUX0_CFG1, 1U, 0) ||
        va_update(VA_BASE + VA_MUX0_CFG0, 0xf0U, 1U << 4) ||
        va_update(VA_BASE + VA_MUX1_CFG1, 1U, 0) ||
        va_update(VA_BASE + VA_MUX1_CFG0, 0xf0U, 2U << 4)) goto fail;
    if (va_stage("VA-decimators")) goto fail;
    /* Decimators must be up before the DMIC clock: the TX path clock enable gates the PDM clock, so enabling the divider first leaves it flat. */
    if (va_decimator(0) || va_decimator(1)) goto fail;
    if (va_stage("VA-DMIC-clock")) goto fail;
    /* Release DMIC reset, select div3 (3.2 MHz from 9.6 MHz; 4.8 MHz aliases impulse noise), enable. */
    if (va_update(VA_BASE + VA_DMIC_CFG, 0x80U, 0) ||
        va_update(VA_BASE + VA_DMIC0_CTL, 0x0eU, 2U) ||
        va_update(VA_BASE + VA_DMIC0_CTL, 1U, 1U) ||
        va_update(VA_BASE + VA_DMIC1_CTL, 0x0eU, 2U) ||
        va_update(VA_BASE + VA_DMIC1_CTL, 1U, 1U) ||
        va_update(VA_BASE + VA_DMIC2_CTL, 0x0eU, 2U) ||
        va_update(VA_BASE + VA_DMIC2_CTL, 1U, 1U) ||
        va_update(VA_BASE + VA_DMIC3_CTL, 0x0eU, 2U) ||
        va_update(VA_BASE + VA_DMIC3_CTL, 1U, 1U)) goto fail;
    /* Pulse the DMIC frequency-change handshake (DMIC_CFG bit0) to latch the divider and start the PDM clock. */
    va_update(VA_BASE + VA_DMIC_CFG, 1U, 1U);
    va_update(VA_BASE + VA_DMIC0_CTL, 0x0eU, 2U);
    va_update(VA_BASE + VA_DMIC1_CTL, 0x0eU, 2U);
    va_update(VA_BASE + VA_DMIC_CFG, 1U, 0);
    va.opened = 1;
    slog("gaokun-snd: VA DMIC0/1 stereo 48k capture path up (gain %d dB)\n", (int)VA_DEC_GAIN - 84);
    slog("gaokun-snd: VA snapshot dmic_cfg=%x dmic0=%x mux0=%x/%x tx0_ctl=%x tx0_cfg=%x tx0_sec2=%x tx0_vol=%x core_id=%x/%x/%x\n",
             va_read(VA_BASE + VA_DMIC_CFG), va_read(VA_BASE + VA_DMIC0_CTL),
             va_read(VA_BASE + VA_MUX0_CFG0), va_read(VA_BASE + VA_MUX0_CFG1),
             va_read(VA_BASE + VA_TX_PATH_CTL), va_read(VA_BASE + VA_TX_PATH_CFG0),
             va_read(VA_BASE + VA_TX_PATH_SEC2), va_read(VA_BASE + VA_TX_VOL_CTL),
             va_read(VA_BASE + 0xc0), va_read(VA_BASE + 0xc4), va_read(VA_BASE + 0xc8));
    slog("gaokun-snd: VA clk regs mclk_ctl=%x fs_cnt=%x top_cfg0=%x swr_ctl=%x swr_mic0=%x dmic_cfg=%x\n",
             va_read(VA_BASE + 0x00), va_read(VA_BASE + 0x04), va_read(VA_BASE + 0x80),
             va_read(VA_BASE + 0x08), va_read(VA_BASE + 0xD0), va_read(VA_BASE + VA_DMIC_CFG));
    for (unsigned row = 0; row < 64; row += 8)
        slog("gaokun-snd: VA csr[%02x] %x %x %x %x %x %x %x %x\n", row * 4,
                 va_read(VA_BASE + (row + 0) * 4), va_read(VA_BASE + (row + 1) * 4),
                 va_read(VA_BASE + (row + 2) * 4), va_read(VA_BASE + (row + 3) * 4),
                 va_read(VA_BASE + (row + 4) * 4), va_read(VA_BASE + (row + 5) * 4),
                 va_read(VA_BASE + (row + 6) * 4), va_read(VA_BASE + (row + 7) * 4));
    va_i2s_clock_probe();
    gaokun_audio_va_probe_pins("bringup");
    return 0;
fail:
    slog("gaokun-snd: VA DMIC bring-up failed; restoring\n");
    (void)gaokun_audio_va_close();
    return -1;
}
int gaokun_audio_va_close(void)
{
    if (gaokun_audio_micbias_close()) return -1;
    if (!va.saved_count && !va.opened) return 0;
    (void)va_stage("VA-restore");
    int rc = 0;
    while (va.saved_count) {
        unsigned i = --va.saved_count;
        uint64_t address = va.saved[i].address;
        uint32_t mask = va.saved[i].mask;
        va_write(address, (va_read(address) & ~mask) | (va.saved[i].old & mask));
        if ((va_read(address) & mask) != (va.saved[i].old & mask)) rc = -1;
    }
    va.opened = va.muted = 0;
    return rc;
}