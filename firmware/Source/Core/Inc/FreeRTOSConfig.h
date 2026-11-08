/* USER CODE BEGIN Header */
/*
 * FreeRTOS Kernel V10.3.1
 * Portion Copyright (C) 2017 Amazon.com, Inc. or its affiliates.  All Rights Reserved.
 * Portion Copyright (C) 2019 StMicroelectronics, Inc.  All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of
 * this software and associated documentation files (the "Software"), to deal in
 * the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
 * the Software, and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
 * FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
 * COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
 * IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * http://www.FreeRTOS.org
 * http://aws.amazon.com/freertos
 *
 * 1 tab == 4 spaces!
 */
/* USER CODE END Header */

#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

/*-----------------------------------------------------------
 * Application specific definitions.
 *
 * These definitions should be adjusted for your particular hardware and
 * application requirements.
 *
 * These parameters and more are described within the 'configuration' section of the
 * FreeRTOS API documentation available on the FreeRTOS.org web site.
 *
 * See http://www.freertos.org/a00110.html
 *----------------------------------------------------------*/

/* USER CODE BEGIN Includes */
/* Section where include file can be added */
/* USER CODE END Includes */

/* Ensure definitions are only used by the compiler, and not by the assembler. */
#if defined(__ICCARM__) || defined(__CC_ARM) || defined(__GNUC__)
  #include <stdint.h>
  extern uint32_t SystemCoreClock;
#endif
#ifndef CMSIS_device_header
#define CMSIS_device_header "stm32g4xx.h"
#endif /* CMSIS_device_header */

#define configENABLE_FPU                         0
#define configENABLE_MPU                         0

#define configUSE_PREEMPTION                     1
#define configSUPPORT_STATIC_ALLOCATION          1
#define configSUPPORT_DYNAMIC_ALLOCATION         1
#define configUSE_IDLE_HOOK                      0
#define configUSE_TICK_HOOK                      0
/* [Phase 15] 未定义 -> 2（原默认值 0）。
 *
 * 方法 2 在每次任务切换时检查任务栈底最后 20 B 的 0xA5 填充图案；一旦
 * 被破坏就调用 vApplicationStackOverflowHook()（Core/Src/main.c），把
 * 任务名/标记写入 .noinit 后 NVIC_SystemReset()。方法 1（仅检查 SP 是否
 * 越界）会漏掉“SP 尚在块内但已写穿栈底”的情况，因此用 2。
 *
 * 注意：这是任务切换时的软件检测，不是即时硬件保护；最坏情况下溢出
 * 可能先破坏 heap 再被检测到。代价是任务栈创建时填 0xA5 及每次切换的
 * 少量比较，Flash/时间开销可忽略，RAM 不增加。
 */
#define configCHECK_FOR_STACK_OVERFLOW           2
#define configCPU_CLOCK_HZ                       ( SystemCoreClock )
#define configTICK_RATE_HZ                       ((TickType_t)1000)
/* [Phase 12] 曾评估 56 -> 40（pxReadyTasksLists 可省 16*20 = 320 B），
 * 但 CMSIS-RTOS2 包装层 freertos_os2.h 无条件要求 configMAX_PRIORITIES
 * 必须等于 56（osPriority_t 共 56 级且直接映射为 FreeRTOS 优先级），
 * 否则编译期 #error。本工程全部任务用 osThreadNew 创建，不能关闭该包装。
 * 因此保持 56；实际最高优先级是 osPriorityAboveNormal2 = 34。 */
#define configMAX_PRIORITIES                     ( 56 )
#define configMINIMAL_STACK_SIZE                 ((uint16_t)128)
/* [Phase 7] 20480 -> 19456 (19 KiB).
 * 第一次目标链接（arm-none-eabi-gcc 10.3）在加入复位原因捕获、0x8A 设备
 * 信息和 IWDG 后溢出 RAM 296 B。FreeRTOS heap 是最大的可调静态块；按当前
 * 任务栈/队列/消息池估算稳态占用约 14.6 KiB，19 KiB 仍有余量。实机可用
 * 0x8A 的 heap_free/heap_min 字段验证；若余量不足再回调此值。
 * [Phase 12/13] 早期 14.6 KiB 估算漏计了 newlib reent 和 usbtx/usbrx 的
 * 两块常驻 pvPortMalloc 缓冲。Phase 13 关闭 configUSE_NEWLIB_REENTRANT
 * 后，按 DWARF/heap_4 口径静态需求约 16872 B，19 KiB 余约 2576 B；仍需
 * 上板用 0x8A 验证，不足时按 docs/12 §8.6 调整。 */
