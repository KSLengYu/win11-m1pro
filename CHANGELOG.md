# Changelog

- 2026-12-19: Cloned `Glass` (`a5461e1`), `aura` (`533c66e`), `mu` (`9b0a3b7`), and `aurora-installer` (`c6cfa52`); ran `Glass` host tests (`43 run, 0 failed`) and wrote `J316S_GAP_REPORT.md`.
- 2026-12-20: Applied `mu#52`/`#53`, `aura#965`/`#966`/`#777`, `Glass#117` and rebased `Glass#77`; added `targets/j316s/` and WinPE zh-CN installer scripts.
- 2026-12-21: Fixed `aura` standalone `winmu` Stage-2 boot on `J316s`: 42-bit ADT alias `0x5300000000`, PCIe `BCM4387` + `NWH2` v2 DART + `USB-DRD2` prep, `AGBP`+`AGG1` GPU handoff, full non-TZ RAM RW map, 60 fps shadow tick.
- 2026-12-21: Updated `AppleSpi3Diag` to drain up to 8 HID reports per interrupt pass, added `--full-audio` Mu build target, and updated `host-16iax10-setup.sh` for uv `python3`.
- 2026-12-21: Patched Triton UMD: preserve sub-rect `DiscardView1`, fix multi-surface `Present1` index, re-wrap local allocations.
- 2026-12-21: Added `BCM4387` Bluetooth **0.36.0.0** + DART client changes and macOS build flags.
- 2026-12-21: Added `mu` `j316s-full-audio` profile and `NtasiMediaJ316s.h` publishing 9 exclusive `MCA0` (`NTAS0080`) MMIO windows; added `acpi/J316MCA.asl`.
- 2026-12-22: Added `AppleMcaAudio` **0.4.6.4** `J316s` 6x `TAS2764` profile, T6000 2-bank DART, 3-mode `SenseMode`, and `TDM_CFG4=0x12` (`TX_FILL_HIZ | TX_OFFSET_1 | TX_RISING`).
- 2026-12-22: Verified **0.4.6.4** (`oem25.inf`) Phase 2 `-20.0 dB` clamped playback on `SenseUseRxb=0` (`Cl0 RXA`): `EXIT=0`, `SeenLiveMask=0x3F`, `SenseProven=1`, `mean |V|=361..527 mV`, `mean |I|=103..141 mA`, `mean(v*i) Pwr=45..91 mW`, `SenseNZ=49152/49152`, `SensePeak=1955`, `Fault=0x00`, `TripMask=0x00000000`, `Underruns=0`, `AuthDenied=0`.
- 2026-12-22: Created repository with sanitized tools, docs, and `acpi/J316MCA.asl`.
- 2026-12-22: Fixed `AppleBcmWifi` **0.151.0.1** to release `IoctlMutex` when abandoning an IOCTL on D0Exit (`BugCheck 0x00000001 APC_INDEX_MISMATCH` at `Wdf01000.sys+0x1b3c0`).
- 2026-12-22: Updated `AppleBcmWifi` **0.151.0.2** to keep poll timers alive on display-off for polled `BCM4387`, preventing `0xC0000001` / Event ID 5002 disconnect loops.
- 2026-12-22: Rewrote `tools/fix-fonts.ps1` to apply DPI-scaled `Microsoft YaHei UI` (`AppliedDPI=192`, `H=-24`, `Q=5`) and `EnableTransparency=1` via Session 1 `SPI_SETNONCLIENTMETRICS`.
- 2026-12-22: Brought up J316s/T6000 Touch ID across `aura` (`WINDOWS_TOUCHID=1` + `XARTWIN1` native write window), `mu` (gated `MESA` / `NTAS00B0` table), and `AppleMesaBio` 0.1.2.0 -> 0.2.0.5 (`oem36.inf`); verified Windows Hello enrollment, first-try unlock, 3 consecutive wrong-finger rejections (`1.64 s` across 3 taps; intervals `1.26 s`, `0.38 s`) followed by enrolled-finger unlock (`+1.18 s`), cold-boot persistence (`DiagKsStep=69`, `DiagEnrolledCount=1`, `DiagXartRefusals=0`), and intact macOS boot and Touch ID.
- 2026-12-22: Consolidated `Glass/`, `aura/`, and `mu/` into the single `win11-m1pro` monorepo with root `.gitmodules`.
