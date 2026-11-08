/*
 * Host regression test for the real App/slcan.c ASCII command parser.
 *
 * Build (from the repository root):
 *   clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
 *     -I tests/host/stubs -I firmware/Source/App \
 *     -o /tmp/slcan_ascii_test \
 *     tests/host/slcan_ascii_test.c \
 *     firmware/Source/App/slcan.c tests/host/stubs/slcan_stub.c
 *   /tmp/slcan_ascii_test
 *
 * The byte-stream mirror below follows the ASCII subset of usbrxTask()
 * (USB_Device/App/usbd_cdc_if.c) including the Phase 8 "ignore CR/LF while
 * idle" rule. Keep it in sync when that state machine changes.
 *
 * Coverage:
 *   - Enter alone / CRLF between commands must not repeat TX nor break the
 *     next command (the old "Pressing enter repeats the previous TX" FIXME).
 *   - Fragmented command lines.
 *   - Invalid hex, truncated/extra data (the old "walking off the end" TODO).
 *   - Extended FD 64-byte line at the SLCAN_MTU boundary.
 *   - DLC table values/bounds and exact ASCII frame encoding.
 *   - Y0/Y6 and invalid S codes are rejected without changing configuration.
 *   - S/Y configuration commands are rejected while ON_BUS (F-10) and applied
 *     while OFF_BUS (short, 5-char and 7-char forms).
 *   - E error-register response is CR-terminated (F-16).
 *   - V response matches the selected identity (compat WeAct / product Juxi).
 */
#include <stdio.h>
#include <string.h>

#include "slcan.h"
#include "can.h"
#include "juxi_brand.h"
#include "usbd_cdc_if.h"

/* Recording stubs (tests/host/stubs/slcan_stub.c). */
extern can_tx_msg_t stub_tx_frames[];
extern int stub_tx_count;
extern uint8_t stub_usb_bytes[];
extern size_t stub_usb_len;
extern int stub_cdc_last_reason;
extern int stub_alloc_fail;
extern enum can_bus_state stub_bus_state;
extern int stub_set_bitrate_calls;
extern enum can_bitrate stub_last_bitrate;
extern int stub_set_bitrate2_calls;
extern uint8_t stub_last_bitrate2_seg1;
extern uint8_t stub_last_bitrate2_seg2;
extern int stub_set_bitrate3_calls;
extern uint8_t stub_last_bitrate3_div;
extern uint8_t stub_last_bitrate3_seg1;
extern uint8_t stub_last_bitrate3_seg2;
extern int stub_set_data_bitrate_calls;
extern enum can_data_bitrate stub_last_data_bitrate;
extern int stub_set_data_bitrate2_calls;
extern uint8_t stub_last_data_bitrate2_seg1;
extern uint8_t stub_last_data_bitrate2_seg2;
extern int stub_set_data_bitrate3_calls;
extern uint8_t stub_last_data_bitrate3_div;
extern uint8_t stub_last_data_bitrate3_seg1;
extern uint8_t stub_last_data_bitrate3_seg2;
void stub_reset(void);

#define NO_PARSE (-99)

static int failures;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            failures++;                                                 \
            return;                                                     \
        }                                                               \
    } while (0)

/* ------------------------------------------------------------------ */
/* ASCII byte-stream mirror of usbrxTask() (ASCII subset).            */

typedef enum
{
    MIRROR_IDLE,
    MIRROR_LINE,
    MIRROR_DISCARD
} mirror_state_t;

static mirror_state_t mirror_state;
static uint8_t mirror_line[SLCAN_MTU];
static uint16_t mirror_len;

static void mirror_reset(void)
{
    mirror_state = MIRROR_IDLE;
    mirror_len = 0;
    memset(mirror_line, 0, sizeof(mirror_line));
}

