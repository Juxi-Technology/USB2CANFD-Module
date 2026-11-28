# 11 VID/PID 申请与产品化操作手册

> 面向执行的手册：从 pid.codes 申请、替换固件/INF 身份、重建验证，到
> Windows 驱动签名、GPL 源码交付与法务确认。
>
> 核对日期：2026-11-06。pid.codes 的规则、USB-IF 的收费/会员制度、微软的
> 驱动签名要求都可能变化；执行前以对应官网当前页面为准。本文不写未经核实
> 的金额或审核期限。
>
> 事实标记沿用项目惯例：`[KNOWN]` 训练知识；`[COMMON]` 领域常识；
> `[INFERRED]` 基于本仓库现状的推断；`[TODO]` 待项目负责人决策；
> `[官网]` 2026-11-06 从 pid.codes howto 页面取得的事实（等价于
> `[KNOWN]` + 该来源）。
>
> 本文是工程操作手册，不构成法律意见。第 8 节的法务项必须由有资质的人员
> 确认。

---

## 0. 结论先行

1. **当前默认 product 身份不能发布。** `0x1209:0x0001` 是 pid.codes 的
   开发占位，且 `0x0001` 位于 pid.codes 保留的 `0xxx` 段；
   `docs/11` 的结论与 pid.codes 规则一致：该号**明确不可用**。`[官网]`
2. **当前 compat 身份也不能发布。** `0x0483:0x5740` 是 ST 的 VID/PID，
   `WeAct Studio` 是第三方商标；compat 只用于本地 cangaroo 兼容与回归。`[KNOWN]`
3. **本仓库已推送到 GitHub 私有仓库，但尚未公开，不能视为“已公开源码
   仓库”。** 当前 remote 是 `Juxi-Technology/USB2CANFD-Module`（private）；
   公开仓库是 pid.codes 的前置条件之一。先决定发布方式，再申请。
   `[COMPUTED，2026-11-28]`
4. **硬件原理图已完成，但设计文件未入库。** `hardware/` 目前只有
   `.gitkeep`；原理图 `FMF_USB2CANFDV2.SchDoc`（2026-11-13）已完成。
   pid.codes 要求可修改的 PCB 设计文件和/或带 USB 接口设备的源码，并在
   软硬件都存在时分别使用 OSS/OSHW 许可证。硬件源文件与 OSHW 许可证
   仍是缺口。`[KNOWN，仓库现状；`[官网]`]`
5. **发布前的硬门槛**是：VID/PID 已获批（pid.codes 或 USB-IF）→
   头文件/INF 同步 → product 重建 → Windows/Linux/macOS 枚举与协议验证 →
   INF 正式签名 → GPL 源码交付 → SLA0044/商标/CE/FCC 法务闭环。任何一项
   未完成，不要对外发货。
6. **一致性工具**：`tools/usb_identity.py` 可以在不构建的前提下检查并替换
   `juxi_brand.h` + INF 的 product VID/PID；`--check --strict` 当前会因占位
   返回非零，正是发布 CI 应该拦住的失败。用法见附录 A。

---

## 1. 为什么必须申请

### 1.1 三种身份必须分清

| 身份 | VID:PID | 字符串/序列号 | 用途 | 能否对外销售 |
|---|---|---|---|---|
| product（默认构建） | `0x1209:0x0001`（pid.codes 占位） | `Juxi` / `Juxi USB2CANFD`；纯 UID96 | 当前默认构建、内部测试 | **否** |
| compat（显式变体） | `0x0483:0x5740`（ST） | `WeAct Studio` / `USB2CANV2 ComPort`；`B2`+UID96 | cangaroo 兼容、回归对比 | **否** |
| 目标 product | 已获批的 VID/PID（pid.codes `0x1209`+PID，或 USB-IF 自有 VID） | `Juxi` / `Juxi USB2CANFD`；纯 UID96 | 对外产品 | 完成本手册后可以 |

表中 product/compat 的现状来自 `firmware/Source/App/juxi_brand.h` 与
`docs/10 §4.1`。`[KNOWN]`

### 1.2 ST 的 `0x0483:0x5740` 不能用于销售

- `0x0483` 是 STMicroelectronics 的 Vendor ID；`0x5740` 是 ST 的 Virtual
  COM Port PID。**非 ST 产品不得使用**，否则违反 USB-IF 的 VID 分配规则，
  可能带来认证、驱动冲突与法律风险。`[KNOWN，HIGH]`
- 即使 GPL-3.0 允许你修改和分发固件代码，**许可证不授予 VID/PID**；
  VID/PID 与商标是独立于 GPL 的事项。`[KNOWN]`
- compat 构建保留 ST VID/PID 与 `WeAct Studio` 字符串，仅用于开发、
  cangaroo 兼容与回归对比；不得进入对外产品包。`[KNOWN，docs/10 §4.3]`

### 1.3 pid.codes 的 `0x1209:0x0001` 只是占位

- `0x1209` 是 pid.codes 的共享 VID，面向开源硬件/固件项目；它不是
  USB-IF 分配给你自己的 Vendor ID。`[官网]`
- pid.codes 明确保留 `0xxx` 与 `1xxx` 号段；`0x0001` 位于 `0xxx` 保留段，
  **不能作为 pid.codes 分配使用**。`[官网]`
- 共享 PID 不能作为正式产品身份：它不证明设备归属，可能与其它项目冲突，
  也无法支撑正式的驱动签名与售后识别。`[KNOWN/COMMON]`
- 注意：pid.codes 的资格、商业使用边界与 URL 结构以其当前官网为准；
  不要假设“拿到一个 PID”就等于拿到 USB-IF 认证或商标权。`[官网/COMMON]`

### 1.4 Windows/Linux 识别、驱动签名与主机工具都依赖 VID/PID

- USB CDC-ACM 的**类驱动**可以按接口类别自动绑定；但设备身份、INF 的
  硬件 ID（`USB\VID_xxxx&PID_xxxx`）、Linux udev 规则、串口稳定命名、
  cangaroo 的设备探测都使用 VID/PID/序列号。`[COMMON]`
- Windows INF 的硬件 ID 与签名绑定：VID/PID 一变，INF、catalog、签名
  都要重做；未签名的正式驱动包不能作为量产驱动分发。`[KNOWN/COMMON]`
- Linux `cdc_acm` 通常会自动绑定，但权限、稳定设备名与多设备区分需要
  udev 规则；规则按 VID/PID（必要时加序列号）匹配。`[COMMON]`
- cangaroo 的 WeAct 探测按 **VID `0x0483` + PID `0x5740` + 序列号以 `B2`
  开头**；product 身份不会命中原版 cangaroo。这是预期行为，不是 bug；
  发布前必须决定“改 cangaroo 探测”还是“接受不识别”。`[KNOWN，docs/07]`
- 主机侧示例工具 `tools/juxi_canfd.py` 使用 `--port`，不硬编码 VID/PID；
  但任何按 VID/PID 自动找串口的上层工具都需要同步更新。`[KNOWN/INFERRED]`

