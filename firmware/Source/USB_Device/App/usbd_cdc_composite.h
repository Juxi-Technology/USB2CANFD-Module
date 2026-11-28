#ifndef JUXI_USBD_CDC_COMPOSITE_H
#define JUXI_USBD_CDC_COMPOSITE_H

#include "usbd_def.h"

/*
 * [Phase 30] 复合设备类：功能 0 复用现有 USBD_CDC（SLCAN），功能 1 是
 * USB-UART 透传 CDC（USART1 PA9/PA10）。两个功能各自有独立的接口与端点。
 */
extern USBD_ClassTypeDef USBD_CDC_Composite;

/* 第二个 CDC 的发送接口，由 UART 桥接任务调用（任务上下文）。
 * session 必须是读取字节时 usbd_cdc2_session() 的返回值；会话已变化时
 * 拒绝写入，避免旧会话的 UART 字节进入新会话。返回实际接受的字节数
 * （0 表示未配置/挂起/会话变化/端点被主机 HALT 或 IN 端点忙）；
 * 最多 63 B：64 B 整包不会终止主机的 IN URB，必须保持短包。 */
uint16_t usbd_cdc2_write(const uint8_t *data, uint16_t len, uint8_t session);
uint8_t usbd_cdc2_ready(void);

/* 当前 CDC2 配置会话计数（每次 SET_CONFIGURATION 递增）。桥接任务用它
 * 判断持有的重试块是否属于已经结束的 USB 会话。 */
uint8_t usbd_cdc2_session(void);

/* 任务或 USART1 ISR 上下文：UART TX 环重新有空间时恢复被 NAK 反压
 * 暂停的 OUT 端点。函数内部用 PRIMASK 保护，可在 ISR 中调用。 */
void usbd_cdc2_out_poll(void);

/* SLCAN OUT 端点在 RX 池耗尽时临时使用的静态丢弃缓冲；CDC_Receive_FS()
 * 用它识别“仅为填补 CLEAR_FEATURE 竞态而接收”的包并直接丢弃。 */
uint8_t *usbd_cdc_discard_buffer(void);

#endif
