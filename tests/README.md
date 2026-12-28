# Host 侧测试

不需要 ARM 工具链，用本机 clang 验证纯逻辑/状态机的边界安全。除微基准外，
所有 C 测试均以 AddressSanitizer + UndefinedBehaviorSanitizer 运行；全部
测试（含微基准的输出一致性检查）期望最后一行输出 `PASS`。

## 1. SLCAN USB RX 状态机（ASCII 路径 + 批量模式进入协商）

```sh
clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -I firmware/Source/App \
  -o /tmp/slcan_overflow_test tests/host/slcan_overflow_test.c \
  firmware/Source/App/slcan_bin.c
/tmp/slcan_overflow_test
```

覆盖：短有效行、139 字节边界行、超长 ASCII 行、增强模式 0xFE/0xFF 长度字节、
丢弃后恢复、`0x55 0x00` / `0x55 0x00 0x01` / `0x55 0x00 0x02 flags crc` 进入协商、
legacy v1 的 50 ms 超时、v2 坏 CRC、v2 半帧超时、100000 次随机 fuzz。
Phase 22 追加：慢速逐字节输入（>10 ms 间隔）不丢整行；H1 长度字节 0 立即
回 IDLE、不吞后续命令；H1 半帧 100 ms 超时后下一条命令正常解析。增强帧
向量使用真实帧头 0xF4（0x80 + 't'）、合法长度（ID+DLC）与合法 11 位 ID
（0x123）；超过 0x7FF 的标准 ID 会被真实解析器拒绝。
Phase 23 追加：无 CR 残行/超长 DISCARD 在 1 s 空闲后放弃、下一条命令
可解析；H1 100 ms 计时按字节刷新（60 ms/字节、总时长 >100 ms 的慢帧
仍完整）；字节间隙 >100 ms 仍丢弃半帧。
Phase 26 追加：H1 半帧超时后，剩余 payload 按声明长度丢弃（长度字节
未到时先消费长度字节再丢弃），帧尾不会被重新解析成 ASCII 命令或新
H1 帧；危险尾部 `"C\r"` 不再触发解析，随后新命令正常。
Phase 26 复核修正：只有已知 H1 帧头（0xC2..0xF4）在 PARSE_RAW_LENGTH /
PARSE_RAW_DISCARD_LENGTH 中重同步，其它 >136 仍按非法长度丢弃；丢弃态对
“已知帧头 + 合法长度”做保守预判，并在每条 USB 消息首字节重新武装；
预判 pending 已结束被放弃帧时当前字节重新处理；两个丢弃态 1 s 空闲超时
并按字节刷新。payload 恰好匹配帧头+长度时可能误判、1 s 后恢复的旧帧尾
按新输入解析，是协议无显式 abort 的取舍。镜像必须与
`firmware/Source/USB_Device/App/usbd_cdc_if.c` 同步。

该文件是 `firmware/Source/USB_Device/App/usbd_cdc_if.c` 中 ASCII 分发逻辑的
逐行镜像；固件解析器改动时必须同步。v2 进入记录复用 `slcan_bin_decode_enter()`，
因此构建时需要链接 `slcan_bin.c`。

## 2. 二进制批量协议编解码（slcan_bin）

```sh
clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -I firmware/Source/App \
  -o /tmp/slcan_bin_test \
  tests/host/slcan_bin_test.c firmware/Source/App/slcan_bin.c
/tmp/slcan_bin_test
```

覆盖：

- CRC-16/CCITT-FALSE 已知向量（`"123456789" -> 0x29B1`）、空输入、NULL、1000 组
  随机数据与逐位参考实现交叉验证。
- TX 批次 v1/v2 编解码往返：经典/FD、标准/扩展 ID、BRS/ESI、RTR、可选 timestamp。
  因 `MAX_BATCH = 4`，6 种帧型拆成两批（4 + 2）。
- v2 长度 = v1 + 2、CRC 尾校验、单比特错误检测、CRC 字段篡改、容量边界。
- 容量边界：0..N-1 字节输出缓冲均返回 `SLCAN_BIN_ERR_CAPACITY`，且不越界写。
- 畸形输入：magic/type/count、截断、尾随字节、保留 flags、ID/DLC 越界、缺失 timestamp。
- RX 上报 v1/v2：固定 timestamp 字段、RTR 无数据、TS 位在 RX 中被拒绝。
- 统计查询/响应、TX 完成统计 `0x82`、错误记录 `0x84` 的 v1/v2 往返。
- 进入/退出记录：legacy v1、显式 v1、v2、flags 非 0、未知版本、坏 CRC。
- 自动波特率 `0x05/0x85` 往返、候选选择、非法 rate_code。
- 过滤器 `0x06/0x86` 往返、ID/mask 越界。
- 错误事件 `0x07/0x87`、总线统计 `0x08/0x88`、时间同步 `0x09/0x89` 的
  v1/v2 往返、长度/CRC/容量/reserved 校验；新记录 20000 次随机 fuzz。
