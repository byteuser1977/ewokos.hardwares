# Huawei MateBook E Go (gaokun3) HI846 camera daemon

`camd` is the gaokun3 camera driver, ported from the reference
`gaokun-camera` driver
(`platform/Gaokun3/vendor/drivers/gaokun-camera`).  It brings up the
HI846 sensor through the Qualcomm SC8280XP camera pipeline and serves
frames on the ewokos `/dev/cam0` character-device contract (the one the
raspix `camd` uses).

Installed as `/drivers/matebook/camd` and owns `/dev/cam0`.

## Hardware

```
HI846 (CCI2 bus1, 0x20)  --MIPI CSI-2 4 lane, RAW10-->  CSIPHY3 -> CSID3 RDI0 -> VFE3 RDI0
                                                                                   |
                                                                    apps-SMMU SID 0x2060
                                                                                   |
                                                             4 x 1.2 MB frame slots @ 0x10000000
```

- sensor: SK Hynix HI846, 1280x720, 4-lane RAW10, link frequency 180 MHz
  (360 Mbps/lane DDR), chip id `0x0846`, reset GPIO15 (active low)
- CCI2 bus1: GPIO12 SDA / GPIO13 SCL, bit-banged open-drain I2C via the
  ported `gaokun_i2c` core
- clocks: CAMCC PLLs / RCGs / branches / GDSCs (TITAN_TOP, IFE3), MCLK3 on
  GPIO17 (func 1)
- rails: RPMh votes `mmcx.lvl` / `mx.lvl`, `MM0` / `MM1` BCM max, `ldob3`
  1.2 V, `ldob6` 0.88 V, `ldoc11` 2.8 V, `ldoc2` 1.8 V, plus GPIO44 1.2 V
- VFE3 writes through the apps-SMMU (SID `0x2060`, mask `0x4e0`); four
  slots are mapped at fixed IOVAs `0x10000000 + slot * 0x200000`

The ported files keep the reference names: `cam_hw.c` (MMIO map + TLMM
GPIO), `cam_i2c.c`, `cam_rails.c` (RPMh votes), `camcc.c` (camera clock
controller), `camss.c` (CSIPHY3/CSID3/VFE3), `hi846.c` (sensor),
`cam_smmu.c` (apps-SMMU context), `camera_service.c` (frame slots).

## `/dev/cam0` contract

The contract follows `hardwares/raspix/system/drivers/camd`:

| Call | Behaviour |
| --- | --- |
| `read()` | returns the next snapshot in chunked reads; a 64 KiB-capped client sees one frame as several calls.  Returns 0 when no frame is ready (the client polls again, no blocking wait). |
| `fcntl(1)` | get info: out = `(width, height, bpp)` = `(1280, 720, 2)` |
| `fcntl(2)` | resync the chunked reader (after a lost read return) |
| `fcntl(3)` | get raw info: out = `(format, stride, frame_bytes, bayer, sensor_stride, sensor_frame_bytes)` = `(2, 2560, 1843200, 1, 1600, 1152000)` |
| `devcmd status` | ready/state/stage/sensor id/streaming/frame counters/i2c status |
| `devcmd exposure <lines>` | `hi846_set_exposure_lines` (0..VTS 842) |
| `devcmd gain <value>` | `hi846_set_gain` |
| `devcmd testpattern 0|1` | sensor test pattern |

The sensor/VFE output is **packed MIPI RAW10**: 4 pixels per 5 bytes, stride
1600, 1,152,000 bytes per frame.  The daemon unpacks it to **RAW16**
(2 bytes per pixel little endian, stride 2560, 1,843,200 bytes) before
publishing the snapshot, so `width * height * bpp` equals the frame size
the legacy contract computes.  `fcntl(3)` also reports the original RAW10
geometry.  Bayer order is GBRG (reference `CAM_BAYER_GBRG`).

Only one client can open the device at a time (second `open()` returns
`VFS_ERR_RETRY`).  Opening starts streaming; closing stops it.  The
daemon captures a new snapshot only after the previous one has been fully
consumed by `read()`.

## Bring-up sequence

The daemon mounts `/dev/cam0` first (ipcserv returns as soon as the device
is registered) and runs the bring-up in `loop_step`, following the
reference `main.c` order:

1. `cam_hw_map` (CAMCC, CSIPHY3, CSID3, VFE3, GCC, TLMM, RSC, CMD-DB,
   APPS-SMMU windows via `SYS_MEM_MAP`)
2. `cam_i2c_init`, `cam_rails_init` (RPMh rail votes), `camcc_init`
3. `hi846_power_on` + `hi846_identify` (up to 5 attempts, 500 ms apart)
4. `hi846_init`, `camss_csiphy3_init(180 MHz)`, `camss_csid3_init`,
   `camss_vfe3_init`, `camera_service_dma_init`
