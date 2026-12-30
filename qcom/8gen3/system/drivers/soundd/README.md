# 8gen3 / gaokun3 soundd (AudioReach playback + DMIC capture)

`system/drivers/soundd` is the SC8280XP sound card daemon.  It exposes the
ewokos qemu snd contract on `/dev/sound0` (`CTRL_PCM_*`, `struct pcm_config`,
`read`/`write`, 0..100 volume).

The playback path is the q8b AudioReach port (LPASS/PRM/SoundWire/WSA8835,
persistent graph, 48 kHz S16_LE stereo).  This version adds the **gaokun3
DMIC capture** path ported from
`platform/Gaokun3/vendor/drivers/gaokun-snd` (reference):
`capture.c`, `cap_graph.c`, `va.c`, `micbias.c`, plus the mic-supply RPMh
votes in `power.c`.

## Capture path

- internal microphones: VA macro DMIC0/DMIC1 PDM pair, 48 kHz S16_LE stereo
- graph: `VA codec-DMA TX0 source -> MFC -> PCM converter -> PCM encoder ->
  read shared-memory endpoint` (the reference MultiMedia4 topology with the
  logger modules dropped), built by `cap_graph.c`
- `va.c` owns the DMIC clock, decimators, LPI pins and TX macro gates
  (journals/restores them on close)
- `micbias.c` supplies WCD9385 MIC BIAS1 (the board routes both DMIC to
  BIAS1): S10B 1.8 V + BOB-C1 3.032 V votes, WCD TX SoundWire discovery,
  bias/LDO init; MICB1 is enabled on capture START (0x50) and disabled on
  idle STOP (0x10)
- DMA: a second 64 KB region at IOVA `0x10010000` (leaf index 16) sharing
  the playback apps-SMMU context (SID 0x0c01); eight 7680-byte periods
- graph is prepared once after playback is ready, STARTed on the first
  `read()`, and STOPped after a 1 s read gap; capture failure quarantines
  only the capture graph, playback continues

## Client contract (`/dev/sound0` input stream)

Same as `porting.qemu/system/drivers/snd`:

| Command | Behaviour |
| --- | --- |
| `CTRL_PCM_DEV_HW_IN` (0xF4) | `struct pcm_config` in; accepts only 2ch / 16-bit / 48000 Hz (the fixed DMIC graph format) |
| `CTRL_PCM_DEV_PRPARE_IN` (0xF6) | reset the capture ring and mark prepared |
| `CTRL_PCM_DEV_START_IN` (0xFB) | start capturing (the first `read()` also auto-prepares/starts) |
| `CTRL_PCM_BUF_AVAIL_IN` (0xF7) | bytes of captured PCM currently buffered |
| `CTRL_PCM_DEV_HW_FREE_IN` (0xF5) | release the input stream and its ring |
| `read()` | up to `size` bytes of the 48 kHz S16_LE stereo stream; `VFS_ERR_RETRY` when the ring is empty (the feeder wakes readers with `VFS_EVT_RD`) |

The capture front end ring is `audio_pcm_ring_capacity_bytes(buffer_bytes,
4)` (min 128 KB, max 512 KB).  The feeder thread drains completed backend
periods into it under `_snd_lock`; the DSP slot state in `capture.c` is
touched only by the feeder (the reference spinlock is a no-op shim,
`gk_lock.h`).

## Enablement

The LPASS hardware bring-up is gated by `/etc/snd.lpass` (same gate as the
q8b playback port): without it `backend.c` reports `LPASS bring-up
disabled`.  `/etc/snd.fw` selects the tw220 firmware-managed PA-direct mode
where capture is unavailable (no IOVA window).

## Files added for capture

| File | Source |
| --- | --- |
| `capture.c/h` | gaokun-snd/capture.c |
| `cap_graph.c/h` | gaokun-snd/cap_graph.c |
| `va.c/h` | gaokun-snd/va.c (SYS_MEM_MAP, gk_host sleeps, slog) |
| `micbias.c/h` | gaokun-snd/micbias.c (SYS_MEM_MAP) |
| `power.c/h` | mic-supply half of gaokun-snd/power.c (direct RPMh TCS0, no lease) |
| `gk_lock.h` | no-op spinlock shim for the feeder-only capture state |

`dma.c` now allocates five pages (3 page-table pages, the 64 KB playback
buffer and the 64 KB capture buffer) and maps 32 leaf entries.
`backend.c` starts capture after playback is ready, dispatches replies to
both playback and capture, and exposes
`audio_backend_capture_ready()/audio_backend_capture_read()`.

## Verification

Cross-compiled cleanly for aarch64.  The capture path is a straight port of
the reference host-tested code; **no host test was added for the ewokos
front-end ring/feeder in this pass, and the capture path has not been run
on a MateBook.**  On device, check `slog` lines `capture ready
48000Hz S16_LE stereo`, `capture started; queuing 8 read periods`,
`capture completed slot=... peak=...`, and use the probe apps installed in
`/bin` by the q8b build:

```text
micprobe -s 2 -o /tmp/mic.wav   # capture DMIC, print peak/RMS, save WAV
sndprobe -s 1 -f 440 -v 60      # play a 440 Hz tone, print xrun stats
wavplayer /tmp/mic.wav          # existing player to check the recording
```

With the xwin profile (`make x`) there is also a `MicRec` UI app
(`system/apps/MicRec`, installed as `/apps/MicRec`): it opens `/dev/sound0`,
configures the input stream, records on SPACE (or click) and writes
`/tmp/micrec.wav` (or `argv[1]`), showing the peak level and elapsed time.
The shared xwin `SndPlayer` (and the `wavplayer` CLI) play the result back.
