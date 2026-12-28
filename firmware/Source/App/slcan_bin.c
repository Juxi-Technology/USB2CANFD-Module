//
// slcan_bin: 紧凑二进制批量协议编解码（纯逻辑，无硬件依赖）
//
// 线格式与 flags 定义见 slcan_bin.h 顶部注释。
// v2 在每条记录末尾追加 CRC-16/CCITT-FALSE（LE），覆盖 magic..payload。
//

#include "slcan_bin.h"

#include <string.h>

// FDCAN DLC 码 -> 数据字节数
static const uint8_t slcan_bin_dlc_bytes[16] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64};

// CRC-16/CCITT-FALSE 半字节查表（poly 0x1021，init 0xFFFF，不反射）
static const uint16_t slcan_bin_crc16_nibble[16] = {
    0x0000U, 0x1021U, 0x2042U, 0x3063U, 0x4084U, 0x50A5U, 0x60C6U, 0x70E7U,
    0x8108U, 0x9129U, 0xA14AU, 0xB16BU, 0xC18CU, 0xD1ADU, 0xE1CEU, 0xF1EFU};

// 自动波特率候选表：索引与 SLCAN S 索引一致
const uint32_t slcan_bin_autobaud_rates[SLCAN_BIN_AUTOBAUD_RATE_COUNT] = {
    10000U, 20000U, 50000U, 100000U, 125000U, 250000U, 500000U, 800000U,
    1000000U};

static uint16_t slcan_bin_crc16_update(uint16_t crc, uint8_t byte)
{
    crc ^= (uint16_t)byte << 8;
    crc = (uint16_t)((crc << 4) ^
                     slcan_bin_crc16_nibble[(crc >> 12) & 0x0FU]);
    crc = (uint16_t)((crc << 4) ^
                     slcan_bin_crc16_nibble[(crc >> 12) & 0x0FU]);
    return crc;
}

uint16_t slcan_bin_crc16_ccitt_false(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFU;

    if (data == NULL)
        return crc;

    for (size_t i = 0; i < len; i++)
        crc = slcan_bin_crc16_update(crc, data[i]);

    return crc;
}

static int slcan_bin_proto_valid(uint8_t proto)
{
    return (proto == SLCAN_BIN_PROTO_V1) || (proto == SLCAN_BIN_PROTO_V2);
}

static size_t slcan_bin_proto_crc_len(uint8_t proto)
{
    return (proto == SLCAN_BIN_PROTO_V2) ? SLCAN_BIN_CRC_LEN : 0U;
}

// 追加 CRC（v2）并返回新长度；v1 原样返回。调用方已预留 crc_len。
static int32_t slcan_bin_append_crc(uint8_t *out, size_t out_cap,
                                    size_t offset, uint8_t proto)
{
    if (proto == SLCAN_BIN_PROTO_V1)
        return (int32_t)offset;

    if (offset + SLCAN_BIN_CRC_LEN > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    uint16_t crc = slcan_bin_crc16_ccitt_false(out, offset);
    out[offset++] = (uint8_t)(crc & 0xFFU);
    out[offset++] = (uint8_t)(crc >> 8);

    return (int32_t)offset;
}

static int32_t slcan_bin_verify_crc(const uint8_t *in, size_t in_len,
                                    uint8_t proto)
{
    if (proto == SLCAN_BIN_PROTO_V1)
        return SLCAN_BIN_OK;

    if (in_len < SLCAN_BIN_CRC_LEN)
        return SLCAN_BIN_ERR_TRUNCATED;

    uint16_t expected = (uint16_t)in[in_len - 2U] |
                        ((uint16_t)in[in_len - 1U] << 8);
    uint16_t actual = slcan_bin_crc16_ccitt_false(in, in_len - 2U);

    return (expected == actual) ? SLCAN_BIN_OK : SLCAN_BIN_ERR_CRC;
}

static void slcan_bin_put_u32_le(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)(value & 0xFFU);
    out[1] = (uint8_t)((value >> 8) & 0xFFU);
    out[2] = (uint8_t)((value >> 16) & 0xFFU);
    out[3] = (uint8_t)((value >> 24) & 0xFFU);
}

static uint32_t slcan_bin_get_u32_le(const uint8_t *in)
{
    return (uint32_t)in[0] |
           ((uint32_t)in[1] << 8) |
           ((uint32_t)in[2] << 16) |
           ((uint32_t)in[3] << 24);
}

static void slcan_bin_put_u16_le(uint8_t *out, uint16_t value)
{
    out[0] = (uint8_t)(value & 0xFFU);
    out[1] = (uint8_t)(value >> 8);
}

static uint16_t slcan_bin_get_u16_le(const uint8_t *in)
{
    return (uint16_t)((uint16_t)in[0] | ((uint16_t)in[1] << 8));
}

// 只校验 flags 与 dlc，不校验 ID
static int32_t slcan_bin_validate_flags_dlc(uint8_t flags, uint8_t dlc)
{
    if ((flags & SLCAN_BIN_FLAG_RESERVED) != 0U)
        return SLCAN_BIN_ERR_FLAGS;

    // FD 没有远程帧
    if (((flags & SLCAN_BIN_FLAG_RTR) != 0U) &&
        ((flags & SLCAN_BIN_FLAG_FD) != 0U))
        return SLCAN_BIN_ERR_FLAGS;

    // BRS / ESI 只在 FD 帧中有效
    if (((flags & SLCAN_BIN_FLAG_BRS) != 0U) &&
        ((flags & SLCAN_BIN_FLAG_FD) == 0U))
        return SLCAN_BIN_ERR_FLAGS;
    if (((flags & SLCAN_BIN_FLAG_ESI) != 0U) &&
        ((flags & SLCAN_BIN_FLAG_FD) == 0U))
        return SLCAN_BIN_ERR_FLAGS;

    if (dlc > 0x0FU)
        return SLCAN_BIN_ERR_DLC;

    // 经典 CAN 最大 DLC 码为 8；FD 允许 0..15
    if (((flags & SLCAN_BIN_FLAG_FD) == 0U) && (dlc > 0x08U))
        return SLCAN_BIN_ERR_DLC;

    return SLCAN_BIN_OK;
}

