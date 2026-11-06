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
#include "cmsis_os.h"

#ifndef JUXI_IWDG_ENABLE
#define JUXI_IWDG_ENABLE 1
#endif

#define WATCHDOG_LSI_HZ 32000U
#define WATCHDOG_PRESCALER 32U
#define WATCHDOG_RELOAD 4999U

/* IWDG_PR: 0=/4, 1=/8, 2=/16, 3=/32, 4=/64, 5=/128, 6=/256 */
#define WATCHDOG_PR_VALUE 3U

/* [Phase 20] 五路任务心跳都必须在这个窗口内更新过；各任务的最长空闲
 * 唤醒周期为 100 ms（canrx 50 ms），1000 ms 给调度抖动留出 10 倍余量。
 * 任一任务卡死 -> 过期 -> 停止喂狗 -> 最迟 5 s 复位。 */
#define WATCHDOG_HEARTBEAT_STALE_MS 1000U

#if (WATCHDOG_PRESCALER * (WATCHDOG_RELOAD + 1U) != \
     (WATCHDOG_LSI_HZ * 5U))
#error "IWDG timeout is not 5 s: check LSI/prescaler/reload"
#endif

static volatile uint8_t watchdog_started;
/* [Phase 20] 每路心跳的时间戳（SysTick，ms）。每个元素只有一个写者，
 * 32 位对齐读写在 Cortex-M4 上是原子的；watchdog_service() 只读。 */
static volatile uint32_t heartbeat_ms[WATCHDOG_HEARTBEAT_COUNT];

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

void watchdog_note(watchdog_heartbeat_t heartbeat)
{
    uint32_t idx = (uint32_t)heartbeat;

    if (idx < (uint32_t)WATCHDOG_HEARTBEAT_COUNT)
        heartbeat_ms[idx] = osKernelGetTickCount();
}

void watchdog_note_canrx(void)
{
    watchdog_note(WATCHDOG_HEARTBEAT_CANRX);
}

void watchdog_service(void)
{
#if JUXI_IWDG_ENABLE
    uint32_t now;
    uint32_t i;

    if (watchdog_started == 0U)
        return;

    now = osKernelGetTickCount();

    /* Do not keep the MCU alive while any supervised task is dead. The
     * heartbeat timestamps start at 0, so before the scheduler has run every
     * task they also compare as stale (boot beyond 5 s resets, as intended). */
    for (i = 0U; i < (uint32_t)WATCHDOG_HEARTBEAT_COUNT; i++)
    {
        if ((uint32_t)(now - heartbeat_ms[i]) > WATCHDOG_HEARTBEAT_STALE_MS)
            return;
    }

    IWDG->KR = 0xAAAAU;
#endif
}
