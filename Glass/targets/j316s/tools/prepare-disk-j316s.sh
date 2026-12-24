#!/bin/zsh
# SPDX-License-Identifier: MIT
# Partition internal SSD on MacBook Pro 16" M1 Pro (MacBookPro18,1 / J316s)
# for Windows 11 ARM64, extract machine-specific firmware/calibration on macOS,
# stage all manifest.j316s.json drivers/tools/WinPE/dual-stage2 onto WINESP & WINSRC,
# and optionally stage the native AppKit 1TR recovery app onto the stub volume.
#
# Safety:
#   - Defaults to --dry-run (no disk writes). Pass --apply to execute.
#   - Refuses to run on non-MacBookPro18,1 hosts unless --force-model is passed.
#   - Refuses to shrink below Apple's recommended APFS container minimum.
#   - Refuses leaked .pfx/.p12/.key/.pem files before writing anything to disk.
#   - Never touches Apple_APFS_ISC or Apple_APFS_Recovery.
set -euo pipefail

usage() {
    cat <<'EOF'
Usage: prepare-disk-j316s.sh [options]

Options:
  --bundle-dir PATH        Assembled offline bundle directory (auto-resolves drivers/aura/mu/tools/winpe/recovery-app)
  --iso PATH               Path to Windows 11 ARM64 ISO or pre-extracted install.wim
  --drivers-dir PATH       Directory containing signed J316s drivers and cert/
  --aura-dir PATH          Directory containing aura-stage1-boot.macho, aura-stage1.bin, aura-windows-esp-stage2.bin
  --mu-fd PATH             Path to MACBOOKPRO16LATE2021_EFI.fd
  --tools-dir PATH         Optional directory containing compiled Windows helper executables
  --firmware-dir PATH      Optional pre-extracted firmware directory (wireless/ + aurora-firmware/apple/)
  --winpe-dir PATH         Optional directory containing boot.wim, bcd-winpe, boot.sdi, bootaa64.efi
  --recovery-app PATH      Optional signed 1TR native AppKit app bundle (.app)
  --stub-volume PATH       Optional mounted stub System volume to stage 1TR recovery app + .IAPhysicalMedia
  --enroll-script PATH     Path to aura/tools/recovery/enroll-stage1.sh
  --manifest PATH          Path to manifest.j316s.json (default: repo tools/j316s-installer/manifest.j316s.json)
  --windows-total-mb N     Total MiB to carve from macOS APFS (default: 49592 ≈ 52.00 GB)
  --esp-mib N              Size of WINESP FAT32 partition in MiB (default: 512, or auto >=1024 with --winpe-dir)
  --src-mib N              Size of WINSRC ExFAT staging partition in MiB (default: 9216 = 9 GiB)
  --wim-index N            WIM image index inside install.wim (default: 3 = Windows 11 Pro)
  --no-winsleep            Omit winsleep=1 from stage2-prod.bin
  --no-touchid             Disable Touch ID flag note (caller supplies matching stage2 base)
  --no-extract-firmware    Skip automatic macOS firmware/calibration extraction
  --apply                  Actually resize APFS, create partitions, and stage files
  --stage-only             Skip partitioning; only populate already-mounted WINSRC/WINESP
  --force-model            Allow running on a model other than MacBookPro18,1 (dangerous!)
  -h, --help               Show this help
EOF
}

script_dir=${0:A:h}
target_dir=${script_dir:h}
repo_root=${target_dir:h:h:h}

bundle_dir=""
iso_path=""
drivers_dir=""
aura_dir=""
mu_fd=""
tools_dir=""
firmware_dir=""
winpe_dir=""
recovery_app=""
stub_volume=""
enroll_script="$repo_root/aura/tools/recovery/enroll-stage1.sh"
manifest_path="$repo_root/tools/j316s-installer/manifest.j316s.json"
installer_py="$repo_root/tools/j316s-installer/j316s-install.py"
windows_total_mb=49592
esp_mib=""
src_mib=9216
wim_index=3
use_winsleep=1
use_touchid=1
extract_fw=1
do_apply=0
stage_only=0
force_model=0