static int32_t mirror_feed(uint8_t byte)
{
    if (mirror_state == MIRROR_IDLE)
    {
        mirror_len = 0;
        /* Phase 8: empty lines / CRLF are ignored. */
        if ((byte == '\r') || (byte == '\n'))
            return NO_PARSE;

        /* [Phase 28] H0 drops a leading byte > 0x80 (firmware stays IDLE and
         * the next byte restarts the line); mirror that here. */
        if ((byte > SLCAN_EH_START) && (slcan_is_enhance_mode() == 0U))
            return NO_PARSE;

        mirror_state = MIRROR_LINE;
        mirror_line[mirror_len++] = byte;
        return NO_PARSE;
    }

    if (mirror_state == MIRROR_LINE)
    {
        if (byte == '\r')
        {
            mirror_state = MIRROR_IDLE;
            return slcan_parse_str(mirror_line, (uint8_t)mirror_len);
        }

        if (mirror_len >= SLCAN_MTU)
        {
            mirror_state = MIRROR_DISCARD;
            return NO_PARSE;
        }

        mirror_line[mirror_len++] = byte;
        return NO_PARSE;
    }

    /* MIRROR_DISCARD: drop until CR. */
    if (byte == '\r')
        mirror_state = MIRROR_IDLE;
    return NO_PARSE;
}

/* Feed a NUL-terminated string; return the last parser result. */
static int32_t feed_str(const char *s)
{
    int32_t last = NO_PARSE;

    while (*s != '\0')
    {
        int32_t result = mirror_feed((uint8_t)*s++);
        if (result != NO_PARSE)
            last = result;
    }
    return last;
}

static size_t build_hex_line(char *dst, char cmd, const char *id_hex,
                             char dlc_char, const uint8_t *data,
                             size_t data_len)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t p = 0;
    size_t i;

    dst[p++] = cmd;
    while (*id_hex != '\0')
        dst[p++] = *id_hex++;
    dst[p++] = dlc_char;
    for (i = 0; i < data_len; i++)
    {
        dst[p++] = hex[(data[i] >> 4) & 0x0FU];
        dst[p++] = hex[data[i] & 0x0FU];
    }
    dst[p] = '\0';
    return p;
}

/* ------------------------------------------------------------------ */
/* Tests                                                              */

static void test_enter_does_not_repeat_tx(void)
{
    stub_reset();
    mirror_reset();

    CHECK(feed_str("t1232AABB\r") == SLCAN_OK_NOT_RESPONSE);
    CHECK(stub_tx_count == 1);
    CHECK(stub_tx_frames[0].header.Identifier == 0x123U);
    CHECK(stub_tx_frames[0].data[0] == 0xAAU);
    CHECK(stub_tx_frames[0].data[1] == 0xBBU);

    /* Pressing Enter between commands: no repeat, no BEL. */
    CHECK(feed_str("\r") == NO_PARSE);
    CHECK(feed_str("\r") == NO_PARSE);
    CHECK(feed_str("\n") == NO_PARSE);
    CHECK(stub_tx_count == 1);
    CHECK(stub_usb_len == 0);

    /* The next command is still accepted (old code put CR at data[0]). */
    CHECK(feed_str("t4561CC\r") == SLCAN_OK_NOT_RESPONSE);
    CHECK(stub_tx_count == 2);
    CHECK(stub_tx_frames[1].header.Identifier == 0x456U);
    CHECK(stub_tx_frames[1].data[0] == 0xCCU);
}

static void test_crlf_between_commands(void)
{
    stub_reset();
    mirror_reset();

    CHECK(feed_str("t1232AABB\r\n") == SLCAN_OK_NOT_RESPONSE);
    CHECK(feed_str("t1232CCDD\r\n") == SLCAN_OK_NOT_RESPONSE);
    CHECK(stub_tx_count == 2);
    CHECK(stub_tx_frames[1].data[0] == 0xCCU);
    CHECK(stub_tx_frames[1].data[1] == 0xDDU);
}

/*
 * The V response must come from App/juxi_brand.h and match the identity this
 * test binary was compiled for. CI builds this test twice with
 * -DUSB_IDENTITY_PRODUCT=0 and =1.
 */
