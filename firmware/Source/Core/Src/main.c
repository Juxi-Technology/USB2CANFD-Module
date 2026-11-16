/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "cmsis_os.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "config.h"
#include "board.h"
#include "can.h"
#include "device_info.h"
#include "error.h"
#include "slcan.h"
#include "system.h"
#include "uart.h"
#include "uart_bridge.h"
#include "usb_device.h"
#include "usbd_cdc_if.h"
#include "watchdog.h"

#include "FreeRTOS.h"
#include "task.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
FDCAN_HandleTypeDef hfdcan1;

/* Definitions for defaultTask */
osThreadId_t defaultTaskHandle;
const osThreadAttr_t defaultTask_attributes = {
  .name = "defaultTask",
  /* [Phase 21] 喂狗任务必须高于 canrxTask/cantxTask(33) 与
   * usbtxTask/usbrxTask(34)：canrxTask 在持续 RX 时内层循环可以长时间
   * 不阻塞，低优先级的喂狗任务会被无限期饿死，正常系统被 IWDG 复位。
   * osPriorityHigh(40) 比现有最高应用任务高 6 级；该任务 100 ms 周期
   * 只运行几微秒，抢占开销可忽略。详见 Bsp/watchdog.h。 */
  .priority = (osPriority_t) osPriorityHigh,
  .stack_size = 128 * 4
};
/* USER CODE BEGIN PV */
osThreadId_t ledrdyTaskHandle;
const osThreadAttr_t ledrdyTask_attributes = {
    .name = "ledrdyTask",
    .priority = (osPriority_t)osPriorityNormal,
    // [Phase 15] P0-01: 128 B -> 512 B。
    // -fstack-usage + Cortex-M4F 上下文静态计算：osThreadFlagsWait ->
    // xTaskNotifyWait 链约 104 B，任务切换再加 64 B 异常帧，128 B 栈
    // 在首次阻塞时即越过栈块。512 B 留出约 336 B 余量。
    .stack_size = 128 * 4};
void ledrdyTask(void *argument);
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
void StartDefaultTask(void *argument);

/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

/*
 * [Phase 15] 栈溢出现场记录。
 *
 * configCHECK_FOR_STACK_OVERFLOW=2 在任务切换时发现栈底 0xA5 填充被破坏
 * 后调用 vApplicationStackOverflowHook()。hook 先把任务名和标记写入
 * .noinit（启动代码不清该段），再 NVIC_SystemReset()；复位后调试器可读
 * g_stack_overflow_magic/g_stack_overflow_task，0x8A 的 reset_cause 会
 * 显示 software reset（NVIC_SystemReset 置 SFTRSTF）。
 *
 * 与 device_info 的 .noinit 相同的限制：掉电后内容随机，靠 32 位 magic
 * 区分（误判概率 2^-32）；hook 不调用任何函数，避免在已溢出的栈上再
 * 增加调用帧。
 */
#define STACK_OVERFLOW_MAGIC 0x53544F56UL /* "STOV" */
__attribute__((section(".noinit"))) volatile uint32_t g_stack_overflow_magic;
__attribute__((section(".noinit"))) volatile char
    g_stack_overflow_task[configMAX_TASK_NAME_LEN];

/*
 * [Phase 20] P2-06: Error_Handler() 复位现场。
 *
 * 旧实现 __disable_irq() 后死循环：若 IWDG 尚未启动（HAL/时钟/USB 早期
 * 初始化失败），设备会永久挂起。现在把 magic 与应用错误寄存器写入
 * .noinit，然后 NVIC_SystemReset()；复位后调试器可读：
 *   g_error_handler_magic == 0x45524844 ("ERHD")
 *   g_error_handler_code  == 进入 Error_Handler 时的 error_reg()
 * 0x8A 的 reset_cause 会显示 software reset（SFTRSTF）。要定位具体
 * HAL/USB 调用点，在 Error_Handler() 设断点查看调用栈；该断点只在
 * 失败路径命中。
 */
