/*
 * Host-side test for the binary batch protocol codec (slcan_bin).
 *
 * Pure logic: no STM32 HAL / FreeRTOS dependencies. The test exercises
 * v1/v2 encode/decode round-trips, CRC16, capacity boundaries, malformed
 * input, autobaud/filter records, error-event/bus-stats/timesync records
 * and randomized fuzzing.
 *
 * Build and run (from the repository root):
 *   clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
 *     -I firmware/Source/App \
 *     -o /tmp/slcan_bin_test \
 *     tests/host/slcan_bin_test.c firmware/Source/App/slcan_bin.c
 *   /tmp/slcan_bin_test
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static int32_t frame_payload(const slcan_bin_frame_t *frame)
{
    return slcan_bin_payload_len(frame->flags, frame->dlc);
}

static void check_frame_equal(const slcan_bin_frame_t *expected,
                              const slcan_bin_frame_t *actual,
                              int timestamp_present, const char *what)
{
    check(actual->flags == expected->flags, what);
    check(actual->dlc == expected->dlc, what);
    check(actual->id == expected->id, what);

    int32_t payload = frame_payload(expected);
    if (payload < 0)
    {
        failures++;
        printf("FAIL: %s: invalid expected payload\n", what);
        return;
    }

    if (timestamp_present)
    {
        check(actual->timestamp == expected->timestamp, what);
    }
    else
    {
        check(actual->timestamp == 0U, what);
    }

    if (payload > 0)
    {
        check(memcmp(actual->data, expected->data, (size_t)payload) == 0, what);
    }
}

/* 取记录末尾 CRC（LE）并与重新计算的值比较 */
static void check_crc_tail(const uint8_t *buf, size_t len)
{
    uint16_t expected = (uint16_t)buf[len - 2U] |
                        ((uint16_t)buf[len - 1U] << 8);
    uint16_t actual = slcan_bin_crc16_ccitt_false(buf, len - 2U);
    check(expected == actual, "v2 CRC tail matches recomputation");
}

/* --- CRC16 ------------------------------------------------------------- */

/* 逐位参考实现，用于交叉验证 nibble 查表版本 */
static uint16_t ref_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFU;

    for (size_t i = 0; i < len; i++)
    {
        crc ^= (uint16_t)data[i] << 8;
        for (int bit = 0; bit < 8; bit++)
        {
            if ((crc & 0x8000U) != 0U)
                crc = (uint16_t)((crc << 1) ^ 0x1021U);
            else
                crc = (uint16_t)(crc << 1);
        }
    }

    return crc;
}

static void test_crc16(void)
{
    static const uint8_t vector[] = "123456789";
    uint8_t empty[1] = {0};
    uint8_t buf[64];

    printf("case: CRC-16/CCITT-FALSE known vectors\n");

    check(slcan_bin_crc16_ccitt_false(vector, 9U) == 0x29B1U,
          "\"123456789\" -> 0x29B1");
    check(slcan_bin_crc16_ccitt_false(empty, 0U) == 0xFFFFU,
          "empty -> init 0xFFFF");
    check(slcan_bin_crc16_ccitt_false(NULL, 5U) == 0xFFFFU,
          "NULL -> init 0xFFFF");

    /* 1000 组随机数据与逐位参考实现对比 */
    rng_state = 0xC0CA5A5U;
    for (int iter = 0; iter < 1000; iter++)
    {
        size_t len = (size_t)(rng_next() % (uint32_t)(sizeof(buf) + 1U));
        for (size_t i = 0; i < len; i++)
            buf[i] = (uint8_t)rng_next();

        check(slcan_bin_crc16_ccitt_false(buf, len) == ref_crc16(buf, len),
              "nibble-table CRC matches bitwise reference");
        if (failures != 0)
            break;
    }
}

/* --- TX batch round-trip (v1) ------------------------------------------ */

static void test_tx_roundtrip(void)
{
    slcan_bin_frame_t frames[6];
    slcan_bin_frame_t decoded[6];
    uint8_t buf[512];
    uint8_t seed = 0x11;

    printf("case: TX batch round-trip v1 (classic/FD/RTR/timestamp)\n");

    /* 经典标准帧，8 字节 */
    make_frame(&frames[0], 0, 8, 0x123, 0, seed++);
    /* 经典扩展帧，0 字节 */
    make_frame(&frames[1], SLCAN_BIN_FLAG_EXT, 0, 0x1ABCDE, 0, seed++);
    /* FD 标准帧，64 字节 */
    make_frame(&frames[2], SLCAN_BIN_FLAG_FD, 15, 0x7FF, 0, seed++);
    /* FD 扩展帧，BRS + ESI，12 字节 */
    make_frame(&frames[3], SLCAN_BIN_FLAG_EXT | SLCAN_BIN_FLAG_FD |
                               SLCAN_BIN_FLAG_BRS | SLCAN_BIN_FLAG_ESI,
               9, 0x1FFFFFFF, 0, seed++);
    /* 经典标准远程帧，DLC=8 但无数据 */
    make_frame(&frames[4], SLCAN_BIN_FLAG_RTR, 8, 0x55, 0, seed++);
    /* 带时间戳的经典标准帧 */
    make_frame(&frames[5], SLCAN_BIN_FLAG_TS, 2, 0x001, 0xDEADBEEFU, seed++);

    /* MAX_BATCH = 4：分两批覆盖 6 种帧型 */
    int32_t len = slcan_bin_encode_tx_batch(buf, sizeof(buf), frames, 4,
                                            SLCAN_BIN_PROTO_V1);
    check_i32(len, 111, "v1 batch1 encoded length == 111");
    check(buf[0] == SLCAN_BIN_MAGIC, "magic byte");
    check(buf[1] == SLCAN_BIN_TYPE_TX_BATCH, "type byte");
    check(buf[2] == 4U, "count byte");

    /* 第一条记录偏移 3：flags, dlc, id LE */
    check(buf[3] == 0U, "record0 flags");
    check(buf[4] == 8U, "record0 dlc");
    check(buf[5] == 0x23U && buf[6] == 0x01U && buf[7] == 0x00U &&
              buf[8] == 0x00U,
          "record0 id little-endian");

    int32_t count = slcan_bin_decode_tx_batch(buf, (size_t)len, decoded, 6,
                                              SLCAN_BIN_PROTO_V1);
    check_i32(count, 4, "v1 decoded record count");
    for (int i = 0; i < 4; i++)
    {
        check_frame_equal(
            &frames[i], &decoded[i],
            (frames[i].flags & SLCAN_BIN_FLAG_TS) != 0U,
            "v1 TX round-trip frame");
    }

    /* 第二批：RTR + 带时间戳帧 */
    len = slcan_bin_encode_tx_batch(buf, sizeof(buf), &frames[4], 2,
                                    SLCAN_BIN_PROTO_V1);
    check_i32(len, 21, "v1 batch2 encoded length == 21");
    count = slcan_bin_decode_tx_batch(buf, (size_t)len, decoded, 6,
                                      SLCAN_BIN_PROTO_V1);
    check_i32(count, 2, "v1 batch2 decoded record count");
    for (int i = 0; i < 2; i++)
    {
        check_frame_equal(
            &frames[4 + i], &decoded[i],
            (frames[4 + i].flags & SLCAN_BIN_FLAG_TS) != 0U,
            "v1 TX round-trip frame (batch2)");
    }

    /* 最后一条记录 = flags+dlc+id(6) + timestamp(4) + data(2) */
    size_t ts_offset = (size_t)len - 2U - 4U;
    check(buf[ts_offset + 0U] == 0xEFU, "timestamp LE byte 0");
    check(buf[ts_offset + 1U] == 0xBEU, "timestamp LE byte 1");
    check(buf[ts_offset + 2U] == 0xADU, "timestamp LE byte 2");
    check(buf[ts_offset + 3U] == 0xDEU, "timestamp LE byte 3");
}

/* --- TX batch v2 ------------------------------------------------------- */

