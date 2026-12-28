//
// uart: USART1 (PA9 TX / PA10 RX) driver for the USB-UART passthrough
//

#include "main.h"
#include "uart.h"
#include "uart_ring.h"

static uart_ring_t uart_rx_ring;
static uart_ring_t uart_tx_ring;
static uint8_t uart_rx_buf[UART_RX_RING_SIZE];
static uint8_t uart_tx_buf[UART_TX_RING_SIZE];

static volatile uint32_t uart_errors;
static volatile uint32_t uart_baud = UART_DEFAULT_BAUD;
static volatile uint32_t uart_rx_gen;
static volatile uint8_t uart_tx_low;
static uint8_t uart_initialized;

/*
 * [Phase 31] XON/XOFF software flow control. The control bytes use a small
 * priority FIFO so XOFF/XON overtake any queued user data in the TX ring.
 */
#define UART_TX_CTRL_SIZE 8U
static uint8_t uart_tx_ctrl[UART_TX_CTRL_SIZE];
static uint8_t uart_tx_ctrl_head;
static uint8_t uart_tx_ctrl_tail;
static uint8_t uart_tx_ctrl_count;
static volatile uint8_t uart_flow_mode;
static volatile uint8_t uart_tx_paused;
static volatile uint8_t uart_rx_xoff_sent;

/* Caller must hold PRIMASK critical section. */
static uint8_t uart_ctrl_push_locked(uint8_t byte)
{
    if (uart_tx_ctrl_count >= UART_TX_CTRL_SIZE)
        return 0U;
    uart_tx_ctrl[uart_tx_ctrl_head] = byte;
    uart_tx_ctrl_head++;
    if (uart_tx_ctrl_head >= UART_TX_CTRL_SIZE)
        uart_tx_ctrl_head = 0U;
    uart_tx_ctrl_count++;
    return 1U;
}

/* Caller must hold PRIMASK critical section. */
static uint8_t uart_ctrl_pop_locked(uint8_t *byte)
{
    if ((uart_tx_ctrl_count == 0U) || (byte == NULL))
        return 0U;
    *byte = uart_tx_ctrl[uart_tx_ctrl_tail];
    uart_tx_ctrl_tail++;
    if (uart_tx_ctrl_tail >= UART_TX_CTRL_SIZE)
        uart_tx_ctrl_tail = 0U;
    uart_tx_ctrl_count--;
    return 1U;
}

/* Caller must hold PRIMASK critical section. */
static uint8_t uart_tx_has_data_locked(void)
{
    return ((uart_tx_ctrl_count != 0U) ||
            (uart_ring_available(&uart_tx_ring) != 0U)) ? 1U : 0U;
}

/* Caller must hold PRIMASK critical section. */
static void uart_tx_kick_locked(void)
{
    if ((uart_initialized != 0U) &&
        (uart_tx_paused == 0U) &&
        (uart_tx_has_data_locked() != 0U) &&
        ((USART1->CR1 & USART_CR1_TXEIE) == 0U))
        USART1->CR1 |= USART_CR1_TXEIE;
}

/* The bridge task overrides this weak hook to wake itself from the RX ISR. */
__attribute__((weak)) void uart_bridge_rx_isr(void)
{
}

/* Called once when the TX ring drains back to UART_TX_FLOW_THRESHOLD. */
__attribute__((weak)) void uart_bridge_tx_space_isr(void)
{
}

static uint32_t uart_enter_critical(void)
{
    uint32_t primask = __get_PRIMASK();

    __disable_irq();
    return primask;
}

static void uart_exit_critical(uint32_t primask)
{
    if (primask == 0U)
        __enable_irq();
}

int uart_init(void)
{
    GPIO_InitTypeDef gpio = {0};
    uint8_t presc;
    uint32_t brr;

    if (uart_initialized != 0U)
        return 0;

    if (uart_div_from_baud(HAL_RCC_GetPCLK2Freq(), UART_DEFAULT_BAUD,
                           &presc, &brr) != 0)
        return -1;

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_USART1_CLK_ENABLE();

    gpio.Pin = GPIO_PIN_9 | GPIO_PIN_10;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Pull = GPIO_PULLUP;
    gpio.Speed = GPIO_SPEED_FREQ_HIGH;
    gpio.Alternate = GPIO_AF7_USART1;
    HAL_GPIO_Init(GPIOA, &gpio);

    uart_ring_init(&uart_rx_ring, uart_rx_buf, UART_RX_RING_SIZE);
    uart_ring_init(&uart_tx_ring, uart_tx_buf, UART_TX_RING_SIZE);
    uart_errors = 0U;
    uart_tx_low = 0U;
    uart_tx_ctrl_head = 0U;
    uart_tx_ctrl_tail = 0U;
    uart_tx_ctrl_count = 0U;
    uart_flow_mode = UART_FLOW_NONE;
    uart_tx_paused = 0U;
    uart_rx_xoff_sent = 0U;

    USART1->CR1 = 0U;
    USART1->CR2 = 0U;
    USART1->CR3 = 0U;
    USART1->PRESC = presc;
    USART1->BRR = brr;
    uart_baud = UART_DEFAULT_BAUD;

    NVIC_SetPriority(USART1_IRQn, 6U);
    NVIC_EnableIRQ(USART1_IRQn);

    /*
     * [Phase 31] Hardware RX FIFO (8 bytes): the USB bridge's PRIMASK and
     * FreeRTOS PendSV windows can exceed one byte time at 921600 baud
     * (10.8 us); without the FIFO a single delayed interrupt loses a byte
     * with ORE. FIFOEN must be set while UE=0.
     */
    USART1->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_RXNEIE |
                  USART_CR1_FIFOEN;
    USART1->CR1 |= USART_CR1_UE;

    uart_initialized = 1U;
    return 0;
}

