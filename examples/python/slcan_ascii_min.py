#!/usr/bin/env python3
"""最小 ASCII SLCAN 主机例程（只依赖 Python 标准库）。

用途
----
1. 演示如何通过 USB CDC 串口发送 SLCAN 配置命令与经典/FD 帧；
2. 逐字节解析设备返回的 ASCII 行（t/T/r/R/d/D/b/B），包括 DLC 码到字节数的映射；
3. 用内存 FakeTransport 跑通发送/接收，不需要硬件，也不需要 pyserial。

真实串口模式只在 --port 给出时导入 pyserial（可选依赖）。固件忽略波特率，
但 pyserial 仍要求一个值，默认 115200。

例子
----
    python3 -I examples/python/slcan_ascii_min.py --self-test
    python3 examples/python/slcan_ascii_min.py --port /dev/ttyACM0 \
        --open --bitrate 6 --data-bitrate 2 \
        --send-classic 123#1122334455667788 --listen 1 --hex

协议依据：firmware/Source/App/slcan.c、slcan.h；
USB 行处理：firmware/Source/USB_Device/App/usbd_cdc_if.c。
"""

from __future__ import annotations

import argparse
import sys
import time
from dataclasses import dataclass
from typing import List, Optional, Protocol, Sequence

# FDCAN DLC 码 -> 数据字节数；索引就是 SLCAN 的 DLC 字符（0..F）。
DLC_BYTES = (0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64)
DLC_BY_LEN = {n: i for i, n in enumerate(DLC_BYTES)}
FRAME_HEADERS = b"tTrRdDbB"
HEX_DIGITS = b"0123456789abcdefABCDEF"


class SlcanError(ValueError):
    """ASCII 行或帧参数不合法。"""


@dataclass
class Frame:
    """一帧 CAN/CAN FD。dlc 为 None 时由 data 长度推导。"""

    id: int
    data: bytes = b""
    ext: bool = False
    fd: bool = False
    brs: bool = False
    rtr: bool = False
    dlc: Optional[int] = None

    def dlc_code(self) -> int:
        if self.dlc is not None:
            return self.dlc
        if self.rtr:
            # 远程帧没有数据；未显式给 DLC 时按请求 8 字节处理。
            return 8
        try:
            return DLC_BY_LEN[len(self.data)]
        except KeyError:
            raise SlcanError(
                f"数据长度 {len(self.data)} 不是合法的 DLC 字节数 {DLC_BYTES}"
            ) from None


def validate_frame(frame: Frame) -> None:
    if frame.id < 0:
        raise SlcanError("ID 不能为负数")
    if frame.ext:
        if frame.id > 0x1FFFFFFF:
            raise SlcanError("扩展 ID 超过 0x1FFFFFFF")
    elif frame.id > 0x7FF:
        raise SlcanError("标准 ID 超过 0x7FF（扩展帧请加 --ext）")
    if frame.brs and not frame.fd:
        raise SlcanError("BRS 必须同时是 FD 帧")
    if frame.rtr and frame.fd:
        raise SlcanError("FD 帧不支持远程帧")
    if frame.rtr and frame.data:
        raise SlcanError("远程帧不携带数据字节")
    dlc = frame.dlc_code()
    if not 0 <= dlc <= 0xF:
        raise SlcanError("DLC 码必须在 0..F")
    if not frame.fd and dlc > 8:
        raise SlcanError("经典 CAN 的 DLC 必须 <= 8")
    if not frame.rtr:
        expected = DLC_BYTES[dlc]
        if len(frame.data) != expected:
            raise SlcanError(
                f"DLC {dlc:X} 对应 {expected} 字节，实际 {len(frame.data)} 字节"
            )


def encode_frame(frame: Frame) -> bytes:
    """把 Frame 编码成 SLCAN ASCII 行（含结尾 CR）。"""
    validate_frame(frame)
    if frame.rtr:
        header = "R" if frame.ext else "r"
    elif frame.fd:
        if frame.ext:
            header = "B" if frame.brs else "D"
        else:
            header = "b" if frame.brs else "d"
    else:
        header = "T" if frame.ext else "t"

    id_text = f"{frame.id:08X}" if frame.ext else f"{frame.id:03X}"
    text = header + id_text + f"{frame.dlc_code():X}"
    if not frame.rtr:
        text += frame.data.hex().upper()
    return (text + "\r").encode("ascii")


