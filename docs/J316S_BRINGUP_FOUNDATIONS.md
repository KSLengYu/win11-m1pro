# J316s Bring-Up 地基与实测状态

2026-12-24 在 `mbp-win` 完成冷启动复测、屏幕亮度摄像头核验与 3 个 SMC 新驱动签包实测；未修改 **Glass/drivers/AppleMcaAudio/**。

## 各项状态

| 项目 | 状态 | 备注 |
| :--- | :--- | :--- |
| 电池百分比准确度 | 已实测 | `AppleSmcBattery` **0.5.3.0**（`oem69.inf`），`Win32_Battery` 返回 `99%`，与 `BRSC=99` 一致 |
| 风扇转速读取/控制 | 已实测 | `AppleSmcGpio` **0.7.9.0**（`oem71.inf`）+ `AppleSmcSensors` **1.0.8.0**（`oem70.inf`）+ **tools/smc-fan-ctl.c**，重启后双风扇 `set 0/1 2500` 实转 |
| 屏幕亮度调节 | 已实测（手动） | 摄像头实测 `5%` `116.48` -> `10%` `124.23` -> `85%` `151.88`（`CENTER_LUMA`）；新增 **tools/j316s-brightness-ctl.ps1** |
| 传感器（`AppleAopSensors`） | 部分实测 | **1.0.357.232**（`oem50.inf`，`ROOT\SYSTEM\0002`），铰链/IMU/四元数/ALS 温度正常；`Redbird` 光照与色温 `n=0`（`Diag[6]=0xC7`，缺 `aop-als-cal.bin`） |
| 麦克风波束成形/降噪 | 已实测并提交 | 提交 `d6d50d5`（`AppleAopMicApo.dll` v7 + `mic-dsp-ctl.exe`） |
| GPU 离屏共享纹理（`AppleAgxWddm`） | 部分通过（未修完） | **0.1.960.7**（`oem67.inf`，保留 **oem20.inf** `0.1.960.6` 回滚），NT 共享句柄 `misc=0x802` 全过，传统 `misc=0x2` 仍有 `PARTIAL`/`STALE_ALIAS` |
| 左侧 USB-C / USB4 | 已加载，未测 USB4 设备 | `AppleTypeC` **0.4.0.6**（`oem61.inf`）+ `AppleUsb4` **1.1.4.4**（`oem58.inf`）；临时 `adt-dump` 已移除 |
| 外接 DP 显示器（`dcpext`） | 在研，未出画面 | `AppleDisplayExt` **0.1.30.0**（`oem68.inf`）+ `AppleDisplayExtIdd` **0.1.25.0**（`oem65.inf`），外屏仅亮背光无图像 |
| 摄像头（`ISP`） | 地基完成，未实测 | `AppleIsp` 接受 `platform_id=3`（J316s），`AppleAdtCore` 支持 T6000/T6020 608 KiB ADT，缺 ACPI 表 |
| ANE 神经引擎（`H13`） | 地基完成，未实测 | 新增 `AppleAneH13Core` 契约表、16 KiB IOVA/DART 校验与宿主机测试，缺 ACPI 表 |
| 傻瓜安装器 | 命令行原型，未实机跑 | **tools/j316s-installer/**（`manifest.j316s.json`、`j316s-install.py`、10 条单测） |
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
- `WmiSetBrightness` 全部返回 `0x00000000`（`set=4, set_fail=0`）；`ADRT` v5 在异步 `A408` 提交后立刻写遥测，需等下次 Present 才会把 `pending=1` 清零并增加 `apply_count`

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

- `AppleAopSensors` 缺少从 macOS `ioreg` 导出的 `aop-als-cal.bin`，`Redbird` 环境光 `lux/cct` 为 `0`，暂无法接自动亮度。
- `AppleAgxWddm` **0.1.960.7** 传统 `misc=0x2` 共享纹理仍有数据页缓存一致性/陈旧别名问题；`ADRT` 亮度遥测 `pending=1` 滞后到下次 Present。
- `AppleDisplayExt` **0.1.30.0** 外接 DP 显示器目前仅拉起背光，无画面输出。
- `AppleIsp` 和 `AppleAne` 的 T6000/J316s ACPI 表（`ISP.asl`、`ANE.asl`）尚未从实机 ADT 抓取地址与中断号，未写入 `mu/Platform/MacBookPro16Late2021Pkg/`。
- `AppleDisplay/tests/run-host-tests.sh` 在 macOS 系统 `Python 3.9.6` 下跑尾部 `decode-apple-display-direct-session-v7.py` 会因 `dict | None` 语法报错；C 测试全部通过。
- `tools/j316s-installer/j316s-install.py` 目前是命令行原型，无 GUI，未在实机走完整装机。
- `mbp-win` 历史目录 `C:\Aurora\*` 下仍留有 9 份旧 `makecat.exe`（`ANY_PFX=0`）。
