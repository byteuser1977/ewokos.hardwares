/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minimal HFI Gen1 H.264 decoder transaction for SC8280XP Iris.
 *
 * This follows the gen1 iris driver's decoder setup: an H.264 decoder
 * session with split output (HFI_BUFFER_OUTPUT = UBWC DPB, HFI_BUFFER_OUTPUT2
 * = NV12 display), the H.264 Gen1 buffer size arithmetic, one access unit
 * queued as EMPTY_BUFFER and an EOS drain, then an FBD for OUTPUT2.
 *
 * It is deliberately one frame and one queued HFI buffer of each kind.
 * No V4L2 layer, dynamic resolution reconfiguration or encoder is present.
 */
#include "vpu_decode.h"
#include "vpu_core.h"
#include "vpu_h264.h"
#include "vpu_hfi.h"
#include "vpu_hw.h"
#include "vpu_smmu.h"

#include <string.h>
#include "vpu_os.h"

#define VPU_DEC_IOVA_BASE     0x31000000U
#define VPU_DEC_IOVA_LIMIT    0x40000000U
#define VPU_DEC_CHUNK_MAX     (4U * 1024U * 1024U)
#define VPU_DEC_MAX_CHUNKS    512U
#define VPU_DEC_SESSION_ID    2U
#define VPU_DEC_TIMEOUT_NS    (5000ULL * 1000ULL * 1000ULL)
#define VPU_DEC_CTL_TIMEOUT_NS (2000ULL * 1000ULL * 1000ULL)
#define VPU_DEC_EOS_TAG       1U

struct vpu_dec_chunk {
	uint64_t ref;
	uint32_t iova;
	uint32_t bytes;
	uint8_t *va;
};

static struct {
	unsigned attempted, ready;
	uint32_t capacity, count;
	struct vpu_dec_chunk chunk[VPU_DEC_MAX_CHUNKS];
} arena;

static int vpu_dec_seq_seen;
static uint32_t vpu_dec_seq_fw_min_count;

static int arena_write(uint32_t off, const void *src, uint32_t bytes)
{
	const uint8_t *s = src;

	while (bytes) {
		unsigned i, found = 0;

		for (i = 0; i < arena.count; i++) {
			struct vpu_dec_chunk *c = &arena.chunk[i];
			uint32_t base = c->iova - VPU_DEC_IOVA_BASE;
			uint32_t left;

			if (off < base || off - base >= c->bytes)
				continue;
			left = c->bytes - (off - base);
			if (left > bytes)
				left = bytes;
			memcpy(c->va + (off - base), s, left);
			s += left;
			off += left;
			bytes -= left;
			found = 1;
			break;
		}
		if (!found)
			return -1;
	}
	return 0;
}

static int arena_read(uint32_t off, void *dst, uint32_t bytes)
{
	uint8_t *d = dst;

	while (bytes) {
		unsigned i, found = 0;

		for (i = 0; i < arena.count; i++) {
			struct vpu_dec_chunk *c = &arena.chunk[i];
			uint32_t base = c->iova - VPU_DEC_IOVA_BASE;
			uint32_t left;

			if (off < base || off - base >= c->bytes)
				continue;
			left = c->bytes - (off - base);
			if (left > bytes)
				left = bytes;
			memcpy(d, c->va + (off - base), left);
			d += left;
			off += left;
			bytes -= left;
			found = 1;
			break;
		}
		if (!found)
			return -1;
	}
	return 0;
}

static int ensure_arena(void)
{
	struct vpu_h264_layout max;
	uint32_t off = 0;

	if (arena.ready)
		return 0;
	if (arena.attempted)
		return -1;
	arena.attempted = 1;
	if (vpu_h264_layout(VPU_H264_MAX_WIDTH, VPU_H264_MAX_HEIGHT, &max) != 0)
		return -1;
	if (max.total_size > VPU_DEC_IOVA_LIMIT - VPU_DEC_IOVA_BASE) {
		log_error("vpu_dec: layout %u does not fit the IOVA window\n",
			  max.total_size);
		return -1;
	}
	/* The initial layout uses 4 DPB/OUTPUT2 buffers.  After the initial
	 * SESSION_SEQ_CHANGED the firmware asks for fw_min_count buffers
	 * (7 for the 720p case), and 1440p needs a larger arena than the
	 * default layout.  Reserve the whole 0x31000000..0x40000000 window
	 * so the relayout cannot outgrow the mapping. */
	arena.capacity = VPU_DEC_IOVA_LIMIT - VPU_DEC_IOVA_BASE;

	while (off < arena.capacity) {
		uint32_t want = arena.capacity - off;
		uint64_t ref = 0, pa = 0;
		uint8_t *va = NULL;

		if (want > VPU_DEC_CHUNK_MAX)
			want = VPU_DEC_CHUNK_MAX;
		while (want >= 4096U) {
			ref = vpu_dma_alloc(want);
			if (ref)
				break;
			want = (want >> 1) & ~4095U;
		}
		if (!ref)
			goto fail;
		va = (uint8_t *)vpu_dma_va(ref);
		pa = vpu_dma_pa(ref);
		if (va == NULL || pa == 0 || (pa & 4095U)) {
			vpu_dma_free(ref);
			goto fail;
		}
		if (vpu_smmu_map(VPU_DEC_IOVA_BASE + off, pa, want) != 0) {
			vpu_dma_free(ref);
			goto fail;
		}
		if (arena.count >= VPU_DEC_MAX_CHUNKS) {
			vpu_dma_free(ref);
			goto fail;
		}
		arena.chunk[arena.count].ref = ref;
		arena.chunk[arena.count].iova = VPU_DEC_IOVA_BASE + off;
		arena.chunk[arena.count].bytes = want;
		arena.chunk[arena.count].va = va;
		arena.count++;
		memset(va, 0, want);
		off += want;
	}
	vpu_mb();
	arena.ready = 1;
	log_info("vpu_dec: arena ready, %u bytes at iova %x in %u chunks\n",
		 arena.capacity, VPU_DEC_IOVA_BASE, arena.count);
	return 0;
fail:
	log_error("vpu_dec: arena allocation failed at offset %x\n", off);
	for (unsigned i = 0; i < arena.count; i++)
		vpu_dma_free(arena.chunk[i].ref);
	arena.count = 0;
	arena.capacity = 0;
	return -1;
}

