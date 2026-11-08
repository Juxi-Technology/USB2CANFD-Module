/*
 * Host-side regression test for the SLCAN USB RX parser.
 *
 * The feed() state machine below must stay line-by-line equivalent to
 * usbrxTask() in firmware/Source/USB_Device/App/usbd_cdc_if.c.
 * If the firmware parser changes, update this file to match.
 *
 * Build and run:
 *   clang -fsanitize=address,undefined -g -O0 \
 *     -I firmware/Source/App \
 *     -o /tmp/slcan_overflow_test tests/host/slcan_overflow_test.c \
 *     firmware/Source/App/slcan_bin.c
 *   /tmp/slcan_overflow_test
 *
 * The data buffer is allocated with exactly SLCAN_MTU bytes so that
 * AddressSanitizer turns any out-of-bounds write into a hard failure.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "slcan_bin.h"

#define SLCAN_MTU (1 + 8 + 1 + 128 + 1)
#define SLCAN_EH_START (0x80)
#define SLCAN_ERROR (-1)
#define SLCAN_OK (0)

typedef enum {
    PARSE_IDLE,
    PARSE_SLCAN,
    PARSE_RAW_LENGTH,
    PARSE_RAW,
    PARSE_RAW_DISCARD_LENGTH, /* [Phase 26] timeout before length byte */
    PARSE_RAW_DISCARD,        /* [Phase 26] discard declared payload */
    PARSE_DISCARD,
    PARSE_BULK_MAGIC,      /* [Phase 2] 0x55 seen, waiting for 0x00 */
    PARSE_BULK_ENTER_VER,  /* [Phase 3] 55 00 seen, waiting for version */
    PARSE_BULK_ENTER_V2    /* [Phase 3] 55 00 02 seen, collecting flags+CRC */
} ParseState;

typedef struct {
    ParseState state;
    uint16_t data_index;
    uint16_t raw_length;
    uint16_t raw_discard;       /* [Phase 26] abandoned H1 payload left */
    uint8_t raw_discard_first;  /* [Phase 26] resync lookahead 0/1/2 */
    uint8_t raw_discard_pending;
    uint32_t raw_discard_pending_ms;
    uint8_t *data;              /* exactly SLCAN_MTU bytes */
    int enhance;
    unsigned parse_calls;       /* slcan_parse_str() calls */
    unsigned eh_parse_calls;    /* slcan_eh_parse_str() calls */
    unsigned last_parse_len;
    unsigned acks;              /* cdc_transmit() calls */
    /* [Phase 2] binary bulk-mode mirror */
    int bulk_active;
    int bulk_proto;
    unsigned bulk_enter_calls;
    unsigned bulk_enter_v1_calls;
    unsigned bulk_enter_v2_calls;
    unsigned bulk_feed_calls;
    unsigned crc_notes;
    /* [Phase 3] enter negotiation */
    uint8_t enter_v2[3];
    uint8_t enter_v2_len;
    uint32_t now_ms;
    uint32_t enter_pending_ms;
    /* [Phase 22/23] partial-frame idle timers */
    uint32_t magic_pending_ms;
    uint32_t raw_pending_ms;
    uint32_t line_pending_ms;
    unsigned enter_errors;
} Parser;

#define SLCAN_BULK_ENTER_TIMEOUT_MS 50U
#define SLCAN_BULK_TIMEOUT_MS 100U
#define SLCAN_LINE_IDLE_TIMEOUT_MS 1000U

static Parser *g_cur;          /* parser under test, for the stubs below */
static int failures;

static void check(int cond, const char *what)
{
    if (!cond)
    {
        failures++;
        printf("FAIL: %s\n", what);
    }
}

/* --- stubs replacing the firmware dependencies ------------------------- */

static int32_t slcan_parse_str_stub(uint8_t *buf, uint8_t len)
{
    (void)buf;
    g_cur->parse_calls++;
    g_cur->last_parse_len = len;
    return SLCAN_OK;
}

static int32_t slcan_eh_parse_str_stub(uint8_t *buf)
{
    (void)buf;
    g_cur->eh_parse_calls++;
    return SLCAN_OK;
}

static void cdc_transmit_stub(uint8_t *buf, uint16_t len)
{
    (void)buf;
    (void)len;
    g_cur->acks++;
}

/* [Phase 2/3] bulk-mode stubs: this test only mirrors the ASCII dispatcher. */
static void bulk_enter_stub(uint8_t proto)
{
    g_cur->bulk_enter_calls++;
    if (proto == SLCAN_BIN_PROTO_V2)
        g_cur->bulk_enter_v2_calls++;
    else
        g_cur->bulk_enter_v1_calls++;
    g_cur->bulk_proto = proto;
    g_cur->bulk_active = 1;
}

static void bulk_feed_stub(uint8_t b)
{
    (void)b;
    g_cur->bulk_feed_calls++;
}

static void bulk_note_crc_error_stub(void)
{
    g_cur->crc_notes++;
}

/* --- mirror of the fixed usbrxTask() parser ---------------------------- */

/* [Phase 26] H1 headers are 0x80 + t/T/r/R/d/D/b/B. */
static int mirror_is_h1_header(uint8_t byte)
{
    return (byte == 0xC2U) || (byte == 0xC4U) || (byte == 0xD2U) ||
           (byte == 0xD4U) || (byte == 0xE2U) || (byte == 0xE4U) ||
           (byte == 0xF2U) || (byte == 0xF4U);
}