- 设备信息 `0x0A/0x8A` 的 v1/v2 往返、固定 32/34 字节、`iwdg_enabled`
  范围、截断/尾随/容量/CRC 校验；复位原因位掩码、主原因优先级与名称映射。
- UART 透传统计 `0x0B/0x8B` 的 v1/v2 往返、固定 38/40 字节、`flow_control`
  位掩码（RTS/CTS、XON/XOFF、保留位拒绝）、截断/尾随/容量/CRC 校验；
  UART 流控配置 `0x0C/0x8C` 的 v1/v2 往返、固定 3/5 字节、mode
  none/xon_xoff 与非法 mode/长度/空缓冲拒绝（Phase 31）。
- 负错误码 -> `0x84` u8 错误码映射（含 CRC=12、PROTO=14）。
- 16 位硬件时间戳扩展：同 epoch、已处理回绕、TSW pending 的两种分支。
- 随机 fuzz：v1/v2 解码器各 100000 次畸形输入 + 合法帧往返 100000 次。

## 3. 二进制批量接收状态机（slcan_bulk）

```sh
clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -I firmware/Source/App \
  -o /tmp/slcan_bulk_test \
  tests/host/slcan_bulk_test.c \
  firmware/Source/App/slcan_bulk.c firmware/Source/App/slcan_bin.c
/tmp/slcan_bulk_test
```

覆盖：

- 逐字节喂入 TX 批次（v1 4 帧 105 B；v2 107 B）与 RX 记录；跨任意分片的累积。
- 单条流中的 enter / stats / TX batch / exit 多记录顺序。
- v2 enter/exit/stats/autobaud/filter 的 CRC 分帧；v2 CRC 失败计数与坏包后重同步。
- Phase 4 记录 `0x08`（总线统计查询）、`0x09`（时间同步请求）、`0x87`
  （错误事件确认）的逐字节 framing、长度与解码；`0x07` 由主机发送时被拒绝；
  三种新记录连续出现在同一流中。
- Phase 7 记录 `0x0A`（设备信息查询）的 framing、长度、解码与同流组合。
- 畸形 magic（静默扫描）、type、count、flags、DLC；出错字节本身是 magic 时的立即重同步。
- ERROR/复位后 `record_length()`/`get_record()` 不再暴露被半帧覆盖的旧记录。
- 半帧停滞后的 `slcan_bulk_reset()` 恢复。
- 最大线长：4 × FD 64B + timestamp = v1 299 B、v2 301 B（`SLCAN_BULK_BUF_SIZE`）。
- 随机字节流 fuzz 100000 次（v1/v2 随机切换）+ 合法记录流 fuzz 2000 条流
  （含 Phase 4 新记录）。

注意：状态机缓冲与 `bulk_tx_frames[]` 必须放静态存储，不能放 512 B 的
`usbrxTask` 栈（见 `usbd_cdc_if.c` 注释）。

## 4. Python 主机工具（不需要硬件）

```sh
python3 -I tools/juxi_canfd.py --self-test
```

覆盖：v1/v2 编解码往返、CRC 已知向量与坏 CRC 恢复、逐字节分片、垃圾前缀失步恢复、
固定记录序列（enter/exit/stats/tx_done/error/autobaud/filter_ack）、畸形 count 恢复、
`ensure_ascii` 双版本恢复、CSV/ASC 记录文件、自动波特率/过滤器编解码、Phase 4
错误事件/总线统计/时间同步编解码与展示、NTP 风格 offset 估算、触发录制
（ID 触发、BUS-OFF 触发、未触发不落盘），以及 FakeSerial + LoopbackDevice 的
enter → TX → tx_done → stats → filter → autobaud → bus_stats → timesync →
device_info → exit 端到端回路（v1 与 v2 各一遍）。Phase 7 新增：

- `0x8A` 设备信息解码、复位原因位掩码/主原因/展示、`--device-info` 查询；
- `reset_cause_names()` / `reset_cause_primary()` 与固件优先级一致。

Phase 5 新增：

- 回放 CSV（本工具录制格式）与 ASC（经典、FD+BRS、扩展、RTR）解析；
- 坏文件拒绝：未知扩展名、时间戳倒退、缺列、坏十六进制、畸形 ASC、空文件；
- `--replay-rate` / `--no-timing` 的批次划分与 1 ms 合并窗口；
- FakeSerial 端到端回放、`--loop` 两轮发送与 tx_done 计数；
- 实时视图行格式（RX/FD+BRS/错误/BUS-OFF/总线统计）；
- JSON Lines 的 RX/错误/总线统计字段与可序列化性。