### 1.5 不申请会发生什么

| 风险 | 说明 |
|---|---|
| 无法合法销售 | ST VID/PID 属于第三方；pid.codes 占位不是你的分配 |
| 驱动无法正式签名 | INF 硬件 ID 与占位/他人 VID/PID 绑定，签名后也不应对外分发 |
| 设备互相冲突 | 共享 VID/PID 可能与其它项目同名同号，主机工具无法区分 |
| 无法建立品牌/售后 | 序列号、产品字符串、支持渠道都缺少稳定身份 |
| cangaroo/主机工具误判 | 原版 cangaroo 只识别 compat；product 需要自定义探测 |
| 合规审查不通过 | `docs/10 §4.7` 的 a–e 均未闭环，不能对外承诺“零风险” |

---

## 2. 前置条件核对表

pid.codes 的前置条件（`[官网]`）：

- 公开源码仓库；
- 含可修改的 PCB 设计文件（原理图/布局）和/或带 USB 接口设备的源码；
- 使用被认可的开源/开源硬件许可证；
- 仓库必须有 `LICENSE`；
- 若软硬件都有，则两者都要有 OSS/OSHW 许可证。

### 2.1 当前状态

| 要求 | 当前状态 | 证据/缺口 | 结论 |
|---|---|---|---|
| 公开源码仓库 | **未公开** | 已推送到私有 GitHub 仓库 `Juxi-Technology/USB2CANFD-Module`；没有公开 URL | `[TODO]` 先决定发布方式 |
| 仓库含 `LICENSE` | 已满足 | 根 `LICENSE` 为 GPL-3.0；`firmware/LICENSE` 也是 GPL-3.0 | `[KNOWN]` |
| 固件源码 | 已满足 | `firmware/` 完整源码、构建脚本、链接脚本 | `[KNOWN]` |
| 可修改的 PCB 设计文件 | **缺口** | `hardware/` 只有 `.gitkeep`；原理图 2026-11-13 已完成，源文件未入库 | `[TODO]` 发布设计文件 + OSHW 许可证 |
| 软硬件许可证 | 固件侧已满足；硬件侧未满足 | 固件 GPL-3.0；硬件源文件未入库，尚无 OSHW 许可证 | `[TODO]` |
| `source` URL | 私有 URL 已有；公开 URL 未定 | 私有为 `https://github.com/Juxi-Technology/USB2CANFD-Module`；公开后最好 pin 到 tag/commit | `[TODO]` |
| `site` URL | 未定 | 产品页/项目页；不能是私有地址 | `[TODO]` |
| 组织页信息 | 未定 | 组织名、slug、title、site、描述 | `[TODO]` |

`[INFERRED/KNOWN，仓库现状，2026-11-28]`

### 2.2 仓库公开方式（必须先拍板）

当前仓库已推送到私有 GitHub 仓库，**尚未公开**。在申请 pid.codes 前，先选择：

1. **公开 GitHub/Gitee 仓库**（推荐给 pid.codes 路线）：
   - 建立公开 remote，推送到公开仓库；
   - 确认 `reference/` 仍被 `.gitignore` 排除——它是本地只读快照，且
     硬件参考目录没有许可证，不能随仓库发布；`[KNOWN，.gitignore]`
   - 审计历史中的密钥、个人信息、第三方无许可证文件；
   - 根 `README.md` 写清“衍生自 WeAct GPL-3.0 固件”、源码获取方式与
     许可证；
   - 打 tag（例如 `v1.0.0`），让 pid.codes 的 `source` 指向 tag 而不是
     浮动分支。`[COMMON]`
2. **不公开、走 USB-IF 商业路径**：
   - 不满足 pid.codes 的公开源码前置条件；
   - 按第 5 节申请自有 Vendor ID；
   - 仍要完成 GPL-3.0 的源码交付义务（第 7 节）——闭源商业路径不改变
     固件本身的 GPL 义务。`[KNOWN]`
3. **暂不发布**：
   - 继续内部开发，但不要对外销售、不要发布正式驱动包、不要宣称已合规。

### 2.3 许可证与文件清单

发布前至少确认：

- [ ] 根 `LICENSE` = GPL-3.0 全文；
- [ ] `firmware/LICENSE` 与根许可证一致；
- [ ] `firmware/NOTICE` 保留上游版权、仓库、快照日期、修改声明；
- [ ] 每个修改过的源文件有修改说明/日期（现有 `[FIX-*]`/`[Phase N]` 标注）；
- [ ] 硬件设计文件产生后，选择 pid.codes 认可的开源硬件许可证，并在
      仓库中放完整许可证文本；
- [ ] 若软硬件都有，pid.codes 条目中的 `license` 字段按当前 schema 同时
      体现两者（以官网/仓库校验为准）。`[TODO]`

> 不要把 `reference/` 里的参考硬件 PDF/STEP/PCB 复制进 `hardware/`；
> 参考硬件目录没有许可证，只能参考、不可复制。`[KNOWN，reference/README.md]`

### 2.4 source/site URL 要求

- `source`：公开仓库地址，最好带 tag/commit，例如
  `https://github.com/<org>/USB2CANFD-Module/tree/<tag>`；
- `site`：公开产品/项目页；如果暂时没有独立站点，可用仓库 Pages 或
  README 的公开链接，但要保证审核时能打开；`[INFERRED]`
- 不要在 URL 中使用内网地址、临时对象存储签名链接或需要登录的页面。`[COMMON]`

---

## 3. pid.codes 申请分步

> 以下步骤按 pid.codes howto 的公开说明整理（2026-11-06 核对）。
> PR 模板、CI 检查与审核时间以仓库当前状态为准；本文不承诺审核期限。

### 3.1 Fork 仓库

```sh
# 方式一：网页 Fork 后 clone 自己的 fork
git clone https://github.com/<your-account>/pidcodes.github.com.git
cd pidcodes.github.com

# 方式二：使用 GitHub CLI
gh repo fork pidcodes/pidcodes.github.com --clone
cd pidcodes.github.com
```

先同步上游，避免在过期 fork 上选到已被占用的 PID：

```sh
git remote add upstream https://github.com/pidcodes/pidcodes.github.com.git
git fetch upstream
git checkout -b add-juxi-usb2canfd upstream/master
```

`[COMMON]`

### 3.2 创建组织页 `org/<org-slug>/index.md`

组织目录名**不能有空格**；建议小写字母、数字、连字符。`[官网]`

```text
org/
└── juxi/
    └── index.md
```

`org/juxi/index.md` 示例：

```markdown
---
layout: org
title: Juxi
site: https://example.com
---
Juxi 开发开源 USB 转 CAN FD 工具与固件。
```

要点：

- `layout: org`、`title`、`site` 按当前 schema 填写；
- 描述写在正文，保持一到两句，不要放营销长文；
- `title` 与后面 PID 条目的 `owner` 保持一致；
- 如果组织名不是法律实体名，写项目/团队对外名称，不要冒用第三方名称。`[COMMON]`

