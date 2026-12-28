/* USER CODE BEGIN Header */
/**
 ******************************************************************************
 * @file           : usbd_cdc_if.c
 * @version        : v3.0_Cube
 * @brief          : Usb device for Virtual Com Port.
 ******************************************************************************
 * @attention
 *
 * Copyright (c) 2023 STMicroelectronics.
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
#include "usbd_cdc_if.h"

/* USER CODE BEGIN INCLUDE */
#include "usbd_cdc_composite.h"
#include "slcan.h"
#include "slcan_bin.h"
#include "slcan_bulk.h"
#include "can.h"
#include "device_info.h"
#include "uart_bridge.h"
#include "uart.h"
#include "error.h"
#include "system.h"
#include "config.h"
#include "watchdog.h"
/* USER CODE END INCLUDE */

/* Private typedef -----------------------------------------------------------*/
/* Private define ------------------------------------------------------------*/
/* Private macro -------------------------------------------------------------*/

/* USER CODE BEGIN PV */
/* Private variables ---------------------------------------------------------*/

typedef struct
{
  uint8_t data[SLCAN_MTU]; // Data buffer
  uint8_t len;
  // [Phase 17] 入队时的 USB 会话代际。CDC_DeInit_FS() 每次断链/重枚举
  // 递增 usb_session_generation；消费者只发送/解析等于当前代际的消息。
  uint8_t gen;
} usb_tx_msg_buf_t;

typedef struct
{
  uint8_t *buf; // Data buffer
  // [Phase 17] len 仍 <= CDC_DATA_FS_MAX_PACKET_SIZE(64)，改为 uint16 后
  // 与 uint8_t gen 一起仍占 8 B（指针 4 + len 2 + gen 1 + 对齐 1），
  // 不增加队列的 heap 占用。
  uint16_t len;
  uint8_t gen;
} usb_rx_msg_buf_t;

QueueHandle_t usb_tx_Queue;
QueueHandle_t usb_rx_Queue;

osMemoryPoolId_t usb_rx_msg_MemPool;
osMemoryPoolId_t usb_tx_msg_MemPool;

osSemaphoreId_t usb_tx_lock_Semaphore;
osSemaphoreId_t usb_rx_full_lock_Semaphore;

osThreadId_t usbtxTaskHandle;
const osThreadAttr_t usbtxTask_attributes = {
    .name = "usbtxTask",
    // [Phase 6] 必须高于 canrxTask/cantxTask (AboveNormal1=33)：否则持续
    // CAN RX 时 canrxTask 的 xQueueReceive() 始终有新帧、永不阻塞，
    // 低优先级的 usbtxTask 会被无限期饿死，USB TX 队列填满后丢帧。
    .priority = (osPriority_t)osPriorityAboveNormal2,
    .stack_size = 128 * 4};
void usbtxTask(void *argument);

osThreadId_t usbrxTaskHandle;
const osThreadAttr_t usbrxTask_attributes = {
    .name = "usbrxTask",
    // [Phase 6] 同上：持续 RX 时保证主机命令仍能被及时处理。
    .priority = (osPriority_t)osPriorityAboveNormal2,
    // [Phase 15] P1-01: 512 B -> 1024 B。
    // E / V(error) 走 newlib-nano snprintf 链（usbrxTask -> slcan_parse_str
    // -> sniprintf -> _svfiprintf_r -> _printf_i -> _printf_common），
    // -fstack-usage/反汇编静态计算约 492 B，叠加 64 B 异常帧后 556 B，
    // 已超过 512 B 栈的约 504 B 可用空间。1024 B 留出约 460 B 余量。
    .stack_size = 128 * 8};
void usbrxTask(void *argument);

/* USER CODE BEGIN PV */
/*
 * [Phase 16] P1-03: USB TX 消费端统计。只由 usbtxTask 更新（单写者），
 * 通过 cdc_task_monitor() 暴露给调试器；错误寄存器用 ERR_USBTX_BUSY /
 * ERR_USBTX_DROP 反映最近一次发生时间。
 */
static volatile uint32_t usb_tx_busy_retry_count = 0U;
static volatile uint32_t usb_tx_lock_timeout_count = 0U;
static volatile uint32_t usb_tx_drop_count = 0U;
static volatile uint32_t usb_tx_drop_bytes = 0U;

/* [Phase 20] P2-05: 生产端入队失败按来源分类计数。数组下标是
 * usb_tx_reason_t。cdc_transmit_ex() 的任务与（未来可能的）ISR 调用者
 * 都可能更新同一个计数器，因此所有写操作都在临界区内完成；成功入队
 * 不计数，保持原有返回值/行为不变。 */
static volatile uint32_t usb_tx_enqueue_drop_count[USB_TX_REASON_COUNT] = {0};
static volatile uint32_t usb_tx_enqueue_drop_bytes[USB_TX_REASON_COUNT] = {0};

/* [Phase 16] P1-04: CDC_DeInit_FS() 在 USB 中断上下文运行（复位/断连/
 * SET_CONFIGURATION(0)）。ISR 只置下面两个 pending 标志，真正的状态复位
 * 由 usbtxTask/usbrxTask 在任务上下文完成。
 * 清除操作在 taskENTER_CRITICAL() 内完成：USB IRQ 优先级为 5，等于
 * configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY，任务临界区可以屏蔽它，
 * 因此“读-清”不会丢掉新到达的 DeInit 事件。 */
static volatile uint8_t usb_rx_reset_pending = 0U;
static volatile uint8_t usb_tx_reset_pending = 0U;

/* [Phase 17] USB 会话代际。CDC_DeInit_FS()（USB ISR，单写者）在每次
 * 断链/重枚举时先递增本值，再置两个 pending 标志；任务侧读 pending 与
 * 代际处在同一临界区（USB IRQ 优先级 5 可被屏蔽），因此“看到 pending”
 * 一定看到新代际。所有入队项携带入队时的代际，消费者只处理等于当前
 * 代际的项；旧代际项由任务上下文逐条归还消息池，重连后不再补发。
 * 8 位读写在 Cortex-M4 上是原子的；只有 ISR 写，任务只读。 */
static volatile uint8_t usb_session_generation = 0U;

/* [Phase 17] usbtxTask 的 configured→unconfigured 边沿检测。主机暂停
 * 读取时 dev_state 仍是 USBD_STATE_CONFIGURED，数据保留；只有真正的
 * 断链/重枚举（含 dev_state 已改变但 DeInit pending 尚未到达的窗口）
 * 才视为会话结束。仅由 usbtxTask 访问。 */
static uint8_t usb_tx_was_configured = 0U;

/* [Phase 17] 会话残留丢弃计数。只由对应队列的消费者任务更新（TX 由
 * usbtxTask、RX 由 usbrxTask），通过 cdc_task_monitor() 暴露给调试器；
 * 不进入协议、不置错误位。断链属于预期事件，不计入 ERR_USBTX_DROP。 */
static volatile uint32_t usb_tx_session_drop_count = 0U;
static volatile uint32_t usb_tx_session_drop_bytes = 0U;
static volatile uint32_t usb_rx_session_drop_count = 0U;
static volatile uint32_t usb_rx_session_drop_bytes = 0U;

/* [Phase 16] P1-03: 提交 BUSY 时同一 tx_buf 的最长重试时间；超过后丢弃
 * 本缓冲（队列中的其它消息保持不动）。 */
#define USB_TX_BUSY_RETRY_MAX_MS 5000U
/* 等待发送所有权的最长时间。超时只记录限频错误，不清队列、不释放锁。 */
#define USB_TX_LOCK_TIMEOUT_MS 100U
/* 同一错误位的最短记录间隔，避免主机暂停读取时每 100 ms 刷一次时间戳。 */
#define USB_TX_ERROR_LOG_PERIOD_MS 1000U

/* [Phase 2] 二进制批量模式状态。批量模式必须显式进入；默认仍是 ASCII。 */
static volatile uint8_t bulk_mode_active = 0;
static uint32_t bulk_last_activity_ms = 0;

/* [Phase 3] 进入协商：55 00 之后等待版本字节；v2 再收集 flags + CRC。 */
static uint8_t bulk_proto = SLCAN_BIN_PROTO_V1;
static uint8_t bulk_enter_v2[3];
static uint8_t bulk_enter_v2_len = 0;
static uint32_t bulk_enter_pending_ms = 0;
#define SLCAN_BULK_ENTER_TIMEOUT_MS 50U

/*
 * TX 批次解码数组放静态存储：4 * sizeof(slcan_bin_frame_t) ≈ 304 B，
 * 而 usbrxTask 栈有限（Phase 15 起 1024 B）。该数组只由 usbrxTask 使用。
 */
static slcan_bin_frame_t bulk_tx_frames[SLCAN_BIN_MAX_BATCH];

/* [Phase 4] 0x88 / 0x89 响应的静态缓冲与结构体：usbrxTask 栈有限
 * （Phase 15 起 1024 B），约 60 B 的统计结构不能放栈上。只有 usbrxTask 使用。 */
static slcan_bin_bus_stats_t bulk_bus_stats;
static uint8_t bulk_bus_stats_buf[SLCAN_BIN_BUS_STATS_WIRE_LEN +
                                  SLCAN_BIN_CRC_LEN];
static slcan_bin_timesync_request_t bulk_timesync_request;
static slcan_bin_timesync_response_t bulk_timesync_response;
static uint8_t bulk_timesync_buf[SLCAN_BIN_TIMESYNC_RESPONSE_WIRE_LEN +
                                 SLCAN_BIN_CRC_LEN];

/* [Phase 7] 0x8A 设备信息：同样放静态存储，避免占 usbrxTask 栈。 */
static slcan_bin_device_info_t bulk_device_info;
static uint8_t bulk_device_info_buf[SLCAN_BIN_DEVICE_INFO_WIRE_LEN +
                                    SLCAN_BIN_CRC_LEN];
/* 0x8B UART 透传统计：同理由 usbrxTask 独占。 */
static slcan_bin_uart_stats_t bulk_uart_stats;
static uint8_t bulk_uart_stats_buf[SLCAN_BIN_UART_STATS_WIRE_LEN +
                                   SLCAN_BIN_CRC_LEN];
/* 0x8C UART 流控配置响应：同样由 usbrxTask 独占。 */
static uint8_t bulk_uart_flow_buf[SLCAN_BIN_UART_FLOW_WIRE_LEN +
                                  SLCAN_BIN_CRC_LEN];
/* 进入批量模式时补报的 0x07 event=14（INIT_FAILURE）。 */
static uint8_t bulk_init_error_buf[SLCAN_BIN_ERR_EVENT_WIRE_LEN +
                                   SLCAN_BIN_CRC_LEN];

/* 半帧停滞多久后丢弃并回 0x84（仅在半帧未完成时生效） */
#define SLCAN_BULK_TIMEOUT_MS 100U

/* [Phase 3] ASCII/二进制解析状态。放在文件作用域，CDC_DeInit_FS() 可以
 * 在断链时把它复位；usbrxTask 不再使用局部 state 变量。 */
typedef enum {
    PARSE_IDLE,
    PARSE_SLCAN,
    PARSE_RAW_LENGTH,
    PARSE_RAW,
    PARSE_RAW_DISCARD_LENGTH, // [Phase 26] H1 超时：长度字节未到
    PARSE_RAW_DISCARD,        // [Phase 26] H1 超时：丢弃声明的剩余 payload
    PARSE_DISCARD,
    PARSE_BULK_MAGIC,      // [Phase 2] 已收到 0x55，等待 0x00
    PARSE_BULK_ENTER_VER,  // [Phase 3] 已收到 55 00，等待版本字节
    PARSE_BULK_ENTER_V2    // [Phase 3] 已收到 55 00 02，收集 flags+CRC
} ParseState;

static ParseState usbrx_parse_state = PARSE_IDLE;
/* [Phase 22] 半帧空闲计时：孤立的 0x55 等 50 ms，H1 半帧等 100 ms。
 * [Phase 23] H1 计时改为随每个字节刷新（慢速分片帧不会被中途清掉）；
 * 行组装增加 1 s 空闲超时，残缺行/丢弃态不会永久吞输入。 */
#define SLCAN_LINE_IDLE_TIMEOUT_MS 1000U
static uint32_t usbrx_magic_ms = 0U;
static uint32_t usbrx_raw_ms = 0U;
static uint32_t usbrx_line_ms = 0U;
/* [Phase 26] 被放弃 H1 帧仍待丢弃的 payload 字节数。 */
static uint16_t usbrx_raw_discard = 0U;
/* [Phase 26] 丢弃态重同步预判：first=1 时等待第二字节，pending 保存第一
 * 字节；ms 是丢弃态最后一次活动的时刻，用于 1 s 空闲超时。 */
static uint8_t usbrx_raw_discard_first = 0U;
static uint8_t usbrx_raw_discard_pending = 0U;
static uint32_t usbrx_raw_discard_ms = 0U;
/* USER CODE END PV */

