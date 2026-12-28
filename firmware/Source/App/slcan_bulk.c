//
// slcan_bulk: 二进制批量模式接收状态机（纯逻辑，无硬件依赖）
//
// 线格式与事件语义见 slcan_bulk.h / slcan_bin.h。
//

#include "slcan_bulk.h"

#include <string.h>

typedef enum
{
    BULK_ST_WAIT_MAGIC = 0,
    BULK_ST_TYPE,
    BULK_ST_COUNT,
    BULK_ST_FIXED,     // 0x05 / 0x06 / 0x0C 的固定负载
    BULK_ST_ENTER_VER, // v2 进入记录：version 字节
    BULK_ST_ENTER_FLAGS,
    BULK_ST_REC_HDR,
    BULK_ST_REC_TS,
    BULK_ST_REC_DATA,
    BULK_ST_CRC        // v2 记录末尾 2 字节 CRC
} bulk_state_t;

static uint8_t bulk_buf[SLCAN_BULK_BUF_SIZE];
static size_t bulk_len;          // 当前帧已累积字节数
static size_t bulk_record_len;   // 最近一条完整记录长度
static bulk_state_t bulk_state;
static uint8_t bulk_type;
static uint8_t bulk_flags;
static uint8_t bulk_dlc;
static uint8_t bulk_hdr_index;
static uint8_t bulk_records_left;
static uint8_t bulk_ts_left;
static int32_t bulk_payload_left;
static uint8_t bulk_fixed_left;
static uint8_t bulk_crc_left;
static slcan_bulk_event_t bulk_crc_event;
static uint8_t bulk_last_error;
static uint8_t bulk_proto = SLCAN_BIN_PROTO_V1;
static uint32_t bulk_crc_errors;

static void bulk_reset_state(void)
{
    bulk_len = 0U;
    // 复位后不再存在“最近一条完整记录”；record_length() 必须返回 0，
    // 否则调用方可能把已被半帧覆盖的 bulk_buf 当成上一条记录复制出去。
    bulk_record_len = 0U;
    bulk_state = BULK_ST_WAIT_MAGIC;
    bulk_type = 0U;
    bulk_flags = 0U;
    bulk_dlc = 0U;
    bulk_hdr_index = 0U;
    bulk_records_left = 0U;
    bulk_ts_left = 0U;
    bulk_payload_left = 0;
    bulk_fixed_left = 0U;
    bulk_crc_left = 0U;
    bulk_crc_event = SLCAN_BULK_EVT_NONE;
}

void slcan_bulk_init(void)
{
    bulk_reset_state();
    bulk_last_error = SLCAN_BIN_ERRC_NONE;
}

void slcan_bulk_set_proto(uint8_t proto)
{
    if ((proto == SLCAN_BIN_PROTO_V1) || (proto == SLCAN_BIN_PROTO_V2))
        bulk_proto = proto;

    bulk_reset_state();
}

uint8_t slcan_bulk_get_proto(void)
{
    return bulk_proto;
}

uint32_t slcan_bulk_crc_error_count(void)
{
    return bulk_crc_errors;
}

void slcan_bulk_note_crc_error(void)
{
    bulk_crc_errors++;
}

void slcan_bulk_reset(void)
{
    int had_partial = slcan_bulk_has_partial();

    bulk_reset_state();
    if (had_partial)
        bulk_last_error = SLCAN_BIN_ERRC_SYNC;
}

int slcan_bulk_has_partial(void)
{
    return bulk_state != BULK_ST_WAIT_MAGIC;
}

const uint8_t *slcan_bulk_record_ptr(void)
{
    return bulk_buf;
}

size_t slcan_bulk_record_length(void)
{
    return bulk_record_len;
}

uint8_t slcan_bulk_record_type(void)
{
    return (bulk_record_len >= 2U) ? bulk_buf[1] : 0U;
}

uint8_t slcan_bulk_last_error(void)
{
    return bulk_last_error;
}

size_t slcan_bulk_get_record(uint8_t *out, size_t cap)
{
    if ((out == NULL) || (bulk_record_len == 0U) || (cap < bulk_record_len))
        return 0U;

    memcpy(out, bulk_buf, bulk_record_len);
    return bulk_record_len;
}

static int bulk_append(uint8_t b)
{
    if (bulk_len >= SLCAN_BULK_BUF_SIZE)
        return 0;

    bulk_buf[bulk_len++] = b;
    return 1;
}

static slcan_bulk_event_t bulk_complete(slcan_bulk_event_t evt)
{
    bulk_record_len = bulk_len;
    bulk_state = BULK_ST_WAIT_MAGIC;
    bulk_len = 0U;
    return evt;
}

// 记录畸形：复位状态机；若当前字节本身是 magic，则立即作为新帧起点，
// 避免在失步流中漏掉紧邻的下一条记录。
static slcan_bulk_event_t bulk_fail(uint8_t code, uint8_t b)
{
    bulk_last_error = code;
    bulk_reset_state();

    if (b == SLCAN_BIN_MAGIC)
    {
        bulk_buf[0] = b;
        bulk_len = 1U;
        bulk_state = BULK_ST_TYPE;
    }

    return SLCAN_BULK_EVT_ERROR;
}

