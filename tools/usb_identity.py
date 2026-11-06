#!/usr/bin/env python3
"""usb_identity: inspect, validate and update the Juxi USB identity.

The single source of truth for the product identity is
firmware/Source/App/juxi_brand.h.  The Windows CDC INF template
firmware/USB_DRIVER/juxi_usb2canfd.inf must carry the same VID/PID in every
hardware ID.  This tool reads both, checks them against the pid.codes rules
used by the project, and can update both files together without touching the
compat (WeAct/ST) branch.

Commands:
  --show             print the current header/INF VID, PID and strings
  --check [--strict] check consistency and release-policy warnings
  --set VID PID      update the product VID/PID in the header and all INF
                     hardware IDs; values are hexadecimal (bare 2000 =
                     0x2000, 0x prefix optional)
  --self-test        run offline tests in a temporary directory

Exit codes:
  0  clean / success
  1  errors (inconsistent files, invalid values, I/O failure)
  2  --check --strict found warnings (placeholder, reserved PID, ST VID)

Only the Python standard library is used; --self-test needs no network,
toolchain or hardware.
"""

from __future__ import annotations

import argparse
import ast
import io
import re
import sys
import tempfile
from contextlib import redirect_stderr, redirect_stdout
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

HEADER_REL = Path("firmware/Source/App/juxi_brand.h")
INF_REL = Path("firmware/USB_DRIVER/juxi_usb2canfd.inf")
REPO_ROOT = Path(__file__).resolve().parent.parent

ST_VID = 0x0483
PIDCODES_VID = 0x1209
PIDCODES_PLACEHOLDER = (PIDCODES_VID, 0x0001)
PIDCODES_RESERVED = ((0x0000, 0x0FFF), (0x1000, 0x1FFF))

_INT_RE = re.compile(r"^(0[xX][0-9A-Fa-f]+|\d+)([uUlL]*)$")
_HEX_LITERAL_RE = re.compile(r"^0[xX][0-9A-Fa-f]+[uUlL]*$")
_CLI_USB_ID_RE = re.compile(r"^(?:0[xX])?([0-9A-Fa-f]{1,4})$")
_DEFINE_RE = re.compile(r"^#\s*define\s+([A-Za-z_]\w*)(?:\s+(.*?))?\s*$")
_COND_RE = re.compile(r"^#\s*(if|ifdef|ifndef|else|endif)\b(.*)$")
_TOKEN_RE = re.compile(r'\s*("(?:\\.|[^"\\])*"|[A-Za-z_]\w*|[()])')
_HWID_RE = re.compile(r"USB\\VID_([0-9A-Fa-f]{4})&PID_([0-9A-Fa-f]{4})")


class IdentityError(Exception):
    """A user-facing identity, parsing or I/O error."""


@dataclass(frozen=True)
class UsbIdentity:
    vid: int
    pid: int
    manufacturer: str
    product: str
    version_text: str
    v_response: str
    reported_fw_version: str
    serial_prefix: str

    @property
    def vid_pid(self) -> str:
        return "0x%04X:0x%04X" % (self.vid, self.pid)


@dataclass(frozen=True)
class HeaderState:
    default_identity: int
    fw_version: str
    product: UsbIdentity
    compat: UsbIdentity


@dataclass(frozen=True)
class InfState:
    hardware_ids: Tuple[Tuple[int, int], ...]
    strings: Dict[str, str]
    driver_ver: str

    def unique_ids(self) -> Tuple[Tuple[int, int], ...]:
        seen: List[Tuple[int, int]] = []
        for pair in self.hardware_ids:
            if pair not in seen:
                seen.append(pair)
        return tuple(seen)


@dataclass
class CheckResult:
    errors: List[str]
    warnings: List[str]


def _read_text(path: Path) -> str:
    try:
        with open(path, "r", encoding="utf-8", newline="") as handle:
            return handle.read()
    except OSError as exc:
        raise IdentityError("cannot read %s: %s" % (path, exc)) from exc
    except UnicodeDecodeError as exc:
        raise IdentityError("%s is not valid UTF-8: %s" % (path, exc)) from exc


def _write_text(path: Path, text: str) -> None:
    with open(path, "w", encoding="utf-8", newline="") as handle:
        handle.write(text)


def _rel(path: Path, root: Path) -> str:
    try:
        return str(path.relative_to(root))
    except ValueError:
        return str(path)


def _parse_c_uint(raw: str, what: str) -> int:
    match = _INT_RE.match(raw.strip())
    if match is None:
        raise IdentityError("%s: not an integer: %r" % (what, raw))
    text = match.group(1)
    try:
        if text.lower().startswith("0x"):
            return int(text, 16)
        return int(text, 10)
    except ValueError as exc:
        raise IdentityError("%s: not an integer: %r" % (what, raw)) from exc


def _parse_usb_id(raw: str, what: str) -> int:
    value = _parse_c_uint(raw, what)
    if value == 0:
        raise IdentityError("%s: 0x0000 is not a usable USB ID" % what)
    if value > 0xFFFF:
        raise IdentityError(
            "%s: 0x%X is outside the 16-bit USB ID range (0x0001-0xFFFF)"
            % (what, value)
        )
    return value