只依赖标准库，不需要 pyserial。

### 4.1 USB 身份一致性工具（Phase 11）

```sh
python3 -I tools/usb_identity.py --self-test
```

覆盖：`juxi_brand.h` product/compat 分支与 INF 的解析、`--show` 字符串
解析（含 `V` 响应的 `\r`）、`--check` 一致性错误、占位 `1209:0001`/保留
PID 段/ST VID 警告、`--check --strict` 的退出码、`--set` 同时更新头文件与
INF 全部硬件 ID、注释与 LF/CRLF 行尾保留、非法值拒绝，以及第二处写入
失败时回滚第一处。全部在 `tempfile` 临时目录中进行，无网络、无硬件、
不修改仓库。最后一行应为 `PASS`。

发布前 CI 可用（当前占位身份会按设计返回非零）：

```sh
python3 -I tools/usb_identity.py --check --strict
```

## 5. docs/08 例程自测（不需要硬件）

`docs/08-串口协议解析与例程.md` 配套的例程各自带内存假设备自测，不连接
真实串口；C 解析器用 `-DSLCAN_EXAMPLE_MAIN` 打开 `main()`。

```sh
python3 -I examples/python/slcan_ascii_min.py --self-test
python3 -I examples/python/bulk_binary_min.py --self-test
cc -std=c99 -Wall -Wextra -Werror -DSLCAN_EXAMPLE_MAIN \
  examples/c/slcan_ascii_parser.c -o /tmp/slcan_ascii_parser
/tmp/slcan_ascii_parser
```

覆盖：

- ASCII：`V/O/C/S/Y` 命令、经典/FD/RTR 帧编码、`t/T/r/R/d/D/b/B` 行解析、
  DLC 码到字节数（含 DLC 9=12 B）、扩展 ID、BEL/ACK、hexdump；
- 批量：CRC 已知向量、v2 进入/退出、v1 显式进入、TX 批次编码、
  RX/TX-DONE/统计/总线统计/自动波特率/过滤器/时间同步解码、假设备完整
  会话；
- C：逐字节喂入、跨分片、标准/扩展、经典/FD/RTR、坏 DLC、截断行、
  非帧文本、超长行。

三个命令的最后一行都应为 `PASS`。这些自测只验证编解码与状态机，**不能
替代实机 USB/CAN 验证**。

## 6. ARM 目标构建与 CI

Phase 7 起，host 测试之外还会做真实 ARM 编译/链接；Phase 10 起默认
product，compat 为显式变体：

```sh
# Ubuntu/Debian 依赖（libnewlib 必须显式安装）
sudo apt-get install -y gcc-arm-none-eabi libnewlib-arm-none-eabi make

make -C firmware                 # product（默认）
make -C firmware product         # 同上
make -C firmware compat          # compat（显式变体）
make -C firmware size            # product
make -C firmware size-compat     # compat
make -C firmware IWDG=0
```

产物：product（默认）为 `firmware/build/firmware.elf/.hex/.map`；
compat（显式）为 `firmware/build-compat/firmware-compat.elf/.hex/.map`。

无本机工具链时用 `firmware/scripts/build_arm.sh`（Docker；默认 product，
`USB_IDENTITY=compat` 环境变量选择 compat）。CI 见
`.github/workflows/ci.yml`，会跑本文件的 1–5 节（含
`tools/usb_identity.py --self-test`）、第 7 节（两身份）、第 9 节
（Phase 24 TX 记账）、第 11 节（Phase 25/27/29/30 USB 回归）、第 12 节
（Phase 30 UART 环/复合描述符）、默认 product 与显式 compat 两个 ARM
变体、IWDG=0→默认的变体重编检查、对应 `size` 和 `strings` 品牌隔离
检查，并上传两组 `elf/hex/map`。第 8 节的微基准不进 CI（数字依赖宿主
CPU）。

2026-11-06 Phase 12 实测（Docker Ubuntu 22.04 + arm-none-eabi-gcc 10.3，
Phase 10 的 host 用例全部保持不变并通过）：

| 身份 | text | data | bss | RAM | Flash |
|---|---:|---:|---:|---:|---:|
| product（默认，`build/`） | 54280 | 528 | 28600 | 29128/32768 B（88.89%） | 54848/131072 B（41.85%） |
| compat（显式，`build-compat/`） | 54316 | 532 | 28600 | 29132/32768 B（88.90%） | 54888/131072 B（41.88%） |

Phase 10 基线（供对比）：product `55672/528/31528`（RAM 32056 B），
compat `55708/532/31528`（RAM 32060 B）；Phase 12 静态 RAM 净减 2928 B、
Flash 净减 1392 B。审计与 heap 建议见 `docs/12-内存占用优化.md`。

