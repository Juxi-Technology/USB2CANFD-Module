#ifndef JUXI_DEVICE_INFO_H
#define JUXI_DEVICE_INFO_H

#ifdef __cplusplus
extern "C"
{
#endif

#include <stdint.h>

#include "juxi_brand.h"
#include "slcan_bin.h"

/*
 * 0x8A 的 fw_version[8] 使用 JUXI_REPORTED_FW_VERSION（App/juxi_brand.h）：
 *   product -> "1.0.0"
 *   compat  -> "1.0.0.0"（与上游 WeAct V 响应一致）
 */

/*
 * 在 main() 最开头、HAL_Init() 之前调用：读取 RCC->CSR 的复位标志，
 * 保存原始值与解码后的位掩码到 .noinit，然后清 RMVF。
 * 必须先读后清，否则历史复位标志会叠加到本次启动。
 */
void device_info_init(void);

/* 最近一次启动捕获的复位原因（SLCAN_BIN_RESET_CAUSE_*）与原始 RCC->CSR。 */
uint8_t device_info_reset_cause(void);
uint32_t device_info_reset_csr(void);

/*
 * [Phase 21] 连续 IWDG 复位计数（保存在 .noinit）：
 *   - device_info_init() 在读取 RCC->CSR 后更新：本次是 IWDG 复位则 +1，
 *     其它复位源清零；上电/魔数失效时从 0 或 1 重新开始。
 *   - main() 在 streak >= 3 时进入安全模式。
 *   - device_info_boot_guard_tick() 由 StartDefaultTask 周期调用：正常模式
 *     下 uptime >= 60 s 后把 streak 清零；安全模式本启动周期内不主动清零。
 *     注意：任何非 IWDG 复位（软件复位、引脚复位、上电）都会按“连续链”
 *     规则把 streak 清零，所以软件复位/重新上电可以退出安全模式；若之后
 *     仍连续发生 IWDG 复位，会重新累计。
 */
uint32_t device_info_iwdg_reset_streak(void);
void device_info_boot_guard_tick(void);

/*
 * [Phase 22] 连续软件复位（Error_Handler）计数，独立 .noinit 记录：
 *   - Error_Handler() 在 NVIC_SystemReset() 前调用 device_info_note_soft_reset()。
 *   - device_info_init() 在本次不是软件复位或魔数失效时清零；本次是软件
 *     复位则保留（含其它来源的 NVIC_SystemReset，魔数有效时）。
 *   - main() 与 IWDG streak 一样在 >= 3 时进入安全模式。
 *   - 正常运行 60 s 后由 device_info_boot_guard_tick() 清零。
 */
void device_info_note_soft_reset(void);
uint32_t device_info_soft_reset_streak(void);

/*
 * 填充 0x8A 设备信息。只在调度器启动后、任务上下文调用
 * （内部调用 osThreadGetStackSpace/xPortGetFreeHeapSize）。
 */
void device_info_fill(slcan_bin_device_info_t *info);

#ifdef __cplusplus
}
#endif

#endif /* JUXI_DEVICE_INFO_H */