static void feed(Parser *p, const uint8_t *buf, uint32_t len)
{
    g_cur = p;
    /* [Phase 26] re-arm the retransmit lookahead at the start of each USB
     * message so a retry after in-flight tail bytes can still resync */
    if ((p->state == PARSE_RAW_DISCARD) && (p->raw_discard_first == 0U))
    {
        p->raw_discard_first = 1U;
    }
    for (uint32_t i = 0; i < len; i++)
    {
        uint8_t byte = buf[i];

        /* [Phase 2] bulk mode consumes every byte */
        if (p->bulk_active)
        {
            bulk_feed_stub(byte);
            continue;
        }

    reprocess:
        if (p->state == PARSE_IDLE)
        {
            p->data_index = 0;
            /* [Phase 8] empty lines / CRLF are ignored while idle */
            if ((byte == '\r') || (byte == '\n'))
            {
                /* ignore */
            }
            /* [Phase 2] 0x55 0x00 enters bulk mode in enhance mode */
            else if (p->enhance && (byte == 0x55U))
            {
                p->magic_pending_ms = p->now_ms;
                p->state = PARSE_BULK_MAGIC;
            }
            else
            {
                if (byte > SLCAN_EH_START)
                {
                    if (p->enhance)
                    {
                        p->raw_pending_ms = p->now_ms;
                        p->state = PARSE_RAW_LENGTH;
                    }
                }
                else
                {
                    p->line_pending_ms = p->now_ms;
                    p->state = PARSE_SLCAN;
                }
                p->data[p->data_index++] = byte;
            }
        }
        else if (p->state == PARSE_BULK_MAGIC)
        {
            if (byte == 0x00U)
            {
                p->enter_pending_ms = p->now_ms;
                p->state = PARSE_BULK_ENTER_VER;
            }
            else
            {
                /* not an enter record: 0x55 starts an ASCII line */
                p->state = PARSE_SLCAN;
                p->line_pending_ms = p->now_ms;
                p->data_index = 0;
                p->data[p->data_index++] = 0x55U;
                goto reprocess;
            }
        }
        else if (p->state == PARSE_BULK_ENTER_VER)
        {
            if (byte == SLCAN_BIN_PROTO_V1)
            {
                p->state = PARSE_IDLE;
                bulk_enter_stub(SLCAN_BIN_PROTO_V1);
            }
            else if (byte == SLCAN_BIN_PROTO_V2)
            {
                p->enter_v2_len = 0;
                p->state = PARSE_BULK_ENTER_V2;
            }
            else
            {
                /* legacy v1 host did not wait for the ACK */
                p->state = PARSE_IDLE;
                bulk_enter_stub(SLCAN_BIN_PROTO_V1);
                bulk_feed_stub(byte);
            }
        }
        else if (p->state == PARSE_BULK_ENTER_V2)
        {
            if (p->enter_v2_len < sizeof(p->enter_v2))
                p->enter_v2[p->enter_v2_len++] = byte;

            if (p->enter_v2_len >= sizeof(p->enter_v2))
            {
                uint8_t rec[6] = {0x55U, 0x00U, SLCAN_BIN_PROTO_V2,
                                  p->enter_v2[0], p->enter_v2[1],
                                  p->enter_v2[2]};
                uint8_t proto = 0;
                uint8_t flags = 0;
                int32_t rc = slcan_bin_decode_enter(rec, sizeof(rec), &proto,
                                                    &flags);

                p->state = PARSE_IDLE;
                p->enter_v2_len = 0;

                if (rc == SLCAN_BIN_OK)
                {
                    bulk_enter_stub(proto);
                }
                else
                {
                    if (rc == SLCAN_BIN_ERR_CRC)
                        bulk_note_crc_error_stub();
                    p->enter_errors++;
                }
            }
        }
        else if (p->state == PARSE_SLCAN)
        {
            /* [Phase 23] every byte refreshes the line idle timer */
            p->line_pending_ms = p->now_ms;
            if (byte == '\r')
            {
                int32_t result = slcan_parse_str_stub(p->data, (uint8_t)p->data_index);
                if (result == SLCAN_OK)
                {
                    cdc_transmit_stub(NULL, 0);
                }
                else if (result == SLCAN_ERROR)
                {
                    cdc_transmit_stub(NULL, 0);
                }
                p->state = PARSE_IDLE;
            }
            else if (p->data_index >= SLCAN_MTU)
            {
                p->state = PARSE_DISCARD;
            }
            else
            {
                p->data[p->data_index++] = byte;
            }
        }
        else if (p->state == PARSE_RAW_LENGTH)
        {
            /* [Phase 23] refresh the H1 timer per byte */
            p->raw_pending_ms = p->now_ms;
            /* [Phase 26] only a known H1 header resyncs; other >136 bytes
             * remain invalid lengths and are dropped */
            if ((byte > (SLCAN_MTU - 3)) && (mirror_is_h1_header(byte) != 0))
            {
                p->data_index = 0;
                p->state = PARSE_IDLE;
                goto reprocess;
            }
            p->raw_length = (uint16_t)byte + 2U;
            /* [Phase 22] length 0 would make PARSE_RAW unreachable
             * (data_index is already 2 when raw_length == 2). */
            if ((byte == 0U) || (p->raw_length > (SLCAN_MTU - 1)))
            {
                p->state = PARSE_IDLE;
            }
            else
            {
                p->data[p->data_index++] = byte;
                p->state = PARSE_RAW;
            }
        }
        else if (p->state == PARSE_RAW)
        {
            /* [Phase 23] refresh the H1 timer per payload byte */
            p->raw_pending_ms = p->now_ms;
            if (p->data_index >= SLCAN_MTU)
            {
                p->state = PARSE_IDLE;
            }
            else
            {
                p->data[p->data_index++] = byte;
                if (p->data_index == p->raw_length)
                {
                    int32_t result = slcan_eh_parse_str_stub(p->data);
                    if (result == SLCAN_ERROR)
                    {
                        cdc_transmit_stub(NULL, 0);
                    }
                    p->state = PARSE_IDLE;
                }
            }
        }
        else if (p->state == PARSE_RAW_DISCARD_LENGTH)
        {
            /* [Phase 26] only a known H1 header resyncs; other >136 bytes
             * remain invalid lengths and are dropped */
            if ((byte > (SLCAN_MTU - 3)) && (mirror_is_h1_header(byte) != 0))
            {
                p->raw_discard = 0;
                p->raw_discard_first = 0;
                p->state = PARSE_IDLE;
                goto reprocess;
            }
            p->raw_length = (uint16_t)byte + 2U;
            if ((byte == 0U) || (p->raw_length > (SLCAN_MTU - 1)))
            {
                p->state = PARSE_IDLE;
            }
            else
            {
                p->raw_discard = byte;
                p->raw_discard_first = 1U;
                p->raw_discard_pending_ms = p->now_ms;
                p->state = PARSE_RAW_DISCARD;
            }
        }
        else if (p->state == PARSE_RAW_DISCARD)
        {
            /* [Phase 26] discard the abandoned tail; a known H1 header followed
             * by a valid length is treated as a retransmitted frame */
            uint8_t first = p->raw_discard_first;

            p->raw_discard_first = 0U;
            if ((first == 1U) && (mirror_is_h1_header(byte) != 0))
            {
                p->raw_discard_pending = byte;
                p->raw_discard_first = 2U;
                p->raw_discard_pending_ms = p->now_ms;
            }
            else if ((first == 2U) &&
                     (byte != 0U) && (byte <= (SLCAN_MTU - 3)))
            {
                p->data[0] = p->raw_discard_pending;
                p->data_index = 1U;
                p->raw_discard = 0U;
                p->raw_discard_first = 0U;
                p->state = PARSE_RAW_LENGTH;
                goto reprocess;
            }
            else
            {
                /* [Phase 26] debit the held byte first; if it closed the
                 * abandoned frame, the current byte is new input */
                if (first == 2U)
                {
                    if (p->raw_discard > 0U)
                    {
                        p->raw_discard--;
                    }
                    if (p->raw_discard == 0U)
                    {
                        p->state = PARSE_IDLE;
                        goto reprocess;
                    }
                }
                if (p->raw_discard > 0U)
                {
                    p->raw_discard--;
                }
                if (p->raw_discard == 0U)
                {
                    p->state = PARSE_IDLE;
                }
                p->raw_discard_pending_ms = p->now_ms;
            }
        }
        else if (p->state == PARSE_DISCARD)
        {
            /* [Phase 23] DISCARD also refreshes the line idle timer */
            p->line_pending_ms = p->now_ms;
            if (byte == '\r')
            {
                p->state = PARSE_IDLE;
            }
            /* [Phase 28 复核] known H1 headers cannot be part of an ASCII
             * line tail; resync so a frame's 0x0D length byte is not taken
             * as a line CR */
            else if ((byte > SLCAN_EH_START) && p->enhance &&
                     (mirror_is_h1_header(byte) != 0))
            {
                p->data_index = 0;
                p->raw_pending_ms = p->now_ms;
                p->state = PARSE_RAW_LENGTH;
                p->data[p->data_index++] = byte;
            }
        }
    }
}

