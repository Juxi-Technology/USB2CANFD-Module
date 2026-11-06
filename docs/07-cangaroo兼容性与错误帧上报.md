# 07 cangaroo FD 兼容性核查与错误帧上报

> 状态：Phase 4 只读源码核查完成，**未实机连接验证**。
> 核查对象：`https://codeload.github.com/WeActStudio/cangaroo/tar.gz/refs/heads/master`
> 下载日期：2026-11-06；版本：`0.2.4.3`（`src/src.pro:17`）；
> tarball SHA-256：`935e702bc5156e595b86f9af9d906fb3753c680853ec1599da374da6cf4121b3`。
> 许可证：GPL-2.0（`LICENSE`）。本次只读取协议行为，未复制其代码。
> 本地解包路径：`/tmp/cangaroo/src/cangaroo-master`（不进入仓库）。

## 0. 结论先行

- cangaroo 的 SLCAN 驱动对 WeAct USB2CANFD V1/V2 有专门识别分支，本固件的
  USB VID/PID 与序列号前缀**已经匹配**，不需要改固件。`[KNOWN，HIGH]`
- 打开序列、标称/数据波特率、`M0/M1`、`H0/H1`、`f/F` 过滤器、`O/C`、ASCII
  帧头、增强帧头与长度语义，与本固件逐项一致。`[KNOWN，MED]`
- cangaroo **没有终端电阻命令**；它也没有任何二进制批量/错误帧协议支持。
  因此不存在需要为其修改的终端电阻或错误帧接口。`[KNOWN，HIGH]`
- cangaroo 不解析 CAN 错误帧（`parseMessage()`/`eh_parseMessage()` 都把
  `setErrorFrame(0)`），只通过 ASCII 的 `\r`/`\a` 推断 TX 成功/失败。
  Phase 4 的 `0x07` 错误事件只服务二进制批量模式，对 cangaroo 无影响。`[KNOWN，HIGH]`
- 结论：**Phase 4 没有为 cangaroo 做固件兼容性修改**；需要在实机上验证的是
  设备枚举、`V` 响应读取、增强模式 FD 64 B、以及自定义采样点字符串。`[KNOWN/未验证]`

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
`firmware/Source/USB_Device/App/usbd_desc.c`、`firmware/Source/Bsp/can.c`
的协议行为对照。没有运行 cangaroo，也没有把其代码复制进本仓库。

## 2. 设备识别

`SLCANDriver::update()`（`SLCANDriver.cpp:46-104`）：

| 设备 | 条件 | 本固件 |
|---|---|---|
| CANable 1.0 | VID `0xAD50` / PID `0x60C4` | 不匹配 |
| CANable 2.0 | VID `0x16D0` / PID `0x117E` | 不匹配 |
| WeAct USB2CANFD V1 | VID `1155`（0x0483）/ PID `22336`（0x5740），序列号以 `AA` 开头 | 序列号以 `B2` 开头，按 V2 处理 |
| WeAct USB2CANFD V2 | 同上，序列号以 `B2` 开头 | **匹配** |

本固件 `usbd_desc.c`：

- `USBD_VID 1155`、`USBD_PID 22336`（`usbd_desc.c:65-68`）；
- `USBD_CDC_SerialStrDescriptor()` 把序列号前两个字符覆盖为 `B2`
  （`usbd_desc.c:290-292`），满足 `startsWith("B2")`。`[KNOWN，HIGH]`

cangaroo 把该设备标记为 `SLCANInterface::WeActStudio` + `USB2CANFDV2`，
`supports_canfd = true`（`SLCANDriver.cpp:73-95`）。`[KNOWN]`

## 3. 打开序列与命令

`SLCANInterface::open()`（`SLCANInterface.cpp:305-814`）按以下顺序写命令，
大多数只等待 `waitForBytesWritten()`，不等待特定响应：

