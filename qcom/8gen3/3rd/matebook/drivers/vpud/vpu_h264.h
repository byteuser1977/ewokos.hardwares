/* SPDX-License-Identifier: GPL-2.0-only */
/* Pure H.264/VPU2 buffer-size arithmetic, following Linux iris. */
#ifndef GAOKUN_VPU_H264_H
#define GAOKUN_VPU_H264_H

#include <stdint.h>

#define VPU_H264_MAX_WIDTH  2560U
#define VPU_H264_MAX_HEIGHT 1440U
#define VPU_H264_DPB_COUNT  4U
#define VPU_H264_OUT_COUNT  4U

struct vpu_h264_layout {
	uint32_t width, height;
	uint32_t src_width, src_height;
	uint32_t dst_width, dst_height;
	uint32_t stride;
	uint32_t input_size, bin_size, scratch_size;
	uint32_t persist_size, dpb_size, out2_size;
	uint32_t dpb_count, out2_count;
	uint32_t off_input, off_bin, off_scratch, off_persist;
	uint32_t off_dpb, off_out2;
	uint32_t total_size;
};

/* width/height are the visible (crop) dimensions supplied with a stream. */
int vpu_h264_layout(uint32_t width, uint32_t height,
		    struct vpu_h264_layout *out);

#endif /* GAOKUN_VPU_H264_H */
