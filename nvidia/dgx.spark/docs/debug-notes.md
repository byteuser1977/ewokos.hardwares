# DGX Spark (GB10) bring-up and debug notes

Operational notes for the board port.  Build, deployment and regression
entry points are in `../README.md`; the full step-by-step flow and measured
performance baseline are in `docs/benchmark/dgx-spark-step-by-step.md`
(Chinese: `.zh.md`).

## Boot chain and timing

1. Install the bundle with `tools/install-esp.sh <esp>` and boot
   `\EFI\ewokos\BOOTAA64.EFI` from a firmware boot entry or the UEFI shell:
   - UEFI shell: `fs0:\EFI\ewokos\BOOTAA64.EFI`
   - or add a firmware boot entry for `\EFI\ewokos\BOOTAA64.EFI`.
2. `BOOTAA64.EFI` arms the UEFI Boot Services watchdog (120 s), adopts the
   GOP framebuffer if present, parses ACPI (APIC/GTDT/SPCR/MCFG/IORT/PPTT/
   DBG2/DSDT), extracts the 20 MPIDRs and SBSA GWDT frames, loads
   `KERNEL.BIN` + `ROOTFS.IMG`, then jumps to `0x80080000`.
3. Kernel `.init` maps the GWDT frames and arms the hardware watchdog with a
   120 s boot timeout before clearing BSS.  The full kernel then parses ACPI,
   maps GIC/WDT/ECAM/framebuffer, scans the 16 ECAM segments (first two buses
   each), brings up 20 cores via PSCI, and loads `/sbin/init`.
4. `rootfs = self` runs `/etc/init.ramfs.rd`: only console-essential daemons,
   session, log guard and watchdog run on the boot critical path; display,
   network, storage, BT and thermal services plus the regression/bench suite
   run from `/etc/init.ramfs.bg.rd` in the background, so the rescue shell and
   watchdog takeover happen as early as possible.  `boot-watchdog` takes over
   GWDT petting only after `/dev/tty0` and `/bin/session` exist (30 s timeout,
   10 s pet, 3600 s profile lifetime).

Console: the 8250-compatible UART is at `0x16A00000` (921600 8N1, ACPI
SPCR/DBG2) but has no externally accessible connector on the chassis; all
kernel output is mirrored to the GOP framebuffer.  There is no usable
device tree (ACPI-only boot).

## Logs and evidence

- `\EFI\ewokos\LOADER.LOG` — UEFI loader console, overwritten every boot;
  written through SimpleFileSystem including fatal paths before
  `ResetSystem(Cold)`.
- `\EFI\ewokos\SPARK.LOG` — 1 MiB preallocated file (never truncated by
  `install-esp.sh`) with a `SPKLOG01` header and 15 rotating `SPKSLOT1` slots
  of 66048 bytes.  The loader publishes the file's FAT32 cluster LBAs plus
  ESP partition bounds and boot namespace in bootinfo; the kernel's polled
  NVMe writer validates everything and never writes FAT metadata or outside
  those clusters.
- Scratch diagnostic fallback: the loader reserves a 128 KiB diagnostic
  segment at physical `0xF0000000`; `arch_early_log_dump` / stage hooks copy
  the early log ring there and the next boot dumps it as `PREVLOG*.TXT`.
- Offline read/decode (run from a recovery environment with the ESP mounted):

```sh
mkdir -p hardwares/nvidia/dgx.spark/build
python3 hardwares/nvidia/dgx.spark/tools/read-log.py \
    <esp>/EFI/ewokos/SPARK.LOG > hardwares/nvidia/dgx.spark/build/SPARK.txt
python3 hardwares/nvidia/dgx.spark/tools/read-log.py \
    <esp>/EFI/ewokos/SPARK.LOG --all
cat <esp>/EFI/ewokos/LOADER.LOG
python3 hardwares/nvidia/dgx.spark/tools/check-boot-log.py \
    hardwares/nvidia/dgx.spark/build/SPARK.txt
```

## Install and recovery