while (($# > 0)); do
    case "$1" in
        --bundle-dir)          bundle_dir=${2:?missing --bundle-dir}; shift 2 ;;
        --iso)                 iso_path=${2:?missing --iso value}; shift 2 ;;
        --drivers-dir)         drivers_dir=${2:?missing --drivers-dir value}; shift 2 ;;
        --aura-dir)            aura_dir=${2:?missing --aura-dir value}; shift 2 ;;
        --mu-fd)               mu_fd=${2:?missing --mu-fd value}; shift 2 ;;
        --tools-dir)           tools_dir=${2:?missing --tools-dir value}; shift 2 ;;
        --firmware-dir)        firmware_dir=${2:?missing --firmware-dir value}; shift 2 ;;
        --winpe-dir)           winpe_dir=${2:?missing --winpe-dir value}; shift 2 ;;
        --recovery-app)        recovery_app=${2:?missing --recovery-app value}; shift 2 ;;
        --stub-volume)         stub_volume=${2:?missing --stub-volume value}; shift 2 ;;
        --enroll-script)       enroll_script=${2:?missing --enroll-script value}; shift 2 ;;
        --manifest)            manifest_path=${2:?missing --manifest value}; shift 2 ;;
        --windows-total-mb)    windows_total_mb=${2:?missing --windows-total-mb value}; shift 2 ;;
        --esp-mib)             esp_mib=${2:?missing --esp-mib value}; shift 2 ;;
        --src-mib)             src_mib=${2:?missing --src-mib value}; shift 2 ;;
        --wim-index)           wim_index=${2:?missing --wim-index value}; shift 2 ;;
        --no-winsleep)         use_winsleep=0; shift ;;
        --no-touchid)          use_touchid=0; shift ;;
        --no-extract-firmware) extract_fw=0; shift ;;
        --apply)               do_apply=1; shift ;;
        --stage-only)          stage_only=1; shift ;;
        --force-model)         force_model=1; shift ;;
        -h|--help)             usage; exit 0 ;;
        *)                     print -u2 "Unknown option: $1"; usage >&2; exit 2 ;;
    esac
done

# Auto-resolve component directories from --bundle-dir.
if [[ -n $bundle_dir ]]; then
    [[ -d $bundle_dir ]] || { print -u2 "ERROR: --bundle-dir not found: $bundle_dir"; exit 2; }
    [[ -n $drivers_dir ]]  || drivers_dir="$bundle_dir/drivers"
    [[ -n $aura_dir ]]     || aura_dir="$bundle_dir/aura"
    [[ -n $mu_fd ]]        || mu_fd="$bundle_dir/mu/MACBOOKPRO16LATE2021_EFI.fd"
    [[ -n $tools_dir && -d $tools_dir ]] || { [[ -d "$bundle_dir/tools" ]] && tools_dir="$bundle_dir/tools"; }
    [[ -n $winpe_dir && -d $winpe_dir ]] || { [[ -d "$bundle_dir/winpe" ]] && winpe_dir="$bundle_dir/winpe"; }
    [[ -n $recovery_app ]] || {
        cand_app="$bundle_dir/recovery-app/Aurora J316s 引导安装器.app"
        [[ -d $cand_app ]] && recovery_app="$cand_app"
    }
    [[ -f "$bundle_dir/scripts/j316s-install.py" ]] && installer_py="$bundle_dir/scripts/j316s-install.py"
    [[ -f "$bundle_dir/scripts/manifest.j316s.json" ]] && manifest_path="$bundle_dir/scripts/manifest.j316s.json"
    [[ -f "$bundle_dir/scripts/enroll-stage1.sh" ]] && enroll_script="$bundle_dir/scripts/enroll-stage1.sh"
fi

# Resolve WINESP size dynamically when standalone WinPE is present.
if [[ -z $esp_mib ]]; then
    if [[ -n $winpe_dir && -f "$winpe_dir/boot.wim" ]]; then
        esp_mib=$(python3 - "$winpe_dir/boot.wim" <<'PY'
import math, sys
from pathlib import Path
size = Path(sys.argv[1]).stat().st_size
print(max(1024, math.ceil(size / (1024 * 1024)) + 192))
PY
        )
    elif [[ -n $winpe_dir ]]; then
        esp_mib=1024
    else
        esp_mib=512
    fi
fi

hw_model=$(sysctl -n hw.model 2>/dev/null || echo unknown)
print "Host hardware model: $hw_model"
if [[ $hw_model != "MacBookPro18,1" && $force_model -eq 0 ]]; then
    print -u2 "REFUSING TO RUN: expected target MacBookPro18,1 (J316s M1 Pro), found '$hw_model'."
    exit 3
fi

if [[ $do_apply -eq 1 && $EUID -ne 0 ]]; then
    print -u2 "ERROR: --apply requires root privileges (run with sudo)."
    exit 2
fi

