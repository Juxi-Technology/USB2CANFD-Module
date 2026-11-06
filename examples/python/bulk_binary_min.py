#!/usr/bin/env python3
"""最小二进制批量模式主机例程（只依赖 Python 标准库）。

覆盖：
  * CRC-16/CCITT-FALSE；
  * v2 进入协商（55 00 02 00 <crc>）、退出（55 7F <crc>）；
  * TX 批量记录（0x01）编码；
  * RX（0x02）、错误（0x84）、统计（0x83/0x88）、
    TX 完成（0x82）、自动波特率（0x85）、过滤器（0x86）、
    时间同步（0x89）、错误事件（0x07）解码；
  * --self-test 用内存 FakeBulkDevice 跑通完整会话；
  * --port 实机模式（pyserial 可选）。

固件依据：firmware/Source/App/slcan_bin.c/.h、slcan_bulk.c/.h、
firmware/Source/USB_Device/App/usbd_cdc_if.c、firmware/Source/Bsp/can.c。

例子：
    python3 -I examples/python/bulk_binary_min.py --self-test
    python3 examples/python/bulk_binary_min.py --port /dev/ttyACM0 \
        --bitrate 6 --data-bitrate 2 --open \
        --send-classic 123#1122334455667788 --listen 1 --stats --timesync

如果设备可能停在上一次的批量模式，先运行：
    python3 tools/juxi_canfd.py --port /dev/ttyACM0 --exit
或者重新插拔 USB。批量模式下 ASCII 命令不会生效。
"""

from __future__ import annotations

import argparse
import struct
import sys
import time
from dataclasses import dataclass
from typing import Any, Callable, Dict, List, Optional, Protocol, Sequence, Tuple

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
TYPE_EXIT = 0x7F
TYPE_TX_DONE = 0x82
TYPE_STATS_RESPONSE = 0x83
TYPE_ERROR = 0x84
TYPE_AUTOBAUD_RESPONSE = 0x85
TYPE_FILTER_ACK = 0x86
TYPE_ERR_ACK = 0x87
TYPE_BUS_STATS_RESPONSE = 0x88
TYPE_TIMESYNC_RESPONSE = 0x89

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


class ProtocolError(ValueError):
    """线格式/参数错误。"""


# ---------------------------------------------------------------------------
# CRC 与编码
# ---------------------------------------------------------------------------


def crc16_ccitt_false(data: bytes) -> int:
    """poly=0x1021, init=0xFFFF, 不反射, xorout=0。"""
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def finish(record: bytearray, proto: int) -> bytes:
    if proto == PROTO_V2:
        record += struct.pack("<H", crc16_ccitt_false(bytes(record)))
    return bytes(record)


def check_proto(proto: int) -> None:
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
    dlc: Optional[int] = None

    def dlc_code(self) -> int:
        if self.dlc is not None:
            return self.dlc
        if self.rtr:
            return 8
        try:
            return DLC_BY_LEN[len(self.data)]
        except KeyError:
            raise ProtocolError(
                f"数据长度 {len(self.data)} 不是合法的 DLC 字节数 {DLC_BYTES}"
            ) from None

    def flags(self) -> int:
        value = 0
        if self.ext:
            value |= FLAG_EXT
        if self.fd:
            value |= FLAG_FD
        if self.brs:
            value |= FLAG_BRS
        if self.rtr:
            value |= FLAG_RTR
        if self.esi:
            value |= FLAG_ESI
        if self.has_timestamp:
            value |= FLAG_TS
        return value

    def payload(self) -> bytes:
        return b"" if self.rtr else self.data

    def payload_len(self) -> int:
        return 0 if self.rtr else len(self.data)


def payload_len_from_flags(flags: int, dlc: int) -> int:
    if flags & FLAG_RESERVED:
        raise ProtocolError("flags 保留位非 0")
    if (flags & FLAG_RTR) and (flags & FLAG_FD):
        raise ProtocolError("FD 帧不能是远程帧")
    if (flags & FLAG_BRS) and not (flags & FLAG_FD):
        raise ProtocolError("BRS 必须同时置 FD")
    if (flags & FLAG_ESI) and not (flags & FLAG_FD):
        raise ProtocolError("ESI 只对 FD 帧有效")
    if not 0 <= dlc <= 0xF:
        raise ProtocolError("DLC 码必须在 0..F")
    if not (flags & FLAG_FD) and dlc > 8:
        raise ProtocolError("经典 CAN 的 DLC 必须 <= 8")
    return 0 if (flags & FLAG_RTR) else DLC_BYTES[dlc]


def validate_frame(frame: Frame) -> None:
    if frame.id < 0:
        raise ProtocolError("ID 不能为负数")
    if frame.ext:
        if frame.id > 0x1FFFFFFF:
            raise ProtocolError("扩展 ID 超过 0x1FFFFFFF")
    elif frame.id > 0x7FF:
        raise ProtocolError("标准 ID 超过 0x7FF")
    if frame.brs and not frame.fd:
        raise ProtocolError("BRS 必须同时置 FD")
    if frame.esi and not frame.fd:
        raise ProtocolError("ESI 只对 FD 帧有效")
    if frame.rtr and frame.fd:
        raise ProtocolError("FD 帧不能是远程帧")
    dlc = frame.dlc_code()
    if not 0 <= dlc <= 0xF:
        raise ProtocolError("DLC 码必须在 0..F")
    if not frame.fd and dlc > 8:
        raise ProtocolError("经典 CAN 的 DLC 必须 <= 8")
    if not frame.rtr:
        expected = DLC_BYTES[dlc]
        if len(frame.data) != expected:
            raise ProtocolError(
                f"DLC {dlc:X} 对应 {expected} 字节，实际 {len(frame.data)} 字节"
            )


