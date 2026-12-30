/* SPDX-License-Identifier: GPL-2.0-only */
/* Minimal HFI Gen1 host/firmware queue protocol (SC8280XP Iris). */
#ifndef GAOKUN_VPU_HFI_H
#define GAOKUN_VPU_HFI_H

#include <stdint.h>

#define VPU_HFI_CMD_SYS_INIT             0x10001U
#define VPU_HFI_CMD_SYS_SET_PROPERTY     0x10005U
#define VPU_HFI_CMD_SYS_GET_PROPERTY     0x10006U
#define VPU_HFI_CMD_SYS_SESSION_INIT     0x10007U
#define VPU_HFI_CMD_SYS_SESSION_END      0x10008U

#define VPU_HFI_MSG_SYS_INIT             0x20001U
#define VPU_HFI_MSG_SYS_SESSION_INIT     0x20006U
#define VPU_HFI_MSG_SYS_SESSION_END      0x20007U
#define VPU_HFI_MSG_SYS_PROPERTY_INFO    0x2000aU
#define VPU_HFI_MSG_EVENT_NOTIFY         0x21001U

#define VPU_HFI_CMD_SESSION_SET_PROPERTY       0x11001U
#define VPU_HFI_CMD_SESSION_SET_BUFFERS        0x11002U
#define VPU_HFI_CMD_SESSION_LOAD_RESOURCES     0x211001U
#define VPU_HFI_CMD_SESSION_START              0x211002U
#define VPU_HFI_CMD_SESSION_STOP               0x211003U
#define VPU_HFI_CMD_SESSION_EMPTY_BUFFER       0x211004U
#define VPU_HFI_CMD_SESSION_FILL_BUFFER        0x211005U
#define VPU_HFI_CMD_SESSION_FLUSH              0x211008U
#define VPU_HFI_CMD_SESSION_GET_PROPERTY       0x211009U
#define VPU_HFI_CMD_SESSION_RELEASE_BUFFERS    0x21100bU
#define VPU_HFI_CMD_SESSION_RELEASE_RESOURCES  0x21100cU
#define VPU_HFI_CMD_SESSION_CONTINUE           0x21100dU

#define VPU_HFI_MSG_SESSION_LOAD_RESOURCES     0x221001U
#define VPU_HFI_MSG_SESSION_START              0x221002U
#define VPU_HFI_MSG_SESSION_STOP               0x221003U
#define VPU_HFI_MSG_SESSION_FLUSH              0x221006U
#define VPU_HFI_MSG_SESSION_EMPTY_BUFFER       0x221007U
#define VPU_HFI_MSG_SESSION_FILL_BUFFER        0x221008U
#define VPU_HFI_MSG_SESSION_PROPERTY_INFO      0x221009U
#define VPU_HFI_MSG_SESSION_RELEASE_RESOURCES  0x22100aU
#define VPU_HFI_MSG_SESSION_RELEASE_BUFFERS    0x22100cU

#define VPU_HFI_EVENT_SYS_ERROR                1U
#define VPU_HFI_EVENT_SESSION_ERROR            2U
#define VPU_HFI_EVENT_SEQ_CHANGED_SUFFICIENT   0x1000001U
#define VPU_HFI_EVENT_SEQ_CHANGED_INSUFFICIENT 0x1000002U
#define VPU_HFI_EVENT_SESSION_SEQ_CHANGED      0x1000003U
#define VPU_HFI_BUFFERFLAG_EOS                 0x1U

#define VPU_HFI_ARCH_OX                  1U
#define VPU_HFI_SESSION_DEC              2U
#define VPU_HFI_SESSION_ENC              1U
#define VPU_HFI_CODEC_H264               0x2U
#define VPU_HFI_CODEC_HEVC               0x2000U
#define VPU_HFI_CODEC_VP9                0x4000U

#define VPU_HFI_PROP_SYS_IMAGE_VERSION          6U
#define VPU_HFI_PROP_SYS_CODEC_POWER_PLANE_CTRL 5U

