/*
 * backend.c - DGX Spark (GB10, sm_121) KUDA hardware backend over /dev/gpu.
 *
 * The gpud daemon owns GSP-RM and the BLACKWELL_COMPUTE_B channel.  Device
 * pointers are encoded as GB10_ARG_BUF(gpu_buffer_id, offset) (bit 63 set),
 * which gpud resolves to the RM GPU VA at launch time.  Memory is suballocated
 * from RM sysmem slabs; host transfers use a system-DMA bounce buffer and the
 * daemon's copy-engine upload/download path.
 */
#include "internal.h"
#include "dgx_kuda_bsp.h"
#include "bsp/bsp_gpu.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define DGX_PTR_TAG       0x8000000000000000ULL
#define DGX_SLAB_BYTES    (512u * 1024u * 1024u)
#define DGX_MAX_SLABS     32
#define DGX_MAX_PARAM     32

struct dgx_module {
    int handle;
};

struct dgx_slab {
    int gpu_id;
    uint32_t cap;
    uint32_t used;
};

struct dgx_alloc {
    CUdeviceptr ptr;
    size_t size;
};

static CUresult dgx_flush_ctx(CUcontext ctx);

struct dgx_ctx {
    struct dgx_slab slabs[DGX_MAX_SLABS];
    int nslabs;
    struct dgx_alloc *allocs;
    size_t nallocs;
    size_t cap_allocs;
    size_t used;
    void *bounce;
    uint64_t bounce_pa;
    uint32_t bounce_size;
    uint8_t *batch;
    size_t batch_len;
    size_t batch_cap;
    uint32_t batch_count;
    volatile int lock;
};

static void ctx_lock(struct dgx_ctx *c)
{
    while (__atomic_exchange_n(&c->lock, 1, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&c->lock, __ATOMIC_RELAXED))
            ;
    }
}

static void ctx_unlock(struct dgx_ctx *c)
{
    __atomic_store_n(&c->lock, 0, __ATOMIC_RELEASE);
}

static int dgx_probe(void)
{
    for (int i = 0; i < 300; i++) {
        if (access("/dev/gpu", F_OK) == 0)
            return 1;
        usleep(50000);
    }
    return 0;
}

static CUresult dgx_device_name(CUdevice dev, char *name, int len)
{
    (void)dev;
    if (!name || len <= 0)
        return KUDA_ERROR_INVALID_VALUE;
    strncpy(name, "DGX Spark (GB10, sm_121)", (size_t)len - 1);
    name[len - 1] = '\0';
    return KUDA_SUCCESS;
}

static CUresult dgx_device_attr(CUdevice dev, CUdevice_attribute attrib,
                                int *pi)
{
    (void)dev;
    return dgx_kuda_device_attr(attrib, pi);
}

static CUresult dgx_device_total_mem(CUdevice dev, size_t *bytes)
{
    (void)dev;
    *bytes = (size_t)32ULL << 30;
    return KUDA_SUCCESS;
}

static CUresult dgx_ctx_create(CUcontext ctx)
{
    struct dgx_ctx *gc = (struct dgx_ctx *)calloc(1, sizeof(*gc));
    if (!gc)
        return KUDA_ERROR_OUT_OF_MEMORY;
    char info[256];
    int ready = 0;
    for (int i = 0; i < 200; i++) {
        if (bsp_gpu_get_info(info, sizeof(info)) == 0) {
            ready = 1;
            break;
        }
        usleep(50000);
    }
    if (!ready) {
        free(gc);
        return KUDA_ERROR_UNKNOWN;
    }
    uint32_t bs = 1024u * 1024u;
    while (bs >= 64u * 1024u) {
        gc->bounce = bsp_gpu_dma_alloc(bs, &gc->bounce_pa);
        if (gc->bounce) {
            gc->bounce_size = bs;
            break;
        }
        bs >>= 2;
    }
    if (!gc->bounce) {
        free(gc);
        return KUDA_ERROR_UNKNOWN;
    }
    ctx->be_priv = gc;
    return KUDA_SUCCESS;
}

static CUresult dgx_ctx_destroy(CUcontext ctx)
{
    { CUresult fr_ = dgx_flush_ctx(ctx); if (fr_ != KUDA_SUCCESS) return fr_; }
    struct dgx_ctx *gc = (struct dgx_ctx *)ctx->be_priv;
    if (gc) {
        free(gc->batch);
        for (int i = 0; i < gc->nslabs; i++)
            (void)bsp_gpu_mem_free(gc->slabs[i].gpu_id);
        if (gc->bounce)
            bsp_gpu_dma_free(gc->bounce);
        free(gc->allocs);
        free(gc);
    }
    ctx->be_priv = NULL;
    return KUDA_SUCCESS;
}

