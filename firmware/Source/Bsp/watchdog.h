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
 * 启动时机：在 main() 中 HAL_Init() 之后、SystemClock_Config() 之前调用
 * 一次，把 HAL/时钟/USB/CAN/RTOS 启动失败也纳入 5 s 覆盖范围。
 * can_init() 里的旧调用点保留但用 watchdog_is_enabled() 保护，正常构建
 * 不会重复初始化。
 *
 * 喂狗策略：[Phase 21] 心跳从固定五路改为“按需覆盖”掩码：
 *   - 启动流程在任务创建成功后调用 watchdog_require(WD_TASK_x)；
 *     创建失败的任务调用 watchdog_release()，不再要求其心跳。
 *   - 各任务在自己的周期点调用 watchdog_note(WD_TASK_x)。
 *   - StartDefaultTask 每 100 ms 调用 watchdog_service()；只有所有
 *     “已 require”的任务心跳都在 WATCHDOG_HEARTBEAT_STALE_MS（1000 ms）
 *     内更新过，才写 IWDG->KR=0xAAAA。
 *   - 没有任何任务被 require 时（全部降级）仍然喂狗：此时喂狗者本身
 *     存活，设备保持 USB 可诊断，而不是进入 5 s 复位循环。
 *   - 启动后 WATCHDOG_STARTUP_GRACE_MS（2000 ms）宽限期内无条件喂狗，
 *     给刚创建的任务第一次调度的机会；宽限期后，从未记过心跳的
 *     required 任务视为过期。
 *
 * 优先级：[Phase 21] StartDefaultTask 从 osPriorityNormal(24) 提高到
 * osPriorityHigh(40)，高于 canrxTask/cantxTask(33) 与 usbtx/usbrx(34)。
 * canrxTask 在持续 RX 时内层循环可以长时间不阻塞；若喂狗任务优先级更低，
 * 会被无限期饿死，导致正常系统被 IWDG 复位。40 比现有最高应用任务高
 * 6 级，为未来优先级调整留出余量；该任务每 100 ms 只运行几微秒，抢占
 * 开销可忽略。
 *
 * 心跳时间戳使用 osKernelGetTickCount()（SysTick）而不是 HAL_GetTick()
 * （TIM15）：TIM15 停止时 HAL tick 会冻结，所有心跳看起来“永远新鲜”，
 * IWDG 将失去作用；SysTick 停止时调度器本身也停止，watchdog_service()
 * 不再被调用，IWDG 仍会复位。
 *
 * 调试器注意：watchdog_init() 置 DBGMCU->APB1FZR1 的 DBG_IWDG_STOP，
 * 由 JUXI_IWDG_DEBUG_FREEZE 宏控制（默认 1，调试友好）。量产构建可设
 * -DJUXI_IWDG_DEBUG_FREEZE=0，使调试器 halt 时 IWDG 继续运行。该位只
 * 影响调试器 halt 场景，不改变正常运行行为。
 */
typedef enum
{
  WD_TASK_CANRX = 0,
  WD_TASK_DEFAULT,
  WD_TASK_USBTX,
  WD_TASK_USBRX,
  WD_TASK_CANTX,
  /* [Phase 30] USB CDC #2 <-> USART1 bridge task. */
  WD_TASK_UART,
  WD_TASK_COUNT
} watchdog_task_t;

void watchdog_init(void);

/*
 * [Phase 23] 诊断停车模式专用：直接写 IWDG 重装寄存器，绕过心跳策略。
 * 只能在不可恢复的错误路径（Error_Handler / 栈溢出钩子）进入的永久
 * 循环里调用，让调试器可以挂在现场；正常任务代码不得调用。
 */
void watchdog_park_feed(void);

/* [Phase 21] 按需覆盖：只有 require 过的任务参与心跳新鲜度检查。
 * 调用点在创建对应任务成功/失败之后；必须在开始周期性 service 之前完成
 * （main 在调度器启动前 require DEFAULT，StartDefaultTask 在创建 USB/CAN
 * 任务后 require 其余各路）。 */
void watchdog_require(watchdog_task_t task);
void watchdog_release(watchdog_task_t task);

/* 更新一路心跳时间戳。可在任意任务上下文调用；未 require 的任务也可
 * 记录，释放后记录不会影响喂狗。 */
void watchdog_note(watchdog_task_t task);

/* 由 StartDefaultTask 周期调用；所有 required 心跳新鲜时才喂狗。 */
void watchdog_service(void);

uint8_t watchdog_is_enabled(void);

#ifdef __cplusplus
}
#endif

#endif /* JUXI_WATCHDOG_H */
