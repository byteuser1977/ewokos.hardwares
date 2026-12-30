/* SPDX-License-Identifier: GPL-2.0-only */
#include "vpu_h264.h"

#include "vpu_os.h"
#include <stddef.h>

#define D256 256U
#define D4K  4096U
#define NUM_MBS_4K (256U * 144U)
#define NUM_VPP_PIPE 4U
#define MIN_BUFFER_COUNTS_DPB 4U

static uint32_t a(uint32_t x, uint32_t n)
{
	return (x + n - 1U) / n * n;
}
static uint32_t d(uint32_t x, uint32_t n)
{
	return (x + n - 1U) / n;
}
static uint32_t min32(uint32_t x, uint32_t y)
{
	return x < y ? x : y;
}
static uint32_t max32(uint32_t x, uint32_t y)
{
	return x > y ? x : y;
}

/* Linux drivers/media/platform/qcom/iris/iris_vpu_buffer.c:
 * hfi_buffer_bin_h264d(), for the VPU2 4-pipe layout (num_vpp_pipe=4). */
static uint32_t h264_bin_size(uint32_t w, uint32_t h)
{
	uint32_t aw = a(w, 16), ah = a(h, 16);
	uint32_t yuv = (aw * ah <= 1280U * 736U) ?
		(1280U * 736U * 3U / 2U) : (aw * ah * 3U / 2U);

	return a(yuv / NUM_VPP_PIPE, D256) * NUM_VPP_PIPE +
	       a(yuv * 3U / NUM_VPP_PIPE, D256) * NUM_VPP_PIPE;
}

static uint32_t h264_comv_size(uint32_t w, uint32_t h, uint32_t count)
{
	uint32_t hm = d(h, 16), wm = d(w, 16);
	uint32_t col_zero, col_mv;

	col_zero = a(wm << 2, 16) * ((hm + 1U) >> 1);
	col_zero = a(col_zero, 64) << 1;
	col_zero = a(col_zero, 512);
	col_mv = a(wm << 7, 16) * ((hm + 1U) >> 1);
	col_mv = a(col_mv, 64) << 1;
	col_mv = a(col_mv, 512) + col_zero + 256U * 2U;
	return col_mv * count + 512U;
}

static uint32_t h264_bse_size(uint32_t h)
{
	return min32(d(a(h, 32), 16) * 48U, 1800U) * (32U * 4U);
}

static uint32_t h264_vpp_size(uint32_t h)
{
	uint32_t n = min32(d(a(h, 32), 16) * 48U, 1800U) * 512U;

	return min32(n, 1U << 20);
}

static uint32_t h264_noncomv_size(uint32_t w, uint32_t h)
{
	(void)w;
	uint32_t s = a(h264_bse_size(h), D256) + a(h264_vpp_size(h), D256) +
		a(32U * 2048U, D256);

	return a(s, D256);
}

static uint32_t vpss_lb_size(uint32_t w, uint32_t h)
{
	uint32_t x, uv, y;

	x = a(w, 32) / 32U * 256U;
	x = a(x, D256) + (32U - 1U) * 256U;
	x = max32(x, 32U * a(h, 8));
	uv = a((a(h, 8) / 2U) * 64U, 32);
	y = a((a(h, 8) / 2U) * 64U, 32);
	return x + x + uv + y;
}

static uint32_t h264_line_size(uint32_t w, uint32_t h)
{
	uint32_t s;

	s = a(640U * a(w, 16) * 3U, D256) +
	    a(64U * d(w, 16), D256) +
	    a(64U * d(h, 16), D256) * NUM_VPP_PIPE +
	    a(16U * d(w, 16), D256) +
	    a(16U * d(h, 16), D256) * NUM_VPP_PIPE +
	    a(384U * d(w, 16), D256) +
	    a((d(w, 16) << 7), D256) +
	    a(a(h, 16) * 32U, D256) * 2U +
	    a(d(w, 64) * d(h, 64) * 128U, D256);
	s = a(s, D256) + vpss_lb_size(w, h);
	return a(s, D256);
}

static uint32_t h264_scratch1_size(uint32_t w, uint32_t h)
{
	/* hfi_buffer_comv_h264d() is called with VIDEO_MAX_FRAME=32 for gen1 */
	return h264_comv_size(w, h, 32U) + h264_noncomv_size(w, h) +
	       h264_line_size(w, h);
}

static uint32_t h264_persist_size(void)
{
	return a(512U * (256U + 32U) + 3328U * 66U + 32U * 4096U, D256);
}

static uint32_t h264_nv12_size(uint32_t w, uint32_t h)
{
	uint32_t y, uv;

	y = a(w, 128) * a(h, 32);
	uv = a(w, 128) * a((h + 1U) >> 1, 16);
	return a(y + uv, D4K);
}

static uint32_t h264_qc08c_size(uint32_t w, uint32_t h)
{
	uint32_t ys, y, ums, um, us, uv;

	ys = a(d(w, 32), 64) * a(d(h, 8), 16);
	ys = a(ys, D4K);
	y = a(a(w, 128) * a(h, 32), D4K);
	ums = a(d(w / 2U, 16), 64) * a(d(h / 2U, 8), 16);
	um = a(ums, D4K);
	us = a(w, 128) * a(h / 2U, 32);
	uv = a(us, D4K);
	return a(ys + y + um + uv, D4K);
}

static uint32_t h264_bitstream_size(void)
{
	/* iris_dec_bitstream_buffer_size(): 4K base, div_factor=2 for H.264. */
	return a(NUM_MBS_4K * 256U * 3U / 2U / 2U, D4K);
}

int vpu_h264_layout(uint32_t width, uint32_t height,
		    struct vpu_h264_layout *out)
{
	struct vpu_h264_layout l;

	if (out == NULL || width < 16U || height < 16U ||
	    width > VPU_H264_MAX_WIDTH || height > VPU_H264_MAX_HEIGHT)
		return -1;
	l.width = width;
	l.height = height;
	l.src_width = a(width, 16);
	l.src_height = a(height, 16);
	l.dst_width = a(width, 128);
	l.dst_height = a(height, 32);
	l.stride = l.dst_width;
	l.input_size = h264_bitstream_size();
	l.bin_size = h264_bin_size(l.src_width, l.src_height);
	l.scratch_size = h264_scratch1_size(l.src_width, l.src_height);
	l.persist_size = h264_persist_size();
	l.dpb_size = h264_qc08c_size(l.dst_width, l.dst_height);
	l.out2_size = h264_nv12_size(l.dst_width, l.dst_height);
	l.dpb_count = VPU_H264_DPB_COUNT;
	l.out2_count = VPU_H264_OUT_COUNT;

	l.off_input = 0;
	l.off_bin = a(l.off_input + l.input_size, D4K);
	l.off_scratch = a(l.off_bin + l.bin_size, D4K);
	l.off_persist = a(l.off_scratch + l.scratch_size, D4K);
	l.off_dpb = a(l.off_persist + l.persist_size, D4K);
	l.off_out2 = a(l.off_dpb + l.dpb_size * l.dpb_count, D4K);
	l.total_size = a(l.off_out2 + l.out2_size * l.out2_count, D4K);
	*out = l;
	return 0;
}
