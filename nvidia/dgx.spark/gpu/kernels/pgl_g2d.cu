/* GB10 GPU 2D kernels for g2dd BSP offload (bit-exact with arch_g2d_*).
 * 1D block mapping: threadIdx.x + blockIdx.x*blockDim.x, row = blockIdx.y. */
typedef unsigned int u32;

static __device__ __forceinline__ u32 div255(u32 v)
{
    return (v + 1u + (v >> 8)) >> 8;
}

static __device__ __forceinline__ u32 blend_argb(u32 d, u32 a, u32 r, u32 g, u32 b)
{
    u32 oa = (d >> 24) & 0xffu;
    if (oa == 0u)
        return (a << 24) | (r << 16) | (g << 8) | b;
    u32 dr = (d >> 16) & 0xffu;
    u32 dg = (d >> 8) & 0xffu;
    u32 db = d & 0xffu;
    u32 inv = 255u - a;
    oa = oa + div255((255u - oa) * a);
    dr = div255(r * a + dr * inv);
    dg = div255(g * a + dg * inv);
    db = div255(b * a + db * inv);
    return (oa << 24) | (dr << 16) | (dg << 8) | db;
}

extern "C" __global__ void g2d_fill_alpha(u32 *dst, u32 w, u32 h, u32 color)
{
    u32 x = blockIdx.x * blockDim.x + threadIdx.x;
    if (x >= w) return;
    u32 a = (color >> 24) & 0xffu;
    if (a == 0u) return;
    u32 r = (color >> 16) & 0xffu;
    u32 g = (color >> 8) & 0xffu;
    u32 b = color & 0xffu;
    for (u32 y = blockIdx.y; y < h; y += 48u) {
        u32 idx = y * w + x;
        dst[idx] = blend_argb(dst[idx], a, r, g, b);
    }
}

extern "C" __global__ void g2d_blit(u32 *dst, const u32 *src,
        u32 sw, u32 sh, u32 dw, u32 dh)
{
    u32 x = blockIdx.x * blockDim.x + threadIdx.x;
    if (x >= dw) return;
    u32 sx = (sw == dw) ? x : (x * sw) / dw;
    if (sx >= sw) sx = sw - 1u;
    for (u32 y = blockIdx.y; y < dh; y += 48u) {
        u32 sy = (sh == dh) ? y : (y * sh) / dh;
        if (sy >= sh) sy = sh - 1u;
        dst[y * dw + x] = src[sy * sw + sx];
    }
}

extern "C" __global__ void g2d_blit_alpha(u32 *dst, const u32 *src,
        u32 sw, u32 sh, u32 dw, u32 dh, u32 alpha)
{
    u32 x = blockIdx.x * blockDim.x + threadIdx.x;
    if (x >= dw) return;
    u32 sx = (sw == dw) ? x : (x * sw) / dw;
    if (sx >= sw) sx = sw - 1u;
    for (u32 y = blockIdx.y; y < dh; y += 48u) {
        u32 sy = (sh == dh) ? y : (y * sh) / dh;
        if (sy >= sh) sy = sh - 1u;
        u32 s = src[sy * sw + sx];
        u32 sa = (s >> 24) & 0xffu;
        if (sa == 0u) continue;
        u32 r = (s >> 16) & 0xffu;
        u32 g = (s >> 8) & 0xffu;
        u32 b = s & 0xffu;
        u32 idx = y * dw + x;
        if (alpha == 0xffu && sa == 0xffu) {
            dst[idx] = s;
            continue;
        }
        u32 eff = (sa * alpha) >> 8;
        if (eff == 0u) continue;
        dst[idx] = blend_argb(dst[idx], eff, r, g, b);
    }
}

extern "C" __global__ void g2d_rot90(u32 *dst, const u32 *src, u32 sw, u32 sh)
{
    u32 x = blockIdx.x * blockDim.x + threadIdx.x;
    if (x >= sh) return;
    for (u32 y = blockIdx.y; y < sw; y += 48u)
        dst[y * sh + x] = src[(sh - 1u - x) * sw + y];
}

extern "C" __global__ void g2d_rot270(u32 *dst, const u32 *src, u32 sw, u32 sh)
{
    u32 x = blockIdx.x * blockDim.x + threadIdx.x;
    if (x >= sh) return;
    for (u32 y = blockIdx.y; y < sw; y += 48u)
        dst[y * sh + x] = src[x * sw + (sw - 1u - y)];
}

extern "C" __global__ void g2d_rot180(u32 *dst, const u32 *src, u32 sw, u32 sh)
{
    u32 x = blockIdx.x * blockDim.x + threadIdx.x;
    if (x >= sw) return;
    for (u32 y = blockIdx.y; y < sh; y += 48u)
        dst[y * sw + x] = src[(sh - 1u - y) * sw + (sw - 1u - x)];
}

static __device__ __forceinline__ int floor_shift14(int v)
{
    if (v >= 0) return v >> 14;
    return -(((-v) + 16383) >> 14);
}

