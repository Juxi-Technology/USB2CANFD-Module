/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : usbd_cdc_if.h
  * @version        : v3.0_Cube
  * @brief          : Header for usbd_cdc_if.c file.
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */

/* Define to prevent recursive inclusion -------------------------------------*/

#ifndef __USBD_CDC_IF_H__
#define __USBD_CDC_IF_H__

#ifdef __cplusplus
 extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "usbd_cdc.h"

/* USER CODE BEGIN INCLUDE */

/* USER CODE END INCLUDE */

/** @addtogroup STM32_USB_OTG_DEVICE_LIBRARY
  * @brief For Usb device.
  * @{
  */

/** @defgroup USBD_CDC_IF USBD_CDC_IF
  * @brief Usb VCP device module
  * @{
  */

/** @defgroup USBD_CDC_IF_Exported_Defines USBD_CDC_IF_Exported_Defines
  * @brief Defines.
  * @{
  */
/* Define size for the receive and transmit buffer over CDC */
#define APP_RX_DATA_SIZE  1024
#define APP_TX_DATA_SIZE  1024
/* USER CODE BEGIN EXPORTED_DEFINES */

/* USER CODE END EXPORTED_DEFINES */

/**
  * @}
  */

/** @defgroup USBD_CDC_IF_Exported_Types USBD_CDC_IF_Exported_Types
  * @brief Types.
  * @{
  */

/* USER CODE BEGIN EXPORTED_TYPES */
/*
 * [Phase 20] P2-05: cdc_transmit_ex() 的调用来源。入队失败时按来源分别
 * 累加 usb_tx_enqueue_drop_count/bytes（只用于调试器/监控快照，不进入
 * 二进制协议）。cdc_transmit() 等价于 USB_TX_REASON_OTHER，保持旧 API。
 */
typedef enum
{
  USB_TX_REASON_OTHER = 0,
  USB_TX_REASON_RX_ASCII, /* CAN RX -> ASCII 帧 */
  USB_TX_REASON_RX_BIN,   /* CAN RX -> 0x02 批量记录 */
  USB_TX_REASON_ACK_BEL,  /* ASCII TX 完成 ACK/BEL 冲刷 */
  USB_TX_REASON_TX_DONE,  /* 0x82 TX 完成/丢弃统计 */
  USB_TX_REASON_STATS,    /* 0x81/0x88 统计响应 */
  USB_TX_REASON_ERROR_EVT,/* 0x07 错误事件 / ASCII TX 错误 */
  USB_TX_REASON_CMD_RESP, /* ASCII V/E/命令响应 */
  USB_TX_REASON_BULK_RESP,/* 0x83/0x84/0x85/0x86/0x87/0x89/0x8A/0x8B 等 */
  USB_TX_REASON_COUNT
} usb_tx_reason_t;
/* USER CODE END EXPORTED_TYPES */

/**
  * @}
  */

/** @defgroup USBD_CDC_IF_Exported_Macros USBD_CDC_IF_Exported_Macros
  * @brief Aliases.
  * @{
  */

/* USER CODE BEGIN EXPORTED_MACRO */

/* USER CODE END EXPORTED_MACRO */

/**
  * @}
  */

/** @defgroup USBD_CDC_IF_Exported_Variables USBD_CDC_IF_Exported_Variables
  * @brief Public variables.
  * @{
  */

/** CDC Interface callback. */
extern USBD_CDC_ItfTypeDef USBD_Interface_fops_FS;

/* USER CODE BEGIN EXPORTED_VARIABLES */

/* USER CODE END EXPORTED_VARIABLES */

/**
  * @}
  */

/** @defgroup USBD_CDC_IF_Exported_FunctionsPrototype USBD_CDC_IF_Exported_FunctionsPrototype
  * @brief Public functions declaration.
  * @{
  */

uint8_t CDC_Transmit_FS(uint8_t* Buf, uint16_t Len);

/* USER CODE BEGIN EXPORTED_FUNCTIONS */
/* 返回 1 表示已成功入队，0 表示池/队列满或参数失败。 */
int cdc_transmit(uint8_t* buf, uint16_t len);
/* [Phase 20] 同 cdc_transmit()，但入队失败时按 reason 计入丢弃计数。 */
int cdc_transmit_ex(uint8_t* buf, uint16_t len, usb_tx_reason_t reason);
void cdc_task_monitor(void);
/* [Phase 7] 返回 0 成功，-1 表示 OS 对象/任务创建失败。 */
int32_t cdc_task_init(void);
/* usbrxTask 剩余栈字节数；句柄未创建时返回 0。 */
uint32_t cdc_get_usbrx_stack_free(void);
/* USER CODE END EXPORTED_FUNCTIONS */

/**
  * @}
  */

/**
  * @}
  */

/**
  * @}
  */

#ifdef __cplusplus
}
#endif

#endif /* __USBD_CDC_IF_H__ */

