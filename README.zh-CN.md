# USB2CANFD-Module

**隔离式 USB 转 CAN FD 分析仪** · STM32G431 + CA-IS2062A · SLCAN + USB-UART 双串口 · GPL-3.0

**简体中文** | [English](README.md)

> **开发中**：固件已完成到 Phase 31，host 测试与 product/compat/IWDG=0 三种 ARM 构建通过；
> 两块实物板 HIL 已覆盖 SLCAN、二进制批量、吞吐、UART 透传与可选 XON/XOFF 流控、UART 统计（`0x0B/0x8B`、`0x0C/0x8C`）、CAN 故障注入，以及 compat 与 IWDG=0 构建的运行态；USB 端点 HALT/CLEAR 与 suspend/resume 已在 Linux 主机实测；Candlelight 2.5 固件已烧录、枚举并在 Linux 上验证 `gs_usb` 经典 CAN 与 CAN FD 数据通路。
> **M1 只听模式第三节点收帧、短路/掉电故障注入、低波特率精度、72 小时长稳与非法端点请求错误实机（受 VMware USB 直通限制）尚未完成，不可用于量产或发货**。硬件原理图已完成，原理图 PDF、3D 板卡 PDF 与 Apache-2.0 许可证已入库；可编辑 EDA 源文件暂未入库。

USB2CANFD-Module（产品名 **Juxi USB2CANFD**）是一个自研的 USB 转 CAN FD 模块，面向嵌入式开发、汽车电子台架与工业现场调试。它通过一个 USB 全速接口同时提供两个 CDC-ACM 串口：

- **SLCAN 口**：兼容 Lawicel SLCAN ASCII 命令与 cangaroo 的经典/FD 用法，并提供带 CRC、时间戳、错误事件、总线统计与时间同步的二进制批量协议；
- **USB-UART 口**：把 USART1（PA9/PA10，3.3 V TTL）的原始字节流透传到主机，不经过 CAN 控制器，适合给外部 MCU、传感器或调试串口使用。

CAN 侧使用 CA-IS2062A 隔离式 CAN FD 收发器（内置隔离 DC-DC，2.5 kVRMS），USB 侧总线供电（声明 500 mA）。Windows、Linux、macOS 都使用系统自带 CDC 驱动，不需要安装内核扩展。

## 主要特性

- **CAN FD**：经典 CAN 与 CAN FD，标称段最高 1 Mbps、数据段最高 5 Mbps；3 个硬件 TX 缓冲、3 个 RX FIFO0 元素，中断收发。
- **SLCAN 兼容**：ASCII 命令（`V/O/C/S/Y/M/H/t/T/r/R/d/D/b/B` 等）与 `0x80 + cmd` 增强帧；原版 cangaroo 通过显式 compat 构建识别。
- **二进制批量协议**：v1/v2 线格式，CRC-16/CCITT-FALSE；支持批量 TX、RX 上报、TX done、错误事件、总线统计、时间同步、自动波特率与标准/扩展过滤器。
- **双 CDC 同时工作**：SLCAN 与 USB-UART 互不影响；第二个口的 `SET_LINE_CODING` 会真实改变 USART1 波特率（PRESC+BRR，分频可到约 10 baud，仅 8N1；115200/230400/921600 已实测，低于约 50 baud 的实际精度未验证）。USART1 使用 8 字节硬件 RX FIFO；可通过二进制批量协议配置可选 XON/XOFF 软件流控（`0x0C/0x8C`，默认关，无 RTS/CTS）并查询 UART 统计（`0x0B/0x8B`）。
- **可靠性设计**：IWDG、复位原因捕获、CPU 异常/assert 现场记录、连续复位保护与诊断停车、USB 会话代际、RX/TX 背压、UART 丢字节/错误计数（通过 `0x8B` 暴露）。
- **主机工具**：`tools/juxi_canfd.py` 支持批量收发、autobaud、过滤器、触发录制、回放、实时/JSON 输出；另有两个仅依赖标准库的 Python 例程和可移植 C99 ASCII 解析器。

## 硬件概览

| 项目 | 规格 |
|---|---|
| MCU | STM32G431CBT6（LQFP48，128 KB Flash / 32 KB RAM，Cortex-M4F） |
| 时钟 | HSE 16 MHz → SYSCLK 120 MHz；FDCAN 60 MHz；USB 48 MHz（HSI48 + CRS） |
| CAN 收发器 | CA-IS2062A 隔离式 CAN FD（2.5 kVRMS，内置隔离 DC-DC） |
| USB | USB 2.0 全速（12 Mbps），总线供电，`bMaxPower = 500 mA` |
| CAN | FDCAN1，PB8/PB9；经典 CAN / CAN FD |
| UART 透传 | USART1 PA9(TX)/PA10(RX)，3.3 V TTL，OUT 排针 |
| 调试/升级 | SWD（PA13/PA14）；BOOT0 按键 + ST 系统 Bootloader |
| 指示 | LEDRDY / LEDRX / LEDTX |

