# J316s Bring-Up 地基与实测状态

2026-12-24 在 `mbp-win` 完成冷启动复测、双 P 簇低电量模式切换、自动亮度与键盘背光服务、`AppleAvd` T6000 视频硬解、`AppleAve` T6000 视频硬编（`6070.11.1`）、`AppleIsp` **0.3.22.0** 与 `AppleNvram` **0.2.0.0** 实测；未修改 **Glass/drivers/AppleMcaAudio/**。

## 各项状态

| 项目 | 状态 | 备注 |
| :--- | :--- | :--- |
| 电池百分比准确度 | 已实测 | `AppleSmcBattery` **0.5.3.0**（`oem69.inf`），`Win32_Battery` 返回 `99%`，与 `BRSC=99` 一致 |
| 风扇转速读取/控制 | 已实测 | `AppleSmcGpio` **0.7.9.0**（`oem71.inf`）+ `AppleSmcSensors` **1.0.8.0**（`oem70.inf`）+ **tools/smc-fan-ctl.c**，重启后双风扇 `set 0/1 2500` 实转 |
| 屏幕亮度与自动背光 | 已实测 | 手动 `5%` `116.48` -> `10%` `124.23` -> `85%` `151.88`（`CENTER_LUMA`）；`AuroraAutoLight` 服务（**tools/aurora-auto-light/**）支持 `HKLM\SOFTWARE\Aurora\AutoLight\ManualBias` 持久化、`reset-bias` 与 AC/DC 偏移（默认 `-8%`） |
| 传感器（`AppleAopSensors`） | 已实测 | **1.0.357.232**（`oem50.inf`），放入 macOS 导出的 `aop-als-cal.bin`（`193` B，不入库）后 `cal=0x7`，`Redbird` `lux=23.94`、`cct=5560.38 K`、`temp=25.62 C` |
| CPU 调频与双 P 簇 LPM | 已实测 | `AppleCpuFreqPep` 已接入 `PoRegisterForEffectivePowerModeNotifications`（`EPMReg=1`）；最佳能效 overlay 触发 `EPM=1`、`SrcMask=8`、`Active=1`、`CapMhz=2676`、`CappedMask=6`、`PkgMw=5009`，平衡恢复 `EPM=2`/`3228`，最佳性能 `EPM=4`/`3228` |
| 麦克风波束成形/降噪 | 已实测并提交 | 提交 `d6d50d5`（`AppleAopMicApo.dll` v7 + `mic-dsp-ctl.exe`） |
| GPU 离屏共享纹理（`AppleAgxWddm`） | 已实测 | **0.1.960.27**（`oem144.inf`，WDDM 2.4 `0x9006`，保留 **oem20.inf** `0.1.960.6`、`oem122.inf` `0.1.960.20` 与 `oem139.inf` `0.1.960.22` 回滚），厂商与设备名已改为 `Apple Inc.` / `Apple M1 Pro G13S` / `Apple Silicon UEFI`；支持运行时 `60 <-> 120 Hz` 切换、内屏 `0/90/180/270` 度旋转（`rot_mask=0xf`，摄像头已验）、即时 `ADRT` 遥测、`0x119` 加固与主表面回收修复。WDDM 2.7（`0xC004`）脚手架保留在源码中（`APPLE_DISPLAY_USE_WDDM22_TIMINGS=0`）。`agxw-memory-probe.c` 与 `agxw-display-config-supply.c` 已接受 `AGXW_PARAMS_GLOBAL_G17_SIZE`（`616` B） |
| SDXC 读卡器（`AppleSdHost`） | 已实测 | **0.54.0.2**（`oem124.inf`，`Apple Inc.`，`NtasiSdHostDartMode=3`），T6000 `dart-apcie1` 两级动态 16 KiB 页表 + 50 MHz ADMA2；64 GB `SL64G` 裸盘 16 MiB 读 `1.05` -> `17.00 MB/s`、64 MiB 读 `19.70 MB/s`，无缓冲 16 MiB 写 `14.42 MB/s`、读 `20.02 MB/s`，`sha_match=True`；实体热插拔通过（`D:` 重挂，`CARD_ISR=2`，`ADMA=71`，`MAPPED=71`，`ERR_CNT=0`，`ADMA_ERR=0x00`） |
| 左侧 USB-C / USB4 | 已加载，未测 USB4 设备 | `AppleTypeC` **0.4.0.6**（`oem61.inf`）+ `AppleUsb4` **1.1.4.4**（`oem58.inf`） |
| 外接 DP 显示器（`dcpext`） | 已实测（原生 VidPN Source 1，`2560x1440 @ 200 Hz`） | `AppleDisplayExt` **0.1.44.0**（`oem118.inf`，`Apple Inc.`，纯黑启动 + EDID `0xFD`/FreeSync VRR 解析）+ `AppleAgxWddm` **0.1.960.20** `ExtPipe` + `AppleDpAudio` **0.1.3.0**（`oem110.inf`，`ROOT\MEDIA\0000`），LG UltraGear（`DISPLAY\GSM5C95`，Port 1，`Link=8100Mbps x4Lanes`）；已移除 `ROOT\DISPLAY\0000`（`AppleDisplayExtIdd` 退至可选回退）；`EP 0x37` IOMFB `D589` 翻页与 `EP 0x29` + SIO ACX DP 音频实测通过 |
| 摄像头（`AppleIsp`） | 已实测 | **0.3.22.0**（`oem88.inf`，`ROOT\CAMERA\0000`），`calib=1` 全范围 BT.709 `MF RGB32`/`NV12` 与多轮 `isp-capture` 通过 |
| 视频硬解（`AppleAvd`） | 已实测 | `avd-fw-v3-t0`（`65536` B，MIT），`hw=0x30001`，`caps=0x7`，`vp_pool=[0xf,0xf0,0x100,0x0]`；**tools/aurora-avd-mft/**（`GPL-2.0-only`）提供完整 H.264、HEVC（H.265）与 VP9 Profile 0 硬解及 `AuroraVideoDecMft.dll`（已注册 3 个 CLSID，硬件枚举均命中 `[0]`）；H.264 6 路、HEVC 6 路（`165/165` 帧，`112.8..1478.4 hw_fps`）与 VP9 6 路（`142` 输出帧，`218.7..414.3 hw_fps`）均 `max_err=0`、`dart_err=0x0` |
| 视频硬编（`AppleAve`） | 已实测 | `6070.11.1`（`22G74`，masked CRC `0x460c7a7c`），`dart,t6000` SID 0 与 T8020 DAPF；`ave-test.exe` 7/7 共 360 帧零报错（WDDM Node 2），`AuroraVideoEncMft.dll` H.264/HEVC 720p 各 30/30 帧，VideoToolbox `4x60/60` 软解通过（Y PSNR `38.62..43.81 dB`）；`mft-camera-mp4-test.exe` 实拍封装 H.264 (`919942` B) / HEVC (`556938` B) `.mp4` 均 `ave_delta=61`、`dart_err=0x0`；`OBS Studio 33.0.3` ARM64 + `obs-aurora-ave.dll` 实录 `1280x720 @ 30 fps` H.264（`57389` B，`encoded=0->566`）与 HEVC（`126976` B，`encoded=566->1132`），`errs=0`、`dart_err=0x0`，均经 `AVFoundation` 核验可播（`18.767s`/`18.734s`） |
| ANE 神经引擎（`H13`） | 已实测 | **0.2.10.0**（`oem81.inf`，`ROOT\COMPUTEACCELERATOR\0000`），`h13-add2` 与 `h13-conv1x1` 均 `7/7`、`oracle_mismatch=0` |
| NVRAM / 切回 macOS | 已实测 | `AppleNvram` **0.2.0.1**（`oem123.inf`，`Apple Inc.`，`Apple SPI NOR NVRAM Controller`）+ `aurora-bless.exe`，单次重启直接进 `macOS 26.6.2`（`25G83`）；只读 `aurora-bless.exe status` 确认 `READ_VERIFY_CRC_MATCH=YES`、`BOOT_VOLUME_MATCH=YES` |
| 傻瓜安装器 | 已实现，未走全新分区安装 | **tools/j316s-installer/**（`a368198`） |
| 扬声器限幅保护 | 保持未动 | `AppleMcaAudio` **0.4.8.0** 维持 `SpeakerGuardJ316s` `-6.0 dB`（源码上限 `-3.0 dB`） |

## 2026-12-24 实测数据（mbp-win）

### 电池（AppleSmcBattery 0.5.3.0，oem69.inf）

- `pnputil` 返回 `0`（热装免重启），重启后冷启动复测 `Status=OK`
- `BNCB=3`（标称 11400 mV），`B0DC=8694 mAh`，`B0FC=8743 mAh`，`B0RM=8707 mAh`（大端序），`BRSC=99`（1 字节 `ui8`）
- `Win32_Battery` 返回 `EstimatedChargeRemaining=99`、`BatteryStatus=2`

### 双风扇控制与转速读取（AppleSmcGpio 0.7.9.0 / AppleSmcSensors 1.0.8.0）

- `FNum=2`，`Ftst` 不存在（`ERR=31`）；重启激活 `oem71.inf` 后直写 `F<n>Md=1` 通过
- 基线：`Fan 0` / `Fan 1` 均为 `Ac=0 RPM`、`Tg=0 RPM`、`Mode=3`，范围 `[1499..4296]` / `[1499..4744]`
- `smc-fan-ctl.exe set 0 2500`（exit `0`）4 秒后：`Fan 0` `Mode=1`、`Tg=2500`、`Ac=731 RPM`
- `smc-fan-ctl.exe set 1 2500`（exit `0`）4 秒后：`Fan 0` `Ac=2530 RPM`，`Fan 1` `Ac=875 RPM`（均为 `Mode=1`、`Tg=2500`）
- 旋转态调用 `IOCTL_APPLE_SMC_SENSORS_GET_FANS`（`0x81556004`）：`ret=120`、`ver=1`、`sessionUp=1`、`fanCount=2`、`ftst=0`、`pollCount=63`，`Fan[0] ac=2530 tg=2500 mode=1`，`Fan[1] ac=875 tg=2500 mode=1`
- `smc-fan-ctl.exe auto 0` / `auto 1`（exit `0`）3 秒后：两颗风扇均回到 `Ac=0 RPM`、`Tg=0 RPM`、`Mode=0`
- 8 路 ACPI 热区：`TZ00_0` 49.7 C 到 `TZ07_0` 31.8 C

### 屏幕亮度（j316s-brightness-ctl.ps1）

- Legion 宿主机 `Integrated Camera`（`1920x1080`）对准屏幕实测：`5%` 时 `CENTER_LUMA=116.48`（`MEAN_LUMA=90.31`），`10%` 时 `124.23`（`87.30`），`85%` 时 `151.88`（`80.31`，中心区域 `+35.4`）；测完恢复 `5%`
- `WmiSetBrightness` 全部返回 `0x00000000`（`set=4, set_fail=0`）；`AppleAgxWddm` **0.1.960.27**（`6b32b8c`）已在 `AppleDisplayRingWorker` 中改为 `PASSIVE_LEVEL` 即时发布 `ADRT` 遥测（不再滞后到下次 Present）

### GPU 离屏共享纹理 v4（AppleAgxWddm 0.1.960.7，oem67.inf）

- 以白名单原名 `aurora-offscreen-test.exe` 运行，`D3D11CreateDevice` 全部返回 `0x00000000`（`FL=0xB000`）
- NT 共享句柄（`misc=0x802`）：`C4_NT_PAT`、`C4_NT_CLR` 均为 `3686400/3686400 [PASS]`；`PRE_D1_*` 与 `POST_D1_*` 全过
- 传统非 NT 共享句柄（`misc=0x2`）：`SEQ_A_T0` `704512/3686400 [PARTIAL]`、`SEQ_A_T50` `3620864/3686400 [PARTIAL]`、`SEQ_C_T0` `[STALE_ALIAS]`（`nBB=3031040`）、`C4_CLR_FLUSH` / `EVENT` `[ALL_ZERO]`、`C4_CLR_SYNCED` `3424256/3686400 [PARTIAL]`；`4x16MB` 缓存驱逐后 `THRASH_B_AFTER_CACHE_EVICT` 过而 `THRASH_C_NO_EVICT` 为 `[STALE_ALIAS]`（`nBB=3080192`）

### AOP 传感器（AppleAopSensors 1.0.357.232，oem50.inf）

- `stage=4`、`err=0x00000000`、`services=11`、`found=0x3f`、`valid=0x2f`、`cal=0x3`
- 铰链 `94.00°`（`n=2526`），加速度计 `(0.0155, -0.0308, -0.9878) G`（`n=50862`），陀螺仪 `(0.30, 0.06, 0.12) dps`（`n=50856`），四元数 `(0.0151, 0.0082, -0.0001, 0.9998)`（`n=91088`），ALS 温度 `24.00 C`（`n=2524`）
- `Redbird` ALS：`lux=0.00`、`cct=0.00 K`（`n=0`），`Diag[6]=0xC7`（`199`），系统缺少每机独立的 `C:\Windows\System32\drivers\aurora-firmware\apple\aop-als-cal.bin`

## 扬声器保护放开前提

本轮未改 `AppleMcaAudio`。如需提高 `-6.0 dB` 运行上限，先满足：

1. 在 150 Hz 与 3 kHz 扫频及粉红噪声下逐颗记录 6 颗 `TAS2764` 的 `V`/`I` 实测与温升曲线；
2. 确认热模型在持续满功率下不会误触发或漏触发；
3. 保留 `SpeakerGuardJ316s` 250 ms 租约断链回落 `-20.0 dB` 的 fail-closed 行为。

## 当前局限

- `AppleDisplayExt` **0.1.44.0** / `AppleAgxWddm` **0.1.960.27** / `AppleDpAudio` **0.1.3.0** 外接 DP（`LG ULTRAGEAR` `2560x1440 @ 200 Hz`）已挂到 `Apple M1 Pro G13S` 原生 VidPN Source 1 / Target 1 并移除 `ROOT\DISPLAY\0000`（纯黑启动，无彩条）；`0.1.960.18`/`0.1.960.19` 触发 `0xC01E0339`，`0.1.960.23`/`.24` 触发 `DxgkFinalizePathsModality` `0xC000000D`，`0.1.960.28` 仍返回 `EDD_COUNT=0`/`QDC=0`，故当前保持 WDDM 2.4 `0x9006` 并将 WDDM 2.7 脚手架留在 `APPLE_DISPLAY_USE_WDDM22_TIMINGS=0` 后方。`AppleTypeC` 交接约 `84 s`。
- `tools/j316s-installer/` 尚未在实机走全新磁盘分区安装流程。
- `AppleCpuFreqPep` 已原生响应 Windows 11 最佳能效 overlay（`EPM=1` -> `Active=1`）和 `GUID_MAX_POWER_SAVINGS` 电源计划；交流电源下仅改 `GUID_ENERGY_SAVER_POLICY=1` 仍保持 `EPM=2`、`Active=0`。
- `AppleCpuFreqPep` 注册表 `LowPowerPkgMw` 仅在 LPM/EPM 状态切换时刷新（本次切换前 `4700 mW`、最佳能效 `4404 mW`、恢复平衡 `4483 mW`），稳态 8 线程负载下不会持续更新；`LowPowerTargetMw` 保持 `0`（T6000 ADT 无 `pkg-lpm-power-target`，可按需设 `LowPowerTargetMwOverride`）。
- `j316s-install.py` 已接入 stdin PowerShell 通道（避开 `cmd.exe` 8191 字符限制）并同步检查 `AppleAvd`/`AppleAve` 内核服务与 `AuroraVideoEncMft.dll`/`AuroraVideoDecMft.dll` COM 注册（`audit-windows --ssh Aurora@192.168.1.34` 检查 `18` 驱动 + `2` 内核服务 + `2` MFT）。
- `AppleAvd` 已通过 **tools/aurora-avd-mft/** 接入完整 H.264 与 HEVC（H.265）硬解及 `AuroraVideoDecMft.dll`（`IMFSourceReader` 仍因非 WHQL 签名将系统软解排在前面，`avd_delta=0`）；VP9 Profile 0 解码 MFT 已实测通过（见下方 Wave D 记录）；AV1 解码 MFT 尚未实现。2026-12-26 修复 `avd_hevc_dpb_reset`（保留各槽位 `comp_iova`/`mv_iova`）并在 `AppleAvd.c` `IOCTL_AVD_RESET` 中清除 `LastError`/`LastDartError`/`LastDartFaultAddr`，重建签名部署 `AppleAvd.sys`（SHA-256 `D9549906...`）与 `AuroraVideoDecMft.dll`（SHA-256 `04D9A3D4...`）：注册态 `mft-decode-test.exe --test-negative --test-flush` 在 `720p H.264`、`720p HEVC`、`1080p HEVC` 三路均返回 **`RC=0`**（`30/30`、flush `30/30`、`avd_delta=30`、`dart_err=0x0`）。
- Wave 5（`71961ca`）与 Wave B `.inx` 命名切换：`mbp-win` 上 **17** 个已装 OEM 驱动现已运行 `Apple Inc.` / `Apple Inc.`——Wave 5（`AppleAgxWddm` `0.1.960.20`、`AppleDisplayExt` `0.1.44.0`、`AppleNvram` `0.2.0.1`、`AppleSdHost` `0.54.0.2`）与 Wave B（`oem125.inf`..`oem137.inf`：`AppleAne` `0.2.10.1`、`AppleIsp` `0.3.22.1`、`AppleAopSensors` `1.0.359.1186`、`AppleSmcBattery` `0.5.3.1`、`AppleSmcGpio` `0.7.9.1`、`AppleSmcSensors` `1.0.8.1`、`AppleSmcButtons` `0.4.3.1`、`AppleKbdBacklight` `0.2.2.1`、`ApplePmp` `1.0.9.1`、`AppleSepAttest` `1.0.0.1`、`AppleSerial` `0.2.0.1`、`AppleUsb4` `1.1.4.5`、`AppleBcmBluetooth` `0.36.0.1`）；8 个高风险/禁碰/音频驱动（`AppleBcmWifi`、`AppleNvme`、`AppleSpi3Diag`、`AppleMesaBio`、`AppleTypeC`、`AppleMcaAudio`、`AppleAopAudio`、`AppleDpAudio`）保持未动。`9/9` 宿主机测试、`13/13` 编译、`NON_OK=0` 通过。已做功能复测：`ane-test.exe`（`cold_boots=1->2`、`dart_err=[0x0,0x0,0x0]`）、`isp-capture.exe`（`15/15`、`calib=1`）、`aurora-auto-light.exe status`（`Redbird lux=6.72`、`hinge=92.00 deg`）、`Win32_Battery`（`79%` = `BRSC=79`）、`smc-fan-ctl.exe status`（`2052` 键、`TVD0=49.8 C`）、`usb4-status.exe status`（`handoff=1`、`last_err=0x0`）、`aurora-attest.exe`（`handoff_valid=1`）；仅验加载/命名：`AppleBcmBluetooth` 配对、`AppleUsb4` 外设、`AppleSmcButtons` 物理按键、`AppleKbdBacklight` 光学（INF 将 `DefaultBrightness` 重写为 `128`，已恢复 `160`）、`ApplePmp`、`AppleSerial`。注：在 Wi-Fi SSH 下热装 `AppleBcmBluetooth`（`BCM4387` fn1）会拖掉同芯片 Wi-Fi（fn0），强制冷重启后经 `Autologon64a.exe` 恢复。
- 2026-12-26 Wave A 已验：`AppleAgxWddm` `0.1.960.20` Session 1 `disp0` 缩放切换 `3456x2234@120Hz -> 2560x1656@120Hz -> 1920x1242@120Hz -> 3456x2234@120Hz`（全 `RC=0`、`cam_probe` `10/10` 帧、`drops=0`、无花屏/黑块，`1920x1242` UI 放大）；`obs-aurora-ave.dll` Wave 5 版在 `OBS Studio 33.0.3` 实录 `1280x720@30fps` H.264（`802659` B，`avc1` `1.267s`）与 HEVC（`14084252` B，`hev1` `14.534s`）均通过 `AVFoundation`（`errs=0`、`dart_err=0x0`）；`SoftwareDistribution\Download` 清空（`1,363.6 MB -> 0.0 MB`）+ `compact /CompactOS:always`（`76,801` 文件，`1.8:1`），`C:` 可用 `16.66 GB`（重启后 `15.70 GB`）；`Autologon64a.exe` 冷重启直进 `aurora` Session 1（`Active`），`RustDesk`/`AuroraAutoLight`/`AppleAvd`/`AppleAve`/`AppleCpuFreqPep`/`AppleTso` 均 `RUNNING`，`NON_OK=0`，`BUGCHECK_OR_KP41=0`，`audit-windows` PASS；修复 `manifest.j316s.json`、`target.json`、`j316s-firstboot.ps1`、`j316s-install.py`（移除 `AppleBcmCommon`、`sys_only_drivers` 放行 `AppleTso`/`AppleCpuFreqPep`，`26/26` 单测）及 `AppleAgxWddm.inx`（移除 3 个未随包发布的 `AuroraD3D12*.dll`）。
- 以下项目在当前版本上**明确未验证**：`AppleSdHost` `0.54.0.2` 读写/ADMA2/热插拔（无卡，历史数据为 `0.54.0.1`）；`AppleNvram` `0.2.0.1` 写入与 `reboot-macos`（仅验只读 `status`，历史数据为 `0.2.0.0`）；`AppleDisplayExt` `0.1.44.0` EDID VRR 实机日志、VRR/HDR10 输出与热插拔（当前 `State=0 (INIT)` 无外屏）；`AppleAgxWddm` `0.1.960.20` 旋转（`ROTS=0`）与物理睡眠唤醒（`aurora-offscreen-test.exe` 受白名单门控返回 `MISMATCHED_CASES=9`）；音频驱动（本轮未动未测）；USB4/雷电与 USB 3.x 高速外设；离线 bundle 安装器全新分区安装/卸载。
- `aurora-auto-light.exe`（Wave 5）：宿主机 `43/43`（普通 + ASan/UBSan）通过，签名部署后 `AuroraAutoLight` `Running`、`status` 退出码 `0`（`Redbird lux=34.56`、`hinge=92.00 deg`、`screen=10%`）。
- `AuroraVideoEncMft.dll`（Wave 5）：`mft-probe.exe` 退出码 `0`；`mft-encode-test.exe` 720p H.264 `30/30`（`62.1..67.7 fps`，Node 2 `313.316..386.640 ms`）、720p HEVC `30/30`（`32.7..33.9 fps`，Node 2 `743.617..804.485 ms`）、1080p HEVC `30/30`（`22.3 fps`，Node 2 `1158.834 ms`）；`mft-camera-mp4-test.exe`（`-File`）30 帧 H.264（`461333` B，`2433.42 ms`）与 HEVC（`284444` B，`2966.10 ms`）均通过（`ave_delta=31`、`ave_errs_delta=0`、`dart_err=0x0`）；`isp-capture.exe --frames 10` 通过（`15/15`，`LUMA mean=75 min=3 max=219`）。
- `agxw-display-config-supply.c`：已修复 `identity->reserved` 与 `-DAGXW_VALIDATE_ONLY` 未使用变量报错，双模式通过 `-Wall -Wextra -Werror` 语法检查，未实机运行。
- 2026-12-26 Wave C1 已验：`AppleAgxWddm` **0.1.960.22**（`oem139.inf`，已删 `oem138.inf` `0.1.960.21`，保留 `oem20.inf`/`oem122.inf` 回滚）新增 `60 <-> 120 Hz` 运行时切换与主表面回收泄漏修复（`AgxwLeafTransactionValidateOldBindingLocked` 非 G17 校验、`AgxwReapPendingDestroyAllocations` 提前 `break` 修复、`DisplayRetirementReapRequested` 序号 CAS、`AgxwDisplayWaitRetiredDestroyReap`）。实测 `DWM_PID=1588`、`CRASHES=0`、`NON_OK=0`、`mode_test.exe list` `total=92`、`rot_mask=0x1`：8 次 `60 <-> 120 Hz` + 3 次缩放切换全 `RC=0`，`noncached=5762/10622/10622`（0 页泄漏），`RECLAIM pending=0 reaped=42`，`DISPLAY_SCANOUT maps=78 presents=2988/2974 uncertain=0 abandoned=0 retirements=75`，`FLIP_POISON=0`，`TDR_RECOVERY=0`；摄像头 `60 Hz` `MEAN_LUMA avg=14.93 std=0.12 drops=0`、`120 Hz` `avg=14.90 std=0.12 drops=0`。屏幕旋转（`90°/180°/270°`）因 `AppleDisplay.c`/`AppleAgxWddmDisplay.c`/`AppleAgxWddmMemory.c`/`tritonResource.c`/`tritonDxgi.c`/`AppleDcpDcpepCore.h` 4 层缺失保持未开放。
- 2026-12-26 Wave C2 结论（已回滚）：在 `0.1.960.23` 与精简版 `0.1.960.24`（剥离 `ColorTransformCaps`、`IndependentVidPnVSyncControl`、`HdrARGB10ScanoutSupport`、`Hdr10MetadataSupport`，并将 `QUERYTARGETGAMMACAPS`/`SCANOUT_CAPS` 置为 `STATUS_NOT_SUPPORTED`）上抓 `DxgKrnl` + `Win32k` ETW（`27,911` 条）：`DdiSetTimingsFromVidPn` 返回 `0` 后事件 `430` 记录 `RenewModeListSource=0xFFFFFFFF`，随后 `DxgkFinalizePathsModality` 事件 `494` 报 `VidPn source 0x0 from adapter 0x0000000000009479 is not in any session view, returning 0xC000000D`；`EnumDisplayDevicesW=0`、`QDC(1/2/4)=0`，摄像头 `MEAN_LUMA avg=6.75`（黑屏）。已干净回滚至 `AppleAgxWddm` **0.1.960.22**（`oem139.inf`，WDDM 2.4 `0x9006`），删除 `oem138.inf`/`oem140.inf`。
- 2026-12-26 Wave C3 实测（`AppleAgxWddm` **0.1.960.22**，`DWM_PID=1568`，`TDR_4101_DELTA=0`，`ALLOWLIST=obs64.exe`、`FIRST_DRAW_ALL=0`）：
  - `vkprobe-arm64.exe`：`Apple M1 Pro (G13S C0)`，Vulkan `1.4.370`，`12891.00 MiB DEVICE_LOCAL`
  - `AuroraFurMarkVK.exe` `1280x720` 10s：离屏 `407` 帧，`40.5 FPS`（`avg 24.69 ms`，`1296 MHz`，`65.1 C` die / `55.8 C` GPU / `30.8 W`，`px=PASS`）；窗口 DXGI FIFO `246` 帧，`24.6 FPS`（`avg 40.66 ms`，`63.5 C` die / `54.2 C` GPU / `27.8 W`，`px=PASS`）
  - 临时放行 `AgxwFirstDrawAllowList`（测完已恢复 `obs64.exe`）：`aurora-offscreen-test.exe` `0/4096` 差异像素（`750 ms`）；`aurora-gears-test.exe` `60/60` 帧（`worst=0`，`still-failed=0`，`7359 ms`）；`Glass/gpu/vkprobe/d3d11probe.c` 补齐 `0x5341544e`/`Apple M1`/`Apple Silicon` 匹配后 `d3d11probe-arm64.exe --system-hardware` 返回 `J414S_D3D11_SYSTEM_UMD_PASS`（`64/64` compute `Out[i]==3i` + `8/8` 采样 texel 精确一致）
  - 宿主机测试：`gears-test/run-host-tests.sh`（`bash`）`363/363` 普通 + `363/363` ASan/UBSan + `34` 源码检查通过；`offscreen-test/run-host-tests.sh` `422/423`（`row 10` 为旧版 `Aurora DLL` 命名断言）
- 2026-12-26 Wave D 已验：`AppleAvd` T6000 VP9 Profile 0 硬解 + `AuroraVideoDecMft.dll` VP9 MFT（`GPL-2.0-only`，位于 **tools/aurora-avd-mft/**，含 `avd_vp9_{types,probs_data,bitstream,dpb,pack,session}`、`avd-vp9-dec.exe`、`CLSID_AuroraAvdVp9Decoder` `{A5D81420-5650-3930-8003-4155524F5241}`，`MFVideoFormat_VP90`）。宿主机 `run-host-tests.sh` 通过 H.264 / HEVC / VP9（`119` 项）普通 `-O2` 与 ASan/UBSan。ARM64 内存签名部署（`Valid`，`PFX_SCOPED=0`，`regsvr32` 退出码 `0`）：`AuroraVideoDecMft.dll`（`SHA256=08E89759...`）、`avd-vp9-dec.exe`（`80E5B9AC...`）、`mft-decode-test.exe`（`AC39E42F...`）。实机对照 OBS `avcodec-62.dll`（`62.28.102`）`libvpx-vp9` v1.14.1 / `vp9` 软解参考 NV12，6 路（共 `142` 输出帧，`vp=8`，`dart_err=0x0`，WDDM Node 1 `errs=0/0`）全部 `y_diff=0`、`uv_diff=0`、`max_err=0`：
  - `avd-vp9-dec.exe`：`vp9_720p_adapt` `30/30`（`389.9 hw_fps` / `99.2 wall_fps`）、`vp9_1080p_adapt` `30/30`（`218.7` / `60.4`）、`vp9_720p_parallel` `20/20`（`265.8` / `96.5`）、`vp9_720p_er` `15/15`（`414.3` / `42.5`）、`vp9_720p_altref`（`aq-mode=2`）`45/45`（`402.8` / `108.1`）、`sf_showex`（Annex-B superframe + `show_existing_frame`，`sub=1 out=2`）
  - 注册态 `mft-decode-test.exe --test-negative --test-flush`：VP9 720p `30/30` 与 1080p `30/30`（`diff_bytes=0`、`max_err=0`、`avd_delta=30`、`dart_err=0x0`、`NEG_TESTS=0xc00d36b4`、flush `30/30`），回归 H.264 720p `30/30`、HEVC 720p `30/30`、HEVC 1080p `30/30` 全部 `RC=0`（`avd_delta=30`、`dart_err=0x0`、flush `30/30`）
  - MFT 枚举审计（`mft-decode-test.exe --enum`）：`H264_DEC` / `HEVC_DEC` / `VP90_DEC` / `H264_ENC` / `HEVC_ENC` 在 `HARDWARE | SORTANDFILTER` 下均排 `[0]`，在 `ALL | SORTANDFILTER` 下均排 `[1]`（`merit=0`），因系统已预装 `Microsoft H264 Video Decoder MFT`、`HEVCVideoExtension`、`VP9VideoExtensionDecoder`、`H264 Encoder MFT`、`HEVCVideoExtensionEncoder`（`Preferred` 键将 H264 固定指向微软软解），未改写系统 `Preferred` 注册表项。
- 2026-12-26 Wave E1 已验（`72ff311`）：`AppleKbdBacklight` **0.2.2.2**（`oem138.inf`）将 `DefaultBrightness` 改为 `FLG_ADDREG_NOCLOBBER` `0x00010003`，冷重启保留 `DefaultBrightness=160`、`IdleOffSeconds=0`；`AppleMesaBioJ804.c` 在重试 `> 1` 时增加 `50/100 ms` 掉电退避与 SPI CS/FIFO 复位（缓解强制断电后 `DiagSensorRc=-8`，宿主机测试与编译通过，实机 `oem36.inf` 未动）；`otest_core_tests.c` 第 10 行改为原生 Apple 命名，`423/423` 通过。
- 2026-12-26 Wave E2 已验（`67750a2`）：`tools/aurora-avd-mft/`（`GPL-2.0-only`）新增 10-bit HEVC Main10 与 VP9 Profile 2 `P010` 硬解，修复 `avd_hevc_pack.c` `dblk_en` 打包错误，新增 `avd-play.exe` 并更新 `manifest.j316s.json`。宿主机测试通过 H.264/HEVC/VP9（`129` 项，普通 + ASan/UBSan）。实机逐字节通过（全 `y_diff=0`、`uv_diff=0`、`max_err=0`、`dart_err=0x0`、WDDM Node 1 `errs=0/0`）：`hevc_720p_10bit` `20/20`（`1440.6 hw_fps`）、`hevc_1080p_10bit` `15/15`（`424.8 hw_fps`）、`vp9_720p_10bit` `20/20`（`410.1 hw_fps`）、`vp9_1080p_10bit` `15/15`（`202.6 hw_fps`）；注册态 `mft-decode-test.exe --p010 --test-flush` 通过 HEVC Main10 720p（`20/20`）、1080p（`15/15`）与 VP9 Profile 2 720p（`20/20`，均 `diff_bytes=0`、`max_err=0`）；`avd-play.exe --benchmark` 通过 `hevc_720p_8bit.mp4`（`NV12`、`189.8 wall_fps`、`avd_delta=30`）与 `hevc_720p_10bit.mp4`（`P010`、`78.0 wall_fps`、`avd_delta=50`）。
- 2026-12-26 Wave E3 已验（`6b32b8c`）：`AppleAgxWddm` **0.1.960.27**（`oem144.inf`，保留 `oem20.inf`/`oem122.inf`/`oem139.inf` 回滚）开放内屏 `0/90/180/270` 度旋转（`EDS_ROTATEDMODE` 下 `total=368`、`rot_mask=0xf`；`AgxwDescribeAllocationImpl` 对内屏报告 `CurrentRotation`、外屏保持 `IDENTITY`，修复 `DXGI_ERROR_MODE_CHANGE_IN_PROGRESS` `0x887A0025`；非恒等旋转时隐藏硬件光标），在 `AppleDisplayRingWorker` 即时发布 `ADRT` 亮度遥测，并加固 `BugCheck 0x119 (0x2, 0xC000000D)` 的 G13 drain-gate / 非活跃节点提交路径。实测（`DWM_PID=1568`、`NON_OK=0`、`NEW_MINIDUMPS=0`、`SYS_ERRS=0`）：`180°` `109.90 Hz`、`90°` `112.15 Hz`、`270°` `118.07 Hz`、`0°` `112.18 Hz`（摄像头确认 `90°` CCW `MEAN_LUMA=18.09` 与 `0°` `18.57`、`drops=0`），`1280x720@120Hz` 缩放 `118.90 Hz`，`60/120 Hz` 切换 `60.34`/`114.95 Hz`，Edge WebGL `TDR_4101 0->0`，`ADRT` 600 ms 内无 Present 即更新 `pending=0`、`apply_cnt 4->5->6`，`audit-windows` PASS（`17` 驱动、`2` 内核服务、`2` MFT）。
- 2026-12-26 Wave E4 WDDM 2.7 复测与回滚（`0.1.960.28`，`oem145.inf`）：启用 `0xC004` / `APPLE_DISPLAY_USE_WDDM22_TIMINGS=1`，将 `DxgkCbIndicateConnectorChange` 改为 `ConnIndicateWorkItem` 异步投递，Target 0 改为 `D3DKMDT_VOT_INTERNAL`，并抑制 `HpdAwarenessAlwaysConnected` Target 0 与未连接 Target 1 的虚假连接变化事件。实机启动遥测：`DdiDisplayDetectControl=2`（`TypeMask=0x8` `ENABLEHPD`）、`DdiQueryChildStatus=0`、`DdiQueryConnectionChange=0`、`DdiSetTimingsFromVidPn=4`（`LastSt=0`、`PathCnt=1`、`Path0InFlags=0x5`、`VidPnNull=0`、`Target0WireFmt=0x8`、`Target0ConnId=0`），`AgxDbgCofunc*` 全过，但 `EDD_COUNT=0`、`QDC_ALL=0`、`QDC_ACTIVE=0`、`EDS_CUR ok=False`。已干净回滚至 `AppleAgxWddm` **0.1.960.27**（`oem144.inf`）并还原 `Glass/` 至 `6b32b8c`，复验 `QDC_ACTIVE paths=1`、`3456x2234@120Hz rot=0`、`NON_OK=0`、`BRI=10`、`AuroraAutoLight=Running`、`PFX_SCOPED=0`、`audit-windows` PASS。
