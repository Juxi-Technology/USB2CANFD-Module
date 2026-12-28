//
// usbd_cdc_composite: dual CDC ACM class (SLCAN + USB-UART passthrough)
//

#include "main.h"

#include <string.h>

#include "usbd_core.h"
#include "usbd_ioreq.h"
#include "usbd_cdc.h"
#include "usbd_cdc_if.h"
#include "usbd_cdc_composite.h"
#include "usbd_cdc_composite_desc.h"
#include "uart.h"

/*
 * Endpoint allocation (dev_endpoints = 8):
 *   SLCAN  : 0x81 data IN, 0x01 data OUT, 0x82 cmd IN
 *   UART   : 0x84 data IN, 0x02 data OUT, 0x83 cmd IN
 * The USB core passes the endpoint *number* (address & 0x0F) to DataIn/
 * DataOut, so the dispatch below uses 1/2 for SLCAN and 3/4 for UART.
 *
 * Note: the USB FS EP_TYPE field is per endpoint number and shared by both
 * directions. EP2 is shared with SLCAN's command IN (0x82) and ends up BULK
 * because both functions' command IN endpoints are unused. Reallocate the
 * endpoints before using any command IN endpoint for notifications.
 */
#define CDC2_CMD_EP 0x83U
#define CDC2_IN_EP 0x84U
#define CDC2_OUT_EP 0x02U
#define CDC2_CMD_PACKET_SIZE 8U
#define CDC2_DATA_PACKET_SIZE 64U
/*
 * [Phase 30 复核] Arm the OUT endpoint only when the TX ring can take two
 * packets: one for the transfer being armed and one as headroom for a
 * packet the core's CLEAR_FEATURE VALID window may admit before the class
 * can program NAK. Without the headroom, that packet is truncated by
 * uart_ring_write when the ring is nearly full.
 */
#define CDC2_OUT_ARM_FREE (2U * CDC2_DATA_PACKET_SIZE)
#define CDC2_LINE_CODING_SIZE 7U

/* The UART TX flow latch and the CDC2 arm threshold must stay equal, or the
 * USART ISR can wake the bridge while the poll still refuses to arm. */
_Static_assert(UART_TX_FLOW_THRESHOLD == CDC2_OUT_ARM_FREE,
               "CDC2 OUT arm threshold must match the UART TX flow threshold");

typedef struct
{
    /*
     * [Phase 30] The HAL copies the SIE-received count (up to the 64 B EP0
     * max packet) into this buffer even when SET_LINE_CODING declared
     * wLength=7, so it must be a full EP0 packet, not 7 bytes.
     */
    uint8_t ctl_buf[CDC2_DATA_PACKET_SIZE];
    /*
     * Logical length is 7; the trailing byte absorbs the HAL's 16-bit PMA
     * copy, which reads one pad byte for odd transfer lengths.
     */
    uint8_t line_coding[CDC2_LINE_CODING_SIZE + 1U];
    uint8_t out_buf[CDC2_DATA_PACKET_SIZE];
    uint8_t in_buf[CDC2_DATA_PACKET_SIZE];
    uint8_t CmdOpCode;
    uint8_t CmdLength;
    volatile uint32_t TxState;
} usbd_cdc2_ctx_t;

extern USBD_HandleTypeDef hUsbDeviceFS;

static usbd_cdc2_ctx_t cdc2;
static USBD_CDC_HandleTypeDef *cdc0_handle;
static volatile uint8_t cdc2_configured;
static volatile uint8_t cdc2_ep0_target; /* 0 = SLCAN, 1 = UART */
/* [Phase 30 复核] Incremented on every CDC2 configuration; the bridge task
 * uses it to discard a held chunk from a previous USB session. */
static volatile uint8_t cdc2_session;
/* OUT endpoint deliberately left unarmed until the UART TX ring has space. */
static volatile uint8_t cdc2_out_parked;
/*
 * [Phase 30] Static discard buffer used only when a CLEAR_FEATURE finds the
 * SLCAN OUT endpoint with a NULL RxBuffer (RX pool exhausted). Arming it
 * prevents a packet racing the request from reaching the class with NULL.
 */
