#!/bin/zsh
# SPDX-License-Identifier: MIT
# Partition 52 GB of the internal SSD on a MacBook Pro 16" M1 Pro (MacBookPro18,1 / J316s)
# for Windows 11 ARM64 (leaving 3 GB in the 55 GB budget for the APFS stub volume),
# then stage install.wim, signed J316s drivers, unattend.xml, SetupComplete.cmd,
# and 1TR recovery enrollment files onto WINSRC (and backup recovery files onto WINESP).
#
# Safety:
#   - Defaults to --dry-run (no disk writes). Pass --apply to execute.
#   - Refuses to run on non-MacBookPro18,1 hosts unless --force-model is passed.
#   - Refuses to shrink below Apple's recommended APFS container minimum.
#   - Never touches Apple_APFS_ISC, Apple_APFS_Recovery, NVRAM, bputil, csrutil, or kmutil.
set -euo pipefail

usage() {
    cat <<'EOF'
Usage: prepare-disk-j316s.sh [options]

Options:
  --iso PATH               Path to Windows 11 ARM64 ISO or pre-extracted install.wim
  --drivers-dir PATH       Directory containing signed J316s drivers and cert/
  --aura-dir PATH          Directory containing aura-stage1-boot.macho and aura-stage1.bin
  --enroll-script PATH     Path to aura/tools/recovery/enroll-stage1.sh
  --windows-total-mb N     Total MiB to carve from macOS APFS (default: 49592 ≈ 52.00 GB)
  --esp-mib N              Size of WINESP FAT32 partition in MiB (default: 512)
  --src-mib N              Size of WINSRC ExFAT staging partition in MiB (default: 9216 = 9 GiB)
  --wim-index N            WIM image index inside install.wim (default: 3 = Windows 11 Pro)
  --apply                  Actually resize APFS, create partitions, and stage files
  --stage-only             Skip partitioning; only populate already-mounted WINSRC/WINESP
  --force-model            Allow running on a model other than MacBookPro18,1 (dangerous!)
  -h, --help               Show this help
EOF
}

script_dir=${0:A:h}
target_dir=${script_dir:h}

iso_path=""
drivers_dir=""
aura_dir=""
enroll_script=""
windows_total_mb=49592
esp_mib=512
src_mib=9216
wim_index=3
do_apply=0
stage_only=0
force_model=0

while (($# > 0)); do
    case "$1" in
        --iso)               iso_path=${2:?missing --iso value}; shift 2 ;;
        --drivers-dir)       drivers_dir=${2:?missing --drivers-dir value}; shift 2 ;;
        --aura-dir)          aura_dir=${2:?missing --aura-dir value}; shift 2 ;;
        --enroll-script)     enroll_script=${2:?missing --enroll-script value}; shift 2 ;;
        --windows-total-mb)  windows_total_mb=${2:?missing --windows-total-mb value}; shift 2 ;;
        --esp-mib)           esp_mib=${2:?missing --esp-mib value}; shift 2 ;;
        --src-mib)           src_mib=${2:?missing --src-mib value}; shift 2 ;;
        --wim-index)         wim_index=${2:?missing --wim-index value}; shift 2 ;;
        --apply)             do_apply=1; shift ;;
        --stage-only)        stage_only=1; shift ;;
        --force-model)       force_model=1; shift ;;
        -h|--help)           usage; exit 0 ;;
        *)                   print -u2 "Unknown option: $1"; usage >&2; exit 2 ;;
    esac
done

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

[[ -n $iso_path && -e $iso_path ]] || {
    print -u2 "ERROR: --iso <windows-arm64.iso or install.wim> is required with --apply."
    exit 2
}
[[ -n $drivers_dir && -d $drivers_dir ]] || {
    print -u2 "ERROR: --drivers-dir <path> is required with --apply."
    exit 2
}
[[ -n $aura_dir && -d $aura_dir ]] || {
    print -u2 "ERROR: --aura-dir <path> is required with --apply."
    exit 2
}
[[ -n $enroll_script && -f $enroll_script ]] || {
    print -u2 "ERROR: --enroll-script <path> is required with --apply."
    exit 2
}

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
    "$stage_root/post-boot" \
    "$stage_root/certs" \
    "$stage_root/recovery" \
    "$stage_root/results"

