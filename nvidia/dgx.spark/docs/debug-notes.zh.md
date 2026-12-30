# DGX Spark (GB10) 移植与调试记录

本文件记录板级 bring-up / 调试运维要点。构建、部署与回归入口见
`../README.md`；完整分步流程与实测性能基线见主仓库
`docs/benchmark/dgx-spark-step-by-step.zh.md`（英文版 `.md`）。

## 启动链与时序

1. 用 `tools/install-esp.sh <esp>` 安装 bundle 后，从固件引导项或 UEFI
   Shell 启动 `\EFI\ewokos\BOOTAA64.EFI`：
   - UEFI Shell：`fs0:\EFI\ewokos\BOOTAA64.EFI`
   - 或为 `\EFI\ewokos\BOOTAA64.EFI` 添加固件引导项。
2. `BOOTAA64.EFI` 先武装 UEFI Boot Services 看门狗（120 s），接管 GOP
   线性帧缓冲（如有），解析 ACPI（APIC/GTDT/SPCR/MCFG/IORT/PPTT/DBG2/DSDT），
   提取 20 个 MPIDR 与 SBSA GWDT 帧，加载 `KERNEL.BIN` + `ROOTFS.IMG` 后跳转
   `0x80080000`。
3. 内核 `.init` 在清 BSS 前映射 GWDT 帧并以 120 s 启动超时武装硬件看门狗；
   完整内核继续解析 ACPI、映射 GIC/WDT/ECAM/帧缓冲、扫描 16 个 ECAM 段
   （每段前两条总线）、经 PSCI 启动 20 核并加载 `/sbin/init`。
4. `rootfs = self` 使用 `/etc/init.ramfs.rd`：仅控制台基础守护、session、
   日志守护与看门狗在启动关键路径；显示、网络、存储、蓝牙、热管理服务及
   回归/基准套件由后台 `/etc/init.ramfs.bg.rd` 启动，使救援 shell 与看门狗
   接管尽早完成。`boot-watchdog` 只有在 `/dev/tty0` 与 `/bin/session` 就绪后
   才接管 GWDT 喂狗（30 s 超时、10 s 喂狗、配置内 3600 s 生命周期）。

控制台：8250 兼容 UART 位于 `0x16A00000`（921600 8N1，ACPI SPCR/DBG2），
但整机外壳无外露物理接口；内核输出同步镜像到 GOP 帧缓冲。本机无可用设备树
（纯 ACPI 启动）。

## 日志与取证

- `\EFI\ewokos\LOADER.LOG`：UEFI loader 控制台，每次启动覆盖；通过
  SimpleFileSystem 写入，致命路径在 `ResetSystem(Cold)` 前也会落盘。
- `\EFI\ewokos\SPARK.LOG`：1 MiB 预分配文件（`install-esp.sh` 只首次创建，
  升级不截断），含 `SPKLOG01` 头和 15 个轮转的 66048 字节 `SPKSLOT1` 槽。
  loader 把 FAT32 簇链 LBAs、ESP 分区边界与启动 namespace 写入 bootinfo；
  内核轮询 NVMe 写入器校验后只写这些数据簇，绝不写 FAT 元数据或簇外区域。
- 启动早期兜底：loader 在物理地址 `0xF0000000` 预留 128 KiB 诊断段；
  `arch_early_log_dump` 与阶段钩子把早期日志环写入该段并刷 PoC，下一次启动
  loader 命中魔数后转存为 `PREVLOG*.TXT`。
- 离线读取/解码（在恢复环境挂载 ESP 后执行）：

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

## 安装与恢复

- 安装：先 `make -C hardwares/nvidia/dgx.spark/efi dist`，再
  `sudo hardwares/nvidia/dgx.spark/tools/install-esp.sh <esp>`。脚本只写
  `<esp>/EFI/ewokos/{BOOTAA64.EFI,KERNEL.BIN,ROOTFS.IMG}`（`.new` 后原子
  rename），并首次预分配 `SPARK.LOG` / `LOADER.LOG`。
