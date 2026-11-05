# Host 侧测试

不需要 ARM 工具链，用本机 clang 验证 SLCAN 接收状态机的边界安全。

```sh
clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -o /tmp/slcan_test tests/host/slcan_overflow_test.c
/tmp/slcan_test
```

覆盖：短有效行、139 字节边界行、超长 ASCII 行、增强模式 0xFE/0xFF 长度字节、
丢弃后恢复、100000 次随机 fuzz。期望输出 `PASS`（ASan/UBSan 无报错）。
