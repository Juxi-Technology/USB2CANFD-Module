#ifndef __ERROR_H_
#define __ERROR_H_

#include "main.h"

// Error flags, value is bit position in the error register
typedef enum _error_t
{
	ERR_PERIPHINIT = 0,
	ERR_USBTX_BUSY,
	ERR_CAN_TXFAIL,
	ERR_CANRXFIFO_OVERFLOW,
	ERR_FULLBUF_CANTX,
	ERR_FULLBUF_USBRX,
	ERR_FULLBUF_USBTX,
	ERR_NULLBUF_USBTX,
	// [Phase 15] usbrxTask 的 pvPortMalloc() 失败（堆耗尽/碎片）。
	// 追加在末尾，保持已有错误位不变。
	ERR_NULLBUF_USBRX,
	// [Phase 16] USB TX 消费端在 5 s 内始终无法提交（BUSY/FAIL）而丢弃
	// 一个已合并缓冲。追加在末尾，已有错误位不变。
	ERR_USBTX_DROP,
	// [Phase 21] osThreadNew() 返回 NULL（USB/CAN/默认/LED 任务）。
	// USB/CAN 任务创建失败时对应心跳不参与监督并置降级；默认任务失败
	// 直接软复位；LED 任务失败只记录。追加在末尾，已有错误位不变。
	ERR_TASKCREATE,
	// [Phase 21] 连续 IWDG 复位达到阈值后进入安全模式：CAN 保持关闭、
	// 不参与心跳监督，仅保留 USB 诊断。追加在末尾。
	ERR_SAFE_MODE,
	ERR_MAX
} error_t;


// Prototypes
void error_assert(error_t err);
uint32_t error_timestamp(error_t err);
uint32_t error_last_timestamp(void);
uint8_t error_occurred(error_t err);
uint32_t error_reg(void);


#endif /* INC_ERROR_H_ */