static void test_v_version_response(void)
{
    static const char expected[] = JUXI_VERSION_STRING;
    const size_t expected_len = sizeof(expected) - 1U;

    stub_reset();
    mirror_reset();

    CHECK(feed_str("V\r") == SLCAN_OK_NOT_RESPONSE);
    CHECK(stub_usb_len == expected_len);
    CHECK(memcmp(stub_usb_bytes, expected, expected_len) == 0);
    /* [Phase 20] V is a command response, not USB_TX_REASON_OTHER. */
    CHECK(stub_cdc_last_reason == USB_TX_REASON_CMD_RESP);

#if USB_IDENTITY_PRODUCT
    /* "Juxi USB2CANFD V1.0.0\r" - CR only, no LF. */
    CHECK(expected_len == 22U);
    CHECK(memcmp(expected, "Juxi USB2CANFD V1.0.0\r", 22U) == 0);
    CHECK(strstr((const char *)stub_usb_bytes, "WeAct") == NULL);
#else
    /* Upstream-compatible "WeAct Studio V1.0.0.0\r" - CR only, no LF. */
    CHECK(expected_len == 22U);
    CHECK(memcmp(expected, "WeAct Studio V1.0.0.0\r", 22U) == 0);
    CHECK(strstr((const char *)stub_usb_bytes, "Juxi") == NULL);
#endif
}

static void test_fragmented_line(void)
{
    const char *line = "t1232AABB\r";
    size_t i;

    stub_reset();
    mirror_reset();

    for (i = 0; line[i] != '\0'; i++)
    {
        int32_t result = mirror_feed((uint8_t)line[i]);
        if (line[i] == '\r')
            CHECK(result == SLCAN_OK_NOT_RESPONSE);
    }
    CHECK(stub_tx_count == 1);
}

static void test_length_and_hex_errors(void)
{
    stub_reset();
    mirror_reset();

    /* Invalid hex digit. */
    CHECK(feed_str("t12G2AABB\r") == SLCAN_ERROR);
    /* Truncated data (len != 1 + ID + DLC + 2*N). */
    CHECK(feed_str("t1232AAB\r") == SLCAN_ERROR);
    /* Extra data byte. */
    CHECK(feed_str("t1232AABBC\r") == SLCAN_ERROR);
    CHECK(stub_tx_count == 0);
}

static void test_extended_fd_64_boundary(void)
{
    uint8_t data[64];
    char line[SLCAN_MTU + 8];
    size_t line_len;
    size_t i;

    for (i = 0; i < sizeof(data); i++)
        data[i] = (uint8_t)i;

    line_len = build_hex_line(line, 'D', "00000123", 'F', data, sizeof(data));
    /* 1 cmd + 8 ID + 1 DLC + 128 data + CR = 139 = SLCAN_MTU. */
    CHECK(line_len == (SLCAN_MTU - 1U));

    stub_reset();
    mirror_reset();
    CHECK(feed_str(line) == NO_PARSE);
    CHECK(feed_str("\r") == SLCAN_OK_NOT_RESPONSE);
    CHECK(stub_tx_count == 1);
    CHECK(stub_tx_frames[0].header.IdType == FDCAN_EXTENDED_ID);
    CHECK(stub_tx_frames[0].header.FDFormat == FDCAN_FD_CAN);
    CHECK(stub_tx_frames[0].header.DataLength == FDCAN_DLC_BYTES_64);
    CHECK(stub_tx_frames[0].header.Identifier == 0x123U);
    for (i = 0; i < sizeof(data); i++)
        CHECK(stub_tx_frames[0].data[i] == (uint8_t)i);
}