> **OUT 排针（CN1）**：1=`OUT_TXD`、2=`OUT_RXD`、3/4/5=`GND`，**没有 3.3 V 输出**，外部串口设备必须单独供电。使用 USB-UART 透传时硬件需装 R11/R12、拆 R9/R10；默认的 R9/R10 配置把 OUT 排针接到 CAN 收发器数字侧。详见 [`docs/08 §1.1`](docs/08-串口协议解析与例程.md)。

硬件文件：[`hardware/FMF_USB2CANFDV2_2D.pdf`](hardware/FMF_USB2CANFDV2_2D.pdf)（原理图）、[`hardware/FMF_USB2CANFDV2_3D.pdf`](hardware/FMF_USB2CANFDV2_3D.pdf)（3D 板卡）、[`hardware/LICENSE`](hardware/LICENSE)（Apache-2.0）。完整参数表、接口引脚、接线方式与协议速查见 [`docs/15`](docs/15-硬件资料-参数接线与协议速查.md)。

## 快速开始

### 构建固件

需要 `arm-none-eabi-gcc`（Makefile），或 Docker（`firmware/scripts/build_arm.sh` 会自动回退）：

```bash
make -C firmware                  # product 身份（Juxi），产物 firmware/build/firmware.elf/.hex
make -C firmware compat           # WeAct/cangaroo 兼容身份，产物 firmware/build-compat/
make -C firmware IWDG=0           # 关闭 IWDG（调试用）；加 BUILD_DIR=build-iwdg0 可避免覆盖 build/
firmware/scripts/build_arm.sh     # 无本机工具链时用 Docker 构建
```

Windows INF 模板在 [`firmware/USB_DRIVER/`](firmware/USB_DRIVER)，默认未签名；安装、签名与旧驱动升级注意事项见 [`docs/11 §6`](docs/11-VID-PID申请与产品化操作手册.md)。

### 烧录

固件没有应用内 DFU（`X` 命令恒回 BEL）。用 SWD 烧录 `firmware/build/firmware.hex`，或按住 BOOT0 进入 ST 系统 Bootloader（USB DFU）。Windows 下用 `dfu-util 0.11` 烧录时不要带 `:leave`，烧完物理拔插 USB 再上电；Candlelight 的 `.hex` 需先用 `arm-none-eabi-objcopy -I ihex -O binary` 转成原始 bin 再烧（详见 [`docs/10 §1.4`](docs/10-构建与量产配置.md)）。烧录前确认 R11/R12 与 R9/R10 的装配符合你的使用方式。

### 连接主机

| 系统 | 端口 |
|---|---|
| Linux | `/dev/ttyACM0`、`/dev/ttyACM1`（按 `ID_USB_INTERFACE_NUM=00/02` 区分，编号不保证固定） |
| macOS | `/dev/cu.usbmodem*`（两个，没有 `ttyACM*`） |
| Windows | 两个 COM 口；未装 INF 时都显示 “USB Serial Device (COMx)”，按 `&MI_00`/`&MI_02` 区分 |

SLCAN 口是接口 0（`&MI_00`），UART 透传口是接口 2（`&MI_02`）。用 cangaroo、`juxi_canfd.py` 或任意串口终端打开 SLCAN 口：

```bash
python3 -I tools/juxi_canfd.py --port /dev/ttyACM0 --device-info
python3 examples/python/slcan_ascii_min.py --port /dev/ttyACM0 --open --bitrate 6 --listen 1 --hex
```

`--port` 示例需要 `pyserial`，请装进 venv 或系统 Python；`--self-test` 只用标准库。`python3 -I` 会忽略 user-site，单靠 `pip install --user` 可能看不到。

UART 透传口按普通串口使用（默认 115200 8N1；改波特率即改 USART1）。逐字段协议、典型时序与更多例程见 [`docs/08`](docs/08-串口协议解析与例程.md)。

## 协议与工具

