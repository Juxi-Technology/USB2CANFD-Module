# USB2CANFD-Module

**Isolated USB-to-CAN-FD analyzer** · STM32G431 + CA-IS2062A · dual CDC (SLCAN + USB-UART) · GPL-3.0

**English** | [简体中文](README.zh-CN.md)

> **In development**: the firmware is at Phase 31, and the host tests plus the
> product/compat/IWDG=0 ARM builds pass. Hardware HIL on two boards covers
> SLCAN, binary bulk mode, throughput, USB-UART passthrough and optional
> XON/XOFF flow control, UART statistics (`0x0B/0x8B`, `0x0C/0x8C`), CAN
> fault injection, and runtime checks of the compat and IWDG=0 builds;
> USB SET_FEATURE/CLEAR_FEATURE(ENDPOINT_HALT) and suspend/resume were
> tested on a Linux host; the Candlelight 2.5 image was flashed, enumerated,
> and its `gs_usb` CAN data path (classic + CAN FD) was tested on Linux.
> **M1 listen-only receive with a third node, short-circuit/power-loss
> fault injection, low-baud accuracy, a 72-hour soak, and invalid-endpoint
> request-error checks (blocked by VMware USB passthrough) are still open;
> not ready for production or shipment.** The schematic is complete; the
> schematic PDF, 3D board PDF, and Apache-2.0 hardware license are tracked
> in `hardware/`, while editable EDA sources are not yet tracked.

USB2CANFD-Module (product name **Juxi USB2CANFD**) is a custom-designed USB-to-CAN-FD module for embedded development, automotive test benches, and industrial field debugging. A single USB Full-Speed interface exposes two CDC-ACM serial ports:

- **SLCAN port**: Lawicel SLCAN ASCII commands and cangaroo's classic/FD usage, plus a binary bulk protocol with CRC, timestamps, error events, bus statistics, and time synchronization.
- **USB-UART port**: raw byte passthrough of USART1 (PA9/PA10, 3.3 V TTL), independent of the CAN controller. Useful for debugging an external MCU, a sensor, or a serial console.

The CAN side uses a CA-IS2062A isolated CAN FD transceiver (integrated isolated DC-DC, 2.5 kVRMS); the board is USB bus-powered (500 mA declared). Windows, Linux, and macOS use the built-in CDC drivers; no kernel extension is required.

## Features

- **CAN FD**: classic CAN and CAN FD, up to 1 Mbps nominal and 5 Mbps data phase; 3 hardware TX buffers and 3 RX FIFO0 elements, interrupt-driven.
- **SLCAN compatible**: ASCII commands (`V/O/C/S/Y/M/H/t/T/r/R/d/D/b/B`, etc.) and `0x80 + cmd` enhanced frames; the stock cangaroo recognizes the explicit compat build.
- **Binary bulk protocol**: v1/v2 wire format with CRC-16/CCITT-FALSE; bulk TX, RX reports, TX-done, error events, bus statistics, time sync, automatic bitrate detection, and standard/extended filters.
- **Two CDC ports at once**: SLCAN and USB-UART are independent. `SET_LINE_CODING` on the second port actually changes USART1's baud rate (PRESC+BRR, the divider reaches about 10 baud; 8N1 only; 115200/230400/921600 are hardware-validated, accuracy below about 50 baud is not). USART1 uses an 8-byte hardware RX FIFO. Optional XON/XOFF flow control (`0x0C/0x8C`, off by default; no RTS/CTS) and UART statistics (`0x0B/0x8B`) are available over the binary bulk protocol.
- **Reliability**: IWDG, reset-cause capture, CPU fault/assert records, reset-loop protection and diagnostic parking, USB session generation, RX/TX backpressure, and UART drop/error counters exposed through `0x8B`.
- **Host tools**: `tools/juxi_canfd.py` supports bulk transfers, autobaud, filters, trigger recording, replay, and live/JSON output; two standard-library-only Python examples and a portable C99 ASCII parser.

## Hardware

| Item | Specification |
|---|---|
| MCU | STM32G431CBT6 (LQFP48, 128 KB flash / 32 KB RAM, Cortex-M4F) |
| Clocks | HSE 16 MHz → SYSCLK 120 MHz; FDCAN 60 MHz; USB 48 MHz (HSI48 + CRS) |
| CAN transceiver | CA-IS2062A isolated CAN FD (2.5 kVRMS, integrated isolated DC-DC) |
| USB | USB 2.0 Full-Speed (12 Mbps), bus-powered, `bMaxPower = 500 mA` |
| CAN | FDCAN1 on PB8/PB9; classic CAN / CAN FD |
| UART passthrough | USART1 PA9 (TX) / PA10 (RX), 3.3 V TTL, OUT header |
| Debug/upgrade | SWD (PA13/PA14); BOOT0 button + ST system bootloader |
| LEDs | LEDRDY / LEDRX / LEDTX |