static void test_parse_frame_encoding(void)
{
    FDCAN_RxHeaderTypeDef header;
    uint8_t data[64];
    uint8_t out[SLCAN_MTU];
    int32_t len;
    size_t i;

    /* Classic standard data frame: t1238AABBCCDDEEFF0011\r */
    memset(&header, 0, sizeof(header));
    memset(data, 0, sizeof(data));
    header.Identifier = 0x123U;
    header.IdType = FDCAN_STANDARD_ID;
    header.RxFrameType = FDCAN_DATA_FRAME;
    header.FDFormat = FDCAN_CLASSIC_CAN;
    header.BitRateSwitch = FDCAN_BRS_OFF;
    header.DataLength = FDCAN_DLC_BYTES_8;
    data[0] = 0xAAU;
    data[1] = 0xBBU;
    data[2] = 0xCCU;
    data[3] = 0xDDU;
    data[4] = 0xEEU;
    data[5] = 0xFFU;
    data[6] = 0x00U;
    data[7] = 0x11U;

    len = slcan_parse_frame(out, &header, data);
    CHECK(len == 22);
    CHECK(memcmp(out, "t1238AABBCCDDEEFF0011\r", 23) == 0);

    /* Classic standard remote frame: DLC is kept, no data bytes. */
    header.RxFrameType = FDCAN_REMOTE_FRAME;
    len = slcan_parse_frame(out, &header, data);
    CHECK(len == 6);
    CHECK(memcmp(out, "r1238\r", 7) == 0);

    /* Extended FD frame with DLC 9 -> 12 bytes: 1+8+1+24+1 = 35. */
    header.Identifier = 0x1ABCDEU;
    header.IdType = FDCAN_EXTENDED_ID;
    header.RxFrameType = FDCAN_DATA_FRAME;
    header.FDFormat = FDCAN_FD_CAN;
    header.DataLength = FDCAN_DLC_BYTES_12;
    len = slcan_parse_frame(out, &header, data);
    CHECK(len == 35);
    CHECK(memcmp(out, "D001ABCDE9", 10) == 0);
    CHECK(out[34] == '\r');

    /* Extended FD 64 bytes: output fills the whole 139-byte MTU. */
    header.DataLength = FDCAN_DLC_BYTES_64;
    for (i = 0; i < 64; i++)
        data[i] = (uint8_t)i;
    len = slcan_parse_frame(out, &header, data);
    CHECK(len == SLCAN_MTU);
    CHECK(memcmp(out, "D001ABCDEF", 10) == 0);
    CHECK(out[SLCAN_MTU - 1] == '\r');
    /* Last data byte 0x3F -> "3F" just before CR. */
    CHECK(out[SLCAN_MTU - 3] == '3');
    CHECK(out[SLCAN_MTU - 2] == 'F');

    /* Invalid DLC code must be rejected, not truncated to 0. */
    header.DataLength = 16U;
    CHECK(slcan_parse_frame(out, &header, data) == -1);

    /* [Phase 22] ISO 11898-1: classic CAN DLC codes 9..15 mean 8 data bytes.
     * HAL_FDCAN_GetRxMessage() copies DLCtoBytes[9..15] (12..64) bytes from
     * message RAM; only the first 8 are valid for a classic frame. The
     * encoder must clamp the code so the stale tail is never reported. */
    header.RxFrameType = FDCAN_DATA_FRAME;
    header.FDFormat = FDCAN_CLASSIC_CAN;
    header.IdType = FDCAN_STANDARD_ID;
    header.Identifier = 0x123U;
    header.DataLength = FDCAN_DLC_BYTES_12; /* DLC code 9 */
    for (i = 0; i < sizeof(data); i++)
        data[i] = 0xA5U;
    len = slcan_parse_frame(out, &header, data);
    CHECK(len == 22);
    CHECK(memcmp(out, "t1238A5A5A5A5A5A5A5A5\r", 23) == 0);

    /* [Phase 22] The enhanced encoder applies the same classic clamp:
     * header + length + ID(2) + DLC(1) + 8 data bytes. */
    len = slcan_eh_parse_frame(out, &header, data);
    CHECK(len == 13);
    CHECK(out[1] == 11); /* ID(2) + DLC(1) + 8 data */
    CHECK(out[4] == 8);  /* DLC code normalized from 9 to 8 */
}

static void test_dlc_table(void)
{
    static const int8_t expected[16] = {
        0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64};
    uint32_t code;

    for (code = 0; code < 16U; code++)
        CHECK(hal_dlc_code_to_bytes(code) == expected[code]);

    CHECK(hal_dlc_code_to_bytes(16U) == -1);
    CHECK(hal_dlc_code_to_bytes(0xFFFFFFFFU) == -1);

    /* [Phase 22] Classic DLC > 8 is normalized to 8; FD is untouched. */
    CHECK(slcan_normalize_rx_dlc(FDCAN_CLASSIC_CAN, FDCAN_DLC_BYTES_12)
          == FDCAN_DLC_BYTES_8);
    CHECK(slcan_normalize_rx_dlc(FDCAN_CLASSIC_CAN, FDCAN_DLC_BYTES_8)
          == FDCAN_DLC_BYTES_8);
    CHECK(slcan_normalize_rx_dlc(FDCAN_FD_CAN, FDCAN_DLC_BYTES_64)
          == FDCAN_DLC_BYTES_64);
}

