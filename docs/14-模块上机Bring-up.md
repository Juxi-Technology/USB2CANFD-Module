# 14 模块上机 Bring-up（Phase 31）

> 状态：Phase 30/31 核心上机验证已于 2026-12-28 在两块 Juxi 板上执行，结果见 §9；本文 §1–§5 保留为可重复步骤与验收清单，§6 记录表可在复测时填写。自动化双板 HIL 脚本与命令见 [`tests/README §13`](../tests/README.md)。
> 范围：只验证模块本身（USB 双 CDC、ASCII 协议、CAN 收发、UART 透传/流控、空闲稳定性），不接电机。
> 配套：ASCII 协议细节见 [docs/08](08-串口协议解析与例程.md)，二进制协议见 [docs/06](06-二进制批量模式与时间戳.md)，更深的 Phase 24–30 HIL 项见 [tests/README §10](../tests/README.md)。两条臂的整机接入见 reBot-Juxi-CANFD 的 `docs/HIL_CHECKLIST.md` 与 EDULITE_A3FD 的 `CANFD_上机验证步骤.md`。
> 标记：[KNOWN] 源码或文档可直接确认；[待实机] 需本次 bring-up 实测。

## 0. 前置

| 项 | 要求 |
|---|---|
| 模块 | Juxi USB2CANFD 板 ×1。硬件设计文件未入库，若还没有实物，先按原理图（2026-11-13）打板；确认板载终端电阻的装配方式 |
| 终端 | 120 Ω，总线两端各一。模块板载终端若已启用，只在另一端加外接电阻 |
| 第二节点 | 一块 PEAK PCAN-USB FD、第二块本模块或任意 CAN FD 分析仪，用于双节点收发测试 |
| 主机 | Linux（推荐 Ubuntu 22.04+）或 macOS。本流程不需要 SocketCAN 内核支持 |
| 工具 | `lsusb`、`udevadm`（Linux）；USB 线；串口终端（`screen`/`minicom`/pyserial 均可） |
| 固件 | 仓库源码构建，命令见本节末。构建机需要 `arm-none-eabi-gcc`，没有则用 Docker 脚本 |
| 安全 | 模块 USB 总线供电（声明 500 mA）。接 CAN 线前断电；CAN 侧为隔离收发器（CA-IS2062A） |

记录构建基线 [KNOWN]：

```bash
git rev-parse HEAD
make -C firmware            # product 身份，产物 firmware/build/firmware.hex
# 可选变体（显式 BUILD_DIR，避免覆盖 product 的 build/）：
make -C firmware BUILD_DIR=build-compat USB_IDENTITY=compat IWDG=1
make -C firmware BUILD_DIR=build-iwdg0 IWDG=0
make -C firmware BUILD_DIR=build-compat-iwdg0 USB_IDENTITY=compat IWDG=0
```

## 1. 烧录与首次枚举

### 1.1 烧录

固件没有应用内 DFU（`X` 恒回 BEL）。用 SWD 烧 `firmware/build/firmware.hex`，或按住 BOOT0 进 ST 系统 bootloader 后用 USB DFU 烧录 [KNOWN]。烧录后断电再上电。用 Windows `dfu-util 0.11` 时不要依赖 `:leave`，烧完物理拔插 USB 再上电，详见 `docs/10 §1.4` 的 Phase 31 说明。

### 1.2 确认双 CDC 枚举

Phase 30 起模块同时暴露两个 CDC 口 [KNOWN]：

| 接口 | 用途 | Linux | Windows |
|---|---|---|---|
| MI_00（接口 0） | SLCAN 协议口 | `/dev/ttyACM*` 之一 | 一个 COM 口（`&MI_00`） |
| MI_02（接口 2） | UART 透传口 | 另一个 `/dev/ttyACM*` | 另一个 COM 口（`&MI_02`） |

Linux 的 tty 编号在重插后不稳定，必须按接口号确认 [KNOWN]：

