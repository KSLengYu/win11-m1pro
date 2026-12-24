#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Assemble a SHA-256-manifested offline J316s Windows 11 ARM64 installer bundle.
# Hard-blocks any leaked private key/cert files (.pfx / .p12 / .key / .pem).
set -euo pipefail

usage() {
  cat <<'EOF'
Usage: build-bundle-j316s.sh [options]

Required:
  --drivers-dir PATH         Directory containing signed J316s drivers (and optional cert/)
  --aura-dir PATH            Directory with aura-stage1.bin, aura-stage1-boot.macho, aura-windows-esp-stage2.bin
  --mu-fd PATH               Path to MACBOOKPRO16LATE2021_EFI.fd
  --out PATH                 Output bundle directory (must NOT be inside tracked git source tree)

Optional:
  --tools-dir PATH           Directory containing compiled Windows helper executables
  --winpe-dir PATH           Directory containing boot.wim, bcd-winpe, boot.sdi, bootaa64.efi
  --recovery-app PATH        Prebuilt signed "Aurora J316s 引导安装器.app"
  --build-recovery-app       Build arm64 1TR recovery app automatically during packaging
  --iso PATH                 Optional Windows 11 ARM64 ISO or install.wim to bundle
  --stage2-flags STR         Stage 2 build flags metadata (default: "--touchid --winsleep")
  --allow-incomplete-drivers Pass through warnings if test/partial drivers are used
  --force                    Overwrite an existing output directory
  -h, --help                 Show this help
EOF
}

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

DRIVERS_DIR=""
AURA_DIR=""
MU_FD=""
OUT_DIR=""
TOOLS_DIR=""
WINPE_DIR=""
RECOVERY_APP=""
BUILD_RECOVERY=0
ISO_PATH=""
STAGE2_FLAGS="--touchid --winsleep"
ALLOW_INCOMPLETE=0
FORCE=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --drivers-dir) DRIVERS_DIR="${2:?missing --drivers-dir}"; shift 2 ;;
    --aura-dir) AURA_DIR="${2:?missing --aura-dir}"; shift 2 ;;
    --mu-fd) MU_FD="${2:?missing --mu-fd}"; shift 2 ;;
    --out) OUT_DIR="${2:?missing --out}"; shift 2 ;;
    --tools-dir) TOOLS_DIR="${2:?missing --tools-dir}"; shift 2 ;;
    --winpe-dir) WINPE_DIR="${2:?missing --winpe-dir}"; shift 2 ;;
    --recovery-app) RECOVERY_APP="${2:?missing --recovery-app}"; shift 2 ;;
    --build-recovery-app) BUILD_RECOVERY=1; shift ;;
    --iso) ISO_PATH="${2:?missing --iso}"; shift 2 ;;
    --stage2-flags) STAGE2_FLAGS="${2:?missing --stage2-flags}"; shift 2 ;;
    --allow-incomplete-drivers) ALLOW_INCOMPLETE=1; shift ;;
    --force) FORCE=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown arg: $1" >&2; usage >&2; exit 2 ;;
  esac
done

for req in DRIVERS_DIR AURA_DIR MU_FD OUT_DIR; do
  if [[ -z "${!req}" ]]; then
    echo "ERROR: missing required argument for $req" >&2
    exit 2
  fi
done

[[ -d "$DRIVERS_DIR" ]] || { echo "ERROR: drivers-dir not found: $DRIVERS_DIR" >&2; exit 2; }
[[ -d "$AURA_DIR" ]] || { echo "ERROR: aura-dir not found: $AURA_DIR" >&2; exit 2; }
[[ -f "$MU_FD" ]] || { echo "ERROR: mu-fd not found: $MU_FD" >&2; exit 2; }

for req_aura in aura-stage1.bin aura-stage1-boot.macho aura-windows-esp-stage2.bin; do
  [[ -f "$AURA_DIR/$req_aura" ]] || { echo "ERROR: missing $AURA_DIR/$req_aura" >&2; exit 2; }
done