### 3.3 选择 PID

1. 先看当前 `/1209/` 列表（本地或 GitHub 网页）：
   ```sh
   ls 1209/
   ```
2. **避开 `0xxx` 与 `1xxx` 保留段**；`0x0001` 在 `0xxx` 内，明确不可用。`[官网]`
3. 建议在 `0x2000–0x3FFF` 中选一个未被占用的号；这只是项目建议，不是
   pid.codes 的分配规则。`[INFERRED]`
4. 同步上游后再查一次，避免 fork 过期导致“看起来空闲、实际已占用”。
5. 最终号以维护者审核/分配为准；不要在未合并前把候选号写进发布固件。`[官网]`

### 3.4 创建 PID 条目 `1209/<PID>/index.md`

假设候选 PID 为 `0x2000`（仅示例，必须按 3.3 重新确认）：

```text
1209/
└── 2000/
    └── index.md
```

`1209/2000/index.md` 示例：

```markdown
---
layout: pid
title: USB2CANFD
owner: Juxi
license: GPL-3.0
site: https://example.com/usb2canfd
source: https://github.com/<org>/USB2CANFD-Module/tree/<tag>
---
USB 转 CAN FD 适配器，基于 STM32G431，CDC-ACM，兼容 SLCAN。
```

要点：

- **`title` 不带组织名**：写 `USB2CANFD`，不要写 `Juxi USB2CANFD`；
  `owner` 字段承担组织归属。`[官网]`
- `owner` 与 `org/<org-slug>/index.md` 的 `title` 一致；`[官网]`
- `license` 填固件许可证 `GPL-3.0`；如果硬件设计文件也发布，按当前
  schema 补充 OSHW 许可证（以仓库校验/维护者要求为准）。`[官网/TODO]`
- `site`、`source` 必须是公开可访问 URL；
- 描述写设备是什么、USB 接口是什么、许可证/源码在哪，不要写价格、
  未公开的客户信息或商标声明。`[COMMON]`
- 目录名与 PID 必须一致：`1209/2000/` 对应 `0x2000`。`[官网]`

### 3.5 提交 PR

```sh
git add org/juxi/index.md 1209/2000/index.md
git commit -m "Add Juxi org and PID 0x2000 for USB2CANFD"
git push origin add-juxi-usb2canfd
```

然后向上游 `pidcodes/pidcodes.github.com` 发 PR。PR 描述建议包含：

- 公开源码仓库 URL；
- 许可证（固件 GPL-3.0；硬件许可证如适用）；
- 设备/固件说明与 USB 接口类型（CDC-ACM）；
- 候选 PID，以及“已同步上游、未在 `/1209/` 列表中发现占用”的说明；
- 如果是商业产品，说明开源范围与商业使用方式，避免审核误解。`[INFERRED]`

### 3.6 审核与上线

- 按维护者意见修改；不要催审或假设固定时长；`[官网/COMMON]`
- 合并后条目上线；在 pid.codes 站点确认 `1209/<PID>/` 条目可访问（具体
  URL 以站点为准）；`[官网]`
- 上线后把分配结果记录到：
  - 本文第 0/2 节状态表；
  - `docs/10 §4.1/§4.2/§4.4` 的身份表；
  - 发布说明与 `firmware/NOTICE` 的源码 URL（如需要）。`[TODO]`

### 3.7 常见退回原因自查

| 问题 | 自查 |
|---|---|
| 仓库不可公开访问 | `git remote -v` 有公开 URL；未登录浏览器能打开 |
| 没有 `LICENSE` | 根目录有完整 GPL-3.0 文本 |
| 硬件文件缺失/无许可证 | `hardware/` 有原理图/PCB 源文件 + OSHW 许可证；或明确只申请固件侧（先问维护者） |
| PID 在保留段 | 不在 `0xxx`/`1xxx`；`0x0001` 不可用 |
| `title` 带组织名 | PID 条目 `title` 只写产品名 |
| `owner` 与组织页不一致 | 两处 `title`/`owner` 对齐 |
| `source` 指向私有/浮动分支 | 公开、可访问、pin 到 tag/commit |
| 描述含未公开信息 | 删除客户名、价格、内部链接 |

`[官网/INFERRED]`

---

## 4. 获批后替换流程

### 4.1 推荐：用一致性工具一次改两处

```sh
# 1) 先看当前身份
python3 -I tools/usb_identity.py --show

# 2a) pid.codes 路线（二选一）：VID 保持 0x1209，PID 换成获批号
python3 -I tools/usb_identity.py --set 0x1209 0x2000

# 2b) USB-IF/自有 VID 路线（二选一）：VID/PID 都换成自己的
python3 -I tools/usb_identity.py --set 0x1234 0x2000

# 3) 严格检查：0 = 干净；1 = 错误；2 = 仍有警告
python3 -I tools/usb_identity.py --check --strict
```

工具会：

- 只改 `juxi_brand.h` 的 **product** 分支的 `JUXI_USB_VID`/`JUXI_USB_PID`；
- 改 INF 中**所有** `USB\VID_xxxx&PID_xxxx` 硬件 ID（当前 4 处）；
- 保留文件格式、行尾（LF/CRLF）和注释；
- 打印每个改动的位置与旧值→新值；
- 不构建、不改 INF 的 `[Strings]`/`DriverVer`、不改文档、不改 cangaroo。

> **pid.codes 路线不要改 VID**：`0x1209` 是 pid.codes 的共享 VID，获批的是
> `1209/<PID>/` 目录下的 PID。只有 USB-IF/自有 Vendor ID 路线才同时替换
> VID 和 PID。`[官网/KNOWN]`

写入采用“先读后写、第二处写入失败则回滚第一处”的**进程内**事务处理；
它不是跨文件/断电原子事务。`--self-test` 覆盖了回滚路径。`[KNOWN，工具实现]`

> `--set` 的 `VID PID` 语法是十六进制，`0x` 可省略；裸 `2000` 表示
> `0x2000`，不是十进制 2000。`0x0000`、超过 `0xFFFF`、非十六进制值会被
> 拒绝，且不会修改文件。`[KNOWN]`

> `--check` 还要求 `juxi_brand.h` 的 `JUXI_USB_VID`/`JUXI_USB_PID` 使用
> `0x` 十六进制字面量；误写成十进制（例如 `1209`）会报错。`--set` 会写成
> `0x...U` 形式并可用于修复这种笔误。`[KNOWN，工具实现]`

### 4.2 手动替换（精确到文件）

如果不用工具，必须同步以下两处；**不要只改一处**：

