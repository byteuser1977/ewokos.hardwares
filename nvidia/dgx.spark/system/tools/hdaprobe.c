#include <stdio.h>
#include <stdint.h>
#include <unistd.h>
#include <ewoksys/syscall.h>
#include <dgx_diag.h>
#include <dgx_spark.h>
#include <string.h>

#define HDA_VA   0x68D00000ULL
#define HDA_SIZE 0x2000u

static inline uint32_t rd32(volatile uint8_t* m, uint32_t off) {
    return *(volatile uint32_t*)(m + off);
}
static inline uint16_t rd16(volatile uint8_t* m, uint32_t off) {
    return *(volatile uint16_t*)(m + off);
}
static inline uint8_t rd8(volatile uint8_t* m, uint32_t off) {
    return *(volatile uint8_t*)(m + off);
}
static inline void wr32(volatile uint8_t* m, uint32_t off, uint32_t v) {
    *(volatile uint32_t*)(m + off) = v;
}
static inline void wr16(volatile uint8_t* m, uint32_t off, uint16_t v) {
    *(volatile uint16_t*)(m + off) = v;
}
static inline void wr8(volatile uint8_t* m, uint32_t off, uint8_t v) {
    *(volatile uint8_t*)(m + off) = v;
}

static uint32_t hda_cmd(volatile uint8_t* m, volatile uint32_t* corb,
        volatile uint32_t* rirb, uint16_t wp, uint32_t cmd) {
    int i;
    corb[wp] = cmd;
    __sync_synchronize();
    wr16(m, 0x48, wp);
    __sync_synchronize();
    for (i = 0; i < 1000; i++) {
        if ((rd16(m, 0x58) & 0x7fffu) == wp)
            return rirb[wp * 2u];
        usleep(1000);
    }
    return 0;
}

