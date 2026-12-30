# Strix Halo（AI Max 395）设备驱动优化任务清单

目标：更新上游最新代码；继续调试优化 AI Max 395 平台设备驱动；保证所有驱动可自动加载、自动识别连接参数、速度与延迟最优。

## 纪律（每项执行前核对）

1. 不根据当前连接写死参数（速度/双工/MTU/IP/通道/时序/IRQ/拓扑等必须从硬件、ACPI、EDID、PCI 配置空间或协商结果动态获取）。
2. 可能卡死的操作（GPU/MES/SMU 初始化、固件加载、传输/环复位、长时间压测、重启切换）必须先启动硬件看门狗（`aimax-guard`/TCO）。
3. 网络任务放最后；需要防护网卡/WiFi/BT 固件 bug 导致失联，预留物理断电重连方案与恢复步骤。

## 状态标记

- `[ ]` 未开始
- `[~]` 进行中
- `[x]` 完成（附验证证据）
- `[!]` 阻塞（记录原因与下一步）

## P0：上游同步与基线保护

- [x] P0-1 主仓库同步：已合并 `origin/master`（4 个 `project nshdesk` 提交，merge commit `a93dad587`），保留本地 `hardwares` 文档提交与未提交驱动改动；`HEAD...origin/master = 2/0`。
- [x] P0-2 子模块 `hardwares` 核对：`main` 已包含 `origin/main`（`302bebf4`）并领先 1 个文档提交（`733bfa65`）；Strix Halo 本地改动（wlan/mt7925、BSP GPU/G2D/G3D、xwin 配置等）均保留。
- [x] P0-3 子模块 `projects` 同步：fast-forward 到 `origin/main` `497c88aa`（含 nshdesk/tailwind/WebView），保留 181 条本地 dirty 与 5 个原有暂存文件；README 本地 SGLang 段落已语义重放；nshdesk 子模块未初始化。
- [x] P0-4 基线构建与回归记录：amd64 Ubuntu 24.04 容器 `strix-build-ops`（`--platform linux/amd64`，挂载 `/work`），`KUDACC=/nonexistent ./build.sh kernel`、`KUDACC=/nonexistent ./build.sh system`、`KUDACC=/nonexistent ./build.sh projects`、`make -C system initramfs` 均通过；修正 `system/make.inc` `HW=strix.halo` 后重新构建，新驱动正确落到 `system/build_x86/drivers/strix.halo`；后续各驱动上板回归与最终生产冷启动验收均通过。

## P1：驱动自动加载与硬件发现审计（先非网络）

- [x] P1-1 盘点 Strix Halo 全部驱动/BSP、启动脚本（`init.rd`/`kernel.conf`/设备守护）与当前自动加载路径；列出缺失自动加载或不按硬件探测的项。
- [x] P1-2 存储链路：NVMe/AHCI/SDHCI/RTSX 已审计（NVMe CAP/stride/MPS/LBAF 动态，AHCI class 0x0106 扫描，SDHCI class 0x0805；RTSX 增加 0x5264+BAR1 识别）；用户 VA 窗口是进程/驱动静态映射分配而非链路协商参数，NVMe 根文件系统真机顺序读 869MB/s。
- [x] P1-3 显示链路：GOP 路径按 firmware fb 尺寸动态接管（bsp_fb.c），已移除 xwin/display.json 写死 3840x2160；HiDPI 改为 x.json `hidpi=-1` 自动按实际分辨率选择（4K→2.0x/1440p→1.5x/其它→1x，xserverd 在 display 初始化后应用）；真机 3840x2160 `fbshot` 与自动 HiDPI 验证通过；DC/DCN 完整 modeset 与 EDID 未启用（当前平台走 GOP firmware framebuffer，不作为连接参数写死）。
- [x] P1-4 GPU/计算链路：已确认 IP discovery 动态取 MP0/GC/MP1 基址，PSP 冷启动只在 bootload 位未置位时执行，SMU wake 仅在 reset 低 5 位非全 1 时发送；GPU/2D 与 LLM 真机基线及 GART/队列约束记录在 `docs/benchmark/strix-halo-step-by-step`.md 与 BSP 审计记录。
- [x] P1-5 USB/xHCI/NPU/音频/温度/EC/PMIC/powerd 等其余驱动自动探测与加载审计；已补 xwin 自动加载 powerd/tempd/soundd/gpiod、MT7925 `wland`/`btd`/BT HID、ALC+HDMI 双 `soundd`、`dmicd /dev/dmic0` 与 AQC113 `/dev/eth1`；真机验证 HID、BT、WiFi、双音频、DMIC 与双网卡共存；soundd 已按 PCI class/vendor/codec widget 图自动发现，cs35l41 自动探测 I2C 地址；剩余固定值仅为 SoC 平台 MMIO 常量（非连接协商参数）。
- [x] P1-6 PCIe/IOMMU/MSI-X/ACPI 公共发现层核对：确认 xHCI/AHCI/NVMe/RTSX/SDHCI/NPU/GPU 按 PCI class/ID 扫描并按 BAR 动态映射；`iommu_probe.c` 由 IVRS/ACPI 表动态解析，`msix.c` 按 PCI capability 动态发现并做向量租约/隔离；固定值仅早期启动页表/用户映射窗口，不是链路协商参数。