#define VPU_HFI_PROP_FRAME_SIZE                         0x1001U
#define VPU_HFI_PROP_UNCOMPRESSED_FORMAT_SELECT         0x1003U
#define VPU_HFI_PROP_PROFILE_LEVEL_CURRENT              0x1005U
#define VPU_HFI_PROP_WORK_MODE                          0x1015U
#define VPU_HFI_PROP_WORK_ROUTE                         0x1017U
#define VPU_HFI_PROP_VIDEOCORES_USAGE                   0x2002U
#define VPU_HFI_PROP_BUFFER_COUNT_ACTUAL                0x201001U
#define VPU_HFI_PROP_UNCOMPRESSED_PLANE_CONSTRAINTS     0x201002U
#define VPU_HFI_PROP_BUFFER_ALLOC_MODE                  0x201008U
#define VPU_HFI_PROP_BUFFER_SIZE_ACTUAL                 0x20100cU
#define VPU_HFI_PROP_BUFFER_REQUIREMENTS                0x202001U
#define VPU_HFI_PROP_VDEC_MULTI_STREAM                  0x1003001U
#define VPU_HFI_PROP_VDEC_DPB_COUNTS                    0x120300eU
#define VPU_HFI_PROP_VDEC_ENTROPY                       0x1204004U
#define VPU_HFI_PROP_VDEC_PIXEL_BITDEPTH                0x1003007U
#define VPU_HFI_PROP_VDEC_PIC_STRUCT                    0x1003009U
#define VPU_HFI_PROP_VDEC_COLOUR_SPACE                  0x100300aU
#define VPU_HFI_INDEX_EXTRADATA_INPUT_CROP              0x0700000eU

#define VPU_HFI_BUFFER_INPUT                1U
#define VPU_HFI_BUFFER_OUTPUT               2U
#define VPU_HFI_BUFFER_OUTPUT2              3U
#define VPU_HFI_BUFFER_INTERNAL_PERSIST     4U
#define VPU_HFI_BUFFER_INTERNAL_PERSIST_1   5U
#define VPU_HFI_BUFFER_INTERNAL_SCRATCH     6U
#define VPU_HFI_BUFFER_INTERNAL_SCRATCH_1   7U
#define VPU_HFI_BUFFER_INTERNAL_SCRATCH_2   8U
#define VPU_HFI_COLOR_FORMAT_NV12           0x02U
#define VPU_HFI_COLOR_FORMAT_NV12_UBWC      0x8002U
#define VPU_HFI_CORE_ID_1                   1U
#define VPU_HFI_STAGE_1                     1U
#define VPU_HFI_STAGE_2                     2U

enum vpu_hfi_queue_id {
	VPU_HFI_CMDQ_ID = 0,
	VPU_HFI_MSGQ_ID = 1,
	VPU_HFI_DBGQ_ID = 2,
	VPU_HFI_NUMQ = 3,
};

#define VPU_HFI_MAX_PKT_SIZE        1024U
#define VPU_HFI_MAX_RESP_PKT_SIZE   (1024U * 12U) /* Venus IFACEQ_VAR_HUGE_PKT_SIZE */
#define VPU_HFI_MAX_BUF_COUNT       50U
#define VPU_HFI_MAX_SESSIONS        16U
#define VPU_HFI_QUEUE_SIZE \
	(VPU_HFI_MAX_PKT_SIZE * VPU_HFI_MAX_BUF_COUNT * VPU_HFI_MAX_SESSIONS)
#define VPU_HFI_SFR_SIZE            4096U
#define VPU_HFI_QHDR_DEFAULT        0x0101U

struct vpu_hfi_pkt_hdr {
	uint32_t size;
	uint32_t pkt_type;
};

struct vpu_hfi_queue_header {
	uint32_t status;
	uint32_t start_addr;
	uint16_t queue_type;
	uint16_t header_type;
	uint32_t q_size;
	uint32_t pkt_size;
	uint32_t pkt_drop_cnt;
	uint32_t rx_wm;
	uint32_t tx_wm;
	uint32_t rx_req;
	uint32_t tx_req;
	uint32_t rx_irq_status;
	uint32_t tx_irq_status;
	uint32_t read_idx;
	uint32_t write_idx;
};

struct vpu_hfi_queue_table_header {
	uint32_t version;
	uint32_t size;
	uint32_t qhdr0_offset;
	uint32_t qhdr_size;
	uint32_t num_q;
	uint32_t num_active_q;
	struct vpu_hfi_queue_header q_hdr[VPU_HFI_NUMQ];
};

struct vpu_hfi_queue {
	volatile struct vpu_hfi_queue_header *hdr;
	uint8_t *data;
};

struct vpu_hfi_queues {
	struct vpu_hfi_queue_table_header *table;
	struct vpu_hfi_queue cmd;
	struct vpu_hfi_queue msg;
	struct vpu_hfi_queue dbg;
};

struct vpu_hfi_sys_init_pkt {
	struct vpu_hfi_pkt_hdr hdr;
	uint32_t arch_type;
};

