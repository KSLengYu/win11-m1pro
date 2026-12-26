# win11-m1pro

[English](README.md) | [简体中文](README.zh-CN.md)

包含 `Glass/`、`aura/`、`mu/`、ACPI 表与辅助脚本的单仓库，用于在 MacBook Pro 16 英寸 M1 Pro（`MacBookPro18,1` / `J316s` / `T6000`）上运行裸机 Windows 11 Pro ARM64，给折腾 `J316s` 或相近 `T6000` 机型的开发者参考。

本仓库只放源码、脚本和文档，不包含 `.sys`、`.exe`、`.fd`、`.wim`、任何签名证书/私钥，也不包含 `C:\Windows\ServiceState\AppleMesaBio\` 里的 Touch ID 状态文件。

## 目标硬件

- 机型：`MacBookPro18,1`，板号 `J316s`，SoC `T6000`（10 核，`G13S`），16 GiB 内存
- 屏幕：`3456x2234 @ 120 Hz`
- 无线：`BCM4387` Wi-Fi（`14e4:4433`）与蓝牙（`14e4:5f71`）
- 音频：`MCA0`（`ACPI\NTAS0080`），6 颗 `TAS2764`（`SN012776`）扬声器功放，`CS42L84` 3.5 mm 耳机编解码器，`AOPA`（`ACPI\NTAS0081`）三麦 PDM 阵列
- 读卡器：Genesys Logic `GL9755` SDXC（`17a0:9755`），接在 `apcie` port 1
- 指纹：`ACPI\NTAS00B0`，T6000 冷启 SEP / Sepos13 / Mesa R3（`0x3352`）
- 实测系统：Windows 11 Pro ARM64（`26300.10251`，zh-CN），`testsigning = Yes`

## 目录说明

- `Glass/`（上游基线 `aurora-silicon/Glass@a5461e1`）：`AppleDisplay`（`Glass#117` + D0 唤醒暂缓解黑屏与 250 ms 光标 holdoff + 原生 VidPN Source 1 / Target 1 外屏桥接）、`AppleAgxWddm` 0.1.960.20（EL2 裸机 UAT TLBI HVC + 唤醒光标同步 + `AgxwFirstDrawAllowList` + 动态 `FriendlyName` + 内屏 `disp0` 硬件缩放分辨率 + 双源 MPO3 与 `ExtPipe` + `Apple Inc.` / `Apple M1 Pro G13S` 命名 + 门控 WDDM 2.7 框架）、`AppleBcmWifi` 0.151.0.2、`AppleBcmBluetooth` 0.36.0.0、`AppleMcaAudio` 0.4.8.0、`AppleMesaBio` 0.2.0.5、`AppleSdHost` 0.54.0.2（T6000 `dart-apcie1` 两级动态 ADMA2）、`AppleAic` / `AicHal` T6000 PCIe MSI bank `[1581, 1613)`、`AppleTypeC` 0.4.0.6、`AppleUsb4` 1.1.4.4（在研）、`AppleDisplayExt` 0.1.44.0（LG UltraGear `2560x1440 @ 200 Hz` `EP 0x37` IOMFB `D589` VSync + EDID `0xFD`/FreeSync VRR 解析 + 开机黑屏初始化 + 内核态零拷贝接口 + `EP 0x29` `DCPAVAudioInterface` 实测通；`AppleDisplayExtIdd` 移入可选兜底）、`AppleDpAudio` 0.1.3.0（T6000 SIO `sio_dart` SID 0 ACX DP 音频，48 kHz 16/24-bit 实测通）、`AppleAopAudio` 0.1.357.174 + `AppleAopMicApo.dll` / `mic-dsp-ctl.exe`、`AppleAopSensors` 1.0.357.232 + `aop-sensors-ctl.c`、`AppleCpuFreqPep` T6000 温度键与双 P 簇 LPM、`AppleSmcBattery` 0.5.3.0、`AppleSmcGpio` 0.7.9.0、`AppleSmcSensors` 1.0.8.0、`AppleAne` 0.2.10.0（T6000 H13 直连 MMIO + SID `0..15` + 推理已实测）、`AppleIsp` 0.3.22.0（T6000 ISP11 + IMX558 1080p/720p 全范围 BT.709 MF RGB32/NV12 实测可用）、`AppleAvd`（T6000 `avd-fw-v3-t0` 逐字节 H.264/HEVC 硬解已实测）、`AppleAve`（T6000 `6070.11.1` / `22G74` + `AuroraVideoEncMft.dll` H.264/HEVC 硬编已实测）、`AppleNvram` 0.2.0.1 + `aurora-bless.exe`（SPI1 NOR NVRAM 与切回 macOS 工具）、Triton UMD 渲染修复、`AppleSpi3Diag` 单次中断 8 报告、`targets/j316s/`。
- `aura/`（上游基线 `aurora-silicon/aura@533c66e`）：`aura#965`/`#966`/`#777`、独立 `winmu` 全非 TZ RAM 读写映射、`AGBP`+`AGG1` GPU 移交、`BCM4387` PCIe port 0 + `NWH2` v2 DART、`GL9755` PCIe port 1 初始化（`dart-apcie1` SID 1 MSI doorbell 映射 `0xffffc000`）、`USB-DRD0`/`1`/`2` 映射、`dart-aop` 预处理、60 fps shadow tick、`HV_GPU_TLBI_CTL_MAGIC` EL2 裸机（`HCR_EL2.{VM,DC}=0`）外共享 GPU UAT TLBI HVC、T6000/J316s Touch ID SEP 移交与 `XARTWIN1` 原生写窗口（`WINDOWS_TOUCHID=1`）。
- `mu/`（上游基线 `aurora-silicon/mu@9b0a3b7`）：`mu#52`/`#53`、`T600XFamilyPkg/AcpiTables/Cpus.asl` `_LPI` 空闲状态、`j316s-full-audio` 配置发布 `MCA0`（`NTAS0080`）、`XHC0`/`XHC1`、`AOPA`（`NTAS0081`）、门控 `MESA`（`NTAS00B0`，`NTASI_ENABLE_TOUCHID`），以及 `.github/workflows/build-mu-j316s.yml`。执行 **git submodule update --init --recursive** 拉取 `mu/` 下的微软 Mu 子模块。
- [acpi/J316MCA.asl](acpi/J316MCA.asl)：`MCA0`（`NTAS0080`）独立 SSDT，与 `NtasiMediaJ316s.h` 的 9 个 MMIO 窗口对应。
- [tools/mca/mca-probe-j316s.c](tools/mca/mca-probe-j316s.c)、[tools/mca/mca-dryrun-snapshot.c](tools/mca/mca-dryrun-snapshot.c)、[tools/mca/mca-phase2-listen.c](tools/mca/mca-phase2-listen.c)、[tools/mca/speakerguardd-j316s.c](tools/mca/speakerguardd-j316s.c)：只读 `IOCTL` 探针、dry-run 快照、Phase 2 扫频工具与 Windows `SGV2` 扬声器保护守护服务（用 `aarch64-w64-mingw32-clang -O2 -municode` 编译）。
- [tools/NotchGuard.cs](tools/NotchGuard.cs)：刘海安全区工具源码。
- [tools/smc-fan-ctl.c](tools/smc-fan-ctl.c)：SMC 风扇、电池与充电上限命令行工具（`status` / `set` / `auto` / `charge-limit`，用 `aarch64-w64-mingw32-gcc -O2 -lsetupapi` 编译）。
- [tools/j316s-brightness-ctl.ps1](tools/j316s-brightness-ctl.ps1)：WMI 屏幕亮度调节与 `ADRT` 遥测脚本（`-Get` / `-Set` / `-Step` / `-Diag` / `-LuxToPercent`）。
- [tools/aurora-auto-light/](tools/aurora-auto-light/)：自动亮度与键盘背光服务（`AuroraAutoLight`），联动 `AppleAopSensors`（`Redbird` ALS + 铰链角度）、`\\.\LCD` 与 `AppleKbdBacklight`。
- [tools/aurora-avd-mft/](tools/aurora-avd-mft/)：独立 `GPL-2.0-only` 目录，提供 `AppleAvd` 完整 H.264 与 HEVC（H.265）硬解器（`avd-h264-dec.exe`、`avd-hevc-dec.exe`）与 Media Foundation 解码 MFT（`AuroraVideoDecMft.dll`、`mft-decode-test.exe`），不混入 MIT 许可的 `Glass/`。
- [tools/j316s-installer/](tools/j316s-installer/)：命令行安装器原型（`manifest.j316s.json`、`j316s-install.py`、`test_installer.py`）。
- [tools/build-and-deploy-stage2.sh](tools/build-and-deploy-stage2.sh)：构建 `aura` Stage 2 并可选经 SSH 部署 `stage2.bin`（参数/环境变量：`AURORA_TOOLS`、`ESP_PARTUUID`、`SSH_HOST`，可选 `--touchid` 和 `--winsleep`）。
- [tools/win-ssh-bootstrap.py](tools/win-ssh-bootstrap.py)：局域网一次性 HTTP 脚本，安装 Win32-OpenSSH ARM64（`--host-ip`、`--zip`、`--pubkey` 或 `--pubkey-file`）。
- [tools/fix-fonts.ps1](tools/fix-fonts.ps1)：恢复按 DPI 缩放的 `Microsoft YaHei UI` 字体（`AppliedDPI=192`、`H=-24`、`Q=5`）、`EnableTransparency=1`、阴影与 ClearType。
- [tools/fix-notch-and-power.ps1](tools/fix-notch-and-power.ps1)、[tools/tune-ui.ps1](tools/tune-ui.ps1)：Windows 桌面设置脚本。
- [docs/J316S_BRINGUP_FOUNDATIONS.md](docs/J316S_BRINGUP_FOUNDATIONS.md)：J316s 各项状态与 2026-12-24 实测数据。
- [docs/J316S_GAP_REPORT.md](docs/J316S_GAP_REPORT.md)、[docs/J316S_OFFLINE_KIT.md](docs/J316S_OFFLINE_KIT.md)：2026-12-19 至 20 日的历史排查与离线联调快照。

