# Candlelight 2.5 gs_usb 固件（可选替代固件）

本目录用于从固定上游提交构建 **Candlelight 2.5**（gs_usb）预编译 HEX，目标板为上游的 `WeActStudio` 配置。该配置的引脚、LED 极性和 16 MHz HSE 与本项目 USB2CANFD 板一致，因此**不需要修改上游源码**。

> 这是**独立替代固件**：刷入后会覆盖本仓库的主固件（Juxi SLCAN + 二进制协议 + 双 CDC + UART 透传），不提供任何 Juxi 协议或 UART 透传功能。需要主固件时重新刷 `firmware/build/firmware.hex`。

## 上游与许可

- 上游仓库：<https://github.com/WeActStudio/CANable-2.5-firmware-Slcan-and-Candlelight>
- 固定提交：`9a2121d2feca6d1fcec6f30312df9491b23b1204`（`main`，2026-04-24）；归档 `archive/<commit>.tar.gz` 大小 7,635,905 B，sha256 `9808ddc08e3de15355fbe8d1d39269749bda22b729e3e01d83c7780f547eee30`
- 上游源文件头声明：The MIT License，Copyright (c) 2025 ElmueSoft / Nakanishi Kiyomaro / Normadotcom / Hubert Denkmair；本目录 `LICENSE` 保留 MIT 全文与版权声明。
- 上游仓库没有根目录 `LICENSE` 文件；这里按各源文件头部的 MIT 声明处理。上游源码不复制进本仓库，构建脚本按固定提交下载并校验 SHA-256。

## 板卡兼容性

上游 `Source/settings.h` 的 `WeActStudio` 配置：

| 信号 | 引脚 | 本项目板 |
|---|---|---|
| LED_TX | PA1 | 一致（低有效） |
| LED_RX | PA0 | 一致（低有效） |
| LED_RDY | PA2 | 一致（低有效） |
| CAN_RX_EN | PB7 | 一致 |
| FDCAN1_RX / TX | PB8 / PB9 | 一致 |
| HSE | 16 MHz | 一致 |

CAN 侧使用 CA-IS2062A（最高 5 Mbps 数据段），与上游目标板的收发器电气兼容；OUT 排针、R9/R10/R11/R12 装配不影响 gs_usb。上游固件启动时只设置 BOR 选项字节，不会禁用 BOOT0 引脚；仍可用 SWD 或按住 BOOT0 进入 ST 系统 Bootloader 烧录。

## 预编译 HEX

已跟踪的预编译文件：

- [`dist/STM32G431_Candlelight2.5_WeActStudio_0x260416.hex`](dist/STM32G431_Candlelight2.5_WeActStudio_0x260416.hex)
- 大小：105,443 B；sha256：`6143cd6f3650d66c1ce9b9887f2b153f00f3cbdb894170ddd14165dd196e3175`
- 构建环境：Ubuntu 22.04 `gcc-arm-none-eabi` 15:10.3-2021.07-4（10.3.1）、`libnewlib-arm-none-eabi` 3.3.0-1.3、GNU Make 4.3；编译选项来自上游 `GCC_Rules.mk`（`-O3`）
- 段占用：`text 36,908 B`、`data 552 B`、`bss 18,312 B`（RAM 18,864 / 32,768 B）
- USB 身份：VID/PID `0x1D50:0x606F`（Candlelight/gs_usb，pid.codes 公共 VID）；产品字符串 `CANable 2.5 Candlelight`，制造商 `ElmueSoft (netcult.ch/elmue)`，接口字符串含 `WeActStudio`；版本 `0x260416`，带 DFU 接口

与上游仓库自带的 `STM32G431_Candlelight2.5_WeActStudio_0x260416.hex`（102,065 B，sha256 `f358d25e122a9afe4896e68a84aad5d5de18c6353eac21200e6fa756bfb88486`）相比，大小和哈希不同，原因是编译器/构建环境不同；两者使用同一份上游源码和同一目标配置。