static uint8_t cdc0_discard_buf[CDC_DATA_FS_MAX_PACKET_SIZE];

/*
 * [Phase 30 复核] Exposed so CDC_Receive_FS() can recognize a packet that
 * landed in the discard buffer and drop it instead of queueing a buffer
 * that does not belong to the RX message pool (and may be reused by a
 * second CLEAR_FEATURE before the consumer runs).
 */
uint8_t *usbd_cdc_discard_buffer(void)
{
    return cdc0_discard_buf;
}

uint8_t usbd_cdc2_session(void)
{
    return cdc2_session;
}

/* [Phase 30] The bridge task overrides this hook to wake on IN completion. */
__attribute__((weak)) void uart_bridge_tx_idle_isr(void)
{
}

static void cdc0_select(USBD_HandleTypeDef *pdev)
{
    pdev->pClassData = cdc0_handle;
    pdev->pUserData = &USBD_Interface_fops_FS;
}

/*
 * [Phase 30] Restore the NAK state on an OUT endpoint after the core's
 * unconditional CLEAR_FEATURE handling (USB_EPClearStall sets RX VALID
 * without arming a transfer).
 */
static void usbd_out_set_nak(USBD_HandleTypeDef *pdev, uint8_t ep_addr)
{
    PCD_HandleTypeDef *hpcd = (PCD_HandleTypeDef *)pdev->pData;

    PCD_SET_EP_RX_STATUS(hpcd->Instance,
                         (uint32_t)(ep_addr & 0x7FU), USB_EP_RX_NAK);
}

/* Endpoint register: CTR_TX/CTR_RX show a completion not yet handled. */
static uint16_t usbd_epr(USBD_HandleTypeDef *pdev, uint8_t ep_addr)
{
    PCD_HandleTypeDef *hpcd = (PCD_HandleTypeDef *)pdev->pData;

    return PCD_GET_ENDPOINT(hpcd->Instance, (uint32_t)(ep_addr & 0x7FU));
}

static void usbd_out_clear_ctr_rx(USBD_HandleTypeDef *pdev, uint8_t ep_addr)
{
    PCD_HandleTypeDef *hpcd = (PCD_HandleTypeDef *)pdev->pData;

    PCD_CLEAR_RX_EP_CTR(hpcd->Instance, (uint32_t)(ep_addr & 0x7FU));
}

/*
 * [Phase 30 复核] Reset the HAL's OUT bookkeeping without programming RX
 * VALID. PrepareReceive() would briefly validate the endpoint, and a packet
 * admitted in that window can exceed the ring space just checked. The SIE
 * writes to the endpoint's fixed PMA address, so resetting xfer_buff and the
 * counts is enough for a later CLEAR_FEATURE admitted packet to be copied
 * into out_buf with its own length.
 */
static void usbd_out_reset_rx_state(USBD_HandleTypeDef *pdev,
                                    uint8_t ep_addr, uint8_t *buf)
{
    PCD_HandleTypeDef *hpcd = (PCD_HandleTypeDef *)pdev->pData;

    hpcd->OUT_ep[ep_addr & 0x0FU].xfer_buff = buf;
    hpcd->OUT_ep[ep_addr & 0x0FU].xfer_len = 0U;
    hpcd->OUT_ep[ep_addr & 0x0FU].xfer_count = 0U;
}

