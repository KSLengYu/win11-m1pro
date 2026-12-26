#!/usr/bin/env sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu

DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
OUT_DIR="$(mktemp -d "${TMPDIR:-/tmp}/aurora-avd-mft-tests.XXXXXX")"
trap 'rm -rf "$OUT_DIR"' EXIT

SRCS="
$DIR/avd_h264_bitstream.c
$DIR/avd_h264_dpb.c
$DIR/avd_h264_pack.c
$DIR/tests/avd_h264_host_tests.c
"

echo "=== Plain host tests ==="
cc -std=c11 -Wall -Wextra -Werror -O2 -I"$DIR" $SRCS -o "$OUT_DIR/tests-plain"
"$OUT_DIR/tests-plain"

echo "=== ASan/UBSan host tests ==="
cc -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -I"$DIR" $SRCS -o "$OUT_DIR/tests-san"
"$OUT_DIR/tests-san"
