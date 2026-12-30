/*
 * DGX Spark HDA PCM playback daemon (/dev/sound0).
 *
 * Polled HDA controller (GB10 NVIDIA HDA, codec 0x10de0033 "Nvidia SoC 33
 * HDMI/DP"): converter node 0x08 -> pin complex 0x04, one 64 KiB cyclic BDL
 * stream, immediate CORB/RIRB codec verbs, no interrupts.  Exposes the shared
 * EwokOS PCM device protocol used by wavplayer/mp3player/oggplayer.
 */
#include <ewoksys/syscall.h>
#include <ewoksys/dma.h>
#include <ewoksys/vdevice.h>
#include <ewoksys/proto.h>
#include <ewoksys/klog.h>
#include <dgx_spark.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/errno.h>

#define HDA_VA        0x68D00000ULL
#define HDA_BAR_SIZE  0x4000u

#define HDA_GCAP      0x00
#define HDA_GCTL      0x08
#define HDA_STATESTS  0x0e
#define HDA_INTCTL    0x20
#define HDA_INTSTS    0x24
#define HDA_CORBLBASE 0x40
#define HDA_CORBUBASE 0x44
#define HDA_CORBWP    0x48
#define HDA_CORBRP    0x4a
#define HDA_CORBCTL   0x4c
#define HDA_CORBSIZE  0x4e
#define HDA_RIRBLBASE 0x50
#define HDA_RIRBUBASE 0x54
#define HDA_RIRBWP    0x58
#define HDA_RINTCNT   0x5a
#define HDA_RIRBCTL   0x5c
#define HDA_RIRBSTS   0x5d
#define HDA_RIRBSIZE  0x5e
#define HDA_GCTL_CRST 0x1u

#define RING_SIZE     0x10000u
#define BDL_ENTRIES   16u
#define BDL_CHUNK     0x1000u
#define STREAM_TAG    1u

#define CTRL_PCM_DEV_HW       0xF0
#define CTRL_PCM_DEV_HW_FREE  0xF1
#define CTRL_PCM_DEV_PRPARE   0xF2
#define CTRL_PCM_BUF_AVAIL    0xF3
#define CTRL_PCM_DEV_STATS    0x100

#define CODEC_VENDOR_ID 0x10de0033u
#define PIN_NODE        0x04
#define CONV_NODE       0x08

struct pcm_config {
    int bit_depth;
    int rate;
    int channels;
    int period_size;
    int period_count;
    int start_threshold;
    int stop_threshold;
};

static volatile uint8_t* _regs;
static uint8_t* _corb;
static uint8_t* _rirb;
static ewokos_addr_t _corb_pa;
static ewokos_addr_t _rirb_pa;
static uint32_t _corb_wp;
static int _corb_ok;
static uint8_t* _dma;
static uint8_t* _bdl;
static uint8_t* _ring;
static ewokos_addr_t _bdl_pa;
static ewokos_addr_t _ring_pa;
static uint32_t _sd_base;
static int _running;
static int _hw_ok;
static int _configured;
static uint16_t _fmt;
static uint32_t _conv_pcm;
static uint32_t _conv_fmt;
static uint32_t _conv_wcap;
static struct pcm_config _cfg;
static uint64_t _written;
static uint64_t _consumed;
static uint32_t _last_lpib;

static inline uint8_t rd8(uint32_t off) {
    return *(volatile uint8_t*)(_regs + off);
}
static inline uint16_t rd16(uint32_t off) {
    return *(volatile uint16_t*)(_regs + off);
}
static inline uint32_t rd32(uint32_t off) {
    return *(volatile uint32_t*)(_regs + off);
}
static inline void wr8(uint32_t off, uint8_t v) {
    *(volatile uint8_t*)(_regs + off) = v;
}
static inline void wr16(uint32_t off, uint16_t v) {
    *(volatile uint16_t*)(_regs + off) = v;
}
static inline void wr32(uint32_t off, uint32_t v) {
    *(volatile uint32_t*)(_regs + off) = v;
}

static int hda_reset(void) {
    uint32_t g = rd32(HDA_GCTL);
    wr32(HDA_GCTL, g & ~HDA_GCTL_CRST);
    for (int i = 0; i < 1000; i++) {
        if (!(rd32(HDA_GCTL) & HDA_GCTL_CRST))
            break;
        usleep(100);
    }
    usleep(1000);
    g = rd32(HDA_GCTL);
    wr32(HDA_GCTL, g | HDA_GCTL_CRST);
    for (int i = 0; i < 1000; i++) {
        if (rd32(HDA_GCTL) & HDA_GCTL_CRST) {
            usleep(1000);
            return 0;
        }
        usleep(100);
    }
    return -1;
}