static void test_hex_tables(void)
{
    unsigned c;
    unsigned n;

    /* Exhaustive comparison against the pre-Phase-8 branch implementation. */
    for (c = 0; c < 256U; c++)
    {
        uint8_t expected;

        if ((c >= (unsigned)'0') && (c <= (unsigned)'9'))
            expected = (uint8_t)(c - (unsigned)'0');
        else if ((c >= (unsigned)'A') && (c <= (unsigned)'F'))
            expected = (uint8_t)(c - (unsigned)'A' + 10U);
        else if ((c >= (unsigned)'a') && (c <= (unsigned)'f'))
            expected = (uint8_t)(c - (unsigned)'a' + 10U);
        else
            expected = SLCAN_HEX_INVALID;

        CHECK(slcan_hex_nibble_table[c] == expected);
    }

    for (n = 0; n < 16U; n++)
        CHECK(slcan_hex_digit_table[n] == (uint8_t)"0123456789ABCDEF"[n]);
}

static void test_y_command_range(void)
{
    stub_reset();
    mirror_reset();
    /* S/Y setters only apply while OFF_BUS (Phase 19). */
    stub_bus_state = OFF_BUS;

    /* Y0 used to fall through to the 5M default. */
    CHECK(feed_str("Y0\r") == SLCAN_ERROR);
    CHECK(stub_set_data_bitrate_calls == 0);
    CHECK(feed_str("Y6\r") == SLCAN_ERROR);
    CHECK(feed_str("YA\r") == SLCAN_ERROR);
    CHECK(stub_set_data_bitrate_calls == 0);

    CHECK(feed_str("Y1\r") == SLCAN_OK);
    CHECK(stub_set_data_bitrate_calls == 1);
    CHECK(stub_last_data_bitrate == CAN_DATA_BITRATE_1M);

    CHECK(feed_str("Y5\r") == SLCAN_OK);
    CHECK(stub_set_data_bitrate_calls == 2);
    CHECK(stub_last_data_bitrate == CAN_DATA_BITRATE_5M);

    /* Missing argument is rejected before the setter. */
    CHECK(feed_str("Y\r") == SLCAN_ERROR);
    CHECK(stub_set_data_bitrate_calls == 2);
}

static void test_s_command_range(void)
{
    stub_reset();
    mirror_reset();
    /* S/Y setters only apply while OFF_BUS (Phase 19). */
    stub_bus_state = OFF_BUS;

    CHECK(feed_str("SD\r") == SLCAN_OK); /* code 13 = 5k */
    CHECK(stub_set_bitrate_calls == 1);
    CHECK(stub_last_bitrate == CAN_BITRATE_5K);

    CHECK(feed_str("SE\r") == SLCAN_ERROR); /* code 14 = INVALID */
    CHECK(stub_set_bitrate_calls == 1);

    CHECK(feed_str("S0\r") == SLCAN_OK);
    CHECK(stub_set_bitrate_calls == 2);
    CHECK(stub_last_bitrate == CAN_BITRATE_10K);
}

/*
 * F-10: while the channel is open, every S/Y form must return BEL and must not
 * touch the configuration. The old short form returned CR while the void
 * setter silently ignored the change.
 */