extern "C" __global__ void g2d_rotate_any(u32 *dst, const u32 *src,
        u32 sw, u32 sh, u32 dw, u32 dh, u32 bw, u32 bh,
        u32 uc, u32 us, u32 uscx, u32 uscy, u32 udcx, u32 udcy)
{
    u32 x = blockIdx.x * blockDim.x + threadIdx.x;
    if (x >= dw) return;
    int c = (int)uc;
    int s = (int)us;
    int scx = (int)uscx;
    int scy = (int)uscy;
    int dcx = (int)udcx;
    int dcy = (int)udcy;
    int dx = (int)x * 16384 - dcx;
    for (u32 y = blockIdx.y; y < dh; y += 48u) {
        u32 idx = y * dw + x;
        if (x >= bw || y >= bh) {
            dst[idx] = 0u;
            continue;
        }
        int dy = (int)y * 16384 - dcy;
        float p1 = (float)dx * (float)c + (float)dy * (float)s;
        float p2 = (float)dy * (float)c - (float)dx * (float)s;
        int t1 = (int)(p1 * (1.0f / 16384.0f));
        if ((float)t1 > p1 * (1.0f / 16384.0f)) t1--;
        int t2 = (int)(p2 * (1.0f / 16384.0f));
        if ((float)t2 > p2 * (1.0f / 16384.0f)) t2--;
        int sx = floor_shift14(t1 + scx + 8192);
        int sy = floor_shift14(t2 + scy + 8192);
        if (sx >= 0 && sx < (int)sw && sy >= 0 && sy < (int)sh)
            dst[idx] = src[(u32)sy * sw + (u32)sx];
        else
            dst[idx] = 0u;
    }
}

static __device__ __forceinline__ u32 gauss_w(u32 r, u32 t)
{
    if (r == 1u) {
        if (t == 0u || t == 2u) return 6980u;
        return 51576u;
    }
    if (r == 2u) {
        if (t == 0u || t == 4u) return 3571u;
        if (t == 1u || t == 3u) return 16004u;
        return 26386u;
    }
    if (r == 3u) {
        if (t == 0u || t == 6u) return 2401u;
        if (t == 1u || t == 5u) return 7293u;
        if (t == 2u || t == 4u) return 14205u;
        return 17738u;
    }
    if (t == 0u || t == 8u) return 1811u;
    if (t == 1u || t == 7u) return 4344u;
    if (t == 2u || t == 6u) return 8115u;
    if (t == 3u || t == 5u) return 11808u;
    return 13380u;
}

extern "C" __global__ void g2d_gauss_h(const u32 *src, u32 *tmp,
        u32 w, u32 h, u32 radius)
{
    u32 x = blockIdx.x * blockDim.x + threadIdx.x;
    if (x >= w) return;
    u32 ks = radius * 2u + 1u;
    for (u32 y = blockIdx.y; y < h; y += 48u) {
        u32 sb = 0u, sg = 0u, sr = 0u, sa = 0u;
        for (u32 t = 0u; t < ks; t++) {
            int xx = (int)x + (int)t - (int)radius;
            if (xx < 0) xx = 0;
            if (xx >= (int)w) xx = (int)w - 1;
            u32 p = src[y * w + (u32)xx];
            u32 wv = gauss_w(radius, t);
            sb += (p & 0xffu) * wv;
            sg += ((p >> 8) & 0xffu) * wv;
            sr += ((p >> 16) & 0xffu) * wv;
            sa += ((p >> 24) & 0xffu) * wv;
        }
        tmp[y * w + x] = (((sa + 32768u) >> 16) << 24) |
                         (((sr + 32768u) >> 16) << 16) |
                         (((sg + 32768u) >> 16) << 8) |
                         ((sb + 32768u) >> 16);
    }
}

extern "C" __global__ void g2d_gauss_v(const u32 *tmp, u32 *dst,
        u32 w, u32 h, u32 radius)
{
    u32 x = blockIdx.x * blockDim.x + threadIdx.x;
    if (x >= w) return;
    u32 ks = radius * 2u + 1u;
    for (u32 y = blockIdx.y; y < h; y += 48u) {
        u32 sb = 0u, sg = 0u, sr = 0u, sa = 0u;
        for (u32 t = 0u; t < ks; t++) {
            int yy = (int)y + (int)t - (int)radius;
            if (yy < 0) yy = 0;
            if (yy >= (int)h) yy = (int)h - 1;
            u32 p = tmp[(u32)yy * w + x];
            u32 wv = gauss_w(radius, t);
            sb += (p & 0xffu) * wv;
            sg += ((p >> 8) & 0xffu) * wv;
            sr += ((p >> 16) & 0xffu) * wv;
            sa += ((p >> 24) & 0xffu) * wv;
        }
        dst[y * w + x] = (((sa + 32768u) >> 16) << 24) |
                         (((sr + 32768u) >> 16) << 16) |
                         (((sg + 32768u) >> 16) << 8) |
                         ((sb + 32768u) >> 16);
    }
}