def parse_frame_line(line: bytes) -> Frame:
    """解析一行设备->主机 ASCII 帧（line 不含 CR）。"""
    if len(line) < 2 or line[0] not in FRAME_HEADERS:
        raise SlcanError("不是 SLCAN 帧行")
    header = chr(line[0])
    ext = header in "TRDB"
    fd = header in "dDbB"
    brs = header in "bB"
    rtr = header in "rR"
    id_digits = 8 if ext else 3

    pos = 1
    if len(line) < pos + id_digits + 1:
        raise SlcanError("帧行太短")
    id_text = line[pos : pos + id_digits]
    if any(c not in HEX_DIGITS for c in id_text):
        raise SlcanError("ID 含非十六进制字符")
    frame_id = int(id_text, 16)
    pos += id_digits

    dlc_char = line[pos]
    if dlc_char not in HEX_DIGITS:
        raise SlcanError("DLC 不是十六进制字符")
    dlc = int(bytes((dlc_char,)), 16)
    pos += 1

    if not fd and dlc > 8:
        raise SlcanError("经典 CAN 的 DLC 必须 <= 8")

    if rtr:
        if len(line) != pos:
            raise SlcanError("远程帧不应带数据字节")
        data = b""
    else:
        nbytes = DLC_BYTES[dlc]
        if len(line) != pos + 2 * nbytes:
            raise SlcanError("数据长度与 DLC 不匹配")
        data_text = line[pos:]
        if any(c not in HEX_DIGITS for c in data_text):
            raise SlcanError("数据含非十六进制字符")
        data = bytes.fromhex(data_text.decode("ascii"))

    if not ext and frame_id > 0x7FF:
        raise SlcanError("标准帧 ID 超过 0x7FF")
    if ext and frame_id > 0x1FFFFFFF:
        raise SlcanError("扩展帧 ID 超过 0x1FFFFFFF")

    return Frame(
        id=frame_id,
        data=data,
        ext=ext,
        fd=fd,
        brs=brs,
        rtr=rtr,
        dlc=dlc,
    )


@dataclass
class Event:
    """解析器输出：frame / ack / error / text。"""

    kind: str
    frame: Optional[Frame] = None
    text: str = ""
    raw: bytes = b""


class SlcanAsciiParser:
    """增量 ASCII SLCAN 行解析器。

    设备返回：
      - 帧行以 CR 结尾；
      - TX 完成是一个单独的 CR（本解析器记为 ack）；
      - 失败是一个 BEL（0x07，记为 error）；
      - V 响应是不以帧头开头的文本行（CR 结尾）。
    """

    def __init__(self) -> None:
        self.buf = bytearray()
        self.frames = 0
        self.acks = 0
        self.errors = 0
        self.texts = 0

    def feed(self, data: bytes) -> List[Event]:
        events: List[Event] = []
        for byte in data:
            if byte == 0x0A:  # 忽略 LF；协议只要求 CR
                continue
            if byte == 0x0D:
                line = bytes(self.buf)
                self.buf.clear()
                if not line:
                    self.acks += 1
                    events.append(Event("ack", raw=b"\r"))
                else:
                    events.append(self._parse_line(line))
                continue
            if byte == 0x07:  # BEL
                self.buf.clear()
                self.errors += 1
                events.append(Event("error", text="device returned BEL", raw=b"\a"))
                continue
            self.buf.append(byte)
            # ASCII 最大行 138 B（扩展 FD 64B）+ CR；防御性上限。
            if len(self.buf) > 256:
                self.buf.clear()
                self.errors += 1
                events.append(Event("error", text="line too long"))
        return events

    def _parse_line(self, line: bytes) -> Event:
        if line[0] in FRAME_HEADERS:
            try:
                frame = parse_frame_line(line)
            except SlcanError as exc:
                self.errors += 1
                return Event("error", text=str(exc), raw=line + b"\r")
            self.frames += 1
            return Event("frame", frame=frame, raw=line + b"\r")

        # 非帧行按文本处理：典型是 "Juxi USB2CANFD V1.0.0\r"
        # （compat 构建返回 "WeAct Studio V1.0.0.0\r"）。
        self.texts += 1
        return Event(
            "text",
            text=line.decode("ascii", errors="replace"),
            raw=line + b"\r",
        )