static uint8_t cdc2_init(USBD_HandleTypeDef *pdev, uint8_t cfgidx)
{
    (void)cfgidx;

    memset(&cdc2, 0, sizeof(cdc2));
    cdc2.CmdOpCode = 0xFFU;
    /* 115200 8N1, little-endian dwDTERate. */
    cdc2.line_coding[0] = 0x00U;
    cdc2.line_coding[1] = 0xC2U;
    cdc2.line_coding[2] = 0x01U;
    cdc2.line_coding[3] = 0x00U;
    cdc2.line_coding[4] = 0x00U;
    cdc2.line_coding[5] = 0x00U;
    cdc2.line_coding[6] = 0x08U;

    (void)USBD_LL_OpenEP(pdev, CDC2_IN_EP, USBD_EP_TYPE_BULK,
                         CDC2_DATA_PACKET_SIZE);
    pdev->ep_in[CDC2_IN_EP & 0x0FU].is_used = 1U;

    (void)USBD_LL_OpenEP(pdev, CDC2_OUT_EP, USBD_EP_TYPE_BULK,
                         CDC2_DATA_PACKET_SIZE);
    pdev->ep_out[CDC2_OUT_EP & 0x0FU].is_used = 1U;

    (void)USBD_LL_OpenEP(pdev, CDC2_CMD_EP, USBD_EP_TYPE_INTR,
                         CDC2_CMD_PACKET_SIZE);
    pdev->ep_in[CDC2_CMD_EP & 0x0FU].is_used = 1U;
    pdev->ep_in[CDC2_CMD_EP & 0x0FU].bInterval = 0x10U;

    (void)USBD_LL_PrepareReceive(pdev, CDC2_OUT_EP, cdc2.out_buf,
                                 CDC2_DATA_PACKET_SIZE);

    /* Do not carry UART bytes across USB sessions. */
    uart_flush();
    (void)uart_set_baud(115200U);
    (void)uart_set_flow_control(UART_FLOW_NONE);
    cdc2_out_parked = 0U;
    cdc2_session++;
    cdc2_configured = 1U;
    return (uint8_t)USBD_OK;
}

static uint8_t cdc2_deinit(USBD_HandleTypeDef *pdev, uint8_t cfgidx)
{
    (void)cfgidx;

    cdc2_configured = 0U;
    cdc2.TxState = 0U;
    cdc2_out_parked = 0U;
    uart_flush();

    /* Drop a pending OUT completion so it cannot deliver an old-session
     * packet to the UART after this configuration is gone. */
    {
        PCD_HandleTypeDef *hpcd = (PCD_HandleTypeDef *)pdev->pData;
        if (hpcd != NULL)
            PCD_CLEAR_RX_EP_CTR(hpcd->Instance, CDC2_OUT_EP);
    }

    (void)USBD_LL_CloseEP(pdev, CDC2_IN_EP);
    pdev->ep_in[CDC2_IN_EP & 0x0FU].is_used = 0U;
    (void)USBD_LL_CloseEP(pdev, CDC2_OUT_EP);
    pdev->ep_out[CDC2_OUT_EP & 0x0FU].is_used = 0U;
    (void)USBD_LL_CloseEP(pdev, CDC2_CMD_EP);
    pdev->ep_in[CDC2_CMD_EP & 0x0FU].is_used = 0U;
    pdev->ep_in[CDC2_CMD_EP & 0x0FU].bInterval = 0U;

    return (uint8_t)USBD_OK;
}

static void cdc2_apply_line_coding(void)
{
    uint32_t baud = (uint32_t)cdc2.ctl_buf[0] |
                    ((uint32_t)cdc2.ctl_buf[1] << 8U) |
                    ((uint32_t)cdc2.ctl_buf[2] << 16U) |
                    ((uint32_t)cdc2.ctl_buf[3] << 24U);

    /* 只支持 8N1；其它行编码保持上次成功配置。 */
    if ((cdc2.ctl_buf[4] == 0U) && (cdc2.ctl_buf[5] == 0U) &&
        (cdc2.ctl_buf[6] == 8U) && (uart_set_baud(baud) == 0))
    {
        memcpy(cdc2.line_coding, cdc2.ctl_buf, CDC2_LINE_CODING_SIZE);
    }
}

