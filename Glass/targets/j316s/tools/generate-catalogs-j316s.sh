#!/bin/zsh
# SPDX-License-Identifier: MIT
# Generate Windows SHA-256 .cat catalogs for all 12 single-binary J316s drivers
# in a single throwaway QEMU ARM64 WinPE pass, then Authenticode-sign and verify them.
# Also runs non-fatal diagnostics for zh-CN diskpart byte-offset matching and certutil -addstore -f.
set -euo pipefail

usage() {
    cat <<'EOF'
Usage: generate-catalogs-j316s.sh [options]

Options:
  --drivers-dir PATH       Directory containing J316s driver subdirs and cert/ (required)
  --makecat PATH           Path to ARM64 makecat.exe (required)
  --base-boot-wim PATH     Source Windows 11 ARM64 boot.wim (index 2 = Setup) (required)
  --iso-boot-tree PATH     Directory containing efi/ and boot/ from Windows ISO (required)
  --work-dir PATH          Temporary working directory (required)
  --install-wim PATH       Optional install.wim to extract certutil.exe for smoke test
  --install-wim-index N    Image index in install.wim for certutil.exe (default: 3)
  --edk2-code PATH         EDK2 AArch64 firmware FD (default: /opt/homebrew/share/qemu/edk2-aarch64-code.fd)
  --test-pfx PATH          Test-signing PKCS#12 (default: <drivers-dir>/cert/aurora-j316s-test.pfx)
  --hal-pfx PATH           WDK HAL PKCS#12 (default: <drivers-dir>/cert/OEM_HAL_Extension_Test_Cert_2017.pfx)
  -h, --help               Show this help
EOF
}

script_dir=${0:A:h}
target_dir=${script_dir:h}
glass_dir=${target_dir:h:h}

drivers_dir=""
makecat_exe=""
base_boot_wim=""
iso_boot_tree=""
work_dir=""
install_wim=""
install_wim_index=3
edk2_code="/opt/homebrew/share/qemu/edk2-aarch64-code.fd"
test_pfx=""
hal_pfx=""

while (($# > 0)); do
    case "$1" in
        --drivers-dir)       drivers_dir=${2:?missing --drivers-dir}; shift 2 ;;
        --makecat)           makecat_exe=${2:?missing --makecat}; shift 2 ;;
        --base-boot-wim)     base_boot_wim=${2:?missing --base-boot-wim}; shift 2 ;;
        --iso-boot-tree)     iso_boot_tree=${2:?missing --iso-boot-tree}; shift 2 ;;
        --work-dir)          work_dir=${2:?missing --work-dir}; shift 2 ;;
        --install-wim)       install_wim=${2:?missing --install-wim}; shift 2 ;;
        --install-wim-index) install_wim_index=${2:?missing --install-wim-index}; shift 2 ;;
        --edk2-code)         edk2_code=${2:?missing --edk2-code}; shift 2 ;;
        --test-pfx)          test_pfx=${2:?missing --test-pfx}; shift 2 ;;
        --hal-pfx)           hal_pfx=${2:?missing --hal-pfx}; shift 2 ;;
        -h|--help)           usage; exit 0 ;;
        *)                   print -u2 "Unknown option: $1"; usage >&2; exit 2 ;;
    esac
done

for req_arg in drivers_dir makecat_exe base_boot_wim iso_boot_tree work_dir; do
    [[ -n ${(P)req_arg} ]] || { print -u2 "ERROR: --${req_arg//_/-} is required"; exit 2; }
done

[[ -n $test_pfx ]] || test_pfx="$drivers_dir/cert/aurora-j316s-test.pfx"
[[ -n $hal_pfx ]] || hal_pfx="$drivers_dir/cert/OEM_HAL_Extension_Test_Cert_2017.pfx"
test_cer="$drivers_dir/cert/aurora-j316s-test.cer"

