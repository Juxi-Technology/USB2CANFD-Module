#!/usr/bin/env python3
"""juxi_canfd: WeAct USB2CANFD 二进制批量模式主机工具。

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

默认协议版本是 v2；`--proto v1` 可切回旧线格式。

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

  # 不接硬件，验证编解码/CRC/分片/失步恢复/记录文件
  python3 tools/juxi_canfd.py --self-test
"""

from __future__ import annotations

import argparse
import csv
import json
import os
import struct
import sys
import tempfile
import time
from dataclasses import dataclass
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple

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
TYPE_EXIT = 0x7F
TYPE_TX_DONE = 0x82
TYPE_STATS_RESPONSE = 0x83
TYPE_ERROR = 0x84
TYPE_AUTOBAUD_RESPONSE = 0x85
TYPE_FILTER_ACK = 0x86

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
                 interface: str = "can0") -> None:
        if nominal_bps <= 0:
            raise ProtocolError("记录时间戳需要正的标称波特率")
        lower = path.lower()
        if not lower.endswith((".csv", ".asc")):
            raise ProtocolError("--record 只支持 .csv 或 .asc")
        self.path = path
        self.nominal_bps = nominal_bps
        self.interface = interface
        self.is_csv = lower.endswith(".csv")
        self.last_raw: Optional[int] = None
        self.ext_ticks = 0
        self.handle = open(path, "w", encoding="utf-8", newline="")
        if self.is_csv:
            self.writer = csv.writer(self.handle)
            self.writer.writerow(
                ("timestamp_s", "id", "ext", "fd", "brs", "dlc", "data")
            )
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

    def write(self, frame: Frame) -> None:
        seconds = self._seconds(frame.timestamp)
        dlc = frame.dlc
        if dlc is None:
            dlc = dlc_from_len(len(frame.data)) if not frame.rtr else 0

        if self.is_csv:
            assert self.writer is not None
            self.writer.writerow(
                (
                    f"{seconds:.6f}",
                    f"0x{frame.id:X}",
                    int(frame.ext),
                    int(frame.fd),
                    int(frame.brs),
                    dlc,
                    frame.data.hex().upper(),
                )
            )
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
        self.handle.write(line + "\n")

    def close(self) -> None:
        if not self.handle.closed:
            self.handle.close()

    def __enter__(self) -> "FrameRecorder":
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()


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

    return f"UNKNOWN {record}{suffix}"


def v_suffix(record: Dict[str, Any]) -> str:
    proto = record.get("proto")
    return f" v{proto}" if proto else ""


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


def _print_records(records: Iterable[Dict[str, Any]], show_hex: bool,
                   nominal_bitrate: int) -> None:
    for record in records:
        print(format_record(record, show_hex, nominal_bitrate))


def _listen_and_print(link: JuxiCanfd, seconds: float,
                      max_frames: Optional[int],
                      recorder: Optional[FrameRecorder], show_hex: bool,
                      nominal_bitrate: int) -> int:
    """接收并打印；seconds <= 0 且 max_frames 为 None 时不监听。

    返回收到的 RX 帧数。max_frames 达到后退出（可能在同一记录内多收几帧，
    当前设备 count=1，因此最多 1 帧）。
    """
    deadline = time.monotonic() + seconds if seconds > 0 else None
    seen = 0

    while True:
        if deadline is not None and time.monotonic() >= deadline:
            break

        records = link.read_records(0.05)
        for record in records:
            print(format_record(record, show_hex, nominal_bitrate))
            if record["type"] == "rx":
                for frame in record["frames"]:
                    if recorder is not None:
                        recorder.write(frame)
                seen += len(record["frames"])

        if max_frames is not None and seen >= max_frames:
            break
        if deadline is None and max_frames is None:
            break

    return seen


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="WeAct USB2CANFD 二进制批量模式主机工具",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__,
    )
    parser.add_argument("--port", "-p", help="串口设备，例如 /dev/ttyACM0 或 COM7")
    parser.add_argument("--baud", type=int, default=115200,
                        help="CDC 波特率（固件忽略，仅 pyserial 需要）")
    parser.add_argument("--proto", type=int, choices=(1, 2), default=2,
                        help="线协议版本：1=无 CRC（旧格式），2=CRC16（默认）")
    parser.add_argument("--self-test", action="store_true",
                        help="不接硬件，运行编解码/CRC/分片/失步/记录测试")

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
    parser.add_argument("--listen", type=float, default=0.0, metavar="SECONDS",
                        help="接收并打印 SECONDS 秒")
    parser.add_argument("--wait", type=float, default=0.5, metavar="SECONDS",
                        help="发送 TX 后等待完成/RX 记录的秒数（默认 0.5）")
    parser.add_argument("--count", type=int, metavar="N",
                        help="收到 N 帧 RX 后停止（未给 --listen 时一直等到 N 帧）")
    parser.add_argument("--record", metavar="PATH.csv|PATH.asc",
                        help="把 RX 帧带时间戳写入 CSV 或 candump 风格 ASC")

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