`strings` 与 `objcopy -O binary` 运行镜像检查两 ELF 无交叉 WeAct/Juxi
品牌（product ELF 中 `WeAct` 出现 0 次）。目标构建成功不代表运行时
正确，实机验证清单见 `docs/10 §6`。

## 7. ASCII 命令解析回归（Phase 8/10）

用最小桩编译**真实的** `App/slcan.c`，验证命令层而不是镜像逻辑：

```sh
for identity in 0 1; do
  clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
    -DUSB_IDENTITY_PRODUCT=$identity \
    -I tests/host/stubs -I firmware/Source/App \
    -o /tmp/slcan_ascii_test_$identity \
    tests/host/slcan_ascii_test.c \
    firmware/Source/App/slcan.c tests/host/stubs/slcan_stub.c
  /tmp/slcan_ascii_test_$identity
done
```

`tests/host/stubs/` 提供 `main.h`/`can.h`/`usbd_cdc_if.h` 的 host 替身和
CAN/USB 记录桩；不模拟硬件。覆盖：

- 两条命令之间只发 `\r`、`\r\r`、`\r\n`、分片：不重发上一帧，下一条命令
  仍被接受（旧的 “Pressing enter repeats the previous TX” FIXME 不成立；
  同时回归 F-05 空行污染问题）；
- `V\r` 响应与编译身份一致：product（Phase 10 起默认）为
  `Juxi USB2CANFD V1.0.0\r`，compat（显式变体）为
  `WeAct Studio V1.0.0.0\r`，且不含对方品牌字符串；
- 非法 hex、截断/多余数据（旧的 “walking off the end” TODO 边界）；
- 139 字节扩展 FD 64 B 行（`SLCAN_MTU` 边界）；
- DLC 表 0..15、越界 16/0xFFFFFFFF；标准/FD/扩展/RTR 输出逐字节比对；
- `Y0`/`Y6`/`YA` 回 `\a` 且不调用 setter；`Y1..Y5` 正常；`SD`/`SE` 边界。
- Phase 22：经典帧 DLC 9..15 归一化为 8 字节（不再上报 Message RAM 残留）；
  CAN TX 池分配失败（`stub_alloc_fail`）时 V/E/S/H/M 等命令仍成功、帧命令
  干净回 BEL。

## 8. Host 微基准（Phase 8）

```sh
clang -O2 -Wall -Wextra \
  -I tests/host/stubs -I firmware/Source/App \
  -o /tmp/bench_ascii \
  tests/host/bench_ascii.c \
  firmware/Source/App/slcan.c tests/host/stubs/slcan_stub.c
/tmp/bench_ascii
```

对旧实现（Phase 8 前的本地镜像）和新查表实现各跑 1,000,000 次 hex 解码/
帧编码，3 轮取最快，输出 ops/s 与倍数；计时前先逐字节比对两者输出。
2026-11-06 Apple clang 21 / Apple Silicon 的数字与口径见 `docs/10 §1.6`：
hex 解码 3.99×；经典 8 B 帧 1.10×；扩展 FD 64 B 帧在原生 `-O2` 下为
0.28×（旧循环被 host 自动向量化，Cortex-M4 无此路径）。这些是 **host
数字，不代表 MCU 周期**；补充的 `-fno-vectorize -fno-slp-vectorize`
标量口径为正收益，同样记录在 docs/10 §1.6。

## 9. FDCAN TX 槽位台账纯逻辑测试（Phase 24）

```sh
clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -I firmware/Source/Bsp \
  -o /tmp/can_tx_account_test \
  tests/host/can_tx_account_test.c firmware/Source/Bsp/can_tx_account.c
/tmp/can_tx_account_test
```

覆盖 `firmware/Source/Bsp/can_tx_account.c` 的 per-slot pending 台账语义：

- `mark`/`pending`：只保留 3 个硬件槽位（`0x7`），复位与 NULL 安全；
- **旧粘滞位被台账过滤**：没有 pending 的槽位即使 `TXBTO`/`TXBCF`
  置位也不计数；
- 同一 pending 槽位只计数一次，计数后清位；
- done/cancel 掩码独立，多槽位同回调；
- `take_all_cancel`（`C`/关通道 abort 路径）一次取走全部 pending。

该测试在 CI 中运行。真实 `can.c` 的 HAL 调用、`TXBCR` abort、中断/RTOS
互斥不在 host 覆盖内，原因与 HIL 判据见下。

## 10. 上板 HIL 清单（Phase 24–28，host 不可覆盖）

以下项目依赖 FDCAN 寄存器、NVIC/FreeRTOS 时序或 IWDG/`.noinit`，host
测试无法覆盖；每项给出判据：

