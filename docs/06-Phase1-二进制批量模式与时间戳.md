# 06 Phase 1：二进制批量模式与时间戳（设计与骨架）

> 状态：设计冻结草案 + 可 host 测试的编解码骨架；**尚未接入 USB 数据通路**。
> 相关代码：`firmware/Source/App/slcan_bin.c/.h`、`tests/host/slcan_bin_test.c`。
> 相关改动：`firmware/Source/Bsp/can.c` 的 TX 事件驱动化（见 §1.3）。
> 本文定量结论沿用 `docs/04-固件优化分析.md` 的口径与假设。

## 0. 结论先行

- ASCII SLCAN 在 CAN FD 64 字节帧下的**每帧线开销是 134 B**，7,310 帧/s 时需要约 **956 KiB/s**，已占 USB FS 理论上限 1.216 MB/s 的 **80.6%**；再叠加主机调度与协议开销，总线无法跑满。`[COMPUTED，HIGH]`
- 二进制批量格式把同样帧的**每帧线开销降到 70.4 B（TX，8 帧摊薄）或 74.4 B（RX，含 timestamp）**，7,310 帧/s 时分别约 **502 / 531 KiB/s**，占 USB FS 理论上限约 **42–45%**；即使按 0.8 MB/s 的经验吞吐，也只用 64–68%。`[COMPUTED，HIGH]`
- Phase 1 只交付**线格式、编解码 API、host ASan/UBSan 测试和设计**；USB 解析状态机、实际时间戳采集、Python 主机工具留到 Phase 2/3。默认仍是 ASCII SLCAN，二进制模式必须显式开启，回退路径清晰。`[KNOWN]`

## 1. 动机

### 1.1 ASCII SLCAN 的线开销

以标准 ID 为例，ASCII 帧的字节数：

| 帧类型 | ASCII 构成 | 字节/帧 |
|---|---|---:|
| 经典 CAN，8 B 数据 | `t` + 3 ID + 1 DLC + 16 hex + `\r` | **22** |
| CAN FD，64 B 数据（BRS） | `b` + 3 ID + 1 DLC + 128 hex + `\r` | **134** |

`[COMPUTED，HIGH]`；与 `docs/04` §1.2 的 134 B/帧一致。

每帧还要付出：十六进制转换（收发两端）、逐帧 `cdc_transmit()`、逐帧 USB 包化与队列操作。CAN FD 5 Mbit/s、64 B 帧的理论上限是 7,310 帧/s，此时 ASCII 流量约 956 KiB/s；USB FS 的实测经验吞吐是 0.8–1.0 MB/s（`docs/04` §1.1），余量已经很薄。`[COMPUTED/ESTIMATE，MED]`

### 1.2 二进制批量格式的收益

本设计的批量上限为 8 帧（`SLCAN_BIN_MAX_BATCH = 8`）。每条记录固定头 6 B（flags + dlc + id），RX 记录再加 4 B timestamp；批次头 3 B 按 8 帧摊薄为 0.375 B/帧。

| 帧类型 | ASCII | 二进制 TX（无 ts） | 二进制 RX（含 ts） | 相对 ASCII 节省 |
|---|---:|---:|---:|---:|
| 经典 8 B | 22 B | 14.375 B | 18.375 B | 34.7% / 16.5% |
| FD 64 B | 134 B | 70.375 B | 74.375 B | 47.5% / 44.5% |

`[COMPUTED，HIGH]`。计算式：TX = 3/8 + 6 + N；RX = 3/8 + 6 + 4 + N。经典 8 B 的 RX 收益较低是因为 timestamp 的 4 B 占比高；FD 64 B 是主要目标场景。

总线极限 7,310 帧/s 时：TX 约 514 kB/s（502 KiB/s），RX 约 544 kB/s（531 KiB/s）；经典 1 Mbit/s、9,009 帧/s 时 TX 约 130 kB/s（126 KiB/s）。`[COMPUTED，HIGH]`