```bash
lsusb                                   # product 构建应为 1209:0001
ls /dev/ttyACM*
for d in /dev/ttyACM*; do
  printf '%s interface=%s\n' "$d" "$(udevadm info -q property -n "$d" | sed -n 's/^ID_USB_INTERFACE_NUM=//p')"
done
```

接口号为 `00` 的是 SLCAN 口，`02` 的是 UART 口。macOS 会列出两个 `/dev/cu.usbmodem*`，按插拔对比区分。Windows 10/11 用系统自带 usbser 自动出现两个 COM 口；`firmware/USB_DRIVER/` 的 INF 是未签名模板，只用于命名或旧系统，需要时再装。

验收：恰好两个 CDC 口；能按接口号区分 SLCAN 与 UART；`dmesg` 无 cdc_acm 报错。

### 1.3 固定 SLCAN 端口名（Linux，可选但推荐）

用 udev 规则把 MI_00 固定为 `/dev/juxi-slcan`。规则与 reBot-Juxi-CANFD 仓库的 `scripts/udev/70-juxi-usb2canfd.rules` 相同：

```bash
sudo tee /etc/udev/rules.d/70-juxi-usb2canfd.rules >/dev/null <<'EOF'
ACTION=="add|change", SUBSYSTEM=="tty", KERNEL=="ttyACM*", ATTRS{idVendor}=="1209", ATTRS{idProduct}=="0001", ATTRS{bInterfaceNumber}=="00", SYMLINK+="juxi-slcan", TAG+="uaccess"
EOF
sudo udevadm control --reload && sudo udevadm trigger
ls -l /dev/juxi-slcan
```

70- 前缀必须保留：`73-seat-late.rules` 负责把 `uaccess` 标签落成 ACL，晚于该文件的规则不生效 [KNOWN]。

### 1.4 身份查询

用 115200 8N1 打开 SLCAN 口（CDC 忽略波特率），发 `V\r` [KNOWN]：

| 构建 | 期望回复 |
|---|---|
| product | `Juxi USB2CANFD V1.0.0\r` |
| compat | `WeAct Studio V1.0.0.0\r` |

若回复尾部带 ` ERR=xxxxxxxx`，这是固件错误寄存器（软件锁存的位掩码，不是 FDCAN 的 TEC/REC），含义见 §7 与 `firmware/Source/App/error.h`；先记录数值。验收：`V` 在 1 s 内有回复，字符串与构建变体一致。

## 2. ASCII 协议冒烟（不接总线）

配置必须在 OFF_BUS 下进行，Phase 19 起 `S`/`Y` 在 ON_BUS 下回 BEL [KNOWN]。正确顺序是 `C` → `S` → `Y` → `A` → `O`，每条命令回 `\r`，失败回 `\a`（BEL）。

> 注意：[docs/08 §2.10](08-串口协议解析与例程.md) 的旧示例把 `O` 放在 `S6`/`Y2` 之前，与 Phase 19 起的实现冲突，以本节顺序为准。

逐条发送（每条含结尾 `\r`）：

```
C\r     关闭通道（已关时为无操作）→ \r
S8\r    仲裁段 1 Mbps              → \r
Y1\r    FD 数据段 1 Mbps           → \r
A0\r    关闭自动重传（固件默认）   → \r
O\r     打开通道                   → \r
V\r     再次查询版本与错误寄存器   → "Juxi USB2CANFD V1.0.0\r"
```

验收：前五条命令回 `\r`，`V` 回版本字符串；无 BEL，`ERR=` 保持 `00000000`。

用 Python 一次完成（`pyserial`）：

```python
import serial
with serial.Serial("/dev/juxi-slcan", 115200, timeout=1) as s:
    for cmd in (b"C\r", b"S8\r", b"Y1\r", b"A0\r", b"O\r", b"V\r"):
        s.write(cmd)
        print(cmd.strip(), "->", s.read_until(b"\r"))
```

