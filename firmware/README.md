# USB2CANFD-Module 固件

本目录是参考固件 `reference/WeAct-USB2CANFDV2-SLCAN/` 的可修改副本，作为自研固件的基线。
许可证路线：**GPL-3.0**（2026-11-06 决策，见 `docs/05-许可与合规决策.md`）。

- 上游：WeAct Studio `WeActStudio.USB2CANFDV2.SLCAN_Firmware`
- 上游仓库：<https://github.com/WeActStudio/WeActStudio.USB2CANFDV2.SLCAN_Firmware>
- 快照：`master` 分支，2026-11-06
- 本目录是**独立修改自 WeAct 上游**的衍生作品，修改声明见 `NOTICE`
- 上游原始协议说明保留为 `readme.upstream.md`（原 `readme.md`；macOS 大小写不敏感文件系统无法与 `README.md` 并存，仅改名，内容未改）

## 目录结构

```
firmware/
├── LICENSE              # GPL-3.0 全文（复制自上游）
├── NOTICE               # 上游署名、修改声明、修改列表
├── README.md            # 本文件
├── readme.upstream.md   # 上游原始 readme（SLCAN 协议说明）
├── Source/              # STM32CubeIDE 工程（.project / .cproject / .ioc）
│   ├── App/             # slcan.c/h 等应用层
│   ├── Bsp/             # can.c/h、板级支持
│   ├── Core/            # CubeMX 生成的初始化与中断
│   ├── Drivers/         # STM32G4 HAL + CMSIS
│   ├── Middlewares/     # FreeRTOS、ST USB Device Library
│   ├── USB_Device/      # CDC-ACM 接口
│   └── Debug/           # 上游预编译 WeAct-USB2CANFDV2.hex（仅参考）
├── Doc/                 # 上游波特率计算表
└── Test/                # 上游 Python CDC 吞吐测试脚本
```

## 构建方式

### 方式 A：Makefile / Docker（推荐，Phase 7）

```sh
# 本机有 arm-none-eabi-gcc：
make -C firmware
make -C firmware size

# 本机无工具链但有 Docker：
firmware/scripts/build_arm.sh
```

产物：`firmware/build/firmware.elf/.hex/.map`。

Ubuntu/Debian 必须安装 `gcc-arm-none-eabi` **和**
`libnewlib-arm-none-eabi`（后者提供 C 头文件）；macOS 可
`brew install --cask gcc-arm-embedded`。Dockerfile 与 CI 已包含依赖。

Phase 7 在本机 Docker（Ubuntu 22.04 + arm-none-eabi-gcc 10.3）实际构建成功：

```
RAM:   32040 B / 32768 B  (97.78%)
FLASH: 55580 B / 131072 B (42.40%)
text=55000  data=540  bss=31496
```

`USB_IDENTITY=product` 与 `IWDG=0` 变体也已编译通过。初次链接因新增
复位捕获/设备信息/IWDG 溢出 RAM 296 B，FreeRTOS heap 由 20480 降到
19456 后通过；实机用 `0x8A` 的 heap_free/heap_min 复核。详见
`docs/10-构建与量产配置.md`。

### 方式 B：STM32CubeIDE

工程仍为 **STM32CubeIDE** 工程：

1. STM32CubeIDE → `File` → `Open Projects from File System...`
2. 选择 `firmware/Source` 目录导入工程 `WeAct-USB2CANFDV2`
3. 选择 **Debug** 配置。Phase 6 起 Debug 与 Release 的 `Source/.cproject` 都包含
   `App/`、`Bsp/` 源目录和 include 路径（上游 Release 配置曾缺少这两个目录）
4. `Project` → `Build Project`
5. 产物：`Source/Debug/WeAct-USB2CANFDV2.hex`

> 注意：仓库里预置的 `Source/Debug/WeAct-USB2CANFDV2.hex` 是**上游出货二进制**
> （MD5 `533a426c762c405b310ec3b40da97993`），不是本仓库修改后的固件；首次构建
> 会覆盖它。烧录前请确认构建时间/来源。

工具链使用 STM32CubeIDE 自带的 GNU Arm Embedded Toolchain（`arm-none-eabi-gcc`）。

> 验证状态（Phase 7，2026-11-06）：ARM 目标构建/链接已在 Docker 中实际完成，
> 见上；三个 host ASan/UBSan 测试、Python 工具与两个例程自测全部 PASS。
> **仍未上板**：IWDG 复位时间、复位原因位组合、`.noinit` 保持、0x8A 的
> heap/栈余量、USB 身份枚举、Windows INF 安装均需实机验证。详见
> `docs/10 §6`。

## 主机侧回归测试

完整命令与覆盖范围见仓库根目录的 `tests/README.md`。在**仓库根目录**运行：

