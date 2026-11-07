# 13 全盘固件评估（Phase 14）

> 评估日期：2026-11-06
> 评估对象：仓库 `USB2CANFD-Module`，git `main`，HEAD `b8f3884`（17 次提交）
> 上游基线：`reference/WeAct-USB2CANFDV2-SLCAN/Source`（本地只读快照，未修改）
> 构建与测试环境：macOS + Docker `juxi-usb2canfd-firmware:local`
> （Ubuntu 22.04 + arm-none-eabi-gcc 10.3.1，`-O2 -g3`）；host 测试用
> Apple clang + ASan/UBSan。
> 方式：全部内联完成；未使用 workflow/子 agent/后台任务；未修改
> `reference/`；本报告主体未修改固件代码（Phase 15 修复见 §9）。
>
> **结论先行（Phase 14 评估时）：当前固件不能上板，更不能出货。** 静态栈分析发现
> `ledrdyTask` 的 128 B 栈在首次阻塞时必然越过任务栈块边界（P0，见
> §5.3），会破坏 FreeRTOS heap。host 测试与 ARM 构建全部通过，只证明
> “编解码逻辑和目标构建正确”，不证明运行时正确。
>
> **Phase 15 更新（2026-11-06）**：P0-01/P1-01 已按本报告建议在源码
> 修复（ledrdy 512 B、usbrx 1024 B），并启用
> `configCHECK_FOR_STACK_OVERFLOW=2` + 溢出 hook；P1-02 的两处
> `pvPortMalloc` 已判空。**仍未上板**，在完成 §6.4 HIL 前，
> “不能上板/不能出货”的结论仍然成立。修复细节与静态复核见 §9。
>
> **Phase 16 更新（2026-11-06）**：P1-03/P1-04 已在源码修复
> （USB TX 消费端不再超时清队列、检查提交返回值并退避重试；
> DeInit ISR 只置 pending，解析/批量状态移至 usbrxTask 任务上下文）。
> 目标构建与 host 回归通过，**仍未上板**；HIL 步骤见 §10。
>
> **Phase 17 更新（2026-11-06）**：独立复核发现的“断链/重枚举后旧会话
> USB 队列残留补发”（中等）已在源码修复：USB 消息携带会话代际，
> `usbtxTask`/`usbrxTask` 在任务上下文逐条归还旧代际消息；入队端拒绝
> 未配置会话产生的新消息。语义为“configured 但主机暂停读取 → 数据
> 保留；configured→unconfigured 断链/重枚举 → 旧会话丢弃”。目标构建
> 与 host 回归通过，**仍未上板**；HIL 步骤见 §11。
>
> **Phase 18 更新（2026-11-06）**：P-17-1（RX 池满 rearm token 可能被
> 会话 reset 吞掉，低–中）已在源码修复：token 只作为提示，
> `usb_rx_rearm_from_token()` 在临界区内按 `pClassData`/`dev_state`/
> `RxBuffer` 真实状态决定丢弃、立即重挂或保留重试。另更正栈帧文档
> （`usbtxTask` 72 B；`cdc_transmit` 0 B / `.part.0` 32 B）与 HIL 判据
> （会话 drain 不置 `ERR_USBTX_DROP`，但热插拔 merge→submit 窗口例外）。
> 目标构建与 host 回归通过，**仍未上板**；HIL 见 §11.6 与 §12。
>
> **Phase 19 更新（2026-11-06）**：P2-01/P2-02/P2-03/P2-04 与 P3
> token 加固已在源码修复：所有 `S`/`Y` 形式在 ON_BUS 下回 BEL 且不调用
> setter（F-10，F-15 未改）；`E` 响应补 CR（F-16）；0x82 的
> total/reported 增加计数代际与临界区快照/提交（P2-03）；RX FIFO0
> 回调改为 drain-loop（P2-04）；`SetRxBuffer()` 失败分支归还 rearm
> token。NOTICE 修改列表补至 Phase 19。目标构建与 host 回归通过，
> **仍未上板**；host 不覆盖 0x82/RX FIFO/token 路径，详见 §13。
>
> **Phase 21 更新（2026-11-07）**：Phase 20 引入的两个可靠性问题已在
> 源码修复：心跳改为 `watchdog_require()/release()` 按需覆盖，任务创建
> 失败只降级、不再进入 5 s 复位循环；`StartDefaultTask` 提高到
> `osPriorityHigh(40)`，避免持续 CAN RX 饿死喂狗任务。新增连续 3 次
> IWDG 复位 → 安全模式（CAN 禁止开通道、只监督默认任务、保留 USB
> 诊断）、`can_init()` 失败后的 `can_enable()`/`can_tx()` 门禁，以及
> `JUXI_IWDG_DEBUG_FREEZE` 宏。目标构建与 host 回归通过，**仍未上板**；
> 详见 §15，HIL 见 `docs/10 §6` 第 34–39 项。
>
> 标签与置信度：`[KNOWN]` 训练/规范/源码事实；`[COMPUTED]` 本次计算或
> 实测；`[INFERRED]` 推断；`[未上板]/[未实测]` 明确未验证。置信度：
> 高 ≥80%、中 50–80%、低 20–50%。本报告不使用 `[GUESS]`。

---

## 0. 结论摘要

| 项目 | 结论 | 证据/置信度 |
|---|---|---|
| 成熟度 | **原型可用（host 逻辑 + 目标构建）；上板不安全；不可量产** | P0 栈溢出 + 未上板 + 合规未闭环 `[COMPUTED/KNOWN，高]` |
| 能否出货 | **不能** | P0；VID/PID 占位；SLA0044/GPL 未确认；无 HIL `[KNOWN，高]` |
| ARM 构建 | product/compat 均通过；Flash 使用 41.66%/41.68%；静态 RAM 85.62%/85.64% | 本次 Docker 实测 `[COMPUTED，高]` |
| host 测试 | 5 个 C 测试 + 4 个 Python 自测 + C 例程全部 PASS | 本次实测 `[COMPUTED，高]` |
| 最大风险（Phase 14） | `ledrdyTask` 128 B 栈 → 首次阻塞即堆越界（P0）；**Phase 15 已修复为 512 B，待上板** | `.su` + 反汇编静态计算 `[COMPUTED，高；未上板]` |
| 第二风险（Phase 14） | `usbrxTask` 512 B 栈在 `E`/`V(error)` 的 newlib-nano `snprintf` 链上约 492 B，叠加 64 B 上下文帧后 556 B > 504 B 可用；**Phase 15 已修复为 1024 B，待上板** | `.su` + 反汇编 `[COMPUTED，高；未上板]` |
| Phase 15 修复 | ledrdy 512 B、usbrx 1024 B、`configCHECK_FOR_STACK_OVERFLOW=2` + hook、两处 `pvPortMalloc` 判空；静态栈余量约 336/448 B | §9 `[COMPUTED，高；未上板]` |
| 内存（Phase 15） | FreeRTOS heap 19456 B，静态估算需求 17768 B，余量 1680 B（8.6%）；heap 大小未改 | `docs/12 §8.3/§10`，未实测 `[COMPUTED，中高；未上板]` |
| 测试覆盖 | `slcan_bin`/`slcan_bulk` 真实实现覆盖好；USB 解析器、`can.c`、watchdog、device_info 无真实集成测试 | `[KNOWN，高]` |
| 合规 | GPL-3.0 文件齐全；NOTICE 修改列表已补至 Phase 21；VID/PID 为不可用占位 | `[KNOWN，高]` |

---

## 1. 现状盘点

### 1.1 git 阶段列表（17 次提交）

| # | 提交 | 主题 | 主要文件 |
|---:|---|---|---|
| 1 | `2bd379d` | 项目立项 | `docs/01–04`、`reference/README` |
| 2 | `d0d67e2` | fork + Phase 0 基线修复 | `App/slcan.c`、`Bsp/can.c`、`USB_Device/App/usbd_cdc_if.c`、`tests/host/*` |
| 3 | `6998605` | Phase 1 TX 事件驱动 + 批量协议骨架 | `App/slcan_bin.c/.h`、`Bsp/can.c`、`tests/host/slcan_bin_test.c` |
| 4 | `5ae229b` | Phase 2 批量模式接入 USB + 时间戳 | `slcan_bulk.c/.h`、`can.c`、`usbd_cdc_if.c`、`tools/juxi_canfd.py` |
| 5 | `5d751cd` | Phase 3 稳健性 + CRC v2 + autobaud + filters | `slcan_bin.c/.h`、`slcan_bulk.c`、`can.c`、`usbd_cdc_if.c` |
| 6 | `7ac482f` | Phase 4 错误事件/总线统计/时间同步 | `can.c`、`slcan_bin.c/.h`、`usbd_cdc_if.c` |
| 7 | `7813913` | Phase 5 cangaroo 兼容收尾 | `tools/juxi_canfd.py`、docs |
| 8 | `1591ec4` | 协议文档与例程 | `docs/08`、`examples/c`、`examples/python` |
| 9 | `86100f5` | Phase 6 全盘复核修复 | `can.c`、`usbd_cdc_if.c`、`slcan.c`、`.cproject`、`NOTICE` |
| 10 | `8f02970` | Phase 7 ARM 构建 + IWDG/复位原因/设备信息 | `Makefile`、`Dockerfile`、`ci.yml`、`watchdog.c/.h`、`device_info.c/.h`、`main.c`、`.ld` |
| 11 | `df20920` | Phase 8 查表优化 + ACK 批量化 | `slcan.c`、`can.c`、`tests/host/stubs/*`、`bench_ascii.c` |
| 12 | `8c8533f` | Phase 9 品牌集中化 + 构建变体 | `App/juxi_brand.h`、`usbd_desc.c/.h`、`Makefile`、`build_arm.sh` |
| 13 | `2472482` | Phase 10 默认 product 身份 + 合规清单 | `juxi_brand.h`、`Makefile`、`Dockerfile`、`ci.yml`、docs |
| 14 | `4e229cc` | Phase 11 VID/PID 手册 + 一致性工具 | `docs/11`、`tools/usb_identity.py` |
| 15 | `49c4cac` | Phase 12 静态 RAM 优化 | `FreeRTOSConfig.h`、`usbd_conf.h`、`docs/12` |
| 16 | `dc38e94` | Phase 13 关闭 newlib reent | `FreeRTOSConfig.h`、`docs/12` |
| 17 | `b8f3884` | Phase 14 TX ACK 计数化 | `can.c`、`usbd_cdc_if.c`、`docs/12` |

> 说明：Phase 6 对应 `86100f5`；没有单独的 “Phase 11 固件” 提交，
> `4e229cc` 是工具/文档提交。`[KNOWN，git log]`

### 1.2 相对上游的改动摘要

`diff -rq reference/WeAct-USB2CANFDV2-SLCAN/Source firmware/Source`：

| 类别 | 数量 | 说明 |
|---|---:|---|
| 共享文件有差异 | 13 | `slcan.c/.h`、`can.c/.h`、`main.c`、`FreeRTOSConfig.h`、`.ld`、`usbd_cdc_if.c/.h`、`usbd_desc.c/.h`、`usbd_conf.h`、`.cproject` |
| 仅 firmware 新增 | 9 | `slcan_bin.c/.h`、`slcan_bulk.c/.h`、`juxi_brand.h`、`device_info.c/.h`、`watchdog.c/.h` |
| 仅 reference 有 | 0 | 上游文件未被删除 |

逐文件改动行数（`diff -u` 的 `+/-` 行）：

| 文件 | + | − | 文件 | + | − |
|---|---:|---:|---|---:|---:|
| `App/slcan.c` | 199 | 169 | `Bsp/can.c` | 1307 | 101 |
| `App/slcan.h` | 5 | 2 | `Bsp/can.h` | 47 | 4 |
| `Core/Inc/FreeRTOSConfig.h` | 57 | 7 | `Core/Src/main.c` | 21 | 4 |
| `STM32G431CBTX_FLASH.ld` | 12 | 0 | `USB_Device/App/usbd_cdc_if.c` | 649 | 55 |
| `USB_Device/App/usbd_cdc_if.h` | 6 | 2 | `USB_Device/App/usbd_desc.c` | 30 | 26 |
| `USB_Device/App/usbd_desc.h` | 32 | 1 | `USB_Device/Target/usbd_conf.h` | 8 | 1 |
| `.cproject` | 6 | 0 | | | |

新增文件规模：`slcan_bin.c` 1565 行、`slcan_bin.h` 582 行、
`slcan_bulk.c` 452 行、`slcan_bulk.h` 104 行、`juxi_brand.h` 75 行、
`device_info.c` 117 行、`watchdog.c` 91 行（含头文件合计 3068 行）。
`[COMPUTED，diff/源码行数]`

### 1.3 当前功能清单

| 能力 | 状态 | 入口/证据 |
|---|---|---|
| ASCII SLCAN `O/C/S/Y/M/A/H/f/F/t/T/r/R/d/D/b/B` | 已实现 | `App/slcan.c:171-707` |
| ASCII `V` / `E` / `X` | `V` 可用；`E` 可用（Phase 19 起响应带 CR）；`X` 恒 BEL | `slcan.c:484-541` |
| 增强模式 `H1`（`0x80+cmd` 二进制帧） | 已实现 | `slcan.c:709-936`；`usbd_cdc_if.c:1015-1024,1134-1169` |
| 二进制批量协议 v1/v2 | 已实现 | `slcan_bin.c/.h`、`slcan_bulk.c/.h` |
| TX 批量 `0x01` / RX 上报 `0x02` | 已实现 | `usbd_cdc_if.c:646-713`、`can.c:1591-1610` |
| 统计 `0x03/0x83`、TX 完成 `0x82`、错误 `0x84` | 已实现 | `can.c:876-929,1615-1666` |
| 自动波特率 `0x05/0x85` | 已实现 | `can.c:992-1099` |
| 过滤器 `0x06/0x86` | 已实现（仅 OFF_BUS） | `can.c:1388-1406`、`usbd_cdc_if.c:748-780` |
| 错误事件 `0x07/0x87`、总线统计 `0x08/0x88` | 已实现 | `can.c:1853-1960`、`can.c:891-929` |
| 时间同步 `0x09/0x89` + 32 位扩展时间戳 | 已实现 | `can.c:933-958,1786-1795` |
| 设备信息 `0x0A/0x8A` | 已实现 | `device_info.c:95-117`、`slcan_bin.c:1404-1474` |
| IWDG 5 s + 复位原因 + `.noinit` | 已实现（未上板） | `watchdog.c`、`device_info.c`、`.ld:168-180` |
| USB 双身份（product/compat） | 已实现 | `juxi_brand.h`、`usbd_desc.c/.h` |
| Makefile/Docker/CI/CubeIDE 工程 | 已实现 | `Makefile`、`Dockerfile`、`ci.yml`、`.cproject` |
| 主机工具/例程/文档 | 已实现 | `tools/juxi_canfd.py`、`tools/usb_identity.py`、`examples/`、`docs/06–12` |

---

## 2. 正确性复审（重点 Phase 7–14）

### 2.1 `Bsp/watchdog.c`

| 检查项 | 结论 | 证据/标签 |
|---|---|---|
| IWDG 时钟与超时 | LSI 32 kHz、PR=3（/32）、RLR=4999 → 5.000 s；编译期 `#error` 校验公式 | `watchdog.c:18-32` `[KNOWN/COMPUTED，高]` |
| 启动顺序 | `0x5555` → 等 PVU → PR → 等 PVU → RLR → 等 RVU → `0xAAAA` → `0xCCCC`；顺序与 RM 一致 | `watchdog.c:44-58` `[KNOWN，高]` |
| 喂狗条件 | 仅 `StartDefaultTask` 调用；要求 `canrxTask` 心跳 ≤1000 ms | `watchdog.c:74-90`、`main.c:370-371` `[KNOWN，高]` |
| 心跳位置 | `can_rx_process()` 顶层与内层 RX 循环每帧更新，空闲 50 ms 超时也更新 | `can.c:1677-1714` `[KNOWN，高]` |
| 复位原因时机 | `device_info_init()` 在 `main()` 第一行、`HAL_Init()` 之前读 `RCC->CSR`，读完清 `RMVF` | `main.c:91-95`、`device_info.c:62-83` `[KNOWN，高]` |
| `.noinit` 保持 | `.noinit (NOLOAD)` 位于 `.bss` 之后；启动代码只清 `_sbss.._ebss`；hex 未包含该段 | `.ld:168-180`、`startup_stm32g431cbtx.s:86-88`、`firmware.map:8287-8291` `[COMPUTED，高]` |
| 覆盖率 | **不覆盖** 早期初始化（`HAL_Init`/`SystemClock_Config`/`MX_USB_Device_Init`）、`usbrxTask`、`usbtxTask`、`cantxTask` | `main.c:339-354`、`usb_device.c:73-85` `[KNOWN，高]` |
| 早期失败 | `Error_Handler()` 关中断死循环；若发生在 `can_init()`（IWDG 启动）之前，无看门狗复位 | `main.c:402-411`、`usb_device.c:73-85` `[KNOWN，高]` |
| LSI 偏差 | 5 s 是 32 kHz 标称值；实际超时需上板测 | `[未上板]` |

**结论**：IWDG 的公式、启动序列、心跳耦合在源码层面正确；主要缺口是
覆盖范围（早期初始化/USB 任务）和早期 `Error_Handler` 无复位。`[COMPUTED，高]`

### 2.2 `Bsp/device_info.c`

| 检查项 | 结论 | 证据/标签 |
|---|---|---|
| 读取顺序 | 先读 `RCC->CSR` 到局部变量，再解码，再写 `.noinit`，最后清 `RMVF` | `device_info.c:62-83` `[KNOWN，高]` |
| 字段编码 | `reset_cause` 位掩码与 `slcan_bin.h:345-352` 一致；`iwdg_enabled` 取 `watchdog_is_enabled()` | `device_info.c:37-59,95-106` `[KNOWN，高]` |
| 版本字段 | `fw_version[8]`，product `"1.0.0"`、compat `"1.0.0.0"`，NUL 填充 | `juxi_brand.h:49-69`、`device_info.c:107-110` `[KNOWN，高]` |
| 错误寄存器暴露 | 0x8A 不包含 `can_init_errors`；只能调试器读 `can_get_init_errors()`；`V` 附带 `error_reg()` | `can.h:127-134`、`slcan.c:470-493` `[KNOWN，高]` |
| 潜在问题 | 上电时 `.noinit` 内容随机，magic 只有 32 位；概率 2^-32，可忽略 | `device_info.c:67-75` `[COMPUTED，高]` |
| 潜在问题 | `boot_count` 只在 magic 命中时递增，最大 0xFF；无清零命令 | `device_info.c:69-75` `[KNOWN，中]` |