static uint8_t cdc2_setup(USBD_HandleTypeDef *pdev,
                          USBD_SetupReqTypedef *req)
{
    static uint8_t alt = 0U;
    uint16_t status_info = 0U;

    switch (req->bmRequest & USB_REQ_TYPE_MASK)
    {
        case USB_REQ_TYPE_CLASS:
            switch (req->bRequest)
            {
                case CDC_SET_LINE_CODING:
                    if (((req->bmRequest & 0x80U) != 0U) ||
                        (req->wLength != CDC2_LINE_CODING_SIZE))
                    {
                        USBD_CtlError(pdev, req);
                        return (uint8_t)USBD_FAIL;
                    }
                    cdc2.CmdOpCode = CDC_SET_LINE_CODING;
                    cdc2.CmdLength = (uint8_t)req->wLength;
                    (void)USBD_CtlPrepareRx(pdev, cdc2.ctl_buf,
                                            req->wLength);
                    return (uint8_t)USBD_OK;

                case CDC_GET_LINE_CODING:
                {
                    uint16_t len;

                    if ((req->bmRequest & 0x80U) == 0U)
                    {
                        USBD_CtlError(pdev, req);
                        return (uint8_t)USBD_FAIL;
                    }
                    len = (req->wLength < CDC2_LINE_CODING_SIZE)
                              ? req->wLength
                              : CDC2_LINE_CODING_SIZE;
                    (void)USBD_CtlSendData(pdev, cdc2.line_coding, len);
                    return (uint8_t)USBD_OK;
                }

                case CDC_SET_CONTROL_LINE_STATE:
                case CDC_SEND_BREAK:
                    /* Both are defined with a zero-length data stage; a
                     * malformed wLength would otherwise leave the control
                     * transfer without a status stage. */
                    if (req->wLength != 0U)
                    {
                        USBD_CtlError(pdev, req);
                        return (uint8_t)USBD_FAIL;
                    }
                    return (uint8_t)USBD_OK;

                default:
                    USBD_CtlError(pdev, req);
                    return (uint8_t)USBD_FAIL;
            }

        case USB_REQ_TYPE_STANDARD:
            switch (req->bRequest)
            {
                case USB_REQ_GET_STATUS:
                    if (pdev->dev_state == USBD_STATE_CONFIGURED)
                    {
                        (void)USBD_CtlSendData(pdev,
                                               (uint8_t *)&status_info, 2U);
                        return (uint8_t)USBD_OK;
                    }
                    USBD_CtlError(pdev, req);
                    return (uint8_t)USBD_FAIL;

                case USB_REQ_GET_INTERFACE:
                    if (pdev->dev_state == USBD_STATE_CONFIGURED)
                    {
                        (void)USBD_CtlSendData(pdev, &alt, 1U);
                        return (uint8_t)USBD_OK;
                    }
                    USBD_CtlError(pdev, req);
                    return (uint8_t)USBD_FAIL;

                case USB_REQ_SET_INTERFACE:
                    if (pdev->dev_state != USBD_STATE_CONFIGURED)
                    {
                        USBD_CtlError(pdev, req);
                        return (uint8_t)USBD_FAIL;
                    }
                    return (uint8_t)USBD_OK;

                case USB_REQ_CLEAR_FEATURE:
                    return (uint8_t)USBD_OK;

                default:
                    USBD_CtlError(pdev, req);
                    return (uint8_t)USBD_FAIL;
            }

        default:
            USBD_CtlError(pdev, req);
            return (uint8_t)USBD_FAIL;
    }
}

static uint8_t cdc2_ep0_rx_ready(USBD_HandleTypeDef *pdev)
{
    (void)pdev;

    if ((cdc2.CmdOpCode == CDC_SET_LINE_CODING) &&
        (cdc2.CmdLength == CDC2_LINE_CODING_SIZE))
    {
        cdc2_apply_line_coding();
    }
    cdc2.CmdOpCode = 0xFFU;

    return (uint8_t)USBD_OK;
}

