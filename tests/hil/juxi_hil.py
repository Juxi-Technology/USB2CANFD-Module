#!/usr/bin/env python3
"""Hardware-in-the-loop checks for Juxi USB2CANFD boards.

Requires two boards with CN1 UART cross-wired and CN2 CAN wired, unless a
subcommand says it only needs one board.
"""

import argparse
import os
import re
import sys
import threading
import time
from dataclasses import dataclass
from typing import List, Optional

import serial
import serial.tools.list_ports as list_ports

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import juxi_canfd as jc  # noqa: E402

FAILURES: List[str] = []
KINDS = {
    "product": (0x1209, 0x0001),
    "compat": (0x0483, 0x5740),
}
V_STRINGS = {
    "product": b"Juxi USB2CANFD V1.0.0\r",
    "compat": b"WeAct Studio V1.0.0.0\r",
}
XON = 0x11
XOFF = 0x13


@dataclass
class Board:
    serial: str
    vid: int
    pid: int
    slcan: str
    uart: str


def check(cond: bool, message: str) -> None:
    print(("PASS " if cond else "FAIL ") + message, flush=True)
    if not cond:
        FAILURES.append(message)


def _win_port_mi(vid: int, pid: int) -> dict:
    if os.name != "nt":
        return {}
    import winreg

    result = {}
    for mi in (0, 2):
        path = (
            rf"SYSTEM\CurrentControlSet\Enum\USB\\"
            rf"VID_{vid:04X}&PID_{pid:04X}&MI_{mi:02X}"
        )
        try:
            root = winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, path)
        except OSError:
            continue
        index = 0
        while True:
            try:
                instance = winreg.EnumKey(root, index)
            except OSError:
                break
            index += 1
            try:
                with winreg.OpenKey(
                    root, instance + r"\Device Parameters"
                ) as params:
                    name, _ = winreg.QueryValueEx(params, "PortName")
                result[str(name).upper()] = mi
            except OSError:
                continue
    return result


def discover_boards(kind: str) -> List[Board]:
    vid, pid = KINDS[kind]
    port_mi = _win_port_mi(vid, pid)
    groups = {}
    for port in list_ports.comports():
        if port.vid != vid or port.pid != pid:
            continue
        key = (port.vid, port.pid, port.serial_number or "")
        groups.setdefault(key, []).append(port)

    boards = []
    for (v, p, serial_number), ports in groups.items():
        slcan = None
        uart = None
        for port in ports:
            mi = port_mi.get(port.device.upper())
            if mi is None:
                match = re.search(r"MI_([0-9A-Fa-f]{2})", port.hwid or "")
                if match:
                    mi = int(match.group(1), 16)
            if mi is None and port.location:
                match = re.search(r"\.(\d+)$", port.location)
                if match:
                    mi = int(match.group(1))
            if mi == 0:
                slcan = port.device
            elif mi == 2:
                uart = port.device
        if slcan and uart:
            boards.append(Board(serial_number, v, p, slcan, uart))
        else:
            print(
                f"WARN incomplete {kind} board serial={serial_number} "
                f"ports={[port.device for port in ports]}",
                flush=True,
            )
    return sorted(boards, key=lambda board: board.serial)


def select_boards(kind: str, count: int, serials: Optional[List[str]] = None):
    boards = discover_boards(kind)
    if serials:
        chosen = []
        for suffix in serials:
            matches = [b for b in boards if suffix.lower() in b.serial.lower()]
            if len(matches) != 1:
                raise RuntimeError(
                    f"serial suffix {suffix!r} matched {len(matches)} boards"
                )
            chosen.append(matches[0])
        boards = chosen
    if len(boards) < count:
        details = [(b.serial, b.slcan, b.uart) for b in boards]
        raise RuntimeError(
            f"需要 {count} 块 {kind} 板（VID:PID "
            f"{KINDS[kind][0]:04X}:{KINDS[kind][1]:04X}），当前找到 "
            f"{len(boards)} 块: {details}"
        )
    return boards[:count]


