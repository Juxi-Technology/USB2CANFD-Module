/*
 * Host micro-benchmark: ASCII hex conversion and SLCAN frame encoding.
 *
 * Build (from the repository root, -O2 is required for meaningful numbers):
 *   clang -O2 -Wall -Wextra \
 *     -I tests/host/stubs -I firmware/Source/App \
 *     -o /tmp/bench_ascii \
 *     tests/host/bench_ascii.c \
 *     firmware/Source/App/slcan.c tests/host/stubs/slcan_stub.c
 *   /tmp/bench_ascii
 *
 * What is measured
 *   - hex decode: the exact per-byte loops used by slcan_parse_str() before
 *     and after Phase 8. The "old" path is a local mirror copied from the
 *     pre-Phase-8 source; the "new" path indexes the production
 *     slcan_hex_nibble_table[].
 *   - frame encode: the pre-Phase-8 slcan_parse_frame() mirror vs the real
 *     slcan_parse_frame() from App/slcan.c (linked in, not re-implemented).
 *   Both implementations are checked for byte-identical output before timing.
 *
 * Caveats
 *   - This is a host (x86_64/arm64) benchmark with -O2. It quantifies the
 *     algorithmic change, not the STM32G431 cycle counts. The target build is
 *     -O2 for Cortex-M4; Flash-resident const tables behave differently on a
 *     real MCU (no data cache, but the tables are small and hot).
 *   - 1,000,000 iterations per case, best of 3 runs, alternating order.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "slcan.h"
#include "can.h"

#define ITERATIONS 1000000U
#define REPEATS 3U

/* ------------------------------------------------------------------ */
/* Old implementations (local mirrors of the pre-Phase-8 code).       */

__attribute__((noinline))
static int8_t old_hal_dlc_code_to_bytes(uint32_t hal_dlc_code)
{
    switch (hal_dlc_code)
    {
    case 0:
        return 0;
    case 1:
        return 1;
    case 2:
        return 2;
    case 3:
        return 3;
    case 4:
        return 4;
    case 5:
        return 5;
    case 6:
        return 6;
    case 7:
        return 7;
    case 8:
        return 8;
    case 9:
        return 12;
    case 10:
        return 16;
    case 11:
        return 20;
    case 12:
        return 24;
    case 13:
        return 32;
    case 14:
        return 48;
    case 15:
        return 64;
    default:
        return -1;
    }
}

__attribute__((noinline))
static uint8_t old_ascii_to_nibble(uint8_t c)
{
    if (c >= 'a')
    {
        if (c <= 'f')
            return (uint8_t)(c - ('a' - 10));
        return 0xFFU;
    }
    else if (c >= 'A')
    {
        if (c <= 'F')
            return (uint8_t)(c - ('A' - 10));
        return 0xFFU;
    }
    else
    {
        if (c <= '9')
            return (uint8_t)(c - '0');
        return 0xFFU;
    }
}

/* Returns 0 if a non-hex byte was found (the parser returns SLCAN_ERROR). */
__attribute__((noinline))
static uint32_t old_hex_decode(uint8_t *dst, const uint8_t *src, size_t n)
{
    uint32_t acc = 0U;
    size_t i;

    for (i = 0; i < n; i++)
    {
        uint8_t nibble = old_ascii_to_nibble(src[i]);
        if (nibble == 0xFFU)
            return 0U;
        dst[i] = nibble;
        acc += nibble;
    }
    return acc;
}

__attribute__((noinline))
static uint32_t new_hex_decode(uint8_t *dst, const uint8_t *src, size_t n)
{
    uint32_t acc = 0U;
    size_t i;

    for (i = 0; i < n; i++)
    {
        uint8_t nibble = slcan_hex_nibble_table[src[i]];
        if (nibble == SLCAN_HEX_INVALID)
            return 0U;
        dst[i] = nibble;
        acc += nibble;
    }
    return acc;
}