def _parse_cli_usb_id(raw: str, what: str) -> int:
    """Parse a --set VID/PID argument as hexadecimal, with optional 0x.

    Unlike the header parser, a bare "2000" means 0x2000, not decimal 2000.
    """

    text = raw.strip()
    match = _CLI_USB_ID_RE.match(text)
    if match is None:
        raise IdentityError(
            "%s: expected 1-4 hex digits with optional 0x prefix, got %r"
            % (what, raw)
        )
    value = int(match.group(1), 16)
    if value == 0:
        raise IdentityError("%s: 0x0000 is not a usable USB ID" % what)
    return value


def _resolve_string(
    name: str,
    branch_defs: Dict[str, str],
    global_defs: Dict[str, str],
    seen: frozenset,
) -> str:
    if name in seen:
        raise IdentityError("recursive macro definition: %s" % name)
    raw = branch_defs.get(name)
    if raw is None:
        raw = global_defs.get(name)
    if raw is None:
        raise IdentityError("macro %s is not defined" % name)
    parts: List[str] = []
    pos = 0
    while pos < len(raw):
        match = _TOKEN_RE.match(raw, pos)
        if match is None:
            tail = raw[pos:].strip()
            if not tail:
                break
            raise IdentityError(
                "macro %s: unsupported token near %r" % (name, raw[pos:])
            )
        token = match.group(1)
        pos = match.end()
        if token in ("(", ")"):
            continue
        if token.startswith('"'):
            try:
                parts.append(ast.literal_eval(token))
            except (SyntaxError, ValueError) as exc:
                raise IdentityError(
                    "macro %s: bad C string %r" % (name, token)
                ) from exc
        else:
            parts.append(
                _resolve_string(
                    token, branch_defs, global_defs, seen | {name}
                )
            )
    return "".join(parts)


def _scan_defines(
    text: str,
) -> Tuple[Dict[str, str], Dict[str, str], Dict[str, str]]:
    """Split #defines into global, product-branch and compat-branch maps.

    This is deliberately a very small preprocessor: it understands only the
    conditional shape used by juxi_brand.h (#if USB_IDENTITY_PRODUCT / #else /
    #endif) and treats every other conditional as opaque.
    """

    global_defs: Dict[str, str] = {}
    product_defs: Dict[str, str] = {}
    compat_defs: Dict[str, str] = {}
    stack: List[List[object]] = []

    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        cond = _COND_RE.match(line)
        if cond is not None:
            directive, rest = cond.group(1), cond.group(2).strip()
            if directive in ("if", "ifdef", "ifndef"):
                is_identity = (
                    directive == "if"
                    and re.match(r"^USB_IDENTITY_PRODUCT\b", rest) is not None
                )
                stack.append(
                    ["identity", "product"] if is_identity else ["other", None]
                )
            elif directive == "else":
                if stack and stack[-1][0] == "identity":
                    branch = stack[-1][1]
                    stack[-1][1] = "compat" if branch == "product" else "product"
            elif directive == "endif":
                if stack:
                    stack.pop()
            continue

        define = _DEFINE_RE.match(line)
        if define is None:
            continue
        name = define.group(1)
        value = (define.group(2) or "").strip()
        branch: Optional[str] = None
        for kind, branch_value in reversed(stack):
            if kind == "identity":
                branch = branch_value  # type: ignore[assignment]
                break
        if branch == "product":
            product_defs[name] = value
        elif branch == "compat":
            compat_defs[name] = value
        else:
            global_defs[name] = value

    return global_defs, product_defs, compat_defs


def _build_identity(
    defs: Dict[str, str],
    global_defs: Dict[str, str],
    label: str,
    require_hex: bool,
) -> UsbIdentity:
    if not defs:
        raise IdentityError("header has no %s identity block" % label)

    def required(name: str) -> str:
        if name not in defs:
            raise IdentityError("header %s branch is missing %s" % (label, name))
        return defs[name]

    raw_vid = required("JUXI_USB_VID")
    raw_pid = required("JUXI_USB_PID")
    if require_hex:
        for name, raw in (("JUXI_USB_VID", raw_vid), ("JUXI_USB_PID", raw_pid)):
            if _HEX_LITERAL_RE.match(raw.strip()) is None:
                raise IdentityError(
                    "header %s %s must be a 0x hex literal, got %r"
                    % (label, name, raw)
                )

    return UsbIdentity(
        vid=_parse_usb_id(raw_vid, label + ".JUXI_USB_VID"),
        pid=_parse_usb_id(raw_pid, label + ".JUXI_USB_PID"),
        manufacturer=_resolve_string(
            "JUXI_MANUFACTURER", defs, global_defs, frozenset()
        ),
        product=_resolve_string(
            "JUXI_PRODUCT", defs, global_defs, frozenset()
        ),
        version_text=_resolve_string(
            "JUXI_VERSION_TEXT", defs, global_defs, frozenset()
        ),
        v_response=_resolve_string(
            "JUXI_VERSION_STRING", defs, global_defs, frozenset()
        ),
        reported_fw_version=_resolve_string(
            "JUXI_REPORTED_FW_VERSION", defs, global_defs, frozenset()
        ),
        serial_prefix=_resolve_string(
            "JUXI_SERIAL_PREFIX", defs, global_defs, frozenset()
        ),
    )


