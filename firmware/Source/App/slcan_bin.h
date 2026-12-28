#ifndef _SLCAN_BIN_H
#define _SLCAN_BIN_H

#ifdef __cplusplus
extern "C"
{
#endif

#include <stddef.h>
#include <stdint.h>

/*
 * slcan_bin: 紧凑二进制批量协议编解码（Phase 2 / Phase 3）
 *
 * 本模块只做编解码，不依赖 STM32 HAL / FreeRTOS，可在 host 上编译测试。
 * 所有多字节整数均为小端序（LE）。
 *
 * 协议版本：
 *   v1  旧线格式，无 CRC。进入记录为 0x55 0x00（2 字节）。
 *   v2  每条记录末尾追加 2 字节 CRC16（LE）；进入记录带版本与 flags：
 *       0x55 0x00 0x02 <flags> <crc16 LE>，共 6 字节。
 *       显式 v1 进入记录为 0x55 0x00 0x01（3 字节）。
 *       未带版本字节的 0x55 0x00 按 v1 处理（设备侧等待 50 ms 后进入）。
 *
 * CRC：CRC-16/CCITT-FALSE，poly 0x1021，init 0xFFFF，不反射，xorout 0。
 * 覆盖范围：从 magic 到 payload 末尾，不含 CRC 本身。
 * 已知向量："123456789" -> 0x29B1。
 *
 * 通用帧头：
 *   [0] magic = 0x55
 *   [1] type
 *   [2] count          （仅 0x01 / 0x02 批次类型有）
 *
 * 0x00 进入批量模式（主机 -> 设备）：
 *   v1: 0x55 0x00；显式 0x55 0x00 0x01
 *   v2: 0x55 0x00 0x02 flags crc_lo crc_hi（flags 当前必须为 0）
 *   设备回显同一条进入记录表示模式已切换。
 *   允许 ON_BUS 进入（进入后 ASCII 命令不可用，典型顺序是先 O 再进入）。
 * 0x7F 退出批量模式（主机 -> 设备）：0x55 0x7F [+crc16]。
 *   设备回显后回到 ASCII SLCAN。
 *
 * 0x01 批量 TX 请求（主机 -> 设备）：
 *   count 取值 1..SLCAN_BIN_MAX_BATCH
 *   每条记录：
 *     flags     u8
 *     dlc       u8      —— FDCAN DLC 码 0..15；经典帧 0..8
 *     id        u32 LE  —— 标准帧 11 位，扩展帧 29 位
 *     timestamp u32 LE  —— 仅当 flags 置 TS 位时存在（设备当前忽略发送侧时间戳）
 *     data      N 字节  —— N 由 dlc 映射；RTR 帧 N = 0
 *
 * 0x02 RX 上报（设备 -> 主机）：
 *   count 取值 1..SLCAN_BIN_MAX_BATCH（当前编码器固定写 1）
 *   每条记录：
 *     flags     u8      —— TS 位保留且必须为 0
 *     dlc       u8
 *     id        u32 LE
 *     timestamp u32 LE  —— 无条件存在，由调用方提供（见 docs/06 §6）
 *     data      N 字节
 *
 * 0x03 统计查询（主机 -> 设备）：0x55 0x03 [+crc16]，无负载。
 * 0x83 统计响应（设备 -> 主机）：0x55 0x83 后接 6 个 u32 LE [+crc16]：
 *   tx_frames, rx_frames, rx_pool_drop, rx_enqueue_drop, rx_fifo_lost,
 *   bus_off_count。
 * 0x82 TX 完成统计（设备 -> 主机）：0x55 0x82 后接 2 个 u32 LE [+crc16]：
 *   completed（自上次上报以来 TX 完成帧数）、dropped（自上次上报以来丢帧数）。
 * 0x84 错误记录（设备 -> 主机）：0x55 0x84 + u8 code [+crc16]。
 *   code 取 SLCAN_BIN_ERRC_*（1..10 等于对应负错误码取反；12=CRC，
 *   13=BUS_ON，14=协议版本错误）。
 *
 * 0x05 自动波特率请求（主机 -> 设备）：0x55 0x05 + u16 timeout_ms [+crc16]。
 * 0x85 自动波特率响应（设备 -> 主机）：
 *   0x55 0x85 + u8 rate_code + u16 detected + u16 elapsed_ms [+crc16]。
 *   rate_code 等于 SLCAN S 索引（0=10k .. 8=1M），0xFF 表示未检测到。
 *
 * 0x06 过滤器设置（主机 -> 设备）：0x55 0x06 +
 *   u16 std_id + u16 std_mask + u32 ext_id + u32 ext_mask [+crc16]。
 *   仅在 OFF_BUS 下接受；下次 can_enable() 时生效。
 * 0x86 过滤器确认（设备 -> 主机）：与 0x06 相同的 12 字节负载 [+crc16]。
 *
 * 0x07 错误事件（设备 -> 主机）：0x55 0x07 +
 *   event u8 + bus_state u8 + tec u8 + rec u8 + timestamp u32 LE [+crc16]。
 *   event 取 SLCAN_BIN_ERR_EVT_*；bus_state 取 SLCAN_BIN_BUS_STATE_*；
 *   timestamp 为设备毫秒（HAL_GetTick()），与 0x89 的 device_ms 同一时基。
 * 0x87 错误事件确认（主机 -> 设备）：负载与 0x07 相同；当前固件接受并忽略。
 * 0x08 总线统计查询（主机 -> 设备）：0x55 0x08 [+crc16]，无负载。
 * 0x88 总线统计响应（设备 -> 主机）：0x55 0x88 +
 *   bus_state u8 + tec u8 + rec u8 + reserved u8（必须为 0）+
 *   tx_frames, rx_frames, err_warning, err_passive, err_bus_off,
 *   err_proto_arb, err_proto_data, err_ack, err_crc, err_stuff,
 *   err_form, err_bit, err_other, err_drop（14 个 u32 LE）[+crc16]。
 * 0x09 时间同步请求（主机 -> 设备）：0x55 0x09 + host_ms u32 LE [+crc16]。
 * 0x89 时间同步响应（设备 -> 主机）：0x55 0x89 +
 *   device_tick u32 + device_ms u32 + host_ms_echo u32 [+crc16]。
 *   device_tick 是扩展后的 FDCAN 硬件时间戳（标称位时间为单位，OFF_BUS 时为 0）；
 *   device_ms 是 HAL_GetTick()。主机用 NTP 风格估算 offset，见 docs/06 §3.15。
 *
 * 0x0A 设备信息查询（主机 -> 设备）：0x55 0x0A [+crc16]，无负载。
 * 0x8A 设备信息响应（设备 -> 主机）：0x55 0x8A +
 *   reset_cause u8 + iwdg_enabled u8 + fw_version[8] +
 *   heap_free u32 + heap_min u32 + stack_canrx u32 + stack_usbrx u32 +
 *   uptime_ms u32 [+crc16]，固定 32/34 字节，见 docs/06 §3.16。
 *   fw_version 为 ASCII，NUL 填充，不保证以 NUL 结尾。
 *   reset_cause 是 RCC_CSR 复位标志的位掩码（SLCAN_BIN_RESET_CAUSE_*）；
 *   stack_canrx/stack_usbrx 是 osThreadGetStackSpace() 的剩余字节数。
 *
 * 0x0B UART 透传统计查询（主机 -> 设备）：0x55 0x0B [+crc16]，无负载。
 * 0x8B UART 透传统计响应（设备 -> 主机）：0x55 0x8B +
 *   baud u32 + rx_drop u32 + tx_drop u32 + uart_errors u32 +
 *   bridge_defer u32 + bridge_drop u32 +
 *   rx_available u16 + tx_free u16 + rx_ring_size u16 + tx_ring_size u16 +
 *   flow_control u8 + reserved[3] [+crc16]，固定 38/40 字节，见 docs/06 §3.17。
 *   rx_drop 是 UART->USB 方向 RX 环满时丢弃的字节数；tx_drop 是 USB->UART
 *   方向的 TX 环丢弃；uart_errors 是 ORE/FE/NE/PE 事件计数；
 *   bridge_defer/bridge_drop 是 CDC2 IN 忙重试与会话切换丢弃的块数；
 *   flow_control 位0=RTS/CTS（本板硬件无此引脚，恒 0）、位1=XON/XOFF
 *   （已通过 0x0C 开启时为 1）；reserved 必须为 0。
 *
 * 0x0C UART 流控配置（主机 -> 设备）：0x55 0x0C mode [+crc16]。
 * 0x8C UART 流控配置响应（设备 -> 主机）：0x55 0x8C mode [+crc16]。
 *   mode：0=关闭（默认，原始透传），1=XON/XOFF（消费外部 XOFF/XON，
 *   RX 环满前自动向外部发送 XOFF/XON）；固定 3/5 字节，见 docs/06 §3.18。
 *
 * flags 位定义：
 *   bit0 EXT   扩展 29 位 ID；0 表示标准 11 位 ID
 *   bit1 FD    CAN FD 帧
 *   bit2 BRS   数据段波特率切换（必须同时置 FD）
 *   bit3 RTR   远程帧（经典 CAN 专用；与 FD 互斥）
 *   bit4 ESI   错误状态指示（FD 专用）
 *   bit5 TS    TX 记录携带 timestamp（仅 0x01 批次有效）
 *   bit6..7    保留，必须为 0
 *
 * 设计约束：
 *   - RTR 帧只保留 dlc，不携带数据字节。
 *   - v1 不定义 CRC；v2 每条记录独立校验。USB/CDC 链路层 CRC 仍然存在，
 *     但 v2 把完整性检查提升到应用层。
 */

#define SLCAN_BIN_MAGIC 0x55U

#define SLCAN_BIN_PROTO_V1 1U
#define SLCAN_BIN_PROTO_V2 2U

#define SLCAN_BIN_CRC_LEN 2U

#define SLCAN_BIN_TYPE_ENTER 0x00U
#define SLCAN_BIN_TYPE_TX_BATCH 0x01U
#define SLCAN_BIN_TYPE_RX_REPORT 0x02U
#define SLCAN_BIN_TYPE_STATS_QUERY 0x03U
#define SLCAN_BIN_TYPE_AUTOBAUD 0x05U
#define SLCAN_BIN_TYPE_FILTER 0x06U
#define SLCAN_BIN_TYPE_ERR_EVENT 0x07U
#define SLCAN_BIN_TYPE_BUS_STATS_QUERY 0x08U
#define SLCAN_BIN_TYPE_TIMESYNC 0x09U
#define SLCAN_BIN_TYPE_DEVICE_INFO 0x0AU
#define SLCAN_BIN_TYPE_UART_STATS_QUERY 0x0BU
#define SLCAN_BIN_TYPE_UART_FLOW 0x0CU
#define SLCAN_BIN_TYPE_EXIT 0x7FU
#define SLCAN_BIN_TYPE_TX_DONE 0x82U
#define SLCAN_BIN_TYPE_STATS_RESPONSE 0x83U
#define SLCAN_BIN_TYPE_ERROR 0x84U
#define SLCAN_BIN_TYPE_AUTOBAUD_RESPONSE 0x85U
#define SLCAN_BIN_TYPE_FILTER_ACK 0x86U
#define SLCAN_BIN_TYPE_ERR_ACK 0x87U
#define SLCAN_BIN_TYPE_BUS_STATS_RESPONSE 0x88U
#define SLCAN_BIN_TYPE_TIMESYNC_RESPONSE 0x89U
#define SLCAN_BIN_TYPE_DEVICE_INFO_RESPONSE 0x8AU
#define SLCAN_BIN_TYPE_UART_STATS_RESPONSE 0x8BU
#define SLCAN_BIN_TYPE_UART_FLOW_RESPONSE 0x8CU

#define SLCAN_BIN_FLAG_EXT 0x01U
#define SLCAN_BIN_FLAG_FD 0x02U
#define SLCAN_BIN_FLAG_BRS 0x04U
#define SLCAN_BIN_FLAG_RTR 0x08U
#define SLCAN_BIN_FLAG_ESI 0x10U
#define SLCAN_BIN_FLAG_TS 0x20U
#define SLCAN_BIN_FLAG_RESERVED 0xC0U

#define SLCAN_BIN_MAX_DATA 64U

/*
 * 单批最多 4 条：v1 最坏线长 3 + 4*(6+4+64) = 299 B；v2 再加 2 B CRC。
 * 更大的写入由主机拆成多批。编解码数组本身约 4*76 B，集成时不要放在
 * 512 B 的 USB 任务栈上。
 */
#define SLCAN_BIN_MAX_BATCH 4U

/* 返回值：>= 0 为编码长度或解码记录数，< 0 为错误码 */
#define SLCAN_BIN_OK 0
#define SLCAN_BIN_ERR_ARG (-1)
#define SLCAN_BIN_ERR_MAGIC (-2)
#define SLCAN_BIN_ERR_TYPE (-3)
#define SLCAN_BIN_ERR_COUNT (-4)
#define SLCAN_BIN_ERR_TRUNCATED (-5)
#define SLCAN_BIN_ERR_FLAGS (-6)
#define SLCAN_BIN_ERR_ID (-7)
#define SLCAN_BIN_ERR_DLC (-8)
#define SLCAN_BIN_ERR_CAPACITY (-9)
#define SLCAN_BIN_ERR_TRAILING (-10)
#define SLCAN_BIN_ERR_CRC (-11)
#define SLCAN_BIN_ERR_PROTO (-12)

/*
 * 0x84 错误记录中的 u8 错误码。1..10 与上面的负错误码一一对应
 * （code = -rc）；11 是批量通路失步，12 是 v2 CRC 失败，14 是协议版本
 * 错误；13（BUS_ON）不对应编解码器返回值。
 */
#define SLCAN_BIN_ERRC_NONE 0U
#define SLCAN_BIN_ERRC_ARG 1U
#define SLCAN_BIN_ERRC_MAGIC 2U
#define SLCAN_BIN_ERRC_TYPE 3U
#define SLCAN_BIN_ERRC_COUNT 4U
#define SLCAN_BIN_ERRC_TRUNCATED 5U
#define SLCAN_BIN_ERRC_FLAGS 6U
#define SLCAN_BIN_ERRC_ID 7U
#define SLCAN_BIN_ERRC_DLC 8U
#define SLCAN_BIN_ERRC_CAPACITY 9U
#define SLCAN_BIN_ERRC_TRAILING 10U
#define SLCAN_BIN_ERRC_SYNC 11U   /* 批量状态机失步或半帧超时 */
#define SLCAN_BIN_ERRC_CRC 12U    /* v2 CRC 校验失败 */
#define SLCAN_BIN_ERRC_BUS_ON 13U /* 需要 OFF_BUS 的操作在 ON_BUS 下发 */
#define SLCAN_BIN_ERRC_PROTO 14U  /* 协议版本/版本化进入记录非法 */

/* 自动波特率候选表：索引与 SLCAN S 索引一致（0=10k .. 8=1M） */
#define SLCAN_BIN_AUTOBAUD_RATE_COUNT 9U
#define SLCAN_BIN_AUTOBAUD_RATE_NONE 0xFFU

extern const uint32_t slcan_bin_autobaud_rates[SLCAN_BIN_AUTOBAUD_RATE_COUNT];

typedef struct
{
    uint8_t flags;
    uint8_t dlc;               /* FDCAN DLC 码，不是字节数 */
    uint32_t id;
    uint32_t timestamp;        /* TX：仅 TS 位置位时编码；RX：总是编码 */
    uint8_t data[SLCAN_BIN_MAX_DATA];
} slcan_bin_frame_t;

typedef struct
{
    uint32_t tx_frames;
    uint32_t rx_frames;
    uint32_t rx_pool_drop;
    uint32_t rx_enqueue_drop;
    uint32_t rx_fifo_lost;
    uint32_t bus_off_count;
} slcan_bin_stats_t;

/* 0x82 TX 完成统计的负载：自上次上报以来的增量 */
typedef struct
{
    uint32_t completed;
    uint32_t dropped;
} slcan_bin_tx_done_t;

/* 0x05 / 0x85 自动波特率 */
typedef struct
{
    uint16_t timeout_ms;
} slcan_bin_autobaud_request_t;

typedef struct
{
    uint8_t rate_code;   /* 0..8，或 SLCAN_BIN_AUTOBAUD_RATE_NONE */
    uint16_t detected;   /* 选中速率上观察到的有效帧数（饱和到 u16） */
    uint16_t elapsed_ms; /* 整个扫描耗时 */
} slcan_bin_autobaud_response_t;

/* 0x06 / 0x86 过滤器 */
typedef struct
{
    uint16_t std_id;
    uint16_t std_mask;
    uint32_t ext_id;
    uint32_t ext_mask;
} slcan_bin_filter_t;

/*
 * 0x07 / 0x87 错误事件。
 * event 分类优先使用 PSR 的 LEC/DLEC（具体错误类型），无法分类时退回
 * PROTO_ARB / PROTO_DATA。timestamp 为设备毫秒（HAL_GetTick()）。
 */
#define SLCAN_BIN_ERR_EVT_PROTO_ARB 1U
#define SLCAN_BIN_ERR_EVT_PROTO_DATA 2U
#define SLCAN_BIN_ERR_EVT_STUFF 3U
#define SLCAN_BIN_ERR_EVT_FORM 4U
#define SLCAN_BIN_ERR_EVT_ACK 5U
#define SLCAN_BIN_ERR_EVT_BIT1 6U
#define SLCAN_BIN_ERR_EVT_BIT0 7U
#define SLCAN_BIN_ERR_EVT_CRC 8U
#define SLCAN_BIN_ERR_EVT_ERROR_WARNING 9U
#define SLCAN_BIN_ERR_EVT_ERROR_PASSIVE 10U
#define SLCAN_BIN_ERR_EVT_BUS_OFF 11U
#define SLCAN_BIN_ERR_EVT_RAM_ACCESS 12U
#define SLCAN_BIN_ERR_EVT_OTHER 13U
#define SLCAN_BIN_ERR_EVT_INIT_FAILURE 14U /* can_init/can_enable 初始化失败 */

/* 错误事件/总线统计中的 CAN 总线状态（不是通道 ON_BUS/OFF_BUS） */
#define SLCAN_BIN_BUS_STATE_ACTIVE 0U
#define SLCAN_BIN_BUS_STATE_WARNING 1U
#define SLCAN_BIN_BUS_STATE_PASSIVE 2U
#define SLCAN_BIN_BUS_STATE_OFF 3U
#define SLCAN_BIN_BUS_STATE_UNKNOWN 0xFFU

/* 新记录的 v1 线长（不含 v2 的 2 B CRC），供调用方分配静态缓冲。 */
#define SLCAN_BIN_ERR_EVENT_WIRE_LEN 10U
#define SLCAN_BIN_BUS_STATS_WIRE_LEN 62U
#define SLCAN_BIN_TIMESYNC_REQUEST_WIRE_LEN 6U
#define SLCAN_BIN_TIMESYNC_RESPONSE_WIRE_LEN 14U
#define SLCAN_BIN_DEVICE_INFO_WIRE_LEN 32U
#define SLCAN_BIN_UART_STATS_WIRE_LEN 38U
#define SLCAN_BIN_UART_FLOW_WIRE_LEN 3U

typedef struct
{
    uint8_t event;      /* SLCAN_BIN_ERR_EVT_* */
    uint8_t bus_state;  /* SLCAN_BIN_BUS_STATE_* */
    uint8_t tec;        /* Transmit Error Counter */
    uint8_t rec;        /* Receive Error Counter */
    uint32_t timestamp; /* 设备毫秒（HAL_GetTick()） */
} slcan_bin_error_event_t;

/*
 * 0x88 总线统计响应。所有 err_* 计数在 can_enable() 时清零；
 * err_warning / err_passive 统计状态变化中断（进入和离开均计），
 * err_proto_arb / err_proto_data 只统计无法由 LEC/DLEC 细分的协议错误。
 * err_drop 是错误事件队列或 USB TX 队列满导致的丢弃数。
 */
typedef struct
{
    uint8_t bus_state; /* SLCAN_BIN_BUS_STATE_*，通道关闭时为 UNKNOWN */
    uint8_t tec;
    uint8_t rec;
    uint8_t reserved;  /* 必须为 0 */
    uint32_t tx_frames;
    uint32_t rx_frames;
    uint32_t err_warning;
    uint32_t err_passive;
    uint32_t err_bus_off;
    uint32_t err_proto_arb;
    uint32_t err_proto_data;
    uint32_t err_ack;
    uint32_t err_crc;
    uint32_t err_stuff;
    uint32_t err_form;
    uint32_t err_bit;
    uint32_t err_other;
    uint32_t err_drop;
} slcan_bin_bus_stats_t;

/* 0x09 / 0x89 时间同步 */
typedef struct
{
    uint32_t host_ms; /* 0 表示主机不需要回显 */
} slcan_bin_timesync_request_t;

typedef struct
{
    uint32_t device_tick;   /* 扩展后的 FDCAN 硬件时间戳；OFF_BUS 时为 0 */
    uint32_t device_ms;     /* HAL_GetTick() */
    uint32_t host_ms_echo;  /* 回显请求中的 host_ms */
} slcan_bin_timesync_response_t;

/*
 * 0x8A reset_cause 位掩码。一个字节容纳 RCC_CSR 的全部复位标志；
 * 同时置位多个标志时按位保留，主机可显示全部原因。
 * 典型上电是 PIN|BOR，IWDG 复位通常只有 IWDG。
 */
#define SLCAN_BIN_RESET_CAUSE_PIN 0x01U         /* RCC_CSR_PINRSTF */
#define SLCAN_BIN_RESET_CAUSE_BOR 0x02U         /* RCC_CSR_BORRSTF */
#define SLCAN_BIN_RESET_CAUSE_SOFTWARE 0x04U    /* RCC_CSR_SFTRSTF */
#define SLCAN_BIN_RESET_CAUSE_IWDG 0x08U        /* RCC_CSR_IWDGRSTF */
#define SLCAN_BIN_RESET_CAUSE_WWDG 0x10U        /* RCC_CSR_WWDGRSTF */
#define SLCAN_BIN_RESET_CAUSE_LOW_POWER 0x20U   /* RCC_CSR_LPWRRSTF */
#define SLCAN_BIN_RESET_CAUSE_OPTION_BYTE 0x40U /* RCC_CSR_OBLRSTF */
#define SLCAN_BIN_RESET_CAUSE_UNKNOWN 0x80U     /* 无任何标志置位 */

/* 0x0A / 0x8A 设备信息。字段顺序即线格式顺序。 */
typedef struct
{
    uint8_t reset_cause;    /* SLCAN_BIN_RESET_CAUSE_* 位掩码 */
    uint8_t iwdg_enabled;   /* 1 = IWDG 已启动 */
    uint8_t fw_version[8];  /* ASCII，NUL 填充 */
    uint32_t heap_free;     /* xPortGetFreeHeapSize() */
    uint32_t heap_min;      /* xPortGetMinimumEverFreeHeapSize() */
    uint32_t stack_canrx;   /* canrxTask 剩余栈字节数 */
    uint32_t stack_usbrx;   /* usbrxTask 剩余栈字节数 */
    uint32_t uptime_ms;     /* HAL_GetTick() */
} slcan_bin_device_info_t;

/* 0x8B flow_control 位掩码；硬件 RTS/CTS 在现板上不可用，XON/XOFF 可配置。 */
#define SLCAN_BIN_UART_FLOW_HW 0x01U /* bit0 = RTS/CTS */
#define SLCAN_BIN_UART_FLOW_SW 0x02U /* bit1 = XON/XOFF */
#define SLCAN_BIN_UART_FLOW_RESERVED 0xFCU

/* 0x0C / 0x8C UART 流控模式值。 */
#define SLCAN_BIN_UART_FLOW_MODE_NONE 0U
#define SLCAN_BIN_UART_FLOW_MODE_XON_XOFF 1U

/* 0x0B / 0x8B UART 透传统计。字段顺序即线格式顺序。 */
typedef struct
{
    uint32_t baud;          /* 当前 USART1 波特率 */
    uint32_t rx_drop;       /* RX 环满丢弃字节数（UART->USB，未开启流控时） */
    uint32_t tx_drop;       /* TX 环满丢弃字节数（USB->UART） */
    uint32_t uart_errors;   /* ORE/FE/NE/PE 事件计数 */
    uint32_t bridge_defer;  /* CDC2 IN 忙时延后重试的块数 */
    uint32_t bridge_drop;   /* USB 会话切换丢弃的待重试块数 */
    uint16_t rx_available;  /* 当前 RX 环已用字节数 */
    uint16_t tx_free;       /* 当前 TX 环剩余字节数 */
    uint16_t rx_ring_size;  /* UART_RX_RING_SIZE */
    uint16_t tx_ring_size;  /* UART_TX_RING_SIZE */
    uint8_t flow_control;   /* SLCAN_BIN_UART_FLOW_* 位掩码 */
    uint8_t reserved[3];    /* 必须为 0 */
} slcan_bin_uart_stats_t;

/* CRC-16/CCITT-FALSE；data 为 NULL 或 len 为 0 时返回 init 值 0xFFFF。 */
uint16_t slcan_bin_crc16_ccitt_false(const uint8_t *data, size_t len);

/*
 * 进入/退出记录。proto 只接受 V1/V2；其它值返回 SLCAN_BIN_ERR_ARG。
 * encode_enter：v1 输出 0x55 0x00；v2 输出 6 字节（flags 当前保留）。
 * decode_enter：接受 legacy v1（2 B）、显式 v1（3 B）、v2（6 B），
 *              输出解析出的 proto 与 flags；v2 校验 CRC。
 */
int32_t slcan_bin_encode_enter(uint8_t *out, size_t out_cap, uint8_t proto,
                               uint8_t flags);
int32_t slcan_bin_decode_enter(const uint8_t *in, size_t in_len,
                               uint8_t *proto, uint8_t *flags);
int32_t slcan_bin_encode_exit(uint8_t *out, size_t out_cap, uint8_t proto);
int32_t slcan_bin_decode_exit(const uint8_t *in, size_t in_len, uint8_t proto);

/*
 * 编码一个完整的 TX 批次（0x55 0x01 count + N 条记录 [+crc16]）。
 * frames[i].data 只读取 payload 长度字节；RTR 帧不读取 data。
 * 返回编码总长度，容量不足返回 SLCAN_BIN_ERR_CAPACITY。
 */
int32_t slcan_bin_encode_tx_batch(uint8_t *out, size_t out_cap,
                                  const slcan_bin_frame_t *frames,
                                  uint8_t count, uint8_t proto);

/*
 * 解码一个 TX 批次。frames 由调用方提供，最多写入 max_frames 条。
 * 返回记录数；格式错误返回负错误码。输入长度必须恰好等于记录总长
 * （v2 包含末尾 2 字节 CRC）。v2 在结构校验通过后校验 CRC。
 */
int32_t slcan_bin_decode_tx_batch(const uint8_t *in, size_t in_len,
                                  slcan_bin_frame_t *frames,
                                  size_t max_frames, uint8_t proto);

/*
 * 编码一个完整的 RX 上报（count = 1）。timestamp 无条件写入。
 * flags 中的 TS 位在 RX 记录里非法。
 * 返回编码总长度，容量不足返回 SLCAN_BIN_ERR_CAPACITY。
 */
int32_t slcan_bin_encode_rx_record(uint8_t *out, size_t out_cap,
                                   const slcan_bin_frame_t *frame,
                                   uint8_t proto);

/*
 * 解码一个 RX 上报（支持 count > 1，便于未来批量上报）。
 * 返回记录数，错误码语义同 slcan_bin_decode_tx_batch。
 */
int32_t slcan_bin_decode_rx_report(const uint8_t *in, size_t in_len,
                                   slcan_bin_frame_t *frames,
                                   size_t max_frames, uint8_t proto);

/* 编码统计响应（0x55 0x83 + 6 个 u32 LE [+crc16]）。返回总长度或负错误码。 */
int32_t slcan_bin_encode_stats(uint8_t *out, size_t out_cap,
                               const slcan_bin_stats_t *stats, uint8_t proto);

/* 解码统计响应，要求输入长度恰好为 26（v1）/ 28（v2）字节。 */
int32_t slcan_bin_decode_stats_response(const uint8_t *in, size_t in_len,
                                        slcan_bin_stats_t *stats,
                                        uint8_t proto);

/* 编码/校验统计查询（0x55 0x03 [+crc16]）。 */
int32_t slcan_bin_encode_stats_request(uint8_t *out, size_t out_cap,
                                       uint8_t proto);
int32_t slcan_bin_decode_stats_request(const uint8_t *in, size_t in_len,
                                       uint8_t proto);

/* 编码 TX 完成统计（0x55 0x82 + 2 个 u32 LE [+crc16]）。 */
int32_t slcan_bin_encode_tx_done(uint8_t *out, size_t out_cap,
                                 const slcan_bin_tx_done_t *done,
                                 uint8_t proto);

/* 解码 TX 完成统计，要求长度恰好为 10（v1）/ 12（v2）字节。 */
int32_t slcan_bin_decode_tx_done(const uint8_t *in, size_t in_len,
                                 slcan_bin_tx_done_t *done, uint8_t proto);

/* 编码错误记录（0x55 0x84 code [+crc16]）。code 取 SLCAN_BIN_ERRC_*。 */
int32_t slcan_bin_encode_error(uint8_t *out, size_t out_cap, uint8_t code,
                               uint8_t proto);

/* 解码错误记录，要求长度恰好为 3（v1）/ 5（v2）字节。 */
int32_t slcan_bin_decode_error(const uint8_t *in, size_t in_len,
                               uint8_t *code, uint8_t proto);

/* 0x05 / 0x85 自动波特率记录的编解码。 */
int32_t slcan_bin_encode_autobaud_request(
    uint8_t *out, size_t out_cap, const slcan_bin_autobaud_request_t *request,
    uint8_t proto);
int32_t slcan_bin_decode_autobaud_request(
    const uint8_t *in, size_t in_len, slcan_bin_autobaud_request_t *request,
    uint8_t proto);
int32_t slcan_bin_encode_autobaud_response(
    uint8_t *out, size_t out_cap, const slcan_bin_autobaud_response_t *response,
    uint8_t proto);
int32_t slcan_bin_decode_autobaud_response(
    const uint8_t *in, size_t in_len, slcan_bin_autobaud_response_t *response,
    uint8_t proto);

/* 0x06 / 0x86 过滤器记录的编解码。 */
int32_t slcan_bin_encode_filter_request(uint8_t *out, size_t out_cap,
                                        const slcan_bin_filter_t *filter,
                                        uint8_t proto);
int32_t slcan_bin_decode_filter_request(const uint8_t *in, size_t in_len,
                                        slcan_bin_filter_t *filter,
                                        uint8_t proto);
int32_t slcan_bin_encode_filter_ack(uint8_t *out, size_t out_cap,
                                    const slcan_bin_filter_t *filter,
                                    uint8_t proto);
int32_t slcan_bin_decode_filter_ack(const uint8_t *in, size_t in_len,
                                    slcan_bin_filter_t *filter, uint8_t proto);

/*
 * 0x07 / 0x87 错误事件。编码长度 10（v1）/ 12（v2）。
 * 0x87 与 0x07 负载相同，只是方向不同（主机 -> 设备确认）。
 */
int32_t slcan_bin_encode_error_event(uint8_t *out, size_t out_cap,
                                     const slcan_bin_error_event_t *event,
                                     uint8_t proto);
int32_t slcan_bin_decode_error_event(const uint8_t *in, size_t in_len,
                                     slcan_bin_error_event_t *event,
                                     uint8_t proto);
int32_t slcan_bin_encode_error_ack(uint8_t *out, size_t out_cap,
                                   const slcan_bin_error_event_t *event,
                                   uint8_t proto);
int32_t slcan_bin_decode_error_ack(const uint8_t *in, size_t in_len,
                                   slcan_bin_error_event_t *event,
                                   uint8_t proto);

/* 0x08 总线统计查询：编码长度 2（v1）/ 4（v2）。 */
int32_t slcan_bin_encode_bus_stats_request(uint8_t *out, size_t out_cap,
                                           uint8_t proto);
int32_t slcan_bin_decode_bus_stats_request(const uint8_t *in, size_t in_len,
                                           uint8_t proto);

/* 0x88 总线统计响应：编码长度 62（v1）/ 64（v2）。 */
int32_t slcan_bin_encode_bus_stats(uint8_t *out, size_t out_cap,
                                   const slcan_bin_bus_stats_t *stats,
                                   uint8_t proto);
int32_t slcan_bin_decode_bus_stats(const uint8_t *in, size_t in_len,
                                   slcan_bin_bus_stats_t *stats,
                                   uint8_t proto);

/* 0x09 / 0x89 时间同步：请求 6/8 B，响应 14/16 B。 */
int32_t slcan_bin_encode_timesync_request(
    uint8_t *out, size_t out_cap, const slcan_bin_timesync_request_t *request,
    uint8_t proto);
int32_t slcan_bin_decode_timesync_request(
    const uint8_t *in, size_t in_len, slcan_bin_timesync_request_t *request,
    uint8_t proto);
int32_t slcan_bin_encode_timesync_response(
    uint8_t *out, size_t out_cap, const slcan_bin_timesync_response_t *response,
    uint8_t proto);
int32_t slcan_bin_decode_timesync_response(
    const uint8_t *in, size_t in_len, slcan_bin_timesync_response_t *response,
    uint8_t proto);

/* 0x0A 设备信息查询：编码长度 2（v1）/ 4（v2）。 */
int32_t slcan_bin_encode_device_info_request(uint8_t *out, size_t out_cap,
                                             uint8_t proto);
int32_t slcan_bin_decode_device_info_request(const uint8_t *in, size_t in_len,
                                             uint8_t proto);

/* 0x8A 设备信息响应：编码长度 32（v1）/ 34（v2）。 */
int32_t slcan_bin_encode_device_info(uint8_t *out, size_t out_cap,
                                     const slcan_bin_device_info_t *info,
                                     uint8_t proto);
int32_t slcan_bin_decode_device_info(const uint8_t *in, size_t in_len,
                                     slcan_bin_device_info_t *info,
                                     uint8_t proto);

/* 0x0B UART 透传统计查询：编码长度 2（v1）/ 4（v2）。 */
int32_t slcan_bin_encode_uart_stats_request(uint8_t *out, size_t out_cap,
                                             uint8_t proto);
int32_t slcan_bin_decode_uart_stats_request(const uint8_t *in, size_t in_len,
                                             uint8_t proto);

/* 0x8B UART 透传统计响应：编码长度 38（v1）/ 40（v2）。 */
int32_t slcan_bin_encode_uart_stats(uint8_t *out, size_t out_cap,
                                    const slcan_bin_uart_stats_t *stats,
                                    uint8_t proto);
int32_t slcan_bin_decode_uart_stats(const uint8_t *in, size_t in_len,
                                    slcan_bin_uart_stats_t *stats,
                                    uint8_t proto);

/* 0x0C / 0x8C UART 流控配置：编码长度 3（v1）/ 5（v2）。
 * mode 只接受 SLCAN_BIN_UART_FLOW_MODE_NONE / XON_XOFF。 */
int32_t slcan_bin_encode_uart_flow_request(uint8_t *out, size_t out_cap,
                                            uint8_t mode, uint8_t proto);
int32_t slcan_bin_encode_uart_flow_response(uint8_t *out, size_t out_cap,
                                             uint8_t mode, uint8_t proto);
int32_t slcan_bin_decode_uart_flow_request(const uint8_t *in, size_t in_len,
                                            uint8_t *mode, uint8_t proto);
int32_t slcan_bin_decode_uart_flow_response(const uint8_t *in, size_t in_len,
                                             uint8_t *mode, uint8_t proto);

/*
 * 复位原因映射（纯逻辑，host 可测）。
 * slcan_bin_reset_cause_primary() 按 IWDG > WWDG > 软件 > 低功耗 > BOR >
 * PIN > 选项字节 > UNKNOWN 的优先级返回单个 SLCAN_BIN_RESET_CAUSE_* 位；
 * 掩码为 0 返回 UNKNOWN。slcan_bin_reset_cause_name() 用于显示：
 * 单一位返回具体名称，多个位返回 "multiple"，0 返回 "unknown"。
 */
uint8_t slcan_bin_reset_cause_primary(uint8_t cause_mask);
const char *slcan_bin_reset_cause_name(uint8_t cause_mask);

/*
 * 自动波特率候选选择：返回第一个 detected[i] != 0 的索引；
 * 全部为 0 返回 -1；参数非法（NULL / count 为 0 / count 超过候选表）
 * 也返回 -1。该函数是纯逻辑，host 可测。
 */
int32_t slcan_bin_autobaud_choose(const uint16_t *detected, size_t count);

/* 把编解码器负错误码转换为 0x84 记录中的 u8 错误码；无法映射返回 0。 */
uint8_t slcan_bin_error_code(int32_t rc);

/*
 * 把 FDCAN 16 位硬件时间戳扩展为 u32。
 *
 * ts/now 是 16 位计数器值（ts 为帧起始采样值，now 为 ISR 读取值）；
 * epoch 是软件维护的“已处理回绕次数”；wrap_pending 表示读取时
 * FDCAN IR.TSW 仍处于置位状态（本次回绕尚未进入 epoch）。HAL 的 IRQ
 * handler 先处理 RX FIFO0、后处理 TSW，因此必须区分这两种情况：
 *   - wrap_pending 且 ts <= now：帧在本次回绕之后采样 -> epoch + 1；
 *   - wrap_pending 且 ts >  now：帧在本次回绕之前采样 -> 当前 epoch；
 *   - 无 pending 且 ts > now：回绕已计入 epoch，帧来自上一周期 -> epoch - 1。
 * 该逻辑假设帧采样到 ISR 服务之间最多跨过一次 16 位回绕；多次回绕无法
 * 仅凭 16 位值区分，详见 docs/06 §6。
 */
uint32_t slcan_bin_extend_timestamp(uint16_t ts, uint16_t now,
                                    uint32_t epoch, int wrap_pending);

/*
 * 由 flags/dlc 计算数据字节数（不含 flags/dlc/id/timestamp）。
 * 非法组合返回负错误码；RTR 帧返回 0。
 */
int32_t slcan_bin_payload_len(uint8_t flags, uint8_t dlc);

#ifdef __cplusplus
}
#endif

#endif /* _SLCAN_BIN_H */
