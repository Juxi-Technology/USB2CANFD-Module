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

工程为 **STM32CubeIDE** 工程，没有 Makefile。

1. STM32CubeIDE → `File` → `Open Projects from File System...`
2. 选择 `firmware/Source` 目录导入工程 `WeAct-USB2CANFDV2`
3. 选择 **Debug** 配置（`Source/.cproject` 的 Debug 配置包含 `App/`、`Bsp/` 源目录；Release 配置缺少这两个目录）
4. `Project` → `Build Project`
5. 产物：`Source/Debug/WeAct-USB2CANFDV2.hex`

工具链使用 STM32CubeIDE 自带的 GNU Arm Embedded Toolchain（`arm-none-eabi-gcc`）。

> Phase 0 验证状态：开发机（macOS）未安装 arm-none-eabi-gcc / STM32CubeIDE（`brew install --cask gcc-arm-embedded` 尝试因下载速度约 100 KB/s、需数小时而中止），**未做目标编译/链接**。已完成的验证：主机侧解析器 ASan/UBSan 回归测试（见下），以及 `clang --target=arm-none-eabi -fsyntax-only`（配合工程头文件与临时 libc 头文件桩）对三个改动 C 文件的语法/类型检查，exit 0。首次目标构建必须在 CubeIDE 中完成并确认无警告。

## 主机侧回归测试

`tests/host/slcan_overflow_test.c` 复刻 `Source/USB_Device/App/usbd_cdc_if.c` 中 `usbrxTask` 的解析状态机，覆盖短有效行、ASCII 超长行、增强模式非法长度（0xFE/0xFF）与 100000 次随机 fuzz：

```sh
clang -fsanitize=address,undefined -g -O0 \
  -o /tmp/slcan_overflow_test tests/host/slcan_overflow_test.c
/tmp/slcan_overflow_test
```

测试通过时退出码为 0，输出 `PASS`。

## 修改清单（Phase 0，2026-11-06）

| 文件 | 修改 |
|---|---|
| `Source/USB_Device/App/usbd_cdc_if.c` | 修复 SLCAN 接收状态机越界：`PARSE_SLCAN` 写前检查并整行丢弃；`PARSE_RAW_LENGTH` 用 `uint16_t` 计算并校验长度；`PARSE_RAW` 写前检查容量 |
| `Source/Bsp/can.c` | TX FIFO 满 requeue 后 `osDelay(1)`；TX 完成回调按位掩码逐帧 ACK；RX 丢帧计数与 `RX_FIFO0_MESSAGE_LOST` 中断 |
| `Source/App/slcan.c` | `O`/`C` 不再预分配 `tx_msg`，避免内存池重建后跨池释放 |
| `readme.md` → `readme.upstream.md` | 仅重命名，内容未改 |
| `README.md` / `NOTICE` / `LICENSE` | 新增（`LICENSE` 复制自上游） |

所有修改点在代码中以 `// [FIX-*]` 注释标注。

## GPL-3.0 发布义务（摘要）

发布包含本固件的二进制或产品时：

1. 随附 GPL-3.0 许可证全文与版权声明（`LICENSE`、`NOTICE`）；
2. 提供**完整对应源码**：本目录全部源码、修改、链接脚本与构建说明；发布二进制需能由对应源码复现；
3. 修改过的文件带显著修改说明（本仓库：`NOTICE` + 代码内 `[FIX-*]` 注释）；
4. 面向消费者的产品提供**安装信息**（如何烧录/运行修改版固件），不得用读保护/安全启动把设备锁死；
5. 不得对 GPL 代码附加额外限制（闭源 EULA、专利报复、使用领域限制等）；
6. 保留上游及第三方组件的版权/许可证声明（HAL、CMSIS、FreeRTOS、ST USB Device Library 等）。

完整检查清单与发布流程见 `docs/05-许可与合规决策.md`。
