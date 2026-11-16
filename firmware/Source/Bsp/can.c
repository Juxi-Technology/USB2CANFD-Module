//
// can: initializes and provides methods to interact with the CAN peripheral
//

#include "stm32g4xx_hal.h"
#include "slcan.h"
#include "usbd_cdc_if.h"
#include "can.h"
#include "can_tx_account.h"
#include "board.h"

#include "error.h"
#include "system.h"
#include "watchdog.h"

#include <string.h>

// Private variables
#define can_handle hfdcan1
extern FDCAN_HandleTypeDef can_handle;

// static FDCAN_FilterTypeDef filter;
enum can_bus_state bus_state;
/* [Phase 28] CAN 会话代际：'C' 递增。can_tx_process_once 在出队前快照
 * 代际，并在 HAL 锁内比较：若出队后发生了 C（以及随后的 O），该帧属于
 * 上一会话，丢弃。can_disable() 会清空软件 TX 队列，所以唯一的陈旧帧
 * 就是 cantxTask 已取出、尚未提交的那一帧；出队前快照足以覆盖该窗口，
 * 不需要每帧存储（MessageMarker 只有 8 位，USB 突发可在 cantxTask 被
 * 抢占期间完成 >256 次 C/O，8 位会回绕）。快照与出队之间若恰好发生
 * C/O，新会话的第一帧可能被保守丢弃（计入 dropped），方向是安全的。 */
static volatile uint32_t can_tx_session_gen = 0U;
uint32_t can_mode = FDCAN_MODE_NORMAL;
FunctionalState can_autoretransmit = DISABLE;
uint16_t can_std_filter_id = 0;
uint16_t can_std_filter_mask = 0;
uint32_t can_ext_filter_id = 0;
uint32_t can_ext_filter_mask = 0;

// [Phase 24] 已提交但尚未记账的帧数（诊断；真值在 can_tx_ledger.pending）。
volatile uint32_t can_tx_frame_count = 0;

// [Phase 24] per-slot pending 台账（见 can_tx_account.h）。提交成功后按
// HAL_FDCAN_GetLatestTxFifoQRequestBuffer() 返回的槽位 mark；完成/取消/
// 错误/50 ms 轮询只对台账内仍 pending 的位记账，然后清位。裸 TXBTO/TXBCF
// 粘滞位不直接计数。
static can_tx_ledger_t can_tx_ledger;

// 记账多于在途帧的次数（不变量错误，正常应恒为 0）。全局符号供 HIL
// 用调试器直接读取；can_task_monitor() 的快照可能被 --gc-sections 丢弃。
volatile uint32_t can_tx_account_underflow_count = 0U;
// osMutexAcquire 失败次数（正常应恒为 0；仅调试诊断）。
static uint32_t can_hal_lock_fail_count = 0U;

// [Phase 24] DAR=1 自动取消时 TCF 中断可能不触发；canrxTask 每 50 ms
// 直接轮询 TXBCF（配合台账）作为兜底。
#define CAN_TX_CANCEL_POLL_MS 50U
static uint32_t can_tx_cancel_poll_ms = 0U;

// [Phase 24] can_disable() 用 TXBCR 取消硬件 TX 队列后，有限自旋等待
// TXBRP 清空；超时后剩余请求由 Stop/DeInit 丢弃并按取消记账。
#define CAN_TX_ABORT_SPIN 200000U
#define CAN_TX_ALL_SLOTS \
    (FDCAN_TX_BUFFER0 | FDCAN_TX_BUFFER1 | FDCAN_TX_BUFFER2)

// [FIX-P1-RXDROP] RX 丢帧计数：池耗尽 / 软件队列满 / 硬件 FIFO 溢出
volatile uint32_t can_rx_pool_drop_count = 0;
volatile uint32_t can_rx_enqueue_drop_count = 0;
volatile uint32_t can_rx_fifo_lost_count = 0;

// [Phase 2] 累计统计：每次 can_enable() 清零，供 0x83 统计响应使用
static volatile uint32_t can_tx_frames_total = 0;
static volatile uint32_t can_rx_frames_total = 0;
volatile uint32_t can_bus_off_count = 0;

// [Phase 2] 批量模式标志与 TX 完成/丢帧增量计数。
// done/drop 由 ISR 或 usbrxTask 写入，reported 只由 canrxTask 写入；
// Cortex-M4 上对齐 32 位读写是原子的，用“累计值 - 已上报值”取增量，
// 读写之间新增的计数会留到下一次上报，不会丢。
static volatile uint8_t can_bulk_mode = 0;
// [Phase 23] usbrxTask 写、canrxTask 读（记录编码），补上 volatile。
static volatile uint8_t can_bulk_proto = SLCAN_BIN_PROTO_V1;
// 自动波特率扫描期间丢弃 RX 上报，避免把候选速率的垃圾帧发给主机
static volatile uint8_t can_rx_suppress = 0;
static volatile uint32_t can_bulk_tx_done_total = 0;
static volatile uint32_t can_bulk_tx_drop_total = 0;
static uint32_t can_bulk_tx_done_reported = 0;
static uint32_t can_bulk_tx_drop_reported = 0;
static uint32_t can_bulk_tx_done_last_ms = 0;

// 0x82 汇总周期：空闲分支与“持续 RX 时每帧检查”共用
#define CAN_BULK_TX_DONE_PERIOD_MS 50U

// [Phase 19] 0x82 计数代际。total/drop 由 ISR/任务递增，reported 只由
// canrxTask 推进；旧实现直接 `done - reported` 再写 reported，若
// can_enable()/can_disable()/can_set_bulk_mode() 在快照与提交之间重置
// 计数，下一次 0x82 的 completed/dropped 会下溢成巨大值（P2-03）。
// 现在所有重置点在同一临界区内清零并递增 epoch；can_bulk_send_tx_done()
// 只在 epoch 未变时提交 reported，跨代际的在途上报直接放弃。
static uint32_t can_bulk_tx_counters_epoch = 0U;

// 重置 0x82 增量计数。调用点都在任务上下文（usbrxTask 的 O/C/autobaud
// 与批量模式切换），不会被 ISR 重入；临界区只屏蔽 ISR 的递增。
static void can_bulk_tx_counters_reset(void)
{
    taskENTER_CRITICAL();
    can_bulk_tx_done_total = 0U;
    can_bulk_tx_drop_total = 0U;
    can_bulk_tx_done_reported = 0U;
    can_bulk_tx_drop_reported = 0U;
    can_bulk_tx_done_last_ms = HAL_GetTick();
    can_bulk_tx_counters_epoch++;
    taskEXIT_CRITICAL();
}

// [Phase 6] 消息池块数：上游在 can_disable() 后用 16 块重建，Phase 3 改为
// 只创建一次时保留了 can_init() 的 32 块，稳态 heap 占用反而比上游多约
// 3.3 KB。这里直接按 16 块创建，既避免运行期删除/重建，也保持上游稳态
// 占用；队列仍为 32 项，池耗尽会计入 0x83/0x88 的丢帧统计。
#define CAN_TX_POOL_BLOCKS 16U
#define CAN_RX_POOL_BLOCKS 16U

// [Phase 2] FDCAN 16 位硬件时间戳计数器的回绕次数（TSW 中断维护）
static volatile uint32_t can_rx_ts_epoch = 0;

// [Phase 2] 批量 RX 编码缓冲放静态存储，避免占用 512 B 的 canrxTask 栈。
// [Phase 3] v2 记录末尾多 2 字节 CRC。
#define CAN_RX_BIN_BUF_SIZE \
    (3U + 10U + SLCAN_BIN_MAX_DATA + SLCAN_BIN_CRC_LEN)
static slcan_bin_frame_t can_rx_bin_frame;
static uint8_t can_rx_bin_buf[CAN_RX_BIN_BUF_SIZE];
static uint8_t can_tx_done_buf[10U + SLCAN_BIN_CRC_LEN];

// [Phase 6] ASCII SLCAN 编码缓冲也放静态存储：canrxTask 栈只有 512 B，
// 该缓冲 139 B 占原栈帧的大头（-fstack-usage 显示 can_rx_process 160 B）。
// 只有 canrxTask 调用 can_rx_process()/slcan_parse_frame()。
static uint8_t can_rx_ascii_buf[SLCAN_MTU];

// [Phase 4] 错误事件队列与分类计数。
// ISR 只做计数 + 非阻塞入队；错误事件由 canrxTask 在批量模式下编码上报。
#define CAN_ERR_QUEUE_LEN 16U
static QueueHandle_t can_err_Queue;
static volatile uint32_t can_err_drop_count = 0;
// canrxTask 上报失败（USB TX 队列满/编码失败）单独计数，避免与 ISR 的
// can_err_drop_count++ 形成非原子的读-改-写竞争。
static volatile uint32_t can_err_report_drop_count = 0;
static volatile uint32_t can_err_warning_count = 0;
static volatile uint32_t can_err_passive_count = 0;
static volatile uint32_t can_err_proto_arb_count = 0;
static volatile uint32_t can_err_proto_data_count = 0;
static volatile uint32_t can_err_ack_count = 0;
static volatile uint32_t can_err_crc_count = 0;
static volatile uint32_t can_err_stuff_count = 0;
static volatile uint32_t can_err_form_count = 0;
static volatile uint32_t can_err_bit_count = 0;
static volatile uint32_t can_err_other_count = 0;

// 错误事件编码缓冲：只由 canrxTask 使用，约 12 B
static uint8_t can_err_bin_buf[10U + SLCAN_BIN_CRC_LEN];

// [Phase 14] ASCII TX 完成 ACK / 错误 BEL 改为“计数器 + 任务侧分块发送”。
// 上游每完成一帧就在 TXC ISR 里 cdc_transmit("\r")，会从 ISR 触碰 USB
// 消息池/队列。Phase 8 改成 32 B ping-pong 缓冲，但缓冲满时仍在 ISR 内
// 调用 cdc_transmit，且任务侧发送失败会静默丢弃 ACK。现在 ISR 只递增
// 计数，canrxTask 在任务上下文按 ≤64 B 块发送；失败把剩余数量加回计数，
// 由下一次 TXC 唤醒或 50 ms 兜底重试，直到全部入队。
//
// 计数单位是“通知条数”，不是字节数。uint32 溢出只可能在 USB 永久停摆
// 且持续发帧数天/数十天后发生（1 Mbps 经典 8 B 约 7.3k 帧/s，约 6.8 天
// 回绕；125 kbps 约 55 天）；回绕只会让主机 ACK 计数变少，不会阻塞 ISR
// 或破坏内存。
static volatile uint32_t can_tx_ack_pending = 0U;
static volatile uint32_t can_tx_bel_pending = 0U;
// 清空代际：can_tx_ack_clear() 递增。在途 flush 发现代际变化后立即放弃
// 局部余量，避免把关通道/切模式前的 ACK 带进下一次会话。uint8 回绕需要
// 在一次 flush 期间发生 256 次 clear，实际不可能。
static volatile uint8_t can_tx_ack_epoch = 0U;
// 任务侧 flush 互斥：canrxTask 与 usbrxTask 的 can_set_bulk_mode() 都可能
// 调用。另一个任务正在发送时本次直接返回，余量留待下次，不阻塞。
static volatile uint8_t can_tx_ack_flushing = 0U;
#define CAN_TX_ACK_CHUNK_SIZE 64U
static uint8_t can_tx_ack_buf[CAN_TX_ACK_CHUNK_SIZE];

// [Phase 8] canrxTask 唤醒信号量。RX ISR 入队成功、TXC 回调、错误事件
// 入队成功后各释放一次；二值信号量自动合并重复释放。canrxTask 仍保留
// 50 ms 超时，用于批量 0x82 统计刷新和丢事件兜底。
static osSemaphoreId_t can_rx_event_Semaphore;

// 任务上下文：把待发 CR/BEL 按 ≤64 B 块交给 USB TX 队列。
// 某次 cdc_transmit() 失败时，把本块及剩余数量加回计数后返回；全部入队
// 成功才算完成。ISR 上下文直接返回：关通道/切模式的 ISR 路径只清空计数
// （见 can_tx_ack_clear）。批量模式不产生 ASCII 通知，直接返回。
static void can_tx_ack_flush(void)
{
    uint32_t pending;
    uint32_t bels;
    uint32_t chunk;
    uint8_t epoch;

    if (__get_IPSR() != 0U)
        return;

    if (can_bulk_mode != 0U)
        return;

    taskENTER_CRITICAL();
    if (can_tx_ack_flushing != 0U)
    {
        taskEXIT_CRITICAL();
        return;
    }
    can_tx_ack_flushing = 1U;
    pending = can_tx_ack_pending;
    can_tx_ack_pending = 0U;
    bels = can_tx_bel_pending;
    can_tx_bel_pending = 0U;
    epoch = can_tx_ack_epoch;
    taskEXIT_CRITICAL();

    while (pending != 0U)
    {
        // 关通道/切批量模式可能发生在发送途中；在每块之前复查，最多让
        // 已经在 cdc_transmit() 里的那一块完成，之后不再追加 ASCII 字节。
        taskENTER_CRITICAL();
        if ((can_tx_ack_epoch != epoch) || (can_bulk_mode != 0U))
        {
            taskEXIT_CRITICAL();
            pending = 0U;
            bels = 0U;
            break;
        }
        chunk = (pending > CAN_TX_ACK_CHUNK_SIZE)
                    ? CAN_TX_ACK_CHUNK_SIZE
                    : pending;
        taskEXIT_CRITICAL();

        (void)memset(can_tx_ack_buf, '\r', chunk);
        if (cdc_transmit_ex(can_tx_ack_buf, (uint16_t)chunk,
                            USB_TX_REASON_ACK_BEL) == 0)
        {
            // USB TX 池/队列满：本块未入队，连同剩余 CR 和全部 BEL 一起
            // 加回；下一次唤醒重试。代际已变化说明本次余量已被 clear 丢弃。
            taskENTER_CRITICAL();
            if ((can_tx_ack_epoch == epoch) && (can_bulk_mode == 0U))
            {
                can_tx_ack_pending += pending;
                can_tx_bel_pending += bels;
            }
            taskEXIT_CRITICAL();
            pending = 0U;
            bels = 0U;
            break;
        }

        pending -= chunk;
    }

    while (bels != 0U)
    {
        taskENTER_CRITICAL();
        if ((can_tx_ack_epoch != epoch) || (can_bulk_mode != 0U))
        {
            taskEXIT_CRITICAL();
            bels = 0U;
            break;
        }
        chunk = (bels > CAN_TX_ACK_CHUNK_SIZE)
                    ? CAN_TX_ACK_CHUNK_SIZE
                    : bels;
        taskEXIT_CRITICAL();

        (void)memset(can_tx_ack_buf, '\a', chunk);
        if (cdc_transmit_ex(can_tx_ack_buf, (uint16_t)chunk,
                            USB_TX_REASON_ACK_BEL) == 0)
        {
            taskENTER_CRITICAL();
            if ((can_tx_ack_epoch == epoch) && (can_bulk_mode == 0U))
                can_tx_bel_pending += bels;
            taskEXIT_CRITICAL();
            bels = 0U;
            break;
        }

        bels -= chunk;
    }

    taskENTER_CRITICAL();
    can_tx_ack_flushing = 0U;
    taskEXIT_CRITICAL();
}

