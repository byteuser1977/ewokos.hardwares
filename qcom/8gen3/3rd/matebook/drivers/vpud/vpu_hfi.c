/* SPDX-License-Identifier: GPL-2.0-only */
#include "vpu_hfi.h"

#include <string.h>
#include "vpu_os.h"

_Static_assert(sizeof(struct vpu_hfi_queue_header) == 56, "HFI queue hdr size");
_Static_assert(sizeof(struct vpu_hfi_queue_table_header) == 192,
	       "HFI queue table size");
_Static_assert(sizeof(struct vpu_hfi_sys_init_pkt) == 12, "HFI sys init size");
_Static_assert(sizeof(struct vpu_hfi_session_fill_buffer_pkt) == 44,
	       "HFI fill buffer size");
_Static_assert(sizeof(struct vpu_hfi_session_empty_buffer_compressed_pkt) == 60,
	       "HFI empty buffer size");
_Static_assert(sizeof(struct vpu_hfi_msg_session_fbd_uncompressed_plane0_pkt) == 100,
	       "HFI FBD size");
_Static_assert(sizeof(struct vpu_hfi_msg_session_empty_buffer_done_pkt) == 36,
	       "HFI empty-buffer-done size");
_Static_assert(sizeof(struct vpu_hfi_uncompressed_plane_constraints_info) == 40,
	       "HFI plane constraints size");

static void hfi_barrier(void)
{
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
}

uint32_t vpu_hfi_queue_region_bytes(void)
{
	uint32_t n = sizeof(struct vpu_hfi_queue_table_header) +
		(VPU_HFI_QUEUE_SIZE * VPU_HFI_NUMQ);

	return (n + 4095U) & ~4095U;
}

uint32_t vpu_hfi_uc_region_bytes(void)
{
	uint32_t n = VPU_HFI_SFR_SIZE + vpu_hfi_queue_region_bytes();

	return (n + (1U << 20) - 1U) & ~((1U << 20) - 1U);
}

int vpu_hfi_queues_init(struct vpu_hfi_queues *q, void *table, uint32_t bytes,
			uint64_t table_dma)
{
	struct vpu_hfi_queue_table_header *t = table;
	uint32_t i;
	uint32_t hdr_offset;

	if (q == NULL || table == NULL || bytes < vpu_hfi_queue_region_bytes())
		return -1;
	memset(q, 0, sizeof(*q));
	memset(table, 0, bytes);
	q->table = t;
	hdr_offset = sizeof(*t) - sizeof(t->q_hdr);

	t->version = 0;
	t->size = sizeof(*t);
	t->qhdr0_offset = hdr_offset;
	t->qhdr_size = sizeof(t->q_hdr[0]);
	t->num_q = VPU_HFI_NUMQ;
	t->num_active_q = VPU_HFI_NUMQ;

	for (i = 0; i < VPU_HFI_NUMQ; i++) {
		struct vpu_hfi_queue_header *h = &t->q_hdr[i];
		uint32_t off = sizeof(*t) + i * VPU_HFI_QUEUE_SIZE;
		uint64_t dma = table_dma + off;
		struct vpu_hfi_queue *qu = i == VPU_HFI_CMDQ_ID ? &q->cmd :
			i == VPU_HFI_MSGQ_ID ? &q->msg : &q->dbg;

		qu->hdr = h;
		qu->data = (uint8_t *)table + off;
		h->status = 1;
		h->start_addr = (uint32_t)dma;
		h->queue_type = (uint16_t)i;
		h->header_type = VPU_HFI_QHDR_DEFAULT;
		h->q_size = VPU_HFI_QUEUE_SIZE / 4;
		h->pkt_size = 0;
		h->rx_wm = 1;
		h->tx_wm = 1;
		h->rx_req = i == VPU_HFI_DBGQ_ID ? 0U : 1U;
		h->tx_req = 0;
		h->read_idx = 0;
		h->write_idx = 0;
	}
	hfi_barrier();
	return 0;
}

int vpu_hfi_write(struct vpu_hfi_queues *q, const void *pkt, uint32_t bytes)
{
	struct vpu_hfi_queue_header *h;
	uint32_t write_off, read_off, empty, end, residue;
	uint8_t *dst;

	if (q == NULL || pkt == NULL || bytes == 0 || bytes > VPU_HFI_MAX_PKT_SIZE)
		return -1;
	h = (struct vpu_hfi_queue_header *)q->cmd.hdr;
	write_off = h->write_idx * 4U;
	read_off = h->read_idx * 4U;
	if (write_off < read_off)
		empty = read_off - write_off;
	else
		empty = VPU_HFI_QUEUE_SIZE - (write_off - read_off);
	if (empty < bytes)
		return -1;

	h->tx_req = 0;
	dst = q->cmd.data + write_off;
	end = write_off + bytes;
	if (end < VPU_HFI_QUEUE_SIZE) {
		memcpy(dst, pkt, bytes);
	} else {
		residue = end - VPU_HFI_QUEUE_SIZE;
		memcpy(dst, pkt, bytes - residue);
		memcpy(q->cmd.data, (const uint8_t *)pkt + bytes - residue,
		       residue);
		end = residue;
	}
	hfi_barrier();
	h->write_idx = end / 4U;
	hfi_barrier();
	return 0;
}

