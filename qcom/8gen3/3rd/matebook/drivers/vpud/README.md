# gaokun3 SC8280XP Iris VPU (video codec) daemon

`vpud` is the ewokos port of the reference
`platform/Gaokun3/vendor/drivers/gaokun-vpu` (`vpu.drv`) driver.  It owns
`/dev/vpu0` and supports the H.264 decoder path of the iris VPU (not the
encoder).

## Hardware path

| Block | PA | Size |
| --- | --- | --- |
| Iris VPU | `0x0aa00000` | 1 MiB |
| videocc | `0x0abf0000` | 64 KiB |
| GCC (VIDEO_AXI0 branch/reset) | `0x00100000` | 1 MiB |
| APPS SMMU | `0x15000000` | 1 MiB |
| RPMh RSC | `0x18220000` | 64 KiB |
| cmd-db | `0x80860000` | 128 KiB |
| pil_video_mem | `0x86700000` | 5 MiB |

Bring-up order (same as the reference): map MMIO + firmware window -> RPMh
MX/MMCX and MM0/MM1 BCM max votes -> videocc PLL/clocks -> one APPS-SMMU
context for stream id 0x2a00 / mask 0x400 -> HFI Gen1 queues (2,461,696-byte
region + 4 KiB SFR at IOVA 0x30000000/0x30400000) -> SCM PAS id 9 firmware
load -> `CTRL_INIT`/QTBL -> HFI `SYS_INIT` + `SYS_IMAGE_VERSION` ->
`SYS_CODEC_POWER_PLANE_CTRL`.

## Firmware

`/etc/firmware/video/qcvss8280.mbn` (2,035,748 bytes, SHA256
`06f9ff1f...6dbd3f`), installed by `system/Makefile` from
`firmware/video/`.  The ELF32 Xtensa image is staged into the 5 MiB
`pil_video_mem` window; its metadata (ELF header + hash segment) goes
through the kernel VPU PAS door.

### Kernel VPU PAS door

`include/qcom8gen3_vpu_pas.h` + `kernel/bsp/vpu_pas.c` add restricted
`SYS_PLATFORM_CTL` ops (base `0x51385600`), dispatched from
`platform_control_arch()` next to the GPU/NPU/ADSP PAS doors:

- `QUERY` — SCM capability probed, returns ABI `0x51385601`
- `INIT` — owned DMA metadata PA+bytes -> PAS_INIT_IMAGE (SCM 0x201)
- `MEM` — fixed `0x86700000` + span -> PAS_MEM_SETUP (SCM 0x202)
- `AUTH` — PAS_AUTH_AND_RESET (SCM 0x205) then
  `mem_protect_video_var` (SCM 0x0c08)
- `STATUS` / `STOP`

Only PAS 9, the fixed gaokun3 carveout and an owned DMA metadata buffer are
reachable; no caller-selected SMC function or address is accepted (same model
as the GPU/ADSP/NPU doors).

## Client contract (`/dev/vpu0` devcmd)

| Command | Behaviour |
| --- | --- |
| `status` | `ready=... stage=<n>:<name> firmware="..." started=<bool>` |
| `probe` | open + close one H.264 decoder HFI session (no data) |
| `decode <in.h264> <out.nv12> <w> <h>` | one-shot H.264 decode: reads an Annex-B access unit from a file, writes the NV12 frame |

The decode command sizes the output from `vpu_h264_layout()` (`out2_size`);
it is the CLI bring-up test, not the final streaming/UI interface.

## Files

Ported from `gaokun-vpu` (SCM calls replaced by the kernel platform door, the
systemd/systemd_client DMA+map API replaced by ewokos `dma_alloc` +
`SYS_MEM_MAP`, the driver loop replaced by an ewokos vdevice):

| File | Role |
| --- | --- |
| `vpud.c` | ewokos daemon + devcmd |
| `vpu_core.c` | bring-up sequence, HFI SYS_INIT, session probe |
| `vpu_clock.c` | videocc/GCC clocks, PLL |
| `vpu_rails.c` | RPMh MX/MMCX + MM0/MM1 votes |
| `vpu_smmu.c` | APPS SMMU stream 0x2a00 |
| `vpu_fw.c`, `vpu_fw_scm.c` | ELF validation/staging, SC PAS door |
| `vpu_hfi.c` | HFI Gen1 queue table/builder |
| `vpu_h264.c`, `vpu_decode.c` | H.264 layout, one-shot + streaming decode |
| `vpu_os.c/h` | ewokos glue (dma, mapping, time, log) |

`vpuprobe` (in `system/bin/`) is the CLI:

```sh
vpuprobe status
vpuprobe probe
vpuprobe decode /tmp/demo.h264 /tmp/demo.nv12 1280 720
```

`vpud` is started in `etc/{basic,xwin}/init.rd` as
`@/bin/ipcserv /drivers/matebook/vpud /dev/vpu0`.

## Status

Ported and cross-compiled only; not yet validated on the gaokun3.  The
reference driver reached `stage=ready` and a 1280x720 H.264 frame decode on
device; this port still needs the same device test.  The eventual UI player
(`apps/video`) and the streaming `begin/step/end` client contract have not
been ported yet.

## Streaming client API (`/dev/vpu0` fcntl + shm)

`qcom8gen3_vpud.h` defines the buffer protocol used by `apps/VideoView`:
open `/dev/vpu0`, `vfs_shm()` -> `shmat()`, then fcntl
`VPUD_FCNTL_BEGIN(w,h)`, `VPUD_FCNTL_STEP` (AU at the input offset, hdr->accepted
means queued, hdr->output_bytes means NV12 at the output offset) and
`VPUD_FCNTL_END`.  Layout: 4 KiB `vpud_shm_hdr`, 4 MiB input area, 6 MiB NV12
area; `automatic` shm creation is in vpud's `shm` callback.