// 丢弃所有待上报 ACK/BEL（关通道/断链/切换批量模式）。写操作在临界区内
// 完成，避免与 TXC/错误 ISR 的递增形成半更新状态；代际递增会让在途
// flush 放弃尚未发送的局部余量。
static void can_tx_ack_clear(void)
{
    if (__get_IPSR() != 0U)
    {
        UBaseType_t isrm = taskENTER_CRITICAL_FROM_ISR();
        can_tx_ack_pending = 0U;
        can_tx_bel_pending = 0U;
        can_tx_ack_epoch++;
        taskEXIT_CRITICAL_FROM_ISR(isrm);
    }
    else
    {
        taskENTER_CRITICAL();
        can_tx_ack_pending = 0U;
        can_tx_bel_pending = 0U;
        can_tx_ack_epoch++;
        taskEXIT_CRITICAL();
    }
}

// [Phase 16] P1-04: 断链/重枚举时丢弃尚未发送的 ASCII ACK/BEL。
// usbrxTask 处理 DeInit pending 时先调用本函数再 can_set_bulk_mode(0)，
// 使后者内部的 can_tx_ack_flush() 变成空操作，不会把上一会话的
// CR/BEL 送进已断开的 USB TX 队列、在重连后补发。
void can_discard_ascii_notifications(void)
{
    can_tx_ack_clear();
}

static void can_err_reset_counts(void)
{
    can_err_drop_count = 0;
    can_err_report_drop_count = 0;
    can_err_warning_count = 0;
    can_err_passive_count = 0;
    can_err_proto_arb_count = 0;
    can_err_proto_data_count = 0;
    can_err_ack_count = 0;
    can_err_crc_count = 0;
    can_err_stuff_count = 0;
    can_err_form_count = 0;
    can_err_bit_count = 0;
    can_err_other_count = 0;
}

// 任务上下文或总线已关闭时清空队列。调用者负责保证没有 ISR 生产者。
// [Phase 16] P1-04 起 CDC_DeInit_FS() 不再在 USB 中断上下文调用
// can_set_bulk_mode()，而是置 pending 由 usbrxTask 在任务上下文退出批量；
// 这里保留 IPSR 检查作为防御，避免未来新增 ISR 调用者误用 xQueueReceive()。
static void can_err_drain_queue(void)
{
    slcan_bin_error_event_t event;

    if (can_err_Queue == NULL)
        return;

    if (__get_IPSR() != 0U)
        return;

    while (xQueueReceive(can_err_Queue, &event, 0) == pdPASS)
    {
    }
}

static uint8_t can_bus_state_from_status(const FDCAN_ProtocolStatusTypeDef *status)
{
    if (status->BusOff != 0U)
        return SLCAN_BIN_BUS_STATE_OFF;
    if (status->ErrorPassive != 0U)
        return SLCAN_BIN_BUS_STATE_PASSIVE;
    if (status->Warning != 0U)
        return SLCAN_BIN_BUS_STATE_WARNING;
    return SLCAN_BIN_BUS_STATE_ACTIVE;
}

static uint8_t can_err_event_from_lec(uint32_t lec)
{
    switch (lec)
    {
    case FDCAN_PROTOCOL_ERROR_STUFF:
        return SLCAN_BIN_ERR_EVT_STUFF;
    case FDCAN_PROTOCOL_ERROR_FORM:
        return SLCAN_BIN_ERR_EVT_FORM;
    case FDCAN_PROTOCOL_ERROR_ACK:
        return SLCAN_BIN_ERR_EVT_ACK;
    case FDCAN_PROTOCOL_ERROR_BIT1:
        return SLCAN_BIN_ERR_EVT_BIT1;
    case FDCAN_PROTOCOL_ERROR_BIT0:
        return SLCAN_BIN_ERR_EVT_BIT0;
    case FDCAN_PROTOCOL_ERROR_CRC:
        return SLCAN_BIN_ERR_EVT_CRC;
    default:
        return 0U;
    }
}

// 优先用数据段 LEC/DLEC 细分；无法细分时退回 ARB/DATA。
static uint8_t can_err_classify(uint32_t error_code,
                                const FDCAN_ProtocolStatusTypeDef *status)
{
    uint8_t event = 0U;

    if ((error_code & HAL_FDCAN_ERROR_PROTOCOL_DATA) != 0U)
        event = can_err_event_from_lec(status->DataLastErrorCode);

    if ((event == 0U) &&
        ((error_code & HAL_FDCAN_ERROR_PROTOCOL_ARBT) != 0U))
        event = can_err_event_from_lec(status->LastErrorCode);

    if (event == 0U)
    {
        if ((error_code & HAL_FDCAN_ERROR_PROTOCOL_DATA) != 0U)
            event = SLCAN_BIN_ERR_EVT_PROTO_DATA;
        else if ((error_code & HAL_FDCAN_ERROR_PROTOCOL_ARBT) != 0U)
            event = SLCAN_BIN_ERR_EVT_PROTO_ARB;
        else
            event = SLCAN_BIN_ERR_EVT_OTHER;
    }

    return event;
}

static void can_err_count_event(uint8_t event)
{
    switch (event)
    {
    case SLCAN_BIN_ERR_EVT_ERROR_WARNING:
        can_err_warning_count++;
        break;
    case SLCAN_BIN_ERR_EVT_ERROR_PASSIVE:
        can_err_passive_count++;
        break;
    case SLCAN_BIN_ERR_EVT_BUS_OFF:
        can_bus_off_count++;
        break;
    case SLCAN_BIN_ERR_EVT_PROTO_ARB:
        can_err_proto_arb_count++;
        break;
    case SLCAN_BIN_ERR_EVT_PROTO_DATA:
        can_err_proto_data_count++;
        break;
    case SLCAN_BIN_ERR_EVT_ACK:
        can_err_ack_count++;
        break;
    case SLCAN_BIN_ERR_EVT_CRC:
        can_err_crc_count++;
        break;
    case SLCAN_BIN_ERR_EVT_STUFF:
        can_err_stuff_count++;
        break;
    case SLCAN_BIN_ERR_EVT_FORM:
        can_err_form_count++;
        break;
    case SLCAN_BIN_ERR_EVT_BIT1:
    case SLCAN_BIN_ERR_EVT_BIT0:
        can_err_bit_count++;
        break;
    default:
        can_err_other_count++;
        break;
    }
}

// ISR 上下文：只计数（调用者已做）+ 非阻塞入队。ASCII 模式不排队。
static void can_err_push_isr(uint8_t event, uint8_t bus_state,
                             uint8_t tec, uint8_t rec)
{
    slcan_bin_error_event_t message;

    if (can_bulk_mode == 0U)
        return;

    if (can_err_Queue == NULL)
    {
        can_err_drop_count++;
        return;
    }

    message.event = event;
    message.bus_state = bus_state;
    message.tec = tec;
    message.rec = rec;
    message.timestamp = HAL_GetTick();

    if (xQueueSendToBackFromISR(can_err_Queue, &message, NULL) != pdPASS)
    {
        can_err_drop_count++;
        return;
    }

    // [Phase 8] 唤醒 canrxTask 立即编码上报，不再等 50 ms 轮询超时。
    if (can_rx_event_Semaphore != NULL)
        osSemaphoreRelease(can_rx_event_Semaphore);
}

// Structure for CAN/FD bitrate configuration
typedef struct can_bitrate_cfg_
{
    uint16_t prescaler;
    uint8_t sjw;
    uint8_t time_seg1;
    uint8_t time_seg2;
} can_bitrate_cfg_t;

can_bitrate_cfg_t bitrate_nominal, bitrate_data = {0};

QueueHandle_t can_tx_Queue;
QueueHandle_t can_rx_Queue;

// [FIX-P1-TXEVENT] TX 事件二值信号量：can_tx() 入队成功、TX 完成、TX FIFO 空
// 三个事件源都会释放它，cantxTask 被唤醒后只做一轮“取队列 -> 填 FIFO”。
osSemaphoreId_t can_tx_event_Semaphore;
// [Phase 22] FDCAN HAL 调用互斥（见 can_init() 与 can_disable()）。
osMutexId_t can_hal_mutex;
// [Phase 23] 静态控制块：osMutexNew(&attr) 走 xSemaphoreCreateMutexStatic，
// 不再从 FreeRTOS heap 分配 88 B（heap 余量因此回到 1.5 KB 判据之上）。
static StaticSemaphore_t can_hal_mutex_cb;
static const osMutexAttr_t can_hal_mutex_attr = {
    .name = "canHal",
    .attr_bits = 0U,
    .cb_mem = &can_hal_mutex_cb,
    .cb_size = sizeof(can_hal_mutex_cb),
};

osMemoryPoolId_t can_rx_msg_MemPool;
osMemoryPoolId_t can_tx_msg_MemPool;

osThreadId_t cantxTaskHandle;
const osThreadAttr_t cantxTask_attributes = {
    .name = "cantxTask",
    .priority = (osPriority_t)osPriorityAboveNormal1,
    .stack_size = 128 * 4};
void cantxTask(void *argument);

osThreadId_t canrxTaskHandle;
const osThreadAttr_t canrxTask_attributes = {
    .name = "canrxTask",
    .priority = (osPriority_t)osPriorityAboveNormal1,
    .stack_size = 128 * 4};
void canrxTask(void *argument);

// [Phase 7] can_init()/can_enable() 失败原因位掩码。只用于调试器与
// 0x07 event=14 的触发判断；对主机可见的语义是 error_assert(ERR_PERIPHINIT)
// 与 ASCII 'V' 附带的错误寄存器。
#define CAN_INIT_ERR_TX_QUEUE (1UL << 0)
#define CAN_INIT_ERR_RX_QUEUE (1UL << 1)
#define CAN_INIT_ERR_ERR_QUEUE (1UL << 2)
#define CAN_INIT_ERR_TX_SEM (1UL << 3)
#define CAN_INIT_ERR_TX_POOL (1UL << 4)
#define CAN_INIT_ERR_RX_POOL (1UL << 5)
#define CAN_INIT_ERR_TX_TASK (1UL << 6)
#define CAN_INIT_ERR_RX_TASK (1UL << 7)
#define CAN_INIT_ERR_HAL_ENABLE (1UL << 8)
#define CAN_INIT_ERR_RX_EVENT (1UL << 9)
#define CAN_INIT_ERR_HAL_MUTEX (1UL << 10)
static volatile uint32_t can_init_errors = 0;
// [Phase 21] can_init() 成功的门禁。初始化失败（队列/池/任务任一创建
// 失败）后 can_enable()/can_tx() 必须拒绝：否则 'O' 仍会打开 HAL 并把
// bus_state 置 ON_BUS，随后 TX 路径会解引用 NULL 队列/池。
static volatile uint8_t can_initialized = 0U;

// [Phase 22] 串行化 FDCAN HAL 调用。仅任务上下文调用；互斥带优先级继承，
// usbrxTask 等待 cantxTask 的一小段 HAL 调用不会造成优先级反转。
static void can_hal_lock(void)
{
    // ISR 里调用是编程错误；configASSERT 记录现场后软复位（连续失败则
    // 诊断停车），见 fault.c。
    configASSERT(__get_IPSR() == 0U);
    if (can_hal_mutex != NULL)
    {
        if (osMutexAcquire(can_hal_mutex, osWaitForever) != osOK)
            can_hal_lock_fail_count++;
    }
}

static void can_hal_unlock(void)
{
    if (can_hal_mutex != NULL)
        (void)osMutexRelease(can_hal_mutex);
}

// [Phase 24] TX 完成/取消记账（per-slot pending 台账）。TXBTO/TXBCF 是粘滞
// 状态位：HAL 回调可能带着已经计过数的旧位。台账只记录“已提交且结果未
// 记账”的槽位；回调/轮询用 `掩码 & 台账 pending` 取数，计数后清位，裸
// 粘滞位不直接计数。所有台账/计数更新都在 BASEPRI 临界区内完成。
static uint32_t can_mask_popcount(uint32_t mask)
{
    uint32_t count = 0U;

    while (mask != 0U)
    {
        mask &= (mask - 1U);
        count++;
    }
    return count;
}

static uint32_t can_tx_fifo_put_index(void)
{
    return (can_handle.Instance->TXFQS & FDCAN_TXFQS_TFQPI) >>
           FDCAN_TXFQS_TFQPI_Pos;
}

// 调用者必须处于临界区。
static void can_tx_account_counts_locked(uint32_t done_count,
                                         uint32_t cancel_count)
{
    uint32_t accounted = done_count + cancel_count;

    if (accounted == 0U)
        return;

    if (accounted > can_tx_frame_count)
    {
        // 记账多于一帧：说明状态位与提交记录不同步（不应发生）。仍然把
        // 事件上报给主机，同时记录不变量错误供 HIL 检查。
        can_tx_account_underflow_count += accounted - can_tx_frame_count;
        can_tx_frame_count = 0U;
    }
    else
    {
        can_tx_frame_count -= accounted;
    }

    if (can_bulk_mode != 0U)
    {
        can_bulk_tx_done_total += done_count;
        can_bulk_tx_drop_total += cancel_count;
    }
    else
    {
        can_tx_ack_pending += done_count;
        can_tx_bel_pending += cancel_count;
    }
}

