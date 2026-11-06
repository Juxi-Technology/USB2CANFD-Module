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
#include "juxi_brand.h"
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
 * USB identity is selected by USB_IDENTITY_PRODUCT in App/juxi_brand.h.
 * All mode-dependent strings, VID/PID and the serial prefix live there; this
 * header only maps them onto the USB_* names used by usbd_desc.c.
 *
 * USB_VID/USB_PID/USB_MANUFACTURER/USB_PRODUCT remain overridable with -D
 * (for example CI or a production build injecting its own allocated VID/PID).
 *
 * The product VID/PID is a pid.codes placeholder. Compat uses ST's
 * 0x0483:0x5740. Neither may be used for a shipped product; see docs/10.
 */
#ifndef USB_VID
#define USB_VID JUXI_USB_VID
#endif
#ifndef USB_PID
#define USB_PID JUXI_USB_PID
#endif
#ifndef USB_MANUFACTURER
#define USB_MANUFACTURER JUXI_MANUFACTURER
#endif
#ifndef USB_PRODUCT
#define USB_PRODUCT JUXI_PRODUCT
#endif

/*
 * 96-bit UID encoded as 24 upper-case hex characters. The compat identity
 * prepends the upstream "B2" marker used by cangaroo's WeAct V2 detection;
 * the product identity uses the bare UID. Each character occupies 2 bytes
 * (UTF-16LE) in the USB string descriptor.
 */
#define USB_IDENTITY_SERIAL_CHARS (24U + JUXI_SERIAL_PREFIX_CHARS)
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

