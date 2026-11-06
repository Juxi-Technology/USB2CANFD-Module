#ifndef _CAN_H
#define _CAN_H

#ifdef __cplusplus
extern "C"
{
#endif

#include "config.h"
#include "slcan_bin.h"
    // Classic CAN / CANFD nominal bitrates
    enum can_bitrate
    {
        CAN_BITRATE_10K = 0,
        CAN_BITRATE_20K,
        CAN_BITRATE_50K,
        CAN_BITRATE_100K,
        CAN_BITRATE_125K,
        CAN_BITRATE_250K,
        CAN_BITRATE_500K,
        CAN_BITRATE_800K,
        CAN_BITRATE_1000K,
        CAN_BITRATE_83_3K,
        CAN_BITRATE_75K,
        CAN_BITRATE_62_5K,
        CAN_BITRATE_33_3K,
        CAN_BITRATE_5K,
        CAN_BITRATE_INVALID,
    };

    // CANFD bitrates
    enum can_data_bitrate
    {
        CAN_DATA_BITRATE_1M = 1,
        CAN_DATA_BITRATE_2M = 2,
        CAN_DATA_BITRATE_3M = 3,
        CAN_DATA_BITRATE_4M = 4,
        CAN_DATA_BITRATE_5M = 5,

        CAN_DATA_BITRATE_INVALID,
    };

    // Bus state
    enum can_bus_state
    {
        OFF_BUS,
        ON_BUS
    };

// CAN transmit buffering
#define TXQUEUE_DATALEN 64 // CAN DLC length of data buffers. Must be 64 for canfd.

    // structure for CAN frames
    typedef struct
    {
        uint8_t data[TXQUEUE_DATALEN]; // Data buffer
        FDCAN_TxHeaderTypeDef header;  // Header buffer
    } can_tx_msg_t;

    typedef struct
    {
        uint8_t data[TXQUEUE_DATALEN]; // Data buffer
        FDCAN_RxHeaderTypeDef header;  // Header buffer
        uint32_t timestamp;            // 扩展后的 32 位硬件时间戳（见 can.c）
    } can_rx_msg_t;

    extern osMemoryPoolId_t can_tx_msg_MemPool;

    // Prototypes
    int32_t can_init(void);
    int32_t can_enable(void);
    void can_disable(void);
		enum can_bus_state can_is_enable(void);
    void can_set_bitrate(enum can_bitrate bitrate);
		int32_t can_set_bitrate2(uint8_t seg1,uint8_t seg2);
    int32_t can_set_bitrate3(uint8_t div, uint8_t seg1, uint8_t seg2);
    void can_set_data_bitrate(enum can_data_bitrate bitrate);
		int32_t can_set_data_bitrate2(uint8_t seg1, uint8_t seg2);
    int32_t can_set_data_bitrate3(uint8_t div, uint8_t seg1, uint8_t seg2);
    void can_set_silent(uint8_t silent);
    void can_set_autoretransmit(uint8_t autoretransmit);
    void can_set_std_filter(uint16_t id, uint16_t mask);
    void can_set_ext_filter(uint32_t id, uint32_t mask);
    int32_t can_tx(can_tx_msg_t *tx_msg);
    // [FIX-P1-TXEVENT] 单次事件驱动处理：队列空或 FIFO 满即返回
    void can_tx_process_once(void);
		void can_rx_process(void);
    FDCAN_HandleTypeDef *can_gethandle(void);

    /*
     * 批量模式：RX 上报改发 0x02 二进制记录，TX 完成不再逐帧回 '\r'，
     * 改由 canrxTask 每 ≤50 ms 汇总发 0x82。默认关闭。
     */
    void can_set_bulk_mode(uint8_t on);
    uint8_t can_is_bulk_mode(void);

    /* 批量协议版本（SLCAN_BIN_PROTO_V1 / V2），由进入协商设置。 */
    void can_set_bulk_proto(uint8_t proto);

    /*
     * [Phase 16] 断链/重枚举时丢弃尚未发送的 ASCII ACK/BEL，不把上一
     * 会话的 CR/BEL 带到重连后的新会话。任务上下文调用；随后调用
     * can_set_bulk_mode(0) 完成批量模式退出。
     */
    void can_discard_ascii_notifications(void);

    /*
     * 自动波特率扫描（Phase 3）。必须在 OFF_BUS 下调用。
     * 依次尝试 10k..1M，每个候选监听 timeout_ms（内部钳制 20..500 ms），
     * 选中第一个收到有效帧的速率；扫描期间 RX 不向主机上报。
     * 返回 0 成功（rate_code 可能为 0xFF 表示未检测到），
     * 返回 -1 表示总线已打开或参数非法。
     */
    int32_t can_autobaud(uint16_t timeout_ms, uint8_t *rate_code,
                         uint16_t *detected, uint16_t *elapsed_ms);

    /* 统计快照：字段语义见 slcan_bin.h / docs/06 §3.4。 */
    void can_get_stats(slcan_bin_stats_t *stats);

    /*
     * [Phase 4] 总线错误统计与时间同步。
     * can_get_bus_stats()：TEC/REC/bus_state 在 ON_BUS 时读硬件；
     * OFF_BUS 时 bus_state = UNKNOWN、TEC/REC = 0，累计计数仍然返回。
     * can_get_device_tick()：扩展后的 FDCAN 硬件时间戳；OFF_BUS 时返回 0。
     * can_get_device_ms()：HAL_GetTick()。
     */
    void can_get_bus_stats(slcan_bin_bus_stats_t *stats);
    uint32_t can_get_device_tick(void);
    uint32_t can_get_device_ms(void);

    /* 记录一次 TX 丢帧（池耗尽等无法进入 can_tx() 的路径）。 */
    void can_note_tx_drop(void);

    /*
     * [Phase 7] 初始化/开通道失败诊断。
     * can_init()/can_enable() 返回 0 成功、-1 失败；失败时置
     * error_assert(ERR_PERIPHINIT)，ASCII 'V' 会附带错误寄存器值，
     * 批量模式进入时会补发一条 0x07 event=14（INIT_FAILURE）。
     * can_get_init_errors() 返回内部位掩码，仅供调试器查看。
     */
    uint32_t can_get_init_errors(void);

    /* canrxTask 剩余栈字节数；句柄未创建时返回 0。 */
    uint32_t can_get_canrx_stack_free(void);

		void can_task_monitor(void);

#ifdef __cplusplus
}
#endif

#endif // _CAN_H