disk_info_json=$(python3 - <<'PY'
import json, plistlib, re, subprocess, sys

disk_plist = plistlib.loads(subprocess.check_output(["diskutil", "list", "-plist", "internal"]))
whole_disks = disk_plist.get("WholeDisks", [])
if not whole_disks:
    sys.exit("No internal whole disks found")

phys = whole_disks[0]
phys_info = plistlib.loads(subprocess.check_output(["diskutil", "info", "-plist", phys]))
total_bytes = int(phys_info["TotalSize"])
block_size = int(phys_info.get("DeviceBlockSize", 4096))

all_disks = disk_plist.get("AllDisksAndPartitions", [])
phys_entry = next((d for d in all_disks if d.get("DeviceIdentifier") == phys), None)
if not phys_entry:
    sys.exit(f"Could not find partition list for {phys}")

parts = phys_entry.get("Partitions", [])
apfs_parts = [p for p in parts if p.get("Content") == "Apple_APFS"]
if not apfs_parts:
    sys.exit(f"No Apple_APFS container partition found on {phys}")
main_apfs = max(apfs_parts, key=lambda p: int(p.get("Size", 0)))

limits_out = subprocess.check_output(
    ["diskutil", "apfs", "resizeContainer", main_apfs["DeviceIdentifier"], "limits"],
    text=True,
)
def parse_limit(label):
    m = re.search(rf"{re.escape(label)}.*?\((\d+)\s+Bytes\)", limits_out)
    return int(m.group(1)) if m else None

min_bytes = parse_limit("Minimum (constrained")
rec_min_bytes = parse_limit("Recommended minimum")

by_name = {p.get("VolumeName", ""): p for p in parts}

out = {
    "phys_disk": phys,
    "total_bytes": total_bytes,
    "block_size": block_size,
    "main_apfs_id": main_apfs["DeviceIdentifier"],
    "main_apfs_bytes": int(main_apfs["Size"]),
    "min_bytes": min_bytes,
    "rec_min_bytes": rec_min_bytes,
    "existing_winesp": by_name.get("WINESP", {}).get("DeviceIdentifier"),
    "existing_winsrc": by_name.get("WINSRC", {}).get("DeviceIdentifier"),
    "existing_windows": by_name.get("WINDOWS", {}).get("DeviceIdentifier"),
}
print(json.dumps(out))
PY
)

phys_disk=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["phys_disk"])' "$disk_info_json")
total_bytes=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["total_bytes"])' "$disk_info_json")
main_apfs_id=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["main_apfs_id"])' "$disk_info_json")
main_apfs_bytes=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["main_apfs_bytes"])' "$disk_info_json")
min_bytes=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["min_bytes"] or 0)' "$disk_info_json")
rec_min_bytes=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["rec_min_bytes"] or 0)' "$disk_info_json")
existing_winesp=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["existing_winesp"] or "")' "$disk_info_json")
existing_winsrc=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["existing_winsrc"] or "")' "$disk_info_json")
existing_windows=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["existing_windows"] or "")' "$disk_info_json")

mib=$((1024 * 1024))
gib=$((1024 * 1024 * 1024))

total_carve_bytes=$((windows_total_mb * mib))
target_apfs_bytes=$((( (main_apfs_bytes - total_carve_bytes) / mib ) * mib))
esp_bytes=$((esp_mib * mib))
src_bytes=$((src_mib * mib))
windows_bytes=$((( (main_apfs_bytes - target_apfs_bytes - esp_bytes - src_bytes) / mib ) * mib))
overhead_bytes=$((total_bytes - main_apfs_bytes))

print ""
print "=== J316s Internal Disk Layout Plan ($phys_disk) ==="
printf "  Physical SSD total:   %.2f GB (%d B)\n" "$((total_bytes / 1e9))" "$total_bytes"
printf "  Main macOS APFS now:  %s = %.2f GB (%d B)\n" "$main_apfs_id" "$((main_apfs_bytes / 1e9))" "$main_apfs_bytes"
printf "  APFS hard minimum:    %.2f GB (%d B)\n" "$((min_bytes / 1e9))" "$min_bytes"
printf "  APFS recommended min: %.2f GB (%d B)\n" "$((rec_min_bytes / 1e9))" "$rec_min_bytes"
printf "  System overhead:      %.2f GB (iSC + Recovery, UNTOUCHED)\n" "$((overhead_bytes / 1e9))"
if [[ $stage_only -eq 0 ]]; then
    printf "  New macOS APFS size:  %.2f GB (%d B)\n" "$((target_apfs_bytes / 1e9))" "$target_apfs_bytes"
    printf "  Carved total:         %.2f GB (%.2f GiB)\n" "$(((main_apfs_bytes - target_apfs_bytes) / 1e9))" "$(((main_apfs_bytes - target_apfs_bytes) / (gib * 1.0)))"
    printf "  1) WINESP  (FAT32):   %d MiB (%.2f GB)\n" "$esp_mib" "$((esp_bytes / 1e9))"
    printf "  2) WINDOWS (ExFAT*):  %.2f GiB (%.2f GB, %d B) (*formatted NTFS by WinPE)\n" "$((windows_bytes / (gib * 1.0)))" "$((windows_bytes / 1e9))" "$windows_bytes"
    printf "  3) WINSRC  (ExFAT):   %d MiB (%.2f GB, tail -> mergeable into WINDOWS)\n" "$src_mib" "$((src_bytes / 1e9))"
fi
print ""

