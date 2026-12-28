/*
 * Host-side test for the binary bulk-mode receive state machine (slcan_bulk).
 *
 * Pure logic: no STM32 HAL / FreeRTOS dependencies. The state machine is fed
 * byte-by-byte exactly as usbrxTask() would feed it after USB CDC framing.
 *
 * Build and run (from the repository root):
 *   clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
 *     -I firmware/Source/App \
 *     -o /tmp/slcan_bulk_test \
 *     tests/host/slcan_bulk_test.c \
 *     firmware/Source/App/slcan_bulk.c firmware/Source/App/slcan_bin.c
 *   /tmp/slcan_bulk_test
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "slcan_bulk.h"
#include "slcan_bin.h"

static int failures;

static void check(int cond, const char *what)
{
    if (!cond)
    {
        failures++;
        printf("FAIL: %s\n", what);
    }
}

static void check_i32(int32_t actual, int32_t expected, const char *what)
{
    if (actual != expected)
    {
        failures++;
        printf("FAIL: %s (expected %d, got %d)\n", what, (int)expected,
               (int)actual);
    }
}

/* --- deterministic PRNG (xorshift32) ----------------------------------- */

static uint32_t rng_state;

static uint32_t rng_next(void)
{
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

/* --- helpers ----------------------------------------------------------- */

static void fill_data(slcan_bin_frame_t *frame, uint8_t seed)
{
    for (unsigned i = 0; i < SLCAN_BIN_MAX_DATA; i++)
    {
        frame->data[i] = (uint8_t)(seed + i * 7U);
    }
}

static void make_frame(slcan_bin_frame_t *frame, uint8_t flags, uint8_t dlc,
                       uint32_t id, uint32_t timestamp, uint8_t seed)
{
    memset(frame, 0, sizeof(*frame));
    frame->flags = flags;
    frame->dlc = dlc;
    frame->id = id;
    frame->timestamp = timestamp;
    fill_data(frame, seed);
}

static int frame_equal(const slcan_bin_frame_t *expected,
                       const slcan_bin_frame_t *actual, int timestamp_present)
{
    int32_t payload = slcan_bin_payload_len(expected->flags, expected->dlc);
    if (payload < 0)
        return 0;
    if (actual->flags != expected->flags || actual->dlc != expected->dlc ||
        actual->id != expected->id)
        return 0;
    if (timestamp_present)
    {
        if (actual->timestamp != expected->timestamp)
            return 0;
    }
    else if (actual->timestamp != 0U)
    {
        return 0;
    }
    if (payload > 0 &&
        memcmp(actual->data, expected->data, (size_t)payload) != 0)
        return 0;
    return 1;
}

/*
 * 逐字节喂入，返回事件个数；events 可为 NULL。
 * 每次事件都检查记录长度上界。
 */
static int feed_stream(const uint8_t *buf, size_t len,
                       slcan_bulk_event_t *events, int max_events)
{
    int count = 0;

    for (size_t i = 0; i < len; i++)
    {
        slcan_bulk_event_t evt = slcan_bulk_feed(buf[i]);

        check(slcan_bulk_record_length() <= SLCAN_BULK_BUF_SIZE,
              "record length <= buffer size");

        if (evt != SLCAN_BULK_EVT_NONE)
        {
            if (events != NULL && count < max_events)
                events[count] = evt;
            count++;
        }
    }

    if (events != NULL && count > max_events)
    {
        failures++;
        printf("FAIL: too many events (%d > %d)\n", count, max_events);
    }

    return count;
}

/* --- basic control records -------------------------------------------- */

static void test_enter_exit(void)
{
    const uint8_t enter[] = {SLCAN_BIN_MAGIC, SLCAN_BIN_TYPE_ENTER};
    const uint8_t exit_rec[] = {SLCAN_BIN_MAGIC, SLCAN_BIN_TYPE_EXIT};
    slcan_bulk_event_t events[4];
    uint8_t copy[8];

    printf("case: enter/exit control records\n");

    slcan_bulk_init();
    check(slcan_bulk_feed(enter[0]) == SLCAN_BULK_EVT_NONE,
          "enter first byte -> NONE");
    check(slcan_bulk_feed(enter[1]) == SLCAN_BULK_EVT_ENTER,
          "enter second byte -> ENTER");
    check(slcan_bulk_record_length() == 2U, "enter record length == 2");
    check(slcan_bulk_record_type() == SLCAN_BIN_TYPE_ENTER,
          "enter record type");
    check(slcan_bulk_get_record(copy, sizeof(copy)) == 2U,
          "enter record copy length");
    check(memcmp(copy, enter, 2) == 0, "enter record copy content");
    check(slcan_bulk_get_record(copy, 1U) == 0U, "enter copy caps at 1");
    check(!slcan_bulk_has_partial(), "enter leaves no partial frame");

    slcan_bulk_init();
    check(feed_stream(exit_rec, sizeof(exit_rec), events, 4) == 1,
          "exit produces one event");
    check(events[0] == SLCAN_BULK_EVT_EXIT, "exit event");
    check(slcan_bulk_record_type() == SLCAN_BIN_TYPE_EXIT, "exit record type");

    /* 没有完整记录时 get_record 返回 0 */
    slcan_bulk_init();
    check(slcan_bulk_get_record(copy, sizeof(copy)) == 0U,
          "no record -> get_record 0");
    check(slcan_bulk_record_length() == 0U, "no record -> length 0");
    check(slcan_bulk_record_type() == 0U, "no record -> type 0");
}

static void test_stats_query(void)
{
    const uint8_t query[] = {SLCAN_BIN_MAGIC, SLCAN_BIN_TYPE_STATS_QUERY};

    printf("case: stats query record\n");

    slcan_bulk_init();
    check(slcan_bulk_feed(query[0]) == SLCAN_BULK_EVT_NONE,
          "stats first byte -> NONE");
    check(slcan_bulk_feed(query[1]) == SLCAN_BULK_EVT_RECORD_READY,
          "stats query -> RECORD_READY");
    check(slcan_bulk_record_length() == 2U, "stats query length == 2");
    check(slcan_bulk_record_type() == SLCAN_BIN_TYPE_STATS_QUERY,
          "stats query type");
    check(slcan_bin_decode_stats_request(slcan_bulk_record_ptr(), 2U,
                                         SLCAN_BIN_PROTO_V1) ==
              SLCAN_BIN_OK,
          "stats query decodes");
}

/* --- TX / RX records --------------------------------------------------- */

static slcan_bin_frame_t tx_frames[4];
static slcan_bin_frame_t rx_frame;
static slcan_bin_frame_t decoded[4];

static size_t build_tx_batch(uint8_t *buf, size_t cap, uint8_t proto)
{
    uint8_t seed = 0x10;

    make_frame(&tx_frames[0], 0, 8, 0x123, 0, seed++);
    make_frame(&tx_frames[1], SLCAN_BIN_FLAG_EXT | SLCAN_BIN_FLAG_FD |
                                  SLCAN_BIN_FLAG_BRS | SLCAN_BIN_FLAG_ESI,
               15, 0x1ABCDE, 0, seed++);
    make_frame(&tx_frames[2], SLCAN_BIN_FLAG_RTR, 8, 0x055, 0, seed++);
    make_frame(&tx_frames[3], SLCAN_BIN_FLAG_TS, 2, 0x001, 0xAABBCCDDU,
               seed++);

    int32_t len = slcan_bin_encode_tx_batch(buf, cap, tx_frames, 4, proto);
    if (len < 0)
    {
        failures++;
        printf("FAIL: build_tx_batch encode %d\n", (int)len);
        return 0;
    }
    return (size_t)len;
}

static void test_tx_batch_byte_by_byte(void)
{
    uint8_t wire[400];
    uint8_t copy[400];
    size_t wire_len;
    int events;
    slcan_bulk_event_t evt = SLCAN_BULK_EVT_NONE;

    printf("case: TX batch fed byte-by-byte\n");

    wire_len = build_tx_batch(wire, sizeof(wire), SLCAN_BIN_PROTO_V1);
    check(wire_len == 105U, "TX batch wire length == 105");

    slcan_bulk_init();
    for (size_t i = 0; i < wire_len; i++)
    {
        slcan_bulk_event_t cur = slcan_bulk_feed(wire[i]);

        if (i + 1U < wire_len)
        {
            check(cur == SLCAN_BULK_EVT_NONE,
                  "TX batch partial feed -> NONE");
        }
        else
        {
            evt = cur;
        }
    }

    check(evt == SLCAN_BULK_EVT_RECORD_READY, "TX batch final -> RECORD_READY");
    check(slcan_bulk_record_length() == wire_len, "TX batch record length");
    check(slcan_bulk_record_type() == SLCAN_BIN_TYPE_TX_BATCH,
          "TX batch record type");
    events = (int)slcan_bulk_get_record(copy, sizeof(copy));
    check_i32(events, (int32_t)wire_len, "TX batch get_record length");
    check(memcmp(copy, wire, wire_len) == 0, "TX batch record content");

    int32_t count = slcan_bin_decode_tx_batch(copy, wire_len, decoded, 4,
                                              SLCAN_BIN_PROTO_V1);
    check_i32(count, 4, "TX batch decodes 4 records");
    for (int i = 0; i < 4; i++)
    {
        check(frame_equal(&tx_frames[i], &decoded[i],
                          (tx_frames[i].flags & SLCAN_BIN_FLAG_TS) != 0U),
              "TX batch frame round-trip");
    }

    check(slcan_bulk_get_record(copy, wire_len - 1U) == 0U,
          "get_record rejects short capacity");
}

static void test_rx_record_byte_by_byte(void)
{
    uint8_t wire[128];
    size_t wire_len;
    slcan_bulk_event_t evt = SLCAN_BULK_EVT_NONE;

    printf("case: RX report fed byte-by-byte\n");

    make_frame(&rx_frame, SLCAN_BIN_FLAG_EXT | SLCAN_BIN_FLAG_FD |
                              SLCAN_BIN_FLAG_BRS,
               9, 0x1ABCDE, 0x12345678U, 0x77);
    int32_t encoded = slcan_bin_encode_rx_record(wire, sizeof(wire), &rx_frame,
                                                 SLCAN_BIN_PROTO_V1);
    check(encoded > 0, "RX record encodes");
    wire_len = (size_t)encoded;

    slcan_bulk_init();
    for (size_t i = 0; i < wire_len; i++)
    {
        slcan_bulk_event_t cur = slcan_bulk_feed(wire[i]);

        if (i + 1U < wire_len)
            check(cur == SLCAN_BULK_EVT_NONE, "RX partial feed -> NONE");
        else
            evt = cur;
    }

    check(evt == SLCAN_BULK_EVT_RECORD_READY, "RX final -> RECORD_READY");
    check(slcan_bulk_record_type() == SLCAN_BIN_TYPE_RX_REPORT,
          "RX record type");

    int32_t count = slcan_bin_decode_rx_report(
        slcan_bulk_record_ptr(), slcan_bulk_record_length(), decoded, 4,
        SLCAN_BIN_PROTO_V1);
    check_i32(count, 1, "RX record decodes");
    check(frame_equal(&rx_frame, &decoded[0], 1), "RX frame round-trip");

    /* RX 记录带 TS 标志必须被状态机拒绝（时间戳无条件存在） */
    wire[3] |= SLCAN_BIN_FLAG_TS;
    slcan_bulk_init();
    evt = SLCAN_BULK_EVT_NONE;
    for (size_t i = 0; i < 5U; i++) /* magic/type/count/flags/dlc */
    {
        slcan_bulk_event_t cur = slcan_bulk_feed(wire[i]);
        if (cur != SLCAN_BULK_EVT_NONE)
            evt = cur;
    }
    check(evt == SLCAN_BULK_EVT_ERROR, "RX TS flag -> ERROR");
    check(slcan_bulk_last_error() == SLCAN_BIN_ERRC_FLAGS,
          "RX TS flag error code");
}

/* --- fragmentation and multiple records ------------------------------- */

static void test_fragmented_and_multiple(void)
{
    uint8_t stream[1024];
    size_t offset = 0;
    size_t tx_len;
    slcan_bulk_event_t events[8];
    int event_count;

    printf("case: multiple records in one stream (chunked feed)\n");

    stream[offset++] = SLCAN_BIN_MAGIC;
    stream[offset++] = SLCAN_BIN_TYPE_ENTER;
    stream[offset++] = SLCAN_BIN_MAGIC;
    stream[offset++] = SLCAN_BIN_TYPE_STATS_QUERY;

    tx_len = build_tx_batch(&stream[offset], sizeof(stream) - offset,
                            SLCAN_BIN_PROTO_V1);
    check(tx_len > 0, "embedded TX batch encodes");
    offset += tx_len;

    stream[offset++] = SLCAN_BIN_MAGIC;
    stream[offset++] = SLCAN_BIN_TYPE_EXIT;

    slcan_bulk_init();
    event_count = feed_stream(stream, offset, events, 8);
    check_i32(event_count, 4, "four events in stream");
    check(events[0] == SLCAN_BULK_EVT_ENTER, "event 0 == ENTER");
    check(events[1] == SLCAN_BULK_EVT_RECORD_READY, "event 1 == stats");
    check(events[2] == SLCAN_BULK_EVT_RECORD_READY, "event 2 == TX batch");
    check(events[3] == SLCAN_BULK_EVT_EXIT, "event 3 == EXIT");

    /* 随机分片喂入结果必须一致（feed 本身无包边界假设） */
    rng_state = 0x12345678U;
    slcan_bulk_init();
    event_count = 0;
    size_t pos = 0;
    while (pos < offset)
    {
        size_t chunk = 1U + (rng_next() % 23U);
        if (chunk > offset - pos)
            chunk = offset - pos;

        for (size_t i = 0; i < chunk; i++)
        {
            slcan_bulk_event_t evt = slcan_bulk_feed(stream[pos + i]);
            if (evt != SLCAN_BULK_EVT_NONE)
                event_count++;
        }
        pos += chunk;
    }
    check_i32(event_count, 4, "chunked feed yields four events");
    check(!slcan_bulk_has_partial(), "chunked feed ends clean");
}

/* --- malformed input and resynchronization ---------------------------- */

static void test_malformed_and_resync(void)
{
    const uint8_t bad_magic[] = {0x54U, 0x55U, 0x03U};
    const uint8_t bad_type[] = {0x55U, 0x42U};
    const uint8_t bad_count[] = {0x55U, 0x01U, 0x00U};
    const uint8_t bad_flags[] = {0x55U, 0x01U, 0x01U, 0x80U, 0x00U};
    const uint8_t bad_dlc[] = {0x55U, 0x01U, 0x01U, 0x00U, 0x09U};
    const uint8_t type_resync[] = {0x55U, 0x55U, 0x03U};
    const uint8_t valid_query[] = {0x55U, 0x03U};
    const uint8_t partial_tx[] = {0x55U, 0x01U, 0x02U, 0x00U, 0x08U, 0x00U};
    slcan_bulk_event_t events[8];
    uint8_t copy[8];

    printf("case: malformed records and magic rescan\n");

    /* magic 不匹配时静默扫描，不产生 ERROR */
    slcan_bulk_init();
    check(feed_stream(bad_magic, sizeof(bad_magic), events, 8) == 1,
          "bad magic yields one event (later stats query)");
    check(events[0] == SLCAN_BULK_EVT_RECORD_READY,
          "bad magic resyncs to stats query");

    slcan_bulk_init();
    check(feed_stream(bad_type, sizeof(bad_type), events, 8) == 1,
          "bad type yields one ERROR");
    check(events[0] == SLCAN_BULK_EVT_ERROR, "bad type event");
    check(slcan_bulk_last_error() == SLCAN_BIN_ERRC_TYPE,
          "bad type error code");

    slcan_bulk_init();
    check(feed_stream(bad_count, sizeof(bad_count), events, 8) == 1,
          "count 0 yields one ERROR");
    check(events[0] == SLCAN_BULK_EVT_ERROR, "bad count event");
    check(slcan_bulk_last_error() == SLCAN_BIN_ERRC_COUNT,
          "bad count error code");

    slcan_bulk_init();
    check(feed_stream(bad_flags, sizeof(bad_flags), events, 8) == 1,
          "reserved flags yield one ERROR");
    check(events[0] == SLCAN_BULK_EVT_ERROR, "bad flags event");
    check(slcan_bulk_last_error() == SLCAN_BIN_ERRC_FLAGS,
          "bad flags error code");

    slcan_bulk_init();
    check(feed_stream(bad_dlc, sizeof(bad_dlc), events, 8) == 1,
          "classic DLC 9 yields one ERROR");
    check(events[0] == SLCAN_BULK_EVT_ERROR, "bad dlc event");
    check(slcan_bulk_last_error() == SLCAN_BIN_ERRC_DLC,
          "bad dlc error code");

    /* 出错字节本身是 magic：立即作为新帧起点 */
    slcan_bulk_init();
    check(feed_stream(type_resync, sizeof(type_resync), events, 8) == 2,
          "0x55 0x55 0x03 yields ERROR + stats");
    check(events[0] == SLCAN_BULK_EVT_ERROR, "type resync ERROR");
    check(events[1] == SLCAN_BULK_EVT_RECORD_READY, "type resync stats");
    check(slcan_bulk_record_length() == 2U, "type resync record length");

    /* 错误后下一条合法记录可恢复 */
    slcan_bulk_init();
    check(feed_stream(bad_type, sizeof(bad_type), events, 8) == 1,
          "bad type ERROR before recovery");
    check(feed_stream(valid_query, sizeof(valid_query), events, 8) == 1,
          "valid query after error");
    check(events[0] == SLCAN_BULK_EVT_RECORD_READY, "recovered to stats");

    /* 半帧停滞 -> reset -> 重新同步 */
    slcan_bulk_init();
    check(feed_stream(partial_tx, sizeof(partial_tx), NULL, 0) == 0,
          "partial TX produces no event");
    check(slcan_bulk_has_partial(), "partial TX has partial frame");
    slcan_bulk_reset();
    check(!slcan_bulk_has_partial(), "reset clears partial frame");
    check(slcan_bulk_last_error() == SLCAN_BIN_ERRC_SYNC,
          "reset records sync error");
    check(feed_stream(valid_query, sizeof(valid_query), events, 8) == 1,
          "valid query after timeout reset");
    check(events[0] == SLCAN_BULK_EVT_RECORD_READY,
          "timeout reset resyncs");
    check(slcan_bulk_get_record(copy, sizeof(copy)) == 2U,
          "post-reset record copy");
    check(memcmp(copy, valid_query, 2) == 0, "post-reset record content");

    /* ERROR 复位后不能再暴露“上一条完整记录”的长度/内容 */
    slcan_bulk_init();
    check(feed_stream(valid_query, sizeof(valid_query), events, 8) == 1,
          "valid query before error");
    check(slcan_bulk_record_length() == 2U, "record visible before error");
    check(feed_stream(bad_count, sizeof(bad_count), events, 8) == 1,
          "bad count ERROR after valid record");
    check(slcan_bulk_record_length() == 0U,
          "error clears last-record length");
    check(slcan_bulk_get_record(copy, sizeof(copy)) == 0U,
          "error clears last-record copy");
}

/* --- buffer capacity --------------------------------------------------- */

static void test_max_size_batch(void)
{
    slcan_bin_frame_t frames[4];
    uint8_t wire[400];
    size_t wire_len;
    slcan_bulk_event_t evt;
    int32_t encoded;
    int32_t count;

    printf("case: maximum-size batch v1/v2 (4 x FD 64B + timestamp)\n");

    for (int i = 0; i < 4; i++)
    {
        make_frame(&frames[i], SLCAN_BIN_FLAG_FD | SLCAN_BIN_FLAG_TS, 15,
                   0x100 + (uint32_t)i, 0x11111111U + (uint32_t)i,
                   (uint8_t)(0x20 + i));
    }

    /* v1：299 B = SLCAN_BULK_BUF_SIZE - 2 */
    slcan_bulk_set_proto(SLCAN_BIN_PROTO_V1);
    encoded = slcan_bin_encode_tx_batch(wire, sizeof(wire), frames, 4,
                                        SLCAN_BIN_PROTO_V1);
    check_i32(encoded, (int32_t)(SLCAN_BULK_BUF_SIZE - SLCAN_BIN_CRC_LEN),
              "v1 max batch length == 299");
    wire_len = (size_t)encoded;

    evt = SLCAN_BULK_EVT_NONE;
    slcan_bulk_init();
    for (size_t i = 0; i < wire_len; i++)
    {
        slcan_bulk_event_t cur = slcan_bulk_feed(wire[i]);
        if (cur != SLCAN_BULK_EVT_NONE)
            evt = cur;
    }
    check(evt == SLCAN_BULK_EVT_RECORD_READY, "v1 max batch -> RECORD_READY");
    check(slcan_bulk_record_length() == wire_len, "v1 max batch record length");

    count = slcan_bin_decode_tx_batch(slcan_bulk_record_ptr(),
                                      slcan_bulk_record_length(), decoded, 4,
                                      SLCAN_BIN_PROTO_V1);
    check_i32(count, 4, "v1 max batch decodes 4 frames");
    check(frame_equal(&frames[0], &decoded[0], 1), "v1 max batch frame 0");
    check(frame_equal(&frames[3], &decoded[3], 1), "v1 max batch frame 3");

    /* v2：301 B = SLCAN_BULK_BUF_SIZE */
    slcan_bulk_set_proto(SLCAN_BIN_PROTO_V2);
    encoded = slcan_bin_encode_tx_batch(wire, sizeof(wire), frames, 4,
                                        SLCAN_BIN_PROTO_V2);
    check_i32(encoded, (int32_t)SLCAN_BULK_BUF_SIZE,
              "v2 max batch length == SLCAN_BULK_BUF_SIZE");
    wire_len = (size_t)encoded;

    evt = SLCAN_BULK_EVT_NONE;
    slcan_bulk_init();
    for (size_t i = 0; i < wire_len; i++)
    {
        slcan_bulk_event_t cur = slcan_bulk_feed(wire[i]);
        if (cur != SLCAN_BULK_EVT_NONE)
            evt = cur;
    }
    check(evt == SLCAN_BULK_EVT_RECORD_READY, "v2 max batch -> RECORD_READY");
    check(slcan_bulk_record_length() == SLCAN_BULK_BUF_SIZE,
          "v2 max batch record length");

    count = slcan_bin_decode_tx_batch(slcan_bulk_record_ptr(),
                                      slcan_bulk_record_length(), decoded, 4,
                                      SLCAN_BIN_PROTO_V2);
    check_i32(count, 4, "v2 max batch decodes 4 frames");
    check(frame_equal(&frames[0], &decoded[0], 1), "v2 max batch frame 0");
    check(frame_equal(&frames[3], &decoded[3], 1), "v2 max batch frame 3");

    /* count = MAX_BATCH + 1 必须被拒绝（缓冲不会溢出） */
    slcan_bulk_set_proto(SLCAN_BIN_PROTO_V1);
    wire[2] = (uint8_t)(SLCAN_BIN_MAX_BATCH + 1U);
    slcan_bulk_init();
    evt = SLCAN_BULK_EVT_NONE;
    for (size_t i = 0; i < 3U; i++)
    {
        slcan_bulk_event_t cur = slcan_bulk_feed(wire[i]);
        if (cur != SLCAN_BULK_EVT_NONE)
            evt = cur;
    }
    check(evt == SLCAN_BULK_EVT_ERROR, "count 5 -> ERROR");
    check(slcan_bulk_last_error() == SLCAN_BIN_ERRC_COUNT,
          "count 5 error code");
}

/* --- protocol v2 ------------------------------------------------------- */

static void test_v2_enter_exit_and_fixed_records(void)
{
    uint8_t wire[64];
    int32_t len;
    slcan_bulk_event_t evt;
    uint8_t proto;
    uint8_t flags;

    printf("case: v2 enter/exit/stats/autobaud/filter framing\n");

    /* v2 enter */
    len = slcan_bin_encode_enter(wire, sizeof(wire), SLCAN_BIN_PROTO_V2, 0U);
    check_i32(len, 6, "v2 enter encodes 6 bytes");
    check(slcan_bin_decode_enter(wire, (size_t)len, &proto, &flags) ==
              SLCAN_BIN_OK,
          "v2 enter decodes");
    check(proto == SLCAN_BIN_PROTO_V2, "v2 enter proto");

    slcan_bulk_set_proto(SLCAN_BIN_PROTO_V2);
    slcan_bulk_init();
    evt = SLCAN_BULK_EVT_NONE;
    for (int32_t i = 0; i < len; i++)
        evt = slcan_bulk_feed(wire[i]);
    check(evt == SLCAN_BULK_EVT_ENTER, "v2 enter -> ENTER");
    check(slcan_bulk_record_length() == (size_t)len, "v2 enter record length");

    /* v2 exit */
    len = slcan_bin_encode_exit(wire, sizeof(wire), SLCAN_BIN_PROTO_V2);
    check_i32(len, 4, "v2 exit encodes 4 bytes");
    slcan_bulk_init();
    evt = SLCAN_BULK_EVT_NONE;
    for (int32_t i = 0; i < len; i++)
        evt = slcan_bulk_feed(wire[i]);
    check(evt == SLCAN_BULK_EVT_EXIT, "v2 exit -> EXIT");
    check(slcan_bulk_record_length() == (size_t)len, "v2 exit record length");

    /* v2 stats query */
    len = slcan_bin_encode_stats_request(wire, sizeof(wire),
                                         SLCAN_BIN_PROTO_V2);
    slcan_bulk_init();
    evt = SLCAN_BULK_EVT_NONE;
    for (int32_t i = 0; i < len; i++)
        evt = slcan_bulk_feed(wire[i]);
    check(evt == SLCAN_BULK_EVT_RECORD_READY, "v2 stats -> RECORD_READY");
    check(slcan_bulk_record_type() == SLCAN_BIN_TYPE_STATS_QUERY,
          "v2 stats type");
    check_i32(slcan_bin_decode_stats_request(
                  slcan_bulk_record_ptr(), slcan_bulk_record_length(),
                  SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_OK, "v2 stats query decodes");

    /* v2 autobaud request（2 字节 timeout + CRC） */
    slcan_bin_autobaud_request_t request = {100U};
    len = slcan_bin_encode_autobaud_request(wire, sizeof(wire), &request,
                                            SLCAN_BIN_PROTO_V2);
    check_i32(len, 6, "v2 autobaud request length == 6");
    slcan_bulk_init();
    evt = SLCAN_BULK_EVT_NONE;
    for (int32_t i = 0; i < len; i++)
        evt = slcan_bulk_feed(wire[i]);
    check(evt == SLCAN_BULK_EVT_RECORD_READY, "v2 autobaud -> RECORD_READY");
    check(slcan_bulk_record_type() == SLCAN_BIN_TYPE_AUTOBAUD,
          "v2 autobaud type");
    check_i32(slcan_bin_decode_autobaud_request(
                  slcan_bulk_record_ptr(), slcan_bulk_record_length(), &request,
                  SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_OK, "v2 autobaud request decodes");

    /* v2 filter request（12 字节负载 + CRC） */
    slcan_bin_filter_t filter = {0x123U, 0x7FFU, 0x1ABCDE00U, 0x1FFFFFFFU};
    len = slcan_bin_encode_filter_request(wire, sizeof(wire), &filter,
                                          SLCAN_BIN_PROTO_V2);
    check_i32(len, 16, "v2 filter request length == 16");
    slcan_bulk_init();
    evt = SLCAN_BULK_EVT_NONE;
    for (int32_t i = 0; i < len; i++)
        evt = slcan_bulk_feed(wire[i]);
    check(evt == SLCAN_BULK_EVT_RECORD_READY, "v2 filter -> RECORD_READY");
    check(slcan_bulk_record_type() == SLCAN_BIN_TYPE_FILTER,
          "v2 filter type");
    check_i32(slcan_bin_decode_filter_request(
                  slcan_bulk_record_ptr(), slcan_bulk_record_length(), &filter,
                  SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_OK, "v2 filter request decodes");

    slcan_bulk_set_proto(SLCAN_BIN_PROTO_V1);
}

static void test_v2_crc_recovery(void)
{
    uint8_t wire[400];
    uint8_t query[8];
    size_t wire_len;
    int32_t len;
    slcan_bulk_event_t evt;
    int32_t before;
    int32_t after;

    printf("case: v2 CRC failure counter and resync\n");

    slcan_bulk_set_proto(SLCAN_BIN_PROTO_V2);
    wire_len = build_tx_batch(wire, sizeof(wire), SLCAN_BIN_PROTO_V2);
    check(wire_len == 107U, "v2 TX batch wire length == 107");

    slcan_bulk_init();
    evt = SLCAN_BULK_EVT_NONE;
    for (size_t i = 0; i < wire_len; i++)
    {
        slcan_bulk_event_t cur = slcan_bulk_feed(wire[i]);
        if (cur != SLCAN_BULK_EVT_NONE)
            evt = cur;
    }
    check(evt == SLCAN_BULK_EVT_RECORD_READY, "v2 TX batch -> RECORD_READY");
    check_i32(slcan_bin_decode_tx_batch(
                  slcan_bulk_record_ptr(), slcan_bulk_record_length(), decoded,
                  4, SLCAN_BIN_PROTO_V2),
              4, "v2 TX batch decodes");

    before = (int32_t)slcan_bulk_crc_error_count();
    wire[9] ^= 0x01U; /* 第一帧数据区单比特错误 */
    slcan_bulk_init();
    evt = SLCAN_BULK_EVT_NONE;
    for (size_t i = 0; i < wire_len; i++)
    {
        slcan_bulk_event_t cur = slcan_bulk_feed(wire[i]);
        if (cur != SLCAN_BULK_EVT_NONE)
            evt = cur;
    }
    check(evt == SLCAN_BULK_EVT_ERROR, "corrupt v2 batch -> ERROR");
    check(slcan_bulk_last_error() == SLCAN_BIN_ERRC_CRC,
          "corrupt v2 batch error code == CRC");
    after = (int32_t)slcan_bulk_crc_error_count();
    check(after == before + 1, "crc_error_count incremented");

    /* 坏包之后紧密跟随的合法记录必须能被重新同步 */
    len = slcan_bin_encode_stats_request(query, sizeof(query),
                                         SLCAN_BIN_PROTO_V2);
    evt = SLCAN_BULK_EVT_NONE;
    for (int32_t i = 0; i < len; i++)
    {
        slcan_bulk_event_t cur = slcan_bulk_feed(query[i]);
        if (cur != SLCAN_BULK_EVT_NONE)
            evt = cur;
    }
    check(evt == SLCAN_BULK_EVT_RECORD_READY, "valid record after CRC error");
    check(slcan_bulk_record_type() == SLCAN_BIN_TYPE_STATS_QUERY,
          "post-CRC-error record type");

    /* 显式 note 接口（进入协商失败时使用） */
    before = (int32_t)slcan_bulk_crc_error_count();
    slcan_bulk_note_crc_error();
    check((int32_t)slcan_bulk_crc_error_count() == before + 1,
          "note_crc_error increments counter");

    slcan_bulk_set_proto(SLCAN_BIN_PROTO_V1);
}

/* --- fuzzing ----------------------------------------------------------- */

static void test_phase4_records(void)
{
    static const uint8_t protos[2] = {SLCAN_BIN_PROTO_V1, SLCAN_BIN_PROTO_V2};
    slcan_bin_timesync_request_t request = {0x11223344U};
    slcan_bin_timesync_request_t request_out;
    slcan_bin_error_event_t event = {
        SLCAN_BIN_ERR_EVT_BUS_OFF, SLCAN_BIN_BUS_STATE_OFF, 255U, 0U,
        0x12345678U};
    slcan_bin_error_event_t event_out;
    uint8_t record[64];
    uint8_t stream[128];

    printf("case: phase 4/7 records (0x08/0x09/0x0A/0x87) framing\n");

    for (unsigned p = 0; p < 2U; p++)
    {
        uint8_t proto = protos[p];
        size_t crc = (proto == SLCAN_BIN_PROTO_V2) ? SLCAN_BIN_CRC_LEN : 0U;
        int32_t len;
        int count;
        size_t offset = 0;

        slcan_bulk_set_proto(proto);

        /* 0x08 总线统计查询 */
        slcan_bulk_init();
        len = slcan_bin_encode_bus_stats_request(record, sizeof(record),
                                                 proto);
        check(len > 0, "bus stats query encode");
        count = feed_stream(record, (size_t)len, NULL, 0);
        check_i32(count, 1, "bus stats query yields one record");
        check(slcan_bulk_record_type() == SLCAN_BIN_TYPE_BUS_STATS_QUERY,
              "bus stats query type");
        check(slcan_bulk_record_length() == (size_t)(2 + crc),
              "bus stats query record length");
        check_i32(slcan_bin_decode_bus_stats_request(
                      slcan_bulk_record_ptr(), slcan_bulk_record_length(),
                      proto),
                  SLCAN_BIN_OK, "bus stats query decodable");

        /* 0x0A 设备信息查询 */
        slcan_bulk_init();
        len = slcan_bin_encode_device_info_request(record, sizeof(record),
                                                   proto);
        check(len > 0, "device info query encode");
        count = feed_stream(record, (size_t)len, NULL, 0);
        check_i32(count, 1, "device info query yields one record");
        check(slcan_bulk_record_type() == SLCAN_BIN_TYPE_DEVICE_INFO,
              "device info query type");
        check(slcan_bulk_record_length() == (size_t)(2 + crc),
              "device info query record length");
        check_i32(slcan_bin_decode_device_info_request(
                      slcan_bulk_record_ptr(), slcan_bulk_record_length(),
                      proto),
                  SLCAN_BIN_OK, "device info query decodable");

        /* 0x0B UART 透传统计查询 */
        slcan_bulk_init();
        len = slcan_bin_encode_uart_stats_request(record, sizeof(record),
                                                  proto);
        check(len > 0, "uart stats query encode");
        count = feed_stream(record, (size_t)len, NULL, 0);
        check_i32(count, 1, "uart stats query yields one record");
        check(slcan_bulk_record_type() == SLCAN_BIN_TYPE_UART_STATS_QUERY,
              "uart stats query type");
        check(slcan_bulk_record_length() == (size_t)(2 + crc),
              "uart stats query record length");
        check_i32(slcan_bin_decode_uart_stats_request(
                      slcan_bulk_record_ptr(), slcan_bulk_record_length(),
                      proto),
                  SLCAN_BIN_OK, "uart stats query decodable");

        /* 0x0C UART 流控配置（固定 1 B mode） */
        slcan_bulk_init();
        len = slcan_bin_encode_uart_flow_request(
            record, sizeof(record), SLCAN_BIN_UART_FLOW_MODE_XON_XOFF, proto);
        check(len > 0, "uart flow request encode");
        count = feed_stream(record, (size_t)len, NULL, 0);
        check_i32(count, 1, "uart flow request yields one record");
        check(slcan_bulk_record_type() == SLCAN_BIN_TYPE_UART_FLOW,
              "uart flow request type");
        check(slcan_bulk_record_length() ==
                  (size_t)(SLCAN_BIN_UART_FLOW_WIRE_LEN + crc),
              "uart flow request record length");
        {
            uint8_t mode = 0xFFU;
            check_i32(slcan_bin_decode_uart_flow_request(
                          slcan_bulk_record_ptr(), slcan_bulk_record_length(),
                          &mode, proto),
                      SLCAN_BIN_OK, "uart flow request decodable");
            check(mode == SLCAN_BIN_UART_FLOW_MODE_XON_XOFF,
                  "uart flow request mode");
        }

        /* 0x09 时间同步请求（固定 4 B host_ms） */
        slcan_bulk_init();
        len = slcan_bin_encode_timesync_request(record, sizeof(record),
                                                &request, proto);
        check(len > 0, "timesync request encode");
        count = feed_stream(record, (size_t)len, NULL, 0);
        check_i32(count, 1, "timesync request yields one record");
        check(slcan_bulk_record_type() == SLCAN_BIN_TYPE_TIMESYNC,
              "timesync request type");
        check(slcan_bulk_record_length() ==
                  (size_t)(SLCAN_BIN_TIMESYNC_REQUEST_WIRE_LEN + crc),
              "timesync request record length");
        check_i32(slcan_bin_decode_timesync_request(
                      slcan_bulk_record_ptr(), slcan_bulk_record_length(),
                      &request_out, proto),
                  SLCAN_BIN_OK, "timesync request decodable");
        check(request_out.host_ms == request.host_ms,
              "timesync request host_ms");

        /* 0x87 错误事件确认（固定 8 B 负载） */
        slcan_bulk_init();
        len = slcan_bin_encode_error_ack(record, sizeof(record), &event,
                                         proto);
        check(len > 0, "error ack encode");
        count = feed_stream(record, (size_t)len, NULL, 0);
        check_i32(count, 1, "error ack yields one record");
        check(slcan_bulk_record_type() == SLCAN_BIN_TYPE_ERR_ACK,
              "error ack type");
        check(slcan_bulk_record_length() ==
                  (size_t)(SLCAN_BIN_ERR_EVENT_WIRE_LEN + crc),
              "error ack record length");
        check_i32(slcan_bin_decode_error_ack(
                      slcan_bulk_record_ptr(), slcan_bulk_record_length(),
                      &event_out, proto),
                  SLCAN_BIN_OK, "error ack decodable");
        check(event_out.event == event.event &&
                  event_out.bus_state == event.bus_state &&
                  event_out.tec == event.tec && event_out.rec == event.rec &&
                  event_out.timestamp == event.timestamp,
              "error ack round-trip");

        /* 0x07 是设备 -> 主机事件，主机发送应被拒绝 */
        slcan_bulk_init();
        check(slcan_bulk_feed(SLCAN_BIN_MAGIC) == SLCAN_BULK_EVT_NONE,
              "0x07 magic accepted silently");
        check(slcan_bulk_feed(SLCAN_BIN_TYPE_ERR_EVENT) ==
                  SLCAN_BULK_EVT_ERROR,
              "0x07 from host rejected");
        check(slcan_bulk_last_error() == SLCAN_BIN_ERRC_TYPE,
              "0x07 rejection code is type");

        /* 四种新记录连续出现在同一流中 */
        slcan_bulk_init();
        len = slcan_bin_encode_bus_stats_request(&stream[offset],
                                                 sizeof(stream) - offset,
                                                 proto);
        check(len > 0, "stream bus stats encode");
        offset += (size_t)len;
        len = slcan_bin_encode_device_info_request(&stream[offset],
                                                   sizeof(stream) - offset,
                                                   proto);
        check(len > 0, "stream device info encode");
        offset += (size_t)len;
        len = slcan_bin_encode_timesync_request(&stream[offset],
                                                sizeof(stream) - offset,
                                                &request, proto);
        check(len > 0, "stream timesync encode");
        offset += (size_t)len;
        len = slcan_bin_encode_error_ack(&stream[offset],
                                         sizeof(stream) - offset, &event,
                                         proto);
        check(len > 0, "stream error ack encode");
        offset += (size_t)len;
        len = slcan_bin_encode_uart_stats_request(&stream[offset],
                                                  sizeof(stream) - offset,
                                                  proto);
        check(len > 0, "stream uart stats encode");
        offset += (size_t)len;
        len = slcan_bin_encode_uart_flow_request(
            &stream[offset], sizeof(stream) - offset,
            SLCAN_BIN_UART_FLOW_MODE_NONE, proto);
        check(len > 0, "stream uart flow encode");
        offset += (size_t)len;

        count = feed_stream(stream, offset, NULL, 0);
        check_i32(count, 6, "phase 4 records in one stream");
        check(!slcan_bulk_has_partial(), "phase 4 stream ends clean");
    }

    slcan_bulk_set_proto(SLCAN_BIN_PROTO_V1);
}

static void test_fuzz_bytes(void)
{
    uint8_t chunk[320];
    const int iterations = 100000;

    printf("case: v1/v2 byte-stream fuzz %d iterations\n", iterations);
    rng_state = 0xBADC0DE1U;

    for (int iter = 0; iter < iterations; iter++)
    {
        uint8_t proto = (rng_next() & 1U) ? SLCAN_BIN_PROTO_V1
                                          : SLCAN_BIN_PROTO_V2;
        slcan_bulk_set_proto(proto);
        slcan_bulk_init();
        unsigned chunks = 1U + rng_next() % 4U;

        for (unsigned c = 0; c < chunks; c++)
        {
            uint32_t len = rng_next() % (uint32_t)sizeof(chunk);

            for (uint32_t i = 0; i < len; i++)
            {
                uint8_t b = (uint8_t)rng_next();

                /* 注入更多 magic，逼状态机进入解析分支 */
                if ((rng_next() & 7U) == 0U)
                    b = SLCAN_BIN_MAGIC;
                if ((rng_next() & 31U) == 0U)
                    b = SLCAN_BIN_TYPE_TX_BATCH;
                if ((rng_next() & 31U) == 0U)
                    b = SLCAN_BIN_TYPE_ENTER;

                slcan_bulk_event_t evt = slcan_bulk_feed(b);
                check(slcan_bulk_record_length() <= SLCAN_BULK_BUF_SIZE,
                      "fuzz record length bounded");

                if (evt == SLCAN_BULK_EVT_ERROR)
                {
                    check(slcan_bulk_last_error() != SLCAN_BIN_ERRC_NONE,
                          "fuzz ERROR has code");
                }
                else if (evt == SLCAN_BULK_EVT_ENTER)
                {
                    size_t expect = (proto == SLCAN_BIN_PROTO_V2) ? 6U : 2U;
                    check(slcan_bulk_record_length() == expect,
                          "fuzz ENTER length");
                }
                else if (evt == SLCAN_BULK_EVT_EXIT)
                {
                    size_t expect = (proto == SLCAN_BIN_PROTO_V2) ? 4U : 2U;
                    check(slcan_bulk_record_length() == expect,
                          "fuzz EXIT length");
                }
                else if (evt == SLCAN_BULK_EVT_RECORD_READY)
                {
                    uint8_t type = slcan_bulk_record_type();
                    size_t len_rec = slcan_bulk_record_length();

                    check(len_rec >= 2U, "fuzz record length >= 2");
                    if (type == SLCAN_BIN_TYPE_STATS_QUERY)
                    {
                        check(len_rec == 2U + ((proto == SLCAN_BIN_PROTO_V2)
                                                  ? SLCAN_BIN_CRC_LEN
                                                  : 0U),
                              "fuzz stats query length");
                    }
                    else if (type == SLCAN_BIN_TYPE_TX_BATCH)
                    {
                        int32_t rc = slcan_bin_decode_tx_batch(
                            slcan_bulk_record_ptr(), len_rec, decoded, 4, proto);
                        check(rc > 0 || rc == SLCAN_BIN_ERR_ID,
                              "fuzz TX record structurally decodable");
                    }
                    else if (type == SLCAN_BIN_TYPE_RX_REPORT)
                    {
                        int32_t rc = slcan_bin_decode_rx_report(
                            slcan_bulk_record_ptr(), len_rec, decoded, 4, proto);
                        check(rc > 0 || rc == SLCAN_BIN_ERR_ID,
                              "fuzz RX record structurally decodable");
                    }
                    else if (type == SLCAN_BIN_TYPE_AUTOBAUD)
                    {
                        slcan_bin_autobaud_request_t req;
                        check_i32(slcan_bin_decode_autobaud_request(
                                      slcan_bulk_record_ptr(), len_rec, &req,
                                      proto),
                                  SLCAN_BIN_OK, "fuzz autobaud decodable");
                    }
                    else if (type == SLCAN_BIN_TYPE_FILTER)
                    {
                        slcan_bin_filter_t filter;
                        int32_t rc = slcan_bin_decode_filter_request(
                            slcan_bulk_record_ptr(), len_rec, &filter, proto);
                        check(rc == SLCAN_BIN_OK || rc == SLCAN_BIN_ERR_ID,
                              "fuzz filter decodable");
                    }
                    else if (type == SLCAN_BIN_TYPE_BUS_STATS_QUERY)
                    {
                        check(len_rec == 2U + ((proto == SLCAN_BIN_PROTO_V2)
                                                   ? SLCAN_BIN_CRC_LEN
                                                   : 0U),
                              "fuzz bus stats query length");
                        check_i32(slcan_bin_decode_bus_stats_request(
                                      slcan_bulk_record_ptr(), len_rec, proto),
                                  SLCAN_BIN_OK,
                                  "fuzz bus stats query decodable");
                    }
                    else if (type == SLCAN_BIN_TYPE_DEVICE_INFO)
                    {
                        check(len_rec == 2U + ((proto == SLCAN_BIN_PROTO_V2)
                                                   ? SLCAN_BIN_CRC_LEN
                                                   : 0U),
                              "fuzz device info query length");
                        check_i32(slcan_bin_decode_device_info_request(
                                      slcan_bulk_record_ptr(), len_rec, proto),
                                  SLCAN_BIN_OK,
                                  "fuzz device info query decodable");
                    }
                    else if (type == SLCAN_BIN_TYPE_UART_STATS_QUERY)
                    {
                        check(len_rec == 2U + ((proto == SLCAN_BIN_PROTO_V2)
                                                   ? SLCAN_BIN_CRC_LEN
                                                   : 0U),
                              "fuzz uart stats query length");
                        check_i32(slcan_bin_decode_uart_stats_request(
                                      slcan_bulk_record_ptr(), len_rec, proto),
                                  SLCAN_BIN_OK,
                                  "fuzz uart stats query decodable");
                    }
                    else if (type == SLCAN_BIN_TYPE_UART_FLOW)
                    {
                        uint8_t mode = 0xFFU;
                        int32_t rc = slcan_bin_decode_uart_flow_request(
                            slcan_bulk_record_ptr(), len_rec, &mode, proto);
                        check(rc == SLCAN_BIN_OK ||
                                  rc == SLCAN_BIN_ERR_FLAGS,
                              "fuzz uart flow decodable");
                    }
                    else if (type == SLCAN_BIN_TYPE_TIMESYNC)
                    {
                        slcan_bin_timesync_request_t req;
                        check_i32(slcan_bin_decode_timesync_request(
                                      slcan_bulk_record_ptr(), len_rec, &req,
                                      proto),
                                  SLCAN_BIN_OK,
                                  "fuzz timesync request decodable");
                    }
                    else if (type == SLCAN_BIN_TYPE_ERR_ACK)
                    {
                        slcan_bin_error_event_t ev;
                        check_i32(slcan_bin_decode_error_ack(
                                      slcan_bulk_record_ptr(), len_rec, &ev,
                                      proto),
                                  SLCAN_BIN_OK,
                                  "fuzz error ack decodable");
                    }
                    else
                    {
                        failures++;
                        printf("FAIL: unexpected fuzz record type 0x%02X\n",
                               type);
                    }
                }

                if (failures != 0)
                {
                    printf("FAIL: fuzz stopped at iteration %d\n", iter);
                    slcan_bulk_set_proto(SLCAN_BIN_PROTO_V1);
                    return;
                }
            }
        }

        check(slcan_bulk_record_length() <= SLCAN_BULK_BUF_SIZE,
              "fuzz end length bounded");
        slcan_bulk_reset();
        check(!slcan_bulk_has_partial(), "fuzz reset clears partial");
    }

    slcan_bulk_set_proto(SLCAN_BIN_PROTO_V1);
    check(1, "byte-stream fuzz completed");
}

static void test_fuzz_valid_streams(void)
{
    const int streams = 2000;

    printf("case: v1/v2 valid-stream fuzz %d streams\n", streams);
    rng_state = 0x5EED1234U;

    for (int iter = 0; iter < streams; iter++)
    {
        uint8_t stream[4096];
        uint8_t proto = (rng_next() & 1U) ? SLCAN_BIN_PROTO_V1
                                          : SLCAN_BIN_PROTO_V2;
        size_t offset = 0;
        int expected = 0;
        unsigned records = 1U + rng_next() % 8U;

        for (unsigned r = 0; r < records; r++)
        {
            uint32_t kind = rng_next() % 10U;

            if (kind == 0U)
            {
                int32_t len = slcan_bin_encode_enter(
                    &stream[offset], sizeof(stream) - offset, proto, 0U);
                if (len < 0)
                {
                    failures++;
                    printf("FAIL: valid-stream enter encode %d\n", (int)len);
                    return;
                }
                offset += (size_t)len;
                expected++;
            }
            else if (kind == 1U)
            {
                int32_t len = slcan_bin_encode_exit(
                    &stream[offset], sizeof(stream) - offset, proto);
                if (len < 0)
                {
                    failures++;
                    printf("FAIL: valid-stream exit encode %d\n", (int)len);
                    return;
                }
                offset += (size_t)len;
                expected++;
            }
            else if (kind == 2U)
            {
                int32_t len = slcan_bin_encode_stats_request(
                    &stream[offset], sizeof(stream) - offset, proto);
                if (len < 0)
                {
                    failures++;
                    printf("FAIL: valid-stream stats encode %d\n", (int)len);
                    return;
                }
                offset += (size_t)len;
                expected++;
            }
            else if (kind == 3U)
            {
                int32_t len = slcan_bin_encode_bus_stats_request(
                    &stream[offset], sizeof(stream) - offset, proto);
                if (len < 0)
                {
                    failures++;
                    printf("FAIL: valid-stream bus stats encode %d\n",
                           (int)len);
                    return;
                }
                offset += (size_t)len;
                expected++;
            }
            else if (kind == 4U)
            {
                slcan_bin_timesync_request_t req = {rng_next()};
                int32_t len = slcan_bin_encode_timesync_request(
                    &stream[offset], sizeof(stream) - offset, &req, proto);
                if (len < 0)
                {
                    failures++;
                    printf("FAIL: valid-stream timesync encode %d\n",
                           (int)len);
                    return;
                }
                offset += (size_t)len;
                expected++;
            }
            else if (kind == 5U)
            {
                slcan_bin_error_event_t ev = {
                    SLCAN_BIN_ERR_EVT_BUS_OFF, SLCAN_BIN_BUS_STATE_OFF, 255U,
                    0U, rng_next()};
                int32_t len = slcan_bin_encode_error_ack(
                    &stream[offset], sizeof(stream) - offset, &ev, proto);
                if (len < 0)
                {
                    failures++;
                    printf("FAIL: valid-stream error ack encode %d\n",
                           (int)len);
                    return;
                }
                offset += (size_t)len;
                expected++;
            }
            else if (kind == 6U)
            {
                int32_t len = slcan_bin_encode_device_info_request(
                    &stream[offset], sizeof(stream) - offset, proto);
                if (len < 0)
                {
                    failures++;
                    printf("FAIL: valid-stream device info encode %d\n",
                           (int)len);
                    return;
                }
                offset += (size_t)len;
                expected++;
            }
            else if (kind == 7U)
            {
                int32_t len = slcan_bin_encode_uart_stats_request(
                    &stream[offset], sizeof(stream) - offset, proto);
                if (len < 0)
                {
                    failures++;
                    printf("FAIL: valid-stream uart stats encode %d\n",
                           (int)len);
                    return;
                }
                offset += (size_t)len;
                expected++;
            }
            else if (kind == 8U)
            {
                uint8_t mode = (rng_next() & 1U)
                                   ? SLCAN_BIN_UART_FLOW_MODE_XON_XOFF
                                   : SLCAN_BIN_UART_FLOW_MODE_NONE;
                int32_t len = slcan_bin_encode_uart_flow_request(
                    &stream[offset], sizeof(stream) - offset, mode, proto);
                if (len < 0)
                {
                    failures++;
                    printf("FAIL: valid-stream uart flow encode %d\n",
                           (int)len);
                    return;
                }
                offset += (size_t)len;
                expected++;
            }
            else
            {
                slcan_bin_frame_t frames[4];
                uint8_t count = (uint8_t)(1U + rng_next() % 4U);

                for (uint8_t i = 0; i < count; i++)
                {
                    uint8_t flags = 0;
                    if (rng_next() & 1U)
                        flags |= SLCAN_BIN_FLAG_FD;
                    if (rng_next() & 1U)
                        flags |= SLCAN_BIN_FLAG_EXT;
                    if ((flags & SLCAN_BIN_FLAG_FD) != 0U)
                    {
                        if (rng_next() & 1U)
                            flags |= SLCAN_BIN_FLAG_BRS;
                    }
                    else if (rng_next() & 1U)
                    {
                        flags |= SLCAN_BIN_FLAG_RTR;
                    }
                    if (rng_next() & 1U)
                        flags |= SLCAN_BIN_FLAG_TS;

                    uint8_t dlc = (uint8_t)(((flags & SLCAN_BIN_FLAG_FD) != 0U)
                                                ? (rng_next() % 16U)
                                                : (rng_next() % 9U));
                    uint32_t id = ((flags & SLCAN_BIN_FLAG_EXT) != 0U)
                                      ? (rng_next() & 0x1FFFFFFFU)
                                      : (rng_next() & 0x7FFU);
                    make_frame(&frames[i], flags, dlc, id, rng_next(),
                               (uint8_t)rng_next());
                }

                int32_t len = slcan_bin_encode_tx_batch(
                    &stream[offset], sizeof(stream) - offset, frames, count,
                    proto);
                if (len < 0)
                {
                    failures++;
                    printf("FAIL: valid-stream encode %d\n", (int)len);
                    return;
                }
                offset += (size_t)len;
                expected++;
            }
        }

        slcan_bulk_set_proto(proto);
        slcan_bulk_init();
        int got = 0;
        for (size_t i = 0; i < offset; i++)
        {
            slcan_bulk_event_t evt = slcan_bulk_feed(stream[i]);
            if (evt == SLCAN_BULK_EVT_ERROR)
            {
                failures++;
                printf("FAIL: valid stream %d (proto %u) ERROR code %u\n", iter,
                       (unsigned)proto, slcan_bulk_last_error());
                slcan_bulk_set_proto(SLCAN_BIN_PROTO_V1);
                return;
            }
            if (evt != SLCAN_BULK_EVT_NONE)
                got++;
        }

        if (got != expected)
        {
            failures++;
            printf("FAIL: valid stream %d events %d != %d\n", iter, got,
                   expected);
            slcan_bulk_set_proto(SLCAN_BIN_PROTO_V1);
            return;
        }
        check(!slcan_bulk_has_partial(), "valid stream ends clean");
    }

    slcan_bulk_set_proto(SLCAN_BIN_PROTO_V1);
    check(1, "valid-stream fuzz completed");
}

int main(void)
{
    printf("slcan_bulk state machine test (MAX_BATCH=%u, BUF=%u)\n",
           (unsigned)SLCAN_BIN_MAX_BATCH, (unsigned)SLCAN_BULK_BUF_SIZE);

    test_enter_exit();
    test_stats_query();
    test_tx_batch_byte_by_byte();
    test_rx_record_byte_by_byte();
    test_fragmented_and_multiple();
    test_malformed_and_resync();
    test_max_size_batch();
    test_v2_enter_exit_and_fixed_records();
    test_v2_crc_recovery();
    test_phase4_records();
    test_fuzz_bytes();
    test_fuzz_valid_streams();

    if (failures == 0)
    {
        printf("PASS\n");
        return 0;
    }

    printf("FAIL: %d check(s) failed\n", failures);
    return 1;
}
