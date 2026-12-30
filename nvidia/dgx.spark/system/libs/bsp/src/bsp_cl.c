/*
 * bsp_cl.c - DGX Spark compute offload proxy (OpenCL / Vulkan compute).
 *
 * Compute programs share the /dev/gpu daemon's PGL compute program table (the
 * same geom_kind-0 blob + cubin registry the fullscreen fragment path uses).
 * A dispatch carries every SSBO's resolved physical base; the daemon stages
 * the buffers into RM memory, runs the sm_121 compute kernel, and copies the
 * results back, so callers keep the zero-copy canvas contract.
 */
#include <bsp/bsp_cl.h>
#include <ewoksys/proto.h>
#include <ewoksys/vdevice.h>
#include <string.h>
#include "gb10_pgl.h"
#include "gpu_dev.h"

static int32_t cl_rc(int r)
{
    if (r == 0)
        return 0;
    if (r == -1 || r == -2 || r == -3)
        return r;
    return -1;
}

int32_t bsp_cl_init(void) {
    return 0;
}

int32_t bsp_cl_program(const void* blob, uint32_t size) {
    proto_t in, out;
    int r;
    if (blob == NULL || size == 0)
        return -2;
    PF->init(&in);
    PF->add(&in, blob, size);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_PGL_PROGRAM, &in, &out);
    if (r == 0) {
        int32_t h = proto_read_int(&out);
        PF->clear(&in);
        PF->clear(&out);
        return h;
    }
    PF->clear(&in);
    PF->clear(&out);
    return cl_rc(r);
}

int32_t bsp_cl_dispatch(int32_t handle, const bsp_cl_dispatch_t* d) {
    gpu_cl_dispatch_req_t req;
    proto_t in, out;
    uint32_t i;
    int r;
    if (d == NULL || handle < 0)
        return -2;
    if (d->num_args > GPU_PGL_CL_MAX_ARGS ||
        d->num_uniforms > GPU_PGL_MAX_UNIF)
        return -2;
    memset(&req, 0, sizeof(req));
    req.handle = (uint32_t)handle;
    req.wg_count[0] = d->wg_count[0];
    req.wg_count[1] = d->wg_count[1];
    req.wg_count[2] = d->wg_count[2];
    req.wg_size = d->wg_size;
    req.num_args = d->num_args;
    for (i = 0; i < d->num_args && i < GPU_PGL_CL_MAX_ARGS; i++) {
        req.arg_phy[i] = (uint64_t)d->arg_phy[i];
        req.arg_size[i] = d->arg_size[i];
    }
    req.num_uniforms = d->num_uniforms;
    if (d->unif != NULL && d->num_uniforms > 0)
        memcpy(req.unif, d->unif, d->num_uniforms * 4u);
    PF->init(&in);
    PF->add(&in, &req, sizeof(req));
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_CL_DISPATCH, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return cl_rc(r);
}

int32_t bsp_cl_program_free(int32_t handle) {
    proto_t in, out;
    int r;
    if (handle < 0)
        return -2;
    PF->init(&in);
    PF->addi64(&in, (int64_t)handle);
    PF->init(&out);
    r = dev_cntl("/dev/gpu", GPU_DEV_CNTL_PGL_PROGRAM_FREE, &in, &out);
    PF->clear(&in);
    PF->clear(&out);
    return cl_rc(r);
}