`aurora-installer` 未修改，直接使用上游 `c6cfa52`。

## 实测状态

- 启动：通过 `aura` Stage 2 + `mu`（`j316s-full-audio`）独立冷启进入桌面，部署完成后不再需要连接第二台 Mac。
- 显示与 GPU：`AppleAgxWddm` **0.1.960.20**（`oem122.inf`，保留 `oem20.inf` `0.1.960.6` 与 `oem100..121.inf` 回滚）+ `AppleDisplay` 运行在 WDDM 2.4（`0x9006`）原生双源 VidPN（内屏 `3456x2234 @ 120 Hz` + 外屏 `2560x1440 @ 200 Hz`），厂商与设备名改为 `Apple Inc.` / `Apple M1 Pro G13S` / `Apple Silicon UEFI`，`AgxwFirstDrawAll=0`，`AgxwFirstDrawAllowList=obs64.exe`（仅放行指定进程名，不放行 `dwm.exe`）。WDDM 2.7（`0xC004` / `SetTimingsFromVidPn` / `ControlInterrupt3` / `DisplayDetectControl` / `QueryConnectionChange` / `ColorTransformCaps`）代码保留在源码里并用 `APPLE_DISPLAY_USE_WDDM22_TIMINGS=0` 门控：`0.1.960.18` 上 `SetTimingsFromVidPn` 返回 `0` 共 7 次但 `dxgkrnl` 报 `0xC01E0339`，`0.1.960.19` 在 WDDM 2.7 下置空这些回调会触发 `StartAdapter_AddAdapterFailed`（`STATUS_INVALID_PARAMETER`）。**0.1.960.20** 恢复双源 `CURMODE=0x0`（`3456x2234 @ 120 Hz`、`2560x1440 @ 200 Hz`）、`vis=7/4`（`last=1`）、`alloc_cnt=68`、`vsync_cb` `+361/3s`（`120.3 Hz`），System 进程前 6 个线程空闲 CPU 均为 `0%`。`agxw-memory-probe.c` 与 `agxw-display-config-supply.c` 已放行 `AGXW_PARAMS_GLOBAL_G17_SIZE`（`616` B）。**0.1.960.16** 修复 MPO 检查拒绝 `PlaneCount==2`、Source 1 plane-off 清空 Source 0、外屏 `2560x1440` BLT 漏入 Source 0，以及 `tritonDxgi.c` 全部 5 处 DXGI MPO DDI 拒绝 `VidPnSourceId != 0u` 的问题（`VidSchiWorkerThread` 空闲 CPU `86%->0%`）。配合 `aura` `HV_GPU_TLBI_CTL_MAGIC`（`stage2.bin` sha256 `4b509b9149fa1fc427bd05439bb125eb1bb51885090e6d057d04d82e16e18241`，发 `TLBI ASIDE1OS`/`VMALLE1OS` 前清 `HCR_EL2.{VM,DC}`）。**0.1.960.10** 新增 D0 唤醒暂缓解黑屏与 250 ms 独立光标 holdoff（挂到首帧 DWM Present 原子提交，遥测项 `WakeHoldoffArms`/`WakeAtomicCommits`/`WakeFallbackFlushes`/`WakeLastCommitUs`），冷重启已通过，待实测物理睡眠唤醒观感与遥测。跑 `aurora-offscreen-test.exe` v4 时（`0.1.960.9` 基线）`AgxwGpuTlbiHvcOkCount` 从 `780` 增至 `2043`（`FailCount=0`）：`CASE1_SEQ_REUSE`（`SEQ_ZERO`、`SEQ_A_T0/T50`、`SEQ_B_T0/T50`、`SEQ_C_T0`）、`CASE2_SIMUL`、`CASE3_SEQ_THRASH`（`THRASH_A`、`THRASH_B_AFTER_CACHE_EVICT`、`THRASH_C_NO_EVICT`）以及 `CASE4_CLEAR_NT`（`PRE_D1_CLR_SYNCED`、`C4_CLR_SYNCED`、`C4_NT_PAT`、`C4_NT_CLR`、`POST_D1_CLR_FLUSH/EVENT`）全部 `3686400/3686400 [PASS]`；`C4_CLR_FLUSH`/`C4_CLR_EVENT` 因无 `Map` 同步屏障按预期保持 `ALL_ZERO`。手动亮度调节（`EnableBrightnessV1=1`、`WmiMonitorBrightness`、[tools/j316s-brightness-ctl.ps1](tools/j316s-brightness-ctl.ps1)）经宿主机摄像头实测：`5%` 时 `CENTER_LUMA=116.48`，`10%` 时 `124.23`，`85%` 时 `151.88`。Triton UMD 补了局部 `DiscardView1`、多表面 `Present1` 索引选择、本地分配重封装，并关闭 `OutputMergerLogicOp`、限制 FL `11_0`，修好了浅色模式下快捷面板与微软登录界面 Direct2D 1/16 透明白图标和小黑块问题。
- 存储、SD 卡、USB、键鼠：NVMe、3 个 USB-C 口由 `AppleTypeC` **0.4.0.4**（`oem59.inf`，`ROOT\SYSTEM\0001`，`T6000PortEnableMask=0x7`）接管并经冷启实测（Port 0 `SNK/UFP` `OFF`，Port 1 `SRC/DFP` `USB3` 实体 USB-C 2.0 热插拔 `VID_346D&PID_5678`，Port 2 `SRC/DFP` `USB3` 扩展坞 `057e:2003`，`last_err=0x0`）、SPI3 键盘触控板（`APPLE_SPI_MAX_REPORTS_PER_INTERRUPT=8`），以及 `GL9755` SDXC 读卡器（`AppleSdHost` **0.54.0.1**，`oem91.inf`，`NtasiSdHostDartMode=3`）：在 T6000 `dart-apcie1`（`0x582008000`，SID 1）上建两级动态 16 KiB 页表，保留 `aura` 的 MSI doorbell（`0xffffc000`），跑 50 MHz High Speed ADMA2。64 GB `SL64G` 卡实测对比（`0.53.0.0` `Mode=2` PIO vs `0.54.0.1` `Mode=3` ADMA2）：裸盘 `\\.\PhysicalDrive1` 16 MiB 读从 `1.05 MB/s`（`15267.9 ms`）升至 `17.00 MB/s`（`941.39 ms`），64 MiB 读 `19.70 MB/s`（`3248.65 ms`）；无缓冲（`FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH`）16 MiB 文件写 `14.42 MB/s`（`1109.24 ms`，PIO 8 MiB `WriteThrough` 为 `3.37 MB/s`），无缓冲 16 MiB 读 `20.02 MB/s`（`799.40 ms`），`sha_match=True`。遥测：`REV=0x00360001`、`DMA=1`、`DYN=1`、`HS=1`、`ADMA=129`、`MAPPED=129`、`MAX_PAGES=88`、`DESC=42`、`ERR_CNT=0`、`LAST_ERR=0x00000000`、`FAIL=0`、`ADMA_ERR=0x00`。`Mode=3` 下实体插拔热插拔已通过（`D:` `EOS_DIGITAL` exFAT 正常重挂，`CARD_ISR=2`，`ADMA=71`，`MAPPED=71`，`ERR_CNT=0`，`ADMA_ERR=0x00`，`REQ=334/COMP=334`）。
- 外接 DisplayPort：`AppleDisplayExt` **0.1.44.0**（`oem118.inf`，`ROOT\SYSTEM\0004`，`Apple Inc.`）经 `APPLE_DISPEXT_KERNEL_INTERFACE_V1` 直连 `AppleAgxWddm` VidPN Source 1 / Target 1（`ExtPipe`），已加入 EDID `0xFD` 与 CTA-861 FreeSync VRR 解析，已移除停用的 `ROOT\DISPLAY\0000`（`AppleDisplayExtIdd` 留在可选兜底档位）。在 LG UltraGear（`DISPLAY\GSM5C95`，Port 1，384 B EDID，`Link=8100Mbps x4Lanes`）上通过 `EP 0x37` IOMFB `D589` 硬件翻页驱动 `2560x1440 @ 200 Hz`（`21` 档 EDID 模式，`144Hz/200Hz` 切换 `RC=0`，`DcpDartErr=0x0`，`DispDartErr=0x0`）。**0.1.43.0** 将启动帧缓冲 `Fb[0]` 清零为黑屏，不再绘制 SMPTE 彩条（`DispExtDrawTestPattern` 仅保留给 `IOCTL_APPLE_DISPEXT_TEST_PATTERN`）。**0.1.41.0** 接入 `EP 0x29` `DCPAVAudioInterface`（`CmdVer=135`，`ElementsBytes=1952`，`48000 Hz 16/24/20-bit 2-ch`），配套 `AppleDpAudio` **0.1.3.0**（`oem110.inf`，`ROOT\MEDIA\0000`，`sio_dart` SID 0）暴露 `Apple DisplayPort Audio`（16/24-bit `tone` 与 WASAPI 2 s 440 Hz 实测 `Nacks=0`）。
- Wi-Fi：`AppleBcmWifi` **0.151.0.2** 正常联网。修复了 D0Exit 放弃 IOCTL 时漏放 `IoctlMutex` 导致的 `BugCheck 0x00000001 APC_INDEX_MISMATCH`（`Wdf01000.sys+0x1b3c0`），并在息屏时保持轮询定时器存活，避免 `BCM4387` 出现 `0xC0000001` / Event ID 5002 断连循环。
- 蓝牙：`BCM4387` 驱动 **0.36.0.0** 已接入 DART 客户端支持。
- 音频：`AppleMcaAudio` **0.4.8.0**（`oem42.inf`），同时支持内置 6 扬声器与 3.5 mm 耳机口（`CS42L84` 挂在 `i2c2 @ 0x4B`，Cluster 2 `TXA` / ADMAC ch 8，`ACXJACK` 插入检测 `JackPlugStatus=0x0F`、`JackHeadsetType=1`，硬件音量与静音可用）。
  - 6 扬声器在内核内做 48 kHz 纯定点二分频（45 Hz BW4 次声波高通 + 1 kHz LR4 分频）、最多 63 抽头 Q1.31 FIR 与峰值/冲程限幅，`TAS2764` `TDM_CFG4=0x12`（`SenseUseRxb=0`，`SeenLiveMask=0x3F`）。
  - 运行 `SpeakerGuardJ316s`（`speakerguardd-j316s.exe`，默认 `-6.0 dB`、`DvcFloorRaw=12`，250 ms 租约每 100 ms 续期）实测：150 Hz 下低音 `1288..1303 mV / 567..583 mW`、高音 `7..8 mV / 1 mW`；3 kHz 下低音 `14..15 mV / 0 mW`、高音 `1253..1254 mV / 526..534 mW`；`Fault=0x00`、`Tripped=0`、`Underruns=0`。停止服务后 500 ms 内回落到 `-20.0 dB`（`DvcFloorRaw=40`）。
