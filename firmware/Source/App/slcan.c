//
// slcan: Parse incoming and generate outgoing slcan messages
//

#include "slcan.h"

#include <string.h>
#include "juxi_brand.h"
#include "can.h"
#include "error.h"
#include "usbd_cdc_if.h"

// Private variables
// [Phase 9] 版本字符串由 App/juxi_brand.h 统一选择：
//   compat -> "WeAct Studio V1.0.0.0\r"（cangaroo 兼容）
//   product -> "Juxi USB2CANFD V1.0.0\r"
char *fw_id = JUXI_VERSION_STRING;

// Private methods
static uint32_t __std_dlc_code_to_hal_dlc_code(uint8_t dlc_code);
static uint8_t __hal_dlc_code_to_std_dlc_code(uint32_t hal_dlc_code);

static uint8_t is_enhance_mode_on = 0;

// [Phase 8] ASCII 十六进制转换查表。两张表都是 const，链接后位于 Flash
// (.rodata)，不占 RAM。非法字符在 slcan_hex_nibble_table[] 中为
// SLCAN_HEX_INVALID (0xFF)，定义见 slcan.h。
const uint8_t slcan_hex_nibble_table[256] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
};

const uint8_t slcan_hex_digit_table[16] = {
    '0', '1', '2', '3', '4', '5', '6', '7',
    '8', '9', 'A', 'B', 'C', 'D', 'E', 'F',
};

// [Phase 6] 'E' 响应缓冲改为静态：slcan_parse_str() 只在 usbrxTask 上下文
// 调用，512 B 栈上不再需要 64 B 局部数组（-fstack-usage 原帧 104 B）。
static char slcan_errstr[64];
// [Phase 7] V 正常路径保持原字符串（cangaroo 兼容）；只有错误寄存器非 0
// 时才追加 " ERR=xxxxxxxx"，让初始化/HAL 失败在 V 响应中可见。
static char slcan_version[48];

// [Phase 8] 上游 FIXME “Pressing enter repeats the previous TX” 经 host
// 字节流回归（tests/host/slcan_ascii_test.c）确认不成立：单独的 CR 只会
// 被当作下一行的行首字节，不会重发上一帧。Phase 8 同时修复了真正的问题：
// 空闲状态下的 CR/LF 现在被忽略（见 usbd_cdc_if.c），空行不再污染下一条命令。
void slcan_init(void)
{
	is_enhance_mode_on = 0;
	can_disable();
}

uint8_t slcan_is_enhance_mode(void)
{
	return is_enhance_mode_on;
}

// [Phase 23] USB 会话复位（CDC_DeInit）时恢复默认 ASCII/H0 模式：热插拔
// 后的新主机不应继承上一次会话的 H1 增强模式，否则纯 ASCII 主机收到的
// 将是二进制帧。只由 usbrxTask 在任务上下文调用。
void slcan_reset_enhance_mode(void)
{
	is_enhance_mode_on = 0;
}

// Parse an incoming CAN frame into an outgoing slcan message
int32_t slcan_parse_frame(uint8_t *buf, FDCAN_RxHeaderTypeDef *frame_header, uint8_t *frame_data)
{
	if(is_enhance_mode_on)
	{
		return slcan_eh_parse_frame(buf, frame_header, frame_data);
	}

	// Clear buffer
	for (uint8_t j = 0; j < SLCAN_MTU; j++)
		buf[j] = '\0';

	// Start building the slcan message string at idx 0 in buf[]
	int32_t msg_idx = 0;

	// Handle classic CAN frames
	if (frame_header->FDFormat == FDCAN_CLASSIC_CAN)
	{
		// Add character for frame type
		if (frame_header->RxFrameType == FDCAN_DATA_FRAME)
		{
			buf[msg_idx] = 't';
		}
		else if (frame_header->RxFrameType == FDCAN_REMOTE_FRAME)
		{
			buf[msg_idx] = 'r';
		}
	}
	// Handle FD CAN frames
	else
	{
		// FD doesn't support remote frames so this must be a data frame

		// Frame with BRS enabled
		if (frame_header->BitRateSwitch == FDCAN_BRS_ON)
		{
			buf[msg_idx] = 'b';
		}
		// Frame with BRS disabled
		else
		{
			buf[msg_idx] = 'd';
		}
	}

	// Assume standard identifier
	uint8_t id_len = SLCAN_STD_ID_LEN;
	uint32_t tmp = frame_header->Identifier;

	// Check if extended
	if (frame_header->IdType == FDCAN_EXTENDED_ID)
	{
		// Convert first char to upper case for extended frame
		buf[msg_idx] -= 32;
		id_len = SLCAN_EXT_ID_LEN;
		tmp = frame_header->Identifier;
	}
	msg_idx++;

	// Add identifier to buffer
	// [Phase 8] 直接查表写 ASCII，不再先写 nibble 再整段转换。输出与旧
	// 实现逐字节一致；单遍写入同时消除了第二次遍历。
	for (uint8_t j = id_len; j > 0; j--)
	{
		buf[msg_idx++] =
		    slcan_hex_digit_table[(tmp >> ((j - 1U) * 4U)) & 0x0FU];
	}

	// Add DLC to buffer
	// [Phase 22] Classic DLC 9..15 is normalized to 8 data bytes; see
	// slcan_normalize_rx_dlc().
	uint32_t dlc_code = slcan_normalize_rx_dlc(frame_header->FDFormat,
	                                           frame_header->DataLength);
	buf[msg_idx++] =
	    slcan_hex_digit_table[__hal_dlc_code_to_std_dlc_code(
	                              dlc_code) & 0x0FU];
	int8_t bytes = hal_dlc_code_to_bytes(dlc_code);

	// Check bytes value
	if (bytes < 0)
		return -1;
	if (bytes > 64)
		return -1;

	// Add data bytes
	if(frame_header->RxFrameType != FDCAN_REMOTE_FRAME)
	{
		for (uint8_t j = 0; j < bytes; j++)
		{
			buf[msg_idx++] = slcan_hex_digit_table[(frame_data[j] >> 4) & 0x0FU];
			buf[msg_idx++] = slcan_hex_digit_table[frame_data[j] & 0x0FU];
		}
	}

	// Add CR for slcan EOL
	buf[msg_idx++] = '\r';

	// Return string length
	return msg_idx;
}

