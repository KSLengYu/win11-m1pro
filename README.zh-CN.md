# win11-m1pro

[English](README.md) | [简体中文](README.zh-CN.md)

包含 `Glass/`、`aura/`、`mu/`、ACPI 表与辅助脚本的单仓库，用于在 MacBook Pro 16 英寸 M1 Pro（`MacBookPro18,1` / `J316s` / `T6000`）上运行裸机 Windows 11 Pro ARM64，给折腾 `J316s` 或相近 `T6000` 机型的开发者参考。

本仓库只放源码、脚本和文档，不包含 `.sys`、`.exe`、`.fd`、`.wim`、任何签名证书/私钥，也不包含 `C:\Windows\ServiceState\AppleMesaBio\` 里的 Touch ID 状态文件。

## 目标硬件

- 机型：`MacBookPro18,1`，板号 `J316s`，SoC `T6000`（10 核，`G13S`），16 GiB 内存
- 屏幕：`3456x2234 @ 120 Hz`
- 无线：`BCM4387` Wi-Fi（`14e4:4433`）与蓝牙（`14e4:5f71`）
- 音频：`MCA0`（`ACPI\NTAS0080`），6 颗 `TAS2764`（`SN012776`）扬声器功放，`CS42L84` 3.5 mm 耳机编解码器
- 读卡器：Genesys Logic `GL9755` SDXC（`17a0:9755`），接在 `apcie` port 1
- 指纹：`ACPI\NTAS00B0`，T6000 冷启 SEP / Sepos13 / Mesa R3（`0x3352`）
- 实测系统：Windows 11 Pro ARM64（`26300.9457`，zh-CN），`testsigning = Yes`

## 目录说明

- `Glass/`（上游基线 `aurora-silicon/Glass@a5461e1`）：`AppleDisplay`（`Glass#117`）、`AppleBcmWifi` 0.151.0.2、`AppleBcmBluetooth` 0.36.0.0、`AppleMcaAudio` 0.4.8.0、`AppleMesaBio` 0.2.0.5、`AppleSdHost` 0.53.0.0、`AppleAic` / `AicHal` T6000 PCIe MSI bank `[1581, 1613)`、`AppleAopAudio`（T6000 在途未验通）、`AppleCpuFreqPep` T6000 温度键、`AppleSmcSensors` 1.0.7.1、Triton UMD 渲染修复、`AppleSpi3Diag` 单次中断 8 报告、`targets/j316s/`。
- `aura/`（上游基线 `aurora-silicon/aura@533c66e`）：`aura#965`/`#966`/`#777`、独立 `winmu` 全非 TZ RAM 读写映射、`AGBP`+`AGG1` GPU 移交、`BCM4387` PCIe port 0 + `NWH2` v2 DART、`GL9755` PCIe port 1 初始化（`dart-apcie1` SID 1 MSI doorbell 映射 `0xffffc000`）、`USB-DRD0`/`1`/`2` 映射、`dart-aop` 预处理、60 fps shadow tick、T6000/J316s Touch ID SEP 移交与 `XARTWIN1` 原生写窗口（`WINDOWS_TOUCHID=1`）。
- `mu/`（上游基线 `aurora-silicon/mu@9b0a3b7`）：`mu#52`/`#53`、`T600XFamilyPkg/AcpiTables/Cpus.asl` `_LPI` 空闲状态、`j316s-full-audio` 配置发布 `MCA0`（`NTAS0080`）、`XHC0`/`XHC1`、`AOPA`（`NTAS0081`）、门控 `MESA`（`NTAS00B0`，`NTASI_ENABLE_TOUCHID`），以及 `.github/workflows/build-mu-j316s.yml`。执行 **git submodule update --init --recursive** 拉取 `mu/` 下的微软 Mu 子模块。
- [acpi/J316MCA.asl](acpi/J316MCA.asl)：`MCA0`（`NTAS0080`）独立 SSDT，与 `NtasiMediaJ316s.h` 的 9 个 MMIO 窗口对应。
- [tools/mca/mca-probe-j316s.c](tools/mca/mca-probe-j316s.c)、[tools/mca/mca-dryrun-snapshot.c](tools/mca/mca-dryrun-snapshot.c)、[tools/mca/mca-phase2-listen.c](tools/mca/mca-phase2-listen.c)、[tools/mca/speakerguardd-j316s.c](tools/mca/speakerguardd-j316s.c)：只读 `IOCTL` 探针、dry-run 快照、Phase 2 扫频工具与 Windows `SGV2` 扬声器保护守护服务（用 `aarch64-w64-mingw32-clang -O2 -municode` 编译）。
- [tools/NotchGuard.cs](tools/NotchGuard.cs)：刘海安全区工具源码。
- [tools/build-and-deploy-stage2.sh](tools/build-and-deploy-stage2.sh)：构建 `aura` Stage 2 并可选经 SSH 部署 `stage2.bin`（参数/环境变量：`AURORA_TOOLS`、`ESP_PARTUUID`、`SSH_HOST`，可选 `--touchid` 和 `--winsleep`）。
- [tools/win-ssh-bootstrap.py](tools/win-ssh-bootstrap.py)：局域网一次性 HTTP 脚本，安装 Win32-OpenSSH ARM64（`--host-ip`、`--zip`、`--pubkey` 或 `--pubkey-file`）。
- [tools/fix-fonts.ps1](tools/fix-fonts.ps1)：恢复按 DPI 缩放的 `Microsoft YaHei UI` 字体（`AppliedDPI=192`、`H=-24`、`Q=5`）、`EnableTransparency=1`、阴影与 ClearType。
- [tools/fix-notch-and-power.ps1](tools/fix-notch-and-power.ps1)、[tools/tune-ui.ps1](tools/tune-ui.ps1)：Windows 桌面设置脚本。
- [docs/J316S_GAP_REPORT.md](docs/J316S_GAP_REPORT.md)、[docs/J316S_OFFLINE_KIT.md](docs/J316S_OFFLINE_KIT.md)：2026-12-19 至 20 日的历史排查与离线联调快照。

