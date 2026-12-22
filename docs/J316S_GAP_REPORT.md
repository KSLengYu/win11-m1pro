# Aurora Silicon `j316s` (M1 Pro 16" / `T6000` / G13S) 完整缺口报告

> 历史快照（2026-12-19 排查记录）。当前进度与实机状态见 [README.zh-CN.md](../README.zh-CN.md)。

核查日期：2026-12-19  
本机硬件（`ioreg` / `sysctl` 实测确认）：
- 机型：`MacBookPro18,1` / 板号 `J316s`（16-inch Late 2021）
- SoC：`T6000`（M1 Pro，单 Die，10 核：`2E + 4P + 4P`），16 GB RAM，`3456 x 2234` 120 Hz ProMotion 屏
- 无线：Wi-Fi `pci14e4,4433`（`BCM4387`，`s=C2`，`P=madagascar`），蓝牙 `vendor-id=0x05ac`（`bluetooth,n88`）
- 当前系统：`macOS 26.6.2`（`25G83`）— 未改动任何分区、NVRAM、`bputil`/`csrutil`/`kmutil` 或系统设置。

工作区（全部克隆自 `unified-windows` / `main`，浅克隆）：
- `<workspace>/Glass`（`unified-windows`）
- `<workspace>/aura`（`unified-windows`）
- `<workspace>/mu`（`unified-windows`）
- `<workspace>/aurora-installer`（`main`）

---

## 1. TL;DR：到底还差什么？

**结论：`j316s` 在社区里已经真跑通 Windows 11 25H2（`26200.8037`）桌面、内置 NVMe、10 核 CPU、SPI3 键鼠、BCM4387 Wi-Fi 和 120 Hz ProMotion `AppleAgxWddm`（G13S + DCP IRQ 845），但这些成果还散落在 6 个未合并的 Open PR 里，且主干 `unified-windows` 尚未收口。**

目前 `j316s` 距离“开箱即用”还卡在 5 件具体事上：
1. **代码分散在未合并 PR**：`mu` 主干 `Platform/Features.py:221-226` 里 `"j316s"` 的 `"on"` 还是空元组 `()`；完整的 `j316s` ACPI/存储/USB-C/SMC 和 GPU/DCP 发布都在 `mu#52`、`mu#53` 里。
2. **独立启动（不接第二台 Mac）未合入/未实机签收**：`aura/src/hv/windows/hv_platform.c:294-311` 里 `J316s` 缺少 `.standalone_board_prep = true`（`aura#965` draft）；独立 Mu 启动时 `dart-dcp` / `dart-disp0` 页表在 guest RAM 之上未映射（`aura#966` draft，对应 `aura#866`）。
3. **缺少 `Glass/targets/j316s/` 目标清单**：目前 `Glass/targets/` 只有 `j414s`、`j514s`、`j714s`、`j804`，没有 `j316s/target.json`。
4. **外设与体验残缺**（相对主力 `j516c` / `j813`）：
   - **音频**：主干未启用 `j316s`；`Glass#114` 只做到 CS42L84 耳机口 + T6000 DMA + AOP 麦克风（未合并且有冲突），**内置扬声器保护渲染还未打通**。
   - **蓝牙（BCM4387 `14e4:5f71`）**：`AppleBcmBluetooth/README.md:21` 明确写着 **"BCM4387 physical constants: Fail closed until a complete variant entry is available"**（无可用物理变体表）。
   - **Wi-Fi（BCM4387 `14e4:4433`）**：`AppleBcmWifi.inx:32` 已绑 `DEV_4433`，但完整运行修复分散在三个冲突的 Open PR（`Glass#77`、`Glass#115`、`Glass#156`）里，全部 `dirty`。
   - **WinUI 3 / XAML 字体与图标渲染**：`Glass/drivers/AppleAgxWddm/STATUS.md:34-38` 记录 `j316s` 上 WinUI 3 / 设置 / 快速设置仍存在缺字/花字/图标发虚，且 `tritonPresentPublishDirect` 管线未在 G13 开启。
   - **USB4 / 雷电 eGPU / 外屏 DP Alt-Mode**：`AppleTypeC` 与 `AppleUsb4` 尚无完整的 `T6000` 适配验证（`j316s` 目前主要靠右侧 `XHC2` 跑 inbox `usbxhci.sys`）。
   - **SD 读卡器（GL9755）、摄像头（ISP）、NPU（ANE）、视频硬解/硬编（AVD/AVE）、Touch ID、睡眠 S0ix/S4、Hyper-V/WSL2 (`SW-vEL2`)**：均未完成 `j316s` 实机签收。
5. **需要测试签名 + 本机外置固件 + 无官方一键安装器**：`Glass` 无 GitHub Release；所有驱动需 `bcdedit /set testsigning on` 自签/自编译（交叉编译需提取 WDK + Windows SDK `10.0.26100.6584`）。

