/*
 * [Phase 24] Host test for the FDCAN TX per-slot pending ledger.
 *
 * The firmware records submitted slots (from
 * HAL_FDCAN_GetLatestTxFifoQRequestBuffer) in the ledger and gates the sticky
 * TXBTO/TXBCF masks with it. These cases pin down the required semantics:
 * old sticky bits for slots that are not pending are ignored, a pending slot
 * is counted once and cleared, done and cancel masks are independent, and the
 * abort/disable path can take every pending slot as cancelled.
 */

#include <stdio.h>
#include <stdint.h>

#include "can_tx_account.h"

static int failures;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            printf("FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                    \
        }                                                                  \
    } while (0)

static void test_mark_and_pending(void)
{
    can_tx_ledger_t l;

    printf("case: mark and pending snapshot\n");
    can_tx_ledger_reset(&l);
    CHECK(can_tx_ledger_pending(&l) == 0U);
    can_tx_ledger_mark(&l, 0x1U);
    CHECK(can_tx_ledger_pending(&l) == 0x1U);
    can_tx_ledger_mark(&l, 0x6U);
    CHECK(can_tx_ledger_pending(&l) == 0x7U);
    /* Bits outside the three hardware slots are ignored. */
    can_tx_ledger_mark(&l, 0x8U);
    CHECK(can_tx_ledger_pending(&l) == 0x7U);
}

static void test_sticky_bits_are_gated(void)
{
    can_tx_ledger_t l;

    printf("case: old sticky bits are ignored unless pending\n");
    can_tx_ledger_reset(&l);

    /* No pending slot: a full sticky mask must not count anything. */
    CHECK(can_tx_ledger_take_done(&l, 0x7U) == 0U);
    CHECK(can_tx_ledger_take_cancel(&l, 0x7U) == 0U);

    /* One pending slot, mask also carries old bits for other slots. */
    can_tx_ledger_mark(&l, 0x1U);
    CHECK(can_tx_ledger_take_done(&l, 0x7U) == 0x1U);
    CHECK(can_tx_ledger_pending(&l) == 0U);

    /* The same sticky mask observed again must not be counted again. */
    CHECK(can_tx_ledger_take_done(&l, 0x7U) == 0U);
    CHECK(can_tx_ledger_take_cancel(&l, 0x7U) == 0U);
}

static void test_done_cancel_independent(void)
{
    can_tx_ledger_t l;

    printf("case: done and cancel masks are independent\n");
    can_tx_ledger_reset(&l);
    can_tx_ledger_mark(&l, 0x3U);

    CHECK(can_tx_ledger_take_done(&l, 0x1U) == 0x1U);
    CHECK(can_tx_ledger_pending(&l) == 0x2U);
    CHECK(can_tx_ledger_take_cancel(&l, 0x1U) == 0U);
    CHECK(can_tx_ledger_take_cancel(&l, 0x2U) == 0x2U);
    CHECK(can_tx_ledger_pending(&l) == 0U);
}

static void test_multiple_slots(void)
{
    can_tx_ledger_t l;

    printf("case: multiple slots in one callback\n");
    can_tx_ledger_reset(&l);
    can_tx_ledger_mark(&l, 0x1U);
    can_tx_ledger_mark(&l, 0x2U);
    can_tx_ledger_mark(&l, 0x4U);

    CHECK(can_tx_ledger_take_done(&l, 0x5U) == 0x5U);
    CHECK(can_tx_ledger_pending(&l) == 0x2U);
    CHECK(can_tx_ledger_take_done(&l, 0x5U) == 0U);
    CHECK(can_tx_ledger_take_done(&l, 0x2U) == 0x2U);
    CHECK(can_tx_ledger_pending(&l) == 0U);
}

static void test_take_all_cancel(void)
{
    can_tx_ledger_t l;

    printf("case: abort/disable takes all pending as cancelled\n");
    can_tx_ledger_reset(&l);
    can_tx_ledger_mark(&l, 0x4U);
    can_tx_ledger_mark(&l, 0x1U);

    CHECK(can_tx_ledger_take_all_cancel(&l) == 0x5U);
    CHECK(can_tx_ledger_pending(&l) == 0U);
    CHECK(can_tx_ledger_take_all_cancel(&l) == 0U);

    /* A done/cancel mask after the drain must not resurrect anything. */
    CHECK(can_tx_ledger_take_done(&l, 0x7U) == 0U);
    CHECK(can_tx_ledger_take_cancel(&l, 0x7U) == 0U);
}

static void test_reset_and_null(void)
{
    can_tx_ledger_t l;

    printf("case: reset and NULL tolerance\n");
    can_tx_ledger_reset(&l);
    can_tx_ledger_mark(&l, 0x7U);
    can_tx_ledger_reset(&l);
    CHECK(can_tx_ledger_pending(&l) == 0U);
    CHECK(can_tx_ledger_take_done(&l, 0x7U) == 0U);

    can_tx_ledger_reset(NULL);
    can_tx_ledger_mark(NULL, 0x1U);
    CHECK(can_tx_ledger_pending(NULL) == 0U);
    CHECK(can_tx_ledger_take_done(NULL, 0x1U) == 0U);
    CHECK(can_tx_ledger_take_cancel(NULL, 0x1U) == 0U);
    CHECK(can_tx_ledger_take_all_cancel(NULL) == 0U);
}

int main(void)
{
    failures = 0;

    test_mark_and_pending();
    test_sticky_bits_are_gated();
    test_done_cancel_independent();
    test_multiple_slots();
    test_take_all_cancel();
    test_reset_and_null();

    if (failures != 0)
    {
        printf("FAIL: %d check(s) failed\n", failures);
        return 1;
    }

    printf("PASS\n");
    return 0;
}