**结论**：复位原因捕获顺序正确；`.noinit` 链接布局经 map/hex 核实。
未发现新的内存安全问题。`[COMPUTED，高]`

### 2.3 `Bsp/can.c`（Phase 7–14 重点）

#### 2.3.1 Phase 14 ACK 计数与 `can_tx_ack_flush`

| 检查项 | 结论 | 证据/标签 |
|---|---|---|
| ISR 是否还调用 `cdc_transmit` | TXC/错误 ISR 只累加计数并释放信号量；`cdc_transmit` 调用点全部在任务上下文 | `can.c:1962-2007,1900-1960`；`grep cdc_transmit` `[KNOWN，高]` |
| ISR 临界区 | `taskENTER_CRITICAL_FROM_ISR()`；FDCAN IRQ 优先级 6 ≥ `configMAX_SYSCALL_INTERRUPT_PRIORITY=5` | `can.c:1994-1996`、`stm32g4xx_hal_msp.c:130-133`、`FreeRTOSConfig.h:195` `[KNOWN，高]` |
| 并发保护 | `can_tx_ack_flushing` + `taskENTER_CRITICAL` 防 canrxTask/usbrxTask 并发使用同一 64 B 缓冲 | `can.c:149-161,228-230` `[KNOWN，高]` |
| 失败回加 | 失败时把本块及剩余 CR 和全部 BEL 加回；只在 epoch 未变且非 bulk 时回加 | `can.c:181-195,215-223` `[KNOWN，高]` |
| 代际清理 | `can_tx_ack_clear()` 清零计数并递增 `epoch`；在途 flush 每块检查 epoch/bulk | `can.c:236-254,167-174` `[KNOWN，高]` |
| uint32 回绕 | 1 Mbps 经典 8 B 约 6.8 天、125 kbps 约 55 天；只影响主机 ACK 计数 | `can.c:111-114` `[COMPUTED，高]` |
| BEL 计数 | 仅在 `can_tx_frame_count > 0` 时累加；每个协议错误回调一个 BEL | `can.c:1929-1946` `[KNOWN，高]` |
| 模式切换在途块 | 最多一个 ≤64 B 块可能在切到 bulk 后完成；主机必须忽略非 `0x55` 字节 | `can.c:163-231`、`docs/12 §9.1` `[KNOWN，高]` |
| **0x82 计数竞态** | `can_bulk_send_tx_done()` 读 `total/reported` 与写 `reported` 未同步；usbrxTask 在 autobaud/关通道时重置计数可造成下一次 `0x82` 的 `completed` 下溢成巨大值 | `can.c:52-54,1615-1641,764-816,825-857` `[COMPUTED，中]` |
| **BEL/CR 记账漂移** | `can_tx_frame_count` 在 TXC 与错误回调分别递减；A1 自动重传下同一帧可能产生多次 BEL/CR；计数漂移后 BEL 的 gate 可能失准 | `can.c:1504-1552,1929-1946,1962-2007` `[INFERRED，中]` |
| 安全结论 | 未发现新的内存越界/双重释放；ACK 缓冲 64 B ≤ `usb_tx_msg_buf_t.data[139]` | `usbd_cdc_if.c:42-46,1269-1315` `[KNOWN，高]` |

**Phase 14 的正确性判断**：ISR 不再触碰 USB 池/队列，方向正确；
`cdc_transmit` 失败重试与代际清理逻辑自洽。残余风险在 USB 消费端
（F-08，见 §4.4）和 `0x82` 计数竞态（低危）。

#### 2.3.2 模式切换、暂停/恢复、错误队列

| 检查项 | 结论 | 证据/标签 |
|---|---|---|
| `can_disable()` 顺序 | 先置 `OFF_BUS` → 暂停 TX 任务 → 关 NVIC → 清错误队列 → Stop/DeInit → 切 bulk 0 → 清 TX/RX 队列 → 恢复 TX 任务 | `can.c:764-816` `[KNOWN，高]` |
| 暂停期间持有 tx_msg | cantxTask 恢复后检查 `bus_state != ON_BUS`，释放并计数；不会带进下一次会话 | `can.c:1494-1501` `[KNOWN，高]` |
| RX 队列并发消费 | canrxTask 与 `can_drain_rx_queue()` 可能并发，但每条消息只被一个消费者取到；不会双重释放 | `can.c:746-761` `[KNOWN，中高]` |
| 关闭后残留帧 | canrxTask 可能已取走消息，`C` 响应后才上报；顺序问题，不是内存安全问题 | `can.c:1704-1738` `[INFERRED，中]` |
| 错误队列 ISR 安全 | `xQueueSendToBackFromISR`；队列满只增 `can_err_drop_count`；`can_err_drain_queue()` 检测 IPSR | `can.c:283-289,391-420` `[KNOWN，高]` |
| 自动波特率 | OFF_BUS 下逐速率 `can_enable()`→监听 `timeout`→`can_disable()`；`can_rx_suppress` 阻止上报；最多 9×500 ms = 4.5 s | `can.c:992-1099` `[KNOWN，高]` |
| 过滤器 | 1 标准 + 1 扩展 mask 过滤器；`can_set_*_filter()` 仅 OFF_BUS 保存；`can_enable()` 写入硬件 | `can.c:615-637,1388-1406` `[KNOWN，高]` |
| 全局过滤器 | `FDCAN_REJECT` 非匹配 + `FDCAN_FILTER_REMOTE`（接受远程帧）；默认 id/mask=0 的语义需上板确认 | `can.c:634-637`、`docs/08 §2.5` `[KNOWN，中；mask 极性未实测]` |

#### 2.3.3 RX 路径

| 检查项 | 结论 | 证据/标签 |
|---|---|---|
| 池耗尽 | 读走丢弃并 `can_rx_pool_drop_count++`；不会堵死 FIFO | `can.c:1821-1828` `[KNOWN，高]` |
| 软件队列满 | 释放块并 `can_rx_enqueue_drop_count++` | `can.c:1837-1841` `[KNOWN，高]` |
| FIFO 溢出 | 启用 `RX_FIFO0_MESSAGE_LOST` 并计数 | `can.c:642-647,1800-1805` `[KNOWN，高]` |
| 时间戳扩展 | HAL 先 RX 回调后 TSW；`slcan_bin_extend_timestamp()` 三分支；已有 host 测试 | `can.c:1786-1795`、`slcan_bin_test.c` `[KNOWN，高]` |
| **FIFO 只读一帧** | HAL 每个 IRQ 只回调一次，回调只 `HAL_FDCAN_GetRxMessage()` 一次；若 FIFO 已累积多帧且 RF0N 是事件标志，剩余帧可能等到下一帧才读 | `can.c:1797-1851`、HAL `stm32g4xx_hal_fdcan.c:2985-2998` `[INFERRED，中；需上板]` |
| **RX 上报 USB 入队失败** | `can_rx_encode_bin()`/ASCII 路径忽略 `cdc_transmit()` 返回值；帧已释放，无逐帧重试/计数；仅 `ERR_FULLBUF_USBTX` 全局位 | `can.c:1591-1610,1730-1735`、`usbd_cdc_if.c:1269-1315` `[KNOWN，高]` |

### 2.4 `USB_Device/App/usbd_cdc_if.c`

| 检查项 | 结论 | 证据/标签 |
|---|---|---|
| 任务优先级 | usbtx/usbrx = `AboveNormal2`（34），高于 canrx/cantx（33）；原因：持续 RX 时 USB 任务不能被饿死 | `usbd_cdc_if.c:63-79`、`docs/09 F-04` `[KNOWN，高]` |
| TX 超时池处理 | 100 ms 超时只清空队列并归还块，不再删除/重建池 | `usbd_cdc_if.c:592-611` `[KNOWN，高]` |
| **TX 消费端丢包** | `USBD_CDC_TransmitPacket()` 返回值未检查；BUSY/FAIL 时整批丢失；100 ms 超时清空最多 32 条已入队消息；ACK 的“重试”只保证入队，不保证送达 | `usbd_cdc_if.c:563-611` `[KNOWN，高]` |
| RX 端点重挂 | 池满/分配失败时显式 `SetRxBuffer(NULL)` 并释放 lock 信号量；usbrxTask 处理完再 re-arm；避免 DeInit 双重释放 | `usbd_cdc_if.c:421-462,1180-1199` `[KNOWN，高]` |
| `CDC_DeInit_FS` | USB ISR 上下文；`can_set_bulk_mode(0)` 的 flush 返回、clear 用 ISR 临界区、错误队列清空跳过；`osMemoryPoolFree` 对 NULL/静态缓冲安全 | `usbd_cdc_if.c:309-330`、`can.c:143-145,236-254,283-289` `[KNOWN，高]` |
| 批量解析器 | 进入协商 v1/v2、50 ms 超时、CRC、半帧 100 ms 超时；`slcan_bulk` 缓冲 301 B，最长记录 301 B | `usbd_cdc_if.c:1033-1105,1201-1238`、`slcan_bulk.h:44-48` `[KNOWN，高]` |
| `cdc_transmit` 返回值 | 池/队列满返回 0；调用方大多忽略（RX/ACK 除外）；ACK 路径会重试 | `usbd_cdc_if.c:1269-1315`、`can.c:181,215,1635` `[KNOWN，高]` |
| **未检查 pvPortMalloc** | usbtx `tx_buf = pvPortMalloc(1390)`、usbrx `data = pvPortMalloc(139)` 未判 NULL；heap 不足时 memcpy 到 NULL → HardFault | `usbd_cdc_if.c:557,983` `[KNOWN，高]` |
| **解析状态 ISR 竞态** | `CDC_DeInit_FS()`（USB ISR）复位 `usbrx_parse_state`、`bulk_proto`、`bulk_enter_v2_len`、`bulk_enter_pending_ms` 和 `slcan_bulk` 静态状态，而 usbrxTask 可能正在使用；这些变量未加 `volatile`/临界区 | `usbd_cdc_if.c:122-133,309-330,972-1240`、`slcan_bulk.c:25-41` `[INFERRED，中；F-31 仍开]` |
| **bulk 进入竞态** | `bulk_enter()` 先 `can_set_bulk_mode(1)`，再置 `bulk_mode_active=1`；USB ISR 可在两步之间执行 `can_set_bulk_mode(0)`，造成“USB 侧 bulk、CAN 侧 ASCII”的不一致，设备可能忽略 ASCII 直到 0x7F/重插 | `usbd_cdc_if.c:866-890,309-330`、`can.c:825-857` `[INFERRED，中]` |
| 死代码 | `CDC_Transmit_FS()` 忙等 `while (hcdc->TxState);` 无调用者；`UserRx/TxBufferFS` 未引用；`#if 0` 测试任务 | `usbd_cdc_if.c:475-490,517-614` `[KNOWN，高]` |

### 2.5 FreeRTOS 与内存配置

| 检查项 | 结论 | 证据/标签 |
|---|---|---|
| `configUSE_TIMERS=0` | 全工程无 `osTimer*`；配套关闭 `configUSE_OS2_TIMER`/`INCLUDE_xTimerPendFunctionCall`/`configUSE_OS2_EVENTFLAGS_FROM_ISR` | `FreeRTOSConfig.h:106-119,146-167` `[KNOWN，高]` |
| `configUSE_NEWLIB_REENTRANT=0` | 6 个动态任务省 6384 B heap；代价：stdio/errno 全局共享；当前只有 usbrxTask 的 `snprintf`（`V(error)`/`E`） | `FreeRTOSConfig.h:121-143`、`slcan.c:481,504` `[KNOWN，高]` |
| `configMAX_PRIORITIES=56` | CMSIS-RTOS2 包装层强制；实际最高 34；降优先级不可行 | `FreeRTOSConfig.h:69-74` `[KNOWN，高]` |
| `configQUEUE_REGISTRY_SIZE=0` | 未使用队列注册表 | `FreeRTOSConfig.h:90-92` `[KNOWN，高]` |
| 栈溢出检测 | 未定义 `configCHECK_FOR_STACK_OVERFLOW`，默认 0 | `FreeRTOS.h:397-398` `[KNOWN，高]` |
| malloc 失败钩子 | 未定义 `configUSE_MALLOC_FAILED_HOOK`，默认 0 | `FreeRTOS.h:737-738` `[KNOWN，高]` |
| `configASSERT` | 关中断死循环；IWDG 已启动时会 5 s 复位，未启动时永久挂起 | `FreeRTOSConfig.h:203-207` `[KNOWN，高]` |
| 任务栈（字节，Phase 14） | default 512、ledrdy **128→512**、cantx 512、canrx 512、usbtx 512、usbrx 512→1024 | `main.c:56-66`、`can.c:443-455`、`usbd_cdc_if.c:63-79` `[KNOWN，高]` |
| `USBD_MAX_STR_DESC_SIZ` | 512→128；当前最长 compat product 36 B，安全；`USBD_GetString()` 无边界检查 | `usbd_conf.h:70-80` `[KNOWN，高]` |

### 2.6 品牌/USB 身份一致性

| 检查项 | 结论 | 证据/标签 |
|---|---|---|
| 单一事实源 | `juxi_brand.h` 选择 VID/PID、字符串、版本、序列号前缀 | `juxi_brand.h:37-75` `[KNOWN，高]` |
| product 默认 | VID:PID `0x1209:0x0001`（pid.codes 占位）、`Juxi`/`Juxi USB2CANFD`、裸 UID96、V `Juxi USB2CANFD V1.0.0\r` | `juxi_brand.h:51-59` `[KNOWN，高]` |
| compat 显式 | `0x0483:0x5740`（ST）、`WeAct Studio`/`USB2CANV2 ComPort`、`B2`+UID96、V `WeAct Studio V1.0.0.0\r` | `juxi_brand.h:60-69` `[KNOWN，高]` |
| 0x8A 版本 | product `"1.0.0"`、compat `"1.0.0.0"` | `juxi_brand.h:57,66`、`device_info.c:107-110` `[KNOWN，高]` |
| serial 长度 | product 50 B、compat 54 B；`Get_SerialNum()` 写入 24/26 个 UTF-16 字符，无越界 | `usbd_desc.h:84-85`、`usbd_desc.c:339-362` `[COMPUTED，高]` |
| strings 隔离 | product：`Juxi` 7 次、`WeAct` 0 次；compat：`Juxi` 0 次、`WeAct` 5 次 | 本次 `strings` 实测 `[COMPUTED，高]` |
| INF | `USB\VID_1209&PID_0001[&MI_00]`；4 条硬件 ID；未签名；`CatalogFile` 占位 | `juxi_usb2canfd.inf` `[KNOWN，高]` |
| 一致性工具 | `usb_identity.py --check --strict` 返回 2，并警告 `0x0001` 位于 pid.codes 保留段 | 本次实测 `[COMPUTED，高]` |

---

## 3. 内存与构建

### 3.1 目标构建（Docker ARM，实测）

命令：

```sh
firmware/scripts/build_arm.sh                 # product
USB_IDENTITY=compat firmware/scripts/build_arm.sh
```

环境：Docker `juxi-usb2canfd-firmware:local`，Ubuntu 22.04，
arm-none-eabi-gcc 10.3.1，`-O2 -g3`。`[COMPUTED，高]`

| 身份 | text | data | bss(size) | RAM（data+bss） | RAM 余量 | Flash（linker） |
|---|---:|---:|---:|---:|---:|---:|
| product | 54040 | 528 | 27528 | **28056 / 32768（85.62%）** | **4712 B** | **54608 / 131072（41.66%）** |
| compat | 54060 | 532 | 27532 | **28064 / 32768（85.64%）** | **4704 B** | **54632 / 131072（41.68%）** |

- `bss(size) = .bss + .noinit(12) + ._user_heap_stack(2048/2052)`；
  与 `arm-none-eabi-size -A` 的 section 和一致。`[COMPUTED，高]`
- 静态 RAM 余量 4712/4704 B 是 32 KB 区域减去 used size 后的空闲；
  used size 中已包含链接脚本固定预留的 `._user_heap_stack` 2048/2052 B
  （1 KiB C heap + 1 KiB MSP 栈检查）。FreeRTOS 任务栈在 `ucHeap` 内，
  不占这块。`[COMPUTED，高]`
- Flash 余量充足（约 76 KB）；RAM/heap 才是约束。`[COMPUTED，高]`
- `.noinit` 在 hex 中未出现（最后数据记录到 `0x0800D54F`），
  `NOLOAD` 生效。`[COMPUTED，高]`

### 3.2 Top RAM 符号（product，`nm -S --size-sort`）

| # | 符号 | 段 | 大小 | 说明 |
|---:|---|---|---:|---|
| 1 | `ucHeap` | .bss | 19456 | FreeRTOS heap_4 |
| 2 | `pxReadyTasksLists` | .bss | 1120 | 56 优先级 × 20 B |
| 3 | `hpcd_USB_FS` | .bss | 732 | USB PCD 句柄 |
| 4 | `hUsbDeviceFS` | .bss | 720 | USB Device 句柄 |
| 5 | `mem.0` | .bss | 544 | `USBD_static_malloc()` CDC 类数据 |
| 6 | `Idle_Stack.2` | .bss | 512 | CMSIS 静态 idle 栈 |
| 7 | `bulk_tx_frames` | .bss | 304 | 批量 TX 4 帧暂存 |
| 8 | `bulk_buf` | .bss | 301 | 批量 RX 记录缓冲 |
| 9 | `hfdcan1` | .bss | 256 | FDCAN 句柄 |
| 10 | `can_rx_ascii_buf` | .bss | 139 | ASCII RX 编码缓冲 |
| 11 | `USBD_StrDesc` | .bss | 128 | 字符串描述符转换缓冲 |
| 12 | `impure_data` | .data | 96 | newlib 全局状态 |

### 3.3 FreeRTOS heap 估算（未实测）

沿用 `docs/12 §8.3` 的 DWARF/heap_4 口径：

> **口径说明**：下表是 Phase 14（ledrdy 128 B / usbrx 512 B）的估算；
> Phase 15 栈加大后为 17768 B / 余量 1680 B，见 §9.4。

