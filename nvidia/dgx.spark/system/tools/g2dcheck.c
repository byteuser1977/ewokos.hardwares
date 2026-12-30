#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/stat.h>
#include <ewoksys/klog.h>
#include <graph/graph.h>
#include <g2dclient/g2dclient.h>
#include <bsp/bsp_gpu.h>
#include <dgx_diag.h>


static uint32_t scale_lerp_rb(uint32_t a, uint32_t b, uint32_t w1) {
    uint32_t w0 = 256u - w1;
    return ((((a & 0x00FF00FFu) * w0 + (b & 0x00FF00FFu) * w1 + 0x00800080u) >> 8) & 0x00FF00FFu);
}
static uint32_t scale_lerp_ga(uint32_t a, uint32_t b, uint32_t w1) {
    uint32_t w0 = 256u - w1;
    return ((((((a >> 8) & 0x00FF00FFu) * w0 + ((b >> 8) & 0x00FF00FFu) * w1
               + 0x00800080u) >> 8) & 0x00FF00FFu) << 8);
}
static void scale_axis(uint32_t len, uint32_t pos, uint32_t* i0,
        uint32_t* i1, uint32_t* w8) {
    uint32_t maxv = len ? len - 1u : 0u;
    uint32_t base = pos >> 16;
    uint32_t f = pos & 0xFFFFu;
    uint32_t next = base + 1u;
    if (base >= maxv) { base = maxv; next = maxv; f = 0; }
    else if (next > maxv) next = maxv;
    *i0 = base; *i1 = next; *w8 = (f + 128u) >> 8;
}

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    struct stat st;
    int mounted = 0;
    uint32_t i, j, n = 64u * 64u, fm = 0, bm = 0;
    graph_t *a, *b;
    g2d_canvas_t ac, bc;
    g2d_fill_req_t fr;
    g2d_blit_req_t br;
    uint32_t fcol = 0xaabbccddu, tcol = 0x11223344u;
    int rf, rb, rs = -1;
    uint32_t sm = 0, pxm = 0;
    for (i = 0; i < 400; i++) {
        if (stat("/dev/g2d", &st) == 0) { mounted = 1; break; }
        usleep(100000);
    }
    if (!mounted) {
        dgx_out("g2dcheck: /dev/g2d not mounted\n");
        return 1;
    }
    mounted = 0;
    for (i = 0; i < 400; i++) {
        if (stat("/dev/gpu", &st) == 0) { mounted = 1; break; }
        usleep(100000);
    }
    if (!mounted) {
        dgx_out("g2dcheck: /dev/gpu not mounted\n");
        return 1;
    }
    a = graph_new_shm(64, 64);
    b = graph_new_shm(64, 64);
    if (a == NULL || b == NULL) {
        dgx_out("g2dcheck: shm alloc failed\n");
        return 1;
    }
    for (j = 0; j < n; j++) {
        a->buffer[j] = tcol;
        b->buffer[j] = 0;
    }
    ac = g2d_canvas(a->shm_id, 64 * 64 * 4, 64, 64);
    bc = g2d_canvas(b->shm_id, 64 * 64 * 4, 64, 64);
    g2d_fill_req_init(&fr, bc, g2d_rect(0, 0, 64, 64), fcol);
    rf = g2d_fill_rect(&fr);
    for (j = 0; j < n; j++)
        if (b->buffer[j] == fcol) fm++;
    g2d_blit_req_init(&br, bc, ac, g2d_rect(0, 0, 64, 64),
            g2d_rect(0, 0, 64, 64), 0xff);
    rb = g2d_blit(&br);
    for (j = 0; j < n; j++)
        if (b->buffer[j] == tcol) bm++;
    dgx_out("g2dcheck: fill ret=%d match=%u/%u blit ret=%d match=%u/%u p0=0x%x\n",
            rf, fm, n, rb, bm, n, b->buffer[0]);
    {
        uint64_t dpa = 0;
        volatile uint32_t* pd = (volatile uint32_t*)bsp_gpu_dma_alloc(64 * 64 * 4, &dpa);
        int rp = -1, rc = -1;
        uint32_t pm = 0, cm = 0;
        if (pd != NULL) {
            g2d_clean_req_t cr;
            g2d_blit_to_phy_req_t pr;
            for (j = 0; j < n; j++) pd[j] = 0;
            g2d_blit_to_phy_req_init(&pr, ac, g2d_rect(0, 0, 64, 64),
                    dpa, 64 * 64 * 4, 64, 64, 64 * 4, g2d_rect(0, 0, 64, 64));
            rp = g2d_blit_to_phy(&pr);
            for (j = 0; j < n; j++)
                if (pd[j] == tcol) pm++;
            g2d_clean_req_init(&cr, bc, g2d_rect(0, 0, 64, 64), fcol);
            rc = g2d_clean_rect(&cr);
            for (j = 0; j < n; j++)
                if (b->buffer[j] == fcol) cm++;
            dgx_out("g2dcheck: blt_phy ret=%d match=%u/%u clean ret=%d match=%u/%u\n",
                    rp, pm, n, rc, cm, n);
            bsp_gpu_dma_free((void*)(uintptr_t)pd);
        }
    }
    {
        graph_t* sc = graph_new_shm(2, 2);
        graph_t* dc = graph_new_shm(64, 64);
        if (sc != NULL && dc != NULL) {
            g2d_scale_to_req_t sr;
            uint32_t red = 0xffff0000u, green = 0xff00ff00u;
            uint32_t blue = 0xff0000ffu, white = 0xffffffffu;
            sc->buffer[0] = red; sc->buffer[1] = green;
            sc->buffer[2] = blue; sc->buffer[3] = white;
            memset(dc->buffer, 0, 64 * 64 * 4);
            g2d_scale_to_req_init(&sr,
                    g2d_canvas(sc->shm_id, 2 * 2 * 4, 2, 2),
                    g2d_canvas(dc->shm_id, 64 * 64 * 4, 64, 64));
            rs = g2d_scale_to(&sr);
            if (dc->buffer[0] == red) sm++;
            if (dc->buffer[63] == green) sm++;
            if (dc->buffer[63 * 64] == blue) sm++;
            if (dc->buffer[63 * 64 + 63] == white) sm++;
            {
                uint32_t pu = (uint32_t)((((uint64_t)(2u - 1u) << 15) + 64u - 2u) / (64u - 1u));
                uint32_t yy, xx;
                for (yy = 0; yy < 64; yy++) {
                    uint32_t sy = (uint32_t)(((uint64_t)yy * pu) >> 15);
                    for (xx = 0; xx < 64; xx++) {
                        uint32_t sx = (uint32_t)(((uint64_t)xx * pu) >> 15);
                        if (dc->buffer[yy * 64 + xx] == sc->buffer[sy * 2 + sx])
                            pxm++;
                    }
                }
            }
            dgx_out("g2dcheck: scale ret=%d corners=%u/4 pixels=%u/4096 c0=0x%x c1=0x%x c2=0x%x c3=0x%x\n",
                    rs, sm, pxm, dc->buffer[0], dc->buffer[63],
                    dc->buffer[63 * 64], dc->buffer[63 * 64 + 63]);
        } else {
            dgx_out("g2dcheck: scale shm alloc failed\n");
        }
        if (sc) graph_free(sc);
        if (dc) graph_free(dc);
    }
    graph_free(a);
    graph_free(b);
    return (rf == 0 && fm == n && rb == 0 && bm == n &&
            rs == 0 && sm == 4 && pxm == 4096) ? 0 : 1;
}
