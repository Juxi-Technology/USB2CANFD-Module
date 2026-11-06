# C 版 ASCII SLCAN 行解析器

`slcan_ascii_parser.c/.h` 是一个 **C99、无 HAL/OS/动态内存依赖** 的
设备→主机 ASCII SLCAN 行解析器。适合嵌入到 MCU 主机、Linux 网关、
测试夹具或任何能按字节读取串口的程序。

## 1. 它解析什么

设备→主机的 ASCII 帧：

| 帧头 | 含义 | ID 位宽 | 数据 |
|---|---|---|---|
| `t` / `T` | 经典数据帧，标准/扩展 | 3 / 8 位十六进制 | 0..8 B |
| `r` / `R` | 经典远程帧，标准/扩展 | 3 / 8 | 无 |
| `d` / `D` | CAN FD 数据帧，无 BRS，标准/扩展 | 3 / 8 | DLC 码映射，最多 64 B |
| `b` / `B` | CAN FD 数据帧，BRS，标准/扩展 | 3 / 8 | 同上 |

行尾只认 `\r`（CR）。解析器还处理：

- 单独的 `\r` → `acks++`（固件的 TX 完成响应）；
- `\a`（BEL，0x07）→ `errors++`；
- 非帧行（典型是 `V` 的版本字符串）→ `texts++`，不当作错误；
- 超长行 → 丢弃到下一个 CR，`overflows++`；
- LF 被忽略，方便处理带 `\n` 的工具输出。

DLC 码映射与固件 `slcan.c:hal_dlc_code_to_bytes()` 一致：

```
0..8 -> 0..8, 9 -> 12, A -> 16, B -> 20, C -> 24, D -> 32, E -> 48, F -> 64
```

注意：`frame.dlc` 是 **DLC 码**（0..15），`frame.len` 才是数据字节数。
标准帧 ID 上限 `0x7FF`、扩展帧上限 `0x1FFFFFFF`；经典帧 DLC 大于 8 会被
判为畸形行。

## 2. 编译与自测

```sh
cc -std=c99 -Wall -Wextra -Werror -DSLCAN_EXAMPLE_MAIN \
  examples/c/slcan_ascii_parser.c -o /tmp/slcan_ascii_parser
/tmp/slcan_ascii_parser
```

期望输出：

```
PASS
```

自测逐字节喂入以下内容：标准/扩展经典帧、FD DLC 9（12 B）、FD+BRS、
标准/扩展 RTR、版本文本行、坏 DLC、截断行、单独 CR、BEL、超长行。
不需要任何硬件。

## 3. 嵌入方法

```c
#include "slcan_ascii_parser.h"

static void on_frame(const slcan_ascii_frame_t *frame, void *user)
{
    /* 在调用者上下文同步执行；需要跨线程/中断保留时请复制 frame。 */
    (void)user;
    printf("id=0x%X dlc=%u len=%u\n",
           (unsigned)frame->id, (unsigned)frame->dlc, (unsigned)frame->len);
}

static slcan_ascii_parser_t parser;

void app_init(void)
{
    slcan_ascii_callbacks_t cb = { .on_frame = on_frame, .user = NULL };
    slcan_ascii_parser_init(&parser, &cb);
}

/* 串口/USB 收到任意长度数据后调用；可分片、可跨包。 */
void app_on_bytes(const uint8_t *data, size_t len)
{
    slcan_ascii_parser_feed(&parser, data, len);
}
```

要点：

- **不要**在回调里做阻塞操作；回调在 `slcan_ascii_parser_feed()` 的调用
  上下文执行。
- `slcan_ascii_parser_t` 约 200 B（行缓冲 160 B + 计数器），可静态分配。
- 解析器不是线程安全的。多线程/中断与任务共享时，用队列把字节串行化，
  或在外层加锁。
- 行缓冲上限 `SLCAN_ASCII_LINE_MAX = 160`，覆盖最大合法行
  `1 + 8 + 1 + 128 = 138` B。超长行会被丢弃并计入 `overflows`。
- `texts` 用于忽略 `V` 版本字符串之类的非帧文本；如果设备处于增强模式
  （`H1`）或二进制批量模式，输出的不是 ASCII 行，不能喂给本解析器。

## 4. 与固件的对应关系

| 本解析器 | 固件 |
|---|---|
| 帧头 `t/T/r/R/d/D/b/B` | `firmware/Source/App/slcan.c:35-140` |
| DLC 码表 | `firmware/Source/App/slcan.c:874-913` |
| CR 行尾、BEL 错误 | `firmware/Source/USB_Device/App/usbd_cdc_if.c:988-1014` |
| TX 完成 `\r` | `firmware/Source/Bsp/can.c:1576-1606` |
| 增强模式 `0x80+cmd` | 本解析器不支持；见 `docs/08` 第 3 节 |
| 二进制批量 `0x55 ...` | 本解析器不支持；见 `examples/python/bulk_binary_min.py` |

## 5. 限制

- 只解析设备→主机 ASCII 行，不解析主机→设备命令，也不做 SLCAN 编码。
- 不校验帧内容（数据字节按十六进制解析）；只校验长度、ID 范围、DLC 规则。
- ASCII 不携带时间戳、ESI 或错误帧；需要这些信息请使用二进制批量模式。
- 如果设备停在批量模式，ASCII 行会被固件当作批量记录消费；先退出批量模式
  （`55 7F`，v2 带 CRC）或重新插拔。
