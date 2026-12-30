#ifndef G2D_GPU_H
#define G2D_GPU_H
#include <stdint.h>
#define GPU_DEV_CNTL_G2D_FILL_ALPHA 0x47505517
#define GPU_DEV_CNTL_G2D_BLIT       0x47505518
#define GPU_DEV_CNTL_G2D_BLIT_ALPHA 0x47505519
#define GPU_DEV_CNTL_G2D_ROTATE     0x4750551a
#define GPU_DEV_CNTL_G2D_GAUSS      0x4750551b

typedef struct {
    uint64_t dst_phy;
    uint32_t dst_w, dst_h;
    int32_t x, y, w, h;
    uint32_t color;
} gpu_g2d_fill_alpha_req_t;

typedef struct {
    uint64_t src_phy, dst_phy;
    uint32_t src_w, src_h, dst_w, dst_h;
    int32_t sx, sy, sw, sh;
    int32_t dx, dy, dw, dh;
    uint32_t alpha;
} gpu_g2d_blit_req_t;

typedef struct {
    uint64_t src_phy, dst_phy;
    uint32_t src_w, src_h, dst_w, dst_h;
    int32_t degree;
    int32_t c, s, bw, bh, scx, scy, dcx, dcy;
} gpu_g2d_rotate_req_t;

typedef struct {
    uint64_t dst_phy;
    uint32_t dst_w, dst_h;
    int32_t x, y, w, h, radius;
} gpu_g2d_gauss_req_t;
#endif