def parse_header(path: Path, require_hex: bool = False) -> HeaderState:
    text = _read_text(path)
    global_defs, product_defs, compat_defs = _scan_defines(text)

    raw_default = global_defs.get("USB_IDENTITY_PRODUCT")
    default_identity = (
        1 if raw_default is None else _parse_c_uint(raw_default, "USB_IDENTITY_PRODUCT")
    )
    if default_identity not in (0, 1):
        raise IdentityError(
            "USB_IDENTITY_PRODUCT must be 0 or 1, got %d" % default_identity
        )

    fw_version = _resolve_string(
        "JUXI_FW_VERSION", {}, global_defs, frozenset()
    )
    return HeaderState(
        default_identity=default_identity,
        fw_version=fw_version,
        product=_build_identity(
            product_defs, global_defs, "product", require_hex
        ),
        compat=_build_identity(
            compat_defs, global_defs, "compat", require_hex
        ),
    )


def parse_inf(path: Path) -> InfState:
    text = _read_text(path)
    ids = tuple(
        (int(vid, 16), int(pid, 16))
        for vid, pid in _HWID_RE.findall(text)
    )
    if not ids:
        raise IdentityError("%s: no USB\\VID_xxxx&PID_xxxx hardware IDs" % path)

    strings: Dict[str, str] = {}
    section = re.search(
        r"(?ms)^[ \t]*\[Strings\][ \t]*\r?$(.*?)(?=^[ \t]*\[|\Z)", text
    )
    if section is not None:
        for key, value in re.findall(
            r'(?m)^[ \t]*([A-Za-z_]\w*)[ \t]*=[ \t]*"([^"]*)"',
            section.group(1),
        ):
            strings[key] = value

    driver = re.search(
        r"(?mi)^[ \t]*DriverVer[ \t]*=[ \t]*([^\r\n;]+)", text
    )
    driver_ver = driver.group(1).strip() if driver is not None else ""
    return InfState(hardware_ids=ids, strings=strings, driver_ver=driver_ver)


def check_identity(header: HeaderState, inf: InfState) -> CheckResult:
    errors: List[str] = []
    warnings: List[str] = []

    if header.default_identity != 1:
        warnings.append(
            "default build identity is compat (USB_IDENTITY_PRODUCT=0); "
            "the INF describes the product identity, so 'make' would not match it"
        )

    unique = inf.unique_ids()
    if len(unique) != 1:
        errors.append(
            "INF contains more than one VID/PID pair: "
            + ", ".join("0x%04X:0x%04X" % pair for pair in unique)
        )
    else:
        inf_vid, inf_pid = unique[0]
        if (inf_vid, inf_pid) != (header.product.vid, header.product.pid):
            errors.append(
                "header product %s != INF 0x%04X:0x%04X"
                % (header.product.vid_pid, inf_vid, inf_pid)
            )

    vid, pid = header.product.vid, header.product.pid
    if vid == ST_VID:
        warnings.append(
            "product VID is ST's 0x0483; ST VID/PIDs must not be used for a "
            "non-ST product"
        )
    if (vid, pid) == PIDCODES_PLACEHOLDER:
        warnings.append(
            "product VID/PID is the pid.codes placeholder 0x1209:0x0001; "
            "development only, do not ship"
        )
    for low, high in PIDCODES_RESERVED:
        if low <= pid <= high:
            segment = (
                "0xxx (0x0000-0x0FFF)"
                if high == 0x0FFF
                else "1xxx (0x1000-0x1FFF)"
            )
            warnings.append(
                "product PID 0x%04X is inside the pid.codes reserved %s "
                "segment; choose an unused PID outside 0xxx/1xxx "
                "(for example 0x2000-0x3FFF)" % (pid, segment)
            )
            break

    return CheckResult(errors=errors, warnings=warnings)


def _result_exit_code(result: CheckResult, strict: bool) -> int:
    if result.errors:
        return 1
    if strict and result.warnings:
        return 2
    return 0


def _format_quote(value: str) -> str:
    out: List[str] = []
    for char in value:
        if char == "\\":
            out.append("\\\\")
        elif char == '"':
            out.append('\\"')
        elif char == "\r":
            out.append("\\r")
        elif char == "\n":
            out.append("\\n")
        elif char == "\t":
            out.append("\\t")
        else:
            out.append(char)
    return '"' + "".join(out) + '"'


def _format_inf_ids(inf: InfState) -> str:
    unique = inf.unique_ids()
    if len(unique) == 1:
        vid, pid = unique[0]
        return "0x%04X:0x%04X (%d hardware ID line(s))" % (
            vid,
            pid,
            len(inf.hardware_ids),
        )
    return ", ".join("0x%04X:0x%04X" % pair for pair in unique)