static int hda_corb_init(void) {
    _corb_ok = 0;
    if (_corb == NULL) {
        ewokos_addr_t raw = dma_alloc(0x4000);
        if (raw == 0)
            return -1;
        _corb = (uint8_t*)(uintptr_t)raw;
        _corb_pa = dma_phy_addr(raw);
        _rirb = _corb + 0x1000;
        _rirb_pa = _corb_pa + 0x1000;
    }
    memset(_corb, 0, 0x4000);
    _corb_wp = 0;
    wr8(HDA_CORBCTL, 0);
    wr8(HDA_RIRBCTL, 0);
    wr32(HDA_CORBLBASE, (uint32_t)_corb_pa);
    wr32(HDA_CORBUBASE, (uint32_t)(_corb_pa >> 32));
    wr8(HDA_CORBSIZE, 0x02);          /* 256 entries */
    wr16(HDA_CORBWP, 0);
    wr16(HDA_CORBRP, 0x8000);
    usleep(1000);
    wr16(HDA_CORBRP, 0);
    wr8(HDA_CORBCTL, 0x02);           /* CORB run */
    wr32(HDA_RIRBLBASE, (uint32_t)_rirb_pa);
    wr32(HDA_RIRBUBASE, (uint32_t)(_rirb_pa >> 32));
    wr8(HDA_RIRBSIZE, 0x02);          /* 256 entries */
    wr16(HDA_RIRBWP, 0x8000);
    wr16(HDA_RINTCNT, 1);
    wr8(HDA_RIRBCTL, 0x02);           /* RIRB DMA enable, no interrupt */
    __sync_synchronize();
    _corb_ok = 1;
    return 0;
}

static uint32_t hda_cmd(uint32_t cmd) {
    if (!_corb_ok)
        return 0xffffffffu;
    uint32_t wp = (_corb_wp + 1u) & 0xffu;
    ((volatile uint32_t*)(uintptr_t)_corb)[wp] = cmd;
    __sync_synchronize();
    wr16(HDA_CORBWP, (uint16_t)wp);
    _corb_wp = wp;
    for (int i = 0; i < 1000; i++) {
        if ((rd16(HDA_RIRBWP) & 0x7fffu) == (uint16_t)wp) {
            uint32_t resp = ((volatile uint32_t*)(uintptr_t)_rirb)[wp * 2u];
            return resp;
        }
        usleep(100);
    }
    return 0xffffffffu;
}

static uint32_t hda_verb8(uint16_t verb, uint8_t node, uint8_t parm) {
    uint32_t cmd = ((uint32_t)node << 20) | ((uint32_t)verb << 8) | parm;
    return hda_cmd(cmd);
}

static uint32_t hda_verb16(uint16_t verb, uint8_t node, uint16_t parm) {
    uint32_t cmd = ((uint32_t)node << 20) | ((uint32_t)verb << 8) | parm;
    return hda_cmd(cmd);
}

static int hda_rate_bits(int rate) {
    switch (rate) {
    case 8000: return 0x0500;
    case 11025: return 0x4300;
    case 16000: return 0x0200;
    case 22050: return 0x4100;
    case 24000: return 0x0100;
    case 32000: return 0x0a00;
    case 44100: return 0x4000;
    case 48000: return 0x0000;
    case 88200: return 0x4800;
    case 96000: return 0x0800;
    case 176400: return 0x5800;
    case 192000: return 0x1800;
    default: return -1;
    }
}

/* HDA stream format bits 4..6: 0=8, 1=16, 2=20, 3=24, 4=32 */
static int hda_bits_code(int bit_depth) {
    switch (bit_depth) {
    case 8: return 0;
    case 16: return 1;
    case 20: return 2;
    case 24: return 3;
    case 32: return 4;
    default: return -1;
    }
}

static int hda_max_channels(void) {
    if (_conv_wcap == 0 || _conv_wcap == 0xffffffffu)
        return 8;
    if (!(_conv_wcap & 1u))            /* AC_WCAP_STEREO */
        return 1;
    uint32_t ext = (_conv_wcap >> 13) & 7u; /* AC_WCAP_CHAN_CNT_EXT */
    int ch = ext ? (int)(ext + 1u) * 2 : 2;
    return ch > 8 ? 8 : ch;
}