慢速输入注意：Phase 28 起 ASCII 行停顿达到 1 s（1000 ms）会被放弃，残行保持丢弃态直到下一个 CR [KNOWN]。整行写完再等回复，逐字节间隔不要达到 1 s。

## 3. 总线接线与双节点收发

### 3.1 接线

- CANH/CANL/GND 接第二节点；总线物理两端各 120 Ω（模块板载终端按原理图确认）[KNOWN]。
- 先断电接线，再分别上电；不要带电插拔 CAN。

### 3.2 无第二节点时

不要连续发帧。CAN 发送需要 ACK，单节点总线上每一帧都会累积错误计数，最终进入 bus-off [COMMON]。没有第二节点时只做 §2 的协议冒烟，或按 §4 的顺序进入只听（`C` → `M1` → `O`）后监听总线。

### 3.3 双节点收发

把第二节点配置为 1M 仲裁 / 1M 数据、FD on。然后：

1. 标准帧 FD+BRS，ID 0x123、8 字节数据 [KNOWN]：

   ```
   host -> b12381122334455667788\r
   dev  -> \r                         （TX 完成）
   ```

   第二节点应收到 ID `0x123`、DLC 8、8 字节、BRS 置位。

2. 反向：由第二节点发同一帧，模块应上行输出同一行：

   ```
   dev  -> b12381122334455667788\r
   ```

3. 扩展帧用大写命令字母加 8 位十六进制 ID，例如 `B001ABCDE90102030405060708090A0B0C\r`（FD+BRS、扩展 ID 0x1ABCDE、12 字节）[KNOWN]。

4. 经典帧对照：`t1231AA\r`（ID 0x123、DLC 1、数据 0xAA）[KNOWN]。

验收：双向各 100 帧字节一致；BEL 计数为 0；`V` 的 `ERR=` 保持 `00000000`；第二节点错误计数不增长。

## 4. 只听模式

`M1` 进入 FDCAN 总线监听（只听、不发 ACK），`M0` 恢复。`M` 只在 OFF_BUS 下被接受，且只写入配置，下一次 `O` 才生效 [KNOWN]。

进入只听：

```
C\r → M1\r → O\r
```

恢复普通模式：

```
C\r → M0\r → O\r
```

用途：把模块挂到一条已有总线上旁听而不干扰。验收：`C`/`M1`/`O`（或 `C`/`M0`/`O`）均回 `\r`；`M1` 下其他节点的通信不受影响（用第二节点验证 ACK 与错误计数）。

## 5. 30 分钟空闲浸泡

1. 保持 §3 的双节点连接，或只接模块与终端电阻、不接任何发送节点。
2. 打开通道（`O\r`），之后不发任何帧。
3. 每 60 s 发一次 `V\r`，记录回复与 `ERR=`。
4. 同时观察 `dmesg -w`（Linux），确认没有 USB 重新枚举。

验收：30 分钟内无 USB 重枚举；每次 `V` 都有应答；`ERR=` 始终 `00000000`；无 BEL。

## 6. 记录表

| 项 | 记录 |
|---|---|
| 日期 / 主机与内核 | |
| 构建变体（product/compat/IWDG）与固件 commit | |
| 工具链版本（arm-none-eabi-gcc 或 Docker 镜像） | |
| `lsusb` VID:PID | |
| 两个 tty 路径与接口号 | |
| `/dev/juxi-slcan` 是否生效 | |
| `V` 回复（完整字符串） | |
| §2 六条命令结果 / BEL 次数 | |
| §3 双节点双向结果、错误计数 | |
| §4 只听模式结果 | |
| §5 浸泡结论（重枚举次数、ERR 变化） | |

## 7. 故障排查