/** @addtogroup STM32_USB_OTG_DEVICE_LIBRARY
  * @brief Usb device library.
  * @{
  */

/** @addtogroup USBD_CDC_IF
  * @{
  */

/** @defgroup USBD_CDC_IF_Private_TypesDefinitions USBD_CDC_IF_Private_TypesDefinitions
  * @brief Private types.
  * @{
  */

/* USER CODE BEGIN PRIVATE_TYPES */

/* USER CODE END PRIVATE_TYPES */

/**
  * @}
  */

/** @defgroup USBD_CDC_IF_Private_Defines USBD_CDC_IF_Private_Defines
  * @brief Private defines.
  * @{
  */

/* USER CODE BEGIN PRIVATE_DEFINES */
/* USER CODE END PRIVATE_DEFINES */

/**
  * @}
  */

/** @defgroup USBD_CDC_IF_Private_Macros USBD_CDC_IF_Private_Macros
  * @brief Private macros.
  * @{
  */

/* USER CODE BEGIN PRIVATE_MACRO */

/* USER CODE END PRIVATE_MACRO */

/**
  * @}
  */

/** @defgroup USBD_CDC_IF_Private_Variables USBD_CDC_IF_Private_Variables
  * @brief Private variables.
  * @{
  */
/* Create buffer for reception and transmission           */
/* It's up to user to redefine and/or remove those define */
/** Received data over USB are stored in this buffer      */
uint8_t UserRxBufferFS[APP_RX_DATA_SIZE];

/** Data to send over USB CDC are stored in this buffer   */
uint8_t UserTxBufferFS[APP_TX_DATA_SIZE];

/*
 * [Phase 6] 初始化兜底缓冲：若 heap 在 CDC 初始化时已耗尽，
 * osMemoryPoolAlloc() 返回 NULL。ST 的 USBD_CDC_Init() 随后会无条件
 * 调用 USBD_LL_PrepareReceive(..., hcdc->RxBuffer, ...)，NULL 会在第一个
 * OUT 包到达时造成写入失败。用静态 64 B 缓冲兜底，至少不会崩溃。
 * 该缓冲不属于消息池，osMemoryPoolFree() 对它会安全返回参数错误。
 */
static uint8_t usb_rx_init_fallback[CDC_DATA_FS_MAX_PACKET_SIZE];

/* USER CODE BEGIN PRIVATE_VARIABLES */

/* USER CODE END PRIVATE_VARIABLES */

/**
  * @}
  */

/** @defgroup USBD_CDC_IF_Exported_Variables USBD_CDC_IF_Exported_Variables
  * @brief Public variables.
  * @{
  */

extern USBD_HandleTypeDef hUsbDeviceFS;

/* USER CODE BEGIN EXPORTED_VARIABLES */

/* USER CODE END EXPORTED_VARIABLES */

/**
  * @}
  */

/** @defgroup USBD_CDC_IF_Private_FunctionPrototypes USBD_CDC_IF_Private_FunctionPrototypes
  * @brief Private functions declaration.
  * @{
  */

static int8_t CDC_Init_FS(void);
static int8_t CDC_DeInit_FS(void);
static int8_t CDC_Control_FS(uint8_t cmd, uint8_t* pbuf, uint16_t length);
static int8_t CDC_Receive_FS(uint8_t* pbuf, uint32_t *Len);
static int8_t CDC_TransmitCplt_FS(uint8_t *pbuf, uint32_t *Len, uint8_t epnum);

/* USER CODE BEGIN PRIVATE_FUNCTIONS_DECLARATION */
int32_t cdc_task_init(void)
{
  usb_tx_Queue = xQueueCreate(32, sizeof(uint32_t));
  usb_rx_Queue = xQueueCreate(32, sizeof(usb_rx_msg_buf_t));

  usb_tx_msg_MemPool = osMemoryPoolNew(32, sizeof(usb_tx_msg_buf_t), NULL);
  usb_rx_msg_MemPool = osMemoryPoolNew(32, CDC_DATA_FS_MAX_PACKET_SIZE, NULL);

  usb_tx_lock_Semaphore = osSemaphoreNew(1U, 1U, NULL);
  usb_rx_full_lock_Semaphore = osSemaphoreNew(1U, 0U, NULL);

  // [Phase 7] 任一 OS 对象创建失败都不要继续：CDC_Receive_FS() 在中断里
  // 直接使用这些队列/池，NULL 会触发 FreeRTOS assert 或空指针写。
  // [Phase 21] 调用方（StartDefaultTask）会置 ERR_PERIPHINIT、释放 USB
  // 心跳并降级继续运行；这里不再让设备进入 5 s 复位循环。
  if ((usb_tx_Queue == NULL) || (usb_rx_Queue == NULL) ||
      (usb_tx_msg_MemPool == NULL) || (usb_rx_msg_MemPool == NULL) ||
      (usb_tx_lock_Semaphore == NULL) || (usb_rx_full_lock_Semaphore == NULL))
    return -1;

  usbtxTaskHandle = osThreadNew(usbtxTask, NULL, &usbtxTask_attributes);
  usbrxTaskHandle = osThreadNew(usbrxTask, NULL, &usbrxTask_attributes);
  if ((usbtxTaskHandle == NULL) || (usbrxTaskHandle == NULL))
  {
    // [Phase 21] 任务创建失败单独记录；可能只创建了其中一个任务，
    // 调用方会 release 两路 USB 心跳，不会启动 USB 设备。
    error_assert(ERR_TASKCREATE);
    return -1;
  }

  slcan_bulk_init(); // [Phase 2] 批量状态机从 ASCII/空闲状态开始
  slcan_init();
  return 0;
}
/* USER CODE END PRIVATE_FUNCTIONS_DECLARATION */

/**
  * @}
  */

USBD_CDC_ItfTypeDef USBD_Interface_fops_FS =
{
  CDC_Init_FS,
  CDC_DeInit_FS,
  CDC_Control_FS,
  CDC_Receive_FS,
  CDC_TransmitCplt_FS
};

/* Private functions ---------------------------------------------------------*/
/**
  * @brief  Initializes the CDC media low layer over the FS USB IP
  * @retval USBD_OK if all operations are OK else USBD_FAIL
  */
static int8_t CDC_Init_FS(void)
{
  /* USER CODE BEGIN 3 */

  // USBD_CDC_SetTxBuffer(&hUsbDeviceFS, tx_linbuf, 0);

  uint8_t *usb_rx_buf;
  usb_rx_buf = (uint8_t *)osMemoryPoolAlloc(usb_rx_msg_MemPool, 0U);
  if (usb_rx_buf == NULL)
  {
    // [Phase 6] 不能让 USBD_CDC_Init() 用 NULL 准备 OUT 端点。
    usb_rx_buf = usb_rx_init_fallback;
  }

  USBD_CDC_SetRxBuffer(&hUsbDeviceFS, usb_rx_buf);
  return (USBD_OK);
  /* USER CODE END 3 */
}

/**
  * @brief  DeInitializes the CDC media low layer
  * @retval USBD_OK if all operations are OK else USBD_FAIL
  */
static int8_t CDC_DeInit_FS(void)
{
  /* USER CODE BEGIN 4 */
  USBD_CDC_HandleTypeDef *hcdc = (USBD_CDC_HandleTypeDef *)hUsbDeviceFS.pClassData;
//  USBD_CDC_HandleTypeDef *hcdc = (USBD_CDC_HandleTypeDef *)hUsbDeviceFS.pClassDataCmsit[hUsbDeviceFS.id];

  // [Phase 16] P1-04: 本函数在 USB 中断上下文运行，不能改写解析器/
  // 批量状态（那些变量只由 usbrxTask 使用），也不在这里调用
  // can_set_bulk_mode()。只置 pending：
  //   - usbrxTask 在任务上下文先退出批量模式，再复位解析状态；
  //   - usbtxTask 在任务上下文归还可能被在途传输占用的 tx 锁。
  // 断链/重枚举时在途传输的 TransmitCplt 不会再来，必须由任务侧恢复。
  // [Phase 17] 先递增会话代际，再置 pending：任务侧在临界区内同时读取
  // 两者，看到 pending 时必然看到新代际，drain 不会把旧消息误判为当前
  // 会话（也不会在新代际尚未发布时把旧消息保留下来）。8 位读写在
  // Cortex-M4 上原子；本函数是唯一写者。
  usb_session_generation++;
  usb_rx_reset_pending = 1U;
  usb_tx_reset_pending = 1U;

  // osMemoryPoolFree() 在本工程的 CMSIS-RTOS2 包装层里检测 IPSR 并使用
  // FromISR 临界区/信号量接口，可在 USB ISR 中调用。RxBuffer 可能为
  // NULL（池满时 CDC_Receive_FS() 会显式置 NULL），不能传给释放接口。
  if ((hcdc != NULL) && (hcdc->RxBuffer != NULL))
    osMemoryPoolFree(usb_rx_msg_MemPool, hcdc->RxBuffer);

  return (USBD_OK);
  /* USER CODE END 4 */
}

/**
  * @brief  Manage the CDC class requests
  * @param  cmd: Command code
  * @param  pbuf: Buffer containing command data (request parameters)
  * @param  length: Number of data to be sent (in bytes)
  * @retval Result of the operation: USBD_OK if all operations are OK else USBD_FAIL
  */
static int8_t CDC_Control_FS(uint8_t cmd, uint8_t* pbuf, uint16_t length)
{
  /* USER CODE BEGIN 5 */

  switch (cmd)
  {
  case CDC_SEND_ENCAPSULATED_COMMAND:

    break;

  case CDC_GET_ENCAPSULATED_RESPONSE:

    break;

  case CDC_SET_COMM_FEATURE:

    break;

  case CDC_GET_COMM_FEATURE:

    break;

  case CDC_CLEAR_COMM_FEATURE:

    break;

    /*******************************************************************************/
    /* Line Coding Structure                                                       */
    /*-----------------------------------------------------------------------------*/
    /* Offset | Field       | Size | Value  | Description                          */
    /* 0      | dwDTERate   |   4  | Number |Data terminal rate, in bits per second*/
    /* 4      | bCharFormat |   1  | Number | Stop bits                            */
    /*                                        0 - 1 Stop bit                       */
    /*                                        1 - 1.5 Stop bits                    */
    /*                                        2 - 2 Stop bits                      */
    /* 5      | bParityType |  1   | Number | Parity                               */
    /*                                        0 - None                             */
    /*                                        1 - Odd                              */
    /*                                        2 - Even                             */
    /*                                        3 - Mark                             */
    /*                                        4 - Space                            */
    /* 6      | bDataBits  |   1   | Number Data bits (5, 6, 7, 8 or 16).          */
    /*******************************************************************************/
  case CDC_SET_LINE_CODING:

    break;

  case CDC_GET_LINE_CODING:

    break;

  case CDC_SET_CONTROL_LINE_STATE:

    break;

  case CDC_SEND_BREAK:

    break;

  default:
    break;
  }

  return (USBD_OK);
  /* USER CODE END 5 */
}

/**
  * @brief  Data received over USB OUT endpoint are sent over CDC interface
  *         through this function.
  *
  *         @note
  *         This function will issue a NAK packet on any OUT packet received on
  *         USB endpoint until exiting this function. If you exit this function
  *         before transfer is complete on CDC interface (ie. using DMA controller)
  *         it will result in receiving more data while previous ones are still
  *         not sent.
  *
  * @param  Buf: Buffer of data to be received
  * @param  Len: Number of data received (in bytes)
  * @retval Result of the operation: USBD_OK if all operations are OK else USBD_FAIL
  */
