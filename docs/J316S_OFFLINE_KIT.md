# J316s 离线联调与独立启动包

> 历史快照（2026-12-20 离线联调包说明，部分 commit hash 与文件布局已更新）。当前版本见 [README.zh-CN.md](../README.zh-CN.md)。

目标机：MacBook Pro 16" (M1 Pro, Late 2021, `MacBookPro18,1` / `J316s` / `T6000` / `board_id 0x0a`, 10C 2E+8P, 16 GiB RAM, `3456x2234` 120 Hz 30-bpp, `BCM4387` / `madagascar`).
宿主机：Legion 5 Pro 2025 (`16IAX10`, Intel `x86_64`, macOS 26.7.3 + Windows 双系统)。
本包所有文件均位于 `<workspace>`，未改动 `<desktop>`，也未修改各仓库的 `unified-windows` 分支、APFS 分区、NVRAM、`bputil`、`csrutil` 或 `kmutil`。

## 1. 仓库分支与补丁清单

| 仓库 | 本地分支 | HEAD | 上游改动 |
| :--- | :--- | :--- | :--- |
| [`aura`](<workspace>/aura) | `j316s-bringup` | `86555ca` | 合入 `aura#965`、`aura#966`、`aura#777`（`Makefile` 与 `rust/Cargo.toml` 手动合并 2 处） |
| [`mu`](<workspace>/mu) | `j316s-bringup` | `3bd8c66` | 合入 `mu#52`（`953bc65`）、`mu#53`（`3bd8c66`） |
| [`Glass`](<workspace>/Glass) | `j316s-bringup` | `2e576fe` | 合入 `Glass#117`（并修复 `AppleDcpTransportLifetimeTests.c` 中 2 个多余 `NULL`）、变基合并 `Glass#77`（BCM4387 Wi-Fi）、新增 `targets/j316s/` |
| [`aurora-installer`](<workspace>/aurora-installer) | `main` | `c6cfa52` | 未修改，用于提取 `ESP:\vendorfw\` |

补丁归档目录：`<workspace>/dist/patches/`

- 已应用：`aura-965-t6000-standalone-prep.patch`、`aura-966-t6000-display-dart-tables.patch`、`aura-777-t6000-gpu-agbp-dvfs.patch`、`mu-52-j316s-acpi.patch`、`mu-53-t6000-gpu-dcp.patch`、`glass-117-display-dcp.patch`、`glass-77-bcm4387-wifi-rebased.patch`（原始上游版存为 `glass-77-bcm4387-wifi-upstream.patch`）。
- 未应用（仅参考归档在 `dist/patches/reference/`）：`glass-114-j316s-audio.patch`、`glass-115-bcm4387-polling.patch`、`glass-116-spi3-input.patch`、`glass-156-j314s-wifi-dart.patch`。

## 2. 已编译 `aura` 镜像

全部校验和记录在 [`SHA256SUMS.txt`](<workspace>/dist/SHA256SUMS.txt)。

| 文件 | 大小 (B) | ESP vital / 上限 | 余量 | SHA-256 | 用途 |
| :--- | ---: | :--- | ---: | :--- | :--- |
| `dist/aura/aura-stage1.bin` | 819200 | `450088` / `1179648` (`0x120000`) | 729560 B | `6b94d1bae45114ccc145380b7f8f56055b6a70eac56bdb8eee80810b46cee738` | Stage 1 裸镜像（含 `AURORA-S1-CFG01\0` 与 `STACKBOT`），供 `fill_stage1_config.py` 填入 ESP PARTUUID |
| `dist/aura/aura-stage1-boot.macho` | 933888 | 同上 | 同上 | `840d5c429d39ee2ce6912b20c33855efc97a1b751f4075532d840509b15d697f` | 供 1TR `kmutil configure-boot` 安装的 Mach-O 启动对象（无 `__TEXT_BOOT_EXEC`） |
| `dist/aura/aura-windows-tethered.macho` | 1835008 | `1509552` / `2097152` (`0x200000`) | 587600 B | `14a4a46adbc401fc585c44b2564ff9f1efea93b10fb77182f8530bb8c7ee1bac` | 联机调试版 Windows HV（`chainload.py` 加载，使用了 `FILE_LIMIT=0x200000`） |
| `dist/aura/aura-windows-tethered.bin` | 5685248 | 同上 | 同上 | `f8c5e7a08e93a937cb3350eed5786b43da781fa2e0ddeba6f5633874c4a10228` | 同上 raw 二进制 |
| `dist/aura/aura-windows-esp-stage2.bin` | 5849088 | `1579216` / `2097152` (`0x200000`) | 517936 B | `dbeb0310cfe2b599cae8870ed45765b23cfaff092eaee4c9e812f33553981e12` | 独立冷启 ESP Stage 2 裸镜像（`WINDOWS=1 CHAINLOADING=1 ESP_STAGE2=1 LAB_PROXY=1 FILE_LIMIT=0x200000`，无 `AURORA-S1-CFG01\0`） |

`Glass/targets/j316s/` 脚本：

- [`target.json`](<workspace>/Glass/targets/j316s/target.json)：`j316s` 硬件参数与驱动清单。
- [`host-16iax10-setup.sh`](<workspace>/Glass/targets/j316s/tools/host-16iax10-setup.sh)：在 `16IAX10` 上配好 `aura/.venv`、`Glass/auroradbg/.venv`（跳过 `native/vdm`）、`~/.config/auroradbg/config.toml` 模板并检查 USB/DFU。
- [`boot-j316s.sh`](<workspace>/Glass/targets/j316s/tools/boot-j316s.sh)：生成合法的 `aura.windows.boot.v1` 配置并调用 `boot_windows.py` 联机启动。
- [`compose-winmu-stage2.py`](<workspace>/Glass/targets/j316s/tools/compose-winmu-stage2.py)：拼接 `winmu=<uuid>;<path>\ntso=1\n` 生成独立冷启 `stage2.bin`，可选同时调用 `aura/tools/fill_stage1_config.py`。
- [`build-mu-j316s-linux.sh`](<workspace>/Glass/targets/j316s/tools/build-mu-j316s-linux.sh)：在 Linux / WSL2 编译 `MACBOOKPRO16LATE2021_EFI.fd`。
- [`stage-j316s-windows.ps1`](<workspace>/Glass/targets/j316s/tools/stage-j316s-windows.ps1)：Windows 11 ARM64 管理员脚本（检查 `testsigning`、导入测试证书、`pnputil` 装驱动、调 `stage-aurora-vendorfw.ps1`、校验 `BCM4387` manifest）。

## 3. 离线验证结果

- `aura` 构建：3 个镜像全部链接通过；`aura-stage1.bin` 通过 `0x120000` 校验且含唯一 `AURORA-S1-CFG01\0` 与 `STACKBOT` 尾部；`aura-windows-esp-stage2.bin` 尾部为 `STACKBOT` 且不含 `AURORA-S1-CFG01\0`。
- `aura` 主机测试：`pytest tests/python/test_windows_t6000_board.py tests/python/test_display_dart_view.py -v` -> `1 passed, 34 skipped`。`test_display_dart_view.py` 依赖 Linux `MAP_FIXED_NOREPLACE`，在 macOS 上跳过，建议到 `16IAX10` 的 WSL2/Linux 下补跑一遍。
- `mu` 主机检查：`Tools/dtwindows.py check` 通过；`test_platform_configs.py` (5/5)、`test_fdf_fvmain_expansion.py` (3/3)、`test_wireless_handoff_validate.py` (4/4)、`test_dt_windows.py` (4/4)、`test_gpu_reservation_guard.py` (2/2) 全部通过。
- `Glass` 专项检查：`tests/check-kernel-safety.py` (`4 drivers clean`)、`AppleBcmCommon`、`AppleBcmWifi`（双遍含 ASan/UBSan 与 ADT MAC fallback）、`AppleDcp`、`AppleDisplay`（plain `20/20`、asan-ubsan `20/20`、12 gate + 5 crash records）全部通过。
- `Glass` 全量测试：`./tools/driver test all` -> **`platform host tests: 43 run, 0 failed`**（含 ASan/UBSan）。
- `targets/j316s/` 离线校验：`zsh -n` / `bash -n` / `py_compile` / `json.tool` 全部通过；`boot-j316s.sh --validate-only` 输出 `"result": "profile-valid"` 且 `"hardware_accessed": false`；`compose-winmu-stage2.py` + `fill_stage1_config.py` 生成结果尾部及 UUID 校验通过。

## 4. 回家上机步骤（Legion 5 Pro `16IAX10` -> M1 Pro `J316s`）

### Phase 0：宿主机准备与接线

1. 把整个 `<workspace>` 拷到 `16IAX10`。
2. 在 `16IAX10` 的 macOS 26.7.3 下运行：
   ```zsh
   ./Glass/targets/j316s/tools/host-16iax10-setup.sh
   ```
3. **只插 1 根普通 USB 数据线**（建议 USB-A 转 USB-C 或被动 USB-C 数据线，避开带闪电标志的主动雷电线和直连 RTX 5070 的显示口）：
   - M1 Pro 端接**左侧最靠屏幕转轴、紧挨 MagSafe 3 的 USB-C 口**（DFU 口）。
   - M1 Pro 供电走 **MagSafe 3**。
4. 黑苹果没有白苹果 `AppleHPMLib`，`abg vdm reboot` 不可用；目标机若彻底卡死，长按 M1 Pro 电源键硬重启。

### Phase 1：在 `16IAX10` 编出 Mu FD 与 Windows ARM64 驱动

1. 切到 `16IAX10` 的 Windows WSL2 / Linux 环境，装好依赖：
   ```bash
   sudo apt-get install -y build-essential clang llvm lld acpica-tools nasm python3-venv python3-pip git uuid-dev
   ./Glass/targets/j316s/tools/build-mu-j316s-linux.sh          # 基础 j316s
   # 或带 GPU/DCP ACPI:
   ./Glass/targets/j316s/tools/build-mu-j316s-linux.sh --gpu
   ```
   产出：`dist/mu/MACBOOKPRO16LATE2021_EFI.fd` 与 `.sha256`。同时可在 WSL2 下顺手跑 `pytest tests/python/test_display_dart_view.py -v` 补验 `#966`。