static void test_config_rejected_on_bus(void)
{
    stub_reset();
    mirror_reset();

    /* stub_reset() leaves the bus ON_BUS, matching a running channel. */
    CHECK(feed_str("S6\r") == SLCAN_ERROR);
    CHECK(feed_str("S0204\r") == SLCAN_ERROR);
    CHECK(feed_str("S010204\r") == SLCAN_ERROR);
    CHECK(feed_str("S0\r") == SLCAN_ERROR);
    CHECK(feed_str("SE\r") == SLCAN_ERROR);
    CHECK(stub_set_bitrate_calls == 0);
    CHECK(stub_set_bitrate2_calls == 0);
    CHECK(stub_set_bitrate3_calls == 0);
    CHECK(stub_last_bitrate == CAN_BITRATE_INVALID);

    CHECK(feed_str("Y1\r") == SLCAN_ERROR);
    CHECK(feed_str("Y0A0F\r") == SLCAN_ERROR);
    CHECK(feed_str("Y010A0F\r") == SLCAN_ERROR);
    CHECK(feed_str("Y0\r") == SLCAN_ERROR);
    CHECK(stub_set_data_bitrate_calls == 0);
    CHECK(stub_set_data_bitrate2_calls == 0);
    CHECK(stub_set_data_bitrate3_calls == 0);
    CHECK(stub_last_data_bitrate == CAN_DATA_BITRATE_INVALID);

    /* Rejected configuration commands must not allocate a CAN TX frame. */
    CHECK(stub_tx_count == 0);
}

/*
 * F-10: with the bus closed, all S/Y forms still work, and a later ON_BUS
 * attempt cannot modify the stored configuration.
 */
static void test_config_applied_off_bus(void)
{
    stub_reset();
    mirror_reset();
    stub_bus_state = OFF_BUS;

    /* Short forms. */
    CHECK(feed_str("S6\r") == SLCAN_OK);
    CHECK(stub_set_bitrate_calls == 1);
    CHECK(stub_last_bitrate == CAN_BITRATE_500K);
    CHECK(feed_str("Y2\r") == SLCAN_OK);
    CHECK(stub_set_data_bitrate_calls == 1);
    CHECK(stub_last_data_bitrate == CAN_DATA_BITRATE_2M);

    /* 5-char custom forms (seg1, seg2). */
    CHECK(feed_str("S0204\r") == SLCAN_OK);
    CHECK(stub_set_bitrate2_calls == 1);
    CHECK(stub_last_bitrate2_seg1 == 2U);
    CHECK(stub_last_bitrate2_seg2 == 4U);
    CHECK(feed_str("Y0A0F\r") == SLCAN_OK);
    CHECK(stub_set_data_bitrate2_calls == 1);
    CHECK(stub_last_data_bitrate2_seg1 == 10U);
    CHECK(stub_last_data_bitrate2_seg2 == 15U);

    /* 7-char custom forms (div, seg1, seg2). */
    CHECK(feed_str("S010204\r") == SLCAN_OK);
    CHECK(stub_set_bitrate3_calls == 1);
    CHECK(stub_last_bitrate3_div == 1U);
    CHECK(stub_last_bitrate3_seg1 == 2U);
    CHECK(stub_last_bitrate3_seg2 == 4U);
    CHECK(feed_str("Y010A0F\r") == SLCAN_OK);
    CHECK(stub_set_data_bitrate3_calls == 1);
    CHECK(stub_last_data_bitrate3_div == 1U);
    CHECK(stub_last_data_bitrate3_seg1 == 10U);
    CHECK(stub_last_data_bitrate3_seg2 == 15U);

    /* Once the channel is open, the same commands are rejected and the
     * recorded configuration stays at the last OFF_BUS values. */
    stub_bus_state = ON_BUS;
    CHECK(feed_str("S1\r") == SLCAN_ERROR);
    CHECK(feed_str("Y1\r") == SLCAN_ERROR);
    CHECK(stub_set_bitrate_calls == 1);
    CHECK(stub_last_bitrate == CAN_BITRATE_500K);
    CHECK(stub_set_data_bitrate_calls == 1);
    CHECK(stub_last_data_bitrate == CAN_DATA_BITRATE_2M);
}

/* F-16: E is a text response and must end with CR like the other commands. */
/* [Phase 22] V/E and configuration commands must not depend on the CAN TX
 * message pool. Before the fix, slcan_parse_str() allocated a block for every
 * command, so an exhausted pool (16 in-flight frames) or a failed can_init()
 * turned the very diagnostics used to report ERR_PERIPHINIT into BEL. */