static int8_t CDC_Receive_FS(uint8_t* Buf, uint32_t *Len)
{
  /* USER CODE BEGIN 6 */
  usb_rx_msg_buf_t usb_rx_msg_buf;
  uint8_t *usb_rx_buf;
  BaseType_t queued;

  /*
   * [Phase 30 复核] This packet was accepted only because CLEAR_FEATURE
   * temporarily re-validated an OUT endpoint whose RX pool was exhausted;
   * it lives in the static discard buffer, not in the message pool, and a
   * second CLEAR_FEATURE may re-arm the same buffer before usbrxTask runs.
   * Drop it (the host's transfer would have been NAKed without the discard
   * arm) and park the endpoint so the token path restores a real buffer.
   */
  if (Buf == usbd_cdc_discard_buffer())
  {
    (void)USBD_CDC_SetRxBuffer(&hUsbDeviceFS, NULL);
    osSemaphoreRelease(usb_rx_full_lock_Semaphore);
    return (USBD_OK);
  }

  usb_rx_msg_buf.buf = Buf;
  usb_rx_msg_buf.len = (uint16_t)Len[0];
  // [Phase 17] 本回调与 CDC_DeInit_FS() 同在 USB IRQ 上下文，二者不会
  // 交错；这里读到的是本 OUT 包所属会话的代际。
  usb_rx_msg_buf.gen = usb_session_generation;
  if (__get_IPSR() != 0U)
    queued = xQueueSendToBackFromISR(usb_rx_Queue, &usb_rx_msg_buf, NULL);
  else
    queued = xQueueSendToBack(usb_rx_Queue, &usb_rx_msg_buf, 0);

  if (queued != pdPASS)
  {
    // [Phase 23] 队列满时消息没有交给 usbrxTask，必须在这里归还池块，
    // 否则每次入队失败都会泄漏一个 RX 缓冲。CDC_Init_FS 的静态兜底
    // 缓冲不在池内，osMemoryPoolFree() 会安全返回参数错误。
    error_assert(ERR_FULLBUF_USBRX);
    osMemoryPoolFree(usb_rx_msg_MemPool, Buf);
  }

  if ((osMemoryPoolGetSpace(usb_rx_msg_MemPool) > 0))
  {
    usb_rx_buf = (uint8_t *)osMemoryPoolAlloc(usb_rx_msg_MemPool, 0U);
    if (usb_rx_buf != NULL)
    {
      // [Phase 16] P1-04: SetRxBuffer() 在 DeInit 已把 pClassData 置 NULL
      // 时返回 USBD_FAIL。此时刚分配的块既没有挂到端点，也不会被
      // CDC_DeInit_FS() 释放，必须在这里归还池，避免热插拔泄漏。
      if (USBD_CDC_SetRxBuffer(&hUsbDeviceFS, usb_rx_buf) == USBD_OK)
      {
        // [Phase 30 复核] 主机可能在本包到达后 SET_FEATURE(HALT)；此时
        // 重新武装会把 RX 从 STALL 改回 VALID，悄悄解除主机的 pause。
        // 保留 RxBuffer 绑定但不武装，CLEAR_FEATURE 恢复路径会用它重挂。
        if (USBD_LL_IsStallEP(&hUsbDeviceFS, CDC_OUT_EP) == 0U)
          USBD_CDC_ReceivePacket(&hUsbDeviceFS);
      }
      else
        osMemoryPoolFree(usb_rx_msg_MemPool, usb_rx_buf);
    }
    else
    {
      // [Phase 6] 检查空间后仍可能被其它生产者抢走；绝不能用 NULL
      // 准备 OUT 端点。清空 RxBuffer，等 usbrxTask 重新武装。
      USBD_CDC_SetRxBuffer(&hUsbDeviceFS, NULL);
      osSemaphoreRelease(usb_rx_full_lock_Semaphore);
    }
  }
  else
  {
    // [Phase 6] 池满时没有新的 RxBuffer。必须清空 hcdc->RxBuffer：
    // 否则 CDC_DeInit_FS() 会把刚入队的 Buf 再释放一次（双重释放）。
    // 本端点未重新武装，usbrxTask 释放块后会通过 lock 信号量重新武装。
    USBD_CDC_SetRxBuffer(&hUsbDeviceFS, NULL);
    osSemaphoreRelease(usb_rx_full_lock_Semaphore);
  }

  return (USBD_OK);
  
  /* USER CODE END 6 */
}

/**
  * @brief  CDC_Transmit_FS
  *         Data to send over USB IN endpoint are sent over CDC interface
  *         through this function.
  *         @note
  *
  *
  * @param  Buf: Buffer of data to be sent
  * @param  Len: Number of data to be sent (in bytes)
  * @retval USBD_OK if all operations are OK else USBD_FAIL or USBD_BUSY
  */
uint8_t CDC_Transmit_FS(uint8_t* Buf, uint16_t Len)
{
  uint8_t result = USBD_OK;
  /* USER CODE BEGIN 7 */
  USBD_CDC_HandleTypeDef *hcdc = (USBD_CDC_HandleTypeDef *)hUsbDeviceFS.pClassData;
  if (hcdc->TxState != 0)
  {
    return USBD_BUSY;
  }
  USBD_CDC_SetTxBuffer(&hUsbDeviceFS, Buf, Len);
  result = USBD_CDC_TransmitPacket(&hUsbDeviceFS);
  while (hcdc->TxState)
    ;
  /* USER CODE END 7 */
  return result;
}

/**
  * @brief  CDC_TransmitCplt_FS
  *         Data transmitted callback
  *
  *         @note
  *         This function is IN transfer complete callback used to inform user that
  *         the submitted Data is successfully sent over USB.
  *
  * @param  Buf: Buffer of data to be received
  * @param  Len: Number of data received (in bytes)
  * @retval Result of the operation: USBD_OK if all operations are OK else USBD_FAIL
  */
static int8_t CDC_TransmitCplt_FS(uint8_t *Buf, uint32_t *Len, uint8_t epnum)
{
  uint8_t result = USBD_OK;
  /* USER CODE BEGIN 13 */
  UNUSED(epnum);

  //osMemoryPoolFree(usb_tx_msg_MemPool, Buf);
  osSemaphoreRelease(usb_tx_lock_Semaphore);
  /* USER CODE END 13 */
  return result;
}

/* USER CODE BEGIN PRIVATE_FUNCTIONS_IMPLEMENTATION */
/* [Phase 17] 在任务/ISR 上下文原子读取“是否已配置 + 当前会话代际”。
 * cdc_transmit() 用它拒绝断链/重枚举期间产生的新消息，并给消息打上
 * 入队时所在会话的代际。临界区同时读取两个值，避免“读到 configured
 * 之后 DeInit 递增代际、消息却被标记成新会话”的竞态。 */
static uint8_t usb_session_snapshot(uint8_t *gen)
{
  uint8_t configured;

  if (__get_IPSR() != 0U)
  {
    UBaseType_t isrm = taskENTER_CRITICAL_FROM_ISR();
    configured = (hUsbDeviceFS.dev_state == USBD_STATE_CONFIGURED) ? 1U : 0U;
    *gen = usb_session_generation;
    taskEXIT_CRITICAL_FROM_ISR(isrm);
  }
  else
  {
    taskENTER_CRITICAL();
    configured = (hUsbDeviceFS.dev_state == USBD_STATE_CONFIGURED) ? 1U : 0U;
    *gen = usb_session_generation;
    taskEXIT_CRITICAL();
  }

  return configured;
}

/* [Phase 16] P1-03: 任务上下文的限频错误记录。主机短暂暂停读取时，
 * usb_tx_lock_Semaphore 可能每 100 ms 超时一次；错误寄存器只需记录
 * 最近一次发生时间，不必每个超时都刷新。 */
static void usb_tx_note_error(error_t err)
{
  uint32_t now = HAL_GetTick();
  uint32_t last = error_timestamp(err);

  if ((last == 0U) || ((now - last) >= USB_TX_ERROR_LOG_PERIOD_MS))
    error_assert(err);
}

/*
 * [Phase 16] P1-03: 在任务临界区内读 hcdc->TxState。CDC_DeInit_FS() 会
 * 释放 pClassData（hcdc），若任务在检查 pClassData 之后、读 TxState 之前
 * 被 USB ISR 抢占，就会 use-after-free。USB IRQ 优先级 5 可被任务临界区
 * 屏蔽（见文件头 pending 注释）。
 */
static uint8_t usb_tx_in_flight(void)
{
  uint8_t in_flight;

  taskENTER_CRITICAL();
  {
    USBD_CDC_HandleTypeDef *hcdc =
        (USBD_CDC_HandleTypeDef *)hUsbDeviceFS.pClassData;

    in_flight = ((hcdc != NULL) && (hcdc->TxState != 0U)) ? 1U : 0U;
  }
  taskEXIT_CRITICAL();

  return in_flight;
}

/*
 * [Phase 16] P1-03: 检查 SetTxBuffer/TransmitPacket 的返回值，并用任务
 * 临界区避免 DeInit ISR 在两次调用之间释放 hcdc。返回值：
 *   USBD_OK    已提交（传输完成前 tx_buf 仍被 USB 外设引用）
 *   USBD_BUSY  上一包未完成，调用者应退避重试同一缓冲
 *   USBD_FAIL  pClassData 为 NULL（DeInit）或参数非法
 */
static uint8_t usb_tx_submit(uint8_t *buf, uint32_t len)
{
  uint8_t result = USBD_FAIL;

  taskENTER_CRITICAL();
  // [Phase 30 复核] 主机 SET_FEATURE(HALT) 后不能再提交：HAL_PCD_EP_Transmit()
  // 会把 IN 端点从 STALL 改回 VALID，而 is_stall 仍为 1，HALT 被静默解除。
  // 读 is_stall 与提交都放在同一临界区，避免与 USB ISR 的 SET_FEATURE 竞争。
  if (USBD_LL_IsStallEP(&hUsbDeviceFS, CDC_IN_EP) != 0U)
    result = USBD_FAIL;
  else if (USBD_CDC_SetTxBuffer(&hUsbDeviceFS, buf, len) == USBD_OK)
    result = USBD_CDC_TransmitPacket(&hUsbDeviceFS);
  taskEXIT_CRITICAL();

  return result;
}

/*
 * [Phase 17] 任务上下文：从队列头部逐条丢弃旧会话消息。
 * - 只处理队首 gen != 当前代际 的项；遇到当前代际立即停止（FIFO 顺序）。
 * - 队列中后部若还有旧代际项（生产者被抢占后才迟到入队），由消费者在
 *   取出时逐条校验 gen 丢弃，绝不会被发送/解析。
 * - TX 队列只有 usbtxTask 消费，RX 队列只有 usbrxTask 消费；两个 drain
 *   各自只被对应任务调用，不存在两个任务并发 drain 同一队列或 double free。
 * - 不能用 xQueueReset()：它只重置队列索引，不归还 osMemoryPool 块。
 * - 重复断链/重复调用是幂等的：空队列不计数，已归还的块不会再次被取到。
 */
static void usb_tx_drain_stale(void)
{
  usb_tx_msg_buf_t *msg;

  // 每轮重新读取当前代际：drain 期间可能发生第二次 DeInit/重连，不能
  // 用进入函数时的快照，否则会把新会话消息误判为旧消息删除。
  while ((xQueuePeek(usb_tx_Queue, &msg, 0) == pdPASS) &&
         (msg->gen != usb_session_generation))
  {
    if (xQueueReceive(usb_tx_Queue, &msg, 0) != pdPASS)
      break;

    usb_tx_session_drop_count++;
    usb_tx_session_drop_bytes += msg->len;
    osMemoryPoolFree(usb_tx_msg_MemPool, msg);
  }
}

static void usb_rx_drain_stale(void)
{
  usb_rx_msg_buf_t msg;

  while ((xQueuePeek(usb_rx_Queue, &msg, 0) == pdPASS) &&
         (msg.gen != usb_session_generation))
  {
    if (xQueueReceive(usb_rx_Queue, &msg, 0) != pdPASS)
      break;

    usb_rx_session_drop_count++;
    usb_rx_session_drop_bytes += msg.len;
    osMemoryPoolFree(usb_rx_msg_MemPool, msg.buf);
  }
}

/*
 * [Phase 18] P-17-1: 消费“RX 池满待重挂”token，并按 OUT 端点真实状态
 * 决定是否重新武装。Phase 17 在 usbrxTask 的会话 reset 分支无条件
 * osSemaphoreAcquire(..., 0) 清除 token；如果该 token 是重枚举后的新会话
 * 在 reset 处理期间释放的，就会把唯一的重新武装请求吞掉：ISR 已用
 * SetRxBuffer(NULL) 让端点停止接收，而任务侧此后没有消息可处理，
 * 主机命令会被永久 NAK，直到再次插拔。
 *
 * 因此 token 只作为“端点可能未武装”的提示，不直接代表一次武装动作：
 *   - 临界区内检查 pClassData/RxBuffer；已武装说明 token 是旧会话残留，
 *     直接丢弃（不分配、不 double-arm）；
 *   - 仅在设备已配置且 RxBuffer == NULL 时分配池块并重新武装；
 *   - pClassData == NULL（断链/重枚举窗口）不武装，CDC_Init_FS() 会为
 *     新会话重新分配并武装；
 *   - SUSPENDED 等非 CONFIGURED 状态保留 token，等 resume 后重试；
 *   - 池暂无空闲块时归还 token，下一条消息或 10 ms 空闲轮询会再试。
 * USB IRQ 优先级 5 == configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY，
 * taskENTER_CRITICAL() 可屏蔽 DeInit/DataOut，检查与武装之间不会竞争。
 */
