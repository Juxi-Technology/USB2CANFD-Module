#ifndef JUXI_UART_H
#define JUXI_UART_H

#include <stdint.h>

/*
 * [Phase 30] USART1（PA9=TX / PA10=RX，AF7）USB-UART 透传驱动。
 *
 * 8N1、无流控、16 倍过采样；USART1 PRESC 预分频使 1200/300/110 等低
 * 波特率也可表示（BRR 始终落在 16..0xFFFF）。RX/TX 各 256 B 环形缓冲：
 *   - uart_write() 可在任务或 USB ISR 中调用（内部 PRIMASK 临界区）；
 *   - uart_read()/uart_rx_available() 在任务上下文调用；
 *   - USART1_IRQHandler 负责 RX 入环、TX 出环与错误计数，并通过弱符号
 *     uart_bridge_rx_isr() 通知桥接任务。
 *
 * 波特率由第二个 CDC 的 SET_LINE_CODING 调用 uart_set_baud() 设置；
 * 默认 UART_DEFAULT_BAUD。只支持 8N1；其它行编码会被忽略。
 *
 * USB OUT → UART TX 方向用 NAK 反压而不是丢字节：TX 环剩余空间低于
 * UART_TX_FLOW_THRESHOLD（两个 64 B 包）时，复合类不再重新武装 OUT
 * 端点；USART 排空到该阈值后经 uart_bridge_tx_space_isr() 唤醒桥接任务
 * 再武装。第二个包是核心 CLEAR_FEATURE 的 VALID 窗口头寸。
 */
#define UART_DEFAULT_BAUD 115200U
#define UART_RX_RING_SIZE 256U
#define UART_TX_RING_SIZE 256U
/* Two CDC2 bulk packets: one for the transfer being armed, one as headroom
 * for a packet the core's CLEAR_FEATURE VALID window may admit before the
 * class can program NAK. */
#define UART_TX_FLOW_THRESHOLD 128U

int uart_init(void);
int uart_set_baud(uint32_t baud);
uint32_t uart_get_baud(void);

uint16_t uart_write(const uint8_t *data, uint16_t len);
uint16_t uart_read(uint8_t *data, uint16_t len);
void uart_flush(void);
uint16_t uart_rx_available(void);
uint16_t uart_tx_free(void);
uint32_t uart_rx_drop_count(void);
uint32_t uart_tx_drop_count(void);
uint32_t uart_error_count(void);

/*
 * [Phase 30 复核] 调试器/HIL 可读的计数快照。只被文档引用的访问函数会被
 * --gc-sections 删除；这里由默认任务周期调用，保证符号和快照都在 ELF 中。
 */
extern volatile uint32_t uart_rx_drop_count_mon;
extern volatile uint32_t uart_tx_drop_count_mon;
extern volatile uint32_t uart_error_count_mon;
void uart_monitor(void);

#endif