2. 交叉编译 `Glass` ARM64 `.sys` 驱动（需要本地提取的 WDK + Windows SDK `10.0.26100.6584`、`clang-cl`/`lld-link`/`osslsigncode`），或直接在 `16IAX10` 的 Windows 侧用 WDK 编译。
3. （可选）制作 WinPE 追加镜像，放到 `dist/winpe/winpe-appended.img`（偏移 `0x1e00000`）。

### Phase 2：联机调试（经 USB-C 代理拉起，不改主系统）

1. 先做好完整备份。在 M1 Pro 上单独划出测试用 stub APFS 卷和 Windows 卷（不要动主力 macOS APFS 卷），并在 1TR 恢复模式用 `kmutil configure-boot` 注册 `dist/aura/aura-stage1-boot.macho`。
2. M1 Pro 进 Aurora Stage 1 后，在 `16IAX10` 检查 `/dev/cu.usbmodem*` 并先跑 `--validate-only`：
   ```zsh
   ./Glass/targets/j316s/tools/boot-j316s.sh --internal --validate-only
   ```
3. 联机拉起 WinPE 或已安装的内部 NVMe Windows（自动捕获串口日志到 `logs/j316s-*/`）：
   ```zsh
   ./Glass/targets/j316s/tools/boot-j316s.sh --winpe
   ./Glass/targets/j316s/tools/boot-j316s.sh --internal
   ```
   如外接 USB-C 排查需要最小化，加 `--no-usb`；希望关机后留在代理里方便排查，加 `--no-reboot`。