- **ASCII SLCAN + H1 增强帧**：[`docs/08`](docs/08-串口协议解析与例程.md)
- **二进制批量协议 v1/v2**：[`docs/06`](docs/06-二进制批量模式与时间戳.md)
- **cangaroo 兼容性核查**：[`docs/07`](docs/07-cangaroo兼容性与错误帧上报.md)
- **主机工具**：[`tools/juxi_canfd.py`](tools/juxi_canfd.py)、[`examples/python/`](examples/python)、[`examples/c/`](examples/c)
- **Windows 驱动与 VID/PID**：[`docs/10 §4.5`](docs/10-构建与量产配置.md)、[`docs/11`](docs/11-VID-PID申请与产品化操作手册.md)

## 仓库结构

```
firmware/       STM32G431 固件（App / Bsp / Core / Drivers / Middlewares / USB_Device）、Makefile、Docker、INF
docs/           协议、构建、量产、VID/PID、内存、复核与硬件资料文档（01–15）
tools/          二进制协议主机工具与 USB 身份检查工具
examples/       Python / C 例程
tests/host/     host ASan/UBSan 纯逻辑测试
tests/hil/      双板硬件在环脚本（juxi_hil.py）
hardware/       自研板原理图 PDF、3D 板卡 PDF（Apache-2.0；可编辑 EDA 源文件暂未入库）
```

## 开发状态与限制

| 项目 | 状态 |
|---|---|
| 固件 | Phase 31；host 测试、Python/C 自测、ARM 构建通过；product/compat/IWDG=0 变体已在两块实物板上完成运行态验证；HIL 脚本在 `tests/hil/` |
| 硬件 | 原理图完成（2026-11-13）；原理图 PDF、3D 板卡 PDF 与 Apache-2.0 许可证已入库；可编辑 EDA 源文件未入库 |
| 主机工具 | 可用（Python 标准库 / C99） |
| 量产 | 未就绪：占位 VID/PID、未签名 INF、SLA0044 待法务确认 |

- **已上板验证（两块实物板，2026-12-28）**：双 CDC 枚举（`1209:0001` 两个 COM 口）；SLCAN ASCII 全部命令与模式（S0–S7 / Y2–Y5 / 自定义 S、Y，64 字节 FD 帧、远程帧、H1 增强模式、f/F 过滤、慢速输入与行超时、C→O）；`juxi_canfd.py` 二进制批量模式全部功能（批量收发、autobaud、过滤、触发录制、CSV/ASC 录制与回放、时间同步、JSON/live 输出、例程、`0x0B/0x8B` UART 统计、`0x0C/0x8C` 流控配置）；吞吐（1000 帧 64 字节 FD+BRS，1 Mbps/5 Mbps，端到端约 3,500 帧/s，零丢弃）；UART 透传（MI_02 双向字节一致，115200/230400/921600，921600 持续 64 KiB 双向零错误，全双工并与 CAN 并发）；可选 XON/XOFF 流控（64 KiB 反压传输完整、零丢弃零错误，关闭时 `0x11/0x13` 原样透传）；CAN 错误事件、error passive 上报与故障注入（只听无 ACK → TEC 128 error-passive，500k/250k 失配 → bus-off 并自动恢复，坏批量记录返回 `0x84` 且不重启）；compat（`0483:5740`、`WeAct Studio V1.0.0.0`、`B2` 序列号前缀）与 IWDG=0 构建（`0x8A iwdg_enabled=false`）运行态验证；Candlelight 2.5 原始 bin 烧录并枚举为 `1d50:606f`（CAN FD 与 DFU Runtime 接口），并在 Linux 上验证 `gs_usb` 数据通路（经典 CAN 500 kbps 标准/扩展帧、CAN FD 500 kbps/2 Mbps 64 字节 BRS 双向字节一致）；Linux raw usbfs 验证 `0x81/0x01/0x84/0x02` 的 `SET_FEATURE`/`CLEAR_FEATURE(ENDPOINT_HALT)` 与总线 suspend/resume（GET_STATUS 反映 halted 且背景收发不静默清除，halted bulk 返回 EPIPE，CLEAR 后字节一致恢复，64 字节响应后 ZLP，挂起期间 200 B 排队恢复后完整送达，512 B 溢出送达 257 B 且 `rx_drop +255`）；5 分钟混合帧 soak（4204/4204）。
- **尚未验证 / 待测**：非法端点地址与 `wValue≠ENDPOINT_HALT` 请求错误的实机验证（host 回归通过；VMware USB 直通对未知端点 `CLEAR_FEATURE` 崩溃，需物理 Linux 主机）；M1 只听模式第三节点收帧；短路、掉电等故障注入与 72 小时长稳；低波特率精度；`bridge_defer` 的 ready 后写失败竞态（本轮未命中，计数保持 0，但字节保留已验证）。不能据此判定可量产。
- **实测吞吐**：二进制批量模式回放 1000 帧 64 字节 FD+BRS（1 Mbps/5 Mbps），端到端约 3,500 帧/s（约 225 kB/s 净载荷），A/B 两侧设备计数均为 1000 帧且零丢弃；USB FS 的理论上限约 7,000 帧/s（64 字节帧，估算），>10k 帧/s 需要 USB HS。
- **UART 流控为可选软件 XON/XOFF**：默认关闭；`0x0C/0x8C` 开启后，256 B RX 环余量 ≤128 B 时发 `0x13`，主机读走后余量 ≥64 B 时发 `0x11`；收到外部 `0x13` 暂停发送，`0x11` 恢复。无 RTS/CTS。开启时 `0x11/0x13` 被流控消耗，不作为普通数据；关闭或外部设备不支持 XON/XOFF 时，主机持续不读仍会溢出 256 B RX 环，丢弃数通过 `0x8B` 查看。
- **身份仍是占位**：product 使用 pid.codes `0x1209:0x0001`（保留段，不可量产）；compat 使用 ST 的 `0x0483:0x5740`，仅用于兼容测试。

