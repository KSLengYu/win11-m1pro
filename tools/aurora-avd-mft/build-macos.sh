#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Cross-build avd-h264-dec.exe, avd-hevc-dec.exe, AuroraVideoDecMft.dll, and mft-decode-test.exe (ARM64)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
OUT_DIR="${OUT_DIR:-${REPO_ROOT}/build/aurora-avd-mft}"
AVD_DIR="${REPO_ROOT}/Glass/drivers/AppleAvd"
mkdir -p "${OUT_DIR}"

if [[ -n "${AURORA_LLVM_MINGW_BIN:-}" ]]; then
    CC_ARM64="${AURORA_LLVM_MINGW_BIN}/aarch64-w64-mingw32-gcc"
    CXX_ARM64="${AURORA_LLVM_MINGW_BIN}/aarch64-w64-mingw32-g++"
else
    CC_ARM64="$(command -v aarch64-w64-mingw32-gcc || true)"
    CXX_ARM64="$(command -v aarch64-w64-mingw32-g++ || true)"
fi

if [[ -z "${CXX_ARM64}" || ! -x "${CXX_ARM64}" ]]; then
    echo "ERROR: Set AURORA_LLVM_MINGW_BIN or put aarch64-w64-mingw32-g++ on PATH" >&2
    exit 1
fi

H264_CORE_SRCS=(
    "${SCRIPT_DIR}/avd_h264_bitstream.c"
    "${SCRIPT_DIR}/avd_h264_dpb.c"
    "${SCRIPT_DIR}/avd_h264_pack.c"
    "${SCRIPT_DIR}/avd_h264_session.c"
)

HEVC_CORE_SRCS=(
    "${SCRIPT_DIR}/avd_hevc_bitstream.c"
    "${SCRIPT_DIR}/avd_hevc_dpb.c"
    "${SCRIPT_DIR}/avd_hevc_pack.c"
    "${SCRIPT_DIR}/avd_hevc_session.c"
)

VP9_CORE_SRCS=(
    "${SCRIPT_DIR}/avd_vp9_probs_data.c"
    "${SCRIPT_DIR}/avd_vp9_bitstream.c"
    "${SCRIPT_DIR}/avd_vp9_dpb.c"
    "${SCRIPT_DIR}/avd_vp9_pack.c"
    "${SCRIPT_DIR}/avd_vp9_session.c"
)

CORE_SRCS=("${H264_CORE_SRCS[@]}" "${HEVC_CORE_SRCS[@]}" "${VP9_CORE_SRCS[@]}")

INC_FLAGS=(
    "-I${SCRIPT_DIR}"
    "-I${AVD_DIR}"
    "-I${AVD_DIR}/tools"
)

"${CC_ARM64}" -O2 -std=c11 -Wall -Wextra -Werror \
    -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
    "${INC_FLAGS[@]}" "${H264_CORE_SRCS[@]}" \
    "${SCRIPT_DIR}/avd-h264-dec.c" \
    -o "${OUT_DIR}/avd-h264-dec.exe" \
    -lgdi32

"${CC_ARM64}" -O2 -std=c11 -Wall -Wextra -Werror \
    -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
    "${INC_FLAGS[@]}" "${HEVC_CORE_SRCS[@]}" \
    "${SCRIPT_DIR}/avd-hevc-dec.c" \
    -o "${OUT_DIR}/avd-hevc-dec.exe" \
    -lgdi32

"${CC_ARM64}" -O2 -std=c11 -Wall -Wextra -Werror \
    -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
    "${INC_FLAGS[@]}" "${VP9_CORE_SRCS[@]}" \
    "${SCRIPT_DIR}/avd-vp9-dec.c" \
    -o "${OUT_DIR}/avd-vp9-dec.exe" \
    -lgdi32

# Compile core C sources once as C objects for linking into the C++ DLL
OBJ_FILES=()
for src in "${CORE_SRCS[@]}"; do
    obj="${OUT_DIR}/$(basename "${src}" .c).o"
    "${CC_ARM64}" -O2 -std=c11 -Wall -Wextra -Werror -c \
        -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
        "${INC_FLAGS[@]}" "${src}" -o "${obj}"
    OBJ_FILES+=("${obj}")
done

"${CXX_ARM64}" -O2 -std=c++17 -Wall -Wextra -shared \
    -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
    "${INC_FLAGS[@]}" \
    "${SCRIPT_DIR}/AuroraVideoDecMft.cpp" \
    "${OBJ_FILES[@]}" \
    "${SCRIPT_DIR}/AuroraVideoDecMft.def" \
    -o "${OUT_DIR}/AuroraVideoDecMft.dll" \
    -Wl,--enable-stdcall-fixup \
    -static-libgcc -static-libstdc++ \
    -lmfplat -lmfuuid -lstrmiids -lole32 -loleaut32 -ladvapi32 -luuid -lgdi32

"${CXX_ARM64}" -O2 -std=c++17 -Wall -Wextra \
    -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
    "${INC_FLAGS[@]}" \
    "${SCRIPT_DIR}/mft-decode-test.cpp" \
    "${OUT_DIR}/avd_h264_bitstream.o" \
    "${OUT_DIR}/avd_hevc_bitstream.o" \
    "${OUT_DIR}/avd_vp9_probs_data.o" \
    "${OUT_DIR}/avd_vp9_bitstream.o" \
    -o "${OUT_DIR}/mft-decode-test.exe" \
    -static-libgcc -static-libstdc++ \
    -lmf -lmfplat -lmfreadwrite -lmfuuid -lstrmiids -lole32 -luuid -lgdi32

"${CXX_ARM64}" -O2 -std=c++17 -Wall -Wextra \
    -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
    "${INC_FLAGS[@]}" \
    "${SCRIPT_DIR}/avd-play.cpp" \
    -o "${OUT_DIR}/avd-play.exe" \
    -static-libgcc -static-libstdc++ \
    -lmf -lmfplat -lmfreadwrite -lmfuuid -lole32 -luuid -luser32 -lgdi32

rm -f "${OBJ_FILES[@]}"
shasum -a 256 "${OUT_DIR}/avd-h264-dec.exe" "${OUT_DIR}/avd-hevc-dec.exe" "${OUT_DIR}/avd-vp9-dec.exe" "${OUT_DIR}/AuroraVideoDecMft.dll" "${OUT_DIR}/mft-decode-test.exe" "${OUT_DIR}/avd-play.exe"
echo "Built under: ${OUT_DIR}"
