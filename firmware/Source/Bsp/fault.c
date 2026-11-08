//
// fault: CPU 异常与 configASSERT 现场记录，按复位环策略复位或诊断停车
//

#include "fault.h"
#include "device_info.h"
#include "system.h"

/* 链接脚本符号：RAM 顶端（0x20008000）。用于校验硬件压栈帧。 */
extern uint32_t _estack;

/* [Phase 28 复核] volatile：magic 的“先作废、后写完整”协议依赖访问顺序，
 * GCC -O2 曾把非 volatile 的 magic 提前到字段之前。 */
__attribute__((section(".noinit"))) volatile fault_record_t g_fault_record;

static void fault_terminate(void) __attribute__((noreturn));

/*
 * [Phase 28] 与 Error_Handler()/栈溢出钩子相同的复位环策略：
 * 一次性故障软复位（device_info 的 soft_streak 因此递增）；连续故障
 * 达到 RESET_LOOP_THRESHOLD 后停止复位，喂 IWDG + 慢闪 LEDRDY，把
 * .noinit 现场留给调试器。本函数运行在 MSP 异常栈或已关中断的上下文，
 * 不调用 FreeRTOS/newlib/stdio。
 *
 * 不保留 NVIC_SystemReset() 之后的停车兜底：CMSIS 把
 * __NVIC_SystemReset() 声明为 noreturn 并在内部死循环，兜底不可达。
 */
static void fault_terminate(void)
{
	if (device_info_soft_reset_streak() >= RESET_LOOP_THRESHOLD)
		system_park_forever();

	device_info_note_soft_reset();
	NVIC_SystemReset();
}

void fault_handler_c(uint32_t *frame, uint32_t exc_return)
{
	uint32_t addr = (uint32_t)frame;
	uint32_t pc = 0U;
	uint32_t lr = 0U;
	uint32_t psr = 0U;

	/* 栈溢出或 SP 被踩坏时，硬件压栈帧可能不在 RAM 内；在 HardFault
	 * 里读非法地址会再次 Fault 导致锁死。先做范围检查，只放弃
	 * PC/LR/xPSR，CFSR/HFSR 等寄存器现场仍然记录。
	 * frame = {r0,r1,r2,r3,r12,lr,pc,xpsr}，共 32 B。 */
	if ((addr >= 0x20000000UL) && (addr <= ((uint32_t)&_estack - 32U)) &&
	    ((addr & 0x3UL) == 0U))
	{
		lr = frame[5];
		pc = frame[6];
		psr = frame[7];
	}

	system_irq_disable();

	/* [Phase 28 复核] 先作废旧 magic：异步复位（IWDG/NRST/BOR）落在
	 * 写入中途时，记录不会被误判为完整。volatile 记录保证访问顺序，
	 * 写最终 magic 前的 __DSB() 保证字段已提交到 SRAM。 */
	g_fault_record.magic = 0U;
	g_fault_record.kind = FAULT_KIND_CPU;
	g_fault_record.vector = __get_IPSR();
	g_fault_record.cfsr = SCB->CFSR;
	g_fault_record.hfsr = SCB->HFSR;
	g_fault_record.mmfar = SCB->MMFAR;
	g_fault_record.bfar = SCB->BFAR;
	g_fault_record.pc = pc;
	g_fault_record.lr = lr;
	g_fault_record.psr = psr;
	g_fault_record.sp = addr;
	g_fault_record.exc_return = exc_return;
	g_fault_record.file = 0U;
	g_fault_record.line = 0U;
	__DSB();
	g_fault_record.magic = FAULT_RECORD_MAGIC;

	fault_terminate();
}

void vAssertCalled(const char *pcFile, unsigned long ulLine)
{
	uint32_t sp;

	system_irq_disable();

	/* 当前 SP：线程上下文为 PSP，异常上下文为 MSP。 */
	__asm volatile("mov %0, sp" : "=r"(sp));

	g_fault_record.magic = 0U;
	g_fault_record.kind = FAULT_KIND_ASSERT;
	g_fault_record.vector = __get_IPSR();
	g_fault_record.cfsr = 0U;
	g_fault_record.hfsr = 0U;
	g_fault_record.mmfar = 0U;
	g_fault_record.bfar = 0U;
	g_fault_record.pc = (uint32_t)__builtin_return_address(0);
	g_fault_record.lr = 0U;
	g_fault_record.psr = 0U;
	g_fault_record.sp = sp;
	g_fault_record.exc_return = 0U;
	g_fault_record.file = (uint32_t)pcFile;
	g_fault_record.line = (uint32_t)ulLine;
	__DSB();
	g_fault_record.magic = FAULT_RECORD_MAGIC;

	fault_terminate();
}