def encode_enter(proto: int, flags: int = 0) -> bytes:
    """主机 -> 设备。v1 用显式 55 00 01，避免 50 ms 等待。"""
    check_proto(proto)
    if proto == PROTO_V1:
        return bytes((MAGIC, TYPE_ENTER, PROTO_V1))
    return finish(bytearray((MAGIC, TYPE_ENTER, PROTO_V2, flags & 0xFF)), proto)


def encode_enter_ack(proto: int, flags: int = 0) -> bytes:
    """设备 -> 主机。v1 回显固定为 2 字节 legacy 格式。"""
    check_proto(proto)
    if proto == PROTO_V1:
        return bytes((MAGIC, TYPE_ENTER))
    return finish(bytearray((MAGIC, TYPE_ENTER, PROTO_V2, flags & 0xFF)), proto)


def encode_exit(proto: int) -> bytes:
    check_proto(proto)
    return finish(bytearray((MAGIC, TYPE_EXIT)), proto)


def encode_stats_query(proto: int) -> bytes:
    check_proto(proto)
    return finish(bytearray((MAGIC, TYPE_STATS_QUERY)), proto)


def encode_bus_stats_query(proto: int) -> bytes:
    check_proto(proto)
    return finish(bytearray((MAGIC, TYPE_BUS_STATS_QUERY)), proto)


def encode_tx_batch(frames: Sequence[Frame], proto: int) -> bytes:
    check_proto(proto)
    if not 1 <= len(frames) <= MAX_BATCH:
        raise ProtocolError(f"批量 TX 需要 1..{MAX_BATCH} 帧")
    out = bytearray((MAGIC, TYPE_TX_BATCH, len(frames)))
    for frame in frames:
        validate_frame(frame)
        out.append(frame.flags())
        out.append(frame.dlc_code())
        out += struct.pack("<I", frame.id)
        if frame.has_timestamp:
            out += struct.pack("<I", frame.timestamp & 0xFFFFFFFF)
        out += frame.payload()
    return finish(out, proto)


def encode_rx_record(frame: Frame, timestamp: int, proto: int) -> bytes:
    """设备 -> 主机 0x02 单帧上报；timestamp 无条件写入。"""
    check_proto(proto)
    validate_frame(frame)
    flags = frame.flags() & ~FLAG_TS
    out = bytearray((MAGIC, TYPE_RX_REPORT, 1, flags, frame.dlc_code()))
    out += struct.pack("<I", frame.id)
    out += struct.pack("<I", timestamp & 0xFFFFFFFF)
    out += frame.payload()
    return finish(out, proto)


def encode_tx_done(completed: int, dropped: int, proto: int) -> bytes:
    check_proto(proto)
    return finish(
        bytearray((MAGIC, TYPE_TX_DONE))
        + struct.pack("<II", completed & 0xFFFFFFFF, dropped & 0xFFFFFFFF),
        proto,
    )


def encode_stats(stats: Dict[str, int], proto: int) -> bytes:
    check_proto(proto)
    keys = (
        "tx_frames",
        "rx_frames",
        "rx_pool_drop",
        "rx_enqueue_drop",
        "rx_fifo_lost",
        "bus_off_count",
    )
    out = bytearray((MAGIC, TYPE_STATS_RESPONSE))
    out += struct.pack("<6I", *(int(stats.get(k, 0)) & 0xFFFFFFFF for k in keys))
    return finish(out, proto)


def encode_error(code: int, proto: int) -> bytes:
    check_proto(proto)
    return finish(bytearray((MAGIC, TYPE_ERROR, code & 0xFF)), proto)


def encode_autobaud_request(timeout_ms: int, proto: int) -> bytes:
    check_proto(proto)
    if not 0 <= timeout_ms <= 0xFFFF:
        raise ProtocolError("timeout_ms 必须在 0..65535")
    return finish(bytearray((MAGIC, TYPE_AUTOBAUD)) + struct.pack("<H", timeout_ms), proto)


def encode_autobaud_response(
    rate_code: int, detected: int, elapsed_ms: int, proto: int
) -> bytes:
    check_proto(proto)
    out = bytearray((MAGIC, TYPE_AUTOBAUD_RESPONSE, rate_code & 0xFF))
    out += struct.pack("<HH", detected & 0xFFFF, elapsed_ms & 0xFFFF)
    return finish(out, proto)


def encode_filter_request(
    std_id: int, std_mask: int, ext_id: int, ext_mask: int, proto: int
) -> bytes:
    check_proto(proto)
    if not 0 <= std_id <= 0x7FF or not 0 <= std_mask <= 0x7FF:
        raise ProtocolError("标准 ID/mask 必须在 0..0x7FF")
    if not 0 <= ext_id <= 0x1FFFFFFF or not 0 <= ext_mask <= 0x1FFFFFFF:
        raise ProtocolError("扩展 ID/mask 必须在 0..0x1FFFFFFF")
    out = bytearray((MAGIC, TYPE_FILTER))
    out += struct.pack("<HHII", std_id, std_mask, ext_id, ext_mask)
    return finish(out, proto)


def encode_filter_ack(
    std_id: int, std_mask: int, ext_id: int, ext_mask: int, proto: int
) -> bytes:
    check_proto(proto)
    out = bytearray((MAGIC, TYPE_FILTER_ACK))
    out += struct.pack("<HHII", std_id, std_mask, ext_id, ext_mask)
    return finish(out, proto)


def encode_error_event(
    event: int, bus_state: int, tec: int, rec: int, timestamp: int, proto: int
) -> bytes:
    check_proto(proto)
    out = bytearray(
        (MAGIC, TYPE_ERR_EVENT, event & 0xFF, bus_state & 0xFF, tec & 0xFF, rec & 0xFF)
    )
    out += struct.pack("<I", timestamp & 0xFFFFFFFF)
    return finish(out, proto)