wrap_tool="$glass_dir/tools/wrap-fat-ramdisk-gpt.py"
verify_tool="$glass_dir/tools/internal/driver/verify-catalog-hashes.py"

export PATH="/opt/homebrew/opt/dosfstools/sbin:/opt/homebrew/sbin:/opt/homebrew/bin:$PATH"
for cmd in qemu-system-aarch64 wimlib-imagex mkfs.fat mcopy osslsigncode python3; do
    command -v "$cmd" >/dev/null || { print -u2 "ERROR: required tool not found: $cmd"; exit 2; }
done

for f in \
    "$makecat_exe" \
    "$base_boot_wim" \
    "$iso_boot_tree/efi/boot/bootaa64.efi" \
    "$iso_boot_tree/boot/boot.sdi" \
    "$edk2_code" \
    "$test_pfx" \
    "$hal_pfx" \
    "$wrap_tool" \
    "$verify_tool"; do
    [[ -f $f ]] || { print -u2 "ERROR: missing required input: $f"; exit 2; }
done

rm -rf "$work_dir"
mkdir -p "$work_dir/stage/pkgs" "$work_dir/winpe/fat-root/sources" "$work_dir/out"

# 1. Stage all 12 single-binary J316s driver packages + CDF files.
#    AppleAgxWddm is intentionally skipped until its UMD DLLs are built.
cat_cmd="$work_dir/stage/run-makecat.cmd"
{
    print -r -- '@echo off'
    print -r -- 'setlocal EnableExtensions EnableDelayedExpansion'
    print -r -- 'set "D=%~d0"'
    print -r -- 'set "LOG=!D!\makecat.log"'
    print -r -- 'echo === Aurora J316s MakeCat Batch === >"!LOG!"'
    print -r -- 'set "RC=0"'
} > "$cat_cmd"

add_pkg() {
    local name=$1 inf=$2 bin=$3 catname=$4
    [[ -f "$drivers_dir/$name/$inf" ]] || { print -u2 "ERROR: missing $drivers_dir/$name/$inf"; exit 2; }
    [[ -f "$drivers_dir/$name/$bin" ]] || { print -u2 "ERROR: missing $drivers_dir/$name/$bin"; exit 2; }
    mkdir -p "$work_dir/stage/pkgs/$name"
    cp "$drivers_dir/$name/$inf" "$work_dir/stage/pkgs/$name/"
    cp "$drivers_dir/$name/$bin" "$work_dir/stage/pkgs/$name/"
    python3 - "$work_dir/stage/pkgs/$name/${catname%.cat}.cdf" "$catname" "$inf" "$bin" <<'PY'
from pathlib import Path
import sys
out, catname, inf, binfile = sys.argv[1:]
lines = [
    "[CatalogHeader]",
    f"Name={catname}",
    "ResultDir=.\\",
    "PublicVersion=0x00000001",
    "CatalogVersion=2",
    "HashAlgorithms=SHA256",
    "EncodingType=0x00010001",
    "CATATTR1=0x10010001:OSAttr:2:10.0_ARM64",
    "",
    "[CatalogFiles]",
    f"<HASH>{inf}={inf}",
    f"<HASH>{binfile}={binfile}",
]
Path(out).write_bytes(("\r\n".join(lines) + "\r\n").encode("ascii"))
PY
    {
        print -r -- "echo --- $name --- >>\"!LOG!\""
        print -r -- "pushd \"!D!\\pkgs\\$name\""
        print -r -- "\"!D!\\makecat.exe\" -v \"${catname%.cat}.cdf\" >>\"!LOG!\" 2>&1"
        print -r -- 'if errorlevel 1 set "RC=1"'
        print -r -- 'popd'
    } >> "$cat_cmd"
}

