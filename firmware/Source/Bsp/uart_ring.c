//
// uart_ring: single-producer/single-consumer byte ring and USART BRR math
//

#include "uart_ring.h"

#include <stddef.h>

static uint16_t ring_used(const uart_ring_t *ring)
{
    return ring->count;
}

void uart_ring_init(uart_ring_t *ring, uint8_t *buf, uint16_t size)
{
    if (ring == NULL)
        return;

    ring->buf = buf;
    ring->size = size;
    ring->head = 0U;
    ring->tail = 0U;
    ring->count = 0U;
    ring->drops = 0U;
}

void uart_ring_reset(uart_ring_t *ring)
{
    if (ring == NULL)
        return;

    ring->head = 0U;
    ring->tail = 0U;
    ring->count = 0U;
}

uint16_t uart_ring_write(uart_ring_t *ring, const uint8_t *src, uint16_t len)
{
    uint16_t space;
    uint16_t head;
    uint16_t i;

    if ((ring == NULL) || (ring->buf == NULL) || (ring->size == 0U) ||
        (src == NULL))
        return 0U;

    space = (uint16_t)(ring->size - ring_used(ring));
    if (len > space)
    {
        ring->drops += (uint32_t)(len - space);
        len = space;
    }

    head = ring->head;
    for (i = 0U; i < len; i++)
    {
        ring->buf[head] = src[i];
        head++;
        if (head == ring->size)
            head = 0U;
    }
    ring->head = head;
    ring->count = (uint16_t)(ring->count + len);

    return len;
}

uint16_t uart_ring_read(uart_ring_t *ring, uint8_t *dst, uint16_t len)
{
    uint16_t used;
    uint16_t tail;
    uint16_t i;

    if ((ring == NULL) || (ring->buf == NULL) || (ring->size == 0U) ||
        (dst == NULL))
        return 0U;

    used = ring_used(ring);
    if (len > used)
        len = used;

    tail = ring->tail;
    for (i = 0U; i < len; i++)
    {
        dst[i] = ring->buf[tail];
        tail++;
        if (tail == ring->size)
            tail = 0U;
    }
    ring->tail = tail;
    ring->count = (uint16_t)(ring->count - len);

    return len;
}

uint16_t uart_ring_available(const uart_ring_t *ring)
{
    if ((ring == NULL) || (ring->buf == NULL) || (ring->size == 0U))
        return 0U;
    return ring_used(ring);
}

uint16_t uart_ring_free(const uart_ring_t *ring)
{
    if ((ring == NULL) || (ring->buf == NULL) || (ring->size == 0U))
        return 0U;
    return (uint16_t)(ring->size - ring_used(ring));
}

uint32_t uart_ring_drops(const uart_ring_t *ring)
{
    return (ring == NULL) ? 0U : ring->drops;
}

static const uint16_t uart_presc_div[] =
{
    1U, 2U, 4U, 6U, 8U, 10U, 12U, 16U, 32U, 64U, 128U, 256U
};

int uart_div_from_baud(uint32_t pclk, uint32_t baud,
                       uint8_t *presc, uint32_t *brr)
{
    uint32_t i;

    if ((pclk == 0U) || (baud == 0U) || (presc == NULL) || (brr == NULL))
        return -1;

    for (i = 0U; i < (uint32_t)(sizeof(uart_presc_div) /
                                sizeof(uart_presc_div[0])); i++)
    {
        uint64_t div = (uint64_t)uart_presc_div[i] * (uint64_t)baud;
        uint64_t value = ((uint64_t)pclk + div / 2U) / div;

        if ((value >= 16U) && (value <= 0xFFFFU))
        {
            *presc = (uint8_t)i;
            *brr = (uint32_t)value;
            return 0;
        }
    }

    return -1;
}

uint32_t uart_brr_from_baud(uint32_t pclk, uint32_t baud)
{
    uint8_t presc;
    uint32_t brr;

    if (uart_div_from_baud(pclk, baud, &presc, &brr) != 0)
        return 0U;

    return brr;
}

uint32_t uart_baud_from_brr(uint32_t pclk, uint8_t presc, uint32_t brr)
{
    uint64_t div;

    if ((pclk == 0U) || (brr == 0U) ||
        (presc >= (uint8_t)(sizeof(uart_presc_div) /
                            sizeof(uart_presc_div[0]))))
        return 0U;

    /* Inverse of uart_div_from_baud(): the PRESC code scales the USART
     * clock, so ignoring it reports a 2x..256x too-high baud for codes 1..11. */
    div = (uint64_t)uart_presc_div[presc] * (uint64_t)brr;
    return (uint32_t)(((uint64_t)pclk + div / 2U) / div);
}