- **引导项规则**：更新启动介质时保留恢复路径（UEFI Shell 或可移动启动介质）。
  任何看门狗/PSCI 复位都会回到固件默认引导路径；升级后复查固件引导项，
  若镜像未到救援 shell 就失败，可由恢复介质重新安装。
- 卸载：删除 `<esp>/EFI/ewokos`。
- EwokOS 内部若 profile/init 失败会落到 `/dev/tty0` 救援 shell；
  `rootfs = self` 不写数据分区。

## 失败判障点与坑

- **`loading init failed` / `switchroot failed`**：先看 `LOADER.LOG` 的
  bundle 路径；确认打包时 `KERNEL.BIN`、`ROOTFS.IMG` 与
  `firmware/gsp_ga10x.bin` 齐全，且 ESP 是原子安装。
- **看门狗复位循环**：userspace 启动前失败的引导项会反复复位；先通过恢复
  介质或 UEFI Shell 验证 bundle，再更新引导项。
- **持久日志被禁用**（`dgx: plog: ...`）：loader 未能解析 FAT32 簇链、ESP
  偏移超过 2 TiB、启动 namespace 非 512 字节逻辑块，或 ECAM 扫描到多个
  NVMe 控制器。此时控制台仍可用。
- **ECAM 扫描**：每个 MCFG 段只映射前两条总线（总线 0 根端口、总线 1
  端点）；更深层级需要扩大映射槽。NVMe/PCI 设备缺失通常是根端口链路未
  建立，而非扫描问题（用 `dgx: nvme count=` 与 `dgx: nvme bar=` 判定）。
- **RTL8127 有线网卡**：根端口 `0007:00:00.0` 报告 `2.5GT/s x1`、
  `DLActive-`、`PresDet-`，端点设备缺席；ACPI 未提供 RP0 电源/复位方法，
  NVDA9221 pinctrl 只有通用 GPIO 名。需物理断电重启后再验证
  `rtl8127probe`/`ethd`；默认 profile 不启动 `ethd`。`ethd` 与
  `rtl8127probe` 现从内核 PCIe 扫描结果（`dgx_spark_ext_t.nic`）解析
  RTL8127 的 segment/BDF，不再写死 `0007:01:00.0`。
- **蓝牙首次初始化**：`bluetooth init transport_failed` 后跟
  `retry_scheduled` 是 MT7925 固件下载期间的正常首次失败；成功标志是
  `btusbd: acpi NVDA8000:5 ...` / `btusbd: connected port3` /
  `btusbd: ready 13d3:3630`。
- **WLAN 详细日志**：逐帧 `brcm_dbg` 日志默认关闭（`brcm_log_debug = 0`），避免
  网络流量刷满日志环/控制台；驱动调试时需要时在 `utils/log.h` 中开启。
- **WiFi 凭据**：仓库内 `system/drivers/wlan/network.json` 为空模板；构建时
  用 `WLAN_CFG=<本地 json>` 传入真实配置，切勿提交真实口令。
- **`sshd: client failed at do_key_exchange: peer closed`** 是 `netchk`
  探测本地 TCP banner 后的正常日志噪声。
- **GPU/GSP 固件**：`gsp_ga10x.bin` 为 NVIDIA 专有固件，不入库；版本与
  厂商驱动包不匹配会导致 SEC2/GSP-RM 引导失败。
- **显示与无头板**：无头板 bootinfo 的 `fb=0x0`，走无头 RAM 帧缓冲路径；
  DCE/DRM modeset 未实现，且无物理接口可验证。
- **构建树**：`system/build_aarch64/dgx.spark/` 是共享 SDK；
  `hardwares/nvidia/dgx.spark/system/build_aarch64/` 是 `final` 暂存树，
  供 `efi/Makefile` 打包。不要手改或绕过 `system/Makefile` / `build.sh`
  直接从暂存树打包。