| 对象 | 数量 | 实际占用 | 小计 |
|---|---:|---:|---:|
| 任务 TCB（`TCB_t` 92 + 头/对齐） | 6 | 104 | 624 |
| 任务栈（5×512 + 1×128 + 头） | 6 | 520 / 136 | 2736 |
| 队列（5 个） | 5 | 216×4 + 344 | 1208 |
| 信号量（4 个） | 4 | 88 | 352 |
| 内存池控制块（4 个） | 4 | 128 | 512 |
| 内存池数组（USB TX 32×140、USB RX 32×64、CAN TX 16×100、CAN RX 16×108） | 4 | 4488+2056+1608+1736 | 9888 |
| usbtx `tx_buf` / usbrx `data` | 2 | 1400 / 152 | 1552 |
| **合计** | | | **16872** |

- （Phase 14 口径）可用初值 19456 − 8 = 19448 B；余量
  **2576 B（13.2%）**。`[COMPUTED，中高；未上板]`
- 初始化阶段所有分配单调递增、无中间释放，碎片风险低；
  运行期消息池只操作预分配数组，不再进 heap。`[INFERRED，中]`
- **未实测**：必须用 0x8A 的 `heap_free/heap_min` 验证；健康判据建议
  两者 ≥1.5–2 KB。`[未上板]`
- **[Phase 15 已应用]** ledrdy 128→512、usbrx 512→1024，heap 需求
  +896 B → 17768 B / 可用 19448 B，余量 **1680 B（8.6%）**。
  未改 `configTOTAL_HEAP_SIZE`；上板读 `heap_min`，若 <1.5 KB 按
  `docs/12 §8.6` 处理。`[COMPUTED，中高；未上板]`

### 3.4 任务栈静态分析（本次新增的关键发现）

以实际 `-O2` 构建的 `.su` 与 ELF 反汇编为准：

| 任务 | 分配栈（字节） | 最深静态调用链 | 链上帧 | 加 64 B 上下文帧 | 结论 |
|---|---:|---|---:|---:|---|
| `ledrdyTask` | **128** | `ledrdyTask`→`osThreadFlagsWait`→`xTaskNotifyWait` | 16+48+40 = **104** | **168** | **P0：可用约 120 B，溢出约 48 B** |
| `usbrxTask`（E/V-error） | 512 | `usbrxTask`→`slcan_parse_str`→`sniprintf`→`_svfiprintf_r`→`_printf_i`→`_printf_common` | 88+32+128+152+52+40 = **492** | **556** | **P1：可用约 504 B，临界/溢出** |
| `canrxTask` | 512 | `can_rx_process`→`can_tx_ack_flush`→`cdc_transmit` | 56+40+32 = 128 | 192 | 余量充足 |
| `cantxTask` | 512 | `can_tx_process_once`→HAL FDCAN | 80+20+4 = 104 | 168 | 余量充足 |
| `usbtxTask` | 512 | `usbtxTask`→memcpy/USBD | 48+… | <256 | 余量充足 |
| `StartDefaultTask` | 512 | `StartDefaultTask`→`can_init`/`cdc_task_init`/USB init | 8+32+24+… | <300 | 余量充足 |

`[COMPUTED，高；基于实际 .su 与反汇编；未上板]`

**ledrdyTask 计算细节**：
- 栈块 128 B；`pxPortInitialiseStack()` 初始帧 17 words = 68 B，
  8 B 对齐后任务起始 SP 距栈底约 120 B。`[COMPUTED]`
- 任务第一句 `osThreadFlagsWait(0xff, osFlagsWaitAny, 100)` 在无
  pending flag 时进入 `xTaskNotifyWait` 阻塞；调用帧 104 B 已把 SP
  推到距栈底约 16 B。`[COMPUTED]`
- 阻塞时 `portYIELD_WITHIN_API()` 触发 PendSV：硬件异常帧 32 B +
  R4–R11 32 B = 64 B，SP 越过栈底约 48 B。`[COMPUTED]`
- 该栈块由 `pvPortMalloc(128)` 分配，越界写入 heap 块头/相邻块；
  `configCHECK_FOR_STACK_OVERFLOW=0` 不会拦截。`[KNOWN]`

**usbrxTask 计算细节**：
- 512 B 栈，8 B 对齐后可用约 504 B。`[COMPUTED]`
- `E` 命令无条件走 `snprintf`；`V` 在 `error_reg()!=0` 时走
  `snprintf`。`[KNOWN]`
- newlib-nano `sniprintf` 帧 128 B、`_svfiprintf_r` 152 B、
  `_printf_i` 52 B、`_printf_common` 40 B；与 usbrxTask/`slcan_parse_str`
  叠加 492 B。`[COMPUTED]`
- 1 kHz SysTick 或 USB ISR 在 `snprintf` 期间抢占即再加 64 B；512 B
  栈不可能长期承受。`[COMPUTED]`

> **[Phase 15 复核]** 新栈下：ledrdy 512 B（链 168 B，余约 336 B）；
> usbrx 1024 B。本次按同一 Docker 工具链重新反汇编 `libc_nano.a`，
> newlib 帧为 `sniprintf` 128 + `_svfprintf_r` 160 + `_printf_i` 64 +
> `_printf_common` 32，叠加 usbrxTask 88 + slcan_parse_str 32 =
> **504 B**，加 64 B 上下文 = 568 B，余约 448 B。评估报告的 492 B
> 略低，但结论不变：512 B 栈不足，1024 B 有余量。详见 §9。

### 3.5 构建体系差异/漂移

| 维度 | Makefile/Docker | CubeIDE Debug | CubeIDE Release |
|---|---|---|---|
| 优化 | `-O2` | `-O3`（`.cproject:53-54`） | `-Os`（`.cproject:159-160`） |
| 源集合 | Core/Src、App、Bsp（filter-out `perf_counter.c`/`printf.c`）、USB、Drivers、FreeRTOS、USB 库 | sourceEntries 含 App/Bsp（`.cproject:100-107,205-212`）；`Bsp/perf_counter.c`、`printf.c` 仍编译 | 同 Debug |
| 宏 | `USE_HAL_DRIVER`、`STM32G431xx`、`DEBUG`、`USB_IDENTITY_PRODUCT`、`JUXI_IWDG_ENABLE` | 只有 `DEBUG`/`USE_HAL_DRIVER`/`STM32G431xx`；identity 默认 product、IWDG 默认 1 | 只有 `USE_HAL_DRIVER`/`STM32G431xx` |
| 链接 | `--gc-sections`、`nano.specs`、`nosys.specs` | `.cproject` 未显式列出；依赖 CubeIDE 默认 | 同 Debug |
| 工具链 | Docker 固定 gcc 10.3.1 | 本机 CubeIDE 工具链 | 同 Debug |
| 产物 | `firmware/build*/` | `Source/Debug/`（还跟踪了上游 hex） | `Source/Release/` |

- 两套构建都能生成可链接 ELF，但**不是逐字节可复现的同一二进制**；
  栈/heap 分析（尤其 newlib 版本与 `snprintf` 帧）只对 Docker 构建成立。
  `[KNOWN，高]`
- CubeIDE 两个配置都已包含 App/Bsp 源目录与 include 路径（Phase 6 修复
  保持有效）；未在 CubeIDE 中实际构建，无法确认其默认 `nano.specs`/
  `gc-sections` 行为。`[KNOWN/INFERRED，中]`
- `Source/Debug/WeAct-USB2CANFDV2.hex` 是上游预编译 hex（F-18），
  不是本仓库固件，绝不能用于烧录。`[KNOWN，高]`
- CI 使用 `ubuntu-latest` 的 `gcc-arm-none-eabi`，未固定版本；与 Docker
  10.3.1 可能不同，size/栈帧会漂移。`[INFERRED，中]`

---

## 4. 测试与验证覆盖

### 4.1 本次实际运行结果

| 测试 | 命令要点 | 结果 |
|---|---|---|
| `slcan_bin_test` | clang ASan/UBSan，真实 `slcan_bin.c` | **PASS**（含 100000 次解码/往返 fuzz） |
| `slcan_bulk_test` | clang ASan/UBSan，真实 `slcan_bulk.c`+`slcan_bin.c` | **PASS**（含 100000 次字节流/2000 条合法流 fuzz） |
| `slcan_overflow_test` | clang ASan/UBSan，**解析器镜像** | **PASS**（含 100000 次 fuzz） |
| `slcan_ascii_test`（compat） | clang ASan/UBSan，真实 `slcan.c` + stubs | **PASS** |
| `slcan_ascii_test`（product） | 同上 | **PASS** |
| `bench_ascii` | clang -O2，输出一致性 + 计时 | **PASS**；hex 3.98×、classic 1.26×、FD 64 B **0.28×** |
| `juxi_canfd.py --self-test` | Python 标准库 | **PASS** |
| `slcan_ascii_min.py --self-test` | 例程 | **PASS** |
| `bulk_binary_min.py --self-test` | 例程 | **PASS** |
| `usb_identity.py --self-test` | 工具自测 | **PASS** |
| C 例程 | `cc -std=c99 -Werror` | **PASS** |
| `usb_identity.py --check --strict` | product 身份 | **FAIL（exit 2）**，按设计：占位 VID/PID + 保留段警告 |

### 4.2 覆盖与缺口

| 模块/路径 | 覆盖情况 | 缺口/风险 |
|---|---|---|
| `slcan_bin.c` 编解码/CRC/设备信息 | 真实实现，ASan/UBSan + fuzz | 无 |
| `slcan_bulk.c` 状态机 | 真实实现，ASan/UBSan + fuzz | 无 |
| `slcan.c` ASCII 命令解析 | 真实实现 + stubs | Phase 19 起覆盖 ON_BUS 下 S/Y 拒绝与 OFF_BUS 生效、E 响应 CR；stub 仍不模拟真实 FDCAN setter/HAL |
| USB RX 解析器（`usbrxTask`） | **逐行镜像** `slcan_overflow_test.c` | 真实 `usbd_cdc_if.c` 未编译/未测试；改一处忘另一处会假 PASS |
| 批量分发/进入协商（`bulk_enter`/`bulk_exit`） | 镜像 + `slcan_bulk` 真实状态机 | 真实 `bulk_handle_event`/`bulk_enter` 未测 |
| `watchdog.c` | **无 host 测试** | 只能上板测 IWDG 复位/复位原因 |
| `device_info.c` | **无 host 测试** | 只能上板测 RCC->CSR/.noinit |
| `can.c` ACK/ISR/池/autobaud | **无 host 测试** | 依赖 FreeRTOS/HAL，未 mock；Phase 14 逻辑靠代码审查 |
| FreeRTOS 集成/heap/栈 | **无测试** | 本次静态发现 P0/P1 |
| USB 描述符/序列号 | `slcan_ascii_test` 只测 V 字符串；`usb_identity.py` 只查源码/INF | `usbd_desc.c` 的 serial 生成未测 |
| IWDG/复位/错误注入 | 无 | HIL 清单见 §6.4 |
| cangaroo 实机 | 无 | 只做源码核查（docs/07） |

**结论：host PASS ≠ 固件正确。** 现有测试证明的是编解码/状态机
边界安全与 ASCII 命令语义，不证明 HAL/FreeRTOS/USB 集成、时序、
栈/heap、IWDG 或 USB 热插拔。`[KNOWN，高]`

### 4.3 bench 口径问题

- `bench_ascii` 是 **host x86/arm64 微基准**，不是 Cortex-M4 周期。
  FD 64 B 在原生 `-O2` 下为 **0.28×**，原因是旧的两遍循环被 host
  clang 自动向量化，而查表循环不能；Cortex-M4 无此路径。
  `[COMPUTED，高]`
- 同一机器附加 `-fno-vectorize -fno-slp-vectorize` 时 FD 64 B 为
  2.29×；这只是补充口径，不是 MCU 结论。`[COMPUTED，中]`
- bench 不进 CI（运行时间依赖宿主）；`tests/README.md:248` 已说明
  0.28× 的向量化原因。`[KNOWN，高]`
- 结论：hex 查表是明确收益；帧编码在 MCU 上预期受益于单遍写入，
  但需要 DWT/实机复核。`[INFERRED，中]`

### 4.4 CI 覆盖

`.github/workflows/ci.yml` 覆盖：

- host C 测试（ASan/UBSan）、ASCII 双身份测试；
- Python 自测、C 例程；
- ARM product/compat 构建、size、strings 品牌隔离；
- 上传 ELF/HEX/MAP。

未覆盖：

- `bench_ascii`（有意不进 CI）；
- `usb_identity.py --check`（strict 会按设计失败）；
- `make IWDG=0`；
- CubeIDE Debug/Release 构建；
- 真实 USB 解析器/`can.c`/watchdog/device_info 的集成测试；
- HIL；CI 未在本机实际执行（本地按相同命令复跑通过）。`[KNOWN，高]`

---

## 5. 残留缺陷/风险清单

> 级别：P0 = 内存破坏/死机/无法启动；P1 = 功能错误、丢帧、协议失步、
> 构建失败；P2 = 兼容性/健壮性/合规；P3 = 可维护性/文档/风格。
> “新”表示本次评估首次量化或首次提出；“已知”表示 docs/04/09/10/12
> 已记录但仍未关闭。

### 5.1 P0

| ID | 问题 | 证据 | 影响 | 建议 | 上板? |
|---|---|---|---|---|---|
| **P0-01** | `ledrdyTask` 128 B 栈不足以容纳 `osThreadFlagsWait`/`xTaskNotifyWait` 调用链 + Cortex-M4F 上下文帧；首次阻塞即越过栈块约 48 B | `main.c:63-66,290`；`.su`：16+48+40；CM4F 初始帧 68 B/可用 120 B；阻塞时 PendSV +64 B；`configCHECK_FOR_STACK_OVERFLOW=0` | FreeRTOS heap 块头/相邻块被覆盖；每次启动都可能随机 HardFault 或静默 heap 损坏；**阻断上板** | ledrdy 栈改 256–512 B；启用 `configCHECK_FOR_STACK_OVERFLOW=2`；或改成 `osDelay`/信号量等待并复核 `.su` | 修复后必须 |

> **Phase 15 状态（2026-11-06）**：P0-01 **已修复（待上板）**。
> `ledrdyTask` 栈 128→512 B；`configCHECK_FOR_STACK_OVERFLOW=2` +
> `vApplicationStackOverflowHook()` 已实现（任务名/`STOV` magic 写
> `.noinit` 后 `NVIC_SystemReset()`）。静态栈余量约 336 B；实机触发/
> 复位验证见 `docs/10 §6` 第 15 项。`[COMPUTED，高；未上板]`

### 5.2 P1

| ID | 问题 | 证据 | 影响 | 建议 | 上板? |
|---|---|---|---|---|---|
| **P1-01** | `usbrxTask` 512 B 栈在 `E`/`V(error)` 的 newlib-nano `snprintf` 链上约 492 B，叠加 64 B 上下文帧约 556 B > 504 B 可用 | `usbd_cdc_if.c:74-79,972`；`slcan.c:481,504`；`.su`：88+32+128+152+52+40；反汇编 `sniprintf`/`_svfiprintf_r`/`_printf_i`/`_printf_common` | 栈溢出→heap 损坏；E 命令必触发，V(error) 触发；随命令数/中断概率累积 | usbrx 栈 768/1024 B，或把 V/E 改为有界十六进制格式化（不用 snprintf）；HIL 读 `stack_usbrx` | 修复后必须 |
| **P1-02** | heap 需求 16872 B / 可用 19448 B 为静态估算，未上板；两块 `pvPortMalloc` 未判 NULL；无 malloc 失败钩子 | `FreeRTOSConfig.h:85`；`usbd_cdc_if.c:557,983`；`FreeRTOS.h:737-738`；`docs/12 §8.3` | 若估算偏差/碎片，`memcpy(NULL)` HardFault；USB 任务启动前失败，0x8A 也无法使用 | 上板读 `heap_free/heap_min`；加 NULL 检查 + `configUSE_MALLOC_FAILED_HOOK` | 必须 |
| **P1-03** | USB TX 消费端 100 ms 超时清空队列；`USBD_CDC_TransmitPacket()` 返回值未检查；BUSY/FAIL 整批丢失；Phase 14 的 ACK 重试只保证入队，不保证送达 | `usbd_cdc_if.c:563-611`；`docs/04` Phase 14 残余；`docs/07 §5.3` 的“不会静默丢失”需收窄 | host 暂停读取/USB 拥塞时丢 ACK、RX、响应；cangaroo 可能少 CR/丢帧 | 检查 `TransmitPacket` 返回值；BUSY 时保留队列/重试；增加消费端丢弃计数；HIL 主机暂停读取测试 | 必须 |
| **P1-04** | USB ISR 的 `CDC_DeInit_FS()` 复位非 volatile 解析/bulk 状态；`bulk_enter()` 的 `can_bulk_mode`/`bulk_mode_active` 两步写可被 ISR 插入，造成模式不一致 | `usbd_cdc_if.c:122-133,309-330,866-890,972-1240`；`slcan_bulk.c:25-41`；F-31 仍开 | 断链/重枚举边界可能解析错位；极端时 USB 侧 bulk、CAN 侧 ASCII，ASCII 命令被忽略到 0x7F/重插 | ISR 只置 `deinit_pending`，由 usbrxTask 在任务上下文复位；或用临界区/原子状态机 | 必须（HIL 热插拔） |

> **Phase 15 状态（2026-11-06）**：
> - P1-01 **已修复（待上板）**：usbrxTask 栈 512→1024 B；本次重新统计
>   snprintf 链 504 B + 64 B 上下文 = 568 B，静态余量约 448 B。
> - P1-02 **部分修复**：两处 `pvPortMalloc`（`tx_buf`、`data`）已判空，
>   失败置 `ERR_NULLBUF_USBTX` / `ERR_NULLBUF_USBRX` 并每秒重试，
>   不会 `memcpy(NULL)`；heap 预算更新为 17768/19448 B（余 1680 B，
>   8.6%），但 `heap_min` **仍未实测**。`configUSE_MALLOC_FAILED_HOOK`
>   未启用。
> - P1-03/P1-04 **Phase 16 已修复（待上板）**：USB TX 消费端不再在
>   100 ms 超时清空队列，检查 `SetTxBuffer`/`TransmitPacket` 返回值，
>   BUSY 时 1 ms 退避重试（上限 5 s）；DeInit ISR 只置 pending，解析/
>   批量状态由 usbrxTask 在任务上下文复位。细节见 §10。
>   `[COMPUTED，高；未上板]`

