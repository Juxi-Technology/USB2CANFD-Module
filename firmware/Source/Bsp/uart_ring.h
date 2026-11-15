#ifndef JUXI_UART_RING_H
#define JUXI_UART_RING_H

#include <stdint.h>

/*
 * [Phase 30] 单生产者/单消费者环形缓冲与 USART BRR 计算。
 *
 * 纯逻辑，无 HAL/FreeRTOS 依赖；host 回归见 tests/host/uart_ring_test.c。
 * head 只由生产者推进、tail 只由消费者推进。跨任务/ISR 使用时由调用方
 * 用 PRIMASK 临界区保护结构体更新（本模块自己不关中断）。
 */
typedef struct
{
    uint8_t *buf;
    uint16_t size;
    volatile uint16_t head;
    volatile uint16_t tail;
    volatile uint16_t count;
    volatile uint32_t drops;
} uart_ring_t;

void uart_ring_init(uart_ring_t *ring, uint8_t *buf, uint16_t size);
void uart_ring_reset(uart_ring_t *ring);
uint16_t uart_ring_write(uart_ring_t *ring, const uint8_t *src, uint16_t len);
uint16_t uart_ring_read(uart_ring_t *ring, uint8_t *dst, uint16_t len);
uint16_t uart_ring_available(const uart_ring_t *ring);
uint16_t uart_ring_free(const uart_ring_t *ring);
uint32_t uart_ring_drops(const uart_ring_t *ring);

/*
 * USART1 使用 16 倍过采样（OVER8=0）：USARTDIV = PCLK / (PRESC * baud)，
 * BRR 存 USARTDIV。PRESC[3:0] 的合法值为
 *   0..11 -> 1,2,4,6,8,10,12,16,32,64,128,256。
 * uart_div_from_baud() 选择能表示该波特率的最小预分频；BRR 必须落在
 * 16..0xFFFF。返回 0 表示成功，-1 表示不可表示。
 */
int uart_div_from_baud(uint32_t pclk, uint32_t baud,
                       uint8_t *presc, uint32_t *brr);

/* 便捷包装：返回选中的 BRR；不可表示时返回 0。 */
uint32_t uart_brr_from_baud(uint32_t pclk, uint32_t baud);
/* uart_div_from_baud() 的逆运算：presc 必须是 0..11，否则返回 0。 */
uint32_t uart_baud_from_brr(uint32_t pclk, uint8_t presc, uint32_t brr);

#endif