/* Local mirror of the pre-Phase-8 slcan_parse_frame() classic path. */
__attribute__((noinline))
static int32_t old_parse_frame(uint8_t *buf, FDCAN_RxHeaderTypeDef *frame_header,
                               uint8_t *frame_data)
{
    uint8_t j;

    for (j = 0; j < SLCAN_MTU; j++)
        buf[j] = '\0';

    int32_t msg_idx = 0;

    if (frame_header->FDFormat == FDCAN_CLASSIC_CAN)
    {
        if (frame_header->RxFrameType == FDCAN_DATA_FRAME)
            buf[msg_idx] = 't';
        else if (frame_header->RxFrameType == FDCAN_REMOTE_FRAME)
            buf[msg_idx] = 'r';
    }
    else
    {
        if (frame_header->BitRateSwitch == FDCAN_BRS_ON)
            buf[msg_idx] = 'b';
        else
            buf[msg_idx] = 'd';
    }

    uint8_t id_len = SLCAN_STD_ID_LEN;
    uint32_t tmp = frame_header->Identifier;

    if (frame_header->IdType == FDCAN_EXTENDED_ID)
    {
        buf[msg_idx] -= 32;
        id_len = SLCAN_EXT_ID_LEN;
        tmp = frame_header->Identifier;
    }
    msg_idx++;

    for (j = id_len; j > 0; j--)
    {
        buf[j] = (tmp & 0xF);
        tmp = tmp >> 4;
        msg_idx++;
    }

    buf[msg_idx++] = (uint8_t)frame_header->DataLength;
    int8_t bytes = old_hal_dlc_code_to_bytes(frame_header->DataLength);

    if (bytes < 0)
        return -1;
    if (bytes > 64)
        return -1;

    if (frame_header->RxFrameType != FDCAN_REMOTE_FRAME)
    {
        for (j = 0; j < (uint8_t)bytes; j++)
        {
            buf[msg_idx++] = (frame_data[j] >> 4);
            buf[msg_idx++] = (frame_data[j] & 0x0F);
        }
    }

    for (j = 1; j < msg_idx; j++)
    {
        if (buf[j] < 0xA)
            buf[j] += 0x30;
        else
            buf[j] += 0x37;
    }

    buf[msg_idx++] = '\r';
    return msg_idx;
}

/* ------------------------------------------------------------------ */
/* Timing helpers                                                      */

