#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build and strictly validate the pure AppKit 1TR recovery app for J316s.
# Usage:
#   ./build-recovery-app.sh [recovery|preview] [out-dir] [--arch arm64|x86_64|universal]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MODE="${1:-recovery}"
OUT_DIR="${2:-$SCRIPT_DIR/build-$MODE}"
shift $(( $# >= 1 ? 1 : 0 ))
shift $(( $# >= 1 ? 1 : 0 ))

ARCH=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --arch) ARCH="${2:?missing --arch}"; shift 2 ;;
    *) echo "Unknown arg: $1" >&2; exit 2 ;;
  esac
done

if [[ "$MODE" != "recovery" && "$MODE" != "preview" ]]; then
  echo "Usage: $0 [recovery|preview] [out-dir] [--arch arm64|x86_64|universal]" >&2
  exit 2
fi

if [[ -z "$ARCH" ]]; then
  if [[ "$MODE" == "recovery" ]]; then
    ARCH="arm64"
  else
    ARCH="$(uname -m)"
  fi
fi

APP_NAME="Aurora J316s 引导安装器.app"
EXEC_NAME="AuroraJ316sRecovery"
APP="$OUT_DIR/$APP_NAME"
WORK="$OUT_DIR/work"

# 1. Source-level check: forbid frameworks unavailable in older 1TR stubs.
if grep -REn '^[[:space:]]*import[[:space:]]+(SwiftUI|Combine|CryptoKit|CryptoTokenKit)' "$SCRIPT_DIR/Sources"; then
  echo "ERROR: Recovery sources import a framework unavailable in 1TR Recovery" >&2
  exit 1
fi

rm -rf "$APP" "$WORK"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources/en.lproj" "$APP/Contents/Resources/zh-Hans.lproj" "$WORK"

SWIFT_FLAGS=(-O -parse-as-library -import-objc-header "$SCRIPT_DIR/Native/Authorization.h")
if [[ "$MODE" == "preview" ]]; then
  SWIFT_FLAGS+=(-D J316S_RECOVERY_PREVIEW)
else
  SWIFT_FLAGS+=(-D J316S_RECOVERY_RECOVERY)
fi

build_slice() {
  local slice_arch="$1"
  local target="${slice_arch}-apple-macosx13.0"
  local auth_obj="$WORK/Authorization-${slice_arch}.o"
  local bin_out="$WORK/${EXEC_NAME}-${slice_arch}"

  xcrun clang -O2 -Wall -Wextra -Werror \
    -target "$target" \
    -mmacosx-version-min=13.0 \
    -c "$SCRIPT_DIR/Native/Authorization.c" \
    -o "$auth_obj"

  xcrun swiftc \
    -target "$target" \
    "${SWIFT_FLAGS[@]}" \
    "$SCRIPT_DIR/Sources/RecoveryCore.swift" \
    "$SCRIPT_DIR/Sources/RecoveryApp.swift" \
    "$auth_obj" \
    -framework AppKit \
    -framework Foundation \
    -o "$bin_out"

  # 2. Strict linkage audit against 1TR macOS 13.5 stub constraints.
  local deps
  deps="$(xcrun otool -L "$bin_out")"
  for bad in '/SwiftUI.framework/' '/Combine.framework/' '/CryptoKit.framework/' '/CryptoTokenKit.framework/'; do
    if [[ "$deps" == *"$bad"* ]]; then
      echo "ERROR: $bin_out links forbidden framework: $bad" >&2
      exit 1
    fi
  done

  local swift_libs
  swift_libs="$(printf '%s\n' "$deps" | grep '/usr/lib/swift/' | grep -v ', weak)' | sed -E 's#.*/usr/lib/swift/([^ ]+).*#\1#' || true)"
  if [[ -n "$swift_libs" ]]; then
    while IFS= read -r lib; do
      [[ -z "$lib" ]] && continue
      case "$lib" in
        libswiftCore.dylib|libswiftDarwin.dylib|libswiftDispatch.dylib|libswiftObjectiveC.dylib|libswift_Concurrency.dylib) ;;
        *)
          echo "ERROR: $bin_out requires non-allowlisted Swift dylib: $lib" >&2
          exit 1
          ;;
      esac
    done <<< "$swift_libs"
  fi
  echo "OK: linkage check passed for $slice_arch"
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

cp -f "$SCRIPT_DIR/Resources/en.lproj/InfoPlist.strings" "$APP/Contents/Resources/en.lproj/InfoPlist.strings"
cp -f "$SCRIPT_DIR/Resources/zh-Hans.lproj/InfoPlist.strings" "$APP/Contents/Resources/zh-Hans.lproj/InfoPlist.strings"

cat > "$APP/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleExecutable</key><string>${EXEC_NAME}</string>
  <key>CFBundleIdentifier</key><string>org.aurorasilicon.j316s.recovery.${MODE}</string>
  <key>CFBundleName</key><string>Aurora J316s 引导安装器</string>
  <key>CFBundleDisplayName</key><string>Aurora J316s 引导安装器</string>
  <key>CFBundleDevelopmentRegion</key><string>zh-Hans</string>
  <key>CFBundleLocalizations</key><array><string>zh-Hans</string><string>en</string></array>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>0.1.0</string>
  <key>LSMinimumSystemVersion</key><string>13.0</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>AuroraRecoveryBuildMode</key><string>${MODE}</string>
</dict></plist>
PLIST

chmod -R a+rX "$APP"
codesign --force --sign - "$APP"
codesign --verify --deep --strict "$APP"

HOST_ARCH="$(uname -m)"
if [[ "$ARCH" == "universal" || "$ARCH" == "$HOST_ARCH" ]]; then
  GOT_MODE="$("$APP/Contents/MacOS/$EXEC_NAME" --build-mode)"
  if [[ "$GOT_MODE" != "$MODE" ]]; then
    echo "ERROR: --build-mode mismatch: expected $MODE, got $GOT_MODE" >&2
    exit 1
  fi
  echo "OK: --build-mode returned '$GOT_MODE'"
fi

# 3. Compile and run host unit tests (AuthorizationTests.c + RecoveryCoreTests.swift).
TEST_AUTH="$WORK/auth-tests"
xcrun clang -O2 -Wall -Wextra -Werror -DAURORA_J316S_AUTH_TESTING \
  "$SCRIPT_DIR/Native/Authorization.c" \
  "$SCRIPT_DIR/Tests/AuthorizationTests.c" \
  -o "$TEST_AUTH"
"$TEST_AUTH"

TEST_CORE="$WORK/core-tests"
xcrun swiftc -O -parse-as-library \
  "$SCRIPT_DIR/Sources/RecoveryCore.swift" \
  "$SCRIPT_DIR/Tests/RecoveryCoreTests.swift" \
  -o "$TEST_CORE"
"$TEST_CORE"

rm -rf "$WORK"
echo "Built & verified: $APP ($MODE, $ARCH)"
