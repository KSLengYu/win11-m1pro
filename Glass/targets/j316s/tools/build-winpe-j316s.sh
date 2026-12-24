#!/bin/zsh
# SPDX-License-Identifier: MIT
# Build the automated J316s (MacBook Pro 16" M1 Pro / T6000) WinPE RAMdisk
# (both GPT FAT32 image and Mu-appended NTASIRDK v2 image), or emit --boot-wim-only
# tree for direct placement onto WINESP.
# Prepares boot.wim with AicHal, AppleNvme, optional AppleSpi3Diag, test-signing cert, and installer.
set -euo pipefail

usage() {
    cat <<'EOF'
Usage: build-winpe-j316s.sh [options]

Options:
  --base-boot-wim PATH     Source Windows 11 ARM64 boot.wim (index 2 = Setup)
  --iso-boot-tree PATH     Directory containing efi/ and boot/ from Windows ISO
  --drivers-dir PATH       Directory containing signed AicHal/ (or aic-hal/), AppleNvme/, optional AppleSpi3Diag/
  --install-wim PATH       Optional install.wim to extract certutil.exe into WinPE
  --install-wim-index N    Image index in install.wim for certutil.exe (default: 3 = Pro)
  --output-dir PATH        Output directory for built WinPE artifacts
  --slack-mib N            Extra FAT32 free space in MiB (default: 96)
  --boot-wim-only          Emit winpe-esp/{boot.wim,bcd-winpe,boot.sdi,bootaa64.efi} without building FAT RAMdisk
  -h, --help               Show this help
EOF
}

script_dir=${0:A:h}
target_dir=${script_dir:h}
glass_dir=${target_dir:h:h}

base_boot_wim=""
iso_boot_tree=""
drivers_dir=""
install_wim=""
install_wim_index=3
output_dir=""
slack_mib=96
boot_wim_only=0

while (($# > 0)); do
    case "$1" in
        --base-boot-wim)     base_boot_wim=${2:?missing --base-boot-wim}; shift 2 ;;
        --iso-boot-tree)     iso_boot_tree=${2:?missing --iso-boot-tree}; shift 2 ;;
        --drivers-dir)       drivers_dir=${2:?missing --drivers-dir}; shift 2 ;;
        --install-wim)       install_wim=${2:?missing --install-wim}; shift 2 ;;
        --install-wim-index) install_wim_index=${2:?missing --install-wim-index}; shift 2 ;;
        --output-dir)        output_dir=${2:?missing --output-dir}; shift 2 ;;
        --slack-mib)         slack_mib=${2:?missing --slack-mib}; shift 2 ;;
        --boot-wim-only)     boot_wim_only=1; shift ;;
        -h|--help)           usage; exit 0 ;;
        *)                   print -u2 "Unknown option: $1"; usage >&2; exit 2 ;;
    esac
done

for req_arg in base_boot_wim iso_boot_tree drivers_dir output_dir; do
    [[ -n ${(P)req_arg} ]] || { print -u2 "ERROR: --${req_arg//_/-} is required"; exit 2; }
done

hal_dll="$drivers_dir/AicHal/HalExtAppleInterruptController.dll"
[[ -f $hal_dll ]] || hal_dll="$drivers_dir/aic-hal/HalExtAppleInterruptController.dll"
nvme_inf="$drivers_dir/AppleNvme/AppleNvme.inf"
nvme_sys="$drivers_dir/AppleNvme/AppleNvme.sys"
nvme_cat="$drivers_dir/AppleNvme/AppleNvme.cat"
spi3_dir="$drivers_dir/AppleSpi3Diag"
test_cer="$drivers_dir/cert/aurora-j316s-test.cer"
winpeshl_src="$target_dir/winpe/winpeshl.ini"
installer_src="$target_dir/winpe/aurora-j316s-install.cmd"
fat_builder="$glass_dir/tools/build-winpe-fat-ramdisk.sh"

for f in \
    "$base_boot_wim" \
    "$iso_boot_tree/efi/boot/bootaa64.efi" \
    "$iso_boot_tree/efi/microsoft/boot/bcd" \
    "$iso_boot_tree/boot/boot.sdi" \
    "$hal_dll" \
    "$nvme_inf" \
    "$nvme_sys" \
    "$nvme_cat" \
    "$winpeshl_src" \
    "$installer_src"; do
    [[ -f $f ]] || { print -u2 "ERROR: missing required input: $f"; exit 2; }
done
if [[ $boot_wim_only -eq 0 ]]; then
    [[ -f $fat_builder ]] || { print -u2 "ERROR: missing required input: $fat_builder"; exit 2; }