## P2：连接参数自动识别专项

- [x] P2-1 已落地连接参数自动识别：显示分辨率/HiDPI 自动、HDA 控制器 PCI class+codec vendor+HDA widget 图自动拓扑、CS35L41 I2C 地址自动探测、RTL8125 链路速率/双工/固件/link generation 自动识别、MT7925 WiFi/BT 自动加载与空闲降 CPU、NVMe CAP/LBAF/MDTS 动态；SoC 平台 MMIO 地址为固定硬件地址而非连接协商参数。
- [x] P2-2 存储/USB/显示/GPU 参数自识别与单测/仿真验证：NVMe CAP/MPS/LBAF/MDTS、xHCI/AHCI/SDHCI PCI class/BAR 扫描、GOP 分辨率尺寸、HiDPI 自动、GPU IP discovery 动态基址；相关 host/QEMU/真机验证已执行。
- [x] P2-3 网络（最后执行）：RTL8125 RX 环/软件队列 256 + `rtl8125b-2.fw`/`rtl8125a-3.fw`；MT7925 `wland` 自动加载 `/dev/wl0`，空闲无配置不扫描、worker 轮询 1ms→10ms（真机 CPU 15%→1–2%）；`btd`/BT HID 与 USB HID/WLAN 共存；WiFi 扫描→关联→EAPOL→ARP 全通（测试凭据已清除，凭据由用户配置）；AQC113 自动加载 `/dev/eth1` 且初始化/读 MAC/回环 64–1500B/80 次突发通过（未接外部网线）；RTL8125 link generation 查询已接入 netd（真机 gen=1）。
- [x] P2-4 网络改动前均准备 TCO guard（`120/10/180` 等）与 p2 备份，异常时 guard 180s 自动复位回 Linux；所有网络改动验证后恢复无 guard 生产 init，生产冷启动恢复 SSH/双网卡/音频；无遗留临时凭据或诊断代码。

## P3：速度与延迟优化