struct vpu_hfi_sys_get_property_pkt {
	struct vpu_hfi_pkt_hdr hdr;
	uint32_t num_properties;
	uint32_t data;
};

struct vpu_hfi_sys_set_property_pkt {
	struct vpu_hfi_pkt_hdr hdr;
	uint32_t num_properties;
	uint32_t data[];
};

struct vpu_hfi_session_open_pkt {
	struct vpu_hfi_pkt_hdr hdr;
	uint32_t session_id;
	uint32_t session_domain;
	uint32_t session_codec;
};

struct vpu_hfi_session_pkt {
	struct vpu_hfi_pkt_hdr hdr;
	uint32_t session_id;
};

struct vpu_hfi_framesize {
	uint32_t buffer_type;
	uint32_t width;
	uint32_t height;
};

struct vpu_hfi_uncompressed_format_select {
	uint32_t buffer_type;
	uint32_t format;
};

struct vpu_hfi_uncompressed_plane_constraints {
	uint32_t stride_multiples;
	uint32_t max_stride;
	uint32_t min_plane_buffer_height_multiple;
	uint32_t buffer_alignment;
};

struct vpu_hfi_uncompressed_plane_constraints_info {
	uint32_t buffer_type;
	uint32_t num_planes;
	struct vpu_hfi_uncompressed_plane_constraints plane_format[2];
};

struct vpu_hfi_buffer_count_actual {
	uint32_t type;
	uint32_t count_actual;
	uint32_t count_min_host;
};

struct vpu_hfi_buffer_size_actual {
	uint32_t type;
	uint32_t size;
};

struct vpu_hfi_multi_stream {
	uint32_t buffer_type;
	uint32_t enable;
	uint32_t width;
	uint32_t height;
};

struct vpu_hfi_buffer_requirements {
	uint32_t type;
	uint32_t size;
	uint32_t region_size;
	uint32_t hold_count;
	uint32_t count_min;
	uint32_t count_actual;
	uint32_t contiguous;
	uint32_t alignment;
};

struct vpu_hfi_dpb_counts {
	uint32_t max_dpb_count;
	uint32_t max_ref_frames;
	uint32_t max_dec_buffering;
	uint32_t max_reorder_frames;
	uint32_t fw_min_count;
};

struct vpu_hfi_profile_level {
	uint32_t profile;
	uint32_t level;
};

struct vpu_hfi_videocores_usage_type {
	uint32_t video_core_enable_mask;
};

struct vpu_hfi_session_set_property_pkt {
	struct vpu_hfi_session_pkt shdr;
	uint32_t num_properties;
	uint32_t data[];
};

struct vpu_hfi_session_get_property_pkt {
	struct vpu_hfi_session_pkt shdr;
	uint32_t num_properties;
	uint32_t data;
};

struct vpu_hfi_session_set_buffers_pkt {
	struct vpu_hfi_session_pkt shdr;
	uint32_t buffer_type;
	uint32_t buffer_size;
	uint32_t extradata_size;
	uint32_t min_buffer_size;
	uint32_t num_buffers;
	uint32_t buffer_info[];
};

struct vpu_hfi_session_fill_buffer_pkt {
	struct vpu_hfi_session_pkt shdr;
	uint32_t stream_id;
	uint32_t offset;
	uint32_t alloc_len;
	uint32_t filled_len;
	uint32_t output_tag;
	uint32_t packet_buffer;
	uint32_t extradata_buffer;
	uint32_t data;
};

struct vpu_hfi_session_empty_buffer_compressed_pkt {
	struct vpu_hfi_session_pkt shdr;
	uint32_t time_stamp_hi;
	uint32_t time_stamp_lo;
	uint32_t flags;
	uint32_t mark_target;
	uint32_t mark_data;
	uint32_t offset;
	uint32_t alloc_len;
	uint32_t filled_len;
	uint32_t input_tag;
	uint32_t packet_buffer;
	uint32_t extradata_buffer;
	uint32_t data;
};

struct vpu_hfi_msg_session_hdr_pkt {
	struct vpu_hfi_session_pkt shdr;
	uint32_t error_type;
};

struct vpu_hfi_msg_session_init_done_pkt {
	struct vpu_hfi_msg_session_hdr_pkt shdr;
	uint32_t num_properties;
	uint32_t data[];
};

struct vpu_hfi_msg_event_notify_pkt {
	struct vpu_hfi_session_pkt shdr;
	uint32_t event_id;
	uint32_t event_data1;
	uint32_t event_data2;
	uint32_t ext_event_data[];
};

