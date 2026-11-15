/*
 * [Phase 30] Host regression for the UART ring buffer and USART BRR math.
 * The logic is shared with firmware/Source/Bsp/uart_ring.c; no HAL involved.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "uart_ring.h"

static int failures;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            printf("FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                    \
        }                                                                  \
    } while (0)

static void test_fifo_and_full(void)
{
    uint8_t mem[8];
    uint8_t out[8];
    uart_ring_t r;
    const uint8_t seq[8] = {0, 1, 2, 3, 4, 5, 6, 7};

    printf("case: FIFO order and full-ring capacity\n");
    uart_ring_init(&r, mem, sizeof(mem));

    CHECK(uart_ring_free(&r) == 8U);
    CHECK(uart_ring_write(&r, seq, 5U) == 5U);
    CHECK(uart_ring_available(&r) == 5U);
    CHECK(uart_ring_free(&r) == 3U);
    CHECK(uart_ring_write(&r, seq + 5, 3U) == 3U);
    CHECK(uart_ring_available(&r) == 8U);
    CHECK(uart_ring_write(&r, seq, 1U) == 0U);
    CHECK(uart_ring_drops(&r) == 1U);

    CHECK(uart_ring_read(&r, out, 8U) == 8U);
    CHECK(memcmp(out, seq, 8U) == 0);
    CHECK(uart_ring_available(&r) == 0U);
    CHECK(uart_ring_read(&r, out, 1U) == 0U);
}

static void test_wrap(void)
{
    uint8_t mem[5];
    uint8_t out[5];
    uart_ring_t r;
    const uint8_t a[3] = {0xA0, 0xA1, 0xA2};
    const uint8_t b[3] = {0xB0, 0xB1, 0xB2};
    const uint8_t c[2] = {0xC0, 0xC1};

    printf("case: wrap-around with a non-power-of-two size\n");
    uart_ring_init(&r, mem, sizeof(mem));

    CHECK(uart_ring_write(&r, a, 3U) == 3U);
    CHECK(uart_ring_read(&r, out, 2U) == 2U);
    CHECK(out[0] == 0xA0 && out[1] == 0xA1);

    /* 1 byte used, 4 free: the three-byte write wraps past the end. */
    CHECK(uart_ring_write(&r, b, 3U) == 3U);
    CHECK(uart_ring_drops(&r) == 0U);
    CHECK(uart_ring_available(&r) == 4U);

    /* 4 used, 1 free: one byte of c is accepted, one is dropped. */
    CHECK(uart_ring_write(&r, c, 2U) == 1U);
    CHECK(uart_ring_drops(&r) == 1U);

    CHECK(uart_ring_read(&r, out, 5U) == 5U);
    CHECK(out[0] == 0xA2 && out[1] == 0xB0 && out[2] == 0xB1 &&
          out[3] == 0xB2 && out[4] == 0xC0);
    CHECK(uart_ring_available(&r) == 0U);
}

static void test_invalid_and_partial(void)
{
    uint8_t mem[4];
    uint8_t out[4];
    uart_ring_t r;

    printf("case: invalid arguments and partial reads\n");
    uart_ring_init(&r, mem, sizeof(mem));
    CHECK(uart_ring_write(NULL, mem, 1U) == 0U);
    CHECK(uart_ring_read(NULL, out, 1U) == 0U);
    CHECK(uart_ring_write(&r, NULL, 1U) == 0U);
    CHECK(uart_ring_read(&r, NULL, 1U) == 0U);
    CHECK(uart_ring_write(&r, mem, 0U) == 0U);
    CHECK(uart_ring_read(&r, out, 0U) == 0U);

    uart_ring_init(&r, mem, 0U);
    CHECK(uart_ring_write(&r, mem, 1U) == 0U);
    CHECK(uart_ring_read(&r, out, 1U) == 0U);
    CHECK(uart_ring_available(&r) == 0U);
    CHECK(uart_ring_free(&r) == 0U);

    uart_ring_init(&r, mem, sizeof(mem));
    CHECK(uart_ring_write(&r, mem, 2U) == 2U);
    CHECK(uart_ring_read(&r, out, 4U) == 2U);
    CHECK(uart_ring_read(&r, out, 4U) == 0U);
}

