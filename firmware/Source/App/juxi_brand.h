/*
 * juxi_brand.h - single source of truth for brand, version and USB identity.
 *
 * USB_IDENTITY_PRODUCT selects the build identity at compile time:
 *
 *   0 (compat, explicit variant)
 *       Manufacturer "WeAct Studio", product "USB2CANV2 ComPort",
 *       V response "WeAct Studio V1.0.0.0\r", serial "B2" + UID96,
 *       VID:PID 0x0483:0x5740 (ST).
 *       This is the identity stock cangaroo recognizes as WeAct USB2CANFD V2.
 *       Build explicitly with -DUSB_IDENTITY_PRODUCT=0 (make compat).
 *
 *   1 (product, default since Phase 10)
 *       Manufacturer "Juxi", product "Juxi USB2CANFD",
 *       V response "Juxi USB2CANFD V1.0.0\r", serial UID96 only,
 *       VID:PID 0x1209:0x0001 (pid.codes PLACEHOLDER).
 *       This is the default for -DUSB_IDENTITY_PRODUCT=1 (make / make product).
 *
 * The product VID/PID, the ST VID/PID used by compat and the WeAct strings in
 * compat are NOT production identities:
 *   - 0x0483:0x5740 belongs to ST and must not be used for a shipped product;
 *   - 0x1209:0x0001 is a pid.codes development placeholder, not a vendor
 *     allocation;
 *   - "WeAct Studio" is a third-party trademark.
 * Before shipping, apply for a vendor-owned VID/PID (USB-IF or an allocation
 * program such as pid.codes under its current policy) and replace
 * JUXI_USB_VID/JUXI_USB_PID or pass -DUSB_VID/-DUSB_PID. See docs/10.
 *
 * Licensing: this firmware is a GPL-3.0 derivative of WeAct Studio's
 * WeActStudio.USB2CANFDV2.SLCAN_Firmware. Rebranding does not remove the
 * upstream copyright, license or NOTICE obligations; see ../NOTICE.
 *
 * This header is included by App/slcan.c, Bsp/device_info.h and
 * USB_Device/App/usbd_desc.h. Do not define USB_IDENTITY_PRODUCT anywhere
 * else with a different default.
 */
#ifndef JUXI_BRAND_H
#define JUXI_BRAND_H

#ifndef USB_IDENTITY_PRODUCT
#define USB_IDENTITY_PRODUCT 1
#endif

/*
 * Release version of this firmware. This is the only value to bump for a
 * release. The compat identity appends ".0" because the upstream V response
 * and 0x8A fw_version use the four-component "1.0.0.0" form.
 */
#define JUXI_FW_VERSION "1.0.0"

#if USB_IDENTITY_PRODUCT
/* pid.codes placeholder: development only, never ship this VID/PID. */
#define JUXI_USB_VID 0x1209U
#define JUXI_USB_PID 0x0001U
#define JUXI_MANUFACTURER "Juxi"
#define JUXI_PRODUCT "Juxi USB2CANFD"
#define JUXI_REPORTED_FW_VERSION JUXI_FW_VERSION
#define JUXI_VERSION_TEXT "Juxi USB2CANFD V" JUXI_FW_VERSION
#define JUXI_SERIAL_PREFIX ""
#else
/* ST VID/PID (development/compat only) and upstream WeAct strings. */
#define JUXI_USB_VID 0x0483U
#define JUXI_USB_PID 0x5740U
#define JUXI_MANUFACTURER "WeAct Studio"
#define JUXI_PRODUCT "USB2CANV2 ComPort"
#define JUXI_REPORTED_FW_VERSION JUXI_FW_VERSION ".0"
#define JUXI_VERSION_TEXT "WeAct Studio V" JUXI_REPORTED_FW_VERSION
#define JUXI_SERIAL_PREFIX "B2"
#endif

/* V command response (CR only, no LF) and serial prefix length in characters. */
#define JUXI_VERSION_STRING JUXI_VERSION_TEXT "\r"
#define JUXI_SERIAL_PREFIX_CHARS (sizeof(JUXI_SERIAL_PREFIX) - 1U)

#endif /* JUXI_BRAND_H */
