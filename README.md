# win11-m1pro

[English](README.md) | [简体中文](README.zh-CN.md)

Single monorepo containing `Glass/`, `aura/`, `mu/`, ACPI tables, and helper scripts for running bare-metal Windows 11 Pro ARM64 on MacBook Pro 16-inch M1 Pro (`MacBookPro18,1` / `J316s` / `T6000`). For developers working on `J316s` or nearby `T6000` hardware.

Source, scripts, and docs only. No prebuilt `.sys`, `.exe`, `.fd`, `.wim`, signing certificates/keys, or Touch ID state files from `C:\Windows\ServiceState\AppleMesaBio\` are included.

## Target hardware

- Machine: `MacBookPro18,1`, board `J316s`, SoC `T6000` (10-core, `G13S`), 16 GiB RAM
- Panel: `3456x2234 @ 120 Hz`
- Wireless: `BCM4387` Wi-Fi (`14e4:4433`) and Bluetooth (`14e4:5f71`)
- Audio: `MCA0` (`ACPI\NTAS0080`), 6x `TAS2764` (`SN012776`) speakers, `CS42L84` 3.5 mm jack codec, `AOPA` (`ACPI\NTAS0081`) 3-mic PDM array
- Card reader: Genesys Logic `GL9755` SDXC (`17a0:9755`) on `apcie` port 1
- Touch ID: `ACPI\NTAS00B0`, T6000 cold SEP / Sepos13 / Mesa R3 (`0x3352`)
- Tested OS: Windows 11 Pro ARM64 (`26300.10251`, zh-CN), `testsigning = Yes`

## Repository layout

- `Glass/` (base `aurora-silicon/Glass@a5461e1`): `AppleDisplay` (`Glass#117` + deferred D0 wake unblank and 250 ms cursor holdoff), `AppleAgxWddm` 0.1.960.10 (EL2 bare-metal UAT TLBI HVC + wake cursor sync), `AppleBcmWifi` 0.151.0.2, `AppleBcmBluetooth` 0.36.0.0, `AppleMcaAudio` 0.4.8.0, `AppleMesaBio` 0.2.0.5, `AppleSdHost` 0.54.0.1 (T6000 `dart-apcie1` 2-level dynamic ADMA2), `AppleAic` / `AicHal` T6000 PCIe MSI bank `[1581, 1613)`, `AppleTypeC` 0.4.0.6, `AppleUsb4` 1.1.4.4 (WIP), `AppleDisplayExt` 0.1.30.0 / `AppleDisplayExtIdd` 0.1.25.0 (WIP), `AppleAopAudio` 0.1.357.174 + `AppleAopMicApo.dll` / `mic-dsp-ctl.exe`, `AppleAopSensors` 1.0.357.232 + `aop-sensors-ctl.c`, `AppleCpuFreqPep` T6000 thermal keys and dual-P-cluster LPM, `AppleSmcBattery` 0.5.3.0, `AppleSmcGpio` 0.7.9.0, `AppleSmcSensors` 1.0.8.0, `AppleAne` 0.2.10.0 (T6000 H13 direct-MMIO + SID `0..15` + inference verified), `AppleIsp` 0.3.22.0 (T6000 ISP11 + IMX558 1080p/720p full-range BT.709 MF RGB32/NV12 verified), `AppleAvd` (T6000 `avd-fw-v3-t0` bit-exact H.264 decode verified), `AppleAve` (T6000 `6070.11.1` / `22G74` + `AuroraVideoEncMft.dll` H.264/HEVC encode verified), `AppleNvram` 0.2.0.0 + `aurora-bless.exe` (SPI1 NOR NVRAM + Windows-to-macOS boot switcher), Triton UMD fixes, `AppleSpi3Diag` 8-report drain, `targets/j316s/`.
- `aura/` (base `aurora-silicon/aura@533c66e`): `aura#965`/`#966`/`#777`, standalone `winmu` full non-TZ RAM RW map, `AGBP`+`AGG1` GPU handoff, `BCM4387` PCIe port 0 + `NWH2` v2 DART, `GL9755` PCIe port 1 prep (`dart-apcie1` SID 1 MSI doorbell map `0xffffc000`), `USB-DRD0`/`1`/`2` aliases, `dart-aop` prep, 60 fps shadow tick, `HV_GPU_TLBI_CTL_MAGIC` EL2 bare-metal (`HCR_EL2.{VM,DC}=0`) outer-shareable GPU UAT TLBI HVC, T6000/J316s Touch ID SEP handoff and `XARTWIN1` native write window (`WINDOWS_TOUCHID=1`).
- `mu/` (base `aurora-silicon/mu@9b0a3b7`): `mu#52`/`#53`, `T600XFamilyPkg/AcpiTables/Cpus.asl` `_LPI` states, `j316s-full-audio` profile publishing `MCA0` (`NTAS0080`), `XHC0`/`XHC1`, `AOPA` (`NTAS0081`), gated `MESA` (`NTAS00B0`, `NTASI_ENABLE_TOUCHID`), and `.github/workflows/build-mu-j316s.yml`. Run **git submodule update --init --recursive** to fetch the Microsoft Mu submodules under `mu/`.
- [acpi/J316MCA.asl](acpi/J316MCA.asl): standalone `MCA0` (`NTAS0080`) SSDT source matching the 9 MMIO windows in `NtasiMediaJ316s.h`.
- [tools/mca/mca-probe-j316s.c](tools/mca/mca-probe-j316s.c), [tools/mca/mca-dryrun-snapshot.c](tools/mca/mca-dryrun-snapshot.c), [tools/mca/mca-phase2-listen.c](tools/mca/mca-phase2-listen.c), [tools/mca/speakerguardd-j316s.c](tools/mca/speakerguardd-j316s.c): read-only probe, dry-run snapshot, Phase 2 sweep, and Windows `SGV2` speaker-protection daemon/service (compile with `aarch64-w64-mingw32-clang -O2 -municode`).
- [tools/NotchGuard.cs](tools/NotchGuard.cs): notch safe-area utility source.
- [tools/smc-fan-ctl.c](tools/smc-fan-ctl.c): user-mode CLI for SMC fans, battery telemetry, and charge limit (`status` / `set` / `auto` / `charge-limit`, compile with `aarch64-w64-mingw32-gcc -O2 -lsetupapi`).
- [tools/j316s-brightness-ctl.ps1](tools/j316s-brightness-ctl.ps1): WMI screen brightness helper (`-Get` / `-Set` / `-Step` / `-Diag` / `-LuxToPercent`).
- [tools/aurora-auto-light/](tools/aurora-auto-light/): auto-brightness and keyboard backlight service (`AuroraAutoLight`) linking `AppleAopSensors` (`Redbird` ALS + hinge angle), `\\.\LCD`, and `AppleKbdBacklight`.
- [tools/j316s-installer/](tools/j316s-installer/): CLI installer prototype (`manifest.j316s.json`, `j316s-install.py`, `test_installer.py`).
- [tools/build-and-deploy-stage2.sh](tools/build-and-deploy-stage2.sh): builds `aura` ESP Stage 2 and optionally pushes `stage2.bin` via SSH (`AURORA_TOOLS`, `ESP_PARTUUID`, `SSH_HOST`, optional `--touchid` and `--winsleep`).
- [tools/win-ssh-bootstrap.py](tools/win-ssh-bootstrap.py): one-shot LAN HTTP helper to install Win32-OpenSSH ARM64 (`--host-ip`, `--zip`, `--pubkey` or `--pubkey-file`).
- [tools/fix-fonts.ps1](tools/fix-fonts.ps1): restores DPI-scaled `Microsoft YaHei UI` fonts (`AppliedDPI=192`, `H=-24`, `Q=5`), `EnableTransparency=1`, drop shadows, and ClearType.
- [tools/fix-notch-and-power.ps1](tools/fix-notch-and-power.ps1), [tools/tune-ui.ps1](tools/tune-ui.ps1): Windows desktop scripts.
- [docs/J316S_BRINGUP_FOUNDATIONS.md](docs/J316S_BRINGUP_FOUNDATIONS.md): J316s bring-up status and 2026-12-24 live measurements (Chinese).
- [docs/J316S_GAP_REPORT.md](docs/J316S_GAP_REPORT.md), [docs/J316S_OFFLINE_KIT.md](docs/J316S_OFFLINE_KIT.md): historical Dec 19-20 bring-up snapshots (Chinese).