| 文件 | 改什么 | 不要改什么 |
|---|---|---|
| `firmware/Source/App/juxi_brand.h` | product 分支 `JUXI_USB_VID`、`JUXI_USB_PID`（当前 `0x1209U`/`0x0001U`） | compat 分支的 `0x0483U`/`0x5740U`、`WeAct Studio`、`B2` 前缀 |
| `firmware/USB_DRIVER/juxi_usb2canfd.inf` | 所有 `USB\VID_1209&PID_0001&MI_00` 与 `...&MI_02`（NTamd64/NTarm64 共 4 处）；`MFGNAME`、`DEVNAME`、`CatalogFile`、`DriverVer` | `Class=Ports`、`ClassGuid`、`Include=usbser.inf`、`Needs=USBSER.NT`；不要添加整机 `USB\VID_...&PID_...` 匹配（复合设备由 `usbccgp` 管理） |

> pid.codes 路线只改 `JUXI_USB_PID`，`JUXI_USB_VID` 保持 `0x1209U`；
> USB-IF/自有 VID 路线才同时改 VID 和 PID。`[官网/KNOWN]`

替换后建议人工复核：

```sh
python3 -I tools/usb_identity.py --show
python3 -I tools/usb_identity.py --check --strict
```

`juxi_brand.h` 顶部的注释（例如 “pid.codes PLACEHOLDER”）、INF 顶部的
“THIS IS A TEMPLATE” 说明、以及 `docs/10`/`docs/08`/`README.md` 中的
身份表不会自动更新；发布前手工清理，避免文档与二进制不一致。`[KNOWN]`

### 4.3 构建时 `-DUSB_VID`/`-DUSB_PID` 覆盖（不推荐用于发布）

`firmware/Source/USB_Device/App/usbd_desc.h` 对 `USB_VID`/`USB_PID` 使用
`#ifndef`，因此编译器命令行可以用 `-DUSB_VID=... -DUSB_PID=...` 覆盖
USB 描述符中的值。`[KNOWN，usbd_desc.h]`

但这条路径有明确限制：

- 它**只改 USB 描述符**；`juxi_brand.h` 里的 `V` 响应、厂商/产品字符串、
  `0x8A fw_version` 不受影响；
- INF 不会自动更新，可能出现“设备用新 VID/PID 枚举，但 INF 仍匹配旧
  VID/PID”的驱动绑定失败；
- `Makefile` 没有为 `USB_VID`/`USB_PID` 提供一等变量；直接覆盖 `C_DEFS`
  会连带替换默认 defines（包括 `USB_IDENTITY_PRODUCT`、IWDG 开关），
  容易构建出非预期变体。

因此只建议在 CI/临时验证中使用，例如（示意，不推荐发布）：

```sh
# 仅示意；pid.codes 路线 VID 仍为 0x1209
make -C firmware OPT="-O2 -DUSB_VID=0x1209 -DUSB_PID=0x2000"
```

发布构建仍应使用 4.1 的工具或 4.2 的手动修改，保证头文件、INF、字符串和
文档一致。`[KNOWN/INFERRED]`

### 4.4 重建 product 并检查产物

```sh
make -C firmware clean
make -C firmware            # product（默认），产物在 firmware/build/
make -C firmware size       # 可选：查看 Flash/RAM
```

产物：

- `firmware/build/firmware.elf`
- `firmware/build/firmware.hex`
- `firmware/build/firmware.map`

品牌字符串隔离检查：

```sh
strings firmware/build/firmware.elf | grep -E 'Juxi|WeAct|USB2CANFD' || true
```

预期：出现 `Juxi`/`Juxi USB2CANFD`，**不出现** `WeAct`。如果出现
`WeAct`，说明误用了 compat 构建或品牌字符串未走 `juxi_brand.h`。`[KNOWN，
docs/10 §1.4]`

> `strings` 不能可靠验证二进制描述符里的 16 位 VID/PID；VID/PID 必须用
> 设备枚举结果（`lsusb -v`、Windows 设备管理器、USB 描述符工具）确认。
> `[KNOWN/COMMON]`

不要用 `Source/Debug/WeAct-USB2CANFDV2.hex` 作为发布产物；它是上游
参考构建。`[KNOWN，docs/10 §4.7]`

### 4.5 验证清单

| 项目 | 命令/位置 | 预期 |
|---|---|---|
| 源码头文件/INF 一致 | `python3 -I tools/usb_identity.py --check --strict` | 退出 0；无 `[WARN]`/`[ERROR]` |
| 默认构建是 product | `make -C firmware`；检查 `firmware/build/` | 产物为 product；不是 `build-compat/` |
| 无 WeAct 运行时字符串 | `strings firmware/build/firmware.elf \| grep WeAct` | 无输出 |
| Windows 枚举 | 设备管理器 → 端口 → 属性 → 详细信息 → 硬件 ID | 两个子设备 `USB\VID_<new>&PID_<new>&MI_00` 与 `...&MI_02`；父设备是 `USB\VID_<new>&PID_<new>&REV_xxxx`，其兼容 ID 才是 `USB\COMPOSITE`（由 usbccgp 绑定） |
| Windows 驱动 | 设备管理器 → 驱动程序 | Provider/版本与签名 INF 一致；无黄色感叹号 |
| Windows 串口 | 打开 COM 口，发送 `V\r`（仅 CR） | 逐字节 `Juxi USB2CANFD V<version>\r` |
| Linux 枚举 | `lsusb -d <vid>:<pid> -v` | `idVendor`/`idProduct`/`iManufacturer`/`iProduct`/`iSerial` 正确 |
| Linux 驱动 | `dmesg \| tail -20` | `cdc_acm ... ttyACM0: USB ACM device`（或对应编号） |
| Linux 权限 | `udevadm info -q property -n /dev/ttyACM0` | `ID_VENDOR_ID`/`ID_MODEL_ID` 与新 ID 一致 |
| Linux 设备信息 | `python3 -I tools/juxi_canfd.py --port /dev/ttyACM0 --device-info` | `fw_version` 为 product 三段版本 |
| macOS 枚举 | `system_profiler SPUSBDataType` | 厂商/产品字符串、VID/PID、序列号正确 |
| macOS 串口 | `ls /dev/cu.*`；`screen /dev/cu.usbmodem... 115200` | 能打开；`V\r` 响应正确 |
| 序列号稳定性 | 反复插拔，比较 `iSerial` | 同一 MCU 稳定不变；不同设备不同 |
| cangaroo | 原版 cangaroo 连接 | product 预期**不**被识别；见 4.6 |
| 回归 | `tests/README.md` 第 1–7、9、11、12 节 | host 测试、USB 回归与 self-test 全部通过 |

> 注意：未安装本仓库的复合 INF 时，两个子设备都由系统 `usbser.inf`
> 绑定，设备管理器里都显示 “USB Serial Device (COMx)”，显示名不区分
> SLCAN/UART；按硬件 ID `&MI_00`/`&MI_02` 或 COM 号区分，不要凭显示名
> 判断。Linux 的 `ttyACM*` 编号也不保证固定，udev 规则要按接口号
> （见 §6.4）。`[KNOWN/COMMON]`

### 4.6 需要同步的文档/代码（工具不会自动改）

