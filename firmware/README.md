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

### 方式 A：Makefile / Docker（推荐，Phase 10）

```sh
# 本机有 arm-none-eabi-gcc：
make -C firmware                 # product（Juxi，默认）
make -C firmware product         # 同上，显式写法
make -C firmware compat          # compat（WeAct，显式变体）
make -C firmware size            # 默认 product
make -C firmware size-compat     # compat

# 本机无工具链但有 Docker：
firmware/scripts/build_arm.sh                  # product（默认）
USB_IDENTITY=compat firmware/scripts/build_arm.sh
```

产物：

| 身份 | 产物 |
|---|---|
| product（默认） | `firmware/build/firmware.elf/.hex/.map` |
| compat（显式） | `firmware/build-compat/firmware-compat.elf/.hex/.map` |

品牌/版本/USB 身份的唯一事实源是 `Source/App/juxi_brand.h`。Phase 10 起
默认构建是 **product**：Juxi 字符串、pid.codes `0x1209:0x0001` 占位和
纯 UID96；**compat** 是显式变体（`make -C firmware compat`），保留
WeAct 字符串、ST `0x0483:0x5740` 和 `B2` 序列号前缀（cangaroo 兼容）。
**product 的 VID/PID 是占位，量产前必须申请自有 VID/PID 并更新 INF**；
详见 `docs/10 §4.7`。

Ubuntu/Debian 必须安装 `gcc-arm-none-eabi` **和**
`libnewlib-arm-none-eabi`（后者提供 C 头文件）；macOS 可
`brew install --cask gcc-arm-embedded`。Dockerfile 与 CI 已包含依赖。

Phase 10 实测（2026-11-06，Docker Ubuntu 22.04 + arm-none-eabi-gcc 10.3）：
默认 product `text=55672, data=528, bss=31528`，RAM 32056/32768 B
（97.83%），Flash 56240/131072 B（42.91%）；显式 compat
`text=55708, data=532, bss=31528`，RAM 32064/32768 B（97.85%），Flash
56280/131072 B（42.94%）。`strings` 与 `objcopy -O binary` 运行镜像
验证两模式无交叉品牌（product ELF 中 `WeAct` 出现 0 次）。**目标构建
成功不等于实机验证**，实机清单见 `docs/10 §6`。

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
> 会覆盖它。烧录前请确认构建时间/来源。**它不是本仓库的发布产物**，发布
> 一律使用 `build/`（默认 product）或 `build-compat/` 下自己构建的 hex。
>
> Phase 9 起品牌字符串由 `App/juxi_brand.h` 统一选择（Phase 10 起默认
> product），但 `Source/WeAct-USB2CANFDV2.ioc` 仍保留上游的 USB 字符串。
> 若用 CubeMX 重新生成代码，`usbd_desc.h/.c` 可能被覆盖回 WeAct 字符串；
> 重新生成后必须检查并用 `juxi_brand.h` 的宏恢复。CubeIDE 工程名/文件名
> 也保留上游名称，仅作历史兼容，不影响 Makefile 产物。
>
> **Phase 30 起 `.ioc` 已明显落后于源码，不要用它重新生成工程**：
> `.ioc` 中没有 USART1/PA9/PA10、没有双 CDC 复合类（composite
> class、IAD 描述符、CDC2 端点/PMA 分配、`USBD_MAX_NUM_INTERFACES=4`），
> 也没有 Phase 25–30 对 USB core/HAL 的修补。以 CubeMX 覆盖生成会
> 删除/回退这些内容，导致第二个 CDC 消失甚至 USB 无法枚举。**源码树
> 与 Makefile 是唯一权威**；如确需用 CubeMX，只能先在 `.ioc` 中手工
> 补上 USART1 与相应外设配置，再把生成结果与现有源码逐文件比对，
> 不得直接覆盖 `USB_Device/`、`Middlewares/ST/` 或 `Bsp/uart*.c`。

