#!/bin/bash
# SPDX-License-Identifier: MIT
# Build the D3D10/11 UMD (mesa's Gallium d3d10umd frontend, DLL name g18d3d10) for aarch64-w64-mingw32
# in a container with no network, plus the d3d11tri and wddmharness test programs.
#
#   build-umd.sh [setup]          ("setup" reconfigures the meson build directory)
#
# Environment:
#   M6_MESA_TREE    the mesa tree with the J804 Windows branch checked out (required)
#   M6_UMD_IMAGE    the container image holding the llvm-mingw cross toolchain, meson and ninja
#                   (default aurora-mingw-build; built separately, see ../README.md)
#   M6_UMD_VOLUME   docker volume for the source copy and the build directory (default m6-umd)
#   M6_UMD_CTR      container name (default m6-umd-build)
#   BD              build directory name in the volume (default build-umd)
#   DRV             gallium drivers (default softpipe; zink for the GPU route)
#   OB              host output directory for g18d3d10.dll, d3d11tri.exe, wddmharness.exe, SHA256SUMS
set -euo pipefail
SRC=${M6_MESA_TREE:?set M6_MESA_TREE to the mesa tree}
IMG=${M6_UMD_IMAGE:-aurora-mingw-build}
VOL=${M6_UMD_VOLUME:-m6-umd}
CTR=${M6_UMD_CTR:-m6-umd-build}
OB=${OB:?set OB to the output directory}
H=$(git -C "$SRC" rev-parse HEAD)
docker start "$CTR" >/dev/null 2>&1 || docker run -d --name "$CTR" --network none -v "$VOL":/work "$IMG" sleep infinity
rsync -a --delete --exclude=.git --blocking-io --rsh="docker exec -i" "$SRC"/ "$CTR":/work/umdsrc/
BD=${BD:-build-umd}
DRV=${DRV:-softpipe}
docker exec -e MESA_GIT_SHA1_OVERRIDE="$H" -e SETUP="${1:-}" -e BD="$BD" -e DRV="$DRV" "$CTR" bash -c '
set -e
cd /work
if [ -n "$SETUP" ] || [ ! -d $BD ]; then
  rm -rf $BD
  meson setup $BD umdsrc --wrap-mode=nodownload \
    --cross-file umdsrc/src/asahi/lib/win/cross/aarch64-w64-mingw32.ini \
    --native-file tools-path.ini --native-file umdsrc/src/asahi/lib/win/cross/build-machine.ini \
    -Dbuildtype=release -Ddebug=true -Dgallium-drivers=$DRV -Dvulkan-drivers= -Dopengl=false \
    -Dgallium-d3d10umd=true -Dgallium-d3d10-dll-name=g18d3d10 \
    -Dgles1=disabled -Dgles2=disabled -Degl=disabled -Dgbm=disabled -Dglx=disabled \
    -Dplatforms=windows -Dllvm=disabled -Dbuild-tests=false -Dmesa-clc=system -Dprecomp-compiler=system \
    -Dxmlconfig=disabled -Dexpat=disabled -Dzlib=disabled -Dzstd=disabled -Dvalgrind=disabled \
    -Dlibunwind=disabled -Dmin-windows-version=10 \
    "-Dc_args=[\"-D_WIN32_WINNT=0x0A00\",\"-DWINVER=0x0A00\"]" \
    "-Dcpp_args=[\"-D_WIN32_WINNT=0x0A00\",\"-DWINVER=0x0A00\"]" \
    > $BD-setup.log 2>&1 || { tail -30 $BD-setup.log; exit 1; }
fi
ninja -C $BD -k 0 > $BD.log 2>&1 || { grep -E "error:|^FAILED" $BD.log | head -60; exit 1; }
ls -la $BD/src/gallium/targets/d3d10umd/*.dll
'
# test programs
docker exec -e BD="$BD" "$CTR" bash -c '
set -e
cd /work/umdsrc/src/gallium/targets/d3d10umd/tests
mkdir -p /work/umdout
aarch64-w64-mingw32-clang++ -O2 -g0 -static -o /work/umdout/d3d11tri.exe d3d11tri.cpp -ld3d11 -ldxgi -lgdi32 -luser32 -Wl,--no-insert-timestamp
aarch64-w64-mingw32-clang++ -O2 -g0 -static -fms-extensions -Wno-microsoft -I/work/umdsrc/include/winddk -I/work/umdsrc/include -D_WIN32_WINNT=0x0A00 -o /work/umdout/wddmharness.exe wddmharness.cpp -Wl,--no-insert-timestamp
llvm-strip --strip-debug -o /work/umdout/g18d3d10.dll /work/$BD/src/gallium/targets/d3d10umd/g18d3d10.dll
ls -la /work/umdout'
mkdir -p "$OB"
docker cp "$CTR":/work/umdout/. "$OB"/
(cd "$OB" && shasum -a 256 ./*.dll ./*.exe | tee SHA256SUMS)