4. 进入 Windows 11 ARM64 后开管理员 PowerShell，启用测试签名（`bcdedit /set testsigning on` 并重启），然后跑：
   ```powershell
   .\Glass\targets\j316s\tools\stage-j316s-windows.ps1 `
     -DriverRoot C:\path\to\drivers `
     -CertPath C:\path\to\test.cer `
     -VendorFwDir S:\vendorfw
   ```
   如需 `vendorfw`，先用 `aurora-installer` 从本机或 pinned IPSW（`26.6.2 / 25G83`）提取到 `ESP:\vendorfw\`。

### Phase 3：升级为不插第二台 Mac 的 `winmu=` 独立冷启

1. 记下 Windows ESP 的小写 GPT PARTUUID（`<esp-partuuid>`）。
2. 生成带 `winmu=` 的 Stage 2 镜像，并给 Stage 1 填入 3 秒 USB 代理恢复窗口（方便翻车时插线救回）：
   ```zsh
   python3 ./Glass/targets/j316s/tools/compose-winmu-stage2.py \
     --aura-stage2 ./dist/aura/aura-windows-esp-stage2.bin \
     --esp-partuuid <esp-partuuid> \
     --mu-path EFI/Aurora/MACBOOKPRO16LATE2021_EFI.fd \
     --output ./dist/aura/stage2-j316s.bin \
     --fill-stage1 ./dist/aura/aura-stage1.bin \
     --stage1-out ./dist/aura/aura-stage1-j316s.bin \
     --window-ms 3000
   ```
3. 把 `stage2-j316s.bin` 拷到 ESP 的 `\aurora\stage2.bin`，把 `MACBOOKPRO16LATE2021_EFI.fd` 拷到 ESP 的 `\EFI\Aurora\MACBOOKPRO16LATE2021_EFI.fd`。
4. 用 `aura/tools/macho_boot_object.py`（或直接在 recovery 用 `--raw`）把 `aura-stage1-j316s.bin` 装到 stub 卷。
5. 拔掉 USB 线，冷启长按电源键选测试卷。若卡在 `AppleDisplay` 接管前或键盘/USB-C 没上电，插回 `16IAX10` 在 3 秒代理窗口内抓取日志，对照 `aura#965` / `aura#966` 排查。