static CUresult dgx_batch_flush(CUcontext ctx)
{
    struct dgx_ctx *gc = (struct dgx_ctx *)ctx->be_priv;
    if (!gc || gc->batch_len <= 8)
        return KUDA_SUCCESS;
    if (bsp_gpu_compute_batch(gc->batch, (uint32_t)gc->batch_len) != 0)
        return KUDA_ERROR_LAUNCH_FAILED;
    gc->batch_len = 8;
    gc->batch_count = 0;
    return KUDA_SUCCESS;
}

static CUresult dgx_flush_ctx(CUcontext ctx)
{
    CUresult r = dgx_batch_flush(ctx);
    if (r != KUDA_SUCCESS)
        return r;
    return bsp_gpu_compute_flush() == 0 ? KUDA_SUCCESS : KUDA_ERROR_UNKNOWN;
}

static int dgx_batch_append(CUcontext ctx, int prog, int kern, const uint32_t grid[3],
                            const uint32_t block[3], int nargs, const uint64_t *argv)
{
    struct dgx_ctx *gc = (struct dgx_ctx *)ctx->be_priv;
    if (!gc || nargs < 0 || nargs > DGX_MAX_PARAM)
        return -1;
    size_t need = (size_t)(9 + nargs) * 8u;
    if (gc->batch_count >= 110 || gc->batch_len + need > 65536u) {
        if (dgx_batch_flush(ctx) != KUDA_SUCCESS)
            return -1;
    }
    if (gc->batch == NULL) {
        gc->batch = (uint8_t *)malloc(65536u);
        if (!gc->batch)
            return -1;
        gc->batch_cap = 65536u;
        gc->batch_len = 8;
        gc->batch_count = 0;
        memset(gc->batch, 0, 8);
    }
    if (gc->batch_len + need > gc->batch_cap) {
        size_t nc = gc->batch_cap * 2u;
        while (nc < gc->batch_len + need)
            nc *= 2u;
        uint8_t *nb = (uint8_t *)realloc(gc->batch, nc);
        if (!nb)
            return -1;
        gc->batch = nb;
        gc->batch_cap = nc;
    }
    int64_t w[9 + DGX_MAX_PARAM];
    w[0] = prog;
    w[1] = kern;
    w[2] = grid[0]; w[3] = grid[1]; w[4] = grid[2];
    w[5] = block[0]; w[6] = block[1]; w[7] = block[2];
    w[8] = nargs;
    for (int i = 0; i < nargs; i++)
        w[9 + i] = (int64_t)argv[i];
    memcpy(gc->batch + gc->batch_len, w, need);
    gc->batch_len += need;
    gc->batch_count++;
    int64_t cnt = gc->batch_count;
    memcpy(gc->batch, &cnt, 8);
    return 0;
}

static CUresult dgx_ctx_sync(CUcontext ctx)
{
    return dgx_flush_ctx(ctx);
}

static CUresult dgx_module_load_image(CUmodule mod, const void *image,
                                      size_t size_hint)
{
    return dgx_module_parse(mod, image, size_hint, 1);
}

static CUresult dgx_module_load(CUmodule mod)
{
    (void)mod;
    return KUDA_ERROR_NOT_SUPPORTED;
}

static CUresult dgx_module_unload(CUmodule mod)
{
    (void)bsp_gpu_compute_flush();
    struct dgx_module *dm = (struct dgx_module *)mod->be_priv;
    if (dm) {
        bsp_gpu_prog_free(dm->handle);
        free(dm);
        mod->be_priv = NULL;
    }
    return KUDA_SUCCESS;
}

static struct dgx_slab *dgx_find_slab(struct dgx_ctx *gc, int gpu_id)
{
    for (int i = 0; i < gc->nslabs; i++)
        if (gc->slabs[i].gpu_id == gpu_id)
            return &gc->slabs[i];
    return NULL;
}

static int dgx_decode_ptr(struct dgx_ctx *gc, CUdeviceptr p,
                          int *gpu_id, uint32_t *off, struct dgx_slab **slab)
{
    if ((p & DGX_PTR_TAG) == 0)
        return -1;
    int id = (int)((p >> 32) & 0x7fffffffULL);
    uint32_t o = (uint32_t)(p & 0xffffffffULL);
    struct dgx_slab *s = dgx_find_slab(gc, id);
    if (!s)
        return -1;
    *gpu_id = id;
    *off = o;
    if (slab)
        *slab = s;
    return 0;
}

