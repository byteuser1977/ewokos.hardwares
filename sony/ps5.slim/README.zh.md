# Sony PlayStation 5 Slim（CFI-2000）EwokOS 移植

> 语言: [English](README.md) | **中文**

状态：**即将开始移植（porting about to start）**。本目录将存放将 EwokOS 移植到
PlayStation 5 Slim（CFI-2000 系列，2023 年 6 nm "Oberon Plus" 改版）的板级支持包。
目前尚未实现任何内容；以下参数为根据索尼公开规格与公开拆解资料整理的初步笔记，
待移植启动后在真机及其固件上逐项核实。

## 机器参数（近似值）

| 项目 | 参数 |
| --- | --- |
| SoC | AMD "Oberon Plus" APU（加速处理单元，Accelerated Processing Unit），6 nm，x86-64 |
| CPU | 8 × AMD Zen 2 核心 / 16 线程，可变频率最高约 3.5 GHz |
| GPU | AMD RDNA 2，36 CU（计算单元，Compute Unit），最高约 2.23 GHz，10.28 TFLOPS FP32，支持硬件光线追踪 |
| 内存 | 16 GB GDDR6，256 位位宽，448 GB/s |
| 存储 | 1 TB 定制板载焊接 SSD（非标准控制器）；M.2 NVMe 扩展槽（PCIe 4.0） |
| 光驱 | 可拆卸 Ultra HD Blu-ray 光驱（Digital Edition 无光驱） |
| 显示输出 | 1 × HDMI 2.1，最高 4K@120 Hz / 8K@60 Hz |
| 网络 | 千兆以太网（Gigabit Ethernet），Wi-Fi 6（802.11ax），Bluetooth 5.1 |
| USB | 前置 2 × USB-C（一个 SuperSpeed 10 Gb/s，一个 Hi-Speed），后置 2 × USB-A SuperSpeed 10 Gb/s |
| 固件 | 索尼专有 boot ROM，采用签名、加密的引导链；基于 FreeBSD 的 Orbis OS 与 hypervisor；无标准 UEFI/ACPI 交接 |
| 供电 | 内置电源，主机外形（较首发机型缩小约 30%） |

## 移植笔记（Porting notes）

EwokOS bring-up（点亮移植）需要关注的点，按预期工作顺序排列：

- **现有 x86-64 基线**：`hardwares/x86/` 与 x86 内核平台已提供引导与系统级代码；
  PS5 BSP（板级支持包，Board Support Package）应在其上构建，而不是另起分支。
- **引导交接**：这是移植中最难的部分。boot ROM 在把控制权交给基于 FreeBSD 的系统
  之前会校验签名、加密的固件链；不存在有文档的 UEFI（统一可扩展固件接口，
  Unified Extensible Firmware Interface）或 ACPI（高级配置与电源接口，
  Advanced Configuration and Power Interface）路径。可行的做法必须在真机上确立
  （固件调试通道，或在现有引导链中加载 shim），且存储/显示/PCIe 布局的探测必须
  先于任何 MMU（内存管理单元，Memory Management Unit）或驱动工作。
- **中断控制器与定时器**：预计遵循标准 x86 的 local APIC（本地高级可编程中断控制器，
  Advanced Programmable Interrupt Controller）/ IOAPIC（I/O APIC）/ HPET（高精度
  事件定时器，High Precision Event Timer）或 TSC-deadline（时间戳计数器截止时间）
  模式，但 Oberon Plus 上的实际拓扑必须从硬件读取，不能照搬 PC 芯片组假设。
- **SMP（对称多处理，Symmetric Multiprocessing）**：8 个带 SMT（同时多线程，
  Simultaneous Multithreading）的 Zen 2 核心；bring-up 从单核起步，其余核心通过
  平台原生启动路径拉起。
- **控制台**：必须在真机上定位板载调试 UART（通用异步收发器，Universal
  Asynchronous Receiver-Transmitter）或等效的早期输出通道；具体接口与协议需实际
  探测，不能假设。
- **存储**：内置 1 TB SSD 使用非标准控制器；M.2 NVMe 插槽是最现实的第一个持久
  根文件系统目标。其他端口的 NVMe 工作可作为起点。
- **图形**：显示探测解决后，先通过 HDMI 扫描输出实现 framebuffer（帧缓冲）；RDNA 2
  GPU 及其 2D/3D 加速在初始移植中暂不在范围内，g2d/graph 加速保持在 CPU 侧。
- **网络与 USB**：千兆以太网控制器与 USB xHCI（可扩展主机控制器接口，eXtensible
  Host Controller Interface）控制器排在控制台、存储与显示工作之后。

## 参考链接

- [PlayStation 5 官方产品页](https://www.playstation.com/en-us/ps5/) —— 公开硬件规格
- [AMD Strix Halo README](../../amd/strix.halo/README.md) —— 兄弟 x86-64 EwokOS 端口（UEFI/BIOS 交接）作对照
- [EwokOS x86 平台 README](../../x86/README.md) —— 可复用的现有 x86/x86_64 基线