static void dec_parse_seq_change(struct vpu_hfi_msg_event_notify_pkt *ev,
				 uint32_t bytes)
{
	uint8_t *p = (uint8_t *)ev->ext_event_data;
	uint8_t *end = (uint8_t *)ev + bytes;
	uint32_t n = ev->event_data2;
	uint32_t i;

	vpu_dec_seq_seen = 1;
	log_info("vpu_dec: sequence_changed data1=%x nprops=%u bytes=%u\n",
		 ev->event_data1, n, bytes);

	for (i = 0; i < n; i++) {
		uint32_t pt;

		if (p + 4 > end)
			break;
		memcpy(&pt, p, 4);
		p += 4;
		switch (pt) {
		case VPU_HFI_PROP_FRAME_SIZE: {
			struct vpu_hfi_framesize f;

			if (p + sizeof(f) > end)
				return;
			memcpy(&f, p, sizeof(f));
			p += sizeof(f);
			log_info("vpu_dec: seq frame type=%u %ux%u\n",
				 f.buffer_type, f.width, f.height);
			break;
		}
		case VPU_HFI_PROP_PROFILE_LEVEL_CURRENT: {
			struct vpu_hfi_profile_level pl;

			if (p + sizeof(pl) > end)
				return;
			memcpy(&pl, p, sizeof(pl));
			p += sizeof(pl);
			log_info("vpu_dec: seq profile=%u level=%u\n",
				 pl.profile, pl.level);
			break;
		}
		case VPU_HFI_PROP_VDEC_PIXEL_BITDEPTH: {
			uint32_t v[2];

			if (p + 8 > end)
				return;
			memcpy(v, p, 8);
			p += 8;
			log_info("vpu_dec: seq bitdepth type=%u depth=%u\n",
				 v[0], v[1]);
			break;
		}
		case VPU_HFI_PROP_VDEC_PIC_STRUCT: {
			uint32_t v;

			if (p + 4 > end)
				return;
			memcpy(&v, p, 4);
			p += 4;
			log_info("vpu_dec: seq pic_struct=%u\n", v);
			break;
		}
		case VPU_HFI_PROP_VDEC_COLOUR_SPACE: {
			uint32_t v;

			if (p + 4 > end)
				return;
			memcpy(&v, p, 4);
			p += 4;
			log_info("vpu_dec: seq colour_space=%x\n", v);
			break;
		}
		case VPU_HFI_PROP_VDEC_ENTROPY: {
			uint32_t v;

			if (p + 4 > end)
				return;
			memcpy(&v, p, 4);
			p += 4;
			log_info("vpu_dec: seq entropy=%x\n", v);
			break;
		}
		case VPU_HFI_PROP_BUFFER_REQUIREMENTS: {
			struct vpu_hfi_buffer_requirements r;

			if (p + sizeof(r) > end)
				return;
			memcpy(&r, p, sizeof(r));
			p += sizeof(r);
			log_info("vpu_dec: seq bufreq type=%u size=%u region=%u hold=%u min=%u actual=%u contig=%u align=%u\n",
				 r.type, r.size, r.region_size, r.hold_count,
				 r.count_min, r.count_actual, r.contiguous,
				 r.alignment);
			break;
		}
		case VPU_HFI_INDEX_EXTRADATA_INPUT_CROP: {
			uint32_t c[7];

			if (p + 28 > end)
				return;
			memcpy(c, p, 28);
			p += 28;
			log_info("vpu_dec: seq crop l=%u t=%u %ux%u\n",
				 c[3], c[4], c[5], c[6]);
			break;
		}
		case VPU_HFI_PROP_VDEC_DPB_COUNTS: {
			struct vpu_hfi_dpb_counts d;

			if (p + sizeof(d) > end)
				return;
			memcpy(&d, p, sizeof(d));
			p += sizeof(d);
			vpu_dec_seq_fw_min_count = d.fw_min_count;
			log_info("vpu_dec: seq dpb max=%u refs=%u buffering=%u reorder=%u fw_min=%u\n",
				 d.max_dpb_count, d.max_ref_frames,
				 d.max_dec_buffering, d.max_reorder_frames,
				 d.fw_min_count);
			break;
		}
		default:
			log_warn("vpu_dec: seq unknown prop %x (index %u)\n",
				 pt, i);
			return;
		}
	}
}

static int dec_event(uint8_t *pkt, uint32_t bytes)
{
	struct vpu_hfi_msg_event_notify_pkt *ev = (void *)pkt;

	if (bytes < sizeof(*ev)) {
		log_warn("vpu_dec: short event packet (%u)\n", bytes);
		return 0;
	}
	log_warn("vpu_dec: event id=%x data1=%x data2=%x\n",
		 ev->event_id, ev->event_data1, ev->event_data2);
	if (ev->event_id == VPU_HFI_EVENT_SESSION_SEQ_CHANGED)
		dec_parse_seq_change(ev, bytes);
	/* HFI_EVENT_SYS_ERROR / HFI_EVENT_SESSION_ERROR are terminal. */
	return ev->event_id == VPU_HFI_EVENT_SYS_ERROR ||
	       ev->event_id == VPU_HFI_EVENT_SESSION_ERROR ? -1 : 0;
}

static int wait_response(uint32_t session_id, uint32_t expected,
			 uint8_t *pkt, uint32_t cap, uint64_t timeout_ns);

static int dec_wait_seq_change(uint32_t sid, uint8_t *pkt, uint32_t cap)
{
	uint64_t deadline = vpu_now_ns() + 2000000000ULL;

	vpu_dec_seq_seen = 0;
	for (;;) {
		uint32_t n = 0;
		int r = vpu_core_hfi_read(pkt, cap, &n);

		if (r > 0) {
			struct vpu_hfi_pkt_hdr *h = (void *)pkt;

			vpu_core_hfi_ack();
			if (h->pkt_type == VPU_HFI_MSG_EVENT_NOTIFY) {
				if (dec_event(pkt, n) != 0)
					return -1;
				if (vpu_dec_seq_seen)
					return 0;
			} else {
				log_warn("vpu_dec: msg %x (%u) while waiting sequence change\n",
					 h->pkt_type, n);
			}
		} else if (r < 0) {
			return -1;
		}
		if (vpu_now_ns() >= deadline) {
			log_error("vpu_dec: timeout waiting sequence change\n");
			return -1;
		}
		OSSelfNanoSleep(1000000ULL);
	}
	(void)sid;
}

static int dec_flush_output(uint32_t sid, uint8_t *pkt, uint32_t cap)
{
	uint32_t n = vpu_hfi_build_session_cmd(pkt, cap,
					       VPU_HFI_CMD_SESSION_FLUSH, sid);

	if (n == 0)
		return -1;
	*(uint32_t *)(pkt + 12) = 0x1000002U; /* HFI_FLUSH_OUTPUT */
	*(uint32_t *)pkt = 16;
	if (vpu_core_hfi_send(pkt, 16) != 0)
		return -1;
	return wait_response(sid, VPU_HFI_MSG_SESSION_FLUSH, pkt, cap,
			     VPU_DEC_CTL_TIMEOUT_NS);
}

static int wait_response(uint32_t session_id, uint32_t expected,
			 uint8_t *pkt, uint32_t cap, uint64_t timeout_ns)
{
	uint64_t deadline = vpu_now_ns() + timeout_ns;

	for (;;) {
		uint32_t n = 0;
		int r = vpu_core_hfi_read(pkt, cap, &n);

		if (r > 0) {
			struct vpu_hfi_pkt_hdr *h = (void *)pkt;

			vpu_core_hfi_ack();
			if (h->pkt_type == expected) {
				struct vpu_hfi_msg_session_hdr_pkt *m = (void *)pkt;

				if (n < sizeof(*m))
					return -1;
				if (m->shdr.session_id != session_id)
					log_warn("vpu_dec: response sid=%x want %x\n",
						 m->shdr.session_id, session_id);
				if (m->error_type != 0) {
					log_error("vpu_dec: HFI %x error=%x\n",
						  expected, m->error_type);
					return -1;
				}
				return 0;
			}
			if (h->pkt_type == VPU_HFI_MSG_EVENT_NOTIFY) {
				if (dec_event(pkt, n) != 0)
					return -1;
			} else if (h->pkt_type == VPU_HFI_MSG_SESSION_EMPTY_BUFFER) {
				struct vpu_hfi_msg_session_empty_buffer_done_pkt *e =
					(void *)pkt;

				log_warn("vpu_dec: unexpected empty-done err=%x len=%u tag=%u off=%u\n",
					 e->shdr.error_type, e->filled_len,
					 e->input_tag, e->offset);
			} else if (h->pkt_type == VPU_HFI_MSG_SESSION_FILL_BUFFER) {
				struct vpu_hfi_msg_session_fbd_uncompressed_plane0_pkt *fb =
					(void *)pkt;

				log_warn("vpu_dec: unexpected FBD stream=%u err=%x flags=%x len=%u off=%u tag=%u pic=%x\n",
					 fb->stream_id, fb->error_type, fb->flags,
					 fb->filled_len, fb->offset, fb->output_tag,
					 fb->picture_type);
			} else {
				log_warn("vpu_dec: unexpected HFI msg %x (%u) waiting %x\n",
					 h->pkt_type, h->size, expected);
			}
		} else if (r < 0) {
			log_error("vpu_dec: malformed HFI packet\n");
			return -1;
		}
		if (vpu_now_ns() >= deadline) {
			log_error("vpu_dec: timeout waiting HFI %x\n", expected);
			return -1;
		}
		OSSelfNanoSleep(200ULL * 1000ULL);
	}
}