---

## 2. `j316s`（M1 Pro 16" / `T6000`）子系统逐项清单

| 子系统 | 主干 `unified-windows` 状态 | 未合并 PR | 实际缺口 |
| :--- | :--- | :--- | :--- |
| **启动 / 独立 Mu（去双机）** | 🟡 仅双机宿主启动可用；`mu/Platform/Features.py:225` `"on": ()`；`aura/src/hv/windows/hv_platform.c:294` 无 `standalone_board_prep` | `aura#965` (draft), `aura#966` (draft), `mu#52` | 独立 ESP 启动缺 SPI3/USB-C 上电与 T6000 display DART 页表映射（`aura#866`）；实机未验 |
| **内置 NVMe 存储** | ✅ `AppleNvme.sys` `T6000`/SART3 支持已合入（宿主机 `T6000+` 单测通过） | `mu#52` | 缺 `mu#52` 里的 `pmgr_east` ANS2 PCD 和 `CSRT` `ALI2` 别名；合入后 `ausfuhrlich` 已实测从内置盘进 Win11 桌面 |
| **CPU / SMP / 中断 / DVFS** | ✅ `AicHal`（AIC2, CSRT `APPL0008`）+ `AppleCpuFreqPep`（T6000）已合入 | `mu#52` | 缺 `mu#52` 的 10 核 `Cpus.asl`、`GTDT.aslc`（29/30/27/26）和 `CSRT`；注意 `STATUS.md:36` 曾记 `j316s` 卡 600 MHz，`mu#52` 已测 10 核 `AppleCpuFreqPep` |
| **内置显示（120 Hz ProMotion）** | ✅ `AppleAgxWddm.sys` + `AppleDisplay.sys` G13S/DCP 已合入 | `mu#53`, `Glass#156` (draft) | 缺 `mu#53` 发布 `NTAS0024` + DCP IRQ `845` + 可变 `1–4 GiB` AGBP v1（`2.5 GiB`）；`T6000-G13-PORT.md:271-309` 列出的 5 处 Mu 改动待合 |
| **3D GPU（D3D12/D3D11/Vulkan）** | ✅ `G13S` initdata + command materializers 已合入；`mesa` 已识别 `AGX_CHIP_G13X` | `mu#53` | 实测 `aurora-gears-test` 100/100 帧、`presents=809/809, TDR=0`；**仍未修**：WinUI 3/XAML/设置缺字或花字、图标发虚、G13 直出管线（`STATUS.md:34-38`） |
| **外屏（USB-C DP Alt-Mode）** | ❌ 未验证（`AppleDisplayExt` 有零星 `T6000` 引用） | — | 需在 `j316s` 上完成 `AppleTypeC` + `AppleDisplayExt` 联调 |
| **内置键盘 / 触控板（SPI3）** | 🟡 `AppleSpi3Diag.sys` (`ACPI\NTAS0001`) 统一支持 `T8103`/`T6000` | `mu#52`, `aura#965`, `Glass#156` | `mu#52` 实测可用；独立启动需 `aura#965` 上电 SPI3；压感/手势细化与生产去日志验收待做 |
| **Wi-Fi（BCM4387 `14e4:4433`）** | 🟡 `AppleBcmWifi.inx:32` 已绑 `DEV_4433` | `Glass#77` (dirty), `Glass#115` (dirty), `Glass#156` (draft/dirty) | 3 个 PR 功能重叠且均冲突：`#77` 已实测 `632/329 Mbit/s`、修漫游扫描断流；`#115` 含 `DartBypass`；`#156` 面向 `j314s` 并改 CR4 TCM；需要择优/合并成干净 PR |
| **蓝牙（BCM4387 `14e4:5f71`）** | ❌ 未完成 | — | `AppleBcmBluetooth.inx:32` 虽列出 `DEV_5F71`，但 `README.md:21` 明确 `BCM4387` 物理常量未补全、默认 fail-closed |
| **音频（扬声器 / 耳机 / 麦克风）** | ❌ 主干未启用 | `Glass#114` (dirty) | `#114` 补了 CS42L84 耳机口 + T6000 SIO-DART/ADMAC + AOP 麦，但合并冲突；**内置扬声器保护渲染（6× TAS2764 + `speakerguardd` v2）未打通** |
| **USB-C / USB4 / 雷电 eGPU** | 🟡 `XHC2` inbox `usbxhci.sys` 可用（经 `mu#52`） | `mu#52`, `aura#965` | `AppleTypeC` / `AppleUsb4` / `AppleUsb4Net` 未在 `j316s` 实测或完成 `T6000` ACPI 发布 |
| **SD 读卡器（GL9755）** | ❌ 未签收 | — | `AppleSdHost`（0.5）只启动控制器，读卡 I/O 仍未完成（全机型共通） |
| **SMC / 电池 / 风扇 / 背光 / 盖子** | 🟡 驱动通用已合入 | `mu#52` | `mu#52` 补了 `SMCG`/`BAT0`/`PBTN`/`SMCS`/`LID0`/`KBL0` 并实测全部 `Status=OK`（待合并） |
| **PMP / 传感器 / 摄像头 / NPU / AVD / AVE** | 🟡 代码里有零星 `T6000` 分支（`ApplePmp`, `AppleIsp`, `AppleAvd`, `AppleAve`）；`AppleAne` 无 `T6000`/`H13` 匹配 | — | 均未在 `j316s` 上完成 ACPI 发布与实机签收 |
| **Touch ID（MesaBio）** | ❌ 未完成 | — | 无 `j316s` SEP/xART 适配（`j516c` 也仅 stub） |
| **睡眠（S0ix / S4）** | 🟡 `aura/src/hv/windows/hv_sleep.c:84-95` 已有 `T6000` 描述符（`HV_SLEEP_ARCH_CYC_OVRD`, `HV_SLC_NONE`） | — | 未在 `j316s` 实机验证 S0ix/S4 |
| **Hyper-V / WSL2（`SW-vEL2`）** | 🟡 M1 `j313` 已通 `SW-vEL2`；`j316s` 未在矩阵标通 | — | 需在 `j316s` 实机验证 10 核 `SW-vEL2` + vGICv3 |
| **Secure Boot / SEP 证明** | 🟡 `aura/src/hv/windows/hv_secboot.c:128` 已包含 `T6000` | — | 未在 `j316s` 实机验证（Windows 驱动本身仍需 Test Signing） |
| **`targets/j316s/` 目标清单** | ❌ 缺失 | — | `Glass/targets/` 只有 `j414s`/`j514s`/`j714s`/`j804` |