static void usb_rx_rearm_from_token(void)
{
  USBD_CDC_HandleTypeDef *hcdc;
  uint8_t *usb_rx_buf = NULL;
  uint8_t rearmed = 0U;

  if (osSemaphoreAcquire(usb_rx_full_lock_Semaphore, 0U) != osOK)
    return;

  taskENTER_CRITICAL();
  hcdc = (USBD_CDC_HandleTypeDef *)hUsbDeviceFS.pClassData;
  if (hcdc == NULL)
  {
    // 断链/重枚举窗口：旧会话 token 无意义，下一次 CDC_Init_FS() 会武装。
    taskEXIT_CRITICAL();
    return;
  }

  if (hUsbDeviceFS.dev_state != USBD_STATE_CONFIGURED)
  {
    // SUSPENDED（或配置切换中）不能安全武装；保留 token 供后续重试。
    taskEXIT_CRITICAL();
    osSemaphoreRelease(usb_rx_full_lock_Semaphore);
    return;
  }

  if (hcdc->RxBuffer != NULL)
  {
    // 端点已武装：token 是断链前的旧会话残留，丢弃。
    taskEXIT_CRITICAL();
    return;
  }

  // [Phase 30 复核] 主机 HALT 时不要武装：HAL_PCD_EP_Receive() 会把 OUT
  // 端点从 STALL 改回 VALID，静默解除 HALT。归还 token，等 CLEAR_FEATURE。
  if (USBD_LL_IsStallEP(&hUsbDeviceFS, CDC_OUT_EP) != 0U)
  {
    taskEXIT_CRITICAL();
    osSemaphoreRelease(usb_rx_full_lock_Semaphore);
    return;
  }

  usb_rx_buf = (uint8_t *)osMemoryPoolAlloc(usb_rx_msg_MemPool, 0U);
  if ((usb_rx_buf != NULL) &&
      (USBD_CDC_SetRxBuffer(&hUsbDeviceFS, usb_rx_buf) == USBD_OK))
  {
    USBD_CDC_ReceivePacket(&hUsbDeviceFS);
    rearmed = 1U;
  }
  taskEXIT_CRITICAL();

  if (usb_rx_buf == NULL)
  {
    // 池暂无空闲块：保持未武装并归还 token，等消费者释放池块后重试。
    osSemaphoreRelease(usb_rx_full_lock_Semaphore);
  }
  else if (rearmed == 0U)
  {
    // SetRxBuffer() 失败（理论上已被 pClassData 检查排除）：归还刚分配
    // 的块，避免泄漏；[Phase 19] 同时归还 token。否则未来驱动/状态检查
    // 变化使该分支可达时，端点保持未武装且 token 永久丢失，主机命令会
    // 一直 NAK 到下一次插拔（与 P-17-1 同类）。
    osMemoryPoolFree(usb_rx_msg_MemPool, usb_rx_buf);
    osSemaphoreRelease(usb_rx_full_lock_Semaphore);
  }
}

#if 0
void usbtxTask(void *argument)
{
	osDelay(2000);
	#include "can.h"
	can_set_bitrate(8);
	can_set_data_bitrate(5);
	can_enable();
	
	can_tx_msg_t test;
	test.data[0] = 0xaa;
	test.header.DataLength = 8;
	test.header.BitRateSwitch = FDCAN_BRS_ON;
	test.header.FDFormat = FDCAN_FD_CAN;
	test.header.Identifier = 0x00;
	test.header.IdType = FDCAN_STANDARD_ID;
	
	test.header.TxFrameType = FDCAN_DATA_FRAME;
	test.header.ErrorStateIndicator = FDCAN_ESI_ACTIVE;
	test.header.TxEventFifoControl = FDCAN_NO_TX_EVENTS;
	test.header.MessageMarker = 0;
  for (;;)
  {
		can_tx(&test);
		can_tx(&test);
		can_tx(&test);
		can_tx(&test);
//		can_tx(&test);
//		can_tx(&test);
		osDelay(1);
  }
}
#else
void usbtxTask(void *argument)
{
  usb_tx_msg_buf_t *usb_tx_msg_buf;
  usb_tx_msg_buf_t *usb_tx_msg_buf1;
  osStatus_t status;

//	uint8_t tx_buf[SLCAN_MTU*10];
	uint8_t *tx_buf = pvPortMalloc(SLCAN_MTU*10);
	if (tx_buf == NULL)
	{
		// [Phase 15] P1-02: 堆耗尽/碎片时不能继续 memcpy 到 NULL。
		// 记录错误位后每秒重试；期间不消费 USB TX 队列，队列满时
		// cdc_transmit() 会自行丢弃并置 ERR_FULLBUF_USBTX。
		error_assert(ERR_NULLBUF_USBTX);
		do
		{
			// [Phase 21] 保持 1 s 重试周期，但拆成 4×250 ms 并每段记
			// 心跳：单次 osDelay(1000) 与 1000 ms 过期阈值相等，调度
			// 抖动可能让一次合法等待被误判为任务卡死。
			for (uint32_t retry = 0U; retry < 4U; retry++)
			{
				osDelay(250);
				watchdog_note(WD_TASK_USBTX);
			}
			tx_buf = pvPortMalloc(SLCAN_MTU*10);
		} while (tx_buf == NULL);
	}

	uint32_t tx_len;

  for (;;)
  {
    uint8_t configured;
    uint8_t session_end;

    // [Phase 20] P2-06: 每轮循环（含未配置、队列空闲、BUSY 重试）都记
    // 心跳；最长阻塞点是 100 ms 的 xQueuePeek，远小于 1000 ms 阈值。
    watchdog_note(WD_TASK_USBTX);

    // [Phase 16/17] 在同一个任务临界区内读取并清除 DeInit pending、
    // 读取 dev_state 与当前会话代际。CDC_DeInit_FS() 先递增代际再置
    // pending；USB IRQ 优先级 5 可被任务临界区屏蔽，因此这里不会读到
    // “新 pending + 旧代际”的半更新状态。
    //
    // 会话结束 = DeInit pending，或 configured→unconfigured 边沿。
    // 前者覆盖正常断链/重枚举；后者覆盖 dev_state 已改变但 DeInit 尚未
    // 执行的窗口。主机暂停读取时 dev_state 始终是 CONFIGURED，不会触发
    // 这里，队列数据保留。
    taskENTER_CRITICAL();
    {
      uint8_t reset = usb_tx_reset_pending;

      configured = (hUsbDeviceFS.dev_state == USBD_STATE_CONFIGURED) ? 1U : 0U;
      if (reset != 0U)
        usb_tx_reset_pending = 0U;
      session_end = (reset != 0U) ||
                    ((usb_tx_was_configured != 0U) && (configured == 0U));
      usb_tx_was_configured = configured;
    }
    taskEXIT_CRITICAL();

    if (session_end != 0U)
    {
      // [Phase 16] 断链/复位时在途传输的 TransmitCplt 不会再来，锁计数
      // 需要由任务上下文归还。二值信号量最大计数为 1，重复 release 不
      // 累积；在途的 tx_buf 是 pvPortMalloc 缓冲，不属于消息池，不能
      // 在这里释放。
      (void)osSemaphoreRelease(usb_tx_lock_Semaphore);

      // [Phase 17] 逐条归还旧会话消息（xQueueReset 会泄漏池块）。只删
      // 队列头部的旧代际项；重连后已入队的新会话响应（gen 等于当前
      // 代际）保留，避免误删主机重连后立即发送的 V 响应。
      usb_tx_drain_stale();
    }

    // [Phase 17] USB 未配置/断开：cdc_transmit() 已在入队端拒绝新消息，
    // 这里不再消费队列。断链期间 CAN TXC 仍可能产生 ACK/BEL 计数，
    // 每 10 ms 丢弃一次，避免重连后补发旧 `\r`（cangaroo 可能误记为
    // ACK）。主机暂停读取不会进入本分支（dev_state 仍为 CONFIGURED）。
    if (configured == 0U)
    {
      can_discard_ascii_notifications();
      osDelay(10);
      continue;
    }

    // [Phase 16] P1-03: 先在“不持有发送锁”的情况下等待消息。队列空闲时
    // 任务睡眠在 xQueuePeek()，不会在 acquire/release 之间空转（本任务
    // 优先级 34，空转会饿死 canrx/cantx）；也不会因持有锁而阻塞 DeInit
    // pending 的处理。超时只是空闲，不是错误。
    if (xQueuePeek(usb_tx_Queue, &usb_tx_msg_buf, USB_TX_LOCK_TIMEOUT_MS) != pdPASS)
      continue;

    // [Phase 17] 队列后部可能残留旧会话消息（drain 遇到新代际即停止）。
    // 在取得发送锁之前直接取走并归还，既不发往 USB，也不占用锁。
    if (usb_tx_msg_buf->gen != usb_session_generation)
    {
      if (xQueueReceive(usb_tx_Queue, &usb_tx_msg_buf, 0) == pdPASS)
      {
        usb_tx_session_drop_count++;
        usb_tx_session_drop_bytes += usb_tx_msg_buf->len;
        osMemoryPoolFree(usb_tx_msg_MemPool, usb_tx_msg_buf);
      }
      continue;
    }

    // [Phase 17] 记录本条消息的代际。合并批次时只合并同一代际的消息：
    // 若合并期间发生 DeInit/重连，新会话消息必须留在队列里交给下一轮，
    // 不能被 memcpy 进即将被丢弃的 tx_buf（池块已在 memcpy 后归还，
    // 丢掉就永久丢失）。
    uint8_t msg_gen = usb_tx_msg_buf->gen;

    status = osSemaphoreAcquire(usb_tx_lock_Semaphore, USB_TX_LOCK_TIMEOUT_MS);
    if (status != osOK)
    {
      // 上一包尚未完成（主机暂停读取/IN 端点 NAK）或锁正在等待 DeInit
      // 恢复。只记录限频错误并继续等待：不释放锁（本任务未持有），
      // 不清空队列；消息仍留在队列里。
      usb_tx_lock_timeout_count++;
      usb_tx_note_error(ERR_USBTX_BUSY);
      continue;
    }

    // [Phase 16] P1-03: 锁已取得但 TxState 仍非 0，说明锁计数与在途状态
    // 失配（只可能由断链/超时恢复造成）。归还锁并等待传输结束，期间
    // 不消费队列，避免覆盖仍被 USB 外设读取的 tx_buf。
    if (usb_tx_in_flight())
    {
      usb_tx_lock_timeout_count++;
      usb_tx_note_error(ERR_USBTX_BUSY);
      (void)osSemaphoreRelease(usb_tx_lock_Semaphore);
      osDelay(10);
      continue;
    }

    // 真正取走消息：只有本任务消费，xQueuePeek() 成功后这里应当成功；
    // 用 0 超时避免在持锁状态下阻塞。
    if (xQueueReceive(usb_tx_Queue, &usb_tx_msg_buf, 0) != pdPASS)
    {
      (void)osSemaphoreRelease(usb_tx_lock_Semaphore);
      continue;
    }

    memcpy(tx_buf, usb_tx_msg_buf->data, usb_tx_msg_buf->len);
    tx_len = usb_tx_msg_buf->len;
    // 合并后立即归还池块；tx_buf 本身不属于消息池，后续丢弃只统计
    // 字节数，不能再次 osMemoryPoolFree()（否则 double free）。
    osMemoryPoolFree(usb_tx_msg_MemPool, usb_tx_msg_buf);

    while (xQueuePeek(usb_tx_Queue, &usb_tx_msg_buf1, 0) == pdPASS)
    {
      // [Phase 17] 只合并同一会话代际的消息；不同代际留在队列中，
      // 由下一轮按“新会话保留 / 旧会话丢弃”处理。
      if (usb_tx_msg_buf1->gen != msg_gen)
        break;
      if (xQueueReceive(usb_tx_Queue, &usb_tx_msg_buf1, 0) != pdPASS)
        break;

      memcpy(&tx_buf[tx_len], usb_tx_msg_buf1->data, usb_tx_msg_buf1->len);
      tx_len += usb_tx_msg_buf1->len;
      osMemoryPoolFree(usb_tx_msg_MemPool, usb_tx_msg_buf1);

      if (tx_len > SLCAN_MTU * 9)
      {
        break;
      }
    }

    // [Phase 16] P1-03: 检查提交结果。USBD_BUSY 表示上一包未完成，
    // 用 1 ms 退避重试同一 tx_buf；重试期间不取新消息，避免覆盖仍被
    // USB 外设读取的缓冲。超过 USB_TX_BUSY_RETRY_MAX_MS 后丢弃本缓冲，
    // 继续处理队列中的其它消息。
    {
      uint32_t retry_start_ms = HAL_GetTick();
      uint8_t submitted = 0U;

      for (;;)
      {
        uint8_t tx_result = usb_tx_submit(tx_buf, tx_len);

        if (tx_result == USBD_OK)
        {
          // 提交成功。锁由 CDC_TransmitCplt_FS() 在传输真正完成后释放；
          // 不能在这里提前释放，否则下一轮会覆盖仍在传输的 tx_buf。
          submitted = 1U;
          break;
        }

        // 提交过程中 USB 被复位/断开：本缓冲已无法发送，丢弃并归还锁。
        // 队列中的其它消息保持不动，等重新配置后继续。
        if ((hUsbDeviceFS.dev_state != USBD_STATE_CONFIGURED) ||
            usb_tx_reset_pending)
          break;

        if (tx_result == USBD_BUSY)
        {
          usb_tx_busy_retry_count++;
          // [Phase 20] P2-06: BUSY 重试最长 5 s（主机暂停读取属合法场景），
          // 必须在本循环内持续记心跳，否则 IWDG 会误复位。
          watchdog_note(WD_TASK_USBTX);
          if ((HAL_GetTick() - retry_start_ms) >= USB_TX_BUSY_RETRY_MAX_MS)
            break;
          osDelay(1);
          continue;
        }

        // USBD_FAIL：pClassData 为 NULL（DeInit）或参数非法，丢弃本缓冲。
        break;
      }

      if (submitted == 0U)
      {
        usb_tx_drop_count++;
        usb_tx_drop_bytes += tx_len;
        usb_tx_note_error(ERR_USBTX_DROP);
        (void)osSemaphoreRelease(usb_tx_lock_Semaphore);
      }
    }
  }
}
#endif