static int dec_cmd(uint32_t session_id, uint32_t cmd, uint32_t expected,
		   uint8_t *pkt, uint32_t cap)
{
	uint32_t n = vpu_hfi_build_session_cmd(pkt, cap, cmd, session_id);

	if (n == 0 || vpu_core_hfi_send(pkt, n) != 0)
		return -1;
	return wait_response(session_id, expected, pkt, cap,
			     VPU_DEC_CTL_TIMEOUT_NS);
}

static int dec_prop(uint32_t sid, uint8_t *pkt, uint32_t prop,
		    const void *payload, uint32_t bytes)
{
	uint32_t n;

	n = vpu_hfi_build_session_set_property(pkt,
		VPU_HFI_MAX_PKT_SIZE, sid, prop, payload, bytes);

	if (n == 0 || vpu_core_hfi_send(pkt, n) != 0)
		return -1;
	return 0;
}

static int dec_config(uint32_t sid, uint8_t *pkt,
		      const struct vpu_h264_layout *l, int with_core)
{
	struct vpu_hfi_videocores_usage_type core = { VPU_HFI_CORE_ID_1 };
	struct vpu_hfi_uncompressed_format_select fmt;
	struct vpu_hfi_uncompressed_plane_constraints_info con;
	struct vpu_hfi_buffer_count_actual bc;
	struct vpu_hfi_multi_stream ms = {0};
	struct vpu_hfi_framesize fs;
	struct vpu_hfi_buffer_size_actual bs;

	if (with_core &&
	    dec_prop(sid, pkt, VPU_HFI_PROP_VIDEOCORES_USAGE, &core,
		     sizeof(core)) != 0)
		return -1;

	fmt.buffer_type = VPU_HFI_BUFFER_OUTPUT;
	fmt.format = VPU_HFI_COLOR_FORMAT_NV12_UBWC;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_UNCOMPRESSED_FORMAT_SELECT, &fmt,
		     sizeof(fmt)) != 0)
		return -1;
	fmt.buffer_type = VPU_HFI_BUFFER_OUTPUT2;
	fmt.format = VPU_HFI_COLOR_FORMAT_NV12;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_UNCOMPRESSED_FORMAT_SELECT, &fmt,
		     sizeof(fmt)) != 0)
		return -1;

	memset(&con, 0, sizeof(con));
	con.buffer_type = VPU_HFI_BUFFER_OUTPUT2;
	con.num_planes = 2;
	con.plane_format[0].stride_multiples = 128;
	con.plane_format[0].max_stride = 8192;
	con.plane_format[0].min_plane_buffer_height_multiple = 32;
	con.plane_format[0].buffer_alignment = 256;
	con.plane_format[1].stride_multiples = 128;
	con.plane_format[1].max_stride = 8192;
	con.plane_format[1].min_plane_buffer_height_multiple = 16;
	con.plane_format[1].buffer_alignment = 256;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_UNCOMPRESSED_PLANE_CONSTRAINTS, &con,
		     sizeof(con)) != 0)
		return -1;

	bc.type = VPU_HFI_BUFFER_INPUT;
	bc.count_actual = 32;
	bc.count_min_host = 32;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_BUFFER_COUNT_ACTUAL, &bc,
		     sizeof(bc)) != 0)
		return -1;
	bc.type = VPU_HFI_BUFFER_OUTPUT;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_BUFFER_COUNT_ACTUAL, &bc,
		     sizeof(bc)) != 0)
		return -1;
	bc.type = VPU_HFI_BUFFER_OUTPUT2;
	bc.count_actual = l->out2_count;
	bc.count_min_host = l->out2_count;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_BUFFER_COUNT_ACTUAL, &bc,
		     sizeof(bc)) != 0)
		return -1;

	ms.buffer_type = VPU_HFI_BUFFER_OUTPUT;
	ms.enable = 0;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_VDEC_MULTI_STREAM, &ms,
		     sizeof(ms)) != 0)
		return -1;
	ms.buffer_type = VPU_HFI_BUFFER_OUTPUT2;
	ms.enable = 1;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_VDEC_MULTI_STREAM, &ms,
		     sizeof(ms)) != 0)
		return -1;

	fs.buffer_type = VPU_HFI_BUFFER_INPUT;
	fs.width = l->src_width;
	fs.height = l->src_height;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_FRAME_SIZE, &fs, sizeof(fs)) != 0)
		return -1;
	fs.buffer_type = VPU_HFI_BUFFER_OUTPUT2;
	fs.width = l->dst_width;
	fs.height = l->dst_height;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_FRAME_SIZE, &fs, sizeof(fs)) != 0)
		return -1;

	bs.type = VPU_HFI_BUFFER_OUTPUT;
	bs.size = l->dpb_size;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_BUFFER_SIZE_ACTUAL, &bs,
		     sizeof(bs)) != 0)
		return -1;
	bs.type = VPU_HFI_BUFFER_OUTPUT2;
	bs.size = l->out2_size;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_BUFFER_SIZE_ACTUAL, &bs,
		     sizeof(bs)) != 0)
		return -1;

	return 0;
}

/* Capture-side config after HFI START, in Linux Iris's out-array order:
 * FRAME_SIZE, FORMAT_SELECT, CONSTRAINTS, BUFFER_COUNT, MULTI_STREAM,
 * BUFFER_SIZE.  Sending counts before frame size appeared to trip the
 * firmware into HFI_EVENT_SYS_ERROR. */