static void test_brr(void)
{
    printf("case: USART BRR calculation at PCLK2=120 MHz\n");
    CHECK(uart_brr_from_baud(120000000U, 115200U) == 1042U);
    CHECK(uart_brr_from_baud(120000000U, 1000000U) == 120U);
    CHECK(uart_brr_from_baud(120000000U, 921600U) == 130U);
    CHECK(uart_brr_from_baud(120000000U, 3000000U) == 40U);
    CHECK(uart_brr_from_baud(120000000U, 7500000U) == 16U);
    CHECK(uart_brr_from_baud(120000000U, 8000000U) == 0U);
    CHECK(uart_brr_from_baud(0U, 115200U) == 0U);
    CHECK(uart_brr_from_baud(120000000U, 0U) == 0U);

    CHECK(uart_baud_from_brr(120000000U, 0U, 0U) == 0U);
    CHECK(uart_baud_from_brr(120000000U, 0U, 120U) == 1000000U);
    CHECK(uart_baud_from_brr(120000000U, 12U, 120U) == 0U);
    /* PRESC 1..11 divide the USART clock by 2..256; the inverse must apply
     * the same divisor or low-baud readback is 2x..256x too high. */
    CHECK(uart_baud_from_brr(120000000U, 1U, 50000U) == 1200U);
    CHECK(uart_baud_from_brr(120000000U, 4U, 50000U) == 300U);
    CHECK(uart_baud_from_brr(120000000U, 8U, 34091U) == 110U);
    CHECK(uart_baud_from_brr(120000000U, 9U, 37500U) == 50U);
    /*
     * 120 MHz / 1042 = 115163.1; the exact divider is 1041.67, so the
     * programmed BRR differs from the requested 115200 by < 0.2%.
     */
    {
        uint32_t actual = uart_baud_from_brr(120000000U, 0U, 1042U);
        uint32_t diff = (actual > 115200U) ? (actual - 115200U)
                                           : (115200U - actual);
        CHECK((diff * 1000U) / 115200U < 2U);
    }
}

static uint32_t rng_state = 0x12345678U;

