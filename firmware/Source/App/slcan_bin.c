//
// slcan_bin: 紧凑二进制批量协议编解码（纯逻辑，无硬件依赖）
//
// 线格式与 flags 定义见 slcan_bin.h 顶部注释。
//

#include "slcan_bin.h"

#include <string.h>

// FDCAN DLC 码 -> 数据字节数
static const uint8_t slcan_bin_dlc_bytes[16] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64};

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

int32_t slcan_bin_encode_tx_batch(uint8_t *out, size_t out_cap,
                                  const slcan_bin_frame_t *frames,
                                  uint8_t count)
{
    if ((out == NULL) || (frames == NULL))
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

    if (total > out_cap)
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

    return (int32_t)offset;
}

static int32_t slcan_bin_decode_batch(const uint8_t *in, size_t in_len,
                                      slcan_bin_frame_t *frames,
                                      size_t max_frames,
                                      uint8_t expected_type, int is_rx)
{
    if ((in == NULL) || (frames == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (in_len < 3U)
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

    size_t offset = 3U;
    for (uint8_t i = 0; i < count; i++)
    {
        if ((offset > in_len) || ((in_len - offset) < 6U))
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
            if ((offset > in_len) || ((in_len - offset) < 4U))
                return SLCAN_BIN_ERR_TRUNCATED;

            timestamp = slcan_bin_get_u32_le(&in[offset]);
            offset += 4U;
        }

        int32_t payload = slcan_bin_payload_len(flags, dlc);
        if (payload < 0)
            return payload;

        if ((offset > in_len) || ((in_len - offset) < (size_t)payload))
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

    if (offset != in_len)
        return SLCAN_BIN_ERR_TRAILING;

    return (int32_t)count;
}

int32_t slcan_bin_decode_tx_batch(const uint8_t *in, size_t in_len,
                                  slcan_bin_frame_t *frames,
                                  size_t max_frames)
{
    return slcan_bin_decode_batch(in, in_len, frames, max_frames,
                                  SLCAN_BIN_TYPE_TX_BATCH, 0);
}

int32_t slcan_bin_encode_rx_record(uint8_t *out, size_t out_cap,
                                   const slcan_bin_frame_t *frame)
{
    if ((out == NULL) || (frame == NULL))
        return SLCAN_BIN_ERR_ARG;

    int32_t rc = slcan_bin_validate_frame(frame->flags, frame->dlc,
                                          frame->id, 1);
    if (rc < 0)
        return rc;

    int32_t record_len = slcan_bin_record_len(frame, 1);
    if (record_len < 0)
        return record_len;

    size_t total = 3U + (size_t)record_len;
    if (total > out_cap)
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

    return (int32_t)offset;
}

int32_t slcan_bin_decode_rx_report(const uint8_t *in, size_t in_len,
                                   slcan_bin_frame_t *frames,
                                   size_t max_frames)
{
    return slcan_bin_decode_batch(in, in_len, frames, max_frames,
                                  SLCAN_BIN_TYPE_RX_REPORT, 1);
}

int32_t slcan_bin_encode_stats(uint8_t *out, size_t out_cap,
                               const slcan_bin_stats_t *stats)
{
    if ((out == NULL) || (stats == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (out_cap < 26U)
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

    return (int32_t)offset;
}

int32_t slcan_bin_decode_stats_response(const uint8_t *in, size_t in_len,
                                        slcan_bin_stats_t *stats)
{
    if ((in == NULL) || (stats == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (in_len < 26U)
        return SLCAN_BIN_ERR_TRUNCATED;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_STATS_RESPONSE)
        return SLCAN_BIN_ERR_TYPE;

    if (in_len != 26U)
        return SLCAN_BIN_ERR_TRAILING;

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

int32_t slcan_bin_decode_stats_request(const uint8_t *in, size_t in_len)
{
    if (in == NULL)
        return SLCAN_BIN_ERR_ARG;

    if (in_len < 2U)
        return SLCAN_BIN_ERR_TRUNCATED;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_STATS_QUERY)
        return SLCAN_BIN_ERR_TYPE;

    if (in_len != 2U)
        return SLCAN_BIN_ERR_TRAILING;

    return SLCAN_BIN_OK;
}

int32_t slcan_bin_encode_tx_done(uint8_t *out, size_t out_cap,
                                 const slcan_bin_tx_done_t *done)
{
    if ((out == NULL) || (done == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (out_cap < 10U)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_TX_DONE;
    slcan_bin_put_u32_le(&out[2], done->completed);
    slcan_bin_put_u32_le(&out[6], done->dropped);

    return 10;
}

int32_t slcan_bin_decode_tx_done(const uint8_t *in, size_t in_len,
                                 slcan_bin_tx_done_t *done)
{
    if ((in == NULL) || (done == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (in_len < 10U)
        return SLCAN_BIN_ERR_TRUNCATED;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_TX_DONE)
        return SLCAN_BIN_ERR_TYPE;

    if (in_len != 10U)
        return SLCAN_BIN_ERR_TRAILING;

    done->completed = slcan_bin_get_u32_le(&in[2]);
    done->dropped = slcan_bin_get_u32_le(&in[6]);

    return SLCAN_BIN_OK;
}

int32_t slcan_bin_encode_error(uint8_t *out, size_t out_cap, uint8_t code)
{
    if (out == NULL)
        return SLCAN_BIN_ERR_ARG;

    if (out_cap < 3U)
        return SLCAN_BIN_ERR_CAPACITY;

    out[0] = SLCAN_BIN_MAGIC;
    out[1] = SLCAN_BIN_TYPE_ERROR;
    out[2] = code;

    return 3;
}

int32_t slcan_bin_decode_error(const uint8_t *in, size_t in_len,
                               uint8_t *code)
{
    if ((in == NULL) || (code == NULL))
        return SLCAN_BIN_ERR_ARG;

    if (in_len < 3U)
        return SLCAN_BIN_ERR_TRUNCATED;

    if (in[0] != SLCAN_BIN_MAGIC)
        return SLCAN_BIN_ERR_MAGIC;

    if (in[1] != SLCAN_BIN_TYPE_ERROR)
        return SLCAN_BIN_ERR_TYPE;

    if (in_len != 3U)
        return SLCAN_BIN_ERR_TRAILING;

    *code = in[2];

    return SLCAN_BIN_OK;
}

uint8_t slcan_bin_error_code(int32_t rc)
{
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
