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

/*
 * [Phase 21] Freeze the IWDG while a debugger halts the core. Defaults to 1
 * so single-stepping does not trip the watchdog; production builds may pass
 * -DJUXI_IWDG_DEBUG_FREEZE=0 to keep the watchdog running under a debugger.
 * This only changes debugger-halt behaviour, not normal operation.
 */
#ifndef JUXI_IWDG_DEBUG_FREEZE
#define JUXI_IWDG_DEBUG_FREEZE 1
#endif

#define WATCHDOG_LSI_HZ 32000U
#define WATCHDOG_PRESCALER 32U
#define WATCHDOG_RELOAD 4999U

/* IWDG_PR: 0=/4, 1=/8, 2=/16, 3=/32, 4=/64, 5=/128, 6=/256 */
#define WATCHDOG_PR_VALUE 3U

/* 已 require 的任务心跳必须在这个窗口内更新过；各任务的最长正常空闲
 * 唤醒周期为 100 ms（canrx 50 ms），1000 ms 给调度抖动留出 10 倍余量。
 * 任一任务卡死 -> 过期 -> 停止喂狗 -> 最迟 5 s 复位。 */
#define WATCHDOG_HEARTBEAT_STALE_MS 1000U

/* [Phase 21] 启动宽限期：从 StartDefaultTask 第一次 service 起算。
 * 任务创建成功到第一次被调度之间可能隔着较长的初始化（USB/CAN/HAL），
 * 宽限期内无条件喂狗；宽限期结束后仍未记心跳的 required 任务按过期处理。 */
#define WATCHDOG_STARTUP_GRACE_MS 2000U

#if (WATCHDOG_PRESCALER * (WATCHDOG_RELOAD + 1U) != \
     (WATCHDOG_LSI_HZ * 5U))
#error "IWDG timeout is not 5 s: check LSI/prescaler/reload"
#endif

static volatile uint8_t watchdog_started;
/* [Phase 21] 按需覆盖掩码。main 在调度器启动前写一次；调度器启动后只有
 * StartDefaultTask 会 require/release（安全模式释放 CAN 任务）。单一写者，
 * 32 位对齐读写在 Cortex-M4 上是原子的。 */
static volatile uint32_t watchdog_required_mask;
/* 每路心跳的时间戳（SysTick，ms）。每个元素只有一个写者，
 * 32 位对齐读写在 Cortex-M4 上是原子的；watchdog_service() 只读。 */
static volatile uint32_t heartbeat_ms[WD_TASK_COUNT];

/* [Phase 21] 调试器监控快照：service() 每次更新，始终被引用，不会被
 * --gc-sections 丢弃。位定义与 watchdog_task_t 一致。 */
volatile uint32_t watchdog_required_mask_mon;
volatile uint32_t watchdog_stale_mask_mon;

static uint8_t service_started;
static uint32_t service_start_ms;

void watchdog_init(void)
{
#if JUXI_IWDG_ENABLE
#if JUXI_IWDG_DEBUG_FREEZE
    DBGMCU->APB1FZR1 |= DBGMCU_APB1FZR1_DBG_IWDG_STOP;
#endif

    /* 必须先写 0xCCCC 启动 IWDG：LSI 由此时才自动打开，PR/RLR 的同步
     * 标志 PVU/RVU 才可能清零。先配置后启动会在上电时死等 PVU（LSI 关
     * 着），且发生在 GPIO/LED 初始化之前，表现为整板无反应。顺序与 ST
     * HAL 的 HAL_IWDG_Init() 一致。 */
    IWDG->KR = 0xCCCCU; /* start; LSI is enabled automatically */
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
    IWDG->KR = 0xAAAAU; /* reload with the new timeout */

    watchdog_started = 1U;
#endif
}

uint8_t watchdog_is_enabled(void)
{
    return watchdog_started;
}

// [Phase 23] 诊断停车模式专用：CPU 已停在 Error_Handler/栈溢出钩子的
// 不可恢复路径，正常心跳策略不再适用。直接喂 IWDG，让调试器可以挂在
// 现场而不是每 5 s 被复位。正常代码路径不得调用。
void watchdog_park_feed(void)
{
#if JUXI_IWDG_ENABLE
    if (watchdog_started != 0U)
        IWDG->KR = 0xAAAAU;
#endif
}

void watchdog_require(watchdog_task_t task)
{
    uint32_t idx = (uint32_t)task;

    if (idx < (uint32_t)WD_TASK_COUNT)
        watchdog_required_mask |= (1UL << idx);
}

void watchdog_release(watchdog_task_t task)
{
    uint32_t idx = (uint32_t)task;

    if (idx < (uint32_t)WD_TASK_COUNT)
        watchdog_required_mask &= ~(1UL << idx);
}

void watchdog_note(watchdog_task_t task)
{
    uint32_t idx = (uint32_t)task;

    if (idx < (uint32_t)WD_TASK_COUNT)
        heartbeat_ms[idx] = osKernelGetTickCount();
}

void watchdog_service(void)
{
#if JUXI_IWDG_ENABLE
    uint32_t now;
    uint32_t mask;
    uint32_t stale;
    uint32_t i;

    if (watchdog_started == 0U)
        return;

    now = osKernelGetTickCount();

    if (service_started == 0U)
    {
        service_started = 1U;
        service_start_ms = now;
    }

    /* 启动宽限期：默认任务已经存活并开始巡检，但 USB/CAN 任务可能尚未
     * 获得第一次调度。无条件喂狗，避免合法启动被误判。 */
    if ((uint32_t)(now - service_start_ms) < WATCHDOG_STARTUP_GRACE_MS)
    {
        IWDG->KR = 0xAAAAU;
        return;
    }

    /* 只检查“已 require”的任务。全部降级时 mask == 0，此时仍然喂狗：
     * 调用者（StartDefaultTask）本身存活，设备应保持可诊断，而不是
     * 进入 5 s 复位循环。 */
    mask = watchdog_required_mask;
    stale = 0U;
    for (i = 0U; i < (uint32_t)WD_TASK_COUNT; i++)
    {
        uint32_t bit = (1UL << i);

        if ((mask & bit) == 0U)
            continue;

        /* 时间戳 0 表示任务创建后从未记过心跳（调度器启动后 tick 很快
         * 就会 > 0）；宽限期后直接视为过期。 */
        if ((heartbeat_ms[i] == 0U) ||
            ((uint32_t)(now - heartbeat_ms[i]) >
             WATCHDOG_HEARTBEAT_STALE_MS))
            stale |= bit;
    }

    watchdog_required_mask_mon = mask;
    watchdog_stale_mask_mon = stale;

    if (stale == 0U)
        IWDG->KR = 0xAAAAU;
#endif
}