static int32_t slcan_bin_validate_frame(uint8_t flags, uint8_t dlc,
                                        uint32_t id, int is_rx)
{
    int32_t rc = slcan_bin_validate_flags_dlc(flags, dlc);
    if (rc < 0)
        return rc;

    // TS 位只在 TX 记录中有效；RX 记录无条件携带 timestamp
    if (is_rx && ((flags & SLCAN_BIN_FLAG_TS) != 0U))
        return SLCAN_BIN_ERR_FLAGS;

    if ((flags & SLCAN_BIN_FLAG_EXT) != 0U)
    {
        if (id > 0x1FFFFFFFU)
            return SLCAN_BIN_ERR_ID;
    }
    else
    {
        if (id > 0x7FFU)
            return SLCAN_BIN_ERR_ID;
    }

    return SLCAN_BIN_OK;
}

int32_t slcan_bin_payload_len(uint8_t flags, uint8_t dlc)
{
    int32_t rc = slcan_bin_validate_flags_dlc(flags, dlc);
    if (rc < 0)
        return rc;

    if ((flags & SLCAN_BIN_FLAG_RTR) != 0U)
        return 0;

    return (int32_t)slcan_bin_dlc_bytes[dlc];
}

static int32_t slcan_bin_record_len(const slcan_bin_frame_t *frame,
                                    int is_rx)
{
    int32_t payload = slcan_bin_payload_len(frame->flags, frame->dlc);
    if (payload < 0)
        return payload;

    int32_t len = 6 + payload; // flags + dlc + id
    if (is_rx || ((frame->flags & SLCAN_BIN_FLAG_TS) != 0U))
        len += 4;

    return len;
}

// ---------------------------------------------------------------------------
// 进入 / 退出
// ---------------------------------------------------------------------------

int32_t slcan_bin_encode_enter(uint8_t *out, size_t out_cap, uint8_t proto,
                               uint8_t flags)
{
    if (out == NULL)
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    // v2 进入记录带 flags 字段；当前协议要求必须为 0。编码器也做同样
    // 校验，避免生成一条本模块解码器会拒绝的记录。
    if ((proto == SLCAN_BIN_PROTO_V2) && (flags != 0U))
        return SLCAN_BIN_ERR_FLAGS;

    if (proto == SLCAN_BIN_PROTO_V1)
    {
        if (out_cap < 2U)
            return SLCAN_BIN_ERR_CAPACITY;

        out[0] = SLCAN_BIN_MAGIC;
        out[1] = SLCAN_BIN_TYPE_ENTER;
        return 2;
    }

    if (out_cap < 2U + 1U + 1U + SLCAN_BIN_CRC_LEN)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_ENTER;
    out[2] = SLCAN_BIN_PROTO_V2;
    out[3] = flags;

    return slcan_bin_append_crc(out, out_cap, 4U, proto);
}

int32_t slcan_bin_decode_enter(const uint8_t *in, size_t in_len,
                               uint8_t *proto, uint8_t *flags)
{
    if ((in == NULL) || (proto == NULL) || (flags == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (in_len < 2U)
        return SLCAN_BIN_ERR_TRUNCATED;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_ENTER)
        return SLCAN_BIN_ERR_TYPE;

    // 未带版本字节：legacy v1
    if (in_len == 2U)
    {
        *proto = SLCAN_BIN_PROTO_V1;
        *flags = 0U;
        return SLCAN_BIN_OK;
    }

    if (in[2] == SLCAN_BIN_PROTO_V1)
    {
        if (in_len != 3U)
            return (in_len < 3U) ? SLCAN_BIN_ERR_TRUNCATED
                                 : SLCAN_BIN_ERR_TRAILING;

        *proto = SLCAN_BIN_PROTO_V1;
        *flags = 0U;
        return SLCAN_BIN_OK;
    }

    if (in[2] == SLCAN_BIN_PROTO_V2)
    {
        if (in_len < 6U)
            return SLCAN_BIN_ERR_TRUNCATED;
        if (in_len > 6U)
            return SLCAN_BIN_ERR_TRAILING;

        int32_t rc = slcan_bin_verify_crc(in, in_len, SLCAN_BIN_PROTO_V2);
        if (rc < 0)
            return rc;

        if (in[3] != 0U)
            return SLCAN_BIN_ERR_FLAGS;

        *proto = SLCAN_BIN_PROTO_V2;
        *flags = in[3];
        return SLCAN_BIN_OK;
    }

    return SLCAN_BIN_ERR_PROTO;
}

int32_t slcan_bin_encode_exit(uint8_t *out, size_t out_cap, uint8_t proto)
{
    if (out == NULL)
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if (out_cap < 2U + slcan_bin_proto_crc_len(proto))
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_EXIT;

    return slcan_bin_append_crc(out, out_cap, 2U, proto);
}

int32_t slcan_bin_decode_exit(const uint8_t *in, size_t in_len, uint8_t proto)
{
    if (in == NULL)
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = 2U + slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_EXIT)
        return SLCAN_BIN_ERR_TYPE;

    return slcan_bin_verify_crc(in, in_len, proto);
}

// ---------------------------------------------------------------------------
// TX / RX 批次
// ---------------------------------------------------------------------------