def encode_bus_stats(stats: Dict[str, int], proto: int) -> bytes:
    check_proto(proto)
    out = bytearray(
        (
            MAGIC,
            TYPE_BUS_STATS_RESPONSE,
            int(stats.get("bus_state", 0)) & 0xFF,
            int(stats.get("tec", 0)) & 0xFF,
            int(stats.get("rec", 0)) & 0xFF,
            0,
        )
    )
    out += struct.pack(
        "<14I", *(int(stats.get(key, 0)) & 0xFFFFFFFF for key in BUS_STATS_KEYS)
    )
    return finish(out, proto)


def encode_timesync_request(host_ms: int, proto: int) -> bytes:
    check_proto(proto)
    out = bytearray((MAGIC, TYPE_TIMESYNC))
    out += struct.pack("<I", host_ms & 0xFFFFFFFF)
    return finish(out, proto)


def encode_timesync_response(
    device_tick: int, device_ms: int, host_ms_echo: int, proto: int
) -> bytes:
    check_proto(proto)
    out = bytearray((MAGIC, TYPE_TIMESYNC_RESPONSE))
    out += struct.pack(
        "<III",
        device_tick & 0xFFFFFFFF,
        device_ms & 0xFFFFFFFF,
        host_ms_echo & 0xFFFFFFFF,
    )
    return finish(out, proto)


# ---------------------------------------------------------------------------
# 流式解码
# ---------------------------------------------------------------------------


class StreamDecoder:
    """增量解析 device -> host 字节流；host_side=True 时也解析主机记录。"""

    def __init__(self, proto: int = PROTO_V2, host_side: bool = False) -> None:
        check_proto(proto)
        self.proto = proto
        self.host_side = host_side
        self.buf = bytearray()
        self.resyncs = 0
        self.crc_errors = 0

    def feed(self, data: bytes) -> List[Dict[str, Any]]:
        self.buf += data
        records: List[Dict[str, Any]] = []
        while True:
            record = self._parse_one()
            if record is None:
                break
            if record is False:
                continue
            records.append(record)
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
        actual = crc16_ccitt_false(bytes(self.buf[: total - 2]))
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
        if not self.buf:
            return None
        if self.buf[0] != MAGIC:
            index = self.buf.find(bytes((MAGIC,)))
            if index < 0:
                self.buf.clear()
                self.resyncs += 1
                return None
            del self.buf[:index]
            self.resyncs += 1
        if len(self.buf) < 2:
            return None

        type_ = self.buf[1]
        crc_len = self._crc_len()

        if type_ == TYPE_ENTER:
            if self.proto == PROTO_V1:
                total = 3 if self.host_side and len(self.buf) >= 3 and self.buf[2] == PROTO_V1 else 2
                return self._fixed("enter", total, {"proto": PROTO_V1})
            total = 6
            if len(self.buf) >= 3 and self.buf[2] != PROTO_V2:
                self._resync()
                return False
            return self._fixed("enter", total, {"proto": PROTO_V2})

        if type_ == TYPE_EXIT:
            return self._fixed("exit", 2 + crc_len, {})
        if type_ == TYPE_STATS_QUERY:
            return self._fixed("stats_query", 2 + crc_len, {})
        if type_ == TYPE_BUS_STATS_QUERY:
            return self._fixed("bus_stats_query", 2 + crc_len, {})
        if type_ == TYPE_TX_DONE:
            total = 10 + crc_len
            if len(self.buf) < total:
                return None
            if not self._check_crc(total):
                self._resync()
                return False
            completed, dropped = struct.unpack_from("<II", self.buf, 2)
            return self._fixed(
                "tx_done", total, {"completed": completed, "dropped": dropped}
            )
        if type_ == TYPE_STATS_RESPONSE:
            total = 26 + crc_len
            if len(self.buf) < total:
                return None
            if not self._check_crc(total):
                self._resync()
                return False
            values = struct.unpack_from("<6I", self.buf, 2)
            return self._fixed(
                "stats",
                total,
                {
                    "stats": dict(
                        zip(
                            (
                                "tx_frames",
                                "rx_frames",
                                "rx_pool_drop",
                                "rx_enqueue_drop",
                                "rx_fifo_lost",
                                "bus_off_count",
                            ),
                            values,
                        )
                    )
                },
            )
        if type_ == TYPE_ERROR:
            total = 3 + crc_len
            if len(self.buf) < total:
                return None
            if not self._check_crc(total):
                self._resync()
                return False
            code = self.buf[2]
            return self._fixed(
                "error",
                total,
                {"code": code, "name": ERROR_NAMES.get(code, "unknown")},
            )
        if type_ == TYPE_AUTOBAUD:
            total = 4 + crc_len
            if len(self.buf) < total:
                return None
            if not self._check_crc(total):
                self._resync()
                return False
            timeout_ms = struct.unpack_from("<H", self.buf, 2)[0]
            return self._fixed("autobaud_request", total, {"timeout_ms": timeout_ms})
        if type_ == TYPE_AUTOBAUD_RESPONSE:
            total = 7 + crc_len
            if len(self.buf) < total:
                return None
            if not self._check_crc(total):
                self._resync()
                return False
            rate_code = self.buf[2]
            detected, elapsed_ms = struct.unpack_from("<HH", self.buf, 3)
            return self._fixed(
                "autobaud",
                total,
                {
                    "rate_code": rate_code,
                    "detected": detected,
                    "elapsed_ms": elapsed_ms,
                },
            )
        if type_ in (TYPE_FILTER, TYPE_FILTER_ACK):
            total = 14 + crc_len
            if len(self.buf) < total:
                return None
            if not self._check_crc(total):
                self._resync()
                return False
            std_id, std_mask, ext_id, ext_mask = struct.unpack_from("<HHII", self.buf, 2)
            return self._fixed(
                "filter_request" if type_ == TYPE_FILTER else "filter_ack",
                total,
                {
                    "std_id": std_id,
                    "std_mask": std_mask,
                    "ext_id": ext_id,
                    "ext_mask": ext_mask,
                },
            )
        if type_ in (TYPE_ERR_EVENT, TYPE_ERR_ACK):
            total = 10 + crc_len
            if len(self.buf) < total:
                return None
            if not self._check_crc(total):
                self._resync()
                return False
            event, bus_state, tec, rec = self.buf[2], self.buf[3], self.buf[4], self.buf[5]
            timestamp = struct.unpack_from("<I", self.buf, 6)[0]
            return self._fixed(
                "error_event" if type_ == TYPE_ERR_EVENT else "error_ack",
                total,
                {
                    "event": event,
                    "event_name": ERR_EVENT_NAMES.get(event, "unknown"),
                    "bus_state": bus_state,
                    "bus_state_name": BUS_STATE_NAMES.get(bus_state, "unknown"),
                    "tec": tec,
                    "rec": rec,
                    "timestamp": timestamp,
                },
            )
        if type_ == TYPE_BUS_STATS_RESPONSE:
            total = 62 + crc_len
            if len(self.buf) < total:
                return None
            if not self._check_crc(total):
                self._resync()
                return False
            bus_state, tec, rec, reserved = self.buf[2], self.buf[3], self.buf[4], self.buf[5]
            if reserved != 0:
                self._resync()
                return False
            values = struct.unpack_from("<14I", self.buf, 6)
            stats = {
                "bus_state": bus_state,
                "bus_state_name": BUS_STATE_NAMES.get(bus_state, "unknown"),
                "tec": tec,
                "rec": rec,
            }
            stats.update(zip(BUS_STATS_KEYS, values))
            return self._fixed("bus_stats", total, {"stats": stats})
        if type_ == TYPE_TIMESYNC:
            total = 6 + crc_len
            if len(self.buf) < total:
                return None
            if not self._check_crc(total):
                self._resync()
                return False
            host_ms = struct.unpack_from("<I", self.buf, 2)[0]
            return self._fixed("timesync_request", total, {"host_ms": host_ms})
        if type_ == TYPE_TIMESYNC_RESPONSE:
            total = 14 + crc_len
            if len(self.buf) < total:
                return None
            if not self._check_crc(total):
                self._resync()
                return False
            device_tick, device_ms, host_ms_echo = struct.unpack_from("<III", self.buf, 2)
            return self._fixed(
                "timesync",
                total,
                {
                    "device_tick": device_tick,
                    "device_ms": device_ms,
                    "host_ms_echo": host_ms_echo,
                },
            )
        if type_ in (TYPE_TX_BATCH, TYPE_RX_REPORT):
            return self._parse_batch(type_)

        self._resync()
        return False

    def _parse_batch(self, type_: int):
        if len(self.buf) < 3:
            return None
        count = self.buf[2]
        if count < 1 or count > MAX_BATCH:
            self._resync()
            return False

        is_rx = type_ == TYPE_RX_REPORT
        frames: List[Frame] = []
        offset = 3
        for _ in range(count):
            if len(self.buf) < offset + 6:
                return None
            flags = self.buf[offset]
            dlc = self.buf[offset + 1]
            frame_id = struct.unpack_from("<I", self.buf, offset + 2)[0]
            offset += 6
            try:
                payload_len = payload_len_from_flags(flags, dlc)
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

            has_timestamp = is_rx or bool(flags & FLAG_TS)
            timestamp = 0
            if has_timestamp:
                if len(self.buf) < offset + 4:
                    return None
                timestamp = struct.unpack_from("<I", self.buf, offset)[0]
                offset += 4

            if len(self.buf) < offset + payload_len:
                return None
            data = bytes(self.buf[offset : offset + payload_len])
            offset += payload_len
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
                    has_timestamp=has_timestamp,
                    dlc=dlc,
                )
            )

        total = offset + self._crc_len()
        if len(self.buf) < total:
            return None
        if not self._check_crc(total):
            self._resync()
            return False
        raw = bytes(self.buf[:total])
        del self.buf[:total]
        return {"type": "rx" if is_rx else "tx_batch", "frames": frames, "raw": raw}