static struct dgx_slab *dgx_new_slab(struct dgx_ctx *gc, size_t need)
{
    if (gc->nslabs >= DGX_MAX_SLABS)
        return NULL;
    uint64_t cap = DGX_SLAB_BYTES;
    if (need > cap)
        cap = (need + 4095ULL) & ~4095ULL;
    if (cap > 0x40000000ULL)
        return NULL;
    int gid = bsp_gpu_mem_alloc(cap);
    if (gid < 0)
        return NULL;
    struct dgx_slab *s = &gc->slabs[gc->nslabs++];
    s->gpu_id = gid;
    s->cap = (uint32_t)cap;
    s->used = 0;
    return s;
}

static int dgx_ptr_valid(struct dgx_ctx *gc, CUdeviceptr p, size_t n,
                         int *gpu_id, uint32_t *off)
{
    struct dgx_slab *s = NULL;
    if (dgx_decode_ptr(gc, p, gpu_id, off, &s) != 0)
        return -1;
    if ((uint64_t)*off + n > (uint64_t)s->cap)
        return -1;
    return 0;
}

static CUresult dgx_mem_alloc(CUcontext ctx, CUdeviceptr *dptr, size_t n)
{
    struct dgx_ctx *gc = (struct dgx_ctx *)ctx->be_priv;
    if (!dptr || n == 0 || n > 0x40000000ULL)
        return KUDA_ERROR_OUT_OF_MEMORY;
    ctx_lock(gc);
    uint32_t aligned = (uint32_t)((n + 4095ULL) & ~4095ULL);
    struct dgx_slab *s = NULL;
    for (int i = 0; i < gc->nslabs; i++) {
        struct dgx_slab *c = &gc->slabs[i];
        if ((uint64_t)c->used + aligned <= c->cap) {
            s = c;
            break;
        }
    }
    if (!s)
        s = dgx_new_slab(gc, aligned);
    if (!s) {
        ctx_unlock(gc);
        return KUDA_ERROR_OUT_OF_MEMORY;
    }
    uint32_t off = s->used;
    s->used += aligned;
    CUdeviceptr p = DGX_PTR_TAG | ((CUdeviceptr)(uint32_t)s->gpu_id << 32) |
                    (CUdeviceptr)off;
    if (gc->nallocs == gc->cap_allocs) {
        size_t nc = gc->cap_allocs ? gc->cap_allocs * 2 : 64;
        struct dgx_alloc *na = (struct dgx_alloc *)realloc(gc->allocs,
                                                           nc * sizeof(*na));
        if (!na) {
            ctx_unlock(gc);
            return KUDA_ERROR_OUT_OF_MEMORY;
        }
        gc->allocs = na;
        gc->cap_allocs = nc;
    }
    gc->allocs[gc->nallocs].ptr = p;
    gc->allocs[gc->nallocs].size = n;
    gc->nallocs++;
    gc->used += n;
    *dptr = p;
    ctx_unlock(gc);
    return KUDA_SUCCESS;
}

static CUresult dgx_mem_free(CUcontext ctx, CUdeviceptr dptr)
{
    { CUresult fr_ = dgx_flush_ctx(ctx); if (fr_ != KUDA_SUCCESS) return fr_; }
    struct dgx_ctx *gc = (struct dgx_ctx *)ctx->be_priv;
    ctx_lock(gc);
    for (size_t i = 0; i < gc->nallocs; i++) {
        if (gc->allocs[i].ptr == dptr) {
            gc->used -= gc->allocs[i].size;
            gc->allocs[i] = gc->allocs[gc->nallocs - 1];
            gc->nallocs--;
            ctx_unlock(gc);
            return KUDA_SUCCESS;
        }
    }
    ctx_unlock(gc);
    return KUDA_ERROR_INVALID_VALUE;
}

static CUresult dgx_mem_info(CUcontext ctx, size_t *freeb, size_t *total)
{
    struct dgx_ctx *gc = (struct dgx_ctx *)ctx->be_priv;
    size_t t = (size_t)32ULL << 30;
    *total = t;
    *freeb = gc->used < t ? t - gc->used : 0;
    return KUDA_SUCCESS;
}