#define configTOTAL_HEAP_SIZE                    ((size_t)19456)
#define configMAX_TASK_NAME_LEN                  ( 16 )
#define configUSE_TRACE_FACILITY                 1
#define configUSE_16_BIT_TICKS                   0
#define configUSE_MUTEXES                        1
/* [Phase 12] 8 -> 0：全工程未调用 vQueueAddToRegistry/xQueueAddToRegistry，
 * 队列注册表是纯调试设施。省 8*8 = 64 B .bss。 */
#define configQUEUE_REGISTRY_SIZE                0
#define configUSE_RECURSIVE_MUTEXES              1
#define configUSE_COUNTING_SEMAPHORES            1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION  0
/* USER CODE BEGIN MESSAGE_BUFFER_LENGTH_TYPE */
/* Defaults to size_t for backward compatibility, but can be changed
   if lengths will always be less than the number of bytes in a size_t. */
#define configMESSAGE_BUFFER_LENGTH_TYPE         size_t
/* USER CODE END MESSAGE_BUFFER_LENGTH_TYPE */

/* Co-routine definitions. */
#define configUSE_CO_ROUTINES                    0
#define configMAX_CO_ROUTINE_PRIORITIES          ( 2 )

/* Software timer definitions. */
/* [Phase 12] 1 -> 0：全工程（App/Bsp/Core/USB_Device）没有
 * xTimerCreate/osTimerNew/TimerHandle_t/osTimer 使用，软件定时器只会白白
 * 保留 Timer_TCB(1160 B) + Timer_Stack(1024 B) + 静态 timer 队列(240 B)。
 * 关闭后 timers.c 整体编译为空；依赖它的 CMSIS 包装开关必须同时置 0，
 * 否则 freertos_os2.h/timers.c 会编译期报错：
 *   INCLUDE_xTimerPendFunctionCall、configUSE_OS2_TIMER、
 *   configUSE_OS2_EVENTFLAGS_FROM_ISR（见下方）。
 * osDelay/osKernelGetTickCount/任务通知不依赖软件定时器，行为不变。
 * 以下 configTIMER_* 在 configUSE_TIMERS=0 时不参与编译，保留以便恢复。 */
#define configUSE_TIMERS                         0
#define configTIMER_TASK_PRIORITY                ( 2 )
#define configTIMER_QUEUE_LENGTH                 10
#define configTIMER_TASK_STACK_DEPTH             256

/* The following flag must be enabled only when using newlib */
/* [Phase 13] 1 -> 0：关闭 newlib 的 per-task reent 状态以释放 FreeRTOS heap。
 *
 * 原因：=1 时 TCB_t 内嵌 struct _reent（本工程 DWARF 实测 1064 B），6 个
 * 动态创建的任务（default/ledrdy/cantx/canrx/usbtx/usbrx）各多占 1064 B
 * heap，合计 6384 B。Phase 12 同口径需求约 21704 B > 可用 19448 B
 * （缺口 2256 B）；计入 usbtx/usbrx 两块常驻 pvPortMalloc 缓冲 1552 B
 * 后实际缺口约 3808 B。关闭后 TCB_t 降至 92 B（DWARF 实测），同口径
 * 需求 15320 B，计入两块缓冲后约 16872 B / 19448 B，余量约 2576 B。
 *
 * 约束：=0 后 newlib 使用全局 _impure_ptr（指向 impure_data），stdio/errno/
 * locale 状态不再按任务隔离。本工程只有 App/slcan.c 的 'V'（错误寄存器
 * 非 0 时）和 'E' 命令响应调用 snprintf，且 slcan_parse_str() 只在
 * usbrxTask 上下文执行；ISR 和其他任务不调用 printf/snprintf/scanf/
 * fopen/malloc 等 newlib 接口。今后若在 ISR 或其他任务新增 stdio/errno
 * 使用，必须加锁（专用互斥量）或恢复本选项为 1。
 *
 * 恢复方法：改回 1，并把 configTOTAL_HEAP_SIZE 至少提高到估算需求
 * （Phase 12 口径 21704 B，另加运行时 pvPortMalloc 缓冲与碎片余量）。
 * 注意 CFLAGS 未使用 nano.specs（只在链接阶段使用），应用侧 struct _reent
 * 与 libc_nano 的 _REENT_SMALL 布局并不一致；=0 时 _impure_ptr 保持指向
 * 库自带的 impure_data，避免任务切换把它切到应用侧 1064 B 结构体。 */
#define configUSE_NEWLIB_REENTRANT          0

