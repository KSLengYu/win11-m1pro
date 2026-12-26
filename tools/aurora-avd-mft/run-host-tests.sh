#!/usr/bin/env sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu

DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
OUT_DIR="$(mktemp -d "${TMPDIR:-/tmp}/aurora-avd-mft-tests.XXXXXX")"
trap 'rm -rf "$OUT_DIR"' EXIT

H264_SRCS="
$DIR/avd_h264_bitstream.c
$DIR/avd_h264_dpb.c
$DIR/avd_h264_pack.c
$DIR/tests/avd_h264_host_tests.c
"

HEVC_SRCS="
$DIR/avd_hevc_bitstream.c
$DIR/avd_hevc_dpb.c
$DIR/avd_hevc_pack.c
$DIR/tests/avd_hevc_host_tests.c
"

VP9_SRCS="
$DIR/avd_vp9_probs_data.c
$DIR/avd_vp9_bitstream.c
$DIR/avd_vp9_dpb.c
$DIR/avd_vp9_pack.c
$DIR/tests/avd_vp9_host_tests.c
"

echo "=== Plain host tests (H.264) ==="
cc -std=c11 -Wall -Wextra -Werror -O2 -I"$DIR" $H264_SRCS -o "$OUT_DIR/h264-plain"
"$OUT_DIR/h264-plain"

echo "=== ASan/UBSan host tests (H.264) ==="
cc -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -I"$DIR" $H264_SRCS -o "$OUT_DIR/h264-san"
"$OUT_DIR/h264-san"

echo "=== Plain host tests (HEVC) ==="
cc -std=c11 -Wall -Wextra -Werror -O2 -I"$DIR" $HEVC_SRCS -o "$OUT_DIR/hevc-plain"
"$OUT_DIR/hevc-plain"

echo "=== ASan/UBSan host tests (HEVC) ==="
cc -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -I"$DIR" $HEVC_SRCS -o "$OUT_DIR/hevc-san"
"$OUT_DIR/hevc-san"

echo "=== Plain host tests (VP9) ==="
cc -std=c11 -Wall -Wextra -Werror -O2 -I"$DIR" $VP9_SRCS -o "$OUT_DIR/vp9-plain"
"$OUT_DIR/vp9-plain"

echo "=== ASan/UBSan host tests (VP9) ==="
cc -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -I"$DIR" $VP9_SRCS -o "$OUT_DIR/vp9-san"
"$OUT_DIR/vp9-san"