def hexdump(data: bytes, prefix: str = "") -> str:
    """经典 16 字节一行 hexdump。"""
    if not data:
        return prefix + "(empty)"
    rows: List[str] = []
    for offset in range(0, len(data), 16):
        chunk = data[offset : offset + 16]
        hex_part = " ".join(f"{byte:02X}" for byte in chunk)
        text_part = "".join(
            chr(byte) if 32 <= byte < 127 else "." for byte in chunk
        )
        rows.append(f"{prefix}{offset:04X}  {hex_part:<47}  |{text_part}|")
    return "\n".join(rows)


class Transport(Protocol):
    def write(self, data: bytes) -> None:
        ...

    def read(self, timeout: float = 0.1) -> bytes:
        ...


class FakeSlcanTransport:
    """内存假设备：收到 ASCII 行后按固件行为回 CR / BEL / 版本 / 回显帧。"""

    def __init__(self, echo_tx: bool = True) -> None:
        self.rx = bytearray()
        self.writes: List[bytes] = []
        self.echo_tx = echo_tx

    def queue_rx(self, data: bytes) -> None:
        self.rx += data

    def write(self, data: bytes) -> None:
        self.writes.append(bytes(data))
        pending = bytearray()
        for byte in data:
            if byte == 0x0D:
                line = bytes(pending)
                pending.clear()
                if line:
                    self._handle_line(line)
            else:
                pending.append(byte)

    def _handle_line(self, line: bytes) -> None:
        command = chr(line[0])
        if command == "V":
            self.queue_rx(b"Juxi USB2CANFD V1.0.0\r")
            return
        if command in "OCSYMAH":
            self.queue_rx(b"\r")
            return
        if line[0] in FRAME_HEADERS:
            self.queue_rx(b"\r")  # TX 完成
            if self.echo_tx:
                self.queue_rx(line + b"\r")  # 模拟总线上另一节点/回显
            return
        self.queue_rx(b"\a")

    def read(self, timeout: float = 0.1) -> bytes:
        del timeout  # 内存设备永远“立即可读”
        if not self.rx:
            return b""
        data = bytes(self.rx)
        self.rx.clear()
        return data


class SerialTransport:
    """pyserial 适配器；只在真实串口模式使用。"""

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


def send_and_collect(
    transport: Transport,
    parser: SlcanAsciiParser,
    command: bytes,
    timeout: float,
) -> List[Event]:
    """写入一条命令，读到 ack/error/text（或超时）。"""
    transport.write(command)
    deadline = time.monotonic() + timeout
    events: List[Event] = []
    while time.monotonic() < deadline:
        chunk = transport.read(min(0.05, max(0.0, deadline - time.monotonic())))
        if chunk:
            events.extend(parser.feed(chunk))
            if any(event.kind in ("ack", "error", "text") for event in events):
                break
    return events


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
    flag_text = "+".join(flags) if flags else "CLASSIC"
    data_text = frame.data.hex().upper() if frame.data else "-"
    return (
        f"{flag_text:>7}  ID=0x{frame.id:0{8 if frame.ext else 3}X}  "
        f"DLC={frame.dlc_code():X} ({len(frame.data)}B)  {data_text}"
    )


def print_events(events: Sequence[Event], show_hex: bool) -> None:
    for event in events:
        if event.kind == "frame" and event.frame is not None:
            print(f"RX  {format_frame(event.frame)}")
        elif event.kind == "ack":
            print("ACK TX complete (0x0D)")
        elif event.kind == "error":
            print(f"ERR {event.text}")
        elif event.kind == "text":
            print(f"TEXT {event.text!r}")
        if show_hex and event.raw:
            print(hexdump(event.raw, "     "))