def close_quiet(obj) -> None:
    if obj is None:
        return
    try:
        obj.close()
    except Exception:
        pass


def open_ascii(port: str):
    ser = serial.Serial(port, 115200, timeout=0.05, write_timeout=2)
    jc.ensure_ascii(ser, 0.25)
    jc.ascii_command(ser, "H0", 0.5)
    return ser


def enter_bulk(port_or_ser, proto: int = 2):
    if isinstance(port_or_ser, str):
        ser = serial.Serial(port_or_ser, 115200, timeout=0.05, write_timeout=2)
        jc.ensure_ascii(ser, 0.25)
        jc.ascii_command(ser, "H0", 0.5)
    else:
        ser = port_or_ser
    ser.write(b"H1\r" + jc.encode_enter_request(proto))
    link = jc.JuxiCanfd(ser, timeout=2.0, proto=proto)
    rec = link.wait_for(lambda r: r["type"] in ("enter", "error"), 2.0)
    if rec is None:
        raise RuntimeError("enter bulk timeout")
    if rec["type"] == "error":
        raise RuntimeError(f"enter bulk rejected: {rec}")
    return link


def leave_bulk(link, send_h0: bool = True, close: bool = False) -> None:
    if link is None:
        return
    try:
        link.exit()
    except Exception as exc:
        print(f"WARN exit bulk: {exc}", flush=True)
    if send_h0:
        try:
            jc.ascii_command(link.ser, "H0", 0.5)
        except Exception:
            pass
    if close:
        close_quiet(link.ser)


def open_uart(board: Board, baud: int):
    ser = serial.Serial(board.uart, baud, timeout=0.02, write_timeout=15)
    time.sleep(0.15)
    ser.reset_input_buffer()
    return ser


def read_exact(ser, count: int, timeout: float = 5.0) -> bytes:
    data = bytearray()
    deadline = time.monotonic() + timeout
    while len(data) < count and time.monotonic() < deadline:
        waiting = ser.in_waiting
        if waiting:
            data += ser.read(min(waiting, 4096, count - len(data)))
        else:
            time.sleep(0.0005)
    return bytes(data)


def flow_safe_payload(size: int, seed: int = 1) -> bytes:
    out = bytearray()
    value = seed & 0xFF
    while len(out) < size:
        value = (value * 37 + 11) & 0xFF
        if value not in (XON, XOFF):
            out.append(value)
    return bytes(out)


def ascii_ok(ser, command: str) -> bool:
    response = jc.ascii_command(ser, command, 0.5)
    ok = (b"\r" in response) and (b"\a" not in response)
    if not ok:
        print(f"WARN command {command!r} -> {response!r}", flush=True)
    return ok


def configure_can(ser, bitrate: str = "S6", data: str = "Y2",
                  mode: str = "M0") -> bool:
    ok = ascii_ok(ser, "C")
    for command in (bitrate, data, mode, "O"):
        ok = ascii_ok(ser, command) and ok
    return ok


def set_flow(board: Board, mode: int) -> dict:
    link = enter_bulk(board.slcan)
    try:
        return link.set_uart_flow(mode)
    finally:
        leave_bulk(link, close=True)


