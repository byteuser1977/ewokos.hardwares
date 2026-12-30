# Apple M4 MacBook Pro（14 英寸，Mac16,1 / J604AP / T8132）EwokOS 移植

本目录是 EwokOS 在 Apple M4 MacBook Pro（14 英寸，2024，`Mac16,1` / `J604AP` / `T8132`）上的板级移植，从 `hardwares/apple/m4`（Mac mini M4）基线派生。

## 状态

初始板级移植、直接 m1n1 启动链、rootfs/ESP 部署与显示回退修复均已完成；目标机可启动进入 EwokOS。当前内建屏通过 U-Boot/iBoot 固件 framebuffer 回退显示（支持 GOP 像素格式转换与 28 MiB framebuffer 映射）；MacBook Pro 专属内建面板 DCP、内建键盘/触控板、音频、电池/充电/合盖、USB-C/Thunderbolt 等驱动仍未移植。

## 目标机参数

| 项目 | 参数 |
|---|---|
| 机型标识 | `Mac16,1`，板卡标识 `J604AP` / `target-type = J604`，`board-id = 0x22`，ADT compatible `apple,j604` |
| SoC | Apple M4（T8132），10 核：4 性能核 + 6 能效核 |
| 内存 | 16 GiB 基线构建（更大内存配置需调整内核常量） |
| 存储 | 内置 NVMe（Apple ANS2），500.3 GB 级，4Kn（4096 B 逻辑块） |
| 显示 | 14.2" Liquid Retina XDR（3024×1964）+ HDMI + Thunderbolt DP；当前仅固件 framebuffer 回退路径可用 |
| 无线 | Wi-Fi 6E + BT 5.3，BCM4388C2 `guam` 模块；Wi-Fi 使用 `guam` 固件，蓝牙支持 `guam-a`/`guam-u` 双模块回退 |
| 接口 | 3× Thunderbolt 4（USB-C）、MagSafe 3、HDMI、3.5 mm、SDXC；无内置以太网 |
| 输入 | 内建背光键盘、Force Touch 触控板（未移植） |
| 固件 | Apple iBoot + ADT；第三系统经 APFS 启动 stub + m1n1/U-Boot EFI 链加载 |

## 文档

- [docs/partition-layout.md](docs/partition-layout.md)：分区布局、8 GiB rootfs 分区创建与 ext3 参数。
- [docs/bootloader-install.md](docs/bootloader-install.md)：直接安装 m1n1（无 Linux）流程（含默认启动盘图标与 m1n1 白色 Ewok logo 打标）。
- [docs/macos-install.md](docs/macos-install.md)：在 macOS 上构建、制作 rootfs 镜像、部署 ESP 与启动验证。
- [docs/firmware.md](docs/firmware.md)：Wi-Fi `guam`、蓝牙 `guam-a/guam-u`、设备树 BTBF 校准与 AVD 固件准备。
- [docs/driver-progress.md](docs/driver-progress.md)：驱动/子系统进度与 MacBook Pro 专属缺口。

## 目录结构

```text
docs/        安装、分区、固件与驱动进度文档
include/     平台共享头文件 apple_m4_platform.h（同 SoC 板型共用）
efi/         UEFI 启动器与 bootstrap 构建
               main.c      -> BOOTAA64.EFI
               Makefile    -> KERNEL.BIN + 16 MiB INITRAMFS.IMG
kernel/      EwokOS 内核（默认 10 核 SMP，16K 页）
system/      板级 BSP（libbsp、libagx、m4pglc）与用户态服务
               drivers/    安装到 /drivers/macbookpro.m4/
               etc/        启动 profile、kernel.conf、桌面配置
tools/m1n1-install/  直接 m1n1 安装、恢复、图标/logo 工具
```

## 构建（macOS）

前置工具：

```bash
git submodule update --init hardwares projects
xcode-select --install
brew install --cask gcc-aarch64-embedded
brew install e2fsprogs e2tools
export PATH="/opt/homebrew/opt/e2fsprogs/sbin:$PATH"
```

首次构建前按 [docs/firmware.md](docs/firmware.md) 准备 `hardwares/apple/macbookpro.m4/firmware/`（git 忽略）。不要把其他机器的 BTBF 校准文件拷入本机；校准必须从本机设备树属性 `bluetooth-taurus-calibration-bf` 提取。

```bash
make -C hardwares/apple/macbookpro.m4/kernel -j"$(sysctl -n hw.ncpu)"
make -C hardwares/apple/macbookpro.m4/system desktop_sys -j1
make -C projects/opengl HW=macbookpro.m4 ARCH=aarch64 -j1
make -C projects/imgui HW=macbookpro.m4 ARCH=aarch64 -j1
make -C hardwares/apple/macbookpro.m4/system desktop -j1
make -C hardwares/apple/macbookpro.m4/efi bundle
```

说明：

- `system` 目标需加 `-j1`，避免共享 `projects/llm` 库并发归档损坏 `libllmtok.a`。
- `system desktop` 会构建 Python/PyTorch/vLLM/SGLang 与桌面；`projects/Python/3.12/Makefile` 已兼容缺少 `libgcc_eh.a` 的裸金属工具链。
- 共享项目通过板级能力开关 `BOARD_KUDA_LIB_DIR`、`BOARD_KLLM_SHARED_OPS`、`BOARD_KLLM_GPU_LIBS`、`BOARD_LLM_GPU_LIBS` 适配 `HW=macbookpro.m4`，不在共享项目中增加板名分支。

## 更新与部署

直接 m1n1 第二引导步骤见 [docs/bootloader-install.md](docs/bootloader-install.md)，rootfs 与 ESP 部署见 [docs/macos-install.md](docs/macos-install.md)。板级工具位于 [tools/m1n1-install/](tools/m1n1-install/README.md)。

部署资产中默认包含新的透明背景启动盘图标 `tools/m1n1-install/ewokos_startup_disk.icns`；`prepare_j604_assets.py` 默认用 `docs/images/ewokos_boot_logo_inverted.png` 替换 m1n1 stage2 的 boot logo。

## 已验证事项

- 内核、EFI 启动器、系统库/驱动与桌面/推理栈离线构建通过；
- 目标机分区、APFS stub、ESP 写入、本地 `bless`、1TR `finish_1tr.sh`（`bputil -nc` + `kmutil configure-boot`）通过；
- 8 GiB ext3 rootfs 写入与哈希回读校验通过；
- 目标机已通过 m1n1/U-Boot EFI 启动 EwokOS（固件 framebuffer 回退显示）。

WiFi 凭据与设备个体校准数据不进入仓库。
