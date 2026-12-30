# EwokOS on NVIDIA DGX Spark (GB10 Grace Blackwell)

EwokOS port to the DGX Spark (GB10 Superchip: 20-core Arm v9.2 CPU,
Blackwell GPU, 128 GiB unified LPDDR5x, ACPI-only UEFI boot).

**Status as of 2026-12-28:** the board port is verified on real GB10 hardware:
a single UEFI bundle (`\EFI\ewokos\BOOTAA64.EFI` + `KERNEL.BIN` +
`ROOTFS.IMG`) boots through ACPI/GICv3/20-core SMP into a self-root ext3
RAMFS, and the 2026-12-27 image passed the `tools/check-boot-log.py`
regression checklist `PASS (57/57 checks)`.  The 2026-12-28 KLLM NVFP4 decode
optimization measured **3.16 ms/token (316.56 tok/s)** versus the prior
**3.94 ms/token** baseline on real GB10 hardware.  The same change renamed the
boot watchdog/log helpers to `boot-watchdog`/`boot-logd`, aligned the 3600 s
run lifetime, and added the `projects`/`kudacc`/`tools` build targets; the
rebuilt system profile is build-verified and the on-board checklist re-run is
**pending** (see section 4).

## 1. Status / 完成进度

Legend: **pass** = verified end-to-end on real hardware; **partial** =
implemented but not fully verified or with known gaps; **pending** = rebuilt
but not yet re-verified on hardware; **n/a** = not present on this board.

| Area | State | Notes |
| --- | --- | --- |
| UEFI loader / ACPI boot | pass | GOP adoption, RSDP + APIC/GTDT/SPCR/MCFG/IORT/PPTT/DBG2/DSDT copy, bootinfo at `0x80480000`, kernel jump to `0x80080000` |
| Kernel memory / MMU | pass | 16 KiB pages, 128 GiB direct map, high-half at `0x4000000000`; DRAM from `0x80000000` |
| GICv3 / timer / SMP | pass | GICD/GICR parsed from MADT, 20/20 cores online via PSCI CPU_ON, SGI IPI, virtual timer PPI 27; `SMP=no` (`kernel_up.bin`) also builds |
| Serial + framebuffer console | pass | 8250 UART at `0x16A00000` (921600 8N1), GOP linear framebuffer mirror with 8×16 font; no physical UART test point |
| Watchdog / persistent logs | pass / pending | SBSA GWDT armed from `.init`; `LOADER.LOG` + rotating 15-slot `SPARK.LOG` on the ESP via raw NVMe writes; `boot-watchdog` guards the 3600 s profile lifetime (`boot-logd` snapshots the kernel log ring).  Helper rename and lifetime alignment are build-verified; on-board checklist re-run pending |
| NVMe / storage services | pass | polled kernel NVMe block service; GPT/ext4 read (`ext4probe`/`ext4fsd` `/host`), FAT32 ESP read/write (`sdfat32fsd` `/boot`, `fatchk`), SMART (`nvmesmart`) |
| WiFi (MT7925) | pass | firmware download, dual-band scan table (64 entries; 46 APs observed), WPA2-PSK assoc, DHCP/ICMP/TCP/DNS/HTTP, `sshd`/`sftp-server`, NTP; verbose per-frame logs gated behind `brcm_log_debug` |
| Bluetooth (MT7925 USB) | pass | internal xHCI discovered from ACPI `NVDA8000` UID 5, connected root port auto-selected, firmware/HCI bring-up (`btusbd`), shared `btd` scan and close/open recovery |
| Display / graphics stack | pass | UEFI GOP `fbdisplayd`/`displaymand`, `xserverd`, xwin + EGL/GLES2; OpenGL `tuner`/`cube` render on GPU |
| GPU compute / Vulkan / OpenCL | pass | `gpuinit` GSP-RM 580.126.09 (SMMUv3, SEC2 COTv2, CE copy/fill), `/dev/gpu`; `vkinfo`/`vktest` 90/90, `vktuner`/`vkteapot` GPU; `cltest` 225/225, cached kernels on GPU |
| GPU 2D / PGL | pass | `g2dd` NEON + CE fast paths and GPU scale; `pgl_scale`/geometry PGL path active (`pgltest`) |
| CPU CPPC / thermal guard | pass | `_CPC` register base discovered from ACPI DSDT; `cpufreq max` pins 10 core blocks at 2808 MHz; `cpufreqd` watches 7 ACPI zones (base from `NVDA8800` `_CRS`) + RM GPU temp (90 °C/80 °C) |
| RTC / power / TRNG | pass | loader RTC epoch, `timed` NTP sync, `/dev/power0` PSCI reboot/shutdown, SMCCC TRNG (`rngd`, `getrandom`) |
| HDA audio | partial | controller/codec probed (`hdaprobe`); `/dev/sound0` PCM playback daemon (`hdad`) validates converter caps and 15/15 `hdachk` configurations; no physical HDMI/DP sink, audible playback untested |
| Wired NIC (RTL8127 / CX-7) | partial | RTL8127 function absent/link-down after cold power state (no ACPI power/reset method); ConnectX-7 functions enumerate link-down, no mlx5 driver |
| Display engine modeset | n/a | GOP scan-out only; no DCE/DRM modeset (headless board, no connector) |
| External USB hub / HID / MSC | partial | shared `usbhostd` on ACPI-discovered xHCI controllers (USB0–4; 5 controllers, 10 root ports); HID/hub and bulk-only MSC (`usbfat32fsd`) wired, no external device attached for physical verification |
| Fan control | n/a | no OS-visible fan/PWM interface; firmware-controlled |

