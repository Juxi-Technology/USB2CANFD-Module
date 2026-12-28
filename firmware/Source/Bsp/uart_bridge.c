//
// uart_bridge: pump bytes from USART1 RX to the second CDC IN endpoint
//

#include "main.h"

#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "cmsis_os.h"

#include "uart.h"
#include "uart_bridge.h"
#include "usbd_cdc_composite.h"
#include "watchdog.h"

static osThreadId_t uart_task;
static uint32_t uart_task_stack[128];
static StaticTask_t uart_task_cb;

static const osThreadAttr_t uart_task_attr =
{
    .name = "uartBridge",
    .priority = (osPriority_t)osPriorityAboveNormal1,
    .stack_size = sizeof(uart_task_stack),
    .stack_mem = uart_task_stack,
    .cb_mem = &uart_task_cb,
    .cb_size = sizeof(uart_task_cb),
};

static void uart_bridge_notify_from_isr(void)
{
    BaseType_t woken = pdFALSE;

    if (uart_task != NULL)
    {
        (void)vTaskNotifyGiveFromISR((TaskHandle_t)uart_task, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

/* Strong override of the weak hooks in uart.c / usbd_cdc_composite.c. */
void uart_bridge_rx_isr(void)
{
    uart_bridge_notify_from_isr();
}

void uart_bridge_tx_idle_isr(void)
{
    uart_bridge_notify_from_isr();
}

void uart_bridge_tx_space_isr(void)
{
    /*
     * Resume the parked OUT endpoint from the USART ISR itself. This keeps
     * the host->UART direction alive even if the bridge task failed to start
     * or is starved; usbd_cdc2_out_poll() is ISR-safe (PRIMASK inside).
     */
    usbd_cdc2_out_poll();
}

/*
 * [Phase 30 复核] UART->USB diagnostics, written only by the bridge task.
 *   defer: a chunk was read from the RX ring but the IN endpoint refused it
 *          (bus suspend or a concurrent SET_FEATURE(HALT)); it is retried.
 *   drop:  a deferred chunk was discarded because the USB session ended.
 * Kept live by the stores, so a debugger/HIL can read them by name.
 */
volatile uint32_t uart_bridge_defer_count;
volatile uint32_t uart_bridge_drop_count;

void uart_bridge_fill_stats(slcan_bin_uart_stats_t *stats)
{
    if (stats == NULL)
        return;

    memset(stats, 0, sizeof(*stats));
    stats->baud = uart_get_baud();
    stats->rx_drop = uart_rx_drop_count();
    stats->tx_drop = uart_tx_drop_count();
    stats->uart_errors = uart_error_count();
    stats->bridge_defer = uart_bridge_defer_count;
    stats->bridge_drop = uart_bridge_drop_count;
    stats->rx_available = uart_rx_available();
    stats->tx_free = uart_tx_free();
    stats->rx_ring_size = UART_RX_RING_SIZE;
    stats->tx_ring_size = UART_TX_RING_SIZE;
    /* 硬件 RTS/CTS 不可用（OUT 排针只有 TX/RX/GND）；bit1 表示 XON/XOFF
     * 是否已通过 0x0C 记录开启。 */
    stats->flow_control = (uart_get_flow_control() == UART_FLOW_XON_XOFF)
                              ? SLCAN_BIN_UART_FLOW_SW
                              : 0U;
}

static void uart_bridge_task(void *argument)
{
    uint8_t buf[64];
    uint8_t pending[63];
    uint16_t pending_len = 0U;
    uint8_t session = usbd_cdc2_session();

    (void)argument;

    for (;;)
    {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
        watchdog_note(WD_TASK_UART);
        usbd_cdc2_out_poll();

        /*
         * A new CDC2 configuration means the previous USB session is gone;
         * bytes held for retry belong to it and must not appear on the new
         * one. Suspend/HALT do not change the session, so held bytes are
         * retried after the endpoint recovers.
         */
        {
            uint8_t current = usbd_cdc2_session();

            if (current != session)
            {
                session = current;
                uart_bridge_drop_count += pending_len;
                pending_len = 0U;
            }
        }

        if (pending_len != 0U)
        {
            if (usbd_cdc2_write(pending, pending_len, session) == 0U)
                continue;   /* endpoint still busy/suspended; retry next wake */
            pending_len = 0U;
        }

        while (usbd_cdc2_ready() != 0U)
        {
            /*
             * 63 B, not 64: a transfer that is an exact multiple of the
             * 64 B bulk max-packet size does not terminate the host's IN
             * URB (it would wait for a ZLP or more data). Keeping every
             * transfer short makes the host deliver it immediately.
             */
            uint16_t n = uart_read(buf, sizeof(buf) - 1U);

            if (n == 0U)
                break;

            /*
             * ready() was true, so the IN endpoint was idle; only this task
             * sets it busy. The host can still suspend the bus or halt the
             * endpoint between ready() and write(); keep the bytes in
             * pending instead of dropping them and retry after recovery.
             */
            if (usbd_cdc2_write(buf, n, session) == 0U)
            {
                memcpy(pending, buf, n);
                pending_len = n;
                uart_bridge_defer_count++;
                break;
            }
        }
    }
}

int uart_bridge_init(void)
{
    if (uart_init() != 0)
        return -1;

    uart_task = osThreadNew(uart_bridge_task, NULL, &uart_task_attr);
    return (uart_task != NULL) ? 0 : -1;
}
