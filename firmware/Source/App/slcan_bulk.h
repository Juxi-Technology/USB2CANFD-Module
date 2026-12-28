#ifndef _SLCAN_BULK_H
#define _SLCAN_BULK_H

#ifdef __cplusplus
extern "C"
{
#endif

#include <stddef.h>
#include <stdint.h>

#include "slcan_bin.h"

/*
 * slcan_bulk: 二进制批量模式的接收状态机（Phase 2 / Phase 3）
 *
 * 纯逻辑，不依赖 STM32 HAL / FreeRTOS。调用方逐字节喂入 USB CDC 数据，
 * 状态机按 slcan_bin.h 的线格式累积一条完整记录，并处理：
 *   - 0x55 0x00 [+version...] 进入批量模式（ENTER）
 *   - 0x55 0x7F [+crc] 退出批量模式（EXIT）
 *   - 0x55 0x01 / 0x55 0x02 批量 TX / RX 记录（RECORD_READY）
 *   - 0x55 0x03 统计查询（RECORD_READY）
 *   - 0x55 0x05 / 0x06 自动波特率 / 过滤器请求（RECORD_READY）
 *   - 0x55 0x08 总线统计查询（RECORD_READY）
 *   - 0x55 0x09 时间同步请求（RECORD_READY）
 *   - 0x55 0x0A 设备信息查询（RECORD_READY）
 *   - 0x55 0x0B UART 透传统计查询（RECORD_READY）
 *   - 0x55 0x0C UART 流控配置（RECORD_READY）
 *   - 0x55 0x87 错误事件确认（RECORD_READY，固件接受并忽略）
 *   - 畸形 magic/type/count/flags/dlc/长度/CRC（ERROR + 自动重新扫描 magic）
 *
 * 0x07 是设备 -> 主机的异步错误事件，主机不应发送；本状态机不接收。
 * 0x84 是设备 -> 主机的错误响应，同样不在接收方向。
 *
 * v1/v2 由 slcan_bulk_set_proto() 选择：v1 不校验/不累积 CRC；v2 在每条
 * 记录末尾累积 2 字节 CRC16（LE）并校验，失败时记录 crc_errors 并返回
 * ERROR（code = SLCAN_BIN_ERRC_CRC）。
 *
 * 记录访问器返回内部静态缓冲，内容在下一次 slcan_bulk_feed() 之前有效。
 * 状态机本身不分配内存，缓冲固定为 SLCAN_BULK_BUF_SIZE（v2 最坏 301 B）。
 */

typedef enum
{
    SLCAN_BULK_EVT_NONE = 0,
    SLCAN_BULK_EVT_RECORD_READY,
    SLCAN_BULK_EVT_ERROR,
    SLCAN_BULK_EVT_ENTER,
    SLCAN_BULK_EVT_EXIT
} slcan_bulk_event_t;

/*
 * 最坏线长：0x55 + type + count + MAX_BATCH 条 (flags+dlc+id+timestamp+64B)
 * + v2 CRC = 3 + 4 * 74 + 2 = 301 B。
 */
#define SLCAN_BULK_BUF_SIZE \
    (3U + SLCAN_BIN_MAX_BATCH * (6U + 4U + SLCAN_BIN_MAX_DATA) + \
     SLCAN_BIN_CRC_LEN)

/* 复位状态机与错误码；保留当前协议版本（默认 v1）。 */
void slcan_bulk_init(void);

/* 选择协议版本（SLCAN_BIN_PROTO_V1 / V2）并复位状态机。 */
void slcan_bulk_set_proto(uint8_t proto);
uint8_t slcan_bulk_get_proto(void);

/* 累计 CRC 校验失败次数（含协商阶段，见 slcan_bulk_note_crc_error）。 */
uint32_t slcan_bulk_crc_error_count(void);

/* 由 USB 协商层记录一次 CRC 失败（进入记录在 bulk 状态机之外解析）。 */
void slcan_bulk_note_crc_error(void);

/*
 * 逐字节喂入。返回事件：
 *   NONE          还需要更多字节
 *   RECORD_READY  内部缓冲已有一条完整记录（TX/RX 批次、统计查询、
 *                 自动波特率或过滤器请求）
 *   ERROR         记录畸形；状态机已复位并重新扫描 magic
 *   ENTER / EXIT  收到进入/退出控制记录
 */
slcan_bulk_event_t slcan_bulk_feed(uint8_t b);

/* 丢弃当前半帧（不动模式），用于失步超时。 */
void slcan_bulk_reset(void);

/* 当前是否有未完成的半帧。 */
int slcan_bulk_has_partial(void);

/* 最近一条完整记录的内部指针/长度/type；无完整记录时长度为 0。 */
const uint8_t *slcan_bulk_record_ptr(void);
size_t slcan_bulk_record_length(void);
uint8_t slcan_bulk_record_type(void);

/*
 * 复制最近一条完整记录到 out。容量不足或没有记录返回 0，否则返回长度。
 */
size_t slcan_bulk_get_record(uint8_t *out, size_t cap);

/* 最近一次 ERROR 的 u8 错误码（SLCAN_BIN_ERRC_*）；无错误返回 0。 */
uint8_t slcan_bulk_last_error(void);

#ifdef __cplusplus
}
#endif

#endif /* _SLCAN_BULK_H */
