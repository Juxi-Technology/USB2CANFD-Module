/*
 * slcan_ascii_parser.c: 可移植 ASCII SLCAN 行解析器（C99）
 *
 * 编译自测：
 *   cc -std=c99 -Wall -Wextra -Werror -DSLCAN_EXAMPLE_MAIN \
 *      examples/c/slcan_ascii_parser.c -o /tmp/slcan_ascii_parser
 *   /tmp/slcan_ascii_parser
 *
 * 嵌入方法见 examples/c/README.md。
 */

#include "slcan_ascii_parser.h"

#include <string.h>

static const uint8_t slcan_dlc_bytes[16] = {
    0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 12u, 16u, 20u, 24u, 32u, 48u, 64u};

static int slcan_hex_value(uint8_t c)
{
    if ((c >= (uint8_t)'0') && (c <= (uint8_t)'9'))
        return (int)(c - (uint8_t)'0');
    if ((c >= (uint8_t)'A') && (c <= (uint8_t)'F'))
        return (int)(c - (uint8_t)'A') + 10;
    if ((c >= (uint8_t)'a') && (c <= (uint8_t)'f'))
        return (int)(c - (uint8_t)'a') + 10;
    return -1;
}

static int slcan_dlc_to_bytes(uint8_t dlc)
{
    if (dlc > 15u)
        return -1;
    return (int)slcan_dlc_bytes[dlc];
}

void slcan_ascii_parser_init(slcan_ascii_parser_t *parser,
                             const slcan_ascii_callbacks_t *cb)
{
    if (parser == NULL)
        return;

    memset(parser, 0, sizeof(*parser));
    if (cb != NULL)
        parser->cb = *cb;
}

void slcan_ascii_parser_reset(slcan_ascii_parser_t *parser)
{
    slcan_ascii_callbacks_t cb;

    if (parser == NULL)
        return;

    cb = parser->cb;
    memset(parser, 0, sizeof(*parser));
    parser->cb = cb;
}

static void slcan_parse_line(slcan_ascii_parser_t *parser)
{
    slcan_ascii_frame_t frame;
    size_t pos;
    size_t id_digits;
    size_t i;
    uint32_t id;
    int value;
    int bytes;
    uint8_t header;

    memset(&frame, 0, sizeof(frame));
    if (parser->line_len < 2u)
    {
        parser->errors++;
        return;
    }

    header = parser->line[0];
    switch (header)
    {
    case (uint8_t)'t':
        break;
    case (uint8_t)'T':
        frame.ext = 1u;
        break;
    case (uint8_t)'r':
        frame.rtr = 1u;
        break;
    case (uint8_t)'R':
        frame.ext = 1u;
        frame.rtr = 1u;
        break;
    case (uint8_t)'d':
        frame.fd = 1u;
        break;
    case (uint8_t)'D':
        frame.ext = 1u;
        frame.fd = 1u;
        break;
    case (uint8_t)'b':
        frame.fd = 1u;
        frame.brs = 1u;
        break;
    case (uint8_t)'B':
        frame.ext = 1u;
        frame.fd = 1u;
        frame.brs = 1u;
        break;
    default:
        /* 非帧行（例如 "WeAct Studio V1.0.0.0\r"）不当作协议错误。 */
        parser->texts++;
        return;
    }

    id_digits = frame.ext ? 8u : 3u;
    if (parser->line_len < 1u + id_digits + 1u)
    {
        parser->errors++;
        return;
    }

    pos = 1u;
    id = 0u;
    for (i = 0u; i < id_digits; i++)
    {
        value = slcan_hex_value(parser->line[pos++]);
        if (value < 0)
        {
            parser->errors++;
            return;
        }
        id = (id << 4) | (uint32_t)value;
    }

    if ((!frame.ext && (id > 0x7FFu)) ||
        (frame.ext && (id > 0x1FFFFFFFu)))
    {
        parser->errors++;
        return;
    }
    frame.id = id;

    value = slcan_hex_value(parser->line[pos++]);
    if (value < 0)
    {
        parser->errors++;
        return;
    }
    frame.dlc = (uint8_t)value;

    /* 经典 CAN 只有 DLC 0..8；FD 允许 0..F。 */
    if ((!frame.fd) && (frame.dlc > 8u))
    {
        parser->errors++;
        return;
    }

    if (frame.rtr)
    {
        /* 远程帧只保留 DLC，不携带数据字节。 */
        if (parser->line_len != pos)
        {
            parser->errors++;
            return;
        }
        frame.len = 0u;
    }
    else
    {
        bytes = slcan_dlc_to_bytes(frame.dlc);
        if (bytes < 0)
        {
            parser->errors++;
            return;
        }
        if (parser->line_len != pos + ((size_t)bytes * 2u))
        {
            parser->errors++;
            return;
        }
        frame.len = (uint8_t)bytes;
        for (i = 0u; i < (size_t)bytes; i++)
        {
            int hi = slcan_hex_value(parser->line[pos++]);
            int lo = slcan_hex_value(parser->line[pos++]);
            if ((hi < 0) || (lo < 0))
            {
                parser->errors++;
                return;
            }
            frame.data[i] = (uint8_t)((hi << 4) | lo);
        }
    }

    parser->frames++;
    if (parser->cb.on_frame != NULL)
        parser->cb.on_frame(&frame, parser->cb.user);
}