`aurora-installer` 未修改，直接使用上游 `c6cfa52`。

## 实测状态

- 启动：通过 `aura` Stage 2 + `mu`（`j316s-full-audio`）独立冷启进入桌面，部署完成后不再需要连接第二台 Mac。
- 显示与 GPU：`AppleAgxWddm` **0.1.960.6** + `AppleDisplay` 跑在 `3456x2234 @ 120 Hz`，`AgxwFirstDrawAll=0`；Triton UMD 补了局部 `DiscardView1`、多表面 `Present1` 索引选择、本地分配重封装，并关闭 `OutputMergerLogicOp`、限制 FL `11_0`，修好了浅色模式下快捷面板与微软登录界面 Direct2D 1/16 透明白图标和小黑块问题。
- 存储、SD 卡、USB、键鼠：NVMe、右侧 USB-C（`XHC2`）、SPI3 键盘触控板（`APPLE_SPI_MAX_REPORTS_PER_INTERRUPT=8`），以及 `GL9755` SDXC 读卡器（`AppleSdHost` **0.53.0.0**，`oem45.inf`，`NtasiSdHostDartMode=2` 50 MHz High Speed PIO，配合 T6000 AIC2 PCIe MSI bank `[1581, 1613)` 与 `dart-apcie1` SID 1 MSI doorbell 映射 `0xffffc000`）；64 GB `exFAT` 卡实测热插拔重挂载 `D:`（`PRESENT_NON_OK=0`、`CARD_ISR=2`、`PWR_CYCLES=6`、`LAST_PWR=0xBF`、`REQ=857/COMP=857`）。
- Wi-Fi：`AppleBcmWifi` **0.151.0.2** 正常联网。修复了 D0Exit 放弃 IOCTL 时漏放 `IoctlMutex` 导致的 `BugCheck 0x00000001 APC_INDEX_MISMATCH`（`Wdf01000.sys+0x1b3c0`），并在息屏时保持轮询定时器存活，避免 `BCM4387` 出现 `0xC0000001` / Event ID 5002 断连循环。
- 蓝牙：`BCM4387` 驱动 **0.36.0.0** 已接入 DART 客户端支持。
- 音频：`AppleMcaAudio` **0.4.8.0**（`oem42.inf`），同时支持内置 6 扬声器与 3.5 mm 耳机口（`CS42L84` 挂在 `i2c2 @ 0x4B`，Cluster 2 `TXA` / ADMAC ch 8，`ACXJACK` 插入检测 `JackPlugStatus=0x0F`、`JackHeadsetType=1`，硬件音量与静音可用）。
  - 6 扬声器在内核内做 48 kHz 纯定点二分频（45 Hz BW4 次声波高通 + 1 kHz LR4 分频）、最多 63 抽头 Q1.31 FIR 与峰值/冲程限幅，`TAS2764` `TDM_CFG4=0x12`（`SenseUseRxb=0`，`SeenLiveMask=0x3F`）。
  - 运行 `SpeakerGuardJ316s`（`speakerguardd-j316s.exe`，默认 `-6.0 dB`、`DvcFloorRaw=12`，250 ms 租约每 100 ms 续期）实测：150 Hz 下低音 `1288..1303 mV / 567..583 mW`、高音 `7..8 mV / 1 mW`；3 kHz 下低音 `14..15 mV / 0 mW`、高音 `1253..1254 mV / 526..534 mW`；`Fault=0x00`、`Tripped=0`、`Underruns=0`。停止服务后 500 ms 内回落到 `-20.0 dB`（`DvcFloorRaw=40`）。