/* AC_PAR_PCM rate bitmap (bits 0..11 in ascending order). */
static int hda_rate_cap_bit(int rate) {
    switch (rate) {
    case 8000: return 0;
    case 11025: return 1;
    case 16000: return 2;
    case 22050: return 3;
    case 24000: return 4;
    case 32000: return 5;
    case 44100: return 6;
    case 48000: return 7;
    case 88200: return 8;
    case 96000: return 9;
    case 176400: return 10;
    case 192000: return 11;
    default: return -1;
    }
}

static void fill_bdl(void) {
    memset(_bdl, 0, 256);
    for (uint32_t i = 0; i < BDL_ENTRIES; i++) {
        uint8_t* e = _bdl + i * 16u;
        ewokos_addr_t a = _ring_pa + (ewokos_addr_t)i * BDL_CHUNK;
        for (int j = 0; j < 8; j++)
            e[j] = (uint8_t)(a >> (8 * j));
        for (int j = 0; j < 4; j++)
            e[8 + j] = (uint8_t)(BDL_CHUNK >> (8 * j));
    }
    __sync_synchronize();
}

static int hda_acpi_locate(uint64_t* pa, uint32_t* map_size, uint32_t* irq) {
    dgx_acpi_device_t dev;
    memset(&dev, 0, sizeof(dev));
    strcpy(dev.hid, "NVDA2014");
    dev.uid = 0;
    if (syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_ACPI_FIND,
                (ewokos_addr_t)&dev, sizeof(dev)) != 0 ||
            !dev.present || dev.mem_count == 0)
        return -1;
    *pa = dev.mem_base[0];
    *map_size = dev.mem_size[0] < HDA_BAR_SIZE ?
            (uint32_t)dev.mem_size[0] : HDA_BAR_SIZE;
    if (irq)
        *irq = dev.irq_count ? dev.irq[0] : 0;
    return 0;
}

static int hda_hw_init(void) {
    if (_hw_ok)
        return 0;
    uint64_t hda_pa = 0;
    uint32_t hda_map_size = 0, hda_irq = 0;
    if (hda_acpi_locate(&hda_pa, &hda_map_size, &hda_irq) != 0) {
        klog("hdad: ACPI NVDA2014:0 not found\n");
        return -1;
    }
    klog("hdad: acpi base=0x%llx size=0x%x irq=%u\n",
            (unsigned long long)hda_pa, (unsigned)hda_map_size,
            (unsigned)hda_irq);
    ewokos_addr_t mapped = syscall3(SYS_MEM_MAP_NOCACHE, HDA_VA,
            (ewokos_addr_t)hda_pa, (ewokos_addr_t)hda_map_size);
    if (mapped != HDA_VA) {
        klog("hdad: HDA map failed 0x%llx\n", (unsigned long long)mapped);
        return -1;
    }
    _regs = (volatile uint8_t*)(uintptr_t)HDA_VA;
    int ready = 0;
    for (int attempt = 0; attempt < 20; attempt++) {
        if (hda_reset() == 0) {
            wr32(HDA_INTCTL, 0);
            wr32(HDA_INTSTS, 0xffffffffu);
            if (hda_corb_init() == 0 &&
                    hda_verb8(0x0f00u, 0, 0x00u) == CODEC_VENDOR_ID) {
                ready = 1;
                break;
            }
        }
        usleep(2000);
    }
    if (!ready) {
        klog("hdad: HDA codec probe failed\n");
        return -1;
    }
    _conv_pcm = hda_verb8(0x0f00u, CONV_NODE, 0x0au); /* AC_PAR_PCM */
    _conv_fmt = hda_verb8(0x0f00u, CONV_NODE, 0x0bu); /* AC_PAR_STREAM */
    _conv_wcap = hda_verb8(0x0f00u, CONV_NODE, 0x09u); /* Audio Widget Caps */
    klog("hdad: caps pcm=%08x fmt=%08x wcap=%08x\n",
            (unsigned)_conv_pcm, (unsigned)_conv_fmt,
            (unsigned)_conv_wcap);
    ewokos_addr_t raw = dma_alloc(0x14000);
    if (raw == 0) {
        klog("hdad: DMA alloc failed\n");
        return -1;
    }
    _dma = (uint8_t*)(uintptr_t)raw;
    memset(_dma, 0, 0x14000);
    _bdl = _dma;
    _bdl_pa = dma_phy_addr(raw);
    _ring = _dma + 0x1000;
    _ring_pa = _bdl_pa + 0x1000;
    fill_bdl();
    uint32_t gcap = rd16(HDA_GCAP);
    uint32_t in_streams = (gcap >> 8) & 0x0fu;
    _sd_base = 0x80u + in_streams * 0x20u;
    _hw_ok = 1;
    klog("hdad: ready gcap=%04x sd=%x codec=%08x\n",
            (unsigned)gcap, (unsigned)_sd_base,
            (unsigned)hda_verb8(0x0f00u, 0, 0x00u));
    return 0;
}