| 现象 | 优先检查 |
|---|---|
| 只出现一个 tty | 换 USB 线/主机口；`dmesg` 看 cdc_acm；确认烧的是 Phase 30 固件 |
| `V` 无应答 | 多半打开了 UART 口（MI_02）；按 §1.2 的接口号换口 |
| `S`/`Y` 回 BEL | 通道处于 ON_BUS；先 `C` 再配置 |
| 发一帧后错误计数飙升或 bus-off | 没有第二节点（无 ACK）、终端电阻缺失、CANH/CANL 接反 |
| USB 掉线或反复重枚举 | 供电不足、线缆、主机口；记录 `dmesg` |
| 手动输入命令偶发无响应 | 行内停顿达到 1 s（1000 ms）被放弃；整行一次发送 |
| 回复带 `ERR=xxxxxxxx` | 固件错误寄存器非 0：软件锁存位掩码，按 `firmware/Source/App/error.h` 解码。常见位：0=外设初始化（含 USB 初始化失败）、1=USB TX 信号量超时、2=CAN 发送失败、3=CAN RX FIFO 溢出、4–8=缓冲/队列失败、9=USB TX 丢弃、10=任务创建失败、11=IWDG 安全停车。它与 FDCAN 的 TEC/REC 无关 |

## 8. 与两条臂项目的衔接

- **reBot-Juxi-CANFD**：本文 §1–§5 就是它的 HIL B2 模块段。通过后按该仓库 `docs/HIL_CHECKLIST.md` 走 B3 单电机帧型探测（`juxi_probe.py`），确认 classic/fd/fd-brs 与数据段速率。
- **EDULITE_A3FD**：该线用 PEAK PCAN-USB FD 做控制适配器（本模块不创建 `can0`），本模块可以在其 FD 总线上做旁听与帧型核对，不参与控制回路。

## 9. Phase 31 实机验证记录（2026-12-28）

环境：Windows 11 + Python 3（`pyserial`），两块 Juxi USB2CANFD 板 CN1 UART
交叉连接、CN2 CAN 互连（500 kbps 标称 / 2 Mbps 数据），产品/兼容变体通过
SW1 BOOT0 + ST 系统 DFU 烧录并回读校验。自动化命令与判据见
[`tests/README §13`](../tests/README.md)。

已通过的项目：