int vpu_hfi_read(struct vpu_hfi_queues *q, void *buf, uint32_t cap,
		 uint32_t *out_bytes)
{
	struct vpu_hfi_queue_header *h;
	uint32_t write_off, read_off, size, end, residue;
	uint8_t *src;

	if (out_bytes)
		*out_bytes = 0;
	if (q == NULL || buf == NULL)
		return -1;
	h = (struct vpu_hfi_queue_header *)q->msg.hdr;
	write_off = h->write_idx * 4U;
	read_off = h->read_idx * 4U;
	if (read_off == write_off) {
		h->rx_req = 1;
		hfi_barrier();
		return 0;
	}
	if (read_off > VPU_HFI_QUEUE_SIZE - 4U) {
		log_error("vpu: HFI read_idx out of range (%u, write=%u)\n",
			  read_off, write_off);
		return -1;
	}
	src = q->msg.data + read_off;
	size = *(const uint32_t *)src;
	if (size < 8U || size > VPU_HFI_MAX_RESP_PKT_SIZE || size > cap) {
		log_error("vpu: HFI bad packet size %u (read=%u write=%u cap=%u)\n",
			  size, read_off, write_off, cap);
		return -1;
	}
	end = read_off + size;
	if (end <= VPU_HFI_QUEUE_SIZE) {
		memcpy(buf, src, size);
	} else {
		residue = end - VPU_HFI_QUEUE_SIZE;
		memcpy(buf, src, size - residue);
		memcpy((uint8_t *)buf + size - residue, q->msg.data, residue);
		end = residue;
	}
	h->rx_req = 1;
	h->read_idx = end / 4U;
	hfi_barrier();
	if (out_bytes)
		*out_bytes = size;
	return 1;
}

uint32_t vpu_hfi_build_sys_init(uint8_t *buf, uint32_t cap)
{
	struct vpu_hfi_sys_init_pkt p;

	if (buf == NULL || cap < sizeof(p))
		return 0;
	p.hdr.size = sizeof(p);
	p.hdr.pkt_type = VPU_HFI_CMD_SYS_INIT;
	p.arch_type = VPU_HFI_ARCH_OX;
	memcpy(buf, &p, sizeof(p));
	return sizeof(p);
}

uint32_t vpu_hfi_build_sys_get_property(uint8_t *buf, uint32_t cap,
					uint32_t property)
{
	struct vpu_hfi_sys_get_property_pkt p;

	if (buf == NULL || cap < sizeof(p))
		return 0;
	p.hdr.size = sizeof(p);
	p.hdr.pkt_type = VPU_HFI_CMD_SYS_GET_PROPERTY;
	p.num_properties = 1;
	p.data = property;
	memcpy(buf, &p, sizeof(p));
	return sizeof(p);
}

uint32_t vpu_hfi_build_sys_set_enable(uint8_t *buf, uint32_t cap,
				      uint32_t property, uint32_t enable)
{
	struct vpu_hfi_sys_set_property_pkt *p = (void *)buf;

	if (buf == NULL || cap < sizeof(p->hdr) + 12U)
		return 0;
	p->hdr.size = sizeof(p->hdr) + 12U;
	p->hdr.pkt_type = VPU_HFI_CMD_SYS_SET_PROPERTY;
	p->num_properties = 1;
	p->data[0] = property;
	p->data[1] = enable;
	return p->hdr.size;
}

uint32_t vpu_hfi_build_session_init(uint8_t *buf, uint32_t cap,
				    uint32_t session_id, uint32_t domain,
				    uint32_t codec)
{
	struct vpu_hfi_session_open_pkt p;

	if (buf == NULL || cap < sizeof(p))
		return 0;
	p.hdr.size = sizeof(p);
	p.hdr.pkt_type = VPU_HFI_CMD_SYS_SESSION_INIT;
	p.session_id = session_id;
	p.session_domain = domain;
	p.session_codec = codec;
	memcpy(buf, &p, sizeof(p));
	return sizeof(p);
}

uint32_t vpu_hfi_build_session_end(uint8_t *buf, uint32_t cap,
				   uint32_t session_id)
{
	struct vpu_hfi_session_pkt p;

	if (buf == NULL || cap < sizeof(p))
		return 0;
	p.hdr.size = sizeof(p);
	p.hdr.pkt_type = VPU_HFI_CMD_SYS_SESSION_END;
	p.session_id = session_id;
	memcpy(buf, &p, sizeof(p));
	return sizeof(p);
}