`aurora-installer` was used unmodified at upstream `c6cfa52`.

## Verified status

- Boot: standalone ESP Stage 2 via `aura` + `mu` (`j316s-full-audio`), no second Mac needed after initial setup.
- Display and GPU: `AppleAgxWddm` **0.1.960.10** (`oem89.inf`, keeping `oem20.inf` `0.1.960.6` rollback) + `AppleDisplay` at `3456x2234 @ 120 Hz` with `AgxwFirstDrawAll=0`, paired with `aura` `HV_GPU_TLBI_CTL_MAGIC` (`stage2.bin` sha256 `4b509b9149fa1fc427bd05439bb125eb1bb51885090e6d057d04d82e16e18241`, clearing `HCR_EL2.{VM,DC}` around `TLBI ASIDE1OS`/`VMALLE1OS`). **0.1.960.10** adds deferred D0 wake unblank and 250 ms cursor holdoff (atomic unblank with cursor and saved brightness on the first DWM Present; telemetry `WakeHoldoffArms`/`WakeAtomicCommits`/`WakeFallbackFlushes`/`WakeLastCommitUs`), cold-boot verified with physical sleep/wake visual and telemetry check pending. On the `0.1.960.9` baseline, `AgxwGpuTlbiHvcOkCount` ran `780->2043` (`FailCount=0`) across `aurora-offscreen-test.exe` v4: `CASE1_SEQ_REUSE` (`SEQ_ZERO`, `SEQ_A_T0/T50`, `SEQ_B_T0/T50`, `SEQ_C_T0`), `CASE2_SIMUL`, `CASE3_SEQ_THRASH` (`THRASH_A`, `THRASH_B_AFTER_CACHE_EVICT`, `THRASH_C_NO_EVICT`), and `CASE4_CLEAR_NT` (`PRE_D1_CLR_SYNCED`, `C4_CLR_SYNCED`, `C4_NT_PAT`, `C4_NT_CLR`, `POST_D1_CLR_FLUSH/EVENT`) all passed `3686400/3686400`. `C4_CLR_FLUSH`/`C4_CLR_EVENT` stay `ALL_ZERO` as expected without a `Map` sync barrier. Manual brightness (`EnableBrightnessV1=1`, `WmiMonitorBrightness`, [tools/j316s-brightness-ctl.ps1](tools/j316s-brightness-ctl.ps1)) was camera-verified (`CENTER_LUMA` `116.48` at 5%, `124.23` at 10%, `151.88` at 85%). Triton UMD preserves sub-rect `DiscardView1`, fixes multi-surface `Present1` indexing, re-wraps local allocations, and disables `OutputMergerLogicOp` / caps FL `11_0` (fixing white-on-white Direct2D 1/16-alpha icons in Quick Settings and Microsoft sign-in).
- Storage, SDXC, USB, input: NVMe, all 3 USB-C ports via `AppleTypeC` **0.4.0.4** (`oem59.inf`, `ROOT\SYSTEM\0001`, `T6000PortEnableMask=0x7`, verified across cold reboot: Port 0 `SNK/UFP` `OFF`, Port 1 `SRC/DFP` `USB3` with physical USB-C 2.0 hot-plug `VID_346D&PID_5678`, Port 2 `SRC/DFP` `USB3` dock `057e:2003`, `last_err=0x0`), SPI3 keyboard/trackpad (`APPLE_SPI_MAX_REPORTS_PER_INTERRUPT=8`), and `GL9755` SDXC via `AppleSdHost` **0.54.0.1** (`oem91.inf`, `NtasiSdHostDartMode=3`): 2-level dynamic 16 KiB page tables on T6000 `dart-apcie1` (`0x582008000`, SID 1) preserving `aura`'s MSI doorbell (`0xffffc000`) and running 50 MHz High Speed ADMA2. Measurements on a 64 GB `SL64G` card (`0.53.0.0` `Mode=2` PIO vs `0.54.0.1` `Mode=3` ADMA2): raw `\\.\PhysicalDrive1` 16 MiB read went `1.05 MB/s` (`15267.9 ms`) -> `17.00 MB/s` (`941.39 ms`), 64 MiB read `19.70 MB/s` (`3248.65 ms`); unbuffered (`FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH`) 16 MiB file write `14.42 MB/s` (`1109.24 ms`, vs `3.37 MB/s` PIO `WriteThrough` 8 MiB) and unbuffered 16 MiB read `20.02 MB/s` (`799.40 ms`), `sha_match=True`. Telemetry: `REV=0x00360001`, `DMA=1`, `DYN=1`, `HS=1`, `ADMA=129`, `MAPPED=129`, `MAX_PAGES=88`, `DESC=42`, `ERR_CNT=0`, `LAST_ERR=0x00000000`, `FAIL=0`, `ADMA_ERR=0x00`. Physical eject/reinsert hotplug re-verification under `Mode=3` is pending (previously passed on `0.53.0.0` PIO with `CARD_ISR=2`).
- Wi-Fi: `AppleBcmWifi` **0.151.0.2** connected over WPA2/WPA3. Releases `IoctlMutex` when abandoning an IOCTL on D0Exit (fixing `BugCheck 0x00000001 APC_INDEX_MISMATCH` at `Wdf01000.sys+0x1b3c0`), and keeps the poll timer alive on display-off for polled `BCM4387` to prevent `0xC0000001` / Event ID 5002 disconnect loops.
- Bluetooth: `BCM4387` driver **0.36.0.0** with DART client support.
- Audio: `AppleMcaAudio` **0.4.8.0** (`oem42.inf`), supporting both the 6-speaker array and the 3.5 mm headphone jack (`CS42L84` on `i2c2 @ 0x4B`, Cluster 2 `TXA` / ADMAC ch 8, `ACXJACK` auto-detection `JackPlugStatus=0x0F`, `JackHeadsetType=1`, hardware volume/mute).
  - Speakers run an in-kernel 48 kHz fixed-point 2-way crossover (45 Hz BW4 subsonic HPF + 1 kHz LR4 split), up-to-63-tap Q1.31 FIR, peak/excursion limiters, and `TAS2764` `TDM_CFG4=0x12` (`SenseUseRxb=0`, `SeenLiveMask=0x3F`).
  - With `SpeakerGuardJ316s` (`speakerguardd-j316s.exe`, default `-6.0 dB`, `DvcFloorRaw=12`, 250 ms lease renewed every 100 ms): at 150 Hz woofers measured `1288..1303 mV / 567..583 mW` vs tweeters `7..8 mV / 1 mW`; at 3 kHz woofers measured `14..15 mV / 0 mW` vs tweeters `1253..1254 mV / 526..534 mW`; `Fault=0x00`, `Tripped=0`, `Underruns=0`. Stopping the service snaps the floor back to `-20.0 dB` (`DvcFloorRaw=40`) within 500 ms.