Known gaps and evidence: `docs/debug-notes.{md,zh.md}`.  The wired NIC blocker
requires a physical power cycle to re-probe.  Secure Boot: the development
bundle is unsigned and must be signed with platform keys for verified boot.  Detailed measurements and
conditions: `docs/benchmark/dgx-spark-step-by-step.{md,zh.md}`.

## 2. Build / 编译方法

Host requirements:

- `aarch64-none-elf-gcc` / `aarch64-none-elf-ld` / binutils on `PATH`.
- Python 3, `e2fsprogs` (`mke2fs`, `e2cp`), `openssl` (generates the SSH host
  key at build time); host C/C++ compiler for `projects/kudacc`.
- Optional GPU daemon dependency: an OpenRM 580 source tree (`NVSRC=<dir>`)
  and the prebuilt RM kernel object `gpu/nv-kernel-aarch64.o` (checked in).
- GB10 GSP firmware `gsp_ga10x.bin` (NVIDIA proprietary, not committed):
  pass `GSP_FW=<file>` or place it in `firmware/`.
- WiFi credentials are not committed: `system/drivers/wlan/network.json` is an
  empty template; pass `WLAN_CFG=<file>` for a local build.
- Native device-code compiler: `projects/kudacc` (host `clang`/`cc`); model
  cubins are prebuilt in `projects/kuda/cubin/ops.dgx.cubin` and
  `projects/kllm/kllm_ops.dgx.cubin` and can be regenerated with
  `projects/kudacc/bin/kudacc --target dgx.spark -cubin ...`.

Layered board entry (paths relative to the repository root):

```sh
hardwares/nvidia/dgx.spark/build.sh kernel           # kernel/kernel.bin (SMP)
hardwares/nvidia/dgx.spark/build.sh kernel SMP=no    # kernel/kernel_up.bin (UP)
hardwares/nvidia/dgx.spark/build.sh system all \
    NVSRC=<openrm580-tree> WLAN_CFG=<network.json>
hardwares/nvidia/dgx.spark/build.sh projects         # opengl/vulkan/imgui/opencl/llm/kllm
hardwares/nvidia/dgx.spark/build.sh kudacc           # host device compiler
hardwares/nvidia/dgx.spark/build.sh tools            # tools/glsl2cu converters
hardwares/nvidia/dgx.spark/build.sh dist \
    GSP_FW=<gsp_ga10x.bin>                           # EFI bundle
```

`build.sh` accepts `kernel|system|projects|kudacc|tools|gpu|all|dist|clean`
and forwards extra make variables.  Products:

- `kernel/kernel.bin` / `kernel_up.bin`: linked at `LOAD_ADDRESS=0x80080000`
  with `__entry` first; `PAGE_SIZE=16k`, `DEBUG` off by default, `SMP=yes`
  except `kernel_up.bin`.
- `system/build_aarch64/dgx.spark/`: shared SDK (libs, headers, `rootfs/`);
  board `final` tree at `hardwares/nvidia/dgx.spark/system/build_aarch64/`
  (`basic → network → gui → x → apps → gpu → final`; `gpu` builds
  `gpu/gpuinit` and installs `/bin/gpuinit`).
- `efi/dist/EFI/ewokos/{BOOTAA64.EFI,KERNEL.BIN,ROOTFS.IMG}`: boot bundle;
  `ROOTFS.IMG` is a 160 MiB ext3 RAMFS (`INITRAMFS_MB` override).
- `tools/Makefile`: script checks and the optional host `glsl2cu` converters.
- `make -C hardwares/nvidia/dgx.spark/{kernel,system,gpu,efi}` can be run
  directly; `make clean` removes staged objects/libs and the final tree.

## 3. Update / Deployment / 更新部署方案

Install the bundle to the FAT32 ESP on the target boot media (single-system
install; only `<esp>/EFI/ewokos/` is written):