int32_t slcan_bin_encode_tx_batch(uint8_t *out, size_t out_cap,
                                  const slcan_bin_frame_t *frames,
                                  uint8_t count, uint8_t proto)
{
    if ((out == NULL) || (frames == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if ((count == 0U) || (count > SLCAN_BIN_MAX_BATCH))
        return SLCAN_BIN_ERR_COUNT;

    // 先完整校验并计算长度，避免容量不足时写出半截数据
    size_t total = 3U;
    for (uint8_t i = 0; i < count; i++)
    {
        int32_t rc = slcan_bin_validate_frame(frames[i].flags, frames[i].dlc,
                                              frames[i].id, 0);
        if (rc < 0)
            return rc;

        int32_t record_len = slcan_bin_record_len(&frames[i], 0);
        if (record_len < 0)
            return record_len;

        total += (size_t)record_len;
    }

    if (total + slcan_bin_proto_crc_len(proto) > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    size_t offset = 0;
    out[offset++] = SLCAN_BIN_MAGIC;
    out[offset++] = SLCAN_BIN_TYPE_TX_BATCH;
    out[offset++] = count;

    for (uint8_t i = 0; i < count; i++)
    {
        const slcan_bin_frame_t *frame = &frames[i];
        int32_t payload = slcan_bin_payload_len(frame->flags, frame->dlc);

        out[offset++] = frame->flags;
        out[offset++] = frame->dlc;
        slcan_bin_put_u32_le(&out[offset], frame->id);
        offset += 4;

        if ((frame->flags & SLCAN_BIN_FLAG_TS) != 0U)
        {
            slcan_bin_put_u32_le(&out[offset], frame->timestamp);
            offset += 4;
        }

        if (payload > 0)
        {
            memcpy(&out[offset], frame->data, (size_t)payload);
            offset += (size_t)payload;
        }
    }

    return slcan_bin_append_crc(out, out_cap, offset, proto);
}

static int32_t slcan_bin_decode_batch(const uint8_t *in, size_t in_len,
                                      slcan_bin_frame_t *frames,
                                      size_t max_frames,
                                      uint8_t expected_type, int is_rx,
                                      uint8_t proto)
{
    if ((in == NULL) || (frames == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t crc_len = slcan_bin_proto_crc_len(proto);

    if (in_len < 3U + crc_len)
        return SLCAN_BIN_ERR_TRUNCATED;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != expected_type)
        return SLCAN_BIN_ERR_TYPE;

    uint8_t count = in[2];
    if ((count == 0U) || (count > SLCAN_BIN_MAX_BATCH))
        return SLCAN_BIN_ERR_COUNT;

    if ((size_t)count > max_frames)
        return SLCAN_BIN_ERR_CAPACITY;

    size_t payload_end = in_len - crc_len;
    size_t offset = 3U;
    for (uint8_t i = 0; i < count; i++)
    {
        if ((offset > payload_end) || ((payload_end - offset) < 6U))
            return SLCAN_BIN_ERR_TRUNCATED;

        uint8_t flags = in[offset];
        uint8_t dlc = in[offset + 1U];
        uint32_t id = slcan_bin_get_u32_le(&in[offset + 2U]);
        offset += 6U;

        int32_t rc = slcan_bin_validate_frame(flags, dlc, id, is_rx);
        if (rc < 0)
            return rc;

        uint32_t timestamp = 0U;
        if (is_rx || ((flags & SLCAN_BIN_FLAG_TS) != 0U))
        {
            if ((offset > payload_end) || ((payload_end - offset) < 4U))
                return SLCAN_BIN_ERR_TRUNCATED;

            timestamp = slcan_bin_get_u32_le(&in[offset]);
            offset += 4U;
        }

        int32_t payload = slcan_bin_payload_len(flags, dlc);
        if (payload < 0)
            return payload;

        if ((offset > payload_end) || ((payload_end - offset) < (size_t)payload))
            return SLCAN_BIN_ERR_TRUNCATED;

        // 清零以保证 RTR / 短帧的尾部数据可预测
        memset(&frames[i], 0, sizeof(frames[i]));
        frames[i].flags = flags;
        frames[i].dlc = dlc;
        frames[i].id = id;
        frames[i].timestamp = timestamp;

        if (payload > 0)
        {
            memcpy(frames[i].data, &in[offset], (size_t)payload);
            offset += (size_t)payload;
        }
    }

    if (offset != payload_end)
        return (offset < payload_end) ? SLCAN_BIN_ERR_TRAILING
                                      : SLCAN_BIN_ERR_TRUNCATED;

    // 结构合法后再校验 CRC：截断/尾随字节优先报告为长度错误
    return (slcan_bin_verify_crc(in, in_len, proto) < 0)
               ? SLCAN_BIN_ERR_CRC
               : (int32_t)count;
}

int32_t slcan_bin_decode_tx_batch(const uint8_t *in, size_t in_len,
                                  slcan_bin_frame_t *frames,
                                  size_t max_frames, uint8_t proto)
{
    return slcan_bin_decode_batch(in, in_len, frames, max_frames,
                                  SLCAN_BIN_TYPE_TX_BATCH, 0, proto);
}

int32_t slcan_bin_encode_rx_record(uint8_t *out, size_t out_cap,
                                   const slcan_bin_frame_t *frame,
                                   uint8_t proto)
{
    if ((out == NULL) || (frame == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    int32_t rc = slcan_bin_validate_frame(frame->flags, frame->dlc,
                                          frame->id, 1);
    if (rc < 0)
        return rc;

    int32_t record_len = slcan_bin_record_len(frame, 1);
    if (record_len < 0)
        return record_len;

    size_t total = 3U + (size_t)record_len;
    if (total + slcan_bin_proto_crc_len(proto) > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    int32_t payload = slcan_bin_payload_len(frame->flags, frame->dlc);

    size_t offset = 0;
    out[offset++] = SLCAN_BIN_MAGIC;
    out[offset++] = SLCAN_BIN_TYPE_RX_REPORT;
    out[offset++] = 1U;

    out[offset++] = frame->flags;
    out[offset++] = frame->dlc;
    slcan_bin_put_u32_le(&out[offset], frame->id);
    offset += 4;
    slcan_bin_put_u32_le(&out[offset], frame->timestamp);
    offset += 4;

    if (payload > 0)
    {
        memcpy(&out[offset], frame->data, (size_t)payload);
        offset += (size_t)payload;
    }

    return slcan_bin_append_crc(out, out_cap, offset, proto);
}

int32_t slcan_bin_decode_rx_report(const uint8_t *in, size_t in_len,
                                   slcan_bin_frame_t *frames,
                                   size_t max_frames, uint8_t proto)
{
    return slcan_bin_decode_batch(in, in_len, frames, max_frames,
                                  SLCAN_BIN_TYPE_RX_REPORT, 1, proto);
}

// ---------------------------------------------------------------------------
// 统计 / TX 完成 / 错误
// ---------------------------------------------------------------------------

int32_t slcan_bin_encode_stats(uint8_t *out, size_t out_cap,
                               const slcan_bin_stats_t *stats, uint8_t proto)
{
    if ((out == NULL) || (stats == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if (26U + slcan_bin_proto_crc_len(proto) > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    size_t offset = 0;
    out[offset++] = SLCAN_BIN_MAGIC;
    out[offset++] = SLCAN_BIN_TYPE_STATS_RESPONSE;

    slcan_bin_put_u32_le(&out[offset], stats->tx_frames);
    offset += 4;
    slcan_bin_put_u32_le(&out[offset], stats->rx_frames);
    offset += 4;
    slcan_bin_put_u32_le(&out[offset], stats->rx_pool_drop);
    offset += 4;
    slcan_bin_put_u32_le(&out[offset], stats->rx_enqueue_drop);
    offset += 4;
    slcan_bin_put_u32_le(&out[offset], stats->rx_fifo_lost);
    offset += 4;
    slcan_bin_put_u32_le(&out[offset], stats->bus_off_count);
    offset += 4;

    return slcan_bin_append_crc(out, out_cap, offset, proto);
}

int32_t slcan_bin_decode_stats_response(const uint8_t *in, size_t in_len,
                                        slcan_bin_stats_t *stats,
                                        uint8_t proto)
{
    if ((in == NULL) || (stats == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = 26U + slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_STATS_RESPONSE)
        return SLCAN_BIN_ERR_TYPE;

    int32_t rc = slcan_bin_verify_crc(in, in_len, proto);
    if (rc < 0)
        return rc;

    size_t offset = 2U;
    stats->tx_frames = slcan_bin_get_u32_le(&in[offset]);
    offset += 4;
    stats->rx_frames = slcan_bin_get_u32_le(&in[offset]);
    offset += 4;
    stats->rx_pool_drop = slcan_bin_get_u32_le(&in[offset]);
    offset += 4;
    stats->rx_enqueue_drop = slcan_bin_get_u32_le(&in[offset]);
    offset += 4;
    stats->rx_fifo_lost = slcan_bin_get_u32_le(&in[offset]);
    offset += 4;
    stats->bus_off_count = slcan_bin_get_u32_le(&in[offset]);

    return SLCAN_BIN_OK;
}

int32_t slcan_bin_encode_stats_request(uint8_t *out, size_t out_cap,
                                       uint8_t proto)
{
    if (out == NULL)
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if (2U + slcan_bin_proto_crc_len(proto) > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_STATS_QUERY;

    return slcan_bin_append_crc(out, out_cap, 2U, proto);
}

int32_t slcan_bin_decode_stats_request(const uint8_t *in, size_t in_len,
                                       uint8_t proto)
{
    if (in == NULL)
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = 2U + slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_STATS_QUERY)
        return SLCAN_BIN_ERR_TYPE;

    return slcan_bin_verify_crc(in, in_len, proto);
}

int32_t slcan_bin_encode_tx_done(uint8_t *out, size_t out_cap,
                                 const slcan_bin_tx_done_t *done,
                                 uint8_t proto)
{
    if ((out == NULL) || (done == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if (10U + slcan_bin_proto_crc_len(proto) > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_TX_DONE;
    slcan_bin_put_u32_le(&out[2], done->completed);
    slcan_bin_put_u32_le(&out[6], done->dropped);

    return slcan_bin_append_crc(out, out_cap, 10U, proto);
}

int32_t slcan_bin_decode_tx_done(const uint8_t *in, size_t in_len,
                                 slcan_bin_tx_done_t *done, uint8_t proto)
{
    if ((in == NULL) || (done == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = 10U + slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_TX_DONE)
        return SLCAN_BIN_ERR_TYPE;

    int32_t rc = slcan_bin_verify_crc(in, in_len, proto);
    if (rc < 0)
        return rc;

    done->completed = slcan_bin_get_u32_le(&in[2]);
    done->dropped = slcan_bin_get_u32_le(&in[6]);

    return SLCAN_BIN_OK;
}

int32_t slcan_bin_encode_error(uint8_t *out, size_t out_cap, uint8_t code,
                               uint8_t proto)
{
    if (out == NULL)
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if (3U + slcan_bin_proto_crc_len(proto) > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_ERROR;
    out[2] = code;

    return slcan_bin_append_crc(out, out_cap, 3U, proto);
}

int32_t slcan_bin_decode_error(const uint8_t *in, size_t in_len,
                               uint8_t *code, uint8_t proto)
{
    if ((in == NULL) || (code == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = 3U + slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_ERROR)
        return SLCAN_BIN_ERR_TYPE;

    int32_t rc = slcan_bin_verify_crc(in, in_len, proto);
    if (rc < 0)
        return rc;

    *code = in[2];

    return SLCAN_BIN_OK;
}

// ---------------------------------------------------------------------------
// 自动波特率
// ---------------------------------------------------------------------------

int32_t slcan_bin_encode_autobaud_request(
    uint8_t *out, size_t out_cap, const slcan_bin_autobaud_request_t *request,
    uint8_t proto)
{
    if ((out == NULL) || (request == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if (4U + slcan_bin_proto_crc_len(proto) > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_AUTOBAUD;
    slcan_bin_put_u16_le(&out[2], request->timeout_ms);

    return slcan_bin_append_crc(out, out_cap, 4U, proto);
}

int32_t slcan_bin_decode_autobaud_request(
    const uint8_t *in, size_t in_len, slcan_bin_autobaud_request_t *request,
    uint8_t proto)
{
    if ((in == NULL) || (request == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = 4U + slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_AUTOBAUD)
        return SLCAN_BIN_ERR_TYPE;

    int32_t rc = slcan_bin_verify_crc(in, in_len, proto);
    if (rc < 0)
        return rc;

    request->timeout_ms = slcan_bin_get_u16_le(&in[2]);

    return SLCAN_BIN_OK;
}

int32_t slcan_bin_encode_autobaud_response(
    uint8_t *out, size_t out_cap, const slcan_bin_autobaud_response_t *response,
    uint8_t proto)
{
    if ((out == NULL) || (response == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if ((response->rate_code != SLCAN_BIN_AUTOBAUD_RATE_NONE) &&
        (response->rate_code >= SLCAN_BIN_AUTOBAUD_RATE_COUNT))
        return SLCAN_BIN_ERR_ARG;

    if (7U + slcan_bin_proto_crc_len(proto) > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_AUTOBAUD_RESPONSE;
    out[2] = response->rate_code;
    slcan_bin_put_u16_le(&out[3], response->detected);
    slcan_bin_put_u16_le(&out[5], response->elapsed_ms);

    return slcan_bin_append_crc(out, out_cap, 7U, proto);
}

int32_t slcan_bin_decode_autobaud_response(
    const uint8_t *in, size_t in_len, slcan_bin_autobaud_response_t *response,
    uint8_t proto)
{
    if ((in == NULL) || (response == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = 7U + slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_AUTOBAUD_RESPONSE)
        return SLCAN_BIN_ERR_TYPE;

    int32_t rc = slcan_bin_verify_crc(in, in_len, proto);
    if (rc < 0)
        return rc;

    uint8_t rate_code = in[2];
    if ((rate_code != SLCAN_BIN_AUTOBAUD_RATE_NONE) &&
        (rate_code >= SLCAN_BIN_AUTOBAUD_RATE_COUNT))
        return SLCAN_BIN_ERR_ARG;

    response->rate_code = rate_code;
    response->detected = slcan_bin_get_u16_le(&in[3]);
    response->elapsed_ms = slcan_bin_get_u16_le(&in[5]);

    return SLCAN_BIN_OK;
}

int32_t slcan_bin_autobaud_choose(const uint16_t *detected, size_t count)
{
    if ((detected == NULL) || (count == 0U) ||
        (count > SLCAN_BIN_AUTOBAUD_RATE_COUNT))
        return -1;

    for (size_t i = 0; i < count; i++)
    {
        if (detected[i] != 0U)
            return (int32_t)i;
    }

    return -1;
}

// ---------------------------------------------------------------------------
// 过滤器
// ---------------------------------------------------------------------------

static int32_t slcan_bin_validate_filter(const slcan_bin_filter_t *filter)
{
    if ((filter->std_id > 0x7FFU) || (filter->std_mask > 0x7FFU))
        return SLCAN_BIN_ERR_ID;

    if ((filter->ext_id > 0x1FFFFFFFU) || (filter->ext_mask > 0x1FFFFFFFU))
        return SLCAN_BIN_ERR_ID;

    return SLCAN_BIN_OK;
}

static int32_t slcan_bin_encode_filter(uint8_t *out, size_t out_cap,
                                       const slcan_bin_filter_t *filter,
                                       uint8_t type, uint8_t proto)
{
    if ((out == NULL) || (filter == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    int32_t rc = slcan_bin_validate_filter(filter);
    if (rc < 0)
        return rc;

    if (14U + slcan_bin_proto_crc_len(proto) > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = type;
    slcan_bin_put_u16_le(&out[2], filter->std_id);
    slcan_bin_put_u16_le(&out[4], filter->std_mask);
    slcan_bin_put_u32_le(&out[6], filter->ext_id);
    slcan_bin_put_u32_le(&out[10], filter->ext_mask);

    return slcan_bin_append_crc(out, out_cap, 14U, proto);
}

static int32_t slcan_bin_decode_filter(const uint8_t *in, size_t in_len,
                                       slcan_bin_filter_t *filter,
                                       uint8_t type, uint8_t proto)
{
    if ((in == NULL) || (filter == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = 14U + slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != type)
        return SLCAN_BIN_ERR_TYPE;

    int32_t rc = slcan_bin_verify_crc(in, in_len, proto);
    if (rc < 0)
        return rc;

    filter->std_id = slcan_bin_get_u16_le(&in[2]);
    filter->std_mask = slcan_bin_get_u16_le(&in[4]);
    filter->ext_id = slcan_bin_get_u32_le(&in[6]);
    filter->ext_mask = slcan_bin_get_u32_le(&in[10]);

    return slcan_bin_validate_filter(filter);
}

int32_t slcan_bin_encode_filter_request(uint8_t *out, size_t out_cap,
                                        const slcan_bin_filter_t *filter,
                                        uint8_t proto)
{
    return slcan_bin_encode_filter(out, out_cap, filter,
                                   SLCAN_BIN_TYPE_FILTER, proto);
}

int32_t slcan_bin_decode_filter_request(const uint8_t *in, size_t in_len,
                                        slcan_bin_filter_t *filter,
                                        uint8_t proto)
{
    return slcan_bin_decode_filter(in, in_len, filter,
                                   SLCAN_BIN_TYPE_FILTER, proto);
}

int32_t slcan_bin_encode_filter_ack(uint8_t *out, size_t out_cap,
                                    const slcan_bin_filter_t *filter,
                                    uint8_t proto)
{
    return slcan_bin_encode_filter(out, out_cap, filter,
                                   SLCAN_BIN_TYPE_FILTER_ACK, proto);
}

int32_t slcan_bin_decode_filter_ack(const uint8_t *in, size_t in_len,
                                    slcan_bin_filter_t *filter, uint8_t proto)
{
    return slcan_bin_decode_filter(in, in_len, filter,
                                   SLCAN_BIN_TYPE_FILTER_ACK, proto);
}

// ---------------------------------------------------------------------------
// 错误事件 / 总线统计 / 时间同步（Phase 4）
// ---------------------------------------------------------------------------

static int32_t slcan_bin_encode_error_event_type(
    uint8_t *out, size_t out_cap, const slcan_bin_error_event_t *event,
    uint8_t type, uint8_t proto)
{
    if ((out == NULL) || (event == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if (10U + slcan_bin_proto_crc_len(proto) > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = type;
    out[2] = event->event;
    out[3] = event->bus_state;
    out[4] = event->tec;
    out[5] = event->rec;
    slcan_bin_put_u32_le(&out[6], event->timestamp);

    return slcan_bin_append_crc(out, out_cap, 10U, proto);
}

static int32_t slcan_bin_decode_error_event_type(
    const uint8_t *in, size_t in_len, slcan_bin_error_event_t *event,
    uint8_t type, uint8_t proto)
{
    if ((in == NULL) || (event == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = 10U + slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != type)
        return SLCAN_BIN_ERR_TYPE;

    int32_t rc = slcan_bin_verify_crc(in, in_len, proto);
    if (rc < 0)
        return rc;

    event->event = in[2];
    event->bus_state = in[3];
    event->tec = in[4];
    event->rec = in[5];
    event->timestamp = slcan_bin_get_u32_le(&in[6]);

    return SLCAN_BIN_OK;
}

int32_t slcan_bin_encode_error_event(uint8_t *out, size_t out_cap,
                                     const slcan_bin_error_event_t *event,
                                     uint8_t proto)
{
    return slcan_bin_encode_error_event_type(out, out_cap, event,
                                             SLCAN_BIN_TYPE_ERR_EVENT, proto);
}

int32_t slcan_bin_decode_error_event(const uint8_t *in, size_t in_len,
                                     slcan_bin_error_event_t *event,
                                     uint8_t proto)
{
    return slcan_bin_decode_error_event_type(in, in_len, event,
                                             SLCAN_BIN_TYPE_ERR_EVENT, proto);
}

int32_t slcan_bin_encode_error_ack(uint8_t *out, size_t out_cap,
                                   const slcan_bin_error_event_t *event,
                                   uint8_t proto)
{
    return slcan_bin_encode_error_event_type(out, out_cap, event,
                                             SLCAN_BIN_TYPE_ERR_ACK, proto);
}

int32_t slcan_bin_decode_error_ack(const uint8_t *in, size_t in_len,
                                   slcan_bin_error_event_t *event,
                                   uint8_t proto)
{
    return slcan_bin_decode_error_event_type(in, in_len, event,
                                             SLCAN_BIN_TYPE_ERR_ACK, proto);
}

int32_t slcan_bin_encode_bus_stats_request(uint8_t *out, size_t out_cap,
                                           uint8_t proto)
{
    if (out == NULL)
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if (2U + slcan_bin_proto_crc_len(proto) > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_BUS_STATS_QUERY;

    return slcan_bin_append_crc(out, out_cap, 2U, proto);
}

int32_t slcan_bin_decode_bus_stats_request(const uint8_t *in, size_t in_len,
                                           uint8_t proto)
{
    if (in == NULL)
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = 2U + slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_BUS_STATS_QUERY)
        return SLCAN_BIN_ERR_TYPE;

    return slcan_bin_verify_crc(in, in_len, proto);
}

int32_t slcan_bin_encode_bus_stats(uint8_t *out, size_t out_cap,
                                   const slcan_bin_bus_stats_t *stats,
                                   uint8_t proto)
{
    if ((out == NULL) || (stats == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if (SLCAN_BIN_BUS_STATS_WIRE_LEN + slcan_bin_proto_crc_len(proto) > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_BUS_STATS_RESPONSE;
    out[2] = stats->bus_state;
    out[3] = stats->tec;
    out[4] = stats->rec;
    out[5] = 0U; // reserved，编码时强制为 0

    slcan_bin_put_u32_le(&out[6], stats->tx_frames);
    slcan_bin_put_u32_le(&out[10], stats->rx_frames);
    slcan_bin_put_u32_le(&out[14], stats->err_warning);
    slcan_bin_put_u32_le(&out[18], stats->err_passive);
    slcan_bin_put_u32_le(&out[22], stats->err_bus_off);
    slcan_bin_put_u32_le(&out[26], stats->err_proto_arb);
    slcan_bin_put_u32_le(&out[30], stats->err_proto_data);
    slcan_bin_put_u32_le(&out[34], stats->err_ack);
    slcan_bin_put_u32_le(&out[38], stats->err_crc);
    slcan_bin_put_u32_le(&out[42], stats->err_stuff);
    slcan_bin_put_u32_le(&out[46], stats->err_form);
    slcan_bin_put_u32_le(&out[50], stats->err_bit);
    slcan_bin_put_u32_le(&out[54], stats->err_other);
    slcan_bin_put_u32_le(&out[58], stats->err_drop);

    return slcan_bin_append_crc(out, out_cap, SLCAN_BIN_BUS_STATS_WIRE_LEN, proto);
}

int32_t slcan_bin_decode_bus_stats(const uint8_t *in, size_t in_len,
                                   slcan_bin_bus_stats_t *stats,
                                   uint8_t proto)
{
    if ((in == NULL) || (stats == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = SLCAN_BIN_BUS_STATS_WIRE_LEN + slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_BUS_STATS_RESPONSE)
        return SLCAN_BIN_ERR_TYPE;

    int32_t rc = slcan_bin_verify_crc(in, in_len, proto);
    if (rc < 0)
        return rc;

    if (in[5] != 0U)
        return SLCAN_BIN_ERR_FLAGS;

    stats->bus_state = in[2];
    stats->tec = in[3];
    stats->rec = in[4];
    stats->reserved = in[5];
    stats->tx_frames = slcan_bin_get_u32_le(&in[6]);
    stats->rx_frames = slcan_bin_get_u32_le(&in[10]);
    stats->err_warning = slcan_bin_get_u32_le(&in[14]);
    stats->err_passive = slcan_bin_get_u32_le(&in[18]);
    stats->err_bus_off = slcan_bin_get_u32_le(&in[22]);
    stats->err_proto_arb = slcan_bin_get_u32_le(&in[26]);
    stats->err_proto_data = slcan_bin_get_u32_le(&in[30]);
    stats->err_ack = slcan_bin_get_u32_le(&in[34]);
    stats->err_crc = slcan_bin_get_u32_le(&in[38]);
    stats->err_stuff = slcan_bin_get_u32_le(&in[42]);
    stats->err_form = slcan_bin_get_u32_le(&in[46]);
    stats->err_bit = slcan_bin_get_u32_le(&in[50]);
    stats->err_other = slcan_bin_get_u32_le(&in[54]);
    stats->err_drop = slcan_bin_get_u32_le(&in[58]);

    return SLCAN_BIN_OK;
}

int32_t slcan_bin_encode_timesync_request(
    uint8_t *out, size_t out_cap, const slcan_bin_timesync_request_t *request,
    uint8_t proto)
{
    if ((out == NULL) || (request == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if (6U + slcan_bin_proto_crc_len(proto) > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_TIMESYNC;
    slcan_bin_put_u32_le(&out[2], request->host_ms);

    return slcan_bin_append_crc(out, out_cap, 6U, proto);
}

int32_t slcan_bin_decode_timesync_request(
    const uint8_t *in, size_t in_len, slcan_bin_timesync_request_t *request,
    uint8_t proto)
{
    if ((in == NULL) || (request == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = 6U + slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_TIMESYNC)
        return SLCAN_BIN_ERR_TYPE;

    int32_t rc = slcan_bin_verify_crc(in, in_len, proto);
    if (rc < 0)
        return rc;

    request->host_ms = slcan_bin_get_u32_le(&in[2]);

    return SLCAN_BIN_OK;
}

int32_t slcan_bin_encode_timesync_response(
    uint8_t *out, size_t out_cap, const slcan_bin_timesync_response_t *response,
    uint8_t proto)
{
    if ((out == NULL) || (response == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if (14U + slcan_bin_proto_crc_len(proto) > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_TIMESYNC_RESPONSE;
    slcan_bin_put_u32_le(&out[2], response->device_tick);
    slcan_bin_put_u32_le(&out[6], response->device_ms);
    slcan_bin_put_u32_le(&out[10], response->host_ms_echo);

    return slcan_bin_append_crc(out, out_cap, 14U, proto);
}

int32_t slcan_bin_decode_timesync_response(
    const uint8_t *in, size_t in_len, slcan_bin_timesync_response_t *response,
    uint8_t proto)
{
    if ((in == NULL) || (response == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = 14U + slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_TIMESYNC_RESPONSE)
        return SLCAN_BIN_ERR_TYPE;

    int32_t rc = slcan_bin_verify_crc(in, in_len, proto);
    if (rc < 0)
        return rc;

    response->device_tick = slcan_bin_get_u32_le(&in[2]);
    response->device_ms = slcan_bin_get_u32_le(&in[6]);
    response->host_ms_echo = slcan_bin_get_u32_le(&in[10]);

    return SLCAN_BIN_OK;
}

// ---------------------------------------------------------------------------
// 0x0A / 0x8A 设备信息
// ---------------------------------------------------------------------------

int32_t slcan_bin_encode_device_info_request(uint8_t *out, size_t out_cap,
                                             uint8_t proto)
{
    if (out == NULL)
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if (2U + slcan_bin_proto_crc_len(proto) > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_DEVICE_INFO;

    return slcan_bin_append_crc(out, out_cap, 2U, proto);
}

int32_t slcan_bin_decode_device_info_request(const uint8_t *in, size_t in_len,
                                             uint8_t proto)
{
    if (in == NULL)
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = 2U + slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_DEVICE_INFO)
        return SLCAN_BIN_ERR_TYPE;

    return slcan_bin_verify_crc(in, in_len, proto);
}

int32_t slcan_bin_encode_device_info(uint8_t *out, size_t out_cap,
                                     const slcan_bin_device_info_t *info,
                                     uint8_t proto)
{
    if ((out == NULL) || (info == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if (SLCAN_BIN_DEVICE_INFO_WIRE_LEN + slcan_bin_proto_crc_len(proto) >
        out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_DEVICE_INFO_RESPONSE;
    out[2] = info->reset_cause;
    out[3] = info->iwdg_enabled;
    memcpy(&out[4], info->fw_version, sizeof(info->fw_version));
    slcan_bin_put_u32_le(&out[12], info->heap_free);
    slcan_bin_put_u32_le(&out[16], info->heap_min);
    slcan_bin_put_u32_le(&out[20], info->stack_canrx);
    slcan_bin_put_u32_le(&out[24], info->stack_usbrx);
    slcan_bin_put_u32_le(&out[28], info->uptime_ms);

    return slcan_bin_append_crc(out, out_cap, SLCAN_BIN_DEVICE_INFO_WIRE_LEN,
                                proto);
}

int32_t slcan_bin_decode_device_info(const uint8_t *in, size_t in_len,
                                     slcan_bin_device_info_t *info,
                                     uint8_t proto)
{
    if ((in == NULL) || (info == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = SLCAN_BIN_DEVICE_INFO_WIRE_LEN +
                      slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_DEVICE_INFO_RESPONSE)
        return SLCAN_BIN_ERR_TYPE;

    int32_t rc = slcan_bin_verify_crc(in, in_len, proto);
    if (rc < 0)
        return rc;

    if (in[3] > 1U)
        return SLCAN_BIN_ERR_FLAGS;

    info->reset_cause = in[2];
    info->iwdg_enabled = in[3];
    memcpy(info->fw_version, &in[4], sizeof(info->fw_version));
    info->heap_free = slcan_bin_get_u32_le(&in[12]);
    info->heap_min = slcan_bin_get_u32_le(&in[16]);
    info->stack_canrx = slcan_bin_get_u32_le(&in[20]);
    info->stack_usbrx = slcan_bin_get_u32_le(&in[24]);
    info->uptime_ms = slcan_bin_get_u32_le(&in[28]);

    return SLCAN_BIN_OK;
}

// ---------------------------------------------------------------------------
// 0x0B / 0x8B UART 透传统计
// ---------------------------------------------------------------------------

int32_t slcan_bin_encode_uart_stats_request(uint8_t *out, size_t out_cap,
                                             uint8_t proto)
{
    if (out == NULL)
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if (2U + slcan_bin_proto_crc_len(proto) > out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_UART_STATS_QUERY;

    return slcan_bin_append_crc(out, out_cap, 2U, proto);
}

int32_t slcan_bin_decode_uart_stats_request(const uint8_t *in, size_t in_len,
                                             uint8_t proto)
{
    if (in == NULL)
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = 2U + slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_UART_STATS_QUERY)
        return SLCAN_BIN_ERR_TYPE;

    return slcan_bin_verify_crc(in, in_len, proto);
}

int32_t slcan_bin_encode_uart_stats(uint8_t *out, size_t out_cap,
                                    const slcan_bin_uart_stats_t *stats,
                                    uint8_t proto)
{
    if ((out == NULL) || (stats == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if (SLCAN_BIN_UART_STATS_WIRE_LEN + slcan_bin_proto_crc_len(proto) >
        out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_UART_STATS_RESPONSE;
    slcan_bin_put_u32_le(&out[2], stats->baud);
    slcan_bin_put_u32_le(&out[6], stats->rx_drop);
    slcan_bin_put_u32_le(&out[10], stats->tx_drop);
    slcan_bin_put_u32_le(&out[14], stats->uart_errors);
    slcan_bin_put_u32_le(&out[18], stats->bridge_defer);
    slcan_bin_put_u32_le(&out[22], stats->bridge_drop);
    slcan_bin_put_u16_le(&out[26], stats->rx_available);
    slcan_bin_put_u16_le(&out[28], stats->tx_free);
    slcan_bin_put_u16_le(&out[30], stats->rx_ring_size);
    slcan_bin_put_u16_le(&out[32], stats->tx_ring_size);
    out[34] = stats->flow_control;
    out[35] = 0U;
    out[36] = 0U;
    out[37] = 0U;

    return slcan_bin_append_crc(out, out_cap, SLCAN_BIN_UART_STATS_WIRE_LEN,
                                proto);
}

int32_t slcan_bin_decode_uart_stats(const uint8_t *in, size_t in_len,
                                    slcan_bin_uart_stats_t *stats,
                                    uint8_t proto)
{
    if ((in == NULL) || (stats == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = SLCAN_BIN_UART_STATS_WIRE_LEN +
                      slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_UART_STATS_RESPONSE)
        return SLCAN_BIN_ERR_TYPE;

    int32_t rc = slcan_bin_verify_crc(in, in_len, proto);
    if (rc < 0)
        return rc;

    if (((in[34] & SLCAN_BIN_UART_FLOW_RESERVED) != 0U) ||
        (in[35] != 0U) || (in[36] != 0U) || (in[37] != 0U))
        return SLCAN_BIN_ERR_FLAGS;

    stats->baud = slcan_bin_get_u32_le(&in[2]);
    stats->rx_drop = slcan_bin_get_u32_le(&in[6]);
    stats->tx_drop = slcan_bin_get_u32_le(&in[10]);
    stats->uart_errors = slcan_bin_get_u32_le(&in[14]);
    stats->bridge_defer = slcan_bin_get_u32_le(&in[18]);
    stats->bridge_drop = slcan_bin_get_u32_le(&in[22]);
    stats->rx_available = slcan_bin_get_u16_le(&in[26]);
    stats->tx_free = slcan_bin_get_u16_le(&in[28]);
    stats->rx_ring_size = slcan_bin_get_u16_le(&in[30]);
    stats->tx_ring_size = slcan_bin_get_u16_le(&in[32]);
    stats->flow_control = in[34];
    stats->reserved[0] = in[35];
    stats->reserved[1] = in[36];
    stats->reserved[2] = in[37];

    return SLCAN_BIN_OK;
}

// ---------------------------------------------------------------------------
// 0x0C / 0x8C UART 流控配置
// ---------------------------------------------------------------------------

static int32_t slcan_bin_encode_uart_flow(uint8_t *out, size_t out_cap,
                                          uint8_t type, uint8_t mode,
                                          uint8_t proto)
{
    if (out == NULL)
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    if ((mode != SLCAN_BIN_UART_FLOW_MODE_NONE) &&
        (mode != SLCAN_BIN_UART_FLOW_MODE_XON_XOFF))
        return SLCAN_BIN_ERR_FLAGS;

    if (SLCAN_BIN_UART_FLOW_WIRE_LEN + slcan_bin_proto_crc_len(proto) >
        out_cap)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = type;
    out[2] = mode;

    return slcan_bin_append_crc(out, out_cap, SLCAN_BIN_UART_FLOW_WIRE_LEN,
                                proto);
}

static int32_t slcan_bin_decode_uart_flow(const uint8_t *in, size_t in_len,
                                          uint8_t expected_type, uint8_t *mode,
                                          uint8_t proto)
{
    if ((in == NULL) || (mode == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (!slcan_bin_proto_valid(proto))
        return SLCAN_BIN_ERR_ARG;

    size_t expected = SLCAN_BIN_UART_FLOW_WIRE_LEN +
                      slcan_bin_proto_crc_len(proto);

    if (in_len < expected)
        return SLCAN_BIN_ERR_TRUNCATED;
    if (in_len > expected)
        return SLCAN_BIN_ERR_TRAILING;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != expected_type)
        return SLCAN_BIN_ERR_TYPE;

    int32_t rc = slcan_bin_verify_crc(in, in_len, proto);
    if (rc < 0)
        return rc;

    if ((in[2] != SLCAN_BIN_UART_FLOW_MODE_NONE) &&
        (in[2] != SLCAN_BIN_UART_FLOW_MODE_XON_XOFF))
        return SLCAN_BIN_ERR_FLAGS;

    *mode = in[2];
    return SLCAN_BIN_OK;
}

int32_t slcan_bin_encode_uart_flow_request(uint8_t *out, size_t out_cap,
                                            uint8_t mode, uint8_t proto)
{
    return slcan_bin_encode_uart_flow(out, out_cap,
                                      SLCAN_BIN_TYPE_UART_FLOW, mode, proto);
}

int32_t slcan_bin_encode_uart_flow_response(uint8_t *out, size_t out_cap,
                                             uint8_t mode, uint8_t proto)
{
    return slcan_bin_encode_uart_flow(out, out_cap,
                                      SLCAN_BIN_TYPE_UART_FLOW_RESPONSE,
                                      mode, proto);
}

int32_t slcan_bin_decode_uart_flow_request(const uint8_t *in, size_t in_len,
                                            uint8_t *mode, uint8_t proto)
{
    return slcan_bin_decode_uart_flow(in, in_len,
                                      SLCAN_BIN_TYPE_UART_FLOW, mode, proto);
}

int32_t slcan_bin_decode_uart_flow_response(const uint8_t *in, size_t in_len,
                                             uint8_t *mode, uint8_t proto)
{
    return slcan_bin_decode_uart_flow(in, in_len,
                                      SLCAN_BIN_TYPE_UART_FLOW_RESPONSE, mode,
                                      proto);
}

uint8_t slcan_bin_reset_cause_primary(uint8_t cause_mask)
{
    static const uint8_t priority[] = {
        SLCAN_BIN_RESET_CAUSE_IWDG,
        SLCAN_BIN_RESET_CAUSE_WWDG,
        SLCAN_BIN_RESET_CAUSE_SOFTWARE,
        SLCAN_BIN_RESET_CAUSE_LOW_POWER,
        SLCAN_BIN_RESET_CAUSE_BOR,
        SLCAN_BIN_RESET_CAUSE_PIN,
        SLCAN_BIN_RESET_CAUSE_OPTION_BYTE,
        SLCAN_BIN_RESET_CAUSE_UNKNOWN,
    };

    for (size_t i = 0; i < sizeof(priority); i++)
    {
        if ((cause_mask & priority[i]) != 0U)
            return priority[i];
    }

    return SLCAN_BIN_RESET_CAUSE_UNKNOWN;
}

const char *slcan_bin_reset_cause_name(uint8_t cause_mask)
{
    switch (cause_mask)
    {
    case 0U:
        return "unknown";
    case SLCAN_BIN_RESET_CAUSE_PIN:
        return "pin";
    case SLCAN_BIN_RESET_CAUSE_BOR:
        return "bor";
    case SLCAN_BIN_RESET_CAUSE_SOFTWARE:
        return "software";
    case SLCAN_BIN_RESET_CAUSE_IWDG:
        return "iwdg";
    case SLCAN_BIN_RESET_CAUSE_WWDG:
        return "wwdg";
    case SLCAN_BIN_RESET_CAUSE_LOW_POWER:
        return "low_power";
    case SLCAN_BIN_RESET_CAUSE_OPTION_BYTE:
        return "option_byte";
    case SLCAN_BIN_RESET_CAUSE_UNKNOWN:
        return "unknown";
    default:
        return "multiple";
    }
}

// ---------------------------------------------------------------------------
// 错误码映射 / 时间戳
// ---------------------------------------------------------------------------

uint8_t slcan_bin_error_code(int32_t rc)
{
    if (rc == SLCAN_BIN_ERR_PROTO)
        return SLCAN_BIN_ERRC_PROTO;

    if (rc == SLCAN_BIN_ERR_CRC)
        return SLCAN_BIN_ERRC_CRC;

    if ((rc < 0) && (rc >= SLCAN_BIN_ERR_TRAILING))
        return (uint8_t)(-rc);

    return SLCAN_BIN_ERRC_NONE;
}

uint32_t slcan_bin_extend_timestamp(uint16_t ts, uint16_t now,
                                    uint32_t epoch, int wrap_pending)
{
    uint32_t frame_epoch = epoch;

    if (wrap_pending)
    {
        // TSW 尚未处理：本次回绕还没计入 epoch。
        // ts <= now 说明帧在回绕之后采样，属于下一个 epoch；
        // ts > now 说明帧在回绕之前采样，仍属于当前 epoch。
        if (ts <= now)
            frame_epoch++;
    }
    else
    {
        // 回绕已计入 epoch：帧时间戳大于当前计数，说明帧来自上一个
        // 16 位周期（从采样到 ISR 服务之间发生了一次已处理回绕）。
        if ((ts > now) && (frame_epoch > 0U))
            frame_epoch--;
    }

    return (frame_epoch << 16) | (uint32_t)ts;
}
