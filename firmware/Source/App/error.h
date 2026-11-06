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
	ERR_MAX
} error_t;


// Prototypes
void error_assert(error_t err);
uint32_t error_timestamp(error_t err);
uint32_t error_last_timestamp(void);
uint8_t error_occurred(error_t err);
uint32_t error_reg(void);


#endif /* INC_ERROR_H_ */