fi

export PATH="/opt/homebrew/sbin:/opt/homebrew/bin:/opt/homebrew/opt/dosfstools/sbin:$PATH"
req_cmds=(wimlib-imagex hivexsh python3 shasum)
[[ $boot_wim_only -eq 0 ]] && req_cmds+=(mtools)
for cmd in "${req_cmds[@]}"; do
    command -v "$cmd" >/dev/null || { print -u2 "ERROR: required tool not found: $cmd"; exit 2; }
done

mkdir -p "$output_dir" "$output_dir/winpe-esp"
work="$output_dir/work"
rm -rf "$work"
mkdir -p "$work/runtime" "$work/bcd" "$work/nvme"

# 1. Prepare canonical CRLF WinPE scripts.
python3 - "$winpeshl_src" "$work/runtime/winpeshl.ini" \
    "$installer_src" "$work/runtime/aurora-j316s-install.cmd" <<'PY'
from pathlib import Path
import sys
for src, dst in zip(sys.argv[1::2], sys.argv[2::2]):
    text = Path(src).read_text(encoding="utf-8").replace("\r\n", "\n")
    Path(dst).write_bytes(text.replace("\n", "\r\n").encode("utf-8"))
PY

# 2. Copy base boot.wim and patch offline SYSTEM hive for AicHal (VEN_APPL&DEV_0008).
boot_wim="$output_dir/boot.wim"
rm -f "$boot_wim"
cp "$base_boot_wim" "$boot_wim"
chmod u+w "$boot_wim"

print "[1/4] Patching WinPE SYSTEM hive with Apple AIC HAL Extension (VEN_APPL&DEV_0008)..."
wimlib-imagex extract "$boot_wim" 2 Windows/System32/config/SYSTEM \
    --preserve-dir-structure --dest-dir="$work/runtime" >/dev/null
system_hive="$work/runtime/Windows/System32/config/SYSTEM"
chmod u+w "$system_hive"

{
    print -r -- 'cd \ControlSet001\Control\OSExtensionDatabase'
    print -r -- 'add VEN_APPL&DEV_0008'
    print -r -- 'cd VEN_APPL&DEV_0008'
    print -r -- 'setval 1'
    print -r -- 'HALExtension'
    print -r -- 'string:HalExtAppleInterruptController.dll'
    print -r -- 'commit'
    print -r -- 'quit'
} > "$work/runtime/bind-aichal.hivex"
hivexsh -w -f "$work/runtime/bind-aichal.hivex" "$system_hive"

readback_hal=$(printf 'cd \\ControlSet001\\Control\\OSExtensionDatabase\\VEN_APPL&DEV_0008\nlsval HALExtension\nquit\n' | hivexsh "$system_hive")
[[ $readback_hal == "HalExtAppleInterruptController.dll" ]] || {
    print -u2 "ERROR: WinPE SYSTEM OSEDB readback mismatch: $readback_hal"
    exit 3
}

# 2b. Pre-inject aurora-j316s-test.cer into WinPE's offline SOFTWARE hive.
software_hive=""
if [[ -f $test_cer ]]; then
    print "[1b/4] Pre-injecting aurora-j316s-test.cer into WinPE SOFTWARE hive..."
    wimlib-imagex extract "$boot_wim" 2 Windows/System32/config/SOFTWARE \
        --preserve-dir-structure --dest-dir="$work/runtime" >/dev/null
    software_hive="$work/runtime/Windows/System32/config/SOFTWARE"
    chmod u+w "$software_hive"
    python3 - "$software_hive" "$test_cer" "$work/runtime/trust-cert.hivex" <<'PY'
import hashlib, struct, subprocess, sys
from pathlib import Path

hive_path, cer_path, out_cmd = sys.argv[1:]
der = Path(cer_path).read_bytes()
if der[:1] != b"\x30":
    sys.exit(f"ERROR: {cer_path} is not a DER certificate")
thumb = hashlib.sha1(der).hexdigest().upper()
blob = struct.pack("<III", 32, 1, len(der)) + der
hex_str = ",".join(f"{b:02x}" for b in blob)

def key_exists(parts):
    path = "\\" + "\\".join(parts)
    proc = subprocess.run(
        ["hivexsh", hive_path],
        input=f"cd {path}\nquit\n",
        text=True,
        capture_output=True,
    )
    return proc.returncode == 0