// 调用者必须处于临界区。只对台账内仍 pending 的位取数并清位。
static void can_tx_account_masks_locked(uint32_t done_mask,
                                        uint32_t cancel_mask)
{
    uint32_t done = can_tx_ledger_take_done(&can_tx_ledger, done_mask);
    uint32_t cancel = can_tx_ledger_take_cancel(&can_tx_ledger, cancel_mask);

    can_tx_account_counts_locked(can_mask_popcount(done),
                                 can_mask_popcount(cancel));
}

// 复用 put 槽位前结清它上一帧的结果。调用者持有 HAL 互斥并处于临界区；
// FreeLevel > 0 时该槽位空闲、没有 pending 请求，粘滞位在 TXBAR 前稳定。
static void can_tx_account_slot_locked(uint32_t slot_index)
{
    uint32_t bit = (1UL << slot_index);

    can_tx_account_masks_locked(can_handle.Instance->TXBTO & bit,
                                can_handle.Instance->TXBCF & bit);
}

// ISR 版本：完成/取消回调只对台账内仍 pending 的位记账。
static void can_tx_account_isr(uint32_t done_mask, uint32_t cancel_mask)
{
    UBaseType_t isrm;

    if ((bus_state != ON_BUS) || (can_handle.Instance == NULL))
        return;

    isrm = taskENTER_CRITICAL_FROM_ISR();
    can_tx_account_masks_locked(done_mask, cancel_mask);
    taskEXIT_CRITICAL_FROM_ISR(isrm);
}

// 任务上下文兜底：DAR=1 自动取消时 TCF 可能静默，50 ms 轮询 TXBCF；
// 同时读 TXBTO，结清可能漏掉的中断。台账保证旧粘滞位不重复计数。
static void can_tx_cancel_poll(void)
{
    if (bus_state != ON_BUS)
        return;

    can_hal_lock();
    if (bus_state == ON_BUS)
    {
        taskENTER_CRITICAL();
        can_tx_account_masks_locked(can_handle.Instance->TXBTO,
                                    can_handle.Instance->TXBCF);
        taskEXIT_CRITICAL();
    }
    can_hal_unlock();
}

static void can_tx_cancel_poll_tick(void)
{
    uint32_t now = HAL_GetTick();

    if ((uint32_t)(now - can_tx_cancel_poll_ms) >= CAN_TX_CANCEL_POLL_MS)
    {
        can_tx_cancel_poll_ms = now;
        can_tx_cancel_poll();
    }
}

// can_disable：先用 TXBCR 取消硬件 TX 队列，有限等待 TXBRP 清空，再把
// 完成/取消/仍挂起的槽位全部记账。调用者持有 HAL 互斥且已关闭 NVIC。
static void can_tx_abort_and_account(void)
{
    uint32_t spin;
    uint32_t stuck_count;

    (void)HAL_FDCAN_AbortTxRequest(&can_handle, CAN_TX_ALL_SLOTS);

    for (spin = 0U; spin < CAN_TX_ABORT_SPIN; spin++)
    {
        if ((can_handle.Instance->TXBRP & CAN_TX_ALL_SLOTS) == 0U)
            break;
    }

    taskENTER_CRITICAL();
    can_tx_account_masks_locked(can_handle.Instance->TXBTO,
                                can_handle.Instance->TXBCF);
    stuck_count = can_mask_popcount(
        can_tx_ledger_take_all_cancel(&can_tx_ledger));
    can_tx_account_counts_locked(0U, stuck_count);
    taskEXIT_CRITICAL();
}

// Initialize CAN peripheral settings, but don't actually start the peripheral
int32_t can_init(void)
{
    uint32_t errors = 0U;

    can_initialized = 0U;

    can_handle.Instance = FDCAN1;
    // default to 125 kbit/s
    can_set_bitrate(CAN_BITRATE_125K);
    can_set_data_bitrate(CAN_DATA_BITRATE_2M);
    can_set_silent(0);
    can_set_std_filter(0, 0);
    can_set_ext_filter(0, 0);
    bus_state = OFF_BUS;

    can_tx_Queue = xQueueCreate(32, sizeof(uint32_t));
    can_rx_Queue = xQueueCreate(32, sizeof(uint32_t));

    // [Phase 4] 错误事件队列：16 * 8 B = 128 B + 队列控制块。
    // ISR 用 xQueueSendToBackFromISR()，队列满只增加 can_err_drop_count。
    can_err_Queue = xQueueCreate(CAN_ERR_QUEUE_LEN,
                                 sizeof(slcan_bin_error_event_t));

    // [FIX-P1-TXEVENT] 必须在创建 cantxTask 之前创建，否则任务首次
    // osSemaphoreAcquire(NULL) 会立即返回错误并空转。
    can_tx_event_Semaphore = osSemaphoreNew(1U, 0U, NULL);
    // [Phase 8] canrxTask 事件唤醒；canrxTask 创建前必须存在。
    can_rx_event_Semaphore = osSemaphoreNew(1U, 0U, NULL);
    // [Phase 22] HAL 调用互斥：cantxTask 的 AddMessageToTxFifoQ 与
    // can_disable()/can_enable() 的 Stop/DeInit/Init 不能并发。usbrxTask
    // 优先级高于 cantxTask，可能在 HAL 调用中途抢占；suspend 无法撤销
    // 已进入 HAL 的调用，必须用互斥串行化（带优先级继承）。
    // [Phase 23] 使用静态控制块（attr.cb_mem），不占 heap。
    can_hal_mutex = osMutexNew(&can_hal_mutex_attr);

    can_tx_msg_MemPool = osMemoryPoolNew(CAN_TX_POOL_BLOCKS,
                                         sizeof(can_tx_msg_t), NULL);
    can_rx_msg_MemPool = osMemoryPoolNew(CAN_RX_POOL_BLOCKS,
                                         sizeof(can_rx_msg_t), NULL);

    if (can_tx_Queue == NULL)
        errors |= CAN_INIT_ERR_TX_QUEUE;
    if (can_rx_Queue == NULL)
        errors |= CAN_INIT_ERR_RX_QUEUE;
    if (can_err_Queue == NULL)
        errors |= CAN_INIT_ERR_ERR_QUEUE;
    if (can_tx_event_Semaphore == NULL)
        errors |= CAN_INIT_ERR_TX_SEM;
    if (can_rx_event_Semaphore == NULL)
        errors |= CAN_INIT_ERR_RX_EVENT;
    if (can_hal_mutex == NULL)
        errors |= CAN_INIT_ERR_HAL_MUTEX;
    if (can_tx_msg_MemPool == NULL)
        errors |= CAN_INIT_ERR_TX_POOL;
    if (can_rx_msg_MemPool == NULL)
        errors |= CAN_INIT_ERR_RX_POOL;

    // 任一对象创建失败都不能启动任务：任务会解引用 NULL 队列/池/信号量。
    if (errors != 0U)
    {
        can_init_errors = errors;
        error_assert(ERR_PERIPHINIT);
        return -1;
    }

    cantxTaskHandle = osThreadNew(cantxTask, NULL, &cantxTask_attributes);
    canrxTaskHandle = osThreadNew(canrxTask, NULL, &canrxTask_attributes);
    if (cantxTaskHandle == NULL)
        errors |= CAN_INIT_ERR_TX_TASK;
    if (canrxTaskHandle == NULL)
        errors |= CAN_INIT_ERR_RX_TASK;

    can_init_errors = errors;
    if (errors != 0U)
    {
        // [Phase 21] 任务创建失败单独置位，便于主机区分“OS 资源耗尽”
        // 与其它外设初始化失败；main 会据此释放对应心跳并降级运行。
        if ((errors & (CAN_INIT_ERR_TX_TASK | CAN_INIT_ERR_RX_TASK)) != 0U)
            error_assert(ERR_TASKCREATE);
        error_assert(ERR_PERIPHINIT);
        return -1;
    }

    // [Phase 20] IWDG 正常已在 main() 中提前启动，这里只在尚未启动时
    // 兜底（例如 IWDG=0 或未来调用顺序变化）。
    // [Phase 21] 心跳改为按需覆盖：任务创建成功后由 StartDefaultTask
    // 调用 watchdog_require()；创建失败的任务由调用方 release，不再
    // 进入“缺一路心跳 -> 5 s 复位循环”。
    if (watchdog_is_enabled() == 0U)
        watchdog_init();

    can_initialized = 1U;
    return 0;
}

