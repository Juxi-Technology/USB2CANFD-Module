//
// Error: handling / reporting of system errors
//

#include "error.h"


// Private variables
static uint32_t err_reg = 0;
static uint32_t err_time[ERR_MAX] = {0};
static uint32_t err_last_time = 0;


// Assert an error: sets err register bit and records timestamp
void error_assert(error_t err)
{
    uint32_t now;
    uint32_t primask;

    // Return on invalid error
	if(err >= ERR_MAX)
		return;

    now = HAL_GetTick();

    // [Phase 23] 多任务/ISR 并发置位不同错误时，err_reg 的读-改-写不是
    // 原子的，会丢失诊断位。PRIMASK 保存/恢复在调度器启动前后以及 ISR
    // 上下文都安全；临界区只包住几处写。
    primask = __get_PRIMASK();
    __disable_irq();

    // Record time at which error was reported
	err_time[err] = now;

    // Record time of latest error that occurred
    err_last_time = now;

    // Set error bit in register
	err_reg |= (1UL << err);

    if (primask == 0U)
        __enable_irq();
}


// Get the systick at which an error last occurred, or 0 otherwise
uint32_t error_timestamp(error_t err)
{
    // Return on invalid error
	if(err >= ERR_MAX)
		return 0;

	return err_time[err];
}


// Return timestamp of last asserted error or 0 if none asserted
uint32_t error_last_timestamp(void)
{
    return err_last_time;
}


// Returns 1 if the error has occurred since boot
uint8_t error_occurred(error_t err)
{
    // Return on invalid error    
	if(err >= ERR_MAX)
		return 0;

	return (err_reg & (1 << err)) > 0;
}


// Return value of error register
uint32_t error_reg(void)
{
	return err_reg;
}