def test_uart_stats(board: Board) -> None:
    with serial.Serial(board.uart, 115200, timeout=0.05):
        pass
    time.sleep(0.05)
    link = enter_bulk(board.slcan)
    try:
        st = link.query_uart_stats()
        print(f"STATS default {st}", flush=True)
        check(st["baud"] == 115200, "uart stats baud 115200")
        check(st["rx_ring_size"] == 256 and st["tx_ring_size"] == 256,
              "uart stats ring sizes 256/256")
        check(st["rx_drop"] == 0 and st["tx_drop"] == 0,
              "uart stats drops zero")
        check(st["flow_flags"] == 0, "uart stats default flow none")

        with serial.Serial(board.uart, 921600, timeout=0.05):
            time.sleep(0.05)
        st = link.query_uart_stats()
        print(f"STATS baud921600 {st}", flush=True)
        check(st["baud"] == 921600, "uart stats reflects SET_LINE_CODING 921600")
        with serial.Serial(board.uart, 115200, timeout=0.05):
            time.sleep(0.05)

        rec = link.set_uart_flow(1)
        check(rec["mode_name"] == "xon_xoff", "0x8C flow response xon_xoff")
        st = link.query_uart_stats()
        print(f"STATS xonxoff {st}", flush=True)
        check(st["flow_flags"] == 0x02 and st["flow_control"] == "xon_xoff",
              "0x8B reports xon_xoff flag")
        rec = link.set_uart_flow(0)
        check(rec["mode_name"] == "none", "0x8C flow response none")
        st = link.query_uart_stats()
        check(st["flow_flags"] == 0, "0x8B reports flow none after disable")
    finally:
        leave_bulk(link, close=True)

    link1 = enter_bulk(board.slcan, proto=1)
    try:
        st1 = link1.query_uart_stats()
        print(f"STATS proto1 {st1}", flush=True)
        check(st1["rx_ring_size"] == 256 and st1["baud"] == 115200,
              "proto1 0x8B response")
        rec = link1.set_uart_flow(1)
        check(rec["mode_name"] == "xon_xoff", "proto1 0x8C response")
        st1 = link1.query_uart_stats()
        check(st1["flow_flags"] == 0x02, "proto1 flow flag reflected")
        link1.set_uart_flow(0)
    finally:
        leave_bulk(link1, close=True)


def test_identity(board: Board, kind: str, iwdg: int) -> None:
    ser = open_ascii(board.slcan)
    try:
        response = jc.ascii_command(ser, "V", 1.0)
        print(f"V response {response!r}", flush=True)
        check(response == V_STRINGS[kind], f"{kind} V string")
    finally:
        close_quiet(ser)

    link = enter_bulk(board.slcan)
    try:
        info = link.query_device_info()
        print(f"DEVICE-INFO {info}", flush=True)
        check(info["iwdg_enabled"] == bool(iwdg),
              f"{kind} iwdg_enabled={iwdg}")
        check(isinstance(info["fw_version"], str) and info["fw_version"] != "",
              "device info fw_version present")
    finally:
        leave_bulk(link, close=True)


