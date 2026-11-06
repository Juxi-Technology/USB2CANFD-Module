/*
 * Host-side stand-in for firmware/Source/Bsp/can.h.
 *
 * Mirrors only the enums/types/prototypes App/slcan.c calls. Keep the enum
 * values in sync with the real Bsp/can.h; the regression test checks the
 * Y/S command ranges against them.
 */
#ifndef JUXI_HOST_STUB_CAN_H
#define JUXI_HOST_STUB_CAN_H

#include <stdint.h>

#include "main.h"

enum can_bitrate
{
    CAN_BITRATE_10K = 0,
    CAN_BITRATE_20K,
    CAN_BITRATE_50K,
    CAN_BITRATE_100K,
    CAN_BITRATE_125K,
    CAN_BITRATE_250K,
    CAN_BITRATE_500K,
    CAN_BITRATE_800K,
    CAN_BITRATE_1000K,
    CAN_BITRATE_83_3K,
    CAN_BITRATE_75K,
    CAN_BITRATE_62_5K,
    CAN_BITRATE_33_3K,
    CAN_BITRATE_5K,
    CAN_BITRATE_INVALID,
};

enum can_data_bitrate
{
    CAN_DATA_BITRATE_1M = 1,
    CAN_DATA_BITRATE_2M = 2,
    CAN_DATA_BITRATE_3M = 3,
    CAN_DATA_BITRATE_4M = 4,
    CAN_DATA_BITRATE_5M = 5,

    CAN_DATA_BITRATE_INVALID,
};

enum can_bus_state
{
    OFF_BUS,
    ON_BUS
};

#define TXQUEUE_DATALEN 64

typedef struct
{
    uint8_t data[TXQUEUE_DATALEN];
    FDCAN_TxHeaderTypeDef header;
} can_tx_msg_t;

extern osMemoryPoolId_t can_tx_msg_MemPool;

int32_t can_enable(void);
void can_disable(void);
enum can_bus_state can_is_enable(void);
void can_set_bitrate(enum can_bitrate bitrate);
int32_t can_set_bitrate2(uint8_t seg1, uint8_t seg2);
int32_t can_set_bitrate3(uint8_t div, uint8_t seg1, uint8_t seg2);
void can_set_data_bitrate(enum can_data_bitrate bitrate);
int32_t can_set_data_bitrate2(uint8_t seg1, uint8_t seg2);
int32_t can_set_data_bitrate3(uint8_t div, uint8_t seg1, uint8_t seg2);
void can_set_silent(uint8_t silent);
void can_set_autoretransmit(uint8_t autoretransmit);
void can_set_std_filter(uint16_t id, uint16_t mask);
void can_set_ext_filter(uint32_t id, uint32_t mask);
int32_t can_tx(can_tx_msg_t *tx_msg);

#endif /* JUXI_HOST_STUB_CAN_H */