# ---------------------------------------------------------------------------
# 传输层：真实串口 / 内存假设备
# ---------------------------------------------------------------------------


class Transport(Protocol):
    def write(self, data: bytes) -> None:
        ...

    def read(self, timeout: float = 0.1) -> bytes:
        ...


class SerialTransport:
    def __init__(self, ser: object) -> None:
        self.ser = ser

    def write(self, data: bytes) -> None:
        self.ser.write(data)  # type: ignore[attr-defined]
        flush = getattr(self.ser, "flush", None)
        if flush is not None:
            flush()

    def read(self, timeout: float = 0.1) -> bytes:
        deadline = time.monotonic() + timeout
        while True:
            waiting = int(getattr(self.ser, "in_waiting", 0))
            if waiting:
                return self.ser.read(waiting)  # type: ignore[attr-defined]
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return b""
            time.sleep(min(0.005, remaining))


def open_serial(port: str, baud: int) -> SerialTransport:
    try:
        import serial  # type: ignore[import-not-found]
    except ImportError:
        raise SystemExit(
            "真实串口模式需要 pyserial：pip install pyserial（--self-test 不需要）"
        ) from None
    return SerialTransport(serial.Serial(port, baud, timeout=0.05))


def ascii_command(transport: Transport, command: str, timeout: float = 0.5) -> bytes:
    """发送 ASCII 命令（C/S/Y/H1/O），读到 CR 或 BEL。"""
    transport.write((command + "\r").encode("ascii"))
    deadline = time.monotonic() + timeout
    data = bytearray()
    while time.monotonic() < deadline:
        chunk = transport.read(min(0.05, max(0.0, deadline - time.monotonic())))
        if chunk:
            data += chunk
            if b"\r" in data or b"\a" in data:
                break
    return bytes(data)