### 5.3 P2

| ID | 问题 | 证据 | 影响 | 建议 |
|---|---|---|---|---|
| **P2-01** | F-10：`S`/`Y` 在 ON_BUS 返回 `\r`，但 `can_set_bitrate*()` 直接 return，速率未变；`H0/H1` 也允许 ON_BUS 切换（F-15） | `slcan.c:235-311,376-402`；`can.c:1101-1207` | 主机误以为配置成功；流式 ASCII 中途切换误解析 | 命令层检查 `OFF_BUS`，否则 BEL；更新 docs |
| **P2-02** | F-16：`E` 响应无 CR；且 E 走 `snprintf`（与 P1-01 同一路径） | `slcan.c:498-514` | 行解析主机挂起/超时 | 加 `\r`，同时改用有界格式化 |
| **P2-03** | `0x82` 的 `total/reported` 跨任务读写无同步；autobaud/关通道重置可与 `can_bulk_send_tx_done()` 交错，导致下一次 `completed` 下溢成巨大值 | `can.c:52-54,1615-1641,764-816,825-857` | 主机看到一条错误 0x82；不影响内存 | 用 epoch/临界区保护，或让 send_tx_done 在代际变化时放弃 |
| **P2-04** | RX FIFO 回调每次只读一帧；HAL 每 IRQ 只回调一次 | `can.c:1797-1851`；HAL `stm32g4xx_hal_fdcan.c:2985-2998` | 突发多帧时后几帧可能延迟到下一帧才读；极端下丢帧 | 回调内 `while (HAL_FDCAN_GetRxFifoFillLevel(...) > 0)` 读取；HIL 3 帧突发 |
| **P2-05** | RX 上报/ASCII RX 的 `cdc_transmit()` 返回值被忽略，帧已释放，无逐帧重试/计数 | `can.c:1591-1610,1730-1735` | USB TX 拥塞时静默丢 RX；0x83 只统计“收到”，不统计“已交付” | **Phase 20 已修复（待上板）**：新增 `cdc_transmit_ex()` 与按来源的入队丢弃计数（不重试，保持原行为）；监控快照见 §14 |
| **P2-06** | IWDG 只覆盖 defaultTask + canrx 心跳；早期初始化/USB 任务/cantx 不覆盖；`Error_Handler()` 在 IWDG 启动前会永久挂起 | `watchdog.c:74-91`；`main.c:339-354,402-411`；`usb_device.c:73-85` | USB/HAL 初始化失败、早期死循环无法自恢复 | **Phase 20 已修复（待上板）**：IWDG 提前到 `HAL_Init()` 后、时钟配置前；五路任务心跳；`Error_Handler()` 记录 `.noinit` 后软复位；见 §14 |
| **P2-07** | TX ACK/BEL 记账：`can_tx_frame_count` 在 TXC/错误回调分别递减；A1 自动重传同一帧可产生多次 BEL/CR；计数漂移后 BEL gate 失准 | `can.c:1504-1552,1929-1946,1962-2007` | 主机看到多余/缺失 BEL/CR；cangaroo tx_errors 偏差 | 维护每帧台账或按 buffer index 跟踪；HIL 无 ACK/A1 |
| **P2-08** | 每条 ASCII 命令（含 S/Y/M/A/H/f/F/V/E/X）在 switch 前先分配 `tx_msg`；CAN TX 池耗尽时这些非发帧命令返回 BEL | `slcan.c:216-218` | 高 TX 负载下版本/配置查询失败 | 只对帧命令分配；或为命令路径保留块 |
| **P2-09** | 构建漂移：Makefile -O2（gc/nano/排除死文件）vs CubeIDE Debug -O3/Release -Os；CubeIDE 无 identity/IWDG 宏；CI 工具链未固定 | `Makefile:54-118`、`.cproject:53-54,159-160,204-212`、`ci.yml` | 同一提交可能生成不同 size/栈行为的二进制；栈分析不一定适用于 CubeIDE | 以 Makefile/Docker 为发布构建；固定 CI 工具链；CubeIDE 显式宏/选项 |
| **P2-10** | `NOTICE` 修改列表停在 Phase 10，未列 Phase 8/11–14；根 README/firmware README 状态停在 Phase 10 | `firmware/NOTICE:21-180`；`README.md`；`firmware/README.md` | GPL-3.0 §5(a) 修改声明汇总不完整；文档与代码不一致 | 补 NOTICE Phase 8/11–14；更新 README（本报告已更新根 README） |
| **P2-11** | product VID/PID `0x1209:0x0001` 位于 pid.codes 保留段；INF 未签名；SLA0044/GPL 未法务确认；cangaroo 只识别 compat | `juxi_brand.h:52-54`；`tools/usb_identity.py --check --strict`；`docs/10 §4.7`；`docs/07` | 不能量产/出货；默认 product 不被原版 cangaroo 识别 | 申请自有 VID/PID；签名 INF；法务结论；cangaroo 发 compat 包 |
| **P2-12** | 无 CRS（HSI48 未与 USB SOF 同步）；USB 描述符 `bMaxPower=100 mA`，而隔离收发器典型 105 mA/最大 150 mA | `main.c:184-186`、`usbd_conf.c:84-89`；`usbd_def.h:64-66`；docs/04 F-20/F-21 | 极端温度/批次枚举不稳；USB 供电合规风险 | 启用 CRS 或 HSE 派生 48 MHz；评估 bMaxPower/负载开关；HIL/合规测试 |
| **P2-13** | 5 Mbps 数据段 TDC 偏移按 `DataPrescaler*DataTimeSeg1` 估算，未读 `PSR.TDCV`；收发器环回延迟未实测 | `can.c:607-613`；docs/04 F-23 | 5 Mbps 高温/低压角 BER 风险 | 实机测 loop delay/`TDCV`，做眼图/BER |
| **P2-14** | `Source/Debug/WeAct-USB2CANFDV2.hex` 是上游预编译 hex，不是本仓库固件 | `firmware/Source/Debug/`、docs/09 F-18 | 误烧后行为与源码不符 | 移出构建目录或删除；发布脚本禁止使用 |
| **P2-15** | 断链/重枚举后 `usb_tx_Queue`/`usb_rx_Queue` 中旧会话消息保留；重连后补发旧 `\r`/BEL、V/E 文本与断链期间 RX，旧 CR 可能被 cangaroo 误记为 ACK | `usbd_cdc_if.c` Phase 16 `usbtxTask()`/`usbrxTask()`；独立复核 2026-11-06 | 主机收到不属于当前会话的数据/ACK；自动化脚本计数失真 | **Phase 17 已修复（待上板）**：消息带会话代际，任务上下文逐条 drain；入队端拒绝未配置会话 | HIL 热插拔 |

> **Phase 19 状态（2026-11-06，源码修复、待上板）** `[COMPUTED，高；
> 未上板]`：
> - **P2-01**：F-10 已修复——`S`/`Y` 的短码、5 字符、7 字符形式在
>   ON_BUS 下统一回 BEL 且不调用 setter。同行的 **F-15（`H0/H1` 允许
>   ON_BUS 切换）仍开放**，本次未改。
> - **P2-02**：F-16 已修复——`E` 响应改为
>   `"CANable Error Register: %X\r"`，查询语义不变；仍走有界
>   `snprintf`（usbrxTask 栈 Phase 15 已增至 1024 B）。
> - **P2-03**：已修复——0x82 的 total/drop/reported 增加计数代际，
>   快照与提交都在临界区内；重置与在途上报交错不会再让
>   `completed`/`dropped` 下溢。
> - **P2-04**：已修复——RX FIFO0 回调循环读到 `FillLevel == 0`，
>   保留池耗尽/软件队列满/FIFO 溢出计数。
> - **P2-10**：NOTICE 已补 Phase 8 与 Phase 11–19；根 README/
>   firmware README 的阶段状态未在本次范围内更新，仍属开放文档项。
> - **P2-05/P2-06 已由 Phase 20 修复（待上板）**：见 §14。
> - **仍开放**：P2-07、P2-08、P2-09、P2-11（VID/PID/INF/SLA0044/
>   法务）、P2-12、P2-13、P2-14。

### 5.4 P3

| ID | 问题 | 证据 | 建议 |
|---|---|---|---|
| P3-01 | `error_assert()` 的 `err_reg |= bit` 非原子；任务/ISR 可丢位 | `error.c:15-29` | 临界区或每 bit 独立标志 |
| P3-02 | `can_get_stats()`/`can_get_bus_stats()` 逐字段读 volatile，快照不一致 | `can.c:876-929` | 关中断/临界区取快照 |
| P3-03 | `can_tx()` 用 `uxQueueSpacesAvailable` 预检再入队；当前单生产者下安全，未来多生产者会竞态 | `can.c:1430-1460` | 直接入队并处理失败 |
| P3-04 | `cdc_transmit()` 队列满时 `error_assert`，但调用方多忽略返回值 | `usbd_cdc_if.c:1295-1313` | 统一返回值处理/计数 |
| P3-05 | `CDC_Receive_FS()` 忽略 `xQueueSendToBackFromISR()` 返回值；当前池/队列不变量下不可达 | `usbd_cdc_if.c:427-432` | 失败计数/丢弃，防御未来改动 |
| P3-06 | `USBD_MAX_STR_DESC_SIZ=128` + `USBD_GetString()` 无边界检查；未来字符串 >63 字符会溢出 | `usbd_conf.h:70-80` | 加静态断言/编译期长度检查 |
| P3-07 | `configASSERT` 关中断死循环；IWDG 未启动时永久挂起 | `FreeRTOSConfig.h:203-207` | 改为记录+复位，或确保 IWDG 已启动 |
| P3-08 | 死代码：`MX_FDCAN1_Init()`、`CDC_Transmit_FS()` 忙等、`printf.c`/`perf_counter.c`、`can_task_monitor()`/`cdc_task_monitor()`、`UserRx/TxBufferFS` | `main.c:219-255`、`usbd_cdc_if.c:475-614`、`Bsp/printf.c`、`Bsp/perf_counter.c` | 删除或明确保留；CubeIDE/Makefile 保持一致 |
| P3-09 | 启动先闪灯 1 s 再初始化 USB/CAN（F-19）；USB 枚举延迟约 1 s | `main.c:339-346` | 先初始化再闪灯 |
| P3-10 | `can_enable()` 在 `HAL_FDCAN_Start()` 后再次清零统计；首帧/首次 bus-off 的窄窗口可能丢失 | `can.c:684-698` | 统一在 Start 前清零 |
| P3-11 | 关闭通道后 canrxTask 可能已取走消息，`C` 响应后才上报；顺序问题 | `can.c:1704-1738` | 接受或加代际标记 |
| P3-12 | USB DeInit 后 `usb_rx_Queue` 中旧会话字节仍会被 usbrxTask 解析 | `usbd_cdc_if.c:309-330,986-1200` | **Phase 17 已修复（待上板）**：RX 消息带会话代际，usbrxTask 在任务上下文逐条 drain 并校验代际 |
| P3-13 | `FDCAN/USB IRQ` 优先级为 6/5（USB 更高）；RX FIFO 仅 3 元素，USB ISR 可延迟 CAN RX | `stm32g4xx_hal_msp.c:130-133`、`usbd_conf.c:95` | 若要降 RX 抖动可交换为 FDCAN=5/USB=6；HIL 验证 |
| P3-14 | 无 FIFO1/多过滤器；单标准+单扩展过滤器 | `can.c:582-637` | 按产品需求扩展 |
| P3-15 | 无 ASCII 时间戳/错误帧语法；错误事件仅二进制模式 | docs/07、can.c | 文档明确，或后续扩展 |

### 5.5 已知项对照（用户点名）

| 已知项 | 当前状态 | 结论 |
|---|---|---|
| F-08 USB TX 消费端 100 ms 清队列 | **仍存在** | P1-03；Phase 14 只修了 ISR/入队失败重试，消费端未修 |
| F-10 ON_BUS 短 `S`/`Y` 回 `\r` 但不生效 | **Phase 19 已修复（待上板）**：所有 S/Y 形式 ON_BUS 回 BEL，不调用 setter | P2-01 |
| F-16 `E` 响应无 CR | **Phase 19 已修复（待上板）**：响应补 CR；查询语义不变 | P2-02 |
| ACK 模式切换在途块 | **设计接受** | 最多一个 ≤64 B 块；主机忽略非 `0x55`；docs/12 §9.1 |
| heap/栈未实测 | **仍存在**，且本次静态发现 P0/P1 | 必须上板 0x8A + 修复栈 |
| IWDG 覆盖范围 | **Phase 20 已修复（待上板）** | IWDG 在 `HAL_Init()` 后提前启动；canrx/default/usbtx/usbrx/cantx 五路心跳全部新鲜才喂狗；`Error_Handler()` 软复位（§14） |
| reent 约束 | **仍存在** | 只允许 usbrxTask 的 `snprintf`；新增 stdio 必须加锁/恢复 reent（docs/12 §8.4） |
| cangaroo 200 ms 窗口 | **仍存在** | 正常负载可满足；USB 拥塞/仲裁失败可能超时；消费端丢包会使其更差（P1-03/P2-11） |

---

## 6. 合规与产品化

### 6.1 GPL/NOTICE/LICENSE

| 项 | 状态 | 证据 |
|---|---|---|
| GPL-3.0 全文 | 根 `LICENSE` 与 `firmware/LICENSE` 字节一致 | `md5` 相同 `[COMPUTED，高]` |
| 上游归属 | `firmware/NOTICE` 保留 WeAct 上游、GPL-3.0、修改声明 | `NOTICE:1-20` `[KNOWN，高]` |
| 修改列表 | 覆盖 Phase 0–19（Phase 8/11–19 已补录）；README 阶段状态未同步 | `NOTICE` `[KNOWN，高]` |
| 源码内修改标记 | 各文件有 `[Phase N]`/`[FIX-*]` 注释 | 源码 `[KNOWN，高]` |
| 完整对应源码 | 本仓库包含 firmware/tests/tools/docs/构建脚本；发布交付方式未定 | `docs/10 §4.7 d` `[KNOWN，中]` |
| 第三方声明 | HAL BSD-3、CMSIS Apache-2.0、FreeRTOS MIT、ST USB SLA0044、printf MIT、perf_counter Apache-2.0 | `NOTICE` 末尾 `[KNOWN，高]` |
| SLA0044 与 GPL 兼容性 | **未确认**，需法务 | `docs/05 L-01`、`docs/10 §4.7 b` `[KNOWN，高]` |

**结论**：GPL 文件与归属完整；NOTICE 的修改声明汇总不完整，属于发布前
必须补齐的合规文档工作。`[KNOWN，高]`

### 6.2 VID/PID、INF、cangaroo

| 项 | 状态 | 证据 |
|---|---|---|
| product VID/PID | `0x1209:0x0001`（pid.codes 占位；工具警告位于保留段 0xxx） | `juxi_brand.h:52-54`；`usb_identity.py --check --strict` `[KNOWN，高]` |
| compat VID/PID | `0x0483:0x5740`（ST，不可销售） | `juxi_brand.h:61-63` `[KNOWN，高]` |
| INF | 匹配 `VID_1209&PID_0001[&MI_00]`；4 条硬件 ID；未签名；`CatalogFile`/`DriverVer` 占位 | `juxi_usb2canfd.inf` `[KNOWN，高]` |
| Windows 驱动 | 未签名 INF 不能作为量产驱动；开发期可用 compat + 系统 CDC 或 Zadig/TESTSIGNING | `docs/10 §4.5` `[KNOWN，高]` |
| cangaroo | 原版只识别 compat（`0x0483:0x5740` + `B2` 前缀）；默认 product 不被识别 | `docs/07` `[KNOWN，高]` |
| 品牌隔离 | product ELF 无 `WeAct`；compat ELF 无 `Juxi` | 本次 `strings` 实测 `[COMPUTED，高]` |
| 商标 | `WeAct` 仅用于归属/compat；`Juxi` 商标未检索 | `docs/10 §4.7 e` `[KNOWN，中]` |

**结论**：合规与产品化均未闭环；即使固件修好，也不能出货。`[KNOWN，高]`

---

## 7. 结论与下一步

### 7.1 成熟度评级

| 维度 | 评级 | 理由 |
|---|---|---|
| host 逻辑/协议 | **原型可用** | 编解码/状态机测试充分，fuzz 通过 |
| 目标构建 | **原型可用** | product/compat 可链接，Flash/RAM 放得下 |
| 上板运行 | **不安全** | P0 `ledrdyTask` 栈溢出；P1 `usbrxTask` 栈临界；heap 未实测 |
| 产品化 | **不可量产/不可出货** | P0/P1 + HIL 缺失 + VID/PID/INF/SLA0044/GPL 未闭环 |
| cangaroo 兼容 | **有条件可用** | 只能用显式 compat；200 ms 窗口/消费端丢包需 HIL |

**一句话**：这是“host 测试和交叉构建做得不错的原型”，不是“准产品”，
更不是“可量产”。P0 是算术问题，不是概率问题；修复前不要上板做长测。
`[COMPUTED，高]`

### 7.2 能否出货

**不能。** 最低出货门槛（按优先级）：

1. ~~修复 P0-01（ledrdy 栈）~~ **Phase 15 已修复（512 B + overflow hook），待上板复核**；
2. ~~修复/加固 P1-01（usbrx 栈）~~ **Phase 15 已修复（1024 B），待 HIL 读 `stack_usbrx` 高水位**；
3. 上板验证 heap（`0x8A heap_free/heap_min`；Phase 15 静态余量 1680 B）、`can_init_errors==0`；
4. 完成 §6.4 的 HIL 清单（IWDG、USB 热插拔、ACK 数=帧数、错误注入、
   持续 RX/TX、电源循环）；
5. 解决 P1-03 的 USB 消费端丢包与 P1-04 的断链竞态；
6. 完成 VID/PID、INF 签名、SLA0044/GPL 法务、GPL 源码交付；
7. ~~补齐 NOTICE Phase 8/11–14~~ **Phase 19 已补至 Phase 19**；根 README/
   firmware README 的阶段状态仍未同步（开放文档项）。

### 7.3 优先级排序的下一步（最多 8 条）