- CPU 调频、传感器、电源与睡眠：`AppleCpuFreqPep` 读取 T6000 die 与 4 颗 skin SMC 温度键（`die=59.7C skin=31.0C`，`2064/3228/3228 MHz`，`throttles=0`，`fail=0`）；`AppleSmcSensors` 1.0.7.1 解析 8 字节 `ioft` 与 J316s GPU 温度；`AppleSepAttest` 1.0.0.0 与 `ApplePmp` 1.0.9.0 正常加载（`NON_OK_DEVICES_COUNT=0`）。`_LPI` 深度空闲（`T600XFamilyPkg/AcpiTables/Cpus.asl`，FFixedHW PSCI 1.1 `WFI` + `CorePowerDown`）已生效：10 核均上报 `IdleStateCount=2`、`IdleImplementation=3`，2 秒采样 `_Total C1 d=4199`、`C2 d=10192`，约 98% 空闲时间在 `C2`。Stage 2 开启 `winsleep=1` 后 `ACPI\PNP0D80\1` 正常、`powercfg /a` 显示待机（S0 低电量待机）网络已连接，实测睡眠唤醒可用。
- 键盘背光与电池：`AppleKbdBacklight` 可点亮（`DefaultBrightness=160`，`IdleOffSeconds=0`）；`AppleSmcBattery` **0.5.2.0** 在任务栏托盘正常显示电量与充电状态。
- Touch ID：`AppleMesaBio` **0.2.0.5**（`oem36.inf`）配合 `aura`（`WINDOWS_TOUCHID=1`）和 `mu`（`NTASI_ENABLE_TOUCHID=1`）。实测 Windows Hello 录入、首次秒解、连续 3 次错手指拒识（3 次共 `1.64 s`，间隔 `1.26 s`、`0.38 s`）后换正确手指立刻解锁（`+1.18 s`），以及冷重启持久化（`DiagKsStep=69`、`DiagEnrolledCount=1`、`DiagXartRefusals=0`），状态存于 `C:\Windows\ServiceState\AppleMesaBio\`；macOS 启动与 Touch ID 均保持正常。
- 刘海安全区：[NotchGuard.cs](tools/NotchGuard.cs) 负责避让屏幕顶部刘海区域。

## 编译开关、安全默认值与宿主机测试

`Glass/` 里的默认扬声器源码维持 fail-closed：

- `AppleSpeakerSafetyCore.h`：`NTASI_SPKSAFE_OUTPUT_AUTHORISED` 默认 `0`，`NTASI_SPKSAFE_SGV2_UNLOCK_ALLOWED` 默认 `0`（即使开启也硬限制上限 `-3.0 dB` / `DVC=6`）
- `AppleMcaRenderCore.h`：`NTASI_MCA_RENDER_PHASE` 默认 `NTASI_MCA_RENDER_PHASE_DRY_RUN`（`1`）
- `AppleMcaAudio.inx`：`AllowSpeakerRender=0`，`SpeakerAudible=0`，`SpeakerguardRequired=1`

实测通过的 **0.4.8.0** 受保护 SGV2 二进制使用 `-DNTASI_SPKSAFE_OUTPUT_AUTHORISED=1 -DNTASI_SPKSAFE_SGV2_UNLOCK_ALLOWED=1 -DNTASI_MCA_RENDER_PHASE=NTASI_MCA_RENDER_PHASE_AUDIBLE` 编译，配合 `SpeakerGuardJ316s` 系统服务，并在 `HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\NTAS0080\0\Device Parameters` 下设置以下 `DWORD`：

- `AllowSpeakerRender=1`
- `SpeakerAudible=1`
- `SenseUseRxb=0`（`0`=Cl0 RXA，`1`=Cl0 RXB，`2`=Cl1 RXB 从时钟）

J316s 上的 `AppleSdHost` 需在 `HKLM\SYSTEM\CurrentControlSet\Services\AppleSdHost\Parameters` 下设置 `NtasiSdHostDartMode=2`（`DWORD`）强制走 50 MHz PIO 模式。

Touch ID 开关默认关闭，需在 `aura/` 与 `mu/` 两边配对开启：

- `aura/`：构建时传 `WINDOWS_TOUCHID=1`（或给 [tools/build-and-deploy-stage2.sh](tools/build-and-deploy-stage2.sh) 加 `--touchid`）。
- `mu/`：构建 `MacBookPro16Late2021Pkg` 时设 `NTASI_ENABLE_TOUCHID=1`。
- 不要删除 Windows 上的 `C:\Windows\ServiceState\AppleMesaBio\`，里面存着 keybag 和原始 `xart-previous.bin` 备份。

在仓库根目录执行宿主机测试：

```sh
sh Glass/drivers/AppleMcaAudio/tests/run-host-tests.sh
sh Glass/drivers/AppleCpuFreq/tests/run-host-tests.sh
sh Glass/drivers/AppleSdHost/tests/run-host-tests.sh
sh Glass/drivers/AppleBcmBluetooth/tests/run-host-tests.sh
sh Glass/drivers/AppleBcmCommon/tests/run-host-tests.sh
sh Glass/drivers/AppleBcmWifi/tests/run-host-tests.sh
sh Glass/drivers/AppleMesaBio/tests/run-host-tests.sh
```

## 当前局限

- `GL9755` SDXC 目前走 PIO 模式（`NtasiSdHostDartMode=2`）：T6000 物理内存起始于 `0x100_0000_0000`（41-bit）而 `dart-apcie1` 为 36-bit IOVA 总线，1:1 bypass ADMA2 会超时（`0xC00000B5`）。
- Modern Standby（`winsleep=1`）可正常唤醒；唤醒时硬件光标会略早于 DWM 画面出现，偶发闪一下窗口。
- 长按电源键 10 秒强制断电后，偶发 Touch ID 传感器 SPI 初始化失败（`DiagSensorRc=-8`），正常重启一次即可恢复，已录入指纹不受影响。
- `AppleAgxWddm` **0.1.960.6** 早期出现过一次 `BugCheck 0x00000119`（`VIDEO_SCHEDULER_INTERNAL_ERROR`，`0x2`，`0xC000000D`），原因未定位。
- 左侧两个 USB-C 口（`XHC0`/`XHC1`，已在 `a65bdad` 推送，实体设备插拔未验通）：`ACPI\PNP0D15\{0,1}`（IRQ `36`/`37`、MMIO `0x60010000`/`0x60020000`）与 `ROOT_HUB30` 枚举 `OK`，但 `NTASI_USB3_PIPE_SWITCH_PORT_MASK` 仍是 `0x4`（只切通右侧口），需改为 `0x7` 后才能测通左侧实体设备。
- 内置 PDM 麦克风（`AOPA` / `ACPI\NTAS0081` / `AppleAopAudio`，已在 `a65bdad` 推送，未验通）：已确认 SRAM `0x293C00000`（`BootargsPlausible=1`），随后连续遇到四个问题：（1）`a65bdad` 中 `hv_j316s_prepare_aop_dart()` 漏切 `dart-aop` SID 7 bypass（保持 `0x80` translate），并误把 DAPF `0x29380C000` 当第二 bank；（2）双流进入 bypass（`0x1100`、`DataPathState=1`）后，RTKit 因系统端点缓冲应答位掩码写反（`~NTASI_RTKIT_MGMT_TYPE_MASK`）超时（`0xC00000B5`、`I2A=0x24401`、`A2I=0x408c01`）；（3）热重启不复位 AOP `CPU_RUN=1`；（4）触发 AOP 启动的轮次伴随 `AppleBcmWifi` 在 `WifiDeviceInitialize` 报 `0xC0000001`（`pnputil /restart-device` 可恢复），且本地未推送的 `KeDelayExecutionThread` 轮询改动（**0.1.356.426**）受 Windows 15.625 ms 时钟滴答影响把启动超时放大到约 2~3 分钟。
- 摄像头（`ISP`）、`ANE`、`AVD`/`AVE` 以及外接显示（HDMI / USB-C DP Alt-Mode）尚未接入。
- 所有自编译驱动需要 `bcdedit /set testsigning on` 与自签名 catalog，反作弊和部分 DRM 会拒绝测试签名。
- `aura/` Stage 2 使用 `FILE_LIMIT=0x200000`，高于默认 `0x120000` 断言。

## 致谢

- `aurora-silicon`（`https://github.com/aurora-silicon`）：上游 `Glass`、`aura`、`mu` 代码库。
- `Asahi Linux`（`https://asahilinux.org`）：Apple Silicon 硬件文档与寄存器参考（`T6000` / `J316s` 的 DART、MCA/TAS2764、SEP/Mesa）。

## 许可

本仓库根目录文件采用 MIT 许可，见 [LICENSE](LICENSE)。各子目录沿用上游各自许可（`Glass/`：MIT/SPDX，`aura/`：GPL-2.0-only，`mu/`：BSD-2-Clause-Patent / 文件头声明）。
