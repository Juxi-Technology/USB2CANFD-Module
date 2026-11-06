//
// system: initialize system clocks and other core peripherals
//

#include "system.h"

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