```sh
clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -I firmware/Source/App -o /tmp/slcan_bin_test \
  tests/host/slcan_bin_test.c firmware/Source/App/slcan_bin.c
/tmp/slcan_bin_test

clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -I firmware/Source/App -o /tmp/slcan_bulk_test \
  tests/host/slcan_bulk_test.c firmware/Source/App/slcan_bulk.c \
  firmware/Source/App/slcan_bin.c
/tmp/slcan_bulk_test

clang -Wall -Wextra -fsanitize=address,undefined -g -O0 \
  -I firmware/Source/App -o /tmp/slcan_overflow_test \
  tests/host/slcan_overflow_test.c firmware/Source/App/slcan_bin.c
/tmp/slcan_overflow_test
```

## 修改清单（Phase 0–7，2026-11-06）

完整逐文件修改声明见 `NOTICE`，复核结论与遗留风险见
`docs/09-全盘复核报告.md`。摘要：

| 阶段 | 文件 | 修改 |
|---|---|---|
| 0 | `Source/USB_Device/App/usbd_cdc_if.c` | 修复 SLCAN 接收状态机越界（ASCII 超长行、增强模式 0xFE/0xFF 长度回绕） |
| 0 | `Source/Bsp/can.c` | TX FIFO 满不再忙等；TX 完成按位掩码逐帧 ACK；RX 丢帧计数与 `RX_FIFO0_MESSAGE_LOST` |
| 0 | `Source/App/slcan.c` | `O`/`C` 不再预分配 `tx_msg`，避免跨池释放 |
| 1–2 | `Source/App/slcan_bin.c/.h`、`slcan_bulk.c/.h` | 新增二进制批量协议编解码与接收状态机 |
| 1–2 | `Source/Bsp/can.c/.h` | TX 事件驱动、批量模式、硬件时间戳、RX 丢帧统计 |
| 1–2 | `Source/USB_Device/App/usbd_cdc_if.c/.h` | 批量模式进入/退出/分发、半帧超时、`cdc_transmit()` 返回值 |
| 3 | `Source/App/slcan.c`、`can.c/.h` | `can_tx()` 所有权、`can_disable()` 暂停/清队列、自动波特率、过滤器、CRC v2 |
| 4 | `Source/Bsp/can.c/.h`、`usbd_cdc_if.c` | 错误事件 `0x07`、总线统计 `0x08/0x88`、时间同步 `0x09/0x89` |
| 5 | （无固件 .c 改动） | cangaroo 核查、docs/08 协议文档、examples/ |
| 6 | `Source/Bsp/can.c`、`usbd_cdc_if.c`、`slcan.c`、`slcan_bin.c`、`.cproject` | 全盘复核修复：ERROR_PASSIVE 中断、ISR 上下文队列、池块数 16、USB 任务优先级、USB TX 池超时路径、USB RX 端点武装/双重释放、栈静态化、ASCII ID/过滤器范围、Release 工程源目录 |
| 7 | `Makefile`、`Dockerfile`、`scripts/build_arm.sh`、`.github/workflows/ci.yml` | 无 IDE 的 ARM 目标构建闭环；实际链接通过并输出 elf/hex/map |
| 7 | `Source/Bsp/can.c/.h`、`watchdog.c/.h`、`device_info.c/.h`、`main.c`、`FreeRTOSConfig.h`、`STM32G431CBTX_FLASH.ld` | HAL/OS 返回值检查、失败不再死循环、IWDG 5 s、复位原因捕获、0x8A 设备信息、`.noinit`、heap 19456 |
| 7 | `Source/App/slcan_bin.c/.h`、`slcan_bulk.c/.h`、`Source/USB_Device/App/usbd_cdc_if.c/.h`、`slcan.c` | `0x0A/0x8A` 设备信息记录、`0x07 event=14`、`V` 错误后缀、0x8A 分发 |
| 7 | `Source/USB_Device/App/usbd_desc.c/.h`、`USB_DRIVER/juxi_usb2canfd.inf` | USB 身份双模式（compat/product）、UID96 序列号、Windows INF 模板 |

代码注释使用 `[FIX-*]`（Phase 0）与 `[Phase N]`（Phase 1–6）标注。

## GPL-3.0 发布义务（摘要）

发布包含本固件的二进制或产品时：

1. 随附 GPL-3.0 许可证全文与版权声明（`LICENSE`、`NOTICE`）；
2. 提供**完整对应源码**：本目录全部源码、修改、链接脚本与构建说明；发布二进制需能由对应源码复现；
3. 修改过的文件带显著修改说明（本仓库：`NOTICE` + 代码内 `[FIX-*]`/`[Phase N]` 注释）；
4. 面向消费者的产品提供**安装信息**（如何烧录/运行修改版固件），不得用读保护/安全启动把设备锁死；
5. 不得对 GPL 代码附加额外限制（闭源 EULA、专利报复、使用领域限制等）；
6. 保留上游及第三方组件的版权/许可证声明（HAL、CMSIS、FreeRTOS、ST USB Device Library 等）。

完整检查清单与发布流程见 `docs/05-许可与合规决策.md`。