/* [Phase 3] 模拟 usbrxTask 空闲分支的超时处理。
 * [Phase 22] 0x55 半进入（50 ms）与 H1 半帧（100 ms）有显式超时。
 * [Phase 23] H1 计时随每个字节刷新；PARSE_SLCAN/PARSE_DISCARD 有 1 s
 * 行空闲超时。 */
static void parser_tick(Parser *p, uint32_t ms)
{
    g_cur = p;
    p->now_ms += ms;

    if (p->bulk_active)
        return;

    if (p->state == PARSE_BULK_ENTER_VER &&
        (p->now_ms - p->enter_pending_ms) >= SLCAN_BULK_ENTER_TIMEOUT_MS)
    {
        p->state = PARSE_IDLE;
        bulk_enter_stub(SLCAN_BIN_PROTO_V1);
    }
    else if (p->state == PARSE_BULK_ENTER_V2 &&
             (p->now_ms - p->enter_pending_ms) >= SLCAN_BULK_TIMEOUT_MS)
    {
        p->state = PARSE_IDLE;
        p->enter_v2_len = 0;
        p->enter_errors++;
    }
    else if (p->state == PARSE_BULK_MAGIC &&
             (p->now_ms - p->magic_pending_ms) >= SLCAN_BULK_ENTER_TIMEOUT_MS)
    {
        p->state = PARSE_IDLE;
    }
    else if ((p->state == PARSE_RAW_LENGTH || p->state == PARSE_RAW) &&
             (p->now_ms - p->raw_pending_ms) >= SLCAN_BULK_TIMEOUT_MS)
    {
        /* [Phase 26] do not return to IDLE: the frame tail must not be
         * reinterpreted as a new command/frame. If the length byte was
         * received, discard the declared remainder; otherwise wait for the
         * length byte and discard its payload. */
        if (p->state == PARSE_RAW)
        {
            p->raw_discard = (uint16_t)(p->raw_length - p->data_index);
            p->raw_discard_first = 1U;
            p->raw_discard_pending_ms = p->now_ms;
            p->state = PARSE_RAW_DISCARD;
        }
        else
        {
            p->raw_discard_first = 0U;
            p->raw_discard_pending_ms = p->now_ms;
            p->state = PARSE_RAW_DISCARD_LENGTH;
        }
    }
    else if ((p->state == PARSE_RAW_DISCARD_LENGTH ||
              p->state == PARSE_RAW_DISCARD) &&
             (p->now_ms - p->raw_discard_pending_ms) >= SLCAN_LINE_IDLE_TIMEOUT_MS)
    {
        p->raw_discard = 0;
        p->raw_discard_first = 0;
        p->state = PARSE_IDLE;
    }
    else if ((p->state == PARSE_SLCAN || p->state == PARSE_DISCARD) &&
             (p->now_ms - p->line_pending_ms) >= SLCAN_LINE_IDLE_TIMEOUT_MS)
    {
        /* [Phase 28] keep discarding to the next CR instead of returning to
         * IDLE, so the abandoned line's tail cannot execute as a command */
        p->data_index = 0;
        p->state = PARSE_DISCARD;
        p->line_pending_ms = p->now_ms;
    }
}

/* --- test helpers ------------------------------------------------------ */

static void parser_init(Parser *p, int enhance)
{
    memset(p, 0, sizeof(*p));
    p->state = PARSE_IDLE;
    p->enhance = enhance;
    p->data = (uint8_t *)malloc(SLCAN_MTU);
    if (p->data == NULL)
    {
        perror("malloc");
        exit(2);
    }
    memset(p->data, 0xCC, SLCAN_MTU);
}

static void parser_free(Parser *p)
{
    free(p->data);
    p->data = NULL;
}

static void parser_sanity(const Parser *p, const char *where)
{
    if (p->data_index > SLCAN_MTU)
    {
        failures++;
        printf("FAIL: %s: data_index=%u > SLCAN_MTU\n", where, p->data_index);
    }
    if (p->state == PARSE_RAW && p->raw_length > (SLCAN_MTU - 1))
    {
        failures++;
        printf("FAIL: %s: raw_length=%u out of range in PARSE_RAW\n", where, p->raw_length);
    }
    if (p->raw_discard > (SLCAN_MTU - 3))
    {
        failures++;
        printf("FAIL: %s: raw_discard=%u out of range\n", where, p->raw_discard);
    }
    if (p->raw_discard_first > 2U)
    {
        failures++;
        printf("FAIL: %s: raw_discard_first=%u\n", where, p->raw_discard_first);
    }
}