- `docs/10 §4.1/§4.2/§4.4/§4.7`：身份表、替换说明、合规清单；
- `docs/08` 的身份描述（`1209:0001`/`0483:5740` 出现处）；
- 根 `README.md` 的 Phase 10 身份说明与“下一步”；
- `docs/07` cangaroo 探测/兼容策略（如果修改 cangaroo 或改变发布策略）；
- cangaroo fork 的主机侧探测代码（不在本仓库；修改后单独回归）；
- 任何按 VID/PID 自动找串口的上层工具/安装脚本。`[KNOWN/INFERRED]`

### 4.7 回滚

如果替换后构建或枚举失败：

```sh
git diff -- firmware/Source/App/juxi_brand.h firmware/USB_DRIVER/juxi_usb2canfd.inf
git checkout -- firmware/Source/App/juxi_brand.h firmware/USB_DRIVER/juxi_usb2canfd.inf
make -C firmware clean
make -C firmware
```

如果已经发布到设备：

- 用已知良好的 product 固件重新烧录；
- 不要用 compat 固件“临时顶替”对外发货；
- 记录失败的 VID/PID、构建 hash 与现象，回到申请/替换步骤排查。`[COMMON]`

---

## 5. USB-IF 替代路径

### 5.1 两条路径怎么选

| 维度 | pid.codes | USB-IF |
|---|---|---|
| 适用 | 公开源码/开源硬件项目 | 商业产品、闭源友好 |
| 前置 | 公开仓库、许可证、可修改设计/源码 | 会员/费用与条款以 USB-IF 官网为准 |
| 费用 | 免费（按其当前政策）`[官网/用户提供]` | 收费/会员制度以官网为准；本文不写金额 |
| VID 归属 | 共享 `0x1209` + 分配 PID | 自有 Vendor ID + 自行分配 PID |
| 控制力 | 受项目政策约束 | 完整控制 |
| 审核 | 社区/维护者 | USB-IF 流程 |
| 建议 | 开源路线优先 | 闭源/商业路线优先 |

**优先级建议**：如果项目确实按开源方式发布、且能接受共享 VID 的政策，
先走 pid.codes（免费、流程轻）；如果要做闭源商业产品、需要完整 VID 控制
或不能公开硬件设计，走 USB-IF（费用/会员门槛更高，具体以官网为准）。
`[INFERRED/COMMON]`

### 5.2 USB-IF 路径要点

1. 在 USB-IF 官网确认当前会员等级、费用、Vendor ID 申请与合规要求；
2. 取得 Vendor ID 后，自行分配 PID，并建立内部 PID 记录；
3. 用与第 4 节相同的流程替换 `juxi_brand.h`/INF；
4. 如使用 USB-IF logo 或声称 USB 认证，按 USB-IF 的合规/测试要求执行；
   VID 本身不等于产品认证。`[KNOWN/COMMON]`
5. 费用、会员期限、测试要求以官网为准；不要把本文当作报价单。`[COMMON]`

### 5.3 芯片厂商分配 PID

某些 MCU/模组厂商可能提供 PID 分配或参考设计身份。若考虑此路径：

- 必须取得**书面**使用范围/商业条款；
- 不要假设 ST 会为 STM32G431 产品分配可用 PID；
- 分配到的 PID 仍要同步头文件/INF/驱动签名。`[INFERRED，LOW]`

---

## 6. Windows 驱动与跨平台

### 6.1 INF 现状

`firmware/USB_DRIVER/juxi_usb2canfd.inf` 是 **模板**，不是已签名驱动包：

- 当前匹配复合设备两个子功能 `...&MI_00` 与 `...&MI_02`，不匹配整机
  硬件 ID（父设备由 in-box `usbccgp.sys` 管理）；
- 复用系统 `usbser.inf`（`Include=usbser.inf`、`Needs=USBSER.NT`）；
- `Provider=%MFGNAME%`、`CatalogFile=JuxiUsb2CanFd.cat`、
  `DriverVer=11/15/2026,1.1.0.0` 都是占位/待替换值（Phase 30 复合 CDC
  的模板版本；正式发布时改为更新的版本号）；
- `MFGNAME="Juxi (development placeholder)"`、
  `DEVNAME_SLCAN`/`DEVNAME_UART`（SLCAN/UART 两个子功能分别命名，
  发布前改成正式名称）带开发字样，发布前必须改。安装本 INF 前，
  两个口在设备管理器中都显示通用名 “USB Serial Device (COMx)”，
  不能靠显示名区分。`[KNOWN，INF 文件]`

替换 VID/PID 后，至少还要：

- [ ] **从旧单 CDC INF 升级时**：先在设备管理器卸载旧设备，或用
      `pnputil /delete-driver <oemNN.inf> /uninstall` 删除旧驱动包，再装
      本 INF；否则驱动库里旧的整机型号行可能继续把 `usbser` 绑到复合
      父设备，两个 COM 口都不会出现；
- [ ] **测试机上装过 ST Virtual COM Port 驱动时**：ST 的 VCP INF 按
      整机硬件 ID（含 compat 的 `USB\VID_0483&PID_5740`）匹配，优先级
      高于 `usbccgp` 的 `USB\COMPOSITE` 兼容 ID，会把复合父设备直接
      绑成单个 COM 口，第二个接口不可见。用
      `pnputil /delete-driver <oemNN.inf> /uninstall` 删除该包，或改用
      product 身份；compat 身份只用于回归/兼容测试，不随产品发布；
- [ ] 把 `MFGNAME` 改成法律实体/正式厂商名；
- [ ] 把 `DEVNAME` 改成正式产品名，删除 `development`/`placeholder`；
- [ ] 确认 `CatalogFile` 名称与签名产物一致；
- [ ] 更新 `DriverVer` 的日期与版本；
- [ ] 在 NTamd64/NTarm64 两个节中都保留 `...&MI_00` 与 `...&MI_02`
      两条子功能硬件 ID（共 4 处），不要添加整机硬件 ID；
- [ ] 用最终 INF 重新生成 catalog 并签名。`[KNOWN]`

### 6.2 Windows 签名（attestation/WHQL）

正式发布应使用微软认可的签名流程，**不要分发未签名或测试签名的 INF**。
`[KNOWN]`

高层步骤（具体命令、证书类型、OS 列表与提交入口以微软文档为准）：

1. 安装 WDK；
2. 替换 INF 中的正式字段，确认硬件 ID 与新 VID/PID 一致；
3. 用 `Inf2Cat` 为目标 Windows 版本/架构生成 catalog；
4. 用 EV 代码签名证书和 `SignTool` 签名 catalog/driver package；
5. 按微软 Partner Center 的 attestation 或 WHQL 流程提交；
6. 在干净的 Windows 10/11 x64/ARM64 机器上安装验证，确认没有
   “未签名驱动”阻断、设备管理器无黄色感叹号、COM 口可打开；
7. 归档签名包、catalog、证书链、测试记录与对应源码 tag。`[COMMON]`

注意：

- attestation/WHQL 的适用范围、测试要求、证书要求会变化；以微软当前
  文档为准，不要照抄过时的博客命令。`[KNOWN/COMMON]`