def _show_identity(label: str, ident: UsbIdentity) -> None:
    print("%s:" % label)
    print("  VID:PID                 %s" % ident.vid_pid)
    print("  manufacturer            %s" % _format_quote(ident.manufacturer))
    print("  product                 %s" % _format_quote(ident.product))
    print("  version text            %s" % _format_quote(ident.version_text))
    print("  V response (CR only)    %s" % _format_quote(ident.v_response))
    print(
        "  reported fw version     %s"
        % _format_quote(ident.reported_fw_version)
    )
    prefix = _format_quote(ident.serial_prefix)
    if ident.serial_prefix:
        prefix += " (%d chars)" % len(ident.serial_prefix)
    else:
        prefix += " (none)"
    print("  serial prefix           %s" % prefix)


def cmd_show(root: Path) -> int:
    header_path = root / HEADER_REL
    inf_path = root / INF_REL
    header = parse_header(header_path)
    inf = parse_inf(inf_path)

    print("usb_identity show")
    print("  header: %s" % _rel(header_path, root))
    print(
        "  default identity: %s (USB_IDENTITY_PRODUCT=%d)"
        % ("product" if header.default_identity else "compat",
           header.default_identity)
    )
    print("  firmware version: %s" % _format_quote(header.fw_version))
    _show_identity("product", header.product)
    _show_identity("compat", header.compat)
    print("  inf: %s" % _rel(inf_path, root))
    print("  VID:PID                 %s" % _format_inf_ids(inf))
    print(
        "  Provider                %s"
        % _format_quote(inf.strings.get("MFGNAME", "(not found)"))
    )
    print(
        "  Device                  %s"
        % _format_quote(inf.strings.get("DEVNAME", "(not found)"))
    )
    print(
        "  DriverVer               %s"
        % _format_quote(inf.driver_ver or "(not found)")
    )
    return 0


def cmd_check(root: Path, strict: bool) -> int:
    header_path = root / HEADER_REL
    inf_path = root / INF_REL
    header = parse_header(header_path, require_hex=True)
    inf = parse_inf(inf_path)
    result = check_identity(header, inf)

    print("usb_identity check")
    print("  header: %s" % _rel(header_path, root))
    print("  inf:    %s" % _rel(inf_path, root))
    print(
        "  product: %s  INF: %s"
        % (header.product.vid_pid, _format_inf_ids(inf))
    )
    for error in result.errors:
        print("[ERROR] %s" % error)
    for warning in result.warnings:
        print("[WARN] %s" % warning)

    code = _result_exit_code(result, strict)
    if code == 0:
        if result.warnings:
            print("result: PASS (warnings; strict would fail)")
        else:
            print("result: PASS")
    elif code == 2:
        print("result: FAIL (strict: warnings are treated as errors)")
    else:
        print("result: FAIL (errors)")
    return code


def _find_identity_block(lines: Sequence[str]) -> Tuple[int, int, Optional[int]]:
    """Return (if_index, body_end, compat_end) for #if USB_IDENTITY_PRODUCT.

    body_end is the index of #else (or #endif when there is no #else).
    compat_end is the index of the closing #endif.
    """

    stack: List[List[object]] = []
    identity_count = 0
    product_start: Optional[int] = None
    product_end: Optional[int] = None
    compat_end: Optional[int] = None

    for index, line in enumerate(lines):
        stripped = line.strip()
        cond = _COND_RE.match(stripped)
        if cond is not None:
            directive, rest = cond.group(1), cond.group(2).strip()
            if directive in ("if", "ifdef", "ifndef"):
                is_identity = (
                    directive == "if"
                    and re.match(r"^USB_IDENTITY_PRODUCT\b", rest) is not None
                )
                if is_identity:
                    identity_count += 1
                    if identity_count > 1:
                        raise IdentityError(
                            "header has more than one #if USB_IDENTITY_PRODUCT block"
                        )
                    product_start = index
                stack.append(
                    ["identity", "product", index]
                    if is_identity
                    else ["other", None, index]
                )
            elif directive == "else":
                if stack and stack[-1][0] == "identity":
                    if stack[-1][1] != "product":
                        raise IdentityError(
                            "unexpected #else in USB_IDENTITY_PRODUCT block"
                        )
                    product_end = index
                    stack[-1][1] = "compat"
            elif directive == "endif":
                if stack:
                    kind, branch, _ = stack.pop()
                    if kind == "identity":
                        if branch == "compat":
                            compat_end = index
                        elif branch == "product":
                            # No #else: product body runs to #endif.
                            product_end = index
                            compat_end = index
            continue

    if stack:
        raise IdentityError("unbalanced preprocessor conditionals in header")
    if product_start is None or product_end is None:
        raise IdentityError(
            "header has no #if USB_IDENTITY_PRODUCT ... #else ... #endif block"
        )
    return product_start, product_end, compat_end