# Write CRLF config.cmd consumed by aurora-j316s-install.cmd.
python3 - "$stage_root/config.cmd" "$disk_guid" "$esp_guid" "$esp_offset" "$win_guid" "$win_offset" "$wim_index" <<'PY'
from pathlib import Path
import sys
out, disk_guid, esp_guid, esp_offset, win_guid, win_offset, wim_index = sys.argv[1:]
lines = [
    "@echo off",
    f'set "DISK_GUID={disk_guid}"',
    f'set "ESP_GUID={esp_guid}"',
    f'set "ESP_OFFSET_BYTES={esp_offset}"',
    f'set "WINDOWS_GUID={win_guid}"',
    f'set "WINDOWS_OFFSET_BYTES={win_offset}"',
    f'set "WIM_INDEX={wim_index}"',
]
Path(out).write_bytes(("\r\n".join(lines) + "\r\n").encode("ascii"))
PY

# Copy install.wim (with progress for live dashboard).
iso_dev=""
cleanup_iso() {
    [[ -z $iso_dev ]] || hdiutil detach "$iso_dev" >/dev/null 2>&1 || true
}
trap cleanup_iso EXIT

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

print "Staging signed J316s drivers..."
setopt local_options null_glob
cp -f "$drivers_dir/AicHal/HalExtAppleInterruptController.dll" "$stage_root/drivers/AicHal/"
for f in "$drivers_dir/AicHal/"*.inf "$drivers_dir/AicHal/"*.cat; do cp -f "$f" "$stage_root/drivers/AicHal/"; done
cp -f "$drivers_dir/AppleNvme/"*.inf "$drivers_dir/AppleNvme/"*.sys "$stage_root/drivers/AppleNvme/"
for f in "$drivers_dir/AppleNvme/"*.cat; do cp -f "$f" "$stage_root/drivers/AppleNvme/"; done
cp -f "$drivers_dir/AppleTso/AppleTso.sys" "$stage_root/drivers/AppleTso/"

# Baseline safe PnP drivers injected offline by WinPE installer.
for drv in AppleSerial AppleDart AppleSmcGpio AppleSmcBattery AppleSmcButtons AppleSmcSensors AppleKbdBacklight AppleTypeC; do
    if [[ -d "$drivers_dir/$drv" ]]; then
        mkdir -p "$stage_root/drivers/pnp/$drv"
        for f in "$drivers_dir/$drv/"*.inf "$drivers_dir/$drv/"*.sys "$drivers_dir/$drv/"*.cat; do
            cp -f "$f" "$stage_root/drivers/pnp/$drv/"
        done
    fi
done

# Post-boot drivers staged separately so first boot uses BasicDisplay cleanly.
for drv in AppleDisplay AppleBcmWifi AppleAgxWddm AppleCpuFreqPep; do
    if [[ -d "$drivers_dir/$drv" ]]; then
        mkdir -p "$stage_root/drivers/post-boot/$drv"
        for f in "$drivers_dir/$drv/"*.sys "$drivers_dir/$drv/"*.inf "$drivers_dir/$drv/"*.cat; do
            cp -f "$f" "$stage_root/drivers/post-boot/$drv/"
        done
    fi
done
if [[ -f "$target_dir/tools/stage-j316s-windows.ps1" ]]; then
    cp -f "$target_dir/tools/stage-j316s-windows.ps1" "$stage_root/post-boot/"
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

# 1TR Recovery enrollment kit onto both WINSRC and WINESP (FAT32).
stage_recovery() {
    local dst="$1"
    mkdir -p "$dst"
    cp -f "$enroll_script" "$dst/enroll-stage1.sh"
    cp -f "$aura_dir/aura-stage1-boot.macho" "$dst/aura-stage1-boot.macho"
    cp -f "$aura_dir/aura-stage1.bin" "$dst/aura-stage1.bin"
    (
        cd "$dst"
        md5 aura-stage1-boot.macho aura-stage1.bin > MD5SUMS.txt
    )
}
stage_recovery "$stage_root/recovery"
stage_recovery "$esp_mount/aurora/recovery"

# Strip macOS AppleDouble (._*) sidecar files so DISM /Add-Driver /Recurse never trips on them.
find "$stage_root" "$esp_mount/aurora" -name '._*' -delete 2>/dev/null || true

sync
print ""
print "=== J316s Disk Ready (WINSRC + WINESP Recovery Backup) ==="
print "  DISK_GUID:        $disk_guid"
print "  ESP_GUID:         $esp_guid (offset $esp_offset)"
print "  WINDOWS_GUID:     $win_guid (offset $win_offset)"
print "  Recovery MD5SUMS:"
cat "$stage_root/recovery/MD5SUMS.txt"