- Install: `sudo hardwares/nvidia/dgx.spark/tools/install-esp.sh <esp>`
  after `make -C hardwares/nvidia/dgx.spark/efi dist`.  It writes only
  `<esp>/EFI/ewokos/{BOOTAA64.EFI,KERNEL.BIN,ROOTFS.IMG}` via `.new` +
  rename and preallocates `SPARK.LOG`/`LOADER.LOG` once.
- **Boot-entry rule:** keep a recovery boot path (UEFI shell or removable boot
  media) available when updating the boot media.  Every watchdog/PSCI reset
  returns the board to the firmware default boot path; verify the installed
  boot entry after updates and keep recovery media reachable if the image
  fails before the rescue shell.
- Remove the bundle by deleting `<esp>/EFI/ewokos`.
- Within EwokOS, a profile/init failure falls through to the rescue shell on
  `/dev/tty0`; `rootfs = self` avoids any write to a data partition.

## Failure points and pitfalls

- **`loading init failed` / `switchroot failed`**: check `LOADER.LOG` first
  for the bundle paths; confirm `KERNEL.BIN`, `ROOTFS.IMG` and
  `firmware/gsp_ga10x.bin` were present at packaging time and the ESP was
  installed atomically.
- **Watchdog reset loops**: a boot entry that fails before userspace can reset
  repeatedly.  Validate the bundle from recovery media or the UEFI shell and
  update the boot entry only after the payload is verified.
- **Persistent log disabled** (`dgx: plog: ...`): loader could not parse the
  FAT32 `SPARK.LOG` chain, the ESP has >2 TiB offsets, the namespace is not
  512-byte LBA, or more than one NVMe controller was seen on the scanned
  ECAM buses.  Console output remains the fallback.
- **ECAM scan**: only the first two buses of each MCFG segment are mapped
  (root port on bus 0, endpoint on bus 1); deeper hierarchies need a larger
  mapping slot.  A missing NVMe/PCI device usually means the root port link
  is down, not a scan bug (`dgx: nvme count=` / `dgx: nvme bar=` lines prove
  the hit).
- **RTL8127 wired NIC**: root port `0007:00:00.0` reports `2.5GT/s x1`,
  `DLActive-`, `PresDet-` and the endpoint is absent; ACPI exposes no RP0
  power/reset method and the NVDA9221 pinctrl names only generic GPIOs.  The
  link needs a physical power cycle before `rtl8127probe`/`ethd` can be
  re-verified; `ethd` is kept out of the default profile.  Both `ethd` and
  `rtl8127probe` resolve the RTL8127 segment/BDF from the kernel PCIe scan
  (`dgx_spark_ext_t.nic`) instead of hardcoding `0007:01:00.0`.
- **Bluetooth first init**: `bluetooth init transport_failed` followed by
  `retry_scheduled` is the normal first attempt while the MT7925 firmware
  download settles; the controller/connected port are discovered from ACPI
  (`btusbd: acpi NVDA8000:5 ...` / `btusbd: connected port3`) and success is
  marked by `btusbd: ready 13d3:3630`.
- **WLAN verbose logs**: per-frame `brcm_dbg` logs are disabled by default
  (`brcm_log_debug = 0`) to keep the log ring/console free under network
  traffic; enable it for driver debugging (`utils/log.h`).
- **WiFi credentials**: `system/drivers/wlan/network.json` in the tree is an
  empty template; pass `WLAN_CFG=<local json>` at build time.  Do not commit
  real credentials.
- **`sshd: client failed at do_key_exchange: peer closed` lines** are expected
  probe noise from `netchk`'s local TCP banner check.
- **GPU/GSP firmware**: `gsp_ga10x.bin` is NVIDIA-proprietary and not
  committed.  Using a mismatched firmware version fails the SEC2/GSP-RM
  bring-up; use the version matching the vendor driver package.
- **Frame buffer / display**: headless boards report `fb=0x0` in bootinfo and
  fall back to the headless RAM framebuffer path; DCE/DRM modeset is not
  implemented and there is no connector to verify it.
