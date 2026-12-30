/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GAOKUN_AUDIO_MICBIAS_H
#define GAOKUN_AUDIO_MICBIAS_H
#include "gk_audio.h"
int gaokun_audio_micbias_open(gk_audio_checkpoint_fn checkpoint);
int gaokun_audio_micbias_enable(unsigned enable);
int gaokun_audio_micbias_close(void);
#endif