class FakeBulkDevice:
    """内存假设备：按固件行为回应批量记录，用于 --self-test。"""

    def __init__(self, proto: int = PROTO_V2) -> None:
        self.proto = proto
        self.rx = bytearray()
        self.writes: List[bytes] = []
        self.host_decoder = StreamDecoder(proto, host_side=True)
        self.active = False
        self.tx_timestamp = 0

    def queue(self, data: bytes) -> None:
        self.rx += data

    def write(self, data: bytes) -> None:
        self.writes.append(bytes(data))
        for record in self.host_decoder.feed(data):
            self._handle(record)

    def _handle(self, record: Dict[str, Any]) -> None:
        kind = record["type"]
        if kind == "enter":
            self.active = True
            self.queue(encode_enter_ack(self.proto))
        elif kind == "exit":
            self.queue(encode_exit(self.proto))
            self.active = False
        elif kind == "tx_batch":
            for frame in record["frames"]:
                self.queue(encode_rx_record(frame, self.tx_timestamp, self.proto))
                self.tx_timestamp += 0x100
            self.queue(encode_tx_done(len(record["frames"]), 0, self.proto))
        elif kind == "stats_query":
            self.queue(
                encode_stats(
                    {
                        "tx_frames": 1,
                        "rx_frames": 2,
                        "rx_pool_drop": 0,
                        "rx_enqueue_drop": 0,
                        "rx_fifo_lost": 0,
                        "bus_off_count": 0,
                    },
                    self.proto,
                )
            )
        elif kind == "bus_stats_query":
            stats = {key: 0 for key in BUS_STATS_KEYS}
            stats.update({"bus_state": 0, "tec": 0, "rec": 0})
            self.queue(encode_bus_stats(stats, self.proto))
        elif kind == "autobaud_request":
            self.queue(encode_autobaud_response(6, 10, 900, self.proto))
        elif kind == "filter_request":
            self.queue(
                encode_filter_ack(
                    record["std_id"],
                    record["std_mask"],
                    record["ext_id"],
                    record["ext_mask"],
                    self.proto,
                )
            )
        elif kind == "timesync_request":
            self.queue(
                encode_timesync_response(0x00010002, 1234, record["host_ms"], self.proto)
            )
        elif kind == "err_ack":
            pass
        else:
            self.queue(encode_error(3, self.proto))

    def read(self, timeout: float = 0.1) -> bytes:
        del timeout
        if not self.rx:
            return b""
        data = bytes(self.rx)
        self.rx.clear()
        return data


class Link:
    """一条已进入批量模式的会话。"""

    def __init__(self, transport: Transport, proto: int = PROTO_V2, timeout: float = 1.0) -> None:
        check_proto(proto)
        self.transport = transport
        self.proto = proto
        self.timeout = timeout
        self.decoder = StreamDecoder(proto)
        self.pending: List[Dict[str, Any]] = []

    def wait_for(
        self,
        predicate: Callable[[Dict[str, Any]], bool],
        timeout: Optional[float] = None,
    ) -> Optional[Dict[str, Any]]:
        deadline = time.monotonic() + (self.timeout if timeout is None else timeout)
        while time.monotonic() < deadline:
            for index, record in enumerate(self.pending):
                if predicate(record):
                    return self.pending.pop(index)
            chunk = self.transport.read(
                min(0.05, max(0.0, deadline - time.monotonic()))
            )
            if chunk:
                self.pending.extend(self.decoder.feed(chunk))
        return None

    def enter(self) -> Dict[str, Any]:
        self.transport.write(encode_enter(self.proto))
        record = self.wait_for(lambda r: r["type"] in ("enter", "error"))
        if record is None:
            raise ProtocolError("进入批量模式超时")
        if record["type"] == "error":
            raise ProtocolError(f"进入失败: {record['name']} ({record['code']})")
        return record

    def exit(self) -> Dict[str, Any]:
        self.transport.write(encode_exit(self.proto))
        record = self.wait_for(lambda r: r["type"] in ("exit", "error"))
        if record is None:
            raise ProtocolError("退出批量模式超时")
        if record["type"] == "error":
            raise ProtocolError(f"退出失败: {record['name']} ({record['code']})")
        return record

    def send_tx(self, frames: Sequence[Frame]) -> bytes:
        wire = encode_tx_batch(frames, self.proto)
        self.transport.write(wire)
        return wire

    def query_stats(self) -> Dict[str, Any]:
        self.transport.write(encode_stats_query(self.proto))
        record = self.wait_for(lambda r: r["type"] in ("stats", "error"))
        if record is None:
            raise ProtocolError("统计查询超时")
        if record["type"] == "error":
            raise ProtocolError(f"统计查询失败: {record['name']}")
        return record

    def query_bus_stats(self) -> Dict[str, Any]:
        self.transport.write(encode_bus_stats_query(self.proto))
        record = self.wait_for(lambda r: r["type"] in ("bus_stats", "error"))
        if record is None:
            raise ProtocolError("总线统计查询超时")
        if record["type"] == "error":
            raise ProtocolError(f"总线统计查询失败: {record['name']}")
        return record

    def set_filter(
        self, std_id: int, std_mask: int, ext_id: int, ext_mask: int
    ) -> Dict[str, Any]:
        self.transport.write(
            encode_filter_request(std_id, std_mask, ext_id, ext_mask, self.proto)
        )
        record = self.wait_for(lambda r: r["type"] in ("filter_ack", "error"))
        if record is None:
            raise ProtocolError("过滤器设置超时")
        if record["type"] == "error":
            raise ProtocolError(f"过滤器设置失败: {record['name']}")
        return record

    def autobaud(self, timeout_ms: int = 100) -> Dict[str, Any]:
        self.transport.write(encode_autobaud_request(timeout_ms, self.proto))
        wait = max(self.timeout, len(AUTOBAUD_RATES) * timeout_ms / 1000.0 + 2.0)
        record = self.wait_for(lambda r: r["type"] in ("autobaud", "error"), wait)
        if record is None:
            raise ProtocolError("自动波特率超时")
        if record["type"] == "error":
            raise ProtocolError(f"自动波特率失败: {record['name']}")
        return record

    def timesync(self, host_ms: int) -> Dict[str, Any]:
        self.transport.write(encode_timesync_request(host_ms, self.proto))
        record = self.wait_for(lambda r: r["type"] in ("timesync", "error"))
        if record is None:
            raise ProtocolError("时间同步超时")
        if record["type"] == "error":
            raise ProtocolError(f"时间同步失败: {record['name']}")
        return record

    def read_records(self, seconds: float) -> List[Dict[str, Any]]:
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            chunk = self.transport.read(
                min(0.05, max(0.0, deadline - time.monotonic()))
            )
            if chunk:
                self.pending.extend(self.decoder.feed(chunk))
        records = self.pending
        self.pending = []
        return records


