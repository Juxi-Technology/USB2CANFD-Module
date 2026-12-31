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
> 方式：全部内联完成；未使用 workflow/子 agent/后台任务；未修改
> `reference/`；Phase 14 主体未修改固件代码（Phase 15–21 修复见 §9–§15）。
>
> 标签与置信度：`[KNOWN]` 训练/规范/源码事实；`[COMPUTED]` 本次计算或
> 实测；`[INFERRED]` 推断。置信度：高 ≥80%、中 50–80%、低 20–50%。
> 本报告不使用 `[GUESS]`。

---

## 0. 评估摘要

| 项目 | 结果 | 证据/置信度 |
|---|---|---|
| ARM 构建 | product/compat 均通过；Flash 使用 41.66%/41.68%；静态 RAM 85.62%/85.64% | 本次 Docker 实测 `[COMPUTED，高]` |
| host 测试 | 5 个 C 测试 + 4 个 Python 自测 + C 例程全部 PASS | 本次实测 `[COMPUTED，高]` |
| 任务栈 | Phase 15 起 ledrdy 512 B、usbrx 1024 B；静态栈余量约 336/448 B | §9 `[COMPUTED，高]` |
| 内存 | FreeRTOS heap 19456 B，静态估算需求 17768 B，余量 1680 B（8.6%）；heap 大小未改 | `docs/12 §8.3/§10` `[COMPUTED，中高]` |
| 合规 | GPL-3.0 文件齐全；NOTICE 含上游声明与修改列表 | §6.1 `[KNOWN，高]` |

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
| IWDG 5 s + 复位原因 + `.noinit` | 已实现 | `watchdog.c`、`device_info.c`、`.ld:168-180` |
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
| LSI 偏差 | 5 s 是 32 kHz 标称值；实际超时随 LSI 偏差 | `[COMPUTED，高]` |

**结论**：IWDG 的公式、启动序列、心跳耦合在源码层面正确；Phase 14
记录的覆盖范围（早期初始化/USB 任务）与早期 `Error_Handler` 无复位
已在 Phase 20/21 处理。`[COMPUTED，高]`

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
`cdc_transmit` 失败重试与代际清理逻辑自洽。观察点在 USB 消费端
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
| 全局过滤器 | `FDCAN_REJECT` 非匹配 + `FDCAN_FILTER_REMOTE`（接受远程帧）；默认 id/mask=0 | `can.c:634-637`、`docs/08 §2.5` `[KNOWN，中]` |

#### 2.3.3 RX 路径