// Parse an incoming slcan command from the USB CDC port
int32_t slcan_parse_str(uint8_t *buf, uint8_t len)
{
	int32_t return_value = SLCAN_WAIT;

	// Start parsing at second byte (skip command byte)
	uint8_t parse_loc = 1;
	uint8_t id_len;

	can_tx_msg_t *tx_msg;

	// [FIX-P1-POOL] 'O'/'C' 会调用 can_enable()/can_disable()。can_disable()
	// 现在只暂停 TX 任务并清空队列，不再删除/重建消息池；但这两条命令
	// 不使用 tx_msg，提前返回仍然更简单。返回值与原 switch 分支一致：
	// 只有 len == 1 时成功。
	if (buf[0] == 'O' || buf[0] == 'C')
	{
		if (len != 1)
			return SLCAN_ERROR;

		if (buf[0] == 'O')
		{
			// [Phase 7] can_enable() 现在返回失败；初始化失败时回 BEL，
			// 不再让主机误以为通道已打开。
			if (can_enable() != 0)
				return SLCAN_ERROR;
		}
		else
		{
			can_disable();
		}

		return SLCAN_OK;
	}

	// Convert from ASCII (2nd character to end)
	// [Phase 8] 256 B 查表代替逐字节分支：0xFF 表示非法字符，行为与旧
	// 实现一致（任何非 0-9/A-F/a-f 的字节都返回 SLCAN_ERROR）。
	for (uint8_t i = 1; i < len; i++)
	{
		uint8_t nibble = slcan_hex_nibble_table[buf[i]];
		if (nibble == SLCAN_HEX_INVALID)
			return SLCAN_ERROR;
		buf[i] = nibble;
	}

	// [Phase 22] 只有真正的帧命令才占用 CAN TX 池块。V/E/S/Y/M/A/H/f/F/X
	// 在 TX 池耗尽（16 条在途帧）或 can_init() 建池失败时仍须可用——诊断
	// 初始化失败本身依赖 V/E；旧实现对所有命令先分配，池空时回 BEL。
	uint8_t is_frame_cmd = 0U;
	switch (buf[0])
	{
	case 't':
	case 'T':
	case 'r':
	case 'R':
	case 'd':
	case 'D':
	case 'b':
	case 'B':
		is_frame_cmd = 1U;
		break;
	default:
		break;
	}

	tx_msg = NULL;
	if (is_frame_cmd != 0U)
	{
		tx_msg = (can_tx_msg_t *)osMemoryPoolAlloc(can_tx_msg_MemPool, 0U);
		if(tx_msg == NULL)
			return SLCAN_ERROR;

		tx_msg->header.TxFrameType = FDCAN_DATA_FRAME;
		tx_msg->header.FDFormat = FDCAN_CLASSIC_CAN;
		tx_msg->header.IdType = FDCAN_STANDARD_ID;
		tx_msg->header.BitRateSwitch = FDCAN_BRS_OFF;
		tx_msg->header.ErrorStateIndicator = FDCAN_ESI_ACTIVE;
		tx_msg->header.TxEventFifoControl = FDCAN_NO_TX_EVENTS;
		tx_msg->header.MessageMarker = 0;
		memset(tx_msg->data, 0x00, sizeof(tx_msg->data));
	}

	// Handle each incoming command
	switch (buf[0])
	{
	// 'O'/'C'（开/关通道）已在上方提前处理：它们会删除并重建内存池，不能持有 tx_msg

	// Set nominal bitrate
	case 'S':
	{
		// [Phase 19] F-10: 所有 S 形式（短码/5 字符/7 字符）都要求 OFF_BUS。
		// 旧实现只在长格式依赖 can_set_bitrate2/3() 的返回值；短码调用的是
		// void setter，ON_BUS 时静默忽略却仍回 '\r'，主机误以为配置成功。
		// 在命令层统一拒绝，响应与长格式一致（BEL），且不触碰配置。
		if (can_is_enable() != OFF_BUS)
		{
			return_value = SLCAN_ERROR;
		}
		else if (len == 2)
		{
			// Check for valid bitrate
			if (buf[1] >= CAN_BITRATE_INVALID)
			{
				return_value = SLCAN_ERROR;
			}
			else
			{
				can_set_bitrate((enum can_bitrate)buf[1]);
				return_value = SLCAN_OK;
			}
		}
		else if (len == 5)
		{
			uint8_t seg1, seg2;
			seg1 = buf[1] << 4 | buf[2];
			seg2 = buf[3] << 4 | buf[4];
			return_value = can_set_bitrate2(seg1, seg2);
		}
		else if (len == 7)
		{
			uint8_t div, seg1, seg2;
			div = buf[1] << 4 | buf[2];
			seg1 = buf[3] << 4 | buf[4];
			seg2 = buf[5] << 4 | buf[6];
			return_value = can_set_bitrate3(div, seg1, seg2);
		}
		else
		{
			return_value = SLCAN_ERROR;
		}
	}
	break;

	// Set data bitrate
	case 'Y':
	{
		// [Phase 19] F-10: 与 'S' 同理，Y1..Y5 及 5/7 字符形式都要求
		// OFF_BUS；旧实现短码在 ON_BUS 下回 '\r' 但配置未变。
		if (can_is_enable() != OFF_BUS)
		{
			return_value = SLCAN_ERROR;
		}
		else if (len == 2)
		{
			// [Phase 8] 合法码只有 Y1..Y5。旧实现只检查上界，Y0 会落入
			// can_set_data_bitrate() 的 default 分支被当成 5M；现在下界也
			// 拒绝，非法码回 SLCAN_ERROR 且不改变当前配置。
			if ((buf[1] < CAN_DATA_BITRATE_1M) ||
			    (buf[1] >= CAN_DATA_BITRATE_INVALID))
			{
				return_value = SLCAN_ERROR;
			}
			else
			{
				can_set_data_bitrate((enum can_data_bitrate)buf[1]);
				return_value = SLCAN_OK;
			}
		}
		else if (len == 5)
		{
			uint8_t seg1, seg2;
			seg1 = buf[1] << 4 | buf[2];
			seg2 = buf[3] << 4 | buf[4];
			return_value = can_set_data_bitrate2(seg1, seg2);
		}
		else if (len == 7)
		{
			uint8_t div, seg1, seg2;
			div = buf[1] << 4 | buf[2];
			seg1 = buf[3] << 4 | buf[4];
			seg2 = buf[5] << 4 | buf[6];
			return_value = can_set_data_bitrate3(div, seg1, seg2);
		}
		else
		{
			return_value = SLCAN_ERROR;
		}
	}
	break;

	// NOTE(weact-ext): M0/M1 选择 normal/silent 模式。命令本身是 LAWICEL
	// SLCAN 标准命令；本固件只允许 OFF_BUS 下设置，非法参数回 BEL。
	case 'M':
	{
		if (len == 2 && (can_is_enable() == OFF_BUS))
		{
			return_value = SLCAN_OK;
			// Set mode command
			if (buf[1] == 1)
			{
				// Mode 1: silent
				can_set_silent(1);
			}
			else if (buf[1] == 0)
			{
				// Default to normal mode
				can_set_silent(0);
			}
			else
			{
				return_value = SLCAN_ERROR;
			}
		}
		else
		{
			return_value = SLCAN_ERROR;
		}
	}
	break;

	// NOTE(weact-ext): A0/A1 开关自动重传。命令本身是 LAWICEL SLCAN 标准
	// 命令；本固件默认 DISABLE（can.c: can_autoretransmit），只允许 OFF_BUS。
	case 'A':
	{
		if (len == 2 && (can_is_enable() == OFF_BUS))
		{
			return_value = SLCAN_OK;
			// Set autoretry command
			if (buf[1] == 1)
			{
				// Mode 1: autoretry enabled
				// [Phase 8] 设备上电默认是 DISABLE（can.c 的
				// can_autoretransmit 初值），不是注释旧文所说的 default。
				can_set_autoretransmit(ENABLE);
			}
			else if (buf[1] == 0)
			{
				// Mode 0: autoretry disabled
				can_set_autoretransmit(DISABLE);
			}
			else
			{
				return_value = SLCAN_ERROR;
			}
		}
		else
		{
			return_value = SLCAN_ERROR;
		}
	}
	break;

	// Enhance mode toggle
	case 'H':
	{
		if (len == 2)
		{
			return_value = SLCAN_OK;
			// Set enhance mode command
			if (buf[1] == 1)
			{
				// enhance mode enabled
				is_enhance_mode_on = 1;
			}
			else if (buf[1] == 0)
			{
				// enhance mode disabled (default)
				is_enhance_mode_on = 0;
			}
			else
			{
				return_value = SLCAN_ERROR;
			}
		}
		else
		{
			return_value = SLCAN_ERROR;
		}
	}
	break;

	case 'f':
	{
		if (len == 7 && (can_is_enable() == OFF_BUS))
		{
			// Set standard ID filter
			uint16_t std_id = 0, std_mask = 0;
			id_len = 3;
			while (parse_loc <= id_len)
			{
				std_mask <<= 4;
				std_mask |= buf[parse_loc+3];
				std_id <<= 4;
				std_id |= buf[parse_loc++];
			}
			// [Phase 6] 与二进制 0x06 过滤器记录保持一致的范围检查。
			if ((std_id > 0x7FFU) || (std_mask > 0x7FFU))
			{
				return_value = SLCAN_ERROR;
			}
			else
			{
				can_set_std_filter(std_id, std_mask);
				return_value = SLCAN_OK;
			}
		}
		else
		{
			return_value = SLCAN_ERROR;
		}
	}
	break;

	case 'F':
	{
		if (len == 17 && (can_is_enable() == OFF_BUS))
		{
			// Set extended ID filter
			uint32_t ext_id = 0, ext_mask = 0;
			id_len = 8;
			while (parse_loc <= id_len)
			{
				ext_mask <<= 4;
				ext_mask |= buf[parse_loc+8];
				ext_id <<= 4;
				ext_id |= buf[parse_loc++];
			}
			// [Phase 6] 与二进制 0x06 过滤器记录保持一致的范围检查。
			if ((ext_id > 0x1FFFFFFFU) || (ext_mask > 0x1FFFFFFFU))
			{
				return_value = SLCAN_ERROR;
			}
			else
			{
				can_set_ext_filter(ext_id, ext_mask);
				return_value = SLCAN_OK;
			}
		}
		else
		{
			return_value = SLCAN_ERROR;
		}
	}
	break;

	// NOTE(weact-ext): V 是 LAWICEL SLCAN 版本查询；WeAct 扩展为错误寄存器
	// 非 0 时在版本串后追加 " ERR=xxxxxxxx"。
	case 'V':
	{
		if (len == 1)
		{
			// Report firmware version and remote
			if (error_reg() == 0U)
			{
				cdc_transmit_ex((uint8_t *)fw_id, strlen(fw_id),
				                USB_TX_REASON_CMD_RESP);
			}
			else
			{
				snprintf(slcan_version, sizeof(slcan_version),
				         "%s ERR=%08X\r", JUXI_VERSION_TEXT,
				         (unsigned int)error_reg());
				cdc_transmit_ex((uint8_t *)slcan_version,
				                strlen(slcan_version),
				                USB_TX_REASON_CMD_RESP);
			}
			return_value = SLCAN_OK_NOT_RESPONSE;
		}
		else
		{
			return_value = SLCAN_ERROR;
		}
	}
	break;

	// NOTE(weact-ext): E 是厂商扩展（CANable 风格错误寄存器查询，不是
	// 清除）。[Phase 19] F-16: 响应补 CR，与 SLCAN 行协议及其它命令一致，
	// 避免按行解析的主机等待超时；文本/十六进制内容不变。
	case 'E':
	{
		if (len == 1)
		{
			// Report error register
			memset(slcan_errstr, 0, sizeof(slcan_errstr));
			snprintf(slcan_errstr, sizeof(slcan_errstr),
			         "CANable Error Register: %X\r",
			         (unsigned int)error_reg());
			cdc_transmit_ex((uint8_t *)slcan_errstr, strlen(slcan_errstr),
			                USB_TX_REASON_CMD_RESP);
			return_value = SLCAN_OK_NOT_RESPONSE;
		}
		else
		{
			return_value = SLCAN_ERROR;
		}
	}
	break;

	// Firmware update
	case 'X':
	{
		// NOTE(weact-ext): X（DFU 触发）未实现，恒回 BEL；上游注释代码已
		// 删除，避免与已移除的 is_need_to_update 变量一起过时。
		return_value = SLCAN_ERROR;
	}
	break;

	// Transmit data frame (Standard ID)
	case 't':
	{
		tx_msg->header.IdType = FDCAN_STANDARD_ID;
	}
	break;

	// Transmit data frame (Extended ID)
	case 'T':
	{
		tx_msg->header.IdType = FDCAN_EXTENDED_ID;
	}
	break;

	// Transmit remote frame (Standard ID)
	case 'r':
	{
		tx_msg->header.IdType = FDCAN_STANDARD_ID;
		tx_msg->header.TxFrameType = FDCAN_REMOTE_FRAME;
	}
	break;

	// Transmit remote frame (Extended ID)
	case 'R':
	{
		tx_msg->header.IdType = FDCAN_EXTENDED_ID;
		tx_msg->header.TxFrameType = FDCAN_REMOTE_FRAME;
	}
	break;

	// Transmit CAN FD standard ID (no BRS)
	case 'd':
	{
		tx_msg->header.FDFormat = FDCAN_FD_CAN;
		tx_msg->header.IdType = FDCAN_STANDARD_ID;
		tx_msg->header.BitRateSwitch = FDCAN_BRS_OFF;
	}
	break;

	// Transmit CAN FD extended ID (no BRS)
	case 'D':
	{
		tx_msg->header.FDFormat = FDCAN_FD_CAN;
		tx_msg->header.IdType = FDCAN_EXTENDED_ID;
		tx_msg->header.BitRateSwitch = FDCAN_BRS_OFF;
	}
	break;

	// CANFD standard id transmit - with BRS
	case 'b':
	{
		tx_msg->header.FDFormat = FDCAN_FD_CAN;
		tx_msg->header.IdType = FDCAN_STANDARD_ID;
		tx_msg->header.BitRateSwitch = FDCAN_BRS_ON;
	}
	break;

	// CANFD extended id transmit - with BRS
	case 'B':
	{
		tx_msg->header.FDFormat = FDCAN_FD_CAN;
		tx_msg->header.IdType = FDCAN_EXTENDED_ID;
		tx_msg->header.BitRateSwitch = FDCAN_BRS_ON;
	}
	break;

	// Invalid command
	default:
	{
		return_value = SLCAN_ERROR;
	}
	break;
	}

	// if need return
	if (return_value != SLCAN_WAIT)
	{
	return_now:
		if (tx_msg != NULL)
			osMemoryPoolFree(can_tx_msg_MemPool, tx_msg);
		return return_value;
	}
	// if can disable
	else if (can_is_enable() == OFF_BUS)
	{
		osMemoryPoolFree(can_tx_msg_MemPool, tx_msg);
		return SLCAN_ERROR;
	}

	// Zero out identifier
	tx_msg->header.Identifier = 0;

	// Update length if message is extended ID
	if (tx_msg->header.IdType == FDCAN_EXTENDED_ID)
		id_len = SLCAN_EXT_ID_LEN;
	else
		// standard ID
		id_len = SLCAN_STD_ID_LEN;

	// [Phase 6] 先检查逻辑长度（命令 + ID + DLC），避免短行时读取
	// data[] 尾部未初始化字节；缓冲区本身是 SLCAN_MTU，不会越界，
	// 但提前拒绝更明确。
	if (len < (uint8_t)(1U + id_len + 1U))
	{
		return_value = SLCAN_ERROR;
		goto return_now;
	}

	// Iterate through ID bytes
	while (parse_loc <= id_len)
	{
		tx_msg->header.Identifier <<= 4;
		tx_msg->header.Identifier |= buf[parse_loc++];
	}

	// [Phase 6] ASCII 路径也校验 11/29 位 ID 范围：超范围 ID 会被 FDCAN
	// 硬件字段截断，导致主机以为发了 A、总线上却是 B。
	if (((tx_msg->header.IdType == FDCAN_STANDARD_ID) &&
	     (tx_msg->header.Identifier > 0x7FFU)) ||
	    ((tx_msg->header.IdType == FDCAN_EXTENDED_ID) &&
	     (tx_msg->header.Identifier > 0x1FFFFFFFU)))
	{
		return_value = SLCAN_ERROR;
		goto return_now;
	}

	// Attempt to parse DLC and check sanity
	uint8_t dlc_code_raw = buf[parse_loc++];

	// If dlc is too long for an FD frame
	if (tx_msg->header.FDFormat == FDCAN_FD_CAN && dlc_code_raw > 0xF)
	{
		return_value = SLCAN_ERROR;
		goto return_now;
	}
	if (tx_msg->header.FDFormat == FDCAN_CLASSIC_CAN && dlc_code_raw > 0x8)
	{
		return_value = SLCAN_ERROR;
		goto return_now;
	}

	// Set TX frame DLC according to HAL
	tx_msg->header.DataLength = __std_dlc_code_to_hal_dlc_code(dlc_code_raw);

	// Calculate number of bytes we expect in the message
	int8_t bytes_in_msg = hal_dlc_code_to_bytes(tx_msg->header.DataLength);

	if ((bytes_in_msg < 0) || (bytes_in_msg > 64))
	{
		return_value = SLCAN_ERROR;
		goto return_now;
	}

	// Check if len != command + id + length + bytes_in_msg
	uint8_t tx_msg_len = 1 + id_len + 1 + (tx_msg->header.TxFrameType == FDCAN_REMOTE_FRAME? 0 : (bytes_in_msg << 1));

	if (tx_msg_len != len)
	{
		return_value = SLCAN_ERROR;
		goto return_now;
	}

	// Parse data
	// [Phase 8] 上一段的 tx_msg_len != len 检查已经保证安全：进入本循环时
	// parse_loc = 1 + id_len + 1，循环读取 [parse_loc, parse_loc+1] 并后移 2，
	// 共 bytes_in_msg 次，最后一次访问 buf[(1 + id_len + 1 + 2*bytes_in_msg) - 1]
	// = buf[len - 1]；而 len 由 usbrxTask 限制在 SLCAN_MTU 以内。
	if(tx_msg->header.TxFrameType != FDCAN_REMOTE_FRAME)
	{
		for (uint8_t i = 0; i < bytes_in_msg; i++)
		{
			tx_msg->data[i] = (buf[parse_loc] << 4) + buf[parse_loc + 1];
			parse_loc += 2;
		}
	}

	// Transmit the message.
	// [Phase 3] can_tx() 接管 tx_msg：成功入队由 cantxTask 释放，失败由
	// can_tx() 内部释放。这里不能再 osMemoryPoolFree()，否则双重释放。
	return_value = can_tx(tx_msg);

	return return_value;
}