1. **heap_min**：满负载 ≥10 min 后读 0x8A `heap_free/heap_min`，预期
   约 1552 B（≥1.5 KB），`heap_min` 不持续下降。
2. **稀疏发送 ACK 数 = 帧数**：ASCII 模式单帧、稀疏帧（>100 ms 间隔）、
   连续帧各发 N 帧，收到的 `\r` 必须恰好 N 个；批量 `0x82 completed`
   与实际完成数一致；`can_tx_account_underflow_count` 保持 0。
3. **DAR=1 仲裁失败是否触发 TCF**：双节点制造仲裁失败/ACK 错误，记录
   `IR.TCF` 与 `TXBCF`；无论 TCF 是否触发，每个失败帧必须恰好一次
   BEL/`0x82 dropped`（错误中断、50 ms tick、提交前结清三路兜底）。
4. **C→O 快速切换无旧帧**：TX FIFO 有在途帧时发 `C`，紧接着 `O` 并
   观察总线；旧帧不得进入新会话；被取消帧按 BEL/`0x82 dropped` 记账
   （批量模式在会话关闭时清零，属既有语义）。Phase 28 起还要覆盖
   “帧已从软件队列取走、尚未提交给硬件”的窗口：快速连续 C/O，旧帧
   出队前快照的代际与当前会话不符，必须在 HAL 锁内丢弃并计 dropped，
   不得在 `O` 之后上线。
5. **慢速输入与行超时**：ASCII 行按 ≥20 ms/字节发送仍能完成；停止
   >1 s 后残行被放弃，且 Phase 28 起超时后保持丢弃态直到下一个 CR：
   紧跟残行发送的 `C\r`/`V\r` 不执行，再发一次 `V\r` 正常。H1 帧按
   60 ms/字节慢速发送完整接收，任意间隙 >100 ms 丢弃半帧。
6. **连续 3 次软复位**：调试器强制连续 3 次 `Error_Handler()` 软复位，
   第 4 次启动应进入诊断停车（LEDRDY 慢闪、IWDG 被喂、不再复位）；
   另验证偶发 1 次软复位后正常运行 60 s，`device_info_soft_reset_streak()`
   清零，不会因历史 1 次误入安全模式。
7. **时钟失败停车**：让 `SystemClock_Config()` 持续失败（HSE 断开等），
   第 4 次应停车而不是无限复位；LED 可观察，调试器可读 `.noinit`。
8. **H1 超时重同步**：H1 帧跨 USB 包发送，中间停顿 >100 ms 后分别验证：
   (a) 恢复剩余 payload（含 `"C\r"`）→ 不执行命令；
   (b) 停顿后重传完整帧（帧头在停顿后的第一条 USB 消息）→ 帧解析；
   (c) 重传前夹一个在途 tail 字节 → 仍重同步；
   (d) 帧头后、长度字节前停顿，再发完整帧 → 帧解析；
   (e) 60 ms/字节慢帧仍完整；
   (f) 长度字节前停顿后发 ASCII 命令 → 记录协议歧义（最多 1 s/137 字节
       黑洞后恢复）。与 host 镜像结果对照。
9. **USB 端点地址 P1**：在 ADDRESSED/CONFIGURED 态发
   SET_FEATURE/CLEAR_FEATURE endpoint，`wIndex=0x0018/0x0009/0x00A2`
   等 → 设备 STALL、不重启、`pClassData` 不变、CDC 继续收发；合法
   endpoint 0x01/0x82 行为正常；USB fuzz 10 min 无 HardFault。
   Phase 29 起另验证 `wValue≠ENDPOINT_HALT` 的 SET/CLEAR_FEATURE →
   STALL（旧 CLEAR_FEATURE 不完成状态阶段，主机会超时）。
10. **CDC 类 OUT wLength（P0）**：主机发 `bmRequestType=0x21`、
    `wLength=0xFFFF` 的类 OUT 请求 → STALL、不重启、重新枚举正常、
    0x8A uptime 连续；随后合法 SET_LINE_CODING（wLength=7）成功。
11. **CPU 异常现场（Phase 28）**：用调试器制造异常：置
    `SCB->ICSR.NMIPENDSET`（NMI）、把 PC 指向非法地址（HardFault），
    或在 SHCSR 使能 MemManage/BusFault/UsageFault 后访问越权地址。
    复位后读 `.noinit` 的 `g_fault_record`：`magic == 0x464C5452`
    （"FLTR"）、`kind == 1`、`vector` 为对应 IPSR（2/3/4/5/6）、
    `cfsr/hfsr` 与 `pc/lr/psr/sp` 合理；0x8A `reset_cause` 显示
    software reset。连续注入第 4 次时应诊断停车（LEDRDY 慢闪、
    IWDG 被喂、不复位）。