- 未签名的 INF 在默认 Windows 10/11 x64 上通常不能作为正式内核驱动
  安装；不要给客户发“关闭驱动签名强制”的说明。`[KNOWN]`
- Windows 10/11 的 in-box `usbser.sys` 可能对类兼容 CDC-ACM 自动绑定；
  这可以用于开发，但不等于你可以分发自定义 INF。发布前在目标系统上
  实际验证。`[COMMON]`

### 6.3 未签名时的开发备选：Zadig/WinUSB

- Zadig 可以把设备绑定到 WinUSB/libusb；
- 绑定后设备**不再是 COM 口**，SLCAN 串口工具（cangaroo、串口终端、
  `tools/juxi_canfd.py --port`）不能直接使用；
- 主机软件必须改用 libusb/WinUSB API；
- 仅用于开发/实验，不是量产驱动方案；不要把 Zadig 步骤写进用户手册
  当作正式安装方式。`[COMMON]`

另一个开发选项是测试机开启 TESTSIGNING + 自签测试证书；这会改变启动
配置、降低系统安全性，只用于受控测试机，不能作为客户方案。`[KNOWN]`

### 6.4 Linux udev 规则

CDC-ACM 通常由 `cdc_acm` 自动绑定；udev 规则用于权限和稳定命名。
`[COMMON]`

复合设备的两个 tty 共享 VID/PID/序列号，**必须按接口号区分**：
SLCAN 的 tty 属于通信接口 0，UART 的 tty 属于接口 2（`ID_USB_INTERFACE_NUM`
分别为 `00`/`02`）。只按 VID/PID 建链接可能指向 UART 口。`[KNOWN]`

```udev
# /etc/udev/rules.d/99-juxi-usb2canfd.rules
# 把 1234/2000 替换成实际 VID/PID（小写十六进制）。
# SLCAN 口（CDC 通信接口 0）：
SUBSYSTEM=="tty", ATTRS{idVendor}=="1234", ATTRS{idProduct}=="2000", ATTRS{bInterfaceNumber}=="00", SYMLINK+="juxi-usb2canfd", TAG+="uaccess", ENV{ID_MM_DEVICE_IGNORE}="1"
# 可选：UART 透传口（通信接口 2）：
SUBSYSTEM=="tty", ATTRS{idVendor}=="1234", ATTRS{idProduct}=="2000", ATTRS{bInterfaceNumber}=="02", SYMLINK+="juxi-usb2canfd-uart", TAG+="uaccess", ENV{ID_MM_DEVICE_IGNORE}="1"
```

- `ATTRS{bInterfaceNumber}=="00"` 保证 `juxi-usb2canfd` 指向 SLCAN 口；
  不写这一条时，两个 tty 会同时命中规则，链接最后指向哪个口取决于
  事件顺序。`[KNOWN]`
- `ENV{ID_MM_DEVICE_IGNORE}="1"` 阻止 ModemManager 把新 tty 当成
  调制解调器探测（MM 可能向 UART/SLCAN 口发送 AT 命令，污染字节流）。
  没有安装 ModemManager 的环境无副作用；很老的 MM 版本可再加
  `ENV{ID_MM_CANDIDATE}="0"`。`[COMMON]`
- `TAG+="uaccess"` 通过 systemd-logind 给当前登录用户 ACL，适合桌面；
- 无 systemd/logind 的环境用 `GROUP="dialout", MODE="0660"`，并把用户加入
  `dialout` 组；
- `MODE="0666"` 最省事但权限过宽，不推荐生产。`[COMMON]`

加载：

```sh
sudo udevadm control --reload-rules
sudo udevadm trigger --subsystem-match=tty
```

验证：

```sh
udevadm info -q property -n /dev/ttyACM0 | \
  grep -E 'ID_VENDOR_ID|ID_MODEL_ID|ID_USB_INTERFACE_NUM|ID_USB_DRIVER|ID_MM'
```

`ID_USB_INTERFACE_NUM=00` 是 SLCAN，`02` 是 UART；符号链接应指向
`00` 对应的 tty。`[COMMON]`

### 6.5 macOS

- CDC-ACM 使用系统内置驱动，不需要装 INF/kext/udev；`[COMMON]`
- 设备通常出现在 `/dev/cu.usbmodem*`；
- 用 `system_profiler SPUSBDataType` 或“系统信息 → USB”确认 VID/PID、
  厂商/产品字符串、序列号；
- 用 `screen /dev/cu.usbmodem... 115200` 或主机工具打开串口；
- 主机应用的签名/公证（notarization）与设备固件/VID/PID 无关，是另一个
  发布事项。`[COMMON]`

### 6.6 驱动验证记录表

| 系统 | 版本 | 结果 | 证据 |
|---|---|---|---|
| Windows 10 x64 | 待填 | 待验证 | 设备管理器截图/硬件 ID/驱动版本 |
| Windows 11 x64 | 待填 | 待验证 | 同上 |
| Windows 11 ARM64 | 待填 | 待验证 | 同上（如宣称支持） |
| Ubuntu LTS | 待填 | 待验证 | `lsusb -v`/`dmesg`/`udevadm` |
| macOS | 待填 | 待验证 | `system_profiler`/`screen` 记录 |

> 目标构建成功、host 测试通过都不等于实机枚举/驱动验证；上表必须用真实
> 硬件填写。`[KNOWN]`

---

## 7. GPL-3.0 源码交付

### 7.1 三种交付方式

| 方式 | 做法 | 适用 |
|---|---|---|
| 公开仓库 | 公开 Git 仓库 + 与二进制对应的 tag/commit + release 源码包；若从网络服务器提供二进制，同一服务器提供对应源码 | 有公开仓库的产品 |
| 随货源码 | 在产品包装/介质中附带完整对应源码（U 盘、光盘或可长期保存的介质） | 物理发货、客户离线 |
| 书面要约 | 书面承诺在至少 3 年内（或持续提供备件/支持期间，以较长者为准）提供源码 | 无法随货附源码时 |

`[KNOWN，GPLv3 §6]`

要点：

- “公开开发仓库”不等于自动满足交付义务；客户拿到的二进制必须能对应到
  一个明确的源码 tag/commit；`[KNOWN/COMMON]`
- 书面要约的期限：从最后一次分发该产品型号起至少 3 年，或持续提供
  备件/客户支持期间（以较长者为准）；`[KNOWN，GPLv3 §6(b)]`
- 网络分发时，提供源码的便利程度应与获取二进制相当（同一服务器/同一
  页面链接）；`[KNOWN，GPLv3 §6(d)]`
- 源码介质收费不得超过实际执行分发的成本。`[KNOWN]`

### 7.2 必须保留的内容

- 根 `LICENSE`（GPL-3.0 全文）；
- `firmware/LICENSE`；
- `firmware/NOTICE`（上游版权、仓库、快照日期、修改声明、第三方组件）；
- 每个修改文件的修改说明/日期；
- 构建脚本、链接脚本、Makefile/Dockerfile、工具链版本说明；
- 对应二进制所需的全部源码：`firmware/`、构建脚本、链接脚本、
  Makefile/Dockerfile、工具链版本说明；
