# USB2CANFD-Module

USB 转 CAN FD 模块（自研）—— 当前处于**固件 Phase 5 完成（host 验证）**阶段；产品规格与硬件设计仍需拍板，尚未在实物上验证。

## 一句话定位

面向嵌入式开发、汽车电子台架与工业现场调试的 USB 转 CAN FD 分析仪模块：隔离、USB 供电、跨平台，优先兼容主流 CAN 工具链。

## 当前状态

| 阶段 | 状态 | 说明 |
|---|---|---|
| 项目立项 | ✅ 完成 | 目录、参考仓库、分析文档已建立 |
| 参考实现分析 | ✅ 完成 | 见 `docs/01-参考项目分析.md` |
| 产品规格冻结 | ⏳ 等待决策 | 需回答 `docs/03-待确认问题.md` |
| 硬件设计 | ⬜ 未开始 | `hardware/` 为空 |
| 固件开发 | ✅ Phase 0–6 完成（host 验证） | 基线修复、二进制批量模式、时间戳、CRC16 v2、自动波特率、过滤器、错误事件/总线统计、时间同步、触发录制、cangaroo 协议复核、回放/实时/JSON 工具；Phase 6 全盘复核并修复确认问题；串口协议解析与例程见 `docs/08`、`examples/`；复核报告见 `docs/09` |
| 样机与验证 | ⬜ 未开始 | `out/` 用于构建产物与测试记录；尚无实物测试 |
| 许可证路线 | ✅ 已确认 | GPL-3.0：可基于参考固件修改，衍生固件 GPL-3.0（2026-11-06，见 `docs/05`） |

## 目录说明

```
USB2CANFD-Module/
├── README.md                     # 本文件
├── docs/
│   ├── 01-参考项目分析.md         # WeAct USB2CANFDV2 SLCAN 固件深度分析
│   ├── 02-产品定位与需求草案.md    # 产品定位、候选规格、BOM 方向（待确认）
│   ├── 03-待确认问题.md           # 必须由项目负责人拍板的 12 个问题
│   ├── 04-固件优化分析.md         # 性能瓶颈、缺陷清单、优化与验证计划
│   ├── 05-许可与合规决策.md       # GPL-3.0 路线决策、义务清单与发布流程
│   ├── 06-二进制批量模式与时间戳.md # 线格式、CRC v2、错误事件/统计、时间同步
│   ├── 07-cangaroo兼容性与错误帧上报.md # cangaroo FD 源码核查与差异表
│   ├── 08-串口协议解析与例程.md   # 逐字段协议解析、hexdump、集成时序、例程索引
│   └── 09-全盘复核报告.md         # Phase 6 全盘复核：发现、修复、测试与遗留风险
├── examples/                     # 可运行例程（标准库 Python + 可移植 C）
│   ├── python/slcan_ascii_min.py # ASCII SLCAN 收发 + 内存假设备自测
│   ├── python/bulk_binary_min.py # 二进制批量模式 + CRC + 完整会话自测
│   └── c/slcan_ascii_parser.c/.h # C99 ASCII 行解析器 + 自测
├── reference/                    # 本地只读快照（.gitignore 不入库；GPL 对应源码是 firmware/）
│   ├── README.md                 # 参考仓库许可证与使用方式
│   └── WeAct-USB2CANFDV2-SLCAN/  # 参考源码快照（GPL-3.0，可作为衍生固件基线）
├── firmware/                     # 自研固件（STM32G431 + FDCAN + USB CDC）
│   ├── Source/                   # App / Bsp / Core / Drivers / Middlewares / USB_Device
│   └── Test/                     # CDC 吞吐测试脚本（上游）
├── tools/
│   └── juxi_canfd.py             # 二进制批量模式主机工具（v1/v2、CRC、记录、触发、时间同步、回放、实时、JSON）
├── tests/host/                   # 纯逻辑/状态机 host ASan/UBSan 测试
├── hardware/                     # 原理图/PCB/BOM（当前仅 .gitkeep）
└── out/                          # 构建产物、测试记录、发布包（当前仅 .gitkeep）
```

## 关键结论（详见 docs/01、04、05）

