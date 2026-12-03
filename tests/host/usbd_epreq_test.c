/*
 * [Phase 27] Host regression for endpoint- and device-recipient USB
 * requests.
 *
 * Two host-triggerable defects in the ST USB stack:
 *   1. USBD_StdEPReq() validates wIndex&0x0F against ep_in[].is_used but then
 *      indexes ep_in[]/ep_out[] with wIndex&0x7F. Reserved endpoint-address
 *      bits 4..6 alias the index onto unrelated USBD_HandleTypeDef fields; on
 *      the 32-bit target &ep_in[34] is exactly &pClassData. The host run
 *      catches the out-of-bounds index via UBSan and the send-buffer
 *      equality; the sentinel check is target-layout dependent.
 *   2. HAL_PCD_EP_SetStall() indexes OUT_ep[ep_addr] with the raw endpoint
 *      address while its guard masks with EP_ADDR_MSK; the guard can never
 *      reject, so SET_FEATURE/CLEAR_FEATURE endpoint requests with reserved
 *      bits or endpoint numbers >= dev_endpoints reach out of bounds.
 *
 * This test drives the real USBD_StdEPReq() (compiled from usbd_ctlreq.c) and
 * records the LL/core calls. The core fix rejects reserved bits before any
 * lookup and uses the same mask for guard and index; the HAL fix is HIL-only
 * (the PCD register path cannot be linked on the host).
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "usbd_ctlreq.h"

static int failures;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            printf("FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                    \
        }                                                                  \
    } while (0)

#define STALL_ADDR_MAX 8U

static unsigned stall_calls;
static uint8_t stall_addr[STALL_ADDR_MAX];
static unsigned clear_calls;
static unsigned is_stall_calls;
static unsigned send_calls;
static uint8_t *send_buf;
static uint32_t send_len;
static unsigned status_calls;
static unsigned set_cfg_calls;
static unsigned clr_cfg_calls;
static unsigned addr_calls;
static unsigned class_setup_calls;

static USBD_HandleTypeDef pdev;
static USBD_SetupReqTypedef req;
static uint32_t sentinel;

USBD_StatusTypeDef USBD_LL_StallEP(USBD_HandleTypeDef *p,
                                   uint8_t ep_addr)
{
    (void)p;
    if (stall_calls < STALL_ADDR_MAX)
    {
        stall_addr[stall_calls] = ep_addr;
    }
    stall_calls++;
    return USBD_OK;
}

USBD_StatusTypeDef USBD_LL_ClearStallEP(USBD_HandleTypeDef *p,
                                        uint8_t ep_addr)
{
    (void)p;
    (void)ep_addr;
    clear_calls++;
    return USBD_OK;
}

uint8_t USBD_LL_IsStallEP(USBD_HandleTypeDef *p, uint8_t ep_addr)
{
    (void)p;
    (void)ep_addr;
    is_stall_calls++;
    return 0U;
}

USBD_StatusTypeDef USBD_CtlSendData(USBD_HandleTypeDef *p, uint8_t *pbuf,
                                    uint32_t len)
{
    (void)p;
    send_calls++;
    send_buf = pbuf;
    send_len = len;
    return USBD_OK;
}

USBD_StatusTypeDef USBD_CtlSendStatus(USBD_HandleTypeDef *p)
{
    (void)p;
    status_calls++;
    return USBD_OK;
}

USBD_StatusTypeDef USBD_LL_SetUSBAddress(USBD_HandleTypeDef *p,
                                         uint8_t dev_addr)
{
    (void)p;
    (void)dev_addr;
    addr_calls++;
    return USBD_OK;
}

USBD_StatusTypeDef USBD_SetClassConfig(USBD_HandleTypeDef *p, uint8_t cfgidx)
{
    (void)p;
    (void)cfgidx;
    set_cfg_calls++;
    return USBD_OK;
}

USBD_StatusTypeDef USBD_ClrClassConfig(USBD_HandleTypeDef *p, uint8_t cfgidx)
{
    (void)p;
    (void)cfgidx;
    clr_cfg_calls++;
    return USBD_OK;
}

/* [Phase 27] CLEAR_FEATURE(CONFIGURED) calls the class Setup on success. */
static uint8_t fake_class_setup(USBD_HandleTypeDef *p, USBD_SetupReqTypedef *r)
{
    (void)p;
    (void)r;
    class_setup_calls++;
    return (uint8_t)USBD_OK;
}

static USBD_ClassTypeDef fake_class;