static uint32_t rng(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static void test_fuzz(void)
{
    uint8_t mem[37];
    uint8_t model[4096];
    uint8_t out[64];
    uint32_t head = 0U;
    uint32_t tail = 0U;
    uint32_t drops = 0U;
    uart_ring_t r;
    unsigned i;

    printf("case: 100000 random write/read operations\n");
    uart_ring_init(&r, mem, sizeof(mem));

    for (i = 0U; i < 100000U; i++)
    {
        uint8_t tmp[64];
        uint16_t len = (uint16_t)(rng() % 65U);
        uint16_t j;

        if ((rng() & 1U) != 0U)
        {
            uint16_t space = (uint16_t)(sizeof(mem) - (head - tail));
            uint16_t expect = (len > space) ? space : len;

            for (j = 0U; j < len; j++)
                tmp[j] = (uint8_t)rng();
            CHECK(uart_ring_write(&r, tmp, len) == expect);
            for (j = 0U; j < expect; j++)
                model[(head + j) % sizeof(model)] = tmp[j];
            head += expect;
            drops += (uint32_t)(len - expect);
            CHECK(uart_ring_available(&r) == (uint16_t)(head - tail));
        }
        else
        {
            uint16_t avail = (uint16_t)(head - tail);
            uint16_t expect = (len > avail) ? avail : len;

            CHECK(uart_ring_read(&r, out, len) == expect);
            for (j = 0U; j < expect; j++)
                CHECK(out[j] == model[(tail + j) % sizeof(model)]);
            tail += expect;
            CHECK(uart_ring_available(&r) == (uint16_t)(head - tail));
        }
        CHECK(uart_ring_drops(&r) == drops);
    }
}

static void test_reset(void)
{
    uint8_t mem[8];
    uint8_t out[8];
    uart_ring_t r;
    const uint8_t seq[4] = {1U, 2U, 3U, 4U};

    printf("case: reset drops queued bytes but keeps the ring usable\n");
    uart_ring_init(&r, mem, sizeof(mem));
    CHECK(uart_ring_write(&r, seq, 4U) == 4U);
    uart_ring_reset(&r);
    CHECK(uart_ring_available(&r) == 0U);
    CHECK(uart_ring_read(&r, out, sizeof(out)) == 0U);
    CHECK(uart_ring_write(&r, seq, 4U) == 4U);
    CHECK(uart_ring_read(&r, out, 4U) == 4U);
    CHECK(memcmp(out, seq, 4U) == 0);
}

static void test_div(void)
{
    uint8_t presc = 0xFFU;
    uint32_t brr = 0U;

    printf("case: USART PRESC + BRR selection, including low baud rates\n");

    CHECK(uart_div_from_baud(120000000U, 115200U, &presc, &brr) == 0);
    CHECK(presc == 0U && brr == 1042U);
    CHECK(uart_div_from_baud(120000000U, 7500000U, &presc, &brr) == 0);
    CHECK(presc == 0U && brr == 16U);
    CHECK(uart_div_from_baud(120000000U, 8000000U, &presc, &brr) == -1);
    /* One vector per PRESC entry, chosen so no smaller divisor fits. */
    CHECK(uart_div_from_baud(120000000U, 1200U, &presc, &brr) == 0);
    CHECK(presc == 1U && brr == 50000U);
    CHECK(uart_div_from_baud(120000000U, 800U, &presc, &brr) == 0);
    CHECK(presc == 2U && brr == 37500U);
    CHECK(uart_div_from_baud(120000000U, 400U, &presc, &brr) == 0);
    CHECK(presc == 3U && brr == 50000U);
    CHECK(uart_div_from_baud(120000000U, 300U, &presc, &brr) == 0);
    CHECK(presc == 4U && brr == 50000U);
    CHECK(uart_div_from_baud(120000000U, 200U, &presc, &brr) == 0);
    CHECK(presc == 5U && brr == 60000U);
    CHECK(uart_div_from_baud(120000000U, 160U, &presc, &brr) == 0);
    CHECK(presc == 6U && brr == 62500U);
    CHECK(uart_div_from_baud(120000000U, 130U, &presc, &brr) == 0);
    CHECK(presc == 7U && brr == 57692U);
    CHECK(uart_div_from_baud(120000000U, 110U, &presc, &brr) == 0);
    CHECK(presc == 8U && brr == 34091U);
    CHECK(uart_div_from_baud(120000000U, 50U, &presc, &brr) == 0);
    CHECK(presc == 9U && brr == 37500U);
    CHECK(uart_div_from_baud(120000000U, 20U, &presc, &brr) == 0);
    CHECK(presc == 10U && brr == 46875U);
    CHECK(uart_div_from_baud(120000000U, 10U, &presc, &brr) == 0);
    CHECK(presc == 11U && brr == 46875U);
    CHECK(uart_div_from_baud(0U, 115200U, &presc, &brr) == -1);
    CHECK(uart_div_from_baud(120000000U, 0U, &presc, &brr) == -1);
    CHECK(uart_div_from_baud(120000000U, 115200U, NULL, &brr) == -1);
    CHECK(uart_div_from_baud(120000000U, 115200U, &presc, NULL) == -1);
    CHECK(uart_brr_from_baud(120000000U, 1200U) == 50000U);
}

int main(void)
{
    failures = 0;

    test_fifo_and_full();
    test_wrap();
    test_invalid_and_partial();
    test_reset();
    test_brr();
    test_div();
    test_fuzz();

    if (failures != 0)
    {
        printf("FAIL: %d check(s) failed\n", failures);
        return 1;
    }

    printf("PASS\n");
    return 0;
}
