# MacBook Pro 14 英寸 M4 驱动与子系统进度

当前板级移植已在目标机完成 m1n1 启动链、rootfs 与 ESP 部署，并验证可启动进入 EwokOS。内建屏走固件 framebuffer 回退路径；MacBook Pro 专属外设/显示/电源拓扑仍未移植。代码位于 `hardwares/apple/macbookpro.m4/` 以及共享的 `system/`、`system/gui/` 目录。

| 子系统 | 当前状态 | 说明 / 待完成 |
|---|---|---|
| 内核 / SMP / AICv3 / timer / UART / WD1 | 可编译，已随 EwokOS 启动 | T8132 同 SoC；按 J604AP 设备树复核内存/MMIO/carveout |
| EFI / 引导 | 已部署并验证启动 | APFS 启动 stub + ESP + m1n1/U-Boot EFI 链；`BOOTAA64.EFI`/`KERNEL.BIN`/`INITRAMFS.IMG` 已部署；启动盘图标与 m1n1 logo 已替换 |
| 显示（固件回退） | 已验证 | DCP 未就绪时回退 UEFI/iBoot framebuffer；已支持 28 MiB 映射、GOP `format/red_mask/green_mask/blue_mask` 像素转换、CPU 启动图与越界保护 |
| 显示（内建面板 DCP） | **未移植** | DCP/背光/亮度与 J604AP panel 拓扑未实现；`displayd`/`adt_stub`/`tunables` 仍沿用 J773g 数据 |
| 显示（HDMI / USB-C DP） | 继承基线但 ADT 不匹配 | 需按 J604AP DCP/PHY/端口拓扑重建 |
| NVMe / 存储（ANS2） | 已用于启动 rootfs | DART/SART 流与分区探测按目标机验证；ext3 rootfs 挂载到 `/` |
| GPU / AGX | 继承基线，可编译 | Apple9 计算/2D/3D 路径同 T8132；GPU 窗口/carveout 与 UAT 地址按 J604AP 复核 |
| GPU kllm / 推理栈 | 可编译，未上机验证 | 通过板级能力开关构建 `kllm`/`llm`/`llm_server`；设备码取自本板 `agxcompiler`/`kuda` |
| 视频解码（AVD） | 继承基线，未上机验证 | AVD 固件由 `AsahiLinux/avd-fw` 构建 |
| 音频 | **未移植** | `bsp_cs42l84.c`、`bsp_tas2764.c`、`sio.c` 仍为 J773g 配置；MacBook Pro 拓扑待确认 |
| Wi-Fi / 蓝牙（BCM4388C2 `guam`） | 驱动继承，固件名已切 `guam` | `m4_wifi.c`/`m4_wlan_fw.c` 使用 `guam` 固件；`bsp_bt.c` 支持 `guam-a`/`guam-u` 回退；每机 BTBF 须从设备树 `bluetooth-taurus-calibration-bf` 提取 |
| 有线以太网 | **N/A** | MacBook Pro 无内置以太网；`bsp_eth.c` 不适用 |
| 内建键盘 | **未移植** | 现有 `hid_keybd` 仅覆盖外接 USB/BT HID；背光/功能键待实现 |
| 内建触控板 | **未移植** | Force Touch/SPI 触控板无驱动 |
| USB Host（DWC3 / xHCI） | 继承基线，端口映射未适配 | 3× Thunderbolt 4；ATC/ACIO 端口映射与 tunables 仍为 J773g 数据 |
| USB-C / PD / ACIO | **未移植** | 端口角色、PD 合约、Thunderbolt DROM/tunables 需按 J604AP ADT 重建 |
| 电源 / 电池 / 传感器 | **未移植** | `powerd` 仅实现 Mac mini SMC 关机/复位与 WD1 guard；缺电池、充电器、合盖/睡眠、温度管理 |
| 输入 / 桌面 | 继承共享组件 | X/misa/xlauncher/statusbar 等共享组件可编译；依赖显示与输入驱动就绪 |
| ANE / 神经引擎 | 未启用 | 不在当前基线范围 |

## 验证入口

- 内核离线编译：`make -C hardwares/apple/macbookpro.m4/kernel`
- EFI loader 离线编译：`make -C hardwares/apple/macbookpro.m4/efi loader`
- 系统/桌面构建：`make -C hardwares/apple/macbookpro.m4/system desktop -j1`（需先按 `docs/firmware.md` 准备固件）
