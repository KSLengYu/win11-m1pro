# win11-m1pro

[English](README.md) | [简体中文](README.zh-CN.md)

Single monorepo containing `Glass/`, `aura/`, `mu/`, ACPI tables, and helper scripts for running bare-metal Windows 11 Pro ARM64 on MacBook Pro 16-inch M1 Pro (`MacBookPro18,1` / `J316s` / `T6000`). For developers working on `J316s` or nearby `T6000` hardware.

Source, scripts, and docs only. No prebuilt `.sys`, `.exe`, `.fd`, `.wim`, signing certificates/keys, or Touch ID state files from `C:\Windows\ServiceState\AppleMesaBio\` are included.

## Target hardware

- Machine: `MacBookPro18,1`, board `J316s`, SoC `T6000` (10-core, `G13S`), 16 GiB RAM
- Panel: `3456x2234 @ 120 Hz`
- Wireless: `BCM4387` Wi-Fi (`14e4:4433`) and Bluetooth (`14e4:5f71`)
- Audio: `MCA0` (`ACPI\NTAS0080`), 6x `TAS2764` (`SN012776`) speakers, `CS42L84` jack codec
- Touch ID: `ACPI\NTAS00B0`, T6000 cold SEP / Sepos13 / Mesa R3 (`0x3352`)
- Tested OS: Windows 11 Pro ARM64 (`26300.9457`, zh-CN), `testsigning = Yes`

## Repository layout

- `Glass/` (base `aurora-silicon/Glass@a5461e1`): `AppleDisplay` (`Glass#117`), `AppleBcmWifi` 0.151.0.2, `AppleBcmBluetooth` 0.36.0.0, `AppleMcaAudio` 0.4.6.4, `AppleMesaBio` 0.2.0.5, Triton UMD fixes, `AppleSpi3Diag` 8-report drain, `targets/j316s/`.
- `aura/` (base `aurora-silicon/aura@533c66e`): `aura#965`/`#966`/`#777`, standalone `winmu` full non-TZ RAM RW map, `AGBP`+`AGG1` GPU handoff, `BCM4387` PCIe + `NWH2` v2 DART + `USB-DRD2` prep, 60 fps shadow tick, T6000/J316s Touch ID SEP handoff and `XARTWIN1` native write window (`WINDOWS_TOUCHID=1`).
- `mu/` (base `aurora-silicon/mu@9b0a3b7`): `mu#52`/`#53`, `j316s-full-audio` profile publishing `MCA0` (`NTAS0080`) 9 MMIO windows, gated `MESA` (`NTAS00B0`) ACPI table (`NTASI_ENABLE_TOUCHID`). Run **git submodule update --init** to fetch the 7 Microsoft Mu submodules under `mu/`.
- [acpi/J316MCA.asl](acpi/J316MCA.asl): standalone `MCA0` (`NTAS0080`) SSDT source matching the 9 MMIO windows in `NtasiMediaJ316s.h`.
- [tools/mca/mca-probe-j316s.c](tools/mca/mca-probe-j316s.c), [tools/mca/mca-dryrun-snapshot.c](tools/mca/mca-dryrun-snapshot.c), [tools/mca/mca-phase2-listen.c](tools/mca/mca-phase2-listen.c): read-only probe, dry-run snapshot, and Phase 2 sweep tools (left 880 Hz, right 1175 Hz, stereo 1 kHz; compile with `aarch64-w64-mingw32-gcc -O2 -municode`).
- [tools/NotchGuard.cs](tools/NotchGuard.cs): notch safe-area utility source.
- [tools/build-and-deploy-stage2.sh](tools/build-and-deploy-stage2.sh): builds `aura` ESP Stage 2 and optionally pushes `stage2.bin` via SSH (`AURORA_TOOLS`, `ESP_PARTUUID`, `SSH_HOST`, optional `--touchid` or `WINDOWS_TOUCHID=1`).
- [tools/win-ssh-bootstrap.py](tools/win-ssh-bootstrap.py): one-shot LAN HTTP helper to install Win32-OpenSSH ARM64 (`--host-ip`, `--zip`, `--pubkey` or `--pubkey-file`).
- [tools/fix-fonts.ps1](tools/fix-fonts.ps1): restores DPI-scaled `Microsoft YaHei UI` fonts (`AppliedDPI=192`, `H=-24`, `Q=5`), `EnableTransparency=1`, drop shadows, and ClearType.
- [tools/fix-notch-and-power.ps1](tools/fix-notch-and-power.ps1), [tools/tune-ui.ps1](tools/tune-ui.ps1): Windows desktop scripts.
- [docs/J316S_GAP_REPORT.md](docs/J316S_GAP_REPORT.md), [docs/J316S_OFFLINE_KIT.md](docs/J316S_OFFLINE_KIT.md): historical Dec 19-20 bring-up snapshots (Chinese).