### 1.3 与 TX 事件驱动化的衔接

二进制批量写入会让 TX 突发更集中。Phase 1 同时把 `cantxTask` 从“FIFO 满后 `osDelay(1)` 忙等”改为事件驱动：

- `can_tx()` 入队成功释放 `can_tx_event_Semaphore`；
- `cantxTask` 永久等待该信号量，每次唤醒只做一轮“取队列 → 填 TX FIFO”；
- FIFO 满时把消息 `xQueueSendToFront` 回队首并结束本轮，等 `HAL_FDCAN_TxBufferCompleteCallback` / `HAL_FDCAN_TxFifoEmptyCallback` 在 ISR 中释放信号量再继续；
- 每帧 CR 的时机仍由 TX 完成回调决定，ASCII 响应语义不变。

这避免了原实现中 `cantxTask`（优先级 33）在 FIFO 满时空转、饿死 USB 任务（优先级 32）的问题。`[KNOWN，HIGH]`（源码事实；G4 HAL 的 TX FIFO/Queue 固定为 3 个元素，见 `stm32g4xx_hal_fdcan.c` 的 `SRAMCAN_TFQ_NBR = 3`）。

## 2. 范围

**Phase 1 包含**

- 紧凑二进制线格式 v1 的定义；
- 纯逻辑、无硬件依赖的编解码实现（`slcan_bin.c/.h`）；
- host 侧 ASan/UBSan 回归测试（往返、边界、畸形输入、fuzz）；
- 二进制模式开启策略、时间戳来源与主机工具计划；
- TX 事件驱动化（独立于二进制通路）。

**Phase 1 不包含**

- USB CDC 接收状态机对二进制批次的累积与分发；
- RX 上报路径实际调用 `slcan_bin_encode_rx_record()`；
- 硬件时间戳计数器的使能、TX Event FIFO 的读取；
- `tools/` 下的 Python 参考实现；
- 实机吞吐与时间戳精度测试。

## 3. 线格式 v1

所有多字节整数为**小端序（LE）**。字节流不假设 USB 包边界；接收方必须按长度字段累积。

### 3.1 通用头

| 偏移 | 长度 | 字段 | 说明 |
|---:|---:|---|---|
| 0 | 1 | `magic` | 固定 `0x55` |
| 1 | 1 | `type` | `0x01` TX 批次、`0x02` RX 上报、`0x03` 统计查询、`0x83` 统计响应 |
| 2 | 1 | `count` | 仅 `0x01`/`0x02` 使用，取值 1..8 |

### 3.2 批量 TX 请求（`0x55 0x01 count`）

| 字段 | 长度 | 说明 |
|---|---:|---|
| `flags` | 1 | 见 §3.5 |
| `dlc` | 1 | FDCAN DLC 码 0..15；经典帧 0..8 |
| `id` | 4 | LE；标准帧 11 位，扩展帧 29 位 |
| `timestamp` | 4 | **可选**；仅当 `flags.TS = 1` 时存在 |
| `data` | N | N 由 `dlc` 映射；RTR 帧 N = 0 |

单条记录长度 = 6 + (TS ? 4 : 0) + N。

> 与最初草案的差异：timestamp 放在 `data` **之前**，使每条记录的头固定为 6 B 或 10 B，数据始终在尾部，便于流式解析；RX 记录采用同样的顺序，编解码器无需两套逻辑。

### 3.3 RX 上报（`0x55 0x02 count`）

| 字段 | 长度 | 说明 |
|---|---:|---|
| `flags` | 1 | 见 §3.5；`TS` 位在 RX 中必须为 0 |
| `dlc` | 1 | 同上 |
| `id` | 4 | LE |
| `timestamp` | 4 | **无条件存在**，由调用方提供（见 §6） |
| `data` | N | N 由 `dlc` 映射；RTR 帧 N = 0 |

