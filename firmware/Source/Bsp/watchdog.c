//
// watchdog: independent watchdog (IWDG) start/feed policy
//
// The HAL IWDG module is disabled in stm32g4xx_hal_conf.h and
// stm32g4xx_hal_iwdg.c is not part of this source drop, so the few required
// register writes are implemented here directly. This also keeps the timeout
// calculation visible in one place.
//

#include "watchdog.h"

#include "stm32g4xx_hal.h"

#ifndef JUXI_IWDG_ENABLE
#define JUXI_IWDG_ENABLE 1
#endif

#define WATCHDOG_LSI_HZ 32000U
#define WATCHDOG_PRESCALER 32U
#define WATCHDOG_RELOAD 4999U

/* IWDG_PR: 0=/4, 1=/8, 2=/16, 3=/32, 4=/64, 5=/128, 6=/256 */
#define WATCHDOG_PR_VALUE 3U

/* canrxTask must update its heartbeat at least this often (it wakes every
 * 50 ms even on an idle bus). */
#define WATCHDOG_CANRX_STALE_MS 1000U

#if (WATCHDOG_PRESCALER * (WATCHDOG_RELOAD + 1U) != \
     (WATCHDOG_LSI_HZ * 5U))
#error "IWDG timeout is not 5 s: check LSI/prescaler/reload"
#endif

static volatile uint8_t watchdog_started;
static volatile uint32_t canrx_heartbeat_ms;

void watchdog_init(void)
{
#if JUXI_IWDG_ENABLE
    /* Freeze the counter while the core is halted by a debugger. This only
     * affects debug sessions; production behaviour is unchanged. */
    DBGMCU->APB1FZR1 |= DBGMCU_APB1FZR1_DBG_IWDG_STOP;

    IWDG->KR = 0x5555U; /* enable PR/RLR writes */
    while ((IWDG->SR & IWDG_SR_PVU) != 0U)
    {
    }
    IWDG->PR = WATCHDOG_PR_VALUE;
    while ((IWDG->SR & IWDG_SR_PVU) != 0U)
    {
    }
    IWDG->RLR = WATCHDOG_RELOAD;
    while ((IWDG->SR & IWDG_SR_RVU) != 0U)
    {
    }

    IWDG->KR = 0xAAAAU; /* reload before starting */
    IWDG->KR = 0xCCCCU; /* start; LSI is enabled automatically */

    watchdog_started = 1U;
#endif
}

uint8_t watchdog_is_enabled(void)
{
    return watchdog_started;
}

void watchdog_note_canrx(void)
{
    canrx_heartbeat_ms = HAL_GetTick();
}

void watchdog_service(void)
{
#if JUXI_IWDG_ENABLE
    uint32_t now;

    if (watchdog_started == 0U)
        return;

    now = HAL_GetTick();

    /* Do not keep a dead canrxTask alive: if its heartbeat is stale, skip the
     * reload and let the IWDG reset the MCU. */
    if ((uint32_t)(now - canrx_heartbeat_ms) > WATCHDOG_CANRX_STALE_MS)
        return;

    IWDG->KR = 0xAAAAU;
#endif
}
