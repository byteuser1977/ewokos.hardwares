#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <ewoksys/vdevice.h>
#include <ewoksys/proto.h>
#include <dgx_diag.h>

#define CTRL_PCM_DEV_HW      0xF0
#define CTRL_PCM_DEV_HW_FREE 0xF1
#define CTRL_PCM_DEV_PRPARE  0xF2
#define CTRL_PCM_BUF_AVAIL   0xF3
#define CTRL_PCM_DEV_STATS   0x100

struct pcm_config {
    int bit_depth;
    int rate;
    int channels;
    int period_size;
    int period_count;
    int start_threshold;
    int stop_threshold;
};

static int pcm_cntl(const char* name, int cmd, struct pcm_config* cfg, int* vals, int nvals) {
    proto_t in, out;
    PF->init(&in);
    if (cfg != NULL)
        PF->add(&in, cfg, sizeof(*cfg));
    PF->init(&out);
    int r = dev_cntl(name, cmd, &in, &out);
    for (int i = 0; i < nvals; i++)
        vals[i] = (r == 0) ? proto_read_int(&out) : -1;
    PF->clear(&in);
    PF->clear(&out);
    return r;
}

int main(void) {
    const char* name = "/dev/sound0";
    struct stat st;
    int fd = -1;
    for (int i = 0; i < 100; i++) {
        if (stat(name, &st) == 0) {
            fd = open(name, O_RDWR);
            if (fd >= 0)
                break;
        }
        usleep(100000);
    }
    if (fd < 0) {
        dgx_out("hdachk: %s not available\n", name);
        return 1;
    }
    struct fmt_test {
        int bits;
        int rate;
        int ch;
        int frames;
        int expect_ok;
    } tests[] = {
        { 16, 48000, 2, 4096, 1 },
        { 16, 44100, 1, 2048, 1 },
        { 20, 48000, 2, 2048, 1 },
        { 24, 48000, 2, 2048, 1 },
        { 24, 96000, 2, 2048, 1 },
        { 16, 24000, 2, 2048, 1 },
        { 16, 32000, 2, 2048, 1 },
        { 24, 88200, 2, 2048, 1 },
        { 24, 176400, 2, 2048, 1 },
        { 16, 48000, 8, 1024, 1 },
        { 32, 48000, 2, 1024, 0 },
        { 8,  8000,  1, 4096, 0 },
        { 16, 8000,  1, 2048, 0 },
        { 16, 192000, 2, 1024, 0 },
        { 16, 48000, 9, 512,  0 },
    };
    const int ntests = (int)(sizeof(tests) / sizeof(tests[0]));
    const int max_bytes = 16384;
    uint8_t* buf = (uint8_t*)malloc((size_t)max_bytes);
    if (buf == NULL) {
        close(fd);
        dgx_out("hdachk: alloc failed\n");
        return 1;
    }
    for (int k = 0; k < max_bytes; k++)
        buf[k] = (uint8_t)((k * 37) & 0x7f);
    int v[4] = {0};
    int ok = 1;
    int passed = 0;
    int primary_ok = 0;
    for (int t = 0; t < ntests; t++) {
        struct pcm_config cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.bit_depth = tests[t].bits;
        cfg.rate = tests[t].rate;
        cfg.channels = tests[t].ch;
        cfg.period_size = 1024;
        cfg.period_count = 4;
        cfg.start_threshold = 1024;
        memset(v, 0, sizeof(v));
        (void)pcm_cntl(name, CTRL_PCM_DEV_HW_FREE, NULL, v, 1);
        memset(v, 0, sizeof(v));
        int r = pcm_cntl(name, CTRL_PCM_DEV_HW, &cfg, v, 1);
        int hw = (r == 0) ? v[0] : -1;
        if (!tests[t].expect_ok) {
            int tok = (hw != 0);
            dgx_out("hdachk: reject bits=%d ch=%d rate=%d hw=%d ok=%d\n",
                    tests[t].bits, tests[t].ch, tests[t].rate, hw, tok);
            if (tok)
                passed++;
            else
                ok = 0;
            continue;
        }
        memset(v, 0, sizeof(v));
        r = pcm_cntl(name, CTRL_PCM_DEV_PRPARE, NULL, v, 1);
        int prep = (r == 0) ? v[0] : -1;
        int bytes = tests[t].frames * tests[t].ch * ((tests[t].bits + 7) / 8);
        int total = 0;
        while (total < bytes) {
            int n = (int)write(fd, buf + total, (size_t)(bytes - total));
            if (n <= 0)
                break;
            total += n;
        }
        usleep(tests[t].rate <= 8000 ? 200000 : 120000);
        memset(v, 0, sizeof(v));
        r = pcm_cntl(name, CTRL_PCM_DEV_STATS, NULL, v, 4);
        int running = (r == 0) ? v[0] : 0;
        int consumed = (r == 0) ? v[2] : -1;
        int lpib = (r == 0) ? v[3] : -1;
        memset(v, 0, sizeof(v));
        r = pcm_cntl(name, CTRL_PCM_BUF_AVAIL, NULL, v, 1);
        int avail = (r == 0) ? v[0] : -1;
        int tok = (hw == 0 && prep == 0 && total == bytes && running == 1 &&
                lpib > 0 && consumed > 0 && avail >= 0);
        if (t == 0) {
            primary_ok = tok;
            dgx_out("hdachk: hw=%d prep=%d wr=%d lpib=%d cons=%d avail=%d ok=%d\n",
                    hw, prep, total, lpib, consumed, avail, tok);
        }
        else {
            dgx_out("hdachk: fmt bits=%d ch=%d rate=%d wr=%d lpib=%d cons=%d ok=%d\n",
                    tests[t].bits, tests[t].ch, tests[t].rate, total,
                    lpib, consumed, tok);
        }
        if (tok)
            passed++;
        else
            ok = 0;
    }
    dgx_out("hdachk: formats=%d/%d\n", passed, ntests);
    if (ok && primary_ok)
        dgx_out("hdachk: done ok=1\n");
    else
        dgx_out("hdachk: done ok=0\n");
    free(buf);
    close(fd);
    return (ok && primary_ok) ? 0 : 1;
}