static double now_sec(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

typedef uint32_t (*decode_fn_t)(uint8_t *, const uint8_t *, size_t);

static double best_decode_seconds(decode_fn_t fn, uint8_t *dst,
                                  const uint8_t *src, size_t n,
                                  uint32_t *checksum)
{
    double best = 1e9;
    uint32_t acc = 0U;
    uint32_t r;

    for (r = 0; r < REPEATS; r++)
    {
        double t0 = now_sec();
        uint32_t i;

        for (i = 0; i < ITERATIONS; i++)
            acc += fn(dst, src, n);
        double dt = now_sec() - t0;

        if (dt < best)
            best = dt;
    }

    *checksum = acc;
    return best;
}

typedef int32_t (*encode_fn_t)(uint8_t *, FDCAN_RxHeaderTypeDef *, uint8_t *);

static double best_encode_seconds(encode_fn_t fn, uint8_t *out,
                                  FDCAN_RxHeaderTypeDef *header,
                                  uint8_t *data, uint32_t *checksum)
{
    double best = 1e9;
    uint32_t acc = 0U;
    uint32_t r;

    for (r = 0; r < REPEATS; r++)
    {
        double t0 = now_sec();
        uint32_t i;

        for (i = 0; i < ITERATIONS; i++)
        {
            int32_t len = fn(out, header, data);
            acc += (uint32_t)len;
            acc += out[0];
            acc += out[SLCAN_MTU - 1];
        }
        double dt = now_sec() - t0;

        if (dt < best)
            best = dt;
    }

    *checksum = acc;
    return best;
}

static void report(const char *label, double old_s, double new_s,
                   uint32_t old_sum, uint32_t new_sum)
{
    double old_ops = (double)ITERATIONS / old_s;
    double new_ops = (double)ITERATIONS / new_s;

    printf("%s\n", label);
    printf("  old: %10.0f ops/s  (%.3f s)\n", old_ops, old_s);
    printf("  new: %10.0f ops/s  (%.3f s)\n", new_ops, new_s);
    printf("  speedup: %.2fx\n", old_s / new_s);
    printf("  checksums: old=0x%08X new=0x%08X %s\n", old_sum, new_sum,
           (old_sum == new_sum) ? "(match)" : "(MISMATCH)");
}

int main(void)
{
    uint8_t hex_src[64];
    uint8_t dec_old[64];
    uint8_t dec_new[64];
    uint8_t data8[8] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11};
    uint8_t data64[64];
    uint8_t out_old[SLCAN_MTU];
    uint8_t out_new[SLCAN_MTU];
    FDCAN_RxHeaderTypeDef header;
    uint32_t sum_old;
    uint32_t sum_new;
    double old_s;
    double new_s;
    size_t i;

    /* Hex alphabet repeated twice: 64 bytes of valid digits. */
    for (i = 0; i < sizeof(hex_src); i++)
        hex_src[i] = (uint8_t)"0123456789ABCDEFabcdef"[i % 22U];

    for (i = 0; i < sizeof(data64); i++)
        data64[i] = (uint8_t)i;

    /* Verify identical output before timing. */
    memset(dec_old, 0, sizeof(dec_old));
    memset(dec_new, 0, sizeof(dec_new));
    sum_old = old_hex_decode(dec_old, hex_src, sizeof(hex_src));
    sum_new = new_hex_decode(dec_new, hex_src, sizeof(hex_src));
    if ((sum_old != sum_new) || (memcmp(dec_old, dec_new, sizeof(dec_old)) != 0))
    {
        printf("FAIL: hex decode output mismatch\n");
        return 1;
    }

    memset(&header, 0, sizeof(header));
    header.Identifier = 0x123U;
    header.IdType = FDCAN_STANDARD_ID;
    header.RxFrameType = FDCAN_DATA_FRAME;
    header.FDFormat = FDCAN_CLASSIC_CAN;
    header.BitRateSwitch = FDCAN_BRS_OFF;
    header.DataLength = FDCAN_DLC_BYTES_8;

    if (old_parse_frame(out_old, &header, data8) !=
        slcan_parse_frame(out_new, &header, data8))
    {
        printf("FAIL: classic frame length mismatch\n");
        return 1;
    }
    if (memcmp(out_old, out_new, SLCAN_MTU) != 0)
    {
        printf("FAIL: classic frame output mismatch\n");
        return 1;
    }

    printf("ASCII hex decode, 64 bytes/iteration, %u iterations, best of %u\n",
           ITERATIONS, REPEATS);
    old_s = best_decode_seconds(old_hex_decode, dec_old, hex_src,
                                sizeof(hex_src), &sum_old);
    new_s = best_decode_seconds(new_hex_decode, dec_new, hex_src,
                                sizeof(hex_src), &sum_new);
    report("  hex decode (old branch vs new table)", old_s, new_s, sum_old,
           sum_new);

    printf("Frame encode, classic standard 8 B, %u iterations, best of %u\n",
           ITERATIONS, REPEATS);
    old_s = best_encode_seconds(old_parse_frame, out_old, &header, data8,
                                &sum_old);
    new_s = best_encode_seconds(slcan_parse_frame, out_new, &header, data8,
                                &sum_new);
    report("  classic 8 B", old_s, new_s, sum_old, sum_new);

    /* Extended FD 64 B exercises the longest hex conversion + DLC table. */
    header.Identifier = 0x1ABCDEU;
    header.IdType = FDCAN_EXTENDED_ID;
    header.FDFormat = FDCAN_FD_CAN;
    header.DataLength = FDCAN_DLC_BYTES_64;
    header.BitRateSwitch = FDCAN_BRS_ON;

    if (old_parse_frame(out_old, &header, data64) !=
        slcan_parse_frame(out_new, &header, data64))
    {
        printf("FAIL: FD frame length mismatch\n");
        return 1;
    }
    if (memcmp(out_old, out_new, SLCAN_MTU) != 0)
    {
        printf("FAIL: FD frame output mismatch\n");
        return 1;
    }

    printf("Frame encode, extended FD 64 B, %u iterations, best of %u\n",
           ITERATIONS, REPEATS);
    old_s = best_encode_seconds(old_parse_frame, out_old, &header, data64,
                                &sum_old);
    new_s = best_encode_seconds(slcan_parse_frame, out_new, &header, data64,
                                &sum_new);
    report("  extended FD 64 B", old_s, new_s, sum_old, sum_new);

    printf("PASS\n");
    return 0;
}
