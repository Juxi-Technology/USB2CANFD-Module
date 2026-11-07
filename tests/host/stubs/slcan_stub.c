/*
 * Host-side stubs for the CAN/USB/RTOS dependencies of App/slcan.c.
 *
 * The regression test compiles the real slcan.c against these stubs, so the
 * command parser (hex tables, DLC tables, length checks, Y range check) is
 * exercised exactly as on target. The stubs only record calls; they do not
 * emulate CAN hardware.
 */
#include <stdlib.h>
#include <string.h>

#include "slcan.h"
#include "can.h"
#include "usbd_cdc_if.h"
#include "error.h"

osMemoryPoolId_t can_tx_msg_MemPool = (void *)1;

#define STUB_MAX_TX_FRAMES 4096
#define STUB_USB_BUF_SIZE 4096

can_tx_msg_t stub_tx_frames[STUB_MAX_TX_FRAMES];
int stub_tx_count;

uint8_t stub_usb_bytes[STUB_USB_BUF_SIZE];
size_t stub_usb_len;
/* [Phase 20] reason passed to the most recent cdc_transmit_ex(). */
int stub_cdc_last_reason = -1;
/* [Phase 22] Force osMemoryPoolAlloc() to fail (CAN TX pool exhausted). */
int stub_alloc_fail;

enum can_bus_state stub_bus_state = ON_BUS;

int stub_can_enable_calls;
int stub_can_disable_calls;
int stub_set_std_filter_calls;
int stub_set_ext_filter_calls;
int stub_set_silent_calls;
int stub_set_autoretransmit_calls;
uint8_t stub_last_silent;
uint8_t stub_last_autoretransmit;

int stub_set_bitrate_calls;
enum can_bitrate stub_last_bitrate;
int stub_set_bitrate2_calls;
uint8_t stub_last_bitrate2_seg1, stub_last_bitrate2_seg2;
int stub_set_bitrate3_calls;
uint8_t stub_last_bitrate3_div, stub_last_bitrate3_seg1, stub_last_bitrate3_seg2;

int stub_set_data_bitrate_calls;
enum can_data_bitrate stub_last_data_bitrate;
int stub_set_data_bitrate2_calls;
uint8_t stub_last_data_bitrate2_seg1, stub_last_data_bitrate2_seg2;
int stub_set_data_bitrate3_calls;
uint8_t stub_last_data_bitrate3_div, stub_last_data_bitrate3_seg1,
    stub_last_data_bitrate3_seg2;

void stub_reset(void)
{
    memset(stub_tx_frames, 0, sizeof(stub_tx_frames));
    stub_tx_count = 0;
    memset(stub_usb_bytes, 0, sizeof(stub_usb_bytes));
    stub_usb_len = 0;
    stub_cdc_last_reason = -1;
    stub_alloc_fail = 0;
    stub_bus_state = ON_BUS;
    stub_can_enable_calls = 0;
    stub_can_disable_calls = 0;
    stub_set_std_filter_calls = 0;
    stub_set_ext_filter_calls = 0;
    stub_set_silent_calls = 0;
    stub_set_autoretransmit_calls = 0;
    stub_last_silent = 0xFFU;
    stub_last_autoretransmit = 0xFFU;
    stub_set_bitrate_calls = 0;
    stub_last_bitrate = CAN_BITRATE_INVALID;
    stub_set_bitrate2_calls = 0;
    stub_last_bitrate2_seg1 = 0xFFU;
    stub_last_bitrate2_seg2 = 0xFFU;
    stub_set_bitrate3_calls = 0;
    stub_last_bitrate3_div = 0xFFU;
    stub_last_bitrate3_seg1 = 0xFFU;
    stub_last_bitrate3_seg2 = 0xFFU;
    stub_set_data_bitrate_calls = 0;
    stub_last_data_bitrate = CAN_DATA_BITRATE_INVALID;
    stub_set_data_bitrate2_calls = 0;
    stub_last_data_bitrate2_seg1 = 0xFFU;
    stub_last_data_bitrate2_seg2 = 0xFFU;
    stub_set_data_bitrate3_calls = 0;
    stub_last_data_bitrate3_div = 0xFFU;
    stub_last_data_bitrate3_seg1 = 0xFFU;
    stub_last_data_bitrate3_seg2 = 0xFFU;
}

