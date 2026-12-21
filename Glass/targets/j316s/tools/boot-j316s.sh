#!/bin/zsh
# SPDX-License-Identifier: MIT
# Host-side tethered USB-C DFU boot runner for J316s (MacBook Pro 16" M1 Pro / MacBookPro18,1 / T6000).
# Supports both Intel x86_64 Hackintosh (e.g. Legion 5 Pro 16IAX10, /usr/local) and Apple Silicon (/opt/homebrew).
set -euo pipefail

usage() {
    cat <<'EOF'
Usage: boot-j316s.sh [options]

Modes:
  --internal               Boot Mu UEFI into internal NVMe Windows installation (default)
  --winpe                  Boot Mu UEFI + appended WinPE RAMdisk at offset 0x1e00000

Options:
  --device DEV             Explicit Aura proxy USB CDC device (auto-detects /dev/cu.usbmodem*)
  --guest-serial DEV       Explicit secondary USB CDC device for serial=cdc
  --serial MODE            Serial mode: auto, cdc, capture, disabled (default: auto)
  --no-chainload           Skip chainloading aura-windows-tethered.macho (already resident)
  --no-usb                 Disable j316s-v1 non-proxy USB-C ADT passthrough
  --pcie                   Enable j316s-v1 PCIe handoff (BCM4387 Wi-Fi / GL9755 SD)
  --no-tso                 Disable hardware TSO flag in profile
  --no-reboot              Stay in Aura proxy on Windows reset/poweroff
  --validate-only          Generate and validate aura.windows.boot.v1 profile without hardware
  --kit-dir PATH           Aurora-M1Pro root (default: parent of Glass/)
  --mu-fd PATH             Path to MACBOOKPRO16LATE2021_EFI.fd
  --aura-macho PATH        Path to aura-windows-tethered.macho
  --winpe-img PATH         Path to winpe-appended.img (required for --winpe)
  --out PATH               Directory for retained boot logs
  -h, --help               Show this help
EOF
}

script_dir=${0:A:h}
target_dir=${script_dir:h}
glass_dir=${target_dir:h:h}
kit_dir=${glass_dir:h}

mode="internal"
device=""
guest_serial=""
serial_mode="auto"
do_chainload=1
enable_usb=1
enable_pcie=0
enable_tso=1
reboot_on_exit=1
validate_only=0
mu_fd=""
aura_win=""
winpe_img=""
out_dir=""

while (($# > 0)); do
    case "$1" in
        --internal)       mode="internal"; shift ;;
        --winpe)          mode="winpe"; shift ;;
        --device)         device=${2:?missing --device}; shift 2 ;;
        --guest-serial)   guest_serial=${2:?missing --guest-serial}; shift 2 ;;
        --serial)         serial_mode=${2:?missing --serial}; shift 2 ;;
        --no-chainload)   do_chainload=0; shift ;;
        --no-usb)         enable_usb=0; shift ;;
        --pcie)           enable_pcie=1; shift ;;
        --no-tso)         enable_tso=0; shift ;;
        --no-reboot)      reboot_on_exit=0; shift ;;
        --validate-only)  validate_only=1; shift ;;
        --kit-dir)        kit_dir=${2:?missing --kit-dir}; shift 2 ;;
        --mu-fd)          mu_fd=${2:?missing --mu-fd}; shift 2 ;;
        --aura-macho)     aura_macho_arg=${2:?missing --aura-macho}; aura_win=$aura_macho_arg; shift 2 ;;
        --winpe-img)      winpe_img=${2:?missing --winpe-img}; shift 2 ;;
        --out)            out_dir=${2:?missing --out}; shift 2 ;;
        -h|--help)        usage; exit 0 ;;
        *)                print -u2 "Unknown option: $1"; usage >&2; exit 2 ;;
    esac
done

# Support both Intel x86_64 Homebrew (/usr/local) and Apple Silicon Homebrew (/opt/homebrew).
brew_prefix=""
if [[ -x /usr/local/bin/brew ]]; then
    brew_prefix="/usr/local"
elif [[ -x /opt/homebrew/bin/brew ]]; then
    brew_prefix="/opt/homebrew"
fi

proxy_dir="$kit_dir/aura/proxyclient"
python_bin="$kit_dir/aura/.venv/bin/python"
if [[ ! -x $python_bin ]]; then
    if [[ -n $brew_prefix && -x $brew_prefix/bin/python3 ]]; then
        python_bin="$brew_prefix/bin/python3"
    else
        python_bin=$(command -v python3)
    fi
fi

[[ -n $mu_fd ]] || mu_fd="$kit_dir/dist/mu/MACBOOKPRO16LATE2021_EFI.fd"
[[ -n $aura_win ]] || aura_win="$kit_dir/dist/aura/aura-windows-tethered.macho"
[[ -n $winpe_img ]] || winpe_img="$kit_dir/dist/winpe/winpe-appended.img"

[[ -f $mu_fd ]] || { print -u2 "ERROR: Missing Mu FD: $mu_fd"; exit 2; }
if [[ $validate_only -eq 0 && $do_chainload -eq 1 ]]; then
    [[ -f $aura_win ]] || { print -u2 "ERROR: Missing Aura Windows image: $aura_win"; exit 2; }
fi
if [[ $mode == "winpe" ]]; then
    [[ -f $winpe_img ]] || { print -u2 "ERROR: Missing WinPE appended image: $winpe_img"; exit 2; }