static uint8_t cdc2_data_out(USBD_HandleTypeDef *pdev, uint8_t epnum)
{
    uint32_t len;

    if (epnum != (CDC2_OUT_EP & 0x0FU))
        return (uint8_t)USBD_OK;

    len = USBD_LL_GetRxDataSize(pdev, epnum);
    if (len > CDC2_DATA_PACKET_SIZE)
        len = CDC2_DATA_PACKET_SIZE;

    /* ISR-safe: uart_write() only touches a PRIMASK-protected ring. */
    (void)uart_write(cdc2.out_buf, (uint16_t)len);

    /*
     * [Phase 30] NAK backpressure instead of dropping host bytes: only
     * re-arm the OUT endpoint when the UART TX ring can take two full
     * packets. While parked, the host's bulk-OUT transfer is NAKed and its
     * write() blocks; the USART ISR wakes the bridge task once the ring has
     * drained enough (uart_bridge_tx_space_isr -> usbd_cdc2_out_poll).
     * The second packet is headroom for a packet admitted by the core's
     * CLEAR_FEATURE VALID window before the class can program NAK.
     */
    if (USBD_LL_IsStallEP(pdev, CDC2_OUT_EP) != 0U)
    {
        /*
         * The host halted the endpoint while this packet was in flight.
         * Keep the STALL and reset only the HAL bookkeeping, so a packet
         * admitted by a later CLEAR_FEATURE reports its own length.
         */
        usbd_out_reset_rx_state(pdev, CDC2_OUT_EP, cdc2.out_buf);
        cdc2_out_parked = 1U;
    }
    else if (uart_tx_free() >= CDC2_OUT_ARM_FREE)
    {
        cdc2_out_parked = 0U;
        (void)USBD_LL_PrepareReceive(pdev, CDC2_OUT_EP, cdc2.out_buf,
                                     CDC2_DATA_PACKET_SIZE);
    }
    else
    {
        /*
         * Reset xfer_count before parking. CLEAR_FEATURE sets RX VALID
         * without resetting it, so a packet admitted before the class
         * recovery runs would report previous+new bytes and replay the
         * stale tail. Do not call PrepareReceive here: it would add another
         * VALID window before the NAK.
         */
        usbd_out_reset_rx_state(pdev, CDC2_OUT_EP, cdc2.out_buf);
        cdc2_out_parked = 1U;
        usbd_out_set_nak(pdev, CDC2_OUT_EP);
    }

    return (uint8_t)USBD_OK;
}

void usbd_cdc2_out_poll(void)
{
    uint32_t primask = __get_PRIMASK();

    __disable_irq();
    if ((cdc2_configured != 0U) && (cdc2_out_parked != 0U) &&
        (hUsbDeviceFS.dev_state == USBD_STATE_CONFIGURED) &&
        (USBD_LL_IsStallEP(&hUsbDeviceFS, CDC2_OUT_EP) == 0U) &&
        (uart_tx_free() >= CDC2_OUT_ARM_FREE))
    {
        /*
         * A pending CTR_RX means a packet already arrived (e.g. around a
         * CLEAR_FEATURE race); cdc2_data_out will consume it and manage the
         * endpoint. Re-arming here would overwrite that transfer.
         */
        if ((usbd_epr(&hUsbDeviceFS, CDC2_OUT_EP) & USB_EP_CTR_RX) == 0U)
        {
            cdc2_out_parked = 0U;
            (void)USBD_LL_PrepareReceive(&hUsbDeviceFS, CDC2_OUT_EP,
                                         cdc2.out_buf,
                                         CDC2_DATA_PACKET_SIZE);
        }
    }
    if (primask == 0U)
        __enable_irq();
}

static uint8_t cdc2_data_in(USBD_HandleTypeDef *pdev, uint8_t epnum)
{
    (void)pdev;

    if (epnum == (CDC2_IN_EP & 0x0FU))
    {
        cdc2.TxState = 0U;
        uart_bridge_tx_idle_isr();
    }

    return (uint8_t)USBD_OK;
}

uint8_t usbd_cdc2_ready(void)
{
    /*
     * [Phase 30 复核] Do not hand the bridge data while the bus is suspended
     * (dev_state != CONFIGURED) or the host has halted the IN endpoint: a
     * transmit now would either be delivered stale after resume or program
     * TX VALID and silently cancel the halt.
     */
    return ((cdc2_configured != 0U) &&
            (hUsbDeviceFS.dev_state == USBD_STATE_CONFIGURED) &&
            (cdc2.TxState == 0U) &&
            (USBD_LL_IsStallEP(&hUsbDeviceFS, CDC2_IN_EP) == 0U)) ? 1U : 0U;
}