static CUresult dgx_memcpy_h2d(CUcontext ctx, CUdeviceptr dst,
                               const void *src, size_t n)
{
    { CUresult fr_ = dgx_flush_ctx(ctx); if (fr_ != KUDA_SUCCESS) return fr_; }
    struct dgx_ctx *gc = (struct dgx_ctx *)ctx->be_priv;
    int gid;
    uint32_t off;
    if (!src || n == 0)
        return n ? KUDA_ERROR_INVALID_VALUE : KUDA_SUCCESS;
    ctx_lock(gc);
    if (dgx_ptr_valid(gc, dst, n, &gid, &off) != 0) {
        ctx_unlock(gc);
        return KUDA_ERROR_INVALID_VALUE;
    }
    const uint8_t *sp = (const uint8_t *)src;
    size_t done = 0;
    CUresult r = KUDA_SUCCESS;
    while (done < n) {
        uint32_t chunk = (uint32_t)(n - done);
        if (chunk > gc->bounce_size)
            chunk = gc->bounce_size;
        memcpy(gc->bounce, sp + done, chunk);
        __asm__ volatile("dsb sy" ::: "memory");
        if (bsp_gpu_mem_upload(gid, off + (uint32_t)done, gc->bounce_pa,
                               chunk) != 0) {
            r = KUDA_ERROR_UNKNOWN;
            break;
        }
        done += chunk;
    }
    ctx_unlock(gc);
    return r;
}

static CUresult dgx_memcpy_d2h(CUcontext ctx, void *dst,
                               CUdeviceptr src, size_t n)
{
    { CUresult fr_ = dgx_flush_ctx(ctx); if (fr_ != KUDA_SUCCESS) return fr_; }
    struct dgx_ctx *gc = (struct dgx_ctx *)ctx->be_priv;
    int gid;
    uint32_t off;
    if (!dst || n == 0)
        return n ? KUDA_ERROR_INVALID_VALUE : KUDA_SUCCESS;
    ctx_lock(gc);
    if (dgx_ptr_valid(gc, src, n, &gid, &off) != 0) {
        ctx_unlock(gc);
        return KUDA_ERROR_INVALID_VALUE;
    }
    uint8_t *dp = (uint8_t *)dst;
    size_t done = 0;
    CUresult r = KUDA_SUCCESS;
    while (done < n) {
        uint32_t chunk = (uint32_t)(n - done);
        if (chunk > gc->bounce_size)
            chunk = gc->bounce_size;
        if (bsp_gpu_mem_download(gid, off + (uint32_t)done, gc->bounce_pa,
                                 chunk) != 0) {
            r = KUDA_ERROR_UNKNOWN;
            break;
        }
        memcpy(dp + done, gc->bounce, chunk);
        done += chunk;
    }
    ctx_unlock(gc);
    return r;
}

static CUresult dgx_memcpy_d2d(CUcontext ctx, CUdeviceptr dst,
                               CUdeviceptr src, size_t n)
{
    { CUresult fr_ = dgx_flush_ctx(ctx); if (fr_ != KUDA_SUCCESS) return fr_; }
    struct dgx_ctx *gc = (struct dgx_ctx *)ctx->be_priv;
    int dg, sg;
    uint32_t doff, soff;
    if (n == 0)
        return KUDA_SUCCESS;
    ctx_lock(gc);
    if (dgx_ptr_valid(gc, dst, n, &dg, &doff) != 0 ||
        dgx_ptr_valid(gc, src, n, &sg, &soff) != 0) {
        ctx_unlock(gc);
        return KUDA_ERROR_INVALID_VALUE;
    }
    /* Same slab and overlapping ranges: copy backwards when dst > src. */
    int backward = (dg == sg && dst > src);
    size_t left = n;
    CUresult r = KUDA_SUCCESS;
    while (left > 0) {
        uint32_t chunk = (uint32_t)(left > gc->bounce_size ?
                                    gc->bounce_size : left);
        if (backward) {
            size_t d = left - chunk;
            if (bsp_gpu_mem_download(sg, soff + (uint32_t)d, gc->bounce_pa,
                                     chunk) != 0 ||
                bsp_gpu_mem_upload(dg, doff + (uint32_t)d, gc->bounce_pa,
                                   chunk) != 0) {
                r = KUDA_ERROR_UNKNOWN;
                break;
            }
            left -= chunk;
        } else {
            size_t d = n - left;
            if (bsp_gpu_mem_download(sg, soff + (uint32_t)d, gc->bounce_pa,
                                     chunk) != 0 ||
                bsp_gpu_mem_upload(dg, doff + (uint32_t)d, gc->bounce_pa,
                                   chunk) != 0) {
                r = KUDA_ERROR_UNKNOWN;
                break;
            }
            left -= chunk;
        }
    }
    ctx_unlock(gc);
    return r;
}