- **RTL8127 槽位电源/复位**：ACPI 根端口状态为空（`LnkSta 2.5GT/s x1`、
  `DLActive-`、`PresDet-`、`CommClk-`），无端点和电源/复位方法，属于固件/
  硬件电源时钟阻塞而非驱动缺口。
- **WLAN 初始化 / AP 扫描**：MT7925 固件 patch semaphore 在 MCU 超时时最多
  重试 3 次，避免与 GPU 初始化并发时偶发 `mcu init failed -1`；扫描表上限
  提升到 64 项，避免双频扫描在 32 项处截断并丢弃 5GHz AP。成功连接日志为
  `mt: connecting M ch=40 bw=2 band=1`。
- **ACPI 平台资源发现**：loader 通过 FADT 的 `DSDT`/`X_DSDT` 指针复制 DSDT
  （DSDT 不在 XSDT 表中）。由于 bootinfo 页后续会被复用，内核
  `dgx_acpi_parse()` 在启动早期把 DSDT 复制到持久缓冲区。
  `SYS_PLATFORM_CTL` 的 `DGX_PLATFORM_ACPI_FIND` / `DGX_PLATFORM_ACPI_ENUM`
  按 `_HID`/`_UID` 解析设备并读取 `_CRS` 中的 `Memory32Fixed`/
  `ExtendedInterrupt`（支持 Method `_CRS` 返回命名 Buffer 资源模板）；
  `DGX_PLATFORM_ACPI_CPPC` 返回首个 `_CPC` SystemMemory GenericRegister 页基址。
  HDA（`NVDA2014` UID 0）、外部 xHCI（`NVDA8000`/`NVDA8001`）、内部蓝牙
  xHCI（`NVDA8000` UID 5）、热管理（`NVDA8800`）与 CPPC 均从 ACPI 获取参数，
  不再写死物理地址；日志有 `hdad: acpi base=...`、`dgx usb: acpi ...`、
  `btusbd: acpi ...`、`tempd: mapped ...`。
- **USB 主机栈**：`bsp_usb.c` + polled `xhci.c` 从 ACPI 枚举外部
  `NVDA8000`/`NVDA8001` 控制器（USB0–4，5 个控制器 / 10 个 root port），
  通过共享 `usbhostd` 挂载 `/dev/usb0`；内部 `NVDA8000` UID 5 由 `btusbd`
  负责。xHCI DMA 池扩大到 2 MiB，为 5 个控制器各 36 个 scratchpad 页留足空间。
  `btusbd` 同样从 ACPI 查找控制器并扫描 root port 自动选中已连接设备，
  不再写死 MMIO 地址、端口或 VID/PID。MSC bulk-only 传输接入
  `usbfat32fsd`，`/mnt/udisk0` 由 `device_run` 按需创建，busy 判断查 VFS
  挂载表而非路径是否存在。
- **HDA 音频**：`hdad` 从 ACPI `NVDA2014` UID 0 获取 MMIO 基址/大小/IRQ
  （`hdad: acpi base=...`），启动时查询 converter `AC_PAR_PCM/STREAM` 与
  widget caps（`pcm=0x000e07f0`、`fmt=0x5`、`wcap=0x000062b1`），对不支持
  位深/速率/声道返回 `hw=-1`；`close` 会先排空队列再停流。`hdaprobe`
  解析同一 ACPI 资源，保存/恢复 CORB/RIRB 并只观察运行中的 `hdad` 流；
  默认 profile 中 `hdachk` 先于 `hdaprobe` 运行。
- **热管理 / CPPC**：`tempd`、`cpufreqd` 从 ACPI `NVDA8800` `_CRS` 的 4 个
  Memory32Fixed 范围内按所需寄存器跨度（0x1000 字节）选中热寄存器页；
  `cpufreq`/`freqchk`/`cpufreqd` 从首个 `_CPC` 包的 GenericRegister 地址
  得到 CPPC 基址（GB10 为 `0x051cc000`），不再写死热管理/CPPC 物理地址。
- **SSH 命令退出码**：`sshd` 与 `wavplayer` 已透传子进程退出状态，SSH 远程可区分成功 `rc=0` 与被 codec 能力拒绝的 `rc=1`。

