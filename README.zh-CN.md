# Aurora-J316s

[English](README.md) | [简体中文](README.zh-CN.md)

在 MacBook Pro 16 英寸 M1 Pro（`MacBookPro18,1` / `J316s` / `T6000`）上运行裸机 Windows 11 Pro ARM64 的 ACPI 表、辅助脚本、调试工具与三个分叉仓库的固定提交记录，给折腾 `J316s` 或相近 `T6000` 机型的开发者参考。

本仓库只放源码、脚本和文档，不包含 `.sys`、`.exe`、`.fd`、`.bin`、`.wim` 或任何签名证书与私钥。

本套移植、调试与脚本编写过程使用了 AI 辅助（`Assisted-by: LLM (Antigravity)`）。

## 目标硬件

- 机型：`MacBookPro18,1`，板号 `J316s`，SoC `T6000`（10 核，`G13S`），16 GiB 内存
- 屏幕：`3456x2234 @ 120 Hz`
- 无线：`BCM4387` Wi-Fi（`14e4:4433`）与蓝牙（`14e4:5f71`）
- 音频：`MCA0`（`ACPI\NTAS0080`），6 颗 `TAS2764`（`SN012776`）扬声器功放，`CS42L84` 耳机编解码器
- 实测系统：Windows 11 Pro ARM64（`26300.9457`，zh-CN），`testsigning = Yes`

## 相关仓库与提交

代码改动分布在 `aurora-silicon` 的三个分叉仓库 `j316s-bringup` 分支上：

