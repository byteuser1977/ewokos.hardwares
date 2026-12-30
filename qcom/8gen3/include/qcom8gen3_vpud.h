/* Client contract for the gaokun3 Iris VPU daemon (/dev/vpu0).
 *
 * Streaming decoder protocol for an xwin app (VideoView) and any other
 * client:
 *
 *   fd = open("/dev/vpu0")
 *   shm_id = vfs_shm(fd, &size)      -> one segment, see layout below
 *   base = shmat(shm_id, 0, 0)
 *   vfs_fcntl(fd, VPUD_FCNTL_BEGIN, in=(width,height))
 *   for each access unit:
 *       hdr->in_bytes = au size; copy AU to input area
 *       vfs_fcntl(fd, VPUD_FCNTL_STEP)
 *       if hdr->accepted: this AU was queued -> advance
 *       if hdr->output_bytes: NV12 frame in the output area
 *       if hdr->eos_done: done
 *   vfs_fcntl(fd, VPUD_FCNTL_END)
 *   close(fd)
 *
 * The shm layout: 4 KiB vpud_shm_hdr, then VPUD_SHM_INPUT_CAP bytes of
 * Annex-B access unit input, then VPUD_SHM_OUTPUT_CAP bytes of NV12 output
 * (stride = hdr->stride, hdr->width x hdr->height visible).
 */
#ifndef QCOM8GEN3_VPUD_CLIENT_H
#define QCOM8GEN3_VPUD_CLIENT_H

#include <stdint.h>

#define VPUD_DEV "/dev/vpu0"

/* vdevice fcntl commands */
#define VPUD_FCNTL_INFO  10  /* none in; out: input_off, input_cap, output_off, output_cap, max_w, max_h */
#define VPUD_FCNTL_BEGIN 11  /* in: width, height; out: none */
#define VPUD_FCNTL_STEP  12  /* none in; result in the shared header */
#define VPUD_FCNTL_END   13  /* none */

#define VPUD_SHM_MAGIC     0x56504455u  /* 'VPDU' */
#define VPUD_SHM_HDR_BYTES 4096u
#define VPUD_SHM_INPUT_OFF VPUD_SHM_HDR_BYTES
#define VPUD_SHM_INPUT_CAP (4u * 1024u * 1024u)
#define VPUD_SHM_OUTPUT_OFF (VPUD_SHM_INPUT_OFF + VPUD_SHM_INPUT_CAP)
#define VPUD_SHM_OUTPUT_CAP (6u * 1024u * 1024u)
#define VPUD_SHM_TOTAL_BYTES (VPUD_SHM_OUTPUT_OFF + VPUD_SHM_OUTPUT_CAP)

struct vpud_shm_hdr {
    uint32_t magic;
    uint32_t in_bytes;        /* client -> driver: access unit bytes in the input area */
    uint32_t out_bytes;       /* driver -> client: NV12 bytes produced by STEP */
    uint32_t width, height, stride;
    uint32_t input_consumed;
    uint32_t picture_type, flags;
    uint32_t accepted;        /* STEP queued the supplied AU */
    uint32_t eos_done;        /* the EOS drain is complete */
    uint32_t reserved[8];
};

#endif /* QCOM8GEN3_VPUD_CLIENT_H */