12. **configASSERT 现场（Phase 28）**：在调试器中调用
    `vAssertCalled("test", 1)`（或临时注入一次内核断言）；复位后
    `g_fault_record.kind == 2`、`file/line` 指向断言点、`pc` 为返回
    地址、`vector == 0`（线程）或异常号；串口/枚举恢复正常。断言来自
    ISR 时 `vector != 0`，同样记录后复位。
13. **CRS 与 HSI48（Phase 28）**：USB 枚举后读 `CRS->CR`
    （CEN/AUTOTRIMEN=1）与 `CRS->CFGR`（SYNCSRC=USB、RELOAD=47999、
    FELIM=34）；插拔 USB 后 CRS->ISR 的 SOF 同步标志正常翻转，长时间
    运行后 `CRS->CR.TRIM` 不应长期贴边（0/63）。无 USB 时设备仍能
    以 HSI48 自身精度完成枚举（首次插入可能重试）。
14. **bMaxPower（Phase 28/29）**：`lsusb -v` / USB 描述符 dump 确认配置
    描述符 `bMaxPower = 250`（500 mA，单位 2 mA），`bmAttributes`
    仍为总线供电；CDC 中断通知端点 `bInterval = 16`（Phase 29 修正
    旧值 0，USB 2.0 §9.6.6 要求全速中断端点 1..255）。主机不再按
    100 mA 限流，带载（CAN 收发器 105–150 mA）枚举后不复位/不断链。
15. **H1 短帧（Phase 28）**：发标准帧头 + `length=2`、扩展帧头 +
    `length=4` 的 H1 帧（低于 ID+DLC 最小长度）→ 设备静默丢弃、不
    HardFault、后续合法 H1 帧和 ASCII 命令正常；host 用例
    `test_h1_short_frame`（`slcan_ascii_test.c`，链接真实 `slcan.c`）
    覆盖同一向量。`slcan_overflow_test.c` 的手写镜像只覆盖
    0xFE/0xFF 非法长度。
16. **ASCII 行超时判据（Phase 28）**：发半行（如 `"t123"`）后停 >1 s，
    再发 `"C\r"` → 无 ACK/BEL；随后再发 `"C\r"` → 正常 `\r`。
    与 host 的 `test_partial_line_idle_timeout`/`test_discard_idle_timeout`
    语义一致（超时后丢弃到 CR，不把残行或紧随其后的命令当新命令执行）。
    H1 模式下再验证复核修正：超时后发送扩展 8 字节帧（长度字节 0x0D）
    应正常解析，不被丢弃态当作行尾（host 用例
    `test_discard_h1_resync`）。
17. **USB-UART 透传（Phase 30）**：硬件先确认 OUT 排针改装——装
    R11/R12、拆 R9/R10，外部设备 TX→OUT_RXD、RX→OUT_TXD、共地；
    CN1 没有 3V3 引脚，外部串口设备必须单独供电。Linux 插上后应出现
    两个 `ttyACM*`；macOS 应出现两个 `/dev/cu.usbmodem*`（及对应
    `tty.usbmodem*`，没有 ttyACM）；Windows 10/11 通常自动出现两个
    COM 口；未装复合 INF 时两个都显示 “USB Serial Device (COMx)”，
    按 `&MI_00`/`&MI_02` 区分（显式命名用复合 INF）。打开第二个口
    （115200 8N1）与外部串口设备双向互通，同时第一个口 `V\r` / `O` /
    `C` 正常。串口助手改用 1 Mbps（以及 1200/300 等低波特率）后外部
    设备同步应跟随（`SET_LINE_CODING` + PRESC/BRR）；热插拔/重枚举后
    两个口恢复。主机持续写第二个口时应被 NAK 反压、`write()` 阻塞而
    `uart_tx_drop_count_mon` 不增长；主机暂停读取时只允许 UART→USB 方向
    丢字节（`uart_rx_drop_count_mon` 增长），`uart_error_count_mon` 记录
    ORE/FE/NE/PE，设备不重启；用示波器核对实际波特率误差。对两个批量
    端点做 SET_FEATURE/CLEAR_FEATURE(ENDPOINT_HALT)（Linux 打开接口时
    可能自动 clear_halt）：SET 之后 GET_STATUS 应报告 halted，固件不得
    在后台发送/收包时把 STALL 静默改回 VALID（重点：SLCAN IN 恰好有
    一个 64 字节整数倍传输、需要 ZLP 的路径）；CLEAR 之后 SLCAN 与
    UART 两个方向都应恢复，不能永久停发。若 HALT/suspend 恰好落在
    `ready()` 与写之间，`uart_bridge_defer_count` 增加、字节保留并在
    恢复后发出；`uart_bridge_drop_count` 只在 CDC2 重新配置时增加。
    总线挂起/恢复（主机睡眠或 `usb_suspend`）期间桥接任务不得向挂起的
    端点提交；恢复后允许先送出挂起期间已排队的 ≤256 B（UART 侧继续
    接收），超出部分按 `uart_rx_drop_count_mon` 丢字节。compat 构建
    还需用原版 cangaroo 连接，确认它选中的是 SLCAN 口（接口 0，
    `&MI_00`），而不是透传口；两个口共享 VID/PID/序列号，扫描型工具
    可能选错。复合枚举/两个 COM 口/INF 不在 host 覆盖内。