static void test_diagnostics_without_can_pool(void)
{
    static const char expected_e[] = "CANable Error Register: 0\r";

    stub_reset();
    mirror_reset();
    stub_alloc_fail = 1;
    stub_bus_state = OFF_BUS;

    CHECK(feed_str("V\r") == SLCAN_OK_NOT_RESPONSE);
    CHECK(stub_usb_len == strlen((const char *)JUXI_VERSION_STRING));
    CHECK(memcmp(stub_usb_bytes, JUXI_VERSION_STRING, stub_usb_len) == 0);

    stub_usb_len = 0;
    CHECK(feed_str("E\r") == SLCAN_OK_NOT_RESPONSE);
    CHECK(stub_usb_len == sizeof(expected_e) - 1U);
    CHECK(memcmp(stub_usb_bytes, expected_e, sizeof(expected_e) - 1U) == 0);

    /* Configuration/identity commands must work without a pool block too. */
    stub_usb_len = 0;
    CHECK(feed_str("S6\r") == SLCAN_OK);
    CHECK(stub_set_bitrate_calls == 1);
    CHECK(feed_str("H1\r") == SLCAN_OK);
    CHECK(feed_str("H0\r") == SLCAN_OK);
    CHECK(feed_str("M0\r") == SLCAN_OK);
    CHECK(stub_usb_len == 0);

    /* A frame command still needs a block: it must fail cleanly (BEL), not
     * crash or transmit a partial frame. */
    CHECK(feed_str("t1238AABBCCDDEEFF00\r") == SLCAN_ERROR);
    CHECK(stub_tx_count == 0);
}

static void test_enhanced_tx_parsing(void)
{
    /* Wire layout: header, length, payload (LE fields); see slcan.h. */
    uint8_t buf[32];
    int32_t rc;

    /* Valid classic data frame: 0x123, DLC 1, one data byte. */
    stub_reset();
    memset(buf, 0xCC, sizeof(buf));
    buf[0] = (uint8_t)(0x80 + 't');
    buf[1] = 4; /* ID(2) + DLC(1) + data(1) */
    buf[2] = 0x23;
    buf[3] = 0x01;
    buf[4] = 1;
    buf[5] = 0xAA;
    rc = slcan_eh_parse_str(buf);
    CHECK(rc == SLCAN_OK_NOT_RESPONSE);
    CHECK(stub_tx_count == 1);
    CHECK(stub_tx_frames[0].header.IdType == FDCAN_STANDARD_ID);
    CHECK(stub_tx_frames[0].header.Identifier == 0x123U);
    CHECK(stub_tx_frames[0].header.FDFormat == FDCAN_CLASSIC_CAN);
    CHECK(stub_tx_frames[0].header.DataLength == FDCAN_DLC_BYTES_1);
    CHECK(stub_tx_frames[0].data[0] == 0xAAU);

    /* [Phase 22] Classic DLC 9..15 must be rejected on TX, like ASCII. */
    stub_reset();
    memset(buf, 0xCC, sizeof(buf));
    buf[0] = (uint8_t)(0x80 + 't');
    buf[1] = 11; /* ID(2) + DLC(1) + 8 data bytes */
    buf[2] = 0x23;
    buf[3] = 0x01;
    buf[4] = 9;
    rc = slcan_eh_parse_str(buf);
    CHECK(rc == SLCAN_ERROR);
    CHECK(stub_tx_count == 0);

    /* Valid classic remote frame: ID(2) + DLC(1), no data. */
    stub_reset();
    memset(buf, 0xCC, sizeof(buf));
    buf[0] = (uint8_t)(0x80 + 'r');
    buf[1] = 3;
    buf[2] = 0x23;
    buf[3] = 0x01;
    buf[4] = 8;
    rc = slcan_eh_parse_str(buf);
    CHECK(rc == SLCAN_OK_NOT_RESPONSE);
    CHECK(stub_tx_count == 1);
    CHECK(stub_tx_frames[0].header.TxFrameType == FDCAN_REMOTE_FRAME);
    CHECK(stub_tx_frames[0].header.DataLength == FDCAN_DLC_BYTES_8);

    /* [Phase 22] A short remote frame must not send stale ID/DLC bytes. */
    stub_reset();
    memset(buf, 0xCC, sizeof(buf));
    buf[0] = (uint8_t)(0x80 + 'r');
    buf[1] = 1; /* shorter than ID(2) + DLC(1) */
    buf[2] = 0x23;
    rc = slcan_eh_parse_str(buf);
    CHECK(rc == SLCAN_ERROR);
    CHECK(stub_tx_count == 0);

    /* A data frame whose length byte stops before DLC is invalid too. */
    stub_reset();
    memset(buf, 0xCC, sizeof(buf));
    buf[0] = (uint8_t)(0x80 + 't');
    buf[1] = 2; /* ID only, DLC missing */
    buf[2] = 0x23;
    buf[3] = 0x01;
    rc = slcan_eh_parse_str(buf);
    CHECK(rc == SLCAN_ERROR);
    CHECK(stub_tx_count == 0);
}