`aurora-installer` was used unmodified at upstream `c6cfa52`.

## Verified status

- Boot: standalone ESP Stage 2 via `aura` + `mu` (`j316s-full-audio`), no second Mac needed after initial setup.
- Display and GPU: `AppleAgxWddm` + `AppleDisplay` at `3456x2234 @ 120 Hz` with `AgxwFirstDrawAll=0`. Triton UMD preserves sub-rect `DiscardView1`, fixes multi-surface `Present1` indexing, and re-wraps local allocations.
- Storage, USB, input: NVMe, `XHC2`, SPI3 keyboard and trackpad (`APPLE_SPI_MAX_REPORTS_PER_INTERRUPT=8`).
- Wi-Fi: `AppleBcmWifi` **0.151.0.2** connected over WPA2/WPA3. Releases `IoctlMutex` when abandoning an IOCTL on D0Exit (fixing `BugCheck 0x00000001 APC_INDEX_MISMATCH` at `Wdf01000.sys+0x1b3c0`), and keeps the poll timer alive on display-off for polled `BCM4387` to prevent `0xC0000001` / Event ID 5002 disconnect loops.
- Bluetooth: `BCM4387` driver **0.36.0.0** with DART client support.
- Speakers: `AppleMcaAudio` **0.4.6.4** (`oem25.inf`), 6-speaker array audible and clamped at `-20.0 dB` (`DVC>=40`, `Gain<=15`, 800 Hz tweeter HPF). Changing `TAS2764` `TDM_CFG4` (`0x0D`) from `0x00` to `0x12` (`TX_FILL_HIZ | TX_OFFSET_1 | TX_RISING`) stopped shared-`SDOUT` bus contention between the 3 amps per wire.
  - Measured on `SenseUseRxb=0` (`Cl0 RXA`): `SeenLiveMask=0x3F`, `SenseProven=1`, stereo 1 kHz `mean |V|=361..527 mV`, `mean |I|=103..141 mA`, `mean(v*i) Pwr=45..91 mW` (ratio ~1.22 from sine form factor `pi^2/8 * cos(phi)`), `SenseNZ=49152/49152`, `SensePeak=1955`, `Fault=0x00`, `TripMask=0x00000000`, `Underruns=0`, `AuthDenied=0`.
  - Post-stop +300 ms: `Active=0`, `HwDvc[0..5]=200`, `Pwr=[81,81,81,81,81,81]`.