int32_t slcan_eh_parse_frame(uint8_t *buf, FDCAN_RxHeaderTypeDef *frame_header, uint8_t *frame_data)
{
	int32_t msg_len = 0;

	slcan_eh_msg_t *msg = (slcan_eh_msg_t *)buf;

	// Handle classic CAN frames
	if (frame_header->FDFormat == FDCAN_CLASSIC_CAN)
	{
		// Add character for frame type
		if (frame_header->RxFrameType == FDCAN_DATA_FRAME)
		{
			msg->header = SLCAN_STD_HEADER + SLCAN_EH_START;
		}
		else if (frame_header->RxFrameType == FDCAN_REMOTE_FRAME)
		{
			msg->header = SLCAN_STD_REMOTE_HEADER + SLCAN_EH_START;
		}
	}
	// Handle FD CAN frames
	else
	{
		// FD doesn't support remote frames so this must be a data frame

		// Frame with BRS enabled
		if (frame_header->BitRateSwitch == FDCAN_BRS_ON)
		{
			msg->header = SLCAN_STD_FDBRS_HEADER + SLCAN_EH_START;
		}
		// Frame with BRS disabled
		else
		{
			msg->header = SLCAN_STD_FD_HEADER + SLCAN_EH_START;
		}
	}

	// [Phase 22] Normalize classic DLC 9..15 to 8 bytes once for both the
	// DLC field and the data copy (see slcan_normalize_rx_dlc()).
	uint32_t dlc_code = slcan_normalize_rx_dlc(frame_header->FDFormat,
	                                           frame_header->DataLength);
	int8_t bytes = hal_dlc_code_to_bytes(dlc_code);
	if (bytes < 0)
		return -1;

	if (frame_header->IdType == FDCAN_EXTENDED_ID)
	{
		// Convert first char to upper case for extended frame
		msg->header -= 32;

		msg->frame.ext_frame.ext_id = frame_header->Identifier;
		msg->frame.ext_frame.dlc =
		    __hal_dlc_code_to_std_dlc_code(dlc_code);

		if (frame_header->RxFrameType != FDCAN_REMOTE_FRAME)
		{
			memcpy(msg->frame.ext_frame.data, frame_data, bytes);
			msg_len = SLCAN_EH_EXT_ID_LEN + 1 + bytes;
		}
		else
		{
			msg_len = SLCAN_EH_EXT_ID_LEN + 1;
		}

		msg->length = msg_len;
	}
	else
	{
		msg->frame.std_frame.std_id = frame_header->Identifier;
		msg->frame.std_frame.dlc =
		    __hal_dlc_code_to_std_dlc_code(dlc_code);

		if (frame_header->RxFrameType != FDCAN_REMOTE_FRAME)
		{
			memcpy(msg->frame.std_frame.data, frame_data, bytes);
			msg_len = SLCAN_EH_STD_ID_LEN + 1 + bytes;
		}
		else
		{
			msg_len = SLCAN_EH_STD_ID_LEN + 1;
		}

		msg->length = msg_len;
	}
	return msg_len + 2;
}