# 1. Refuse writing bundle into tracked git source tree (allow dist/ or outside repo).
OUT_ABS="$(python3 -c 'import os,sys; print(os.path.realpath(sys.argv[1]))' "$OUT_DIR")"
REPO_ABS="$(python3 -c 'import os,sys; print(os.path.realpath(sys.argv[1]))' "$REPO_ROOT")"
if [[ "$OUT_ABS" == "$REPO_ABS"* && "$OUT_ABS" != "$REPO_ABS/dist"* ]]; then
  echo "REFUSING: --out ($OUT_ABS) is inside the tracked git repo; write to dist/ or outside repo." >&2
  exit 2
fi

# 2. Hard-block any private key/cert files in drivers-dir (excluding cert/ which is filtered separately).
LEAKED="$(find "$DRIVERS_DIR" -type f \( -iname '*.pfx' -o -iname '*.p12' -o -iname '*.key' -o -iname '*.pem' \) 2>/dev/null || true)"
if [[ -n "$LEAKED" ]]; then
  echo "REFUSING: private key/certificate file(s) detected in --drivers-dir (must NEVER be bundled):" >&2
  echo "$LEAKED" >&2
  exit 3
fi

if [[ -e "$OUT_ABS" ]]; then
  if [[ "$FORCE" -eq 1 ]]; then
    rm -rf "$OUT_ABS"
  else
    echo "ERROR: output path already exists: $OUT_ABS (pass --force to overwrite)" >&2
    exit 2
  fi
fi

mkdir -p "$OUT_ABS/drivers" "$OUT_ABS/aura" "$OUT_ABS/mu" "$OUT_ABS/scripts" "$OUT_ABS/tools"

# 3. Copy drivers cleanly (never copy private keys/certs).
rsync -rt --no-o --no-g --no-p \
  --exclude='._*' --exclude='.DS_Store' \
  --exclude='*.pfx' --exclude='*.p12' --exclude='*.key' --exclude='*.pem' \
  "$DRIVERS_DIR/" "$OUT_ABS/drivers/"

# 4. Copy Aura Stage 1/2 and Mu FD.
cp -f "$AURA_DIR/aura-stage1.bin" "$OUT_ABS/aura/"
cp -f "$AURA_DIR/aura-stage1-boot.macho" "$OUT_ABS/aura/"
cp -f "$AURA_DIR/aura-windows-esp-stage2.bin" "$OUT_ABS/aura/"
cp -f "$MU_FD" "$OUT_ABS/mu/MACBOOKPRO16LATE2021_EFI.fd"

# 5. Copy optional tools, WinPE tree, ISO, and Recovery app.
if [[ -n "$TOOLS_DIR" && -d "$TOOLS_DIR" ]]; then
  rsync -rt --no-o --no-g --no-p --exclude='._*' --exclude='.DS_Store' "$TOOLS_DIR/" "$OUT_ABS/tools/"
fi
for helper in \
  "$REPO_ROOT/tools/NotchGuard.cs" \
  "$REPO_ROOT/tools/fix-fonts.ps1" \
  "$REPO_ROOT/tools/fix-notch-and-power.ps1" \
  "$REPO_ROOT/tools/j316s-brightness-ctl.ps1"; do
  [[ -f "$helper" ]] && cp -f "$helper" "$OUT_ABS/tools/"
done

if [[ -n "$WINPE_DIR" && -d "$WINPE_DIR" ]]; then
  mkdir -p "$OUT_ABS/winpe"
  rsync -rt --no-o --no-g --no-p --exclude='._*' --exclude='.DS_Store' "$WINPE_DIR/" "$OUT_ABS/winpe/"
fi

if [[ -n "$ISO_PATH" ]]; then
  [[ -e "$ISO_PATH" ]] || { echo "ERROR: --iso not found: $ISO_PATH" >&2; exit 2; }
  mkdir -p "$OUT_ABS/iso"
  cp -f "$ISO_PATH" "$OUT_ABS/iso/$(basename "$ISO_PATH")"
fi

if [[ "$BUILD_RECOVERY" -eq 1 ]]; then
  mkdir -p "$OUT_ABS/recovery-app"
  bash "$SCRIPT_DIR/recovery-app/build-recovery-app.sh" recovery "$OUT_ABS/recovery-app" --arch arm64