def parse_spec(
    spec: str,
    *,
    ext: bool,
    fd: bool,
    brs: bool,
    rtr: bool = False,
) -> Frame:
    if "#" in spec:
        id_text, data_text = spec.split("#", 1)
    else:
        id_text, data_text = spec, ""

    try:
        frame_id = int(id_text, 16)
    except ValueError:
        raise SlcanError(f"非法 ID: {id_text!r}") from None

    if rtr:
        dlc = int(data_text, 16) if data_text else 8
        return Frame(frame_id, b"", ext=ext, rtr=True, dlc=dlc)

    if not data_text:
        data = b""
    else:
        if len(data_text) % 2:
            raise SlcanError("数据必须是偶数个十六进制字符")
        try:
            data = bytes.fromhex(data_text)
        except ValueError:
            raise SlcanError(f"非法数据: {data_text!r}") from None
    return Frame(frame_id, data, ext=ext, fd=fd, brs=brs)


def self_test() -> int:
    def check(condition: bool, message: str) -> None:
        if not condition:
            raise AssertionError(message)

    # 1) 固定编码向量（与 slcan.c 的输出格式一致）。
    check(encode_frame(Frame(0x123, b"\xAA")) == b"t1231AA\r", "classic encode")
    check(
        encode_frame(
            Frame(0x123, bytes.fromhex("1122334455667788"), fd=True, brs=True)
        )
        == b"b12381122334455667788\r",
        "fd+brs encode",
    )
    check(
        encode_frame(Frame(0x1ABCDE, bytes(range(8)), ext=True, fd=True))
        == b"D001ABCDE80001020304050607\r",
        "ext fd encode",
    )
    check(encode_frame(Frame(0x123, rtr=True, dlc=4)) == b"r1234\r", "rtr encode")

    # 2) 固定解码向量，覆盖标准/扩展、经典/FD、RTR 与 DLC 9=12B。
    parsed = parse_frame_line(b"t1238AABBCCDDEEFF0011")
    check(parsed.id == 0x123 and parsed.dlc == 8 and len(parsed.data) == 8, "classic parse")
    parsed = parse_frame_line(b"T001ABCDE81122334455667788")
    check(parsed.ext and parsed.id == 0x1ABCDE and len(parsed.data) == 8, "ext parse")
    parsed = parse_frame_line(b"d1239AABBCCDDEEFF001122334455")
    check(parsed.fd and parsed.dlc == 9 and len(parsed.data) == 12, "fd dlc9 parse")
    parsed = parse_frame_line(b"b12381122334455667788")
    check(parsed.fd and parsed.brs and len(parsed.data) == 8, "fd brs parse")
    parsed = parse_frame_line(b"r1234")
    check(parsed.rtr and parsed.dlc == 4 and parsed.data == b"", "rtr parse")
    parsed = parse_frame_line(b"R001ABCDE8")
    check(parsed.ext and parsed.rtr and parsed.dlc == 8, "ext rtr parse")

    # 3) 内存假设备：发送命令与帧，解析响应。
    transport = FakeSlcanTransport()
    parser = SlcanAsciiParser()

    events = send_and_collect(transport, parser, b"V\r", 0.5)
    check(any(event.kind == "text" and "Juxi" in event.text for event in events), "V response")

    for command in (b"S6\r", b"Y2\r", b"M0\r", b"H0\r", b"O\r"):
        events = send_and_collect(transport, parser, command, 0.5)
        check(any(event.kind == "ack" for event in events), f"{command!r} ack")

    events = send_and_collect(transport, parser, b"t1231AA\r", 0.5)
    check(any(event.kind == "ack" for event in events), "classic TX ack")
    check(
        any(event.kind == "frame" and event.frame is not None and event.frame.id == 0x123 for event in events),
        "classic RX echoed",
    )

    events = send_and_collect(transport, parser, b"b12381122334455667788\r", 0.5)
    check(
        any(
            event.kind == "frame"
            and event.frame is not None
            and event.frame.fd
            and event.frame.brs
            for event in events
        ),
        "fd+brs RX echoed",
    )

    # 4) 注入设备主动上报的扩展帧与 BEL。
    transport.queue_rx(b"T001ABCDE81122334455667788\r")
    events = parser.feed(transport.read(0.1))
    check(
        any(event.kind == "frame" and event.frame is not None and event.frame.ext for event in events),
        "injected ext RX",
    )
    transport.queue_rx(b"\a")
    events = parser.feed(transport.read(0.1))
    check(any(event.kind == "error" for event in events), "BEL event")

    # 5) 展示 hexdump，方便和串口工具对照。
    print("ASCII SLCAN self-test")
    print("TX V\\r:")
    print(hexdump(transport.writes[0], "  "))
    print("TX classic t1231AA\\r:")
    print(hexdump(b"t1231AA\r", "  "))
    print("RX example t1238AABBCCDDEEFF0011\\r:")
    print(hexdump(b"t1238AABBCCDDEEFF0011\r", "  "))
    print("PASS")
    return 0


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="最小 ASCII SLCAN 收发例程（标准库；真实串口可选 pyserial）",
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("--self-test", action="store_true", help="内存假设备自测")
    parser.add_argument("--port", "-p", help="串口，例如 /dev/ttyACM0、COM7")
    parser.add_argument("--baud", type=int, default=115200, help="pyserial 波特率（固件忽略）")
    parser.add_argument("--version", action="store_true", help="发送 V 并打印版本")
    parser.add_argument("--close", action="store_true", help="发送 C 关闭通道")
    parser.add_argument("--open", action="store_true", help="发送 O 打开通道")
    parser.add_argument("--bitrate", type=int, metavar="N", help="发送 S<N> 标称波特率索引")
    parser.add_argument("--data-bitrate", type=int, metavar="N", help="发送 Y<N> 数据波特率索引")
    parser.add_argument(
        "--send-classic",
        action="append",
        default=[],
        metavar="ID#HEX",
        help="发送经典帧，例如 123#1122334455667788",
    )
    parser.add_argument(
        "--send-fd",
        action="append",
        default=[],
        metavar="ID#HEX",
        help="发送 FD 帧；配合 --brs 表示 BRS",
    )
    parser.add_argument(
        "--send-rtr",
        action="append",
        default=[],
        metavar="ID[#DLC]",
        help="发送远程帧，例如 123#4",
    )
    parser.add_argument("--ext", action="store_true", help="发送扩展 ID 帧")
    parser.add_argument("--brs", action="store_true", help="FD 帧启用 BRS")
    parser.add_argument("--listen", type=float, default=0.5, metavar="SECONDS", help="接收时长")
    parser.add_argument("--hex", action="store_true", help="打印原始字节 hexdump")
    return parser


