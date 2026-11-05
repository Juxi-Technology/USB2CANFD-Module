# Host 侧测试

不需要 ARM 工具链，用本机 clang 验证纯逻辑/状态机的边界安全。所有测试均以
AddressSanitizer + UndefinedBehaviorSanitizer 运行，期望最后一行输出 `PASS`。

## 1. SLCAN USB RX 状态机

```sh
clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -o /tmp/slcan_test tests/host/slcan_overflow_test.c
/tmp/slcan_test
```

覆盖：短有效行、139 字节边界行、超长 ASCII 行、增强模式 0xFE/0xFF 长度字节、
丢弃后恢复、100000 次随机 fuzz。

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
- 容量边界：0..N-1 字节输出缓冲均返回 `SLCAN_BIN_ERR_CAPACITY`，且不越界写。
- 畸形输入：magic/type/count、截断、尾随字节、保留 flags、ID/DLC 越界、缺失 timestamp。
- RX 上报：固定 timestamp 字段、RTR 无数据、TS 位在 RX 中被拒绝。
- 统计查询/响应：26 字节线格式往返。
- 随机 fuzz：解码器 100000 次畸形输入 + 合法帧往返 100000 次。
