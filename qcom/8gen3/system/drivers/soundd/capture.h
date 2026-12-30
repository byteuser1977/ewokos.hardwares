/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GAOKUN_AUDIO_CAPTURE_H
#define GAOKUN_AUDIO_CAPTURE_H
#include "lpass.h"
#define GK_AUDIO_CAPTURE_PERIOD_BYTES 7680U
#define GK_AUDIO_CAPTURE_SLOTS 8U
int gaokun_audio_capture_begin(gk_audio_send_fn, void *, gk_audio_checkpoint_fn);
void gaokun_audio_capture_receive(const uint8_t *, uint32_t);
int gaokun_audio_capture_poll(void);
void gaokun_audio_capture_abort(void);
unsigned gaokun_audio_capture_ready(void);
uint64_t gaokun_audio_capture_read(void *, uint64_t);
#endif