#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Cross-build AppleAopMicApo.dll and mic-dsp-ctl.exe (ARM64 Windows).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_DIR="${OUT_DIR:-/Volumes/AuroraTools/tmp/apple-aop-mic-apo}"
mkdir -p "${OUT_DIR}"

if [[ -n "${AURORA_LLVM_MINGW_BIN:-}" ]]; then
    CC_ARM64="${AURORA_LLVM_MINGW_BIN}/aarch64-w64-mingw32-gcc"
    CXX_ARM64="${AURORA_LLVM_MINGW_BIN}/aarch64-w64-mingw32-g++"
else
    CC_ARM64="$(command -v aarch64-w64-mingw32-gcc || true)"
    CXX_ARM64="$(command -v aarch64-w64-mingw32-g++ || true)"
fi
if [[ -z "${CC_ARM64}" || ! -x "${CC_ARM64}" || -z "${CXX_ARM64}" || ! -x "${CXX_ARM64}" ]]; then
    echo "ERROR: Set AURORA_LLVM_MINGW_BIN or put aarch64-w64-mingw32-g++ on PATH" >&2
    exit 1
fi

"${CC_ARM64}" -O2 -std=c11 -Wall -Wextra -Wpedantic -Wconversion -Werror -c \
    "${SCRIPT_DIR}/AppleMicDspCore.c" \
    -o "${OUT_DIR}/AppleMicDspCore.o"

"${CXX_ARM64}" -O2 -std=c++17 -Wall -Wextra -Werror -shared \
    -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
    "${SCRIPT_DIR}/AppleAopMicApo.cpp" \
    "${OUT_DIR}/AppleMicDspCore.o" \
    "${SCRIPT_DIR}/AppleAopMicApo.def" \
    -o "${OUT_DIR}/AppleAopMicApo.dll" \
    -Wl,--enable-stdcall-fixup \
    -static-libgcc -static-libstdc++ \
    -lole32 -ladvapi32 -luuid

"${CXX_ARM64}" -O2 -std=c++17 -Wall -Wextra -Werror \
    -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
    "${SCRIPT_DIR}/mic-dsp-ctl.cpp" \
    -o "${OUT_DIR}/mic-dsp-ctl.exe" \
    -static-libgcc -static-libstdc++ \
    -lole32 -ladvapi32 -luuid

READOBJ="${LLVM_READOBJ:-/Volumes/AuroraTools/llvm/bin/llvm-readobj}"
if [[ -x "${READOBJ}" ]]; then
    echo "=== AppleAopMicApo.dll COFF exports ==="
    "${READOBJ}" --coff-exports "${OUT_DIR}/AppleAopMicApo.dll" | grep -E "Name:" || true
fi

shasum -a 256 "${OUT_DIR}/AppleAopMicApo.dll" "${OUT_DIR}/mic-dsp-ctl.exe"
echo "Built ARM64 APO package at ${OUT_DIR}"
