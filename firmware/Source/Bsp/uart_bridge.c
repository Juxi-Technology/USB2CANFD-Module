//
// uart_bridge: pump bytes from USART1 RX to the second CDC IN endpoint
//

#include "main.h"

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

static void uart_bridge_task(void *argument)
{
    uint8_t buf[64];

    (void)argument;

    for (;;)
    {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
        watchdog_note(WD_TASK_UART);
        usbd_cdc2_out_poll();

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
             * sets it busy, hence the write must accept the bytes. If the
             * host de-configures USB in between, the chunk is lost along
             * with the rest of the session.
             */
            (void)usbd_cdc2_write(buf, n);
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
