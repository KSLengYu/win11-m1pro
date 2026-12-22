# Changelog

- 2026-12-19: Cloned `Glass` (`a5461e1`), `aura` (`533c66e`), `mu` (`9b0a3b7`), and `aurora-installer` (`c6cfa52`); ran `Glass` host tests (`43 run, 0 failed`) and wrote `J316S_GAP_REPORT.md`.
- 2026-12-20: Applied `mu#52`/`#53` (`448b110`), `aura#965`/`#966`/`#777` (`769b7bd`), `Glass#117` and rebased `Glass#77` (`174f842`); added `targets/j316s/` and WinPE zh-CN installer scripts (`c344a28`).
- 2026-12-21: Fixed `aura` standalone `winmu` Stage-2 boot on `J316s` (`f1fb721`): 42-bit ADT alias `0x5300000000`, PCIe `BCM4387` + `NWH2` v2 DART + `USB-DRD2` prep, `AGBP`+`AGG1` GPU handoff, full non-TZ RAM RW map, 60 fps shadow tick.
- 2026-12-21: Updated `AppleSpi3Diag` to drain up to 8 HID reports per interrupt pass, added `--full-audio` Mu build target, and updated `host-16iax10-setup.sh` for uv `python3` (`1ba4ef5`).
- 2026-12-21: Patched Triton UMD (`e95ec60`): preserve sub-rect `DiscardView1`, fix multi-surface `Present1` index, re-wrap local allocations.
- 2026-12-21: Added `BCM4387` Bluetooth `0.36.0.0` + DART client changes (`ad9889c`) and macOS build flags.
- 2026-12-21: Added `mu` `j316s-full-audio` profile and `NtasiMediaJ316s.h` (`5252358`) publishing 9 exclusive `MCA0` (`NTAS0080`) MMIO windows; added `acpi/J316MCA.asl`.
- 2026-12-22: Added `AppleMcaAudio` `0.4.6.4` `J316s` 6x `TAS2764` profile, T6000 2-bank DART, 3-mode `SenseMode`, and `TDM_CFG4=0x12` (`TX_FILL_HIZ | TX_OFFSET_1 | TX_RISING`) (`6e71f48`).
- 2026-12-22: Verified `0.4.6.4` (`oem25.inf`) Phase 2 `-20.0 dB` clamped playback on `SenseUseRxb=0` (`Cl0 RXA`): `EXIT=0`, `SeenLiveMask=0x3F`, `SenseProven=1`, `V=361..527 mV`, `I=103..141 mA`, `Pwr=45..91 mW`, `SenseNZ=49152/49152`, `SensePeak=1955`, `Fault=0x00`, `TripMask=0x00000000`, `Underruns=0`, `AuthDenied=0`.
- 2026-12-22: Created `Aurora-J316s` umbrella repo with sanitized tools, docs, `acpi/J316MCA.asl`, and pinned fork references.