static CUresult dgx_memset_d8(CUcontext ctx, CUdeviceptr dst,
                              unsigned char v, size_t n)
{
    { CUresult fr_ = dgx_flush_ctx(ctx); if (fr_ != KUDA_SUCCESS) return fr_; }
    struct dgx_ctx *gc = (struct dgx_ctx *)ctx->be_priv;
    int gid;
    uint32_t off;
    if (n == 0)
        return KUDA_SUCCESS;
    ctx_lock(gc);
    if (dgx_ptr_valid(gc, dst, n, &gid, &off) != 0) {
        ctx_unlock(gc);
        return KUDA_ERROR_INVALID_VALUE;
    }
    memset(gc->bounce, v, gc->bounce_size);
    __asm__ volatile("dsb sy" ::: "memory");
    size_t done = 0;
    CUresult r = KUDA_SUCCESS;
    while (done < n) {
        uint32_t chunk = (uint32_t)(n - done);
        if (chunk > gc->bounce_size)
            chunk = gc->bounce_size;
        if (bsp_gpu_mem_upload(gid, off + (uint32_t)done, gc->bounce_pa,
                               chunk) != 0) {
            r = KUDA_ERROR_UNKNOWN;
            break;
        }
        done += chunk;
    }
    ctx_unlock(gc);
    return r;
}

static CUresult dgx_memset_d32(CUcontext ctx, CUdeviceptr dst,
                               unsigned int v, size_t n)
{
    { CUresult fr_ = dgx_flush_ctx(ctx); if (fr_ != KUDA_SUCCESS) return fr_; }
    if (n > SIZE_MAX / 4 || (dst & 3))
        return KUDA_ERROR_INVALID_VALUE;
    struct dgx_ctx *gc = (struct dgx_ctx *)ctx->be_priv;
    int gid;
    uint32_t off;
    if (n == 0)
        return KUDA_SUCCESS;
    ctx_lock(gc);
    if (dgx_ptr_valid(gc, dst, n * 4, &gid, &off) != 0) {
        ctx_unlock(gc);
        return KUDA_ERROR_INVALID_VALUE;
    }
    uint32_t *bp = (uint32_t *)gc->bounce;
    size_t words = gc->bounce_size / 4;
    for (size_t i = 0; i < words; i++)
        bp[i] = v;
    __asm__ volatile("dsb sy" ::: "memory");
    size_t done = 0;
    CUresult r = KUDA_SUCCESS;
    while (done < n) {
        size_t chunkw = n - done;
        if (chunkw > words)
            chunkw = words;
        uint32_t chunk = (uint32_t)(chunkw * 4);
        if (bsp_gpu_mem_upload(gid, off + (uint32_t)(done * 4),
                               gc->bounce_pa, chunk) != 0) {
            r = KUDA_ERROR_UNKNOWN;
            break;
        }
        done += chunkw;
    }
    ctx_unlock(gc);
    return r;
}

static CUresult dgx_launch(CUcontext ctx, CUfunction f,
                           const struct kuda_launch_cfg *cfg)
{
    (void)ctx;
    const struct kuda_kernel_info *k = f->kernel;
    struct dgx_module *dm = (struct dgx_module *)f->mod->be_priv;
    if (!dm)
        return KUDA_ERROR_INVALID_HANDLE;
    if (cfg->smem != k->shared_size)
        return KUDA_ERROR_NOT_SUPPORTED; /* no dynamic smem in /dev/gpu */
    int kid = f->be_id;
    if (kid < 0) {
        kid = bsp_gpu_kernel_find(dm->handle, k->name);
        if (kid < 0)
            return KUDA_ERROR_NOT_FOUND;
        f->be_id = kid;
    }
    if (k->nparams > DGX_MAX_PARAM)
        return KUDA_ERROR_INVALID_VALUE;
    uint64_t argv[DGX_MAX_PARAM];
    for (unsigned i = 0; i < k->nparams; i++) {
        const struct kuda_param *p = &k->params[i];
        if (p->size > 8 || p->offset + p->size > cfg->params_size)
            return KUDA_ERROR_NOT_SUPPORTED;
        uint64_t v = 0;
        memcpy(&v, (const uint8_t *)cfg->params + p->offset, p->size);
        argv[i] = v;
    }
    uint32_t grid[3] = { cfg->grid[0], cfg->grid[1], cfg->grid[2] };
    uint32_t block[3] = { cfg->block[0], cfg->block[1], cfg->block[2] };
    if (dgx_batch_append(ctx, dm->handle, kid, grid, block,
                         (int)k->nparams, argv) != 0)
        return KUDA_ERROR_LAUNCH_FAILED;
    return KUDA_SUCCESS;
}