static int dec_capture_config(uint32_t sid, uint8_t *pkt,
			      const struct vpu_h264_layout *l)
{
	struct vpu_hfi_uncompressed_format_select fmt = {0};
	struct vpu_hfi_uncompressed_plane_constraints_info con;
	struct vpu_hfi_buffer_count_actual bc = {0};
	struct vpu_hfi_multi_stream ms = {0};
	struct vpu_hfi_framesize fs;
	struct vpu_hfi_buffer_size_actual bs;

	fs.buffer_type = VPU_HFI_BUFFER_INPUT;
	fs.width = l->src_width;
	fs.height = l->src_height;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_FRAME_SIZE, &fs, sizeof(fs)) != 0)
		return -1;
	fs.buffer_type = VPU_HFI_BUFFER_OUTPUT2;
	fs.width = l->dst_width;
	fs.height = l->dst_height;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_FRAME_SIZE, &fs, sizeof(fs)) != 0)
		return -1;

	fmt.buffer_type = VPU_HFI_BUFFER_OUTPUT;
	fmt.format = VPU_HFI_COLOR_FORMAT_NV12_UBWC;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_UNCOMPRESSED_FORMAT_SELECT, &fmt,
		     sizeof(fmt)) != 0)
		return -1;
	fmt.buffer_type = VPU_HFI_BUFFER_OUTPUT2;
	fmt.format = VPU_HFI_COLOR_FORMAT_NV12;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_UNCOMPRESSED_FORMAT_SELECT, &fmt,
		     sizeof(fmt)) != 0)
		return -1;

	memset(&con, 0, sizeof(con));
	con.buffer_type = VPU_HFI_BUFFER_OUTPUT2;
	con.num_planes = 2;
	con.plane_format[0].stride_multiples = 128;
	con.plane_format[0].max_stride = 8192;
	con.plane_format[0].min_plane_buffer_height_multiple = 32;
	con.plane_format[0].buffer_alignment = 256;
	con.plane_format[1].stride_multiples = 128;
	con.plane_format[1].max_stride = 8192;
	con.plane_format[1].min_plane_buffer_height_multiple = 16;
	con.plane_format[1].buffer_alignment = 256;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_UNCOMPRESSED_PLANE_CONSTRAINTS, &con,
		     sizeof(con)) != 0)
		return -1;

	bc.type = VPU_HFI_BUFFER_INPUT;
	bc.count_actual = 32;
	bc.count_min_host = 32;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_BUFFER_COUNT_ACTUAL, &bc,
		     sizeof(bc)) != 0)
		return -1;
	bc.type = VPU_HFI_BUFFER_OUTPUT;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_BUFFER_COUNT_ACTUAL, &bc,
		     sizeof(bc)) != 0)
		return -1;
	bc.type = VPU_HFI_BUFFER_OUTPUT2;
	bc.count_actual = l->out2_count;
	bc.count_min_host = l->out2_count;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_BUFFER_COUNT_ACTUAL, &bc,
		     sizeof(bc)) != 0)
		return -1;

	ms.buffer_type = VPU_HFI_BUFFER_OUTPUT;
	ms.enable = 0;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_VDEC_MULTI_STREAM, &ms,
		     sizeof(ms)) != 0)
		return -1;
	ms.buffer_type = VPU_HFI_BUFFER_OUTPUT2;
	ms.enable = 1;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_VDEC_MULTI_STREAM, &ms,
		     sizeof(ms)) != 0)
		return -1;

	bs.type = VPU_HFI_BUFFER_OUTPUT;
	bs.size = l->dpb_size;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_BUFFER_SIZE_ACTUAL, &bs,
		     sizeof(bs)) != 0)
		return -1;
	bs.type = VPU_HFI_BUFFER_OUTPUT2;
	bs.size = l->out2_size;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_BUFFER_SIZE_ACTUAL, &bs,
		     sizeof(bs)) != 0)
		return -1;
	return 0;
}

static int dec_controls(uint32_t sid, uint8_t *pkt,
			const struct vpu_h264_layout *l)
{
	uint32_t work_route = 4; /* sc8280xp_data.num_vpp_pipe (VPU20 P4) */
	uint32_t work_mode = VPU_HFI_STAGE_2;
	uint32_t mbs = (l->src_width / 16U) * (l->src_height / 16U);

	/* Linux Iris's iris_res_is_less_than(1280,720,1280,720) is false, so
	 * this stream selects STAGE_2. */
	(void)mbs;
	if (dec_prop(sid, pkt, VPU_HFI_PROP_WORK_ROUTE, &work_route,
		     sizeof(work_route)) != 0)
		return -1;
	return dec_prop(sid, pkt, VPU_HFI_PROP_WORK_MODE, &work_mode,
			sizeof(work_mode));
}

static int dec_set_internal(uint32_t sid, uint8_t *pkt,
			    uint32_t buf_type, uint32_t size, uint32_t iova)
{
	uint32_t n = vpu_hfi_build_session_set_buffers(pkt,
		VPU_HFI_MAX_PKT_SIZE, sid, buf_type, size, size, iova);

	if (n == 0 || vpu_core_hfi_send(pkt, n) != 0)
		return -1;
	return 0;
}

static int dec_setup_buffers(uint32_t sid, uint8_t *pkt,
			     const struct vpu_h264_layout *l)
{
	if (dec_set_internal(sid, pkt, VPU_HFI_BUFFER_INTERNAL_PERSIST_1,
			     l->persist_size, VPU_DEC_IOVA_BASE + l->off_persist))
		return -1;
	if (dec_set_internal(sid, pkt, VPU_HFI_BUFFER_INTERNAL_SCRATCH,
			     l->bin_size, VPU_DEC_IOVA_BASE + l->off_bin))
		return -1;
	if (dec_set_internal(sid, pkt, VPU_HFI_BUFFER_INTERNAL_SCRATCH_1,
			     l->scratch_size,
			     VPU_DEC_IOVA_BASE + l->off_scratch))
		return -1;
	return 0;
}

/* Linux's iris_alloc_and_queue_input_int_bufs(): after a sequence change
 * it releases and re-queues the input internal buffers (BIN/SCRATCH_1)
 * before stage/pipe, resume, and the capture buffers. */
static int dec_reset_input_internal(uint32_t sid, uint8_t *pkt,
				    const struct vpu_h264_layout *l)
{
	static const uint32_t types[2] = {
		VPU_HFI_BUFFER_INTERNAL_SCRATCH,
		VPU_HFI_BUFFER_INTERNAL_SCRATCH_1,
	};
	uint32_t sizes[2] = { l->bin_size, l->scratch_size };
	uint32_t offsets[2] = { l->off_bin, l->off_scratch };

	for (unsigned i = 0; i < 2; i++) {
		uint32_t n = vpu_hfi_build_session_set_buffers(pkt,
			VPU_HFI_MAX_PKT_SIZE, sid, types[i], sizes[i], 0,
			VPU_DEC_IOVA_BASE + offsets[i]);
		struct vpu_hfi_session_set_buffers_pkt *sp = (void *)pkt;

		if (n == 0)
			return -1;
		sp->shdr.hdr.pkt_type = VPU_HFI_CMD_SESSION_RELEASE_BUFFERS;
		if (vpu_core_hfi_send(pkt, n) != 0)
			return -1;
	}
	if (dec_set_internal(sid, pkt, VPU_HFI_BUFFER_INTERNAL_SCRATCH,
			     l->bin_size, VPU_DEC_IOVA_BASE + l->off_bin) != 0)
		return -1;
	if (dec_set_internal(sid, pkt, VPU_HFI_BUFFER_INTERNAL_SCRATCH_1,
			     l->scratch_size,
			     VPU_DEC_IOVA_BASE + l->off_scratch) != 0)
		return -1;
	return 0;
}

static int dec_queue_outputs(uint32_t sid, uint8_t *pkt,
			     const struct vpu_h264_layout *l)
{
	unsigned i;

	for (i = 0; i < l->dpb_count; i++) {
		uint32_t iova = VPU_DEC_IOVA_BASE + l->off_dpb +
			i * l->dpb_size;
		uint32_t n = vpu_hfi_build_session_fill_buffer(pkt,
			VPU_HFI_MAX_PKT_SIZE, sid, 0, l->dpb_size, 0, i,
			iova);
		if (n == 0 || vpu_core_hfi_send(pkt, n) != 0)
			return -1;
	}
	for (i = 0; i < l->out2_count; i++) {
		uint32_t iova = VPU_DEC_IOVA_BASE + l->off_out2 +
			i * l->out2_size;
		uint32_t n = vpu_hfi_build_session_fill_buffer(pkt,
			VPU_HFI_MAX_PKT_SIZE, sid, 1, l->out2_size, 0, i,
			iova);
		if (n == 0 || vpu_core_hfi_send(pkt, n) != 0)
			return -1;
	}
	return 0;
}

static int dec_queue_input(uint32_t sid, uint8_t *pkt,
			   const struct vpu_h264_layout *l,
			   uint32_t input_bytes)
{
	uint32_t n = vpu_hfi_build_session_empty_buffer(pkt,
		VPU_HFI_MAX_PKT_SIZE, sid, l->input_size, input_bytes, 0,
		VPU_DEC_IOVA_BASE + l->off_input, 0);

	if (n == 0 || vpu_core_hfi_send(pkt, n) != 0)
		return -1;
	return 0;
}