> **2026-12-28 实机补充**：合法端点 `0x81/0x01/0x84/0x02` 的
> SET/CLEAR_FEATURE(ENDPOINT_HALT)、背景收发期间保持 halted、CLEAR 后
> 恢复、64 B 响应的 ZLP，以及 `0x84/0x02` 在 sysfs runtime suspend
> （200 B 排队、512 B 溢出计数）已用 Linux raw usbfs 实测通过；非法端点
> 地址与 `wValue≠ENDPOINT_HALT` 未在实机执行——VMware Workstation USB
> 直通对未知端点 CLEAR_FEATURE 会崩溃（host 回归仍通过）；`bridge_defer`
> 竞态本轮未命中（0），`bridge_drop=0`。详见 §13 与 `docs/14 §9`。

## 11. USB class/core host 回归（Phase 25/27/29/30）

Phase 25 的 CDC 类 OUT wLength 修复、Phase 30 的 DataIn ZLP/HALT 策略
（同一个测试文件）：

```sh
clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -I tests/host/stubs \
  -I firmware/Source/Middlewares/ST/STM32_USB_Device_Library/Class/CDC/Inc \
  -I firmware/Source/Middlewares/ST/STM32_USB_Device_Library/Core/Inc \
  -I firmware/Source/Middlewares/ST/STM32_USB_Device_Library/Class/CDC/Src \
  -o /tmp/usbd_cdc_wlength_test tests/host/usbd_cdc_wlength_test.c
/tmp/usbd_cdc_wlength_test
```

覆盖：`wLength` 8/64/0xFFFF 在 arm EP0 前被 STALL、7 字节边界、
零长度/IN/标准请求不变、NULL 句柄；Phase 30 增加 DataIn 用例——
非整倍数传输正常完成（TxState 清 0）；整倍数且未 HALT 时发 ZLP；
整倍数且 HALT 时不发 ZLP、`total_length` 清零、TxState 保持到
CLEAR_FEATURE 恢复。修复前 halted 用例失败（ZLP 会把 TX 重新置
VALID）。这些是类层策略；HAL PCD 寄存器时序仍需上板，见 §10 第 9 项。

Phase 27 的端点地址修复：

```sh
clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -I tests/host/stubs \
  -I firmware/Source/Middlewares/ST/STM32_USB_Device_Library/Core/Inc \
  -o /tmp/usbd_epreq_test tests/host/usbd_epreq_test.c \
  firmware/Source/Middlewares/ST/STM32_USB_Device_Library/Core/Src/usbd_ctlreq.c
/tmp/usbd_epreq_test
```

覆盖：保留位 GET_STATUS/SET/CLEAR 被 STALL、合法端点行为不变、端点
8–15 的 SET/CLEAR_FEATURE 回 Request Error；修复前 UBSan 报
`index 34 out of bounds` 且 7 项失败。Phase 29 增加 `wValue≠
ENDPOINT_HALT` 的 SET/CLEAR_FEATURE 用例：两者都必须 STALL 且不发
状态阶段（旧 CLEAR_FEATURE 会挂起主机控制传输，SET_FEATURE 会静默
ACK）。HAL PCD 寄存器路径不在 host 覆盖内，见 §10 第 9 项。两个测试
都在 CI 中运行。

## 12. UART 环/复合描述符 host 回归（Phase 30）

UART 环形缓冲与 USART BRR 计算（纯逻辑，含 100000 次随机操作）：

```sh
clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -I firmware/Source/Bsp \
  -o /tmp/uart_ring_test tests/host/uart_ring_test.c \
  firmware/Source/Bsp/uart_ring.c
/tmp/uart_ring_test
```

双 CDC 复合配置描述符（141 B，2 个 IAD、4 个接口、6 个端点）：

```sh
clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -I firmware/Source/USB_Device/App \
  -o /tmp/usbd_cdc_composite_desc_test \
  tests/host/usbd_cdc_composite_desc_test.c \
  firmware/Source/USB_Device/App/usbd_cdc_composite_desc.c
/tmp/usbd_cdc_composite_desc_test
```