| 顺序 | cangaroo 发送 | 本固件行为 | 兼容性 |
|---:|---|---|---|
| 1 | `C\r` | `C` 要求 `len == 1`；OFF_BUS 时幂等，回 `\r` | 兼容 |
| 2 | `V\r`，50 ms 内 `readLine()` | 回 `"WeAct Studio V1.0.0.0\r"` | 兼容（见 §6 待验证项） |
| 3 | `S...\r` 或 6 位十六进制自定义 `S` | `S` 索引 0..13；7 字符形式走 `can_set_bitrate3()` | 兼容 |
| 4 | `Y...\r` 或 6 位十六进制自定义 `Y` | `Y` 索引 1..5；7 字符形式走 `can_set_data_bitrate3()` | 兼容 |
| 5 | `M1\r` / `M0\r` | 仅 OFF_BUS 接受；映射 `FDCAN_MODE_BUS_MONITORING` / `NORMAL` | 兼容 |
| 6 | `H1\r` / `H0\r` | `H1` 打开增强模式，`H0` 关闭 | 兼容 |
| 7 | `f<3 hex id><3 hex mask>\r` | `f` 要求 7 字符；仅 OFF_BUS | 兼容 |
| 8 | `F<8 hex id><8 hex mask>\r` | `F` 要求 17 字符；仅 OFF_BUS | 兼容 |
| 9 | `O\r` | `O` 要求 `len == 1`；打开通道 | 兼容 |

无过滤器时 cangaroo 发送 `f000000\r` 与 `F0000000000000000\r`
（`SLCANInterface.cpp:768-776`）；两者长度分别 7/17，正好命中本固件解析器。
`[KNOWN，HIGH]`

**终端电阻**：在 `SLCANInterface.cpp` 中搜索 `resistor`/`terminal`/`termination`
无任何协议命令；cangaroo 不提供终端电阻控制。`[KNOWN，HIGH]`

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

cangaroo 发送 `S<div><seg1><seg2>`（每段 2 位十六进制，共 6 位），本固件
`S` 的 7 字符分支解析为 `can_set_bitrate3(div, seg1, seg2)`；`Y` 同理。
抽查 cangaroo 表中的极值：

| cangaroo 命令 | div | seg1 | seg2 | 本固件校验 |
|---|---:|---:|---:|---|
| `S323B3C`（10k @50%） | 50 | 59 | 60 | div 无上限、seg2<=128 → 接受 |
| `S0A4A2D`（50k @62.5%） | 10 | 74 | 45 | 接受 |
| `S32B33C`（5k @75%） | 50 | 179 | 60 | seg1/seg2 均 <= 255/128 → 接受 |
| `Y021904`（1M @875） | 2 | 25 | 4 | data 分支 div<=32、seg2<=16 → 接受 |
| `Y010902`（5M @875） | 1 | 9 | 2 | 接受 |

注意：`can_set_bitrate3()` 对**标称**波特率不限制 `div` 上限（`prescaler` 为
`uint16_t`），FDCAN NBTP 的 9 位预分频足够容纳 cangaroo 的 50；`seg1/seg2`
也都在 FDCAN 寄存器范围内。`[COMPUTED，MED：未实机读回]`

## 5. ASCII / 增强帧与响应期望

### 5.1 ASCII 帧头

cangaroo `sendMessage()`/`parseMessage()`（`SLCANInterface.cpp:904-1041`、
`1295-1463`）使用：

| 类型 | 数据帧 | 远程帧 |
|---|---|---|
| 标准 ID | `t` | `r` |
| 扩展 ID | `T` | `R` |
| FD 无 BRS | `d` / `D` | — |
| FD + BRS | `b` / `B` | — |

本固件发送/接收使用相同字符映射（`slcan.c` 的 `slcan_parse_frame()` 与
`slcan_parse_str()` switch 分支）。`[KNOWN，HIGH]`

### 5.2 增强模式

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

### 5.3 响应期望

cangaroo `readMessage()`（`SLCANInterface.cpp:1043-1259`）：

- 每发送一帧，期望 200 ms 内收到 `\r`（`SLCAN_RET_OK`）表示 TX 完成；
- 收到 `\a`（`SLCAN_RET_ERR`）表示失败；
- 收到 ASCII 帧行则以 `\r` 结束并调用 `parseMessage()`；
- 增强模式以 `0x80+cmd` 开头、第二字节为长度。

本固件在 ASCII TX 完成中断回 `\r`、失败路径回 `\a`，与 Phase 0–3 原有行为
一致；Phase 4 未改变 ASCII 路径。`[KNOWN，HIGH]`

### 5.4 cangaroo 不解析错误帧

