#ifndef JUXI_WATCHDOG_H
#define JUXI_WATCHDOG_H

#ifdef __cplusplus
extern "C"
{
#endif

#include <stdint.h>

/*
 * 独立看门狗（IWDG）
 *
 * 编译开关：JUXI_IWDG_ENABLE（默认 1）。Makefile 用 `make IWDG=0` 关闭。
 *
 * 时钟：STM32G431 的 LSI 典型值 32 kHz（WeAct-USB2CANFDV2.ioc:
 * RCC.LSI_VALUE=32000），不是 40 kHz。分频 /32 -> 1 kHz 计数：
 *   t = (4 * 2^PR) * (RLR + 1) / f_LSI
 *     = 32 * (4999 + 1) / 32000 = 5.000 s
 * LSI 有温度/工艺偏差，实际超时可能在约 ±5% 范围内变化；5 s 是按标称值
 * 计算的设计值，实机应留出裕量。
 *
 * 启动时机：[Phase 20] 在 main() 中 HAL_Init() 之后、SystemClock_Config()
 * 之前调用一次，把 HAL/时钟/USB/CAN/RTOS 启动失败也纳入 5 s 覆盖范围。
 * can_init() 里的旧调用点保留但用 watchdog_is_enabled() 保护，正常构建
 * 不会重复初始化。启动到第一次成功喂狗必须在 5 s 内完成。
 *
 * 喂狗策略：[Phase 20] 五路心跳——canrxTask、StartDefaultTask、
 * usbtxTask、usbrxTask、cantxTask。只有 watchdog_service() 观察到
 * 所有心跳都在 WATCHDOG_HEARTBEAT_STALE_MS（1000 ms）内更新过，才写
 * IWDG->KR=0xAAAA。任一任务卡死/长期得不到调度 -> 心跳过期 ->
 * 最迟 5 s 内复位。各任务即使空闲也必须周期性唤醒并记心跳：
 *   - canrxTask 每 50 ms 超时唤醒；
 *   - StartDefaultTask 每 100 ms 循环；
 *   - usbtxTask 的 xQueuePeek 超时 100 ms；
 *   - usbrxTask 的 xQueueReceive 超时 10 ms（autobaud 扫描内部补记）；
 *   - cantxTask 的信号量等待改为 100 ms 超时。
 *
 * 心跳时间戳使用 osKernelGetTickCount()（SysTick）而不是 HAL_GetTick()
 * （TIM15）：TIM15 停止时 HAL tick 会冻结，所有心跳看起来“永远新鲜”，
 * IWDG 将失去作用；SysTick 停止时调度器本身也停止，watchdog_service()
 * 不再被调用，IWDG 仍会复位。
 *
 * 调试器注意：watchdog_init() 置 DBGMCU->APB1FZR1 的 DBG_IWDG_STOP，
 * 调试器 halt 内核时 IWDG 冻结（避免单步时被复位）。因此“断点挂起内核”
 * 不会触发 5 s 复位；要验证任务心跳，请在调试器中 suspend 单个 RTOS 任务
 * 后继续运行，或临时清除该位。
 */
typedef enum
{
  WATCHDOG_HEARTBEAT_CANRX = 0,
  WATCHDOG_HEARTBEAT_DEFAULT,
  WATCHDOG_HEARTBEAT_USBTX,
  WATCHDOG_HEARTBEAT_USBRX,
  WATCHDOG_HEARTBEAT_CANTX,
  WATCHDOG_HEARTBEAT_COUNT
} watchdog_heartbeat_t;

void watchdog_init(void);
void watchdog_note(watchdog_heartbeat_t heartbeat);
/* 兼容旧调用点；等价于 watchdog_note(WATCHDOG_HEARTBEAT_CANRX)。 */
void watchdog_note_canrx(void);
void watchdog_service(void);
uint8_t watchdog_is_enabled(void);

#ifdef __cplusplus
}
#endif

#endif /* JUXI_WATCHDOG_H */