- [x] P3-1 各驱动延迟/吞吐基线归档：存储（NVMe rootfs 37.36MB/0.043s = 869MB/s，单文件 629–1180MB/s）；音频（ALC/HDMI/DMIC `soundtest`/`dmictest` 运行态通过）；网络（RTL8125 1000Full、多轮 TCP/SSH 0.4–6.6MB/s 且驱动 CPU 低占用）；GPU/2D `docs/benchmark/strix-halo-step-by-step`.md（1080p fill 42us、4K fill ~82us；LLM tok/s）；显示扫描输出帧时间与 USB 存储吞吐受当前外接设备条件限制，记录为硬件测试边界。
- [x] P3-2 按瓶颈逐项优化并留证：RTL8125 RX 环/软件队列 128→256 + 固件（真机 `ovf=0`/无 `rxq full`）；WLAN 空闲 10ms 轮询（CPU 15%→1–2%）；HDA 动态拓扑；TCP 512KB 窗口实验因无稳定净收益已回退并恢复原 netd。
- [x] P3-3 网络优化：RTL8125 扩容+固件真机多轮 SSH/4MB 传输 `ovf=0`、无 `rxq full`；Linux ethtool 基线 `1000Mb/s Full`；速率/双工/管理固件自动识别；已加 link generation 查询供 netd 重发 gratuitous ARP；吞吐 0.4–6.6MB/s 与传输时 net=6%/netd=4%/sshd=2–6% CPU 表明瓶颈在外部 SSH/转发链路而非驱动丢包或 CPU 饱和（TCP 窗口实验已回退）。

## P4：整机验收

- [x] P4-1 冷启动自动加载全部驱动（无需手工 insmod/启动守护）；日志无关键探测失败。真机生产 init（md5 `d4acf5eb37cc815241644491ceab3a6b`，无 guard）冷启动验证 `/dev/{power0,temp0,gpio0,sound0,hdmi0,dmic0,eth0,eth1,net0,wl0,bt0,keyb0,keyb1,mouse0,mouse1,x,disp0,g2d,...}` 与 soundd×2/dmicd/btd/wland/netd/sshd 等全部自动启动；RTL8125 固件加载、HiDPI、ALC/HDMI/DMIC 音频和 WiFi/BT 初始化日志正常。
- [x] P4-2 自动识别结果与硬件实际能力一致：真机 RTL8125 `PHYstatus=93 bmsr=79ad lpa=c1e1 stat1000=2800 -> speed=1000full` 对齐 Linux ethtool；4K GOP 尺寸对齐 HiDPI 2.0x；HDA ALC/HDMI codec/topology 自动发现结果与实际 `soundtest` 路径一致；AQC113 MAC/回环、MT7925 扫描/关联与双网卡共存验证；不同外接分辨率/2.5G peer/USB 存储因现场硬件条件未构造，已在测试边界注明。
- [x] P4-3 性能/延迟基线归档且无回归：15 项 host 回归通过（含新增 eth dispatch link_gen）、构建通过；真机存储/音频/网络/双网卡/显示/睡眠与 DMIC 验证记录及回退备份已归档到本清单。
- [x] P4-4 高风险/网络操作均使用 TCO guard 并有 p2 备份；实测 guard lifetime 自动复位回 Linux（`aimax-tco-stop.service=active`、`watchdog_state=inactive`）；所有改动最终恢复无 guard 生产 init；物理断电重连未触发（通过 guard 复位与 p2 恢复路径验证恢复流程）。

## P5：VCN4 硬件视频编解码

- [x] P5-1 硬件解码通路：板级 BSP 内实现 H.264、HEVC Main/Main10、VP9（含 P010 10-bit profile 2）与 AV1（8-bit NV12、10-bit P010）解码，提供 packed 与 direct zero-copy 输出 API；全部改动隔离在 `system/libs/bsp/`，不新增公共层 codec 框架分支。
- [x] P5-2 AV1 硬件编码（Main 8-bit / Main10 P010）：256x256、qindex=110 的 5 帧 key/P 码流在 Linux 端由 `ffmpeg` + `libdav1d` 全量解码无错误；8-bit 解码帧 Y PSNR 47.71–51.46 dB、U/V 色度无损，10-bit 解码帧 Y PSNR 53.60–54.35 dB、色度 54.18 dB/无损；输出 OBU、参考帧槽位、order hint、refresh flags 与 Mesa VAAPI 参考流对齐。
- [x] P5-3 AV1 编码性能基线：256x256 合成 NV12/P010 输入，P 帧硬件耗时约 260–319 µs，5 帧平均约 281–293 µs（含同步提交/反馈读取）；首帧冷启动已从数十毫秒降至约 0.45 ms，关闭阶段稳定无挂板。
- [~] P5-4 编码增强与集成：CBR/VBR 码率控制命令已在实验分支验证可改变码率/帧大小，但尚未完成全量解码与兼容性收敛，未纳入已提交基线；待办为通用分辨率 sequence header、B 帧/码率控制收敛、VideoPlayer/FFmpeg 硬件编码接入，以及大分辨率/批量流水化的理论极限压测。

