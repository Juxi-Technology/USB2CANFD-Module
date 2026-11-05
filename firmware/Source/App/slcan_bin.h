#ifndef _SLCAN_BIN_H
#define _SLCAN_BIN_H

#ifdef __cplusplus
extern "C"
{
#endif

#include <stddef.h>
#include <stdint.h>

/*
 * slcan_bin: 紧凑二进制批量协议（Phase 1 骨架）
 *
 * 本模块只做编解码，不依赖 STM32 HAL / FreeRTOS，可在 host 上编译测试。
 * 所有多字节整数均为小端序（LE）。
 *
 * 通用帧头：
 *   [0] magic = 0x55
 *   [1] type
 *   [2] count          （仅 0x01 / 0x02 批次类型有）
 *
 * 0x01 批量 TX 请求（主机 -> 设备）：
 *   count 取值 1..SLCAN_BIN_MAX_BATCH
 *   每条记录：
 *     flags     u8
 *     dlc       u8      —— FDCAN DLC 码 0..15；经典帧 0..8
 *     id        u32 LE  —— 标准帧 11 位，扩展帧 29 位
 *     timestamp u32 LE  —— 仅当 flags 置 TS 位时存在
 *     data      N 字节  —— N 由 dlc 映射；RTR 帧 N = 0
 *
 * 0x02 RX 上报（设备 -> 主机）：
 *   count 取值 1..SLCAN_BIN_MAX_BATCH（Phase 1 编码器固定写 1）
 *   每条记录：
 *     flags     u8      —— TS 位保留且必须为 0
 *     dlc       u8
 *     id        u32 LE
 *     timestamp u32 LE  —— 无条件存在，由调用方提供
 *     data      N 字节
 *
 * 0x03 统计查询（主机 -> 设备）：0x55 0x03，无负载。
 * 0x83 统计响应（设备 -> 主机）：0x55 0x83 后接 6 个 u32 LE：
 *   tx_frames, rx_frames, rx_pool_drop, rx_enqueue_drop, rx_fifo_lost,
 *   bus_off_count。
 *
 * flags 位定义：
 *   bit0 EXT   扩展 29 位 ID；0 表示标准 11 位 ID
 *   bit1 FD    CAN FD 帧
 *   bit2 BRS   数据段波特率切换（必须同时置 FD）
 *   bit3 RTR   远程帧（经典 CAN 专用；与 FD 互斥）
 *   bit4 ESI   错误状态指示（FD 专用；普通帧能携带的 "error" 状态。
 *              真正的 CAN 错误帧不通过 FDCAN RX FIFO 交付，本版本不编码）
 *   bit5 TS    TX 记录携带 timestamp（仅 0x01 批次有效）
 *   bit6..7    保留，必须为 0
 *
 * 设计约束：
 *   - RTR 帧只保留 dlc，不携带数据字节。
 *   - 本阶段不定义 CRC；USB/CDC 链路层已有 CRC，重传与完整性由上层策略
 *     在 Phase 2 评估。
 */

#define SLCAN_BIN_MAGIC 0x55U

#define SLCAN_BIN_TYPE_TX_BATCH 0x01U
#define SLCAN_BIN_TYPE_RX_REPORT 0x02U
#define SLCAN_BIN_TYPE_STATS_QUERY 0x03U
#define SLCAN_BIN_TYPE_STATS_RESPONSE 0x83U

#define SLCAN_BIN_FLAG_EXT 0x01U
#define SLCAN_BIN_FLAG_FD 0x02U
#define SLCAN_BIN_FLAG_BRS 0x04U
#define SLCAN_BIN_FLAG_RTR 0x08U
#define SLCAN_BIN_FLAG_ESI 0x10U
#define SLCAN_BIN_FLAG_TS 0x20U
#define SLCAN_BIN_FLAG_RESERVED 0xC0U

#define SLCAN_BIN_MAX_DATA 64U

/*
 * 单批最多 8 条：最坏线长 3 + 8*(6+4+64) = 595 B，便于用一块 ~640 B 的
 * 静态/堆缓冲承接；更大的写入由主机拆成多批。编解码数组本身约 8*76 B，
 * 集成时不要放在 512 B 的 USB 任务栈上。
 */
#define SLCAN_BIN_MAX_BATCH 8U

/* 返回值：>= 0 为编码长度或解码记录数，< 0 为错误码 */
#define SLCAN_BIN_OK 0
#define SLCAN_BIN_ERR_ARG (-1)
#define SLCAN_BIN_ERR_MAGIC (-2)
#define SLCAN_BIN_ERR_TYPE (-3)
#define SLCAN_BIN_ERR_COUNT (-4)
#define SLCAN_BIN_ERR_TRUNCATED (-5)
#define SLCAN_BIN_ERR_FLAGS (-6)
#define SLCAN_BIN_ERR_ID (-7)
#define SLCAN_BIN_ERR_DLC (-8)
#define SLCAN_BIN_ERR_CAPACITY (-9)
#define SLCAN_BIN_ERR_TRAILING (-10)

typedef struct
{
    uint8_t flags;
    uint8_t dlc;               /* FDCAN DLC 码，不是字节数 */
    uint32_t id;
    uint32_t timestamp;        /* TX：仅 TS 位置位时编码；RX：总是编码 */
    uint8_t data[SLCAN_BIN_MAX_DATA];
} slcan_bin_frame_t;

typedef struct
{
    uint32_t tx_frames;
    uint32_t rx_frames;
    uint32_t rx_pool_drop;
    uint32_t rx_enqueue_drop;
    uint32_t rx_fifo_lost;
    uint32_t bus_off_count;
} slcan_bin_stats_t;

/*
 * 编码一个完整的 TX 批次（0x55 0x01 count + N 条记录）。
 * frames[i].data 只读取 payload 长度字节；RTR 帧不读取 data。
 * 返回编码总长度，容量不足返回 SLCAN_BIN_ERR_CAPACITY。
 */
int32_t slcan_bin_encode_tx_batch(uint8_t *out, size_t out_cap,
                                  const slcan_bin_frame_t *frames,
                                  uint8_t count);

/*
 * 解码一个 TX 批次。frames 由调用方提供，最多写入 max_frames 条。
 * 返回记录数；格式错误返回负错误码。会校验输入长度必须恰好等于记录总长。
 */
int32_t slcan_bin_decode_tx_batch(const uint8_t *in, size_t in_len,
                                  slcan_bin_frame_t *frames,
                                  size_t max_frames);

/*
 * 编码一个完整的 RX 上报（count = 1）。timestamp 无条件写入。
 * flags 中的 TS 位在 RX 记录里非法。
 * 返回编码总长度，容量不足返回 SLCAN_BIN_ERR_CAPACITY。
 */
int32_t slcan_bin_encode_rx_record(uint8_t *out, size_t out_cap,
                                   const slcan_bin_frame_t *frame);

/*
 * 解码一个 RX 上报（支持 count > 1，便于未来批量上报）。
 * 返回记录数，错误码语义同 slcan_bin_decode_tx_batch。
 */
int32_t slcan_bin_decode_rx_report(const uint8_t *in, size_t in_len,
                                   slcan_bin_frame_t *frames,
                                   size_t max_frames);

/* 编码统计响应（0x55 0x83 + 6 个 u32 LE）。返回总长度或负错误码。 */
int32_t slcan_bin_encode_stats(uint8_t *out, size_t out_cap,
                               const slcan_bin_stats_t *stats);

/* 解码统计响应，要求输入长度恰好为 26 字节。成功返回 SLCAN_BIN_OK。 */
int32_t slcan_bin_decode_stats_response(const uint8_t *in, size_t in_len,
                                        slcan_bin_stats_t *stats);

/* 校验统计查询（0x55 0x03）。成功返回 SLCAN_BIN_OK。 */
int32_t slcan_bin_decode_stats_request(const uint8_t *in, size_t in_len);

/*
 * 由 flags/dlc 计算数据字节数（不含 flags/dlc/id/timestamp）。
 * 非法组合返回负错误码；RTR 帧返回 0。
 */
int32_t slcan_bin_payload_len(uint8_t flags, uint8_t dlc);

#ifdef __cplusplus
}
#endif

#endif /* _SLCAN_BIN_H */