uint16_t usbd_cdc2_write(const uint8_t *data, uint16_t len, uint8_t session)
{
    uint32_t primask;
    uint16_t n;

    if ((data == NULL) || (len == 0U))
        return 0U;
    /*
     * [Phase 30 复核] Cap at 63 B: a transfer that is an exact multiple of
     * the 64 B bulk max-packet does not terminate the host's IN URB (it
     * waits for a short packet or ZLP). The bridge already reads 63 B, but
     * the API must not depend on its caller for this.
     */
    if (len >= CDC2_DATA_PACKET_SIZE)
        len = CDC2_DATA_PACKET_SIZE - 1U;

    primask = __get_PRIMASK();
    __disable_irq();
    if ((cdc2_configured == 0U) ||
        (cdc2_session != session) ||
        (hUsbDeviceFS.dev_state != USBD_STATE_CONFIGURED) ||
        (cdc2.TxState != 0U) ||
        (USBD_LL_IsStallEP(&hUsbDeviceFS, CDC2_IN_EP) != 0U))
    {
        if (primask == 0U)
            __enable_irq();
        return 0U;
    }

    memcpy(cdc2.in_buf, data, len);
    cdc2.TxState = 1U;
    n = len;
    (void)USBD_LL_Transmit(&hUsbDeviceFS, CDC2_IN_EP, cdc2.in_buf, n);

    if (primask == 0U)
        __enable_irq();

    return n;
}

/* ---- composite class: route to the two CDC functions ---- */

/*
 * [Phase 30 复核] HAL_PCD_EP_Open() does not reset IN_ep/OUT_ep[].is_stall
 * and neither does a USB bus reset. USB 2.0 clears endpoint halt state on
 * reset, so start every configuration un-halted; otherwise a HALT left over
 * from the previous session would make the USBD_LL_IsStallEP guards in the
 * transfer paths drop everything until the host issues CLEAR_FEATURE.
 */
static void composite_clear_stalls(USBD_HandleTypeDef *pdev)
{
    (void)USBD_LL_ClearStallEP(pdev, CDC_IN_EP);
    (void)USBD_LL_ClearStallEP(pdev, CDC_OUT_EP);
    (void)USBD_LL_ClearStallEP(pdev, CDC2_IN_EP);
    (void)USBD_LL_ClearStallEP(pdev, CDC2_OUT_EP);
}

static uint8_t composite_init(USBD_HandleTypeDef *pdev, uint8_t cfgidx)
{
    cdc0_handle = NULL;
    cdc2_ep0_target = 0U;

    if (USBD_CDC_RegisterInterface(pdev, &USBD_Interface_fops_FS) !=
        (uint8_t)USBD_OK)
        return (uint8_t)USBD_FAIL;

    if (USBD_CDC.Init(pdev, cfgidx) != (uint8_t)USBD_OK)
        return (uint8_t)USBD_FAIL;

    cdc0_handle = (USBD_CDC_HandleTypeDef *)pdev->pClassData;
    if (cdc0_handle == NULL)
        return (uint8_t)USBD_FAIL;

    if (cdc2_init(pdev, cfgidx) != (uint8_t)USBD_OK)
        return (uint8_t)USBD_FAIL;

    composite_clear_stalls(pdev);
    return (uint8_t)USBD_OK;
}

static uint8_t composite_deinit(USBD_HandleTypeDef *pdev, uint8_t cfgidx)
{
    cdc0_select(pdev);
    (void)USBD_CDC.DeInit(pdev, cfgidx);
    cdc0_handle = NULL;

    return cdc2_deinit(pdev, cfgidx);
}

