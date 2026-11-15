#ifndef JUXI_USBD_CDC_COMPOSITE_DESC_H
#define JUXI_USBD_CDC_COMPOSITE_DESC_H

#include <stdint.h>

/*
 * [Phase 30] 复合设备配置描述符：两个 CDC ACM 功能（SLCAN + USB-UART 透传）。
 *
 *   Function 0：接口 0（comm）/1（data），EP 0x82(cmd) / 0x01(out) / 0x81(in)
 *   Function 1：接口 2（comm）/3（data），EP 0x83(cmd) / 0x02(out) / 0x84(in)
 *
 * 每个功能前有 IAD（设备级 bDeviceClass=0xEF/0x02/0x01，IAD 的
 * bFunctionClass/SubClass/Protocol=0x02/0x02/0x01），Windows 可原生绑定
 * 两个 usbser 功能。描述符有意独立于 usbd_cdc.c 的 67 B 单功能数组，便于
 * host 测试逐字节校验（tests/host/usbd_cdc_composite_desc_test.c）。
 */
#define USBD_CDC_COMPOSITE_CFG_DESC_SIZE 141U
#define USBD_CDC_COMPOSITE_OTHER_SPEED_DESC_SIZE 141U
#define USBD_CDC_COMPOSITE_DEV_QUALIFIER_SIZE 10U

extern const uint8_t USBD_CDC_Composite_CfgFSDesc[USBD_CDC_COMPOSITE_CFG_DESC_SIZE];
extern const uint8_t USBD_CDC_Composite_OtherSpeedCfgDesc[USBD_CDC_COMPOSITE_OTHER_SPEED_DESC_SIZE];
extern const uint8_t USBD_CDC_Composite_DeviceQualifierDesc[USBD_CDC_COMPOSITE_DEV_QUALIFIER_SIZE];

#endif