static void test_tx_v2(void)
{
    slcan_bin_frame_t frames[3];
    slcan_bin_frame_t decoded[3];
    uint8_t v1[512];
    uint8_t v2[512];
    uint8_t guard[512];

    printf("case: TX batch v2 CRC and capacity\n");

    make_frame(&frames[0], 0, 8, 0x123, 0, 0x21);
    make_frame(&frames[1], SLCAN_BIN_FLAG_EXT | SLCAN_BIN_FLAG_FD |
                               SLCAN_BIN_FLAG_BRS,
               9, 0x1ABCDE, 0, 0x22);
    make_frame(&frames[2], SLCAN_BIN_FLAG_RTR, 8, 0x055, 0, 0x23);

    int32_t len1 = slcan_bin_encode_tx_batch(v1, sizeof(v1), frames, 3,
                                             SLCAN_BIN_PROTO_V1);
    int32_t len2 = slcan_bin_encode_tx_batch(v2, sizeof(v2), frames, 3,
                                             SLCAN_BIN_PROTO_V2);
    check(len1 > 0 && len2 == len1 + (int32_t)SLCAN_BIN_CRC_LEN,
          "v2 length == v1 length + 2");
    check(memcmp(v1, v2, (size_t)len1) == 0, "v2 prefix identical to v1");
    check_crc_tail(v2, (size_t)len2);

    int32_t count = slcan_bin_decode_tx_batch(v2, (size_t)len2, decoded, 3,
                                              SLCAN_BIN_PROTO_V2);
    check_i32(count, 3, "v2 decoded record count");
    for (int i = 0; i < 3; i++)
    {
        check_frame_equal(&frames[i], &decoded[i], 0,
                          "v2 TX round-trip frame");
    }

    /* 单比特错误（CRC 保证可检测）。只翻转保持结构合法的位置：
     * 第一帧 ID 低字节、第一帧数据区、CRC 本身。 */
    const size_t corrupt_positions[] = {5U, 9U, 10U, 15U, 16U,
                                        (size_t)len2 - 2U,
                                        (size_t)len2 - 1U};
    for (size_t k = 0; k < sizeof(corrupt_positions) /
                                sizeof(corrupt_positions[0]);
         k++)
    {
        uint8_t corrupted[512];
        size_t pos = corrupt_positions[k];
        memcpy(corrupted, v2, (size_t)len2);
        corrupted[pos] ^= 0x01U;
        int32_t rc = slcan_bin_decode_tx_batch(
            corrupted, (size_t)len2, decoded, 3, SLCAN_BIN_PROTO_V2);
        if (rc != SLCAN_BIN_ERR_CRC)
        {
            failures++;
            printf("FAIL: v2 corrupt byte %u -> %d (expected CRC error)\n",
                   (unsigned)pos, (int)rc);
        }
    }
    check(1, "v2 single-bit corruption detected");

    /* CRC 字段本身被篡改（翻转最高 CRC 字节的一个 bit） */
    memcpy(guard, v2, (size_t)len2);
    guard[len2 - 1] ^= 0x80U;
    check_i32(slcan_bin_decode_tx_batch(guard, (size_t)len2, decoded, 3,
                                        SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_ERR_CRC, "v2 corrupted CRC rejected");

    /* 容量边界：v2 需要比 v1 多 2 字节 */
    for (int32_t cap = 0; cap < len2; cap++)
    {
        memset(guard, 0xA5, sizeof(guard));
        int32_t rc = slcan_bin_encode_tx_batch(guard, (size_t)cap, frames, 3,
                                               SLCAN_BIN_PROTO_V2);
        check_i32(rc, SLCAN_BIN_ERR_CAPACITY, "v2 short buffer rejected");
        if (guard[cap] != 0xA5U && (size_t)cap < sizeof(guard))
        {
            failures++;
            printf("FAIL: v2 encode wrote past capacity %d\n", (int)cap);
            break;
        }
    }

    check_i32(slcan_bin_encode_tx_batch(v2, sizeof(v2), frames, 3, 0),
              SLCAN_BIN_ERR_ARG, "invalid proto rejected");
}

/* --- TX encode capacity (v1) ------------------------------------------ */

static void test_tx_encode_capacity(void)
{
    slcan_bin_frame_t frame;
    uint8_t buf[256];
    uint8_t guard[256];

    printf("case: TX encode capacity and argument validation\n");

    make_frame(&frame, SLCAN_BIN_FLAG_FD, 15, 0x123, 0xA5A5A5A5U, 0x33);
    int32_t full_len = slcan_bin_encode_tx_batch(buf, sizeof(buf), &frame, 1,
                                                 SLCAN_BIN_PROTO_V1);
    check(full_len > 0, "FD 64-byte frame encodes");

    for (int32_t cap = 0; cap < full_len; cap++)
    {
        memset(guard, 0xA5, sizeof(guard));
        int32_t rc = slcan_bin_encode_tx_batch(guard, (size_t)cap, &frame, 1,
                                               SLCAN_BIN_PROTO_V1);
        check_i32(rc, SLCAN_BIN_ERR_CAPACITY, "encode rejects short buffer");

        for (size_t i = (size_t)cap; i < sizeof(guard); i++)
        {
            if (guard[i] != 0xA5U)
            {
                failures++;
                printf("FAIL: encode wrote past capacity %d at byte %u\n",
                       (int)cap, (unsigned)i);
                break;
            }
        }
    }

    memset(guard, 0xA5, sizeof(guard));
    check_i32(slcan_bin_encode_tx_batch(guard, (size_t)full_len, &frame, 1,
                                        SLCAN_BIN_PROTO_V1),
              full_len, "encode accepts exact capacity");
    for (size_t i = (size_t)full_len; i < sizeof(guard); i++)
    {
        check(guard[i] == 0xA5U, "encode leaves tail untouched");
        if (guard[i] != 0xA5U)
            break;
    }

    check_i32(slcan_bin_encode_tx_batch(NULL, 64, &frame, 1,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "NULL output rejected");
    check_i32(slcan_bin_encode_tx_batch(buf, sizeof(buf), NULL, 1,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "NULL frames rejected");
    check_i32(slcan_bin_encode_tx_batch(buf, sizeof(buf), &frame, 0,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_COUNT, "count 0 rejected");
    check_i32(slcan_bin_encode_tx_batch(buf, sizeof(buf), &frame,
                                        SLCAN_BIN_MAX_BATCH + 1U,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_COUNT, "count > max rejected");
}

static void build_valid_tx_frame(uint8_t *buf, size_t *len)
{
    slcan_bin_frame_t frame;
    make_frame(&frame, 0, 8, 0x123, 0, 0x44);
    int32_t encoded = slcan_bin_encode_tx_batch(buf, 128, &frame, 1,
                                                SLCAN_BIN_PROTO_V1);
    *len = (size_t)encoded;
}

static void test_tx_decode_malformed(void)
{
    slcan_bin_frame_t frames[16];
    uint8_t valid[128];
    uint8_t buf[128];
    size_t len;

    printf("case: TX decode malformed input (v1)\n");

    check_i32(slcan_bin_payload_len(SLCAN_BIN_FLAG_FD, 15), 64,
              "payload len FD dlc 15 == 64");
    check_i32(slcan_bin_payload_len(SLCAN_BIN_FLAG_RTR, 8), 0,
              "payload len RTR == 0");
    check_i32(slcan_bin_payload_len(0, 9), SLCAN_BIN_ERR_DLC,
              "payload len classic dlc 9 rejected");
    check_i32(slcan_bin_payload_len(SLCAN_BIN_FLAG_FD |
                                        SLCAN_BIN_FLAG_RTR,
                                    0),
              SLCAN_BIN_ERR_FLAGS, "payload len RTR+FD rejected");

    build_valid_tx_frame(valid, &len);
    check(len == 17U, "valid single frame length == 17");

    check_i32(slcan_bin_decode_tx_batch(NULL, len, frames, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "NULL input rejected");
    check_i32(slcan_bin_decode_tx_batch(valid, len, NULL, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "NULL output rejected");

    for (size_t n = 0; n < 3U; n++)
    {
        check_i32(slcan_bin_decode_tx_batch(valid, n, frames, 16,
                                            SLCAN_BIN_PROTO_V1),
                  SLCAN_BIN_ERR_TRUNCATED, "short header rejected");
    }

    memcpy(buf, valid, len);
    buf[0] = 0x54U;
    check_i32(slcan_bin_decode_tx_batch(buf, len, frames, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_MAGIC, "bad magic rejected");

    memcpy(buf, valid, len);
    buf[1] = SLCAN_BIN_TYPE_RX_REPORT;
    check_i32(slcan_bin_decode_tx_batch(buf, len, frames, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TYPE, "wrong type rejected");

    memcpy(buf, valid, len);
    buf[2] = 0U;
    check_i32(slcan_bin_decode_tx_batch(buf, len, frames, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_COUNT, "count 0 rejected");

    memcpy(buf, valid, len);
    buf[2] = SLCAN_BIN_MAX_BATCH + 1U;
    check_i32(slcan_bin_decode_tx_batch(buf, len, frames, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_COUNT, "count > max rejected");

    memcpy(buf, valid, len);
    buf[2] = 2U;
    check_i32(slcan_bin_decode_tx_batch(buf, len, frames, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TRUNCATED, "missing second record rejected");

    memcpy(buf, valid, len);
    buf[3] |= SLCAN_BIN_FLAG_RESERVED;
    check_i32(slcan_bin_decode_tx_batch(buf, len, frames, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_FLAGS, "reserved flags rejected");

    memcpy(buf, valid, len);
    buf[3] = SLCAN_BIN_FLAG_BRS;
    check_i32(slcan_bin_decode_tx_batch(buf, len, frames, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_FLAGS, "BRS without FD rejected");

    memcpy(buf, valid, len);
    buf[3] = SLCAN_BIN_FLAG_RTR | SLCAN_BIN_FLAG_FD;
    check_i32(slcan_bin_decode_tx_batch(buf, len, frames, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_FLAGS, "RTR + FD rejected");

    memcpy(buf, valid, len);
    buf[3] = SLCAN_BIN_FLAG_ESI;
    check_i32(slcan_bin_decode_tx_batch(buf, len, frames, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_FLAGS, "ESI without FD rejected");

    memcpy(buf, valid, len);
    buf[5] = 0x00U;
    buf[6] = 0x08U; /* id = 0x800，标准帧越界 */
    check_i32(slcan_bin_decode_tx_batch(buf, len, frames, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ID, "standard ID > 0x7FF rejected");

    memcpy(buf, valid, len);
    buf[3] = SLCAN_BIN_FLAG_EXT;
    buf[5] = 0x00U;
    buf[6] = 0x00U;
    buf[7] = 0x00U;
    buf[8] = 0x20U; /* id = 0x20000000，扩展帧越界 */
    check_i32(slcan_bin_decode_tx_batch(buf, len, frames, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ID, "extended ID > 0x1FFFFFFF rejected");

    memcpy(buf, valid, len);
    buf[4] = 9U; /* 经典帧 DLC > 8 */
    check_i32(slcan_bin_decode_tx_batch(buf, len, frames, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_DLC, "classic DLC > 8 rejected");

    memcpy(buf, valid, len);
    check_i32(slcan_bin_decode_tx_batch(buf, len - 1U, frames, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TRUNCATED, "truncated data rejected");

    memcpy(buf, valid, len);
    buf[len] = 0x00U;
    check_i32(slcan_bin_decode_tx_batch(buf, len + 1U, frames, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TRAILING, "trailing byte rejected");

    memcpy(buf, valid, len);
    check_i32(slcan_bin_decode_tx_batch(buf, len, frames, 0,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_CAPACITY, "output array too small rejected");

    /* 声明 TS 位但没有 timestamp 字节 */
    buf[0] = SLCAN_BIN_MAGIC;
    buf[1] = SLCAN_BIN_TYPE_TX_BATCH;
    buf[2] = 1U;
    buf[3] = SLCAN_BIN_FLAG_TS;
    buf[4] = 0U;
    buf[5] = 0x01U;
    buf[6] = 0x00U;
    buf[7] = 0x00U;
    buf[8] = 0x00U;
    check_i32(slcan_bin_decode_tx_batch(buf, 9U, frames, 16,
                                        SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TRUNCATED, "missing timestamp rejected");
}

/* --- RX report --------------------------------------------------------- */

static void test_rx_record(void)
{
    slcan_bin_frame_t frame;
    slcan_bin_frame_t decoded[16];
    uint8_t buf[128];
    uint8_t guard[128];

    printf("case: RX report encode/decode (v1 + v2)\n");

    make_frame(&frame, SLCAN_BIN_FLAG_EXT | SLCAN_BIN_FLAG_FD |
                           SLCAN_BIN_FLAG_BRS,
               9, 0x1ABCDE, 0x12345678U, 0x77);

    int32_t len = slcan_bin_encode_rx_record(buf, sizeof(buf), &frame,
                                             SLCAN_BIN_PROTO_V1);
    check_i32(len, 25, "v1 RX FD 12-byte record length == 25");
    check(buf[0] == SLCAN_BIN_MAGIC, "RX magic");
    check(buf[1] == SLCAN_BIN_TYPE_RX_REPORT, "RX type");
    check(buf[2] == 1U, "RX count == 1");
    check(buf[3] == frame.flags, "RX flags");
    check(buf[4] == 9U, "RX dlc");
    check(buf[5] == 0xDEU && buf[6] == 0xBCU && buf[7] == 0x1AU &&
              buf[8] == 0x00U,
          "RX id little-endian");
    check(buf[9] == 0x78U && buf[10] == 0x56U && buf[11] == 0x34U &&
              buf[12] == 0x12U,
          "RX timestamp little-endian");
    check(memcmp(&buf[13], frame.data, 12) == 0, "RX payload");

    int32_t count = slcan_bin_decode_rx_report(buf, (size_t)len, decoded, 16,
                                               SLCAN_BIN_PROTO_V1);
    check_i32(count, 1, "v1 RX decoded count");
    check_frame_equal(&frame, &decoded[0], 1, "v1 RX round-trip frame");

    /* v2：长度 +2，CRC 校验，单比特错误可检测 */
    uint8_t v2[128];
    int32_t len2 = slcan_bin_encode_rx_record(v2, sizeof(v2), &frame,
                                              SLCAN_BIN_PROTO_V2);
    check_i32(len2, len + (int32_t)SLCAN_BIN_CRC_LEN, "v2 RX length + 2");
    check_crc_tail(v2, (size_t)len2);
    count = slcan_bin_decode_rx_report(v2, (size_t)len2, decoded, 16,
                                       SLCAN_BIN_PROTO_V2);
    check_i32(count, 1, "v2 RX decoded count");
    check_frame_equal(&frame, &decoded[0], 1, "v2 RX round-trip frame");

    const size_t rx_corrupt[] = {5U, 13U, 24U, (size_t)len2 - 2U,
                                 (size_t)len2 - 1U};
    for (size_t k = 0; k < sizeof(rx_corrupt) / sizeof(rx_corrupt[0]); k++)
    {
        uint8_t corrupted[128];
        size_t pos = rx_corrupt[k];
        memcpy(corrupted, v2, (size_t)len2);
        corrupted[pos] ^= 0x01U;
        check_i32(slcan_bin_decode_rx_report(corrupted, (size_t)len2, decoded,
                                             16, SLCAN_BIN_PROTO_V2),
                  SLCAN_BIN_ERR_CRC, "v2 RX single-bit corruption detected");
        if (failures != 0)
            break;
    }

    /* 容量边界：不得写到 cap 之后 */
    memset(guard, 0xA5, sizeof(guard));
    check_i32(slcan_bin_encode_rx_record(guard, (size_t)(len - 1), &frame,
                                         SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_CAPACITY, "RX short buffer rejected");
    for (size_t i = (size_t)(len - 1); i < sizeof(guard); i++)
    {
        check(guard[i] == 0xA5U, "RX encode leaves tail untouched");
        if (guard[i] != 0xA5U)
            break;
    }

    /* RX 记录禁止 TS 位 */
    frame.flags |= SLCAN_BIN_FLAG_TS;
    check_i32(slcan_bin_encode_rx_record(buf, sizeof(buf), &frame,
                                         SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_FLAGS, "RX TS flag rejected on encode");

    memset(buf, 0, sizeof(buf));
    make_frame(&frame, SLCAN_BIN_FLAG_EXT | SLCAN_BIN_FLAG_FD |
                           SLCAN_BIN_FLAG_BRS,
               9, 0x1ABCDE, 0x12345678U, 0x77);
    len = slcan_bin_encode_rx_record(buf, sizeof(buf), &frame,
                                     SLCAN_BIN_PROTO_V1);
    buf[3] |= SLCAN_BIN_FLAG_TS;
    check_i32(slcan_bin_decode_rx_report(buf, (size_t)len, decoded, 16,
                                         SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_FLAGS, "RX TS flag rejected on decode");

    /* 经典远程帧：有 DLC，无数据字节 */
    make_frame(&frame, SLCAN_BIN_FLAG_RTR, 8, 0x055, 0xAABBCCDDU, 0x99);
    len = slcan_bin_encode_rx_record(buf, sizeof(buf), &frame,
                                     SLCAN_BIN_PROTO_V1);
    check_i32(len, 13, "v1 RX RTR record length == 13");
    count = slcan_bin_decode_rx_report(buf, (size_t)len, decoded, 16,
                                       SLCAN_BIN_PROTO_V1);
    check_i32(count, 1, "v1 RX RTR decoded");
    check(decoded[0].flags == SLCAN_BIN_FLAG_RTR, "RX RTR flags");
    check(decoded[0].dlc == 8U, "RX RTR dlc preserved");
    check(decoded[0].timestamp == 0xAABBCCDDU, "RX RTR timestamp");

    for (size_t n = 0; n < 13U; n++)
    {
        check_i32(slcan_bin_decode_rx_report(buf, n, decoded, 16,
                                             SLCAN_BIN_PROTO_V1),
                  SLCAN_BIN_ERR_TRUNCATED, "RX truncated record rejected");
    }

    check_i32(slcan_bin_decode_rx_report(buf, (size_t)len + 1U, decoded, 16,
                                         SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TRAILING, "RX trailing byte rejected");
    check_i32(slcan_bin_decode_rx_report(buf, (size_t)len, decoded, 0,
                                         SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_CAPACITY, "RX output array too small rejected");
}

/* --- stats ------------------------------------------------------------- */

static void test_stats(void)
{
    slcan_bin_stats_t stats;
    slcan_bin_stats_t decoded;
    uint8_t buf[64];
    uint8_t guard[64];

    printf("case: stats query/response (v1 + v2)\n");

    stats.tx_frames = 0x01020304U;
    stats.rx_frames = 0x11223344U;
    stats.rx_pool_drop = 0x55667788U;
    stats.rx_enqueue_drop = 0x99AABBCCU;
    stats.rx_fifo_lost = 0xDDEEFF00U;
    stats.bus_off_count = 0x0A0B0C0DU;

    int32_t len = slcan_bin_encode_stats(buf, sizeof(buf), &stats,
                                         SLCAN_BIN_PROTO_V1);
    check_i32(len, 26, "v1 stats response length == 26");
    check(buf[0] == SLCAN_BIN_MAGIC, "stats magic");
    check(buf[1] == SLCAN_BIN_TYPE_STATS_RESPONSE, "stats type");
    check(buf[2] == 0x04U && buf[3] == 0x03U && buf[4] == 0x02U &&
              buf[5] == 0x01U,
          "tx_frames little-endian");

    check_i32(slcan_bin_decode_stats_response(buf, (size_t)len, &decoded,
                                              SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_OK, "v1 stats decode OK");
    check(decoded.tx_frames == stats.tx_frames, "tx_frames round-trip");
    check(decoded.rx_frames == stats.rx_frames, "rx_frames round-trip");
    check(decoded.rx_pool_drop == stats.rx_pool_drop, "rx_pool_drop round-trip");
    check(decoded.rx_enqueue_drop == stats.rx_enqueue_drop,
          "rx_enqueue_drop round-trip");
    check(decoded.rx_fifo_lost == stats.rx_fifo_lost, "rx_fifo_lost round-trip");
    check(decoded.bus_off_count == stats.bus_off_count,
          "bus_off_count round-trip");

    uint8_t v2[64];
    int32_t len2 = slcan_bin_encode_stats(v2, sizeof(v2), &stats,
                                          SLCAN_BIN_PROTO_V2);
    check_i32(len2, 28, "v2 stats response length == 28");
    check_crc_tail(v2, (size_t)len2);
    check_i32(slcan_bin_decode_stats_response(v2, (size_t)len2, &decoded,
                                              SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_OK, "v2 stats decode OK");
    check(decoded.bus_off_count == stats.bus_off_count, "v2 stats values");
    v2[10] ^= 0x01U;
    check_i32(slcan_bin_decode_stats_response(v2, (size_t)len2, &decoded,
                                              SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_ERR_CRC, "v2 stats corruption rejected");

    memset(guard, 0xA5, sizeof(guard));
    check_i32(slcan_bin_encode_stats(guard, 25U, &stats, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_CAPACITY, "stats short buffer rejected");
    check_i32(slcan_bin_encode_stats(guard, 27U, &stats, SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_ERR_CAPACITY, "v2 stats short buffer rejected");
    for (size_t i = 27U; i < sizeof(guard); i++)
    {
        check(guard[i] == 0xA5U, "stats encode leaves tail untouched");
        if (guard[i] != 0xA5U)
            break;
    }

    check_i32(slcan_bin_decode_stats_response(buf, 25U, &decoded,
                                              SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TRUNCATED, "stats truncated rejected");
    check_i32(slcan_bin_decode_stats_response(buf, 27U, &decoded,
                                              SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TRAILING, "stats trailing rejected");

    memcpy(guard, buf, (size_t)len);
    guard[0] = 0x00U;
    check_i32(slcan_bin_decode_stats_response(guard, (size_t)len, &decoded,
                                              SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_MAGIC, "stats bad magic rejected");
    memcpy(guard, buf, (size_t)len);
    guard[1] = SLCAN_BIN_TYPE_STATS_QUERY;
    check_i32(slcan_bin_decode_stats_response(guard, (size_t)len, &decoded,
                                              SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TYPE, "stats wrong type rejected");
    check_i32(slcan_bin_decode_stats_response(NULL, (size_t)len, &decoded,
                                              SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "stats NULL input rejected");
    check_i32(slcan_bin_decode_stats_response(buf, (size_t)len, NULL,
                                              SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "stats NULL output rejected");
    check_i32(slcan_bin_encode_stats(NULL, 64U, &stats, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "stats NULL encode buffer rejected");
    check_i32(slcan_bin_encode_stats(buf, 64U, NULL, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "stats NULL stats rejected");

    const uint8_t query[2] = {SLCAN_BIN_MAGIC, SLCAN_BIN_TYPE_STATS_QUERY};
    check_i32(slcan_bin_decode_stats_request(query, 2U, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_OK, "v1 stats query accepted");
    check_i32(slcan_bin_decode_stats_request(NULL, 2U, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "stats query NULL rejected");
    check_i32(slcan_bin_decode_stats_request(query, 0U, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TRUNCATED, "stats query empty rejected");
    check_i32(slcan_bin_decode_stats_request(query, 1U, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TRUNCATED, "stats query short rejected");
    check_i32(slcan_bin_decode_stats_request(query, 3U, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TRAILING, "stats query trailing rejected");

    uint8_t query_v2[8];
    int32_t qlen = slcan_bin_encode_stats_request(query_v2, sizeof(query_v2),
                                                  SLCAN_BIN_PROTO_V2);
    check_i32(qlen, 4, "v2 stats query length == 4");
    check_i32(slcan_bin_decode_stats_request(query_v2, (size_t)qlen,
                                             SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_OK, "v2 stats query accepted");
    query_v2[3] ^= 0x01U;
    check_i32(slcan_bin_decode_stats_request(query_v2, (size_t)qlen,
                                             SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_ERR_CRC, "v2 stats query corruption rejected");

    const uint8_t bad_magic[2] = {0x00U, SLCAN_BIN_TYPE_STATS_QUERY};
    const uint8_t bad_type[2] = {SLCAN_BIN_MAGIC, SLCAN_BIN_TYPE_TX_BATCH};
    check_i32(slcan_bin_decode_stats_request(bad_magic, 2U,
                                             SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_MAGIC, "stats query bad magic rejected");
    check_i32(slcan_bin_decode_stats_request(bad_type, 2U,
                                             SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TYPE, "stats query bad type rejected");
}

/* --- TX done / error / timestamp extension ----------------------------- */

static void test_tx_done(void)
{
    slcan_bin_tx_done_t done;
    slcan_bin_tx_done_t decoded;
    uint8_t buf[16];
    uint8_t guard[16];

    printf("case: TX done record (0x82, v1 + v2)\n");

    done.completed = 0x01020304U;
    done.dropped = 0xA0B0C0D0U;

    int32_t len = slcan_bin_encode_tx_done(buf, sizeof(buf), &done,
                                           SLCAN_BIN_PROTO_V1);
    check_i32(len, 10, "v1 tx_done length == 10");
    check(buf[0] == SLCAN_BIN_MAGIC, "tx_done magic");
    check(buf[1] == SLCAN_BIN_TYPE_TX_DONE, "tx_done type");
    check(buf[2] == 0x04U && buf[3] == 0x03U && buf[4] == 0x02U &&
              buf[5] == 0x01U,
          "tx_done completed LE");
    check(buf[6] == 0xD0U && buf[7] == 0xC0U && buf[8] == 0xB0U &&
              buf[9] == 0xA0U,
          "tx_done dropped LE");

    check_i32(slcan_bin_decode_tx_done(buf, (size_t)len, &decoded,
                                       SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_OK, "v1 tx_done decode OK");
    check(decoded.completed == done.completed, "tx_done completed round-trip");
    check(decoded.dropped == done.dropped, "tx_done dropped round-trip");

    uint8_t v2[16];
    int32_t len2 = slcan_bin_encode_tx_done(v2, sizeof(v2), &done,
                                            SLCAN_BIN_PROTO_V2);
    check_i32(len2, 12, "v2 tx_done length == 12");
    check_crc_tail(v2, (size_t)len2);
    check_i32(slcan_bin_decode_tx_done(v2, (size_t)len2, &decoded,
                                       SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_OK, "v2 tx_done decode OK");
    v2[4] ^= 0x01U;
    check_i32(slcan_bin_decode_tx_done(v2, (size_t)len2, &decoded,
                                       SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_ERR_CRC, "v2 tx_done corruption rejected");

    memset(guard, 0xA5, sizeof(guard));
    check_i32(slcan_bin_encode_tx_done(guard, 9U, &done, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_CAPACITY, "tx_done short buffer rejected");
    check(guard[9] == 0xA5U, "tx_done leaves tail untouched");
    check_i32(slcan_bin_decode_tx_done(buf, 9U, &decoded, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TRUNCATED, "tx_done truncated rejected");
    check_i32(slcan_bin_decode_tx_done(buf, 11U, &decoded, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TRAILING, "tx_done trailing rejected");
    check_i32(slcan_bin_decode_tx_done(NULL, 10U, &decoded,
                                       SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "tx_done NULL input rejected");
    check_i32(slcan_bin_decode_tx_done(buf, 10U, NULL, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "tx_done NULL output rejected");
    check_i32(slcan_bin_encode_tx_done(NULL, 10U, &done, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "tx_done NULL buffer rejected");
    check_i32(slcan_bin_encode_tx_done(buf, 10U, NULL, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "tx_done NULL value rejected");

    buf[0] = 0x00U;
    check_i32(slcan_bin_decode_tx_done(buf, 10U, &decoded, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_MAGIC, "tx_done bad magic rejected");
    buf[0] = SLCAN_BIN_MAGIC;
    buf[1] = SLCAN_BIN_TYPE_STATS_RESPONSE;
    check_i32(slcan_bin_decode_tx_done(buf, 10U, &decoded, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TYPE, "tx_done wrong type rejected");
}

static void test_error_record(void)
{
    uint8_t buf[8];
    uint8_t code = 0;
    uint8_t guard[8];

    printf("case: error record (0x84, v1 + v2)\n");

    int32_t len = slcan_bin_encode_error(buf, sizeof(buf),
                                         SLCAN_BIN_ERRC_FLAGS,
                                         SLCAN_BIN_PROTO_V1);
    check_i32(len, 3, "v1 error record length == 3");
    check(buf[0] == SLCAN_BIN_MAGIC, "error magic");
    check(buf[1] == SLCAN_BIN_TYPE_ERROR, "error type");
    check(buf[2] == SLCAN_BIN_ERRC_FLAGS, "error code");

    check_i32(slcan_bin_decode_error(buf, (size_t)len, &code,
                                     SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_OK, "v1 error decode OK");
    check(code == SLCAN_BIN_ERRC_FLAGS, "error code round-trip");

    int32_t len2 = slcan_bin_encode_error(buf, sizeof(buf),
                                          SLCAN_BIN_ERRC_CRC,
                                          SLCAN_BIN_PROTO_V2);
    check_i32(len2, 5, "v2 error record length == 5");
    check_crc_tail(buf, (size_t)len2);
    check_i32(slcan_bin_decode_error(buf, (size_t)len2, &code,
                                     SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_OK, "v2 error decode OK");
    check(code == SLCAN_BIN_ERRC_CRC, "v2 CRC error code round-trip");
    buf[2] = SLCAN_BIN_ERRC_SYNC;
    check_i32(slcan_bin_decode_error(buf, (size_t)len2, &code,
                                     SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_ERR_CRC, "v2 error corruption rejected");

    memset(guard, 0xA5, sizeof(guard));
    check_i32(slcan_bin_encode_error(guard, 2U, 1U, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_CAPACITY, "error short buffer rejected");
    check(guard[2] == 0xA5U, "error leaves tail untouched");
    check_i32(slcan_bin_decode_error(buf, 2U, &code, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TRUNCATED, "error truncated rejected");
    check_i32(slcan_bin_decode_error(buf, 4U, &code, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TRAILING, "error trailing rejected");
    check_i32(slcan_bin_decode_error(NULL, 3U, &code, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "error NULL input rejected");
    check_i32(slcan_bin_decode_error(buf, 3U, NULL, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "error NULL output rejected");

    buf[0] = 0x00U;
    check_i32(slcan_bin_decode_error(buf, 3U, &code, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_MAGIC, "error bad magic rejected");
    buf[0] = SLCAN_BIN_MAGIC;
    buf[1] = SLCAN_BIN_TYPE_TX_DONE;
    check_i32(slcan_bin_decode_error(buf, 3U, &code, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TYPE, "error wrong type rejected");
}

/* --- enter / exit ------------------------------------------------------ */

static void test_enter_exit(void)
{
    uint8_t buf[16];
    uint8_t proto = 0;
    uint8_t flags = 0xFFU;

    printf("case: enter/exit records (legacy v1, explicit v1, v2)\n");

    /* legacy v1：2 字节 */
    const uint8_t legacy[2] = {SLCAN_BIN_MAGIC, SLCAN_BIN_TYPE_ENTER};
    check_i32(slcan_bin_decode_enter(legacy, 2U, &proto, &flags),
              SLCAN_BIN_OK, "legacy v1 enter accepted");
    check(proto == SLCAN_BIN_PROTO_V1 && flags == 0U, "legacy v1 proto/flags");

    /* 显式 v1：3 字节 */
    const uint8_t explicit_v1[3] = {SLCAN_BIN_MAGIC, SLCAN_BIN_TYPE_ENTER,
                                    SLCAN_BIN_PROTO_V1};
    check_i32(slcan_bin_decode_enter(explicit_v1, 3U, &proto, &flags),
              SLCAN_BIN_OK, "explicit v1 enter accepted");
    check(proto == SLCAN_BIN_PROTO_V1, "explicit v1 proto");

    /* v2：6 字节，CRC 覆盖 55 00 02 flags */
    int32_t len = slcan_bin_encode_enter(buf, sizeof(buf),
                                         SLCAN_BIN_PROTO_V2, 0U);
    check_i32(len, 6, "v2 enter length == 6");
    check(buf[0] == SLCAN_BIN_MAGIC && buf[1] == SLCAN_BIN_TYPE_ENTER &&
              buf[2] == SLCAN_BIN_PROTO_V2 && buf[3] == 0U,
          "v2 enter header");
    check_crc_tail(buf, (size_t)len);
    check_i32(slcan_bin_decode_enter(buf, (size_t)len, &proto, &flags),
              SLCAN_BIN_OK, "v2 enter accepted");
    check(proto == SLCAN_BIN_PROTO_V2 && flags == 0U, "v2 enter proto/flags");
    check_i32(slcan_bin_encode_enter(buf, sizeof(buf), SLCAN_BIN_PROTO_V2,
                                     1U),
              SLCAN_BIN_ERR_FLAGS,
              "v2 enter encoder rejects nonzero flags");

    buf[len - 1] ^= 0x01U;
    check_i32(slcan_bin_decode_enter(buf, (size_t)len, &proto, &flags),
              SLCAN_BIN_ERR_CRC, "v2 enter CRC corruption rejected");

    /* flags 非 0 必须拒绝（先重算 CRC） */
    uint8_t flagged[6] = {SLCAN_BIN_MAGIC, SLCAN_BIN_TYPE_ENTER,
                          SLCAN_BIN_PROTO_V2, 1U, 0U, 0U};
    uint16_t crc = slcan_bin_crc16_ccitt_false(flagged, 4U);
    flagged[4] = (uint8_t)(crc & 0xFFU);
    flagged[5] = (uint8_t)(crc >> 8);
    check_i32(slcan_bin_decode_enter(flagged, 6U, &proto, &flags),
              SLCAN_BIN_ERR_FLAGS, "v2 enter nonzero flags rejected");

    /* 非法版本 */
    uint8_t bad_ver[3] = {SLCAN_BIN_MAGIC, SLCAN_BIN_TYPE_ENTER, 3U};
    check_i32(slcan_bin_decode_enter(bad_ver, 3U, &proto, &flags),
              SLCAN_BIN_ERR_PROTO, "unknown enter version rejected");

    check_i32(slcan_bin_decode_enter(legacy, 1U, &proto, &flags),
              SLCAN_BIN_ERR_TRUNCATED, "short enter rejected");
    check_i32(slcan_bin_decode_enter(explicit_v1, 2U, &proto, &flags),
              SLCAN_BIN_OK, "2-byte prefix is legacy v1");
    check_i32(slcan_bin_decode_enter(explicit_v1, 4U, &proto, &flags),
              SLCAN_BIN_ERR_TRAILING, "v1 enter trailing rejected");
    check_i32(slcan_bin_decode_enter(NULL, 2U, &proto, &flags),
              SLCAN_BIN_ERR_ARG, "enter NULL rejected");

    /* exit */
    len = slcan_bin_encode_exit(buf, sizeof(buf), SLCAN_BIN_PROTO_V1);
    check_i32(len, 2, "v1 exit length == 2");
    check_i32(slcan_bin_decode_exit(buf, (size_t)len, SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_OK, "v1 exit accepted");
    len = slcan_bin_encode_exit(buf, sizeof(buf), SLCAN_BIN_PROTO_V2);
    check_i32(len, 4, "v2 exit length == 4");
    check_crc_tail(buf, (size_t)len);
    check_i32(slcan_bin_decode_exit(buf, (size_t)len, SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_OK, "v2 exit accepted");
    buf[3] ^= 0x01U;
    check_i32(slcan_bin_decode_exit(buf, (size_t)len, SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_ERR_CRC, "v2 exit corruption rejected");
}

/* --- autobaud / filter ------------------------------------------------- */

static void test_autobaud(void)
{
    slcan_bin_autobaud_request_t request = {100U};
    slcan_bin_autobaud_request_t req_out;
    slcan_bin_autobaud_response_t response = {6U, 10U, 900U};
    slcan_bin_autobaud_response_t resp_out;
    uint8_t buf[32];
    uint8_t guard[32];

    printf("case: autobaud records and candidate selection\n");

    check(slcan_bin_autobaud_rates[0] == 10000U, "rate[0] == 10k");
    check(slcan_bin_autobaud_rates[6] == 500000U, "rate[6] == 500k");
    check(slcan_bin_autobaud_rates[8] == 1000000U, "rate[8] == 1M");

    int32_t len = slcan_bin_encode_autobaud_request(
        buf, sizeof(buf), &request, SLCAN_BIN_PROTO_V1);
    check_i32(len, 4, "v1 autobaud request length == 4");
    check_i32(slcan_bin_decode_autobaud_request(buf, (size_t)len, &req_out,
                                                SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_OK, "v1 autobaud request decode");
    check(req_out.timeout_ms == 100U, "v1 autobaud timeout round-trip");

    len = slcan_bin_encode_autobaud_request(buf, sizeof(buf), &request,
                                            SLCAN_BIN_PROTO_V2);
    check_i32(len, 6, "v2 autobaud request length == 6");
    check_crc_tail(buf, (size_t)len);
    check_i32(slcan_bin_decode_autobaud_request(buf, (size_t)len, &req_out,
                                                SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_OK, "v2 autobaud request decode");
    buf[2] ^= 0x01U;
    check_i32(slcan_bin_decode_autobaud_request(buf, (size_t)len, &req_out,
                                                SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_ERR_CRC, "v2 autobaud request corruption rejected");

    len = slcan_bin_encode_autobaud_response(buf, sizeof(buf), &response,
                                             SLCAN_BIN_PROTO_V1);
    check_i32(len, 7, "v1 autobaud response length == 7");
    check(buf[2] == 6U, "autobaud rate code");
    check_i32(slcan_bin_decode_autobaud_response(buf, (size_t)len, &resp_out,
                                                 SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_OK, "v1 autobaud response decode");
    check(resp_out.rate_code == 6U && resp_out.detected == 10U &&
              resp_out.elapsed_ms == 900U,
          "v1 autobaud response values");

    len = slcan_bin_encode_autobaud_response(buf, sizeof(buf), &response,
                                             SLCAN_BIN_PROTO_V2);
    check_i32(len, 9, "v2 autobaud response length == 9");
    check_crc_tail(buf, (size_t)len);
    check_i32(slcan_bin_decode_autobaud_response(buf, (size_t)len, &resp_out,
                                                 SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_OK, "v2 autobaud response decode");
    buf[7] ^= 0x01U;
    check_i32(slcan_bin_decode_autobaud_response(buf, (size_t)len, &resp_out,
                                                 SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_ERR_CRC, "v2 autobaud response corruption rejected");

    /* 未检测到速率 */
    response.rate_code = SLCAN_BIN_AUTOBAUD_RATE_NONE;
    response.detected = 0U;
    len = slcan_bin_encode_autobaud_response(buf, sizeof(buf), &response,
                                             SLCAN_BIN_PROTO_V1);
    check_i32(len, 7, "no-rate response encodes");
    check_i32(slcan_bin_decode_autobaud_response(buf, (size_t)len, &resp_out,
                                                 SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_OK, "no-rate response decodes");
    check(resp_out.rate_code == SLCAN_BIN_AUTOBAUD_RATE_NONE,
          "no-rate response code");

    /* 非法 rate_code */
    response.rate_code = 9U;
    check_i32(slcan_bin_encode_autobaud_response(buf, sizeof(buf), &response,
                                                 SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "invalid rate code rejected on encode");
    response.rate_code = 6U;

    memset(guard, 0xA5, sizeof(guard));
    check_i32(slcan_bin_encode_autobaud_request(guard, 3U, &request,
                                                SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_CAPACITY, "autobaud short buffer rejected");
    check(guard[3] == 0xA5U, "autobaud leaves tail untouched");

    const uint16_t counts[9] = {0, 0, 5, 0, 0, 0, 0, 0, 0};
    check_i32(slcan_bin_autobaud_choose(counts, 9U), 2,
              "choose first nonzero candidate");
    const uint16_t zeros[9] = {0};
    check_i32(slcan_bin_autobaud_choose(zeros, 9U), -1,
              "choose none -> -1");
    check_i32(slcan_bin_autobaud_choose(NULL, 9U), -1, "choose NULL -> -1");
    check_i32(slcan_bin_autobaud_choose(counts, 0U), -1, "choose count 0 -> -1");
    check_i32(slcan_bin_autobaud_choose(counts, 10U), -1,
              "choose count > table -> -1");
}

static void test_filter(void)
{
    slcan_bin_filter_t filter = {0x123U, 0x7FFU, 0x1ABCDE00U, 0x1FFFFFFFU};
    slcan_bin_filter_t out;
    uint8_t buf[32];
    uint8_t guard[32];

    printf("case: filter request/ack (v1 + v2)\n");

    int32_t len = slcan_bin_encode_filter_request(buf, sizeof(buf), &filter,
                                                  SLCAN_BIN_PROTO_V1);
    check_i32(len, 14, "v1 filter request length == 14");
    check(buf[2] == 0x23U && buf[3] == 0x01U, "std id LE");
    check(buf[4] == 0xFFU && buf[5] == 0x07U, "std mask LE");
    check_i32(slcan_bin_decode_filter_request(buf, (size_t)len, &out,
                                              SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_OK, "v1 filter request decode");
    check(out.std_id == filter.std_id && out.std_mask == filter.std_mask,
          "std filter round-trip");
    check(out.ext_id == filter.ext_id && out.ext_mask == filter.ext_mask,
          "ext filter round-trip");

    len = slcan_bin_encode_filter_request(buf, sizeof(buf), &filter,
                                          SLCAN_BIN_PROTO_V2);
    check_i32(len, 16, "v2 filter request length == 16");
    check_crc_tail(buf, (size_t)len);
    check_i32(slcan_bin_decode_filter_request(buf, (size_t)len, &out,
                                              SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_OK, "v2 filter request decode");
    buf[6] ^= 0x01U;
    check_i32(slcan_bin_decode_filter_request(buf, (size_t)len, &out,
                                              SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_ERR_CRC, "v2 filter request corruption rejected");

    len = slcan_bin_encode_filter_ack(buf, sizeof(buf), &filter,
                                      SLCAN_BIN_PROTO_V2);
    check_i32(len, 16, "v2 filter ack length == 16");
    check(buf[1] == SLCAN_BIN_TYPE_FILTER_ACK, "filter ack type");
    check_i32(slcan_bin_decode_filter_ack(buf, (size_t)len, &out,
                                          SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_OK, "v2 filter ack decode");
    check_i32(slcan_bin_decode_filter_request(buf, (size_t)len, &out,
                                              SLCAN_BIN_PROTO_V2),
              SLCAN_BIN_ERR_TYPE, "filter ack is not a request");

    /* 越界 ID / mask */
    slcan_bin_filter_t bad = {0x800U, 0U, 0U, 0U};
    check_i32(slcan_bin_encode_filter_request(buf, sizeof(buf), &bad,
                                              SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ID, "std id > 0x7FF rejected");
    bad.std_id = 0U;
    bad.ext_id = 0x20000000U;
    check_i32(slcan_bin_encode_filter_request(buf, sizeof(buf), &bad,
                                              SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ID, "ext id > 0x1FFFFFFF rejected");
    bad.ext_id = 0U;
    bad.std_mask = 0x800U;
    check_i32(slcan_bin_encode_filter_request(buf, sizeof(buf), &bad,
                                              SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ID, "std mask > 0x7FF rejected");

    memset(guard, 0xA5, sizeof(guard));
    check_i32(slcan_bin_encode_filter_request(guard, 13U, &filter,
                                              SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_CAPACITY, "filter short buffer rejected");
    check(guard[13] == 0xA5U, "filter leaves tail untouched");
}

static void test_phase4_records(void)
{
    static const uint8_t protos[2] = {SLCAN_BIN_PROTO_V1, SLCAN_BIN_PROTO_V2};
    slcan_bin_error_event_t event = {
        SLCAN_BIN_ERR_EVT_BUS_OFF, SLCAN_BIN_BUS_STATE_OFF, 255U, 0U,
        0x12345678U};
    slcan_bin_error_event_t event_out;
    slcan_bin_bus_stats_t stats;
    slcan_bin_bus_stats_t stats_out;
    slcan_bin_timesync_request_t request = {0x11223344U};
    slcan_bin_timesync_request_t request_out;
    slcan_bin_timesync_response_t response = {0xDEADBEEFU, 5000U, 0x11223344U};
    slcan_bin_timesync_response_t response_out;
    uint8_t buf[80];
    uint8_t guard[80];

    printf("case: error event / bus stats / time sync records (v1 + v2)\n");

    memset(&stats, 0, sizeof(stats));
    stats.bus_state = SLCAN_BIN_BUS_STATE_PASSIVE;
    stats.tec = 128U;
    stats.rec = 64U;
    stats.tx_frames = 1U;
    stats.rx_frames = 2U;
    stats.err_warning = 3U;
    stats.err_passive = 4U;
    stats.err_bus_off = 5U;
    stats.err_proto_arb = 6U;
    stats.err_proto_data = 7U;
    stats.err_ack = 8U;
    stats.err_crc = 9U;
    stats.err_stuff = 10U;
    stats.err_form = 11U;
    stats.err_bit = 12U;
    stats.err_other = 13U;
    stats.err_drop = 14U;

    for (unsigned p = 0; p < 2U; p++)
    {
        uint8_t proto = protos[p];
        size_t crc = (proto == SLCAN_BIN_PROTO_V2) ? SLCAN_BIN_CRC_LEN : 0U;
        int32_t len;

        /* --- 0x07 / 0x87 错误事件 --- */
        len = slcan_bin_encode_error_event(buf, sizeof(buf), &event, proto);
        check_i32(len, (int32_t)(SLCAN_BIN_ERR_EVENT_WIRE_LEN + crc),
                  "error event length");
        check(buf[1] == SLCAN_BIN_TYPE_ERR_EVENT, "error event type");
        check(buf[2] == event.event && buf[3] == event.bus_state &&
                  buf[4] == event.tec && buf[5] == event.rec,
              "error event fields in wire order");
        check_i32(slcan_bin_decode_error_event(buf, (size_t)len, &event_out,
                                               proto),
                  SLCAN_BIN_OK, "error event decode");
        check(event_out.event == event.event &&
                  event_out.bus_state == event.bus_state &&
                  event_out.tec == event.tec && event_out.rec == event.rec &&
                  event_out.timestamp == event.timestamp,
              "error event round-trip");

        check_i32(slcan_bin_decode_error_event(buf, (size_t)len - 1U,
                                               &event_out, proto),
                  SLCAN_BIN_ERR_TRUNCATED, "error event truncated");
        check_i32(slcan_bin_decode_error_event(buf, (size_t)len + 1U,
                                               &event_out, proto),
                  SLCAN_BIN_ERR_TRAILING, "error event trailing");

        len = slcan_bin_encode_error_ack(buf, sizeof(buf), &event, proto);
        check(buf[1] == SLCAN_BIN_TYPE_ERR_ACK, "error ack type");
        check_i32(slcan_bin_decode_error_ack(buf, (size_t)len, &event_out,
                                             proto),
                  SLCAN_BIN_OK, "error ack decode");
        check_i32(slcan_bin_decode_error_event(buf, (size_t)len, &event_out,
                                               proto),
                  SLCAN_BIN_ERR_TYPE, "error ack is not an event");

        memset(guard, 0xA5, sizeof(guard));
        check_i32(slcan_bin_encode_error_event(guard, 9U + crc, &event, proto),
                  SLCAN_BIN_ERR_CAPACITY, "error event short buffer");

        if (proto == SLCAN_BIN_PROTO_V2)
        {
            len = slcan_bin_encode_error_event(buf, sizeof(buf), &event, proto);
            buf[6] ^= 0x01U;
            check_i32(slcan_bin_decode_error_event(buf, (size_t)len,
                                                   &event_out, proto),
                      SLCAN_BIN_ERR_CRC, "error event CRC corruption");
        }

        /* --- 0x08 / 0x88 总线统计 --- */
        len = slcan_bin_encode_bus_stats_request(buf, sizeof(buf), proto);
        check_i32(len, 2 + (int32_t)crc, "bus stats query length");
        check_i32(slcan_bin_decode_bus_stats_request(buf, (size_t)len, proto),
                  SLCAN_BIN_OK, "bus stats query decode");
        check_i32(slcan_bin_decode_stats_request(buf, (size_t)len, proto),
                  SLCAN_BIN_ERR_TYPE, "bus stats query is not 0x03");

        len = slcan_bin_encode_bus_stats(buf, sizeof(buf), &stats, proto);
        check_i32(len, (int32_t)(SLCAN_BIN_BUS_STATS_WIRE_LEN + crc),
                  "bus stats response length");
        check(buf[1] == SLCAN_BIN_TYPE_BUS_STATS_RESPONSE, "bus stats type");
        /* 编码器强制 reserved = 0，即使调用方结构体里是非 0 */
        check(stats.reserved == 0U, "bus stats reserved starts zero");
        stats.reserved = 0xAAU;
        len = slcan_bin_encode_bus_stats(buf, sizeof(buf), &stats, proto);
        check(buf[5] == 0U, "bus stats encode forces reserved zero");
        stats.reserved = 0U;
        check(buf[2] == stats.bus_state && buf[3] == stats.tec &&
                  buf[4] == stats.rec && buf[5] == 0U,
              "bus stats header fields");
        check_i32(slcan_bin_decode_bus_stats(buf, (size_t)len, &stats_out,
                                             proto),
                  SLCAN_BIN_OK, "bus stats decode");
        check(stats_out.bus_state == stats.bus_state &&
                  stats_out.tec == stats.tec && stats_out.rec == stats.rec &&
                  stats_out.tx_frames == stats.tx_frames &&
                  stats_out.rx_frames == stats.rx_frames &&
                  stats_out.err_warning == stats.err_warning &&
                  stats_out.err_passive == stats.err_passive &&
                  stats_out.err_bus_off == stats.err_bus_off &&
                  stats_out.err_proto_arb == stats.err_proto_arb &&
                  stats_out.err_proto_data == stats.err_proto_data &&
                  stats_out.err_ack == stats.err_ack &&
                  stats_out.err_crc == stats.err_crc &&
                  stats_out.err_stuff == stats.err_stuff &&
                  stats_out.err_form == stats.err_form &&
                  stats_out.err_bit == stats.err_bit &&
                  stats_out.err_other == stats.err_other &&
                  stats_out.err_drop == stats.err_drop,
              "bus stats round-trip");

        check_i32(slcan_bin_decode_bus_stats(buf, (size_t)len - 1U,
                                             &stats_out, proto),
                  SLCAN_BIN_ERR_TRUNCATED, "bus stats truncated");
        check_i32(slcan_bin_decode_bus_stats(buf, (size_t)len + 1U,
                                             &stats_out, proto),
                  SLCAN_BIN_ERR_TRAILING, "bus stats trailing");

        /* reserved 非 0 必须拒绝；v2 需要先修正 CRC 才能测到该分支 */
        buf[5] = 1U;
        if (proto == SLCAN_BIN_PROTO_V2)
        {
            uint16_t crc_value = slcan_bin_crc16_ccitt_false(
                buf, (size_t)len - SLCAN_BIN_CRC_LEN);
            buf[(size_t)len - 2U] = (uint8_t)(crc_value & 0xFFU);
            buf[(size_t)len - 1U] = (uint8_t)(crc_value >> 8);
        }
        check_i32(slcan_bin_decode_bus_stats(buf, (size_t)len, &stats_out,
                                             proto),
                  SLCAN_BIN_ERR_FLAGS, "bus stats reserved rejected");
        buf[5] = 0U;

        memset(guard, 0xA5, sizeof(guard));
        check_i32(slcan_bin_encode_bus_stats(guard,
                                             SLCAN_BIN_BUS_STATS_WIRE_LEN +
                                                 crc - 1U,
                                             &stats, proto),
                  SLCAN_BIN_ERR_CAPACITY, "bus stats short buffer");

        /* --- 0x09 / 0x89 时间同步 --- */
        len = slcan_bin_encode_timesync_request(buf, sizeof(buf), &request,
                                                proto);
        check_i32(len, (int32_t)(SLCAN_BIN_TIMESYNC_REQUEST_WIRE_LEN + crc),
                  "timesync request length");
        check_i32(slcan_bin_decode_timesync_request(buf, (size_t)len,
                                                    &request_out, proto),
                  SLCAN_BIN_OK, "timesync request decode");
        check(request_out.host_ms == request.host_ms,
              "timesync request round-trip");
        check_i32(slcan_bin_decode_timesync_request(buf, (size_t)len - 1U,
                                                    &request_out, proto),
                  SLCAN_BIN_ERR_TRUNCATED, "timesync request truncated");

        len = slcan_bin_encode_timesync_response(buf, sizeof(buf), &response,
                                                 proto);
        check_i32(len, (int32_t)(SLCAN_BIN_TIMESYNC_RESPONSE_WIRE_LEN + crc),
                  "timesync response length");
        check_i32(slcan_bin_decode_timesync_response(buf, (size_t)len,
                                                     &response_out, proto),
                  SLCAN_BIN_OK, "timesync response decode");
        check(response_out.device_tick == response.device_tick &&
                  response_out.device_ms == response.device_ms &&
                  response_out.host_ms_echo == response.host_ms_echo,
              "timesync response round-trip");
        check_i32(slcan_bin_decode_timesync_response(buf, (size_t)len - 1U,
                                                     &response_out, proto),
                  SLCAN_BIN_ERR_TRUNCATED, "timesync response truncated");
        check_i32(slcan_bin_decode_timesync_response(buf, (size_t)len + 1U,
                                                     &response_out, proto),
                  SLCAN_BIN_ERR_TRAILING, "timesync response trailing");
    }

    /* 随机长度/内容 fuzz：只验证 ASan/UBSan 下不越界、不崩溃 */
    rng_state = 0x4B1D4B1DU;
    for (int iter = 0; iter < 20000; iter++)
    {
        uint8_t proto = (rng_next() & 1U) ? SLCAN_BIN_PROTO_V1
                                          : SLCAN_BIN_PROTO_V2;
        size_t len = rng_next() % sizeof(buf);
        for (size_t i = 0; i < len; i++)
            buf[i] = (uint8_t)rng_next();

        switch (rng_next() % 6U)
        {
        case 0:
            (void)slcan_bin_decode_error_event(buf, len, &event_out, proto);
            break;
        case 1:
            (void)slcan_bin_decode_error_ack(buf, len, &event_out, proto);
            break;
        case 2:
            (void)slcan_bin_decode_bus_stats_request(buf, len, proto);
            break;
        case 3:
            (void)slcan_bin_decode_bus_stats(buf, len, &stats_out, proto);
            break;
        case 4:
            (void)slcan_bin_decode_timesync_request(buf, len, &request_out,
                                                    proto);
            break;
        default:
            (void)slcan_bin_decode_timesync_response(buf, len, &response_out,
                                                     proto);
            break;
        }
    }
    check(1, "phase 4 record fuzz completed");

    /* 参数校验 */
    check_i32(slcan_bin_encode_error_event(NULL, sizeof(buf), &event,
                                           SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "error event NULL out");
    check_i32(slcan_bin_encode_error_event(buf, sizeof(buf), NULL,
                                           SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "error event NULL event");
    check_i32(slcan_bin_encode_bus_stats(buf, sizeof(buf), &stats, 3U),
              SLCAN_BIN_ERR_ARG, "bus stats bad proto");
    check_i32(slcan_bin_decode_timesync_response(buf, 0U, &response_out,
                                                 SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_TRUNCATED, "timesync zero length");
}

static void test_device_info(void)
{
    static const uint8_t protos[2] = {SLCAN_BIN_PROTO_V1, SLCAN_BIN_PROTO_V2};
    slcan_bin_device_info_t info;
    slcan_bin_device_info_t out;
    uint8_t buf[48];
    uint8_t guard[48];

    printf("case: device info record (0x0A / 0x8A)\n");

    memset(&info, 0, sizeof(info));
    info.reset_cause = SLCAN_BIN_RESET_CAUSE_PIN | SLCAN_BIN_RESET_CAUSE_IWDG;
    info.iwdg_enabled = 1U;
    memcpy(info.fw_version, "1.0.0", 5U);
    info.heap_free = 12345U;
    info.heap_min = 8000U;
    info.stack_canrx = 300U;
    info.stack_usbrx = 280U;
    info.uptime_ms = 5000U;

    for (unsigned p = 0; p < 2U; p++)
    {
        uint8_t proto = protos[p];
        size_t crc = (proto == SLCAN_BIN_PROTO_V2) ? SLCAN_BIN_CRC_LEN : 0U;
        int32_t len;

        len = slcan_bin_encode_device_info_request(buf, sizeof(buf), proto);
        check_i32(len, (int32_t)(2U + crc), "device info request length");
        check(buf[1] == SLCAN_BIN_TYPE_DEVICE_INFO, "device info request type");
        check_i32(slcan_bin_decode_device_info_request(buf, (size_t)len, proto),
                  SLCAN_BIN_OK, "device info request decode");
        check_i32(slcan_bin_decode_stats_request(buf, (size_t)len, proto),
                  SLCAN_BIN_ERR_TYPE, "device info request is not 0x03");

        len = slcan_bin_encode_device_info(buf, sizeof(buf), &info, proto);
        check_i32(len, (int32_t)(SLCAN_BIN_DEVICE_INFO_WIRE_LEN + crc),
                  "device info response length");
        check(buf[1] == SLCAN_BIN_TYPE_DEVICE_INFO_RESPONSE,
              "device info response type");
        check(buf[2] == info.reset_cause && buf[3] == 1U,
              "device info header fields");
        check(memcmp(&buf[4], info.fw_version, 8U) == 0,
              "device info version bytes");
        check_i32(slcan_bin_decode_device_info(buf, (size_t)len, &out, proto),
                  SLCAN_BIN_OK, "device info decode");
        check(out.reset_cause == info.reset_cause &&
                  out.iwdg_enabled == info.iwdg_enabled &&
                  memcmp(out.fw_version, info.fw_version, 8U) == 0 &&
                  out.heap_free == info.heap_free &&
                  out.heap_min == info.heap_min &&
                  out.stack_canrx == info.stack_canrx &&
                  out.stack_usbrx == info.stack_usbrx &&
                  out.uptime_ms == info.uptime_ms,
              "device info round-trip");

        check_i32(slcan_bin_decode_device_info(buf, (size_t)len - 1U, &out,
                                               proto),
                  SLCAN_BIN_ERR_TRUNCATED, "device info truncated");
        check_i32(slcan_bin_decode_device_info(buf, (size_t)len + 1U, &out,
                                               proto),
                  SLCAN_BIN_ERR_TRAILING, "device info trailing");

        memset(guard, 0xA5, sizeof(guard));
        check_i32(slcan_bin_encode_device_info(
                      guard, SLCAN_BIN_DEVICE_INFO_WIRE_LEN + crc - 1U, &info,
                      proto),
                  SLCAN_BIN_ERR_CAPACITY, "device info short buffer");

        info.iwdg_enabled = 2U;
        len = slcan_bin_encode_device_info(buf, sizeof(buf), &info, proto);
        check_i32(slcan_bin_decode_device_info(buf, (size_t)len, &out, proto),
                  SLCAN_BIN_ERR_FLAGS, "device info rejects iwdg > 1");
        info.iwdg_enabled = 1U;

        if (proto == SLCAN_BIN_PROTO_V2)
        {
            len = slcan_bin_encode_device_info(buf, sizeof(buf), &info, proto);
            buf[12] ^= 0x01U;
            check_i32(slcan_bin_decode_device_info(buf, (size_t)len, &out,
                                                   proto),
                      SLCAN_BIN_ERR_CRC, "device info CRC corruption");
        }
    }

    check(slcan_bin_reset_cause_primary(0U) ==
              SLCAN_BIN_RESET_CAUSE_UNKNOWN,
          "reset cause zero -> unknown");
    check(slcan_bin_reset_cause_primary(SLCAN_BIN_RESET_CAUSE_PIN |
                                        SLCAN_BIN_RESET_CAUSE_IWDG) ==
              SLCAN_BIN_RESET_CAUSE_IWDG,
          "reset cause IWDG priority");
    check(slcan_bin_reset_cause_primary(SLCAN_BIN_RESET_CAUSE_PIN |
                                        SLCAN_BIN_RESET_CAUSE_BOR) ==
              SLCAN_BIN_RESET_CAUSE_BOR,
          "reset cause BOR before PIN");
    check(slcan_bin_reset_cause_primary(SLCAN_BIN_RESET_CAUSE_SOFTWARE |
                                        SLCAN_BIN_RESET_CAUSE_WWDG) ==
              SLCAN_BIN_RESET_CAUSE_WWDG,
          "reset cause WWDG before software");
    check(strcmp(slcan_bin_reset_cause_name(SLCAN_BIN_RESET_CAUSE_IWDG),
                 "iwdg") == 0,
          "reset cause name IWDG");
    check(strcmp(slcan_bin_reset_cause_name(SLCAN_BIN_RESET_CAUSE_PIN |
                                            SLCAN_BIN_RESET_CAUSE_IWDG),
                 "multiple") == 0,
          "reset cause name multiple");
    check(strcmp(slcan_bin_reset_cause_name(0U), "unknown") == 0,
          "reset cause name zero");
    check(SLCAN_BIN_ERR_EVT_INIT_FAILURE == 14U,
          "init failure event code is 14");
}

static void test_uart_stats(void)
{
    static const uint8_t protos[2] = {SLCAN_BIN_PROTO_V1, SLCAN_BIN_PROTO_V2};
    slcan_bin_uart_stats_t stats;
    slcan_bin_uart_stats_t out;
    uint8_t buf[48];
    uint8_t guard[48];

    printf("case: UART stats record (0x0B / 0x8B)\n");

    memset(&stats, 0, sizeof(stats));
    stats.baud = 921600U;
    stats.rx_drop = 123U;
    stats.tx_drop = 4U;
    stats.uart_errors = 2U;
    stats.bridge_defer = 5U;
    stats.bridge_drop = 6U;
    stats.rx_available = 37U;
    stats.tx_free = 128U;
    stats.rx_ring_size = 256U;
    stats.tx_ring_size = 256U;
    stats.flow_control = 0U;

    for (unsigned p = 0; p < 2U; p++)
    {
        uint8_t proto = protos[p];
        size_t crc = (proto == SLCAN_BIN_PROTO_V2) ? SLCAN_BIN_CRC_LEN : 0U;
        int32_t len;

        len = slcan_bin_encode_uart_stats_request(buf, sizeof(buf), proto);
        check_i32(len, (int32_t)(2U + crc), "uart stats request length");
        check(buf[1] == SLCAN_BIN_TYPE_UART_STATS_QUERY,
              "uart stats request type");
        check_i32(slcan_bin_decode_uart_stats_request(buf, (size_t)len, proto),
                  SLCAN_BIN_OK, "uart stats request decode");
        check_i32(slcan_bin_decode_stats_request(buf, (size_t)len, proto),
                  SLCAN_BIN_ERR_TYPE, "uart stats request is not 0x03");

        len = slcan_bin_encode_uart_stats(buf, sizeof(buf), &stats, proto);
        check_i32(len, (int32_t)(SLCAN_BIN_UART_STATS_WIRE_LEN + crc),
                  "uart stats response length");
        check(buf[1] == SLCAN_BIN_TYPE_UART_STATS_RESPONSE,
              "uart stats response type");
        check(buf[34] == 0U && buf[35] == 0U && buf[36] == 0U &&
                  buf[37] == 0U,
              "uart stats reserved zero");

        memset(&out, 0xA5, sizeof(out));
        check_i32(slcan_bin_decode_uart_stats(buf, (size_t)len, &out, proto),
                  SLCAN_BIN_OK, "uart stats decode");
        check(out.baud == stats.baud && out.rx_drop == stats.rx_drop &&
                  out.tx_drop == stats.tx_drop &&
                  out.uart_errors == stats.uart_errors &&
                  out.bridge_defer == stats.bridge_defer &&
                  out.bridge_drop == stats.bridge_drop &&
                  out.rx_available == stats.rx_available &&
                  out.tx_free == stats.tx_free &&
                  out.rx_ring_size == stats.rx_ring_size &&
                  out.tx_ring_size == stats.tx_ring_size &&
                  out.flow_control == stats.flow_control,
              "uart stats round-trip");

        check_i32(slcan_bin_decode_uart_stats(buf, (size_t)len - 1U, &out,
                                               proto),
                  SLCAN_BIN_ERR_TRUNCATED, "uart stats truncated");
        check_i32(slcan_bin_decode_uart_stats(buf, (size_t)len + 1U, &out,
                                               proto),
                  SLCAN_BIN_ERR_TRAILING, "uart stats trailing");

        memset(guard, 0xA5, sizeof(guard));
        check_i32(slcan_bin_encode_uart_stats(
                      guard, SLCAN_BIN_UART_STATS_WIRE_LEN + crc - 1U, &stats,
                      proto),
                  SLCAN_BIN_ERR_CAPACITY, "uart stats short buffer");

        /* 合法 flow 位可通过，保留位或非 0 reserved 拒绝 */
        stats.flow_control = SLCAN_BIN_UART_FLOW_HW | SLCAN_BIN_UART_FLOW_SW;
        len = slcan_bin_encode_uart_stats(buf, sizeof(buf), &stats, proto);
        check_i32(slcan_bin_decode_uart_stats(buf, (size_t)len, &out, proto),
                  SLCAN_BIN_OK, "uart stats flow bits accepted");
        check(out.flow_control ==
                  (SLCAN_BIN_UART_FLOW_HW | SLCAN_BIN_UART_FLOW_SW),
              "uart stats flow bits round-trip");

        stats.flow_control = SLCAN_BIN_UART_FLOW_RESERVED;
        len = slcan_bin_encode_uart_stats(buf, sizeof(buf), &stats, proto);
        check_i32(slcan_bin_decode_uart_stats(buf, (size_t)len, &out, proto),
                  SLCAN_BIN_ERR_FLAGS, "uart stats rejects reserved flow bit");
        stats.flow_control = 0U;

        len = slcan_bin_encode_uart_stats(buf, sizeof(buf), &stats, proto);
        buf[35] = 1U;
        /* v2 修改字节会使 CRC 先失败；v1 直接命中 reserved 校验 */
        check_i32(slcan_bin_decode_uart_stats(buf, (size_t)len, &out, proto),
                  (proto == SLCAN_BIN_PROTO_V2) ? SLCAN_BIN_ERR_CRC
                                                : SLCAN_BIN_ERR_FLAGS,
                  "uart stats reserved byte rejected");

        if (proto == SLCAN_BIN_PROTO_V2)
        {
            len = slcan_bin_encode_uart_stats(buf, sizeof(buf), &stats, proto);
            buf[10] ^= 0x01U;
            check_i32(slcan_bin_decode_uart_stats(buf, (size_t)len, &out,
                                                   proto),
                      SLCAN_BIN_ERR_CRC, "uart stats CRC corruption");
        }
    }
}

static void test_uart_flow(void)
{
    static const uint8_t protos[2] = {SLCAN_BIN_PROTO_V1, SLCAN_BIN_PROTO_V2};
    static const uint8_t modes[2] = {
        SLCAN_BIN_UART_FLOW_MODE_NONE,
        SLCAN_BIN_UART_FLOW_MODE_XON_XOFF,
    };
    uint8_t buf[16];
    uint8_t out_mode = 0xFFU;

    printf("case: UART flow control record (0x0C / 0x8C)\n");

    for (unsigned p = 0; p < 2U; p++)
    {
        uint8_t proto = protos[p];
        size_t crc = (proto == SLCAN_BIN_PROTO_V2) ? SLCAN_BIN_CRC_LEN : 0U;
        int32_t len;

        for (unsigned m = 0; m < 2U; m++)
        {
            uint8_t mode = modes[m];

            len = slcan_bin_encode_uart_flow_request(buf, sizeof(buf), mode,
                                                     proto);
            check_i32(len, (int32_t)(SLCAN_BIN_UART_FLOW_WIRE_LEN + crc),
                      "uart flow request length");
            check(buf[0] == SLCAN_BIN_MAGIC &&
                      buf[1] == SLCAN_BIN_TYPE_UART_FLOW && buf[2] == mode,
                  "uart flow request bytes");
            check_i32(slcan_bin_decode_uart_flow_request(
                          buf, (size_t)len, &out_mode, proto),
                      SLCAN_BIN_OK, "uart flow request decode");
            check(out_mode == mode, "uart flow request mode round-trip");
            check_i32(slcan_bin_decode_uart_flow_response(
                          buf, (size_t)len, &out_mode, proto),
                      SLCAN_BIN_ERR_TYPE,
                      "uart flow request is not response");

            len = slcan_bin_encode_uart_flow_response(buf, sizeof(buf), mode,
                                                      proto);
            check_i32(len, (int32_t)(SLCAN_BIN_UART_FLOW_WIRE_LEN + crc),
                      "uart flow response length");
            check(buf[1] == SLCAN_BIN_TYPE_UART_FLOW_RESPONSE &&
                      buf[2] == mode,
                  "uart flow response bytes");
            out_mode = 0xFFU;
            check_i32(slcan_bin_decode_uart_flow_response(
                          buf, (size_t)len, &out_mode, proto),
                      SLCAN_BIN_OK, "uart flow response decode");
            check(out_mode == mode, "uart flow response mode round-trip");
            check_i32(slcan_bin_decode_uart_flow_request(
                          buf, (size_t)len, &out_mode, proto),
                      SLCAN_BIN_ERR_TYPE,
                      "uart flow response is not request");

            check_i32(slcan_bin_decode_uart_flow_request(
                          buf, (size_t)len - 1U, &out_mode, proto),
                      SLCAN_BIN_ERR_TRUNCATED, "uart flow truncated");
            check_i32(slcan_bin_decode_uart_flow_request(
                          buf, (size_t)len + 1U, &out_mode, proto),
                      SLCAN_BIN_ERR_TRAILING, "uart flow trailing");

            if (proto == SLCAN_BIN_PROTO_V2)
            {
                len = slcan_bin_encode_uart_flow_request(buf, sizeof(buf),
                                                         mode, proto);
                buf[2] ^= 0x01U;
                check_i32(slcan_bin_decode_uart_flow_request(
                              buf, (size_t)len, &out_mode, proto),
                          SLCAN_BIN_ERR_CRC, "uart flow CRC corruption");
            }
        }

        check_i32(slcan_bin_encode_uart_flow_request(
                      buf, sizeof(buf), SLCAN_BIN_UART_FLOW_MODE_XON_XOFF + 1U,
                      proto),
                  SLCAN_BIN_ERR_FLAGS, "uart flow invalid mode encode");
        check_i32(slcan_bin_encode_uart_flow_request(
                      buf, SLCAN_BIN_UART_FLOW_WIRE_LEN + crc - 1U,
                      SLCAN_BIN_UART_FLOW_MODE_NONE, proto),
                  SLCAN_BIN_ERR_CAPACITY, "uart flow short buffer");
        check_i32(slcan_bin_encode_uart_flow_request(
                      NULL, sizeof(buf), SLCAN_BIN_UART_FLOW_MODE_NONE, proto),
                  SLCAN_BIN_ERR_ARG, "uart flow NULL buffer");
    }

    /* v1 解码拒绝未知 mode（先校验类型/CRC，再校验 mode）。 */
    buf[0] = SLCAN_BIN_MAGIC;
    buf[1] = SLCAN_BIN_TYPE_UART_FLOW;
    buf[2] = 2U;
    check_i32(slcan_bin_decode_uart_flow_request(buf, 3U, &out_mode,
                                                  SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_FLAGS, "uart flow rejects unknown mode");
    check_i32(slcan_bin_decode_uart_flow_request(buf, 3U, NULL,
                                                  SLCAN_BIN_PROTO_V1),
              SLCAN_BIN_ERR_ARG, "uart flow NULL mode output");
}

static void test_error_code_mapping(void)
{
    printf("case: negative error code -> u8 mapping\n");

    check(slcan_bin_error_code(SLCAN_BIN_ERR_ARG) == SLCAN_BIN_ERRC_ARG,
          "ERR_ARG -> 1");
    check(slcan_bin_error_code(SLCAN_BIN_ERR_MAGIC) == SLCAN_BIN_ERRC_MAGIC,
          "ERR_MAGIC -> 2");
    check(slcan_bin_error_code(SLCAN_BIN_ERR_TYPE) == SLCAN_BIN_ERRC_TYPE,
          "ERR_TYPE -> 3");
    check(slcan_bin_error_code(SLCAN_BIN_ERR_COUNT) == SLCAN_BIN_ERRC_COUNT,
          "ERR_COUNT -> 4");
    check(slcan_bin_error_code(SLCAN_BIN_ERR_TRUNCATED) ==
              SLCAN_BIN_ERRC_TRUNCATED,
          "ERR_TRUNCATED -> 5");
    check(slcan_bin_error_code(SLCAN_BIN_ERR_FLAGS) == SLCAN_BIN_ERRC_FLAGS,
          "ERR_FLAGS -> 6");
    check(slcan_bin_error_code(SLCAN_BIN_ERR_ID) == SLCAN_BIN_ERRC_ID,
          "ERR_ID -> 7");
    check(slcan_bin_error_code(SLCAN_BIN_ERR_DLC) == SLCAN_BIN_ERRC_DLC,
          "ERR_DLC -> 8");
    check(slcan_bin_error_code(SLCAN_BIN_ERR_CAPACITY) ==
              SLCAN_BIN_ERRC_CAPACITY,
          "ERR_CAPACITY -> 9");
    check(slcan_bin_error_code(SLCAN_BIN_ERR_TRAILING) ==
              SLCAN_BIN_ERRC_TRAILING,
          "ERR_TRAILING -> 10");
    check(slcan_bin_error_code(SLCAN_BIN_ERR_CRC) == SLCAN_BIN_ERRC_CRC,
          "ERR_CRC -> 12");
    check(slcan_bin_error_code(SLCAN_BIN_ERR_PROTO) == SLCAN_BIN_ERRC_PROTO,
          "ERR_PROTO -> 14");
    check(slcan_bin_error_code(0) == SLCAN_BIN_ERRC_NONE, "OK -> 0");
    check(slcan_bin_error_code(-99) == SLCAN_BIN_ERRC_NONE,
          "unknown negative -> 0");
}

static void test_timestamp_extend(void)
{
    printf("case: 16-bit hardware timestamp extension\n");

    /* 无回绕：ts < now */
    check(slcan_bin_extend_timestamp(0x1000U, 0x1010U, 0U, 0) == 0x1000U,
          "same epoch");
    check(slcan_bin_extend_timestamp(0x1000U, 0x1010U, 7U, 0) == 0x71000U,
          "same epoch with epoch 7");

    /* 回绕已计入 epoch：ts > now -> 上一周期 */
    check(slcan_bin_extend_timestamp(0xFFF0U, 0x0010U, 3U, 0) == 0x2FFF0U,
          "processed wrap -> previous epoch");
    check(slcan_bin_extend_timestamp(0xFFF0U, 0x0010U, 0U, 0) == 0x0FFF0U,
          "processed wrap at epoch 0 clamps");

    /* 回绕尚未处理（IR.TSW 置位）：ts > now -> 当前 epoch */
    check(slcan_bin_extend_timestamp(0xFFF0U, 0x0010U, 3U, 1) == 0x3FFF0U,
          "pending wrap, frame before wrap");
    /* 回绕尚未处理：ts <= now -> 下一个 epoch */
    check(slcan_bin_extend_timestamp(0x0010U, 0x0020U, 3U, 1) == 0x40010U,
          "pending wrap, frame after wrap");

    /* 边界：ts == now 且回绕未处理，视为回绕之后 */
    check(slcan_bin_extend_timestamp(0x0020U, 0x0020U, 3U, 1) == 0x40020U,
          "pending wrap, ts == now");
}

/* --- fuzzing ----------------------------------------------------------- */

static void test_fuzz_decode(void)
{
    slcan_bin_frame_t frames[16];
    uint8_t buf[320];
    const int iterations = 100000;

    printf("case: v1/v2 decoder fuzz %d iterations\n", iterations);
    rng_state = 0xC0FFEE01U;

    for (int iter = 0; iter < iterations; iter++)
    {
        size_t len = (size_t)(rng_next() % (uint32_t)(sizeof(buf) + 1U));
        for (size_t i = 0; i < len; i++)
        {
            buf[i] = (uint8_t)rng_next();
        }

        /* 一半样本强制成看似合法的头部，深入解析路径 */
        if ((rng_next() & 1U) != 0U && len >= 1U)
        {
            buf[0] = SLCAN_BIN_MAGIC;
            if (len >= 2U)
                buf[1] = (rng_next() & 1U) ? SLCAN_BIN_TYPE_TX_BATCH
                                           : SLCAN_BIN_TYPE_RX_REPORT;
            if (len >= 3U)
                buf[2] = (uint8_t)(rng_next() % 20U);
        }

        for (uint8_t proto = SLCAN_BIN_PROTO_V1;
             proto <= SLCAN_BIN_PROTO_V2; proto++)
        {
            int32_t rc = slcan_bin_decode_tx_batch(buf, len, frames, 16, proto);
            if (rc > 0 && rc > (int32_t)SLCAN_BIN_MAX_BATCH)
            {
                failures++;
                printf("FAIL: decoder fuzz returned %d at iteration %d\n",
                       (int)rc, iter);
                return;
            }

            rc = slcan_bin_decode_rx_report(buf, len, frames, 16, proto);
            if (rc > 0 && rc > (int32_t)SLCAN_BIN_MAX_BATCH)
            {
                failures++;
                printf("FAIL: RX decoder fuzz returned %d at iteration %d\n",
                       (int)rc, iter);
                return;
            }

            slcan_bin_stats_t stats;
            (void)slcan_bin_decode_stats_response(buf, len, &stats, proto);
            (void)slcan_bin_decode_stats_request(buf, len, proto);
            uint8_t code;
            (void)slcan_bin_decode_error(buf, len, &code, proto);
            slcan_bin_tx_done_t done;
            (void)slcan_bin_decode_tx_done(buf, len, &done, proto);
            slcan_bin_autobaud_request_t req;
            (void)slcan_bin_decode_autobaud_request(buf, len, &req, proto);
            slcan_bin_autobaud_response_t resp;
            (void)slcan_bin_decode_autobaud_response(buf, len, &resp, proto);
            slcan_bin_filter_t filter;
            (void)slcan_bin_decode_filter_request(buf, len, &filter, proto);
            (void)slcan_bin_decode_filter_ack(buf, len, &filter, proto);
            uint8_t p;
            uint8_t f;
            (void)slcan_bin_decode_enter(buf, len, &p, &f);
            (void)slcan_bin_decode_exit(buf, len, proto);
        }
    }

    check(1, "decoder fuzz completed");
}

static void make_random_frame(slcan_bin_frame_t *frame)
{
    uint8_t flags = 0;
    uint32_t raw = rng_next();

    if ((raw & 0x01U) != 0U)
        flags |= SLCAN_BIN_FLAG_FD;
    if ((raw & 0x02U) != 0U)
        flags |= SLCAN_BIN_FLAG_EXT;

    if ((flags & SLCAN_BIN_FLAG_FD) != 0U)
    {
        if ((raw & 0x04U) != 0U)
            flags |= SLCAN_BIN_FLAG_BRS;
        if ((raw & 0x08U) != 0U)
            flags |= SLCAN_BIN_FLAG_ESI;
    }
    else
    {
        if ((raw & 0x10U) != 0U)
            flags |= SLCAN_BIN_FLAG_RTR;
    }

    if ((raw & 0x20U) != 0U)
        flags |= SLCAN_BIN_FLAG_TS;

    uint8_t dlc = (uint8_t)(((flags & SLCAN_BIN_FLAG_FD) != 0U)
                                ? (rng_next() % 16U)
                                : (rng_next() % 9U));
    uint32_t id = ((flags & SLCAN_BIN_FLAG_EXT) != 0U)
                      ? (rng_next() & 0x1FFFFFFFU)
                      : (rng_next() & 0x7FFU);

    make_frame(frame, flags, dlc, id, rng_next(), (uint8_t)rng_next());
}

static void test_fuzz_roundtrip(void)
{
    const int iterations = 100000;

    printf("case: v1/v2 round-trip fuzz %d iterations\n", iterations);
    rng_state = 0xDEADBEEFU;

    for (int iter = 0; iter < iterations; iter++)
    {
        slcan_bin_frame_t frames[4];
        slcan_bin_frame_t decoded[4];
        uint8_t buf[512];
        uint8_t count = (uint8_t)(1U + rng_next() % 4U);
        uint8_t proto = (rng_next() & 1U) ? SLCAN_BIN_PROTO_V1
                                          : SLCAN_BIN_PROTO_V2;

        for (uint8_t i = 0; i < count; i++)
        {
            make_random_frame(&frames[i]);
        }

        int32_t len = slcan_bin_encode_tx_batch(buf, sizeof(buf), frames,
                                                count, proto);
        if (len <= 0)
        {
            failures++;
            printf("FAIL: round-trip encode returned %d at iteration %d\n",
                   (int)len, iter);
            return;
        }

        int32_t got = slcan_bin_decode_tx_batch(buf, (size_t)len, decoded, 4,
                                                proto);
        if (got != (int32_t)count)
        {
            failures++;
            printf("FAIL: round-trip count %d != %d at iteration %d\n", (int)got,
                   (int)count, iter);
            return;
        }

        for (uint8_t i = 0; i < count; i++)
        {
            check_frame_equal(&frames[i], &decoded[i],
                              (frames[i].flags & SLCAN_BIN_FLAG_TS) != 0U,
                              "round-trip fuzz frame");
            if (failures != 0)
            {
                printf("FAIL: round-trip mismatch at iteration %d record %u\n",
                       iter, (unsigned)i);
                return;
            }
        }
    }

    check(1, "round-trip fuzz completed");
}

int main(void)
{
    printf("slcan_bin codec test (Phase 4)\n");

    test_crc16();
    test_tx_roundtrip();
    test_tx_v2();
    test_tx_encode_capacity();
    test_tx_decode_malformed();
    test_rx_record();
    test_stats();
    test_tx_done();
    test_error_record();
    test_enter_exit();
    test_autobaud();
    test_filter();
    test_phase4_records();
    test_device_info();
    test_uart_stats();
    test_uart_flow();
    test_error_code_mapping();
    test_timestamp_extend();
    test_fuzz_decode();
    test_fuzz_roundtrip();

    if (failures == 0)
    {
        printf("PASS\n");
        return 0;
    }

    printf("FAIL: %d check(s) failed\n", failures);
    return 1;
}