add_pkg AppleNvme AppleNvme.inf AppleNvme.sys AppleNvme.cat
add_pkg AppleSerial AppleSerial.inf AppleSerial.sys AppleSerial.cat
add_pkg AppleDart AppleDart.inf AppleDart.sys AppleDart.cat
add_pkg AppleSmcGpio AppleSmcGpio.inf AppleSmcGpio.sys AppleSmcGpio.cat
add_pkg AppleSmcBattery AppleSmcBattery.inf AppleSmcBattery.sys AppleSmcBattery.cat
add_pkg AppleSmcButtons AppleSmcButtons.inf AppleSmcButtons.sys AppleSmcButtons.cat
add_pkg AppleSmcSensors AppleSmcSensors.inf AppleSmcSensors.sys AppleSmcSensors.cat
add_pkg AppleKbdBacklight AppleKbdBacklight.inf AppleKbdBacklight.sys AppleKbdBacklight.cat
add_pkg AppleTypeC AppleTypeC.inf AppleTypeC.sys AppleTypeC.cat
add_pkg AppleDisplay AppleDisplay.inf AppleDisplay.sys AppleDisplay.cat
add_pkg AppleBcmWifi AppleBcmWifi.inf AppleBcmWifi.sys AppleBcmWifi.cat
add_pkg AicHal HalExtAppleInterruptController.inf HalExtAppleInterruptController.dll HalExtAppleInterruptController.cat

# Append non-fatal diagnostics for zh-CN diskpart byte-offset matching and certutil -addstore -f.
{
    print -r -- 'echo --- diag: diskpart offset check --- >>"!LOG!"'
    print -r -- '('
    print -r -- '  echo select disk 1'
    print -r -- '  echo select partition 1'
    print -r -- '  echo detail partition'
    print -r -- ') >"X:\dp-diag.txt"'
    print -r -- 'diskpart.exe /s "X:\dp-diag.txt" >"X:\dp-diag-out.txt" 2>&1'
    print -r -- 'type "X:\dp-diag-out.txt" >>"!LOG!"'
    print -r -- 'find.exe "1048576" "X:\dp-diag-out.txt" >nul 2>&1'
    print -r -- 'echo diag diskpart find 1048576 exit=!ERRORLEVEL! >>"!LOG!"'
    print -r -- 'echo --- diag: certutil -addstore -f --- >>"!LOG!"'
    print -r -- 'if exist "X:\Windows\System32\certutil.exe" ('
    print -r -- '  if exist "!D!\aurora-j316s-test.cer" ('
    print -r -- '    X:\Windows\System32\certutil.exe -addstore -f Root "!D!\aurora-j316s-test.cer" >>"!LOG!" 2>&1'
    print -r -- '    echo diag certutil Root exit=!ERRORLEVEL! >>"!LOG!"'
    print -r -- '    X:\Windows\System32\certutil.exe -addstore -f TrustedPublisher "!D!\aurora-j316s-test.cer" >>"!LOG!" 2>&1'
    print -r -- '    echo diag certutil TrustedPublisher exit=!ERRORLEVEL! >>"!LOG!"'
    print -r -- '  )'
    print -r -- ') else ('
    print -r -- '  echo diag certutil.exe not present in throwaway WinPE >>"!LOG!"'
    print -r -- ')'
    print -r -- 'echo !RC!>"!D!\makecat.result"'
    print -r -- 'wpeutil shutdown'
} >> "$cat_cmd"

# Convert batch file to CRLF.
python3 - "$cat_cmd" <<'PY'
from pathlib import Path
import sys
p = Path(sys.argv[1])
t = p.read_text(encoding="utf-8").replace("\r\n", "\n")
p.write_bytes(t.replace("\n", "\r\n").encode("utf-8"))
PY

cp "$makecat_exe" "$work_dir/stage/makecat.exe"
if [[ -f "${makecat_exe}.manifest" ]]; then
    cp "${makecat_exe}.manifest" "$work_dir/stage/makecat.exe.manifest"
elif [[ -f "${makecat_exe:h}/makecat.exe.manifest" ]]; then
    cp "${makecat_exe:h}/makecat.exe.manifest" "$work_dir/stage/makecat.exe.manifest"