int main(void) {
    ewokos_addr_t mapped;
    volatile uint8_t* m;
    uint16_t gcap, states, states_rst;
    uint8_t vmin, vmaj, corbsz, rirbsz;
    uint32_t gctl, gctl_rst;
    uint32_t vendor = 0, subsys = 0, rev = 0, nodes = 0, fgtype = 0;
    uint32_t afgcap = 0, subnodes = 0;
    uint32_t afg_pcm = 0, afg_stream = 0;
    uint32_t conv_pcm = 0, conv_stream = 0, conv_wcap = 0;
    int wout = 0, win = 0, wmix = 0, wsel = 0, wpin = 0, wother = 0;
    uint32_t wmask = 0;
    uint32_t pcm_lpib = 0, pcm_sts = 0;
    int pcm_ok = 0;
    int ok;
    uint32_t corbl_s, corbu_s, rirbl_s, rirbu_s;
    uint16_t corbwp_s, rintcnt_s;
    uint8_t corbctl_s, rirbctl_s, corbsz_s, rirbsz_s;
    uint32_t sd_cmd_s;

    dgx_acpi_device_t acpi;
    uint64_t hda_pa;
    uint32_t hda_map_size;

    memset(&acpi, 0, sizeof(acpi));
    strcpy(acpi.hid, "NVDA2014");
    acpi.uid = 0;
    ewokos_addr_t ar = syscall3(SYS_PLATFORM_CTL, DGX_PLATFORM_ACPI_FIND,
                (ewokos_addr_t)&acpi, sizeof(acpi));
    if (ar != 0 || !acpi.present || acpi.mem_count == 0) {
        dgx_out("hdaprobe: ACPI NVDA2014:0 not found ret=0x%llx present=%u mem=%u\n",
                (unsigned long long)ar, (unsigned)acpi.present,
                (unsigned)acpi.mem_count);
        return 1;
    }
    hda_pa = acpi.mem_base[0];
    hda_map_size = acpi.mem_size[0] < HDA_SIZE ?
            (uint32_t)acpi.mem_size[0] : HDA_SIZE;
    dgx_out("hdaprobe: acpi hda base=0x%llx size=0x%llx irq=%u map=0x%x\n",
            (unsigned long long)hda_pa,
            (unsigned long long)acpi.mem_size[0],
            acpi.irq_count ? acpi.irq[0] : 0u,
            (unsigned)hda_map_size);
    mapped = syscall3(SYS_MEM_MAP_NOCACHE, (ewokos_addr_t)HDA_VA,
            (ewokos_addr_t)hda_pa, (ewokos_addr_t)hda_map_size);
    if (mapped != (ewokos_addr_t)HDA_VA) {
        dgx_out("hdaprobe: map failed ret=0x%llx\n",
                (unsigned long long)mapped);
        return 1;
    }
    m = (volatile uint8_t*)(uintptr_t)HDA_VA;
    gcap = rd16(m, 0x00);
    vmin = rd8(m, 0x02);
    vmaj = rd8(m, 0x03);
    states = rd16(m, 0x0E);
    gctl = rd32(m, 0x08);
    corbsz = rd8(m, 0x4E);
    rirbsz = rd8(m, 0x5E);
    corbl_s = rd32(m, 0x40);
    corbu_s = rd32(m, 0x44);
    corbwp_s = rd16(m, 0x48);
    corbctl_s = rd8(m, 0x4C);
    corbsz_s = rd8(m, 0x4E);
    rirbl_s = rd32(m, 0x50);
    rirbu_s = rd32(m, 0x54);
    rintcnt_s = rd16(m, 0x5A);
    rirbctl_s = rd8(m, 0x5C);
    rirbsz_s = rd8(m, 0x5E);
    sd_cmd_s = rd32(m, 0x100);
    /* one-shot reset pulse to see whether a codec answers, then restore */
    *(volatile uint32_t*)(m + 0x08) = gctl | 1u;
    __sync_synchronize();
    usleep(2000);
    states_rst = rd16(m, 0x0E);
    gctl_rst = rd32(m, 0x08);
    if (states_rst & 1u) {
        ewokos_addr_t dma = syscall1(SYS_DMA_ALLOC, 8192);
        if (dma != 0) {
            ewokos_addr_t pa = syscall1(SYS_DMA_PHY_ADDR, dma);
            volatile uint32_t* corb = (volatile uint32_t*)(uintptr_t)dma;
            volatile uint32_t* rirb = (volatile uint32_t*)(uintptr_t)(dma + 2048);
            int i;
            memset((void*)corb, 0, 8192);
            wr32(m, 0x40, (uint32_t)pa);
            wr32(m, 0x44, (uint32_t)(pa >> 32));
            wr8(m, 0x4E, 2); /* 256 entries */
            wr16(m, 0x48, 0); /* CORBWP */
            wr16(m, 0x4A, 0x8000);
            usleep(1000);
            wr16(m, 0x4A, 0);
            wr8(m, 0x4C, 2); /* CORB RUN */
            wr32(m, 0x50, (uint32_t)(pa + 2048));
            wr32(m, 0x54, (uint32_t)((pa + 2048) >> 32));
            wr8(m, 0x5E, 2);
            wr16(m, 0x58, 0x8000);
            wr16(m, 0x5A, 1);
            wr8(m, 0x5C, 2); /* RIRB DMA enable */
            __sync_synchronize();
            usleep(10000);
            (void)i;
            vendor = hda_cmd(m, corb, rirb, 1, 0x000F0000u);
            subsys = hda_cmd(m, corb, rirb, 2, 0x000F0001u);
            rev = hda_cmd(m, corb, rirb, 3, 0x000F0002u);
            nodes = hda_cmd(m, corb, rirb, 4, 0x000F0004u);
            fgtype = hda_cmd(m, corb, rirb, 5, 0x001F0005u);
            afgcap = hda_cmd(m, corb, rirb, 6, 0x001F0008u);
            subnodes = hda_cmd(m, corb, rirb, 7, 0x001F0004u);
            /* AC_PAR_PCM / AC_PAR_STREAM live on the Audio Function Group */
            afg_pcm = hda_cmd(m, corb, rirb, 8, 0x001F000Au);
            afg_stream = hda_cmd(m, corb, rirb, 9, 0x001F000Bu);
            {
                uint32_t start = (subnodes >> 16) & 0x7fffu;
                uint32_t cnt = subnodes & 0x7fffu;
                uint32_t k;
                if (cnt > 32u) cnt = 32u;
                for (k = 0; k < cnt; k++) {
                    uint32_t nid = start + k;
                    uint32_t wc = hda_cmd(m, corb, rirb,
                            (uint16_t)(10u + k),
                            (nid << 20) | 0x000F0009u);
                    uint32_t t = (wc >> 20) & 0xfu;
                    if (nid == 0x08u)
                        conv_wcap = wc;
                    wmask |= (1u << k);
                    if (t == 0) wout++;
                    else if (t == 1) win++;
                    else if (t == 2) wmix++;
                    else if (t == 3) wsel++;
                    else if (t == 4) wpin++;
                    else wother++;
                }
                conv_pcm = hda_cmd(m, corb, rirb, (uint16_t)(10u + cnt),
                        0x008F000Au);   /* AC_PAR_PCM */
                conv_stream = hda_cmd(m, corb, rirb, (uint16_t)(11u + cnt),
                        0x008F000Bu);   /* AC_PAR_STREAM */
            }
            wr8(m, 0x5C, 0);
            wr8(m, 0x4C, 0);
            usleep(1000);
            /* restore CORB/RIRB so an active hdad keeps sending codec verbs */
            wr32(m, 0x40, corbl_s);
            wr32(m, 0x44, corbu_s);
            wr32(m, 0x50, rirbl_s);
            wr32(m, 0x54, rirbu_s);
            wr8(m, 0x4E, corbsz_s);
            wr8(m, 0x5E, rirbsz_s);
            wr16(m, 0x4A, 0x8000);
            usleep(1000);
            wr16(m, 0x4A, 0);
            wr16(m, 0x58, 0x8000);
            wr16(m, 0x48, corbwp_s);
            wr16(m, 0x5A, rintcnt_s ? rintcnt_s : 1);
            wr8(m, 0x5C, rirbctl_s ? rirbctl_s : 2);
            wr8(m, 0x4C, corbctl_s ? corbctl_s : 2);
            __sync_synchronize();
            for (i = 0; i < 100; i++) {
                if ((rd16(m, 0x58) & 0x7fffu) == (corbwp_s & 0x7fffu))
                    break;
                usleep(100);
            }
            if (sd_cmd_s & 2u) {
                /* hdad already drives stream 0x100: observe, never touch it */
                pcm_lpib = rd32(m, 0x104);
                pcm_sts = rd8(m, 0x103);
                pcm_ok = (pcm_lpib > 0u) || ((sd_cmd_s & 2u) != 0);
            }
            else {
                /* PCM output stream 0 descriptor (SDO0 = 0x100); silent 4KB */
                memset((void*)corb, 0, 8192);
                *(uint64_t*)(uintptr_t)dma = (uint64_t)(pa + 4096);
                *(uint32_t*)(uintptr_t)(dma + 8) = 4096u;
                *(uint32_t*)(uintptr_t)(dma + 12) = 0u;
                __sync_synchronize();
                wr32(m, 0x100, 0);
                wr8(m, 0x103, 0x1cu);
                wr32(m, 0x100, 1u);
                for (i = 0; i < 1000; i++) {
                    if (rd32(m, 0x100) & 1u) break;
                    usleep(10);
                }
                wr32(m, 0x100, 0);
                for (i = 0; i < 1000; i++) {
                    if (!(rd32(m, 0x100) & 1u)) break;
                    usleep(10);
                }
                wr8(m, 0x103, 0x1cu);
                wr32(m, 0x100, 1u << 20); /* stream tag 1 */
                wr32(m, 0x108, 4096u);      /* CBL */
                wr16(m, 0x112, 0x0011u);    /* 48k, 16-bit, stereo */
                wr16(m, 0x10c, 0u);         /* LVI=0 */
                wr32(m, 0x118, (uint32_t)pa);
                wr32(m, 0x11c, (uint32_t)(pa >> 32));
                __sync_synchronize();
                usleep(1000);
                wr32(m, 0x100, (1u << 20) | 2u); /* DMA start */
                usleep(10000);
                pcm_lpib = rd32(m, 0x104);
                pcm_sts = rd8(m, 0x103);
                wr32(m, 0x100, 1u << 20);
                wr8(m, 0x103, 0x1cu);
                pcm_ok = (pcm_lpib > 0u);
            }
            syscall1(SYS_DMA_FREE, dma);
        }
    }
    *(volatile uint32_t*)(m + 0x08) = gctl;
    __sync_synchronize();
    ok = (gcap != 0xffffu) && (gcap != 0u) && (states != 0xffffu);
    dgx_out("hdaprobe: gcap=0x%04x ver=%u.%u states=0x%04x states_rst=0x%04x vendor=0x%08x subsys=0x%08x rev=0x%08x nodes=0x%08x fgtype=0x%08x afgcap=0x%08x subnodes=0x%08x widgets=%d/%d/%d/%d/%d/%d wmask=0x%08x gctl=0x%08x gctl_rst=0x%08x pcm_lpib=%u pcm_sts=0x%02x pcm_ok=%d corbsize=0x%02x rirbsize=0x%02x ok=%d\n",
            gcap, vmaj, vmin, states, states_rst, vendor, subsys, rev,
            nodes, fgtype, afgcap, subnodes, wout, win, wmix, wsel, wpin,
            wother, wmask, gctl, gctl_rst, pcm_lpib, pcm_sts, pcm_ok,
            corbsz, rirbsz, ok);
    dgx_out("hdaprobe: afg_pcm=0x%08x afg_stream=0x%08x conv_pcm=0x%08x conv_stream=0x%08x conv_wcap=0x%08x\n",
            afg_pcm, afg_stream, conv_pcm, conv_stream, conv_wcap);
    return ok ? 0 : 1;
}
