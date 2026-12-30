/* SPDX-License-Identifier: GPL-2.0-only */
/* No-op stand-in for the reference's libsync spinlock.
 *
 * capture.c is driven only from the soundd feeder thread on ewokos: the
 * vdevice handlers touch the front-end capture ring under _snd_lock, never
 * the DSP slot state below.  Keeping the reference's lock calls as no-ops
 * makes that ownership boundary explicit and keeps the ported code close to
 * gaokun-snd/capture.c. */
#ifndef GAOKUN_AUDIO_GK_LOCK_H
#define GAOKUN_AUDIO_GK_LOCK_H

typedef struct { int unused; } libsync_spinlock_s;
#define LIBSYNC_SPINLOCK_INIT { 0 }

static inline void libsync_spinlock_acquire(libsync_spinlock_s *lock) { (void)lock; }
static inline void libsync_spinlock_release(libsync_spinlock_s *lock) { (void)lock; }

#endif