def test_uart_passthrough(a: Board, b: Board) -> None:
    check(set_flow(a, 0)["mode_name"] == "none", "A flow none")
    check(set_flow(b, 0)["mode_name"] == "none", "B flow none")

    for baud in (115200, 230400, 921600):
        sa = open_uart(a, baud)
        sb = open_uart(b, baud)
        try:
            payload = bytes(
                (i * 73 + (baud & 0xFF)) & 0xFF for i in range(1024)
            )
            sa.write(payload)
            got_b = read_exact(sb, len(payload), 3.0)
            check(got_b == payload,
                  f"{baud} A->B 1024 B exact ({len(got_b)}/{len(payload)})")
            sb.write(payload)
            got_a = read_exact(sa, len(payload), 3.0)
            check(got_a == payload,
                  f"{baud} B->A 1024 B exact ({len(got_a)}/{len(payload)})")
        finally:
            close_quiet(sa)
            close_quiet(sb)

    sa = open_uart(a, 115200)
    sb = open_uart(b, 115200)
    try:
        payload = bytes(range(256)) * 4
        sa.write(payload)
        got_b = read_exact(sb, len(payload), 3.0)
        check(got_b == payload, "raw 0x00..0xFF A->B transparent")
        sb.write(payload)
        got_a = read_exact(sa, len(payload), 3.0)
        check(got_a == payload, "raw 0x00..0xFF B->A transparent")

        n = 4096
        pa = flow_safe_payload(n, 0x11)
        pb = flow_safe_payload(n, 0x77)
        got = {}
        reader_b = threading.Thread(
            target=lambda: got.__setitem__("b", read_exact(sb, n, 5.0))
        )
        reader_a = threading.Thread(
            target=lambda: got.__setitem__("a", read_exact(sa, n, 5.0))
        )
        reader_b.start()
        reader_a.start()
        sa.write(pa)
        sb.write(pb)
        reader_a.join(5.0)
        reader_b.join(5.0)
        check(got.get("b") == pa and got.get("a") == pb,
              "115200 full-duplex 4096 B each direction")
    finally:
        close_quiet(sa)
        close_quiet(sb)

    sa = open_uart(a, 921600)
    sb = open_uart(b, 921600)
    try:
        total = 65536
        for label, tx, rx in (("A->B", sa, sb), ("B->A", sb, sa)):
            payload = flow_safe_payload(total, 0x5A)
            got = {}
            reader = threading.Thread(
                target=lambda rx=rx: got.__setitem__(
                    "d", read_exact(rx, total, 8.0)
                )
            )
            reader.start()
            tx.write(payload)
            reader.join(8.0)
            data = got.get("d") or b""
            check(data == payload,
                  f"921600 {label} 64 KiB streaming ({len(data)}/{total})")
    finally:
        close_quiet(sa)
        close_quiet(sb)

    sa = open_ascii(a.slcan)
    sb = open_ascii(b.slcan)
    try:
        check(configure_can(sa) and configure_can(sb),
              "CAN configured 500k/2M normal")
        time.sleep(0.1)
        while sb.in_waiting:
            sb.read(sb.in_waiting)
        ua = open_uart(a, 115200)
        ub = open_uart(b, 115200)
        try:
            n = 8192
            pa = flow_safe_payload(n, 0x22)
            pb = flow_safe_payload(n, 0x44)
            got = {}
            reader_b = threading.Thread(
                target=lambda: got.__setitem__("b", read_exact(ub, n, 6.0))
            )
            reader_a = threading.Thread(
                target=lambda: got.__setitem__("a", read_exact(ua, n, 6.0))
            )
            reader_b.start()
            reader_a.start()
            ua.write(pa)
            ub.write(pb)

            expected = []
            for i in range(100):
                ident = 0x100 + i
                data = bytes((i, 0xA5))
                expected.append(f"t{ident:03X}2{i:02X}A5\r".encode())
                sa.write(expected[-1])
                time.sleep(0.002)
            received = bytearray()
            deadline = time.monotonic() + 4.0
            while time.monotonic() < deadline and len(received) < sum(
                len(line) for line in expected
            ):
                waiting = sb.in_waiting
                if waiting:
                    received += sb.read(waiting)
                else:
                    time.sleep(0.002)
            reader_a.join(6.0)
            reader_b.join(6.0)
            check(bytes(received) == b"".join(expected),
                  f"CAN A->B 100 frames during UART ({len(received)} B)")
            check(got.get("b") == pa and got.get("a") == pb,
                  "UART full-duplex 8192 B each during CAN")
        finally:
            close_quiet(ua)
            close_quiet(ub)
            ascii_ok(sa, "C")
            ascii_ok(sb, "C")
    finally:
        close_quiet(sa)
        close_quiet(sb)