#define ERROR_HANDLER_MAGIC 0x45524844UL /* "ERHD" */
__attribute__((section(".noinit"))) volatile uint32_t g_error_handler_magic;
__attribute__((section(".noinit"))) volatile uint32_t g_error_handler_code;

/*
 * [Phase 23] 连续复位阈值与诊断停车实现已移至 system.c/system.h
 * （RESET_LOOP_THRESHOLD、system_park_forever）；[Phase 28] 起 fault.c
 * 的 CPU 异常/configASSERT 路径也共用同一复位环策略。
 */

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */
  // [Phase 7] 必须在 HAL_Init() 及任何可能清 RCC->CSR 的代码之前读取
  // 复位原因；函数内部读完立即清 RMVF。
  device_info_init();
  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */
  /* [Phase 21] 连续 IWDG 复位保护：device_info_init() 已在读取 RCC->CSR
   * 后更新 .noinit 的 iwdg_streak。连续 3 次 IWDG 复位后进入安全模式：
   * CAN 初始化但不允许开通道（can_enable() 恒拒绝，不会发送），看门狗
   * 只监督默认任务，避免机器人反复复位。USB/CAN 任务继续运行，若健康
   * 则诊断仍可读。本启动周期内 boot guard 不主动清零；但任何非 IWDG
   * 复位都会清零 streak，因此软件复位/重新上电可以退出安全模式。
   * [Phase 22] Error_Handler() 的连续软复位（soft_streak）同样计数，
   * 避免持续性 USB/时钟初始化失败形成无保护的复位循环。 */
  if ((device_info_iwdg_reset_streak() >= RESET_LOOP_THRESHOLD) ||
      (device_info_soft_reset_streak() >= RESET_LOOP_THRESHOLD))
  {
    system_enter_safe_mode();
    system_mark_degraded(SYSTEM_DEGRADED_SAFE_MODE);
    /* HAL_Init() 已启动 TIM15 tick，error_assert() 的时间戳可用。 */
    error_assert(ERR_SAFE_MODE);
  }

  // [Phase 20] P2-06: 尽早启动 IWDG（SystemClock_Config 之前），使时钟/
  // USB/CAN/RTOS 初始化失败或死循环也能在 5 s 内复位。启动到第一次成功
  // 喂狗（StartDefaultTask 自检循环内即开始喂狗）必须 <5 s；当前正常
  // 启动路径约 1.1 s（1 s LED 自检 + 对象/任务创建）。JUXI_IWDG_ENABLE=0
  // 时为空操作。
  watchdog_init();
  /* USER CODE END Init */

  /* [Phase 23] GPIO/LED 初始化提前到 SystemClock_Config() 之前：诊断停车
   * 需要 LEDRDY 在时钟配置持续失败（第 4 次）时仍能慢闪。GPIO 只依赖
   * AHB 复位时钟，不依赖 PLL；CAN_RXD_EN(PB7) 驱动 1G125 的 /OE，
   * 低电平使能收发器 RXD 到 PB8 的缓冲通路（CAN 接收必需）。 */
  MX_GPIO_Init();
  board_led_init();
  board_can_rx_en_init();

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */
  /* [Phase 30 复核] 提前初始化 USART1：默认任务启动后还有约 1 s 的 LED
   * 自检才调用 uart_bridge_init()，若此时才把 PA9/PA10 切到 AF，外部
   * 串口设备会在上电后看到浮空的 OUT_TXD，可能误判起始位。这里只建立
   * GPIO/USART/环形缓冲；桥接任务尚未创建，USART1 中断里的唤醒钩子会
   * 检查任务句柄为空，不会调用 RTOS API。失败不阻塞启动：
   * uart_bridge_init() 会重试并走原有的降级路径。 */
  (void)uart_init();
  /* [Phase 28] HSI48 已由 SystemClock_Config() 打开；启用 CRS 用 USB SOF
   * 自动微调，保证 USB FS 时钟精度。必须在 USB 初始化之前。 */
  system_crs_init();
  /* USER CODE END SysInit */

  /* Init scheduler */
  osKernelInitialize();

  /* USER CODE BEGIN RTOS_MUTEX */
  /* add mutexes, ... */
  /* USER CODE END RTOS_MUTEX */

  /* USER CODE BEGIN RTOS_SEMAPHORES */
  /* add semaphores, ... */
  /* USER CODE END RTOS_SEMAPHORES */

  /* USER CODE BEGIN RTOS_TIMERS */
  /* start timers, add new ones, ... */
  /* USER CODE END RTOS_TIMERS */

  /* USER CODE BEGIN RTOS_QUEUES */
  /* add queues, ... */
  /* USER CODE END RTOS_QUEUES */

  /* Create the thread(s) */
  /* creation of defaultTask */
  defaultTaskHandle = osThreadNew(StartDefaultTask, NULL, &defaultTask_attributes);
  if (defaultTaskHandle == NULL)
  {
    /* [Phase 21] 默认任务不可能创建失败（堆耗尽/配置错误）；没有喂狗者
     * 时继续运行只会在 5 s 后进入复位循环，直接记录并软复位。 */
    error_assert(ERR_TASKCREATE);
    Error_Handler();
  }
  /* [Phase 21] 按需覆盖：默认任务创建成功后才 require 其心跳。其它任务
   * 在 StartDefaultTask 中创建，成功/失败后分别 require/release。 */
  watchdog_require(WD_TASK_DEFAULT);

  /* USER CODE BEGIN RTOS_THREADS */
  /* add threads, ... */
  ledrdyTaskHandle = osThreadNew(ledrdyTask, NULL, &ledrdyTask_attributes);
  if (ledrdyTaskHandle == NULL)
  {
    /* LED 状态机不是功能路径，不参与心跳；记录错误后继续。 */
    error_assert(ERR_TASKCREATE);
  }
  /* USER CODE END RTOS_THREADS */

  /* USER CODE BEGIN RTOS_EVENTS */
  /* add events, ... */
  /* USER CODE END RTOS_EVENTS */

  /* Start scheduler */
  osKernelStart();

  /* We should never get here as control is now taken by the scheduler */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  HAL_PWREx_ControlVoltageScaling(PWR_REGULATOR_VOLTAGE_SCALE1);

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI48|RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.HSI48State = RCC_HSI48_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLM = RCC_PLLM_DIV2;
  RCC_OscInitStruct.PLL.PLLN = 30;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = RCC_PLLQ_DIV4;
  RCC_OscInitStruct.PLL.PLLR = RCC_PLLR_DIV2;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV1;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_3) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief FDCAN1 Initialization Function
  * @param None
  * @retval None
  */
