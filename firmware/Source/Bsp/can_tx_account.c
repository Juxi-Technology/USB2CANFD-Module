//
// [Phase 24] FDCAN TX per-slot pending ledger (pure logic, host-tested).
//

#include "can_tx_account.h"

void can_tx_ledger_reset(can_tx_ledger_t *ledger)
{
    if (ledger == 0)
        return;

    ledger->pending = 0U;
}

void can_tx_ledger_mark(can_tx_ledger_t *ledger, uint32_t slot_mask)
{
    if (ledger == 0)
        return;

    ledger->pending |= (slot_mask & CAN_TX_LEDGER_SLOT_MASK);
}

uint32_t can_tx_ledger_pending(const can_tx_ledger_t *ledger)
{
    if (ledger == 0)
        return 0U;

    return ledger->pending & CAN_TX_LEDGER_SLOT_MASK;
}

uint32_t can_tx_ledger_take_done(can_tx_ledger_t *ledger, uint32_t done_mask)
{
    uint32_t taken;

    if (ledger == 0)
        return 0U;

    taken = done_mask & ledger->pending & CAN_TX_LEDGER_SLOT_MASK;
    ledger->pending &= ~taken;
    return taken;
}

uint32_t can_tx_ledger_take_cancel(can_tx_ledger_t *ledger, uint32_t cancel_mask)
{
    uint32_t taken;

    if (ledger == 0)
        return 0U;

    taken = cancel_mask & ledger->pending & CAN_TX_LEDGER_SLOT_MASK;
    ledger->pending &= ~taken;
    return taken;
}

uint32_t can_tx_ledger_take_all_cancel(can_tx_ledger_t *ledger)
{
    uint32_t taken;

    if (ledger == 0)
        return 0U;

    taken = ledger->pending & CAN_TX_LEDGER_SLOT_MASK;
    ledger->pending = 0U;
    return taken;
}
