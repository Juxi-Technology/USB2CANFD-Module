# USB2CANFD-Module

USB 转 CAN FD 模块（自研）—— 当前处于**立项 + 参考实现分析完成**阶段，尚未冻结产品规格、尚未开始原理图与固件。

## 一句话定位

面向嵌入式开发、汽车电子台架与工业现场调试的 USB 转 CAN FD 分析仪模块：隔离、USB 供电、跨平台，优先兼容主流 CAN 工具链。

## 当前状态

| 阶段 | 状态 | 说明 |
|---|---|---|
| 项目立项 | ✅ 完成 | 目录、参考仓库、分析文档已建立 |
| 参考实现分析 | ✅ 完成 | 见 `docs/01-参考项目分析.md` |
| 产品规格冻结 | ⏳ 等待决策 | 需回答 `docs/03-待确认问题.md` |
| 硬件设计 | ⬜ 未开始 | `hardware/` 为空 |
| 固件开发 | ⬜ 未开始 | `firmware/` 为空，仅占位 |
| 样机与验证 | ⬜ 未开始 | `out/` 用于构建产物与测试记录 |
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
│   └── 05-许可与合规决策.md       # GPL-3.0 路线决策、义务清单与发布流程
├── reference/
│   ├── README.md                 # 参考仓库许可证与使用方式
│   └── WeAct-USB2CANFDV2-SLCAN/  # 参考源码快照（GPL-3.0，可作为衍生固件基线）
├── firmware/                     # 自研固件（当前仅 .gitkeep）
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
- **许可证**：参考仓库整体为 **GPL-3.0**。已确认接受 GPL 路线：可基于参考固件修改，衍生固件按 GPL-3.0 发布并提供完整源码；详见 `docs/05`。

## 许可证路线

参考仓库 `WeActStudio.USB2CANFDV2.SLCAN_Firmware` 使用 **GPL-3.0**。项目已确认接受 GPL-3.0 路线（2026-11-06）：`firmware/` 可以基于参考固件修改，衍生固件整体按 GPL-3.0 发布，随产品提供完整对应源码与安装信息；`reference/WeAct-USB2CANFDV2-Hardware/` 没有 license 文件，只能参考、不可复制。详见 `reference/README.md` 与 `docs/05-许可与合规决策.md`。

## 下一步

1. 阅读 `docs/03-待确认问题.md`，逐项拍板（P0 问题优先）。
2. 冻结 `docs/02-产品定位与需求草案.md` 中的候选规格。
3. 启动原理图设计与关键器件询价（CA-IS2062A、STM32G431CBT6 供货）。
4. 固件以参考固件为基线（GPL-3.0），先修 `docs/04` 中的 P0/P1 缺陷，再做性能与功能；同时建立 `docs/05` 的源码/发布合规流程。