> **OUT header (CN1)**: pin 1 = `OUT_TXD`, pin 2 = `OUT_RXD`, pins 3/4/5 = `GND`. There is **no 3.3 V output**; an external serial device must be powered separately. To use the USB-UART passthrough, fit R11/R12 and remove R9/R10; the default R9/R10 configuration connects the OUT header to the CAN transceiver's digital side. See [`docs/08 §1.1`](docs/08-串口协议解析与例程.md) (Chinese).

Hardware files: [`hardware/FMF_USB2CANFDV2_2D.pdf`](hardware/FMF_USB2CANFDV2_2D.pdf) (schematic), [`hardware/FMF_USB2CANFDV2_3D.pdf`](hardware/FMF_USB2CANFDV2_3D.pdf) (3D board), and [`hardware/LICENSE`](hardware/LICENSE) (Apache-2.0). For the full parameter tables, pinouts, wiring diagrams, and protocol quick reference, see [`docs/15`](docs/15-硬件资料-参数接线与协议速查.md) (Chinese).

## Quick start

### Build the firmware

Requires `arm-none-eabi-gcc` (Makefile) or Docker (`firmware/scripts/build_arm.sh` falls back automatically):

```bash
make -C firmware                  # product identity (Juxi); artifacts in firmware/build/firmware.elf/.hex
make -C firmware compat           # WeAct/cangaroo-compatible identity; artifacts in firmware/build-compat/
make -C firmware IWDG=0           # disable the IWDG (debugging); pass BUILD_DIR=build-iwdg0 to keep build/ intact
firmware/scripts/build_arm.sh     # Docker build when no local toolchain is installed
```

The Windows INF template is in [`firmware/USB_DRIVER/`](firmware/USB_DRIVER) and is unsigned by default. Install, signing, and driver-upgrade notes are in [`docs/11 §6`](docs/11-VID-PID申请与产品化操作手册.md) (Chinese).

### Flash

The firmware has no in-application DFU (`X` always returns BEL). Flash `firmware/build/firmware.hex` over SWD, or hold BOOT0 to enter the ST system bootloader (USB DFU). With Windows `dfu-util 0.11`, download without `:leave` and power-cycle (unplug/replug USB) afterwards; convert the Candlelight `.hex` to a raw binary with `arm-none-eabi-objcopy -I ihex -O binary` before flashing it (details in [`docs/10 §1.4`](docs/10-构建与量产配置.md), Chinese). Check the R11/R12 and R9/R10 assembly before flashing, since it determines how the OUT header is wired.

### Connect to a host

| OS | Port |
|---|---|
| Linux | `/dev/ttyACM0`, `/dev/ttyACM1` (distinguish by `ID_USB_INTERFACE_NUM=00/02`; numbering is not stable) |
| macOS | `/dev/cu.usbmodem*` (two ports, no `ttyACM*`) |
| Windows | Two COM ports; without the INF both appear as "USB Serial Device (COMx)"; distinguish by `&MI_00`/`&MI_02` |

The SLCAN port is interface 0 (`&MI_00`); the UART passthrough port is interface 2 (`&MI_02`). Open the SLCAN port with cangaroo, `juxi_canfd.py`, or any serial terminal:

```bash
python3 -I tools/juxi_canfd.py --port /dev/ttyACM0 --device-info
python3 examples/python/slcan_ascii_min.py --port /dev/ttyACM0 --open --bitrate 6 --listen 1 --hex
```

The `--port` examples require `pyserial`; install it in a virtualenv or the system Python. The `--self-test` modes use only the standard library. `python3 -I` ignores user-site packages, so `pip install --user` alone will not be visible.

Use the UART passthrough port as an ordinary serial port (115200 8N1 by default; changing the baud rate changes USART1). Field-by-field protocol details, timing, and more examples are in [`docs/08`](docs/08-串口协议解析与例程.md) (Chinese).

## Protocols and tools