elif [[ -n "$RECOVERY_APP" && -d "$RECOVERY_APP" ]]; then
  mkdir -p "$OUT_ABS/recovery-app"
  ditto "$RECOVERY_APP" "$OUT_ABS/recovery-app/$(basename "$RECOVERY_APP")"
fi

# 6. Copy installer & helper scripts + generate fresh j316s-firstboot.ps1.
for f in \
  "$SCRIPT_DIR/j316s-install.py" \
  "$SCRIPT_DIR/firmware_extract.py" \
  "$SCRIPT_DIR/recovery_stage.py" \
  "$SCRIPT_DIR/uninstall.py" \
  "$SCRIPT_DIR/manifest.j316s.json" \
  "$REPO_ROOT/Glass/targets/j316s/tools/prepare-disk-j316s.sh" \
  "$REPO_ROOT/Glass/targets/j316s/tools/compose-winmu-stage2.py" \
  "$REPO_ROOT/Glass/targets/j316s/winpe/unattend.xml" \
  "$REPO_ROOT/Glass/targets/j316s/winpe/SetupComplete.cmd" \
  "$REPO_ROOT/Glass/targets/j316s/winpe/aurora-j316s-install.cmd" \
  "$REPO_ROOT/aura/tools/fill_stage1_config.py" \
  "$REPO_ROOT/aura/tools/macho_boot_object.py" \
  "$REPO_ROOT/aura/tools/recovery/enroll-stage1.sh"; do
  [[ -f "$f" ]] && cp -f "$f" "$OUT_ABS/scripts/"
done
python3 "$SCRIPT_DIR/j316s-install.py" generate-postboot --out "$OUT_ABS/scripts/j316s-firstboot.ps1"

# 7. Strip macOS metadata sidecars and perform post-copy secret scan.
find "$OUT_ABS" \( -name '._*' -o -name '.DS_Store' \) -delete 2>/dev/null || true
POST_LEAK="$(find "$OUT_ABS" -type f \( -iname '*.pfx' -o -iname '*.p12' -o -iname '*.key' -o -iname '*.pem' \) 2>/dev/null || true)"
if [[ -n "$POST_LEAK" ]]; then
  echo "CRITICAL: secret file(s) found inside output bundle; aborting and removing $OUT_ABS" >&2
  echo "$POST_LEAK" >&2
  rm -rf "$OUT_ABS"
  exit 3
fi

# 8. Emit bundle-manifest.json and SHA256SUMS.txt.
python3 - "$OUT_ABS" "$STAGE2_FLAGS" <<'PY'
import hashlib, json, sys
from pathlib import Path

root = Path(sys.argv[1]).resolve()
stage2_flags = sys.argv[2].split()
files = []
sha_lines = []

for p in sorted(root.rglob("*")):
    if not p.is_file():
        continue
    rel = p.relative_to(root).as_posix()
    if rel in ("bundle-manifest.json", "SHA256SUMS.txt"):
        continue
    h = hashlib.sha256()
    with p.open("rb") as fh:
        while True:
            chunk = fh.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    digest = h.hexdigest()
    files.append({"path": rel, "size": p.stat().st_size, "sha256": digest})
    sha_lines.append(f"{digest}  {rel}")

manifest = {
    "schema": "aurora.bundle.j316s.v1",
    "target": {"model": "MacBookPro18,1", "board": "J316s", "soc": "T6000"},
    "stage2_flags": stage2_flags,
    "files": files,
}
(root / "bundle-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
(root / "SHA256SUMS.txt").write_text("\n".join(sha_lines) + "\n", encoding="utf-8")
print(f"Wrote bundle-manifest.json and SHA256SUMS.txt ({len(files)} files)")
PY

# 9. End-to-end verification using j316s-install.py verify-bundle.
if [[ "$ALLOW_INCOMPLETE" -eq 0 ]]; then
  python3 "$SCRIPT_DIR/j316s-install.py" verify-bundle --bundle-dir "$OUT_ABS"
else
  python3 "$SCRIPT_DIR/j316s-install.py" verify-bundle --bundle-dir "$OUT_ABS" || true
fi

echo "Bundle ready: $OUT_ABS"