/* [Phase 28] Minimum H1 payload length for the header (ID + DLC). */
static uint8_t slcan_eh_min_length(uint8_t header)
{
	switch (header)
	{
	case SLCAN_EXT_HEADER + SLCAN_EH_START:
	case SLCAN_EXT_REMOTE_HEADER + SLCAN_EH_START:
	case SLCAN_EXT_FD_HEADER + SLCAN_EH_START:
	case SLCAN_EXT_FDBRS_HEADER + SLCAN_EH_START:
		return 5U; /* 4-byte ID + DLC */
	case SLCAN_STD_HEADER + SLCAN_EH_START:
	case SLCAN_STD_REMOTE_HEADER + SLCAN_EH_START:
	case SLCAN_STD_FD_HEADER + SLCAN_EH_START:
	case SLCAN_STD_FDBRS_HEADER + SLCAN_EH_START:
		return 3U; /* 2-byte ID + DLC */
	default:
		return 0U;
	}
}

int32_t slcan_eh_parse_str(uint8_t *buf)
{
	int32_t return_value = SLCAN_WAIT;

	uint8_t id_len = 0;
	uint8_t data_len = 0;
	uint8_t dlc = 0;
	uint8_t *data;
	can_tx_msg_t *tx_msg;

	slcan_eh_msg_t *msg = (slcan_eh_msg_t *)buf;
	uint8_t min_len = slcan_eh_min_length(msg->header);

	/* [Phase 28] Reject a short frame before the switch reads the union's
	 * ID/DLC fields; the H1 parser's calling contract is not enough. */
	if ((min_len == 0U) || (msg->length < min_len))
		return SLCAN_ERROR;

	if(can_is_enable() == OFF_BUS)
		return SLCAN_ERROR;
		
	tx_msg = (can_tx_msg_t *)osMemoryPoolAlloc(can_tx_msg_MemPool, 0U);
	if(tx_msg == NULL)
		return SLCAN_ERROR;

	tx_msg->header.TxFrameType = FDCAN_DATA_FRAME;
	tx_msg->header.FDFormat = FDCAN_CLASSIC_CAN;
	tx_msg->header.IdType = FDCAN_STANDARD_ID;
	tx_msg->header.BitRateSwitch = FDCAN_BRS_OFF;
	tx_msg->header.ErrorStateIndicator = FDCAN_ESI_ACTIVE;
	tx_msg->header.TxEventFifoControl = FDCAN_NO_TX_EVENTS;
	tx_msg->header.MessageMarker = 0;
	memset(tx_msg->data, 0x00, sizeof(tx_msg->data));

	switch (msg->header)
	{
	case SLCAN_STD_HEADER + SLCAN_EH_START:
		id_len = SLCAN_EH_STD_ID_LEN;
		tx_msg->header.Identifier = msg->frame.std_frame.std_id;
		dlc = msg->frame.std_frame.dlc;
		data = msg->frame.std_frame.data;
		data_len = msg->length - id_len - 1;
		break;
	case SLCAN_EXT_HEADER + SLCAN_EH_START:
		id_len = SLCAN_EH_EXT_ID_LEN;
		tx_msg->header.IdType = FDCAN_EXTENDED_ID;
		tx_msg->header.Identifier = msg->frame.ext_frame.ext_id;
		dlc = msg->frame.ext_frame.dlc;
		data = msg->frame.ext_frame.data;
		data_len = msg->length - id_len - 1;
		break;
	case SLCAN_STD_REMOTE_HEADER + SLCAN_EH_START:
		id_len = SLCAN_EH_STD_ID_LEN;
		tx_msg->header.Identifier = msg->frame.std_frame.std_id;
		tx_msg->header.TxFrameType = FDCAN_REMOTE_FRAME;
		dlc = msg->frame.std_frame.dlc;
		data = msg->frame.std_frame.data;
		data_len = 0;
		break;
	case SLCAN_EXT_REMOTE_HEADER + SLCAN_EH_START:
		id_len = SLCAN_EH_EXT_ID_LEN;
		tx_msg->header.IdType = FDCAN_EXTENDED_ID;
		tx_msg->header.Identifier = msg->frame.ext_frame.ext_id;
		tx_msg->header.TxFrameType = FDCAN_REMOTE_FRAME;
		dlc = msg->frame.ext_frame.dlc;
		data = msg->frame.ext_frame.data;
		data_len = 0;
		break;
	case SLCAN_STD_FD_HEADER + SLCAN_EH_START:
		id_len = SLCAN_EH_STD_ID_LEN;
		tx_msg->header.FDFormat = FDCAN_FD_CAN;
		tx_msg->header.Identifier = msg->frame.std_frame.std_id;
		dlc = msg->frame.std_frame.dlc;
		data = msg->frame.std_frame.data;
		data_len = msg->length - id_len - 1;
		break;
	case SLCAN_EXT_FD_HEADER + SLCAN_EH_START:
		id_len = SLCAN_EH_EXT_ID_LEN;
		tx_msg->header.FDFormat = FDCAN_FD_CAN;
		tx_msg->header.IdType = FDCAN_EXTENDED_ID;
		tx_msg->header.Identifier = msg->frame.ext_frame.ext_id;
		dlc = msg->frame.ext_frame.dlc;
		data = msg->frame.ext_frame.data;
		data_len = msg->length - id_len - 1;
		break;
	case SLCAN_STD_FDBRS_HEADER + SLCAN_EH_START:
		id_len = SLCAN_EH_STD_ID_LEN;
		tx_msg->header.FDFormat = FDCAN_FD_CAN;
		tx_msg->header.Identifier = msg->frame.std_frame.std_id;
		tx_msg->header.BitRateSwitch = FDCAN_BRS_ON;
		dlc = msg->frame.std_frame.dlc;
		data = msg->frame.std_frame.data;
		data_len = msg->length - id_len - 1;
		break;
	case SLCAN_EXT_FDBRS_HEADER + SLCAN_EH_START:
		id_len = SLCAN_EH_EXT_ID_LEN;
		tx_msg->header.FDFormat = FDCAN_FD_CAN;
		tx_msg->header.IdType = FDCAN_EXTENDED_ID;
		tx_msg->header.Identifier = msg->frame.ext_frame.ext_id;
		tx_msg->header.BitRateSwitch = FDCAN_BRS_ON;
		dlc = msg->frame.ext_frame.dlc;
		data = msg->frame.ext_frame.data;
		data_len = msg->length - id_len - 1;
		break;

	default:
		return_value = SLCAN_ERROR;
		break;
	}

	if (return_value != SLCAN_WAIT)
	{
	return_now:
		osMemoryPoolFree(can_tx_msg_MemPool, tx_msg);
		return return_value;
	}

	// [Phase 22] 长度字节必须至少覆盖 ID+DLC；远程帧还必须精确等于
	// ID+DLC。否则 union 中未接收的缓冲字节会被当作 ID/DLC 发到总线。
	if (msg->length < (uint8_t)(id_len + 1U))
	{
		return_value = SLCAN_ERROR;
		goto return_now;
	}
	if ((tx_msg->header.TxFrameType == FDCAN_REMOTE_FRAME) &&
	    (msg->length != (uint8_t)(id_len + 1U)))
	{
		return_value = SLCAN_ERROR;
		goto return_now;
	}

	// [Phase 6] 增强模式同样校验 11/29 位 ID 范围，避免硬件截断。
	if (((tx_msg->header.IdType == FDCAN_STANDARD_ID) &&
	     (tx_msg->header.Identifier > 0x7FFU)) ||
	    ((tx_msg->header.IdType == FDCAN_EXTENDED_ID) &&
	     (tx_msg->header.Identifier > 0x1FFFFFFFU)))
	{
		return_value = SLCAN_ERROR;
		goto return_now;
	}

	// Set TX frame DLC according to HAL
	tx_msg->header.DataLength = __std_dlc_code_to_hal_dlc_code(dlc);
	int8_t bytes_in_msg = hal_dlc_code_to_bytes(tx_msg->header.DataLength);

	if ((bytes_in_msg < 0))
	{
		return_value = SLCAN_ERROR;
		goto return_now;
	}

	// [Phase 22] 与 ASCII 路径一致：经典帧只允许 DLC 码 0..8。
	if ((tx_msg->header.FDFormat == FDCAN_CLASSIC_CAN) && (dlc > 0x8U))
	{
		return_value = SLCAN_ERROR;
		goto return_now;
	}

	// Set TX frame data
	if(tx_msg->header.TxFrameType != FDCAN_REMOTE_FRAME)
	{
		if(bytes_in_msg == data_len)
			memcpy(tx_msg->data, data, data_len);
		else
		{
			return_value = SLCAN_ERROR;
			goto return_now;
		}
	}

	// Transmit the message.
	// [Phase 3] 所有权同 slcan_parse_str()：can_tx() 负责成功/失败两条
	// 路径的最终释放，调用方不再释放 tx_msg。
	return_value = can_tx(tx_msg);

	return return_value;
}