工具链使用 STM32CubeIDE 自带的 GNU Arm Embedded Toolchain（`arm-none-eabi-gcc`）。

> 验证状态（Phase 10，2026-11-06）：默认 product 与显式 compat 均已在
> Docker 中实际链接通过，见上；四个 host ASan/UBSan 测试（ASCII 测试按
> 两身份各跑一次）、Python 工具与两个例程自测全部 PASS，`strings` 与
> `objcopy -O binary` 运行镜像隔离检查通过。
> **仍未上板**：IWDG 复位时间、复位原因位组合、`.noinit` 保持、0x8A 的
> heap/栈余量、USB 身份枚举、Windows INF 安装与 cangaroo 识别均需实机
> 验证。详见 `docs/10 §6`。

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

## 修改清单（Phase 0–10，2026-11-06）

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
| 9 | `Source/App/juxi_brand.h`、`usbd_desc.h/.c`、`slcan.c`、`device_info.h/.c` | 品牌/版本/USB 身份集中化；compat/product 双模式；序列号前缀、V 响应与 0x8A 版本统一 |
| 9 | `Makefile`、`Dockerfile`、`scripts/build_arm.sh`、`.github/workflows/ci.yml` | `make product`/`make compat` 构建变体、两身份产物与 CI 字符串隔离检查 |
| 9 | `docs/10`、`docs/08`、`docs/06`、`docs/07`、根 `README`、`NOTICE`、`tests/`、`examples/`、`tools/` | 产品化文档、两身份测试与示例/工具品牌同步 |
| 10 | `Source/App/juxi_brand.h`、`Makefile`、`Dockerfile`、`scripts/build_arm.sh`、`.github/workflows/ci.yml` | 默认身份切换为 product（Juxi），compat 改为显式变体；产物迁移到 `build/` 与 `build-compat/`；CI 双变体构建 |
| 10 | `docs/10`、`docs/07`、`docs/08`、根 `README`、`firmware/README`、`NOTICE`、`tests/README` | 发布前合规清单 a–e（VID/PID、SLA0044、INF 签名、GPL 源码交付、商标）与默认身份说明 |
| 11–21 | `Makefile`、`Dockerfile`、`scripts/build_arm.sh`、`Source/App/slcan.c`、`Source/Bsp/can.c/.h`、`watchdog.c/.h`、`device_info.c/.h`、`system.c/.h`、`main.c`、`usbd_cdc_if.c`、`FreeRTOSConfig.h` | 品牌集中化、静态 RAM/newlib reent 优化、TX ACK 计数化、栈/malloc 加固、USB 会话边界与 rearm token、S/Y/E/0x82、丢弃计数、按需心跳与复位循环保护 |
| 22 | `Source/App/slcan.c/.h`、`Source/Bsp/can.c/.h`、`device_info.c/.h`、`main.c`、`usbd_cdc_if.c`、`usb_device.c/.h`、`usbd_conf.c`、`tests/host/` | 经典 DLC 9..15 归一化、H1 长度/远程帧校验、解析半帧超时、无池诊断命令、FDCAN HAL 互斥、USB 初始化降级、软复位 streak、慢速行回归 |
| 23 | `Source/Bsp/can.c/.h`、新增 `can_tx_account.c/.h`、`device_info.c`、`main.c`、`watchdog.c/.h`、`error.c`、`slcan.c/.h`、`usbd_cdc_if.c`、`tests/host/` | TX 完成/取消记账改为 ISR 读取 TXBTO/TXBCF 粘滞位差分（per-buffer seen；Phase 24 起改为 per-slot 台账）+ 预提交 TFQPI 记账、静态 HAL 互斥（省 88 B heap）、GPIO 提前初始化与诊断停车、栈溢出 streak、1 s 行超时、H1 每字节计时、会话回 H0、PRIMASK 原子 error_assert、RX 入队失败归还池块 |
| 24–27 | `Source/Bsp/can.c/.h`、`can_tx_account.c/.h`、`Source/USB_Device/App/usbd_cdc_if.c`、ST CDC/core/HAL、`usbd_conf.c`、`tests/host/`、`.github/workflows/ci.yml`、docs | TX 记账改为 per-slot pending 台账 + TXBCR 会话取消 + 50 ms TXBCF 轮询；H1 半帧超时丢弃帧尾并按已知帧头/合法长度重同步（1 s 空闲超时）；修复 CDC 类 OUT wLength 越界、端点地址保留位/越界索引与未实现端点协议；新增 host 回归接入 CI；同步 docs/06/07/08/10/12 |
| 28 | 新增 `Source/Bsp/fault.c/.h`、`system.c/.h`、`stm32g4xx_it.c`、`FreeRTOSConfig.h`、`main.c`、`can.c`、`slcan.c`、`usbd_cdc_if.c`、`usbd_conf.h`、`tests/host/`、docs | NMI/HardFault/MemManage/BusFault/UsageFault 现场记录到 `.noinit`（`g_fault_record`）并按复位环策略复位/停车；`configASSERT` 改为 `vAssertCalled`；启用 CRS（USB SOF 微调 HSI48）；ASCII 行超时后丢弃到 CR（已知 H1 帧头可重同步）；H1 短帧在读取 union 前拒绝；C→O 用出队前 32 位会话代际快照丢弃旧帧；`USBD_MAX_POWER=0xFA`；同步 tests/README、docs/06/08/10/12 与 HIL 11–16 |
| 29 | `Makefile`、`.gitignore`、`can.c`、`main.c`、`usbd_conf.h`、ST `usbd_ctlreq.c`、`tests/host/usbd_epreq_test.c`、CI、docs | 构建变体配置戳记（IWDG/身份切换强制重编）；CAN 时间戳 TSCV/TSW 双读重试；LED tick 回绕安全比较；CDC bInterval=0x10；非法 feature selector 的 SET/CLEAR_FEATURE 回 Request Error；CI 增加 usb_identity self-test 与变体重编检查；同步 NOTICE/docs/README |
| 30 | 新增 `Bsp/uart.c/.h`、`uart_ring.c/.h`、`uart_bridge.c/.h`、`USB_Device/App/usbd_cdc_composite.c/.h`、`usbd_cdc_composite_desc.c/.h`、`usbd_conf.c/h`、`usbd_desc.c`、`usb_device.c`、`watchdog.h`、`system.h`、`main.c`、`tests/host/`、CI、docs | USB↔UART 原始透传：USART1 PA9/PA10 驱动与环，第二个 CDC ACM（复合 IAD，设备类 0xEF/0x02/0x01，141 B 配置描述符，CDC2 端点 0x84/0x02/0x83/PMA），桥接任务与 WD_TASK_UART，行编码→USART1 波特率，host 测试与文档 |

代码注释使用 `[FIX-*]`（Phase 0）与 `[Phase N]`（Phase 1–30）标注。

## GPL-3.0 发布义务（摘要）

发布包含本固件的二进制或产品时：

1. 随附 GPL-3.0 许可证全文与版权声明（`LICENSE`、`NOTICE`）；
2. 提供**完整对应源码**：本目录全部源码、修改、链接脚本与构建说明；发布二进制需能由对应源码复现；
3. 修改过的文件带显著修改说明（本仓库：`NOTICE` + 代码内 `[FIX-*]`/`[Phase N]` 注释）；
4. 面向消费者的产品提供**安装信息**（如何烧录/运行修改版固件），不得用读保护/安全启动把设备锁死；
5. 不得对 GPL 代码附加额外限制（闭源 EULA、专利报复、使用领域限制等）；
6. 保留上游及第三方组件的版权/许可证声明（HAL、CMSIS、FreeRTOS、ST USB Device Library 等）。

完整检查清单与发布流程见 `docs/05-许可与合规决策.md`。