/* USER CODE BEGIN BULK_HELPERS */
// [Phase 2/3] 二进制批量模式辅助函数。仅在 usbrxTask 上下文调用
// （can_autobaud 内部使用 osDelay，不能从 ISR 调用）。

static void bulk_send_error_proto(uint8_t code, uint8_t proto)
{
    uint8_t buf[3 + SLCAN_BIN_CRC_LEN];
    int32_t len = slcan_bin_encode_error(buf, sizeof(buf), code, proto);

    if (len > 0)
        cdc_transmit_ex(buf, (uint16_t)len, USB_TX_REASON_BULK_RESP);
}

static void bulk_send_error(uint8_t code)
{
    bulk_send_error_proto(code, bulk_proto);
}

static void bulk_handle_stats(void)
{
    slcan_bin_stats_t stats;
    uint8_t buf[26 + SLCAN_BIN_CRC_LEN];
    int32_t len;

    can_get_stats(&stats);
    len = slcan_bin_encode_stats(buf, sizeof(buf), &stats, bulk_proto);
    if (len > 0)
        cdc_transmit_ex(buf, (uint16_t)len, USB_TX_REASON_STATS);
}

static void bulk_handle_tx_batch(void)
{
    const uint8_t *record = slcan_bulk_record_ptr();
    size_t record_len = slcan_bulk_record_length();
    int32_t count;
    int32_t i;

    count = slcan_bin_decode_tx_batch(record, record_len, bulk_tx_frames,
                                      SLCAN_BIN_MAX_BATCH, bulk_proto);
    if (count < 0)
    {
        bulk_send_error(slcan_bin_error_code(count));
        return;
    }

    // 批量模式下无法再发 ASCII 'O'；通道未打开时逐帧计为丢弃，避免把
    // 消息永久积压在 TX 队列里。
    if (can_is_enable() != ON_BUS)
    {
        for (i = 0; i < count; i++)
            can_note_tx_drop();
        return;
    }

    for (i = 0; i < count; i++)
    {
        const slcan_bin_frame_t *frame = &bulk_tx_frames[i];
        can_tx_msg_t *tx_msg;
        int32_t payload;

        tx_msg = (can_tx_msg_t *)osMemoryPoolAlloc(can_tx_msg_MemPool, 0U);
        if (tx_msg == NULL)
        {
            can_note_tx_drop();
            continue;
        }

        tx_msg->header.TxFrameType =
            ((frame->flags & SLCAN_BIN_FLAG_RTR) != 0U) ? FDCAN_REMOTE_FRAME
                                                        : FDCAN_DATA_FRAME;
        tx_msg->header.FDFormat =
            ((frame->flags & SLCAN_BIN_FLAG_FD) != 0U) ? FDCAN_FD_CAN
                                                       : FDCAN_CLASSIC_CAN;
        tx_msg->header.IdType =
            ((frame->flags & SLCAN_BIN_FLAG_EXT) != 0U) ? FDCAN_EXTENDED_ID
                                                        : FDCAN_STANDARD_ID;
        tx_msg->header.BitRateSwitch =
            ((frame->flags & SLCAN_BIN_FLAG_BRS) != 0U) ? FDCAN_BRS_ON
                                                        : FDCAN_BRS_OFF;
        tx_msg->header.ErrorStateIndicator =
            ((frame->flags & SLCAN_BIN_FLAG_ESI) != 0U) ? FDCAN_ESI_PASSIVE
                                                        : FDCAN_ESI_ACTIVE;
        tx_msg->header.TxEventFifoControl = FDCAN_NO_TX_EVENTS;
        tx_msg->header.MessageMarker = 0U;
        tx_msg->header.Identifier = frame->id;
        // 协议 dlc 就是 FDCAN DLC 码（0..15）
        tx_msg->header.DataLength = frame->dlc;

        memset(tx_msg->data, 0, sizeof(tx_msg->data));
        payload = slcan_bin_payload_len(frame->flags, frame->dlc);
        if (payload > 0)
            memcpy(tx_msg->data, frame->data, (size_t)payload);

        // [Phase 3] can_tx() 接管 tx_msg：成功入队由 cantxTask 释放，
        // 失败由 can_tx() 内部释放并计入 0x82 dropped。这里不再释放。
        (void)can_tx(tx_msg);
    }
}

static void bulk_handle_autobaud(void)
{
    slcan_bin_autobaud_request_t request;
    slcan_bin_autobaud_response_t response;
    const uint8_t *record = slcan_bulk_record_ptr();
    size_t record_len = slcan_bulk_record_length();
    uint8_t buf[7 + SLCAN_BIN_CRC_LEN];
    int32_t rc;
    int32_t len;

    rc = slcan_bin_decode_autobaud_request(record, record_len, &request,
                                           bulk_proto);
    if (rc < 0)
    {
        bulk_send_error(slcan_bin_error_code(rc));
        return;
    }

    // 扫描期间总线必须已关闭；失败路径只可能是 BUS_ON（参数已由解码校验）。
    rc = can_autobaud(request.timeout_ms, &response.rate_code,
                      &response.detected, &response.elapsed_ms);
    if (rc < 0)
    {
        bulk_send_error(SLCAN_BIN_ERRC_BUS_ON);
        return;
    }

    len = slcan_bin_encode_autobaud_response(buf, sizeof(buf), &response,
                                             bulk_proto);
    if (len > 0)
        cdc_transmit_ex(buf, (uint16_t)len, USB_TX_REASON_BULK_RESP);
}

static void bulk_handle_filter(void)
{
    slcan_bin_filter_t filter;
    const uint8_t *record = slcan_bulk_record_ptr();
    size_t record_len = slcan_bulk_record_length();
    uint8_t buf[14 + SLCAN_BIN_CRC_LEN];
    int32_t rc;
    int32_t len;

    rc = slcan_bin_decode_filter_request(record, record_len, &filter,
                                         bulk_proto);
    if (rc < 0)
    {
        bulk_send_error(slcan_bin_error_code(rc));
        return;
    }

    // can_set_std_filter()/can_set_ext_filter() 只在 OFF_BUS 下保存配置；
    // 批量模式下主机无法再发 ASCII 'O'，所以明确回 BUS_ON 而不是静默丢弃。
    if (can_is_enable() != OFF_BUS)
    {
        bulk_send_error(SLCAN_BIN_ERRC_BUS_ON);
        return;
    }

    can_set_std_filter(filter.std_id, filter.std_mask);
    can_set_ext_filter(filter.ext_id, filter.ext_mask);

    // 回显实际生效的配置；下一次 can_enable() 才会写入 FDCAN 硬件。
    len = slcan_bin_encode_filter_ack(buf, sizeof(buf), &filter, bulk_proto);
    if (len > 0)
        cdc_transmit_ex(buf, (uint16_t)len, USB_TX_REASON_BULK_RESP);
}

static void bulk_handle_bus_stats(void)
{
    int32_t len;

    can_get_bus_stats(&bulk_bus_stats);
    len = slcan_bin_encode_bus_stats(bulk_bus_stats_buf,
                                     sizeof(bulk_bus_stats_buf),
                                     &bulk_bus_stats, bulk_proto);
    if (len > 0)
        cdc_transmit_ex(bulk_bus_stats_buf, (uint16_t)len,
                        USB_TX_REASON_STATS);
}

static void bulk_handle_timesync(void)
{
    const uint8_t *record = slcan_bulk_record_ptr();
    size_t record_len = slcan_bulk_record_length();
    int32_t rc;
    int32_t len;

    rc = slcan_bin_decode_timesync_request(record, record_len,
                                           &bulk_timesync_request, bulk_proto);
    if (rc < 0)
    {
        bulk_send_error(slcan_bin_error_code(rc));
        return;
    }

    bulk_timesync_response.device_tick = can_get_device_tick();
    bulk_timesync_response.device_ms = can_get_device_ms();
    bulk_timesync_response.host_ms_echo = bulk_timesync_request.host_ms;

    len = slcan_bin_encode_timesync_response(bulk_timesync_buf,
                                             sizeof(bulk_timesync_buf),
                                             &bulk_timesync_response,
                                             bulk_proto);
    if (len > 0)
        cdc_transmit_ex(bulk_timesync_buf, (uint16_t)len,
                        USB_TX_REASON_BULK_RESP);
}

static void bulk_handle_device_info(void)
{
    const uint8_t *record = slcan_bulk_record_ptr();
    size_t record_len = slcan_bulk_record_length();
    int32_t rc;
    int32_t len;

    rc = slcan_bin_decode_device_info_request(record, record_len, bulk_proto);
    if (rc < 0)
    {
        bulk_send_error(slcan_bin_error_code(rc));
        return;
    }

    device_info_fill(&bulk_device_info);
    len = slcan_bin_encode_device_info(bulk_device_info_buf,
                                       sizeof(bulk_device_info_buf),
                                       &bulk_device_info, bulk_proto);
    if (len > 0)
        cdc_transmit_ex(bulk_device_info_buf, (uint16_t)len,
                        USB_TX_REASON_BULK_RESP);
}

static void bulk_handle_uart_stats(void)
{
    const uint8_t *record = slcan_bulk_record_ptr();
    size_t record_len = slcan_bulk_record_length();
    int32_t rc;
    int32_t len;

    rc = slcan_bin_decode_uart_stats_request(record, record_len, bulk_proto);
    if (rc < 0)
    {
        bulk_send_error(slcan_bin_error_code(rc));
        return;
    }

    uart_bridge_fill_stats(&bulk_uart_stats);
    len = slcan_bin_encode_uart_stats(bulk_uart_stats_buf,
                                      sizeof(bulk_uart_stats_buf),
                                      &bulk_uart_stats, bulk_proto);
    if (len > 0)
        cdc_transmit_ex(bulk_uart_stats_buf, (uint16_t)len,
                        USB_TX_REASON_STATS);
}

static void bulk_handle_uart_flow(void)
{
    const uint8_t *record = slcan_bulk_record_ptr();
    size_t record_len = slcan_bulk_record_length();
    uint8_t mode = 0U;
    int32_t rc;
    int32_t len;

    rc = slcan_bin_decode_uart_flow_request(record, record_len, &mode,
                                            bulk_proto);
    if (rc < 0)
    {
        bulk_send_error(slcan_bin_error_code(rc));
        return;
    }

    rc = uart_set_flow_control(
        (mode == SLCAN_BIN_UART_FLOW_MODE_XON_XOFF) ? UART_FLOW_XON_XOFF
                                                    : UART_FLOW_NONE);
    if (rc != 0)
    {
        bulk_send_error(SLCAN_BIN_ERRC_FLAGS);
        return;
    }

    len = slcan_bin_encode_uart_flow_response(bulk_uart_flow_buf,
                                              sizeof(bulk_uart_flow_buf),
                                              mode, bulk_proto);
    if (len > 0)
        cdc_transmit_ex(bulk_uart_flow_buf, (uint16_t)len,
                        USB_TX_REASON_BULK_RESP);
}

/* [Phase 7] 如果启动阶段 can_init()/can_enable() 失败，进入批量模式后
 * 补发一条 0x07 event=14。错误寄存器同时可通过 ASCII 'V' 查看。 */
static void bulk_send_init_error(void)
{
    slcan_bin_error_event_t event;
    int32_t len;

    if (!error_occurred(ERR_PERIPHINIT))
        return;

    event.event = SLCAN_BIN_ERR_EVT_INIT_FAILURE;
    event.bus_state = SLCAN_BIN_BUS_STATE_UNKNOWN;
    event.tec = 0U;
    event.rec = 0U;
    event.timestamp = HAL_GetTick();

    len = slcan_bin_encode_error_event(bulk_init_error_buf,
                                       sizeof(bulk_init_error_buf), &event,
                                       bulk_proto);
    if (len > 0)
        cdc_transmit_ex(bulk_init_error_buf, (uint16_t)len,
                        USB_TX_REASON_ERROR_EVT);
}