static int configure_codec(void) {
    if (hda_verb8(0x0705u, 0x01, 0x00) == 0xffffffffu)
        return -1;
    hda_verb8(0x0705u, CONV_NODE, 0x00); /* converter D0 */
    hda_verb8(0x0705u, PIN_NODE, 0x00);  /* pin D0 */
    hda_verb8(0x0701u, PIN_NODE, 0x00);  /* pin connects converter 0x08 */
    hda_verb8(0x0707u, PIN_NODE, 0x40);  /* output enable */
    hda_verb16(0x0200u, CONV_NODE, _fmt);
    hda_verb8(0x0706u, CONV_NODE, (uint8_t)(STREAM_TAG << 4));
    return 0;
}

static void stream_stop(void) {
    if (!_hw_ok)
        return;
    uint32_t c = rd32(_sd_base + 0x00u);
    wr32(_sd_base + 0x00u, c & ~0x02u);
    _running = 0;
}

static int stream_prepare(void) {
    if (!_configured)
        return -EIO;
    if (hda_hw_init() != 0)
        return -EIO;
    stream_stop();
    uint32_t sd = _sd_base;
    uint32_t c = rd32(sd + 0x00u);
    wr32(sd + 0x00u, c & ~(0x1fu | 0x02u));
    wr32(sd + 0x00u, rd32(sd + 0x00u) | 0x01u);
    for (int i = 0; i < 200; i++) {
        if (rd32(sd + 0x00u) & 0x01u)
            break;
        usleep(100);
    }
    wr32(sd + 0x00u, rd32(sd + 0x00u) & ~0x01u);
    for (int i = 0; i < 200; i++) {
        if (!(rd32(sd + 0x00u) & 0x01u))
            break;
        usleep(100);
    }
    memset(_ring, 0, RING_SIZE);
    if (configure_codec() != 0) {
        /* another diagnostic may have reset the controller/CORB; recover */
        if (hda_reset() != 0 || hda_corb_init() != 0 ||
                configure_codec() != 0)
            return -EIO;
    }
    c = rd32(sd + 0x00u);
    c &= ~((0x0fu << 20) | 0x1eu | 0x02u | 0x01u);
    c |= (STREAM_TAG & 0x0fu) << 20;
    wr32(sd + 0x00u, c);
    wr32(sd + 0x08u, RING_SIZE);
    wr16(sd + 0x12u, _fmt);
    wr16(sd + 0x0cu, BDL_ENTRIES - 1u);
    wr32(sd + 0x18u, (uint32_t)_bdl_pa);
    wr32(sd + 0x1cu, (uint32_t)(_bdl_pa >> 32));
    _written = 0;
    _consumed = 0;
    _last_lpib = 0;
    __sync_synchronize();
    wr32(sd + 0x00u, rd32(sd + 0x00u) | 0x02u);
    _running = 1;
    klog("hdad: started sd=%x fmt=%04x lpib=%u\n",
            (unsigned)sd, (unsigned)rd16(sd + 0x12u),
            (unsigned)rd32(sd + 0x04u));
    return 0;
}

static void update_pos(void) {
    if (!_running)
        return;
    uint32_t lpib = rd32(_sd_base + 0x04u) & (RING_SIZE - 1u);
    if (lpib < _last_lpib)
        _consumed += RING_SIZE - _last_lpib + lpib;
    else
        _consumed += lpib - _last_lpib;
    _last_lpib = lpib;
    if (_written < _consumed)
        _written = _consumed;
}

static int ring_free(void) {
    update_pos();
    uint64_t used = _written - _consumed;
    if (used >= RING_SIZE)
        return 0;
    return (int)(RING_SIZE - used);
}