if [[ $stage_only -eq 0 ]]; then
    if (( windows_bytes < 32 * gib )); then
        print -u2 "ERROR: Computed WINDOWS partition is smaller than 32 GiB ($windows_bytes B)."
        exit 4
    fi
    if (( rec_min_bytes > 0 && target_apfs_bytes < rec_min_bytes )); then
        print -u2 "ERROR: target APFS size ($target_apfs_bytes B) is below Apple's recommended minimum ($rec_min_bytes B)."
        exit 4
    fi
    if (( min_bytes > 0 && target_apfs_bytes < min_bytes + 8 * gib )); then
        print -u2 "ERROR: target APFS size ($target_apfs_bytes B) violates hard-minimum + 8 GiB safety margin."
        exit 4
    fi
fi

if [[ $do_apply -eq 0 ]]; then
    print "[DRY-RUN] No changes were made to $phys_disk."
    exit 0
fi

[[ -n $iso_path && -e $iso_path ]] || { print -u2 "ERROR: --iso <windows-arm64.iso or install.wim> is required with --apply."; exit 2; }
[[ -n $drivers_dir && -d $drivers_dir ]] || { print -u2 "ERROR: --drivers-dir <path> is required with --apply."; exit 2; }
[[ -n $aura_dir && -d $aura_dir ]] || { print -u2 "ERROR: --aura-dir <path> is required with --apply."; exit 2; }
[[ -f $manifest_path ]] || { print -u2 "ERROR: manifest not found: $manifest_path"; exit 2; }
[[ -f $enroll_script ]] || { print -u2 "ERROR: enroll script not found: $enroll_script"; exit 2; }

# Refuse leaked private keys before touching disk partitions.
leaked_keys=$(find "$drivers_dir" "$aura_dir" ${bundle_dir:+"$bundle_dir"} -type f \( -iname '*.pfx' -o -iname '*.p12' -o -iname '*.key' -o -iname '*.pem' \) 2>/dev/null || true)
if [[ -n $leaked_keys ]]; then
    print -u2 "REFUSING: Private key/certificate file(s) detected in staging inputs:"
    print -u2 "$leaked_keys"
    exit 2
fi

if [[ $stage_only -eq 0 ]]; then
    if [[ -n $existing_winesp || -n $existing_winsrc || -n $existing_windows ]]; then
        print -u2 "ERROR: Found existing Windows partitions (WINESP=$existing_winesp WINSRC=$existing_winsrc WINDOWS=$existing_windows)."
        exit 5
    fi

    print "Shrinking $main_apfs_id to ${target_apfs_bytes}B and creating WINESP (${esp_bytes}B), WINDOWS (${windows_bytes}B), WINSRC (${src_bytes}B)..."
    diskutil apfs resizeContainer "$main_apfs_id" "${target_apfs_bytes}B" \
        FAT32 WINESP "${esp_bytes}B" \
        ExFAT WINDOWS "${windows_bytes}B" \
        ExFAT WINSRC "${src_bytes}B"
fi

print "Reading authoritative GPT UUIDs and byte offsets from $phys_disk..."
guid_json=$(python3 - "$phys_disk" <<'PY'
import json, plistlib, struct, subprocess, sys, uuid

phys = sys.argv[1]
phys_info = plistlib.loads(subprocess.check_output(["diskutil", "info", "-plist", phys]))
block_size = int(phys_info.get("DeviceBlockSize", 4096))
disk_plist = plistlib.loads(subprocess.check_output(["diskutil", "list", "-plist", phys]))
parts = disk_plist["AllDisksAndPartitions"][0]["Partitions"]

with open(f"/dev/r{phys}", "rb") as f:
    raw = f.read(65536)
idx = raw.find(b"EFI PART")
if idx < 0:
    sys.exit("EFI PART GPT header not found on " + phys)
disk_guid = str(uuid.UUID(bytes_le=raw[idx + 56 : idx + 72])).upper()
entry_lba, entry_count, entry_size = struct.unpack_from("<QII", raw, idx + 72)
entries_off = entry_lba * block_size
gpt_offsets = {}
for i in range(entry_count):
    off = entries_off + i * entry_size
    if off + entry_size > len(raw):
        break
    ent = raw[off : off + entry_size]
    if ent[0:16] == b"\x00" * 16:
        continue
    uguid = str(uuid.UUID(bytes_le=ent[16:32])).upper()
    start_lba = struct.unpack_from("<Q", ent, 32)[0]
    gpt_offsets[uguid] = start_lba * block_size

def find_part(label):
    for p in parts:
        if p.get("VolumeName") == label:
            info = plistlib.loads(subprocess.check_output(["diskutil", "info", "-plist", p["DeviceIdentifier"]]))
            uguid = info["DiskUUID"].upper()
            offset_bytes = gpt_offsets.get(uguid)
            if offset_bytes is None:
                sys.exit(f"Could not find GPT byte offset for {label} ({uguid})")
            return {
                "dev": p["DeviceIdentifier"],
                "uuid": uguid,
                "offset_bytes": offset_bytes,
                "mount": info.get("MountPoint", ""),
            }
    return None

winesp = find_part("WINESP")
winsrc = find_part("WINSRC")
windows = find_part("WINDOWS")
if not (winesp and winsrc and windows):
    sys.exit(f"Missing expected partitions: WINESP={winesp} WINSRC={winsrc} WINDOWS={windows}")

print(json.dumps({
    "disk_guid": disk_guid,
    "winesp": winesp,
    "winsrc": winsrc,
    "windows": windows,
}))
PY
)