/* --- test cases -------------------------------------------------------- */

static void test_short_line(void)
{
    Parser p;
    const char *s = "t1231\r";

    printf("case: short valid ASCII line\n");
    parser_init(&p, 1);
    feed(&p, (const uint8_t *)s, (uint32_t)strlen(s));
    check(p.parse_calls == 1, "short line parsed exactly once");
    check(p.last_parse_len == 5, "short line length == 5");
    check(p.state == PARSE_IDLE, "short line ends in PARSE_IDLE");
    check(p.acks == 1, "short line produces one ACK");
    parser_sanity(&p, "short line");
    parser_free(&p);
}

static void test_short_enhanced_frame(void)
{
    /* 0xF4 = 0x80 + 't'，长度 3（ID 2 + DLC 1 + 0 数据），
     * ID = 0x0123（小端 23 01）。Phase 22 起长度必须覆盖 ID+DLC，
     * 且真实 slcan_eh_parse_str() 还会拒绝超过 0x7FF 的标准 ID；
     * 旧向量 {0xF4,0x02,...} 与 {0xF4,0x03,0xAA,0xBB,...} 都会被
     * 真实解析器拒绝（0xBBAA > 0x7FF），镜像不能再拿它们冒充有效帧。 */
    const uint8_t frame[] = {0xF4, 0x03, 0x23, 0x01, 0x00};
    Parser p;

    printf("case: short enhanced frame\n");
    parser_init(&p, 1);
    feed(&p, frame, sizeof(frame));
    check(p.eh_parse_calls == 1, "enhanced frame parsed exactly once");
    check(p.state == PARSE_IDLE, "enhanced frame ends in PARSE_IDLE");
    parser_sanity(&p, "enhanced frame");
    parser_free(&p);
}

static void test_ascii_boundary(void)
{
    uint8_t line[SLCAN_MTU + 1];
    Parser p;

    printf("case: ASCII line boundary (%d bytes)\n", SLCAN_MTU);
    memset(line, '1', SLCAN_MTU);       /* 139 chars, fills the buffer exactly */
    line[SLCAN_MTU] = '\r';

    parser_init(&p, 1);
    feed(&p, line, sizeof(line));
    check(p.parse_calls == 1, "139-byte line is accepted");
    check(p.last_parse_len == SLCAN_MTU, "139-byte line length == SLCAN_MTU");
    check(p.state == PARSE_IDLE, "139-byte line ends in PARSE_IDLE");
    parser_sanity(&p, "139-byte line");
    parser_free(&p);

    /* 140 chars before '\r' -> first overflow, whole line discarded */
    uint8_t over[141];
    printf("case: ASCII overlong line (140 bytes)\n");
    memset(over, '1', 140);
    over[140] = '\r';
    parser_init(&p, 1);
    feed(&p, over, sizeof(over));
    check(p.parse_calls == 0, "140-byte line is discarded entirely");
    check(p.state == PARSE_IDLE, "140-byte line resyncs on '\\r'");
    parser_sanity(&p, "140-byte line");
    parser_free(&p);
}

static void test_ascii_overlong_stream(void)
{
    uint8_t line[400];
    Parser p;

    printf("case: ASCII overlong line (399 bytes) + recovery\n");
    memset(line, '1', sizeof(line) - 1);
    line[sizeof(line) - 1] = '\r';

    parser_init(&p, 1);
    feed(&p, line, sizeof(line));
    check(p.parse_calls == 0, "399-byte line is discarded entirely");
    check(p.state == PARSE_IDLE, "399-byte line resyncs on '\\r'");
    parser_sanity(&p, "399-byte line");

    feed(&p, (const uint8_t *)"t1231\r", 6);
    check(p.parse_calls == 1, "parser recovers after overlong line");
    check(p.last_parse_len == 5, "recovered line parsed correctly");
    parser_sanity(&p, "recovery line");
    parser_free(&p);
}

static void test_enhanced_invalid_length(void)
{
    const uint8_t invalid[] = {0xFE, 0xFF};

    for (unsigned k = 0; k < sizeof(invalid); k++)
    {
        uint8_t head[2] = {0xF4, invalid[k]};
        uint8_t tail[300];
        Parser p;

        printf("case: enhanced length byte 0x%02X\n", invalid[k]);
        parser_init(&p, 1);
        feed(&p, head, sizeof(head));
        check(p.state == PARSE_IDLE, "invalid length byte rejected");
        check(p.eh_parse_calls == 0, "invalid length byte produces no frame");

        /* 后续字节任意，均不得越界；0x33 会开一条新的 ASCII 行并最终被丢弃 */
        memset(tail, 0x33, sizeof(tail) - 1);
        tail[sizeof(tail) - 1] = '\r';
        feed(&p, tail, sizeof(tail));
        check(p.eh_parse_calls == 0, "no enhanced frame from invalid length");
        check(p.parse_calls == 0, "resynced ASCII tail discarded");
        check(p.state == PARSE_IDLE, "parser resyncs after invalid length stream");
        parser_sanity(&p, "invalid length stream");
        parser_free(&p);
    }
}

/* [Phase 22] A slow host (bytes >10 ms apart) must not lose a partial ASCII
 * line: usbrxTask no longer resets PARSE_SLCAN on queue-idle timeout. */
static void test_slow_line_survives_idle(void)
{
    Parser p;

    printf("case: slow ASCII line across idle time\n");
    parser_init(&p, 0);
    feed(&p, (const uint8_t *)"V", 1);
    parser_tick(&p, 200);
    feed(&p, (const uint8_t *)"\r", 1);
    check(p.parse_calls == 1, "slow line parsed exactly once");
    check(p.last_parse_len == 1, "slow line length preserved");
    check(p.state == PARSE_IDLE, "slow line ends in PARSE_IDLE");
    parser_sanity(&p, "slow line");
    parser_free(&p);
}

/* [Phase 22] 0xF4 0x00 (H1 't' with length 0) must not swallow the next
 * command: raw_length would be 2 and PARSE_RAW could never complete. */
