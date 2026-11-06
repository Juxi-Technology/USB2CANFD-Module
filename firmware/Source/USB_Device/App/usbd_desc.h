/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : usbd_desc.c
  * @version        : v3.0_Cube
  * @brief          : Header for usbd_conf.c file.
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
#ifndef __USBD_DESC__C__
#define __USBD_DESC__C__

#ifdef __cplusplus
 extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "usbd_def.h"

/* USER CODE BEGIN INCLUDE */

/* USER CODE END INCLUDE */

/** @addtogroup STM32_USB_OTG_DEVICE_LIBRARY
  * @{
  */

/** @defgroup USBD_DESC USBD_DESC
  * @brief Usb device descriptors module.
  * @{
  */

/** @defgroup USBD_DESC_Exported_Constants USBD_DESC_Exported_Constants
  * @brief Constants.
  * @{
  */
#define         DEVICE_ID1          (UID_BASE)
#define         DEVICE_ID2          (UID_BASE + 0x4)
#define         DEVICE_ID3          (UID_BASE + 0x8)

/* USER CODE BEGIN EXPORTED_CONSTANTS */
/*
 * [Phase 7] USB 身份双模式。
 *
 * USB_IDENTITY_PRODUCT=0（默认，compat）:
 *   ST 0x0483:0x5740 + WeAct 字符串 + 序列号 "B2" + UID96。
 *   cangaroo 的 WeAct V2 识别只要求 VID/PID 与该前缀。
 * USB_IDENTITY_PRODUCT=1（product）:
 *   pid.codes 0x1209:0x0001 占位 + Juxi 字符串 + 纯 UID96。
 *
 * 0x1209:0x0001 仅供开发/测试；量产前必须申请自有 VID/PID，
 * 不能把 pid.codes 占位符用于商业产品。见 docs/10。
 *
 * 宏可用 -D 覆盖（例如 CI 或产品构建注入自己的 VID/PID）。
 */
#ifndef USB_IDENTITY_PRODUCT
#define USB_IDENTITY_PRODUCT 0
#endif

#if USB_IDENTITY_PRODUCT
#ifndef USB_VID
#define USB_VID 0x1209U
#endif
#ifndef USB_PID
#define USB_PID 0x0001U
#endif
#ifndef USB_MANUFACTURER
#define USB_MANUFACTURER "Juxi"
#endif
#ifndef USB_PRODUCT
#define USB_PRODUCT "Juxi USB2CANFD"
#endif
#else
#ifndef USB_VID
#define USB_VID 0x0483U
#endif
#ifndef USB_PID
#define USB_PID 0x5740U
#endif
#ifndef USB_MANUFACTURER
#define USB_MANUFACTURER "WeAct Studio"
#endif
#ifndef USB_PRODUCT
#define USB_PRODUCT "USB2CANV2 ComPort"
#endif
#endif

/*
 * 96-bit UID 编码为 24 个十六进制字符；compat 模式另加 "B2" 前缀。
 * 每个字符在 USB 字符串描述符中占 2 字节（UTF-16LE）。
 */
#if USB_IDENTITY_PRODUCT
#define USB_IDENTITY_SERIAL_CHARS 24U
#else
#define USB_IDENTITY_SERIAL_CHARS 26U
#endif
#define USB_SIZ_STRING_SERIAL (2U + 2U * USB_IDENTITY_SERIAL_CHARS)
/* USER CODE END EXPORTED_CONSTANTS */

/**
  * @}
  */

/** @defgroup USBD_DESC_Exported_Defines USBD_DESC_Exported_Defines
  * @brief Defines.
  * @{
  */

/* USER CODE BEGIN EXPORTED_DEFINES */

/* USER CODE END EXPORTED_DEFINES */

/**
  * @}
  */

/** @defgroup USBD_DESC_Exported_TypesDefinitions USBD_DESC_Exported_TypesDefinitions
  * @brief Types.
  * @{
  */

/* USER CODE BEGIN EXPORTED_TYPES */

/* USER CODE END EXPORTED_TYPES */

/**
  * @}
  */

/** @defgroup USBD_DESC_Exported_Macros USBD_DESC_Exported_Macros
  * @brief Aliases.
  * @{
  */

/* USER CODE BEGIN EXPORTED_MACRO */

/* USER CODE END EXPORTED_MACRO */

/**
  * @}
  */

/** @defgroup USBD_DESC_Exported_Variables USBD_DESC_Exported_Variables
  * @brief Public variables.
  * @{
  */

extern USBD_DescriptorsTypeDef     CDC_Desc;

/* USER CODE BEGIN EXPORTED_VARIABLES */

/* USER CODE END EXPORTED_VARIABLES */

/**
  * @}
  */

/** @defgroup USBD_DESC_Exported_FunctionsPrototype USBD_DESC_Exported_FunctionsPrototype
  * @brief Public functions declaration.
  * @{
  */

/* USER CODE BEGIN EXPORTED_FUNCTIONS */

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

#endif /* __USBD_DESC__C__ */