static void bulk_enter(uint8_t proto)
{
    uint8_t ack[2 + 1 + 1 + SLCAN_BIN_CRC_LEN];
    int32_t len;

    // 允许在 ON_BUS 时进入：进入后本任务只解析二进制，主机无法再用
    // ASCII 'O' 开通道，所以实际使用顺序是“配置 -> O -> H1 -> 进入”。
    // 切换窗口内可能已排队少量 ASCII RX 帧，主机应按“忽略非 0x55 字节”
    // 的方式越过它们（Python 工具的流解码器就是这么做的）。
    //
    // [Phase 16] P1-04: 先完成全部状态初始化与 CAN 侧切换，最后才用
    // 单字节 volatile 写发布 bulk_mode_active。DeInit ISR 不再写这个
    // 标志，因此不会出现“USB 侧 bulk、CAN 侧 ASCII”的两步写竞态。
    bulk_proto = proto;
    slcan_bulk_set_proto(proto);
    slcan_bulk_init();
    bulk_last_activity_ms = HAL_GetTick();
    can_set_bulk_proto(proto);
    can_set_bulk_mode(1U);
    bulk_mode_active = 1U;

    len = slcan_bin_encode_enter(ack, sizeof(ack), proto, 0U);
    if (len > 0)
        cdc_transmit_ex(ack, (uint16_t)len, USB_TX_REASON_BULK_RESP);

    // [Phase 7] 启动阶段初始化失败时，主机进入批量模式后立即能看到
    // 一条 0x07 event=14；正常设备不会发这条记录。
    bulk_send_init_error();
}

static void bulk_exit(void)
{
    uint8_t ack[2 + SLCAN_BIN_CRC_LEN];
    int32_t len;

    // 先入队 ACK 再切换编码路径；主机以 0x55 0x7F 作为批量流结束标志。
    len = slcan_bin_encode_exit(ack, sizeof(ack), bulk_proto);
    if (len > 0)
        cdc_transmit_ex(ack, (uint16_t)len, USB_TX_REASON_BULK_RESP);

    // [Phase 16] P1-04: 先退出 USB 侧批量标记（之后同一 USB 包内剩余的
    // 字节立即按 ASCII 解析），再退出 CAN 侧批量模式，顺序不可颠倒。
    bulk_mode_active = 0U;
    can_set_bulk_mode(0U);
    can_set_bulk_proto(SLCAN_BIN_PROTO_V1);
    slcan_bulk_set_proto(SLCAN_BIN_PROTO_V1);
    slcan_bulk_init();
    bulk_proto = SLCAN_BIN_PROTO_V1;
    bulk_enter_v2_len = 0U;
    bulk_enter_pending_ms = 0U;
}

static void bulk_handle_event(slcan_bulk_event_t evt)
{
    switch (evt)
    {
    case SLCAN_BULK_EVT_RECORD_READY:
        switch (slcan_bulk_record_type())
        {
        case SLCAN_BIN_TYPE_TX_BATCH:
            bulk_handle_tx_batch();
            break;
        case SLCAN_BIN_TYPE_STATS_QUERY:
            bulk_handle_stats();
            break;
        case SLCAN_BIN_TYPE_AUTOBAUD:
            bulk_handle_autobaud();
            break;
        case SLCAN_BIN_TYPE_FILTER:
            bulk_handle_filter();
            break;
        case SLCAN_BIN_TYPE_BUS_STATS_QUERY:
            bulk_handle_bus_stats();
            break;
        case SLCAN_BIN_TYPE_TIMESYNC:
            bulk_handle_timesync();
            break;
        case SLCAN_BIN_TYPE_DEVICE_INFO:
            bulk_handle_device_info();
            break;
        case SLCAN_BIN_TYPE_UART_STATS_QUERY:
            bulk_handle_uart_stats();
            break;
        case SLCAN_BIN_TYPE_UART_FLOW:
            bulk_handle_uart_flow();
            break;
        case SLCAN_BIN_TYPE_ERR_ACK:
            // [Phase 4] 主机可选确认，当前仅消费不回复。
            break;
        default:
            bulk_send_error(SLCAN_BIN_ERRC_TYPE);
            break;
        }
        break;

    case SLCAN_BULK_EVT_ERROR:
        bulk_send_error(slcan_bulk_last_error());
        break;

    case SLCAN_BULK_EVT_ENTER:
    {
        // 已在批量模式中重复进入：幂等回显（v2 带 CRC）
        uint8_t ack[2 + 1 + 1 + SLCAN_BIN_CRC_LEN];
        int32_t len = slcan_bin_encode_enter(ack, sizeof(ack), bulk_proto, 0U);

        if (len > 0)
            cdc_transmit_ex(ack, (uint16_t)len, USB_TX_REASON_BULK_RESP);
        break;
    }

    case SLCAN_BULK_EVT_EXIT:
        bulk_exit();
        break;

    default:
        break;
    }
}

/*
 * [Phase 16] P1-04: 在 usbrxTask 上下文复位一次 USB 会话状态。
 * CDC_DeInit_FS() 只置 usb_rx_reset_pending；这里按顺序：
 *   1. 退出 USB 侧批量标记（之后的字节立即按 ASCII 解析）；
 *   2. 丢弃上一会话未发送的 ASCII ACK/BEL，再退出 CAN 侧批量模式
 *      （can_set_bulk_mode 必须在任务上下文调用）；
 *   3. 复位协议版本、进入协商半帧与 slcan_bulk 状态机；
 *   4. 最后清 ASCII 解析状态与本次 USB 包内的局部索引。
 * 先退出批量、再清解析状态，避免 CAN 侧仍按二进制解释而 USB 侧已按
 * ASCII 解释（或反之）造成模式不一致。
 */
static void usb_rx_reset_session(uint16_t *data_index, uint16_t *raw_length)
{
    bulk_mode_active = 0U;
    // 旧实现从 USB ISR 调用 can_set_bulk_mode(0) 时，flush 因 IPSR 直接
    // 返回；现在在任务上下文，必须先丢弃上一会话未发送的 ASCII ACK/BEL，
    // 否则会 enqueue 到已断开的 USB TX 队列并在重连后补发。
    can_discard_ascii_notifications();
    can_set_bulk_mode(0U);
    can_set_bulk_proto(SLCAN_BIN_PROTO_V1);
    bulk_proto = SLCAN_BIN_PROTO_V1;
    bulk_enter_v2_len = 0U;
    bulk_enter_pending_ms = 0U;
    slcan_bulk_set_proto(SLCAN_BIN_PROTO_V1);
    slcan_bulk_init();
    // [Phase 23] 新 USB 会话默认回到 H0 ASCII 模式：纯 ASCII 主机不应
    // 继承上一会话的 H1 增强模式。
    slcan_reset_enhance_mode();
    usbrx_parse_state = PARSE_IDLE;
    usbrx_magic_ms = 0U;
    usbrx_raw_ms = 0U;
    usbrx_raw_discard = 0U;
    usbrx_raw_discard_first = 0U;
    usbrx_raw_discard_pending = 0U;
    usbrx_raw_discard_ms = 0U;
    usbrx_line_ms = 0U;
    *data_index = 0U;
    *raw_length = 0U;
}
/* USER CODE END BULK_HELPERS */

/* [Phase 26] H1 帧头是 0x80 + 8 个 ASCII 帧命令（t/T/r/R/d/D/b/B）。 */
static int usbrx_is_h1_header(uint8_t byte)
{
  return (byte == 0xC2U) || (byte == 0xC4U) || (byte == 0xD2U) ||
         (byte == 0xD4U) || (byte == 0xE2U) || (byte == 0xE4U) ||
         (byte == 0xF2U) || (byte == 0xF4U);
}

