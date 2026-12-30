/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GAOKUN_AUDIO_VA_H
#define GAOKUN_AUDIO_VA_H
#include "gk_audio.h"
int gaokun_audio_va_open(gk_audio_checkpoint_fn checkpoint);
int gaokun_audio_va_close(void);
int gaokun_audio_va_mute(unsigned mute);
void gaokun_audio_va_dmic_kick(void);
void gaokun_audio_va_dmic_kick_quiet(void);
void gaokun_audio_va_data_check(const char *tag);
unsigned gaokun_audio_va_is_open(void);
void gaokun_audio_va_probe_pins(const char *tag);
void gaokun_audio_va_scan_pins(const char *tag);
void gaokun_audio_va_snapshot(const char *tag);
#endif