# 07 cangaroo FD 兼容性核查与错误帧上报

> 状态：Phase 4 完成只读源码核查；Phase 5 重新逐项核对 `readMessage()` /
> `sendMessage()` / `open()` / `close()` 与固件解析路径，**未发现需要修改固件的
> 协议不一致**。Phase 5 的 A 部分**没有 `.c` 改动**。仍需实机连接验证。
>
> 核查对象：`https://codeload.github.com/WeActStudio/cangaroo/tar.gz/refs/heads/master`
> 下载日期：2026-11-06；版本：`0.2.4.3`（`src/src.pro:17`）；
> tarball SHA-256：`935e702bc5156e595b86f9af9d906fb3753c680853ec1599da374da6cf4121b3`。
> 许可证：GPL-2.0（`LICENSE`）。本次只读取协议行为，未复制其代码。
> 本地解包路径：`/tmp/cangaroo/src/cangaroo-master`（不进入仓库）。
>
> **Phase 10 前提**：Phase 10 起默认构建是 **product**
> （`make -C firmware`，Juxi 字符串 + 占位 `0x1209:0x0001` + 无 `B2`
> 前缀），原版 cangaroo **不会**识别它。本文的设备识别结论只适用于
> **compat 构建**（`make -C firmware compat`，`0x0483:0x5740` + `B2`
> 前缀）。需要 cangaroo 时请显式构建 compat，或修改 cangaroo 探测并
> 回归。详见 `docs/10 §4.3`。

## 0. 结论先行

- cangaroo 的 SLCAN 驱动对 WeAct USB2CANFD V1/V2 有专门识别分支，compat
  构建的 USB VID/PID 与序列号前缀**已经匹配**，协议层不需要改固件。
  `[KNOWN，HIGH]` Phase 30 起 compat 也是双 CDC 复合设备，两个串口共享
  VID/PID/序列号；cangaroo 能否选到 SLCAN 口必须实机确认，见 §7.1。
- **设备→主机**：`t/T/r/R/d/D/b/B` 帧头、3/8 位十六进制 ID、1 位十六进制
  DLC、经典帧 0..8 字节、FD 帧 DLC 9..15 → 12/16/20/24/32/48/64 字节、
  BRS/RTR 语义与 `\r` 行尾，与本固件 `slcan_parse_frame()` 逐项一致。
  `[KNOWN，HIGH]`
- **主机→设备**：除 TX 帧外，cangaroo 实际只发送配置命令 `C`、`V`、`S`
  （短索引或 6 位十六进制自定义）、`Y`（短索引或 6 位十六进制自定义）、
  `M0/M1`、`H0/H1`、`f`/`F`、`O`；TX 帧为 `t/T/r/R/d/D/b/B`（增强模式
  为 `0x80+cmd`）。本固件全部支持，长度、字段顺序和返回码一致。
  `[KNOWN，HIGH]`
- cangaroo **没有终端电阻命令**，也没有 `A`/`E`/`X` 的发送路径；本固件无需
  为此增加任何命令。`[KNOWN，HIGH]`
- cangaroo 不解析 CAN 错误帧（`parseMessage()`/`eh_parseMessage()` 都先
  `setErrorFrame(0)`），只通过 ASCII 的 `\r`/`\a` 推断 TX 成功/失败。
  Phase 4 的 `0x07` 错误事件只服务二进制批量模式，对 cangaroo 无影响。
  `[KNOWN，HIGH]`
- `V\r` 的响应是 `"WeAct Studio V1.0.0.0\r"`（只有 CR，没有 LF）。Qt 在
  顺序设备上的 `readLine()` 会在无更多数据时返回已读内容，因此缺少 LF 不是
  协议错误；仍列为实机验证项。`[COMPUTED，MED]`
- Phase 5 结论：**A 部分未修改固件**；只在工具侧新增回放/实时/JSON 输出。
  所有协议差异要么不存在，要么属于 cangaroo 主机侧的已知限制（见 §6.2），
  不需要也不应该通过改变固件线格式来迁就。`[KNOWN，HIGH]`

## 1. 核查范围与方法

只读分析以下文件（行号对应当前 master tarball）：