static int sound_write(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
        const void* buf, int size, off_t offset, void* p) {
    (void)dev; (void)fd; (void)from_pid; (void)info; (void)offset; (void)p;
    if (size <= 0)
        return 0;
    if (!_running)
        return -1;
    int free = ring_free();
    for (int i = 0; free <= 0 && i < 2000; i++) {
        usleep(1000);
        free = ring_free();
    }
    if (free <= 0)
        return 0;
    int n = size < free ? size : free;
    uint32_t off = (uint32_t)(_written % RING_SIZE);
    uint32_t chunk = (uint32_t)n;
    if (off + chunk > RING_SIZE)
        chunk = RING_SIZE - off;
    memcpy(_ring + off, buf, chunk);
    if (chunk < (uint32_t)n)
        memcpy(_ring, (const uint8_t*)buf + chunk, (uint32_t)n - chunk);
    _written += (uint64_t)n;
    __sync_synchronize();
    return n;
}

static int sound_dev_cntl(vdevice_t* dev, int from_pid, int cmd,
        proto_t* in, proto_t* out, void* p) {
    (void)dev; (void)from_pid; (void)p;
    if (cmd == CTRL_PCM_DEV_HW) {
        int32_t sz = 0;
        void* raw = proto_read(in, &sz);
        int ret = -1;
        if (raw != NULL && sz >= (int32_t)sizeof(_cfg)) {
            memcpy(&_cfg, raw, sizeof(_cfg));
            int rb = hda_rate_bits(_cfg.rate);
            int bc = hda_bits_code(_cfg.bit_depth);
            int rcb = hda_rate_cap_bit(_cfg.rate);
            int maxch = hda_max_channels();
            bool caps = (_conv_pcm != 0 && _conv_pcm != 0xffffffffu);
            bool fmt_pcm = (_conv_fmt == 0 || _conv_fmt == 0xffffffffu ||
                    (_conv_fmt & 1u));
            if (bc >= 0 && rcb >= 0 && _cfg.channels >= 1 &&
                    _cfg.channels <= maxch && rb >= 0 && fmt_pcm &&
                    (!caps || ((_conv_pcm & (1u << (16 + bc))) != 0 &&
                               (_conv_pcm & (1u << rcb)) != 0)) &&
                    _cfg.period_size > 0 && _cfg.period_count > 0) {
                _fmt = (uint16_t)((uint16_t)(_cfg.channels - 1) |
                        ((uint16_t)bc << 4) | (uint16_t)rb);
                _configured = 1;
                ret = 0;
            }
        }
        PF->init(out)->addi(out, ret);
        return 0;
    }
    if (cmd == CTRL_PCM_DEV_HW_FREE) {
        stream_stop();
        _configured = 0;
        PF->init(out)->addi(out, 0);
        return 0;
    }
    if (cmd == CTRL_PCM_DEV_PRPARE) {
        int ret = stream_prepare();
        PF->init(out)->addi(out, ret);
        return 0;
    }
    if (cmd == CTRL_PCM_BUF_AVAIL) {
        int ret = _running ? ring_free() : -EPIPE;
        PF->init(out)->addi(out, ret);
        return 0;
    }
    if (cmd == CTRL_PCM_DEV_STATS) {
        update_pos();
        PF->init(out)->addi(out, _running);
        PF->addi(out, (int32_t)_written);
        PF->addi(out, (int32_t)_consumed);
        PF->addi(out, (int32_t)_last_lpib);
        return 0;
    }
    return -1;
}

static int sound_close(vdevice_t* dev, int fd, int from_pid, uint32_t node,
        fsinfo_t* info, void* p) {
    (void)dev; (void)fd; (void)from_pid; (void)node; (void)info; (void)p;
    /* Drain queued audio so short WAVs are not cut off by an immediate stop;
       bound the wait so a stuck/muted stream cannot pin the worker. */
    for (uint32_t waited = 0; _running && waited < 2000u; waited += 2u) {
        update_pos();
        if (_written <= _consumed)
            break;
        usleep(2000);
    }
    stream_stop();
    return 0;
}

int main(int argc, char** argv) {
    const char* mnt = (argc > 1) ? argv[1] : "/dev/sound0";
    (void)hda_hw_init();
    vdevice_t dev;
    memset(&dev, 0, sizeof(dev));
    strcpy(dev.desc, "hdad");
    dev.write = sound_write;
    dev.dev_cntl = sound_dev_cntl;
    dev.close = sound_close;
    device_run(&dev, mnt, FS_TYPE_CHAR, 0666, false);
    return 0;
}