- **ASCII SLCAN + H1 enhanced frames**: [`docs/08`](docs/08-串口协议解析与例程.md) (Chinese)
- **Binary bulk protocol v1/v2**: [`docs/06`](docs/06-二进制批量模式与时间戳.md) (Chinese)
- **cangaroo compatibility review**: [`docs/07`](docs/07-cangaroo兼容性与错误帧上报.md) (Chinese)
- **Host tools**: [`tools/juxi_canfd.py`](tools/juxi_canfd.py), [`examples/python/`](examples/python), [`examples/c/`](examples/c)
- **Windows driver and VID/PID**: [`docs/10 §4.5`](docs/10-构建与量产配置.md), [`docs/11`](docs/11-VID-PID申请与产品化操作手册.md) (Chinese)

## Repository layout

```
firmware/       STM32G431 firmware (App / Bsp / Core / Drivers / Middlewares / USB_Device), Makefile, Docker, INF
docs/           protocol, build, production, VID/PID, memory, review, and hardware reference documents (01–15, Chinese)
tools/          binary-protocol host tool and USB identity checker
examples/       Python / C examples
tests/host/     host ASan/UBSan logic tests
tests/hil/      two-board hardware-in-the-loop script (juxi_hil.py)
hardware/       board schematic PDF and 3D board PDF (Apache-2.0; editable EDA sources not yet tracked)
```

## Status and limitations

| Item | Status |
|---|---|
| Firmware | Phase 31; host tests, Python/C self-tests, and ARM builds pass; product, compat, and IWDG=0 variants runtime-checked on two hardware boards; HIL script in `tests/hil/` |
| Hardware | Schematic complete (2026-11-13); schematic PDF, 3D board PDF, and Apache-2.0 license tracked; editable EDA sources not tracked |
| Host tools | Available (Python standard library / C99) |
| Production | Not ready: placeholder VID/PID, unsigned INF, SLA0044 pending legal review |

- **Validated on hardware (two boards, 2026-12-28)**: dual CDC enumeration (`1209:0001`, two COM ports); all SLCAN ASCII commands and modes (S0–S7 / Y2–Y5 / custom S and Y, 64-byte FD frames, remote frames, H1 enhanced mode, f/F filters, slow input and line timeout, C→O); all `juxi_canfd.py` binary bulk features (bulk TX/RX, autobaud, filters, trigger recording, CSV/ASC record and replay, time sync, JSON/live output, examples, `0x0B/0x8B` UART stats, `0x0C/0x8C` flow config); throughput (1000 × 64-byte FD+BRS frames at 1 Mbps/5 Mbps, about 3,500 frames/s end-to-end, zero drops); USB-UART passthrough (byte-exact both directions, 115200/230400/921600, 921600 sustained 64 KiB each way with zero UART errors, full-duplex and concurrent CAN traffic); optional XON/XOFF flow control (64 KiB backpressured transfer intact, zero drops/errors, `0x11/0x13` pass as data when disabled); CAN error events, error-passive reporting, and fault injection (listen-only no-ACK → TEC 128 error-passive, 500k/250k mismatch → bus-off and auto-recovery, corrupt bulk records return `0x84` without reboot); compat (`0483:5740`, `WeAct Studio V1.0.0.0`, `B2` serial prefix) and IWDG=0 builds (`0x8A iwdg_enabled=false`) runtime-checked; Candlelight 2.5 raw binary flashed, enumerated as `1d50:606f` with CAN FD and DFU runtime interfaces, and its `gs_usb` CAN data path verified on Linux (classic 500 kbps standard/extended and CAN FD 500 kbps/2 Mbps 64-byte BRS, both directions byte-exact); USB `SET_FEATURE`/`CLEAR_FEATURE(ENDPOINT_HALT)` on endpoints `0x81/0x01/0x84/0x02` and bus suspend/resume via Linux raw usbfs (halt reported by GET_STATUS and held under background traffic, EPIPE on halted bulk transfers, CLEAR recovery byte-exact, 64-byte response + ZLP, 200 B queued while suspended and delivered intact, 512 B overflow delivering 257 B + `rx_drop +255`); 5-minute mixed-frame soak (4204/4204).
- **Not yet validated**: invalid-endpoint-address and `wValue≠ENDPOINT_HALT` request-error cases on hardware (host regressions pass; VMware USB passthrough crashes on unknown-endpoint `CLEAR_FEATURE`, needs a physical Linux host); M1 listen-only receive with a third node; short-circuit and power-loss fault injection; a 72-hour soak; low-baud accuracy; the `bridge_defer` ready-to-write race (counter stayed 0 while byte retention was verified). Do not treat this as production-ready.
- **Measured throughput**: binary bulk replay of 1000 × 64-byte FD+BRS frames (1 Mbps/5 Mbps) ran at about 3,500 frames/s end-to-end (about 225 kB/s payload) with all 1000 frames accounted on both devices and zero drops. The USB FS estimate for 64-byte frames is about 7,000 frames/s; more than 10k frames/s needs USB HS.
- **UART flow control is optional software XON/XOFF**: off by default; `0x0C/0x8C` enables XON/XOFF (`0x13` sent when the 256-byte RX ring has ≤128 bytes free, `0x11` when ≥64 bytes free; incoming `0x13` pauses TX, `0x11` resumes). No RTS/CTS. When enabled, `0x11/0x13` are consumed by flow control and are not passed as data. With flow disabled or an external device that ignores XON/XOFF, a host that stops reading still overflows the 256-byte RX ring; drops are exposed via `0x8B`.
- **Placeholder identity**: product uses pid.codes `0x1209:0x0001` (reserved range, not for production); compat uses ST's `0x0483:0x5740` and is for compatibility testing only.

