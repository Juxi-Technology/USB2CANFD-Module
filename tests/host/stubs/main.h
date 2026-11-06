/*
 * Host-side stand-in for firmware/Source/Core/Inc/main.h.
 *
 * Only the types/constants used by App/slcan.c are provided. The real main.h
 * pulls in stm32g4xx_hal.h, which cannot be compiled for the host.
 */
#ifndef JUXI_HOST_STUB_MAIN_H
#define JUXI_HOST_STUB_MAIN_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* STM32 HAL FunctionalState values used by App/slcan.c ('A' command). */
typedef enum
{
    DISABLE = 0,
    ENABLE = 1
} FunctionalState;

/* FDCAN identifiers / frame constants (values copied from
 * stm32g4xx_hal_fdcan.h so the stub matches the target semantics). */
#define FDCAN_STANDARD_ID ((uint32_t)0x00000000U)
#define FDCAN_EXTENDED_ID ((uint32_t)0x40000000U)
#define FDCAN_DATA_FRAME ((uint32_t)0x00000000U)
#define FDCAN_REMOTE_FRAME ((uint32_t)0x20000000U)
#define FDCAN_ESI_ACTIVE ((uint32_t)0x00000000U)
#define FDCAN_ESI_PASSIVE ((uint32_t)0x80000000U)
#define FDCAN_BRS_OFF ((uint32_t)0x00000000U)
#define FDCAN_BRS_ON ((uint32_t)0x00100000U)
#define FDCAN_CLASSIC_CAN ((uint32_t)0x00000000U)
#define FDCAN_FD_CAN ((uint32_t)0x00200000U)
#define FDCAN_NO_TX_EVENTS ((uint32_t)0x00000000U)
#define FDCAN_DLC_BYTES_0 ((uint32_t)0x00000000U)
#define FDCAN_DLC_BYTES_1 ((uint32_t)0x00000001U)
#define FDCAN_DLC_BYTES_2 ((uint32_t)0x00000002U)
#define FDCAN_DLC_BYTES_3 ((uint32_t)0x00000003U)
#define FDCAN_DLC_BYTES_4 ((uint32_t)0x00000004U)
#define FDCAN_DLC_BYTES_5 ((uint32_t)0x00000005U)
#define FDCAN_DLC_BYTES_6 ((uint32_t)0x00000006U)
#define FDCAN_DLC_BYTES_7 ((uint32_t)0x00000007U)
#define FDCAN_DLC_BYTES_8 ((uint32_t)0x00000008U)
#define FDCAN_DLC_BYTES_12 ((uint32_t)0x00000009U)
#define FDCAN_DLC_BYTES_16 ((uint32_t)0x0000000AU)
#define FDCAN_DLC_BYTES_20 ((uint32_t)0x0000000BU)
#define FDCAN_DLC_BYTES_24 ((uint32_t)0x0000000CU)
#define FDCAN_DLC_BYTES_32 ((uint32_t)0x0000000DU)
#define FDCAN_DLC_BYTES_48 ((uint32_t)0x0000000EU)
#define FDCAN_DLC_BYTES_64 ((uint32_t)0x0000000FU)

typedef struct
{
    uint32_t Identifier;
    uint32_t IdType;
    uint32_t TxFrameType;
    uint32_t DataLength;
    uint32_t ErrorStateIndicator;
    uint32_t BitRateSwitch;
    uint32_t FDFormat;
    uint32_t TxEventFifoControl;
    uint32_t MessageMarker;
} FDCAN_TxHeaderTypeDef;

typedef struct
{
    uint32_t Identifier;
    uint32_t IdType;
    uint32_t RxFrameType;
    uint32_t DataLength;
    uint32_t ErrorStateIndicator;
    uint32_t BitRateSwitch;
    uint32_t FDFormat;
    uint32_t RxTimestamp;
    uint32_t FilterIndex;
    uint32_t IsFilterMatchingFrame;
} FDCAN_RxHeaderTypeDef;

/* Minimal CMSIS-RTOS2 memory-pool surface used by App/slcan.c. */
typedef void *osMemoryPoolId_t;
void *osMemoryPoolAlloc(osMemoryPoolId_t mp_id, uint32_t timeout);
int32_t osMemoryPoolFree(osMemoryPoolId_t mp_id, void *block);

#endif /* JUXI_HOST_STUB_MAIN_H */