static void test_h1_zero_length_resync(void)
{
    const uint8_t bad[] = {0xF4, 0x00};
    Parser p;

    printf("case: H1 zero length byte\n");
    parser_init(&p, 1);
    feed(&p, bad, sizeof(bad));
    check(p.state == PARSE_IDLE, "zero length rejected");
    feed(&p, (const uint8_t *)"V\r", 2);
    check(p.parse_calls == 1, "next command parsed after zero length");
    parser_sanity(&p, "H1 zero length");
    parser_free(&p);
}

/* [Phase 26] A half H1 frame times out after 100 ms; the declared remaining
 * payload is discarded, not parsed as a new command/frame. */
static void test_h1_partial_times_out(void)
{
    const uint8_t partial[] = {0xF4, 0x05, 0xAA}; /* raw_length 7, 3 received */
    Parser p;

    printf("case: H1 partial frame idle timeout\n");
    parser_init(&p, 1);
    feed(&p, partial, sizeof(partial));
    check(p.state == PARSE_RAW, "partial frame waits for data");
    parser_tick(&p, 150);
    check(p.state == PARSE_RAW_DISCARD, "partial frame switches to discard");
    check(p.raw_discard == 4, "remaining payload count is 4");
    feed(&p, (const uint8_t *)"C\rXX", 4); /* dangerous tail: 'C' + CR */
    check(p.parse_calls == 0, "frame tail is not parsed as a command");
    check(p.state == PARSE_IDLE, "discard ends after the declared payload");
    feed(&p, (const uint8_t *)"V\r", 2);
    check(p.parse_calls == 1, "next command parses after the discard");
    parser_sanity(&p, "H1 partial timeout");
    parser_free(&p);
}

/* [Phase 23/28] A partial ASCII line without CR must not swallow the next
 * command forever, and its tail must not execute: after 1 s of silence the
 * line is discarded up to the next CR. */
static void test_partial_line_idle_timeout(void)
{
    Parser p;

    printf("case: partial ASCII line idle timeout\n");
    parser_init(&p, 0);
    feed(&p, (const uint8_t *)"t123", 4);
    parser_tick(&p, 999);
    check(p.state == PARSE_SLCAN, "line kept before 1 s");
    parser_tick(&p, 2);
    check(p.state == PARSE_DISCARD, "partial line discarded after 1 s");
    feed(&p, (const uint8_t *)"C\r", 2); /* tail must not execute */
    check(p.parse_calls == 0, "abandoned tail is not parsed as a command");
    check(p.state == PARSE_IDLE, "discard ends at CR");
    feed(&p, (const uint8_t *)"V\r", 2);
    check(p.parse_calls == 1, "next command parsed after the CR");
    check(p.last_parse_len == 1, "abandoned bytes are not prepended");
    parser_sanity(&p, "partial line timeout");
    parser_free(&p);
}

/* [Phase 28 复核] After a timed-out ASCII line, a known H1 header must
 * resync even while DISCARD is armed; otherwise the frame's 0x0D length
 * byte (extended 8-byte frame) is consumed as a line CR and the frame is
 * lost, with its tail reparsed as ASCII. */
static void test_discard_h1_resync(void)
{
    /* 0xD4 = 0x80 + 'T'; length 0x0D = 4-byte ID + DLC + 8 data bytes. */
    const uint8_t frame[] = {0xD4, 0x0D, 0xE5, 0x50, 0xFF, 0x18, 0x08,
                             1, 2, 3, 4, 5, 6, 7, 8};
    Parser p;

    printf("case: DISCARD resyncs on a known H1 header\n");
    parser_init(&p, 1);
    feed(&p, (const uint8_t *)"t1", 2);
    parser_tick(&p, 1001);
    check(p.state == PARSE_DISCARD, "line timeout arms DISCARD");
    feed(&p, frame, sizeof(frame));
    check(p.eh_parse_calls == 1, "H1 frame parsed after DISCARD");
    check(p.state == PARSE_IDLE, "H1 frame ends in PARSE_IDLE");
    check(p.parse_calls == 0, "no ASCII command from the frame tail");
    parser_sanity(&p, "DISCARD H1 resync");
    parser_free(&p);
}

/* [Phase 23/28] DISCARD (overlong line) also stays in discard until CR; the
 * timeout must not let the abandoned tail be parsed as a new command. */
static void test_discard_idle_timeout(void)
{
    uint8_t over[200];
    Parser p;

    printf("case: DISCARD idle timeout\n");
    memset(over, '1', sizeof(over));
    parser_init(&p, 0);
    feed(&p, over, sizeof(over));
    check(p.state == PARSE_DISCARD, "overlong stream enters DISCARD");
    parser_tick(&p, 999);
    check(p.state == PARSE_DISCARD, "DISCARD kept before 1 s");
    parser_tick(&p, 2);
    check(p.state == PARSE_DISCARD, "DISCARD keeps discarding after 1 s");
    feed(&p, (const uint8_t *)"C\r", 2); /* tail must not execute */
    check(p.parse_calls == 0, "abandoned tail is not parsed as a command");
    check(p.state == PARSE_IDLE, "discard ends at CR");
    feed(&p, (const uint8_t *)"V\r", 2);
    check(p.parse_calls == 1, "command parsed after the CR");
    parser_sanity(&p, "DISCARD timeout");
    parser_free(&p);
}

/* [Phase 23] H1's 100 ms timer is refreshed per byte, so a slow but
 * continuous frame (total > 100 ms, gap < 100 ms) still completes. */
static void test_h1_slow_frame_survives(void)
{
    const uint8_t frame[] = {0xF4, 0x03, 0x23, 0x01, 0x00};
    Parser p;

    printf("case: slow H1 frame (60 ms per byte) completes\n");
    parser_init(&p, 1);
    for (unsigned i = 0; i < sizeof(frame); i++)
    {
        feed(&p, &frame[i], 1);
        parser_tick(&p, 60);
    }
    check(p.eh_parse_calls == 1, "slow H1 frame parsed exactly once");
    check(p.state == PARSE_IDLE, "slow H1 frame ends in PARSE_IDLE");
    parser_sanity(&p, "slow H1 frame");
    parser_free(&p);
}