| 文件 | 作用 |
|---|---|
| `src/driver/SLCANDriver/SLCANDriver.cpp` | 设备发现、VID/PID/序列号识别 |
| `src/driver/SLCANDriver/SLCANInterface.cpp` | 打开序列、S/Y/M/H/f/F/O/C、ASCII/增强收发 |
| `src/driver/SLCANDriver/SLCANInterface.h` | 命令常量、增强帧 packed 结构 |
| `src/core/MeasurementInterface.cpp` | 增强模式默认值、自定义波特率字段 |
| `src/driver/GenericCanSetupPage.cpp` | 自定义波特率 6 位十六进制输入 |

方法：逐行阅读上述文件，与 `firmware/Source/App/slcan.c/.h`、
`firmware/Source/USB_Device/App/usbd_cdc_if.c`、`firmware/Source/Bsp/can.c`、
`firmware/Source/USB_Device/App/usbd_desc.c` 的协议行为对照。没有运行
cangaroo，也没有把其代码复制进本仓库。Phase 5 额外做了一次“按 cangaroo
解析器的长度检查反推固件输出”的逐帧核对（见 §5.1）。

## 2. 设备识别

`SLCANDriver::update()`（`SLCANDriver.cpp:46-104`）：

| 设备 | 条件 | 本固件 |
|---|---|---|
| CANable 1.0 | VID `0xAD50` / PID `0x60C4` | 不匹配 |
| CANable 2.0 | VID `0x16D0` / PID `0x117E` | 不匹配 |
| WeAct USB2CANFD V1 | VID `1155`（0x0483）/ PID `22336`（0x5740），序列号以 `AA` 开头 | 序列号以 `B2` 开头，按 V2 处理 |
| WeAct USB2CANFD V2 | 同上，序列号以 `B2` 开头 | **匹配** |

本固件 `usbd_desc.c`（compat 构建）：

- `USB_VID/USB_PID` 由 `App/juxi_brand.h` 选择，compat 为 1155/22336；
- `Get_SerialNum()` 在 compat 下前置 `B2`，满足 `startsWith("B2")`。
  `[KNOWN，HIGH]`

上表的“本固件”指 compat 构建。product 构建的 VID/PID、厂商/产品字符串
和序列号都不同，不匹配以上任何 WeAct 分支；原版 cangaroo 不会把它识别为
SLCAN 设备。`[KNOWN]`

cangaroo 把该设备标记为 `SLCANInterface::WeActStudio` + `USB2CANFDV2`，
`supports_canfd = true`（`SLCANDriver.cpp:73-95`）。`[KNOWN]`

## 3. 打开序列与命令

`SLCANInterface::open()`（`SLCANInterface.cpp:305-814`）按以下顺序写命令，
大多数只等待 `waitForBytesWritten()`，不等待特定响应：

| 顺序 | cangaroo 发送 | 本固件行为 | 兼容性 |
|---:|---|---|---|
| 1 | `C\r` | `C` 要求 `len == 1`；OFF_BUS 时幂等，回 `\r` | 兼容 |
| 2 | `V\r`，50 ms 内 `readLine()` | compat 构建回 `"WeAct Studio V1.0.0.0\r"`；默认 product 构建回 `"Juxi USB2CANFD V1.0.0\r"` | compat 兼容；product 只在 VID/PID 识别被修改后才适用（见 §5.5、§7） |
| 3 | `S...\r`（短索引或 6 位十六进制自定义） | `S` 索引 0..13；7 字符形式走 `can_set_bitrate3()` | 兼容 |
| 4 | `Y...\r`（短索引或 6 位十六进制自定义） | `Y` 索引 1..5；7 字符形式走 `can_set_data_bitrate3()` | 兼容 |
| 5 | `M1\r` / `M0\r` | 仅 OFF_BUS 接受；映射 `FDCAN_MODE_BUS_MONITORING` / `NORMAL` | 兼容 |
| 6 | `H1\r` / `H0\r` | `H1` 打开增强模式，`H0` 关闭 | 兼容 |
| 7 | `f<3 hex id><3 hex mask>\r` | `f` 要求 7 字符；仅 OFF_BUS | 兼容 |
| 8 | `F<8 hex id><8 hex mask>\r` | `F` 要求 17 字符；仅 OFF_BUS | 兼容 |
| 9 | `O\r` | `O` 要求 `len == 1`；打开通道 | 兼容 |