static void reset_recorders(void)
{
    stall_calls = 0U;
    memset(stall_addr, 0, sizeof(stall_addr));
    clear_calls = 0U;
    is_stall_calls = 0U;
    send_calls = 0U;
    send_buf = NULL;
    send_len = 0U;
    status_calls = 0U;
    set_cfg_calls = 0U;
    clr_cfg_calls = 0U;
    addr_calls = 0U;
    class_setup_calls = 0U;
}

static int pClassData_is_sentinel(void);

/* USBD_CtlError() is defined by usbd_ctlreq.c; it stalls both EP0 directions
 * (0x80 then 0x00). Those two stalls are the observable error response. */
static int error_stalls(void)
{
    return (stall_calls == 2U) &&
           (stall_addr[0] == 0x80U) &&
           (stall_addr[1] == 0x00U);
}

static int stall_seen(uint8_t ep_addr)
{
    unsigned i;

    for (i = 0U; i < stall_calls && i < STALL_ADDR_MAX; i++)
    {
        if (stall_addr[i] == ep_addr)
        {
            return 1;
        }
    }
    return 0;
}

static void run(uint8_t bmRequest, uint8_t bRequest, uint16_t wValue,
                uint16_t wIndex, uint16_t wLength, uint8_t dev_state,
                int mark_ep2_used)
{
    reset_recorders();
    memset(&pdev, 0, sizeof(pdev));
    pdev.dev_state = dev_state;
    pdev.pClassData = &sentinel;
    pdev.pClass = &fake_class;
    if (mark_ep2_used)
    {
        pdev.ep_in[1].is_used = 1U;
        pdev.ep_out[1].is_used = 1U;
        pdev.ep_in[2].is_used = 1U;
        pdev.ep_out[2].is_used = 1U;
    }

    memset(&req, 0, sizeof(req));
    req.bmRequest = bmRequest;
    req.bRequest = bRequest;
    req.wValue = wValue;
    req.wIndex = wIndex;
    req.wLength = wLength;

    (void)USBD_StdEPReq(&pdev, &req);
}

static void run_dev(uint8_t bmRequest, uint8_t bRequest, uint16_t wValue,
                    uint16_t wIndex, uint16_t wLength, uint8_t dev_state,
                    uint8_t remote_wakeup)
{
    reset_recorders();
    memset(&pdev, 0, sizeof(pdev));
    pdev.dev_state = dev_state;
    pdev.dev_remote_wakeup = remote_wakeup;

    memset(&req, 0, sizeof(req));
    req.bmRequest = bmRequest;
    req.bRequest = bRequest;
    req.wValue = wValue;
    req.wIndex = wIndex;
    req.wLength = wLength;

    (void)USBD_StdDevReq(&pdev, &req);
}

/* [Phase 27] Reserved endpoint-address bits must be rejected before the
 * ep_in[]/ep_out[] lookup; the old &0x7F index aliases pClassData. */
static void test_get_status_reserved_bits_rejected(void)
{
    printf("case: GET_STATUS endpoint with reserved wIndex bits\n");
    run(0x82U, USB_REQ_GET_STATUS, 0U, 0x00A2U, 2U,
        USBD_STATE_CONFIGURED, 1);

    CHECK(error_stalls());
    CHECK(send_calls == 0U);
    CHECK(pClassData_is_sentinel());
    CHECK(is_stall_calls == 0U);
}

/* The same request for a valid used endpoint must still return its status. */
static void test_get_status_valid_endpoint(void)
{
    printf("case: GET_STATUS endpoint with a valid wIndex\n");
    run(0x82U, USB_REQ_GET_STATUS, 0U, 0x0082U, 2U,
        USBD_STATE_CONFIGURED, 1);

    CHECK(error_stalls() == 0);
    CHECK(stall_calls == 0U);
    CHECK(send_calls == 1U);
    CHECK(send_buf == (uint8_t *)&pdev.ep_in[2].status);
    CHECK(send_len == 2U);
    CHECK(pClassData_is_sentinel());
}

/* [Phase 27] OUT-direction reserved-bit GET_STATUS (0x0021) is the alias that
 * leaves the handle on the 32-bit target; the host run catches it via
 * UBSan/send pointer. */
static void test_get_status_out_reserved_bits(void)
{
    printf("case: GET_STATUS OUT endpoint with reserved wIndex bits\n");
    run(0x82U, USB_REQ_GET_STATUS, 0U, 0x0021U, 2U,
        USBD_STATE_CONFIGURED, 1);

    CHECK(error_stalls());
    CHECK(send_calls == 0U);
    CHECK(is_stall_calls == 0U);
    CHECK(pClassData_is_sentinel());
}