单条记录长度 = 10 + N。Phase 1 编码器固定写 `count = 1`；解码器已支持 `count > 1`，为 Phase 2 的批量上报预留。

### 3.4 统计查询/响应

查询：`0x55 0x03`，共 2 字节，无负载。

响应：`0x55 0x83` + 6 个 u32 LE，共 26 字节：

| 偏移 | 字段 |
|---:|---|
| 2 | `tx_frames` |
| 6 | `rx_frames` |
| 10 | `rx_pool_drop` |
| 14 | `rx_enqueue_drop` |
| 18 | `rx_fifo_lost` |
| 22 | `bus_off_count` |

字段语义与 Phase 0 的计数器一致：

- `tx_frames`：`can_tx_frame_count` 的累计值（建议后续改为独立 32 位累计计数器，避免与“在途帧数”混用）；
- `rx_frames`：成功入队/上报的 RX 帧数（Phase 2 增加）；
- `rx_pool_drop` / `rx_enqueue_drop` / `rx_fifo_lost`：对应 `can_rx_pool_drop_count` / `can_rx_enqueue_drop_count` / `can_rx_fifo_lost_count`；
- `bus_off_count`：Bus-Off 次数（Phase 2 增加）。

### 3.5 flags 位定义

| 位 | 名称 | 含义 | 约束 |
|---:|---|---|---|
| 0 | `EXT` | 扩展 29 位 ID | 0 = 标准 11 位 |
| 1 | `FD` | CAN FD 帧 | — |
| 2 | `BRS` | 数据段波特率切换 | 必须同时置 `FD` |
| 3 | `RTR` | 远程帧 | 经典 CAN 专用；与 `FD` 互斥 |
| 4 | `ESI` | 错误状态指示 | FD 专用 |
| 5 | `TS` | 记录携带 timestamp | 仅 TX 记录有效；RX 中必须为 0 |
| 6..7 | 保留 | 必须为 0 | 置位即拒绝 |

> 关于草案中的 “RTR/error”：v1 拆成 bit3 `RTR` 与 bit4 `ESI`。FDCAN 不会把真正的 CAN 错误帧放进 RX FIFO，普通帧能携带的错误信息是 ESI（error state indicator）；错误帧上报如有需要，留到后续类型定义。

额外规则：

- 标准 ID 必须 ≤ `0x7FF`，扩展 ID 必须 ≤ `0x1FFFFFFF`；越界拒绝。
- 经典帧 `dlc` 必须 ≤ 8；FD 帧 `dlc` 0..15。
- RTR 帧不携带数据字节，但保留 `dlc`（表示请求长度）。
- 本阶段不定义错误帧；CAN FD 错误帧不通过普通 RX FIFO 出现，后续如需上报，另开 type。

### 3.6 DLC 映射

| DLC 码 | 0..8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 数据字节 | 0..8 | 12 | 16 | 20 | 24 | 32 | 48 | 64 |

### 3.7 上限与长度

- `SLCAN_BIN_MAX_DATA = 64`；
- `SLCAN_BIN_MAX_BATCH = 8`；
- 最坏线长：`3 + 8 * (6 + 4 + 64) = 595 B`（RX 或带 timestamp 的 TX），无 timestamp 的 TX 为 563 B；
- 解码器要求整批数据连续且长度**恰好等于**记录总长；多一字节返回 `TRAILING`，少一字节返回 `TRUNCATED`。

选择 8 帧而不是 255 帧的理由：G431 的 RAM 在 `docs/04` §1.6 估算中已占 90–99%，595 B 的累积缓冲比 2.4 KB 更现实；批次头摊薄到 0.375 B/帧后，继续增大批次的边际收益很小。`[ESTIMATE，MED]`

## 4. 编解码 API

`slcan_bin.h` 提供的接口：

