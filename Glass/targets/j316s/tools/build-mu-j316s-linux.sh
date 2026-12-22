#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build MACBOOKPRO16LATE2021_EFI.fd for J316s (M1 Pro) on Linux or Windows WSL2 (e.g. Legion 5 Pro 16IAX10).
set -euo pipefail

usage() {
    cat <<'EOF'
Usage: build-mu-j316s-linux.sh [options]

Options:
  --mu-dir PATH      Path to patched mu checkout (default: <Aurora-M1Pro>/mu)
  --out-dir PATH     Output directory for FD + SHA256 (default: <Aurora-M1Pro>/dist/mu)
  --gpu              Build j316s-gpu profile (enables NTAS0024 WDDM GPU/DCP ACPI from mu#53)
  --full-audio       Build j316s-full-audio profile (outputs MACBOOKPRO16LATE2021_EFI_full_audio.fd)
  --target MODE      Build target: RELEASE (default) or DEBUG
  --skip-submodules  Skip Tools/setup-build.sh and stuart --setup/--update
  -h, --help         Show this help
EOF
}

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
kit_dir=$(cd -- "$script_dir/../../../.." && pwd)
mu_dir="$kit_dir/mu"
out_dir="$kit_dir/dist/mu"
device="j316s"
out_name="MACBOOKPRO16LATE2021_EFI.fd"
target="RELEASE"
skip_submodules=0

while (($# > 0)); do
    case "$1" in
        --mu-dir)          mu_dir="$2"; shift 2 ;;
        --out-dir)         out_dir="$2"; shift 2 ;;
        --gpu)             device="j316s-gpu"; shift ;;
        --full-audio)      device="j316s-full-audio"; out_name="MACBOOKPRO16LATE2021_EFI_full_audio.fd"; shift ;;
        --target)          target="$2"; shift 2 ;;
        --skip-submodules) skip_submodules=1; shift ;;
        -h|--help)         usage; exit 0 ;;
        *)                 echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done

if [[ "$(uname -s)" != "Linux" ]]; then
    echo "ERROR: Run this script on Linux or Windows WSL2 (Project Mu stuart BaseTools are Linux/Windows only)." >&2
    exit 1
fi

for tool in python3 git clang lld iasl nasm; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "ERROR: Missing required tool: $tool" >&2
        echo "Install prerequisites (Ubuntu/WSL2): sudo apt-get install build-essential clang llvm lld acpica-tools nasm python3-venv python3-pip git uuid-dev" >&2
        exit 1
    fi
done

cd "$mu_dir"
if [[ ! -f Platform/MacBookPro16Late2021Pkg/AcpiTables/DSDT.asl ]]; then
    echo "ERROR: mu tree does not appear to have mu#52 applied (missing MacBookPro16Late2021Pkg/AcpiTables/DSDT.asl)." >&2
    exit 1
fi

if [[ ! -x .venv/bin/python ]]; then
    python3 -m venv .venv
fi
.venv/bin/python -m pip install --disable-pip-version-check -q -r pip-requirements.txt

if [[ $skip_submodules -eq 0 ]]; then
    bash Tools/setup-build.sh
    .venv/bin/python Platform/MacBookPro16Late2021Pkg/PlatformBuild.py --setup
    .venv/bin/python Platform/MacBookPro16Late2021Pkg/PlatformBuild.py --update
fi

echo "Building MacBookPro16Late2021Pkg (NTASI_MU_DEVICE=$device, TARGET=$target)..."
NTASI_MU_DEVICE="$device" .venv/bin/python Platform/MacBookPro16Late2021Pkg/PlatformBuild.py \
    "TARGET=$target"

fd_src=$(find Build/MacBookPro16Late2021Pkg -name "MACBOOKPRO16LATE2021_EFI.fd" -print -quit || true)
if [[ -z $fd_src ]]; then
    fd_src=$(find Build -name "MACBOOKPRO16LATE2021_EFI.fd" -print -quit || true)
fi
if [[ -z $fd_src || ! -f $fd_src ]]; then
    echo "ERROR: Build completed but MACBOOKPRO16LATE2021_EFI.fd was not found under Build/." >&2
    exit 1
fi

mkdir -p "$out_dir"
cp "$fd_src" "$out_dir/$out_name"
sha256sum "$out_dir/$out_name" | tee "$out_dir/${out_name}.sha256"
echo "Done: $out_dir/$out_name"