/* SET_FEATURE(endpoint) in ADDRESSED state must not pass reserved bits to the
 * PCD; the old code calls USBD_LL_StallEP(0x18) and the HAL indexes OUT_ep[24]. */
static void test_set_feature_reserved_bits_rejected(void)
{
    printf("case: SET_FEATURE endpoint with reserved wIndex bits\n");
    run(0x02U, USB_REQ_SET_FEATURE, USB_FEATURE_EP_HALT, 0x0018U, 0U,
        USBD_STATE_ADDRESSED, 0);

    CHECK(error_stalls());
    CHECK(stall_seen(0x18U) == 0);
    CHECK(send_calls == 0U);
}

/* A valid endpoint SET_FEATURE still stalls the endpoint and EP0 IN. */
static void test_set_feature_valid_endpoint(void)
{
    printf("case: SET_FEATURE endpoint with a valid wIndex\n");
    run(0x02U, USB_REQ_SET_FEATURE, USB_FEATURE_EP_HALT, 0x0001U, 0U,
        USBD_STATE_ADDRESSED, 0);

    CHECK(error_stalls() == 0);
    CHECK(stall_calls == 2U);
    CHECK(stall_addr[0] == 0x01U);
    CHECK(stall_addr[1] == 0x80U);
    CHECK(send_calls == 0U);
}

/* CLEAR_FEATURE(endpoint) in ADDRESSED state has the same reserved-bit path. */
static void test_clear_feature_reserved_bits_rejected(void)
{
    printf("case: CLEAR_FEATURE endpoint with reserved wIndex bits\n");
    run(0x02U, USB_REQ_CLEAR_FEATURE, USB_FEATURE_EP_HALT, 0x0018U, 0U,
        USBD_STATE_ADDRESSED, 0);

    CHECK(error_stalls());
    CHECK(stall_seen(0x18U) == 0);
    CHECK(send_calls == 0U);
}

static int pClassData_is_sentinel(void)
{
    return pdev.pClassData == (void *)&sentinel;
}

/* [Phase 27] SET/CLEAR_FEATURE(ENDPOINT_HALT) on an unimplemented endpoint
 * must be a Request Error, not a success status after a failed HAL call. */
static void test_set_feature_configured_unused(void)
{
    printf("case: SET_FEATURE on an unused configured endpoint\n");
    run(0x02U, USB_REQ_SET_FEATURE, USB_FEATURE_EP_HALT, 0x0009U, 0U,
        USBD_STATE_CONFIGURED, 1);

    CHECK(error_stalls());
    CHECK(stall_seen(0x09U) == 0);
    CHECK(status_calls == 0U);
}

static void test_set_feature_configured_used(void)
{
    printf("case: SET_FEATURE on a used configured endpoint\n");
    run(0x02U, USB_REQ_SET_FEATURE, USB_FEATURE_EP_HALT, 0x0001U, 0U,
        USBD_STATE_CONFIGURED, 1);

    CHECK(error_stalls() == 0);
    CHECK(stall_calls == 1U);
    CHECK(stall_addr[0] == 0x01U);
    CHECK(status_calls == 1U);
}

static void test_clear_feature_configured_unused(void)
{
    printf("case: CLEAR_FEATURE on an unused configured endpoint\n");
    run(0x02U, USB_REQ_CLEAR_FEATURE, USB_FEATURE_EP_HALT, 0x0009U, 0U,
        USBD_STATE_CONFIGURED, 1);

    CHECK(error_stalls());
    CHECK(clear_calls == 0U);
    CHECK(status_calls == 0U);
    CHECK(class_setup_calls == 0U);
}

static void test_clear_feature_configured_used(void)
{
    printf("case: CLEAR_FEATURE on a used configured endpoint\n");
    run(0x02U, USB_REQ_CLEAR_FEATURE, USB_FEATURE_EP_HALT, 0x0001U, 0U,
        USBD_STATE_CONFIGURED, 1);

    CHECK(error_stalls() == 0);
    CHECK(clear_calls == 1U);
    CHECK(status_calls == 1U);
    CHECK(class_setup_calls == 1U);
}

/* [Phase 29] An unsupported feature selector must be a Request Error.
 * CLEAR_FEATURE previously left the status stage unarmed (host timeout);
 * SET_FEATURE silently ACKed it. */
static void test_set_feature_configured_invalid_value(void)
{
    printf("case: SET_FEATURE with an invalid wValue\n");
    run(0x02U, USB_REQ_SET_FEATURE, 0x0002U, 0x0001U, 0U,
        USBD_STATE_CONFIGURED, 1);

    CHECK(error_stalls());
    CHECK(stall_seen(0x01U) == 0);
    CHECK(status_calls == 0U);
}

