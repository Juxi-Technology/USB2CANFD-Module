# USB2CANFD-Module

USB 转 CAN FD 模块（自研）—— 当前处于**固件 Phase 30（USB-UART 透传/复合双 CDC、全盘复核修复收尾）完成、host 测试与 product/compat/IWDG=0 三种 ARM 构建通过**阶段；产品规格仍需拍板，硬件原理图已完成但设计文件尚未入库，**尚未在实物上验证**。Phase 14 评估中的 P0/P1 栈问题已在 Phase 15 修复；Phase 23–27 修的是 TX 完成/取消记账（per-slot 台账）、启动复位环、解析器超时、H1 帧尾重同步、CDC wLength 与 USB 端点地址越界/别名；Phase 28 增加 CPU 异常/configASSERT 现场记录与诊断停车、CRS（HSI48 由 USB SOF 微调）、ASCII 超时丢弃到 CR、H1 短帧前置校验、C→O 会话代际与 500 mA bMaxPower；Phase 29 修复 Makefile 变体切换不重编、CAN 时间戳/LED 的 tick 回绕、CDC bInterval 与非法 feature selector 的控制传输；Phase 30 增加第二个 CDC ACM（USART1 PA9/PA10 USB↔UART 原始透传、复合 IAD 描述符），仍需按 `docs/10 §6` 上板终判，不能据此判定可出货。

## 一句话定位

面向嵌入式开发、汽车电子台架与工业现场调试的 USB 转 CAN FD 分析仪模块：隔离、USB 供电、跨平台，优先兼容主流 CAN 工具链。

## 当前状态

