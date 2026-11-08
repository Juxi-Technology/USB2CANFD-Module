#ifndef JUXI_FAULT_H
#define JUXI_FAULT_H

#ifdef __cplusplus
extern "C"
{
#endif

#include <stdint.h>

/*
 * [Phase 28] CPU 异常（NMI/HardFault/MemManage/BusFault/UsageFault）与
 * configASSERT 的现场记录。
 *
 * 旧实现是裸 while(1)：IWDG 尚未启动时永久挂死，启动后也只是静默复位，
 * 没有 PC/状态寄存器可查。现在统一记录到 .noinit（启动代码不清零，
 * NVIC_SystemReset 后仍在），由调试器读取：
 *
 *   g_fault_record.magic == FAULT_RECORD_MAGIC ("FLTR") 才表示记录完整；
 *   记录器在写入前先把 magic 清零，写完字段并 __DSB() 后才写回 magic，
 *   因此异步复位落在写入中途时不会留下“看似完整”的混合现场。
 *   kind == FAULT_KIND_CPU    异常：vector 为 IPSR 异常号，pc/lr/psr/sp
 *                             为硬件压栈帧，cfsr/hfsr/mmfar/bfar 为 SCB
 *                             故障状态（MMFAR/BFAR 是否有效看 CFSR 的
 *                             MMARVALID/BFARVALID）。
 *   kind == FAULT_KIND_ASSERT configASSERT：file 为 __FILE__ 指针（Flash
 *                             地址，可用 arm-none-eabi-addr2line 或 map
 *                             文件定位），line 为行号，pc 为断言点返回地址，
 *                             vector 为当时 IPSR（0 = 线程上下文）。
 *
 * 记录完成后按与 Error_Handler 相同的复位环策略处理：连续软复位未达
 * RESET_LOOP_THRESHOLD 时 NVIC_SystemReset()；达到阈值则诊断停车
 * （喂 IWDG + 慢闪 LEDRDY），保留现场给调试器。
 */
#define FAULT_RECORD_MAGIC 0x464C5452UL /* "FLTR" */
#define FAULT_KIND_CPU 1U
#define FAULT_KIND_ASSERT 2U

typedef struct
{
	uint32_t kind;
	uint32_t vector;
	uint32_t cfsr;
	uint32_t hfsr;
	uint32_t mmfar;
	uint32_t bfar;
	uint32_t pc;
	uint32_t lr;
	uint32_t psr;
	uint32_t sp;
	uint32_t exc_return;
	uint32_t file;
	uint32_t line;
	uint32_t magic;
} fault_record_t;

extern volatile fault_record_t g_fault_record;

/* stm32g4xx_it.c 的 naked 异常入口按 EXC_RETURN 选择 MSP/PSP 后跳转。
 * frame 指向硬件压栈的 {r0,r1,r2,r3,r12,lr,pc,xpsr}；不返回。 */
void fault_handler_c(uint32_t *frame, uint32_t exc_return) __attribute__((noreturn));

/* configASSERT 回调（FreeRTOSConfig.h）。不返回。 */
void vAssertCalled(const char *pcFile, unsigned long ulLine) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif

#endif