| 函数 | 作用 | 返回值 |
|---|---|---|
| `slcan_bin_encode_tx_batch` | 编码完整 TX 批次 | 编码长度，或负错误码 |
| `slcan_bin_decode_tx_batch` | 解码 TX 批次 | 记录数，或负错误码 |
| `slcan_bin_encode_rx_record` | 编码单条 RX 上报（count=1） | 编码长度，或负错误码 |
| `slcan_bin_decode_rx_report` | 解码 RX 上报（支持 count>1） | 记录数，或负错误码 |
| `slcan_bin_encode_stats` | 编码统计响应 | 26，或负错误码 |
| `slcan_bin_decode_stats_response` | 解码统计响应 | `SLCAN_BIN_OK`，或负错误码 |
| `slcan_bin_decode_stats_request` | 校验统计查询 | `SLCAN_BIN_OK`，或负错误码 |
| `slcan_bin_payload_len` | 由 flags/dlc 计算数据字节数 | 0..64，或负错误码 |

错误码：

| 值 | 名称 | 含义 |
|---:|---|---|
| -1 | `ERR_ARG` | 空指针/非法参数 |
| -2 | `ERR_MAGIC` | magic 不是 0x55 |
| -3 | `ERR_TYPE` | type 不匹配 |
| -4 | `ERR_COUNT` | count 为 0 或 > 8 |
| -5 | `ERR_TRUNCATED` | 输入不足 |
| -6 | `ERR_FLAGS` | 保留位/非法 flags 组合 |
| -7 | `ERR_ID` | ID 越界 |
| -8 | `ERR_DLC` | DLC 越界 |
| -9 | `ERR_CAPACITY` | 输出缓冲/数组不足 |
| -10 | `ERR_TRAILING` | 记录结束后还有多余字节 |

`slcan_bin_frame_t` 内联 `data[64]`，在 ARM 上约 76 B；`frames[8]` 约 608 B。**不要把它放在 512 B 的 `usbrxTask` 栈上**；Phase 2 集成时应使用静态/堆缓冲，或把批次上限进一步降低。编解码器本身不分配内存。

编码器先完整校验并计算总长，再写入；容量不足时不会写出半截数据（host 测试用哨兵字节验证）。

## 5. 与 ASCII SLCAN 的兼容策略

### 5.1 默认关闭

- 上电、USB 重新枚举、`CDC_DeInit_FS()`、`C` 命令后，一律回到 ASCII SLCAN；
- ASCII 命令、响应、CR/ERR 语义保持不变；
- 现有 SLCAN 主机工具不受影响。

### 5.2 模式切换命令（Phase 2 实现）

建议新增非标准命令 `W`（当前固件未使用该字母）：

| 命令 | 响应 | 行为 |
|---|---|---|
| `W0\r` | `\r` / `\a` | 关闭二进制模式（默认） |
| `W1\r` | `\r` / `\a` | 开启二进制模式 |
| `W?\r` | `W0\r` / `W1\r` | 查询当前模式 |

约束与细节：

- 仅在 `OFF_BUS` 时允许 `W1`/`W0`，避免 RX 上报在 ASCII/二进制之间切换时丢失或错位；正在开总线时返回 `\a`。
- `W` 不与现有 `H`（增强模式）混用；两者互斥。若 `H1` 已开启，`W1` 返回 `\a`，要求先 `H0`。
- 二进制模式下，ASCII 命令不再解析；退出方式：
  1. 主机发送二进制控制记录 `0x55 0x7F`（EXIT），设备回 `\r` 并回到 ASCII；
  2. 关闭/重新打开串口（`CDC_DeInit_FS`）；
  3. USB 断开或设备复位。
- `0x55` 是 ASCII `'U'`（0x55 < 0x80），在 ASCII 模式下会作为未知命令被拒绝，不会误触发二进制解析。`[KNOWN]`
- 老主机工具发送 `W?` 只会收到 `\a`，可据此判断设备不支持该扩展并继续使用 ASCII。`[INFERRED，HIGH]`

### 5.3 错误与重同步（Phase 2）

