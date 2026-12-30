/* GB10 2D scaler kernel for g2d_scale_to.
 * Corner-preserving nearest map (same Q15 contract as raspi5/raspix):
 * u = (X * pu) >> 15 with pu = ceil(((sw-1)<<15)/(dw-1)), so X=0 samples
 * column 0 and X=dw-1 samples column sw-1.  The product fits in u32 for
 * the validated <=16384x16384 surfaces. */
typedef unsigned int u32;
extern "C" __global__ void pgl_scale(u32 *dst, const u32 *src, u32 sw, u32 sh,
        u32 dw, u32 dh, u32 pu, u32 qv)
{
    u32 x = blockIdx.x * blockDim.x + threadIdx.x;
    u32 y = blockIdx.y;
    if (x >= dw || y >= dh) return;
    u32 sx = (x * pu) >> 15;
    u32 sy = (y * qv) >> 15;
    if (sx >= sw) sx = sw - 1u;
    if (sy >= sh) sy = sh - 1u;
    dst[y * dw + x] = src[sy * sw + sx];
}