def test_uart_flow(a: Board, b: Board) -> None:
    link_a = enter_bulk(a.slcan)
    link_b = enter_bulk(b.slcan)
    sa = sb = None
    try:
        check(link_a.set_uart_flow(1)["mode_name"] == "xon_xoff",
              "A flow xon_xoff")
        check(link_b.set_uart_flow(1)["mode_name"] == "xon_xoff",
              "B flow xon_xoff")
        sta = link_a.query_uart_stats()
        stb = link_b.query_uart_stats()
        check(sta["flow_flags"] == 0x02 and stb["flow_flags"] == 0x02,
              "both stats flow_flags=0x02")

        sa = open_uart(a, 921600)
        sb = open_uart(b, 921600)
        payload = flow_safe_payload(1024, 0x33)
        sa.write(payload)
        got_b = read_exact(sb, len(payload), 3.0)
        check(got_b == payload, "flow-enabled A->B 1024 B")
        sb.write(payload)
        got_a = read_exact(sa, len(payload), 3.0)
        check(got_a == payload, "flow-enabled B->A 1024 B")

        total = 65536
        payload = flow_safe_payload(total, 0x5A)
        sa.reset_input_buffer()
        sb.reset_input_buffer()
        result = {"written": None, "error": None}

        def writer():
            try:
                result["written"] = sa.write(payload)
            except Exception as exc:  # noqa: BLE001
                result["error"] = repr(exc)

        writer_thread = threading.Thread(target=writer)
        writer_thread.start()
        time.sleep(1.0)

        mid_a = link_a.query_uart_stats()
        mid_b = link_b.query_uart_stats()
        print(f"FLOW mid A {mid_a}", flush=True)
        print(f"FLOW mid B {mid_b}", flush=True)
        check(writer_thread.is_alive(),
              "host write blocked while B RX is backpressured")
        check(mid_a["tx_drop"] == 0 and mid_b["rx_drop"] == 0,
              "no drops while backpressured")
        check(mid_b["rx_available"] > 0,
              f"B RX ring holding bytes ({mid_b['rx_available']})")

        received = read_exact(sb, total, 12.0)
        writer_thread.join(12.0)
        check(result["written"] == total and result["error"] is None,
              f"writer completed after resume ({result})")
        check(received == payload,
              f"64 KiB stream intact after XON/XOFF ({len(received)}/{total})")
        time.sleep(0.2)
        end_a = link_a.query_uart_stats()
        end_b = link_b.query_uart_stats()
        print(f"FLOW end A {end_a}", flush=True)
        print(f"FLOW end B {end_b}", flush=True)
        check(end_a["tx_drop"] == 0 and end_b["rx_drop"] == 0,
              "no drops after flow-controlled transfer")
        check(end_a["uart_errors"] == 0 and end_b["uart_errors"] == 0,
              "zero UART errors during flow-controlled transfer")
        check(end_b["rx_available"] == 0 and end_a["tx_free"] == 256,
              "rings drained after transfer")

        link_a.set_uart_flow(0)
        link_b.set_uart_flow(0)
        check(link_a.query_uart_stats()["flow_flags"] == 0 and
              link_b.query_uart_stats()["flow_flags"] == 0,
              "flow disabled on both")
        raw = bytes((XON, XOFF, XON, 0x00, 0xFF, XOFF))
        sa.reset_input_buffer()
        sb.reset_input_buffer()
        sa.write(raw)
        check(read_exact(sb, len(raw), 2.0) == raw,
              "0x11/0x13 pass as data when flow disabled")
    finally:
        close_quiet(sa)
        close_quiet(sb)
        leave_bulk(link_a, close=True)
        leave_bulk(link_b, close=True)


def _count_error_events(records) -> dict:
    names = {}
    for record in records:
        if record["type"] == "error_event":
            names[record["event_name"]] = names.get(record["event_name"], 0) + 1
    return names


def _collect_errors(link, seconds: float = 0.2) -> dict:
    return _count_error_events(link.read_records(seconds))


