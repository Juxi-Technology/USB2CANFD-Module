//
// system: initialize system clocks and other core peripherals
//

#include "system.h"
#include "board.h"
#include "watchdog.h"

#include "stm32g4xx_ll_bus.h"
#include "stm32g4xx_ll_crs.h"

/*
 * [Phase 21] 降级原因与安全模式。写操作全部发生在任务上下文
 * （StartDefaultTask 初始化阶段或 main 调度器启动前），读操作可以来自
 * usbrxTask（can_enable() 的安全模式检查）；volatile 足够，不需要临界区。
 */
static volatile uint32_t system_degraded;
static volatile uint8_t system_safe_mode;

void system_mark_degraded(uint32_t reason)
{
	system_degraded |= reason;
}

uint32_t system_degraded_reason(void)
{
	return system_degraded;
}

uint8_t system_is_degraded(void)
{
	return (system_degraded != 0U) ? 1U : 0U;
}

void system_enter_safe_mode(void)
{
	system_safe_mode = 1U;
}

uint8_t system_is_safe_mode(void)
{
	return system_safe_mode;
}

// Disable all interrupts
void system_irq_disable(void)
{
	__disable_irq();
	__DSB();
	__ISB();
}

// Enable all interrupts
void system_irq_enable(void)
{
	__enable_irq();
}

// Convert a 32-bit value to an ascii hex value
void system_hex32(char *out, uint32_t val)
{
	char *p = out + 8;
	*p-- = 0;
	while (p >= out) {
		uint8_t nybble = val & 0x0F;
		if (nybble < 10)
			*p = '0' + nybble;
		else
			*p = 'A' + nybble - 10;
		val >>= 4;
		p--;
	}
}

/*
 * [Phase 23/28] 诊断停车：连续复位达到阈值后不再复位，喂 IWDG 并慢闪
 * LEDRDY，保留 .noinit 现场给调试器。原为 main.c 内部函数，Phase 28
 * 移到这里供 fault.c（CPU 异常/configASSERT）共用。
 *
 * 停车循环运行在异常/中断栈（MSP）或已经 __disable_irq() 的上下文，
 * 不使用 FreeRTOS/newlib；watchdog_park_feed() 绕过心跳策略直接写 IWDG。
 */
void system_park_forever(void)
{
	__disable_irq();

	for (;;)
	{
		watchdog_park_feed();
		BOARD_LEDRDY_TOGGLE();
		/* 粗略 ~100 ms 忙等：停车模式没有可用的 RTOS tick/HAL_Delay。 */
		for (volatile uint32_t i = 0U; i < 2000000U; i++)
		{
			__NOP();
		}
	}
}

/*
 * [Phase 28] HSI48 + CRS：用 USB SOF（1 kHz）自动微调 USB FS 时钟。
 *
 * 只写 CFGR 的 RELOAD/FELIM/SYNCDIV/SYNCSRC/SYNCPOL，不动 CR.TRIM
 * （工厂校准值）；开启 AUTOTRIMEN 后由 CRS 自己调整 TRIM。
 * 未连接 USB 时没有 SOF，CRS 不调整，HSI48 按自身精度运行。
 */
void system_crs_init(void)
{
	LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_CRS);

	LL_CRS_SetSyncSignalSource(LL_CRS_SYNC_SOURCE_USB);
	LL_CRS_SetSyncPolarity(LL_CRS_SYNC_POLARITY_RISING);
	LL_CRS_SetSyncDivider(LL_CRS_SYNC_DIV_1);
	LL_CRS_SetReloadCounter(LL_CRS_RELOADVALUE_DEFAULT);
	LL_CRS_SetFreqErrorLimit(LL_CRS_ERRORLIMIT_DEFAULT);

	LL_CRS_EnableAutoTrimming();
	LL_CRS_EnableFreqErrorCounter();
}