cmds = []
for store in ("ROOT", "TrustedPublisher"):
    segments = ["Microsoft", "SystemCertificates", store, "Certificates", thumb]
    cmds.append("cd \\")
    cur = []
    for seg in segments:
        nxt = cur + [seg]
        if not key_exists(nxt):
            cmds.append(f"add {seg}")
        cmds.append(f"cd {seg}")
        cur = nxt
    cmds.extend([
        "setval 1",
        "Blob",
        f"hex:3:{hex_str}",
    ])
cmds.extend(["commit", "quit"])
Path(out_cmd).write_text("\n".join(cmds) + "\n", encoding="utf-8")
print(f"      Prepared hivex cert trust script for thumbprint {thumb}")
PY
    hivexsh -w -f "$work/runtime/trust-cert.hivex" "$software_hive"
    cert_thumb=$(python3 -c 'import hashlib,sys; from pathlib import Path; print(hashlib.sha1(Path(sys.argv[1]).read_bytes()).hexdigest().upper())' "$test_cer")
    for store in ROOT TrustedPublisher; do
        rb=$(printf 'cd \\Microsoft\\SystemCertificates\\%s\\Certificates\\%s\nlsval\nquit\n' "$store" "$cert_thumb" | hivexsh "$software_hive")
        print -r -- "$rb" | grep -Fq '"Blob"=hex(3):20,00,00,00,01,00,00,00' || {
            print -u2 "ERROR: WinPE SOFTWARE cert readback failed for $store/$cert_thumb"
            exit 3
        }
    done
fi

# 3. Update boot.wim index 2 with AicHal, patched SYSTEM/SOFTWARE, AppleNvme (+cat), optional AppleSpi3Diag, certs, winpeshl.ini, installer.
print "[2/4] Updating boot.wim index 2 with AicHal, AppleNvme, and automated installer..."
cp "$nvme_inf" "$nvme_sys" "$nvme_cat" "$work/nvme/"
have_spi3=0
if [[ -f "$spi3_dir/AppleSpi3Diag.inf" && -f "$spi3_dir/AppleSpi3Diag.sys" && -f "$spi3_dir/AppleSpi3Diag.cat" ]]; then
    mkdir -p "$work/spi3"
    cp "$spi3_dir/AppleSpi3Diag.inf" "$spi3_dir/AppleSpi3Diag.sys" "$spi3_dir/AppleSpi3Diag.cat" "$work/spi3/"
    have_spi3=1
fi
mkdir -p "$work/certs"
for cer in "$drivers_dir/cert/"*.cer(N); do
    cp -f "$cer" "$work/certs/"
done
certutil_bin=""
if [[ -n $install_wim && -f $install_wim ]]; then
    mkdir -p "$work/tools-extract"
    print "      Extracting certutil.exe from install.wim index $install_wim_index..."
    wimlib-imagex extract "$install_wim" "$install_wim_index" Windows/System32/certutil.exe \
        --preserve-dir-structure --dest-dir="$work/tools-extract" >/dev/null
    certutil_bin="$work/tools-extract/Windows/System32/certutil.exe"
fi
{
    print -r -- "add '$hal_dll' '\\Windows\\System32\\HalExtAppleInterruptController.dll'"
    print -r -- "add '$system_hive' '\\Windows\\System32\\config\\SYSTEM'"
    [[ -n $software_hive && -f $software_hive ]] && print -r -- "add '$software_hive' '\\Windows\\System32\\config\\SOFTWARE'"
    print -r -- "add '$work/runtime/winpeshl.ini' '\\Windows\\System32\\winpeshl.ini'"
    print -r -- "add '$work/runtime/aurora-j316s-install.cmd' '\\Windows\\System32\\aurora-j316s-install.cmd'"
    print -r -- "add '$work/nvme' '\\aurora\\drivers\\AppleNvme'"
    [[ $have_spi3 -eq 1 ]] && print -r -- "add '$work/spi3' '\\aurora\\drivers\\AppleSpi3Diag'"
    [[ -f $test_cer ]] && print -r -- "add '$work/certs' '\\aurora\\certs'"
    [[ -n $certutil_bin && -f $certutil_bin ]] && print -r -- "add '$certutil_bin' '\\Windows\\System32\\certutil.exe'"
} > "$work/runtime/wim-update.txt"

wimlib-imagex update "$boot_wim" 2 --check < "$work/runtime/wim-update.txt" >/dev/null
wimlib-imagex verify "$boot_wim" >/dev/null

# Verify readback from updated WIM.
mkdir -p "$work/readback"
readback_items=(
    Windows/System32/HalExtAppleInterruptController.dll
    Windows/System32/winpeshl.ini
    Windows/System32/aurora-j316s-install.cmd
    aurora/drivers/AppleNvme/AppleNvme.sys
    aurora/drivers/AppleNvme/AppleNvme.cat
)
[[ -f $test_cer ]] && readback_items+=(aurora/certs/aurora-j316s-test.cer)
wimlib-imagex extract "$boot_wim" 2 "${readback_items[@]}" \
    --preserve-dir-structure --dest-dir="$work/readback" >/dev/null