void *osMemoryPoolAlloc(osMemoryPoolId_t mp_id, uint32_t timeout)
{
    (void)mp_id;
    (void)timeout;

    /* [Phase 22] Simulate an exhausted CAN TX pool / failed can_init(). */
    if (stub_alloc_fail)
        return NULL;

    return calloc(1U, sizeof(can_tx_msg_t));
}

int32_t osMemoryPoolFree(osMemoryPoolId_t mp_id, void *block)
{
    (void)mp_id;
    free(block);
    return 0;
}

int32_t can_tx(can_tx_msg_t *tx_msg)
{
    if (tx_msg == NULL)
        return SLCAN_ERROR;

    if (stub_tx_count < STUB_MAX_TX_FRAMES)
        stub_tx_frames[stub_tx_count++] = *tx_msg;

    free(tx_msg);
    return SLCAN_OK_NOT_RESPONSE;
}

int cdc_transmit(uint8_t *buf, uint16_t len)
{
    if ((buf == NULL) || (len == 0U))
        return 0;
    if (stub_usb_len + len > sizeof(stub_usb_bytes))
        return 0;

    memcpy(&stub_usb_bytes[stub_usb_len], buf, len);
    stub_usb_len += len;
    return 1;
}

int cdc_transmit_ex(uint8_t *buf, uint16_t len, usb_tx_reason_t reason)
{
    if ((uint32_t)reason < (uint32_t)USB_TX_REASON_COUNT)
        stub_cdc_last_reason = (int)reason;

    return cdc_transmit(buf, len);
}

int32_t can_enable(void)
{
    stub_can_enable_calls++;
    stub_bus_state = ON_BUS;
    return 0;
}

void can_disable(void)
{
    stub_can_disable_calls++;
    stub_bus_state = OFF_BUS;
}

enum can_bus_state can_is_enable(void)
{
    return stub_bus_state;
}

void can_set_bitrate(enum can_bitrate bitrate)
{
    stub_set_bitrate_calls++;
    stub_last_bitrate = bitrate;
}

int32_t can_set_bitrate2(uint8_t seg1, uint8_t seg2)
{
    stub_set_bitrate2_calls++;
    stub_last_bitrate2_seg1 = seg1;
    stub_last_bitrate2_seg2 = seg2;
    return 0;
}

int32_t can_set_bitrate3(uint8_t div, uint8_t seg1, uint8_t seg2)
{
    stub_set_bitrate3_calls++;
    stub_last_bitrate3_div = div;
    stub_last_bitrate3_seg1 = seg1;
    stub_last_bitrate3_seg2 = seg2;
    return 0;
}

void can_set_data_bitrate(enum can_data_bitrate bitrate)
{
    stub_set_data_bitrate_calls++;
    stub_last_data_bitrate = bitrate;
}

int32_t can_set_data_bitrate2(uint8_t seg1, uint8_t seg2)
{
    stub_set_data_bitrate2_calls++;
    stub_last_data_bitrate2_seg1 = seg1;
    stub_last_data_bitrate2_seg2 = seg2;
    return 0;
}

int32_t can_set_data_bitrate3(uint8_t div, uint8_t seg1, uint8_t seg2)
{
    stub_set_data_bitrate3_calls++;
    stub_last_data_bitrate3_div = div;
    stub_last_data_bitrate3_seg1 = seg1;
    stub_last_data_bitrate3_seg2 = seg2;
    return 0;
}

void can_set_silent(uint8_t silent)
{
    stub_set_silent_calls++;
    stub_last_silent = silent;
}

void can_set_autoretransmit(uint8_t autoretransmit)
{
    stub_set_autoretransmit_calls++;
    stub_last_autoretransmit = autoretransmit;
}

void can_set_std_filter(uint16_t id, uint16_t mask)
{
    (void)id;
    (void)mask;
    stub_set_std_filter_calls++;
}

void can_set_ext_filter(uint32_t id, uint32_t mask)
{
    (void)id;
    (void)mask;
    stub_set_ext_filter_calls++;
}

uint32_t error_reg(void)
{
    return 0U;
}