1. **P0-01（Phase 15 已完成源码修复）**：`ledrdyTask` 栈 128→512 B；
   已启用 `configCHECK_FOR_STACK_OVERFLOW=2` + hook；`.su`/反汇编
   复核余约 336 B。待上板复核。
2. **P1-01（Phase 15 已完成源码修复）**：`usbrxTask` 栈 512→1024 B；
   已重跑反汇编（链 568 B，余约 448 B）。待 HIL 读 `stack_usbrx`，
   确认 ≥25% 余量。
3. **P1-02（部分完成）**：两处 `pvPortMalloc` 已判空；仍须上板读
   0x8A `heap_free/heap_min`、`stack_canrx/usbrx`、
   `can_get_init_errors()`；`configUSE_MALLOC_FAILED_HOOK` 未启用。
4. **P1-03**：检查 `USBD_CDC_TransmitPacket()` 返回值；BUSY/FAIL 时
   保留队列并重试；不要 100 ms 无条件清空；增加消费端丢弃计数；
   HIL“主机暂停读取 200 ms/2 s”测试。
5. **P1-04**：把 USB DeInit 的解析/bulk 复位移到任务上下文
   （`deinit_pending` 标志），或临界区保护；HIL 反复插拔/枚举 +
   进入 bulk 边界测试。
6. ~~P2-01/02/03/04~~ **Phase 19 已修复（待上板）**：F-10（S/Y
   ON_BUS 回 BEL）、F-16（E 加 CR）、0x82 计数 epoch、RX FIFO 回调
   drain-loop；docs/08 已同步。
7. ~~P2-06~~ **Phase 20 已修复（待上板）**：IWDG 提前启动、五路任务
   心跳、`Error_Handler()` 软复位（§14）。**P2-09/10**：固定 CI 工具链；
   ~~补 NOTICE Phase 8/11–14~~ **Phase 19 已补至 Phase 19，Phase 20
   再补本节**；更新 firmware/README 仍开放。
8. **合规/HIL 收尾**：自有 VID/PID + INF 签名 + SLA0044/GPL 法务 +
   GPL 源码交付；按 §6.4 完成全量 HIL；cangaroo 发 compat 包。

---

## 8. 附录

### 8.1 本次实测命令与关键输出

```sh
# ARM 构建（Docker，Ubuntu 22.04 + arm-none-eabi-gcc 10.3.1）
firmware/scripts/build_arm.sh
USB_IDENTITY=compat firmware/scripts/build_arm.sh

# 产物
arm-none-eabi-size build/firmware.elf          # 54040 528 27528
arm-none-eabi-size build-compat/firmware-compat.elf  # 54060 532 27532
# 链接器：
# product RAM 28056/32768 (85.62%), FLASH 54608/131072 (41.66%)
# compat  RAM 28064/32768 (85.64%), FLASH 54632/131072 (41.68%)

# host 测试
clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -I firmware/Source/App -o /tmp/slcan_bin_test \
  tests/host/slcan_bin_test.c firmware/Source/App/slcan_bin.c
/tmp/slcan_bin_test        # PASS

clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -I firmware/Source/App -o /tmp/slcan_bulk_test \
  tests/host/slcan_bulk_test.c firmware/Source/App/slcan_bulk.c \
  firmware/Source/App/slcan_bin.c
/tmp/slcan_bulk_test       # PASS

clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -I firmware/Source/App -o /tmp/slcan_overflow_test \
  tests/host/slcan_overflow_test.c firmware/Source/App/slcan_bin.c
/tmp/slcan_overflow_test   # PASS

for id in 0 1; do
  clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
    -DUSB_IDENTITY_PRODUCT=$id -I tests/host/stubs -I firmware/Source/App \
    -o /tmp/slcan_ascii_test_$id tests/host/slcan_ascii_test.c \
    firmware/Source/App/slcan.c tests/host/stubs/slcan_stub.c
  /tmp/slcan_ascii_test_$id   # PASS
done

clang -O2 -I tests/host/stubs -I firmware/Source/App \
  -o /tmp/bench_ascii tests/host/bench_ascii.c \
  firmware/Source/App/slcan.c tests/host/stubs/slcan_stub.c
/tmp/bench_ascii   # PASS；hex 3.98×、classic 1.26×、FD 64 B 0.28×

python3 -I tools/juxi_canfd.py --self-test              # PASS
python3 -I examples/python/slcan_ascii_min.py --self-test  # PASS
python3 -I examples/python/bulk_binary_min.py --self-test  # PASS
python3 -I tools/usb_identity.py --self-test            # PASS
cc -std=c99 -Wall -Wextra -Werror -DSLCAN_EXAMPLE_MAIN \
  examples/c/slcan_ascii_parser.c -o /tmp/slcan_ascii_parser
/tmp/slcan_ascii_parser    # PASS
python3 -I tools/usb_identity.py --check --strict       # exit 2（按设计）
```

构建告警：15 条，均为 `-Wall -Wextra` 级别；13 条未使用参数，
另 1 条 `-Wmissing-field-initializers`（`usbd_desc.c:140`）和 1 条
`-Wtype-limits`（`usbd_desc.c:348`，product 前缀长度为 0 时
`i < 0` 恒假）。无编译错误；未使用 `-Werror`。`[COMPUTED，高]`

### 8.2 关键源码位置索引

| 内容 | 位置 |
|---|---|
| `ledrdyTask` 栈/等待 | `Core/Src/main.c:63-66,279-323` |
| `usbrxTask` 栈/`pvPortMalloc` | `USB_Device/App/usbd_cdc_if.c:74-79,557,972-983` |
| Phase 14 ACK | `Bsp/can.c:104-254,1962-2007` |
| 0x82 计数 | `Bsp/can.c:42-57,1615-1641` |
| 模式切换 | `Bsp/can.c:764-857` |
| USB TX 消费端 | `USB_Device/App/usbd_cdc_if.c:550-613` |
| USB RX 解析器/DeInit | `USB_Device/App/usbd_cdc_if.c:122-133,309-330,972-1240` |
| IWDG | `Bsp/watchdog.c:37-91`、`Core/Src/main.c:339-371` |
| 复位原因 | `Bsp/device_info.c:62-117` |
| 栈配置 | `Core/Inc/FreeRTOSConfig.h:76-85`；各任务 `osThreadAttr_t` |
| 品牌/身份 | `App/juxi_brand.h:37-75`、`USB_Device/App/usbd_desc.c/.h` |
| 构建 | `firmware/Makefile`、`Dockerfile`、`.cproject`、`ci.yml` |

### 8.3 未实测项（明确）

1. IWDG 实际复位时间、LSI 偏差、复位源位组合；
2. `.noinit` 在各复位源下的保持；
3. 0x8A 的 heap/stack 数值（Phase 15 估算余量 1680 B）与
   `can_get_init_errors()`；
4. P0/P1 栈修复后的高水位，以及栈溢出 hook 的触发/复位/`.noinit` 现场；
5. USB 双身份在 Windows/Linux/macOS 的枚举、COM 号、INF；
6. cangaroo 实机兼容与 200 ms ACK 窗口；
7. Phase 14 ACK 数=帧数、USB 拥塞重试、BEL 计数、模式切换边界；
8. RX FIFO 多帧突发、FIFO 溢出、时间戳回绕；
9. 自动波特率、过滤器 mask 极性、5 Mbps TDC/BER；
10. 热插拔/反复枚举、主机暂停读取、24 h 满负载；
11. CI 的 GitHub Actions 实际运行（本机按相同命令复跑）。

---

## 9. Phase 15 修复记录（2026-11-06）

> 全部内联完成；未使用 workflow/子 agent/后台任务；未修改
> `reference/`；**未上板**。本节只记录源码修复、静态复核、目标构建与
> host 回归，不代表已通过 HIL。

### 9.1 P0/P1 状态

| ID | Phase 14 结论 | Phase 15 状态 | 证据 |
|---|---|---|---|
| P0-01 | ledrdyTask 128 B 栈首次阻塞即越界 | **已修复（待上板）**：栈 512 B；`configCHECK_FOR_STACK_OVERFLOW=2` + hook | `main.c`、`FreeRTOSConfig.h`；静态链 168 B，余 ~336 B |
| P1-01 | usbrxTask 512 B 栈在 snprintf 链临界/溢出 | **已修复（待上板）**：栈 1024 B | `usbd_cdc_if.c`；静态链 568 B，余 ~448 B |
| P1-02 | 两处 pvPortMalloc 未判空；heap 未实测 | **部分修复**：已判空 + 错误位 + 1 s 重试；heap 仍未实测 | `usbd_cdc_if.c`、`error.h`；heap 估算 17768/19448 B |
| P1-03/P1-04 | USB 消费端丢包、DeInit 竞态 | 不在本次范围，未修复 | 见 §5.2 |

> Phase 16 已修复 P1-03/P1-04，记录见 §10。`[COMPUTED，高；未上板]`

### 9.2 代码改动

- `Core/Src/main.c`：`ledrdyTask_attributes.stack_size` `128*1 → 128*4`
  （128→512 B）；新增 `vApplicationStackOverflowHook()`，把任务名与
  `0x53544F56`（"STOV"）magic 写入 `.noinit` 后 `NVIC_SystemReset()`；
  hook 在 PendSV 上下文运行，只写内存，不调用 FreeRTOS API。
- `Core/Inc/FreeRTOSConfig.h`：`configCHECK_FOR_STACK_OVERFLOW` 未定义
  （默认 0）→ `2`。方法 2 在任务切换时检查栈底 20 B 的 0xA5 填充。
- `USB_Device/App/usbd_cdc_if.c`：`usbrxTask` 栈 `128*4 → 128*8`
  （512→1024 B）；`usbtxTask` 的 `tx_buf` 与 `usbrxTask` 的 `data`
  两处 `pvPortMalloc` 判 NULL；失败置错误位并每秒重试，不继续
  `memcpy`。
- `App/error.h`：新增 `ERR_NULLBUF_USBRX`（追加在 `ERR_MAX` 前，已有
  错误位不变）；`ERR_NULLBUF_USBTX` 原已存在，本次开始使用。
- `Bsp/can.c`、`App/slcan.c`、`usbd_cdc_if.c` 其余
  `osMemoryPoolAlloc`/`osMemoryPoolNew` 复核后均已判空，无需改动。

### 9.3 栈静态复核

本次 `-O2 -g3` ARM 构建的 `.su` 直接帧：

| 任务 | 新栈 | 直接帧 | +64 B 上下文 | 静态余量 |
|---|---:|---|---:|---:|
| ledrdyTask | 512 | 16 + 48 + 40 = 104 | 168 | ~336 B（~67%） |
| usbrxTask | 1024 | 88 + 32 + 128 + 160 + 64 + 32 = 504 | 568 | ~448 B（~44%） |

`vApplicationStackOverflowHook` 自身 `.su` 帧为 **0 B**，hook 内不调用
函数，避免在已溢出的栈上再增加帧。

newlib 帧由同一 Docker `arm-none-eabi-gcc 10.3.1` 的 `libc_nano.a`
反汇编 prologue 重新统计：`sniprintf` 128、`_svfprintf_r`/
`_svfiprintf_r` 160、`_printf_i` 64、`_printf_common` 32。评估报告
的 492 B 略低（当时按 152/52/40 计）；结论不变：512 B 栈不足，
1024 B 有余量。若计入 `__ssputs_r`（32 B）最坏嵌套，链约 600 B，
余量仍约 416 B。

### 9.4 heap 预算

- 任务栈 heap：5×520 + 1×1032 = 3632 B（原 2736 B，+896 B）。
- 总需求：16872 → **17768 B**；可用 19448 B；余量 **1680 B（8.6%）**。
- `configTOTAL_HEAP_SIZE` 保持 19456 B。
- 上板读 `0x8A heap_free/heap_min`；若 `heap_min < 1.5 KB`，按
  `docs/12 §8.6` 处理（优先 CAN TX/RX 池 16→12，约省 832 B；或恢复
  reent/加 heap）。

### 9.5 构建与回归

| 身份 | text | data | bss | RAM | Flash（bin） |
|---|---:|---:|---:|---:|---:|
| product | 54248 | 528 | 27552 | 28080 / 32768（85.69%） | 54816 / 131072（41.82%） |
| compat | 54284 | 532 | 27556 | 28088 / 32768（85.72%） | 54856 / 131072（41.85%） |

- 相对 Phase 14：text +208/+224，bss/RAM +24，Flash +208/+224。
  `.noinit` 12→32 B（+20），错误时间戳数组 +4 B（`ERR_MAX` 8→9）。
- `strings` 隔离不变：product `Juxi` 7 / `WeAct` 0；compat `Juxi` 0 /
  `WeAct` 5。
- 全部 host 测试/工具 self-test/C 例程 PASS；`git diff --check` 通过。
- **未上板**：栈高水位、hook 触发/复位、heap_min、`stack_usbrx`
  仍需按 `docs/10 §6` 验证。

### 9.6 残余风险

- 栈溢出检测是任务切换时的软件检查，不是即时硬件保护；若溢出先
  破坏 heap 再被检测到，hook 只能记录并复位，不能恢复数据。
- heap 静态余量从 2576 B 降到 1680 B（8.6%）；若实测 `heap_min`
  接近 0，按 `docs/12 §8.6` 处理。未启用
  `configUSE_MALLOC_FAILED_HOOK`，任务/队列/池创建失败仍依赖现有
  返回值检查与 `ERR_PERIPHINIT`。
- P1-03/P1-04 在 Phase 16 已修复（见 §10）；USB 消费端丢包与
  DeInit 竞态仍需 HIL 验证。

---

## 10. Phase 16 修复记录（2026-11-06）

> 全部内联完成；未使用 workflow/子 agent/后台任务；未修改
> `reference/`；**未上板**。本节只记录源码修复、静态复核、目标构建与
> host 回归，不代表已通过 HIL。

### 10.1 P1 状态

| ID | Phase 14/15 结论 | Phase 16 状态 | 证据 |
|---|---|---|---|
| P1-03 | 100 ms 超时清空 USB TX 队列；`TransmitPacket()` 返回值未检查；BUSY/FAIL 整批丢失 | **已修复（待上板）**：超时不清队列；检查提交返回值；BUSY 1 ms 退避重试同一缓冲（≤5 s）；5 s 后计数丢弃本缓冲；USB 未配置时不消费队列 | `usbd_cdc_if.c` `usbtxTask()`；`ERR_USBTX_BUSY`/`ERR_USBTX_DROP` |
| P1-04 | DeInit ISR 直接改写解析/bulk 状态；`bulk_enter()` 两步写可被 ISR 插入 | **已修复（待上板）**：ISR 只置 `usb_rx_reset_pending`/`usb_tx_reset_pending`；usbrxTask 在任务上下文先退出批量、再复位解析状态；bulk_enter/exit 改为“先初始化、最后发布单字节 volatile 标志” | `usbd_cdc_if.c` `CDC_DeInit_FS()`、`usb_rx_reset_session()`、`bulk_enter()`、`bulk_exit()` |

### 10.2 代码改动

- `USB_Device/App/usbd_cdc_if.c`
  - `CDC_DeInit_FS()`：删除对 `bulk_mode_active`、`bulk_proto`、
    `bulk_enter_v2_len`、`bulk_enter_pending_ms`、`usbrx_parse_state`、
    `slcan_bulk_*` 和 `can_set_bulk_mode()` 的直接调用；只置两个
    pending 标志。`osMemoryPoolFree()` 对 `NULL` RxBuffer 不再调用。
  - `usb_rx_reset_session()`：usbrxTask 的复位顺序为
    `bulk_mode_active=0` → `can_set_bulk_mode(0)` → 协议版本/进入协商/
    `slcan_bulk` → `usbrx_parse_state=IDLE` + 局部索引清零。
  - `usbtxTask()`：100 ms 超时只累加 `usb_tx_lock_timeout_count` 并
    限频置 `ERR_USBTX_BUSY`，不清队列、不释放未持有的锁；用
    `xQueuePeek()` 在不持锁时等待消息（避免 34 优先级空转）；提交前
    检查 `usb_tx_in_flight()`；`usb_tx_submit()` 检查
    `USBD_CDC_SetTxBuffer()`/`USBD_CDC_TransmitPacket()` 返回值；
    `USBD_BUSY` 时 `osDelay(1)` 重试同一 `tx_buf`，5 s 后累加
    `usb_tx_drop_count`/`usb_tx_drop_bytes` 并置 `ERR_USBTX_DROP`；
    USB 未配置或 DeInit pending 时不消费队列。
  - `usb_tx_in_flight()`/`usb_tx_submit()`：在 `taskENTER_CRITICAL()`
    内访问 `hcdc`，避免 DeInit ISR 在检查 `pClassData` 与访问
    `TxState`/`SetTxBuffer()` 之间释放 hcdc（use-after-free）。
  - RX 重挂：`USBD_CDC_SetRxBuffer()` 返回 `USBD_FAIL` 时归还刚分配
    的池块，避免断链/重枚举泄漏；任务侧重挂放进临界区。
  - `cdc_task_monitor()`：新增 4 个调试快照
    `usb_tx_busy_retry_count_mon`、`usb_tx_lock_timeout_count_mon`、
    `usb_tx_drop_count_mon`、`usb_tx_drop_bytes_mon`。
- `App/error.h`：新增 `ERR_USBTX_DROP`（追加在 `ERR_MAX` 前，已有位
  不变）；`ERR_USBTX_BUSY` 原已存在，本次开始使用。
- `Bsp/can.c`/`can.h`：新增 `can_discard_ascii_notifications()`，在
  usbrxTask 处理 DeInit pending 时先丢弃上一会话未发送的 ACK/BEL，
  使 `can_set_bulk_mode(0)` 内部的 flush 变成空操作，避免重连后补发
  旧 CR/BEL。另更新 `can_err_drain_queue()` 的注释。

### 10.3 关键设计

- **锁在传输完成时释放，而不是提交成功时**：`USBD_CDC_TransmitPacket()`
  返回 `USBD_OK` 只表示数据已交给 PCD；`tx_buf` 仍被 USB 外设引用。
  若提交后立即释放 `usb_tx_lock_Semaphore`，下一轮会覆盖在途缓冲。
  因此锁仍由 `CDC_TransmitCplt_FS()` 释放；失败/丢弃路径显式归还。
- **断链恢复**：DeInit 后 `TransmitCplt` 不会再来，`usbtxTask` 在任务
  上下文释放一次锁。二值信号量最大计数为 1，重复 release 不累积。
