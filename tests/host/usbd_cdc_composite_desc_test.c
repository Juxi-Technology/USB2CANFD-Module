/*
 * [Phase 30] Host regression for the dual-CDC configuration descriptor.
 * The array is shared with firmware/Source/USB_Device/App/usbd_cdc_composite_desc.c
 * and has no HAL dependency, so the exact bytes can be validated on the host.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "usbd_cdc_composite_desc.h"

static int failures;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            printf("FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                    \
        }                                                                  \
    } while (0)

#define DESC_CONFIG 0x02U
#define DESC_IAD 0x0BU
#define DESC_INTERFACE 0x04U
#define DESC_ENDPOINT 0x05U
#define DESC_CS_INTERFACE 0x24U
#define DESC_OTHER_SPEED 0x07U

static void walk_config(void)
{
    const uint8_t *d = USBD_CDC_Composite_CfgFSDesc;
    uint16_t offset = 0U;
    unsigned iads = 0U;
    unsigned interfaces = 0U;
    unsigned endpoints = 0U;
    unsigned unions = 0U;
    unsigned i;
    uint8_t ep_addrs[6];
    unsigned ep_count = 0U;
    const uint8_t expected_eps[6] = {0x82U, 0x01U, 0x81U,
                                     0x83U, 0x02U, 0x84U};

    printf("case: descriptor lengths, interfaces, IADs and endpoints\n");

    while (offset < sizeof(USBD_CDC_Composite_CfgFSDesc))
    {
        uint8_t len = d[offset];
        uint8_t type;

        CHECK(len >= 2U);
        if (len < 2U)
            break;
        CHECK((uint16_t)(offset + len) <=
              sizeof(USBD_CDC_Composite_CfgFSDesc));
        type = d[offset + 1U];

        if (type == DESC_CONFIG)
        {
            CHECK(len == 9U);
            CHECK((uint16_t)(d[offset + 2U] | (d[offset + 3U] << 8U)) ==
                  sizeof(USBD_CDC_Composite_CfgFSDesc));
            CHECK(d[offset + 4U] == 4U); /* bNumInterfaces */
            CHECK(d[offset + 5U] == 1U); /* bConfigurationValue */
            CHECK(d[offset + 7U] == 0x80U); /* bus powered */
            CHECK(d[offset + 8U] == 0xFAU); /* 500 mA */
        }
        else if (type == DESC_IAD)
        {
            CHECK(len == 8U);
            CHECK(d[offset + 2U] == (uint8_t)(iads * 2U));
            CHECK(d[offset + 3U] == 2U); /* two interfaces per function */
            CHECK(d[offset + 4U] == 0x02U); /* CDC */
            CHECK(d[offset + 5U] == 0x02U); /* ACM */
            CHECK(d[offset + 6U] == 0x01U); /* AT commands */
            iads++;
        }
        else if (type == DESC_INTERFACE)
        {
            CHECK(len == 9U);
            CHECK(d[offset + 2U] == (uint8_t)interfaces);
            CHECK(d[offset + 3U] == 0U); /* alternate setting */
            if ((interfaces & 1U) == 0U)
            {
                CHECK(d[offset + 4U] == 1U); /* comm: 1 endpoint */
                CHECK(d[offset + 5U] == 0x02U);
                CHECK(d[offset + 6U] == 0x02U);
                CHECK(d[offset + 7U] == 0x01U);
            }
            else
            {
                CHECK(d[offset + 4U] == 2U); /* data: 2 endpoints */
                CHECK(d[offset + 5U] == 0x0AU);
                CHECK(d[offset + 6U] == 0x00U);
                CHECK(d[offset + 7U] == 0x00U);
            }
            interfaces++;
        }
        else if (type == DESC_ENDPOINT)
        {
            uint8_t addr = d[offset + 2U];
            uint8_t attr = d[offset + 3U];
            uint16_t mps = (uint16_t)(d[offset + 4U] |
                                      (d[offset + 5U] << 8U));

            CHECK(len == 7U);
            CHECK(ep_count < 6U);
            if (ep_count < 6U)
                ep_addrs[ep_count++] = addr;

            if (attr == 0x02U)
            {
                CHECK(mps == 64U);
            }
            else if (attr == 0x03U)
            {
                CHECK(mps == 8U);
                CHECK(d[offset + 6U] == 0x10U); /* bInterval 16 ms */
            }
            else
            {
                CHECK(0);
            }
            endpoints++;
        }
        else if (type == DESC_CS_INTERFACE)
        {
            if (d[offset + 2U] == 0x06U) /* union */
            {
                CHECK(len == 5U);
                CHECK(d[offset + 3U] == (uint8_t)(unions * 2U));
                CHECK(d[offset + 4U] == (uint8_t)(unions * 2U + 1U));
                unions++;
            }
        }
        else
        {
            /* Function descriptors: header (0), call management (1), ACM (2) */
            CHECK(type == DESC_CS_INTERFACE ||
                  (type == 0x24U && len >= 4U));
        }

        offset = (uint16_t)(offset + len);
    }

    CHECK(offset == sizeof(USBD_CDC_Composite_CfgFSDesc));
    CHECK(iads == 2U);
    CHECK(interfaces == 4U);
    CHECK(endpoints == 6U);
    CHECK(unions == 2U);
    CHECK(ep_count == 6U);

    for (i = 0U; i < 6U; i++)
    {
        unsigned j;
        unsigned found = 0U;

        for (j = 0U; j < 6U; j++)
        {
            if (ep_addrs[j] == expected_eps[i])
                found = 1U;
        }
        CHECK(found == 1U);
    }
}

static void check_other_speed_and_qualifier(void)
{
    const uint8_t *fs = USBD_CDC_Composite_CfgFSDesc;
    const uint8_t *os = USBD_CDC_Composite_OtherSpeedCfgDesc;
    const uint8_t *q = USBD_CDC_Composite_DeviceQualifierDesc;
    unsigned i;

    printf("case: other-speed descriptor and device qualifier\n");

    CHECK(sizeof(USBD_CDC_Composite_OtherSpeedCfgDesc) ==
          sizeof(USBD_CDC_Composite_CfgFSDesc));
    CHECK(os[1] == DESC_OTHER_SPEED);
    for (i = 0U; i < sizeof(USBD_CDC_Composite_CfgFSDesc); i++)
    {
        if (i != 1U)
            CHECK(os[i] == fs[i]);
    }

    CHECK(sizeof(USBD_CDC_Composite_DeviceQualifierDesc) == 10U);
    CHECK(q[0] == 10U);
    CHECK(q[1] == 0x06U); /* DEVICE_QUALIFIER */
    CHECK((uint16_t)(q[2] | (q[3] << 8U)) == 0x0200U);
    CHECK(q[4] == 0xEFU);
    CHECK(q[5] == 0x02U);
    CHECK(q[6] == 0x01U);
    CHECK(q[7] == 0x40U); /* bMaxPacketSize0 */
    CHECK(q[8] == 1U);    /* bNumConfigurations */
    CHECK(q[9] == 0U);
}

int main(void)
{
    failures = 0;

    walk_config();
    check_other_speed_and_qualifier();

    if (failures != 0)
    {
        printf("FAIL: %d check(s) failed\n", failures);
        return 1;
    }

    printf("PASS\n");
    return 0;
}
