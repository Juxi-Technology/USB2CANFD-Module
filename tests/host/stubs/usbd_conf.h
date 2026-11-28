/*
 * [Phase 25] Host-test stand-in for the firmware's Target/usbd_conf.h.
 *
 * The real header pulls in stm32g4xx.h / stm32g4xx_hal.h, which contain
 * Cortex-M intrinsics that do not compile on the host. This stub provides
 * only what the ST USB device library headers and usbd_cdc.c need, so the
 * real class driver can be compiled and exercised by the host test.
 */

#ifndef __USBD_CONF__H__
#define __USBD_CONF__H__

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* CMSIS macros normally provided by stm32g4xx.h. */
#ifndef __IO
#define __IO volatile
#endif
#ifndef __STATIC_INLINE
#define __STATIC_INLINE static inline
#endif
#ifndef UNUSED
#define UNUSED(x) ((void)(x))
#endif

/* Minimal PCD handle surface used by USBD_CDC_DataIn(). */
typedef struct
{
  uint16_t maxpacket;
} PCD_EPTypeDef_Host;

typedef struct
{
  PCD_EPTypeDef_Host IN_ep[16];
  void *Instance; /* host tests do not model the USB register block */
} PCD_HandleTypeDef;

/* Host tests do not model the endpoint register. The production class uses
 * this to drop a pending OUT completion before releasing the RxBuffer. */
#define PCD_CLEAR_RX_EP_CTR(USBx, bEpNum) \
  do { (void)(USBx); (void)(bEpNum); } while (0)

/* USB device library configuration, mirroring Target/usbd_conf.h. */
#define USBD_MAX_NUM_INTERFACES 1U
#define USBD_MAX_NUM_CONFIGURATION 1U
#define USBD_MAX_STR_DESC_SIZ 128U
#define USBD_DEBUG_LEVEL 0U
#define USBD_LPM_ENABLED 0U
#define USBD_SELF_POWERED 0U
#define USBD_SUPPORT_USER_STRING_DESC 0U
#define USBD_CLASS_USER_STRING_DESC 0U
#define USBD_CLASS_BOS_ENABLED 0U

#define USBD_malloc malloc
#define USBD_free free
#define USBD_memset memset
#define USBD_memcpy memcpy
#define USBD_Delay(ms) ((void)(ms))

#define USBD_UsrLog(...) do { } while (0)
#define USBD_ErrLog(...) do { } while (0)
#define USBD_DbgLog(...) do { } while (0)

#ifdef __cplusplus
}
#endif

#endif /* __USBD_CONF__H__ */
