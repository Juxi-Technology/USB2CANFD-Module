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
 * 喂狗策略：只有 StartDefaultTask 调用 watchdog_service()，且它要求
 * canrxTask 的心跳在 WATCHDOG_CANRX_STALE_MS 内更新过。因此以下任一情况
 * 都会在 5 s 内复位：
 *   - StartDefaultTask（监控任务）停止运行；
 *   - canrxTask 停止运行或长时间得不到调度；
 *   - 调度器/中断系统整体卡死。
 * usbrxTask / usbtxTask / cantxTask 是事件驱动任务，空闲时合法地永久阻塞，
 * 不能用心跳判断存活；它们不在 IWDG 覆盖范围内（见 docs/10）。
 */
void watchdog_init(void);
void watchdog_note_canrx(void);
void watchdog_service(void);
uint8_t watchdog_is_enabled(void);

#ifdef __cplusplus
}
#endif

#endif /* JUXI_WATCHDOG_H */