5. `camss_csid3_rdi_enable`, one-shot `camera_service_verify_stream`
   (streams until one frame lands, then leaves the sensor in standby)

A failed bring-up leaves the daemon mounted with `ready=0` and the stage
number in `devcmd status`; opening the device then yields no frames.

## Build, install, run

```sh
cd hardwares/qcom/8gen3/3rd/matebook
make                      # every driver listed in the top-level Makefile
# or just this one:
make -C drivers/camd      # -> build/drivers/matebook/camd
```

Install into the staged rootfs and uncomment the line in both
`system/etc/basic/init.rd` and `system/etc/xwin/init.rd`:

```text
#@/bin/ipcserv /drivers/matebook/camd        /dev/cam0
```

On the device:

```text
devcmd /dev/cam0 status
devcmd /dev/cam0 exposure 400
devcmd /dev/cam0 gain 128
devcmd /dev/cam0 testpattern 1
camprobe                       # read one frame, print stats
camprobe -n 3 -o /tmp/cam.raw  # three frames, append RAW16 to a file
```

With the xwin profile (`make x`) the `CamView` UI app
(`system/apps/CamView`, installed as `/apps/CamView`) previews `/dev/cam0`:
it takes the geometry from `fcntl(1)`/`fcntl(3)`, demosaics RAW16 GBRG with
bilinear interpolation + gray-world white balance + gamma, and shows the
resolution and frame rate in the corner.  ESC closes it.  It also reads
`/etc/display.json`'s `rotate` (gaokun3: 0 = native 1600x2560 portrait
scanout, 1 = the reference 2560x1600 landscape canvas): the preview is
rotated by `(rotate - 1) & 3` so the HI846 image stays upright on both,
and the window is sized to the rotated image, fitted (90%) into the
actual desktop space and centered.

## Verification

- Cross-compiled cleanly for aarch64 (`aarch64-none-elf-gcc`, same flags
  as the other 8gen3 drivers).
- `tests/raw10_test.c` (`make -C drivers/camd test`) checks the RAW10 ->
  RAW16 unpack on the 5-byte groups, the frame geometry, and the full
  1,843,200-byte output size.
- The reference pipeline code is a straight port: only the host calls
  changed (`SYS_MEM_MAP`, `dma_alloc`/`dma_phy_addr`, `usleep`,
  `kernel_tic`-free CNTVCT clock, `slog`).
- **This build has not been run on a MateBook.**  The reference driver is
  the gaokun3 bring-up source; device validation of the camera path in
  ewokos is still required (sensor id, first frame, snapshot contents).

## Differences from the reference

| Aspect | reference `camera.drv` | this driver |
| --- | --- | --- |
| Interface | camera_class service via devmgr (`camera_acquire_frame` etc.) | `/dev/cam0`: chunked `read()`, `fcntl(1/2/3)`, devcmd |
| Frame delivery | zero-copy shared-memory slot grant | daemon copies a snapshot; unpacks RAW10 -> RAW16 |
| Memory | systemd `alloc_dma`/`get_shm` | `dma_alloc` / `dma_phy_addr` |
| MMIO map | `systemd_client.map_physical_at(DEVICE)` | `SYS_MEM_MAP` at the same VAs |
| RPMh | systemd io-resource lease (`q8b_rpmh_lock`) | direct TCS0 with busy-wait; no cross-process lease in ewokos |
| SMMU | systemd lease (`q8b_apps_smmu_lock`) | scans for a free SMR/CB like the reference, no lease |
| Host | systemd driver context | vdevice daemon (init in `loop_step`) |

The reference's `camera_service` class handlers (acquire/release/grant,
`camera_get_info`, `camera_set_param`, `camera_get_stat`) are replaced by
the `/dev/cam0` handlers in `camd.c`; the slot state machine is kept in
`camera_service.c`.

## Not implemented / caveats

- No ISP: the pipeline is VFE3 RDI0 raw capture only (same as reference).
- No zero-copy: every consumed frame is copied once into the snapshot and
  once more by `read()`.
- Only 1280x720 RAW10 (the reference's only mode).
- The apps-SMMU and RPMh TCS0 are shared with the soundd / adreno / pcie
  direct users; ewokos has no systemd io-resource lease, so this port
  waits for an idle TCS and scans for a free SMR/CB instead of leasing.
  Concurrent programming with another SMMU/RPMh client is a known
  limitation.
- The reference's `mean_y` / stats helpers are not exposed (devcmd status
  reports counters only).

## References

Ported from the reference driver
`platform/Gaokun3/vendor/drivers/gaokun-camera` (GPL-2.0-only), including
its `camss_regs.h`, `hi846_regs.h`, `camcc.c`, `cam_rails.c`, `cam_smmu.c`
and `service/camera_service.c`.  The `/dev/cam0` contract and the
`camd`/`unicam` naming follow `hardwares/raspix/system/drivers/camd`.