disk_guid=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["disk_guid"])' "$guid_json")
esp_dev=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["winesp"]["dev"])' "$guid_json")
esp_guid=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["winesp"]["uuid"])' "$guid_json")
esp_guid_lower=${esp_guid:l}
esp_offset=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["winesp"]["offset_bytes"])' "$guid_json")
esp_mount=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["winesp"]["mount"])' "$guid_json")
win_guid=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["windows"]["uuid"])' "$guid_json")
win_offset=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["windows"]["offset_bytes"])' "$guid_json")
winsrc_dev=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["winsrc"]["dev"])' "$guid_json")
winsrc_mount=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["winsrc"]["mount"])' "$guid_json")

if [[ -z $winsrc_mount ]]; then
    diskutil mount "$winsrc_dev"
    winsrc_mount=$(diskutil info -plist "$winsrc_dev" | python3 -c 'import plistlib,sys; print(plistlib.loads(sys.stdin.buffer.read()).get("MountPoint",""))')
fi
if [[ -z $esp_mount ]]; then
    diskutil mount "$esp_dev"
    esp_mount=$(diskutil info -plist "$esp_dev" | python3 -c 'import plistlib,sys; print(plistlib.loads(sys.stdin.buffer.read()).get("MountPoint",""))')
fi
[[ -n $winsrc_mount && -d $winsrc_mount ]] || { print -u2 "ERROR: WINSRC failed to mount"; exit 6; }
[[ -n $esp_mount && -d $esp_mount ]] || { print -u2 "ERROR: WINESP failed to mount"; exit 6; }

print "Resolved GPT identities:"
print "  DISK_GUID            = $disk_guid"
print "  ESP_GUID             = $esp_guid (dev=$esp_dev offset=$esp_offset mount=$esp_mount)"
print "  WINDOWS_GUID         = $win_guid (offset=$win_offset)"
print "  WINSRC mount         = $winsrc_mount (dev=$winsrc_dev)"

stage_root="$winsrc_mount/aurora"
mkdir -p \
    "$stage_root/drivers/AicHal" \
    "$stage_root/drivers/AppleNvme" \
    "$stage_root/drivers/AppleTso" \
    "$stage_root/drivers/pnp" \
    "$stage_root/drivers/post-boot" \
    "$stage_root/drivers/optional" \
    "$stage_root/tools" \
    "$stage_root/post-boot" \
    "$stage_root/wireless" \
    "$stage_root/firmware/apple" \
    "$stage_root/certs" \
    "$stage_root/recovery" \
    "$stage_root/results"

# Determine whether WINESP holds standalone WinPE + Mu FD + dual stage2.bin.
format_esp=1
stage2_prod_switch=0
post_install_action="shutdown"
if [[ -n $winpe_dir || -n $mu_fd ]]; then
    format_esp=0
    stage2_prod_switch=1
    post_install_action="reboot"
fi

# Write CRLF config.cmd consumed by aurora-j316s-install.cmd.
python3 - "$stage_root/config.cmd" "$disk_guid" "$esp_guid" "$esp_offset" "$win_guid" "$win_offset" "$wim_index" "$format_esp" "$stage2_prod_switch" "$post_install_action" <<'PY'
from pathlib import Path
import sys
out, disk_guid, esp_guid, esp_offset, win_guid, win_offset, wim_index, fmt_esp, sw_prod, post_act = sys.argv[1:]
lines = [
    "@echo off",
    f'set "DISK_GUID={disk_guid}"',
    f'set "ESP_GUID={esp_guid}"',
    f'set "ESP_OFFSET_BYTES={esp_offset}"',
    f'set "WINDOWS_GUID={win_guid}"',
    f'set "WINDOWS_OFFSET_BYTES={win_offset}"',
    f'set "WIM_INDEX={wim_index}"',
    f'set "FORMAT_ESP={fmt_esp}"',
    f'set "STAGE2_PROD_SWITCH={sw_prod}"',
    f'set "POST_INSTALL_ACTION={post_act}"',
]
Path(out).write_bytes(("\r\n".join(lines) + "\r\n").encode("ascii"))
PY

# Copy install.wim.
iso_dev=""
tmp_fw_dir=""
tmp_stage_dir=""
cleanup_tmp() {
    [[ -z $iso_dev ]] || hdiutil detach "$iso_dev" >/dev/null 2>&1 || true
    [[ -z $tmp_fw_dir ]] || rm -rf "$tmp_fw_dir" >/dev/null 2>&1 || true
    [[ -z $tmp_stage_dir ]] || rm -rf "$tmp_stage_dir" >/dev/null 2>&1 || true
}
trap cleanup_tmp EXIT