| 检查项 | 结论 | 证据/标签 |
|---|---|---|
| 池耗尽 | 读走丢弃并 `can_rx_pool_drop_count++`；不会堵死 FIFO | `can.c:1821-1828` `[KNOWN，高]` |
| 软件队列满 | 释放块并 `can_rx_enqueue_drop_count++` | `can.c:1837-1841` `[KNOWN，高]` |
| FIFO 溢出 | 启用 `RX_FIFO0_MESSAGE_LOST` 并计数 | `can.c:642-647,1800-1805` `[KNOWN，高]` |
| 时间戳扩展 | HAL 先 RX 回调后 TSW；`slcan_bin_extend_timestamp()` 三分支；已有 host 测试 | `can.c:1786-1795`、`slcan_bin_test.c` `[KNOWN，高]` |
| **FIFO 只读一帧** | HAL 每个 IRQ 只回调一次，回调只 `HAL_FDCAN_GetRxMessage()` 一次；若 FIFO 已累积多帧且 RF0N 是事件标志，剩余帧可能等到下一帧才读 | `can.c:1797-1851`、HAL `stm32g4xx_hal_fdcan.c:2985-2998` `[INFERRED，中]` |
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
| **解析状态 ISR 竞态** | `CDC_DeInit_FS()`（USB ISR）复位 `usbrx_parse_state`、`bulk_proto`、`bulk_enter_v2_len`、`bulk_enter_pending_ms` 和 `slcan_bulk` 静态状态，而 usbrxTask 可能正在使用；这些变量未加 `volatile`/临界区 | `usbd_cdc_if.c:122-133,309-330,972-1240`、`slcan_bulk.c:25-41` `[INFERRED，中；F-31，Phase 16 修复]` |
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
| product 默认 | VID:PID `0x1209:0x0001`、`Juxi`/`Juxi USB2CANFD`、裸 UID96、V `Juxi USB2CANFD V1.0.0\r` | `juxi_brand.h:51-59` `[KNOWN，高]` |
| compat 显式 | `0x0483:0x5740`（ST）、`WeAct Studio`/`USB2CANV2 ComPort`、`B2`+UID96、V `WeAct Studio V1.0.0.0\r` | `juxi_brand.h:60-69` `[KNOWN，高]` |
| 0x8A 版本 | product `"1.0.0"`、compat `"1.0.0.0"` | `juxi_brand.h:57,66`、`device_info.c:107-110` `[KNOWN，高]` |
| serial 长度 | product 50 B、compat 54 B；`Get_SerialNum()` 写入 24/26 个 UTF-16 字符，无越界 | `usbd_desc.h:84-85`、`usbd_desc.c:339-362` `[COMPUTED，高]` |
| strings 隔离 | product：`Juxi` 7 次、`WeAct` 0 次；compat：`Juxi` 0 次、`WeAct` 5 次 | 本次 `strings` 实测 `[COMPUTED，高]` |
| INF | `USB\VID_1209&PID_0001[&MI_00]`；4 条硬件 ID；`CatalogFile=JuxiUsb2CanFd.cat` | `juxi_usb2canfd.inf` `[KNOWN，高]` |
| 一致性工具 | `usb_identity.py --check/--strict` 检查头文件与 INF 身份一致性 | `tools/usb_identity.py` `[COMPUTED，高]` |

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

### 3.3 FreeRTOS heap 估算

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
  **2576 B（13.2%）**。`[COMPUTED，中高]`
- 初始化阶段所有分配单调递增、无中间释放，碎片风险低；
  运行期消息池只操作预分配数组，不再进 heap。`[INFERRED，中]`
- 运行期用 0x8A 的 `heap_free/heap_min` 观察；健康判据建议两者 ≥1.5–2 KB。
- **[Phase 15 已应用]** ledrdy 128→512、usbrx 512→1024，heap 需求
  +896 B → 17768 B / 可用 19448 B，余量 **1680 B（8.6%）**。
  未改 `configTOTAL_HEAP_SIZE`；运行期读 `heap_min`，若 <1.5 KB 按
  `docs/12 §8.6` 处理。`[COMPUTED，中高]`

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

`[COMPUTED，高；基于实际 .su 与反汇编]`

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
  保持有效）；默认 `nano.specs`/`gc-sections` 行为以实际构建配置为准。
  `[KNOWN/INFERRED，中]`
- `Source/Debug/WeAct-USB2CANFDV2.hex` 是上游预编译 hex（F-18），
  不是本仓库固件；本仓库烧录使用 `firmware/build*/` 产物。`[KNOWN，高]`
- CI 使用 `ubuntu-latest` 的 `gcc-arm-none-eabi`，版本随 runner 镜像更新；
  与 Docker 10.3.1 可能有差异，size/栈帧会漂移。`[INFERRED，中]`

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
  可用 DWT 复核。`[INFERRED，中]`

### 4.4 CI 覆盖

`.github/workflows/ci.yml` 覆盖：

- host C 测试（ASan/UBSan）、ASCII 双身份测试；
- Python 自测、C 例程；
- ARM product/compat 构建、size、strings 品牌隔离；
- 上传 ELF/HEX/MAP。

`bench_ascii` 不进 CI（运行时间依赖宿主）；本地按相同命令复跑通过。
`[KNOWN，高]`

## 6. 合规与产品化