- 内置麦克风：`AppleAopAudio` **0.1.357.174**（`oem60.inf`，`ACPI\NTAS0081\0`）已打通 3 声道 48 kHz float32 PDM 阵列录音。驱动从 Aura EL2 ADT（`0x5300000000`）读取 J316s PDM 参数与 ADMAC SID 7，将 `dart-aop` SID 7 配置为 `TCR=0x1080`（`TRANSLATE_ENABLE | BYPASS_DAPF`）绕开未初始化的 DAPF（`0x29380C000`），并做纯整数 `+30.1 dB` 数字增益（`MicGainShift=5`，`clip=0`）。
  - 录音 MFX APO（`AppleAopMicApo.dll` v7，`oem47.inf`，COM 聚合）跑三麦自适应 MVDR 波束成形、调制门控 MMSE-LSA 降噪、人声门控 AGC 与软限幅，用 `mic-dsp-ctl.exe`（`status` / `set-mode` / `record` / `monitor`）控制。安静环境空口 48 kHz WAV 实测：`steady_fan` `+17.91 dB`（`balanced`，`1.25 s` conv80，通量 `6.03 dB/fr`）/ `+22.99 dB`（`strong`，`1.50 s`），`speech_in_fan` 分段 SNR 增益 `+18.55` / `+22.80 dB`（停顿抑噪 `+16.13` / `+20.44 dB`），`clean_speech` 5 s 持续人声漂移 `+0.37` / `+0.16 dB`、词头 `+0.44` / `+1.18 dB`，`clicks_speech` 峰值 `0.245`（`nan=0`，`ALL_NON_OK_PRESENT=NONE`）。