// Start the CAN peripheral. Returns 0 on success, -1 on failure.
// [Phase 7] 所有 HAL 返回值都检查；失败时不再 while(1)，而是记录错误、
// 反初始化并返回，避免设备静默死机。
int32_t can_enable(void)
{
    HAL_StatusTypeDef hal_status;
    uint8_t hal_initialized = 0U;

    /*
     * [Phase 21] can_init() 失败（队列/池/任务任一创建失败）后拒绝开通道：
     * 否则 HAL 会被打开、bus_state 置 ON_BUS，随后 TX 路径会解引用 NULL
     * 队列/池。错误位在 can_init() 与这里都会置位，主机可经 V/E 诊断。
     */
    if (can_initialized == 0U)
    {
        error_assert(ERR_PERIPHINIT);
        return -1;
    }

    /*
     * [Phase 21] 安全模式：连续 IWDG 复位后的降级运行。CAN 队列/任务仍由
     * can_init() 创建（避免其它路径解引用 NULL），但开通道恒拒绝，总线
     * 永远停在 OFF_BUS，can_tx() 的既有 OFF_BUS 检查保证不会发送。
     */
    if (system_is_safe_mode() != 0U)
    {
        error_assert(ERR_SAFE_MODE);
        return -1;
    }

    if (bus_state == OFF_BUS)
    {
        // [Phase 4] 在启动外设前清错误计数与队列，避免把上一次会话的事件
        // 带进本次统计；外设启动后再清零会丢掉最早发生的错误。
        can_err_reset_counts();
        can_err_drain_queue();

        // [Phase 22] 与 cantxTask 的 AddMessageToTxFifoQ 串行化；OFF_BUS
        // 保证任何已出队的旧帧都不会在重开通道后进入新会话。
        can_hal_lock();

        can_handle.Init.ClockDivider = FDCAN_CLOCK_DIV1; // 60Mhz
        can_handle.Init.FrameFormat = FDCAN_FRAME_FD_BRS;

        can_handle.Init.Mode = can_mode;
        can_handle.Init.AutoRetransmission = can_autoretransmit;
        can_handle.Init.TransmitPause = DISABLE;     // emz
        can_handle.Init.ProtocolException = DISABLE; // emz

        can_handle.Init.NominalPrescaler = bitrate_nominal.prescaler;
        can_handle.Init.NominalSyncJumpWidth = bitrate_nominal.sjw;
        can_handle.Init.NominalTimeSeg1 = bitrate_nominal.time_seg1;
        can_handle.Init.NominalTimeSeg2 = bitrate_nominal.time_seg2;

        // FD only
        can_handle.Init.DataPrescaler = bitrate_data.prescaler;
        can_handle.Init.DataSyncJumpWidth = bitrate_data.sjw;
        can_handle.Init.DataTimeSeg1 = bitrate_data.time_seg1;
        can_handle.Init.DataTimeSeg2 = bitrate_data.time_seg2;

        can_handle.Init.StdFiltersNbr = 1;
        can_handle.Init.ExtFiltersNbr = 1;
        can_handle.Init.TxFifoQueueMode = FDCAN_TX_FIFO_OPERATION;

        hal_status = HAL_FDCAN_Init(&can_handle);
        if (hal_status != HAL_OK)
            goto enable_fail;
        hal_initialized = 1U;

        // [Phase 23] ISR/临界区互斥的前提：FDCAN IRQ 优先级的数值必须
        // >= configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY。这样
        // taskENTER_CRITICAL() 的 BASEPRI 才能屏蔽 FDCAN ISR，且 ISR 内
        // 调用 FreeRTOS 信号量 API 合法。MspInit 在 HAL_FDCAN_Init 内
        // 设置 NVIC 优先级，因此断言放在这里。
        configASSERT(NVIC_GetPriority(FDCAN1_IT0_IRQn) >=
                     (uint32_t)configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY);

        // [Phase 2] 16 位硬件时间戳计数器：TCP=1，计数单位随标称位时间变化。
        // 回绕由 HAL_FDCAN_TimestampWraparoundCallback 计数扩展为 u32。
        // 这些配置必须在 HAL_FDCAN_Start() 之前、State == READY 时完成。
        if (HAL_FDCAN_ConfigTimestampCounter(&can_handle,
                                             FDCAN_TIMESTAMP_PRESC_1) != HAL_OK)
            goto enable_fail;
        if (HAL_FDCAN_EnableTimestampCounter(&can_handle,
                                             FDCAN_TIMESTAMP_INTERNAL) != HAL_OK)
            goto enable_fail;
        if (HAL_FDCAN_ResetTimestampCounter(&can_handle) != HAL_OK)
            goto enable_fail;
        // 清掉上一次会话可能残留的 TSW 标志，避免第一帧被误判为跨回绕
        __HAL_FDCAN_CLEAR_FLAG(&can_handle, FDCAN_FLAG_TIMESTAMP_WRAPAROUND);
        can_rx_ts_epoch = 0;

        // This is a must for high data bit rates, especially for isolated transceivers
        if (HAL_FDCAN_ConfigTxDelayCompensation(
                &can_handle,
                can_handle.Init.DataPrescaler * can_handle.Init.DataTimeSeg1,
                0) != HAL_OK)
            goto enable_fail;
        if (HAL_FDCAN_EnableTxDelayCompensation(&can_handle) != HAL_OK)
            goto enable_fail;

        FDCAN_FilterTypeDef FDCAN1_RXFilter;
        FDCAN1_RXFilter.IdType = FDCAN_STANDARD_ID;
        FDCAN1_RXFilter.FilterIndex = 0;
        FDCAN1_RXFilter.FilterType = FDCAN_FILTER_MASK;
        FDCAN1_RXFilter.FilterConfig = FDCAN_FILTER_TO_RXFIFO0;
        FDCAN1_RXFilter.FilterID1 = can_std_filter_id;
        FDCAN1_RXFilter.FilterID2 = can_std_filter_mask;
        if (HAL_FDCAN_ConfigFilter(&can_handle, &FDCAN1_RXFilter) != HAL_OK)
            goto enable_fail;

        FDCAN1_RXFilter.IdType = FDCAN_EXTENDED_ID;
        FDCAN1_RXFilter.FilterIndex = 0;
        FDCAN1_RXFilter.FilterType = FDCAN_FILTER_MASK;
        FDCAN1_RXFilter.FilterConfig = FDCAN_FILTER_TO_RXFIFO0;
        FDCAN1_RXFilter.FilterID1 = can_ext_filter_id;
        FDCAN1_RXFilter.FilterID2 = can_ext_filter_mask;
        if (HAL_FDCAN_ConfigFilter(&can_handle, &FDCAN1_RXFilter) != HAL_OK)
            goto enable_fail;

        if (HAL_FDCAN_ConfigGlobalFilter(&can_handle, FDCAN_REJECT,
                                         FDCAN_REJECT, FDCAN_FILTER_REMOTE,
                                         FDCAN_FILTER_REMOTE) != HAL_OK)
            goto enable_fail;

        //		HAL_FDCAN_EnableEdgeFiltering(&can_handle);

        // [FIX-P1-RXDROP] 额外使能 FIFO0 溢出（message lost）通知，用于统计硬件丢帧
        if (HAL_FDCAN_ActivateNotification(
                &can_handle,
                FDCAN_IT_RX_FIFO0_NEW_MESSAGE |
                    FDCAN_IT_RX_FIFO0_MESSAGE_LOST,
                0) != HAL_OK)
            goto enable_fail;

        // [Phase 6] 必须同时使能 ERROR_PASSIVE (IE.EPE)，否则
        // HAL_FDCAN_ErrorStatusCallback 永远不会收到 EP 状态变化，
        // 0x07 event=10 与 0x88 err_passive 将恒为 0。
        if (HAL_FDCAN_ActivateNotification(
                &can_handle,
                FDCAN_IT_DATA_PROTOCOL_ERROR |
                    FDCAN_IT_ARB_PROTOCOL_ERROR | FDCAN_IT_ERROR_WARNING |
                    FDCAN_IT_ERROR_PASSIVE | FDCAN_IT_BUS_OFF,
                0) != HAL_OK)
            goto enable_fail;

        if (HAL_FDCAN_ActivateNotification(
                &can_handle, FDCAN_IT_TX_COMPLETE,
                FDCAN_TX_BUFFER0 | FDCAN_TX_BUFFER1 |
                    FDCAN_TX_BUFFER2) != HAL_OK)
            goto enable_fail;

        // [Phase 22] 默认 DAR=1：仲裁失败/错误后请求会被取消而不重传。
        // 使能取消完成通知，让主机收到 BEL 并让 0x82 dropped / 计数保持
        // 一致（回调见 HAL_FDCAN_TxBufferAbortCallback）。
        if (HAL_FDCAN_ActivateNotification(
                &can_handle, FDCAN_IT_TX_ABORT_COMPLETE,
                FDCAN_TX_BUFFER0 | FDCAN_TX_BUFFER1 |
                    FDCAN_TX_BUFFER2) != HAL_OK)
            goto enable_fail;

        if (HAL_FDCAN_ActivateNotification(&can_handle,
                                           FDCAN_IT_TX_FIFO_EMPTY,
                                           0) != HAL_OK)
            goto enable_fail;

        // [Phase 2] 16 位时间戳回绕通知，用于扩展 u32 时间戳
        if (HAL_FDCAN_ActivateNotification(
                &can_handle, FDCAN_IT_TIMESTAMP_WRAPAROUND, 0) != HAL_OK)
            goto enable_fail;

        // [Phase 2] 每次开通道重置累计统计与批量计数。
        // [Phase 23] 移到 HAL_FDCAN_Start() 之前：Start 之后 RX ISR 可能
        // 立即入队，放在后面会丢掉会话最初几帧的统计。此时外设仍在 INIT，
        // 不会有 RX/错误事件；HAL_Init 的 CCE 也已复位 TXBTO/TXBCF，且
        // cantxTask 被 HAL 互斥挡在提交路径之外。
        taskENTER_CRITICAL();
        can_tx_frame_count = 0;
        can_tx_ledger_reset(&can_tx_ledger);
        taskEXIT_CRITICAL();
        can_tx_cancel_poll_ms = HAL_GetTick();
        can_tx_frames_total = 0;
        can_rx_frames_total = 0;
        can_rx_pool_drop_count = 0;
        can_rx_enqueue_drop_count = 0;
        can_rx_fifo_lost_count = 0;
        can_bus_off_count = 0;
        // [Phase 19] 计数清零与代际递增在同一临界区完成，避免与
        // canrxTask 的在途 0x82 上报交错（P2-03）。
        can_bulk_tx_counters_reset();
        // [Phase 8] 新会话不继承上一次的 ASCII TX ACK。
        can_tx_ack_clear();

        if (HAL_FDCAN_Start(&can_handle) != HAL_OK)
            goto enable_fail;

        bus_state = ON_BUS;

        if (ledrdyTaskHandle != NULL)
            osThreadFlagsSet(ledrdyTaskHandle, LED_STATE_BLINK_200MS);

        can_hal_unlock();
    }

    return 0;

enable_fail:
    can_init_errors |= CAN_INIT_ERR_HAL_ENABLE;
    error_assert(ERR_PERIPHINIT);
    bus_state = OFF_BUS;
    if (hal_initialized != 0U)
        (void)HAL_FDCAN_DeInit(&can_handle);
    can_hal_unlock();
    return -1;
}

// 清空 TX 软件队列并释放消息块。[Phase 22] 不再暂停 cantxTask：
// OFF_BUS 下它只会丢弃已出队的帧，与本次 drain 并发安全（每条消息只会
// 被一个消费者取到）。
static void can_drain_tx_queue(void)
{
    can_tx_msg_t *tx_msg;

    if (can_tx_Queue == NULL)
        return;

    while (xQueueReceive(can_tx_Queue, &tx_msg, 0) == pdPASS)
    {
        if (can_tx_msg_MemPool != NULL)
            osMemoryPoolFree(can_tx_msg_MemPool, tx_msg);
        can_note_tx_drop();
    }
}

// 清空 RX 软件队列并释放消息块。canrxTask 可能并发取走消息，但每条
// 消息只会被一个消费者取到，不会重复释放。
static void can_drain_rx_queue(void)
{
    can_rx_msg_t *rx_msg;

    if (can_rx_Queue == NULL)
        return;

    while (xQueueReceive(can_rx_Queue, &rx_msg, 0) == pdPASS)
    {
        if (can_rx_msg_MemPool != NULL)
            osMemoryPoolFree(can_rx_msg_MemPool, rx_msg);
        can_rx_enqueue_drop_count++;
    }
}

// Disable the CAN peripheral and go off-bus
void can_disable(void)
{
    uint8_t saved_suppress;

    if (bus_state != ON_BUS)
        return;

    // [Phase 3] 先置 OFF_BUS：此后 RX ISR 只把帧读走丢弃，不再入队；
    // cantxTask 出队后也会丢弃，不会再把帧提交给 FDCAN。
    bus_state = OFF_BUS;
    // [Phase 28] 进入新会话代际；已出队未提交的旧帧在锁内比较后丢弃。
    can_tx_session_gen++;

    // [Phase 3] 消息池只在 can_init() 创建一次，这里不再 delete/new。
    // [Phase 22] 不再 suspend cantxTask：usbrxTask（优先级更高）可在它的
    // HAL 调用中途抢占，suspend 无法撤销已进入 HAL 的调用。改用 HAL 互斥，
    // 等调用完成后才 Stop/DeInit；OFF_BUS 保证旧帧不会进入新会话。
    saved_suppress = can_rx_suppress;
    can_rx_suppress = 1U;

    can_hal_lock();

    // 关中断线后再 DeInit，避免 FDCAN ISR 与外设反初始化并发访问寄存器。
    // HAL_FDCAN_MspInit() 会在下一次 can_enable() 时重新使能。
    HAL_NVIC_DisableIRQ(FDCAN1_IT0_IRQn);
    HAL_NVIC_DisableIRQ(FDCAN1_IT1_IRQn);

    // [Phase 4] NVIC 已关闭，不会再有新的错误事件入队；丢弃未上报的事件。
    can_err_drain_queue();

    // [Phase 24] 用 TXBCR 取消硬件 TX 队列并记账：一帧仍在 FIFO/发送中
    // 时主机发了 'C'，不能让它跨到下一次 O。NVIC 已关闭，这里手动等待
    // TXBRP 清空（有界自旋），再把完成/取消/仍挂起的槽位全部结清。
    can_tx_abort_and_account();

    HAL_FDCAN_Stop(&can_handle);
    HAL_FDCAN_DeactivateNotification(&can_handle, FDCAN_IT_RX_FIFO0_NEW_MESSAGE | FDCAN_IT_RX_FIFO0_MESSAGE_LOST);
    HAL_FDCAN_DeactivateNotification(&can_handle, FDCAN_IT_DATA_PROTOCOL_ERROR | FDCAN_IT_ARB_PROTOCOL_ERROR | FDCAN_IT_ERROR_WARNING | FDCAN_IT_ERROR_PASSIVE | FDCAN_IT_BUS_OFF);
    HAL_FDCAN_DeactivateNotification(&can_handle, FDCAN_IT_TX_COMPLETE);
    HAL_FDCAN_DeactivateNotification(&can_handle, FDCAN_IT_TX_ABORT_COMPLETE);
    HAL_FDCAN_DeactivateNotification(&can_handle, FDCAN_IT_TIMESTAMP_WRAPAROUND);
    HAL_FDCAN_DeInit(&can_handle);

    // [Phase 23/24] 外设已反初始化，清空台账；下一次 can_enable() 的
    // HAL_Init 也会复位 TXBTO/TXBCF。
    taskENTER_CRITICAL();
    can_tx_frame_count = 0U;
    can_tx_ledger_reset(&can_tx_ledger);
    taskEXIT_CRITICAL();

    can_hal_unlock();

    // [Phase 2] 关闭通道：退出批量模式并复位累积状态，避免下一次
    // 开通道时把旧的完成/丢帧计数或半截时间戳 epoch 带进来。
    can_set_bulk_mode(0);
    can_rx_ts_epoch = 0;
    // [Phase 19] 与 canrxTask 的 0x82 上报互斥；epoch 递增让在途上报放弃
    // 提交旧会话的 reported 基线（P2-03）。
    can_bulk_tx_counters_reset();

    can_drain_tx_queue();
    can_drain_rx_queue();
    can_rx_suppress = saved_suppress;

    if (ledrdyTaskHandle != NULL)
        osThreadFlagsSet(ledrdyTaskHandle, LED_STATE_ON);
}

enum can_bus_state can_is_enable(void)
{
    return bus_state;
}

// [Phase 2] 批量模式开关。进入时清零增量计数；退出时把已累计但未上报的
// 增量标记为已上报，避免切换后泄漏到下一次批量会话。
void can_set_bulk_mode(uint8_t on)
{
    if (on != 0U)
    {
        // [Phase 14] 进入批量模式前尽力把 ASCII ACK/BEL 发完。flush 可能
        // 因 USB TX 池/队列满或另一任务正在发送而返回；切换是显式边界，
        // 未发出的 ASCII 通知在下面丢弃，绝不能混入二进制流。
        can_tx_ack_flush();
        // [Phase 4] 丢弃 ASCII 期间/上一次会话遗留的事件，再开始上报。
        can_err_drain_queue();
        can_bulk_mode = 1U;
        // 先切模式再清零：切换窗口内到达的 TXC 位已经按批量模式累计到
        // done，不会留下待发 CR；清零同时递增代际，让在途 flush 停手。
        can_tx_ack_clear();
        // [Phase 19] 清零与代际递增原子完成（P2-03）。
        can_bulk_tx_counters_reset();
    }
    else
    {
        // [Phase 14] 退出批量/断链/关通道：批量期间不产生 ASCII ACK，
        // flush 在批量模式下会直接返回；仍调用一次以覆盖切换窗口的残留，
        // 随后清零，不把上一次会话的 ACK 带进下一次（ISR 上下文只能清空）。
        can_tx_ack_flush();
        can_tx_ack_clear();
        can_bulk_mode = 0U;
        can_err_drain_queue();
        // [Phase 19] 退出即作废本代际计数；下一次进入会再次清零。旧实现
        // 只把 reported 追平 total，若此时 canrxTask 正在上报仍可能交错，
        // 用统一的重置/代际路径消除该窗口（P2-03）。
        can_bulk_tx_counters_reset();
    }
}

uint8_t can_is_bulk_mode(void)
{
    return can_bulk_mode;
}

// [Phase 3] 进入协商得到的协议版本；只影响批量记录的编解码。
void can_set_bulk_proto(uint8_t proto)
{
    if ((proto == SLCAN_BIN_PROTO_V1) || (proto == SLCAN_BIN_PROTO_V2))
        can_bulk_proto = proto;
}

void can_note_tx_drop(void)
{
    // [Phase 22] 调用者可能是任务（can_tx/排队/清队列）或 FDCAN ISR
    // （TX 取消回调）：32 位对齐只保证单次读写原子，不保证读-改-写原子，
    // 因此按上下文选择临界区，避免丢计数。
    if (__get_IPSR() != 0U)
    {
        UBaseType_t isrm = taskENTER_CRITICAL_FROM_ISR();
        can_bulk_tx_drop_total++;
        taskEXIT_CRITICAL_FROM_ISR(isrm);
    }
    else
    {
        taskENTER_CRITICAL();
        can_bulk_tx_drop_total++;
        taskEXIT_CRITICAL();
    }
}