- Power and keyboard backlight: `AppleKbdBacklight` lights up (`DefaultBrightness=160`, `IdleOffSeconds=0`); `AppleSmcBattery` loads and shows battery/charging state in the taskbar tray.
- Touch ID: `AppleMesaBio` **0.2.0.5** (`oem36.inf`) paired with `aura` (`WINDOWS_TOUCHID=1`) and `mu` (`NTASI_ENABLE_TOUCHID=1`). Verified Windows Hello enrollment, first-try unlock, 3 consecutive wrong-finger rejections (`1.64 s` across 3 taps; intervals `1.26 s`, `0.38 s`) followed by enrolled-finger unlock (`+1.18 s`), and cold-reboot persistence (`DiagKsStep=69`, `DiagEnrolledCount=1`, `DiagXartRefusals=0`); state lives under `C:\Windows\ServiceState\AppleMesaBio\`. macOS boot and Touch ID remained intact afterward.
- Notch helper: [NotchGuard.cs](tools/NotchGuard.cs) manages work-area / fullscreen margins around the display notch.

## Build switches, safety defaults, and host tests

Checked-in `Glass/` speaker source stays fail-closed so accidental builds cannot emit unguarded audio:

- `AppleSpeakerSafetyCore.h`: `NTASI_SPKSAFE_OUTPUT_AUTHORISED` defaults to `0`
- `AppleMcaRenderCore.h`: `NTASI_MCA_RENDER_PHASE` defaults to `NTASI_MCA_RENDER_PHASE_DRY_RUN` (`1`)
- `AppleMcaAudio.inx`: `AllowSpeakerRender=0`, `SpeakerAudible=0`

Do not raise the `-20.0 dB` clamp (`DVC>=40`, `Gain<=15`) yet. `AppleMcaRenderCore.c` feeds wideband stereo without a software 2-way crossover, FIR voicing, or `speakerguardd` v2 excursion limiter.

The tested **0.4.6.4** Phase 2 binary uses `-DNTASI_SPKSAFE_OUTPUT_AUTHORISED=1 -DNTASI_MCA_RENDER_PHASE=NTASI_MCA_RENDER_PHASE_AUDIBLE` and these `DWORD` values under `HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\NTAS0080\0\Device Parameters`:

- `AllowSpeakerRender=1`
- `SpeakerAudible=1`
- `SenseUseRxb=0` (`0`=Cl0 RXA, `1`=Cl0 RXB, `2`=Cl1 RXB clock consumer)

Touch ID switches default to off and must be paired across `aura/` and `mu/`:

- `aura/`: pass `WINDOWS_TOUCHID=1` (or `--touchid` to [tools/build-and-deploy-stage2.sh](tools/build-and-deploy-stage2.sh)).
- `mu/`: set `NTASI_ENABLE_TOUCHID=1` when building the `MacBookPro16Late2021Pkg` firmware.
- Do not delete `C:\Windows\ServiceState\AppleMesaBio\` on Windows; it stores the keybag and the original `xart-previous.bin` backup.

Host tests run from the monorepo root:

```sh
sh Glass/drivers/AppleMcaAudio/tests/run-host-tests.sh
sh Glass/drivers/AppleBcmBluetooth/tests/run-host-tests.sh
sh Glass/drivers/AppleBcmCommon/tests/run-host-tests.sh
sh Glass/drivers/AppleBcmWifi/tests/run-host-tests.sh
sh Glass/drivers/AppleMesaBio/tests/run-host-tests.sh
```

## Limitations

- Speaker output is capped at `-20.0 dB` and quiet; software crossover, voicing, and `speakerguardd` v2 excursion limiting are not done.
- One `BugCheck 0x00000119` (`VIDEO_SCHEDULER_INTERNAL_ERROR`, `0x2`, `0xC000000D`) was observed in `AppleAgxWddm` **0.1.960.6** and is not yet diagnosed.
- Sleep/wake is unreliable and can crash on resume.
- Display brightness control, battery percentage/discharge accuracy, and fan speed readout/control (`AppleSmcSensors`) are untested.
- 3.5 mm jack (`CS42L84`), internal mic, camera (`ISP`), `ANE`, `AVD`/`AVE`, SD card reader (`GL9755`), and external DisplayPort Alt-Mode are untested or not working.
- Requires `bcdedit /set testsigning on` and self-signed driver catalogs (anti-cheat and some DRM reject test signing).
- `aura/` Stage 2 builds use `FILE_LIMIT=0x200000` (above the default `0x120000` assert).

## Credits

- `aurora-silicon` (`https://github.com/aurora-silicon`): upstream `Glass`, `aura`, and `mu` codebases.
- `Asahi Linux` (`https://asahilinux.org`): Apple Silicon hardware documentation and register/subsystem references (`T6000` / `J316s` DART, MCA/TAS2764, SEP/Mesa).

## License

MIT for root-level files in this repository; see [LICENSE](LICENSE). Subdirectories keep their upstream licenses (`Glass/`: MIT/SPDX, `aura/`: GPL-2.0-only, `mu/`: BSD-2-Clause-Patent / file headers).