fi
[[ -f $test_cer ]] && cp "$test_cer" "$work_dir/stage/aurora-j316s-test.cer"

# 2. Build 64 MiB FAT32 work disk (GPT-wrapped).
flat_work="$work_dir/work-flat.img"
mkfs.fat -F 32 -S 512 -a -g 64/32 --mbr=n -n CATWORK -C "$flat_work" 65536 >/dev/null
work_items=("$work_dir/stage/makecat.exe" "$work_dir/stage/run-makecat.cmd" "$work_dir/stage/pkgs")
[[ -f "$work_dir/stage/makecat.exe.manifest" ]] && work_items+=("$work_dir/stage/makecat.exe.manifest")
[[ -f "$work_dir/stage/aurora-j316s-test.cer" ]] && work_items+=("$work_dir/stage/aurora-j316s-test.cer")
MTOOLS_SKIP_CHECK=1 mcopy -s -i "$flat_work" "${work_items[@]}" ::/
python3 "$wrap_tool" --input "$flat_work" --output "$work_dir/work-gpt.img" --label CATWORK --partition-guid 4E544153-492D-4742-9414-000000000099 >/dev/null

# 3. Build minimal throwaway WinPE that finds run-makecat.cmd and executes it.
cat_boot_wim="$work_dir/winpe/boot.wim"
cp "$base_boot_wim" "$cat_boot_wim"
chmod u+w "$cat_boot_wim"

python3 - "$work_dir/winpe/winpeshl.ini" "$work_dir/winpe/launch-cat.cmd" <<'PY'
from pathlib import Path
import sys
Path(sys.argv[1]).write_bytes(b"[LaunchApps]\r\nX:\\Windows\\System32\\cmd.exe, /c X:\\Windows\\System32\\launch-cat.cmd\r\n")
cmd = "\r\n".join([
    "@echo off",
    "wpeinit",
    "for /L %%T in (1,1,10) do (",
    "  for %%D in (C D E F G H) do (",
    "    if exist \"%%D:\\run-makecat.cmd\" (",
    "      call \"%%D:\\run-makecat.cmd\"",
    "      wpeutil shutdown",
    "      exit /b 0",
    "    )",
    "  )",
    "  ping -n 2 127.0.0.1 >nul",
    ")",
    "wpeutil shutdown",
]) + "\r\n"
Path(sys.argv[2]).write_bytes(cmd.encode("ascii"))
PY

certutil_bin=""
if [[ -n $install_wim && -f $install_wim ]]; then
    mkdir -p "$work_dir/tools-extract"
    print "Extracting certutil.exe from install.wim index $install_wim_index for smoke test..."
    wimlib-imagex extract "$install_wim" "$install_wim_index" Windows/System32/certutil.exe \
        --preserve-dir-structure --dest-dir="$work_dir/tools-extract" >/dev/null
    certutil_bin="$work_dir/tools-extract/Windows/System32/certutil.exe"
fi

{
    print -r -- "add '$work_dir/winpe/winpeshl.ini' '\\Windows\\System32\\winpeshl.ini'"
    print -r -- "add '$work_dir/winpe/launch-cat.cmd' '\\Windows\\System32\\launch-cat.cmd'"
    [[ -n $certutil_bin && -f $certutil_bin ]] && print -r -- "add '$certutil_bin' '\\Windows\\System32\\certutil.exe'"
} | wimlib-imagex update "$cat_boot_wim" 2 --check >/dev/null

cp -R "$iso_boot_tree/efi" "$work_dir/winpe/fat-root/efi"
cp -R "$iso_boot_tree/boot" "$work_dir/winpe/fat-root/boot"
chmod -R u+w "$work_dir/winpe/fat-root"
cp "$work_dir/winpe/fat-root/efi/boot/bootaa64.efi" "$work_dir/winpe/fat-root/efi/microsoft/boot/bootmgfw.efi"
cp "$cat_boot_wim" "$work_dir/winpe/fat-root/sources/boot.wim"