void can_get_stats(slcan_bin_stats_t *stats)
{
    if (stats == NULL)
        return;

    stats->tx_frames = can_tx_frames_total;
    stats->rx_frames = can_rx_frames_total;
    stats->rx_pool_drop = can_rx_pool_drop_count;
    stats->rx_enqueue_drop = can_rx_enqueue_drop_count;
    stats->rx_fifo_lost = can_rx_fifo_lost_count;
    stats->bus_off_count = can_bus_off_count;
}

// [Phase 4] 0x88 总线统计：累计计数 + 查询瞬间的 TEC/REC/bus_state。
// 通道关闭时 HAL 寄存器不可靠，返回 UNKNOWN/0；累计计数仍有效。
void can_get_bus_stats(slcan_bin_bus_stats_t *stats)
{
    if (stats == NULL)
        return;

    stats->bus_state = SLCAN_BIN_BUS_STATE_UNKNOWN;
    stats->tec = 0U;
    stats->rec = 0U;
    stats->reserved = 0U;
    stats->tx_frames = can_tx_frames_total;
    stats->rx_frames = can_rx_frames_total;
    stats->err_warning = can_err_warning_count;
    stats->err_passive = can_err_passive_count;
    stats->err_bus_off = can_bus_off_count;
    stats->err_proto_arb = can_err_proto_arb_count;
    stats->err_proto_data = can_err_proto_data_count;
    stats->err_ack = can_err_ack_count;
    stats->err_crc = can_err_crc_count;
    stats->err_stuff = can_err_stuff_count;
    stats->err_form = can_err_form_count;
    stats->err_bit = can_err_bit_count;
    stats->err_other = can_err_other_count;
    stats->err_drop = can_err_drop_count + can_err_report_drop_count;

    if (bus_state == ON_BUS)
    {
        FDCAN_ProtocolStatusTypeDef status = {0};
        FDCAN_ErrorCountersTypeDef counters = {0};

        // [Phase 23] 与 can_enable()/can_disable() 的 Init/Stop/DeInit
        // 串行化；持锁后复查 bus_state，避免在反初始化过程中读寄存器。
        can_hal_lock();
        if (bus_state == ON_BUS)
        {
            if (HAL_FDCAN_GetProtocolStatus(&can_handle, &status) == HAL_OK)
                stats->bus_state = can_bus_state_from_status(&status);

            if (HAL_FDCAN_GetErrorCounters(&can_handle, &counters) == HAL_OK)
            {
                stats->tec = (uint8_t)counters.TxErrorCnt;
                stats->rec = (uint8_t)counters.RxErrorCnt;
            }
        }
        can_hal_unlock();
    }
}

// [Phase 4] 当前扩展硬件时间戳。OFF_BUS 时计数器未运行，返回 0。
// 读取 epoch/counter/TSW 时短暂关中断，避免与 TSW ISR 竞争导致少计一个回绕。
uint32_t can_get_device_tick(void)
{
    uint32_t epoch;
    uint16_t now;
    uint32_t primask;
    uint32_t tsw_before;
    uint32_t tsw_after;

    if (bus_state != ON_BUS)
        return 0U;

    primask = __get_PRIMASK();
    __disable_irq();

    // [Phase 29] 计数器与回绕标志成对读取：__disable_irq() 只挡住 TSW
    // 中断，挡不住 16 位硬件计数器继续计数。若回绕发生在 TSCV 与
    // IR.TSW 之间，旧代码会把回绕前的低 16 位配上递增后的 epoch，返回
    // 比真实值大 65536 tick 的样本。前后各读一次 TSW，不一致就重试；
    // 回绕周期（≥65 ms）远大于重试窗口。
    do
    {
        tsw_before = (__HAL_FDCAN_GET_FLAG(&can_handle,
                         FDCAN_FLAG_TIMESTAMP_WRAPAROUND) != 0U) ? 1U : 0U;
        now = HAL_FDCAN_GetTimestampCounter(&can_handle);
        tsw_after = (__HAL_FDCAN_GET_FLAG(&can_handle,
                        FDCAN_FLAG_TIMESTAMP_WRAPAROUND) != 0U) ? 1U : 0U;
    } while (tsw_before != tsw_after);

    epoch = can_rx_ts_epoch;
    // 回绕已发生但 TSW 中断尚未服务，当前时间属于下一个 epoch。
    if (tsw_after != 0U)
        epoch++;

    if (primask == 0U)
        __enable_irq();

    return (epoch << 16) | (uint32_t)now;
}

uint32_t can_get_device_ms(void)
{
    return HAL_GetTick();
}

uint32_t can_get_init_errors(void)
{
    return can_init_errors;
}

uint32_t can_get_canrx_stack_free(void)
{
    if (canrxTaskHandle == NULL)
        return 0U;

    return osThreadGetStackSpace(canrxTaskHandle);
}

// [Phase 3] 自动波特率扫描。
//
// 候选表与 SLCAN S 索引一致（0=10k .. 8=1M），见
// slcan_bin_autobaud_rates[]。每个候选：
//   1. 设置标称波特率；
//   2. 进入 FDCAN_MODE_BUS_MONITORING（只听、不发 ACK，避免干扰总线）；
//   3. can_enable() 后等待 timeout_ms；
//   4. 读取本次开通道以来的 rx_frames；
//   5. can_disable()。
// 选中第一个 rx_frames > 0 的候选。错误计数未直接参与选择：错误波特率
// 通常只能得到协议错误而不是可交付的 RX 帧；HAL 监听模式可用，因此不需要
// 用正常模式+错误计数兜底。该假设和局限见 docs/06。
//
// 必须在任务上下文调用（内部使用 osDelay），且总线必须已关闭。
int32_t can_autobaud(uint16_t timeout_ms, uint8_t *rate_code,
                     uint16_t *detected, uint16_t *elapsed_ms)
{
    can_bitrate_cfg_t saved_nominal;
    can_bitrate_cfg_t saved_data;
    uint32_t saved_mode;
    uint8_t saved_bulk;
    uint16_t saved_std_id;
    uint16_t saved_std_mask;
    uint32_t saved_ext_id;
    uint32_t saved_ext_mask;
    uint16_t counts[SLCAN_BIN_AUTOBAUD_RATE_COUNT] = {0};
    uint32_t start_ms;
    uint32_t elapsed;
    int32_t choice;
    uint32_t i;

    if ((rate_code == NULL) || (detected == NULL) || (elapsed_ms == NULL))
        return -1;

    if (bus_state == ON_BUS)
        return -1;

    if (timeout_ms < 20U)
        timeout_ms = 20U;
    if (timeout_ms > 500U)
        timeout_ms = 500U;

    // 候选索引必须与 SLCAN S 索引一一对应（CAN_BITRATE_10K == 0 .. 1000K == 8）
    _Static_assert(CAN_BITRATE_10K == 0, "autobaud rate table starts at 10k");
    _Static_assert(CAN_BITRATE_1000K == 8, "autobaud rate table ends at 1M");

    saved_nominal = bitrate_nominal;
    saved_data = bitrate_data;
    saved_mode = can_mode;
    saved_bulk = can_bulk_mode;
    saved_std_id = can_std_filter_id;
    saved_std_mask = can_std_filter_mask;
    saved_ext_id = can_ext_filter_id;
    saved_ext_mask = can_ext_filter_mask;

    // 扫描时临时接受所有帧：用户预设的过滤器可能把目标流量全部挡掉。
    can_std_filter_id = 0U;
    can_std_filter_mask = 0U;
    can_ext_filter_id = 0U;
    can_ext_filter_mask = 0U;

    start_ms = HAL_GetTick();
    can_rx_suppress = 1U;

    for (i = 0; i < SLCAN_BIN_AUTOBAUD_RATE_COUNT; i++)
    {
        slcan_bin_stats_t stats;

        can_set_bitrate((enum can_bitrate)i);
        can_set_silent(1U); // FDCAN_MODE_BUS_MONITORING
        if (can_enable() != 0)
        {
            // 初始化失败（而非“该速率无帧”）：继续扫描没有意义，且
            // can_enable() 已记录 ERR_PERIPHINIT。
            can_disable();
            break;
        }

        // can_enable() 会重置统计；can_disable() 会把 bulk 标志清零。
        // 恢复原批量状态仅为保持计数语义，can_rx_suppress 保证不上报。
        can_set_bulk_mode(saved_bulk);

        osDelay(timeout_ms);

        // [Phase 20] P2-06: autobaud 一次最多扫描 9 个速率 × 500 ms ≈4.5 s，
        // 全程在 usbrxTask 上下文。若不在循环内补记心跳，合法的扫描会被
        // 心跳策略误判为 usbrxTask 卡死并复位。
        // [Phase 21] 每段 osDelay 最长 500 ms，心跳间隔 < 1000 ms 阈值。
        watchdog_note(WD_TASK_USBRX);

        can_get_stats(&stats);
        counts[i] = (stats.rx_frames > 0xFFFFU)
                        ? 0xFFFFU
                        : (uint16_t)stats.rx_frames;

        can_disable();
    }

    can_rx_suppress = 0U;

    choice = slcan_bin_autobaud_choose(counts, SLCAN_BIN_AUTOBAUD_RATE_COUNT);

    // 恢复原设置与模式；函数返回后总线仍保持 OFF_BUS。
    bitrate_nominal = saved_nominal;
    bitrate_data = saved_data;
    can_mode = saved_mode;
    can_std_filter_id = saved_std_id;
    can_std_filter_mask = saved_std_mask;
    can_ext_filter_id = saved_ext_id;
    can_ext_filter_mask = saved_ext_mask;
    can_set_bulk_mode(saved_bulk);

    if (choice < 0)
    {
        *rate_code = SLCAN_BIN_AUTOBAUD_RATE_NONE;
        *detected = 0U;
    }
    else
    {
        *rate_code = (uint8_t)choice;
        *detected = counts[choice];
    }

    elapsed = HAL_GetTick() - start_ms;
    *elapsed_ms = (elapsed > 0xFFFFU) ? 0xFFFFU : (uint16_t)elapsed;

    return 0;
}

void can_set_data_bitrate(enum can_data_bitrate bitrate)
{
    if (bus_state == ON_BUS)
    {
        // cannot set bitrate while on bus
        return;
    }

    switch (bitrate)
    {
    case CAN_DATA_BITRATE_1M:
        bitrate_data.prescaler = 2;
        bitrate_data.sjw = 6;
        bitrate_data.time_seg1 = 22;
        bitrate_data.time_seg2 = 7;
        break;
    case CAN_DATA_BITRATE_2M:
        bitrate_data.prescaler = 1;
        bitrate_data.sjw = 7;
        bitrate_data.time_seg1 = 21;
        bitrate_data.time_seg2 = 8;
        break;
    case CAN_DATA_BITRATE_3M:
        bitrate_data.prescaler = 1;
        bitrate_data.sjw = 4;
        bitrate_data.time_seg1 = 14;
        bitrate_data.time_seg2 = 5;
        break;
    case CAN_DATA_BITRATE_4M:
        bitrate_data.prescaler = 1;
        bitrate_data.sjw = 3;
        bitrate_data.time_seg1 = 10;
        bitrate_data.time_seg2 = 4;
        break;
    case CAN_DATA_BITRATE_5M:
        bitrate_data.prescaler = 1;
        bitrate_data.sjw = 2;
        bitrate_data.time_seg1 = 8;
        bitrate_data.time_seg2 = 3;
        break;
    default:
        // [Phase 8] 非法码（例如 Y0）不再被当作 5M；保持当前配置不变。
        // SLCAN 命令层已在调用前拒绝 Y0/Y6，这里是防御性兜底。
        break;
    }
}

int32_t can_set_data_bitrate2(uint8_t seg1, uint8_t seg2)
{
    if (bus_state == ON_BUS)
    {
        // cannot set bitrate while on bus
        return -1;
    }

    if (seg1 == 0 || seg2 == 0)
    {
        return -1;
    }

    if (seg1 > 32 || seg2 > 16)
    {
        return -1;
    }

    bitrate_data.prescaler = 1;
    bitrate_data.sjw = seg2 > 1 ? seg2 - 1 : 1;
    bitrate_data.time_seg1 = seg1;
    bitrate_data.time_seg2 = seg2;

    return 0;
}

int32_t can_set_data_bitrate3(uint8_t div, uint8_t seg1, uint8_t seg2)
{
    if (bus_state == ON_BUS)
    {
        // cannot set bitrate while on bus
        return -1;
    }

    if (div == 0 || seg1 == 0 || seg2 == 0)
    {
        return -1;
    }

    if (div > 32 || seg1 > 32 || seg2 > 16)
    {
        return -1;
    }

    /*
     * [Phase 30 复核] can_enable() passes prescaler * time_seg1 to
     * HAL_FDCAN_ConfigTxDelayCompensation(); TDCR.TDCO is only 7 bits and
     * USE_FULL_ASSERT is off, so an out-of-range product would silently
     * write a truncated offset. Reject the timing instead.
     */
    if (((uint32_t)div * (uint32_t)seg1) > 0x7FU)
    {
        return -1;
    }

    bitrate_data.prescaler = div;
    bitrate_data.sjw = seg2 > 1 ? seg2 - 1 : 1;
    bitrate_data.time_seg1 = seg1;
    bitrate_data.time_seg2 = seg2;

    return 0;
}