uint32_t vpu_hfi_build_session_cmd(uint8_t *buf, uint32_t cap,
				   uint32_t pkt_type, uint32_t session_id)
{
	struct vpu_hfi_session_pkt p;

	if (buf == NULL || cap < sizeof(p))
		return 0;
	p.hdr.size = sizeof(p);
	p.hdr.pkt_type = pkt_type;
	p.session_id = session_id;
	memcpy(buf, &p, sizeof(p));
	return sizeof(p);
}

uint32_t vpu_hfi_build_session_set_property(uint8_t *buf, uint32_t cap,
					     uint32_t session_id,
					     uint32_t property,
					     const void *payload,
					     uint32_t payload_bytes)
{
	struct vpu_hfi_session_set_property_pkt *p = (void *)buf;
	uint32_t total = 20U + payload_bytes;

	if (buf == NULL || payload == NULL || total > cap ||
	    total > VPU_HFI_MAX_PKT_SIZE || (payload_bytes & 3U))
		return 0;
	p->shdr.hdr.size = total;
	p->shdr.hdr.pkt_type = VPU_HFI_CMD_SESSION_SET_PROPERTY;
	p->shdr.session_id = session_id;
	p->num_properties = 1;
	p->data[0] = property;
	memcpy((uint8_t *)&p->data[1], payload, payload_bytes);
	return total;
}

uint32_t vpu_hfi_build_session_get_property(uint8_t *buf, uint32_t cap,
					     uint32_t session_id,
					     uint32_t property)
{
	struct vpu_hfi_session_get_property_pkt p;

	if (buf == NULL || cap < sizeof(p))
		return 0;
	p.shdr.hdr.size = sizeof(p);
	p.shdr.hdr.pkt_type = VPU_HFI_CMD_SESSION_GET_PROPERTY;
	p.shdr.session_id = session_id;
	p.num_properties = 1;
	p.data = property;
	memcpy(buf, &p, sizeof(p));
	return sizeof(p);
}

uint32_t vpu_hfi_build_session_set_buffers(uint8_t *buf, uint32_t cap,
					   uint32_t session_id,
					   uint32_t buffer_type,
					   uint32_t buffer_size,
					   uint32_t min_buffer_size,
					   uint32_t addr)
{
	struct vpu_hfi_session_set_buffers_pkt *p = (void *)buf;
	uint32_t total = sizeof(*p) + sizeof(uint32_t);

	if (buf == NULL || cap < total)
		return 0;
	p->shdr.hdr.size = total;
	p->shdr.hdr.pkt_type = VPU_HFI_CMD_SESSION_SET_BUFFERS;
	p->shdr.session_id = session_id;
	p->buffer_type = buffer_type;
	p->buffer_size = buffer_size;
	p->extradata_size = 0;
	p->min_buffer_size = min_buffer_size;
	p->num_buffers = 1;
	p->buffer_info[0] = addr;
	return total;
}

uint32_t vpu_hfi_build_session_fill_buffer(uint8_t *buf, uint32_t cap,
					   uint32_t session_id,
					   uint32_t stream_id,
					   uint32_t alloc_len,
					   uint32_t filled_len,
					   uint32_t output_tag,
					   uint32_t packet_buffer)
{
	struct vpu_hfi_session_fill_buffer_pkt p;

	if (buf == NULL || cap < sizeof(p))
		return 0;
	p.shdr.hdr.size = sizeof(p);
	p.shdr.hdr.pkt_type = VPU_HFI_CMD_SESSION_FILL_BUFFER;
	p.shdr.session_id = session_id;
	p.stream_id = stream_id;
	p.offset = 0;
	p.alloc_len = alloc_len;
	p.filled_len = filled_len;
	p.output_tag = output_tag;
	p.packet_buffer = packet_buffer;
	p.extradata_buffer = 0;
	p.data = 0;
	memcpy(buf, &p, sizeof(p));
	return sizeof(p);
}

uint32_t vpu_hfi_build_session_empty_buffer(uint8_t *buf, uint32_t cap,
					    uint32_t session_id,
					    uint32_t alloc_len,
					    uint32_t filled_len,
					    uint32_t input_tag,
					    uint32_t packet_buffer,
					    uint64_t timestamp)
{
	struct vpu_hfi_session_empty_buffer_compressed_pkt p;

	if (buf == NULL || cap < sizeof(p))
		return 0;
	p.shdr.hdr.size = sizeof(p);
	p.shdr.hdr.pkt_type = VPU_HFI_CMD_SESSION_EMPTY_BUFFER;
	p.shdr.session_id = session_id;
	p.time_stamp_hi = (uint32_t)(timestamp >> 32);
	p.time_stamp_lo = (uint32_t)timestamp;
	p.flags = 0;
	p.mark_target = 0;
	p.mark_data = 0;
	p.offset = 0;
	p.alloc_len = alloc_len;
	p.filled_len = filled_len;
	p.input_tag = input_tag;
	p.packet_buffer = packet_buffer;
	p.extradata_buffer = 0;
	p.data = 0;
	memcpy(buf, &p, sizeof(p));
	return sizeof(p);
}