static void test_e_response_cr(void)
{
    static const char expected[] = "CANable Error Register: 0\r";
    const size_t expected_len = sizeof(expected) - 1U;

    stub_reset();
    mirror_reset();

    CHECK(feed_str("E\r") == SLCAN_OK_NOT_RESPONSE);
    CHECK(stub_usb_len == expected_len);
    CHECK(memcmp(stub_usb_bytes, expected, expected_len) == 0);
    CHECK(stub_usb_bytes[stub_usb_len - 1U] == '\r');
    /* [Phase 20] E is a command response, not USB_TX_REASON_OTHER. */
    CHECK(stub_cdc_last_reason == USB_TX_REASON_CMD_RESP);

    /* E takes no argument: any extra byte is a parse error and sends nothing. */
    stub_usb_len = 0;
    CHECK(feed_str("E0\r") == SLCAN_ERROR);
    CHECK(stub_usb_len == 0);
}

/* [Phase 28] A leading byte > 0x80 is dropped in H0 (the firmware stays in
 * PARSE_IDLE and the next byte restarts the line). */
static void test_h0_high_byte_prefix(void)
{
    stub_reset();
    mirror_reset();
    slcan_reset_enhance_mode();

    printf("case: H0 leading >0x80 byte is dropped\n");
    CHECK(feed_str("\xFFV\r") == SLCAN_OK_NOT_RESPONSE);
    CHECK(stub_usb_len == (sizeof(JUXI_VERSION_STRING) - 1U));
}

/* [Phase 28] A short H1 frame must be rejected before the union's ID/DLC
 * fields are read, without allocating a CAN TX message. */
static void test_h1_short_frame(void)
{
    uint8_t buf[SLCAN_MTU];

    stub_reset();

    printf("case: H1 short frame rejected before union reads\n");
    memset(buf, 0, sizeof(buf));
    buf[0] = SLCAN_STD_HEADER + SLCAN_EH_START;
    buf[1] = 2U; /* 2-byte ID + DLC = 3 */
    CHECK(slcan_eh_parse_str(buf) == SLCAN_ERROR);

    buf[0] = SLCAN_EXT_HEADER + SLCAN_EH_START;
    buf[1] = 4U; /* 4-byte ID + DLC = 5 */
    CHECK(slcan_eh_parse_str(buf) == SLCAN_ERROR);
    CHECK(stub_tx_count == 0);
}

int main(void)
{
    failures = 0;

    test_enter_does_not_repeat_tx();
    test_crlf_between_commands();
    test_v_version_response();
    test_fragmented_line();
    test_length_and_hex_errors();
    test_extended_fd_64_boundary();
    test_parse_frame_encoding();
    test_dlc_table();
    test_hex_tables();
    test_y_command_range();
    test_s_command_range();
    test_config_rejected_on_bus();
    test_config_applied_off_bus();
    test_e_response_cr();
    test_enhanced_tx_parsing();
    test_h0_high_byte_prefix();
    test_h1_short_frame();
    test_diagnostics_without_can_pool();

    if (failures != 0)
    {
        printf("FAIL (%d checks)\n", failures);
        return 1;
    }

    printf("PASS\n");
    return 0;
}