- Built-in microphone: `AppleAopAudio` **0.1.357.174** (`oem60.inf`, `ACPI\NTAS0081\0`) captures the 3-channel 48 kHz float32 PDM array. Reads J316s PDM/decimator parameters and ADMAC SID 7 from the Aura EL2 ADT (`0x5300000000`), sets `dart-aop` SID 7 `TCR=0x1080` (`TRANSLATE_ENABLE | BYPASS_DAPF`) to bypass the uninitialized DAPF at `0x29380C000`, and applies pure-integer `+30.1 dB` makeup gain (`MicGainShift=5`, `clip=0`).
  - Capture MFX APO (`AppleAopMicApo.dll` v7, `oem47.inf`, COM aggregation) runs 3-mic adaptive MVDR beamforming, modulation-gated MMSE-LSA noise suppression, speech-gated AGC, and a soft limiter, controlled via `mic-dsp-ctl.exe` (`status` / `set-mode` / `record` / `monitor`). Quiet-room over-the-air 48 kHz WAV measurements: `steady_fan` `+17.91 dB` (`balanced`, `1.25 s` conv80, flux `6.03 dB/fr`) / `+22.99 dB` (`strong`, `1.50 s`), `speech_in_fan` SNR gain `+18.55` / `+22.80 dB` (pause attenuation `+16.13` / `+20.44 dB`), `clean_speech` 5 s drift `+0.37` / `+0.16 dB` and onset `+0.44` / `+1.18 dB`, `clicks_speech` peak `0.245` (`nan=0`, `ALL_NON_OK_PRESENT=NONE`).
