/*
 * [Phase 25] Host regression for the CDC class control-OUT wLength policy.
 * [Phase 30] Also exercises USBD_CDC_DataIn's ZLP vs ENDPOINT_HALT policy:
 * a halted IN endpoint must not be re-validated by the terminating ZLP.
 *
 * USBD_CDC_Setup() arms the EP0 OUT data stage with the host-supplied
 * wLength. The STM32 HAL control OUT handler copies every received packet
 * into the advancing buffer without knowing the buffer size, while
 * hcdc->data is only 512 bytes. A class OUT request with wLength > 7 (the
 * CDC maximum, CDC_REQ_MAX_DATA_SIZE) must therefore be rejected before
 * USBD_CtlPrepareRx() is called; otherwise a malicious host can write up to
 * 65535 bytes linearly through the handle and adjacent .bss.
 *
 * This test includes the real usbd_cdc.c and drives USBD_CDC_Setup() /
 * USBD_CDC_DataIn() directly. It records the core calls instead of
 * simulating the PCD data stage: the class driver must never arm an
 * oversized transfer or re-validate a halted endpoint in the first place.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "usbd_cdc.c"

static int failures;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            printf("FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                    \
        }                                                                  \
    } while (0)

static unsigned prepare_calls;
static unsigned send_calls;
static unsigned error_calls;
static unsigned control_calls;
static unsigned transmit_calls;
static uint8_t transmit_addr;
static uint32_t transmit_size;
static uint8_t stall_in_ep1;
static uint8_t *prepare_buf;
static uint32_t prepare_len;
static uint8_t *send_buf;
static uint32_t send_len;
static uint8_t control_cmd;
static uint8_t *control_buf;
static uint16_t control_len;

static USBD_HandleTypeDef test_pdev;
static PCD_HandleTypeDef test_pcd;
static USBD_CDC_HandleTypeDef test_hcdc;
static USBD_SetupReqTypedef test_req;

USBD_StatusTypeDef USBD_CtlSendData(USBD_HandleTypeDef *pdev,
                                    uint8_t *pbuf, uint32_t len)
{
    (void)pdev;
    send_calls++;
    send_buf = pbuf;
    send_len = len;
    return USBD_OK;
}

USBD_StatusTypeDef USBD_CtlPrepareRx(USBD_HandleTypeDef *pdev,
                                     uint8_t *pbuf, uint32_t len)
{
    (void)pdev;
    prepare_calls++;
    prepare_buf = pbuf;
    prepare_len = len;
    return USBD_OK;
}

void USBD_CtlError(USBD_HandleTypeDef *pdev, USBD_SetupReqTypedef *req)
{
    (void)pdev;
    (void)req;
    error_calls++;
}

USBD_StatusTypeDef USBD_LL_OpenEP(USBD_HandleTypeDef *pdev, uint8_t ep_addr,
                                  uint8_t ep_type, uint16_t ep_mps)
{
    (void)pdev;
    (void)ep_addr;
    (void)ep_type;
    (void)ep_mps;
    return USBD_OK;
}

USBD_StatusTypeDef USBD_LL_CloseEP(USBD_HandleTypeDef *pdev, uint8_t ep_addr)
{
    (void)pdev;
    (void)ep_addr;
    return USBD_OK;
}

USBD_StatusTypeDef USBD_LL_Transmit(USBD_HandleTypeDef *pdev, uint8_t ep_addr,
                                    uint8_t *pbuf, uint32_t size)
{
    (void)pdev;
    (void)pbuf;
    transmit_calls++;
    transmit_addr = ep_addr;
    transmit_size = size;
    return USBD_OK;
}

uint8_t USBD_LL_IsStallEP(USBD_HandleTypeDef *pdev, uint8_t ep_addr)
{
    (void)pdev;
    return ((ep_addr == 0x81U) && (stall_in_ep1 != 0U)) ? 1U : 0U;
}

USBD_StatusTypeDef USBD_LL_PrepareReceive(USBD_HandleTypeDef *pdev,
                                          uint8_t ep_addr, uint8_t *pbuf,
                                          uint32_t size)
{
    (void)pdev;
    (void)ep_addr;
    (void)pbuf;
    (void)size;
    return USBD_OK;
}

uint32_t USBD_LL_GetRxDataSize(USBD_HandleTypeDef *pdev, uint8_t ep_addr)
{
    (void)pdev;
    (void)ep_addr;
    return 0U;
}

static int8_t test_control(uint8_t cmd, uint8_t *pbuf, uint16_t length)
{
    control_calls++;
    control_cmd = cmd;
    control_buf = pbuf;
    control_len = length;
    return USBD_OK;
}

static USBD_CDC_ItfTypeDef test_itf =
{
    NULL,
    NULL,
    test_control,
    NULL,
    NULL,
};

static void reset_recorders(void)
{
    prepare_calls = 0U;
    send_calls = 0U;
    error_calls = 0U;
    control_calls = 0U;
    transmit_calls = 0U;
    transmit_addr = 0U;
    transmit_size = 0U;
    stall_in_ep1 = 0U;
    prepare_buf = NULL;
    prepare_len = 0U;
    send_buf = NULL;
    send_len = 0U;
    control_cmd = 0U;
    control_buf = NULL;
    control_len = 0U;

    memset(&test_hcdc, 0, sizeof(test_hcdc));
    memset(&test_pcd, 0, sizeof(test_pcd));
    test_pcd.IN_ep[1].maxpacket = 64U;
    test_pdev.pData = &test_pcd;
    test_pdev.pClassData = &test_hcdc;
    test_pdev.pUserData = &test_itf;
    test_pdev.dev_state = USBD_STATE_CONFIGURED;
    test_pdev.ep_in[1].total_length = 0U;
}

static uint8_t run_setup(uint8_t bmRequest, uint8_t bRequest,
                         uint16_t wLength)
{
    reset_recorders();
    memset(&test_req, 0, sizeof(test_req));
    test_req.bmRequest = bmRequest;
    test_req.bRequest = bRequest;
    test_req.wLength = wLength;
    return USBD_CDC_Setup(&test_pdev, &test_req);
}

static void test_out_oversized_rejected(void)
{
    static const uint16_t lengths[] = { 8U, 64U, 0xFFFFU };
    unsigned i;

    printf("case: class OUT wLength > CDC_REQ_MAX_DATA_SIZE is rejected\n");
    for (i = 0U; i < (unsigned)(sizeof(lengths) / sizeof(lengths[0])); i++)
    {
        uint8_t ret = run_setup(0x21U, 0x20U, lengths[i]);

        CHECK(ret == (uint8_t)USBD_FAIL);
        CHECK(error_calls == 1U);
        CHECK(prepare_calls == 0U);
        CHECK(send_calls == 0U);
        CHECK(control_calls == 0U);
        CHECK(test_hcdc.CmdOpCode == 0U);
        CHECK(test_hcdc.CmdLength == 0U);
    }
}

static void test_out_max_accepted(void)
{
    uint8_t ret = run_setup(0x21U, 0x20U, CDC_REQ_MAX_DATA_SIZE);

    printf("case: class OUT at the CDC maximum is armed exactly\n");
    CHECK(ret == (uint8_t)USBD_OK);
    CHECK(error_calls == 0U);
    CHECK(prepare_calls == 1U);
    CHECK(prepare_buf == (uint8_t *)test_hcdc.data);
    CHECK(prepare_len == CDC_REQ_MAX_DATA_SIZE);
    CHECK(send_calls == 0U);
    CHECK(control_calls == 0U);
    CHECK(test_hcdc.CmdOpCode == 0x20U);
    CHECK(test_hcdc.CmdLength == CDC_REQ_MAX_DATA_SIZE);
}

static void test_out_small_accepted(void)
{
    uint8_t ret = run_setup(0x21U, 0x02U, 2U);

    printf("case: class OUT below the maximum is accepted\n");
    CHECK(ret == (uint8_t)USBD_OK);
    CHECK(error_calls == 0U);
    CHECK(prepare_calls == 1U);
    CHECK(prepare_len == 2U);
    CHECK(test_hcdc.CmdOpCode == 0x02U);
    CHECK(test_hcdc.CmdLength == 2U);
}

static void test_out_zero_length(void)
{
    uint8_t ret = run_setup(0x21U, 0x22U, 0U);

    printf("case: zero-length class OUT goes to the Control callback\n");
    CHECK(ret == (uint8_t)USBD_OK);
    CHECK(error_calls == 0U);
    CHECK(prepare_calls == 0U);
    CHECK(send_calls == 0U);
    CHECK(control_calls == 1U);
    CHECK(control_cmd == 0x22U);
    CHECK(control_len == 0U);
    CHECK(control_buf == (uint8_t *)&test_req);
}

static void test_in_clamped(void)
{
    uint8_t ret = run_setup(0xA1U, 0x21U, 0xFFFFU);

    printf("case: class IN is still clamped to the CDC maximum\n");
    CHECK(ret == (uint8_t)USBD_OK);
    CHECK(error_calls == 0U);
    CHECK(prepare_calls == 0U);
    CHECK(send_calls == 1U);
    CHECK(send_buf == (uint8_t *)test_hcdc.data);
    CHECK(send_len == CDC_REQ_MAX_DATA_SIZE);
}

static void test_in_small(void)
{
    uint8_t ret = run_setup(0xA1U, 0x21U, 3U);

    printf("case: class IN below the maximum is unchanged\n");
    CHECK(ret == (uint8_t)USBD_OK);
    CHECK(error_calls == 0U);
    CHECK(send_calls == 1U);
    CHECK(send_len == 3U);
}

static void test_standard_request_unchanged(void)
{
    uint8_t ret = run_setup(0x81U, 0x00U, 2U);

    printf("case: standard GET_STATUS still works\n");
    CHECK(ret == (uint8_t)USBD_OK);
    CHECK(error_calls == 0U);
    CHECK(prepare_calls == 0U);
    CHECK(send_calls == 1U);
    CHECK(send_len == 2U);
}

static void test_null_class_data(void)
{
    uint8_t ret;

    printf("case: NULL class data fails without arming anything\n");
    reset_recorders();
    test_pdev.pClassData = NULL;
    memset(&test_req, 0, sizeof(test_req));
    test_req.bmRequest = 0x21U;
    test_req.bRequest = 0x20U;
    test_req.wLength = 7U;
    ret = USBD_CDC_Setup(&test_pdev, &test_req);

    CHECK(ret == (uint8_t)USBD_FAIL);
    CHECK(error_calls == 0U);
    CHECK(prepare_calls == 0U);
    CHECK(send_calls == 0U);
    CHECK(control_calls == 0U);
}

static void test_data_in_zlp_sent(void)
{
    printf("case: IN ZLP is sent when the endpoint is not halted\n");
    reset_recorders();
    test_hcdc.TxState = 1U;
    test_pdev.ep_in[1].total_length = 64U;

    CHECK(USBD_CDC_DataIn(&test_pdev, 1U) == (uint8_t)USBD_OK);
    CHECK(transmit_calls == 1U);
    CHECK(transmit_addr == 1U);
    CHECK(transmit_size == 0U);
    CHECK(test_pdev.ep_in[1].total_length == 0U);
    /* The ZLP branch keeps the transfer owned until its completion. */
    CHECK(test_hcdc.TxState == 1U);
}

