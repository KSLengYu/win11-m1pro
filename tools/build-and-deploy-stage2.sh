#!/bin/zsh
# SPDX-License-Identifier: MIT
# Build aura standalone ESP Stage 2 on macOS and optionally push stage2.bin
# into the target Windows ESP over SSH (mountvol S: /S).
#
# Environment variables:
#   AURORA_ROOT   Monorepo root containing aura/, Glass/, and dist/ (default: repo root)
#   AURORA_TOOLS  Directory containing llvm/bin, cargo, rustup, and tmp (required)
#   AURORA_SPARSE Optional sparsebundle path to attach if AURORA_TOOLS/llvm/bin is missing
#   ESP_PARTUUID  Lowercase GPT PARTUUID of the target WINESP partition (required to compose stage2.bin)
#   MU_PATH       ESP-relative path to Mu FD (default: EFI/Aurora/MACBOOKPRO16LATE2021_EFI.fd)
#   WINDOWS_TOUCHID Set to 1 to enable T6000/J316s Touch ID SEP handoff (default: 0)
#   SSH_HOST      SSH host alias or user@host for deploy (required unless --build-only)
#   BACKUP_DIR    Optional backup directory for built artifacts
set -euo pipefail

SCRIPT_DIR=${0:A:h}
ROOT="${AURORA_ROOT:-${SCRIPT_DIR:h}}"
TOOLS="${AURORA_TOOLS:-}"
SPARSE="${AURORA_SPARSE:-}"
ESP_PARTUUID="${ESP_PARTUUID:-}"
MU_PATH="${MU_PATH:-EFI/Aurora/MACBOOKPRO16LATE2021_EFI.fd}"
WINDOWS_TOUCHID="${WINDOWS_TOUCHID:-0}"
WINSLEEP="${WINSLEEP:-0}"
SSH_HOST="${SSH_HOST:-}"
BACKUP_DIR="${BACKUP_DIR:-}"
DEPLOY=1

usage() {
    cat <<EOF
Usage: $0 [--build-only] [--touchid] [--winsleep] [--root PATH] [--tools PATH] [--sparse PATH]
          [--esp-partuuid UUID] [--mu-path PATH] [--ssh-host HOST] [--backup-dir PATH]
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-only)   DEPLOY=0; shift ;;
        --touchid)      WINDOWS_TOUCHID=1; shift ;;
        --winsleep)     WINSLEEP=1; shift ;;
        --root)         ROOT="$2"; shift 2 ;;
        --tools)        TOOLS="$2"; shift 2 ;;
        --sparse)       SPARSE="$2"; shift 2 ;;
        --esp-partuuid) ESP_PARTUUID="$2"; shift 2 ;;
        --mu-path)      MU_PATH="$2"; shift 2 ;;
        --ssh-host)     SSH_HOST="$2"; shift 2 ;;
        --backup-dir)   BACKUP_DIR="$2"; shift 2 ;;
        -h|--help)      usage; exit 0 ;;
        *) print -u2 "unknown arg: $1"; usage; exit 2 ;;
    esac
done

[[ -n "$TOOLS" ]] || { print -u2 "Missing AURORA_TOOLS / --tools"; exit 1; }
[[ -n "$ESP_PARTUUID" ]] || { print -u2 "Missing ESP_PARTUUID / --esp-partuuid"; exit 1; }
if [[ $DEPLOY -eq 1 && -z "$SSH_HOST" ]]; then
    print -u2 "Missing SSH_HOST / --ssh-host (or pass --build-only)"
    exit 1
fi

if [[ ! -d "$TOOLS/llvm/bin" ]]; then
    [[ -n "$SPARSE" && -d "$SPARSE" ]] || { print -u2 "Missing $TOOLS/llvm/bin (and AURORA_SPARSE not set or missing)"; exit 1; }
    hdiutil attach "$SPARSE"
fi

export TMPDIR="$TOOLS/tmp"
export CARGO_HOME="$TOOLS/cargo"
export RUSTUP_HOME="$TOOLS/rustup"
export PATH="$TOOLS/llvm/bin:$TOOLS/cargo/bin:$PATH"

mkdir -p "$TMPDIR" "$TOOLS/aura-work" "$ROOT/dist/aura/j316s-standalone"
rsync -a --delete --exclude='.venv' --exclude='build' "$ROOT/aura/" "$TOOLS/aura-work/"

echo "=== Building aura ESP Stage 2 ==="
make -C "$TOOLS/aura-work" -j1 \
    TOOLCHAIN="$TOOLS/llvm/bin/" \
    LLDDIR="$TOOLS/llvm/bin/" \
    RELEASE=1 WINDOWS=1 CHAINLOADING=1 ESP_STAGE2=1 LAB_PROXY=1 FILE_LIMIT=0x200000 \
    WINDOWS_TOUCHID="$WINDOWS_TOUCHID" \
    build-cfg build-tag