无过滤器时 cangaroo 发送 `f000000\r` 与 `F0000000000000000\r`
（`SLCANInterface.cpp:768-776`）；两者长度分别 7/17，正好命中本固件解析器。
`[KNOWN，HIGH]`

**终端电阻**：在 cangaroo 源码树中搜索 `resistor`/`terminal`/`termination`
无任何协议命令；`SLCANInterface.cpp` 的全部 `_serport->write()` 调用点也不
包含终端电阻命令。`[KNOWN，HIGH]` 因此没有需要匹配或修改的固件接口。

**cangaroo 不发送的命令**：`A`（自动重传）、`E`（错误寄存器）、`X`（升级）、
小写 `s`。本固件仍保留 `A`/`E`/`X` 分支；小写 `s` 未实现（会落到 invalid，
返回 `\a`），但 cangaroo 只发送大写 `S`，因此与 cangaroo 兼容性无关。
`[KNOWN，HIGH]`

## 4. 波特率/采样点字符串

cangaroo 的 WeAct 分支（`SLCANInterface.cpp:144-150`）支持：

- 标称：5k、10k、20k、33.333k、50k、62.5k、75k、83.333k、100k、125k、
  250k、500k、800k、1M；
- 数据：1M、2M、3M、4M、5M；
- 采样点：标称 875/500/625/750，数据 750/875/625/500。

### 4.1 默认 875 采样点（短命令）

cangaroo 使用 `S0..S8`、`S9/SA/SB/SC/SD` 与 `Y1..Y5`
（`SLCANInterface.cpp:374-479`、`618-637`）。本固件 `enum can_bitrate`
的顺序与这些索引**完全一致**：

| 命令 | 速率 | 本固件枚举 |
|---|---|---|
| `S0` | 10k | `CAN_BITRATE_10K = 0` |
| `S1` | 20k | `CAN_BITRATE_20K = 1` |
| `S2` | 50k | `CAN_BITRATE_50K = 2` |
| `S3` | 100k | `CAN_BITRATE_100K = 3` |
| `S4` | 125k | `CAN_BITRATE_125K = 4` |
| `S5` | 250k | `CAN_BITRATE_250K = 5` |
| `S6` | 500k | `CAN_BITRATE_500K = 6` |
| `S7` | 800k | `CAN_BITRATE_800K = 7` |
| `S8` | 1M | `CAN_BITRATE_1000K = 8` |
| `S9` | 83.333k | `CAN_BITRATE_83_3K = 9` |
| `SA` | 75k | `CAN_BITRATE_75K = 10` |
| `SB` | 62.5k | `CAN_BITRATE_62_5K = 11` |
| `SC` | 33.333k | `CAN_BITRATE_33_3K = 12` |
| `SD` | 5k | `CAN_BITRATE_5K = 13` |

`Y1..Y5` 对应 1M..5M，与本固件 `enum can_data_bitrate` 一致。
`[KNOWN，HIGH]`

### 4.2 非 875 采样点（6 位十六进制）

cangaroo 发送 `S<div><seg1><seg2>`（每段 2 位十六进制，共 6 位，命令总长
7 字符），本固件 `S` 的 7 字符分支解析为 `can_set_bitrate3(div, seg1, seg2)`；
`Y` 同理。参数含义是 **预分频/时间段 1/时间段 2**，不是原始寄存器值。
抽查 cangaroo 表中的极值：

| cangaroo 命令 | div | seg1 | seg2 | 本固件校验 |
|---|---:|---:|---:|---|
| `S323B3C`（10k @50%） | 50 | 59 | 60 | div 无上限、seg2<=128 → 接受 |
| `S0A4A2D`（50k @62.5%） | 10 | 74 | 45 | 接受 |
| `S32B33C`（5k @75%） | 50 | 179 | 60 | seg1/seg2 均 <= 255/128 → 接受 |
| `S327778`（5k @50%） | 50 | 119 | 120 | seg2<=128 → 接受 |
| `Y021904`（1M @875） | 2 | 25 | 4 | data 分支 div<=32、seg2<=16 → 接受 |
| `Y01120B`（2M @63.3%） | 1 | 18 | 11 | 接受 |
| `Y010902`（5M @875） | 1 | 9 | 2 | 接受 |