| 仓库 | 分支 | 上游基线 | HEAD | 内容 |
| --- | --- | --- | --- | --- |
| [KSLengYu/Glass](https://github.com/KSLengYu/Glass) | `j316s-bringup` | `a5461e1` | `6e71f48` | `AppleDisplay`（`Glass#117`）、`AppleBcmWifi`（`Glass#77`）、`AppleBcmBluetooth` `0.36.0.0`、`AppleMcaAudio` `0.4.6.4`、Triton UMD 渲染修复、`AppleSpi3Diag` 单次中断 8 报告、`targets/j316s/` |
| [KSLengYu/aura](https://github.com/KSLengYu/aura) | `j316s-bringup` | `533c66e` | `f1fb721` | `aura#965`/`#966`/`#777`、独立 `winmu` 全非 TZ RAM 读写映射、`AGBP`+`AGG1` GPU 移交、`BCM4387` PCIe + `NWH2` v2 DART + `USB-DRD2` 初始化、60 fps shadow tick |
| [KSLengYu/mu](https://github.com/KSLengYu/mu) | `j316s-bringup` | `9b0a3b7` | `5252358` | `mu#52`/`#53`、新增 `j316s-full-audio` 配置并发布 `MCA0`（`NTAS0080`）9 个独占 MMIO 窗口 |

`aurora-installer` 未修改，直接使用上游 `c6cfa52`。

## 实测状态

- 启动：通过 `aura` Stage 2 + `mu`（`j316s-full-audio`）独立冷启进入桌面，部署完成后不再需要连接第二台 Mac。
- 显示与 GPU：`AppleAgxWddm` + `AppleDisplay` 跑在 `3456x2234 @ 120 Hz`，`AgxwFirstDrawAll=0`；Triton UMD 补了局部 `DiscardView1`、多表面 `Present1` 索引选择与本地分配重封装。
- 存储、USB、键鼠：NVMe、`XHC2`、SPI3 键盘与触控板可用（`APPLE_SPI_MAX_REPORTS_PER_INTERRUPT=8`）。
- Wi-Fi：`BCM4387` 驱动 **0.151.0.0** 正常联网。
- 蓝牙：`BCM4387` 驱动 **0.36.0.0** 已接入 DART 客户端支持。
- 内置 6 扬声器：`AppleMcaAudio` **0.4.6.4**（`oem25.inf`）已出声，当前硬锁在 `-20.0 dB`（`DVC>=40`，`Gain<=15`，高音 800 Hz HPF）。将 `TAS2764` 的 `TDM_CFG4`（`0x0D`）从 `0x00` 改为 `0x12`（`TX_FILL_HIZ | TX_OFFSET_1 | TX_RISING`）后，解决了每根共享 `SDOUT` 线上 3 颗功放抢总线导致 `SensePeak=0` 的问题。
  - `SenseUseRxb=0`（`Cl0 RXA`）实测：`SeenLiveMask=0x3F`，`SenseProven=1`，立体声 1 kHz 下 `V=361..527 mV`、`I=103..141 mA`、`Pwr=45..91 mW`、`SenseNZ=49152/49152`、`SensePeak=1955`、`Fault=0x00`、`TripMask=0x00000000`、`Underruns=0`、`AuthDenied=0`。
  - 停止播放 300 ms 后：`Active=0`，`HwDvc[0..5]=200`，`Pwr=[81,81,81,81,81,81]`。
- 刘海安全区：[NotchGuard.cs](tools/NotchGuard.cs) 负责避让屏幕顶部刘海区域。

## AppleMcaAudio 安全门禁与 Phase 2 编译开关

`Glass` 仓库里的默认源码维持 fail-closed：

- `AppleSpeakerSafetyCore.h`：`NTASI_SPKSAFE_OUTPUT_AUTHORISED` 默认 `0`
- `AppleMcaRenderCore.h`：`NTASI_MCA_RENDER_PHASE` 默认 `NTASI_MCA_RENDER_PHASE_DRY_RUN`（`1`）
- `AppleMcaAudio.inx`：`AllowSpeakerRender=0`，`SpeakerAudible=0`

提交后宿主机测试命令：

```sh
sh Glass/drivers/AppleMcaAudio/tests/run-host-tests.sh
sh Glass/drivers/AppleBcmBluetooth/tests/run-host-tests.sh
sh Glass/drivers/AppleBcmCommon/tests/run-host-tests.sh
```

实测通过的 `0.4.6.4` Phase 2 二进制使用 `-DNTASI_SPKSAFE_OUTPUT_AUTHORISED=1 -DNTASI_MCA_RENDER_PHASE=NTASI_MCA_RENDER_PHASE_AUDIBLE` 编译，并在 `HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\NTAS0080\0\Device Parameters` 下设置以下 `DWORD`：

- `AllowSpeakerRender=1`
- `SpeakerAudible=1`
- `SenseUseRxb=0`（`0`=Cl0 RXA，`1`=Cl0 RXB，`2`=Cl1 RXB 从时钟）

暂时不要解除 `-20.0 dB` 限幅（`DVC>=40`、`Gain<=15`）。`AppleMcaRenderCore.c` 目前直接输出宽带立体声，还没有软件二分频、FIR 调音和 `speakerguardd` v2 冲程保护。

## 目录说明

- [acpi/J316MCA.asl](acpi/J316MCA.asl)：`MCA0`（`NTAS0080`）独立 SSDT，与 `NtasiMediaJ316s.h` 的 9 个 MMIO 窗口对应。
- [tools/mca/mca-probe-j316s.c](tools/mca/mca-probe-j316s.c)：只读 `IOCTL` 诊断工具。
- [tools/mca/mca-dryrun-snapshot.c](tools/mca/mca-dryrun-snapshot.c)：Phase 1 dry-run 快照读取工具。
- [tools/mca/mca-phase2-listen.c](tools/mca/mca-phase2-listen.c)：Phase 2 出声与 I/V 回读验证工具（左 880 Hz / 右 1175 Hz / 双声道 1 kHz，用 `aarch64-w64-mingw32-gcc -O2 -municode` 编译）。
- [tools/NotchGuard.cs](tools/NotchGuard.cs)：刘海安全区工具源码。
- [tools/build-and-deploy-stage2.sh](tools/build-and-deploy-stage2.sh)：构建 `aura` Stage 2 并可选经 SSH 部署 `stage2.bin`（参数/环境变量：`AURORA_TOOLS`、`ESP_PARTUUID`、`SSH_HOST`）。
- [tools/win-ssh-bootstrap.py](tools/win-ssh-bootstrap.py)：局域网一次性 HTTP 脚本，安装 Win32-OpenSSH ARM64（`--host-ip`、`--zip`、`--pubkey` 或 `--pubkey-file`）。
- [tools/fix-fonts.ps1](tools/fix-fonts.ps1)、[tools/fix-notch-and-power.ps1](tools/fix-notch-and-power.ps1)、[tools/tune-ui.ps1](tools/tune-ui.ps1)：Windows 桌面设置脚本。
- [docs/J316S_GAP_REPORT.md](docs/J316S_GAP_REPORT.md)、[docs/J316S_OFFLINE_KIT.md](docs/J316S_OFFLINE_KIT.md)：2026-12-19 至 20 日的历史排查与离线联调快照。

## 当前局限

- 扬声器硬锁在 `-20.0 dB`，音量偏小；软件二分频、声学调音与 `speakerguardd` v2 冲程限幅未完成。
- 睡眠唤醒不稳定，唤醒后容易崩。
- 3.5 mm 耳机口（`CS42L84`）、内置麦克风、摄像头（`ISP`）、Touch ID、`ANE`、`AVD`/`AVE`、SD 读卡器（`GL9755`）、USB-C 外屏 DP Alt-Mode 未验证或不可用。
- 所有自编译驱动需要 `bcdedit /set testsigning on` 与自签名 catalog，反作弊和部分 DRM 会拒绝测试签名。
- `aura` Stage 2 使用 `FILE_LIMIT=0x200000`，高于默认 `0x120000` 断言。

## 致谢

- `aurora-silicon`（`https://github.com/aurora-silicon`）
- `Asahi Linux`（`https://asahilinux.org`）

## 许可

本仓库文件采用 MIT 许可，见 [LICENSE](LICENSE)。三个分叉仓库沿用上游各自许可（`Glass`：MIT/SPDX，`aura`：GPL-2.0-only，`mu`：BSD-2-Clause-Patent / 文件头声明）。