- 建议一并提供 `tools/` 与 `docs/` 中与协议/构建相关的部分，便于接收者
  重建与验证；
- 安装信息（见 7.4）。`[KNOWN/COMMON]`

### 7.3 compat 构建不得出现在对外产品中

**硬规则**：对外发布包只包含 product 构建。`[KNOWN，项目决策]`

原因：

- compat 使用 ST 的 `0x0483:0x5740`，不是我们的 VID/PID；
- compat 使用 `WeAct Studio` 商标与 `B2` 序列号前缀；
- 即使 GPL 允许分发代码，VID/PID 与商标授权不随 GPL 授予。`[KNOWN]`

如果客户需要 cangaroo 兼容：

1. 修改 cangaroo 的设备探测，匹配自有 VID/PID/序列号或 `V` 响应，重新
   编译；这是主机侧改动，不在本仓库；`[KNOWN，docs/07]`
2. 或者提供 product 构建，并明确说明原版 cangaroo 不会自动识别；
3. **不要**把 `build-compat/` 的 HEX/ELF 放进产品包、下载页或售后包。
   `[KNOWN]`

### 7.4 安装信息（anti-tivoization）

GPLv3 对“User Product”要求提供安装信息；至少包括：

- [ ] 如何进入 BOOT0/DFU（USB DFU）或 SWD；
- [ ] 烧录工具、命令与回滚方法；
- [ ] 不启用会阻止安装修改版固件的读保护/安全启动（例如 RDP2）；
- [ ] 若使用自定义 Bootloader，提供其源码、签名/校验规则与升级包格式；
- [ ] 外壳/防水结构下的烧录点访问说明（如适用）。`[KNOWN/COMMON，
  docs/05 §3.3]`

### 7.5 发布包清单

| 文件 | 内容 |
|---|---|
| `firmware-<version>.hex` / `.bin` | product 预编译固件 |
| `firmware-<version>-src.tar.gz` | 完整对应源码、构建脚本、链接脚本、LICENSE、NOTICE |
| `LICENSE` | GPL-3.0 全文 |
| `NOTICE` | 上游/第三方署名、修改说明、源码 URL |
| `README.md` | 构建、烧录、DFU/SWD、版本对应、安装信息 |
| `SHA256SUMS` | 发布物校验 |
| `source-offer.txt` | 书面要约（如适用） |

`[COMMON，docs/05 §8.2]`

### 7.6 书面要约模板

```text
Source code for <product> firmware <version> (GPL-3.0):

  <public repository URL, pinned to tag/commit>
  or on durable medium from:
  <contact address>

This written offer is valid for at least three years from the date of the
last distribution of this product model, or for as long as spare parts or
customer support are offered for that model, whichever is longer.  The
source code is provided for no more than the cost of physically performing
the source distribution.

The firmware is derived from WeAct Studio's
WeActStudio.USB2CANFDV2.SLCAN_Firmware (GPL-3.0).  See NOTICE for the full
attribution and modification statement.
```

把 `<product>`、`<version>`、`<URL>`、`<contact address>` 替换为真实信息；
不要保留尖括号占位符就发布。`[COMMON]`

---

## 8. 法务确认清单

### 8.1 ST USB Device Library / SLA0044（`docs/05` L-01）

- 参考固件的 ST USB Device Library 文件头声明 **SLA0044**；它与 GPL-3.0
  的兼容性仍需法务确认。`[KNOWN，MED]`
- 在结论出来前，不要把产品发布视为已完成许可证审查；不要对外写
  “已通过 GPL 合规审计”。`[KNOWN]`
- 如果法务判定不兼容，备选方案包括替换为 TinyUSB（MIT）或其他 GPL 兼容
  的 CDC 实现；这会带来固件改动与回归成本。`[KNOWN/INFERRED]`
- 需要留档：法务意见、结论依据、替换方案（如适用）、对应源码 tag。`[COMMON]`

### 8.2 商标

- 在目标市场（至少中国、欧盟、美国，按实际销售地）检索 `Juxi` 是否与
  已有商标冲突；咨询商标代理人，不要假设可注册。`[COMMON]`
- 评估注册类别（硬件、软件、电子设备/工具等）；保留检索报告与申请号
  （如有）。`[COMMON]`
- 产品资料不得暗示与 WeAct Studio 存在官方关联或背书；建议在 README/
  产品页写：
  ```text
  Juxi is an independent project and is not affiliated with, endorsed by,
  or sponsored by WeAct Studio.
  ```
  `[COMMON]`
- `WeAct` 只用于 NOTICE/上游归属说明和本地 compat 构建；product 运行时
  字符串不得包含 WeAct。`[KNOWN，docs/10 §4.7 e]`
- 如果 `Juxi` 不可注册/不可使用，准备备选品牌并重新走第 4 节的字符串/
  文档替换（VID/PID 不必变，但产品字符串/INF/包装要变）。`[INFERRED]`

### 8.3 产品责任与认证（CE/FCC 等）

以下与 VID/PID、GPL 独立，必须单列预算与测试：

- **CE（欧盟）**：EMC、RoHS 等适用指令/标准由合规实验室确认；准备
  技术文件、EU 符合性声明；`[COMMON]`
- **FCC（美国）**：USB 供电的 wired 设备通常按 unintentional radiator
  评估（如 Part 15 Class B）；具体适用规则由实验室确认；`[COMMON]`
- **UKCA（英国）**：如销售到英国，按当地要求评估；`[COMMON]`
- **安全/ESD/温升**：USB 供电、外壳、隔离电源（CA-IS2062A）相关的安全
  与 ESD 测试；`[COMMON]`
- **USB-IF 合规/logo**：如使用 USB logo 或声称 USB 认证，按 USB-IF 要求
  测试与授权；VID 本身不等于认证；`[KNOWN/COMMON]`
- **产品责任保险/保修条款**：保修/EULA 不得限制 GPL 授予的权利；`[KNOWN]`

> 第 8 节的具体法规适用、测试项目与标签要求由法务/合规实验室确认；
> 本文只列检查项，不代替法规意见。`[COMMON]`

### 8.4 法务确认表

| 项目 | 负责人 | 需要的证据 | 状态 |
|---|---|---|---|
| SLA0044 与 GPL-3.0 兼容性 | 法务 | 书面意见/替换方案 | 未完成 |
| `Juxi` 商标检索/注册 | 法务/产品 | 检索报告/申请号/法律意见 | 未完成 |
| 与 WeAct 无关联声明 | 产品/文档 | README/产品页/包装文案 | 未完成 |
| CE 技术文件/DoC | 合规 | 测试报告/DoC | 未完成 |
| FCC 测试/报告 | 合规 | 实验室报告 | 未完成 |
| UKCA（如适用） | 合规 | 测试/声明 | 未完成 |
| 产品责任保险/保修条款 | 法务/财务 | 保单/条款审查 | 未完成 |
| GPL 源码交付流程 | 产品/发布 | 发布包/书面要约/存档 | 未完成 |