def _replace_define(
    segment: str,
    name: str,
    value: int,
    base_line: int,
) -> Tuple[str, Tuple[str, int, int, int]]:
    pattern = re.compile(
        r"(?m)^([ \t]*#[ \t]*define[ \t]+"
        + re.escape(name)
        + r"[ \t]+)(0[xX][0-9A-Fa-f]+|\d+)([uUlL]*)([^\n]*)$"
    )
    matches = list(pattern.finditer(segment))
    if len(matches) != 1:
        raise IdentityError(
            "header: expected exactly one #define %s in the product block, "
            "found %d" % (name, len(matches))
        )
    match = matches[0]
    old_value = _parse_c_uint(match.group(2), name)
    suffix = match.group(3)
    rest = match.group(4)
    line_no = base_line + segment.count("\n", 0, match.start())
    new_line = "%s0x%04X%s%s" % (match.group(1), value, suffix, rest)
    new_segment = segment[: match.start()] + new_line + segment[match.end():]
    return new_segment, (name, old_value, value, line_no)


def _replace_inf_ids(
    text: str, vid: int, pid: int
) -> Tuple[str, List[Tuple[int, int, int]]]:
    pattern = re.compile(
        r"(?i)(USB\\VID_)([0-9A-F]{4})(&PID_)([0-9A-F]{4})"
    )
    matches = list(pattern.finditer(text))
    if not matches:
        raise IdentityError("INF has no USB\\VID_xxxx&PID_xxxx hardware IDs")

    def repl(match: "re.Match[str]") -> str:
        return "%s%04X%s%04X" % (
            match.group(1),
            vid,
            match.group(3),
            pid,
        )

    changes: List[Tuple[int, int, int]] = []
    for match in matches:
        line_no = text.count("\n", 0, match.start()) + 1
        changes.append(
            (int(match.group(2), 16), int(match.group(4), 16), line_no)
        )
    return pattern.sub(repl, text), changes


def set_identity(root: Path, vid_text: str, pid_text: str) -> int:
    vid = _parse_cli_usb_id(vid_text, "VID")
    pid = _parse_cli_usb_id(pid_text, "PID")
    header_path = root / HEADER_REL
    inf_path = root / INF_REL

    header_text = _read_text(header_path)
    inf_text = _read_text(inf_path)
    # Parse both before writing anything: a malformed file must not be
    # half-updated.
    parse_header(header_path)
    parse_inf(inf_path)

    lines = header_text.splitlines(keepends=True)
    start, end, compat_end = _find_identity_block(lines)
    old_compat = ""
    if compat_end is not None and end + 1 <= compat_end:
        old_compat = "".join(lines[end + 1:compat_end])

    segment = "".join(lines[start + 1:end])
    base_line = start + 2
    segment, vid_change = _replace_define(
        segment, "JUXI_USB_VID", vid, base_line
    )
    segment, pid_change = _replace_define(
        segment, "JUXI_USB_PID", pid, base_line
    )
    new_header = "".join(lines[: start + 1]) + segment + "".join(lines[end:])

    new_inf, inf_changes = _replace_inf_ids(inf_text, vid, pid)

    # Defensive: the compat branch is intentionally left at ST/WeAct so that
    # existing cangaroo compatibility builds keep working.
    new_lines = new_header.splitlines(keepends=True)
    new_start, new_end, new_compat_end = _find_identity_block(new_lines)
    del new_start
    new_compat = ""
    if new_compat_end is not None and new_end + 1 <= new_compat_end:
        new_compat = "".join(new_lines[new_end + 1:new_compat_end])
    if new_compat != old_compat:
        raise IdentityError("internal error: compat branch changed")

    print("usb_identity set 0x%04X:0x%04X" % (vid, pid))
    print("  header: %s" % _rel(header_path, root))
    for name, old, new, line_no in (vid_change, pid_change):
        print("    %s: 0x%04X -> 0x%04X (line %d)" % (name, old, new, line_no))
    print("  inf: %s" % _rel(inf_path, root))
    old_ids: List[Tuple[int, int]] = []
    for old_vid, old_pid, _ in inf_changes:
        pair = (old_vid, old_pid)
        if pair not in old_ids:
            old_ids.append(pair)
    old_desc = ", ".join("0x%04X:0x%04X" % pair for pair in old_ids)
    line_desc = ", ".join(str(line) for _, _, line in inf_changes)
    print(
        "    hardware IDs: %d occurrence(s) %s -> 0x%04X:0x%04X (lines %s)"
        % (len(inf_changes), old_desc, vid, pid, line_desc)
    )
    print("    comments were preserved; review stale VID/PID mentions manually")
    print("    no build was run")

    originals = {header_path: header_text, inf_path: inf_text}
    written: List[Path] = []
    try:
        _write_text(header_path, new_header)
        written.append(header_path)
        _write_text(inf_path, new_inf)
        written.append(inf_path)
    except OSError as exc:
        rollback_failures: List[str] = []
        for path in reversed(written):
            try:
                _write_text(path, originals[path])
            except OSError as rollback_exc:
                rollback_failures.append("%s: %s" % (path, rollback_exc))
        message = "write failed: %s" % exc
        if rollback_failures:
            message += "; ROLLBACK FAILED: " + "; ".join(rollback_failures)
        else:
            message += "; changes rolled back"
        raise IdentityError(message) from exc

    header = parse_header(header_path, require_hex=True)
    inf = parse_inf(inf_path)
    result = check_identity(header, inf)
    for error in result.errors:
        print("[ERROR] %s" % error)
    for warning in result.warnings:
        print("[WARN] %s" % warning)
    if result.errors:
        print("result: FAIL (post-write check)")
        return 1
    if result.warnings:
        print("result: PASS (warnings)")
    else:
        print("result: PASS")
    return 0


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="usb_identity.py",
        description=(
            "Inspect, validate and update the Juxi USB VID/PID in "
            "juxi_brand.h and the Windows CDC INF."
        ),
    )
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument(
        "--show",
        action="store_true",
        help="print current header/INF VID, PID and strings",
    )
    group.add_argument(
        "--check",
        action="store_true",
        help="check header/INF consistency and pid.codes policy warnings",
    )
    group.add_argument(
        "--set",
        nargs=2,
        metavar=("VID", "PID"),
        help=(
            "update the product VID/PID in the header and all INF hardware "
            "IDs; values are hexadecimal (0x optional, bare 2000 = 0x2000); "
            "no build is run"
        ),
    )
    group.add_argument(
        "--self-test",
        action="store_true",
        help="run offline tests in a temporary directory",
    )
    parser.add_argument(
        "--strict",
        action="store_true",
        help="with --check: warnings exit non-zero (release CI gate)",
    )
    return parser