if [[ ${iso_path:l} == *.wim ]]; then
    print "Copying install.wim ($iso_path) -> $stage_root/install.wim ..."
    rsync -rt --no-o --no-g --no-p --progress "$iso_path" "$stage_root/install.wim"
else
    print "Mounting ISO $iso_path ..."
    iso_plist=$(mktemp /tmp/aurora-iso-attach.XXXXXX)
    hdiutil attach -readonly -nobrowse -plist "$iso_path" > "$iso_plist"
    IFS=$'\t' read -r iso_dev iso_mount < <(python3 - "$iso_plist" <<'PY'
import plistlib, sys
from pathlib import Path
ents = plistlib.loads(Path(sys.argv[1]).read_bytes()).get("system-entities", [])
devs = [e.get("dev-entry") for e in ents if e.get("dev-entry")]
mounts = [e.get("mount-point") for e in ents if e.get("mount-point")]
if not devs or not mounts:
    sys.exit("Failed to mount ISO")
print(f"{devs[0]}\t{mounts[0]}")
PY
    )
    rm -f "$iso_plist"
    wim_src="$iso_mount/sources/install.wim"
    [[ -f $wim_src ]] || { print -u2 "ERROR: $wim_src not found in ISO"; exit 7; }
    print "Copying $wim_src -> $stage_root/install.wim ..."
    rsync -rt --no-o --no-g --no-p --progress "$wim_src" "$stage_root/install.wim"
    hdiutil detach "$iso_dev" >/dev/null 2>&1 || true
    iso_dev=""
fi

# Extract or copy machine-specific firmware & calibration (never enters git).
if [[ -z $firmware_dir && $extract_fw -eq 1 && -f $installer_py ]]; then
    tmp_fw_dir=$(mktemp -d /tmp/aurora-j316s-fw.XXXXXX)
    print "Extracting machine-specific BCM4387 / ISP / ALS firmware -> $tmp_fw_dir ..."
    python3 "$installer_py" extract-firmware --out "$tmp_fw_dir"
    firmware_dir="$tmp_fw_dir"
fi
if [[ -n $firmware_dir && -d $firmware_dir ]]; then
    if [[ -d "$firmware_dir/wireless" ]]; then
        print "Staging extracted BCM4387 wireless firmware..."
        rsync -rt --no-o --no-g --no-p "$firmware_dir/wireless/" "$stage_root/wireless/"
    fi
    if [[ -d "$firmware_dir/aurora-firmware/apple" ]]; then
        print "Staging extracted ISP / ALS calibration blobs..."
        rsync -rt --no-o --no-g --no-p "$firmware_dir/aurora-firmware/apple/" "$stage_root/firmware/apple/"
    fi
fi

# Stage drivers strictly from manifest.j316s.json.
print "Staging signed J316s drivers from manifest.j316s.json..."
setopt local_options null_glob
cp -f "$drivers_dir/AicHal/HalExtAppleInterruptController.dll" "$stage_root/drivers/AicHal/"
for f in "$drivers_dir/AicHal/"*.inf "$drivers_dir/AicHal/"*.cat; do cp -f "$f" "$stage_root/drivers/AicHal/"; done
cp -f "$drivers_dir/AppleNvme/"*.inf "$drivers_dir/AppleNvme/"*.sys "$stage_root/drivers/AppleNvme/"
for f in "$drivers_dir/AppleNvme/"*.cat; do cp -f "$f" "$stage_root/drivers/AppleNvme/"; done
[[ -f "$drivers_dir/AppleTso/AppleTso.sys" ]] && cp -f "$drivers_dir/AppleTso/AppleTso.sys" "$stage_root/drivers/AppleTso/"

python3 - "$manifest_path" "$drivers_dir" "$stage_root/drivers" <<'PY'
import json, shutil, sys
from pathlib import Path

manifest = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
drv_root = Path(sys.argv[2])
dst_root = Path(sys.argv[3])

def copy_driver(name: str, bucket: str) -> None:
    src_dir = drv_root / name
    if not src_dir.is_dir():
        return
    dst_dir = dst_root / bucket / name
    dst_dir.mkdir(parents=True, exist_ok=True)
    for item in src_dir.iterdir():
        if not item.is_file():
            continue
        if item.suffix.lower() in (".inf", ".sys", ".dll", ".cat"):
            shutil.copyfile(item, dst_dir / item.name)

for drv in manifest.get("offline_pnp_drivers", []):
    copy_driver(drv, "pnp")
for drv in manifest.get("postboot_drivers", []):
    copy_driver(drv, "post-boot")