注意：`can_set_bitrate3()` 对**标称**波特率不限制 `div` 上限（`prescaler` 为
`uint16_t`），FDCAN NBTP 的 9 位预分频足够容纳 cangaroo 的 50；`seg1/seg2`
也都在 FDCAN 寄存器范围内（NTSEG1 8 位、NTSEG2 7 位）。
`[COMPUTED，MED：未实机读回]`

对 cangaroo 源码中全部 60 条 `S`/`Y` 自定义字符串做了脚本核对：按
`div/seg1/seg2` 解码后逐条套用 `can_set_bitrate3()` /
`can_set_data_bitrate3()` 的边界条件（`div!=0`、标称 `seg1>=2`、`seg2<=128`；
数据 `div<=32`、`seg1<=32`、`seg2<=16`），**全部通过**；计算出的速率与
cangaroo 表一致（误差来自十六进制分段取整）。`[COMPUTED，HIGH]`

## 5. 设备→主机帧与响应

### 5.1 ASCII 帧格式逐字段对照

cangaroo `parseMessage()`（`SLCANInterface.cpp:1295-1463`）与
`sendMessage()`（`904-1041`）使用同一套格式；本固件
`slcan_parse_frame()`（`slcan.c:35-140`）的输出如下：

| 帧类型 | 帧头（标准/扩展） | ID 字段 | DLC 字段 | 数据字节数 | FD/BRS 标志 | RTR | 行尾 |
|---|---|---|---|---|---|---|---|
| 经典数据帧 | `t` / `T` | 3 / 8 位十六进制 | 1 位十六进制（0..8） | 0..8 | 无 | 否 | `\r` |
| 经典远程帧 | `r` / `R` | 3 / 8 位 | 1 位（0..8） | 0 | 无 | 是 | `\r` |
| FD 无 BRS | `d` / `D` | 3 / 8 位 | 1 位（0..F） | DLC 码映射（见下） | FD=1，BRS=0 | 否 | `\r` |
| FD + BRS | `b` / `B` | 3 / 8 位 | 1 位（0..F） | DLC 码映射 | FD=1，BRS=1 | 否 | `\r` |

FD 的 DLC 码 → 数据字节数，两侧完全一致
（固件 `slcan.c:874-913`，cangaroo `SLCANInterface.cpp:1261-1293`）：

| DLC 码 | 0..8 | 9 | A | B | C | D | E | F |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 数据字节 | 0..8 | 12 | 16 | 20 | 24 | 32 | 48 | 64 |

逐帧核对要点：

1. 本固件对标准帧写 3 个 ID nibble（`buf[1..3]`），扩展帧写 8 个
   （`buf[1..8]`），DLC 紧随其后；cangaroo 用 `SLCAN_STD_ID_LEN=3` /
   `SLCAN_EXT_ID_LEN=8` 读取。一致。`[KNOWN，HIGH]`
2. 远程帧不写数据字节；cangaroo 的长度检查对 RTR 只要求
   `1 + id_len + 1`。一致。`[KNOWN，HIGH]`
3. FD 帧的 DLC 字段就是 0..F 的 DLC 码，不是字节数；数据字节数由码表
   映射。两侧映射表相同。`[KNOWN，HIGH]`
4. 行尾只有 `\r`；cangaroo 的 `PARSE_SLCAN` 以 `\r` 结束一行，不把 CR
   计入长度检查。一致。`[KNOWN，HIGH]`
5. 本固件 ASCII 路径不输出时间戳、ESI、错误帧或额外字段；cangaroo 也不
   期望这些字段。一致。`[KNOWN，HIGH]`