void usbrxTask(void *argument)
{
  usb_rx_msg_buf_t usb_rx_msg;
  int32_t result = 0;

  // [Phase 3] 解析状态改为文件作用域（usbrx_parse_state）。
  // [Phase 16] P1-04: CDC_DeInit_FS() 不再直接改写它；ISR 只置
  // usb_rx_reset_pending，由本任务在循环开头调用 usb_rx_reset_session()。
  // [FIX-P0-OVF] 缓冲区 139 字节，uint8_t 计数在越界前就会回绕，改用 uint16_t
  uint16_t data_index = 0;
  uint16_t raw_length = 0;
  uint8_t *data = pvPortMalloc(SLCAN_MTU);
  if (data == NULL)
  {
    // [Phase 15] P1-02: 不能把 NULL 当行缓冲使用。置错误位后每秒重试；
    // 重试期间不消费 usb_rx_Queue，RX 池耗尽时 CDC_Receive_FS() 会
    // 停止重新武装端点，不会崩溃或越界。
    error_assert(ERR_NULLBUF_USBRX);
    do
    {
      // [Phase 21] 同 usbtxTask：1 s 重试周期拆成 4×250 ms，每段记心跳，
      // 避免 1000 ms 等待与过期阈值相等造成误判。
      for (uint32_t retry = 0U; retry < 4U; retry++)
      {
        osDelay(250);
        watchdog_note(WD_TASK_USBRX);
      }
      data = pvPortMalloc(SLCAN_MTU);
    } while (data == NULL);
  }
  for (;;)
  {
    // [Phase 20] P2-06: 最长正常阻塞是 10 ms 的 xQueueReceive；autobaud
    // 扫描在 can.c 的循环内额外补记心跳。
    watchdog_note(WD_TASK_USBRX);

    // [Phase 16] P1-04: DeInit ISR 只置位，复位动作全部在本任务上下文。
    // 临界区保证“读-清”不会吞掉刚到达的新 DeInit 事件（USB IRQ 优先级 5
    // 会被 taskENTER_CRITICAL() 屏蔽）。即使清完后 ISR 又置位，下一轮
    // 循环会再复位一次，状态机幂等。
    if (usb_rx_reset_pending)
    {
      taskENTER_CRITICAL();
      usb_rx_reset_pending = 0U;
      taskEXIT_CRITICAL();
      usb_rx_reset_session(&data_index, &raw_length);

      // [Phase 17] RX 队列只由本任务消费，也由本任务负责 drain：逐条
      // 归还旧会话缓冲池块（xQueueReset 会泄漏）。
      // [Phase 18] P-17-1: 不再无条件 acquire 清除 rearm token。token
      // 可能是新会话在 reset 处理期间释放的；由 helper 按端点真实状态
      // 决定“丢弃陈旧 token / 立即重挂 / 保留待重试”。
      usb_rx_drain_stale();
      usb_rx_rearm_from_token();
    }

    if (xQueueReceive(usb_rx_Queue, &usb_rx_msg, 10) == pdPASS)
    {
      // [Phase 17] 防御性代际校验：drain 只清理队首的旧会话项，若旧项
      // 因生产者抢占而迟到、排在新会话项之后，就在这里整条丢弃，不解析
      // 任何字节（旧 'O'/'C'/'S' 等命令不能在重连后生效）。
      uint8_t stale = (usb_rx_msg.gen != usb_session_generation) ? 1U : 0U;

      for (uint32_t i = 0; (stale == 0U) && (i < usb_rx_msg.len); i++)
      {
        uint8_t byte;

        // [Phase 17] 解析期间若发生 DeInit/重枚举，立即停止本包剩余
        // 字节，避免旧会话命令的后续字节在新会话中被继续解释。
        if (usb_rx_msg.gen != usb_session_generation)
        {
          stale = 1U;
          break;
        }
        byte = usb_rx_msg.buf[i];

        // [Phase 26] 复核修正：重传帧可能从一个新的 USB 消息开始；在每条
        // 消息的首字节重新武装一次预判，避免只在超时后的第一条消息生效。
        if ((i == 0U) && (usbrx_parse_state == PARSE_RAW_DISCARD) &&
            (usbrx_raw_discard_first == 0U))
        {
          usbrx_raw_discard_first = 1U;
        }

        // [Phase 2] 批量模式：所有字节交给纯逻辑状态机（支持跨 USB 包累积）。
        if (bulk_mode_active)
        {
          bulk_last_activity_ms = HAL_GetTick();
          bulk_handle_event(slcan_bulk_feed(byte));
          continue;
        }

      reprocess:
        if(usbrx_parse_state == PARSE_IDLE)
        {
          data_index = 0;
          // [Phase 8] 空闲状态忽略空行/CRLF。上游实现把孤立的 '\r'/'\n'
          // 当作下一行的行首存入 data[0]，导致下一条命令以 '\r'/'\n' 开头
          // → default 分支 → BEL（docs/04 F-05）。忽略它们既不会重发上一
          // 帧，也不会污染下一条命令。
          if ((byte == '\r') || (byte == '\n'))
          {
            // ignore empty line
          }
          // [Phase 2] 增强模式 (H1) 下探测二进制进入记录 0x55 0x00。
          // 0x55 ('U') 不是本固件实现的 ASCII 命令；只有后随 0x00 时
          // 才切换到批量模式，其它情况仍按原 ASCII 路径处理。
          else if (slcan_is_enhance_mode() && (byte == SLCAN_BIN_MAGIC))
          {
            usbrx_magic_ms = HAL_GetTick();
            usbrx_parse_state = PARSE_BULK_MAGIC;
          }
          else
          {
            if (byte > SLCAN_EH_START)
            {
              if(slcan_is_enhance_mode())
              {
                usbrx_raw_ms = HAL_GetTick();
                usbrx_parse_state = PARSE_RAW_LENGTH;
              }
            }
            else
            {
              usbrx_line_ms = HAL_GetTick();
              usbrx_parse_state = PARSE_SLCAN;
            }
            data[data_index++] = byte;
          }
        }
        else if(usbrx_parse_state == PARSE_BULK_MAGIC)
        {
          if (byte == SLCAN_BIN_TYPE_ENTER)
          {
            // [Phase 3] 55 00 后等待版本字节；50 ms 内没有第三个字节
            // 则按 legacy v1 进入（空闲分支处理超时）。
            bulk_enter_pending_ms = HAL_GetTick();
            usbrx_parse_state = PARSE_BULK_ENTER_VER;
          }
          else
          {
            // 不是进入记录：0x55 作为普通 ASCII 行的行首，
            // 当前字节按 ASCII 流重新处理。
            usbrx_parse_state = PARSE_SLCAN;
            usbrx_line_ms = HAL_GetTick();
            data_index = 0;
            data[data_index++] = SLCAN_BIN_MAGIC;
            goto reprocess;
          }
        }
        else if(usbrx_parse_state == PARSE_BULK_ENTER_VER)
        {
          if (byte == SLCAN_BIN_PROTO_V1)
          {
            usbrx_parse_state = PARSE_IDLE;
            bulk_enter(SLCAN_BIN_PROTO_V1);
          }
          else if (byte == SLCAN_BIN_PROTO_V2)
          {
            bulk_enter_v2_len = 0U;
            usbrx_parse_state = PARSE_BULK_ENTER_V2;
          }
          else
          {
            // legacy v1 主机没有等待 ACK 就发了下一个字节：先进入 v1，
            // 再把该字节交给批量状态机。
            usbrx_parse_state = PARSE_IDLE;
            bulk_enter(SLCAN_BIN_PROTO_V1);
            bulk_handle_event(slcan_bulk_feed(byte));
          }
        }
        else if(usbrx_parse_state == PARSE_BULK_ENTER_V2)
        {
          if (bulk_enter_v2_len < sizeof(bulk_enter_v2))
            bulk_enter_v2[bulk_enter_v2_len++] = byte;

          if (bulk_enter_v2_len >= sizeof(bulk_enter_v2))
          {
            uint8_t enter_record[6] = {
                SLCAN_BIN_MAGIC, SLCAN_BIN_TYPE_ENTER, SLCAN_BIN_PROTO_V2,
                bulk_enter_v2[0], bulk_enter_v2[1], bulk_enter_v2[2]};
            uint8_t parsed_proto = 0U;
            uint8_t parsed_flags = 0U;
            int32_t rc = slcan_bin_decode_enter(enter_record,
                                                sizeof(enter_record),
                                                &parsed_proto, &parsed_flags);

            usbrx_parse_state = PARSE_IDLE;
            bulk_enter_v2_len = 0U;

            if (rc == SLCAN_BIN_OK)
            {
              bulk_enter(parsed_proto);
            }
            else
            {
              if (rc == SLCAN_BIN_ERR_CRC)
                slcan_bulk_note_crc_error();
              // 主机已表明 v2 意图，错误记录用 v2 格式回复。
              bulk_send_error_proto(slcan_bin_error_code(rc),
                                    SLCAN_BIN_PROTO_V2);
            }
          }
        }
        else if(usbrx_parse_state == PARSE_SLCAN)
        {
          // [Phase 23] 每个字节刷新行空闲计时：慢速输入仍可完成命令，
          // 但 1 s 无新字节后残缺行会被丢弃（见空闲分支）。
          usbrx_line_ms = HAL_GetTick();
          //  Process one whole buffer
          if (byte == '\r')
          {
            result = slcan_parse_str(data, data_index);
            if (result == SLCAN_OK)
            {
              cdc_transmit_ex(SLCAN_RET_OK, SLCAN_RET_LEN,
                              USB_TX_REASON_CMD_RESP);
            }
            else if (result == SLCAN_ERROR)
            {
              cdc_transmit_ex(SLCAN_RET_ERR, SLCAN_RET_LEN,
                              USB_TX_REASON_CMD_RESP);
            }
            usbrx_parse_state = PARSE_IDLE;
          }
          // [FIX-P0-OVF] 写 data[] 前检查容量。原实现先把 state 置 IDLE 仍执行
          // data[data_index++]，在 data_index == SLCAN_MTU 时多写 1 字节（UB）。
          // 超限后进入 DISCARD，丢弃到 '\r'，避免超长行尾部被当成新命令解析。
          else if (data_index >= SLCAN_MTU)
          {
            usbrx_parse_state = PARSE_DISCARD;
          }
          else
          {
            data[data_index++] = byte;
          }
        }
        else if(usbrx_parse_state == PARSE_RAW_LENGTH)
        {
          // [Phase 23] 随每个字节刷新 H1 半帧计时，慢速分片帧不会被
          // 帧首开始计算的 100 ms 超时中途清掉。
          usbrx_raw_ms = HAL_GetTick();
          // [Phase 26] 复核修正：只有已知 H1 帧头（0xC2..0xF4）才按新输入
          // 重同步；其它 > SLCAN_MTU-3 的字节仍按非法长度丢弃（保持原语义）。
          if ((byte > (SLCAN_MTU - 3U)) && (usbrx_is_h1_header(byte) != 0))
          {
            data_index = 0U;
            usbrx_parse_state = PARSE_IDLE;
            goto reprocess;
          }
          // [FIX-P0-OVF] raw_length 用 uint16_t 计算：uint8_t 下 0xFE/0xFF + 2
          // 会回绕成 0/1，使 PARSE_RAW 无边界地持续写入 data[]。
          // 合法总长 = 1 字节头 + 1 字节长度 + payload：下界为 2，上界为 SLCAN_MTU-1。
          raw_length = (uint16_t)byte + 2U;
          // [Phase 22] 长度 0 会让 PARSE_RAW 永不完成（raw_length == 2，
          // 写完长度字节后 data_index 已是 2），后续命令会被静默吞掉。
          if ((byte == 0U) || (raw_length > (SLCAN_MTU - 1U)))
          {
            usbrx_parse_state = PARSE_IDLE;
          }
          else
          {
            data[data_index++] = byte;
            usbrx_parse_state = PARSE_RAW;
          }
        }
        else if(usbrx_parse_state == PARSE_RAW)
        {
          // [Phase 23] 每个 payload 字节刷新 H1 半帧计时。
          usbrx_raw_ms = HAL_GetTick();
          // [FIX-P0-OVF] 每次写入前检查容量；raw_length 已校验，这里是防御性检查
          if (data_index >= SLCAN_MTU)
          {
            usbrx_parse_state = PARSE_IDLE;
          }
          else
          {
            data[data_index++] = byte;
            if(data_index == raw_length)
            {
              result = slcan_eh_parse_str(data);
              if (result == SLCAN_ERROR)
              {
                cdc_transmit_ex(SLCAN_RET_ERR, SLCAN_RET_LEN,
                                USB_TX_REASON_CMD_RESP);
              }
              usbrx_parse_state = PARSE_IDLE;
            }
          }
        }
        else if(usbrx_parse_state == PARSE_RAW_DISCARD_LENGTH)
        {
          // [Phase 26] H1 半帧超时时长度字节还没到：把下一字节当成长度，
          // 丢弃它声明的 payload，而不是把帧尾重新解析成命令/新帧。
          // [Phase 26] 复核修正：只有已知 H1 帧头才重同步；其它 >136 的
          // 字节不可能是长度，仍按非法长度回 IDLE。
          if ((byte > (SLCAN_MTU - 3U)) && (usbrx_is_h1_header(byte) != 0))
          {
            usbrx_raw_discard = 0U;
            usbrx_raw_discard_first = 0U;
            usbrx_parse_state = PARSE_IDLE;
            goto reprocess;
          }
          raw_length = (uint16_t)byte + 2U;
          if ((byte == 0U) || (raw_length > (SLCAN_MTU - 1U)))
          {
            usbrx_parse_state = PARSE_IDLE;
          }
          else
          {
            usbrx_raw_discard = (uint16_t)byte;
            usbrx_raw_discard_first = 1U;
            usbrx_raw_discard_ms = HAL_GetTick();
            usbrx_parse_state = PARSE_RAW_DISCARD;
          }
        }
        else if(usbrx_parse_state == PARSE_RAW_DISCARD)
        {
          // [Phase 26] 丢弃被放弃帧的剩余 payload；计数到 0 后下一字节
          // 才是新输入。复核修正：主机可能在超时后重传/重启一个新 H1 帧；
          // 对丢弃态的前两个字节做一次保守预判（已知帧头 + 合法长度），
          // 命中则重同步到新帧。payload 恰好以“帧头+合法长度”开头的概率
          // 很低，但这是协议没有显式 abort 时的取舍。
          uint8_t first = usbrx_raw_discard_first;

          usbrx_raw_discard_first = 0U;
          if ((first == 1U) && (usbrx_is_h1_header(byte) != 0))
          {
            usbrx_raw_discard_pending = byte;
            usbrx_raw_discard_first = 2U;
            usbrx_raw_discard_ms = HAL_GetTick();
          }
          else if ((first == 2U) &&
                   (byte != 0U) && (byte <= (SLCAN_MTU - 3U)))
          {
            data[0] = usbrx_raw_discard_pending;
            data_index = 1U;
            usbrx_raw_discard = 0U;
            usbrx_raw_discard_first = 0U;
            usbrx_parse_state = PARSE_RAW_LENGTH;
            goto reprocess;
          }
          else
          {
            // [Phase 26] 复核修正：first==2 时 pending 字节还未扣账。先扣
            // pending；如果它已经结束被放弃帧，当前字节是新输入，必须
            // 重新处理而不是一起吞掉。
            if (first == 2U)
            {
              if (usbrx_raw_discard > 0U)
              {
                usbrx_raw_discard--;
              }
              if (usbrx_raw_discard == 0U)
              {
                usbrx_parse_state = PARSE_IDLE;
                goto reprocess;
              }
            }
            if (usbrx_raw_discard > 0U)
            {
              usbrx_raw_discard--;
            }
            if (usbrx_raw_discard == 0U)
            {
              usbrx_parse_state = PARSE_IDLE;
            }
            usbrx_raw_discard_ms = HAL_GetTick();
          }
        }
        else if(usbrx_parse_state == PARSE_DISCARD)
        {
          // [Phase 23] 丢弃态也要刷新行空闲计时：主机停止发送 1 s 后
          // 放弃本行，避免下一条命令被永久吞掉。
          usbrx_line_ms = HAL_GetTick();
          // [FIX-P0-OVF] 丢弃整行直到 '\r'
          if (byte == '\r')
          {
            usbrx_parse_state = PARSE_IDLE;
          }
          // [Phase 28 复核] 已知 H1 帧头（>0x80）不可能是 ASCII 残行的
          // 一部分；H1 模式下按新帧重同步。否则丢弃态会把帧内的 0x0D
          // （扩展 8 字节帧的长度字节）当成行尾，把帧尾当 ASCII 解析。
          else if ((byte > SLCAN_EH_START) &&
                   (slcan_is_enhance_mode() != 0U) &&
                   (usbrx_is_h1_header(byte) != 0))
          {
            data_index = 0U;
            usbrx_raw_ms = HAL_GetTick();
            usbrx_parse_state = PARSE_RAW_LENGTH;
            data[data_index++] = byte;
          }
        }
      }
      if (stale != 0U)
      {
        usb_rx_session_drop_count++;
        usb_rx_session_drop_bytes += usb_rx_msg.len;
      }
      osMemoryPoolFree(usb_rx_msg_MemPool, usb_rx_msg.buf);
    }
    else
    {
      // [Phase 2] 批量模式：只有“半帧停滞”才复位并回 0x84；
      // 空闲但无半帧时保持批量模式，等待下一条记录。
      if (bulk_mode_active)
      {
        if (slcan_bulk_has_partial() &&
            ((HAL_GetTick() - bulk_last_activity_ms) >= SLCAN_BULK_TIMEOUT_MS))
        {
          slcan_bulk_reset();
          bulk_send_error(SLCAN_BIN_ERRC_SYNC);
        }
      }
      else if (usbrx_parse_state == PARSE_BULK_ENTER_VER)
      {
        // [Phase 3] 未带版本字节的 legacy v1 进入：50 ms 无第三字节则进入。
        if ((HAL_GetTick() - bulk_enter_pending_ms) >=
            SLCAN_BULK_ENTER_TIMEOUT_MS)
        {
          usbrx_parse_state = PARSE_IDLE;
          bulk_enter(SLCAN_BIN_PROTO_V1);
        }
      }
      else if (usbrx_parse_state == PARSE_BULK_ENTER_V2)
      {
        // v2 进入记录只收到一半：超时后丢弃并按 v2 回 0x84 SYNC。
        if ((HAL_GetTick() - bulk_enter_pending_ms) >= SLCAN_BULK_TIMEOUT_MS)
        {
          usbrx_parse_state = PARSE_IDLE;
          bulk_enter_v2_len = 0U;
          bulk_send_error_proto(SLCAN_BIN_ERRC_SYNC, SLCAN_BIN_PROTO_V2);
        }
      }
      else if (usbrx_parse_state == PARSE_BULK_MAGIC)
      {
        // [Phase 22] 孤立的 0x55：50 ms 内没有 0x00 则丢弃，避免把下一
        // 条命令的首字节当成 magic 的第二字节。
        if ((HAL_GetTick() - usbrx_magic_ms) >= SLCAN_BULK_ENTER_TIMEOUT_MS)
        {
          usbrx_parse_state = PARSE_IDLE;
        }
      }
      else if ((usbrx_parse_state == PARSE_RAW_LENGTH) ||
               (usbrx_parse_state == PARSE_RAW))
      {
        // [Phase 23] H1 半帧 100 ms 无新字节则丢弃；计时在每个字节上
        // 刷新（见 PARSE_RAW_LENGTH/PARSE_RAW），慢速分片帧不会被误杀。
        // [Phase 26] 不能直接回 PARSE_IDLE：帧尾 payload 会被当成新命令/
        // 新帧。长度已收到时按 raw_length - data_index 丢弃剩余 payload；
        // 长度未收到时进入 PARSE_RAW_DISCARD_LENGTH 等长度字节。
        if ((HAL_GetTick() - usbrx_raw_ms) >= SLCAN_BULK_TIMEOUT_MS)
        {
          if (usbrx_parse_state == PARSE_RAW)
          {
            usbrx_raw_discard = (uint16_t)(raw_length - data_index);
            usbrx_raw_discard_first = 1U;
            usbrx_raw_discard_ms = HAL_GetTick();
            usbrx_parse_state = PARSE_RAW_DISCARD;
          }
          else
          {
            usbrx_raw_discard_first = 0U;
            usbrx_raw_discard_ms = HAL_GetTick();
            usbrx_parse_state = PARSE_RAW_DISCARD_LENGTH;
          }
        }
      }
      else if ((usbrx_parse_state == PARSE_RAW_DISCARD_LENGTH) ||
               (usbrx_parse_state == PARSE_RAW_DISCARD))
      {
        // [Phase 26] 丢弃态也要有界：主机放弃帧/重启后不能永久吞输入。
        if ((HAL_GetTick() - usbrx_raw_discard_ms) >=
            SLCAN_LINE_IDLE_TIMEOUT_MS)
        {
          usbrx_raw_discard = 0U;
          usbrx_raw_discard_first = 0U;
          usbrx_parse_state = PARSE_IDLE;
        }
      }
      else if ((usbrx_parse_state == PARSE_SLCAN) ||
               (usbrx_parse_state == PARSE_DISCARD))
      {
        // [Phase 23] 残缺行/丢弃态空闲超时：主机停止发送 1 s 后放弃本行。
        // [Phase 28] 不能直接回 PARSE_IDLE：残行尾部会被当成新命令执行
        // （例如孤立的 'C' + CR）。超时后继续丢弃到下一个 CR，再回 IDLE；
        // 主机在超时后发的新命令会被丢弃到其 CR，之后恢复。
        if ((HAL_GetTick() - usbrx_line_ms) >= SLCAN_LINE_IDLE_TIMEOUT_MS)
        {
          data_index = 0U;
          usbrx_parse_state = PARSE_DISCARD;
          usbrx_line_ms = HAL_GetTick();
        }
      }
    }

    // [Phase 18] P-17-1: 每条消息处理完或 10 ms 空闲超时后核对一次。
    // token 只说明“端点可能未武装”；helper 负责丢弃旧会话残留、按需
    // 重新武装，或在 SUSPENDED/池满时保留 token 等待下一次重试。
    usb_rx_rearm_from_token();
  }
}

