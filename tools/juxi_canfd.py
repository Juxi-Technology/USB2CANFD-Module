#!/usr/bin/env python3
"""juxi_canfd: WeAct USB2CANFD 二进制批量模式主机工具。

线格式与固件 firmware/Source/App/slcan_bin.h / slcan_bulk.h 一致：
  - 所有多字节整数为小端序 (LE)
  - 0x55 0x00 进入批量模式，0x55 0x7F 退出
  - 0x55 0x01 count + 记录  批量 TX
  - 0x55 0x02 count + 记录  RX 上报
  - 0x55 0x03               统计查询
  - 0x55 0x82 + 2*u32       TX 完成统计（增量）
  - 0x55 0x83 + 6*u32       统计响应
  - 0x55 0x84 code          错误记录

本模块只依赖 Python 标准库；pyserial 在真正打开串口时才导入，
因此 `--self-test` 不需要硬件或 pyserial。

典型用法：
  # 配置 500k/2M、开通道、进入批量模式，发送一帧经典 8B，听 1 秒
  python3 tools/juxi_canfd.py --port /dev/ttyACM0 \
      --close-bus --bitrate 6 --data-bitrate 2 --open \
      --tx 123#1122334455667788 --listen 1

  # 用 JSON 发送 FD+BRS 16B 帧并查询统计
  python3 tools/juxi_canfd.py --port COM7 \
      --json '[{"id":"0x1ABCDE","ext":true,"fd":true,"brs":true,"data":"112233445566778899AABBCCDDEEFF00"}]' \
      --stats

  # 不接硬件，验证编解码/分片/失步恢复
  python3 tools/juxi_canfd.py --self-test
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
import time
from dataclasses import dataclass
from typing import Any, Dict, Iterable, List, Optional, Sequence

# ---------------------------------------------------------------------------
# 线格式常量（必须与 slcan_bin.h 保持一致）
# ---------------------------------------------------------------------------

MAGIC = 0x55
TYPE_ENTER = 0x00
TYPE_TX_BATCH = 0x01
TYPE_RX_REPORT = 0x02
TYPE_STATS_QUERY = 0x03
TYPE_EXIT = 0x7F
TYPE_TX_DONE = 0x82
TYPE_STATS_RESPONSE = 0x83
TYPE_ERROR = 0x84

FLAG_EXT = 0x01
FLAG_FD = 0x02
FLAG_BRS = 0x04
FLAG_RTR = 0x08
FLAG_ESI = 0x10
FLAG_TS = 0x20
FLAG_RESERVED = 0xC0

MAX_BATCH = 4
MAX_DATA = 64
DLC_BYTES = (0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64)
DLC_BY_LEN = {n: i for i, n in enumerate(DLC_BYTES)}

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
    12: "bus_on",
}

ENTER_RECORD = bytes((MAGIC, TYPE_ENTER))
EXIT_RECORD = bytes((MAGIC, TYPE_EXIT))
STATS_QUERY_RECORD = bytes((MAGIC, TYPE_STATS_QUERY))


class ProtocolError(Exception):
    """线格式/参数错误。"""


# ---------------------------------------------------------------------------
# 帧与编码
# ---------------------------------------------------------------------------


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


def encode_tx_batch(frames: Sequence[Frame]) -> bytes:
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

    return bytes(out)


def encode_rx_record(frame: Frame, timestamp: Optional[int] = None) -> bytes:
    """编码 0x02 单帧上报（主机一般不需要，测试/回放用）。"""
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
    return bytes(out)


def encode_tx_done(completed: int, dropped: int) -> bytes:
    return bytes((MAGIC, TYPE_TX_DONE)) + struct.pack("<II", completed, dropped)


def encode_stats(stats: Dict[str, int]) -> bytes:
    keys = (
        "tx_frames",
        "rx_frames",
        "rx_pool_drop",
        "rx_enqueue_drop",
        "rx_fifo_lost",
        "bus_off_count",
    )
    return bytes((MAGIC, TYPE_STATS_RESPONSE)) + struct.pack(
        "<6I", *(int(stats.get(k, 0)) & 0xFFFFFFFF for k in keys)
    )


def encode_error(code: int) -> bytes:
    return bytes((MAGIC, TYPE_ERROR, code & 0xFF))


# ---------------------------------------------------------------------------
# 流式解码（不假设一次 read 等于一条记录）
# ---------------------------------------------------------------------------


class StreamDecoder:
    """增量解码 device -> host 字节流；遇到畸形数据时自动重新扫描 magic。"""

    def __init__(self) -> None:
        self.buf = bytearray()
        self.resyncs = 0

    def feed(self, data: bytes) -> List[Dict[str, Any]]:
        self.buf += data
        records: List[Dict[str, Any]] = []

        while True:
            rec = self._parse_one()
            if rec is None:
                break
            records.append(rec)

        return records

    def _resync(self) -> None:
        del self.buf[0]
        self.resyncs += 1

    def _parse_one(self) -> Optional[Dict[str, Any]]:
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

            if type_ in (TYPE_ENTER, TYPE_EXIT, TYPE_STATS_QUERY):
                raw = bytes(buf[:2])
                del buf[:2]
                if type_ == TYPE_ENTER:
                    return {"type": "enter", "raw": raw}
                if type_ == TYPE_EXIT:
                    return {"type": "exit", "raw": raw}
                return {"type": "stats_query", "raw": raw}

            if type_ == TYPE_TX_DONE:
                if len(buf) < 10:
                    return None
                completed, dropped = struct.unpack_from("<II", buf, 2)
                raw = bytes(buf[:10])
                del buf[:10]
                return {
                    "type": "tx_done",
                    "completed": completed,
                    "dropped": dropped,
                    "raw": raw,
                }

            if type_ == TYPE_STATS_RESPONSE:
                if len(buf) < 26:
                    return None
                values = struct.unpack_from("<6I", buf, 2)
                raw = bytes(buf[:26])
                del buf[:26]
                return {
                    "type": "stats",
                    "stats": {
                        "tx_frames": values[0],
                        "rx_frames": values[1],
                        "rx_pool_drop": values[2],
                        "rx_enqueue_drop": values[3],
                        "rx_fifo_lost": values[4],
                        "bus_off_count": values[5],
                    },
                    "raw": raw,
                }

            if type_ == TYPE_ERROR:
                if len(buf) < 3:
                    return None
                code = buf[2]
                raw = bytes(buf[:3])
                del buf[:3]
                return {
                    "type": "error",
                    "code": code,
                    "name": ERROR_NAMES.get(code, "unknown"),
                    "raw": raw,
                }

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

        raw = bytes(buf[:offset])
        del buf[:offset]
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

    def __init__(self, ser: Any, timeout: float = 1.0) -> None:
        self.ser = ser
        self.timeout = timeout
        self.decoder = StreamDecoder()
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
        self.ser.write(ENTER_RECORD)
        rec = self.wait_for(lambda r: r["type"] in ("enter", "error"), self.timeout)
        if rec is None:
            raise ProtocolError(
                "进入批量模式超时：确认已发送 H1，且设备固件支持 0x55 0x00"
            )
        if rec["type"] == "error":
            raise ProtocolError(
                f"设备拒绝进入批量模式: {rec['name']} (code {rec['code']})"
            )
        return rec

    def exit(self) -> Dict[str, Any]:
        self.ser.write(EXIT_RECORD)
        rec = self.wait_for(lambda r: r["type"] in ("exit", "error"), self.timeout)
        if rec is None:
            raise ProtocolError("退出批量模式超时（未收到 0x55 0x7F 回显）")
        if rec["type"] == "error":
            raise ProtocolError(f"设备退出时返回错误: {rec['name']}")
        return rec

    # -- 批量操作 -----------------------------------------------------
    def send_tx(self, frames: Sequence[Frame]) -> bytes:
        wire = encode_tx_batch(frames)
        self.ser.write(wire)
        return wire

    def query_stats(self, timeout: Optional[float] = None) -> Dict[str, Any]:
        self.ser.write(STATS_QUERY_RECORD)
        rec = self.wait_for(lambda r: r["type"] == "stats", timeout)
        if rec is None:
            raise ProtocolError("统计查询超时（未收到 0x83 响应）")
        return rec

    def read_records(self, seconds: float) -> List[Dict[str, Any]]:
        self._pump(seconds)
        records = self.pending
        self.pending = []
        return records


def ensure_ascii(ser: Any, timeout: float = 0.25) -> bool:
    """把设备从不明确的模式拉回 ASCII。

    返回 True 表示发送过 0x7F 并看到了回显（原本在批量模式）。
    否则认为本来就是 ASCII，并用一个 '\\r' 冲掉可能残留的 'U' 行。

    若上一次会话在“半帧”中途断开，设备状态机里的半帧会把第一次
    0x7F 当成 payload 吞掉。设备会在 100 ms 无字节后清掉半帧，所以
    这里重发一次退出记录；第二次才能被识别。
    """
    for _ in range(2):
        ser.write(EXIT_RECORD)
        data = bytearray()
        deadline = time.monotonic() + timeout

        while time.monotonic() < deadline:
            chunk = _read_available(ser)
            if chunk:
                data += chunk
                if EXIT_RECORD in data:
                    break
            else:
                time.sleep(0.005)

        if EXIT_RECORD in data:
            # 退出前可能已排队若干二进制 RX 记录，给设备一点时间排空再继续。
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
        return f"MODE enter{suffix}"
    if kind == "exit":
        return f"MODE exit{suffix}"
    if kind == "stats_query":
        return f"STATS-QUERY{suffix}"

    return f"UNKNOWN {record}{suffix}"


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
    """self-test 用的最小设备模型：ASCII 命令、enter/exit、TX 批次、统计。"""

    def __init__(self) -> None:
        self.bulk = False
        self.enhance = False
        self.ascii_line = bytearray()
        self.pending_magic = False
        self.decoder = StreamDecoder()
        self.sent_frames: List[Frame] = []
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
        return encode_rx_record(frame, frame.timestamp)

    def handle(self, data: bytes) -> bytes:
        out = bytearray()
        for byte in data:
            if self.bulk:
                out += self._handle_bulk_byte(byte)
            else:
                out += self._handle_ascii_byte(byte)
        return bytes(out)

    def _handle_bulk_byte(self, byte: int) -> bytes:
        out = bytearray()
        for rec in self.decoder.feed(bytes((byte,))):
            if rec["type"] == "enter":
                out += ENTER_RECORD
            elif rec["type"] == "exit":
                out += EXIT_RECORD
                self.bulk = False
            elif rec["type"] == "tx_batch":
                self.sent_frames.extend(rec["frames"])
                self.stats["tx_frames"] += len(rec["frames"])
                out += encode_tx_done(len(rec["frames"]), 0)
            elif rec["type"] == "stats_query":
                out += encode_stats(self.stats)
            elif rec["type"] == "error":
                out += encode_error(rec["code"])
        return bytes(out)

    def _handle_ascii_byte(self, byte: int) -> bytes:
        if self.pending_magic:
            self.pending_magic = False
            if byte == TYPE_ENTER:
                self.bulk = True
                self.decoder = StreamDecoder()
                return ENTER_RECORD
            self.ascii_line.append(MAGIC)

        if self.enhance and byte == MAGIC:
            self.pending_magic = True
            return b""

        if byte == ord("\r"):
            command = bytes(self.ascii_line)
            self.ascii_line.clear()
            return self._ascii_response(command)

        self.ascii_line.append(byte)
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


def self_test() -> int:
    failures = 0

    def check(condition: bool, what: str) -> None:
        nonlocal failures
        if not condition:
            failures += 1
            print(f"FAIL: {what}")

    print("juxi_canfd self-test")

    frames = [
        Frame(0x123, bytes(range(8))),
        Frame(0x1ABCDE, bytes([0x22]) * 12, ext=True, fd=True, brs=True),
        Frame(0x055, b"", rtr=True, dlc=8),
        Frame(0x001, b"\xAA\xBB", has_timestamp=True, timestamp=0xDEADBEEF),
    ]

    # 1. 编码 + 解码往返
    wire = encode_tx_batch(frames)
    decoded = StreamDecoder().feed(wire)
    check(len(decoded) == 1, "TX batch yields one record")
    if decoded:
        rec = decoded[0]
        check(rec["type"] == "tx_batch", "record type tx_batch")
        check(len(rec["frames"]) == len(frames), "frame count round-trip")
        for expected, actual in zip(frames, rec["frames"]):
            check(
                _frames_equal(expected, actual, expected.has_timestamp),
                f"frame round-trip id=0x{expected.id:X}",
            )

    # 2. 逐字节分片
    decoder = StreamDecoder()
    records: List[Dict[str, Any]] = []
    for byte in wire:
        records.extend(decoder.feed(bytes((byte,))))
    check(len(records) == 1, "byte-by-byte feed yields one record")

    # 3. 垃圾前缀 + 失步恢复
    decoder = StreamDecoder()
    records = decoder.feed(b"\x00\x01GARBAGE" + wire)
    check(len(records) == 1 and records[0]["type"] == "tx_batch",
          "resync after garbage prefix")
    check(decoder.resyncs > 0, "resync counter incremented")

    # 4. 固定记录解码
    decoder = StreamDecoder()
    records = decoder.feed(
        ENTER_RECORD
        + EXIT_RECORD
        + STATS_QUERY_RECORD
        + encode_tx_done(3, 1)
        + encode_error(6)
        + encode_stats(
            {
                "tx_frames": 1,
                "rx_frames": 2,
                "rx_pool_drop": 3,
                "rx_enqueue_drop": 4,
                "rx_fifo_lost": 5,
                "bus_off_count": 6,
            }
        )
    )
    kinds = [r["type"] for r in records]
    check(
        kinds == ["enter", "exit", "stats_query", "tx_done", "error", "stats"],
        f"fixed record sequence, got {kinds}",
    )
    if len(records) == 6:
        check(records[3]["completed"] == 3 and records[3]["dropped"] == 1,
              "tx_done values")
        check(records[4]["name"] == "flags", "error code mapping")
        check(records[5]["stats"]["bus_off_count"] == 6, "stats values")

    # 5. RX 记录
    rx_frame = Frame(
        id=0x1ABCDE,
        data=bytes([0x77]) * 12,
        ext=True,
        fd=True,
        brs=True,
        timestamp=0x12345678,
        has_timestamp=True,
    )
    decoder = StreamDecoder()
    records = decoder.feed(encode_rx_record(rx_frame))
    check(len(records) == 1 and records[0]["type"] == "rx", "RX record decoded")
    if records:
        check(
            _frames_equal(rx_frame, records[0]["frames"][0], True),
            "RX frame round-trip",
        )

    # 6. 畸形 count / 未知 type 不崩溃且能恢复
    decoder = StreamDecoder()
    bad = bytes((MAGIC, TYPE_TX_BATCH, 0xFF)) + wire
    records = decoder.feed(bad)
    check(any(r["type"] == "tx_batch" for r in records),
          "recover from invalid count")

    # 7. FakeSerial + LoopbackDevice 端到端
    device = LoopbackDevice()
    fake = FakeSerial(device)
    fake.write(b"H1\r")          # 进入增强模式
    link = JuxiCanfd(fake, timeout=0.2)
    link.enter()
    link.send_tx(frames)
    records = link.read_records(0.05)
    check(any(r["type"] == "tx_done" for r in records),
          "loopback returns tx_done")
    check(len(device.sent_frames) == len(frames), "loopback received frames")
    stats = link.query_stats()
    check(stats["stats"]["tx_frames"] == len(frames), "loopback stats")
    link.exit()
    check(device.bulk is False, "loopback exited bulk mode")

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


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="WeAct USB2CANFD 二进制批量模式主机工具",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__,
    )
    parser.add_argument("--port", "-p", help="串口设备，例如 /dev/ttyACM0 或 COM7")
    parser.add_argument("--baud", type=int, default=115200,
                        help="CDC 波特率（固件忽略，仅 pyserial 需要）")
    parser.add_argument("--self-test", action="store_true",
                        help="不接硬件，运行编解码/分片/失步/回路测试")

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
                        help="操作结束后保持批量模式（默认发送 0x7F 退出）")

    parser.add_argument("--tx", action="append", default=[], metavar="ID#DATA",
                        help="发送经典 CAN 帧，可重复；ID 为十六进制")
    parser.add_argument("--json", metavar="JSON|@FILE",
                        help="发送 JSON 描述的帧（支持 FD/BRS/RTR/ESI/时间戳）")
    parser.add_argument("--stats", action="store_true", help="查询并打印统计")
    parser.add_argument("--listen", type=float, default=0.0, metavar="SECONDS",
                        help="接收并打印 SECONDS 秒")
    parser.add_argument("--wait", type=float, default=0.5, metavar="SECONDS",
                        help="发送 TX 后等待完成/RX 记录的秒数（默认 0.5）")

    parser.add_argument("--hex", action="store_true", help="额外打印原始字节")
    parser.add_argument("--nominal-bitrate", type=int, default=0, metavar="BPS",
                        help="把硬件 tick 时间戳换算为 us（例如 500000）")
    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)

    if args.self_test:
        return self_test()

    if not args.port:
        parser.error("需要 --port（或使用 --self-test）")

    frames: List[Frame] = [parse_frame_spec(spec) for spec in args.tx]
    if args.json:
        frames.extend(load_json_frames(args.json))
    if len(frames) > MAX_BATCH:
        parser.error(f"单批最多 {MAX_BATCH} 帧，实际 {len(frames)}")

    if frames and args.close_bus and not args.open_bus:
        print(
            "WARN: --close-bus 未配合 --open，通道处于关闭状态，"
            "TX 帧会被设备计入 dropped",
            file=sys.stderr,
        )

    ser = open_serial(args.port, args.baud)
    try:
        if args.exit:
            was_bulk = ensure_ascii(ser, timeout=0.25)
            ascii_command(ser, "H0")
            print("MODE ascii" + (" (was bulk)" if was_bulk else ""))
            return 0

        # 1) 把设备拉回 ASCII，2) 配置总线，3) 开通道，4) H1，5) 进入批量
        ensure_ascii(ser, timeout=0.25)
        if args.close_bus:
            print(f"C -> {ascii_command(ser, 'C')!r}")
        if args.bitrate is not None:
            print(f"S{args.bitrate} -> {ascii_command(ser, f'S{args.bitrate}')!r}")
        if args.data_bitrate is not None:
            print(
                f"Y{args.data_bitrate} -> "
                f"{ascii_command(ser, f'Y{args.data_bitrate}')!r}"
            )
        if args.open_bus:
            print(f"O -> {ascii_command(ser, 'O')!r}")

        # 把 H1 与进入记录合并成一次写入，尽量缩短“已开启增强模式但尚未
        # 进入批量”的窗口；否则设备可能在这段时间用增强格式发出含 0x55
        # 的 RX 帧，干扰二进制流解码。
        ser.write(b"H1\r" + ENTER_RECORD)
        link = JuxiCanfd(ser)
        rec = link.wait_for(
            lambda r: r["type"] in ("enter", "error"), link.timeout
        )
        if rec is None:
            raise ProtocolError(
                "进入批量模式超时：确认设备固件支持 H1 + 0x55 0x00"
            )
        if rec["type"] == "error":
            raise ProtocolError(
                f"设备拒绝进入批量模式: {rec['name']} (code {rec['code']})"
            )
        print("MODE enhance")
        print("MODE bulk")

        if frames:
            wire = link.send_tx(frames)
            if args.hex:
                print(f"TX-RAW {wire.hex(' ')}")

        if args.stats:
            _print_records([link.query_stats()], args.hex, args.nominal_bitrate)

        listen = args.listen
        if listen <= 0 and frames and not args.stats:
            listen = args.wait
        if listen > 0:
            _print_records(
                link.read_records(listen), args.hex, args.nominal_bitrate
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
        ser.close()


if __name__ == "__main__":
    raise SystemExit(main())
