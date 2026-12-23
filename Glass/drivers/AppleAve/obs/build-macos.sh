#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Cross-build obs-aurora-ave.dll (ARM64 OBS Studio 33.x hardware encoder plugin)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../../.." && pwd)"
OUT_DIR="${REPO_ROOT}/build/apple-ave"
mkdir -p "${OUT_DIR}"

if [[ -n "${AURORA_LLVM_MINGW_BIN:-}" ]]; then
    CC_ARM64="${AURORA_LLVM_MINGW_BIN}/aarch64-w64-mingw32-gcc"
    DLLTOOL="${AURORA_LLVM_MINGW_BIN}/aarch64-w64-mingw32-dlltool"
else
    CC_ARM64="$(command -v aarch64-w64-mingw32-gcc || true)"
    DLLTOOL="$(command -v aarch64-w64-mingw32-dlltool || true)"
fi
if [[ -z "${CC_ARM64}" || ! -x "${CC_ARM64}" || -z "${DLLTOOL}" || ! -x "${DLLTOOL}" ]]; then
    echo "ERROR: Set AURORA_LLVM_MINGW_BIN or put aarch64-w64-mingw32-gcc/dlltool on PATH" >&2
    exit 1
fi

"${DLLTOOL}" -m arm64 -d "${SCRIPT_DIR}/libobs.def" -l "${OUT_DIR}/libobs.a"

"${CC_ARM64}" -O2 -std=c11 -Wall -Wextra -Werror -shared \
    -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
    "${SCRIPT_DIR}/obs-aurora-ave.c" \
    "${OUT_DIR}/libobs.a" \
    -o "${OUT_DIR}/obs-aurora-ave.dll"

shasum -a 256 "${OUT_DIR}/obs-aurora-ave.dll"
echo "Built: ${OUT_DIR}/obs-aurora-ave.dll"