def run(args: argparse.Namespace) -> int:
    transport = open_serial(args.port, args.baud)
    parser = SlcanAsciiParser()

    def command(text: str, timeout: float = 0.5) -> None:
        wire = (text + "\r").encode("ascii")
        if args.hex:
            print("TX:")
            print(hexdump(wire, "  "))
        events = send_and_collect(transport, parser, wire, timeout)
        print_events(events, args.hex)

    try:
        if args.version:
            command("V", 0.5)
        if args.close:
            command("C")
        if args.bitrate is not None:
            command(f"S{args.bitrate:X}")
        if args.data_bitrate is not None:
            command(f"Y{args.data_bitrate:X}")
        if args.open:
            command("O")

        frames: List[Frame] = []
        for spec in args.send_classic:
            frames.append(parse_spec(spec, ext=args.ext, fd=False, brs=False))
        for spec in args.send_fd:
            frames.append(parse_spec(spec, ext=args.ext, fd=True, brs=args.brs))
        for spec in args.send_rtr:
            frames.append(parse_spec(spec, ext=args.ext, fd=False, brs=False, rtr=True))

        for frame in frames:
            wire = encode_frame(frame)
            if args.hex:
                print("TX:")
                print(hexdump(wire, "  "))
            events = send_and_collect(transport, parser, wire, 1.0)
            print_events(events, args.hex)

        if args.listen > 0:
            print(f"LISTEN {args.listen:g}s")
            deadline = time.monotonic() + args.listen
            while time.monotonic() < deadline:
                chunk = transport.read(min(0.05, max(0.0, deadline - time.monotonic())))
                if chunk:
                    if args.hex:
                        print("RX:")
                        print(hexdump(chunk, "  "))
                    print_events(parser.feed(chunk), False)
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
    if args.brs:
        if not args.send_fd:
            parser.error("--brs 需要至少一个 --send-fd")
        if args.send_classic or args.send_rtr:
            parser.error("--brs 只用于 --send-fd")
    try:
        return run(args)
    except (SlcanError, OSError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