void MX_FDCAN1_Init(void)
{

  /* USER CODE BEGIN FDCAN1_Init 0 */

  /* USER CODE END FDCAN1_Init 0 */

  /* USER CODE BEGIN FDCAN1_Init 1 */

  /* USER CODE END FDCAN1_Init 1 */
  hfdcan1.Instance = FDCAN1;
  hfdcan1.Init.ClockDivider = FDCAN_CLOCK_DIV1;
  hfdcan1.Init.FrameFormat = FDCAN_FRAME_FD_BRS;
  hfdcan1.Init.Mode = FDCAN_MODE_NORMAL;
  hfdcan1.Init.AutoRetransmission = DISABLE;
  hfdcan1.Init.TransmitPause = DISABLE;
  hfdcan1.Init.ProtocolException = DISABLE;
  hfdcan1.Init.NominalPrescaler = 25;
  hfdcan1.Init.NominalSyncJumpWidth = 6;
  hfdcan1.Init.NominalTimeSeg1 = 209;
  hfdcan1.Init.NominalTimeSeg2 = 30;
  hfdcan1.Init.DataPrescaler = 1;
  hfdcan1.Init.DataSyncJumpWidth = 8;
  hfdcan1.Init.DataTimeSeg1 = 1;
  hfdcan1.Init.DataTimeSeg2 = 1;
  hfdcan1.Init.StdFiltersNbr = 0;
  hfdcan1.Init.ExtFiltersNbr = 0;
  hfdcan1.Init.TxFifoQueueMode = FDCAN_TX_FIFO_OPERATION;
  if (HAL_FDCAN_Init(&hfdcan1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN FDCAN1_Init 2 */

  /* USER CODE END FDCAN1_Init 2 */

}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{
  /* USER CODE BEGIN MX_GPIO_Init_1 */

  /* USER CODE END MX_GPIO_Init_1 */

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOF_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();

  /* USER CODE BEGIN MX_GPIO_Init_2 */

  /* USER CODE END MX_GPIO_Init_2 */
}

/* USER CODE BEGIN 4 */
/*
 * [Phase 15] configCHECK_FOR_STACK_OVERFLOW=2 的溢出钩子。
 *
 * 运行上下文：FreeRTOS 在 PendSV/vTaskSwitchContext 内调用本函数，此时
 * 任务栈已经越界。异常入口使用 MSP（_Min_Stack_Size 1 KB），所以本函数
 * 及少量简单调用（.noinit 读写、寄存器写）不消耗已损坏的 PSP 任务栈；
 * 但仍不调用 FreeRTOS/newlib/stdio。
 *
 * [Phase 23] 复位环保护：先检查连续软复位 streak。确定性栈溢出会在每次
 * 启动后再次触发，单靠 NVIC_SystemReset() 是无界重启；达到阈值后进入
 * 诊断停车（喂 IWDG + 慢闪），保留 .noinit 现场给调试器。
 */
void vApplicationStackOverflowHook(TaskHandle_t xTask, char *pcTaskName)
{
  uint32_t i;

  (void)xTask;

  if (pcTaskName != NULL)
  {
    for (i = 0U;
         (i < (uint32_t)(configMAX_TASK_NAME_LEN - 1)) &&
         (pcTaskName[i] != '\0');
         i++)
    {
      g_stack_overflow_task[i] = pcTaskName[i];
    }
    g_stack_overflow_task[i] = '\0';
  }
  else
  {
    g_stack_overflow_task[0] = '\0';
  }

  /* magic 最后写：名字未写完时不会被误判为一次完整记录。 */
  g_stack_overflow_magic = STACK_OVERFLOW_MAGIC;

  if (device_info_soft_reset_streak() >= RESET_LOOP_THRESHOLD)
    system_park_forever();

  device_info_note_soft_reset();
  NVIC_SystemReset();
}

void ledrdyTask(void *argument)
{
  uint32_t tick, tick_now;
  tick = osKernelGetTickCount() + 200;
  tick_now = osKernelGetTickCount();

  int32_t ThreadFlag;
  uint8_t led_state;
  led_state = LED_STATE_ON;
  for(;;)
  {
    ThreadFlag = osThreadFlagsWait(0xff, osFlagsWaitAny, 100);
    if (ThreadFlag > 0)
    {
      led_state = ThreadFlag & 0xff;
    }

    tick_now = osKernelGetTickCount();

		// [Phase 29] 用有符号差值做回绕安全比较：32 位 1 kHz tick 每
		// 49.7 天回绕一次，绝对比较（tick_now >= tick）在回绕后可能把
		// 截止时间误判成“还没到”，LEDRDY 会停闪近一个完整周期。
		if (led_state & LED_STATE_BLINK_200MS)
    {
      if ((int32_t)(tick_now - tick) >= 0)
      {
        tick = tick_now + 200;
        BOARD_LEDRDY_TOGGLE();
      }
    }
    // [Phase 21] 安全模式指示：50 ms 快速闪烁（CAN 禁用、仅 USB 诊断）。
    else if (led_state & LED_STATE_BLINK_50MS)
    {
      if ((int32_t)(tick_now - tick) >= 0)
      {
        tick = tick_now + 50;
        BOARD_LEDRDY_TOGGLE();
      }
    }
    else if (led_state & LED_STATE_ON)
    {
			if ((int32_t)(tick_now - tick) >= 1000)
			{
				tick = tick_now;
				BOARD_LEDRDY_OFF();
			}
			else if ((int32_t)(tick_now - tick) >= 10)
			{
				BOARD_LEDRDY_ON();
			}
    }
    else if (led_state & LED_STATE_OFF)
    {
      BOARD_LEDRDY_OFF();
    }
  }
}
/* USER CODE END 4 */

/* USER CODE BEGIN Header_StartDefaultTask */
size_t freeheap;
uint32_t DefaultTask_space;
/**
  * @brief  Function implementing the defaultTask thread.
  * @param  argument: Not used
  * @retval None
  */
/* USER CODE END Header_StartDefaultTask */
void StartDefaultTask(void *argument)
{
  /* USER CODE BEGIN 5 */
  /* Infinite loop */
	for(uint32_t i=0;i<10;i++)
	{
		BOARD_LEDRX_TOGGLE();
		BOARD_LEDTX_TOGGLE();
		// [Phase 20] P2-06: 启动自检期间也要记心跳；否则 1 s 自检 +
		// 初始化后第一次 watchdog_service() 会看到 DEFAULT 心跳过期。
		// [Phase 21] 自检期间即开始喂狗：默认任务存活，IWDG 不应因为
		// USB/CAN 任务尚未创建而耗尽 5 s 启动预算。
		watchdog_note(WD_TASK_DEFAULT);
		watchdog_service();
		osDelay(100);
	}
	BOARD_LEDRX_OFF();
	BOARD_LEDTX_OFF();
	watchdog_note(WD_TASK_DEFAULT);

	/* [Phase 30] USB-UART 透传：先初始化 USART1 并创建桥接任务，再启动
	 * USB。失败只降级：第二个 CDC 仍会枚举，但没有字节搬运；错误通过
	 * ERR_PERIPHINIT 与 SYSTEM_DEGRADED_UART 可诊断。 */
	if (uart_bridge_init() == 0)
	{
		watchdog_require(WD_TASK_UART);
	}
	else
	{
		error_assert(ERR_PERIPHINIT);
		system_mark_degraded(SYSTEM_DEGRADED_UART);
		watchdog_release(WD_TASK_UART);
	}

	// [Phase 7] cdc_task_init() 失败时不能继续 MX_USB_Device_Init()：
	// CDC_Receive_FS() 会向 NULL 队列/池写入。
	// [Phase 21] 失败不再导致 5 s 复位循环：释放 USB 两路心跳、标记降级，
	// 继续启动 CAN 等其余可用功能；错误通过 V/ERR、0x07、0x8A 可诊断。
	// [Phase 22] USBD/PCD 初始化失败同样只降级，不再 Error_Handler 软复位；
	// 持续性 USB 故障不会再形成无保护的复位循环。
	if (cdc_task_init() == 0)
	{
		if (MX_USB_Device_Init() == 0)
		{
			watchdog_require(WD_TASK_USBTX);
			watchdog_require(WD_TASK_USBRX);
		}
		else
		{
			error_assert(ERR_PERIPHINIT);
			system_mark_degraded(SYSTEM_DEGRADED_USB);
			watchdog_release(WD_TASK_USBTX);
			watchdog_release(WD_TASK_USBRX);
		}
	}
	else
	{
		error_assert(ERR_PERIPHINIT);
		system_mark_degraded(SYSTEM_DEGRADED_USB);
		watchdog_release(WD_TASK_USBTX);
		watchdog_release(WD_TASK_USBRX);
	}

	// [Phase 21] can_init() 失败同样只降级：CAN 心跳不参与监督，USB
	// 仍可枚举读错误；不得静默，can_init() 已置 ERR_PERIPHINIT /
	// ERR_TASKCREATE。安全模式下 CAN 任务创建成功也不参与心跳监督，
	// can_enable() 在 can.c 内恒拒绝，保证不会发送。
	if (can_init() == 0)
	{
		if (system_is_safe_mode() == 0U)
		{
			watchdog_require(WD_TASK_CANRX);
			watchdog_require(WD_TASK_CANTX);
		}
	}
	else
	{
		system_mark_degraded(SYSTEM_DEGRADED_CAN);
		watchdog_release(WD_TASK_CANRX);
		watchdog_release(WD_TASK_CANTX);
	}

	if (system_is_safe_mode() != 0U)
	{
		/* [Phase 21] 安全模式只监督默认任务（喂狗者）本身：
		 * - CAN 已初始化但 can_enable() 恒拒绝，不会发送；
		 * - CAN/USB/UART 任务继续运行，若健康则 USB 诊断仍可读；
		 * - 它们不再参与心跳监督，任一任务卡死都不会让机器人反复复位。
		 * 代价：若卡死的是 USB/UART 任务，对应功能可能无响应，需要
		 * 断电重启。 */
		watchdog_release(WD_TASK_CANRX);
		watchdog_release(WD_TASK_CANTX);
		watchdog_release(WD_TASK_USBTX);
		watchdog_release(WD_TASK_USBRX);
		watchdog_release(WD_TASK_UART);
		if (ledrdyTaskHandle != NULL)
			osThreadFlagsSet(ledrdyTaskHandle, LED_STATE_BLINK_50MS);
	}

	watchdog_note(WD_TASK_DEFAULT);
  /* Infinite loop */
  for(;;)
  {
    // freeheap = xPortGetFreeHeapSize();
    // DefaultTask_space = osThreadGetStackSpace(defaultTaskHandle);
    // cdc_task_monitor();
    // can_task_monitor();
    // [Phase 21] 只检查已 require 的任务心跳（创建失败的任务已 release）；
    // 喂狗任务本身优先级 40，不会被持续 CAN RX 饿死。
    // device_info_boot_guard_tick() 在正常运行 60 s 后清零连续 IWDG
    // 复位计数；安全模式下不清零。
    watchdog_note(WD_TASK_DEFAULT);
    uart_monitor();
    device_info_boot_guard_tick();
    watchdog_service();
    osDelay(100);
  }
  /* USER CODE END 5 */
}

/**
  * @brief  Period elapsed callback in non blocking mode
  * @note   This function is called  when TIM15 interrupt took place, inside
  * HAL_TIM_IRQHandler(). It makes a direct call to HAL_IncTick() to increment
  * a global variable "uwTick" used as application time base.
  * @param  htim : TIM handle
  * @retval None
  */
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
  /* USER CODE BEGIN Callback 0 */

  /* USER CODE END Callback 0 */
  if (htim->Instance == TIM15)
  {
    HAL_IncTick();
  }
  /* USER CODE BEGIN Callback 1 */

  /* USER CODE END Callback 1 */
}

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* [Phase 20] P2-06: 不再永久死循环。记录 .noinit 现场后软复位；
   * 详细定位方法见文件上方 g_error_handler_magic 的注释。
   * [Phase 23] 连续软复位达到阈值后改为诊断停车：时钟/默认任务创建等
   * 启动早期故障不受安全模式门控，再复位只会在同一处循环。 */
  __disable_irq();

  g_error_handler_code = error_reg();

  if (device_info_soft_reset_streak() >= RESET_LOOP_THRESHOLD)
  {
    g_error_handler_magic = ERROR_HANDLER_MAGIC;
    system_park_forever();
  }

  /* [Phase 22] 软复位也纳入连续复位保护（device_info_init 读取）。 */
  device_info_note_soft_reset();
  /* magic 最后写：code 未写完时不会被误判为一次完整记录。 */
  g_error_handler_magic = ERROR_HANDLER_MAGIC;

  NVIC_SystemReset();

  /* NVIC_SystemReset() 正常不会返回；保留兜底循环，避免库实现差异
   * 或调试器拦截 SYSRESETREQ 时落到未知地址。 */
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