static int dec_queue_eos(uint32_t sid, uint8_t *pkt)
{
	struct vpu_hfi_session_empty_buffer_compressed_pkt eos;

	/* Sentinel EOS, same 0xdeadb000 packet_buffer Linux's session_drain
	 * uses. It drains reorder-delayed frames without a real address. */
	memset(&eos, 0, sizeof(eos));
	eos.shdr.hdr.size = sizeof(eos);
	eos.shdr.hdr.pkt_type = VPU_HFI_CMD_SESSION_EMPTY_BUFFER;
	eos.shdr.session_id = sid;
	eos.flags = VPU_HFI_BUFFERFLAG_EOS;
	eos.packet_buffer = 0xdeadb000U;
	eos.input_tag = VPU_DEC_EOS_TAG;
	(void)pkt;
	if (vpu_core_hfi_send(&eos, sizeof(eos)) != 0)
		return -1;
	return 0;
}

static int wait_frame(uint32_t sid, uint8_t *pkt, uint32_t cap,
		      const struct vpu_h264_layout *l,
		      uint8_t *output, uint32_t output_capacity,
		      struct vpu_decode_output *out)
{
	uint64_t deadline = vpu_now_ns() + VPU_DEC_TIMEOUT_NS;
	unsigned dpb_done = 0, empty_done = 0, eos_flushed = 0;
	uint32_t input_consumed = 0;

	for (;;) {
		uint32_t n = 0;
		int r = vpu_core_hfi_read(pkt, cap, &n);

		if (r > 0) {
			struct vpu_hfi_pkt_hdr *h = (void *)pkt;

			vpu_core_hfi_ack();
			if (h->pkt_type == VPU_HFI_MSG_SESSION_FILL_BUFFER) {
				struct vpu_hfi_msg_session_fbd_uncompressed_plane0_pkt *fb =
					(void *)pkt;
				uint32_t src_off;

				if (n < sizeof(*fb)) {
					log_error("vpu_dec: short FBD (%u)\n", n);
					return -1;
				}
				if (fb->error_type) {
					log_error("vpu_dec: FBD error=%x\n",
						  fb->error_type);
					return -1;
				}
				if (fb->stream_id == 0) {
					dpb_done++;
					log_info("vpu_dec: DPB done tag=%u len=%u\n",
						 fb->output_tag, fb->filled_len);
					continue;
				}
				if (fb->stream_id != 1 || fb->output_tag >= l->out2_count) {
					log_warn("vpu_dec: FBD stream=%u tag=%u\n",
						 fb->stream_id, fb->output_tag);
					continue;
				}
				log_info("vpu_dec: OUTPUT2 done tag=%u len=%u off=%u pic=%x flags=%x\n",
					 fb->output_tag, fb->filled_len,
					 fb->offset, fb->picture_type, fb->flags);
				if (fb->filled_len == 0) {
					if (fb->flags & VPU_HFI_BUFFERFLAG_EOS &&
					    !eos_flushed) {
						eos_flushed = 1;
						/* Linux flushes OUTPUT on an
						 * EOS FBD with no payload. */
						n = vpu_hfi_build_session_cmd(pkt,
							cap,
							VPU_HFI_CMD_SESSION_FLUSH,
							sid);
						if (n == 0)
							return -1;
						/* Need flush_type right after the
						 * 12-byte session header. */
						*(uint32_t *)(pkt + 12) = 0x1000002U;
						*(uint32_t *)pkt = 16;
						if (vpu_core_hfi_send(pkt, 16) != 0)
							return -1;
					}
					continue;
				}
				if (fb->offset > l->out2_size ||
				    fb->filled_len > l->out2_size - fb->offset ||
				    fb->filled_len > output_capacity)
					return -1;
				src_off = l->off_out2 +
					fb->output_tag * l->out2_size + fb->offset;
				if (arena_read(src_off, output,
					       fb->filled_len) != 0)
					return -1;
				out->width = l->width;
				out->height = l->height;
				out->stride = l->stride;
				out->output_bytes = fb->filled_len;
				out->picture_type = fb->picture_type;
				out->flags = fb->flags;
				out->input_consumed = input_consumed;
				out->reserved = 0;
				return 0;
			}
			if (h->pkt_type == VPU_HFI_MSG_SESSION_EMPTY_BUFFER) {
				struct vpu_hfi_msg_session_empty_buffer_done_pkt *e =
					(void *)pkt;
				if (n < sizeof(*e))
					return -1;
				empty_done++;
				if (e->input_tag == 0)
					input_consumed = e->filled_len;
				log_info("vpu_dec: input done tag=%u len=%u err=%x\n",
					 e->input_tag, e->filled_len,
					 e->shdr.error_type);
				continue;
			}
			if (h->pkt_type == VPU_HFI_MSG_SESSION_FLUSH) {
				log_info("vpu_dec: flush done\n");
				continue;
			}
			if (h->pkt_type == VPU_HFI_MSG_EVENT_NOTIFY) {
				if (dec_event(pkt, n) != 0)
					return -1;
				continue;
			}
			if (h->pkt_type == VPU_HFI_MSG_SESSION_PROPERTY_INFO) {
				log_info("vpu_dec: session property info\n");
				continue;
			}
			log_warn("vpu_dec: unexpected HFI msg %x (%u)\n",
				 h->pkt_type, h->size);
		} else if (r < 0) {
			log_error("vpu_dec: malformed HFI packet while decoding\n");
			return -1;
		}
		if (vpu_now_ns() >= deadline) {
			log_error("vpu_dec: decode timeout (dpb=%u empty=%u)\n",
				  dpb_done, empty_done);
			return -1;
		}
		OSSelfNanoSleep(200ULL * 1000ULL);
	}
}

int vpu_decode_h264(uint32_t width, uint32_t height,
		    const uint8_t *input, uint32_t input_bytes,
		    uint8_t *output, uint32_t output_capacity,
		    struct vpu_decode_output *out)
{
	struct vpu_h264_layout l;
	uint8_t pkt[VPU_HFI_MAX_RESP_PKT_SIZE];
	uint32_t n;
	int rc = -1;
	unsigned opened = 0, loaded = 0, started = 0;

	if (out == NULL || input == NULL || output == NULL ||
	    vpu_h264_layout(width, height, &l) != 0 ||
	    input_bytes == 0 || input_bytes > l.input_size ||
	    output_capacity < l.out2_size || !vpu_core_is_ready())
		return -1;
	if (vpu_core_claim_session())
		return -1;
	if (ensure_arena() != 0)
		goto out;
	if (arena_write(l.off_input, input, input_bytes) != 0)
		goto out;
	vpu_mb();

	n = vpu_hfi_build_session_init(pkt, sizeof(pkt), VPU_DEC_SESSION_ID,
				       VPU_HFI_SESSION_DEC,
				       VPU_HFI_CODEC_H264);
	if (n == 0 || vpu_core_hfi_send(pkt, n) != 0)
		goto out;
	if (wait_response(VPU_DEC_SESSION_ID, VPU_HFI_MSG_SYS_SESSION_INIT,
			  pkt, sizeof(pkt), VPU_DEC_CTL_TIMEOUT_NS) != 0)
		goto out;
	opened = 1;

	if (dec_config(VPU_DEC_SESSION_ID, pkt, &l, 1) != 0 ||
	    dec_controls(VPU_DEC_SESSION_ID, pkt, &l) != 0)
		goto cleanup;
	if (dec_setup_buffers(VPU_DEC_SESSION_ID, pkt, &l) != 0)
		goto cleanup;