// Set the bitrate of the CAN peripheral
void can_set_bitrate(enum can_bitrate bitrate)
{
    if (bus_state == ON_BUS)
    {
        // cannot set bitrate while on bus
        return;
    }

    switch (bitrate)
    {
    case CAN_BITRATE_5K:
    bitrate_nominal.prescaler = 50;
    bitrate_nominal.sjw = 29;
    bitrate_nominal.time_seg1 = 209;
    bitrate_nominal.time_seg2 = 30;
    break;
    case CAN_BITRATE_10K:
        bitrate_nominal.prescaler = 25;
        bitrate_nominal.sjw = 29;
        bitrate_nominal.time_seg1 = 209;
        bitrate_nominal.time_seg2 = 30;
        break;
    case CAN_BITRATE_20K:
        bitrate_nominal.prescaler = 25;
        bitrate_nominal.sjw = 14;
        bitrate_nominal.time_seg1 = 104;
        bitrate_nominal.time_seg2 = 15;
        break;
    case CAN_BITRATE_33_3K:
        bitrate_nominal.prescaler = 8;
        bitrate_nominal.sjw = 27;
        bitrate_nominal.time_seg1 = 196;
        bitrate_nominal.time_seg2 = 28;
        break;
    case CAN_BITRATE_50K:
        bitrate_nominal.prescaler = 5;
        bitrate_nominal.sjw = 29;
        bitrate_nominal.time_seg1 = 209;
        bitrate_nominal.time_seg2 = 30;
        break;
    case CAN_BITRATE_62_5K:
        bitrate_nominal.prescaler = 4;
        bitrate_nominal.sjw = 29;
        bitrate_nominal.time_seg1 = 209;
        bitrate_nominal.time_seg2 = 30;
        break;
    case CAN_BITRATE_75K:
        bitrate_nominal.prescaler = 5;
        bitrate_nominal.sjw = 19;
        bitrate_nominal.time_seg1 = 139;
        bitrate_nominal.time_seg2 = 20;
        break;
    case CAN_BITRATE_83_3K:
        bitrate_nominal.prescaler = 3;
        bitrate_nominal.sjw = 29;
        bitrate_nominal.time_seg1 = 209;
        bitrate_nominal.time_seg2 = 30;
        break;
    case CAN_BITRATE_100K:
        bitrate_nominal.prescaler = 5;
        bitrate_nominal.sjw = 14;
        bitrate_nominal.time_seg1 = 104;
        bitrate_nominal.time_seg2 = 15;
        break;
    case CAN_BITRATE_125K:
        bitrate_nominal.prescaler = 2;
        bitrate_nominal.sjw = 29;
        bitrate_nominal.time_seg1 = 209;
        bitrate_nominal.time_seg2 = 30;
        break;
    case CAN_BITRATE_250K:
        bitrate_nominal.prescaler = 1;
        bitrate_nominal.sjw = 29;
        bitrate_nominal.time_seg1 = 209;
        bitrate_nominal.time_seg2 = 30;
        break;
    case CAN_BITRATE_500K:
        bitrate_nominal.prescaler = 1;
        bitrate_nominal.sjw = 14;
        bitrate_nominal.time_seg1 = 104;
        bitrate_nominal.time_seg2 = 15;
        break;
    case CAN_BITRATE_800K:
        bitrate_nominal.prescaler = 1;
        bitrate_nominal.sjw = 8;
        bitrate_nominal.time_seg1 = 65;
        bitrate_nominal.time_seg2 = 9;
        break;
    case CAN_BITRATE_1000K:
        bitrate_nominal.prescaler = 1;
        bitrate_nominal.sjw = 6;
        bitrate_nominal.time_seg1 = 52;
        bitrate_nominal.time_seg2 = 7;
        break;
    default:
        break;
    }
}

int32_t can_set_bitrate2(uint8_t seg1, uint8_t seg2)
{
    if (bus_state == ON_BUS)
    {
        // cannot set bitrate while on bus
        return -1;
    }

    if (seg1 < 2 || seg2 < 2)
    {
        return -1;
    }

    if (seg2 > 128)
    {
        return -1;
    }

    bitrate_nominal.prescaler = 2;
    bitrate_nominal.sjw = seg2 > 1 ? seg2 - 1 : 1;
    bitrate_nominal.time_seg1 = seg1;
    bitrate_nominal.time_seg2 = seg2;

    return 0;
}

int32_t can_set_bitrate3(uint8_t div, uint8_t seg1, uint8_t seg2)
{
    if (bus_state == ON_BUS)
    {
        // cannot set bitrate while on bus
        return -1;
    }

    if (div == 0 || seg1 < 2 || seg2 < 2)
    {
        return -1;
    }

    if (seg2 > 128)
    {
        return -1;
    }

    bitrate_nominal.prescaler = div;
    bitrate_nominal.sjw = seg2 > 1 ? seg2 - 1 : 1;
    bitrate_nominal.time_seg1 = seg1;
    bitrate_nominal.time_seg2 = seg2;

    return 0;
}

// Set CAN peripheral to silent mode
void can_set_silent(uint8_t silent)
{
    if (bus_state == ON_BUS)
    {
        // cannot set silent mode while on bus
        return;
    }
    if (silent)
    {
        can_mode = FDCAN_MODE_BUS_MONITORING; // !!!?!?!
    }
    else
    {
        can_mode = FDCAN_MODE_NORMAL;
    }
}

// Set CAN peripheral to autoretransmit mode
void can_set_autoretransmit(uint8_t autoretransmit)
{
    if (bus_state == ON_BUS)
    {
        // Cannot set autoretransmission while on bus
        return;
    }
    if (autoretransmit)
    {
        can_autoretransmit = ENABLE;
    }
    else
    {
        can_autoretransmit = DISABLE;
    }
}

void can_set_std_filter(uint16_t id, uint16_t mask)
{
    if (bus_state == ON_BUS)
    {
        return;
    }
    can_std_filter_id = id;
    can_std_filter_mask = mask;
}

void can_set_ext_filter(uint32_t id, uint32_t mask)
{
    if (bus_state == ON_BUS)
    {
        return;
    }
    can_ext_filter_id = id;
    can_ext_filter_mask = mask;
}

// Send a message on the CAN bus.
//
// [Phase 3] 所有权约定：can_tx() 接管 tx_msg。
//   - 成功入队：消息块由 cantxTask 在发送完成/失败后释放；
//   - 任一路径失败：can_tx() 自己释放 tx_msg 并返回 SLCAN_ERROR。
// 调用方（ASCII 与二进制路径）不得在 can_tx() 返回后再释放 tx_msg。
int32_t can_tx(can_tx_msg_t *tx_msg)
{
    if (tx_msg == NULL)
        return SLCAN_ERROR;

    /*
     * [Phase 21] can_init() 失败后禁止 TX。消息池可能是 NULL 或只创建了
     * 一部分；只在非 NULL 时归还，避免把 NULL 传给 osMemoryPoolFree()。
     * 正常调用方在池为 NULL 时无法分配到 tx_msg，这里是防御性路径。
     */
    if (can_initialized == 0U)
    {
        if (can_tx_msg_MemPool != NULL)
            osMemoryPoolFree(can_tx_msg_MemPool, tx_msg);
        can_note_tx_drop();
        return SLCAN_ERROR;
    }

    // [Phase 3] 通道未打开时拒绝入队：批量路径无法再发 ASCII 'O'，
    // 必须在这里兜底，否则消息会永久积压到下一次开通道。
    if (bus_state != ON_BUS)
    {
        can_note_tx_drop();
        osMemoryPoolFree(can_tx_msg_MemPool, tx_msg);
        return SLCAN_ERROR;
    }

    // [Phase 28] 不再需要逐帧标记：can_tx_process_once 在出队前快照代际。

    // If when we increment the head we're going to hit the tail
    // (if we're filling the last spot in the queue)
    if (uxQueueSpacesAvailable(can_tx_Queue) == 0)
    {
        error_assert(ERR_FULLBUF_CANTX);
        can_note_tx_drop(); // [Phase 2] 批量 0x82 统计
        osMemoryPoolFree(can_tx_msg_MemPool, tx_msg);
        return SLCAN_ERROR;
    }
    else
    {
        BaseType_t queued;

        if (__get_IPSR() != 0U)
            queued = xQueueSendToBackFromISR(can_tx_Queue, &tx_msg, NULL);
        else
            queued = xQueueSendToBack(can_tx_Queue, &tx_msg, 0);

        if (queued == pdPASS)
        {
            // [FIX-P1-TXEVENT] 仅在入队成功后唤醒 cantxTask。
            // osSemaphoreRelease 在本项目的 CMSIS-RTOS2 实现中会检测 IS_IRQ()
            // 并自动走 xSemaphoreGiveFromISR，因此线程/ISR 两种上下文都安全。
            if (can_tx_event_Semaphore != NULL)
                osSemaphoreRelease(can_tx_event_Semaphore);
            return SLCAN_OK_NOT_RESPONSE;
        }

        // 检查空间后仍可能被其他生产者抢占，入队失败按原逻辑报错
        error_assert(ERR_FULLBUF_CANTX);
        can_note_tx_drop(); // [Phase 2] 批量 0x82 统计
        osMemoryPoolFree(can_tx_msg_MemPool, tx_msg);
        return SLCAN_ERROR;
    }
}

void cantxTask(void *argument)
{
    for (;;)
    {
        // [Phase 20] P2-06: 事件驱动任务也要有周期唤醒点。100 ms 超时既
        // 充当心跳，也让 StartDefaultTask 的心跳检查不会把空闲误判为卡死。
        watchdog_note(WD_TASK_CANTX);
        // [Phase 23] 超时也执行一次：TXC/TCF/FIFO-empty 事件若因硅片行为
        // 丢失，队列中的帧仍能在 100 ms 内继续排空（空队列时只做一次
        // 非阻塞出队）。
        (void)osSemaphoreAcquire(can_tx_event_Semaphore, 100);
        can_tx_process_once();
    }
}

// Process data from the CAN tx queue: one event-driven pass.
// [FIX-P1-TXEVENT] 原 for(;;) 忙等循环改为单次处理：持续取队列并填充 TX FIFO，
// 直到队列空或 FIFO 满；FIFO 满时把消息塞回队首并结束本轮，由 TX 完成 /
// TX FIFO 空 ISR 释放信号量后再次唤醒，避免 osDelay(1) 轮询。
void can_tx_process_once(void)
{
    uint32_t status;
    uint32_t session_gen;
    can_tx_msg_t *tx_msg;

    FDCAN_ProtocolStatusTypeDef ProtocolStatus = {0};
    for (;;)
    {
        // [Phase 28] 出队前快照会话代际：出队后、提交前若发生 C/O，
        // 锁内比较会发现代际变化并丢弃该帧（见 can_tx_session_gen 注释）。
        session_gen = can_tx_session_gen;
        if (xQueueReceive(can_tx_Queue, &tx_msg, 0) != pdPASS)
        {
            BOARD_LEDTX_OFF();
            return;
        }

        // [Phase 3] can_disable() 置 OFF_BUS 并清空队列后，若本任务手上
        // 已取走一条消息，在这里丢弃，避免带进下一次会话。
        if (bus_state != ON_BUS)
        {
            osMemoryPoolFree(can_tx_msg_MemPool, tx_msg);
            can_note_tx_drop();
            continue;
        }

        // [Phase 22] HAL 调用与 can_disable()/can_enable() 串行化；加锁后
        // 复查 bus_state，避免关通道过程中把旧帧提交给已 DeInit 的外设。
        can_hal_lock();
        if (bus_state != ON_BUS)
        {
            can_hal_unlock();
            osMemoryPoolFree(can_tx_msg_MemPool, tx_msg);
            can_note_tx_drop();
            continue;
        }

        // [Phase 28] 出队发生在 'C' 之前、加锁发生在 'O' 之后时，
        // bus_state 已是新会话的 ON_BUS；用出队前的代际快照把旧帧丢弃。
        if (session_gen != can_tx_session_gen)
        {
            can_hal_unlock();
            osMemoryPoolFree(can_tx_msg_MemPool, tx_msg);
            can_note_tx_drop();
            continue;
        }

        HAL_FDCAN_GetProtocolStatus(&can_handle, &ProtocolStatus);
        if (HAL_FDCAN_GetTxFifoFreeLevel(&can_handle) > 0 && (ProtocolStatus.BusOff == 0))
        {
            // [Phase 24] 槽位台账：FreeLevel > 0 时 TXFQS.TFQPI 指向空闲
            // 元素，其粘滞位在 TXBAR 前稳定。整个序列在同一临界区内：
            // 先结清该槽位上一帧（若有）→ 预增诊断计数 → AddMessage →
            // 用 HAL_FDCAN_GetLatestTxFifoQRequestBuffer() 取实际槽位并
            // mark pending。FDCAN ISR 被屏蔽，新帧不会在 mark 之前被记账；
            // TXBAR 之后的事件由回调/50 ms 轮询按台账计数。
            uint32_t put_index;
            uint32_t slot_mask;

            taskENTER_CRITICAL();
            put_index = can_tx_fifo_put_index();
            can_tx_account_slot_locked(put_index);
            can_tx_frame_count++;

            // Transmit can frame
            status = HAL_FDCAN_AddMessageToTxFifoQ(&can_handle, &tx_msg->header, tx_msg->data);
            if (status == HAL_OK)
            {
                slot_mask = HAL_FDCAN_GetLatestTxFifoQRequestBuffer(&can_handle);
                if (slot_mask == 0U)
                    slot_mask = (1UL << put_index); // 防御：HAL 成功时会写该字段
                can_tx_ledger_mark(&can_tx_ledger, slot_mask);
            }
            else
            {
                if (can_tx_frame_count)
                    can_tx_frame_count--;
            }
            taskEXIT_CRITICAL();

            // This drops the packet if it fails (no retry). Failure is unlikely
            // since we check if there is a TX mailbox free.
            if (status != HAL_OK)
            {
                can_hal_unlock();
                osMemoryPoolFree(can_tx_msg_MemPool, tx_msg);
                can_note_tx_drop(); // [Phase 2] 批量 0x82 统计
                // 批量模式下错误由 0x82 dropped 字段上报，不发 ASCII BEL
                if (!can_bulk_mode)
                    cdc_transmit_ex(SLCAN_RET_ERR, SLCAN_RET_LEN,
                                    USB_TX_REASON_ERROR_EVT);
            }
            else
            {
                can_hal_unlock();
                osMemoryPoolFree(can_tx_msg_MemPool, tx_msg);
                BOARD_LEDTX_ON();
                can_tx_frames_total++; // [Phase 2] 统计响应 tx_frames
            }
        }
        else
        {
            if (ProtocolStatus.BusOff == 1 || uxQueueSpacesAvailable(can_tx_Queue) == 0)
            {
                can_hal_unlock();
                can_note_tx_drop(); // [Phase 2] 批量 0x82 统计
                if (!can_bulk_mode)
                    cdc_transmit_ex(SLCAN_RET_ERR, SLCAN_RET_LEN,
                                    USB_TX_REASON_ERROR_EVT);
                osMemoryPoolFree(can_tx_msg_MemPool, tx_msg);
            }
            else
            {
                // [FIX-P1-TXEVENT] FIFO 满：消息放回队首，结束本轮处理，
                // 等 TX 完成事件；不在这里 osDelay 轮询。
                // [Phase 6] usbrxTask 现在优先级高于 cantxTask，检查
                // uxQueueSpacesAvailable() 与 SendToFront() 之间可能被
                // 其他生产者填满；失败时必须释放，不能泄漏消息块。
                if (xQueueSendToFront(can_tx_Queue, &tx_msg, 0) == pdPASS)
                {
                    can_hal_unlock();
                    BOARD_LEDTX_ON();
                    return;
                }

                can_hal_unlock();
                osMemoryPoolFree(can_tx_msg_MemPool, tx_msg);
                can_note_tx_drop();
                if (!can_bulk_mode)
                    cdc_transmit_ex(SLCAN_RET_ERR, SLCAN_RET_LEN,
                                    USB_TX_REASON_ERROR_EVT);
            }

            BOARD_LEDTX_ON();
        }
    }
}