用 cangaroo `parseMessage()` 的独立镜像（长度/ID/DLC/数据字段检查）对固件
输出格式做了交叉核对：覆盖 `t/T/r/R/d/D/b/B`、标准/扩展 ID、经典 DLC 0..8
与 FD DLC 0..15，共 64 个合成帧，全部通过。`[COMPUTED，HIGH]` 该脚本只用于
本次核查，未进入仓库。

### 5.2 增强模式（`H1`）

cangaroo 的 packed 结构（`SLCANInterface.h:176-210`）与本固件
`slcan.h:32-57` 完全一致：

- `header = 0x80 + 't'/'T'/'r'/'R'/'d'/'D'/'b'/'B'`，扩展帧再减 32；
- 标准帧 `uint16_t id + uint8_t dlc + data[]`；
- 扩展帧 `uint32_t id + uint8_t dlc + data[]`；
- `length` 字段 = ID 字节数 + 1 + 数据字节数（不含 header/length 自身）；
- 线上总长 = `length + 2`。

本固件 `slcan_eh_parse_frame()` 返回 `msg_len + 2`，`slcan_eh_parse_str()` 按
`raw_length = length_byte + 2` 累积；cangaroo `eh_sendMessage()` 发送
`slmsg->length + 2` 字节，`eh_parseMessage()` 按同一语义解析。`[KNOWN，HIGH]`

增强模式默认关闭（`MeasurementInterface.cpp:46`、`:291-298`）。关闭时走 ASCII；
打开时走上述二进制增强帧。两种路径本固件都支持。`[KNOWN，HIGH]`

### 5.3 响应期望与 TX ACK

cangaroo `readMessage()`（`SLCANInterface.cpp:1043-1259`）：

- 每发送一帧，期望 200 ms 内收到 `\r`（`SLCAN_RET_OK`）表示 TX 完成；
- 收到 `\a`（`SLCAN_RET_ERR`）表示失败；
- 收到 ASCII 帧行则以 `\r` 结束并调用 `parseMessage()`；
- 增强模式以 `0x80+cmd` 开头、第二字节为长度。

本固件行为：

- ASCII TX 完成中断按 **每个 TX 缓冲区位** 计一个 `\r`。Phase 14 起
  TXC ISR 只累加 `can_tx_ack_pending`，由 `canrxTask` 在任务上下文按
  ≤64 B 块发送；`cdc_transmit()` 失败时把剩余数量加回计数重试。每帧
  一个 CR 的计数语义不变；正常负载下 ACK 仍在 cangaroo 的 200 ms 窗口
  内，USB 持续拥塞时会被延迟/重试，可能超过 200 ms，但不会静默丢失
  （`can.c`）。失败路径回 `\a`。`[KNOWN，HIGH]`
- 增强模式不是二进制批量模式：`H1` 只改编码格式，`can_bulk_mode` 仍为 0，
  所以增强帧 TX 完成同样回 `\r`（Phase 14 的同一 ACK 路径）。cangaroo
  在增强模式下仍用同一套 `_send_wait_respond` 计数，因此这一点是兼容的。
  `[KNOWN，HIGH]`
- 协议错误/取消不再按 `can_tx_frame_count > 0` 门槛记账（Phase 24–27）：
  per-slot pending 台账（`can_tx_account.c`）只统计仍 pending 的槽位；
  TXC/TCF/Error/FIFO-empty ISR 通过台账直接记账，DAR=1（默认 `A0`）下
  每个被取消的请求回一个 `\a`；`canrxTask` 每 50 ms 轮询 TXBCF/TXBTO
  兜底 TCF 不触发；`can_disable` 用 TXBCR 取消并记账后再 Stop/DeInit。
  纯接收期间的总线错误仍不会误报成 TX 失败（只有提交过的请求才会
  出现在台账/TXBCF 中）。`[KNOWN]`

### 5.4 cangaroo 不解析错误帧

`parseMessage()` 与 `eh_parseMessage()` 都先执行 `msg.setErrorFrame(0)`
（`SLCANInterface.cpp:1301-1309`、`1604-1613`），没有错误帧/总线统计的串口
协议。cangaroo 的 `CanStatusWindow` 只使用本地计数（`rx_count/tx_count/
tx_errors/...`），不查询设备。`[KNOWN，HIGH]`

因此：

