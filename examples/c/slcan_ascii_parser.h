/*
 * slcan_ascii_parser: 可移植 ASCII SLCAN 行解析器（C99）
 *
 * 输入：设备 -> 主机的字节流（USB CDC / UART / 管道均可）。
 * 输出：每解析出一帧调用一次 on_frame 回调。
 *
 * 支持 t/T/r/R/d/D/b/B：
 *   - 标准 ID 3 位十六进制，扩展 ID 8 位；
 *   - DLC 字符 0..F 按 CAN FD 码表映射为 0..64 字节；
 *   - RTR 帧不携带数据字节；
 *   - 行尾只认 CR（0x0D），LF 被忽略；
 *   - 单独的 CR 计为 TX 完成 ACK，BEL（0x07）计为错误响应；
 *   - 非帧行（例如 V 版本字符串）计入 texts，不当作错误。
 *
 * 不依赖 HAL / FreeRTOS / 动态内存；不是线程安全的，调用者负责串行化。
 */

#ifndef SLCAN_ASCII_PARSER_H
#define SLCAN_ASCII_PARSER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SLCAN_ASCII_MAX_DATA 64u
/* 最大合法行：1 头 + 8 ID + 1 DLC + 128 数据 = 138 B，再留余量。 */
#define SLCAN_ASCII_LINE_MAX 160u

typedef struct
{
    uint32_t id;
    uint8_t ext;  /* 1 = 扩展 29 位 ID */
    uint8_t fd;   /* 1 = CAN FD */
    uint8_t brs;  /* 1 = FD 数据段波特率切换 */
    uint8_t rtr;  /* 1 = 远程帧 */
    uint8_t dlc;  /* DLC 码 0..15，不是字节数 */
    uint8_t len;  /* 实际数据字节数 0..64 */
    uint8_t data[SLCAN_ASCII_MAX_DATA];
} slcan_ascii_frame_t;

typedef void (*slcan_ascii_frame_cb)(const slcan_ascii_frame_t *frame,
                                     void *user);

typedef struct
{
    slcan_ascii_frame_cb on_frame;
    void *user;
} slcan_ascii_callbacks_t;

typedef struct
{
    uint8_t line[SLCAN_ASCII_LINE_MAX];
    size_t line_len;
    uint8_t discarding;   /* 行超长后丢弃到下一个 CR */
    uint32_t frames;      /* 成功解析的帧数 */
    uint32_t acks;        /* 单独的 CR 数（TX 完成） */
    uint32_t errors;      /* BEL 或畸形帧行数 */
    uint32_t texts;       /* 非帧行数（例如版本字符串） */
    uint32_t overflows;   /* 超长行数 */
    slcan_ascii_callbacks_t cb;
} slcan_ascii_parser_t;

/* 初始化；cb 可以为 NULL（只计数，不回调）。 */
void slcan_ascii_parser_init(slcan_ascii_parser_t *parser,
                             const slcan_ascii_callbacks_t *cb);

/* 清空行缓冲与计数器，保留回调。 */
void slcan_ascii_parser_reset(slcan_ascii_parser_t *parser);

/* 喂入任意长度的字节流；可以跨调用分片。 */
void slcan_ascii_parser_feed(slcan_ascii_parser_t *parser,
                             const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* SLCAN_ASCII_PARSER_H */