```sh
make -C hardwares/nvidia/dgx.spark/efi dist GSP_FW=<gsp_ga10x.bin>
scripts=hardwares/nvidia/dgx.spark/tools
sudo $scripts/install-esp.sh <esp>        # mounted ESP
```

`install-esp.sh` writes `BOOTAA64.EFI`, `KERNEL.BIN`, `ROOTFS.IMG` atomically
(`.new` + rename), preallocates `SPARK.LOG` once (never truncated on updates),
and leaves other boot media/data partitions untouched.  Boot the bundle from
the UEFI shell (`fs0:\EFI\ewokos\BOOTAA64.EFI`) or add a firmware boot entry
for `\EFI\ewokos\BOOTAA64.EFI`; USB boot is supported by placing the same
files under `EFI/BOOT/BOOTAA64.EFI` plus the kernel/rootfs paths searched by
the loader.

**Watchdog and recovery:**

- Loader and kernel arm the SBSA/UEFI watchdog with a 120 s boot timeout;
  `boot-watchdog` takes over after `/dev/tty0` and `/bin/session` are up
  (30 s timeout, 10 s pet, 3600 s profile lifetime) and resets the board
  through firmware/PSCI on failure or lifetime expiry.
- A failed rootfs/profile falls back to the serial/framebuffer rescue shell
  (`rootfs = self`); rollback/recovery uses the UEFI boot menu/removable boot
  media or reinstall/removal of `<esp>/EFI/ewokos`.  The RAMFS is ephemeral:
  updates replace the bundle on the ESP without touching a persistent root
  partition.
- The generated `BOOTAA64.EFI` is an unsigned development image; sign it
  with the platform Secure Boot keys before booting with firmware verification
  enabled.  Firmware verification is not disabled by this bundle.

**Persistent logs:**

- `LOADER.LOG` — loader console, overwritten each boot, flushed on fatal
  paths before `ResetSystem(Cold)`.
- `SPARK.LOG` — preallocated 1 MiB file with `SPKLOG01` header and 15
  rotating 66048-byte `SPKSLOT1` slots; loader publishes its FAT32 cluster
  LBAs and the kernel NVMe writer validates bounds/capacity/single controller.
- Read logs from a recovery environment with the ESP mounted (use a
  repo-relative output path such as `hardwares/nvidia/dgx.spark/build/SPARK.txt`):

```sh
mkdir -p hardwares/nvidia/dgx.spark/build
python3 hardwares/nvidia/dgx.spark/tools/read-log.py \
    <esp>/EFI/ewokos/SPARK.LOG > hardwares/nvidia/dgx.spark/build/SPARK.txt
python3 hardwares/nvidia/dgx.spark/tools/read-log.py \
    <esp>/EFI/ewokos/SPARK.LOG --all
cat <esp>/EFI/ewokos/LOADER.LOG
```

## 4. Regression test / 回归测试流程

Deploy a fresh bundle, boot it from the boot media, then read and check the
persistent log:

```sh
mkdir -p hardwares/nvidia/dgx.spark/build
python3 hardwares/nvidia/dgx.spark/tools/read-log.py \
    <esp>/EFI/ewokos/SPARK.LOG > hardwares/nvidia/dgx.spark/build/SPARK.txt
python3 hardwares/nvidia/dgx.spark/tools/check-boot-log.py \
    hardwares/nvidia/dgx.spark/build/SPARK.txt
```

Expected result: `PASS (57/57 checks)` (the 2026-12-27 real-hardware image;
re-run after the 2026-12-28 helper rename/lifetime update is pending).  The
script rejects missing markers and forbidden markers (`init: switchroot
failed`, `init: /sbin/sessiond [failed]!`, `kernel panic`, `FATAL`).

Covered paths:

- Boot/platform: ACPI/MADT/GICv3, 20-core SMP, GSP-RM init (`[gpud] gpuinit
  OK`, `GSP-RM adapter fully initialized`), rescue shell, `watchdog: boot_ms=`,
  `watchdog: boot ready ... lifetime=3600s`.
- Storage/network/clock: `pciprobe`, `ext4probe`, `hostchk`, `fatchk`,
  `nvmesmart`, `netchk` (WLAN/DHCP/ICMP/TCP/DNS/HTTP/local sshd), `timechk`.
- Bluetooth/USB: `btusbd` ACPI discovery/ready, `btchk`, shared `usbhostd`
  root ports and HID/hub/MSC staging.
- GPU/graphics/compute: `gputest`, `pgltest`, `fsbench`, `clprobe`,
  `g2dcheck`, plus `cltest`/`vktest`/`vkinfo` coverage logs.
- Audio/platform services: `hdad`/`hdachk`/`hdaprobe` 15/15 formats, `cpufreq`
  / `freqchk` (2808 MHz), `cpufreqd` guard, `memchk`, `nvbench`, `randchk`,
  `zerchk`, `wdtchk`, `kmsgchk`, `powerchk`, `tempchk`, `sshd`/`wavplayer`
  exit-status propagation.
