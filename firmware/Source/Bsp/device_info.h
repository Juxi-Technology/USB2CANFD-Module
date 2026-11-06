#ifndef JUXI_DEVICE_INFO_H
#define JUXI_DEVICE_INFO_H

#ifdef __cplusplus
extern "C"
{
#endif

#include <stdint.h>

#include "slcan_bin.h"

/* 固件版本通过 0x8A 的 fw_version[8] 上报（ASCII，NUL 填充）。 */
#define JUXI_FW_VERSION "0.7.0"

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
 * 填充 0x8A 设备信息。只在调度器启动后、任务上下文调用
 * （内部调用 osThreadGetStackSpace/xPortGetFreeHeapSize）。
 */
void device_info_fill(slcan_bin_device_info_t *info);

#ifdef __cplusplus
}
#endif

#endif /* JUXI_DEVICE_INFO_H */