static uint8_t composite_setup(USBD_HandleTypeDef *pdev,
                               USBD_SetupReqTypedef *req)
{
    uint8_t itf = LOBYTE(req->wIndex);

    /*
     * [Phase 30] USBD_StdEPReq forwards standard CLEAR_FEATURE to the class
     * after it has already cleared the endpoint stall and armed the status
     * stage; wIndex is then an endpoint address, not an interface number.
     * USB_EPClearStall also discards a packet armed on that endpoint (IN) or
     * re-arms it as VALID (OUT), so the class-side transfer state has to be
     * resynchronized here instead of only ACKing the request.
     */
    if ((req->bmRequest & USB_REQ_RECIPIENT_MASK) ==
        USB_REQ_RECIPIENT_ENDPOINT)
    {
        uint8_t ep = LOBYTE(req->wIndex);
        uint8_t epnum = (uint8_t)(ep & 0x0FU);

        if ((req->bmRequest & USB_REQ_TYPE_MASK) != USB_REQ_TYPE_STANDARD)
        {
            USBD_CtlError(pdev, req);
            return (uint8_t)USBD_FAIL;
        }

        if ((ep & 0x80U) != 0U)
        {
            /*
             * If a transfer completion is already pending, USBD_CDC_DataIn /
             * cdc2_data_in will update the state and release the lock. Do not
             * clear it here, or a late completion could be mistaken for the
             * next transfer and release/notify twice.
             */
            if ((usbd_epr(pdev, ep) & USB_EP_CTR_TX) != 0U)
                return (uint8_t)USBD_OK;

            if (epnum == (CDC2_IN_EP & 0x0FU))
            {
                /* The armed packet was discarded: let the bridge resend. */
                cdc2.TxState = 0U;
                uart_bridge_tx_idle_isr();
            }
            else if (epnum == (CDC_IN_EP & 0x0FU))
            {
                /* SLCAN: release the tx lock whose completion will not come. */
                if ((cdc0_handle != NULL) && (cdc0_handle->TxState != 0U))
                {
                    cdc0_handle->TxState = 0U;
                    if (USBD_Interface_fops_FS.TransmitCplt != NULL)
                    {
                        (void)USBD_Interface_fops_FS.TransmitCplt(
                            cdc0_handle->TxBuffer, &cdc0_handle->TxLength,
                            (uint8_t)(CDC_IN_EP & 0x0FU));
                    }
                }
            }
        }
        else if (epnum == (CDC_OUT_EP & 0x0FU))
        {
            /*
             * SLCAN: ClearStall armed the endpoint. With a valid RxBuffer and
             * no pending completion, re-arm it. With a NULL buffer (RX pool
             * exhausted) arm a static discard buffer for one packet so a
             * transfer racing the request cannot reach the class with NULL;
             * CDC_Receive_FS will park the endpoint again afterwards.
             */
            if (cdc0_handle == NULL)
            {
                usbd_out_set_nak(pdev, ep);
            }
            else if (cdc0_handle->RxBuffer == NULL)
            {
                if ((usbd_epr(pdev, ep) & USB_EP_CTR_RX) != 0U)
                    usbd_out_clear_ctr_rx(pdev, ep);
                /*
                 * The class parked this endpoint because the RX pool is
                 * exhausted. Arm a static discard buffer for one packet so a
                 * transfer racing the CLEAR_FEATURE cannot be delivered with
                 * a NULL RxBuffer; CDC_Receive_FS will park it again.
                 */
                (void)USBD_CDC_SetRxBuffer(pdev, cdc0_discard_buf);
                (void)USBD_LL_PrepareReceive(pdev, CDC_OUT_EP,
                                             cdc0_discard_buf,
                                             CDC_DATA_FS_OUT_PACKET_SIZE);
            }
            else if ((usbd_epr(pdev, ep) & USB_EP_CTR_RX) == 0U)
            {
                (void)USBD_LL_PrepareReceive(pdev, CDC_OUT_EP,
                                             cdc0_handle->RxBuffer,
                                             CDC_DATA_FS_OUT_PACKET_SIZE);
            }
        }
        else if (epnum == (CDC2_OUT_EP & 0x0FU))
        {
            /*
             * A pending packet is processed by cdc2_data_out. Every path
             * that parks this endpoint now resets the HAL xfer_count first,
             * so the pending DataOut reports only this packet's length.
             */
            if ((usbd_epr(pdev, ep) & USB_EP_CTR_RX) != 0U)
                return (uint8_t)USBD_OK;

            /*
             * [Phase 30 复核] USB_EPClearStall() already left RX VALID
             * without resetting the HAL xfer_count. Arm only when there is
             * room for two packets; otherwise reset the bookkeeping and
             * NAK. Do not call PrepareReceive in the NAK path: it would
             * add a second VALID window with less than one packet of
             * headroom.
             */
            if (uart_tx_free() >= CDC2_OUT_ARM_FREE)
            {
                cdc2_out_parked = 0U;
                (void)USBD_LL_PrepareReceive(pdev, CDC2_OUT_EP,
                                             cdc2.out_buf,
                                             CDC2_DATA_PACKET_SIZE);
            }
            else
            {
                usbd_out_reset_rx_state(pdev, CDC2_OUT_EP, cdc2.out_buf);
                cdc2_out_parked = 1U;
                usbd_out_set_nak(pdev, CDC2_OUT_EP);
            }
        }

        return (uint8_t)USBD_OK;
    }

    if (itf <= 1U)
    {
        cdc2_ep0_target = 0U;
        cdc0_select(pdev);
        return USBD_CDC.Setup(pdev, req);
    }

    if (itf <= 3U)
    {
        cdc2_ep0_target = 1U;
        return cdc2_setup(pdev, req);
    }

    USBD_CtlError(pdev, req);
    return (uint8_t)USBD_FAIL;
}