int uart_set_baud(uint32_t baud)
{
    uint8_t presc;
    uint32_t brr;
    uint32_t primask;

    if ((uart_initialized == 0U) ||
        (uart_div_from_baud(HAL_RCC_GetPCLK2Freq(), baud, &presc, &brr) != 0))
        return -1;

    primask = uart_enter_critical();
    /* 主机在打开串口时可能重复下发同一行编码；波特率未变时不做
     * UE=0/1 切换，避免每次 SET_LINE_CODING 都打断收发。PRESC/BRR 在
     * UE=1 时不可靠，变更时才短暂关闭 USART。 */
    if (baud != uart_baud)
    {
        USART1->CR1 &= ~USART_CR1_UE;
        USART1->PRESC = presc;
        USART1->BRR = brr;
        USART1->CR1 |= USART_CR1_UE;
        uart_baud = baud;
    }
    uart_exit_critical(primask);

    return 0;
}

uint32_t uart_get_baud(void)
{
    return uart_baud;
}

int uart_set_flow_control(uint8_t mode)
{
    uint32_t primask;

    if ((mode != UART_FLOW_NONE) && (mode != UART_FLOW_XON_XOFF))
        return -1;

    primask = uart_enter_critical();
    uart_flow_mode = mode;
    uart_tx_ctrl_head = 0U;
    uart_tx_ctrl_tail = 0U;
    uart_tx_ctrl_count = 0U;
    uart_tx_paused = 0U;
    uart_rx_xoff_sent = 0U;
    uart_tx_kick_locked();
    uart_exit_critical(primask);

    return 0;
}

uint8_t uart_get_flow_control(void)
{
    return uart_flow_mode;
}

uint16_t uart_write(const uint8_t *data, uint16_t len)
{
    uint16_t written;
    uint32_t primask;

    if ((data == NULL) || (len == 0U))
        return 0U;

    primask = uart_enter_critical();
    written = uart_ring_write(&uart_tx_ring, data, len);
    if (uart_ring_free(&uart_tx_ring) < UART_TX_FLOW_THRESHOLD)
        uart_tx_low = 1U;
    if (written > 0U)
        uart_tx_kick_locked();
    uart_exit_critical(primask);

    return written;
}

uint16_t uart_read(uint8_t *data, uint16_t len)
{
    uint16_t read;
    uint32_t primask;

    if ((data == NULL) || (len == 0U))
        return 0U;

    primask = uart_enter_critical();
    read = uart_ring_read(&uart_rx_ring, data, len);
    if ((read > 0U) &&
        (uart_flow_mode == UART_FLOW_XON_XOFF) &&
        (uart_rx_xoff_sent != 0U) &&
        (uart_ring_available(&uart_rx_ring) <= UART_RX_XON_THRESHOLD))
    {
        if (uart_ctrl_push_locked(UART_XON_BYTE) != 0U)
        {
            uart_rx_xoff_sent = 0U;
            uart_tx_kick_locked();
        }
    }
    uart_exit_critical(primask);

    return read;
}

uint16_t uart_rx_available(void)
{
    return uart_ring_available(&uart_rx_ring);
}

uint16_t uart_tx_free(void)
{
    return uart_ring_free(&uart_tx_ring);
}

void uart_flush(void)
{
    uint32_t primask = uart_enter_critical();

    /*
     * [Phase 30] Bump the RX generation and drop any byte already latched in
     * the receiver. The USB ISR (priority 5) calls this on reconfiguration
     * and can preempt USART1_IRQHandler (priority 6); the generation check
     * in the ISR discards a byte it had read before the flush.
     */
    uart_rx_gen++;
    uart_ring_reset(&uart_rx_ring);
    uart_ring_reset(&uart_tx_ring);
    uart_tx_low = 0U;
    uart_tx_ctrl_head = 0U;
    uart_tx_ctrl_tail = 0U;
    uart_tx_ctrl_count = 0U;
    uart_tx_paused = 0U;
    uart_rx_xoff_sent = 0U;

    if (uart_initialized != 0U)
    {
        if ((USART1->ISR & USART_ISR_RXNE) != 0U)
            (void)USART1->RDR;
        USART1->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF |
                      USART_ICR_PECF;
    }

    uart_exit_critical(primask);
}