/* [Phase 26] A gap longer than 100 ms aborts the half frame; the declared
 * remaining payload is discarded so its bytes cannot execute as a command. */
static void test_h1_gap_timeout(void)
{
    const uint8_t head[] = {0xF4, 0x03, 0xAA}; /* raw_length 5, 3 received */
    Parser p;

    printf("case: H1 gap > 100 ms discards the declared tail\n");
    parser_init(&p, 1);
    feed(&p, head, sizeof(head));
    parser_tick(&p, 101);
    check(p.state == PARSE_RAW_DISCARD, "H1 gap switches to discard");
    check(p.raw_discard == 2, "remaining payload count is 2");
    feed(&p, (const uint8_t *)"C\r", 2); /* would close CAN if parsed */
    check(p.parse_calls == 0, "H1 frame tail not parsed as ASCII");
    check(p.state == PARSE_IDLE, "discard ends after the declared payload");
    feed(&p, (const uint8_t *)"V\r", 2);
    check(p.parse_calls == 1, "ASCII command parses after the discard");
    parser_sanity(&p, "H1 gap timeout");
    parser_free(&p);
}

/* [Phase 26] If the gap happens before the H1 length byte, the next byte is
 * consumed as the length and its declared payload is discarded. */
static void test_h1_length_gap_timeout(void)
{
    const uint8_t head[] = {0xF4}; /* header only */
    const uint8_t length_byte[] = {0x03};
    Parser p;

    printf("case: H1 gap before the length byte\n");
    parser_init(&p, 1);
    feed(&p, head, sizeof(head));
    parser_tick(&p, 101);
    check(p.state == PARSE_RAW_DISCARD_LENGTH, "gap waits for the length byte");
    feed(&p, length_byte, sizeof(length_byte));
    check(p.state == PARSE_RAW_DISCARD, "length byte switches to discard");
    check(p.raw_discard == 3, "payload count comes from the length byte");
    feed(&p, (const uint8_t *)"C\rX", 3);
    check(p.parse_calls == 0, "payload tail not parsed as a command");
    check(p.state == PARSE_IDLE, "discard ends after the declared payload");
    feed(&p, (const uint8_t *)"V\r", 2);
    check(p.parse_calls == 1, "next command parses after the discard");
    parser_sanity(&p, "H1 length gap timeout");
    parser_free(&p);
}

/* [Phase 26] A retransmitted full frame after a header-only gap is reparsed
 * from its header instead of being consumed as a length. */
static void test_h1_length_gap_retransmit(void)
{
    const uint8_t head[] = {0xF4};
    const uint8_t retry[] = {0xF4, 0x03, 0x23, 0x01, 0x00};
    Parser p;

    printf("case: H1 header-only gap then retransmitted frame\n");
    parser_init(&p, 1);
    feed(&p, head, sizeof(head));
    parser_tick(&p, 101);
    check(p.state == PARSE_RAW_DISCARD_LENGTH, "gap waits for the length byte");
    feed(&p, retry, sizeof(retry));
    check(p.eh_parse_calls == 1, "retransmitted frame parsed");
    check(p.parse_calls == 0, "retransmitted frame not parsed as ASCII");
    check(p.state == PARSE_IDLE, "retransmitted frame ends in PARSE_IDLE");
    parser_sanity(&p, "H1 length gap retransmit");
    parser_free(&p);
}

/* [Phase 26] A frame retransmitted after a partial-frame gap is recognized
 * by its known header + valid length and reparsed. */
static void test_h1_discard_retransmit(void)
{
    const uint8_t partial[] = {0xF4, 0x03, 0xAA}; /* remaining payload 2 */
    const uint8_t retry[] = {0xF4, 0x03, 0x23, 0x01, 0x00};
    Parser p;

    printf("case: H1 partial frame then retransmitted frame\n");
    parser_init(&p, 1);
    feed(&p, partial, sizeof(partial));
    parser_tick(&p, 150);
    check(p.state == PARSE_RAW_DISCARD, "partial frame in discard");
    check(p.raw_discard == 2, "remaining payload count is 2");
    feed(&p, retry, sizeof(retry));
    check(p.eh_parse_calls == 1, "retransmitted frame parsed");
    check(p.parse_calls == 0, "retransmitted frame not parsed as ASCII");
    check(p.state == PARSE_IDLE, "retransmitted frame ends in PARSE_IDLE");
    parser_sanity(&p, "H1 discard retransmit");
    parser_free(&p);
}

/* [Phase 26] When the held lookahead byte is the last abandoned payload byte,
 * the next byte is provably new input and must be reprocessed, not eaten. */
static void test_h1_discard_one_byte_retransmit(void)
{
    const uint8_t partial[] = {0xE4, 0x01}; /* raw_length 3, 1 byte outstanding */
    const uint8_t tail_then_retry[] = {0xC2, 0xF4, 0x03, 0x23, 0x01, 0x00};
    Parser p;

    printf("case: H1 one-byte tail then retransmitted frame\n");
    parser_init(&p, 1);
    feed(&p, partial, sizeof(partial));
    parser_tick(&p, 101);
    check(p.state == PARSE_RAW_DISCARD, "one outstanding byte in discard");
    check(p.raw_discard == 1, "remaining payload count is 1");
    feed(&p, tail_then_retry, sizeof(tail_then_retry));
    check(p.eh_parse_calls == 1, "retransmitted frame parsed after the tail");
    check(p.parse_calls == 0, "retransmitted frame not parsed as ASCII");
    check(p.state == PARSE_IDLE, "retransmitted frame ends in PARSE_IDLE");
    parser_sanity(&p, "H1 one-byte tail retransmit");
    parser_free(&p);
}

/* [Phase 26] The lookahead is re-armed at each USB message, so a retry that
 * follows in-flight tail bytes can still resync. */