for tier in manifest.get("tiers", []):
    if tier.get("optional"):
        for drv in tier.get("drivers", []):
            copy_driver(drv, "optional")
PY

# Stage Windows helper tools and UI/font scripts.
if [[ -n $tools_dir && -d $tools_dir ]]; then
    print "Staging Aurora Windows helper tools..."
    rsync -rt --no-o --no-g --no-p "$tools_dir/" "$stage_root/tools/"
fi
for ps_helper in \
    "$repo_root/tools/NotchGuard.cs" \
    "$repo_root/tools/fix-fonts.ps1" \
    "$repo_root/tools/fix-notch-and-power.ps1" \
    "$repo_root/tools/j316s-brightness-ctl.ps1"; do
    [[ -f $ps_helper ]] && cp -f "$ps_helper" "$stage_root/tools/"
done

# Generate canonical two-phase first-boot finishing script.
if [[ -f $installer_py ]]; then
    python3 "$installer_py" --manifest "$manifest_path" generate-postboot --out "$stage_root/post-boot/j316s-firstboot.ps1"
fi

# Certificates, offline cert registry file, unattend.xml, and SetupComplete.cmd.
for f in "$drivers_dir/cert/"*.cer "$drivers_dir/cert/aurora-certs.reg"; do
    [[ -f $f ]] && cp -f "$f" "$stage_root/certs/"
done
if [[ -f "$target_dir/winpe/unattend.xml" ]]; then
    cp -f "$target_dir/winpe/unattend.xml" "$stage_root/unattend.xml"
fi
if [[ -f "$target_dir/winpe/SetupComplete.cmd" ]]; then
    python3 - "$target_dir/winpe/SetupComplete.cmd" "$stage_root/SetupComplete.cmd" <<'PY'
from pathlib import Path
import sys
text = Path(sys.argv[1]).read_text(encoding="utf-8").replace("\r\n", "\n")
Path(sys.argv[2]).write_bytes(text.replace("\n", "\r\n").encode("utf-8"))
PY
fi

# Compose WINESP-bound Stage 1 Mach-O and dual Stage 2 images (install + prod).
tmp_stage_dir=$(mktemp -d /tmp/aurora-j316s-stage12.XXXXXX)
stage1_macho_out="$aura_dir/aura-stage1-boot.macho"
fill_tool="$repo_root/aura/tools/fill_stage1_config.py"
wrap_tool="$repo_root/aura/tools/macho_boot_object.py"
compose_tool="$script_dir/compose-winmu-stage2.py"
if [[ -n $bundle_dir ]]; then
    [[ -f "$bundle_dir/scripts/fill_stage1_config.py" ]] && fill_tool="$bundle_dir/scripts/fill_stage1_config.py"
    [[ -f "$bundle_dir/scripts/macho_boot_object.py" ]] && wrap_tool="$bundle_dir/scripts/macho_boot_object.py"
    [[ -f "$bundle_dir/scripts/compose-winmu-stage2.py" ]] && compose_tool="$bundle_dir/scripts/compose-winmu-stage2.py"
fi

if [[ -f "$aura_dir/aura-stage1.bin" && -f $fill_tool && -f $wrap_tool ]]; then
    print "Filling Stage 1 with ESP_GUID=$esp_guid_lower (3000ms proxy window) and wrapping Mach-O..."
    python3 "$fill_tool" \
        --input "$aura_dir/aura-stage1.bin" \
        --output "$tmp_stage_dir/aura-stage1-filled.bin" \
        --esp-partuuid "$esp_guid_lower" \
        --stage2-path "aurora/stage2.bin" \
        --window-ms 3000
    python3 "$wrap_tool" \
        "$tmp_stage_dir/aura-stage1-filled.bin" \
        "$tmp_stage_dir/aura-stage1-boot.macho"
    stage1_macho_out="$tmp_stage_dir/aura-stage1-boot.macho"
fi

if [[ -f "$aura_dir/aura-windows-esp-stage2.bin" && -f $compose_tool ]]; then
    mkdir -p "$esp_mount/aurora"
    print "Composing WINESP stage2-install.bin and stage2-prod.bin..."
    python3 "$compose_tool" \
        --aura-stage2 "$aura_dir/aura-windows-esp-stage2.bin" \
        --esp-partuuid "$esp_guid_lower" \
        --mu-path "EFI/Aurora/MACBOOKPRO16LATE2021_EFI.fd" \
        --output "$tmp_stage_dir/stage2-install.bin"
    prod_flags=(
        --aura-stage2 "$aura_dir/aura-windows-esp-stage2.bin"
        --esp-partuuid "$esp_guid_lower"
        --mu-path "EFI/Aurora/MACBOOKPRO16LATE2021_EFI.fd"
        --output "$tmp_stage_dir/stage2-prod.bin"
    )
    [[ $use_winsleep -eq 1 ]] && prod_flags+=(--winsleep)
    python3 "$compose_tool" "${prod_flags[@]}"

    cp -f "$tmp_stage_dir/stage2-install.bin" "$esp_mount/aurora/stage2-install.bin"
    cp -f "$tmp_stage_dir/stage2-install.bin.json" "$esp_mount/aurora/stage2-install.bin.json"
    cp -f "$tmp_stage_dir/stage2-prod.bin" "$esp_mount/aurora/stage2-prod.bin"
    cp -f "$tmp_stage_dir/stage2-prod.bin.json" "$esp_mount/aurora/stage2-prod.bin.json"
    # Active stage2.bin starts as install image; WinPE switches atomically to stage2-prod.bin.
    cp -f "$tmp_stage_dir/stage2-install.bin" "$esp_mount/aurora/stage2.bin"
    cp -f "$tmp_stage_dir/stage2-install.bin.json" "$esp_mount/aurora/stage2.bin.json"