- CPU frequency, sensors, fans, power, and sleep: `AppleCpuFreqPep` reads T6000 die and 4 skin SMC keys (`die=59.7C skin=31.0C`, `2064/3228/3228 MHz`, `throttles=0`, `fail=0`) and caps both `PCPU0` and `PCPU1` in LPM (`EntryPhase=7`, `LowPowerCeilingMhz=2676`, `LowPowerCappedDomainMask=6`, `EffectivePowerModeReg=1` via `PoRegisterForEffectivePowerModeNotifications`): Best Power Efficiency (`{961cc777-...}`) flipped `EPM=2->1`, `SrcMask=0->8`, `Active=0->1`, `Toggles=0->1`, `CapMhz=3228->2676`, `PkgMw=5009`; Balanced restored `EPM=2`, `SrcMask=0`, `Active=0`, `Toggles=2`, `CapMhz=3228`, `PkgMw=4524`; Best Performance (`{ded574b5-...}`) reported `EPM=4`, `Active=0`, `CapMhz=3228`, `PkgMw=4832`. `AppleSmcSensors` **1.0.8.0** (`oem70.inf`) decodes 8-byte `ioft` keys, J316s GPU temps, and live fan telemetry via `IOCTL_APPLE_SMC_SENSORS_GET_FANS` (`0x81556004`); `AppleSmcGpio` **0.7.9.0** (`oem71.inf`) writes `F<n>Md=1` directly when `mode==3` and `Ftst` is absent, verified with [tools/smc-fan-ctl.c](tools/smc-fan-ctl.c) (`set 0/1 2500` -> `Fan 0 2530 RPM`, `Fan 1 875 RPM`, `GET_FANS` matching, `auto 0/1` -> `0 RPM Mode=0`). `AppleAopSensors` **1.0.357.232** (`oem50.inf`, `ROOT\SYSTEM\0002`) reports hinge `86.00°`, accel, gyro, quaternion, and with macOS-extracted `aop-als-cal.bin` (`193` B, stored outside the repo) reports `cal=0x7` and `Redbird` `lux=23.94`, `cct=5560.38 K`, `temp=25.62 C` (`n=5482`). `AuroraAutoLight` (`tools/aurora-auto-light/`, `Automatic` Windows service) drives `\\.\LCD` (`42%`) and `AppleKbdBacklight` (`0/255`) from `Redbird` ALS and hinge angle, surviving cold reboot. `AppleSepAttest` 1.0.0.0 and `ApplePmp` 1.0.9.0 load cleanly (`ALL_NON_OK_PRESENT=NONE`). `_LPI` deep idle (`T600XFamilyPkg/AcpiTables/Cpus.asl` FFixedHW PSCI 1.1 `WFI` + `CorePowerDown`) is active: all 10 cores report `IdleStateCount=2`, `IdleImplementation=3`, 2 s sample `_Total C1 d=4199`, `C2 d=10192`, ~98% idle time in `C2`. With `winsleep=1` in Stage 2, `ACPI\PNP0D80\1` loads, `powercfg /a` reports Standby (S0 Low Power Idle) Network Connected, and sleep/wake resumes.
- Keyboard backlight and battery: `AppleKbdBacklight` (`DefaultBrightness=160`, `IdleOffSeconds=0`); `AppleSmcBattery` **0.5.3.0** (`oem69.inf`) reads optional `BRSC` so reported `Win32_Battery` percentage matches macOS (`99%`, `B0DC=8694 mAh`, `B0FC=8743 mAh`, `B0RM=8707 mAh`).
- Touch ID: `AppleMesaBio` **0.2.0.5** (`oem36.inf`) paired with `aura` (`WINDOWS_TOUCHID=1`) and `mu` (`NTASI_ENABLE_TOUCHID=1`). Verified Windows Hello enrollment, first-try unlock, 3 consecutive wrong-finger rejections (`1.64 s` across 3 taps; intervals `1.26 s`, `0.38 s`) followed by enrolled-finger unlock (`+1.18 s`), and cold-reboot persistence (`DiagKsStep=69`, `DiagEnrolledCount=1`, `DiagXartRefusals=0`); state lives under `C:\Windows\ServiceState\AppleMesaBio\`. macOS boot and Touch ID remained intact afterward.
- Neural Engine (H13 inference verified): `AppleAne` **0.2.10.0** (`oem81.inf`, `ROOT\COMPUTEACCELERATOR\0000`, `DXCORE_NPU_COUNT=1`, `shared_mb=6453`) brings up T6000 H13 ANE via direct MMIO from the 608 KiB Aura EL2 ADT: PMGR power domains `HwPmgrSys=HwPmgrCpu=HwPmgrSub=0x3ff`, 6 populated sub-domain registers at `0x28e08c000` (`+0x30` unpopulated on T6000), 12 static tunables, `VERS=0x000d504a` (`872522`), 3x `dart,t6000` 2-level translation across SID `0..15` with 42-bit `DartPaLimit` (`ver=[0x600,0x600,0x600]`, `err=[0x0,0x0,0x0]`), and a `1 MiB` (`64 x 16 KiB`) internal workspace at `0x7f100000` inside `root[0x3F]` (`[0x7e000000, 0x80000000)`). Execution polls `EVT1`/`EVT2` at 20 us intervals with early DART-fault exit and a `__dsb` before output copy. Live `ane-test.exe --h13-hwx` (fixtures compiled on macOS, kept outside the repo) passed default cold cycle (`cold_boots=1->2`), `h13-add2` (`7/7`, `host_us=27..57 us`, `CRC32=0xfb36a563`, `oracle_mismatch=0`, `dart_err=[0x0,0x0,0x0]`, `cold_boots=2->3`), and `h13-conv1x1` (`7/7`, `host_us=29..58 us`, `CRC32=0x3055f17f`, `oracle_mismatch=0`, `dart_err=[0x0,0x0,0x0]`, `cold_boots=3->4`).
- Camera (FaceTime HD 1080p): `AppleIsp` **0.3.22.0** (`oem88.inf`, `ROOT\CAMERA\0000`, `ROOT\AURORA_ISP`) brings up T6000 ISP11 (`ISP_VER=0xb3091`, `platform_id=3`) + Sony IMX558 (`0x0558`, 6 presets, `24 MHz`) without Mu changes using 2-level `dart,t6000`, 24-byte `filter-data-instance-0` T8020 DAPF (`DAPF0 c0=0x11`), `pmgr_east` (`0x28e580000`, 9 sub-domains), `MBOX_IRQ_ENABLE` at `+0x04`, `scl1=false` CISP (`RenderedPoolType=0x1`, `meta_size=0x4640`), 8 output frame buffers, 1 MiB chunked DMA alloc, `SHAREDMALLOC` `CACHED` reuse (`SM_CACHE`/`SM_HIT`), `8000 ms` `CH_START` timeout, and full-range BT.709 NV12-to-BGRA32 conversion. With macOS-extracted `isp_1921_01XX.dat` (`44352` B, stored outside the repo, `calib=1`), live MediaFoundation `mf-cam-test.exe` passed `RGB32 1280x720` (`10/10`, `RGB_mean=(100.8,99.2,94.1)`, `clip>=253=0.02%` down from `2.19%`), `RGB32 1920x1080` (`10/10`, `clip>=253=0.02%`), and `NV12 1280x720` (`10/10`, `Y mean=99.5`, `clip>=253=0.00%`). Live `isp-capture.exe` passed `1280x720` 4 cycles (`45/45`) and `1920x1080` 2 cycles (`25/25`): `SM_HIT` `119` times, `CH_START` `348.5..353.9 ms`, `ProcessDeferRawBufAllocation` `30.0..30.5 ms`, `cmdto=0`, `unmatch=0`, `sub=436 ret=436`.
- Video decode (`AppleAvd`): non-PnP kernel service `AppleAvd` (`Running/Automatic`) runs open-source MIT `avd-fw-v3-t0` (`aurora-silicon/avd-fw@47902511aa2f1e97ae0f9daaaf8f7a83ca30a094`, `65536` B) on T6000 (`hw=0x30001`, `caps=0x7`, `quirks=0x3`, `qfw=1`, `fifos=15`, `multi_vp=1`, `vp_pool=[0xf,0xf0,0x100,0x0]`, `dart=v0x100` `va=36/pa=42/pg=16384`). Live `avd-test.exe` passed `DMA_BUF_16M`, 8x + post-reset H.264 `128x128` NV12 decodes (`151..153 us`, `vp=4..7`, `dart_err=0x0`, `y_diff=0`, `uv_diff=0`, WDDM Node 1 `brackets=9/9`, `1.297 ms`), and reload 4x + post-reset (`151..155 us`, `brackets=5/5`, `0.758 ms`).
- Video encode (`AppleAve`): non-PnP kernel service `AppleAve` (`Running/Automatic`) runs T6000 preloaded `AppleAVE2FW-6070.11.1` (`22G74`, masked CRC `0x460c7a7c`, SHA `c86a10b71`, `layout=4`, `dart,t6000` SID 0, T8020 DAPF re-programmed on cold reset). Live `ave-test.exe` passed 7/7 (`360` frames, `errs=0`, `dart_err=0x0`, WDDM Node 2 `Video Encode` `brackets=60/60`): H.264 CQ 720p `86.3 hw_fps` / `69.6 wall_fps`, H.264 VBR 720p 4M `83.5` / `69.7`, HEVC CQ 720p `77.5` / `64.5`, HEVC VBR 720p 4M `35.6` / `33.4`, H.264 VBR 1080p 8M `42.6` / `35.2`, HEVC VBR 1080p 8M `28.9` / `25.7`, and `--reset`. `AuroraVideoEncMft.dll` registered for H.264 and HEVC (`mft-encode-test.exe`: H.264 720p `30/30` at `65.5 fps`, `431668` B, Node 2 `355.487 ms`; HEVC 720p `30/30` at `32.1 fps`, `291639` B, Node 2 `842.002 ms`; `bad_annexb=0`). macOS VideoToolbox software decode passed `60/60` frames on all 4 720p bitstreams (`0` errors, `1280x720`, no U/V swap): Y PSNR avg `43.05 dB` (H.264 CQ), `38.62 dB` (H.264 VBR), `43.81 dB` (HEVC CQ), `40.88 dB` (HEVC VBR). Live `mft-camera-mp4-test.exe` (`Apple FaceTime Camera` -> `MFTEnumEx(MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER)` -> `AuroraVideoEncMft.dll` -> Windows `IMFSinkWriter` MP4 passthrough) passed H.264 (`seq_hdr=22`, `60` frames, `919942` B, `ave_delta=61`, `dart_err=0x0`, `3866.19 ms`) and HEVC (`seq_hdr=75`, `60` frames, `556938` B, `ave_delta=61`, `dart_err=0x0`, `4009.40 ms`); macOS `AVFoundation` decoded both (`avc1`/`hvc1`, `1280x720 @ 30 fps`, `2.000 s`, `playable=true`). `obs-aurora-ave.dll` (ARM64, 7 COFF exports) built cleanly and staged at `C:\Program Files\Aurora\obs-aurora-ave.dll`.
- Notch helper: [NotchGuard.cs](tools/NotchGuard.cs) manages work-area / fullscreen margins around the display notch.
- NVRAM / boot switcher: `AppleNvram` **0.2.0.0** (`oem86.inf`, `ROOT\AURORA_NVRAM`) reads and writes inactive 64 KiB banks on T6000 SPI1 NOR (`c2 25 37` Macronix `MX25U6435F`, 8 MiB, GPIO0 pin 33 CS#, `0x700000`..`0x800000`, `16` v3 banks; v1/v2 also supported) without Aura/Mu changes. Zero-CRT CLI `aurora-bless.exe` (installed at `C:\Program Files\Aurora\aurora-bless.exe`) backs up full 1 MiB NVRAM to ACL-restricted `C:\ProgramData\Aurora\AppleNvram\` (`SYSTEM`/`Administrators` only) before every write. Live zero-reboot round-trip passed (`ActiveBank 0->1->2`, `gen 2437->2438->2439`, `SectorsErased=16`, `PagesProgrammed=26`, `Verified=1`, `Valid=16/16`, `Invalid=0`, `BOOT_VOLUME_MATCH=YES`, `ALL_NON_OK_PRESENT=NONE`). One-shot reboot via **aurora-bless.exe reboot-macos** (`WriteBank=3`, `gen=2440`, `ReadbackCrc32=0x2347f0d0`) booted directly into `macOS 26.6.2` (`25G83`); `nvram` confirmed iBoot cleared `alt-boot-volume` while `boot-volume` stayed on Partition 3 (`CC6B3A0E-...:66614A86-...`).

## Work in progress / unverified

- External DisplayPort (`AppleDisplayExt` **0.1.30.0**, `AppleDisplayExtIdd` **0.1.25.0**, `AppleTypeC` **0.4.0.6**, `AppleDcp` service parser): drivers load `OK` and the monitor backlight powers on, but scanout image does not display yet.
- USB4 / Thunderbolt (`AppleUsb4` **1.1.4.4**): loads `OK` on `ROOT\SYSTEM\0003`; no physical USB4/Thunderbolt device has been tested.
- [tools/j316s-installer/](tools/j316s-installer/): manifest updated (`AppleAne` `0.2.10.0`, `AppleIsp` `0.3.22.0`, `AppleAvd`/`AppleAve` kernel services, `AuroraVideoEncMft.dll`, `obs-aurora-ave.dll`, `aurora-auto-light.exe`, `SenseUseRxb`, `MicGainShift` optional default, `stage2_flags`, `expected_versions`, optional calibration checks), `24/24` unit tests, and stdin-piped CIM/service/MFT `audit-windows --ssh` passing against `mbp-win` (`15` expected drivers, `2` kernel services, `1` MFT checked, `0` warnings); end-to-end fresh disk install path is not yet tested.

## Build switches, safety defaults, and host tests

Checked-in `Glass/` speaker source stays fail-closed so accidental builds cannot emit unguarded audio:

- `AppleSpeakerSafetyCore.h`: `NTASI_SPKSAFE_OUTPUT_AUTHORISED` defaults to `0`, `NTASI_SPKSAFE_SGV2_UNLOCK_ALLOWED` defaults to `0` (hard floor `-3.0 dB` / `DVC=6` even when enabled)
- `AppleMcaRenderCore.h`: `NTASI_MCA_RENDER_PHASE` defaults to `NTASI_MCA_RENDER_PHASE_DRY_RUN` (`1`)
- `AppleMcaAudio.inx`: `AllowSpeakerRender=0`, `SpeakerAudible=0`, `SpeakerguardRequired=1`

The tested **0.4.8.0** protected-SGV2 binary uses `-DNTASI_SPKSAFE_OUTPUT_AUTHORISED=1 -DNTASI_SPKSAFE_SGV2_UNLOCK_ALLOWED=1 -DNTASI_MCA_RENDER_PHASE=NTASI_MCA_RENDER_PHASE_AUDIBLE`, `SpeakerGuardJ316s` running as a Windows service, and these `DWORD` values under `HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\NTAS0080\0\Device Parameters`:

- `AllowSpeakerRender=1`
- `SpeakerAudible=1`
- `SenseUseRxb=0` (`0`=Cl0 RXA, `1`=Cl0 RXB, `2`=Cl1 RXB clock consumer)

For `AppleSdHost` on J316s, set `NtasiSdHostDartMode=3` (`DWORD`) under `HKLM\SYSTEM\CurrentControlSet\Services\AppleSdHost\Parameters` to enable 50 MHz ADMA2 via dynamic T6000 `dart-apcie1` page tables (`2` remains available as a 50 MHz PIO fallback).

For `AppleAopAudio` on T6000, optional `DWORD` `MicGainShift` (`0..6`, default `5` = `+30.1 dB`) under `HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\NTAS0081\0\Device Parameters` adjusts digital preamp gain in 6.02 dB steps. Switch the 3-mic APO mode at runtime with **mic-dsp-ctl.exe set-mode <balanced|strong|beamform|off>** (default `balanced`).

Touch ID switches default to off and must be paired across `aura/` and `mu/`:

- `aura/`: pass `WINDOWS_TOUCHID=1` (or `--touchid` to [tools/build-and-deploy-stage2.sh](tools/build-and-deploy-stage2.sh)).
- `mu/`: set `NTASI_ENABLE_TOUCHID=1` when building the `MacBookPro16Late2021Pkg` firmware.
- Do not delete `C:\Windows\ServiceState\AppleMesaBio\` on Windows; it stores the keybag and the original `xart-previous.bin` backup.

Host tests run from the monorepo root:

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
sh Glass/drivers/AppleIsp/tests/run-host-tests.sh
sh Glass/drivers/AppleAne/tests/run-host-tests.sh
sh Glass/drivers/AppleNvram/tests/run-host-tests.sh
sh tools/aurora-auto-light/run-host-tests.sh
python3 -m unittest discover -s tools/j316s-installer -v
cc -std=c11 -Wall -Wextra -Werror -IGlass/common/adt Glass/tests/AppleAdtCoreTests.c -o /tmp/adt_tests && /tmp/adt_tests && rm -f /tmp/adt_tests
```