def test_fault(a: Board, b: Board) -> None:
    sa = open_ascii(a.slcan)
    sb = open_ascii(b.slcan)
    la = lb = None
    try:
        check(configure_can(sa) and configure_can(sb), "CAN setup normal")
        time.sleep(0.1)
        la = enter_bulk(sa)
        lb = enter_bulk(sb)
        la.send_tx([jc.Frame(0x123, b"\xAA\x55")])
        rec = lb.wait_for(lambda r: r["type"] == "rx", 1.0)
        frames = rec["frames"] if rec else []
        check(frames and frames[0].id == 0x123 and
              frames[0].data == b"\xAA\x55",
              "baseline bulk frame A->B")
        leave_bulk(la)
        leave_bulk(lb)
        la = lb = None

        check(configure_can(sa, mode="M0"), "A normal 500k")
        check(configure_can(sb, mode="M1"), "B listen-only 500k")
        time.sleep(0.1)
        la = enter_bulk(sa)
        lb = enter_bulk(sb)
        st0 = la.query_bus_stats()["stats"]
        print(f"FAULT noack before {st0}", flush=True)
        for i in range(40):
            la.send_tx([jc.Frame(0x300 + i, bytes((i & 0xFF,)))])
            time.sleep(0.06)
        time.sleep(0.2)
        events = _collect_errors(la, 0.1)
        st1 = la.query_bus_stats()["stats"]
        print(f"FAULT noack after {st1} events={events}", flush=True)
        check(st1["err_ack"] > 0, "no-ACK frames counted as ACK errors")
        check(st1["tec"] >= 128 and st1["err_passive"] >= 1 and
              st1["bus_state_name"] == "passive",
              "no-ACK reaches error-passive TEC>=128 (ISO ACK-error limit)")
        check(events.get("ack", 0) > 0 and
              events.get("error_warning", 0) >= 1 and
              events.get("error_passive", 0) >= 1,
              f"0x07 ack/warning/passive events reported ({events})")

        leave_bulk(la)
        leave_bulk(lb)
        la = lb = None
        check(configure_can(sa, mode="M0"), "A re-opened 500k")
        check(configure_can(sb, mode="M0"), "B back to normal 500k")
        time.sleep(0.1)
        la = enter_bulk(sa)
        lb = enter_bulk(sb)
        la.send_tx([jc.Frame(0x456, b"\x5A")])
        rec = lb.wait_for(lambda r: r["type"] == "rx", 1.0)
        frames = rec["frames"] if rec else []
        check(frames and frames[0].id == 0x456 and
              frames[0].data == b"\x5A",
              "traffic resumes after bus-off recovery")
        leave_bulk(la)
        leave_bulk(lb)
        la = lb = None

        check(configure_can(sa, bitrate="S6", mode="M0"), "A 500k")
        check(configure_can(sb, bitrate="S5", mode="M0"), "B 250k mismatch")
        time.sleep(0.1)
        la = enter_bulk(sa)
        lb = enter_bulk(sb)
        for i in range(20):
            la.send_tx([jc.Frame(0x500 + i, bytes((i & 0xFF,)))])
            time.sleep(0.05)
        time.sleep(0.2)
        ea = _collect_errors(la, 0.1)
        eb = _collect_errors(lb, 0.1)
        sta = la.query_bus_stats()["stats"]
        stb = lb.query_bus_stats()["stats"]
        print(f"FAULT mismatch A {sta} events={ea}", flush=True)
        print(f"FAULT mismatch B {stb} events={eb}", flush=True)
        err_sum_a = sum(
            sta[key] for key in sta
            if key.startswith("err_") and key != "err_drop"
        )
        err_sum_b = sum(
            stb[key] for key in stb
            if key.startswith("err_") and key != "err_drop"
        )
        check(err_sum_a > 0 or sta["tec"] > 0 or sta["bus_state_name"] != "active",
              "A sees errors on bitrate mismatch")
        check(err_sum_b > 0 or stb["rec"] > 0 or stb["bus_state_name"] != "active",
              "B sees errors on bitrate mismatch")
        check(sta["err_bus_off"] >= 1 or ea.get("bus_off", 0) >= 1,
              "bitrate mismatch reaches bus-off")
        check(sta["bus_state_name"] == "active",
              "FDCAN auto-recovers to error-active after bus-off")
        info = la.query_device_info()
        check(info["uptime_ms"] > 0 and info["fw_version"] != "",
              "device responsive after mismatch")
        leave_bulk(la)
        leave_bulk(lb)
        la = lb = None

        check(configure_can(sa, bitrate="S6", mode="M0"), "A back 500k")
        check(configure_can(sb, bitrate="S6", mode="M0"), "B back 500k")
        time.sleep(0.1)
        la = enter_bulk(sa)
        lb = enter_bulk(sb)
        info_before = la.query_device_info()
        corrupt = bytearray(jc.encode_stats_query(la.proto))
        corrupt[-1] ^= 0xFF
        la.ser.write(bytes(corrupt))
        time.sleep(0.1)
        recs = la.read_records(0.1)
        print(f"FAULT corrupt crc responses {[(r['type'], r.get('name')) for r in recs]}",
              flush=True)
        check(any(r["type"] == "error" for r in recs),
              "corrupt CRC returns 0x84 error")
        stats = la.query_stats()
        check("stats" in stats, "valid stats query works after CRC error")
        la.ser.write(b"\x55\x01\x00")
        time.sleep(0.1)
        recs = la.read_records(0.1)
        check(any(r["type"] == "error" for r in recs),
              "invalid count returns 0x84 error")
        info_after = la.query_device_info()
        check(info_after["uptime_ms"] >= info_before["uptime_ms"],
              "no reboot after malformed bulk records")
        la.send_tx([jc.Frame(0x600, b"\x01\x02\x03")])
        rec = lb.wait_for(lambda r: r["type"] == "rx", 1.0)
        frames = rec["frames"] if rec else []
        check(frames and frames[0].id == 0x600,
              "normal traffic works after malformed bulk records")
    finally:
        leave_bulk(la)
        leave_bulk(lb)
        if sa is not None:
            ascii_ok(sa, "C")
            close_quiet(sa)
        if sb is not None:
            ascii_ok(sb, "C")
            close_quiet(sb)


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_discover = sub.add_parser("discover")
    p_discover.add_argument("--kind", choices=KINDS, default="product")

    p_stats = sub.add_parser("uart-stats")
    p_stats.add_argument("--serial-a")

    p_ident = sub.add_parser("identity")
    p_ident.add_argument("--kind", choices=KINDS, required=True)
    p_ident.add_argument("--iwdg", type=int, choices=(0, 1), required=True)
    p_ident.add_argument("--serial-a")

    p_pass = sub.add_parser("uart-passthrough")
    p_pass.add_argument("--serial-a")
    p_pass.add_argument("--serial-b")

    p_flow = sub.add_parser("uart-flow")
    p_flow.add_argument("--serial-a")
    p_flow.add_argument("--serial-b")

    p_fault = sub.add_parser("fault")
    p_fault.add_argument("--serial-a")
    p_fault.add_argument("--serial-b")
    return parser