---

## 9. 执行时间线/负责人/验收标准

> 下表只给**依赖顺序**，不写日历日期或工期承诺；具体日期由项目负责人
> 评估后写入项目计划。负责人写角色，不写具体人名。

| 里程碑 | 工作项 | 负责人 | 依赖 | 验收证据 | 当前状态 |
|---|---|---|---|---|---|
| M0 | 决定发布方式（公开仓库 vs USB-IF） | 项目负责人 | — | 书面决策；公开路线需有 public remote、LICENSE、README | 部分完成（已有私有 remote；public 未决） |
| M1 | 硬件设计文件 + OSHW 许可证（pid.codes 路线） | 硬件 | M0 | 原理图/PCB 源文件 + 完整 OSHW 许可证；`hardware/` 不再是空目录 | 未开始（仅 `.gitkeep`） |
| M2 | 组织页 + PID 条目 PR | 固件/文档 | M0、M1 | PR 合并；pid.codes 上 `1209/<PID>/` 条目可访问；分配记录入档 | 未开始 |
| M3 | 替换 product VID/PID | 固件 | M2 | `python3 -I tools/usb_identity.py --set <VID> <PID>`；`--check --strict` 退出 0 | 未开始 |
| M4 | 重建 product + 产物检查 | 固件 | M3 | `make -C firmware` 成功；`strings` 无 WeAct；`--show` 与源码一致 | 未开始 |
| M5 | 双系统/三系统枚举与协议验证 | QA | M4 | Windows/Linux/macOS 验证表；`V` 响应、序列号、`0x8A`、cangaroo 策略均有记录 | 未开始 |
| M6 | INF 正式签名 | 驱动/发布 | M3、M4 | 签名 catalog；干净 Windows 安装验证；无 test-signing | 未开始 |
| M7 | GPL 交付 + 法务/商标/CE/FCC | 法务/产品 | M3、M6 | 源码包/书面要约；SLA0044 意见；商标检索；CE/FCC 报告 | 未开始 |
| M8 | 发布评审 | 项目负责人 | M0–M7 | 全部检查项签字；发布包不含 compat；对外文案无“已合规”过度声明 | 未开始 |

发布评审的“完成”定义：

- `python3 -I tools/usb_identity.py --check --strict` 退出 0；
- product 包中无 `1209:0001`、无 `0483:5740`、无 `WeAct` 运行时字符串；
- Windows 干净机器能安装签名驱动并打开 COM 口；
- Linux/macOS 能枚举并完成 `V`/`0x8A` 验证；
- GPL 源码包与二进制 tag 对应，交付方式已执行；
- 法务确认表 8.4 全部有证据；
- 发布说明明确 cangaroo 兼容策略，且没有把 compat 包发给客户。`[KNOWN/COMMON]`

---

## 附录 A：`tools/usb_identity.py` 速查

```sh
# 查看当前身份与字符串（product/compat/INF）
python3 -I tools/usb_identity.py --show

# 一致性检查；当前占位会给出警告，退出 0
python3 -I tools/usb_identity.py --check

# 发布 CI 门禁：占位/保留段/ST VID 等警告也会失败
python3 -I tools/usb_identity.py --check --strict

# 同时更新头文件 product 分支与 INF 所有硬件 ID；不构建
# pid.codes 路线（VID 保持 0x1209）：
python3 -I tools/usb_identity.py --set 0x1209 0x2000
# USB-IF/自有 VID 路线：
python3 -I tools/usb_identity.py --set 0x1234 0x2000

# 离线自测（临时目录；无网络/无硬件）
python3 -I tools/usb_identity.py --self-test
```

退出码：

| 码 | 含义 |
|---|---|
| 0 | 干净/成功；`--check` 有警告但未加 `--strict` 也是 0 |
| 1 | 错误：头文件/INF 不一致、非法 VID/PID、读/写失败等 |
| 2 | `--check --strict` 发现警告（占位、保留段、ST VID、默认 compat 等） |

工具的限制：

- 只改 `juxi_brand.h` product 分支与 INF 硬件 ID；
- `--check` 要求头文件使用 `0x` 十六进制字面量；`--show`/`--set` 对十进制
  字面量更宽松，`--set` 会写成 `0x...U`；
- 不改 INF 的 `[Strings]`/`DriverVer`/`CatalogFile`；
- 不改 `docs/`、README、cangaroo、主机工具；
- 不构建、不签名、不验证硬件；
- 注释保留，但可能因此留下旧 VID/PID 的文字说明，需要人工复核。`[KNOWN]`

---

## 附录 B：当前检查输出（2026-11-06）

```text
$ python3 -I tools/usb_identity.py --check --strict
usb_identity check
  header: firmware/Source/App/juxi_brand.h
  inf:    firmware/USB_DRIVER/juxi_usb2canfd.inf
  product: 0x1209:0x0001  INF: 0x1209:0x0001 (4 hardware ID line(s))
[WARN] product VID/PID is the pid.codes placeholder 0x1209:0x0001; development only, do not ship
[WARN] product PID 0x0001 is inside the pid.codes reserved 0xxx (0x0000-0x0FFF) segment; choose an unused PID outside 0xxx/1xxx (for example 0x2000-0x3FFF)
result: FAIL (strict: warnings are treated as errors)
$ echo $?
2
```

这说明发布门禁**当前能拦住占位身份**；`--check`（非 strict）退出 0，
用于日常开发；只有 `--strict` 才把警告当失败。`[KNOWN]`

---

## 附录 C：参考链接

- pid.codes howto（前置条件、fork/org/PID 条目流程、保留段）：
  https://pid.codes/howto/
- pid.codes 仓库：
  https://github.com/pidcodes/pidcodes.github.com
- pid.codes PID 列表（`1209/` 目录，选号前必须查）：
  https://github.com/pidcodes/pidcodes.github.com/tree/master/1209
- USB-IF（Vendor ID、会员/费用、合规）：
  https://www.usb.org/
- Microsoft 驱动文档（INF、签名、Partner Center）：
  https://learn.microsoft.com/windows-hardware/drivers/
- GNU GPL-3.0 全文与 FAQ：
  https://www.gnu.org/licenses/gpl-3.0.html
  https://www.gnu.org/licenses/gpl-faq.html
- 本仓库相关文档：
  - `docs/05-许可与合规决策.md`（GPL 义务、SLA0044 L-01）
  - `docs/07-cangaroo兼容性与错误帧上报.md`（cangaroo 探测）
  - `docs/10-构建与量产配置.md`（身份双模式、§4.7 发布清单）
  - `docs/08-串口协议解析与例程.md`（`V`/`0x8A` 协议验证）

> 链接与页面内容可能变化；执行前重新核对。本文不复制第三方页面的
> 费用数字或审核期限。`[COMMON]`