- **GPU 系统内存池 / LLM 内存**：`/dev/gpu` 映射 3.75 GiB 连续池
  （`0x400000000`，4 KiB SMMU 页），空闲块通过 free-list 按 4 KiB 复用，
  不再按 2 MiB 对齐只增不减。此前每个上下文 512 MiB slab + 对齐 bump 会
  泄漏池空间并刷出 `[gpud] pool exhausted need=4096`；修复后 llama LLM
  selftest（F32 + 量化、短序列 + 长序列、KV 复用）输出
  `selftest: 124 passed, 0 failed`，回归日志中不再出现 pool exhausted。
- **LLM/KLLM 串行化**：gpud 只有一条计算通道，`llmchk` 与 `kllmchk`
  不能并发；`llmchk` 退出时写 `/tmp/llmchk.done`，`kllmchk` 等该文件出现
  后再运行 `kllm backendtest`，保证 `clprobe: prog=0` 稳定。
- **KLLM NVFP4 解码（2026-12-28 已确认）**：针对精确 Llama 形状（embd
  2048、ff 8192、32/8 头 × 64）的快速路径使用 OMMA FFN/down
  （`nvfp4_decode_ffn_q` n_tiles=2、`nvfp4_decode_down_q`）、快速
  `nvfp4_dec_addnorm_q`、OMMA QKV + `nvfp4_dec_norm_q`、标量 O
  （`nvfp4_gemv_r4s4b`）与常规 `attention_decode_gqa3`；旧路径保留为回退。
  `llama1b_nvfp4` 实测 3.16 ms/token（316.56 tok/s），此前为 3.94 ms/token；
  prefill5（约 5.6–6.2 ms）无变化。
- **KLLM 设备指针标记**：KLLM 的 host/device 指针区分改用 bit 62，
  bit 63 保留给 GB10 `/dev/gpu` 编码缓冲区（`0x8000000000000000 |
  id<<32 | offset`）。若 KLLM 屏蔽 bit 63，会把编码 tag 去掉，导致
  `kuMemcpyHtoD` 报 `invalid argument`。
- **GB10 上的 KUDACC（原生 sm_121a 后端）**：`KUDACC_TENSOR=1
  KUDACC_DIV_SHFL=1 kudacc --target dgx.spark -cubin -O3 --use_fast_math
  --expect projects/kuda/scripts/ops_all.dgx.tensor.kernels \
  -o ops.dgx.cubin projects/kuda/scripts/ops_all.cu` 由内置
  `kudacc-nv --arch sm_121a` 直接产出 sm_121a cubin，不再依赖宿主 `nvcc`；
  96 个 kernel（100 个 kernel 中仅实验性 `tiled_gemm`/`wmma_gemm`/
  `tf32rate_gemm` 与 opt-in `q4k_gemvc8r2` 按 ledger 声明 decline）由共享
  `cubin_parse` 解析。原生路径实现 Blackwell ELF 元数据（`.nv.compat`、
  sm_121a `.note.nv.tkinfo`/e_flags）、`LDC`/`LDCU` 常量加载、共享窗口
  `S2UR`/`UMOV`/`ULEA` + `LEA` 基址、拆分 `BRA` 偏移与 `WARPSYNC.ALL`+
  `BAR` 控制；sm≥100 关闭 `emit_lex_select` 的 4 周期谓词融合（Blackwell 上
  需完整的 13 周期比较链，否则 argmax/tie-break 会选错线程）。sm_121a 没有
  `IMMA.16864.U4.S4`（原始编码会被 nvdisasm 标为 INVALID 并使通道挂死），
  后端按 ptxas 的方式把 u4/s4 展开为两条 `IMMA.16832.U8.S8`（低/高 nibble
  分别扩展为 u8/s8 字节后再求和）。`kllm_ops.dgx.cubin` 也由同一原生后端
  生成：123 个 emit kernel，1 个注册 decline。
