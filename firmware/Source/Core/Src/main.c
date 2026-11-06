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
  .priority = (osPriority_t) osPriorityNormal,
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

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  /* USER CODE BEGIN 2 */
  board_led_init();
  board_can_rx_en_init();
  /* USER CODE END 2 */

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

  /* USER CODE BEGIN RTOS_THREADS */
  /* add threads, ... */
  ledrdyTaskHandle = osThreadNew(ledrdyTask, NULL, &ledrdyTask_attributes);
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
 * 中断关闭且任务栈已经越界。这里只做两件事：复制任务名到 .noinit、
 * 写 magic，然后调用 NVIC_SystemReset()；不调用 FreeRTOS/newlib API、
 * 不打印、不额外死循环。NVIC_SystemReset() 自身在写 AIRCR 后自旋等待
 * 复位，这是 CMSIS 的实现，不是本 hook 的忙等。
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
		
		if (led_state & LED_STATE_BLINK_200MS)
    {
      if (tick_now >= tick)
      {
        tick = tick_now + 200;
        BOARD_LEDRDY_TOGGLE();
      }
    }
    else if (led_state & LED_STATE_ON)
    {
			if(tick_now>= tick+1000)
			{
				tick = tick_now;
				BOARD_LEDRDY_OFF();
			}
			else if(tick_now>= tick+10)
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
		osDelay(100);
	}
	BOARD_LEDRX_OFF();
	BOARD_LEDTX_OFF();
	
	// [Phase 7] cdc_task_init() 失败时不能继续 MX_USB_Device_Init()：
	// CDC_Receive_FS() 会向 NULL 队列/池写入。保留 CAN 任务与错误状态，
	// 便于调试器/后续复位定位；正常路径完全不变。
	if (cdc_task_init() == 0)
	{
		MX_USB_Device_Init();
	}
	else
	{
		error_assert(ERR_PERIPHINIT);
	}

	(void)can_init();
  /* Infinite loop */
  for(;;)
  {
    // freeheap = xPortGetFreeHeapSize();
    // DefaultTask_space = osThreadGetStackSpace(defaultTaskHandle);
    // cdc_task_monitor();
    // can_task_monitor();
    // [Phase 7] IWDG 只在 canrxTask 心跳新鲜时喂狗；本任务停止运行也会
    // 在 5 s 后复位。USB CAN TX/RX 任务空闲时合法阻塞，不参与心跳。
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
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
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
