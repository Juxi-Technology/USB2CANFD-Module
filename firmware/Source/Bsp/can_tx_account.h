#ifndef JUXI_CAN_TX_ACCOUNT_H
#define JUXI_CAN_TX_ACCOUNT_H

#ifdef __cplusplus
extern "C"
{
#endif

#include <stdint.h>

/*
 * [Phase 24] FDCAN TX per-slot pending ledger.
 *
 * TXBTO (transmission occurred) and TXBCF (cancellation finished) are sticky
 * status registers: a bit stays set until the corresponding buffer is reused
 * (TXBAR) or the peripheral is re-initialized. A callback may therefore see
 * old bits that were already counted. The ledger records which slots have a
 * submitted-but-not-yet-accounted frame; callers gate the sticky masks with
 * the ledger and clear a slot after counting it once.
 *
 * The module is pure logic (no HAL/RTOS) so the host test exercises the exact
 * firmware code. The caller must serialize access (can.c uses BASEPRI
 * critical sections in task/ISR context).
 */

/* This part has three TX buffers (FDCAN_TX_BUFFER0..2). */
#define CAN_TX_LEDGER_SLOT_MASK 0x7U

typedef struct
{
    uint32_t pending;
} can_tx_ledger_t;

/* Clear all slots (peripheral init/deinit, new session). */
void can_tx_ledger_reset(can_tx_ledger_t *ledger);

/* Mark the slot(s) returned by HAL_FDCAN_GetLatestTxFifoQRequestBuffer(). */
void can_tx_ledger_mark(can_tx_ledger_t *ledger, uint32_t slot_mask);

/* Snapshot of the still-pending slots. */
uint32_t can_tx_ledger_pending(const can_tx_ledger_t *ledger);

/*
 * Count one completion/cancellation per pending slot present in the given
 * sticky mask. Returns the slots actually taken (and clears them).
 * Bits in the mask that are not pending are ignored (old sticky bits).
 */
uint32_t can_tx_ledger_take_done(can_tx_ledger_t *ledger, uint32_t done_mask);
uint32_t can_tx_ledger_take_cancel(can_tx_ledger_t *ledger, uint32_t cancel_mask);

/* Take every still-pending slot as cancelled (abort/disable path). */
uint32_t can_tx_ledger_take_all_cancel(can_tx_ledger_t *ledger);

#ifdef __cplusplus
}
#endif

#endif /* JUXI_CAN_TX_ACCOUNT_H */