/* CMSIS-RTOS V2 flags */
#define configUSE_OS2_THREAD_SUSPEND_RESUME  1
#define configUSE_OS2_THREAD_ENUMERATE       1
/* [Phase 12] 与 configUSE_TIMERS=0 配套：本工程未使用 osEventFlags*，
 * 且 xEventGroupSetBitsFromISR() 只在 timers 开启时实现。 */
#define configUSE_OS2_EVENTFLAGS_FROM_ISR    0
#define configUSE_OS2_THREAD_FLAGS           1
/* [Phase 12] 与 configUSE_TIMERS=0 配套：不编译 osTimer* 包装。 */
#define configUSE_OS2_TIMER                  0
#define configUSE_OS2_MUTEX                  1

/* Set the following definitions to 1 to include the API function, or zero
to exclude the API function. */
#define INCLUDE_vTaskPrioritySet             1
#define INCLUDE_uxTaskPriorityGet            1
#define INCLUDE_vTaskDelete                  1
#define INCLUDE_vTaskCleanUpResources        0
#define INCLUDE_vTaskSuspend                 1
#define INCLUDE_vTaskDelayUntil              1
#define INCLUDE_vTaskDelay                   1
#define INCLUDE_xTaskGetSchedulerState       1
/* [Phase 12] 与 configUSE_TIMERS=0 配套：timers.c 在此组合下会 #error。 */
#define INCLUDE_xTimerPendFunctionCall       0
#define INCLUDE_xQueueGetMutexHolder         1
#define INCLUDE_uxTaskGetStackHighWaterMark  1
#define INCLUDE_xTaskGetCurrentTaskHandle    1
#define INCLUDE_eTaskGetState                1

/*
 * The CMSIS-RTOS V2 FreeRTOS wrapper is dependent on the heap implementation used
 * by the application thus the correct define need to be enabled below
 */
#define USE_FreeRTOS_HEAP_4

/* Cortex-M specific definitions. */
#ifdef __NVIC_PRIO_BITS
 /* __BVIC_PRIO_BITS will be specified when CMSIS is being used. */
 #define configPRIO_BITS         __NVIC_PRIO_BITS
#else
 #define configPRIO_BITS         4
#endif

/* The lowest interrupt priority that can be used in a call to a "set priority"
function. */
#define configLIBRARY_LOWEST_INTERRUPT_PRIORITY   15

/* The highest interrupt priority that can be used by any interrupt service
routine that makes calls to interrupt safe FreeRTOS API functions.  DO NOT CALL
INTERRUPT SAFE FREERTOS API FUNCTIONS FROM ANY INTERRUPT THAT HAS A HIGHER
PRIORITY THAN THIS! (higher priorities are lower numeric values. */
#define configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY 5

/* Interrupt priorities used by the kernel port layer itself.  These are generic
to all Cortex-M ports, and do not rely on any particular library functions. */
#define configKERNEL_INTERRUPT_PRIORITY 		( configLIBRARY_LOWEST_INTERRUPT_PRIORITY << (8 - configPRIO_BITS) )
/* !!!! configMAX_SYSCALL_INTERRUPT_PRIORITY must not be set to zero !!!!
See http://www.FreeRTOS.org/RTOS-Cortex-M3-M4.html. */
#define configMAX_SYSCALL_INTERRUPT_PRIORITY 	( configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY << (8 - configPRIO_BITS) )

/* Normal assert() semantics without relying on the provision of an assert.h
header file. */
/* USER CODE BEGIN 1 */
/* [Phase 28] 断言不再静默死循环：记录 __FILE__/行号到 .noinit 后软复位；
 * 连续复位达到 RESET_LOOP_THRESHOLD 后诊断停车。实现见 Bsp/fault.c。 */
#ifdef __cplusplus
extern "C" {
#endif
void vAssertCalled(const char *pcFile, unsigned long ulLine) __attribute__((noreturn));
#ifdef __cplusplus
}
#endif

#define configASSERT( x ) if( ( x ) == 0 ) vAssertCalled( __FILE__, __LINE__ )
/* USER CODE END 1 */

/* Definitions that map the FreeRTOS port interrupt handlers to their CMSIS
standard names. */
#define vPortSVCHandler    SVC_Handler
#define xPortPendSVHandler PendSV_Handler

/* IMPORTANT: After 10.3.1 update, Systick_Handler comes from NVIC (if SYS timebase = systick), otherwise from cmsis_os2.c */

#define USE_CUSTOM_SYSTICK_HANDLER_IMPLEMENTATION 0

/* USER CODE BEGIN Defines */
/* Section where parameter definitions can be added (for instance, to override default ones in FreeRTOS.h) */
/* USER CODE END Defines */

#endif /* FREERTOS_CONFIG_H */
