#!/bin/zsh -f
# SPDX-License-Identifier: MIT
#
# Cross-build aurora-offscreen-test.exe (Windows 11 ARM64, console) from this
# folder with llvm-mingw, reproducibly, into $OUT_DIR.
#
# Called by tools/one-tree/build-package.py with cwd = this folder and only
# TOOLCHAINS, AURORA_ASAHI_WORKSPACE, OUT_DIR, SOURCE_DATE_EPOCH, TMPDIR,
# HOME, LANG and PATH in the environment; reads nothing else.
#
#   TOOLCHAINS=... OUT_DIR=... [SOURCE_DATE_EPOCH=n] zsh -f build.sh
#
# Reproducible: no debug info, no path in the image (stripped), the PE
# TimeDateStamp is SOURCE_DATE_EPOCH (lld reads it), or 0 with
# --no-insert-timestamp when it is unset; both are checked below. Also
# checked on the image: the version marker of drivers/AppleAgxWddm/core/
# agxw_agreement.h occurs exactly once with its NUL (as build-package.py
# checks), the subsystem is console, and the imports are kernel32 and the
# CRT only (no user32, no D3D DLL: those are loaded by full System32 path).

set -euo pipefail

here=${0:A:h}
repo=${here:h:h:h}
core_inc=$repo/drivers/AppleAgxWddm/core
: ${TOOLCHAINS:?TOOLCHAINS must name the toolchains folder}
: ${OUT_DIR:?OUT_DIR must name the output folder}

bin=$TOOLCHAINS/llvm-mingw/bin
cc=$bin/aarch64-w64-mingw32-clang
readobj=$bin/llvm-readobj
exe=$OUT_DIR/aurora-offscreen-test.exe

for required in "$cc" "$readobj" "$core_inc/agxw_contract.h" "$core_inc/agxw_agreement.h" \
    "$here/main.c" "$here/otest_core.c" "$here/otest_core.h"; do
    [[ -e $required ]] || { print -u2 "missing: $required"; exit 2; }
done

ldflags=()
if [[ -n ${SOURCE_DATE_EPOCH:-} ]]; then
    [[ $SOURCE_DATE_EPOCH == <0-4294967295> ]] || { print -u2 "SOURCE_DATE_EPOCH is not a u32"; exit 2; }
    stamp=$SOURCE_DATE_EPOCH
else
    ldflags+=(-Wl,--no-insert-timestamp)
    stamp=0
fi

cflags=(
    -std=c11
    -O2
    -Wall -Wextra -Werror
    -municode
    -D_WIN32_WINNT=0x0A00
    -ffile-prefix-map=$repo=.
    -I"$here"
    -I"$core_inc"
)

mkdir -p "$OUT_DIR/obj"
rm -f -- "$exe" "$OUT_DIR/obj/main.o" "$OUT_DIR/obj/otest_core.o"
"$cc" "$cflags[@]" -c "$here/otest_core.c" -o "$OUT_DIR/obj/otest_core.o"
"$cc" "$cflags[@]" -c "$here/main.c" -o "$OUT_DIR/obj/main.o"
"$cc" -mconsole -municode -s "$ldflags[@]" -o "$exe" \
    "$OUT_DIR/obj/main.o" "$OUT_DIR/obj/otest_core.o" -ldxguid -lkernel32

# ---- checks on the image ----
marker=$(sed -n 's/^#define AGXW_PACKAGE_VERSION_MARKER "\(.*\)"$/\1/p' "$core_inc/agxw_agreement.h")
[[ -n $marker ]] || { print -u2 "AGXW_PACKAGE_VERSION_MARKER not found"; exit 3; }
python3 -I -B -c '
import struct, sys
path, marker, stamp = sys.argv[1], sys.argv[2], int(sys.argv[3])
b = open(path, "rb").read()
n = b.count(marker.encode() + b"\0")
off = struct.unpack_from("<I", b, 0x3c)[0]
if b[off:off + 4] != b"PE\0\0":
    sys.exit("not a PE image")
machine, = struct.unpack_from("<H", b, off + 4)
ts, = struct.unpack_from("<I", b, off + 8)
magic, = struct.unpack_from("<H", b, off + 24)
subsystem, = struct.unpack_from("<H", b, off + 24 + 68)
bad = []
if n != 1: bad.append(f"marker occurs {n} times (want 1)")
if machine != 0xAA64: bad.append(f"machine 0x{machine:04x} (want ARM64 0xaa64)")
if magic != 0x20B: bad.append(f"optional header magic 0x{magic:x} (want PE32+)")
if ts != stamp: bad.append(f"TimeDateStamp {ts} (want {stamp})")
if subsystem != 3: bad.append(f"subsystem {subsystem} (want 3, console)")
if bad:
    sys.exit("aurora-offscreen-test.exe: " + "; ".join(bad))
print(f"image checks: marker once, ARM64 PE32+, TimeDateStamp {ts}, console subsystem")
' "$exe" "$marker" "$stamp"

imports=(${(f)"$("$readobj" --coff-imports "$exe" | sed -n 's/^ *Name: //p')"})
for dll in "$imports[@]"; do
    case ${dll:l} in
        kernel32.dll|api-ms-win-crt-*.dll) ;;
        *) print -u2 "aurora-offscreen-test.exe imports $dll (want kernel32 and the CRT only)"; exit 3 ;;
    esac
done
print "imports: ${(j:, :)imports}"
print "$(/usr/bin/shasum -a 256 "$exe" | cut -d' ' -f1)  aurora-offscreen-test.exe"