# ---------------------------------------------------------------------------
# 格式化
# ---------------------------------------------------------------------------


def hexdump(data: bytes, prefix: str = "") -> str:
    if not data:
        return prefix + "(empty)"
    rows: List[str] = []
    for offset in range(0, len(data), 16):
        chunk = data[offset : offset + 16]
        hex_part = " ".join(f"{byte:02X}" for byte in chunk)
        text_part = "".join(chr(byte) if 32 <= byte < 127 else "." for byte in chunk)
        rows.append(f"{prefix}{offset:04X}  {hex_part:<47}  |{text_part}|")
    return "\n".join(rows)


def format_frame(frame: Frame) -> str:
    flags: List[str] = []
    if frame.ext:
        flags.append("EXT")
    if frame.fd:
        flags.append("FD")
    if frame.brs:
        flags.append("BRS")
    if frame.rtr:
        flags.append("RTR")
    if frame.esi:
        flags.append("ESI")
    flag_text = "+".join(flags) if flags else "CLASSIC"
    timestamp = f" ts={frame.timestamp}" if frame.has_timestamp else ""
    data_text = frame.data.hex().upper() if frame.data else "-"
    return (
        f"{flag_text:>7}  ID=0x{frame.id:0{8 if frame.ext else 3}X}  "
        f"DLC={frame.dlc_code():X}({len(frame.data)}B){timestamp}  {data_text}"
    )


def format_record(record: Dict[str, Any]) -> str:
    kind = record["type"]
    if kind in ("rx", "tx_batch"):
        lines = [f"{kind.upper()} count={len(record['frames'])}"]
        lines.extend("  " + format_frame(frame) for frame in record["frames"])
        return "\n".join(lines)
    if kind == "tx_done":
        return f"TX-DONE completed={record['completed']} dropped={record['dropped']}"
    if kind == "stats":
        return "STATS " + " ".join(
            f"{key}={value}" for key, value in record["stats"].items()
        )
    if kind == "error":
        return f"ERROR code={record['code']} ({record['name']})"
    if kind == "autobaud":
        rate = record["rate_code"]
        rate_text = "none" if rate == AUTOBAUD_NONE else f"{rate} ({AUTOBAUD_RATES[rate]} bps)"
        return f"AUTOBAUD rate={rate_text} detected={record['detected']} elapsed_ms={record['elapsed_ms']}"
    if kind == "filter_ack":
        return (
            f"FILTER-ACK std=0x{record['std_id']:03X}/0x{record['std_mask']:03X} "
            f"ext=0x{record['ext_id']:08X}/0x{record['ext_mask']:08X}"
        )
    if kind == "error_event":
        return (
            f"ERR-EVENT {record['event_name']} bus_state={record['bus_state_name']} "
            f"tec={record['tec']} rec={record['rec']} ts_ms={record['timestamp']}"
        )
    if kind == "bus_stats":
        stats = record["stats"]
        return (
            f"BUS-STATS state={stats['bus_state_name']} tec={stats['tec']} rec={stats['rec']} "
            f"tx={stats['tx_frames']} rx={stats['rx_frames']} drop={stats['err_drop']}"
        )
    if kind == "timesync":
        return (
            f"TIMESYNC tick={record['device_tick']} device_ms={record['device_ms']} "
            f"echo=0x{record['host_ms_echo']:08X}"
        )
    if kind in ("enter", "exit", "stats_query", "bus_stats_query"):
        return kind.upper()
    return str(record)


# ---------------------------------------------------------------------------
# 自测
# ---------------------------------------------------------------------------


