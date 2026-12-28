#ifndef JUXI_UART_BRIDGE_H
#define JUXI_UART_BRIDGE_H

#include "slcan_bin.h"

/*
 * [Phase 30] USB CDC #2 <-> USART1 透传桥接任务。
 * USB OUT 方向的字节在 USB ISR 中直接 uart_write()；UART RX 方向的字节
 * 由本任务从 UART 环形缓冲搬到第二个 CDC 的 IN 端点。
 */
int uart_bridge_init(void);

/* UART->USB 方向调试计数（见 uart_bridge.c 的说明；HIL/调试器可读）。 */
extern volatile uint32_t uart_bridge_defer_count;
extern volatile uint32_t uart_bridge_drop_count;

/* 0x8B UART 透传统计快照（任务上下文调用；flow_control bit1=XON/XOFF 已开启）。 */
void uart_bridge_fill_stats(slcan_bin_uart_stats_t *stats);

#endif