**实机验证（2026-12-28）**：把 `dist/` 里的 HEX 用 `arm-none-eabi-objcopy -I ihex -O binary` 转成 37,500 B 原始 bin，经 BOOT0 + ST 系统 DFU 烧录到 Juxi USB2CANFD 板并回读逐字节一致；正常上电枚举为 `1d50:606f`（`bcdDevice 26.04`），Windows 识别 `CAN FD Interface`（接口 0）与 `Firmware Update Interface`（DFU Runtime，接口 1），PnP 状态正常。**Linux 数据通路（Ubuntu 22.04，kernel 6.8.0-136-generic，`gs_usb` → `can0`）已验证**：经典 CAN 500 kbps 标准/扩展帧双向字节一致；CAN FD 500 kbps 标称 / 2 Mbps 数据段 64 字节 BRS 帧双向字节一致（另一侧为运行 product 主固件的 Juxi USB2CANFD 板）。FD 配置需在接口 down 状态执行 `ip link set can0 type can bitrate 500000 dbitrate 2000000 fd on` 再 up；本机从经典模式直接 `ip link set can0 down` 曾卡顿并出现 `gs_usb_rx_offload` 内核 WARNING，重载 `gs_usb` 后重新配置即正常。测试后板子已恢复 product 主固件（`V` 无错误寄存器）。

## 重新构建

需要 `arm-none-eabi-gcc`、`libnewlib-arm-none-eabi`、`make`、`tar`、`sha256sum`（或 `shasum`），以及联网下载上游 tarball（或用 `CANDLELIGHT_TARBALL` 指向已有归档）。

Ubuntu/Debian/WSL：

```sh
sudo apt-get update
sudo apt-get install -y gcc-arm-none-eabi libnewlib-arm-none-eabi make curl
firmware/candlelight/build_candlelight.sh
# 产物：firmware/candlelight/out/STM32G431_Candlelight2.5_WeActStudio_0x260416.hex
```

其他写法：

```sh
# 指定输出目录（例如手工刷新本目录 dist/ 里的预编译文件）
firmware/candlelight/build_candlelight.sh --out firmware/candlelight/dist

# 使用本地已下载的固定提交归档（仍然校验 SHA-256）
firmware/candlelight/build_candlelight.sh --tarball /path/to/archive.tar.gz

# 使用本地安装的 arm-none-eabi 工具链（示例路径）
CROSS_COMPILE=/path/to/arm-none-eabi/bin/arm-none-eabi- firmware/candlelight/build_candlelight.sh
```

工作目录默认是 `firmware/candlelight/.work/`（已忽略，不入库），每次构建重新解压并按上游 Makefile 编译；输出默认在 `firmware/candlelight/out/`（同样忽略）。

## 烧录与使用

- 烧录方式与主固件相同：SWD 烧录 `...hex`，或按住 BOOT0 进入 ST 系统 Bootloader 用 USB DFU 烧录；也可以使用上游文档提到的固件更新工具（本仓库不分发第三方工具，见 [`docs/15`](../../docs/15-硬件资料-参数接线与协议速查.md)）。
- Windows + `dfu-util 0.11` 实测：它没有正确解析本 HEX（把 ASCII HEX 文本写进了 Flash）。先用 `arm-none-eabi-objcopy -I ihex -O binary firmware/candlelight/dist/STM32G431_Candlelight2.5_WeActStudio_0x260416.hex candlelight.bin` 转成原始 bin（37,500 B），再 `dfu-util -d 0483:df11 -a 0 -s 0x08000000 -D candlelight.bin`（不要带 `:leave`），烧完拔插 USB 重新上电；详见 [`docs/10 §1.4`](../../docs/10-构建与量产配置.md)。
- Linux 下枚举为 `gs_usb`（`1d50:606f`），SocketCAN 设备通常是 `can0`；Windows 需要 Zadig/WinUSB 或上游工具自带的驱动，本项目不提供该固件的 INF。
- 使用 `gs_usb` 时 CAN 位时序与主固件无关，由 gs_usb 主机工具配置；CAN 收发器最高 5 Mbps 数据段不变。
- 上游协议、DFU 命令和更新工具说明：<https://netcult.ch/elmue/CANable%20Firmware%20Update>