| 阶段 | 状态 | 说明 |
|---|---|---|
| 项目立项 | ✅ 完成 | 目录、参考仓库、分析文档已建立 |
| 参考实现分析 | ✅ 完成 | 见 `docs/01-参考项目分析.md` |
| 产品规格冻结 | ⏳ 等待决策 | 需回答 `docs/03-待确认问题.md` |
| 硬件设计 | ✅ 原理图完成（文件未入库） | `FMF_USB2CANFDV2.SchDoc`（2026-11-13）；`hardware/` 仍为占位，PCB/生产文件状态未在仓库中体现 |
| 固件开发 | ✅ Phase 0–30 完成（host 验证 + ARM 三变体构建）；⚠️ 未上板 | 基线修复、二进制批量模式、时间戳、CRC16 v2、自动波特率、过滤器、错误事件/总线统计、时间同步、触发录制、cangaroo 协议复核、回放/实时/JSON 工具；Phase 6 全盘复核；Phase 7 目标构建/IWDG/复位原因/设备信息/双身份；Phase 9–11 品牌、默认 Juxi、VID/PID 工具与合规清单；Phase 12–13 静态 RAM 与 newlib reent 优化；Phase 14–19 TX ACK 计数化、栈/内存加固、USB 会话边界、RX rearm token、S/Y/E/0x82/RX FIFO 收尾；Phase 20–21 丢弃计数、按需心跳与复位循环保护；Phase 22 经典 DLC/H1 校验/解析超时/USB 降级/软复位 streak；Phase 23 重做 TX 完成/取消记账、静态化 HAL 互斥、启动复位环诊断停车、解析器行超时；Phase 24–27 将 TX 记账改为 per-slot pending 台账 + TXBCR 会话取消 + 50 ms TXBCF 轮询，修复 H1 半帧超时帧尾重同步、CDC 类 OUT wLength 越界、USB 端点地址保留位/越界索引与未实现端点协议，新增 host 回归接入 CI；Phase 28 异常/断言现场、诊断停车、CRS；Phase 29 变体重编、tick 回绕、bInterval 与非法 feature selector；Phase 30 复合双 CDC + USB-UART 透传，以及 HALT/ZLP、OUT 停放计数、UART 计数与重试块加固。串口协议见 `docs/08`、构建与量产见 `docs/10`、内存审计见 `docs/12`、Phase 14 评估见 `docs/13`（其 P0/P1 已在 Phase 15 修复） |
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
│   ├── 09-全盘复核报告.md         # Phase 6 全盘复核：发现、修复、测试与遗留风险
│   ├── 10-构建与量产配置.md       # ARM 构建、IWDG/复位原因、设备信息、USB 身份/INF/合规
│   ├── 11-VID-PID申请与产品化操作手册.md # 自有 VID/PID 申请、替换、驱动签名、GPL 交付与法务清单
│   ├── 12-内存占用优化.md          # 静态 RAM 审计、heap/栈估算、Phase 12–27 内存变化
│   └── 13-全盘评估-Phase14.md      # Phase 14 全盘评估：P0/P1 风险、构建/测试实测、出货结论
├── examples/                     # 可运行例程（标准库 Python + 可移植 C）
│   ├── python/slcan_ascii_min.py # ASCII SLCAN 收发 + 内存假设备自测
│   ├── python/bulk_binary_min.py # 二进制批量模式 + CRC + 完整会话自测
│   └── c/slcan_ascii_parser.c/.h # C99 ASCII 行解析器 + 自测
├── reference/                    # 本地只读快照（.gitignore 不入库；GPL 对应源码是 firmware/）
│   ├── README.md                 # 参考仓库许可证与使用方式
│   └── WeAct-USB2CANFDV2-SLCAN/  # 参考源码快照（GPL-3.0，可作为衍生固件基线）
├── firmware/                     # 自研固件（STM32G431 + FDCAN + USB CDC）
│   ├── Source/                   # App / Bsp / Core / Drivers / Middlewares / USB_Device
│   ├── Makefile                  # 无 IDE 的 ARM 目标构建
│   ├── Dockerfile                # Ubuntu 22.04 构建环境
│   ├── scripts/build_arm.sh      # 本机工具链或 Docker 一键构建
│   ├── USB_DRIVER/               # Windows CDC INF 模板（product 身份）
│   └── Test/                     # CDC 吞吐测试脚本（上游）
├── tools/
│   ├── juxi_canfd.py             # 二进制批量模式主机工具（v1/v2、CRC、记录、触发、时间同步、回放、实时、JSON）
│   └── usb_identity.py           # USB VID/PID 一致性检查/替换工具（--show/--check --strict/--set/--self-test）
├── tests/host/                   # 纯逻辑/状态机 host ASan/UBSan 测试
├── hardware/                     # 原理图/PCB/BOM（当前仅 .gitkeep）
└── out/                          # 构建产物、测试记录、发布包（当前仅 .gitkeep）
```

## 关键结论（详见 docs/01、04、05）

- **参考硬件**：STM32G431CBT6（LQFP48，128 KB Flash / 32 KB RAM）+ CA-IS2062A 隔离式 CAN FD 收发器（内置隔离 DC-DC，2.5 kVRMS）。
- **时钟**：HSE 16 MHz → PLL → SYSCLK 120 MHz；FDCAN 内核时钟 60 MHz（PLLQ）；USB 48 MHz（HSI48）。
- **USB**：STM32 HAL PCD + ST USB Device Library，CDC-ACM 全速设备（12 Mbps）。Phase 10 起默认 product 身份使用 `Juxi` 字符串与 pid.codes `0x1209:0x0001` 占位（**不可直接量产**）；compat 是显式变体（`make -C firmware compat`），沿用 ST 的 `0x0483:0x5740`（同样不可用于销售产品），仅用于 cangaroo 兼容与回归对比。量产前必须申请自有 VID/PID（见 `docs/10 §4.7`）。
- **CAN FD**：FDCAN1，标称段最高 1 Mbps、数据段最高 5 Mbps；3 个硬件 TX 缓冲、3 个 RX FIFO0 元素；中断方式，无 DMA。
- **SLCAN**：上游基线有 20 个 ASCII 命令字母（19 个可用，`X` 升级命令被禁用）与 8 个 `0x80 + cmd` 二进制增强帧命令，不支持时间戳与错误帧上报；本固件在兼容这些命令的基础上，通过二进制批量协议增加了时间戳、错误事件 `0x07`、总线统计 `0x08/0x88` 与时间同步 `0x09/0x89`。
- **性能瓶颈**：USB FS + ASCII SLCAN 与 CAN FD 5 Mbps 的上限都在 **约 7,000 帧/s（64 字节帧，估算上限）** 量级，几乎没有余量；ASCII 在 64 B FD、5 Mbps 下需要 956 KiB/s，已占 USB FS 理论上限的 80.6%，二进制增强模式可降到 493 KiB/s。详见 `docs/04`。
- **优化空间**：先修 P0/P1 正确性与实时性缺陷，再用二进制模式 + 缓冲/拷贝优化把 CAN 总线跑满；>10k 帧/s 或双通道必须换 USB HS MCU。详见 `docs/04`。
- **二进制批量模式（Phase 2/3/4/5）**：v2 线格式带 CRC-16/CCITT-FALSE，USB 数据通路已接入；自动波特率、标准/扩展过滤器、错误事件/总线统计、时间同步、CSV/ASC 触发录制、按录制文件回放（倍速/循环/无时间戳）、紧凑实时视图与 JSON Lines 输出均已实现。host ASan/UBSan 测试、Python 自测与 ARM 语法检查通过，**未做实机验证**。详见 `docs/06`。
- **cangaroo 兼容性（Phase 4/5）**：只读核查 WeAct cangaroo fork v0.2.4.3；Phase 5 重新逐项核对 `readMessage()`/`sendMessage()` 与全部实际发送命令，本固件的 VID/PID/序列号前缀、ASCII/增强帧、S/Y/M/H/f/F 命令、DLC 映射与响应期望均匹配；cangaroo 无终端电阻命令、不解析错误帧。**未发现需要修改固件的差异**。详见 `docs/07`。
- **串口协议文档与例程（Phase 5 后）**：`docs/08-串口协议解析与例程.md` 逐字段说明 ASCII SLCAN、`H1` 增强模式与二进制批量模式（命令/长度/DLC/CRC/错误码/时间戳/典型时序），并标注源码位置与待实机项。`examples/python/` 提供两个仅依赖标准库的例程（内存假设备 `--self-test`），`examples/c/` 提供可移植 C99 ASCII 行解析器与自测。
- **全盘复核（Phase 6）**：对比上游逐文件复核 Phase 0–6 改动；修复 ERROR_PASSIVE 中断未使能、CDC DeInit 在 ISR 内调用非 ISR 安全队列 API、USB TX 超时路径删除/重建消息池的 UAF 风险、RX 池满时 DeInit 双重释放与 NULL 端点武装、持续 RX 时 USB 任务被饿死的优先级问题、CAN 池稳态占用、ASCII ID/过滤器范围检查、Release 工程漏编 `App/Bsp` 等；详见 `docs/09-全盘复核报告.md`。仍未做目标编译与实机验证。`[未验证]`
- **目标构建与可靠性（Phase 7）**：新增 `firmware/Makefile`、Dockerfile、`scripts/build_arm.sh` 与 GitHub Actions；在本机 Docker（Ubuntu 22.04 + arm-none-eabi-gcc 10.3）实际构建成功：`text=55000, data=540, bss=31496`，RAM 32040/32768 B（97.78%），Flash 55580/131072 B（42.40%）。初次链接因新增功能溢出 RAM 296 B，FreeRTOS heap 20480→19456 后通过。新增 IWDG（32 kHz LSI，/32，RLR=4999，5 s；默认开启、编译期可关）、复位原因捕获（先读 RCC_CSR 后清、`.noinit` 保存）、设备信息记录 `0x0A/0x8A`（复位原因/IWDG/版本/heap/栈/uptime）、HAL/OS 返回值检查（失败不再 `while(1)`）。USB 身份支持 compat（0x0483:0x5740 + WeAct + `B2`+UID96）与 product（pid.codes 0x1209:0x0001 占位 + Juxi + UID96）两模式，附 Windows INF 模板。详见 `docs/10-构建与量产配置.md`。**目标构建成功不等于实机验证**。`[未上板]`
- **品牌配置与构建变体（Phase 9）**：品牌/版本/USB 身份集中到 `firmware/Source/App/juxi_brand.h`。compat 保留 `WeAct Studio` / `USB2CANV2 ComPort`、ST `0x0483:0x5740`、序列号 `B2`+UID96 与 `V` 响应 `WeAct Studio V1.0.0.0\r`；product 使用 `Juxi` / `Juxi USB2CANFD`、pid.codes `0x1209:0x0001` 占位、纯 UID96 与 `Juxi USB2CANFD V1.0.0\r`。实测 compat `text=55708, data=532, bss=31528`（RAM 32060/32768 B，97.84%），product `text=55672, data=528, bss=31528`（RAM 32056/32768 B，97.83%）；`strings` 验证两模式无交叉品牌。`[未上板]`
- **默认身份切换与发布合规（Phase 10）**：`make -C firmware` 默认构建 product（Juxi），产物 `firmware/build/firmware.elf/.hex/.map`；`make -C firmware compat` 是显式 WeAct 变体，产物 `firmware/build-compat/firmware-compat.elf/.hex/.map`；`make size` 默认 product，`make size-compat` 查看 compat。默认 product 的 `V` 响应为 `Juxi USB2CANFD V1.0.0\r`、`0x8A fw_version` 为 `1.0.0`；compat 仍为四段 `1.0.0.0`。原版 cangaroo 只识别 compat，需要 cangaroo 时必须显式构建 compat。**默认品牌改为 Juxi + 保留 WeAct 归属本身不新增 GPL 风险，但不等于"零法律风险"**：发布前必须完成 `docs/10 §4.7` 的 a–e（自有 VID/PID、ST USB 库 SLA0044 法务确认、Windows INF 签名、GPL-3.0 源码/安装信息交付、商标）。`[未上板]`
- **VID/PID 产品化（Phase 11）**：新增 `docs/11-VID-PID申请与产品化操作手册.md` 与 `tools/usb_identity.py`。当前 product 仍是 pid.codes 占位 `0x1209:0x0001`（位于保留段，明确不可用），`python3 -I tools/usb_identity.py --check --strict` 会按设计返回非零；申请、替换、Windows INF 签名、GPL 源码交付、SLA0044/商标/CE/FCC 法务清单和验收时间线见 `docs/11`。**申请与法务项均未完成，不能据此对外发货。** `[未完成]`
- **内存审计与静态 RAM 优化（Phase 12）**：关闭全工程未使用的软件定时器（`configUSE_TIMERS=0`，同时关闭 CMSIS 的 `configUSE_OS2_TIMER` / `configUSE_OS2_EVENTFLAGS_FROM_ISR` / `INCLUDE_xTimerPendFunctionCall`）、队列注册表（8→0），并把 `USBD_MAX_STR_DESC_SIZ` 512→128。product `text=54280, data=528, bss=28600`（RAM **29128/32768 B，88.89%**，余量 **3640 B**），compat `text=54316, data=532, bss=28600`（RAM **29132/32768 B，88.90%**，余量 **3636 B**）；静态 RAM 净减 2928 B、Flash 净减 1392 B。`configMAX_PRIORITIES` 因 CMSIS-RTOS2 无条件要求 56 而**未降**。**新发现（未改代码）**：按 DWARF 推算 FreeRTOS 运行时分配约 21.7 KB，可能超过 19,456 B heap 约 2.25 KB，需上板用 `0x8A` 的 `heap_free/heap_min` 确认；审计表、理由与后续建议见 `docs/12-内存占用优化.md`。`[未上板]`
- **Phase 13/14 与全盘评估（2026-11-06）**：Phase 13 关闭 `configUSE_NEWLIB_REENTRANT`，按 DWARF/heap_4 静态估算 6 个任务 TCB 省约 6.4 KB heap；Phase 14 把 TX ACK 改为“TXC ISR 计数 + canrxTask 分块发送、失败回加重试”，消除 ISR 内 `cdc_transmit()`。本次 Docker 实测 product `text=54040, data=528, bss=27528`（RAM 28056/32768 B，85.62%，余量 4712 B；Flash 54608/131072 B，41.66%），compat `text=54060, data=532, bss=27532`（RAM 28064/32768 B，85.64%，余量 4704 B；Flash 54632/131072 B，41.68%）。**Phase 14 全盘评估发现 P0：`ledrdyTask` 仅 128 B 栈，`osThreadFlagsWait`→`xTaskNotifyWait` 链 104 B + CM4F 上下文帧 64 B，首次阻塞即越过栈块约 48 B；另有 P1：`usbrxTask` 512 B 栈在 `E`/`V(error)` 的 newlib-nano `snprintf` 链上约 556 B、heap 未实测、USB TX 消费端丢包等。当前固件不能上板/出货，详见 `docs/13-全盘评估-Phase14.md`。** `[未上板]`
- **许可证**：参考仓库整体为 **GPL-3.0**。已确认接受 GPL 路线：可基于参考固件修改，衍生固件按 GPL-3.0 发布并提供完整源码；详见 `docs/05`。

## 许可证路线

参考仓库 `WeActStudio.USB2CANFDV2.SLCAN_Firmware` 使用 **GPL-3.0**。项目已确认接受 GPL-3.0 路线（2026-11-06）：`firmware/` 可以基于参考固件修改，衍生固件整体按 GPL-3.0 发布，随产品提供完整对应源码与安装信息；`reference/WeAct-USB2CANFDV2-Hardware/` 没有 license 文件，只能参考、不可复制。详见 `reference/README.md` 与 `docs/05-许可与合规决策.md`。

## 下一步

1. 阅读 `docs/03-待确认问题.md`，逐项拍板（P0 问题优先）。
2. 冻结 `docs/02-产品定位与需求草案.md` 中的候选规格。
3. 启动原理图设计与关键器件询价（CA-IS2062A、STM32G431CBT6 供货）。
4. **上板验收 Phase 23–30 的修复**：TX per-slot 台账/TXBCR abort、诊断停车的 IWDG 喂狗、解析器 1 s 行超时、H1 帧尾重同步/1 s 超时、CDC 类 OUT wLength、USB 端点地址保留位/越界、Phase 28 的异常/断言现场（`g_fault_record`）与 CRS、bMaxPower、C→O 会话代际、Phase 29 的变体重编、tick 回绕、bInterval 与非法 feature selector、Phase 30 的复合 USB 两个 COM 口与 USB↔UART 透传（R11/R12 改装、波特率跟随）；`0x8A` 的 `heap_free/heap_min`（预期约 1552 B）必须按 `docs/10 §6` 与 `tests/README §10` 实测；host 测试与目标构建通过不等于固件集成正确。Phase 14 评估中的栈 P0/P1 已在 Phase 15 修复（ledrdyTask 512 B、usbrxTask 1024 B、栈溢出检测）。需要 cangaroo 兼容时显式 `make -C firmware compat` 产出 `firmware/build-compat/firmware-compat.elf/.hex/.map`。
5. 同时建立 `docs/05` 的源码/发布合规流程；product 身份量产前按 `docs/11-VID-PID申请与产品化操作手册.md` 申请自有 VID/PID、用 `tools/usb_identity.py` 替换并校验、更新并签名 Windows INF、完成 GPL 源码交付与法务/商标/CE/FCC 检查，并按 `docs/10 §4.7` 完成发布前检查；取得 ST USB 库 SLA0044 与 GPL-3.0 兼容性的法务结论。
