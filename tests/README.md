# Host 侧测试

不需要 ARM 工具链，用本机 clang 验证纯逻辑/状态机的边界安全。所有 C 测试均以
AddressSanitizer + UndefinedBehaviorSanitizer 运行，期望最后一行输出 `PASS`。

## 1. SLCAN USB RX 状态机（ASCII 路径 + 批量模式进入探测）

```sh
clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -o /tmp/slcan_test tests/host/slcan_overflow_test.c
/tmp/slcan_test
```

覆盖：短有效行、139 字节边界行、超长 ASCII 行、增强模式 0xFE/0xFF 长度字节、
丢弃后恢复、`0x55 0x00` 进入批量模式探测（仅 H1）、100000 次随机 fuzz。

该文件是 `firmware/Source/USB_Device/App/usbd_cdc_if.c` 中 ASCII 分发逻辑的
逐行镜像；固件解析器改动时必须同步。

## 2. 二进制批量协议编解码（slcan_bin）

```sh
clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -I firmware/Source/App \
  -o /tmp/slcan_bin_test \
  tests/host/slcan_bin_test.c firmware/Source/App/slcan_bin.c
/tmp/slcan_bin_test
```

覆盖：

- TX 批次编解码往返：经典/FD、标准/扩展 ID、BRS/ESI、RTR、可选 timestamp。
  因 `MAX_BATCH = 4`，6 种帧型拆成两批（4 + 2）。
- 容量边界：0..N-1 字节输出缓冲均返回 `SLCAN_BIN_ERR_CAPACITY`，且不越界写。
- 畸形输入：magic/type/count、截断、尾随字节、保留 flags、ID/DLC 越界、缺失 timestamp。
- RX 上报：固定 timestamp 字段、RTR 无数据、TS 位在 RX 中被拒绝。
- 统计查询/响应：26 字节线格式往返。
- TX 完成统计 `0x82`（completed/dropped）与错误记录 `0x84`。
- 负错误码 -> `0x84` u8 错误码映射。
- 16 位硬件时间戳扩展：同 epoch、已处理回绕、TSW pending 的两种分支。
- 随机 fuzz：解码器 100000 次畸形输入 + 合法帧往返 100000 次。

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

- 逐字节喂入 TX 批次（4 帧，105 B）与 RX 记录；跨任意分片的累积。
- 单条流中的 enter / stats / TX batch / exit 多记录顺序。
- 畸形 magic（静默扫描）、type、count、flags、DLC；出错字节本身是 magic 时的立即重同步。
- 半帧停滞后的 `slcan_bulk_reset()` 恢复。
- 最大线长：4 × FD 64B + timestamp = 299 B，正好等于 `SLCAN_BULK_BUF_SIZE`。
- 随机字节流 fuzz 100000 次 + 合法记录流 fuzz 2000 条流。

注意：状态机缓冲与 `bulk_tx_frames[]` 必须放静态存储，不能放 512 B 的
`usbrxTask` 栈（见 `usbd_cdc_if.c` 注释）。

## 4. Python 主机工具（不需要硬件）

```sh
python3 tools/juxi_canfd.py --self-test
```

覆盖：TX/RX 编解码往返、逐字节分片、垃圾前缀失步恢复、固定记录序列
（enter/exit/stats/tx_done/error/stats）、畸形 count 恢复，以及
FakeSerial + LoopbackDevice 的 enter → TX → tx_done → stats → exit 端到端回路。
只依赖标准库，不需要 pyserial。