def main(
    argv: Optional[Sequence[str]] = None,
    root: Optional[Path] = None,
) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)

    if args.strict and not args.check:
        parser.error("--strict requires --check")

    if args.self_test:
        return self_test()

    root_path = Path(root) if root is not None else REPO_ROOT
    try:
        if args.show:
            return cmd_show(root_path)
        if args.check:
            return cmd_check(root_path, args.strict)
        if args.set:
            return set_identity(root_path, args.set[0], args.set[1])
    except IdentityError as exc:
        print("error: %s" % exc, file=sys.stderr)
        return 1
    parser.error("nothing to do")
    return 1


# ---------------------------------------------------------------------------
# Self-test
# ---------------------------------------------------------------------------

SAMPLE_HEADER = """\
/*
 * sample juxi_brand.h
 * Placeholder 0x1209:0x0001 and ST 0x0483:0x5740 in a comment.
 */
#ifndef JUXI_BRAND_H
#define JUXI_BRAND_H

#ifndef USB_IDENTITY_PRODUCT
#define USB_IDENTITY_PRODUCT 1
#endif

#define JUXI_FW_VERSION "1.0.0"

#if USB_IDENTITY_PRODUCT
#define JUXI_USB_VID 0x1209U
#define JUXI_USB_PID 0x0001U
#define JUXI_MANUFACTURER "Juxi"
#define JUXI_PRODUCT "Juxi USB2CANFD"
#define JUXI_REPORTED_FW_VERSION JUXI_FW_VERSION
#define JUXI_VERSION_TEXT "Juxi USB2CANFD V" JUXI_FW_VERSION
#define JUXI_SERIAL_PREFIX ""
#else
#define JUXI_USB_VID 0x0483U
#define JUXI_USB_PID 0x5740U
#define JUXI_MANUFACTURER "WeAct Studio"
#define JUXI_PRODUCT "USB2CANV2 ComPort"
#define JUXI_REPORTED_FW_VERSION JUXI_FW_VERSION ".0"
#define JUXI_VERSION_TEXT "WeAct Studio V" JUXI_REPORTED_FW_VERSION
#define JUXI_SERIAL_PREFIX "B2"
#endif

#define JUXI_VERSION_STRING JUXI_VERSION_TEXT "\\r"
#define JUXI_SERIAL_PREFIX_CHARS (sizeof(JUXI_SERIAL_PREFIX) - 1U)

#endif
"""

SAMPLE_INF = """\
; sample juxi_usb2canfd.inf
; placeholder VID/PID 1209:0001 in a comment
[Version]
Signature="$Windows NT$"
Class=Ports
ClassGuid={4D36E978-E325-11CE-BFC1-08002BE10318}
Provider=%MFGNAME%
CatalogFile=JuxiUsb2CanFd.cat
DriverVer=11/06/2026,1.0.0.0

[Manufacturer]
%MFGNAME%=Juxi,NTamd64,NTarm64

[Juxi.NTamd64]
%DEVNAME%=Juxi_Install, USB\\VID_1209&PID_0001&MI_00
%DEVNAME%=Juxi_Install, USB\\VID_1209&PID_0001

[Juxi.NTarm64]
%DEVNAME%=Juxi_Install, USB\\VID_1209&PID_0001&MI_00
%DEVNAME%=Juxi_Install, USB\\VID_1209&PID_0001

[Strings]
MFGNAME="Juxi (development placeholder)"
DEVNAME="Juxi USB2CANFD (CDC, development)"
"""


def _write_sample(root: Path) -> Tuple[Path, Path]:
    header = root / HEADER_REL
    inf = root / INF_REL
    header.parent.mkdir(parents=True, exist_ok=True)
    inf.parent.mkdir(parents=True, exist_ok=True)
    _write_text(header, SAMPLE_HEADER)
    _write_text(inf, SAMPLE_INF)
    return header, inf


def _capture(
    args: Sequence[str], root: Path
) -> Tuple[int, str, str]:
    out = io.StringIO()
    err = io.StringIO()
    with redirect_stdout(out), redirect_stderr(err):
        code = main(args, root=root)
    return code, out.getvalue(), err.getvalue()