- Failure criteria: any missing/forbidden marker fails the run; after a
  watchdog reset inspect the new active `SPARK.LOG` slot and `LOADER.LOG`
  before retrying.

## Performance baseline (real GB10, 2026-12-27/28)

Conditions: DGX Spark (GB10, `NVIDIA_DGX_Spark`, BIOS `5.36_0ACUM018`),
20-core SMP, `PAGE_SIZE=16k`, 160 MiB ext3 RAMFS, GSP-RM `580.126.09`,
default background profile; values from real-board boots on 2026-12-26–28
(`SPARK.LOG`) and the 2026-12-28 KLLM run.

| Metric | Measured |
| --- | --- |
| Reset → rescue console/watchdog ready | ~11.7 s (`watchdog: boot_ms` 11686–12097 ms; background profile; previously 15.8 s) |
| Usable / free RAM | 127.97 GiB / 121.40 GiB; shared 17.3 MiB, DMA 11.3 MiB (incl. 2 MiB xHCI pool), kernel core 103.0 MiB |
| CPU / GPU | CPPC pinned 2808 MHz (min 338); GSP-RM 580.126.09, temp ~50 °C |
| GPU compute / PGL | `fsbench` 1024×768: 186–191 MP/s best (`4x32`), ~115 MP/s worst (`1x512`); `gputest`/`clprobe`/`pgltest` pass; sysmem pool 3.75 GiB with free-list reuse |
| LLM / KLLM selftests | `llmchk: selftest: 124 passed, 0 failed`; `kllmchk: f32 gemv max_diff=0.000e+00 PASS` |
| KLLM NVFP4 decode (llama1b_nvfp4, 16 layers, 2048 embd/8192 ff, greedy) | Before: 3.94–4.00 ms/token (~254 tok/s, warmup 2); after confirmed decode path: **3.16 ms/token (316.56 tok/s)** (16 tokens, warmup 2); `prefill 5 tokens` ~5.6–6.2 ms (not improved) |
| KUDACC on GB10 | native `sm_121a` backend: 96-kernel tensor-config `ops.dgx.cubin` + 123-kernel `kllm_ops.dgx.cubin`, shared `cubin_parse`; native Blackwell ELF/constant/shared-window/BRA/WARPSYNC handling, compare-chain fusion, u4/s4 IMMA expansion to two u8/s8 ops |
| GPU daemon startup | `gpud: init_took_ms` ≈6.0–6.5 s; started first in the background profile |
| 2D / GPU scale | `g2dcheck` blt_phy/clean 4096/4096, scale corners 4/4 pixels 4096/4096 |
| Network | WiFi MT7925 DHCP/TCP/DNS/HTTP; gateway ping RTT 93–310 ms; live-SSH `scp` 4 MiB byte-exact: download ~1.3 MiB/s, upload 0.15–0.82 MiB/s (end-to-end SSH path, not isolated WiFi link rate) |
| NVMe | Samsung MZALC4T0HBL1-00B07, SMART 51 °C, media errors 0; `nvbench` 32 MiB sequential 1339–1581 MiB/s, 4 KiB 396–451 MiB/s (before 64 KiB PRP batching: 676/358 MiB/s) |
| USB / HDA / thermals | 5 xHCI controllers / 10 root ports in background profile; `hdachk` 15/15 configs; 7 ACPI zones 52–56 °C, guard 90/80 °C |

Full conditions and per-configuration numbers: `docs/benchmark/dgx-spark-step-by-step.md`
(Chinese: `.zh.md`); bring-up and diagnostics: `docs/debug-notes.{md,zh.md}`.

### Key platform facts

| Item | Value |
| --- | --- |
| Boot | ACPI-only UEFI (no usable device tree); kernel at `0x80080000`; `KERNEL_BASE=0x4000000000`, 16 KiB pages |
| CPU / RAM | 10× Cortex-X925 + 10× Cortex-A725 (20 cores); 128 GiB unified LPDDR5x |
| Interrupt / timer / UART | GICv3, ARM virtual timer PPI 27, 8250 MMIO32 at `0x16A00000` (921600 8N1) |
| Storage / PCIe | NVMe `0004:01:00.0`; 6 ECAM segments; ESP + ext4 root data |
| Network / GPU | MT7925 `14c3:7925`; GB10 `10de:2e12` at `000f:01:00.0`; RTL8127/CX-7 link-down or absent |
| Watchdog / ACPI devices | SBSA GWDT from GTDT; `NVDA2014` HDA, `NVDA8000`/`NVDA8001` xHCI, `NVDA8800` thermal, `_CPC` CPPC |