---

## 3. 相关 Open PR 一览（截至 2026-12-19）

| 仓库 PR | 状态 | 作者 / 更新 | 作用与风险 |
| :--- | :--- | :--- | :--- |
| `aurora-silicon/mu#52` | Open / clean | `ausfuhrlich` / 2026-12-15 | `+1373/-64`（19 文件）：补齐 `MacBookPro16Late2021Pkg` + `T600XFamilyPkg` 全套 ACPI/PEI/CSRT/GTDT/电池/背光/传感器。**实测进 Win11 25H2 桌面。** |
| `aurora-silicon/mu#53` | Open / clean | `ausfuhrlich` / 2026-12-14 | `+313/-65`（3 文件）：`T6000/G13S` GPU/DCP ACPI 发布、DCP IRQ `845`、1296 MHz、可变 `1–4 GiB` AGBP v1。**实测 `presents=809/809, TDR=0`。** 待补 `j414s`/`j516c` 回归。 |
| `aurora-silicon/aura#965` | Open / **Draft** / clean | `DjDeveloperr` / 2026-12-20 | `+60/-0`（2 文件）：为 `J316s` 和通用 `T6000` 打开 `standalone_board_prep`，独立 Mu 启动时给 SPI3 和 USB-C 上电。Linux GCC/Clang 单测通过，**待实机验。** |
| `aurora-silicon/aura#966` | Open / **Draft** / clean | `DjDeveloperr` / 2026-12-20 | 独立 Mu 启动时映射 `T6000` 格式的 `dart-dcp`/`dart-disp0`/`PIODMA` 页表（修 `aura#866` 第 1 项）。76/76 单测通过，**待 `j316c` + 另一台 M1 Pro/Max 实机验。** |
| `aurora-silicon/Glass#77` | Open / **dirty** | `ausfuhrlich` / 2026-12-17 | `+1862/-279`：BCM4387 (`j316s`) Wi-Fi + T6000 42-bit DART2 SID-1 bypass + 修漫游扫描卡死 + live RSSI。**实测 `632/329 Mbit/s`。** 需 rebase。 |
| `aurora-silicon/Glass#115` | Open / **dirty** | `ElfariaKensington` / 2026-12-17 | `+1791/-226`：BCM4387 + BCM4378 + `DartBypass` + 高速轮询。与 `#77` 大面积冲突，需要整合去重。 |
| `aurora-silicon/Glass#156` | Open / **Draft** / **dirty** | `erikkunz` / 2026-12-18 | `+710/-60`：`j314s`（同 `T6000`）BCM4387 CR4 TCM + `dart,t6000` 最小写权限 + `j314s`/`j316s` 帧缓冲模式。 |
| `aurora-silicon/Glass#114` | Open / **dirty** | `ElfariaKensington` / 2026-12-15 | `+2142/-679`：`j316s` CS42L84 耳机 + T6000 SIO-DART/ADMAC DMA + AOP 麦克风。需 rebase（保留 `j313` 与 `speakerguardd` v2）。 |