- **Build tree**: `system/build_aarch64/dgx.spark/` is the shared SDK and
  `system/build_aarch64/` (board-local) is the `final` staging tree consumed
  by `efi/Makefile`.  Do not edit or package from the staging tree by hand;
  build through `system/Makefile` / `build.sh`.
- **RTL8127 slot power/reset**: ACPI root port reports the same empty state
  (`LnkSta 2.5GT/s x1`, `DLActive-`, `PresDet-`, `CommClk-`) with no endpoint
  and no powers/reset method; treat it as a firmware/hardware power-clock
  blocker, not a driver gap.
- **WLAN bring-up / AP scan**: MT7925 firmware patch-semaphore requests
  retry up to 3 times on MCU timeout (avoids rare `mcu init failed -1` under
  concurrent GPU bring-up).  The scan table was raised to 64 entries so
  dual-band scans are not truncated at 32 and the 5 GHz AP is preferred.
  Successful connection is logged as `mt: connecting M ch=40 bw=2 band=1`.
- **ACPI platform resource discovery**: the loader copies DSDT (located via
  the FADT `DSDT`/`X_DSDT` pointer, not listed in XSDT) into bootinfo.  The
  bootinfo page is reused later, so `dgx_acpi_parse()` copies DSDT into a
  persistent kernel buffer at boot.  `SYS_PLATFORM_CTL` ops
  `DGX_PLATFORM_ACPI_FIND` / `DGX_PLATFORM_ACPI_ENUM` resolve devices by
  `_HID`/`_UID` and parse `_CRS` `Memory32Fixed`/`ExtendedInterrupt`
  descriptors (including method `_CRS` returning a named buffer template).
  `DGX_PLATFORM_ACPI_CPPC` returns the first `_CPC` SystemMemory
  GenericRegister page base.  HDA (`NVDA2014` UID 0), external xHCI
  (`NVDA8000`/`NVDA8001`), internal BT xHCI (`NVDA8000` UID 5), thermal
  (`NVDA8800`) and CPPC use these resources instead of build-time addresses;
  lookup logs include `hdad: acpi base=...`, `dgx usb: acpi ...`,
  `btusbd: acpi ...`, `tempd: mapped ...`.
- **USB host stack**: `bsp_usb.c` + polled `xhci.c` discover external
  `NVDA8000`/`NVDA8001` controllers from ACPI (USB0–4; 5 controllers, 10
  root ports) and expose them through shared `usbhostd` on `/dev/usb0`;
  internal `NVDA8000` UID 5 is left to `btusbd`.  The xHCI DMA pool is 2 MiB
  so all five controllers can allocate their 36 scratchpad pages each.
  `btusbd` also discovers its controller from ACPI and scans root ports for
  the connected Bluetooth device instead of hardcoding the MMIO address,
  port or VID/PID.  MSC bulk-only transport is wired to `usbfat32fsd`;
  `/mnt/udisk0` is created on demand by `device_run` and mounting is gated by
  a VFS mount-table lookup (not path existence).
- **HDA audio**: `hdad` discovers its MMIO base/size/IRQ from ACPI
  `NVDA2014` UID 0 (`hdad: acpi base=...`), queries converter
  `AC_PAR_PCM/STREAM` and widget caps at startup (`pcm=0x000e07f0`, `fmt=0x5`,
  `wcap=0x000062b1`) and rejects unsupported depth/rate/channel requests
  (`hw=-1`); `close` drains queued audio before stopping.  `hdaprobe` resolves
  the same ACPI range, saves/restores CORB/RIRB and observes a live `hdad`
  stream instead of resetting it; run `hdachk` before `hdaprobe`.
- **Thermal / CPPC**: `tempd`, `cpufreqd` get the thermal register range from
  ACPI `NVDA8800` `_CRS` (four Memory32Fixed ranges; the 0x1000-byte range is
  selected by required register span), and `cpufreq`/`freqchk`/`cpufreqd`
  get the CPPC base from the first `_CPC` package's GenericRegister address
  (`0x051cc000` on GB10).  No thermal/CPPC physical address is hardcoded.