uint32_t usb_tx_Queue_space;
uint32_t usb_rx_Queue_space;
uint32_t usb_tx_msg_MemPool_space;
uint32_t usb_rx_msg_MemPool_space;
uint32_t usbrxTask_space;
uint32_t usbtxTask_space;
// [Phase 16] P1-03 USB TX 消费端计数快照（调试器读取；未改变二进制协议）
uint32_t usb_tx_busy_retry_count_mon;
uint32_t usb_tx_lock_timeout_count_mon;
uint32_t usb_tx_drop_count_mon;
uint32_t usb_tx_drop_bytes_mon;
// [Phase 17] 断链/重枚举时丢弃的旧会话 USB 队列消息（调试器读取；未改变协议）
uint32_t usb_tx_session_drop_count_mon;
uint32_t usb_tx_session_drop_bytes_mon;
uint32_t usb_rx_session_drop_count_mon;
uint32_t usb_rx_session_drop_bytes_mon;
// [Phase 20] P2-05 生产端入队失败快照（按 usb_tx_reason_t 下标）。
// 只供调试器读取；--gc-sections 下若 cdc_task_monitor() 未被引用，这些
// 快照符号可能被丢弃，可直接读取静态计数器或临时启用 monitor。
uint32_t usb_tx_enqueue_drop_count_mon[USB_TX_REASON_COUNT];
uint32_t usb_tx_enqueue_drop_bytes_mon[USB_TX_REASON_COUNT];
// Process incoming and outgoing USB-CDC data
void cdc_task_monitor(void)
{
  uint32_t i;

  usb_tx_Queue_space = uxQueueSpacesAvailable(usb_tx_Queue);
  usb_rx_Queue_space = uxQueueSpacesAvailable(usb_rx_Queue);
  usb_tx_msg_MemPool_space = osMemoryPoolGetSpace(usb_tx_msg_MemPool);
  usb_rx_msg_MemPool_space = osMemoryPoolGetSpace(usb_rx_msg_MemPool);
  usbrxTask_space = osThreadGetStackSpace(usbrxTaskHandle);
  usbtxTask_space = osThreadGetStackSpace(usbtxTaskHandle);
  usb_tx_busy_retry_count_mon = usb_tx_busy_retry_count;
  usb_tx_lock_timeout_count_mon = usb_tx_lock_timeout_count;
  usb_tx_drop_count_mon = usb_tx_drop_count;
  usb_tx_drop_bytes_mon = usb_tx_drop_bytes;
  usb_tx_session_drop_count_mon = usb_tx_session_drop_count;
  usb_tx_session_drop_bytes_mon = usb_tx_session_drop_bytes;
  usb_rx_session_drop_count_mon = usb_rx_session_drop_count;
  usb_rx_session_drop_bytes_mon = usb_rx_session_drop_bytes;

  // 计数数组可能在任务/ISR 中被更新；用同一临界区取一致快照。
  taskENTER_CRITICAL();
  for (i = 0U; i < (uint32_t)USB_TX_REASON_COUNT; i++)
  {
    usb_tx_enqueue_drop_count_mon[i] = usb_tx_enqueue_drop_count[i];
    usb_tx_enqueue_drop_bytes_mon[i] = usb_tx_enqueue_drop_bytes[i];
  }
  taskEXIT_CRITICAL();
}

uint32_t cdc_get_usbrx_stack_free(void)
{
  if (usbrxTaskHandle == NULL)
    return 0U;

  return osThreadGetStackSpace(usbrxTaskHandle);
}

/**
 * [Phase 20] P2-05: 记录一次入队失败。
 *
 * 当前所有 cdc_transmit_ex() 调用点都在任务上下文（Phase 14 起 TXC/错误
 * 回调不再直接调用），但函数本身保留了 ISR 入队分支；为保证未来新增的
 * ISR 调用者不会破坏计数，这里按 IPSR 选择 FromISR 临界区。USB(5)/
 * FDCAN(6) 中断优先级都 >= configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY，
 * 因此该临界区是合法的。计数器是 32 位对齐的 volatile 数组；每个来源
 * 通常只有一个写者，临界区用于防御同一来源在任务/ISR 间被并发更新。
 */
static void usb_tx_note_enqueue_drop(usb_tx_reason_t reason, uint16_t len)
{
  uint32_t idx = (uint32_t)reason;

  if (idx >= (uint32_t)USB_TX_REASON_COUNT)
    idx = (uint32_t)USB_TX_REASON_OTHER;

  if (__get_IPSR() != 0U)
  {
    UBaseType_t saved = taskENTER_CRITICAL_FROM_ISR();
    usb_tx_enqueue_drop_count[idx]++;
    usb_tx_enqueue_drop_bytes[idx] += len;
    taskEXIT_CRITICAL_FROM_ISR(saved);
  }
  else
  {
    taskENTER_CRITICAL();
    usb_tx_enqueue_drop_count[idx]++;
    usb_tx_enqueue_drop_bytes[idx] += len;
    taskEXIT_CRITICAL();
  }
}

// Enqueue data for transmission over USB CDC to host
// 返回 1 表示成功入队；0 表示未配置、池/队列满或参数失败。
int cdc_transmit_ex(uint8_t *buf, uint16_t len, usb_tx_reason_t reason)
{
  uint8_t tx_gen;

  // [Phase 6] 防御性边界：usb_tx_msg_buf_t.data 只有 SLCAN_MTU 字节，
  // 且 len 字段是 uint8_t。当前调用方都 <= SLCAN_MTU，这里显式拒绝
  // 非法参数，避免未来新增调用点造成栈/池溢出。
  if ((buf == NULL) || (len == 0U) || (len > SLCAN_MTU))
  {
    usb_tx_note_enqueue_drop(reason, len);
    return 0;
  }

  // [Phase 17] 断链/重枚举期间拒绝新消息：CAN TXC 的 ACK/BEL、CAN RX
  // 编码等仍可能在任务上下文调用本函数；若继续入队，它们会在重连后
  // 被当作新会话数据补发。主机仅暂停读取时 dev_state 仍是 CONFIGURED，
  // 消息照常入队并保留（TCP 式背压不变）。
  if (usb_session_snapshot(&tx_gen) == 0U)
  {
    usb_tx_note_enqueue_drop(reason, len);
    return 0;
  }

  if (osMemoryPoolGetSpace(usb_tx_msg_MemPool) != 0)
  {
    usb_tx_msg_buf_t *usb_tx_msg_buf;
    BaseType_t queued;
    usb_tx_msg_buf = (usb_tx_msg_buf_t *)osMemoryPoolAlloc(usb_tx_msg_MemPool, 0U);

    if (usb_tx_msg_buf != NULL)
    {
      memcpy(usb_tx_msg_buf->data, buf, len);
      usb_tx_msg_buf->len = len;
      // gen 与 configured 在同一临界区快照；若此后才发生 DeInit，本消息
      // 携带的是旧代际，会被 usbtxTask 丢弃。
      usb_tx_msg_buf->gen = tx_gen;

      if (__get_IPSR() != 0U)
        queued = xQueueSendToBackFromISR(usb_tx_Queue, &usb_tx_msg_buf, NULL);
      else
        queued = xQueueSendToBack(usb_tx_Queue, &usb_tx_msg_buf, 0);

      // [Phase 2] 队列满时释放消息块，避免泄漏；返回失败让 0x82 统计
      // 可以保留增量并在下一个 50 ms 周期重试。
      if (queued != pdPASS)
      {
        osMemoryPoolFree(usb_tx_msg_MemPool, usb_tx_msg_buf);
        error_assert(ERR_FULLBUF_USBTX);
        usb_tx_note_enqueue_drop(reason, len);
        return 0;
      }

      return 1;
    }
    else
    {
      error_assert(ERR_FULLBUF_USBTX);
      usb_tx_note_enqueue_drop(reason, len);
      return 0;
    }
  }
  else
  {
    error_assert(ERR_FULLBUF_USBTX);
    usb_tx_note_enqueue_drop(reason, len);
    return 0;
  }
}

// [Phase 20] 旧 API：不区分来源，等价于 USB_TX_REASON_OTHER。
int cdc_transmit(uint8_t *buf, uint16_t len)
{
  return cdc_transmit_ex(buf, len, USB_TX_REASON_OTHER);
}

/* USER CODE END PRIVATE_FUNCTIONS_IMPLEMENTATION */

/**
  * @}
  */

/**
  * @}
  */
