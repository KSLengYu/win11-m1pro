#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build the native macOS Chinese AppKit GUI installer app for J316s.
# Usage: ./build-macos-gui.sh [out-dir] [--arch arm64|x86_64|universal]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
INSTALLER_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
OUT_DIR="${1:-$SCRIPT_DIR/build}"
if [[ $# -ge 1 ]]; then shift; fi

ARCH="$(uname -m)"
while [[ $# -gt 0 ]]; do
  case "$1" in
    --arch) ARCH="${2:?missing --arch}"; shift 2 ;;
    *) echo "Unknown arg: $1" >&2; exit 2 ;;
  esac
done

APP_NAME="Aurora J316s 安装器.app"
EXEC_NAME="AuroraJ316sInstaller"
APP="$OUT_DIR/$APP_NAME"
WORK="$OUT_DIR/work"

rm -rf "$APP" "$WORK"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources/scripts" "$APP/Contents/Resources/zh-Hans.lproj" "$APP/Contents/Resources/en.lproj" "$WORK"

build_slice() {
  local slice_arch="$1"
  xcrun swiftc -O -parse-as-library \
    -target "${slice_arch}-apple-macosx13.0" \
    "$SCRIPT_DIR/Sources/InstallerGuiApp.swift" \
    -framework AppKit \
    -framework Foundation \
    -o "$WORK/${EXEC_NAME}-${slice_arch}"
}

if [[ "$ARCH" == "universal" ]]; then
  build_slice arm64
  build_slice x86_64
  xcrun lipo -create "$WORK/${EXEC_NAME}-arm64" "$WORK/${EXEC_NAME}-x86_64" -output "$APP/Contents/MacOS/$EXEC_NAME"
else
  build_slice "$ARCH"
  cp -f "$WORK/${EXEC_NAME}-${ARCH}" "$APP/Contents/MacOS/$EXEC_NAME"
fi
chmod 755 "$APP/Contents/MacOS/$EXEC_NAME"

# Embed stdlib Python CLI scripts cleanly inside Resources/scripts/.
for f in j316s-install.py firmware_extract.py recovery_stage.py uninstall.py manifest.j316s.json; do
  cp -f "$INSTALLER_DIR/$f" "$APP/Contents/Resources/scripts/"
done

printf '"CFBundleDisplayName" = "Aurora J316s 安装器";\n' > "$APP/Contents/Resources/zh-Hans.lproj/InfoPlist.strings"
printf '"CFBundleDisplayName" = "Aurora J316s 安装器";\n' > "$APP/Contents/Resources/en.lproj/InfoPlist.strings"

cat > "$APP/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleExecutable</key><string>${EXEC_NAME}</string>
  <key>CFBundleIdentifier</key><string>org.aurorasilicon.j316s.installer</string>
  <key>CFBundleName</key><string>Aurora J316s 安装器</string>
  <key>CFBundleDisplayName</key><string>Aurora J316s 安装器</string>
  <key>CFBundleDevelopmentRegion</key><string>zh-Hans</string>
  <key>CFBundleLocalizations</key><array><string>zh-Hans</string><string>en</string></array>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>0.1.0</string>
  <key>LSMinimumSystemVersion</key><string>13.0</string>
  <key>NSHighResolutionCapable</key><true/>
</dict></plist>
PLIST

chmod -R a+rX "$APP"
codesign --force --sign - "$APP"
codesign --verify --deep --strict "$APP"

HOST_ARCH="$(uname -m)"
if [[ "$ARCH" == "universal" || "$ARCH" == "$HOST_ARCH" ]]; then
  GOT_MODE="$("$APP/Contents/MacOS/$EXEC_NAME" --build-mode)"
  [[ "$GOT_MODE" == "gui" ]] || { echo "ERROR: unexpected --build-mode: $GOT_MODE" >&2; exit 1; }
fi

rm -rf "$WORK"
echo "Built & verified: $APP ($ARCH)"