二进制流一旦失步，不能靠“找下一个 0x55”可靠恢复，因为 0x55 可能出现在 ID/数据中。建议：

- 解码器严格校验 count ≤ 8 和精确长度；
- 设备在解析失败时发送错误记录（建议 type `0x84`，负载为 u8 错误码），并丢弃当前累积缓冲；
- 主机收到错误记录后可发送 `0x55 0x7F` 退出并重新 `W1`，或直接重开串口；
- 不在 v1 中加入 CRC；USB/CDC 链路层已有 CRC，先以“严格长度 + 错误记录 + 重开串口”作为恢复策略。`[FRAME/设计选择]`

## 6. 时间戳

### 6.1 协议字段

- v1 的 timestamp 是 **u32 LE、单位未在协议中强制**，由调用方/模式约定；
- Phase 1 的编解码器只负责搬运，不解释单位；
- 建议 v1 默认使用**软件毫秒**（`HAL_GetTick()`，u32，约 49.7 天回绕）；后续可选硬件 tick 模式。`[KNOWN/COMPUTED]`

### 6.2 RX 时间戳来源

- G4 HAL 的 `FDCAN_RxHeaderTypeDef.RxTimestamp` 是 **16 位**硬件计数器值，在帧起始采样。`[KNOWN，HIGH]`（`stm32g4xx_hal_fdcan.h` 字段注释：0..0xFFFF）
- 计数器可由 `HAL_FDCAN_ConfigTimestampCounter()` 设置 1..16 分频，`HAL_FDCAN_EnableTimestampCounter()` 使能；计数单位是 CAN 位时间（或外部时钟）。`[KNOWN，HIGH]`
- 16 位回绕时间：
  - 1 Mbit/s、分频 1：1 µs/tick，回绕 **65.536 ms**；
  - 125 kbit/s、分频 1：8 µs/tick，回绕 **524.288 ms**。`[COMPUTED，HIGH]`
- 要得到 u32：
  1. **软件毫秒**：在 RX ISR 中读取 `HAL_GetTick()`，简单、单位统一，但分辨率 1 ms，且不是“帧起始”的精确时刻；
  2. **硬件扩展**：使能 timestamp counter，捕获 `FDCAN_IT_TIMESTAMP_WRAPAROUND`，在软件中维护高 16 位，把 `RxTimestamp` 扩展为 u32 tick；精度高，但需要额外的中断与回绕处理。`[INFERRED，HIGH]`
- Phase 1 不使能硬件计数器；RX 编码调用方传入 timestamp。

### 6.3 TX 时间戳来源

- **软件毫秒**：在 `can_tx()` 入队时记录 `HAL_GetTick()`，实现最简单；它表示“入队时刻”，不是“上总线时刻”。
- **TX Event FIFO**：让 FDCAN 在发送完成后写入事件元素，可拿到硬件 `TxTimestamp`（16 位）。需要：
  - `FDCAN_TxHeaderTypeDef.TxEventFifoControl = FDCAN_STORE_TX_EVENTS`；
  - 使能 `FDCAN_IT_TX_EVT_FIFO_NEW_DATA`；
  - 在 `HAL_FDCAN_TxEventFifoCallback()` 中调用 `HAL_FDCAN_GetTxEvent()` 读取；
  - 用 `MessageMarker`（0..255）关联帧。`[KNOWN，HIGH]`
- 限制：本项目 HAL 的 TX Event FIFO 固定只有 **3 个元素**（`SRAMCAN_TEF_NBR = 3`）；ISR 必须及时清空，否则会丢事件。`[KNOWN，HIGH]`
- 建议路线：v1 默认软件毫秒；需要精确 on-wire 时间时再启用 TX Event FIFO + 硬件 RX timestamp，并在协议层增加“时间戳模式”协商，避免同一流中混用单位。

### 6.4 回绕与主机侧处理