static CUresult dgx_stream_create(CUstream s)
{
    (void)s;
    return KUDA_SUCCESS;
}

static CUresult dgx_stream_destroy(CUstream s)
{
    (void)s;
    return KUDA_SUCCESS;
}

static CUresult dgx_stream_sync(CUcontext ctx, CUstream s)
{
    (void)ctx;
    (void)s;
    return KUDA_SUCCESS;
}

static CUresult dgx_stream_query(CUcontext ctx, CUstream s)
{
    (void)ctx;
    (void)s;
    return KUDA_SUCCESS;
}

static CUresult dgx_stream_wait_event(CUcontext ctx, CUstream s,
                                      CUevent ev, unsigned flags)
{
    (void)ctx; (void)s; (void)ev; (void)flags;
    return KUDA_SUCCESS;
}

static CUresult dgx_event_create(CUevent ev)
{
    ev->be_priv = NULL;
    return KUDA_SUCCESS;
}

static CUresult dgx_event_destroy(CUevent ev)
{
    free(ev->be_priv);
    ev->be_priv = NULL;
    return KUDA_SUCCESS;
}

static CUresult dgx_event_record(CUevent ev, CUstream s)
{
    (void)s;
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        return KUDA_ERROR_UNKNOWN;
    struct timespec *ts = (struct timespec *)ev->be_priv;
    if (!ts) {
        ts = (struct timespec *)malloc(sizeof(*ts));
        if (!ts)
            return KUDA_ERROR_OUT_OF_MEMORY;
        ev->be_priv = ts;
    }
    *ts = now;
    return KUDA_SUCCESS;
}

static CUresult dgx_event_sync(CUevent ev)
{
    (void)ev;
    return KUDA_SUCCESS;
}

static CUresult dgx_event_query(CUevent ev)
{
    (void)ev;
    return KUDA_SUCCESS;
}

static CUresult dgx_event_elapsed(CUevent a, CUevent b, float *ms)
{
    const struct timespec *ta = (const struct timespec *)a->be_priv;
    const struct timespec *tb = (const struct timespec *)b->be_priv;
    if (!ta || !tb)
        return KUDA_ERROR_INVALID_HANDLE;
    *ms = (float)((double)(tb->tv_sec - ta->tv_sec) * 1e3 +
                  (double)(tb->tv_nsec - ta->tv_nsec) * 1e-6);
    return KUDA_SUCCESS;
}

static const struct kuda_backend dgx_backend = {
    .name = "dgx-spark-gb10",
    .image_arch = DGX_KUDA_SM,
    .probe = dgx_probe,
    .device_name = dgx_device_name,
    .device_attr = dgx_device_attr,
    .device_total_mem = dgx_device_total_mem,
    .ctx_create = dgx_ctx_create,
    .ctx_destroy = dgx_ctx_destroy,
    .ctx_sync = dgx_ctx_sync,
    .module_load_image = dgx_module_load_image,
    .module_load = dgx_module_load,
    .module_unload = dgx_module_unload,
    .mem_alloc = dgx_mem_alloc,
    .mem_free = dgx_mem_free,
    .mem_info = dgx_mem_info,
    .memcpy_h2d = dgx_memcpy_h2d,
    .memcpy_d2h = dgx_memcpy_d2h,
    .memcpy_d2d = dgx_memcpy_d2d,
    .memset_d8 = dgx_memset_d8,
    .memset_d32 = dgx_memset_d32,
    .launch = dgx_launch,
    .stream_create = dgx_stream_create,
    .stream_destroy = dgx_stream_destroy,
    .stream_sync = dgx_stream_sync,
    .stream_query = dgx_stream_query,
    .stream_wait_event = dgx_stream_wait_event,
    .event_create = dgx_event_create,
    .event_destroy = dgx_event_destroy,
    .event_record = dgx_event_record,
    .event_sync = dgx_event_sync,
    .event_query = dgx_event_query,
    .event_elapsed = dgx_event_elapsed,
};

const struct kuda_backend *kuda_backend_bsp(void)
{
    return &dgx_backend;
}
