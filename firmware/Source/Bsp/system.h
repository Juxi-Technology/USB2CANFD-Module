#ifndef _SYSTEM_H
#define _SYSTEM_H

#include "main.h"

void system_irq_enable(void);
void system_irq_disable(void);
void system_hex32(char *out, uint32_t val);

/*
 * [Phase 21] 运行状态：降级原因与复位循环保护的安全模式。
 *
 * 这些标志只用于本机行为与调试器观察；对主机可见的语义通过 error_reg()
 * 的 ERR_TASKCREATE / ERR_SAFE_MODE 位（ASCII 'V'/'E'）体现，0x8A 的
 * 线格式不变（reset_cause 仍显示本次启动的 RCC->CSR 原因）。
 */
#define SYSTEM_DEGRADED_USB (1UL << 0)
#define SYSTEM_DEGRADED_CAN (1UL << 1)
#define SYSTEM_DEGRADED_SAFE_MODE (1UL << 2)
/* [Phase 30] USART1 / USB-UART bridge failed to start. */
#define SYSTEM_DEGRADED_UART (1UL << 3)

/* 记录一项降级原因（可多次调用，按位或）。任务上下文调用。 */
void system_mark_degraded(uint32_t reason);
uint32_t system_degraded_reason(void);
uint8_t system_is_degraded(void);

/*
 * 安全模式：连续 IWDG 复位达到阈值时由 main() 在启动早期进入。
 * 行为：CAN 初始化但 can_enable() 恒拒绝（不会发送）；CAN/USB 任务继续
 * 运行，若健康则 USB 诊断仍可读，但看门狗只监督默认任务（喂狗者），
 * 避免任一应用任务卡死导致机器人反复复位。退出见
 * device_info_boot_guard_tick() 的 60 s 清零与非 IWDG 复位规则。
 */
void system_enter_safe_mode(void);
uint8_t system_is_safe_mode(void);

/*
 * [Phase 23] 连续复位阈值：IWDG 复位/软件复位（Error_Handler、栈溢出、
 * [Phase 28] 起还包括 CPU 异常与 configASSERT）连续达到该次数后停止
 * 复位，进入诊断停车。阈值同时用于 main() 的安全模式判断。
 */
#define RESET_LOOP_THRESHOLD 3U

/*
 * [Phase 28] 诊断停车（原 main.c 内部函数，移出以共用于 fault.c）：
 * 关中断后循环喂 IWDG 并慢闪 LEDRDY，保留 .noinit 现场给调试器。
 * 只能在不可恢复路径（Error_Handler/栈溢出/异常/断言）调用；不返回。
 */
void system_park_forever(void) __attribute__((noreturn));

/*
 * [Phase 28] 启用 CRS，用 USB SOF（1 kHz）自动微调 HSI48。
 * USB FS 时钟来自 HSI48（usbd_conf.c: RCC_USBCLKSOURCE_HSI48）；此前
 * 未启用 CRS，HSI48 在温度/电压变化下可能超出 USB ±0.25% 要求。
 * 必须在 SystemClock_Config() 打开 HSI48 之后、USB 初始化之前调用。
 * 未连接 USB 时没有 SOF，CRS 不调整，HSI48 退回自身精度。
 */
void system_crs_init(void);

#endif