void canrxTask(void *argument)
{
    for (;;)
    {
        can_rx_process();
    }
}

// [Phase 2] FDCAN RX 头 -> slcan_bin flags
static uint8_t can_rx_bin_flags(const FDCAN_RxHeaderTypeDef *header)
{
    uint8_t flags = 0U;

    if (header->IdType == FDCAN_EXTENDED_ID)
        flags |= SLCAN_BIN_FLAG_EXT;
    if (header->FDFormat == FDCAN_FD_CAN)
        flags |= SLCAN_BIN_FLAG_FD;
    if (header->BitRateSwitch == FDCAN_BRS_ON)
        flags |= SLCAN_BIN_FLAG_BRS;
    if (header->RxFrameType == FDCAN_REMOTE_FRAME)
        flags |= SLCAN_BIN_FLAG_RTR;
    // ESI 只在 FD 帧中有效；经典帧即使硬件头带该位也不能上报，
    // 否则 slcan_bin 的 flags 校验会拒绝整条记录。
    if (((flags & SLCAN_BIN_FLAG_FD) != 0U) &&
        (header->ErrorStateIndicator == FDCAN_ESI_PASSIVE))
        flags |= SLCAN_BIN_FLAG_ESI;

    return flags;
}

// [Phase 2] 批量模式下把一帧 RX 编码为 0x02 记录。
// 使用文件静态缓冲（约 153 B），不占用 512 B 的 canrxTask 栈。
static void can_rx_encode_bin(can_rx_msg_t *rx_msg)
{
    int32_t payload;
    int32_t len;
    uint32_t dlc_code;

    // [Phase 22] Classic DLC 9..15 means 8 bytes; the HAL copies
    // DLCtoBytes[9..15] bytes from message RAM. Normalize before encoding so
    // the stale tail is neither reported nor rejected as an invalid record.
    dlc_code = slcan_normalize_rx_dlc(rx_msg->header.FDFormat,
                                      rx_msg->header.DataLength);

    can_rx_bin_frame.flags = can_rx_bin_flags(&rx_msg->header);
    can_rx_bin_frame.dlc = (uint8_t)dlc_code;
    can_rx_bin_frame.id = rx_msg->header.Identifier;
    can_rx_bin_frame.timestamp = rx_msg->timestamp;

    payload = slcan_bin_payload_len(can_rx_bin_frame.flags,
                                    can_rx_bin_frame.dlc);
    if (payload > 0)
        memcpy(can_rx_bin_frame.data, rx_msg->data, (size_t)payload);

    len = slcan_bin_encode_rx_record(can_rx_bin_buf, sizeof(can_rx_bin_buf),
                                     &can_rx_bin_frame, can_bulk_proto);
    if (len > 0)
        cdc_transmit_ex(can_rx_bin_buf, (uint16_t)len,
                        USB_TX_REASON_RX_BIN);
}

// [Phase 2] 把自上次上报以来的 TX 完成/丢帧增量发一次。
// 调用点：50 ms 空转分支 + 持续 RX 时每帧的时间检查，保证周期 ≤50 ms。
// 无增量时不发送，避免空闲时每 50 ms 产生一条无意义记录。
static void can_bulk_send_tx_done(void)
{
    uint32_t done;
    uint32_t drop;
    uint32_t d_done;
    uint32_t d_drop;
    uint32_t epoch;
    slcan_bin_tx_done_t report;
    int32_t len;

    // [Phase 19] total/drop 与 reported 的快照必须在同一临界区内完成：
    // ISR 在两条读之间递增 total 只会留到下一次上报（reported 提交的是
    // 快照值），而重置点会同时递增 epoch，使下面的提交放弃旧基线。
    taskENTER_CRITICAL();
    done = can_bulk_tx_done_total;
    drop = can_bulk_tx_drop_total;
    d_done = done - can_bulk_tx_done_reported;
    d_drop = drop - can_bulk_tx_drop_reported;
    epoch = can_bulk_tx_counters_epoch;
    taskEXIT_CRITICAL();

    if ((d_done == 0U) && (d_drop == 0U))
        return;

    report.completed = d_done;
    report.dropped = d_drop;
    len = slcan_bin_encode_tx_done(can_tx_done_buf, sizeof(can_tx_done_buf),
                                   &report, can_bulk_proto);
    if (len > 0)
    {
        // 重置/退出批量模式可能发生在编码之后；此时不要再把旧会话的
        // 计数送进新会话（宿主按会话重置统计）。
        taskENTER_CRITICAL();
        if ((can_bulk_tx_counters_epoch != epoch) || (can_bulk_mode == 0U))
        {
            taskEXIT_CRITICAL();
            return;
        }
        taskEXIT_CRITICAL();

        // 只有真正入队成功才推进“已上报”快照；USB 队列满时保留增量，
        // 下一个 50 ms 周期重试。提交前复查代际，防止重置与上报交错
        // 导致下一次 completed 下溢（P2-03）。
        if (cdc_transmit_ex(can_tx_done_buf, (uint16_t)len,
                            USB_TX_REASON_TX_DONE) != 0)
        {
            taskENTER_CRITICAL();
            if (can_bulk_tx_counters_epoch == epoch)
            {
                can_bulk_tx_done_reported = done;
                can_bulk_tx_drop_reported = drop;
            }
            taskEXIT_CRITICAL();
        }
    }
}

// [Phase 4] 批量模式下按 FIFO 顺序发送所有待处理的错误事件。
// 调用点：canrxTask 每轮循环开头 + 每处理完一帧 RX 之后。cdc_transmit()
// 失败（USB TX 队列满）时事件被丢弃并计入 err_drop，不做重试，避免
// 错误风暴反过来阻塞 RX 路径。
static void can_bulk_send_error_events(void)
{
    slcan_bin_error_event_t event;
    int32_t len;

    if ((can_bulk_mode == 0U) || (can_err_Queue == NULL))
        return;

    while (xQueueReceive(can_err_Queue, &event, 0) == pdPASS)
    {
        len = slcan_bin_encode_error_event(can_err_bin_buf,
                                           sizeof(can_err_bin_buf),
                                           &event, can_bulk_proto);
        if ((len <= 0) ||
            (cdc_transmit_ex(can_err_bin_buf, (uint16_t)len,
                             USB_TX_REASON_ERROR_EVT) == 0))
        {
            can_err_report_drop_count++;
        }
    }
}

void can_rx_process(void)
{
    can_rx_msg_t *rx_msg;
    int32_t msg_len;
    osStatus_t wait_status;
    uint8_t processed;

    for (;;)
    {
        // [Phase 7] canrxTask 心跳：StartDefaultTask 的 IWDG service 只有在
        // 已 require 的任务心跳新鲜时才喂狗；本任务卡死会触发 5 s 复位
        // （安全模式下 CAN 任务被 release，不参与监督）。
        watchdog_note(WD_TASK_CANRX);

        // [Phase 24] 50 ms tick：DAR=1 自动取消时 TCF 可能不触发，定时
        // 轮询 TXBCF（同时读 TXBTO 兜底），按台账只记仍 pending 的槽位。
        can_tx_cancel_poll_tick();

        // [Phase 8] TXC ISR 只累积 '\r'；这里一次性交给 USB TX 队列，
        // 把“每帧一次 pool alloc + 队列操作”合并成“每次唤醒一次”。
        can_tx_ack_flush();

        // [Phase 4] 先上报上一轮累积的错误事件，再等待 RX；避免空闲总线上
        // 错误事件被 50 ms 的等待超时拖延。
        can_bulk_send_error_events();

        // [Phase 8] RX ISR / TXC 回调 / 错误入队都会释放该信号量。
        // 50 ms 超时保留为兜底：批量 0x82 统计刷新、以及极端情况下丢失
        // 通知时仍能处理队列。
        if (can_rx_event_Semaphore != NULL)
        {
            wait_status = osSemaphoreAcquire(can_rx_event_Semaphore, 50);
        }
        else
        {
            // can_init() 会在信号量创建失败时拒绝创建任务；这里只是防御。
            osDelay(50);
            wait_status = osErrorTimeout;
        }

        processed = 0U;
        while (xQueueReceive(can_rx_Queue, &rx_msg, 0) == pdPASS)
        {
            processed = 1U;

            // [Phase 8] 内层循环处理持续 RX 时不会回到顶层；心跳也必须
            // 每帧更新，否则 IWDG 会把正常的高负载误判为 canrxTask 卡死。
            watchdog_note(WD_TASK_CANRX);

            // [Phase 8] 持续 RX 时内层循环可能长时间不返回顶层；在这里
            // 也冲刷 TX 完成 ACK，避免高负载下 ACK 被 RX 流饿死。
            // [Phase 24] 同时执行 50 ms gated 的 TXBCF 台账轮询。
            can_tx_cancel_poll_tick();
            can_tx_ack_flush();

            // [Phase 3] 自动波特率扫描期间只计数，不向主机上报候选速率的帧。
            if (can_rx_suppress)
            {
                osMemoryPoolFree(can_rx_msg_MemPool, rx_msg);
                BOARD_LEDRX_ON();
                continue;
            }

            if (can_bulk_mode)
            {
                can_rx_encode_bin(rx_msg);
            }
            else
            {
                msg_len = slcan_parse_frame(can_rx_ascii_buf, &rx_msg->header, rx_msg->data);
                // Transmit message via USB-CDC
                if (msg_len > 0)
                {
                    cdc_transmit_ex(can_rx_ascii_buf, msg_len,
                                    USB_TX_REASON_RX_ASCII);
                }
            }
            osMemoryPoolFree(can_rx_msg_MemPool, rx_msg);
            BOARD_LEDRX_ON();

            // [Phase 4] 处理 RX 期间可能又产生了错误事件，立即补发。
            can_bulk_send_error_events();

            // [Phase 2] 持续 RX 时队列不会空 50 ms，超时分支可能永远不执行；
            // 每帧顺带检查一次，保证 0x82 的汇总周期不超过 50 ms。
            if (can_bulk_mode &&
                ((HAL_GetTick() - can_bulk_tx_done_last_ms) >=
                 CAN_BULK_TX_DONE_PERIOD_MS))
            {
                can_bulk_send_tx_done();
                can_bulk_tx_done_last_ms = HAL_GetTick();
            }
        }

        if (processed == 0U)
            BOARD_LEDRX_OFF();

        // [Phase 2/8] 空闲/事件唤醒路径的 0x82 汇总：等待超时或本轮
        // 处理完队列后，若周期已到则上报一次。
        if (can_bulk_mode &&
            ((wait_status != osOK) ||
             ((HAL_GetTick() - can_bulk_tx_done_last_ms) >=
              CAN_BULK_TX_DONE_PERIOD_MS)))
        {
            can_bulk_send_tx_done();
            can_bulk_tx_done_last_ms = HAL_GetTick();
        }
    }
}

// Return reference to CAN handle
FDCAN_HandleTypeDef *can_gethandle(void)
{
    return &can_handle;
}

// [Phase 2] 把 FDCAN 16 位硬件时间戳扩展为 u32。
//
// 口径：TSCC.TCP = 1，计数单位等于当前标称位时间（例如 1 Mbit/s -> 1 us，
// 125 kbit/s -> 8 us），因此同一连接内切换标称波特率后时间单位会变化。
// 扩展值在 2^32 tick 后回绕（1 Mbit/s 下约 71.6 分钟）。
//
// 回绕处理：HAL 的 IRQ handler 先调用 RxFifo0Callback、后处理 TSW 中断，
// 所以必须读取 IR.TSW 判断本次回绕是否已经计入 can_rx_ts_epoch；具体
// 三种情况见 slcan_bin_extend_timestamp() 的注释。假设帧采样到 ISR 服务
// 之间最多跨过一次 16 位回绕（1 Mbit/s 下 65.5 ms，125 kbit/s 下 524 ms）。
static uint32_t can_rx_timestamp_extend(FDCAN_HandleTypeDef *hfdcan,
                                        uint32_t raw)
{
    uint16_t ts = (uint16_t)(raw & 0xFFFFU);
    uint16_t now = HAL_FDCAN_GetTimestampCounter(hfdcan);
    int wrap_pending =
        (__HAL_FDCAN_GET_FLAG(hfdcan, FDCAN_FLAG_TIMESTAMP_WRAPAROUND) != 0U);

    return slcan_bin_extend_timestamp(ts, now, can_rx_ts_epoch, wrap_pending);
}

