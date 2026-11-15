#ifndef JUXI_USBD_CDC_COMPOSITE_H
#define JUXI_USBD_CDC_COMPOSITE_H

#include "usbd_def.h"

/*
 * [Phase 30] 复合设备类：功能 0 复用现有 USBD_CDC（SLCAN），功能 1 是
 * USB-UART 透传 CDC（USART1 PA9/PA10）。两个功能各自有独立的接口与端点。
 */
extern USBD_ClassTypeDef USBD_CDC_Composite;

/* 第二个 CDC 的发送接口，由 UART 桥接任务调用（任务上下文）。
 * 返回实际接受的字节数（0 表示未配置或 IN 端点忙）；最多 64 B。 */
uint16_t usbd_cdc2_write(const uint8_t *data, uint16_t len);
uint8_t usbd_cdc2_ready(void);

/* 任务或 USART1 ISR 上下文：UART TX 环重新有空间时恢复被 NAK 反压
 * 暂停的 OUT 端点。函数内部用 PRIMASK 保护，可在 ISR 中调用。 */
void usbd_cdc2_out_poll(void);

#endif
