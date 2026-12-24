# J316s Windows 11 ARM64 安装器

给 MacBook Pro 16 英寸 M1 Pro（`MacBookPro18,1` / `J316s` / `T6000`）准备 Windows 11 ARM64 分区、提取本机固件标定、写入 1TR 原生 AppKit 引导程序、首次进桌面自动收尾，以及无损卸载回收空间的本地工具集。

本目录只包含源码与脚本，不提交任何 `.sys` / `.exe` / `.dll` / `.pfx` / `.bin` / `.dat` / 固件或标定文件。

## 目录结构

| 文件 | 用途 |
| --- | --- |
| `manifest.j316s.json` | 驱动分层、`offline_pnp_drivers` / `postboot_drivers`、6 项必需注册表、Root PDO、`expected_versions`、`stage2_flags` 与受保护路径声明 |
| `j316s-install.py` | 主 CLI 与中文向导（`preflight` / `plan` / `extract-firmware` / `verify-bundle` / `generate-postboot` / `stage-recovery` / `audit-windows` / `apply` / `uninstall` / `wizard`） |
| `firmware_extract.py` | 在 macOS 本机提取 BCM4387 Wi-Fi/BT 固件与标定（生成 schema-2 `manifest.json`）、`isp_1921_01XX.dat`（`44352` B）和 `aop-als-cal.bin` |
| `recovery_stage.py` | 校验 Stage 1 Mach-O 布局（无 `__TEXT_BOOT_EXEC`），将原生 AppKit 引导器写入 stub 卷并生成 `.IAPhysicalMedia` 和 `install-config.json` |
| `uninstall.py` | 无损卸载规划与执行（默认 `--dry-run`），先 `bless --setBoot --mount /` 再删 `stub`/`WINSRC`/`WINDOWS`/`WINESP`，最后 `diskutil apfs resizeContainer disk0s2 0` |
| `build-bundle-j316s.sh` | 一键打包离线安装 Bundle，输出 `bundle-manifest.json` 与 `SHA256SUMS.txt`，硬拦截 `.pfx`/`.p12`/`.key`/`.pem` 泄漏 |
| `recovery-app/` | 1TR 自动拉起的纯 AppKit 中文引导程序（macOS 13.0+，零 SwiftUI/Combine/CryptoKit/CryptoTokenKit，PTY 自动应答 `bputil -nc` + `kmutil configure-boot`） |
| `macos-gui/` | macOS 端原生 AppKit 中文图形界面（本机体检、一键安装、固件提取与校验、一键无损卸载） |
| `test_installer.py` | Python 3.9+ 标准库单元测试 |

## 常用命令

本机体检与分区规划预览（只读）：

```sh
python3 tools/j316s-installer/j316s-install.py preflight
python3 tools/j316s-installer/j316s-install.py plan --standalone-winpe
```

提取本机固件与标定（输出目录不要放进 git）：

```sh
python3 tools/j316s-installer/j316s-install.py extract-firmware --out /tmp/j316s-fw
```

打包离线 Bundle（会检查驱动完整性和私钥泄漏）：

```sh
bash tools/j316s-installer/build-bundle-j316s.sh \
  --drivers-dir /path/to/drivers \
  --aura-dir /path/to/aura \
  --mu-fd /path/to/MACBOOKPRO16LATE2021_EFI.fd \
  --build-recovery-app \
  --out /tmp/j316s-bundle
```

构建并预览 1TR 原生引导 App 与 macOS 端 GUI：

```sh
bash tools/j316s-installer/recovery-app/build-recovery-app.sh recovery /tmp/j316s-rec --arch arm64
bash tools/j316s-installer/recovery-app/build-recovery-app.sh preview /tmp/j316s-rec-preview
open "/tmp/j316s-rec-preview/Aurora J316s 引导安装器.app" --args --preview

bash tools/j316s-installer/macos-gui/build-macos-gui.sh /tmp/j316s-gui
open "/tmp/j316s-gui/Aurora J316s 安装器.app" --args --preview
```

启动交互式中文向导：

```sh
python3 tools/j316s-installer/j316s-install.py wizard
```

无损卸载预览（默认不修改磁盘）：

```sh
python3 tools/j316s-installer/j316s-install.py uninstall --dry-run
```

真实卸载必须加 `sudo`、`--apply`、`--yes-i-understand` 和 `--confirm-phrase "卸载Windows并回收空间"`。

## 保护规则

- 绝对不修改 `Apple_APFS_ISC`（`disk0s1`）和 `Apple_APFS_Recovery`（`disk0s6`）。
- 卸载规划拒绝完整第二套 macOS 容器、未识别分区以及主 macOS 与 Recovery 之外的分区。
- Windows 首次启动脚本 `j316s-firstboot.ps1` 不删除 `C:\Windows\ServiceState\AppleMesaBio\`、`C:\ProgramData\Aurora\AppleNvram\` 和 `oem20.inf`。
- `AllowSpeakerRender=1` 和 `SpeakerAudible=1` 只在确认 `SpeakerGuardJ316s` 服务处于 `Running` 状态后写入。

## 局限

- 全新分区安装、WinPE 自动切回 `stage2-prod.bin`、`recovery-app` 的真实 1TR 启动以及真实无损卸载尚未在目标机上做写入验证（当前真机保留可用 Windows 11 分区）。
- `recovery-app` 在 x86_64 宿主机交叉编译 `arm64-apple-macosx13.0` 后只能做静态链接与签名校验，实际 1TR 弹窗需在 M1 Pro 真机 1TR 中启动确认。