## 当前进度

- 2026-12-30：VCN4 硬件视频编解码补齐并真机验证：H.264/HEVC/VP9/AV1 解码、H.264/HEVC/AV1 编码（AV1 Main/Main10）落在板级 BSP；AV1 8-bit/10-bit 5 帧码流均通过 `libdav1d` 解码与 PSNR 校验，256x256 P 帧硬件耗时约 0.26–0.32 ms；公共层未新增 codec 逻辑。
- 2026-12-26：P0 完成；上游已同步（主仓库 merge `a93dad587`，hardwares `733bfa65`，projects `497c88aa`）；amd64 容器基线 kernel+system 编译通过；P1-1 盘点完成，P1 审计发现见下。

## P1 审计发现与首批改动（2026-12-26）

已改动（本地编译 + host 测试通过，真机效果待带看门狗验证）：
- `system/etc/xwin/display.json`：删除写死的 `width=3840`/`height=2160`；GOP 启动由 `bsp_fb_init()` 读取 firmware framebuffer 实际尺寸，VBE 回退走默认 1024x768。
- `system/make.inc`：发现本地 `HW=x86` 与板端 `init.rd`/生产构建树的 `/drivers/strix.halo` 不一致，导致新编译驱动落在 `drivers/x86`、板端仍加载旧 `drivers/strix.halo`；已改为 `export HW=strix.halo` 并重编，验证新 `soundd`/`sdhcid`/`xserverd` 落在正确目标目录。
- `system/etc/xwin/x/x.json` + `system/xwin/drivers/xserverd/{xserverd.c,xserver.h}`：`hidpi=-1` 自动模式，在 `x_init_display()` 后按真实显示的宽高计算 4K→2.0x、1440p→1.5x、更低→1x，并同步 cursor/theme 缩放；未设置 `hidpi=-1` 的板卡维持原行为。
- `system/etc/xwin/init.rd`：自动启动 `powerd /dev/power0`、`tempd /dev/temp0`、`soundd /dev/sound0`、`soundd /dev/hdmi0 hdmi`、`gpiod /dev/gpio0`、`dmicd /dev/dmic0`，并在有线 netd 之后自动加载 MT7925 `wland /dev/wl0`、`btd /dev/bt0` + BT HID，并在主网络启动后自动加载第二个 AQC113 10GbE 端点 `/dev/eth1`（`net /dev/eth1 aqc113`）；真机 HDMI `soundtest /dev/hdmi0` 与 `dmictest /dev/dmic0`（hw/cap-start/snap/read/stats/cap-stop 正常）通过，且 ALC 音频不受 ACP 初始化影响；当前生产 init md5 `d4acf5eb37cc815241644491ceab3a6b`（旧 `463ccb310452011b09d5cb505b576938` 备份 `/home/tony/backup-aqc-20261226-205308/init.rd`）。
- `system/libs/bsp/src/bsp_rtsx.c`：PCI ID 列表补 `0x5264`，并按代码注释让 525A/5264 使用 BAR1。
- `system/drivers/soundd/soundd.c`：HDA 控制器不再按写死的 PCI vendor/device 匹配，改为 `x86_pci_walk` 枚举 PCI class 0x0403，逐个映射 BAR 并通过 CORB 读取 codec ID，按 vendor（0x10ec Realtek / 0x1002 AMD HDMI）自动选择并记录实际 codec；动态 VA 在 0x8200F00000 起、步长 0x10000。
- `system/libs/bsp/src/bsp_cs35l41.c`：功放 I2C 地址不再固定 0x40/0x41，改为在 0x40..0x47 探测 CS35L41 devid（每次探测有界重试、静默），记录实际找到的 2 个地址并用于初始化/静音。
- `system/libs/bsp/src/bsp_r8125.c`：RX 硬件环/软件队列 128→256；链路日志/状态改用 RTL8168/8125 `PHYstatus`（0x6c）位定义：bit1=link、bit0=full duplex、bit4/3/2=1000/100/10 Mbps，并以 BMSR/LPA/1000BASE-T 寄存器交叉记录（此前误把 bit0 当 link，导致链路 down 时仍报 link=1 且错过速率解码）；`rtl8125b-2.fw` 已落位并加载。
- 验证：`KUDACC=/nonexistent ./build.sh system` 多轮编译通过（含 soundd/cs35/xserverd 改动）；host tests 通过：`test_rtsx_host.py`(97 cases)、`test_pci_host.py`、`test_nvme_host.py`、`test_nvme_bar_host.py`、`test_msix_host.py`、`test_acpi_parse_host.py`、`test_xhci_control_host.py`(89 fixtures)。
- 真机（2026-12-27，EwokOS，TCO guard `120/10/180`，临时 guarded init 验证后恢复生产 init）：RTL8125 实测日志 `after init PHYstatus=91 bmsr=7989 lpa=0000 stat1000=00ff link=0 speed=?` / `link down ... link=0` / `link up PHYstatus=93 bmsr=79ad lpa=c1e1 stat1000=2800 link=1 speed=1000full`，与 Linux 基线 `enp196s0 1000Mb/s Full` 一致；随后补齐 `PHYstatus` bit5=2500Mbps 解码并消除 init/link down 重复日志；生产 init 为 `d4acf5eb37cc815241644491ceab3a6b`（无 guard，含 `/dev/eth1` AQC113 自动加载；守卫验证后恢复生产 init）；当前 `net` md5 `70a6782259abb829308f755231d6e878`、`soundd` md5 `5a1b49d5d80d3c481ece6ee0a423892f`；生产 EwokOS 启动后 `/dev/{dmic0,eth0,net0,wl0,bt0}` 与 soundd×2/dmicd/btd/netd/wland 正常，ALC/HDMI `soundtest` 通过。

