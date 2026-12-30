/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GAOKUN_VPU_DECODE_H
#define GAOKUN_VPU_DECODE_H

#include <stdint.h>

struct vpu_decode_output {
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t output_bytes;
	uint32_t input_consumed;
	uint32_t picture_type;
	uint32_t flags;
	uint32_t reserved;
};

/*
 * One-buffer H.264 stateful-decoder transaction.  The caller supplies the
 * decoded frame dimensions (coded width/height derive from these), an
 * Annex-B access unit containing SPS/PPS with the first IDR, and an NV12
 * output buffer.  Return 0 only after an HFI fill-buffer completion.
 */
int vpu_decode_h264(uint32_t width, uint32_t height,
		    const uint8_t *input, uint32_t input_bytes,
		    uint8_t *output, uint32_t output_capacity,
		    struct vpu_decode_output *out);

/* Streaming H.264 decoder.  One session is kept open across calls; each
 * vpu_video_step() consumes at most one Annex-B access unit and returns at
 * most one display-order NV12 frame.  input_bytes == 0 means "send EOS and
 * drain".  accepted/eos_done are status bits in the video_step_result. */
struct vpu_video_status {
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t output_bytes;
	uint32_t input_consumed;
	uint32_t picture_type;
	uint32_t flags;
	uint32_t accepted;
	uint32_t eos_done;
	uint32_t reserved;
};

int vpu_video_begin(uint32_t width, uint32_t height);
int vpu_video_step(const uint8_t *input, uint32_t input_bytes,
		   uint8_t *output, uint32_t output_capacity,
		   struct vpu_video_status *out);
int vpu_video_end(void);

#endif /* GAOKUN_VPU_DECODE_H */