cmp -s "$hal_dll" "$work/readback/Windows/System32/HalExtAppleInterruptController.dll"
cmp -s "$nvme_sys" "$work/readback/aurora/drivers/AppleNvme/AppleNvme.sys"
cmp -s "$nvme_cat" "$work/readback/aurora/drivers/AppleNvme/AppleNvme.cat"
cmp -s "$work/runtime/winpeshl.ini" "$work/readback/Windows/System32/winpeshl.ini"
cmp -s "$work/runtime/aurora-j316s-install.cmd" "$work/readback/Windows/System32/aurora-j316s-install.cmd"
[[ -f $test_cer ]] && cmp -s "$test_cer" "$work/readback/aurora/certs/aurora-j316s-test.cer"

# 4. Patch a copy of the WinPE BCD for testsigning=Yes (16000049) and nointegritychecks=Yes (16000048).
print "[3/4] Patching WinPE BCD with testsigning=Yes and nointegritychecks=Yes..."
bcd_file="$work/bcd/bcd"
cp "$iso_boot_tree/efi/microsoft/boot/bcd" "$bcd_file"
chmod u+w "$bcd_file"
{
    for obj in '{7619dcc9-fafe-11d9-b411-000476eba25f}' '{9dea862c-5cdd-4e70-acc1-f32b344d4795}'; do
        print -r -- "cd \\Objects\\$obj\\Elements"
        print -r -- 'add 16000048'
        print -r -- 'cd 16000048'
        print -r -- 'setval 1'
        print -r -- 'Element'
        print -r -- 'hex:3:01'
        print -r -- 'cd ..'
        print -r -- 'add 16000049'
        print -r -- 'cd 16000049'
        print -r -- 'setval 1'
        print -r -- 'Element'
        print -r -- 'hex:3:01'
    done
    print -r -- 'commit'
    print -r -- 'quit'
} > "$work/runtime/patch-bcd.hivex"
hivexsh -w -f "$work/runtime/patch-bcd.hivex" "$bcd_file"

bcd_ts=$(printf 'cd \\Objects\\{7619dcc9-fafe-11d9-b411-000476eba25f}\\Elements\\16000049\nlsval\nquit\n' | hivexsh "$bcd_file")
print -r -- "$bcd_ts" | grep -Fq '"Element"=hex(3):01' || {
    print -u2 "ERROR: WinPE BCD testsigning readback failed: $bcd_ts"
    exit 3
}

# Always export standalone WINESP WinPE tree.
cp -f "$boot_wim" "$output_dir/winpe-esp/boot.wim"
cp -f "$bcd_file" "$output_dir/winpe-esp/bcd-winpe"
cp -f "$iso_boot_tree/boot/boot.sdi" "$output_dir/winpe-esp/boot.sdi"
cp -f "$iso_boot_tree/efi/boot/bootaa64.efi" "$output_dir/winpe-esp/bootaa64.efi"

if [[ $boot_wim_only -eq 1 ]]; then
    rm -rf "$work"
    print ""
    print "=== J316s WinPE ESP Tree Ready (--boot-wim-only) ==="
    shasum -a 256 "$output_dir/winpe-esp/boot.wim" "$output_dir/winpe-esp/bcd-winpe" "$output_dir/winpe-esp/boot.sdi" "$output_dir/winpe-esp/bootaa64.efi"
    exit 0
fi

# 5. Build FAT32 image, GPT wrapper, and NTASIRDK v2 appended form.
print "[4/4] Building the FAT RAMdisk (tools/build-winpe-fat-ramdisk.sh)..."
gpt_img="$output_dir/winpe-gpt.img"
appended_img="$output_dir/winpe-appended.img"
rm -f "$gpt_img" "$appended_img"
WINDOWS_SETUP_TREE="$iso_boot_tree" \
WINPE_BOOT_BCD="$bcd_file" \
WINPE_FAT_SLACK_MIB="$slack_mib" \
WINPE_APPENDED_OUTPUT="$appended_img" \
WINPE_FAT_TOOL="${WINPE_FAT_TOOL:-mtools}" \
    "$fat_builder" "$boot_wim" "$gpt_img"

rm -rf "$work"
print ""
print "=== J316s WinPE RAMdisk Build Complete ==="
shasum -a 256 "$boot_wim" "$gpt_img" "$appended_img"