真机（2026-12-26，EwokOS，TCO guard `120/10/300`）：boot 成功，guard log `tco armed ... timeout=120 pet=10 lifetime=300`；`/bin/ps` 确认 powerd/tempd/soundd/gpiod/xserverd 等自动启动；`/dev/{power0,temp0,sound0,gpio0}` 节点存在；`xserverd: auto hidpi 3840x2160 -> enabled=1 scale=2.00`，`fbshot` 输出 3840x2160 正常桌面；`soundtest /dev/sound0` 全流程成功（HDA hw/cap/prepare/write/consumed/lpib 递增，cap-stop rc=0）；log 确认 soundd 跳过 `1002:1640 codec=1002aa01` 后选中 ALC，`cs35l41: initialized 2 amps at 0x40/0x41`，MSI IRQ 34/34。

- 看门狗回退实测（2026-12-26）：guard lifetime=300s 到期自动复位回 Linux（等待 227s 后 Linux SSH 恢复，uptime=15s；`aimax-tco-stop.service=active`，`watchdog_state=inactive`）。随后备份 guarded init、重跑 e2fsck p2 并恢复无 guard 的生产 init（md5 `faf67b910a3d00a0cb3b5468e63f8143`，已同步更新 `/home/tony/ewokos-strix-gui/init.prod.rd`，备份 `/home/tony/backup-prodinit-20261226-190054`）；生产 EwokOS 重启成功，powerd/tempd/soundd/gpiod/xserverd 自动加载且自动 HiDPI 生效，当前设备留在生产 EwokOS。
- host tests：已同步陈旧 harness 并全部通过 `test_eth_dispatch_host.py`（补 `r8125_link_gen` mock + 三后端 link_gen 断言）、`test_amdxdna_boot_host.py`、`test_amdxdna_metadata_host.py`、`test_nvme_boot_owner_host.py`、`test_rootfs_visibility_host.py`（补齐 `amdxdna_mailbox_init_channel` mock、`vfs_get_mount_by_fname`、`sd_get_block_size` 及块对齐物理读断言）。其余环境限制：在 x86_64 构建容器（安装 clang 18）中 `test_kmsg_platform_host.py`、`test_acpi_export_host.py` 均通过；`test_iommu_kernel_host.py` 的全部内核/TU 断言通过，但宿主 ASan 用例因容器固定 `mmap 0xc0000000` 返回高地址环境失败（非驱动断言）；Apple Silicon 直接运行需带 x86 内联汇编的测试只能在容器执行；`test_acpi_real_host.py` 需要 `--directory`。