## Roadmap

1. Finish the remaining HIL items (invalid-endpoint request-error checks on a physical Linux host, M1 receive with a third node, short-circuit/power-loss fault injection, low-baud accuracy) and a 72-hour soak, following [`tests/README §10`](tests/README.md).
2. Publish editable hardware design sources and BOM (the schematic PDF and 3D board PDF are already tracked).
3. Obtain a real VID/PID, update and sign the Windows INF, and complete the SLA0044/GPL-3.0 legal review.
4. High-throughput testing; evaluate whether a USB HS design is needed.

## Documentation

Most design documents are currently written in Chinese.

| Document | Content |
|---|---|
| [`docs/01`](docs/01-参考项目分析.md) | Reference project analysis |
| [`docs/02`](docs/02-产品定位与需求草案.md) / [`docs/03`](docs/03-待确认问题.md) | Product positioning, candidate specs, open questions |
| [`docs/04`](docs/04-固件优化分析.md) | Firmware optimization and defect analysis |
| [`docs/05`](docs/05-许可与合规决策.md) | GPL-3.0 licensing and compliance |
| [`docs/06`](docs/06-二进制批量模式与时间戳.md) | Binary bulk mode and timestamps |
| [`docs/07`](docs/07-cangaroo兼容性与错误帧上报.md) | cangaroo compatibility |
| [`docs/08`](docs/08-串口协议解析与例程.md) | Serial protocol reference and examples |
| [`docs/09`](docs/09-全盘复核报告.md) | Full review report |
| [`docs/10`](docs/10-构建与量产配置.md) | Build, IWDG, device info, USB identity/INF/compliance |
| [`docs/11`](docs/11-VID-PID申请与产品化操作手册.md) | VID/PID and productization handbook |
| [`docs/12`](docs/12-内存占用优化.md) | Memory/stack audit |
| [`docs/13`](docs/13-全盘评估-Phase14.md) | Phase 14 assessment |
| [`docs/15`](docs/15-硬件资料-参数接线与协议速查.md) | Hardware reference: parameters, pinouts, wiring, and protocol quick reference |
| [`tests/README.md`](tests/README.md) | Host tests, HIL checklist, and `tests/hil/juxi_hil.py` usage |

## License

This project is based on WeAct Studio's `WeActStudio.USB2CANFDV2.SLCAN_Firmware` (GPL-3.0); the firmware is released under **GPL-3.0**, and complete corresponding source is provided with any binary. The schematic PDF, 3D board PDF, and hardware documentation under `hardware/` are released under **Apache-2.0**; see [`hardware/LICENSE`](hardware/LICENSE). Third-party notices (STM32G4 HAL, CMSIS, FreeRTOS, ST USB Device Library) are in [`firmware/NOTICE`](firmware/NOTICE). The ST USB Device Library is under SLA0044; its GPL-3.0 compatibility must be confirmed before release (see [`docs/10 §4.7`](docs/10-构建与量产配置.md), Chinese). The tracked file `firmware/Source/Debug/WeAct-USB2CANFDV2.hex` is an upstream reference binary, not built from this repository's source and not a release artifact.

---

**Not a production product**: this repository contains firmware and hardware design material under development. The product build has passed two-board hardware HIL including UART flow control, statistics, CAN fault injection, and compat/IWDG=0 runtime checks, but the remaining HIL items and long soaks are not complete. Do not use it in safety-critical or production systems.
