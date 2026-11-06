/* Host-side stand-in for USB_Device/App/usbd_cdc_if.h: only cdc_transmit(). */
#ifndef JUXI_HOST_STUB_USBD_CDC_IF_H
#define JUXI_HOST_STUB_USBD_CDC_IF_H

#include <stdint.h>

/* Keep in sync with firmware/Source/USB_Device/App/usbd_cdc_if.h. */
typedef enum
{
  USB_TX_REASON_OTHER = 0,
  USB_TX_REASON_RX_ASCII,
  USB_TX_REASON_RX_BIN,
  USB_TX_REASON_ACK_BEL,
  USB_TX_REASON_TX_DONE,
  USB_TX_REASON_STATS,
  USB_TX_REASON_ERROR_EVT,
  USB_TX_REASON_CMD_RESP,
  USB_TX_REASON_BULK_RESP,
  USB_TX_REASON_COUNT
} usb_tx_reason_t;

int cdc_transmit(uint8_t *buf, uint16_t len);
int cdc_transmit_ex(uint8_t *buf, uint16_t len, usb_tx_reason_t reason);

/* Reason recorded by the most recent cdc_transmit_ex() call, or -1. */
extern int stub_cdc_last_reason;

#endif /* JUXI_HOST_STUB_USBD_CDC_IF_H */