- **锁计数与 `TxState` 失配防御**：`usb_tx_in_flight()` 在取得锁后
  再检查一次 `TxState`；若非 0，归还锁并等待，避免覆盖在途缓冲。
  该路径只在断链/超时恢复后可能出现。
- **backpressure**：超时不再清队列；队列/池满由 `cdc_transmit()` 的
  既有逻辑丢弃并置 `ERR_FULLBUF_USBTX`。主机恢复读取后已入队消息
  继续发送。
- **ISR 与任务握手**：USB IRQ 优先级为 5，等于
  `configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY`；任务侧
  `taskENTER_CRITICAL()` 可屏蔽它，因此 pending 的“读-清”不会丢事件。
  若未来把 USB IRQ 提高到 <5，需要重新评估该假设。
- **ISR 安全调用复核**：本工程 CMSIS-RTOS2 包装层的
  `osMemoryPoolFree()` 内部检查 `IS_IRQ()` 并使用 FromISR 临界区/
  信号量接口，因此 `CDC_DeInit_FS()` 中释放 `hcdc->RxBuffer` 可以保留
  在 USB ISR；`can_set_bulk_mode()`、`slcan_bulk_*`、解析状态写入等
  全部移到 usbrxTask。`CDC_Receive_FS()` 仍只用 `FromISR` 队列 API。
- **协议不变**：未修改 ASCII/二进制线格式、USB 描述符或 0x8A 结构；
  仅新增错误寄存器位（'V'/'E' 的 32 位值）和调试器可见的静态计数。

### 10.4 RAM / Flash

2026-11-06，Docker Ubuntu 22.04 + arm-none-eabi-gcc 10.3.1，`-O2 -g3`：

| 身份 | text | data | bss | RAM（data+bss） | RAM 余量 | Flash（bin） |
|---|---:|---:|---:|---:|---:|---:|
| product | 55128 | 528 | 27584 | 28112 / 32768（85.79%） | 4656 | 55696 / 131072（42.49%） |
| compat | 55164 | 532 | 27580 | 28112 / 32768（85.79%） | 4656 | 55736 / 131072（42.52%） |

- 相对 Phase 15：product/compat text +880、Flash（bin）+880、data 不变；
  bss/RAM product +32、compat +24。
- bss 增量来源：4 个静态 TX 计数（16 B）+ 4 个 monitor 快照（16 B）+
  2 个 pending 标志（2 B）+ 错误时间戳数组 +4 B（`ERR_MAX` 9→10）；
  链接对齐后 product +32、compat +24。**新增静态计数 <100 B**。
- `strings` 隔离不变：product `Juxi` 7 / `WeAct` 0；compat `Juxi` 0 /
  `WeAct` 5。
- 栈：`usbtxTask` 直接帧 Phase 18 复核为 **72 B**（Phase 16 当时记录
  的 56 B 不准确），最坏可见链（+`xQueuePeek` 40 B + 64 B 上下文）
  约 176 B，512 B 栈余量约 **336 B**（512 − 72 − 40 − 64）；
  `usbrxTask` 直接帧仍 88 B，复位路径复用 `bulk_enter()` 已存在的
  `can_set_bulk_mode()` 调用链，未增加新的最坏深度。`[COMPUTED，高；
  未上板]`

### 10.5 验证与回归

- ARM product/compat 构建、链接、`arm-none-eabi-size` 均通过；
  `.su` 由同一 Docker 工具链重新生成（host `build/*.su` 是 Phase 15
  旧文件，未用于本次结论）。
- host：`slcan_bin_test`、`slcan_bulk_test`、`slcan_overflow_test`、
  双身份 `slcan_ascii_test` 全部 PASS（ASan/UBSan）；`juxi_canfd.py`、
  `usb_identity.py`、两个 Python 例程、C 例程自测全部 PASS；
  `git diff --check` 通过。
- **host 未覆盖**：`usbtxTask`/`usbrxTask` 依赖 FreeRTOS/HAL/USB 栈，
  host 测试不能执行 DeInit pending、TX 锁、`USBD_CDC_TransmitPacket()`
  返回值或真实 USB 暂停读取路径。host 通过只证明纯逻辑与构建正确，
  不证明运行时行为。`[KNOWN，高]`
- **未上板**：以下必须按 §10.6 在实物验证。

### 10.6 上板验证步骤（HIL）

1. **USB 热插拔/重枚举**：连续插拔/复位 ≥20 次；每次重连后 `V\r`
   正常响应，`O/C` 正常；设备不卡死、不重启。期间观察
   `usb_tx_lock_timeout_count_mon`；正常空闲时应为 0。
2. **主机暂停读取后恢复**：打开串口但停止 `read()` >5 s，同时让设备
   产生 CAN RX/ACK；恢复读取后，暂停期间已入队的消息继续到达、无
   错位。允许 `ERR_USBTX_BUSY` 置位（限频），但
   `usb_tx_drop_count_mon` 不应因“暂停”增长；若队列已满，
   `ERR_FULLBUF_USBTX` 置位且丢的是入队端消息，不是已提交缓冲。
3. **ACK 数 = 帧数**：ASCII 模式连续发送 N 帧（含 FD/扩展/RTR），
   统计收到的 `\r` 必须恰好 N 个；在 USB 拥塞（主机短时暂停）下重复，
   恢复后总数仍为 N（允许延迟，不允许少）。
4. **反复 DeInit/重枚举 + 批量模式**：在批量模式（v1 与 v2 各一次）下
   拔插 USB、Windows 禁用/启用设备；重连后先 `V\r` 确认 ASCII 路径，
   再 `H1` + `55 00`（或 v2 记录）进入批量、`55 7F` 退出；不应出现
   “USB 侧 bulk、CAN 侧 ASCII”或反之。
5. **bulk 进入/退出边界**：分别把 `55 00`、v2 的 `55 00 02 flags crc`、
   退出记录 `55 7F [crc]` 放在单个 USB 包末尾、跨两个包、以及与后续
   ASCII 命令同包；确认进入/退出各只回显一次，后续 ASCII 命令被正确
   解析。调试器确认 `can_is_bulk_mode()` 与 `bulk_mode_active` 一致。
6. **错误寄存器**：正常收发 10 分钟，`V\r` 的 `ERR=` 应为 0 或仅含
   既有预期位；不得**因会话 drain** 出现 `ERR_USBTX_DROP`。热插拔
   恰好落在 merge→submit 窗口时 `ERR_USBTX_DROP` 可能出现，属 Phase 16
   既有路径。人为制造主机暂停 >5 s 后检查 `ERR_USBTX_BUSY` 时间戳。
7. **满负载**：CAN RX + USB TX 双向满载 ≥10 分钟；复查 0x8A 的
   `heap_free/heap_min`、`stack_usbrx` 与本次新增 monitor 计数，确认
   无泄漏、无持续增长的 drop。
8. **断开时在途 TX**：在设备正在发送大包时拔掉 USB，重插后 `V\r`
   正常；确认 `usbtxTask` 没有因锁未归还而永久停摆。

> 以上全部通过前，P1-03/P1-04 只能标记“源码修复、待上板”。

---

## 11. Phase 17 修复记录：USB 会话边界（2026-11-06）

> 全部内联完成；未使用 workflow/子 agent/后台任务；未修改
> `reference/`；**未上板**。本节只记录源码修复、静态复核、目标构建与
> host 回归，不代表已通过 HIL。

### 11.1 会话边界语义（已实现）

| 主机/链路状态 | `dev_state` | 行为 |
|---|---|---|
| 已配置，主机暂停 `read()`/IN 端点 NAK | `USBD_STATE_CONFIGURED` | **数据保留**。TX 队列不 drain，`usb_tx_lock_Semaphore` 超时只累计 `usb_tx_lock_timeout_count`/`ERR_USBTX_BUSY`（Phase 16 语义不变） |
| 断链、USB 复位、重枚举、`SET_CONFIGURATION(0)` | 非 `CONFIGURED`，且 `CDC_DeInit_FS()` 置 pending | **旧会话丢弃**。`usb_session_generation++`；任务上下文释放一次 TX 锁，逐条 `xQueueReceive` + `osMemoryPoolFree` 旧代际消息，累计 session drop 计数 |
| 未配置期间仍有 CAN TXC/RX 产生消息 | 非 `CONFIGURED` | `cdc_transmit()` 在入队端拒绝；`usbtxTask` 每 10 ms 丢弃 CAN 侧待发 ACK/BEL，避免重连后补发旧 `\r` |
| 重新配置 | `CONFIGURED` | 新消息带新代际；旧代际消息即使残留在队列中也只会在消费时被丢弃，不会被发送/解析；`V\r` 正常 |

补充约定：

- 会话代际只由 `CDC_DeInit_FS()`（USB ISR，单写者）在 pending 之前
  递增；任务在临界区内读取 pending/代际，避免半更新状态。
- **每个队列只有一个 drain 所有者**：`usb_tx_Queue` 由 `usbtxTask`，
  `usb_rx_Queue` 由 `usbrxTask`。两者都是各自队列的唯一消费者，
  不会并发 drain 同一队列或 double free。需求允许“由 usbtxTask 同时
  清 RX 队列”，这里选择按队列归属拆分，避免跨任务校验代际的竞态。
- `xQueueReset()` 不使用：它只重置索引，不归还 `osMemoryPool` 块。
- drain 重复执行是幂等的：空队列不计数，已归还的块不会再次出现。

### 11.2 代码改动

- `USB_Device/App/usbd_cdc_if.c`
  - `usb_tx_msg_buf_t`/`usb_rx_msg_buf_t` 增加 `gen`；RX 的 `len`
    由 `uint32_t` 收窄为 `uint16_t`（USB OUT 包 ≤64 B），使 RX 队列项
    仍为 8 B。
  - 新增 `usb_session_generation`（ISR 写、任务读）、
    `usb_tx_was_configured`、四个 session drop 计数。
  - `CDC_DeInit_FS()`：先 `usb_session_generation++`，再置两个 pending。
  - `CDC_Receive_FS()`：入队时写入当前代际。
  - `cdc_transmit()`：临界区快照 `dev_state`/代际；未配置直接返回 0；
    消息写入快照代际。
  - `usb_tx_drain_stale()`/`usb_rx_drain_stale()`：任务上下文逐条
    归还旧代际池块并计数。
  - `usbtxTask()`：临界区读/清 pending、读 `dev_state`、检测
    configured→unconfigured 边沿；会话结束时释放一次 TX 锁并 drain；
    未配置分支每 10 ms 丢弃 CAN 侧 ACK/BEL；消费与合并路径逐条校验
    代际，不同代际不合并、不发送。
  - `usbrxTask()`：pending 时复位协议状态、drain RX、清除
    `usb_rx_full_lock_Semaphore`；解析前和逐字节校验代际。
  - `cdc_task_monitor()`：新增 4 个快照。
- 未修改协议、USB 描述符、0x8A 结构、`error.h` 错误位或 `can.c`
  的 Phase 16 行为。

### 11.3 关键竞态复核

- **为什么不能只在断链时清一次队列**：`usbtxTask` 可能阻塞在
  `osSemaphoreAcquire(..., 100 ms)`；期间主机完成重枚举并发出 `V`，
  无条件的“重连后清队列”会误删新会话响应。代际让任务区分新旧消息。
- **为什么 `cdc_transmit()` 要拒绝未配置会话**：否则断链期间
  `canrxTask` 产生的 CAN RX/ACK 会持续入队，形成新的“断链期间 RX”
  残留，drain 一次无法覆盖。
- **为什么 `usb_tx_was_configured` 仍然需要**：`USBD_LL_Reset()` /
  `USBD_SetConfig()` 先改 `dev_state`，再调用 `CDC_DeInit_FS()`；
  边沿检测覆盖 pending 尚未到达的窗口。
- **为什么不在 ISR drain**：`xQueueReceive`/`osMemoryPoolFree` 的
  任务级路径与 `can_set_bulk_mode()` 等都不能在 USB ISR 里安全执行；
  ISR 只递增一个 8 位代际。
- **已知边界**：`usb_session_generation` 为 8 位；只有在连续 256 次
  断链且旧消息一直未被消费时才可能回绕。队列容量 32、每次会话结束
  都会 drain，实际不可达。USB suspend（`dev_state` 变为
  `SUSPENDED`）按“非 configured”处理，即主机休眠期间的 outbound
  数据会被丢弃；主机仅暂停读取不会进入该状态。

### 11.4 RAM / Flash

2026-11-06，Docker Ubuntu 22.04 + arm-none-eabi-gcc 10.3.1，`-O2 -g3`：

| 身份 | text | data | bss | RAM（data+bss） | RAM 余量 | Flash（bin） |
|---|---:|---:|---:|---:|---:|---:|
| product | 55480 | 528 | 27608 | 28136 / 32768（85.86%） | 4632 | 56048 / 131072（42.76%） |
| compat | 55516 | 532 | 27604 | 28136 / 32768（85.86%） | 4632 | 56088 / 131072（42.79%） |

- 相对 Phase 16：product/compat text +352、Flash（bin）+352、data 不变；
  bss/RAM +24。
- 新增静态符号合计 18 B：`usb_session_generation` 1、
  `usb_tx_was_configured` 1、4 个 session drop 计数 16；链接对齐后
  bss +24。**新增静态 RAM <100 B**。4 个 monitor 快照与
  `cdc_task_monitor()` 仍因调用点被注释而被 `--gc-sections` 丢弃
  （与 Phase 16 相同）；上板时可直接用调试器读取
  `usb_tx_session_drop_count`/`usb_rx_session_drop_count` 等静态符号。
- **heap**：TX 池块 140→141 B，CMSIS `MEMPOOL_ARR_SIZE` 按 4 B 对齐
  → 4480→4608 B（+128 B）。静态 heap 需求 17768→**17896 B**；
  可用 19448 B；余量 **1552 B（7.98%）**。RX 队列项仍为 8 B。
  `configTOTAL_HEAP_SIZE`、任务栈、队列长度不变。
- 栈：`usbtxTask` 直接帧 Phase 18 复核为 **72 B**（Phase 17 的 56 B
  作废），512 B 栈余量 336 B；`usbrxTask` 88 B；drain/snapshot 辅助
  函数被内联（`.su` 无独立条目）。`cdc_transmit`/`cdc_transmit.part.0`
  的 `.su` 为 **0 B/32 B**（Phase 18 复核；此前记录的 16 B 不准确）。

### 11.5 验证与回归

- ARM product/compat 构建、链接、`arm-none-eabi-size` 均通过；
  `.su` 由同一 Docker 工具链生成。
- host：`slcan_bin_test`、`slcan_bulk_test`、`slcan_overflow_test`、
  双身份 `slcan_ascii_test`（ASan/UBSan）全部 PASS；
  `juxi_canfd.py`、`usb_identity.py`、两个 Python 例程、C 例程自测
  全部 PASS；`git diff --check` 通过。
- **host 未覆盖**：USB 会话代际、DeInit pending、TX 锁、
  `USBD_CDC_TransmitPacket()` 返回值与真实主机暂停读取路径都依赖
  FreeRTOS/HAL/USB 栈，host 测试不能执行。host 通过只证明构建与
  纯逻辑未回归，不证明运行时行为。`[KNOWN，高]`
- **未上板**：必须完成 §11.6 后再把 P2-15/P3-12 标记为“已验证”。

### 11.6 上板验证步骤（HIL，Phase 17/18）

1. **断链残留（核心）**：CAN 通道 `O` 打开并持续产生 RX；主机暂停
   `read()` 使 USB TX 队列非空；拔掉 USB ≥1 s 后重插。重连后：
   不得收到断链前的旧 `\r`/BEL、`V`/`E` 文本或旧 CAN RX 帧；
   `V\r` 必须正常响应；`O`/`C` 正常。调试器确认
   `usb_tx_session_drop_count`/`usb_tx_session_drop_bytes` 增长；
   临时启用 `cdc_task_monitor()` 后确认 `usb_tx_msg_MemPool_space`
   回到 32。
2. **仅暂停读取（不断链）**：打开串口但停止 `read()` >5 s，同时产生
   CAN RX/ACK；恢复读取后，暂停期间已入队的数据继续到达且不错位。
   `usb_tx_session_drop_count` 不应增长（允许
   `ERR_USBTX_BUSY`/`ERR_FULLBUF_USBTX` 按 Phase 16 语义出现）。
3. **RX 残留**：在断开前让主机发出未完成命令（例如只发送 `O` 行的一半
   或一条完整命令后立即拔线），重连后发送 `V\r`；旧命令不得在重连后
   被继续解析或执行，`usb_rx_session_drop_count` 增长。
4. **重复热插拔**：连续插拔/复位 ≥20 次，其中至少 5 次在 TX 队列非空时
   断开；每次重连后 `V\r` 正常，session drop 计数单调增长且无
   double-free/heap 泄漏，`usb_rx_msg_MemPool_space` 回到 32。
5. **批量模式**：v1 与 v2 各一次在批量会话中断链/重枚举；重连后先
   `V\r` 确认 ASCII，再 `H1` + 进入/退出批量；不得补发旧记录，也不得
   出现模式不一致。
6. **错误寄存器**：上述测试后 `V\r` 的 `ERR=` 不得**因会话 drain**
   置位 `ERR_USBTX_DROP`（会话丢弃是预期事件，不置错误位）。热插拔
   恰好落在 merge→submit 窗口时 `ERR_USBTX_DROP` 可能出现，属 Phase 16
   既有路径（`usbtxTask()` 在提交失败/未配置时计数并置位）；确认
   `ERR_USBTX_BUSY` 时间戳符合 Phase 16 语义。
7. **主机休眠/挂起（边界）**：如启用 USB suspend，确认设备休眠期间
   outbound 数据按“非 configured”丢弃、恢复后新数据正常；若产品要求
   休眠期间保留数据，需要重新定义该边界（当前实现有意丢弃）。
8. **RX rearm token 会话竞态（Phase 18 / P-17-1，核心）**：进入批量
   模式后触发一次 500 ms autobaud（`0x05` 记录，或
   `tools/juxi_canfd.py --autobaud 500`），在 `usbrxTask` 阻塞扫描期间
   由另一个主机线程/进程连续写 ≥33 个 64 B OUT 包（>32 块 RX 池），
   并在扫描窗口内快速拔插 USB 重枚举；重连后等待 1 s 再发 `V\r`。
   要求：`V\r` **必须正常响应**，不得持续 NAK/超时，不得补发旧数据。
   调试器确认 `usb_rx_msg_MemPool_space == 32`、`pClassData` 非 NULL
   且 `RxBuffer != NULL`、`usb_rx_session_drop_count` 增长。
   重复 ≥10 次；修复前该场景应能复现“重连后命令无响应”。