struct vpu_hfi_msg_session_empty_buffer_done_pkt {
	struct vpu_hfi_msg_session_hdr_pkt shdr;
	uint32_t offset;
	uint32_t filled_len;
	uint32_t input_tag;
	uint32_t packet_buffer;
	uint32_t extradata_buffer;
	uint32_t data[];
};

struct vpu_hfi_msg_session_fbd_uncompressed_plane0_pkt {
	struct vpu_hfi_session_pkt shdr;
	uint32_t stream_id;
	uint32_t view_id;
	uint32_t error_type;
	uint32_t time_stamp_hi;
	uint32_t time_stamp_lo;
	uint32_t flags;
	uint32_t mark_target;
	uint32_t mark_data;
	uint32_t stats;
	uint32_t alloc_len;
	uint32_t filled_len;
	uint32_t offset;
	uint32_t frame_width;
	uint32_t frame_height;
	uint32_t start_x_coord;
	uint32_t start_y_coord;
	uint32_t input_tag;
	uint32_t input_tag2;
	uint32_t output_tag;
	uint32_t picture_type;
	uint32_t packet_buffer;
	uint32_t extradata_buffer;
	uint32_t data[];
};

struct vpu_hfi_msg_session_property_info_pkt {
	struct vpu_hfi_session_pkt shdr;
	uint32_t num_properties;
	uint32_t property;
	uint8_t data[];
};

struct vpu_hfi_msg_sys_init_done_pkt {
	struct vpu_hfi_pkt_hdr hdr;
	uint32_t error_type;
	uint32_t num_properties;
	uint32_t data[];
};

struct vpu_hfi_msg_sys_property_info_pkt {
	struct vpu_hfi_pkt_hdr hdr;
	uint32_t num_properties;
	uint32_t property;
	uint8_t data[];
};

uint32_t vpu_hfi_queue_region_bytes(void);
uint32_t vpu_hfi_uc_region_bytes(void);

/* Populate the 456-byte queue table and the three queue headers in place. */
int vpu_hfi_queues_init(struct vpu_hfi_queues *q, void *table, uint32_t bytes,
			uint64_t table_dma);
int vpu_hfi_write(struct vpu_hfi_queues *q, const void *pkt, uint32_t bytes);
/* Returns 1 and the packet size on success, 0 if the queue is empty, -1 on error. */
int vpu_hfi_read(struct vpu_hfi_queues *q, void *buf, uint32_t cap,
		 uint32_t *out_bytes);

uint32_t vpu_hfi_build_sys_init(uint8_t *buf, uint32_t cap);
uint32_t vpu_hfi_build_sys_get_property(uint8_t *buf, uint32_t cap,
					uint32_t property);
uint32_t vpu_hfi_build_sys_set_enable(uint8_t *buf, uint32_t cap,
				      uint32_t property, uint32_t enable);
uint32_t vpu_hfi_build_session_init(uint8_t *buf, uint32_t cap,
				    uint32_t session_id, uint32_t domain,
				    uint32_t codec);
uint32_t vpu_hfi_build_session_end(uint8_t *buf, uint32_t cap,
				   uint32_t session_id);
uint32_t vpu_hfi_build_session_cmd(uint8_t *buf, uint32_t cap,
				   uint32_t pkt_type, uint32_t session_id);
uint32_t vpu_hfi_build_session_set_property(uint8_t *buf, uint32_t cap,
					     uint32_t session_id,
					     uint32_t property,
					     const void *payload,
					     uint32_t payload_bytes);
uint32_t vpu_hfi_build_session_get_property(uint8_t *buf, uint32_t cap,
					     uint32_t session_id,
					     uint32_t property);
uint32_t vpu_hfi_build_session_set_buffers(uint8_t *buf, uint32_t cap,
					   uint32_t session_id,
					   uint32_t buffer_type,
					   uint32_t buffer_size,
					   uint32_t min_buffer_size,
					   uint32_t addr);
uint32_t vpu_hfi_build_session_fill_buffer(uint8_t *buf, uint32_t cap,
					   uint32_t session_id,
					   uint32_t stream_id,
					   uint32_t alloc_len,
					   uint32_t filled_len,
					   uint32_t output_tag,
					   uint32_t packet_buffer);
uint32_t vpu_hfi_build_session_empty_buffer(uint8_t *buf, uint32_t cap,
					    uint32_t session_id,
					    uint32_t alloc_len,
					    uint32_t filled_len,
					    uint32_t input_tag,
					    uint32_t packet_buffer,
					    uint64_t timestamp);

#endif /* GAOKUN_VPU_HFI_H */