// [Phase 8] DLC 映射查表。三张表都是 const，位于 Flash；索引前先做
// 0..15 越界保护。
//   hal_to_std / std_to_hal 在 STM32G4 HAL 中都是恒等映射（FDCAN_DLC_BYTES_n
//   == n），保留显式表是为了让映射可审查，并在越界时返回确定值。
//   hal_to_bytes 是真正的非线性映射（9..F -> 12/16/20/24/32/48/64）。
static const uint8_t dlc_hal_to_std[16] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
};
static const uint8_t dlc_std_to_hal[16] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
};
static const int8_t dlc_hal_to_bytes[16] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64,
};

// Convert a FDCAN_data_length_code to number of bytes in a message
int8_t hal_dlc_code_to_bytes(uint32_t hal_dlc_code)
{
	if (hal_dlc_code > 0x0FU)
		return -1;

	return dlc_hal_to_bytes[hal_dlc_code];
}

// [Phase 22] ISO 11898-1: classic CAN DLC codes 9..15 mean 8 data bytes.
// HAL_FDCAN_GetRxMessage() copies DLCtoBytes[] bytes for every frame format,
// so a classic frame with a reserved DLC code would otherwise expose the stale
// tail of the message RAM element. Normalize before ASCII/enhanced/binary
// encoding; FD frames keep their DLC code.
uint32_t slcan_normalize_rx_dlc(uint32_t fdf, uint32_t dlc)
{
	if ((fdf == FDCAN_CLASSIC_CAN) && (dlc > FDCAN_DLC_BYTES_8))
		return FDCAN_DLC_BYTES_8;

	return dlc;
}

// Convert a standard 0-F CANFD length code to a FDCAN_data_length_code
static uint32_t __std_dlc_code_to_hal_dlc_code(uint8_t dlc_code)
{
	// 非法码返回 0xFFFFFFFF，让随后的 hal_dlc_code_to_bytes() 返回 -1，
	// 保持旧 switch 实现的错误检测语义（不能静默降级成 DLC 0）。
	if (dlc_code > 0x0FU)
		return 0xFFFFFFFFU;

	return dlc_std_to_hal[dlc_code];
}

// Convert a FDCAN_data_length_code to a standard 0-F CANFD length code
static uint8_t __hal_dlc_code_to_std_dlc_code(uint32_t hal_dlc_code)
{
	// 硬件保证 0..15；越界时返回 0，调用方的 hal_dlc_code_to_bytes()
	// 会用原始值返回 -1，不会把非法帧发出去。
	if (hal_dlc_code > 0x0FU)
		return 0U;

	return dlc_hal_to_std[hal_dlc_code];
}