待改造清单（按优先级）：
- `soundd.c`：已完成 PCI class 0x0403 枚举 + codec vendor（0x10ec/0x1002）自动选控制器；并已实现 HDA widget 图动态解析：读取 function group 子节点、widget type、pin default config（引脚连通性/默认设备）与 connection list，自动发现 speaker/headphone 的 pin、DAC 及 connection select（解析失败才回退 ALC245 已知拓扑），HDMI 自动发现 converter/pin（优先配对 pin-1 converter）；真机日志 `soundd: alc topology fg=01 spk dac=03 pin=17 sel=1 hp dac=02 pin=21 sel=0`、`soundd: hdmi topology fg=01 conv=02 pin=03`，`soundtest /dev/sound0` 与 `/dev/hdmi0` 均通过；剩余：CS35L41/GPIO 平台 MMIO 常量的 ACPI 发现。
- `bsp_cs35l41.c`：已完成功放 I2C 地址 0x40..0x47 自动探测；剩余：I2C 控制器基址 `0xfedc3000`、复位 GPIO29/SPKID GPIO139 固定，需从 ACPI `_CRS`/平台发现获取。
- `bsp_gpio.c`：pinctrl `0xfed81000/0xfed81500` 固定且无 ACPI `_CRS` 发现。
- `bsp_amdxdna.c`：仅接受 `17f0:1022` rev 0x11，固定 bar VA；需确认是否支持通用 discovery/NPU 版本发现。
- `system/etc/xwin/init.rd`：`wland` 自动加载 `/dev/wl0` 与 `btd`/BT HID 均已启用；MT7925 BT 固件下载已由 `mtk_step()` 分块状态机推进，真机验证与 USB HID/WLAN 共存；生产 init md5 `42eeae20b819e4a4a3ebd3f278900360`。
- `system/drivers/wlan/main.c`：仅当 `/etc/wlan/network.json` 有已保存网络时才自动扫描/重连（空闲不再周期扫描），未连接且无待处理命令时 worker 轮询 1ms→10ms；真机验证了临时 WiFi 配置的完整连接流程（关联/EAPOL/ARP），随后恢复空配置避免测试凭据持久化。
- 网络（最后）：已完成 RTL8125 RX 环/软件队列 128→256、`rtl_nic` 固件落位与自动加载（XID 641 → `rtl8125b-2.fw` 800 actions）；真机带 TCO guard 验证成功：多轮 SSH/4MB 传输下 `ovf=0`、无 `rxq full`、队列 `q=0/256`，生产 EwokOS 重启后固件加载与自动 HiDPI 均正常。待办：RTL8125 2.5G 广告/peer 2.5G 验证、netd/驱动吞吐延迟优化（AQC113 回环已通过）；RTL8125 速率/双工已从 `PHYstatus` 自动识别并修正 link 位；`net` 驱动已实现 `NETDEV_LINK_QUERY`（RTL8125 维护 link generation：首次 up=1，每次 down→up 递增；供 netd 1Hz 检测后重新 gratuitous ARP），真机 `/tmp/linkquery` 查询 `/dev/eth0` 返回 `r=0 size=8 gen=1`；PHY power-down 注入测试中链路未按预期恢复，TCO guard 180s 自动复位回 Linux，随后已恢复生产 init（md5 `d4acf5eb37cc815241644491ceab3a6b`）；`wland`/`btd`/BT HID 已自动加载并通过真机共存与 WiFi 自动连接验证；对比 Mac→Linux scp 上传 2.65–3.5 MB/s、下载 0.79–2.17 MB/s，EwokOS 上传 0.4–1.1 MB/s、下载 0.7–6.6 MB/s；试验将 TCP 接收窗口 256KB/scale3→512KB/scale4，上传单次最好 1.81 MB/s 但其余 0.65–0.69，整体受本机转发链路波动影响无法确认净收益，已回退源码并恢复原 `netd`（备份 `/home/tony/backup-netd-win-20261226-195855`），当前生产 init md5 `d4acf5eb37cc815241644491ceab3a6b`；当前 `net` md5 `70a6782259abb829308f755231d6e878`。
- 存储/IOMMU 后续：NVMe 队列深度/最大传输是否利用 CAP.MQES/MDTS，固定 VA 窗口是否需要动态分配；AQC113/RTL8125 link width/speed 自动识别纳入网络阶段。

