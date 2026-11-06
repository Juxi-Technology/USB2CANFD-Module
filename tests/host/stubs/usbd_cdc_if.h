/* Host-side stand-in for USB_Device/App/usbd_cdc_if.h: only cdc_transmit(). */
#ifndef JUXI_HOST_STUB_USBD_CDC_IF_H
#define JUXI_HOST_STUB_USBD_CDC_IF_H

#include <stdint.h>

int cdc_transmit(uint8_t *buf, uint16_t len);

#endif /* JUXI_HOST_STUB_USBD_CDC_IF_H */