- **参考硬件**：STM32G431CBT6（LQFP48，128 KB Flash / 32 KB RAM）+ CA-IS2062A 隔离式 CAN FD 收发器（内置隔离 DC-DC，2.5 kVRMS）。
- **时钟**：HSE 16 MHz → PLL → SYSCLK 120 MHz；FDCAN 内核时钟 60 MHz（PLLQ）；USB 48 MHz（HSI48）。
- **USB**：STM32 HAL PCD + ST USB Device Library，CDC-ACM 全速设备（12 Mbps），VID/PID 沿用 ST 的 `0x0483:0x5740`（**不可用于销售产品**，见 `docs/05`）。
- **CAN FD**：FDCAN1，标称段最高 1 Mbps、数据段最高 5 Mbps；3 个硬件 TX 缓冲、3 个 RX FIFO0 元素；中断方式，无 DMA。
- **SLCAN**：20 个 ASCII 命令字母（19 个可用，`X` 升级命令被禁用），另有 8 个 `0x80 + cmd` 二进制增强帧命令；不支持时间戳与错误帧上报。
- **性能瓶颈**：USB FS + ASCII SLCAN 与 CAN FD 5 Mbps 的上限都在 **约 7,000 帧/s（64 字节帧，估算上限）** 量级，几乎没有余量；ASCII 在 64 B FD、5 Mbps 下需要 956 KiB/s，已占 USB FS 理论上限的 80.6%，二进制增强模式可降到 493 KiB/s。详见 `docs/04`。
- **优化空间**：先修 P0/P1 正确性与实时性缺陷，再用二进制模式 + 缓冲/拷贝优化把 CAN 总线跑满；>10k 帧/s 或双通道必须换 USB HS MCU。详见 `docs/04`。
- **二进制批量模式（Phase 2/3/4/5）**：v2 线格式带 CRC-16/CCITT-FALSE，USB 数据通路已接入；自动波特率、标准/扩展过滤器、错误事件/总线统计、时间同步、CSV/ASC 触发录制、按录制文件回放（倍速/循环/无时间戳）、紧凑实时视图与 JSON Lines 输出均已实现。host ASan/UBSan 测试、Python 自测与 ARM 语法检查通过，**未做实机验证**。详见 `docs/06`。
- **cangaroo 兼容性（Phase 4/5）**：只读核查 WeAct cangaroo fork v0.2.4.3；Phase 5 重新逐项核对 `readMessage()`/`sendMessage()` 与全部实际发送命令，本固件的 VID/PID/序列号前缀、ASCII/增强帧、S/Y/M/H/f/F 命令、DLC 映射与响应期望均匹配；cangaroo 无终端电阻命令、不解析错误帧。**未发现需要修改固件的差异**。详见 `docs/07`。
- **串口协议文档与例程（Phase 5 后）**：`docs/08-串口协议解析与例程.md` 逐字段说明 ASCII SLCAN、`H1` 增强模式与二进制批量模式（命令/长度/DLC/CRC/错误码/时间戳/典型时序），并标注源码位置与待实机项。`examples/python/` 提供两个仅依赖标准库的例程（内存假设备 `--self-test`），`examples/c/` 提供可移植 C99 ASCII 行解析器与自测。
- **全盘复核（Phase 6）**：对比上游逐文件复核 Phase 0–6 改动；修复 ERROR_PASSIVE 中断未使能、CDC DeInit 在 ISR 内调用非 ISR 安全队列 API、USB TX 超时路径删除/重建消息池的 UAF 风险、RX 池满时 DeInit 双重释放与 NULL 端点武装、持续 RX 时 USB 任务被饿死的优先级问题、CAN 池稳态占用、ASCII ID/过滤器范围检查、Release 工程漏编 `App/Bsp` 等；详见 `docs/09-全盘复核报告.md`。仍未做目标编译与实机验证。`[未验证]`
- **许可证**：参考仓库整体为 **GPL-3.0**。已确认接受 GPL 路线：可基于参考固件修改，衍生固件按 GPL-3.0 发布并提供完整源码；详见 `docs/05`。

## 许可证路线

参考仓库 `WeActStudio.USB2CANFDV2.SLCAN_Firmware` 使用 **GPL-3.0**。项目已确认接受 GPL-3.0 路线（2026-11-06）：`firmware/` 可以基于参考固件修改，衍生固件整体按 GPL-3.0 发布，随产品提供完整对应源码与安装信息；`reference/WeAct-USB2CANFDV2-Hardware/` 没有 license 文件，只能参考、不可复制。详见 `reference/README.md` 与 `docs/05-许可与合规决策.md`。

## 下一步

1. 阅读 `docs/03-待确认问题.md`，逐项拍板（P0 问题优先）。
2. 冻结 `docs/02-产品定位与需求草案.md` 中的候选规格。
3. 启动原理图设计与关键器件询价（CA-IS2062A、STM32G431CBT6 供货）。
4. 在实物上验证 `docs/06` 中的吞吐、时间戳精度、自动波特率误判率、错误事件分类/Bus-Off 恢复、时间同步抖动、触发录制、`can_disable()` 暂停/清队列行为与栈高水位；按 `docs/07` 验证 cangaroo 实际连接。host 测试通过不等于固件集成正确。
5. 同时建立 `docs/05` 的源码/发布合规流程。