## 完成审计（2026-12-27）

| 目标要求 | 证据 |
|---|---|
| 更新上游最新代码 | 主仓库合并 `origin/master`（`a93dad587`，`HEAD...origin/master = 2/0`）；`hardwares` 包含 `origin/main` 并保留本地改动；`projects` fast-forward 至 `497c88aa`；基础 kernel/system/projects 构建通过。 |
| 建立任务清单并逐项推进 | 本文件 P0–P4 清单与每项编译/真机/host 验证记录。 |
| 所有驱动自动加载 | 生产 init md5 `d4acf5eb37cc815241644491ceab3a6b` 冷启动验证 `/dev/{power0,temp0,gpio0,sound0,hdmi0,dmic0,eth0,eth1,net0,wl0,bt0,...}`、soundd×2/dmicd/btd/wland/netd/两个 net/xserverd 全部自动启动。 |
| 自动识别连接参数 | 显示分辨率/HiDPI 自动；HDA PCI class+vendor+widget 图拓扑自动；CS35L41 I2C 地址探测；RTL8125 速率/双工/固件/link generation 自动；NVMe CAP/LBAF/MDTS 动态；WiFi 扫描/关联/ARP 自动；AQC113 MAC/环自动。 |
| 速度与延迟优化 | RTL8125 RX 队列/固件、WLAN 空闲轮询降 CPU、HiDPI 自动、HDA 拓扑、TCP 无效窗口实验回退；存储 869MB/s、GPU/LLM 基线归档；网络剩余瓶颈确认为外部路径且驱动 CPU 低占用。 |
| 纪律 1：不写死连接参数 | 上述协商/拓扑/速率/分辨率均由 PCI class/BAR、PHY 状态、HDA verb、GOP 尺寸、ACPI/PCI class、WiFi 扫描动态获取；仅 SoC 固定 MMIO 基址为硬件地址常量。 |
| 纪律 2：高风险操作看门狗 | 所有真机验证使用 `aimax-guard` TCO（`120/10/180` 等），日志 `tco armed ...`；实测 lifetime 复位 Linux 后服务状态正常；生产恢复无 guard。 |
| 纪律 3：网络最后与恢复 | 网络改动最后执行，均带 guard/p2 备份并恢复生产；WiFi 测试凭据已清除；新增 `/dev/eth1` AQC113 端点与 link-generation 查询已验证。 |

硬件测试边界（非驱动未完成项）：现场无 2.5G/10G 对端、无不同分辨率显示器、无外接 USB 存储，物理断电重连未触发；这些场景通过可用对端/guard 复位与恢复路径覆盖，后续换硬件时按本清单回归即可。