flat_pe="$work_dir/winpe-flat.img"
mkfs.fat -F 32 -S 512 -a -g 64/32 --mbr=n -n CATPE -C "$flat_pe" $((752 * 1024)) >/dev/null
MTOOLS_SKIP_CHECK=1 mcopy -s -i "$flat_pe" "$work_dir/winpe/fat-root/efi" "$work_dir/winpe/fat-root/boot" "$work_dir/winpe/fat-root/sources" ::/
python3 "$wrap_tool" --input "$flat_pe" --output "$work_dir/winpe-gpt.img" --label CATPE >/dev/null

# 4. Run QEMU ARM64 HVF to execute MakeCat for all 12 packages.
print "Running QEMU ARM64 MakeCat batch (12 drivers)..."
truncate -s 67108864 "$work_dir/efivars.fd"
qemu-system-aarch64 \
    -M virt,highmem=on -accel hvf -cpu host -smp 4 -m 4096 \
    -drive if=pflash,format=raw,readonly=on,file="$edk2_code" \
    -drive if=pflash,format=raw,file="$work_dir/efivars.fd" \
    -device ramfb -device qemu-xhci -device usb-kbd \
    -drive id=pe,if=none,format=raw,readonly=on,file="$work_dir/winpe-gpt.img" \
    -device nvme,drive=pe,serial=CATPE001,bootindex=1 \
    -drive id=cw,if=none,format=raw,file="$work_dir/work-gpt.img" \
    -device nvme,drive=cw,serial=CATWK001 \
    -display none -serial "file:$work_dir/serial.log" -no-reboot

# 5. Extract FAT partition from work-gpt.img (partition starts at offset 2048*512 = 1048576).
print "Extracting generated .cat files and signing with osslsigncode..."
MTOOLS_SKIP_CHECK=1 mcopy -i "$work_dir/work-gpt.img@@1048576" ::/makecat.result ::/makecat.log "$work_dir/out/"
cat "$work_dir/out/makecat.log"
rc=$(tr -d '\r\n[:space:]' < "$work_dir/out/makecat.result")
[[ $rc == "0" ]] || { print -u2 "ERROR: MakeCat failed with exit code $rc"; exit 3; }

sign_and_verify() {
    local name=$1 inf=$2 bin=$3 catname=$4 pfx=$5 extra_time=${6:-}
    MTOOLS_SKIP_CHECK=1 mcopy -i "$work_dir/work-gpt.img@@1048576" "::/pkgs/$name/$catname" "$work_dir/out/$catname.unsigned"
    rm -f "$work_dir/out/$catname"
    local -a sign_args=(sign -pkcs12 "$pfx" -pass "" -h sha256)
    [[ -n $extra_time ]] && sign_args+=(-time "$extra_time")
    sign_args+=(-n "Aurora Silicon $name catalog" -in "$work_dir/out/$catname.unsigned" -out "$work_dir/out/$catname")
    osslsigncode "${sign_args[@]}" >/dev/null
    cp -f "$work_dir/out/$catname" "$drivers_dir/$name/$catname"
    python3 "$verify_tool" "$drivers_dir/$name/$catname" "$drivers_dir/$name/$inf" "$drivers_dir/$name/$bin"
}

for drv in AppleNvme AppleSerial AppleDart AppleSmcGpio AppleSmcBattery AppleSmcButtons AppleSmcSensors AppleKbdBacklight AppleTypeC AppleDisplay AppleBcmWifi; do
    sign_and_verify "$drv" "${drv}.inf" "${drv}.sys" "${drv}.cat" "$test_pfx"
done
sign_and_verify AicHal HalExtAppleInterruptController.inf HalExtAppleInterruptController.dll HalExtAppleInterruptController.cat "$hal_pfx" 1785903600

print "All 12 J316s driver catalogs generated, signed, and verified!"