## 5. 已知未完项与风险

- `aura#965`、`aura#966` 为草稿 PR，尚未在 `J316s` 实机验证；`aura#777` 的 2.5 GiB AGBP 同样需要实机核对。
- `BCM4387` 蓝牙（`14e4:5f71`）当前 fail-closed；内建扬声器受保护外放未完成（`Glass#114` 仅耳机/麦克风且存在冲突，放在 `reference/`）。
- `Glass` 驱动需 `bcdedit /set testsigning on`；反作弊/部分 DRM 会拒绝测试签名。
- `aura-windows-tethered` 与 `aura-windows-esp-stage2` 均使用 `FILE_LIMIT=0x200000`，超出默认 `0x120000` 断言，首次独立冷启需重点观察 DCP `__OS_LOG` 是否覆盖。

## 6. 回滚

- 主力 macOS APFS 卷全程未被改动。
- 若需彻底移除：长按电源键进入 macOS Recovery（或正常进主力 macOS），在磁盘工具 / `diskutil` 中删除测试用 stub APFS 卷和 Windows 分区（WINESP / WINDOWS / WINSRC），再将主力 macOS 设回默认启动磁盘即可。
- 如出现异常无法进 macOS，用 `16IAX10` 通过左侧后方 DFU 口使用 Finder / Apple Configurator 恢复（macOS `26.7.3` 版本高于 M1 Pro 的 `26.6.2`）。