	if (dec_cmd(VPU_DEC_SESSION_ID, VPU_HFI_CMD_SESSION_LOAD_RESOURCES,
		    VPU_HFI_MSG_SESSION_LOAD_RESOURCES, pkt, sizeof(pkt)) != 0)
		goto cleanup;
	loaded = 1;
	if (dec_cmd(VPU_DEC_SESSION_ID, VPU_HFI_CMD_SESSION_START,
		    VPU_HFI_MSG_SESSION_START, pkt, sizeof(pkt)) != 0)
		goto cleanup;
	started = 1;

	/* Linux queues the first input buffer while OUTPUT is streaming,
	 * before the capture-side configuration is set.  The firmware then
	 * parses the SPS and can accept the capture config. */
	if (dec_queue_input(VPU_DEC_SESSION_ID, pkt, &l, input_bytes) != 0)
		goto cleanup;
	/* Firmware parses the SPS and reports the sequence change now.  Linux
	 * reads the changed properties, flushes OUTPUT, then applies capture
	 * config (with the fw_min_count it just learned). */
	if (dec_wait_seq_change(VPU_DEC_SESSION_ID, pkt, sizeof(pkt)) != 0)
		goto cleanup;
	if (vpu_dec_seq_fw_min_count >= 1 &&
	    vpu_dec_seq_fw_min_count <= 64) {
		/* Re-run layout with the count the firmware asked for; the
		 * first layout was built for the default 4 DPB buffers. */
		if (vpu_h264_layout(width, height, &l) != 0)
			goto cleanup;
		l.out2_count = vpu_dec_seq_fw_min_count;
		l.dpb_count = vpu_dec_seq_fw_min_count;
		l.off_out2 = (l.off_dpb + l.dpb_size * l.dpb_count + 4095U) &
			     ~4095U;
		l.total_size = (l.off_out2 + l.out2_size * l.out2_count + 4095U) &
			       ~4095U;
		log_info("vpu_dec: relayout count=%u total=%u cap=%u\n",
			 l.dpb_count, l.total_size, arena.capacity);
		if (l.total_size > arena.capacity)
			goto cleanup;
	}
	if (dec_flush_output(VPU_DEC_SESSION_ID, pkt, sizeof(pkt)) != 0)
		goto cleanup;
	/* Linux re-issues the capture-plane config params after START, before
	 * queueing the internal DPB fill buffers (capture-array order). */
	if (dec_capture_config(VPU_DEC_SESSION_ID, pkt, &l) != 0)
		goto cleanup;
	if (dec_reset_input_internal(VPU_DEC_SESSION_ID, pkt, &l) != 0)
		goto cleanup;
	/* On the DRC path Iris re-applies STAGE and PIPE before resuming. */
	if (dec_controls(VPU_DEC_SESSION_ID, pkt, &l) != 0)
		goto cleanup;
	/* Venus sends HFI_CMD_SESSION_CONTINUE after the DRC reconfig, and
	 * Iris's session_resume_drc maps to the same command.  Without it the
	 * firmware stays paused and no FBD arrives. */
	n = vpu_hfi_build_session_cmd(pkt, sizeof(pkt),
				      VPU_HFI_CMD_SESSION_CONTINUE,
				      VPU_DEC_SESSION_ID);
	if (n == 0 || vpu_core_hfi_send(pkt, n) != 0)
		goto cleanup;
	log_info("vpu_dec: sent SESSION_CONTINUE after capture config\n");
	if (dec_queue_outputs(VPU_DEC_SESSION_ID, pkt, &l) != 0)
		goto cleanup;
	if (dec_queue_eos(VPU_DEC_SESSION_ID, pkt) != 0)
		goto cleanup;
	if (wait_frame(VPU_DEC_SESSION_ID, pkt, sizeof(pkt), &l, output,
		       output_capacity, out) != 0)
		goto cleanup;
	rc = 0;

cleanup:
	if (started || loaded) {
		if (started)
			(void)dec_cmd(VPU_DEC_SESSION_ID,
				VPU_HFI_CMD_SESSION_STOP,
				VPU_HFI_MSG_SESSION_STOP, pkt, sizeof(pkt));
		(void)dec_cmd(VPU_DEC_SESSION_ID,
			VPU_HFI_CMD_SESSION_RELEASE_RESOURCES,
			VPU_HFI_MSG_SESSION_RELEASE_RESOURCES,
			pkt, sizeof(pkt));
	}
	if (opened) {
		n = vpu_hfi_build_session_end(pkt, sizeof(pkt), VPU_DEC_SESSION_ID);
		if (n != 0 && vpu_core_hfi_send(pkt, n) == 0)
			(void)wait_response(VPU_DEC_SESSION_ID,
				VPU_HFI_MSG_SYS_SESSION_END, pkt, sizeof(pkt),
				VPU_DEC_CTL_TIMEOUT_NS);
	}
out:
	vpu_core_release_session();
	if (rc != 0)
		log_error("vpu_dec: decode transaction failed\n");
	return rc;
}

/* ------------------------------------------------------------------ *
 * Streaming decoder: one HFI session across many access units.
 *
 * vpu_video_begin() opens the session and does the LOAD_RESOURCES/START
 * sequence.  vpu_video_step() accepts one Annex-B access unit, returns one
 * display-order NV12 frame when one is ready, and re-queues every DPB /
 * OUTPUT2 FILL_BUFFER the firmware hands back.  This is the decoder side
 * of apps/video; it deliberately does not know about MP4 or windows.
 * ------------------------------------------------------------------ */
struct vpu_video_state {
	unsigned used, opened, loaded, started, configured;
	unsigned input_busy_mask, eos_sent, eos_done;
	uint32_t input2_off;
	uint32_t width, height;
	uint32_t last_input_consumed;
	struct vpu_h264_layout l;
};

static struct vpu_video_state vpu_video;

/* Two queued input slots let a frame and the next AU share one step even
 * when the firmware returns the frame before the previous input is done. */
static uint32_t vpu_video_free_input_mask(void)
{
	uint32_t mask = (~vpu_video.input_busy_mask) & 3U;
	if (vpu_video.input2_off == 0U)
		mask &= 1U;
	return mask;
}

static int video_requeue_fill(uint32_t stream_id, uint32_t tag,
			      uint32_t size, uint32_t iova)
{
	uint8_t pkt[VPU_HFI_MAX_PKT_SIZE];
	uint32_t n = vpu_hfi_build_session_fill_buffer(pkt, sizeof(pkt),
		VPU_DEC_SESSION_ID, stream_id, size, 0, tag, iova);

	if (n == 0 || vpu_core_hfi_send(pkt, n) != 0)
		return -1;
	return 0;
}

/* Return 1 when a display frame was copied to output, 0 when the message
 * was handled, -1 on a fatal HFI error. */
static int video_handle_message(uint8_t *pkt, uint32_t bytes,
				uint8_t *output, uint32_t output_capacity,
				struct vpu_video_status *st)
{
	struct vpu_hfi_pkt_hdr *h = (void *)pkt;