- u32 毫秒约 49.7 天回绕；主机按有符号差值扩展（`(int32_t)(a - b)`）即可。
- 硬件 16 位计数器回绕更快：主机不能只靠 16 位值排序，必须由设备扩展为 u32，或在协议中同时携带回绕计数。
- 同一连接内不得混用不同时间戳源；模式切换后应重置时间基准或显式通知主机。`[设计选择]`

## 7. 主机工具计划（Phase 2，`tools/`）

- `tools/slcan_bin.py`：纯 Python 参考实现，独立于 C 代码，按本文档实现 `struct.pack/unpack`；
- 功能：
  - `encode-tx`：JSON/hex 输入 → 二进制批次；
  - `decode-rx`：从串口/文件读取字节流 → 逐条打印帧与 timestamp；
  - `stats`：发送 `0x55 0x03` 并解析 `0x83` 响应；
  - `selftest`：内置已知向量，与 C host 测试的输出交叉比对；
- 读取端必须使用**累积缓冲**，不能假设一次 `read()` 等于一条记录或一个 USB 包；
- 建议把 C host 测试中的固定向量导出为 `tests/host/vectors/*.hex`，Python 与 C 共用，防止两端格式漂移；
- Phase 1 不创建 `tools/` 目录，避免交付空壳。

## 8. 风险与回退

| 风险 | 影响 | 缓解 | 回退 |
|---|---|---|---|
| 二进制流失步 | 后续记录全部错位 | count ≤ 8、精确长度校验、错误记录、退出重连 | 回到 ASCII；USB 重枚举 |
| 无 CRC | 极低概率的静默损坏 | 依赖 USB CRC；Phase 2 评估可选 CRC16/每批校验 | 保持 ASCII |
| USB 包边界假设 | 跨包记录被截断 | 明确“字节流、无包边界”；累积缓冲 | — |
| RAM 不足 | 无法容纳 595 B 累积缓冲 + 608 B 输出数组 | 复用 `usb_rx_msg_MemPool` 或静态缓冲；必要时把 MAX_BATCH 降到 4 | 只用 ASCII |
| 任务栈溢出 | 解码数组放上 512 B 栈 | 文档与代码注释明确禁止；集成时用静态/堆缓冲 | — |
| 时间戳回绕 | 主机排序/差值错误 | u32 毫秒 + 有符号差值；硬件 16 位必须扩展 | 不启用 timestamp |
| TX Event FIFO 溢出 | 丢 TX 时间戳 | 仅 3 个元素，ISR 内及时 `HAL_FDCAN_GetTxEvent()`；必要时关闭事件 | 软件毫秒 |
| 模式切换竞态 | RX 帧丢失/错位 | 仅 OFF_BUS 允许切换；`C`/重枚举恢复 ASCII | ASCII 默认 |
| 吞吐仍受 USB FS 限制 | 无法超过约 7.3k 帧/s（64 B） | 二进制降低线开销；不承诺超过 USB FS 物理上限 | — |
| 主机工具不支持 `W` | 无法开启二进制 | `W?` 探测 + `\a` 回退；文档说明 | ASCII |

## 9. Phase 1 验证

已执行（host，非实机）：

```sh
clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -I firmware/Source/App \
  -o /tmp/slcan_bin_test \
  tests/host/slcan_bin_test.c firmware/Source/App/slcan_bin.c
/tmp/slcan_bin_test
```

结果：`PASS`（ASan/UBSan 无报错）。覆盖往返、容量边界、畸形输入、RX 上报、统计查询/响应、解码 fuzz 100,000 次、往返 fuzz 100,000 次。

未验证：

- 二进制批次在真实 USB 流中的累积/重同步；
- `RxTimestamp` / TX Event FIFO 的硬件读数与回绕扩展；
- 595 B 批次在 G431 上的实际 RAM/吞吐；
- 主机 Python 工具（Phase 2）。

这些必须在 Phase 2 上实物前补齐，不能把 host 测试通过等同于固件集成正确。`[KNOWN]`