- Phase 4 的 `0x07/0x88` 只对二进制批量模式的主机（`tools/juxi_canfd.py`）有意义；
- cangaroo 在 ASCII/增强模式下仍只看到 `\r`/`\a`，本固件保持该行为；
- 不需要为 cangaroo 增加任何错误帧 ASCII 命令。`[KNOWN]`

### 5.5 关键命令逐项核对

| 命令 | cangaroo 实际发送 | 本固件解析/行为 | 返回 | 结论 |
|---|---|---|---|---|
| `C` | `C\r` | `len==1`，`can_disable()`；可在 OFF_BUS 重复 | `\r` | 兼容 |
| `V` | `V\r` | `len==1`，`cdc_transmit(fw_id)` | compat `"WeAct Studio V1.0.0.0\r"` / product `"Juxi USB2CANFD V1.0.0\r"` | 兼容（CR-only，见 §7）；product 文本不同，但原版 cangaroo 不用它做设备识别 |
| `S` 短 | `S0`..`S8`、`S9`..`SD` | `len==2`，索引 0..13 | `\r` / `\a` | 兼容 |
| `S` 自定义 | `S` + 6 hex，例如 `S01591E\r` | `len==7`，`div/seg1/seg2` → `can_set_bitrate3()` | `\r` / `\a` | 兼容 |
| `Y` 短 | `Y1`..`Y5` | `len==2`，索引 1..5 | `\r` / `\a` | 兼容 |
| `Y` 自定义 | `Y` + 6 hex，例如 `Y011904\r` | `len==7`，`div/seg1/seg2` → `can_set_data_bitrate3()` | `\r` / `\a` | 兼容 |
| `M` | `M0\r` / `M1\r` | `len==2`，仅 OFF_BUS；正常/监听模式 | `\r` / `\a` | 兼容 |
| `H` | `H0\r` / `H1\r` | `len==2`；ASCII/增强切换 | `\r` / `\a` | 兼容 |
| `f` | `f` + 3 hex ID + 3 hex mask + `\r` | `len==7`，仅 OFF_BUS；ID 前、mask 后 | `\r` / `\a` | 兼容 |
| `F` | `F` + 8 hex ID + 8 hex mask + `\r` | `len==17`，仅 OFF_BUS；ID 前、mask 后 | `\r` / `\a` | 兼容 |
| `O` | `O\r` | `len==1`，`can_enable()` | `\r` | 兼容 |
| 终端电阻 | 不发送 | 固件无此命令 | — | 无差异 |
| `A`/`E`/`X` | 不发送 | 固件保留分支 | — | 无影响 |
| 小写 `s` | 不发送 | 未实现，落到 invalid | `\a` | 无影响 |

具体说明：

- **`V` 的结尾符**：cangaroo 使用 `QSerialPort::readLine()`，它在顺序设备
  上读到“当前没有更多数据”时返回已读字节，不要求 `\n`；随后 `.trimmed()`
  去掉 `\r`。因此 `"WeAct Studio V1.0.0.0\r"`（22 字节含 CR，单次 CDC 包）应当
  能被读到。`[COMPUTED，MED]` 不改固件：SLCAN 的响应惯例就是 CR-only，
  加 `\n` 反而可能给按 CR 分行的主机留下空行。
- **`Y`/`M` 的参数格式**：`Y` 的短形式是**十进制索引字符** `1..5`，不是
  “Y1 表示 1M”之外的编码；自定义形式是 `Y` + `div/seg1/seg2` 各 2 位
  十六进制。`M` 只有 `M0/M1` 两种单字符参数。固件解析与之一致。
- **`f`/`F` 的参数顺序**：cangaroo 先写 ID 再写 MASK（`SLCANInterface.cpp:
  750-762`）；固件 `f` 读 `buf[1..3]` 为 ID、`buf[4..6]` 为 mask，
  `F` 读 `buf[1..8]`/`buf[9..16]`。一致。mask=0 时 STM32 经典过滤器
  的“0 位不关心”语义使 `f000000`/`F000...0` 等价于全通过。
  `[KNOWN，HIGH]`