### 6.1 GPL/NOTICE/LICENSE

| 项 | 状态 | 证据 |
|---|---|---|
| GPL-3.0 全文 | 根 `LICENSE` 与 `firmware/LICENSE` 字节一致 | `md5` 相同 `[COMPUTED，高]` |
| 上游归属 | `firmware/NOTICE` 保留 WeAct 上游、GPL-3.0、修改声明 | `NOTICE:1-20` `[KNOWN，高]` |
| 修改列表 | 覆盖 Phase 0–19（Phase 8/11–19 已补录） | `NOTICE` `[KNOWN，高]` |
| 源码内修改标记 | 各文件有 `[Phase N]`/`[FIX-*]` 注释 | 源码 `[KNOWN，高]` |
| 完整对应源码 | 本仓库包含 firmware/tests/tools/docs/构建脚本 | `docs/10 §4.6` `[KNOWN，高]` |
| 第三方声明 | HAL BSD-3、CMSIS Apache-2.0、FreeRTOS MIT、ST USB Device Library、printf MIT、perf_counter Apache-2.0 | `NOTICE` 末尾 `[KNOWN，高]` |

### 6.2 VID/PID、INF、cangaroo

| 项 | 状态 | 证据 |
|---|---|---|
| product VID/PID | `0x1209:0x0001` | `juxi_brand.h:52-54` `[KNOWN，高]` |
| compat VID/PID | `0x0483:0x5740` | `juxi_brand.h:61-63` `[KNOWN，高]` |
| INF | 匹配 `VID_1209&PID_0001[&MI_00]`；4 条硬件 ID | `juxi_usb2canfd.inf` `[KNOWN，高]` |
| cangaroo | 原版识别 compat（`0x0483:0x5740` + `B2` 前缀）；product 使用独立身份 | `docs/07` `[KNOWN，高]` |
| 品牌隔离 | product ELF 无 `WeAct`；compat ELF 无 `Juxi` | 本次 `strings` 实测 `[COMPUTED，高]` |
| 商标 | `WeAct` 仅用于归属/compat | `docs/10 §4.6` `[KNOWN，中]` |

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

## 9. Phase 15 修复记录（2026-11-06）

> 全部内联完成；未使用 workflow/子 agent/后台任务；未修改
> `reference/`。本节记录源码修复、静态复核、目标构建与 host 回归。

### 9.1 P0/P1 状态

| ID | Phase 14 结论 | Phase 15 状态 | 证据 |
|---|---|---|---|
| P0-01 | ledrdyTask 128 B 栈首次阻塞即越界 | **已修复**：栈 512 B；`configCHECK_FOR_STACK_OVERFLOW=2` + hook | `main.c`、`FreeRTOSConfig.h`；静态链 168 B，余 ~336 B |
| P1-01 | usbrxTask 512 B 栈在 snprintf 链临界/溢出 | **已修复**：栈 1024 B | `usbd_cdc_if.c`；静态链 568 B，余 ~448 B |
| P1-02 | 两处 pvPortMalloc 未判空 | **已修复**：判空 + 错误位 + 1 s 重试 | `usbd_cdc_if.c`、`error.h`；heap 估算 17768/19448 B |
| P1-03/P1-04 | USB 消费端丢包、DeInit 竞态 | Phase 16 修复 | 见 §10 |

> Phase 16 修复 P1-03/P1-04，记录见 §10。`[COMPUTED，高]`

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
- 用 `0x8A` 读取 `heap_free/heap_min`；若 `heap_min < 1.5 KB`，按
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
- 运行期观察项：栈高水位、hook 触发/复位、heap_min、`stack_usbrx`。

### 9.6 设计边界

- 栈溢出检测是任务切换时的软件检查，不是即时硬件保护；若溢出先
  破坏 heap 再被检测到，hook 只能记录并复位，不能恢复数据。