def _enter_bulk(ser: Any, proto: int, timeout: float = 1.0) -> JuxiCanfd:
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
    print("MODE enhance")
    print("MODE bulk")
    return link


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)

    if args.self_test:
        return self_test()

    if not args.port:
        parser.error("需要 --port（或使用 --self-test）")

    try:
        frames: List[Frame] = [parse_frame_spec(spec) for spec in args.tx]
        if args.json:
            frames.extend(load_json_frames(args.json))
        if len(frames) > MAX_BATCH:
            parser.error(f"单批最多 {MAX_BATCH} 帧，实际 {len(frames)}")

        std_filter = None
        ext_filter = None
        if args.filter_std:
            std_filter = parse_filter_spec(args.filter_std, False)
        if args.filter_ext:
            ext_filter = parse_filter_spec(args.filter_ext, True)

        if args.count is not None and args.count <= 0:
            parser.error("--count 必须为正数")

        nominal_bps = args.nominal_bitrate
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

    if frames and args.close_bus and not args.open_bus:
        print(
            "WARN: --close-bus 未配合 --open，通道处于关闭状态，"
            "TX 帧会被设备计入 dropped",
            file=sys.stderr,
        )

    need_off_bus_pre = (
        args.autobaud is not None
        or args.filter_std is not None
        or args.filter_ext is not None
    )
    if frames and need_off_bus_pre and not args.open_bus:
        print(
            "WARN: --autobaud/过滤器要求 OFF_BUS 且未提供 --open，"
            "通道保持关闭，TX 帧会被设备计入 dropped",
            file=sys.stderr,
        )

    ser = open_serial(args.port, args.baud)
    recorder: Optional[FrameRecorder] = None
    link: Optional[JuxiCanfd] = None
    try:
        if args.exit:
            was_bulk = ensure_ascii(ser, timeout=0.25)
            ascii_command(ser, "H0")
            print("MODE ascii" + (" (was bulk)" if was_bulk else ""))
            return 0

        # 1) 把设备拉回 ASCII，2) 配置总线，3) 需要时开通道，4) H1，5) 进入批量
        ensure_ascii(ser, timeout=0.25)

        need_off_bus = (
            args.autobaud is not None
            or std_filter is not None
            or ext_filter is not None
        )
        if need_off_bus and not args.close_bus:
            # 自动波特率与过滤器都要求 OFF_BUS；明确关闭而不是让设备回错误。
            print(f"C -> {ascii_command(ser, 'C')!r} (auto for autobaud/filter)")
        elif args.close_bus:
            print(f"C -> {ascii_command(ser, 'C')!r}")

        if args.bitrate is not None:
            print(f"S{args.bitrate} -> {ascii_command(ser, f'S{args.bitrate}')!r}")
        if args.data_bitrate is not None:
            print(
                f"Y{args.data_bitrate} -> "
                f"{ascii_command(ser, f'Y{args.data_bitrate}')!r}"
            )

        # 自动波特率/过滤器需要在进入批量后执行；若同时要求 --open，
        # 把开通道推迟到这些设置之后（重新进入批量）。
        defer_open = bool(need_off_bus and args.open_bus)
        if args.open_bus and not defer_open:
            print(f"O -> {ascii_command(ser, 'O')!r}")

        link = _enter_bulk(ser, args.proto)
        detected_rate: Optional[int] = None

        if args.autobaud is not None:
            auto = link.autobaud(args.autobaud)
            print(format_record(auto))
            if auto["rate_code"] != AUTOBAUD_NONE:
                detected_rate = int(auto["rate_code"])

        # 过滤器必须在 OFF_BUS 下设置；此时不要先开通道。
        if std_filter is not None or ext_filter is not None:
            std_id, std_mask = std_filter if std_filter else (0, 0)
            ext_id, ext_mask = ext_filter if ext_filter else (0, 0)
            ack = link.set_filter(std_id, std_mask, ext_id, ext_mask)
            print(format_record(ack))

        # 自动波特率/过滤器完成后，统一做一次“退出 -> S<检测速率> -> O -> 重进”。
        if defer_open:
            if args.autobaud is not None and detected_rate is None:
                print(
                    "WARN: 未检测到波特率，保持通道关闭；未发送 O",
                    file=sys.stderr,
                )
            else:
                link.exit()
                if detected_rate is not None:
                    print(
                        f"S{detected_rate} -> "
                        f"{ascii_command(ser, f'S{detected_rate}')!r}"
                    )
                print(f"O -> {ascii_command(ser, 'O')!r}")
                link = _enter_bulk(ser, args.proto)

        if frames:
            wire = link.send_tx(frames)
            if args.hex:
                print(f"TX-RAW {wire.hex(' ')}")

        if args.stats:
            _print_records([link.query_stats()], args.hex, args.nominal_bitrate)

        if args.record:
            recorder = FrameRecorder(args.record, nominal_bps)

        listen = args.listen
        if listen <= 0 and frames and not args.stats and args.count is None:
            listen = args.wait
        if listen > 0 or args.count is not None:
            _listen_and_print(
                link,
                listen,
                args.count,
                recorder,
                args.hex,
                args.nominal_bitrate,
            )

        if not args.keep:
            link.exit()
            print("MODE ascii")
            ascii_command(ser, "H0")

        return 0

    except ProtocolError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    finally:
        if recorder is not None:
            recorder.close()
        ser.close()


if __name__ == "__main__":
    raise SystemExit(main())