make -C "$TOOLS/aura-work" -j"$(sysctl -n hw.ncpu)" \
    TOOLCHAIN="$TOOLS/llvm/bin/" \
    LLDDIR="$TOOLS/llvm/bin/" \
    RELEASE=1 WINDOWS=1 CHAINLOADING=1 ESP_STAGE2=1 LAB_PROXY=1 FILE_LIMIT=0x200000 \
    WINDOWS_TOUCHID="$WINDOWS_TOUCHID" \
    build/aura.bin

cp -f "$TOOLS/aura-work/build/aura.bin" "$ROOT/dist/aura/aura-windows-esp-stage2.bin"
rm -f "$ROOT/dist/aura/j316s-standalone/stage2.bin" "$ROOT/dist/aura/j316s-standalone/stage2.bin.json"

compose_args=(
    --aura-stage2 "$ROOT/dist/aura/aura-windows-esp-stage2.bin"
    --esp-partuuid "$ESP_PARTUUID"
    --mu-path "$MU_PATH"
    --output "$ROOT/dist/aura/j316s-standalone/stage2.bin"
)
if [[ "$WINSLEEP" == "1" ]]; then
    compose_args+=(--winsleep)
fi
python3 "$ROOT/Glass/targets/j316s/tools/compose-winmu-stage2.py" "${compose_args[@]}"

S2_SHA=$(shasum -a 256 "$ROOT/dist/aura/j316s-standalone/stage2.bin" | awk '{print $1}')
echo "stage2.bin sha256: $S2_SHA"

if [[ -n "$BACKUP_DIR" ]]; then
    mkdir -p "$BACKUP_DIR/aura/j316s-standalone"
    COPYFILE_DISABLE=1 cp -p "$ROOT/dist/aura/aura-windows-esp-stage2.bin" "$BACKUP_DIR/aura/"
    COPYFILE_DISABLE=1 cp -p "$ROOT/dist/aura/j316s-standalone/stage2.bin" "$ROOT/dist/aura/j316s-standalone/stage2.bin.json" "$BACKUP_DIR/aura/j316s-standalone/"
fi

if [[ $DEPLOY -eq 0 ]]; then
    echo "Build complete (--build-only)."
    exit 0
fi

PS_TMP="$TOOLS/tmp/update-stage2.ps1"
cat > "$PS_TMP" <<EOF
\$ErrorActionPreference = 'Stop'
\$expected = '$S2_SHA'.ToLowerInvariant()
\$mountedByUs = \$false
if (-not (Test-Path 'S:\aurora\stage2.bin')) {
    & mountvol S: /S | Out-Null
    \$mountedByUs = \$true
}
try {
    if (-not (Test-Path 'S:\aurora\stage2.bin') -or -not (Test-Path 'S:\EFI\Aurora\MACBOOKPRO16LATE2021_EFI.fd')) {
        throw 'S: does not appear to be WINESP (missing aurora\stage2.bin or Mu FD)'
    }
    Copy-Item -LiteralPath 'C:\Aurora\stage2.bin' -Destination 'S:\aurora\stage2.bin' -Force
    Copy-Item -LiteralPath 'C:\Aurora\stage2.bin.json' -Destination 'S:\aurora\stage2.bin.json' -Force
    \$actual = (Get-FileHash -Algorithm SHA256 -LiteralPath 'S:\aurora\stage2.bin').Hash.ToLowerInvariant()
    if (\$actual -ne \$expected) {
        throw "SHA256 mismatch: expected \$expected got \$actual"
    }
    Write-Host "OK: S:\aurora\stage2.bin verified (\$actual)"
    Write-Host ("nvram_a=" + (Test-Path 'S:\EFI\Aurora\nvram_a.bin') + " nvram_b=" + (Test-Path 'S:\EFI\Aurora\nvram_b.bin'))
} finally {
    if (\$mountedByUs) {
        & mountvol S: /D | Out-Null
    }
}
EOF

echo "=== Deploying to WINESP via ssh $SSH_HOST ==="
scp "$ROOT/dist/aura/j316s-standalone/stage2.bin" "$ROOT/dist/aura/j316s-standalone/stage2.bin.json" "$PS_TMP" "${SSH_HOST}:C:/Aurora/"
ssh -o BatchMode=yes "$SSH_HOST" "powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\Aurora\update-stage2.ps1"
echo "Done. Reboot $SSH_HOST to apply."
