# J316s target (MacBook Pro 16" M1 Pro, Late 2021)

`j316s` is the 16-inch MacBook Pro with Apple M1 Pro (`MacBookPro18,1`, `T6000`, `board_id 0x0a`, 10 cores: 2E + 8P, 16 GiB RAM, `3456x2234` 120 Hz 30-bpp ProMotion panel, `BCM4387` / `madagascar` Wi-Fi).

This directory is part of the local `j316s-bringup` offline kit and targets a **Legion 5 Pro 2025 (`16IAX10`, Intel x86_64 macOS 26.7.3 + Windows dual-boot)** host over a single passive USB data cable.

## Files

| Path | Purpose |
|---|---|
| `target.json` | Hardware profile and baseline driver list (`aurora.target.j316s.v1`; `auroradbg/target.py` requires `v2` after live USB alias sign-off) |
| `tools/host-16iax10-setup.sh` | Sets up `aura/.venv`, bootstraps `Glass/auroradbg` (skipping `native/vdm`), writes `~/.config/auroradbg/config.toml` template, checks USB/DFU |
| `tools/boot-j316s.sh` | Tethered USB-C boot runner generating a valid `aura.windows.boot.v1` profile (`usb: j316s-v1`, `framebuffer: bgra-shadow`, `mtp: disabled`, `cpufreq: disabled`, `tso: true`) |
| `tools/compose-winmu-stage2.py` | Composes standalone `winmu=` ESP Stage 2 image and optionally fills `aura-stage1.bin` via `aura/tools/fill_stage1_config.py` |
| `tools/build-mu-j316s-linux.sh` | Builds `MACBOOKPRO16LATE2021_EFI.fd` on Linux/WSL2 from the patched `mu` `j316s-bringup` branch |
| `tools/stage-j316s-windows.ps1` | Windows-side elevated script for Test Signing check, test cert import, `pnputil` install, `vendorfw` staging, and `BCM4387` manifest check |

## Notes

- Connect only **one** passive USB-C or USB-A-to-C data cable between the host and the M1 Pro's left-rear DFU port (closest to MagSafe 3). Power the M1 Pro over MagSafe 3 and avoid active Thunderbolt cables.
- `boot-j316s.sh` deliberately omits `unified_display` and `pcie` keys (`aura/proxyclient/aura/windows.py` rejects `"unified_display": "disabled"`).
- `abg vdm reboot` does not work on Hackintosh (`AppleHPMLib` absent); hold the M1 Pro power button if a guest hangs hard.
- BCM4387 Bluetooth (`14e4:5f71`) and internal speaker protected audio remain unfinished upstream; `Glass#114`, `#115`, `#116`, `#156` are archived under `dist/patches/reference/`.