def self_test() -> int:
    def check(condition: bool, message: str) -> None:
        if not condition:
            raise AssertionError(message)

    # 1) CRC 已知向量与 v2 固定记录。
    check(crc16_ccitt_false(b"123456789") == 0x29B1, "CRC known vector")
    check(encode_enter(PROTO_V2).hex() == "55000200dc2b", "v2 enter bytes")
    check(encode_exit(PROTO_V2).hex() == "557f3d63", "v2 exit bytes")
    check(encode_stats_query(PROTO_V2).hex() == "550326dc", "stats query bytes")
    check(
        encode_timesync_request(0x12345678, PROTO_V2).hex() == "5509785634120345",
        "timesync request bytes",
    )

    classic = Frame(0x123, bytes.fromhex("0102030405060708"))
    check(
        encode_tx_batch([classic], PROTO_V2).hex()
        == "5501010008230100000102030405060708db3a",
        "tx batch fixed bytes",
    )

    # 2) 固定 RX / TX-DONE 记录解码。
    decoder = StreamDecoder(PROTO_V2)
    records = decoder.feed(
        bytes.fromhex("550201000823010000341200001122334455667788c2ef")
    )
    check(len(records) == 1 and records[0]["type"] == "rx", "rx decode type")
    rx_frame = records[0]["frames"][0]
    check(rx_frame.id == 0x123 and rx_frame.timestamp == 0x1234, "rx decode id/ts")
    check(rx_frame.data == bytes.fromhex("1122334455667788"), "rx decode data")

    # TX 帧带 TS 时，编码成 RX 记录必须清掉 TS 位并写入单独的时间戳。
    ts_frame = Frame(0x456, b"\xAA", has_timestamp=True, timestamp=0x99)
    rx_wire = encode_rx_record(ts_frame, 0x1234, PROTO_V2)
    ts_record = StreamDecoder(PROTO_V2).feed(rx_wire)[0]
    check((ts_record["raw"][3] & FLAG_TS) == 0, "rx record clears TS flag")
    check(ts_record["frames"][0].timestamp == 0x1234, "rx record timestamp")

    # TX 批次的 TS 位与 timestamp 字段往返。
    tx_ts_wire = encode_tx_batch([ts_frame], PROTO_V2)
    tx_ts_record = StreamDecoder(PROTO_V2).feed(tx_ts_wire)[0]
    check(tx_ts_record["frames"][0].has_timestamp, "tx batch TS flag")
    check(tx_ts_record["frames"][0].timestamp == 0x99, "tx batch timestamp")

    records = StreamDecoder(PROTO_V2).feed(
        bytes.fromhex("55820100000000000000c3fb")
    )
    check(
        len(records) == 1
        and records[0]["type"] == "tx_done"
        and records[0]["completed"] == 1,
        "tx_done decode",
    )

    # 3) 假设备完整会话。
    device = FakeBulkDevice(PROTO_V2)
    link = Link(device, PROTO_V2)
    link.enter()

    frames = [
        Frame(0x123, bytes.fromhex("1122334455667788")),
        Frame(
            0x1ABCDE,
            bytes.fromhex("0102030405060708090A0B0C"),
            ext=True,
            fd=True,
            brs=True,
            dlc=9,
        ),
    ]
    tx_wire = link.send_tx(frames)
    records = link.read_records(0.05)
    rx_records = [r for r in records if r["type"] == "rx"]
    done_records = [r for r in records if r["type"] == "tx_done"]
    check(len(rx_records) == 2, "fake rx count")
    check(rx_records[0]["frames"][0].id == 0x123, "fake rx id")
    check(len(done_records) == 1 and done_records[0]["completed"] == 2, "fake tx_done")

    stats = link.query_stats()
    check(stats["stats"]["tx_frames"] == 1, "fake stats")
    bus = link.query_bus_stats()
    check(bus["stats"]["bus_state_name"] == "active", "fake bus stats")
    ack = link.set_filter(0x123, 0x7FF, 0x1ABCDE00, 0x1FFFFFFF)
    check(ack["std_id"] == 0x123 and ack["ext_mask"] == 0x1FFFFFFF, "fake filter ack")
    auto = link.autobaud(100)
    check(auto["rate_code"] == 6 and auto["detected"] == 10, "fake autobaud")
    sync = link.timesync(0x12345678)
    check(sync["host_ms_echo"] == 0x12345678, "fake timesync echo")
    link.exit()

    # 4) v1 快速验证：显式进入、TX、RX、退出。
    device_v1 = FakeBulkDevice(PROTO_V1)
    link_v1 = Link(device_v1, PROTO_V1)
    link_v1.enter()
    link_v1.send_tx([Frame(0x321, b"\xAA")])
    records = link_v1.read_records(0.05)
    check(any(r["type"] == "rx" for r in records), "v1 rx")
    link_v1.exit()

    print("Bulk binary self-test")
    print("v2 enter:")
    print(hexdump(encode_enter(PROTO_V2), "  "))
    print("TX batch (2 frames):")
    print(hexdump(tx_wire, "  "))
    print("RX record:")
    print(hexdump(rx_records[0]["raw"], "  "))
    print("TX-DONE record:")
    print(hexdump(done_records[0]["raw"], "  "))
    print("PASS")
    return 0


# ---------------------------------------------------------------------------
# 命令行
# ---------------------------------------------------------------------------


def parse_spec(
    spec: str, *, ext: bool, fd: bool, brs: bool, rtr: bool = False
) -> Frame:
    if "#" in spec:
        id_text, data_text = spec.split("#", 1)
    else:
        id_text, data_text = spec, ""
    try:
        frame_id = int(id_text, 16)
    except ValueError:
        raise ProtocolError(f"非法 ID: {id_text!r}") from None

    if rtr:
        dlc = int(data_text, 16) if data_text else 8
        return Frame(frame_id, b"", ext=ext, rtr=True, dlc=dlc)

    if not data_text:
        data = b""
    else:
        if len(data_text) % 2:
            raise ProtocolError("数据必须是偶数个十六进制字符")
        try:
            data = bytes.fromhex(data_text)
        except ValueError:
            raise ProtocolError(f"非法数据: {data_text!r}") from None
    return Frame(frame_id, data, ext=ext, fd=fd, brs=brs)


