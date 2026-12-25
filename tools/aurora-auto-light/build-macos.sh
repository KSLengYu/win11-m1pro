#!/bin/zsh
# SPDX-License-Identifier: MIT
set -euo pipefail

DIR=${0:A:h}
CC=${MINGW_CLANG:-/Volumes/AuroraTools/llvm-mingw/bin/aarch64-w64-mingw32-clang}
OUT=${OUT_DIR:-$DIR/../../build/aurora-auto-light}
GLASS_DIR=$DIR/../../Glass

[[ -x $CC ]] || { print -u2 "missing cross compiler: $CC"; exit 2; }
mkdir -p "$OUT"

"$CC" -std=c11 -O2 -Wall -Wextra -Werror \
    -I"$DIR" \
    -I"$GLASS_DIR/drivers/AppleAopSensors" \
    -I"$GLASS_DIR/drivers/AppleKbdBacklight" \
    "$DIR/aurora-auto-light.c" \
    -lsetupapi -ladvapi32 \
    -o "$OUT/aurora-auto-light.exe"

ls -lh "$OUT/aurora-auto-light.exe"
shasum -a 256 "$OUT/aurora-auto-light.exe"