	if (h->pkt_type == VPU_HFI_MSG_EVENT_NOTIFY) {
		if (dec_event(pkt, bytes) != 0)
			return -1;
		return 0;
	}
	if (h->pkt_type == VPU_HFI_MSG_SESSION_EMPTY_BUFFER) {
		struct vpu_hfi_msg_session_empty_buffer_done_pkt *e = (void *)pkt;

		if (bytes < sizeof(*e) || e->shdr.error_type != 0) {
			log_error("vpu_video: input done error=%x\n",
				  bytes >= sizeof(*e) ? e->shdr.error_type : 0U);
			return -1;
		}
		if (e->input_tag == 2U) {
			vpu_video.input_busy_mask &= ~1U;
			vpu_video.last_input_consumed = e->filled_len;
		} else if (e->input_tag == 3U) {
			vpu_video.input_busy_mask &= ~2U;
			vpu_video.last_input_consumed = e->filled_len;
		}
		return 0;
	}
	if (h->pkt_type == VPU_HFI_MSG_SESSION_FILL_BUFFER) {
		struct vpu_hfi_msg_session_fbd_uncompressed_plane0_pkt *fb =
			(void *)pkt;

		if (bytes < sizeof(*fb)) {
			log_error("vpu_video: short FBD (%u)\n", bytes);
			return -1;
		}
		if (fb->error_type != 0) {
			log_error("vpu_video: FBD error=%x stream=%u\n",
				  fb->error_type, fb->stream_id);
			return -1;
		}
		if (fb->stream_id == 0U) {
			if (fb->output_tag >= vpu_video.l.dpb_count)
				return -1;
			return video_requeue_fill(0U, fb->output_tag,
				vpu_video.l.dpb_size,
				VPU_DEC_IOVA_BASE + vpu_video.l.off_dpb +
				fb->output_tag * vpu_video.l.dpb_size);
		}
		if (fb->stream_id != 1U ||
		    fb->output_tag >= vpu_video.l.out2_count)
			return -1;
		if (fb->filled_len == 0U) {
			if (fb->flags & VPU_HFI_BUFFERFLAG_EOS) {
				vpu_video.eos_done = 1;
				return 0;
			}
			return video_requeue_fill(1U, fb->output_tag,
				vpu_video.l.out2_size,
				VPU_DEC_IOVA_BASE + vpu_video.l.off_out2 +
				fb->output_tag * vpu_video.l.out2_size);
		}
		if (fb->offset > vpu_video.l.out2_size ||
		    fb->filled_len > vpu_video.l.out2_size - fb->offset ||
		    fb->filled_len > output_capacity)
			return -1;
		if (arena_read(vpu_video.l.off_out2 +
			       fb->output_tag * vpu_video.l.out2_size +
			       fb->offset, output, fb->filled_len) != 0)
			return -1;
		st->width = vpu_video.width;
		st->height = vpu_video.height;
		st->stride = vpu_video.l.stride;
		st->output_bytes = fb->filled_len;
		st->input_consumed = vpu_video.last_input_consumed;
		st->picture_type = fb->picture_type;
		st->flags = fb->flags;
		if (video_requeue_fill(1U, fb->output_tag,
				       vpu_video.l.out2_size,
				       VPU_DEC_IOVA_BASE + vpu_video.l.off_out2 +
				       fb->output_tag * vpu_video.l.out2_size) != 0)
			return -1;
		return 1;
	}
	if (h->pkt_type == VPU_HFI_MSG_SESSION_FLUSH) {
		log_info("vpu_video: flush done\n");
		return 0;
	}
	if (h->pkt_type == VPU_HFI_MSG_SESSION_PROPERTY_INFO)
		return 0;
	log_warn("vpu_video: unexpected HFI msg %x (%u)\n",
		 h->pkt_type, h->size);
	return 0;
}

/* Read everything currently queued. Return 1 on a frame, 0 on empty-input
 * or handled messages, -1 on failure. */
static int video_read_pass(uint8_t *pkt, uint32_t pkt_cap,
			   uint8_t *output, uint32_t output_capacity,
			   struct vpu_video_status *st)
{
	for (;;) {
		uint32_t n = 0;
		int r = vpu_core_hfi_read(pkt, pkt_cap, &n);
		int g;

		if (r < 0)
			return -1;
		if (r == 0)
			return 0;
		vpu_core_hfi_ack();
		g = video_handle_message(pkt, n, output, output_capacity, st);
		if (g < 0)
			return -1;
		if (g == 1)
			return 1;
	}
}

/* Wait for the first SESSION_SEQ_CHANGED after the first input.  Similar to
 * dec_wait_seq_change(), but non-event messages go through the streaming
 * handler so an INPUT_DONE cannot get lost. */
static int video_wait_seq_change(uint8_t *pkt, uint32_t pkt_cap,
				 uint8_t *output, uint32_t output_capacity,
				 struct vpu_video_status *st)
{
	uint64_t deadline = vpu_now_ns() + VPU_DEC_CTL_TIMEOUT_NS;

	vpu_dec_seq_seen = 0;
	while (!vpu_dec_seq_seen) {
		uint32_t n = 0;
		int r = vpu_core_hfi_read(pkt, pkt_cap, &n);

		if (r < 0)
			return -1;
		if (r > 0) {
			struct vpu_hfi_pkt_hdr *h = (void *)pkt;

			vpu_core_hfi_ack();
			if (h->pkt_type == VPU_HFI_MSG_EVENT_NOTIFY) {
				if (dec_event(pkt, n) != 0)
					return -1;
			} else {
				int g = video_handle_message(pkt, n, output,
							    output_capacity, st);

				if (g < 0)
					return -1;
			}
		}
		if (vpu_now_ns() >= deadline) {
			log_error("vpu_video: timeout waiting sequence change\n");
			return -1;
		}
		OSSelfNanoSleep(200ULL * 1000ULL);
	}
	return 0;
}

/* The post-SEQ_CHANGED reconfiguration, identical to the proven one-shot
 * transaction, but keeping the session alive instead of sending EOS. */
static int video_first_config(uint8_t *pkt, uint32_t pkt_cap,
			      uint8_t *output, uint32_t output_capacity,
			      struct vpu_video_status *st)
{
	struct vpu_h264_layout l;
	uint32_t n;

	if (video_wait_seq_change(pkt, pkt_cap, output, output_capacity,
				  st) != 0)
		return -1;
	if (vpu_dec_seq_fw_min_count >= 1U &&
	    vpu_dec_seq_fw_min_count <= 64U) {
		if (vpu_h264_layout(vpu_video.width, vpu_video.height, &l) != 0)
			return -1;
		l.out2_count = vpu_dec_seq_fw_min_count;
		l.dpb_count = vpu_dec_seq_fw_min_count;
		l.off_out2 = (l.off_dpb + l.dpb_size * l.dpb_count + 4095U) &
			     ~4095U;
		l.total_size = (l.off_out2 + l.out2_size * l.out2_count + 4095U) &
			       ~4095U;
		log_info("vpu_video: relayout count=%u total=%u cap=%u\n",
			 l.dpb_count, l.total_size, arena.capacity);
		if (l.total_size > arena.capacity)
			return -1;
		vpu_video.l = l;
	}
	if (dec_flush_output(VPU_DEC_SESSION_ID, pkt, pkt_cap) != 0)
		return -1;
	if (dec_capture_config(VPU_DEC_SESSION_ID, pkt, &vpu_video.l) != 0)
		return -1;
	if (dec_reset_input_internal(VPU_DEC_SESSION_ID, pkt, &vpu_video.l) != 0)
		return -1;
	if (dec_controls(VPU_DEC_SESSION_ID, pkt, &vpu_video.l) != 0)
		return -1;
	n = vpu_hfi_build_session_cmd(pkt, pkt_cap,
				      VPU_HFI_CMD_SESSION_CONTINUE,
				      VPU_DEC_SESSION_ID);
	if (n == 0 || vpu_core_hfi_send(pkt, n) != 0)
		return -1;
	if (dec_queue_outputs(VPU_DEC_SESSION_ID, pkt, &vpu_video.l) != 0)
		return -1;
	vpu_video.configured = 1;
	{
		uint32_t off2 = (vpu_video.l.total_size + 4095U) & ~4095U;
		if (off2 + vpu_video.l.input_size <= arena.capacity) {
			vpu_video.input2_off = off2;
			log_info("vpu_video: double input slot off=%u/%u size=%u\n",
				 vpu_video.l.off_input, off2, vpu_video.l.input_size);
		} else {
			log_warn("vpu_video: no room for second input slot (%u+%u>%u)\n",
				 off2, vpu_video.l.input_size, arena.capacity);
		}
	}
	log_info("vpu_video: configured %ux%u fw_min_count=%u stride=%u\n",
		 vpu_video.width, vpu_video.height,
		 vpu_video.l.dpb_count, vpu_video.l.stride);
	return 0;
}