def self_test() -> int:
    global _write_text
    checks = 0
    failures: List[str] = []

    def check(condition: bool, what: str) -> None:
        nonlocal checks
        checks += 1
        if not condition:
            failures.append(what)
            print("FAIL: %s" % what)

    print("usb_identity self-test")

    with tempfile.TemporaryDirectory(prefix="usb_identity_") as temp_dir:
        base = Path(temp_dir)

        def fresh(name: str) -> Tuple[Path, Path, Path]:
            root = base / name
            root.mkdir()
            header, inf = _write_sample(root)
            return root, header, inf

        # --- show ---------------------------------------------------------
        root, _, _ = fresh("show")
        code, out, err = _capture(["--show"], root)
        check(code == 0, "--show exit code is 0 (got %d: %s)" % (code, err))
        check("0x1209:0x0001" in out, "--show prints product VID:PID")
        check("0x0483:0x5740" in out, "--show prints compat VID:PID")
        check('"Juxi"' in out, "--show prints manufacturer string")
        check(
            '"Juxi USB2CANFD V1.0.0\\r"' in out,
            "--show resolves the product version string",
        )
        check(
            '"WeAct Studio V1.0.0.0\\r"' in out,
            "--show resolves the compat version string",
        )
        check("4 hardware ID line(s)" in out, "--show counts INF hardware IDs")

        # --- check: placeholder + reserved -------------------------------
        root, _, _ = fresh("check")
        code, out, err = _capture(["--check"], root)
        check(code == 0, "--check non-strict exit code is 0 (got %d)" % code)
        check("[WARN]" in out, "--check reports warnings")
        check("placeholder" in out, "--check warns about the placeholder")
        check("reserved" in out, "--check warns about reserved 0xxx/1xxx")
        check("result: PASS" in out, "--check non-strict result is PASS")
        code, out, err = _capture(["--check", "--strict"], root)
        check(
            code == 2,
            "--check --strict exits 2 on warnings (got %d)" % code,
        )
        check("FAIL (strict" in out, "--check --strict reports FAIL")

        # --- check: header/INF mismatch ----------------------------------
        root, _, inf = fresh("mismatch")
        _write_text(inf, SAMPLE_INF.replace("PID_0001", "PID_0002"))
        code, out, err = _capture(["--check"], root)
        check(code == 1, "--check mismatch exits 1 (got %d)" % code)
        check("[ERROR]" in out, "--check mismatch reports an error")
        check(
            "header product" in out and "INF" in out,
            "--check mismatch names both sides",
        )

        # --- check: non-hex header literal -------------------------------
        root, header, _ = fresh("decimal-header")
        _write_text(
            header,
            SAMPLE_HEADER.replace(
                "#define JUXI_USB_VID 0x1209U",
                "#define JUXI_USB_VID 1209",
            ),
        )
        code, out, err = _capture(["--check"], root)
        check(
            code == 1,
            "--check rejects a non-hex header literal (got %d)" % code,
        )
        check(
            "0x hex literal" in err,
            "--check explains the non-hex header literal error",
        )
        code, out, err = _capture(["--set", "0x1209", "0x2000"], root)
        check(
            code == 0,
            "--set repairs a non-hex header literal (got %d: %s)"
            % (code, err),
        )
        state = parse_header(header)
        check(
            (state.product.vid, state.product.pid) == (0x1209, 0x2000),
            "--set repairs the decimal literal to 0x hex",
        )

        # --- check: default identity is compat ---------------------------
        root, header, _ = fresh("default-compat")
        _write_text(
            header, SAMPLE_HEADER.replace(
                "#define USB_IDENTITY_PRODUCT 1",
                "#define USB_IDENTITY_PRODUCT 0",
            )
        )
        code, out, err = _capture(["--check", "--strict"], root)
        check(
            code == 2,
            "--check --strict warns when default identity is compat (got %d)"
            % code,
        )
        check(
            "default build identity is compat" in out,
            "--check explains the compat default warning",
        )

        # --- set: update both files, preserve comments/compat ------------
        root, header, inf = fresh("set")
        code, out, err = _capture(["--set", "0x1234", "0x2000"], root)
        check(code == 0, "--set exit code is 0 (got %d: %s)" % (code, err))
        check("JUXI_USB_VID: 0x1209 -> 0x1234" in out, "--set reports VID change")
        check("JUXI_USB_PID: 0x0001 -> 0x2000" in out, "--set reports PID change")
        check("4 occurrence(s)" in out, "--set reports all INF occurrences")
        check("no build was run" in out, "--set states that it did not build")

        header_text = _read_text(header)
        inf_text = _read_text(inf)
        check("0x1234U" in header_text, "--set writes the product VID")
        check("0x2000U" in header_text, "--set writes the product PID")
        check(
            "Placeholder 0x1209:0x0001" in header_text,
            "--set preserves header comments",
        )
        check(
            "placeholder VID/PID 1209:0001" in inf_text,
            "--set preserves INF comments",
        )
        check(
            inf_text.count("USB\\VID_1234&PID_2000") == 4,
            "--set updates all four INF hardware IDs",
        )
        check(
            "USB\\VID_1209&PID_0001" not in inf_text,
            "--set leaves no old INF hardware ID",
        )

        state = parse_header(header)
        check(
            (state.product.vid, state.product.pid) == (0x1234, 0x2000),
            "--set product identity parses back",
        )
        check(
            (state.compat.vid, state.compat.pid) == (0x0483, 0x5740),
            "--set leaves the compat VID/PID untouched",
        )
        check(
            state.compat.manufacturer == "WeAct Studio",
            "--set leaves the compat manufacturer untouched",
        )

        code, out, err = _capture(["--check", "--strict"], root)
        check(
            code == 0,
            "--check --strict passes after a clean set (got %d: %s)"
            % (code, err),
        )
        check("[WARN]" not in out, "--check --strict is clean after set")

        code, out, err = _capture(["--show"], root)
        check("0x1234:0x2000" in out, "--show reflects the new product VID/PID")
        check("0x0483:0x5740" in out, "--show still shows the compat VID/PID")

        # --- set: bare values are hexadecimal, not decimal ----------------
        root, header, _ = fresh("bare-hex")
        code, out, err = _capture(["--set", "2000", "2001"], root)
        check(
            code == 0,
            "--set accepts bare hex values (got %d: %s)" % (code, err),
        )
        state = parse_header(header)
        check(
            (state.product.vid, state.product.pid) == (0x2000, 0x2001),
            "--set interprets bare 2000/2001 as 0x2000/0x2001",
        )

        # --- set: reserved PID warning -----------------------------------
        root, _, _ = fresh("reserved-set")
        code, out, err = _capture(["--set", "0x1234", "0x0002"], root)
        check(code == 0, "--set accepts a syntactically valid reserved PID")
        code, out, err = _capture(["--check", "--strict"], root)
        check(
            code == 2,
            "--check --strict rejects a reserved PID (got %d)" % code,
        )
        check("reserved" in out, "--check names the reserved segment")

        # --- set: ST VID warning -----------------------------------------
        root, _, _ = fresh("st-set")
        code, out, err = _capture(["--set", "0x0483", "0x5740"], root)
        check(code == 0, "--set accepts a syntactically valid ST VID")
        code, out, err = _capture(["--check", "--strict"], root)
        check(
            code == 2,
            "--check --strict rejects an ST VID (got %d)" % code,
        )
        check("ST" in out, "--check names the ST VID problem")

        # --- set: invalid values do not modify files ---------------------
        for bad in ("0x10000", "0x0000", "0xzzzz", "65536", ""):
            root, header, inf = fresh("invalid-" + (bad or "empty"))
            before_header = _read_text(header)
            before_inf = _read_text(inf)
            code, out, err = _capture(["--set", bad, "0x2000"], root)
            check(
                code == 1,
                "--set rejects %r with exit 1 (got %d)" % (bad, code),
            )
            check(
                "error:" in err,
                "--set reports %r on stderr" % bad,
            )
            check(
                _read_text(header) == before_header,
                "--set %r leaves the header unchanged" % bad,
            )
            check(
                _read_text(inf) == before_inf,
                "--set %r leaves the INF unchanged" % bad,
            )

        # --- set: rollback when the second write fails -------------------
        root, header, inf = fresh("rollback")
        before_header = _read_text(header)
        before_inf = _read_text(inf)
        real_write = _write_text
        failed = {"done": False}

        def flaky_write(path: Path, text: str) -> None:
            if Path(path) == inf and not failed["done"]:
                failed["done"] = True
                raise OSError("injected write failure")
            real_write(path, text)

        _write_text = flaky_write  # type: ignore[assignment]
        try:
            code, out, err = _capture(["--set", "0x1234", "0x2000"], root)
        finally:
            _write_text = real_write  # type: ignore[assignment]
        check(code == 1, "--set returns 1 when the INF write fails")
        check("rolled back" in err, "--set reports the rollback")
        check(
            _read_text(header) == before_header,
            "--set restores the header after a failed INF write",
        )
        check(
            _read_text(inf) == before_inf,
            "--set leaves the INF unchanged after a failed write",
        )

        # --- set: CRLF preservation --------------------------------------
        root = base / "crlf"
        root.mkdir()
        header = root / HEADER_REL
        inf = root / INF_REL
        header.parent.mkdir(parents=True, exist_ok=True)
        inf.parent.mkdir(parents=True, exist_ok=True)
        _write_text(header, SAMPLE_HEADER.replace("\n", "\r\n"))
        _write_text(inf, SAMPLE_INF.replace("\n", "\r\n"))
        code, out, err = _capture(["--set", "0x1234", "0x2000"], root)
        check(code == 0, "--set works on CRLF files")
        header_text = _read_text(header)
        inf_text = _read_text(inf)
        check(
            header_text.count("\n") == header_text.count("\r\n"),
            "--set preserves header CRLF line endings",
        )
        check(
            inf_text.count("\n") == inf_text.count("\r\n"),
            "--set preserves INF CRLF line endings",
        )

    if failures:
        print("FAIL: %d check(s) failed" % len(failures))
        return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