- **FD 的 DLC→字节数**：cangaroo `sendMessage()` 对 12/16/20/24/32/48/64
  字节分别写 DLC 9..F；固件按同一码表计算期望数据长度。一致。
  `[KNOWN，HIGH]`
- **增强模式切换**：cangaroo 在 `O` 之前发 `H1/H0`；固件接受任意时刻的
  `H`，因此顺序兼容。`[KNOWN，HIGH]`

## 6. 差异表与结论

| 项目 | cangaroo 期望 | 本固件现状 | 结论 |
|---|---|---|---|
| VID/PID | 0x0483/0x5740 | compat 构建相同；默认 product 为 0x1209/0x0001 | 仅 compat 兼容 |
| 序列号 | `B2...` | compat 构建 `B2...`；默认 product 为纯 UID96（`usbd_desc.c`） | 仅 compat 兼容 |
| `V` 响应 | `readLine()` 读到一行 | 以 `\r` 结尾、无 `\n` 的字符串 | 兼容（分析；待实机） |
| `C`/`O` | 无特定响应 | 回 `\r` | 兼容（多余 CR 在 PARSE_IDLE 被忽略） |
| `S`/`Y` 短命令 | 0..8 / 1..5 | 索引一致 | 兼容 |
| `S`/`Y` 自定义 | 6 位十六进制 | 7 字符分支解析 div/seg1/seg2 | 兼容 |
| `M0/M1` | OFF_BUS 下设置 | 仅 OFF_BUS 接受 | 兼容 |
| `H0/H1` | 切换增强模式 | 支持 | 兼容 |
| `f/F` | 3+3 / 8+8 十六进制，ID 前 mask 后 | 长度/字段一致，仅 OFF_BUS | 兼容 |
| ASCII 帧头 | `t/T/r/R/d/D/b/B` | 相同 | 兼容 |
| ASCII ID/DLC/数据 | 3/8 位 ID、DLC 码、0..64 字节 | 相同 | 兼容 |
| FD DLC 9..F | 12/16/20/24/32/48/64 字节 | 相同 | 兼容 |
| 增强帧头/长度 | `0x80+cmd`，`length+2` | 相同 | 兼容 |
| TX ACK | 200 ms 内 `\r` | TX 完成按缓冲区回 `\r`（含增强模式） | 兼容 |
| 错误 | `\a` | 原有 BEL 路径保留 | 兼容 |
| 终端电阻 | 无命令 | 无对应 ASCII 命令需求 | 无差异 |
| 错误帧/统计 | 不支持 | `0x07/0x88` 仅二进制模式 | 互不影响 |
| 二进制批量模式 | 不支持 | 需显式进入 | cangaroo 不会进入；设备被其它工具留在批量模式时需先恢复 |

**结论**：Phase 5 未发现需要在本固件做兼容性修正的协议差异。

### 6.1 Phase 5 修正记录

- **固件**：无修改（A 部分只读核查）。
- **host 测试**：现有 `slcan_bin_test` / `slcan_bulk_test` /
  `slcan_overflow_test` 保持 PASS；Phase 5 的 A 部分没有新增 C 测试，
  因为没有被修改的 C 逻辑需要覆盖。
- **工具**：`tools/juxi_canfd.py` 新增 `--replay`/`--replay-rate`/`--loop`/
  `--no-timing`、`--live`/`--live-interval`、`--json-out`，并扩展
  `--self-test`；详见 `docs/06` §9。

### 6.2 保留的已知限制（不是固件缺陷）

1. **cangaroo 的非规范 FD 长度**：`sendMessage()` 对 9/10/11/13..15/
   17..31/33..47/49..63 字节不会映射成合法的 DLC 码，而是直接把字节数
   当 DLC 写入，同时发送“字节数”个数据字节。我们的固件（以及上游 WeAct
   固件、cangaroo 自己的 `parseMessage()`）都按 SLCAN 码表把 DLC 9 解释为
   12 字节，因此会以 `\a` 拒绝这类帧。CAN FD 线上不允许这些长度，属于
   主机侧生成无效 SLCAN 的问题。`[KNOWN，HIGH]` **不修改固件**。
2. **错误帧不显示**：cangaroo 没有 ASCII 错误帧语法；Phase 4 的错误事件
   只对二进制批量模式主机可见。`[KNOWN，HIGH]`