static void test_clear_feature_configured_invalid_value(void)
{
    printf("case: CLEAR_FEATURE with an invalid wValue\n");
    run(0x02U, USB_REQ_CLEAR_FEATURE, 0x0002U, 0x0001U, 0U,
        USBD_STATE_CONFIGURED, 1);

    CHECK(error_stalls());
    CHECK(clear_calls == 0U);
    CHECK(status_calls == 0U);
    CHECK(class_setup_calls == 0U);
}

static void test_dev_set_feature_invalid_value(void)
{
    printf("case: device SET_FEATURE with an invalid wValue\n");
    run_dev(0x00U, USB_REQ_SET_FEATURE, 0x0002U, 0U, 0U,
            USBD_STATE_CONFIGURED, 0U);

    CHECK(error_stalls());
    CHECK(status_calls == 0U);
    CHECK(pdev.dev_remote_wakeup == 0U);
}

static void test_dev_set_feature_invalid_length(void)
{
    printf("case: device SET_FEATURE with a non-zero wLength\n");
    run_dev(0x00U, USB_REQ_SET_FEATURE, USB_FEATURE_REMOTE_WAKEUP, 0U, 1U,
            USBD_STATE_CONFIGURED, 0U);

    CHECK(error_stalls());
    CHECK(status_calls == 0U);
    CHECK(pdev.dev_remote_wakeup == 0U);
}

static void test_dev_set_feature_remote_wakeup(void)
{
    printf("case: device SET_FEATURE(REMOTE_WAKEUP) still succeeds\n");
    run_dev(0x00U, USB_REQ_SET_FEATURE, USB_FEATURE_REMOTE_WAKEUP, 0U, 0U,
            USBD_STATE_CONFIGURED, 0U);

    CHECK(error_stalls() == 0);
    CHECK(status_calls == 1U);
    CHECK(pdev.dev_remote_wakeup == 1U);
}

static void test_dev_clear_feature_invalid_value(void)
{
    printf("case: device CLEAR_FEATURE with an invalid wValue\n");
    run_dev(0x00U, USB_REQ_CLEAR_FEATURE, 0x0002U, 0U, 0U,
            USBD_STATE_CONFIGURED, 1U);

    CHECK(error_stalls());
    CHECK(status_calls == 0U);
    CHECK(pdev.dev_remote_wakeup == 1U);
}

static void test_dev_clear_feature_invalid_length(void)
{
    printf("case: device CLEAR_FEATURE with a non-zero wLength\n");
    run_dev(0x00U, USB_REQ_CLEAR_FEATURE, USB_FEATURE_REMOTE_WAKEUP, 0U, 1U,
            USBD_STATE_CONFIGURED, 1U);

    CHECK(error_stalls());
    CHECK(status_calls == 0U);
    CHECK(pdev.dev_remote_wakeup == 1U);
}

static void test_dev_clear_feature_remote_wakeup(void)
{
    printf("case: device CLEAR_FEATURE(REMOTE_WAKEUP) still succeeds\n");
    run_dev(0x00U, USB_REQ_CLEAR_FEATURE, USB_FEATURE_REMOTE_WAKEUP, 0U, 0U,
            USBD_STATE_CONFIGURED, 1U);

    CHECK(error_stalls() == 0);
    CHECK(status_calls == 1U);
    CHECK(pdev.dev_remote_wakeup == 0U);
}

int main(void)
{
    failures = 0;
    sentinel = 0xA5A5A5A5U;
    fake_class.Setup = fake_class_setup;

    test_get_status_reserved_bits_rejected();
    test_get_status_out_reserved_bits();
    test_get_status_valid_endpoint();
    test_set_feature_reserved_bits_rejected();
    test_set_feature_valid_endpoint();
    test_clear_feature_reserved_bits_rejected();
    test_set_feature_configured_unused();
    test_set_feature_configured_used();
    test_clear_feature_configured_unused();
    test_clear_feature_configured_used();
    test_set_feature_configured_invalid_value();
    test_clear_feature_configured_invalid_value();
    test_dev_set_feature_invalid_value();
    test_dev_set_feature_invalid_length();
    test_dev_set_feature_remote_wakeup();
    test_dev_clear_feature_invalid_value();
    test_dev_clear_feature_invalid_length();
    test_dev_clear_feature_remote_wakeup();

    if (failures != 0)
    {
        printf("FAIL: %d check(s) failed\n", failures);
        return 1;
    }

    printf("PASS\n");
    return 0;
}