- heap 静态余量从 2576 B 降到 1680 B（8.6%）；若 `heap_min`
  接近 0，按 `docs/12 §8.6` 处理。`configUSE_MALLOC_FAILED_HOOK`
  保持 0，任务/队列/池创建失败依赖现有返回值检查与 `ERR_PERIPHINIT`。
- P1-03/P1-04 在 Phase 16 已修复（见 §10）。

---

## 10. Phase 16 修复记录（2026-11-06）

> 全部内联完成；未使用 workflow/子 agent/后台任务；未修改
> `reference/`。本节记录源码修复、静态复核、目标构建与 host 回归。

### 10.1 P1 状态

| ID | Phase 14/15 结论 | Phase 16 状态 | 证据 |
|---|---|---|---|
| P1-03 | 100 ms 超时清空 USB TX 队列；`TransmitPacket()` 返回值未检查；BUSY/FAIL 整批丢失 | **已修复**：超时不清队列；检查提交返回值；BUSY 1 ms 退避重试同一缓冲（≤5 s）；5 s 后计数丢弃本缓冲；USB 未配置时不消费队列 | `usbd_cdc_if.c` `usbtxTask()`；`ERR_USBTX_BUSY`/`ERR_USBTX_DROP` |
| P1-04 | DeInit ISR 直接改写解析/bulk 状态；`bulk_enter()` 两步写可被 ISR 插入 | **已修复**：ISR 只置 `usb_rx_reset_pending`/`usb_tx_reset_pending`；usbrxTask 在任务上下文先退出批量、再复位解析状态；bulk_enter/exit 改为“先初始化、最后发布单字节 volatile 标志” | `usbd_cdc_if.c` `CDC_DeInit_FS()`、`usb_rx_reset_session()`、`bulk_enter()`、`bulk_exit()` |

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
  `can_set_bulk_mode()` 调用链，未增加新的最坏深度。`[COMPUTED，高]`

### 10.5 验证与回归

- ARM product/compat 构建、链接、`arm-none-eabi-size` 均通过；
  `.su` 由同一 Docker 工具链重新生成（host `build/*.su` 是 Phase 15
  旧文件，未用于本次结论）。
- host：`slcan_bin_test`、`slcan_bulk_test`、`slcan_overflow_test`、
  双身份 `slcan_ascii_test` 全部 PASS（ASan/UBSan）；`juxi_canfd.py`、
  `usb_identity.py`、两个 Python 例程、C 例程自测全部 PASS；
  `git diff --check` 通过。
- 运行验证项：DeInit pending、TX 锁、`USBD_CDC_TransmitPacket()`
  返回值与主机暂停读取路径。`[KNOWN，高]`

## 11. Phase 17 修复记录：USB 会话边界（2026-11-06）

> 全部内联完成；未使用 workflow/子 agent/后台任务；未修改
> `reference/`。本节记录源码修复、静态复核、目标构建与 host 回归。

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
- **边界说明**：`usb_session_generation` 为 8 位；只有在连续 256 次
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
- 运行验证项：USB 会话代际、DeInit pending、TX 锁、
  `USBD_CDC_TransmitPacket()` 返回值与主机暂停读取路径。`[KNOWN，高]`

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
- 会话 drain 判据：`ERR_USBTX_DROP` 不得因会话 drain 置位；热插拔落在
  merge→submit 窗口时可能出现，属 Phase 16 既有路径。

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
- 端点重新武装判据：`V\r` 有响应、`RxBuffer != NULL`、
  `usb_rx_msg_MemPool_space` 回到 32，且旧会话数据不补发。

---

## 13. Phase 19 修复记录：剩余 P2/P3 收尾（2026-11-06）

### 13.1 状态