## 路线图

1. 完成剩余 HIL 项（物理 Linux 主机上的非法端点请求错误、M1 第三节点收帧、短路/掉电等故障注入、低波特率精度）与 72 小时长稳，按 [`tests/README §10`](tests/README.md) 执行。
2. 整理并发布可编辑的硬件设计源文件/BOM（原理图 PDF 与 3D 板卡 PDF 已入库）。
3. 申请自有 VID/PID，更新并签名 Windows INF，完成 SLA0044/GPL-3.0 法务确认。
4. 高吞吐测试；评估 USB HS 方案是否必要。

## 文档

| 文档 | 内容 |
|---|---|
| [`docs/01`](docs/01-参考项目分析.md) | 参考项目分析 |
| [`docs/02`](docs/02-产品定位与需求草案.md) / [`docs/03`](docs/03-待确认问题.md) | 产品定位、候选规格、待确认问题 |
| [`docs/04`](docs/04-固件优化分析.md) | 固件优化与缺陷分析 |
| [`docs/05`](docs/05-许可与合规决策.md) | GPL-3.0 许可与合规决策 |
| [`docs/06`](docs/06-二进制批量模式与时间戳.md) | 二进制批量模式与时间戳 |
| [`docs/07`](docs/07-cangaroo兼容性与错误帧上报.md) | cangaroo 兼容性 |
| [`docs/08`](docs/08-串口协议解析与例程.md) | 串口协议逐字段解析与例程 |
| [`docs/09`](docs/09-全盘复核报告.md) | 全盘复核报告 |
| [`docs/10`](docs/10-构建与量产配置.md) | 构建、IWDG、设备信息、USB 身份/INF/合规 |
| [`docs/11`](docs/11-VID-PID申请与产品化操作手册.md) | VID/PID 申请与产品化手册 |
| [`docs/12`](docs/12-内存占用优化.md) | 内存/栈审计 |
| [`docs/13`](docs/13-全盘评估-Phase14.md) | Phase 14 全盘评估 |
| [`docs/15`](docs/15-硬件资料-参数接线与协议速查.md) | 硬件资料：参数、接口引脚、接线方式与协议速查 |
| [`tests/README.md`](tests/README.md) | host 测试、HIL 清单与 `tests/hil/juxi_hil.py` 用法 |

## 许可证

本项目基于 WeAct Studio 的 `WeActStudio.USB2CANFDV2.SLCAN_Firmware`（GPL-3.0）修改，固件整体按 **GPL-3.0** 发布；随二进制提供完整对应源码。`hardware/` 下的原理图 PDF、3D 板卡 PDF 与硬件文档按 **Apache-2.0** 发布，许可证全文见 [`hardware/LICENSE`](hardware/LICENSE)。第三方组件（STM32G4 HAL、CMSIS、FreeRTOS、ST USB Device Library）的声明见 [`firmware/NOTICE`](firmware/NOTICE)。ST USB Device Library 使用 SLA0044，发布前需确认其与 GPL-3.0 的兼容性（见 [`docs/10 §4.7`](docs/10-构建与量产配置.md)）。仓库中跟踪的 `firmware/Source/Debug/WeAct-USB2CANFDV2.hex` 是上游参考二进制，不是本仓库源码的产物，也不是发布件。

---

**不是量产产品**：当前仓库是开发中的固件与硬件设计资料，product 构建已完成双板 HIL（含 UART 流控、统计、CAN 故障注入与 compat/IWDG=0 运行态）但未完成全部 HIL 与长稳测试；请勿直接用于安全关键或量产场景。