static slcan_bulk_event_t bulk_begin_crc(slcan_bulk_event_t evt)
{
    if (bulk_proto == SLCAN_BIN_PROTO_V1)
        return bulk_complete(evt);

    bulk_crc_event = evt;
    bulk_crc_left = SLCAN_BIN_CRC_LEN;
    bulk_state = BULK_ST_CRC;
    return SLCAN_BULK_EVT_NONE;
}

// 记录内容完整：v1 直接完成，v2 进入 2 字节 CRC 收集状态。
static slcan_bulk_event_t bulk_record_done(void)
{
    if (bulk_records_left > 0U)
        bulk_records_left--;

    if (bulk_records_left == 0U)
        return bulk_begin_crc(SLCAN_BULK_EVT_RECORD_READY);

    bulk_state = BULK_ST_REC_HDR;
    bulk_hdr_index = 0U;
    return SLCAN_BULK_EVT_NONE;
}

static slcan_bulk_event_t bulk_crc_done(void)
{
    uint16_t expected = (uint16_t)bulk_buf[bulk_len - 2U] |
                        ((uint16_t)bulk_buf[bulk_len - 1U] << 8);
    uint16_t actual = slcan_bin_crc16_ccitt_false(bulk_buf, bulk_len - 2U);

    if (expected != actual)
    {
        bulk_crc_errors++;
        return bulk_fail(SLCAN_BIN_ERRC_CRC, bulk_buf[bulk_len - 1U]);
    }

    return bulk_complete(bulk_crc_event);
}

static slcan_bulk_event_t bulk_header_done(void)
{
    int need_ts = (bulk_type == SLCAN_BIN_TYPE_RX_REPORT) ||
                  ((bulk_flags & SLCAN_BIN_FLAG_TS) != 0U);

    bulk_ts_left = need_ts ? 4U : 0U;

    if (bulk_ts_left > 0U)
        bulk_state = BULK_ST_REC_TS;
    else if (bulk_payload_left > 0)
        bulk_state = BULK_ST_REC_DATA;
    else
        return bulk_record_done();

    return SLCAN_BULK_EVT_NONE;
}