> 以上全部通过前，Phase 17/18 只能标记“源码修复、待上板”。

---

## 12. Phase 18 修复记录：RX rearm token 会话竞态（2026-11-06）

### 12.1 P-17-1 状态与修复

| 项 | 内容 |
|---|---|
| 问题 | 会话 reset 分支无条件 `osSemaphoreAcquire(..., 0)`；新会话在 reset 处理期间因 RX 池满释放的 token 被吞掉，OUT 端点保持 `RxBuffer == NULL`，主机命令永久 NAK |
| 触发条件 | 长时间阻塞（autobaud/内存重试）+ 主机填满 RX 队列/池 + 快速断链重枚举 |
| 修复 | 新增 `usb_rx_rearm_from_token()`：token 仅作提示，临界区内按 `pClassData`/`dev_state`/`RxBuffer` 决定丢弃/重挂/保留；reset 分支、每条消息后、10 ms 空闲轮询调用 |
| 不变量 | 已武装时不 double-arm；`pClassData == NULL` 时不武装；`pClassData` 非 NULL 但非 CONFIGURED（SUSPENDED）时保留 token；池块不足时归还 token；旧会话数据仍按代际 drain |
| 未改 | TX 锁/代际/会话语义（Phase 16/17）不变；`reference/` 未动 |

### 12.2 竞态复核

- reset 分支：`usb_rx_drain_stale()` 归还旧池块后再 rearm，池块不足的
  概率降低；若仍不足，token 归还，下一条消息释放池块后重试。
- 正常路径：消息处理后与 10 ms 空闲超时都会核对 token；即使 ISR 在
  helper 返回后才 release，下一次循环会处理新消息并再次尝试。
- 断链/重枚举：`USBD_CDC_DeInit()` 在调用 `CDC_DeInit_FS()` 后
  `USBD_free` 并置 `pClassData = NULL`；任务侧在临界区内看到 NULL 或
  非 CONFIGURED 时不武装，避免访问已释放的类数据。
- `taskENTER_CRITICAL()` 屏蔽 USB IRQ（优先级 5 ==
  `configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY`），检查与
  `SetRxBuffer`/`ReceivePacket` 不会与 DeInit/DataOut 交错。
- 静态 fallback 只用于 `CDC_Init_FS()` 的武装，不用于 rearm，避免与
  队列中仍被引用的 fallback 消息别名。

### 12.3 文档更正

- `usbtxTask` 直接帧：56 B → **72 B**；512 B 余量
  512 − 72 − 40 − 64 = **336 B**。
- `cdc_transmit`：16 B → **0 B**；`cdc_transmit.part.0` **32 B**。
- HIL 判据：`ERR_USBTX_DROP` 不得因会话 drain 置位；热插拔落在
  merge→submit 窗口时可能出现，属 Phase 16 既有路径。
- 新增 HIL 第 8 项（§11.6）验证上述竞态。

### 12.4 RAM / Flash 与验证

2026-11-06，Docker Ubuntu 22.04 + arm-none-eabi-gcc 10.3.1，`-O2 -g3`：

| 身份 | text | data | bss | RAM（data+bss） | RAM 余量 | Flash（bin） |
|---|---:|---:|---:|---:|---:|---:|
| product | 55544 | 528 | 27608 | 28136 / 32768（85.86%） | 4632 | 56112 / 131072（42.81%） |
| compat | 55580 | 532 | 27604 | 28136 / 32768（85.86%） | 4632 | 56152 / 131072（42.84%） |

- 相对 Phase 17：product/compat text 与 Flash（bin）均 +64，data/bss
  不变；增量全部是 rearm helper 代码，无新增静态变量。
- `.su` 由当前源码重新生成；host 全部 C 测试（ASan/UBSan）、双身份
  `slcan_ascii_test`、微基准、`juxi_canfd.py`、`usb_identity.py`、
  两个 Python 例程与 C 例程 PASS；`git diff --check` 通过。
- **host 未覆盖**：helper 依赖 FreeRTOS 临界区、USB 类驱动与真实 OUT
  端点状态；**未上板**。在 §11.6 第 8 项通过前，Phase 18 只能标记
  “源码修复、待上板”。
- **上板验收（未完成）**：§11.6 第 8 项通过 = 端点最终重新武装
  （`V\r` 有响应、`RxBuffer != NULL`、`usb_rx_msg_MemPool_space` 回到
  32），且旧会话数据不补发；host 只证明构建与既有逻辑未回归。

---

## 13. Phase 19 修复记录：剩余 P2/P3 收尾（2026-11-06）

### 13.1 状态

| 项 | 级别 | 状态 | 验证 |
|---|---|---|---|
| F-10 ON_BUS 下短 `S`/`Y` 假成功 | P2-01 | **已修复（待上板）**：所有 S/Y 形式命令层检查 OFF_BUS，否则 BEL 且不调用 setter | host 新增用例 |
| F-16 `E` 响应无 CR | P2-02 | **已修复（待上板）**：响应改为 `"CANable Error Register: %X\r"`，查询/不清除语义不变 | host 尾字节断言 |
| 0x82 `total/reported` 竞态 | P2-03 | **已修复（待上板）**：计数代际 + 临界区快照/提交，重置与上报交错不再下溢 | 代码审查；无 host |
| RX FIFO0 每次中断只读一帧 | P2-04 | **已修复（待上板）**：回调 drain 到 `FillLevel == 0` | 代码审查；无 host |
| RX rearm token 失败分支不归还 | P3（Phase 18 复核建议） | **已修复（待上板）**：`SetRxBuffer()` 失败时归还池块和 token | 代码审查；无 host |
| F-15 `H0/H1` ON_BUS 切换 | P2-01 同行 | **仍开放**：本次只处理 S/Y | — |
| P2-05/06 | P2 | **Phase 20 已修复（待上板）**，见 §14 | host 编译/断言；ARM 构建 |
| P2-07/08/09/11/12/13/14 | P2 | **仍开放**，见 §5.3 状态说明 | — |
| NOTICE 修改列表 | P2-10 | **已修复**：补至 Phase 19；根 README/firmware README 阶段状态未同步 | 文档审查 |

### 13.2 代码改动

- `Source/App/slcan.c`
  - `S`/`Y` 分支在 `can_is_enable() != OFF_BUS` 时直接返回
    `SLCAN_ERROR`，不再进入短码/5 字符/7 字符分支；短码的 `void`
    setter 不再有机会“静默成功”。
  - `E` 的格式化串补 `\r`；仍使用有界 `snprintf`（64 B 缓冲）。
- `Source/Bsp/can.c`
  - 新增 `can_bulk_tx_counters_epoch` 与
    `can_bulk_tx_counters_reset()`；`can_enable()`/`can_disable()`/
    `can_set_bulk_mode()` 的所有重置点统一走该 helper（临界区内清零
  + epoch++）。
  - `can_bulk_send_tx_done()` 在临界区内同时快照 total/drop/reported/
    epoch；发送前复查 epoch 与批量模式，成功入队后在临界区内仅当
    epoch 未变时提交 reported。
  - `HAL_FDCAN_RxFifo0Callback()` 改为 `while (FillLevel > 0)` 读取；
    OFF_BUS、池耗尽、软件队列满三条路径的计数语义不变。
- `Source/USB_Device/App/usbd_cdc_if.c`
  - `usb_rx_rearm_from_token()` 的 `SetRxBuffer()` 失败分支补
    `osSemaphoreRelease(usb_rx_full_lock_Semaphore)`。
- `tests/host/slcan_ascii_test.c`
  - 新增 `test_config_rejected_on_bus()`、
    `test_config_applied_off_bus()`、`test_e_response_cr()`；
    原有 S/Y 范围测试改为显式 OFF_BUS。
- `tools/juxi_canfd.py`
  - `--bitrate`/`--data-bitrate` 前自动补 `C`（S/Y 要求 OFF_BUS），
    随后 `--open` 再发 `O`；docstring 说明该前置条件。
- `firmware/NOTICE`：补 Phase 8 与 Phase 11–19 修改声明。

### 13.3 验证与尺寸

2026-11-06，Docker Ubuntu 22.04 + arm-none-eabi-gcc 10.3.1，`-O2 -g3`：

| 身份 | text | data | bss | RAM（data+bss） | RAM 余量 | Flash（bin） |
|---|---:|---:|---:|---:|---:|---:|
| product | 55960 | 528 | 27608 | 28136 / 32768（85.86%） | 4632 | 56528 / 131072（43.13%） |
| compat | 55996 | 532 | 27612 | 28144 / 32768（85.89%） | 4624 | 56568 / 131072（43.16%） |

- 相对 Phase 18：product/compat 的 text 与 Flash（bin）均 +416 B；
  data 不变；bss product 不变、compat +8 B（epoch 变量与对齐）。
- `.su`（同一 Docker 工具链）：`can_bulk_send_tx_done` 32→48 B
  （canrxTask 512 B）；`HAL_FDCAN_RxFifo0Callback` 136→144 B
  （ISR/MSP 栈 1 KB）；`slcan_parse_str` 32 B 不变。
- host：`slcan_bin_test`、`slcan_bulk_test`、`slcan_overflow_test`、
  双身份 `slcan_ascii_test`（含新增 S/Y/E 用例）、`bench_ascii`
  （校验和一致）全部 PASS。
- Python：`juxi_canfd.py`、`usb_identity.py`、两个例程的 `--self-test`
  全部 PASS；C 例程 PASS；`git diff --check` PASS。

### 13.4 host 覆盖边界

- 新增的 S/Y/E 用例直接编译真实 `App/slcan.c`，stub 只记录 setter 调用；
  能证明“ON_BUS 拒绝、OFF_BUS 生效、E 尾字节”，不能证明真实 FDCAN/USB
  行为。
- 0x82 epoch、RX FIFO drain-loop、rearm token 归还依赖 FreeRTOS 临界区、
  HAL FDCAN 与 USB 类驱动，**host 无覆盖**，只做了编译与代码审查。
- **未上板**：Phase 19 仍为“源码修复、待上板”。需要的 HIL 项：
  - ON_BUS 下 `S6\r`/`Y2\r` 回 BEL 且 `0x8A`/实际速率不变；`C` 后配置
    生效、`O` 后以新速率通信；
  - `E\r` 响应以 CR 结束；
  - 突发 3 帧以上 RX（FIFO0 一次中断 drain）与 0x82 计数在
    `C`/`O`/autobaud/批量模式切换边界不出现巨大值或回退；
  - RX 池满 + 快速插拔后 `V\r` 仍有响应（token 回归）。

### 13.5 残余风险

- 0x82：重置可能发生在“发送前 epoch 复查”与 `cdc_transmit()` 之间，
  此时最多一条旧会话的 0x82 记录可能已入队；由于 reported 不会跨 epoch
  提交，**不会**再造成下一次 `completed` 下溢。`[INFERRED，中]`
- RX drain-loop 没有显式迭代上限：FDCAN RX FIFO0 在本 HAL 中固定 3 元素
  （`SRAMCAN_RF0_NBR`），单帧 ISR 处理时间远小于 1 Mbps 经典帧的
  约 110 µs，持续流量下循环会追平并退出；极端总线错误/时钟异常仍需
  上板观察 `rx_fifo_lost`。`[COMPUTED/INFERRED，中]`
- F-15（`H0/H1` 在 ON_BUS 切换）与 P2-07/08/09/11/12/13/14 仍开放，
  P2-05/P2-06 已由 Phase 20 修复但仍需上板；不能因为 Phase 19/20
  通过 host 测试就认为固件可上板/可量产。

---

## 14. Phase 20 修复记录：P2-05 / P2-06（2026-11-07）

### 14.1 状态

| 项 | 级别 | 状态 | 验证 |
|---|---|---|---|
| producer 侧 `cdc_transmit()` 丢包不可观测（P2-05） | P2 | **已修复（待上板）**：新增 `cdc_transmit_ex()`；所有入队失败路径按来源累加 count/bytes；`cdc_transmit()` 保持旧 API | 双身份 host 编译/断言；代码审查 |
| IWDG 早期覆盖/USB 任务心跳/`Error_Handler()`（P2-06） | P2 | **已修复（待上板）**：IWDG 提前到 `HAL_Init()` 后；五路心跳；`Error_Handler()` 记录 `.noinit` 后软复位 | 双身份 ARM 构建；代码审查；无 host |
| P2-07/08/09/11/12/13/14 | P2 | **仍开放** | — |

### 14.2 代码改动

- `Source/USB_Device/App/usbd_cdc_if.h`
  - 新增 `usb_tx_reason_t`（`OTHER/RX_ASCII/RX_BIN/ACK_BEL/TX_DONE/
    STATS/ERROR_EVT/CMD_RESP/BULK_RESP/COUNT`）与
    `cdc_transmit_ex()` 声明；`cdc_transmit()` API/返回值不变。
- `Source/USB_Device/App/usbd_cdc_if.c`
  - `cdc_transmit_ex()` 在 NULL/len=0/len>MTU、会话未配置、池满、
    池分配失败、队列满六类失败路径累加
    `usb_tx_enqueue_drop_count[reason]`/`bytes[reason]`；成功路径不变。
  - 计数更新按 `__get_IPSR()` 选择 `taskENTER_CRITICAL()` 或
    `taskENTER_CRITICAL_FROM_ISR()`；当前所有调用点都在任务上下文，
    USB(5)/FDCAN(6) 中断优先级允许 FromISR 临界区，**没有**在 ISR
    中新增阻塞操作。
  - `cdc_transmit()` 改为 `USB_TX_REASON_OTHER` 包装；CAN RX ASCII/
    二进制记录、ACK/BEL、0x82、0x88、0x07、ASCII 命令响应与批量
    响应（0x83/0x84/0x85/0x86/0x87/0x89/0x8A）改用 `_ex` 传来源。
  - `cdc_task_monitor()` 增加两个 `[USB_TX_REASON_COUNT]` 快照数组。
  - P2-06：usbtxTask/usbrxTask 在每轮循环、malloc 1 s 重试、
    USBD_BUSY 5 s 重试内记心跳。
- `Source/Bsp/watchdog.c/.h`
  - 心跳从单一 canrx 扩展为五路（canrx/default/usbtx/usbrx/cantx），
    时间戳改用 `osKernelGetTickCount()`（SysTick），避免 TIM15 停止时
    HAL tick 冻结导致“心跳永远新鲜”。
  - `watchdog_service()` 只在五路心跳全部 ≤1000 ms 时写 `0xAAAA`。
  - `watchdog_init()` 仍在首次调用时启动 IWDG；新增 `watchdog_note()`。
- `Source/Core/Src/main.c`
  - `watchdog_init()` 移到 `HAL_Init()` 之后、`SystemClock_Config()`
    之前（5 s 启动预算，正常路径约 1.1 s）。
  - StartDefaultTask 在 1 s 自检、初始化后与主循环中记心跳并喂狗。
  - `Error_Handler()` 写 `.noinit` magic `"ERHD"` + `error_reg()` 后
    `NVIC_SystemReset()`；调试器断点仍可定位具体 HAL/USB 失败点。
  - 其它明确的 fatal 循环（HardFault/NMI/MemManage/BusFault/
    UsageFault、FreeRTOS `configASSERT`、`_exit`）本次不改：IWDG
    提前启动后，这些路径停止喂狗，5 s 内由 IWDG 复位；调试时
    `DBG_IWDG_STOP` 可保留现场。USB/HAL 的错误回调统一走
    `Error_Handler()`，已覆盖。
- `Source/Bsp/can.c`
  - `can_init()` 仅在 `watchdog_is_enabled()==0` 时兜底启动。
  - `cantxTask` 的信号量等待由 `osWaitForever` 改为 100 ms 超时并记
    心跳；autobaud 9×500 ms 扫描循环内补记 usbrx 心跳，避免合法
    扫描被误判为卡死。
- `tests/host/stubs/usbd_cdc_if.h`、`tests/host/stubs/slcan_stub.c`、
  `tests/host/slcan_ascii_test.c`：同步 `_ex` 桩与 reason 记录；V/E
  断言响应来源为 `USB_TX_REASON_CMD_RESP`。

### 14.3 尺寸与静态 RAM

2026-11-07，Docker Ubuntu 22.04 + arm-none-eabi-gcc 10.3.1，`-O2 -g3`：

| 身份 | text | data | bss | RAM（data+bss） | RAM 余量 | Flash（bin） |
|---|---:|---:|---:|---:|---:|---:|
| product | 56392 | 528 | 27704 | 28232 / 32768（86.16%） | 4536 | 56960 / 131072（43.46%） |
| compat | 56428 | 532 | 27708 | 28240 / 32768（86.18%） | 4528 | 57000 / 131072（43.49%） |

- 相对 Phase 19（product 55960/528/27608，RAM 28136；compat
  55996/532/27612，RAM 28144）：text 与 Flash 均 +432 B，data 不变，
  bss/RAM 均 +96 B。
- 新增静态 RAM 构成：`usb_tx_enqueue_drop_count[]` 与
  `usb_tx_enqueue_drop_bytes[]` 各 9×4 = 36 B（共 72 B）；
  五路心跳 `heartbeat_ms[5]` 20 B（替代旧 4 B，净 +16 B）；
  `g_error_handler_magic/code` 8 B（`.noinit`）。合计 +96 B。
- `cdc_task_monitor()` 的两个快照数组各 36 B，默认
  `-ffunction-sections -Wl,--gc-sections` 且 monitor 未被调用时会被
  丢弃（`nm` 中不存在）；临时启用 `cdc_task_monitor()` 后才会占用
  72 B。调试器也可直接读取静态计数器符号。
- `.su`：`cdc_transmit_ex` 8 B + `part.0` 40 B（旧 `cdc_transmit`
  0 B + `part.0` 32 B），调用者最坏栈 +16 B；`usbrxTask` 80 B
  （旧 88 B）、`usbtxTask` 72 B、`can_rx_process` 56 B、
  `can_tx_process_once` 80 B、`watchdog_note/service` 各 8 B、
  `Error_Handler` 8 B。canrxTask 最坏链约 56+48+64 = 168 B < 512 B；
  usbrxTask 解析最坏链仍由 `snprintf` 主导，约 80+32+~492+64 ≈ 668 B
  < 1024 B。无栈溢出风险回归。