def parse_filter(text: str, extended: bool) -> Tuple[int, int]:
    if ":" not in text:
        raise ProtocolError(f"过滤器格式应为 ID:MASK: {text!r}")
    id_text, mask_text = text.split(":", 1)
    try:
        filter_id = int(id_text, 16)
        mask = int(mask_text, 16)
    except ValueError:
        raise ProtocolError(f"非法过滤器: {text!r}") from None
    limit = 0x1FFFFFFF if extended else 0x7FF
    if not 0 <= filter_id <= limit or not 0 <= mask <= limit:
        raise ProtocolError(f"过滤器超出 {'29' if extended else '11'} 位范围")
    return filter_id, mask


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="最小二进制批量模式例程（标准库；真实串口可选 pyserial）",
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("--self-test", action="store_true", help="内存假设备自测")
    parser.add_argument("--port", "-p", help="串口，例如 /dev/ttyACM0、COM7")
    parser.add_argument("--baud", type=int, default=115200, help="pyserial 波特率（固件忽略）")
    parser.add_argument("--proto", type=int, choices=(1, 2), default=2, help="线协议版本")
    parser.add_argument("--bitrate", type=int, metavar="N", help="S<N> 标称波特率索引")
    parser.add_argument("--data-bitrate", type=int, metavar="N", help="Y<N> 数据波特率索引")
    parser.add_argument("--open", action="store_true", help="配置后发送 O 开通道")
    parser.add_argument(
        "--send-classic", action="append", default=[], metavar="ID#HEX",
        help="批量发送经典帧",
    )
    parser.add_argument(
        "--send-fd", action="append", default=[], metavar="ID#HEX",
        help="批量发送 FD 帧；配合 --brs",
    )
    parser.add_argument(
        "--send-rtr", action="append", default=[], metavar="ID[#DLC]",
        help="批量发送远程帧",
    )
    parser.add_argument("--ext", action="store_true", help="发送扩展 ID")
    parser.add_argument("--brs", action="store_true", help="FD 帧启用 BRS")
    parser.add_argument("--listen", type=float, default=1.0, metavar="SECONDS", help="接收时长")
    parser.add_argument("--stats", action="store_true", help="查询 0x83 统计")
    parser.add_argument("--bus-stats", action="store_true", help="查询 0x88 总线统计")
    parser.add_argument("--timesync", action="store_true", help="执行一次 0x09/0x89 时间同步")
    parser.add_argument("--filter-std", metavar="ID:MASK", help="标准过滤器（需 OFF_BUS）")
    parser.add_argument("--filter-ext", metavar="ID:MASK", help="扩展过滤器（需 OFF_BUS）")
    parser.add_argument(
        "--autobaud", nargs="?", type=int, const=100, metavar="TIMEOUT_MS",
        help="自动波特率扫描（默认每候选 100 ms，需 OFF_BUS）",
    )
    parser.add_argument("--keep", action="store_true", help="结束后保持批量模式")
    parser.add_argument("--hex", action="store_true", help="打印原始字节 hexdump")
    return parser


def run(args: argparse.Namespace) -> int:
    frames: List[Frame] = []
    for spec in args.send_classic:
        frames.append(parse_spec(spec, ext=args.ext, fd=False, brs=False))
    for spec in args.send_fd:
        frames.append(parse_spec(spec, ext=args.ext, fd=True, brs=args.brs))
    for spec in args.send_rtr:
        frames.append(parse_spec(spec, ext=args.ext, fd=False, brs=False, rtr=True))
    if len(frames) > MAX_BATCH:
        raise ProtocolError(f"单批最多 {MAX_BATCH} 帧，实际 {len(frames)}")

    std_filter = parse_filter(args.filter_std, False) if args.filter_std else None
    ext_filter = parse_filter(args.filter_ext, True) if args.filter_ext else None

    transport = open_serial(args.port, args.baud)

    def show(record: Dict[str, Any]) -> None:
        print(format_record(record))
        if args.hex and "raw" in record:
            print(hexdump(record["raw"], "  "))

    try:
        # 1) 先把设备拉回 ASCII，并在 OFF_BUS 下配置。
        for command in ["C"]:
            reply = ascii_command(transport, command)
            print(f"{command} -> {reply!r}")
        if args.bitrate is not None:
            reply = ascii_command(transport, f"S{args.bitrate:X}")
            print(f"S{args.bitrate:X} -> {reply!r}")
        if args.data_bitrate is not None:
            reply = ascii_command(transport, f"Y{args.data_bitrate:X}")
            print(f"Y{args.data_bitrate:X} -> {reply!r}")

        # 2) 批量模式需要增强模式 H1（固件只在 H1 下探测 0x55 0x00）。
        reply = ascii_command(transport, "H1")
        print(f"H1 -> {reply!r}")

        link: Optional[Link] = None
        need_off_bus = args.autobaud is not None or std_filter is not None or ext_filter is not None
        detected_rate: Optional[int] = None

        # 3) 自动波特率/过滤器必须在 OFF_BUS 下，因此在开通道之前先进入一次批量。
        if need_off_bus:
            link = Link(transport, args.proto)
            link.enter()
            if args.autobaud is not None:
                auto = link.autobaud(args.autobaud)
                show(auto)
                if auto["rate_code"] != AUTOBAUD_NONE:
                    detected_rate = int(auto["rate_code"])
            if std_filter is not None or ext_filter is not None:
                sid, smask = std_filter if std_filter else (0, 0)
                eid, emask = ext_filter if ext_filter else (0, 0)
                show(link.set_filter(sid, smask, eid, emask))
            link.exit()
            link = None

        # 4) 开通道。自动波特率检测到速率时先发 S<rate>。
        if detected_rate is not None:
            reply = ascii_command(transport, f"S{detected_rate:X}")
            print(f"S{detected_rate:X} -> {reply!r}")
        if args.open:
            reply = ascii_command(transport, "O")
            print(f"O -> {reply!r}")
        elif frames:
            print("WARN: 未给 --open，通道仍关闭；TX 会被设备计入 dropped", file=sys.stderr)

        # 5) 正式进入批量模式并收发。
        link = Link(transport, args.proto)
        link.enter()
        if frames:
            wire = link.send_tx(frames)
            if args.hex:
                print("TX batch:")
                print(hexdump(wire, "  "))

        if args.stats:
            show(link.query_stats())
        if args.bus_stats:
            show(link.query_bus_stats())
        if args.timesync:
            show(link.timesync(int(time.monotonic() * 1000.0) & 0xFFFFFFFF))

        if args.listen > 0:
            print(f"LISTEN {args.listen:g}s")
            for record in link.read_records(args.listen):
                show(record)

        if not args.keep:
            link.exit()
            reply = ascii_command(transport, "H0")
            print(f"H0 -> {reply!r}")
        return 0
    finally:
        close = getattr(transport.ser, "close", None)
        if close is not None:
            close()


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)
    if args.self_test:
        try:
            return self_test()
        except AssertionError as exc:
            print(f"FAIL: {exc}", file=sys.stderr)
            return 1
    if not args.port:
        parser.error("真实模式需要 --port（或使用 --self-test）")
    if args.brs and not args.send_fd:
        parser.error("--brs 需要至少一个 --send-fd")
    if args.brs and (args.send_classic or args.send_rtr):
        parser.error("--brs 只用于 --send-fd")
    try:
        return run(args)
    except (ProtocolError, OSError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