| 项目 | 结果 |
|---|---|
| UART 透传 | 115200/230400/921600 双向 1024 B 字节一致；0x00..0xFF 原始透明；115200 全双工 4096 B；921600 单向持续 64 KiB 双向均 65536/65536、`uart_errors=0`；115200 全双工 8192 B 与 100 帧 CAN 并发通过 |
| UART 流控（Phase 31） | `0x0C/0x8C` 开启 XON/XOFF 后 921600 64 KiB（主机暂停读取 1 s 反压）65536/65536 完整、写端阻塞后恢复、`rx_drop=tx_drop=uart_errors=0`、B RX 环保持 138 B；关闭后 `0x11/0x13` 作为普通数据透传 |
| UART 统计（`0x0B/0x8B`） | product/compat/proto1/proto2：默认 115200、环 256/256、`flow_flags` 随 `0x0C` 在 0/0x02 间正确变化；`SET_LINE_CODING 921600` 后 `0x8B baud=921600` |
| RX FIFO 修复 | 未开流控时 921600 持续 64 KiB 原基线会因 ORE 丢失数十字节；启用 USART1 8 字节硬件 RX FIFO 后两个方向零错误、零丢字节 |
| CAN 故障注入 | B 只听模式无 ACK：40 帧触发 ACK 错误、TEC=128 error-passive、`0x07` ack/warning/passive 事件；恢复正常后通信恢复；A 500k / B 250k 失配：双方报错、A 进入 bus-off 并自动恢复到 active；坏 CRC 与非法 count 返回 `0x84` 错误且不重启、随后正常收发 |
| 身份与 IWDG 变体 | product（`Juxi USB2CANFD V1.0.0`、IWDG=1）、compat（`WeAct Studio V1.0.0.0`、`0483:5740`、`B2` 前缀、IWDG=1）、product+IWDG=0、compat+IWDG=0 四个最终产物均烧录回读一致并通过 `V`/`0x8A iwdg_enabled` 验证；compat 双板 CAN 收发 + 0x8B 冒烟通过 |
| Candlelight 2.5 | 解码后的 37500 B bin 经 ST DFU 烧录回读一致；Windows 枚举为 `1d50:606f`，识别 `CAN FD Interface` 与 `Firmware Update Interface`（DFU Runtime）；Ubuntu 22.04（kernel 6.8 `gs_usb` → `can0`）经典 CAN 500 kbps 标准/扩展帧、CAN FD 500 kbps/2 Mbps 64 B BRS 双向字节一致；测试后已恢复 product 固件 |
| USB HALT（SLCAN） | Linux guest raw usbfs，`cdc_acm` 解绑并 claim 4 个接口：`0x81`/`0x01` SET_FEATURE 后 GET_STATUS=1；HALT 期间 bulk IN/OUT 返回 EPIPE，向 `0x01` 写 `V` 不会静默清 HALT（响应丢弃，`ERR_USBTX_DROP` 锁存）；CLEAR 后 GET_STATUS=0，`V` 正常应答 |
| USB HALT（UART） | `0x84`/`0x02` SET_FEATURE 后 GET_STATUS=1；bulk IN/OUT EPIPE，HALT 期间 35 B UART 输入留在 RX 环等待，`rx_drop=tx_drop=bridge_defer=bridge_drop=0`、`uart_errors=7` 不变；CLEAR 后 `0x84` 读出 35 B 字节一致；`0x02` CLEAR 后 26 B 写回另一块板 UART 字节一致；背景收发期间 GET_STATUS 保持 1 |
| USB ZLP | 二进制 v2 `0x08` 总线统计响应恰为 64 B；紧随其后的 IN 传输返回 0 字节（已发送 ZLP） |
| USB suspend/resume | `cdc_acm` 解绑且关闭 usbfs fd，sysfs `control=auto` + `autosuspend_delay_ms=0` → `runtime_status=suspended usage=0`；挂起期间对端写入 200 B 后仍保持 suspended（`suspended_ms` 增长）；`control=on` 唤醒 active 后 `0x84` 读出 200 B 字节一致，统计不变；挂起期间写 512 B：恢复后送出前 257 B（256 B RX 环 + 1 B USART RDR）字节一致，`rx_drop +255`（257+255=512），`bridge_drop=0`、`uart_errors` 不变；`bridge_defer` 竞态未命中（0） |

新增实机验证补充（2026-12-28，Linux guest）：HALT/suspend 在 Ubuntu 22.04
guest（VMware Workstation USB 直通，kernel 6.8.0-136-generic）中用 raw
usbfs 执行；Candlelight 在 guest 中用 `gs_usb` 驱动实测。`0x02`/`0x84`
恢复后 GET_STATUS 均为 0，随后 product 板重新烧录 `firmware/build/firmware.bin`
并确认 `V` 无 `ERR=`（错误寄存器清零）。

尚未在本次环境完成：M1 只听模式第三节点收帧、短路/掉电故障注入、72 小时
长稳、低波特率精度本轮按用户要求暂未执行。另有两类 USB 判据只保留 host
回归结果、未完成实机：非法端点地址与 `wValue≠ENDPOINT_HALT` 的
SET/CLEAR_FEATURE 请求错误（VMware Workstation 的 USB 直通在未知端点
CLEAR_FEATURE 时会导致 VMware 进程崩溃，需物理 Linux 主机或 USB 分析仪
补测）；`bridge_defer` 的“ready() 后写失败”竞态（本轮未命中，实测为 0，
但字节保留与 `bridge_drop=0` 已验证）。`tests/README §10` 与 §13 保留对应判据。
