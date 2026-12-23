#!/bin/zsh
# SPDX-License-Identifier: MIT
set -euo pipefail

here=${0:A:h}
repo_root=${here:h:h:h}
out_root=${OUT_ROOT:-$repo_root/build/aurora-dxgi-proxy}
if [[ -n "${TOOLCHAINS:-}" ]]; then
    mingw_bin="$TOOLCHAINS/llvm-mingw/bin"
else
    mingw_bin="$(dirname "$(command -v aarch64-w64-mingw32-clang++)")"
fi
strip="$mingw_bin/llvm-strip"

for arch in arm64 x64; do
    case $arch in
        arm64) triple=aarch64-w64-mingw32 ;;
        x64)   triple=x86_64-w64-mingw32 ;;
    esac
    cxx="$mingw_bin/$triple-clang++"
    out=$out_root/$arch
    mkdir -p "$out"
    "$cxx" -shared -O2 -Wall -Wextra -fno-exceptions -fno-rtti \
        -static-libgcc -static-libstdc++ \
        "$here/aurora_dxgi.cpp" "$here/dxgi.def" \
        -luser32 -luuid \
        -o "$out/dxgi.dll"
    "$strip" --strip-debug "$out/dxgi.dll"
    shasum -a 256 "$out/dxgi.dll"
done