int vpu_video_begin(uint32_t width, uint32_t height)
{
	struct vpu_h264_layout l;
	uint8_t pkt[VPU_HFI_MAX_RESP_PKT_SIZE];
	uint32_t n;

	if (vpu_video.used || !vpu_core_is_ready() ||
	    vpu_h264_layout(width, height, &l) != 0)
		return -1;
	if (vpu_core_claim_session())
		return -1;
	memset(&vpu_video, 0, sizeof(vpu_video));
	vpu_video.used = 1;
	vpu_video.width = width;
	vpu_video.height = height;
	vpu_video.l = l;
	if (ensure_arena() != 0)
		goto fail;

	n = vpu_hfi_build_session_init(pkt, sizeof(pkt), VPU_DEC_SESSION_ID,
				       VPU_HFI_SESSION_DEC,
				       VPU_HFI_CODEC_H264);
	if (n == 0 || vpu_core_hfi_send(pkt, n) != 0)
		goto fail;
	if (wait_response(VPU_DEC_SESSION_ID, VPU_HFI_MSG_SYS_SESSION_INIT,
			  pkt, sizeof(pkt), VPU_DEC_CTL_TIMEOUT_NS) != 0)
		goto fail;
	vpu_video.opened = 1;

	if (dec_config(VPU_DEC_SESSION_ID, pkt, &l, 1) != 0 ||
	    dec_controls(VPU_DEC_SESSION_ID, pkt, &l) != 0 ||
	    dec_setup_buffers(VPU_DEC_SESSION_ID, pkt, &l) != 0)
		goto fail;
	if (dec_cmd(VPU_DEC_SESSION_ID, VPU_HFI_CMD_SESSION_LOAD_RESOURCES,
		    VPU_HFI_MSG_SESSION_LOAD_RESOURCES, pkt, sizeof(pkt)) != 0)
		goto fail;
	vpu_video.loaded = 1;
	if (dec_cmd(VPU_DEC_SESSION_ID, VPU_HFI_CMD_SESSION_START,
		    VPU_HFI_MSG_SESSION_START, pkt, sizeof(pkt)) != 0)
		goto fail;
	vpu_video.started = 1;
	return 0;
fail:
	(void)vpu_video_end();
	return -1;
}

int vpu_video_step(const uint8_t *input, uint32_t input_bytes,
		   uint8_t *output, uint32_t output_capacity,
		   struct vpu_video_status *out)
{
	uint8_t pkt[VPU_HFI_MAX_RESP_PKT_SIZE];
	uint32_t n, slot, free_mask;
	int g, have_frame = 0;

	if (out == NULL)
		return -1;
	memset(out, 0, sizeof(*out));
	out->width = vpu_video.width;
	out->height = vpu_video.height;
	if (!vpu_video.used || output == NULL ||
	    output_capacity < vpu_video.l.out2_size)
		return -1;

	g = video_read_pass(pkt, sizeof(pkt), output, output_capacity, out);
	if (g < 0)
		return -1;
	if (g == 1)
		have_frame = 1;
	if (have_frame)
		out->eos_done = vpu_video.eos_done;

	free_mask = vpu_video_free_input_mask();
	if (input_bytes == 0U) {
		uint64_t deadline;

		if (have_frame)
			return 0;
		if (vpu_video.eos_done) {
			out->eos_done = 1;
			return 0;
		}
		if (vpu_video.eos_sent)
			return 0;
		deadline = vpu_now_ns() + VPU_DEC_TIMEOUT_NS;
		while (vpu_video.input_busy_mask != 0U) {
			g = video_read_pass(pkt, sizeof(pkt), output,
					    output_capacity, out);
			if (g < 0)
				return -1;
			if (g == 1) {
				out->eos_done = vpu_video.eos_done;
				return 0;
			}
			if (vpu_now_ns() >= deadline) {
				log_error("vpu_video: timeout waiting input done before EOS\n");
				return -1;
			}
			OSSelfNanoSleep(200ULL * 1000ULL);
		}
		if (dec_queue_eos(VPU_DEC_SESSION_ID, pkt) != 0)
			return -1;
		vpu_video.eos_sent = 1;
		return 0;
	}

	if (input == NULL || input_bytes > vpu_video.l.input_size)
		return -1;

	if (free_mask == 0U) {
		uint64_t deadline;

		/* Both input slots are still in flight.  Return an already
		 * decoded frame first; otherwise wait for one slot. */
		if (have_frame)
			return 0;
		deadline = vpu_now_ns() + VPU_DEC_TIMEOUT_NS;
		while (vpu_video_free_input_mask() == 0U) {
			g = video_read_pass(pkt, sizeof(pkt), output,
					    output_capacity, out);
			if (g < 0)
				return -1;
			if (g == 1) {
				out->eos_done = vpu_video.eos_done;
				return 0;
			}
			if (vpu_now_ns() >= deadline) {
				log_error("vpu_video: timeout waiting input slot\n");
				return -1;
			}
			OSSelfNanoSleep(200ULL * 1000ULL);
		}
		free_mask = vpu_video_free_input_mask();
	}

	slot = (free_mask & 1U) != 0U ? 0U : 1U;
	{
		uint32_t off = slot == 0U ? vpu_video.l.off_input : vpu_video.input2_off;
		if (arena_write(off, input, input_bytes) != 0)
			return -1;
		vpu_mb();
		n = vpu_hfi_build_session_empty_buffer(pkt, sizeof(pkt),
			VPU_DEC_SESSION_ID, vpu_video.l.input_size, input_bytes,
			2U + slot, VPU_DEC_IOVA_BASE + off, 0);
		if (n == 0 || vpu_core_hfi_send(pkt, n) != 0)
			return -1;
		vpu_video.input_busy_mask |= 1U << slot;
		out->accepted = 1;
	}
	if (!vpu_video.configured &&
	    video_first_config(pkt, sizeof(pkt), output, output_capacity,
			       out) != 0)
		return -1;
	out->eos_done = vpu_video.eos_done;
	return 0;
}

int vpu_video_end(void)
{
	uint8_t pkt[VPU_HFI_MAX_RESP_PKT_SIZE];
	uint32_t n;

	if (!vpu_video.used)
		return 0;
	if (vpu_video.started)
		(void)dec_cmd(VPU_DEC_SESSION_ID, VPU_HFI_CMD_SESSION_STOP,
			      VPU_HFI_MSG_SESSION_STOP, pkt, sizeof(pkt));
	if (vpu_video.loaded)
		(void)dec_cmd(VPU_DEC_SESSION_ID,
			      VPU_HFI_CMD_SESSION_RELEASE_RESOURCES,
			      VPU_HFI_MSG_SESSION_RELEASE_RESOURCES, pkt,
			      sizeof(pkt));
	if (vpu_video.opened) {
		n = vpu_hfi_build_session_end(pkt, sizeof(pkt),
					      VPU_DEC_SESSION_ID);
		if (n != 0 && vpu_core_hfi_send(pkt, n) == 0)
			(void)wait_response(VPU_DEC_SESSION_ID,
				VPU_HFI_MSG_SYS_SESSION_END, pkt, sizeof(pkt),
				VPU_DEC_CTL_TIMEOUT_NS);
	}
	memset(&vpu_video, 0, sizeof(vpu_video));
	vpu_core_release_session();
	log_info("vpu_video: closed\n");
	return 0;
}