fi

if [[ -n $mu_fd && -f $mu_fd ]]; then
    print "Staging Mu FD -> $esp_mount/EFI/Aurora/MACBOOKPRO16LATE2021_EFI.fd..."
    mkdir -p "$esp_mount/EFI/Aurora"
    cp -f "$mu_fd" "$esp_mount/EFI/Aurora/MACBOOKPRO16LATE2021_EFI.fd"
fi

# Populate standalone WinPE boot tree on WINESP if supplied.
if [[ -n $winpe_dir && -d $winpe_dir ]]; then
    print "Staging standalone WinPE boot tree -> WINESP..."
    mkdir -p "$esp_mount/EFI/BOOT" "$esp_mount/EFI/Microsoft/Boot" "$esp_mount/boot" "$esp_mount/sources"
    [[ -f "$winpe_dir/bootaa64.efi" ]] && cp -f "$winpe_dir/bootaa64.efi" "$esp_mount/EFI/BOOT/BOOTAA64.EFI"
    [[ -f "$winpe_dir/bootaa64.efi" ]] && cp -f "$winpe_dir/bootaa64.efi" "$esp_mount/EFI/Microsoft/Boot/bootmgfw.efi"
    [[ -f "$winpe_dir/bcd-winpe" ]]    && cp -f "$winpe_dir/bcd-winpe" "$esp_mount/EFI/Microsoft/Boot/BCD"
    [[ -f "$winpe_dir/boot.sdi" ]]     && cp -f "$winpe_dir/boot.sdi" "$esp_mount/boot/boot.sdi"
    [[ -f "$winpe_dir/boot.wim" ]]     && cp -f "$winpe_dir/boot.wim" "$esp_mount/sources/boot.wim"
fi

# 1TR Recovery enrollment kit onto both WINSRC and WINESP (FAT32).
stage_recovery_kit() {
    local dst="$1"
    mkdir -p "$dst"
    cp -f "$enroll_script" "$dst/enroll-stage1.sh"
    cp -f "$stage1_macho_out" "$dst/aura-stage1-boot.macho"
    [[ -f "$tmp_stage_dir/aura-stage1-filled.bin" ]] && cp -f "$tmp_stage_dir/aura-stage1-filled.bin" "$dst/aura-stage1.bin" \
        || cp -f "$aura_dir/aura-stage1.bin" "$dst/aura-stage1.bin"
    (
        cd "$dst"
        md5 aura-stage1-boot.macho aura-stage1.bin > MD5SUMS.txt
    )
}
stage_recovery_kit "$stage_root/recovery"
stage_recovery_kit "$esp_mount/aurora/recovery"

# Stage native AppKit 1TR recovery app onto stub volume if requested.
if [[ -n $stub_volume && -n $recovery_app && -d $recovery_app && -f $installer_py ]]; then
    print "Staging native AppKit 1TR recovery app onto $stub_volume..."
    python3 "$installer_py" stage-recovery \
        --stub-volume "$stub_volume" \
        --recovery-app "$recovery_app" \
        --stage1-macho "$stage1_macho_out" \
        --esp-uuid "$esp_guid" \
        --apply \
        --set-boot
fi

# Strip macOS AppleDouble (._*) sidecar files so DISM /Add-Driver /Recurse never trips on them.
find "$stage_root" "$esp_mount/aurora" -name '._*' -delete 2>/dev/null || true

sync
print ""
print "=== J316s Disk Ready (WINSRC + WINESP + Recovery) ==="
print "  DISK_GUID:        $disk_guid"
print "  ESP_GUID:         $esp_guid (offset $esp_offset, size ${esp_mib} MiB)"
print "  WINDOWS_GUID:     $win_guid (offset $win_offset)"
print "  FORMAT_ESP:       $format_esp (STAGE2_PROD_SWITCH=$stage2_prod_switch, POST_INSTALL_ACTION=$post_install_action)"
print "  Recovery MD5SUMS:"
cat "$stage_root/recovery/MD5SUMS.txt"