fi

if [[ -z $out_dir ]]; then
    stamp=$(date +%Y%m%d-%H%M%S)
    out_dir="$kit_dir/logs/j316s-${mode}-${stamp}"
fi

# Detect USB CDC serial pair (proxy ends in ...1, vUART ends in ...3).
if [[ $validate_only -eq 0 ]]; then
    if [[ -z $device ]]; then
        ports=(/dev/cu.usbmodem*(N))
        if (( ${#ports[@]} == 0 )); then
            print -u2 "ERROR: No /dev/cu.usbmodem* devices found."
            print -u2 "Connect ONE passive USB data cable to M1 Pro left-rear DFU port (adjacent to MagSafe 3)."
            exit 3
        fi
        device=${ports[1]}
        if [[ $serial_mode == "auto" ]]; then
            if (( ${#ports[@]} >= 2 )); then
                serial_mode="cdc"
                guest_serial=${ports[2]}
            else
                serial_mode="capture"
            fi
        fi
    elif [[ $serial_mode == "auto" ]]; then
        if [[ -n $guest_serial ]]; then
            serial_mode="cdc"
        else
            serial_mode="capture"
        fi
    fi
else
    [[ $serial_mode != "auto" ]] || serial_mode="capture"
fi

if [[ $validate_only -eq 0 && $do_chainload -eq 1 ]]; then
    print "Chainloading $aura_win via $device..."
    chainload_args=()
    if [[ -f "$kit_dir/dist/aura/chainload-stub.bin" ]]; then
        chainload_args+=(--stub "$kit_dir/dist/aura/chainload-stub.bin")
    fi
    AURADEVICE="$device" M1N1DEVICE="$device" "$python_bin" "$proxy_dir/tools/chainload.py" "${chainload_args[@]}" "$aura_win"
    print "Waiting for Aura Windows resident to re-enumerate on USB CDC..."
    sleep 3
    ports=(/dev/cu.usbmodem*(N))
    if (( ${#ports[@]} >= 1 )); then
        device=${ports[1]}
        if [[ -z $guest_serial && ${#ports[@]} -ge 2 && $serial_mode != "disabled" ]]; then
            serial_mode="cdc"
            guest_serial=${ports[2]}
        fi
    fi
fi

profile_file=$(mktemp "${TMPDIR:-/tmp}/j316s-profile.XXXXXX")
trap 'rm -f "$profile_file"' EXIT

# NOTE: Do NOT emit "unified_display" or "pcie" keys here unless supported by
# aura/proxyclient/aura/windows.py (plan_profile rejects "unified_display": "disabled").
# J316s uses SPI3 (not RTKit MTP) and native T6000 boot P-state handling in hv_platform.c.
"$python_bin" - "$profile_file" "$mode" "$mu_fd" "$winpe_img" "$serial_mode" "$enable_usb" "$enable_pcie" "$enable_tso" "$reboot_on_exit" <<'PY'
import hashlib, json, os, sys
from pathlib import Path

out_path, mode, mu_fd, winpe_img, serial_mode, enable_usb, enable_pcie, enable_tso, reboot_on_exit = sys.argv[1:]

def sha256(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as f:
        while chunk := f.read(4 * 1024 * 1024):
            h.update(chunk)
    return h.hexdigest()

mu_path = Path(mu_fd).resolve()
profile_dir = Path(out_path).resolve().parent
profile = {
    "schema": "aura.windows.boot.v1",
    "name": f"j316s-windows-{mode}",
    "target": {
        "chip_id": "0x6000",
        "model": "MacBookPro18,1",
    },
    "mu": {
        "path": os.path.relpath(mu_path, profile_dir),
        "sha256": sha256(mu_path),
        "entry_offset": "0x0",
    },
    "framebuffer": "bgra-shadow",
    "usb": "j316s-v1" if enable_usb == "1" else "disabled",
    "mtp": "disabled",
    "cpufreq": "disabled",
    "tso": enable_tso == "1",
    "serial": serial_mode,
    "on_reset": "reboot" if reboot_on_exit == "1" else "stay",
    "on_poweroff": "reboot" if reboot_on_exit == "1" else "stay",
}

if enable_pcie == "1":
    profile["pcie"] = "j316s-v1"

if mode == "winpe":
    w_path = Path(winpe_img).resolve()
    profile["append"] = [
        {
            "path": os.path.relpath(w_path, profile_dir),
            "sha256": sha256(w_path),
            "offset": "0x1e00000",
        }
    ]

Path(out_path).write_text(json.dumps(profile, indent=2) + "\n", encoding="utf-8")
PY

print "Validating J316s boot profile (mode=$mode, serial=$serial_mode, usb=$enable_usb, pcie=$enable_pcie, tso=$enable_tso, reboot=$reboot_on_exit)..."
"$python_bin" "$proxy_dir/tools/boot_windows.py" validate --profile "$profile_file"

if [[ $validate_only -eq 1 ]]; then
    exit 0
fi

mkdir -p "${out_dir:h}"
boot_args=(boot --profile "$profile_file" --device "$device" --out "$out_dir")
if [[ $serial_mode == "cdc" && -n $guest_serial ]]; then
    boot_args+=(--guest-serial-device "$guest_serial")
fi
print "Launching J316s Windows guest (logs -> $out_dir)..."
exec "$python_bin" "$proxy_dir/tools/boot_windows.py" "${boot_args[@]}"