static uint8_t composite_ep0_rx_ready(USBD_HandleTypeDef *pdev)
{
    if (cdc2_ep0_target != 0U)
        return cdc2_ep0_rx_ready(pdev);

    cdc0_select(pdev);
    return USBD_CDC.EP0_RxReady(pdev);
}

static uint8_t composite_data_in(USBD_HandleTypeDef *pdev, uint8_t epnum)
{
    if ((epnum == (CDC_IN_EP & 0x0FU)) || (epnum == (CDC_CMD_EP & 0x0FU)))
    {
        cdc0_select(pdev);
        return USBD_CDC.DataIn(pdev, epnum);
    }

    if ((epnum == (CDC2_CMD_EP & 0x0FU)) ||
        (epnum == (CDC2_IN_EP & 0x0FU)))
        return cdc2_data_in(pdev, epnum);

    return (uint8_t)USBD_OK;
}

static uint8_t composite_data_out(USBD_HandleTypeDef *pdev, uint8_t epnum)
{
    if (epnum == (CDC_OUT_EP & 0x0FU))
    {
        cdc0_select(pdev);
        return USBD_CDC.DataOut(pdev, epnum);
    }

    if (epnum == (CDC2_OUT_EP & 0x0FU))
        return cdc2_data_out(pdev, epnum);

    return (uint8_t)USBD_OK;
}

static uint8_t *composite_get_fs_desc(uint16_t *length)
{
    *length = (uint16_t)sizeof(USBD_CDC_Composite_CfgFSDesc);
    return (uint8_t *)USBD_CDC_Composite_CfgFSDesc;
}

static uint8_t *composite_get_other_speed_desc(uint16_t *length)
{
    *length = (uint16_t)sizeof(USBD_CDC_Composite_OtherSpeedCfgDesc);
    return (uint8_t *)USBD_CDC_Composite_OtherSpeedCfgDesc;
}

static uint8_t *composite_get_device_qualifier(uint16_t *length)
{
    *length = (uint16_t)sizeof(USBD_CDC_Composite_DeviceQualifierDesc);
    return (uint8_t *)USBD_CDC_Composite_DeviceQualifierDesc;
}

USBD_ClassTypeDef USBD_CDC_Composite =
{
    .Init = composite_init,
    .DeInit = composite_deinit,
    .Setup = composite_setup,
    .EP0_TxSent = NULL,
    .EP0_RxReady = composite_ep0_rx_ready,
    .DataIn = composite_data_in,
    .DataOut = composite_data_out,
    .SOF = NULL,
    .IsoINIncomplete = NULL,
    .IsoOUTIncomplete = NULL,
    .GetHSConfigDescriptor = composite_get_fs_desc,
    .GetFSConfigDescriptor = composite_get_fs_desc,
    .GetOtherSpeedConfigDescriptor = composite_get_other_speed_desc,
    .GetDeviceQualifierDescriptor = composite_get_device_qualifier,
};
