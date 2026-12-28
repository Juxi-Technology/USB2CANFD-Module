#!/usr/bin/env python3
"""juxi_canfd: Juxi USB2CANFD 二进制批量模式主机工具。

线格式与固件 firmware/Source/App/slcan_bin.h / slcan_bulk.h 一致：
  - 所有多字节整数为小端序 (LE)
  - v1: 0x55 0x00 进入批量模式（无 CRC），0x55 0x7F 退出
  - v2: 0x55 0x00 0x02 flags crc16 进入，0x55 0x7F crc16 退出
        每条记录末尾追加 CRC-16/CCITT-FALSE（LE）
  - 0x55 0x01 count + 记录  批量 TX
  - 0x55 0x02 count + 记录  RX 上报
  - 0x55 0x03 [+crc]        统计查询
  - 0x55 0x05 + u16 timeout [+crc]  自动波特率请求
  - 0x55 0x06 + u16/u16/u32/u32 [+crc]  标准/扩展过滤器
  - 0x55 0x82 + 2*u32 [+crc]  TX 完成统计（增量）
  - 0x55 0x83 + 6*u32 [+crc]  统计响应
  - 0x55 0x84 code [+crc]     错误记录
  - 0x55 0x85 + rate_code + u16 detected + u16 elapsed_ms [+crc]
  - 0x55 0x86 + 过滤器负载 [+crc]
  - 0x55 0x07 + event/bus_state/tec/rec/timestamp_u32 [+crc]  错误事件（设备->主机）
  - 0x55 0x87 + 同上负载 [+crc]  错误事件确认（主机->设备，可选）
  - 0x55 0x08 [+crc]          总线统计查询
  - 0x55 0x88 + 4B 头 + 14*u32 [+crc]  总线统计响应
  - 0x55 0x09 + host_ms_u32 [+crc]      时间同步请求
  - 0x55 0x89 + 3*u32 [+crc]            时间同步响应
  - 0x55 0x0A [+crc]                    设备信息查询
  - 0x55 0x8A + 复位原因/IWDG/版本/堆栈 [+crc]  设备信息响应
  - 0x55 0x0B [+crc]                    UART 透传统计查询
  - 0x55 0x8B + UART 透传统计 [+crc]    UART 透传统计响应
  - 0x55 0x0C + mode [+crc]             UART 流控配置（0=关，1=XON/XOFF）
  - 0x55 0x8C + mode [+crc]             UART 流控配置响应

默认协议版本是 v2；`--proto v1` 可切回旧线格式。

S/Y 配置要求通道处于 OFF_BUS（Phase 19 起固件对 ON_BUS 下的 S/Y 回 BEL）；
工具在发送 `--bitrate`/`--data-bitrate` 前会自动补一条 `C`，`--open` 随后
再发 `O` 重新打开通道。

本模块只依赖 Python 标准库；pyserial 在真正打开串口时才导入，
因此 `--self-test` 不需要硬件或 pyserial。

典型用法：
  # 配置 500k/2M、关通道、开通道、进入批量模式，发送一帧经典 8B，听 1 秒
  python3 tools/juxi_canfd.py --port /dev/ttyACM0 \
      --close-bus --bitrate 6 --data-bitrate 2 --open \
      --tx 123#1122334455667788 --listen 1

  # 用 JSON 发送 FD+BRS 16B 帧并查询统计
  python3 tools/juxi_canfd.py --port COM7 \
      --json '[{"id":"0x1ABCDE","ext":true,"fd":true,"brs":true,"data":"112233445566778899AABBCCDDEEFF00"}]' \
      --stats

  # 自动波特率 + 过滤器，然后以检测到的速率开通道
  python3 tools/juxi_canfd.py --port /dev/ttyACM0 --autobaud --open \
      --filter-std 123:7FF --filter-ext 1ABCDE00:1FFFFFFF

  # 把 100 帧 RX 写入 CSV（时间戳需要标称波特率）
  python3 tools/juxi_canfd.py --port /dev/ttyACM0 --bitrate 6 --open \
      --count 100 --record out.csv

  # 查询总线错误统计并做 3 次时间同步
  python3 tools/juxi_canfd.py --port /dev/ttyACM0 --open \
      --bus-stats --timesync --listen 1

  # 设备信息：复位原因、IWDG、固件版本、heap/栈余量、uptime
  python3 tools/juxi_canfd.py --port /dev/ttyACM0 --device-info

  # UART 透传统计：波特率、RX/TX 丢字节、错误、环形缓冲与流控能力
  python3 tools/juxi_canfd.py --port /dev/ttyACM0 --uart-stats

  # 触发录制：保留触发前 20 帧，触发后 50 帧落盘
  python3 tools/juxi_canfd.py --port /dev/ttyACM0 --bitrate 6 --open \
      --trigger-id 123:7FF --pre 20 --post 50 \
      --listen 10 --record trigger.csv

  # BUS-OFF 触发
  python3 tools/juxi_canfd.py --port /dev/ttyACM0 --bitrate 6 --open \
      --trigger-on busoff --pre 5 --post 5 \
      --listen 30 --record busoff.asc

  # 按录制文件回放（2 倍速），循环直到 Ctrl-C
  python3 tools/juxi_canfd.py --port /dev/ttyACM0 --bitrate 6 --open \
      --replay out.csv --replay-rate 2 --loop

  # 不按时间戳、尽快把 ASC 中的帧发出去
  python3 tools/juxi_canfd.py --port /dev/ttyACM0 --bitrate 6 --open \
      --replay out.asc --no-timing

  # 紧凑实时视图：每行一个 RX 帧，每秒刷新一次总线统计
  python3 tools/juxi_canfd.py --port /dev/ttyACM0 --bitrate 6 --open \
      --live 30 --live-interval 1

  # JSON Lines 输出，便于脚本处理（状态信息走 stderr）
  python3 tools/juxi_canfd.py --port /dev/ttyACM0 --bitrate 6 --open \
      --live 10 --json-out > frames.jsonl

  # 不接硬件，验证编解码/CRC/分片/失步恢复/记录文件/触发缓冲/时间同步/
  # 回放解析与节奏/实时与 JSON 格式化
  python3 tools/juxi_canfd.py --self-test
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import os
import re
import struct
import sys
import tempfile
import time
from collections import deque
from dataclasses import dataclass
from typing import (
    Any,
    Callable,
    Deque,
    Dict,
    Iterable,
    List,
    Optional,
    Sequence,
    Tuple,
)

# ---------------------------------------------------------------------------
# 线格式常量（必须与 slcan_bin.h 保持一致）
# ---------------------------------------------------------------------------

MAGIC = 0x55
PROTO_V1 = 1
PROTO_V2 = 2

TYPE_ENTER = 0x00
TYPE_TX_BATCH = 0x01
TYPE_RX_REPORT = 0x02
TYPE_STATS_QUERY = 0x03
TYPE_AUTOBAUD = 0x05
TYPE_FILTER = 0x06
TYPE_ERR_EVENT = 0x07
TYPE_BUS_STATS_QUERY = 0x08
TYPE_TIMESYNC = 0x09
TYPE_DEVICE_INFO = 0x0A
TYPE_UART_STATS_QUERY = 0x0B
TYPE_UART_FLOW = 0x0C
TYPE_EXIT = 0x7F
TYPE_TX_DONE = 0x82
TYPE_STATS_RESPONSE = 0x83
TYPE_ERROR = 0x84
TYPE_AUTOBAUD_RESPONSE = 0x85
TYPE_FILTER_ACK = 0x86
TYPE_ERR_ACK = 0x87
TYPE_BUS_STATS_RESPONSE = 0x88
TYPE_TIMESYNC_RESPONSE = 0x89
TYPE_DEVICE_INFO_RESPONSE = 0x8A
TYPE_UART_STATS_RESPONSE = 0x8B
TYPE_UART_FLOW_RESPONSE = 0x8C

FLAG_EXT = 0x01
FLAG_FD = 0x02
FLAG_BRS = 0x04
FLAG_RTR = 0x08
FLAG_ESI = 0x10
FLAG_TS = 0x20
FLAG_RESERVED = 0xC0

MAX_BATCH = 4
MAX_DATA = 64
CRC_LEN = 2
DLC_BYTES = (0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64)
DLC_BY_LEN = {n: i for i, n in enumerate(DLC_BYTES)}

AUTOBAUD_RATES = (
    10000,
    20000,
    50000,
    100000,
    125000,
    250000,
    500000,
    800000,
    1000000,
)
AUTOBAUD_NONE = 0xFF

ERROR_NAMES = {
    0: "none",
    1: "arg",
    2: "magic",
    3: "type",
    4: "count",
    5: "truncated",
    6: "flags",
    7: "id",
    8: "dlc",
    9: "capacity",
    10: "trailing",
    11: "sync/timeout",
    12: "crc",
    13: "bus_on",
    14: "proto",
}

ERR_EVENT_NAMES = {
    1: "proto_arb",
    2: "proto_data",
    3: "stuff",
    4: "form",
    5: "ack",
    6: "bit1",
    7: "bit0",
    8: "crc",
    9: "error_warning",
    10: "error_passive",
    11: "bus_off",
    12: "ram_access",
    13: "other",
    14: "init_failure",
}

BUS_STATE_NAMES = {
    0: "active",
    1: "warning",
    2: "passive",
    3: "off",
    0xFF: "unknown",
}

BUS_STATS_KEYS = (
    "tx_frames",
    "rx_frames",
    "err_warning",
    "err_passive",
    "err_bus_off",
    "err_proto_arb",
    "err_proto_data",
    "err_ack",
    "err_crc",
    "err_stuff",
    "err_form",
    "err_bit",
    "err_other",
    "err_drop",
)

BUS_STATS_WIRE_LEN = 62
TIMESYNC_REQUEST_WIRE_LEN = 6
TIMESYNC_RESPONSE_WIRE_LEN = 14
ERR_EVENT_WIRE_LEN = 10
DEVICE_INFO_WIRE_LEN = 32
UART_STATS_WIRE_LEN = 38
UART_FLOW_WIRE_LEN = 3
UART_FLOW_MODES = {0: "none", 1: "xon_xoff"}

# 与 slcan_bin.h 的 SLCAN_BIN_UART_FLOW_* 一致。
UART_FLOW_BITS = (
    (0x01, "rts_cts"),
    (0x02, "xon_xoff"),
)
UART_FLOW_RESERVED = 0xFC

# 与 slcan_bin.h 的 SLCAN_BIN_RESET_CAUSE_* 一致（RCC->CSR 位掩码）。
RESET_CAUSE_BITS = (
    (0x01, "pin"),
    (0x02, "bor"),
    (0x04, "software"),
    (0x08, "iwdg"),
    (0x10, "wwdg"),
    (0x20, "low_power"),
    (0x40, "option_byte"),
    (0x80, "unknown"),
)


def reset_cause_names(mask: int) -> List[str]:
    """把 0x8A reset_cause 位掩码展开为名称列表。"""
    if mask == 0:
        return ["unknown"]
    names = [name for bit, name in RESET_CAUSE_BITS if mask & bit]
    return names or ["unknown"]


def uart_flow_mode_name(mode: int) -> str:
    return UART_FLOW_MODES.get(mode, "unknown")


def uart_flow_names(mask: int) -> List[str]:
    """把 0x8B flow_control 位掩码展开为名称列表。"""
    if mask == 0:
        return ["none"]
    names = [name for bit, name in UART_FLOW_BITS if mask & bit]
    return names or ["none"]


def reset_cause_primary(mask: int) -> str:
    """与固件 slcan_bin_reset_cause_primary() 相同的优先级。"""
    names = set(reset_cause_names(mask))
    for name in (
        "iwdg",
        "wwdg",
        "software",
        "low_power",
        "bor",
        "pin",
        "option_byte",
        "unknown",
    ):
        if name in names:
            return name
    return "unknown"

# 回放：相邻帧的目标时间差不超过该窗口时合并为一次 TX 批量写入；
# 整批在组内最后一帧的目标时刻发出，因此组内最早帧最多晚到该窗口。
REPLAY_BATCH_WINDOW_S = 0.001
DEFAULT_LIVE_INTERVAL_S = 1.0

SLCAN_BITRATE_BPS = AUTOBAUD_RATES


class ProtocolError(Exception):
    """线格式/参数错误。"""


# ---------------------------------------------------------------------------
# CRC16 / 帧与编码
# ---------------------------------------------------------------------------


def crc16_ccitt_false(data: bytes) -> int:
    """CRC-16/CCITT-FALSE：poly 0x1021, init 0xFFFF, 不反射, xorout 0。"""
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def _finish(record: bytearray, proto: int) -> bytes:
    if proto == PROTO_V2:
        record += struct.pack("<H", crc16_ccitt_false(bytes(record)))
    return bytes(record)


def _check_proto(proto: int) -> None:
    if proto not in (PROTO_V1, PROTO_V2):
        raise ProtocolError(f"不支持的协议版本: {proto}")


@dataclass
class Frame:
    id: int
    data: bytes = b""
    ext: bool = False
    fd: bool = False
    brs: bool = False
    rtr: bool = False
    esi: bool = False
    timestamp: int = 0
    has_timestamp: bool = False
    # RTR 帧可显式指定请求长度；数据帧的 DLC 由 len(data) 推导
    dlc: Optional[int] = None

    def payload_len(self) -> int:
        return 0 if self.rtr else len(self.data)


def dlc_from_len(length: int) -> int:
    try:
        return DLC_BY_LEN[length]
    except KeyError:
        raise ProtocolError(
            f"CAN FD 数据长度 {length} 不是合法的 DLC 字节数 {DLC_BYTES}"
        ) from None


def payload_len_from_dlc(flags: int, dlc: int) -> int:
    if flags & FLAG_RESERVED:
        raise ProtocolError("flags 保留位非 0")
    if (flags & FLAG_RTR) and (flags & FLAG_FD):
        raise ProtocolError("FD 帧不能是远程帧")
    if (flags & FLAG_BRS) and not (flags & FLAG_FD):
        raise ProtocolError("BRS 必须同时置 FD")
    if (flags & FLAG_ESI) and not (flags & FLAG_FD):
        raise ProtocolError("ESI 只对 FD 帧有效")
    if dlc < 0 or dlc > 0xF:
        raise ProtocolError(f"DLC 码 {dlc} 越界")
    if not (flags & FLAG_FD) and dlc > 8:
        raise ProtocolError("经典 CAN 的 DLC 必须 <= 8")
    return 0 if (flags & FLAG_RTR) else DLC_BYTES[dlc]


def _frame_flags(frame: Frame) -> int:
    flags = 0
    if frame.ext:
        flags |= FLAG_EXT
    if frame.fd:
        flags |= FLAG_FD
    if frame.brs:
        flags |= FLAG_BRS
    if frame.rtr:
        flags |= FLAG_RTR
    if frame.esi:
        flags |= FLAG_ESI
    if frame.has_timestamp:
        flags |= FLAG_TS
    return flags


def _validate_frame(frame: Frame) -> None:
    if frame.id < 0:
        raise ProtocolError(f"ID 为负数: {frame.id}")
    if frame.ext:
        if frame.id > 0x1FFFFFFF:
            raise ProtocolError(f"扩展 ID 0x{frame.id:X} > 0x1FFFFFFF")
    elif frame.id > 0x7FF:
        raise ProtocolError(
            f"标准 ID 0x{frame.id:X} > 0x7FF（如需扩展帧请设置 ext=true）"
        )
    if frame.brs and not frame.fd:
        raise ProtocolError("BRS 必须同时设置 fd=true")
    if frame.esi and not frame.fd:
        raise ProtocolError("ESI 只对 fd=true 的帧有效")
    if frame.rtr and frame.fd:
        raise ProtocolError("FD 帧不能是远程帧")
    if frame.has_timestamp and frame.timestamp < 0:
        raise ProtocolError("timestamp 不能为负")
    if frame.rtr:
        dlc = frame.dlc if frame.dlc is not None else (
            dlc_from_len(len(frame.data)) if frame.data else 8
        )
        if dlc < 0 or dlc > 0xF:
            raise ProtocolError("RTR DLC 越界")
        if not frame.fd and dlc > 8:
            raise ProtocolError("经典 RTR 的 DLC 必须 <= 8")
    else:
        if not frame.fd and len(frame.data) > 8:
            raise ProtocolError(
                "经典 CAN 数据最多 8 字节；如需更长请设置 fd=true"
            )
        dlc_from_len(len(frame.data))  # 校验长度合法
        if frame.dlc is not None and frame.dlc != dlc_from_len(len(frame.data)):
            raise ProtocolError("显式 dlc 与 data 长度不一致")


def encode_enter_request(proto: int, flags: int = 0) -> bytes:
    """主机 -> 设备进入记录。

    v1 使用显式版本 0x55 0x00 0x01，避免设备等待无版本记录的 50 ms 超时；
    v2 为 0x55 0x00 0x02 flags crc16。
    """
    _check_proto(proto)
    if proto == PROTO_V1:
        return bytes((MAGIC, TYPE_ENTER, PROTO_V1))
    return _finish(bytearray((MAGIC, TYPE_ENTER, PROTO_V2, flags & 0xFF)), proto)


def encode_enter_ack(proto: int, flags: int = 0) -> bytes:
    """设备 -> 主机进入回显（v1 为 2 字节 legacy 格式）。"""
    _check_proto(proto)
    if proto == PROTO_V1:
        return bytes((MAGIC, TYPE_ENTER))
    return _finish(bytearray((MAGIC, TYPE_ENTER, PROTO_V2, flags & 0xFF)), proto)


def encode_exit(proto: int) -> bytes:
    _check_proto(proto)
    return _finish(bytearray((MAGIC, TYPE_EXIT)), proto)


def encode_stats_query(proto: int) -> bytes:
    _check_proto(proto)
    return _finish(bytearray((MAGIC, TYPE_STATS_QUERY)), proto)


def encode_tx_batch(frames: Sequence[Frame], proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    if not 1 <= len(frames) <= MAX_BATCH:
        raise ProtocolError(f"批量 TX 需要 1..{MAX_BATCH} 帧，实际 {len(frames)}")

    out = bytearray((MAGIC, TYPE_TX_BATCH, len(frames)))
    for frame in frames:
        _validate_frame(frame)
        flags = _frame_flags(frame)

        if frame.rtr:
            dlc = frame.dlc if frame.dlc is not None else (
                dlc_from_len(len(frame.data)) if frame.data else 8
            )
            payload = b""
        else:
            dlc = dlc_from_len(len(frame.data))
            payload = frame.data

        out.append(flags)
        out.append(dlc)
        out += struct.pack("<I", frame.id)
        if frame.has_timestamp:
            out += struct.pack("<I", frame.timestamp & 0xFFFFFFFF)
        out += payload

    return _finish(out, proto)


def encode_rx_record(frame: Frame, timestamp: Optional[int] = None,
                     proto: int = PROTO_V2) -> bytes:
    """编码 0x02 单帧上报（主机一般不需要，测试/回放用）。"""
    _check_proto(proto)
    flags = _frame_flags(frame) & ~FLAG_TS
    _validate_frame(frame)
    if frame.rtr:
        dlc = frame.dlc if frame.dlc is not None else (
            dlc_from_len(len(frame.data)) if frame.data else 8
        )
    else:
        dlc = dlc_from_len(len(frame.data))
    payload = b"" if frame.rtr else frame.data
    ts = frame.timestamp if timestamp is None else timestamp

    out = bytearray((MAGIC, TYPE_RX_REPORT, 1, flags, dlc))
    out += struct.pack("<I", frame.id)
    out += struct.pack("<I", ts & 0xFFFFFFFF)
    out += payload
    return _finish(out, proto)


def encode_tx_done(completed: int, dropped: int,
                   proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    return _finish(
        bytearray((MAGIC, TYPE_TX_DONE))
        + struct.pack("<II", completed & 0xFFFFFFFF, dropped & 0xFFFFFFFF),
        proto,
    )


def encode_stats(stats: Dict[str, int], proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    keys = (
        "tx_frames",
        "rx_frames",
        "rx_pool_drop",
        "rx_enqueue_drop",
        "rx_fifo_lost",
        "bus_off_count",
    )
    out = bytearray((MAGIC, TYPE_STATS_RESPONSE)) + struct.pack(
        "<6I", *(int(stats.get(k, 0)) & 0xFFFFFFFF for k in keys)
    )
    return _finish(out, proto)


def encode_error(code: int, proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    return _finish(bytearray((MAGIC, TYPE_ERROR, code & 0xFF)), proto)


def encode_autobaud_request(timeout_ms: int, proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    if not 0 <= timeout_ms <= 0xFFFF:
        raise ProtocolError("timeout_ms 必须在 0..65535")
    return _finish(
        bytearray((MAGIC, TYPE_AUTOBAUD)) + struct.pack("<H", timeout_ms), proto
    )


def encode_autobaud_response(rate_code: int, detected: int, elapsed_ms: int,
                             proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    if rate_code != AUTOBAUD_NONE and not 0 <= rate_code < len(AUTOBAUD_RATES):
        raise ProtocolError(f"非法 rate_code: {rate_code}")
    out = bytearray((MAGIC, TYPE_AUTOBAUD_RESPONSE, rate_code & 0xFF))
    out += struct.pack(
        "<HH", detected & 0xFFFF, elapsed_ms & 0xFFFF
    )
    return _finish(out, proto)


def encode_filter_request(std_id: int, std_mask: int, ext_id: int,
                          ext_mask: int, proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    if not 0 <= std_id <= 0x7FF or not 0 <= std_mask <= 0x7FF:
        raise ProtocolError("标准 ID/mask 必须在 0..0x7FF")
    if not 0 <= ext_id <= 0x1FFFFFFF or not 0 <= ext_mask <= 0x1FFFFFFF:
        raise ProtocolError("扩展 ID/mask 必须在 0..0x1FFFFFFF")
    out = bytearray((MAGIC, TYPE_FILTER))
    out += struct.pack("<HHII", std_id, std_mask, ext_id, ext_mask)
    return _finish(out, proto)


def encode_filter_ack(std_id: int, std_mask: int, ext_id: int, ext_mask: int,
                      proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    out = bytearray((MAGIC, TYPE_FILTER_ACK))
    out += struct.pack("<HHII", std_id, std_mask, ext_id, ext_mask)
    return _finish(out, proto)


def _encode_error_event_type(event: int, bus_state: int, tec: int, rec: int,
                             timestamp: int, proto: int, type_: int) -> bytes:
    _check_proto(proto)
    out = bytearray((MAGIC, type_, event & 0xFF, bus_state & 0xFF,
                     tec & 0xFF, rec & 0xFF))
    out += struct.pack("<I", timestamp & 0xFFFFFFFF)
    return _finish(out, proto)


def encode_error_event(event: int, bus_state: int, tec: int, rec: int,
                       timestamp: int, proto: int = PROTO_V2) -> bytes:
    return _encode_error_event_type(event, bus_state, tec, rec, timestamp,
                                    proto, TYPE_ERR_EVENT)


def encode_error_ack(event: int, bus_state: int, tec: int, rec: int,
                     timestamp: int, proto: int = PROTO_V2) -> bytes:
    return _encode_error_event_type(event, bus_state, tec, rec, timestamp,
                                    proto, TYPE_ERR_ACK)


def encode_bus_stats_query(proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    return _finish(bytearray((MAGIC, TYPE_BUS_STATS_QUERY)), proto)


def encode_bus_stats(stats: Dict[str, int], proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    bus_state = int(stats.get("bus_state", 0))
    tec = int(stats.get("tec", 0))
    rec = int(stats.get("rec", 0))
    out = bytearray((MAGIC, TYPE_BUS_STATS_RESPONSE,
                     bus_state & 0xFF, tec & 0xFF, rec & 0xFF, 0))
    out += struct.pack(
        "<14I", *(int(stats.get(k, 0)) & 0xFFFFFFFF for k in BUS_STATS_KEYS)
    )
    return _finish(out, proto)


def encode_timesync_request(host_ms: int = 0, proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    out = bytearray((MAGIC, TYPE_TIMESYNC))
    out += struct.pack("<I", host_ms & 0xFFFFFFFF)
    return _finish(out, proto)


def encode_timesync_response(device_tick: int, device_ms: int,
                             host_ms_echo: int,
                             proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    out = bytearray((MAGIC, TYPE_TIMESYNC_RESPONSE))
    out += struct.pack("<III", device_tick & 0xFFFFFFFF,
                       device_ms & 0xFFFFFFFF, host_ms_echo & 0xFFFFFFFF)
    return _finish(out, proto)


def encode_device_info_request(proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    return _finish(bytearray((MAGIC, TYPE_DEVICE_INFO)), proto)


def encode_device_info(reset_cause: int, iwdg_enabled: bool,
                       fw_version: Any, heap_free: int, heap_min: int,
                       stack_canrx: int, stack_usbrx: int, uptime_ms: int,
                       proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    if isinstance(fw_version, str):
        version = fw_version.encode("ascii", errors="replace")
    else:
        version = bytes(fw_version)
    version = (version + b"\x00" * 8)[:8]

    out = bytearray((MAGIC, TYPE_DEVICE_INFO_RESPONSE,
                     reset_cause & 0xFF, 1 if iwdg_enabled else 0))
    out += version
    out += struct.pack(
        "<IIIII",
        heap_free & 0xFFFFFFFF,
        heap_min & 0xFFFFFFFF,
        stack_canrx & 0xFFFFFFFF,
        stack_usbrx & 0xFFFFFFFF,
        uptime_ms & 0xFFFFFFFF,
    )
    return _finish(out, proto)


def encode_uart_stats_request(proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    return _finish(bytearray((MAGIC, TYPE_UART_STATS_QUERY)), proto)


def encode_uart_stats(
    baud: int,
    rx_drop: int,
    tx_drop: int,
    uart_errors: int,
    bridge_defer: int,
    bridge_drop: int,
    rx_available: int,
    tx_free: int,
    rx_ring_size: int = 256,
    tx_ring_size: int = 256,
    flow_control: int = 0,
    proto: int = PROTO_V2,
) -> bytes:
    _check_proto(proto)
    out = bytearray((MAGIC, TYPE_UART_STATS_RESPONSE))
    out += struct.pack(
        "<6I4HBBBB",
        baud & 0xFFFFFFFF,
        rx_drop & 0xFFFFFFFF,
        tx_drop & 0xFFFFFFFF,
        uart_errors & 0xFFFFFFFF,
        bridge_defer & 0xFFFFFFFF,
        bridge_drop & 0xFFFFFFFF,
        rx_available & 0xFFFF,
        tx_free & 0xFFFF,
        rx_ring_size & 0xFFFF,
        tx_ring_size & 0xFFFF,
        flow_control & 0xFF,
        0,
        0,
        0,
    )
    return _finish(out, proto)


def encode_uart_flow_request(mode: int, proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    if mode not in UART_FLOW_MODES:
        raise ValueError(f"unsupported UART flow mode: {mode}")
    return _finish(bytearray((MAGIC, TYPE_UART_FLOW, mode)), proto)


def encode_uart_flow_response(mode: int, proto: int = PROTO_V2) -> bytes:
    _check_proto(proto)
    if mode not in UART_FLOW_MODES:
        raise ValueError(f"unsupported UART flow mode: {mode}")
    return _finish(
        bytearray((MAGIC, TYPE_UART_FLOW_RESPONSE, mode)), proto
    )


# ---------------------------------------------------------------------------
# 流式解码（不假设一次 read 等于一条记录）
# ---------------------------------------------------------------------------


class StreamDecoder:
    """增量解码 device -> host 字节流；遇到畸形数据时自动重新扫描 magic。"""

    def __init__(self, proto: int = PROTO_V2) -> None:
        _check_proto(proto)
        self.proto = proto
        self.buf = bytearray()
        self.resyncs = 0
        self.crc_errors = 0

    def feed(self, data: bytes) -> List[Dict[str, Any]]:
        self.buf += data
        records: List[Dict[str, Any]] = []

        while True:
            rec = self._parse_one()
            if rec is None:
                break
            if rec is False:
                continue
            records.append(rec)

        return records

    def _resync(self) -> None:
        del self.buf[0]
        self.resyncs += 1

    def _crc_len(self) -> int:
        return CRC_LEN if self.proto == PROTO_V2 else 0

    def _check_crc(self, total: int) -> bool:
        if self.proto != PROTO_V2:
            return True
        expected = struct.unpack_from("<H", self.buf, total - 2)[0]
        actual = crc16_ccitt_false(bytes(self.buf[:total - 2]))
        if expected != actual:
            self.crc_errors += 1
            return False
        return True

    def _fixed(self, kind: str, total: int, payload: Dict[str, Any]):
        if len(self.buf) < total:
            return None
        if not self._check_crc(total):
            self._resync()
            return False
        raw = bytes(self.buf[:total])
        del self.buf[:total]
        result = {"type": kind, "raw": raw}
        result.update(payload)
        return result

    def _parse_one(self):
        while True:
            buf = self.buf
            if not buf:
                return None

            if buf[0] != MAGIC:
                idx = buf.find(bytes((MAGIC,)))
                if idx < 0:
                    buf.clear()
                    self.resyncs += 1
                    return None
                del buf[:idx]
                self.resyncs += 1

            if len(buf) < 2:
                return None

            type_ = buf[1]
            crc_len = self._crc_len()

            if type_ == TYPE_ENTER:
                if self.proto == PROTO_V1:
                    total = 2
                else:
                    total = 6
                    if len(buf) >= 3 and buf[2] != PROTO_V2:
                        self._resync()
                        return False
                return self._fixed("enter", total, {"proto": self.proto})

            if type_ == TYPE_EXIT:
                return self._fixed("exit", 2 + crc_len, {})

            if type_ == TYPE_STATS_QUERY:
                return self._fixed("stats_query", 2 + crc_len, {})

            if type_ == TYPE_DEVICE_INFO:
                return self._fixed("device_info_query", 2 + crc_len, {})

            if type_ == TYPE_UART_STATS_QUERY:
                return self._fixed("uart_stats_query", 2 + crc_len, {})

            if type_ == TYPE_TX_DONE:
                total = 10 + crc_len
                if len(buf) < total:
                    return None
                if not self._check_crc(total):
                    self._resync()
                    return False
                completed, dropped = struct.unpack_from("<II", buf, 2)
                return self._fixed(
                    "tx_done",
                    total,
                    {"completed": completed, "dropped": dropped},
                )

            if type_ == TYPE_STATS_RESPONSE:
                total = 26 + crc_len
                if len(buf) < total:
                    return None
                if not self._check_crc(total):
                    self._resync()
                    return False
                values = struct.unpack_from("<6I", buf, 2)
                return self._fixed(
                    "stats",
                    total,
                    {
                        "stats": {
                            "tx_frames": values[0],
                            "rx_frames": values[1],
                            "rx_pool_drop": values[2],
                            "rx_enqueue_drop": values[3],
                            "rx_fifo_lost": values[4],
                            "bus_off_count": values[5],
                        }
                    },
                )

            if type_ == TYPE_ERROR:
                total = 3 + crc_len
                if len(buf) < total:
                    return None
                if not self._check_crc(total):
                    self._resync()
                    return False
                code = buf[2]
                return self._fixed(
                    "error",
                    total,
                    {"code": code, "name": ERROR_NAMES.get(code, "unknown")},
                )

            if type_ == TYPE_AUTOBAUD:
                total = 4 + crc_len
                if len(buf) < total:
                    return None
                if not self._check_crc(total):
                    self._resync()
                    return False
                timeout_ms = struct.unpack_from("<H", buf, 2)[0]
                return self._fixed(
                    "autobaud_request", total, {"timeout_ms": timeout_ms}
                )

            if type_ == TYPE_FILTER:
                total = 14 + crc_len
                if len(buf) < total:
                    return None
                if not self._check_crc(total):
                    self._resync()
                    return False
                std_id, std_mask, ext_id, ext_mask = struct.unpack_from(
                    "<HHII", buf, 2
                )
                return self._fixed(
                    "filter_request",
                    total,
                    {
                        "std_id": std_id,
                        "std_mask": std_mask,
                        "ext_id": ext_id,
                        "ext_mask": ext_mask,
                    },
                )

            if type_ == TYPE_AUTOBAUD_RESPONSE:
                total = 7 + crc_len
                if len(buf) < total:
                    return None
                if not self._check_crc(total):
                    self._resync()
                    return False
                rate_code = buf[2]
                detected, elapsed_ms = struct.unpack_from("<HH", buf, 3)
                return self._fixed(
                    "autobaud",
                    total,
                    {
                        "rate_code": rate_code,
                        "detected": detected,
                        "elapsed_ms": elapsed_ms,
                    },
                )

            if type_ == TYPE_FILTER_ACK:
                total = 14 + crc_len
                if len(buf) < total:
                    return None
                if not self._check_crc(total):
                    self._resync()
                    return False
                std_id, std_mask, ext_id, ext_mask = struct.unpack_from(
                    "<HHII", buf, 2
                )
                return self._fixed(
                    "filter_ack",
                    total,
                    {
                        "std_id": std_id,
                        "std_mask": std_mask,
                        "ext_id": ext_id,
                        "ext_mask": ext_mask,
                    },
                )

            if type_ in (TYPE_ERR_EVENT, TYPE_ERR_ACK):
                total = ERR_EVENT_WIRE_LEN + crc_len
                if len(buf) < total:
                    return None
                if not self._check_crc(total):
                    self._resync()
                    return False
                event, bus_state, tec, rec = buf[2], buf[3], buf[4], buf[5]
                timestamp = struct.unpack_from("<I", buf, 6)[0]
                return self._fixed(
                    "error_event" if type_ == TYPE_ERR_EVENT else "error_ack",
                    total,
                    {
                        "event": event,
                        "event_name": ERR_EVENT_NAMES.get(event, "unknown"),
                        "bus_state": bus_state,
                        "bus_state_name": BUS_STATE_NAMES.get(
                            bus_state, "unknown"
                        ),
                        "tec": tec,
                        "rec": rec,
                        "timestamp": timestamp,
                    },
                )

            if type_ == TYPE_BUS_STATS_QUERY:
                return self._fixed("bus_stats_query", 2 + crc_len, {})

            if type_ == TYPE_BUS_STATS_RESPONSE:
                total = BUS_STATS_WIRE_LEN + crc_len
                if len(buf) < total:
                    return None
                if not self._check_crc(total):
                    self._resync()
                    return False
                bus_state, tec, rec, reserved = (
                    buf[2], buf[3], buf[4], buf[5]
                )
                if reserved != 0:
                    self._resync()
                    return False
                values = struct.unpack_from("<14I", buf, 6)
                stats = {
                    "bus_state": bus_state,
                    "bus_state_name": BUS_STATE_NAMES.get(
                        bus_state, "unknown"
                    ),
                    "tec": tec,
                    "rec": rec,
                }
                stats.update(zip(BUS_STATS_KEYS, values))
                return self._fixed("bus_stats", total, {"stats": stats})

            if type_ == TYPE_TIMESYNC:
                total = TIMESYNC_REQUEST_WIRE_LEN + crc_len
                if len(buf) < total:
                    return None
                if not self._check_crc(total):
                    self._resync()
                    return False
                host_ms = struct.unpack_from("<I", buf, 2)[0]
                return self._fixed(
                    "timesync_request", total, {"host_ms": host_ms}
                )

            if type_ == TYPE_TIMESYNC_RESPONSE:
                total = TIMESYNC_RESPONSE_WIRE_LEN + crc_len
                if len(buf) < total:
                    return None
                if not self._check_crc(total):
                    self._resync()
                    return False
                device_tick, device_ms, host_ms_echo = struct.unpack_from(
                    "<III", buf, 2
                )
                return self._fixed(
                    "timesync",
                    total,
                    {
                        "device_tick": device_tick,
                        "device_ms": device_ms,
                        "host_ms_echo": host_ms_echo,
                    },
                )

            if type_ == TYPE_DEVICE_INFO_RESPONSE:
                total = DEVICE_INFO_WIRE_LEN + crc_len
                if len(buf) < total:
                    return None
                if not self._check_crc(total):
                    self._resync()
                    return False
                reset_cause, iwdg, version_raw, heap_free, heap_min, \
                    stack_canrx, stack_usbrx, uptime_ms = struct.unpack_from(
                        "<BB8sIIIII", buf, 2
                    )
                if iwdg > 1:
                    self._resync()
                    return False
                version = version_raw.split(b"\x00", 1)[0].decode(
                    "ascii", errors="replace"
                )
                names = reset_cause_names(reset_cause)
                return self._fixed(
                    "device_info",
                    total,
                    {
                        "reset_cause": reset_cause,
                        "reset_cause_names": names,
                        "reset_cause_name": "+".join(names),
                        "reset_cause_primary": reset_cause_primary(
                            reset_cause
                        ),
                        "iwdg_enabled": bool(iwdg),
                        "fw_version": version,
                        "heap_free": heap_free,
                        "heap_min": heap_min,
                        "stack_canrx": stack_canrx,
                        "stack_usbrx": stack_usbrx,
                        "uptime_ms": uptime_ms,
                    },
                )

            if type_ == TYPE_UART_STATS_RESPONSE:
                total = UART_STATS_WIRE_LEN + crc_len
                if len(buf) < total:
                    return None
                if not self._check_crc(total):
                    self._resync()
                    return False
                values = struct.unpack_from("<6I4HBBBB", buf, 2)
                (baud, rx_drop, tx_drop, uart_errors, bridge_defer,
                 bridge_drop, rx_available, tx_free, rx_ring_size,
                 tx_ring_size, flow_flags, res0, res1, res2) = values
                if ((flow_flags & UART_FLOW_RESERVED) or res0 or res1
                        or res2):
                    self._resync()
                    return False
                flow = uart_flow_names(flow_flags)
                return self._fixed(
                    "uart_stats",
                    total,
                    {
                        "baud": baud,
                        "rx_drop": rx_drop,
                        "tx_drop": tx_drop,
                        "uart_errors": uart_errors,
                        "bridge_defer": bridge_defer,
                        "bridge_drop": bridge_drop,
                        "rx_available": rx_available,
                        "tx_free": tx_free,
                        "rx_ring_size": rx_ring_size,
                        "tx_ring_size": tx_ring_size,
                        "flow_control": "+".join(flow),
                        "flow_control_names": flow,
                        "flow_flags": flow_flags,
                    },
                )

            if type_ in (TYPE_UART_FLOW, TYPE_UART_FLOW_RESPONSE):
                total = UART_FLOW_WIRE_LEN + crc_len
                if len(buf) < total:
                    return None
                if not self._check_crc(total):
                    self._resync()
                    return False
                mode = buf[2]
                if mode not in UART_FLOW_MODES:
                    self._resync()
                    return False
                kind = (
                    "uart_flow_request"
                    if type_ == TYPE_UART_FLOW
                    else "uart_flow"
                )
                return self._fixed(
                    kind,
                    total,
                    {
                        "mode": mode,
                        "mode_name": uart_flow_mode_name(mode),
                    },
                )

            if type_ in (TYPE_TX_BATCH, TYPE_RX_REPORT):
                parsed = self._parse_batch(type_)
                if parsed is False:
                    continue  # 已重新同步，继续扫描
                return parsed

            # 未知 type：丢弃 magic，继续扫描
            self._resync()

    def _parse_batch(self, type_: int):
        """返回 dict、None（数据不足）或 False（已重新同步）。"""
        buf = self.buf
        if len(buf) < 3:
            return None

        count = buf[2]
        if count < 1 or count > MAX_BATCH:
            self._resync()
            return False

        is_rx = type_ == TYPE_RX_REPORT
        frames: List[Frame] = []
        offset = 3

        for _ in range(count):
            if len(buf) < offset + 6:
                return None

            flags = buf[offset]
            dlc = buf[offset + 1]
            frame_id = struct.unpack_from("<I", buf, offset + 2)[0]
            offset += 6

            try:
                payload = payload_len_from_dlc(flags, dlc)
            except ProtocolError:
                self._resync()
                return False

            if is_rx and (flags & FLAG_TS):
                self._resync()
                return False
            if not (flags & FLAG_EXT) and frame_id > 0x7FF:
                self._resync()
                return False
            if (flags & FLAG_EXT) and frame_id > 0x1FFFFFFF:
                self._resync()
                return False

            ts_present = is_rx or (flags & FLAG_TS)
            timestamp = 0
            if ts_present:
                if len(buf) < offset + 4:
                    return None
                timestamp = struct.unpack_from("<I", buf, offset)[0]
                offset += 4

            if len(buf) < offset + payload:
                return None
            data = bytes(buf[offset:offset + payload])
            offset += payload

            frames.append(
                Frame(
                    id=frame_id,
                    data=data,
                    ext=bool(flags & FLAG_EXT),
                    fd=bool(flags & FLAG_FD),
                    brs=bool(flags & FLAG_BRS),
                    rtr=bool(flags & FLAG_RTR),
                    esi=bool(flags & FLAG_ESI),
                    timestamp=timestamp,
                    has_timestamp=bool(ts_present),
                    dlc=dlc,
                )
            )

        total = offset + self._crc_len()
        if len(buf) < total:
            return None
        if not self._check_crc(total):
            self._resync()
            return False

        raw = bytes(buf[:total])
        del buf[:total]
        return {
            "type": "rx" if is_rx else "tx_batch",
            "frames": frames,
            "raw": raw,
        }


# ---------------------------------------------------------------------------
# 串口会话
# ---------------------------------------------------------------------------


def _read_available(ser: Any, max_bytes: int = 256) -> bytes:
    """兼容 pyserial / FakeSerial 的读取。"""
    waiting = getattr(ser, "in_waiting", 0)
    n = waiting if waiting else 1
    if max_bytes:
        n = min(n, max_bytes)
    return ser.read(n)


def ascii_command(ser: Any, command: str, timeout: float = 0.5) -> bytes:
    """发送 ASCII SLCAN 命令并读到 '\\r' 或 '\\a'。"""
    ser.write((command + "\r").encode("ascii"))
    deadline = time.monotonic() + timeout
    data = bytearray()

    while time.monotonic() < deadline:
        chunk = _read_available(ser)
        if chunk:
            data += chunk
            if b"\r" in data or b"\a" in data:
                break
        else:
            time.sleep(0.005)

    return bytes(data)


def estimate_offset_ms(t0_ms: float, t3_ms: float, device_ms: int,
                       host_ms_echo: int) -> Tuple[float, float]:
    """NTP 风格单向偏移估算。

    返回 (offset_ms, rtt_ms)，offset = device_clock - host_clock。
    设备在收到请求后只采样一次（t1 ≈ t2 = device_ms），因此：
        offset = device_ms - (t0 + t3) / 2
        rtt    = t3 - t0
    host_ms_echo 只用于确认响应属于本次请求；时序计算仍用本地 t0/t3，
    避免 32 位毫秒回绕影响。
    """
    _ = host_ms_echo
    rtt = max(0.0, float(t3_ms) - float(t0_ms))
    host_mid = (float(t0_ms) + float(t3_ms)) / 2.0
    return float(device_ms) - host_mid, rtt


class JuxiCanfd:
    """一条已打开的串口上的批量模式会话。"""

    def __init__(self, ser: Any, timeout: float = 1.0,
                 proto: int = PROTO_V2) -> None:
        _check_proto(proto)
        self.ser = ser
        self.timeout = timeout
        self.proto = proto
        self.decoder = StreamDecoder(proto)
        self.pending: List[Dict[str, Any]] = []

    # -- 内部 ---------------------------------------------------------
    def _pump(self, timeout: float) -> None:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            chunk = _read_available(self.ser)
            if chunk:
                self.pending.extend(self.decoder.feed(chunk))
            else:
                time.sleep(0.005)

    def wait_for(self, predicate, timeout: Optional[float] = None):
        timeout = self.timeout if timeout is None else timeout
        deadline = time.monotonic() + timeout

        while time.monotonic() < deadline:
            for idx, rec in enumerate(self.pending):
                if predicate(rec):
                    return self.pending.pop(idx)

            chunk = _read_available(self.ser)
            if chunk:
                self.pending.extend(self.decoder.feed(chunk))
            else:
                time.sleep(0.005)

        return None

    # -- 模式切换 -----------------------------------------------------
    def enter(self) -> Dict[str, Any]:
        self.ser.write(encode_enter_request(self.proto))
        rec = self.wait_for(lambda r: r["type"] in ("enter", "error"),
                            self.timeout)
        if rec is None:
            raise ProtocolError(
                "进入批量模式超时：确认已发送 H1，且设备固件支持 "
                f"v{self.proto} 进入记录"
            )
        if rec["type"] == "error":
            raise ProtocolError(
                f"设备拒绝进入批量模式: {rec['name']} (code {rec['code']})"
            )
        return rec

    def exit(self) -> Dict[str, Any]:
        self.ser.write(encode_exit(self.proto))
        rec = self.wait_for(lambda r: r["type"] in ("exit", "error"),
                            self.timeout)
        if rec is None:
            raise ProtocolError("退出批量模式超时（未收到退出回显）")
        if rec["type"] == "error":
            raise ProtocolError(f"设备退出时返回错误: {rec['name']}")
        return rec

    # -- 批量操作 -----------------------------------------------------
    def send_tx(self, frames: Sequence[Frame]) -> bytes:
        wire = encode_tx_batch(frames, self.proto)
        self.ser.write(wire)
        return wire

    def query_stats(self, timeout: Optional[float] = None) -> Dict[str, Any]:
        self.ser.write(encode_stats_query(self.proto))
        rec = self.wait_for(lambda r: r["type"] == "stats", timeout)
        if rec is None:
            raise ProtocolError("统计查询超时（未收到 0x83 响应）")
        return rec

    def query_bus_stats(self,
                        timeout: Optional[float] = None) -> Dict[str, Any]:
        """0x08 / 0x88：TEC/REC/bus_state + 错误分类计数。"""
        self.ser.write(encode_bus_stats_query(self.proto))
        rec = self.wait_for(
            lambda r: r["type"] in ("bus_stats", "error"), timeout
        )
        if rec is None:
            raise ProtocolError("总线统计查询超时（未收到 0x88 响应）")
        if rec["type"] == "error":
            raise ProtocolError(
                f"总线统计查询失败: {rec['name']} (code {rec['code']})"
            )
        return rec

    def query_device_info(self,
                          timeout: Optional[float] = None) -> Dict[str, Any]:
        """0x0A / 0x8A：复位原因、IWDG、固件版本、heap/栈余量、uptime。"""
        self.ser.write(encode_device_info_request(self.proto))
        rec = self.wait_for(
            lambda r: r["type"] in ("device_info", "error"), timeout
        )
        if rec is None:
            raise ProtocolError("设备信息查询超时（未收到 0x8A 响应）")
        if rec["type"] == "error":
            raise ProtocolError(
                f"设备信息查询失败: {rec['name']} (code {rec['code']})"
            )
        return rec

    def query_uart_stats(self,
                         timeout: Optional[float] = None) -> Dict[str, Any]:
        """0x0B / 0x8B：UART 波特率、丢字节、错误、环形缓冲、流控能力。"""
        self.ser.write(encode_uart_stats_request(self.proto))
        rec = self.wait_for(
            lambda r: r["type"] in ("uart_stats", "error"), timeout
        )
        if rec is None:
            raise ProtocolError("UART 统计查询超时（未收到 0x8B 响应）")
        if rec["type"] == "error":
            raise ProtocolError(
                f"UART 统计查询失败: {rec['name']} (code {rec['code']})"
            )
        return rec

    def set_uart_flow(self, mode: int,
                      timeout: Optional[float] = None) -> Dict[str, Any]:
        """0x0C / 0x8C：设置 UART 流控（0=关闭，1=XON/XOFF）。"""
        self.ser.write(encode_uart_flow_request(mode, self.proto))
        rec = self.wait_for(
            lambda r: r["type"] in ("uart_flow", "error"), timeout
        )
        if rec is None:
            raise ProtocolError("UART 流控配置超时（未收到 0x8C 响应）")
        if rec["type"] == "error":
            raise ProtocolError(
                f"UART 流控配置失败: {rec['name']} (code {rec['code']})"
            )
        return rec

    def timesync(self, host_ms: Optional[int] = None,
                 timeout: Optional[float] = None) -> Dict[str, Any]:
        """0x09 / 0x89：一次 NTP 风格时间同步采样。

        返回 dict 同时包含设备原始字段和本地估算的 offset_ms/rtt_ms。
        offset_ms = device_ms - host_monotonic_ms；正数表示设备时钟更超前。
        """
        if host_ms is None:
            host_ms = int(time.monotonic() * 1000.0) & 0xFFFFFFFF
        t0_ms = time.monotonic() * 1000.0
        self.ser.write(encode_timesync_request(host_ms, self.proto))
        rec = self.wait_for(
            lambda r: r["type"] in ("timesync", "error"), timeout
        )
        t3_ms = time.monotonic() * 1000.0
        if rec is None:
            raise ProtocolError("时间同步超时（未收到 0x89 响应）")
        if rec["type"] == "error":
            raise ProtocolError(
                f"时间同步失败: {rec['name']} (code {rec['code']})"
            )
        offset_ms, rtt_ms = estimate_offset_ms(
            t0_ms, t3_ms, rec["device_ms"], rec["host_ms_echo"]
        )
        sample = dict(rec)
        sample.update(
            {
                "host_ms": host_ms,
                "t0_ms": t0_ms,
                "t3_ms": t3_ms,
                "offset_ms": offset_ms,
                "rtt_ms": rtt_ms,
                "echo_mismatch": rec["host_ms_echo"] != host_ms,
            }
        )
        return sample

    def autobaud(self, timeout_ms: int = 100,
                 timeout: Optional[float] = None) -> Dict[str, Any]:
        self.ser.write(encode_autobaud_request(timeout_ms, self.proto))
        # 扫描 9 个候选，每个 timeout_ms；等待上限按扫描时长放宽。
        wait = timeout if timeout is not None else max(
            self.timeout, len(AUTOBAUD_RATES) * timeout_ms / 1000.0 + 2.0
        )
        rec = self.wait_for(
            lambda r: r["type"] in ("autobaud", "error"), wait
        )
        if rec is None:
            raise ProtocolError("自动波特率超时（未收到 0x85 响应）")
        if rec["type"] == "error":
            raise ProtocolError(
                f"自动波特率失败: {rec['name']} (code {rec['code']})"
            )
        return rec

    def set_filter(self, std_id: int, std_mask: int, ext_id: int,
                   ext_mask: int, timeout: Optional[float] = None):
        self.ser.write(
            encode_filter_request(std_id, std_mask, ext_id, ext_mask,
                                  self.proto)
        )
        rec = self.wait_for(
            lambda r: r["type"] in ("filter_ack", "error"), timeout
        )
        if rec is None:
            raise ProtocolError("过滤器设置超时（未收到 0x86 响应）")
        if rec["type"] == "error":
            raise ProtocolError(
                f"过滤器设置失败: {rec['name']} (code {rec['code']})"
            )
        return rec

    def read_records(self, seconds: float) -> List[Dict[str, Any]]:
        self._pump(seconds)
        records = self.pending
        self.pending = []
        return records

    def poll(self) -> List[Dict[str, Any]]:
        """非阻塞读取当前可用字节并返回已解码记录（回放节奏控制用）。

        不能用 `_read_available()`：串口 read() 在无数据时会阻塞到 timeout，
        会破坏毫秒级回放节奏。这里先看 in_waiting，没有就立即返回。
        """
        waiting = getattr(self.ser, "in_waiting", 0)
        if waiting:
            chunk = self.ser.read(waiting)
            if chunk:
                self.pending.extend(self.decoder.feed(chunk))
        records = self.pending
        self.pending = []
        return records


def ensure_ascii(ser: Any, timeout: float = 0.25) -> bool:
    """把设备从不明确的模式拉回 ASCII。

    设备可能处于 v1 或 v2 批量模式。这里同时发送 v2 退出记录
    (0x55 0x7F + CRC) 和 v1 退出记录 (0x55 0x7F)：
      - v2 设备消费 v2 记录后退出；
      - v1 设备在收到前 2 字节时退出，后续字节作为 ASCII 垃圾被 '\\r' 清掉。
    若上一次会话停在“半帧”中途，第一次可能被 payload 吞掉，重发一次。

    返回 True 表示看到过 0x55 0x7F 回显（原本在批量模式）。
    """
    exit_v2 = encode_exit(PROTO_V2)
    exit_v1 = encode_exit(PROTO_V1)
    payload = exit_v2 + exit_v1

    for _ in range(2):
        ser.write(payload)
        data = bytearray()
        deadline = time.monotonic() + timeout

        while time.monotonic() < deadline:
            chunk = _read_available(ser)
            if chunk:
                data += chunk
                if b"\x55\x7f" in data:
                    break
            else:
                time.sleep(0.005)

        if b"\x55\x7f" in data:
            # 退出前可能已排队若干二进制 RX 记录，给设备一点时间排空再继续。
            # 再发一个 '\r'：v1 设备会消费 v2 退出记录的前 2 字节后退出，
            # 剩余字节会在 ASCII 解析器里形成一个没有行尾的半行，必须清掉。
            ser.write(b"\r")
            time.sleep(0.02)
            while _read_available(ser):
                pass
            return True

    ser.write(b"\r")
    time.sleep(0.02)
    while _read_available(ser):
        pass
    return False


# ---------------------------------------------------------------------------
# 记录文件（CSV / candump 风格 ASC）
# ---------------------------------------------------------------------------


class FrameRecorder:
    """把 RX 帧按硬件时间戳写入 CSV 或 candump 风格 ASC。

    timestamp_s = 扩展后的 u32 tick / nominal_bps。固件的 tick 单位是当前
    标称位时间（TCP=1），因此 500 kbit/s 时 1 tick = 2 µs。主机用有符号
    32 位差值把 u32 回绕扩展到 64 位；时间原点是设备 can_enable() 时的
    计数器清零，不是 Unix 时间。
    """

    def __init__(self, path: str, nominal_bps: int,
                 interface: str = "can0",
                 trigger_column: bool = False) -> None:
        if nominal_bps <= 0:
            raise ProtocolError("记录时间戳需要正的标称波特率")
        lower = path.lower()
        if not lower.endswith((".csv", ".asc")):
            raise ProtocolError("--record 只支持 .csv 或 .asc")
        self.path = path
        self.nominal_bps = nominal_bps
        self.interface = interface
        self.is_csv = lower.endswith(".csv")
        self.trigger_column = trigger_column and self.is_csv
        self.last_raw: Optional[int] = None
        self.ext_ticks = 0
        self.handle = open(path, "w", encoding="utf-8", newline="")
        if self.is_csv:
            self.writer = csv.writer(self.handle)
            header = ["timestamp_s", "id", "ext", "fd", "brs", "dlc", "data"]
            if self.trigger_column:
                header.append("trigger")
            self.writer.writerow(tuple(header))
        else:
            self.writer = None

    def _seconds(self, raw: int) -> float:
        raw &= 0xFFFFFFFF
        if self.last_raw is None:
            self.ext_ticks = raw
        else:
            delta = ((raw - self.last_raw + 0x80000000) & 0xFFFFFFFF) - \
                0x80000000
            self.ext_ticks += delta
        self.last_raw = raw
        return self.ext_ticks / float(self.nominal_bps)

    def write(self, frame: Frame, trigger: bool = False) -> None:
        seconds = self._seconds(frame.timestamp)
        dlc = frame.dlc
        if dlc is None:
            dlc = dlc_from_len(len(frame.data)) if not frame.rtr else 0

        if self.is_csv:
            assert self.writer is not None
            row = [
                f"{seconds:.6f}",
                f"0x{frame.id:X}",
                int(frame.ext),
                int(frame.fd),
                int(frame.brs),
                dlc,
                frame.data.hex().upper(),
            ]
            if self.trigger_column:
                row.append(int(trigger))
            self.writer.writerow(tuple(row))
            return

        # candump -L 风格：标准 ID 3 位、扩展 8 位；FD 用 "##<flags><data>"，
        # flags bit0 = BRS、bit1 = ESI。经典 RTR 用 "id#R"。
        id_text = f"{frame.id:0{8 if frame.ext else 3}X}"
        if frame.rtr:
            line = f"({seconds:.6f}) {self.interface} {id_text}#R"
        elif frame.fd:
            flags = (1 if frame.brs else 0) | (2 if frame.esi else 0)
            line = (
                f"({seconds:.6f}) {self.interface} "
                f"{id_text}##{flags:X}{frame.data.hex().upper()}"
            )
        else:
            line = (
                f"({seconds:.6f}) {self.interface} "
                f"{id_text}#{frame.data.hex().upper()}"
            )
        if trigger:
            self.handle.write(f"# TRIGGER {line}\n")
        self.handle.write(line + "\n")

    def write_comment(self, text: str) -> None:
        """写入一行注释；CSV 与 ASC 都以 '#' 开头，便于人工/工具忽略。"""
        self.handle.write(f"# {text}\n")

    def close(self) -> None:
        if not self.handle.closed:
            self.handle.close()

    def __enter__(self) -> "FrameRecorder":
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()


class TriggerRecorder:
    """触发录制：pre 帧环形缓冲 + 触发点标注 + post 帧计数。

    触发前只把帧留在内存 deque 中；触发时才创建输出文件并先写 pre 帧。
    post 帧在触发后到达时立即写入，收满 post 帧即关闭文件。若一直未触发，
    不创建文件。CSV 增加 `trigger` 列（触发帧为 1）；错误/BUS-OFF 触发时
    写一行 `# TRIGGER ...` 注释。
    """

    def __init__(self, path: str, nominal_bps: int, trigger_on: str,
                 trigger_id: Optional[int] = None,
                 trigger_mask: Optional[int] = None,
                 pre: int = 0, post: int = 0) -> None:
        if trigger_on not in ("id", "error", "busoff"):
            raise ProtocolError(f"未知触发条件: {trigger_on}")
        if trigger_on == "id" and trigger_id is None:
            raise ProtocolError("--trigger-on id 需要 --trigger-id")
        if trigger_mask is None and trigger_id is not None:
            trigger_mask = 0x7FF if trigger_id <= 0x7FF else 0x1FFFFFFF
        self.path = path
        self.nominal_bps = nominal_bps
        self.trigger_on = trigger_on
        self.trigger_id = trigger_id
        self.trigger_mask = trigger_mask
        self.pre_limit = max(0, pre)
        self.post_limit = max(0, post)
        self.post_remaining = self.post_limit
        self.pre_frames: Deque[Frame] = deque()
        self.recorder: Optional[FrameRecorder] = None
        self.triggered = False
        self.done = False
        self.trigger_reason = ""
        self.trigger_ts_ms: Optional[int] = None
        self.frames_written = 0
        self.post_frames_written = 0

    def _open(self) -> None:
        self.recorder = FrameRecorder(
            self.path, self.nominal_bps, trigger_column=True
        )

    def _write(self, frame: Frame, trigger: bool = False) -> None:
        assert self.recorder is not None
        self.recorder.write(frame, trigger=trigger)
        self.frames_written += 1

    def _remember(self, frame: Frame) -> None:
        if self.pre_limit <= 0:
            return
        self.pre_frames.append(frame)
        while len(self.pre_frames) > self.pre_limit:
            self.pre_frames.popleft()

    def _id_matches(self, frame: Frame) -> bool:
        assert self.trigger_id is not None
        assert self.trigger_mask is not None
        return (frame.id & self.trigger_mask) == (
            self.trigger_id & self.trigger_mask
        )

    def _flush_pre(self) -> None:
        for frame in self.pre_frames:
            self._write(frame)
        self.pre_frames.clear()

    def _trigger_frame(self, frame: Frame) -> None:
        self.triggered = True
        self.trigger_reason = f"id=0x{frame.id:X}"
        self._open()
        self._flush_pre()
        self._write(frame, trigger=True)
        if self.post_limit <= 0:
            self._finish()

    def _trigger_error(self, record: Dict[str, Any]) -> None:
        self.triggered = True
        self.trigger_reason = f"error:{record['event_name']}"
        self.trigger_ts_ms = int(record["timestamp"])
        self._open()
        self._flush_pre()
        assert self.recorder is not None
        self.recorder.write_comment(
            "TRIGGER "
            f"reason={self.trigger_reason} "
            f"bus_state={record['bus_state_name']} "
            f"tec={record['tec']} rec={record['rec']} "
            f"ts_ms={record['timestamp']}"
        )
        if self.post_limit <= 0:
            self._finish()

    def _write_post(self, frame: Frame) -> None:
        self._write(frame)
        self.post_frames_written += 1
        self.post_remaining -= 1
        if self.post_remaining <= 0:
            self._finish()

    def _finish(self) -> None:
        if self.recorder is not None:
            self.recorder.close()
        self.done = True

    def handle_record(self, record: Dict[str, Any]) -> None:
        if self.done:
            return

        kind = record["type"]
        if kind == "rx":
            for frame in record["frames"]:
                if self.done:
                    break
                if self.triggered:
                    self._write_post(frame)
                elif self.trigger_on == "id" and self._id_matches(frame):
                    self._trigger_frame(frame)
                else:
                    self._remember(frame)
            return

        if kind == "error_event" and not self.triggered:
            name = record["event_name"]
            if self.trigger_on == "error" or (
                self.trigger_on == "busoff" and name == "bus_off"
            ):
                self._trigger_error(record)

    def close(self) -> None:
        if self.recorder is not None and not self.recorder.handle.closed:
            self.recorder.close()
        self.done = True

    def summary(self) -> Dict[str, Any]:
        return {
            "triggered": self.triggered,
            "reason": self.trigger_reason,
            "frames_written": self.frames_written,
            "post_frames_written": self.post_frames_written,
            "path": self.path,
        }


# ---------------------------------------------------------------------------
# 回放（CSV / candump -L 风格 ASC）
# ---------------------------------------------------------------------------


@dataclass
class ReplayItem:
    """录制文件中的一帧：time_s 为文件时间轴（秒），不参与 TX 线格式。"""

    time_s: float
    frame: Frame


def _replay_hex_int(text: str, path: str, lineno: int, what: str) -> int:
    value = text.strip()
    if not value:
        raise ProtocolError(f"{path}:{lineno}: {what} 为空")
    try:
        return int(value, 16)
    except ValueError:
        raise ProtocolError(
            f"{path}:{lineno}: {what} 不是十六进制: {text!r}"
        ) from None


def _replay_data(text: str, path: str, lineno: int) -> bytes:
    cleaned = text.strip().replace(" ", "").replace(":", "")
    if cleaned.lower().startswith("0x"):
        cleaned = cleaned[2:]
    if len(cleaned) % 2 != 0:
        raise ProtocolError(
            f"{path}:{lineno}: 数据需要偶数个十六进制字符: {text!r}"
        )
    try:
        return bytes.fromhex(cleaned)
    except ValueError:
        raise ProtocolError(
            f"{path}:{lineno}: 数据不是十六进制: {text!r}"
        ) from None


def _replay_bool(text: str, path: str, lineno: int, column: str) -> bool:
    value = text.strip().lower()
    if value in ("1", "true", "yes", "t"):
        return True
    if value in ("", "0", "false", "no", "f"):
        return False
    raise ProtocolError(
        f"{path}:{lineno}: 列 {column} 不是布尔值: {text!r}"
    )


def _replay_timestamp(text: str, path: str, lineno: int) -> float:
    try:
        value = float(text.strip())
    except ValueError:
        raise ProtocolError(
            f"{path}:{lineno}: 时间戳不是数字: {text!r}"
        ) from None
    if not math.isfinite(value) or value < 0.0:
        raise ProtocolError(f"{path}:{lineno}: 时间戳无效: {text!r}")
    return value


def _replay_dlc(text: str, path: str, lineno: int) -> int:
    value = text.strip()
    if value.lower().startswith("0x"):
        try:
            return int(value, 16)
        except ValueError:
            pass
    try:
        return int(value, 10)
    except ValueError:
        raise ProtocolError(
            f"{path}:{lineno}: DLC 不是整数: {text!r}"
        ) from None


def _check_replay_order(items: Sequence[ReplayItem], path: str) -> None:
    for prev, cur in zip(items, items[1:]):
        if cur.time_s < prev.time_s:
            raise ProtocolError(
                f"{path}: 时间戳倒退: {prev.time_s:.6f} -> "
                f"{cur.time_s:.6f}"
            )


def load_replay_csv(path: str) -> List[ReplayItem]:
    """读取本工具 FrameRecorder 的 CSV，也接受同名列的外部 CSV。

    必需列：timestamp_s,id,data；可选列：ext,fd,brs,rtr,esi,dlc。
    """
    items: List[ReplayItem] = []
    try:
        handle = open(path, "r", encoding="utf-8-sig", newline="")
    except OSError as exc:
        raise ProtocolError(f"无法读取回放文件 {path}: {exc}") from None

    with handle:
        reader = csv.reader(handle)
        header: Optional[List[str]] = None
        try:
            for row in reader:
                if not row:
                    continue
                if row[0].lstrip().startswith("#"):
                    continue
                if header is None:
                    header = [cell.strip().lower() for cell in row]
                    missing = [
                        name
                        for name in ("timestamp_s", "id", "data")
                        if name not in header
                    ]
                    if missing:
                        raise ProtocolError(
                            f"{path}:{reader.line_num}: CSV 缺少列 "
                            f"{', '.join(missing)}"
                        )
                    continue
                if len(row) != len(header):
                    raise ProtocolError(
                        f"{path}:{reader.line_num}: CSV 列数 {len(row)} "
                        f"与表头 {len(header)} 不一致"
                    )
                values = dict(zip(header, row))
                line = reader.line_num
                time_s = _replay_timestamp(values["timestamp_s"], path, line)
                frame_id = _replay_hex_int(values["id"], path, line, "id")
                data = _replay_data(values["data"], path, line)

                if values.get("ext", "").strip():
                    ext = _replay_bool(values["ext"], path, line, "ext")
                else:
                    ext = frame_id > 0x7FF
                if values.get("fd", "").strip():
                    fd = _replay_bool(values["fd"], path, line, "fd")
                else:
                    fd = len(data) > 8
                rtr = _replay_bool(values.get("rtr", ""), path, line, "rtr")
                esi = _replay_bool(values.get("esi", ""), path, line, "esi")
                brs = _replay_bool(values.get("brs", ""), path, line, "brs")
                if rtr and data:
                    raise ProtocolError(
                        f"{path}:{line}: RTR 帧不能带数据"
                    )
                dlc = None
                if values.get("dlc", "").strip():
                    dlc = _replay_dlc(values["dlc"], path, line)

                frame = Frame(
                    id=frame_id,
                    data=data,
                    ext=ext,
                    fd=fd,
                    brs=brs,
                    rtr=rtr,
                    esi=esi,
                    dlc=dlc,
                )
                try:
                    _validate_frame(frame)
                except ProtocolError as exc:
                    raise ProtocolError(f"{path}:{line}: {exc}") from None
                items.append(ReplayItem(time_s, frame))
        except csv.Error as exc:
            raise ProtocolError(
                f"{path}:{reader.line_num}: CSV 解析失败: {exc}"
            ) from None

    if not items:
        raise ProtocolError(f"{path}: 没有可回放的帧")
    _check_replay_order(items, path)
    return items


_ASC_LINE_RE = re.compile(r"^\s*\(([0-9]+(?:\.[0-9]+)?)\)\s+(.+?)\s*$")


def load_replay_asc(path: str) -> List[ReplayItem]:
    """读取 candump -L 风格 ASC：`(1.234567) can0 123#1122`。

    - `id#data`：经典帧；数据长度 > 8 时自动视为 FD；
    - `id##<flags><data>`：FD，flags bit0=BRS、bit1=ESI；
    - `id#R`：远程帧（DLC 无记录，回放时按 8 处理）。
    """
    items: List[ReplayItem] = []
    try:
        handle = open(path, "r", encoding="utf-8-sig")
    except OSError as exc:
        raise ProtocolError(f"无法读取回放文件 {path}: {exc}") from None

    with handle:
        for lineno, raw_line in enumerate(handle, 1):
            text = raw_line.strip()
            if not text or text.startswith("#"):
                continue
            match = _ASC_LINE_RE.match(raw_line)
            if match is None:
                raise ProtocolError(f"{path}:{lineno}: 无法解析 ASC 行: {text!r}")
            time_s = _replay_timestamp(match.group(1), path, lineno)
            fields = match.group(2).split()
            if len(fields) == 1:
                token = fields[0]
            elif len(fields) == 2 and "#" not in fields[0]:
                token = fields[1]
            else:
                raise ProtocolError(
                    f"{path}:{lineno}: ASC 行字段过多或缺少接口名: {text!r}"
                )
            if "#" not in token:
                raise ProtocolError(
                    f"{path}:{lineno}: ASC 帧缺少 '#' 分隔符: {token!r}"
                )

            id_text, payload = token.split("#", 1)
            frame_id = _replay_hex_int(id_text, path, lineno, "id")
            ext = len(id_text) > 3 or frame_id > 0x7FF

            if payload.startswith("#"):
                fd_payload = payload[1:]
                if not fd_payload:
                    raise ProtocolError(f"{path}:{lineno}: FD 帧缺少 flags")
                try:
                    flags = int(fd_payload[0], 16)
                except ValueError:
                    raise ProtocolError(
                        f"{path}:{lineno}: FD flags 不是十六进制: "
                        f"{fd_payload[0]!r}"
                    ) from None
                if flags & ~0x3:
                    raise ProtocolError(
                        f"{path}:{lineno}: 未知 FD flags 0x{flags:X}"
                    )
                data = _replay_data(fd_payload[1:], path, lineno)
                frame = Frame(
                    id=frame_id,
                    data=data,
                    ext=ext,
                    fd=True,
                    brs=bool(flags & 0x1),
                    esi=bool(flags & 0x2),
                )
            elif payload.upper() == "R":
                frame = Frame(id=frame_id, ext=ext, rtr=True, dlc=8)
            else:
                data = _replay_data(payload, path, lineno)
                frame = Frame(
                    id=frame_id,
                    data=data,
                    ext=ext,
                    fd=len(data) > 8,
                )

            try:
                _validate_frame(frame)
            except ProtocolError as exc:
                raise ProtocolError(f"{path}:{lineno}: {exc}") from None
            items.append(ReplayItem(time_s, frame))

    if not items:
        raise ProtocolError(f"{path}: 没有可回放的帧")
    _check_replay_order(items, path)
    return items


def load_replay_file(path: str) -> List[ReplayItem]:
    lower = path.lower()
    if lower.endswith(".csv"):
        return load_replay_csv(path)
    if lower.endswith(".asc"):
        return load_replay_asc(path)
    raise ProtocolError("回放文件只支持 .csv 或 .asc")


def plan_replay_batches(
    items: Sequence[ReplayItem],
    rate: float = 1.0,
    no_timing: bool = False,
    max_batch: int = MAX_BATCH,
    window_s: float = REPLAY_BATCH_WINDOW_S,
) -> List[Tuple[float, List[Frame]]]:
    """把回放帧分成 TX 批次，并计算每批的目标发送时刻（秒，相对起点）。

    - rate 为倍速（2.0 = 两倍速）；
    - no_timing=True 时所有目标时刻为 0，仅按 max_batch 分组；
    - 组内目标时刻跨度不超过 window_s，整批在最后一帧的目标时刻发送，
      因此组内最早帧最多晚到 window_s。
    """
    if not items:
        raise ProtocolError("回放文件没有帧")
    if not math.isfinite(rate) or rate <= 0.0:
        raise ProtocolError(f"回放倍速必须为正数: {rate!r}")
    if max_batch < 1:
        raise ProtocolError(f"批量上限必须 >= 1: {max_batch}")
    if window_s < 0.0:
        raise ProtocolError(f"批量窗口不能为负: {window_s}")

    base = items[0].time_s
    if no_timing:
        targets = [0.0 for _ in items]
    else:
        targets = [(item.time_s - base) / rate for item in items]

    batches: List[Tuple[float, List[Frame]]] = []
    index = 0
    while index < len(items):
        group_start = targets[index]
        frames = [items[index].frame]
        last_target = targets[index]
        next_index = index + 1
        while next_index < len(items) and len(frames) < max_batch:
            if targets[next_index] - group_start > window_s + 1e-12:
                break
            frames.append(items[next_index].frame)
            last_target = targets[next_index]
            next_index += 1
        batches.append((last_target, frames))
        index = next_index
    return batches


def run_replay(
    link: "JuxiCanfd",
    items: Sequence[ReplayItem],
    rate: float = 1.0,
    no_timing: bool = False,
    loop: bool = False,
    max_loops: Optional[int] = None,
    on_record: Optional[Callable[[Dict[str, Any]], None]] = None,
    should_stop: Optional[Callable[[], bool]] = None,
    clock: Callable[[], float] = time.monotonic,
    sleep: Callable[[float], None] = time.sleep,
) -> Dict[str, Any]:
    """按时间轴向设备发送 TX 批量；返回汇总统计。

    clock/sleep/max_loops 可注入，便于 --self-test 在不睡眠的情况下验证
    批次划分与循环逻辑。KeyboardInterrupt 会被捕获并写入 interrupted。
    """
    if max_loops is not None and max_loops < 1:
        raise ProtocolError(f"max_loops 必须 >= 1: {max_loops}")
    batches = plan_replay_batches(items, rate, no_timing)
    summary: Dict[str, Any] = {
        "frames_sent": 0,
        "batches_sent": 0,
        "loops": 0,
        "tx_completed": 0,
        "tx_dropped": 0,
        "errors": 0,
        "error_events": 0,
        "rx_frames": 0,
        "interrupted": False,
        "stopped": False,
        "duration_s": batches[-1][0] if batches else 0.0,
        "elapsed_s": 0.0,
    }
    start = clock()

    def handle(records: Iterable[Dict[str, Any]]) -> None:
        for record in records:
            kind = record["type"]
            if kind == "tx_done":
                summary["tx_completed"] += record["completed"]
                summary["tx_dropped"] += record["dropped"]
            elif kind == "error":
                summary["errors"] += 1
            elif kind == "error_event":
                summary["error_events"] += 1
            elif kind == "rx":
                summary["rx_frames"] += len(record["frames"])
            if on_record is not None:
                on_record(record)

    def stopped() -> bool:
        return bool(should_stop is not None and should_stop())

    def wait_until(deadline: float) -> bool:
        while True:
            handle(link.poll())
            if stopped():
                return False
            now = clock()
            if now >= deadline:
                return True
            sleep(min(0.005, max(0.0, deadline - now)))

    aborted = False
    try:
        while True:
            if stopped():
                aborted = True
                break
            loop_start = clock()
            for target, frames in batches:
                if stopped():
                    aborted = True
                    break
                if not no_timing and not wait_until(loop_start + target):
                    aborted = True
                    break
                try:
                    link.send_tx(frames)
                except OSError as exc:
                    raise ProtocolError(f"回放写串口失败: {exc}") from None
                summary["frames_sent"] += len(frames)
                summary["batches_sent"] += 1
                handle(link.poll())
            summary["loops"] += 1
            if aborted or not loop:
                break
            if max_loops is not None and summary["loops"] >= max_loops:
                break
            if not no_timing and batches[-1][0] > 0.0:
                if not wait_until(loop_start + batches[-1][0]):
                    aborted = True
                    break
            handle(link.poll())
    except KeyboardInterrupt:
        summary["interrupted"] = True
    finally:
        try:
            handle(link.poll())
        except OSError:
            pass
        summary["elapsed_s"] = clock() - start

    if aborted:
        summary["stopped"] = True
    return summary


# ---------------------------------------------------------------------------
# 参数解析 / 输出
# ---------------------------------------------------------------------------


def parse_frame_spec(spec: str) -> Frame:
    """解析 ID#DATA（简化格式）。

    - ID 为十六进制；> 0x7FF 时自动按扩展帧处理
    - DATA 为偶数长度十六进制；空表示 0 字节
    - ID#R 表示 RTR，DLC 固定 8
    """
    if "#" not in spec:
        raise ProtocolError(f"帧格式应为 ID#DATA: {spec!r}")

    id_text, data_text = spec.split("#", 1)
    try:
        frame_id = int(id_text, 16)
    except ValueError:
        raise ProtocolError(f"ID 不是十六进制: {id_text!r}") from None

    if data_text.upper() == "R":
        return Frame(id=frame_id, ext=frame_id > 0x7FF, rtr=True, dlc=8)

    if len(data_text) % 2 != 0:
        raise ProtocolError(f"DATA 需要偶数个十六进制字符: {data_text!r}")
    try:
        data = bytes.fromhex(data_text)
    except ValueError:
        raise ProtocolError(f"DATA 不是十六进制: {data_text!r}") from None

    return Frame(
        id=frame_id,
        data=data,
        ext=frame_id > 0x7FF,
        fd=len(data) > 8,
    )


def parse_filter_spec(spec: str, extended: bool) -> Tuple[int, int]:
    """解析 ID:MASK（十六进制，允许 0x 前缀）。"""
    if ":" not in spec:
        raise ProtocolError(f"过滤器格式应为 ID:MASK: {spec!r}")
    id_text, mask_text = spec.split(":", 1)
    try:
        filter_id = int(id_text, 16)
        mask = int(mask_text, 16)
    except ValueError:
        raise ProtocolError(f"过滤器不是十六进制: {spec!r}") from None

    limit = 0x1FFFFFFF if extended else 0x7FF
    if not 0 <= filter_id <= limit or not 0 <= mask <= limit:
        raise ProtocolError(
            f"{'扩展' if extended else '标准'}过滤器 ID/mask 必须在 "
            f"0..0x{limit:X}"
        )
    return filter_id, mask


def parse_trigger_spec(spec: str) -> Tuple[int, int]:
    """解析触发 ID[:MASK]（十六进制）。

    未给 MASK 时按 ID 宽度选择全 1 掩码；给定 MASK 时按
    `(frame.id & mask) == (trigger_id & mask)` 匹配。
    """
    if ":" in spec:
        id_text, mask_text = spec.split(":", 1)
    else:
        id_text, mask_text = spec, None
    try:
        trigger_id = int(id_text, 16)
        mask = (int(mask_text, 16) if mask_text is not None else None)
    except ValueError:
        raise ProtocolError(f"触发 ID 不是十六进制: {spec!r}") from None

    if trigger_id < 0 or trigger_id > 0x1FFFFFFF:
        raise ProtocolError("触发 ID 必须在 0..0x1FFFFFFF")
    if mask is None:
        mask = 0x7FF if trigger_id <= 0x7FF else 0x1FFFFFFF
    if mask < 0 or mask > 0x1FFFFFFF:
        raise ProtocolError("触发 MASK 必须在 0..0x1FFFFFFF")
    return trigger_id, mask


def _parse_json_frame(obj: Dict[str, Any]) -> Frame:
    if "id" not in obj:
        raise ProtocolError("JSON 帧缺少 id")

    raw_id = obj["id"]
    frame_id = int(raw_id, 0) if isinstance(raw_id, str) else int(raw_id)

    raw_data = obj.get("data", "")
    if isinstance(raw_data, str):
        text = raw_data.strip()
        if text.lower().startswith("0x"):
            text = text[2:]
        if len(text) % 2 != 0:
            raise ProtocolError(f"data 需要偶数个十六进制字符: {raw_data!r}")
        data = bytes.fromhex(text)
    elif isinstance(raw_data, (list, tuple)):
        data = bytes(int(x) for x in raw_data)
    else:
        raise ProtocolError("data 必须是十六进制字符串或整数数组")

    frame = Frame(
        id=frame_id,
        data=data,
        ext=bool(obj.get("ext", False)),
        fd=bool(obj.get("fd", False)),
        brs=bool(obj.get("brs", False)),
        rtr=bool(obj.get("rtr", False)),
        esi=bool(obj.get("esi", False)),
        timestamp=int(obj.get("timestamp", 0)),
        has_timestamp=bool(obj.get("ts", obj.get("has_timestamp", False))),
        dlc=int(obj["dlc"]) if "dlc" in obj else None,
    )

    if len(data) > 8:
        frame.fd = True
    if frame_id > 0x7FF:
        frame.ext = True

    return frame


def load_json_frames(text: str) -> List[Frame]:
    if text.startswith("@"):
        with open(text[1:], "r", encoding="utf-8") as handle:
            text = handle.read()

    parsed = json.loads(text)
    if isinstance(parsed, dict):
        parsed = parsed.get("frames", [parsed])
    if not isinstance(parsed, list):
        raise ProtocolError("JSON 顶层必须是数组或包含 frames 的对象")

    return [_parse_json_frame(obj) for obj in parsed]


def format_frame(frame: Frame, nominal_bitrate: int = 0) -> str:
    flags = []
    for name, value in (
        ("ext", frame.ext),
        ("fd", frame.fd),
        ("brs", frame.brs),
        ("rtr", frame.rtr),
        ("esi", frame.esi),
    ):
        if value:
            flags.append(name)

    dlc = frame.dlc
    if dlc is None:
        dlc = dlc_from_len(len(frame.data)) if not frame.rtr else 0

    data_hex = " ".join(f"{b:02X}" for b in frame.data)
    parts = [
        f"id=0x{frame.id:0{8 if frame.ext else 3}X}",
        f"dlc={dlc}",
        f"len={len(frame.data)}",
    ]
    if flags:
        parts.append("flags=" + ",".join(flags))
    parts.append(f"data=[{data_hex}]")

    if frame.has_timestamp or frame.timestamp:
        parts.append(f"ts={frame.timestamp}")
        if nominal_bitrate > 0:
            parts.append(
                f"ts_us={frame.timestamp * 1_000_000 // nominal_bitrate}"
            )

    return " ".join(parts)


def format_record(record: Dict[str, Any], show_hex: bool = False,
                  nominal_bitrate: int = 0) -> str:
    kind = record["type"]
    suffix = ""
    if show_hex:
        suffix = f" raw={record['raw'].hex(' ')}"

    if kind == "rx":
        lines = [f"RX   {format_frame(f, nominal_bitrate)}{suffix}"
                 for f in record["frames"]]
        return "\n".join(lines)

    if kind == "tx_batch":
        lines = [f"TX   {format_frame(f, nominal_bitrate)}{suffix}"
                 for f in record["frames"]]
        return "\n".join(lines)

    if kind == "tx_done":
        return (
            f"TX-DONE completed={record['completed']} "
            f"dropped={record['dropped']}{suffix}"
        )

    if kind == "stats":
        stats = record["stats"]
        return (
            "STATS "
            f"tx_frames={stats['tx_frames']} rx_frames={stats['rx_frames']} "
            f"rx_pool_drop={stats['rx_pool_drop']} "
            f"rx_enqueue_drop={stats['rx_enqueue_drop']} "
            f"rx_fifo_lost={stats['rx_fifo_lost']} "
            f"bus_off={stats['bus_off_count']}{suffix}"
        )

    if kind == "error":
        return f"ERROR code={record['code']} ({record['name']}){suffix}"

    if kind == "enter":
        return f"MODE enter{v_suffix(record)}{suffix}"
    if kind == "exit":
        return f"MODE exit{suffix}"
    if kind == "stats_query":
        return f"STATS-QUERY{suffix}"

    if kind == "autobaud":
        rate = record["rate_code"]
        if rate == AUTOBAUD_NONE:
            rate_text = "none"
        elif rate < len(AUTOBAUD_RATES):
            rate_text = f"{rate} ({AUTOBAUD_RATES[rate]} bps)"
        else:
            rate_text = f"invalid({rate})"
        return (
            f"AUTOBAUD rate={rate_text} detected={record['detected']} "
            f"elapsed_ms={record['elapsed_ms']}{suffix}"
        )

    if kind == "autobaud_request":
        return f"AUTOBAUD-REQ timeout_ms={record['timeout_ms']}{suffix}"

    if kind in ("filter_request", "filter_ack"):
        label = "FILTER-REQ" if kind == "filter_request" else "FILTER-ACK"
        return (
            f"{label} std=0x{record['std_id']:X}:0x{record['std_mask']:X} "
            f"ext=0x{record['ext_id']:X}:0x{record['ext_mask']:X}{suffix}"
        )

    if kind in ("error_event", "error_ack"):
        label = "ERR-EVT" if kind == "error_event" else "ERR-ACK"
        return (
            f"{label} type={record['event_name']} "
            f"bus_state={record['bus_state_name']} "
            f"tec={record['tec']} rec={record['rec']} "
            f"ts_ms={record['timestamp']}{suffix}"
        )

    if kind == "bus_stats":
        stats = record["stats"]
        fields = " ".join(f"{key}={stats[key]}" for key in BUS_STATS_KEYS)
        return (
            f"BUS-STATS state={stats['bus_state_name']} "
            f"tec={stats['tec']} rec={stats['rec']} {fields}{suffix}"
        )

    if kind == "bus_stats_query":
        return f"BUS-STATS-QUERY{suffix}"

    if kind == "timesync":
        return (
            f"TIMESYNC device_tick={record['device_tick']} "
            f"device_ms={record['device_ms']} "
            f"host_ms_echo={record['host_ms_echo']}{suffix}"
        )

    if kind == "timesync_request":
        return f"TIMESYNC-REQ host_ms={record['host_ms']}{suffix}"

    if kind == "device_info_query":
        return f"DEVICE-INFO-QUERY{suffix}"

    if kind == "device_info":
        return (
            f"DEVICE-INFO reset={record['reset_cause_name']} "
            f"(0x{record['reset_cause']:02X}) "
            f"primary={record['reset_cause_primary']} "
            f"iwdg={int(record['iwdg_enabled'])} "
            f"fw={record['fw_version']} "
            f"heap={record['heap_free']}/{record['heap_min']} "
            f"stack_canrx={record['stack_canrx']} "
            f"stack_usbrx={record['stack_usbrx']} "
            f"uptime_ms={record['uptime_ms']}{suffix}"
        )

    if kind == "uart_stats_query":
        return f"UART-STATS-QUERY{suffix}"

    if kind == "uart_flow_request":
        return f"UART-FLOW-REQ mode={record['mode_name']}{suffix}"

    if kind == "uart_flow":
        return f"UART-FLOW mode={record['mode_name']}{suffix}"

    if kind == "uart_stats":
        return (
            f"UART-STATS baud={record['baud']} "
            f"rx_drop={record['rx_drop']} tx_drop={record['tx_drop']} "
            f"errors={record['uart_errors']} "
            f"bridge_defer={record['bridge_defer']} "
            f"bridge_drop={record['bridge_drop']} "
            f"rx_avail={record['rx_available']}/{record['rx_ring_size']} "
            f"tx_free={record['tx_free']}/{record['tx_ring_size']} "
            f"flow={record['flow_control']}{suffix}"
        )

    return f"UNKNOWN {record}{suffix}"


def v_suffix(record: Dict[str, Any]) -> str:
    proto = record.get("proto")
    return f" v{proto}" if proto else ""


# ---------------------------------------------------------------------------
# JSON Lines / 实时视图输出
# ---------------------------------------------------------------------------


def _frame_dlc(frame: Frame) -> int:
    dlc = frame.dlc
    if dlc is None:
        dlc = dlc_from_len(len(frame.data)) if not frame.rtr else 8
    return dlc


def _frame_to_json(frame: Frame, nominal_bitrate: int,
                   kind: str = "rx") -> Dict[str, Any]:
    obj: Dict[str, Any] = {
        "type": kind,
        "id": frame.id,
        "ext": frame.ext,
        "fd": frame.fd,
        "brs": frame.brs,
        "rtr": frame.rtr,
        "esi": frame.esi,
        "dlc": _frame_dlc(frame),
        "data": frame.data.hex().upper(),
    }
    if frame.has_timestamp:
        obj["timestamp"] = frame.timestamp
        if nominal_bitrate > 0:
            obj["t"] = frame.timestamp / float(nominal_bitrate)
    return obj


def record_to_json(record: Dict[str, Any],
                   nominal_bitrate: int = 0) -> List[Dict[str, Any]]:
    """把一条解码记录转换为 0..N 个 JSON Lines 对象。

    RX 记录可能包含多帧（设备当前 count=1，但协议允许 1..4），
    每帧输出一行，便于脚本逐行处理。
    """
    kind = record["type"]

    if kind in ("rx", "tx_batch"):
        frame_kind = "rx" if kind == "rx" else "tx"
        return [
            _frame_to_json(frame, nominal_bitrate, frame_kind)
            for frame in record["frames"]
        ]

    if kind == "stats":
        obj: Dict[str, Any] = {"type": "stats"}
        obj.update(record["stats"])
        return [obj]

    if kind == "bus_stats":
        stats = record["stats"]
        obj = {
            "type": "bus_stats",
            "state": stats["bus_state_name"],
            "bus_state_code": stats["bus_state"],
            "tec": stats["tec"],
            "rec": stats["rec"],
        }
        for key in BUS_STATS_KEYS:
            obj[key] = stats.get(key, 0)
        return [obj]

    if kind in ("error_event", "error_ack"):
        return [
            {
                "type": kind,
                "event": record["event_name"],
                "event_code": record["event"],
                "bus_state": record["bus_state_name"],
                "bus_state_code": record["bus_state"],
                "tec": record["tec"],
                "rec": record["rec"],
                "timestamp": record["timestamp"],
            }
        ]

    if kind == "error":
        return [
            {
                "type": "error",
                "code": record["code"],
                "name": record["name"],
            }
        ]

    if kind == "tx_done":
        return [
            {
                "type": "tx_done",
                "completed": record["completed"],
                "dropped": record["dropped"],
            }
        ]

    if kind == "autobaud":
        return [
            {
                "type": "autobaud",
                "rate_code": record["rate_code"],
                "detected": record["detected"],
                "elapsed_ms": record["elapsed_ms"],
            }
        ]

    if kind == "autobaud_request":
        return [{"type": "autobaud_request", "timeout_ms": record["timeout_ms"]}]

    if kind in ("filter_request", "filter_ack"):
        return [
            {
                "type": kind,
                "std_id": record["std_id"],
                "std_mask": record["std_mask"],
                "ext_id": record["ext_id"],
                "ext_mask": record["ext_mask"],
            }
        ]

    if kind == "timesync":
        return [
            {
                "type": "timesync",
                "device_tick": record["device_tick"],
                "device_ms": record["device_ms"],
                "host_ms_echo": record["host_ms_echo"],
            }
        ]

    if kind == "timesync_request":
        return [{"type": "timesync_request", "host_ms": record["host_ms"]}]

    if kind == "device_info":
        return [
            {
                "type": "device_info",
                "reset_cause": record["reset_cause"],
                "reset_cause_names": record["reset_cause_names"],
                "reset_cause_primary": record["reset_cause_primary"],
                "iwdg_enabled": record["iwdg_enabled"],
                "fw_version": record["fw_version"],
                "heap_free": record["heap_free"],
                "heap_min": record["heap_min"],
                "stack_canrx": record["stack_canrx"],
                "stack_usbrx": record["stack_usbrx"],
                "uptime_ms": record["uptime_ms"],
            }
        ]

    if kind == "device_info_query":
        return [{"type": "device_info_query"}]

    if kind == "uart_stats":
        return [
            {
                "type": "uart_stats",
                "baud": record["baud"],
                "rx_drop": record["rx_drop"],
                "tx_drop": record["tx_drop"],
                "uart_errors": record["uart_errors"],
                "bridge_defer": record["bridge_defer"],
                "bridge_drop": record["bridge_drop"],
                "rx_available": record["rx_available"],
                "tx_free": record["tx_free"],
                "rx_ring_size": record["rx_ring_size"],
                "tx_ring_size": record["tx_ring_size"],
                "flow_control": record["flow_control"],
                "flow_flags": record["flow_flags"],
            }
        ]

    if kind == "uart_stats_query":
        return [{"type": "uart_stats_query"}]

    if kind == "uart_flow":
        return [
            {
                "type": "uart_flow",
                "mode": record["mode"],
                "mode_name": record["mode_name"],
            }
        ]

    if kind == "uart_flow_request":
        return [
            {
                "type": "uart_flow_request",
                "mode": record["mode"],
                "mode_name": record["mode_name"],
            }
        ]

    if kind == "enter":
        return [{"type": "enter", "proto": record.get("proto", 0)}]

    return [{"type": kind}]


def _live_id(frame: Frame) -> str:
    return f"0x{frame.id:0{8 if frame.ext else 3}X}"


def _live_frame_type(frame: Frame) -> str:
    flags = [
        name
        for name, value in (
            ("EXT", frame.ext),
            ("FD", frame.fd),
            ("BRS", frame.brs),
            ("RTR", frame.rtr),
            ("ESI", frame.esi),
        )
        if value
    ]
    return "RX" + (("/" + "+".join(flags)) if flags else "")


def _live_emphasis(text: str, color: bool) -> str:
    if color:
        return f"\033[1;31m{text}\033[0m"
    return f"!! {text} !!"


def format_live_record(record: Dict[str, Any], elapsed_s: float,
                       color: bool = False) -> List[str]:
    """紧凑实时视图：`时间 帧类型 ID DLC 数据`，每个 RX 帧一行。"""
    stamp = f"{elapsed_s:9.3f}"
    kind = record["type"]

    if kind == "rx":
        lines = []
        for frame in record["frames"]:
            dlc = _frame_dlc(frame)
            if frame.rtr:
                data = "<remote>"
            elif frame.data:
                data = " ".join(f"{byte:02X}" for byte in frame.data)
            else:
                data = "-"
            lines.append(
                f"{stamp} {_live_frame_type(frame):<14} "
                f"{_live_id(frame):>10} DLC={dlc:<2} {data}"
            )
        return lines

    if kind in ("error_event", "error_ack"):
        name = record["event_name"]
        label = "BUS-OFF" if name == "bus_off" else f"ERR {name}"
        message = (
            f"{label} bus_state={record['bus_state_name']} "
            f"tec={record['tec']} rec={record['rec']} "
            f"ts_ms={record['timestamp']}"
        )
        return [f"{stamp} {_live_emphasis(message, color)}"]

    if kind == "error":
        message = f"ERROR code={record['code']} ({record['name']})"
        return [f"{stamp} {_live_emphasis(message, color)}"]

    if kind == "bus_stats":
        stats = record["stats"]
        return [
            f"{stamp} BUS state={stats['bus_state_name']} "
            f"TEC={stats['tec']} REC={stats['rec']} "
            f"tx={stats['tx_frames']} rx={stats['rx_frames']} "
            f"drop={stats['err_drop']}"
        ]

    if kind == "stats":
        stats = record["stats"]
        drops = (
            stats["rx_pool_drop"]
            + stats["rx_enqueue_drop"]
            + stats["rx_fifo_lost"]
        )
        return [
            f"{stamp} STATS tx={stats['tx_frames']} "
            f"rx={stats['rx_frames']} rx_drop={drops} "
            f"bus_off={stats['bus_off_count']}"
        ]

    if kind == "tx_done":
        return [
            f"{stamp} TX-DONE completed={record['completed']} "
            f"dropped={record['dropped']}"
        ]

    return [f"{stamp} {format_record(record)}"]


class RecordOutput:
    """统一的记录输出：JSON Lines / 紧凑实时 / 详细文本。"""

    def __init__(self, json_out: bool = False, live: bool = False,
                 show_hex: bool = False, nominal_bitrate: int = 0,
                 color: bool = False) -> None:
        self.json_out = json_out
        self.live = live
        self.show_hex = show_hex
        self.nominal_bitrate = nominal_bitrate
        self.color = color
        self.start = time.monotonic()

    def reset_clock(self) -> None:
        """把实时视图的时间原点移到当前时刻（跳过进批量等准备阶段）。"""
        self.start = time.monotonic()

    def emit(self, record: Dict[str, Any]) -> None:
        if self.json_out:
            for obj in record_to_json(record, self.nominal_bitrate):
                print(
                    json.dumps(
                        obj, ensure_ascii=False, separators=(",", ":")
                    )
                )
            return
        if self.live:
            elapsed = time.monotonic() - self.start
            for line in format_live_record(record, elapsed, self.color):
                print(line)
            return
        print(format_record(record, self.show_hex, self.nominal_bitrate))

    def emit_many(self, records: Iterable[Dict[str, Any]]) -> None:
        for record in records:
            self.emit(record)


# ---------------------------------------------------------------------------
# 内存假串口（--self-test）
# ---------------------------------------------------------------------------


class FakeSerial:
    """最小 pyserial 兼容层。"""

    def __init__(self, device: Optional["LoopbackDevice"] = None) -> None:
        self.device = device
        self.rx = bytearray()
        self.tx = bytearray()
        self.is_open = True

    def write(self, data: bytes) -> int:
        self.tx += bytes(data)
        if self.device is not None:
            self.rx += self.device.handle(bytes(data))
        return len(data)

    def read(self, size: int = 1) -> bytes:
        out = bytes(self.rx[:size])
        del self.rx[:size]
        return out

    @property
    def in_waiting(self) -> int:
        return len(self.rx)

    def flush(self) -> None:
        pass

    def reset_input_buffer(self) -> None:
        self.rx.clear()

    def close(self) -> None:
        self.is_open = False


class LoopbackDevice:
    """self-test 用的最小设备模型：ASCII 命令、enter/exit、TX 批次、统计、
    自动波特率、过滤器。按当前协议版本回复（v1 无 CRC，v2 带 CRC）。"""

    def __init__(self) -> None:
        self.bulk = False
        self.proto = PROTO_V1
        self.enhance = False
        self.ascii_line = bytearray()
        self.decoder: Optional[StreamDecoder] = None
        self.sent_frames: List[Frame] = []
        self.filter: Optional[Dict[str, int]] = None
        self.crc_notes = 0
        self.stats = {
            "tx_frames": 0,
            "rx_frames": 0,
            "rx_pool_drop": 0,
            "rx_enqueue_drop": 0,
            "rx_fifo_lost": 0,
            "bus_off_count": 0,
        }
        self.bus_stats = {
            "bus_state": 0,
            "tec": 0,
            "rec": 0,
            "tx_frames": 0,
            "rx_frames": 0,
            "err_warning": 0,
            "err_passive": 0,
            "err_bus_off": 0,
            "err_proto_arb": 0,
            "err_proto_data": 0,
            "err_ack": 0,
            "err_crc": 0,
            "err_stuff": 0,
            "err_form": 0,
            "err_bit": 0,
            "err_other": 0,
            "err_drop": 0,
        }
        self.device_info = {
            "reset_cause": 0x08,  # IWDG
            "iwdg_enabled": True,
            "fw_version": "1.0.0",
            "heap_free": 12345,
            "heap_min": 8000,
            "stack_canrx": 300,
            "stack_usbrx": 280,
            "uptime_ms": 1000,
        }
        self.uart_stats = {
            "baud": 115200,
            "rx_drop": 0,
            "tx_drop": 0,
            "uart_errors": 0,
            "bridge_defer": 0,
            "bridge_drop": 0,
            "rx_available": 0,
            "tx_free": 256,
            "rx_ring_size": 256,
            "tx_ring_size": 256,
            "flow_control": 0,
        }
        self.error_acks = 0

    def emit_rx(self, frame: Frame) -> bytes:
        """把一帧 RX 追加到设备输出（self-test 可调用）。"""
        if not self.bulk:
            return b""
        return encode_rx_record(frame, frame.timestamp, self.proto)

    def handle(self, data: bytes) -> bytes:
        out = bytearray()
        for byte in data:
            if self.bulk:
                out += self._handle_bulk_byte(byte)
            else:
                out += self._handle_ascii_byte(byte)
        return bytes(out)

    def _try_enter(self) -> Optional[bytes]:
        buf = self.ascii_line
        if len(buf) < 3:
            return None
        version = buf[2]
        if version == PROTO_V2:
            if len(buf) < 6:
                return None
            rec = bytes(buf[:6])
            self.ascii_line.clear()
            expected = struct.unpack_from("<H", rec, 4)[0]
            if rec[3] != 0 or crc16_ccitt_false(rec[:4]) != expected:
                self.crc_notes += 1
                return encode_error(12, PROTO_V2)
            self.bulk = True
            self.proto = PROTO_V2
            self.decoder = StreamDecoder(PROTO_V2)
            return encode_enter_ack(PROTO_V2)
        if version == PROTO_V1:
            self.ascii_line.clear()
            self.bulk = True
            self.proto = PROTO_V1
            self.decoder = StreamDecoder(PROTO_V1)
            return encode_enter_ack(PROTO_V1)
        # 无版本字节的 legacy v1 进入
        self.ascii_line.clear()
        self.bulk = True
        self.proto = PROTO_V1
        self.decoder = StreamDecoder(PROTO_V1)
        return encode_enter_ack(PROTO_V1)

    def _handle_ascii_byte(self, byte: int) -> bytes:
        self.ascii_line.append(byte)

        if (
            self.enhance
            and len(self.ascii_line) >= 2
            and self.ascii_line[0] == MAGIC
            and self.ascii_line[1] == TYPE_ENTER
        ):
            parsed = self._try_enter()
            if parsed is not None:
                return parsed
            return b""

        if byte == ord("\r"):
            command = bytes(self.ascii_line[:-1])
            self.ascii_line.clear()
            return self._ascii_response(command)

        return b""

    def _ascii_response(self, command: bytes) -> bytes:
        if command == b"H1":
            self.enhance = True
            return b"\r"
        if command == b"H0":
            self.enhance = False
            return b"\r"
        if command and command[:1] in b"COSYMAV":
            return b"\r"
        return b"\a"

    def _handle_bulk_byte(self, byte: int) -> bytes:
        out = bytearray()
        assert self.decoder is not None
        for rec in self.decoder.feed(bytes((byte,))):
            kind = rec["type"]
            if kind == "enter":
                out += encode_enter_ack(self.proto)
            elif kind == "exit":
                out += encode_exit(self.proto)
                self.bulk = False
                self.decoder = None
            elif kind == "tx_batch":
                self.sent_frames.extend(rec["frames"])
                self.stats["tx_frames"] += len(rec["frames"])
                out += encode_tx_done(len(rec["frames"]), 0, self.proto)
            elif kind == "stats_query":
                out += encode_stats(self.stats, self.proto)
            elif kind == "autobaud_request":
                out += encode_autobaud_response(
                    6, 10, rec["timeout_ms"], self.proto
                )
            elif kind == "filter_request":
                self.filter = {
                    "std_id": rec["std_id"],
                    "std_mask": rec["std_mask"],
                    "ext_id": rec["ext_id"],
                    "ext_mask": rec["ext_mask"],
                }
                out += encode_filter_ack(
                    rec["std_id"], rec["std_mask"], rec["ext_id"],
                    rec["ext_mask"], self.proto,
                )
            elif kind == "bus_stats_query":
                out += encode_bus_stats(self.bus_stats, self.proto)
            elif kind == "timesync_request":
                out += encode_timesync_response(
                    0x12345678, 5000, rec["host_ms"], self.proto
                )
            elif kind == "device_info_query":
                info = self.device_info
                out += encode_device_info(
                    info["reset_cause"], info["iwdg_enabled"],
                    info["fw_version"], info["heap_free"],
                    info["heap_min"], info["stack_canrx"],
                    info["stack_usbrx"], info["uptime_ms"], self.proto,
                )
            elif kind == "uart_stats_query":
                stats = self.uart_stats
                out += encode_uart_stats(
                    stats["baud"], stats["rx_drop"], stats["tx_drop"],
                    stats["uart_errors"], stats["bridge_defer"],
                    stats["bridge_drop"], stats["rx_available"],
                    stats["tx_free"], stats["rx_ring_size"],
                    stats["tx_ring_size"], stats["flow_control"], self.proto,
                )
            elif kind == "uart_flow_request":
                self.uart_stats["flow_control"] = (
                    0x02 if rec["mode"] == 1 else 0
                )
                out += encode_uart_flow_response(rec["mode"], self.proto)
            elif kind == "error_ack":
                self.error_acks += 1
            elif kind == "error":
                out += encode_error(rec["code"], self.proto)
        return bytes(out)


# ---------------------------------------------------------------------------
# self-test
# ---------------------------------------------------------------------------


def _frames_equal(a: Frame, b: Frame, timestamp_present: bool) -> bool:
    if (a.id, a.data, a.ext, a.fd, a.brs, a.rtr, a.esi) != (
        b.id,
        b.data,
        b.ext,
        b.fd,
        b.brs,
        b.rtr,
        b.esi,
    ):
        return False
    if timestamp_present and a.timestamp != b.timestamp:
        return False
    return True


def _roundtrip_tests(check, proto: int) -> None:
    frames = [
        Frame(0x123, bytes(range(8))),
        Frame(0x1ABCDE, bytes([0x22]) * 12, ext=True, fd=True, brs=True),
        Frame(0x055, b"", rtr=True, dlc=8),
        Frame(0x001, b"\xAA\xBB", has_timestamp=True, timestamp=0xDEADBEEF),
    ]

    wire = encode_tx_batch(frames, proto)
    if proto == PROTO_V2:
        check(
            struct.unpack_from("<H", wire, len(wire) - 2)[0]
            == crc16_ccitt_false(wire[:-2]),
            f"v{proto} TX CRC tail",
        )
    decoded = StreamDecoder(proto).feed(wire)
    check(len(decoded) == 1, f"v{proto} TX batch yields one record")
    if decoded:
        rec = decoded[0]
        check(rec["type"] == "tx_batch", f"v{proto} record type tx_batch")
        check(len(rec["frames"]) == len(frames), f"v{proto} frame count")
        for expected, actual in zip(frames, rec["frames"]):
            check(
                _frames_equal(expected, actual, expected.has_timestamp),
                f"v{proto} frame round-trip id=0x{expected.id:X}",
            )

    # 逐字节分片
    decoder = StreamDecoder(proto)
    records: List[Dict[str, Any]] = []
    for byte in wire:
        records.extend(decoder.feed(bytes((byte,))))
    check(len(records) == 1, f"v{proto} byte-by-byte feed")

    # 垃圾前缀 + 失步恢复
    decoder = StreamDecoder(proto)
    records = decoder.feed(b"\x00\x01GARBAGE" + wire)
    check(
        len(records) == 1 and records[0]["type"] == "tx_batch",
        f"v{proto} resync after garbage prefix",
    )
    check(decoder.resyncs > 0, f"v{proto} resync counter")

    # RX 上报
    rx_frame = Frame(
        id=0x1ABCDE,
        data=bytes([0x77]) * 12,
        ext=True,
        fd=True,
        brs=True,
        timestamp=0x12345678,
        has_timestamp=True,
    )
    decoder = StreamDecoder(proto)
    records = decoder.feed(encode_rx_record(rx_frame, proto=proto))
    check(len(records) == 1 and records[0]["type"] == "rx",
          f"v{proto} RX record decoded")
    if records:
        check(
            _frames_equal(rx_frame, records[0]["frames"][0], True),
            f"v{proto} RX frame round-trip",
        )

    # 固定记录
    decoder = StreamDecoder(proto)
    records = decoder.feed(
        encode_enter_ack(proto)
        + encode_exit(proto)
        + encode_stats_query(proto)
        + encode_tx_done(3, 1, proto)
        + encode_error(6, proto)
        + encode_stats({
            "tx_frames": 1,
            "rx_frames": 2,
            "rx_pool_drop": 3,
            "rx_enqueue_drop": 4,
            "rx_fifo_lost": 5,
            "bus_off_count": 6,
        }, proto)
        + encode_autobaud_response(6, 10, 900, proto)
        + encode_filter_ack(0x123, 0x7FF, 0x1ABCDE00, 0x1FFFFFFF, proto)
    )
    kinds = [r["type"] for r in records]
    check(
        kinds
        == [
            "enter",
            "exit",
            "stats_query",
            "tx_done",
            "error",
            "stats",
            "autobaud",
            "filter_ack",
        ],
        f"v{proto} fixed record sequence, got {kinds}",
    )
    if len(records) == 8:
        check(records[3]["completed"] == 3 and records[3]["dropped"] == 1,
              f"v{proto} tx_done values")
        check(records[4]["name"] == "flags", f"v{proto} error code mapping")
        check(records[5]["stats"]["bus_off_count"] == 6,
              f"v{proto} stats values")
        check(records[6]["rate_code"] == 6, f"v{proto} autobaud rate")
        check(records[7]["std_id"] == 0x123, f"v{proto} filter ack")

    # Phase 4: error event / bus stats / time sync records
    records = StreamDecoder(proto).feed(
        encode_error_event(11, 3, 255, 0, 123456, proto)
    )
    check(len(records) == 1 and records[0]["type"] == "error_event",
          f"v{proto} error event decoded")
    if records:
        check(records[0]["event_name"] == "bus_off"
              and records[0]["bus_state_name"] == "off"
              and records[0]["tec"] == 255
              and records[0]["timestamp"] == 123456,
              f"v{proto} error event fields")

    records = StreamDecoder(proto).feed(
        encode_error_ack(5, 2, 100, 3, 999, proto)
    )
    check(len(records) == 1 and records[0]["type"] == "error_ack",
          f"v{proto} error ack decoded")

    bus_stats = {
        "bus_state": 2,
        "tec": 128,
        "rec": 64,
    }
    bus_stats.update({key: index + 1 for index, key in
                      enumerate(BUS_STATS_KEYS)})
    records = StreamDecoder(proto).feed(encode_bus_stats(bus_stats, proto))
    check(len(records) == 1 and records[0]["type"] == "bus_stats",
          f"v{proto} bus stats decoded")
    if records:
        stats = records[0]["stats"]
        check(stats["bus_state_name"] == "passive"
              and stats["tec"] == 128 and stats["rec"] == 64
              and stats["err_drop"] == len(BUS_STATS_KEYS),
              f"v{proto} bus stats fields")

    records = StreamDecoder(proto).feed(encode_bus_stats_query(proto))
    check(len(records) == 1 and records[0]["type"] == "bus_stats_query",
          f"v{proto} bus stats query decoded")

    host_ms = 0x11223344
    records = StreamDecoder(proto).feed(
        encode_timesync_request(host_ms, proto)
    )
    check(len(records) == 1 and records[0]["type"] == "timesync_request"
          and records[0]["host_ms"] == host_ms,
          f"v{proto} timesync request decoded")

    records = StreamDecoder(proto).feed(
        encode_timesync_response(0xDEADBEEF, 5000, host_ms, proto)
    )
    check(len(records) == 1 and records[0]["type"] == "timesync",
          f"v{proto} timesync response decoded")
    if records:
        check(records[0]["device_tick"] == 0xDEADBEEF
              and records[0]["device_ms"] == 5000
              and records[0]["host_ms_echo"] == host_ms,
              f"v{proto} timesync response fields")

    if proto == PROTO_V2:
        corrupted = bytearray(encode_bus_stats(bus_stats, proto))
        corrupted[10] ^= 0x01
        decoder = StreamDecoder(PROTO_V2)
        records = decoder.feed(bytes(corrupted) + encode_stats_query(PROTO_V2))
        check(decoder.crc_errors >= 1, "v2 new-record CRC error counted")
        check(any(r["type"] == "stats_query" for r in records),
              "v2 new-record CRC resync")

    # 畸形 count / 未知 type 能恢复
    decoder = StreamDecoder(proto)
    bad = bytes((MAGIC, TYPE_TX_BATCH, 0xFF)) + wire
    records = decoder.feed(bad)
    check(any(r["type"] == "tx_batch" for r in records),
          f"v{proto} recover from invalid count")

    # v2 单比特错误 -> crc_errors++ 并能继续解析后续合法记录
    if proto == PROTO_V2:
        corrupted = bytearray(wire)
        corrupted[9] ^= 0x01
        decoder = StreamDecoder(PROTO_V2)
        records = decoder.feed(bytes(corrupted) + encode_stats_query(PROTO_V2))
        check(decoder.crc_errors >= 1, "v2 CRC error counted")
        check(any(r["type"] == "stats_query" for r in records),
              "v2 resync after CRC error")


def test_recorder(check) -> None:
    with tempfile.TemporaryDirectory() as tmp:
        csv_path = os.path.join(tmp, "out.csv")
        asc_path = os.path.join(tmp, "out.asc")
        frames = [
            Frame(0x123, b"\x11\x22", timestamp=500000),
            Frame(0x1ABCDE, b"\x33\x44", ext=True, fd=True, brs=True,
                  timestamp=1000000),
            Frame(0x055, b"", rtr=True, dlc=8, timestamp=1500000),
        ]
        with FrameRecorder(csv_path, 500000) as rec:
            for frame in frames:
                rec.write(frame)
        with FrameRecorder(asc_path, 500000) as rec:
            for frame in frames:
                rec.write(frame)

        with open(csv_path, "r", encoding="utf-8") as handle:
            lines = handle.read().splitlines()
        check(lines[0] == "timestamp_s,id,ext,fd,brs,dlc,data",
              "CSV header")
        check(lines[1].startswith("1.000000,0x123,0,0,0,2,1122"),
              f"CSV classic line, got {lines[1]!r}")
        check(lines[2].startswith("2.000000,0x1ABCDE,1,1,1,2,3344"),
              f"CSV FD line, got {lines[2]!r}")

        with open(asc_path, "r", encoding="utf-8") as handle:
            lines = handle.read().splitlines()
        check(lines[0] == "(1.000000) can0 123#1122",
              f"ASC classic line, got {lines[0]!r}")
        check(lines[1] == "(2.000000) can0 001ABCDE##13344",
              f"ASC FD line, got {lines[1]!r}")
        check(lines[2] == "(3.000000) can0 055#R",
              f"ASC RTR line, got {lines[2]!r}")


def test_trigger_recorder(check) -> None:
    with tempfile.TemporaryDirectory() as tmp:
        csv_path = os.path.join(tmp, "trig.csv")
        trig = TriggerRecorder(
            csv_path, 500000, "id",
            trigger_id=0x123, trigger_mask=0x7FF, pre=2, post=1,
        )
        feed = [
            Frame(0x100, b"\x00", timestamp=100000),
            Frame(0x101, b"\x01", timestamp=200000),
            Frame(0x102, b"\x02", timestamp=300000),
            Frame(0x123, b"\x03", timestamp=400000),
            Frame(0x124, b"\x04", timestamp=500000),
        ]
        for frame in feed:
            trig.handle_record({"type": "rx", "frames": [frame]})
        check(trig.done and trig.triggered, "trigger recorder fires on id")
        trig.close()

        with open(csv_path, "r", encoding="utf-8") as handle:
            lines = handle.read().splitlines()
        check(lines[0] == "timestamp_s,id,ext,fd,brs,dlc,data,trigger",
              f"trigger CSV header, got {lines[0]!r}")
        check(len(lines) == 5, f"trigger CSV rows, got {len(lines)}")
        check("0x101" in lines[1] and lines[1].endswith(",0"),
              f"trigger pre frame 1, got {lines[1]!r}")
        check("0x102" in lines[2] and lines[2].endswith(",0"),
              f"trigger pre frame 2, got {lines[2]!r}")
        check("0x123" in lines[3] and lines[3].endswith(",1"),
              f"trigger frame marked, got {lines[3]!r}")
        check("0x124" in lines[4] and lines[4].endswith(",0"),
              f"trigger post frame, got {lines[4]!r}")

        # BUS-OFF 触发：pre 帧 + 注释行 + post 帧
        err_path = os.path.join(tmp, "busoff.csv")
        err_trig = TriggerRecorder(
            err_path, 500000, "busoff", pre=1, post=1,
        )
        err_trig.handle_record(
            {"type": "rx", "frames": [Frame(0x200, b"\xAA", timestamp=1)]}
        )
        err_trig.handle_record(
            {
                "type": "error_event",
                "event": 11,
                "event_name": "bus_off",
                "bus_state": 3,
                "bus_state_name": "off",
                "tec": 255,
                "rec": 0,
                "timestamp": 12345,
            }
        )
        err_trig.handle_record(
            {"type": "rx", "frames": [Frame(0x201, b"\xBB", timestamp=2)]}
        )
        check(err_trig.done and err_trig.triggered,
              "trigger recorder fires on busoff")
        err_trig.close()
        with open(err_path, "r", encoding="utf-8") as handle:
            err_lines = handle.read().splitlines()
        check(any(line.startswith("# TRIGGER") for line in err_lines),
              "busoff trigger comment present")
        check(any("0x200" in line for line in err_lines),
              "busoff pre frame present")
        check(any("0x201" in line for line in err_lines),
              "busoff post frame present")

        # 任意错误事件触发（不限于 BUS-OFF）
        any_path = os.path.join(tmp, "any_error.csv")
        any_trig = TriggerRecorder(any_path, 500000, "error", post=0)
        any_trig.handle_record(
            {
                "type": "error_event",
                "event": 9,
                "event_name": "error_warning",
                "bus_state": 1,
                "bus_state_name": "warning",
                "tec": 96,
                "rec": 0,
                "timestamp": 777,
            }
        )
        check(any_trig.done and any_trig.triggered,
              "trigger recorder fires on any error")
        any_trig.close()

        # 未触发时不创建文件
        idle_path = os.path.join(tmp, "idle.csv")
        idle = TriggerRecorder(idle_path, 500000, "busoff", pre=1, post=0)
        idle.handle_record(
            {"type": "rx", "frames": [Frame(0x300, b"", timestamp=1)]}
        )
        idle.close()
        check(not os.path.exists(idle_path),
              "trigger file only created after firing")


def test_replay_and_live(check) -> None:
    with tempfile.TemporaryDirectory() as tmp:
        # --- CSV 回放解析：先用 FrameRecorder 写，再读回 ----------------
        csv_path = os.path.join(tmp, "replay.csv")
        source_frames = [
            Frame(0x123, b"\x11\x22\x33", timestamp=0),
            Frame(
                0x1ABCDE,
                b"\x44" * 12,
                ext=True,
                fd=True,
                brs=True,
                timestamp=500000,
            ),
            Frame(0x555, b"\x66" * 8, timestamp=1000000),
        ]
        with FrameRecorder(csv_path, 500000) as rec:
            for frame in source_frames:
                rec.write(frame)

        items = load_replay_csv(csv_path)
        check(len(items) == 3, f"replay CSV count, got {len(items)}")
        check(abs(items[0].time_s) < 1e-9,
              f"replay CSV first timestamp, got {items[0].time_s}")
        check(abs(items[1].time_s - 1.0) < 1e-6,
              f"replay CSV second timestamp, got {items[1].time_s}")
        check(
            items[1].frame.ext and items[1].frame.fd and items[1].frame.brs,
            "replay CSV FD/BRS/ext flags",
        )
        check(items[1].frame.data == b"\x44" * 12,
              "replay CSV FD payload")

        # 触发录制的 CSV 多一列 trigger，回放解析应忽略未知列。
        trig_csv = os.path.join(tmp, "trigger.csv")
        with open(trig_csv, "w", encoding="utf-8") as handle:
            handle.write(
                "timestamp_s,id,ext,fd,brs,dlc,data,trigger\n"
                "0.000000,0x123,0,0,0,1,11,1\n"
            )
        trig_items = load_replay_csv(trig_csv)
        check(
            len(trig_items) == 1
            and trig_items[0].frame.data == b"\x11",
            "replay CSV ignores trigger column",
        )

        # --- ASC 回放解析：经典、FD+BRS、RTR、注释 ----------------------
        asc_path = os.path.join(tmp, "replay.asc")
        with open(asc_path, "w", encoding="utf-8") as handle:
            handle.write("# comment line\n")
            handle.write("(0.000000) can0 123#1122\n")
            handle.write("(0.100000) can0 001ABCDE##1" + "22" * 12 + "\n")
            handle.write("(0.200000) can0 055#R\n")
            handle.write("\n")

        items = load_replay_asc(asc_path)
        check(len(items) == 3, f"replay ASC count, got {len(items)}")
        check(items[1].frame.ext and items[1].frame.fd and items[1].frame.brs,
              "replay ASC FD flags")
        check(items[1].frame.data == b"\x22" * 12, "replay ASC FD payload")
        check(_frame_dlc(items[1].frame) == 9, "replay ASC FD dlc code")
        check(
            items[2].frame.rtr and items[2].frame.id == 0x55
            and items[2].frame.dlc == 8,
            "replay ASC RTR",
        )

        # --- 坏文件处理 --------------------------------------------------
        bad_cases = [
            ("x.txt", "unknown extension"),
            ("missing_file.csv", None),
            (
                "bad_order.csv",
                "timestamp_s,id,data\n1.0,0x123,11\n0.5,0x124,22\n",
            ),
            ("missing.csv", "timestamp_s,id\n0.0,0x123\n"),
            ("bad_hex.csv", "timestamp_s,id,data\n0.0,0x123,GG\n"),
            ("bad_asc.asc", "0.0 can0 123#1122\n"),
            ("empty.csv", "timestamp_s,id,data\n"),
        ]
        for name, content in bad_cases:
            path = os.path.join(tmp, name)
            if content is not None:
                with open(path, "w", encoding="utf-8") as handle:
                    handle.write(content)
            try:
                load_replay_file(path)
            except ProtocolError:
                check(True, f"bad replay file rejected: {name}")
            else:
                check(False, f"bad replay file accepted: {name}")

        # --- 回放批次规划 ------------------------------------------------
        plan_items = [
            ReplayItem(time_s, Frame(0x100 + index, b"\x00"))
            for index, time_s in enumerate((0.0, 0.0005, 0.002, 0.010))
        ]
        batches = plan_replay_batches(plan_items, 1.0, False)
        check(len(batches) == 3, f"replay plan batches, got {len(batches)}")
        check(
            len(batches[0][1]) == 2
            and abs(batches[0][0] - 0.0005) < 1e-9,
            f"replay plan coalesce, got {batches[0]}",
        )
        check(abs(batches[1][0] - 0.002) < 1e-9, "replay plan second target")
        fast = plan_replay_batches(plan_items, 2.0, False)
        check(
            len(fast[0][1]) == 3 and abs(fast[0][0] - 0.001) < 1e-9,
            f"replay plan rate=2, got {fast[0]}",
        )
        no_timing_items = [
            ReplayItem(0.0, Frame(0x200 + index, b"\x00"))
            for index in range(5)
        ]
        no_timing = plan_replay_batches(no_timing_items, 1.0, True)
        check(
            len(no_timing) == 2
            and len(no_timing[0][1]) == 4
            and len(no_timing[1][1]) == 1
            and no_timing[0][0] == 0.0,
            f"replay plan no-timing, got {no_timing}",
        )
        try:
            plan_replay_batches(plan_items, 0.0, False)
        except ProtocolError:
            check(True, "replay rate 0 rejected")
        else:
            check(False, "replay rate 0 accepted")

        # --- 假串口端到端回放（no-timing，不睡眠） -----------------------
        device = LoopbackDevice()
        fake = FakeSerial(device)
        fake.write(b"H1\r")
        link = JuxiCanfd(fake, timeout=0.2, proto=PROTO_V2)
        link.enter()
        replay = [
            ReplayItem(0.0, Frame(0x123, b"\x01\x02")),
            ReplayItem(0.0, Frame(0x456, b"\x03")),
        ]
        seen_records: List[Dict[str, Any]] = []
        summary = run_replay(
            link, replay, no_timing=True, on_record=seen_records.append
        )
        check(summary["frames_sent"] == 2, "replay e2e frames_sent")
        check(summary["tx_completed"] == 2, "replay e2e tx_completed")
        check(summary["tx_dropped"] == 0, "replay e2e tx_dropped")
        check(
            [frame.id for frame in device.sent_frames] == [0x123, 0x456],
            "replay e2e device frames",
        )
        check(
            any(record["type"] == "tx_done" for record in seen_records),
            "replay e2e tx_done record",
        )

        device.sent_frames.clear()
        summary = run_replay(
            link, replay, no_timing=True, loop=True, max_loops=2
        )
        check(
            summary["frames_sent"] == 4 and summary["loops"] == 2,
            f"replay e2e loop, got {summary}",
        )
        check(len(device.sent_frames) == 4, "replay e2e loop device frames")

        # --- 实时视图格式化 ----------------------------------------------
        rx_record = StreamDecoder(PROTO_V2).feed(
            encode_rx_record(
                Frame(0x123, bytes(range(8)), timestamp=1000),
                1000,
                PROTO_V2,
            )
        )[0]
        lines = format_live_record(rx_record, 1.234)
        check(
            len(lines) == 1
            and "RX" in lines[0]
            and "0x123" in lines[0]
            and "DLC=8" in lines[0]
            and "00 01" in lines[0],
            f"live RX line, got {lines!r}",
        )
        ext_record = StreamDecoder(PROTO_V2).feed(
            encode_rx_record(
                Frame(
                    0x1ABCDE,
                    b"\xAA" * 12,
                    ext=True,
                    fd=True,
                    brs=True,
                    timestamp=2000,
                ),
                2000,
                PROTO_V2,
            )
        )[0]
        ext_line = format_live_record(ext_record, 2.0)[0]
        check(
            "FD+BRS" in ext_line
            and "0x001ABCDE" in ext_line
            and "DLC=9" in ext_line,
            f"live FD line, got {ext_line!r}",
        )
        err_record = StreamDecoder(PROTO_V2).feed(
            encode_error_event(5, 2, 100, 3, 999, PROTO_V2)
        )[0]
        err_line = format_live_record(err_record, 3.0)[0]
        check(
            "ERR ack" in err_line
            and "bus_state=passive" in err_line
            and "!!" in err_line,
            f"live error line, got {err_line!r}",
        )
        busoff_record = StreamDecoder(PROTO_V2).feed(
            encode_error_event(11, 3, 255, 0, 1000, PROTO_V2)
        )[0]
        check(
            "BUS-OFF" in format_live_record(busoff_record, 4.0)[0],
            "live bus-off highlight",
        )
        bus_record = StreamDecoder(PROTO_V2).feed(
            encode_bus_stats(
                {"bus_state": 1, "tec": 96, "rec": 0}, PROTO_V2
            )
        )[0]
        bus_line = format_live_record(bus_record, 5.0)[0]
        check(
            "BUS" in bus_line and "state=warning" in bus_line,
            f"live bus stats line, got {bus_line!r}",
        )

        # --- JSON Lines ---------------------------------------------------
        objs = record_to_json(rx_record, 500000)
        check(
            len(objs) == 1
            and objs[0]["type"] == "rx"
            and objs[0]["id"] == 0x123
            and objs[0]["dlc"] == 8
            and objs[0]["data"] == "0001020304050607"
            and abs(objs[0]["t"] - 0.002) < 1e-12,
            f"JSON RX object, got {objs!r}",
        )
        json.dumps(objs[0])
        err_objs = record_to_json(err_record)
        check(
            err_objs[0]["type"] == "error_event"
            and err_objs[0]["event"] == "ack"
            and err_objs[0]["bus_state"] == "passive",
            f"JSON error object, got {err_objs!r}",
        )
        bus_objs = record_to_json(bus_record)
        check(
            bus_objs[0]["type"] == "bus_stats"
            and bus_objs[0]["state"] == "warning"
            and bus_objs[0]["tec"] == 96,
            f"JSON bus stats object, got {bus_objs!r}",
        )


def self_test() -> int:
    failures = 0

    def check(condition: bool, what: str) -> None:
        nonlocal failures
        if not condition:
            failures += 1
            print(f"FAIL: {what}")

    print("juxi_canfd self-test")
    check(crc16_ccitt_false(b"123456789") == 0x29B1,
          "CRC known vector 123456789 -> 0x29B1")
    check(crc16_ccitt_false(b"") == 0xFFFF, "CRC empty -> 0xFFFF")

    _roundtrip_tests(check, PROTO_V1)
    _roundtrip_tests(check, PROTO_V2)
    test_recorder(check)
    test_trigger_recorder(check)
    test_replay_and_live(check)

    # NTP 风格偏移估算
    offset, rtt = estimate_offset_ms(1000.0, 1100.0, 5000, 1000)
    check(abs(offset - 3950.0) < 1e-9, f"offset estimate, got {offset}")
    check(abs(rtt - 100.0) < 1e-9, f"rtt estimate, got {rtt}")

    # 新记录的展示格式
    rec = StreamDecoder(PROTO_V2).feed(
        encode_error_event(5, 2, 100, 3, 999, PROTO_V2)
    )[0]
    check("ERR-EVT" in format_record(rec)
          and "type=ack" in format_record(rec),
          f"error event display, got {format_record(rec)!r}")
    bus_rec = StreamDecoder(PROTO_V2).feed(
        encode_bus_stats({"bus_state": 1, "tec": 96, "rec": 0}, PROTO_V2)
    )[0]
    check("BUS-STATS" in format_record(bus_rec)
          and "state=warning" in format_record(bus_rec),
          f"bus stats display, got {format_record(bus_rec)!r}")
    sync_rec = StreamDecoder(PROTO_V2).feed(
        encode_timesync_response(1, 2, 3, PROTO_V2)
    )[0]
    check("TIMESYNC" in format_record(sync_rec),
          f"timesync display, got {format_record(sync_rec)!r}")

    # 设备信息 0x8A：复位原因位掩码、IWDG、固定 8 字节版本
    info_rec = StreamDecoder(PROTO_V2).feed(
        encode_device_info(0x09, True, "1.0.0", 12345, 8000, 300, 280,
                           1000, PROTO_V2)
    )[0]
    check(info_rec["type"] == "device_info", "device info decoded")
    check(info_rec["reset_cause_names"] == ["pin", "iwdg"],
          f"device info reset names, got {info_rec['reset_cause_names']!r}")
    check(info_rec["reset_cause_primary"] == "iwdg",
          f"device info reset primary, got {info_rec['reset_cause_primary']!r}")
    check(info_rec["iwdg_enabled"] is True, "device info iwdg flag")
    check(info_rec["fw_version"] == "1.0.0", "device info fw version")
    check(info_rec["heap_free"] == 12345
          and info_rec["stack_canrx"] == 300
          and info_rec["uptime_ms"] == 1000,
          "device info heap/stack/uptime")
    check("DEVICE-INFO" in format_record(info_rec)
          and "reset=pin+iwdg" in format_record(info_rec),
          f"device info display, got {format_record(info_rec)!r}")
    check(reset_cause_primary(0x02 | 0x01) == "bor",
          "reset cause primary priority")
    check(reset_cause_names(0) == ["unknown"], "reset cause zero mask")

    # UART 透传统计 0x0B / 0x8B：查询、固定 38 字节响应、流控位与展示
    req = encode_uart_stats_request(PROTO_V2)
    recs = StreamDecoder(PROTO_V2).feed(req)
    check(recs and recs[0]["type"] == "uart_stats_query",
          "uart stats query decoded")
    uart_rec = StreamDecoder(PROTO_V2).feed(
        encode_uart_stats(921600, 12, 3, 1, 4, 5, 40, 128, 256, 256, 0,
                          PROTO_V2)
    )[0]
    check(uart_rec["type"] == "uart_stats"
          and uart_rec["baud"] == 921600
          and uart_rec["rx_drop"] == 12
          and uart_rec["bridge_defer"] == 4
          and uart_rec["rx_available"] == 40
          and uart_rec["flow_control"] == "none",
          f"uart stats decoded, got {uart_rec!r}")
    check("UART-STATS" in format_record(uart_rec)
          and "rx_drop=12" in format_record(uart_rec)
          and "flow=none" in format_record(uart_rec),
          f"uart stats display, got {format_record(uart_rec)!r}")
    uart_json = record_to_json(uart_rec)[0]
    check(uart_json["type"] == "uart_stats"
          and uart_json["tx_drop"] == 3
          and uart_json["flow_control"] == "none",
          f"uart stats json, got {uart_json!r}")
    hw_rec = StreamDecoder(PROTO_V2).feed(
        encode_uart_stats(115200, 0, 0, 0, 0, 0, 0, 256, flow_control=0x03,
                          proto=PROTO_V2)
    )[0]
    check(hw_rec["flow_control"] == "rts_cts+xon_xoff"
          and hw_rec["flow_flags"] == 3,
          "uart stats flow bits")
    check(uart_flow_names(0) == ["none"], "uart flow zero is none")
    bad_uart = bytearray(
        encode_uart_stats(115200, 0, 0, 0, 0, 0, 0, 256, proto=PROTO_V1)
    )
    bad_uart[34] = UART_FLOW_RESERVED
    dec = StreamDecoder(PROTO_V1)
    check(dec.feed(bytes(bad_uart)) == [],
          "uart stats reserved flow bits rejected")
    bad_uart = bytearray(
        encode_uart_stats(115200, 0, 0, 0, 0, 0, 0, 256, proto=PROTO_V1)
    )
    bad_uart[35] = 1
    dec = StreamDecoder(PROTO_V1)
    check(dec.feed(bytes(bad_uart)) == [],
          "uart stats reserved byte rejected")

    # UART 流控配置 0x0C / 0x8C：编码、解码、展示与非法 mode
    for proto in (PROTO_V1, PROTO_V2):
        req = encode_uart_flow_request(1, proto)
        recs = StreamDecoder(proto).feed(req)
        check(recs and recs[0]["type"] == "uart_flow_request"
              and recs[0]["mode"] == 1
              and recs[0]["mode_name"] == "xon_xoff",
              f"v{proto} uart flow request decoded")
        resp = encode_uart_flow_response(1, proto)
        rec = StreamDecoder(proto).feed(resp)[0]
        check(rec["type"] == "uart_flow" and rec["mode"] == 1
              and rec["mode_name"] == "xon_xoff",
              f"v{proto} uart flow response decoded")
        check("UART-FLOW mode=xon_xoff" in format_record(rec),
              f"v{proto} uart flow display")
        check(record_to_json(rec)[0]["mode"] == 1,
              f"v{proto} uart flow json")
        zero = encode_uart_flow_request(0, proto)
        check(StreamDecoder(proto).feed(zero)[0]["mode_name"] == "none",
              f"v{proto} uart flow none mode")
    try:
        encode_uart_flow_request(2, PROTO_V2)
        check(False, "uart flow invalid mode raises")
    except ValueError:
        check(True, "uart flow invalid mode raises")
    bad_flow = bytes((MAGIC, TYPE_UART_FLOW, 2))
    check(StreamDecoder(PROTO_V1).feed(bad_flow) == [],
          "uart flow invalid mode rejected")

    # 触发 ID 解析
    check(parse_trigger_spec("123") == (0x123, 0x7FF),
          "trigger spec std default mask")
    check(parse_trigger_spec("1ABCDE00:1FFFFFFF")
          == (0x1ABCDE00, 0x1FFFFFFF), "trigger spec ext mask")

    # 自动波特率 / 过滤器编解码
    req = encode_autobaud_request(100, PROTO_V2)
    recs = StreamDecoder(PROTO_V2).feed(req)
    check(recs and recs[0]["timeout_ms"] == 100, "autobaud request round-trip")
    filt = encode_filter_request(0x123, 0x7FF, 0x1ABCDE00, 0x1FFFFFFF,
                                 PROTO_V2)
    recs = StreamDecoder(PROTO_V2).feed(filt)
    check(recs and recs[0]["std_id"] == 0x123, "filter request round-trip")

    # FakeSerial + LoopbackDevice 端到端（v1 与 v2）
    for proto in (PROTO_V1, PROTO_V2):
        device = LoopbackDevice()
        fake = FakeSerial(device)
        fake.write(b"H1\r")
        link = JuxiCanfd(fake, timeout=0.2, proto=proto)
        link.enter()
        check(device.bulk and device.proto == proto,
              f"v{proto} loopback entered bulk")
        link.send_tx([
            Frame(0x123, bytes(range(8))),
            Frame(0x1ABCDE, b"\x22" * 12, ext=True, fd=True, brs=True),
        ])
        records = link.read_records(0.05)
        check(any(r["type"] == "tx_done" for r in records),
              f"v{proto} loopback tx_done")
        check(len(device.sent_frames) == 2, f"v{proto} loopback frames")
        stats = link.query_stats()
        check(stats["stats"]["tx_frames"] == 2, f"v{proto} loopback stats")

        ack = link.set_filter(0x123, 0x7FF, 0x1ABCDE00, 0x1FFFFFFF)
        check(ack["type"] == "filter_ack", f"v{proto} loopback filter ack")
        check(device.filter is not None and device.filter["std_id"] == 0x123,
              f"v{proto} loopback filter stored")

        auto = link.autobaud(100)
        check(auto["rate_code"] == 6 and auto["detected"] == 10,
              f"v{proto} loopback autobaud")

        bus = link.query_bus_stats()
        check(bus["stats"]["bus_state_name"] == "active"
              and bus["stats"]["tx_frames"] == 0,
              f"v{proto} loopback bus stats")
        sync = link.timesync()
        check(sync["device_tick"] == 0x12345678
              and sync["device_ms"] == 5000
              and sync["host_ms_echo"] == sync["host_ms"],
              f"v{proto} loopback timesync")
        check(sync["rtt_ms"] >= 0.0, f"v{proto} loopback timesync rtt")

        info = link.query_device_info()
        check(info["fw_version"] == "1.0.0"
              and info["iwdg_enabled"] is True
              and info["reset_cause_primary"] == "iwdg"
              and info["stack_canrx"] == 300,
              f"v{proto} loopback device info")

        uart_stats = link.query_uart_stats()
        check(uart_stats["baud"] == 115200
              and uart_stats["rx_drop"] == 0
              and uart_stats["tx_free"] == 256
              and uart_stats["rx_ring_size"] == 256
              and uart_stats["flow_control"] == "none",
              f"v{proto} loopback uart stats")

        flow = link.set_uart_flow(1)
        check(flow["type"] == "uart_flow" and flow["mode"] == 1
              and flow["mode_name"] == "xon_xoff",
              f"v{proto} loopback uart flow set")
        flow_stats = link.query_uart_stats()
        check(flow_stats["flow_control"] == "xon_xoff"
              and flow_stats["flow_flags"] == 0x02,
              f"v{proto} loopback uart flow reflected in stats")
        check(link.set_uart_flow(0)["mode_name"] == "none",
              f"v{proto} loopback uart flow cleared")

        link.exit()
        check(device.bulk is False, f"v{proto} loopback exited bulk")

    # ensure_ascii 能从 v1/v2 批量模式恢复（v2 退出记录带 CRC）
    for proto in (PROTO_V1, PROTO_V2):
        device = LoopbackDevice()
        fake = FakeSerial(device)
        fake.write(b"H1\r")
        link = JuxiCanfd(fake, timeout=0.2, proto=proto)
        link.enter()
        was_bulk = ensure_ascii(fake, timeout=0.05)
        check(was_bulk and not device.bulk,
              f"v{proto} ensure_ascii exits bulk")

    # v2 进入记录坏 CRC：设备模型拒绝并计数
    device = LoopbackDevice()
    device.enhance = True
    bad = bytearray(encode_enter_request(PROTO_V2))
    bad[-1] ^= 0x01
    reply = device.handle(bytes(bad))
    check(device.bulk is False, "v2 bad CRC enter rejected")
    check(device.crc_notes == 1, "v2 bad CRC enter counted")
    recs = StreamDecoder(PROTO_V2).feed(reply)
    check(recs and recs[0]["type"] == "error" and recs[0]["code"] == 12,
          "v2 bad CRC enter replies error 12")

    # 过滤器参数解析
    check(parse_filter_spec("123:7FF", False) == (0x123, 0x7FF),
          "std filter spec")
    check(parse_filter_spec("0x1ABCDE00:0x1FFFFFFF", True)
          == (0x1ABCDE00, 0x1FFFFFFF), "ext filter spec")

    if failures == 0:
        print("PASS")
        return 0

    print(f"FAIL: {failures} check(s) failed")
    return 1


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------


def open_serial(port: str, baud: int) -> Any:
    try:
        import serial  # type: ignore
    except ImportError:
        raise SystemExit(
            "需要 pyserial：python3 -m pip install pyserial"
        ) from None

    return serial.Serial(port, baudrate=baud, timeout=0.05, write_timeout=1)


def _run_record_loop(
    link: JuxiCanfd,
    seconds: float,
    max_frames: Optional[int],
    handle_record: Callable[[Dict[str, Any]], bool],
    live_interval: float = 0.0,
    infinite: bool = False,
    warn: Optional[Callable[[str], None]] = None,
) -> int:
    """接收记录并交给 handle_record；返回收到的 RX 帧数。

    - seconds > 0 时按截止时间停止；seconds <= 0 且 max_frames 为 None 时，
      只有 infinite=True 才持续监听（--live），否则立即返回。
    - live_interval > 0 时周期性发送 0x08 并输出 0x88（实时统计刷新）。
    - handle_record 返回 True 表示请求停止（例如触发录制收满 post 帧）。
    """
    deadline = time.monotonic() + seconds if seconds > 0 else None
    next_stats = (
        time.monotonic() + live_interval if live_interval > 0 else None
    )
    seen = 0

    try:
        while True:
            if deadline is not None and time.monotonic() >= deadline:
                break

            for record in link.read_records(0.05):
                stop = handle_record(record)
                if record["type"] == "rx":
                    seen += len(record["frames"])
                if stop:
                    return seen

            now = time.monotonic()
            if next_stats is not None and now >= next_stats:
                next_stats = now + live_interval
                try:
                    record = link.query_bus_stats(timeout=0.5)
                    stop = handle_record(record)
                    if stop:
                        return seen
                except ProtocolError as exc:
                    if warn is not None:
                        warn(f"实时统计刷新失败: {exc}")

            if max_frames is not None and seen >= max_frames:
                break
            if deadline is None and max_frames is None and not infinite:
                break
    except KeyboardInterrupt:
        if warn is not None:
            warn("实时视图被用户中断")

    return seen


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Juxi USB2CANFD 二进制批量模式主机工具",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__,
    )
    parser.add_argument("--port", "-p", help="串口设备，例如 /dev/ttyACM0 或 COM7")
    parser.add_argument("--baud", type=int, default=115200,
                        help="CDC 波特率（固件忽略，仅 pyserial 需要）")
    parser.add_argument("--proto", type=int, choices=(1, 2), default=2,
                        help="线协议版本：1=无 CRC（旧格式），2=CRC16（默认）")
    parser.add_argument("--self-test", action="store_true",
                        help="不接硬件，运行编解码/CRC/分片/失步/记录/回放/实时测试")

    parser.add_argument("--close-bus", action="store_true",
                        help="进入批量模式前先发送 C 关闭通道")
    parser.add_argument("--bitrate", type=int,
                        help="SLCAN 标称波特率索引 0..8（0=10k .. 8=1M）")
    parser.add_argument("--data-bitrate", type=int,
                        help="SLCAN 数据波特率索引 1..5（1=1M .. 5=5M）")
    parser.add_argument("--open", dest="open_bus", action="store_true",
                        help="进入批量模式前发送 O 打开通道")

    parser.add_argument("--enter", action="store_true",
                        help="只进入批量模式（配合 --listen / --keep）")
    parser.add_argument("--exit", action="store_true",
                        help="把设备拉回 ASCII 并退出，不做其它操作")
    parser.add_argument("--keep", action="store_true",
                        help="操作结束后保持批量模式（默认发送退出记录）")

    parser.add_argument("--tx", action="append", default=[], metavar="ID#DATA",
                        help="发送经典 CAN 帧，可重复；ID 为十六进制")
    parser.add_argument("--json", metavar="JSON|@FILE",
                        help="发送 JSON 描述的帧（支持 FD/BRS/RTR/ESI/时间戳）")
    parser.add_argument("--stats", action="store_true", help="查询并打印统计")
    parser.add_argument("--bus-stats", action="store_true",
                        help="查询并打印 0x88 总线错误统计（TEC/REC/错误分类）")
    parser.add_argument("--device-info", action="store_true",
                        help="查询 0x8A 设备信息（复位原因/IWDG/版本/heap/栈/uptime）")
    parser.add_argument("--uart-stats", action="store_true",
                        help="查询 0x8B UART 透传统计（波特率/丢字节/错误/环形缓冲/流控）")
    parser.add_argument("--uart-flow", choices=("none", "xonxoff"),
                        help="设置 0x0C UART 流控：none=关闭，xonxoff=软件流控")
    parser.add_argument("--timesync", action="store_true",
                        help="运行 3 次 0x09/0x89 时间同步，打印最小 RTT 的偏移")
    parser.add_argument("--listen", type=float, default=0.0, metavar="SECONDS",
                        help="接收并打印 SECONDS 秒")
    parser.add_argument("--wait", type=float, default=0.5, metavar="SECONDS",
                        help="发送 TX 后等待完成/RX 记录的秒数（默认 0.5）")
    parser.add_argument("--count", type=int, metavar="N",
                        help="收到 N 帧 RX 后停止（未给 --listen 时一直等到 N 帧）")
    parser.add_argument("--record", metavar="PATH.csv|PATH.asc",
                        help="把 RX 帧带时间戳写入 CSV 或 candump 风格 ASC")

    parser.add_argument("--replay", metavar="PATH.csv|PATH.asc",
                        help="按录制文件的时间戳回放 TX（CSV 或 candump ASC）")
    parser.add_argument("--replay-rate", type=float, default=1.0, metavar="X",
                        help="回放倍速：2=两倍速，0.5=半速（默认 1.0）")
    parser.add_argument("--loop", action="store_true",
                        help="回放结束后从头循环（配合 --replay）")
    parser.add_argument("--no-timing", action="store_true",
                        help="回放不按时间戳等待，尽快发送")
    parser.add_argument("--live", nargs="?", const=0.0, type=float,
                        default=None, metavar="SECONDS",
                        help="紧凑实时视图；SECONDS 缺省时持续到 Ctrl-C")
    parser.add_argument("--live-interval", type=float,
                        default=DEFAULT_LIVE_INTERVAL_S, metavar="SECONDS",
                        help="实时视图刷新总线统计的间隔（0=关闭，默认 1.0）")
    parser.add_argument("--json-out", action="store_true",
                        help="把 RX/错误/统计以 JSON Lines 输出到 stdout")

    parser.add_argument("--trigger-id", metavar="ID[:MASK]",
                        help="按 ID 触发录制；MASK 缺省为 ID 宽度的全 1 掩码")
    parser.add_argument("--trigger-on", choices=("error", "busoff", "id"),
                        help="触发条件：error=任意 0x07 错误事件，"
                             "busoff=仅 BUS-OFF，id=匹配 --trigger-id")
    parser.add_argument("--pre", type=int, default=0, metavar="N",
                        help="触发前保留的 RX 帧数（内存环形缓冲，默认 0）")
    parser.add_argument("--post", type=int, default=0, metavar="N",
                        help="触发后继续记录的 RX 帧数（默认 0）")

    parser.add_argument("--filter-std", metavar="ID:MASK",
                        help="设置标准过滤器（进入批量后发送 0x06；需 OFF_BUS）")
    parser.add_argument("--filter-ext", metavar="ID:MASK",
                        help="设置扩展过滤器（进入批量后发送 0x06；需 OFF_BUS）")
    parser.add_argument("--autobaud", nargs="?", type=int, const=100,
                        default=None, metavar="TIMEOUT_MS",
                        help="自动波特率扫描（每候选监听 TIMEOUT_MS，默认 100）")

    parser.add_argument("--hex", action="store_true", help="额外打印原始字节")
    parser.add_argument("--nominal-bitrate", type=int, default=0, metavar="BPS",
                        help="把硬件 tick 时间戳换算为 us / 记录文件秒数")
    return parser


def _enter_bulk(ser: Any, proto: int, timeout: float = 1.0,
                status: Callable[[str], None] = print) -> JuxiCanfd:
    # H1 与进入记录合并成一次写入，尽量缩短“已开启增强模式但尚未进入批量”
    # 的窗口；否则设备可能在这段时间用增强格式发出含 0x55 的 RX 帧。
    ser.write(b"H1\r" + encode_enter_request(proto))
    link = JuxiCanfd(ser, timeout=timeout, proto=proto)
    rec = link.wait_for(
        lambda r: r["type"] in ("enter", "error"), timeout
    )
    if rec is None:
        raise ProtocolError(
            f"进入批量模式超时：确认设备固件支持 v{proto} 进入记录"
        )
    if rec["type"] == "error":
        raise ProtocolError(
            f"设备拒绝进入批量模式: {rec['name']} (code {rec['code']})"
        )
    status("MODE enhance")
    status("MODE bulk")
    return link


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)

    if args.self_test:
        return self_test()

    if not args.port:
        parser.error("需要 --port（或使用 --self-test）")

    def status(message: str) -> None:
        print(message, file=sys.stderr if args.json_out else sys.stdout)

    def warn(message: str) -> None:
        print(f"WARN: {message}", file=sys.stderr)

    frames: List[Frame] = []
    replay_items: List[ReplayItem] = []
    std_filter: Optional[Tuple[int, int]] = None
    ext_filter: Optional[Tuple[int, int]] = None
    trigger_id: Optional[int] = None
    trigger_mask: Optional[int] = None
    trigger_on: Optional[str] = args.trigger_on
    nominal_bps = args.nominal_bitrate

    try:
        frames = [parse_frame_spec(spec) for spec in args.tx]
        if args.json:
            frames.extend(load_json_frames(args.json))
        if len(frames) > MAX_BATCH:
            parser.error(f"单批最多 {MAX_BATCH} 帧，实际 {len(frames)}")

        if args.replay:
            if frames:
                parser.error("--replay 不能与 --tx/--json 同时使用")
            replay_items = load_replay_file(args.replay)
            # 提前按当前倍速/模式规划一次，坏文件或非法倍速在开串口前报错。
            plan_replay_batches(
                replay_items, args.replay_rate, args.no_timing
            )
        else:
            if args.replay_rate != 1.0:
                parser.error("--replay-rate 需要 --replay")
            if args.loop:
                parser.error("--loop 需要 --replay")
            if args.no_timing:
                parser.error("--no-timing 需要 --replay")
        if not math.isfinite(args.replay_rate) or args.replay_rate <= 0:
            parser.error("--replay-rate 必须为正数")

        if args.live is not None:
            if args.live < 0:
                parser.error("--live 不能为负数")
            if args.listen > 0:
                parser.error("--live 与 --listen 不能同时使用")
        if args.live_interval < 0:
            parser.error("--live-interval 不能为负数")

        if args.filter_std:
            std_filter = parse_filter_spec(args.filter_std, False)
        if args.filter_ext:
            ext_filter = parse_filter_spec(args.filter_ext, True)

        if args.count is not None and args.count <= 0:
            parser.error("--count 必须为正数")

        if args.trigger_id:
            trigger_id, trigger_mask = parse_trigger_spec(args.trigger_id)
        if trigger_on is None and trigger_id is not None:
            trigger_on = "id"
        if trigger_on == "id" and trigger_id is None:
            parser.error("--trigger-on id 需要 --trigger-id")
        if trigger_on in ("error", "busoff") and trigger_id is not None:
            parser.error("--trigger-on error/busoff 不能与 --trigger-id 同时使用")
        if args.pre < 0 or args.post < 0:
            parser.error("--pre/--post 不能为负数")
        if (args.pre or args.post) and trigger_on is None:
            parser.error("--pre/--post 需要 --trigger-on 或 --trigger-id")
        if trigger_on is not None and not args.record:
            parser.error("触发录制需要 --record")
        if (trigger_on is not None and args.listen <= 0
                and args.count is None and args.live is None):
            parser.error(
                "触发录制需要 --listen、--live 或 --count 限定等待时间"
            )

        if nominal_bps <= 0 and args.bitrate is not None:
            if 0 <= args.bitrate < len(SLCAN_BITRATE_BPS):
                nominal_bps = SLCAN_BITRATE_BPS[args.bitrate]
        if args.record and nominal_bps <= 0:
            parser.error(
                "--record 需要 --nominal-bitrate 或 --bitrate（时间戳换算）"
            )
    except ProtocolError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2

    if (frames or replay_items) and args.close_bus and not args.open_bus:
        warn(
            "--close-bus 未配合 --open，通道处于关闭状态，"
            "TX 帧会被设备计入 dropped"
        )

    need_off_bus_pre = (
        args.autobaud is not None
        or args.filter_std is not None
        or args.filter_ext is not None
    )
    if (frames or replay_items) and need_off_bus_pre and not args.open_bus:
        warn(
            "--autobaud/过滤器要求 OFF_BUS 且未提供 --open，"
            "通道保持关闭，TX 帧会被设备计入 dropped"
        )

    ser = open_serial(args.port, args.baud)
    recorder: Optional[FrameRecorder] = None
    trigger: Optional[TriggerRecorder] = None
    link: Optional[JuxiCanfd] = None
    out = RecordOutput(
        json_out=args.json_out,
        live=args.live is not None,
        show_hex=args.hex,
        nominal_bitrate=(
            args.nominal_bitrate if args.nominal_bitrate > 0 else nominal_bps
        ),
        color=(
            sys.stdout.isatty()
            and args.live is not None
            and not args.json_out
        ),
    )
    try:
        if args.exit:
            was_bulk = ensure_ascii(ser, timeout=0.25)
            ascii_command(ser, "H0")
            status("MODE ascii" + (" (was bulk)" if was_bulk else ""))
            return 0

        # 1) 把设备拉回 ASCII，2) 配置总线，3) 需要时开通道，4) H1，5) 进入批量
        ensure_ascii(ser, timeout=0.25)
        # 退出 bulk 不会复位 H1；先发 H0，避免后面的 ASCII 命令响应
        # 与增强模式 RX 帧交错（设备停在 H1 时）。
        ascii_command(ser, "H0")

        need_off_bus = (
            args.autobaud is not None
            or std_filter is not None
            or ext_filter is not None
        )
        # Phase 19: S/Y are rejected (BEL) while ON_BUS in the firmware.
        # They run before bulk entry, so close here and let a later --open
        # reopen the channel; this does not affect defer_open below.
        need_close_for_config = (
            args.bitrate is not None or args.data_bitrate is not None
        )
        if (need_off_bus or need_close_for_config) and not args.close_bus:
            # 自动波特率、过滤器与 S/Y 都要求 OFF_BUS；明确关闭而不是让设备回错误。
            status(
                f"C -> {ascii_command(ser, 'C')!r} "
                "(auto for S/Y/autobaud/filter)"
            )
        elif args.close_bus:
            status(f"C -> {ascii_command(ser, 'C')!r}")

        if args.bitrate is not None:
            status(
                f"S{args.bitrate} -> "
                f"{ascii_command(ser, f'S{args.bitrate}')!r}"
            )
        if args.data_bitrate is not None:
            status(
                f"Y{args.data_bitrate} -> "
                f"{ascii_command(ser, f'Y{args.data_bitrate}')!r}"
            )

        # 自动波特率/过滤器需要在进入批量后执行；若同时要求 --open，
        # 把开通道推迟到这些设置之后（重新进入批量）。
        defer_open = bool(need_off_bus and args.open_bus)
        if args.open_bus and not defer_open:
            status(f"O -> {ascii_command(ser, 'O')!r}")

        link = _enter_bulk(ser, args.proto, status=status)
        detected_rate: Optional[int] = None

        if args.autobaud is not None:
            auto = link.autobaud(args.autobaud)
            out.emit(auto)
            if auto["rate_code"] != AUTOBAUD_NONE:
                detected_rate = int(auto["rate_code"])

        # 过滤器必须在 OFF_BUS 下设置；此时不要先开通道。
        if std_filter is not None or ext_filter is not None:
            std_id, std_mask = std_filter if std_filter else (0, 0)
            ext_id, ext_mask = ext_filter if ext_filter else (0, 0)
            ack = link.set_filter(std_id, std_mask, ext_id, ext_mask)
            out.emit(ack)

        # 自动波特率/过滤器完成后，统一做一次“退出 -> S<检测速率> -> O -> 重进”。
        if defer_open:
            if args.autobaud is not None and detected_rate is None:
                warn("未检测到波特率，保持通道关闭；未发送 O")
            else:
                link.exit()
                # 退出 bulk 后设备仍是 H1；先 H0 再发 ASCII 配置命令。
                ascii_command(ser, "H0")
                if detected_rate is not None:
                    status(
                        f"S{detected_rate} -> "
                        f"{ascii_command(ser, f'S{detected_rate}')!r}"
                    )
                status(f"O -> {ascii_command(ser, 'O')!r}")
                link = _enter_bulk(ser, args.proto, status=status)

        if args.record:
            try:
                if trigger_on is not None:
                    trigger = TriggerRecorder(
                        args.record, nominal_bps, trigger_on,
                        trigger_id=trigger_id, trigger_mask=trigger_mask,
                        pre=args.pre, post=args.post,
                    )
                else:
                    recorder = FrameRecorder(args.record, nominal_bps)
            except OSError as exc:
                raise ProtocolError(
                    f"无法创建记录文件 {args.record}: {exc}"
                ) from None

        def handle_record(record: Dict[str, Any]) -> bool:
            out.emit(record)
            if trigger is not None:
                trigger.handle_record(record)
            if recorder is not None and record["type"] == "rx":
                for frame in record["frames"]:
                    recorder.write(frame)
            return trigger is not None and trigger.done

        if replay_items:
            timing = (
                "no-timing"
                if args.no_timing
                else f"rate={args.replay_rate:g}"
            )
            status(
                f"REPLAY file={args.replay} frames={len(replay_items)} "
                f"{timing} loop={int(args.loop)}"
            )
            if out.live:
                out.reset_clock()
            summary = run_replay(
                link,
                replay_items,
                rate=args.replay_rate,
                no_timing=args.no_timing,
                loop=args.loop,
                on_record=handle_record,
                should_stop=lambda: trigger is not None and trigger.done,
            )
            if args.json_out:
                obj: Dict[str, Any] = {"type": "replay_done"}
                obj.update(summary)
                print(
                    json.dumps(
                        obj, ensure_ascii=False, separators=(",", ":")
                    )
                )
            else:
                status(
                    f"REPLAY done frames={summary['frames_sent']} "
                    f"batches={summary['batches_sent']} "
                    f"loops={summary['loops']} "
                    f"tx_done={summary['tx_completed']} "
                    f"dropped={summary['tx_dropped']} "
                    f"rx={summary['rx_frames']} "
                    f"elapsed_s={summary['elapsed_s']:.3f}"
                )
            if summary["interrupted"]:
                warn("回放被 Ctrl-C 中断")

        if frames:
            wire = link.send_tx(frames)
            if args.hex:
                if args.json_out:
                    print(
                        json.dumps(
                            {
                                "type": "tx_raw",
                                "data": wire.hex().upper(),
                            },
                            ensure_ascii=False,
                            separators=(",", ":"),
                        )
                    )
                else:
                    status(f"TX-RAW {wire.hex(' ')}")

        if args.stats:
            out.emit(link.query_stats())

        if args.bus_stats:
            out.emit(link.query_bus_stats())

        if args.device_info:
            out.emit(link.query_device_info())

        if args.uart_flow is not None:
            out.emit(link.set_uart_flow(1 if args.uart_flow == "xonxoff" else 0))

        if args.uart_stats:
            out.emit(link.query_uart_stats())

        if args.timesync:
            samples = []
            for index in range(3):
                sample = link.timesync()
                samples.append(sample)
                if sample["echo_mismatch"]:
                    warn("时间同步回显不匹配（可能有旧响应）")
                if args.json_out:
                    obj = record_to_json(sample, out.nominal_bitrate)[0]
                    obj.update(
                        {
                            "sample": index + 1,
                            "offset_ms": sample["offset_ms"],
                            "rtt_ms": sample["rtt_ms"],
                            "echo_mismatch": sample["echo_mismatch"],
                        }
                    )
                    print(
                        json.dumps(
                            obj, ensure_ascii=False, separators=(",", ":")
                        )
                    )
                else:
                    print(
                        f"TIMESYNC sample={index + 1} "
                        f"rtt_ms={sample['rtt_ms']:.3f} "
                        f"offset_ms={sample['offset_ms']:.3f} "
                        f"device_tick={sample['device_tick']} "
                        f"device_ms={sample['device_ms']}"
                    )
            best = min(samples, key=lambda item: item["rtt_ms"])
            if args.json_out:
                print(
                    json.dumps(
                        {
                            "type": "timesync_best",
                            "offset_ms": best["offset_ms"],
                            "rtt_ms": best["rtt_ms"],
                            "samples": len(samples),
                        },
                        ensure_ascii=False,
                        separators=(",", ":"),
                    )
                )
            else:
                print(
                    f"TIMESYNC offset_ms={best['offset_ms']:.3f} "
                    f"rtt_ms={best['rtt_ms']:.3f} (best of 3)"
                )

        listen = args.listen
        if (args.live is None and listen <= 0 and args.count is None
                and (frames or replay_items)
                and not args.stats and not args.bus_stats
                and not args.timesync and trigger_on is None):
            listen = args.wait

        if args.live is not None:
            out.reset_clock()
            _run_record_loop(
                link,
                args.live,
                args.count,
                handle_record,
                live_interval=args.live_interval,
                infinite=True,
                warn=warn,
            )
        elif listen > 0 or args.count is not None:
            _run_record_loop(
                link,
                listen,
                args.count,
                handle_record,
                live_interval=0.0,
                infinite=False,
                warn=warn,
            )

        if trigger is not None:
            if trigger.triggered:
                if args.json_out:
                    obj = {"type": "trigger_summary"}
                    obj.update(trigger.summary())
                    print(
                        json.dumps(
                            obj, ensure_ascii=False, separators=(",", ":")
                        )
                    )
                else:
                    status(
                        f"TRIGGER recorded "
                        f"reason={trigger.trigger_reason} "
                        f"frames={trigger.frames_written} "
                        f"post={trigger.post_frames_written} "
                        f"path={trigger.path}"
                    )
            else:
                warn("触发条件未发生，未写入记录文件")

        if not args.keep:
            link.exit()
            status("MODE ascii")
            ascii_command(ser, "H0")

        return 0

    except ProtocolError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    finally:
        if recorder is not None:
            recorder.close()
        if trigger is not None:
            trigger.close()
        ser.close()


if __name__ == "__main__":
    raise SystemExit(main())