static void test_h1_discard_after_tail_retransmit(void)
{
    const uint8_t partial[] = {0xE4, 0x03, 0xAA}; /* remaining payload 2 */
    const uint8_t tail[] = {0x22};
    const uint8_t retry[] = {0xF4, 0x03, 0x23, 0x01, 0x00};
    Parser p;

    printf("case: H1 in-flight tail byte then retransmitted frame\n");
    parser_init(&p, 1);
    feed(&p, partial, sizeof(partial));
    parser_tick(&p, 150);
    check(p.state == PARSE_RAW_DISCARD, "partial frame in discard");
    feed(&p, tail, sizeof(tail)); /* one in-flight tail byte, new message */
    check(p.state == PARSE_RAW_DISCARD, "tail byte discarded");
    check(p.raw_discard == 1, "one payload byte left");
    feed(&p, retry, sizeof(retry)); /* retry starts a new USB message */
    check(p.eh_parse_calls == 1, "retransmitted frame parsed after the tail");
    check(p.parse_calls == 0, "retransmitted frame not parsed as ASCII");
    check(p.state == PARSE_IDLE, "retransmitted frame ends in PARSE_IDLE");
    parser_sanity(&p, "H1 tail then retransmit");
    parser_free(&p);
}

/* [Phase 26] A retransmitted header arriving in the live PARSE_RAW_LENGTH
 * state is reparsed instead of being consumed as an invalid length. */
static void test_h1_length_retransmit_before_timeout(void)
{
    const uint8_t head[] = {0xF4};
    const uint8_t retry[] = {0xF4, 0x03, 0x23, 0x01, 0x00};
    Parser p;

    printf("case: H1 retransmit before the timeout\n");
    parser_init(&p, 1);
    feed(&p, head, sizeof(head));
    check(p.state == PARSE_RAW_LENGTH, "header waits for a length");
    feed(&p, retry, sizeof(retry));
    check(p.eh_parse_calls == 1, "retransmitted frame parsed");
    check(p.parse_calls == 0, "retransmitted frame not parsed as ASCII");
    check(p.state == PARSE_IDLE, "retransmitted frame ends in PARSE_IDLE");
    parser_sanity(&p, "H1 length retransmit");
    parser_free(&p);
}

/* [Phase 26] The discard states must not swallow input forever when the host
 * stops sending the abandoned tail. */
static void test_h1_discard_idle_timeout(void)
{
    const uint8_t partial[] = {0xF4, 0x05, 0xAA}; /* remaining payload 4 */
    Parser p;

    printf("case: H1 discard idle timeout\n");
    parser_init(&p, 1);
    feed(&p, partial, sizeof(partial));
    parser_tick(&p, 150);
    check(p.state == PARSE_RAW_DISCARD, "partial frame in discard");
    parser_tick(&p, SLCAN_LINE_IDLE_TIMEOUT_MS - 1U);
    check(p.state == PARSE_RAW_DISCARD, "discard holds before 1 s");
    parser_tick(&p, 1U);
    check(p.state == PARSE_IDLE, "discard times out at 1 s");
    feed(&p, (const uint8_t *)"V\r", 2);
    check(p.parse_calls == 1, "command parses after the discard timeout");
    parser_sanity(&p, "H1 discard idle timeout");
    parser_free(&p);
}

/* [Phase 26] Every discarded byte refreshes the 1 s timer; a slow tail must
 * not be cut short (and a missing refresh must fail this test). */
static void test_h1_discard_refresh(void)
{
    const uint8_t partial[] = {0xF4, 0x05, 0xAA}; /* remaining payload 4 */
    const uint8_t tail[] = {0x22};
    Parser p;

    printf("case: H1 discard timer refreshes per byte\n");
    parser_init(&p, 1);
    feed(&p, partial, sizeof(partial));
    parser_tick(&p, 150);
    check(p.state == PARSE_RAW_DISCARD, "partial frame in discard");
    parser_tick(&p, 500);
    check(p.state == PARSE_RAW_DISCARD, "discard holds at 500 ms");
    feed(&p, tail, sizeof(tail));
    check(p.state == PARSE_RAW_DISCARD, "tail byte discarded");
    parser_tick(&p, SLCAN_LINE_IDLE_TIMEOUT_MS - 1U);
    check(p.state == PARSE_RAW_DISCARD, "timer refreshed by the tail byte");
    parser_tick(&p, 1U);
    check(p.state == PARSE_IDLE, "timeout after 1 s of silence");
    feed(&p, (const uint8_t *)"V\r", 2);
    check(p.parse_calls == 1, "command parses after the timeout");
    parser_free(&p);
}

static void test_h1_length_idle_timeout(void)
{
    const uint8_t head[] = {0xF4};
    Parser p;

    printf("case: H1 length-wait idle timeout\n");
    parser_init(&p, 1);
    feed(&p, head, sizeof(head));
    parser_tick(&p, 101);
    check(p.state == PARSE_RAW_DISCARD_LENGTH, "gap waits for the length byte");
    parser_tick(&p, SLCAN_LINE_IDLE_TIMEOUT_MS - 1U);
    check(p.state == PARSE_RAW_DISCARD_LENGTH, "length wait holds before 1 s");
    parser_tick(&p, 1U);
    check(p.state == PARSE_IDLE, "length wait times out at 1 s");
    feed(&p, (const uint8_t *)"V\r", 2);
    check(p.parse_calls == 1, "command parses after the timeout");
    parser_sanity(&p, "H1 length idle timeout");
    parser_free(&p);
}

static void test_h1_length_zero_after_gap(void)
{
    const uint8_t head[] = {0xF4};
    const uint8_t zero[] = {0x00};
    Parser p;

    printf("case: H1 zero length after a gap\n");
    parser_init(&p, 1);
    feed(&p, head, sizeof(head));
    parser_tick(&p, 101);
    check(p.state == PARSE_RAW_DISCARD_LENGTH, "gap waits for the length byte");
    feed(&p, zero, sizeof(zero));
    check(p.state == PARSE_IDLE, "zero length resyncs");
    feed(&p, (const uint8_t *)"V\r", 2);
    check(p.parse_calls == 1, "command parses after the zero length");
    parser_sanity(&p, "H1 length zero after gap");
    parser_free(&p);
}