| 项 | 级别 | 状态 | 验证 |
|---|---|---|---|
| F-10 ON_BUS 下短 `S`/`Y` 假成功 | P2-01 | **已修复**：所有 S/Y 形式命令层检查 OFF_BUS，否则 BEL 且不调用 setter | host 新增用例 |
| F-16 `E` 响应无 CR | P2-02 | **已修复**：响应改为 `"CANable Error Register: %X\r"`，查询/不清除语义不变 | host 尾字节断言 |
| 0x82 `total/reported` 竞态 | P2-03 | **已修复**：计数代际 + 临界区快照/提交，重置与上报交错不再下溢 | 代码审查 |
| RX FIFO0 每次中断只读一帧 | P2-04 | **已修复**：回调 drain 到 `FillLevel == 0` | 代码审查 |
| RX rearm token 失败分支不归还 | P3（Phase 18 复核建议） | **已修复**：`SetRxBuffer()` 失败时归还池块和 token | 代码审查 |
| F-15 `H0/H1` ON_BUS 切换 | P2-01 同行 | Phase 19 调整 S/Y；H0/H1 保持原行为 | — |
| P2-05/06 | P2 | **Phase 20 已修复**，见 §14 | host 编译/断言；ARM 构建 |
| NOTICE 修改列表 | P2-10 | **已修复**：补至 Phase 19 | 文档审查 |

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

### 13.4 验证说明

- 新增的 S/Y/E 用例直接编译真实 `App/slcan.c`，stub 只记录 setter 调用；
  覆盖“ON_BUS 拒绝、OFF_BUS 生效、E 尾字节”。`[KNOWN，高]`
- 0x82 epoch、RX FIFO drain-loop、rearm token 归还依赖 FreeRTOS 临界区、
  HAL FDCAN 与 USB 类驱动，完成编译与代码审查。`[KNOWN，高]`

### 13.5 设计边界

- 0x82：重置可能发生在“发送前 epoch 复查”与 `cdc_transmit()` 之间，
  此时最多一条旧会话的 0x82 记录可能已入队；由于 reported 不会跨 epoch
  提交，不会再造成下一次 `completed` 下溢。`[INFERRED，中]`
- RX drain-loop 没有显式迭代上限：FDCAN RX FIFO0 在本 HAL 中固定 3 元素
  （`SRAMCAN_RF0_NBR`），单帧 ISR 处理时间远小于 1 Mbps 经典帧的
  约 110 µs，持续流量下循环会追平并退出。`[COMPUTED/INFERRED，中]`
- F-15（`H0/H1` 在 ON_BUS 切换）保持原行为；P2-07/08/09/12/13/14 记录
  在 §13.1 历史清单；P2-05/P2-06 由 Phase 20 处理。

---

## 14. Phase 20 修复记录：P2-05 / P2-06（2026-11-07）

### 14.1 状态

| 项 | 级别 | 状态 | 验证 |
|---|---|---|---|
| producer 侧 `cdc_transmit()` 丢包不可观测（P2-05） | P2 | **已修复**：新增 `cdc_transmit_ex()`；所有入队失败路径按来源累加 count/bytes；`cdc_transmit()` 保持旧 API | 双身份 host 编译/断言；代码审查 |
| IWDG 早期覆盖/USB 任务心跳/`Error_Handler()`（P2-06） | P2 | **已修复**：IWDG 提前到 `HAL_Init()` 后；五路心跳；`Error_Handler()` 记录 `.noinit` 后软复位 | 双身份 ARM 构建；代码审查 |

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
- 监控快照默认被 GC：如需调试器查看 `*_mon`，临时在 `main.c` 主循环
  启用 `cdc_task_monitor()`，或直接读 `usb_tx_enqueue_drop_count[]`/
  `usb_tx_enqueue_drop_bytes[]`。

### 14.6 设计取舍

- 五路心跳要求“创建且持续运行”。若 `cdc_task_init()`/`can_init()`
  的任务/对象创建失败，对应心跳永不更新，设备会进入约 5 s 的
  复位循环，而 Phase 7 的旧行为是保持 USB 可枚举以便读取错误。
  这是 P2-06“覆盖所有任务”的明确取舍；调试此类故障时需在
  复位前用调试器或 `.noinit` 记录捕获 `can_init_errors()`。
  `[INFERRED，高]`