uint32_t uart_rx_drop_count(void)
{
    return uart_ring_drops(&uart_rx_ring);
}

uint32_t uart_tx_drop_count(void)
{
    return uart_ring_drops(&uart_tx_ring);
}

uint32_t uart_error_count(void)
{
    return uart_errors;
}

volatile uint32_t uart_rx_drop_count_mon;
volatile uint32_t uart_tx_drop_count_mon;
volatile uint32_t uart_error_count_mon;

void uart_monitor(void)
{
    uart_rx_drop_count_mon = uart_rx_drop_count();
    uart_tx_drop_count_mon = uart_tx_drop_count();
    uart_error_count_mon = uart_error_count();
}

void USART1_IRQHandler(void)
{
    uint32_t isr = USART1->ISR;

    if ((isr & USART_ISR_RXNE) != 0U)
    {
        uint32_t gen = uart_rx_gen;
        uint8_t queued = 0U;
        uint32_t primask;

        /*
         * [Phase 30] The USB ISR (priority 5) can preempt this ISR and calls
         * uart_write()/uart_flush() on the same rings. Keep the ring update
         * atomic with respect to it; otherwise a concurrent count update is
         * lost and a flush can reset the indices mid-write. Re-check RXNE
         * and the generation under the critical section: a flush that ran
         * between the entry snapshot above and this point may already have
         * consumed RDR, and reading RDR again would enqueue a stale byte.
         */
        primask = uart_enter_critical();
        /* FIFO mode: drain every byte available in the 8-byte RX FIFO. One
         * ORE then requires the ISR to be delayed for ~8 byte times. */
        while ((gen == uart_rx_gen) &&
               ((USART1->ISR & USART_ISR_RXNE) != 0U))
        {
            uint8_t byte = (uint8_t)USART1->RDR;
            uint8_t consumed = 0U;

            if (uart_flow_mode == UART_FLOW_XON_XOFF)
            {
                if (byte == UART_XOFF_BYTE)
                {
                    uart_tx_paused = 1U;
                    USART1->CR1 &= ~USART_CR1_TXEIE;
                    consumed = 1U;
                }
                else if (byte == UART_XON_BYTE)
                {
                    uart_tx_paused = 0U;
                    uart_tx_kick_locked();
                    consumed = 1U;
                }
            }

            if (consumed == 0U)
            {
                (void)uart_ring_write(&uart_rx_ring, &byte, 1U);
                queued = 1U;

                if ((uart_flow_mode == UART_FLOW_XON_XOFF) &&
                    (uart_rx_xoff_sent == 0U) &&
                    (uart_ring_available(&uart_rx_ring) >=
                     UART_RX_XOFF_THRESHOLD))
                {
                    if (uart_ctrl_push_locked(UART_XOFF_BYTE) != 0U)
                    {
                        uart_rx_xoff_sent = 1U;
                        uart_tx_kick_locked();
                    }
                }
            }
        }
        uart_exit_critical(primask);

        if (queued != 0U)
            uart_bridge_rx_isr();
    }

    if ((isr & USART_ISR_TXE) != 0U)
    {
        uint8_t byte = 0U;
        uint16_t read = 0U;
        uint8_t notify = 0U;
        uint32_t primask;

        /*
         * Same reason: if the USB ISR queued a byte after this ISR saw the
         * ring empty but before TXEIE was cleared, the byte would stay in the
         * ring with the interrupt disabled and never be transmitted.
         */
        primask = uart_enter_critical();
        if (uart_tx_paused != 0U)
        {
            USART1->CR1 &= ~USART_CR1_TXEIE;
        }
        else
        {
            read = uart_ctrl_pop_locked(&byte);
            if (read == 0U)
                read = uart_ring_read(&uart_tx_ring, &byte, 1U);
            if (read != 0U)
                USART1->TDR = byte;
            else
                USART1->CR1 &= ~USART_CR1_TXEIE;
        }

        /* Resume the parked USB OUT endpoint once space reaches two packets
         * (UART_TX_FLOW_THRESHOLD, 128 B). */
        if ((uart_tx_low != 0U) &&
            (uart_ring_free(&uart_tx_ring) >= UART_TX_FLOW_THRESHOLD))
        {
            uart_tx_low = 0U;
            notify = 1U;
        }
        uart_exit_critical(primask);

        if (notify != 0U)
            uart_bridge_tx_space_isr();
    }

    if ((isr & (USART_ISR_ORE | USART_ISR_FE | USART_ISR_NE |
                USART_ISR_PE)) != 0U)
    {
        /* G4 USART: clear the error flags through ICR. */
        USART1->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF |
                      USART_ICR_PECF;
        uart_errors++;
    }
}