`parseMessage()` 与 `eh_parseMessage()` 都先执行 `msg.setErrorFrame(0)`
（`SLCANInterface.cpp:1301-1309`、`1604-1613`），没有错误帧/总线统计的串口
协议。cangaroo 的 `CanStatusWindow` 只使用本地计数（`rx_count/tx_count/
tx_errors/...`），不查询设备。`[KNOWN，HIGH]`

因此：

- Phase 4 的 `0x07/0x88` 只对二进制批量模式的主机（`tools/juxi_canfd.py`）有意义；
- cangaroo 在 ASCII/增强模式下仍只看到 `\r`/`\a`，本固件保持该行为；
- 不需要为 cangaroo 增加任何错误帧 ASCII 命令。`[KNOWN]`

## 6. 差异表与结论

| 项目 | cangaroo 期望 | 本固件现状 | 结论 |
|---|---|---|---|
| VID/PID | 0x0483/0x5740 | 相同 | 兼容 |
| 序列号 | `B2...` | `B2...`（`usbd_desc.c`） | 兼容 |
| `V` 响应 | `readLine()` 读到一行 | 返回以 `\r` 结尾、无 `\n` 的字符串 | **待实机确认**（Qt `readLine()` 通常返回可用数据） |
| `C`/`O` | 无特定响应 | 回 `\r` | 兼容（多余 CR 在 PARSE_IDLE 被忽略） |
| `S`/`Y` 短命令 | 0..8 / 1..5 | 索引一致 | 兼容 |
| `S`/`Y` 自定义 | 6 位十六进制 | 7 字符分支解析 div/seg1/seg2 | 兼容 |
| `M0/M1` | OFF_BUS 下设置 | 仅 OFF_BUS 接受 | 兼容 |
| `H0/H1` | 切换增强模式 | 支持 | 兼容 |
| `f/F` | 3+3 / 8+8 十六进制 | 长度/字段一致，仅 OFF_BUS | 兼容 |
| ASCII 帧头 | `t/T/r/R/d/D/b/B` | 相同 | 兼容 |
| 增强帧头/长度 | `0x80+cmd`，`length+2` | 相同 | 兼容 |
| TX ACK | 200 ms 内 `\r` | TX 完成回 `\r` | 兼容 |
| 错误 | `\a` | 原有 BEL 路径保留 | 兼容 |
| 终端电阻 | 无命令 | 无对应 ASCII 命令需求 | 无差异 |
| 错误帧/统计 | 不支持 | `0x07/0x88` 仅二进制模式 | 互不影响 |
| 二进制批量模式 | 不支持 | 需显式进入 | cangaroo 不会进入；若设备被其它工具留在批量模式，cangaroo 无法自动恢复 |

**结论**：未发现需要在本固件做兼容性修正的协议差异。唯一已识别的“潜在差异”
是 `V` 响应没有 `\n`，属于 Qt `readLine()` 行为问题，不是协议错误；标记为
实机验证项，不修改固件。`[KNOWN，MED]`

## 7. 需要实机验证的项目

1. cangaroo 能枚举并显示 “WeAct Studio USB2CANFD V2”，打开串口不报错。
2. `V\r` 的 `readLine()` 在 50 ms 内返回版本字符串（无 `\n`）。
3. 默认 500k/2M、875 采样点下能正常收發经典帧与 FD+BRS 64 B 帧。
4. `H1` 增强模式下 TX/RX 长度字段与 64 B 数据一致。
5. 非 875 采样点的 `S`/`Y` 6 位十六进制命令被接受，实际位定时与 cangaroo
   显示一致。
6. `f/F` 过滤器在 OFF_BUS 下生效，开通道后过滤行为符合预期。
7. `M1` 监听模式不发送 ACK，且 cangaroo 状态窗口不误报 TX 成功。
8. 无 ACK/总线错误时 cangaroo 的 `tx_errors` 计数与 `\a` 行为符合预期。
9. 设备被 `juxi_canfd.py` 留在批量模式后，cangaroo 打开失败；用
   `juxi_canfd.py --exit` 或重新插拔可恢复。
10. cangaroo 的 GPL-2.0 与本固件 GPL-3.0 仅通过串口协议交互，无代码复制；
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