void slcan_ascii_parser_feed(slcan_ascii_parser_t *parser,
                             const uint8_t *data, size_t len)
{
    size_t i;

    if ((parser == NULL) || ((data == NULL) && (len != 0u)))
        return;

    for (i = 0u; i < len; i++)
    {
        uint8_t byte = data[i];

        if (byte == (uint8_t)'\n')
            continue; /* 协议只要求 CR；兼容残留 LF */

        if (byte == (uint8_t)'\a')
        {
            parser->errors++;
            parser->discarding = 0u;
            parser->line_len = 0u;
            continue;
        }

        if (byte == (uint8_t)'\r')
        {
            if (parser->discarding)
            {
                parser->discarding = 0u;
                parser->line_len = 0u;
            }
            else if (parser->line_len == 0u)
            {
                parser->acks++;
            }
            else
            {
                slcan_parse_line(parser);
                parser->line_len = 0u;
            }
            continue;
        }

        if (parser->discarding)
            continue;

        if (parser->line_len >= sizeof(parser->line))
        {
            parser->discarding = 1u;
            parser->line_len = 0u;
            parser->overflows++;
            continue;
        }

        parser->line[parser->line_len++] = byte;
    }
}

#ifdef SLCAN_EXAMPLE_MAIN

#include <inttypes.h>
#include <stdio.h>

static int failures;
static slcan_ascii_frame_t captured[8];
static size_t captured_count;

#define CHECK(condition, message)                                            \
    do                                                                       \
    {                                                                        \
        if (!(condition))                                                    \
        {                                                                    \
            fprintf(stderr, "FAIL: %s (%s:%d)\n", (message), __FILE__,       \
                    __LINE__);                                               \
            failures++;                                                      \
        }                                                                    \
    } while (0)

static void capture_frame(const slcan_ascii_frame_t *frame, void *user)
{
    (void)user;
    if (captured_count < (sizeof(captured) / sizeof(captured[0])))
        captured[captured_count++] = *frame;
}

int main(void)
{
    static const char stream[] =
        "t1231AA\r"
        "T001ABCDE81122334455667788\r"
        "d1239AABBCCDDEEFF001122334455\r"
        "b12381122334455667788\r"
        "r1234\r"
        "R001ABCDE8\r"
        "WeAct Studio V1.0.0.0\r"
        "t1239AABB\r"
        "t12\r"
        "\r"
        "\a";
    slcan_ascii_parser_t parser;
    slcan_ascii_callbacks_t cb;
    size_t i;

    cb.on_frame = capture_frame;
    cb.user = NULL;
    slcan_ascii_parser_init(&parser, &cb);

    /* 逐字节喂入，验证跨任意分片。 */
    for (i = 0u; i < (sizeof(stream) - 1u); i++)
        slcan_ascii_parser_feed(&parser, (const uint8_t *)&stream[i], 1u);

    CHECK(captured_count == 6u, "frame count");
    CHECK(parser.frames == 6u, "parser.frames");
    CHECK(parser.acks == 1u, "parser.acks");
    CHECK(parser.errors == 3u, "parser.errors (bad DLC + truncated + BEL)");
    CHECK(parser.texts == 1u, "parser.texts");
    CHECK(parser.overflows == 0u, "parser.overflows");

    CHECK(captured[0].id == 0x123u, "classic id");
    CHECK(captured[0].ext == 0u && captured[0].fd == 0u && captured[0].rtr == 0u,
          "classic flags");
    CHECK(captured[0].dlc == 1u && captured[0].len == 1u, "classic dlc/len");
    CHECK(captured[0].data[0] == 0xAAu, "classic data");

    CHECK(captured[1].id == 0x1ABCDEu && captured[1].ext == 1u, "ext id");
    CHECK(captured[1].dlc == 8u && captured[1].len == 8u, "ext dlc/len");
    CHECK(captured[1].data[0] == 0x11u && captured[1].data[7] == 0x88u, "ext data");

    CHECK(captured[2].fd == 1u && captured[2].brs == 0u, "fd no brs");
    CHECK(captured[2].dlc == 9u && captured[2].len == 12u, "fd dlc9 -> 12B");
    CHECK(captured[2].data[0] == 0xAAu && captured[2].data[11] == 0x55u, "fd data");

    CHECK(captured[3].fd == 1u && captured[3].brs == 1u, "fd brs");
    CHECK(captured[3].dlc == 8u && captured[3].len == 8u, "fd brs len");

    CHECK(captured[4].rtr == 1u && captured[4].ext == 0u, "std rtr");
    CHECK(captured[4].dlc == 4u && captured[4].len == 0u, "std rtr dlc/len");

    CHECK(captured[5].rtr == 1u && captured[5].ext == 1u, "ext rtr");
    CHECK(captured[5].dlc == 8u && captured[5].len == 0u, "ext rtr dlc/len");

    /* 超长行：丢弃到 CR，不解析、不误计为帧。 */
    for (i = 0u; i < 200u; i++)
        slcan_ascii_parser_feed(&parser, (const uint8_t *)"x", 1u);
    slcan_ascii_parser_feed(&parser, (const uint8_t *)"\r", 1u);
    CHECK(parser.overflows == 1u, "overflow count");
    CHECK(parser.frames == 6u, "overflow does not add frame");

    if (failures != 0)
    {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }

    printf("PASS\n");
    return 0;
}

#endif /* SLCAN_EXAMPLE_MAIN */