static void test_data_in_zlp_halted(void)
{
    printf("case: IN ZLP is suppressed while the endpoint is halted\n");
    reset_recorders();
    stall_in_ep1 = 1U;
    test_hcdc.TxState = 1U;
    test_pdev.ep_in[1].total_length = 64U;

    CHECK(USBD_CDC_DataIn(&test_pdev, 1U) == (uint8_t)USBD_OK);
    CHECK(transmit_calls == 0U);
    CHECK(test_pdev.ep_in[1].total_length == 0U);
    /* CLEAR_FEATURE recovery releases the ownership, not this path. */
    CHECK(test_hcdc.TxState == 1U);
}

static void test_data_in_short_completes(void)
{
    printf("case: a non-multiple transfer completes without a ZLP\n");
    reset_recorders();
    test_hcdc.TxState = 1U;
    test_pdev.ep_in[1].total_length = 63U;

    CHECK(USBD_CDC_DataIn(&test_pdev, 1U) == (uint8_t)USBD_OK);
    CHECK(transmit_calls == 0U);
    CHECK(test_hcdc.TxState == 0U);
}

int main(void)
{
    failures = 0;

    test_out_oversized_rejected();
    test_out_max_accepted();
    test_out_small_accepted();
    test_out_zero_length();
    test_in_clamped();
    test_in_small();
    test_standard_request_unchanged();
    test_null_class_data();
    test_data_in_zlp_sent();
    test_data_in_zlp_halted();
    test_data_in_short_completes();

    if (failures != 0)
    {
        printf("FAIL: %d check(s) failed\n", failures);
        return 1;
    }

    printf("PASS\n");
    return 0;
}