- `make IWDG=0 BUILD_DIR=build-noiwdg` 编译通过：product
  56248/528/27704，RAM 28232，Flash 56816。

### 14.4 验证与 host 覆盖边界

- ARM product/compat 构建成功；新增代码无编译错误，warning 仍为既有
  的 `unused parameter`/`missing-field-initializers`/`type-limits`。
- host：`slcan_bin_test`、`slcan_bulk_test`、`slcan_overflow_test`、
  双身份 `slcan_ascii_test`（含新增 V/E reason 断言）、`bench_ascii`
  （校验和一致）全部 PASS。
- Python/例程：`juxi_canfd.py`、`usb_identity.py`、两个 Python 例程
  与 C 例程 `--self-test` 全部 PASS；`git diff --check` PASS。
- **host 无覆盖**：`cdc_transmit_ex()` 的计数、五路心跳与
  `watchdog_service()`、`Error_Handler()` 复位都依赖 FreeRTOS 临界区、
  IWDG 寄存器和真实任务调度，只能上板验证。
- 监控快照默认被 GC：如需调试器查看 `*_mon`，临时在 `main.c` 主循环
  启用 `cdc_task_monitor()`，或直接读 `usb_tx_enqueue_drop_count[]`/
  `usb_tx_enqueue_drop_bytes[]`。

### 14.5 上板验证（HIL）

1. **USB TX 拥塞按来源计数**：打开 CAN 通道并持续产生 RX，主机暂停
   `read()` 使 TX 池/队列满；调试器确认
   `usb_tx_enqueue_drop_count[USB_TX_REASON_RX_ASCII]` 或
   `[RX_BIN]` 增长、bytes 与丢弃帧长度一致；恢复读取后计数停止增长，
   设备不死机。批量模式下重复一次 0x02 记录路径。
2. **逐任务心跳 → IWDG 复位**：用 RTOS-aware 调试器分别 suspend
   `canrxTask`/`StartDefaultTask`/`usbtxTask`/`usbrxTask`/`cantxTask`
   之一（内核继续运行），每种情况应在约 5 s 内复位；复位后
   `0x8A reset_cause` 显示 IWDG。注意 `DBG_IWDG_STOP` 在调试器
   **halt 内核**时会冻结 IWDG，单纯断点挂起不会复位；需要断点方式
   验证时先清除 `DBGMCU->APB1FZR1` 的 `DBG_IWDG_STOP` 再继续运行。
   若调试器不支持单任务 suspend，可临时在该任务插入 >5 s 不记心跳
   的忙等（测试代码不得进入量产）。
3. **正常空闲不误复位**：不接 CAN、不插 USB 主机数据，仅供电运行
   ≥30 min，`uptime_ms` 连续增长、无 IWDG 复位；说明五路周期唤醒
   覆盖了空闲场景。
4. **autobaud 不误复位**：批量模式下执行 500 ms autobaud（9 个速率
   ≈4.5 s），设备不得在扫描期间复位，结束后正常返回 0x85。
5. **Error_Handler 复位**：在调试器中调用 `Error_Handler()`（或临时
   制造 `HAL_RCC_ClockConfig()` 失败），确认立即软复位；复位后读
   `.noinit` 的 `g_error_handler_magic == 0x45524844`、
   `g_error_handler_code` 为进入时的 `error_reg()`，`0x8A
   reset_cause` 显示 software reset。
6. **启动窗口**：确认从 `watchdog_init()` 到第一次成功喂狗 <5 s；
   人为在初始化中插入 >5 s 阻塞（临时测试代码，不得进入量产）应
   触发 IWDG 复位。

### 14.6 残余风险

- 五路心跳要求“创建且持续运行”。若 `cdc_task_init()`/`can_init()`
  的任务/对象创建失败，对应心跳永不更新，设备会进入约 5 s 的
  复位循环，而 Phase 7 的旧行为是保持 USB 可枚举以便读取错误。
  这是 P2-06“覆盖所有任务”的明确取舍；调试此类故障时需在
  复位前用调试器或 `.noinit` 记录捕获 `can_init_errors()`。
  `[INFERRED，高]`
- `canrxTask` 在持续 RX 且软件队列始终非空时可能长时间不阻塞，
  从而饿死同/低优先级的 StartDefaultTask（喂狗者）。该调度风险
  Phase 20 之前就存在；若 HIL 观察到高负载下 IWDG 复位，应提高
  喂狗任务优先级或把 `watchdog_service()` 移入更高优先级任务。
  `[INFERRED，中]`
- 计数只表示“入队失败”，不表示主机已消费；0x83 的“收到”语义
  仍未改变。要实现端到端交付确认需主机 ACK，超出 P2-05 范围。
  `[KNOWN]`
- 未上板：以上全部运行行为仍属“源码修复、待 HIL”。

---

## 15. Phase 21 修复记录：按需心跳、防饿死与复位循环保护（2026-11-07）

### 15.1 状态

| 项 | 级别 | 状态 | 验证 |
|---|---|---|---|
| Phase 20 副作用：任务创建失败 → 五路心跳缺一 → 5 s 复位循环，失去 USB 诊断 | P1（可靠性） | **已修复（待上板）**：心跳改为 require/release 掩码；失败任务不参与监督；降级继续运行 | 双身份 ARM 构建；代码审查；无 host |
| Phase 20 副作用：喂狗任务(24)低于 canrx(33)/usb(34)，持续 RX 可饿死 → 正常系统被误复位 | P0（机器人致命） | **已修复（待上板）**：StartDefaultTask 提高到 osPriorityHigh(40) | 双身份 ARM 构建；静态调度分析；HIL 第 35 项 |
| 复位循环保护/安全模式 | P1（机器人安全） | **已实现（待上板）**：连续 3 次 IWDG 复位进入安全模式，CAN 禁止开通道，只监督默认任务 | 双身份 ARM 构建；代码审查；HIL 第 36 项 |
| 长路径心跳 | P2 | **已复核/补强**：autobaud、BUSY 重试、malloc 重试、bulk 超时、can_disable 清单见 §15.4 | 代码审查 |
| Debug freeze 宏 | P3 | **已实现**：`JUXI_IWDG_DEBUG_FREEZE` 默认 1，`DEBUG_FREEZE=0` 可关闭 | 两种变体 ARM 构建 |

### 15.2 设计选择与理由

1. **按需覆盖而非固定五路**：`watchdog_required_mask` 每路一位。
   任务创建成功后 `watchdog_require()`，失败后 `watchdog_release()`。
   `watchdog_service()` 只检查 required 任务；`mask == 0` 时仍喂狗
   （喂狗者本身存活，设备应保持可诊断）。这把 Phase 20 的“缺一路
   即复位”改成“失败即降级”，同时保留对成功任务卡死的检测。
2. **喂狗优先级选 `osPriorityHigh(40)`**：现有应用任务最高 34
   （usbtx/usbrx），canrx/cantx 为 33。canrxTask 在持续 RX 时内层
   `while (xQueueReceive(...))` 可以长时间不阻塞；FreeRTOS 抢占式
   同优先级轮转、低优先级不运行，所以 24 的喂狗任务会被饿死。
   选 40 而不是 35：比现有最高应用任务高 6 级，给未来新增 35–39
   优先级任务留余量；该任务 100 ms 周期只运行几微秒，抢占开销可忽略。
   `[COMPUTED/INFERRED，待 HIL]`
3. **启动宽限期 2000 ms**：任务创建成功到第一次被调度之间可能隔着
   USB/CAN 初始化；宽限期内无条件喂狗，避免合法启动被误判。宽限期
   从第一次 `watchdog_service()` 起算，而默认任务自检循环已开始喂狗，
   因此 5 s 启动预算仍成立（正常约 0.1 s 首次喂狗，约 1.1 s 完成
   初始化）。
4. **安全模式“只监督默认任务”**：连续 3 次 IWDG 复位说明存在重复
   卡死；如果继续监督疑似卡死的任务，会继续复位。安全模式释放
   CAN/USB 心跳，只保留 `WD_TASK_DEFAULT`。CAN/USB 任务仍运行（健康
   时 USB 诊断可读），但不再能让设备复位。代价：若卡死的恰是 USB
   任务，USB 可能无响应，需要断电重启；这是“机器人稳定性优先于
   自愈”的取舍。`[INFERRED，中]`
5. **CAN 初始化失败后的门禁**：新增 `can_initialized`。`can_init()`
   失败后 `can_enable()` 直接 -1，避免 HAL 被打开、`bus_state` 置
   ON_BUS 后 TX 路径解引用 NULL 队列/池；`can_tx()` 也拒绝并在池非
   NULL 时归还消息块。安全模式复用同一门禁思路：CAN 初始化但
   `can_enable()` 恒拒绝，总线永远 OFF_BUS。
6. **streak 清零策略**：正常模式运行 ≥60 s 自动清零；安全模式本启动
   周期内不主动清零。任何非 IWDG 复位都会在下次启动时清零 streak，
   因此软件复位/重新上电可退出安全模式。未新增主机清除命令，避免
   扩大 ASCII/二进制协议面。若退出后仍连续 IWDG 复位，会重新累计。

### 15.3 代码改动

- `Source/Bsp/watchdog.h/.c`
  - 心跳枚举改为 `WD_TASK_CANRX/DEFAULT/USBTX/USBRX/CANTX`。
  - 新增 `watchdog_require()`/`watchdog_release()`；`watchdog_note()`
    直接使用新枚举。
  - `watchdog_service()` 只检查 required 任务；新增 2000 ms 启动
    宽限期；`heartbeat_ms == 0` 表示“创建后从未记心跳”。
  - 调试器快照 `watchdog_required_mask_mon`/
    `watchdog_stale_mask_mon`。
  - `JUXI_IWDG_DEBUG_FREEZE`（默认 1）控制 `DBG_IWDG_STOP`。
- `Source/Bsp/system.h/.c`
  - 新增 `system_mark_degraded()`/`system_is_degraded()`/
    `system_degraded_reason()` 与 `system_enter_safe_mode()`/
    `system_is_safe_mode()`；降级原因位 USB/CAN/安全模式。
- `Source/Bsp/device_info.h/.c`
  - 新增独立 `.noinit` `g_boot_guard`（magic `"JXSG"`，
    `iwdg_streak`）；`device_info_init()` 在清 RMVF 前按
    `IWDGRSTF` 递增/清零。
  - 新增 `device_info_iwdg_reset_streak()` 与
    `device_info_boot_guard_tick()`（正常模式 60 s 清零）。
- `Source/App/error.h`
  - 追加 `ERR_TASKCREATE`（bit 10）与 `ERR_SAFE_MODE`（bit 11），
    已有错误位不变，`ERR_MAX` 10→12。
- `Source/Core/Src/main.c`
  - `defaultTask_attributes.priority`: `osPriorityNormal` →
    `osPriorityHigh`。
  - `main()`：streak ≥3 时进入安全模式并置 `ERR_SAFE_MODE`；
    默认任务创建失败 → `Error_Handler()`；成功后 require DEFAULT。
    创建 LED 任务失败只记录 `ERR_TASKCREATE`。
  - `StartDefaultTask`：自检循环内即 `watchdog_service()`；
    `cdc_task_init()`/`can_init()` 成功/失败分别 require/release，
    失败置降级；安全模式释放 CAN/USB 心跳并设置 50 ms 快闪。
  - 主循环增加 `device_info_boot_guard_tick()`。
  - `ledrdyTask` 新增 `LED_STATE_BLINK_50MS`（50 ms 快闪）。
- `Source/Bsp/can.c`
  - 新增 `can_initialized` 门禁；`can_enable()` 在未初始化或安全模式
    时返回 -1（分别置 `ERR_PERIPHINIT`/`ERR_SAFE_MODE`）；
    `can_tx()` 在未初始化时拒绝并安全归还消息块。
  - 任务创建失败追加 `ERR_TASKCREATE`。
  - 心跳调用点改用 `WD_TASK_*`。
- `Source/USB_Device/App/usbd_cdc_if.c`
  - 任务创建失败置 `ERR_TASKCREATE`。
  - malloc 1 s 重试拆成 4×250 ms，每段记心跳；心跳调用点改用
    `WD_TASK_*`。
- `Makefile`/`Dockerfile`/`scripts/build_arm.sh`
  - 新增 `DEBUG_FREEZE`（默认 1）→ `JUXI_IWDG_DEBUG_FREEZE`。

### 15.4 长路径心跳清单

| 路径 | 阻塞/耗时 | 补记方式 | 结论 |
|---|---|---|---|
| `can_autobaud()` 9 个速率 | 每次 ≤500 ms，总 ≈4.5 s | 每段 `osDelay` 后 `note(USBRX)` | 间隔 <1000 ms |
| usbtxTask USBD_BUSY | 1 ms 退避，总上限 5 s | 每次重试 `note(USBTX)` | 间隔 <1000 ms |
| usbtxTask/usbrxTask malloc | 原 1000 ms，阈值也是 1000 ms | 拆 4×250 ms，每段 note | 消除边界抖动 |
| bulk 半帧超时 | 10 ms 轮询 | 每轮循环 note(USBRX) | 间隔 <1000 ms |
| `can_disable()` 暂停/清队列 | 32+32 项非阻塞 drain + HAL DeInit | 调用者单条命令内完成；autobaud 内部 note | 远 <1000 ms |
| `can_tx_ack_flush()`/错误事件 | 队列满立即返回 | 不构成长期阻塞 | 无需额外 note |

结论：所有可能长时间不返回的路径都不超过 1000 ms 心跳间隔；没有
新增“在阻塞循环内不记心跳”的路径。`[COMPUTED，未上板]`

### 15.5 尺寸（2026-11-07，Docker arm-none-eabi-gcc 10.3.1，-O2 -g3）

| 身份 | text | data | bss | RAM（data+bss） | Flash（bin） |
|---|---:|---:|---:|---:|---:|
| product | 57048 | 528 | 27752 | 28280 / 32768（86.30%） | 57616 / 131072（43.96%） |
| compat | 57068 | 532 | 27756 | 28288 / 32768（86.33%） | 57640 / 131072（43.98%） |

- 相对 Phase 20：product text/Flash +656 B、compat +640 B，bss/RAM
  +48 B；data 不变。
- `DEBUG_FREEZE=0` product：`57032/528/27752`，RAM 28280，
  Flash 57600。
- `IWDG=0` product：`56808/528/27736`，RAM 28264，Flash 57376。
- 静态 RAM 构成见 `docs/12 §15.1`；无新增 heap/任务/队列/池。
- `.su`：`watchdog_service` 16 B、`device_info_boot_guard_tick`
  16 B、`StartDefaultTask` 8 B、`main` 24 B；最坏链约 88 B < 512 B。

### 15.6 验证

- ARM product/compat 构建成功；`DEBUG_FREEZE=0` 与 `IWDG=0` 变体
  编译、链接成功。warning 仍为既有 `unused parameter`/
  `missing-field-initializers`/`type-limits`，无新增。
- host：`slcan_bin_test`、`slcan_bulk_test`、`slcan_overflow_test`、
  双身份 `slcan_ascii_test`、`bench_ascii` 全部 PASS。
- Python/例程：`juxi_canfd.py`、`usb_identity.py`、两个 Python 例程
  与 C 例程 `--self-test` 全部 PASS；`git diff --check` PASS。
- **host 无覆盖**：`watchdog_service()` 宽限期/掩码、streak 状态机、
  安全模式、`can_initialized` 门禁、`DBG_IWDG_STOP` 宏。它们依赖
  FreeRTOS 调度、IWDG/RCC/DBGMCU 寄存器与 `.noinit` 保持行为，只能
  上板验证。

### 15.7 HIL

见 `docs/10 §6` 第 34–39 项：任务创建失败降级、持续高负载 RX 不
误复位、连续 3 次 IWDG 复位进入安全模式、60 s 后 streak 清零、
Debug freeze 开关、CAN 初始化失败门禁。Phase 23 追加：连续 3 次软复位
后安全模式、第 4 次启动失败进入诊断停车（IWDG 被喂、LED 慢闪、不复位）、
栈溢出钩子的 streak 累计、以及两条 streak 独立 60 s 清零。

### 15.8 残余风险

- **软件复位循环保护（Phase 22/23）**：`Error_Handler()` 的连续软复位
  计入 `soft_streak`（`.noinit` magic `"JXSF"`）；达到 3 次后 `main()`
  进入安全模式，第 4 次仍在启动早期失败时改为**诊断停车**（喂 IWDG +
  LED 慢闪，中断关闭），不再无界复位。栈溢出钩子也计入 `soft_streak`。
  代价：持续性时钟/默认任务创建失败不会自愈，需要断电或调试器介入。
  `[KNOWN，待 HIL]`
- **安全模式只监督默认任务**：若卡死的是 USB 任务，USB 诊断可能
  不可用且不会复位，需要断电重启；若卡死的是默认任务，仍会复位。
  这是稳定性优先的取舍。`[INFERRED，中]`
- **streak 的 .noinit 假设**：掉电后魔数可能偶然匹配（概率 2^-32），
  或 SRAM 保持行为与 STM32G431 数据手册的保留区不同；HIL 需覆盖
  上电、引脚复位、软件复位、IWDG 复位四种组合。`[KNOWN/INFERRED]`
- **LSI 偏差**：5 s 是标称 LSI 32 kHz 的设计值，实机超时可能 ±5%
  或更大；心跳 1000 ms/宽限 2000 ms 的余量按标称值计算。`[KNOWN]`
- **CAN 初始化失败门禁**只在代码路径上验证；未能注入真实的堆耗尽/
  任务创建失败，需 HIL 第 34/39 项确认。
- 未上板：以上运行行为仍属“源码修复、待 HIL”。

---

## 16. 规则遵守声明

- 本报告主体（Phase 14 评估）未修改任何固件代码或 `reference/`；
  Phase 15/16/17/18/19/20/21 的源码修复见
  §9/§10/§11/§12/§13/§14/§15。
- 所有“必须上板”的结论均标注未实测；所有数值均给出构建/测试口径。
- `[RULES I BROKE]`：无。未使用 `[GUESS]`；未把 `[FRAME]` 结论翻译成
  现实结论；未编造法规/引用。