## Limitations

- `GL9755` SDXC **0.54.0.1** (`NtasiSdHostDartMode=3`) ADMA2 read/write is verified; physical eject/reinsert hotplug re-verification under `Mode=3` is pending.
- Modern Standby (`winsleep=1`) wakes cleanly; `AppleAgxWddm` **0.1.960.10** adds deferred D0 wake unblank and 250 ms cursor holdoff (cold-boot verified; live sleep/wake visual and telemetry check pending).
- Touch ID SPI sensor bring-up failed once after a 10-second hard power-off (`DiagSensorRc=-8`); a normal reboot recovered it with enrolled templates intact.
- One `BugCheck 0x00000119` (`VIDEO_SCHEDULER_INTERNAL_ERROR`, `0x2`, `0xC000000D`) was observed earlier in `AppleAgxWddm` **0.1.960.6** and is not yet diagnosed.
- `AppleAgxWddm` **0.1.960.9** fixes the T6000 G13S `misc=0x2` `PARTIAL`/`STALE_ALIAS` failures via `aura`'s `HV_GPU_TLBI_CTL_MAGIC` HVC; older `stage2.bin` images without this HVC fall back to EL1 `TLBI` and keep those failures.
- `ADRT` v5 brightness telemetry keeps `pending=1` and stale `apply_count` after an async `A408` call until the next Present runs.
- `AppleAopSensors` `Redbird` ALS requires per-machine `aop-als-cal.bin` extracted from macOS `ioreg` (kept outside the repo; live-verified `cal=0x7`, `lux=23.94`, `cct=5560.38 K`).
- `AppleCpuFreqPep` enters LPM (`LowPowerActive=1`, `CapMhz=2676`) via Windows 11 Best Power Efficiency overlay (`PoRegisterForEffectivePowerModeNotifications`, `EPM=1`) and `GUID_MAX_POWER_SAVINGS` schemes; flipping `GUID_ENERGY_SAVER_POLICY=1` alone on AC stays `EPM=2`, `Active=0`.
- `AppleAopAudio` hot-reinstall while AOP is already running (`CPU_RUN=1`) leaves the capture endpoint inactive (`State=4`) or wedges the A2I mailbox FIFO (`0x00811901`); a cold reboot is required after updating `AppleAopAudio.sys` (`AppleAopMicApo.dll` updates can be staged without reboot via `pnputil /add-driver` and restarting `Audiosrv`).
- USB-C 3.x SuperSpeed peripherals have not yet been physically tested on Ports 0/1 (only USB-C 2.0 hot-plug on Port 1 and the `057e:2003` dock on Port 2).
- `AppleIsp` calibration requires per-machine `isp_1921_01XX.dat` extracted from macOS (kept outside the repo). Switching to full-range BT.709 in **0.3.22.0** reduced `clip>=253` to `0.02%` (replacing earlier **0.3.20.0** limited-range BT.601 highlights/lifted blacks).
- Plain `IMFSinkWriter` auto-selection (`MFT_ENUM_FLAG_ALL | MFT_ENUM_FLAG_SORTANDFILTER`) still ranks inbox software encoders (`H264 Encoder MFT`, `HEVCVideoExtensionEncoder`) ahead of test-signed `AuroraVideoEncMft.dll` even with `Merit=8`; callers using `MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER` select `AuroraVideoEncMft.dll` at index `0`.
- External DisplayPort only powers the panel backlight without scanout; USB4 and the CLI installer are unverified on hardware.
- Requires `bcdedit /set testsigning on` and self-signed driver catalogs (anti-cheat and some DRM reject test signing).
- `aura/` Stage 2 builds use `FILE_LIMIT=0x200000` (above the default `0x120000` assert).

## Credits

- `aurora-silicon` (`https://github.com/aurora-silicon`): upstream `Glass`, `aura`, and `mu` codebases.
- `Asahi Linux` (`https://asahilinux.org`): Apple Silicon hardware documentation and register/subsystem references (`T6000` / `J316s` DART, MCA/TAS2764, SEP/Mesa).

## License

MIT for root-level files in this repository; see [LICENSE](LICENSE). Subdirectories keep their upstream licenses (`Glass/`: MIT/SPDX, `aura/`: GPL-2.0-only, `mu/`: BSD-2-Clause-Patent / file headers).