static void test_bulk_enter_detection(void)
{
    const uint8_t explicit_v1[] = {0x55U, 0x00U, 0x01U};
    const uint8_t legacy_v1[] = {0x55U, 0x00U};
    const uint8_t not_enter[] = {0x55U, 0x03U, '\r'};
    const uint8_t ascii_u[] = {0x55U, 0x00U, '\r'};
    uint8_t v2[8];
    int32_t v2_len;
    Parser p;

    printf("case: binary bulk enter negotiation (v1/v2)\n");

    /* 显式 v1：55 00 01，无 20/50 ms 等待 */
    parser_init(&p, 1);
    feed(&p, explicit_v1, sizeof(explicit_v1));
    check(p.bulk_enter_v1_calls == 1, "55 00 01 enters v1");
    check(p.bulk_enter_calls == 1, "explicit v1 enter count");
    check(p.bulk_proto == SLCAN_BIN_PROTO_V1, "explicit v1 proto");
    check(p.bulk_active == 1, "bulk_active set");
    check(p.parse_calls == 0, "no ASCII parse on enter");
    feed(&p, (const uint8_t *)"t1\r", 3);
    check(p.bulk_feed_calls == 3, "bulk mode consumes all bytes");
    check(p.parse_calls == 0, "bulk mode does not parse ASCII");
    parser_free(&p);

    /* legacy v1：只有 55 00，超时后进入 */
    parser_init(&p, 1);
    feed(&p, legacy_v1, sizeof(legacy_v1));
    check(p.bulk_active == 0, "55 00 waits for version or timeout");
    check(p.state == PARSE_BULK_ENTER_VER, "state is ENTER_VER");
    parser_tick(&p, SLCAN_BULK_ENTER_TIMEOUT_MS - 1U);
    check(p.bulk_active == 0, "timeout not reached yet");
    parser_tick(&p, 1U);
    check(p.bulk_enter_v1_calls == 1, "legacy v1 enters after timeout");
    check(p.bulk_proto == SLCAN_BIN_PROTO_V1, "legacy v1 proto");
    parser_free(&p);

    /* v2：55 00 02 00 crc */
    v2_len = slcan_bin_encode_enter(v2, sizeof(v2), SLCAN_BIN_PROTO_V2, 0U);
    check(v2_len == 6, "v2 enter vector length");
    parser_init(&p, 1);
    feed(&p, v2, (uint32_t)v2_len);
    check(p.bulk_enter_v2_calls == 1, "v2 enter accepted");
    check(p.bulk_proto == SLCAN_BIN_PROTO_V2, "v2 proto");
    check(p.bulk_active == 1, "v2 bulk_active set");
    check(p.enter_errors == 0, "valid v2 enter has no error");
    parser_free(&p);

    /* v2 坏 CRC：不进入，计数 +1 */
    v2[v2_len - 1] ^= 0x01U;
    parser_init(&p, 1);
    feed(&p, v2, (uint32_t)v2_len);
    check(p.bulk_enter_calls == 0, "bad v2 CRC does not enter");
    check(p.crc_notes == 1, "bad v2 CRC counted");
    check(p.enter_errors == 1, "bad v2 CRC error counted");
    check(p.state == PARSE_IDLE, "bad v2 CRC returns to IDLE");
    parser_free(&p);

    /* v2 半帧超时 */
    parser_init(&p, 1);
    feed(&p, v2, 3U); /* 55 00 02 */
    check(p.state == PARSE_BULK_ENTER_V2, "v2 enter collecting payload");
    parser_tick(&p, SLCAN_BULK_TIMEOUT_MS);
    check(p.state == PARSE_IDLE, "v2 half enter times out");
    check(p.enter_errors == 1, "v2 half enter error counted");
    parser_free(&p);

    parser_init(&p, 1);
    feed(&p, not_enter, sizeof(not_enter));
    check(p.bulk_enter_calls == 0, "0x55 0x03 is not enter");
    check(p.parse_calls == 1, "0x55 0x03 falls back to ASCII line");
    check(p.last_parse_len == 2, "fallback line length == 2");
    parser_free(&p);

    parser_init(&p, 0);
    feed(&p, ascii_u, sizeof(ascii_u));
    check(p.bulk_enter_calls == 0, "H0 does not enable bulk enter");
    check(p.parse_calls == 1, "H0 parses 0x55 0x00 as ASCII");
    check(p.last_parse_len == 2, "H0 ASCII line length == 2");
    parser_free(&p);
}

static uint32_t rng_state = 0x12345678U;

static uint32_t rng_next(void)
{
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static void test_fuzz(void)
{
    uint8_t chunk[400];
    const int iterations = 100000;

    printf("case: fuzz %d iterations\n", iterations);
    rng_state = 0x12345678U;

    for (int iter = 0; iter < iterations; iter++)
    {
        Parser p;
        unsigned chunks = rng_next() % 3U;   /* 1..3 USB packets */

        parser_init(&p, (int)(rng_next() & 1U));
        for (unsigned c = 0; c <= chunks; c++)
        {
            uint32_t len = rng_next() % (uint32_t)sizeof(chunk);
            for (uint32_t i = 0; i < len; i++)
            {
                chunk[i] = (uint8_t)rng_next();
            }
            feed(&p, chunk, len);
            parser_tick(&p, rng_next() % 201U);
            parser_sanity(&p, "fuzz");
            if (failures != 0)
            {
                printf("FAIL: fuzz stopped at iteration %d\n", iter);
                parser_free(&p);
                return;
            }
        }
        parser_free(&p);
    }
    check(1, "fuzz completed");
}

int main(void)
{
    printf("SLCAN USB RX parser regression test (SLCAN_MTU=%d)\n", SLCAN_MTU);

    test_short_line();
    test_short_enhanced_frame();
    test_ascii_boundary();
    test_ascii_overlong_stream();
    test_enhanced_invalid_length();
    test_slow_line_survives_idle();
    test_h1_zero_length_resync();
    test_h1_partial_times_out();
    test_partial_line_idle_timeout();
    test_discard_idle_timeout();
    test_discard_h1_resync();
    test_h1_slow_frame_survives();
    test_h1_gap_timeout();
    test_h1_length_gap_timeout();
    test_h1_length_gap_retransmit();
    test_h1_discard_retransmit();
    test_h1_discard_one_byte_retransmit();
    test_h1_discard_after_tail_retransmit();
    test_h1_length_retransmit_before_timeout();
    test_h1_discard_idle_timeout();
    test_h1_discard_refresh();
    test_h1_length_idle_timeout();
    test_h1_length_zero_after_gap();
    test_bulk_enter_detection();
    test_fuzz();

    if (failures == 0)
    {
        printf("PASS\n");
        return 0;
    }

    printf("FAIL: %d check(s) failed\n", failures);
    return 1;
}
