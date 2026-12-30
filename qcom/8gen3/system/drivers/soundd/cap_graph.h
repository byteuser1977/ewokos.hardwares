/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GAOKUN_AUDIO_CAP_GRAPH_H
#define GAOKUN_AUDIO_CAP_GRAPH_H
#include "lpass.h"
#define GK_AUDIO_CAP_GRAPH_PACKET_BYTES 1024U
#define GK_AUDIO_CAP_SHMEM_IID 0x6204U
uint32_t gk_audio_cap_graph_packet(uint8_t *packet, uint32_t capacity, unsigned step, uint32_t token);
int gaokun_audio_cap_graph_open(gk_audio_send_fn send, void *context, gk_audio_checkpoint_fn checkpoint);
void gaokun_audio_cap_graph_receive(const uint8_t *packet, uint32_t bytes);
int gaokun_audio_cap_graph_poll(void);
unsigned gaokun_audio_cap_graph_is_open(void);
void gaokun_audio_cap_graph_close_confirmed(void);
#endif