- `canrxTask` 在持续 RX 且软件队列始终非空时可能长时间不阻塞，
  从而饿死同/低优先级的 StartDefaultTask（喂狗者）。Phase 21 已将
  StartDefaultTask 提高到 `osPriorityHigh(40)`。`[INFERRED，中]`
- 计数表示“入队失败”，不表示主机已消费；0x83 的“收到”语义
  为入队确认。端到端交付确认由主机 ACK 完成，属于 P2-05 之外的范围。
  `[KNOWN]`

---

## 15. Phase 21 修复记录：按需心跳、防饿死与复位循环保护（2026-11-07）

### 15.1 状态

| 项 | 级别 | 状态 | 验证 |
|---|---|---|---|
| Phase 20 副作用：任务创建失败 → 五路心跳缺一 → 5 s 复位循环，失去 USB 诊断 | P1（可靠性） | **已修复**：心跳改为 require/release 掩码；失败任务不参与监督；降级继续运行 | 双身份 ARM 构建；代码审查 |
| Phase 20 副作用：喂狗任务(24)低于 canrx(33)/usb(34)，持续 RX 可饿死 → 正常系统被误复位 | P0（机器人致命） | **已修复**：StartDefaultTask 提高到 osPriorityHigh(40) | 双身份 ARM 构建；静态调度分析 |
| 复位循环保护/安全模式 | P1（机器人安全） | **已实现**：连续 3 次 IWDG 复位进入安全模式，CAN 禁止开通道，只监督默认任务 | 双身份 ARM 构建；代码审查 |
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
   `[COMPUTED/INFERRED]`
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
新增“在阻塞循环内不记心跳”的路径。`[COMPUTED]`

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
- 运行验证项：`watchdog_service()` 宽限期/掩码、streak 状态机、安全模式、
  `can_initialized` 门禁、`DBG_IWDG_STOP` 宏。

### 15.8 设计取舍

- **软件复位循环保护（Phase 22/23）**：`Error_Handler()` 的连续软复位
  计入 `soft_streak`（`.noinit` magic `"JXSF"`）；达到 3 次后 `main()`
  进入安全模式，第 4 次仍在启动早期失败时改为**诊断停车**（喂 IWDG +
  LED 慢闪，中断关闭），不再无界复位。栈溢出钩子也计入 `soft_streak`。
  代价：持续性时钟/默认任务创建失败不会自愈，需要断电或调试器介入。
  `[KNOWN]`
- **安全模式只监督默认任务**：若卡死的是 USB 任务，USB 诊断可能
  不可用且不会复位，需要断电重启；若卡死的是默认任务，仍会复位。
  这是稳定性优先的取舍。`[INFERRED，中]`
- **streak 的 .noinit 假设**：掉电后魔数可能偶然匹配（概率 2^-32），
  或 SRAM 保持行为与 STM32G431 数据手册的保留区不同；按上电、引脚
  复位、软件复位、IWDG 复位四种组合验证。`[KNOWN/INFERRED]`
- **LSI 偏差**：5 s 是标称 LSI 32 kHz 的设计值，实际超时可能 ±5%
  或更大；心跳 1000 ms/宽限 2000 ms 的余量按标称值计算。`[KNOWN]`
- **CAN 初始化失败门禁**按代码路径检查；堆耗尽/任务创建失败的注入
  项见 `tests/README §10/§13`。

---

## 16. 规则遵守声明

- 本报告主体（Phase 14 评估）未修改任何固件代码或 `reference/`；
  Phase 15/16/17/18/19/20/21 的源码修复见
  §9/§10/§11/§12/§13/§14/§15。
- 所有数值均给出构建/测试口径。
- `[RULES I BROKE]`：无。未使用 `[GUESS]`；未把 `[FRAME]` 结论翻译成
  现实结论；未编造法规/引用。