- CPU 调频、传感器、风扇、电源与睡眠：`AppleCpuFreqPep` 读取 T6000 die 与 4 颗 skin SMC 温度键（`die=59.7C skin=31.0C`，`2064/3228/3228 MHz`，`throttles=0`，`fail=0`），并通过 `PoRegisterForEffectivePowerModeNotifications`（`EffectivePowerModeReg=1`）支持双 P 簇低电量封顶（`EntryPhase=7`，`LowPowerCeilingMhz=2676`，`LowPowerCappedDomainMask=6`）：最佳能效 overlay（`{961cc777-...}`）触发 `EPM=2->1`、`SrcMask=0->8`、`Active=0->1`、`Toggles=0->1`、`CapMhz=3228->2676`、`PkgMw=5009`；平衡恢复 `EPM=2`、`SrcMask=0`、`Active=0`、`Toggles=2`、`CapMhz=3228`、`PkgMw=4524`；最佳性能（`{ded574b5-...}`）上报 `EPM=4`、`Active=0`、`CapMhz=3228`、`PkgMw=4832`；`AppleSmcSensors` **1.0.8.0**（`oem70.inf`）解析 8 字节 `ioft`、J316s GPU 温度与 `IOCTL_APPLE_SMC_SENSORS_GET_FANS`（`0x81556004`）风扇转速；`AppleSmcGpio` **0.7.9.0**（`oem71.inf`）在 `mode==3` 且无 `Ftst` 时直写 `F<n>Md=1`，配合 [tools/smc-fan-ctl.c](tools/smc-fan-ctl.c) 实测双风扇手动控速（`set 0/1 2500` 后 `Fan 0 2530 RPM`、`Fan 1 875 RPM`，`GET_FANS` 读数一致，`auto 0/1` 后回 `0 RPM Mode=0`）；`AppleAopSensors` **1.0.357.232**（`oem50.inf`，`ROOT\SYSTEM\0002`）读出铰链 `86.00°`、加速度计、陀螺仪、四元数，放入从 macOS 提取的 `aop-als-cal.bin`（`193` B，不入库）后上报 `cal=0x7`、`Redbird` `lux=23.94`、`cct=5560.38 K`、`temp=25.62 C`（`n=5482`）；`AuroraAutoLight`（`tools/aurora-auto-light/`，`Automatic` 系统服务）读取 `Redbird` ALS 与铰链角度控制 `\\.\LCD`（`42%`）与 `AppleKbdBacklight`（`0/255`），冷重启后持续运行；`AppleSepAttest` 1.0.0.0 与 `ApplePmp` 1.0.9.0 正常加载（`ALL_NON_OK_PRESENT=NONE`）。`_LPI` 深度空闲（`T600XFamilyPkg/AcpiTables/Cpus.asl`，FFixedHW PSCI 1.1 `WFI` + `CorePowerDown`）已生效：10 核均上报 `IdleStateCount=2`、`IdleImplementation=3`，2 秒采样 `_Total C1 d=4199`、`C2 d=10192`，约 98% 空闲时间在 `C2`。Stage 2 开启 `winsleep=1` 后 `ACPI\PNP0D80\1` 正常、`powercfg /a` 显示待机（S0 低电量待机）网络已连接，实测睡眠唤醒可用。
- 键盘背光与电池：`AppleKbdBacklight` 可点亮（`DefaultBrightness=160`，`IdleOffSeconds=0`）；`AppleSmcBattery` **0.5.3.0**（`oem69.inf`）接入可选 `BRSC` 键，`Win32_Battery` 实测上报 `99%`（与 `BRSC=99` 一致，`B0DC=8694 mAh`、`B0FC=8743 mAh`、`B0RM=8707 mAh`）。
- Touch ID：`AppleMesaBio` **0.2.0.5**（`oem36.inf`）配合 `aura`（`WINDOWS_TOUCHID=1`）和 `mu`（`NTASI_ENABLE_TOUCHID=1`）。实测 Windows Hello 录入、首次秒解、连续 3 次错手指拒识（3 次共 `1.64 s`，间隔 `1.26 s`、`0.38 s`）后换正确手指立刻解锁（`+1.18 s`），以及冷重启持久化（`DiagKsStep=69`、`DiagEnrolledCount=1`、`DiagXartRefusals=0`），状态存于 `C:\Windows\ServiceState\AppleMesaBio\`；macOS 启动与 Touch ID 均保持正常。
- 神经网络引擎（H13 推理已实测）：`AppleAne` **0.2.10.0**（`oem81.inf`，`ROOT\COMPUTEACCELERATOR\0000`，`DXCORE_NPU_COUNT=1`，`shared_mb=6453`）从 608 KiB Aura EL2 ADT 解析并直连 MMIO 拉起 T6000 H13 ANE：PMGR 电源域 `HwPmgrSys=HwPmgrCpu=HwPmgrSub=0x3ff`（`0x28e08c000` 实际 6 个子域，`+0x30` 在 T6000 未实现）、12 项静态 tunable、`VERS=0x000d504a`（`872522`），3 个 `dart,t6000` 按 42-bit `DartPaLimit` 配置 SID `0..15` 两级映射（`ver=[0x600,0x600,0x600]`、`err=[0x0,0x0,0x0]`），并在 `root[0x3F]`（`[0x7e000000, 0x80000000)`）内为 `0x7f100000` 映射 `1 MiB`（`64 x 16 KiB`）内部 workspace。执行路径按 20 us 轮询 `EVT1`/`EVT2`，遇到 DART fault 提前退出，拷贝输出前执行 `__dsb`。实测 `ane-test.exe --h13-hwx`（`.hwx` 样本在 macOS 编译，不入库）通过默认冷电循（`cold_boots=1->2`）、`h13-add2`（`7/7`，`host_us=27..57 us`，`CRC32=0xfb36a563`，`oracle_mismatch=0`，`dart_err=[0x0,0x0,0x0]`，`cold_boots=2->3`）与 `h13-conv1x1`（`7/7`，`host_us=29..58 us`，`CRC32=0x3055f17f`，`oracle_mismatch=0`，`dart_err=[0x0,0x0,0x0]`，`cold_boots=3->4`）。
- 摄像头（FaceTime HD 1080p）：`AppleIsp` **0.3.22.0**（`oem88.inf`，`ROOT\CAMERA\0000`，`ROOT\AURORA_ISP`）不改 Mu 拉起 T6000 ISP11（`ISP_VER=0xb3091`，`platform_id=3`）+ Sony IMX558（`0x0558`，6 个 preset，`24 MHz`）：两级 `dart,t6000`、24 字节 `filter-data-instance-0` T8020 DAPF（`DAPF0 c0=0x11`）、`pmgr_east`（`0x28e580000`，9 个子域）、`MBOX_IRQ_ENABLE`（`+0x04`）、`scl1=false` CISP（`RenderedPoolType=0x1`，`meta_size=0x4640`）、8 帧输出缓冲池、1 MiB 分块 DMA 分配、`SHAREDMALLOC` `CACHED` 复用（`SM_CACHE`/`SM_HIT`）、`8000 ms` `CH_START` 超时与全范围 BT.709 NV12 转 BGRA32。放入从 macOS 提取的 `isp_1921_01XX.dat`（`44352` B，不入库，`calib=1`）后，`mf-cam-test.exe` 通过 `RGB32 1280x720`（`10/10`，`RGB_mean=(100.8,99.2,94.1)`，`clip>=253=0.02%`，此前 `2.19%`）、`RGB32 1920x1080`（`10/10`，`clip>=253=0.02%`）与 `NV12 1280x720`（`10/10`，`Y mean=99.5`，`clip>=253=0.00%`）；`isp-capture.exe` 通过 `1280x720` 4 轮（`45/45`）与 `1920x1080` 2 轮（`25/25`），`SM_HIT` `119` 次，`CH_START` `348.5..353.9 ms`，`ProcessDeferRawBufAllocation` `30.0..30.5 ms`，`cmdto=0`，`unmatch=0`，`sub=436 ret=436`。
- 视频硬解（`AppleAvd`）：非 PnP 内核服务 `AppleAvd`（`Running/Automatic`）在 T6000 上运行开源 MIT `avd-fw-v3-t0`（`aurora-silicon/avd-fw@47902511aa2f1e97ae0f9daaaf8f7a83ca30a094`，`65536` B），`hw=0x30001`、`caps=0x7`、`quirks=0x3`、`qfw=1`、`fifos=15`、`multi_vp=1`、`vp_pool=[0xf,0xf0,0x100,0x0]`、`dart=v0x100`（`va=36/pa=42/pg=16384`）。实测 `avd-test.exe` 通过 `DMA_BUF_16M`、8 次及 reset 后 H.264 `128x128` NV12 解码（`151..153 us`，`vp=4..7`，`dart_err=0x0`，`y_diff=0`，`uv_diff=0`，WDDM Node 1 `brackets=9/9`，`1.297 ms`）。上层 [tools/aurora-avd-mft/](tools/aurora-avd-mft/)（`GPL-2.0-only`）提供完整 H.264（Annex-B/AVCC）与 HEVC（H.265，Annex-B/`hvcC`）解析、DPB/POC 重排、Rev4 指令打包与 `AuroraVideoDecMft.dll`（已签名并注册 `MFT_CATEGORY_VIDEO_DECODER`）。H.264 实测（`max_err=0`、`dart_err=0x0`）：`--vec` `1/1`（`150 us`），`AppleAve` 720p `30/30`（`596.1 hw_fps` / `77.4 wall_fps`），`AppleAve` 1080p `30/30`（`305.8` / `36.4`），VideoToolbox 720p High I+P+B `30/30`（`573.0` / `46.5`），1080p High I+P+B `30/30`（`262.2` / `33.0`），720p Baseline CAVLC `20/20`（`826.1` / `82.9`）。HEVC 6 路码流实测（共 `165/165` 帧，`max_err=0`、`status=0`、`dart_err=0x0`，WDDM Node 1 `errs=0/0`）：`vt_720p_ip` `30/30`（`1382.1 hw_fps` / `171.1 wall_fps`），`vt_720p_ipb` `30/30`（`1478.4` / `194.0`），`vt_1080p_ipb` `30/30`（`766.2` / `109.3`），`vt_4k_ipb` `15/15`（`112.8` / `13.9`），`AppleAve` 720p `30/30`（`1121.5` / `131.4`），`AppleAve` 1080p `30/30`（`578.2` / `85.8`）。`mft-decode-test.exe` 直连与注册态均通过负向测试（`0xc00d36b4`）、flush 重解码（`30/30`）与 SHA-256 一致校验：`Apple Silicon Hardware H.264 Decoder`（`{A5D81420-4832-4634-8001-4155524F5241}`，回归 `15/15`、`avd_delta=15`）与 `Apple Silicon Hardware HEVC Decoder`（`{A5D81420-4845-5643-8002-4155524F5241}`，1080p I+P+B `30/30`、`avd_delta=30`、SHA-256 `0A0ECE5FF8C29D3997DF246F6A7FD6C1CCB2A2D2F18B7E0706F384DB2ED2996C`）均在 `MFTEnumEx(MFT_ENUM_FLAG_HARDWARE | SORTANDFILTER)` 命中 `[0]`。
- 视频硬编（`AppleAve`）：非 PnP 内核服务 `AppleAve`（`Running/Automatic`）跑 T6000 预加载的 `AppleAVE2FW-6070.11.1`（`22G74`，masked CRC `0x460c7a7c`，SHA `c86a10b71`，`layout=4`，`dart,t6000` SID 0，冷复位后重配 T8020 DAPF）。实测 `ave-test.exe` 7/7 通过（`360` 帧，`errs=0`，`dart_err=0x0`，WDDM Node 2 `Video Encode` `brackets=60/60`）：H.264 CQ 720p `86.3 hw_fps` / `69.6 wall_fps`，H.264 VBR 720p 4M `83.5` / `69.7`，HEVC CQ 720p `77.5` / `64.5`，HEVC VBR 720p 4M `35.6` / `33.4`，H.264 VBR 1080p 8M `42.6` / `35.2`，HEVC VBR 1080p 8M `28.9` / `25.7`，以及 `--reset`。`AuroraVideoEncMft.dll` 已注册 H.264 和 HEVC（`mft-encode-test.exe`：H.264 720p `30/30`，`65.5 fps`，`431668` B，Node 2 `355.487 ms`；HEVC 720p `30/30`，`32.1 fps`，`291639` B，Node 2 `842.002 ms`；`bad_annexb=0`）。macOS VideoToolbox 软解 4 份 720p 码流全部 `60/60` 帧通过（`0` 报错，`1280x720`，无 U/V 反置）：Y PSNR 均值 H.264 CQ `43.05 dB`、H.264 VBR `38.62 dB`、HEVC CQ `43.81 dB`、HEVC VBR `40.88 dB`。实测 `mft-camera-mp4-test.exe`（`Apple FaceTime Camera` -> `MFTEnumEx(MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER)` -> `AuroraVideoEncMft.dll` -> Windows `IMFSinkWriter` MP4 直通封装）通过 H.264（`seq_hdr=22`，`60` 帧，`919942` B，`ave_delta=61`，`dart_err=0x0`，`3866.19 ms`）与 HEVC（`seq_hdr=75`，`60` 帧，`556938` B，`ave_delta=61`，`dart_err=0x0`，`4009.40 ms`）；macOS `AVFoundation` 核验两者均可正常播放解码（`avc1`/`hvc1`，`1280x720 @ 30 fps`，`2.000 s`）。`obs-aurora-ave.dll`（ARM64，7 个 COFF 导出符号）已装入 `C:\Program Files\obs-studio\obs-plugins\64bit\obs-aurora-ave.dll` 并通过 `OBS Studio 33.0.3` ARM64 实测（`D3D11` FL `b000`）：`aurora_ave_h264`（`1280x720 @ 30 fps`，VBR 4000 kbps，`extradata=22B`）录得 `57389` B，`encoded=0->566`、`errs=0`、`dart_err=0x0`；`aurora_ave_hevc`（`extradata=75B`）录得 `126976` B，`encoded=566->1132`、`errs=0`、`dart_err=0x0`；macOS `AVFoundation` 核验两段 MP4 均可播（`avc1` `18.767s` / `hev1` `18.734s`，`1280x720 @ 30 fps`，中心像素 RGB `(0,212,211)`）。
- 刘海安全区：[NotchGuard.cs](tools/NotchGuard.cs) 负责避让屏幕顶部刘海区域。
- NVRAM 与切回 macOS：`AppleNvram` **0.2.0.0**（`oem86.inf`，`ROOT\AURORA_NVRAM`）不改 Aura/Mu，直接在 T6000 SPI1 NOR（`c2 25 37` Macronix `MX25U6435F`，8 MiB，GPIO0 pin 33 CS#，`0x700000`..`0x800000`，16 个 64 KiB v3 bank，同时支持 v1/v2）上读取并安全写入非活动 bank。无 CRT 命令行工具 `aurora-bless.exe`（已装至 `C:\Program Files\Aurora\aurora-bless.exe`）每次写入前把完整 1 MiB NVRAM 备份到仅限 `SYSTEM`/`Administrators` 访问的 `C:\ProgramData\Aurora\AppleNvram\`。零重启往返实测通过（`ActiveBank 0->1->2`，`gen 2437->2438->2439`，`SectorsErased=16`，`PagesProgrammed=26`，`Verified=1`，`Valid=16/16`，`Invalid=0`，`BOOT_VOLUME_MATCH=YES`，`ALL_NON_OK_PRESENT=NONE`）；随后执行 **aurora-bless.exe reboot-macos**（`WriteBank=3`，`gen=2440`，`ReadbackCrc32=0x2347f0d0`）直接重启进入 `macOS 26.6.2`（`25G83`），`nvram` 确认 iBoot 已消费并清除 `alt-boot-volume`，默认 `boot-volume` 保持在 Partition 3（`CC6B3A0E-...:66614A86-...`）。

## 未实测与在研项

- Wave 5（`71961ca`）`.inx` 命名切换：源码改了 50 个 `.inx`，实机只重建并安装了 4 个驱动（`AppleAgxWddm` **0.1.960.20**、`AppleDisplayExt` **0.1.44.0**、`AppleNvram` **0.2.0.1**、`AppleSdHost` **0.54.0.2**）；`mbp-win` 上其余 21 个已装 OEM 驱动仍为旧二进制（`Aurora Silicon`），未重建未验证。
- `AppleAgxWddm` **0.1.960.20**：`agxw-memory-probe.exe` 通过（`chip=0x6000 gen=13 rev=0x20`、`wddm_pages=16`、`uat_pages=4`、`words=16384`），`dump_agxw_diag.exe` 3 s 采样干净（`diag_level=1 fail=0 poison=0 comp_poison=0`、`flip=538/538`、`cdd=21/21 fail=0`、`first_frame held=0 forced=0`、`vsync_cb=+354..+359/3s`），`BUGCHECK_OR_KP41=0`，`NON_OK=0`，System 前 6 线程 `0%` CPU。Session 1 `EnumDisplayDevicesW`/`EnumDisplaySettingsExW` 枚举到 `DEV[0] \\.\DISPLAY1`（`Apple M1 Pro G13S`，`3456x2234@120Hz`，`16` 档 `1280x720..3456x2234` 缩放分辨率均为 `120Hz`，`EDS_ROTATED_COUNT=16`，`ROTS=0` 仅横屏）与 `DEV[1] \\.\DISPLAY2`（`Apple M1 Pro G13S`，无外屏未激活）。Session 1 缩放分辨率切换返回 `RC=0`（`3456x2234@120Hz -> 2560x1656@120Hz -> 1920x1242@120Hz -> 3456x2234@120Hz`），宿主机摄像头（`Integrated Camera`，`TCC_STATUS=3`）各抓 `10/10` 帧（`drops_50pct=0`、`drops_70pct=0`），三档桌面满屏无裁切/彩条/条纹/撕裂/黑块，`1920x1242` UI 明显放大。光学检查：`50%` 亮度稳态 `10.23 s`（`150/150` 帧，`14.6 fps`）得 `MEAN_LUMA avg=75.47 min=75.42 max=75.50 std=0.02 max_delta=0.02`、`CENTER_LUMA avg=107.29 min=107.24 max=107.32 std=0.02 max_delta=0.05`、`drops_50pct=0`、`drops_70pct=0`；亮度阶跃（AE 未锁，每档 20 帧）得 `0%` `CENTER=6.16` -> `10%` `7.27` -> `50%` `20.17` -> `85%` `45.41` -> `10%` `7.60`（`drops=0`）。`AgxwFirstDrawAll=0` / `AgxwFirstDrawAllowList=obs64.exe` 下，`aurora-offscreen-test.exe` 输出 `MISMATCHED_CASES=9`（Triton 输出全 `0x00000000`）。旋转（当前仅暴露 `ROTS=0`）与物理 Modern Standby 睡眠唤醒未在 **0.1.960.20** 验证；WDDM 2.7 脚手架启动失败（`0.1.960.17`–`.19`），门控关闭（`APPLE_DISPLAY_USE_WDDM22_TIMINGS=0`）。
- `AppleDisplayExt` **0.1.44.0**：未抓到实机 EDID `0xFD` / CTA-861 FreeSync VRR 解析范围，VRR 与 HDR10 输出未启用未验证（WDDM 2.7 关闭）；当前未接外屏（`State=0 (INIT)`），**0.1.44.0** / **0.1.960.20** 外屏热插拔未复测。
- `AppleSdHost` **0.54.0.2**：已验加载（`Status=OK`）与 `Apple Inc.` 命名；SD 卡读写/ADMA2/热插拔数据在 **0.54.0.1** 上测得，当前未插卡，未在 **0.54.0.2** 复测。
- `AppleNvram` **0.2.0.1** + 新编 `aurora-bless.exe`：只读 `status`（`READ_VERIFY_CRC_MATCH=YES`、`BOOT_VOLUME_MATCH=YES`）通过；写入与 `reboot-macos` 数据在 **0.2.0.0** 上测得，未在 **0.2.0.1** 复测。
- `AuroraVideoEncMft.dll` / `AuroraVideoDecMft.dll` / `obs-aurora-ave.dll` / `aurora-auto-light.exe`（Wave 5 + HEVC flush 修复）：
  - `aurora-auto-light.exe` 已重建（宿主机 `43/43` 普通 + ASan/UBSan）、签名、部署，`AuroraAutoLight` `Running`，`status` 退出码 `0`（`Redbird lux=34.56`、`hinge=92.00 deg`、`screen=10%`）。
  - `obs-aurora-ave.dll` 已同步至 `C:\Program Files\obs-studio\obs-plugins\64bit\obs-aurora-ave.dll`（SHA-256 `D2299BC8...`），`LoadLibraryEx` 实测 `obs_module_author()="Apple Inc."`；`OBS Studio 33.0.3` ARM64（`Apple M1 Pro G13S (0)` `D3D11` FL `b000`）实录 `1280x720 @ 30 fps` CBR 8000 kbps：`aurora_ave_h264`（`802659` B，`encoded=453->495`，`errs=0`，`dart_err=0x0`，`AVFoundation` `avc1` `1.267s` `center_rgb=(0,225,216)`），`aurora_ave_hevc`（`14084252` B，`encoded=495->935`，`errs=0`，`dart_err=0x0`，`AVFoundation` `hev1` `14.534s` `center_rgb=(0,224,218)`）。
  - `mft-probe.exe` 退出码 `0`（硬件枚举 H.264/HEVC 均为 `[0]`；`ALL` 仍把微软软编排在 `[0]`）。`mft-encode-test.exe` 通过 720p H.264（`30/30`、`431668` B、`62.1..67.7 fps`、Node 2 `313.316..386.640 ms`）、720p HEVC（`30/30`、`291639` B、`32.7..33.9 fps`、Node 2 `743.617..804.485 ms`）与 1080p HEVC（`30/30`、`646003` B、`22.3 fps`、Node 2 `1158.834 ms`）。
  - 已修复 [tools/aurora-avd-mft/avd_hevc_dpb.c](tools/aurora-avd-mft/avd_hevc_dpb.c) 的 `avd_hevc_dpb_reset`，并在 [Glass/drivers/AppleAvd/AppleAvd.c](Glass/drivers/AppleAvd/AppleAvd.c) 的 `IOCTL_AVD_RESET` 中清除 `LastError`/`LastDartError`/`LastDartFaultAddr`；重建签名部署 `AppleAvd.sys`（SHA-256 `D9549906...`）与 `AuroraVideoDecMft.dll`（SHA-256 `04D9A3D4...`）。注册态 `mft-decode-test.exe --test-negative --test-flush` 在 `ave-test.exe` 生成的 `720p H.264`、`720p HEVC`、`1080p HEVC` 三路上均返回 **`RC=0`**（`30/30`、flush `30/30`、`avd_delta=30`、`dart_err=0x0`、负向测试 `0xc00d36b4`）。
  - `mft-camera-mp4-test.exe` 经 `-File` 实测 30 帧全部通过（`Apple FaceTime Camera` -> Wave 5 `AuroraVideoEncMft.dll` -> `IMFSinkWriter`）：H.264 `461333` B（`ave_delta=31`、`ave_errs_delta=0`、`dart_err=0x0`、`2433.42 ms`），HEVC `284444` B（`ave_delta=31`、`ave_errs_delta=0`、`dart_err=0x0`、`2966.10 ms`）。`isp-capture.exe --frames 10` 通过（`1280x720`、`15/15`、2 轮、`calib=1`、`LUMA mean=75 min=3 max=219`）。（早先经管道 `powershell -Command -` 运行时卡死留 `79` B。）
- 音频（`AppleMcaAudio` / `AppleAopAudio` / `AppleAopMicApo` / `AppleDpAudio`）：本轮按要求未改动未测试。
- USB4 / 雷电（`AppleUsb4` **1.1.4.4**）：在 `ROOT\SYSTEM\0003` 加载为 `OK`，尚未接实体 USB4/雷电或 USB 3.x 高速外设测试。
- [tools/j316s-installer/](tools/j316s-installer/)：已从 `manifest.j316s.json`、`Glass/targets/j316s/target.json` 和重新生成的 `Glass/targets/j316s/tools/j316s-firstboot.ps1` 中移除共享源码库 `AppleBcmCommon`，新增 `sys_only_drivers`（`HalExtAppleInterruptController`、`AppleTso`、`AppleCpuFreqPep`）以允许 `.sys`-only 驱动通过 `verify-bundle` 且不走 `pnputil`。`26/26` 单测与 `audit-windows --ssh mbp-win` 通过（`17` 个预期驱动、`2` 个内核服务、`2` 个 MFT 全过，`0` warning）；离线包全新分区安装/卸载尚未在实机测过。
- `C:` 盘清理与 `Autologon64a.exe`：清空 `SoftwareDistribution\Download`（`1,363.6 MB -> 0.0 MB`）并执行 `compact /CompactOS:always`（压缩 `36,307` 目录内 `76,801` 个文件，`19,410,910,660` -> `10,920,517,707` B，`1.8:1`），可用空间升至 `16.66 GB`（重启后 `15.70 GB`，已用 `32.22 GB` / 总计 `47.93 GB`）。冷重启验证 `Autologon64a.exe` 自动登录（`quser`：`aurora console 1 Active`），`RustDesk`/`AuroraAutoLight`/`AppleAvd`/`AppleAve`/`AppleCpuFreqPep`/`AppleTso` 均为 `RUNNING`，`NON_OK=0`，`BUGCHECK_OR_KP41=0`，`PFX_SCOPED=0`。
- `agxw-display-config-supply.c`：已将 `identity->reserved` 改为 `submit_private_max_version >= AGXW_SUBMIT_PRIVATE_VERSION_V3` 并消除 `-DAGXW_VALIDATE_ONLY` 下未使用变量报错；双模式通过 `-Wall -Wextra -Werror` 语法检查，未实机运行。

## 编译开关、安全默认值与宿主机测试

`Glass/` 里的默认扬声器源码维持 fail-closed：

- `AppleSpeakerSafetyCore.h`：`NTASI_SPKSAFE_OUTPUT_AUTHORISED` 默认 `0`，`NTASI_SPKSAFE_SGV2_UNLOCK_ALLOWED` 默认 `0`（即使开启也硬限制上限 `-3.0 dB` / `DVC=6`）
- `AppleMcaRenderCore.h`：`NTASI_MCA_RENDER_PHASE` 默认 `NTASI_MCA_RENDER_PHASE_DRY_RUN`（`1`）
- `AppleMcaAudio.inx`：`AllowSpeakerRender=0`，`SpeakerAudible=0`，`SpeakerguardRequired=1`

实测通过的 **0.4.8.0** 受保护 SGV2 二进制使用 `-DNTASI_SPKSAFE_OUTPUT_AUTHORISED=1 -DNTASI_SPKSAFE_SGV2_UNLOCK_ALLOWED=1 -DNTASI_MCA_RENDER_PHASE=NTASI_MCA_RENDER_PHASE_AUDIBLE` 编译，配合 `SpeakerGuardJ316s` 系统服务，并在 `HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\NTAS0080\0\Device Parameters` 下设置以下 `DWORD`：

- `AllowSpeakerRender=1`
- `SpeakerAudible=1`
- `SenseUseRxb=0`（`0`=Cl0 RXA，`1`=Cl0 RXB，`2`=Cl1 RXB 从时钟）

- `AppleAgxWddm` 用户态 DLL 构建说明（已移除 `AppleAgxWddm.inx` `[SourceDisksFiles]` 与 `[AppleAgxWddm_UMD]` 中不存在的 3 个 `AuroraD3D12*.dll` 条目，与 `AppleAgxWddm.cdf` 1:1 对齐）：`AuroraD3D11Triton.dll` 用 `Glass/umd/build-macos.sh` 构建；`dxvk_d3d11.dll` / `dxvk_dxgi.dll` 用 `Glass/gpu/dxvk-port/build-d3d11-windows.sh arm64 umd` 构建（DXVK 固定提交 `1a5919b7edd111887648d1e8bf0c32733e2e00d3`）；实机 `vulkan_asahi.dll` 版本为 `Mesa 27.0.0-devel (git-3cb8ea6eda), Borealis`，用 `Glass/gpu/honeykrisp-port/build-windows.sh arm64 d3dkmt` 叠加 `Glass/gpu/honeykrisp-port/bridge/apply-bridge.sh`（含 `hk_image.c` 的 `hk_win32_export_suppress.bridge.diff`）构建。

J316s 上的 `AppleSdHost` 需在 `HKLM\SYSTEM\CurrentControlSet\Services\AppleSdHost\Parameters` 下设置 `NtasiSdHostDartMode=3`（`DWORD`）启用两级动态 `dart-apcie1` ADMA2（设为 `2` 可回退 50 MHz PIO）。

T6000 上的 `AppleAopAudio` 可在 `HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\NTAS0081\0\Device Parameters` 下设置可选 `DWORD` `MicGainShift`（`0..6`，默认 `5` 即 `+30.1 dB`，每档 6.02 dB）调整数字前级增益。运行时用 **mic-dsp-ctl.exe set-mode <balanced|strong|beamform|off>** 切换三麦 APO 模式（默认 `balanced`）。

Touch ID 开关默认关闭，需在 `aura/` 与 `mu/` 两边配对开启：

- `aura/`：构建时传 `WINDOWS_TOUCHID=1`（或给 [tools/build-and-deploy-stage2.sh](tools/build-and-deploy-stage2.sh) 加 `--touchid`）。
- `mu/`：构建 `MacBookPro16Late2021Pkg` 时设 `NTASI_ENABLE_TOUCHID=1`。
- 不要删除 Windows 上的 `C:\Windows\ServiceState\AppleMesaBio\`，里面存着 keybag 和原始 `xart-previous.bin` 备份。

在仓库根目录执行宿主机测试：

```sh
sh Glass/drivers/AppleDisplay/tests/run-host-tests.sh
sh Glass/drivers/AppleMcaAudio/tests/run-host-tests.sh
sh Glass/drivers/AppleAopAudio/tests/run-host-tests.sh
sh Glass/drivers/AppleTypeC/tests/run-host-tests.sh
sh Glass/drivers/AppleCpuFreq/tests/run-host-tests.sh
sh Glass/drivers/AppleSdHost/tests/run-host-tests.sh
sh Glass/drivers/AppleBcmBluetooth/tests/run-host-tests.sh
sh Glass/drivers/AppleBcmCommon/tests/run-host-tests.sh
sh Glass/drivers/AppleBcmWifi/tests/run-host-tests.sh
sh Glass/drivers/AppleMesaBio/tests/run-host-tests.sh
sh Glass/drivers/AppleSmcBattery/tests/run-host-tests.sh
sh Glass/drivers/AppleSmcGpio/tests/run-host-tests.sh
sh Glass/drivers/AppleUsb4/tests/run-host-tests.sh
sh Glass/drivers/AppleDcp/tests/run-host-tests.sh
sh Glass/drivers/AppleDpAudio/tests/run-host-tests.sh
sh Glass/drivers/AppleSio/tests/run-host-tests.sh
sh Glass/drivers/AppleIsp/tests/run-host-tests.sh
sh Glass/drivers/AppleAne/tests/run-host-tests.sh
sh Glass/drivers/AppleNvram/tests/run-host-tests.sh
sh tools/aurora-auto-light/run-host-tests.sh
sh tools/aurora-avd-mft/run-host-tests.sh
python3 -m unittest discover -s tools/j316s-installer -v
cc -std=c11 -Wall -Wextra -Werror -IGlass/common/adt Glass/tests/AppleAdtCoreTests.c -o /tmp/adt_tests && /tmp/adt_tests && rm -f /tmp/adt_tests
```

## 当前局限

- Modern Standby（`winsleep=1`）可正常唤醒；`AppleAgxWddm` **0.1.960.16** 动态把 `DEVPKEY_Device_FriendlyName` 与 `DriverDesc` 设为 `Apple M1 Pro G13S`（WMI `Win32_VideoController.Name` 仍读取 INF `DeviceDesc`），并在 `disp0` 开放 16 档 `120 Hz` 硬件缩放分辨率（`3456x2234`、`3456x2160` 无刘海 16:10、`2560x1600`、`1920x1080` 等），保留 `AgxwFirstDrawAllowList` 及 D0 唤醒暂缓解黑屏与 250 ms 光标 holdoff。
- 长按电源键 10 秒强制断电后，偶发 Touch ID 传感器 SPI 初始化失败（`DiagSensorRc=-8`），正常重启一次即可恢复，已录入指纹不受影响。
- `AppleAgxWddm` **0.1.960.6** 早期出现过一次 `BugCheck 0x00000119`（`VIDEO_SCHEDULER_INTERNAL_ERROR`，`0x2`，`0xC000000D`），原因未定位。
- `AppleAgxWddm` **0.1.960.9** 通过 `aura` 的 `HV_GPU_TLBI_CTL_MAGIC` HVC 修好了 T6000 G13S 的 `misc=0x2` `PARTIAL`/`STALE_ALIAS`；若退回不含该 HVC 的旧 `stage2.bin`，驱动会回退到 EL1 `TLBI` 并重现该问题。
- 亮度异步 `A408` 提交后，`ADRT` v5 遥测会停在 `pending=1` 且 `apply_count` 不变，直到下次 Present 才刷新。
- `AppleAopSensors` 的 `Redbird` 环境光依赖从 macOS `ioreg` 导出的每机独立 `aop-als-cal.bin`（不入库，已实测 `cal=0x7`、`lux=23.94`、`cct=5560.38 K`）。
- `AppleCpuFreqPep` 已支持通过 Windows 11 最佳能效 overlay（`PoRegisterForEffectivePowerModeNotifications`，`EPM=1`）和 `GUID_MAX_POWER_SAVINGS` 电源计划触发 LPM（`LowPowerActive=1`、`CapMhz=2676`）；交流电源下仅改 `GUID_ENERGY_SAVER_POLICY=1` 仍保持 `EPM=2`、`Active=0`。
- AOP 已在运行时（`CPU_RUN=1`）热更新 `AppleAopAudio.sys` 会导致录音端点停留在 `State=4` 或 A2I mailbox FIFO 卡满（`0x00811901`），更换内核驱动需要冷重启生效（仅更新 `AppleAopMicApo.dll` 可用 `pnputil /add-driver` 加重启 `Audiosrv` 零重启生效）。
- 左侧 Port 0/1 尚未实体插入 USB-C 3.x 超高速设备测速（目前仅验通 Port 1 的 USB-C 2.0 热插拔与 Port 2 的 `057e:2003` 扩展坞）。
- `AppleIsp` 标定依赖从 macOS 提取的 `isp_1921_01XX.dat`（不入库）；**0.3.22.0** 改为全范围 BT.709 后 `clip>=253` 降至 `0.02%`（此前 `0.3.20.0` 有限范围 BT.601 存在黑位偏灰与 `6.7%` 高光溢出）。
- 普通 `IMFSourceReader`（`MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS=TRUE`）仍把系统软解排在非 WHQL 签名的 `AuroraVideoDecMft.dll` 前面（实测 `vt_1080p_ipb.mp4` `frames=30`、`avd_delta=0`）；显式 `MFTEnumEx(MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER)` 可在 `[0]` 命中并跑出 `avd_delta=30`。VP9/AV1 硬解 MFT 尚未实现。
- 普通 `IMFSinkWriter` 自动选型（`MFT_ENUM_FLAG_ALL | MFT_ENUM_FLAG_SORTANDFILTER`）仍会把系统软编（`H264 Encoder MFT`、`HEVCVideoExtensionEncoder`）排在测试签名的 `AuroraVideoEncMft.dll` 前面（即使设 `Merit=8`）；按 `MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER` 枚举时会选中 `[0]` `AuroraVideoEncMft.dll`。
- 外接 DP（`AppleDisplayExt` **0.1.43.0** / `AppleAgxWddm` **0.1.960.16** / `AppleDpAudio` **0.1.3.0**）已作为 VidPN Source 1 / Target 1 直连 `Apple M1 Pro G13S`；原生 Target 1 HDR10 与 VRR/FreeSync（`48–200 Hz`）待推进 WDDM 2.6/2.7 升级（`SetTimingsFromVidPn` + `ControlInterrupt3`，当前为 WDDM 2.4 `0x9006`）。`AppleTypeC` 交接耗时约 `84 s`。USB4 与命令行安装器尚未完成实机验证。
- 所有自编译驱动需要 `bcdedit /set testsigning on` 与自签名 catalog，反作弊和部分 DRM 会拒绝测试签名。
- `aura/` Stage 2 使用 `FILE_LIMIT=0x200000`，高于默认 `0x120000` 断言。

## 致谢

- `aurora-silicon`（`https://github.com/aurora-silicon`）：上游 `Glass`、`aura`、`mu` 代码库。
- `Asahi Linux`（`https://asahilinux.org`）：Apple Silicon 硬件文档与寄存器参考（`T6000` / `J316s` 的 DART、MCA/TAS2764、SEP/Mesa）。

## 许可

本仓库根目录文件采用 MIT 许可，见 [LICENSE](LICENSE)。各子目录沿用上游各自许可（`Glass/`：MIT/SPDX，`aura/`：GPL-2.0-only，`mu/`：BSD-2-Clause-Patent / 文件头声明，`tools/aurora-avd-mft/`：GPL-2.0-only）。