slcan_bulk_event_t slcan_bulk_feed(uint8_t b)
{
    switch (bulk_state)
    {
    case BULK_ST_WAIT_MAGIC:
        if (b == SLCAN_BIN_MAGIC)
        {
            bulk_len = 0U;
            bulk_record_len = 0U;
            bulk_buf[bulk_len++] = b;
            bulk_state = BULK_ST_TYPE;
        }
        else
        {
            // 离开上一条记录的边界后，访问器不再返回旧记录
            bulk_record_len = 0U;
        }
        return SLCAN_BULK_EVT_NONE;

    case BULK_ST_TYPE:
        if (b == SLCAN_BIN_TYPE_ENTER)
        {
            if (!bulk_append(b))
                return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);

            if (bulk_proto == SLCAN_BIN_PROTO_V1)
                return bulk_complete(SLCAN_BULK_EVT_ENTER);

            // v2：继续收集 version + flags，然后校验 CRC
            bulk_state = BULK_ST_ENTER_VER;
            return SLCAN_BULK_EVT_NONE;
        }
        if (b == SLCAN_BIN_TYPE_EXIT)
        {
            if (!bulk_append(b))
                return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);
            return bulk_begin_crc(SLCAN_BULK_EVT_EXIT);
        }
        if (b == SLCAN_BIN_TYPE_STATS_QUERY)
        {
            if (!bulk_append(b))
                return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);
            return bulk_begin_crc(SLCAN_BULK_EVT_RECORD_READY);
        }
        if (b == SLCAN_BIN_TYPE_BUS_STATS_QUERY)
        {
            if (!bulk_append(b))
                return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);
            return bulk_begin_crc(SLCAN_BULK_EVT_RECORD_READY);
        }
        if (b == SLCAN_BIN_TYPE_DEVICE_INFO)
        {
            if (!bulk_append(b))
                return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);
            return bulk_begin_crc(SLCAN_BULK_EVT_RECORD_READY);
        }
        if (b == SLCAN_BIN_TYPE_UART_STATS_QUERY)
        {
            if (!bulk_append(b))
                return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);
            return bulk_begin_crc(SLCAN_BULK_EVT_RECORD_READY);
        }
        if (b == SLCAN_BIN_TYPE_UART_FLOW)
        {
            if (!bulk_append(b))
                return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);
            bulk_type = b;
            bulk_fixed_left = 1U; // mode
            bulk_state = BULK_ST_FIXED;
            return SLCAN_BULK_EVT_NONE;
        }
        if (b == SLCAN_BIN_TYPE_TIMESYNC)
        {
            if (!bulk_append(b))
                return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);
            bulk_type = b;
            bulk_fixed_left = 4U; // host_ms
            bulk_state = BULK_ST_FIXED;
            return SLCAN_BULK_EVT_NONE;
        }
        if (b == SLCAN_BIN_TYPE_ERR_ACK)
        {
            if (!bulk_append(b))
                return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);
            bulk_type = b;
            bulk_fixed_left = 8U; // event/bus_state/tec/rec/timestamp
            bulk_state = BULK_ST_FIXED;
            return SLCAN_BULK_EVT_NONE;
        }
        if (b == SLCAN_BIN_TYPE_AUTOBAUD)
        {
            if (!bulk_append(b))
                return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);
            bulk_type = b;
            bulk_fixed_left = 2U; // timeout_ms
            bulk_state = BULK_ST_FIXED;
            return SLCAN_BULK_EVT_NONE;
        }
        if (b == SLCAN_BIN_TYPE_FILTER)
        {
            if (!bulk_append(b))
                return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);
            bulk_type = b;
            bulk_fixed_left = 12U; // std id/mask + ext id/mask
            bulk_state = BULK_ST_FIXED;
            return SLCAN_BULK_EVT_NONE;
        }
        if ((b == SLCAN_BIN_TYPE_TX_BATCH) ||
            (b == SLCAN_BIN_TYPE_RX_REPORT))
        {
            if (!bulk_append(b))
                return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);
            bulk_type = b;
            bulk_state = BULK_ST_COUNT;
            return SLCAN_BULK_EVT_NONE;
        }
        return bulk_fail(SLCAN_BIN_ERRC_TYPE, b);

    case BULK_ST_COUNT:
        if ((b == 0U) || (b > SLCAN_BIN_MAX_BATCH))
            return bulk_fail(SLCAN_BIN_ERRC_COUNT, b);
        if (!bulk_append(b))
            return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);

        bulk_records_left = b;
        bulk_hdr_index = 0U;
        bulk_state = BULK_ST_REC_HDR;
        return SLCAN_BULK_EVT_NONE;

    case BULK_ST_FIXED:
        if (!bulk_append(b))
            return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);

        if (bulk_fixed_left > 0U)
            bulk_fixed_left--;

        if (bulk_fixed_left == 0U)
            return bulk_begin_crc(SLCAN_BULK_EVT_RECORD_READY);

        return SLCAN_BULK_EVT_NONE;

    case BULK_ST_ENTER_VER:
        if (!bulk_append(b))
            return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);

        if (b != SLCAN_BIN_PROTO_V2)
            return bulk_fail(SLCAN_BIN_ERRC_PROTO, b);

        bulk_state = BULK_ST_ENTER_FLAGS;
        return SLCAN_BULK_EVT_NONE;

    case BULK_ST_ENTER_FLAGS:
        if (!bulk_append(b))
            return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);

        if (b != 0U)
            return bulk_fail(SLCAN_BIN_ERRC_FLAGS, b);

        return bulk_begin_crc(SLCAN_BULK_EVT_ENTER);

    case BULK_ST_REC_HDR:
        if (!bulk_append(b))
            return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);

        if (bulk_hdr_index == 0U)
        {
            bulk_flags = b;
            bulk_hdr_index = 1U;
            return SLCAN_BULK_EVT_NONE;
        }

        if (bulk_hdr_index == 1U)
        {
            int32_t payload;

            bulk_dlc = b;
            bulk_hdr_index = 2U;

            payload = slcan_bin_payload_len(bulk_flags, bulk_dlc);
            if (payload < 0)
                return bulk_fail(slcan_bin_error_code(payload), b);

            // RX 记录的 TS 位非法：RX 时间戳无条件存在
            if ((bulk_type == SLCAN_BIN_TYPE_RX_REPORT) &&
                ((bulk_flags & SLCAN_BIN_FLAG_TS) != 0U))
                return bulk_fail(SLCAN_BIN_ERRC_FLAGS, b);

            bulk_payload_left = payload;
            return SLCAN_BULK_EVT_NONE;
        }

        bulk_hdr_index++;
        if (bulk_hdr_index < 6U)
            return SLCAN_BULK_EVT_NONE;

        return bulk_header_done();

    case BULK_ST_REC_TS:
        if (!bulk_append(b))
            return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);

        if (bulk_ts_left > 0U)
            bulk_ts_left--;

        if (bulk_ts_left == 0U)
        {
            if (bulk_payload_left > 0)
                bulk_state = BULK_ST_REC_DATA;
            else
                return bulk_record_done();
        }
        return SLCAN_BULK_EVT_NONE;

    case BULK_ST_REC_DATA:
        if (!bulk_append(b))
            return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);

        if (bulk_payload_left > 0)
            bulk_payload_left--;

        if (bulk_payload_left == 0)
            return bulk_record_done();

        return SLCAN_BULK_EVT_NONE;

    case BULK_ST_CRC:
        if (!bulk_append(b))
            return bulk_fail(SLCAN_BIN_ERRC_CAPACITY, b);

        if (bulk_crc_left > 0U)
            bulk_crc_left--;

        if (bulk_crc_left == 0U)
            return bulk_crc_done();

        return SLCAN_BULK_EVT_NONE;

    default:
        bulk_reset_state();
        bulk_last_error = SLCAN_BIN_ERRC_SYNC;
        return SLCAN_BULK_EVT_ERROR;
    }
}