---

## 4. `macOS 26.6.2 (25G83)` 固件兼容性结论

**结论：完全不是死结，甚至非常利好。**
1. `aurora-installer/asahi_firmware/restore-images.json:10-13` **已经把 `macOS 26.6.2 (25G83)` 列为官方 pinned 恢复镜像**（同时包含 `13.5 / 22G74` 和 `27.2 / 26B123`）。
2. `aurora-installer/macOS/Sources/AuroraAppleInstaller/NativeInspectionPolicySource.swift:115-119` 中 `"j316s"` 最低固件门槛是 **`"12.0"`**（默认推荐构建为 `"26B123"` / macOS 27.2，用于系统固件或新机型）。
3. `Glass/drivers/AppleAgxWddm/T6000-G13-PORT.md:3` 明确 `T6000 / G13S` 显卡驱动使用的是 **firmware `13.5`（`22G74`）ABI**——和 Asahi Linux 一样，装在独立 APFS 卷里的 stub 引导环境可以自带 `13.5` 固件，无需强制把你的主系统 `26.6.2` 升级到 `27.2`。
4. **唯一需要注意**：如果以后用 `Glass` 提取 `26.6.2` 的音频调音或 BCM4387 无线固件，优先验证 SHA-256 与 manifest 匹配（`aurora-installer` 里的 `audio_tuning.py` 从 pinned restore image 提取；BCM4387 无线固件放 `C:\NTASI\wireless\manifest.json`）。

---

## 5. 本机宿主机测试结果（实测）

在当前这台 M1 Pro (`Apple clang 21.0.0`, `Python 3.15.3`) 上直接执行：
```bash
cd <workspace>/Glass
python3 tests/check-kernel-safety.py && ./tools/driver test all
```
- **退出码：`0`**（耗时 `3m44s`）
- **`kernel-safety`**: `4 drivers clean`（`AppleAgxWddm` 内部检查 `158 sources clean`）
- **`platform host tests`**: **`43 run, 0 failed`**（含 ASan/UBSan；README 写 47 套，本机脚本实际运行 43 套全过）
- 关键 `T6000` / `j316s` 相关子项均通过：
  - `AppleNvme`: `apple-ans-e2e: T6000+ + ASC v4 + SARTv3 boot/read/write/flush/restart passed`
  - `AppleAgxWddm`: `agxw-contract: OK (624 checks)`, `agxw-g17-pipeline: OK (429 checks)`, `agxw-agx3-boot-regionc: PASS`
  - `AppleBcmWifi`: `all suites passed`
  - `AppleBcmBluetooth`: `PASS`（合成/协议层；物理 `4387` 仍 fail-closed）
  - `AppleMcaAudio` / `AppleAopAudio` / `AppleDisplay` / `AppleDart` / `AppleSpiHid` / `AppleTypeC` / `AppleUsb4` / `AppleSdHost` / `AppleSmc*`: 全部 `PASS`
- 少量预期跳过项（无外置构建产物/ADT）：`AppleSdHost` 跳过 image check、`AppleSdhc` 跳过 ADT contract、`AppleSerial` 跳过 `hv_xfer.h` ABI parity（因为仓库旁是 `aura` 而不是 `m1n1`）。

---

## 6. 最值得花 AI 算力的切入点（零风险本地可做）

1. **补齐 `Glass/targets/j316s/` 目标清单**：参照 `targets/j414s/target.json` 写出 `j316s/target.json`（匹配 `MacBookPro16Late2021`、3 个 USB-C 口与 `mu#52/#53` + `aura#965/#966` 构建路径），直接能给上游提 PR。
2. **帮上游解冲突 / 合一 BCM4387 Wi-Fi PR（`Glass#77` vs `#115` vs `#156`）**：三个 PR 都 `dirty`，且 `#156` 有 CR4 TCM 修复、`#77` 有实测 `632 Mbps` 与漫游防冻结、`#115` 有 `DartBypass`，最适合 AI 做三方 diff 对比、去重并跑全套 host tests。
3. **补齐 `AppleBcmBluetooth` 的 `BCM4387 (14e4:5f71)` 物理变体表**：对照 Asahi Linux `hci_bcm4377` 和本机 `ioreg` 参数，把目前 fail-closed 的 `4387` 变体表写出来并补齐 host tests。
4. **Rebase `Glass#114`（`j316s` 耳机口 / AOP 麦克风）** 或 **排查 `AppleAgxWddm` G13 WinUI 3 缺字/花字问题**（`STATUS.md:34-38`）。
5. **实机测试（回家有双机 + 备份 + 独立测试卷之后）**：直接基于 `mu#52` + `mu#53` + `aura#965` + `aura#966` 测试，**不要动当前主力 macOS 卷**。