覆盖：FIFO/满环/回绕/非法参数/丢弃计数、120 MHz 下常见波特率的 BRR
与误差、全部 12 个 PRESC 分频档各有向量（1200/800/400/300/200/160/
130/110/50/20/10 baud 与 115200；8 Mbps 拒绝）、PRESC+BRR 的逆运算、
描述符逐字节长度链、IAD/接口/端点地址唯一性、other-speed 描述符与
device qualifier。复合 USB 的枚举、两个 COM 口、端点 CLEAR_FEATURE
状态恢复、UART 吞吐与流控不在 host 覆盖内，见 §10 第 17 项与 §13。

## 13. HIL 自动化脚本（Phase 31）

`tests/hil/juxi_hil.py` 直接驱动两块实物板（CN1 UART 交叉连接、CN2 CAN
互连、终端电阻两端各一，板子烧录当前构建的 product 固件，`pyserial`
可用）。Windows 上按注册表 `VID_xxxx&PID_xxxx&MI_00/MI_02` 的 `PortName`
区分 SLCAN 口与 UART 口；Linux/macOS 回退到 hwid/location 解析。

```bash
# 发现板子，打印 序列号 VID PID slcan口 uart口
python -I tests/hil/juxi_hil.py discover
python -I tests/hil/juxi_hil.py discover --kind compat

# 0x0B/0x8B + 0x0C/0x8C 双向验证（单板；v2 与 --proto 1 的 v1）
python -I tests/hil/juxi_hil.py uart-stats
python -I tools/juxi_canfd.py --port COM87 --proto 1 --uart-stats

# 身份与 IWDG 运行态（单板；按实际烧录变体选择）
python -I tests/hil/juxi_hil.py identity --kind product --iwdg 1
python -I tests/hil/juxi_hil.py identity --kind compat --iwdg 1
python -I tests/hil/juxi_hil.py identity --kind product --iwdg 0
python -I tests/hil/juxi_hil.py identity --kind compat --iwdg 0

# 双板 UART 透传（含 921600 持续 64 KiB、全字节、全双工、与 CAN 并发）
python -I tests/hil/juxi_hil.py uart-passthrough

# 双板 UART XON/XOFF 流控（反压、64 KiB 完整、丢弃/错误为 0、关闭后透明）
python -I tests/hil/juxi_hil.py uart-flow

# 双板 CAN 故障注入（只听无 ACK、速率失配 bus-off/恢复、坏批量记录）
python -I tests/hil/juxi_hil.py fault
```

2026-12-28 在 Windows 11 + 两块 Juxi 板上全部通过，结果汇总见
[`docs/14 §9`](../docs/14-模块上机Bring-up.md)。脚本会临时切换 CAN 模式、
波特率与 UART 流控并在结束时恢复 OFF_BUS；`uart-flow` 结束后恢复
`flow_control=none`。`identity` 只读 `V` 与 `0x8A`，不写任何配置。

烧录变体注意事项（Windows + ST 系统 DFU）：

- `compat` 与 `IWDG=0` 变体必须用显式 `BUILD_DIR` 构建，避免覆盖
  product 的 `firmware/build/`（命令见 [`docs/10 §1.4`](../docs/10-构建与量产配置.md)）。
- `dfu-util 0.11` 烧写不要带 `:leave`，烧完物理拔插 USB 再上电。
- Candlelight 2.5 HEX 需先 `arm-none-eabi-objcopy -I ihex -O binary` 转
  raw bin 再烧；Windows 上验证枚举（`1d50:606f`、`CAN FD Interface` 与
  `Firmware Update Interface`）；Ubuntu 22.04 guest（kernel 6.8 `gs_usb`
  → `can0`）已实测经典 CAN 500 kbps 标准/扩展帧与 CAN FD 500 kbps/2 Mbps
  64 B BRS 双向一致（另一侧为 product 板的 ASCII/binary CAN）。配置 FD
  时先在 down 状态设置 `ip link set can0 type can bitrate 500000 dbitrate
  2000000 fd on` 再 up；若从经典模式切换后异常，重载 `gs_usb` 后重配。

仍未覆盖的实机项目（2026-12-28 更新）：USB 合法端点 HALT/CLEAR 与
suspend/resume 已用 Linux raw usbfs 手动验证（结果见 `docs/14 §9`），
但 `juxi_hil.py` 尚未自动化，且非法端点地址 / `wValue≠ENDPOINT_HALT`
请求错误未实机执行（host 回归通过；VMware USB 直通对未知端点
CLEAR_FEATURE 会崩溃，需物理 Linux 主机）；`bridge_defer` 竞态未命中。
仍待测：M1 只听模式第三节点收帧、短路/掉电故障注入、72 小时长稳、
低波特率精度。