3. **批量模式残留**：如果设备被 `juxi_canfd.py --keep` 留在 0x55 批量
   模式，cangaroo 的 `C`/`V`/`S`/... 会被批量状态机当作垃圾消费，无法
   自动恢复。需要 `juxi_canfd.py --exit` 或重新插拔。`[KNOWN，HIGH]`
4. **200 ms ACK 窗口 vs 总线仲裁**：cangaroo 只在 200 ms 内收到 `\r` 才计
   TX 成功；总线上持续高优先级帧或仲裁失败时，本固件的 TX 完成 ACK 可能
   晚于 200 ms，cangaroo 会把它计为 `tx_errors`。这不是协议错误，但实机
   测试时应记录。`[INFERRED，MED]`
5. **`E` 响应**：Phase 18 及更早的固件发送
   `"CANable Error Register: %X"`（无 CR，沿用上游）；**Phase 19 起补
   `\r`**。cangaroo 不发送 `E`，不影响本兼容性。`[KNOWN，HIGH]`

## 7. 需要实机验证的项目

1. 用显式 compat 构建（`make -C firmware compat`）时，cangaroo 能枚举并
   显示 “WeAct Studio USB2CANFD V2”，打开串口不报错。
   Phase 30 起 compat 也是双 CDC 复合设备，两个串口共享 VID/PID/序列号；
   必须实测确认 cangaroo 选中的是 SLCAN 口（接口 0/`&MI_00`）。若它选到
   UART 透传口，会表现为能打开但无响应。`[待实机]`
2. `V\r` 的 `readLine()` 在 50 ms 内返回版本字符串（无 `\n`）；版本框
   显示非空。
3. 默认 500k/2M、875 采样点下能正常收发经典帧与 FD+BRS 64 B 帧。
4. `H1` 增强模式下 TX/RX 长度字段与 64 B 数据一致，且 TX 计数按帧增加
   （验证增强模式也收到 `\r` ACK）。
5. 非 875 采样点的 `S`/`Y` 6 位十六进制命令被接受，实际位定时与 cangaroo
   显示一致（重点：`S32B33C`、`S327778`、`Y021904`、`Y010902`）。
6. `f/F` 过滤器在 OFF_BUS 下生效；默认 `f000000`/`F000...0` 能接收全部
   帧；开通道后过滤行为符合预期。
7. `M1` 监听模式不发送 ACK，且 cangaroo 状态窗口不误报 TX 成功。
8. 无 ACK/总线错误时 cangaroo 的 `tx_errors` 计数与 `\a` 行为符合预期；
   高负载下 200 ms ACK 窗口的误报率。
9. 打开后立即发帧时，早到的配置命令 `\r` 不会被误计为 TX ACK（cangaroo
   在 open 末尾有 10 ms 清空窗口，但需要实测）。
10. 设备被 `juxi_canfd.py` 留在批量模式后，cangaroo 打开失败；用
    `juxi_canfd.py --exit` 或重新插拔可恢复。
11. cangaroo 的 GPL-2.0 与本固件 GPL-3.0 仅通过串口协议交互，无代码复制；
    发布时仍按 `docs/05` 的 GPL-3.0 流程提供本固件源码。

## 8. 来源

```sh
mkdir -p /tmp/cangaroo
curl -fL -o /tmp/cangaroo/cangaroo.tar.gz \
  https://codeload.github.com/WeActStudio/cangaroo/tar.gz/refs/heads/master
tar -xzf /tmp/cangaroo/cangaroo.tar.gz -C /tmp/cangaroo/src
```

- tarball：`https://codeload.github.com/WeActStudio/cangaroo/tar.gz/refs/heads/master`
- 版本：`0.2.4.3`（`src/src.pro:17`）
- SHA-256：`935e702bc5156e595b86f9af9d906fb3753c680853ec1599da374da6cf4121b3`
- 许可证：GPL-2.0（`LICENSE`）
- 上游：HubertD/cangaroo（文件头版权 2015/2016 Hubert Denkmair；SLCAN 驱动
  版权 2022 Ethan Zonca）