def main(argv=None) -> int:
    args = build_parser().parse_args(argv)
    try:
        if args.command == "discover":
            boards = discover_boards(args.kind)
            for board in boards:
                print(
                    f"{board.serial} vid={board.vid:04X} pid={board.pid:04X} "
                    f"slcan={board.slcan} uart={board.uart}"
                )
            check(len(boards) >= 1, f"found {args.kind} boards")
        elif args.command == "uart-stats":
            serials = [args.serial_a] if args.serial_a else None
            board = select_boards("product", 1, serials)[0]
            test_uart_stats(board)
        elif args.command == "identity":
            serials = [args.serial_a] if args.serial_a else None
            board = select_boards(args.kind, 1, serials)[0]
            test_identity(board, args.kind, args.iwdg)
        elif args.command == "uart-passthrough":
            serials = [args.serial_a, args.serial_b] if args.serial_a else None
            a, b = select_boards("product", 2, serials)
            test_uart_passthrough(a, b)
        elif args.command == "uart-flow":
            serials = [args.serial_a, args.serial_b] if args.serial_a else None
            a, b = select_boards("product", 2, serials)
            test_uart_flow(a, b)
        elif args.command == "fault":
            serials = [args.serial_a, args.serial_b] if args.serial_a else None
            a, b = select_boards("product", 2, serials)
            test_fault(a, b)
    except Exception as exc:  # noqa: BLE001
        print(f"ERROR {exc}", file=sys.stderr)
        return 2
    if FAILURES:
        print(f"FAILED {len(FAILURES)} check(s): {FAILURES}")
        return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