void HAL_FDCAN_RxFifo0Callback(FDCAN_HandleTypeDef *hfdcan, uint32_t RxFifo0ITs)
{
    // [FIX-P1-RXDROP] 硬件 RX FIFO0 溢出（消息丢失）计数；不影响正常收帧
    if ((RxFifo0ITs & FDCAN_IT_RX_FIFO0_MESSAGE_LOST) == FDCAN_IT_RX_FIFO0_MESSAGE_LOST)
    {
        // HAL 中断处理已清 RxFifo0 标志，这里再显式清一次，保持语义明确
        __HAL_FDCAN_CLEAR_FLAG(hfdcan, FDCAN_FLAG_RX_FIFO0_MESSAGE_LOST);
        can_rx_fifo_lost_count++;
    }

    if ((RxFifo0ITs & FDCAN_IT_RX_FIFO0_NEW_MESSAGE) == FDCAN_IT_RX_FIFO0_NEW_MESSAGE)
    {
        // [Phase 19] P2-04: HAL 每个 RX FIFO0 中断只回调一次，旧实现每次
        // 只取一帧；突发多帧时剩余帧要等下一次中断（或直到 FIFO 溢出）。
        // 这里在回调内把 FIFO 读空：HAL 在调用回调前已清 RF0N，drain 期间
        // 新到的帧会重新置位并再次触发中断。FIFO 深度仅 3，单次 ISR 的
        // 处理量有界，仍走既有的池分配/入队/丢弃计数。
        while (HAL_FDCAN_GetRxFifoFillLevel(hfdcan, FDCAN_RX_FIFO0) > 0U)
        {
            can_rx_msg_t *rx_msg;

            // [Phase 3] 通道已关闭：把 FIFO 中的帧读走丢弃，防止中断持续触发
            // 或残留到下一次会话。计数并入 rx_enqueue_drop（未交付软件队列）。
            if (bus_state == OFF_BUS)
            {
                can_rx_msg_t rx;
                HAL_FDCAN_GetRxMessage(hfdcan, FDCAN_RX_FIFO0, &rx.header, rx.data);
                can_rx_enqueue_drop_count++;
                continue;
            }

            rx_msg = (can_rx_msg_t *)osMemoryPoolAlloc(can_rx_msg_MemPool, 0U);
            if(rx_msg == NULL)
            {
                // [FIX-P1-RXDROP] 池耗尽：读走丢弃并计数，避免 FIFO 堵死
                can_rx_msg_t rx;
                HAL_FDCAN_GetRxMessage(hfdcan, FDCAN_RX_FIFO0, &rx.header, rx.data);
                can_rx_pool_drop_count++;
            }
            else
            {
                HAL_FDCAN_GetRxMessage(hfdcan, FDCAN_RX_FIFO0, &(rx_msg->header), rx_msg->data);
                // [Phase 2] 采集并扩展硬件时间戳
                rx_msg->timestamp = can_rx_timestamp_extend(hfdcan,
                                                            rx_msg->header.RxTimestamp);
                // [FIX-P1-RXDROP] 删除"池只剩 0 块就主动丢弃当前帧"的启发式；
                // 真正尝试入队，失败（软件队列满）才释放并计数
                if (xQueueSendToBackFromISR(can_rx_Queue, &rx_msg, NULL) != pdPASS)
                {
                    osMemoryPoolFree(can_rx_msg_MemPool, rx_msg);
                    can_rx_enqueue_drop_count++;
                }
                else
                {
                    can_rx_frames_total++; // [Phase 2] 统计响应 rx_frames
                    // [Phase 8] 事件唤醒 canrxTask；二值信号量会合并连续帧。
                    if (can_rx_event_Semaphore != NULL)
                        osSemaphoreRelease(can_rx_event_Semaphore);
                }
            }
        }
    }
}

void HAL_FDCAN_ErrorStatusCallback(FDCAN_HandleTypeDef *hfdcan, uint32_t ErrorStatusITs)
{
    FDCAN_ProtocolStatusTypeDef status = {0};
    FDCAN_ErrorCountersTypeDef counters = {0};
    uint8_t bus_state;
    uint8_t tec;
    uint8_t rec;

    // ErrorStatusITs 已在 HAL 中断处理里按 IE 掩码过滤。读取 PSR/ECR
    // 获取当前状态与计数；TEC 8 位、REC 7 位，正好放进 u8。
    (void)HAL_FDCAN_GetProtocolStatus(hfdcan, &status);
    (void)HAL_FDCAN_GetErrorCounters(hfdcan, &counters);

    bus_state = can_bus_state_from_status(&status);
    tec = (uint8_t)counters.TxErrorCnt;
    rec = (uint8_t)counters.RxErrorCnt;

    // 这些中断是状态变化中断（进入和离开都会触发）；计数按“变化次数”
    // 语义累加，bus_state 字段反映回调执行瞬间的状态。
    if ((ErrorStatusITs & FDCAN_IT_ERROR_WARNING) != 0U)
    {
        can_err_count_event(SLCAN_BIN_ERR_EVT_ERROR_WARNING);
        can_err_push_isr(SLCAN_BIN_ERR_EVT_ERROR_WARNING, bus_state, tec, rec);
    }

    if ((ErrorStatusITs & FDCAN_IT_ERROR_PASSIVE) != 0U)
    {
        can_err_count_event(SLCAN_BIN_ERR_EVT_ERROR_PASSIVE);
        can_err_push_isr(SLCAN_BIN_ERR_EVT_ERROR_PASSIVE, bus_state, tec, rec);
    }

    if ((ErrorStatusITs & FDCAN_IT_BUS_OFF) != 0U)
    {
        can_err_count_event(SLCAN_BIN_ERR_EVT_BUS_OFF);
        can_err_push_isr(SLCAN_BIN_ERR_EVT_BUS_OFF, bus_state, tec, rec);
        // 保持原恢复逻辑：清 CCCR.INIT 让 FDCAN 按协议自动恢复。
        CLEAR_BIT(hfdcan->Instance->CCCR, FDCAN_CCCR_INIT);
    }
}

// [Phase 2] 16 位时间戳计数器回绕：维护扩展 u32 的高 16 位。
void HAL_FDCAN_TimestampWraparoundCallback(FDCAN_HandleTypeDef *hfdcan)
{
    (void)hfdcan;
    can_rx_ts_epoch++;
}

void HAL_FDCAN_ErrorCallback(FDCAN_HandleTypeDef *hfdcan)
{
    uint32_t error_code = hfdcan->ErrorCode;
    const uint32_t proto_mask = HAL_FDCAN_ERROR_PROTOCOL_ARBT |
                                HAL_FDCAN_ERROR_PROTOCOL_DATA;
    FDCAN_ProtocolStatusTypeDef status = {0};
    FDCAN_ErrorCountersTypeDef counters = {0};
    uint8_t bus_state;
    uint8_t tec;
    uint8_t rec;
    uint8_t event;

    if (error_code == 0U)
        return;

    // [Phase 24] 错误中断里按台账结清 TXBCF：DAR=1 自动取消在 TCF 静默时
    // 只能从这里/50 ms 轮询捕获。台账保证与 TXC/TCF 回调不重复计数。
    can_tx_account_isr(0U, can_handle.Instance->TXBCF);

    (void)HAL_FDCAN_GetProtocolStatus(hfdcan, &status);
    (void)HAL_FDCAN_GetErrorCounters(hfdcan, &counters);
    bus_state = can_bus_state_from_status(&status);
    tec = (uint8_t)counters.TxErrorCnt;
    rec = (uint8_t)counters.RxErrorCnt;

    if ((error_code & proto_mask) != 0U)
    {
        // [Phase 4] 原实现用 == 比较，PEA/PED 同时置位时会漏判。
        event = can_err_classify(error_code, &status);
        can_err_count_event(event);
        can_err_push_isr(event, bus_state, tec, rec);

        // [Phase 23] 错误中断已在函数入口调用 can_tx_account_isr() 捕获
        // TXBCF/TXBTO（覆盖 TCF 静默的 DAR=1 取消）；这里只做错误分类。
    }

    if ((error_code & ~proto_mask) != 0U)
    {
        // RAM access failure / error logging overflow / watchdog / reserved area。
        event = ((error_code & HAL_FDCAN_ERROR_RAM_ACCESS) != 0U)
                    ? SLCAN_BIN_ERR_EVT_RAM_ACCESS
                    : SLCAN_BIN_ERR_EVT_OTHER;
        can_err_count_event(event);
        can_err_push_isr(event, bus_state, tec, rec);
    }

    hfdcan->ErrorCode = 0;
}

// [Phase 24] TX 取消完成（TCF）中断：只对台账内仍 pending 的槽位记账。
// DAR=1 的自动取消在某些 M_CAN 实现上只置 TXBCF、不置 IR.TCF；ErrorCallback
// 与 canrxTask 的 50 ms 轮询也调用同一台账函数，因此 TCF 静默不会漏记。
void HAL_FDCAN_TxBufferAbortCallback(FDCAN_HandleTypeDef *hfdcan, uint32_t BufferIndexes)
{
    (void)hfdcan;

    can_tx_account_isr(0U, BufferIndexes);

    if (can_rx_event_Semaphore != NULL)
        osSemaphoreRelease(can_rx_event_Semaphore);
    if (can_tx_event_Semaphore != NULL)
        osSemaphoreRelease(can_tx_event_Semaphore);
}

void HAL_FDCAN_TxBufferCompleteCallback(FDCAN_HandleTypeDef *hfdcan, uint32_t BufferIndexes)
{
    (void)hfdcan;

    // [Phase 24] 不按裸掩码逐位回 ACK：TXBTO 是粘滞位，回调可能带旧位。
    // 台账只放行已提交且未记账的槽位，计数后清位。
    can_tx_account_isr(BufferIndexes, 0U);

    if (can_rx_event_Semaphore != NULL)
        osSemaphoreRelease(can_rx_event_Semaphore);

    // TX 完成意味着 FIFO 空出了位置，唤醒 cantxTask 继续发送上一轮因
    // FIFO 满而 requeue 的消息。二值信号量会自动合并多次释放。
    if (can_tx_event_Semaphore != NULL)
        osSemaphoreRelease(can_tx_event_Semaphore);
}

// [FIX-P1-TXEVENT] TX FIFO 变为空时同样唤醒 cantxTask。该中断已在
// can_enable() 中通过 FDCAN_IT_TX_FIFO_EMPTY 使能。
void HAL_FDCAN_TxFifoEmptyCallback(FDCAN_HandleTypeDef *hfdcan)
{
    (void)hfdcan;

    // [Phase 24] FIFO 变空通常意味着所有请求都有了结果；按台账结清
    // 完成/取消位，覆盖 TCF 静默或 TXC 锁存丢失的残留。
    can_tx_account_isr(can_handle.Instance->TXBTO,
                       can_handle.Instance->TXBCF);

    if (can_tx_event_Semaphore != NULL)
        osSemaphoreRelease(can_tx_event_Semaphore);
}

uint32_t can_tx_Queue_space;
uint32_t can_rx_Queue_space;
uint32_t can_tx_msg_MemPool_space;
uint32_t can_rx_msg_MemPool_space;
uint32_t canrxTask_space;
uint32_t cantxTask_space;
// [FIX-P1-RXDROP] 丢帧计数的 monitor 快照
uint32_t can_rx_pool_drop_count_mon;
uint32_t can_rx_enqueue_drop_count_mon;
uint32_t can_rx_fifo_lost_count_mon;
// [Phase 4] 错误队列/分类计数的 monitor 快照
uint32_t can_err_Queue_space_mon;
uint32_t can_err_drop_count_mon;
uint32_t can_err_report_drop_count_mon;
uint32_t can_err_warning_count_mon;
uint32_t can_err_passive_count_mon;
uint32_t can_err_proto_arb_count_mon;
uint32_t can_err_proto_data_count_mon;
uint32_t can_err_ack_count_mon;
uint32_t can_err_crc_count_mon;
uint32_t can_err_stuff_count_mon;
uint32_t can_err_form_count_mon;
uint32_t can_err_bit_count_mon;
uint32_t can_err_other_count_mon;
uint32_t can_bus_off_count_mon;
// [Phase 23] TX 记账不变量错误（正常恒为 0）。
uint32_t can_tx_account_underflow_count_mon;

void can_task_monitor(void)
{
    can_tx_Queue_space = uxQueueSpacesAvailable(can_tx_Queue);
    can_rx_Queue_space = uxQueueSpacesAvailable(can_rx_Queue);
    can_tx_msg_MemPool_space = osMemoryPoolGetSpace(can_tx_msg_MemPool);
    can_rx_msg_MemPool_space = osMemoryPoolGetSpace(can_rx_msg_MemPool);
    canrxTask_space = osThreadGetStackSpace(canrxTaskHandle);
    cantxTask_space = osThreadGetStackSpace(cantxTaskHandle);
    can_rx_pool_drop_count_mon = can_rx_pool_drop_count;
    can_rx_enqueue_drop_count_mon = can_rx_enqueue_drop_count;
    can_rx_fifo_lost_count_mon = can_rx_fifo_lost_count;
    can_err_Queue_space_mon = (can_err_Queue != NULL)
                                  ? uxQueueSpacesAvailable(can_err_Queue)
                                  : 0U;
    can_err_drop_count_mon = can_err_drop_count;
    can_err_report_drop_count_mon = can_err_report_drop_count;
    can_err_warning_count_mon = can_err_warning_count;
    can_err_passive_count_mon = can_err_passive_count;
    can_err_proto_arb_count_mon = can_err_proto_arb_count;
    can_err_proto_data_count_mon = can_err_proto_data_count;
    can_err_ack_count_mon = can_err_ack_count;
    can_err_crc_count_mon = can_err_crc_count;
    can_err_stuff_count_mon = can_err_stuff_count;
    can_err_form_count_mon = can_err_form_count;
    can_err_bit_count_mon = can_err_bit_count;
    can_err_other_count_mon = can_err_other_count;
    can_bus_off_count_mon = can_bus_off_count;
    can_tx_account_underflow_count_mon = can_tx_account_underflow_count;
}
