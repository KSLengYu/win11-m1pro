# Aurora-J316s

[English](README.md) | [简体中文](README.zh-CN.md)

Bring-up notes, ACPI tables, standalone helper scripts, and pinned fork references for running bare-metal Windows 11 Pro ARM64 on MacBook Pro 16-inch M1 Pro (`MacBookPro18,1` / `J316s` / `T6000`). For developers working on `J316s` or nearby `T6000` hardware.

This repo holds source, scripts, and docs only. No prebuilt `.sys`, `.exe`, `.fd`, `.bin`, `.wim`, or signing certificates are included.

Porting, debugging, and scripts in this suite were developed with AI assistance (`Assisted-by: LLM (Antigravity)`).

## Target hardware

- Machine: `MacBookPro18,1`, board `J316s`, SoC `T6000` (10-core, `G13S`), 16 GiB RAM
- Panel: `3456x2234 @ 120 Hz`
- Wireless: `BCM4387` Wi-Fi (`14e4:4433`) and Bluetooth (`14e4:5f71`)
- Audio: `MCA0` (`ACPI\NTAS0080`), 6x `TAS2764` (`SN012776`) speakers, `CS42L84` jack codec
- Tested OS: Windows 11 Pro ARM64 (`26300.9457`, zh-CN), `testsigning = Yes`

## Repositories

All changes live on `j316s-bringup` branches across three forks of `aurora-silicon`:

| Repo | Branch | Base | Head | Summary |
| --- | --- | --- | --- | --- |
| [KSLengYu/Glass](https://github.com/KSLengYu/Glass) | `j316s-bringup` | `a5461e1` | `6e71f48` | `AppleDisplay` (`Glass#117`), `AppleBcmWifi` (`Glass#77`), `AppleBcmBluetooth` `0.36.0.0`, `AppleMcaAudio` `0.4.6.4`, Triton UMD fixes, `AppleSpi3Diag` 8-report drain, `targets/j316s/` |
| [KSLengYu/aura](https://github.com/KSLengYu/aura) | `j316s-bringup` | `533c66e` | `f1fb721` | `aura#965`/`#966`/`#777`, standalone `winmu` full RW RAM map, `AGBP`+`AGG1` GPU handoff, `BCM4387` PCIe + `NWH2` v2 DART + `USB-DRD2` prep, 60 fps shadow tick |
| [KSLengYu/mu](https://github.com/KSLengYu/mu) | `j316s-bringup` | `9b0a3b7` | `5252358` | `mu#52`/`#53`, `j316s-full-audio` profile publishing `MCA0` (`NTAS0080`) 9 exclusive MMIO windows |

`aurora-installer` was used unmodified at upstream `c6cfa52`.

## Verified status

- Boot: standalone ESP Stage 2 via `aura` + `mu` (`j316s-full-audio`), no second Mac needed after initial setup.
- Display and GPU: `AppleAgxWddm` + `AppleDisplay` at `3456x2234 @ 120 Hz` with `AgxwFirstDrawAll=0`. Triton UMD changes preserve sub-rect `DiscardView1`, fix multi-surface `Present1` indexing, and re-wrap local allocations.
- Storage, USB, input: NVMe, `XHC2`, SPI3 keyboard and trackpad (`APPLE_SPI_MAX_REPORTS_PER_INTERRUPT=8`).
- Wi-Fi: `BCM4387` driver **0.151.0.0** connected over WPA2/WPA3.
- Bluetooth: `BCM4387` driver **0.36.0.0** with DART client support.
- Speakers: `AppleMcaAudio` **0.4.6.4** (`oem25.inf`), 6-speaker array audible and clamped at `-20.0 dB` (`DVC>=40`, `Gain<=15`, 800 Hz tweeter HPF). Changing `TAS2764` `TDM_CFG4` (`0x0D`) from `0x00` to `0x12` (`TX_FILL_HIZ | TX_OFFSET_1 | TX_RISING`) stopped shared-`SDOUT` bus contention between the 3 amps per wire.
  - Measured on `SenseUseRxb=0` (`Cl0 RXA`): `SeenLiveMask=0x3F`, `SenseProven=1`, stereo 1 kHz `V=361..527 mV`, `I=103..141 mA`, `Pwr=45..91 mW`, `SenseNZ=49152/49152`, `SensePeak=1955`, `Fault=0x00`, `TripMask=0x00000000`, `Underruns=0`, `AuthDenied=0`.
  - Post-stop +300 ms: `Active=0`, `HwDvc[0..5]=200`, `Pwr=[81,81,81,81,81,81]`.
- Notch helper: [NotchGuard.cs](tools/NotchGuard.cs) manages work-area / fullscreen margins around the display notch.

## AppleMcaAudio safety defaults and Phase 2 build

Checked-in `Glass` source stays fail-closed so accidental builds cannot emit unguarded audio:

- `AppleSpeakerSafetyCore.h`: `NTASI_SPKSAFE_OUTPUT_AUTHORISED` defaults to `0`
- `AppleMcaRenderCore.h`: `NTASI_MCA_RENDER_PHASE` defaults to `NTASI_MCA_RENDER_PHASE_DRY_RUN` (`1`)
- `AppleMcaAudio.inx`: `AllowSpeakerRender=0`, `SpeakerAudible=0`

Host tests pass on the committed tree:

```sh
sh Glass/drivers/AppleMcaAudio/tests/run-host-tests.sh
sh Glass/drivers/AppleBcmBluetooth/tests/run-host-tests.sh
sh Glass/drivers/AppleBcmCommon/tests/run-host-tests.sh
```

The tested `0.4.6.4` Phase 2 binary was built with `-DNTASI_SPKSAFE_OUTPUT_AUTHORISED=1 -DNTASI_MCA_RENDER_PHASE=NTASI_MCA_RENDER_PHASE_AUDIBLE` and deployed with these `DWORD` values under `HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\NTAS0080\0\Device Parameters`:

- `AllowSpeakerRender=1`
- `SpeakerAudible=1`
- `SenseUseRxb=0` (`0`=Cl0 RXA, `1`=Cl0 RXB, `2`=Cl1 RXB clock consumer)

Do not raise the `-20.0 dB` clamp (`DVC>=40`, `Gain<=15`) yet. `AppleMcaRenderCore.c` feeds wideband stereo without a software 2-way crossover, FIR voicing, or `speakerguardd` v2 excursion limiter.

## Repository layout

- [acpi/J316MCA.asl](acpi/J316MCA.asl): standalone `MCA0` (`NTAS0080`) SSDT source matching the 9 MMIO windows in `NtasiMediaJ316s.h`.
- [tools/mca/mca-probe-j316s.c](tools/mca/mca-probe-j316s.c): read-only `IOCTL` probe for `AppleMcaAudio`.
- [tools/mca/mca-dryrun-snapshot.c](tools/mca/mca-dryrun-snapshot.c): Phase 1 dry-run snapshot reader.
- [tools/mca/mca-phase2-listen.c](tools/mca/mca-phase2-listen.c): Phase 2 sweep tool (left 880 Hz, right 1175 Hz, stereo 1 kHz; compile with `aarch64-w64-mingw32-gcc -O2 -municode`).
- [tools/NotchGuard.cs](tools/NotchGuard.cs): notch safe-area utility source.
- [tools/build-and-deploy-stage2.sh](tools/build-and-deploy-stage2.sh): builds `aura` ESP Stage 2 and optionally pushes `stage2.bin` via SSH (`AURORA_TOOLS`, `ESP_PARTUUID`, `SSH_HOST`).
- [tools/win-ssh-bootstrap.py](tools/win-ssh-bootstrap.py): one-shot LAN HTTP helper to install Win32-OpenSSH ARM64 (`--host-ip`, `--zip`, `--pubkey` or `--pubkey-file`).
- [tools/fix-fonts.ps1](tools/fix-fonts.ps1), [tools/fix-notch-and-power.ps1](tools/fix-notch-and-power.ps1), [tools/tune-ui.ps1](tools/tune-ui.ps1): Windows desktop scripts.
- [docs/J316S_GAP_REPORT.md](docs/J316S_GAP_REPORT.md), [docs/J316S_OFFLINE_KIT.md](docs/J316S_OFFLINE_KIT.md): historical Dec 19-20 bring-up snapshots (Chinese).

## Limitations

- Speaker output is capped at `-20.0 dB` and quiet; software crossover, voicing, and `speakerguardd` v2 excursion limiting are not done.
- Sleep/wake is unreliable and can crash on resume.
- 3.5 mm jack (`CS42L84`), internal mic, camera (`ISP`), Touch ID, `ANE`, `AVD`/`AVE`, SD card reader (`GL9755`), and external DisplayPort Alt-Mode are untested or not working.
- Requires `bcdedit /set testsigning on` and self-signed driver catalogs (anti-cheat and some DRM reject test signing).
- `aura` Stage 2 builds use `FILE_LIMIT=0x200000` (above the default `0x120000` assert).

## Credits

- `aurora-silicon` (`https://github.com/aurora-silicon`)
- `Asahi Linux` (`https://asahilinux.org`)

## License

MIT for files in this repository; see [LICENSE](LICENSE). Upstream forks keep their own licenses (`Glass`: MIT/SPDX, `aura`: GPL-2.0-only, `mu`: BSD-2-Clause-Patent / file headers).