- **SSH command exit status**: `sshd` and `wavplayer` now propagate child
  exit status (`PASS`/rejection from `wavplayer` is visible as `rc=0`/`rc=1`
  over SSH).

- **GPU sysmem pool / LLM memory**: `/dev/gpu` maps a 3.75 GiB contiguous
  pool (`0x400000000`, 4 KiB SMMU pages) and its allocator reuses freed 4 KiB
  blocks through a free list instead of bumping with 2 MiB alignment.  The
  earlier 512 MiB slab-per-context + aligned bump leaked pool space and
  flooded `[gpud] pool exhausted need=4096`; with reuse the llama LLM selftest
  (F32 + quantized, short + long sequence, KV reuse) logs
  `selftest: 124 passed, 0 failed` and the pool-exhausted line does not appear.
- **LLM/KLLM serialization**: gpud exposes one compute channel, so `llmchk`
  and `kllmchk` must not overlap.  `llmchk` writes `/tmp/llmchk.done` on exit
  and `kllmchk` waits for it before running `kllm backendtest`, keeping
  `clprobe: prog=0` deterministic.
- **KLLM NVFP4 decode (confirmed 2026-12-28)**: the fast path for the exact
  Llama shape (embd 2048, ff 8192, 32/8 heads × 64) runs OMMA FFN/down with
  `nvfp4_decode_ffn_q` (n_tiles=2), `nvfp4_decode_down_q`, fast
  `nvfp4_dec_addnorm_q`, OMMA QKV + `nvfp4_dec_norm_q`, scalar O via
  `nvfp4_gemv_r4s4b`, and the normal `attention_decode_gqa3`; the old path
  remains the fallback.  On `llama1b_nvfp4` this measured 3.16 ms/token
  (316.56 tok/s) vs 3.94 ms/token before; prefill5 (~5.6–6.2 ms) is unchanged.
- **KLLM device pointer tag**: KLLM tags host-visible device pointers with
  bit 62; bit 63 is reserved for the GB10 `/dev/gpu` encoded-buffer ID
  (`0x8000000000000000 | id<<32 | offset`).  Masking bit 63 in KLLM stripped
  the encoded tag and made `kuMemcpyHtoD` fail with `invalid argument`.
- **KUDACC on GB10 (native sm_121a backend)**: `KUDACC_TENSOR=1
  KUDACC_DIV_SHFL=1 kudacc --target dgx.spark -cubin -O3 --use_fast_math
  --expect projects/kuda/scripts/ops_all.dgx.tensor.kernels \
  -o ops.dgx.cubin projects/kuda/scripts/ops_all.cu` emits the sm_121a cubin
  directly through the in-tree `kudacc-nv --arch sm_121a` (no host `nvcc`):
  96 kernels (only experimental `tiled_gemm`/`wmma_gemm`/`tf32rate_gemm` and
  opt-in `q4k_gemvc8r2` are registered declines in the ledger), parsed by the
  shared `cubin_parse`. The native path implements Blackwell ELF metadata
  (`.nv.compat`, sm_121a `.note.nv.tkinfo`/e_flags), `LDC`/`LDCU` constant
  loads, uniform-GPR shared-window addressing (`S2UR`/`UMOV`/`ULEA` + `LEA`),
  split `BRA` offsets, and `WARPSYNC.ALL`+`BAR` sequencing; sm>=100 disables
  the `emit_lex_select` 4-cycle predicate fusion (Blackwell needs the full
  13-cycle compare chain, otherwise argmax/tie-break reductions pick the wrong
  thread). sm_121a has no SASS `IMMA.16864.U4.S4` (raw encodings decode as
  INVALID/6/4/5 and wedge the channel), so the backend expands u4/s4 into two
  `IMMA.16832.U8.S8` operations with the low/high nibbles expanded to u8/s8
  bytes and summed, matching ptxas. `kllm_ops.dgx.cubin` is generated by the
  same native backend: 123 emitted kernels, one registered decline.
